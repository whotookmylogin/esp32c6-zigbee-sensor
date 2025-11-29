/**
 * DHT11/DHT22 driver for ESP32-C6
 * Fixed version - no logging inside critical sections
 */

#include "dht.h"

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <string.h>
#include <esp_log.h>
#include <esp_rom_sys.h>
#include <driver/gpio.h>

#define DHT_TIMER_INTERVAL 2
#define DHT_DATA_BITS 40
#define DHT_DATA_BYTES (DHT_DATA_BITS / 8)

// The ESP32-C6 edges are a bit slower; give the DHT more time to respond
#define DHT_RESPONSE_TIMEOUT_US 400
#define DHT_BIT_LOW_TIMEOUT_US 120
#define DHT_BIT_HIGH_TIMEOUT_US 140

static const char *TAG = "dht";

static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
// Debug snapshots of line state around the start pulse (reported after we exit the critical section)
static int s_debug_during_low = -1;
static int s_debug_after_release = -1;

#define CHECK_ARG(VAL) do { if (!(VAL)) return ESP_ERR_INVALID_ARG; } while (0)

// Error codes for internal use (to report after exiting critical section)
#define DHT_ERR_PHASE_B  1
#define DHT_ERR_PHASE_C  2
#define DHT_ERR_PHASE_D  3
#define DHT_ERR_BIT_LOW  4
#define DHT_ERR_BIT_HIGH 5

static esp_err_t dht_await_pin_state(gpio_num_t pin, uint32_t timeout, int expected_pin_state, uint32_t *duration)
{
    gpio_set_direction(pin, GPIO_MODE_INPUT);
    for (uint32_t i = 0; i < timeout; i += DHT_TIMER_INTERVAL)
    {
        esp_rom_delay_us(DHT_TIMER_INTERVAL);
        if (gpio_get_level(pin) == expected_pin_state)
        {
            if (duration) *duration = i;
            return ESP_OK;
        }
    }
    return ESP_ERR_TIMEOUT;
}

// Returns 0 on success, or error phase number on failure
static int dht_fetch_data(dht_sensor_type_t sensor_type, gpio_num_t pin, uint8_t data[DHT_DATA_BYTES])
{
    uint32_t low_duration, high_duration;

    // Configure pin as open-drain output with internal pull-up
    gpio_set_pull_mode(pin, GPIO_PULLUP_ONLY);
    gpio_set_direction(pin, GPIO_MODE_INPUT_OUTPUT_OD);

    // First check: can we read the line HIGH before we do anything?
    s_debug_after_release = gpio_get_level(pin);

    // Pull line LOW for start signal
    gpio_set_level(pin, 0);

    // Check that we actually pulled it low
    esp_rom_delay_us(100);
    s_debug_during_low = gpio_get_level(pin);

    // Continue holding low - ESP32-C6 needs long start signal
    esp_rom_delay_us(sensor_type == DHT_TYPE_SI7021 ? 400 : 29900);  // Total ~30ms

    // Release line (let pull-up bring it high)
    gpio_set_level(pin, 1);

    // Switch to input to read DHT response
    gpio_set_direction(pin, GPIO_MODE_INPUT);

    // Wait for DHT to pull LOW (start of response)
    if (dht_await_pin_state(pin, DHT_RESPONSE_TIMEOUT_US, 0, NULL) != ESP_OK) {
        return DHT_ERR_PHASE_B;
    }

    if (dht_await_pin_state(pin, DHT_RESPONSE_TIMEOUT_US, 1, NULL) != ESP_OK) {
        return DHT_ERR_PHASE_C;
    }

    if (dht_await_pin_state(pin, DHT_RESPONSE_TIMEOUT_US, 0, NULL) != ESP_OK) {
        return DHT_ERR_PHASE_D;
    }

    for (int i = 0; i < DHT_DATA_BITS; i++)
    {
        if (dht_await_pin_state(pin, DHT_BIT_LOW_TIMEOUT_US, 1, &low_duration) != ESP_OK) {
            return DHT_ERR_BIT_LOW;
        }

        if (dht_await_pin_state(pin, DHT_BIT_HIGH_TIMEOUT_US, 0, &high_duration) != ESP_OK) {
            return DHT_ERR_BIT_HIGH;
        }

        uint8_t byte_index = i / 8;
        uint8_t bit_index = i % 8;
        if (!bit_index) data[byte_index] = 0;

        data[byte_index] |= (high_duration > low_duration) << (7 - bit_index);
    }

    return 0;  // Success
}

