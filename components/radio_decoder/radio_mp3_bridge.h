// radio_mp3_bridge.h - C 接口桥接 helix C++ MP3 解码器。
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct radio_mp3_s radio_mp3_t;

radio_mp3_t *radio_mp3_create(void);
void radio_mp3_destroy(radio_mp3_t *h);

// 在 buf 中查找 MP3 同步字，返回偏移；-1 表示未找到。
int radio_mp3_find_sync(radio_mp3_t *h, uint8_t *buf, int len);

// 解码一帧。in/out 均为调用方缓冲。
//   in        : 输入（已对齐到同步字）
//   bytes_left: 输入/输出，输入字节数 → 解码后剩余字节数
//   pcm       : 输出 int16 交错 PCM
//   pcm_cap   : pcm 可容纳的 int16 样本数
//   out_samples: 输出样本数（样本数=帧采样*声道）
// 返回 true 表示本帧产出 PCM。
bool radio_mp3_decode(radio_mp3_t *h, uint8_t *in, int32_t *bytes_left,
                      int16_t *pcm, size_t pcm_cap, size_t *out_samples);

// 流信息（首帧/变化后置位）。
bool radio_mp3_info(radio_mp3_t *h, uint32_t *rate, uint8_t *channels,
                    uint32_t *kbps);

#ifdef __cplusplus
}
#endif
