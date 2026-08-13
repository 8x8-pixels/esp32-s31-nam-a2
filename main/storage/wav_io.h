#pragma once

#include <stdint.h>
#include <stdio.h>

#include "esp_err.h"

#define WAV_RATE     48000
#define WAV_BITS     16
#define WAV_CHANNELS 1

typedef struct {
    FILE *f;
    uint32_t samples;        
    long data_start;         
} wav_reader_t;

typedef struct {
    FILE *f;
    uint32_t samples;        
} wav_writer_t;

esp_err_t wav_open_read(const char *path, wav_reader_t *r);

size_t wav_read(wav_reader_t *r, int16_t *dst, size_t count);

void wav_close_read(wav_reader_t *r);

esp_err_t wav_open_write(const char *path, wav_writer_t *w);

esp_err_t wav_write(wav_writer_t *w, const int16_t *src, size_t count);

/* Required to finalize RIFF sizes. */
esp_err_t wav_close_write(wav_writer_t *w);
