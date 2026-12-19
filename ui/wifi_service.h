/* Shared UI/backend contract. Only the device backend talks to the radio. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#define PIP_WIFI_MAX_APS 16
#define PIP_WIFI_SSID 33
#define PIP_WIFI_PASSWORD 65
typedef enum {
    PIP_WIFI_OFF, PIP_WIFI_IDLE, PIP_WIFI_CONNECTING, PIP_WIFI_CONNECTED, PIP_WIFI_ERROR
} pip_wifi_state_t;
typedef enum { PIP_WIFI_OPEN, PIP_WIFI_PERSONAL, PIP_WIFI_UNSUPPORTED } pip_wifi_security_t;

typedef struct {
    char ssid[PIP_WIFI_SSID];
    int8_t rssi;
    pip_wifi_security_t security;
} pip_wifi_ap_t;
typedef struct {
    bool enabled, scanning, simulated, saved;
    pip_wifi_state_t state;
    unsigned scan_revision;
    int count, rssi;
    char ssid[PIP_WIFI_SSID], ip[16], error[80];
    pip_wifi_ap_t aps[PIP_WIFI_MAX_APS];
} pip_wifi_snapshot_t;

void pip_wifi_init(void);
void pip_wifi_snapshot(pip_wifi_snapshot_t *out);
bool pip_wifi_enable(bool enabled);
bool pip_wifi_scan(void);
bool pip_wifi_connect(const char *ssid, const char *password, pip_wifi_security_t security);
bool pip_wifi_forget(void);

/* WPA personal accepts an 8–63 byte ASCII passphrase or a 64-digit hex PSK. */
static inline bool pip_wifi_credentials_valid(const char *ssid, const char *password, pip_wifi_security_t security)
{
    size_t s = 0, n = 0;
    if (!ssid || !password) return false;
    while (s < 33 && ssid[s]) s++;
    if (!s || s > 32) return false;
    while (n < 65 && password[n]) n++;
    if (security == PIP_WIFI_OPEN) return n == 0;
    if (security != PIP_WIFI_PERSONAL || n < 8 || n > 64) return false;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)password[i];
        if (n == 64) {
            if (!( (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) return false;
        } else if (c < 32 || c > 126) return false;
    }
    return true;
}
