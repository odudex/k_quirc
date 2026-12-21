/*
 * K-Quirc kernels for the ESP32-P4's PIE vector unit
 */

    .section .rodata
one:
    .byte 1
zero:
    .byte 0

    .text
    .align 4

/* void k_quirc_binarize_pie(uint8_t *pixels, int blocks, const uint8_t *t,
 *                           int t_stride)
 *
 * pixels[i] = pixels[i] < *t, over `blocks` runs of 16 pixels, t advancing
 * t_stride bytes a run: 0 holds one threshold throughout, 1 takes one per run.
 * The pixels must be 16-byte aligned: the vector load and store ignore the low
 * bits of the address.
 *
 * Unrolled 2x (32 pixels per iteration) with interleaved loads and separate
 * load/store pointers to hide load-to-use latency across PIE vector registers.
 */
    .global k_quirc_binarize_pie
    .type k_quirc_binarize_pie, @function
k_quirc_binarize_pie:
    la a4, one
    esp.vldbc.8.ip q7, a4, 0
    mv a4, a0               /* a4 = store pointer, a0 = load pointer */
    srli a5, a1, 1          /* a5 = pairs of 16-pixel blocks */
    beqz a3, 4f             /* t_stride == 0: constant threshold */
    beqz a5, 2f
1:
    esp.vldbc.8.xp q1, a2, a3
    esp.vld.128.ip q0, a0, 16
    esp.vldbc.8.xp q3, a2, a3
    esp.vld.128.ip q2, a0, 16
    esp.vcmp.lt.u8 q0, q0, q1
    esp.vcmp.lt.u8 q2, q2, q3
    esp.andq       q0, q0, q7
    esp.andq       q2, q2, q7
    esp.vst.128.ip q0, a4, 16
    esp.vst.128.ip q2, a4, 16
    addi a5, a5, -1
    bnez a5, 1b
2:
    andi a1, a1, 1
    beqz a1, 3f
    esp.vldbc.8.xp q1, a2, a3
    esp.vld.128.ip q0, a0, 16
    esp.vcmp.lt.u8 q0, q0, q1
    esp.andq       q0, q0, q7
    esp.vst.128.ip q0, a4, 16
3:
    ret

4:                          /* constant threshold (t_stride == 0) */
    esp.vldbc.8.ip q1, a2, 0
    beqz a5, 6f
5:
    esp.vld.128.ip q0, a0, 16
    esp.vld.128.ip q2, a0, 16
    esp.vcmp.lt.u8 q0, q0, q1
    esp.vcmp.lt.u8 q2, q2, q1
    esp.andq       q0, q0, q7
    esp.andq       q2, q2, q7
    esp.vst.128.ip q0, a4, 16
    esp.vst.128.ip q2, a4, 16
    addi a5, a5, -1
    bnez a5, 5b
6:
    andi a1, a1, 1
    beqz a1, 3b
    esp.vld.128.ip q0, a0, 16
    esp.vcmp.lt.u8 q0, q0, q1
    esp.andq       q0, q0, q7
    esp.vst.128.ip q0, a4, 16
    ret
    .size k_quirc_binarize_pie, .-k_quirc_binarize_pie

/* void k_quirc_invert_pie(uint8_t *pixels, int blocks)
 *
 * pixels[i] = (pixels[i] == 0) ? 1 : 0, over `blocks` runs of 16 pixels.
 * `pixels` must be 16-byte aligned. */
    .global k_quirc_invert_pie
    .type k_quirc_invert_pie, @function
k_quirc_invert_pie:
    la a4, one
    esp.vldbc.8.ip q7, a4, 0
    la a4, zero
    esp.vldbc.8.ip q6, a4, 0
    mv a4, a0
    srli a5, a1, 1
    beqz a5, 2f
1:
    esp.vld.128.ip q0, a0, 16
    esp.vld.128.ip q2, a0, 16
    esp.vcmp.eq.u8 q0, q0, q6
    esp.vcmp.eq.u8 q2, q2, q6
    esp.andq       q0, q0, q7
    esp.andq       q2, q2, q7
    esp.vst.128.ip q0, a4, 16
    esp.vst.128.ip q2, a4, 16
    addi a5, a5, -1
    bnez a5, 1b
2:
    andi a1, a1, 1
    beqz a1, 3f
    esp.vld.128.ip q0, a0, 16
    esp.vcmp.eq.u8 q0, q0, q6
    esp.andq       q0, q0, q7
    esp.vst.128.ip q0, a4, 16
3:
    ret
    .size k_quirc_invert_pie, .-k_quirc_invert_pie
