#include "elnk.h"

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "driver/gpio.h"
#include "cJSON.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_rom_crc.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mdns.h"
#include "sdkconfig.h"

#define ELNK_HOST_HEADER ELNK_HOST ".local:8080"
static const char *TAG = "elnk_web";
static const uint32_t idle_ticks = pdMS_TO_TICKS(180000);
static const uint32_t maximum_ticks = pdMS_TO_TICKS(480000);

extern const char index_start[] asm("_binary_index_html_start");
extern const char css_start[] asm("_binary_style_css_start");
extern const char js_start[] asm("_binary_app_js_start");

typedef enum { READY, RECEIVING, QUEUED, DRAWING, SHOWN, ERROR, CLOSING, WEATHER, SETUP } phase_t;
static const char *const phase_name[] = {
    "ready", "receiving", "queued", "drawing", "shown", "error", "closing", "weather", "setup",
};
static atomic_int phase;
static atomic_bool forecast_pending;
static atomic_uint last_activity;
static httpd_handle_t server;
static bool mdns_started;
static bool display_ready;
static bool storage_ready;
static char session_token[17];

static bool header_is(httpd_req_t *request, const char *key, const char *expected)
{
    char value[80];
    return httpd_req_get_hdr_value_str(request, key, value, sizeof(value)) == ESP_OK &&
        strcmp(expected, value) == 0;
}

static esp_err_t response(httpd_req_t *request, const char *code, const char *type, const char *body)
{
    httpd_resp_set_status(request, code);
    httpd_resp_set_type(request, type);
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    httpd_resp_set_hdr(request, "X-Content-Type-Options", "nosniff");
    httpd_resp_set_hdr(request, "Content-Security-Policy",
        "default-src 'self'; img-src 'self' blob:; connect-src 'self' https://geocoding-api.open-meteo.com; "
        "base-uri 'none'; frame-ancestors 'none'; form-action 'self'");
    return httpd_resp_sendstr(request, body);
}

static esp_err_t error_response(httpd_req_t *request, const char *status, const char *kind)
{
    char body[64];
    snprintf(body, sizeof(body), "{\"error\":\"%s\"}", kind);
    response(request, status, "application/json", body);
    return ESP_FAIL;
}

static esp_err_t get_asset(httpd_req_t *request)
{
    if (!header_is(request, "Host", ELNK_HOST_HEADER)) return error_response(request, "421 Unknown Host", "host");
    const char *type = "text/html; charset=utf-8";
    const char *content = index_start;
    if (strcmp(request->uri, "/style.css") == 0) {
        type = "text/css; charset=utf-8";
        content = css_start;
    } else if (strcmp(request->uri, "/app.js") == 0) {
        type = "text/javascript; charset=utf-8";
        content = js_start;
    }
    return response(request, "200 OK", type, content);
}

static esp_err_t get_config(httpd_req_t *request)
{
    if (!header_is(request, "Host", ELNK_HOST_HEADER)) return error_response(request, "421 Unknown Host", "host");
    char body[900];
    char icon_json[ELNK_WEATHER_ICON_SIZE * 6 + 3] = "null";
    bool updating = atomic_load(&forecast_pending) || atomic_load(&phase) == WEATHER;
    const uint16_t *icon = updating ? NULL : weather_icon();
    if (icon) {
        size_t used = 0;
        for (int i = 0; i < ELNK_WEATHER_ICON_SIZE; i++) {
            used += snprintf(icon_json + used, sizeof(icon_json) - used,
                "%c%u", i ? ',' : '[', (unsigned)icon[i]);
        }
        snprintf(icon_json + used, sizeof(icon_json) - used, "]");
    }
    const weather_region_t *region = weather_region();
    char city[sizeof(region->name) * 6 + 8];
    cJSON *city_value = cJSON_CreateString(region->name);
    if (!city_value || !cJSON_PrintPreallocated(city_value, city, sizeof(city), false)) {
        cJSON_Delete(city_value);
        return error_response(request, "500 Internal Server Error", "region");
    }
    cJSON_Delete(city_value);
    bool ready = display_ready && storage_ready;
    snprintf(body, sizeof(body),
        "{\"width\":%d,\"height\":%d,\"photoHeight\":%d,\"captionWidth\":%d,\"colors\":%s,"
        "\"token\":\"%s\",\"footer\":\"%s\",\"weatherIcon\":%s,\"weatherUpdating\":%s,\"displayAvailable\":%s,"
        "\"region\":{\"name\":%s,\"latitude\":%.5f,\"longitude\":%.5f}}",
        ELNK_WIDTH, ELNK_HEIGHT, ELNK_PHOTO_HEIGHT, ELNK_CAPTION_WIDTH, panel_palette_json(),
        session_token, updating ? "" : weather_footer(), icon_json, updating ? "true" : "false",
        ready ? "true" : "false", city,
        region->latitude_e5 / 100000.0, region->longitude_e5 / 100000.0);
    atomic_store(&last_activity, xTaskGetTickCount());
    return response(request, "200 OK", "application/json", body);
}

