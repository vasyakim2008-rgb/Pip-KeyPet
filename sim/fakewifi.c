/* Deliberately fake APs, not the host's network. No passwords are retained. */
#include "wifi_service.h"
#include "lvgl.h"
#include <string.h>
static pip_wifi_snapshot_t s = {.simulated = true, .state = PIP_WIFI_OFF};
static const pip_wifi_ap_t demo[] = {
    {"Pip Demo", -42, PIP_WIFI_PERSONAL},
    {"Home 2.4G", -57, PIP_WIFI_PERSONAL},
    {"Guest Demo", -68, PIP_WIFI_OPEN},
    {"Office EAP", -77, PIP_WIFI_UNSUPPORTED}
};
static uint32_t scan_at, connect_at;
/* Only a result flag is retained, never the entered password. */
static const char *connection_error;
static char saved_ssid[PIP_WIFI_SSID];

void pip_wifi_init(void) {}
static void update(void)
{
    if (s.scanning && lv_tick_elaps(scan_at) >= 800) {
        memcpy(s.aps, demo, sizeof demo);
        s.count = sizeof demo / sizeof demo[0];
        s.scanning = false;
        s.scan_revision++;
    }
    if (s.state == PIP_WIFI_CONNECTING && lv_tick_elaps(connect_at) >= 1000) {
        if (connection_error) {
            s.state = PIP_WIFI_ERROR;
            s.ip[0] = 0;
            s.rssi = 0;
            strcpy(s.error, connection_error);
            connection_error = NULL;
            return;
        }
        s.state = PIP_WIFI_CONNECTED;
        s.saved = true;
        strcpy(saved_ssid, s.ssid);
        strcpy(s.ip, "192.0.2.10"); /* documentation-only address */
        s.rssi = -42;
        for (int i = 0; i < s.count; ++i)
            if (!strcmp(s.ssid, s.aps[i].ssid)) s.rssi = s.aps[i].rssi;
    }
}
void pip_wifi_snapshot(pip_wifi_snapshot_t *out) { update(); *out = s; }
bool pip_wifi_scan(void)
{
    if (!s.enabled || s.scanning || s.state == PIP_WIFI_CONNECTING) return false;
    s.scanning = true;
    s.count = 0;
    s.scan_revision++;
    scan_at = lv_tick_get();
    return true;
}
bool pip_wifi_enable(bool enabled)
{
    if (enabled == s.enabled) return true;
    s.enabled = enabled;
    s.scanning = false;
    s.count = 0;
    s.scan_revision++;
    s.ssid[0] = s.ip[0] = s.error[0] = 0;
    connection_error = NULL;
    s.rssi = 0;
    s.state = enabled ? PIP_WIFI_IDLE : PIP_WIFI_OFF;
    if (enabled && s.saved) {
        strcpy(s.ssid, saved_ssid);
        s.state = PIP_WIFI_CONNECTING;
        connect_at = lv_tick_get();
    } else if (enabled) pip_wifi_scan();
    return true;
}
bool pip_wifi_connect(const char *ssid, const char *password, pip_wifi_security_t security)
{
    if (!s.enabled || s.scanning || s.state == PIP_WIFI_CONNECTING ||
        !pip_wifi_credentials_valid(ssid, password, security)) return false;
    /* A real connection attempt is asynchronous; use a fixed demo password
       to exercise both the successful and rejected authentication paths. */
    connection_error = "Сеть недоступна";
    for (size_t i = 0; i < sizeof demo / sizeof demo[0]; ++i) {
        if (strcmp(demo[i].ssid, ssid) || demo[i].security != security) continue;
        connection_error = security == PIP_WIFI_PERSONAL && strcmp(password, "testpass")
            ? "Неверный пароль" : NULL;
        break;
    }
    strcpy(s.ssid, ssid);
    s.ip[0] = s.error[0] = 0;
    s.rssi = 0;
    s.state = PIP_WIFI_CONNECTING;
    connect_at = lv_tick_get();
    return true;
}
bool pip_wifi_forget(void)
{
    s.saved = false;
    connection_error = NULL;
    s.rssi = 0;
    saved_ssid[0] = s.ssid[0] = s.ip[0] = s.error[0] = 0;
    s.state = s.enabled ? PIP_WIFI_IDLE : PIP_WIFI_OFF;
    return true;
}
