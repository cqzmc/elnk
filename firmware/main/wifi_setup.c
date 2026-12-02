#include "elnk.h"

#include <ctype.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "driver/gpio.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

static const char *TAG = "elnk_setup";
typedef enum { SETUP_WAITING, SETUP_SAVED, SETUP_CANCELED } setup_result_t;
static atomic_int setup_result;
static char token[17];

static bool header_is(httpd_req_t *request, const char *name, const char *expected)
{
    char value[64];
    return httpd_req_get_hdr_value_str(request, name, value, sizeof(value)) == ESP_OK &&
        strcmp(value, expected) == 0;
}

static esp_err_t send_page(httpd_req_t *request, const char *status, const char *body)
{
    httpd_resp_set_status(request, status);
    httpd_resp_set_type(request, "text/html; charset=utf-8");
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    httpd_resp_set_hdr(request, "Content-Security-Policy",
        "default-src 'none'; style-src 'unsafe-inline'; frame-ancestors 'none'; form-action 'self'");
    return httpd_resp_sendstr(request, body);
}

static esp_err_t get_setup(httpd_req_t *request)
{
    if (!header_is(request, "Host", ELNK_SETUP_HOST)) return httpd_resp_send_err(request, HTTPD_403_FORBIDDEN, NULL);
    char page[1800];
    snprintf(page, sizeof(page),
        "<!doctype html><html lang=zh-CN><meta charset=utf-8>"
        "<meta name=viewport content='width=device-width,initial-scale=1'>"
        "<title>相框 Wi-Fi 设置</title><style>body{margin:36px auto;padding:0 20px;max-width:440px;"
        "font:16px system-ui;color:#222;background:#faf9f6}label{display:block;margin:18px 0}"
        "input,select,button{display:block;box-sizing:border-box;width:100%%;margin-top:6px;"
        "font:inherit;padding:10px}button{background:#222;color:white;border:0}</style>"
        "<h1>相框 Wi-Fi 设置</h1><p>选择要更新的位置，填写新网络。相框会自动尝试连接已保存的 2.4 GHz Wi-Fi。</p>"
        "<form method=post action=/><input type=hidden name=token value='%s'>"
        "<label>保存位置<select name=slot><option value=0>家里</option><option value=1>公司</option>"
        "<option value=2>其他</option></select></label>"
        "<label>Wi-Fi 名称<input name=ssid required maxlength=32 autocapitalize=none spellcheck=false></label>"
        "<label>Wi-Fi 密码<input type=password name=password maxlength=64 autocomplete=new-password></label>"
        "<p>开放网络可以留空密码。</p><button>保存并连接</button>"
        "<button style='margin-top:8px' name=cancel value=1 formnovalidate>返回照片</button></form></html>", token);
    return send_page(request, "200 OK", page);
}

static unsigned hex_value(unsigned char c)
{
    return c <= '9' ? c - '0' : tolower(c) - 'a' + 10;
}

static bool decode_value(char *value)
{
    char *out = value;
    for (const char *in = value; *in; in++) {
        if (*in == '%') {
            if (!isxdigit((unsigned char)in[1]) || !isxdigit((unsigned char)in[2])) return false;
            unsigned decoded = 16 * hex_value(in[1]) + hex_value(in[2]);
            if (decoded == 0) return false;
            *out++ = (char)decoded;
            in += 2;
        } else {
            *out++ = *in == '+' ? ' ' : *in;
        }
    }
    *out = '\0';
    return true;
}

static bool read_field(const char *body, const char *name, char *value, size_t size)
{
    char encoded[3 * 64 + 1];
    if (httpd_query_key_value(body, name, encoded, sizeof(encoded)) != ESP_OK || !decode_value(encoded)) return false;
    size_t length = strlen(encoded);
    if (length >= size) return false;
    memcpy(value, encoded, length + 1);
    return true;
}

