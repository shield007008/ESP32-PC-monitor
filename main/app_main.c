// PC 桌面伴侣固件（ESP-IDF + LVGL 9）
// 微雪 ESP32-S3-Touch-AMOLED-1.75C：接收 PC 推送数据，三场景显示
// 游戏 → FPS/CPU/GPU 仪表盘；浏览器 → 时钟；待机 → 萌系眼睛
#include <stdio.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/rtc_io.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_sleep.h"
#include "esp_system.h"
#include "nvs.h"
#include "nvs_flash.h"

#include "bsp_audio.h"
#include "bsp_pmu.h"
#include "bsp_display.h"
#include "bsp_imu.h"
#include "wifi_app.h"
#include "pc_link.h"
#include "ui_manager.h"
#include "ui_pages.h"
#include "grokbot_player.h"

static const char *TAG = "main";

// 低电保护阈值：≤15% 且未插 USB 连续 3 次读数（15s）→ AXP 真关机
#define BATT_SHUTDOWN_PCT  15

// 深睡判定缓存（5s 电池节流里一并读，避免每 200ms 跑 I2C）
static bool s_usb_on = false;

// ---- 唤醒诊断（NVS "wakelog"，串口 {"t":"wkl"} 查询）----
// 电池模式下"屏幕自亮"发生时无串口在，证据必须持久化：事后插 USB 读报告定位根因
// bbatt/sbatt 存 (percent+1)，0 表示未知(-1)
static void wakelog_boot(void)
{
    nvs_handle_t h;
    if (nvs_open("wakelog", NVS_READWRITE, &h) != ESP_OK) return;
    esp_sleep_wakeup_cause_t wc = esp_sleep_get_wakeup_cause();
    uint64_t pins = (wc == ESP_SLEEP_WAKEUP_EXT1) ? esp_sleep_get_ext1_wakeup_status() : 0;
    uint32_t cnt = 0;
    nvs_get_u32(h, "bcnt", &cnt);
    nvs_set_u8(h, "bcause", (uint8_t)wc);          // 唤醒来源（4=定时器 3=EXT1 …）
    nvs_set_u64(h, "bpins", pins);                 // EXT1 时哪根脚（bit0=Key1 bit11=触摸）
    nvs_set_u8(h, "brr", (uint8_t)esp_reset_reason());  // 复位原因（brownout=6 等）
    nvs_set_u32(h, "bcnt", cnt + 1);               // 启动计数
    nvs_set_u8(h, "bbatt", (uint8_t)(bsp_pmu_battery_percent() + 1));  // 开机电量
    nvs_commit(h);
    nvs_close(h);
}

