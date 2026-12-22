/* Host-only. Exercise the C decoder, real row callback, staging and fake PCI
 * writes. Compare every emitted surface with an independent FFmpeg decode
 * packed by the scalar colour reference. No target addresses or drivers. */
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "c64avc_internal.h"
#include "c64avc_dec.c"
#include "rgbout.c"

#define CHECK(ok) do { if (!(ok)) { fprintf(stderr, "line %d: %s\n", __LINE__, #ok); exit(2); } } while (0)
#define WIDE 1280
#define HIGH 480
#define PIX (WIDE * HIGH)
#define ALIGN _Alignas(128) static
ALIGN uint8_t state[C64AVC_L2STATE_MIN], scratch[C64AVC_L2SCR_MIN], arena[C64AVC_SDRAM_MIN];
ALIGN uint8_t io[RGBOUT_IO_BYTES], box[512], vram[3][PIX*2], ref[PIX*2], raw[PIX*3/2], nal[4194304];
static yuvpack_stream_t colour = {1,0,"test"};
static unsigned callbacks, width, interrupted;
static int interrupt_this;
static uint8_t changed[RGBOUT_MAX_ROWS/16u];
static unsigned reused;
static uint64_t row_ns, frame_ns, plan_ns, image_bytes, segments;
static uint64_t now_ns(void);
#include "motion_checks.h"
static unsigned reset_scratch, yields;
static uint64_t samples[1500];
static int cmp_time(const void *p,const void *q)
{
    uint64_t a=*(const uint64_t *)p, b=*(const uint64_t *)q;
    return (a>b)-(a<b);
}
/* The target shares L2 scratch with audio. In stress runs discard the
 * window periodically so that decoding must resume from the original NAL. */
static void audio_yield(void *arg, uint32_t y)
{
    c64avc_dec_t *d = arg;
    if (reset_scratch && y % 5u == 2u) {
        memset(d->scr->bs_buf,0xa5,sizeof(d->scr->bs_buf));
        yields++;
    }
}
static uint64_t now_ns(void)
{
    struct timespec ts;
    timespec_get(&ts,TIME_UTC);
    return (uint64_t)ts.tv_sec*1000000000u+ts.tv_nsec;
}
static int alternate;
static uint32_t hosttime(void) { static uint32_t t; return ++t; }
static int quiet(int level, const char *fmt, ...) { (void)level; (void)fmt; return 0; }
static void wb(void *a,uint32_t n,int wait) { (void)a;(void)n;(void)wait; }
int (*shim_host_printf)(int, const char *, ...) = quiet;
void (*shim_host_cache_wb)(void *, uint32_t, int) = wb;
uint32_t (*shim_host_htime)(void) = hosttime;
void clkpub_session(uint32_t session,uint32_t mailbox) { (void)session; (void)mailbox; }

static void row(void *arg, uint32_t y, uint32_t w, const uint8_t *yt, const uint8_t *ut, uint32_t top,
                const uint8_t *yc, const uint8_t *uc, uint32_t cur, uint32_t stride)
{
    c64avc_dec_t *d = arg;
    rgbout_rows_t a = {0};
    a.serial = c64avc_pic_serial(d);
    a.y_start = y; a.width = w; a.n_top = top; a.n_cur = cur; a.stride = stride;
    a.y_top = yt; a.uv_top = ut; a.y_cur = yc; a.uv_cur = uc;
    a.io = io; a.io_bytes = sizeof io;
    a.scr_main = c64avc_row_scratch(d, C64AVC_ROW_SCRATCH_MAIN, &a.main_bytes);
    a.scr_ref = c64avc_row_scratch(d, C64AVC_ROW_SCRATCH_REF, &a.ref_bytes);
    callbacks++;
    if (interrupt_this && y>=188) return;
    /* Model the previous source still in flight during alternate frames. */
    if (!y && alternate) { R.job = 1; R.job_stage = R.newest; }
#ifndef BASELINE
    a.repeat = c64avc_rows_repeat(d,y,top+cur);
    unsigned before=R.qseq;
#endif
    uint64_t start = now_ns();
    rgbout_rows(&a);
    row_ns += now_ns()-start;
    CHECK(RW.live && !RW.bad && V.open);
#ifndef BASELINE
    if (R.qseq==before) {
        CHECK(a.repeat && RW.committed && RW.committed+1==a.serial);
        reused+=top+cur;
    }
#endif
}

