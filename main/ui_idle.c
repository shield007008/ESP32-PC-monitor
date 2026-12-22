// 待机页：GrokBot idle 表情动画（60fps，参考 Stopwatch-GrokBot）
// 顶部电池弧（固定）+ 时钟/天气（跟随倾斜）+ 底部页点（固定）
#include "ui_pages.h"
#include "ui_manager.h"
#include "pc_link.h"
#include "bsp_imu.h"
#include "bsp_display.h"
#include "grokbot_player.h"
#include "esp_timer.h"
#include <stdio.h>

#define IDLE_LINK_TIMEOUT_MS 5000   // PC 心跳超时判定

static lv_obj_t *s_scr;
static lv_obj_t *s_face;          // GrokBot 动画画布（先创建垫底，后续元素叠加其上）
static lv_obj_t *s_batt_arc;     // 顶部电池弧（不随倾斜移动）
static lv_obj_t *s_chg;          // 充电图标（电池弧下方居中，充电时显示）
static lv_obj_t *s_time;         // 时钟（横向，随倾斜）
static lv_obj_t *s_wx_box;       // 天气容器（图标+温度并排，随倾斜）
static lv_obj_t *s_wx_icon;      // 天气图标（40px 图标字体）
static lv_obj_t *s_wx_temp;      // 温度数字（36px，与时钟同字体）
static lv_obj_t *s_wx_temp_b;    // 温度加粗偏移层
static lv_obj_t *s_link_dot;     // 右侧 PC 连接状态点（蓝=已连接，红=未连接）
static lv_obj_t *s_dots[5];      // 底部页点（固定）
static int s_last_min = -1;
static int s_link_on = 0;

// 亮度调节面板：长按天气图标打开，点遮罩（面板外）关闭并保存
static lv_obj_t *s_bri_mask;    // 全屏半透明遮罩
static lv_obj_t *s_bri_lbl;     // 百分比数字
static lv_obj_t *s_bri_slider;  // 滑块

// 未来三天天气弹窗：点天气图标打开，点遮罩或 3s 无操作自动关闭
static lv_obj_t *s_wx_mask;
static lv_obj_t *s_wx_day_lbl[PC_WEATHER_DAYS];
static lv_obj_t *s_wx_day_lbl_b[PC_WEATHER_DAYS];
static lv_obj_t *s_wx_day_icon[PC_WEATHER_DAYS];
static lv_obj_t *s_wx_day_txt[PC_WEATHER_DAYS];
static lv_obj_t *s_wx_day_txt_b[PC_WEATHER_DAYS];
static lv_obj_t *s_wx_day_temp[PC_WEATHER_DAYS];
static lv_obj_t *s_wx_day_temp_b[PC_WEATHER_DAYS];
static bool s_wx_popup_open = false;
static int64_t s_wx_popup_at = 0;

static float s_tilt_x, s_tilt_y;   // 倾斜像素偏移（时钟/天气跟随）

