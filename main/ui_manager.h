#pragma once
#include "lvgl.h"
#include "pc_link.h"

#ifdef __cplusplus
extern "C" {
#endif

// 主题色（科技感：纯黑底 + 电光青）
#define UI_COLOR_BG      lv_color_hex(0x000000)
#define UI_COLOR_ACCENT  lv_color_hex(0x00E5FF)
#define UI_COLOR_ACCENT2 lv_color_hex(0x0A4A55)   // 暗青（底弧）
#define UI_COLOR_TEXT    lv_color_hex(0xFFFFFF)
#define UI_COLOR_DIM     lv_color_hex(0x9AA5AD)
#define UI_COLOR_WARN    lv_color_hex(0xFFC845)
#define UI_COLOR_DANGER  lv_color_hex(0xFF4455)
#define UI_COLOR_GAME_ACCENT lv_color_hex(0xFF4455)   // GAME 页红色强调
#define UI_COLOR_GAME_WARN  lv_color_hex(0xFF8844)   // GAME 页中温橙
#define UI_COLOR_MUSIC   lv_color_hex(0x9BA832)    // MUSIC 页橄榄绿
#define UI_COLOR_MUSIC2  lv_color_hex(0x363A10)    // 暗橄榄（底弧）
#define UI_COLOR_CODING  lv_color_hex(0xC0A0E0)    // CODING 页淡紫
#define UI_COLOR_CODING2 lv_color_hex(0x4A3A66)    // 暗紫（按钮底）
#define UI_COLOR_DOT_ON  lv_color_hex(0xFFB74D)    // 页点-当前页（淡橙）
#define UI_COLOR_DOT_OFF lv_color_hex(0x4A3722)    // 页点-非当前页

// 占用/温度 → 颜色
static inline lv_color_t ui_load_color(float v)
{
    if (v >= 85) return UI_COLOR_DANGER;
    if (v >= 65) return UI_COLOR_WARN;
    return UI_COLOR_ACCENT;
}
static inline lv_color_t ui_temp_color(float t)
{
    if (t >= 80) return UI_COLOR_DANGER;
    if (t >= 65) return UI_COLOR_WARN;
    return UI_COLOR_ACCENT;
}

// 场景管理
void ui_init(void);
void ui_set_pc_scene(pc_scene_t s);      // 通信层调用
void ui_button_event(bool short_press);  // 按键短按（切页）
void ui_manager_tick(void);              // 200ms 心跳：待机页自动息屏
void ui_set_screen_off(bool off);        // 息屏/亮屏（超时自动息屏/普通唤醒）
void ui_set_screen_off_ex(bool off, bool manual);  // manual=true 的息屏为"粘性"：场景切换不自动唤醒，仅用户交互唤醒
void ui_set_screen_off_src(bool off, bool manual, const char *src);  // 带来源标签（诊断：谁点亮了屏幕）
bool ui_screen_is_off(void);

// 当前页在环形顺序（CODING→WEB→IDLE→GAME→MUSIC）中的位置 0..4
int ui_ring_pos(void);

// 手势锁：lock=true 期间屏蔽左右滑动切页（弹窗/滑块等交互期调用，防手势误触切页）
void ui_gesture_lock(bool lock);

// 触摸假唤醒计数（NVS "wakelog"/fwcnt）：连续触摸唤醒但无任何交互 → 深睡熔断禁触摸唤醒。
// 真实用户操作（BOOT/电源键、上电）经 ui_fake_wake_reset 清零解除熔断
uint8_t ui_fake_wake_count(void);
void ui_fake_wake_note(void);
void ui_fake_wake_reset(void);

// 本地时间：优先 SNTP 系统时钟，其次 PC 推送时间
bool ui_get_local_time(int *h, int *m, int *s);

#define UI_BRIGHTNESS_PCT 50            // 全局亮度（防烧屏）
#define UI_IDLE_SLEEP_MS (15 * 60 * 1000)  // 待机页自动息屏时长

#ifdef __cplusplus
}
#endif
