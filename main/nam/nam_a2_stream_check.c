#include "nam_a2_check.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "esp_cpu.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "soc/soc.h"

#include "nam_kernel_s31.h"
#include "nam_a2_model.h"
#include "nam_a2_full.h"
#include "nam_model.h"
#include "audio_pipeline.h"
#include "nam_a2_vectors.h"

#define C NAM_A2_CHANNELS
#define E NAM_A2_RESID_EXTRA
#define BLOCK NAM_A2_BLOCK
#define ALIGN 16
#define MAX_TAPS 15

#define TASK_STACK 4096
#define TASK_PRIORITY 5
#define TASK_CORE 1

typedef struct {
    uint32_t z_mismatch;
    uint32_t head_mismatch;
    uint32_t resid_mismatch;
    uint32_t pow2;
    uint32_t wp;
    uint32_t taps_past_wrap;    
    bool alloc_ok;
} ring_result_t;

typedef struct {
    ring_result_t sets[NAM_A2_VEC_SETS];
    TaskHandle_t caller;
} ring_run_t;

static int16_t *check_alloc(size_t bytes, bool *ok)
{
    void *p = heap_caps_aligned_alloc(ALIGN, bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (p == NULL) {
        *ok = false;
        return NULL;
    }
    uintptr_t a = (uintptr_t)p;
    if (a < SOC_DRAM_LOW || a + bytes > SOC_DRAM_HIGH) {
        printf("nam: %p is not PIE-reachable\n", p);
        *ok = false;
    }
    return (int16_t *)p;
}

static void split_resid(int16_t *resid, const int32_t *wide, uint32_t n)
{
    for (uint32_t s = 0; s < n; s++) {
        for (int c = 0; c < C; c++) {
            int32_t v = wide[s * C + c];
            int32_t hi = v >> E;
            resid[s * 2 * C + c] =
                (int16_t)(hi > 32767 ? 32767 : (hi < -32768 ? -32768 : hi));
            resid[s * 2 * C + C + c] = (int16_t)(v - (hi << E));
        }
    }
}

static void ring_check_set(const nam_a2_vec_set_t *v, ring_result_t *r)
{
    const nam_a2_layer_t *L = &nam_a2_model.layers[v->layer];
    const uint32_t K = L->kernel_size;
    const uint32_t D = L->dilation;
    const uint32_t lookback = (K - 1) * D;
    const uint32_t pow2 = nam_a2_ring_pow2(K, D);
    const uint32_t mask = pow2 - 1;

    const uint32_t wp = pow2 - BLOCK / 2;

    static int16_t expect[BLOCK * 2 * C];
    const int16_t *taps[MAX_TAPS];
    nam_a2_layer_ctx_t ctx;

    bool ok = true;
    int16_t *ring = check_alloc((size_t)(pow2 + BLOCK) * C * sizeof(int16_t), &ok);
    int16_t *cond = check_alloc(BLOCK * sizeof(int16_t) + ALIGN, &ok);
    int16_t *z = check_alloc((size_t)BLOCK * C * sizeof(int16_t), &ok);
    int16_t *head_sum = check_alloc((size_t)BLOCK * C * sizeof(int16_t), &ok);
    int16_t *resid = check_alloc((size_t)BLOCK * 2 * C * sizeof(int16_t), &ok);
    int16_t *consts = check_alloc(NAM_A2_CONST_VECTORS * C * sizeof(int16_t), &ok);
    int16_t *conv_w = check_alloc((size_t)K * C * C * sizeof(int16_t), &ok);
    int16_t *conv_b = check_alloc(C * sizeof(int16_t), &ok);
    int16_t *mixin_w = check_alloc(C * sizeof(int16_t), &ok);
    int16_t *l1x1_w = check_alloc((size_t)C * C * sizeof(int16_t), &ok);
    int16_t *l1x1_b = check_alloc(C * sizeof(int16_t), &ok);

    r->alloc_ok = ok;
    r->pow2 = pow2;
    r->wp = wp;
    if (!ok) {
        goto done;
    }

    memcpy(conv_w, L->conv_w, (size_t)K * C * C * sizeof(int16_t));
    memcpy(conv_b, L->conv_b, C * sizeof(int16_t));
    memcpy(mixin_w, L->mixin_w, C * sizeof(int16_t));
    memcpy(l1x1_w, L->l1x1_w, (size_t)C * C * sizeof(int16_t));
    memcpy(l1x1_b, L->l1x1_b, C * sizeof(int16_t));
    for (int i = 0; i < C; i++) {
        consts[NAM_A2_CONST_BC * C + i] = NAM_A2_BIAS_BC;
        consts[NAM_A2_CONST_MASK * C + i] = (int16_t)((1 << E) - 1);
        consts[NAM_A2_CONST_SLOPE * C + i] = NAM_A2_PRELU_SLOPE;
        consts[NAM_A2_CONST_RC_HI * C + i] = (int16_t)(1 << L->rc_hi_exp);
        consts[NAM_A2_CONST_RC_LO * C + i] = (int16_t)(1 << L->rc_exp);
    }

    memset(ring, 0, (size_t)(pow2 + BLOCK) * C * sizeof(int16_t));
    for (uint32_t j = 0; j < v->hist_rows; j++) {
        uint32_t pos = (wp - lookback + j) & mask;
        memcpy(&ring[(size_t)pos * C], &v->hist[(size_t)j * C],
               C * sizeof(int16_t));
    }
    nam_a2_frames_copy(&ring[(size_t)pow2 * C], ring, BLOCK);

    for (uint32_t k = 0; k < K; k++) {
        uint32_t back = (K - 1 - k) * D;
        uint32_t base = (wp - back) & mask;
        taps[k] = &ring[(size_t)base * C];
        if (base + BLOCK > pow2) {
            r->taps_past_wrap++;
        }
    }

    memcpy(cond, v->x_q, BLOCK * sizeof(int16_t));
    memcpy(head_sum, v->head_sum_in, (size_t)BLOCK * C * sizeof(int16_t));
    split_resid(resid, v->resid_in, BLOCK);

    memset(&ctx, 0, sizeof(ctx));
    ctx.taps = taps;
    ctx.cond = cond;
    ctx.z = z;
    ctx.head_sum = head_sum;
    ctx.resid = resid;
    ctx.conv_w = conv_w;
    ctx.conv_b = conv_b;
    ctx.mixin_w = mixin_w;
    ctx.l1x1_w = l1x1_w;
    ctx.l1x1_b = l1x1_b;
    ctx.consts = consts;
    ctx.kernel_size = K;
    ctx.dilation = D;
    ctx.shift_conv = L->shift_conv;
    ctx.shift_head_extra = L->shift_head_extra;
    ctx.shift_1x1 = L->shift_1x1;
    ctx.rc_exp = L->rc_exp;
    ctx.rc_hi_exp = L->rc_hi_exp;

    nam_a2_layer_block(&ctx, BLOCK);

    split_resid(expect, v->resid_out, BLOCK);
    for (uint32_t s = 0; s < BLOCK; s++) {
        for (int c = 0; c < C; c++) {
            if (z[s * C + c] != v->z[s * C + c]) {
                r->z_mismatch++;
            }
            if (head_sum[s * C + c] != v->head_sum_out[s * C + c]) {
                r->head_mismatch++;
            }
            if (resid[s * 2 * C + c] != expect[s * 2 * C + c] ||
                resid[s * 2 * C + C + c] != expect[s * 2 * C + C + c]) {
                r->resid_mismatch++;
            }
        }
    }

done:
    heap_caps_free(ring);
    heap_caps_free(cond);
    heap_caps_free(z);
    heap_caps_free(head_sum);
    heap_caps_free(resid);
    heap_caps_free(consts);
    heap_caps_free(conv_w);
    heap_caps_free(conv_b);
    heap_caps_free(mixin_w);
    heap_caps_free(l1x1_w);
    heap_caps_free(l1x1_b);
}

static void ring_task(void *arg)
{
    ring_run_t *r = (ring_run_t *)arg;
    for (int i = 0; i < NAM_A2_VEC_SETS; i++) {
        ring_check_set(&nam_a2_vec_sets[i], &r->sets[i]);
    }
    xTaskNotifyGive(r->caller);
    vTaskDelete(NULL);
}

void nam_a2_ring_check(void)
{
    static ring_run_t r;   

    memset(&r, 0, sizeof(r));
    r.caller = xTaskGetCurrentTaskHandle();

    if (xTaskCreatePinnedToCore(ring_task, "nam_ring", TASK_STACK, &r, TASK_PRIORITY,
                                NULL, TASK_CORE) != pdPASS) {
        printf("nam: could not start the HP1 task\n");
        return;
    }
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

    printf("NAM A2 ring addressing on HP1, %d samples, against the host fixed model\n",
           BLOCK);
    printf("  %-5s %-4s %-9s %7s %6s %6s %8s\n",
           "layer", "K", "dilation", "ring", "wpos", "wrapd", "mismatch");

    bool exact = true;
    bool alloc_ok = true;
    for (int i = 0; i < NAM_A2_VEC_SETS; i++) {
        const nam_a2_vec_set_t *v = &nam_a2_vec_sets[i];
        const ring_result_t *s = &r.sets[i];
        if (!s->alloc_ok) {
            alloc_ok = false;
            printf("  %-5u %-4u %-9u  allocation failed\n",
                   v->layer, v->kernel_size, v->dilation);
            continue;
        }
        uint32_t bad = s->z_mismatch + s->head_mismatch + s->resid_mismatch;
        if (bad) {
            exact = false;
        }
        printf("  %-5u %-4u %-9u %7" PRIu32 " %6" PRIu32 " %6" PRIu32 " %8" PRIu32 "  %s\n",
               v->layer, v->kernel_size, v->dilation, s->pow2, s->wp,
               s->taps_past_wrap, bad, bad ? "FAIL" : "");
    }

    if (!alloc_ok) {
        printf("  verdict : FAIL (allocation)\n");
        return;
    }
    printf("  verdict : %s\n",
           exact ? "PASS (ring addressing bit-exact across the wrap)"
                 : "FAIL (not bit-exact against the host model)");
}

#define STREAM_BLOCKS NAM_A2_STREAM_BLOCKS

typedef struct {
    bool created;
    bool loaded;
    nam_a2_layout_t layout;
    size_t heap_free;
    size_t heap_largest;

    uint32_t prewarm_us;

    uint32_t blocks_checked;
    uint32_t blocks_bad;
    uint32_t samples_bad;
    int32_t first_bad_block;
    uint32_t first_bad_sample;
    int16_t first_bad_got;
    int16_t first_bad_want;

    TaskHandle_t caller;
} block_run_t;

static void block_task(void *arg)
{
    block_run_t *r = (block_run_t *)arg;
    int16_t out[BLOCK];

    r->first_bad_block = -1;

    nam_a2_state_t *st = nam_a2_state_shared();
    if (st == NULL) {
        xTaskNotifyGive(r->caller);
        vTaskDelete(NULL);
        return;
    }
    r->created = true;
    r->loaded = nam_a2_loaded(st);
    if (!r->loaded) {
        xTaskNotifyGive(r->caller);
        vTaskDelete(NULL);
        return;
    }
    nam_a2_state_layout(st, &r->layout);
    nam_a2_state_clear(st);

    r->heap_free = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    r->heap_largest =
        heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);

    int64_t t0 = esp_timer_get_time();
    nam_a2_prewarm(st);
    r->prewarm_us = (uint32_t)(esp_timer_get_time() - t0);

    const int16_t *oracle = nam_a2_vec_stream_out;

    audio_pipeline_dc_reset();

    for (uint32_t b = 0; b < STREAM_BLOCKS; b++) {
        const int16_t *in = &nam_a2_vec_stream_x[b * BLOCK];
        const int16_t *want = &oracle[b * BLOCK];
        nam_a2_process_block(st, in, out);
        audio_pipeline_dc_block(out, BLOCK);
        r->blocks_checked++;

        uint32_t bad = 0;
        for (uint32_t s = 0; s < BLOCK; s++) {
            if (out[s] != want[s]) {
                if (r->first_bad_block < 0) {
                    r->first_bad_block = (int32_t)b;
                    r->first_bad_sample = s;
                    r->first_bad_got = out[s];
                    r->first_bad_want = want[s];
                }
                bad++;
            }
        }
        if (bad) {
            r->blocks_bad++;
            r->samples_bad += bad;
        }
    }

    nam_a2_state_clear(st);
    nam_a2_prewarm(st);
    xTaskNotifyGive(r->caller);
    vTaskDelete(NULL);
}

