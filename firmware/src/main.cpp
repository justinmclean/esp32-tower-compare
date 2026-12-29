// Compares Telstra, Optus and Vodafone on the M5Stack CoreS3 / CoreS3 SE: how strongly each
// one's towers reach you, about how busy they are, and which cells are in earshot. Receive only.
// It never joins a network, and decodes only what towers broadcast to every phone: cell IDs,
// width, antennas, and the network, area and tower numbers.
//
// Compare sweeps the blocks each carrier holds here (places.h). Cells listens on the same
// blocks for the sync signals of LTE cells (lte.h) and then reads whose they are (network.h).
// Pressing Cells again shows that, again shows 5G cells (nr.h), again watches for Starlink
// (starlink.h), and again shows how busy phones nearby are (phones.h). The screen is idle while
// the radio listens.
//
// Serial: "compare", "cells", "networks", "5g", "starlink", "phones", "place" and "log", and "shot" saves the
// screen (tools/screenshot.py).
#include <M5Unified.h>
#include <sys/time.h>
#include <unistd.h>
#include <cstdarg>
#include <cstring>
#include <ctime>
#include <vector>
#include "activity.h"
#include "driver/sdspi_host.h"
#include "driver/usb_serial_jtag.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_vfs_fat.h"
#include "lte.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "network.h"
#include "nr.h"
#include "phones.h"
#include "places.h"
#include "receiver.h"
#include "sdmmc_cmd.h"
#include "screen.h"
#include "soc/soc.h"
#include "soc/usb_serial_jtag_reg.h"
#include "spectrum.h"
#include "starlink.h"

static const char *TAG = "towers";
static M5Canvas canvas(&M5.Display);
enum Page { COMPARE_PAGE, CELLS_PAGE, NETWORKS_PAGE, FIVE_G_PAGE, STARLINK_PAGE, PHONES_PAGE };
static Page page;
static bool logging;
static int place;
static bool restart;                         // the page or place changed: start the round again
static int64_t seconds() { return esp_timer_get_time() / 1000000; }

// ---- gain and noise -------------------------------------------------------------------------
// Every block is measured at one fixed gain, so they compare. It drops if anything overloads.
static unsigned gain;
static float noise;                          // dBFS in one bin, on a quiet frequency
static int loudest;                          // the largest sample this round, of 511

static int64_t capturedAt;                   // when the last snapshot started, in us

static const uint32_t *capture(unsigned n, receiver_rate_t rate, int64_t when = 0) {
  M5.Display.waitDisplay();
  const uint32_t *s = receiver_capture_at(n, rate, when, &capturedAt);
  if (!s) {
    ESP_LOGW(TAG, "capture failed");
    return nullptr;
  }
  int clipped = 0;
  for (unsigned i = 0; i < n; i++) {
    int v = std::max(abs(receiver_i(s[i])), abs(receiver_q(s[i])));
    loudest = std::max(loudest, v);
    clipped += v >= 510;
  }
  if (clipped > (int)n / 1000 && gain >= 4) {
    gain -= 4;
    receiver_gain_manual(gain);
    ESP_LOGI(TAG, "overloaded: gain down to %u", gain);
    restart = true;
    return nullptr;
  }
  return s;
}

static void poll();
static Activity activity;

// Fills activity from the tuned frequency, over from to to MHz either side of it.
static bool measure(float from, float to) {
  static uint32_t power[SPECTRUM_BINS];
  activity.begin(from, to);
  for (int s = 0; s < Activity::SNAPSHOTS && !restart; s++) {
    const uint32_t *samples = capture(RECEIVER_MAX_SAMPLES, RECEIVER_40_MSPS);
    if (!samples) continue;
    activity.fresh();
    for (unsigned at = 0; at + SPECTRUM_BINS <= RECEIVER_MAX_SAMPLES; at += SPECTRUM_BINS) {
      spectrum_power(samples + at, !s && !at, power);
      activity.add(power);
    }
    poll();
    vTaskDelay(1);
  }
  return !restart;
}

// The quietest of a few frequencies no carrier uses, at the gain in use.
static bool measureNoise() {
  float least = 0;
  for (unsigned mhz : {2230u, 2265u, 2720u}) {
    receiver_tune(mhz);
    if (!measure(-6, 6)) return false;
    least = std::min(least, activity.median());
  }
  noise = least;
  return true;
}

static void adjustGain() {                   // between rounds
  if (loudest < 130 && gain + 2 <= receiver_gain_max()) receiver_gain_manual(gain += 2);
  loudest = 0;
}

// ---- compare --------------------------------------------------------------------------------
static BlockView blocks[16];
static int blockCount;

// ---- saving to the SD card -------------------------------------------------------------------
// Starlink's readings go to starlink.log on the card, each line starting with the time in UTC, for
// tools/starlink_orbits.py. The board's clock runs on its battery and, as birdsong keeps it, holds
// local time. tools/set_clock.py sets it and stores how far local time is from UTC, here in NVS.
static FILE *saved;                          // the log, or null with no card
static bool clockSet;                        // the system time is UTC

static void save(const char *fmt, ...) {
  if (!saved || !clockSet) return;
  timeval tv;
  gettimeofday(&tv, nullptr);
  tm t;
  gmtime_r(&tv.tv_sec, &t);
  char when[24];
  strftime(when, sizeof when, "%Y-%m-%dT%H:%M:%S", &t);
  fprintf(saved, "%s.%03d+00:00 ", when, (int)(tv.tv_usec / 1000));
  va_list ap;
  va_start(ap, fmt);
  vfprintf(saved, fmt, ap);
  va_end(ap);
  fputc('\n', saved);
  fflush(saved);
  fsync(fileno(saved));                      // the board may be switched off at any moment
}

