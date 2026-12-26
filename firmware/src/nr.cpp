#include "nr.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#endif

// Mixed down and decimated to 3.2 MS/s, which holds the three places 100 kHz apart that sit
// around every multiple of 1.2 MHz (38.104, 5.4.3). Two of those steps are 128 bins each.
static const int DECIMATE = 5, TAPS = 60, N = 4096, LOG2N = 12, USED = (LTE_SAMPLES - TAPS) / DECIMATE;
static const float FS = 3.2e6f, SPACING = 15e3f, BIN = FS / N;
static const int SYMBOL = 213, WIDE = 127;               // 66.7 us; subcarriers in each signal
static const float SSS_AFTER = 2 * (2048 + 144) / 30.72f * 3.2f;     // two symbols on
static const int BAND = (int)(64.5f * SPACING / BIN);
static const float PSS_MIN = 0.15f, SSS_MIN = 0.17f;     // set in test/nr_test.cpp
static const float TWO_PI = 2 * (float)M_PI;

struct Cf { float re, im; };
static inline Cf mul(Cf a, Cf b) { return {a.re * b.re - a.im * b.im, a.re * b.im + a.im * b.re}; }
static inline Cf mulConj(Cf a, Cf b) { return {a.re * b.re + a.im * b.im, a.im * b.re - a.re * b.im}; }
static inline float power(Cf a) { return a.re * a.re + a.im * a.im; }
static inline Cf unit(float angle) { return {cosf(angle), sinf(angle)}; }

static Cf *x, *spectrum, *work, *twiddle, *replica[3];
static float *energy, replicaEnergy, taps[TAPS];
static uint16_t *reversed;
static int8_t pss[3][WIDE], first[WIDE], second[WIDE];   // the ±1 sequences

template <class T> static T *table(int n, bool fast) {
#ifdef ESP_PLATFORM
  // Internal RAM is faster, but the rest of the program needs 48 KB of it left.
  const uint32_t internal = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
  fast = fast && heap_caps_get_free_size(internal) > n * sizeof(T) + 48 * 1024;
  void *p = fast ? heap_caps_malloc(n * sizeof(T), internal) : nullptr;
  if (!p) p = heap_caps_malloc(n * sizeof(T), MALLOC_CAP_SPIRAM);
  return (T *)p;
#else
  (void)fast;
  return (T *)malloc(n * sizeof(T));
#endif
}

// Natural order in, bit-reversed out; and back. Neither scales.
static void forward(Cf *d) {
  for (int half = N / 2, step = 1; half; half /= 2, step *= 2)
    for (int g = 0; g < N; g += 2 * half)
      for (int i = 0; i < half; i++) {
        Cf a = d[g + i], b = d[g + i + half];
        d[g + i] = {a.re + b.re, a.im + b.im};
        d[g + i + half] = mulConj({a.re - b.re, a.im - b.im}, twiddle[i * step]);
      }
}
static void inverse(Cf *d) {
  for (int half = 1, step = N / 2; half < N; half *= 2, step /= 2)
    for (int g = 0; g < N; g += 2 * half)
      for (int i = 0; i < half; i++) {
        Cf a = d[g + i], b = mul(d[g + i + half], twiddle[i * step]);
        d[g + i] = {a.re + b.re, a.im + b.im};
        d[g + i + half] = {a.re - b.re, a.im - b.im};
      }
}

bool nrBegin() {
  if (x) return true;
  work = table<Cf>(N, true);
  twiddle = table<Cf>(N / 2, true);
  spectrum = table<Cf>(N, false);
  reversed = table<uint16_t>(N, true);
  energy = table<float>(N + 1, false);
  for (Cf *&r : replica) r = table<Cf>(N, false);
  Cf *samples = table<Cf>(N, false);
  if (!work || !twiddle || !spectrum || !reversed || !energy || !replica[0] || !replica[1] || !replica[2] || !samples) return false;

  for (int i = 0; i < N / 2; i++) twiddle[i] = unit(TWO_PI * i / N);
  for (int i = 0; i < N; i++) {
    int r = 0;
    for (int b = 0; b < LOG2N; b++) r |= (i >> b & 1) << (LOG2N - 1 - b);
    reversed[i] = r;
  }
  float sum = 0;
  for (int i = 0; i < TAPS; i++) {                        // low pass at 1.3 MHz
    float t = i - (TAPS - 1) / 2.0f, c = 2 * 1.3f / 16;
    taps[i] = sinf((float)M_PI * c * t) / ((float)M_PI * t) * (0.54f - 0.46f * cosf(TWO_PI * i / (TAPS - 1)));
    sum += taps[i];
  }
  for (float &t : taps) t /= sum;

  int p[WIDE] = {0, 1, 1, 0, 1, 1, 1}, a[WIDE] = {1}, b[WIDE] = {1};
  for (int i = 0; i + 7 < WIDE; i++) {
    p[i + 7] = p[i + 4] ^ p[i];
    a[i + 7] = a[i + 4] ^ a[i];
    b[i + 7] = b[i + 1] ^ b[i];
  }
  for (int n = 0; n < WIDE; n++) {
    for (int u = 0; u < 3; u++) pss[u][n] = 1 - 2 * p[(n + 43 * u) % WIDE];
    first[n] = 1 - 2 * a[n];
    second[n] = 1 - 2 * b[n];
  }
  for (int u = 0; u < 3; u++) {
    memset(replica[u], 0, N * sizeof(Cf));
    replicaEnergy = 0;
    for (int t = 0; t < SYMBOL; t++) {
      Cf s = {0, 0};
      for (int n = 0; n < WIDE; n++) {
        Cf v = unit(TWO_PI * fmodf((n - 64) * SPACING / FS * t, 1));
        s.re += pss[u][n] * v.re;
        s.im += pss[u][n] * v.im;
      }
      replica[u][t] = s;
      replicaEnergy += power(s);
    }
    forward(replica[u]);
  }
  x = samples;
  return true;
}

