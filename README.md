# ESP32 Tower Compare

Compares Telstra, Optus and Vodafone where you are standing, on an M5Stack CoreS3: how strongly
each one's towers reach you, roughly how busy they are, which cells are in earshot, and how busy
phones nearby are. It only receives, and reads nothing but what towers broadcast to every phone.
Everything runs on the board: it captures, decodes the towers' messages and draws the results
itself, with no computer or browser.

![Towers, 4G cells, networks, 5G cells, a Starlink pass and phones nearby](docs/screens.png)

## How it works

- **Compare** sweeps the frequencies each carrier uses, which takes about 10 seconds. The coloured
  bar is the carrier's strongest signal, in dB above the background noise. The yellow bar is how
  busy it is: how much of the time and spectrum is carrying data, rather than just the reference
  signals a tower always sends.
- **Cells** first lists each carrier's frequencies and how strong they are, then adds the cells it
  hears: each one's ID, channel width in MHz and number of antennas. The board listens in 1 ms
  snapshots, and a cell sends its ID every 5 ms, so six snapshots spread across 5 ms catch it.
  Once it has a cell's timing, it times the next snapshot to catch the message with the width and
  antennas. That message has a checksum, so a misread is thrown away. Cells not heard for a minute
  turn grey. Quality is how far a cell stands above the noise and any other tower on the same
  frequency, in dB: 13 and over is good (green), 0 to 13 fair (yellow) and below 0 poor (red).
  Cells near 0 are often missed, so weak cells can read a little high.
- **Networks** (press Cells again) shows whose each 4G cell is, read from the cell itself: 505-01
  is Telstra, 505-02 Optus and 505-03 Vodafone, and a cell shared by two carriers shows both. It
  also shows the area code and the tower's number and sector. The message comes once every 20 ms
  and lasts 1 ms, so the board times its snapshot to land on it. Once a cell has been read, the
  Cells page uses this name instead of the licence list.
- **5G** (press Cells once more) lists 5G cells in bands 1, 3 and 7. A 5G cell sends its ID only
  once every 20 ms, and not always in the middle of its channel, so each block of spectrum takes
  27 or 54 snapshots. It needs to hear one 4G cell first, to measure how far off the board's
  crystal is. The carrier name comes from the licence list. Quality is as on the Cells page.
- **Starlink** (press Cells a fourth time) listens only on the two 5 MHz channels of Starlink's
  phone service, 2622.5 and 2627.5 MHz, because a satellite may be in view for only 20 seconds. It
  graphs each channel's level over the last few minutes and logs every pass, with the cell and
  network if it can decode them. A signal it can't decode is logged only if it lasts. Shift is how
  far off frequency the signal was, in kHz: a satellite's shift changes as it moves, a tower's
  doesn't. Shift is only exact once Cells has heard a tower. Sydney, Melbourne and Brisbane also
  have towers on these frequencies, on one 10 MHz carrier with network 505-01. The satellites send
  505-11 on 5 MHz carriers, so the two can still be told apart. Indoors in Hobart, where no towers
  use these frequencies, it decoded several 505-11 cells, and outdoors in Sydney it logged eight
  passes from six cells in about five minutes, all 505-11.
- **Phones nearby** (press Cells a fifth time) listens to phones instead of towers, on the
  frequencies phones send on in bands 1 and 7. For each carrier it shows whether its phones are
  quiet, sending some or busy, the latest burst's frequency, strength and age, and a graph of the
  last few minutes, newest on the right. It listens on seven frequencies in turn, about 2 seconds
  a pass, and takes a few seconds to learn the background first. "2+ phones" means at least two
  were sending in the same instant, seen twice in the last 10 passes. It is the fewest that explain
  what was seen, not a total.

The third button changes city. It starts at Sydney/Melbourne, then goes to Brisbane, Perth,
Adelaide, Canberra, Darwin and Hobart. Each city's frequencies are in `firmware/src/places.h`, and
the frequencies phones send on are in `firmware/src/phones.cpp`. Which carrier holds which
frequencies comes from ACMA's [register of licences](https://www.acma.gov.au/radiocomms-licence-data),
as at 24 December 2026: the licences, and the transmitters registered within 20 km of each capital.

## What it can't tell you

- Strength is relative, not calibrated dBm.
- Nothing Starlink's cells send says "satellite". They're taken to be satellites because they
  send network 505-11 on 5 MHz carriers, where towers send 505-01, and they come and go with a
  shift that changes.
- It covers bands 1, 3 and 7 only, from about 1.8 to 2.7 GHz. The low bands that reach furthest
  (700, 850 and 900 MHz) and most 5G are out of reach.
- Phones nearby can't hear phones sending on band 3, the low bands or most 5G, or phones using
  Wi-Fi. It never tells phones apart: it only sees that something is sending. A phone right next
  to the board can overload it, and the page then warns that other carriers may show ghosts.
- The cell ID is the physical cell ID, 0 to 503. Towers reuse these numbers, so it doesn't
  identify a tower.

## Run it

Needs [PlatformIO](https://platformio.org). From `firmware/`:

```bash
pio run -t upload
```

Over serial, `compare`, `cells`, `networks`, `5g`, `starlink`, `phones`, `place` and `log` do what
they say, `time` shows the clock, `dump` sends `starlink.log`, `shot` sends the screen to
`tools/screenshot.py`, and `iq 2121` sends 1 ms of raw samples at that frequency.

With an SD card in, the Starlink page saves every reading of a cell's shift and network to
`starlink.log` on the card, with the time in UTC. Set the board's clock once first, and hear a tower
on Cells before Starlink, so the shifts are exact. Until the clock is set, the page says so instead
of saving. The tools need `pip install pyserial skyfield`.

```bash
python3 tools/set_clock.py /dev/cu.usbmodem101
python3 tools/get_log.py /dev/cu.usbmodem101 starlink.log
python3 tools/starlink_orbits.py starlink.log -33.87 151.21
```

The clock holds local time, and the board stores how far that is from UTC, so run `set_clock.py`
again when daylight saving changes. `get_log.py` copies the log off the card over USB, or take the
card out. `starlink_orbits.py` takes the latitude and longitude where you stood and compares each
pass with the satellites' orbits from [CelesTrak](https://celestrak.org). Where a cell's IDs were
decoded, the number logged as "tower" is the satellite's own: it checks that STARLINK-<number> was in
view all through the pass. In a log from Sydney, all 25 passes with an ID matched a direct-to-cell
satellite 23 to 63° above the horizon. For passes without an ID it lists the satellites whose shift
fits best, as it is and with only a share of it, since a satellite that corrects its frequency for
the middle of its beam leaves only a share where you stand.

The tests in `test/` run on a computer. The command for each is at the top of the file.

## ESP-IDF version

Keep ESP-IDF at 5.5.5, as set in `platformio.ini`. The receiver calls undocumented functions in
Espressif's ESP32-S3 radio library, and 5.5.5 has exactly the same library files as the ESP-IDF
version ESP-SDR uses.

## Licence

GPL version 3 (`LICENSE`), because the receiver code comes from
[ESP-SDR](https://github.com/ESPARGOS/esp-sdr) (commit `3ab3b65`). The network reader borrows from Keven
Crick's [esp32-space-observatory](https://github.com/Keven-Crick/esp32-space-observatory), also GPL version 3.
