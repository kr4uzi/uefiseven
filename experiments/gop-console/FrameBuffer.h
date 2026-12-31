/* The Windows DIB is tightly packed BGR32. Pack its visible pixels into
 * the firmware-selected stride, leaving padding unchanged, and convert
 * only if the GOP declares RGB32. The caller validates the dimensions
 * and allocates both buffers before calling this routine. */
#ifndef U7_FRAME_BUFFER_H
#define U7_FRAME_BUFFER_H
#include <stdint.h>
#include <stddef.h>
#include <string.h>

static inline void PackGopPixels(uint32_t *dst, const uint32_t *src, uint32_t width,
                                 uint32_t height, uint32_t stride, int rgb)
{
    for (uint32_t y = 0; y < height; ++y) {
        uint32_t *out = dst + (size_t)y * stride;
        const uint32_t *in = src + (size_t)y * width;
        if (!rgb) {
            memcpy(out, in, (size_t)width * 4);
        } else {
            for (uint32_t x = 0; x < width; ++x) {
                uint32_t p = in[x];
                out[x] = ((p & 0xFF) << 16) | (p & 0xFF00) | ((p >> 16) & 0xFF);
            }
        }
    }
}
#endif
