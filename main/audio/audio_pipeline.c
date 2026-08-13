#include "audio_pipeline.h"

#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "nam_a2_full.h"
#include "nam_a2_model.h"
#include "nam_model.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

/* The real-time processing path must not allocate. */
static nam_a2_state_t *s_state;
static const nam_a2_model_t *s_active_model;

_Static_assert(AUDIO_BLOCK_SAMPLES == NAM_A2_BLOCK,
               "audio block length and the exported model's block length differ");

static volatile bool s_running;
static volatile bool s_bypass;
static volatile bool s_rx_connected;
static volatile bool s_tx_connected;

void audio_pipeline_set_running(bool running) { s_running = running; }
bool audio_pipeline_is_running(void) { return s_running; }
void audio_pipeline_set_bypass(bool bypass) { s_bypass = bypass; }
bool audio_pipeline_is_bypass(void) { return s_bypass; }
void audio_pipeline_set_rx_connected(bool c) { s_rx_connected = c; }
void audio_pipeline_set_tx_connected(bool c) { s_tx_connected = c; }

bool audio_pipeline_uac_connected(void)
{
    return s_rx_connected && s_tx_connected;
}

bool audio_pipeline_init(void)
{
    if (s_state != NULL) {
        return true;
    }

    s_state = nam_a2_state_shared();
    return s_state != NULL;
}

void audio_pipeline_load(void)
{
    if (s_state == NULL || nam_a2_loaded(s_state)) {
        return;
    }
    const nam_a2_model_t *model = nam_model_get(0);
    esp_err_t err = nam_a2_load(s_state, model);
    if (err != ESP_OK) {
        printf("nam: model load failed (%s); audio will pass through\n",
               esp_err_to_name(err));
        return;
    }

    s_active_model = model;
    audio_pipeline_dc_reset();
}

typedef struct {
    TaskHandle_t caller;
    const nam_a2_model_t *model;
    esp_err_t result;
} reload_request_t;

static void reload_task(void *arg)
{
    reload_request_t *request = (reload_request_t *)arg;
    request->result = nam_a2_load(s_state, request->model);
    xTaskNotifyGive(request->caller);
    vTaskDelete(NULL);
}

