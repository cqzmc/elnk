#include "elnk.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include "esp_littlefs.h"
#include "nvs.h"

static const char *const slots[] = { ELNK_ALBUM "/elnk-a", ELNK_ALBUM "/elnk-b" };
static int active_slot = -1;

bool frame_parse_crc(const char *text, uint32_t *checksum)
{
    if (strlen(text) != 8) return false;
    *checksum = 0;
    for (int i = 0; i < 8; i++) {
        unsigned value;
        if (text[i] >= '0' && text[i] <= '9') value = text[i] - '0';
        else if (text[i] >= 'a' && text[i] <= 'f') value = text[i] - 'a' + 10;
        else return false;
        *checksum = (*checksum << 4) | value;
    }
    return true;
}

bool frame_valid_colors(const uint8_t *bytes, size_t count)
{
    uint8_t limit = panel_color_count();
    for (size_t i = 0; i < count; i++) {
        if ((bytes[i] >> 4) >= limit || (bytes[i] & 0xf) >= limit) return false;
    }
    return true;
}

bool frame_valid_size(size_t count)
{
    return count == ELNK_PHOTO_BYTES || count == ELNK_FRAME_BYTES;
}

// Verified with OpenCV QRCodeDetector. Encodes ELNK_URL, including the quiet zone.
static const uint32_t qr[] = {
    0, 0, 0, 0, 0, 0,
    0x7f279fc0, 0x411f9040, 0x5d759740, 0x5d391740, 0x5d13d740,
    0x4121d040, 0x7f555fc0, 0x00770000, 0x77def100, 0x1eda5040,
    0x332759c0, 0x1c0b6880, 0x7b82dac0, 0x04425240, 0x5b355dc0,
    0x285bd280, 0x7deafe00, 0x0040c7c0, 0x7f54d4c0, 0x414a4640,
    0x5d437c00, 0x5d212d00, 0x5d77ee40, 0x416ae680, 0x7f7bc8c0,
    0, 0, 0, 0, 0, 0,
};
#define QR_SIZE 37

// Narrow bitmap glyphs for the on-device URL and the weather line.
static const uint8_t digits[][7] = {
    {14,17,19,21,25,17,14}, {4,12,4,4,4,4,14}, {14,17,1,2,4,8,31},
    {30,1,1,14,1,1,30}, {2,6,10,18,31,2,2}, {31,16,16,30,1,1,30},
    {6,8,16,30,17,17,14}, {31,1,2,4,8,8,8}, {14,17,17,14,17,17,14},
    {14,17,17,15,1,2,12},
};
static const uint8_t letters[][7] = {
    {14,17,17,31,17,17,17}, {30,17,17,30,17,17,30}, {14,17,16,16,16,17,14},
    {28,18,17,17,17,18,28}, {31,16,16,30,16,16,31}, {31,16,16,30,16,16,16},
    {14,17,16,23,17,17,15}, {17,17,17,31,17,17,17}, {14,4,4,4,4,4,14},
    {7,2,2,2,18,18,12}, {17,18,20,24,20,18,17}, {16,16,16,16,16,16,31},
    {17,27,21,21,17,17,17}, {17,25,21,19,17,17,17}, {14,17,17,17,17,17,14},
    {30,17,17,30,16,16,16}, {14,17,17,17,21,18,13}, {30,17,17,30,20,18,17},
    {15,16,16,14,1,1,30}, {31,4,4,4,4,4,4}, {17,17,17,17,17,17,14},
    {17,17,17,17,17,10,4}, {17,17,17,21,21,21,10}, {17,17,10,4,10,17,17},
    {17,17,10,4,4,4,4}, {31,1,2,4,8,16,31},
};

static uint8_t glyph_row(char c, int row)
{
    if (c >= '0' && c <= '9') return digits[c - '0'][row];
    c = toupper((unsigned char)c);
    if (c >= 'A' && c <= 'Z') return letters[c - 'A'][row];
    if (c == '/') return row == 0 ? 1 : row >= 5 ? 16 : 1 << row;
    if (c == ':') return row == 2 || row == 5 ? 4 : 0;
    if (c == '.') return row == 6 ? 4 : 0;
    if (c == '-') return row == 3 ? 14 : 0;
    return 0;
}

