# ESP32 Tower Compare

Compares Telstra, Optus and Vodafone where you are standing, on an M5Stack CoreS3: how strongly
each one's towers reach you, roughly how busy they are, and which cells are in earshot. It only
receives. It joins no network and reads nothing but what towers broadcast to every phone.

![Cells heard, and Compare](docs/cells-towers.png)

![Networks and 5G](docs/networks-5g.png)

![Starlink, with a pass decoded as network 505-11](docs/starlink.png)

## How it works

- **Compare** sweeps the blocks of spectrum each carrier uses, about 10 seconds a round. The
  coloured bar is the strongest block, in dB above the noise. The yellow bar is how busy: the
  share of time and spectrum carrying data, over the reference signals a tower always sends.
- **Cells** lists each carrier's frequencies and strength first, then fills in the cells it hears:
  ID, channel width in MHz and antenna ports. A cell sends its ID signal every 5 ms and a snapshot is
  1 ms long, so six evenly spaced snapshots cover every moment. Once a cell is heard its timing is
  known, so the next snapshot is aimed at the short message that gives the width and antennas.
  That message carries a checksum, so what is shown was read correctly. A round takes about
  5 seconds. Cells unheard for a minute go grey.
- **Networks** (press Cells again) reads whose each 4G cell is from the cell itself: 505-01 is
  Telstra, 505-02 Optus and 505-03 Vodafone, and a cell two of them share names both. It also gives
  the area code, and the tower's number and sector. That message comes every 20 ms and lasts 1 ms, so
  the snapshot is aimed at it. The carrier names on the Cells page then come from here, not the lists.
- **5G** (press Cells once more) lists 5G cells in bands 1, 3 and 7. They send their ID only every
  20 ms, and not always mid-channel, so each block takes 27 or 54 snapshots and a first round takes
  minutes. It needs one 4G cell first, to learn the crystal's error. The carrier is from the lists.
- **Starlink** (press Cells a fourth time) stays on the two 5 MHz carriers of Starlink's phone
  service, 2622.5 and 2627.5 MHz, as a pass may last only 20 seconds. It graphs each one's level over
  the last few minutes and logs every pass, naming the cell and network if it can decode them. A
  signal it can't decode is logged only if it lasts, as phones and Wi-Fi close by make bursts. Shift
  is how far off frequency it was, in kHz: a satellite's changes as it moves, a tower's doesn't. It is
  only exact once Cells has heard a tower. Sydney, Melbourne and Brisbane have towers on the block too.
- **Quality** is how far a cell stands above noise and every other tower on its frequency, in dB.
  It says more than power about how well a phone would do: 13 and over is good (green), 0 to 13
  fair (yellow), below 0 poor (red). On made-up signals from 0 to 20 dB it was within about 2 dB.
  Cells near 0 are often missed, so weak ones can read a little high.
- **The third button** changes place: Hobart, Sydney/Melbourne, Brisbane, Perth, Adelaide,
  Canberra or Darwin. The frequencies are in `firmware/src/places.h`.

## What it can't tell you

- Strength is relative, not calibrated dBm.
- Networks has read real towers of all three carriers in Hobart. 5G has been checked on
  made-up signals only.
- Starlink has decoded three cells in Hobart, all on network 505-11, area 9003. Nothing in what they
  send says "satellite": it is taken from the block having no towers there and the cells coming and going.
- Busy is an estimate, from single milliseconds. It was checked against made-up signals, not a
  real tower's figures.
- It covers bands 1, 3 and 7 only, from 1831 to about 2750 MHz (ESP-SDR's measured limit for
  the S3). The low bands that carry furthest (700, 850 and 900 MHz) and most 5G are out of reach.
- A cell ID is the physical one, 0 to 503. Towers reuse them, and it isn't the tower's name.
- Who owns what is from ACMA's
  [register of licences](https://www.acma.gov.au/radiocomms-licence-data), 24 December 2026: both the
  licences and the transmitters registered within 20 km of each capital. Only Hobart has been tried
  on the air. The centre of Telstra's 2659.8 MHz carrier is from there and
  [Gough Lui](https://goughlui.com/page/288/).
- Carriers can share or swap spectrum without the licence changing, so a name is the holder's.
- It goes by city, not state. Outside the capitals the blocks differ, so carriers may be mislabelled.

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
