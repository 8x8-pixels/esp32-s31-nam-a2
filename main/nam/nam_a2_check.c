#include "nam_a2_check.h"

#include <stdio.h>
#include <inttypes.h>
#include <string.h>

#include "esp_cpu.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "soc/soc.h"

#include "nam_kernel_s31.h"
#include "nam_a2_model.h"
#include "nam_a2_vectors.h"

#define C NAM_A2_CHANNELS
#define E NAM_A2_RESID_EXTRA
#define ALIGN 16

#define TASK_STACK 4096
#define TASK_PRIORITY 5
#define TASK_CORE 1

#define TIMED_RUNS 64

#define OUTLIER_RATIO 1.05

_Static_assert(offsetof(nam_a2_layer_ctx_t, taps) == 0, "ctx layout");
_Static_assert(offsetof(nam_a2_layer_ctx_t, cond) == 4, "ctx layout");
_Static_assert(offsetof(nam_a2_layer_ctx_t, z) == 8, "ctx layout");
_Static_assert(offsetof(nam_a2_layer_ctx_t, head_sum) == 12, "ctx layout");
_Static_assert(offsetof(nam_a2_layer_ctx_t, resid) == 16, "ctx layout");
_Static_assert(offsetof(nam_a2_layer_ctx_t, conv_w) == 24, "ctx layout");
_Static_assert(offsetof(nam_a2_layer_ctx_t, conv_b) == 28, "ctx layout");
_Static_assert(offsetof(nam_a2_layer_ctx_t, mixin_w) == 32, "ctx layout");
_Static_assert(offsetof(nam_a2_layer_ctx_t, l1x1_w) == 36, "ctx layout");
_Static_assert(offsetof(nam_a2_layer_ctx_t, l1x1_b) == 40, "ctx layout");
_Static_assert(offsetof(nam_a2_layer_ctx_t, consts) == 44, "ctx layout");
_Static_assert(offsetof(nam_a2_layer_ctx_t, kernel_size) == 48, "ctx layout");
_Static_assert(offsetof(nam_a2_layer_ctx_t, dilation) == 52, "ctx layout");
_Static_assert(offsetof(nam_a2_layer_ctx_t, shift_conv) == 56, "ctx layout");
_Static_assert(offsetof(nam_a2_layer_ctx_t, shift_head_extra) == 60, "ctx layout");
_Static_assert(offsetof(nam_a2_layer_ctx_t, shift_1x1) == 64, "ctx layout");

_Static_assert(NAM_A2_PRELU_SHIFT == 15, "kernel copy of PRELU_SHIFT");
_Static_assert(NAM_A2_RESID_EXTRA == 8, "kernel copy of RESID_EXTRA");

typedef struct {
    int16_t *hist;
    int16_t *cond;
    int16_t *z;
    int16_t *head_sum;
    int16_t *resid;
    int16_t *consts;
    int16_t *conv_w;
    int16_t *conv_b;
    int16_t *mixin_w;
    int16_t *l1x1_w;
    int16_t *l1x1_b;

    const int16_t *taps[15];
    bool ok;
} bufs_t;

