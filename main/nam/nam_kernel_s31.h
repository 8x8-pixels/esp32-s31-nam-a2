#pragma once

#include <stdint.h>

#include "nam_a2_model.h"

typedef struct {
    const int16_t *const *taps; 
    const int16_t *cond;        
    int16_t *z;                 
    int16_t *head_sum;          
    int16_t *resid;             
    const void *reserved;       
    const int16_t *conv_w;      
    const int16_t *conv_b;      
    const int16_t *mixin_w;     
    const int16_t *l1x1_w;      
    const int16_t *l1x1_b;      
    const int16_t *consts;      
    uint32_t kernel_size;       
    uint32_t dilation;          
    uint32_t shift_conv;        
    uint32_t shift_head_extra;  
    uint32_t shift_1x1;         
    uint32_t rc_exp;            
    uint32_t rc_hi_exp;         
} nam_a2_layer_ctx_t;

#define NAM_A2_CONST_VECTORS 5
#define NAM_A2_CONST_BC 0      
#define NAM_A2_CONST_MASK 1    
#define NAM_A2_CONST_SLOPE 2   
#define NAM_A2_CONST_RC_HI 3   
#define NAM_A2_CONST_RC_LO 4   

void nam_a2_layer_block(const nam_a2_layer_ctx_t *ctx, uint32_t samples);

void nam_a2_head_block(const int16_t *hist, const int16_t *w, int16_t *words,
                       uint32_t samples);

void nam_a2_rechannel_block(const int16_t *x, const int16_t *w, int16_t *resid,
                            const int16_t *mask, uint32_t shift_lo,
                            uint32_t samples);

void nam_a2_frames_copy(int16_t *dst, const int16_t *src, uint32_t frames);
void nam_a2_frames_gather(int16_t *dst, const int16_t *src, uint32_t skip,
                          uint32_t frames);
void nam_a2_frames_fill(int16_t *dst, const int16_t *value, uint32_t frames);
