// 精简 ps_ptr：替代 Arduino 版 psram_unique_ptr.hpp。
// 目标芯片 ESP32-C3 无 PSRAM，统一使用内部 SRAM calloc/free。
// 仅实现 helix MP3 解码器实际用到的接口：alloc/valid/reset/clear/get/operator->/operator*。
#pragma once

#include <cstdlib>
#include <cstring>
#include <cstddef>
#include <cstdarg>
#include <cstdio>

template <typename T>
class ps_ptr {
  public:
    ps_ptr() = default;
    ~ps_ptr() { free(ptr_); }

    // 禁止拷贝，避免重复释放（解码器只持有数组内成员，不拷贝）
    ps_ptr(const ps_ptr &) = delete;
    ps_ptr &operator=(const ps_ptr &) = delete;

    // 解码器传入名字仅用于 Arduino 版调试，这里忽略。
    T *alloc(const char * /*name*/ = nullptr) {
        if (ptr_ == nullptr) {
            ptr_ = static_cast<T *>(calloc(1, sizeof(T)));
        }
        return ptr_;
    }

    // 语义必须和 Arduino 原版一致：clear() 是“清零内容但保留分配”，
    // reset() 才是“释放内存”。移植时若写反，MP3Decoder::init() 里的
    // clear() 会把 m_FrameHeader 等指针全部置空，解码第一帧必崩。
    void reset() {
        free(ptr_);
        ptr_ = nullptr;
    }

    void clear() {
        if (ptr_) std::memset(ptr_, 0, sizeof(T));
    }

    bool valid() const { return ptr_ != nullptr; }
    T *get() const { return ptr_; }

    // 解码器对 ps_ptr<char> 用它存版本字符串（原版是 std::string 语义）。
    void assign(const char *s) {
        reset();  // 字符串重新赋值要先释放旧缓冲
        if (s) {
            const size_t n = std::strlen(s) + 1;
            ptr_ = static_cast<T *>(calloc(n, sizeof(T)));
            if (ptr_) std::memcpy(ptr_, s, n);
        }
    }

    // 追加格式化字符串（原版 ps_ptr<char> 支持，解码器 arg1() 用它拼层名）
    void appendf(const char *fmt, ...) {
        char buf[64];
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(buf, sizeof(buf), fmt, ap);
        va_end(ap);
        const char *old = ptr_ ? ptr_ : "";
        char joined[128];
        snprintf(joined, sizeof(joined), "%s%s", old, buf);
        assign(joined);
    }

    T *operator->() const { return ptr_; }
    T &operator*() const { return *ptr_; }

  private:
    T *ptr_ = nullptr;
};
