// QMI8658 加速度计封装：倾斜感应（待机页眼睛/文字跟随）
#include "bsp_imu.h"
#include "bsp_pmu.h"

#include "qmi8658.h"
#include "esp_log.h"

static const char *TAG = "imu";
static qmi8658_dev_t s_imu;
static bool s_ok = false;
static float s_fx = 0, s_fy = 0;   // EMA 平滑后的归一化重力分量

esp_err_t bsp_imu_init(void)
{
    esp_err_t err = qmi8658_init(&s_imu, bsp_pmu_i2c_bus(), QMI8658_ADDRESS_HIGH);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "QMI8658 init failed: %s", esp_err_to_name(err));
        return err;
    }
    qmi8658_set_accel_range(&s_imu, QMI8658_ACCEL_RANGE_8G);
    qmi8658_set_accel_odr(&s_imu, QMI8658_ACCEL_ODR_125HZ);
    qmi8658_set_accel_unit_mps2(&s_imu, true);
    qmi8658_enable_accel(&s_imu, true);
    s_ok = true;
    ESP_LOGI(TAG, "QMI8658 ready");
    return ESP_OK;
}

bool bsp_imu_tilt(float *dx, float *dy)
{
    if (!s_ok) return false;
    float x, y, z;
    if (qmi8658_read_accel(&s_imu, &x, &y, &z) != ESP_OK) return false;
    // 归一化 + 低通（tick 200ms）
    s_fx = s_fx * 0.82f + (x / 9.807f) * 0.18f;
    s_fy = s_fy * 0.82f + (y / 9.807f) * 0.18f;
    // 屏幕方向映射与官方重力球示例一致
    *dx = -s_fy;
    *dy = s_fx;
    return true;
}