// Seconds that local time is ahead of UTC, as set_clock.py last stored it.
static bool readOffset(int32_t *offset) {
  nvs_handle_t h;
  if (nvs_open("towers", NVS_READONLY, &h) != ESP_OK) return false;
  bool ok = nvs_get_i32(h, "utc_offset", offset) == ESP_OK;
  nvs_close(h);
  return ok;
}

// The clock counts whole seconds, so this waits for the next one to begin. With no TZ set, mktime
// and gmtime treat the clock's local time as written.
static void clockBegin() {
  int32_t offset;
  if (!M5.Rtc.isEnabled() || M5.Rtc.getVoltLow() || !readOffset(&offset)) return;
  m5::rtc_datetime_t first = M5.Rtc.getDateTime(), now = first;
  const int64_t until = esp_timer_get_time() + 1100000;
  while (now.time.seconds == first.time.seconds && esp_timer_get_time() < until) {
    vTaskDelay(1);
    now = M5.Rtc.getDateTime();
  }
  if (now.date.year < 2026) return;
  tm t = now.get_tm();
  timeval tv = {mktime(&t) - offset, 0};
  settimeofday(&tv, nullptr);
  clockSet = true;
}

static void setClock(time_t utc, int32_t offset) {
  nvs_handle_t h;
  if (nvs_open("towers", NVS_READWRITE, &h) != ESP_OK) return;
  bool ok = nvs_set_i32(h, "utc_offset", offset) == ESP_OK && nvs_commit(h) == ESP_OK;
  nvs_close(h);
  if (!ok) return;
  timeval tv = {utc, 0};
  settimeofday(&tv, nullptr);
  const time_t local = utc + offset;
  tm t;
  gmtime_r(&local, &t);
  M5.Rtc.setDateTime(&t);
  clockSet = true;
}

// The card shares the screen's SPI bus, with its own chip select.
static void sdBegin() {
  sdmmc_host_t host = SDSPI_HOST_DEFAULT();
  host.slot = SPI2_HOST;
  sdspi_device_config_t dev = SDSPI_DEVICE_CONFIG_DEFAULT();
  dev.gpio_cs = (gpio_num_t)M5.getPin(m5::pin_name_t::sd_spi_cs);
  dev.host_id = SPI2_HOST;
  esp_vfs_fat_sdmmc_mount_config_t mount = {};
  mount.max_files = 2;                       // the log, and a copy being sent
  sdmmc_card_t *card;
  if (esp_vfs_fat_sdspi_mount("/sd", &host, &dev, &mount, &card) == ESP_OK) saved = fopen("/sd/starlink.log", "a");
}

static void logClock() {
  time_t now = time(nullptr);
  tm t;
  gmtime_r(&now, &t);
  char when[24];
  strftime(when, sizeof when, "%Y-%m-%d %H:%M:%S", &t);
  ESP_LOGI(TAG, "clock: %s%s, card: %s", clockSet ? when : "not set", clockSet ? " UTC" : "", saved ? "saving to starlink.log" : "none");
}

// Sends starlink.log over USB for tools/get_log.py, between DUMP and END lines.
static void sendAll(const void *data, size_t n);
static void dump() {
  esp_log_level_set("*", ESP_LOG_NONE);      // a log line would land in the file
  sendAll("DUMP\n", 5);
  FILE *f = saved ? fopen("/sd/starlink.log", "r") : nullptr;
  char s[256];
  for (size_t n; f && (n = fread(s, 1, sizeof s, f)) > 0;) sendAll(s, n);
  if (f) fclose(f);
  sendAll("END\n", 4);
  esp_log_level_set("*", ESP_LOG_INFO);
}

static void usePlace(int p) {
  place = p;
  save("place: %s", PLACES[p].name);
  blockCount = PLACES[p].count;
  for (int i = 0; i < blockCount; i++) blocks[i] = {&PLACES[p].blocks[i], false, 0, 0};
}

static void drawCompare(int mhz) {
  screenCompare(canvas, PLACES[place].name, blocks, blockCount, mhz);
  canvas.pushSprite(0, 0);
}

static unsigned centreOf(const Block &b) {
  return std::clamp((unsigned)(b.from + b.to) / 2, RECEIVER_MIN_MHZ, RECEIVER_MAX_MHZ);
}

static void drawRound(int mhz);

static void compareRound() {
  for (int i = 0; i < blockCount && !restart; i++) {
    BlockView &v = blocks[i];
    const Block &b = *v.block;
    unsigned mhz = centreOf(b);
    drawRound(mhz);
    receiver_tune(mhz);
    // Keep to the middle of the filter, and off the guard band at each edge.
    float from = std::max(b.from + 0.6f - mhz, -8.5f), to = std::min(b.to - 0.6f - mhz, 8.5f);
    if (!measure(from, to)) return;
    Activity::Result r = activity.result(noise);
    v.strength = v.measured ? 0.5f * (v.strength + r.strength) : r.strength;
    v.busy = v.measured && v.busy >= 0 && r.busy >= 0 ? 0.5f * (v.busy + r.busy) : r.busy;
    v.measured = true;
    if (logging)
      ESP_LOGI(TAG, "%-8s B%d %d-%d: %.1f dB, busy %.2f", CARRIER_NAMES[b.carrier], b.band, b.from, b.to, r.strength, r.busy);
  }
}

