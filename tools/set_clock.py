#!/usr/bin/env python3
"""Sets the board's clock from this computer, for the Starlink log on the SD card.

    python3 tools/set_clock.py /dev/cu.usbmodem101

The clock runs on the board's battery and holds local time, as birdsong expects. The board also
stores how far that is from UTC, so this is needed once, and again when daylight saving changes.
"""
import sys
import time

import serial


def main():
    s = serial.Serial(sys.argv[1], 115200, timeout=1)
    time.sleep(2)
    s.read(1000000)
    time.sleep(1 - time.time() % 1)          # on a whole second, as the clock counts in seconds
    now = round(time.time())
    offset = time.localtime(now).tm_gmtoff      # local time ahead of UTC, as the clock holds local time
    s.write(f"time {now} {offset}\n".encode())
    end = time.time() + 5
    while time.time() < end:
        line = s.readline().decode(errors="replace")
        if "clock:" in line:
            print(line.split("clock:", 1)[1].strip())
            return
    raise SystemExit("No answer from the board")


if __name__ == "__main__":
    main()
