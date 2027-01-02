"""The lyrics go when the phone disconnects, and the next connection starts without them.

python3 test_lyrics_reconnect.py <directory with test-receiver-touch and fake_phone>
"""
import base64
from pathlib import Path
import re
import subprocess as sp
import sys
import tempfile
import time
import zlib

from test_receiver_touch import receiver, wait_for

# Four blue key frames of 1920x1080, raw H.264.
VIDEO = (
    "eNpjYGBgTE8R0Fizg5/B5c8OjgYGBmYGIMHPxACUyXjHfxpIpXa0sOx/8p/1wa/GxsIw+9ufVmqfFP++d9JrhZfx3Znlj1fXtBd9"
    "s3onANKLhBj/GVXOrTy4+hffQwWoIN8DBgY2kDqmdyAiAKTqDogFFjvBwMBSwMDA+oGBgfsAA4MgSIcSmqGjiBjEdJ+BuIhtYtQf"
    "jdihFLH3GEZz7GiOHY3YIZRjAfxQs/k="
)


def main(binaries):
    with tempfile.TemporaryDirectory() as directory:
        logs = Path(directory)
        sample, server = logs / "blue.h264", logs / "receiver.log"
        sample.write_bytes(zlib.decompress(base64.b64decode(VIDEO)))
        with server.open("wb") as err, receiver(binaries, err) as rx:
            def send(line):
                rx.stdin.write(line.encode() + b"\n")
                rx.stdin.flush()

            def shown():
                return re.findall(r"test lyrics state=(\d+) song=(.*)", server.read_text(errors="replace"))

            port = wait_for(server, r"Receiver ready: ifname=lo .*port=(\d+)")
            send("lyrics 1 0")
            for number in (1, 2):
                log = logs / f"phone{number}.log"
                with log.open("wb") as out, sp.Popen(
                    [binaries / "fake_phone", "--port", port, "--h264", sample,
                     "--frames", "3", "--no-touch", "--hold-ms", "1500"], stdout=out, stderr=sp.STDOUT,
                ) as phone:
                    wait_for(log, "holding last frame")
                    wait_for(server, "Screen stream: phone connected", number)
                    time.sleep(.4)
                    # Nothing left of the previous connection.
                    assert shown()[-1] == ("0", ""), shown()
                    send(f"test-song {number} 0")
                    wait_for(server, rf"test lyrics state=[1-9] song=Song {number} · Artist")
                    assert phone.wait(timeout=6) == 0, log.read_text(errors="replace")
                wait_for(server, "video decoded=", number)
                deadline = time.monotonic() + 3
                while shown()[-1] != ("0", "") and time.monotonic() < deadline:
                    time.sleep(.02)
                assert shown()[-1] == ("0", ""), shown()
            rx.stdin.close()
            assert rx.wait(timeout=5) == 0, server.read_text(errors="replace")
    print("OK: lyrics end with the connection and do not come back with the next one")


if __name__ == "__main__":
    main(Path(sys.argv[1]))
