#include "audio_ring.h"

#include <string.h>

#include "esp_heap_caps.h"

void audio_ring_init(audio_ring_t *buf, size_t capacity)
{
    buf->data = heap_caps_malloc(capacity, MALLOC_CAP_INTERNAL);
    buf->capacity = capacity;
    atomic_init(&buf->write_index, 0);
    atomic_init(&buf->read_index, 0);
}

size_t audio_ring_available(const audio_ring_t *buf)
{
    size_t w = atomic_load_explicit(&buf->write_index, memory_order_acquire);
    size_t r = atomic_load_explicit(&buf->read_index, memory_order_acquire);
    return w - r;
}

bool audio_ring_write(audio_ring_t *buf, const uint8_t *data, size_t len)
{
    size_t w = atomic_load_explicit(&buf->write_index, memory_order_relaxed);
    size_t r = atomic_load_explicit(&buf->read_index, memory_order_acquire);

    if (len > buf->capacity - (w - r)) {
        return false;
    }

    for (size_t i = 0; i < len; i++) {
        buf->data[(w + i) % buf->capacity] = data[i];
    }

    atomic_store_explicit(&buf->write_index, w + len, memory_order_release);
    return true;
}

bool audio_ring_read(audio_ring_t *buf, uint8_t *data, size_t len)
{
    size_t w = atomic_load_explicit(&buf->write_index, memory_order_acquire);
    size_t r = atomic_load_explicit(&buf->read_index, memory_order_relaxed);

    if (len > w - r) {
        return false;
    }

    for (size_t i = 0; i < len; i++) {
        data[i] = buf->data[(r + i) % buf->capacity];
    }

    atomic_store_explicit(&buf->read_index, r + len, memory_order_release);
    return true;
}