static void *alloc16(size_t bytes, bool *ok)
{
    void *p = heap_caps_aligned_alloc(ALIGN, bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (p == NULL) {
        *ok = false;
        return NULL;
    }
    /* S31 SIMD loads require SOC_DRAM_LOW..SOC_DRAM_HIGH. */
    uintptr_t a = (uintptr_t)p;
    if (a < SOC_DRAM_LOW || a + bytes > SOC_DRAM_HIGH) {
        printf("nam: %p is not PIE-reachable\n", p);
        *ok = false;
    }
    return p;
}

static void free_bufs(bufs_t *b)
{
    heap_caps_free(b->hist);
    heap_caps_free(b->cond);
    heap_caps_free(b->z);
    heap_caps_free(b->head_sum);
    heap_caps_free(b->resid);
    heap_caps_free(b->consts);
    heap_caps_free(b->conv_w);
    heap_caps_free(b->conv_b);
    heap_caps_free(b->mixin_w);
    heap_caps_free(b->l1x1_w);
    heap_caps_free(b->l1x1_b);
}

static bool setup(bufs_t *b, const nam_a2_layer_t *L, uint32_t samples, uint32_t hist_rows)
{
    memset(b, 0, sizeof(*b));
    b->ok = true;

    if (L->kernel_size > sizeof(b->taps) / sizeof(b->taps[0])) {
        printf("nam: kernel_size %u exceeds the tap array\n", L->kernel_size);
        b->ok = false;
        return false;
    }

    size_t conv_w_bytes = (size_t)L->kernel_size * C * C * sizeof(int16_t);

    b->hist = alloc16(hist_rows * C * sizeof(int16_t), &b->ok);
    b->cond = alloc16(samples * sizeof(int16_t) + ALIGN, &b->ok);
    b->z = alloc16(samples * C * sizeof(int16_t), &b->ok);
    b->head_sum = alloc16(samples * C * sizeof(int16_t), &b->ok);
    b->resid = alloc16(samples * 2 * C * sizeof(int16_t), &b->ok);
    b->consts = alloc16(NAM_A2_CONST_VECTORS * C * sizeof(int16_t), &b->ok);
    b->conv_w = alloc16(conv_w_bytes, &b->ok);
    b->conv_b = alloc16(C * sizeof(int16_t), &b->ok);
    b->mixin_w = alloc16(C * sizeof(int16_t), &b->ok);
    b->l1x1_w = alloc16(C * C * sizeof(int16_t), &b->ok);
    b->l1x1_b = alloc16(C * sizeof(int16_t), &b->ok);
    if (!b->ok) {
        return false;
    }

    memcpy(b->conv_w, L->conv_w, conv_w_bytes);
    memcpy(b->conv_b, L->conv_b, C * sizeof(int16_t));
    memcpy(b->mixin_w, L->mixin_w, C * sizeof(int16_t));
    memcpy(b->l1x1_w, L->l1x1_w, C * C * sizeof(int16_t));
    memcpy(b->l1x1_b, L->l1x1_b, C * sizeof(int16_t));

    for (int i = 0; i < C; i++) {
        b->consts[NAM_A2_CONST_BC * C + i] = NAM_A2_BIAS_BC;
        b->consts[NAM_A2_CONST_MASK * C + i] = (int16_t)((1 << E) - 1);
        b->consts[NAM_A2_CONST_SLOPE * C + i] = NAM_A2_PRELU_SLOPE;
        b->consts[NAM_A2_CONST_RC_HI * C + i] = (int16_t)(1 << L->rc_hi_exp);
        b->consts[NAM_A2_CONST_RC_LO * C + i] = (int16_t)(1 << L->rc_exp);
    }
    return true;
}

static void fill_ctx(nam_a2_layer_ctx_t *ctx, bufs_t *b, const nam_a2_layer_t *L)
{
    memset(ctx, 0, sizeof(*ctx));

    for (uint32_t k = 0; k < L->kernel_size; k++) {
        b->taps[k] = b->hist + (size_t)k * L->dilation * C;
    }
    ctx->taps = b->taps;
    ctx->cond = b->cond;
    ctx->z = b->z;
    ctx->head_sum = b->head_sum;
    ctx->resid = b->resid;
    ctx->conv_w = b->conv_w;
    ctx->conv_b = b->conv_b;
    ctx->mixin_w = b->mixin_w;
    ctx->l1x1_w = b->l1x1_w;
    ctx->l1x1_b = b->l1x1_b;
    ctx->consts = b->consts;
    ctx->kernel_size = L->kernel_size;
    ctx->dilation = L->dilation;
    ctx->shift_conv = L->shift_conv;
    ctx->shift_head_extra = L->shift_head_extra;
    ctx->shift_1x1 = L->shift_1x1;
    ctx->rc_exp = L->rc_exp;
    ctx->rc_hi_exp = L->rc_hi_exp;
}

typedef struct {
    uint32_t z_mismatch;
    uint32_t head_mismatch;
    uint32_t resid_mismatch;

    uint32_t cycles_min;
    uint32_t cycles_max;
    uint64_t cycles_sum;
    uint32_t runs;
    uint32_t outliers;   
    bool alloc_ok;
} set_result_t;

typedef struct {
    set_result_t sets[NAM_A2_VEC_SETS];
    uint32_t overhead_min;
    uint32_t overhead_max;
    uint32_t overhead_raw_max;
    uint32_t rechannel_mismatch;
    uint32_t head_mismatch_pcm;
    TaskHandle_t caller;
} run_t;

static void measure_set(const nam_a2_vec_set_t *v, set_result_t *r)
{
    const nam_a2_layer_t *L = &nam_a2_model.layers[v->layer];
    bufs_t b;

    r->alloc_ok = setup(&b, L, NAM_A2_VEC_SAMPLES, v->hist_rows);
    if (!r->alloc_ok) {
        return;
    }

    memcpy(b.hist, v->hist, (size_t)v->hist_rows * C * sizeof(int16_t));
    memcpy(b.cond, v->x_q, NAM_A2_VEC_SAMPLES * sizeof(int16_t));
    memcpy(b.head_sum, v->head_sum_in, NAM_A2_VEC_SAMPLES * C * sizeof(int16_t));

    for (int s = 0; s < NAM_A2_VEC_SAMPLES; s++) {
        for (int c = 0; c < C; c++) {
            int32_t v32 = v->resid_in[s * C + c];
            int32_t hi = v32 >> E;
            b.resid[s * 2 * C + c] =
                (int16_t)(hi > 32767 ? 32767 : (hi < -32768 ? -32768 : hi));
            b.resid[s * 2 * C + C + c] = (int16_t)(v32 - (hi << E));
        }
    }

    nam_a2_layer_ctx_t ctx;
    fill_ctx(&ctx, &b, L);
    nam_a2_layer_block(&ctx, NAM_A2_VEC_SAMPLES);

    for (int s = 0; s < NAM_A2_VEC_SAMPLES; s++) {
        for (int c = 0; c < C; c++) {
            if (b.z[s * C + c] != v->z[s * C + c]) {
                r->z_mismatch++;
            }
            if (b.head_sum[s * C + c] != v->head_sum_out[s * C + c]) {
                r->head_mismatch++;
            }
            int32_t v32 = v->resid_out[s * C + c];
            int32_t hi = v32 >> E;
            int16_t hi_s = (int16_t)(hi > 32767 ? 32767 : (hi < -32768 ? -32768 : hi));
            if (b.resid[s * 2 * C + c] != hi_s ||
                b.resid[s * 2 * C + C + c] != (int16_t)(v32 - (hi << E))) {
                r->resid_mismatch++;
            }
        }
    }

    r->cycles_min = UINT32_MAX;
    uint32_t samples_buf[TIMED_RUNS];
    for (int i = 0; i < TIMED_RUNS; i++) {
        uint32_t t0 = esp_cpu_get_cycle_count();
        nam_a2_layer_block(&ctx, NAM_A2_VEC_SAMPLES);
        uint32_t dt = esp_cpu_get_cycle_count() - t0;
        samples_buf[i] = dt;
        if (dt < r->cycles_min) {
            r->cycles_min = dt;
        }
        if (dt > r->cycles_max) {
            r->cycles_max = dt;
        }
        r->cycles_sum += dt;
        r->runs++;
    }
    for (int i = 0; i < TIMED_RUNS; i++) {
        if ((double)samples_buf[i] > OUTLIER_RATIO * (double)r->cycles_min) {
            r->outliers++;
        }
    }

    free_bufs(&b);
}

static const int16_t *nam_a2_vec_x_q_ref(void)
{
    return nam_a2_vec_sets[0].x_q;
}

static uint32_t measure_overhead_here(uint32_t *out_max, uint32_t *out_raw_max,
                                      uint32_t *mismatch_rechannel,
                                      uint32_t *mismatch_head)
{
    const int n = NAM_A2_VEC_SAMPLES;
    bool ok = true;

    int16_t *head_hist = alloc16((n + 15) * C * sizeof(int16_t), &ok);
    int16_t *head_w = alloc16(NAM_A2_HEAD_TAPS * C * sizeof(int16_t), &ok);
    int16_t *words = alloc16(n * 3 * C * sizeof(int16_t), &ok);
    int16_t *x = alloc16(n * sizeof(int16_t) + ALIGN, &ok);
    int16_t *rw = alloc16(C * sizeof(int16_t), &ok);
    int16_t *resid = alloc16(n * 2 * C * sizeof(int16_t), &ok);
    int16_t *mask = alloc16(C * sizeof(int16_t), &ok);
    int16_t *out = alloc16(n * sizeof(int16_t) + ALIGN, &ok);
    if (!ok) {
        *out_max = 0;
        *out_raw_max = 0;
        return 0;
    }
    *mismatch_rechannel = 0;
    *mismatch_head = 0;

    memcpy(head_w, nam_a2_model.head_w, NAM_A2_HEAD_TAPS * C * sizeof(int16_t));
    memcpy(rw, nam_a2_model.rechannel_w, C * sizeof(int16_t));
    for (int i = 0; i < C; i++) {
        mask[i] = (int16_t)((1 << E) - 1);
    }

    memcpy(head_hist, nam_a2_vec_head_hist, NAM_A2_VEC_HEAD_ROWS * C * sizeof(int16_t));
    memcpy(x, nam_a2_vec_x_q_ref(), n * sizeof(int16_t));

    uint32_t best = UINT32_MAX, worst = 0;
    uint32_t clean_worst = 0, outliers = 0;
    for (int r = 0; r < TIMED_RUNS; r++) {
        uint32_t t0 = esp_cpu_get_cycle_count();

        nam_a2_rechannel_block(x, rw, resid, mask, NAM_A2_SHIFT_RECHANNEL - E, n);
        nam_a2_head_block(head_hist, head_w, words, n);

        for (int s = 0; s < n; s++) {
            const int16_t *w3 = &words[s * 3 * C];
            int64_t acc = NAM_A2_HEAD_B_Q64;
            for (int c = 0; c < C; c++) {
                uint64_t lane = (uint64_t)(uint16_t)w3[c]
                              | ((uint64_t)(uint16_t)w3[C + c] << 16)
                              | ((uint64_t)(uint16_t)w3[2 * C + c] << 32);

                if (lane & (UINT64_C(1) << 47)) {
                    lane |= ~((UINT64_C(1) << 48) - 1);
                }
                acc += (int64_t)lane;
            }
            int64_t y = acc >> NAM_A2_SHIFT_HEAD;
            out[s] = (int16_t)(y > 32767 ? 32767 : (y < -32768 ? -32768 : y));
        }

        uint32_t dt = esp_cpu_get_cycle_count() - t0;
        if (dt < best) {
            best = dt;
        }
        if (dt > worst) {
            worst = dt;
        }

        if (r == 0) {
            for (int i = 0; i < n * 2 * C; i++) {
                if (resid[i] != nam_a2_vec_rechannel[i]) {
                    (*mismatch_rechannel)++;
                }
            }
            for (int i = 0; i < n; i++) {
                if (out[i] != nam_a2_vec_head_out[i]) {
                    (*mismatch_head)++;
                }
            }
        }
    }
    if ((double)worst > OUTLIER_RATIO * (double)best) {
        outliers = 1;
    }
    clean_worst = outliers ? (uint32_t)(OUTLIER_RATIO * (double)best) : worst;
    *out_max = clean_worst;
    *out_raw_max = worst;

    heap_caps_free(head_hist);
    heap_caps_free(head_w);
    heap_caps_free(words);
    heap_caps_free(x);
    heap_caps_free(rw);
    heap_caps_free(resid);
    heap_caps_free(mask);
    heap_caps_free(out);
    return best;
}

static void verify_task(void *arg)
{
    run_t *r = (run_t *)arg;
    for (int i = 0; i < NAM_A2_VEC_SETS; i++) {
        measure_set(&nam_a2_vec_sets[i], &r->sets[i]);
    }
    r->overhead_min = measure_overhead_here(&r->overhead_max, &r->overhead_raw_max,
                                            &r->rechannel_mismatch,
                                            &r->head_mismatch_pcm);
    xTaskNotifyGive(r->caller);
    vTaskDelete(NULL);
}

void nam_a2_layer_check(void)
{
    run_t r;
    memset(&r, 0, sizeof(r));
    r.caller = xTaskGetCurrentTaskHandle();

    if (xTaskCreatePinnedToCore(verify_task, "nam_verify", TASK_STACK, &r, TASK_PRIORITY,
                                NULL, TASK_CORE) != pdPASS) {
        printf("nam: could not start the HP1 task\n");
        return;
    }
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

    printf("NAM A2 layers on HP1, %d samples each, against the host fixed model\n",
           NAM_A2_VEC_SAMPLES);
    printf("  %-5s %-4s %-9s %8s %8s %8s %6s %8s\n",
           "layer", "K", "dilation", "min", "avg", "max", "pre-", "mismatch");
    printf("  %-5s %-4s %-9s %8s %8s %8s %6s %8s\n",
           "", "", "", "", "", "", "empt", "");

    bool exact = true;
    bool alloc_ok = true;

    double k_min[16], k_sum[16];
    int k_n[16];
    for (int i = 0; i < 16; i++) {
        k_min[i] = 0.0;
    }
    memset(k_sum, 0, sizeof(k_sum));
    memset(k_n, 0, sizeof(k_n));
    uint32_t preempted = 0, total_runs = 0;

    for (int i = 0; i < NAM_A2_VEC_SETS; i++) {
        const nam_a2_vec_set_t *v = &nam_a2_vec_sets[i];
        const set_result_t *s = &r.sets[i];
        if (!s->alloc_ok) {
            alloc_ok = false;
            printf("  %-5u %-4u %-9u %10s  allocation failed\n",
                   v->layer, v->kernel_size, v->dilation, "-");
            continue;
        }
        double n = (double)NAM_A2_VEC_SAMPLES;
        double pmin = (double)s->cycles_min / n;
        double pavg = (double)s->cycles_sum / (double)s->runs / n;
        double pmax = (double)s->cycles_max / n;
        uint32_t bad = s->z_mismatch + s->head_mismatch + s->resid_mismatch;
        if (bad) {
            exact = false;
        }
        int k = v->kernel_size;
        if (k_min[k] == 0.0 || pmin < k_min[k]) {
            k_min[k] = pmin;
        }
        k_sum[k] += pavg;
        k_n[k]++;
        preempted += s->outliers;
        total_runs += s->runs;
        printf("  %-5u %-4u %-9u %8.1f %8.1f %8.1f %6" PRIu32 " %8" PRIu32 "  %s\n",
               v->layer, v->kernel_size, v->dilation, pmin, pavg, pmax,
               s->outliers, bad, bad ? "FAIL" : "");
    }

    if (!alloc_ok) {
        printf("  verdict : FAIL (allocation)\n");
        return;
    }
    if (!exact) {
        printf("  verdict : FAIL (not bit-exact against the host model)\n");
        return;
    }

    double per_tap_w = 0.0, fixed_w = 0.0, per_tap_a = 0.0, fixed_a = 0.0;
    double a6 = k_n[6] ? k_sum[6] / k_n[6] : 0.0;
    double a15 = k_n[15] ? k_sum[15] / k_n[15] : 0.0;
    if (k_min[6] > 0.0 && k_min[15] > 0.0) {
        per_tap_w = (k_min[15] - k_min[6]) / (15 - 6);
        fixed_w = k_min[6] - 6 * per_tap_w;
        per_tap_a = (a15 - a6) / (15 - 6);
        fixed_a = a6 - 6 * per_tap_a;
    }

    double total_w = 0.0, total_a = 0.0, tap_total = 0.0;
    for (int i = 0; i < NAM_A2_LAYERS; i++) {
        int k = nam_a2_model.layers[i].kernel_size;
        tap_total += k;
        total_w += fixed_w + k * per_tap_w;
        total_a += fixed_a + k * per_tap_a;
    }

    double o_avg = (double)r.overhead_min / (double)NAM_A2_VEC_SAMPLES;

    printf("\n  preempted    : %" PRIu32 " of %" PRIu32 " runs (%.0f%%)\n",
           preempted, total_runs,
           total_runs ? 100.0 * preempted / total_runs : 0.0);
    printf("  cost model   : %.1f fixed + %.2f per tap (deterministic, from min)\n",
           fixed_w, per_tap_w);
    bool o_exact = (r.rechannel_mismatch | r.head_mismatch_pcm) == 0;
    printf("  overhead (O) : %.1f min, %.1f raw max\n",
           o_avg, (double)r.overhead_raw_max / (double)NAM_A2_VEC_SAMPLES);
    printf("               : rechannel %" PRIu32 " mismatches, head PCM %" PRIu32
           " -> %s\n",
           r.rechannel_mismatch, r.head_mismatch_pcm,
           o_exact ? "bit-exact" : "FAIL");
    printf("  23 layers    : %.0f\n", total_w);
    printf("  layers + O   : %.0f cycles/sample\n", total_w + o_avg);
    printf("  layer sets   : bit-exact\n");
    if (!o_exact) {
        printf("\n  The projection below is not usable: O times code that does\n");
        printf("  not match the host model.\n");
        return;
    }
    printf("\n");

    static const int kMargins[] = { 0, 5, 10 };

    const double instr_per_tap = 22.0;
    printf("  margin against the deadline (%.0f taps):\n", tap_total);
    printf("    %-9s %-9s %8s\n", "headroom", "budget", "margin");
    for (unsigned m = 0; m < sizeof(kMargins) / sizeof(kMargins[0]); m++) {
        double budget = 6500.0 * (100 - kMargins[m]) / 100.0;
        double margin = budget - (total_w + o_avg);
        printf("    %-9d %-9.0f %8.0f  %s\n", kMargins[m], budget, margin,
               margin > 0 ? "fits" : "does not fit");
    }
    printf("  tap-loop CPI : %.3f\n", per_tap_w / instr_per_tap);
    printf("  projection   : minimum of %d isolated-kernel runs\n", TIMED_RUNS);
}