void nam_a2_block_check(void)
{
    static block_run_t r;

    memset(&r, 0, sizeof(r));
    r.caller = xTaskGetCurrentTaskHandle();

    if (xTaskCreatePinnedToCore(block_task, "nam_block", TASK_STACK, &r, TASK_PRIORITY,
                                NULL, TASK_CORE) != pdPASS) {
        printf("nam: could not start the HP1 task\n");
        return;
    }
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

    if (!r.created) {
        printf("nam: state allocation failed; see the reason above\n");
        return;
    }
    if (!r.loaded) {
        printf("nam: the model is not loaded; nothing to check\n");
        return;
    }

    size_t total = r.layout.rings_bytes + r.layout.weights_bytes
                   + r.layout.working_bytes;
    printf("NAM A2 Full on HP1, %d blocks of %d samples, against the host fixed\n"
           "model:\n", STREAM_BLOCKS, BLOCK);
    printf("  model        : %s (sha256:%s)\n",
           nam_a2_model.name, nam_a2_model.sha256);
    printf("  placement (every arena range-checked SIMD-reachable):\n");
    printf("    rings        : %p  %6u bytes\n",
           r.layout.rings, (unsigned)r.layout.rings_bytes);
    printf("    weights      : %p  %6u bytes\n",
           r.layout.weights, (unsigned)r.layout.weights_bytes);
    printf("    working      : %p  %6u bytes\n",
           r.layout.working, (unsigned)r.layout.working_bytes);
    printf("    total        : %18u bytes (%.1f KB)\n",
           (unsigned)total, total / 1024.0);
    printf("    internal free: %u, largest block %u, model resident\n",
           (unsigned)r.heap_free, (unsigned)r.heap_largest);
    printf("  prewarm      : %u blocks of silence in %.1f ms, outside the budget\n",
           (unsigned)(NAM_A2_PREWARM_SAMPLES / BLOCK), r.prewarm_us / 1000.0);
    printf("  blocks       : %" PRIu32 " checked, %" PRIu32 " with mismatches\n",
           r.blocks_checked, r.blocks_bad);
    printf("  samples      : %" PRIu32 " of %" PRIu32 " wrong\n",
           r.samples_bad, r.blocks_checked * BLOCK);

    if (r.first_bad_block >= 0) {
        printf("  first bad    : block %" PRId32 " sample %" PRIu32
               ", got %d want %d\n",
               r.first_bad_block, r.first_bad_sample,
               r.first_bad_got, r.first_bad_want);
        printf("  verdict : FAIL (not bit-exact against the host model)\n");
        return;
    }
    printf("  verdict : PASS (bit-exact over the whole stream, prewarm included)\n");
}

