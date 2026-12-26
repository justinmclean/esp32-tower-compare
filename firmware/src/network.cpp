// The steps follow 3GPP TS 36.211 (6.8, 6.4, 6.3.4, 6.2.3), 36.212 (5.1, 5.3.3) and 36.213 (7.1.7).
// The turbo decoder and the tables of message sizes are after Keven Crick's
// esp32-space-observatory (GPL-3.0): https://github.com/Keven-Crick/esp32-space-observatory
#include "network.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#endif

struct Cf { float re, im; };
static inline Cf mul(Cf a, Cf b) { return {a.re * b.re - a.im * b.im, a.re * b.im + a.im * b.re}; }
static inline Cf mulConj(Cf a, Cf b) { return {a.re * b.re + a.im * b.im, a.im * b.re - a.re * b.im}; }
static inline float power(Cf a) { return a.re * a.re + a.im * a.im; }
static inline Cf unit(float angle) { return {cosf(angle), sinf(angle)}; }
static const float TWO_PI = 2 * (float)M_PI, FS = 16e6f;
static const int SYMBOLS = 14, MAX_CARRIERS = 1200, WINDOW = 1066, MAX_BLOCK = 1088, MAX_CODED = MAX_BLOCK + 4;
static const float PSS_AT = 433.3333f, FILTER_DELAY = 31.5f / 16;    // us: into the subframe; lteFind's low pass

static Cf (*y)[MAX_CARRIERS];                // each symbol's subcarriers
static Cf (*h)[MAX_CARRIERS];                // each antenna port's channel
static float *soft, *alpha, *scratch;        // the message so far; the turbo decoder's working space
static int16_t *place;
static uint8_t *scramble;
static uint8_t (*trellis)[64];               // for the control channel's decoder
static float *value;                         // its soft bits
struct Group { int8_t l; int16_t k; };       // four subcarriers of a control symbol
static Group *plain, *groups;                // as they lie, and in the order they are used
static int16_t *order;

template <class T> static T *table(int n) {
#ifdef ESP_PLATFORM
  return (T *)heap_caps_malloc(n * sizeof(T), MALLOC_CAP_SPIRAM);
#else
  return (T *)malloc(n * sizeof(T));
#endif
}
bool networkBegin() {
  if (scramble) return true;
  y = (Cf (*)[MAX_CARRIERS])table<Cf>(SYMBOLS * MAX_CARRIERS);
  h = (Cf (*)[MAX_CARRIERS])table<Cf>(4 * MAX_CARRIERS);
  soft = table<float>(3 * MAX_CODED);
  alpha = table<float>(8 * (MAX_CODED + 1));
  scratch = table<float>(7 * MAX_CODED);
  place = table<int16_t>(3 * (MAX_CODED + 32));
  trellis = (uint8_t (*)[64])table<uint8_t>(3 * 64 * 64);
  value = table<float>(16 * 72);
  plain = table<Group>(1000);
  groups = table<Group>(1000);
  order = table<int16_t>(1000);
  uint8_t *s = table<uint8_t>(2 * MAX_CARRIERS * SYMBOLS);
  if (!trellis || !value || !plain || !groups || !order || !y || !h || !soft || !alpha || !scratch || !place || !s) return false;
  scramble = s;
  return true;
}

static struct {
  int id, ports, blocks, carriers, phich;
  float noise;                               // power in one subcarrier of one symbol
} cell;

static void gold(uint32_t seed, int n, uint8_t *out) {
  uint32_t a = 1, b = seed;
  for (int i = 0; i < 1600 + n; i++) {
    if (i >= 1600) out[i - 1600] = (a ^ b) & 1;
    a |= ((a ^ a >> 3) & 1) << 31;
    b |= ((b ^ b >> 1 ^ b >> 2 ^ b >> 3) & 1) << 31;
    a >>= 1;
    b >>= 1;
  }
}
static uint32_t check(const uint8_t *bit, int n, uint32_t poly, int size) {
  uint32_t r = 0;
  for (int i = 0; i < n; i++) r = (r << 1 ^ ((r >> (size - 1) ^ bit[i]) & 1 ? poly : 0)) & ((1u << size) - 1);
  return r;
}
static int number(const uint8_t *bit, int n) {
  int v = 0;
  while (n--) v = v << 1 | *bit++;
  return v;
}
static int bitsFor(int n) { int b = 0; while (1 << b < n) b++; return b; }

