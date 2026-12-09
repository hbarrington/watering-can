#pragma once

#include <stdbool.h>
#include <stdint.h>

#define RELAY_MAX_CHANNELS 4

// Configures `count` GPIOs (from gpio_nums[0..count-1]) as relay outputs and
// immediately drives them all to de-energized. `active_low[i]` selects the
// polarity for channel i independently: true means driving that pin LOW
// energizes the relay (confirmed on the LAFVIN dual-relay module used so
// far -- see samples/relay-demo/README.md's "Learnings" section for how
// that was diagnosed). `count` is clamped to RELAY_MAX_CHANNELS.
//
// Per-channel polarity exists because a single pot module can end up
// driving two relay modules from two different vendors with two different
// H/L trigger jumper defaults (e.g. an active-HIGH Adafruit Power Relay
// FeatherWing for the warming pad alongside an ALMOCN-kit relay module for
// the water pump, whose jumper position isn't guaranteed to match -- see
// hardware_bom.md). An earlier version of this module took one active_low
// flag for the whole bank, which was fine with a single relay but silently
// wrong the moment a second relay with different polarity was added.
void relay_controller_init(const uint8_t *gpio_nums, const bool *active_low, uint8_t count);

// Energizes or de-energizes relay `index` (0-based, < count passed to init).
// Out-of-range indices are logged and ignored.
void relay_controller_set(uint8_t index, bool energized);

// Returns whether relay `index` is currently energized, per our own tracked
// state (not an actual GPIO readback). False for an out-of-range index.
bool relay_controller_is_energized(uint8_t index);
