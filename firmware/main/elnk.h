#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#define ELNK_HOST "esp32elnk"
#define ELNK_PORT 8080
#define ELNK_URL "http://esp32elnk.local:8080"
#define ELNK_SETUP_HOST "192.168.4.1"
#define ELNK_SETUP_URL "http://" ELNK_SETUP_HOST
#define ELNK_SETUP_SSID "ELNK-SETUP"
#define ELNK_WIDTH 800
#define ELNK_HEIGHT 480
#define ELNK_PHOTO_HEIGHT 442
#define ELNK_CAPTION_WIDTH 532
#define ELNK_ROW_BYTES (ELNK_WIDTH / 2)
#define ELNK_PHOTO_BYTES (ELNK_ROW_BYTES * ELNK_PHOTO_HEIGHT)
#define ELNK_FRAME_BYTES (ELNK_ROW_BYTES * ELNK_HEIGHT)
#define ELNK_FOOTER_LENGTH 40
#define ELNK_WEATHER_ICON_SIZE 12
#define ELNK_ALBUM "/album"
#define ELNK_STAGE ELNK_ALBUM "/elnk.stage"
#define ELNK_USB_BLOCK 1024

typedef esp_err_t (*elnk_row_reader)(void *context, int y, uint8_t row[ELNK_ROW_BYTES]);

bool panel_available(void);
const char *panel_palette_json(void);
uint8_t panel_color_count(void);
esp_err_t panel_show(elnk_row_reader reader, void *context);

esp_err_t frame_mount(void);
bool frame_has_photo(void);
esp_err_t frame_show_photo(const char *footer);
esp_err_t frame_show_code(void);
esp_err_t frame_show_wifi_setup(const char *password);
esp_err_t frame_show_default(const char *footer);
esp_err_t frame_accept_stage(const char *footer);
esp_err_t frame_switch_photo(const char *footer);
bool frame_parse_crc(const char *text, uint32_t *checksum);
bool frame_valid_colors(const uint8_t *bytes, size_t count);
bool frame_valid_size(size_t count);

const char *weather_footer(void);
const uint16_t *weather_icon(void);
typedef struct {
    int32_t latitude_e5;
    int32_t longitude_e5;
    char name[48];
} weather_region_t;
const weather_region_t *weather_region(void);
esp_err_t weather_set_region(const char *name, double latitude, double longitude);
void weather_load(void);
bool weather_refresh(void);
bool weather_store(const char *date, int code, int low, int high);

esp_err_t web_start(bool display_available, bool storage_available);
typedef enum { WEB_RESTORE_PHOTO, WEB_PHOTO_SHOWN, WEB_SETUP_WIFI } elnk_web_result_t;
elnk_web_result_t web_run(void);
void web_stop(void);
bool usb_upload_if_requested(bool display_ready);

esp_err_t wifi_connect_saved(void);
esp_err_t wifi_start_setup(const char *password);
void wifi_stop(void);
bool wifi_setup_run(void);

typedef enum { WIFI_HOME, WIFI_WORK, WIFI_OTHER, WIFI_PROFILE_COUNT } elnk_wifi_slot_t;
typedef struct {
    char ssid[33];
    char password[65];
} elnk_wifi_profile_t;
esp_err_t wifi_save_profile(elnk_wifi_slot_t slot, const elnk_wifi_profile_t *profile);
