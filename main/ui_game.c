// 游戏仪表盘：中央大 FPS + 左右 CPU/GPU 数据块（红色主题）
#include "ui_pages.h"
#include "ui_manager.h"
#include "pc_link.h"
#include <stdio.h>

typedef struct {
    lv_obj_t *label_val;  // 百分比大字
    lv_obj_t *label_name; // CPU/GPU
    lv_obj_t *label_temp; // 温度
    lv_obj_t *label_pow;  // 功耗
    lv_obj_t *label_sub;  // 电压/频率
} gauge_t;

static lv_obj_t *s_scr;
static gauge_t s_cpu, s_gpu;
static lv_obj_t *s_fps, *s_ft, *s_ram, *s_title;

static gauge_t make_gauge(lv_obj_t *parent, const char *name)
{
    gauge_t g = {0};
    g.label_name = lv_label_create(parent);
    lv_obj_set_style_text_font(g.label_name, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(g.label_name, UI_COLOR_GAME_ACCENT, 0);
    lv_label_set_text(g.label_name, name);

    g.label_val = lv_label_create(parent);
    lv_obj_set_style_text_font(g.label_val, &lv_font_montserrat_32, 0);
    lv_obj_set_style_text_color(g.label_val, UI_COLOR_TEXT, 0);

    g.label_temp = lv_label_create(parent);
    lv_obj_set_style_text_font(g.label_temp, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(g.label_temp, UI_COLOR_GAME_ACCENT, 0);

    g.label_pow = lv_label_create(parent);
    lv_obj_set_style_text_font(g.label_pow, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(g.label_pow, UI_COLOR_DIM, 0);

    g.label_sub = lv_label_create(parent);
    lv_obj_set_style_text_font(g.label_sub, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(g.label_sub, UI_COLOR_DIM, 0);
    return g;
}

static void layout_gauge(gauge_t *g, int cx, int cy)
{
    lv_obj_align(g->label_name, LV_ALIGN_CENTER, cx, cy - 70);
    lv_obj_align(g->label_val, LV_ALIGN_CENTER, cx, cy - 30);
    lv_obj_align(g->label_temp, LV_ALIGN_CENTER, cx, cy + 6);
    lv_obj_align(g->label_pow, LV_ALIGN_CENTER, cx, cy + 34);
    lv_obj_align(g->label_sub, LV_ALIGN_CENTER, cx, cy + 64);
}

lv_obj_t *ui_game_create(void)
{
    s_scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_scr, UI_COLOR_BG, 0);
    lv_obj_clear_flag(s_scr, LV_OBJ_FLAG_SCROLLABLE);

    // 顶部标签（红）
    s_title = lv_label_create(s_scr);
    lv_obj_set_style_text_font(s_title, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_title, UI_COLOR_GAME_ACCENT, 0);
    lv_label_set_text(s_title, "GAME MODE");
    lv_obj_align(s_title, LV_ALIGN_TOP_MID, 0, 18);

    // 中央 FPS（72px 等宽大字）
    s_fps = lv_label_create(s_scr);
    lv_obj_set_style_text_font(s_fps, &font_consolas_72, 0);
    lv_obj_set_style_text_color(s_fps, UI_COLOR_TEXT, 0);
    lv_label_set_text(s_fps, "--");
    lv_obj_align(s_fps, LV_ALIGN_TOP_MID, 0, 38);

    s_ft = lv_label_create(s_scr);
    lv_obj_set_style_text_font(s_ft, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_ft, UI_COLOR_DIM, 0);
    lv_label_set_text(s_ft, "FPS");
    lv_obj_align(s_ft, LV_ALIGN_TOP_MID, 0, 120);

    // 内存占用（FPS 行下方）
    s_ram = lv_label_create(s_scr);
    lv_obj_set_style_text_font(s_ram, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_ram, UI_COLOR_DIM, 0);
    lv_label_set_text(s_ram, "RAM --%");
    lv_obj_align(s_ram, LV_ALIGN_TOP_MID, 0, 142);

    // 左右数据块（整体上移，避开圆屏下边缘遮挡）
    s_cpu = make_gauge(s_scr, "CPU");
    layout_gauge(&s_cpu, -108, 64);
    s_gpu = make_gauge(s_scr, "GPU");
    layout_gauge(&s_gpu, 108, 64);

    return s_scr;
}

// GAME 页温度配色（红主题：低温红 / 中温橙 / 高温黄）
static lv_color_t game_temp_color(float t)
{
    if (t >= 80) return UI_COLOR_WARN;
    if (t >= 65) return UI_COLOR_GAME_WARN;
    return UI_COLOR_GAME_ACCENT;
}

static void update_gauge(gauge_t *g, float v, float temp, float pow_w, const char *sub)
{
    lv_label_set_text_fmt(g->label_val, "%d", (int)(v + 0.5f));
    lv_label_set_text_fmt(g->label_temp, "%d°C", (int)(temp + 0.5f));
    lv_obj_set_style_text_color(g->label_temp, game_temp_color(temp), 0);
    if (pow_w > 0.5f) lv_label_set_text_fmt(g->label_pow, "%.0fW", pow_w);
    else              lv_label_set_text(g->label_pow, "--W");
    lv_label_set_text(g->label_sub, sub);
}

void ui_game_update(void)
{
    const pc_game_data_t *d = &g_model.game;
    char sub[24];

    lv_label_set_text_fmt(s_fps, "%d", (int)(d->fps + 0.5f));
    // 帧生成时间（大 FPS 数字下方；不再重复显示小 FPS 数字）
    lv_label_set_text_fmt(s_ft, "%.1f ms", d->ft);
    lv_label_set_text_fmt(s_ram, "RAM %d%%", (int)(d->ram + 0.5f));

    snprintf(sub, sizeof(sub), "%.2fV  %.1fGHz", d->cpu_v, d->cpu_f / 1000.0f);
    update_gauge(&s_cpu, d->cpu, d->cpu_t, d->cpu_w, sub);

    snprintf(sub, sizeof(sub), "%.1fGHz  VRAM %d%%", d->gpu_f / 1000.0f, (int)d->gpu_m);
    update_gauge(&s_gpu, d->gpu, d->gpu_t, d->gpu_w, sub);
}

void ui_game_tick(void)
{
    ui_game_update();
}
