#include "elnk.h"
#include "sdkconfig.h"

#if CONFIG_ELNK_PANEL_BWR || CONFIG_ELNK_PANEL_STOCK
#define ELNK_TWO_PLANES 1
#define PANEL_PALETTE "[{\"id\":0,\"hex\":\"#211f1b\"},{\"id\":1,\"hex\":\"#f6f2e4\"},{\"id\":2,\"hex\":\"#af382f\"}]"
#define PANEL_COLORS 3
#elif CONFIG_ELNK_PANEL_BWRY
#define PANEL_PALETTE "[{\"id\":0,\"hex\":\"#211f1b\"},{\"id\":1,\"hex\":\"#f6f2e4\"},{\"id\":2,\"hex\":\"#b53629\"},{\"id\":3,\"hex\":\"#e0b33c\"}]"
#define PANEL_COLORS 4
#else
#define PANEL_PALETTE "[{\"id\":0,\"hex\":\"#211f1b\"},{\"id\":1,\"hex\":\"#f6f2e4\"},{\"id\":2,\"hex\":\"#b6382d\"},{\"id\":3,\"hex\":\"#e2b536\"},{\"id\":4,\"hex\":\"#35578e\"},{\"id\":5,\"hex\":\"#506947\"}]"
#define PANEL_COLORS 6
#endif

const char *panel_palette_json(void)
{
    return PANEL_PALETTE;
}

uint8_t panel_color_count(void)
{
    return PANEL_COLORS;
}

#if CONFIG_ELNK_PANEL_PREVIEW

bool panel_available(void) { return false; }
esp_err_t panel_show(elnk_row_reader reader, void *context) { return ESP_ERR_NOT_SUPPORTED; }

#else

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "elnk_panel";
static spi_device_handle_t spi;

typedef struct {
    uint8_t command;
    uint8_t length;
    uint8_t data[8];
} setting_t;

#if CONFIG_ELNK_PANEL_STOCK
// The original full refresh for this unit's saved panel selection uses the controller LUT.
static const setting_t pre_power[] = {
    {0x01, 4, {0x07,0x07,0x3f,0x3f}},
};
static const setting_t after_power[] = {
    {0x00, 1, {0x07}}, {0x61, 4, {0x03,0x20,0x01,0xe0}}, {0x15, 1, {0}},
    {0x50, 2, {0x01,0x07}}, {0x60, 1, {0x22}}, {0xe5, 1, {0x20}}, {0xe0, 1, {0x02}},
};
#elif CONFIG_ELNK_PANEL_BWR
static const setting_t pre_power[] = {
    {0x01, 4, {0x07,0x07,0x3f,0x3f}}, {0x06, 4, {0x17,0x17,0x28,0x17}},
};
static const setting_t after_power[] = {
    {0x00, 1, {0x0f}}, {0x61, 4, {0x03,0x20,0x01,0xe0}}, {0x15, 1, {0}},
    {0x50, 2, {0x11,0x07}}, {0x60, 1, {0x22}},
};
#elif CONFIG_ELNK_PANEL_BWRY
static const setting_t pre_power[] = {
    {0x00, 2, {0x0f,0x29}}, {0x06, 4, {0x0f,0x8b,0x93,0xa1}},
    {0x41, 1, {0}}, {0x50, 1, {0x37}}, {0x60, 2, {0x02,0x02}},
    {0x61, 4, {0x03,0x20,0x01,0xe0}}, {0x62, 8, {0x98,0x98,0x98,0x75,0xca,0xb2,0x98,0x7e}},
    {0x65, 4, {0}}, {0xe7, 1, {0x1c}}, {0xe3, 1, {0}}, {0xe9, 1, {1}}, {0x30, 1, {0x08}},
};
#else
static const setting_t pre_power[] = {
    {0xaa, 6, {0x49,0x55,0x20,0x08,0x09,0x18}}, {0x01, 1, {0x3f}},
    {0x00, 2, {0x5f,0x69}}, {0x03, 4, {0x00,0x54,0x00,0x44}},
    {0x05, 4, {0x40,0x1f,0x1f,0x2c}}, {0x06, 4, {0x6f,0x1f,0x17,0x49}},
    {0x08, 4, {0x6f,0x1f,0x1f,0x22}}, {0x30, 1, {0x03}}, {0x50, 1, {0x3f}},
    {0x60, 2, {0x02,0x00}}, {0x61, 4, {0x03,0x20,0x01,0xe0}},
    {0x84, 1, {0x01}}, {0xe3, 1, {0x2f}},
};
#endif

bool panel_available(void)
{
    return true;
}

static void delay_ms(unsigned ms)
{
    vTaskDelay(pdMS_TO_TICKS(ms) + 1);
}

static esp_err_t transfer(int data, const uint8_t *bytes, size_t count)
{
    gpio_set_level(CONFIG_ELNK_PANEL_DC, data);
    spi_transaction_t transaction = { .length = count * 8, .tx_buffer = bytes };
    return spi_device_polling_transmit(spi, &transaction);
}