static esp_err_t post_setup(httpd_req_t *request)
{
    if (!header_is(request, "Host", ELNK_SETUP_HOST) || !header_is(request, "Origin", ELNK_SETUP_URL)) {
        return httpd_resp_send_err(request, HTTPD_403_FORBIDDEN, NULL);
    }
    if (atomic_load(&setup_result) != SETUP_WAITING) {
        return send_page(request, "409 Conflict", "<meta charset=utf-8>相框正在关闭配网页。");
    }
    char body[400];
    if (!request->content_len || request->content_len >= sizeof(body)) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, NULL);
    }
    size_t received = 0;
    while (received < request->content_len) {
        int bytes = httpd_req_recv(request, body + received, request->content_len - received);
        if (bytes <= 0) return ESP_FAIL;
        received += bytes;
    }
    if (memchr(body, '\0', received)) return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, NULL);
    body[received] = '\0';
    char submitted_token[sizeof(token)];
    if (!read_field(body, "token", submitted_token, sizeof(submitted_token)) || strcmp(submitted_token, token) != 0) {
        return httpd_resp_send_err(request, HTTPD_403_FORBIDDEN, NULL);
    }
    char cancel[2];
    if (read_field(body, "cancel", cancel, sizeof(cancel)) && strcmp(cancel, "1") == 0) {
        esp_err_t result = send_page(request, "200 OK", "<meta charset=utf-8><p>相框正在恢复照片。</p>");
        atomic_store(&setup_result, SETUP_CANCELED);
        return result;
    }

    char slot[2];
    elnk_wifi_profile_t profile = {0};
    if (!read_field(body, "slot", slot, sizeof(slot)) || slot[0] < '0' || slot[0] >= '0' + WIFI_PROFILE_COUNT ||
        !read_field(body, "ssid", profile.ssid, sizeof(profile.ssid)) || !profile.ssid[0] ||
        !read_field(body, "password", profile.password, sizeof(profile.password))) {
        return send_page(request, "400 Bad Request",
            "<meta charset=utf-8><p>请填写有效的 Wi-Fi 名称，最长 32 字节。</p><a href=/>返回设置</a>");
    }
    size_t length = strlen(profile.password);
    bool valid_hex = length == 64 && strspn(profile.password, "0123456789abcdefABCDEF") == length;
    if ((length > 0 && length < 8) || (length == 64 && !valid_hex)) {
        return send_page(request, "400 Bad Request",
            "<meta charset=utf-8><p>密码需为 8–63 字节或 64 位十六进制密钥。开放网络可以留空。</p><a href=/>返回设置</a>");
    }
    esp_err_t result = wifi_save_profile(slot[0] - '0', &profile);
    if (result != ESP_OK) {
        ESP_LOGW(TAG, "Save Wi-Fi: %s", esp_err_to_name(result));
        return send_page(request, "500 Internal Server Error", "<meta charset=utf-8><p>保存失败，请重试。</p><a href=/>返回设置</a>");
    }
    result = send_page(request, "200 OK",
        "<meta charset=utf-8><h1>网络已保存</h1><p>相框正在切换 Wi-Fi。手机也连上同一网络后，扫屏幕上的上传二维码。</p>");
    atomic_store(&setup_result, SETUP_SAVED);
    return result;
}

bool wifi_setup_run(void)
{
    char password[11] = {0};
    const char alphabet[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
    uint8_t bytes[sizeof(password) - 1];
    esp_fill_random(bytes, sizeof(bytes));
    for (size_t i = 0; i < sizeof(bytes); i++) password[i] = alphabet[bytes[i] % (sizeof(alphabet) - 1)];
    esp_err_t result = wifi_start_setup(password);
    if (result != ESP_OK) {
        ESP_LOGW(TAG, "Wi-Fi setup hotspot: %s", esp_err_to_name(result));
        return false;
    }
    snprintf(token, sizeof(token), "%08lx%08lx", (unsigned long)esp_random(), (unsigned long)esp_random());
    atomic_store(&setup_result, SETUP_WAITING);
    httpd_handle_t server;
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.max_open_sockets = 3;
    config.lru_purge_enable = true;
    config.recv_wait_timeout = 3;
    config.send_wait_timeout = 3;
    config.stack_size = 6144;
    result = httpd_start(&server, &config);
    if (result != ESP_OK) return false;
    const httpd_uri_t get = { .uri = "/", .method = HTTP_GET, .handler = get_setup };
    const httpd_uri_t post = { .uri = "/", .method = HTTP_POST, .handler = post_setup };
    result = httpd_register_uri_handler(server, &get);
    if (result == ESP_OK) result = httpd_register_uri_handler(server, &post);
    if (result == ESP_OK && panel_available()) result = frame_show_wifi_setup(password);
    if (result == ESP_OK) {
        ESP_LOGI(TAG, "Wi-Fi setup window opened");
        const TickType_t start = xTaskGetTickCount();
        bool released = false;
        while (atomic_load(&setup_result) == SETUP_WAITING && xTaskGetTickCount() - start < pdMS_TO_TICKS(180000)) {
            if (gpio_get_level(CONFIG_ELNK_WAKE_GPIO) != 0) released = true;
            else if (released) break;
            vTaskDelay(pdMS_TO_TICKS(100));
        }
        if (atomic_load(&setup_result) != SETUP_WAITING) vTaskDelay(pdMS_TO_TICKS(750));
    } else {
        ESP_LOGW(TAG, "Wi-Fi setup window: %s", esp_err_to_name(result));
    }
    httpd_stop(server);
    wifi_stop();
    return atomic_load(&setup_result) == SETUP_SAVED;
}
