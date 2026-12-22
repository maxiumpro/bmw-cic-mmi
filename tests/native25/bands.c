/* Offline white-box regression for the opt-in PCI prefix. Build both the
 * historical callback and the current one using bands.py. No device I/O. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rgbout.c"
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); exit(2); } } while (0)
#define PITCH 2560u
#define HGT 480u
#define SIZE (PITCH * HGT)
#define MAIL 0x10000000u
#define BUS(k) (0x20000000u + (k)*0x200000u)
#define ALIGN _Alignas(128) static
ALIGN uint8_t vram[3][SIZE],io[RGBOUT_IO_BYTES],scratch[62464],ybuf[SIZE/2],uvbuf[SIZE/4];
ALIGN uint32_t host[128];
static uint32_t timer;
static yuvpack_stream_t colour = {1,0,"test"};
static uint32_t sample(void) {return timer;}
static int quiet(int level,const char *fmt,...) {(void)level;(void)fmt;return 0;}
static void wb(void*p,uint32_t n,int wait){(void)p;(void)n;(void)wait;}
int (*shim_host_printf)(int,const char*,...) = quiet;
void (*shim_host_cache_wb)(void*,uint32_t,int) = wb;
uint32_t (*shim_host_htime)(void)=sample;
void clkpub_session(uint32_t session,uint32_t box){(void)session;(void)box;}
static void reset(unsigned w)
{
    memset(&R,0,sizeof R);memset(&RW,0,sizeof RW);memset(&W,0,sizeof W);memset(&V,0,sizeof V);
    memset(host,0,sizeof host);memset(blk,0,sizeof blk);memset(&rgbout_stats,0,sizeof rgbout_stats);
    pcim_host_reset();
    CHECK(!pcim_host_region(MAIL,host,sizeof host));
    for(unsigned k=0;k<3;k++)CHECK(!pcim_host_region(BUS(k),vram[k],SIZE));
    memset(vram[0],0x5a,SIZE);
    memset(SF(0),0x79,w*HGT*2);
    host[H_MAGIC]=RGBOUT_HOST_MAGIC;host[H_VERSION]=RGBOUT_VERSION;
    host[H_CFG]=R.cfg_seq=21;host[H_SESSION]=R.session=17;host[H_ENABLE]=1;
    host[H_W]=1280;host[H_H]=HGT;host[H_STRIDE]=PITCH;
    host[H_BUF0]=BUS(0);host[H_BUF1]=BUS(1);host[H_BUF2]=BUS(2);
    R.mbox=MAIL;R.fmt_buf=host[H_FMT]=RGBOUT_FMT_YCC422|RGBOUT_FMT_LIM;
    R.have=R.pcim_state=R.cfg_valid=R.have_out=1;
    R.last_buf=R.done_buf=2;R.next_buf=0;R.geo_w=w;R.geo_ht=HGT;
    R.done_seq=host[H_ACK]=host[16+D_DONE]=3;host[16+D_BUF]=2;
    host[16+D_MAGIC]=RGBOUT_DSP_MAGIC;
    for(unsigned k=0;k<3;k++)map_all(R.pend[k]);
    timer=100u;
}
#ifdef CHECK_OLD
/* Evaluate the actual .15 gate. Force eligibility and a working QDMA path.
 * Same host, same bytes and calls at 12, 24, 36 and 48 ms. */
