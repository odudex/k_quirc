/*
 * K-Quirc kernels for the ESP32-S3's PIE vector unit
 */

    .section .rodata
    .align 4
bias:
    .byte 0x80
one:
    .byte 1

    .text
    .align 4

/* void k_quirc_binarize_pie(uint8_t *pixels, int blocks, const uint8_t *t,
 *                           int t_stride)
 *
 * pixels[i] = pixels[i] < *t, over `blocks` runs of 16 pixels, t advancing
 * t_stride bytes a run.  The S3 compares signed bytes only, so both sides are
 * biased by 0x80 first.  The pixels must be 16-byte aligned.
 *
 * Unrolled 2x (32 pixels per iteration) with interleaved loads and separate
 * load/store pointers to hide load-to-use latency across PIE vector registers.
 */
    .global k_quirc_binarize_pie
    .type k_quirc_binarize_pie, @function
k_quirc_binarize_pie:
    entry a1, 16
    movi a6, bias
    ee.vldbc.8 q6, a6
    movi a6, one
    ee.vldbc.8 q7, a6
    mov a6, a2                  /* a6 = store pointer, a2 = load pointer */
    srli a7, a3, 1              /* a7 = pairs of 16-pixel blocks */
    beqz a5, 4f                 /* t_stride == 0: constant threshold */
    loopnez a7, 2f
    ee.vldbc.8.xp q1, a4, a5
    ee.vld.128.ip q0, a2, 16
    ee.vldbc.8.xp q3, a4, a5
    ee.vld.128.ip q2, a2, 16
    ee.xorq q1, q1, q6
    ee.xorq q0, q0, q6
    ee.xorq q3, q3, q6
    ee.xorq q2, q2, q6
    ee.vcmp.lt.s8 q0, q0, q1
    ee.vcmp.lt.s8 q2, q2, q3
    ee.andq q0, q0, q7
    ee.andq q2, q2, q7
    ee.vst.128.ip q0, a6, 16
    ee.vst.128.ip q2, a6, 16
2:
    bbci a3, 0, 3f
    ee.vldbc.8.xp q1, a4, a5
    ee.vld.128.ip q0, a2, 16
    ee.xorq q1, q1, q6
    ee.xorq q0, q0, q6
    ee.vcmp.lt.s8 q0, q0, q1
    ee.andq q0, q0, q7
    ee.vst.128.ip q0, a6, 16
3:
    retw.n

4:                              /* constant threshold (t_stride == 0) */
    ee.vldbc.8 q1, a4
    ee.xorq q1, q1, q6
    loopnez a7, 5f
    ee.vld.128.ip q0, a2, 16
    ee.vld.128.ip q2, a2, 16
    ee.xorq q0, q0, q6
    ee.xorq q2, q2, q6
    ee.vcmp.lt.s8 q0, q0, q1
    ee.vcmp.lt.s8 q2, q2, q1
    ee.andq q0, q0, q7
    ee.andq q2, q2, q7
    ee.vst.128.ip q0, a6, 16
    ee.vst.128.ip q2, a6, 16
5:
    bbci a3, 0, 6f
    ee.vld.128.ip q0, a2, 16
    ee.xorq q0, q0, q6
    ee.vcmp.lt.s8 q0, q0, q1
    ee.andq q0, q0, q7
    ee.vst.128.ip q0, a6, 16
6:
    retw.n
    .size k_quirc_binarize_pie, .-k_quirc_binarize_pie

    .align 4                    /* entry needs a 4-byte boundary */

/* void k_quirc_invert_pie(uint8_t *pixels, int blocks)
 *
 * pixels[i] = (pixels[i] == 0) ? 1 : 0, over `blocks` runs of 16 pixels.
 * Equality against 0 is sign-independent, so no 0x80 bias is needed.
 * `pixels` must be 16-byte aligned. */
    .global k_quirc_invert_pie
    .type k_quirc_invert_pie, @function
k_quirc_invert_pie:
    entry a1, 16
    movi a6, one
    ee.vldbc.8 q7, a6
    ee.zero.q q6
    mov a6, a2                  /* a6 = store pointer, a2 = load pointer */
    srli a7, a3, 1              /* a7 = pairs of 16-pixel blocks */
    loopnez a7, 2f
    ee.vld.128.ip q0, a2, 16
    ee.vld.128.ip q2, a2, 16
    ee.vcmp.eq.s8 q0, q0, q6
    ee.vcmp.eq.s8 q2, q2, q6
    ee.andq q0, q0, q7
    ee.andq q2, q2, q7
    ee.vst.128.ip q0, a6, 16
    ee.vst.128.ip q2, a6, 16
2:
    bbci a3, 0, 3f
    ee.vld.128.ip q0, a2, 16
    ee.vcmp.eq.s8 q0, q0, q6
    ee.andq q0, q0, q7
    ee.vst.128.ip q0, a6, 16
3:
    retw.n
    .size k_quirc_invert_pie, .-k_quirc_invert_pie
