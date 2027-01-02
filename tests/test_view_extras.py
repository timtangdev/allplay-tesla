"""Speed badge, lyrics, home screen icon request and settings tabs of the real viewer.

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
CARD_TOP, CARD_MIDDLE = (1800, 193, 100, 116), (1800, 440, 100, 116)
NARROW_CARD = (1060, 193, 100, 116)
LYRICS, LYRICS_LOW = (124, 442, 660, 327), (1380, 842, 424, 164)
NARROW_LYRICS, NARROW_LOW = (112, 531, 590, 213), (613, 848, 449, 151)
COVER, NARROW_COVER = (1241, 249, 651, 625), (436, 110, 413, 413)   # on the phone's player
SPREAD, NARROW_SPREAD = (1233, 101, 670, 914), (129, 101, 1032, 428)   # with the space around it
BAR, NARROW_BAR = (227, 690, 895, 14), (244, 852, 800, 14)
LYRICS_BUTTON, NARROW_LYRICS_BUTTON = (56, 818), (55, 793)
ON, OFF = 0x21B667, 0xC7C9CD
GEAR = (55, 837)
TABS = {"carplay": 187, "window": 449, "music": 711, "vehicle": 973}
MUSIC_SCROLL = 221   # the appearance of the lyrics ends below the page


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


def publish_text(name, text):
    data = text.encode()
    utf8 = v.x11.XInternAtom(v.display, b"UTF8_STRING", False)
    v.x11.XChangeProperty(v.display, v.x11.XDefaultRootWindow(v.display),
                          v.x11.XInternAtom(v.display, name, False), utf8, 8, 0, data, len(data))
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


def speed_places():
    """On the map, and next to Tesla's own speed if somebody wants that."""
    publish(b"_ALLPLAY_SPEED_V1", 118)
    for place, card, other in ((1, CARD_TOP, CARD_MIDDLE), (2, CARD_MIDDLE, CARD_TOP)):
        publish(b"_ALLPLAY_SPEED_PLACE_V1", place)
        with allplay() as (p, win):
            pixmap = resized(win, *FULL)
            send(p, pixmap, FULL[0], 0x112233)
            v.wait_for(lambda: 0xFFFFFF in colors(area(pixmap, *card)))
            assert colors(area(pixmap, *BADGE)) == colors(area(pixmap, *other)) == {0x112233}
            save(pixmap, f"speed-place-{place}", *FULL)
    publish(b"_ALLPLAY_SPEED_HUD_V1", 2)   # always
    publish(b"_ALLPLAY_SPEED_PLACE_V1", 1)
    with allplay() as (p, win):
        pixmap = resized(win, WIDTH, HEIGHT)
        send(p, pixmap, WIDTH, 0x112233)
        v.wait_for(lambda: 0xFFFFFF in colors(area(pixmap, *NARROW_CARD)))
        save(pixmap, "speed-narrow")
    for name in (b"_ALLPLAY_SPEED_HUD_V1", b"_ALLPLAY_SPEED_PLACE_V1", b"_ALLPLAY_SPEED_V1", b"_ALLPLAY_LAYOUT_V1"):
        publish(name)
    print("OK: speed on the map and in the narrow view")


