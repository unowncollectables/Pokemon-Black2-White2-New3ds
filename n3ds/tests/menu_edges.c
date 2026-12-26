/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "../nitro/menu_edges.h"
#include <assert.h>
#include <string.h>

int main(void) {
    static uint16_t src[WL_HEIGHT][WL_DS_WIDTH], dst[WL_HEIGHT][WL_WIDE_WIDTH];
    for (unsigned y = 0; y < WL_HEIGHT; ++y)
        for (unsigned x = 0; x < WL_DS_WIDTH; ++x)
            src[y][x] = y + 1 + (x < 8 ? 0 : x >= WL_DS_WIDTH - 8 ? 300 : x);
    for (unsigned mask = 0; mask < 4; ++mask) {
        src[0][7] = src[0][0] ^ (mask & 1);
        src[191][248] = src[191][255] ^ (mask & 2);
        bool ok = PbW2_MenuEdges(*src, *dst);
        assert(ok == (mask != 3));
        if (!ok) continue;
        for (unsigned y = 0; y < WL_HEIGHT; ++y) {
            assert(!memcmp(dst[y] + WL_LEFT, src[y], sizeof src[y]));
            for (unsigned x = 0; x < WL_LEFT; ++x) {
                assert(dst[y][x] == ((mask & 1) ? 0 : src[y][0]));
                assert(dst[y][WL_LEFT + WL_DS_WIDTH + x] == ((mask & 2) ? 0 : src[y][255]));
            }
        }
    }
    return 0;
}
