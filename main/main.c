#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdbool.h>
#include <stdlib.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "driver/i2s_std.h"
#include "driver/i2c_master.h"
#include "driver/gpio.h"

#include "esp_log.h"
#include "esp_timer.h"

#define SAMPLE_RATE       16000
#define BUFFER_SIZE       256

// I2S amplifier pins
#define I2S_BCLK          GPIO_NUM_15
#define I2S_WS            GPIO_NUM_16
#define I2S_DOUT          GPIO_NUM_17

// OLED pins
#define OLED_SDA          GPIO_NUM_8
#define OLED_SCL          GPIO_NUM_9
#define OLED_ADDRESS      0x3C

// Button pins
#define BUTTON_PLAY       GPIO_NUM_4
#define BUTTON_PREVIOUS   GPIO_NUM_5
#define BUTTON_NEXT       GPIO_NUM_6

#define OLED_WIDTH        128
#define OLED_HEIGHT       64

#define SEEK_SECONDS      10
#define DEBOUNCE_US       30000

static const char *TAG = "AUDIO_PLAYER";

static i2s_chan_handle_t tx_handle = NULL;

static i2c_master_bus_handle_t i2c_bus = NULL;
static i2c_master_dev_handle_t oled_device = NULL;

static uint8_t framebuffer[OLED_WIDTH * OLED_HEIGHT / 8];

extern const uint8_t audio_start[] asm("_binary_depends_wav_start");
extern const uint8_t audio_end[] asm("_binary_depends_wav_end");

typedef struct {
    gpio_num_t pin;
    int last_raw;
    int stable_state;
    int64_t last_change;
} button_t;

static button_t play_button = {BUTTON_PLAY, 1, 1, 0};
static button_t previous_button = {BUTTON_PREVIOUS, 1, 1, 0};
static button_t next_button = {BUTTON_NEXT, 1, 1, 0};


// --------------------------------------------------
// WAV HELPERS
// --------------------------------------------------

static uint16_t read_u16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t read_u32(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}


// --------------------------------------------------
// OLED FONT
// --------------------------------------------------

static const char font_chars[] =
    " 0123456789:ABCDEFGHIJKLMNOPQRSTUVWXYZ.-";

static const uint8_t font_data[][5] = {
    {0x00,0x00,0x00,0x00,0x00}, // space

    {0x3E,0x51,0x49,0x45,0x3E}, // 0
    {0x00,0x42,0x7F,0x40,0x00}, // 1
    {0x42,0x61,0x51,0x49,0x46}, // 2
    {0x21,0x41,0x45,0x4B,0x31}, // 3
    {0x18,0x14,0x12,0x7F,0x10}, // 4
    {0x27,0x45,0x45,0x45,0x39}, // 5
    {0x3C,0x4A,0x49,0x49,0x30}, // 6
    {0x01,0x71,0x09,0x05,0x03}, // 7
    {0x36,0x49,0x49,0x49,0x36}, // 8
    {0x06,0x49,0x49,0x29,0x1E}, // 9

    {0x00,0x36,0x36,0x00,0x00}, // :

    {0x7E,0x11,0x11,0x11,0x7E}, // A
    {0x7F,0x49,0x49,0x49,0x36}, // B
    {0x3E,0x41,0x41,0x41,0x22}, // C
    {0x7F,0x41,0x41,0x22,0x1C}, // D
    {0x7F,0x49,0x49,0x49,0x41}, // E
    {0x7F,0x09,0x09,0x09,0x01}, // F
    {0x3E,0x41,0x49,0x49,0x7A}, // G
    {0x7F,0x08,0x08,0x08,0x7F}, // H
    {0x00,0x41,0x7F,0x41,0x00}, // I
    {0x20,0x40,0x41,0x3F,0x01}, // J
    {0x7F,0x08,0x14,0x22,0x41}, // K
    {0x7F,0x40,0x40,0x40,0x40}, // L
    {0x7F,0x02,0x0C,0x02,0x7F}, // M
    {0x7F,0x04,0x08,0x10,0x7F}, // N
    {0x3E,0x41,0x41,0x41,0x3E}, // O
    {0x7F,0x09,0x09,0x09,0x06}, // P
    {0x3E,0x41,0x51,0x21,0x5E}, // Q
    {0x7F,0x09,0x19,0x29,0x46}, // R
    {0x46,0x49,0x49,0x49,0x31}, // S
    {0x01,0x01,0x7F,0x01,0x01}, // T
    {0x3F,0x40,0x40,0x40,0x3F}, // U
    {0x1F,0x20,0x40,0x20,0x1F}, // V
    {0x3F,0x40,0x38,0x40,0x3F}, // W
    {0x63,0x14,0x08,0x14,0x63}, // X
    {0x07,0x08,0x70,0x08,0x07}, // Y
    {0x61,0x51,0x49,0x45,0x43}, // Z

    {0x00,0x60,0x60,0x00,0x00}, // .
    {0x08,0x08,0x08,0x08,0x08}  // -
};


