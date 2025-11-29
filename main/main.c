#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "driver/gpio.h"

#include "esp_zigbee_core.h"
#include "zcl/esp_zigbee_zcl_common.h"
#include "ha/esp_zigbee_ha_standard.h"
#include "zcl/esp_zigbee_zcl_ias_zone.h"

#include "dht.h"  // achimpieters/esp32-dht component

static const char *TAG = "ZB_CHICKY";

// Pins
#define DHT_PIN             GPIO_NUM_3
#define CONTACT_GPIO        GPIO_NUM_4
#define HA_SENSOR_ENDPOINT  10

// Zigbee attribute IDs
#define ZB_ZCL_ATTR_TEMP_MEASUREMENT_VALUE_ID     0x0000
#define ZB_ZCL_ATTR_REL_HUMIDITY_MEASUREMENT_VALUE_ID 0x0000

// Zigbee config
#define ESP_ZB_PRIMARY_CHANNEL_MASK (1ul << 15)  // Channel 15

static void esp_zb_task(void *pvParameters);
static void sensor_task(void *pvParameters);

void esp_zb_app_signal_handler(esp_zb_app_signal_t *signal)
{
    uint32_t sig_type = *signal->p_app_signal;
    esp_err_t status = signal->esp_err_status;

    switch (sig_type) {
        case ESP_ZB_BDB_SIGNAL_DEVICE_FIRST_START:
        case ESP_ZB_BDB_SIGNAL_DEVICE_REBOOT:
            if (status == ESP_OK) {
                ESP_LOGI(TAG, "Device %s", esp_zb_bdb_is_factory_new() ? "factory new" : "rebooted");
                if (esp_zb_bdb_is_factory_new()) {
                    esp_zb_bdb_start_top_level_commissioning(ESP_ZB_BDB_MODE_NETWORK_STEERING);
                }
            }
            break;
        case ESP_ZB_ZDO_SIGNAL_SKIP_STARTUP:
            ESP_LOGI(TAG, "Zigbee stack initialized");
            esp_zb_bdb_start_top_level_commissioning(ESP_ZB_BDB_MODE_NETWORK_STEERING);
            break;
        default:
            ESP_LOGI(TAG, "ZDO signal: 0x%x", sig_type);
            break;
    }
}

static void esp_zb_task(void *pvParameters)
{
    esp_zb_cfg_t zb_cfg = {
        .esp_zb_role = ESP_ZB_DEVICE_TYPE_ROUTER,
        .install_code_policy = false,
        .nwk_cfg.zczr_cfg = {
            .max_children = 10,
        },
    };
    esp_zb_init(&zb_cfg);

    // Clusters
    esp_zb_basic_cluster_cfg_t basic_cfg = { .zcl_version = 3, .power_source = 0x01 };
    esp_zb_cluster_list_t *cluster_list = esp_zb_zcl_cluster_list_create();
    esp_zb_cluster_list_add_basic_cluster(cluster_list, esp_zb_basic_cluster_create(&basic_cfg), ESP_ZB_ZCL_CLUSTER_SERVER_ROLE);
    esp_zb_cluster_list_add_identify_cluster(cluster_list, esp_zb_identify_cluster_create(NULL), ESP_ZB_ZCL_CLUSTER_SERVER_ROLE);
    esp_zb_cluster_list_add_temperature_meas_cluster(cluster_list, esp_zb_temperature_meas_cluster_create(NULL), ESP_ZB_ZCL_CLUSTER_SERVER_ROLE);
    esp_zb_cluster_list_add_humidity_meas_cluster(cluster_list, esp_zb_humidity_meas_cluster_create(NULL), ESP_ZB_ZCL_CLUSTER_SERVER_ROLE);

    // IAS Zone for contact sensor
    esp_zb_ias_zone_cluster_cfg_t zone_cfg = { .zone_type = ESP_ZB_ZCL_IAS_ZONE_ZONETYPE_CONTACT_SWITCH };
    esp_zb_cluster_list_add_ias_zone_cluster(cluster_list, esp_zb_ias_zone_cluster_create(&zone_cfg), ESP_ZB_ZCL_CLUSTER_SERVER_ROLE);

    // Endpoint - add to list FIRST, then register
    esp_zb_endpoint_config_t endpoint_config = {
        .endpoint = HA_SENSOR_ENDPOINT,
        .app_profile_id = ESP_ZB_AF_HA_PROFILE_ID,
        .app_device_id = ESP_ZB_HA_COMBINED_INTERFACE_DEVICE_ID,
        .app_device_version = 0,
    };
    esp_zb_ep_list_t *ep_list = esp_zb_ep_list_create();
    esp_zb_ep_list_add_ep(ep_list, cluster_list, endpoint_config);
    esp_zb_device_register(ep_list);

    esp_zb_set_primary_network_channel_set(ESP_ZB_PRIMARY_CHANNEL_MASK);
    ESP_ERROR_CHECK(esp_zb_start(false));
    esp_zb_stack_main_loop();
}

