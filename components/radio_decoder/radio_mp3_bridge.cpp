// radio_mp3_bridge.cpp - C 接口到 helix MP3 解码器的适配。
#include "radio_mp3_bridge.h"
#include "mp3_decoder.h"
#include <new>

struct radio_mp3_s {
    Audio host;                 // 空壳宿主，仅满足 Decoder 构造签名
    MP3Decoder dec;
    bool info_pending;
    uint32_t rate;
    uint8_t channels;
    uint32_t kbps;
    int32_t scratch[1152 * 2];  // MPEG1 Layer3 单帧最大 1152 样本 x 2 声道

    radio_mp3_s() : dec(host), info_pending(false), rate(0), channels(2), kbps(0) {}
};

radio_mp3_t *radio_mp3_create(void)
{
    radio_mp3_t *h = new (std::nothrow) radio_mp3_s();
    if (h == nullptr) return nullptr;
    if (!h->dec.init()) {
        delete h;
        return nullptr;
    }
    return h;
}

void radio_mp3_destroy(radio_mp3_t *h)
{
    delete h;
}

int radio_mp3_find_sync(radio_mp3_t *h, uint8_t *buf, int len)
{
    return h ? h->dec.findSyncWord(buf, len) : -1;
}

bool radio_mp3_decode(radio_mp3_t *h, uint8_t *in, int32_t *bytes_left,
                      int16_t *pcm, size_t pcm_cap, size_t *out_samples)
{
    *out_samples = 0;
    if (h == nullptr) return false;

    const int32_t st = h->dec.decode(in, bytes_left, h->scratch);
    if (st != MP3Decoder::MP3_NONE) return false;  // UNDERFLOW / BAD / ERR

    const int samps = h->dec.getOutputSamples();
    const int ch = h->dec.getChannels();
    const size_t total = (size_t)samps * (ch > 0 ? (size_t)ch : 2);
    if (total == 0 || total > pcm_cap) return false;

    // helix 输出为 int32，样本值在高 16 位（int16<<16）。
    for (size_t i = 0; i < total; ++i) {
        pcm[i] = (int16_t)(h->scratch[i] >> 16);
    }
    *out_samples = total;

    const uint32_t sr = h->dec.getSampleRate();
    if (sr > 0 && (!h->rate || sr != h->rate || (uint8_t)ch != h->channels)) {
        h->rate = sr;
        h->channels = (uint8_t)ch;
        h->kbps = h->dec.getBitRate() / 1000;
        h->info_pending = true;
    }
    return true;
}

bool radio_mp3_info(radio_mp3_t *h, uint32_t *rate, uint8_t *channels,
                    uint32_t *kbps)
{
    if (h == nullptr || !h->info_pending) return false;
    *rate = h->rate;
    *channels = h->channels;
    *kbps = h->kbps;
    h->info_pending = false;
    return true;
}
