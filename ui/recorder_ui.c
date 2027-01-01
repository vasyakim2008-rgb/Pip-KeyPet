#include "recorder_ui.h"
#include "recorder.h"
#include "dialog.h"
#include "wake_word.h"
#include "stt.h"
#include "pip.h"
#include "shell.h"
#include "theme.h"
#include <stdio.h>
#include <stdlib.h>
#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#endif
#include <string.h>
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
EM_JS(void, browser_capture, (int enabled), {
    window.dispatchEvent(new CustomEvent("pip-record-control", {detail: enabled}));
});
#endif

static struct {
    lv_obj_t *status, *detail, *duration, *meter, *record, *play;
    lv_obj_t *screen, *recognize, *key, *overlay, *input, *hint, *chat_text, *tts_status, *tts_button;
    lv_obj_t *dialog_button, *dialog_status, *dialog_note, *dialog_text, *dialog_toggle;
    lv_obj_t *wake_button, *wake_status, *wake_text, *wake_record, *wake_arm, *wake_reset;
    bool wake_mode, wake_training, from_wake, wake_voice_stop, returning;
    uint32_t return_since;
    const char *wake_note;
    pip_dialog_t dialogue;
    bool dialog_mode;
    const char *dialog_error;
    char dialog_message[PIP_STT_TEXT_MAX*2+32];
    lv_timer_t *timer, *anim_timer;
    lv_obj_t *anim_panel, *anim_parts[9];
    unsigned anim_state, anim_level;
    uint32_t anim_since;
    bool result_shown, chat_key, chat_view, auto_spoken;
    uint32_t last_input;
    unsigned received;
    bool source_on;
} v;
/* Templates live only in RAM, independently of opening/closing application screens. */
static struct {
    pip_wake_model_t model;
    pip_wake_clip_t sample;
    bool armed, home_entered, capturing, cool;
    uint32_t armed_at, last_input, next_at;
    unsigned received;
} wake;
static pip_chat_snapshot_t ui_chat; /* UI thread only; avoid another 1 KB on its stack */
static void tick(lv_timer_t *t);
static const char *stt_error(pip_stt_error_t e);
static const char *chat_error(pip_stt_error_t e);
static void dialog_action(pip_dialog_action_t action);
static void open_dialog(lv_event_t *e);
static void dialog_toggle(lv_event_t *e);
static void wake_training_update(const pip_rec_snapshot_t *in);
static void wake_home_arm(void);
bool recorder_ui_wake_armed(void) { return wake.armed; }
void recorder_ui_wake_disarm(void)
{
    if (!wake.armed) return;
    if (wake.capturing) {
#ifdef __EMSCRIPTEN__
        browser_capture(false);
#endif
        pip_rec_cancel();
    }
    wake.armed = wake.home_entered = wake.capturing = wake.cool = false;
}