static inline int16_t dht_convert_data(dht_sensor_type_t sensor_type, uint8_t msb, uint8_t lsb)
{
    int16_t result;
    if (sensor_type == DHT_TYPE_DHT11)
    {
        result = msb * 10;
    }
    else
    {
        result = (msb & 0x7F) << 8 | lsb;
        if (msb & 0x80) result = -result;
    }
    return result;
}

esp_err_t dht_read_data(dht_sensor_type_t sensor_type, gpio_num_t pin, int16_t *humidity, int16_t *temperature)
{
    CHECK_ARG(humidity || temperature);

    uint8_t data[DHT_DATA_BYTES] = { 0 };

    gpio_set_pull_mode(pin, GPIO_PULLUP_ONLY);
    gpio_set_direction(pin, GPIO_MODE_OUTPUT_OD);
    gpio_set_level(pin, 1);

    // Set max drive strength for ESP32-C6
    gpio_set_drive_capability(pin, GPIO_DRIVE_CAP_3);
    esp_rom_delay_us(10);  // let the line settle HIGH before the start pulse

    // Critical section - NO LOGGING ALLOWED HERE
    portENTER_CRITICAL(&mux);
    int fetch_result = dht_fetch_data(sensor_type, pin, data);
    portEXIT_CRITICAL(&mux);

    // Restore GPIO state
    gpio_set_direction(pin, GPIO_MODE_OUTPUT_OD);
    gpio_set_level(pin, 1);

    // Now we can log errors (outside critical section)
    if (fetch_result != 0) {
        switch (fetch_result) {
            case DHT_ERR_PHASE_B:
                ESP_LOGE(TAG, "Phase B timeout - no response from sensor (during_low=%d, after_release=%d)",
                        s_debug_during_low, s_debug_after_release);
                break;
            case DHT_ERR_PHASE_C:
                ESP_LOGE(TAG, "Phase C timeout - check pull-up resistor (use 4.7k not 10k) (during_low=%d, after_release=%d)",
                        s_debug_during_low, s_debug_after_release);
                break;
            case DHT_ERR_PHASE_D:
                ESP_LOGE(TAG, "Phase D timeout (during_low=%d, after_release=%d)",
                        s_debug_during_low, s_debug_after_release);
                break;
            case DHT_ERR_BIT_LOW:
                ESP_LOGE(TAG, "Bit read timeout (low) (during_low=%d, after_release=%d)",
                        s_debug_during_low, s_debug_after_release);
                break;
            case DHT_ERR_BIT_HIGH:
                ESP_LOGE(TAG, "Bit read timeout (high) (during_low=%d, after_release=%d)",
                        s_debug_during_low, s_debug_after_release);
                break;
        }
        return ESP_ERR_TIMEOUT;
    }

    // Verify checksum
    if (data[4] != ((data[0] + data[1] + data[2] + data[3]) & 0xFF))
    {
        ESP_LOGE(TAG, "Checksum failed");
        return ESP_ERR_INVALID_CRC;
    }

    if (humidity) *humidity = dht_convert_data(sensor_type, data[0], data[1]);
    if (temperature) *temperature = dht_convert_data(sensor_type, data[2], data[3]);

    ESP_LOGI(TAG, "Success - Humidity: %d, Temperature: %d", *humidity, *temperature);

    return ESP_OK;
}

esp_err_t dht_read_float_data(dht_sensor_type_t sensor_type, gpio_num_t pin, float *humidity, float *temperature)
{
    CHECK_ARG(humidity || temperature);

    int16_t int_humidity, int_temperature;
    esp_err_t result = dht_read_data(sensor_type, pin, humidity ? &int_humidity : NULL, temperature ? &int_temperature : NULL);
    if (result != ESP_OK) return result;

    if (humidity) *humidity = int_humidity / 10.0f;
    if (temperature) *temperature = int_temperature / 10.0f;

    return ESP_OK;
}
