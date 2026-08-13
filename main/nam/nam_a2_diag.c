#include "nam_a2_diag.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#define BLOCK NAM_A2_BLOCK

#if NAM_A2_DIAG

static nam_a2_diag_slow_t s_slow[NAM_A2_DIAG_SLOTS];
static uint32_t s_slow_n;       
static uint32_t s_slow_seen;    
static uint32_t s_blocks;

static uint32_t s_wrap_n[NAM_A2_LAYERS + 1];
static uint64_t s_wrap_cycles[NAM_A2_LAYERS + 1];

static uint32_t s_seg_min[NAM_A2_DIAG_STAMPS];

static uint32_t s_win_state;       
static uint32_t s_win_remaining;
static uint32_t s_win_count;

static uint32_t popcount(uint32_t v)
{
    uint32_t n = 0;
    while (v) {
        v &= v - 1;
        n++;
    }
    return n;
}

static void diag_clear(void);

void nam_a2_diag_block(const uint32_t *stamps, uint32_t wrap_mask,
                       uint32_t write_pos, uint32_t ticks)
{
    switch (s_win_state) {
    case 1:
        if (--s_win_remaining == 0) {
            diag_clear();
            s_win_remaining = s_win_count;
            s_win_state = 2;
        }
        return;
    case 2:
        if (--s_win_remaining == 0) {
            s_win_state = 3;
        }
        break;
    case 3:
        return;
    default:
        break;
    }

    uint32_t total = stamps[NAM_A2_DIAG_STAMPS - 1] - stamps[0];
    uint32_t block = s_blocks++;

    uint32_t wraps = popcount(wrap_mask);
    if (wraps <= NAM_A2_LAYERS) {
        s_wrap_n[wraps]++;
        s_wrap_cycles[wraps] += total;
    }

    uint32_t worst = 0, worst_i = 0;
    for (int i = 1; i < NAM_A2_DIAG_STAMPS; i++) {
        uint32_t d = stamps[i] - stamps[i - 1];
        if (s_seg_min[i] == 0 || d < s_seg_min[i]) {
            s_seg_min[i] = d;
        }
        if (d > worst) {
            worst = d;
            worst_i = (uint32_t)i;
        }
    }

    if (total <= (uint32_t)NAM_A2_DIAG_THRESHOLD * BLOCK) {
        return;
    }
    s_slow_seen++;
    if (s_slow_n >= NAM_A2_DIAG_SLOTS) {
        return;     
    }
    nam_a2_diag_slow_t *e = &s_slow[s_slow_n++];
    e->block = block;
    e->cycles = total;
    e->seg = (uint8_t)worst_i;
    e->seg_cycles = worst;
    e->seg_median = s_seg_min[worst_i];
    e->wrap_mask = wrap_mask;
    e->write_pos = write_pos;
    e->ticks = ticks;
}

static void diag_clear(void)
{
    memset(s_slow, 0, sizeof(s_slow));
    memset(s_wrap_n, 0, sizeof(s_wrap_n));
    memset(s_wrap_cycles, 0, sizeof(s_wrap_cycles));
    memset(s_seg_min, 0, sizeof(s_seg_min));
    s_slow_n = 0;
    s_slow_seen = 0;
    s_blocks = 0;
}

void nam_a2_diag_reset(void)
{
    s_win_state = 0;
    s_win_remaining = 0;
    diag_clear();
}

void nam_a2_diag_arm(uint32_t settle_blocks, uint32_t count_blocks)
{
    diag_clear();
    s_win_count = count_blocks;
    s_win_remaining = settle_blocks;
    s_win_state = 1;
}

static const char *seg_name(uint32_t seg, char *buf, size_t n)
{
    if (seg == NAM_A2_DIAG_SEG_PRE) {
        return "rechannel";
    }
    if (seg == NAM_A2_DIAG_SEG_HEAD) {
        return "head";
    }
    snprintf(buf, n, "layer %u",
             (unsigned)((seg - NAM_A2_DIAG_SEG_LAYER0) % 100u));
    return buf;
}

void nam_a2_diag_report(void)
{
    char name[16];

    printf("NAM A2 tail diagnosis, %" PRIu32 " blocks\n", s_blocks);
    if (s_blocks == 0) {
        printf("  nothing recorded. Run audio first.\n");
        return;
    }

    printf("\n  Cost by wrapped layer count:\n");
    printf("  %-6s %10s %14s\n", "wraps", "blocks", "mean cyc/samp");
    for (int w = 0; w <= NAM_A2_LAYERS; w++) {
        if (s_wrap_n[w] == 0) {
            continue;
        }
        printf("  %-6d %10" PRIu32 " %14.1f\n", w, s_wrap_n[w],
               (double)s_wrap_cycles[w] / (double)s_wrap_n[w] / (double)BLOCK);
    }

    printf("\n  Undisturbed cost per segment (running minimum, cycles):\n");
    printf("    %-12s %8" PRIu32 "\n", "rechannel", s_seg_min[NAM_A2_DIAG_SEG_PRE]);
    uint32_t lo = UINT32_MAX, hi = 0;
    for (int i = 0; i < NAM_A2_LAYERS; i++) {
        uint32_t v = s_seg_min[NAM_A2_DIAG_SEG_LAYER0 + i];
        if (v < lo) {
            lo = v;
        }
        if (v > hi) {
            hi = v;
        }
    }
    printf("    %-12s %8" PRIu32 " .. %" PRIu32 " across 23\n", "layers", lo, hi);
    printf("    %-12s %8" PRIu32 "\n", "head", s_seg_min[NAM_A2_DIAG_SEG_HEAD]);

    printf("\n  Slow blocks (> %d cyc/samp): %" PRIu32 " seen, %" PRIu32
           " recorded, %" PRIu32 " dropped\n",
           NAM_A2_DIAG_THRESHOLD, s_slow_seen, s_slow_n,
           s_slow_seen > s_slow_n ? s_slow_seen - s_slow_n : 0);
    if (s_slow_n == 0) {
        printf("  No block crossed the threshold.\n");
        return;
    }
    printf("  %-9s %9s %-11s %8s %8s %6s %8s %5s\n",
           "block", "cyc/samp", "worst seg", "its cyc", "usual", "excess",
           "wraps", "tick");
    for (uint32_t i = 0; i < s_slow_n; i++) {
        const nam_a2_diag_slow_t *e = &s_slow[i];
        printf("  %-9" PRIu32 " %9.1f %-11s %8" PRIu32 " %8" PRIu32 " %6" PRId32
               " %8" PRIu32 " %5" PRIu32 "\n",
               e->block, (double)e->cycles / (double)BLOCK,
               seg_name(e->seg, name, sizeof(name)),
               e->seg_cycles, e->seg_median,
               (int32_t)e->seg_cycles - (int32_t)e->seg_median,
               popcount(e->wrap_mask), e->ticks);
    }
}

#else 

void nam_a2_diag_reset(void)
{
}

void nam_a2_diag_arm(uint32_t settle_blocks, uint32_t count_blocks)
{
    (void)settle_blocks;
    (void)count_blocks;
}

void nam_a2_diag_report(void)
{
    printf("nam: not built with diagnostics. Rebuild with:\n");
    printf("       idf.py -DNAM_DIAG=1 build\n");
    printf("     The stamps cost about 13 cycles/sample, so they are not in\n");
    printf("     the shipping build.\n");
}

#endif
