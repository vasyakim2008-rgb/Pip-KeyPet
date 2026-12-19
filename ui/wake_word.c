#include "wake_word.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define FFT 512u
#define WIN 400u
#define HOP 320u
#define PI 3.14159265358979323846f
#define MIN_FRAMES 20u /* roughly 0.4 seconds */
#define MAX_INPUT (16000u * PIP_WAKE_CAPTURE_MS / 1000u)
#define INF 1e9f

typedef struct { float re[FFT], im[FFT], window[WIN], rms[PIP_WAKE_FRAMES+12]; } scratch_t;
static void fft(scratch_t *s)
{
    for (unsigned i=1,j=0;i<FFT;i++) {
        unsigned bit=FFT>>1;
        for (; j&bit; bit>>=1) j^=bit;
        j^=bit;
        if(i<j) { float t=s->re[i];s->re[i]=s->re[j];s->re[j]=t; }
    }
    for (unsigned len=2;len<=FFT;len<<=1) {
        float c=cosf(-2*PI/len), d=sinf(-2*PI/len);
        for(unsigned i=0;i<FFT;i+=len) {
            float wr=1, wi=0;
            for(unsigned k=0;k<len/2;k++) {
                unsigned a=i+k,b=a+len/2;
                float tr=s->re[b]*wr-s->im[b]*wi, ti=s->re[b]*wi+s->im[b]*wr;
                s->re[b]=s->re[a]-tr; s->im[b]=s->im[a]-ti;
                s->re[a]+=tr; s->im[a]+=ti;
                float w=wr*c-wi*d; wi=wr*d+wi*c; wr=w;
            }
        }
    }
}
static int8_t quant(float x)
{
    if(x>120) return 120;
    if(x< -120) return -120;
    return (int8_t)lrintf(x);
}
bool pip_wake_extract(pip_wake_clip_t *out,const int16_t *pcm,size_t n)
{
    if(!out) return false;
    memset(out,0,sizeof *out);
    /* A clipped candidate, a very short noise or a long sentence is not a wake phrase. */
    if(!pcm || n<WIN+(MIN_FRAMES-1u)*HOP || n>=MAX_INPUT) return false;
    unsigned raw=(unsigned)((n-WIN)/HOP+1);
    scratch_t *s=calloc(1,sizeof *s);
    if(!s || raw>sizeof s->rms/sizeof s->rms[0]) { free(s); return false; }
    float peak=0;
    for(unsigned f=0;f<raw;f++) {
        float mean=0, energy=0;
        for(unsigned j=0;j<WIN;j++) mean+=pcm[f*HOP+j];
        mean/=WIN;
        for(unsigned j=0;j<WIN;j++) {float v=pcm[f*HOP+j]-mean;energy+=v*v;}
        s->rms[f]=sqrtf(energy/WIN);
        if(s->rms[f]>peak) peak=s->rms[f];
    }
    if(peak<250) { free(s); return false; }
    unsigned first=0,last=raw-1,voiced=0;
    float gate=fmaxf(110,peak*.055f);
    while(first<raw && s->rms[first]<gate) first++;
    while(last>first && s->rms[last]<gate) last--;
    if(first>=raw || last-first+1<MIN_FRAMES || last-first+1>PIP_WAKE_FRAMES) {free(s);return false;}
    for(unsigned f=first;f<=last;f++) if(s->rms[f]>=gate) voiced++;
    if(voiced<MIN_FRAMES/2) {free(s);return false;}
    for(unsigned j=0;j<WIN;j++) s->window[j]=.5f-.5f*cosf(2*PI*j/(WIN-1));
    /* 15 progressively wider bands, 94 Hz to 4.5 kHz; last component is energy contour. */
    static const unsigned edge[PIP_WAKE_BANDS]={3,5,7,10,13,17,22,28,35,43,53,65,79,96,117,145};
    for(unsigned f=first;f<=last;f++) {
        memset(s->re,0,sizeof s->re); memset(s->im,0,sizeof s->im);
        for(unsigned j=0;j<WIN;j++) {
            unsigned at=f*HOP+j;
            float prev=at?pcm[at-1]:pcm[at];
            s->re[j]=(pcm[at]-.95f*prev)*s->window[j];
        }
        fft(s);
        float band[PIP_WAKE_BANDS-1],mean=0;
        for(unsigned b=0;b<PIP_WAKE_BANDS-1;b++) {
            float e=0;
            for(unsigned k=edge[b];k<edge[b+1];k++) e+=s->re[k]*s->re[k]+s->im[k]*s->im[k];
            /* Relative floor reduces dependence on microphone gain. */
            band[b]=logf(e/(edge[b+1]-edge[b])+peak*peak*0.015f+1);
            mean+=band[b];
        }
        mean/=(PIP_WAKE_BANDS-1);
        for(unsigned b=0;b<PIP_WAKE_BANDS-1;b++) out->band[f-first][b]=quant((band[b]-mean)*9);
        out->band[f-first][PIP_WAKE_BANDS-1]=quant(logf(fmaxf(s->rms[f],gate)/peak)*24);
    }
    out->frames=last-first+1;
    volatile unsigned char *p=(volatile unsigned char*)s;
    for(size_t i=0;i<sizeof *s;i++) p[i]=0;
    free(s);
    return true;
}
static float cost(const int8_t *a,const int8_t *b)
{
    unsigned sum=0;
    for(unsigned k=0;k<PIP_WAKE_BANDS;k++) {
        unsigned delta=(unsigned)abs((int)a[k]-(int)b[k]);
        sum+=delta>80?80:delta;
    }
    return (float)sum/PIP_WAKE_BANDS;
}
float pip_wake_distance(const pip_wake_clip_t *a,const pip_wake_clip_t *b)
{
    if(!a||!b || a->frames<MIN_FRAMES || b->frames<MIN_FRAMES || a->frames>PIP_WAKE_FRAMES || b->frames>PIP_WAKE_FRAMES) return INF;
    unsigned n=a->frames,m=b->frames;
    if(n*100u<m*55u || m*100u<n*55u) return INF;
    float row[2][PIP_WAKE_FRAMES+1];
    for(unsigned j=0;j<=m;j++) row[0][j]=INF;
    row[0][0]=0;
    for(unsigned i=1;i<=n;i++) {
        float *prev=row[(i-1)&1],*cur=row[i&1];
        for(unsigned j=0;j<=m;j++) cur[j]=INF;
        unsigned center=i*m/n, radius=m/5+4;
        unsigned lo=center>radius?center-radius:1,hi=center+radius<m?center+radius:m;
        for(unsigned j=lo;j<=hi;j++) {
            float c=cost(a->band[i-1],b->band[j-1]);
            cur[j]=fminf(prev[j-1]+2*c,fminf(prev[j]+c+2,cur[j-1]+c+2));
        }
    }
    return row[n&1][m]/(n+m);
}
bool pip_wake_enroll(pip_wake_model_t *m,const pip_wake_clip_t *sample)
{
    if(!m||!sample||m->count>=PIP_WAKE_SAMPLES||sample->frames<MIN_FRAMES||sample->frames>PIP_WAKE_FRAMES) return false;
    for(unsigned i=0;i<m->count;i++) if(pip_wake_distance(&m->clip[i],sample)>15) return false;
    m->clip[m->count++]=*sample;
    return true;
}
bool pip_wake_matches(const pip_wake_model_t *m,const pip_wake_clip_t *sample)
{
    if(!m||!sample||m->count!=PIP_WAKE_SAMPLES) return false;
    float d01=pip_wake_distance(&m->clip[0],&m->clip[1]);
    float d02=pip_wake_distance(&m->clip[0],&m->clip[2]);
    float d12=pip_wake_distance(&m->clip[1],&m->clip[2]);
    float threshold=fmaxf(4.5f,fminf(12.0f,(d01+d02+d12)/3*1.35f+1.5f));
    unsigned matches=0;
    for(unsigned i=0;i<m->count;i++) if(pip_wake_distance(&m->clip[i],sample)<=threshold) matches++;
    return matches>=2;
}
void pip_wake_clear(pip_wake_model_t *m)
{
    if(!m) return;
    volatile unsigned char *p=(volatile unsigned char*)m;
    for(size_t i=0;i<sizeof *m;i++) p[i]=0;
}