#define PERF_ROUNDS 32
#define PERF_BUCKETS 256

#define PERF_BUCKET_CYCLES (32u * BLOCK)
#define DEADLINE_CYCLES (6500u * BLOCK)

typedef struct {
    bool created;
    uint32_t blocks;
    uint32_t cycles_min;
    uint32_t cycles_max;
    uint64_t cycles_sum;
    uint32_t over_deadline;
    uint32_t overflow;          
    uint32_t hist[PERF_BUCKETS];
    TaskHandle_t caller;
} perf_run_t;

static void perf_task(void *arg)
{
    perf_run_t *r = (perf_run_t *)arg;
    int16_t out[BLOCK];

    nam_a2_state_t *st = nam_a2_state_shared();
    if (st == NULL) {
        xTaskNotifyGive(r->caller);
        vTaskDelete(NULL);
        return;
    }
    r->created = true;
    r->cycles_min = UINT32_MAX;
    nam_a2_state_clear(st);
    nam_a2_prewarm(st);

    audio_pipeline_dc_reset();

    for (uint32_t round = 0; round < PERF_ROUNDS; round++) {
        for (uint32_t b = 0; b < STREAM_BLOCKS; b++) {
            const int16_t *in = &nam_a2_vec_stream_x[b * BLOCK];
            uint32_t t0 = esp_cpu_get_cycle_count();
            nam_a2_process_block(st, in, out);
            audio_pipeline_dc_block(out, BLOCK);
            uint32_t dt = esp_cpu_get_cycle_count() - t0;

            r->blocks++;
            r->cycles_sum += dt;
            if (dt < r->cycles_min) {
                r->cycles_min = dt;
            }
            if (dt > r->cycles_max) {
                r->cycles_max = dt;
            }
            if (dt > DEADLINE_CYCLES) {
                r->over_deadline++;
            }
            uint32_t bucket = dt / PERF_BUCKET_CYCLES;
            if (bucket < PERF_BUCKETS) {
                r->hist[bucket]++;
            } else {
                r->overflow++;
            }
        }
    }

    nam_a2_state_clear(st);
    nam_a2_prewarm(st);
    xTaskNotifyGive(r->caller);
    vTaskDelete(NULL);
}

