#include "wifi_ui.h"
#include "wifi_service.h"
#include "theme.h"
#include "pip.h"
#include "shell.h"
#include <stdio.h>
#include <string.h>

static struct {
    lv_obj_t *scr, *status, *detail, *list, *toggle, *scan, *forget;
    lv_obj_t *editor, *password, *hint;
    lv_timer_t *timer;
    pip_wifi_snapshot_t shown;
    pip_wifi_ap_t selected;
    unsigned revision;
    bool first;
} w;

static void tick(lv_timer_t *t);
static void editor_close(void)
{
    if (!w.editor) return;
    if (w.password) lv_textarea_set_text(w.password, "");
    lv_obj_delete(w.editor);
    w.editor = w.password = w.hint = NULL;
}
static void cancel(lv_event_t *e) { (void)e; editor_close(); }
static void submit(lv_event_t *e)
{
    (void)e;
    if (!w.password) return;
    const char *password = lv_textarea_get_text(w.password);
    if (!pip_wifi_credentials_valid(w.selected.ssid, password, w.selected.security)) {
        lv_label_set_text(w.hint, "8–63 символа или 64 HEX");
        return;
    }
    if (pip_wifi_connect(w.selected.ssid, password, w.selected.security)) {
        editor_close();
        tick(NULL);
    } else lv_label_set_text(w.hint, "Сеть занята. Повтори.");
}
static void keyboard_event(lv_event_t *e)
{
    if (lv_event_get_code(e) == LV_EVENT_READY) submit(e);
    else cancel(e);
}
static void open_password(void)
{
    w.editor = lv_obj_create(w.scr);
    lv_obj_remove_style_all(w.editor);
    lv_obj_set_size(w.editor, 466, 466);
    lv_obj_set_style_bg_color(w.editor, lv_color_hex(th->bg), 0);
    lv_obj_set_style_bg_opa(w.editor, LV_OPA_COVER, 0);
    lv_obj_remove_flag(w.editor, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *name = th_text_at(w.editor, th->body, th->text, w.selected.ssid, -1, 44);
    lv_label_set_text(name, w.selected.ssid);
    lv_obj_set_width(name, 310);
    lv_label_set_long_mode(name, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_align(name, LV_TEXT_ALIGN_CENTER, 0);
    w.password = lv_textarea_create(w.editor);
    lv_obj_set_size(w.password, 310, 52);
    lv_obj_align(w.password, LV_ALIGN_TOP_MID, 0, 94);
    lv_obj_set_style_text_font(w.password, th->small, 0);
    lv_textarea_set_one_line(w.password, true);
    lv_textarea_set_max_length(w.password, 64);
    lv_textarea_set_password_mode(w.password, true);
    lv_textarea_set_password_show_time(w.password, 0);
    lv_textarea_set_placeholder_text(w.password, "Пароль Wi-Fi");
    w.hint = th_text_at(w.editor, th->small, th->dim, w.shown.simulated ? "Введи тестовый пароль" : "Пароль сети", -1, 151);
    lv_obj_t *kb = lv_keyboard_create(w.editor);
    lv_obj_set_size(kb, 354, 164);
    lv_obj_align(kb, LV_ALIGN_TOP_MID, 0, 181);
    lv_keyboard_set_textarea(kb, w.password);
    lv_obj_add_event_cb(kb, keyboard_event, LV_EVENT_READY, NULL);
    lv_obj_add_event_cb(kb, keyboard_event, LV_EVENT_CANCEL, NULL);
    th_button_at(w.editor, 92, 361, 136, "Войти", true, submit);
    th_button_at(w.editor, 238, 361, 136, "Отмена", false, cancel);
}
static void select_ap(lv_event_t *e)
{
    intptr_t i = (intptr_t)lv_event_get_user_data(e);
    if (w.editor || i < 0 || i >= w.shown.count || w.shown.scanning || w.shown.state == PIP_WIFI_CONNECTING) return;
    w.selected = w.shown.aps[i];
    if (w.selected.security == PIP_WIFI_OPEN) {
        if (pip_wifi_connect(w.selected.ssid, "", PIP_WIFI_OPEN)) tick(NULL);
    } else if (w.selected.security == PIP_WIFI_PERSONAL) open_password();
}
static void toggle(lv_event_t *e) { (void)e; pip_wifi_enable(!w.shown.enabled); tick(NULL); }
static void scan(lv_event_t *e) { (void)e; pip_wifi_scan(); tick(NULL); }
static void forget(lv_event_t *e) { (void)e; pip_wifi_forget(); tick(NULL); }
static void back(lv_event_t *e) { (void)e; shell_button(PIP_BTN_BOOT); }

static void rebuild(void)
{
    lv_obj_clean(w.list);
    if (!w.shown.enabled || w.shown.scanning || !w.shown.count) {
        th_text(w.list, th->small, th->dim,
            !w.shown.enabled ? "Включи Wi-Fi" : w.shown.scanning ? "Ищу сети 2,4 ГГц…" : "Нет сетей. Нажми «Поиск».");
        return;
    }
    for (int i = 0; i < w.shown.count; ++i) {
        const pip_wifi_ap_t *ap = &w.shown.aps[i];
        lv_obj_t *b = lv_button_create(w.list);
        lv_obj_set_size(b, lv_pct(100), 66);
        lv_obj_set_style_bg_color(b, lv_color_hex(th->panel), 0);
        lv_obj_set_style_radius(b, th->radius == LV_RADIUS_CIRCLE ? 20 : th->radius, 0);
        lv_obj_set_style_shadow_width(b, 0, 0);
        lv_obj_set_style_pad_all(b, 6, 0);
        lv_obj_t *name = th_text(b, th->small, th->text, ap->ssid);
        lv_label_set_text(name, ap->ssid); /* SSIDs are case-sensitive, even in uppercase themes */
        lv_obj_set_style_text_align(name, LV_TEXT_ALIGN_LEFT, 0);
        lv_obj_set_width(name, 298);
        lv_label_set_long_mode(name, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_align(name, LV_ALIGN_TOP_LEFT, 4, 0);
        char info[80];
        snprintf(info, sizeof info, "%d dBm  ·  %s", ap->rssi,
            ap->security == PIP_WIFI_OPEN ? "Открытая" :
            ap->security == PIP_WIFI_PERSONAL ? "С паролем" : "Не поддерж.");
        lv_obj_t *label = th_text(b, th->small, th->dim, info);
        lv_obj_align(label, LV_ALIGN_BOTTOM_LEFT, 4, 0);
        lv_obj_add_event_cb(b, select_ap, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        if (ap->security == PIP_WIFI_UNSUPPORTED) lv_obj_add_state(b, LV_STATE_DISABLED);
    }
}
static void set_label(lv_obj_t *label, const char *text)
{
    if (strcmp(lv_label_get_text(label), text)) lv_label_set_text(label, text);
}
static void tick(lv_timer_t *t)
{
    (void)t;
    pip_wifi_snapshot_t next;
    pip_wifi_snapshot(&next);
    bool changed = w.first || w.revision != next.scan_revision || next.enabled != w.shown.enabled;
    w.shown = next;
    w.first = false;
    w.revision = next.scan_revision;
    char line[136];
    const char *status = next.state == PIP_WIFI_OFF ? "Wi-Fi выключен" :
        next.state == PIP_WIFI_CONNECTING ? "Подключаюсь…" :
        next.state == PIP_WIFI_CONNECTED ? "Подключено" :
        next.state == PIP_WIFI_ERROR ? "Ошибка сети" : "Не подключено";
    set_label(w.status, status);
    lv_obj_set_style_text_color(w.status, lv_color_hex(next.state == PIP_WIFI_CONNECTED ? th->good : th->text), 0);
    if (next.state == PIP_WIFI_CONNECTED && next.error[0])
        snprintf(line, sizeof line, "%s\n%s", next.ssid, next.error);
    else if (next.state == PIP_WIFI_CONNECTED)
        snprintf(line, sizeof line, "%s\n%s  ·  %d dBm", next.ssid, next.ip, next.rssi);
    else if (next.error[0]) snprintf(line, sizeof line, "%s", next.error);
    else if (next.state == PIP_WIFI_CONNECTING) snprintf(line, sizeof line, "%s", next.ssid);
    else snprintf(line, sizeof line, "%s", next.simulated ? "Симуляция · тестовые сети" : "2,4 ГГц");
    set_label(w.detail, line);
    set_label(lv_obj_get_child(w.toggle, 0), next.enabled ? "Выкл." : "Вкл.");
    lv_obj_set_state(w.scan, LV_STATE_DISABLED, !next.enabled || next.scanning || next.state == PIP_WIFI_CONNECTING);
    lv_obj_set_state(w.forget, LV_STATE_DISABLED, !next.saved && next.state != PIP_WIFI_CONNECTING && next.state != PIP_WIFI_CONNECTED);
    if (changed) rebuild();
    lv_obj_set_state(w.list, LV_STATE_DISABLED, next.scanning || next.state == PIP_WIFI_CONNECTING);
}
void wifi_ui_open(lv_obj_t *screen)
{
    memset(&w, 0, sizeof w);
    w.scr = screen;
    w.first = true;
    pip_wifi_snapshot(&w.shown);
    th_text_at(screen, th->body, th->text, w.shown.simulated ? "Wi-Fi · DEMO" : "Wi-Fi", -1, 42);
    w.status = th_text_at(screen, th->body, th->text, "", -1, 83);
    w.detail = th_text_at(screen, th->small, th->dim, "", -1, 119);
    lv_obj_set_width(w.detail, 326);
    lv_obj_set_style_text_align(w.detail, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_height(w.detail, 65);
    lv_label_set_long_mode(w.detail, LV_LABEL_LONG_MODE_DOTS);
    w.toggle = th_button_at(screen, 61, 190, 108, "Вкл.", true, toggle);
    w.scan = th_button_at(screen, 179, 190, 108, "Поиск", false, scan);
    w.forget = th_button_at(screen, 297, 190, 108, "Забыть", false, forget);
    w.list = lv_obj_create(screen);
    lv_obj_remove_style_all(w.list);
    lv_obj_set_size(w.list, 338, 132);
    lv_obj_align(w.list, LV_ALIGN_TOP_MID, 0, 245);
    lv_obj_set_style_pad_all(w.list, 4, 0);
    lv_obj_set_style_pad_row(w.list, 7, 0);
    lv_obj_set_flex_flow(w.list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(w.list, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scroll_dir(w.list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(w.list, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_remove_flag(w.list, LV_OBJ_FLAG_SCROLL_ELASTIC);
    th_button_at(screen, 168, 383, 130, "Назад", false, back);
    tick(NULL);
    w.timer = lv_timer_create(tick, 250, NULL);
}
void wifi_ui_close(void)
{
    if (w.timer) lv_timer_delete(w.timer);
    if (w.password) lv_textarea_set_text(w.password, "");
    memset(&w, 0, sizeof w);
}
bool wifi_ui_button(int id)
{
    if (!w.editor) return false;
    if (id == PIP_BTN_BOOT) editor_close();
    else if (id == PIP_BTN_PWR) submit(NULL);
    return true;
}
