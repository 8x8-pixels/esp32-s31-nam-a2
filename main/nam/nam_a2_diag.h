#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "nam_a2_model.h"

#ifndef NAM_A2_DIAG
#define NAM_A2_DIAG 0
#endif

#define NAM_A2_DIAG_THRESHOLD 6150

#define NAM_A2_DIAG_SLOTS 64

#define NAM_A2_DIAG_STAMPS (NAM_A2_LAYERS + 3)
#define NAM_A2_DIAG_SEG_PRE 1
#define NAM_A2_DIAG_SEG_LAYER0 2
#define NAM_A2_DIAG_SEG_HEAD (NAM_A2_LAYERS + 2)

typedef struct {
    uint32_t block;
    uint32_t cycles;
    uint32_t seg_cycles;    
    uint32_t seg_median;    
    uint32_t wrap_mask;     
    uint32_t write_pos;     
    uint32_t ticks;         
    uint8_t seg;            
} nam_a2_diag_slow_t;

#if NAM_A2_DIAG

void nam_a2_diag_block(const uint32_t *stamps, uint32_t wrap_mask,
                       uint32_t write_pos, uint32_t ticks);
#endif

void nam_a2_diag_reset(void);
void nam_a2_diag_report(void);

void nam_a2_diag_arm(uint32_t settle_blocks, uint32_t count_blocks);
