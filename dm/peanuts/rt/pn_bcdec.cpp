// PEANUTS: software BC6H/BC7 decode fallback for GPUs without hardware BPTC (e.g. PowerVR).
// Wraps bc_decoder (already compiled into peanuts_rt) with C linkage for vka_tex.c.
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <thread>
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

static inline uint8_t clamp_u8(int v) { return (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v)); }

static inline uint8_t rev8(uint8_t b) {
    b = (uint8_t)(((b & 0xF0u) >> 4) | ((b & 0x0Fu) << 4));
    b = (uint8_t)(((b & 0xCCu) >> 2) | ((b & 0x33u) << 2));
    return (uint8_t)(((b & 0xAAu) >> 1) | ((b & 0x55u) << 1));
}

static void put_bits_le(uint8_t *blk, int bit_pos, uint64_t val, int nbits) {
    for (int i = 0; i < nbits; i++) {
        if ((val >> i) & 1ull) blk[(bit_pos + i) >> 3] |= (uint8_t)(1u << ((bit_pos + i) & 7));
    }
}

static void encode_astc4x4_rgba8(const uint8_t rgba[16 * 4], uint8_t out[16]) {
    std::memset(out, 0, 16);
    bool solid = true, opaque = (rgba[3] == 255);
    for (int i = 1; i < 16; i++) {
        if (rgba[i * 4 + 3] != 255) opaque = false;
        if (std::memcmp(&rgba[i * 4], &rgba[0], 4) != 0) solid = false;
    }
    if (solid) {
        // Void-Extent LDR: modeBits 0x5FC + bit11=1 -> 0xDFC, 4x 13-bit 0x1FFF, then RGBA16.
        put_bits_le(out, 0, 0xDFCull, 12);
        for (int i = 0; i < 4; i++) put_bits_le(out, 12 + i * 13, 0x1FFFull, 13);
        for (int c = 0; c < 4; c++) {
            uint16_t v = (uint16_t)rgba[c] * 257u;
            out[8 + c * 2] = (uint8_t)(v & 0xFFu);
            out[9 + c * 2] = (uint8_t)(v >> 8);
        }
        return;
    }

    const int nch = opaque ? 3 : 4;
    int mn[4] = {255, 255, 255, 255}, mx[4] = {0, 0, 0, 0};
    for (int i = 0; i < 16; i++) {
        for (int c = 0; c < nch; c++) {
            int v = rgba[i * 4 + c];
            if (v < mn[c]) mn[c] = v;
            if (v > mx[c]) mx[c] = v;
        }
    }
    int dir[4] = {mx[0] - mn[0], mx[1] - mn[1], mx[2] - mn[2], opaque ? 0 : (mx[3] - mn[3])};
    // Flip negative components relative to dominant channel to align diagonal with cluster.
    int dom = 0;
    for (int c = 1; c < nch; c++) if (dir[c] > dir[dom]) dom = c;
    int mean[4] = {0, 0, 0, 0};
    for (int i = 0; i < 16; i++) for (int c = 0; c < nch; c++) mean[c] += rgba[i * 4 + c];
    for (int c = 0; c < nch; c++) mean[c] = (mean[c] + 8) >> 4;
    int cov[4] = {0, 0, 0, 0};
    for (int i = 0; i < 16; i++) {
        int dm = rgba[i * 4 + dom] - mean[dom];
        for (int c = 0; c < nch; c++) cov[c] += (rgba[i * 4 + c] - mean[c]) * dm;
    }
    for (int c = 0; c < nch; c++) if (cov[c] < 0) dir[c] = -dir[c];

    int pmin = 0x7FFFFFFF, pmax = -0x7FFFFFFF, imin = 0, imax = 0;
    int proj[16];
    for (int i = 0; i < 16; i++) {
        int p = 0;
        for (int c = 0; c < nch; c++) p += rgba[i * 4 + c] * dir[c];
        proj[i] = p;
        if (p < pmin) { pmin = p; imin = i; }
        if (p > pmax) { pmax = p; imax = i; }
    }

    int e0[4], e1[4];
    for (int c = 0; c < nch; c++) { e0[c] = rgba[imin * 4 + c]; e1[c] = rgba[imax * 4 + c]; }

    static const int w3_tbl[8] = {0, 9, 18, 27, 37, 46, 55, 64};
    static const int w2_tbl[4] = {0, 21, 43, 64};
    const int *wtbl = opaque ? w3_tbl : w2_tbl;
    const int wmax = opaque ? 7 : 3;

    uint8_t widx[16];
    for (int pass = 0; pass < 2; pass++) {
        int d2 = 0, ed[4];
        for (int c = 0; c < nch; c++) { ed[c] = e1[c] - e0[c]; d2 += ed[c] * ed[c]; }
        for (int i = 0; i < 16; i++) {
            int num = 0;
            for (int c = 0; c < nch; c++) num += (rgba[i * 4 + c] - e0[c]) * ed[c];
            int q = d2 > 0 ? (num * wmax + (d2 >> 1)) / d2 : 0;
            widx[i] = (uint8_t)(q < 0 ? 0 : (q > wmax ? wmax : q));
        }
        if (pass == 0) {
            // Least-squares endpoint refinement (float math for speed).
            float a00 = 0, a01 = 0, a11 = 0, b0[4] = {}, b1[4] = {};
            for (int i = 0; i < 16; i++) {
                float w = wtbl[widx[i]] * (1.0f / 64.0f), iw = 1.0f - w;
                a00 += iw * iw; a01 += iw * w; a11 += w * w;
                for (int c = 0; c < nch; c++) {
                    float v = (float)rgba[i * 4 + c];
                    b0[c] += iw * v; b1[c] += w * v;
                }
            }
            float det = a00 * a11 - a01 * a01;
            if (det > 1e-4f) {
                float inv = 1.0f / det;
                for (int c = 0; c < nch; c++) {
                    e0[c] = clamp_u8((int)((a11 * b0[c] - a01 * b1[c]) * inv + 0.5f));
                    e1[c] = clamp_u8((int)((a00 * b1[c] - a01 * b0[c]) * inv + 0.5f));
                }
            }
        }
    }

    // Header: 11-bit mode (0x53 opaque 3-bit, 0x42 alpha 2-bit), 2-bit parts=0, 4-bit CEM (8 or 12).
    put_bits_le(out, 0, opaque ? 0x53ull : 0x42ull, 11);
    put_bits_le(out, 11, 0ull, 2);
    put_bits_le(out, 13, opaque ? 8ull : 12ull, 4);
    for (int c = 0; c < nch; c++) {
        put_bits_le(out, 17 + c * 16, (uint64_t)e0[c], 8);
        put_bits_le(out, 25 + c * 16, (uint64_t)e1[c], 8);
    }

    // Pack weights LSB-first, then bit-reverse into top bytes [15..10/12] of ASTC block.
    const int wbits = opaque ? 3 : 2;
    uint64_t wpacked = 0;
    for (int i = 0; i < 16; i++) wpacked |= ((uint64_t)widx[i]) << (i * wbits);
    const int nbytes = opaque ? 6 : 4;
    for (int b = 0; b < nbytes; b++) out[15 - b] = rev8((uint8_t)((wpacked >> (b * 8)) & 0xFFu));
}

