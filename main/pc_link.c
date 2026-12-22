#include "pc_link.h"
#include "ui_manager.h"
#include "ui_pages.h"
#include "wifi_app.h"
#include "bsp_audio.h"

#include "esp_log.h"
#include "esp_timer.h"
#include "esp_stdio.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "driver/usb_serial_jtag.h"
#include "cJSON.h"
#include "nvs.h"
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

// USB-Serial-JTAG 是 JSON、PCM 和 ESP_LOG 共用的字节流，所有写入必须串行化
static SemaphoreHandle_t s_tx_lock;
static vprintf_like_t s_log_vprintf;

static int locked_log_vprintf(const char *format, va_list args)
{
    // 拿锁限时：USB 无主机读取时锁可能被写超时路径长期占用，日志超时丢弃，防止全局死锁
    if (s_tx_lock && xSemaphoreTake(s_tx_lock, pdMS_TO_TICKS(250)) != pdTRUE) return 0;
    int ret = s_log_vprintf ? s_log_vprintf(format, args) : 0;
    if (s_tx_lock) xSemaphoreGive(s_tx_lock);
    return ret;
}

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

// 写完整个缓冲；per_try=单次驱动写等待，total_ms=总限时（超时丢弃剩余字节）。
// 无主机读取 USB 时 TX 缓冲写满，必须限时放弃，否则持锁死等 → 心跳/tick/渲染全卡 → 整机冻结
static bool write_all(const uint8_t *data, size_t len, TickType_t per_try, int total_ms)
{
    size_t sent = 0;
    int64_t deadline = now_ms() + total_ms;
    while (sent < len) {
        int n = usb_serial_jtag_write_bytes(data + sent, len - sent, per_try);
        if (n < 0) return false;
        if (n == 0) {
            if (now_ms() >= deadline) return false;   // 超时：丢弃剩余数据，保系统存活
            vTaskDelay(1);
            continue;
        }
        sent += (size_t)n;
    }
    return true;
}

static void send_line(const char *s)
{
    if (!s_tx_lock) return;
    if (xSemaphoreTake(s_tx_lock, pdMS_TO_TICKS(250)) != pdTRUE) return;   // 拿不到锁丢弃
    write_all((const uint8_t *)s, strlen(s), pdMS_TO_TICKS(100), 500);
    write_all((const uint8_t *)"\n", 1, pdMS_TO_TICKS(100), 500);
    xSemaphoreGive(s_tx_lock);
}

// 发送控制指令到 PC（音乐控制等）
void pc_link_send_ctrl(const char *action)
{
    char buf[64];
    snprintf(buf, sizeof(buf), "{\"t\":\"ctrl\",\"a\":\"%s\"}", action);
    send_line(buf);
}

// 发送音频二进制帧：AA 55 len_lo len_hi + PCM
// 无主机读取时丢弃整帧（实时语音宁丢勿堵），防止 8192B TX 缓冲满后持锁死等
void pc_link_send_audio(const uint8_t *pcm, size_t len)
{
    if (!s_tx_lock || len == 0 || len > 65535) return;
    uint8_t hdr[4] = { 0xAA, 0x55, (uint8_t)(len & 0xff), (uint8_t)(len >> 8) };
    if (xSemaphoreTake(s_tx_lock, pdMS_TO_TICKS(250)) != pdTRUE) return;   // 拿不到锁丢帧
    bool ok = write_all(hdr, sizeof(hdr), pdMS_TO_TICKS(100), 800) &&
              write_all(pcm, len, pdMS_TO_TICKS(100), 800);
    xSemaphoreGive(s_tx_lock);
    if (!ok) ESP_LOGW(TAG, "audio frame write incomplete: %u bytes", (unsigned)len);
}

// JSON 取值辅助（缺字段容错）
static double jnum(const cJSON *o, const char *k, double def)
{
    const cJSON *v = cJSON_GetObjectItem(o, k);
    return cJSON_IsNumber(v) ? v->valuedouble : def;
}

// strlcpy 截断可能落在 UTF-8 多字节序列中间（如中文歌名），回退到字符边界避免末尾乱码
static void utf8_trim_tail(char *s)
{
    size_t len = strlen(s);
    if (len == 0) return;
    size_t pos = len - 1;                          // 最后一个字节的下标
    size_t floor_pos = pos > 3 ? pos - 3 : 0;
    while (pos > floor_pos && ((uint8_t)s[pos] & 0xC0) == 0x80) pos--;  // 跳过续字节找首字节
    uint8_t lead = (uint8_t)s[pos];
    int need = (lead & 0x80) == 0 ? 1
             : (lead & 0xE0) == 0xC0 ? 2
             : (lead & 0xF0) == 0xE0 ? 3
             : (lead & 0xF8) == 0xF0 ? 4 : 1;
    if ((size_t)(len - pos) < (size_t)need) s[pos] = '\0';  // 序列不完整 → 截掉
}

