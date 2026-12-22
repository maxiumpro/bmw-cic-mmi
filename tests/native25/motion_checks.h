/* White-box host checks. Included after rgbout.c and c64avc_dec.c only in
 * the desktop test executable. The scalar oracles do not use DSP intrinsics. */
static uint32_t rand32(void)
{
    static uint32_t s = 5077u;
    s = s*1664525u + 1013904223u;
    return s;
}

static uint32_t start_oracle(const uint8_t *p, uint32_t n, uint32_t from)
{
    for (uint32_t i=from; i+2<n; i++)
        if (!p[i] && !p[i+1] && p[i+2]==1) return i;
    return n;
}

static void bitstream_checks(void)
{
    uint8_t data[8200], work[8192];
    /* Every alignment, prefix at the last possible offset and long zero runs. */
    for (uint32_t n=0; n<=64; n++) {
        for (uint32_t i=0; i<=n; i++) {
            for (unsigned pad=0; pad<8; pad++) {
                uint8_t *p=data+pad;
                memset(p,0x67,n);
                if (i+2<n) {
                    p[i]=p[i+1]=0;
                    p[i+2]=1;
                    if (pad&1) memset(p,0,i);
                }
                for (unsigned j=0; j<=n; j++)
                    CHECK(find_start_code(p,n,j)==start_oracle(p,n,j));
            }
        }
    }
    for (unsigned t=0; t<5000; t++) {
        const unsigned n = 1+rand32()%8180;
        uint32_t i=rand32()%8, zeros=rand32()%5;
        for (unsigned j=0;j<n;j++) data[i+j]=(uint8_t)(rand32()>>24);
        switch(t%5) {
        case 0: memset(data+i,0,n); break;
        case 1: for(unsigned j=0;j<n;j++) data[i+j] = (j%3==2) ? 3 : 0; break;
        case 2: if (n>=5) {unsigned k=i+rand32()%(n-4); data[k]=data[k+1]=0; data[k+2]=3;} break;
        case 3: data[i+n-1]=0; break;
        default: break;
        }
        unsigned pos=rand32()%n;
        CHECK(find_start_code(data+i,n,pos)==start_oracle(data+i,n,pos));
        dec_bs_stream_t bs = {0};
        bs.nal=data; bs.nal_len=i+n; bs.base_nal_pos=bs.nal_pos=i;
        bs.base_zeros=bs.zeros=zeros; bs.buf=work;
        dec_bs_fill(&bs);
        /* Even when the backing scratch has been reused, the authoritative
         * source must be sufficient to reconstruct the next byte position. */
        memset(work,0xa5,sizeof work);
        for (int pass=0; pass<3; pass++) {
            unsigned count=pass==0 ? 0 : pass==1 ? rand32()%(bs.len+1) : bs.len;
            unsigned p=i, z=zeros, k=count;
            while(k && p<bs.nal_len) {
                unsigned b=data[p++];
                if (z>=2 && b==3) { z=0; continue; }
                z=b ? 0 : z+1;
                k--;
            }
            dec_bs_stream_t test=bs;
            dec_bs_advance_base(&test,count);
            CHECK(k==0 && test.base_nal_pos==p && test.base_zeros==z);
        }
    }
}