// ---- from samples to subcarriers ------------------------------------------------------------
static float symbolAt(int l) {               // us into the subframe, past the cyclic prefix
  int s = l % 7;
  return l / 7 * 500 + (s ? 2352 + 2192 * (s - 1) : 160) / 30.72f;
}
static int subcarrier(int k) { return k < cell.carriers / 2 ? k - cell.carriers / 2 : k - cell.carriers / 2 + 1; }

static bool demodulate(const uint32_t *in, float startUs, float offsetHz) {
  int sumI = 0, sumQ = 0;
  for (int i = 0; i < LTE_SAMPLES; i++) {
    sumI += (int32_t)(in[i] << 12) >> 22;
    sumQ += (int32_t)(in[i] << 22) >> 22;
  }
  const Cf mean = {(float)sumI / LTE_SAMPLES, (float)sumQ / LTE_SAMPLES};
  static Cf z[WINDOW];
  for (int l = 0; l < SYMBOLS; l++) {
    float start = (startUs + symbolAt(l)) * 16 - 16;       // 1 us early, within the prefix
    int first = (int)floorf(start);
    if (first < 0 || first + WINDOW > LTE_SAMPLES) return false;
    Cf turn = unit(-TWO_PI * offsetHz / FS), phase = unit(-TWO_PI * fmodf(offsetHz / FS * first, 1));
    for (int t = 0; t < WINDOW; t++) {
      uint32_t w = in[first + t];
      z[t] = mul({((int32_t)(w << 12) >> 22) - mean.re, ((int32_t)(w << 22) >> 22) - mean.im}, phase);
      phase = mul(phase, turn);
    }
    for (int k = 0; k < cell.carriers; k++) {
      float f = subcarrier(k) * 15e3f;
      if (fabsf(f + offsetHz) > 7.7e6f) {                  // past the edge of what was captured
        y[l][k] = {0, 0};
        continue;
      }
      // Two samples at a time, a quarter turn of loop unrolling: this is most of the work.
      Cf step = unit(-TWO_PI * f / FS), two = mul(step, step), a = {1, 0};
      float evenRe = 0, evenIm = 0, oddRe = 0, oddIm = 0;
      for (int t = 0; t < WINDOW; t += 2) {
        evenRe += z[t].re * a.re - z[t].im * a.im;
        evenIm += z[t].re * a.im + z[t].im * a.re;
        oddRe += z[t + 1].re * a.re - z[t + 1].im * a.im;
        oddIm += z[t + 1].re * a.im + z[t + 1].im * a.re;
        a = mul(a, two);
      }
      Cf odd = mul({oddRe, oddIm}, step);
      y[l][k] = mul({evenRe + odd.re, evenIm + odd.im}, unit(TWO_PI * fmodf(f / FS * (start - first), 1)));
    }
  }
  return true;
}

// ---- the channel, from the reference signals ------------------------------------------------
static bool hasReference(int l) { l %= 7; return l == 0 || l == 4 || (l == 1 && cell.ports == 4); }

// Port p's references in symbol l start at subcarrier *first and come every sixth. False if none.
static bool references(int p, int l, int *first, Cf *out) {
  int s = l % 7, slot = 10 + l / 7, v;
  if (p < 2 ? s != 0 && s != 4 : s != 1) return false;
  if (p == 0) v = s ? 3 : 0;
  else if (p == 1) v = s ? 0 : 3;
  else v = 3 * (slot % 2) + (p == 3 ? 3 : 0);
  *first = (v + cell.id) % 6;
  static uint8_t bit[440];
  gold(1024u * (7 * (slot + 1) + s + 1) * (2 * cell.id + 1) + 2 * cell.id + 1, 440, bit);
  for (int m = 0; m < 2 * cell.blocks; m++) {
    int at = 2 * (m + 110 - cell.blocks);
    out[m] = {bit[at] ? -(float)M_SQRT1_2 : (float)M_SQRT1_2, bit[at + 1] ? -(float)M_SQRT1_2 : (float)M_SQRT1_2};
  }
  return true;
}

