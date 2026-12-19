#include "dialog.h"
#include <assert.h>
#include <stdio.h>
int main(void)
{
    pip_dialog_t d={0};
    assert(pip_dialog_step(&d,0,DLG_OK)==DLG_NONE);
    assert(pip_dialog_begin(&d,10,true)==DLG_RECORD);
    assert(pip_dialog_step(&d,11,DLG_WAIT)==DLG_NONE);
    assert(pip_dialog_step(&d,20,DLG_OK)==DLG_RECOGNIZE && d.turns==1);
    assert(pip_dialog_step(&d,21,DLG_WAIT)==DLG_NONE);
    assert(pip_dialog_step(&d,30,DLG_OK)==DLG_ASK);
    assert(pip_dialog_step(&d,40,DLG_OK)==DLG_SPEAK);
    assert(pip_dialog_step(&d,50,DLG_WAIT)==DLG_NONE && d.phase==DLG_TTS);
    assert(pip_dialog_step(&d,60,DLG_OK)==DLG_NONE && d.phase==DLG_GUARD);
    assert(pip_dialog_step(&d,809,DLG_WAIT)==DLG_NONE);
    assert(pip_dialog_step(&d,810,DLG_WAIT)==DLG_RECORD && d.phase==DLG_LISTEN);
    assert(pip_dialog_step(&d,820,DLG_SILENT)==DLG_FINISH && d.reason==DLG_REASON_SILENT);
    assert(pip_dialog_step(&d,830,DLG_OK)==DLG_NONE);
    uint32_t t=1000;
    assert(pip_dialog_begin(&d,t,false)==DLG_RECORD);
    for (unsigned i=0;i<PIP_DIALOG_MAX_TURNS;i++) {
        assert(pip_dialog_step(&d,++t,DLG_OK)==DLG_RECOGNIZE);
        assert(pip_dialog_step(&d,++t,DLG_OK)==DLG_ASK);
        assert(pip_dialog_step(&d,++t,DLG_OK)==DLG_NONE && d.phase==DLG_GUARD);
        t+=PIP_DIALOG_TEXT_GUARD_MS;
        assert(pip_dialog_step(&d,t,DLG_WAIT)==(i+1==PIP_DIALOG_MAX_TURNS?DLG_FINISH:DLG_RECORD));
    }
    assert(d.reason==DLG_REASON_LIMIT && d.turns==10);
    pip_dialog_begin(&d,0,true);
    assert(pip_dialog_step(&d,1,DLG_ERROR)==DLG_FINISH);
    pip_dialog_begin(&d,0,true);
    assert(pip_dialog_step(&d,PIP_DIALOG_MAX_MS,DLG_WAIT)==DLG_FINISH);
    pip_dialog_begin(&d,0,true);
    assert(pip_dialog_step(&d,26000,DLG_WAIT)==DLG_FINISH);
    assert(pip_dialog_stop_phrase("Пип, СТОП!"));
    assert(pip_dialog_stop_phrase("  закончим разговор."));
    assert(!pip_dialog_stop_phrase("не стоп"));
    assert(!pip_dialog_stop_phrase("Что значит слово стоп?"));
    assert(!pip_dialog_stop_phrase(""));
    puts("Dialogue state machine, limits, silence and stop commands passed");
}