// ---- cells ----------------------------------------------------------------------------------
struct Heard {
  const Block *block;
  int khz;
  int id;
  float strength;
  float quality;
  int hits;
  int64_t last;                              // seconds
  float offsetHz;                            // from where it should be, by our crystal
  int64_t frame;                             // when one of its 10 ms frames sent its PSS, in us
  LteInfo info;
  int64_t read;                              // when the frame that info.frame numbers sent its PSS
  NetworkInfo net;
  int tries;                                 // at reading net
};
static std::vector<Heard> heard;             // an ID counts once it has been heard twice
static std::vector<Heard> sky;               // the same, on the Starlink page: those move, so they say nothing of the crystal
static float crystal;                        // error in parts per million, once a cell has shown it
static bool crystalKnown;
static int64_t crystalChecked;               // when it was learned, or last heard to be right
static const int SWEEP = 6, AIMED = 8;       // snapshots a stop: to find cells, and at most to read them
static const int AIM_US = 300;               // how far into an aimed snapshot the PSS should fall

// A clear cell: from here, search only near its error.
static void learnCrystal(const LteCell &c, int khz) {
  if (c.quality <= 0.45f) return;
  crystal = c.offsetHz / (khz / 1000.0f);
  crystalKnown = true;
  crystalChecked = seconds();
}

static void hear(std::vector<Heard> &heard, const Block &b, int khz, const LteCell &c) {
  const bool moves = &heard == &sky;
  // The sync signal is 0.93 MHz wide, and one bin of noise stands for 40 / 512 MHz, less the window's 1.5.
  float strength = c.dbfs - (noise + 10 * log10f(0.93f / 40 * SPECTRUM_BINS / 1.5f));
  int64_t frame = capturedAt + (int64_t)c.at + (c.second ? 5000 : 0);
  bool read = c.info.mhz > 0;                // its check passed, so there is no doubt about this one
  // Every reading of a satellite's shift, always, on serial and the card, for tools/starlink_orbits.py.
  if (moves) {
    char s[96];
    snprintf(s, sizeof s, "sky: %.1f MHz cell %d, shift %.0f Hz, crystal %.2f ppm %s, %.1f dB", khz / 1000.0f, c.id,
             c.offsetHz - crystal * khz / 1000, crystal, crystalKnown ? "known" : "guessed", strength);
    ESP_LOGI(TAG, "%s", s);
    save("%s", s);
  }
  for (Heard &h : heard) {
    if (h.id != c.id || h.khz != khz) continue;
    h.frame = frame;
    if (read) {
      if (logging && !h.info.ports)
        ESP_LOGI(TAG, "%s %.1f MHz cell %d: %.1f MHz wide, %d antennas, frame %d", CARRIER_NAMES[b.carrier], khz / 1000.0f, c.id,
                 c.info.mhz, c.info.ports, c.info.frame);
      h.info = c.info;
      h.read = frame;
    }
    h.strength += (strength - h.strength) / std::min(++h.hits, 6);
    h.quality += (c.snr - h.quality) / std::min(h.hits, 6);
    h.last = seconds();
    h.offsetHz = c.offsetHz;
    if (!moves && crystalKnown) crystal += 0.1f * (c.offsetHz / (khz / 1000.0f) - crystal);
    else if (!moves) learnCrystal(c, khz);   // known cells count too, or it is never learned again
    if (logging) ESP_LOGI(TAG, "%s %.1f MHz cell %d: %.1f dB, quality %.1f dB, %.1f ppm, heard %d times",
                          CARRIER_NAMES[b.carrier], khz / 1000.0f, c.id, strength, c.snr, c.offsetHz / (khz / 1000.0f), h.hits);
    return;
  }
  if (heard.size() > 60)                     // forget the one unheard for longest
    heard.erase(std::min_element(heard.begin(), heard.end(), [](const Heard &a, const Heard &b) { return a.last < b.last; }));
  heard.push_back({&b, khz, c.id, strength, c.snr, read ? 2 : 1, seconds(), c.offsetHz, frame, c.info, frame, {}, 0});
  if (!moves && !crystalKnown) learnCrystal(c, khz);
}

// The carrier the cell itself names, once that has been read, and until then the block's.
static Carrier ownerOf(const Heard &h) {
  Carrier c = carrierOf(h.net, 0);
  return c == CARRIERS ? h.block->carrier : c;
}

static void drawCells(int mhz) {
  std::vector<CellView> view;
  for (const Heard &h : heard)
    if (h.hits >= 2) view.push_back({ownerOf(h), h.block->band, h.khz / 1000.0f, h.id, h.strength, (int)(seconds() - h.last), h.info.mhz, h.info.ports, h.quality});
  int found = view.size();
  // Blocks with a signal but no cell yet follow, so the page has something to say at once.
  for (int i = 0; i < blockCount; i++) {
    const BlockView &v = blocks[i];
    bool known = std::any_of(heard.begin(), heard.end(), [&](const Heard &h) { return h.hits >= 2 && h.block == v.block; });
    if (v.measured && v.strength >= 6 && !known)
      view.push_back({v.block->carrier, v.block->band, (v.block->from + v.block->to) / 2.0f, -1, v.strength, 0, 0, 0, 0});
  }
  std::sort(view.begin(), view.end(), [](const CellView &a, const CellView &b) {
    return (a.id < 0) != (b.id < 0) ? b.id < 0 : a.strength > b.strength;
  });
  char status[48];
  if (mhz) snprintf(status, sizeof status, "%d, listening at %d MHz", found, mhz);
  else snprintf(status, sizeof status, "%d, measuring noise", found);
  screenCells(canvas, PLACES[place].name, view.data(), view.size(), status);
  canvas.pushSprite(0, 0);
}

