#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#include <stdint.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "mqtt_client.h"
#include "nvs_flash.h"

#include "driver/gpio.h"
#include "lwip/inet.h"

#define RELAY_PIN           GPIO_NUM_5
#define WIFI_LED_PIN        GPIO_NUM_2

#define DOOR_TOPIC          "AppInfoIND/door/control"
#define LOG_TOPIC           "AppInfoIND/door/logs"
#define STATUS_TOPIC        "AppInfoIND/door/status"
#define MQTT_BROKER_URI     "mqtt://test.mosquitto.org"
#define MQTT_CLIENT_ID      "ESP32Client-AppInfo"

#define WIFI_CONNECTED_BIT  BIT0
#define MQTT_STARTED_BIT    BIT1
#define OFF_DURATION_MS     10000

typedef struct {
    const char *ssid;
    const char *password;
} wifi_cred_t;

static const wifi_cred_t wifi_creds[] = {
    {"Tata_Appinfo",      "Tata-50Mb!Ps"},
    {"Tata appinfo_5G",   "Tat@pp-50Mb!Ps"},
    {"Airtel_Appinfo_5G", "A!rApp#20!!"},
    {"AI_Airtel",         "A!rtel*2#76"},
    {"AILAB_5G ",         "L@b-!ndia!4"},
    {"AI_LAB",            "A!L@b-!ndia!"},
    {"ADMIN",             "ADMINsur"},
};

static const size_t wifi_creds_count = sizeof(wifi_creds) / sizeof(wifi_creds[0]);
static const char *TAG = "door_ctrl";

static EventGroupHandle_t app_event_group;
static esp_mqtt_client_handle_t mqtt_client;
static volatile bool mqtt_connected = false;
static volatile bool off_active = false;
static volatile int64_t off_start_ms = 0;
static volatile size_t wifi_index = 0;
static char relay_state[8] = "ON";

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static void set_relay_on(void)
{
    gpio_set_level(RELAY_PIN, 0);
    strncpy(relay_state, "ON", sizeof(relay_state));
    relay_state[sizeof(relay_state) - 1] = '\0';
}

static void set_relay_off(void)
{
    gpio_set_level(RELAY_PIN, 1);
    strncpy(relay_state, "OFF", sizeof(relay_state));
    relay_state[sizeof(relay_state) - 1] = '\0';
}

static void publish_status(const char *status)
{
    if (mqtt_client != NULL && mqtt_connected) {
        esp_mqtt_client_publish(mqtt_client, STATUS_TOPIC, status, 0, 1, 0);
    }
}

static void log_message(const char *msg)
{
    ESP_LOGI(TAG, "%s", msg);
    if (mqtt_client != NULL && mqtt_connected) {
        esp_mqtt_client_publish(mqtt_client, LOG_TOPIC, msg, 0, 1, 0);
    }
}

static void handle_control_message(const char *payload, int len)
{
    char cmd[32];
    size_t n = (len < (int)(sizeof(cmd) - 1)) ? (size_t)len : sizeof(cmd) - 1;
    memcpy(cmd, payload, n);
    cmd[n] = '\0';

    if (strcmp(cmd, "OFF10") == 0) {
        set_relay_off();
        publish_status("OFF (10s)");
        log_message("Relay OFF for 10s");
        off_active = true;
        off_start_ms = now_ms();
    } else if (strcmp(cmd, "ON") == 0) {
        set_relay_on();
        publish_status("ON");
        log_message("Relay forced ON");
        off_active = false;
    } else {
        log_message("Unknown control command received");
    }
}

static void mqtt_event_handler(void *handler_args, esp_event_base_t base, int32_t event_id, void *event_data)
{
    (void)handler_args;
    (void)base;
    esp_mqtt_event_handle_t event = (esp_mqtt_event_handle_t)event_data;

    switch ((esp_mqtt_event_id_t)event_id) {
        case MQTT_EVENT_CONNECTED:
            mqtt_connected = true;
            ESP_LOGI(TAG, "MQTT connected");
            esp_mqtt_client_subscribe(mqtt_client, DOOR_TOPIC, 1);
            publish_status(relay_state);
            break;
        case MQTT_EVENT_DISCONNECTED:
            mqtt_connected = false;
            ESP_LOGW(TAG, "MQTT disconnected");
            break;
        case MQTT_EVENT_DATA:
            if ((int)strlen(DOOR_TOPIC) == event->topic_len &&
                strncmp(event->topic, DOOR_TOPIC, event->topic_len) == 0) {
                handle_control_message(event->data, event->data_len);
            }
            break;
        default:
            break;
    }
}

