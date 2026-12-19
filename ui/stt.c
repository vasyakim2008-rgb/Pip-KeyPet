/* Deepgram and DeepSeek: explicit requests, separate credentials, one HTTPS worker. */
#include "stt.h"
#include "recorder.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#ifdef ESP_PLATFORM
#include "wifi_service.h"
#include "esp_heap_caps.h"
#include "esp_partition.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_netif_sntp.h"
#include "cJSON.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include <time.h>
#elif defined(__EMSCRIPTEN__)
#include <emscripten.h>
#endif

#define CAP_SAMPLES (PIP_REC_RATE * PIP_REC_MAX_MS / 1000u)
#define WAV_CAP (PIP_STT_WAV_HEADER + CAP_SAMPLES * 2)
#define RESPONSE_CAP 32768u
typedef struct {
    unsigned id;
    uint8_t *wav;
    size_t length, capacity;
    bool chat;
    char key[PIP_STT_KEY_MAX + 1];
} stt_job_t;

static pip_stt_snapshot_t s;
static pip_chat_snapshot_t chat;
static char token[PIP_STT_KEY_MAX + 1], chat_token[PIP_STT_KEY_MAX + 1];
static unsigned generation;
#if defined(ESP_PLATFORM) || defined(__EMSCRIPTEN__)
static unsigned active_id;
static bool active_chat;
#endif

static void wipe(void *ptr, size_t bytes);
#ifdef ESP_PLATFORM
static SemaphoreHandle_t mutex;
static const esp_partition_t *key_partition(const char *label, uint32_t address)
{
    const esp_partition_t *p = esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
        (esp_partition_subtype_t)PIP_KEY_SUBTYPE, label);
    /* Do not touch an unexpected layout or encrypted partition. */
    return p && p->address == address && p->size == PIP_KEY_SECTOR && !p->encrypted ? p : NULL;
}
static bool store_key(const char *label, uint32_t address, const char *key)
{
    const esp_partition_t *p = key_partition(label, address);
    uint8_t record[PIP_KEY_RECORD];
    if (!p || !pip_key_encode(record, key)) return false;
    bool ok = esp_partition_erase_range(p, 0, PIP_KEY_SECTOR) == ESP_OK;
    if (ok && key[0]) {
        ok = esp_partition_write(p, 0, record, sizeof record) == ESP_OK;
        if (ok) {
            uint8_t check[PIP_KEY_RECORD];
            ok = esp_partition_read(p, 0, check, sizeof check) == ESP_OK &&
                memcmp(record, check, sizeof check) == 0;
            wipe(check, sizeof check);
        }
    }
    wipe(record, sizeof record);
    return ok;
}
static bool load_key(const char *label, uint32_t address, char *out)
{
    const esp_partition_t *p = key_partition(label, address);
    uint8_t record[PIP_KEY_RECORD];
    bool ok = p && esp_partition_read(p, 0, record, sizeof record) == ESP_OK &&
        pip_key_decode(out, record);
    wipe(record, sizeof record);
    return ok;
}
void pip_stt_init(void)
{
    if (mutex) return;
    mutex = xSemaphoreCreateMutex();
    if (!mutex) return;
    s.key_set = load_key("pipcfg", PIP_KEY_ADDRESS, token);
    chat.key_set = load_key("pipllm", PIP_CHAT_KEY_ADDRESS, chat_token);
}
static bool lock(void) { return mutex && xSemaphoreTake(mutex, portMAX_DELAY) == pdTRUE; }
static void unlock(void) { xSemaphoreGive(mutex); }
static void *large_alloc(size_t bytes) { return heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); }
#else
void pip_stt_init(void) {}
static bool lock(void) { return true; }
static void unlock(void) {}
#if defined(__EMSCRIPTEN__)
static void *large_alloc(size_t bytes) { return malloc(bytes); }
#endif
#endif
static void wipe(void *ptr, size_t bytes)
{
    volatile unsigned char *p = ptr;
    while (bytes--) *p++ = 0;
}
static void clear_result(void)
{
    s.state = PIP_STT_IDLE;
    s.error = PIP_STT_ERR_NONE;
    s.http_code = 0;
    wipe(s.transcript, sizeof s.transcript);
}
static void clear_chat(void)
{
    chat.state = PIP_STT_IDLE;
    chat.error = PIP_STT_ERR_NONE;
    chat.http_code = 0;
    wipe(chat.reply, sizeof chat.reply);
}
static void fail_chat(pip_stt_error_t error)
{
    clear_chat();
    chat.state = PIP_STT_ERROR;
    chat.error = error;
}
bool pip_chat_set_key(const char *key)
{
    if (!key || (key[0] && !pip_stt_key_valid(key)) || !lock()) return false;
    if (s.busy) { unlock(); return false; }
#ifdef ESP_PLATFORM
    if (!store_key("pipllm", PIP_CHAT_KEY_ADDRESS, key)) { unlock(); return false; }
#endif
    wipe(chat_token, sizeof chat_token);
    if (key[0]) strcpy(chat_token, key);
    chat.key_set = chat_token[0] != 0;
    clear_chat();
    unlock();
    return true;
}
void pip_chat_snapshot(pip_chat_snapshot_t *out)
{
    if (!out) return;
    if (!lock()) { *out = (pip_chat_snapshot_t){.state=PIP_STT_ERROR,.error=PIP_STT_ERR_MEMORY}; return; }
    *out = chat;
    out->busy = s.busy;
    unlock();
}
static void fail(pip_stt_error_t error)
{
    clear_result();
    s.state = PIP_STT_ERROR;
    s.error = error;
}
bool pip_stt_set_key(const char *key)
{
    if (!key || (key[0] && !pip_stt_key_valid(key)) || !lock()) return false;
    if (s.busy) { unlock(); return false; }
#ifdef ESP_PLATFORM
    /* On the physical device, a deliberate save/delete persists. */
    if (!store_key("pipcfg", PIP_KEY_ADDRESS, key)) { unlock(); return false; }
#endif
    wipe(token, sizeof token);
    if (key[0]) strcpy(token, key);
    s.key_set = token[0] != 0;
    clear_result();
    clear_chat();
    unlock();
    return true;
}
void pip_stt_snapshot(pip_stt_snapshot_t *out)
{
    if (!out) return;
    if (!lock()) { *out = (pip_stt_snapshot_t){.state=PIP_STT_ERROR,.error=PIP_STT_ERR_MEMORY}; return; }
    *out = s;
    unlock();
}

