// WiFi STA + SNTP 校时 + open-meteo 天气获取
// 凭据策略：NVS（PC 下发）优先 → sdkconfig 默认值兜底 → 无凭据待配置
#include "wifi_app.h"
#include "pc_link.h"

#include "sdkconfig.h"
#include "esp_log.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "cJSON.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdio.h>
#include <string.h>
#include <time.h>

static const char *TAG = "wifi";
static volatile bool s_connected = false;
static volatile bool s_stack_up = false;   // 协议栈已初始化（凭据无关，常驻）

// NVS：namespace "wificfg"，keys "ssid"/"pass"/"lat"/"lon"
#define CFG_NS "wificfg"

static char s_ssid[33];
static char s_pass[65];
static bool s_wifi_started;
static char s_wx_lat[12];       // 天气纬度（NVS 下发，默认 sdkconfig）
static char s_wx_lon[12];       // 天气经度
static volatile bool s_wx_dirty = false;   // 地区变更 → 立即重取

static void load_creds(void)
{
    nvs_handle_t h;
    s_ssid[0] = 0;
    s_pass[0] = 0;
    if (nvs_open(CFG_NS, NVS_READONLY, &h) == ESP_OK) {
        size_t n = sizeof(s_ssid);
        nvs_get_str(h, "ssid", s_ssid, &n);
        n = sizeof(s_pass);
        nvs_get_str(h, "pass", s_pass, &n);
        n = sizeof(s_wx_lat);
        nvs_get_str(h, "lat", s_wx_lat, &n);
        n = sizeof(s_wx_lon);
        nvs_get_str(h, "lon", s_wx_lon, &n);
        nvs_close(h);
        if (s_ssid[0]) ESP_LOGI(TAG, "creds from NVS: %s", s_ssid);
        if (s_wx_lat[0]) ESP_LOGI(TAG, "wx region from NVS: %s,%s", s_wx_lat, s_wx_lon);
    }
    // sdkconfig 默认值兜底（NVS 无记录时）
    if (s_ssid[0] == 0 && strlen(CONFIG_PC_MONITOR_WIFI_SSID) > 0)
        strlcpy(s_ssid, CONFIG_PC_MONITOR_WIFI_SSID, sizeof(s_ssid));
    if (s_pass[0] == 0 && strlen(CONFIG_PC_MONITOR_WIFI_PASS) > 0)
        strlcpy(s_pass, CONFIG_PC_MONITOR_WIFI_PASS, sizeof(s_pass));
    if (s_wx_lat[0] == 0)
        strlcpy(s_wx_lat, CONFIG_PC_MONITOR_WEATHER_LAT, sizeof(s_wx_lat));
    if (s_wx_lon[0] == 0)
        strlcpy(s_wx_lon, CONFIG_PC_MONITOR_WEATHER_LON, sizeof(s_wx_lon));
}

// 应用当前凭据并连接（可反复调用：热切换）
// 时序确定性方案：先 stop（拿到稳定的 set_config 窗口）→ 设新配置 → start
//（STA_START 事件触发 event handler 里的 esp_wifi_connect）
static void apply_and_connect(void)
{
    wifi_config_t wc = {};
    strlcpy((char *)wc.sta.ssid, s_ssid, sizeof(wc.sta.ssid));
    strlcpy((char *)wc.sta.password, s_pass, sizeof(wc.sta.password));

    if (s_wifi_started) {
        esp_wifi_stop();   // 连接/已连接状态下 set_config 会报 ESP_ERR_WIFI_STATE
    }

    esp_err_t ret = esp_wifi_set_config(WIFI_IF_STA, &wc);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "set_config failed: %s", esp_err_to_name(ret));
        return;
    }

    s_connected = false;
    ret = esp_wifi_start();
    s_wifi_started = true;
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "wifi start failed: %s", esp_err_to_name(ret));
        return;
    }
    ESP_LOGI(TAG, "wifi connecting: %s", s_ssid);
}

static void event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        s_connected = false;
        // 常见原因码：201=找不到 AP，15=密码错误/握手超时，2=AP 拒绝认证
        // 该行会透传到 PC 客户端日志区，便于 debug 连不上的原因
        const wifi_event_sta_disconnected_t *disc = data;
        ESP_LOGW(TAG, "wifi disconnected (reason=%d), retrying", disc->reason);
        esp_wifi_connect();   // 自动重连
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        s_connected = true;
        ESP_LOGI(TAG, "got ip, weather=%s", g_model.weather.valid ? "cached" : "none");
    }
}

// SNTP 同步回调：打日志确认校时成功（透传到 PC 客户端日志区）
static void sntp_sync_cb(struct timeval *tv)
{
    time_t t = tv->tv_sec;
    struct tm tmr;
    localtime_r(&t, &tmr);
    ESP_LOGI(TAG, "SNTP synced: %04d-%02d-%02d %02d:%02d:%02d",
             tmr.tm_year + 1900, tmr.tm_mon + 1, tmr.tm_mday,
             tmr.tm_hour, tmr.tm_min, tmr.tm_sec);
}

