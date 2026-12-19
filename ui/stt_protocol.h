#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#define PIP_STT_KEY_MAX 128
#define PIP_STT_TEXT_MAX 1024
#define PIP_STT_WAV_HEADER 44
#define PIP_STT_URL "https://api.deepgram.com/v1/listen?model=nova-3&language=ru&smart_format=true"
bool pip_stt_key_valid(const char *key);
bool pip_stt_wav_header(uint8_t out[PIP_STT_WAV_HEADER], size_t samples);
void pip_stt_text_copy(char *out, size_t capacity, const char *text);
