// WEB 页：外圈秒进度环 + 中央浏览器累计使用时长 + 开机时长 + 电池
#include "ui_pages.h"
#include "ui_manager.h"
#include "pc_link.h"
#include "bsp_pmu.h"
#include "esp_timer.h"
#include <stdio.h>
#include <string.h>
#include <time.h>

static lv_obj_t *s_scr;
static lv_obj_t *s_sec_ring;      // 外圈秒进度弧
static lv_obj_t *s_clock;         // HH:MM
static lv_obj_t *s_sec;           // :SS
static lv_obj_t *s_uptime;
static lv_obj_t *s_batt;
static lv_obj_t *s_title;

lv_obj_t *ui_clock_create(void)
{
    s_scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_scr, UI_COLOR_BG, 0);
    lv_obj_clear_flag(s_scr, LV_OBJ_FLAG_SCROLLABLE);

    // 外圈秒进度环（360°，贴合圆屏、距边缘 1px）
    s_sec_ring = lv_arc_create(s_scr);
    lv_obj_set_size(s_sec_ring, 464, 464);
    lv_obj_center(s_sec_ring);
    lv_arc_set_rotation(s_sec_ring, 270);   // 0° 在正上
    lv_arc_set_bg_angles(s_sec_ring, 0, 360);
    lv_arc_set_range(s_sec_ring, 0, 59);
    lv_arc_set_value(s_sec_ring, 0);
    lv_obj_set_style_arc_width(s_sec_ring, 6, 0);
    lv_obj_set_style_arc_width(s_sec_ring, 6, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(s_sec_ring, UI_COLOR_ACCENT2, 0);
    lv_obj_set_style_arc_color(s_sec_ring, UI_COLOR_ACCENT, LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(s_sec_ring, true, LV_PART_INDICATOR);
    lv_obj_remove_style(s_sec_ring, NULL, LV_PART_KNOB);
    lv_obj_set_style_bg_opa(s_sec_ring, 0, 0);

    // 顶部标签（上移，避开圆屏弧线）
    s_title = lv_label_create(s_scr);
    lv_obj_set_style_text_font(s_title, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(s_title, UI_COLOR_ACCENT, 0);
    lv_label_set_text(s_title, "WEB MODE");
    lv_obj_align(s_title, LV_ALIGN_TOP_MID, 0, 40);

    // 中央浏览器累计使用时长 H:MM（72px 等宽大字）
    s_clock = lv_label_create(s_scr);
    lv_obj_set_style_text_font(s_clock, &font_consolas_72, 0);
    lv_obj_set_style_text_color(s_clock, UI_COLOR_TEXT, 0);
    lv_label_set_text(s_clock, "-:--");
    lv_obj_align(s_clock, LV_ALIGN_CENTER, 0, -48);

    // 秒
    s_sec = lv_label_create(s_scr);
    lv_obj_set_style_text_font(s_sec, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(s_sec, UI_COLOR_ACCENT, 0);
    lv_label_set_text(s_sec, "--");
    lv_obj_align(s_sec, LV_ALIGN_CENTER, 0, 14);

    // 开机时长
    s_uptime = lv_label_create(s_scr);
    lv_obj_set_style_text_font(s_uptime, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(s_uptime, UI_COLOR_DIM, 0);
    lv_label_set_text(s_uptime, "UPTIME --");
    lv_obj_align(s_uptime, LV_ALIGN_CENTER, 0, 78);

    // 电池
    s_batt = lv_label_create(s_scr);
    lv_obj_set_style_text_font(s_batt, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(s_batt, UI_COLOR_DIM, 0);
    lv_label_set_text(s_batt, "");
    lv_obj_align(s_batt, LV_ALIGN_CENTER, 0, 116);

    return s_scr;
}

// 中央显示浏览器累计使用时长（PC 推送 use_s，电脑开机周期内累计）
void ui_clock_tick(void)
{
    int sec = g_model.web.use_s;
    if (sec < 0) sec = 0;
    int h = sec / 3600, m = (sec / 60) % 60, s = sec % 60;
    lv_label_set_text_fmt(s_clock, "%d:%02d", h, m);
    lv_label_set_text_fmt(s_sec, ":%02d", s);
    lv_arc_set_value(s_sec_ring, s);

    lv_label_set_text_fmt(s_uptime, "UPTIME %s", g_model.web.uptime);

    int b = g_model.batt_pct;
    if (b >= 0) {
        lv_obj_set_style_text_color(s_batt, b > 20 ? UI_COLOR_DIM : UI_COLOR_DANGER, 0);
        lv_label_set_text_fmt(s_batt, "BAT %d%% %s", b, bsp_pmu_usb_connected() ? "CHG" : "");
    }
}