static const int NET_TRIES = 24;             // then it is taken to be too weak
static bool canRead(const Heard &h) { return h.info.ports && h.info.mhz >= 3 && !h.net.count && h.tries < NET_TRIES; }

static void drawNetworks(int mhz) {
  std::vector<const Heard *> list;
  for (const Heard &h : heard) if (h.hits >= 2) list.push_back(&h);
  std::sort(list.begin(), list.end(), [](const Heard *a, const Heard *b) {
    return !a->net.count != !b->net.count ? a->net.count > 0 : a->strength > b->strength;
  });
  std::vector<NetworkView> view;
  int found = 0;
  for (const Heard *h : list) {
    view.push_back({h->khz, h->id, (int)(seconds() - h->last), (int)h->info.mhz, !h->info.ports || canRead(*h), h->net});
    found += h->net.count > 0;
  }
  char status[48];
  if (mhz) snprintf(status, sizeof status, "%d read, at %d MHz", found, mhz);
  else snprintf(status, sizeof status, "%d read, measuring noise", found);
  screenNetworks(canvas, PLACES[place].name, view.data(), view.size(), status);
  canvas.pushSprite(0, 0);
}

// Towers keep time far better than we do: our clock is off by the same share as the crystal.
static double ourTime(int us) { return us * (1 - crystal * 1e-6); }

// Waits until just before a signal comes round again, given one time it did, and returns when.
static int64_t comingTime(int64_t once, int period) {
  const int64_t now = esp_timer_get_time();
  const int64_t when = once + (int64_t)(ceil((now + 3000 - once) / ourTime(period)) * ourTime(period));
  if (when - now > 18000) vTaskDelay(pdMS_TO_TICKS((when - now - 15000) / 1000));   // capture waits up to 20 ms
  return when;
}

// Tries to read which network a cell belongs to. It is in the second half of even frames.
static void readNetwork(Heard &h, bool moves = false) {
  const int nudge[3] = {0, 1, -1};           // a 20 MHz cell is wider than a snapshot, so try its edges in turn
  const unsigned mhz = h.info.mhz > 15 ? (h.khz + 500) / 1000 + nudge[h.tries % 3] : h.info.mhz > 10 ? (h.khz + 500) / 1000 : h.khz / 1000 + 1;
  const int id = h.id, khz = h.khz;
  h.tries++;
  receiver_tune(mhz);
  const bool odd = (h.info.frame + llround((h.frame - h.read) / ourTime(10000))) & 1;
  const uint32_t *samples = capture(LTE_SAMPLES, RECEIVER_16_MSPS, comingTime(h.frame + (odd ? 15000 : 5000) - NETWORK_AT, 20000));
  if (!samples) return;
  LteCell found[3];
  const float offset = khz * 1000.0f - mhz * 1e6f;
  int n = lteFind(samples, offset, moves ? h.offsetHz : crystal * khz / 1000, 3900, found);
  for (int j = 0; j < n; j++) {
    if (found[j].id != id || !found[j].second) continue;
    LteCell c = found[j];
    c.info = h.info;
    h.frame = capturedAt + (int64_t)c.at + 5000;   // the next frame's
    c.info.frame = (h.info.frame + (int)llround((h.frame - h.read) / ourTime(10000)) - 1) & 1023;
    NetworkInfo net = {};
    NetworkResult r = networkRead(samples, offset, c, &net);
    h.last = seconds();
    if (r == NETWORK_READ) h.net = net;
    if (!logging && !(moves && r == NETWORK_READ)) continue;   // a satellite's network is always logged
    if (r == NETWORK_READ) {
      char s[96];
      snprintf(s, sizeof s, "%.1f MHz cell %d is %d-%0*d%s, area %d, tower %lu sector %lu", khz / 1000.0f, id, net.code[0].country, net.code[0].digits,
               net.code[0].network, net.count > 1 ? " and others" : "", net.area, (unsigned long)(net.cell >> 8), (unsigned long)(net.cell & 255));
      ESP_LOGI(TAG, "%s", s);
      if (moves) save("%s", s);
    } else ESP_LOGI(TAG, "%.1f MHz cell %d: %s, PSS at %.0f us", khz / 1000.0f, id, r == NETWORK_HALF ? "found the message but could not read it" : "no message found", c.at);
  }
}

// Cells send their ID every 5 ms, so evenly spaced snapshots cover every moment of that.
// Each cell found is then aimed at, to confirm it and read its broadcast.
static void listen(std::vector<Heard> &list, const Block &b, unsigned mhz, const std::vector<int> &spots) {
  const bool moves = &list == &sky;
  LteCell found[3];
  int64_t first = esp_timer_get_time();
  for (int s = 0; s < SWEEP + AIMED && !restart; s++) {
    int64_t when = first + s * 5000 / SWEEP;
    int period = 5000;
    if (s >= SWEEP) {
      const Heard *next = nullptr;           // whichever unread one has gone longest without a try
      for (Heard &h : list)
        if (h.block == &b && !h.info.ports && seconds() - h.last < (moves ? 5 : 60) && (!next || h.hits < next->hits)) next = &h;
      if (!next) break;
      when = next->frame - AIM_US;
      period = 10000;
    }
    int64_t soon = esp_timer_get_time() + 2000;     // filling the buffer comes first
    if (when < soon) when += (soon - when + period - 1) / period * period;
    const uint32_t *samples = capture(LTE_SAMPLES, RECEIVER_16_MSPS, when);
    if (!samples) continue;
    for (int khz : spots) {
      int n = lteFind(samples, khz * 1000.0f - mhz * 1e6f, crystal * khz / 1000, moves ? STARLINK_WITHIN_HZ : crystalKnown ? 3900 : 32000, found);
      for (int j = 0; j < n; j++) hear(list, b, khz, found[j]);
    }
    poll();
    vTaskDelay(1);
  }
}

