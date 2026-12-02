// PEANUTS: software BC6H/BC7 decode fallback for GPUs without hardware BPTC (e.g. PowerVR).
// Wraps bc_decoder (already compiled into peanuts_rt) with C linkage for vka_tex.c.
#include <cstddef>
#include <cstdint>
#include "bc_decoder.h"

extern "C" void pn_decode_bc_rows(int dec, const uint8_t *src, uint8_t *dst, uint32_t w, uint32_t h) {
    if (!src || !dst || !w || !h) return;
    const uint32_t bx_n = (w + 3u) / 4u;
    const uint32_t by_n = (h + 3u) / 4u;
    const size_t out_bpp = (dec == 1) ? 4u : 8u;
    const size_t pitch = (size_t)w * out_bpp;
    for (uint32_t by = 0; by < by_n; by++) {
        const uint32_t py = by * 4u;
        for (uint32_t bx = 0; bx < bx_n; bx++) {
            const uint32_t px = bx * 4u;
            const uint8_t *blk = src + ((size_t)by * bx_n + bx) * 16u;
            uint8_t *out = dst + (size_t)py * pitch + (size_t)px * out_bpp;
            if (dec == 1) bcn::DecodeBc7(blk, out, px, py, w, h);
            else if (dec == 2) bcn::DecodeBc6(blk, out, px, py, w, h, true);
            else if (dec == 3) bcn::DecodeBc6(blk, out, px, py, w, h, false);
        }
    }
}
