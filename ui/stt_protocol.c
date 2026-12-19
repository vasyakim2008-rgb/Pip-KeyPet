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

static uint16_t get16(const uint8_t *p) { return (uint16_t)p[0] | ((uint16_t)p[1] << 8); }
static uint32_t get32(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }
bool pip_tts_wav_parse(const uint8_t *wav, size_t length, size_t *offset, size_t *samples)
{
    if (!wav || !offset || !samples || length < 44 || length > PIP_TTS_CAP ||
        memcmp(wav, "RIFF", 4) || memcmp(wav+8, "WAVE", 4)) return false;
    uint32_t riff = get32(wav+4);
    /* Deepgram batch WAV can use a 0x7fff0000 data-length placeholder.
       Use the actual, bounded HTTP length only with known placeholder sizes. */
    bool unknown_riff = riff == 0xffffffffu || riff == 0x7fff0000u ||
        riff == 0x7fff0024u || riff == 0x7fffffffu || riff == 0;
    if (!unknown_riff && (riff < 36 || (uint64_t)riff + 8 > length)) return false;
    size_t end = unknown_riff ? length : (size_t)riff + 8;
    bool fmt = false;
    for (size_t i = 12; i + 8 <= end;) {
        uint32_t n = get32(wav+i+4);
        size_t body = i+8;
        if (!memcmp(wav+i, "data", 4)) {
            bool unknown_data = n == 0xffffffffu || n == 0x7fff0000u || n == 0x7fffffffu || n == 0;
            size_t bytes = unknown_riff && unknown_data ? end - body : (size_t)n;
            if (!fmt || !bytes || (bytes & 1u) || bytes > end-body ||
                bytes/2 > PIP_TTS_RATE * PIP_TTS_MAX_SECONDS) return false;
            *offset = body; *samples = bytes/2; return true;
        }
        if ((size_t)n > end-body) return false;
        if (!memcmp(wav+i,"fmt ",4)) {
            if (n < 16 || get16(wav+body) != 1 || get16(wav+body+2) != 1 ||
                get32(wav+body+4) != PIP_TTS_RATE || get32(wav+body+8) != PIP_TTS_RATE*2u ||
                get16(wav+body+12) != 2 || get16(wav+body+14) != 16) return false;
            fmt = true;
        }
        size_t padded = (size_t)n + (n & 1u);
        if (padded > end-body) return false;
        i = body+padded;
    }
    return false;
}

void pip_chat_history_push(pip_chat_history_t *h, const char *question, const char *answer)
{
    if (!h || !question || !question[0] || !answer || !answer[0]) return;
    if (h->count >= PIP_DIALOG_HISTORY_PAIRS) {
        memmove(h->pairs, h->pairs+1, (PIP_DIALOG_HISTORY_PAIRS-1u)*sizeof h->pairs[0]);
        h->count = PIP_DIALOG_HISTORY_PAIRS-1u;
    }
    pip_chat_pair_t *p = &h->pairs[h->count++];
    memset(p, 0, sizeof *p);
    pip_stt_text_copy(p->question, sizeof p->question, question);
    pip_stt_text_copy(p->answer, sizeof p->answer, answer);
}