#if defined(ESP_PLATFORM) || defined(__EMSCRIPTEN__)
static void delete_job(stt_job_t *j)
{
    if (!j) return;
    if (j->wav) { wipe(j->wav, j->capacity); free(j->wav); }
    wipe(j, sizeof *j);
    free(j);
}
static pip_stt_error_t http_error(int code)
{
    if (code == 401 || code == 403) return PIP_STT_ERR_AUTH;
    if (code == 402 || code == 429) return PIP_STT_ERR_LIMIT;
    return PIP_STT_ERR_SERVICE;
}
static void complete(unsigned id, pip_stt_error_t error, int code, const char *text)
{
    if (!lock()) return;
    if (id == active_id) {
        s.busy = false;
        if (id == generation && active_chat) {
            clear_chat();
            chat.http_code = code;
            if (error == PIP_STT_ERR_NONE && text && text[0]) {
                pip_stt_text_copy(chat.reply, sizeof chat.reply, text);
                chat.state = PIP_STT_DONE;
            } else {
                chat.state = PIP_STT_ERROR;
                chat.error = error == PIP_STT_ERR_NONE ? PIP_STT_ERR_EMPTY : error;
            }
        } else if (id == generation) {
            clear_result();
            s.http_code = code;
            if (error == PIP_STT_ERR_NONE && text && text[0]) {
                pip_stt_text_copy(s.transcript, sizeof s.transcript, text);
                s.state = PIP_STT_DONE;
            } else {
                s.state = PIP_STT_ERROR;
                s.error = error == PIP_STT_ERR_NONE ? PIP_STT_ERR_EMPTY : error;
            }
        }
    }
    unlock();
}
#endif