static void estimate() {
  static Cf ref[200], before[200], comb[400];
  const int n = 2 * cell.blocks;
  int first;
  // The carrier offset left over turns the second slot against the first.
  Cf turned = {0, 0};
  for (int l : {0, 4}) {
    references(0, l, &first, ref);
    for (int m = 0; m < n; m++) before[m] = mulConj(y[l][first + 6 * m], ref[m]);
    references(0, l + 7, &first, ref);
    for (int m = 0; m < n; m++) {
      Cf t = mulConj(mulConj(y[l + 7][first + 6 * m], ref[m]), before[m]);
      turned.re += t.re;
      turned.im += t.im;
    }
  }
  float perUs = atan2f(turned.im, turned.re) / 500;
  for (int l = 0; l < SYMBOLS; l++) {
    Cf t = unit(-perUs * symbolAt(l));
    for (int k = 0; k < cell.carriers; k++) y[l][k] = mul(y[l][k], t);
  }

  float noise = 0;
  int noises = 0;
  float slope = 0;                           // the delay left over, as a turn from one comb tooth to the next
  for (int p = 0; p < cell.ports; p++) {
    memset(comb, 0, sizeof comb);
    float count[2] = {0, 0};
    for (int l = 0; l < SYMBOLS; l++) {
      if (!references(p, l, &first, ref)) continue;
      int half = first >= 3;
      for (int m = 0; m < n; m++) {
        Cf v = mulConj(y[l][first + 6 * m], ref[m]);
        comb[2 * m + half].re += v.re;
        comb[2 * m + half].im += v.im;
      }
      count[half]++;
    }
    for (int i = 0; i < 2 * n; i++) comb[i] = {comb[i].re / count[i & 1], comb[i].im / count[i & 1]};
    if (!p) {
      Cf sum = {0, 0};
      for (int i = 1; i < 2 * n; i++) {
        Cf t = mulConj(comb[i], comb[i - 1]);
        sum.re += t.re;
        sum.im += t.im;
      }
      slope = atan2f(sum.im, sum.re);
    }
    for (int i = 0; i < 2 * n; i++) comb[i] = mul(comb[i], unit(-slope * i));
    for (int i = 1; i < 2 * n - 1; i++) {
      if (!power(comb[i - 1]) || !power(comb[i]) || !power(comb[i + 1])) continue;
      Cf d = {comb[i - 1].re - 2 * comb[i].re + comb[i + 1].re, comb[i - 1].im - 2 * comb[i].im + comb[i + 1].im};
      noise += power(d) / 6 * count[0];
      noises++;
    }
    static Cf smooth[400];
    for (int i = 0; i < 2 * n; i++) {        // over 9 teeth, 400 kHz, less at the edges
      Cf sum = {0, 0};
      float weight = 0;
      for (int j = std::max(0, i - 4); j <= std::min(2 * n - 1, i + 4); j++) {
        if (!power(comb[j])) continue;
        float w = 5 - abs(i - j);
        sum.re += w * comb[j].re;
        sum.im += w * comb[j].im;
        weight += w;
      }
      smooth[i] = weight ? Cf{sum.re / weight, sum.im / weight} : Cf{0, 0};
    }
    const int start = cell.id % 3;
    for (int k = 0; k < cell.carriers; k++) {
      float where = (k - start) / 3.0f;
      int i = std::clamp((int)floorf(where), 0, 2 * n - 2);
      float t = std::clamp(where - i, 0.0f, 1.0f);
      Cf v = {smooth[i].re * (1 - t) + smooth[i + 1].re * t, smooth[i].im * (1 - t) + smooth[i + 1].im * t};
      h[p][k] = mul(v, unit(slope * where));
    }
  }
  cell.noise = noises ? noise / noises : 1;
}

