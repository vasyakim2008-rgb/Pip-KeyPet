#include "stt_protocol.h"
#include "recorder.h"
#include <string.h>

bool pip_stt_key_valid(const char *key)
{
    if (!key || !key[0]) return false;
    size_t i = 0;
    for (; i < PIP_STT_KEY_MAX && key[i]; ++i) {
        unsigned char c = (unsigned char)key[i];
        if (c <= 32 || c >= 127) return false; /* no whitespace/control/header injection */
    }
    return i > 0 && key[i] == 0;
}
static void le16(uint8_t *p, uint16_t x)
{
    p[0] = (uint8_t)x; p[1] = (uint8_t)(x >> 8);
}
static void le32(uint8_t *p, uint32_t x)
{
    for (unsigned i = 0; i < 4; ++i) p[i] = (uint8_t)(x >> (i * 8));
}
bool pip_stt_wav_header(uint8_t out[PIP_STT_WAV_HEADER], size_t samples)
{
    if (!out || !samples || samples > PIP_REC_RATE * PIP_REC_MAX_MS / 1000u) return false;
    uint32_t bytes = (uint32_t)(samples * 2);
    memcpy(out, "RIFF", 4);
    le32(out + 4, 36 + bytes);
    memcpy(out + 8, "WAVEfmt ", 8);
    le32(out + 16, 16);
    le16(out + 20, 1);          /* uncompressed PCM */
    le16(out + 22, 1);          /* mono */
    le32(out + 24, PIP_REC_RATE);
    le32(out + 28, PIP_REC_RATE * 2);
    le16(out + 32, 2);
    le16(out + 34, 16);
    memcpy(out + 36, "data", 4);
    le32(out + 40, bytes);
    return true;
}
void pip_stt_text_copy(char *out, size_t cap, const char *text)
{
    if (!out || !cap) return;
    if (!text) { out[0] = 0; return; }
    size_t n = 0;
    while (n < cap - 1 && text[n]) n++;
    /* Don't truncate halfway through a UTF-8 code point. */
    if (text[n]) while (n && ((unsigned char)text[n] & 0xC0) == 0x80) n--;
    memcpy(out, text, n);
    out[n] = 0;
}