// ---- 天气（open-meteo，免 key，地区可由 PC 下发）----
static void fetch_weather(void)
{
    char url[320];
    snprintf(url, sizeof(url),
             "https://api.open-meteo.com/v1/forecast?latitude=%s&longitude=%s"
             "&current=temperature_2m,weather_code"
             "&daily=weather_code,temperature_2m_max,temperature_2m_min"
             "&forecast_days=3&timezone=auto",
             s_wx_lat, s_wx_lon);

    esp_http_client_config_t cfg = {};
    cfg.url = url;
    cfg.crt_bundle_attach = esp_crt_bundle_attach;
    cfg.timeout_ms = 12000;
    cfg.buffer_size = 2048;

    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) return;

    char *buf = malloc(2048);
    int len = 0;
    if (buf) {
        if (esp_http_client_open(client, 0) == ESP_OK) {
            esp_http_client_fetch_headers(client);
            len = esp_http_client_read(client, buf, 2047);
            if (len > 0) buf[len] = 0;
            esp_http_client_close(client);
        }
    }
    esp_http_client_cleanup(client);

    if (len <= 0) {
        ESP_LOGW(TAG, "weather fetch failed");
        free(buf);
        return;
    }

    cJSON *root = cJSON_Parse(buf);
    free(buf);
    if (!root) return;
    cJSON *cur = cJSON_GetObjectItem(root, "current");
    if (cur) {
        const cJSON *t = cJSON_GetObjectItem(cur, "temperature_2m");
        const cJSON *c = cJSON_GetObjectItem(cur, "weather_code");
        if (cJSON_IsNumber(t) && cJSON_IsNumber(c)) {
            g_model.weather.temp = (float)t->valuedouble;
            g_model.weather.code = (int)c->valuedouble;
            g_model.weather.valid = true;
            ESP_LOGI(TAG, "weather: %.1fC code=%d", g_model.weather.temp, g_model.weather.code);
        }
    }
    cJSON *daily = cJSON_GetObjectItem(root, "daily");
    if (daily) {
        const cJSON *codes = cJSON_GetObjectItem(daily, "weather_code");
        const cJSON *tmax  = cJSON_GetObjectItem(daily, "temperature_2m_max");
        const cJSON *tmin  = cJSON_GetObjectItem(daily, "temperature_2m_min");
        int n = cJSON_GetArraySize(codes);
        if (n > PC_WEATHER_DAYS) n = PC_WEATHER_DAYS;
        for (int i = 0; i < PC_WEATHER_DAYS; i++) {
            g_model.weather.daily[i].valid = false;
            if (i >= n) continue;
            const cJSON *c = cJSON_GetArrayItem(codes, i);
            const cJSON *hi = cJSON_GetArrayItem(tmax, i);
            const cJSON *lo = cJSON_GetArrayItem(tmin, i);
            if (cJSON_IsNumber(c) && cJSON_IsNumber(hi) && cJSON_IsNumber(lo)) {
                g_model.weather.daily[i].code = (int)c->valuedouble;
                g_model.weather.daily[i].tmax = (float)hi->valuedouble;
                g_model.weather.daily[i].tmin = (float)lo->valuedouble;
                g_model.weather.daily[i].valid = true;
            }
        }
    }
    cJSON_Delete(root);
}

static void weather_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(4000));   // 等待联网
    int idle = 60;                     // 初始 60：联网后立即取一次
    for (;;) {
        if (s_wx_dirty) {              // 地区刚变更 → 立即重取
            s_wx_dirty = false;
            if (s_connected) { fetch_weather(); idle = 0; }
        } else if (s_connected) {
            // 已取到：15 分钟一刷；尚未取到：60s 重试（覆盖"联网晚于任务启动"的情况）
            int period = g_model.weather.valid ? 15 * 60 : 60;
            if (idle >= period) { fetch_weather(); idle = 0; }
        }
        vTaskDelay(pdMS_TO_TICKS(1000));
        idle++;
    }
}

const char *wifi_app_wx_lat(void) { return s_wx_lat; }
const char *wifi_app_wx_lon(void) { return s_wx_lon; }

// PC 下发天气地区：写 NVS → 清缓存 → 立即重取
bool wifi_app_set_weather(const char *lat, const char *lon)
{
    if (!lat || !lat[0] || !lon || !lon[0]) return false;

    nvs_handle_t h;
    if (nvs_open(CFG_NS, NVS_READWRITE, &h) != ESP_OK) return false;
    nvs_set_str(h, "lat", lat);
    nvs_set_str(h, "lon", lon);
    nvs_commit(h);
    nvs_close(h);

    strlcpy(s_wx_lat, lat, sizeof(s_wx_lat));
    strlcpy(s_wx_lon, lon, sizeof(s_wx_lon));
    g_model.weather.valid = false;   // 清缓存，屏幕暂不显示旧城市数据
    s_wx_dirty = true;               // 天气任务立即重取
    ESP_LOGI(TAG, "wx region updated: %s,%s", s_wx_lat, s_wx_lon);
    return true;
}

