#!/usr/bin/env python3
"""
Standalone validation harness for the pot heat-mat control algorithm,
before porting it to C (pot/components/heat_control).

Two things are being checked against a toy thermal model with the kind
of debounce/lag the user described:
  1. The controller doesn't chatter the relay (respects min on/off dwell).
  2. The predictive (trend-aware) early cutoff actually reduces overshoot
     vs. plain hysteresis, given a pad-to-sensor conduction lag.

Thermal model (deliberately simple, two first-order lags in series):
  - "pad" node: jumps toward a hot temperature when the relay is on,
    decays toward the bulk soil temp when off. Fast time constant.
  - "soil" node (what the DS18B20 actually reads): pulled toward the
    pad's temperature (when pad is hotter) and toward ambient through
    the insulated cover's loss path. Slow time constant -- this is the
    thermal mass/lag the real pot has.

This file intentionally keeps the control-decision function
(`HeatController.update`) written the same way it will be ported to C,
so the logic -- not just the final numbers -- gets exercised here
before being translated by hand into pot/components/heat_control.

Run: python3 scripts/heat_control_sim.py
"""
import math
import random


# ---------------------------------------------------------------------------
# Control algorithm under test (mirrors the C implementation 1:1)
# ---------------------------------------------------------------------------

class HeatController:
    def __init__(self,
                 setpoint_f=65.0,
                 hysteresis_f=5.0,
                 safety_max_f=90.0,
                 filter_tau_s=300,
                 min_on_s=300,
                 min_off_s=300,
                 predictive_lead_s=600,
                 stuck_timeout_s=7200,
                 stuck_min_trend_f=1.0):
        self.setpoint_c = (setpoint_f - 32) * 5 / 9
        self.hysteresis_c = hysteresis_f * 5 / 9
        self.safety_max_c = (safety_max_f - 32) * 5 / 9
        self.filter_tau_s = filter_tau_s
        self.min_on_s = min_on_s
        self.min_off_s = min_off_s
        self.predictive_lead_s = predictive_lead_s
        self.stuck_timeout_s = stuck_timeout_s
        self.stuck_min_trend_c = stuck_min_trend_f * 5 / 9

        self.filtered_c = None
        self.trend_c_per_s = 0.0
        self._prev_filtered_c = None
        self._prev_t = None

        self.heater_on = False
        self.mode = "IDLE"          # IDLE | HEATING | SAFETY_FAULT
        self.fault_reason = None    # "OVERTEMP" | "STUCK_HEATER" | None
        self.state_since_t = 0.0
        self.heating_started_t = None
        self.heating_started_filtered_c = None

        self.on_count = 0
        self.min_c = math.inf
        self.max_c = -math.inf

    def update(self, t_s, raw_c, sensor_ok=True):
        if not sensor_ok:
            # Debounced against transient read failures: keep the last
            # known state and filtered value rather than reacting to a
            # single missed sample (the real DS18B20 driver already
            # returns ESP_ERR_NOT_FOUND/ESP_ERR_INVALID_CRC on a flaky
            # connection -- see README Learnings).
            return self.heater_on

        # --- EWMA filter with an actual time-constant, not a fixed
        # per-call alpha, so the filter's behavior doesn't depend on how
        # often update() happens to get called. ---
        if self.filtered_c is None:
            self.filtered_c = raw_c
            self._prev_filtered_c = raw_c
            self._prev_t = t_s
        else:
            dt = max(t_s - self._prev_t, 0.001)
            alpha = 1 - math.exp(-dt / self.filter_tau_s)
            self.filtered_c += alpha * (raw_c - self.filtered_c)

            # Smoothed derivative (C/s), same filter time constant.
            raw_trend = (self.filtered_c - self._prev_filtered_c) / dt
            trend_alpha = 1 - math.exp(-dt / self.filter_tau_s)
            self.trend_c_per_s += trend_alpha * (raw_trend - self.trend_c_per_s)

            self._prev_filtered_c = self.filtered_c
            self._prev_t = t_s

        self.min_c = min(self.min_c, self.filtered_c)
        self.max_c = max(self.max_c, self.filtered_c)

        # --- Absolute safety ceiling. Checked against the RAW reading,
        # not the filtered one -- filtering adds lag, and a real safety
        # cutoff should not wait out the filter's time constant to react
        # to a genuine overtemp. ---
        if raw_c >= self.safety_max_c:
            if self.mode != "SAFETY_FAULT":
                self.mode = "SAFETY_FAULT"
                self.fault_reason = "OVERTEMP"
                self.state_since_t = t_s
            self.heater_on = False
            return self.heater_on

        if self.mode == "SAFETY_FAULT":
            # OVERTEMP is a condition of the physical world -- once temp
            # drops back under the ceiling, it's genuinely safe to
            # resume. STUCK_HEATER means the relay didn't respond to a
            # command at all (wiring, polarity, a welded/failed relay --
            # see this project's own active-low saga); the soil cooling
            # back down proves nothing about whether that's fixed, so
            # this fault latches until the device is rebooted rather
            # than silently retrying forever and masking a real fault.
            if self.fault_reason == "OVERTEMP" and raw_c < self.safety_max_c - self.hysteresis_c:
                self.mode = "IDLE"
                self.fault_reason = None
                self.state_since_t = t_s
            else:
                self.heater_on = False
                return self.heater_on

        # --- Stuck-heater sanity check: did commanding the relay ON
        # actually do anything? Directly motivated by this session's
        # relay debugging saga -- never trust that a command had its
        # intended physical effect. Latches (see above) rather than
        # auto-clearing. ---
        if self.heater_on and self.heating_started_t is not None:
            elapsed = t_s - self.heating_started_t
            if elapsed >= self.stuck_timeout_s:
                warmed = self.filtered_c - self.heating_started_filtered_c
                if warmed < self.stuck_min_trend_c:
                    self.mode = "SAFETY_FAULT"
                    self.fault_reason = "STUCK_HEATER"
                    self.state_since_t = t_s
                    self.heater_on = False
                    return self.heater_on

        # --- Predictive (trend-aware) threshold: extrapolate the
        # filtered reading forward by predictive_lead_s using the
        # current smoothed trend, and react to where it's *heading*,
        # not just where it is -- this is what actually compensates for
        # pad-to-sensor lag instead of just reacting after the fact. ---
        projected_c = self.filtered_c + self.trend_c_per_s * self.predictive_lead_s

        on_threshold_c = self.setpoint_c - self.hysteresis_c
        off_threshold_c = self.setpoint_c + self.hysteresis_c

        dwell = t_s - self.state_since_t
        want_on = self.heater_on

        if self.heater_on:
            if projected_c >= off_threshold_c and dwell >= self.min_on_s:
                want_on = False
        else:
            if projected_c <= on_threshold_c and dwell >= self.min_off_s:
                want_on = True

        if want_on != self.heater_on:
            self.heater_on = want_on
            self.state_since_t = t_s
            self.mode = "HEATING" if want_on else "IDLE"
            if want_on:
                self.on_count += 1
                self.heating_started_t = t_s
                self.heating_started_filtered_c = self.filtered_c
            else:
                self.heating_started_t = None

        return self.heater_on