static void sensor_task(void *pvParameters)
{
    // Wait for Zigbee to initialize and join network
    vTaskDelay(pdMS_TO_TICKS(10000));

    ESP_LOGI(TAG, "Starting sensor readings - DHT11 on GPIO %d", DHT_PIN);

    while (1) {
        float temp_c, humidity;

        esp_err_t result = dht_read_float_data(DHT_TYPE_DHT11, DHT_PIN, &humidity, &temp_c);

        if (result == ESP_OK) {
            // Convert to Zigbee format: temperature in 0.01°C units, humidity in 0.01% units
            int16_t zb_temp = (int16_t)(temp_c * 100);
            int16_t zb_humidity = (int16_t)(humidity * 100);

            // Log in both C and F for convenience
            float temp_f = (temp_c * 9.0f / 5.0f) + 32.0f;
            ESP_LOGI(TAG, "Temp: %.1f C (%.1f F), Humidity: %.1f%%", temp_c, temp_f, humidity);

            // Update Zigbee attributes
            esp_zb_lock_acquire(portMAX_DELAY);

            esp_zb_zcl_set_attribute_val(
                HA_SENSOR_ENDPOINT,
                ESP_ZB_ZCL_CLUSTER_ID_TEMP_MEASUREMENT,
                ESP_ZB_ZCL_CLUSTER_SERVER_ROLE,
                ZB_ZCL_ATTR_TEMP_MEASUREMENT_VALUE_ID,
                &zb_temp,
                false);

            esp_zb_zcl_set_attribute_val(
                HA_SENSOR_ENDPOINT,
                ESP_ZB_ZCL_CLUSTER_ID_REL_HUMIDITY_MEASUREMENT,
                ESP_ZB_ZCL_CLUSTER_SERVER_ROLE,
                ZB_ZCL_ATTR_REL_HUMIDITY_MEASUREMENT_VALUE_ID,
                &zb_humidity,
                false);

            esp_zb_lock_release();
        } else {
            ESP_LOGW(TAG, "DHT11 read failed");
        }

        // Read every 30 seconds
        vTaskDelay(pdMS_TO_TICKS(30000));
    }
}

void app_main(void)
{
    ESP_LOGI(TAG, "=== Starting Zigbee Chicky Sensor ===");

    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    // Platform config must be done before Zigbee task
    esp_zb_platform_config_t config = {
        .radio_config = {
            .radio_mode = ZB_RADIO_MODE_NATIVE,
        },
        .host_config = {
            .host_connection_mode = ZB_HOST_CONNECTION_MODE_NONE,
        },
    };
    ESP_ERROR_CHECK(esp_zb_platform_config(&config));

    // GPIO for contact sensor
    gpio_reset_pin(CONTACT_GPIO);
    gpio_set_direction(CONTACT_GPIO, GPIO_MODE_INPUT);
    gpio_set_pull_mode(CONTACT_GPIO, GPIO_PULLUP_ONLY);

    xTaskCreate(esp_zb_task, "zb", 4096, NULL, 5, NULL);
    xTaskCreate(sensor_task, "sensors", 4096, NULL, 4, NULL);
}