static void jstr(const cJSON *o, const char *k, char *dst, size_t n)
{
    const cJSON *v = cJSON_GetObjectItem(o, k);
    if (cJSON_IsString(v) && v->valuestring) {
        strlcpy(dst, v->valuestring, n);
        utf8_trim_tail(dst);
    }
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

static int hex_nibble(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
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
            d->color = (uint32_t)jnum(root, "col", 0);
            d->active = true;
            try_parse_clock(root);
            g_model.last_rx_ms = now_ms();
            g_model.link_alive = true;
            ui_set_pc_scene(PC_SCENE_MUSIC);
        } else if (strcmp(t->valuestring, "v") == 0) {
            // 实时频谱：{"t":"v","b":"<31 段，每段 2 位十六进制>"}
            // 只更新频谱数据，不切场景
            const cJSON *jb = cJSON_GetObjectItem(root, "b");
            if (cJSON_IsString(jb) && jb->valuestring) {
                const char *h = jb->valuestring;
                size_t n = strlen(h) / 2;
                if (n > PC_MUSIC_BANDS) n = PC_MUSIC_BANDS;
                for (size_t i = 0; i < n; i++) {
                    int hi = hex_nibble(h[i * 2]);
                    int lo = hex_nibble(h[i * 2 + 1]);
                    if (hi < 0 || lo < 0) break;
                    g_model.music.bands[i] = (uint8_t)((hi << 4) | lo);
                }
                g_model.music.bands_ms = now_ms();
            }
            g_model.last_rx_ms = now_ms();
            g_model.link_alive = true;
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
            g_model.ai_s = (int)jnum(root, "ai", 0);   // PC 键鼠空闲秒
            g_model.ai_recv_ms = now_ms();
            g_model.last_rx_ms = now_ms();
            g_model.link_alive = true;
            ui_set_pc_scene(PC_SCENE_IDLE);
        } else if (strcmp(t->valuestring, "c") == 0) {
            // 编程场景：{"t":"c","clock":"HH:MM:SS"}
            try_parse_clock(root);
            g_model.last_rx_ms = now_ms();
            g_model.link_alive = true;
            ui_set_pc_scene(PC_SCENE_CODING);
        } else if (strcmp(t->valuestring, "vc") == 0) {
            // 语音识别回推：{"t":"vc","st":0/1/2,"txt":"..."}
            // 只更新数据模型，不切场景（用户可能停留在任意页）
            pc_coding_data_t *d = &g_model.coding;
            uint8_t st = (uint8_t)jnum(root, "st", d->st);
            ESP_LOGI(TAG, "vc st=%u running=%d", st, bsp_audio_is_running());
            if (st == PC_VOICE_LISTENING && !bsp_audio_is_running()) {
                ui_coding_voice_ready();
            } else if (st == PC_VOICE_IDLE && bsp_audio_is_running()) {
                bsp_audio_stop();
            }
            d->st = st;
            jstr(root, "txt", d->text, sizeof(d->text));
            g_model.last_rx_ms = now_ms();
            g_model.link_alive = true;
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
        } else if (strcmp(t->valuestring, "wkl") == 0) {
            // 唤醒诊断报告（电池模式"屏幕自亮"取证）：
            // sup/sbatt=上次入睡时刻与电量；bcause/bpins/brr/bcnt=本次启动的唤醒来源/引脚/复位原因/启动计数；
            // wup/wsrc=最近一次"谁点亮了屏幕"（key=按键 pek=电源键 gesture=触摸 scene=PC数据 btn=其他按键）
            char buf[224];
            uint8_t bcause = 0, brr = 0, bbatt = 0, sbatt = 0;
            uint64_t bpins = 0;
            uint32_t bcnt = 0, wup = 0, sup = 0;
            uint8_t fwcnt = 0;
            char wsrc[12] = "";
            nvs_handle_t h;
            if (nvs_open("wakelog", NVS_READONLY, &h) == ESP_OK) {
                nvs_get_u8(h, "bcause", &bcause);
                nvs_get_u64(h, "bpins", &bpins);
                nvs_get_u8(h, "brr", &brr);
                nvs_get_u32(h, "bcnt", &bcnt);
                nvs_get_u8(h, "bbatt", &bbatt);
                nvs_get_u8(h, "sbatt", &sbatt);
                nvs_get_u32(h, "sup", &sup);
                nvs_get_u32(h, "wup", &wup);
                nvs_get_u8(h, "fwcnt", &fwcnt);
                size_t sl = sizeof(wsrc);
                nvs_get_str(h, "wsrc", wsrc, &sl);
                nvs_close(h);
            }
            snprintf(buf, sizeof(buf),
                     "{\"t\":\"wkl\",\"bcause\":%u,\"bpins\":\"0x%llx\",\"brr\":%u,\"bcnt\":%lu,"
                     "\"bbatt\":%d,\"sbatt\":%d,\"sup\":%lu,\"wup\":%lu,\"wsrc\":\"%s\",\"fwcnt\":%u}",
                     bcause, (unsigned long long)bpins, brr, (unsigned long)bcnt,
                     (int)bbatt - 1, (int)sbatt - 1,
                     (unsigned long)sup, (unsigned long)wup, wsrc, fwcnt);
            send_line(buf);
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
    usb_serial_jtag_driver_config_t usb_cfg = {
        .tx_buffer_size = 8192,
        .rx_buffer_size = 1024,
    };
    esp_err_t err = usb_serial_jtag_driver_install(&usb_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "usb serial driver install failed: %s", esp_err_to_name(err));
        return;
    }
    usb_serial_jtag_vfs_use_driver();
    usb_serial_jtag_vfs_set_rx_line_endings(ESP_LINE_ENDINGS_LF);
    usb_serial_jtag_vfs_set_tx_line_endings(ESP_LINE_ENDINGS_LF);
    s_tx_lock = xSemaphoreCreateMutex();
    if (!s_tx_lock) {
        ESP_LOGE(TAG, "tx mutex create failed");
        return;
    }
    s_log_vprintf = esp_log_set_vprintf(locked_log_vprintf);
    xTaskCreatePinnedToCore(link_task, "pc_link", 4096, NULL, 5, NULL, 1);
}
