#!/usr/bin/env python3
"""Checks each Starlink pass against the satellites overhead: by its ID, and by its shift.

    python3 tools/starlink_orbits.py starlink.log -33.87 151.21 [--tle starlink.tle]

Reads starlink.log from the SD card (tools/get_log.py) and the latitude and longitude. Needs
skyfield (pip install skyfield). The orbits come from CelesTrak and are saved beside the log, so a
second run needs no network; take them within a day or two of the log.

A pass is one cell on one channel, with no gap over a minute. Where the board decoded the cell's
IDs, the number it logs as "tower" is the satellite's own number: STARLINK-<number> should be in
view all through the pass. That check needs no crystal calibration, so it comes first, and the
shift is only fitted for passes without an ID. For each satellite in view all
through a pass it fits the shifts two ways: the satellite's own shift plus a constant (the board's
crystal error left over), and a share of it plus a constant. A satellite that corrects its frequency
for the middle of its beam leaves only a share of its shift where you stand, so the second fit
can match where the first can't. Fewer than four readings can't tell much either way.
"""
import argparse
import datetime
import os
import re
import urllib.request

import numpy as np
from skyfield.api import EarthSatellite, load, wgs84

CELESTRAK = "https://celestrak.org/NORAD/elements/gp.php?GROUP=starlink&FORMAT=tle"
LIGHT = 299792458.0
GAP = 60          # seconds without a reading that end a pass
SHOW = 5          # satellites listed a pass

SKY = re.compile(r"^(\S+) .*sky: ([\d.]+) MHz cell (\d+), shift (-?\d+) Hz, crystal (-?[\d.]+) ppm (\w+), (-?[\d.]+) dB")
NET = re.compile(r"^(\S+) .*?([\d.]+) MHz cell (\d+) is (\d+-\d+)(?:.*?tower (\d+) sector (\d+))?")


def read_log(path):
    readings, networks = [], []
    for line in open(path, errors="replace"):
        m = SKY.search(line)
        if m:
            t = datetime.datetime.fromisoformat(m[1])
            readings.append((t, float(m[2]), int(m[3]), float(m[4]), m[6] == "known", float(m[7])))
            continue
        m = NET.search(line)
        if m:
            t = datetime.datetime.fromisoformat(m[1])
            networks.append((t, float(m[2]), int(m[3]), m[4], m[5] and int(m[5]), m[6] and int(m[6])))
    return readings, networks


def passes(readings):
    open_, done = {}, []
    for r in sorted(readings):
        key = (r[1], r[2])
        p = open_.get(key)
        if p and (r[0] - p[-1][0]).total_seconds() > GAP:
            done.append(p)
            p = None
        if not p:
            p = open_[key] = []
        p.append(r)
    return done + list(open_.values())


def orbits(log, given):
    path = given or os.path.join(os.path.dirname(os.path.abspath(log)), "starlink.tle")
    if not os.path.exists(path):
        print("Fetching Starlink orbits from CelesTrak")
        urllib.request.urlretrieve(CELESTRAK, path)
    ts = load.timescale()
    lines = [l.rstrip() for l in open(path) if l.strip()]
    sats = [EarthSatellite(lines[i + 1], lines[i + 2], lines[i].strip(), ts) for i in range(0, len(lines) - 2, 3)]
    return ts, sats


def decoded(networks, p):
    """The network line for this pass: same channel and cell, within a minute of it."""
    start, end = p[0][0], p[-1][0]
    for t, mhz, cell, net, sat, sector in networks:
        if (mhz, cell) == (p[0][1], p[0][2]) and (start - t).total_seconds() <= GAP and (t - end).total_seconds() <= GAP:
            return net, sat, sector
    return None, None, None


def by_number(sats, number):
    pattern = re.compile(rf"STARLINK-{number}(\s|$)")
    return next((s for s in sats if pattern.match(s.name)), None)