// --------------------------------------------------
// OLED LOW-LEVEL FUNCTIONS
// --------------------------------------------------

static esp_err_t oled_command(uint8_t command)
{
    uint8_t data[2] = {0x00, command};

    return i2c_master_transmit(
        oled_device,
        data,
        sizeof(data),
        1000
    );
}

static esp_err_t oled_data(const uint8_t *data, size_t length)
{
    uint8_t packet[129];

    if (length > 128) {
        return ESP_ERR_INVALID_SIZE;
    }

    packet[0] = 0x40;
    memcpy(&packet[1], data, length);

    return i2c_master_transmit(
        oled_device,
        packet,
        length + 1,
        1000
    );
}

static void oled_init(void)
{
    // Prevent "I2C bus already acquired" if called twice
    if (i2c_bus != NULL) {
        return;
    }

    i2c_master_bus_config_t bus_config = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = OLED_SDA,
        .scl_io_num = OLED_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true
    };

    ESP_ERROR_CHECK(
        i2c_new_master_bus(&bus_config, &i2c_bus)
    );

    i2c_device_config_t device_config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = OLED_ADDRESS,
        .scl_speed_hz = 400000
    };

    ESP_ERROR_CHECK(
        i2c_master_bus_add_device(
            i2c_bus,
            &device_config,
            &oled_device
        )
    );

    const uint8_t commands[] = {
        0xAE,
        0xD5, 0x80,
        0xA8, 0x3F,
        0xD3, 0x00,
        0x40,
        0x8D, 0x14,
        0x20, 0x00,
        0xA1,
        0xC8,
        0xDA, 0x12,
        0x81, 0xCF,
        0xD9, 0xF1,
        0xDB, 0x40,
        0xA4,
        0xA6,
        0xAF
    };

    for (size_t i = 0; i < sizeof(commands); i++) {
        ESP_ERROR_CHECK(oled_command(commands[i]));
    }

    memset(framebuffer, 0, sizeof(framebuffer));
}

static void oled_clear(void)
{
    memset(framebuffer, 0, sizeof(framebuffer));
}

static void oled_pixel(int x, int y, bool color)
{
    if (x < 0 || x >= OLED_WIDTH ||
        y < 0 || y >= OLED_HEIGHT) {
        return;
    }

    int index = x + (y / 8) * OLED_WIDTH;
    uint8_t bit = 1 << (y % 8);

    if (color) {
        framebuffer[index] |= bit;
    } else {
        framebuffer[index] &= ~bit;
    }
}

static void oled_text(int x, int y, const char *text)
{
    while (*text) {
        char c = *text++;

        if (c >= 'a' && c <= 'z') {
            c -= 32;
        }

        const char *position = strchr(font_chars, c);

        if (position == NULL) {
            x += 6;
            continue;
        }

        int index = position - font_chars;

        for (int col = 0; col < 5; col++) {
            uint8_t column = font_data[index][col];

            for (int row = 0; row < 7; row++) {
                if (column & (1 << row)) {
                    oled_pixel(x + col, y + row, true);
                }
            }
        }

        x += 6;

        if (x >= OLED_WIDTH - 5) {
            break;
        }
    }
}

static void oled_update(void)
{
    oled_command(0x21);
    oled_command(0);
    oled_command(127);

    oled_command(0x22);
    oled_command(0);
    oled_command(7);

    for (int page = 0; page < 8; page++) {
        oled_data(
            &framebuffer[page * OLED_WIDTH],
            OLED_WIDTH
        );
    }
}


// --------------------------------------------------
// OLED PLAYER SCREEN
// --------------------------------------------------

static void format_time(uint32_t seconds, char *output)
{
    snprintf(
        output,
        16,
        "%02lu:%02lu",
        (unsigned long)(seconds / 60),
        (unsigned long)(seconds % 60)
    );
}

static void draw_player_screen(
    uint32_t position,
    uint32_t total_samples,
    const char *status
)
{
    oled_clear();

    uint32_t current_seconds = position / SAMPLE_RATE;
    uint32_t total_seconds = total_samples / SAMPLE_RATE;

    char current_time[16];
    char total_time[16];
    char time_text[40];

    format_time(current_seconds, current_time);
    format_time(total_seconds, total_time);

    snprintf(
        time_text,
        sizeof(time_text),
        "%s / %s",
        current_time,
        total_time
    );

    oled_text(4, 2, "ESP32 AUDIO PLAYER");
    oled_text(4, 17, "DEPENDS.WAV");
    oled_text(4, 32, status);
    oled_text(4, 43, time_text);

    // Progress bar border
    for (int x = 0; x < 128; x++) {
        oled_pixel(x, 57, true);
        oled_pixel(x, 63, true);
    }

    for (int y = 57; y < 64; y++) {
        oled_pixel(0, y, true);
        oled_pixel(127, y, true);
    }

    // Progress bar fill
    if (total_samples > 0) {
        uint32_t progress =
            (uint64_t)position * 124 / total_samples;

        if (progress > 124) {
            progress = 124;
        }

        for (int x = 2; x < 2 + (int)progress; x++) {
            for (int y = 59; y < 62; y++) {
                oled_pixel(x, y, true);
            }
        }
    }

    oled_update();
}


