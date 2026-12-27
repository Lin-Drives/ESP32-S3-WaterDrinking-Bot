/** @file
 * @brief Play an embedded reminder through the board DAC and measure optional microphone input.
 */
#include "drink_voice.h"

#include <stdint.h>

#include "driver/i2s_std.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#define VOICE_RATE_HZ 16000
#define AUDIO_BLOCK_FRAMES 128
#define AUDIO_DMA_BLOCKS 4

#if defined(DRINK_VOICE_PLAYBACK) || defined(CONFIG_GUDU_MIC_DIAGNOSTIC)
static const char *TAG = "M4-voice";
#endif

#ifdef DRINK_VOICE_PLAYBACK
extern const uint8_t prompt_start[] asm("_binary_gudu_reminder_pcm_start");
extern const uint8_t prompt_end[] asm("_binary_gudu_reminder_pcm_end");

static TaskHandle_t speaker_task;

/**
 * @brief Write one short interleaved stereo block to the playback channel.
 * @param[in] channel Enabled I2S TX channel.
 * @param[in] block Interleaved stereo PCM.
 * @param[in] frames Number of stereo frames.
 * @return ESP_OK if the entire block was submitted, or an I2S error.
 */
static esp_err_t write_block(i2s_chan_handle_t channel, const int16_t *block, size_t frames)
{
    size_t written = 0;
    size_t bytes = frames * 2 * sizeof(*block);
    esp_err_t result = i2s_channel_write(channel, block, bytes, &written, 100);
    return result == ESP_OK && written != bytes ? ESP_ERR_INVALID_SIZE : result;
}

/**
 * @brief Play the embedded mono prompt at the selected gain on both output channels.
 * @param[in] channel Enabled I2S TX channel.
 * @param[in] volume Valid non-muted playback level.
 * @return ESP_OK if the clip and trailing silence were submitted.
 */
static esp_err_t play_prompt(i2s_chan_handle_t channel, drink_volume_t volume)
{
    static const uint8_t gain_sixths[DRINK_VOLUME_COUNT] = {
        [DRINK_VOLUME_LOW] = 1,
        [DRINK_VOLUME_MEDIUM] = 2,
        [DRINK_VOLUME_HIGH] = 4,
    };
    const int32_t gain = gain_sixths[volume];
    int16_t block[AUDIO_BLOCK_FRAMES * 2];
    for (const uint8_t *sample = prompt_start; sample < prompt_end;) {
        size_t frames = (prompt_end - sample) / 2;
        if (frames > AUDIO_BLOCK_FRAMES) frames = AUDIO_BLOCK_FRAMES;
        for (size_t i = 0; i < frames; ++i, sample += 2) {
            uint16_t bits = (uint16_t)sample[0] | (uint16_t)sample[1] << 8;
            int32_t scaled = bits < 0x8000 ? bits : (int32_t)bits - 0x10000;
            block[i * 2] = block[i * 2 + 1] = scaled * gain / 6;
        }
        esp_err_t result = write_block(channel, block, frames);
        if (result != ESP_OK) return result;
    }
    for (size_t i = 0; i < AUDIO_BLOCK_FRAMES * 2; ++i) block[i] = 0;
    for (unsigned i = 0; i <= AUDIO_DMA_BLOCKS; ++i) {
        esp_err_t result = write_block(channel, block, AUDIO_BLOCK_FRAMES);
        if (result != ESP_OK) return result;
    }
    return ESP_OK;
}

/**
 * @brief Own the speaker channel and consume coalesced playback requests.
 * @param[in] arg Initialized I2S TX channel.
 */
static void speaker_worker(void *arg)
{
    i2s_chan_handle_t channel = arg;
    for (;;) {
        uint32_t volume;
        if (xTaskNotifyWait(0, 0, &volume, portMAX_DELAY) != pdTRUE) continue;
        esp_err_t result = i2s_channel_enable(channel);
        if (result == ESP_OK) {
            ESP_LOGI(TAG, "prompt start volume=%u", (unsigned)volume);
            result = play_prompt(channel, (drink_volume_t)volume);
            esp_err_t stopped = i2s_channel_disable(channel);
            if (result == ESP_OK) result = stopped;
        }
        ESP_LOGI(TAG, "prompt end result=%s", esp_err_to_name(result));
    }
}

