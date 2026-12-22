// CODING 页：语音输入（淡紫主题）
// 中央 GrokBot 表情动画替代原麦克风图标：空闲=idle 表情，录音中=listening 表情（60fps）
// 点击动画区域开启/停止采集，BOOT 键同点击，识别文本由 PC 回推（g_model.coding.text）
#include "ui_pages.h"
#include "ui_manager.h"
#include "pc_link.h"
#include "bsp_audio.h"
#include "grokbot_player.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdio.h>
#include <string.h>

static const char *TAG = "coding";

static lv_obj_t *s_scr;
static lv_obj_t *s_face;         // GrokBot 动画画布（点击=开关语音）
static lv_obj_t *s_status;       // 状态中文标签
static lv_obj_t *s_text;         // 识别文本回显（多行）
static uint8_t   s_last_st = 0xff;
static volatile bool s_audio_starting;
static volatile bool s_audio_start_failed;
static char      s_last_text[96] = "";

lv_obj_t *ui_coding_canvas(void)
{
    return s_face;
}

// 状态切换（按钮/BOOT/PC vc 都走这里统一）
static void set_state(uint8_t st)
{
    g_model.coding.st = st;
    s_last_st = 0xff;   // 强制下一 tick 刷新
}

static void audio_start_task(void *arg)
{
    (void)arg;
    esp_err_t err = bsp_audio_start();
    ESP_LOGI(TAG, "audio start -> %s", esp_err_to_name(err));
    if (err == ESP_OK) {
        set_state(PC_VOICE_LISTENING);
    } else {
        s_audio_start_failed = true;
    }
    s_audio_starting = false;
    vTaskDelete(NULL);
}

void ui_coding_voice_ready(void)
{
    ESP_LOGI(TAG, "voice_ready starting=%d running=%d", s_audio_starting, bsp_audio_is_running());
    if (!s_audio_starting || bsp_audio_is_running()) return;
    if (xTaskCreatePinnedToCore(audio_start_task, "audio_start", 4096, NULL, 5, NULL, 0) != pdPASS) {
        s_audio_starting = false;
        s_audio_start_failed = true;
        pc_link_send_ctrl("voff");
    }
}

// 统一关停语音采集（息屏/断链/深睡前调用）：ES7210 MIC 下电 + 关 I2S + 状态复位。
// 不关停的话麦克风采集+降噪在息屏后持续耗电，深睡中 ES7210 也保持工作态（mA 级漏电）
void ui_coding_voice_off(void)
{
    s_audio_starting = false;
    if (g_model.coding.st == PC_VOICE_IDLE && !bsp_audio_is_running()) return;
    bool was_running = bsp_audio_is_running();
    bsp_audio_stop();
    set_state(PC_VOICE_IDLE);
    lv_label_set_text(s_status, "点击表情开始");
    if (was_running) pc_link_send_ctrl("voff");   // 链路还在时通知 PC 停识别
}

static void mic_toggle(void)
{
    ESP_LOGI(TAG, "mic_toggle st=%d starting=%d running=%d",
             g_model.coding.st, s_audio_starting, bsp_audio_is_running());
    if (g_model.coding.st == PC_VOICE_IDLE) {
        if (s_audio_starting) {
            s_audio_starting = false;
            pc_link_send_ctrl("voff");
            lv_label_set_text(s_status, "点击表情开始");
            return;
        }
        if (bsp_audio_is_running()) return;
        s_audio_starting = true;
        s_audio_start_failed = false;
        lv_label_set_text(s_status, "麦克风启动中");
        pc_link_send_ctrl("von");
    } else if (g_model.coding.st == PC_VOICE_LISTENING || g_model.coding.st == PC_VOICE_PAUSED) {
        if (s_audio_starting) return;
        bsp_audio_stop();
        set_state(PC_VOICE_IDLE);
        pc_link_send_ctrl("voff");
    }
}

// 点击动画区域 = 原麦克风按钮
static void face_click_cb(lv_event_t *e)
{
    (void)e;
    mic_toggle();
}

