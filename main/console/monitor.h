#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "audio_pipeline.h"

void monitor_init(void);

void monitor_note_block_processed(int64_t process_time_us, uint32_t cycles,
                                  bool model_ran);
void monitor_note_deadline_miss(void);
void monitor_note_input_overrun(void);
void monitor_note_output_underrun(void);
void monitor_note_output_overrun(void);
void monitor_note_usb_transfer_error(void);

void monitor_reset(void);

typedef enum {
    MONITOR_WINDOW_FREE = 0,   
    MONITOR_WINDOW_SETTLING,   
    MONITOR_WINDOW_OPEN,
    MONITOR_WINDOW_CLOSED,     
} monitor_window_t;

void monitor_arm(uint32_t settle_blocks, uint32_t count_blocks);
monitor_window_t monitor_window(uint32_t *remaining_blocks);

#define MONITOR_CYCLE_BUCKETS 256
#define MONITOR_CYCLE_BUCKET (32 * AUDIO_BLOCK_SAMPLES)

typedef struct {
    uint32_t blocks_processed;      
    uint32_t blocks_model;          
    uint32_t deadline_miss_count;
    uint32_t input_overrun_count;
    uint32_t output_underrun_count;
    uint32_t output_overrun_count;
    uint32_t usb_transfer_error_count;
    int64_t process_time_us_avg;
    int64_t process_time_us_max;

    uint32_t cycles_min;
    uint32_t cycles_max;
    uint32_t cycles_avg;

    uint32_t cycles_p99;
    uint32_t cycles_p999;
    uint32_t cycles_overflow;
} monitor_stats_t;

void monitor_get_stats(monitor_stats_t *out);
