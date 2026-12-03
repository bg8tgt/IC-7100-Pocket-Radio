// 精简 Audio.h：为 helix MP3 解码器提供最小编译接口。
// 原版来自 ESP32-audioI2S，依赖整套 Arduino Audio 框架；本工程只需要
// Decoder 抽象基类（解码器继承它）与空日志宏（解码器 .cpp 未实际调用）。
#pragma once

#include <cstdint>
#include <vector>
#include <algorithm>
#include "ps_ptr.h"
#include "esp_timer.h"

// Arduino 兼容小工具：解码器用 min()/millis()/pgm_read_*。
// ESP32-C3 的常量表在统一地址空间，pgm_read_* 直接解引用即可。
using std::min;
using std::max;
inline uint32_t millis(void) { return (uint32_t)(esp_timer_get_time() / 1000ULL); }
#define pgm_read_word(p) (*(const uint16_t *)(p))
#define pgm_read_byte(p) (*(const uint8_t *)(p))

class Audio;  // 仅作为 Decoder 构造引用的前向声明

// 空壳 Audio：解码器构造时传入引用但从不访问其成员。
class Audio {
  public:
    Audio() = default;
    // 原版 AUDIO_LOG_IMPL 是模板成员；解码器未使用，这里给一个可编译的空实现。
    template <typename... Args>
    static void AUDIO_LOG_IMPL(uint8_t, const char *, int, const char *, const char *, Args &&...) {}
};

// Decoder：MP3Decoder 继承的抽象基类，抽象方法签名与原版保持一致。
class Decoder {
  public:
    virtual ~Decoder() = default;
    virtual bool init() = 0;
    virtual void clear() = 0;
    virtual void reset() = 0;
    virtual bool isValid() = 0;
    virtual int32_t findSyncWord(uint8_t *buf, int32_t nBytes) = 0;
    virtual uint8_t getChannels() = 0;
    virtual uint32_t getSampleRate() = 0;
    virtual uint8_t getBitsPerSample() = 0;
    virtual uint32_t getBitRate() = 0;
    virtual uint32_t getAudioDataStart() = 0;
    virtual uint32_t getAudioFileDuration() = 0;
    virtual uint32_t getOutputSamples() = 0;
    virtual int32_t decode(uint8_t *inbuf, int32_t *bytesLeft, int32_t *outbuf1) = 0;
    virtual void setRawBlockParams(uint8_t, uint32_t, uint8_t, uint32_t, uint32_t) = 0;
    virtual const char *getStreamTitle() { return nullptr; }
    virtual const char *whoIsIt() { return "MP3"; }
    virtual std::vector<uint32_t> getMetadataBlockPicture() = 0;
    virtual const char *arg1() = 0;
    virtual const char *arg2() = 0;
    virtual int32_t val1() = 0;
    virtual int32_t val2() = 0;

  protected:
    explicit Decoder(Audio &audioRef) : audio(audioRef) {}
    Audio &audio;

  private:
    Decoder() = delete;
};

// 解码器 .cpp/.h 引用的辅助宏（原版在 Audio.h 内，这里给空定义避免编译错误）
#define AUDIO_LOG_ERROR(fmt, ...) ((void)0)
#define AUDIO_LOG_WARN(fmt, ...)  ((void)0)
#define AUDIO_LOG_INFO(fmt, ...)  ((void)0)
#define AUDIO_LOG_DEBUG(fmt, ...) ((void)0)
#define AUDIO_LOG_VERBOSE(fmt, ...) ((void)0)
