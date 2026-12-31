#include <assert.h>
#include <stdio.h>
#include "../experiments/gop-console/FrameBuffer.h"

int main(void)
{
    const uint32_t input[] = {0xAA112233, 0x00445566, 0x00FF0000,
                              0x000000FF, 0x0000FF00, 0x00FFFFFF};
    uint32_t out[12];
    for (size_t i = 0; i < 12; i++) out[i] = 0xDEADBEEF;
    // 3 visible pixels per row with two padding pixels and guards.
    PackGopPixels(out + 1, input, 3, 2, 5, 0);
    assert(!memcmp(out + 1, input, 3 * sizeof(uint32_t)));
    assert(!memcmp(out + 6, input + 3, 3 * sizeof(uint32_t)));
    assert(out[0] == 0xDEADBEEF && out[11] == 0xDEADBEEF);
    assert(out[4] == 0xDEADBEEF && out[5] == 0xDEADBEEF);
    assert(out[9] == 0xDEADBEEF && out[10] == 0xDEADBEEF);
    PackGopPixels(out + 1, input, 3, 2, 5, 1);
    assert(out[1] == 0x00332211 && out[2] == 0x00665544 && out[3] == 0x000000FF);
    assert(out[6] == 0x00FF0000 && out[7] == 0x0000FF00 && out[8] == 0x00FFFFFF);
    assert(out[0] == 0xDEADBEEF && out[11] == 0xDEADBEEF);
    assert(out[4] == 0xDEADBEEF && out[5] == 0xDEADBEEF);
    assert(out[9] == 0xDEADBEEF && out[10] == 0xDEADBEEF);
    puts("Passed BGR/RGB conversion, padded stride and buffer-boundary checks.");
    return 0;
}