static void display(const c64avc_frame_t *o, FILE *ff, unsigned frame)
{
    uint32_t i, fl, k=frame%3, n, nr, bytes;
    pcim_job_result_t res;
    avcd_out_t out = {0};
    out.frame_decoded = out.output_present = 1;
    CHECK(o->width==width && o->height==HIGH);
    rgbout_row_end(&out, o->serial, 1);
    CHECK(RW.final && V.open && V.quads==HIGH/4);
    R.job = 0;
    stage_refresh(&out,&RW.cv,width,HIGH,V.quads,V.quads,io,NULL,0);
    stage_commit();
#ifndef BASELINE
    row_committed(1);
#endif
    RW.live=RW.final=0;
    CHECK(fread(raw,1,width*HIGH*3/2,ff)==width*HIGH*3/2);
    for (i=0;i<HIGH;i++) CHECK(!memcmp(o->y+i*o->y_stride,raw+i*width,width));
    for (i=0;i<HIGH/2;i++) CHECK(!memcmp(o->uv+i*o->uv_stride,raw+(HIGH+i)*width,width));
    yuvpack_rows_ref(raw,raw+width*HIGH,width,width,width,HIGH,ref,width*2,
                     yuvpack_xform(1,colour.bt709,1,&fl),0);
    CHECK(!memcmp(ref,SF(R.newest),2*width*HIGH));
    uint64_t start=now_ns();
    n=build(R.pend[k],width,HIGH,WIDE*2,0x10000000u+k*0x200000u,SF(R.newest),&nr,&bytes);
    plan_ns+=now_ns()-start;
    CHECK(n>=3 && bytes==nr*width*2);
    image_bytes+=bytes;
    segments+=n-3;
    CHECK(!pcim_job_start(segs,n));
    pcim_host_job_step(n);
    CHECK(!pcim_job_end(&res) && !res.err && res.done==n);
    memset(R.pend[k],0,sizeof R.pend[k]);
    for (i=0;i<HIGH;i++) {
        CHECK(!memcmp(ref+i*width*2,vram[k]+i*WIDE*2,width*2));
        for(unsigned x=width*2;x<WIDE*2;x++) CHECK(vram[k][i*WIDE*2+x]==0);
    }
}

/* Check arbitrary group ranges, pre-existing bits and all rotations against
 * an independent bit-by-bit oracle. */
static void test_maps(void)
{
    uint32_t seed=73, sc[SW], want[RGBOUT_BUFS][QW], stale[RGBOUT_STAGES][SW];
    for (unsigned test=0;test<20000;test++) {
        unsigned start=(seed=seed*1664525u+1013904223u)%QUADS;
        unsigned end=start+(seed=seed*1664525u+1013904223u)%(QUADS-start+1);
        R.newest=test%RGBOUT_STAGES;
        for (unsigned b=0;b<RGBOUT_BUFS;b++)
            for(unsigned i=0;i<QW;i++) want[b][i]=R.pend[b][i]=(seed=seed*1664525u+1013904223u);
        for (unsigned b=0;b<RGBOUT_STAGES;b++)
            for(unsigned i=0;i<SW;i++) stale[b][i]=R.stale[b][i]=(seed=seed*1664525u+1013904223u);
        memset(sc,0,sizeof sc);
        for(unsigned j=start*2;j<end*2;j++) {
            seed=seed*1664525u+1013904223u;
            if(!(seed>>31)) continue;
            sc[j/32]|=1u<<(j%32);
            for(unsigned b=0;b<RGBOUT_STAGES;b++)
                if (b!=R.newest) stale[b][j/32]|=1u<<(j%32);
            for(unsigned b=0;b<RGBOUT_BUFS;b++) want[b][j/64]|=1u<<((j/2)%32);
        }
#ifdef BASELINE
        stage_apply(sc);
#else
        stage_apply(sc,start,end);
#endif
        CHECK(!memcmp(want,R.pend,sizeof want) && !memcmp(stale,R.stale,sizeof stale));
    }
    memset(&R,0,sizeof R);
}

#ifndef BASELINE
static void test_guards(void)
{
    rgbout_rows_t a = {0};
    a.width=RW.w=R.geo_w=WIDE; RW.ht=R.geo_ht=HIGH;
    a.serial=2; a.repeat=1; RW.committed=1;
    CHECK(reuse_rows(&a,12));
    V.t=1; R.stale[1][0]=32;
    CHECK(!reuse_rows(&a,12));
    R.stale[1][0]=64;
    CHECK(reuse_rows(&a,12));
    R.geo_rot=1; CHECK(!reuse_rows(&a,12)); R.geo_rot=0;
    R.geo_w=1040; CHECK(!reuse_rows(&a,12)); R.geo_w=WIDE;
    a.serial=3; CHECK(!reuse_rows(&a,12)); a.serial=2;
    a.repeat=0; CHECK(!reuse_rows(&a,12)); a.repeat=1;
    all_dirty(); CHECK(!reuse_rows(&a,12));
    RW.committed=1; rgbout_stop(); CHECK(!reuse_rows(&a,12));
    memset(&R,0,sizeof R); memset(&RW,0,sizeof RW); memset(&V,0,sizeof V);
}
#endif

