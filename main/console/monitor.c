#include "monitor.h"

#include <stdatomic.h>
#include <stdbool.h>

static _Atomic uint32_t s_blocks_processed;
static _Atomic uint32_t s_blocks_model;
static _Atomic uint32_t s_deadline_miss_count;
static _Atomic uint32_t s_input_overrun_count;
static _Atomic uint32_t s_output_underrun_count;
static _Atomic uint32_t s_output_overrun_count;
static _Atomic uint32_t s_usb_transfer_error_count;
static _Atomic int64_t s_process_time_us_sum;
static _Atomic int64_t s_process_time_us_max;
static _Atomic uint32_t s_cycles_min;
static _Atomic uint32_t s_cycles_max;
static _Atomic uint64_t s_cycles_sum;
static _Atomic uint32_t s_cycles_overflow;
static _Atomic uint32_t s_cycle_hist[MONITOR_CYCLE_BUCKETS];

static _Atomic uint32_t s_window_state;      
static _Atomic uint32_t s_window_remaining;
static _Atomic uint32_t s_window_count;      

void monitor_init(void)
{
    monitor_reset();
}

static void stats_reset(void)
{
    atomic_store(&s_blocks_processed, 0);
    atomic_store(&s_blocks_model, 0);
    atomic_store(&s_deadline_miss_count, 0);
    atomic_store(&s_input_overrun_count, 0);
    atomic_store(&s_output_underrun_count, 0);
    atomic_store(&s_output_overrun_count, 0);
    atomic_store(&s_usb_transfer_error_count, 0);
    atomic_store(&s_process_time_us_sum, 0);
    atomic_store(&s_process_time_us_max, 0);
    atomic_store(&s_cycles_min, UINT32_MAX);
    atomic_store(&s_cycles_max, 0);
    atomic_store(&s_cycles_sum, 0);
    atomic_store(&s_cycles_overflow, 0);
    for (int i = 0; i < MONITOR_CYCLE_BUCKETS; i++) {
        atomic_store(&s_cycle_hist[i], 0);
    }
}

void monitor_reset(void)
{
    atomic_store(&s_window_state, MONITOR_WINDOW_FREE);
    atomic_store(&s_window_remaining, 0);
    stats_reset();
}

void monitor_arm(uint32_t settle_blocks, uint32_t count_blocks)
{
    stats_reset();
    atomic_store(&s_window_count, count_blocks);
    atomic_store(&s_window_remaining, settle_blocks);
    atomic_store(&s_window_state, MONITOR_WINDOW_SETTLING);
}

monitor_window_t monitor_window(uint32_t *remaining_blocks)
{
    if (remaining_blocks != NULL) {
        *remaining_blocks = atomic_load(&s_window_remaining);
    }
    return (monitor_window_t)atomic_load(&s_window_state);
}

/* Stateful; call exactly once per model block. */
static bool window_admit(void)
{
    switch ((monitor_window_t)atomic_load(&s_window_state)) {
    case MONITOR_WINDOW_FREE:
        return true;
    case MONITOR_WINDOW_SETTLING:
        if (atomic_fetch_sub(&s_window_remaining, 1) <= 1) {

            stats_reset();
            atomic_store(&s_window_remaining, atomic_load(&s_window_count));
            atomic_store(&s_window_state, MONITOR_WINDOW_OPEN);
        }
        return false;
    case MONITOR_WINDOW_OPEN:
        if (atomic_fetch_sub(&s_window_remaining, 1) <= 1) {
            atomic_store(&s_window_remaining, 0);
            atomic_store(&s_window_state, MONITOR_WINDOW_CLOSED);
        }
        return true;
    default:
        return false;
    }
}