static void plan_checks(void)
{
    uint32_t mask[QW], nr, bytes;
    const uint32_t bus=0x10000000u;
    /* Full, empty, sparse, and partial final groups; mirror canaries are
     * checked on the actual simulated transfers by display(). */
    for (unsigned t=0;t<5000;t++) {
        unsigned w=t%3==0 ? WIDE : t%3==1 ? 1040 : 960;
        unsigned h=t%4 ? HIGH : 2+2*(rand32()%240);
        unsigned stride=t%7 ? WIDE*2 : w*2;
        for (unsigned i=0;i<QW;i++) mask[i]=t%5==0 ? ~0u : t%5==1 ? 0 : rand32();
        unsigned n=build(mask,w,h,stride,bus,ref,&nr,&bytes), actual=0, y=0;
        CHECK(n>=3 && n<=h+3 && segs[0].dsp==blk+BLK_STATE && segs[0].n==4);
        CHECK(segs[n-2].dsp==blk+D_BUF && segs[n-1].dsp==blk && segs[n-1].n==8);
        for(unsigned j=1;j+2<n;j++) {
            pcim_seg_t s=segs[j];
            CHECK(s.n && s.n<=RGBOUT_CHUNK_BYTES && s.n<=PCIM_MAX_BYTES && !(s.n%(2*w)));
            if (stride!=2*w) CHECK(s.n==2*w);
            for (unsigned offset=0;offset<s.n;offset+=2*w) {
                while (y<h && !quad_set(mask,y/4)) y++;
                CHECK(y<h && s.bus+offset==bus+y*stride);
                CHECK((const uint8_t *)s.dsp+offset==ref+2*y*w);
                actual++; y++;
            }
        }
        while (y<h && !quad_set(mask,y/4)) y++;
        CHECK(y==h && actual==nr && bytes==actual*2*w);
    }
    /* Stop before every descriptor, including the final publication.
     * A new done sequence must not land after an abort or cancellation. */
    pcim_host_reset();
    R.mbox=0x20000000u;
    CHECK(!pcim_host_region(R.mbox,box,sizeof box));
    CHECK(!pcim_host_region(bus,vram[0],sizeof vram[0]));
    map_all(mask);
    for (int narrow=0; narrow<=1; narrow++) {
        unsigned w=narrow ? 1040 : WIDE;
        unsigned n=build(mask,w,HIGH,WIDE*2,bus,ref,&nr,&bytes);
        CHECK(n==(narrow ? 483u : RGBOUT_CHUNK_BYTES==40960u ? 33u : 23u));
        CHECK(nr==HIGH && bytes==w*HIGH*2);
        for (unsigned at=0;at<n;at++) {
            for (int fail=0;fail<2;fail++) {
                pcim_job_result_t result;
                memset(box,0,sizeof box);
                blk[0]=0x11223344u;
                blk[1]=0x55667788u;
                if (fail) pcim_host_fail(at+1,PCIM_E_ABORT);
                CHECK(!pcim_job_start(segs,n));
                pcim_host_job_step(at);
                if (!fail) pcim_job_cancel();
                pcim_host_job_step(n);
                CHECK(!pcim_job_end(&result) && result.err==(fail ? PCIM_E_ABORT : PCIM_E_CANCELLED));
                CHECK(result.done==at);
                for(unsigned i=0;i<8;i++) CHECK(box[MB_DSP+i]==0);
            }
        }
    }
    memset(blk,0,sizeof blk);
    memset(vram,0,sizeof vram);
    memset(&R,0,sizeof R);
    pcim_host_reset();
}

/* Isolate the helpers from decode timing. Indirect calls keep each pass
 * observable. Report host wall time, never the fake PCI driver's ticks. */
static void measure_kernels(void)
{
    uint32_t (*volatile scan)(const uint8_t *,uint32_t,uint32_t)=find_start_code;
    void (*volatile advance)(dec_bs_stream_t *,uint32_t)=dec_bs_advance_base;
    uint32_t (*volatile plan)(const uint32_t *,uint32_t,uint32_t,uint32_t,uint32_t,
                              const uint8_t *,uint32_t *,uint32_t *)=build;
    dec_bs_stream_t bs={0};
    uint8_t input[32768], l2[8192];
    uint32_t mask[QW],nr,bytes;
    const unsigned loops=8000;
    volatile unsigned sink=0;
    for (unsigned i=0;i<sizeof input;i++) input[i]=(uint8_t)(rand32()>>24);
    /* Pseudorandom bytes, with isolated zeros but no emulation-prevention
     * bytes or prefixes before the terminating three-byte start code. */
    for (unsigned i=1;i<sizeof input;i++)
        if (!input[i-1] && !input[i]) input[i]=2;
    input[32764]=2; input[32765]=input[32766]=0; input[32767]=1;
    bs.nal=input; bs.nal_len=sizeof input; bs.buf=l2;
    dec_bs_fill(&bs);
    CHECK(bs.len==DEC_BS_WIN_MAX && bs.nal_pos==bs.len);
    map_all(mask);
    uint64_t start=now_ns();
    for(unsigned i=0;i<loops;i++) sink+=scan(input,sizeof input,i&7);
    uint64_t split=now_ns();
    CHECK(sink==loops*32765u);
    for(unsigned i=0;i<loops;i++) {
        bs.base_nal_pos=bs.base_zeros=0;
        advance(&bs,6000u);
        sink+=bs.base_nal_pos;
    }
    uint64_t end=now_ns();
    CHECK(sink==loops*(32765u+6000u));
    printf("scan_ns %.1f advance_ns %.1f",(split-start)/(double)loops,(end-split)/(double)loops);
    for (unsigned w=1280;w>=1040;w-=240) {
        unsigned count=loops*4;
        start=now_ns();
        for(unsigned i=0;i<count;i++)
            sink+=plan(mask,w,480,2560,0x10000000u,ref,&nr,&bytes);
        end=now_ns();
        CHECK(nr==480 && bytes==w*480*2);
        printf(" plan%u_ns %.1f",w,(end-start)/(double)count);
    }
    puts("");
}