esp_err_t audio_pipeline_load_model(size_t index)
{
    const nam_a2_model_t *model = nam_model_get(index);
    if (s_state == NULL || model == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    reload_request_t request = {
        .caller = xTaskGetCurrentTaskHandle(),
        .model = model,
        .result = ESP_FAIL,
    };
    if (xTaskCreatePinnedToCore(reload_task, "model_reload", 4096, &request,
                                configMAX_PRIORITIES - 1, NULL, 1) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    if (request.result == ESP_OK) {
        s_active_model = model;
        audio_pipeline_dc_reset();
    }
    return request.result;
}

bool audio_pipeline_model_active(void)
{
    return nam_a2_loaded(s_state);
}

const nam_a2_model_t *audio_pipeline_active_model(void)
{
    return audio_pipeline_model_active() ? s_active_model : NULL;
}

#define VOL_ONE 4096
#define VOL_MAX (VOL_ONE * 8)      

static _Atomic int32_t s_volume_q12 = VOL_ONE;
static _Atomic uint32_t s_clipped;

bool audio_pipeline_set_volume_db(float db)
{
    if (!(db >= AUDIO_VOLUME_MIN_DB && db <= AUDIO_VOLUME_MAX_DB)) {
        return false;   
    }
    int32_t q = (int32_t)lrintf(powf(10.0f, db / 20.0f) * (float)VOL_ONE);
    if (q < 0) {
        q = 0;
    }
    if (q > VOL_MAX) {
        q = VOL_MAX;
    }
    atomic_store_explicit(&s_volume_q12, q, memory_order_relaxed);
    return true;
}

float audio_pipeline_get_volume_db(void)
{
    int32_t q = atomic_load_explicit(&s_volume_q12, memory_order_relaxed);
    if (q <= 0) {
        return AUDIO_VOLUME_MIN_DB;
    }
    return 20.0f * log10f((float)q / (float)VOL_ONE);
}

uint32_t audio_pipeline_clip_count(void)
{
    return atomic_load_explicit(&s_clipped, memory_order_relaxed);
}

void audio_pipeline_clip_reset(void)
{
    atomic_store_explicit(&s_clipped, 0, memory_order_relaxed);
}

/* HP1 deadline path; integer arithmetic only. */
void audio_pipeline_apply_volume(int16_t *out, size_t n)
{
    const int32_t g = atomic_load_explicit(&s_volume_q12, memory_order_relaxed);
    if (g == VOL_ONE) {
        return;         
    }
    uint32_t clipped = 0;
    for (size_t i = 0; i < n; i++) {
        int32_t v = ((int32_t)out[i] * g + VOL_ONE / 2) >> 12;
        if (v > 32767) {
            v = 32767; clipped++;
        } else if (v < -32768) {
            v = -32768; clipped++;
        }
        out[i] = (int16_t)v;
    }
    if (clipped) {
        atomic_fetch_add_explicit(&s_clipped, clipped, memory_order_relaxed);
    }
}

#define DC_A_Q31   2146078583        
#define DC_STATE_Q 15

static int64_t s_dc_y1;              /* previous output, Q15 */
static int32_t s_dc_x1;              

void audio_pipeline_dc_reset(void)
{
    s_dc_y1 = 0;
    s_dc_x1 = 0;
}

void audio_pipeline_dc_block(int16_t *out, size_t n)
{
    int64_t y1 = s_dc_y1;
    int32_t x1 = s_dc_x1;

    for (size_t i = 0; i < n; i++) {
        int32_t x = out[i];
        int64_t y = ((int64_t)(x - x1) << DC_STATE_Q)
                  + ((INT64_C(DC_A_Q31) * y1 + (INT64_C(1) << 30)) >> 31);
        x1 = x;
        y1 = y;
        int32_t v = (int32_t)((y + (INT64_C(1) << (DC_STATE_Q - 1))) >> DC_STATE_Q);
        out[i] = (int16_t)(v > 32767 ? 32767 : (v < -32768 ? -32768 : v));
    }

    s_dc_y1 = y1;
    s_dc_x1 = x1;
}

static _Atomic int32_t s_ingain_q12 = VOL_ONE;
static _Atomic uint32_t s_ingain_clipped;
static _Atomic int32_t s_input_peak;      

bool audio_pipeline_set_ingain_db(float db)
{
    if (!(db >= AUDIO_INGAIN_MIN_DB && db <= AUDIO_INGAIN_MAX_DB)) {
        return false;
    }
    int32_t q = (int32_t)lrintf(powf(10.0f, db / 20.0f) * (float)VOL_ONE);
    if (q < 0) {
        q = 0;
    }
    if (q > VOL_ONE * 16) {       
        q = VOL_ONE * 16;
    }
    atomic_store_explicit(&s_ingain_q12, q, memory_order_relaxed);
    atomic_store_explicit(&s_ingain_clipped, 0, memory_order_relaxed);
    return true;
}

float audio_pipeline_get_ingain_db(void)
{
    int32_t q = atomic_load_explicit(&s_ingain_q12, memory_order_relaxed);
    if (q <= 0) {
        return AUDIO_INGAIN_MIN_DB;
    }
    return 20.0f * log10f((float)q / (float)VOL_ONE);
}

uint32_t audio_pipeline_ingain_clip_count(void)
{
    return atomic_load_explicit(&s_ingain_clipped, memory_order_relaxed);
}

float audio_pipeline_input_peak_dbfs(void)
{
    int32_t p = atomic_load_explicit(&s_input_peak, memory_order_relaxed);
    if (p <= 0) {
        return -INFINITY;
    }
    return 20.0f * log10f((float)p / 32768.0f);
}

void audio_pipeline_input_peak_reset(void)
{
    atomic_store_explicit(&s_input_peak, 0, memory_order_relaxed);
}

void audio_pipeline_process(const int16_t *input, int16_t *output,
                            size_t num_samples)
{

    if (s_state == NULL || num_samples != NAM_A2_BLOCK) {
        memcpy(output, input, num_samples * sizeof(int16_t));
        return;
    }

    int32_t peak = 0;
    for (size_t i = 0; i < num_samples; i++) {
        int32_t v = input[i] < 0 ? -(int32_t)input[i] : input[i];
        if (v > peak) {
            peak = v;
        }
    }
    if (peak > atomic_load_explicit(&s_input_peak, memory_order_relaxed)) {
        atomic_store_explicit(&s_input_peak, peak, memory_order_relaxed);
    }

    const int32_t g = atomic_load_explicit(&s_ingain_q12, memory_order_relaxed);
    if (g == VOL_ONE) {
        nam_a2_process_block(s_state, input, output);
        audio_pipeline_dc_block(output, num_samples);
        return;
    }

    int16_t driven[NAM_A2_BLOCK];
    uint32_t clipped = 0;
    for (size_t i = 0; i < num_samples; i++) {
        int32_t v = ((int32_t)input[i] * g + VOL_ONE / 2) >> 12;
        if (v > 32767) {
            v = 32767; clipped++;
        } else if (v < -32768) {
            v = -32768; clipped++;
        }
        driven[i] = (int16_t)v;
    }
    if (clipped) {
        atomic_fetch_add_explicit(&s_ingain_clipped, clipped, memory_order_relaxed);
    }
    nam_a2_process_block(s_state, driven, output);
    audio_pipeline_dc_block(output, num_samples);
}
