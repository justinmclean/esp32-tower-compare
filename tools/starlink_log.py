#!/usr/bin/env python3
"""Logs the board's serial output with the time in UTC, for tools/starlink_orbits.py.

    python3 tools/starlink_log.py /dev/cu.usbmodem101 sydney.log

Switches the board to the Starlink page, then writes every line it sends, each starting with the
time it arrived, until Ctrl-C. The "sky:" lines are the readings of each cell's shift.
"""
import datetime
import sys
import time

import serial


def main():
    port, out = sys.argv[1], sys.argv[2]
    s = serial.Serial(port, 115200, timeout=1)
    time.sleep(2)
    s.write(b"starlink\n")
    again = time.time() + 10                 # in case the board was still starting
    with open(out, "a") as f:
        try:
            while True:
                if again and time.time() > again:
                    s.write(b"starlink\n")
                    again = None
                line = s.readline()
                if not line:
                    continue
                now = datetime.datetime.now(datetime.timezone.utc).isoformat(timespec="milliseconds")
                text = line.decode(errors="replace").rstrip()
                f.write(f"{now} {text}\n")
                f.flush()
                if "sky:" in text or " is 505-" in text:
                    print(now, text.split(": ", 1)[-1])
        except KeyboardInterrupt:
            pass


if __name__ == "__main__":
    main()
