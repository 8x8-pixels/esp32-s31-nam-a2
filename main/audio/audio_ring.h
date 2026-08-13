#pragma once

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint8_t *data;
    size_t capacity;
    _Atomic size_t write_index;
    _Atomic size_t read_index;
} audio_ring_t;

void audio_ring_init(audio_ring_t *buf, size_t capacity);
bool audio_ring_write(audio_ring_t *buf, const uint8_t *data, size_t len);
bool audio_ring_read(audio_ring_t *buf, uint8_t *data, size_t len);
size_t audio_ring_available(const audio_ring_t *buf);
