#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

// Closed-loop-ish control for a pot's water pump relay, driven off the
// capacitive moisture sensor (components/moisture_sensor). Deliberately
// NOT modeled as continuous hysteresis control the way
// components/heat_control drives the warming pad -- a pump delivers a
// bounded dose and then you wait for it to reach the root zone, you don't
// run it "until the sensor reads wet". So this is a discrete pulse-then-
// soak cycle instead:
//
//   IDLE -> WATERING (bounded pulse) -> SOAKING (lockout, no new
//   decisions) -> IDLE, or -> SAFETY_FAULT from either active state.
//
// Four safeguards this module enforces, independent of each other:
//   1. Soak lockout (WC_POT_WATER_SOAK_TIME_S): no new watering decision,
//      and moisture readings aren't trusted to drive one, for a fixed
//      time after each pulse -- covers both water's real permeation
//      delay through the soil column AND the warming pad
//      (components/heat_control) trapping humidity/condensation near the
//      sensor right after a heating cycle, which can read as falsely wet.
//   2. A rolling-window cap on total pump on-time
//      (WC_POT_WATER_MAX_ON_TIME_S_PER_WINDOW over
//      WC_POT_WATER_WINDOW_HOURS), enforced BEFORE a pulse can start,
//      regardless of what the moisture sensor says. Capped in on-time
//      seconds (not milliliters) since that's what this firmware can
//      measure precisely without a flow sensor -- see Kconfig.projbuild
//      for why the default is a conservative placeholder.
//   3. Sensor plausibility: a reading that's either not reporting
//      (sensor_ok == false) or implausible (raw ADC pinned at/near a
//      rail, suggesting a disconnected/shorted input rather than real
//      soil) is debounced for a few samples, same as heat_control does
//      for a failed DS18B20 read, but if it stays bad for
//      WC_POT_WATER_MAX_IMPLAUSIBLE_READINGS samples in a row, this
//      latches a SAFETY_FAULT instead of silently never watering again
//      with no visible explanation.
//   4. Stuck-pump detection: after a pulse's soak period ends, if
//      filtered moisture hasn't risen by at least
//      WC_POT_WATER_MIN_RESPONSE_PERCENT, that's one non-response; after
//      WC_POT_WATER_MAX_CONSECUTIVE_NONRESPONSE of those in a row, this
//      latches a SAFETY_FAULT rather than continuing to run a pump that
//      may be dry (empty bucket), airlocked, clogged, or disconnected --
//      same "stop retrying and flag it" philosophy as heat_control's
//      stuck-heater check, adapted from a continuous dwell check to a
//      discrete per-pulse one since watering is event-based.
//
// Both SAFETY_FAULT reasons latch until reboot (unlike heat_control's
// OVERTEMP, which self-clears once temp drops back under the ceiling) --
// a sensor that's been reading garbage, or a pump that isn't moving
// water, are both conditions that need a human to go look, not ones
// where "the measurement came back in range" proves anything got fixed.
//
// Thread-safe: water_control_update() is meant to be called once per
// sample interval from the main sensor-polling loop/task, same cadence
// as the moisture_sensor_read() call already there; water_control_
// get_status() is meant to be called from the HTTP server's task (see
// pot_api's /status). Same mutex-guarded-snapshot pattern as
// heat_control/light_state.

typedef enum {
    WATER_CONTROL_MODE_IDLE = 0,
    WATER_CONTROL_MODE_WATERING,
    WATER_CONTROL_MODE_SOAKING,
    WATER_CONTROL_MODE_SAFETY_FAULT,
} water_control_mode_t;

typedef enum {
    WATER_CONTROL_FAULT_NONE = 0,
    WATER_CONTROL_FAULT_SENSOR_IMPLAUSIBLE,
    WATER_CONTROL_FAULT_PUMP_NOT_RESPONDING,
} water_control_fault_t;