void monitor_note_block_processed(int64_t process_time_us, uint32_t cycles,
                                  bool model_ran)
{
    if ((monitor_window_t)atomic_load(&s_window_state) == MONITOR_WINDOW_CLOSED) {

        return;
    }
    atomic_fetch_add(&s_blocks_processed, 1);
    if (!model_ran) {

        return;
    }
    if (!window_admit()) {
        return;
    }
    atomic_fetch_add(&s_blocks_model, 1);
    atomic_fetch_add(&s_process_time_us_sum, process_time_us);

    int64_t prev_max = atomic_load(&s_process_time_us_max);
    while (process_time_us > prev_max &&
           !atomic_compare_exchange_weak(&s_process_time_us_max, &prev_max, process_time_us)) {

    }

    atomic_fetch_add(&s_cycles_sum, cycles);
    uint32_t prev = atomic_load(&s_cycles_max);
    while (cycles > prev &&
           !atomic_compare_exchange_weak(&s_cycles_max, &prev, cycles)) {

    }
    prev = atomic_load(&s_cycles_min);
    while (cycles < prev &&
           !atomic_compare_exchange_weak(&s_cycles_min, &prev, cycles)) {

    }

    uint32_t bucket = cycles / MONITOR_CYCLE_BUCKET;
    if (bucket < MONITOR_CYCLE_BUCKETS) {
        atomic_fetch_add(&s_cycle_hist[bucket], 1);
    } else {
        atomic_fetch_add(&s_cycles_overflow, 1);
    }
}

void monitor_note_deadline_miss(void)
{
    atomic_fetch_add(&s_deadline_miss_count, 1);
}

void monitor_note_input_overrun(void)
{
    atomic_fetch_add(&s_input_overrun_count, 1);
}

void monitor_note_output_underrun(void)
{
    atomic_fetch_add(&s_output_underrun_count, 1);
}

void monitor_note_output_overrun(void)
{
    atomic_fetch_add(&s_output_overrun_count, 1);
}

void monitor_note_usb_transfer_error(void)
{
    atomic_fetch_add(&s_usb_transfer_error_count, 1);
}

void monitor_get_stats(monitor_stats_t *out)
{
    out->blocks_processed = atomic_load(&s_blocks_processed);
    out->blocks_model = atomic_load(&s_blocks_model);
    out->deadline_miss_count = atomic_load(&s_deadline_miss_count);
    out->input_overrun_count = atomic_load(&s_input_overrun_count);
    out->output_underrun_count = atomic_load(&s_output_underrun_count);
    out->output_overrun_count = atomic_load(&s_output_overrun_count);
    out->usb_transfer_error_count = atomic_load(&s_usb_transfer_error_count);
    out->process_time_us_max = atomic_load(&s_process_time_us_max);

    int64_t sum = atomic_load(&s_process_time_us_sum);
    out->process_time_us_avg = out->blocks_model ? sum / out->blocks_model : 0;

    uint32_t min = atomic_load(&s_cycles_min);
    out->cycles_min = (min == UINT32_MAX) ? 0 : min;
    out->cycles_max = atomic_load(&s_cycles_max);
    out->cycles_overflow = atomic_load(&s_cycles_overflow);
    uint64_t csum = atomic_load(&s_cycles_sum);
    out->cycles_avg = out->blocks_model ? (uint32_t)(csum / out->blocks_model) : 0;

    out->cycles_p99 = 0;
    out->cycles_p999 = 0;
    if (out->blocks_model) {
        uint32_t want99 = (uint32_t)((uint64_t)out->blocks_model * 99 / 100);
        uint32_t want999 = (uint32_t)((uint64_t)out->blocks_model * 999 / 1000);
        uint32_t seen = 0;
        for (int i = 0; i < MONITOR_CYCLE_BUCKETS; i++) {
            seen += atomic_load(&s_cycle_hist[i]);
            uint32_t edge = (uint32_t)(i + 1) * MONITOR_CYCLE_BUCKET;
            if (out->cycles_p99 == 0 && seen >= want99) {
                out->cycles_p99 = edge;
            }
            if (out->cycles_p999 == 0 && seen >= want999) {
                out->cycles_p999 = edge;
                break;
            }
        }
    }
}
