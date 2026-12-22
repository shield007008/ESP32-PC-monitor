#pragma once
#include "lvgl.h"

// 自定义大号字体（Consolas Bold 72px，等宽数字不抖动）
LV_FONT_DECLARE(font_consolas_72);
// 天气图标字体（Segoe UI Symbol：☀☁⛅☂⛈❄ + °）
LV_FONT_DECLARE(font_weather_40);
// 中文字体（等线 Bold，完整 GB2312 + 常用符号，tools/gen_cn_font.js 生成）
LV_FONT_DECLARE(font_cn_32);
LV_FONT_DECLARE(font_cn_16);
// 西文/数字粗体（Montserrat Bold，替换细体内置字体；仅纯图标标签用内置符号字体）
LV_FONT_DECLARE(font_bold_16);
LV_FONT_DECLARE(font_bold_20);
LV_FONT_DECLARE(font_bold_24);
LV_FONT_DECLARE(font_bold_28);
LV_FONT_DECLARE(font_bold_32);
LV_FONT_DECLARE(font_bold_36);

#ifdef __cplusplus
extern "C" {
#endif

lv_obj_t *ui_game_create(void);
void ui_game_tick(void);   // 200ms 数据刷新
void ui_game_update(void); // 数据到达/超时后调用

lv_obj_t *ui_clock_create(void);
void ui_clock_tick(void);

lv_obj_t *ui_idle_create(void);
void ui_idle_tick(void);
lv_obj_t *ui_idle_canvas(void);   // 待机页 GrokBot 动画画布

lv_obj_t *ui_music_create(void);
void ui_music_tick(void);

lv_obj_t *ui_coding_create(void);
void ui_coding_tick(void);
void ui_coding_key(void);   // BOOT 键短按（CODING 页=开关语音输入）
void ui_coding_voice_ready(void);
void ui_coding_voice_off(void);   // 统一关停语音采集（息屏/断链/深睡前调用）
lv_obj_t *ui_coding_canvas(void);   // CODING 页 GrokBot 动画画布

#ifdef __cplusplus
}
#endif
