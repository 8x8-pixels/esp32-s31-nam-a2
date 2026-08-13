#include "nam_a2_full.h"

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "soc/soc.h"

#include "nam_a2_diag.h"
#include "nam_model.h"
#if NAM_A2_DIAG
#include "esp_cpu.h"
#define DIAG_STAMP(i) (stamps[i] = esp_cpu_get_cycle_count())
#else
#define DIAG_STAMP(i) ((void)0)
#endif

#define C NAM_A2_CHANNELS
#define E NAM_A2_RESID_EXTRA
#define BLOCK NAM_A2_BLOCK
#define HEAD_PAD (NAM_A2_HEAD_TAPS - 1)
#define ALIGN 16
#define MAX_TAPS 15

_Static_assert(BLOCK >= HEAD_PAD, "the head carry would overlap its own source");
_Static_assert(C * 2 == ALIGN, "a frame is expected to be exactly one vector");

typedef struct {
    int16_t *ring;              
    uint32_t pow2;
    uint32_t mask;
    uint32_t wp;                
    uint32_t lookback;
    const int16_t *taps[MAX_TAPS];
    nam_a2_layer_ctx_t ctx;
} layer_state_t;

#define SIMD_CORE 1

struct nam_a2_state {
    layer_state_t layer[NAM_A2_LAYERS];

    _Atomic bool loaded;

    uint8_t shift_rechannel;
    uint8_t shift_head;
    int64_t head_b_q64;

    int16_t *rings;             
    int16_t *weights;           
    int16_t *working;           
    size_t rings_bytes;
    size_t weights_bytes;
    size_t working_bytes;

    int16_t *cond;              
    int16_t *z;                 
    int16_t *resid;             
    int16_t *head_hist;         
    int16_t *head_words;        
    int16_t *consts;            
    int16_t *zero;              

    const int16_t *rechannel_w;
    const int16_t *head_w;
};

uint32_t nam_a2_ring_pow2(uint32_t kernel_size, uint32_t dilation)
{
    uint32_t need = (kernel_size - 1) * dilation + BLOCK;
    uint32_t p = 1;
    while (p < need) {
        p <<= 1;
    }
    return p;
}

