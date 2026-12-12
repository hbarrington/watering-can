#include "heat_control.h"

#include <inttypes.h>
#include <math.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "relay_controller.h"
#include "sdkconfig.h"

static const char *TAG = "heat_control";

_Static_assert(CONFIG_WC_POT_HEAT_OVERRIDE_DEFAULT_S <= CONFIG_WC_POT_HEAT_OVERRIDE_MAX_S,
               "WC_POT_HEAT_OVERRIDE_DEFAULT_S must not exceed WC_POT_HEAT_OVERRIDE_MAX_S");

// Kconfig stores temperatures in tenths of a degree F (no float support
// in Kconfig's int type) -- converted to Celsius once at init.
static float tenths_f_to_c(int tenths_f)
{
    float f = tenths_f / 10.0f;
    return (f - 32.0f) * 5.0f / 9.0f;
}

static SemaphoreHandle_t s_mutex;
static uint8_t s_relay_index;

static float s_setpoint_c;
static float s_hysteresis_c;
static float s_safety_max_c;
static float s_filter_tau_s;
static float s_min_on_s;
static float s_min_off_s;
static float s_predictive_lead_s;
static float s_stuck_timeout_s;
static float s_stuck_min_trend_c;

static bool s_have_reading = false;
static float s_filtered_c;
static float s_prev_filtered_c;
static int64_t s_prev_t_us;
static float s_trend_c_per_s;

static bool s_heater_on = false;
static heat_control_mode_t s_mode = HEAT_CONTROL_MODE_IDLE;
static heat_control_fault_t s_fault_reason = HEAT_CONTROL_FAULT_NONE;
static int64_t s_state_since_us;
static int64_t s_heating_started_us = -1;
// Lowest filtered reading since the heater was commanded ON. The stuck
// check measures warming from this low point, not from the reading at
// turn-on: in a cold garage the soil keeps cooling for 45+ minutes after
// the pad starts (pad-to-probe lag), and that lag shouldn't count against
// the pad. A relay that never switches never climbs off its low point.
static float s_heating_min_filtered_c;
static float s_last_raw_c;

static bool s_override_active = false;
static bool s_override_on = false;
static int64_t s_override_end_us = -1;  // -1 = no expiry
static esp_timer_handle_t s_override_timer;

// Caller holds s_mutex. Hands the relay back to automatic control, off --
// the min-off dwell (s_state_since_us = now) then keeps a just-ended ON
// override from being immediately followed by an automatic ON, which
// protects the relay from fast cycling.
static void end_override_locked(int64_t now_us, const char *why)
{
    if (!s_override_active) {
        return;
    }
    esp_timer_stop(s_override_timer);  // ESP_ERR_INVALID_STATE if not running -- fine
    s_override_active = false;
    s_override_end_us = -1;
    s_heater_on = false;
    relay_controller_set(s_relay_index, false);
    s_state_since_us = now_us;
    s_heating_started_us = -1;
    if (s_mode != HEAT_CONTROL_MODE_SAFETY_FAULT) {
        s_mode = HEAT_CONTROL_MODE_IDLE;
    }
    ESP_LOGI(TAG, "manual override ended (%s) -- heater OFF, automatic control resumed", why);
}

static void override_timer_cb(void *arg)
{
    (void)arg;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    int64_t now_us = esp_timer_get_time();
    // A newer override may have replaced the one this timer was armed for
    // between the timer firing and us getting the mutex -- only end it if
    // its own deadline has actually passed.
    if (s_override_active && s_override_end_us >= 0 && now_us >= s_override_end_us) {
        end_override_locked(now_us, "expired");
    }
    xSemaphoreGive(s_mutex);
}

