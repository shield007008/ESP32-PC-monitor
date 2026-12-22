#include "ui_manager.h"
#include "ui_pages.h"
#include "bsp_display.h"
#include "grokbot_player.h"

#include "esp_log.h"
#include "esp_timer.h"
#include "nvs.h"
#include <stdio.h>
#include <string.h>
#include <time.h>

static const char *TAG = "ui";

static lv_obj_t *s_screens[] = { NULL, NULL, NULL, NULL, NULL };  // GAME/WEB/IDLE/MUSIC/CODING
static pc_scene_t s_manual = PC_SCENE_NONE;
static int64_t s_manual_at = 0;
static pc_scene_t s_cur = PC_SCENE_NONE;
static bool s_screen_off = false;      // 息屏状态
static bool s_off_manual = false;      // 手动息屏（粘性）：场景切换不自动唤醒
static int64_t s_scene_at = 0;         // 最近活动/场景载入时刻（ms）
static volatile bool s_gesture_lock = false;  // 手势锁（弹窗/滑块交互期屏蔽切页）

static uint8_t fake_wake_read(void)
{
    uint8_t count = 0;
    nvs_handle_t h;
    if (nvs_open("wakelog", NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u8(h, "fwcnt", &count);
        nvs_close(h);
    }
    return count;
}

uint8_t ui_fake_wake_count(void)
{
    return fake_wake_read();
}

void ui_fake_wake_note(void)
{
    uint8_t count = fake_wake_read();
    if (count < 255) count++;
    nvs_handle_t h;
    if (nvs_open("wakelog", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "fwcnt", count);
        nvs_commit(h);
        nvs_close(h);
    }
}

void ui_fake_wake_reset(void)
{
    nvs_handle_t h;
    if (nvs_open("wakelog", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "fwcnt", 0);
        nvs_commit(h);
        nvs_close(h);
    }
}


// GrokBot 动画播放控制：仅 IDLE/CODING 页且亮屏时播（切页/息屏即停，省 CPU）。
// 待机页追加规则：PC 键鼠空闲 ≥3min（客户端"i"包的 ai 字段，5s 内有效）→ 定格起始帧；
// 检测到输入恢复后从起始帧继续播。
static void update_grokbot(void)
{
    bool vis = !s_screen_off && (s_cur == PC_SCENE_IDLE || s_cur == PC_SCENE_CODING);
    bool ai_fresh = g_model.ai_recv_ms > 0 &&
                    esp_timer_get_time() / 1000 - g_model.ai_recv_ms < 5000;
    bool frozen = vis && s_cur == PC_SCENE_IDLE && ai_fresh && g_model.ai_s >= 180;
    static bool s_eyes_frozen = false;
    if (frozen && !s_eyes_frozen) grokbot_pause_at_start();   // 冻结沿：定格起始帧
    s_eyes_frozen = frozen;
    grokbot_play(vis && !frozen);                             // 解冻沿自动恢复播放
}

// 带来源标签的息屏/亮屏：亮屏时把"谁点亮了屏幕"记入 NVS
// （电池模式下屏幕自亮无串口可看，事后插 USB 用 wkl 指令取证）
void ui_set_screen_off_src(bool off, bool manual, const char *src)
{
    if (s_screen_off == off) return;
    s_screen_off = off;
    if (manual && off) s_off_manual = true;   // 手动息屏：粘性
    if (off) ui_coding_voice_off();           // 息屏即停语音采集（麦克风+降噪是息屏掉电元凶）
    if (!off) {
        s_off_manual = false;                 // 任何唤醒都解除粘性
        s_scene_at = esp_timer_get_time() / 1000;   // 唤醒时重置待机计时（否则下个 tick 立即又息屏）
        nvs_handle_t h;
        if (nvs_open("wakelog", NVS_READWRITE, &h) == ESP_OK) {
            nvs_set_u32(h, "wup", (uint32_t)(esp_timer_get_time() / 1000));  // 运行毫秒数
            nvs_set_str(h, "wsrc", src);
            nvs_commit(h);
            nvs_close(h);
        }
    }
    bsp_display_brightness_set(off ? 0 : bsp_display_brightness_get_user());
    update_grokbot();                          // 息屏停动画 / 亮屏恢复
    ESP_LOGI(TAG, "screen %s%s (src=%s)", off ? "off" : "on",
             (off && manual) ? " manual" : "", src);
}

void ui_set_screen_off_ex(bool off, bool manual)
{
    ui_set_screen_off_src(off, manual, "api");
}

void ui_set_screen_off(bool off)
{
    ui_set_screen_off_src(off, false, "api");
}

bool ui_screen_is_off(void)
{
    return s_screen_off;
}

// 页面环形顺序（空间从左到右）：CODING → WEB → IDLE → GAME → MUSIC → 回 CODING
// 左滑=下一页，右滑=上一页；CODING 在最左侧
static const pc_scene_t s_ring[5] = { PC_SCENE_CODING, PC_SCENE_WEB, PC_SCENE_IDLE, PC_SCENE_GAME, PC_SCENE_MUSIC };

static int ring_index(pc_scene_t s)
{
    for (int i = 0; i < 5; i++) {
        if (s_ring[i] == s) return i;
    }
    return ring_index(PC_SCENE_IDLE);
}

// 当前页在环形顺序中的位置（供页点指示用）
int ui_ring_pos(void)
{
    return ring_index(s_cur == PC_SCENE_NONE ? PC_SCENE_IDLE : s_cur);
}

static void load_scene(pc_scene_t s)
{
    if (s == s_cur) return;
    s_cur = s;
    s_scene_at = esp_timer_get_time() / 1000;
    // 息屏中场景变化（PC 数据切换）→ 自动唤醒（手动粘性息屏除外）
    if (s_screen_off && !s_off_manual) ui_set_screen_off_src(false, false, "scene");
    // 动画画布跟随页面（CODING 页 clip 由 voice 状态在 tick 里切换）
    if (s == PC_SCENE_IDLE) grokbot_set_view(ui_idle_canvas(), GROKBOT_CLIP_IDLE);
    if (s == PC_SCENE_CODING) grokbot_set_view(ui_coding_canvas(), GROKBOT_CLIP_IDLE);
    update_grokbot();
    lv_obj_t *scr = s_screens[s - 1];   // pc_scene_t 从 1 开始（GAME）
    if (scr) {
        lv_screen_load_anim(scr, LV_SCR_LOAD_ANIM_FADE_IN, 250, 0, false);
        ESP_LOGI(TAG, "scene -> %d", s);
    }
}

// 环形导航：dir=+1 下一页（左滑），dir=-1 上一页（右滑）
static void ring_navigate(int dir)
{
    pc_scene_t base = (s_manual != PC_SCENE_NONE) ? s_manual
                    : (g_model.pc_scene != PC_SCENE_NONE ? g_model.pc_scene : PC_SCENE_IDLE);
    int next = (ring_index(base) + dir + 5) % 5;
    s_manual = s_ring[next];
    s_manual_at = esp_timer_get_time() / 1000;
    load_scene(s_manual);
}

// 按键短按：CODING 页=开关语音输入（与麦克风按钮同功能），其余页=环形下一页（与左滑一致）
// 30s 后回落到 PC 自动场景
void ui_button_event(bool short_press)
{
    if (!short_press) return;
    if (s_screen_off) { ui_set_screen_off_src(false, false, "btn"); return; }   // 息屏时先唤醒，不切页
    if (s_cur == PC_SCENE_CODING) {
        ui_coding_key();
        return;
    }
    ring_navigate(+1);
}

void ui_set_pc_scene(pc_scene_t s)
{
    g_model.pc_scene = s;
    // 手动模式未超时则不干预
    if (s_manual != PC_SCENE_NONE) {
        int64_t now = esp_timer_get_time() / 1000;
        if (now - s_manual_at < 30000) return;
        s_manual = PC_SCENE_NONE;
    }
    load_scene(s);
}

// 手势锁：lock=true 期间屏蔽左右滑动切页（弹窗/滑块交互期防误触切页）
void ui_gesture_lock(bool lock)
{
    s_gesture_lock = lock;
}

// 屏幕手势：左滑下一页(GAME/MUSIC 方向)，右滑上一页(WEB 方向)；息屏时唤醒
static void gesture_cb(lv_event_t *e)
{
    if (s_gesture_lock) return;   // 亮度面板等弹窗交互中，不切页
    if (s_screen_off) { ui_set_screen_off_src(false, false, "gesture"); return; }
    lv_dir_t dir = lv_indev_get_gesture_dir(lv_indev_active());
    if (dir == LV_DIR_LEFT) {
        ring_navigate(+1);
    } else if (dir == LV_DIR_RIGHT) {
        ring_navigate(-1);
    }
}

// 触摸活动：重置待机息屏计时
static void press_cb(lv_event_t *e)
{
    (void)e;
    g_model.touch_wake = false;
    ui_fake_wake_reset();
    s_scene_at = esp_timer_get_time() / 1000;
}

// 200ms 心跳：长时间无活动 → 自动息屏
// PC 正在推数据（60s 内有报文）→ 不息屏（监控页常显）；
// 无 PC 数据时任意页面超时都息屏（后续由 main 判定是否进深睡）
void ui_manager_tick(void)
{
    // 待机页 1Hz 复查 PC 键鼠空闲（冻结发生在事件之间，update_grokbot 的事件触发覆盖不到）
    if (!s_screen_off && s_cur == PC_SCENE_IDLE) update_grokbot();
    if (s_screen_off) return;
    int64_t now = esp_timer_get_time() / 1000;
    if (g_model.last_rx_ms > 0 && now - g_model.last_rx_ms < 60000) return;
    if (now - s_scene_at >= (g_model.touch_wake ? 90000 : UI_IDLE_SLEEP_MS)) {
        ui_set_screen_off(true);
    }
}

// 本地时间：SNTP 系统时钟优先，PC 推送时间兜底
bool ui_get_local_time(int *h, int *m, int *s)
{
    time_t t = time(NULL);
    if (t > 1750000000) {   // SNTP 已同步
        struct tm tmr;
        localtime_r(&t, &tmr);
        *h = tmr.tm_hour; *m = tmr.tm_min; *s = tmr.tm_sec;
        return true;
    }
    int hh = 0, mm = 0, ss = 0;
    if (sscanf(g_model.web.clock, "%d:%d:%d", &hh, &mm, &ss) != 3 &&
        sscanf(g_model.web.clock, "%d:%d", &hh, &mm) != 2) {
        return false;
    }
    int64_t elapsed = (g_model.web.clock_recv_ms > 0)
                      ? (esp_timer_get_time() / 1000 - g_model.web.clock_recv_ms) / 1000 : 0;
    int total = hh * 3600 + mm * 60 + ss + (int)elapsed;
    *h = (total / 3600) % 24;
    *m = (total / 60) % 60;
    *s = total % 60;
    return true;
}

void ui_init(void)
{
    s_screens[0] = ui_game_create();
    s_screens[1] = ui_clock_create();
    s_screens[2] = ui_idle_create();
    s_screens[3] = ui_music_create();
    s_screens[4] = ui_coding_create();

    // 手势切页 + 触摸活动（五屏都挂）
    for (int i = 0; i < 5; i++) {
        lv_obj_add_event_cb(s_screens[i], gesture_cb, LV_EVENT_GESTURE, NULL);
        lv_obj_add_event_cb(s_screens[i], press_cb, LV_EVENT_PRESSED, NULL);
    }

    // 首屏：IDLE（未连 PC）
    s_cur = PC_SCENE_NONE;
    load_scene(PC_SCENE_IDLE);
}