// Then whose they are: a few tries a round for each cell, until it is known.
static void readNetworks(std::vector<Heard> &list, const Block &b) {
  const bool moves = &list == &sky;
  for (Heard &h : list)
    for (int t = 0; t < 3 && !restart && h.block == &b && h.hits >= 2 && seconds() - h.last < (moves ? 5 : 60) && canRead(h); t++) {
      readNetwork(h, moves);
      poll();
      vTaskDelay(1);
    }
}

// Listens where each block's LTE carrier is known to be, or else in steps of 2.5 MHz across it.
static void cellsRound() {
  // If a while went by with nothing confirmed, the error may be wrong: search widely again.
  for (const Heard &h : heard) if (h.hits >= 2) crystalChecked = std::max(crystalChecked, h.last);
  if (crystalKnown && seconds() - crystalChecked > 60) crystalKnown = false;
  for (int i = 0; i < blockCount && !restart; i++) {
    const Block &b = *blocks[i].block;
    if (blocks[i].strength < 5) continue;    // nothing there to find
    // Off to one side, as the receiver leaves a spike where it is tuned.
    unsigned mhz = (b.khz ? b.khz / 1000 : centreOf(b)) + 1;
    drawRound(mhz);
    receiver_tune(mhz);
    std::vector<int> spots;
    if (b.khz) spots.push_back(b.khz);
    else for (int khz = b.from * 1000 + 2500; khz <= b.to * 1000 - 2500; khz += 2500)
      if (abs(khz - (int)mhz * 1000) <= 6500) spots.push_back(khz);
    listen(heard, b, mhz, spots);
    readNetworks(heard, b);
  }
}

// ---- 5G -------------------------------------------------------------------------------------
struct NrHeard {
  const Block *block;
  int khz, id;
  float strength, quality;
  int hits;
  int64_t last;                              // seconds
  int64_t frame;                             // when it sent its PSS, in us: it does every 20 ms
};
static std::vector<NrHeard> nrHeard;         // counts once heard twice, as above
static int nrBlock, nrPasses;                // the next block to search, and full rounds done
static const int NR_LOOKS = 27, NR_STEP = 750;   // between them these cover the 20 ms

static void drawFiveG(int mhz) {
  std::vector<FiveGView> view;
  for (const NrHeard &h : nrHeard)
    if (h.hits >= 2) view.push_back({h.block->carrier, h.block->band, h.khz, h.id, (int)(seconds() - h.last), h.strength, h.quality});
  std::sort(view.begin(), view.end(), [](const FiveGView &a, const FiveGView &b) { return a.strength > b.strength; });
  char status[48];
  if (!crystalKnown) snprintf(status, sizeof status, "needs a 4G cell first");
  else if (mhz) snprintf(status, sizeof status, "%s %d of %d, %d MHz", nrPasses ? "again," : "block", std::min(nrBlock + 1, blockCount), blockCount, mhz);
  else snprintf(status, sizeof status, "%d, measuring noise", (int)view.size());
  screenFiveG(canvas, PLACES[place].name, view.data(), view.size(), status);
  canvas.pushSprite(0, 0);
}

static void hearNr(const Block &b, const NrCell &c) {
  float strength = c.dbfs - (noise + 10 * log10f(1.905f / 40 * SPECTRUM_BINS / 1.5f));
  int64_t frame = capturedAt + (int64_t)c.at;
  if (logging) ESP_LOGI(TAG, "%s 5G %.2f MHz cell %d: %.1f dB, quality %.1f dB", CARRIER_NAMES[b.carrier], c.khz / 1000.0f, c.id, strength, c.snr);
  for (NrHeard &h : nrHeard) {
    if (h.id != c.id || h.khz != c.khz) continue;
    h.strength += (strength - h.strength) / std::min(++h.hits, 6);
    h.quality += (c.snr - h.quality) / std::min(h.hits, 6);
    h.last = seconds();
    h.frame = frame;
    return;
  }
  if (nrHeard.size() > 40)
    nrHeard.erase(std::min_element(nrHeard.begin(), nrHeard.end(), [](const NrHeard &a, const NrHeard &b) { return a.last < b.last; }));
  nrHeard.push_back({&b, c.khz, c.id, strength, c.snr, 1, seconds(), frame});
}

// One snapshot of the 5G sync signals from fromKhz to toKhz, at a time by our clock.
static void lookNr(const Block &b, unsigned mhz, int fromKhz, int toKhz, int64_t when) {
  static NrCell found[6];
  const uint32_t *samples = capture(LTE_SAMPLES, RECEIVER_16_MSPS, when);
  if (!samples) return;
  int n = nrFind(samples, mhz, fromKhz, toKhz, crystal, found, 6);
  for (int j = 0; j < n; j++) hearNr(b, found[j]);
  poll();
  vTaskDelay(1);
}

