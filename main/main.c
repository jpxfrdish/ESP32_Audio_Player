#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <strings.h>
#include <stdbool.h>
#include <stdlib.h>
#include <dirent.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "driver/i2s_std.h"
#include "driver/i2c_master.h"
#include "driver/gpio.h"

#include "esp_vfs_fat.h"

#include "esp_log.h"
#include "esp_timer.h"

// Audio frames read per loop
#define BUFFER_FRAMES     1024

// I2S amplifier pins (MAX98357A)
#define I2S_BCLK          GPIO_NUM_15
#define I2S_WS            GPIO_NUM_16
#define I2S_DOUT          GPIO_NUM_17

// OLED pins (SSD1306, I2C)
#define OLED_SDA          GPIO_NUM_8
#define OLED_SCL          GPIO_NUM_9
#define OLED_ADDRESS      0x3C

// Audio files live in the "storage" partition (see partitions.csv)
#define MOUNT_POINT       "/audio"
#define PARTITION_LABEL   "storage"
#define MAX_TRACKS        100

// Button pins (other side of each button goes to GND)
#define BUTTON_PLAY       GPIO_NUM_4    // Play / Pause
#define BUTTON_BACK       GPIO_NUM_5    // Back (restart / previous)
#define BUTTON_NEXT       GPIO_NUM_6    // Next
#define BUTTON_VOL_DOWN   GPIO_NUM_7    // Volume -
#define BUTTON_VOL_UP     GPIO_NUM_18   // Volume +
#define BUTTON_MUTE       GPIO_NUM_10   // Mute / Unmute

// Volume: 0 (silent) to 10 (full). Starts at VOLUME_DEFAULT.
#define VOLUME_MAX        10
#define VOLUME_DEFAULT    6

#define OLED_WIDTH        128
#define OLED_HEIGHT       64

// BACK after this many seconds restarts the song;
// BACK before it goes to the previous song.
#define RESTART_SECONDS   3
#define DEBOUNCE_US       30000

static const char *TAG = "AUDIO_PLAYER";


// --------------------------------------------------
// GLOBALS
// --------------------------------------------------

static i2s_chan_handle_t tx_handle = NULL;
static bool audio_running = false;
static uint32_t current_sample_rate = 0;

static i2c_master_bus_handle_t i2c_bus = NULL;
static i2c_master_dev_handle_t oled_device = NULL;

static uint8_t framebuffer[OLED_WIDTH * OLED_HEIGHT / 8];
static bool oled_ok = false;   // false = no screen found, keep playing anyway

static char *track_names[MAX_TRACKS];
static int track_count = 0;

// Static so they don't overflow the main task stack
static int16_t mono_buffer[BUFFER_FRAMES];
static int16_t stereo_buffer[BUFFER_FRAMES * 2];

typedef struct {
    gpio_num_t pin;
    int last_raw;
    int stable_state;
    int64_t last_change;
} button_t;

static button_t play_button = {BUTTON_PLAY, 1, 1, 0};
static button_t back_button = {BUTTON_BACK, 1, 1, 0};
static button_t next_button = {BUTTON_NEXT, 1, 1, 0};
static button_t vol_down_button = {BUTTON_VOL_DOWN, 1, 1, 0};
static button_t vol_up_button   = {BUTTON_VOL_UP,   1, 1, 0};
static button_t mute_button     = {BUTTON_MUTE,     1, 1, 0};

// Gain for each volume level, out of 256 (256 = original loudness).
// The steps grow bigger at the top because our ears hear loudness
// on a log scale, so each press sounds like a similar change.
static const int32_t volume_gain[VOLUME_MAX + 1] = {
    0, 3, 6, 11, 19, 32, 51, 80, 120, 180, 256
};

static int volume = VOLUME_DEFAULT;
static bool muted = false;

typedef enum {
    TRACK_FINISHED,
    TRACK_NEXT,
    TRACK_PREVIOUS
} track_result_t;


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

typedef struct {
    long data_offset;        // Where the audio starts in the file
    uint32_t total_frames;   // Number of samples per channel
    uint32_t sample_rate;
    uint16_t channels;       // 1 = mono, 2 = stereo
} wav_info_t;

