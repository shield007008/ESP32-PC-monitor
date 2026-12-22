// GrokBot 表情动画播放器（参考 github.com/Ocean-lhy/Stopwatch-GrokBot 的 GBZ1 atlas 格式）
// atlas：400x400、16 级灰度、帧间 XOR + zlib 压缩、60fps 烘焙（tools/grokbot/bake2.mjs step(1)）
// 播放：独立任务 60fps，miniz(ROM tinfl) 解压 → XOR 重建 → pair-LUT 展开 RGB565 直写 canvas 缓冲
// 循环：start_frame 起正放 → 末帧倒放（XOR 反推）→ 回 start_frame 再正放（ping-pong，同原项目）
#pragma once
#include "lvgl.h"
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    GROKBOT_CLIP_IDLE = 0,        // 待机表情（原"眼睛"）
    GROKBOT_CLIP_LISTENING = 1,   // 聆听表情（原 CODING 页麦克风图标）
} grokbot_clip_t;

// 初始化 atlas + 启动 60fps 播放任务（app_main 里调用一次）
void grokbot_init(void);

// 创建 400x400 或 440x440 动画画布，各自使用 PSRAM 像素缓冲
lv_obj_t *grokbot_canvas_create(lv_obj_t *parent, bool enlarged);

// 页面载入：指定当前显示画布 + 动画（ui_manager.load_scene 调用）
void grokbot_set_view(lv_obj_t *cv, grokbot_clip_t c);

// 播放开关（当前页可见且亮屏时开；切页/息屏关，省 CPU）
void grokbot_play(bool en);

// 暂停并回到起始帧（待机页 PC 3min 无键鼠输入时定格初始表情；恢复播放从起始帧继续）
void grokbot_pause_at_start(void);

// 切换动画（CODING 页：录音中=LISTENING，空闲=IDLE）
void grokbot_set_clip(grokbot_clip_t c);

#ifdef __cplusplus
}
#endif
