#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// ES7210 双麦克风采集（I2S slave，16kHz/16bit），供 CODING 语音输入
// 一次性初始化，start/stop 控制启停（音频经 pc_link_send_audio 二进制帧发往 PC）

// 启动采集：初始化 ES7210 + I2S RX + 发送任务（幂等）
esp_err_t bsp_audio_start(void);

// 停止采集：停发帧、关 I2S、ES7210 下电（幂等）
esp_err_t bsp_audio_stop(void);

// 采集是否进行中
bool bsp_audio_is_running(void);

// 暂停/恢复：暂停=继续采集但丢弃（不发送），恢复=继续发送
void bsp_audio_set_paused(bool paused);

#ifdef __cplusplus
}
#endif
