

#define NAM_A2_PRELU_SHIFT   15
#define NAM_A2_RESID_EXTRA   8

    .text
    .align  4

    .global nam_a2_layer_block
    .type   nam_a2_layer_block, @function

#define CTX_TAPS        0
#define CTX_COND        4
#define CTX_Z           8
#define CTX_HEAD_SUM    12
#define CTX_RESID       16
#define CTX_CONV_W      24
#define CTX_CONV_B      28
#define CTX_MIXIN_W     32
#define CTX_L1X1_W      36
#define CTX_L1X1_B      40
#define CTX_CONST       44
#define CTX_KERNEL      48
#define CTX_DILATION    52
#define CTX_SHIFT_CONV  56
#define CTX_SHIFT_HEAD  60
#define CTX_SHIFT_1X1   64

#define CONST_BC        0
#define CONST_MASK      16
#define CONST_SLOPE     32
#define CONST_RC_HI     48
#define CONST_RC_LO     64

nam_a2_layer_block:
    addi    sp, sp, -48
    sw      s0, 0(sp)
    sw      s1, 4(sp)
    sw      s2, 8(sp)
    sw      s3, 12(sp)
    sw      s4, 16(sp)
    sw      s5, 20(sp)
    sw      s6, 24(sp)
    sw      s7, 28(sp)
    sw      s8, 32(sp)
    sw      s9, 36(sp)
    sw      s10, 40(sp)
    sw      s11, 44(sp)

    mv      t6, a0
    mv      t5, a1

    
    li      t0, 0                   
    lw      t1, CTX_COND(t6)
    lw      t2, CTX_Z(t6)
    lw      t3, CTX_HEAD_SUM(t6)
    lw      t4, CTX_RESID(t6)

    
    lw      s2, CTX_CONV_W(t6)
    lw      s3, CTX_KERNEL(t6)
    lw      s4, CTX_TAPS(t6)        
    lw      s5, CTX_MIXIN_W(t6)
    lw      s6, CTX_CONV_B(t6)
    lw      s7, CTX_CONST(t6)
    addi    s8, s7, CONST_MASK
    addi    s9, s7, CONST_RC_HI
    lw      s10, CTX_L1X1_W(t6)
    lw      s11, CTX_L1X1_B(t6)

    lw      a2, CTX_SHIFT_CONV(t6)
    lw      a3, CTX_SHIFT_HEAD(t6)
    lw      a4, CTX_SHIFT_1X1(t6)
    li      a5, NAM_A2_PRELU_SHIFT
    li      a0, NAM_A2_RESID_EXTRA

    
    addi    s0, s7, CONST_SLOPE
    esp.vld.128.ip                  q7, s0, 0

1:  
    esp.zero.qacc

    mv      t6, s4                  
    mv      s1, s2                  
    mv      a1, s3                  