static void put_ink(uint8_t *row, int x, uint8_t ink)
{
    if (x >= 0 && x < ELNK_WIDTH) {
        unsigned shift = (x & 1) ? 0 : 4;
        row[x / 2] = (row[x / 2] & ~(0x0f << shift)) | (ink << shift);
    }
}

static void text_row(uint8_t *row, int y, const char *text, int x, int top, int scale)
{
    if (y < top || y >= top + 7 * scale) return;
    for (; *text; text++, x += 6 * scale) {
        uint8_t bits = glyph_row(*text, (y - top) / scale);
        for (int column = 0; column < 5; column++) {
            if (bits & (16 >> column)) {
                for (int i = 0; i < scale; i++) put_ink(row, x + column * scale + i, 0);
            }
        }
    }
}

static void center_row(uint8_t *row, int y, const char *text, int top, int scale)
{
    text_row(row, y, text, (ELNK_WIDTH - strlen(text) * 6 * scale) / 2, top, scale);
}

static void footer_row(uint8_t *row, int y, const char *footer)
{
    if (y == ELNK_PHOTO_HEIGHT + 2) {
        for (int x = 18; x < ELNK_WIDTH - 18; x++) put_ink(row, x, 0);
    }
    if (!*footer) footer = "WEATHER --";
    int text_x = ELNK_WIDTH - 18 - strlen(footer) * 12;
    text_row(row, y, footer, text_x, ELNK_HEIGHT - 25, 2);

    const uint16_t *icon = weather_icon();
    const int top = ELNK_PHOTO_HEIGHT + 7;
    if (!icon || y < top || y >= top + ELNK_WEATHER_ICON_SIZE * 2) return;
    int x = text_x - ELNK_WEATHER_ICON_SIZE * 2 - 13;
    uint16_t bits = icon[(y - top) / 2];
    uint8_t ink = panel_color_count() > 2 ? 2 : 0;
    for (int col = 0; col < ELNK_WEATHER_ICON_SIZE; col++) {
        if (bits & (1u << (ELNK_WEATHER_ICON_SIZE - 1 - col))) {
            put_ink(row, x + col * 2, ink);
            put_ink(row, x + col * 2 + 1, ink);
        }
    }
}

static esp_err_t code_row(void *context, int y, uint8_t row[ELNK_ROW_BYTES])
{
    memset(row, 0x11, ELNK_ROW_BYTES);
    const int scale = 8;
    const int x = (ELNK_WIDTH - QR_SIZE * scale) / 2;
    const int top = 79;
    if (y >= top && y < top + QR_SIZE * scale) {
        uint32_t bits = qr[(y - top) / scale];
        for (int column = 0; column < QR_SIZE; column++) {
            if (column >= QR_SIZE - 32 && bits & (UINT32_C(1) << (QR_SIZE - 1 - column))) {
                for (int i = 0; i < scale; i++) put_ink(row, x + column * scale + i, 0);
            }
        }
    }
    center_row(row, y, "PHOTO UPLOAD", 44, 4);
    center_row(row, y, ELNK_URL, 390, 3);
    return ESP_OK;
}

static esp_err_t default_row(void *context, int y, uint8_t row[ELNK_ROW_BYTES])
{
    memset(row, 0x11, ELNK_ROW_BYTES);
    center_row(row, y, "ELNK", 183, 7);
    center_row(row, y, "PRESS UPLOAD KEY", 255, 3);
    footer_row(row, y, context);
    return ESP_OK;
}

typedef struct {
    FILE *file;
    const char *footer;
    bool has_caption;
} photo_context_t;

static esp_err_t photo_row(void *context, int y, uint8_t row[ELNK_ROW_BYTES])
{
    photo_context_t *photo = context;
    bool footer = y >= ELNK_PHOTO_HEIGHT;
    if (!footer || photo->has_caption) {
        if (fseek(photo->file, y * ELNK_ROW_BYTES, SEEK_SET) != 0 ||
            fread(row, 1, ELNK_ROW_BYTES, photo->file) != ELNK_ROW_BYTES) return ESP_FAIL;
    }
    if (footer) {
        size_t caption_bytes = photo->has_caption ? ELNK_CAPTION_WIDTH / 2 : 0;
        memset(row + caption_bytes, 0x11, ELNK_ROW_BYTES - caption_bytes);
        footer_row(row, y, photo->footer);
    }
    return ESP_OK;
}