/** @brief Initialize the board's PCM5101 playback lane on I2S1. */
static void start_speaker(void)
{
    i2s_chan_handle_t channel = NULL;
    i2s_chan_config_t dma = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_MASTER);
    dma.dma_desc_num = AUDIO_DMA_BLOCKS;
    dma.dma_frame_num = AUDIO_BLOCK_FRAMES;
    dma.auto_clear_after_cb = true;
    i2s_std_config_t format = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(VOICE_RATE_HZ),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {.mclk = GPIO_NUM_NC, .bclk = GPIO_NUM_48, .ws = GPIO_NUM_38,
                     .dout = GPIO_NUM_47, .din = GPIO_NUM_NC},
    };
    esp_err_t result = i2s_new_channel(&dma, &channel, NULL);
    if (result == ESP_OK) result = i2s_channel_init_std_mode(channel, &format);
    if (result == ESP_OK && xTaskCreate(speaker_worker, "voice_tx", 3072, channel, 2, &speaker_task) == pdPASS) return;
    if (channel) i2s_del_channel(channel);
    ESP_LOGW(TAG, "speaker unavailable: %s", esp_err_to_name(result == ESP_OK ? ESP_ERR_NO_MEM : result));
}
#endif

#ifdef CONFIG_GUDU_MIC_DIAGNOSTIC
/**
 * @brief Read the INMP441 left slot and report aggregate levels without storing audio.
 * @param[in] arg Enabled I2S RX channel.
 */
static void microphone_worker(void *arg)
{
    i2s_chan_handle_t channel = arg;
    int32_t block[AUDIO_BLOCK_FRAMES * 2];
    unsigned frames = 0;
    unsigned peak = 0;
    uint32_t sum = 0;
    for (;;) {
        size_t bytes = 0;
        esp_err_t result = i2s_channel_read(channel, block, sizeof(block), &bytes, 200);
        if (result != ESP_OK) {
            ESP_LOGW(TAG, "mic read: %s", esp_err_to_name(result));
            vTaskDelay(pdMS_TO_TICKS(250));
            continue;
        }
        for (size_t i = 0; i + 1 < bytes / sizeof(*block); i += 2) {
            int sample = block[i] / 65536;
            unsigned magnitude = sample < 0 ? -sample : sample;
            if (magnitude > peak) peak = magnitude;
            sum += magnitude;
            ++frames;
        }
        if (frames >= VOICE_RATE_HZ) {
            ESP_LOGI(TAG, "mic frames=%u mean_abs=%lu peak=%u", frames, (unsigned long)(sum / frames), peak);
            frames = peak = sum = 0;
        }
    }
}

/** @brief Enable the opt-in INMP441 probe on I2S0. */
static void start_microphone(void)
{
    i2s_chan_handle_t channel = NULL;
    i2s_chan_config_t dma = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    dma.dma_desc_num = AUDIO_DMA_BLOCKS;
    dma.dma_frame_num = AUDIO_BLOCK_FRAMES;
    i2s_std_config_t format = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(VOICE_RATE_HZ),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {.mclk = GPIO_NUM_NC, .bclk = GPIO_NUM_18, .ws = GPIO_NUM_15,
                     .dout = GPIO_NUM_NC, .din = GPIO_NUM_44},
    };
    esp_err_t result = i2s_new_channel(&dma, NULL, &channel);
    if (result == ESP_OK) result = i2s_channel_init_std_mode(channel, &format);
    if (result == ESP_OK) result = i2s_channel_enable(channel);
    if (result == ESP_OK) {
        if (xTaskCreate(microphone_worker, "voice_rx", 3072, channel, 1, NULL) == pdPASS) return;
        i2s_channel_disable(channel);
        result = ESP_ERR_NO_MEM;
    }
    if (channel) i2s_del_channel(channel);
    ESP_LOGW(TAG, "microphone unavailable: %s", esp_err_to_name(result));
}
#endif

/** @brief Start the audio paths enabled for this firmware image. */
void drink_voice_init(void)
{
#ifdef DRINK_VOICE_PLAYBACK
    start_speaker();
#endif
#ifdef CONFIG_GUDU_MIC_DIAGNOSTIC
    start_microphone();
#endif
}

/**
 * @brief Send the selected gain with a coalesced playback request.
 * @param[in] volume Saved volume for the requested clip.
 */
void drink_voice_announce(drink_volume_t volume)
{
#ifdef DRINK_VOICE_PLAYBACK
    if (speaker_task && volume >= DRINK_VOLUME_MEDIUM && volume < DRINK_VOLUME_MUTED)
        xTaskNotify(speaker_task, (uint32_t)volume, eSetValueWithOverwrite);
#else
    (void)volume;
#endif
}