static void wakelog_sleep(void)
{
    nvs_handle_t h;
    if (nvs_open("wakelog", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_u32(h, "sup", (uint32_t)(esp_timer_get_time() / 1000));  // 入睡时刻（运行毫秒）
    nvs_set_u8(h, "sbatt", (uint8_t)(g_model.batt_pct + 1));
    nvs_commit(h);
    nvs_close(h);
}

// 进深睡眠：面板 SLPIN + ext1 唤醒（Key1=GPIO0 短接低 / 触摸 TP_INT=GPIO11 低）
// 唤醒即重启（全量初始化）。USB 在但主机 15 分钟无数据也睡（关机 USB 口仍供电/充电头），触摸唤醒
// timer_s>0 时加定时器兜底唤醒（诊断用），0=仅外部唤醒
static void enter_deep_sleep(uint32_t timer_s)
{
    ESP_LOGW(TAG, "deep sleep entry (timer=%us, usb=%d)", timer_s, (int)s_usb_on);

    // 深睡前停语音采集：ES7210 不下电会在深睡中保持工作态，mA 级漏电足以几天耗光电池
    bsp_audio_stop();

    if (g_model.touch_wake) ui_fake_wake_note();

    // 入睡证据先落 NVS（电池模式自亮取证：wkl 报告能区分"没睡"和"睡了被弄醒"）
    wakelog_sleep();

    // 面板睡眠（VL 轨保持 → 触摸 IC 仍供电，触摸可唤醒）
    bsp_display_panel_sleep();

    // 唤醒源：Key1（外部 10K 上拉，按下为低）+ TP_INT（触摸时低脉冲）
    // 睡前检查 TP_INT 电平：若已为低（触摸事件未读/INT 常低），立即剔除触摸唤醒源，
    // 否则 ext1 会在入睡瞬间误唤醒（表现为"灭屏 ~11s 后屏幕自己亮"）
    uint64_t mask = 1ULL << PIN_KEY1;
    int tp_lvl = gpio_get_level(PIN_TP_INT);
    uint8_t fake_wakes = ui_fake_wake_count();
    if (tp_lvl == 1 && fake_wakes < 3) {
        rtc_gpio_pullup_en(GPIO_NUM_11);   // 防悬空误唤醒；RTCIO 域保持供电
        mask |= 1ULL << PIN_TP_INT;
    } else if (fake_wakes >= 3) {
        ESP_LOGW(TAG, "touch wake disabled after %u unattended wakeups", fake_wakes);
    } else {
        ESP_LOGW(TAG, "TP_INT low (%d) at sleep entry, touch wake disabled", tp_lvl);
    }
    esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON);
    esp_sleep_enable_ext1_wakeup_io(mask, ESP_EXT1_WAKEUP_ANY_LOW);
    // 不能用 esp_deep_sleep(0) 表示"不定时"：IDF v6.1 实现会无条件装 0μs 定时器，
    // 入睡瞬间即到点唤醒 → 重启 → 开机亮屏（电池模式"灭屏 ~11s 自亮"根因，wkl bcause=4 取证）
    if (timer_s) esp_sleep_enable_timer_wakeup((uint64_t)timer_s * 1000000ULL);
    esp_deep_sleep_start();
}

// ---- LVGL 定时刷新（在 LVGL 任务上下文，自带锁）----
static void ui_timer_cb(lv_timer_t *t)
{
    (void)t;

    // 电池 5s 一刷（挂在这个 200ms timer 里做节流）
    static int64_t last_batt = 0;
    static int low_batt_cnt = 0;
    static int64_t ds_grace_at = 0;   // 深睡宽限起点
    int64_t now = esp_timer_get_time() / 1000;
    if (now - last_batt > 5000) {
        last_batt = now;
        g_model.batt_pct = bsp_pmu_battery_percent();
        g_model.charging = bsp_pmu_is_charging();
        s_usb_on = bsp_pmu_usb_connected();

        // 低电保护：≤15% 且未插 USB 且未在充电，15s 确认 → 真关机保电池
        if (g_model.batt_pct >= 0 && g_model.batt_pct <= BATT_SHUTDOWN_PCT &&
            !s_usb_on && !g_model.charging) {
            if (++low_batt_cnt >= 3) {
                ESP_LOGW(TAG, "battery %d%% <= %d%%, shutdown to protect battery",
                         g_model.batt_pct, BATT_SHUTDOWN_PCT);
                bsp_pmu_shutdown();
            }
        } else {
            low_batt_cnt = 0;
        }
    }

    // 各页轻量刷新（非当前页开销极小）
    ui_clock_tick();
    ui_idle_tick();
    ui_game_tick();
    ui_music_tick();
    ui_coding_tick();

    // 待机页自动息屏检测
    ui_manager_tick();

    // 深睡判定：息屏 + （电池供电无 USB，或 USB 在但主机 15 分钟无数据）+ 10s 宽限
    // 主机静默场景：电脑关机但 USB 口仍 5V 供电 / 插充电头——链路无意义，睡省电，触摸唤醒即回
    int64_t host_idle_ms = g_model.last_rx_ms > 0 ? now - g_model.last_rx_ms : now;
    if (ui_screen_is_off() && (!s_usb_on || host_idle_ms > 900000)) {
        if (ds_grace_at == 0) ds_grace_at = now;
        if (now - ds_grace_at >= 10000) {
            enter_deep_sleep(0);   // noreturn
        }
    } else {
        ds_grace_at = 0;
    }

    // 串口测试指令：强制进深睡（30s 定时器兜底唤醒，便于远程验证）
    if (g_dslp_req) {
        g_dslp_req = false;
        enter_deep_sleep(30);
    }
}

// ---- 按键轮询任务（Key1=GPIO0 + AXP 电源键）----
static void button_task(void *arg)
{
    (void)arg;
    int low_cnt = 0;
    bool down = false;
    int64_t down_at = 0;

    gpio_config_t io = {
        .pin_bit_mask = 1ULL << PIN_KEY1,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,   // 外部已有 10K 上拉
    };
    gpio_config(&io);

    for (;;) {
        // Key1 短按
        if (gpio_get_level(PIN_KEY1) == 0) {
            if (low_cnt < 100) low_cnt++;
        } else {
            if (down) {
                down = false;
                int64_t held = esp_timer_get_time() / 1000 - down_at;
                if (held < 600) {
                    g_model.touch_wake = false;
                    ui_fake_wake_reset();
                    bsp_display_lock(-1);
                    if (ui_screen_is_off()) ui_set_screen_off_src(false, false, "key");
                    else ui_button_event(true);
                    bsp_display_unlock();
                }
            }
            low_cnt = 0;
        }
        if (low_cnt == 3 && !down) {
            down = true;
            down_at = esp_timer_get_time() / 1000;
        }

        // AXP 电源键：短按=切页，长按=灭/亮屏
        int pek = bsp_pmu_pekey_event();
        if (pek == 1) {
            g_model.touch_wake = false;
            ui_fake_wake_reset();
            bsp_display_lock(-1);
            if (ui_screen_is_off()) ui_set_screen_off_src(false, false, "pek");
            else ui_button_event(true);
            bsp_display_unlock();
        } else if (pek == 2) {
            // 长按：息屏（手动/粘性：场景切换不自动唤醒）/亮屏
            g_model.touch_wake = false;
            ui_fake_wake_reset();
            bool off = !ui_screen_is_off();
            ui_set_screen_off_src(off, off, "pek");
        }

        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

void app_main(void)
{
    // 0. 唤醒来源诊断（深睡唤醒=重启，这里打出是谁唤醒的）
    esp_sleep_wakeup_cause_t wc = esp_sleep_get_wakeup_cause();
    if (wc != ESP_SLEEP_WAKEUP_UNDEFINED) {
        if (wc == ESP_SLEEP_WAKEUP_EXT1) {
            uint64_t pins = esp_sleep_get_ext1_wakeup_status();
            ESP_LOGI(TAG, "wakeup: EXT1 pins=0x%llx (bit0=Key1, bit11=TP_INT)", pins);
        } else {
            ESP_LOGI(TAG, "wakeup: cause=%d", (int)wc);
        }
    }

    // 1. 电源（AXP2101 + I2C 总线）
    ESP_ERROR_CHECK(bsp_pmu_init());

    // 1.05 NVS（wifi_app 里也会初始化，幂等；提前到这儿是为了 wakelog_boot 能落盘）
    esp_err_t nerr = nvs_flash_init();
    if (nerr == ESP_ERR_NVS_NO_FREE_PAGES || nerr == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        nerr = nvs_flash_init();
    }

    // 1.1 唤醒证据持久化（电池模式无串口，事后 wkl 查询）
    wakelog_boot();
    if (wc == ESP_SLEEP_WAKEUP_EXT1) {
        uint64_t pins = esp_sleep_get_ext1_wakeup_status();
        g_model.touch_wake = (pins & (1ULL << PIN_TP_INT)) != 0;
        if ((pins & (1ULL << PIN_KEY1)) != 0) ui_fake_wake_reset();
    } else {
        g_model.touch_wake = false;
        ui_fake_wake_reset();
    }

    // 1.5 IMU（QMI8658，失败仅告警不阻塞）
    bsp_imu_init();

    // 2. 显示（含屏幕供电轨、CO5300、触摸、LVGL）
    lv_display_t *disp = bsp_display_start();
    if (!disp) {
        ESP_LOGE(TAG, "display init failed, halt");
        return;
    }

    // 3. UI 三场景
    bsp_display_lock(-1);
    grokbot_init();               // GrokBot 表情动画（atlas 解析 + 60fps 播放任务）
    ui_init();
    lv_timer_t *timer = lv_timer_create(ui_timer_cb, 200, NULL);
    (void)timer;
    bsp_display_unlock();

    // 4. USB 链路 + 按键 + WiFi（校时/天气）
    pc_link_start();
    xTaskCreatePinnedToCore(button_task, "btn", 3072, NULL, 4, NULL, 0);
    wifi_app_start();

    ESP_LOGI(TAG, "pc-monitor ready");
}