static void mqtt_start_if_needed(void)
{
    EventBits_t bits = xEventGroupGetBits(app_event_group);
    esp_mqtt_client_config_t mqtt_cfg = {
        .broker.address.uri = MQTT_BROKER_URI,
        .credentials.client_id = MQTT_CLIENT_ID,
    };

    if (bits & MQTT_STARTED_BIT) {
        return;
    }

    mqtt_client = esp_mqtt_client_init(&mqtt_cfg);
    esp_mqtt_client_register_event(mqtt_client, ESP_EVENT_ANY_ID, mqtt_event_handler, NULL);
    esp_mqtt_client_start(mqtt_client);
    xEventGroupSetBits(app_event_group, MQTT_STARTED_BIT);
}

static void wifi_connect_with_index(size_t index)
{
    wifi_config_t wifi_config = {0};

    strncpy((char *)wifi_config.sta.ssid, wifi_creds[index].ssid, sizeof(wifi_config.sta.ssid));
    strncpy((char *)wifi_config.sta.password, wifi_creds[index].password, sizeof(wifi_config.sta.password));
    wifi_config.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;
    wifi_config.sta.pmf_cfg.capable = true;
    wifi_config.sta.pmf_cfg.required = false;

    esp_wifi_disconnect();
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));

    ESP_LOGI(TAG, "Trying Wi-Fi [%u/%u]: %s",
             (unsigned)(index + 1),
             (unsigned)wifi_creds_count,
             wifi_creds[index].ssid);

    ESP_ERROR_CHECK(esp_wifi_connect());
}

static void wifi_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data)
{
    (void)arg;

    if (event_base == WIFI_EVENT) {
        switch (event_id) {
            case WIFI_EVENT_STA_START:
                wifi_connect_with_index(wifi_index);
                break;
            case WIFI_EVENT_STA_DISCONNECTED:
                xEventGroupClearBits(app_event_group, WIFI_CONNECTED_BIT);
                gpio_set_level(WIFI_LED_PIN, 0);
                wifi_index = (wifi_index + 1) % wifi_creds_count;
                ESP_LOGW(TAG, "Wi-Fi disconnected, switching to next configured network");
                vTaskDelay(pdMS_TO_TICKS(1000));
                wifi_connect_with_index(wifi_index);
                break;
            default:
                break;
        }
    }

    if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;
        char ip_buf[16];
        esp_ip4addr_ntoa(&event->ip_info.ip, ip_buf, sizeof(ip_buf));
        xEventGroupSetBits(app_event_group, WIFI_CONNECTED_BIT);
        gpio_set_level(WIFI_LED_PIN, 1);
        ESP_LOGI(TAG, "Wi-Fi connected. IP address: %s", ip_buf);
        mqtt_start_if_needed();
    }
}

static void wifi_init_sta(void)
{
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());
}

void app_main(void)
{
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    app_event_group = xEventGroupCreate();

    gpio_reset_pin(RELAY_PIN);
    gpio_set_direction(RELAY_PIN, GPIO_MODE_OUTPUT);
    gpio_reset_pin(WIFI_LED_PIN);
    gpio_set_direction(WIFI_LED_PIN, GPIO_MODE_OUTPUT);

    set_relay_on();
    gpio_set_level(WIFI_LED_PIN, 0);

    log_message("Booting ESP32 MQTT relay controller");
    wifi_init_sta();

    while (1) {
        EventBits_t bits = xEventGroupGetBits(app_event_group);
        gpio_set_level(WIFI_LED_PIN, (bits & WIFI_CONNECTED_BIT) ? 1 : 0);

        if (off_active && ((now_ms() - off_start_ms) >= OFF_DURATION_MS)) {
            set_relay_on();
            publish_status("ON");
            log_message("Relay returned to ON after 10s");
            off_active = false;
        }

        vTaskDelay(pdMS_TO_TICKS(100));
    }
}
