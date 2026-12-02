#include "elnk.h"

#include <stdio.h>
#include <string.h>
#include <time.h>
#include <math.h>
#include "nvs.h"
#include "sdkconfig.h"

static char footer[ELNK_FOOTER_LENGTH];
static const uint16_t *current_icon;
static weather_region_t region = {2956000, 10655000, "重庆"};

const char *weather_footer(void)
{
    return footer;
}

const uint16_t *weather_icon(void)
{
    return current_icon;
}

const weather_region_t *weather_region(void)
{
    return &region;
}

#if CONFIG_ELNK_WEATHER

#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_netif_sntp.h"
#include "freertos/FreeRTOS.h"

static const weather_region_t default_region = {2956000, 10655000, "重庆"};
static char saved_date[11];

static const struct {
    const char *label;
    uint16_t rows[ELNK_WEATHER_ICON_SIZE];
} icons[] = {
    { "SUN",   {0x060,0x060,0x406,0x2f4,0x108,0xe07,0xe07,0x108,0x2f4,0x406,0x060,0x060} },
    { "CLOUD", {0x000,0x0e0,0x110,0x208,0x60e,0x811,0x801,0x801,0x7fe,0x000,0x000,0x000} },
    { "FOG",   {0x000,0x1e0,0x210,0x40e,0x811,0x7fe,0x000,0x7fc,0x000,0x3fe,0x000,0x000} },
    { "RAIN",  {0x0e0,0x110,0x208,0x60e,0x811,0x801,0x7fe,0x000,0x224,0x448,0x224,0x448} },
    { "SNOW",  {0x060,0x1e8,0x264,0x932,0x4ac,0x261,0x864,0x56a,0x293,0x464,0x160,0x060} },
    { "STORM", {0x0e0,0x110,0x208,0x60e,0x811,0x7fe,0x030,0x060,0x0f0,0x020,0x040,0x080} },
};

typedef struct {
    char data[2048];
    size_t count;
} forecast_t;

static void format_footer(const char *raw)
{
    int month, day, low, high;
    char label[8];
    if (sscanf(raw, "%2d/%2d %7[A-Z] %d/%d C", &month, &day, label, &low, &high) != 5 ||
        month < 1 || month > 12 || day < 1 || day > 31 || low < -80 || high > 70 || low > high) return;
    for (size_t i = 0; i < sizeof(icons) / sizeof(icons[0]); i++) {
        if (strcmp(label, icons[i].label) == 0) {
            current_icon = icons[i].rows;
            snprintf(footer, sizeof(footer), "%02d/%02d  %d/%d C", month, day, low, high);
            return;
        }
    }
}

static uint64_t region_key(void)
{
    return ((uint64_t)(uint32_t)region.latitude_e5 << 32) | (uint32_t)region.longitude_e5;
}

void weather_load(void)
{
    nvs_handle_t handle;
    if (nvs_open("elnk", NVS_READONLY, &handle) != ESP_OK) return;
    weather_region_t stored;
    size_t length = sizeof(stored);
    if (nvs_get_blob(handle, "weather_region", &stored, &length) == ESP_OK && length == sizeof(stored) &&
        stored.name[0] && memchr(stored.name, '\0', sizeof(stored.name)) &&
        stored.latitude_e5 >= -9000000 && stored.latitude_e5 <= 9000000 &&
        stored.longitude_e5 >= -18000000 && stored.longitude_e5 <= 18000000) region = stored;
    uint64_t saved_region = ((uint64_t)default_region.latitude_e5 << 32) | default_region.longitude_e5;
    nvs_get_u64(handle, "weather_geo", &saved_region);
    if (saved_region == region_key()) {
        char raw[ELNK_FOOTER_LENGTH] = {0};
        length = sizeof(raw);
        if (nvs_get_str(handle, "weather", raw, &length) == ESP_OK) format_footer(raw);
        length = sizeof(saved_date);
        nvs_get_str(handle, "weather_date", saved_date, &length);
    }
    nvs_close(handle);
}

esp_err_t weather_set_region(const char *name, double latitude, double longitude)
{
    size_t length = strlen(name);
    if (!length || length >= sizeof(region.name) ||
        !isfinite(latitude) || fabs(latitude) > 90 ||
        !isfinite(longitude) || fabs(longitude) > 180) return ESP_ERR_INVALID_ARG;
    for (size_t i = 0; i < length; i++) {
        if ((unsigned char)name[i] < 32) return ESP_ERR_INVALID_ARG;
    }
    weather_region_t updated = {
        .latitude_e5 = lround(latitude * 100000), .longitude_e5 = lround(longitude * 100000),
    };
    memcpy(updated.name, name, length);
    if (memcmp(&updated, &region, sizeof(region)) == 0) return ESP_OK;

    nvs_handle_t handle;
    esp_err_t result = nvs_open("elnk", NVS_READWRITE, &handle);
    if (result != ESP_OK) return result;
    result = nvs_set_blob(handle, "weather_region", &updated, sizeof(updated));
    if (result == ESP_OK) result = nvs_commit(handle);
    nvs_close(handle);
    if (result != ESP_OK) return result;
    uint64_t previous = region_key();
    region = updated;
    if (region_key() != previous) {
        saved_date[0] = '\0';
        footer[0] = '\0';
        current_icon = NULL;
    }
    return ESP_OK;
}

