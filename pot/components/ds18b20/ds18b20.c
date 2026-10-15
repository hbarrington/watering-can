#include "ds18b20.h"

#include <stdbool.h>
#include <stdint.h>

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "ds18b20";

// Factory-default resolution (this driver never writes the sensor's
// config register, so whatever it powered up with -- 12-bit on every
// DS18B20 shipped) determines both the conversion time and the degC-per-
// count used to decode the scratchpad below.
#define DS18B20_CONVERSION_TIME_MS 750

// Mirrors dht11's caching policy -- not needed for bus timing (nothing
// here objects to back-to-back reads the way the DHT11 does), just to
// avoid re-paying the 750ms conversion wait on every rapid repeated poll
// of GET /status.
#define DS18B20_MIN_INTERVAL_MS 2000

// Every device on a 1-Wire bus normally needs addressing by a unique
// 64-bit ROM code (SEARCH ROM / MATCH ROM) -- SKIP ROM broadcasts to
// "whichever single device is listening" instead, which is all this
// driver supports (see ds18b20.h).
#define ONEWIRE_CMD_SKIP_ROM 0xCC
#define DS18B20_CMD_CONVERT_T 0x44
#define DS18B20_CMD_READ_SCRATCHPAD 0xBE

static int s_gpio = -1;
static SemaphoreHandle_t s_mutex;
static bool s_has_reading = false;
static int64_t s_last_read_us = 0;
static ds18b20_reading_t s_last_reading;

static inline void bus_release(void)
{
    gpio_set_level(s_gpio, 1);
}

static inline void bus_drive_low(void)
{
    gpio_set_level(s_gpio, 0);
}

// Standard 1-Wire reset/presence-detect slot: drive low >=480us, release,
// then sample ~70us later for a device pulling the line low in response
// (the "presence pulse"). Runs with interrupts disabled -- the whole
// slot is under 1ms. Returns ESP_OK if a presence pulse was seen,
// ESP_ERR_NOT_FOUND otherwise (nothing on the bus, wrong GPIO, or a
// wiring fault).
static esp_err_t onewire_reset(void)
{
    portDISABLE_INTERRUPTS();

    bus_drive_low();
    esp_rom_delay_us(480);
    bus_release();
    esp_rom_delay_us(70);
    int presence = gpio_get_level(s_gpio); // 0 == a device pulled the bus low
    esp_rom_delay_us(410); // complete the standard 480us reset-recovery slot

    portENABLE_INTERRUPTS();

    return (presence == 0) ? ESP_OK : ESP_ERR_NOT_FOUND;
}

// Each bit gets a fixed 1-Wire "time slot" the master always initiates by
// pulling the bus low -- how long it holds it low before releasing is
// what actually encodes a 0 vs. a 1 (unlike DHT11, where the *slave*
// encodes bits by varying its own timing).
static void onewire_write_bit(int bit)
{
    bus_drive_low();
    if (bit) {
        esp_rom_delay_us(6);
        bus_release();
        esp_rom_delay_us(64);
    } else {
        esp_rom_delay_us(60);
        bus_release();
        esp_rom_delay_us(1);
    }
}

// Master briefly pulls low to start the slot, releases, then samples
// within 15us of releasing -- the device either lets the pull-up bring
// the line high (1) or briefly holds it low itself (0).
static int onewire_read_bit(void)
{
    bus_drive_low();
    esp_rom_delay_us(3);
    bus_release();
    esp_rom_delay_us(10);
    int bit = gpio_get_level(s_gpio);
    esp_rom_delay_us(53); // complete the standard 60us+ slot
    return bit;
}

static void onewire_write_byte(uint8_t byte)
{
    for (int i = 0; i < 8; i++) {
        onewire_write_bit(byte & 0x01);
        byte >>= 1;
    }
}

static uint8_t onewire_read_byte(void)
{
    uint8_t byte = 0;
    for (int i = 0; i < 8; i++) {
        byte |= (onewire_read_bit() << i);
    }
    return byte;
}

