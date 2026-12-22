/* Exhaustive sample values for neutral and non-neutral H.264 P weights.
 * The oracle uses signed floor division, independent of the kernel's shift. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "c64avc_mc.c"

enum { WIDTH=64, HEIGHT=8, PITCH=80 };
static uint8_t input[PITCH*HEIGHT], result[PITCH*HEIGHT], expected[PITCH*HEIGHT];
static unsigned tests;
static uint8_t oracle(int value, int weight, int offset, int d)
{
    int scale = 1 << d;
    int v = value * weight + scale/2;
    v = (v >= 0 ? v/scale : -((-v+scale-1)/scale)) + offset;
    return v < 0 ? 0 : v > 255 ? 255 : (uint8_t)v;
}

static void compare(int chroma,int d,int u,int ou,int v,int ov)
{
    memcpy(result,input,sizeof result);
    memcpy(expected,input,sizeof expected);
    for (int y=0;y<HEIGHT;y++)
        for (int x=0;x<WIDTH;x++) {
            int i=y*PITCH+x;
            expected[i]=chroma && (x&1) ? oracle(input[i],v,ov,d) : oracle(input[i],u,ou,d);
        }
    if (chroma)
        apply_wp_chroma_nv12(result,PITCH,WIDTH/2,HEIGHT,u,ou,v,ov,d);
    else
        apply_wp_luma(result,PITCH,WIDTH,HEIGHT,u,ou,d);
    if (memcmp(result,expected,sizeof result)) {
        fprintf(stderr,"Mismatch chroma=%d d=%d weights=%d,%d offsets=%d,%d\n",chroma,d,u,v,ou,ov);
        exit(2);
    }
    tests++;
}

int main(void)
{
    static const int offsets[]={-128,-17,-1,0,1,17,127};
    memset(input,0x5a,sizeof input);
    for (int y=0;y<HEIGHT;y++)
        for (int x=0;x<WIDTH;x++)
            input[y*PITCH+x]=(uint8_t)((y*WIDTH+x)/2);
    for (int d=0;d<=7;d++) {
        int neutral=1<<d;
        compare(0,d,neutral,0,0,0);
        compare(1,d,neutral,0,neutral,0);
        for (int w=-128;w<=127;w++)
            for (unsigned j=0;j<sizeof offsets/sizeof offsets[0];j++) {
                int off=offsets[j];
                compare(0,d,w,off,0,0);
                compare(1,d,w,off,neutral,0);
                compare(1,d,neutral,0,w,off);
                compare(1,d,w,off,-1-w,-off-1);
            }
    }
    printf("OK %u weight cases with all 256 samples and untouched padding\n",tests);
    return 0;
}
