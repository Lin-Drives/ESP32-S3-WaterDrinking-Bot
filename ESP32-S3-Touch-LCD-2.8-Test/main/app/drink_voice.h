/** @file
 * @brief Optional I2S reminder output and digital microphone diagnostics.
 */
#pragma once

#include "drink_settings.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Start configured audio workers. A hardware failure leaves reminders on screen. */
void drink_voice_init(void);

/**
 * @brief Notify the audio worker of a new reminder without waiting for playback.
 * @param[in] volume Saved volume level to use for the entire clip.
 */
void drink_voice_announce(drink_volume_t volume);

#ifdef __cplusplus
}
#endif
