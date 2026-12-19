#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#define PIP_STT_KEY_MAX 128
#define PIP_STT_TEXT_MAX 1024
#define PIP_STT_WAV_HEADER 44
/* Dedicated data sector; identical layout in sim/web/provision.js. */
#define PIP_KEY_ADDRESS 0x12000u
#define PIP_CHAT_KEY_ADDRESS 0x13000u
#define PIP_CHAT_URL "https://api.deepseek.com/chat/completions"
#define PIP_CHAT_MODEL "deepseek-flash"
#define PIP_CHAT_MAX_TOKENS 200
#define PIP_CHAT_SYSTEM "Ты Пип, дружелюбный цифровой питомец. Отвечай по-русски кратко, в 1–3 предложениях."
#define PIP_KEY_SECTOR 4096u
#define PIP_KEY_SUBTYPE 0x40u
#define PIP_KEY_RECORD (16u + PIP_STT_KEY_MAX)
bool pip_key_encode(uint8_t out[PIP_KEY_RECORD], const char *key);
bool pip_key_decode(char out[PIP_STT_KEY_MAX + 1], const uint8_t in[PIP_KEY_RECORD]);
#define PIP_STT_URL "https://api.deepgram.com/v1/listen?model=nova-3&language=ru&smart_format=true"
bool pip_stt_key_valid(const char *key);
bool pip_stt_wav_header(uint8_t out[PIP_STT_WAV_HEADER], size_t samples);
void pip_stt_text_copy(char *out, size_t capacity, const char *text);

#define PIP_TTS_VOICE "flux-maxim-ru"
#define PIP_TTS_URL "https://api.deepgram.com/v2/speak?model=" PIP_TTS_VOICE "&encoding=linear16&container=wav&sample_rate=16000"
#define PIP_TTS_RATE 16000u
#define PIP_TTS_MAX_SECONDS 45u
#define PIP_TTS_CAP (PIP_TTS_RATE * PIP_TTS_MAX_SECONDS * 2u + 4096u)
/* Verify PCM16 mono WAV, never play error JSON or unsupported audio. */
bool pip_tts_wav_parse(const uint8_t *wav, size_t length, size_t *offset, size_t *samples);

#define PIP_DIALOG_HISTORY_PAIRS 2u
typedef struct { char question[PIP_STT_TEXT_MAX], answer[PIP_STT_TEXT_MAX]; } pip_chat_pair_t;
typedef struct { unsigned count; pip_chat_pair_t pairs[PIP_DIALOG_HISTORY_PAIRS]; } pip_chat_history_t;
void pip_chat_history_push(pip_chat_history_t *history, const char *question, const char *answer);
