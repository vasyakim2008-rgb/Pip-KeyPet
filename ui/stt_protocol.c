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

/* Raw, versioned record: magic[8], length u16, reserved u16=0,
   CRC32(key) u32, key bytes. An erased sector represents no key.
   CRC detects accidental damage; it is not encryption or authentication. */
static uint32_t key_crc(const uint8_t *data, size_t n)
{
    uint32_t crc = 0xffffffffu;
    while (n--) {
        crc ^= *data++;
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
    }
    return crc ^ 0xffffffffu;
}
bool pip_key_encode(uint8_t out[PIP_KEY_RECORD], const char *key)
{
    if (!out || !key || (key[0] && !pip_stt_key_valid(key))) return false;
    memset(out, 0xff, PIP_KEY_RECORD);
    size_t n = strlen(key);
    if (!n) return true;
    memcpy(out, "PIPKEY01", 8);
    le16(out + 8, (uint16_t)n);
    le16(out + 10, 0);
    le32(out + 12, key_crc((const uint8_t *)key, n));
    memcpy(out + 16, key, n);
    return true;
}
bool pip_key_decode(char out[PIP_STT_KEY_MAX + 1], const uint8_t in[PIP_KEY_RECORD])
{
    if (!out) return false;
    memset(out, 0, PIP_STT_KEY_MAX + 1);
    if (!in || memcmp(in, "PIPKEY01", 8) || in[10] || in[11]) return false;
    size_t n = in[8] | ((size_t)in[9] << 8);
    if (!n || n > PIP_STT_KEY_MAX) return false;
    uint32_t crc = (uint32_t)in[12] | ((uint32_t)in[13] << 8) |
        ((uint32_t)in[14] << 16) | ((uint32_t)in[15] << 24);
    if (crc != key_crc(in + 16, n)) return false;
    for (size_t i = 0; i < n; ++i)
        if (in[16+i] <= 32 || in[16+i] >= 127) return false;
    memcpy(out, in + 16, n);
    return true;
}