// Two neighbouring subcarriers to four soft bits, positive for 0, undoing how antennas share them.
static void pair(int l, int k0, int k1, bool alternate, float out[4]) {
  Cf r0 = y[l][k0], r1 = y[l][k1], a, b;
  if (cell.ports == 1) {
    a = mulConj(r0, h[0][k0]);
    b = mulConj(r1, h[0][k1]);
  } else {
    int p = cell.ports == 4 && alternate, q = cell.ports == 4 ? p + 2 : 1;
    Cf u = mulConj(r0, h[p][k0]), v = mulConj(h[q][k1], r1), w = mulConj(r1, h[p][k1]), x = mulConj(h[q][k0], r0);
    a = {(u.re + v.re) * (float)M_SQRT1_2, (u.im + v.im) * (float)M_SQRT1_2};
    b = {(w.re - x.re) * (float)M_SQRT1_2, (w.im - x.im) * (float)M_SQRT1_2};
  }
  const float scale = 2 * (float)M_SQRT2 / (cell.noise + 1e-9f);
  out[0] = a.re * scale;
  out[1] = a.im * scale;
  out[2] = b.re * scale;
  out[3] = b.im * scale;
}

// ---- the control channel: where the message is ----------------------------------------------
static const uint8_t COLUMNS[32] = {1, 17, 9, 25, 5, 21, 13, 29, 3, 19, 11, 27, 7, 23, 15, 31, 0, 16, 8, 24, 4, 20, 12, 28, 2, 18, 10, 26, 6, 22, 14, 30};

// Fills groups in the order the control channel uses them, for a region of so many symbols.
static int controlGroups(int symbols) {
  bool used[200] = {};
  int16_t unused[200];
  const int rb = cell.blocks;
  int count = 0, n = 0;
  for (int i = 0; i < 4; i++) used[(cell.id % (2 * rb) + i * rb / 2) % (2 * rb)] = true;     // how many symbols
  for (int i = 0; i < 2 * rb; i++) if (!used[i]) unused[count++] = i;
  static const int SIXTHS[4] = {1, 3, 6, 12};
  const int acks = (SIXTHS[cell.phich & 3] * rb + 47) / 48;                                  // acknowledgements
  for (int a = 0; a < acks; a++)
    for (int i = 0; i < 3; i++) used[unused[(cell.id + a + ((cell.phich & 4) ? 0 : i * count / 3)) % count]] |= !(cell.phich & 4) || !i;
  for (int k = 0; k < cell.carriers; k++)
    for (int l = 0; l < symbols; l++) {
      bool wide = l == 0 || (l == 1 && cell.ports == 4);
      if (k % (wide ? 6 : 4) == 0 && (l || !used[k / 6])) plain[n++] = {(int8_t)l, (int16_t)k};
    }
  const int rows = (n + 31) / 32, blank = 32 * rows - n;
  int m = 0;
  for (int c = 0; c < 32; c++)
    for (int r = 0; r < rows; r++) {
      int i = 32 * r + COLUMNS[c] - blank;
      if (i >= 0) order[m++] = i;
    }
  for (int i = 0; i < n; i++) groups[order[(i + cell.id) % n]] = plain[i];
  return n;
}

// Undoes a rate 1/3 tail-biting convolutional code over n bits.
static void viterbi(const float *in, int n, uint8_t *out) {
  float score[64] = {}, next[64];
  for (int i = 0; i < 3 * n; i++) {
    const float *s = in + 3 * (i % n);
    for (int to = 0; to < 64; to++) {
      float best = -1e30f;
      for (int old = 0; old < 2; old++) {
        int state = (to << 1 & 63) | old, reg = (to >> 5) << 6 | state;
        float v = score[state] + (__builtin_parity(reg & 0133) ? -s[0] : s[0]) + (__builtin_parity(reg & 0171) ? -s[1] : s[1]) +
                  (__builtin_parity(reg & 0165) ? -s[2] : s[2]);
        if (v > best) {
          best = v;
          trellis[i][to] = old;
        }
      }
      next[to] = best;
    }
    memcpy(score, next, sizeof score);
  }
  int state = std::max_element(score, score + 64) - score;
  for (int i = 3 * n - 1; i >= n; i--) {
    if (i < 2 * n) out[i - n] = state >> 5;
    state = (state << 1 & 63) | trellis[i][state];
  }
}

struct Grant {
  int symbols;                               // taken by the control channel, at the start
  int bits, version;                         // the message's size, and which part of its coding this is
  int count;
  uint8_t block[2][100];                     // resource blocks used in each slot, in order
};