// BOOT 键短按入口（ui_button_event 在 CODING 页转发到这）
void ui_coding_key(void)
{
    mic_toggle();
}

lv_obj_t *ui_coding_create(void)
{
    s_scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_scr, UI_COLOR_BG, 0);
    lv_obj_clear_flag(s_scr, LV_OBJ_FLAG_SCROLLABLE);

    // 440x440 画布由播放器直接写入，先创建以免盖住标题和标签
    s_face = grokbot_canvas_create(s_scr, true);
    lv_obj_align(s_face, LV_ALIGN_CENTER, 0, -45);
    lv_obj_add_flag(s_face, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_face, face_click_cb, LV_EVENT_CLICKED, NULL);

    // 顶部标题（与 GAME/WEB/MUSIC 统一：20px TOP_MID y=20，强调色淡紫）
    lv_obj_t *title = lv_label_create(s_scr);
    lv_obj_set_style_text_font(title, &font_bold_20, 0);
    lv_obj_set_style_text_color(title, UI_COLOR_CODING, 0);
    lv_obj_set_style_text_align(title, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(title, "CODING");
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 20);

    // 状态标签（中文字体，动画下方）
    s_status = lv_label_create(s_scr);
    lv_obj_set_style_text_font(s_status, &font_cn_16, 0);
    lv_obj_set_style_text_color(s_status, UI_COLOR_DIM, 0);
    lv_obj_set_style_text_align(s_status, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(s_status, "点击表情开始");
    lv_obj_align(s_status, LV_ALIGN_TOP_MID, 0, 368);

    // 识别文本回显：限制在圆形屏幕的安全区域内，支持自动换行
    s_text = lv_label_create(s_scr);
    lv_obj_set_style_text_font(s_text, &font_cn_16, 0);
    lv_obj_set_style_text_color(s_text, UI_COLOR_TEXT, 0);
    lv_obj_set_style_text_align(s_text, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(s_text, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_size(s_text, 220, 40);
    lv_obj_align(s_text, LV_ALIGN_TOP_MID, 0, 394);
    lv_label_set_text(s_text, " ");

    return s_scr;
}

void ui_coding_tick(void)
{
    const pc_coding_data_t *d = &g_model.coding;
    // PC 断链自停：客户端 1Hz 推数据，last_rx_ms 超过 60s 未更新 = 电脑关机/客户端退出。
    // 此时继续采集只是空转耗电（NS 降噪满载 + USB 写无人接收），PC 端也拿不到识别结果
    if ((d->st == PC_VOICE_LISTENING || s_audio_starting) &&
        g_model.last_rx_ms > 0 &&
        esp_timer_get_time() / 1000 - g_model.last_rx_ms > 60000) {
        ui_coding_voice_off();
    }
    if (s_audio_start_failed) {
        s_audio_start_failed = false;
        lv_label_set_text(s_status, "麦克风启动失败");
    }
    if (d->st == PC_VOICE_LISTENING && !s_audio_starting && !bsp_audio_is_running()) {
        set_state(PC_VOICE_IDLE);
        lv_label_set_text(s_status, "麦克风启动失败");
        pc_link_send_ctrl("voff");
    }
    if (s_last_st != d->st) {
        ESP_LOGI(TAG, "st %u -> %u (clip switch)", s_last_st, d->st);
        s_last_st = d->st;
        switch (d->st) {
        case PC_VOICE_LISTENING:
            // 聆听表情动画
            grokbot_set_clip(GROKBOT_CLIP_LISTENING);
            lv_label_set_text(s_status, "正在录音…");   // 聆为GB2312二级字不在字库，用录音
            break;
        default:
            grokbot_set_clip(GROKBOT_CLIP_IDLE);
            lv_label_set_text(s_status, "点击表情开始");
            break;
        }
    }
    if (strcmp(s_last_text, d->text) != 0) {
        strlcpy(s_last_text, d->text, sizeof(s_last_text));
        lv_label_set_text(s_text, d->text[0] ? d->text : " ");
    }
}
