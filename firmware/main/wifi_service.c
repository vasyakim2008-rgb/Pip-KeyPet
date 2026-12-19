/* ESP32-S3 station service. The UI only queues commands and takes snapshots.
   One worker owns all Wi-Fi operations, NVS writes and reconnection policy. */
#include "wifi_service.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "esp_timer.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include <stdio.h>
#include <string.h>

#define CONNECT_TIMEOUT_US (20LL * 1000000)
#define RETRY_DELAY_US (15LL * 1000000)

typedef struct {
    char ssid[PIP_WIFI_SSID], password[PIP_WIFI_PASSWORD];
    pip_wifi_security_t security;
} credentials_t;
typedef enum { CMD_ON, CMD_OFF, CMD_SCAN, CMD_CONNECT, CMD_FORGET } command_type_t;
typedef struct { command_type_t type; credentials_t creds; } command_t;

static QueueHandle_t commands;
static SemaphoreHandle_t snapshot_lock;
static pip_wifi_snapshot_t snapshot = {.state = PIP_WIFI_OFF};
static pip_wifi_snapshot_t s;
static credentials_t saved, active;
static bool initialized, started, wanted, retry;
static int64_t deadline, retry_at;
static esp_netif_t *netif;
static bool got_ip;
static portMUX_TYPE event_lock = portMUX_INITIALIZER_UNLOCKED;

