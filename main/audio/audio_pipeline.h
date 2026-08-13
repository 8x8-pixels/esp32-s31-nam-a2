#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "nam_a2_model.h"

#define AUDIO_BLOCK_SAMPLES 32

#define AUDIO_BLOCK_DEADLINE_US (AUDIO_BLOCK_SAMPLES * 1000000 / 48000)

void audio_pipeline_set_running(bool running);
bool audio_pipeline_is_running(void);
void audio_pipeline_set_bypass(bool bypass);
bool audio_pipeline_is_bypass(void);
void audio_pipeline_set_rx_connected(bool connected);
void audio_pipeline_set_tx_connected(bool connected);
bool audio_pipeline_uac_connected(void);

bool audio_pipeline_init(void);

/* HP1 only. */
void audio_pipeline_load(void);

esp_err_t audio_pipeline_load_model(size_t index);

bool audio_pipeline_model_active(void);
const nam_a2_model_t *audio_pipeline_active_model(void);

#define AUDIO_VOLUME_MIN_DB (-60.0f)
#define AUDIO_VOLUME_MAX_DB (18.0f)

bool audio_pipeline_set_volume_db(float db);
float audio_pipeline_get_volume_db(void);

#define AUDIO_INGAIN_MIN_DB (-24.0f)
#define AUDIO_INGAIN_MAX_DB (24.0f)

bool audio_pipeline_set_ingain_db(float db);
float audio_pipeline_get_ingain_db(void);

uint32_t audio_pipeline_ingain_clip_count(void);

float audio_pipeline_input_peak_dbfs(void);
void audio_pipeline_input_peak_reset(void);

/* HP1 only; integer arithmetic only. */
void audio_pipeline_apply_volume(int16_t *output, size_t num_samples);

uint32_t audio_pipeline_clip_count(void);
void audio_pipeline_clip_reset(void);

void audio_pipeline_dc_reset(void);
void audio_pipeline_dc_block(int16_t *output, size_t num_samples);

/* HP1 only. */
void audio_pipeline_process(const int16_t *input, int16_t *output,
                            size_t num_samples);