static void wipe_pcm(int16_t *pcm, size_t n)
{
    volatile int16_t *p=pcm;
    while(n--) *p++=0;
}
/* Only a finished local candidate is copied; never call STT from standby or training. */
static bool wake_features(void)
{
    size_t max=PIP_REC_RATE*PIP_WAKE_CAPTURE_MS/1000u;
#ifdef ESP_PLATFORM
    int16_t *pcm=heap_caps_malloc(max*sizeof *pcm,MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    int16_t *pcm=malloc(max*sizeof *pcm);
#endif
    if(!pcm) return false;
    size_t n=pip_rec_copy_pcm(pcm,max);
    bool ok=pip_wake_extract(&wake.sample,pcm,n);
    wipe_pcm(pcm,n);
    free(pcm);
    return ok;
}
static void source(bool on)
{
    if (v.source_on == on) return;
    v.source_on = on;
#ifdef __EMSCRIPTEN__
    browser_capture(on);
#endif
}
static void dialog_cleanup(void)
{
    source(false);
    pip_rec_cancel();
    pip_stt_cancel();
    pip_dialog_history_end();
}
void recorder_ui_external_cancel(void)
{
    recorder_ui_wake_disarm();
    if(v.wake_training) {
        v.wake_training=false;
        source(false);
        pip_rec_cancel();
        v.wake_note="Запись отменена";
    }
    v.from_wake=v.returning=false;
    if (v.dialog_mode && pip_dialog_active(&v.dialogue)) {
        pip_dialog_end(&v.dialogue, DLG_REASON_STOP);
        dialog_cleanup();
    }
}
static void record(lv_event_t *e)
{
    (void)e;
    pip_stt_snapshot_t st;
    pip_stt_snapshot(&st);
    if (st.busy) return;
    pip_rec_snapshot_t in;
    pip_rec_snapshot(&in);
    if (in.state == PIP_REC_WAITING || in.state == PIP_REC_RECORDING) {
        pip_rec_stop();
        source(false);
    } else if (in.state != PIP_REC_PLAYING && pip_rec_start()) {
        pip_stt_cancel();
        v.result_shown = false;
        v.received = 0;
        v.last_input = lv_tick_get();
        source(true);
    }
    tick(NULL);
}
static void play(lv_event_t *e)
{
    (void)e;
    pip_stt_snapshot_t st;
    pip_stt_snapshot(&st);
    if (st.busy) return;
    pip_rec_snapshot_t in;
    pip_rec_snapshot(&in);
    if (in.state == PIP_REC_PLAYING) pip_rec_stop_playback();
    else pip_rec_play();
    tick(NULL);
}
static void back(lv_event_t *e) { (void)e; shell_button(PIP_BTN_BOOT); }
static void label(lv_obj_t *o, const char *txt)
{
    if (strcmp(lv_label_get_text(o), txt)) lv_label_set_text(o, txt);
}
static void close_overlay(lv_event_t *e)
{
    if (v.anim_timer) { lv_timer_delete(v.anim_timer); v.anim_timer = NULL; }
    v.anim_panel = NULL;
    v.anim_state = 0;
    (void)e;
    if (v.wake_mode) {
        if(v.wake_training) { source(false); pip_rec_cancel(); }
        v.wake_mode=v.wake_training=false;
        v.wake_status=v.wake_text=v.wake_record=v.wake_arm=v.wake_reset=NULL;
    }
    if (v.dialog_mode) {
        recorder_ui_external_cancel();
        v.dialog_mode = false;
        v.dialog_status = v.dialog_note = v.dialog_text = v.dialog_toggle = NULL;
        memset(v.dialog_message, 0, sizeof v.dialog_message);
    }
    if (v.chat_view) {
        pip_tts_stop();
        pip_chat_snapshot(&ui_chat);
        if (ui_chat.state == PIP_STT_RUNNING) pip_chat_cancel();
    }
    if (v.chat_view || v.chat_key) v.result_shown = false;
    v.chat_view = v.chat_key = false;
    v.chat_text = v.tts_status = v.tts_button = NULL;
    if (v.input) lv_textarea_set_text(v.input, "");
    if (v.overlay) lv_obj_delete(v.overlay);
    v.overlay = v.input = v.hint = NULL;
}
static lv_obj_t *new_overlay(void)
{
    v.overlay = lv_obj_create(v.screen);
    lv_obj_remove_style_all(v.overlay);
    lv_obj_set_size(v.overlay, 466, 466);
    lv_obj_set_style_bg_color(v.overlay, lv_color_hex(th->bg), 0);
    lv_obj_set_style_bg_opa(v.overlay, LV_OPA_COVER, 0);
    lv_obj_remove_flag(v.overlay, LV_OBJ_FLAG_SCROLLABLE);
    return v.overlay;
}
static void save_key(lv_event_t *e)
{
    (void)e;
    if (!v.input) return;
    const char *key = lv_textarea_get_text(v.input);
    if (key[0] && !pip_stt_key_valid(key)) {
        lv_label_set_text(v.hint, "Без пробелов, до 128 знаков");
        return;
    }
    if (!(v.chat_key ? pip_chat_set_key(key) : pip_stt_set_key(key))) {
        lv_label_set_text(v.hint, "Не удалось сохранить");
        return;
    }
    v.result_shown = false;
    close_overlay(NULL);
    tick(NULL);
}
static void keyboard_event(lv_event_t *e)
{
    if (lv_event_get_code(e) == LV_EVENT_READY) save_key(e);
    else close_overlay(e);
}
static void key_editor(bool is_chat)
{
    if (v.overlay) return;
    pip_stt_snapshot_t st;
    pip_stt_snapshot(&st);
    if (st.busy) return;
    pip_chat_snapshot(&ui_chat);
    v.chat_key = is_chat;
    lv_obj_t *o = new_overlay();
    th_text_at(o, th->body, th->text, is_chat ? "DeepSeek API" : "Deepgram API", -1, 44);
    v.input = lv_textarea_create(o);
    lv_obj_set_size(v.input, 310, 52);
    lv_obj_align(v.input, LV_ALIGN_TOP_MID, 0, 94);
    lv_obj_set_style_text_font(v.input, th->small, 0);
    lv_textarea_set_one_line(v.input, true);
    lv_textarea_set_max_length(v.input, PIP_STT_KEY_MAX);
    lv_textarea_set_password_mode(v.input, true);
    lv_textarea_set_password_show_time(v.input, 0);
    lv_textarea_set_placeholder_text(v.input, (is_chat ? ui_chat.key_set : st.key_set) ? "Новый ключ (пусто — удалить)" : "Введи API-ключ");
#ifdef ESP_PLATFORM
    v.hint = th_text_at(o, th->small, th->dim, "Ключ сохраняется на Пипе", -1, 151);
#else
    v.hint = th_text_at(o, th->small, th->dim, "Только до перезагрузки", -1, 151);
#endif
    lv_obj_t *kb = lv_keyboard_create(o);
    lv_obj_set_size(kb, 354, 164);
    lv_obj_align(kb, LV_ALIGN_TOP_MID, 0, 181);
    lv_keyboard_set_textarea(kb, v.input);
    lv_obj_add_event_cb(kb, keyboard_event, LV_EVENT_READY, NULL);
    lv_obj_add_event_cb(kb, keyboard_event, LV_EVENT_CANCEL, NULL);
    th_button_at(o, 92, 361, 136, "Сохранить", true, save_key);
    th_button_at(o, 238, 361, 136, "Отмена", false, close_overlay);
}
static void open_key(lv_event_t *e) { (void)e; key_editor(false); }
static void open_chat_key(lv_event_t *e)
{
    (void)e;
    pip_chat_snapshot(&ui_chat);
    if (ui_chat.busy) return;
    close_overlay(NULL);
    key_editor(true);
}
static lv_obj_t *text_area(lv_obj_t *o, const char *text, int height)
{
    lv_obj_t *area = lv_obj_create(o);
    lv_obj_set_size(area, 326, height);
    lv_obj_align(area, LV_ALIGN_TOP_MID, 0, 101);
    lv_obj_set_style_bg_color(area, lv_color_hex(th->panel), 0);
    lv_obj_set_style_border_width(area, 0, 0);
    lv_obj_set_style_pad_all(area, 12, 0);
    lv_obj_set_scroll_dir(area, LV_DIR_VER);
    lv_obj_t *l = th_text(area, th->body, th->text, "");
    lv_obj_set_width(l, lv_pct(100));
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
    lv_label_set_text(l, text);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_LEFT, 0);
    return l;
}
static void speak_reply(lv_event_t *e)
{
    (void)e;
    pip_tts_snapshot_t t;
    pip_tts_snapshot(&t);
    v.auto_spoken = true;
    if (t.state == PIP_TTS_LOADING || t.state == PIP_TTS_PLAYING) pip_tts_stop();
    else if (t.state == PIP_TTS_READY) pip_tts_replay(pip_ai_voice_volume());
    else pip_tts_start(pip_ai_voice_volume());
    tick(NULL);
}
static void ask_chat(lv_event_t *e)
{
    (void)e;
    pip_chat_snapshot(&ui_chat);
    if (ui_chat.busy) return;
    if (!ui_chat.key_set) { open_chat_key(NULL); return; }
    bool cached = ui_chat.state == PIP_STT_DONE;
    close_overlay(NULL);
    lv_obj_t *o = new_overlay();
    v.chat_view = true;
    v.auto_spoken = cached;
    th_text_at(o, th->body, th->text, "Ответ Пипа", -1, 48);
    v.chat_text = text_area(o, cached ? ui_chat.reply : (pip_chat_uses_openai() ? "Отправляю в OpenAI…" : "Отправляю в DeepSeek…"), 180);
    v.tts_status = th_text_at(o, th->small, th->dim, "Голос: Максим", -1, 287);
    lv_obj_set_width(v.tts_status, 300);
    lv_obj_set_style_text_align(v.tts_status, LV_TEXT_ALIGN_CENTER, 0);
    v.tts_button = th_button_at(o, 77, 339, 147, "Озвучить", true, speak_reply);
    th_button_at(o, 242, 339, 147, "Назад", false, close_overlay);
    if (!cached) pip_chat_start();
    tick(NULL);
}
static void show_result(const char *text)
{
    if (v.overlay) return;
    v.result_shown = true;
    lv_obj_t *o = new_overlay();
    th_text_at(o, th->body, th->text, "Распознанный текст", -1, 48);
    text_area(o, text, 186);
    pip_chat_snapshot(&ui_chat);
    th_button_at(o, 77, 292, 147, ui_chat.state == PIP_STT_DONE ? "Ответ" : "Спросить", true, ask_chat);
    th_button_at(o, 242, 292, 147, "Ключ ИИ", false, open_chat_key);
    th_button_at(o, 168, 361, 130, "Назад", false, close_overlay);
}
static void recognize(lv_event_t *e)
{
    (void)e;
    pip_stt_snapshot_t st;
    pip_stt_snapshot(&st);
    if (st.busy) return;
    if (st.state == PIP_STT_DONE) { show_result(st.transcript); return; }
    if (!st.key_set) { open_key(NULL); return; }
    v.result_shown = false;
    pip_stt_start();
    tick(NULL);
}
static const char *stt_error(pip_stt_error_t e)
{
    switch (e) {
    case PIP_STT_ERR_KEY: return "Нужен ключ Deepgram";
    case PIP_STT_ERR_AUDIO: return "Сначала запиши фразу";
    case PIP_STT_ERR_WIFI: return "Подключи Wi-Fi";
    case PIP_STT_ERR_CLOCK: return "Не удалось сверить время";
    case PIP_STT_ERR_AUTH: return "Ключ отклонён";
    case PIP_STT_ERR_LIMIT: return "Лимит или баланс API";
    case PIP_STT_ERR_NETWORK: return "Нет связи с Deepgram";
    case PIP_STT_ERR_SERVICE: return "Ошибка сервера Deepgram";
    case PIP_STT_ERR_REPLY: return "Неверный ответ сервера";
    case PIP_STT_ERR_EMPTY: return "Речь не распознана";
    case PIP_STT_ERR_MEMORY: return "Недостаточно памяти";
    case PIP_STT_ERR_UNAVAILABLE: return "API только ESP и Web";
    default: return "Повтори попытку";
    }
}

