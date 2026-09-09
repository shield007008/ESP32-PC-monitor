#pragma once
#include "esp_err.h"
#include "driver/i2c_master.h"
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// 初始化 AXP2101：I2C 总线 + 充电策略 + 屏幕供电轨（ALDO3）+ PEK 中断配置
esp_err_t bsp_pmu_init(void);

// 开启屏幕供电轨 ALDO3（亮屏必须；幂等）
void bsp_pmu_display_rail_on(void);

// 获取共享 I2C 总线句柄（触摸等设备复用）
i2c_master_bus_handle_t bsp_pmu_i2c_bus(void);

// 电池信息
int  bsp_pmu_battery_percent(void);   // 0~100，无电池返回 -1
int  bsp_pmu_battery_voltage_mv(void);
bool bsp_pmu_usb_connected(void);
bool bsp_pmu_is_charging(void);       // 充电中（充电器激活且未充满）

// AXP 电源键事件轮询（板子 AXP_IRQ 未接 GPIO，走 I2C 轮询）
// 返回 0=无 1=短按 2=长按
int bsp_pmu_pekey_event(void);

void bsp_pmu_shutdown(void);

#ifdef __cplusplus
}
#endif
