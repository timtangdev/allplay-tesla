"""Speed badge, home screen icon request and settings tabs of the real viewer.

xvfb-run -a -s '-screen 0 1920x1200x24' python3 test_view_extras.py ./carplay-view [screenshot directory]
"""
import ctypes as c
import os
import struct
import sys
import tempfile
import zlib
from contextlib import contextmanager
from pathlib import Path

import test_carplay_view as v

WIDTH, HEIGHT, OFFSET = 1180, 1020, 40
FULL = (1920, 1040)
BADGE = (19, 193, 78, 156)
ON, OFF = 0x21B667, 0xC7C9CD
GEAR = (55, 780)
TABS = {"carplay": 187, "window": 449, "vehicle": 711}


def area(drawable, x, y, w, h):
    image = c.c_void_p(v.x11.XGetImage(v.display, drawable, x, y, w, h, c.c_ulong(-1), 2))
    assert image
    try:
        # XImage: width, height, xoffset, format, data, 5 ints, bytes_per_line
        data = c.c_void_p.from_address(image.value + 16).value
        stride = c.c_int.from_address(image.value + 44).value
        return b"".join(c.string_at(data + row * stride, w * 4) for row in range(h))
    finally:
        v.x11.XDestroyImage(image)


def save(drawable, name, width=WIDTH, height=HEIGHT):
    if len(sys.argv) < 3:
        return
    pixels = area(drawable, 0, 0, width, height)
    rows = bytearray()
    for y in range(height):
        line = pixels[y * width * 4:(y + 1) * width * 4]
        rgb = bytearray(width * 3)
        rgb[0::3], rgb[1::3], rgb[2::3] = line[2::4], line[1::4], line[0::4]
        rows += b"\0" + rgb

    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
    out = Path(sys.argv[2])
    out.mkdir(parents=True, exist_ok=True)
    (out / f"{name}.png").write_bytes(
        b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)) +
        chunk(b"IDAT", zlib.compress(bytes(rows))) + chunk(b"IEND", b""))


def publish(name, *values):
    root = v.x11.XDefaultRootWindow(v.display)
    atom = v.x11.XInternAtom(v.display, name, False)
    if values:
        data = (c.c_ulong * len(values))(*values)
        v.x11.XChangeProperty(v.display, root, atom, 6, 32, 0, data, len(values))
    else:
        v.x11.XDeleteProperty(v.display, root, atom)
    v.x11.XSync(v.display, False)


def colors(data):
    return {int.from_bytes(data[i:i + 4], "little") & 0xFFFFFF for i in range(0, len(data), 4)}


@contextmanager
def allplay():
    with tempfile.TemporaryDirectory() as tmp:
        env = dict(os.environ, ALLPLAY_PACING="off", ALLPLAY_ROOTD_SOCK=tmp + "/sock",
                   ALLPLAY_ROOTD_STATE=tmp + "/state", ALLPLAY_ROOTD_HOTSPOT=tmp + "/hotspot",
                   ALLPLAY_ROOTD_SIM_INFO=tmp + "/info", ALLPLAY_ROOTD_PAIRING=tmp + "/pairing",
                   ALLPLAY_ROOTD_DEVICES=tmp + "/devices")
        size = f"{WIDTH}x{HEIGHT}"
        with v.viewer("--offscreen", "--layout", "--qtcar-native", "--size", size, "--host-rect", size + "+0+0",
                      raw=size, name="AllPlayView", env=env) as (p, win):
            v.composite.XCompositeRedirectWindow(v.display, win, 0)
            yield p, win


def resized(win, width, height):
    """The contents of the view once QtCar has given it this size."""
    publish(b"_ALLPLAY_LAYOUT_V1", width, height, 5 if width == FULL[0] else 1)
    v.wait_for(lambda: (g := v.geometry(win))["WIDTH"] == width and g["HEIGHT"] == height)
    pixmap = v.composite.XCompositeNameWindowPixmap(v.display, win)
    v.x11.XSync(v.display, False)
    return pixmap


