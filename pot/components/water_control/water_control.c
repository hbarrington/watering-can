#include "water_control.h"

#include <inttypes.h>
#include <math.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "relay_controller.h"
#include "sdkconfig.h"

static const char *TAG = "water_control";

_Static_assert(CONFIG_WC_POT_WATER_OVERRIDE_DEFAULT_S <= CONFIG_WC_POT_WATER_OVERRIDE_MAX_S,
               "WC_POT_WATER_OVERRIDE_DEFAULT_S must not exceed WC_POT_WATER_OVERRIDE_MAX_S");

// Raw ADC is 12-bit (0-4095, see moisture_sensor.c's ADC_BITWIDTH_DEFAULT).
// A reading pinned at or within this margin of either rail suggests a
// disconnected or shorted input, not a real soil reading -- a hardware
// sanity bound, not something that needs to be a tuning knob.
#define MOISTURE_RAW_PLAUSIBLE_MARGIN 20
#define MOISTURE_RAW_MIN_PLAUSIBLE MOISTURE_RAW_PLAUSIBLE_MARGIN
#define MOISTURE_RAW_MAX_PLAUSIBLE (4095 - MOISTURE_RAW_PLAUSIBLE_MARGIN)

// Ring buffer of recent watering pulses, for the rolling on-time cap.
// Generously oversized for how infrequently this fires in practice (the
// default cap only allows a handful of pulses per window at all) -- see
// window_on_time_used_s() below for why old entries don't need to be
// actively evicted.
#define WATER_CONTROL_MAX_EVENTS 32

typedef struct {
    int64_t start_us;
    uint32_t duration_s;
} watering_event_t;

static SemaphoreHandle_t s_mutex;
static uint8_t s_relay_index;

static float s_low_threshold_percent;
static float s_filter_tau_s;
static uint32_t s_pulse_duration_s;
static uint32_t s_soak_time_s;
static float s_min_response_percent;
static uint32_t s_max_consecutive_nonresponse;
static uint32_t s_window_hours;
static uint32_t s_window_cap_s;
static uint32_t s_max_implausible_readings;

static bool s_have_reading = false;
static float s_filtered_percent;
static int64_t s_prev_t_us;
static int s_last_raw_percent;

static bool s_pump_on = false;
static water_control_mode_t s_mode = WATER_CONTROL_MODE_IDLE;
static water_control_fault_t s_fault_reason = WATER_CONTROL_FAULT_NONE;
static int64_t s_pulse_start_us = -1;
static int64_t s_soak_start_us = -1;
static int64_t s_last_pulse_start_us = -1;
static float s_moisture_at_pulse_start;
static uint32_t s_consecutive_nonresponse = 0;
static uint32_t s_consecutive_bad_reads = 0;
static bool s_sensor_plausible = true;

static watering_event_t s_events[WATER_CONTROL_MAX_EVENTS];
static uint8_t s_event_write_idx = 0;
static uint8_t s_event_count = 0;

static bool s_override_active = false;
static bool s_override_on = false;
static int64_t s_override_start_us = -1;
static int64_t s_override_end_us = -1;  // -1 = no expiry
static bool s_soak_is_manual = false;   // current soak followed a manual ON -- skip the response check
static esp_timer_handle_t s_override_timer;

static void record_event(int64_t start_us, uint32_t duration_s)
{
    s_events[s_event_write_idx] = (watering_event_t){ .start_us = start_us, .duration_s = duration_s };
    s_event_write_idx = (s_event_write_idx + 1) % WATER_CONTROL_MAX_EVENTS;
    if (s_event_count < WATER_CONTROL_MAX_EVENTS) {
        s_event_count++;
    }
}

// Sums on-time from events that started within the trailing window.
// Entries older than the window are simply skipped rather than evicted --
// with a ring buffer this generously oversized relative to how rarely it
// fills (the cap itself only allows a handful of pulses per window), the
// buffer never wraps fast enough for a stale entry to matter.
static uint32_t window_on_time_used_s(int64_t now_us)
{
    int64_t window_start_us = now_us - (int64_t)s_window_hours * 3600LL * 1000000LL;
    uint32_t total_s = 0;
    for (uint8_t i = 0; i < s_event_count; i++) {
        if (s_events[i].start_us >= window_start_us) {
            total_s += s_events[i].duration_s;
        }
    }
    return total_s;
}

