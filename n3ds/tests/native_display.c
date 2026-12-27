/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "../nitro/native_edges.h"
#include "../nitro/sharp_3d.h"
#include <assert.h>

static uint16_t screen[400 * 240 + 2], picture[320 * 192];
static void border(int lcd, int width) {
    int x0 = (lcd - width) / 2;
    uint16_t *fb = screen + 1;
    screen[0] = fb[lcd * 240] = 0x6996;
    for (int i = 0; i < lcd*240; ++i) fb[i] = 0;
    for (int y = 0; y < 192; ++y) {
        for (int x = 0; x < width; ++x) {
            picture[y*width+x] = (x & 7) + 1;
            fb[(x0+x)*240+215-y] = 0xfee1;
        }
    }
    NativeEdge_Fill(fb, lcd, picture, width);
    for (int x = 0; x < lcd; ++x) {
        bool side = x < x0 || x >= lcd-x0;
        for (int y = 0; y < 240; ++y)
            assert(fb[x*240+y] == (side ? (x & 7)+1 : 0xfee1));
    }
    assert(screen[0] == 0x6996 && fb[lcd*240] == 0x6996);
    picture[1] = 0x1234;
    assert(NativeEdge_Period(picture, 1) == 0);
    picture[width-3] = 0x5678;
    assert(NativeEdge_Period(picture+width-1, -1) == 0);
}

int main(void) {
    border(400,256); border(400,320); border(320,256); border(320,320);
    for (int mask = 0; mask < 16; ++mask)
        assert(Sharp_Crisp(4,mask&1,mask&2,mask&4,mask&8) == (mask == 8));
    SharpCadence c = {0};
    for (unsigned i = 0; i < 12; ++i) Sharp_Tick(&c, i%3 ? 33 : 44);
    assert(c.resting);
    Sharp_Tick(&c, 350);
    for (unsigned i = 0; i < 11; ++i) Sharp_Tick(&c, 34);
    assert(c.resting);
    Sharp_Tick(&c, 33);
    assert(!c.resting);
    for (unsigned mode = 0; mode <= 4; ++mode) {
        for (unsigned mask = 1; mask < 16; ++mask)
            assert(!Sharp_Eyes(mode,true,mask&1,mask&2,mask&4,mask&8,false));
        unsigned eyes = Sharp_Eyes(mode,true,false,false,false,false,false);
        assert(eyes == (mode == 1 ? 3 : mode == 2 || mode == 3 ? 1 : 0));
        assert(Sharp_Eyes(mode,false,false,false,false,false,false) == (mode == 1));
    }
    assert(!Sharp_Eyes(SHARP_AUTO,true,false,false,false,false,true));
    return 0;
}