static void history(unsigned w,int live){
    avcd_early_t a={0};
    reset(w);memset(&E,0,sizeof E);
    memset(ybuf,170,sizeof ybuf);memset(uvbuf,128,sizeof uvbuf);
    a.src_y=ybuf;a.src_uv=uvbuf;a.y_strd=a.uv_strd=a.wd=w;a.ht=HGT;
    RW.live=live;
    rgbout_early_begin(1,&colour);
    for(unsigned tick=1;tick<=4;tick++){
        timer=12u*tick*HT_PER_MS;
        a.mb_rows=tick==4?30u:tick*7u;
        rgbout_early_rows(&a,io,sizeof io,scratch,sizeof scratch);
        pcim_host_job_step(1028);
        CHECK(host[16+D_DONE]==3);
    }
    printf("legacy width=%u live=%d jobs=%u sent_rows=%u\n",w,live,rgbout_stats.e_jobs,rgbout_stats.e_rows);
    if(live)CHECK(!rgbout_stats.e_jobs && !E.started);
    else CHECK(rgbout_stats.e_jobs && E.started);
    early_drop();
}
int main(void){
    for(unsigned w=1040;w<=1280;w+=240){history(w,1);history(w,0);}
    return 0;
}
#else
#if !RGBOUT_EARLY_BAND_ROWS
#error Build with -DRGBOUT_EARLY_BAND_ROWS, or use --history
#endif
static rgbout_rows_t row_input;
static unsigned checked_faults;
static void begin(unsigned w){
    reset(w);
    memset(&Band,0,sizeof Band);
    memset(&row_input,0,sizeof row_input);
    row_input.io=io;row_input.io_bytes=sizeof io;row_input.width=w;
    RW.serial=RW.want=4;
    RW.live=1; RW.w=w; RW.ht=HGT; RW.cfg=R.cfg_seq; RW.m=&colour;
    CHECK(conv_setup(&RW.cv,R.fmt_buf,&colour)==0);
    R.decoded=3;
    RW.src_y=ybuf; RW.src_uv=uvbuf;
    stage_begin();V.quads=120;memset(V.sc,0xff,sizeof V.sc);
    pcim_host_sleep_rate(1024);
}

static unsigned launch(unsigned w){
    uint32_t n;
    begin(w);
    band_try(&row_input,64);
    CHECK(Band.armed && !Band.inflight && !R.job);
    timer+=RGBOUT_BAND_ACK_MS*HT_PER_MS-1;
    band_try(&row_input,RGBOUT_EARLY_BAND_ROWS);
    CHECK(!R.job);
    timer++;
    band_try(&row_input,RGBOUT_EARLY_BAND_ROWS);
    CHECK(R.job && Band.inflight && Band.valid && R.job_stage==V.t);
    CHECK(Band.reads==2 && Band.rows && Band.rows<=RGBOUT_EARLY_BAND_ROWS);
    const pcim_seg_t *s=pcim_host_job_segs(&n);
    CHECK(n>1 && s[0].bus==MAIL+64+4*D_STATE && s[0].n==4);
    for(unsigned i=1;i<n;i++){
        unsigned offset=s[i].bus-BUS(0);
        CHECK(offset<PITCH*Band.rows && s[i].n<=PITCH*Band.rows-offset);
        CHECK(s[i].n<=RGBOUT_CHUNK_BYTES);
        if(w==1040)CHECK(s[i].n==2080 && offset%PITCH==0);
    }
    return n;
}

