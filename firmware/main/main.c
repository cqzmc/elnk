#include "elnk.h"

#include <stdlib.h>
#include <time.h>
#include "driver/gpio.h"
#include "driver/rtc_io.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_sleep.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

static const char *TAG = "elnk";
RTC_DATA_ATTR static bool waiting_for_release;

static unsigned next_morning(void)
{
    time_t now = time(NULL);
    if (now < 1700000000) return 24 * 60 * 60;
    struct tm next;
    localtime_r(&now, &next);
    next.tm_hour = 7;
    next.tm_min = 30;
    next.tm_sec = 0;
    time_t planned = mktime(&next);
    if (planned < now + 60) {
        next.tm_mday++;
        planned = mktime(&next);
    }
    return (unsigned)(planned - now);
}

static void sleep_frame(void)
{
    web_stop();
    wifi_stop();
    unsigned timer = next_morning();
    waiting_for_release = false;
    for (unsigned i = 0; i < 12 && gpio_get_level(CONFIG_ELNK_WAKE_GPIO) == 0; i++) {
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    if (gpio_get_level(CONFIG_ELNK_WAKE_GPIO) != 0) {
        esp_err_t result = esp_sleep_enable_ext0_wakeup(CONFIG_ELNK_WAKE_GPIO, 0);
        if (result != ESP_OK) ESP_LOGW(TAG, "Wake button: %s", esp_err_to_name(result));
    } else {
        waiting_for_release = true;
        timer = 15;
    }
    esp_sleep_enable_timer_wakeup((uint64_t)timer * 1000000);
    ESP_LOGI(TAG, "Deep sleep, timer %u seconds", timer);
    esp_deep_sleep_start();
}

static bool setup_key_held(void)
{
    const TickType_t start = xTaskGetTickCount();
    while (gpio_get_level(CONFIG_ELNK_WAKE_GPIO) == 0) {
        if (xTaskGetTickCount() - start >= pdMS_TO_TICKS(2000)) return true;
        vTaskDelay(pdMS_TO_TICKS(25));
    }
    return false;
}

static void restore_photo(void)
{
    if (!panel_available()) return;
    esp_err_t result = frame_show_photo(weather_footer());
    if (result != ESP_OK) ESP_LOGW(TAG, "Restore photo: %s", esp_err_to_name(result));
}

void app_main(void)
{
    setenv("TZ", "CST-8", 1);
    tzset();
    esp_sleep_wakeup_cause_t wake = esp_sleep_get_wakeup_cause();
    rtc_gpio_deinit(CONFIG_ELNK_WAKE_GPIO);
    gpio_config_t key = { .pin_bit_mask = UINT64_C(1) << CONFIG_ELNK_WAKE_GPIO, .mode = GPIO_MODE_INPUT };
    gpio_config(&key);
    if (wake == ESP_SLEEP_WAKEUP_TIMER && waiting_for_release) {
        sleep_frame();
        return;
    }
    const bool force_setup = wake != ESP_SLEEP_WAKEUP_TIMER && setup_key_held();

    esp_err_t initialized = nvs_flash_init();
    if (initialized != ESP_OK) {
        ESP_LOGE(TAG, "Existing NVS unavailable: %s", esp_err_to_name(initialized));
        sleep_frame();
        return;
    }
    esp_err_t mounted = frame_mount();
    if (mounted != ESP_OK) ESP_LOGW(TAG, "Existing photo partition: %s", esp_err_to_name(mounted));
    else ESP_LOGI(TAG, "Original LittleFS album mounted");
    weather_load();

    if (!force_setup && wake == ESP_SLEEP_WAKEUP_UNDEFINED &&
        usb_upload_if_requested(panel_available() && mounted == ESP_OK)) {
        sleep_frame();
        return;
    }

    if (wake == ESP_SLEEP_WAKEUP_TIMER) {
        bool changed = false;
#if CONFIG_ELNK_WEATHER
        if (wifi_connect_saved() == ESP_OK) changed = weather_refresh();
        wifi_stop();
#endif
        if (panel_available() && mounted == ESP_OK) {
            esp_err_t result = frame_switch_photo(weather_footer());
            if (result == ESP_ERR_NOT_FOUND && changed && frame_has_photo()) {
                result = frame_show_photo(weather_footer());
            }
            if (result != ESP_OK && result != ESP_ERR_NOT_FOUND) {
                ESP_LOGW(TAG, "Scheduled display: %s", esp_err_to_name(result));
            }
        }
    } else {
        bool setup = force_setup || wifi_connect_saved() != ESP_OK;
        if (!setup) {
            weather_refresh();
            esp_err_t result = web_start(panel_available(), mounted == ESP_OK);
            if (result == ESP_OK) {
                if (panel_available()) {
                    result = frame_show_code();
                    if (result != ESP_OK) ESP_LOGW(TAG, "QR display: %s", esp_err_to_name(result));
                }
                elnk_web_result_t outcome = web_run();
                web_stop();
                wifi_stop();
                setup = outcome == WEB_SETUP_WIFI;
                if (outcome == WEB_RESTORE_PHOTO) restore_photo();
            } else ESP_LOGW(TAG, "Could not open upload window: %s", esp_err_to_name(result));
        } else if (!force_setup) ESP_LOGI(TAG, "Saved Wi-Fi unavailable, opening setup");
        if (setup) {
            if (wifi_setup_run()) esp_restart();
            restore_photo();
        }
    }
    sleep_frame();
}
