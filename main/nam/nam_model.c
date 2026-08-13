#include "nam_model.h"

#include <stdbool.h>
#include <string.h>

#define C NAM_A2_CHANNELS

static nam_weight_map_t s_map;
static bool s_map_built;

static const nam_a2_model_t *const s_models[] = {
    &nam_a2_model,
};

size_t nam_model_count(void)
{
    return sizeof(s_models) / sizeof(s_models[0]);
}

const nam_a2_model_t *nam_model_get(size_t index)
{
    return index < nam_model_count() ? s_models[index] : NULL;
}

const nam_weight_map_t *nam_model_map(void)
{
    if (s_map_built) {
        return &s_map;
    }

    const nam_a2_layer_t *L = s_models[0]->layers;
    size_t w = 0;

    s_map.rechannel_w = w;  w += C;
    s_map.head_w = w;       w += (size_t)NAM_A2_HEAD_TAPS * C;
    for (int i = 0; i < NAM_A2_LAYERS; i++) {
        s_map.layer[i].conv_w = w;  w += (size_t)L[i].kernel_size * C * C;
        s_map.layer[i].conv_b = w;  w += C;
        s_map.layer[i].mixin_w = w; w += C;
        s_map.layer[i].l1x1_w = w;  w += (size_t)C * C;
        s_map.layer[i].l1x1_b = w;  w += C;
    }
    s_map.total_words = w;
    s_map_built = true;
    return &s_map;
}

void nam_model_flatten(const nam_a2_model_t *model, int16_t *dst)
{
    const nam_weight_map_t *map = nam_model_map();

    memcpy(dst + map->rechannel_w, model->rechannel_w,
           C * sizeof(int16_t));
    memcpy(dst + map->head_w, model->head_w,
           (size_t)NAM_A2_HEAD_TAPS * C * sizeof(int16_t));
    for (int i = 0; i < NAM_A2_LAYERS; i++) {
        const nam_a2_layer_t *L = &model->layers[i];
        memcpy(dst + map->layer[i].conv_w, L->conv_w,
               (size_t)L->kernel_size * C * C * sizeof(int16_t));
        memcpy(dst + map->layer[i].conv_b, L->conv_b, C * sizeof(int16_t));
        memcpy(dst + map->layer[i].mixin_w, L->mixin_w, C * sizeof(int16_t));
        memcpy(dst + map->layer[i].l1x1_w, L->l1x1_w,
               (size_t)C * C * sizeof(int16_t));
        memcpy(dst + map->layer[i].l1x1_b, L->l1x1_b, C * sizeof(int16_t));
    }
}
