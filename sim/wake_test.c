#include "wake_word.h"
#include "recorder.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#define PI 3.14159265358979323846
static int16_t pcm[16000*4];
static pip_wake_model_t model;
static pip_wake_clip_t clip;
static size_t synth(float speed, float gain, bool other, bool noise)
{
    /* Synthetic changing formants exercise acoustic matching, not human Russian speech. */
    unsigned start=1600, duration=(unsigned)(16000*1.1/speed), end=start+duration;
    memset(pcm,0,sizeof pcm);
    const float f1[]={380,650,290,540,470},f2[]={2100,1300,2550,1600,2300};
    unsigned random=11;
    for(unsigned i=0;i<duration;i++) {
        float t=(float)i/duration*5, frac=t-floorf(t);
        unsigned k=(unsigned)t; if(k>=5) k=4;
        if(other) k=4-k;
        float amp=.2f+.8f*sinf((float)PI*frac);
        float a=sinf(2*PI*f1[k]*i/16000)+.7f*sinf(2*PI*f2[k]*i/16000)+.25f*sinf(2*PI*118*i/16000);
        random=random*1664525u+1013904223u;
        if(noise) a=((int)(random>>16)-32768)/32768.0f;
        pcm[start+i]=(int16_t)(gain*amp*a);
    }
    return end+3200;
}
static void extract(float speed,float gain,bool other,bool noise)
{
    size_t n=synth(speed,gain,other,noise);
    assert(pip_wake_extract(&clip,pcm,n));
}
int main(void)
{
    assert(!pip_wake_matches(&model,&clip));
    assert(!pip_wake_extract(&clip,pcm,16000));
    extract(1,2700,false,false); assert(pip_wake_enroll(&model,&clip));
    assert(!pip_wake_matches(&model,&clip));
    extract(.92f,2200,false,false); assert(pip_wake_enroll(&model,&clip));
    extract(1.11f,3900,false,false); assert(pip_wake_enroll(&model,&clip));
    extract(1.04f,1800,false,false);
    printf("same phrase costs %.2f %.2f %.2f\n",pip_wake_distance(&model.clip[0],&clip),pip_wake_distance(&model.clip[1],&clip),pip_wake_distance(&model.clip[2],&clip));
    assert(pip_wake_matches(&model,&clip));
    extract(1,2700,true,false);
    printf("different order costs %.2f %.2f %.2f\n",pip_wake_distance(&model.clip[0],&clip),pip_wake_distance(&model.clip[1],&clip),pip_wake_distance(&model.clip[2],&clip));
    assert(!pip_wake_matches(&model,&clip));
    extract(1,2700,false,true); assert(!pip_wake_matches(&model,&clip));
    assert(!pip_wake_extract(&clip,pcm,1600));
    assert(!pip_wake_extract(&clip,pcm,51200));
    pip_wake_clear(&model); assert(!model.count && !pip_wake_matches(&model,&clip));
    /* Standby waits through silence without opening an API request or timing out. */
    pip_rec_init(); assert(pip_rec_start_wake(true));
    int16_t frame[320]={0};
    for(unsigned i=0;i<1500;i++) pip_rec_feed(frame,320,16000);
    pip_rec_snapshot_t in; pip_rec_snapshot(&in);
    assert(in.state==PIP_REC_WAITING && in.received_ms==30000);
    for(unsigned i=0;i<320;i++) frame[i]=i%2?2000:-2000;
    for(unsigned i=0;i<200;i++) pip_rec_feed(frame,320,16000);
    pip_rec_snapshot(&in); assert(in.state==PIP_REC_READY && in.recorded_ms==PIP_WAKE_CAPTURE_MS);
    pip_rec_cancel(); assert(!pip_rec_wanted());
    assert(pip_rec_start_wake(false)); memset(frame,0,sizeof frame);
    for(unsigned i=0;i<400;i++) pip_rec_feed(frame,320,16000);
    pip_rec_snapshot(&in); assert(in.state==PIP_REC_ERROR && in.error==PIP_REC_ERR_NO_SPEECH);
    pip_rec_cancel();
    puts("Wake phrase synthetic matching, rejection, enrollment and standby capture passed");
}
