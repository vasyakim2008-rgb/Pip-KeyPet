/* Fake-backend contract: run the desktop target wifi_test to test without hardware. */
#include "wifi_service.h"
#include "lvgl.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static uint32_t now;
static uint32_t clock_ms(void) { return now; }
int main(void)
{
    lv_init();
    lv_tick_set_cb(clock_ms);
    pip_wifi_init();
    pip_wifi_snapshot_t s;
    pip_wifi_snapshot(&s);
    assert(s.simulated && !s.enabled && s.state == PIP_WIFI_OFF);
    assert(!pip_wifi_scan());
    assert(pip_wifi_enable(true));
    pip_wifi_snapshot(&s);
    assert(s.scanning);
    now += 900;
    pip_wifi_snapshot(&s);
    assert(s.enabled && !s.scanning && s.count == 4);
    assert(!pip_wifi_connect("Pip Demo", "short", PIP_WIFI_PERSONAL));
    assert(!pip_wifi_connect("Office EAP", "password", PIP_WIFI_UNSUPPORTED));
    assert(pip_wifi_connect("Pip Demo", "wrongpass", PIP_WIFI_PERSONAL));
    pip_wifi_snapshot(&s);
    assert(s.state == PIP_WIFI_CONNECTING && !s.saved);
    now += 1200;
    pip_wifi_snapshot(&s);
    assert(s.state == PIP_WIFI_ERROR && !s.saved && !s.ip[0]);
    assert(!strcmp(s.error, "Неверный пароль"));
    assert(pip_wifi_connect("Pip Demo", "testpass", PIP_WIFI_PERSONAL));
    pip_wifi_snapshot(&s);
    assert(s.state == PIP_WIFI_CONNECTING && !s.saved);
    now += 1200;
    pip_wifi_snapshot(&s);
    assert(s.state == PIP_WIFI_CONNECTED && s.saved && !strcmp(s.ip, "192.0.2.10"));
    /* A rejected attempt must not replace the last successful saved AP. */
    assert(pip_wifi_connect("Home 2.4G", "badpassword", PIP_WIFI_PERSONAL));
    now += 1200;
    pip_wifi_snapshot(&s);
    assert(s.state == PIP_WIFI_ERROR && s.saved && !s.ip[0]);
    assert(!strcmp(s.error, "Неверный пароль"));
    assert(pip_wifi_enable(false));
    pip_wifi_snapshot(&s);
    assert(s.state == PIP_WIFI_OFF && s.saved && !s.ip[0]);
    assert(pip_wifi_enable(true));
    now += 1200;
    pip_wifi_snapshot(&s);
    assert(s.state == PIP_WIFI_CONNECTED && !strcmp(s.ssid, "Pip Demo"));
    assert(pip_wifi_forget());
    pip_wifi_snapshot(&s);
    assert(!s.saved && s.state == PIP_WIFI_IDLE && !s.ip[0]);
    assert(pip_wifi_scan());
    now += 900;
    pip_wifi_snapshot(&s);
    assert(s.count == 4);
    assert(pip_wifi_connect("Home 2.4G", "testpass", PIP_WIFI_PERSONAL));
    now += 1200;
    pip_wifi_snapshot(&s);
    assert(s.state == PIP_WIFI_CONNECTED && !strcmp(s.ssid, "Home 2.4G"));
    assert(pip_wifi_connect("Guest Demo", "", PIP_WIFI_OPEN));
    now += 1200;
    pip_wifi_snapshot(&s);
    assert(s.state == PIP_WIFI_CONNECTED && !strcmp(s.ssid, "Guest Demo"));
    puts("Wi-Fi simulator contract passed");
    return 0;
}
