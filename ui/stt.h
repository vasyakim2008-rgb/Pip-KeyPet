#pragma once
#include "stt_protocol.h"
#include <stdbool.h>
typedef enum { PIP_STT_IDLE, PIP_STT_RUNNING, PIP_STT_DONE, PIP_STT_ERROR } pip_stt_state_t;
typedef enum {
    PIP_STT_ERR_NONE, PIP_STT_ERR_KEY, PIP_STT_ERR_AUDIO, PIP_STT_ERR_WIFI,
    PIP_STT_ERR_CLOCK, PIP_STT_ERR_AUTH, PIP_STT_ERR_LIMIT, PIP_STT_ERR_NETWORK,
    PIP_STT_ERR_SERVICE, PIP_STT_ERR_REPLY, PIP_STT_ERR_EMPTY, PIP_STT_ERR_MEMORY,
    PIP_STT_ERR_UNAVAILABLE
} pip_stt_error_t;
typedef struct {
    pip_stt_state_t state;
    pip_stt_error_t error;
    bool key_set, busy;
    int http_code;
    char transcript[PIP_STT_TEXT_MAX];
} pip_stt_snapshot_t;
void pip_stt_init(void);
bool pip_stt_set_key(const char *key); /* empty clears; ESP flash, simulator RAM */
void pip_stt_snapshot(pip_stt_snapshot_t *out);
bool pip_stt_start(void);             /* explicit request: copies completed recorder PCM */
void pip_stt_cancel(void);            /* discard result; native request may finish in background */

/* Same HTTPS worker, independent credential and reply. No automatic AI queries. */
typedef struct {
    pip_stt_state_t state;
    pip_stt_error_t error;
    bool key_set, busy;
    int http_code;
    char reply[PIP_STT_TEXT_MAX];
} pip_chat_snapshot_t;
bool pip_chat_set_key(const char *key);
void pip_chat_snapshot(pip_chat_snapshot_t *out);
bool pip_chat_start(void); /* send only the already recognized text */
void pip_chat_cancel(void);