// Looks again at the cells found so far, then searches one more block.
static void fiveGRound() {
  for (size_t i = 0; i < nrHeard.size() && !restart; i++) {
    const NrHeard h = nrHeard[i];
    if (seconds() - h.last > (h.hits < 2 ? 30 : 600)) continue;
    const unsigned mhz = std::clamp((unsigned)h.khz / 1000 + 2, RECEIVER_MIN_MHZ, RECEIVER_MAX_MHZ);
    drawFiveG(mhz);
    receiver_tune(mhz);
    for (int t = 0; t < 2 && !restart; t++) lookNr(*h.block, mhz, h.khz, h.khz, comingTime(h.frame - 300, 20000));
  }
  for (int tried = 0; tried < blockCount && blocks[nrBlock].strength < 5; tried++)      // nothing there to find
    if (++nrBlock >= blockCount) nrBlock = 0, nrPasses++;
  const Block &b = *blocks[nrBlock].block;
  if (blocks[nrBlock].strength < 5) {
    vTaskDelay(pdMS_TO_TICKS(200));
    return;
  }
  // The signals are 1.9 MHz wide, so their middle is at least 1 MHz inside the block.
  const int from = b.from * 1000 + 1000, to = b.to * 1000 - 1000, parts = to - from > 13000 ? 2 : 1;
  for (int part = 0; part < parts && !restart; part++) {
    const int low = from + (to - from) * part / parts, high = from + (to - from) * (part + 1) / parts;
    const unsigned mhz = std::clamp((unsigned)(low + high) / 2000, RECEIVER_MIN_MHZ, RECEIVER_MAX_MHZ);
    drawFiveG(mhz);
    receiver_tune(mhz);
    const int64_t first = esp_timer_get_time();
    for (int s = 0; s < NR_LOOKS && !restart; s++) lookNr(b, mhz, low, high, comingTime(first + s * NR_STEP, 20000));
  }
  if (restart) return;
  if (++nrBlock >= blockCount) nrBlock = 0, nrPasses++;
}

// ---- Starlink -------------------------------------------------------------------------------
static const Block STARLINK = {TELSTRA, 7, 2620, 2630, 0};
static StarlinkLog passLog;
static std::vector<float> skyLevels[STARLINK_CARRIERS];   // one a look, newest last
static const float SKY_CLEAR = 3;            // dB above noise that counts as a signal

// In some cities Telstra's own towers use the block too (places.h).
static bool towersHere() {
  return std::any_of(blocks, blocks + blockCount, [](const BlockView &b) { return b.block->from == STARLINK.from; });
}

static void drawStarlink(int mhz) {
  std::vector<PassView> view;
  for (const StarlinkPass &p : passLog.passes) {
    PassView v = {(int)(seconds() - p.last), (int)(p.last - p.first), p.khz, p.id, p.peak, p.shiftHz / 1000, 0, {}};
    for (const Heard &h : sky)
      if (h.id == p.id && h.khz == p.khz) v.width = h.info.mhz, v.net = h.net;
    view.push_back(v);
  }
  std::stable_partition(view.begin(), view.end(), [](const PassView &v) { return v.id >= 0; });
  char status[48];
  if (!saved) snprintf(status, sizeof status, "no SD card");
  else if (!clockSet) snprintf(status, sizeof status, "clock not set");
  else if (!mhz) snprintf(status, sizeof status, "measuring noise");
  else snprintf(status, sizeof status, towersHere() ? "towers use this too" : "listening");
  screenStarlink(canvas, PLACES[place].name, skyLevels, SKY_CLEAR, view.data(), view.size(), status);
  canvas.pushSprite(0, 0);
}

// Stays on the block, as a pass may last only 20 seconds.
static void starlinkRound() {
  static float mean[SPECTRUM_BINS];
  static uint32_t power[SPECTRUM_BINS];
  const int64_t until = seconds() + 30;      // then the noise is measured again
  while (seconds() < until && !restart) {
    drawStarlink(STARLINK_MHZ);
    receiver_tune(STARLINK_MHZ);
    // The middle one of several snapshots, so a burst during a few of them doesn't show.
    float level[STARLINK_CARRIERS][12];
    int count = 0;
    for (int s = 0; s < 12 && !restart; s++) {
      const uint32_t *samples = capture(RECEIVER_MAX_SAMPLES, RECEIVER_40_MSPS);
      if (!samples) continue;
      const int ffts = RECEIVER_MAX_SAMPLES / SPECTRUM_BINS;
      std::fill(mean, mean + SPECTRUM_BINS, 0.0f);
      for (int f = 0; f < ffts; f++) {
        spectrum_power(samples + f * SPECTRUM_BINS, !s && !f, power);
        for (unsigned b = 0; b < SPECTRUM_BINS; b++) mean[b] += (float)power[b] / ffts;
      }
      for (int c = 0; c < STARLINK_CARRIERS; c++) level[c][count] = starlinkStrength(mean, noise, STARLINK_KHZ[c]);
      count++;
      poll();
      vTaskDelay(1);
    }
    if (restart || !count) return;
    float strength[STARLINK_CARRIERS], most = -100;
    for (int c = 0; c < STARLINK_CARRIERS; c++) {
      std::nth_element(level[c], level[c] + count / 2, level[c] + count);
      strength[c] = level[c][count / 2];
      most = std::max(most, strength[c]);
      passLog.look(c, strength[c], strength[c] >= SKY_CLEAR, seconds());
      skyLevels[c].push_back(strength[c]);
      if (skyLevels[c].size() > SCREEN_W) skyLevels[c].erase(skyLevels[c].begin());
    }
    for (int c = 0; c < STARLINK_CARRIERS && !restart; c++) {
      // The decoder may hear what the spectrum can't show, so with neither clear it tries both.
      if (most >= SKY_CLEAR && strength[c] < SKY_CLEAR) continue;
      // Tuned below it: further from Telstra's strong carriers above, and with the spike off its middle.
      const int khz = STARLINK_KHZ[c];
      const unsigned mhz = khz / 1000 - 2;
      receiver_tune(mhz);
      listen(sky, STARLINK, mhz, {khz});
    }
    readNetworks(sky, STARLINK);
    for (const Heard &h : sky)
      if (h.hits >= 2 && seconds() - h.last < 2) passLog.cell(h.khz, h.id, h.strength, h.offsetHz - crystal * h.khz / 1000, seconds());
    if (logging) ESP_LOGI(TAG, "starlink: %.1f and %.1f dB, %d cells", strength[0], strength[1], (int)sky.size());
  }
}

