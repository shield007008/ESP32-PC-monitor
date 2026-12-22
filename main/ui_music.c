// 音乐页：进度环（贴边）+ 歌曲信息 + 播放控制（橄榄绿主题）
#include "ui_pages.h"
#include "ui_manager.h"
#include "pc_link.h"
#include "esp_timer.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#define MUSIC_BARS      31
#define MUSIC_BAR_PITCH 12
#define MUSIC_BAR_W     7

static lv_obj_t *s_scr;
static lv_obj_t *s_bars[MUSIC_BARS];
static int s_bar_x[MUSIC_BARS];
static int s_bar_base[MUSIC_BARS];
static int s_bar_max[MUSIC_BARS];
static float s_bar_val[MUSIC_BARS];
static uint32_t s_last_album_color = 0;
static lv_obj_t *s_ring;         // 进度环
static lv_obj_t *s_title;        // 歌名
static lv_obj_t *s_artist;       // 艺术家
static lv_obj_t *s_time;         // cur / dur
static lv_obj_t *s_clock;        // 当前时间（与待机页时钟同位置同大小）
static lv_obj_t *s_lbl_play;     // 播放键符号
static bool s_last_playing = false;
static int  s_last_pos = -1;
static char s_last_title[96] = "";
static char s_last_artist[96] = "";
static int  s_last_clock_min = -1;

