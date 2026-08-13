#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#include "nam_a2_model.h"
#include "nam_kernel_s31.h"

typedef struct nam_a2_state nam_a2_state_t;

nam_a2_state_t *nam_a2_state_create(void);
void nam_a2_state_destroy(nam_a2_state_t *st);

esp_err_t nam_a2_load(nam_a2_state_t *st, const nam_a2_model_t *model);

bool nam_a2_loaded(const nam_a2_state_t *st);

nam_a2_state_t *nam_a2_state_shared(void);

typedef struct {
    const void *rings;
    const void *weights;
    const void *working;
    size_t rings_bytes;
    size_t weights_bytes;
    size_t working_bytes;
} nam_a2_layout_t;

void nam_a2_state_layout(const nam_a2_state_t *st, nam_a2_layout_t *out);

/* Zero history and reset every write position. Not real-time safe. */
void nam_a2_state_clear(nam_a2_state_t *st);

void nam_a2_prewarm(nam_a2_state_t *st);

/* One block: NAM_A2_BLOCK samples of int16 PCM in, the same out. HP1 only. */
void nam_a2_process_block(nam_a2_state_t *st, const int16_t *in, int16_t *out);

uint32_t nam_a2_ring_pow2(uint32_t kernel_size, uint32_t dilation);