// Caller holds s_mutex. Hands the pump back to automatic control, off. A
// manual ON's actual run time goes into the rolling window and starts a
// soak lockout (see water_control_set_override()).
static void end_override_locked(int64_t now_us, const char *why)
{
    if (!s_override_active) {
        return;
    }
    esp_timer_stop(s_override_timer);  // ESP_ERR_INVALID_STATE if not running -- fine
    relay_controller_set(s_relay_index, false);
    s_pump_on = false;
    s_override_active = false;
    s_override_end_us = -1;

    if (s_override_on) {
        uint32_t ran_s = (uint32_t)((now_us - s_override_start_us + 999999) / 1000000);
        record_event(s_override_start_us, ran_s);
        s_last_pulse_start_us = s_override_start_us;
        if (s_mode != WATER_CONTROL_MODE_SAFETY_FAULT) {
            s_mode = WATER_CONTROL_MODE_SOAKING;
            s_soak_start_us = now_us;
            s_soak_is_manual = true;
        }
        ESP_LOGI(TAG, "manual override ended (%s) -- pump OFF after %" PRIu32 "s, soak lockout started",
                 why, ran_s);
    } else {
        ESP_LOGI(TAG, "manual override ended (%s) -- automatic control resumed", why);
    }
    s_override_start_us = -1;
}

static void override_timer_cb(void *arg)
{
    (void)arg;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    int64_t now_us = esp_timer_get_time();
    // Only end it if its own deadline has passed -- a newer override may
    // have replaced the one this timer was armed for.
    if (s_override_active && s_override_end_us >= 0 && now_us >= s_override_end_us) {
        end_override_locked(now_us, "expired");
    }
    xSemaphoreGive(s_mutex);
}

static bool raw_is_plausible(int raw)
{
    return raw > MOISTURE_RAW_MIN_PLAUSIBLE && raw < MOISTURE_RAW_MAX_PLAUSIBLE;
}

esp_err_t water_control_init(uint8_t relay_index)
{
    s_mutex = xSemaphoreCreateMutex();
    if (!s_mutex) {
        return ESP_ERR_NO_MEM;
    }

    const esp_timer_create_args_t timer_args = {
        .callback = override_timer_cb,
        .name = "pump_override",
    };
    esp_err_t err = esp_timer_create(&timer_args, &s_override_timer);
    if (err != ESP_OK) {
        return err;
    }

    s_relay_index = relay_index;
    s_low_threshold_percent = CONFIG_WC_POT_WATER_LOW_MOISTURE_PERCENT;
    s_filter_tau_s = CONFIG_WC_POT_WATER_FILTER_TIME_CONSTANT_S;
    s_pulse_duration_s = CONFIG_WC_POT_WATER_PULSE_DURATION_S;
    s_soak_time_s = CONFIG_WC_POT_WATER_SOAK_TIME_S;
    s_min_response_percent = CONFIG_WC_POT_WATER_MIN_RESPONSE_PERCENT;
    s_max_consecutive_nonresponse = CONFIG_WC_POT_WATER_MAX_CONSECUTIVE_NONRESPONSE;
    s_window_hours = CONFIG_WC_POT_WATER_WINDOW_HOURS;
    s_window_cap_s = CONFIG_WC_POT_WATER_MAX_ON_TIME_S_PER_WINDOW;
    s_max_implausible_readings = CONFIG_WC_POT_WATER_MAX_IMPLAUSIBLE_READINGS;

    s_have_reading = false;
    s_pump_on = false;
    s_mode = WATER_CONTROL_MODE_IDLE;
    s_fault_reason = WATER_CONTROL_FAULT_NONE;
    s_pulse_start_us = -1;
    s_soak_start_us = -1;
    s_last_pulse_start_us = -1;
    s_consecutive_nonresponse = 0;
    s_consecutive_bad_reads = 0;
    s_sensor_plausible = true;
    s_event_write_idx = 0;
    s_event_count = 0;
    s_override_active = false;
    s_override_on = false;
    s_override_start_us = -1;
    s_override_end_us = -1;
    s_soak_is_manual = false;

    relay_controller_set(s_relay_index, false);

    ESP_LOGI(TAG, "water_control initialized: low_threshold=%.0f%% pulse=%" PRIu32 "s soak=%" PRIu32 "s "
             "window_cap=%" PRIu32 "s/%" PRIu32 "h relay_index=%d",
             s_low_threshold_percent, s_pulse_duration_s, s_soak_time_s,
             s_window_cap_s, s_window_hours, s_relay_index);
    return ESP_OK;
}