static esp_err_t command(uint8_t code, const uint8_t *data, size_t count)
{
    gpio_set_level(CONFIG_ELNK_PANEL_CS, 0);
    esp_err_t result = transfer(0, &code, 1);
    if (result == ESP_OK && count) result = transfer(1, data, count);
    gpio_set_level(CONFIG_ELNK_PANEL_CS, 1);
    return result;
}

static esp_err_t wait_for_panel(unsigned timeout_ms, bool require_busy)
{
    int64_t start = esp_timer_get_time();
    int64_t until = start + (int64_t)timeout_ms * 1000;
    bool busy_seen = false;
    if (!require_busy) delay_ms(75);
    while (true) {
#if CONFIG_ELNK_PANEL_BWR
        ESP_RETURN_ON_ERROR(command(0x71, NULL, 0), TAG, "BUSY poll failed");
#endif
        if (gpio_get_level(CONFIG_ELNK_PANEL_BUSY) == 0) busy_seen = true;
        else if (!require_busy || busy_seen) return ESP_OK;
        int64_t now = esp_timer_get_time();
        if (now >= until) return ESP_ERR_TIMEOUT;
        if (require_busy && !busy_seen && now - start > 1500000) return ESP_ERR_INVALID_RESPONSE;
        delay_ms(25);
    }
}

static esp_err_t settings(const setting_t *sequence, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        ESP_RETURN_ON_ERROR(command(sequence[i].command, sequence[i].data, sequence[i].length),
            TAG, "panel configuration failed");
    }
    return ESP_OK;
}

static esp_err_t start_panel(void)
{
    gpio_set_level(CONFIG_ELNK_PANEL_RESET, 1);
    delay_ms(200);
    gpio_set_level(CONFIG_ELNK_PANEL_RESET, 0);
    delay_ms(4);
    gpio_set_level(CONFIG_ELNK_PANEL_RESET, 1);
    delay_ms(200);
#if CONFIG_ELNK_PANEL_SPECTRA6
    ESP_RETURN_ON_ERROR(wait_for_panel(2000, false), TAG, "panel did not leave reset");
#endif
    ESP_RETURN_ON_ERROR(settings(pre_power, sizeof(pre_power) / sizeof(pre_power[0])), TAG, "init");
    ESP_RETURN_ON_ERROR(command(0x04, NULL, 0), TAG, "power on");
    ESP_RETURN_ON_ERROR(wait_for_panel(4000, false), TAG, "power on timeout");
#if ELNK_TWO_PLANES
    ESP_RETURN_ON_ERROR(settings(after_power, sizeof(after_power) / sizeof(after_power[0])), TAG, "init after power");
#endif
    return ESP_OK;
}

static size_t pack_row(const uint8_t *source, uint8_t *packed, bool red_plane)
{
#if ELNK_TWO_PLANES
    for (unsigned x = 0; x < ELNK_WIDTH; x += 8) {
        uint8_t value = 0;
        for (unsigned bit = 0; bit < 8; bit++) {
            unsigned pixel = x + bit;
            uint8_t color = source[pixel / 2] >> ((pixel & 1) ? 0 : 4) & 0xf;
            bool ink = red_plane ? color == 2 : color == 0;
            value = (value << 1) | (red_plane ? ink : !ink);
        }
        packed[x / 8] = value;
    }
    return ELNK_WIDTH / 8;
#else
#if CONFIG_ELNK_PANEL_BWRY
    const uint8_t ink[] = {0, 1, 3, 2};
    for (unsigned x = 0; x < ELNK_ROW_BYTES; x += 2) {
        packed[x / 2] = ink[source[x] >> 4] << 6 | ink[source[x] & 0xf] << 4
            | ink[source[x + 1] >> 4] << 2 | ink[source[x + 1] & 0xf];
    }
    return ELNK_WIDTH / 4;
#else
    const uint8_t ink[] = {0, 1, 3, 2, 5, 6};
    for (unsigned x = 0; x < ELNK_ROW_BYTES; x++) {
        packed[x] = ink[source[x] >> 4] << 4 | ink[source[x] & 0xf];
    }
    return ELNK_ROW_BYTES;
#endif
#endif
}

static esp_err_t stream_plane(elnk_row_reader reader, void *context, bool red_plane)
{
    uint8_t source[ELNK_ROW_BYTES];
    uint8_t packed[ELNK_ROW_BYTES];
    const uint8_t code = red_plane ? 0x13 : 0x10;
    ESP_RETURN_ON_ERROR(transfer(0, &code, 1), TAG, "start frame");
    for (int y = 0; y < ELNK_HEIGHT; y++) {
#if CONFIG_ELNK_PANEL_STOCK
        // The stock panel scans rows from the bottom of the logical frame.
        const int frame_y = ELNK_HEIGHT - 1 - y;
#else
        const int frame_y = y;
#endif
        ESP_RETURN_ON_ERROR(reader(context, frame_y, source), TAG, "frame row");
        for (unsigned i = 0; i < ELNK_ROW_BYTES; i++) {
            if ((source[i] >> 4) >= PANEL_COLORS || (source[i] & 0xf) >= PANEL_COLORS) {
                return ESP_ERR_INVALID_ARG;
            }
        }
        size_t size = pack_row(source, packed, red_plane);
        ESP_RETURN_ON_ERROR(transfer(1, packed, size), TAG, "panel row transfer");
    }
    return ESP_OK;
}

