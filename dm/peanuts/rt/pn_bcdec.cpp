// PEANUTS: software BC6H/BC7 decode fallback for GPUs without hardware BPTC (e.g. PowerVR).
// Wraps bc_decoder (already compiled into peanuts_rt) with C linkage for vka_tex.c.
#include <cstddef>
#include <cstdint>
#include <cstring>
#include "bc_decoder.h"

static uint8_t half_to_u8(uint16_t h) {
    uint32_t sign = (h >> 15) & 1u;
    int32_t exp = (h >> 10) & 0x1Fu;
    uint32_t mant = h & 0x3FFu;
    if (sign) return 0; // negative -> clamp to 0
    if (exp == 31) return mant ? 0 : 255; // NaN -> 0, +Inf -> 255
    float f = 0.0f;
    if (exp == 0) {
        f = (float)mant / 1024.0f * (1.0f / 16384.0f);
    } else {
        uint32_t f32 = ((uint32_t)(exp + 112) << 23) | (mant << 13);
        std::memcpy(&f, &f32, sizeof f);
    }
    if (f <= 0.0f) return 0;
    if (f >= 1.0f) return 255;
    return (uint8_t)(f * 255.0f + 0.5f);
}

extern "C" void pn_decode_bc_rows(int dec, const uint8_t *src, uint8_t *dst, uint32_t w, uint32_t h) {
    if (!dst || !w || !h) return;
    if (dec == 6) { std::memset(dst, 0, (size_t)w * h * 8u); return; }
    if (!src) return;
    const uint32_t bx_n = (w + 3u) / 4u;
    const uint32_t by_n = (h + 3u) / 4u;
    const size_t out_bpp = (dec == 1 || dec == 4 || dec == 5) ? 4u : 8u;
    const size_t pitch = (size_t)w * out_bpp;
    for (uint32_t by = 0; by < by_n; by++) {
        const uint32_t py = by * 4u;
        for (uint32_t bx = 0; bx < bx_n; bx++) {
            const uint32_t px = bx * 4u;
            const uint8_t *blk = src + ((size_t)by * bx_n + bx) * 16u;
            uint8_t *out = dst + (size_t)py * pitch + (size_t)px * out_bpp;
            if (dec == 1) {
                bcn::DecodeBc7(blk, out, px, py, w, h);
                // bc_decoder's BC7::Color::RGB stores {b, g, r, a} (BGRA), whereas vka_tex uses RGBA8.
                for (uint32_t y = 0; y < 4u && py + y < h; y++) {
                    for (uint32_t x = 0; x < 4u && px + x < w; x++) {
                        uint8_t *p = out + (size_t)y * pitch + (size_t)x * 4u;
                        uint8_t tmp = p[0];
                        p[0] = p[2];
                        p[2] = tmp;
                    }
                }
            } else if (dec == 2 || dec == 3) {
                bcn::DecodeBc6(blk, out, px, py, w, h, dec == 2);
            } else if (dec == 4 || dec == 5) {
                uint16_t tmp16[16 * 4];
                bcn::DecodeBc6(blk, reinterpret_cast<uint8_t *>(tmp16), 0, 0, 4, 4, dec == 4);
                for (uint32_t y = 0; y < 4u && py + y < h; y++) {
                    for (uint32_t x = 0; x < 4u && px + x < w; x++) {
                        const uint16_t *p16 = &tmp16[(y * 4u + x) * 4u];
                        uint8_t *p8 = dst + (size_t)(py + y) * pitch + (size_t)(px + x) * 4u;
                        p8[0] = half_to_u8(p16[0]);
                        p8[1] = half_to_u8(p16[1]);
                        p8[2] = half_to_u8(p16[2]);
                        p8[3] = 255;
                    }
                }
            }
        }
    }
}