// Blocks spread over the channel (36.211 6.2.3.2).
static void spread(int gap2, int first, int count, Grant *g) {
  const int rb = cell.blocks;
  const int gap = rb < 27 ? (rb == 15 ? 8 : 12) : rb == 50 ? (gap2 ? 9 : 27) : rb == 75 ? (gap2 ? 16 : 32) : gap2 ? 16 : 48;
  const int p = rb < 27 ? 2 : rb < 64 ? 3 : 4;
  const int span = gap2 ? 2 * gap : 2 * std::min(gap, rb - gap), rows = (span + 4 * p - 1) / (4 * p) * p, blank = 4 * rows - span;
  for (int v = 0; v < count; v++) {
    int n = first + v, t = n % span, base = span * (n / span);
    int a = 2 * rows * (t % 2) + t / 2, b = rows * (t % 4) + t / 4, even;
    if (blank && t >= span - blank) even = a - rows + (t % 2 ? 0 : blank / 2);
    else even = blank && t % 4 >= 2 ? b - blank / 2 : b;
    for (int slot = 0; slot < 2; slot++) {
      int w = slot ? (even + span / 2) % span : even;
      g->block[slot][v] = (w >= span / 2 ? w + gap - span / 2 : w) + base;
    }
  }
  for (auto &b : g->block) std::sort(b, b + count);
}

// A run of blocks packed into one number (36.213 7.1.6.3). False if it can't be.
static bool unpackRun(int value, int n, int *first, int *count) {
  int a = value / n, b = value % n;
  if (a + b < n) *count = a + 1, *first = b;
  else *count = n - a + 1, *first = n - 1 - b;
  return *count >= 1 && *first >= 0 && *first + *count <= n;
}

// Reads a decoded pointer to the message. False if it makes no sense.
static bool readGrant(const uint8_t *bit, bool compact, int part, Grant *g) {
  static const int SIZE_2[27] = {32, 56, 72, 104, 120, 144, 176, 224, 256, 296, 328, 376, 440, 488, 552, 600, 632, 696, 776, 840, 904, 1000, 1064, 0, 0, 0, 0};
  static const int SIZE_3[27] = {56, 88, 144, 176, 208, 224, 256, 328, 392, 456, 504, 584, 680, 744, 840, 904, 968, 1064, 0, 0, 0, 0, 0, 0, 0, 0, 0};
  static const int SIZE_C[32] = {40, 56, 72, 120, 136, 144, 176, 208, 224, 256, 280, 296, 328, 336, 392, 488, 552, 600, 632, 696, 776, 840, 904, 1000, 0, 0, 0, 0, 0, 0, 0, 0};
  const int rb = cell.blocks;
  int first, count;
  if (compact) {
    const int step = rb < 50 ? 2 : 4, hasGap = rb >= 50, gap2 = hasGap && bit[0];
    const int gap = rb < 27 ? (rb == 15 ? 8 : 12) : rb == 50 ? 27 : rb == 75 ? 32 : 48, small = rb == 50 ? 9 : 16;
    const int one = 2 * std::min(gap, rb - gap) / step, n = gap2 ? rb / (2 * small) * 2 * small / step : one, r = bitsFor(one * (one + 1) / 2);
    if (!unpackRun(number(bit + hasGap, r), n, &first, &count)) return false;
    spread(gap2, first * step, count * step, g);
    g->count = count * step;
    g->bits = SIZE_C[number(bit + hasGap + r, 5)];
    static const int VERSIONS[4] = {0, 2, 3, 1};
    g->version = VERSIONS[part];
    return g->bits;
  }
  const int r = bitsFor(rb * (rb + 1) / 2);
  if (!bit[0] || !unpackRun(number(bit + 2, r), rb, &first, &count)) return false;
  int size = number(bit + 2 + r, 5);
  if (size > 26) return false;
  g->bits = (bit[14 + r] ? SIZE_3 : SIZE_2)[size];
  g->version = number(bit + 11 + r, 2);
  g->count = count;
  if (bit[1]) spread(rb >= 50 && bit[10 + r], first, count, g);
  else for (int i = 0; i < count; i++) g->block[0][i] = g->block[1][i] = first + i;
  return g->bits;
}