static void decimate(const uint32_t *in, float offsetHz) {
  static Cf ring[TAPS * 2];
  Cf turn = unit(-TWO_PI * offsetHz / 16e6f), phase = {1, 0};
  int out = 0, sumI = 0, sumQ = 0;
  for (int i = 0; i < LTE_SAMPLES; i++) {
    sumI += (int32_t)(in[i] << 12) >> 22;
    sumQ += (int32_t)(in[i] << 22) >> 22;
  }
  const Cf mean = {(float)sumI / LTE_SAMPLES, (float)sumQ / LTE_SAMPLES};
  for (int i = 0, at = 0, wait = TAPS; i < LTE_SAMPLES && out < USED; i++) {
    Cf s = mul({((int32_t)(in[i] << 12) >> 22) - mean.re, ((int32_t)(in[i] << 22) >> 22) - mean.im}, phase);
    phase = mul(phase, turn);
    if ((i & 255) == 255) {
      float k = 1.5f - 0.5f * power(phase);
      phase = {phase.re * k, phase.im * k};
    }
    ring[at] = ring[at + TAPS] = s;
    if (++at == TAPS) at = 0;
    if (--wait) continue;
    wait = DECIMATE;
    const Cf *r = ring + at;
    float re = 0, im = 0;
    for (int k = 0; k < TAPS; k++) {
      re += r[k].re * taps[k];
      im += r[k].im * taps[k];
    }
    x[out++] = {re, im};
  }
  while (out < N) x[out++] = {0, 0};
}

static void subcarriers(float start, float offsetHz, Cf *out) {
  int from = (int)floorf(start);
  float late = start - from;
  for (int n = 0; n < WIDE; n++) {
    float w = TWO_PI * ((n - 64) * SPACING + offsetHz) / FS;
    Cf turn = unit(-w), phase = unit(w * late), sum = {0, 0};
    for (int t = 0; t < SYMBOL; t++) {
      Cf v = mul(x[from + t], phase);
      sum.re += v.re;
      sum.im += v.im;
      phase = mul(phase, turn);
    }
    out[n] = sum;
  }
}

// As in lte.cpp: the channel hardly changes from one subcarrier to the next, so what jumps is noise.
static float cleanness(const Cf *channel) {
  float total = 0, noise = 0;
  for (int n = 0; n < WIDE; n++) total += power(channel[n]) / WIDE;
  for (int n = 1; n < WIDE - 1; n++) {
    const Cf &a = channel[n - 1], &b = channel[n], &c = channel[n + 1];
    noise += power({a.re - 2 * b.re + c.re, a.im - 2 * b.im + c.im}) / (6 * (WIDE - 2));
  }
  return std::clamp(10 * log10f(std::max(total - noise, 1e-9f) / (noise + 1e-9f)), -10.0f, 30.0f);
}