void water_control_update(int moisture_raw, int moisture_percent, bool sensor_ok)
{
    xSemaphoreTake(s_mutex, portMAX_DELAY);

    int64_t now_us = esp_timer_get_time();

    // --- 0. Unconditional pulse/soak timers. Checked first, every tick,
    // regardless of sensor validity -- a pump that's been commanded on
    // must never stay on past its intended pulse duration just because
    // the sensor happened to glitch mid-pulse. This is a pure elapsed-
    // time safety timeout, independent of anything below it. ---
    if (s_mode == WATER_CONTROL_MODE_WATERING && s_pulse_start_us >= 0 &&
        (now_us - s_pulse_start_us) >= (int64_t)s_pulse_duration_s * 1000000LL) {
        relay_controller_set(s_relay_index, false);
        s_pump_on = false;
        s_mode = WATER_CONTROL_MODE_SOAKING;
        s_soak_start_us = now_us;
        ESP_LOGI(TAG, "pulse complete (%" PRIu32 "s) -- entering soak lockout (%" PRIu32 "s)",
                 s_pulse_duration_s, s_soak_time_s);
    }

    if (s_mode == WATER_CONTROL_MODE_SOAKING && s_soak_start_us >= 0 &&
        (now_us - s_soak_start_us) >= (int64_t)s_soak_time_s * 1000000LL) {
        // Response is judged against whatever the filtered value is right
        // now -- if the sensor's been implausible/not-reporting through
        // the whole soak, that's reflected separately via
        // s_consecutive_bad_reads latching its own SENSOR_IMPLAUSIBLE
        // fault around the same time, rather than this check needing to
        // also account for staleness.
        float response = s_have_reading ? (s_filtered_percent - s_moisture_at_pulse_start) : 0.0f;
        if (s_soak_is_manual) {
            // Soak after a manual ON -- there's no automatic pulse to
            // judge, so it neither counts as a non-response nor resets
            // the streak.
            s_mode = WATER_CONTROL_MODE_IDLE;
        } else if (response < s_min_response_percent) {
            s_consecutive_nonresponse++;
            ESP_LOGW(TAG, "watering pulse produced only %.1f%% moisture rise (need >=%.1f%%) -- "
                     "non-response %" PRIu32 "/%" PRIu32,
                     response, s_min_response_percent, s_consecutive_nonresponse,
                     s_max_consecutive_nonresponse);
            if (s_consecutive_nonresponse >= s_max_consecutive_nonresponse) {
                ESP_LOGE(TAG, "SAFETY: %" PRIu32 " consecutive non-responsive watering pulses -- "
                         "pump may not be delivering water; latching fault",
                         s_consecutive_nonresponse);
                s_mode = WATER_CONTROL_MODE_SAFETY_FAULT;
                s_fault_reason = WATER_CONTROL_FAULT_PUMP_NOT_RESPONDING;
            } else {
                s_mode = WATER_CONTROL_MODE_IDLE;
            }
        } else {
            s_consecutive_nonresponse = 0;
            s_mode = WATER_CONTROL_MODE_IDLE;
        }
        s_soak_start_us = -1;
        s_soak_is_manual = false;
    }

    // --- 1. Sensor plausibility gate. Only affects whether this sample
    // is trusted enough to (a) update the filter and (b) allow starting
    // a NEW pulse -- does not touch the timers above, and is a separate
    // fault from PUMP_NOT_RESPONDING. ---
    bool plausible = sensor_ok && raw_is_plausible(moisture_raw);
    s_sensor_plausible = plausible;
    if (!plausible) {
        if (s_mode != WATER_CONTROL_MODE_SAFETY_FAULT) {
            s_consecutive_bad_reads++;
            if (s_consecutive_bad_reads >= s_max_implausible_readings) {
                ESP_LOGE(TAG, "SAFETY: %" PRIu32 " consecutive missing/implausible moisture readings "
                         "(raw=%d sensor_ok=%d) -- latching fault",
                         s_consecutive_bad_reads, moisture_raw, sensor_ok);
                // A manual override owns the relay -- it's time-limited
                // and someone deliberately started it, so a sensor fault
                // (which says nothing about the pump) doesn't cut it short.
                if (s_pump_on && !s_override_active) {
                    relay_controller_set(s_relay_index, false);
                    s_pump_on = false;
                }
                s_mode = WATER_CONTROL_MODE_SAFETY_FAULT;
                s_fault_reason = WATER_CONTROL_FAULT_SENSOR_IMPLAUSIBLE;
            }
        }
        xSemaphoreGive(s_mutex);
        return;
    }
    s_consecutive_bad_reads = 0;
    s_last_raw_percent = moisture_percent;

    // --- 2. EWMA filter (plausible reads only). Pure noise suppression,
    // not lag compensation -- the soak lockout above is what handles the
    // real permeation/humidity lag, same division of responsibility
    // heat_control's filter + predictive lead has, minus the prediction
    // (watering is a bounded pulse, not continuous control, so there's
    // nothing to extrapolate toward). ---
    if (!s_have_reading) {
        s_filtered_percent = moisture_percent;
        s_prev_t_us = now_us;
        s_have_reading = true;
    } else {
        float dt_s = (now_us - s_prev_t_us) / 1000000.0f;
        if (dt_s < 0.001f) {
            dt_s = 0.001f;
        }
        float alpha = 1.0f - expf(-dt_s / s_filter_tau_s);
        s_filtered_percent += alpha * (moisture_percent - s_filtered_percent);
        s_prev_t_us = now_us;
    }

    // --- 3. Latched faults never auto-recover (unlike heat_control's
    // OVERTEMP) -- both fault reasons here indicate a real hardware
    // problem (bad sensor wiring, or a pump that isn't moving water) that
    // needs a human to go look, not a condition that self-resolves. ---
    if (s_mode == WATER_CONTROL_MODE_SAFETY_FAULT) {
        xSemaphoreGive(s_mutex);
        return;
    }

    // --- Manual override: sensing and filtering above keep running, but
    // no automatic pulse starts until it ends. ---
    if (s_override_active) {
        xSemaphoreGive(s_mutex);
        return;
    }

    // --- 4. Decide whether to start a new pulse. Only from IDLE -- a
    // pulse already running or soaking is handled entirely by step 0. ---
    if (s_mode == WATER_CONTROL_MODE_IDLE && s_filtered_percent <= s_low_threshold_percent) {
        uint32_t used_s = window_on_time_used_s(now_us);
        if (used_s + s_pulse_duration_s <= s_window_cap_s) {
            relay_controller_set(s_relay_index, true);
            s_pump_on = true;
            s_mode = WATER_CONTROL_MODE_WATERING;
            s_pulse_start_us = now_us;
            s_last_pulse_start_us = now_us;
            s_moisture_at_pulse_start = s_filtered_percent;
            record_event(now_us, s_pulse_duration_s);
            ESP_LOGI(TAG, "moisture %.1f%% <= threshold %.1f%% -- starting %" PRIu32 "s watering pulse "
                     "(window on-time %" PRIu32 "/%" PRIu32 "s before this pulse)",
                     s_filtered_percent, s_low_threshold_percent, s_pulse_duration_s,
                     used_s, s_window_cap_s);
        } else {
            ESP_LOGW(TAG, "moisture %.1f%% <= threshold %.1f%% but window cap would be exceeded "
                     "(%" PRIu32 "s used + %" PRIu32 "s pulse > %" PRIu32 "s cap over %" PRIu32 "h) -- withholding",
                     s_filtered_percent, s_low_threshold_percent, used_s, s_pulse_duration_s,
                     s_window_cap_s, s_window_hours);
        }
    }

    xSemaphoreGive(s_mutex);
}