static bool findGrant(int part, Grant *g) {
  const int rb = cell.blocks;
  int full = 15 + bitsFor(rb * (rb + 1) / 2);
  for (int odd : {12, 14, 16, 20, 24, 26, 32, 40, 44, 56}) if (full == odd) { full++; break; }
  const int step = rb < 50 ? 2 : 4, gap = rb < 27 ? (rb == 15 ? 8 : 12) : rb == 50 ? 27 : rb == 75 ? 32 : 48;
  const int one = 2 * std::min(gap, rb - gap) / step, compact = (rb >= 50) + bitsFor(one * (one + 1) / 2) + 5;
  uint8_t *const scrambled = scramble;       // free until gather() needs it
  gold(5 << 9 | cell.id, 16 * 72, scrambled);
  for (int symbols = 1; symbols <= 3; symbols++) {
    const int n = controlGroups(symbols), elements = std::min(n / 9, 16);
    for (int q = 0; q < 9 * elements; q++) {
      Group at = groups[q];
      bool wide = at.l == 0 || (at.l == 1 && cell.ports == 4);
      int k[4], have = 0;
      for (int c = 0; have < 4; c++) if (!wide || (at.k + c) % 3 != cell.id % 3) k[have++] = at.k + c;
      pair(at.l, k[0], k[1], false, value + 8 * q);
      pair(at.l, k[2], k[3], true, value + 8 * q + 4);
    }
    for (int i = 0; i < 72 * elements; i++) if (scrambled[i]) value[i] = -value[i];
    for (int size : {8, 4})
      for (int start = 0; start + size <= elements; start += size)
        for (int form = 0; form < 2; form++) {
          const int payload = form ? compact : full, bits = payload + 16, rows = (bits + 31) / 32, blank = 32 * rows - bits;
          float in[192] = {};
          int order[192], m = 0;
          for (int stream = 0; stream < 3; stream++)
            for (int c = 0; c < 32; c++)
              for (int r = 0; r < rows; r++) {
                int i = 32 * r + COLUMNS[c] - blank;
                if (i >= 0) order[m++] = 3 * i + stream;
              }
          for (int i = 0; i < 72 * size; i++) in[order[i % m]] += value[72 * start + i];
          uint8_t bit[64];
          viterbi(in, bits, bit);
          if ((check(bit, payload, 0x1021, 16) ^ number(bit + payload, 16)) != 0xffff) continue;   // meant for everyone
          g->symbols = symbols;
          if (readGrant(bit, form, part, g)) return true;
        }
  }
  return false;
}

// ---- the message ----------------------------------------------------------------------------
static inline float larger(float a, float b) {   // log(exp(a) + exp(b)), nearly
  float d = fabsf(a - b);
  return std::max(a, b) + (d < 2.5f ? 0.69f - 0.28f * d : 0);
}
// One of the turbo code's two halves. n bits and 3 to end on.
static void half(const float *bits, const float *parity, int n, float *out) {
  static int8_t next[8][2], sent[8][2];
  if (!next[0][1])
    for (int s = 0; s < 8; s++)
      for (int u = 0; u < 2; u++) {
        int a = s >> 2, b = s >> 1 & 1, c = s & 1, f = u ^ b ^ c;
        sent[s][u] = f ^ a ^ c;
        next[s][u] = f << 2 | a << 1 | b;
      }
  const float NEVER = -1e9f;
  for (int s = 0; s < 8; s++) alpha[s] = s ? NEVER : 0;
  for (int t = 0; t < n + 3; t++) {
    const float *a = alpha + 8 * t;
    float *b = alpha + 8 * t + 8;
    std::fill(b, b + 8, NEVER);
    for (int s = 0; s < 8; s++)
      for (int u = 0; u < 2; u++) {
        if (t >= n && u != ((s >> 1 ^ s) & 1)) continue;
        float v = a[s] + 0.5f * ((u ? -bits[t] : bits[t]) + (sent[s][u] ? -parity[t] : parity[t]));
        b[next[s][u]] = larger(b[next[s][u]], v);
      }
    float top = *std::max_element(b, b + 8);
    for (int s = 0; s < 8; s++) b[s] = std::max(b[s] - top, NEVER);
  }
  float beta[8], before[8];
  for (int s = 0; s < 8; s++) beta[s] = s ? NEVER : 0;
  for (int t = n + 2; t >= 0; t--) {
    const float *a = alpha + 8 * t;
    float is[2] = {NEVER * 2, NEVER * 2};
    for (int s = 0; s < 8; s++) {
      before[s] = NEVER;
      for (int u = 0; u < 2; u++) {
        if (t >= n && u != ((s >> 1 ^ s) & 1)) continue;
        float v = beta[next[s][u]] + 0.5f * ((u ? -bits[t] : bits[t]) + (sent[s][u] ? -parity[t] : parity[t]));
        before[s] = larger(before[s], v);
        is[u] = larger(is[u], v + a[s]);
      }
    }
    if (t < n) out[t] = is[0] - is[1];
    float top = *std::max_element(before, before + 8);
    for (int s = 0; s < 8; s++) beta[s] = std::max(before[s] - top, NEVER);
  }
}

