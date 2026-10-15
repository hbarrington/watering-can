#pragma once

#include <stdbool.h>
#include "esp_err.h"

typedef struct {
    float temperature_c;
    float humidity_pct;
} dht11_reading_t;

// Configures `gpio_num` as an open-drain I/O pin for the DHT11's single-wire
// bus. Call once at startup; doesn't touch the bus itself (no read happens
// until dht11_read() is called).
esp_err_t dht11_init(int gpio_num);

// Reads temperature/humidity. The DHT11 datasheet asks for at least ~1s
// between bus transactions, so a call made within DHT11_MIN_INTERVAL_MS of
// the last successful one returns that cached reading instead of re-driving
// the bus -- callers don't need to rate-limit themselves.
//
// A real bus read blocks for ~20-25ms (the bulk of it a mandatory >=18ms
// start pulse) and briefly disables interrupts on this core for the
// microsecond-timed handshake/bit-read portion (a few ms) -- fine for an
// on-demand HTTP-triggered read, not something to call from a tight loop.
//
// Returns ESP_ERR_TIMEOUT if the sensor never responds (likely not wired,
// miswired, or the wrong GPIO), ESP_ERR_INVALID_CRC if a response's checksum
// doesn't match (electrical noise, bad timing), ESP_ERR_INVALID_STATE if
// dht11_init() hasn't been called.
esp_err_t dht11_read(dht11_reading_t *out);
