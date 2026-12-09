#include "pot_api.h"

#include "cJSON.h"
#include "ds18b20.h"
#include "esp_app_desc.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "heat_control.h"
#include "http_json.h"
#include "moisture_sensor.h"
#include "ota_http.h"
#include "sdkconfig.h"
#include "water_control.h"

static const char *TAG = "pot_api";

#define JSON_BODY_MAX_LEN 256

// Shared by heat_to_json() and water_to_json(): {"active":false}, or
// {"active":true,"on":,"remaining_s": n | null} (null = OFF with no
// expiry, held until /resume).
static cJSON *override_to_json(bool active, bool on, int64_t remaining_s)
{
    cJSON *obj = cJSON_CreateObject();
    cJSON_AddBoolToObject(obj, "active", active);
    if (active) {
        cJSON_AddBoolToObject(obj, "on", on);
        if (remaining_s < 0) {
            cJSON_AddNullToObject(obj, "remaining_s");
        } else {
            cJSON_AddNumberToObject(obj, "remaining_s", (double)remaining_s);
        }
    }
    return obj;
}

static cJSON *moisture_to_json(void)
{
    cJSON *obj = cJSON_CreateObject();
    int raw = 0, mv = 0, percent = 0;
    esp_err_t err = moisture_sensor_read(&raw, &mv, &percent);
    if (err == ESP_OK) {
        cJSON_AddBoolToObject(obj, "available", true);
        cJSON_AddNumberToObject(obj, "percent", percent);
        cJSON_AddNumberToObject(obj, "raw", raw);
        if (mv >= 0) {
            cJSON_AddNumberToObject(obj, "millivolts", mv);
        }
    } else {
        cJSON_AddBoolToObject(obj, "available", false);
        cJSON_AddStringToObject(obj, "reason", esp_err_to_name(err));
    }
    return obj;
}

// DS18B20 root-zone temperature probe (components/ds18b20). Same
// {available, value(s)} shape as the light controller's DHT11 handler.
static cJSON *soil_temperature_to_json(void)
{
    ds18b20_reading_t reading;
    esp_err_t err = ds18b20_read(&reading);

    cJSON *obj = cJSON_CreateObject();
    if (err == ESP_OK) {
        cJSON_AddBoolToObject(obj, "available", true);
        cJSON_AddNumberToObject(obj, "temperature_c", reading.temperature_c);
        cJSON_AddNumberToObject(obj, "temperature_f", reading.temperature_c * 9.0 / 5.0 + 32.0);
    } else {
        // Still a 200 -- a sensor that didn't answer this time isn't a
        // client error, and the caller can just try again.
        cJSON_AddBoolToObject(obj, "available", false);
        cJSON_AddStringToObject(obj, "reason", esp_err_to_name(err));
    }
    return obj;
}

// Warming-pad relay controller (components/heat_control) -- not yet
// wired/hardware-confirmed, see pot/main/Kconfig.projbuild's "Heat Mat
// Control" menu and the main README Learnings this was designed
// against.
static const char *heat_mode_to_string(heat_control_mode_t mode)
{
    switch (mode) {
        case HEAT_CONTROL_MODE_HEATING:
            return "heating";
        case HEAT_CONTROL_MODE_SAFETY_FAULT:
            return "safety_fault";
        case HEAT_CONTROL_MODE_IDLE:
        default:
            return "idle";
    }
}

static const char *heat_fault_to_string(heat_control_fault_t fault)
{
    switch (fault) {
        case HEAT_CONTROL_FAULT_OVERTEMP:
            return "overtemp";
        case HEAT_CONTROL_FAULT_STUCK_HEATER:
            return "stuck_heater";
        case HEAT_CONTROL_FAULT_NONE:
        default:
            return NULL;
    }
}