esp_err_t heat_control_init(uint8_t relay_index)
{
    s_mutex = xSemaphoreCreateMutex();
    if (!s_mutex) {
        return ESP_ERR_NO_MEM;
    }

    const esp_timer_create_args_t timer_args = {
        .callback = override_timer_cb,
        .name = "heat_override",
    };
    esp_err_t err = esp_timer_create(&timer_args, &s_override_timer);
    if (err != ESP_OK) {
        return err;
    }

    s_relay_index = relay_index;
    s_setpoint_c = tenths_f_to_c(CONFIG_WC_POT_HEAT_SETPOINT_TENTHS_F);
    s_hysteresis_c = CONFIG_WC_POT_HEAT_HYSTERESIS_TENTHS_F / 10.0f * 5.0f / 9.0f;
    s_safety_max_c = tenths_f_to_c(CONFIG_WC_POT_HEAT_SAFETY_MAX_TENTHS_F);
    s_filter_tau_s = CONFIG_WC_POT_HEAT_FILTER_TIME_CONSTANT_S;
    s_min_on_s = CONFIG_WC_POT_HEAT_MIN_ON_TIME_S;
    s_min_off_s = CONFIG_WC_POT_HEAT_MIN_OFF_TIME_S;
    s_predictive_lead_s = CONFIG_WC_POT_HEAT_PREDICTIVE_LEAD_S;
    s_stuck_timeout_s = CONFIG_WC_POT_HEAT_STUCK_TIMEOUT_S;
    s_stuck_min_trend_c = CONFIG_WC_POT_HEAT_STUCK_MIN_TREND_TENTHS_F / 10.0f * 5.0f / 9.0f;

    s_have_reading = false;
    s_heater_on = false;
    s_mode = HEAT_CONTROL_MODE_IDLE;
    s_fault_reason = HEAT_CONTROL_FAULT_NONE;
    s_state_since_us = esp_timer_get_time();
    s_heating_started_us = -1;
    s_override_active = false;
    s_override_on = false;
    s_override_end_us = -1;

    relay_controller_set(s_relay_index, false);

    ESP_LOGI(TAG, "heat_control initialized: setpoint=%.1fC (%.1fF) hysteresis=+/-%.1fC "
             "safety_max=%.1fC relay_index=%d",
             s_setpoint_c, s_setpoint_c * 9.0f / 5.0f + 32.0f, s_hysteresis_c,
             s_safety_max_c, s_relay_index);
    return ESP_OK;
}