static bool turbo(const float *in, int n, uint8_t *out) {
  static const int16_t SHUFFLE[][3] = {
    {56, 19, 42}, {80, 11, 20}, {96, 11, 24}, {128, 15, 32}, {144, 17, 108}, {160, 21, 120}, {168, 101, 84}, {200, 13, 50}, {232, 85, 58},
    {248, 33, 62}, {280, 103, 210}, {304, 37, 76}, {320, 21, 120}, {352, 21, 44}, {360, 133, 90}, {400, 151, 40}, {416, 25, 52}, {464, 247, 58},
    {480, 89, 180}, {512, 31, 64}, {528, 17, 66}, {576, 65, 96}, {608, 37, 76}, {624, 41, 234}, {656, 185, 82}, {704, 155, 44}, {720, 79, 120},
    {768, 217, 48}, {800, 17, 80}, {864, 17, 48}, {928, 15, 58}, {992, 65, 124}, {1024, 31, 64}, {1088, 171, 204}};
  const int16_t *f = nullptr;
  for (auto &s : SHUFFLE) if (s[0] == n) f = s;
  if (!f) return false;
  const int d = n + 4;
  const float *d0 = in, *d1 = in + d, *d2 = in + 2 * d;
  float *s1 = scratch, *p1 = s1 + MAX_CODED, *s2 = p1 + MAX_CODED, *p2 = s2 + MAX_CODED, *e1 = p2 + MAX_CODED, *e2 = e1 + MAX_CODED, *l = e2 + MAX_CODED;
  auto at = [&](int i) { return (int)((f[1] * (int64_t)i + f[2] * (int64_t)i % n * i) % n); };
  std::copy(d1, d1 + n, p1);
  std::copy(d2, d2 + n, p2);
  std::fill(e2, e2 + n, 0.0f);
  const float ends[4][3] = {{d0[n], d2[n], d1[n + 1]}, {d1[n], d0[n + 1], d2[n + 1]}, {d0[n + 2], d2[n + 2], d1[n + 3]}, {d1[n + 2], d0[n + 3], d2[n + 3]}};
  float *const tails[4] = {s1, p1, s2, p2};
  for (int i = 0; i < 4; i++) std::copy(ends[i], ends[i] + 3, tails[i] + n);
  for (int lap = 0; lap < 10; lap++) {
    for (int i = 0; i < n; i++) s1[i] = d0[i] + e2[i];
    half(s1, p1, n, l);
    for (int i = 0; i < n; i++) e1[i] = l[i] - s1[i];
    for (int i = 0; i < n; i++) s2[i] = d0[at(i)] + e1[at(i)];
    half(s2, p2, n, l);
    bool any = false;
    for (int i = 0; i < n; i++) {
      e2[at(i)] = l[i] - s2[i];
      out[at(i)] = l[i] < 0;
      any |= l[i] < 0;
    }
    if (any && !check(out, n, 0x864cfb, 24)) return true;
  }
  return false;
}