static cJSON *heat_to_json(void)
{
    heat_control_status_t status = heat_control_get_status();
    cJSON *obj = cJSON_CreateObject();
    cJSON_AddBoolToObject(obj, "available", status.available);
    // Before the availability check: an OFF override can be set before
    // the first reading, and it should still show up.
    cJSON_AddItemToObject(obj, "override",
                          override_to_json(status.override_active, status.override_on,
                                           status.override_remaining_s));
    if (!status.available) {
        cJSON_AddStringToObject(obj, "reason", "no soil temperature reading yet");
        return obj;
    }
    cJSON_AddBoolToObject(obj, "heater_on", status.heater_on);
    cJSON_AddStringToObject(obj, "mode",
                            status.override_active ? "override" : heat_mode_to_string(status.mode));
    const char *fault = heat_fault_to_string(status.fault_reason);
    if (fault != NULL) {
        cJSON_AddStringToObject(obj, "fault_reason", fault);
    }
    cJSON_AddNumberToObject(obj, "soil_temp_filtered_c", status.filtered_temp_c);
    cJSON_AddNumberToObject(obj, "soil_temp_filtered_f", status.filtered_temp_c * 9.0 / 5.0 + 32.0);
    cJSON_AddNumberToObject(obj, "setpoint_c", status.setpoint_c);
    cJSON_AddNumberToObject(obj, "setpoint_f", status.setpoint_c * 9.0 / 5.0 + 32.0);
    cJSON_AddNumberToObject(obj, "trend_c_per_min", status.trend_c_per_min);
    return obj;
}

// Water pump relay + pulse/soak controller (components/water_control) --
// see pot/main/Kconfig.projbuild's "Watering Control" menu and the main
// README Learnings for the design. Pulse duration and window on-time cap
// are currently conservative placeholders pending a real measured pump
// flow rate -- see README TODOs.
static const char *water_mode_to_string(water_control_mode_t mode)
{
    switch (mode) {
        case WATER_CONTROL_MODE_WATERING:
            return "watering";
        case WATER_CONTROL_MODE_SOAKING:
            return "soaking";
        case WATER_CONTROL_MODE_SAFETY_FAULT:
            return "safety_fault";
        case WATER_CONTROL_MODE_IDLE:
        default:
            return "idle";
    }
}

static const char *water_fault_to_string(water_control_fault_t fault)
{
    switch (fault) {
        case WATER_CONTROL_FAULT_SENSOR_IMPLAUSIBLE:
            return "sensor_implausible";
        case WATER_CONTROL_FAULT_PUMP_NOT_RESPONDING:
            return "pump_not_responding";
        case WATER_CONTROL_FAULT_NONE:
        default:
            return NULL;
    }
}

static cJSON *water_to_json(void)
{
    water_control_status_t status = water_control_get_status();
    cJSON *obj = cJSON_CreateObject();
    cJSON_AddBoolToObject(obj, "available", status.available);
    // Before the availability check, unlike the rest: a manual pump
    // override works without a moisture reading, and it should show up.
    cJSON_AddItemToObject(obj, "override",
                          override_to_json(status.override_active, status.override_on,
                                           status.override_remaining_s));
    if (!status.available) {
        cJSON_AddStringToObject(obj, "reason", "no moisture reading yet");
        cJSON_AddBoolToObject(obj, "pump_on", status.pump_on);
        return obj;
    }
    cJSON_AddBoolToObject(obj, "pump_on", status.pump_on);
    cJSON_AddStringToObject(obj, "mode",
                            status.override_active ? "override" : water_mode_to_string(status.mode));
    const char *fault = water_fault_to_string(status.fault_reason);
    if (fault != NULL) {
        cJSON_AddStringToObject(obj, "fault_reason", fault);
    }
    cJSON_AddNumberToObject(obj, "moisture_filtered_percent", status.filtered_moisture_percent);
    if (status.last_watered_s_ago < 0) {
        cJSON_AddNullToObject(obj, "last_watered_s_ago");
    } else {
        cJSON_AddNumberToObject(obj, "last_watered_s_ago", (double)status.last_watered_s_ago);
    }

    // Each safeguard's own state, independent of mode/fault_reason --
    // see pot_api.h's /status doc comment for why this isn't folded into
    // a single enum the way heat's fault_reason is.
    cJSON *safeguards = cJSON_CreateObject();
    cJSON_AddBoolToObject(safeguards, "window_cap_reached", status.window_cap_reached);
    cJSON_AddNumberToObject(safeguards, "window_on_time_used_s", status.window_on_time_used_s);
    cJSON_AddNumberToObject(safeguards, "window_on_time_cap_s", status.window_on_time_cap_s);
    cJSON_AddNumberToObject(safeguards, "window_hours", status.window_hours);
    cJSON_AddBoolToObject(safeguards, "soak_lockout_active", status.soak_lockout_active);
    cJSON_AddNumberToObject(safeguards, "soak_remaining_s", status.soak_remaining_s);
    cJSON_AddBoolToObject(safeguards, "sensor_plausible", status.sensor_plausible);
    cJSON_AddItemToObject(obj, "safeguards", safeguards);

    return obj;
}