lv_obj_t *ui_idle_canvas(void)
{
    return s_face;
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

// WMO 天气码 → 简短中文状态
static const char *wmo_text(int code)
{
    if (code == 0) return "晴";
    if (code <= 2) return "多云";
    if (code == 3) return "阴";
    if (code == 45 || code == 48) return "雾";
    if (code == 61 || code == 80 || (code >= 51 && code <= 57)) return "小雨";
    if (code == 63 || code == 81) return "中雨";
    if (code == 65 || code == 82) return "大雨";
    if (code == 66 || code == 67) return "冻雨";
    if ((code >= 71 && code <= 77) || code == 85 || code == 86) return "雪";
    if (code >= 95) return "雷雨";
    return "多云";
}

static int temp_round(float v)
{
    return (int)(v >= 0 ? v + 0.5f : v - 0.5f);
}

// ---- 亮度调节面板 ----

// 滑块拖动：即时预览背光（不写 NVS，关闭面板时统一保存）
static void bri_slider_cb(lv_event_t *e)
{
    int v = lv_slider_get_value(lv_event_get_target(e));
    bsp_display_brightness_set(v);
    lv_label_set_text_fmt(s_bri_lbl, "%d%%", v);
}

// 点遮罩（面板外任意处）：持久化用户亮度并关闭
static void bri_mask_cb(lv_event_t *e)
{
    (void)e;
    bsp_display_brightness_set_user(lv_slider_get_value(s_bri_slider));
    lv_obj_add_flag(s_bri_mask, LV_OBJ_FLAG_HIDDEN);
    ui_gesture_lock(false);   // 恢复切页手势
}

// 打开亮度面板，滑块同步到当前用户设定
static void bri_open_panel(void)
{
    int pct = bsp_display_brightness_get_user();
    lv_slider_set_value(s_bri_slider, pct, LV_ANIM_OFF);
    lv_label_set_text_fmt(s_bri_lbl, "%d%%", pct);
    lv_obj_clear_flag(s_bri_mask, LV_OBJ_FLAG_HIDDEN);
    ui_gesture_lock(true);    // 拖滑块防误触切页
}

// 刷新未来三天天气内容
static void idle_wx_refresh(void)
{
    static const char *day_names[PC_WEATHER_DAYS] = { "今天", "明天", "后天" };
    for (int i = 0; i < PC_WEATHER_DAYS; i++) {
        lv_label_set_text(s_wx_day_lbl[i], day_names[i]);
        lv_label_set_text(s_wx_day_lbl_b[i], day_names[i]);
        const pc_weather_day_t *d = &g_model.weather.daily[i];
        if (d->valid) {
            lv_label_set_text(s_wx_day_icon[i], wmo_icon(d->code));
            lv_label_set_text(s_wx_day_txt[i], wmo_text(d->code));
            lv_label_set_text_fmt(s_wx_day_temp[i], "%d\xC2\xB0/%d\xC2\xB0",
                                  temp_round(d->tmax), temp_round(d->tmin));
        } else {
            lv_label_set_text(s_wx_day_icon[i], "\xE2\x98\x81");
            lv_label_set_text(s_wx_day_txt[i], "暂无数据");
            lv_label_set_text(s_wx_day_temp[i], "--/--");
        }
        lv_label_set_text(s_wx_day_txt_b[i], lv_label_get_text(s_wx_day_txt[i]));
        lv_label_set_text(s_wx_day_temp_b[i], lv_label_get_text(s_wx_day_temp[i]));
    }
}

static void idle_wx_close(void)
{
    if (!s_wx_popup_open) return;
    s_wx_popup_open = false;
    lv_obj_add_flag(s_wx_mask, LV_OBJ_FLAG_HIDDEN);
    ui_gesture_lock(false);
}

static void idle_wx_open(void)
{
    idle_wx_refresh();
    lv_obj_clear_flag(s_wx_mask, LV_OBJ_FLAG_HIDDEN);
    s_wx_popup_open = true;
    s_wx_popup_at = esp_timer_get_time() / 1000;
    ui_gesture_lock(true);
}

static void wx_mask_cb(lv_event_t *e)
{
    (void)e;
    idle_wx_close();   // 点击弹窗外部关闭
}

static void wx_card_cb(lv_event_t *e)
{
    (void)e;
    s_wx_popup_at = esp_timer_get_time() / 1000;   // 弹窗内点击 → 重新计时 3s
}

// 天气图标：单击开未来三天弹窗，长按保留亮度调节
static void wx_box_cb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_CLICKED) {
        idle_wx_open();
    } else if (code == LV_EVENT_LONG_PRESSED) {
        bri_open_panel();
    }
}

