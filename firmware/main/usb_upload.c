#include "elnk.h"

#include <stdio.h>
#include <string.h>
#include "driver/uart.h"
#include "esp_rom_crc.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define USB_UART UART_NUM_0
#define USB_PREFIX "ELNK/1 "

static void reply(const char *message)
{
    printf(USB_PREFIX "%s\n", message);
    fflush(stdout);
}

static bool read_exact(uint8_t *data, size_t length, TickType_t until)
{
    size_t received = 0;
    while (received < length) {
        TickType_t now = xTaskGetTickCount();
        if ((int32_t)(until - now) <= 0) return false;
        int count = uart_read_bytes(USB_UART, data + received, length - received, until - now);
        if (count <= 0) return false;
        received += count;
    }
    return true;
}

static bool read_line(char *line, size_t length, unsigned timeout_ms)
{
    TickType_t until = xTaskGetTickCount() + pdMS_TO_TICKS(timeout_ms);
    size_t used = 0;
    while (used < length - 1) {
        uint8_t byte;
        if (!read_exact(&byte, 1, until)) return false;
        if (byte == '\n') {
            line[used] = '\0';
            return true;
        }
        if (byte != '\r') line[used++] = byte;
    }
    return false;
}

static bool receive_frame(FILE *file, size_t frame_size, uint32_t expected)
{
    uint8_t block[ELNK_USB_BLOCK];
    uint32_t checksum = 0;
    TickType_t until = xTaskGetTickCount() + pdMS_TO_TICKS(60000);
    for (size_t remaining = frame_size; remaining; ) {
        size_t size = remaining < sizeof(block) ? remaining : sizeof(block);
        if (!read_exact(block, size, until) || !frame_valid_colors(block, size) ||
            fwrite(block, 1, size, file) != size) {
            return false;
        }
        checksum = esp_rom_crc32_le(checksum, block, size);
        remaining -= size;
        if (remaining) reply("NEXT");
    }
    return checksum == expected;
}

static bool read_frame_header(bool full, uint32_t *expected)
{
    char line[64];
    if (!read_line(line, sizeof(line), 12000)) return false;
    if (full && strncmp(line, "WEATHER ", 8) == 0) {
        char date[11];
        int code, low, high;
        if (sscanf(line + 8, "%10s %d %d %d", date, &code, &low, &high) != 4) return false;
        weather_store(date, code, low, high);
        if (!read_line(line, sizeof(line), 12000)) return false;
    }
    return strncmp(line, "FRAME ", 6) == 0 && frame_parse_crc(line + 6, expected);
}

static void upload(bool display_ready, bool full)
{
    if (!display_ready) {
        reply("ERROR display unavailable");
        return;
    }
    if (full) {
        printf(USB_PREFIX "READY2 %d %d %d %d %d %s\n", ELNK_WIDTH, ELNK_PHOTO_HEIGHT,
            ELNK_HEIGHT, ELNK_CAPTION_WIDTH, ELNK_USB_BLOCK, panel_palette_json());
    } else {
        printf(USB_PREFIX "READY %d %d %d %s\n", ELNK_WIDTH, ELNK_PHOTO_HEIGHT,
            ELNK_USB_BLOCK, panel_palette_json());
    }
    fflush(stdout);

    uint32_t expected;
    if (!read_frame_header(full, &expected)) {
        reply("ERROR frame header");
        return;
    }
    FILE *file = fopen(ELNK_STAGE, "wb");
    if (!file) {
        reply("ERROR album unavailable");
        return;
    }

    reply("NEXT");
    bool saved = receive_frame(file, full ? ELNK_FRAME_BYTES : ELNK_PHOTO_BYTES, expected);
    if (fclose(file) != 0) saved = false;
    if (!saved) {
        remove(ELNK_STAGE);
        reply("ERROR frame invalid or incomplete");
        return;
    }
    reply("DRAWING");
    if (frame_accept_stage(weather_footer()) == ESP_OK) reply("SHOWN");
    else reply("ERROR panel or album");
}

bool usb_upload_if_requested(bool display_ready)
{
    if (uart_driver_install(USB_UART, ELNK_USB_BLOCK * 2, 0, 0, NULL, 0) != ESP_OK) return false;
    reply("USB");
    char hello[20];
    bool received = read_line(hello, sizeof(hello), 1600);
    bool full = received && strcmp(hello, "ELNKUSB2") == 0;
    bool selected = full || (received && strcmp(hello, "ELNKUSB1") == 0);
    if (selected) upload(display_ready, full);
    uart_wait_tx_done(USB_UART, pdMS_TO_TICKS(150));
    uart_driver_delete(USB_UART);
    return selected;
}
