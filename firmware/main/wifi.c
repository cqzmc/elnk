#include "elnk.h"

#include <string.h>
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "nvs.h"
#include "sdkconfig.h"

static const char *TAG = "elnk_wifi";
static const EventBits_t connected = BIT0;
static const EventBits_t disconnected = BIT1;
static EventGroupHandle_t wifi_status;
static bool initialized;
static bool started;

typedef struct {
    elnk_wifi_profile_t profiles[WIFI_PROFILE_COUNT];
    uint8_t preferred;
} wifi_settings_t;

static const elnk_wifi_profile_t defaults[WIFI_PROFILE_COUNT] = {
    [WIFI_HOME] = { CONFIG_ELNK_WIFI_SSID, CONFIG_ELNK_WIFI_PASSWORD },
    [WIFI_WORK] = { CONFIG_ELNK_WIFI_WORK_SSID, CONFIG_ELNK_WIFI_WORK_PASSWORD },
};

static void wifi_event(void *data, esp_event_base_t base, int32_t event, void *event_data)
{
    if (base == IP_EVENT && event == IP_EVENT_STA_GOT_IP) xEventGroupSetBits(wifi_status, connected);
    if (base == WIFI_EVENT && event == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *failure = event_data;
        ESP_LOGI(TAG, "Wi-Fi disconnected, reason %u", (unsigned)failure->reason);
        xEventGroupClearBits(wifi_status, connected);
        xEventGroupSetBits(wifi_status, disconnected);
    }
}

static wifi_settings_t load_settings(void)
{
    wifi_settings_t settings = {0};
    nvs_handle_t handle;
    if (nvs_open("elnk", NVS_READONLY, &handle) == ESP_OK) {
        size_t size = sizeof(settings);
        if (nvs_get_blob(handle, "wifi_profiles", &settings, &size) != ESP_OK || size != sizeof(settings)) {
            memset(&settings, 0, sizeof(settings));
        }
        nvs_close(handle);
    }
    if (settings.preferred >= WIFI_PROFILE_COUNT) settings.preferred = WIFI_HOME;
    for (int i = 0; i < WIFI_PROFILE_COUNT; i++) {
        settings.profiles[i].ssid[32] = '\0';
        settings.profiles[i].password[64] = '\0';
    }
    return settings;
}

static esp_err_t save_settings(const wifi_settings_t *settings)
{
    nvs_handle_t handle;
    esp_err_t result = nvs_open("elnk", NVS_READWRITE, &handle);
    if (result != ESP_OK) return result;
    result = nvs_set_blob(handle, "wifi_profiles", settings, sizeof(*settings));
    if (result == ESP_OK) result = nvs_commit(handle);
    nvs_close(handle);
    return result;
}

esp_err_t wifi_save_profile(elnk_wifi_slot_t slot, const elnk_wifi_profile_t *profile)
{
    wifi_settings_t settings = load_settings();
    settings.profiles[slot] = *profile;
    settings.preferred = slot;
    return save_settings(&settings);
}

static esp_err_t init_wifi(void)
{
    if (initialized) return ESP_OK;
    esp_err_t result = esp_netif_init();
    if (result != ESP_OK) return result;
    result = esp_event_loop_create_default();
    if (result != ESP_OK) return result;
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    result = esp_wifi_init(&init);
    if (result != ESP_OK) return result;
    result = esp_wifi_set_storage(WIFI_STORAGE_RAM);
    if (result == ESP_OK) initialized = true;
    return result;
}

static esp_err_t start_wifi(void)
{
    esp_err_t result = esp_wifi_start();
    if (result == ESP_OK) started = true;
    return result;
}

void wifi_stop(void)
{
    if (started) {
        esp_wifi_stop();
        started = false;
    }
}