water_control_status_t water_control_get_status(void)
{
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    int64_t now_us = esp_timer_get_time();

    uint32_t used_s = window_on_time_used_s(now_us);
    bool cap_reached = (used_s + s_pulse_duration_s) > s_window_cap_s;

    bool soak_active = (s_mode == WATER_CONTROL_MODE_SOAKING) && s_soak_start_us >= 0;
    uint32_t soak_remaining_s = 0;
    if (soak_active) {
        int64_t elapsed_s = (now_us - s_soak_start_us) / 1000000;
        soak_remaining_s = (elapsed_s >= s_soak_time_s) ? 0 : (uint32_t)(s_soak_time_s - elapsed_s);
    }

    water_control_status_t status = {
        .available = s_have_reading,
        .pump_on = s_pump_on,
        .mode = s_mode,
        .fault_reason = s_fault_reason,
        .filtered_moisture_percent = s_filtered_percent,
        .raw_moisture_percent = s_last_raw_percent,
        .sensor_plausible = s_sensor_plausible,
        .last_watered_s_ago = (s_last_pulse_start_us < 0) ? -1 : (now_us - s_last_pulse_start_us) / 1000000,
        .window_cap_reached = cap_reached,
        .window_on_time_used_s = used_s,
        .window_on_time_cap_s = s_window_cap_s,
        .window_hours = s_window_hours,
        .soak_lockout_active = soak_active,
        .soak_remaining_s = soak_remaining_s,
        .override_active = s_override_active,
        .override_on = s_override_on,
        .override_remaining_s = -1,
    };
    if (s_override_active && s_override_end_us >= 0) {
        int64_t remaining_us = s_override_end_us - now_us;
        status.override_remaining_s = remaining_us > 0 ? (remaining_us + 999999) / 1000000 : 0;
    }
    xSemaphoreGive(s_mutex);
    return status;
}