static esp_err_t get_status(httpd_req_t *request)
{
    if (!header_is(request, "Host", ELNK_HOST_HEADER)) return error_response(request, "421 Unknown Host", "host");
    char body[48];
    snprintf(body, sizeof(body), "{\"state\":\"%s\"}", phase_name[atomic_load(&phase)]);
    return response(request, "200 OK", "application/json", body);
}

static bool expected_crc(httpd_req_t *request, uint32_t *checksum)
{
    char text[9];
    return httpd_req_get_hdr_value_str(request, "X-Frame-CRC32", text, sizeof(text)) == ESP_OK &&
        frame_parse_crc(text, checksum);
}

static bool own_session(httpd_req_t *request)
{
    return header_is(request, "Host", ELNK_HOST_HEADER) && header_is(request, "Origin", ELNK_URL) &&
        header_is(request, "X-Session-Token", session_token);
}

static esp_err_t post_window(httpd_req_t *request)
{
    if (!own_session(request)) return error_response(request, "403 Forbidden", "session");
    phase_t next;
    if (header_is(request, "X-Frame-Action", "photo")) next = CLOSING;
    else if (header_is(request, "X-Frame-Action", "wifi")) next = SETUP;
    else return error_response(request, "400 Bad Request", "action");

    int previous = atomic_load(&phase);
    if (request->content_len || (previous != READY && previous != ERROR) ||
        !atomic_compare_exchange_strong(&phase, &previous, next)) {
        return error_response(request, "409 Conflict", "busy");
    }
    return response(request, "202 Accepted", "application/json", "{\"accepted\":true}");
}

static esp_err_t post_region(httpd_req_t *request)
{
    if (!own_session(request)) return error_response(request, "403 Forbidden", "session");
    char body[256];
    if (request->content_len <= 0 || request->content_len >= sizeof(body) ||
        !header_is(request, "Content-Type", "application/json")) {
        return error_response(request, "400 Bad Request", "region");
    }
    size_t received = 0;
    while (received < request->content_len) {
        int count = httpd_req_recv(request, body + received, request->content_len - received);
        if (count <= 0) return error_response(request, "400 Bad Request", "region");
        received += count;
    }
    body[received] = '\0';
    cJSON *json = cJSON_ParseWithLength(body, received + 1);
    const cJSON *name = cJSON_GetObjectItemCaseSensitive(json, "name");
    const cJSON *latitude = cJSON_GetObjectItemCaseSensitive(json, "latitude");
    const cJSON *longitude = cJSON_GetObjectItemCaseSensitive(json, "longitude");
    if (!cJSON_IsString(name) || !cJSON_IsNumber(latitude) || !cJSON_IsNumber(longitude)) {
        cJSON_Delete(json);
        return error_response(request, "400 Bad Request", "region");
    }
    int previous = READY;
    if (!atomic_compare_exchange_strong(&phase, &previous, RECEIVING)) {
        cJSON_Delete(json);
        return error_response(request, "409 Conflict", "busy");
    }
    esp_err_t result = weather_set_region(name->valuestring, latitude->valuedouble, longitude->valuedouble);
    cJSON_Delete(json);
    if (result == ESP_OK) atomic_store(&forecast_pending, true);
    atomic_store(&last_activity, xTaskGetTickCount());
    atomic_store(&phase, READY);
    if (result == ESP_ERR_INVALID_ARG) return error_response(request, "400 Bad Request", "region");
    if (result != ESP_OK) return error_response(request, "503 Unavailable", "weather");
    return get_config(request);
}

static esp_err_t post_frame(httpd_req_t *request)
{
    uint32_t checksum;
    if (!own_session(request)) {
        return error_response(request, "403 Forbidden", "session");
    }
    if (!display_ready || !storage_ready) return error_response(request, "503 Unavailable", "preview_only");
    size_t frame_size = request->content_len;
    if (!frame_valid_size(frame_size) ||
        !header_is(request, "Content-Type", "application/octet-stream") || !expected_crc(request, &checksum)) {
        return error_response(request, "400 Bad Request", "frame_format");
    }
    int previous = READY;
    if (!atomic_compare_exchange_strong(&phase, &previous, RECEIVING)) {
        previous = ERROR;
        if (!atomic_compare_exchange_strong(&phase, &previous, RECEIVING)) {
            return error_response(request, "409 Conflict", "busy");
        }
    }

    FILE *file = fopen(ELNK_STAGE, "wb");
    size_t received = 0;
    uint8_t buffer[768];
    uint32_t actual = 0;
    bool ok = file != NULL;
    TickType_t start = xTaskGetTickCount();
    while (ok && received < frame_size && xTaskGetTickCount() - start < pdMS_TO_TICKS(20000)) {
        size_t left = frame_size - received;
        int count = httpd_req_recv(request, (char *)buffer, left < sizeof(buffer) ? left : sizeof(buffer));
        if (count <= 0 || !frame_valid_colors(buffer, count) || fwrite(buffer, 1, count, file) != (size_t)count) {
            ok = false;
            break;
        }
        actual = esp_rom_crc32_le(actual, buffer, count);
        received += count;
    }
    if (file && fclose(file) != 0) ok = false;
    atomic_store(&last_activity, xTaskGetTickCount());
    if (!ok || received != frame_size || actual != checksum) {
        remove(ELNK_STAGE);
        atomic_store(&phase, READY);
        return error_response(request, "400 Bad Request", "payload");
    }
    atomic_store(&phase, QUEUED);
    return response(request, "202 Accepted", "application/json", "{\"state\":\"queued\"}");
}

