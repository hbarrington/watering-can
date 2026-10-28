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
#include "sdkconfig.h"

static const char *TAG = "pot_api";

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
    if (!status.available) {
        cJSON_AddStringToObject(obj, "reason", "no soil temperature reading yet");
        return obj;
    }
    cJSON_AddBoolToObject(obj, "heater_on", status.heater_on);
    cJSON_AddStringToObject(obj, "mode", heat_mode_to_string(status.mode));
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
    cJSON_AddItemToObject(root, "ph", ph_to_json());
    cJSON_AddStringToObject(root, "firmware_version", app_desc->version);
    cJSON_AddNumberToObject(root, "uptime_s", (double)(esp_timer_get_time() / 1000000));

    return http_json_send(req, root);
}

esp_err_t pot_api_start(void)
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = CONFIG_WC_POT_HTTP_PORT;
    config.max_uri_handlers = 4;

    httpd_handle_t server = NULL;
    esp_err_t err = httpd_start(&server, &config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "httpd_start failed: %s", esp_err_to_name(err));
        return err;
    }

    static const httpd_uri_t routes[] = {
        { .uri = "/status", .method = HTTP_GET, .handler = status_get_handler },
    };
    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); i++) {
        ESP_ERROR_CHECK(httpd_register_uri_handler(server, &routes[i]));
    }

    ESP_LOGI(TAG, "Pot API listening on port %d", config.server_port);
    return ESP_OK;
}