#ifdef ESP_PLATFORM
typedef struct { char *data; size_t len; bool overflow; } response_t;
static esp_err_t on_http(esp_http_client_event_t *event)
{
    if (event->event_id != HTTP_EVENT_ON_DATA || event->data_len <= 0) return ESP_OK;
    response_t *r = event->user_data;
    size_t n = (size_t)event->data_len;
    if (r->overflow || n > RESPONSE_CAP - 1 - r->len) { r->overflow = true; return ESP_OK; }
    memcpy(r->data + r->len, event->data, n);
    r->len += n;
    r->data[r->len] = 0;
    return ESP_OK;
}
static bool clock_ready(void)
{
    /* A valid wall clock is required for certificate validation. Never disable TLS verification. */
    if (time(NULL) >= 1735689600) return true;
    esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
    if (esp_netif_sntp_init(&config) != ESP_OK) return false;
    (void)esp_netif_sntp_sync_wait(pdMS_TO_TICKS(10000));
    esp_netif_sntp_deinit();
    return time(NULL) >= 1735689600;
}
static char *chat_body(const char *question)
{
    char *body = NULL;
    cJSON *root = cJSON_CreateObject();
    if (!root) return NULL;
    cJSON *messages, *thinking, *system, *user;
    if (!cJSON_AddStringToObject(root, "model", PIP_CHAT_MODEL) ||
        !cJSON_AddNumberToObject(root, "max_tokens", PIP_CHAT_MAX_TOKENS) ||
        !cJSON_AddBoolToObject(root, "stream", false) ||
        !(thinking = cJSON_AddObjectToObject(root, "thinking")) ||
        !cJSON_AddStringToObject(thinking, "type", "disabled") ||
        !(messages = cJSON_AddArrayToObject(root, "messages"))) goto done;
    system = cJSON_CreateObject();
    if (!system) goto done;
    if (!cJSON_AddItemToArray(messages, system)) { cJSON_Delete(system); goto done; }
    if (!cJSON_AddStringToObject(system, "role", "system") ||
        !cJSON_AddStringToObject(system, "content", PIP_CHAT_SYSTEM)) goto done;
    user = cJSON_CreateObject();
    if (!user) goto done;
    if (!cJSON_AddItemToArray(messages, user)) { cJSON_Delete(user); goto done; }
    if (!cJSON_AddStringToObject(user, "role", "user") ||
        !cJSON_AddStringToObject(user, "content", question)) goto done;
    body = cJSON_PrintUnformatted(root);
done:
    cJSON_Delete(root);
    return body;
}
static void worker(void *arg)
{
    stt_job_t *j = arg;
    response_t r = {0};
    esp_http_client_handle_t client = NULL;
    cJSON *json = NULL;
    char *body = NULL;
    pip_stt_error_t error = PIP_STT_ERR_NONE;
    int code = 0;
    char text[PIP_STT_TEXT_MAX] = {0};
    char auth[PIP_STT_KEY_MAX + 8];
    if (!clock_ready()) { error = PIP_STT_ERR_CLOCK; goto done; }
    /* If the user left before upload started, don't send. */
    if (lock()) {
        bool cancelled = generation != j->id;
        unlock();
        if (cancelled) goto done;
    }
    r.data = large_alloc(RESPONSE_CAP);
    if (!r.data) { error = PIP_STT_ERR_MEMORY; goto done; }
    r.data[0] = 0;
    if (j->chat && !(body = chat_body((const char *)j->wav))) { error = PIP_STT_ERR_MEMORY; goto done; }
    esp_http_client_config_t config = {
        .url = j->chat ? PIP_CHAT_URL : PIP_STT_URL, .method = HTTP_METHOD_POST, .timeout_ms = j->chat ? 30000 : 20000,
        .crt_bundle_attach = esp_crt_bundle_attach, .disable_auto_redirect = true,
        .buffer_size = 4096, .buffer_size_tx = 4096, .event_handler = on_http, .user_data = &r
    };
    client = esp_http_client_init(&config);
    if (!client) { error = PIP_STT_ERR_MEMORY; goto done; }
    snprintf(auth, sizeof auth, "%s %s", j->chat ? "Bearer" : "Token", j->key);
    if (esp_http_client_set_header(client, "Authorization", auth) != ESP_OK ||
        esp_http_client_set_header(client, "Content-Type", j->chat ? "application/json" : "audio/wav") != ESP_OK ||
        esp_http_client_set_header(client, "Accept", "application/json") != ESP_OK ||
        esp_http_client_set_post_field(client, j->chat ? body : (const char *)j->wav, j->chat ? (int)strlen(body) : (int)j->length) != ESP_OK) {
        error = PIP_STT_ERR_NETWORK; goto done;
    }
    if (esp_http_client_perform(client) != ESP_OK) { error = PIP_STT_ERR_NETWORK; goto done; }
    code = esp_http_client_get_status_code(client);
    if (code != 200) { error = http_error(code); goto done; }
    if (r.overflow || !r.len) { error = PIP_STT_ERR_REPLY; goto done; }
    json = cJSON_ParseWithLength(r.data, r.len + 1);
    if (!json) { error = PIP_STT_ERR_REPLY; goto done; }
    cJSON *transcript;
    if (j->chat) {
        cJSON *choice = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(json, "choices"), 0);
        cJSON *message = cJSON_GetObjectItemCaseSensitive(choice, "message");
        transcript = cJSON_GetObjectItemCaseSensitive(message, "content");
    } else {
        cJSON *results = cJSON_GetObjectItemCaseSensitive(json, "results");
        cJSON *channel = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(results, "channels"), 0);
        cJSON *alternative = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(channel, "alternatives"), 0);
        transcript = cJSON_GetObjectItemCaseSensitive(alternative, "transcript");
    }
    if (cJSON_IsString(transcript)) pip_stt_text_copy(text, sizeof text, transcript->valuestring);
    else error = PIP_STT_ERR_REPLY;
