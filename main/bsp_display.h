#pragma once
#include "lvgl.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// ---- 板级引脚（原理图核实，勿用微雪官方代码中的错误值）----
// LCD QSPI: CS=12 SCLK=38 DATA0-3=4/5/6/7
// LCD_RST=GPIO1  TP_RST=GPIO2（官方 BSP 误写为 39/40，以原理图为准）
// I2C: SCL=14 SDA=15（AXP2101/ES8311/QMI8658/CST9217 共享）
// TP_INT=11  KEY1(BOOT)=GPIO0
#define PIN_LCD_CS      GPIO_NUM_12
#define PIN_LCD_SCLK    GPIO_NUM_38
#define PIN_LCD_DATA0   GPIO_NUM_4
#define PIN_LCD_DATA1   GPIO_NUM_5
#define PIN_LCD_DATA2   GPIO_NUM_6
#define PIN_LCD_DATA3   GPIO_NUM_7
#define PIN_LCD_RST     GPIO_NUM_1
#define PIN_TP_RST      GPIO_NUM_2
#define PIN_TP_INT      GPIO_NUM_11
#define PIN_LCD_TE     GPIO_NUM_13  // 面板 TE 撕裂信号（TE_SYNC 刷新同步用）
#define PIN_I2C_SCL     GPIO_NUM_14
#define PIN_I2C_SDA     GPIO_NUM_15
#define PIN_KEY1        GPIO_NUM_0

#define LCD_H_RES   466
#define LCD_V_RES   466

// 初始化显示（QSPI + CO5300 + LVGL + 触摸），内部先等待 PMU 供电就绪
// 返回 LVGL display 指针（内部已由 esp_lvgl_adapter 创建刷新任务）
lv_display_t *bsp_display_start(void);

// LVGL 线程安全锁（调用任何 lv_ API 前后）
esp_err_t bsp_display_lock(int timeout_ms);
void bsp_display_unlock(void);

// 亮度 0~100（写 CO5300 0x51 寄存器）
esp_err_t bsp_display_brightness_set(int percent);

// 用户亮度设定（NVS 持久化，开机/亮屏自动恢复）
int bsp_display_brightness_get_user(void);
esp_err_t bsp_display_brightness_set_user(int percent);   // 设定 + 保存（1~100）

// 面板进 SLPIN 睡眠（0x10）：深睡前调用，停掉扫描电流；唤醒=重启，无需恢复路径
esp_err_t bsp_display_panel_sleep(void);

#ifdef __cplusplus
}
#endif