# ---------------------------------------------------------------------------
# Toy two-pole thermal model
# ---------------------------------------------------------------------------

class PotThermalModel:
    """
    pad node: fast lag toward a hot plate temp when powered, else toward
              the soil node's own temperature.
    soil node (sensor reads this): slow lag toward a blend of the pad's
              temperature (conductive input) and ambient (loss through
              the insulated cover).
    """

    def __init__(self, ambient_fn, pad_hot_c=55.0,
                 tau_pad_s=120, tau_soil_s=2400,
                 pad_coupling=0.35, noise_c=0.05, seed=0):
        self.ambient_fn = ambient_fn
        self.pad_hot_c = pad_hot_c
        self.tau_pad_s = tau_pad_s
        self.tau_soil_s = tau_soil_s
        self.pad_coupling = pad_coupling  # how strongly the pad pulls the soil node
        self.noise_c = noise_c
        self.rng = random.Random(seed)

        self.pad_c = 18.0
        self.soil_c = 18.0

    def step(self, t_s, dt_s, heater_on):
        ambient_c = self.ambient_fn(t_s)

        pad_target = self.pad_hot_c if heater_on else self.soil_c
        alpha_pad = 1 - math.exp(-dt_s / self.tau_pad_s)
        self.pad_c += alpha_pad * (pad_target - self.pad_c)

        # Soil blends toward ambient (loss through the cover) and gets
        # pulled toward the pad proportional to pad_coupling.
        soil_target = ambient_c + self.pad_coupling * (self.pad_c - ambient_c)
        alpha_soil = 1 - math.exp(-dt_s / self.tau_soil_s)
        self.soil_c += alpha_soil * (soil_target - self.soil_c)

        reading_c = self.soil_c + self.rng.gauss(0, self.noise_c)
        return reading_c


def ambient_cold_snap_c(t_s):
    """48h profile: mild day/night swing around 50F, dipping into the
    high 30s F overnight on day 2 (a cold snap) -- the scenario the
    heat mat actually exists for."""
    hours = t_s / 3600.0
    day = hours % 24
    base_f = 50 - 10 * math.cos(2 * math.pi * (day - 15) / 24)  # low ~3am, high ~3pm
    if 24 <= hours < 36:
        base_f -= 10  # the cold snap
    return (base_f - 32) * 5 / 9


def run(predictive_lead_s, label):
    dt_s = 15
    duration_s = 48 * 3600
    model = PotThermalModel(ambient_cold_snap_c, seed=1)
    ctrl = HeatController(predictive_lead_s=predictive_lead_s)

    t = 0.0
    log = []
    while t < duration_s:
        reading_c = model.step(t, dt_s, ctrl.heater_on)
        ctrl.update(t, reading_c)
        log.append((t, reading_c, model.soil_c, ctrl.heater_on, ctrl.mode))
        t += dt_s

    min_f = ctrl.min_c * 9 / 5 + 32
    max_f = ctrl.max_c * 9 / 5 + 32
    print(f"--- {label} (predictive_lead_s={predictive_lead_s}) ---")
    print(f"relay transitions (on-count): {ctrl.on_count}")
    print(f"filtered soil temp range seen: {min_f:.1f}F - {max_f:.1f}F "
          f"(setpoint 65.0F +/- 5.0F -> band 60.0-70.0F)")
    print(f"final mode: {ctrl.mode}")
    on_durations = []
    cur_start = None
    for (ti, _, _, on, _) in log:
        if on and cur_start is None:
            cur_start = ti
        elif not on and cur_start is not None:
            on_durations.append(ti - cur_start)
            cur_start = None
    if on_durations:
        print(f"avg heating on-duration: {sum(on_durations)/len(on_durations)/60:.1f} min "
              f"over {len(on_durations)} cycles")
    print()
    return log


if __name__ == "__main__":
    run(predictive_lead_s=0, label="plain hysteresis (no prediction)")
    run(predictive_lead_s=600, label="with 10-min predictive lead")