// 专辑主色 → 柔和淡色（无主色时用 MUSIC 强调色）
static lv_color_t pale_music_color(uint32_t rgb)
{
    if (rgb == 0) rgb = 0x9BA832;
    int r = (rgb >> 16) & 0xFF;
    int g = (rgb >> 8) & 0xFF;
    int b = rgb & 0xFF;
    r += (255 - r) * 25 / 100;
    g += (255 - g) * 25 / 100;
    b += (255 - b) * 25 / 100;
    return lv_color_hex(((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b);
}

static void btn_cb(lv_event_t *e)
{
    const char *ud = (const char *)lv_obj_get_user_data(lv_event_get_target(e));
    if (strcmp(ud, "p") == 0)      pc_link_send_ctrl("prev");
    else if (strcmp(ud, "n") == 0) pc_link_send_ctrl("next");
    else                           pc_link_send_ctrl("toggle");
}

// 圆形控制按钮（size 0 = 中央大播放键）
static lv_obj_t *make_btn(lv_obj_t *parent, int x, int size, const char *sym, const char *ud)
{
    lv_obj_t *b = lv_button_create(parent);
    lv_obj_set_size(b, size, size);
    lv_obj_align(b, LV_ALIGN_CENTER, x, 64);
    lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(b, 0, 0);
    lv_obj_set_style_bg_color(b, UI_COLOR_MUSIC2, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_add_event_cb(b, btn_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_set_user_data(b, (void *)ud);

    lv_obj_t *l = lv_label_create(b);
    // 中央大播放键 48px 图标，两侧 28px
    lv_obj_set_style_text_font(l, size > 70 ? &lv_font_montserrat_48 : &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(l, size > 70 ? UI_COLOR_MUSIC : UI_COLOR_TEXT, 0);
    lv_label_set_text(l, sym);
    lv_obj_center(l);
    return b;
}

lv_obj_t *ui_music_create(void)
{
    s_scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_scr, UI_COLOR_BG, 0);
    lv_obj_clear_flag(s_scr, LV_OBJ_FLAG_SCROLLABLE);

    // 背景频响可视化：沿圆屏下弧排列的淡色竖条（先创建，垫在所有 UI 之下）
    lv_color_t bar_col = pale_music_color(0);
    for (int i = 0; i < MUSIC_BARS; i++) {
        int x = -180 + i * MUSIC_BAR_PITCH;
        int base = (int)sqrtf(233.0f * 233.0f - (float)(x * x)) - 10;
        s_bar_x[i] = x;
        s_bar_base[i] = base;
        s_bar_max[i] = 60 + (int)(base * 0.60f);
        s_bar_val[i] = 0.0f;

        lv_obj_t *b = lv_obj_create(s_scr);
        lv_obj_set_size(b, MUSIC_BAR_W, 4);
        lv_obj_set_style_radius(b, MUSIC_BAR_W / 2, 0);
        lv_obj_set_style_bg_color(b, bar_col, 0);
        lv_obj_set_style_bg_opa(b, LV_OPA_60, 0);
        lv_obj_set_style_border_width(b, 0, 0);
        lv_obj_set_style_pad_all(b, 0, 0);
        lv_obj_clear_flag(b, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_clear_flag(b, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_align(b, LV_ALIGN_CENTER, x, base - 2);
        s_bars[i] = b;
    }

    // 进度环（贴边 1px，0° 在正上）
    s_ring = lv_arc_create(s_scr);
    lv_obj_set_size(s_ring, 464, 464);
    lv_obj_center(s_ring);
    lv_arc_set_rotation(s_ring, 270);
    lv_arc_set_bg_angles(s_ring, 0, 360);
    lv_arc_set_range(s_ring, 0, 100);
    lv_arc_set_value(s_ring, 0);
    lv_obj_set_style_arc_width(s_ring, 10, 0);
    lv_obj_set_style_arc_width(s_ring, 10, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(s_ring, UI_COLOR_MUSIC2, 0);
    lv_obj_set_style_arc_color(s_ring, UI_COLOR_MUSIC, LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(s_ring, true, 0);
    lv_obj_set_style_arc_rounded(s_ring, true, LV_PART_INDICATOR);
    lv_obj_remove_style(s_ring, NULL, LV_PART_KNOB);
    lv_obj_set_style_bg_opa(s_ring, 0, 0);
    lv_obj_clear_flag(s_ring, LV_OBJ_FLAG_CLICKABLE);

    // 顶部标签（强调色，20px，与 GAME/WEB 页统一：TOP_MID y=20）
    lv_obj_t *title_top = lv_label_create(s_scr);
    lv_obj_set_style_text_font(title_top, &font_bold_20, 0);
    lv_obj_set_style_text_color(title_top, UI_COLOR_MUSIC, 0);
    lv_label_set_text(title_top, "MUSIC");
    lv_obj_align(title_top, LV_ALIGN_TOP_MID, 0, 20);

    // 歌名（跑马灯，居中对齐，中文字体）
    s_title = lv_label_create(s_scr);
    lv_obj_set_style_text_font(s_title, &font_cn_32, 0);
    lv_obj_set_style_text_color(s_title, UI_COLOR_TEXT, 0);
    lv_obj_set_style_text_align(s_title, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(s_title, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_width(s_title, 400);
    lv_obj_align(s_title, LV_ALIGN_CENTER, 0, -76);
    lv_label_set_text(s_title, "No music");

    // 艺术家（中文字体）
    s_artist = lv_label_create(s_scr);
    lv_obj_set_style_text_font(s_artist, &font_cn_16, 0);
    lv_obj_set_style_text_color(s_artist, UI_COLOR_DIM, 0);
    lv_obj_align(s_artist, LV_ALIGN_CENTER, 0, -34);
    lv_label_set_text(s_artist, " ");   // 无占位提示（用户要求去掉 connect PC player）

    // 控制按钮：上一首 / 播放暂停 / 下一首（整体下移加大）
    make_btn(s_scr, -116, 64, LV_SYMBOL_PREV, "p");
    lv_obj_t *play = make_btn(s_scr, 0, 88, LV_SYMBOL_PLAY, "t");
    make_btn(s_scr, 116, 64, LV_SYMBOL_NEXT, "n");
    s_lbl_play = lv_obj_get_child(play, 0);

    // 时间（播放按钮下方，下移并加大）
    s_time = lv_label_create(s_scr);
    lv_obj_set_style_text_font(s_time, &font_bold_28, 0);
    lv_obj_set_style_text_color(s_time, UI_COLOR_DIM, 0);
    lv_obj_align(s_time, LV_ALIGN_CENTER, 0, 140);
    lv_label_set_text(s_time, "0:00 / 0:00");

    // 当前时间（比待机页时钟小一档并下移，避开播放时间）
    s_clock = lv_label_create(s_scr);
    lv_obj_set_style_text_font(s_clock, &font_bold_28, 0);
    lv_obj_set_style_text_color(s_clock, UI_COLOR_TEXT, 0);
    lv_label_set_text(s_clock, "--:--");
    lv_obj_align(s_clock, LV_ALIGN_CENTER, 0, 195);

    return s_scr;
}

static void fmt_mmss(int s, char *buf, size_t n)
{
    if (s >= 3600) snprintf(buf, n, "%d:%02d:%02d", s / 3600, (s / 60) % 60, s % 60);
    else snprintf(buf, n, "%d:%02d", s / 60, s % 60);
}

void ui_music_tick(void)
{
    // 当前时间（分钟变化才刷新，无音乐数据也要走）
    int h, m, s;
    if (ui_get_local_time(&h, &m, &s) && h * 60 + m != s_last_clock_min) {
        s_last_clock_min = h * 60 + m;
        lv_label_set_text_fmt(s_clock, "%02d:%02d", h, m);
    }

    const pc_music_data_t *d = &g_model.music;
    if (!d->active) return;   // 无数据保持默认

    if (s_last_pos != d->pos) {
        s_last_pos = d->pos;
        lv_arc_set_value(s_ring, d->pos);
    }
    if (strcmp(s_last_title, d->title) != 0) {
        strlcpy(s_last_title, d->title, sizeof(s_last_title));
        lv_label_set_text(s_title, d->title);
    }
    if (strcmp(s_last_artist, d->artist) != 0) {
        strlcpy(s_last_artist, d->artist, sizeof(s_last_artist));
        lv_label_set_text(s_artist, d->artist[0] ? d->artist : " ");
    }
    if (s_last_playing != d->playing) {
        s_last_playing = d->playing;
        lv_label_set_text(s_lbl_play, d->playing ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY);
    }
    char a[16], b[16];
    fmt_mmss(d->cur_s, a, sizeof(a));
    fmt_mmss(d->dur_s, b, sizeof(b));
    lv_label_set_text_fmt(s_time, "%s / %s", a, b);

    // 背景频响：跟随专辑主色（或 MUSIC 强调色），播放律动、暂停回落
    if (d->color != s_last_album_color) {
        s_last_album_color = d->color;
        lv_color_t c = pale_music_color(d->color);
        for (int i = 0; i < MUSIC_BARS; i++) {
            lv_obj_set_style_bg_color(s_bars[i], c, 0);
        }
    }

    // 真实频谱来自 PC（10Hz 下发），播放时快速跟随、暂停/失联后回落
    int64_t now_ms = esp_timer_get_time() / 1000;
    bool playing = d->playing && g_model.last_rx_ms > 0 &&
                   (now_ms - g_model.last_rx_ms < 5000);
    bool spec_ok = playing && d->bands_ms > 0 && (now_ms - d->bands_ms < 700);
    for (int i = 0; i < MUSIC_BARS; i++) {
        float goal = spec_ok ? (float)d->bands[i] / 255.0f : 0.0f;
        float v = s_bar_val[i];
        if (spec_ok) {
            v += (goal - v) * (goal > v ? 0.85f : 0.40f);
        } else {
            v += (0.0f - v) * 0.40f;
        }
        if (v < 0.01f) v = 0.0f;
        s_bar_val[i] = v;

        int h = 4 + (int)(v * (float)s_bar_max[i]);
        lv_obj_set_height(s_bars[i], h);
        lv_obj_align(s_bars[i], LV_ALIGN_CENTER, s_bar_x[i], s_bar_base[i] - h / 2);
    }
}