// ---- phones nearby --------------------------------------------------------------------------
// Hops across the phones' own frequencies (phones.h). It has its own fixed gain, the middle of the
// range, as a gain that moves would look like bursts. The rest of the app's gain is put back after.
static PhoneActivity phones;

static PhoneCity phoneCityOf(int p) {
  static const PhoneCity CITY[] = {PHONE_HOBART, PHONE_SYDNEY_MELBOURNE, PHONE_BRISBANE, PHONE_PERTH_ADELAIDE,
                                   PHONE_PERTH_ADELAIDE, PHONE_CANBERRA, PHONE_DARWIN};
  static_assert(sizeof CITY / sizeof CITY[0] == PLACE_COUNT, "a phone city for every place");
  return CITY[p];
}

static void drawPhonesPage() {
  screenPhones(canvas, PLACES[place].name, phones, esp_timer_get_time() / 1000);
  canvas.pushSprite(0, 0);
}

static void drawRound(int mhz);

static void phonesRound() {
  static uint32_t power[SPECTRUM_BINS];
  static float mean[SPECTRUM_BINS], db[SPECTRUM_BINS];
  const int ffts = RECEIVER_MAX_SAMPLES / SPECTRUM_BINS;
  const unsigned n = ffts * SPECTRUM_BINS;
  const unsigned saved = gain;
  receiver_gain_manual(receiver_gain_max() / 2);
  phones.begin(phoneCityOf(place));
  drawRound(phones.tuneMhz());
  int64_t passStart = esp_timer_get_time();
  int passes = 0;
  while (!restart) {
    const unsigned mhz = phones.tuneMhz();
    receiver_tune(mhz);
    bool fresh = true, first = true, next = false;
    while (!next && !restart) {
      M5.Display.waitDisplay();
      const uint32_t *s = receiver_capture_at(n, RECEIVER_40_MSPS, 0, &capturedAt);
      if (s && fresh) fresh = false;           // the first capture after a retune is thrown away
      else if (s) {
        // The whole 40 MHz in dB per bin, lowest first, before any smoothing.
        bool clipped = false;
        for (unsigned i = 0; i < n && !clipped; i++) clipped = std::max(abs(receiver_i(s[i])), abs(receiver_q(s[i]))) >= 511;
        std::fill(mean, mean + SPECTRUM_BINS, 0.0f);
        for (int f = 0; f < ffts; f++) {
          spectrum_power(s + f * SPECTRUM_BINS, first, power);
          first = false;
          for (unsigned b = 0; b < SPECTRUM_BINS; b++) mean[b] += (float)power[b] / ffts;
        }
        for (unsigned b = 0; b < SPECTRUM_BINS; b++) db[b] = spectrum_dbfs(mean[b]);
        next = phones.add(db, SPECTRUM_BINS, mhz, 40, esp_timer_get_time() / 1000, clipped);
      }
      poll();
      vTaskDelay(1);
    }
    if (restart) break;
    drawRound(phones.tuneMhz());               // once a hop, between captures
    if (phones.passes() != passes) {
      const int64_t now = esp_timer_get_time();
      if (logging) ESP_LOGI(TAG, "phones: pass %d took %lld ms", phones.passes(), (now - passStart) / 1000);
      passStart = now;
      passes = phones.passes();
    }
  }
  receiver_gain_manual(gain = saved);
}

static int shownMhz;                         // for drawing the page again after a scroll

static void drawRound(int mhz) {
  static Page shown = COMPARE_PAGE;
  if (page != shown) screenScrollTop();
  shown = page;
  shownMhz = mhz;
  if (page == COMPARE_PAGE) drawCompare(mhz);
  else if (page == CELLS_PAGE) drawCells(mhz);
  else if (page == NETWORKS_PAGE) drawNetworks(mhz);
  else if (page == FIVE_G_PAGE) drawFiveG(mhz);
  else if (page == STARLINK_PAGE) drawStarlink(mhz);
  else drawPhonesPage();
}

// ---- serial and touch -----------------------------------------------------------------------
static void sendAll(const void *data, size_t n) {
  const uint8_t *p = (const uint8_t *)data;
  while (n) {
    int sent = usb_serial_jtag_write_bytes(p, std::min(n, (size_t)2048), pdMS_TO_TICKS(500));
    if (sent <= 0) return;                   // nobody is reading
    p += sent;
    n -= sent;
  }
}

static void screenshot() {
  esp_log_level_set("*", ESP_LOG_NONE);      // a log line would land in the picture
  char head[24];
  sendAll(head, snprintf(head, sizeof head, "SHOT %d %d\n", SCREEN_W, SCREEN_H));
  sendAll(canvas.getBuffer(), SCREEN_W * SCREEN_H * 2);
  esp_log_level_set("*", ESP_LOG_INFO);
}

