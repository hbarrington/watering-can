#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

// Closed-loop control for a pot's root-zone warming pad relay, driven off
// the DS18B20 soil-temperature probe (components/ds18b20). Not a simple
// thermostat: the pad heats one side of a large, insulated soil mass, so
// there's real lag between "relay turns on" and "the probe sees it" --
// see pot/main/Kconfig.projbuild's "Heat Mat Control" menu and the README
// Learnings entry this was designed against for the thermal-mass estimate
// and citrus root-zone research behind the defaults.
//
// Four things this module does that a plain on/off thermostat doesn't:
//   1. EWMA-filters the raw reading (time-constant based, not a fixed
//      per-call alpha) so sensor noise/CRC-fail retries don't cause
//      spurious relay flips.
//   2. Extrapolates the filtered reading's trend forward by a configured
//      lead time and reacts to where it's *heading*, not just where it
//      is right now -- this is what actually compensates for the pad-to-
//      probe conduction lag instead of just reacting after the fact.
//   3. Enforces minimum on/off dwell times, purely to protect the relay
//      from short-cycling (this project's own relay debugging history is
//      the reason this exists at all).
//   4. Checks that commanding the relay ON is actually doing something --
//      if soil temp hasn't risen at all after a long time with the
//      heater supposedly on, that's either a wiring/polarity problem (see
//      the main README's WC_RELAY_ACTIVE_LOW saga) or a failed relay, and
//      this module latches the output off and refuses to retry rather
//      than silently cycling forever. This is a software safety net, NOT
//      a substitute for a real hardware thermal cutoff/fuse in series
//      with the pad -- firmware logic alone should never be the only
//      thing standing between an unattended 120V heating element and wet
//      soil.
//
// Thread-safe: heat_control_update() is meant to be called once per
// sample interval from the main sensor-polling loop/task; heat_control_
// get_status() is meant to be called from the HTTP server's task (see
// pot_api's /status). Same mutex-guarded-snapshot pattern as light_state.

typedef enum {
    HEAT_CONTROL_MODE_IDLE = 0,
    HEAT_CONTROL_MODE_HEATING,
    HEAT_CONTROL_MODE_SAFETY_FAULT,
} heat_control_mode_t;

typedef enum {
    HEAT_CONTROL_FAULT_NONE = 0,
    HEAT_CONTROL_FAULT_OVERTEMP,
    HEAT_CONTROL_FAULT_STUCK_HEATER,
} heat_control_fault_t;

typedef struct {
    bool available;                 // false until the first valid reading has been processed
    bool heater_on;                 // relay's actual commanded state right now
    heat_control_mode_t mode;
    heat_control_fault_t fault_reason;  // meaningful only when mode == SAFETY_FAULT
    float filtered_temp_c;          // EWMA-smoothed soil temp last used for the decision
    float raw_temp_c;               // last raw DS18B20 reading passed in
    float trend_c_per_min;          // smoothed dT/dt, for diagnostics/tuning
    float setpoint_c;

    // Manual override (heat_control_set_override()) -- while active, the
    // automatic control above is suspended and the relay holds
    // override_on. A latched fault stays in mode/fault_reason underneath
    // the override and is still in effect when it ends.
    bool override_active;
    bool override_on;
    int64_t override_remaining_s;   // -1 = no expiry (OFF until resumed); meaningless if !override_active
} heat_control_status_t;

// Configures relay channel `relay_index` as the one this module drives
// (via relay_controller_set() -- the caller must have already called
// relay_controller_init() for that channel, same ownership split main.c
// uses between light_state/light_schedule and relay_controller on the
// grow-light side). Reads its setpoint/hysteresis/dwell-time/filter
// constants from Kconfig (pot/main/Kconfig.projbuild's "Heat Mat Control"
// menu). Call once at boot.
esp_err_t heat_control_init(uint8_t relay_index);

// Feeds one new soil-temperature reading into the controller and lets it
// decide whether to change the heater relay's state, then applies that
// decision via relay_controller_set() itself (same "the component that
// decides is the component that writes the relay" pattern as the grow
// light's apply_resolved_light_state(), after that fix -- see main
// README Learnings on why a decision that isn't immediately applied is
// its own kind of bug).
//
// `sensor_ok` should be false on a failed ds18b20_read() (ESP_ERR_NOT_
// FOUND / ESP_ERR_INVALID_CRC) -- a single missed sample is debounced
// away (the last known state and filtered value are kept) rather than
// reacting to it. The EWMA filter and trend estimate use actual elapsed
// wall-clock time (esp_timer_get_time()) rather than a fixed per-call
// step, so calling this once a second from the existing sensor-polling
// loop (same cadence as the moisture/DS18B20 log lines) is both correct
// and cheap -- there's no separate "control loop interval" to configure.
void heat_control_update(float soil_temp_c, bool sensor_ok);

// Thread-safe snapshot for /status.
heat_control_status_t heat_control_get_status(void);

// Manual override (POST /heat): forces the relay ON or OFF right away
// (same "takes effect immediately" rule as the grow light's POST /lights)
// and suspends the automatic controller until it expires or
// heat_control_clear_override() is called. Not persisted -- a reboot
// always comes back in automatic control with the relay off.
//
// `duration_s` == 0 means the default: WC_POT_HEAT_OVERRIDE_DEFAULT_S
// for ON, and no expiry for OFF. ON is always time-limited (an unattended
// 120V pad never gets an open-ended ON) -- a duration above
// WC_POT_HEAT_OVERRIDE_MAX_S returns ESP_ERR_INVALID_ARG, as does an OFF
// duration above WC_POT_OVERRIDE_OFF_MAX_S.
//
// Safety that still applies during an ON override: the overtemp ceiling
// (WC_POT_HEAT_SAFETY_MAX_TENTHS_F) is checked against every reading and
// ends the override, forcing the pad off. ON is refused with
// ESP_ERR_INVALID_STATE while an OVERTEMP fault is active, or before the
// first soil-temperature reading (the ceiling can't be enforced without
// one). It IS allowed during a latched STUCK_HEATER fault -- a person
// checking whether the relay clicks is exactly how that fault gets
// diagnosed. The fault stays latched underneath and is still in effect
// once the override ends. The stuck-heater check itself doesn't run on
// manual ON time.
//
// Expiry runs off its own esp_timer, not heat_control_update(), so it
// still fires if the DS18B20 stops answering mid-override.
esp_err_t heat_control_set_override(bool on, uint32_t duration_s);

// Ends any active override (POST /heat/resume): the relay goes off and
// automatic control resumes, subject to the normal min-off dwell time.
// No-op if no override is active.
void heat_control_clear_override(void);