esp_err_t web_start(bool display_available, bool storage_available)
{
    display_ready = display_available;
    storage_ready = storage_available;
    snprintf(session_token, sizeof(session_token), "%08lx%08lx", (unsigned long)esp_random(),
        (unsigned long)esp_random());
    atomic_store(&phase, READY);
    atomic_store(&forecast_pending, false);
    atomic_store(&last_activity, xTaskGetTickCount());

    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = ELNK_PORT;
    config.max_open_sockets = 4;
    config.lru_purge_enable = true;
    config.recv_wait_timeout = 3;
    config.send_wait_timeout = 3;
    config.stack_size = 6144;
    esp_err_t result = httpd_start(&server, &config);
    if (result != ESP_OK) return result;

    const httpd_uri_t routes[] = {
        { .uri = "/", .method = HTTP_GET, .handler = get_asset },
        { .uri = "/style.css", .method = HTTP_GET, .handler = get_asset },
        { .uri = "/app.js", .method = HTTP_GET, .handler = get_asset },
        { .uri = "/api/config", .method = HTTP_GET, .handler = get_config },
        { .uri = "/api/status", .method = HTTP_GET, .handler = get_status },
        { .uri = "/api/region", .method = HTTP_POST, .handler = post_region },
        { .uri = "/api/frame", .method = HTTP_POST, .handler = post_frame },
        { .uri = "/api/window", .method = HTTP_POST, .handler = post_window },
    };
    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); i++) {
        result = httpd_register_uri_handler(server, &routes[i]);
        if (result != ESP_OK) goto failed;
    }
    result = mdns_init();
    if (result != ESP_OK) goto failed;
    mdns_started = true;
    result = mdns_hostname_set(ELNK_HOST);
    if (result != ESP_OK) goto failed;
    result = mdns_service_add("elnk", "_http", "_tcp", ELNK_PORT, NULL, 0);
    if (result != ESP_OK) goto failed;
    ESP_LOGI(TAG, "Upload window opened at %s", ELNK_URL);
    return ESP_OK;

failed:
    web_stop();
    return result;
}

elnk_web_result_t web_run(void)
{
    TickType_t start = xTaskGetTickCount();
    TickType_t shown_at = 0;
    bool released = false;
    while (true) {
        TickType_t now = xTaskGetTickCount();
        int state = atomic_load(&phase);
        if (state == SETUP || state == CLOSING) {
            // Give the browser time to receive the response before stopping the radio.
            vTaskDelay(pdMS_TO_TICKS(750));
            return state == SETUP ? WEB_SETUP_WIFI : WEB_RESTORE_PHOTO;
        }
        if (gpio_get_level(CONFIG_ELNK_WAKE_GPIO) != 0) released = true;
        else if (released && (state == READY || state == ERROR || state == SHOWN)) {
            if (atomic_compare_exchange_strong(&phase, &state, CLOSING)) {
                return state == SHOWN ? WEB_PHOTO_SHOWN : WEB_RESTORE_PHOTO;
            }
        }
        if (state == READY && atomic_load(&forecast_pending)) {
            if (atomic_compare_exchange_strong(&phase, &state, WEATHER)) {
                atomic_store(&forecast_pending, false);
                weather_refresh();
                atomic_store(&last_activity, xTaskGetTickCount());
                atomic_store(&phase, READY);
            }
        } else if (state == QUEUED) {
            atomic_store(&phase, DRAWING);
            esp_err_t result = frame_accept_stage(weather_footer());
            shown_at = xTaskGetTickCount();
            atomic_store(&last_activity, shown_at);
            atomic_store(&phase, result == ESP_OK ? SHOWN : ERROR);
            if (result != ESP_OK) ESP_LOGW(TAG, "Frame display failed: %s", esp_err_to_name(result));
        } else if (state == SHOWN && now - shown_at >= pdMS_TO_TICKS(6500)) {
            return WEB_PHOTO_SHOWN;
        } else if (state != RECEIVING && (now - atomic_load(&last_activity) >= idle_ticks ||
            now - start >= maximum_ticks)) {
            if (atomic_compare_exchange_strong(&phase, &state, CLOSING)) {
                return state == SHOWN ? WEB_PHOTO_SHOWN : WEB_RESTORE_PHOTO;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(80));
    }
}

void web_stop(void)
{
    if (mdns_started) {
        mdns_free();
        mdns_started = false;
    }
    if (server) {
        httpd_stop(server);
        server = NULL;
    }
}
