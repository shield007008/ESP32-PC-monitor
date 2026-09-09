#pragma once
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// WiFi 联网（SNTP 校时 + open-meteo 天气）。
// 凭据优先级：NVS（PC 下发）→ sdkconfig 默认 → 无凭据待配置（协议栈常驻等待下发）。
void wifi_app_start(void);
bool wifi_app_is_connected(void);

// PC 下发凭据（热切换，无需重启/重烧）：写 NVS 后立即应用。
// ssid 为空串 = 清除 NVS 记录，回退 sdkconfig 默认/待配置。
bool wifi_app_set_credentials(const char *ssid, const char *pass);

// 当前生效的 SSID（待配置时为空串）
const char *wifi_app_ssid(void);

// PC 下发天气地区（写 NVS，清缓存后立即重取）
bool wifi_app_set_weather(const char *lat, const char *lon);

// 当前生效的天气地区
const char *wifi_app_wx_lat(void);
const char *wifi_app_wx_lon(void);

#ifdef __cplusplus
}
#endif
