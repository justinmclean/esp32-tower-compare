// How strong a carrier's block is, and how much of it is in use. No hardware here.
//
// The block is cut into cells 312 kHz wide and 64 us long, about one LTE symbol. A tower sends
// its reference signals all the time, so each slice of spectrum reaches full power now and then
// even when idle: that is the strength. Data fills in the gaps between, so the share of cells
// near full power is the activity. It is an estimate: nothing is decoded.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include "spectrum.h"

class Activity {
 public:
  static const int SNAPSHOTS = 24, FRAMES = 5, WIDE = 4;    // FFTs and bins to a cell
  static const int CELLS = SNAPSHOTS * 6, COLUMNS = SPECTRUM_BINS / WIDE;
  static constexpr float COLUMN_MHZ = 40.0f * WIDE / SPECTRUM_BINS;

  // From and to are in MHz from the tuned frequency.
  void begin(float from, float to) {
    first = (int)ceilf(from / COLUMN_MHZ) + COLUMNS / 2;
    last = (int)floorf(to / COLUMN_MHZ) + COLUMNS / 2;      // one past the end
    cells = frame = 0;
  }

  // One FFT's power. Call fresh() at the start of each snapshot.
  void fresh() { frame = 0; }
  void add(const uint32_t power[SPECTRUM_BINS]) {
    if (cells >= CELLS) return;
    if (!frame) std::fill(sum, sum + COLUMNS, 0.0f);
    for (int c = first; c < last; c++)
      for (int b = 0; b < WIDE; b++) sum[c] += (float)power[c * WIDE + b];
    if (++frame < FRAMES) return;
    frame = 0;
    for (int c = first; c < last; c++)
      level[c][cells] = std::clamp((spectrum_dbfs(sum[c] / (WIDE * FRAMES)) + 110) * 2, 0.0f, 255.0f);
    cells++;
  }

  // The level half the cells are under, in dBFS: the noise, on an empty frequency.
  float median() { return percentileMean(0.5f); }

  struct Result { float strength; float busy; };            // dB above noise; 0 to 1, or -1 if too weak
  Result result(float noise) {
    float full = percentileMean(0.9f);
    float strength = std::max(full - noise, 0.0f);
    int used = 0, seen = 0;
    for (int c = first; c < last; c++) {
      if (centre(c)) continue;
      float top = percentile(c, 0.9f);
      if (top < noise + CLEAR_DB) continue;                 // can't tell idle from noise
      for (int i = 0; i < cells; i++) used += level[c][i] / 2.0f - 110 > top - NEAR_DB;
      seen += cells;
    }
    if (seen * 2 < (last - first) * cells) return {strength, -1};
    float share = (float)used / seen;
    return {strength, std::clamp((share - IDLE_SHARE) / (FULL_SHARE - IDLE_SHARE), 0.0f, 1.0f)};
  }

 private:
  static constexpr float CLEAR_DB = 9, NEAR_DB = 4;
  static constexpr float IDLE_SHARE = 0.385f, FULL_SHARE = 0.975f;   // set in test/activity_test.cpp

  bool centre(int c) { return c == COLUMNS / 2 || c == COLUMNS / 2 - 1; }   // the DC removal's
  float percentile(int c, float p) {
    static uint8_t sorted[CELLS];
    std::copy(level[c], level[c] + cells, sorted);
    int k = std::min((int)(p * cells), cells - 1);
    std::nth_element(sorted, sorted + k, sorted + cells);
    return sorted[k] / 2.0f - 110;
  }
  float percentileMean(float p) {                           // over the block, averaged as power
    if (!cells) return -110;
    float total = 0;
    int n = 0;
    for (int c = first; c < last; c++) {
      if (centre(c)) continue;
      total += powf(10, percentile(c, p) / 10);
      n++;
    }
    return n ? 10 * log10f(total / n) : -110;
  }

  int first = 0, last = 0, cells = 0, frame = 0;
  float sum[COLUMNS];
  uint8_t level[COLUMNS][CELLS];                            // half dB steps above -110 dBFS
};