def send(process, pixmap, width, rgb):
    """One plain video frame, complete when its color has arrived."""
    rows = 1080 if width == FULL[0] else HEIGHT
    data = width.to_bytes(4, "little") + rgb.to_bytes(4, "little") * (width * rows)
    assert process.stdin.write(data) == len(data)
    v.wait_for(lambda: v.pixel(pixmap, width // 2, 510) == rgb)


def full_screen(speed_on):
    with allplay() as (p, win):
        pixmap = resized(win, *FULL)

        def badge():
            data = area(pixmap, *BADGE)
            return colors(data), data

        publish(b"_ALLPLAY_SPEED_V1")
        send(p, pixmap, FULL[0], 0x112233)
        # No speed is known yet, so nothing is drawn.
        assert badge()[0] == {0x112233}
        publish(b"_ALLPLAY_SPEED_V1", 0)
        if not speed_on:
            v.time.sleep(.3)
            assert badge()[0] == {0x112233}
            return
        v.wait_for(lambda: 0xFFFFFF in badge()[0])
        zero = badge()[1]
        # No new video frame from here on: a still picture follows the speed.
        publish(b"_ALLPLAY_SPEED_V1", 118)
        v.wait_for(lambda: badge()[1] != zero)
        fast = badge()[1]
        save(pixmap, "speed-dark", *FULL)
        publish(b"_ALLPLAY_SPEED_V1", 0)
        v.wait_for(lambda: badge()[1] == zero)   # no remains of the longer number
        publish(b"_ALLPLAY_SPEED_V1")
        v.wait_for(lambda: badge()[0] == {0x112233})   # unknown again: no stale speed
        publish(b"_ALLPLAY_SPEED_V1", 118)
        v.wait_for(lambda: badge()[1] == fast)
        # A light map needs dark digits.
        send(p, pixmap, FULL[0], 0xEEEEEE)
        v.time.sleep(.6)   # the background is sampled twice a second
        send(p, pixmap, FULL[0], 0xEEEEEF)
        v.wait_for(lambda: min(badge()[0], key=lambda q: q & 255) & 255 < 0x40)
        assert 0xFFFFFF not in badge()[0]
        save(pixmap, "speed-light", *FULL)
        # Leaving full screen takes the badge away, coming back restores it.
        pixmap = resized(win, WIDTH, HEIGHT)
        send(p, pixmap, WIDTH, 0x112233)
        publish(b"_ALLPLAY_SPEED_V1", 117)
        v.time.sleep(.3)
        assert colors(area(pixmap, 0, 0, WIDTH, 600)) == {0x112233}
        pixmap = resized(win, *FULL)
        send(p, pixmap, FULL[0], 0x112234)
        v.wait_for(lambda: 0xFFFFFF in badge()[0])
        print("OK: speed badge in full screen only, without a new frame, "
              "unknown speed, dark and light background")


def main():
    full_screen(True)
    publish(b"_ALLPLAY_SPEED_V1")
    publish(b"_ALLPLAY_LAYOUT_V1")
    with allplay() as (p, win):
        left = v.geometry(win)["X"]
        pixmap = v.composite.XCompositeNameWindowPixmap(v.display, win)
        v.x11.XSync(v.display, False)

        def show(rgb):
            data = WIDTH.to_bytes(4, "little") + rgb.to_bytes(4, "little") * (WIDTH * HEIGHT)
            assert p.stdin.write(data) == len(data)
            v.wait_for(lambda: v.pixel(pixmap, 590, 510) == rgb)

        def click(x, y):
            v.root_click(win, x, y, left)

        def track(row):
            return v.pixel(pixmap, 1030, 334 + 80 * row + 18)

        def told(line):
            while (event := v.next_event(p)) is not None:
                if event.decode() == line:
                    return True
            return False

        assert told("mediacard 1 0")   # the receiver learns the saved choice at the start
        show(0xEEEEEF)
        publish(b"_ALLPLAY_SPEED_V1", 118)
        v.time.sleep(.3)
        # Tesla's own speed is visible next to the narrow view.
        assert colors(area(pixmap, 0, 0, WIDTH, 600)) == {0xEEEEEF}

        # The icon on the phone's home screen opens the settings page.
        publish(b"_ALLPLAY_SETTINGS_REQUEST_V1", 1)
        v.wait_for(lambda: v.pixel(pixmap, 20, 510) == 0xF4F5F6)
        save(pixmap, "settings-carplay")
        click(TABS["vehicle"], 198)
        v.wait_for(lambda: track(0) == ON)   # speed display
        save(pixmap, "settings-vehicle")
        click(1030, 334)
        v.wait_for(lambda: track(0) == OFF)
        assert track(1) == ON   # media card
        click(1030, 414)
        v.wait_for(lambda: track(1) == OFF)
        assert told("mediacard 0 0")
        click(1030, 414)
        v.wait_for(lambda: track(1) == ON)
        assert told("mediacard 1 0")
        click(TABS["window"], 198)
        v.wait_for(lambda: track(0) == track(1) == ON)
        save(pixmap, "settings-window")
        click(1030, 334)   # hide the settings button on the CarPlay screen
        v.wait_for(lambda: track(0) == OFF)
        click(86, 66 + OFFSET)
        v.wait_for(lambda: v.pixel(pixmap, 590, 510) == 0xEEEEEF)
        button = area(pixmap, GEAR[0] - 20, GEAR[1] - 20, 40, 40)
        assert len({button[i:i + 3] for i in range(0, len(button), 4)}) == 1
        click(*GEAR)
        v.time.sleep(.2)
        assert v.pixel(pixmap, 20, 510) == 0xEEEEEF   # an invisible button must not react

        # The icon still leads back to the switch.
        publish(b"_ALLPLAY_SETTINGS_REQUEST_V1", 2)
        v.wait_for(lambda: v.pixel(pixmap, 20, 510) == 0xF4F5F6)
        click(TABS["window"], 198)
        v.wait_for(lambda: track(0) == OFF)
        click(1030, 334)
        v.wait_for(lambda: track(0) == ON)
        click(86, 66 + OFFSET)
        v.wait_for(lambda: v.pixel(pixmap, 590, 510) == 0xEEEEEF)
        button = area(pixmap, GEAR[0] - 20, GEAR[1] - 20, 40, 40)
        assert len({button[i:i + 3] for i in range(0, len(button), 4)}) > 1
        assert p.poll() is None
        print("OK: home screen icon, settings tabs, hidden settings button and the way back")
    full_screen(False)   # switched off above


if __name__ == "__main__":
    v.x11 = c.CDLL("libX11.so.6")
    v.composite = c.CDLL("libXcomposite.so.1")
    v.x11.XOpenDisplay.restype = v.x11.XGetImage.restype = c.c_void_p
    v.composite.XCompositeNameWindowPixmap.restype = c.c_ulong
    v.display = c.c_void_p(v.x11.XOpenDisplay(None))
    if not v.display:
        sys.exit("Run inside xvfb-run")
    main()