int main(int argc,char **argv)
{
    uint32_t n;
    unsigned frames=0;
    uint64_t picture_ns=0;
    c64avc_cfg_t cfg={state,sizeof state,scratch,sizeof scratch,arena,sizeof arena,0,0,0,0};
    c64avc_dec_t *d=c64avc_init(&cfg);
    if (argc==2 && !strcmp(argv[1],"--kernels")) {
        bitstream_checks();
        plan_checks();
        measure_kernels();
        return 0;
    }
    CHECK(argc==5 && d);
    if (getenv("MOTION_CHECKS")) {
        bitstream_checks();
        plan_checks();
    }
    test_maps();
#ifndef BASELINE
    test_guards();
#endif
    FILE *bit=fopen(argv[1],"rb"), *ff=fopen(argv[2],"rb");
    width=atoi(argv[3]);
    CHECK(bit && ff && (width==1280 || width==1040));
    R.have=R.pcim_state=R.cfg_valid=1; R.fmt_buf=RGBOUT_FMT_YCC422|RGBOUT_FMT_LIM;
    R.geo_w=width; R.geo_ht=HIGH; R.mbox=0x20000000u;
    all_dirty(); pcim_host_reset();
    CHECK(!pcim_host_region(R.mbox,box,sizeof box));
    for (unsigned i=0;i<3;i++) CHECK(!pcim_host_region(0x10000000u+i*0x200000u,vram[i],sizeof vram[i]));
    reset_scratch=getenv("INTERRUPT_ROWS")!=NULL;
    c64avc_set_callbacks(d,row,d,audio_yield,d);
    int prev=-1;
    while (fread(&n,4,1,bit)==1) {
        c64avc_frame_t o={0};
        CHECK(n && n<=sizeof nal-4 && fread(nal+4,1,n,bit)==n);
        nal[0]=nal[1]=nal[2]=0; nal[3]=1;
        alternate=(frames%5==2 || frames%5==3);
        interrupt_this=getenv("INTERRUPT_ROWS") && frames%11==1 && frames+1<(unsigned)atoi(argv[4]);
        if (getenv("INTERRUPT_ROWS")) {
            if (frames%17==0) all_dirty();
            colour.bt709=(frames/9)%2;
        }
        rgbout_row_begin(1,&colour);
#ifndef BASELINE
        c64avc_prepare_reuse(d,rgbout_track_rows()?changed:NULL,sizeof changed,prev);
#endif
        uint64_t start = now_ns();
        CHECK(!c64avc_decode_annexb(d,nal,n+4,frames,&o));
        picture_ns += now_ns()-start;
        if (!o.valid) continue;
        CHECK(frames < sizeof(samples)/sizeof(samples[0]));
        samples[frames]=picture_ns;
        frame_ns += picture_ns;
        picture_ns=0;
#ifndef BASELINE
        prev=o.dpb_slot;
#endif
        if (interrupt_this) {
            /* Discard an output before commit. Keep decoding every reference. */
            CHECK(V.open && V.quads==47);
            rows_drop();
            R.job=0;
            CHECK(!V.open && fread(raw,1,width*HIGH*3/2,ff)==width*HIGH*3/2);
            interrupted++; frames++;
            continue;
        }
        display(&o,ff,frames++);
    }
    CHECK(frames==(unsigned)atoi(argv[4]) && fgetc(ff)==EOF && callbacks==30*frames);
    qsort(samples,frames,sizeof(samples[0]),cmp_time);
    printf("%u frames, %u callbacks, %u abandoned, %u rows reused, rows %.2f us/frame, decode+rows %.2f us/frame"
           ", plan %.2f ns, %llu segments, %llu bytes, %u scratch resets, p95 %.2f us\n",
           frames,callbacks,interrupted,reused,row_ns/(1000.*frames),frame_ns/(1000.*frames),
           plan_ns/(double)(frames-interrupted),(unsigned long long)segments,(unsigned long long)image_bytes,yields,
           samples[(frames*95+99)/100-1]/1000.);
    fclose(bit); fclose(ff);
    return 0;
}