// Reads the WAV header from an open file and leaves the file
// positioned at the start of the audio data.
// Accepts 16-bit PCM, mono or stereo, 8 kHz to 48 kHz.
static bool wav_open(FILE *file, wav_info_t *out)
{
    uint8_t header[12];

    if (fread(header, 1, sizeof(header), file) != sizeof(header) ||
        memcmp(header, "RIFF", 4) != 0 ||
        memcmp(header + 8, "WAVE", 4) != 0) {
        ESP_LOGE(TAG, "Not a WAV file");
        return false;
    }

    uint16_t audio_format = 0;
    uint16_t channels = 0;
    uint16_t bits_per_sample = 0;
    uint32_t sample_rate = 0;

    long data_offset = -1;
    uint32_t data_size = 0;

    while (true) {
        uint8_t chunk[8];

        if (fread(chunk, 1, sizeof(chunk), file) != sizeof(chunk)) {
            break;
        }

        uint32_t chunk_size = read_u32(chunk + 4);
        long body = ftell(file);

        if (memcmp(chunk, "fmt ", 4) == 0) {
            uint8_t fmt[16];

            if (chunk_size < 16 ||
                fread(fmt, 1, sizeof(fmt), file) != sizeof(fmt)) {
                ESP_LOGE(TAG, "Invalid WAV format chunk");
                return false;
            }

            audio_format    = read_u16(fmt + 0);
            channels        = read_u16(fmt + 2);
            sample_rate     = read_u32(fmt + 4);
            bits_per_sample = read_u16(fmt + 14);

        } else if (memcmp(chunk, "data", 4) == 0) {
            data_offset = body;
            data_size = chunk_size;
        }

        if (data_offset >= 0 && channels != 0) {
            break;
        }

        // Skip to the next chunk (chunks are word-aligned)
        long next = body + (long)chunk_size + (long)(chunk_size & 1);

        if (next <= body || fseek(file, next, SEEK_SET) != 0) {
            break;
        }
    }

    bool format_ok = (audio_format == 1 || audio_format == 0xFFFE);

    if (data_offset < 0 ||
        !format_ok ||
        (channels != 1 && channels != 2) ||
        bits_per_sample != 16 ||
        sample_rate < 8000 || sample_rate > 48000) {

        ESP_LOGE(TAG, "WAV must be 16-bit PCM, mono or stereo, 8-48 kHz "
                      "(got format=%u ch=%u bits=%u rate=%lu)",
                 audio_format, channels, bits_per_sample,
                 (unsigned long)sample_rate);
        return false;
    }

    // Some WAV files have a wrong data size; limit it to the file size
    if (fseek(file, 0, SEEK_END) == 0) {
        long file_size = ftell(file);

        if (file_size > data_offset &&
            data_size > (uint32_t)(file_size - data_offset)) {
            data_size = (uint32_t)(file_size - data_offset);
        }
    }

    if (fseek(file, data_offset, SEEK_SET) != 0) {
        ESP_LOGE(TAG, "Seek to audio data failed");
        return false;
    }

    out->data_offset = data_offset;
    out->channels = channels;
    out->sample_rate = sample_rate;
    out->total_frames = data_size / (2u * channels);

    return true;
}


// --------------------------------------------------
// OLED FONT (5x7)
// --------------------------------------------------

static const char font_chars[] =
    " 0123456789:ABCDEFGHIJKLMNOPQRSTUVWXYZ.-/";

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
    {0x08,0x08,0x08,0x08,0x08}, // -
    {0x20,0x10,0x08,0x04,0x02}  // /
};


// --------------------------------------------------
// OLED LOW-LEVEL FUNCTIONS
// --------------------------------------------------

static esp_err_t oled_command(uint8_t command)
{
    uint8_t data[2] = {0x00, command};

    return i2c_master_transmit(oled_device, data, sizeof(data), 1000);
}

