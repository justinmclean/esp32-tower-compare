// Checks the activity estimate on made-up LTE carriers of known load.
//   c++ -O2 -std=c++17 -Ifirmware/src -Ifirmware/components/receiver -Ifirmware/components/receiver/include \
//     test/activity_test.cpp firmware/components/receiver/spectrum.c -o /tmp/activity_test && /tmp/activity_test
#include <cassert>
#include <complex>
#include <cstdio>
#include <random>
#include <vector>
#include "activity.h"
#include "receiver.h"
typedef std::complex<float> C;
static std::mt19937 rng(2);
static std::normal_distribution<float> gauss(0, (float)M_SQRT1_2);
static const float FS = 40e6f;

// One snapshot of a 10 MHz carrier with two antennas' reference signals and 3 control symbols.
// Data comes in resource blocks, each used or not for a whole subframe.
static std::vector<uint32_t> snapshot(double load, float rms, float noise) {
  const int SC = 600, START = rng() % 14;
  std::vector<C> out(RECEIVER_MAX_SAMPLES);
  const float T = 1 / 15e3f, SYM = T + 4.69e-6f, scale = rms / std::sqrt((float)SC);
  float begin = -(float)(rng() % 70) * 1e-6f;
  std::vector<char> used(50);
  for (char &u : used) u = (rng() % 10000) < load * 10000;
  for (int s = 0; begin + s * SYM < out.size() / FS; s++) {
    int l = (START + s) % 14, slot = l % 7;
    if (l == 0) for (char &u : used) u = (rng() % 10000) < load * 10000;
    int a = std::max(0, (int)std::ceil((begin + s * SYM) * FS)), b = std::min((int)out.size(), (int)std::ceil((begin + (s + 1) * SYM) * FS));
    for (int k = 0; k < SC; k++) {
      bool crs = (slot == 0 || slot == 4) && (k % 3 == 0);
      bool on = crs || (l < 2 ? (rng() % 100) < 15 + 60 * load : used[k / 12]);
      if (!on) continue;
      float w = 2 * (float)M_PI * (k - SC / 2 + (k >= SC / 2)) * 15e3f / FS;
      C ph = std::polar(scale, 2 * (float)M_PI * (rng() % 1000) / 1000.0f), turn = std::polar(1.0f, w);
      for (int i = a; i < b; i++) { out[i] += ph; ph *= turn; }
    }
  }
  std::vector<uint32_t> w;
  auto q = [](float v) { return (uint32_t)lrintf(std::clamp(v, -512.0f, 511.0f)) & 1023; };
  for (C v : out) w.push_back(q(v.real() + noise * gauss(rng)) | q(v.imag() + noise * gauss(rng)) << 10);
  return w;
}

static Activity a;
static void run(double load, float rms, float noise) {
  static uint32_t power[SPECTRUM_BINS];
  a.begin(-4.2f, 4.2f);
  for (int s = 0; s < Activity::SNAPSHOTS; s++) {
    auto w = snapshot(load, rms, noise);
    a.fresh();
    for (unsigned f = 0; f + SPECTRUM_BINS <= w.size(); f += SPECTRUM_BINS) { spectrum_power(&w[f], !f, power); a.add(power); }
  }
}
int main() {
  run(0, 0, 8);
  float noise = a.median();
  auto none = a.result(noise);
  printf("noise %.1f dBFS; empty: strength %.1f dB, busy %.2f\n", noise, none.strength, none.busy);
  assert(none.strength < 3 && none.busy < 0);
  for (float rms : {100.0f, 30.0f, 12.0f}) {
    printf("carrier %3.0f:", rms);
    float last = -1;
    for (double load : {0.0, 0.25, 0.5, 0.75, 1.0}) {
      run(load, rms, 8);
      auto r = a.result(noise);
      printf("  load %.2f -> %.2f (%.1f dB)", load, r.busy, r.strength);
      if (rms > 20) assert(std::fabs(r.busy - load) < 0.2f && r.busy > last - 0.02f);
      last = r.busy;
    }
    printf("\n");
  }
}