static const char *chat_error(pip_stt_error_t e)
{
    bool openai = pip_chat_uses_openai();
    switch (e) {
    case PIP_STT_ERR_KEY: return openai ? "Подключи OpenAI в браузере" : "Нужен ключ DeepSeek";
    case PIP_STT_ERR_NETWORK: return openai ? "Нет связи с OpenAI" : "Нет связи с DeepSeek";
    case PIP_STT_ERR_SERVICE: return openai ? "Ошибка сервера OpenAI" : "Ошибка сервера DeepSeek";
    case PIP_STT_ERR_EMPTY: return openai ? "Пустой ответ OpenAI" : "Пустой ответ DeepSeek";
    default: return stt_error(e);
    }
}
static const char *dialog_rec_error(pip_rec_error_t e)
{
    return e == PIP_REC_ERR_NO_INPUT ? "Нет доступа к микрофону" :
        e == PIP_REC_ERR_MEMORY ? "Недостаточно памяти" :
        e == PIP_REC_ERR_FORMAT ? "Неверный формат аудио" : "Не удалось записать";
}
static void dialog_fail(const char *error)
{
    v.dialog_error = error;
    pip_dialog_end(&v.dialogue, DLG_REASON_ERROR);
    dialog_cleanup();
}
static void dialog_action(pip_dialog_action_t action)
{
    switch (action) {
    case DLG_RECORD:
        source(false);
        pip_stt_cancel(); /* clears previous audio/reply, not dialogue history */
        pip_rec_cancel();
        if (!pip_rec_start()) { dialog_fail("Не удалось начать запись"); return; }
        v.received = 0;
        v.last_input = lv_tick_get();
        source(true);
        break;
    case DLG_RECOGNIZE: {
        source(false);
        if (!pip_stt_start()) {
            pip_stt_snapshot_t st;
            pip_stt_snapshot(&st);
            dialog_fail(stt_error(st.error));
        }
        break;
    }
    case DLG_ASK:
        if (!pip_chat_start_dialog()) {
            pip_chat_snapshot(&ui_chat);
            dialog_fail(chat_error(ui_chat.error));
        }
        break;
    case DLG_SPEAK:
        if (!pip_tts_start(pip_ai_voice_volume())) {
            pip_tts_snapshot_t t;
            pip_tts_snapshot(&t);
            dialog_fail(stt_error(t.error));
        }
        break;
    case DLG_FINISH: dialog_cleanup(); break;
    default: break;
    }
}
/* Monochrome dialogue visuals. No network calls or additional audio capture. */
static unsigned triangle(unsigned t, unsigned period)
{
    t %= period;
    return t < period/2 ? t*200/period : (period-t)*200/period;
}
static void dialog_anim_frame(lv_timer_t *timer)
{
    (void)timer;
    if (!v.anim_panel || !v.anim_state) return;
    unsigned t = lv_tick_elaps(v.anim_since);
    static const int dx[8]={0,35,50,35,0,-35,-50,-35};
    static const int dy[8]={-50,-35,0,35,50,35,0,-35};
    for (unsigned i=0;i<9;i++) {
        int x=0,y=0,w=12,h=12;
        unsigned opa=255;
        bool visible=true;
        switch(v.anim_state) {
        case 1: case 4: /* listen / speak */
            x=((int)i-4)*23; w=10;
            h=10+(int)(triangle(t+i*87, v.anim_state==1?680:420) *
                (v.anim_state==1? (15+v.anim_level*85/100):100)/100);
            break;
        case 2: /* recognition */
            visible=i<3; x=((int)i-1)*32; y=-(int)triangle(t+i*150,900)/4;
            break;
        case 3: /* thinking */
            visible=i<8; x=dx[i%8]; y=dy[i%8];
            opa=45+((i+8-(t/100)%8)%8)*30;
            break;
        case 5: /* preparing voice / connection */
            visible=i<2;
            w=h=i==0?16:20+(int)triangle(t,1400);
            opa=i==0?255:35+triangle(t+700,1400);
            break;
        case 6: /* error */
            visible=i<2; w=9; h=65;
            break;
        default: visible=false; break;
        }
        lv_obj_t *o=v.anim_parts[i];
        if (!visible) { lv_obj_add_flag(o,LV_OBJ_FLAG_HIDDEN); continue; }
        lv_obj_remove_flag(o,LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_size(o,w,h);
        lv_obj_align(o,LV_ALIGN_CENTER,x,y);
        lv_obj_set_style_bg_opa(o,(lv_opa_t)opa,0);
        lv_obj_set_style_transform_rotation(o,v.anim_state==6?(i==0?450:-450):0,0);
        lv_obj_set_style_transform_pivot_x(o,w/2,0);
        lv_obj_set_style_transform_pivot_y(o,h/2,0);
    }
}
static void dialog_anim_update(const pip_rec_snapshot_t *in)
{
    if (!v.anim_panel) return;
    unsigned state=0;
    switch(v.dialogue.phase) {
    case DLG_LISTEN: state=in->received_ms?1:5; break;
    case DLG_STT: state=2; break;
    case DLG_CHAT: state=3; break;
    case DLG_TTS: {
        pip_tts_snapshot_t t; pip_tts_snapshot(&t);
        state=t.state==PIP_TTS_PLAYING?4:5; break;
    }
    case DLG_ENDED: if(v.dialogue.reason==DLG_REASON_ERROR) state=6; break;
    case DLG_IDLE: if(v.dialog_error) state=6; break;
    default: break;
    }
    v.anim_level=in->rms>6000?100:in->rms*100/6000;
    if(state!=v.anim_state) { v.anim_state=state; v.anim_since=lv_tick_get(); }
    /* Restore transcript automatically when idle or after a short error cue. */
    if(!state || (state==6 && lv_tick_elaps(v.anim_since)>1100)) {
        lv_obj_add_flag(v.anim_panel,LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_remove_flag(v.anim_panel,LV_OBJ_FLAG_HIDDEN);
        dialog_anim_frame(NULL);
    }
}
static void dialog_update(const pip_rec_snapshot_t *in, const pip_stt_snapshot_t *st)
{
    if (!v.dialog_mode) return;
    if (pip_dialog_active(&v.dialogue)) {
        pip_dialog_event_t event = DLG_WAIT;
        pip_tts_snapshot_t tts;
        switch (v.dialogue.phase) {
        case DLG_LISTEN:
            if (in->state == PIP_REC_READY) event = DLG_OK;
            else if (in->state == PIP_REC_ERROR) {
                event = in->error == PIP_REC_ERR_NO_SPEECH ? DLG_SILENT : DLG_ERROR;
                v.dialog_error = dialog_rec_error(in->error);
            } else if (in->state != PIP_REC_WAITING && in->state != PIP_REC_RECORDING) {
                event = DLG_ERROR; v.dialog_error = "Запись остановлена";
            }
            break;
        case DLG_STT:
            if (st->state == PIP_STT_DONE) {
                snprintf(v.dialog_message, sizeof v.dialog_message, "Ты: %s", st->transcript);
                event = pip_dialog_stop_phrase(st->transcript) ? DLG_VOICE_STOP : DLG_OK;
                if(event==DLG_VOICE_STOP) v.wake_voice_stop=true;
            } else if (st->state != PIP_STT_RUNNING) { event = DLG_ERROR; v.dialog_error = stt_error(st->error); }
            break;
        case DLG_CHAT:
            pip_chat_snapshot(&ui_chat);
            if (ui_chat.state == PIP_STT_DONE) {
                snprintf(v.dialog_message, sizeof v.dialog_message, "Ты: %s\n\nПип: %s", st->transcript, ui_chat.reply);
                event = DLG_OK;
            } else if (ui_chat.state != PIP_STT_RUNNING) {
                event = DLG_ERROR;
                v.dialog_error = chat_error(ui_chat.error);
            }
            break;
        case DLG_TTS:
            pip_tts_snapshot(&tts);
            if (tts.state == PIP_TTS_READY) event = DLG_OK;
            else if (tts.state != PIP_TTS_PLAYING && tts.state != PIP_TTS_LOADING) {
                event = DLG_ERROR; v.dialog_error = tts.error == PIP_STT_ERR_REPLY ? "Не удалось получить аудио" : stt_error(tts.error);
            }
            break;
        default: break;
        }
        pip_dialog_action_t action = pip_dialog_step(&v.dialogue, lv_tick_get(), event);
        if (v.dialogue.reason == DLG_REASON_ERROR && event == DLG_WAIT) v.dialog_error = "Время ожидания истекло";
        dialog_action(action);
    }
    const char *status = "Готов к диалогу";
    switch (v.dialogue.phase) {
    case DLG_LISTEN: status = in->state == PIP_REC_RECORDING ? "Записываю…" : "Слушаю…"; break;
    case DLG_STT: status = "Распознаю…"; break;
    case DLG_CHAT: status = "Думаю…"; break;
    case DLG_TTS: {
        pip_tts_snapshot_t t;
        pip_tts_snapshot(&t);
        status = t.state == PIP_TTS_PLAYING ? "Говорю…" : "Готовлю голос…";
        break;
    }
    case DLG_GUARD: status = "Пауза…"; break;
    case DLG_ENDED:
        status = v.dialogue.reason == DLG_REASON_SILENT ? "Не слышу тебя" :
            v.dialogue.reason == DLG_REASON_LIMIT ? "Лимит сеанса" :
            v.dialogue.reason == DLG_REASON_ERROR ? "Диалог остановлен" : "Диалог завершён";
        break;
    default: break;
    }
    dialog_anim_update(in);
    label(v.dialog_status, status);
    if (v.dialog_message[0]) label(v.dialog_text, v.dialog_message);
    char note[96];
    if (v.dialog_error && (v.dialogue.phase == DLG_IDLE || v.dialogue.reason == DLG_REASON_ERROR))
        snprintf(note, sizeof note, "%s", v.dialog_error);
    else if (pip_dialog_active(&v.dialogue))
        snprintf(note, sizeof note, "Реплики: %u/%u", v.dialogue.turns, PIP_DIALOG_MAX_TURNS);
    else if (v.dialogue.phase == DLG_ENDED && v.from_wake &&
             (v.dialogue.reason == DLG_REASON_SILENT || v.dialogue.reason == DLG_REASON_LIMIT || v.wake_voice_stop))
        snprintf(note, sizeof note, "Вернусь к ожиданию…");
    else if (v.dialogue.phase == DLG_ENDED)
        snprintf(note, sizeof note, "Реплик: %u/%u · микрофон выкл.", v.dialogue.turns, PIP_DIALOG_MAX_TURNS);
    else snprintf(note, sizeof note, "До %u реплик · запросы платные", PIP_DIALOG_MAX_TURNS);
    label(v.dialog_note, note);
    label(lv_obj_get_child(v.dialog_toggle, 0), pip_dialog_active(&v.dialogue) ? "Стоп" : "Начать");
    lv_obj_set_state(v.dialog_toggle, LV_STATE_DISABLED, !pip_dialog_active(&v.dialogue) && st->busy);
}
static void dialog_toggle(lv_event_t *e)
{
    (void)e;
    if (pip_dialog_active(&v.dialogue)) {
        v.from_wake=v.returning=false; /* physical/touch Stop turns standby off too */
        pip_dialog_end(&v.dialogue, DLG_REASON_STOP);
        dialog_cleanup();
        tick(NULL);
        return;
    }
    pip_stt_snapshot_t st;
    pip_stt_snapshot(&st);
    pip_chat_snapshot(&ui_chat);
    if (st.busy) return;
    if (!st.key_set || !ui_chat.key_set) {
        v.dialogue = (pip_dialog_t){0};
        v.dialog_error = !st.key_set ? "Нужен ключ Deepgram" : chat_error(PIP_STT_ERR_KEY);
        tick(NULL);
        return;
    }
    pip_stt_cancel();
    pip_rec_cancel();
    if (!pip_dialog_history_begin()) {
        v.dialogue = (pip_dialog_t){0};
        v.dialog_error = "Недостаточно памяти";
        tick(NULL);
        return;
    }
    v.returning=v.wake_voice_stop=false;
    v.dialog_error = NULL;
    snprintf(v.dialog_message, sizeof v.dialog_message, "Скажи фразу после «Слушаю…». Для выхода: «Пип, стоп».");
    label(v.dialog_text, v.dialog_message);
    dialog_action(pip_dialog_begin(&v.dialogue, lv_tick_get(), pip_ai_speak_enabled()));
    tick(NULL);
}
static void open_dialog(lv_event_t *e)
{
    (void)e;
    if (v.overlay) return;
    pip_stt_snapshot_t st;
    pip_stt_snapshot(&st);
    if (st.busy) return;
    source(false); pip_rec_cancel(); pip_stt_cancel(); pip_dialog_history_end();
    v.dialog_mode = true;
    v.from_wake=v.wake_voice_stop=v.returning=false;
    v.dialogue = (pip_dialog_t){0};
    v.dialog_error = NULL;
    v.dialog_message[0]=0;
    lv_obj_t *o = new_overlay();
    th_text_at(o, th->body, th->text, "Диалог с Пипом", -1, 42);
    v.dialog_status = th_text_at(o, th->body, th->text, "Готов к диалогу", -1, 83);
    v.dialog_text = text_area(o, "Нажми «Начать». Пип будет отвечать сам. Скажи «Пип, стоп» для выхода.", 164);
    lv_obj_align(lv_obj_get_parent(v.dialog_text), LV_ALIGN_TOP_MID, 0, 123);
    v.anim_panel=lv_obj_create(o);
    lv_obj_remove_style_all(v.anim_panel);
    lv_obj_set_size(v.anim_panel,326,164);
    lv_obj_align(v.anim_panel,LV_ALIGN_TOP_MID,0,123);
    lv_obj_set_style_bg_color(v.anim_panel,lv_color_hex(0x000000),0);
    lv_obj_set_style_bg_opa(v.anim_panel,LV_OPA_COVER,0);
    lv_obj_set_style_radius(v.anim_panel,16,0);
    lv_obj_remove_flag(v.anim_panel,LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    for(unsigned i=0;i<9;i++) {
        lv_obj_t *p=v.anim_parts[i]=lv_obj_create(v.anim_panel);
        lv_obj_remove_style_all(p);
        lv_obj_set_style_bg_color(p,lv_color_hex(0xffffff),0);
        lv_obj_set_style_radius(p,LV_RADIUS_CIRCLE,0);
        lv_obj_remove_flag(p,LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    }
    lv_obj_add_flag(v.anim_panel,LV_OBJ_FLAG_HIDDEN);
    v.anim_timer=lv_timer_create(dialog_anim_frame,33,NULL);
    v.dialog_note = th_text_at(o, th->small, th->dim, "", -1, 300);
    lv_obj_set_width(v.dialog_note, 310);
    lv_obj_set_style_text_align(v.dialog_note, LV_TEXT_ALIGN_CENTER, 0);
    v.dialog_toggle = th_button_at(o, 77, 355, 147, "Начать", true, dialog_toggle);
    th_button_at(o, 242, 355, 147, "Назад", false, close_overlay);
    tick(NULL);
}
/* ---------- Local wake phrase: explicit enrollment and one owner of the recorder ---------- */
static void wake_record(lv_event_t *e)
{
    (void)e;
    if(!v.wake_mode || v.wake_training || wake.model.count>=PIP_WAKE_SAMPLES) return;
    pip_stt_snapshot_t st;
    pip_stt_snapshot(&st);
    if(st.busy) return;
    pip_stt_cancel();
    pip_rec_cancel();
    if(!pip_rec_start_wake(false)) { v.wake_note="Недостаточно памяти"; tick(NULL); return; }
    v.wake_training=true;
    v.wake_note=NULL;
    v.received=0;
    v.last_input=lv_tick_get();
    source(true);
    tick(NULL);
}
static void wake_reset(lv_event_t *e)
{
    (void)e;
    source(false);
    pip_rec_cancel();
    v.wake_training=false;
    pip_wake_clear(&wake.model);
    memset(&wake.sample,0,sizeof wake.sample);
    v.wake_note="Образцы удалены";
    tick(NULL);
}
static void wake_home_arm(void)
{
    /* Called on the LVGL thread only. Leaving the app closes its recording first. */
    if(wake.model.count!=PIP_WAKE_SAMPLES) return;
    shell_home(); /* may call recorder_ui_close(), so arm only after that returns */
    wake.armed=true;
    wake.home_entered=wake.capturing=wake.cool=false;
    wake.armed_at=lv_tick_get();
}
static void wake_arm(lv_event_t *e)
{
    (void)e;
    if(!v.wake_mode || v.wake_training || wake.model.count!=PIP_WAKE_SAMPLES) return;
    pip_stt_snapshot_t st;
    pip_stt_snapshot(&st);
    pip_chat_snapshot(&ui_chat);
    if(st.busy) return;
    if(!st.key_set || !ui_chat.key_set) {
        v.wake_note=!st.key_set ? "Нужен ключ Deepgram" : chat_error(PIP_STT_ERR_KEY);
        tick(NULL); return;
    }
    wake_home_arm();
}
static void open_wake(lv_event_t *e)
{
    (void)e;
    if(v.overlay) return;
    pip_stt_snapshot_t st;
    pip_stt_snapshot(&st);
    if(st.busy) return;
    source(false); pip_rec_cancel(); pip_stt_cancel();
    v.wake_mode=true;
    v.wake_training=false;
    v.wake_note=NULL;
    lv_obj_t *o=new_overlay();
    th_text_at(o,th->body,th->text,"По фразе",-1,42);
    th_text_at(o,th->body,th->accent,"«Привет, Пип»",-1,82);
    v.wake_status=th_text_at(o,th->body,th->text,"",-1,126);
    v.wake_text=text_area(o,"",120);
    lv_obj_align(lv_obj_get_parent(v.wake_text),LV_ALIGN_TOP_MID,0,158);
    v.wake_record=th_button_at(o,123,290,220,"Записать фразу",true,wake_record);
    v.wake_arm=th_button_at(o,77,345,147,"Включить",true,wake_arm);
    v.wake_reset=th_button_at(o,242,345,147,"Сброс",false,wake_reset);
    th_button_at(o,160,397,146,"Назад",false,close_overlay);
    tick(NULL);
}
static void wake_training_update(const pip_rec_snapshot_t *in)
{
    if(!v.wake_mode) return;
    if(v.wake_training && in->state==PIP_REC_READY) {
        source(false);
        bool ok=wake_features() && pip_wake_enroll(&wake.model,&wake.sample);
        memset(&wake.sample,0,sizeof wake.sample);
        pip_rec_cancel();
        v.wake_training=false;
        v.wake_note=ok ? (wake.model.count==PIP_WAKE_SAMPLES?"Готово. Включи ожидание":"Образец принят") : "Повтори фразу чётко, без шума";
    } else if(v.wake_training && in->state!=PIP_REC_WAITING && in->state!=PIP_REC_RECORDING) {
        source(false); pip_rec_cancel();
        v.wake_training=false;
        v.wake_note="Не слышу фразу. Попробуй ещё";
    }
    char info[112];
    if(v.wake_training) {
        label(v.wake_status,in->state==PIP_REC_RECORDING?"Записываю…":"Скажи «Привет, Пип»");
        label(v.wake_text,"Произнеси только эту фразу обычным голосом, затем сделай паузу.");
    } else {
        snprintf(info,sizeof info,"Образцы: %u/%u",wake.model.count,PIP_WAKE_SAMPLES);
        label(v.wake_status,info);
        label(v.wake_text,v.wake_note?v.wake_note:wake.model.count==PIP_WAKE_SAMPLES?
            "Включи ожидание на лице Пипа. Распознавание локальное; образцы только в RAM.":
            "Запиши фразу три раза. Не меняй расстояние до микрофона. Аудио не отправляется в сеть.");
    }
    lv_obj_set_state(v.wake_record,LV_STATE_DISABLED,v.wake_training||wake.model.count==PIP_WAKE_SAMPLES);
    lv_obj_set_state(v.wake_arm,LV_STATE_DISABLED,v.wake_training||wake.model.count!=PIP_WAKE_SAMPLES);
    lv_obj_set_state(v.wake_reset,LV_STATE_DISABLED,!v.wake_training&&!wake.model.count);
}
void recorder_ui_wake_tick(void)
{
    uint32_t now=lv_tick_get();
    /* After a hands-free session falls silent or the voice says stop, return to standby.
       Error, physical Stop, Back and tab hide leave it disarmed. */
    if(v.dialog_mode && v.from_wake && v.dialogue.phase==DLG_ENDED &&
       (v.dialogue.reason==DLG_REASON_SILENT || v.dialogue.reason==DLG_REASON_LIMIT || v.wake_voice_stop)) {
        if(!v.returning) { v.returning=true; v.return_since=now; }
        else if((uint32_t)(now-v.return_since)>=2000u) {
            pip_stt_snapshot_t st;
            pip_stt_snapshot(&st);
            if(st.busy) return; /* a cancelled native request may still be unwinding */
            v.from_wake=false;
            wake_home_arm();
            return;
        }
    }
    if(!wake.armed) return;
    if((uint32_t)(now-wake.armed_at)>=PIP_WAKE_IDLE_MS) { recorder_ui_wake_disarm(); return; }
    if(strcmp(shell_where(),"pip")) {
        if(wake.home_entered || (uint32_t)(now-wake.armed_at)>1500u) recorder_ui_wake_disarm();
        return;
    }
    wake.home_entered=true;
    if(!wake.capturing) {
        if(wake.cool && (uint32_t)(now-wake.next_at)<400u) return;
        wake.cool=false;
        if(!pip_rec_start_wake(true)) { recorder_ui_wake_disarm(); return; }
        wake.capturing=true; wake.received=0; wake.last_input=now;
#ifdef __EMSCRIPTEN__
        browser_capture(true);
#endif
        return;
    }
    pip_rec_snapshot_t in;
    pip_rec_snapshot(&in);
    if(in.state==PIP_REC_WAITING || in.state==PIP_REC_RECORDING) {
        if(in.received_ms!=wake.received) { wake.received=in.received_ms; wake.last_input=now; }
#ifdef __EMSCRIPTEN__
        unsigned startup=15000u;
#else
        unsigned startup=3500u;
#endif
        if((uint32_t)(now-wake.last_input)>(wake.received?3000u:startup)) recorder_ui_wake_disarm();
        return;
    }
#ifdef __EMSCRIPTEN__
    browser_capture(false);
#endif
    wake.capturing=false;
    if(in.state!=PIP_REC_READY) { pip_rec_cancel(); recorder_ui_wake_disarm(); return; }
    bool match=wake_features() && pip_wake_matches(&wake.model,&wake.sample);
    memset(&wake.sample,0,sizeof wake.sample);
    pip_rec_cancel();
    if(!match) { wake.cool=true; wake.next_at=lv_tick_get(); return; }
    recorder_ui_wake_disarm();
    pip_wake(); /* a recognised phrase may light the display even if it had dimmed */
    if(shell_open("micrec")) {
        open_dialog(NULL);
        if(v.dialog_mode) {
            v.from_wake=true;
            dialog_toggle(NULL);
        }
    }
}
static void tick(lv_timer_t *t)
{
    (void)t;
    pip_rec_snapshot_t in;
    pip_rec_snapshot(&in);
    bool active = in.state == PIP_REC_WAITING || in.state == PIP_REC_RECORDING;
    if (active) {
        if (in.received_ms != v.received) { v.received = in.received_ms; v.last_input = lv_tick_get(); }
#ifdef __EMSCRIPTEN__
        unsigned startup_timeout = 15000; /* permission prompt */
#else
        unsigned startup_timeout = 3500;
#endif
        if (lv_tick_elaps(v.last_input) > (v.received ? 3000u : startup_timeout)) {
            pip_rec_input_failed();
            pip_rec_snapshot(&in);
            active = false;
        }
    }
    if (!active) source(false);
    const char *status = in.state == PIP_REC_WAITING ? "Скажи фразу" :
        in.state == PIP_REC_RECORDING ? "Записываю…" :
        in.state == PIP_REC_READY ? "Запись готова" :
        in.state == PIP_REC_PLAYING ? "Воспроизведение" :
        in.state == PIP_REC_ERROR ? "Не удалось записать" : "Готов к записи";
    const char *detail = in.state == PIP_REC_WAITING ? "Жду звук · до 8 сек." :
        in.state == PIP_REC_RECORDING ? "Остановлюсь после паузы" :
        in.state == PIP_REC_READY ? "Можно прослушать" :
        in.state == PIP_REC_PLAYING ? "Локальное аудио" :
        "Только в оперативной памяти";
    if (in.state == PIP_REC_ERROR) {
        detail = in.error == PIP_REC_ERR_NO_SPEECH ? "Речь не обнаружена" :
            in.error == PIP_REC_ERR_NO_INPUT ? "Нет доступа или сигнала" :
            in.error == PIP_REC_ERR_MEMORY ? "Недостаточно памяти" : "Неверный формат аудио";
    }
    pip_stt_snapshot_t st;
    pip_stt_snapshot(&st);
    wake_training_update(&in);
    dialog_update(&in, &st);
    if (v.chat_view && v.chat_text) {
        pip_chat_snapshot(&ui_chat);
        const char *msg = ui_chat.state == PIP_STT_DONE ? ui_chat.reply :
            (pip_chat_uses_openai() ? "OpenAI отвечает…" : "DeepSeek отвечает…");
        if (ui_chat.state == PIP_STT_ERROR) {
            msg = chat_error(ui_chat.error);
        } else if (ui_chat.state == PIP_STT_IDLE) msg = "Запрос отменён";
        label(v.chat_text, msg);
        if (ui_chat.state == PIP_STT_DONE && !v.auto_spoken) {
            v.auto_spoken = true;
            if (pip_ai_speak_enabled()) pip_tts_start(pip_ai_voice_volume());
        }
        pip_tts_snapshot_t tts;
        pip_tts_snapshot(&tts);
        bool speaking = tts.state == PIP_TTS_LOADING || tts.state == PIP_TTS_PLAYING;
        const char *voice = tts.state == PIP_TTS_LOADING ? "Максим · синтезирую…" :
            tts.state == PIP_TTS_PLAYING ? "Максим · говорю…" :
            tts.state == PIP_TTS_READY ? "Максим · запись готова" : "Голос: Максим";
        if (tts.state == PIP_TTS_ERROR)
            voice = tts.error == PIP_STT_ERR_REPLY ? "Не удалось получить аудио" :
                tts.error == PIP_STT_ERR_EMPTY ? "Нет текста для озвучки" : stt_error(tts.error);
        label(v.tts_status, voice);
        label(lv_obj_get_child(v.tts_button, 0), speaking ? "Стоп" : tts.state == PIP_TTS_READY ? "Слушать" : "Озвучить");
        /* A cancelled native download may still be unwinding; don't start a second request. */
        lv_obj_set_state(v.tts_button, LV_STATE_DISABLED, ui_chat.state != PIP_STT_DONE || (!speaking && ui_chat.busy));
    }
    if (!active && in.state == PIP_REC_READY) {
        detail = "Распознать → Deepgram";
        if (st.state == PIP_STT_RUNNING) { status = "Распознаю…"; detail = "Отправка в Deepgram"; }
        else if (st.state == PIP_STT_ERROR) { status = "Ошибка API"; detail = stt_error(st.error); }
        else if (st.state == PIP_STT_DONE) {
            status = "Текст получен"; detail = "Открой текст";
            if (!v.result_shown && !v.overlay) show_result(st.transcript);
        }
    }
    label(v.status, status);
    label(v.detail, detail);
    char time[48];
    unsigned ms = in.state == PIP_REC_PLAYING ? in.playback_ms : in.recorded_ms;
    snprintf(time, sizeof time, "%u.%u / %u сек.", ms / 1000, ms / 100 % 10, PIP_REC_MAX_MS / 1000);
    label(v.duration, time);
    unsigned level = in.rms > 6000 ? 100 : in.rms * 100 / 6000;
    lv_bar_set_value(v.meter, active ? (int)level : 0, LV_ANIM_OFF);
    label(lv_obj_get_child(v.record, 0), active ? "Стоп" : "Запись");
    label(lv_obj_get_child(v.play, 0), in.state == PIP_REC_PLAYING ? "Стоп" : "Слушать");
    lv_obj_set_state(v.record, LV_STATE_DISABLED, in.state == PIP_REC_PLAYING || st.busy);
    lv_obj_set_state(v.play, LV_STATE_DISABLED, st.busy || (in.state != PIP_REC_READY && in.state != PIP_REC_PLAYING));
    lv_obj_set_state(v.recognize, LV_STATE_DISABLED, st.busy || in.state != PIP_REC_READY);
    lv_obj_set_state(v.key, LV_STATE_DISABLED, st.busy || active);
    lv_obj_set_state(v.dialog_button, LV_STATE_DISABLED, st.busy || active || in.state == PIP_REC_PLAYING);
    lv_obj_set_state(v.wake_button, LV_STATE_DISABLED, st.busy || active || in.state == PIP_REC_PLAYING);
    label(lv_obj_get_child(v.recognize, 0), st.state == PIP_STT_DONE ? "Текст" : "Распознать");
    label(lv_obj_get_child(v.key, 0), st.key_set ? "Ключ задан" : "API-ключ");
}
void recorder_ui_open(lv_obj_t *screen)
{
    recorder_ui_wake_disarm();
    memset(&v, 0, sizeof v);
    pip_rec_cancel();
    pip_stt_cancel();
    pip_dialog_history_end();
    v.screen = screen;
    th_text_at(screen, th->body, th->text, "Микрофон", -1, 40);
    v.status = th_text_at(screen, th->body, th->text, "", -1, 82);
    v.detail = th_text_at(screen, th->small, th->dim, "", -1, 122);
    lv_obj_set_width(v.detail, 326);
    lv_obj_set_style_text_align(v.detail, LV_TEXT_ALIGN_CENTER, 0);
    v.meter = lv_bar_create(screen);
    lv_obj_set_size(v.meter, 302, 18);
    lv_obj_align(v.meter, LV_ALIGN_TOP_MID, 0, 174);
    lv_bar_set_range(v.meter, 0, 100);
    lv_obj_set_style_bg_color(v.meter, lv_color_hex(th->panel), LV_PART_MAIN);
    lv_obj_set_style_bg_color(v.meter, lv_color_hex(th->accent), LV_PART_INDICATOR);
    v.duration = th_text_at(screen, th->body, th->text, "", -1, 207);
    v.record = th_button_at(screen, 77, 239, 147, "Запись", true, record);
    v.play = th_button_at(screen, 242, 239, 147, "Слушать", false, play);
    v.recognize = th_button_at(screen, 77, 292, 147, "Распознать", true, recognize);
    v.key = th_button_at(screen, 242, 292, 147, "API-ключ", false, open_key);
    v.dialog_button = th_button_at(screen, 77, 345, 147, "Диалог", true, open_dialog);
    v.wake_button = th_button_at(screen, 242, 345, 147, "По фразе", false, open_wake);
    th_button_at(screen, 160, 397, 146, "Назад", false, back);
    tick(NULL);
    v.timer = lv_timer_create(tick, 100, NULL);
}
void recorder_ui_close(void)
{
    if (v.timer) lv_timer_delete(v.timer);
    source(false);
    pip_rec_cancel(); /* no recording survives leaving the screen */
    pip_stt_cancel();
    pip_dialog_history_end();
    close_overlay(NULL);
    memset(&v, 0, sizeof v);
    memset(&ui_chat, 0, sizeof ui_chat);
}
bool recorder_ui_button(int id)
{
    if (v.overlay) {
        if (id == PIP_BTN_BOOT) { close_overlay(NULL); return true; }
        if (id == PIP_BTN_PWR) { if (v.dialog_mode) dialog_toggle(NULL); else if (v.wake_mode) { if(v.wake_training) { source(false); pip_rec_cancel(); v.wake_training=false; v.wake_note="Запись отменена"; tick(NULL); } else if(wake.model.count==PIP_WAKE_SAMPLES) wake_arm(NULL); else wake_record(NULL); } else if (v.input) save_key(NULL); else close_overlay(NULL); return true; }
    }
    if (id == PIP_BTN_PWR) { record(NULL); return true; }
    return false;
}