static void finish_picture(unsigned w){
    avcd_out_t o={0};
    o.src_y=ybuf;o.src_uv=uvbuf;o.y_wd=w;o.y_ht=HGT;
    o.frame_decoded=o.output_present=1;
    RW.final=1;RW.next_y=HGT;
    rgbout_decoded();
    CHECK(rgbout_picture(&o,io,sizeof io,scratch,sizeof scratch,&colour)==1);
}
static void verify_present(unsigned w,unsigned early){
    uint32_t n,bytes=0;
    const pcim_seg_t *s=pcim_host_job_segs(&n);
    CHECK(!Band.inflight && R.job && n>=3);
    CHECK(s[n-1].bus==MAIL+64 && s[n-1].n==8);
    for(unsigned i=1;i+2<n;i++)bytes+=s[i].n;
    CHECK(bytes==(HGT-early)*w*2);
    pcim_host_job_step(n-1);
    CHECK(host[16+D_DONE]==3 && host[16+D_BUF]==0);
    pcim_host_job_step(1);
    CHECK(job_collect()==PCIM_OK && R.done_seq==4 && R.next_buf==1);
    CHECK(host[16+D_DONE]==4 && !host[16+D_STATE] && host[16+D_BUF]==0);
    for(unsigned y=0;y<HGT;y++){
        CHECK(!memcmp(vram[0]+PITCH*y,SF(R.newest)+w*2*y,w*2));
        for(unsigned x=w*2;x<PITCH;x++) CHECK(vram[0][PITCH*y+x]==0x5a);
    }
    CHECK(rgbout_stats.rows_out==HGT);
}
static void test_faults(unsigned w){
    const unsigned n=launch(w);
    for(unsigned i=0;i<n;i++){
        for(unsigned cancel=0;cancel<2;cancel++){
            CHECK(launch(w)==n);
            if(!cancel)pcim_host_fail(i+1,PCIM_E_ABORT);
            pcim_host_job_step(i);
            if(cancel)pcim_job_cancel();
            pcim_host_job_step(n);
            CHECK(job_collect()==(cancel?PCIM_E_CANCELLED:PCIM_E_ABORT));
            CHECK(!Band.valid && !Band.inflight && !host[16+D_STATE]);
            CHECK(host[16+D_DONE]==3 && R.done_seq==3 && R.next_buf==0);
            finish_picture(w);
            verify_present(w,0);
            checked_faults++;
        }
    }
    /* A late failure in the final job must also re-dirty the prefix. */
    unsigned k=launch(w);
    pcim_host_job_step(k);
    finish_picture(w);
    pcim_host_fail(3,PCIM_E_ABORT);pcim_host_job_step(1028);
    CHECK(job_collect()==PCIM_E_ABORT && R.done_seq==3 && R.next_buf==0);
    for(unsigned q=0;q<HGT/4;q++)CHECK(quad_set(R.pend[0],q));
    CHECK(host[16+D_DONE]==3);
}
static void test_guards(unsigned w){
    for(unsigned test=0;test<16;test++){
        begin(w);
        band_try(&row_input,64);
        timer+=21*HT_PER_MS;
        switch(test){
        case 0: host[H_ENABLE]=0;break;
        case 1: host[H_ACK]=R.done_seq-2;break;
        case 2: host[H_CFG]++;break;
        case 3: host[H_SESSION]++;break;
        case 4: host[H_FMT]^=RGBOUT_FMT_SWAPC;break;
        case 5: host[H_STRIDE]+=4;break;
        case 6: W.on=1;break;
        case 7: R.qdma_off=1;break;
        case 8: host[H_BUF0]=BUS(2);break;
        case 9: host[H_SENT]=R.decoded+RGBOUT_SKIP_BACKLOG;break;
        case 10: host[H_BUF0]=BUS(1)+64;break;
        case 11: memset(V.sc,0,sizeof V.sc);break;
        case 12: R.geo_rot=1;break;
        case 13: pcim_host_fail(2,PCIM_E_ABORT);break;
        case 14: rows_drop();break;
        case 15: V.quads=3;break;
        }
        for(unsigned y=RGBOUT_EARLY_BAND_ROWS;y<480;y+=16)band_try(&row_input,y);
        CHECK(!Band.inflight && !R.job && Band.reads<=2);
    }
    begin(w);timer=0xfffff000u;band_try(&row_input,64);
    timer+=18*HT_PER_MS;band_try(&row_input,RGBOUT_EARLY_BAND_ROWS);
    CHECK(Band.inflight);
    rgbout_stop();
    CHECK(!R.job && !Band.valid && !Band.inflight && host[16+D_DONE]==3);
    /* A late PCI transfer still owns its staging frame after decode failure. */
    launch(w);pcim_host_job_step(2);rows_drop();
    CHECK(!Band.valid && Band.inflight && R.job);
    stage_begin();CHECK(V.t!=R.job_stage);stage_abandon();
    pcim_host_job_step(1028);
    CHECK(job_collect()==PCIM_OK && !host[16+D_STATE] && host[16+D_DONE]==3);
    /* PCI changes its config between band and final image. */
    launch(w);pcim_host_job_step(1);host[H_ENABLE]=0;
    avcd_out_t out={0};out.src_y=ybuf;out.src_uv=uvbuf;out.y_wd=w;out.y_ht=480;
    RW.final=1;RW.next_y=480;
    CHECK(!rgbout_picture(&out,io,sizeof io,scratch,sizeof scratch,&colour));
    CHECK(!R.job && !Band.valid && !host[16+D_STATE] && host[16+D_DONE]==3);
}
static void test_queue(unsigned w){
    unsigned n=launch(w);
    unsigned height=Band.rows;
    pcim_host_job_step(2);
    host[H_SENT]=5;
    finish_picture(w);
    CHECK(W.on && Band.queued && Band.inflight && !R.skipped);
    pcim_host_job_step(n);
    rgbout_pump(io,sizeof io);
    verify_present(w,height);
    /* A different picture supersedes the waiting one before PCI completes. */
    launch(w);host[H_SENT]=6;finish_picture(w);
    CHECK(W.on && Band.queued && Band.inflight);
    wait_drop(1);CHECK(!Band.queued && R.skipped==1);
    stage_begin();CHECK(V.t!=R.job_stage);
    memset(SF(V.t),0x71,w*HGT*2);memset(V.sc,0xff,sizeof V.sc);V.quads=HGT/4;
    stage_commit();
    memset(&W,0,sizeof W);W.on=1;W.w=w;W.ht=HGT;W.stride=PITCH;
    pcim_host_job_step(n);rgbout_pump(io,sizeof io);
    verify_present(w,0);
}
static void test_unresponsive_stop(unsigned w){
    static const uint8_t new_session[]="\x06\x05\x29" RGBOUT_UUID "CPRB:01:00000012:11000000" "\x80";
    unsigned n=launch(w);
    pcim_host_job_step(1);
    CHECK(host[16+D_STATE]==1);
    pcim_host_sleep_rate(0);  /* cancellation requested, DMA still owns its source */
    rgbout_stop();
    CHECK(R.job && Band.inflight && !Band.valid && !Band.queued && !Band.armed);
    CHECK(!R.have && !RW.live && !V.open && Band.detached && !R.have_out);
    CHECK(rgbout_sei(new_session,sizeof(new_session)-1));
    CHECK(R.session==17 && R.mbox==MAIL);
    CHECK(R.job && Band.inflight && !Band.valid && !Band.queued);
    host[16+D_STATE]=0xaa55;  /* unrelated owner of that mailbox */
    pcim_host_job_step(n);
    CHECK(job_collect()==PCIM_E_CANCELLED);
    CHECK(!R.job && !Band.inflight && host[16+D_STATE]==0xaa55 && host[16+D_DONE]==3);
    CHECK(rgbout_sei(new_session,sizeof(new_session)-1));
    CHECK(R.session==18 && R.mbox==0x11000000u && !Band.valid && !Band.queued && !Band.armed);
    CHECK(host[16+D_STATE]==0xaa55);
}
static void test_moved_mailbox(unsigned w){
    static const uint8_t moved[]="\x06\x05\x29" RGBOUT_UUID "CPRB:01:00000011:11000000" "\x80";
    unsigned n=launch(w);
    pcim_host_job_step(n);
    finish_picture(w);
    CHECK(R.job && !Band.inflight && Band.accounted_rows);
    pcim_host_job_step(2);
    pcim_host_sleep_rate(0);
    CHECK(rgbout_sei(moved,sizeof(moved)-1));
    CHECK(!R.have && R.job && R.mbox==MAIL && Band.detached && !Band.accounted_rows);
    host[16+D_STATE]=0x7777;
    pcim_host_job_step(1028);
    CHECK(rgbout_sei(moved,sizeof(moved)-1));
    CHECK(R.have && !R.job && R.mbox==0x11000000u && !Band.detached);
    CHECK(host[16+D_STATE]==0x7777 && host[16+D_DONE]==3);
    begin(w);
    finish_picture(w);
    CHECK(R.job && !Band.inflight);
    pcim_host_sleep_rate(0);
    rgbout_stop();
    CHECK(!R.have && R.job && Band.detached && !RW.live && !V.open);
    pcim_host_job_step(1028);
    rgbout_stop();
    CHECK(!R.job && !Band.detached);
}
int main(void){
    for(unsigned w=1040;w<=1280;w+=240){
        unsigned n=launch(w);
        pcim_host_job_step(n);
        CHECK(host[16+D_STATE]==1 && host[16+D_DONE]==3);
        unsigned height=Band.rows;
        finish_picture(w);verify_present(w,height);
        test_guards(w);test_queue(w);test_faults(w);test_unresponsive_stop(w);test_moved_mailbox(w);
    }
    printf("OK height=%d, both widths, prefix fault positions tested (abort + cancel)=%u\n",
           RGBOUT_EARLY_BAND_ROWS,checked_faults);
    return 0;
}
#endif
