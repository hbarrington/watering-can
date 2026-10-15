#pragma once

#include "esp_err.h"

typedef struct {
    float temperature_c;
} ds18b20_reading_t;

// Configures `gpio_num` as an open-drain I/O pin for the DS18B20's
// single-wire (1-Wire) bus. Call once at startup; doesn't touch the bus
// itself (no conversion happens until ds18b20_read() is called).
//
// Assumes exactly one DS18B20 on this bus -- uses the 1-Wire "Skip ROM"
// command rather than a 64-bit ROM search/match, which is simpler but
// will misbehave if more than one 1-Wire device ever ends up sharing
// this GPIO. Fine for this project's one-probe-per-pot wiring.
esp_err_t ds18b20_init(int gpio_num);

// Triggers a temperature conversion and reads the result, validating the
// scratchpad's CRC8 before trusting it. Blocks for ~750ms -- the
// sensor's own factory-default (12-bit) conversion time, which this
// driver doesn't change -- plus a few ms of bus I/O. The FreeRTOS
// scheduler and interrupts stay enabled for that 750ms wait (only the
// microsecond-timed bit-banging immediately before/after it briefly
// disables interrupts, a few ms at most), so this is safe to call from
// a normal task, just not a tight loop.
//
// A call made within DS18B20_MIN_INTERVAL_MS of the last successful read
// returns that cached reading instead of re-triggering a conversion --
// callers don't need to rate-limit themselves.
//
// Returns ESP_ERR_NOT_FOUND if no presence pulse is seen (not wired,
// miswired, or the wrong GPIO), ESP_ERR_INVALID_CRC if the scratchpad's
// checksum doesn't match (electrical noise, bad timing, or a probe cable
// run that's too long/unshielded), ESP_ERR_INVALID_STATE if
// ds18b20_init() hasn't been called.
esp_err_t ds18b20_read(ds18b20_reading_t *out);
