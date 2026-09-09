#pragma once
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// QMI8658 加速度计（共享 I2C 总线）
esp_err_t bsp_imu_init(void);

// 倾斜量：归一化 -1..1（约 ±45° 满量程，EMA 平滑）
// dx/dy 对应屏幕水平/垂直方向
bool bsp_imu_tilt(float *dx, float *dy);

#ifdef __cplusplus
}
#endif