esp_err_t water_control_set_override(bool on, uint32_t duration_s)
{
    if (on) {
        if (duration_s == 0) {
            duration_s = CONFIG_WC_POT_WATER_OVERRIDE_DEFAULT_S;
        }
        if (duration_s > CONFIG_WC_POT_WATER_OVERRIDE_MAX_S) {
            return ESP_ERR_INVALID_ARG;
        }
    } else if (duration_s > CONFIG_WC_POT_OVERRIDE_OFF_MAX_S) {
        return ESP_ERR_INVALID_ARG;
    }

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    int64_t now_us = esp_timer_get_time();

    // Replacing an override: close out the old one first so a manual ON's
    // run time so far is recorded in the rolling window.
    end_override_locked(now_us, "replaced");

    // Cancel any automatic pulse or soak in progress. An interrupted
    // automatic pulse keeps its full-duration entry in the rolling window
    // (over-counting is the safe direction for a flood cap).
    if (s_mode == WATER_CONTROL_MODE_WATERING || s_mode == WATER_CONTROL_MODE_SOAKING) {
        s_mode = WATER_CONTROL_MODE_IDLE;
    }
    s_pulse_start_us = -1;
    s_soak_start_us = -1;
    s_soak_is_manual = false;

    s_override_active = true;
    s_override_on = on;
    s_override_start_us = now_us;
    s_override_end_us = duration_s ? now_us + (int64_t)duration_s * 1000000LL : -1;
    if (duration_s) {
        esp_timer_start_once(s_override_timer, (uint64_t)duration_s * 1000000ULL);
    }

    s_pump_on = on;
    relay_controller_set(s_relay_index, on);
    xSemaphoreGive(s_mutex);

    if (duration_s) {
        ESP_LOGW(TAG, "manual override: pump %s for %" PRIu32 "s", on ? "ON" : "OFF", duration_s);
    } else {
        ESP_LOGW(TAG, "manual override: pump OFF until resumed");
    }
    return ESP_OK;
}

void water_control_clear_override(void)
{
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    end_override_locked(esp_timer_get_time(), "resumed via API");
    xSemaphoreGive(s_mutex);
}