2:  
    lw      s0, 0(t6)               
    addi    t6, t6, 4
    add     s0, s0, t0              
    esp.vldbc.16.ip                 q0, s0, 2
    esp.vld.128.ip                  q1, s1, 16       
    esp.vld.128.ip                  q3, s1, 16       
    esp.vmulas.s16.qacc.ldbc.incp   q2, s0, q0, q1
    esp.vld.128.ip                  q1, s1, 16       
    esp.vmulas.s16.qacc.ldbc.incp   q0, s0, q2, q3
    esp.vld.128.ip                  q3, s1, 16       
    esp.vmulas.s16.qacc.ldbc.incp   q2, s0, q0, q1
    esp.vld.128.ip                  q1, s1, 16       
    esp.vmulas.s16.qacc.ldbc.incp   q0, s0, q2, q3
    esp.vld.128.ip                  q3, s1, 16       
    esp.vmulas.s16.qacc.ldbc.incp   q2, s0, q0, q1
    esp.vld.128.ip                  q1, s1, 16       
    esp.vmulas.s16.qacc.ldbc.incp   q0, s0, q2, q3
    esp.vld.128.ip                  q3, s1, 16       
    esp.vmulas.s16.qacc.ldbc.incp   q2, s0, q0, q1
    esp.vmulas.s16.qacc             q2, q3

    
    addi    a1, a1, -1
    bnez    a1, 2b

    
    mv      s0, t1
    mv      s1, s5
    esp.vldbc.16.ip                 q0, s0, 0
    esp.vld.128.ip                  q1, s1, 0
    esp.vmulas.s16.qacc             q0, q1

    
    mv      s0, s7
    mv      s1, s6
    esp.vldbc.16.ip                 q0, s0, 0
    esp.vld.128.ip                  q1, s1, 0
    esp.vmulas.s16.qacc             q0, q1

    
    esp.srcmb.s16.qacc              q4, a2, 1
    esp.vprelu.s16                  q4, q4, q7, a5
    mv      s0, t2
    esp.vst.128.ip                  q4, s0, 0

    
    esp.srcmb.s16.qacc              q5, a3, 1
    esp.vprelu.s16                  q5, q5, q7, a5

    
    mv      s0, t3
    esp.vld.128.ip                  q6, s0, 0
    esp.vadd.s16                    q6, q6, q5
    esp.vst.128.ip                  q6, s0, 0

    
    esp.zero.qacc

    mv      s0, t2
    mv      s1, s10

    esp.vldbc.16.ip                 q0, s0, 2
    esp.vld.128.ip                  q1, s1, 16       
    esp.vld.128.ip                  q3, s1, 16       
    esp.vmulas.s16.qacc.ldbc.incp   q2, s0, q0, q1
    esp.vld.128.ip                  q1, s1, 16       
    esp.vmulas.s16.qacc.ldbc.incp   q0, s0, q2, q3
    esp.vld.128.ip                  q3, s1, 16       
    esp.vmulas.s16.qacc.ldbc.incp   q2, s0, q0, q1
    esp.vld.128.ip                  q1, s1, 16       
    esp.vmulas.s16.qacc.ldbc.incp   q0, s0, q2, q3
    esp.vld.128.ip                  q3, s1, 16       
    esp.vmulas.s16.qacc.ldbc.incp   q2, s0, q0, q1
    esp.vld.128.ip                  q1, s1, 16       
    esp.vmulas.s16.qacc.ldbc.incp   q0, s0, q2, q3
    esp.vld.128.ip                  q3, s1, 16       
    esp.vmulas.s16.qacc.ldbc.incp   q2, s0, q0, q1
    esp.vmulas.s16.qacc             q2, q3

    mv      s0, s7
    mv      s1, s11
    esp.vldbc.16.ip                 q0, s0, 0
    esp.vld.128.ip                  q1, s1, 0
    esp.vmulas.s16.qacc             q0, q1

    
    mv      s0, s9
    esp.vld.128.ip                  q0, s0, 16       
    esp.vld.128.ip                  q1, s0, 0        
    mv      s1, t4
    esp.vld.128.ip                  q2, s1, 16       
    esp.vld.128.ip                  q3, s1, 0        
    esp.vmulas.s16.qacc             q2, q0
    esp.vmulas.s16.qacc             q3, q1

    
    esp.srcmb.s16.qacc              q4, a4, 0        
    mv      s0, s8
    esp.vld.128.ip                  q6, s0, 0        
    esp.andq                        q4, q4, q6       
    esp.srcmb.s16.qacc              q5, a0, 1        

    mv      s1, t4
    esp.vst.128.ip                  q5, s1, 16       
    esp.vst.128.ip                  q4, s1, 0        

    
    addi    t0, t0, 16              
    addi    t1, t1, 2
    addi    t2, t2, 16
    addi    t3, t3, 16
    addi    t4, t4, 32

    addi    t5, t5, -1
    bnez    t5, 1b

    lw      s0, 0(sp)
    lw      s1, 4(sp)
    lw      s2, 8(sp)
    lw      s3, 12(sp)
    lw      s4, 16(sp)
    lw      s5, 20(sp)
    lw      s6, 24(sp)
    lw      s7, 28(sp)
    lw      s8, 32(sp)
    lw      s9, 36(sp)
    lw      s10, 40(sp)
    lw      s11, 44(sp)
    addi    sp, sp, 48
    ret

    .size nam_a2_layer_block, .-nam_a2_layer_block