bool wifi_app_is_connected(void)
{
    return s_connected;
}

const char *wifi_app_ssid(void)
{
    return s_ssid;
}

// PC 下发凭据：写 NVS → 热应用。
// ssid 为空串 = 清除（回 sdkconfig 默认/待配置）。
bool wifi_app_set_credentials(const char *ssid, const char *pass)
{
    if (!s_stack_up) return false;

    nvs_handle_t h;
    if (nvs_open(CFG_NS, NVS_READWRITE, &h) != ESP_OK) {
        ESP_LOGE(TAG, "nvs open rw failed");
        return false;
    }
    if (ssid[0]) {
        nvs_set_str(h, "ssid", ssid);
        nvs_set_str(h, "pass", pass ? pass : "");
    } else {
        nvs_erase_key(h, "ssid");   // 只清凭据，保留天气地区（lat/lon）
        nvs_erase_key(h, "pass");
    }
    nvs_commit(h);
    nvs_close(h);

    // 重新加载并应用（含回退逻辑）
    nvs_handle_t h2;
    s_ssid[0] = 0; s_pass[0] = 0;
    if (nvs_open(CFG_NS, NVS_READONLY, &h2) == ESP_OK) {
        size_t n = sizeof(s_ssid);
        nvs_get_str(h2, "ssid", s_ssid, &n);
        n = sizeof(s_pass);
        nvs_get_str(h2, "pass", s_pass, &n);
        nvs_close(h2);
    }
    if (s_ssid[0] == 0 && strlen(CONFIG_PC_MONITOR_WIFI_SSID) > 0)
        strlcpy(s_ssid, CONFIG_PC_MONITOR_WIFI_SSID, sizeof(s_ssid));
    if (s_pass[0] == 0 && strlen(CONFIG_PC_MONITOR_WIFI_PASS) > 0)
        strlcpy(s_pass, CONFIG_PC_MONITOR_WIFI_PASS, sizeof(s_pass));

    if (s_ssid[0]) {
        apply_and_connect();
        ESP_LOGI(TAG, "wifi cfg updated: %s", s_ssid);
    } else {
        s_connected = false;
        if (s_wifi_started) {
            esp_wifi_disconnect();
            esp_wifi_stop();     // 无凭据时彻底停掉射频，等待 PC 下发配置
            s_wifi_started = false;
        }
        ESP_LOGI(TAG, "wifi cfg cleared");
    }
    return true;
}

void wifi_app_start(void)
{
    // NVS（WiFi 校准数据 + 凭据存储都需要）
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }

    load_creds();

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t wcfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&wcfg));

    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, event_handler, NULL));

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    // 注意：这里不 esp_wifi_start()，由 apply_and_connect 设好配置后再启动，
    // 否则 WiFi 会用 NVS 旧配置自动发起连接，与新配置产生竞态
    s_stack_up = true;

    // SNTP 校时（国内源优先），时区东八区
    // 注意：不用 ESP_NETIF_SNTP_DEFAULT_CONFIG_MULTIPLE 宏（花括号内逗号会分裂宏参数）
    esp_sntp_config_t sntp_cfg = {
        .smooth_sync = false,
        .server_from_dhcp = false,
        .wait_for_sync = true,
        .start = true,               // init 时自动启动
        .sync_cb = sntp_sync_cb,     // 同步成功日志（透传到 PC 客户端可确认校时）
        .renew_servers_after_new_IP = false,
        .ip_event_to_renew = IP_EVENT_STA_GOT_IP,
        .index_of_first_server = 0,
        .num_of_servers = 2,
        .servers = {"ntp.aliyun.com", "pool.ntp.org"},
    };
    esp_netif_sntp_init(&sntp_cfg);
    setenv("TZ", "CST-8", 1);
    tzset();

    // 钉到 CPU1：CPU0 已挤着 lvgl/WiFi/btn 等任务，天气首次 TLS 握手 + 渲染高峰
    // 会把 IDLE0 饿过 5s 触发 task_wdt；挪到 CPU1（grokbot/pc_link 优先级更高可抢占）分担
    xTaskCreatePinnedToCore(weather_task, "weather", 8192, NULL, 3, NULL, 1);

    // 无凭据：协议栈常驻等待 PC 下发（{"t":"wifi"}），有则直接连接
    if (s_ssid[0]) {
        apply_and_connect();
        ESP_LOGI(TAG, "wifi started (%s)", s_ssid);
    } else {
        ESP_LOGI(TAG, "no wifi creds, waiting for PC provisioning");
    }
}