extern "C" void pn_decode_bc_rows(int dec, const uint8_t *src, uint8_t *dst, uint32_t w, uint32_t h) {
    if (!dst || !w || !h) return;
    if (dec == 6) { std::memset(dst, 0, (size_t)w * h * 8u); return; }
    if (!src) return;
    const uint32_t bx_n = (w + 3u) / 4u;
    const uint32_t by_n = (h + 3u) / 4u;
    if (dec == 7) {
        auto run_rows = [&](uint32_t y0, uint32_t y1) {
            for (uint32_t by = y0; by < y1; by++) {
                for (uint32_t bx = 0; bx < bx_n; bx++) {
                    const uint8_t *blk = src + ((size_t)by * bx_n + bx) * 16u;
                    uint8_t *out = dst + ((size_t)by * bx_n + bx) * 16u;
                    uint8_t rgba[16 * 4];
                    bcn::DecodeBc7(blk, rgba, 0, 0, 4, 4);
                    encode_astc4x4_rgba8(rgba, out);
                }
            }
        };
        if (by_n >= 16u && (size_t)bx_n * by_n >= 512u) {
            constexpr uint32_t nt = 4u;
            std::thread ts[nt - 1u];
            for (uint32_t t = 0; t < nt - 1u; t++) {
                uint32_t y0 = (by_n * t) / nt, y1 = (by_n * (t + 1u)) / nt;
                ts[t] = std::thread(run_rows, y0, y1);
            }
            run_rows((by_n * (nt - 1u)) / nt, by_n);
            for (uint32_t t = 0; t < nt - 1u; t++) ts[t].join();
        } else {
            run_rows(0u, by_n);
        }
        return;
    }
    const size_t gbpb = (dec == 8 || dec == 11 || dec == 12) ? 8u : 16u;
    const size_t out_bpp = (dec == 11 || dec == 12) ? 1u : (dec == 13 || dec == 14) ? 2u : (dec == 2 || dec == 3) ? 8u : 4u;
    const size_t pitch = (size_t)w * out_bpp;
    for (uint32_t by = 0; by < by_n; by++) {
        const uint32_t py = by * 4u;
        for (uint32_t bx = 0; bx < bx_n; bx++) {
            const uint32_t px = bx * 4u;
            const uint8_t *blk = src + ((size_t)by * bx_n + bx) * gbpb;
            uint8_t *out = dst + (size_t)py * pitch + (size_t)px * out_bpp;
            if (dec == 1) {
                bcn::DecodeBc7(blk, out, px, py, w, h);
            } else if (dec == 8) {
                bcn::DecodeBc1(blk, out, px, py, w, h);
            } else if (dec == 9) {
                bcn::DecodeBc2(blk, out, px, py, w, h);
            } else if (dec == 10) {
                bcn::DecodeBc3(blk, out, px, py, w, h);
            } else if (dec == 11 || dec == 12) {
                bcn::DecodeBc4(blk, out, px, py, w, h, dec == 12);
            } else if (dec == 13 || dec == 14) {
                bcn::DecodeBc5(blk, out, px, py, w, h, dec == 14);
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