static esp_err_t http_data(esp_http_client_event_t *event)
{
    if (event->event_id != HTTP_EVENT_ON_DATA || event->data_len <= 0) return ESP_OK;
    forecast_t *forecast = event->user_data;
    if ((size_t)event->data_len >= sizeof(forecast->data) - forecast->count) return ESP_ERR_INVALID_SIZE;
    memcpy(forecast->data + forecast->count, event->data, event->data_len);
    forecast->count += event->data_len;
    return ESP_OK;
}

static bool clock_ready(void)
{
    if (time(NULL) > 1700000000) return true;
    esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG("ntp.aliyun.com");
    if (esp_netif_sntp_init(&config) != ESP_OK) return false;
    esp_netif_sntp_sync_wait(pdMS_TO_TICKS(3500));
    esp_netif_sntp_deinit();
    return time(NULL) > 1700000000;
}

static const char *description(int code)
{
    if (code == 0) return "SUN";
    if (code <= 3) return "CLOUD";
    if (code <= 48) return "FOG";
    if ((code >= 71 && code <= 77) || (code >= 85 && code <= 86)) return "SNOW";
    if (code >= 95) return "STORM";
    return "RAIN";
}

bool weather_store(const char *date, int code, int low, int high)
{
    int year, month, day;
    if (strlen(date) != 10 || strspn(date, "0123456789-") != 10 ||
        sscanf(date, "%4d-%2d-%2d", &year, &month, &day) != 3 ||
        year < 2024 || month < 1 || month > 12 || day < 1 || day > 31 ||
        low < -80 || high > 70 || low > high || code < 0 || code > 99) return false;

    char raw[ELNK_FOOTER_LENGTH];
    char previous[sizeof(footer)];
    snprintf(raw, sizeof(raw), "%02d/%02d  %s  %d/%d C", month, day, description(code), low, high);
    memcpy(previous, footer, sizeof(footer));
    const uint16_t *previous_icon = current_icon;
    format_footer(raw);
    memcpy(saved_date, date, sizeof(saved_date));
    nvs_handle_t handle;
    if (nvs_open("elnk", NVS_READWRITE, &handle) == ESP_OK) {
        if (nvs_set_str(handle, "weather", raw) == ESP_OK &&
            nvs_set_str(handle, "weather_date", date) == ESP_OK &&
            nvs_set_u64(handle, "weather_geo", region_key()) == ESP_OK) {
            nvs_commit(handle);
        }
        nvs_close(handle);
    }
    return strcmp(previous, footer) != 0 || previous_icon != current_icon;
}

static cJSON *first(cJSON *object, const char *name)
{
    return cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(object, name), 0);
}

bool weather_refresh(void)
{
    if (!clock_ready()) return false;
    time_t now = time(NULL);
    struct tm current;
    localtime_r(&now, &current);
    char date[sizeof(saved_date)];
    if (strftime(date, sizeof(date), "%Y-%m-%d", &current) != 10 ||
        (footer[0] && strcmp(date, saved_date) == 0)) return false;

    forecast_t forecast = {0};
    char forecast_url[220];
    snprintf(forecast_url, sizeof(forecast_url),
        "https://api.open-meteo.com/v1/forecast?latitude=%.5f&longitude=%.5f&"
        "daily=weather_code,temperature_2m_min,temperature_2m_max&timezone=Asia%%2FShanghai&forecast_days=1",
        region.latitude_e5 / 100000.0, region.longitude_e5 / 100000.0);
    esp_http_client_config_t config = {
        .url = forecast_url, .timeout_ms = 4500, .event_handler = http_data,
        .user_data = &forecast, .crt_bundle_attach = esp_crt_bundle_attach, .disable_auto_redirect = true,
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client) return false;
    esp_err_t result = esp_http_client_perform(client);
    int http_status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);
    if (result != ESP_OK || http_status != 200) return false;

    cJSON *root = cJSON_ParseWithLength(forecast.data, forecast.count + 1);
    if (!root) return false;
    cJSON *daily = cJSON_GetObjectItemCaseSensitive(root, "daily");
    cJSON *when = first(daily, "time");
    cJSON *low = first(daily, "temperature_2m_min");
    cJSON *high = first(daily, "temperature_2m_max");
    cJSON *code = first(daily, "weather_code");
    bool changed = false;
    if (cJSON_IsString(when) && strcmp(when->valuestring, date) == 0 && cJSON_IsNumber(low) &&
        cJSON_IsNumber(high) && cJSON_IsNumber(code) && low->valuedouble >= -80 &&
        high->valuedouble <= 70 && low->valuedouble <= high->valuedouble && code->valueint >= 0 &&
        code->valueint <= 99) {
        changed = weather_store(date, code->valueint, lround(low->valuedouble), lround(high->valuedouble));
    }
    cJSON_Delete(root);
    return changed;
}

#else

void weather_load(void) {}
bool weather_refresh(void) { return false; }
bool weather_store(const char *date, int code, int low, int high) { return false; }
esp_err_t weather_set_region(const char *name, double latitude, double longitude) { return ESP_ERR_NOT_SUPPORTED; }

#endif
