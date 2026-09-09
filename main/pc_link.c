#include "pc_link.h"
#include "ui_manager.h"
#include "wifi_app.h"

#include "esp_log.h"
#include "esp_timer.h"
#include "esp_stdio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/usb_serial_jtag.h"
#include "cJSON.h"
#include <string.h>
#include <stdio.h>

static const char *TAG = "link";

pc_model_t g_model = {
    .pc_scene = PC_SCENE_NONE,
    .link_alive = false,
    .batt_pct = 100,
};

volatile bool g_dslp_req = false;

static char s_line[512];
static int  s_len = 0;

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

// 发送一行（带 \n）
static void send_line(const char *s)
{
    usb_serial_jtag_write_bytes((const uint8_t *)s, strlen(s), 10);
    usb_serial_jtag_write_bytes((const uint8_t *)"\n", 1, 10);
}

// 发送控制指令到 PC（音乐控制等）
void pc_link_send_ctrl(const char *action)
{
    char buf[64];
    snprintf(buf, sizeof(buf), "{\"t\":\"ctrl\",\"a\":\"%s\"}", action);
    send_line(buf);
}

// JSON 取值辅助（缺字段容错）
static double jnum(const cJSON *o, const char *k, double def)
{
    const cJSON *v = cJSON_GetObjectItem(o, k);
    return cJSON_IsNumber(v) ? v->valuedouble : def;
}

static void jstr(const cJSON *o, const char *k, char *dst, size_t n)
{
    const cJSON *v = cJSON_GetObjectItem(o, k);
    if (cJSON_IsString(v) && v->valuestring) strlcpy(dst, v->valuestring, n);
}

// 可选时钟字段（任何场景都可带 "clock":"HH:MM:SS"，供待机页时钟兜底走秒）
static void try_parse_clock(const cJSON *root)
{
    const cJSON *ck = cJSON_GetObjectItem(root, "clock");
    if (cJSON_IsString(ck) && ck->valuestring && ck->valuestring[0]) {
        strlcpy(g_model.web.clock, ck->valuestring, sizeof(g_model.web.clock));
        g_model.web.clock_recv_ms = now_ms();
    }
}