static esp_err_t oled_data(const uint8_t *data, size_t length)
{
    uint8_t packet[129];

    if (length > 128) {
        return ESP_ERR_INVALID_SIZE;
    }

    packet[0] = 0x40;
    memcpy(&packet[1], data, length);

    return i2c_master_transmit(oled_device, packet, length + 1, 1000);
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

    ESP_ERROR_CHECK(i2c_new_master_bus(&bus_config, &i2c_bus));

    i2c_device_config_t device_config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = OLED_ADDRESS,
        .scl_speed_hz = 400000
    };

    ESP_ERROR_CHECK(
        i2c_master_bus_add_device(i2c_bus, &device_config, &oled_device)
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

    // If the screen doesn't answer, keep going without it
    oled_ok = true;

    for (size_t i = 0; i < sizeof(commands); i++) {
        if (oled_command(commands[i]) != ESP_OK) {
            ESP_LOGW(TAG, "OLED not responding - check SDA/SCL wiring. "
                          "Continuing without screen.");
            oled_ok = false;
            break;
        }
    }

    if (oled_ok) {
        ESP_LOGI(TAG, "OLED ready");
    }

    memset(framebuffer, 0, sizeof(framebuffer));
}

static void oled_clear(void)
{
    memset(framebuffer, 0, sizeof(framebuffer));
}

static void oled_pixel(int x, int y, bool color)
{
    if (x < 0 || x >= OLED_WIDTH || y < 0 || y >= OLED_HEIGHT) {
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

        // Unknown characters (like _ or !) are drawn as a space
        if (position == NULL || c == '\0') {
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
    // No screen connected: skip drawing so audio keeps playing smoothly
    if (!oled_ok) {
        return;
    }

    oled_command(0x21);
    oled_command(0);
    oled_command(127);

    oled_command(0x22);
    oled_command(0);
    oled_command(7);

    for (int page = 0; page < 8; page++) {
        oled_data(&framebuffer[page * OLED_WIDTH], OLED_WIDTH);
    }
}


// --------------------------------------------------
// OLED SCREENS
// --------------------------------------------------

static void format_time(uint32_t seconds, char *output)
{
    snprintf(output, 16, "%02lu:%02lu",
             (unsigned long)(seconds / 60),
             (unsigned long)(seconds % 60));
}

static void draw_message(const char *line1, const char *line2)
{
    oled_clear();
    oled_text(4, 2, "ESP32 AUDIO PLAYER");
    oled_text(4, 24, line1);
    oled_text(4, 38, line2);
    oled_update();
}

static void draw_player_screen(
    int track_index,
    const char *title,
    uint32_t position,
    uint32_t total_frames,
    uint32_t sample_rate,
    const char *status
)
{
    oled_clear();

    if (sample_rate == 0) {
        sample_rate = 1;
    }

    char current_time[16];
    char total_time[16];
    char time_text[40];
    char status_text[48];

    format_time(position / sample_rate, current_time);
    format_time(total_frames / sample_rate, total_time);

    snprintf(time_text, sizeof(time_text), "%s / %s",
             current_time, total_time);

    snprintf(status_text, sizeof(status_text), "%s  %d/%d",
             status, track_index + 1, track_count);

    oled_text(4, 2, "ESP32 AUDIO PLAYER");
    oled_text(4, 17, title);
    oled_text(4, 32, status_text);
    oled_text(4, 43, time_text);

    // Volume on the right of the time line: "VOL 6" or "MUTE"
    char volume_text[16];

    if (muted) {
        snprintf(volume_text, sizeof(volume_text), "MUTE");
    } else {
        snprintf(volume_text, sizeof(volume_text), "VOL %d", volume);
    }

    oled_text(88, 43, volume_text);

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
    if (total_frames > 0) {
        uint32_t progress = (uint64_t)position * 124 / total_frames;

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
// BUTTONS
// --------------------------------------------------

static void buttons_init(void)
{
    gpio_config_t config = {
        .pin_bit_mask =
            (1ULL << BUTTON_PLAY) |
            (1ULL << BUTTON_BACK) |
            (1ULL << BUTTON_NEXT) |
            (1ULL << BUTTON_VOL_DOWN) |
            (1ULL << BUTTON_VOL_UP) |
            (1ULL << BUTTON_MUTE),

        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE
    };

    ESP_ERROR_CHECK(gpio_config(&config));

    int64_t now = esp_timer_get_time();

    play_button.last_change = now;
    back_button.last_change = now;
    next_button.last_change = now;
    vol_down_button.last_change = now;
    vol_up_button.last_change = now;
    mute_button.last_change = now;
}

// Returns true once per press (debounced, active LOW).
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

            if (raw == 0) {
                return true;
            }
        }
    }

    return false;
}


// --------------------------------------------------
// VOLUME AND MUTE
// --------------------------------------------------

// Checks the VOL-, VOL+ and MUTE buttons.
// Returns true if the volume or mute changed (so the screen can update).
static bool volume_buttons_check(void)
{
    bool changed = false;

    if (button_pressed(&mute_button)) {
        muted = !muted;
        changed = true;
        ESP_LOGI(TAG, "%s", muted ? "Muted" : "Unmuted");
    }

    if (button_pressed(&vol_up_button)) {
        muted = false;               // Volume up also unmutes

        if (volume < VOLUME_MAX) {
            volume++;
        }

        changed = true;
        ESP_LOGI(TAG, "Volume %d/%d", volume, VOLUME_MAX);
    }

    if (button_pressed(&vol_down_button)) {
        muted = false;               // Volume down also unmutes

        if (volume > 0) {
            volume--;
        }

        changed = true;
        ESP_LOGI(TAG, "Volume %d/%d", volume, VOLUME_MAX);
    }

    return changed;
}

// Software volume: multiply every sample by the gain, then divide by 256.
// Mute uses gain 0, so the song keeps playing but silently.
static void apply_volume(int16_t *samples, size_t count)
{
    int32_t gain = muted ? 0 : volume_gain[volume];

    if (gain == 256) {
        return;                      // Full volume: nothing to change
    }

    for (size_t i = 0; i < count; i++) {
        samples[i] = (int16_t)(((int32_t)samples[i] * gain) / 256);
    }
}


// --------------------------------------------------
// I2S AUDIO
// --------------------------------------------------

static void audio_init(void)
{
    // Prevent "channel already registered" if called twice
    if (tx_handle != NULL) {
        return;
    }

    i2s_chan_config_t channel_config =
        I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);

    // Bigger DMA buffer so OLED updates don't cause clicks
    channel_config.dma_desc_num = 8;
    channel_config.dma_frame_num = 511;

    ESP_ERROR_CHECK(i2s_new_channel(&channel_config, &tx_handle, NULL));

    i2s_std_config_t standard_config = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(44100),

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

    ESP_ERROR_CHECK(i2s_channel_init_std_mode(tx_handle, &standard_config));

    current_sample_rate = 44100;
    audio_running = false;   // Started on the first write
}

