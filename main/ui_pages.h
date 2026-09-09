#pragma once
#include "lvgl.h"

// 自定义大号字体（Consolas Bold 72px，等宽数字不抖动）
LV_FONT_DECLARE(font_consolas_72);
// 天气图标字体（Segoe UI Symbol：☀☁⛅☂⛈❄ + °）
LV_FONT_DECLARE(font_weather_40);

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

lv_obj_t *ui_music_create(void);
void ui_music_tick(void);

#ifdef __cplusplus
}
#endif
