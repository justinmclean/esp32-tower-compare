#!/usr/bin/env python3
"""Copies starlink.log off the board's SD card over USB, for tools/starlink_orbits.py.

    python3 tools/get_log.py /dev/cu.usbmodem101 starlink.log
"""
import sys
import time

import serial


def main():
    port, out = sys.argv[1], sys.argv[2]
    s = serial.Serial(port, 115200, timeout=5)
    time.sleep(2)
    s.read(1000000)
    s.write(b"dump\n")
    while s.readline() not in (b"DUMP\n", b""):
        pass
    lines = []
    while True:
        line = s.readline()
        if not line:
            raise SystemExit("The board stopped sending before the end")
        if line == b"END\n":
            break
        lines.append(line)
    with open(out, "wb") as f:
        f.writelines(lines)
    print(f"{len(lines)} lines in {out}")


if __name__ == "__main__":
    main()