// Stops the I2S output and throws away any queued audio.
static void audio_stop(void)
{
    if (audio_running) {
        i2s_channel_disable(tx_handle);
        audio_running = false;
    }
}

static void audio_start(void)
{
    if (!audio_running) {
        ESP_ERROR_CHECK(i2s_channel_enable(tx_handle));
        audio_running = true;
    }
}

// Each song can have its own sample rate.
static void audio_set_sample_rate(uint32_t sample_rate)
{
    if (sample_rate == current_sample_rate) {
        return;
    }

    audio_stop();

    i2s_std_clk_config_t clock_config =
        I2S_STD_CLK_DEFAULT_CONFIG(sample_rate);

    ESP_ERROR_CHECK(
        i2s_channel_reconfig_std_clock(tx_handle, &clock_config)
    );

    current_sample_rate = sample_rate;
}


// --------------------------------------------------
// AUDIO PARTITION (FAT in flash, read-only)
// --------------------------------------------------

static bool storage_mount(void)
{
    esp_vfs_fat_mount_config_t mount_config = {
        .format_if_mount_failed = false,
        .max_files = 4,
        .allocation_unit_size = 0
    };

    esp_err_t result = esp_vfs_fat_spiflash_mount_ro(
        MOUNT_POINT, PARTITION_LABEL, &mount_config
    );

    if (result != ESP_OK) {
        ESP_LOGE(TAG, "Audio partition mount failed: %s",
                 esp_err_to_name(result));
        return false;
    }

    ESP_LOGI(TAG, "Audio partition mounted at %s", MOUNT_POINT);
    return true;
}