static esp_err_t write_plane(elnk_row_reader reader, void *context, bool red_plane)
{
    // The original driver leaves CS asserted from the image command through the last row.
    gpio_set_level(CONFIG_ELNK_PANEL_CS, 0);
    esp_err_t result = stream_plane(reader, context, red_plane);
    gpio_set_level(CONFIG_ELNK_PANEL_CS, 1);
    return result;
}

static esp_err_t paint(elnk_row_reader reader, void *context)
{
    ESP_RETURN_ON_ERROR(start_panel(), TAG, "panel start");
    ESP_RETURN_ON_ERROR(write_plane(reader, context, false), TAG, "primary color");
#if ELNK_TWO_PLANES
    ESP_RETURN_ON_ERROR(write_plane(reader, context, true), TAG, "red plane");
    ESP_RETURN_ON_ERROR(command(0x12, NULL, 0), TAG, "display refresh");
#else
    const uint8_t zero = 0;
    ESP_RETURN_ON_ERROR(command(0x12, &zero, 1), TAG, "display refresh");
#endif
    int64_t started = esp_timer_get_time();
    esp_err_t result = wait_for_panel(70000, true);
    if (result == ESP_OK) ESP_LOGI(TAG, "Refresh completed in %lld ms", (esp_timer_get_time() - started) / 1000);
    return result;
}

esp_err_t panel_show(elnk_row_reader reader, void *context)
{
    const int pins[] = { CONFIG_ELNK_PANEL_SCK, CONFIG_ELNK_PANEL_MOSI, CONFIG_ELNK_PANEL_CS,
        CONFIG_ELNK_PANEL_DC, CONFIG_ELNK_PANEL_RESET, CONFIG_ELNK_PANEL_BUSY };
    uint64_t pin_mask = 0;
    for (size_t i = 0; i < sizeof(pins) / sizeof(pins[0]); i++) {
        if ((i < 5 ? !GPIO_IS_VALID_OUTPUT_GPIO(pins[i]) : !GPIO_IS_VALID_GPIO(pins[i])) ||
            (pin_mask & (UINT64_C(1) << pins[i])) || pins[i] == 34 || pins[i] == 35 || pins[i] == 39) {
            return ESP_ERR_INVALID_ARG;
        }
        pin_mask |= UINT64_C(1) << pins[i];
    }
    gpio_config_t output = {
        .pin_bit_mask = (UINT64_C(1) << CONFIG_ELNK_PANEL_DC) |
            (UINT64_C(1) << CONFIG_ELNK_PANEL_RESET) | (UINT64_C(1) << CONFIG_ELNK_PANEL_CS),
        .mode = GPIO_MODE_OUTPUT,
    };
    gpio_config_t input = { .pin_bit_mask = UINT64_C(1) << CONFIG_ELNK_PANEL_BUSY, .mode = GPIO_MODE_INPUT };
    gpio_set_level(CONFIG_ELNK_PANEL_CS, 1);
    ESP_RETURN_ON_ERROR(gpio_config(&output), TAG, "display output pins");
    ESP_RETURN_ON_ERROR(gpio_config(&input), TAG, "display BUSY pin");

    spi_bus_config_t bus = {
        .mosi_io_num = CONFIG_ELNK_PANEL_MOSI, .miso_io_num = -1, .sclk_io_num = CONFIG_ELNK_PANEL_SCK,
        .quadwp_io_num = -1, .quadhd_io_num = -1, .data4_io_num = -1, .data5_io_num = -1,
        .data6_io_num = -1, .data7_io_num = -1, .max_transfer_sz = ELNK_ROW_BYTES,
    };
    spi_device_interface_config_t device = {
        .clock_speed_hz = 4 * 1000 * 1000, .mode = 0, .spics_io_num = -1,
        .queue_size = 1, .flags = SPI_DEVICE_HALFDUPLEX,
    };
    ESP_RETURN_ON_ERROR(spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO), TAG, "display SPI bus");
    esp_err_t result = spi_bus_add_device(SPI2_HOST, &device, &spi);
    if (result == ESP_OK) {
        result = paint(reader, context);
        const uint8_t sleep_key = 0xa5;
#if CONFIG_ELNK_PANEL_STOCK
        const uint8_t border[] = {0xf5, 0x07};
        esp_err_t sleep = command(0x50, border, sizeof(border));
        if (sleep == ESP_OK) sleep = command(0x02, NULL, 0);
#elif CONFIG_ELNK_PANEL_BWR
        esp_err_t sleep = command(0x02, NULL, 0);
#else
        const uint8_t zero = 0;
        esp_err_t sleep = command(0x02, &zero, 1);
#endif
        if (sleep == ESP_OK) sleep = wait_for_panel(4000, false);
        if (sleep == ESP_OK) sleep = command(0x07, &sleep_key, 1);
        if (result == ESP_OK) result = sleep;
        spi_bus_remove_device(spi);
    }
    spi_bus_free(SPI2_HOST);
    return result;
}

#endif