// Dallas/Maxim CRC8 (polynomial x^8 + x^5 + x^4 + 1, i.e. 0x8C reflected),
// used to validate the scratchpad's 9th byte against the first 8 --
// every 1-Wire device from this family uses the same algorithm.
static uint8_t crc8_update(uint8_t crc, uint8_t data)
{
    for (int i = 0; i < 8; i++) {
        uint8_t mix = (crc ^ data) & 0x01;
        crc >>= 1;
        if (mix) {
            crc ^= 0x8C;
        }
        data >>= 1;
    }
    return crc;
}

esp_err_t ds18b20_init(int gpio_num)
{
    s_gpio = gpio_num;

    gpio_reset_pin(s_gpio);
    gpio_set_direction(s_gpio, GPIO_MODE_INPUT_OUTPUT_OD);
    // Belt-and-suspenders alongside the probe's bundled 4.7k pull-up
    // (see hardware_bom.md) -- same reasoning as dht11_init().
    gpio_set_pull_mode(s_gpio, GPIO_PULLUP_ONLY);
    gpio_set_level(s_gpio, 1); // released/idle-high

    s_mutex = xSemaphoreCreateMutex();
    if (!s_mutex) {
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "DS18B20 configured on GPIO %d", s_gpio);
    return ESP_OK;
}

esp_err_t ds18b20_read(ds18b20_reading_t *out)
{
    if (s_gpio < 0 || !s_mutex) {
        return ESP_ERR_INVALID_STATE;
    }

    xSemaphoreTake(s_mutex, portMAX_DELAY);

    int64_t now = esp_timer_get_time();
    if (s_has_reading && (now - s_last_read_us) < (int64_t)DS18B20_MIN_INTERVAL_MS * 1000) {
        *out = s_last_reading;
        xSemaphoreGive(s_mutex);
        return ESP_OK;
    }

    esp_err_t err = onewire_reset();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "DS18B20 not responding (no presence pulse)");
        xSemaphoreGive(s_mutex);
        return err;
    }

    portDISABLE_INTERRUPTS();
    onewire_write_byte(ONEWIRE_CMD_SKIP_ROM);
    onewire_write_byte(DS18B20_CMD_CONVERT_T);
    portENABLE_INTERRUPTS();

    // The conversion itself runs on the sensor's own internal clock, not
    // the bus -- scheduler and interrupts stay fully enabled for this
    // wait, unlike the microsecond-timed slots immediately before/after it.
    vTaskDelay(pdMS_TO_TICKS(DS18B20_CONVERSION_TIME_MS));

    err = onewire_reset();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "DS18B20 stopped responding after CONVERT T");
        xSemaphoreGive(s_mutex);
        return err;
    }

    uint8_t scratchpad[9];
    portDISABLE_INTERRUPTS();
    onewire_write_byte(ONEWIRE_CMD_SKIP_ROM);
    onewire_write_byte(DS18B20_CMD_READ_SCRATCHPAD);
    for (int i = 0; i < 9; i++) {
        scratchpad[i] = onewire_read_byte();
    }
    portENABLE_INTERRUPTS();

    uint8_t crc = 0;
    for (int i = 0; i < 8; i++) {
        crc = crc8_update(crc, scratchpad[i]);
    }
    if (crc != scratchpad[8]) {
        ESP_LOGW(TAG, "DS18B20 scratchpad CRC mismatch (got 0x%02x, computed 0x%02x) -- discarding reading",
                 scratchpad[8], crc);
        xSemaphoreGive(s_mutex);
        return ESP_ERR_INVALID_CRC;
    }

    // Scratchpad bytes 0-1 are the temperature register, LSB first,
    // 12-bit signed, 0.0625 degC per count (factory-default resolution --
    // see DS18B20_CONVERSION_TIME_MS above).
    int16_t raw = (int16_t)((scratchpad[1] << 8) | scratchpad[0]);
    s_last_reading.temperature_c = raw / 16.0f;
    s_last_read_us = now;
    s_has_reading = true;
    *out = s_last_reading;

    xSemaphoreGive(s_mutex);
    return ESP_OK;
}