static int16_t *arena(size_t bytes, bool *ok, const char *what)
{
    void *p = heap_caps_aligned_alloc(ALIGN, bytes,
                                      MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (p == NULL) {
        printf("nam: %s: %u bytes unavailable\n", what, (unsigned)bytes);
        *ok = false;
        return NULL;
    }
    uintptr_t a = (uintptr_t)p;
    if (a < SOC_DRAM_LOW || a + bytes > SOC_DRAM_HIGH) {
        printf("nam: %s at %p is not SIMD-reachable\n", what, p);
        *ok = false;
    }
    return (int16_t *)p;
}

typedef struct {
    int16_t *base;
    size_t used;      
} bump_t;

static int16_t *bump(bump_t *b, size_t count)
{
    int16_t *p = b->base + b->used;
    b->used += count;
    return p;
}

nam_a2_state_t *nam_a2_state_create(void)
{
    bool ok = true;

    nam_a2_state_t *st = heap_caps_calloc(1, sizeof(*st),
                                          MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (st == NULL) {
        printf("nam: state struct unavailable\n");
        return NULL;
    }
    atomic_store_explicit(&st->loaded, false, memory_order_relaxed);

    const nam_a2_layer_t *ref = nam_model_get(0)->layers;
    size_t ring_words = 0;
    for (int i = 0; i < NAM_A2_LAYERS; i++) {
        const nam_a2_layer_t *L = &ref[i];
        if (L->kernel_size > MAX_TAPS) {
            printf("nam: layer %d kernel_size %u exceeds the tap array\n",
                   i, L->kernel_size);
            heap_caps_free(st);
            return NULL;
        }
        st->layer[i].pow2 = nam_a2_ring_pow2(L->kernel_size, L->dilation);
        st->layer[i].mask = st->layer[i].pow2 - 1;
        st->layer[i].lookback = (uint32_t)(L->kernel_size - 1) * L->dilation;
        ring_words += (size_t)(st->layer[i].pow2 + BLOCK) * C;
    }

    const nam_weight_map_t *map = nam_model_map();
    size_t weight_words = map->total_words;

    size_t working_words = (size_t)BLOCK                    
                           + (size_t)BLOCK * C              
                           + (size_t)BLOCK * 2 * C          
                           + (size_t)(HEAD_PAD + BLOCK) * C 
                           + (size_t)BLOCK * 3 * C          
                           + (size_t)NAM_A2_LAYERS * NAM_A2_CONST_VECTORS * C
                           + C;                             

    st->rings_bytes = ring_words * sizeof(int16_t);
    st->weights_bytes = weight_words * sizeof(int16_t);
    st->working_bytes = working_words * sizeof(int16_t);

    st->rings = arena(st->rings_bytes, &ok, "rings");
    st->weights = arena(st->weights_bytes, &ok, "weights");
    st->working = arena(st->working_bytes, &ok, "working");
    if (!ok) {
        nam_a2_state_destroy(st);
        return NULL;
    }

    {
        bump_t b = { st->rings, 0 };
        for (int i = 0; i < NAM_A2_LAYERS; i++) {
            st->layer[i].ring = bump(&b, (size_t)(st->layer[i].pow2 + BLOCK) * C);
        }
    }

    {
        bump_t b = { st->working, 0 };
        st->cond = bump(&b, BLOCK);
        st->z = bump(&b, (size_t)BLOCK * C);
        st->resid = bump(&b, (size_t)BLOCK * 2 * C);
        st->head_hist = bump(&b, (size_t)(HEAD_PAD + BLOCK) * C);
        st->head_words = bump(&b, (size_t)BLOCK * 3 * C);
        st->consts = bump(&b, (size_t)NAM_A2_LAYERS * NAM_A2_CONST_VECTORS * C);
        st->zero = bump(&b, C);
        memset(st->zero, 0, C * sizeof(int16_t));
    }

    st->rechannel_w = st->weights + map->rechannel_w;
    st->head_w = st->weights + map->head_w;
    for (int i = 0; i < NAM_A2_LAYERS; i++) {
        layer_state_t *ls = &st->layer[i];
        nam_a2_layer_ctx_t *ctx = &ls->ctx;
        ctx->taps = ls->taps;
        ctx->cond = st->cond;
        ctx->z = st->z;

        ctx->head_sum = st->head_hist + (size_t)HEAD_PAD * C;
        ctx->resid = st->resid;
        ctx->consts = st->consts + (size_t)i * NAM_A2_CONST_VECTORS * C;
        ctx->conv_w = st->weights + map->layer[i].conv_w;
        ctx->conv_b = st->weights + map->layer[i].conv_b;
        ctx->mixin_w = st->weights + map->layer[i].mixin_w;
        ctx->l1x1_w = st->weights + map->layer[i].l1x1_w;
        ctx->l1x1_b = st->weights + map->layer[i].l1x1_b;
    }

    return st;
}

static bool geometry_matches(const nam_a2_state_t *st, const nam_a2_model_t *model)
{
    for (int i = 0; i < NAM_A2_LAYERS; i++) {
        const nam_a2_layer_t *L = &model->layers[i];
        if (L->kernel_size > MAX_TAPS
            || nam_a2_ring_pow2(L->kernel_size, L->dilation) != st->layer[i].pow2
            || (uint32_t)(L->kernel_size - 1) * L->dilation != st->layer[i].lookback) {
            printf("nam: layer %d geometry does not match the arenas\n", i);
            return false;
        }
    }
    return true;
}

esp_err_t nam_a2_load(nam_a2_state_t *st, const nam_a2_model_t *model)
{

    if (st == NULL || model == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (xPortGetCoreID() != SIMD_CORE) {
        printf("nam: the model load must run on HP%d; the SIMD unit is not on "
               "this core\n", SIMD_CORE);
        return ESP_ERR_INVALID_STATE;
    }
    if (!geometry_matches(st, model)) {
        return ESP_ERR_INVALID_STATE;
    }

    atomic_store_explicit(&st->loaded, false, memory_order_relaxed);

    nam_model_flatten(model, st->weights);

    for (int i = 0; i < NAM_A2_LAYERS; i++) {
        const nam_a2_layer_t *L = &model->layers[i];
        nam_a2_layer_ctx_t *ctx = &st->layer[i].ctx;

        int16_t *k = st->consts + (size_t)i * NAM_A2_CONST_VECTORS * C;
        for (int c = 0; c < C; c++) {
            k[NAM_A2_CONST_BC * C + c] = NAM_A2_BIAS_BC;
            k[NAM_A2_CONST_MASK * C + c] = (int16_t)((1 << E) - 1);
            k[NAM_A2_CONST_SLOPE * C + c] = NAM_A2_PRELU_SLOPE;
            k[NAM_A2_CONST_RC_HI * C + c] = (int16_t)(1 << L->rc_hi_exp);
            k[NAM_A2_CONST_RC_LO * C + c] = (int16_t)(1 << L->rc_exp);
        }

        ctx->kernel_size = L->kernel_size;
        ctx->dilation = L->dilation;
        ctx->shift_conv = L->shift_conv;
        ctx->shift_head_extra = L->shift_head_extra;
        ctx->shift_1x1 = L->shift_1x1;
        ctx->rc_exp = L->rc_exp;
        ctx->rc_hi_exp = L->rc_hi_exp;
    }

    st->shift_rechannel = model->shift_rechannel;
    st->shift_head = model->shift_head;
    st->head_b_q64 = model->head_b_q64;

    nam_a2_state_clear(st);
    nam_a2_prewarm(st);

    /* Publish the completed arena to HP0. */
    atomic_store_explicit(&st->loaded, true, memory_order_release);
    return ESP_OK;
}

bool nam_a2_loaded(const nam_a2_state_t *st)
{
    if (st == NULL) {
        return false;
    }
    return atomic_load_explicit((_Atomic bool *)&st->loaded,
                                memory_order_acquire);
}

nam_a2_state_t *nam_a2_state_shared(void)
{
    static nam_a2_state_t *shared;

    if (shared == NULL) {
        shared = nam_a2_state_create();
    }
    return shared;
}

void nam_a2_state_destroy(nam_a2_state_t *st)
{
    if (st == NULL) {
        return;
    }
    heap_caps_free(st->rings);
    heap_caps_free(st->weights);
    heap_caps_free(st->working);
    heap_caps_free(st);
}

void nam_a2_state_layout(const nam_a2_state_t *st, nam_a2_layout_t *out)
{
    out->rings = st->rings;
    out->weights = st->weights;
    out->working = st->working;
    out->rings_bytes = st->rings_bytes;
    out->weights_bytes = st->weights_bytes;
    out->working_bytes = st->working_bytes;
}

void nam_a2_state_clear(nam_a2_state_t *st)
{
    memset(st->rings, 0, st->rings_bytes);
    memset(st->head_hist, 0, (size_t)(HEAD_PAD + BLOCK) * C * sizeof(int16_t));
    memset(st->resid, 0, (size_t)BLOCK * 2 * C * sizeof(int16_t));
    memset(st->z, 0, (size_t)BLOCK * C * sizeof(int16_t));
    for (int i = 0; i < NAM_A2_LAYERS; i++) {

        st->layer[i].wp = st->layer[i].lookback & st->layer[i].mask;
    }
}

void nam_a2_process_block(nam_a2_state_t *st, const int16_t *in, int16_t *out)
{
    const uint32_t n = BLOCK;
#if NAM_A2_DIAG
    uint32_t stamps[NAM_A2_DIAG_STAMPS];
    uint32_t wrap_mask = 0;
    uint32_t tick0 = xTaskGetTickCount();
#endif
    DIAG_STAMP(0);

    memcpy(st->cond, in, n * sizeof(int16_t));

    nam_a2_rechannel_block(st->cond, st->rechannel_w, st->resid,
                           st->consts + NAM_A2_CONST_MASK * C,
                           (int)st->shift_rechannel - E, n);

    nam_a2_frames_copy(st->head_hist, st->head_hist + (size_t)n * C, HEAD_PAD);
    nam_a2_frames_fill(st->head_hist + (size_t)HEAD_PAD * C, st->zero, n);

    DIAG_STAMP(NAM_A2_DIAG_SEG_PRE);

    for (int i = 0; i < NAM_A2_LAYERS; i++) {
        layer_state_t *ls = &st->layer[i];
        const uint32_t wp = ls->wp;
        const uint32_t K = ls->ctx.kernel_size;
        const uint32_t D = ls->ctx.dilation;

        uint32_t first = ls->pow2 - wp;
        if (first > n) {
            first = n;
        }
        nam_a2_frames_gather(ls->ring + (size_t)wp * C, st->resid, C * 2, first);
        if (first < n) {
            nam_a2_frames_gather(ls->ring, st->resid + (size_t)first * 2 * C,
                                 C * 2, n - first);
        }

        nam_a2_frames_copy(ls->ring + (size_t)ls->pow2 * C, ls->ring, BLOCK);

        for (uint32_t k = 0; k < K; k++) {
            uint32_t back = (K - 1 - k) * D;
            ls->taps[k] = ls->ring + (size_t)((wp - back) & ls->mask) * C;
        }

        nam_a2_layer_block(&ls->ctx, n);
        ls->wp = (wp + n) & ls->mask;
#if NAM_A2_DIAG
        if (first < n) {
            wrap_mask |= 1u << i;
        }
#endif
        DIAG_STAMP(NAM_A2_DIAG_SEG_LAYER0 + i);
    }

    nam_a2_head_block(st->head_hist, st->head_w, st->head_words, n);

    const int64_t head_b = st->head_b_q64;
    const int shift_head = st->shift_head;

    for (uint32_t s = 0; s < n; s++) {
        const int16_t *w3 = &st->head_words[s * 3 * C];
        int64_t acc = head_b;
        for (int c = 0; c < C; c++) {
            uint64_t lane = (uint64_t)(uint16_t)w3[c]
                          | ((uint64_t)(uint16_t)w3[C + c] << 16)
                          | ((uint64_t)(uint16_t)w3[2 * C + c] << 32);
            if (lane & (UINT64_C(1) << 47)) {   
                lane |= ~((UINT64_C(1) << 48) - 1);
            }
            acc += (int64_t)lane;
        }
        int64_t y = acc >> shift_head;
        out[s] = (int16_t)(y > 32767 ? 32767 : (y < -32768 ? -32768 : y));
    }

    DIAG_STAMP(NAM_A2_DIAG_SEG_HEAD);
#if NAM_A2_DIAG
    nam_a2_diag_block(stamps, wrap_mask,
                      st->layer[NAM_A2_LAYERS - 1].wp,
                      (uint32_t)(xTaskGetTickCount() - tick0));
#endif
}

void nam_a2_prewarm(nam_a2_state_t *st)
{
    int16_t silence[BLOCK];
    int16_t sink[BLOCK];

    memset(silence, 0, sizeof(silence));
    for (uint32_t i = 0; i < NAM_A2_PREWARM_SAMPLES / BLOCK; i++) {
        nam_a2_process_block(st, silence, sink);
    }
}
