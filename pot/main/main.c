/*
 * Bring-up firmware for the M5Stack Unit PoE-P4 pot module.
 *
 * Phase 1 (done): confirm the esp32p4 toolchain, build, flash (via the
 * Pi, same as src/) and serial boot all work on real hardware.
 *
 * Phase 2 (done): Ethernet (internal EMAC + IP101 PHY over the RJ45/PoE
 * port) -- link up, DHCP-assigned IP, confirmed on hardware.
 *
 * Phase 3 (done): first real sensor. Capacitive soil moisture sensor
 * on CONFIG_WC_POT_MOISTURE_ADC_GPIO (default GPIO19, Hat2-Bus header),
 * calibrated to a 0-100% scale against raw readings measured on
 * hardware in air (dry) and fully submerged in water (wet) -- see
 * Kconfig.projbuild. DS18B20 (soil temp) and the DFRobot pH sensor
 * aren't wired up yet -- pH not purchased yet.
 *
 * Phase 4 (hardware-pending): a minimal read-only HTTP API
 * (GET /status -- components/pot_api) exposing the real moisture
 * reading plus a stubbed ph until that sensor has a driver, and an
 * mDNS responder (components/mdns_setup) so this module is reachable
 * as <CONFIG_WC_MDNS_HOSTNAME>.local instead of having to look up its
 * DHCP-assigned IP.
 *
 * Phase 5 (done, on a breadboard): DS18B20 root-zone temperature probe
 * (components/ds18b20, 1-Wire) on CONFIG_WC_POT_DS18B20_GPIO --
 * confirmed on hardware, readings cross-checked against an independent
 * thermometer. Current breadboard wiring intermittently loses the
 * 1-Wire presence pulse (ds18b20_read() returning ESP_ERR_NOT_FOUND) --
 * a connection-quality issue, not a driver bug, per the README's
 * Learnings -- worth a soldered/crimped connection before relying on
 * this probe unattended.
 *
 * Phase 6 (code-complete, not yet wired/hardware-confirmed): closed-
 * loop control for the warming-pad relay off the DS18B20 reading
 * (components/heat_control) -- EWMA-filtered, trend-aware/predictive
 * to compensate for the pad-to-probe thermal lag, dwell-time-protected
 * against relay chatter, and with a latching stuck-heater safety check.
 * See the README Learnings for the thermal-mass estimate and citrus
 * root-zone research the defaults were sized from, and pot/main/
 * Kconfig.projbuild's "Heat Mat Control" menu for all the knobs.
 *
 * Phase 7 (code-complete, not yet hardware-confirmed): pulse-then-soak
 * control for the water pump relay off the moisture sensor
 * (components/water_control) -- bounded watering pulses (not continuous
 * hysteresis like the heat mat, since a pump delivers a dose rather than
 * regulating toward a setpoint), a soak lockout covering both soil
 * permeation lag and the heat mat's humidity/condensation effect on the
 * sensor, a rolling-window cap on total pump on-time enforced regardless
 * of what the sensor says, and latching safety faults for a sensor
 * that's not reporting/reading nonsense or a pump that isn't actually
 * moving water. The pulse duration and window on-time cap are currently
 * conservative PLACEHOLDERS pending a real measured pump flow rate --
 * see README TODOs and pot/main/Kconfig.projbuild's "Watering Control"
 * menu for all the knobs and the full reasoning.
 */
#include <stdio.h>
#include "esp_log.h"
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "ds18b20.h"
#include "eth_bringup.h"
#include "heat_control.h"
#include "mdns_setup.h"
#include "moisture_sensor.h"
#include "ota_http.h"
#include "pot_api.h"
#include "protocol_examples_common.h"
#include "relay_controller.h"
#include "water_control.h"

static const char *TAG = "pot-bringup";

// Runs right before the reboot that follows a successful POST /ota
// (components/ota_http). Drives both relays (0 = heat mat, 1 = pump) off
// so a firmware push landing mid-pulse or mid-heat-cycle doesn't leave
// either actuator in whatever state its GPIO floats to during reset --
// relay_controller_init() drives them de-energized again on the next
// boot, so this only covers the reset window itself. water_control's
// rolling-window history isn't persisted across reboots, so an
// interrupted pulse's on-time is forgotten -- same as any other reboot.
static void relays_off_before_ota_restart(void)
{
    relay_controller_set(0, false);
    relay_controller_set(1, false);
}