static size_t slot_size(int slot)
{
    struct stat info;
    if (slot < 0 || slot >= 2 || stat(slots[slot], &info) != 0 || !frame_valid_size(info.st_size)) return 0;
    return (size_t)info.st_size;
}

esp_err_t frame_mount(void)
{
    const esp_vfs_littlefs_conf_t config = {
        .base_path = ELNK_ALBUM,
        // The original partition retains the "spiffs" label but holds a LittleFS volume.
        .partition_label = "spiffs",
        .format_if_mount_failed = false,
        .grow_on_mount = false,
    };
    esp_err_t result = esp_vfs_littlefs_register(&config);
    if (result != ESP_OK) return result;

    remove(ELNK_STAGE);
    nvs_handle_t handle;
    uint8_t slot = 0xff;
    if (nvs_open("elnk", NVS_READONLY, &handle) == ESP_OK) {
        nvs_get_u8(handle, "photo_slot", &slot);
        nvs_close(handle);
    }
    if (slot_size(slot)) active_slot = slot;
    return ESP_OK;
}

bool frame_has_photo(void)
{
    return active_slot >= 0;
}

static esp_err_t show_path(const char *path, const char *footer)
{
    FILE *file = fopen(path, "rb");
    if (!file) return ESP_ERR_NOT_FOUND;
    long size = fseek(file, 0, SEEK_END) == 0 ? ftell(file) : -1;
    if (size < 0 || !frame_valid_size((size_t)size)) {
        fclose(file);
        return ESP_ERR_INVALID_SIZE;
    }
    photo_context_t context = { .file = file, .footer = footer, .has_caption = size == ELNK_FRAME_BYTES };
    esp_err_t result = panel_show(photo_row, &context);
    fclose(file);
    return result;
}

static esp_err_t activate(int slot)
{
    nvs_handle_t handle;
    esp_err_t result = nvs_open("elnk", NVS_READWRITE, &handle);
    if (result != ESP_OK) return result;
    result = nvs_set_u8(handle, "photo_slot", slot);
    if (result == ESP_OK) result = nvs_commit(handle);
    nvs_close(handle);
    if (result == ESP_OK) active_slot = slot;
    return result;
}

esp_err_t frame_show_photo(const char *footer)
{
    return active_slot < 0 ? frame_show_default(footer) : show_path(slots[active_slot], footer);
}

esp_err_t frame_show_code(void)
{
    return panel_show(code_row, NULL);
}

static esp_err_t wifi_setup_row(void *context, int y, uint8_t row[ELNK_ROW_BYTES])
{
    memset(row, 0x11, ELNK_ROW_BYTES);
    center_row(row, y, "WI-FI SETUP", 62, 6);
    center_row(row, y, "JOIN " ELNK_SETUP_SSID, 158, 4);
    center_row(row, y, "PASSWORD", 222, 3);
    center_row(row, y, context, 251, 5);
    center_row(row, y, "OPEN " ELNK_SETUP_URL, 345, 4);
    return ESP_OK;
}

esp_err_t frame_show_wifi_setup(const char *password)
{
    return panel_show(wifi_setup_row, (void *)password);
}

esp_err_t frame_show_default(const char *footer)
{
    return panel_show(default_row, (void *)footer);
}

esp_err_t frame_accept_stage(const char *footer)
{
    int slot = active_slot == 0 ? 1 : 0;
    remove(slots[slot]);
    if (rename(ELNK_STAGE, slots[slot]) != 0) return ESP_FAIL;
    esp_err_t result = show_path(slots[slot], footer);
    if (result == ESP_OK) result = activate(slot);
    if (result != ESP_OK) remove(slots[slot]);
    return result;
}

esp_err_t frame_switch_photo(const char *footer)
{
    if (active_slot < 0) return ESP_ERR_NOT_FOUND;
    int slot = 1 - active_slot;
    size_t size = slot_size(slot);
    if (!size || size != slot_size(active_slot)) return ESP_ERR_NOT_FOUND;
    esp_err_t result = show_path(slots[slot], footer);
    return result == ESP_OK ? activate(slot) : result;
}