static uint32_t perf_quantile(const perf_run_t *r, double q)
{
    uint32_t want = (uint32_t)(q * (double)r->blocks);
    if (want < 1) {
        want = 1;
    }
    uint32_t seen = 0;
    for (int i = 0; i < PERF_BUCKETS; i++) {
        seen += r->hist[i];
        if (seen >= want) {
            return (uint32_t)(i + 1) * PERF_BUCKET_CYCLES;
        }
    }
    return 0;
}

void nam_a2_perf(void)
{
    static perf_run_t r;

    memset(&r, 0, sizeof(r));
    r.caller = xTaskGetCurrentTaskHandle();

    if (xTaskCreatePinnedToCore(perf_task, "nam_perf", TASK_STACK, &r, TASK_PRIORITY,
                                NULL, TASK_CORE) != pdPASS) {
        printf("nam: could not start the HP1 task\n");
        return;
    }
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

    if (!r.created) {
        printf("nam: state allocation failed; see the reason above\n");
        return;
    }

    const double n = (double)BLOCK;
    double pmin = r.cycles_min / n;
    double pavg = (double)r.cycles_sum / (double)r.blocks / n;
    double pmax = r.cycles_max / n;
    uint32_t q99 = perf_quantile(&r, 0.99);
    uint32_t q999 = perf_quantile(&r, 0.999);

    printf("NAM A2 intrinsic block cost on HP1, %" PRIu32 " blocks of %d samples\n",
           r.blocks, BLOCK);
    printf("  cycles/sample: %.1f min, %.1f mean, %.1f max\n", pmin, pavg, pmax);
    if (q99 && q999) {
        printf("               : %.0f p99, %.0f p999 (bucket upper edges, +-%d)\n",
               q99 / n, q999 / n, PERF_BUCKET_CYCLES / BLOCK);
    } else {
        printf("               : p99/p999 past the histogram; %" PRIu32
               " blocks over %d cycles\n", r.overflow,
               PERF_BUCKETS * PERF_BUCKET_CYCLES);
    }
    printf("  us/block     : %.1f min, %.1f max, against a %.1f us deadline\n",
           r.cycles_min / 320.0, r.cycles_max / 320.0, DEADLINE_CYCLES / 320.0);
    printf("  over 6500    : %" PRIu32 " of %" PRIu32 " blocks\n",
           r.over_deadline, r.blocks);

    printf("  requirement  : <6500 %s (%.0f cycles/sample margin)\n",
           pmax < 6500.0 ? "MET " : "MISS", 6500.0 - pmax);
}
