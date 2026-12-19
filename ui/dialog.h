/* Pure turn controller: one action per transition, bounded consent-driven session. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#define PIP_DIALOG_MAX_TURNS 10u
#define PIP_DIALOG_MAX_MS 300000u
#define PIP_DIALOG_AUDIO_GUARD_MS 750u
#define PIP_DIALOG_TEXT_GUARD_MS 2500u
typedef enum {
    DLG_IDLE, DLG_LISTEN, DLG_STT, DLG_CHAT, DLG_TTS, DLG_GUARD, DLG_ENDED
} pip_dialog_phase_t;
typedef enum { DLG_WAIT, DLG_OK, DLG_ERROR, DLG_SILENT, DLG_VOICE_STOP } pip_dialog_event_t;
typedef enum { DLG_NONE, DLG_RECORD, DLG_RECOGNIZE, DLG_ASK, DLG_SPEAK, DLG_FINISH } pip_dialog_action_t;
typedef enum { DLG_REASON_NONE, DLG_REASON_STOP, DLG_REASON_SILENT, DLG_REASON_LIMIT, DLG_REASON_ERROR } pip_dialog_reason_t;
typedef struct {
    pip_dialog_phase_t phase;
    pip_dialog_reason_t reason;
    unsigned turns;
    uint32_t started, entered;
    bool speak;
} pip_dialog_t;
static inline bool pip_dialog_active(const pip_dialog_t *d)
{
    return d->phase >= DLG_LISTEN && d->phase <= DLG_GUARD;
}
static inline pip_dialog_action_t pip_dialog_begin(pip_dialog_t *d, uint32_t now, bool speak)
{
    *d = (pip_dialog_t){.phase=DLG_LISTEN,.started=now,.entered=now,.speak=speak};
    return DLG_RECORD;
}
static inline pip_dialog_action_t pip_dialog_end(pip_dialog_t *d, pip_dialog_reason_t why)
{
    d->phase = DLG_ENDED;
    d->reason = why;
    return DLG_FINISH;
}
static inline pip_dialog_action_t pip_dialog_step(pip_dialog_t *d, uint32_t now, pip_dialog_event_t event)
{
    if (!pip_dialog_active(d)) return DLG_NONE;
    if ((uint32_t)(now-d->started) >= PIP_DIALOG_MAX_MS) return pip_dialog_end(d, DLG_REASON_LIMIT);
    if (event == DLG_ERROR) return pip_dialog_end(d, DLG_REASON_ERROR);
    if (event == DLG_SILENT) return pip_dialog_end(d, DLG_REASON_SILENT);
    if (event == DLG_VOICE_STOP) return pip_dialog_end(d, DLG_REASON_STOP);
    uint32_t elapsed = now - d->entered;
    switch(d->phase) {
    case DLG_LISTEN:
        if (elapsed >= 26000u) return pip_dialog_end(d, DLG_REASON_ERROR);
        if (event == DLG_OK) {
            if (d->turns >= PIP_DIALOG_MAX_TURNS) return pip_dialog_end(d, DLG_REASON_LIMIT);
            ++d->turns;
            d->phase=DLG_STT; d->entered=now; return DLG_RECOGNIZE;
        }
        break;
    case DLG_STT:
        if (elapsed >= 45000u) return pip_dialog_end(d, DLG_REASON_ERROR);
        if (event == DLG_OK) { d->phase=DLG_CHAT; d->entered=now; return DLG_ASK; }
        break;
    case DLG_CHAT:
        if (elapsed >= 50000u) return pip_dialog_end(d, DLG_REASON_ERROR);
        if (event == DLG_OK) {
            d->phase=d->speak ? DLG_TTS : DLG_GUARD; d->entered=now;
            return d->speak ? DLG_SPEAK : DLG_NONE;
        }
        break;
    case DLG_TTS:
        if (elapsed >= 85000u) return pip_dialog_end(d, DLG_REASON_ERROR);
        if (event == DLG_OK) { d->phase=DLG_GUARD; d->entered=now; }
        break;
    case DLG_GUARD:
        if (elapsed >= (d->speak ? PIP_DIALOG_AUDIO_GUARD_MS : PIP_DIALOG_TEXT_GUARD_MS)) {
            if (d->turns >= PIP_DIALOG_MAX_TURNS) return pip_dialog_end(d, DLG_REASON_LIMIT);
            d->phase=DLG_LISTEN; d->entered=now; return DLG_RECORD;
        }
        break;
    default: break;
    }
    return DLG_NONE;
}
/* Match only short whole-phrase commands, not questions containing the word "стоп". */
static inline bool pip_dialog_stop_phrase(const char *text)
{
    if (!text) return false;
    char out[96]; unsigned n=0;
    const unsigned char *p=(const unsigned char*)text;
    bool gap=false;
    while (*p) {
        unsigned char a=*p++;
        unsigned char b=0;
        if (a<128) {
            if (a<=' ' || strchr(".,!?;:-\"'()[]",a)) { gap=n!=0; continue; }
            if (a>='A'&&a<='Z') a=(unsigned char)(a+32);
        } else if ((a==0xd0 || a==0xd1) && *p>=0x80 && *p<=0xbf) {
            b=*p++;
            if (a==0xd0 && b>=0x90 && b<=0x9f) b=(unsigned char)(b+32);
            else if (a==0xd0 && b>=0xa0 && b<=0xaf) { a=0xd1; b=(unsigned char)(b-32); }
        } else return false;
        if (n+(gap?1:0)+(b?2:1)>=sizeof out) return false;
        if (gap) out[n++]=' ';
        gap=false; out[n++]=(char)a;
        if (b) out[n++]=(char)b;
    }
    out[n]=0;
    return !strcmp(out,"стоп") || !strcmp(out,"пип стоп") || !strcmp(out,"стоп пип") ||
        !strcmp(out,"закончим разговор") || !strcmp(out,"закончи разговор") ||
        !strcmp(out,"хватит") || !strcmp(out,"stop") || !strcmp(out,"pip stop");
}