// --------------------------------------------------
// BUTTON SETUP
// --------------------------------------------------

static void buttons_init(void)
{
    gpio_config_t config = {
        .pin_bit_mask =
            (1ULL << BUTTON_PLAY) |
            (1ULL << BUTTON_PREVIOUS) |
            (1ULL << BUTTON_NEXT),

        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE
    };

    ESP_ERROR_CHECK(gpio_config(&config));

    int64_t now = esp_timer_get_time();

    play_button.last_change = now;
    previous_button.last_change = now;
    next_button.last_change = now;
}

static bool button_pressed(button_t *button)
{
    int raw = gpio_get_level(button->pin);
    int64_t now = esp_timer_get_time();

    if (raw != button->last_raw) {
        button->last_raw = raw;
        button->last_change = now;
    }

    if ((now - button->last_change) >= DEBOUNCE_US) {
        if (raw != button->stable_state) {
            button->stable_state = raw;

            // Buttons are active LOW
            if (raw == 0) {
                return true;
            }
        }
    }

    return false;
}


// --------------------------------------------------
// I2S AUDIO SETUP
// --------------------------------------------------

static void audio_init(void)
{
    // Prevent "channel already registered" if called twice
    if (tx_handle != NULL) {
        return;
    }

    i2s_chan_config_t channel_config =
        I2S_CHANNEL_DEFAULT_CONFIG(
            I2S_NUM_0,
            I2S_ROLE_MASTER
        );

    ESP_ERROR_CHECK(
        i2s_new_channel(
            &channel_config,
            &tx_handle,
            NULL
        )
    );

    i2s_std_config_t standard_config = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(SAMPLE_RATE),

        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(
            I2S_DATA_BIT_WIDTH_16BIT,
            I2S_SLOT_MODE_STEREO
        ),

        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = I2S_BCLK,
            .ws = I2S_WS,
            .dout = I2S_DOUT,
            .din = I2S_GPIO_UNUSED,
            .invert_flags = {
                .mclk_inv = false,
                .bclk_inv = false,
                .ws_inv = false
            }
        }
    };

    ESP_ERROR_CHECK(
        i2s_channel_init_std_mode(
            tx_handle,
            &standard_config
        )
    );

    ESP_ERROR_CHECK(
        i2s_channel_enable(tx_handle)
    );
}


// Clear queued audio after pause or seeking.
static void audio_reset_output(void)
{
    i2s_channel_disable(tx_handle);
    i2s_channel_enable(tx_handle);
}


// --------------------------------------------------
// MAIN PLAYER
// --------------------------------------------------

