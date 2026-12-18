/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Host test (gcc -O2 tests/present_sharp.c): the tiled sharp scaler must match the
 * per-column loop it replaced in present.c, pixel for pixel, for every geometry the
 * presenter uses. The timing line is informational only: x86 caches hide the ARM11
 * L1 conflict misses the tiling removes, so only [PRES2] on hardware judges speed. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
typedef uint16_t u16;
enum { GAME_HEIGHT = 192 };
struct ScaleMap { unsigned width, height, sourceWidth; u16 nearestX[400]; unsigned nearestRow[240]; };
static void ref(u16 *fb, unsigned stride, unsigned rx, unsigned ry, unsigned W, unsigned H, const u16 *src, const struct ScaleMap *map){
  for (unsigned x=0;x<W;++x){ u16 *out = fb + (rx+x)*stride + stride-1-ry; unsigned nearX=map->nearestX[x];
    for(unsigned y=0;y<H;++y) out[-(int)y]=src[map->nearestRow[y]+nearX]; }
}
#include "../source/present_sharp.h"
int main(void){
  unsigned sws[2]={256,320}; unsigned Ws[3]={320,400,256}; unsigned Hs[2]={240,192};
  static u16 src[320*192], a[400*240], b[400*240];
  for (unsigned i=0;i<320*192;i++) src[i]=(i*2654435761u)>>16;
  for(int si=0;si<2;si++) for(int wi=0;wi<3;wi++) for(int hi=0;hi<2;hi++){
    unsigned sw=sws[si], W=Ws[wi], H=Hs[hi]; if (W<sw && W!=256) continue;
    struct ScaleMap m={W,H,sw};
    for(unsigned y=0;y<H;y++) m.nearestRow[y]=((2*y+1)*GAME_HEIGHT/(2*H))*sw;
    for(unsigned x=0;x<W;x++) m.nearestX[x]=(2*x+1)*sw/(2*W);
    unsigned rx=(400-W)/2, ry=(240-H)/2;
    memset(a,0x5a,400*240*2); memcpy(b,a,400*240*2);
    ref(a,240,rx,ry,W,H,src,&m); present_draw_sharp(b,240,rx,ry,W,H,src,m.nearestX,m.nearestRow);
    int identical=!memcmp(a,b,sizeof a);
    printf("sw=%u W=%u H=%u identical=%d\n",sw,W,H,identical);
    if (!identical) return 1;
  }
#ifndef PBW2_TEST_NO_TIMING
  struct ScaleMap m={400,240,320};
  for(unsigned y=0;y<240;y++) m.nearestRow[y]=((2*y+1)*GAME_HEIGHT/(2*240))*320;
  for(unsigned x=0;x<400;x++) m.nearestX[x]=(2*x+1)*320/(800);
  clock_t t=clock(); for(int i=0;i<2000;i++) ref(a,240,0,0,400,240,src,&m); double r=(double)(clock()-t)/CLOCKS_PER_SEC;
  t=clock(); for(int i=0;i<2000;i++) present_draw_sharp(b,240,0,0,400,240,src,m.nearestX,m.nearestRow); double n=(double)(clock()-t)/CLOCKS_PER_SEC;
  printf("x86 host: ref %.1f us/frame, new %.1f us/frame (ratio %.2f)\n", r/2000*1e6, n/2000*1e6, r/n);
#endif
  return 0;
}