static bool has_wav_extension(const char *name)
{
    size_t length = strlen(name);

    return length > 4 && strcasecmp(name + length - 4, ".wav") == 0;
}

static int compare_names(const void *a, const void *b)
{
    const char *name_a = *(const char *const *)a;
    const char *name_b = *(const char *const *)b;

    return strcasecmp(name_a, name_b);
}

// Finds all .wav files in the audio partition.
static void scan_tracks(void)
{
    for (int i = 0; i < track_count; i++) {
        free(track_names[i]);
        track_names[i] = NULL;
    }

    track_count = 0;

    DIR *dir = opendir(MOUNT_POINT);

    if (dir == NULL) {
        ESP_LOGE(TAG, "Cannot open audio folder");
        return;
    }

    struct dirent *entry;

    while ((entry = readdir(dir)) != NULL && track_count < MAX_TRACKS) {
        ESP_LOGI(TAG, "FLASH: %s%s", entry->d_name,
                 entry->d_type == DT_DIR ? "  [folder]" : "");

        if (entry->d_type == DT_DIR || entry->d_name[0] == '.') {
            continue;
        }

        if (!has_wav_extension(entry->d_name)) {
            continue;
        }

        char *copy = strdup(entry->d_name);

        if (copy == NULL) {
            break;
        }

        track_names[track_count++] = copy;
    }

    closedir(dir);

    qsort(track_names, track_count, sizeof(track_names[0]), compare_names);

    ESP_LOGI(TAG, "Found %d WAV file(s)", track_count);
}

// "ALABANG2.WAV" -> "ALABANG2"
static void make_title(const char *file_name, char *title, size_t size)
{
    size_t length = strlen(file_name);

    if (length > 4) {
        length -= 4;   // remove ".wav"
    }

    if (length > size - 1) {
        length = size - 1;
    }

    for (size_t i = 0; i < length; i++) {
        char c = file_name[i];

        if (c >= 'a' && c <= 'z') {
            c -= 32;
        }

        title[i] = c;
    }

    title[length] = '\0';
}


// --------------------------------------------------
// PLAY ONE TRACK
// --------------------------------------------------

