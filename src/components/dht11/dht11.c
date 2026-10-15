#include "dht11.h"

#include <string.h>

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "dht11";

// Datasheet asks for >=1s between transactions; a bit of margin here so we
// never trigger the sensor's own internal retry/fault behavior.
#define DHT11_MIN_INTERVAL_MS 2000

// Generous per-edge budget: real transitions land well under half this
// (<=80us for the handshake, <=70us for a "1" bit), so a timeout here means
// the sensor genuinely isn't talking back, not that we were just slow to
// notice.
#define DHT11_EDGE_TIMEOUT_US 150

static int s_gpio = -1;
static SemaphoreHandle_t s_mutex;
static bool s_has_reading = false;
static int64_t s_last_read_us = 0;
static dht11_reading_t s_last_reading;

// Busy-waits (no vTaskDelay -- we need microsecond, not tick, granularity)
// until `gpio` reads `level` or `DHT11_EDGE_TIMEOUT_US` elapses. On success,
// *elapsed_us (if non-NULL) gets how long the wait took -- which is exactly
// "how long the line held its previous state", i.e. the measurement a bit's
// high-phase duration decode needs.
static esp_err_t wait_for_level(int gpio, int level, int64_t *elapsed_us)
{
    int64_t start = esp_timer_get_time();
    while (gpio_get_level(gpio) != level) {
        if (esp_timer_get_time() - start > DHT11_EDGE_TIMEOUT_US) {
            return ESP_ERR_TIMEOUT;
        }
    }
    if (elapsed_us) {
        *elapsed_us = esp_timer_get_time() - start;
    }
    return ESP_OK;
}

// Drives the bus low for the start pulse, then releases it and reads back
// the sensor's 40-bit response (5 bytes: humidity int, humidity frac, temp
// int, temp frac, checksum). The handshake + bit-read portion runs with
// interrupts disabled on this core -- a few ms, not held across the initial
// 18ms start pulse (which doesn't need microsecond precision, just needs to
// be long enough, so it's a plain vTaskDelay).
static esp_err_t dht11_transact(uint8_t bytes[5])
{
    memset(bytes, 0, 5);

    gpio_set_level(s_gpio, 0);
    vTaskDelay(pdMS_TO_TICKS(20)); // start pulse, datasheet minimum is 18ms
    gpio_set_level(s_gpio, 1);
    esp_rom_delay_us(30); // host releases the bus; sensor takes it from here

    portDISABLE_INTERRUPTS();

    esp_err_t err = wait_for_level(s_gpio, 0, NULL); // sensor's ack pulse starts
    if (err != ESP_OK) {
        goto done;
    }
    err = wait_for_level(s_gpio, 1, NULL); // ack pulse low phase ends
    if (err != ESP_OK) {
        goto done;
    }
    err = wait_for_level(s_gpio, 0, NULL); // ack pulse ends, first bit's lead-in starts
    if (err != ESP_OK) {
        goto done;
    }

    for (int bit = 0; bit < 40; bit++) {
        err = wait_for_level(s_gpio, 1, NULL); // bit's high phase starts
        if (err != ESP_OK) {
            goto done;
        }
        int64_t high_us;
        err = wait_for_level(s_gpio, 0, &high_us); // bit's high phase ends -- its length is the bit
        if (err != ESP_OK) {
            goto done;
        }
        // ~26-28us -> 0, ~70us -> 1; 40us splits the two cleanly.
        uint8_t value = (high_us > 40) ? 1 : 0;
        bytes[bit / 8] = (uint8_t)((bytes[bit / 8] << 1) | value);
    }

done:
    portENABLE_INTERRUPTS();
    return err;
}

esp_err_t dht11_init(int gpio_num)
{
    s_gpio = gpio_num;

    gpio_reset_pin(s_gpio);
    gpio_set_direction(s_gpio, GPIO_MODE_INPUT_OUTPUT_OD);
    // Belt-and-suspenders alongside the external/breakout-board pull-up --
    // the ESP32's internal pull-up alone (~45k) is too weak for reliable
    // DHT11 timing, but there's no harm enabling it too.
    gpio_set_pull_mode(s_gpio, GPIO_PULLUP_ONLY);
    gpio_set_level(s_gpio, 1); // released/idle-high

    s_mutex = xSemaphoreCreateMutex();
    if (!s_mutex) {
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "DHT11 configured on GPIO %d", s_gpio);
    return ESP_OK;
}

esp_err_t dht11_read(dht11_reading_t *out)
{
    if (s_gpio < 0 || !s_mutex) {
        return ESP_ERR_INVALID_STATE;
    }

    xSemaphoreTake(s_mutex, portMAX_DELAY);

    int64_t now = esp_timer_get_time();
    if (s_has_reading && (now - s_last_read_us) < (int64_t)DHT11_MIN_INTERVAL_MS * 1000) {
        *out = s_last_reading;
        xSemaphoreGive(s_mutex);
        return ESP_OK;
    }

    uint8_t bytes[5];
    esp_err_t err = dht11_transact(bytes);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "DHT11 read failed: %s", esp_err_to_name(err));
        xSemaphoreGive(s_mutex);
        return err;
    }

    uint8_t checksum = (uint8_t)(bytes[0] + bytes[1] + bytes[2] + bytes[3]);
    if (checksum != bytes[4]) {
        ESP_LOGW(TAG, "DHT11 checksum mismatch (got 0x%02x, computed 0x%02x) -- discarding reading",
                 bytes[4], checksum);
        xSemaphoreGive(s_mutex);
        return ESP_ERR_INVALID_CRC;
    }

    // DHT11 (unlike its DHT22/AM2302 siblings) only has whole-number
    // resolution -- the fractional bytes are always 0 on a genuine DHT11.
    s_last_reading.humidity_pct = (float)bytes[0];
    s_last_reading.temperature_c = (float)bytes[2];
    s_last_read_us = now;
    s_has_reading = true;
    *out = s_last_reading;

    xSemaphoreGive(s_mutex);
    return ESP_OK;
}
