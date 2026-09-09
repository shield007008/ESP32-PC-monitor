// 待机页：萌系大眼睛（眨眼 + 视线游移 + 呼吸 + 倾斜跟随）
// 顶部电池弧（固定）+ 时钟/天气（跟随倾斜）+ 底部页点（固定）
#include "ui_pages.h"
#include "ui_manager.h"
#include "pc_link.h"
#include "bsp_imu.h"
#include "esp_random.h"
#include "esp_timer.h"
#include <math.h>
#include <stdio.h>

static lv_obj_t *s_scr;
static lv_obj_t *s_eye_l, *s_eye_r;
static lv_obj_t *s_batt_arc;     // 顶部电池弧（不随倾斜移动）
static lv_obj_t *s_chg;          // 充电图标（电池弧下方居中，充电时显示）
static lv_obj_t *s_time;         // 时钟（横向，随倾斜）
static lv_obj_t *s_wx_box;       // 天气容器（图标+温度并排，随倾斜）
static lv_obj_t *s_wx_icon;      // 天气图标（40px 图标字体）
static lv_obj_t *s_wx_temp;      // 温度数字（36px，与时钟同字体）
static lv_obj_t *s_dots[4];      // 底部页点（固定）
static int s_last_min = -1;

static int64_t s_next_blink = 0;
static int64_t s_blink_start = -1;
static int64_t s_next_look = 0;
static int s_look_x, s_look_y;
static int s_breath;
static float s_tilt_x, s_tilt_y;   // 倾斜像素偏移

static const int EYE_W = 132;
static const int EYE_H = 72;
static const int EYE_CY = -30;
static const int EYE_DX = 84;   // 左右眼距中心

static void set_eye_height(int64_t now)
{
    int eh = EYE_H;
    if (s_blink_start >= 0) {
        int64_t t = now - s_blink_start;
        if (t > 340) {
            s_blink_start = -1;
            s_next_blink = now + 2000 + esp_random() % 3000;
        } else {
            float k = (t < 170) ? 1.0f - t / 170.0f : (t - 170) / 170.0f;
            eh = (int)(8 + (EYE_H - 8) * k);
        }
    }
    int y = EYE_CY + s_look_y / 2 + s_breath;
    lv_obj_set_size(s_eye_l, EYE_W, eh);
    lv_obj_set_size(s_eye_r, EYE_W, eh);
    lv_obj_align_to(s_eye_l, s_scr, LV_ALIGN_CENTER, -EYE_DX + s_look_x + (int)s_tilt_x, y + (int)s_tilt_y);
    lv_obj_align_to(s_eye_r, s_scr, LV_ALIGN_CENTER,  EYE_DX + s_look_x + (int)s_tilt_x, y + (int)s_tilt_y);
}

// WMO 天气码 → 图标（font_weather_40 字符集）
static const char *wmo_icon(int code)
{
    if (code == 0)  return "\xE2\x98\x80";       // ☀ 晴
    if (code <= 2)  return "\xE2\x9B\x85";       // ⛅ 局部多云
    if (code == 3 || code == 45 || code == 48) return "\xE2\x98\x81";  // ☁ 阴/雾
    if ((code >= 51 && code <= 67) || (code >= 80 && code <= 82)) return "\xE2\x98\x82";  // ☂ 雨
    if ((code >= 71 && code <= 77) || code == 85 || code == 86) return "\xE2\x9D\x84";   // ❄ 雪
    if (code >= 95) return "\xE2\x9B\x88";       // ⛈ 雷雨
    return "\xE2\x98\x81";
}

