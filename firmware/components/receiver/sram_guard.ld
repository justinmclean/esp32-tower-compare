/* The RF capture engine writes 0x3fcd0000 to 0x3fcdffff (0x403c0000 seen as IRAM).
 * ESP-SDR also guards the two banks below it, for its continuous ring; snapshots don't use them. */
ASSERT(_iram_end <= 0x403c0000, "RF capture bank overlaps IRAM")
ASSERT(_data_end <= 0x3fcd0000, "RF capture bank overlaps data")
ASSERT(_bss_end <= 0x3fcd0000, "RF capture bank overlaps BSS")