lv_obj_t *ui_idle_create(void)
{
    s_scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_scr, UI_COLOR_BG, 0);
    lv_obj_clear_flag(s_scr, LV_OBJ_FLAG_SCROLLABLE);

    // GrokBot idle 动画（400x400，先创建垫在最底层，天气/时钟/页点叠加其上）
    // center(0,-68)：整体略上移；-75 过头上回调（-25→-45→-75→-55）
    s_face = grokbot_canvas_create(s_scr, false);
    lv_obj_align(s_face, LV_ALIGN_CENTER, 0, -68);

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
    // 图标 40px 图标字体；温度 36px 粗体
    // 固定 110x48 保证点击热区稳定（无数据时也能点开三天弹窗）
    s_wx_box = lv_obj_create(s_scr);
    lv_obj_set_size(s_wx_box, 110, 48);
    lv_obj_add_flag(s_wx_box, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_wx_box, wx_box_cb, LV_EVENT_ALL, NULL);   // 单击=三天天气，长按=亮度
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
    lv_obj_set_style_text_font(s_wx_temp, &font_bold_36, 0);
    lv_obj_set_style_text_color(s_wx_temp, UI_COLOR_TEXT, 0);
    lv_label_set_text(s_wx_temp, "");
    lv_obj_add_flag(s_wx_temp, LV_OBJ_FLAG_OVERFLOW_VISIBLE);
    s_wx_temp_b = lv_label_create(s_wx_temp);
    lv_obj_set_style_text_font(s_wx_temp_b, &font_bold_36, 0);
    lv_obj_set_style_text_color(s_wx_temp_b, UI_COLOR_TEXT, 0);
    lv_obj_set_style_bg_opa(s_wx_temp_b, 0, 0);
    lv_obj_align(s_wx_temp_b, LV_ALIGN_TOP_LEFT, 1, 0);
    lv_obj_align(s_wx_box, LV_ALIGN_CENTER, 0, 98);

    // 时钟（页点上方横向居中，32px，随倾斜）
    s_time = lv_label_create(s_scr);
    lv_obj_set_style_text_font(s_time, &font_bold_32, 0);
    lv_obj_set_style_text_color(s_time, UI_COLOR_TEXT, 0);
    lv_label_set_text(s_time, "--:--");
    lv_obj_align(s_time, LV_ALIGN_CENTER, 0, 188);

    // 右侧 PC 连接状态点：居中，蓝=已连接，红=未连接
    s_link_dot = lv_obj_create(s_scr);
    lv_obj_set_size(s_link_dot, 10, 10);
    lv_obj_set_style_radius(s_link_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s_link_dot, UI_COLOR_DANGER, 0);
    lv_obj_set_style_border_width(s_link_dot, 0, 0);
    lv_obj_clear_flag(s_link_dot, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(s_link_dot, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_align(s_link_dot, LV_ALIGN_CENTER, 222, 0);

    // 底部页点：5 页环形指示，沿圆屏弧线排列，距边缘 1px（固定，不随倾斜）
    // 半径 227（dot 半径 5 + 1px 边距），±24°/±12°/0°
    static const int dot_x[5] = { -92, -47, 0, 47, 92 };
    static const int dot_y[5] = { 208, 222, 227, 222, 208 };
    for (int i = 0; i < 5; i++) {
        lv_obj_t *d = lv_obj_create(s_scr);
        lv_obj_set_size(d, 10, 10);
        lv_obj_set_style_radius(d, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(d, UI_COLOR_DOT_OFF, 0);
        lv_obj_set_style_border_width(d, 0, 0);
        lv_obj_align(d, LV_ALIGN_CENTER, dot_x[i], dot_y[i]);
        s_dots[i] = d;
    }

    // 亮度调节面板（常驻隐藏）：全屏遮罩 + 中央卡片，点天气图标打开
    s_bri_mask = lv_obj_create(s_scr);
    lv_obj_set_size(s_bri_mask, LCD_H_RES, LCD_V_RES);
    lv_obj_center(s_bri_mask);
    lv_obj_set_style_bg_color(s_bri_mask, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(s_bri_mask, LV_OPA_70, 0);
    lv_obj_set_style_border_width(s_bri_mask, 0, 0);
    lv_obj_set_style_radius(s_bri_mask, 0, 0);
    lv_obj_clear_flag(s_bri_mask, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_bri_mask, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(s_bri_mask, bri_mask_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *card = lv_obj_create(s_bri_mask);
    lv_obj_set_size(card, 300, 150);
    lv_obj_center(card);
    lv_obj_set_style_bg_color(card, UI_COLOR_BG, 0);
    lv_obj_set_style_border_color(card, UI_COLOR_TEXT, 0);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_radius(card, 24, 0);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_CLICKABLE);   // 卡片内点击不关闭（避免拖滑块误退出）

    lv_obj_t *sun = lv_label_create(card);
    lv_obj_set_style_text_font(sun, &font_weather_40, 0);
    lv_obj_set_style_text_color(sun, UI_COLOR_TEXT, 0);
    lv_label_set_text(sun, "\xE2\x98\x80");           // ☀
    lv_obj_align(sun, LV_ALIGN_TOP_LEFT, 28, 16);

    s_bri_lbl = lv_label_create(card);
    lv_obj_set_style_text_font(s_bri_lbl, &font_bold_36, 0);
    lv_obj_set_style_text_color(s_bri_lbl, UI_COLOR_TEXT, 0);
    lv_label_set_text(s_bri_lbl, "50%");
    lv_obj_align(s_bri_lbl, LV_ALIGN_TOP_RIGHT, -28, 16);

    s_bri_slider = lv_slider_create(card);
    lv_obj_set_width(s_bri_slider, 230);
    lv_obj_align(s_bri_slider, LV_ALIGN_BOTTOM_MID, 0, -18);
    lv_slider_set_range(s_bri_slider, 10, 100);       // 下限 10% 防全黑看不清
    lv_obj_add_event_cb(s_bri_slider, bri_slider_cb, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_set_style_bg_color(s_bri_slider, lv_color_hex(0x3A3A3A), LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_bri_slider, lv_color_hex(0x00E676), LV_PART_INDICATOR);

    // 未来三天天气弹窗（常驻隐藏）：点天气图标打开，点遮罩或 3s 无操作关闭
    s_wx_mask = lv_obj_create(s_scr);
    lv_obj_set_size(s_wx_mask, LCD_H_RES, LCD_V_RES);
    lv_obj_center(s_wx_mask);
    lv_obj_set_style_bg_color(s_wx_mask, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(s_wx_mask, LV_OPA_70, 0);
    lv_obj_set_style_border_width(s_wx_mask, 0, 0);
    lv_obj_set_style_radius(s_wx_mask, 0, 0);
    lv_obj_clear_flag(s_wx_mask, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_wx_mask, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(s_wx_mask, wx_mask_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *wx_card = lv_obj_create(s_wx_mask);
    lv_obj_set_size(wx_card, 320, 270);
    lv_obj_center(wx_card);
    lv_obj_set_style_bg_color(wx_card, UI_COLOR_BG, 0);
    lv_obj_set_style_border_color(wx_card, UI_COLOR_TEXT, 0);
    lv_obj_set_style_border_width(wx_card, 1, 0);
    lv_obj_set_style_radius(wx_card, 24, 0);
    lv_obj_set_style_pad_all(wx_card, 0, 0);   // 子元素坐标直接相对卡片，便于精确留白
    lv_obj_clear_flag(wx_card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(wx_card, wx_card_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *wx_title = lv_label_create(wx_card);
    lv_obj_set_style_text_font(wx_title, &font_cn_16, 0);
    lv_obj_set_style_text_color(wx_title, UI_COLOR_TEXT, 0);
    lv_label_set_text(wx_title, "未来三天");
    lv_obj_align(wx_title, LV_ALIGN_TOP_MID, 0, 16);
    // 位图字库不支持 outline，叠加 1px 偏移同文案实现加粗
    lv_obj_t *wx_title_b = lv_label_create(wx_card);
    lv_obj_set_style_text_font(wx_title_b, &font_cn_16, 0);
    lv_obj_set_style_text_color(wx_title_b, UI_COLOR_TEXT, 0);
    lv_label_set_text(wx_title_b, "未来三天");
    lv_obj_align(wx_title_b, LV_ALIGN_TOP_MID, 1, 16);

    static const int row_cy[PC_WEATHER_DAYS] = { 84, 144, 204 };
    for (int i = 0; i < PC_WEATHER_DAYS; i++) {
        s_wx_day_lbl[i] = lv_label_create(wx_card);
        lv_obj_set_style_text_font(s_wx_day_lbl[i], &font_cn_16, 0);
        lv_obj_set_style_text_color(s_wx_day_lbl[i], UI_COLOR_DIM, 0);
        lv_obj_set_size(s_wx_day_lbl[i], 44, 18);
        lv_obj_align(s_wx_day_lbl[i], LV_ALIGN_TOP_LEFT, 24, row_cy[i] - 9);

        lv_obj_t *day_lbl_b = lv_label_create(wx_card);
        lv_obj_set_style_text_font(day_lbl_b, &font_cn_16, 0);
        lv_obj_set_style_text_color(day_lbl_b, UI_COLOR_DIM, 0);
        lv_obj_set_size(day_lbl_b, 44, 18);
        lv_label_set_text(day_lbl_b, "今天");
        lv_obj_align(day_lbl_b, LV_ALIGN_TOP_LEFT, 25, row_cy[i] - 9);
        s_wx_day_lbl_b[i] = day_lbl_b;

        s_wx_day_icon[i] = lv_label_create(wx_card);
        lv_obj_set_style_text_font(s_wx_day_icon[i], &font_weather_40, 0);
        lv_obj_set_style_text_color(s_wx_day_icon[i], UI_COLOR_TEXT, 0);
        lv_obj_set_size(s_wx_day_icon[i], 44, 40);
        lv_obj_set_style_text_align(s_wx_day_icon[i], LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_align(s_wx_day_icon[i], LV_ALIGN_TOP_LEFT, 74, row_cy[i] - 20);

        s_wx_day_txt[i] = lv_label_create(wx_card);
        lv_obj_set_style_text_font(s_wx_day_txt[i], &font_cn_16, 0);
        lv_obj_set_style_text_color(s_wx_day_txt[i], UI_COLOR_DIM, 0);
        lv_obj_set_size(s_wx_day_txt[i], 72, 18);
        lv_obj_align(s_wx_day_txt[i], LV_ALIGN_TOP_LEFT, 120, row_cy[i] - 9);

        lv_obj_t *day_txt_b = lv_label_create(wx_card);
        lv_obj_set_style_text_font(day_txt_b, &font_cn_16, 0);
        lv_obj_set_style_text_color(day_txt_b, UI_COLOR_DIM, 0);
        lv_obj_set_size(day_txt_b, 72, 18);
        lv_label_set_text(day_txt_b, "");
        lv_obj_align(day_txt_b, LV_ALIGN_TOP_LEFT, 121, row_cy[i] - 9);
        s_wx_day_txt_b[i] = day_txt_b;

        s_wx_day_temp[i] = lv_label_create(wx_card);
        lv_obj_set_style_text_font(s_wx_day_temp[i], &font_bold_20, 0);
        lv_obj_set_style_text_color(s_wx_day_temp[i], UI_COLOR_TEXT, 0);
        lv_obj_set_size(s_wx_day_temp[i], 100, 24);
        lv_obj_set_style_text_align(s_wx_day_temp[i], LV_TEXT_ALIGN_RIGHT, 0);
        lv_obj_align(s_wx_day_temp[i], LV_ALIGN_TOP_LEFT, 194, row_cy[i] - 12);

        lv_obj_t *day_temp_b = lv_label_create(wx_card);
        lv_obj_set_style_text_font(day_temp_b, &font_bold_20, 0);
        lv_obj_set_style_text_color(day_temp_b, UI_COLOR_TEXT, 0);
        lv_obj_set_size(day_temp_b, 100, 24);
        lv_obj_set_style_text_align(day_temp_b, LV_TEXT_ALIGN_RIGHT, 0);
        lv_obj_align(day_temp_b, LV_ALIGN_TOP_LEFT, 195, row_cy[i] - 12);
        s_wx_day_temp_b[i] = day_temp_b;
    }

    return s_scr;
}

void ui_idle_tick(void)
{
    int64_t now = esp_timer_get_time() / 1000;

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

    lv_obj_align(s_wx_box, LV_ALIGN_CENTER, (int)s_tilt_x, 98 + (int)s_tilt_y);
    lv_obj_align(s_time, LV_ALIGN_CENTER, (int)s_tilt_x, 188 + (int)s_tilt_y);

    // 天气弹窗无操作 3s 自动关闭
    if (s_wx_popup_open && now - s_wx_popup_at >= 3000) {
        idle_wx_close();
    }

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
        lv_label_set_text(s_wx_temp_b, lv_label_get_text(s_wx_temp));
    }

    // PC 连接状态点：蓝=已连接，红=未连接（超时自动变红）
    int link_on = (g_model.last_rx_ms > 0 && now - g_model.last_rx_ms < IDLE_LINK_TIMEOUT_MS);
    if (link_on != s_link_on) {
        s_link_on = link_on;
        lv_obj_set_style_bg_color(s_link_dot,
                                  link_on ? lv_color_hex(0x2196F3) : UI_COLOR_DANGER, 0);
    }

    // 页点：当前页高亮
    int pos = ui_ring_pos();
    for (int i = 0; i < 5; i++) {
        lv_obj_set_style_bg_color(s_dots[i], i == pos ? UI_COLOR_DOT_ON : UI_COLOR_DOT_OFF, 0);
    }
}
