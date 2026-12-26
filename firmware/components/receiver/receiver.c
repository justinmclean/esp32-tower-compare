// ESP32-S3 snapshot receiver, reduced from ESP-SDR main/targets/esp32s3/receiver.c.
#include "receiver.h"
#include <string.h>
#include "esp_event.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "heap_memory_layout.h"
#include "nvs_flash.h"
#include "soc/soc.h"
#include "rx_lo.h"
#include "rx_recalibration.h"

// The capture engine writes straight to this 64 KiB bank. Nothing else may live there, in
// either its DRAM or IRAM alias. Static sections are checked by sram_guard.ld.
#define IQ_BASE   0x3fcd0000
#define IQ_END    0x3fce0000
#define IQ_BUFFER ((volatile uint32_t *)IQ_BASE)
SOC_RESERVE_MEMORY_REGION(IQ_BASE, IQ_END, s3_rf_dump);

#define SRAM_OWNER_REG 0x600c101cu
#define DUMP_CTRL_REG  0x60033d5cu
#define DUMP_LANE_REG  0x60033d90u
#define AGC_CTRL7_REG  0x6001c02cu
#define DUMP_ENABLE    (1u << 31)
#define DUMP_TRIGGER   (1u << 19)
#define DUMP_DONE      (1u << 18)
#define UNWRITTEN      0xa5a0055au
#define TIMEOUT_US     20000

extern void stop_tx_tone(unsigned);
extern void rom_pbus_workmode(void);
extern void rom_pbus_xpd_rx_on(unsigned);
extern void rom_pbus_xpd_tx_off(void);
extern void rom_set_rxclk_en(unsigned);
extern void set_chanfreq(unsigned, unsigned);
extern void set_rf_freq_offset(unsigned, unsigned, int);
extern bool rx_gain_verified_apply(bool manual, unsigned index);
extern bool rx_gain_verified_check(unsigned index);

static const char *TAG = "receiver";
static unsigned tuned_mhz;
static bool ready, gain_manual;
static unsigned gain_step;

static void tune_radio(unsigned mhz) {
    static unsigned calibrated_mhz;
    if (calibrated_mhz != mhz || rx_recalibration_stale()) {
        rx_recalibrate(mhz);
        calibrated_mhz = mhz;
    }
    rx_lo_plan_t plan = rx_lo_plan(mhz);
    bool channel = (mhz >= 2412 && mhz <= 2472 && (mhz - 2412) % 5 == 0) || mhz == 2484;
    rx_lo_select(false);
    set_chanfreq(channel ? mhz : 2412, 0);
    if (!channel) set_rf_freq_offset(0, plan.mhz, plan.offset_khz);
}

// Tuned, transmitter off, receiver on, gain set. The PHY can redo its own calibration in the
// background, so this is checked before every capture.
static bool prepare(void) {
    if (ready && !rx_recalibration_stale()) return !gain_manual || rx_gain_verified_check(gain_step);
    tune_radio(tuned_mhz);
    stop_tx_tone(1);
    rom_pbus_workmode();
    rom_pbus_xpd_tx_off();
    rom_pbus_xpd_rx_on(1);
    rom_set_rxclk_en(1);
    rx_lo_select(rx_lo_plan(tuned_mhz).alternate);
    esp_rom_delay_us(3000);
    ready = true;
    if (gain_step > receiver_gain_max()) gain_step = receiver_gain_max();
    return rx_gain_verified_apply(gain_manual, gain_step);
}

bool receiver_tune(unsigned mhz) {
    if (mhz < RECEIVER_MIN_MHZ || mhz > RECEIVER_MAX_MHZ) return false;
    if (mhz != tuned_mhz) ready = false;
    tuned_mhz = mhz;
    return true;
}

unsigned receiver_gain_max(void) {
    unsigned max = (REG_READ(AGC_CTRL7_REG) >> 8) & 127u;   // the last calibrated table entry
    return max <= 82u ? max : 0u;
}

void receiver_gain_auto(void) {
    gain_manual = false;
    ready = false;
}

void receiver_gain_manual(unsigned step) {
    if (gain_manual && gain_step == step) return;
    gain_manual = true;
    gain_step = step;
    ready = false;
}

const uint32_t *receiver_capture(unsigned n, receiver_rate_t rate) {
    int64_t at;
    return receiver_capture_at(n, rate, 0, &at);
}

const uint32_t *receiver_capture_at(unsigned n, receiver_rate_t rate, int64_t when, int64_t *at) {
    if (!n || n > RECEIVER_MAX_SAMPLES || !prepare()) return NULL;

    // Mark every word, so samples the engine never wrote can't pass as signal.
    for (unsigned j = 0; j < n; j++) IQ_BUFFER[j] = UNWRITTEN;

    if (when - esp_timer_get_time() < 20000)
        while (esp_timer_get_time() < when) {}
    uint32_t owner = REG_READ(SRAM_OWNER_REG);
    int64_t start = *at = esp_timer_get_time();
    REG_WRITE(DUMP_CTRL_REG, 0);
    REG_WRITE(DUMP_LANE_REG, 0 | (1u << 6) | (2u << 12) | (3u << 18));   // I and Q
    REG_WRITE(SRAM_OWNER_REG, (owner & ~15u) | 4u);
    uint32_t ctrl = DUMP_ENABLE | (rate == RECEIVER_40_MSPS ? 1u << 15 : 1u << 16) | n;
    REG_WRITE(DUMP_CTRL_REG, ctrl);
    REG_WRITE(DUMP_CTRL_REG, ctrl | DUMP_TRIGGER);
    REG_WRITE(DUMP_CTRL_REG, ctrl);
    bool done;
    do done = REG_READ(DUMP_CTRL_REG) & DUMP_DONE;
    while (!done && esp_timer_get_time() - start < TIMEOUT_US);
    REG_WRITE(DUMP_CTRL_REG, 0);
    REG_WRITE(SRAM_OWNER_REG, owner);
    if (!done) return NULL;
    for (unsigned j = 0; j < n; j++)
        if (IQ_BUFFER[j] == UNWRITTEN) return NULL;
    return (const uint32_t *)IQ_BASE;
}

bool receiver_init(unsigned mhz) {
    if (!receiver_tune(mhz)) return false;
    // The PHY keeps its calibration in NVS. Never erase NVS to make room: other apps share it when
    // this runs from a launcher slot. Without it the radio just calibrates again at each start.
    esp_err_t e = nvs_flash_init();
    if (e != ESP_OK) ESP_LOGW(TAG, "no NVS: %s", esp_err_to_name(e));
    // Wi-Fi is started only to power up and calibrate the radio. It joins nothing.
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    cfg.nvs_enable = false;
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_NULL));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
    ESP_ERROR_CHECK(esp_wifi_set_promiscuous(true));
    ESP_ERROR_CHECK(esp_wifi_set_channel(1, WIFI_SECOND_CHAN_NONE));
    bool ok = prepare();
    ESP_LOGI(TAG, "tuned to %u MHz, %u gain steps%s", tuned_mhz, receiver_gain_max(), ok ? "" : " (gain not set)");
    return ok;
}
