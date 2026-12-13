// Objective decode-loop SNR harness: decode an L2HC frame with Huawei decoder,
// compare decoded PCM against the exact PCM that bitmatch96 fed into the encoder.
// Usage: dec_snr <decoder_so> <frame_bin> <rate> <frame> <bitrate>
// No product code, no APK, no main merge. Evidence only.
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

typedef int (*GetSize)(uint32_t*);
typedef int (*InitFn)(void**, void*, uint32_t);
typedef int (*ParamFn)(void*, const void*);
typedef int (*ApplyFn)(void*, void*);

typedef struct {
    int32_t rate;
    int16_t bits;
    int16_t channels;
    int16_t frame;
    int16_t bitrate;
    int16_t reserved[2];
} __attribute__((packed)) Params;

typedef struct {
    void*   in;        int32_t in_bytes;
    int32_t pad0;      void*   out;
    int32_t out_bytes; uint8_t tail[56];
} __attribute__((aligned(8))) Io;

int main(int argc, char** argv) {
    if (argc < 6) {
        printf("usage: %s <decoder_so> <frame_bin> <rate> <frame> <bitrate>\n", argv[0]);
        return 2;
    }
    const char* so = argv[1];
    const char* frame_path = argv[2];
    int rate = atoi(argv[3]);
    int N = atoi(argv[4]);
    int br = atoi(argv[5]);
    int p4 = argc > 6 ? atoi(argv[6]) : 24;
    int mode = argc > 7 ? atoi(argv[7]) : -1;

    // Generate the same deterministic PCM as bitmatch96.c (24-bit packed stereo).
    static uint8_t pcm_ref[1920*2*3];
    static double ref_l[1920], ref_r[1920];
    for (int i = 0; i < N; i++) {
        double t = (double)i / (double)rate;
        double sl = sin(2.0*M_PI*440.0*t)*0.5 + sin(2.0*M_PI*1200.0*t)*0.3;
        double sr = cos(2.0*M_PI*440.0*t)*0.5 + cos(2.0*M_PI*800.0*t)*0.3;
        ref_l[i] = sl; ref_r[i] = sr;
        int32_t vl = (int32_t)(sl*8388600.0), vr = (int32_t)(sr*8388600.0);
        pcm_ref[i*6+0]=vl&0xff; pcm_ref[i*6+1]=(vl>>8)&0xff; pcm_ref[i*6+2]=(vl>>16)&0xff;
        pcm_ref[i*6+3]=vr&0xff; pcm_ref[i*6+4]=(vr>>8)&0xff; pcm_ref[i*6+5]=(vr>>16)&0xff;
    }

    static uint8_t frame[16384];
    FILE* f = fopen(frame_path,"rb");
    if (!f) { printf("open frame FAIL\n"); return 2; }
    size_t frame_len = fread(frame,1,sizeof(frame),f);
    fclose(f);

    void* h = dlopen(so, RTLD_NOW);
    if (!h) { printf("dlopen FAIL %s\n", dlerror()); return 3; }
    GetSize gs=(GetSize)dlsym(h,"AudioL2hcDecGetSize");
    InitFn ini=(InitFn)dlsym(h,"AudioL2hcDecInit");
    ParamFn set=(ParamFn)dlsym(h,"AudioL2hcDecSetParam");
    ApplyFn app=(ApplyFn)dlsym(h,"AudioL2hcDecApply");
    if (!gs||!ini||!set||!app) { printf("dlsym FAIL\n"); return 3; }
    uint32_t sz=0; gs(&sz);
    void* block=NULL; posix_memalign(&block,64,(sz+63)&~(size_t)63); memset(block,0,sz);
    void* st=NULL;
    int rc=ini(&st,block,sz);
    if (rc!=0) { printf("Init rc=%d\n",rc); return 4; }
    Params p; memset(&p,0,sizeof(p));
    p.rate=rate; p.bits=(int16_t)p4; p.channels=2; p.frame=N; p.bitrate=br;
    if (mode >= 0) { ((uint8_t*)&p)[0xa] = (uint8_t)mode; ((uint8_t*)&p)[0xb] = 0; }
    rc=set(st,&p);
    if (rc!=0) { printf("SetParam rc=%d\n",rc); return 5; }

    static uint8_t pcm[16384];
    Io io; memset(&io,0,sizeof(io));
    io.in=frame; io.in_bytes=(int32_t)frame_len; io.out=pcm; io.out_bytes=0;
    rc=app(st,&io);
    printf("mode=%d p4=%d rate=%d N=%d br=%d frame=%u | DecApply rc=%d out_bytes=%d\n",
           mode,p4,rate,N,br,(unsigned)frame_len,rc,io.out_bytes);
    if (rc!=0 || io.out_bytes<=0) { dlclose(h); free(block); return 6; }

    // Decode 24-bit LE mono/stereo. Try to infer layout from out_bytes.
    // 24-bit stereo would be N*2*3; mono N*3.
    int is_stereo = (io.out_bytes >= N*2*3);
    int stride = is_stereo ? 6 : 3;
    printf("layout=%s (%d bytes/sample-pair)\n", is_stereo?"stereo":"mono", stride);
    double num_l=0,den_l=0,num_r=0,den_r=0;
    double sx=0,sy=0,sxx=0,syy=0,sxy=0;
    int cnt=0;
    double emax=0;
    for (int i=0;i<N;i++) {
        int32_t vl=(int32_t)pcm[i*stride] | ((int32_t)pcm[i*stride+1]<<8) |
                   ((int32_t)(int8_t)pcm[i*stride+2]<<16);
        double dl=(double)vl/8388608.0;
        double e=dl-ref_l[i];
        num_l+=e*e; den_l+=ref_l[i]*ref_l[i];
        if (fabs(e)>emax) emax=fabs(e);
        sx+=ref_l[i]; sy+=dl; sxx+=ref_l[i]*ref_l[i]; syy+=dl*dl; sxy+=ref_l[i]*dl; cnt++;
        if (is_stereo) {
            int off=i*stride+3;
            int32_t vr=(int32_t)pcm[off] | ((int32_t)pcm[off+1]<<8) |
                       ((int32_t)(int8_t)pcm[off+2]<<16);
            double dr=(double)vr/8388608.0;
            double er=dr-ref_r[i];
            num_r+=er*er; den_r+=ref_r[i]*ref_r[i];
        }
    }
    // lag search over decoded stream to absorb codec/MDCT delay
    double best_corr=-2, best_snr=-999; int best_lag=0;
    for (int lag=-400; lag<=400; lag++) {
        double sx2=0,sy2=0,sxx2=0,syy2=0,sxy2=0,num2=0,den2=0,n2=0;
        for (int i=0;i<N;i++) {
            int j=i+lag; if(j<0||j>=N) continue;
            int32_t v=(int32_t)pcm[j*stride]|((int32_t)pcm[j*stride+1]<<8)|((int32_t)(int8_t)pcm[j*stride+2]<<16);
            double dl=(double)v/8388608.0;
            double e=dl-ref_l[i];
            num2+=e*e; den2+=ref_l[i]*ref_l[i];
            sx2+=ref_l[i]; sy2+=dl; sxx2+=ref_l[i]*ref_l[i]; syy2+=dl*dl; sxy2+=ref_l[i]*dl; n2++;
        }
        if(n2<10) continue;
        double c=(n2*sxy2-sx2*sy2)/sqrt((n2*sxx2-sx2*sx2)*(n2*syy2-sy2*sy2)+1e-30);
        if(c>best_corr){best_corr=c;best_lag=lag;best_snr=den2>0?10*log10(den2/num2):-999;}
    }
    double snr_l = den_l>0 ? 10*log10(den_l/num_l) : -999;
    double corr = (cnt*sxy - sx*sy) / sqrt((cnt*sxx-sx*sx)*(cnt*syy-sy*sy)+1e-30);
    printf("SNR@0=%.2f dB corr@0=%.4f | BEST lag=%d SNR=%.2f dB corr=%.4f | maxerr=%.3f\n",
           snr_l,corr,best_lag,best_snr,best_corr,emax);
    // RMS of decoded output
    double rms=0; for (int i=0;i<io.out_bytes;i+=3) {
        int32_t v=(int32_t)pcm[i]|((int32_t)pcm[i+1]<<8)|((int32_t)(int8_t)pcm[i+2]<<16);
        rms+=(double)v*v/(8388608.0*8388608.0);
    }
    printf("decoded_rms=%.4f\n", sqrt(rms/(io.out_bytes/3)));
    dlclose(h); free(block);
    return 0;
}
