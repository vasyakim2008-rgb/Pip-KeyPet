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
    bool chat, tts, dialogue;
    pip_chat_history_t *history;
    char key[PIP_STT_KEY_MAX + 1];
} stt_job_t;

static pip_stt_snapshot_t s;
static pip_chat_snapshot_t chat;
static pip_chat_history_t *dialog_history;
static pip_tts_snapshot_t speech;
static uint8_t *speech_wav;
static size_t speech_length, speech_offset, speech_samples;
static double speech_pos;
static unsigned speech_volume = 100;
#ifdef __EMSCRIPTEN__
static uint8_t *browser_tts_pending;
static bool browser_openai;
#endif
static char token[PIP_STT_KEY_MAX + 1], chat_token[PIP_STT_KEY_MAX + 1];
static unsigned generation;
#if defined(ESP_PLATFORM) || defined(__EMSCRIPTEN__)
static unsigned active_id;
static bool active_chat, active_tts, active_dialogue;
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
static void clear_history(void)
{
    if (dialog_history) { wipe(dialog_history, sizeof *dialog_history); free(dialog_history); dialog_history = NULL; }
}
bool pip_dialog_history_begin(void)
{
    if (!lock()) return false;
    if (s.busy) { unlock(); return false; }
    clear_history();
#if defined(ESP_PLATFORM) || defined(__EMSCRIPTEN__)
    dialog_history = large_alloc(sizeof *dialog_history);
#else
    dialog_history = malloc(sizeof *dialog_history);
#endif
    if (dialog_history) memset(dialog_history, 0, sizeof *dialog_history);
    bool ok = dialog_history != NULL;
    unlock();
    return ok;
}
void pip_dialog_history_end(void)
{
    if (!lock()) return;
    clear_history();
    unlock();
}
static void clear_result(void)
{
    s.state = PIP_STT_IDLE;
    s.error = PIP_STT_ERR_NONE;
    s.http_code = 0;
    wipe(s.transcript, sizeof s.transcript);
}
static void clear_speech(void)
{
    if (speech_wav) { wipe(speech_wav, speech_length); free(speech_wav); }
    speech_wav = NULL;
    speech_length = speech_offset = speech_samples = 0;
    speech_pos = 0;
    speech = (pip_tts_snapshot_t){0};
}
static void fail_speech(pip_stt_error_t error, int code)
{
    clear_speech();
    speech.state = PIP_TTS_ERROR;
    speech.error = error;
    speech.http_code = code;
}
void pip_tts_snapshot(pip_tts_snapshot_t *out)
{
    if (!out) return;
    if (!lock()) { *out = (pip_tts_snapshot_t){.state=PIP_TTS_ERROR,.error=PIP_STT_ERR_MEMORY}; return; }
    *out = speech;
    unlock();
}
bool pip_tts_replay(unsigned volume)
{
    if (!lock()) return false;
    bool ok = speech.state == PIP_TTS_READY && speech_wav && speech_samples && !s.busy;
    if (ok) { speech_pos = 0; speech.elapsed_ms = 0; speech_volume = volume > 100 ? 100 : volume; speech.state = PIP_TTS_PLAYING; }
    unlock();
    return ok;
}
static int16_t speech_sample(size_t i)
{
    const uint8_t *p = speech_wav + speech_offset + i*2;
    return (int16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}
bool pip_tts_render(int16_t *out, size_t count, unsigned rate)
{
    if (!out || !count || !rate || !lock()) return false;
    if (speech.state != PIP_TTS_PLAYING || !speech_wav) { unlock(); return false; }
    double step = (double)PIP_TTS_RATE / rate;
    for (size_t i = 0; i < count; ++i) {
        if (speech_pos >= speech_samples) { out[i] = 0; continue; }
        size_t p = (size_t)speech_pos;
        double a = speech_pos - p;
        int16_t next = p+1 < speech_samples ? speech_sample(p+1) : speech_sample(p);
        out[i] = (int16_t)((speech_sample(p)*(1.0-a) + next*a) * ((double)speech_volume / 100));
        speech_pos += step;
    }
    if (speech_pos >= speech_samples) { speech.state = PIP_TTS_READY; speech_pos = 0; speech.elapsed_ms = speech.duration_ms; }
    else speech.elapsed_ms = (unsigned)(speech_pos*1000/PIP_TTS_RATE);
    unlock();
    return true;
}
static void clear_chat(void)
{
    clear_speech();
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
    if (s.busy || dialog_history) { unlock(); return false; }
#ifdef ESP_PLATFORM
    if (!store_key("pipllm", PIP_CHAT_KEY_ADDRESS, key)) { unlock(); return false; }
#endif
    wipe(chat_token, sizeof chat_token);
    if (key[0]) strcpy(chat_token, key);
    chat.key_set = chat_token[0] != 0;
#ifdef __EMSCRIPTEN__
    browser_openai = false; /* explicitly saving a DeepSeek key selects DeepSeek */
#endif
    clear_chat();
    unlock();
    return true;
}
bool pip_chat_uses_openai(void)
{
#ifdef __EMSCRIPTEN__
    return browser_openai;
#else
    return false;
#endif
}
#ifdef __EMSCRIPTEN__
bool pip_chat_set_browser_openai(bool enabled)
{
    if (!lock()) return false;
    if (s.busy || dialog_history) { unlock(); return false; }
    if (browser_openai != enabled) {
        browser_openai = enabled;
        chat.key_set = enabled || chat_token[0] != 0;
        clear_chat();
    }
    unlock();
    return true;
}
#endif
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
    if (s.busy || dialog_history) { unlock(); return false; }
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
    if (j->history) { wipe(j->history, sizeof *j->history); free(j->history); }
    wipe(j, sizeof *j);
    free(j);
}
static pip_stt_error_t http_error(int code)
{
    if (code == 401 || code == 403) return PIP_STT_ERR_AUTH;
    if (code == 402 || code == 429) return PIP_STT_ERR_LIMIT;
    return PIP_STT_ERR_SERVICE;
}
static void complete_speech(unsigned id, pip_stt_error_t error, int code, uint8_t *wav, size_t length)
{
    size_t offset = 0, samples = 0;
    if (error == PIP_STT_ERR_NONE && !pip_tts_wav_parse(wav, length, &offset, &samples)) error = PIP_STT_ERR_REPLY;
    if (lock()) {
        if (id == active_id) {
            s.busy = false;
            if (id == generation && active_tts) {
                if (error == PIP_STT_ERR_NONE) {
                    clear_speech();
                    speech_wav = wav; wav = NULL;
                    speech_length = length; speech_offset = offset; speech_samples = samples;
                    speech.duration_ms = (unsigned)(samples*1000/PIP_TTS_RATE);
                    speech.state = PIP_TTS_PLAYING;
                } else fail_speech(error, code);
            }
        }
        unlock();
    }
    if (wav) { wipe(wav, length); free(wav); }
}
static void complete(unsigned id, pip_stt_error_t error, int code, const char *text)
{
    if (!lock()) return;
    if (id == active_id) {
        s.busy = false;
        if (id == generation && active_chat && !active_tts) {
            clear_chat();
            chat.http_code = code;
            if (error == PIP_STT_ERR_NONE && text && text[0]) {
                pip_stt_text_copy(chat.reply, sizeof chat.reply, text);
                chat.state = PIP_STT_DONE;
                if (active_dialogue && dialog_history) pip_chat_history_push(dialog_history, s.transcript, chat.reply);
            } else {
                chat.state = PIP_STT_ERROR;
                chat.error = error == PIP_STT_ERR_NONE ? PIP_STT_ERR_EMPTY : error;
            }
        } else if (id == generation && !active_tts) {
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
typedef struct { char *data; size_t len, cap; bool overflow, binary; } response_t;
static esp_err_t on_http(esp_http_client_event_t *event)
{
    if (event->event_id != HTTP_EVENT_ON_DATA || event->data_len <= 0) return ESP_OK;
    response_t *r = event->user_data;
    size_t n = (size_t)event->data_len;
    if (r->overflow || n > r->cap - (r->binary ? 0u : 1u) - r->len) { r->overflow = true; return ESP_OK; }
    memcpy(r->data + r->len, event->data, n);
    r->len += n;
    if (!r->binary) r->data[r->len] = 0;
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
static bool add_message(cJSON *messages, const char *role, const char *text)
{
    cJSON *item = cJSON_CreateObject();
    if (!item) return false;
    if (!cJSON_AddItemToArray(messages, item)) { cJSON_Delete(item); return false; }
    return cJSON_AddStringToObject(item, "role", role) && cJSON_AddStringToObject(item, "content", text);
}
static char *chat_body(const stt_job_t *j)
{
    char *body = NULL;
    cJSON *root = cJSON_CreateObject();
    if (!root) return NULL;
    cJSON *messages, *thinking;
    if (!cJSON_AddStringToObject(root, "model", PIP_CHAT_MODEL) ||
        !cJSON_AddNumberToObject(root, "max_tokens", PIP_CHAT_MAX_TOKENS) ||
        !cJSON_AddBoolToObject(root, "stream", false) ||
        !(thinking = cJSON_AddObjectToObject(root, "thinking")) ||
        !cJSON_AddStringToObject(thinking, "type", "disabled") ||
        !(messages = cJSON_AddArrayToObject(root, "messages")) ||
        !add_message(messages, "system", PIP_CHAT_SYSTEM)) goto done;
    if (j->history) {
        for (unsigned i=0; i<j->history->count && i<PIP_DIALOG_HISTORY_PAIRS; ++i) {
            if (!add_message(messages, "user", j->history->pairs[i].question) ||
                !add_message(messages, "assistant", j->history->pairs[i].answer)) goto done;
        }
    }
    if (!add_message(messages, "user", (const char *)j->wav)) goto done;
    body = cJSON_PrintUnformatted(root);
done:
    cJSON_Delete(root);
    return body;
}
static char *speech_body(const char *text)
{
    cJSON *root = cJSON_CreateObject();
    char *result = root && cJSON_AddStringToObject(root, "text", text) ? cJSON_PrintUnformatted(root) : NULL;
    if (root) cJSON_Delete(root);
    return result;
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
    r.binary = j->tts;
    r.cap = j->tts ? PIP_TTS_CAP : RESPONSE_CAP;
    r.data = large_alloc(r.cap);
    if (!r.data) { error = PIP_STT_ERR_MEMORY; goto done; }
    r.data[0] = 0;
    if (j->chat || j->tts) {
        body = j->tts ? speech_body((const char *)j->wav) : chat_body(j);
        if (!body) { error = PIP_STT_ERR_MEMORY; goto done; }
    }
    esp_http_client_config_t config = {
        .url = j->tts ? PIP_TTS_URL : j->chat ? PIP_CHAT_URL : PIP_STT_URL, .method = HTTP_METHOD_POST, .timeout_ms = (j->chat || j->tts) ? 30000 : 20000,
        .crt_bundle_attach = esp_crt_bundle_attach, .disable_auto_redirect = true,
        .buffer_size = 4096, .buffer_size_tx = 4096, .event_handler = on_http, .user_data = &r
    };
    client = esp_http_client_init(&config);
    if (!client) { error = PIP_STT_ERR_MEMORY; goto done; }
    snprintf(auth, sizeof auth, "%s %s", j->chat ? "Bearer" : "Token", j->key);
    if (esp_http_client_set_header(client, "Authorization", auth) != ESP_OK ||
        esp_http_client_set_header(client, "Content-Type", (j->chat || j->tts) ? "application/json" : "audio/wav") != ESP_OK ||
        esp_http_client_set_header(client, "Accept", j->tts ? "audio/wav" : "application/json") != ESP_OK ||
        esp_http_client_set_post_field(client, (j->chat || j->tts) ? body : (const char *)j->wav, (j->chat || j->tts) ? (int)strlen(body) : (int)j->length) != ESP_OK) {
        error = PIP_STT_ERR_NETWORK; goto done;
    }
    if (esp_http_client_perform(client) != ESP_OK) { error = PIP_STT_ERR_NETWORK; goto done; }
    code = esp_http_client_get_status_code(client);
    if (code != 200) { error = http_error(code); goto done; }
    if (r.overflow || !r.len) { error = PIP_STT_ERR_REPLY; goto done; }
    if (j->tts) goto done;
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
    bool tts_job = j->tts;
    if (client) esp_http_client_cleanup(client);
    if (json) cJSON_Delete(json);
    if (body) { wipe(body, strlen(body)); cJSON_free(body); }
    if (r.data && !tts_job) { wipe(r.data, r.len); free(r.data); }
    wipe(auth, sizeof auth);
    delete_job(j);
    if (tts_job) complete_speech(id, error, code, (uint8_t *)r.data, r.len);
    else complete(id, error, code, text);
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
EM_JS(void, browser_request, (unsigned id, int is_chat, const char *url, const char *key, const uint8_t *wav, int len, char *out, int cap, const char *system_prompt, const char *model, int max_tokens, const char *context, int context_count, int stride), {
    const data = HEAPU8.slice(wav, wav + len);
    const openai = is_chat === 2;
    const endpoint = openai ? "/api/openai/chat/completions" : UTF8ToString(url);
    const secret = openai ? "" : UTF8ToString(key);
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
            let payload = data;
            if (is_chat) {
                const messages = [{role:"system",content:UTF8ToString(system_prompt)}];
                for (let i=0; i<context_count && i<2; ++i) {
                    messages.push({role:"user",content:UTF8ToString(context+i*stride*2)},
                        {role:"assistant",content:UTF8ToString(context+i*stride*2+stride)});
                }
                messages.push({role:"user",content:new TextDecoder().decode(data)});
                payload = JSON.stringify(openai ? {messages} :
                    {model:UTF8ToString(model),max_tokens,stream:false,thinking:{type:"disabled"},messages});
            }
            const headers = {"Content-Type": is_chat ? "application/json" : "audio/wav"};
            if (!openai) headers.Authorization = (is_chat ? "Bearer " : "Token ") + secret;
            const res = await fetch(endpoint, {method: "POST", redirect: "error", credentials: "omit",
                signal: controller.signal, headers, body: payload});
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
/* Bounded binary download into a C-owned buffer. On cancellation, controller identity
   is checked before every write, so an old fetch cannot access a freed WASM buffer. */
EM_JS(void, browser_tts_request, (unsigned id, const char *url, const char *key, const char *text, uint8_t *out, int cap), {
    const endpoint = UTF8ToString(url), secret = UTF8ToString(key), payload = JSON.stringify({text:UTF8ToString(text)});
    const controller = new AbortController();
    window.pipSTTController = controller;
    const timer = setTimeout(() => controller.abort(), 35000);
    const finish = (kind, code, len) => {
        if (window.pipSTTController !== controller) return;
        Module._pip_tts_browser_complete(id, kind, code, len);
    };
    (async () => {
        let n = 0;
        try {
            const res = await fetch(endpoint, {method:"POST", redirect:"error", credentials:"omit",
                signal:controller.signal, headers:{"Authorization":"Token " + secret,
                    "Content-Type":"application/json","Accept":"audio/wav"}, body:payload});
            if (res.status !== 200) { finish(3,res.status,0); return; }
            const declared = Number(res.headers.get("content-length") || 0);
            if (declared > cap || !res.body) { finish(2,200,0); return; }
            const reader = res.body.getReader();
            while (true) {
                const part = await reader.read();
                if (window.pipSTTController !== controller) { await reader.cancel().catch(()=>{}); return; }
                if (part.done) break;
                if (part.value.length > cap-n) { await reader.cancel().catch(()=>{}); finish(2,200,n); return; }
                HEAPU8.set(part.value,out+n);
                n += part.value.length;
            }
            finish(0,200,n);
        } catch { finish(1,0,n); }
        finally {
            clearTimeout(timer);
            if (window.pipSTTController === controller) window.pipSTTController = null;
        }
    })();
});
EMSCRIPTEN_KEEPALIVE void pip_tts_browser_complete(unsigned id, int kind, int code, int len)
{
    if (!active_tts || id != active_id || !browser_tts_pending) return;
    uint8_t *wav = browser_tts_pending;
    browser_tts_pending = NULL;
    pip_stt_error_t error = kind == 3 ? http_error(code) : kind == 2 ? PIP_STT_ERR_REPLY : kind == 1 ? PIP_STT_ERR_NETWORK : PIP_STT_ERR_NONE;
    size_t count = len >= 0 && len <= (int)PIP_TTS_CAP ? (size_t)len : 0;
    complete_speech(id, error, code, wav, count);
}
static void browser_discard_tts(void)
{
    if (browser_tts_pending) { wipe(browser_tts_pending, PIP_TTS_CAP); free(browser_tts_pending); browser_tts_pending = NULL; }
}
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
    browser_discard_tts();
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
    active_chat = active_tts = active_dialogue = false;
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
    browser_request(j->id, 0, PIP_STT_URL, j->key, j->wav, (int)j->length, browser_out, sizeof browser_out, PIP_CHAT_SYSTEM, PIP_CHAT_MODEL, PIP_CHAT_MAX_TOKENS, NULL, 0, PIP_STT_TEXT_MAX);
    delete_job(j);
#endif
    return true;
#endif
}

void pip_chat_cancel(void)
{
    if (!lock()) return;
#if defined(ESP_PLATFORM) || defined(__EMSCRIPTEN__)
    if (s.busy && (active_chat || active_tts)) {
        generation++;
#ifdef __EMSCRIPTEN__
        browser_abort();
        browser_discard_tts();
        s.busy = false;
#endif
    }
#endif
    clear_chat();
    unlock();
}
static bool chat_start(bool use_history)
{
    if (!lock()) return false;
    if (s.busy) { unlock(); return false; }
    if (!chat.key_set) { fail_chat(PIP_STT_ERR_KEY); unlock(); return false; }
    if (use_history && !dialog_history) { fail_chat(PIP_STT_ERR_MEMORY); unlock(); return false; }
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
    j->dialogue = use_history;
    if (use_history && dialog_history->count) {
        j->history = large_alloc(sizeof *j->history);
        if (!j->history) { delete_job(j); fail_chat(PIP_STT_ERR_MEMORY); unlock(); return false; }
        memcpy(j->history, dialog_history, sizeof *j->history);
    }
    j->length = strlen(s.transcript);
    j->capacity = j->length + 1;
    j->wav = large_alloc(j->capacity);
    if (!j->wav) { delete_job(j); fail_chat(PIP_STT_ERR_MEMORY); unlock(); return false; }
    memcpy(j->wav, s.transcript, j->capacity);
#ifdef __EMSCRIPTEN__
    if (!browser_openai) strcpy(j->key, chat_token);
#else
    strcpy(j->key, chat_token);
#endif
    j->id = active_id = ++generation;
    active_chat = true;
    active_tts = false;
    active_dialogue = use_history;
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
    browser_request(j->id, browser_openai ? 2 : 1, PIP_CHAT_URL, j->key, j->wav, (int)j->length, browser_out, sizeof browser_out,
        PIP_CHAT_SYSTEM, PIP_CHAT_MODEL, PIP_CHAT_MAX_TOKENS,
        j->history ? (const char *)j->history->pairs : NULL, j->history ? j->history->count : 0, PIP_STT_TEXT_MAX);
    delete_job(j);
#endif
    return true;
#endif
}
bool pip_chat_start(void) { return chat_start(false); }
bool pip_chat_start_dialog(void) { return chat_start(true); }

void pip_tts_stop(void)
{
    if (!lock()) return;
    if (speech.state == PIP_TTS_PLAYING) { speech_pos = 0; speech.elapsed_ms = 0; speech.state = PIP_TTS_READY; }
#if defined(ESP_PLATFORM) || defined(__EMSCRIPTEN__)
    if (s.busy && active_tts) {
        generation++;
#ifdef __EMSCRIPTEN__
        browser_abort();
        browser_discard_tts();
        s.busy = false;
#endif
        clear_speech();
    }
#endif
    unlock();
}
static bool start_speech(const char *preview, unsigned volume)
{
    if (!lock()) return false;
    if (s.busy) { unlock(); return false; }
    if (!s.key_set) { fail_speech(PIP_STT_ERR_KEY, 0); unlock(); return false; }
#if !defined(ESP_PLATFORM) && !defined(__EMSCRIPTEN__)
    (void)volume; (void)preview;
    fail_speech(PIP_STT_ERR_UNAVAILABLE, 0); unlock(); return false;
#else
    if (!preview && (chat.state != PIP_STT_DONE || !chat.reply[0])) { fail_speech(PIP_STT_ERR_EMPTY, 0); unlock(); return false; }
#ifdef ESP_PLATFORM
    pip_wifi_snapshot_t wifi;
    pip_wifi_snapshot(&wifi);
    if (wifi.state != PIP_WIFI_CONNECTED) { fail_speech(PIP_STT_ERR_WIFI, 0); unlock(); return false; }
#endif
    stt_job_t *j = calloc(1, sizeof *j);
    if (!j) { fail_speech(PIP_STT_ERR_MEMORY, 0); unlock(); return false; }
    j->tts = true;
    const char *input = preview ? preview : chat.reply;
    j->length = strlen(input);
    j->capacity = j->length + 1;
    j->wav = large_alloc(j->capacity);
    if (!j->wav) { delete_job(j); fail_speech(PIP_STT_ERR_MEMORY, 0); unlock(); return false; }
    memcpy(j->wav, input, j->capacity);
    strcpy(j->key, token); /* use the independent Deepgram key, never DeepSeek */
    clear_speech();
    speech_volume = volume > 100 ? 100 : volume;
    j->id = active_id = ++generation;
    active_tts = true; active_chat = active_dialogue = false;
    s.busy = true;
    speech.state = PIP_TTS_LOADING;
#ifdef ESP_PLATFORM
    if (xTaskCreate(worker, "piptts", 8192, j, 4, NULL) != pdPASS) {
        delete_job(j); s.busy = false; fail_speech(PIP_STT_ERR_MEMORY, 0); unlock(); return false;
    }
    unlock();
#else
    browser_tts_pending = large_alloc(PIP_TTS_CAP);
    if (!browser_tts_pending) {
        delete_job(j); s.busy = false; fail_speech(PIP_STT_ERR_MEMORY, 0); unlock(); return false;
    }
    unlock();
    browser_tts_request(j->id, PIP_TTS_URL, j->key, (const char *)j->wav, browser_tts_pending, PIP_TTS_CAP);
    delete_job(j);
#endif
    return true;
#endif
}
bool pip_tts_start(unsigned volume) { return start_speech(NULL, volume); }
bool pip_tts_preview(unsigned volume) { return start_speech("Привет! Я Пип. Рад тебя слышать!", volume); }