done:
    unsigned id = j->id;
    if (client) esp_http_client_cleanup(client);
    if (json) cJSON_Delete(json);
    if (body) { wipe(body, strlen(body)); cJSON_free(body); }
    if (r.data) { wipe(r.data, RESPONSE_CAP); free(r.data); }
    wipe(auth, sizeof auth);
    delete_job(j);
    complete(id, error, code, text);
    wipe(text, sizeof text);
    vTaskDelete(NULL);
}
#elif defined(__EMSCRIPTEN__)
static char browser_out[PIP_STT_TEXT_MAX];
EM_JS(void, browser_abort, (), {
    if (window.pipSTTController) window.pipSTTController.abort();
    window.pipSTTController = null;
});
/* JS copies the buffer and the key before C wipes its own job.
   kind: 0 OK, 1 network/timeout, 2 invalid reply, 3 HTTP rejection. */
EM_JS(void, browser_request, (unsigned id, int is_chat, const char *url, const char *key, const uint8_t *wav, int len, char *out, int cap, const char *system_prompt, const char *model, int max_tokens), {
    const data = HEAPU8.slice(wav, wav + len);
    const endpoint = UTF8ToString(url), secret = UTF8ToString(key);
    const controller = new AbortController();
    window.pipSTTController = controller;
    const timer = setTimeout(() => controller.abort(), is_chat ? 35000 : 25000);
    const finish = (kind, code, text) => {
        if (window.pipSTTController !== controller) return;
        const b = HEAPU8.subarray(out, out + cap - 1);
        const n = new TextEncoder().encodeInto(text || "", b).written;
        HEAPU8[out + n] = 0;
        Module._pip_stt_browser_complete(id, kind, code);
    };
    (async () => {
        try {
            const payload = is_chat ? JSON.stringify({model: UTF8ToString(model), max_tokens, stream: false,
                thinking: {type:"disabled"}, messages:[{role:"system",content:UTF8ToString(system_prompt)},
                    {role:"user",content:new TextDecoder().decode(data)}]}) : data;
            const res = await fetch(endpoint, {method: "POST", redirect: "error", credentials: "omit",
                signal: controller.signal, headers: {"Authorization": (is_chat ? "Bearer " : "Token ") + secret,
                    "Content-Type": is_chat ? "application/json" : "audio/wav"}, body: payload});
            if (res.status !== 200) { finish(3, res.status, ""); return; }
            const raw = await res.text();
            if (raw.length > 32768) { finish(2, 200, ""); return; }
            let parsed;
            try { parsed = JSON.parse(raw); } catch { finish(2, 200, ""); return; }
            const text = is_chat ? parsed?.choices?.[0]?.message?.content : parsed?.results?.channels?.[0]?.alternatives?.[0]?.transcript;
            if (typeof text !== "string") finish(2, 200, "");
            else finish(0, 200, text);
        } catch { finish(1, 0, ""); }
        finally {
            clearTimeout(timer);
            data.fill(0);
            if (window.pipSTTController === controller) window.pipSTTController = null;
        }
    })();
});
EMSCRIPTEN_KEEPALIVE void pip_stt_browser_complete(unsigned id, int kind, int code)
{
    pip_stt_error_t error = kind == 3 ? http_error(code) : kind == 2 ? PIP_STT_ERR_REPLY : kind == 1 ? PIP_STT_ERR_NETWORK : PIP_STT_ERR_NONE;
    complete(id, error, code, browser_out);
    wipe(browser_out, sizeof browser_out);
}
#endif