void heat_control_update(float soil_temp_c, bool sensor_ok)
{
    xSemaphoreTake(s_mutex, portMAX_DELAY);

    if (!sensor_ok) {
        // Debounced against a transient read failure (loose 1-Wire
        // contact, bad CRC) -- keep the last known state and filtered
        // value rather than reacting to a single missed sample. See
        // ds18b20.h and the README Learnings on why this is expected
        // occasionally on the current breadboard wiring.
        xSemaphoreGive(s_mutex);
        return;
    }

    int64_t now_us = esp_timer_get_time();
    s_last_raw_c = soil_temp_c;

    if (!s_have_reading) {
        s_filtered_c = soil_temp_c;
        s_prev_filtered_c = soil_temp_c;
        s_prev_t_us = now_us;
        s_trend_c_per_s = 0.0f;
        s_have_reading = true;
    } else {
        float dt_s = (now_us - s_prev_t_us) / 1000000.0f;
        if (dt_s < 0.001f) {
            dt_s = 0.001f;
        }
        float alpha = 1.0f - expf(-dt_s / s_filter_tau_s);
        s_filtered_c += alpha * (soil_temp_c - s_filtered_c);

        float raw_trend = (s_filtered_c - s_prev_filtered_c) / dt_s;
        s_trend_c_per_s += alpha * (raw_trend - s_trend_c_per_s);

        s_prev_filtered_c = s_filtered_c;
        s_prev_t_us = now_us;
    }

    // --- Absolute safety ceiling, checked against the RAW reading so a
    // genuine overtemp isn't delayed by the filter's own time constant. ---
    if (soil_temp_c >= s_safety_max_c) {
        if (s_mode != HEAT_CONTROL_MODE_SAFETY_FAULT) {
            ESP_LOGE(TAG, "SAFETY: soil temp %.1fC >= max %.1fC -- forcing heater off",
                     soil_temp_c, s_safety_max_c);
            s_mode = HEAT_CONTROL_MODE_SAFETY_FAULT;
            s_fault_reason = HEAT_CONTROL_FAULT_OVERTEMP;
            s_state_since_us = now_us;
        }
        if (s_override_active && s_override_on) {
            ESP_LOGE(TAG, "SAFETY: cancelling manual ON override");
            end_override_locked(now_us, "overtemp");
        }
        if (s_heater_on) {
            s_heater_on = false;
            relay_controller_set(s_relay_index, false);
        }
        xSemaphoreGive(s_mutex);
        return;
    }

    if (s_mode == HEAT_CONTROL_MODE_SAFETY_FAULT) {
        // OVERTEMP is a condition of the physical world: once temp drops
        // back under the ceiling (with margin), it's genuinely safe to
        // resume. STUCK_HEATER means the relay didn't respond to a
        // command at all (wiring, polarity -- see this project's own
        // WC_RELAY_ACTIVE_LOW saga -- or a failed relay); the soil
        // cooling down proves nothing about whether that got fixed, so
        // it latches until reboot instead of silently retrying forever
        // and masking a real fault.
        if (s_fault_reason == HEAT_CONTROL_FAULT_OVERTEMP &&
            soil_temp_c < s_safety_max_c - s_hysteresis_c) {
            ESP_LOGW(TAG, "SAFETY: soil temp %.1fC back under ceiling -- resuming normal control",
                     soil_temp_c);
            s_mode = HEAT_CONTROL_MODE_IDLE;
            s_fault_reason = HEAT_CONTROL_FAULT_NONE;
            s_state_since_us = now_us;
        } else {
            xSemaphoreGive(s_mutex);
            return;
        }
    }

    // --- Manual override: the filter and overtemp ceiling above keep
    // running, but nothing below gets to touch the relay until it ends. ---
    if (s_override_active) {
        xSemaphoreGive(s_mutex);
        return;
    }

    // --- Stuck-heater sanity check: did commanding the relay ON
    // actually do anything? Never trust that a command had its intended
    // physical effect -- see the README's entire WC_RELAY_ACTIVE_LOW
    // story for why that assumption bit this project once already. ---
    if (s_heater_on && s_heating_started_us >= 0) {
        if (s_filtered_c < s_heating_min_filtered_c) {
            s_heating_min_filtered_c = s_filtered_c;
        }
        float elapsed_s = (now_us - s_heating_started_us) / 1000000.0f;
        if (elapsed_s >= s_stuck_timeout_s) {
            float warmed_c = s_filtered_c - s_heating_min_filtered_c;
            if (warmed_c < s_stuck_min_trend_c) {
                ESP_LOGE(TAG, "SAFETY: heater has been ON for %.0fs but soil only warmed %.2fC "
                         "off its low point (need >=%.2fC) -- relay may not be responding; latching off",
                         elapsed_s, warmed_c, s_stuck_min_trend_c);
                s_mode = HEAT_CONTROL_MODE_SAFETY_FAULT;
                s_fault_reason = HEAT_CONTROL_FAULT_STUCK_HEATER;
                s_state_since_us = now_us;
                s_heater_on = false;
                relay_controller_set(s_relay_index, false);
                xSemaphoreGive(s_mutex);
                return;
            }
        }
    }

    // --- Predictive (trend-aware) threshold: extrapolate the filtered
    // reading forward by the configured lead time and react to where
    // it's heading, not just where it is -- this is what compensates
    // for the pad-to-probe conduction lag instead of just reacting after
    // the fact. A lead time of 0 degenerates to plain hysteresis. ---
    float projected_c = s_filtered_c + s_trend_c_per_s * s_predictive_lead_s;
    float on_threshold_c = s_setpoint_c - s_hysteresis_c;
    float off_threshold_c = s_setpoint_c + s_hysteresis_c;

    float dwell_s = (now_us - s_state_since_us) / 1000000.0f;
    bool want_on = s_heater_on;

    if (s_heater_on) {
        if (projected_c >= off_threshold_c && dwell_s >= s_min_on_s) {
            want_on = false;
        }
    } else {
        if (projected_c <= on_threshold_c && dwell_s >= s_min_off_s) {
            want_on = true;
        }
    }

    if (want_on != s_heater_on) {
        s_heater_on = want_on;
        s_state_since_us = now_us;
        s_mode = want_on ? HEAT_CONTROL_MODE_HEATING : HEAT_CONTROL_MODE_IDLE;
        if (want_on) {
            s_heating_started_us = now_us;
            s_heating_min_filtered_c = s_filtered_c;
        } else {
            s_heating_started_us = -1;
        }
        relay_controller_set(s_relay_index, want_on);
        ESP_LOGI(TAG, "heater -> %s (filtered=%.1fC projected=%.1fC setpoint=%.1fC+/-%.1fC)",
                 want_on ? "ON" : "OFF", s_filtered_c, projected_c, s_setpoint_c, s_hysteresis_c);
    }

    xSemaphoreGive(s_mutex);
}