static esp_err_t try_network(const elnk_wifi_profile_t *profile, unsigned slot)
{
    esp_err_t result;
    if (profile) {
        wifi_config_t config = {0};
        memcpy(config.sta.ssid, profile->ssid, strlen(profile->ssid));
        memcpy(config.sta.password, profile->password, strlen(profile->password));
        result = esp_wifi_set_config(WIFI_IF_STA, &config);
        if (result != ESP_OK) return result;
    }
    xEventGroupClearBits(wifi_status, connected | disconnected);
    ESP_LOGI(TAG, "Wi-Fi trying profile %u", slot);
    result = esp_wifi_connect();
    if (result != ESP_OK) return result;
    EventBits_t status = xEventGroupWaitBits(wifi_status, connected | disconnected, pdTRUE, pdFALSE,
        pdMS_TO_TICKS(7000));
    if (status & connected) {
        ESP_LOGI(TAG, "Wi-Fi connected on profile %u", slot);
        return ESP_OK;
    }
    if (status & disconnected) return ESP_FAIL;
    result = esp_wifi_disconnect();
    if (result == ESP_OK) {
        xEventGroupWaitBits(wifi_status, disconnected, pdTRUE, pdFALSE, pdMS_TO_TICKS(300));
    }
    ESP_LOGW(TAG, "Wi-Fi profile %u did not get an address", slot);
    return ESP_ERR_TIMEOUT;
}

esp_err_t wifi_connect_saved(void)
{
    esp_err_t result = init_wifi();
    if (result != ESP_OK) return result;
    esp_netif_t *netif = esp_netif_create_default_wifi_sta();
    wifi_status = xEventGroupCreate();
    if (!netif || !wifi_status) return ESP_ERR_NO_MEM;
    if ((result = esp_wifi_set_mode(WIFI_MODE_STA)) != ESP_OK) return result;
    if ((result = esp_netif_set_hostname(netif, ELNK_HOST)) != ESP_OK) return result;
    if ((result = esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event, NULL)) != ESP_OK) return result;
    if ((result = esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, wifi_event, NULL)) != ESP_OK) {
        return result;
    }
    if ((result = start_wifi()) != ESP_OK) return result;

    wifi_settings_t settings = load_settings();
    unsigned configured = 0;
    const elnk_wifi_profile_t *only = NULL;
    unsigned only_slot = 0;
    for (unsigned offset = 0; offset < WIFI_PROFILE_COUNT; offset++) {
        unsigned slot = (settings.preferred + offset) % WIFI_PROFILE_COUNT;
        const elnk_wifi_profile_t *profile = settings.profiles[slot].ssid[0] ? &settings.profiles[slot] : &defaults[slot];
        if (!profile->ssid[0]) continue;
        configured++;
        only = profile;
        only_slot = slot;
        result = try_network(profile, slot + 1);
        if (result == ESP_OK) {
            if (settings.preferred != slot) {
                settings.preferred = slot;
                esp_err_t saved = save_settings(&settings);
                if (saved != ESP_OK) ESP_LOGW(TAG, "Wi-Fi preference: %s", esp_err_to_name(saved));
            }
            return ESP_OK;
        }
    }
    if (configured == 1) return try_network(only, only_slot + 1);
    if (configured == 0) {
        wifi_config_t legacy = {0};
        if (esp_wifi_get_config(WIFI_IF_STA, &legacy) == ESP_OK && legacy.sta.ssid[0]) {
            result = try_network(NULL, 0);
            if (result != ESP_OK) result = try_network(NULL, 0);
            return result;
        }
    }
    return ESP_ERR_NOT_FOUND;
}

esp_err_t wifi_start_setup(const char *password)
{
    wifi_stop();
    esp_err_t result = init_wifi();
    if (result != ESP_OK) return result;
    if (!esp_netif_create_default_wifi_ap()) return ESP_ERR_NO_MEM;
    wifi_config_t config = {
        .ap = { .ssid = ELNK_SETUP_SSID, .channel = 1, .max_connection = 1, .authmode = WIFI_AUTH_WPA2_PSK },
    };
    memcpy(config.ap.password, password, strlen(password));
    if ((result = esp_wifi_set_mode(WIFI_MODE_AP)) != ESP_OK) return result;
    if ((result = esp_wifi_set_config(WIFI_IF_AP, &config)) != ESP_OK) return result;
    return start_wifi();
}