def fit(measured, predicted, scaled):
    """Least squares measured = a + b * predicted; b is 1, or free between 0 and 1. Returns b and rms."""
    if scaled and np.ptp(predicted) > 0:
        b = np.clip(np.polyfit(predicted, measured, 1)[0], 0, 1)
    else:
        b = 1.0
    a = np.mean(measured - b * predicted)
    return b, float(np.sqrt(np.mean((measured - a - b * predicted) ** 2)))


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("log")
    ap.add_argument("lat", type=float)
    ap.add_argument("lon", type=float)
    ap.add_argument("--height", type=float, default=0, help="metres above sea level")
    ap.add_argument("--tle", help="a file of Starlink orbits instead of CelesTrak's")
    args = ap.parse_args()

    readings, networks = read_log(args.log)
    if not readings:
        raise SystemExit("No sky: lines in the log")
    ts, sats = orbits(args.log, args.tle)
    here = wgs84.latlon(args.lat, args.lon, args.height)
    epochs = [s.epoch.utc_datetime() for s in sats]
    newest = max(epochs)

    with_id = in_view = 0
    for p in passes(readings):
        t0, mhz, cell = p[0][0], p[0][1], p[0][2]
        when = [r[0] for r in p]
        measured = np.array([r[3] for r in p])
        lasted = (when[-1] - t0).total_seconds()
        net, number, sector = decoded(networks, p)
        print(f"\n{mhz} MHz cell {cell}, {t0:%Y-%m-%d %H:%M:%S} UTC for {lasted:.0f} s, {len(p)} readings, "
              f"shift {measured.min() / 1000:+.1f} to {measured.max() / 1000:+.1f} kHz, {net or 'network not read'}")
        if number:
            with_id += 1
            s = by_number(sats, number)
            if not s:
                print(f"  Its ID says satellite {number}, sector {sector}, but there is no STARLINK-{number} in the orbits.")
            else:
                alt = (s - here).at(ts.from_datetimes(when)).altaz()[0].degrees
                if alt.min() > 0:
                    in_view += 1
                    print(f"  Its ID says {s.name}, sector {sector}: in view all through it, "
                          f"at {alt.min():.0f} to {alt.max():.0f}° elevation. A match.")
                    continue
                print(f"  Its ID says {s.name}, sector {sector}, but that is at {alt.min():.0f} to {alt.max():.0f}° "
                      f"elevation, not in view all through it. Checking the shift instead.")
        if not all(r[4] for r in p):
            print("  The crystal error was a guess for some readings: hear a tower on Cells first.")
        if abs((newest - t0).total_seconds()) > 3 * 86400:
            print("  The orbits are more than three days from this pass, so the fits may be off.")
        if len(p) < 3:
            print("  Too few readings to compare.")
            continue

        t = ts.from_datetimes(when)
        middle = ts.from_datetime(when[len(when) // 2])
        rows = []
        for s in sats:
            if (s - here).at(middle).altaz()[0].degrees <= 0:
                continue
            alt, _, _, _, _, rate = (s - here).at(t).frame_latlon_and_rates(here)
            if alt.degrees.min() <= 0:
                continue
            predicted = -mhz * 1e6 * rate.m_per_s / LIGHT
            _, plain = fit(measured, predicted, False)
            b, share = fit(measured, predicted, len(p) >= 4)
            rows.append((share, plain, b, s.name, alt.degrees, predicted))
        if not rows:
            print("  No Starlink satellite was in view all through it.")
            continue
        print(f"  {len(rows)} satellites in view all through it.")
        by_plain = sorted(rows, key=lambda r: r[1])
        by_share = sorted(rows)
        if len(rows) > 1 and by_plain[0][1] * 3 < by_plain[1][1]:
            print(f"  Its shift matches {by_plain[0][3]}'s as it is, and no other satellite's.")
            by_share = by_plain
        elif by_share[0][2] < 0.02:
            print("  Its shift barely changed, like a tower's: no satellite matches.")
        elif len(rows) > 1 and by_share[0][0] * 1.5 < by_share[1][0]:
            print(f"  Its shift matches {by_share[0][2]:.2f} of {by_share[0][3]}'s, and no other satellite's as well.")
        else:
            print("  Several satellites fit about as well as each other, so none stands out.")
        print("  Best fits:")
        for share, plain, b, name, alt, predicted in by_share[:SHOW]:
            print(f"  {name:<16} elevation {alt.min():.0f} to {alt.max():.0f}°, its shift "
                  f"{predicted[0] / 1000:+.1f} to {predicted[-1] / 1000:+.1f} kHz: "
                  f"{plain / 1000:.2f} kHz off as is, {share / 1000:.2f} kHz off with {b:.2f} of it")

    if with_id:
        print(f"\n{with_id} passes had an ID; for {in_view} of them that satellite was in view all through the pass.")


if __name__ == "__main__":
    main()
