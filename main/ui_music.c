// 音乐页：进度环（贴边）+ 歌曲信息 + 播放控制（橄榄绿主题）
#include "ui_pages.h"
#include "ui_manager.h"
#include "pc_link.h"
#include <stdio.h>
#include <string.h>

static lv_obj_t *s_scr;
static lv_obj_t *s_ring;         // 进度环
static lv_obj_t *s_title;        // 歌名
static lv_obj_t *s_artist;       // 艺术家
static lv_obj_t *s_time;         // cur / dur
static lv_obj_t *s_lbl_play;     // 播放键符号
static bool s_last_playing = false;
static int  s_last_pos = -1;
static char s_last_title[48] = "";
static char s_last_artist[48] = "";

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

    // 顶部标签（强调色，28px）
    lv_obj_t *title_top = lv_label_create(s_scr);
    lv_obj_set_style_text_font(title_top, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(title_top, UI_COLOR_MUSIC, 0);
    lv_label_set_text(title_top, "MUSIC");
    lv_obj_align(title_top, LV_ALIGN_TOP_MID, 0, 20);

    // 歌名（跑马灯，居中对齐）
    s_title = lv_label_create(s_scr);
    lv_obj_set_style_text_font(s_title, &lv_font_montserrat_32, 0);
    lv_obj_set_style_text_color(s_title, UI_COLOR_TEXT, 0);
    lv_obj_set_style_text_align(s_title, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(s_title, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_width(s_title, 280);
    lv_obj_align(s_title, LV_ALIGN_CENTER, 0, -76);
    lv_label_set_text(s_title, "No music");

    // 艺术家
    s_artist = lv_label_create(s_scr);
    lv_obj_set_style_text_font(s_artist, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_artist, UI_COLOR_DIM, 0);
    lv_obj_align(s_artist, LV_ALIGN_CENTER, 0, -34);
    lv_label_set_text(s_artist, "connect PC player");

    // 控制按钮：上一首 / 播放暂停 / 下一首（整体下移加大）
    make_btn(s_scr, -116, 64, LV_SYMBOL_PREV, "p");
    lv_obj_t *play = make_btn(s_scr, 0, 88, LV_SYMBOL_PLAY, "t");
    make_btn(s_scr, 116, 64, LV_SYMBOL_NEXT, "n");
    s_lbl_play = lv_obj_get_child(play, 0);

    // 时间
    s_time = lv_label_create(s_scr);
    lv_obj_set_style_text_font(s_time, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_time, UI_COLOR_DIM, 0);
    lv_obj_align(s_time, LV_ALIGN_CENTER, 0, 128);
    lv_label_set_text(s_time, "0:00 / 0:00");

    return s_scr;
}

static void fmt_mmss(int s, char *buf, size_t n)
{
    if (s >= 3600) snprintf(buf, n, "%d:%02d:%02d", s / 3600, (s / 60) % 60, s % 60);
    else snprintf(buf, n, "%d:%02d", s / 60, s % 60);
}

void ui_music_tick(void)
{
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
}