static track_result_t play_file(int index, FILE *file, const char *title)
{
    wav_info_t wav;

    if (!wav_open(file, &wav)) {
        ESP_LOGE(TAG, "Skipping %s", track_names[index]);
        draw_player_screen(index, title, 0, 1, 1, "BAD WAV");
        vTaskDelay(pdMS_TO_TICKS(2000));
        return TRACK_NEXT;
    }

    audio_set_sample_rate(wav.sample_rate);

    uint32_t total = wav.total_frames;
    uint32_t rate = wav.sample_rate;
    uint32_t position = 0;

    bool paused = false;
    int64_t last_display_update = 0;

    ESP_LOGI(TAG, "Playing %d/%d: %s (%lu Hz, %s)",
             index + 1, track_count, track_names[index],
             (unsigned long)rate,
             wav.channels == 1 ? "mono" : "stereo");

    draw_player_screen(index, title, position, total, rate, "PLAYING");

    while (position < total) {

        // ------------------------------------------
        // PLAY / PAUSE BUTTON
        // ------------------------------------------

        if (button_pressed(&play_button)) {
            paused = !paused;

            if (paused) {
                audio_stop();
            }

            ESP_LOGI(TAG, "%s", paused ? "Paused" : "Playing");

            draw_player_screen(index, title, position, total, rate,
                               paused ? "PAUSED" : "PLAYING");
        }

        // ------------------------------------------
        // BACK BUTTON: restart song, or previous song
        // ------------------------------------------

        if (button_pressed(&back_button)) {
            if (position > RESTART_SECONDS * rate) {
                audio_stop();
                fseek(file, wav.data_offset, SEEK_SET);
                position = 0;

                ESP_LOGI(TAG, "Restart track");

                draw_player_screen(index, title, position, total, rate,
                                   paused ? "PAUSED" : "PLAYING");
            } else {
                ESP_LOGI(TAG, "Previous track");
                return TRACK_PREVIOUS;
            }
        }

        // ------------------------------------------
        // NEXT BUTTON
        // ------------------------------------------

        if (button_pressed(&next_button)) {
            ESP_LOGI(TAG, "Next track");
            return TRACK_NEXT;
        }

        // ------------------------------------------
        // VOLUME -, VOLUME +, MUTE BUTTONS
        // ------------------------------------------

        if (volume_buttons_check()) {
            draw_player_screen(index, title, position, total, rate,
                               paused ? "PAUSED" : "PLAYING");
        }

        // ------------------------------------------
        // WHILE PAUSED: just keep checking buttons
        // ------------------------------------------

        if (paused) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }

        // ------------------------------------------
        // READ AUDIO FROM FLASH
        // ------------------------------------------

        uint32_t frames = total - position;

        if (frames > BUFFER_FRAMES) {
            frames = BUFFER_FRAMES;
        }

        size_t frames_read;

        if (wav.channels == 1) {
            frames_read = fread(mono_buffer, sizeof(int16_t), frames, file);

            // Mono -> same sample on left and right
            for (size_t i = 0; i < frames_read; i++) {
                stereo_buffer[i * 2] = mono_buffer[i];
                stereo_buffer[i * 2 + 1] = mono_buffer[i];
            }
        } else {
            frames_read = fread(stereo_buffer, 2 * sizeof(int16_t),
                                frames, file);
        }

        if (frames_read == 0) {
            ESP_LOGW(TAG, "Could not read more audio from the file");
            break;
        }

        // Make it quieter (or silent if muted) before sending it out
        apply_volume(stereo_buffer, frames_read * 2);

        // ------------------------------------------
        // SEND AUDIO TO MAX98357A
        // ------------------------------------------

        audio_start();

        size_t bytes_written = 0;

        esp_err_t result = i2s_channel_write(
            tx_handle,
            stereo_buffer,
            frames_read * 2 * sizeof(int16_t),
            &bytes_written,
            pdMS_TO_TICKS(1000)
        );

        if (result != ESP_OK) {
            ESP_LOGE(TAG, "I2S write failed: %s", esp_err_to_name(result));
            return TRACK_NEXT;
        }

        position += frames_read;

        // ------------------------------------------
        // UPDATE OLED EVERY 500 MS
        // ------------------------------------------

        int64_t now = esp_timer_get_time();

        if (now - last_display_update >= 500000) {
            draw_player_screen(index, title, position, total, rate,
                               "PLAYING");
            last_display_update = now;
        }
    }

    ESP_LOGI(TAG, "Track finished");
    return TRACK_FINISHED;
}

static track_result_t play_track(int index)
{
    char path[300];
    char title[40];

    make_title(track_names[index], title, sizeof(title));
    snprintf(path, sizeof(path), "%s/%s", MOUNT_POINT, track_names[index]);

    // Clear any audio left from the previous song
    audio_stop();

    FILE *file = fopen(path, "rb");

    if (file == NULL) {
        ESP_LOGE(TAG, "Cannot open %s", path);
        draw_player_screen(index, title, 0, 1, 1, "CANT OPEN");
        vTaskDelay(pdMS_TO_TICKS(2000));
        return TRACK_NEXT;
    }

    track_result_t result = play_file(index, file, title);

    fclose(file);
    return result;
}


// --------------------------------------------------
// MAIN
// --------------------------------------------------

void app_main(void)
{
    oled_init();
    buttons_init();
    audio_init();

    draw_message("LOADING SONGS", "");

    if (!storage_mount()) {
        draw_message("NO AUDIO", "PARTITION");

        while (true) {
            vTaskDelay(pdMS_TO_TICKS(1000));
        }
    }

    scan_tracks();

    if (track_count == 0) {
        draw_message("NO WAV FILES", "IN FLASH");

        while (true) {
            vTaskDelay(pdMS_TO_TICKS(1000));
        }
    }

    int current = 0;

    // Play forever: auto-advance and loop the playlist
    while (true) {
        track_result_t result = play_track(current);

        if (result == TRACK_PREVIOUS) {
            current = (current - 1 + track_count) % track_count;
        } else {
            // TRACK_NEXT or TRACK_FINISHED
            current = (current + 1) % track_count;
        }
    }
}
