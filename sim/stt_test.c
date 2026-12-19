#include "stt.h"
#include "recorder.h"
#include <assert.h>
#include <string.h>
#include <stdio.h>
static unsigned le32(const uint8_t *p) { return (unsigned)p[0] | (unsigned)p[1]<<8 | (unsigned)p[2]<<16 | (unsigned)p[3]<<24; }
int main(void)
{
    assert(!pip_stt_key_valid(NULL));
    assert(!pip_stt_key_valid(""));
    assert(!pip_stt_key_valid("bad key"));
    assert(!pip_stt_key_valid("bad\nkey"));
    assert(pip_stt_key_valid("example-test-key"));
    char key[PIP_STT_KEY_MAX+2];
    memset(key, 'a', sizeof key);
    key[PIP_STT_KEY_MAX] = 0;
    assert(pip_stt_key_valid(key)); key[PIP_STT_KEY_MAX] = 'a'; key[PIP_STT_KEY_MAX+1] = 0;
    assert(!pip_stt_key_valid(key));
    uint8_t wav[44];
    assert(!pip_stt_wav_header(wav, 0));
    assert(!pip_stt_wav_header(wav, PIP_REC_RATE*PIP_REC_MAX_MS/1000+1));
    assert(pip_stt_wav_header(wav, 16000));
    assert(!memcmp(wav, "RIFF", 4) && !memcmp(wav+8, "WAVEfmt ", 8) && !memcmp(wav+36, "data", 4));
    assert(le32(wav+4)==32036 && le32(wav+24)==16000 && le32(wav+28)==32000 && le32(wav+40)==32000);
    assert(wav[20]==1 && wav[22]==1 && wav[32]==2 && wav[34]==16);
    char out[4]; pip_stt_text_copy(out, sizeof out, "Привет");
    assert(!strcmp(out, "П"));
    char other[16]; pip_stt_text_copy(other, sizeof other, "Привет");
    assert(!strcmp(other, "Привет"));
    /* Known CRC32 vector, shared with the web flasher test. */
    uint8_t record[PIP_KEY_RECORD];
    char decoded[PIP_STT_KEY_MAX + 1];
    assert(pip_key_encode(record, "123456789"));
    assert(memcmp(record, "PIPKEY01", 8) == 0);
    assert(record[8] == 9 && record[9] == 0 && record[10] == 0 && record[11] == 0);
    assert(le32(record + 12) == 0xcbf43926u);
    assert(memcmp(record + 16, "123456789", 9) == 0 && record[25] == 0xff);
    assert(pip_key_decode(decoded, record) && !strcmp(decoded, "123456789"));
    record[16] ^= 1;
    assert(!pip_key_decode(decoded, record) && !decoded[0]);
    assert(!pip_key_encode(record, "bad key"));
    assert(pip_key_encode(record, ""));
    assert(!pip_key_decode(decoded, record) && !decoded[0]);
    char max_key[PIP_STT_KEY_MAX + 1];
    memset(max_key, 'x', PIP_STT_KEY_MAX); max_key[PIP_STT_KEY_MAX] = 0;
    assert(pip_key_encode(record, max_key));
    assert(pip_key_decode(decoded, record) && !strcmp(decoded, max_key));
    record[9] = 1;
    assert(!pip_key_decode(decoded, record) && !decoded[0]);
    pip_stt_init();
    pip_stt_snapshot_t st;
    assert(!pip_stt_start()); pip_stt_snapshot(&st); assert(st.error==PIP_STT_ERR_KEY);
    assert(!pip_stt_set_key("invalid key"));
    assert(pip_stt_set_key("example-key"));
    assert(!pip_stt_start()); pip_stt_snapshot(&st); assert(st.key_set && st.error==PIP_STT_ERR_UNAVAILABLE);
    pip_stt_cancel(); pip_stt_snapshot(&st); assert(st.state==PIP_STT_IDLE && st.key_set);
    assert(pip_stt_set_key("")); pip_stt_snapshot(&st); assert(!st.key_set);
    pip_chat_snapshot_t llm;
    assert(!pip_chat_start()); pip_chat_snapshot(&llm); assert(llm.error==PIP_STT_ERR_KEY);
    assert(!pip_chat_set_key("invalid key"));
    assert(pip_chat_set_key("dummy-deepseek-key"));
    pip_chat_snapshot(&llm); assert(llm.key_set && llm.state==PIP_STT_IDLE);
    pip_stt_snapshot(&st); assert(!st.key_set); /* independent credentials */
    assert(!pip_chat_start()); pip_chat_snapshot(&llm); assert(llm.error==PIP_STT_ERR_UNAVAILABLE);
    pip_chat_cancel(); pip_chat_snapshot(&llm); assert(llm.key_set && llm.state==PIP_STT_IDLE);
    assert(pip_stt_set_key("dummy-stt-key"));
    assert(pip_chat_set_key("")); pip_chat_snapshot(&llm); assert(!llm.key_set);
    pip_stt_snapshot(&st); assert(st.key_set);
    puts("STT and DeepSeek credential contracts passed");
}