void app_main(void)
{
    // Initialize OLED, buttons, and audio (once)
    oled_init();
    buttons_init();
    audio_init();

    draw_player_screen(0, 1, "LOADING");

    const uint8_t *wav = audio_start;
    size_t wav_size = audio_end - audio_start;

    if (wav_size < 44 ||
        memcmp(wav, "RIFF", 4) != 0 ||
        memcmp(wav + 8, "WAVE", 4) != 0) {

        ESP_LOGE(TAG, "Invalid WAV file");
        draw_player_screen(0, 1, "INVALID WAV");
        return;
    }

    // Find WAV format and data chunks
    const uint8_t *data = NULL;
    uint32_t data_size = 0;

    uint16_t channels = 0;
    uint16_t bits_per_sample = 0;
    uint16_t audio_format = 0;
    uint32_t sample_rate = 0;

    size_t offset = 12;

    while (offset + 8 <= wav_size) {
        const uint8_t *chunk = wav + offset;

        uint32_t chunk_size = read_u32(chunk + 4);

        if (chunk_size > wav_size - offset - 8) {
            ESP_LOGE(TAG, "Invalid WAV chunk size");
            return;
        }

        if (memcmp(chunk, "fmt ", 4) == 0) {
            if (chunk_size < 16) {
                ESP_LOGE(TAG, "Invalid WAV format chunk");
                return;
            }

            audio_format = read_u16(chunk + 8);
            channels = read_u16(chunk + 10);
            sample_rate = read_u32(chunk + 12);
            bits_per_sample = read_u16(chunk + 22);
        }

        if (memcmp(chunk, "data", 4) == 0) {
            data = chunk + 8;
            data_size = chunk_size;
        }

        offset += 8 + chunk_size;

        // WAV chunks are word-aligned
        if (chunk_size & 1) {
            offset++;
        }

        if (data != NULL && channels != 0) {
            break;
        }
    }

    if (data == NULL ||
        audio_format != 1 ||
        channels != 1 ||
        bits_per_sample != 16 ||
        sample_rate != SAMPLE_RATE) {

        ESP_LOGE(
            TAG,
            "WAV must be mono, 16-bit PCM, 16 kHz"
        );

        draw_player_screen(0, 1, "UNSUPPORTED WAV");
        return;
    }

    uint32_t total_samples = data_size / 2;
    uint32_t position = 0;

    bool paused = false;

    int16_t stereo_buffer[BUFFER_SIZE * 2];

    int64_t last_display_update = 0;

    ESP_LOGI(TAG, "Playing depends.wav");

    draw_player_screen(
        position,
        total_samples,
        "PLAYING"
    );

    while (position < total_samples) {

        // ------------------------------------------
        // PLAY / PAUSE BUTTON
        // ------------------------------------------

        if (button_pressed(&play_button)) {
            paused = !paused;

            audio_reset_output();

            ESP_LOGI(TAG, "%s", paused ? "Paused" : "Resumed");

            draw_player_screen(
                position,
                total_samples,
                paused ? "PAUSED" : "PLAYING"
            );
        }

        // ------------------------------------------
        // PREVIOUS: SEEK BACK 10 SECONDS
        // ------------------------------------------

        if (button_pressed(&previous_button)) {
            uint32_t seek_amount =
                SEEK_SECONDS * SAMPLE_RATE;

            if (position > seek_amount) {
                position -= seek_amount;
            } else {
                position = 0;
            }

            audio_reset_output();

            ESP_LOGI(TAG, "Seek backward 10 seconds");

            draw_player_screen(
                position,
                total_samples,
                paused ? "PAUSED" : "PLAYING"
            );
        }

        // ------------------------------------------
        // NEXT: SEEK FORWARD 10 SECONDS
        // ------------------------------------------

        if (button_pressed(&next_button)) {
            uint32_t seek_amount =
                SEEK_SECONDS * SAMPLE_RATE;

            if (total_samples - position > seek_amount) {
                position += seek_amount;
            } else {
                position = total_samples;
            }

            audio_reset_output();

            ESP_LOGI(TAG, "Seek forward 10 seconds");

            draw_player_screen(
                position,
                total_samples,
                paused ? "PAUSED" : "PLAYING"
            );
        }

        // ------------------------------------------
        // PAUSE HANDLING
        // ------------------------------------------

        if (paused) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }

        if (position >= total_samples) {
            break;
        }

        // ------------------------------------------
        // PREPARE AUDIO BUFFER
        // ------------------------------------------

        uint32_t frames = total_samples - position;

        if (frames > BUFFER_SIZE) {
            frames = BUFFER_SIZE;
        }

        for (uint32_t i = 0; i < frames; i++) {
            int16_t sample = (int16_t)read_u16(
                data + ((position + i) * 2)
            );

            // Duplicate mono audio into stereo
            stereo_buffer[i * 2] = sample;
            stereo_buffer[i * 2 + 1] = sample;
        }

        // ------------------------------------------
        // SEND AUDIO TO MAX98357A
        // ------------------------------------------

        size_t bytes_written = 0;

        esp_err_t result = i2s_channel_write(
            tx_handle,
            stereo_buffer,
            frames * 2 * sizeof(int16_t),
            &bytes_written,
            pdMS_TO_TICKS(1000)
        );

        if (result != ESP_OK) {
            ESP_LOGE(
                TAG,
                "I2S write failed: %s",
                esp_err_to_name(result)
            );

            break;
        }

        uint32_t frames_written =
            bytes_written / (2 * sizeof(int16_t));

        if (frames_written == 0) {
            ESP_LOGE(TAG, "No audio frames written");
            break;
        }

        position += frames_written;

        // ------------------------------------------
        // UPDATE OLED EVERY 500 MS
        // ------------------------------------------

        int64_t now = esp_timer_get_time();

        if (now - last_display_update >= 500000) {
            draw_player_screen(
                position,
                total_samples,
                "PLAYING"
            );

            last_display_update = now;
        }
    }

    // ----------------------------------------------
    // PLAYBACK FINISHED
    // ----------------------------------------------

    i2s_channel_disable(tx_handle);

    ESP_LOGI(TAG, "Audio playback finished");

    draw_player_screen(
        total_samples,
        total_samples,
        "FINISHED"
    );
}