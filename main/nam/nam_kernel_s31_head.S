

#define NAM_A2_RESID_EXTRA   8

    .text
    .align  4

    .global nam_a2_head_block
    .type   nam_a2_head_block, @function

nam_a2_head_block:
    addi    sp, sp, -8
    sw      s0, 0(sp)
    sw      s1, 4(sp)

    mv      t0, a0                  
    mv      t1, a1                  
    mv      t2, a2                  
    mv      t3, a3                  
    li      a4, 16                  
    li      a5, 0                   

1:
    esp.zero.qacc
    mv      s0, t0
    mv      s1, t1

    .rept 16
    esp.vld.128.ip                  q0, s0, 16
    esp.vld.128.ip                  q1, s1, 16
    esp.vmulas.s16.qacc             q0, q1
    .endr

    
    mv      s0, t2
    esp.srcmb.s16.qacc              q4, a5, 0
    esp.vst.128.ip                  q4, s0, 16
    esp.srcmb.s16.qacc              q5, a4, 0
    esp.vst.128.ip                  q5, s0, 16
    esp.srcmb.s16.qacc              q6, a4, 0
    esp.vst.128.ip                  q6, s0, 0

    addi    t0, t0, 16
    addi    t2, t2, 48
    addi    t3, t3, -1
    bnez    t3, 1b

    lw      s0, 0(sp)
    lw      s1, 4(sp)
    addi    sp, sp, 8
    ret

    .size nam_a2_head_block, .-nam_a2_head_block

    .align  4
    .global nam_a2_rechannel_block
    .type   nam_a2_rechannel_block, @function

nam_a2_rechannel_block:
    addi    sp, sp, -8
    sw      s0, 0(sp)
    sw      s1, 4(sp)

    mv      t0, a0
    mv      t1, a1
    mv      t2, a2
    mv      t3, a3
    mv      t4, a5
    li      a0, NAM_A2_RESID_EXTRA

1:
    esp.zero.qacc
    mv      s0, t0
    mv      s1, t1
    esp.vldbc.16.ip                 q0, s0, 0
    esp.vld.128.ip                  q1, s1, 0
    esp.vmulas.s16.qacc             q0, q1

    esp.srcmb.s16.qacc              q4, a4, 0        
    mv      s0, t3
    esp.vld.128.ip                  q6, s0, 0
    esp.andq                        q4, q4, q6       
    esp.srcmb.s16.qacc              q5, a0, 1        

    mv      s1, t2
    esp.vst.128.ip                  q5, s1, 16
    esp.vst.128.ip                  q4, s1, 0

    addi    t0, t0, 2
    addi    t2, t2, 32
    addi    t4, t4, -1
    bnez    t4, 1b

    lw      s0, 0(sp)
    lw      s1, 4(sp)
    addi    sp, sp, 8
    ret

    .size nam_a2_rechannel_block, .-nam_a2_rechannel_block
