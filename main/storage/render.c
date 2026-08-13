#include "render.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "audio_pipeline.h"
#include "usb_msc.h"
#include "wav_io.h"

#define CHUNK_BLOCKS  64
#define CHUNK_SAMPLES (CHUNK_BLOCKS * AUDIO_BLOCK_SAMPLES)

#define RENDER_TASK_CORE     1
#define RENDER_TASK_PRIORITY 5

typedef struct {
    SemaphoreHandle_t work;      
    SemaphoreHandle_t done;      
    int16_t *buf;
    size_t count;                
} render_ctx_t;

static void render_task(void *arg)
{
    render_ctx_t *ctx = (render_ctx_t *)arg;

    for (;;) {
        xSemaphoreTake(ctx->work, portMAX_DELAY);
        if (ctx->count == 0) {
            xSemaphoreGive(ctx->done);
            break;
        }

        for (size_t i = 0; i + AUDIO_BLOCK_SAMPLES <= ctx->count;
             i += AUDIO_BLOCK_SAMPLES) {
            audio_pipeline_process(&ctx->buf[i], &ctx->buf[i],
                                   AUDIO_BLOCK_SAMPLES);
            audio_pipeline_apply_volume(&ctx->buf[i], AUDIO_BLOCK_SAMPLES);
        }
        xSemaphoreGive(ctx->done);
    }
    vTaskDelete(NULL);
}

static void safe_name(const char *in, char *out, size_t out_size)
{
    size_t j = 0;
    for (size_t i = 0; in[i] != '\0' && j + 1 < out_size; i++) {
        char c = in[i];
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
                  || (c >= '0' && c <= '9');
        out[j++] = ok ? c : '_';
    }
    out[j] = '\0';
}

static void output_path(const char *in_path, const char *model, char *out,
                        size_t out_size)
{
    const char *slash = strrchr(in_path, '/');
    const char *base = slash ? slash + 1 : in_path;
    int dir_len = slash ? (int)(slash - in_path) + 1 : 0;

    char tag[40];
    safe_name(model, tag, sizeof(tag));
    snprintf(out, out_size, "%.*s%s_%s", dir_len, in_path, tag, base);
}

esp_err_t render_file(const char *in_path)
{
    if (!audio_pipeline_model_active()) {
        printf("nam render: the model is not loaded\n");
        return ESP_ERR_INVALID_STATE;
    }

    char out_path[160];
    output_path(in_path, audio_pipeline_active_model()->name, out_path, sizeof(out_path));

    render_ctx_t ctx = { 0 };
    ctx.buf = heap_caps_malloc(CHUNK_SAMPLES * sizeof(int16_t), MALLOC_CAP_DEFAULT);
    ctx.work = xSemaphoreCreateBinary();
    ctx.done = xSemaphoreCreateBinary();
    if (ctx.buf == NULL || ctx.work == NULL || ctx.done == NULL) {
        printf("nam render: out of memory\n");
        goto cleanup;
    }
    if (xTaskCreatePinnedToCore(render_task, "nam_render", 4096, &ctx,
                                RENDER_TASK_PRIORITY, NULL,
                                RENDER_TASK_CORE) != pdPASS) {
        printf("nam render: could not start the HP1 task\n");
        goto cleanup;
    }

    printf("nam render: %s -> %s\n", in_path, out_path);
    printf("  ingain %+.1f dB, volume %+.1f dB - the same chain the audio path "
           "runs\n", audio_pipeline_get_ingain_db(),
           audio_pipeline_get_volume_db());

    audio_pipeline_dc_reset();

    wav_reader_t r;
    wav_writer_t w;
    bool writing = false;
    esp_err_t err = wav_open_read(in_path, &r);
    if (err == ESP_OK) {
        err = wav_open_write(out_path, &w);
        writing = (err == ESP_OK);
        if (!writing) {
            wav_close_read(&r);
        }
    }

    if (writing) {
        int64_t t0 = esp_timer_get_time();
        uint32_t written = 0;
        for (;;) {
            size_t got = wav_read(&r, ctx.buf, CHUNK_SAMPLES);
            if (got == 0) {
                break;
            }

            got -= got % AUDIO_BLOCK_SAMPLES;
            if (got == 0) {
                break;
            }
            ctx.count = got;
            xSemaphoreGive(ctx.work);
            xSemaphoreTake(ctx.done, portMAX_DELAY);

            if (wav_write(&w, ctx.buf, got) != ESP_OK) {
                err = ESP_FAIL;
                break;
            }
            written += (uint32_t)got;

            if (!usb_msc_mounted()) {
                printf("  the stick was removed after %" PRIu32 " samples\n",
                       written);
                err = ESP_ERR_INVALID_STATE;
                break;
            }
        }

        double secs = (esp_timer_get_time() - t0) / 1e6;
        esp_err_t close_err = wav_close_write(&w);
        wav_close_read(&r);
        if (err == ESP_OK) {
            err = close_err;
        }
        if (err == ESP_OK) {
            double audio = (double)written / WAV_RATE;
            printf("  %" PRIu32 " samples (%.2f s) in %.1f s (%.2fx realtime)\n",
                   written, audio, secs, audio / (secs > 0 ? secs : 1));
        } else {
            printf("  FAILED (%s)\n", esp_err_to_name(err));
        }
    }

    ctx.count = 0;
    xSemaphoreGive(ctx.work);
    xSemaphoreTake(ctx.done, portMAX_DELAY);

    free(ctx.buf);
    vSemaphoreDelete(ctx.work);
    vSemaphoreDelete(ctx.done);
    return err;

cleanup:
    free(ctx.buf);
    if (ctx.work) {
        vSemaphoreDelete(ctx.work);
    }
    if (ctx.done) {
        vSemaphoreDelete(ctx.done);
    }
    return ESP_ERR_NO_MEM;
}
