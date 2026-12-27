# ESP32 Tower Compare

Compares Telstra, Optus and Vodafone where you are standing, on an M5Stack CoreS3: how strongly
each one's towers reach you, roughly how busy they are, and which cells are in earshot. It only
receives, and reads nothing but what towers broadcast to every phone.

![Towers, and cells heard](docs/cells-towers.png)

![Networks and 5G](docs/networks-5g.png)

![Starlink, with a pass decoded as network 505-11](docs/starlink.png)

## How it works

- **Compare** sweeps the frequencies each carrier uses, which takes about 10 seconds. The
  coloured bar is the carrier's strongest signal, in dB above the background noise. The yellow
  bar is how busy it is: how much of the time and spectrum is carrying data, rather than just the
  reference signals a tower always sends.
- **Cells** first lists each carrier's frequencies and how strong they are, then adds the cells
  it hears: each one's ID, channel width in MHz and number of antennas. The board listens in
  1 ms snapshots, and a cell sends its ID every 5 ms, so six snapshots spread across 5 ms are
  sure to catch it. Once it has a cell's timing, it times the next snapshot to catch the message
  with the width and antennas. That message has a checksum, so anything shown was read
  correctly. A round takes about 5 seconds, and cells not heard for a minute turn grey.
- **Networks** (press Cells again) shows whose each 4G cell is, read from the cell itself:
  505-01 is Telstra, 505-02 Optus and 505-03 Vodafone, and a cell shared by two carriers shows
  both. It also shows the area code and the tower's number and sector. The message comes once
  every 20 ms and lasts 1 ms, so the board times its snapshot to land on it. Once a cell has been
  read, the Cells page uses this name instead of the licence list.
- **5G** (press Cells once more) lists 5G cells in bands 1, 3 and 7. A 5G cell sends its ID only
  once every 20 ms, and not always in the middle of its channel, so each block of spectrum takes
  27 or 54 snapshots and the first round takes minutes. It needs to hear one 4G cell first, to
  measure how far off the board's crystal is. The carrier name comes from the licence list.
- **Starlink** (press Cells a fourth time) listens only on the two 5 MHz channels of Starlink's
  phone service, 2622.5 and 2627.5 MHz, because a satellite may be in view for only 20 seconds.
  It graphs each channel's level over the last few minutes and logs every pass, with the cell and
  network if it can decode them. A signal it can't decode is logged only if it lasts, because
  phones and Wi-Fi nearby make short bursts. Shift is how far off frequency the signal was, in
  kHz: a satellite's shift changes as it moves, a tower's doesn't. Shift is only exact once Cells
  has heard a tower. Sydney, Melbourne and Brisbane also have towers on these frequencies.
- **Quality** is how far a cell stands above the noise and any other tower on the same
  frequency, in dB. It's a better guide than power to how well a phone would work: 13 and over is
  good (green), 0 to 13 fair (yellow) and below 0 poor (red). Cells near 0 are often missed, so
  weak cells can read a little high.
- **The third button** changes city: Hobart, Sydney/Melbourne, Brisbane, Perth, Adelaide,
  Canberra or Darwin. Each city's frequencies are in `firmware/src/places.h`.

## What it can't tell you

- Strength is relative, not calibrated dBm.
- Nothing Starlink's cells send says "satellite". They're taken to be satellites because they
  come and go, on frequencies no towers nearby use.
- It covers bands 1, 3 and 7 only, from about 1.8 to 2.7 GHz. The low bands that reach furthest
  (700, 850 and 900 MHz) and most 5G are out of reach.
- The cell ID is the physical cell ID, 0 to 503. Towers reuse these numbers, so it doesn't
  identify a tower.
- Which carrier holds which frequencies comes from ACMA's
  [register of licences](https://www.acma.gov.au/radiocomms-licence-data), as at 24 December 2026:
  the licences, and the transmitters registered within 20 km of each capital.

## Run it

Needs [PlatformIO](https://platformio.org). From `firmware/`:

```bash
pio run -t upload
```

Over serial, `compare`, `cells`, `networks`, `5g`, `starlink`, `place` and `log` do what they say, `shot` sends the screen to
`tools/screenshot.py`, and `iq 2121` sends 1 ms of raw samples at that frequency.

The tests in `test/` run on a computer. The command for each is at the top of the file.

## ESP-IDF version

Keep ESP-IDF at 5.5.5, as set in `platformio.ini`. The receiver uses undocumented parts of
Espressif's radio library, which can change between versions without notice, and 5.5.5 is the
version ESP-SDR was written for. On another version it may build but not receive.

## Licence

GPL version 3 (`LICENSE`), because the receiver code comes from
[ESP-SDR](https://github.com/ESPARGOS/esp-sdr) (commit `3ab3b65`). The network reader borrows from Keven
Crick's [esp32-space-observatory](https://github.com/Keven-Crick/esp32-space-observatory), also GPL version 3.
