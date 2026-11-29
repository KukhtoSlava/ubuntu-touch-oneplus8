/*
 * RGBX (bytes R,G,B,X: Mir's abgr_8888) to NV12, BT.709 limited range.
 * Fixed point, 8 fractional bits:
 *   Y =  16 + ( 47 R + 157 G +  16 B) / 256
 *   U = 128 + (-26 R -  87 G + 112 B) / 256
 *   V = 128 + (112 R - 102 G -  10 B) / 256
 * Chroma is the average of each 2x2 block. Width must be a multiple of 16
 * and height even.
 */
#include "convert.h"

#include <arm_neon.h>
#include <stddef.h>

static inline uint8x8_t luma8(uint8x8_t r, uint8x8_t g, uint8x8_t b)
{
    uint16x8_t y = vmull_u8(r, vdup_n_u8(47));
    y = vmlal_u8(y, g, vdup_n_u8(157));
    y = vmlal_u8(y, b, vdup_n_u8(16));
    /* Max 220*255 + 128 fits u16; +16 after the shift. */
    return vadd_u8(vrshrn_n_u16(y, 8), vdup_n_u8(16));
}

static inline uint8x8_t chroma8(int16x8_t r, int16x8_t g, int16x8_t b,
                                int cr, int cg, int cb)
{
    int16x8_t v = vmulq_n_s16(r, cr);
    v = vmlaq_n_s16(v, g, cg);
    v = vmlaq_n_s16(v, b, cb);
    v = vaddq_s16(vrshrq_n_s16(v, 8), vdupq_n_s16(128));
    return vqmovun_s16(v);
}

void rgbx_to_nv12(const uint8_t *src, int src_stride, int width, int height,
                  uint8_t *y, uint8_t *uv, int dst_stride)
{
    for (int row = 0; row < height; row += 2) {
        const uint8_t *s0 = src + (ptrdiff_t)row * src_stride; /* may be < 0 */
        const uint8_t *s1 = s0 + src_stride;
        uint8_t *y0 = y + (size_t)row * dst_stride;
        uint8_t *y1 = y0 + dst_stride;
        uint8_t *c = uv + (size_t)(row / 2) * dst_stride;

        for (int x = 0; x < width; x += 16) {
            uint8x16x4_t p0 = vld4q_u8(s0 + x * 4);
            uint8x16x4_t p1 = vld4q_u8(s1 + x * 4);

            vst1q_u8(y0 + x, vcombine_u8(
                luma8(vget_low_u8(p0.val[0]), vget_low_u8(p0.val[1]), vget_low_u8(p0.val[2])),
                luma8(vget_high_u8(p0.val[0]), vget_high_u8(p0.val[1]), vget_high_u8(p0.val[2]))));
            vst1q_u8(y1 + x, vcombine_u8(
                luma8(vget_low_u8(p1.val[0]), vget_low_u8(p1.val[1]), vget_low_u8(p1.val[2])),
                luma8(vget_high_u8(p1.val[0]), vget_high_u8(p1.val[1]), vget_high_u8(p1.val[2]))));

            /* 2x2 sums (max 1020), rounded down to averages. */
            uint16x8_t r = vaddq_u16(vpaddlq_u8(p0.val[0]), vpaddlq_u8(p1.val[0]));
            uint16x8_t g = vaddq_u16(vpaddlq_u8(p0.val[1]), vpaddlq_u8(p1.val[1]));
            uint16x8_t b = vaddq_u16(vpaddlq_u8(p0.val[2]), vpaddlq_u8(p1.val[2]));
            int16x8_t rs = vreinterpretq_s16_u16(vrshrq_n_u16(r, 2));
            int16x8_t gs = vreinterpretq_s16_u16(vrshrq_n_u16(g, 2));
            int16x8_t bs = vreinterpretq_s16_u16(vrshrq_n_u16(b, 2));

            uint8x8x2_t cuv;
            cuv.val[0] = chroma8(rs, gs, bs, -26, -87, 112);
            cuv.val[1] = chroma8(rs, gs, bs, 112, -102, -10);
            vst2_u8(c + x, cuv);
        }
    }
}