static void wipe(void *ptr, size_t n)
{
    volatile unsigned char *p = ptr;
    while (n--) *p++ = 0;
}
static void publish(void)
{
    xSemaphoreTake(snapshot_lock, portMAX_DELAY);
    snapshot = s;
    xSemaphoreGive(snapshot_lock);
}
void pip_wifi_snapshot(pip_wifi_snapshot_t *out)
{
    if (snapshot_lock) xSemaphoreTake(snapshot_lock, portMAX_DELAY);
    *out = snapshot;
    if (snapshot_lock) xSemaphoreGive(snapshot_lock);
}
static void ip_ready(bool value)
{
    portENTER_CRITICAL(&event_lock);
    got_ip = value;
    portEXIT_CRITICAL(&event_lock);
}
static bool ip_is_ready(void)
{
    portENTER_CRITICAL(&event_lock);
    bool value = got_ip;
    portEXIT_CRITICAL(&event_lock);
    return value;
}
static void wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *event = data;
        if (event->esp_netif == netif) ip_ready(true);
    } else if ((base == WIFI_EVENT && (id == WIFI_EVENT_STA_DISCONNECTED || id == WIFI_EVENT_STA_STOP)) ||
               (base == IP_EVENT && id == IP_EVENT_STA_LOST_IP)) ip_ready(false);
}
static void report(const char *error)
{
    s.state = PIP_WIFI_ERROR;
    s.ip[0] = 0;
    snprintf(s.error, sizeof s.error, "%s", error);
    publish();
}
static bool save_enabled(bool enabled)
{
    nvs_handle_t h;
    if (nvs_open("pipwifi", NVS_READWRITE, &h) != ESP_OK) return false;
    bool ok = nvs_set_u8(h, "enabled", enabled) == ESP_OK && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    return ok;
}
static bool save_network(const credentials_t *creds)
{
    nvs_handle_t h;
    if (nvs_open("pipwifi", NVS_READWRITE, &h) != ESP_OK) return false;
    esp_err_t err;
    if (creds) err = nvs_set_blob(h, "network", creds, sizeof *creds);
    else {
        err = nvs_erase_key(h, "network");
        if (err == ESP_ERR_NVS_NOT_FOUND) err = ESP_OK;
    }
    bool ok = err == ESP_OK && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    return ok;
}
static void load_network(void)
{
    nvs_handle_t h;
    if (nvs_open("pipwifi", NVS_READONLY, &h) != ESP_OK) return;
    uint8_t enabled = 0;
    if (nvs_get_u8(h, "enabled", &enabled) == ESP_OK) wanted = enabled != 0;
    size_t n = sizeof saved;
    if (nvs_get_blob(h, "network", &saved, &n) == ESP_OK && n == sizeof saved &&
        saved.ssid[PIP_WIFI_SSID-1] == 0 && saved.password[PIP_WIFI_PASSWORD-1] == 0 &&
        pip_wifi_credentials_valid(saved.ssid, saved.password, saved.security)) s.saved = true;
    else wipe(&saved, sizeof saved);
    nvs_close(h);
}
static bool radio_start(void)
{
    if (started) return true;
    if (!initialized) {
        esp_err_t err = esp_netif_init();
        if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) return false;
        err = esp_event_loop_create_default();
        if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) return false;
        if (!netif) netif = esp_netif_create_default_wifi_sta();
        if (!netif) return false;
        wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
        if (esp_wifi_init(&init) != ESP_OK) return false;
        if (esp_wifi_set_storage(WIFI_STORAGE_RAM) != ESP_OK ||
            esp_wifi_set_mode(WIFI_MODE_STA) != ESP_OK) {
            esp_wifi_deinit();
            return false;
        }
        if (esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event, NULL) != ESP_OK) {
            esp_wifi_deinit();
            return false;
        }
        if (esp_event_handler_register(IP_EVENT, ESP_EVENT_ANY_ID, wifi_event, NULL) != ESP_OK) {
            esp_event_handler_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event);
            esp_wifi_deinit();
            return false;
        }
        initialized = true;
    }
    if (esp_wifi_start() != ESP_OK) return false;
    started = true;
    (void)esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
    return true;
}
static void radio_stop(void)
{
    if (started) {
        (void)esp_wifi_disconnect();
        (void)esp_wifi_stop();
        started = false;
    }
    ip_ready(false);
    s.ip[0] = 0;
    s.rssi = 0;
}
static void scan_networks(void)
{
    if (!wanted || !started || s.state == PIP_WIFI_CONNECTING) return;
    s.scanning = true;
    s.error[0] = 0;
    s.count = 0;
    s.scan_revision++;
    publish();
    /* The blocking scan runs only here, never in the LVGL task. */
    esp_err_t err = esp_wifi_scan_start(NULL, true);
    static wifi_ap_record_t records[PIP_WIFI_MAX_APS];
    uint16_t n = PIP_WIFI_MAX_APS;
    if (err == ESP_OK) err = esp_wifi_scan_get_ap_records(&n, records);
    if (err == ESP_OK) {
        for (int i = 0; i < n; ++i) {
            wifi_ap_record_t *r = &records[i];
            if (!r->ssid[0]) continue;
            pip_wifi_security_t security = PIP_WIFI_UNSUPPORTED;
            switch (r->authmode) {
                case WIFI_AUTH_OPEN: security = PIP_WIFI_OPEN; break;
                case WIFI_AUTH_WPA_PSK:
                case WIFI_AUTH_WPA2_PSK:
                case WIFI_AUTH_WPA_WPA2_PSK:
                case WIFI_AUTH_WPA3_PSK:
                case WIFI_AUTH_WPA2_WPA3_PSK: security = PIP_WIFI_PERSONAL; break;
                default: break;
            }
            char ssid[PIP_WIFI_SSID] = {0};
            memcpy(ssid, r->ssid, PIP_WIFI_SSID - 1);
            bool duplicate = false;
            for (int j = 0; j < s.count; ++j)
                if (s.aps[j].security == security && !strcmp(s.aps[j].ssid, ssid)) duplicate = true;
            if (duplicate) continue;
            pip_wifi_ap_t *ap = &s.aps[s.count++];
            memcpy(ap->ssid, ssid, sizeof ssid);
            ap->security = security;
            ap->rssi = r->rssi;
        }
    } else {
        (void)esp_wifi_clear_ap_list();
        snprintf(s.error, sizeof s.error, "Не удалось выполнить поиск");
    }
    s.scanning = false;
    s.scan_revision++;
    publish();
}
static void schedule_retry(void)
{
    retry_at = retry ? esp_timer_get_time() + RETRY_DELAY_US : 0;
}
static void connect_network(const credentials_t *creds, bool automatic)
{
    active = *creds;
    retry = automatic;
    retry_at = 0;
    radio_stop(); /* clear previous association/IP before switching network */
    s.state = PIP_WIFI_CONNECTING;
    s.error[0] = 0;
    memcpy(s.ssid, active.ssid, sizeof s.ssid);
    publish();
    if (!wanted || !radio_start()) {
        report("Не удалось запустить Wi-Fi");
        schedule_retry();
        return;
    }
    wifi_config_t config = {0};
    memcpy(config.sta.ssid, active.ssid, strlen(active.ssid));
    memcpy(config.sta.password, active.password, strlen(active.password));
    config.sta.threshold.authmode = active.security == PIP_WIFI_OPEN ? WIFI_AUTH_OPEN : WIFI_AUTH_WPA_PSK;
    config.sta.pmf_cfg.capable = true;
    esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &config);
    wipe(&config, sizeof config);
    if (err == ESP_OK) err = esp_wifi_connect();
    if (err != ESP_OK) {
        report("Не удалось подключиться");
        schedule_retry();
        return;
    }
    deadline = esp_timer_get_time() + CONNECT_TIMEOUT_US;
}
static void enable_radio(void)
{
    wanted = true;
    s.enabled = true;
    s.state = PIP_WIFI_IDLE;
    s.error[0] = 0;
    publish();
    if (!radio_start()) {
        report("Не удалось запустить Wi-Fi");
        return;
    }
    if (s.saved) connect_network(&saved, true);
    else scan_networks();
}
static void handle_command(command_t *command)
{
   -switch (command->type) {
    case CMD_ON:
        if (!wanted || !started) { enable_radio(); (void)save_enabled(true); }
        break;
    case CMD_OFF:
        wanted = retry = false;
        retry_at = 0;
        radio_stop();
        wipe(&active, sizeof active);
        s.enabled = s.scanning = false;
        s.state = PIP_WIFI_OFF;
        s.count = 0;
        s.scan_revision++;
        s.ssid[0] = s.error[0] = 0;
        if (!save_enabled(false)) snprintf(s.error, sizeof s.error, "Не сохранено состояние Wi-Fi");
        publish();
        break;
    case CMD_SCAN:
        if (wanted && !started) {
            if (!radio_start()) { report("Не удалось запустить Wi-Fi"); break; }
            s.state = PIP_WIFI_IDLE;
        }
        scan_networks();
        break;
    case CMD_CONNECT:
        if (wanted && pip_wifi_credentials_valid(command->creds.ssid, command->creds.password, command->creds.security))
            connect_network(&command->creds, false);
        break;
    case CMD_FORGET:
        retry = false;
        retry_at = 0;
        radio_stop();
        wipe(&active, sizeof active);
        if (!save_network(NULL)) {
            report("Не удалось удалить сохраненную сеть");
            break;
        }
        wipe(&saved, sizeof saved);
        s.saved = false;
        s.ssid[0] = s.error[0] = 0;
        s.state = wanted ? PIP_WIFI_IDLE : PIP_WIFI_OFF;
        publish();
        if (wanted && radio_start()) scan_networks();
        else if (wanted) report("Не удалось запустить Wi-Fi");
        break;
    }
}
static void monitor(void)
{
    if (!wanted) return;
    int64_t now = esp_timer_get_time();
    if (s.state == PIP_WIFI_CONNECTING || s.state == PIP_WIFI_CONNECTED) {
        wifi_ap_record_t ap;
        esp_netif_ip_info_t ip;
        bool linked = started && ip_is_ready() && esp_wifi_sta_get_ap_info(&ap) == ESP_OK &&
            !strncmp((const char *)ap.ssid, active.ssid, 32) &&
            esp_netif_get_ip_info(netif, &ip) == ESP_OK && ip.ip.addr != 0;
        if (linked) {
            if (s.state != PIP_WIFI_CONNECTED) {
                bool same = s.saved && !strcmp(saved.ssid, active.ssid) &&
                    !strcmp(saved.password, active.password) && saved.security == active.security;
                if (same || save_network(&active)) {
                    saved = active;
                    s.saved = true;
                } else snprintf(s.error, sizeof s.error, "Пароль не сохранен");
                retry = true;
                s.state = PIP_WIFI_CONNECTED;
            }
            snprintf(s.ip, sizeof s.ip, IPSTR, IP2STR(&ip.ip));
            s.rssi = ap.rssi;
            publish();
        } else if (s.state == PIP_WIFI_CONNECTED || now >= deadline) {
            radio_stop();
            report(s.state == PIP_WIFI_CONNECTED ? "Связь потеряна" : "Нет связи. Проверь пароль");
            schedule_retry();
        }
    }
    if (retry_at && now >= retry_at) connect_network(&active, true);
}
static void worker(void *arg)
{
    (void)arg;
    load_network();
    publish();
    if (wanted) enable_radio();
    for (;;) {
        command_t command = {0};
        if (xQueueReceive(commands, &command, pdMS_TO_TICKS(350)) == pdTRUE) handle_command(&command);
        wipe(&command, sizeof command);
        monitor();
    }
}
void pip_wifi_init(void)
{
    if (commands) return;
    snapshot_lock = xSemaphoreCreateMutex();
    if (!snapshot_lock) return;
    commands = xQueueCreate(4, sizeof(command_t));
    if (!commands || xTaskCreate(worker, "pipwifi", 5120, NULL, 4, NULL) != pdPASS) {
        if (commands) vQueueDelete(commands);
        commands = NULL;
        snapshot.state = PIP_WIFI_ERROR;
        snprintf(snapshot.error, sizeof snapshot.error, "Мало памяти для Wi-Fi");
    }
}
static bool post(command_type_t type)
{
    command_t command = {.type = type};
    return commands && xQueueSend(commands, &command, 0) == pdTRUE;
}
bool pip_wifi_enable(bool enabled) { return post(enabled ? CMD_ON : CMD_OFF); }
bool pip_wifi_scan(void) { return post(CMD_SCAN); }
bool pip_wifi_forget(void) { return post(CMD_FORGET); }
bool pip_wifi_connect(const char *ssid, const char *password, pip_wifi_security_t security)
{
    if (!commands || !pip_wifi_credentials_valid(ssid, password, security)) return false;
    command_t command = {.type = CMD_CONNECT};
    strcpy(command.creds.ssid, ssid);
    strcpy(command.creds.password, password);
    command.creds.security = security;
    bool ok = xQueueSend(commands, &command, 0) == pdTRUE;
    wipe(&command, sizeof command);
    return ok;
}