typedef struct {
    bool available;                  // false until the first plausible reading has been processed
    bool pump_on;                    // relay's actual commanded state right now
    water_control_mode_t mode;
    water_control_fault_t fault_reason;  // meaningful only when mode == SAFETY_FAULT
    float filtered_moisture_percent; // EWMA-smoothed moisture %% last used for the decision
    int raw_moisture_percent;        // last raw (unfiltered) percent passed in
    bool sensor_plausible;           // false while consecutive implausible/missing reads are accumulating
    int64_t last_watered_s_ago;      // -1 if never watered this boot

    // Rolling-window on-time safety cap (see WC_POT_WATER_WINDOW_HOURS /
    // WC_POT_WATER_MAX_ON_TIME_S_PER_WINDOW) -- self-clearing as old
    // pulses age out of the window, NOT a latching fault.
    bool window_cap_reached;
    uint32_t window_on_time_used_s;
    uint32_t window_on_time_cap_s;
    uint32_t window_hours;

    // Soak lockout (see WC_POT_WATER_SOAK_TIME_S) -- also self-clearing.
    bool soak_lockout_active;
    uint32_t soak_remaining_s;

    // Manual override (water_control_set_override()) -- while active, the
    // automatic pulse/soak logic is suspended and the relay holds
    // override_on. A latched fault stays in mode/fault_reason underneath.
    bool override_active;
    bool override_on;
    int64_t override_remaining_s;    // -1 = no expiry (OFF until resumed); meaningless if !override_active
} water_control_status_t;

// Configures relay channel `relay_index` as the one this module drives
// (via relay_controller_set() -- the caller must have already called
// relay_controller_init() for that channel). Reads its threshold/pulse/
// soak/cap constants from Kconfig (pot/main/Kconfig.projbuild's
// "Watering Control" menu). Call once at boot.
esp_err_t water_control_init(uint8_t relay_index);

// Feeds one new moisture reading into the controller and lets it decide
// whether to start/stop the pump, applying that decision itself via
// relay_controller_set() (same "the component that decides is the
// component that writes the relay" pattern heat_control uses).
//
// `moisture_raw` is the raw ADC count from moisture_sensor_read() (used
// for the plausibility check -- NOT the already-clamped percent, since
// clamping hides a pinned-at-rail reading). `moisture_percent` is that
// same read's calibrated 0-100 value. `sensor_ok` should be false on a
// failed moisture_sensor_read() call (e.g. ESP_ERR_INVALID_STATE before
// init) -- both are ignored when sensor_ok is false.
//
// Uses actual elapsed wall-clock time (esp_timer_get_time()) throughout,
// same as heat_control_update(), so calling this once a second from the
// existing sensor-polling loop is both correct and cheap.
void water_control_update(int moisture_raw, int moisture_percent, bool sensor_ok);

// Thread-safe snapshot for /status.
water_control_status_t water_control_get_status(void);

// Manual override (POST /pump): forces the pump relay ON or OFF right
// away and suspends automatic watering until it expires or
// water_control_clear_override() is called. Not persisted across reboots.
//
// `duration_s` == 0 means the default: WC_POT_WATER_OVERRIDE_DEFAULT_S
// for ON, and no expiry for OFF. ON is always time-limited -- a duration
// above WC_POT_WATER_OVERRIDE_MAX_S returns ESP_ERR_INVALID_ARG, as does
// an OFF duration above WC_POT_OVERRIDE_OFF_MAX_S.
//
// A manual ON is deliberately allowed even at the rolling-window cap or
// while a fault is latched (someone checking whether the pump runs is
// how PUMP_NOT_RESPONDING gets diagnosed); the fault stays latched
// underneath. Its actual on-time is still recorded in the rolling window,
// so automatic watering accounts for water that was added by hand. When a
// manual ON ends, the normal soak lockout starts (so the automatic logic
// doesn't act on a sensor reading taken before the water has soaked in),
// but that soak doesn't count toward the stuck-pump response check.
//
// Engaging an override cancels any automatic pulse or soak in progress.
// Expiry runs off its own esp_timer, not water_control_update(), so it
// still fires if the moisture sensor stops reporting.
esp_err_t water_control_set_override(bool on, uint32_t duration_s);

// Ends any active override (POST /pump/resume): the pump goes off and
// automatic control resumes. No-op if no override is active.
void water_control_clear_override(void);