// The group (0 to 335) whose SSS best fits, given what the PSS says about the channel.
static int matchGroup(int u, const Cf *channel, const Cf *received, float *score) {
  static Cf y[WIDE];
  float energyY = 0, energyH = 0;
  for (int n = 0; n < WIDE; n++) {
    Cf h = {0, 0};                                        // smoothed over 5 subcarriers
    int from = std::max(n - 2, 0), to = std::min(n + 2, WIDE - 1);
    for (int i = from; i <= to; i++) h = {h.re + channel[i].re / (to - from + 1), h.im + channel[i].im / (to - from + 1)};
    y[n] = mulConj(received[n], h);
    energyY += power(received[n]);
    energyH += power(h);
  }
  float best = 0;
  int group = 0;
  for (int id = 0; id < 336; id++) {
    int a = 15 * (id / 112) + 5 * u, b = id % 112;
    Cf sum = {0, 0};
    for (int n = 0; n < WIDE; n++) {
      int v = first[(n + a) % WIDE] * second[(n + b) % WIDE];
      sum.re += v * y[n].re;
      sum.im += v * y[n].im;
    }
    float s = power(sum) / (energyY * energyH + 1e-9f);
    if (s > best) {
      best = s;
      group = id;
    }
  }
  *score = best;
  return group;
}

int nrFind(const uint32_t *samples, unsigned tunedMhz, int fromKhz, int toKhz, float errorPpm, NrCell *found, int max) {
  int count = 0;
  const int tuned = tunedMhz * 1000;
  fromKhz = std::max(fromKhz, tuned - 6800);
  toKhz = std::min(toKhz, tuned + 6800);
  for (int step = (fromKhz - 250 + 1199) / 1200; step * 1200 + 50 <= toKhz && count < max; step++) {
    const int middle = step * 1200 + 150;
    const float error = errorPpm * middle / 1000;
    decimate(samples, (middle - tuned) * 1000.0f + error);
    energy[0] = 0;
    for (int i = 0; i < N; i++) energy[i + 1] = energy[i] + power(x[i]);
    memcpy(spectrum, x, N * sizeof(Cf));
    forward(spectrum);
    const int last = USED - SYMBOL - (int)ceilf(SSS_AFTER) - 1;
    const float quiet = 0.3f * energy[USED] / USED * SYMBOL;
    for (int u = 0; u < 3 && count < max; u++) {
      float best = 0;
      int at = 0, place = 0;
      for (int s = -1; s <= 1; s++) {
        const int khz = middle + 100 * s;
        if (khz < fromKhz || khz > toKhz) continue;
        memset(work, 0, N * sizeof(Cf));
        for (int k = -BAND; k <= BAND; k++) {
          int to = reversed[(k + 128 * s) & (N - 1)];
          work[to] = mulConj(spectrum[to], replica[u][reversed[k & (N - 1)]]);
        }
        inverse(work);
        for (int t = 0; t < last; t++) {
          float p = power(work[t]), e = std::max(energy[t + SYMBOL] - energy[t], quiet);
          if (p > best * e) {
            best = p / (e + 1e-9f);
            at = t;
            place = s;
          }
        }
      }
      best /= (float)N * N * replicaEnergy;
      if (best < PSS_MIN) continue;

      // The phase turned between the halves of the symbol refines the carrier offset.
      Cf channel[WIDE], received[WIDE], half[2] = {};
      const float coarse = 128 * BIN * place;
      for (int t = 0; t < SYMBOL - 1; t++) {
        Cf r = {0, 0}, turn = unit(TWO_PI * SPACING / FS * t), v = unit(-TWO_PI * fmodf(64 * SPACING / FS * t, 1));
        for (int n = 0; n < WIDE; n++) {
          r.re += pss[u][n] * v.re;
          r.im += pss[u][n] * v.im;
          v = mul(v, turn);
        }
        v = mul(mulConj(x[at + t], r), unit(-TWO_PI * fmodf(coarse / FS * t, 1)));
        Cf &h = half[t >= (SYMBOL - 1) / 2];
        h.re += v.re;
        h.im += v.im;
      }
      Cf turned = mulConj(half[1], half[0]);
      const float off = coarse + atan2f(turned.im, turned.re) / TWO_PI * FS / ((SYMBOL - 1) / 2);
      subcarriers(at, off, channel);
      for (int n = 0; n < WIDE; n++) channel[n] = {channel[n].re * pss[u][n], channel[n].im * pss[u][n]};
      subcarriers(at + SSS_AFTER, off, received);
      float score;
      int group = matchGroup(u, channel, received, &score);
      if (score < SSS_MIN) continue;
      float mean = best * (energy[at + SYMBOL] - energy[at]) / SYMBOL;
      NrCell c = {3 * group + u, middle + 100 * place, 10 * log10f(mean + 1e-9f) - 20 * log10f(511), cleanness(channel), off - coarse + error, at / 3.2f};
      // The same signal can show, weaker, from the place next door.
      bool same = false;
      for (int i = 0; i < count; i++)
        if (found[i].id == c.id && fabsf(found[i].at - c.at) < 5) {
          same = true;
          if (c.dbfs > found[i].dbfs) found[i] = c;
        }
      if (!same) found[count++] = c;
    }
  }
  return count;
}