static void handle_json(const char *json, size_t len)
{
    cJSON *root = cJSON_ParseWithLength(json, len);
    if (!root) return;

    const cJSON *t = cJSON_GetObjectItem(root, "t");
    if (cJSON_IsString(t) && t->valuestring) {
        if (strcmp(t->valuestring, "g") == 0) {
            pc_game_data_t *d = &g_model.game;
            d->fps   = jnum(root, "fps", 0);
            d->ft    = jnum(root, "ft", 0);
            d->cpu   = jnum(root, "cpu", 0);
            d->cpu_t = jnum(root, "cpuT", 0);
            d->cpu_v = jnum(root, "cpuV", 0);
            d->cpu_f = jnum(root, "cpuF", 0);
            d->cpu_w = jnum(root, "cpuW", 0);
            d->gpu   = jnum(root, "gpu", 0);
            d->gpu_t = jnum(root, "gpuT", 0);
            d->gpu_f = jnum(root, "gpuF", 0);
            d->gpu_m = jnum(root, "gpuM", 0);
            d->gpu_w = jnum(root, "gpuW", 0);
            d->ram   = jnum(root, "ram", 0);
            try_parse_clock(root);
            g_model.last_rx_ms = now_ms();
            g_model.link_alive = true;
            ui_set_pc_scene(PC_SCENE_GAME);
        } else if (strcmp(t->valuestring, "m") == 0) {
            // 音乐：{"t":"m","title":..,"artist":..,"pos":0-100,"cur":s,"dur":s,"pl":0/1}
            pc_music_data_t *d = &g_model.music;
            jstr(root, "title", d->title, sizeof(d->title));
            jstr(root, "artist", d->artist, sizeof(d->artist));
            d->pos  = (int)jnum(root, "pos", 0);
            d->cur_s = (int)jnum(root, "cur", 0);
            d->dur_s = (int)jnum(root, "dur", 0);
            d->playing = jnum(root, "pl", 0) != 0;
            d->active = true;
            try_parse_clock(root);
            g_model.last_rx_ms = now_ms();
            g_model.link_alive = true;
            ui_set_pc_scene(PC_SCENE_MUSIC);
        } else if (strcmp(t->valuestring, "w") == 0) {
            pc_web_data_t *d = &g_model.web;
            const cJSON *v;
            if ((v = cJSON_GetObjectItem(root, "up")) && cJSON_IsString(v))
                strlcpy(d->uptime, v->valuestring, sizeof(d->uptime));
            if ((v = cJSON_GetObjectItem(root, "title")) && cJSON_IsString(v))
                strlcpy(d->title, v->valuestring, sizeof(d->title));
            d->use_s = (int)jnum(root, "use", d->use_s);   // 浏览器累计使用秒（缺字段保旧值）
            try_parse_clock(root);
            g_model.last_rx_ms = now_ms();
            g_model.link_alive = true;
            ui_set_pc_scene(PC_SCENE_WEB);
        } else if (strcmp(t->valuestring, "i") == 0) {
            try_parse_clock(root);
            g_model.last_rx_ms = now_ms();
            g_model.link_alive = true;
            ui_set_pc_scene(PC_SCENE_IDLE);
        } else if (strcmp(t->valuestring, "wifi") == 0) {
            // PC 下发 WiFi 凭据：{"t":"wifi","ssid":"...","pass":"..."}（空 ssid=清除）
            char ssid[33] = {0}, pass[65] = {0};
            jstr(root, "ssid", ssid, sizeof(ssid));
            jstr(root, "pass", pass, sizeof(pass));
            bool ok = wifi_app_set_credentials(ssid, pass);
            send_line(ok ? "{\"t\":\"wifi\",\"ok\":true}" : "{\"t\":\"wifi\",\"ok\":false}");
        } else if (strcmp(t->valuestring, "dslp") == 0) {
            // 测试：强制深睡（30s 定时器兜底唤醒），由 ui_timer_cb 执行
            g_dslp_req = true;
            send_line("{\"t\":\"dslp\",\"ok\":true}");
        } else if (strcmp(t->valuestring, "wx") == 0) {
            // PC 下发天气地区：{"t":"wx","lat":"39.90","lon":"116.40"}
            char lat[12] = {0}, lon[12] = {0};
            jstr(root, "lat", lat, sizeof(lat));
            jstr(root, "lon", lon, sizeof(lon));
            bool ok = wifi_app_set_weather(lat, lon);
            send_line(ok ? "{\"t\":\"wx\",\"ok\":true}" : "{\"t\":\"wx\",\"ok\":false}");
        } else if (strcmp(t->valuestring, "getwifi") == 0) {
            // 查询设备状态：SSID + 联网 + 天气地区 + 当前时钟（客户端状态显示/诊断用）
            char buf[128];
            int h, m, s;
            char tbuf[10] = "--:--:--";
            if (ui_get_local_time(&h, &m, &s))
                snprintf(tbuf, sizeof(tbuf), "%02d:%02d:%02d", h, m, s);
            snprintf(buf, sizeof(buf),
                     "{\"t\":\"wifi\",\"ssid\":\"%s\",\"up\":%s,\"lat\":\"%s\",\"lon\":\"%s\",\"time\":\"%s\"}",
                     wifi_app_ssid(), wifi_app_is_connected() ? "true" : "false",
                     wifi_app_wx_lat(), wifi_app_wx_lon(), tbuf);
            send_line(buf);
        }
    }
    cJSON_Delete(root);
}

static void link_task(void *arg)
{
    (void)arg;
    uint8_t buf[256];
    int64_t last_hb = 0;

    // 上线通知
    send_line("{\"t\":\"hello\",\"fw\":\"1.0\"}");

    for (;;) {
        // 非阻塞读
        size_t n = usb_serial_jtag_read_bytes(buf, sizeof(buf), 0);
        if (n > 0) {
            for (size_t i = 0; i < n; i++) {
                char c = (char)buf[i];
                if (c == '\r') continue;
                if (c == '\n') {
                    if (s_len > 0) {
                        handle_json(s_line, s_len);
                        s_len = 0;
                    }
                } else if (s_len < (int)sizeof(s_line) - 1) {
                    s_line[s_len++] = c;
                } else {
                    s_len = 0;   // 超长丢弃重同步
                }
            }
        }

        // 5s 心跳
        int64_t now = now_ms();
        if (now - last_hb > 5000) {
            last_hb = now;
            send_line("{\"t\":\"hb\"}");
        }

        // 链路超时判定：10s 无数据 → 显示断连
        if (g_model.link_alive && now - g_model.last_rx_ms > 10000) {
            g_model.link_alive = false;
            ESP_LOGI(TAG, "link timeout");
        }

        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

void pc_link_start(void)
{
    // 安装 console IO 驱动（内部完成 usb_serial_jtag_driver_install）
    // 日志与数据链路共用同一驱动路径，写入按行原子序列化
    esp_err_t err = esp_stdio_install_io_driver();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "stdio driver install failed: %s", esp_err_to_name(err));
        return;
    }
    xTaskCreatePinnedToCore(link_task, "pc_link", 4096, NULL, 5, NULL, 1);
}