heat_control_status_t heat_control_get_status(void)
{
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    heat_control_status_t status = {
        .available = s_have_reading,
        .heater_on = s_heater_on,
        .mode = s_mode,
        .fault_reason = s_fault_reason,
        .filtered_temp_c = s_filtered_c,
        .raw_temp_c = s_last_raw_c,
        .trend_c_per_min = s_trend_c_per_s * 60.0f,
        .setpoint_c = s_setpoint_c,
        .override_active = s_override_active,
        .override_on = s_override_on,
        .override_remaining_s = -1,
    };
    if (s_override_active && s_override_end_us >= 0) {
        int64_t remaining_us = s_override_end_us - esp_timer_get_time();
        status.override_remaining_s = remaining_us > 0 ? (remaining_us + 999999) / 1000000 : 0;
    }
    xSemaphoreGive(s_mutex);
    return status;
}

esp_err_t heat_control_set_override(bool on, uint32_t duration_s)
{
    if (on) {
        if (duration_s == 0) {
            duration_s = CONFIG_WC_POT_HEAT_OVERRIDE_DEFAULT_S;
        }
        if (duration_s > CONFIG_WC_POT_HEAT_OVERRIDE_MAX_S) {
            return ESP_ERR_INVALID_ARG;
        }
    } else if (duration_s > CONFIG_WC_POT_OVERRIDE_OFF_MAX_S) {
        return ESP_ERR_INVALID_ARG;
    }

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (on && (!s_have_reading ||
               (s_mode == HEAT_CONTROL_MODE_SAFETY_FAULT && s_fault_reason == HEAT_CONTROL_FAULT_OVERTEMP))) {
        xSemaphoreGive(s_mutex);
        return ESP_ERR_INVALID_STATE;
    }

    int64_t now_us = esp_timer_get_time();
    esp_timer_stop(s_override_timer);
    s_override_active = true;
    s_override_on = on;
    s_override_end_us = duration_s ? now_us + (int64_t)duration_s * 1000000LL : -1;
    if (duration_s) {
        esp_timer_start_once(s_override_timer, (uint64_t)duration_s * 1000000ULL);
    }

    s_heater_on = on;
    s_heating_started_us = -1;  // manual ON time doesn't feed the stuck-heater check
    s_state_since_us = now_us;
    if (s_mode != HEAT_CONTROL_MODE_SAFETY_FAULT) {
        s_mode = on ? HEAT_CONTROL_MODE_HEATING : HEAT_CONTROL_MODE_IDLE;
    }
    relay_controller_set(s_relay_index, on);
    xSemaphoreGive(s_mutex);

    if (duration_s) {
        ESP_LOGW(TAG, "manual override: heater %s for %" PRIu32 "s", on ? "ON" : "OFF", duration_s);
    } else {
        ESP_LOGW(TAG, "manual override: heater OFF until resumed");
    }
    return ESP_OK;
}

void heat_control_clear_override(void)
{
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    end_override_locked(esp_timer_get_time(), "resumed via API");
    xSemaphoreGive(s_mutex);
}
