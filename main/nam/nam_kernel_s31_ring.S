

    .text
    .align  4

    .global nam_a2_frames_copy
    .type   nam_a2_frames_copy, @function

nam_a2_frames_copy:
    srli    a3, a2, 2
    andi    a4, a2, 3
    beqz    a3, 2f
1:
    esp.vld.128.ip                  q0, a1, 16
    esp.vst.128.ip                  q0, a0, 16
    esp.vld.128.ip                  q1, a1, 16
    esp.vst.128.ip                  q1, a0, 16
    esp.vld.128.ip                  q2, a1, 16
    esp.vst.128.ip                  q2, a0, 16
    esp.vld.128.ip                  q3, a1, 16
    esp.vst.128.ip                  q3, a0, 16
    addi    a3, a3, -1
    bnez    a3, 1b
2:
    beqz    a4, 4f
3:
    esp.vld.128.ip                  q0, a1, 16
    esp.vst.128.ip                  q0, a0, 16
    addi    a4, a4, -1
    bnez    a4, 3b
4:
    ret

    .size nam_a2_frames_copy, .-nam_a2_frames_copy

    .align  4
    .global nam_a2_frames_gather
    .type   nam_a2_frames_gather, @function

nam_a2_frames_gather:
    srli    a4, a3, 2
    andi    a5, a3, 3
    beqz    a4, 2f
1:
    esp.vld.128.ip                  q0, a1, 16
    add     a1, a1, a2
    esp.vst.128.ip                  q0, a0, 16
    esp.vld.128.ip                  q1, a1, 16
    add     a1, a1, a2
    esp.vst.128.ip                  q1, a0, 16
    esp.vld.128.ip                  q2, a1, 16
    add     a1, a1, a2
    esp.vst.128.ip                  q2, a0, 16
    esp.vld.128.ip                  q3, a1, 16
    add     a1, a1, a2
    esp.vst.128.ip                  q3, a0, 16
    addi    a4, a4, -1
    bnez    a4, 1b
2:
    beqz    a5, 4f
3:
    esp.vld.128.ip                  q0, a1, 16
    add     a1, a1, a2
    esp.vst.128.ip                  q0, a0, 16
    addi    a5, a5, -1
    bnez    a5, 3b
4:
    ret

    .size nam_a2_frames_gather, .-nam_a2_frames_gather

    .align  4
    .global nam_a2_frames_fill
    .type   nam_a2_frames_fill, @function

nam_a2_frames_fill:
    beqz    a2, 4f
    esp.vld.128.ip                  q0, a1, 0
    srli    a3, a2, 2
    andi    a4, a2, 3
    beqz    a3, 2f
1:
    esp.vst.128.ip                  q0, a0, 16
    esp.vst.128.ip                  q0, a0, 16
    esp.vst.128.ip                  q0, a0, 16
    esp.vst.128.ip                  q0, a0, 16
    addi    a3, a3, -1
    bnez    a3, 1b
2:
    beqz    a4, 4f
3:
    esp.vst.128.ip                  q0, a0, 16
    addi    a4, a4, -1
    bnez    a4, 3b
4:
    ret

    .size nam_a2_frames_fill, .-nam_a2_frames_fill