def page(process, pixmap, rgb, home=False, size=(WIDTH, HEIGHT), bar=None):
    """A frame with the last icon of the phone's side bar, and the player's progress bar."""
    width, height = size
    rows = [bytearray(rgb.to_bytes(4, "little") * width) for _ in range(height)]
    for y in range(36 if not home else 43):
        for x in range(43):
            on = x % 16 < 11 and y % 16 < 11 if home else min(x, 42 - x, y, 35 - y) < 5
            if on:
                rows[height - 80 + y][(30 + x) * 4:(31 + x) * 4] = (0xF0F0F0).to_bytes(4, "little")
    if bar:
        left, top, w, h = bar
        for y in range(top, top + h):
            rows[y][left * 4:(left + w) * 4] = (0xFFFFFF).to_bytes(4, "little") * (w // 2) + (0xA0A0A0).to_bytes(4, "little") * (w - w // 2)
    if width == FULL[0]:   # the phone sends 1080 rows, squeezed into the window
        rows = [rows[y * height // 1080] for y in range(1080)]
    data = width.to_bytes(4, "little") + b"".join(rows)
    assert process.stdin.write(data) == len(data)
    v.wait_for(lambda: v.pixel(pixmap, width // 2, 560) == rgb)


def strip_of(pixmap):
    return area(pixmap, *NARROW_LYRICS)


def words(state, *lines):
    """The property of the receiver: state, song and eleven lines, the current one in the
    middle, or at the end without lyrics. Here it is the fourth or the last of seven."""
    lines = (list(lines) + [""] * 7)[:7]
    lines = ["前五句", "前四句", *lines, "后四句", "后五句"] if state == 1 else [""] * 4 + lines
    return "\n".join([str(state), "歌名 · 歌手", *lines])


def lyrics():
    lines = b"_ALLPLAY_LYRICS_V4"
    normal = words(1, "前三句", "前两句", "上一句歌词", "正在唱的这一句", "下一句歌词", "后两句", "后三句")
    publish(lines)
    publish(b"_ALLPLAY_LYRICS_STYLE_V1")
    publish(b"_ALLPLAY_LYRICS_STYLE_V3")
    with allplay() as (p, win):
        left = v.geometry(win)["X"]
        pixmap = resized(win, *FULL)
        send(p, pixmap, FULL[0], 0x1A3880)

        def strip(where=LYRICS):
            return area(pixmap, *where)

        def still(where=LYRICS):
            before = strip(where)
            v.time.sleep(.1)
            return before == strip(where)

        def dots(narrow=False):
            # Count separate white runs on the horizontal centre of the dots.
            row = area(pixmap, 34, (802 if narrow else 818) - 35, 44, 1)
            white = [(rgb & 0xffffff) == 0xffffff for rgb, in struct.iter_unpack("<I", row)]
            return sum(on and not prev for prev, on in zip([False] + white, white))

        def told():
            out = []
            while (event := v.next_event(p, .3)) is not None:
                out.append(event.decode())
            return out

        assert "lyrics 1 0" in told()
        assert colors(strip()) == {0x1A3880}
        publish_text(lines, normal)
        # No new video frame: the line must appear and change on a still picture.
        v.wait_for(lambda: 0xFFFFFF in colors(strip()))
        v.wait_for(still)
        first = strip()
        save(pixmap, "lyrics-full", *FULL)
        publish_text(lines, words(1, "a", "b", "正在唱的这一句",
                                  "A rather long line that has to be cut in two because it is so wide", "Next", "c", "d"))
        v.wait_for(lambda: strip() != first and still())
        save(pixmap, "lyrics-long", *FULL)
        publish_text(lines, normal)
        v.wait_for(lambda: strip() == first)   # nothing left of the longer line
        publish(lines)
        v.wait_for(lambda: colors(strip()) == {0x1A3880})
        publish_text(lines, normal)
        v.wait_for(lambda: strip() == first)

        # The next line: everything moves up by one. Any other line fades.
        def line(k):
            return "\n".join(["1", "歌名 · 歌手", *(f"第{i}句歌词" if i > 0 else "" for i in range(k - 5, k + 6))])

        def moments(text):
            seen, end = [], v.time.monotonic() + .9
            publish_text(lines, text)
            while v.time.monotonic() < end:
                now = strip()
                if not seen or now != seen[-1]:
                    seen.append(now)
            return seen
        publish_text(lines, line(7))
        v.time.sleep(.7)
        slide = moments(line(8))
        assert len(slide) > 4, len(slide)
        for now in slide:   # never empty in between
            row = b"".join(now[y * LYRICS[2] * 4 + 800:y * LYRICS[2] * 4 + 1840] for y in range(70, 180))
            assert max(row[::4]) > 200
        assert still()
        save(pixmap, "lyrics-slid", *FULL)
        publish_text(lines, line(12))
        v.time.sleep(.7)
        assert len(moments(line(8))) > 2
        assert strip() == slide[-1]   # the same picture, however it came there
        # A line that comes while the last one still moves follows it, and none is left out.
        publish_text(lines, line(7))
        v.time.sleep(.7)
        publish_text(lines, line(8))
        v.time.sleep(.1)
        seen = moments(line(9))
        v.time.sleep(.5)
        assert len(seen) > 6, len(seen)
        last = strip()
        publish_text(lines, line(14))
        v.time.sleep(.7)
        publish_text(lines, line(9))
        v.time.sleep(.7)
        assert strip() == last
        publish_text(lines, normal)
        v.wait_for(lambda: strip() == first)

        # Nothing found: a small sign, then only the button.
        button = (LYRICS_BUTTON[0] - 40, LYRICS_BUTTON[1] - 40, 80, 90)
        usual = strip(button)
        for state in (3, 4, 5, 6):
            publish_text(lines, words(state))
            v.wait_for(lambda: strip() != first and still())
            assert colors(strip()) != {0x1A3880}
            assert colors(area(pixmap, LYRICS[0], LYRICS[1], 250, LYRICS[3])) == {0x1A3880}   # no panel
            assert strip(button) != usual
            save(pixmap, f"lyrics-state-{state}", *FULL)
        # What the phone sent so far piles up above its current line.
        publish_text(lines, words(2, "", "", "", "", "", "上一句", "手机发来的这一句"))
        v.wait_for(lambda: 0xFFFFFF in colors(strip()) and still())
        low = strip()
        assert colors(area(pixmap, LYRICS[0], LYRICS[1], LYRICS[2], 60)) == {0x1A3880}
        publish_text(lines, words(2, "一", "二", "三", "四", "五", "上一句", "手机发来的这一句"))
        v.wait_for(lambda: strip() != low and still())
        assert colors(area(pixmap, LYRICS[0] + 30, LYRICS[1], LYRICS[2] - 60, 60)) != {0x1A3880}
        save(pixmap, "lyrics-phone", *FULL)
        publish_text(lines, words(7))
        v.wait_for(lambda: colors(strip()) == {0x1A3880})
        assert strip(button) != usual
        save(pixmap, "lyrics-state-7", *FULL)
        publish_text(lines, "9\nbroken")   # not understood: nothing
        v.wait_for(lambda: strip(button) == usual)
        publish_text(lines, normal)
        v.wait_for(lambda: strip() == first)

        # Touches on the lyrics belong to the phone.
        told()
        v.root_click(win, 450, 650, left)
        v.wait_for(lambda: any(e.startswith("up ") for e in told()))
        # The button moves them, and hides them after the last place, in this layout only.
        assert dots() == 1
        for where, name in ((LYRICS_LOW, "bottom"), (None, "off")):
            v.root_click(win, *LYRICS_BUTTON, left)
            v.wait_for(lambda: dots() == {"bottom": 2, "off": 0}[name])
            for other in (LYRICS, LYRICS_LOW):
                if other != where:
                    v.wait_for(lambda: colors(strip(other)) == {0x1A3880})
            if where:
                v.wait_for(lambda: 0xFFFFFF in colors(strip(where)) and still(where))
            save(pixmap, f"lyrics-{name}", *FULL)

        pixmap = resized(win, WIDTH, HEIGHT)
        page(p, pixmap, 0x1A3881, home=False)
        v.wait_for(lambda: 0xFFFFFF in colors(strip(NARROW_LYRICS)))
        v.wait_for(lambda: still(NARROW_LYRICS))
        save(pixmap, "lyrics-narrow")
        # The settings page covers them. What the receiver sends meanwhile shows afterwards.
        usual = strip(NARROW_LYRICS)
        publish(b"_ALLPLAY_SETTINGS_REQUEST_V1", 1)
        v.wait_for(lambda: v.pixel(pixmap, 20, 510) == 0xF4F5F6)
        behind = strip(NARROW_LYRICS)
        publish_text(lines, words(1, "a", "b", "上一句", "设置页打开时的这一句", "下一句", "c", "d"))
        v.time.sleep(.3)
        assert strip(NARROW_LYRICS) == behind
        v.root_click(win, 86, 66 + OFFSET, left)
        v.wait_for(lambda: v.pixel(pixmap, 590, 510) == 0x1A3881)
        v.wait_for(lambda: 0xFFFFFF in colors(strip(NARROW_LYRICS)) and still(NARROW_LYRICS))
        assert strip(NARROW_LYRICS) != usual
        publish_text(lines, normal)
        v.wait_for(lambda: strip(NARROW_LYRICS) == usual)
        page(p, pixmap, 0x1A3882, home=True)   # the home screen has cards there
        v.wait_for(lambda: colors(strip(NARROW_LYRICS)) == {0x1A3882})
        save(pixmap, "lyrics-narrow-home")
        page(p, pixmap, 0x1A3883, home=False)
        v.wait_for(lambda: 0xFFFFFF in colors(strip(NARROW_LYRICS)))
        send(p, pixmap, WIDTH, 0x1A3884)   # not recognized: rather nothing
        v.wait_for(lambda: colors(strip(NARROW_LYRICS)) == {0x1A3884})
        page(p, pixmap, 0x1A3885, home=False)
        v.wait_for(lambda: 0xFFFFFF in colors(strip(NARROW_LYRICS)))
        assert dots(True) == 1
        for where, name in ((NARROW_LOW, "bottom"), (None, "off")):
            v.root_click(win, *NARROW_LYRICS_BUTTON, left)
            v.wait_for(lambda: dots(True) == {"bottom": 2, "off": 0}[name])
            for other in (NARROW_LYRICS, NARROW_LOW):
                if other != where:
                    v.wait_for(lambda: colors(strip(other)) == {0x1A3885})
            if where:
                v.wait_for(lambda: 0xFFFFFF in colors(strip(where)) and still(where))
            save(pixmap, f"lyrics-narrow-{name}")

        pixmap = resized(win, *FULL)
        send(p, pixmap, FULL[0], 0x1A3886)
        v.time.sleep(.3)
        assert colors(strip()) == {0x1A3886}   # still hidden here
        v.root_click(win, *LYRICS_BUTTON, left)
        v.wait_for(lambda: 0xFFFFFF in colors(strip()))
        assert p.poll() is None
    # Small letters, nine lines, as an older version saved them: higher than the usual panel.
    publish(b"_ALLPLAY_LYRICS_STYLE_V1", 0, 2, 2)
    publish(b"_ALLPLAY_LYRICS_SETTINGS_V1")   # the button above hid them in the narrow view
    with allplay() as (p, win):
        pixmap = resized(win, *FULL)
        send(p, pixmap, FULL[0], 0x1A3887)
        v.wait_for(lambda: colors(area(pixmap, 300, 427, 300, 12)) != {0x1A3887})
        v.wait_for(lambda: 0xFFFFFF in colors(strip()) and still())
        save(pixmap, "lyrics-nine", *FULL)
        pixmap = resized(win, WIDTH, HEIGHT)
        page(p, pixmap, 0x1A3888, home=False)
        v.wait_for(lambda: 0xFFFFFF in colors(strip_of(pixmap)))
        save(pixmap, "lyrics-narrow-three")
    # On the cover of the phone's player, without a background, which wins over the old choice.
    publish(b"_ALLPLAY_LYRICS_STYLE_V3", 100, 1, 0)
    with allplay() as (p, win):
        for size, bar, cover, low, name in ((FULL, BAR, COVER, LYRICS, "full"),
                                            ((WIDTH, HEIGHT), NARROW_BAR, NARROW_COVER, NARROW_LYRICS, "narrow")):
            pixmap = resized(win, *size)
            page(p, pixmap, 0x1A3889, size=size, bar=bar, home=True)   # and no further frame
            v.wait_for(lambda: 0xFFFFFF in colors(area(pixmap, *cover)))
            # In full screen the progress bar crosses the old lyric position.
            # Allow two rows at each edge for scaling the 1080-row frame.
            x, y, w, h = low
            _, top, _, height = bar
            clear = [low]
            if y < top < y + h:
                end = top + height + 2
                clear = [(x, y, w, top - 2 - y), (x, end, w, y + h - end)]
            v.wait_for(lambda: all(colors(area(pixmap, *rect)) == {0x1A3889} for rect in clear))
            v.time.sleep(.3)
            save(pixmap, f"lyrics-cover-{name}", *size)
            page(p, pixmap, 0x1A388A, size=size)   # the map
            v.wait_for(lambda: 0xFFFFFF in colors(area(pixmap, *low)))
            assert colors(area(pixmap, *cover)) == {0x1A388A}
    # There the button goes through places of its own, the same ones in both layouts.
    publish(b"_ALLPLAY_LYRICS_STYLE_V3")   # a background again, read at the start
    publish(b"_ALLPLAY_LYRICS_STYLE_V1")
    with allplay() as (p, win):
        def edges(rect):
            x, y, w, h = rect
            return [(x + 40, y, w - 80, 3), (x + 40, y + h - 3, w - 80, 3), (x + w - 3, y + 26, 3, h - 52)]

        def outside(rect):
            x, y, w, h = rect
            return [(x + 40, y - 8, w - 80, 3), (x + w + 4, y, 3, h)]

        def showing(where, rgb):
            """The panel fills its area and nothing beside it."""
            v.wait_for(lambda: 0xFFFFFF in colors(strip(where)) and still(where))
            for edge in edges(where):
                assert rgb not in colors(strip(edge)), edge
            for edge in outside(where):
                assert colors(strip(edge)) == {rgb}, edge
        long = words(1, "a", "b", "上一句", "这是一句特别长的歌词用来检查一行放不下的时候会怎样", "下一句", "c", "d")
        for narrow, size, bar, button, low, places in (
                (False, FULL, BAR, LYRICS_BUTTON, LYRICS, (COVER, SPREAD)),
                (True, (WIDTH, HEIGHT), NARROW_BAR, NARROW_LYRICS_BUTTON, NARROW_LYRICS,
                 (NARROW_COVER, NARROW_SPREAD))):
            pixmap = resized(win, *size)
            page(p, pixmap, 0x1A3889, size=size, bar=bar)   # and no further frame
            name = "narrow" if narrow else "full"
            for count, (where, kind) in enumerate(zip(places, ("cover", "spread")), 1):
                v.wait_for(lambda: dots(narrow) == count)
                v.wait_for(lambda: 0xFFFFFF in colors(strip(where)))
                showing(where, 0x1A3889)
                publish_text(lines, long)
                v.time.sleep(.3)
                v.wait_for(lambda: still(where))
                save(pixmap, f"lyrics-{kind}-{name}-long", *size)
                publish_text(lines, normal)
                v.time.sleep(.3)
                v.wait_for(lambda: still(where))
                save(pixmap, f"lyrics-{kind}-{name}", *size)
                v.root_click(win, *button, left)
            v.wait_for(lambda: dots(narrow) == 0)
            for where in places:
                v.wait_for(lambda: 0xFFFFFF not in colors(strip((where[0], where[1], where[2], 50))))
            # Hidden on the player only: the map has its lyrics, on a still picture.
            page(p, pixmap, 0x1A388A, size=size)
            v.wait_for(lambda: 0xFFFFFF in colors(strip(low)))
            assert dots(narrow) == 1
            page(p, pixmap, 0x1A3889, size=size, bar=bar)
            v.wait_for(lambda: dots(narrow) == 0)
            v.root_click(win, *button, left)
            v.wait_for(lambda: dots(narrow) == 1)
        assert p.poll() is None
    publish(b"_ALLPLAY_LYRICS_PLAYER_V1")
    publish(b"_ALLPLAY_LYRICS_STYLE_V3")
    publish(b"_ALLPLAY_LYRICS_STYLE_V1")
    publish(lines)
    publish(b"_ALLPLAY_LYRICS_SETTINGS_V1")
    publish(b"_ALLPLAY_LAYOUT_V1")
    print("OK: lyrics on a still picture, long lines, button per layout, home screen, player")


def main():
    full_screen(True)
    speed_places()
    lyrics()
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
            return v.pixel(pixmap, 1030, round(334 + 80 * row) + 18)

        def told(line):
            while (event := v.next_event(p)) is not None:
                if event.decode() == line:
                    return True
            return False

        def chosen(row):
            return [i for i in range(3) if v.pixel(pixmap, 828 + 100 * i, round(334 + 80 * row) + 20) == ON]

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
        v.wait_for(lambda: chosen(0) == [1] and chosen(1) == [0])   # speed: full screen, side bar
        save(pixmap, "settings-vehicle")
        click(1028, 414)
        v.wait_for(lambda: chosen(1) == [2])
        click(828, 414)
        v.wait_for(lambda: chosen(1) == [0])
        click(828, 334)   # off
        v.wait_for(lambda: chosen(0) == [0])
        click(TABS["music"], 198)
        v.wait_for(lambda: track(0) == ON)   # the media card
        save(pixmap, "settings-music")
        click(1030, 334)
        v.wait_for(lambda: track(0) == OFF)
        assert told("mediacard 0 0")
        click(1030, 334)
        v.wait_for(lambda: track(0) == ON)
        assert told("mediacard 1 0")
        click(1030, 478)   # lyrics
        v.wait_for(lambda: track(1.8) == OFF)
        assert told("lyrics 0 0")
        click(1030, 478)
        v.wait_for(lambda: track(1.8) == ON)
        assert told("lyrics 1 0")
        click(1030, 558)   # half a second later, and back
        v.wait_for(lambda: told("lyrics 1 1"))
        click(850, 558)
        v.wait_for(lambda: told("lyrics 1 0"))

        def drag(start, end):
            for kind, y in ((4, start), (6, end), (5, end)):
                v.root_pointer(win, kind, 500, y, left)
        drag(900, 500)
        row = (1027 - MUSIC_SCROLL - 334) / 80
        v.wait_for(lambda: chosen(row) == [1])   # lines
        # Lines, size and background; the preview above shows them all.
        def sample():
            return area(pixmap, 88, 674 - MUSIC_SCROLL, 1000, 270)
        before = sample()
        click(1028, 1027 - MUSIC_SCROLL)
        v.wait_for(lambda: chosen(row) == [2])
        assert sample() != before
        for y in (1107 - MUSIC_SCROLL, 1187 - MUSIC_SCROLL):
            value, before = area(pixmap, 890, y - 20, 90, 40), sample()
            click(1030, y)
            v.wait_for(lambda: area(pixmap, 890, y - 20, 90, 40) != value)
            assert sample() != before
        save(pixmap, "settings-music-end")
        drag(400, 900)
        v.wait_for(lambda: track(0) == track(1.8) == ON)
        music = area(pixmap, 88, 706, 1000, 130)
        click(TABS["window"], 198)
        v.wait_for(lambda: track(0) == track(1) == ON and area(pixmap, 88, 706, 1000, 130) != music)
        save(pixmap, "settings-window")
        click(1030, 334)   # hide the settings button on the CarPlay screen
        v.wait_for(lambda: track(0) == OFF)
        click(86, 66 + OFFSET)
        v.wait_for(lambda: v.pixel(pixmap, 590, 510) == 0xEEEEEF)
        button = area(pixmap, GEAR[0] - 20, GEAR[1] - 2, 40, 36)   # below the lyrics button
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
        button = area(pixmap, GEAR[0] - 20, GEAR[1] - 2, 40, 36)   # below the lyrics button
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