lv_obj_t *ui_idle_create(void)
{
    s_scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_scr, UI_COLOR_BG, 0);
    lv_obj_clear_flag(s_scr, LV_OBJ_FLAG_SCROLLABLE);

    // 眼睛（圆角矩形，白色）
    for (int i = 0; i < 2; i++) {
        lv_obj_t *e = lv_obj_create(s_scr);
        lv_obj_set_style_bg_color(e, UI_COLOR_TEXT, 0);
        lv_obj_set_style_border_width(e, 0, 0);
        lv_obj_set_style_radius(e, LV_RADIUS_CIRCLE, 0);
        lv_obj_clear_flag(e, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_size(e, EYE_W, EYE_H);
        if (i == 0) s_eye_l = e; else s_eye_r = e;
    }
    set_eye_height(0);

    // 顶部电池弧：与屏幕同心（贴合圆屏曲率、距边缘 1px），四分之一圆（225°→315°）
    s_batt_arc = lv_arc_create(s_scr);
    lv_obj_set_size(s_batt_arc, 464, 464);
    lv_obj_center(s_batt_arc);
    lv_arc_set_bg_angles(s_batt_arc, 225, 315);
    lv_arc_set_range(s_batt_arc, 0, 100);
    lv_arc_set_value(s_batt_arc, 0);
    lv_obj_set_style_arc_width(s_batt_arc, 10, 0);
    lv_obj_set_style_arc_width(s_batt_arc, 10, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(s_batt_arc, lv_color_hex(0x0E3B22), 0);
    lv_obj_set_style_arc_color(s_batt_arc, lv_color_hex(0x00E676), LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(s_batt_arc, true, 0);
    lv_obj_set_style_arc_rounded(s_batt_arc, true, LV_PART_INDICATOR);
    lv_obj_remove_style(s_batt_arc, NULL, LV_PART_KNOB);
    lv_obj_set_style_bg_opa(s_batt_arc, 0, 0);
    lv_obj_clear_flag(s_batt_arc, LV_OBJ_FLAG_CLICKABLE);

    // 充电图标：电池弧下方居中，20px ⚡（充电中显示，绿色呼应电量弧）
    s_chg = lv_label_create(s_scr);
    lv_obj_set_style_text_font(s_chg, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(s_chg, lv_color_hex(0x00E676), 0);
    lv_label_set_text(s_chg, LV_SYMBOL_CHARGE);
    lv_obj_align(s_chg, LV_ALIGN_CENTER, 0, -196);
    lv_obj_add_flag(s_chg, LV_OBJ_FLAG_HIDDEN);

    // 天气（图标 + 温度并排，眼睛下方居中）
    // 图标 40px 图标字体；温度 36px montserrat（与时钟同字体）
    s_wx_box = lv_obj_create(s_scr);
    lv_obj_set_size(s_wx_box, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(s_wx_box, 0, 0);
    lv_obj_set_style_border_width(s_wx_box, 0, 0);
    lv_obj_set_style_pad_all(s_wx_box, 0, 0);
    lv_obj_set_style_pad_column(s_wx_box, 12, 0);
    lv_obj_set_flex_flow(s_wx_box, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_wx_box, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_clear_flag(s_wx_box, LV_OBJ_FLAG_SCROLLABLE);

    s_wx_icon = lv_label_create(s_wx_box);
    lv_obj_set_style_text_font(s_wx_icon, &font_weather_40, 0);
    lv_obj_set_style_text_color(s_wx_icon, UI_COLOR_TEXT, 0);
    lv_label_set_text(s_wx_icon, "");

    s_wx_temp = lv_label_create(s_wx_box);
    lv_obj_set_style_text_font(s_wx_temp, &lv_font_montserrat_36, 0);
    lv_obj_set_style_text_color(s_wx_temp, UI_COLOR_TEXT, 0);
    lv_label_set_text(s_wx_temp, "");
    lv_obj_align(s_wx_box, LV_ALIGN_CENTER, 0, 98);

    // 时钟（页点上方横向居中，36px，随倾斜）
    s_time = lv_label_create(s_scr);
    lv_obj_set_style_text_font(s_time, &lv_font_montserrat_36, 0);
    lv_obj_set_style_text_color(s_time, UI_COLOR_TEXT, 0);
    lv_label_set_text(s_time, "--:--");
    lv_obj_align(s_time, LV_ALIGN_CENTER, 0, 178);

    // 底部页点：4 页环形指示，沿圆屏弧线排列，距边缘 1px（固定，不随倾斜）
    // 半径 227（dot 半径 5 + 1px 边距），±18°/±6°
    static const int dot_x[4] = { -70, -24, 24, 70 };
    static const int dot_y[4] = { 216, 226, 226, 216 };
    for (int i = 0; i < 4; i++) {
        lv_obj_t *d = lv_obj_create(s_scr);
        lv_obj_set_size(d, 10, 10);
        lv_obj_set_style_radius(d, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(d, UI_COLOR_DOT_OFF, 0);
        lv_obj_set_style_border_width(d, 0, 0);
        lv_obj_align(d, LV_ALIGN_CENTER, dot_x[i], dot_y[i]);
        s_dots[i] = d;
    }

    s_next_blink = esp_timer_get_time() / 1000 + 1500;
    s_next_look = esp_timer_get_time() / 1000 + 2000;
    return s_scr;
}

void ui_idle_tick(void)
{
    int64_t now = esp_timer_get_time() / 1000;

    // 眨眼
    if (s_blink_start < 0 && now >= s_next_blink) {
        s_blink_start = now;
    }
    // 视线
    if (now >= s_next_look) {
        s_look_x = (int)(esp_random() % 61) - 30;
        s_look_y = (int)(esp_random() % 21) - 10;
        s_next_look = now + 2400 + esp_random() % 3600;
    }
    // 呼吸
    s_breath = (int)(sinf(now / 1400.0f * 3.14159f) * 3);

    // 倾斜跟随（±22px 满偏）
    float tdx, tdy;
    if (bsp_imu_tilt(&tdx, &tdy)) {
        if (tdx > 1) tdx = 1;
        if (tdx < -1) tdx = -1;
        if (tdy > 1) tdy = 1;
        if (tdy < -1) tdy = -1;
        s_tilt_x = tdx * 22;
        s_tilt_y = tdy * 22;
    }

    set_eye_height(now);
    lv_obj_align(s_wx_box, LV_ALIGN_CENTER, (int)s_tilt_x, 98 + (int)s_tilt_y);
    lv_obj_align(s_time, LV_ALIGN_CENTER, (int)s_tilt_x, 178 + (int)s_tilt_y);

    // 时钟（分钟变化才刷新）
    int h, m, s;
    if (ui_get_local_time(&h, &m, &s) && (h * 60 + m) != s_last_min) {
        s_last_min = h * 60 + m;
        lv_label_set_text_fmt(s_time, "%02d:%02d", h, m);
    }

    // 电池弧（低电量变红）+ 充电图标显隐
    int b = g_model.batt_pct;
    if (b >= 0) {
        lv_arc_set_value(s_batt_arc, b);
        lv_obj_set_style_arc_color(s_batt_arc,
                                  b > 20 ? lv_color_hex(0x00E676) : UI_COLOR_DANGER,
                                  LV_PART_INDICATOR);
    }
    if (g_model.charging) {
        lv_obj_clear_flag(s_chg, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_chg, LV_OBJ_FLAG_HIDDEN);
    }

    // 天气（5s 刷新一次检查；图标 40px 字体 + 温度 montserrat_36 与时钟统一）
    static int64_t last_wx = 0;
    if (g_model.weather.valid && now - last_wx > 5000) {
        last_wx = now;
        lv_label_set_text(s_wx_icon, wmo_icon(g_model.weather.code));
        lv_label_set_text_fmt(s_wx_temp, "%d\xC2\xB0",
                              (int)(g_model.weather.temp + 0.5f));
    }

    // 页点：当前页高亮
    int pos = ui_ring_pos();
    for (int i = 0; i < 4; i++) {
        lv_obj_set_style_bg_color(s_dots[i], i == pos ? UI_COLOR_DOT_ON : UI_COLOR_DOT_OFF, 0);
    }
}