// Adds what these samples hold of the message to soft[].
static void gather(const Grant &g) {
  static const uint8_t REVERSED[32] = {0, 16, 8, 24, 4, 20, 12, 28, 2, 18, 10, 26, 6, 22, 14, 30, 1, 17, 9, 25, 5, 21, 13, 29, 3, 19, 11, 27, 7, 23, 15, 31};
  const int coded = g.bits + 28, rows = (coded + 31) / 32, n = 32 * rows, blank = n - coded;
  for (int k = 0; k < n; k++) {
    int i = REVERSED[k / rows] + 32 * (k % rows), j = (i + 1) % n;
    place[k] = i >= blank ? i - blank : -1;
    place[n + 2 * k] = i >= blank ? coded + i - blank : -1;
    place[n + 2 * k + 1] = j >= blank ? 2 * coded + j - blank : -1;
  }
  gold(0xffffu << 14 | 5 << 9 | cell.id, 2 * std::min(12 * g.count * SYMBOLS, MAX_CARRIERS * SYMBOLS), scramble);
  int to = rows * (24 * g.version + 2), bit = 0;
  bool alternate = false;
  for (int l = g.symbols; l < SYMBOLS; l++) {
    int held = -1;
    for (int b = 0; b < g.count; b++)
      for (int k = 12 * g.block[l / 7][b], end = k + 12; k < end; k++) {
        if (hasReference(l) && (cell.ports > 1 ? k % 3 == cell.id % 3 : k % 6 == (cell.id + (l % 7 ? 3 : 0)) % 6)) continue;
        if ((l == 5 || l == 6) && abs(2 * k + 1 - cell.carriers) < 72) continue;                 // the sync signals
        if (held < 0) {
          held = k;
          continue;
        }
        float v[4];
        pair(l, held, k, alternate, v);
        alternate = !alternate;
        held = -1;
        for (float x : v) {
          while (place[to % (3 * n)] < 0) to++;
          soft[place[to++ % (3 * n)]] += scramble[bit++] ? -x : x;
        }
      }
  }
}

static bool parse(const uint8_t *bit, int n, NetworkInfo *info) {
  int at = 0;
  auto get = [&](int size) { int v = number(bit + at, size); at += size; return v; };
  if (get(2) != 1) return false;             // some other message
  at += 4;
  NetworkInfo out = {};
  int count = get(3) + 1, country = 0;
  if (count > 6) return false;
  for (int i = 0; i < count; i++) {
    if (get(1)) {
      country = 0;
      for (int d = 0; d < 3; d++) country = 10 * country + get(4);
    }
    int digits = 2 + get(1), network = 0;
    for (int d = 0; d < digits; d++) network = 10 * network + get(4);
    at++;
    out.code[i] = {country, network, digits};
    if (at + 60 > n) return false;
  }
  out.area = get(16);
  out.cell = get(28);
  out.count = count;
  *info = out;
  return true;
}

NetworkResult networkRead(const uint32_t *samples, float offsetHz, const LteCell &c, NetworkInfo *info) {
  static const float MHZ[4] = {3, 5, 10, 15};
  static const int BLOCKS[4] = {15, 25, 50, 75};
  if (!c.info.ports) return NETWORK_NOTHING;
  int blocks = c.info.mhz == 20 ? 100 : 0;
  for (int i = 0; i < 4; i++) if (c.info.mhz == MHZ[i]) blocks = BLOCKS[i];
  if (!blocks) return NETWORK_NOTHING;
  cell = {c.id, c.info.ports, blocks, 12 * blocks, c.info.phich, 1};
  if (!demodulate(samples, c.at + FILTER_DELAY - PSS_AT, offsetHz + c.offsetHz)) return NETWORK_NOTHING;
  estimate();
  static Grant g;
  if (!findGrant(c.info.frame / 2 % 4, &g)) return NETWORK_NOTHING;

  static int lastId = -1, lastBits, tries;   // the same message is repeated for a long time
  static float lastOffset;
  if (lastId != c.id || lastBits != g.bits || fabsf(lastOffset - offsetHz) > 1 || ++tries > 12) {
    memset(soft, 0, 3 * MAX_CODED * sizeof *soft);
    tries = 0;
  }
  lastId = c.id;
  lastBits = g.bits;
  lastOffset = offsetHz;
  gather(g);
  static uint8_t bit[MAX_BLOCK];
  if (!turbo(soft, g.bits + 24, bit)) return NETWORK_HALF;
  lastId = -1;
  return parse(bit, g.bits, info) ? NETWORK_READ : NETWORK_HALF;
}