// DFRobot SEN0249 pH probe -- still pilot/not purchased (see
// hardware_bom.md). Same swap-in shape as soil_temperature_to_json()
// above once it exists -- remember the voltage divider (sensor outputs
// 0-4V, ADC max is 3.3V) called out as a TODO in the README.
static cJSON *ph_to_json(void)
{
    cJSON *obj = cJSON_CreateObject();
    cJSON_AddBoolToObject(obj, "available", false);
    cJSON_AddStringToObject(obj, "reason", "pH sensor not installed yet");
    return obj;
}

static esp_err_t status_get_handler(httpd_req_t *req)
{
    const esp_app_desc_t *app_desc = esp_app_get_description();

    cJSON *root = cJSON_CreateObject();
    cJSON_AddItemToObject(root, "moisture", moisture_to_json());
    cJSON_AddItemToObject(root, "soil_temperature", soil_temperature_to_json());
    cJSON_AddItemToObject(root, "heat", heat_to_json());
    cJSON_AddItemToObject(root, "water", water_to_json());
    cJSON_AddItemToObject(root, "ph", ph_to_json());
    cJSON_AddStringToObject(root, "firmware_version", app_desc->version);
    cJSON_AddStringToObject(root, "running_partition", ota_http_running_partition_label());
    cJSON_AddNumberToObject(root, "uptime_s", (double)(esp_timer_get_time() / 1000000));

    return http_json_send(req, root);
}

// --- Manual overrides: POST /heat, /heat/resume, /pump, /pump/resume ---

static esp_err_t send_error(httpd_req_t *req, const char *status, const char *message)
{
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "error", message);
    httpd_resp_set_status(req, status);
    http_json_send(req, root);
    return ESP_FAIL;
}

// Parses {"on": true|false, "duration_s": <optional positive integer>}.
// Returns false (after sending a 400) on anything else.
static bool parse_override_body(httpd_req_t *req, bool *on, uint32_t *duration_s)
{
    char buf[JSON_BODY_MAX_LEN];
    if (http_json_read_body(req, buf, sizeof(buf)) != ESP_OK) {
        send_error(req, "400 Bad Request", "Body missing or too large");
        return false;
    }

    cJSON *root = cJSON_Parse(buf);
    cJSON *on_item = root ? cJSON_GetObjectItem(root, "on") : NULL;
    cJSON *dur_item = root ? cJSON_GetObjectItem(root, "duration_s") : NULL;
    bool ok = on_item && cJSON_IsBool(on_item);
    double dur = 0;
    if (ok && dur_item) {
        dur = cJSON_GetNumberValue(dur_item);
        ok = cJSON_IsNumber(dur_item) && dur >= 1 && dur <= 4294967295.0 && dur == (double)(uint32_t)dur;
    }
    if (ok) {
        *on = cJSON_IsTrue(on_item);
        *duration_s = (uint32_t)dur;
    }
    cJSON_Delete(root);
    if (!ok) {
        send_error(req, "400 Bad Request",
                   "Expected JSON body: {\"on\": true|false, \"duration_s\": <optional positive integer>}");
    }
    return ok;
}