void pip_stt_cancel(void)
{
    if (!lock()) return;
    generation++;
    clear_result();
    clear_chat();
#ifdef __EMSCRIPTEN__
    browser_abort();
    s.busy = false;
#endif
    unlock();
}
bool pip_stt_start(void)
{
    if (!lock()) return false;
    if (s.busy) { unlock(); return false; }
    if (!s.key_set) { fail(PIP_STT_ERR_KEY); unlock(); return false; }
#if !defined(ESP_PLATFORM) && !defined(__EMSCRIPTEN__)
    fail(PIP_STT_ERR_UNAVAILABLE);
    unlock();
    return false;
#else
#ifdef ESP_PLATFORM
    pip_wifi_snapshot_t wifi;
    pip_wifi_snapshot(&wifi);
    if (wifi.state != PIP_WIFI_CONNECTED) { fail(PIP_STT_ERR_WIFI); unlock(); return false; }
#endif
    pip_rec_snapshot_t recording;
    pip_rec_snapshot(&recording);
    if (recording.state != PIP_REC_READY || !recording.recorded_ms) {
        fail(PIP_STT_ERR_AUDIO); unlock(); return false;
    }
    stt_job_t *j = calloc(1, sizeof *j);
    if (!j) { fail(PIP_STT_ERR_MEMORY); unlock(); return false; }
    j->capacity = WAV_CAP;
    j->wav = large_alloc(j->capacity);
    if (!j->wav) { delete_job(j); fail(PIP_STT_ERR_MEMORY); unlock(); return false; }
    size_t n = pip_rec_copy_pcm((int16_t *)(j->wav + PIP_STT_WAV_HEADER), CAP_SAMPLES);
    if (!pip_stt_wav_header(j->wav, n)) { delete_job(j); fail(PIP_STT_ERR_AUDIO); unlock(); return false; }
    j->length = PIP_STT_WAV_HEADER + n * 2;
    strcpy(j->key, token);
    j->id = active_id = ++generation;
    active_chat = false;
    clear_result();
    clear_chat();
    s.busy = true;
    s.state = PIP_STT_RUNNING;
#ifdef ESP_PLATFORM
    if (xTaskCreate(worker, "pipstt", 8192, j, 4, NULL) != pdPASS) {
        delete_job(j); s.busy = false; fail(PIP_STT_ERR_MEMORY); unlock(); return false;
    }
    unlock();
#else
    unlock();
    browser_request(j->id, 0, PIP_STT_URL, j->key, j->wav, (int)j->length, browser_out, sizeof browser_out, PIP_CHAT_SYSTEM, PIP_CHAT_MODEL, PIP_CHAT_MAX_TOKENS);
    delete_job(j);
#endif
    return true;
#endif
}

void pip_chat_cancel(void)
{
    if (!lock()) return;
#if defined(ESP_PLATFORM) || defined(__EMSCRIPTEN__)
    if (s.busy && active_chat) {
        generation++;
#ifdef __EMSCRIPTEN__
        browser_abort();
        s.busy = false;
#endif
    }
#endif
    clear_chat();
    unlock();
}
bool pip_chat_start(void)
{
    if (!lock()) return false;
    if (s.busy) { unlock(); return false; }
    if (!chat.key_set) { fail_chat(PIP_STT_ERR_KEY); unlock(); return false; }
#if !defined(ESP_PLATFORM) && !defined(__EMSCRIPTEN__)
    fail_chat(PIP_STT_ERR_UNAVAILABLE);
    unlock();
    return false;
#else
    if (s.state != PIP_STT_DONE || !s.transcript[0]) { fail_chat(PIP_STT_ERR_EMPTY); unlock(); return false; }
#ifdef ESP_PLATFORM
    pip_wifi_snapshot_t wifi;
    pip_wifi_snapshot(&wifi);
    if (wifi.state != PIP_WIFI_CONNECTED) { fail_chat(PIP_STT_ERR_WIFI); unlock(); return false; }
#endif
    stt_job_t *j = calloc(1, sizeof *j);
    if (!j) { fail_chat(PIP_STT_ERR_MEMORY); unlock(); return false; }
    j->chat = true;
    j->length = strlen(s.transcript);
    j->capacity = j->length + 1;
    j->wav = large_alloc(j->capacity);
    if (!j->wav) { delete_job(j); fail_chat(PIP_STT_ERR_MEMORY); unlock(); return false; }
    memcpy(j->wav, s.transcript, j->capacity);
    strcpy(j->key, chat_token);
    j->id = active_id = ++generation;
    active_chat = true;
    clear_chat();
    s.busy = true;
    chat.state = PIP_STT_RUNNING;
#ifdef ESP_PLATFORM
    if (xTaskCreate(worker, "pipchat", 8192, j, 4, NULL) != pdPASS) {
        delete_job(j); s.busy = false; fail_chat(PIP_STT_ERR_MEMORY); unlock(); return false;
    }
    unlock();
#else
    unlock();
    browser_request(j->id, 1, PIP_CHAT_URL, j->key, j->wav, (int)j->length, browser_out, sizeof browser_out,
        PIP_CHAT_SYSTEM, PIP_CHAT_MODEL, PIP_CHAT_MAX_TOKENS);
    delete_job(j);
#endif
    return true;
#endif
}
