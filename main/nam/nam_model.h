#pragma once

#include <stddef.h>
#include <stdint.h>

#include "nam_a2_model.h"

typedef struct {
    size_t total_words;
    size_t rechannel_w;
    size_t head_w;
    struct {
        size_t conv_w;
        size_t conv_b;
        size_t mixin_w;
        size_t l1x1_w;
        size_t l1x1_b;
    } layer[NAM_A2_LAYERS];
} nam_weight_map_t;

const nam_weight_map_t *nam_model_map(void);

size_t nam_model_count(void);
const nam_a2_model_t *nam_model_get(size_t index);
void nam_model_flatten(const nam_a2_model_t *model, int16_t *dst);