static esp_err_t send_override_result(httpd_req_t *req, esp_err_t err, const char *invalid_arg_msg,
                                      const char *invalid_state_msg, const char *key, cJSON *(*to_json)(void))
{
    if (err == ESP_ERR_INVALID_ARG) {
        return send_error(req, "400 Bad Request", invalid_arg_msg);
    }
    if (err == ESP_ERR_INVALID_STATE) {
        return send_error(req, "409 Conflict", invalid_state_msg);
    }
    if (err != ESP_OK) {
        return send_error(req, "500 Internal Server Error", esp_err_to_name(err));
    }
    cJSON *root = cJSON_CreateObject();
    cJSON_AddItemToObject(root, key, to_json());
    return http_json_send(req, root);
}

#define STR_(x) #x
#define STR(x) STR_(x)

static esp_err_t heat_post_handler(httpd_req_t *req)
{
    bool on;
    uint32_t duration_s;
    if (!parse_override_body(req, &on, &duration_s)) {
        return ESP_FAIL;
    }
    return send_override_result(
        req, heat_control_set_override(on, duration_s),
        on ? "duration_s exceeds WC_POT_HEAT_OVERRIDE_MAX_S (" STR(CONFIG_WC_POT_HEAT_OVERRIDE_MAX_S) "s)"
           : "duration_s exceeds WC_POT_OVERRIDE_OFF_MAX_S (" STR(CONFIG_WC_POT_OVERRIDE_OFF_MAX_S) "s)",
        "Refusing to turn the heater on: no soil temperature reading yet, or an overtemp fault is active",
        "heat", heat_to_json);
}

static esp_err_t heat_resume_post_handler(httpd_req_t *req)
{
    heat_control_clear_override();
    cJSON *root = cJSON_CreateObject();
    cJSON_AddItemToObject(root, "heat", heat_to_json());
    return http_json_send(req, root);
}

static esp_err_t pump_post_handler(httpd_req_t *req)
{
    bool on;
    uint32_t duration_s;
    if (!parse_override_body(req, &on, &duration_s)) {
        return ESP_FAIL;
    }
    return send_override_result(
        req, water_control_set_override(on, duration_s),
        on ? "duration_s exceeds WC_POT_WATER_OVERRIDE_MAX_S (" STR(CONFIG_WC_POT_WATER_OVERRIDE_MAX_S) "s)"
           : "duration_s exceeds WC_POT_OVERRIDE_OFF_MAX_S (" STR(CONFIG_WC_POT_OVERRIDE_OFF_MAX_S) "s)",
        "Pump override refused", "water", water_to_json);
}

static esp_err_t pump_resume_post_handler(httpd_req_t *req)
{
    water_control_clear_override();
    cJSON *root = cJSON_CreateObject();
    cJSON_AddItemToObject(root, "water", water_to_json());
    return http_json_send(req, root);
}

esp_err_t pot_api_start(void)
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = CONFIG_WC_POT_HTTP_PORT;
    config.max_uri_handlers = 8;

    httpd_handle_t server = NULL;
    esp_err_t err = httpd_start(&server, &config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "httpd_start failed: %s", esp_err_to_name(err));
        return err;
    }

    static const httpd_uri_t routes[] = {
        { .uri = "/status", .method = HTTP_GET, .handler = status_get_handler },
        { .uri = "/heat", .method = HTTP_POST, .handler = heat_post_handler },
        { .uri = "/heat/resume", .method = HTTP_POST, .handler = heat_resume_post_handler },
        { .uri = "/pump", .method = HTTP_POST, .handler = pump_post_handler },
        { .uri = "/pump/resume", .method = HTTP_POST, .handler = pump_resume_post_handler },
        { .uri = "/ota", .method = HTTP_POST, .handler = ota_http_post_handler },
    };
    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); i++) {
        ESP_ERROR_CHECK(httpd_register_uri_handler(server, &routes[i]));
    }

    ESP_LOGI(TAG, "Pot API listening on port %d", config.server_port);
    return ESP_OK;
}