void app_main(void)
{
    esp_chip_info_t chip_info;
    esp_chip_info(&chip_info);

    uint32_t flash_size = 0;
    esp_flash_get_size(NULL, &flash_size);

    ESP_LOGI(TAG, "================================================");
    ESP_LOGI(TAG, "watering-can: pot module bring-up (Unit PoE-P4)");
    ESP_LOGI(TAG, "chip: %s, %d core(s), rev v%d.%d",
             CONFIG_IDF_TARGET, chip_info.cores,
             chip_info.revision / 100, chip_info.revision % 100);
    ESP_LOGI(TAG, "flash: %u MB", (unsigned)(flash_size / (1024 * 1024)));
    ESP_LOGI(TAG, "free heap: %u bytes", (unsigned)esp_get_free_heap_size());
    ESP_LOGI(TAG, "================================================");
    ESP_LOGI(TAG, "goal of this build: calibrated moisture %% readings on the serial log.");
    ESP_LOGI(TAG, "================================================");

    esp_err_t moisture_err = moisture_sensor_init();
    if (moisture_err != ESP_OK) {
        ESP_LOGE(TAG, "moisture_sensor_init failed: %s", esp_err_to_name(moisture_err));
    }

    esp_err_t ds18b20_err = ds18b20_init(CONFIG_WC_POT_DS18B20_GPIO);
    if (ds18b20_err != ESP_OK) {
        ESP_LOGE(TAG, "ds18b20_init failed: %s", esp_err_to_name(ds18b20_err));
    }

    // Warming-pad relay (components/heat_control) and water pump relay
    // (components/water_control) share one relay_controller bank now --
    // index 0 is heat, index 1 is pump. Both are now Adafruit Power Relay
    // FeatherWings (see hardware_bom.md) and currently agree on polarity
    // (active-HIGH), but relay_controller still takes a per-channel
    // active_low array rather than one shared bool -- this bank held a
    // mixed-vendor ALMOCN/FeatherWing pair with different polarities
    // until the pump relay was standardized on the FeatherWing part, and
    // keeping the array means a future relay with different polarity can
    // still be mixed in here without repeating that mismatch.
    //
    // CONFIG_WC_POT_HEAT_RELAY_ACTIVE_LOW / CONFIG_WC_POT_PUMP_RELAY_
    // ACTIVE_LOW are plain bool Kconfig options -- ESP-IDF only emits
    // their #define when the option is y; disabled (n) omits the macro
    // entirely rather than defining it as 0, so referencing either
    // directly would fail to compile whenever its default is n (see the
    // main README Learnings -- this exact bug already bit
    // WC_RELAY_ACTIVE_LOW once this session).
    const uint8_t relay_gpios[2] = {
        CONFIG_WC_POT_HEAT_RELAY_GPIO,
        CONFIG_WC_POT_PUMP_RELAY_GPIO,
    };
    const bool relay_active_low[2] = {
#ifdef CONFIG_WC_POT_HEAT_RELAY_ACTIVE_LOW
        true,
#else
        false,
#endif
#ifdef CONFIG_WC_POT_PUMP_RELAY_ACTIVE_LOW
        true,
#else
        false,
#endif
    };
    relay_controller_init(relay_gpios, relay_active_low, 2);
    ota_http_set_before_restart(relays_off_before_ota_restart);

    esp_err_t heat_err = heat_control_init(0);
    if (heat_err != ESP_OK) {
        ESP_LOGE(TAG, "heat_control_init failed: %s", esp_err_to_name(heat_err));
    }

    // Water pump relay + its pulse/soak controller (components/
    // water_control) -- see pot/main/Kconfig.projbuild's "Watering
    // Control" menu for every safeguard's tuning knob, and the main
    // README Learnings for the design discussion this was built from.
    esp_err_t water_err = water_control_init(1);
    if (water_err != ESP_OK) {
        ESP_LOGE(TAG, "water_control_init failed: %s", esp_err_to_name(water_err));
    }

    esp_err_t err = eth_bringup_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "eth_bringup_init failed: %s", esp_err_to_name(err));
    } else {
        ESP_LOGI(TAG, "ethernet connected");

        // Best-effort -- see mdns_setup.h on why a naming/discovery
        // failure here shouldn't block the rest of app_main().
        esp_err_t mdns_err = mdns_setup_start(get_example_netif());
        if (mdns_err != ESP_OK) {
            ESP_LOGW(TAG, "mdns_setup_start failed: %s (continuing without mDNS)", esp_err_to_name(mdns_err));
        }

        esp_err_t api_err = pot_api_start();
        if (api_err != ESP_OK) {
            ESP_LOGE(TAG, "pot_api_start failed: %s", esp_err_to_name(api_err));
        }
    }

    int count = 0;
    while (1) {
        if (moisture_err == ESP_OK) {
            int raw = 0, mv = 0, percent = 0;
            esp_err_t moisture_read_err = moisture_sensor_read(&raw, &mv, &percent);
            if (moisture_read_err == ESP_OK) {
                if (mv >= 0) {
                    ESP_LOGI(TAG, "alive (%d) | moisture: raw=%d mv=%d (%d%%)", count, raw, mv, percent);
                } else {
                    ESP_LOGI(TAG, "alive (%d) | moisture: raw=%d (%d%%, uncalibrated mv)", count, raw, percent);
                }
            } else {
                ESP_LOGW(TAG, "alive (%d) | moisture read failed", count);
            }
            if (water_err == ESP_OK) {
                // moisture_raw is passed even on a failed read (still the
                // last value adc_oneshot_read() wrote into it) -- fine,
                // since water_control_update() ignores both raw and
                // percent whenever sensor_ok is false.
                water_control_update(raw, percent, moisture_read_err == ESP_OK);
            }
        } else {
            ESP_LOGI(TAG, "alive (%d)", count);
        }

        if (ds18b20_err == ESP_OK) {
            // First call each second pays the ~750ms conversion time
            // (ds18b20_read()'s own 2s cache means every other call here
            // re-converts, not every single one) -- fine for this
            // bring-up/validation loop, nothing else in pot/ is
            // real-time-sensitive yet.
            ds18b20_reading_t soil_reading = {0};
            esp_err_t soil_read_err = ds18b20_read(&soil_reading);
            if (soil_read_err == ESP_OK) {
                ESP_LOGI(TAG, "alive (%d) | soil temp: %.2f C", count, soil_reading.temperature_c);
            } else {
                ESP_LOGW(TAG, "alive (%d) | DS18B20 read failed", count);
            }
            if (heat_err == ESP_OK) {
                heat_control_update(soil_reading.temperature_c, soil_read_err == ESP_OK);
            }
        }

        count++;
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}