// One snapshot as raw words (receiver.h), to try the cell finder on a computer.
static void sendSamples(unsigned mhz) {
  if (!receiver_tune(mhz)) return;
  const uint32_t *samples = capture(LTE_SAMPLES, RECEIVER_16_MSPS);
  static uint32_t *copy = (uint32_t *)heap_caps_malloc(LTE_SAMPLES * 4, MALLOC_CAP_SPIRAM);
  if (!copy) return;
  if (samples) memcpy(copy, samples, LTE_SAMPLES * 4);
  esp_log_level_set("*", ESP_LOG_NONE);
  char head[24];
  sendAll(head, snprintf(head, sizeof head, "IQ %d\n", samples ? LTE_SAMPLES : 0));
  if (samples) sendAll(copy, LTE_SAMPLES * 4);
  esp_log_level_set("*", ESP_LOG_INFO);
  restart = true;
}

static void press(Button b) {
  if (b == PLACE) {
    usePlace((place + 1) % PLACE_COUNT);
    heard.clear();
    nrHeard.clear();
    nrBlock = nrPasses = 0;
  } else if (b == CELLS) page = page == PHONES_PAGE ? CELLS_PAGE : (Page)(page + 1);
  else if (b == COMPARE && page != COMPARE_PAGE) page = COMPARE_PAGE;
  else return;
  restart = true;
}

static void command(const char *line) {
  if (!strcmp(line, "shot")) screenshot();
  else if (!strncmp(line, "iq ", 3)) sendSamples(atoi(line + 3));
  else if (!strcmp(line, "log")) logging = !logging;
  else if (!strncmp(line, "time ", 5)) {
    long long utc = 0;
    long offset = 0;
    if (sscanf(line + 5, "%lld %ld", &utc, &offset) == 2) setClock(utc, offset);
    save("clock set");
    logClock();
  } else if (!strcmp(line, "time")) logClock();
  else if (!strcmp(line, "dump")) dump();
  else if (!strcmp(line, "compare")) press(COMPARE);
  else if (!strcmp(line, "cells")) page = CELLS_PAGE, restart = true;
  else if (!strcmp(line, "networks")) page = NETWORKS_PAGE, restart = true;
  else if (!strcmp(line, "5g")) page = FIVE_G_PAGE, restart = true;
  else if (!strcmp(line, "starlink")) page = STARLINK_PAGE, restart = true;
  else if (!strcmp(line, "phones")) page = PHONES_PAGE, restart = true;
  else if (!strcmp(line, "place")) press(PLACE);
}

static void poll() {
  static char line[40];
  static size_t len;
  char c;
  M5.update();
  auto touch = M5.Touch.getDetail();
  if (touch.wasPressed()) press(screenButtonAt(touch.x, touch.y));
  if (screenDrag(touch.wasPressed(), touch.isPressed(), touch.y) && page != COMPARE_PAGE) drawRound(shownMhz);
  while (usb_serial_jtag_read_bytes(&c, 1, 0) == 1) {
    if (c == '\n' || c == '\r') {
      line[len] = 0;
      command(line);
      len = 0;
    } else if (len < sizeof line - 1) line[len++] = c;
  }
}

// ---- main -----------------------------------------------------------------------------------
static void fail(const char *why) {
  ESP_LOGE(TAG, "%s", why);
  M5.Display.setTextDatum(middle_center);
  M5.Display.drawString(why, SCREEN_W / 2, SCREEN_H / 2, &fonts::Font2);
  for (;;) vTaskDelay(portMAX_DELAY);
}

extern "C" void app_main() {
  usb_serial_jtag_driver_config_t usb = {.tx_buffer_size = 4096, .rx_buffer_size = 256};
  // Jukebox leaves on an interrupt for USB being reconnected, which this driver never clears: it
  // would fire for ever and lock up the board.
  REG_WRITE(USB_SERIAL_JTAG_INT_ENA_REG, 0);
  ESP_ERROR_CHECK(usb_serial_jtag_driver_install(&usb));
  auto cfg = M5.config();
  cfg.internal_imu = cfg.internal_mic = cfg.internal_spk = false;
  M5.begin(cfg);
  canvas.setPsram(true);
  canvas.setColorDepth(16);
  if (!canvas.createSprite(SCREEN_W, SCREEN_H) || !lteBegin()) fail("Not enough memory");
  nvs_flash_init();                          // the launcher's, shared by every app: never erased here
  sdBegin();
  clockBegin();
  logClock();
  usePlace(1);                               // starts in Sydney/Melbourne
  if (!receiver_init(centreOf(PLACES[place].blocks[0]))) fail("The radio did not start");
  if (!networkBegin() || !nrBegin()) fail("Not enough memory");   // last, to leave the radio its share
  gain = receiver_gain_max() * 3 / 4;
  receiver_gain_manual(gain);

  for (;;) {
    restart = false;
    poll();
    if (page == PHONES_PAGE) {
      phonesRound();
      continue;
    }
    drawRound(0);
    int64_t start = esp_timer_get_time();
    if (!measureNoise()) continue;
    if (page != COMPARE_PAGE && page != STARLINK_PAGE && !std::all_of(blocks, blocks + blockCount, [](const BlockView &b) { return b.measured; })) compareRound();
    if (page == COMPARE_PAGE) compareRound();
    else if (page == FIVE_G_PAGE && crystalKnown) fiveGRound();
    else if (page == STARLINK_PAGE) starlinkRound();
    else cellsRound();
    if (logging)
      ESP_LOGI(TAG, "round took %.1f s, noise %.1f dBFS, gain %u of %u, loudest %d", (esp_timer_get_time() - start) / 1e6, noise,
               gain, receiver_gain_max(), loudest);
    if (!restart) adjustGain();
  }
}
