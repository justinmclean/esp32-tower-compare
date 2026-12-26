// Radio snapshots on the ESP32-S3, reduced from ESP-SDR (https://github.com/ESPARGOS/esp-sdr).
// Receive only: tune, capture a burst of raw I/Q, stop. Not safe to call from two tasks.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define RECEIVER_MIN_MHZ     1831u
#define RECEIVER_MAX_MHZ     2799u
#define RECEIVER_MAX_SAMPLES 16380u

typedef enum { RECEIVER_40_MSPS, RECEIVER_16_MSPS } receiver_rate_t;

// Starts the radio and tunes to mhz.
bool receiver_init(unsigned mhz);

// Takes effect at the next capture.
bool receiver_tune(unsigned mhz);

// Hardware automatic gain (the default), or a fixed step up to receiver_gain_max().
// Steps are PHY table positions, not dB.
void receiver_gain_auto(void);
void receiver_gain_manual(unsigned step);
unsigned receiver_gain_max(void);

// Captures n samples and stops. NULL on failure. The samples stay valid until the next capture:
// bits 0-9 are Q and 10-19 are I (both signed), 20-27 the gain step.
// The caller must stop SPI traffic to the display first, to keep noise down.
const uint32_t *receiver_capture(unsigned n, receiver_rate_t rate);

// The same, but starting at a given esp_timer time, if that is no more than 20 ms off. At is set
// to when it did start.
const uint32_t *receiver_capture_at(unsigned n, receiver_rate_t rate, int64_t when, int64_t *at);

// Q is in the low bits: the other way round, everything lands mirrored about the tuned frequency.
static inline int receiver_q(uint32_t w) { return (int32_t)(w << 22) >> 22; }
static inline int receiver_i(uint32_t w) { return (int32_t)(w << 12) >> 22; }

#ifdef __cplusplus
}
#endif
