#include "bsp_display.h"
#include "bsp_pmu.h"
#include "ui_manager.h"

#include "esp_log.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "driver/spi_master.h"
#include "driver/i2c_master.h"
#include "driver/gpio.h"

#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_co5300.h"
#include "esp_lcd_touch.h"
#include "esp_lcd_touch_cst9217.h"
#include "esp_lv_adapter.h"
#include "nvs.h"

static const char *TAG = "bsp";

#define LCD_SPI_NUM     (SPI2_HOST)
#define LCD_BITS_PP      16
#define I2C_CLK_HZ      400000

static esp_lcd_panel_handle_t s_panel = NULL;
static esp_lcd_panel_io_handle_t s_io = NULL;
static esp_lcd_touch_handle_t s_touch = NULL;
static lv_indev_t *s_indev = NULL;
static uint8_t s_brightness = 200;
static int s_user_pct = UI_BRIGHTNESS_PCT;   // 用户亮度设定（NVS "disp"/"bri" 持久化）

// 开机载入用户亮度（无记录则默认 UI_BRIGHTNESS_PCT）
static void brightness_load(void)
{
    nvs_handle_t h;
    if (nvs_open("disp", NVS_READONLY, &h) == ESP_OK) {
        uint8_t v = 0;
        if (nvs_get_u8(h, "bri", &v) == ESP_OK && v >= 1 && v <= 100) s_user_pct = v;
        nvs_close(h);
    }
}

int bsp_display_brightness_get_user(void)
{
    return s_user_pct;
}

// 用户设定亮度：即时生效 + NVS 保存（滑块调节完成时调用）
esp_err_t bsp_display_brightness_set_user(int percent)
{
    if (percent < 1 || percent > 100) return ESP_ERR_INVALID_ARG;
    s_user_pct = percent;
    nvs_handle_t h;
    if (nvs_open("disp", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "bri", (uint8_t)percent);
        nvs_commit(h);
        nvs_close(h);
    }
    return bsp_display_brightness_set(percent);
}

// CO5300 官方出厂初始化序列（waveshare__esp32_s3_touch_amoled_1_75 BSP 原版）
static const co5300_lcd_init_cmd_t lcd_init_cmds[] = {
    {0xFE, (uint8_t[]){0x20}, 1, 0},
    {0x19, (uint8_t[]){0x10}, 1, 0},
    {0x1C, (uint8_t[]){0xA0}, 1, 0},

    {0xFE, (uint8_t[]){0x00}, 1, 0},
    {0xC4, (uint8_t[]){0x80}, 1, 0},
    {0x3A, (uint8_t[]){0x55}, 1, 0},
    // 按 DCS：0x35 = TE On（参数 0x00）、0x34 = TE Off。此处保留出厂序列原样写入；
    // 能确定的只是适配器侧未启用 TE 同步（TEAR_AVOID_NONE，TE_SYNC 队列溢出黑屏弃用），
    // 面板是否实际输出 TE 未经实测验证，不作断言。
    {0x35, (uint8_t[]){0x00}, 1, 0},
    {0x53, (uint8_t[]){0x20}, 1, 0},
    {0x51, (uint8_t[]){0xFF}, 1, 0},
    {0x63, (uint8_t[]){0xFF}, 1, 0},
    {0x2A, (uint8_t[]){0x00, 0x06, 0x01, 0xD7}, 4, 0},
    {0x2B, (uint8_t[]){0x00, 0x00, 0x01, 0xD1}, 4, 600},
    {0x11, NULL, 0, 600},
    {0x29, NULL, 0, 0},
};

// LVGL 脏区域 2 像素对齐（官方 BSP：CO5300 奇数坐标渲染异常）
static void rounder_event_cb(lv_event_t *e)
{
    lv_area_t *area = (lv_area_t *)lv_event_get_param(e);
    uint16_t x1 = area->x1, x2 = area->x2, y1 = area->y1, y2 = area->y2;
    area->x1 = (x1 >> 1) << 1;
    area->y1 = (y1 >> 1) << 1;
    area->x2 = ((x2 >> 1) << 1) + 1;
    area->y2 = ((y2 >> 1) << 1) + 1;
}

static lv_display_t *display_lcd_init(void)
{
    // QSPI 总线
    const spi_bus_config_t buscfg = CO5300_PANEL_BUS_QSPI_CONFIG(
        PIN_LCD_SCLK, PIN_LCD_DATA0, PIN_LCD_DATA1, PIN_LCD_DATA2, PIN_LCD_DATA3,
        LCD_H_RES * LCD_V_RES * LCD_BITS_PP / 8);
    ESP_ERROR_CHECK(spi_bus_initialize(LCD_SPI_NUM, &buscfg, SPI_DMA_CH_AUTO));

    // panel IO
    const esp_lcd_panel_io_spi_config_t io_config = CO5300_PANEL_IO_QSPI_CONFIG(PIN_LCD_CS, NULL, NULL);
    esp_lcd_panel_io_handle_t io_handle = NULL;
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)LCD_SPI_NUM, &io_config, &io_handle));

    // 官方 BSP 原版流程：自定义序列 + set_gap + reset + init + disp_on
    co5300_vendor_config_t vendor_config = {
        .init_cmds = lcd_init_cmds,
        .init_cmds_size = sizeof(lcd_init_cmds) / sizeof(lcd_init_cmds[0]),
        .flags = {
            .use_qspi_interface = 1,
        },
    };
    const esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = PIN_LCD_RST,   // GPIO1（原理图确认；官方 pin_config 误写 39）
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = LCD_BITS_PP,
        .vendor_config = &vendor_config,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_co5300(io_handle, &panel_config, &s_panel));
    esp_lcd_panel_set_gap(s_panel, 0x06, 0);   // 圆屏 RAM 从第 6 列开始
    esp_lcd_panel_reset(s_panel);
    esp_lcd_panel_init(s_panel);
    esp_lcd_panel_disp_on_off(s_panel, true);
    s_io = io_handle;

    // LVGL 显示适配（官方 BSP 同款配置：50 行 partial + PSRAM 双缓冲）
    esp_lv_adapter_display_config_t disp_cfg = {
        .panel = s_panel,
        .panel_io = s_io,
        .profile = {
            .interface = ESP_LV_ADAPTER_PANEL_IF_OTHER,
            .rotation = ESP_LV_ADAPTER_ROTATE_0,
            .hor_res = LCD_H_RES,
            .ver_res = LCD_V_RES,
            .buffer_height = 20,    /* 大缓冲实测渲染坏块，20 行为已验证正常配置 */
            .use_psram = true,
            .enable_ppa_accel = false,   // PPA 对 canvas blend 出渲染坏块（白横条/方块），实测关闭
            .require_double_buffer = true,
        },
        .tear_avoid_mode = ESP_LV_ADAPTER_TEAR_AVOID_MODE_NONE,   /* TE_SYNC 在本机队列溢出黑屏，弃用 */
    };
    lv_display_t *disp = esp_lv_adapter_register_display(&disp_cfg);
    if (!disp) return NULL;
    lv_display_add_event_cb(disp, rounder_event_cb, LV_EVENT_INVALIDATE_AREA, NULL);
    return disp;
}

// 触摸：先手动复位 TP_RST（GPIO2），驱动内 rst 传 -1
static lv_indev_t *touch_init(lv_display_t *disp)
{
    // 手动复位 CST9217
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << PIN_TP_RST,
        .mode = GPIO_MODE_OUTPUT,
    };
    gpio_config(&io);
    gpio_set_level(PIN_TP_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(20));
    gpio_set_level(PIN_TP_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(50));

    const esp_lcd_touch_config_t tp_cfg = {
        .x_max = LCD_H_RES,
        .y_max = LCD_V_RES,
        .rst_gpio_num = -1,           // 复位已手动完成
        .int_gpio_num = PIN_TP_INT,
        .levels = {
            .reset = 0,
            .interrupt = 0,
        },
        .flags = {
            .swap_xy = 0,
            .mirror_x = 1,            // 圆屏坐标镜像（同参考工程 setMirrorXY(true,true)）
            .mirror_y = 1,
        },
    };
    esp_lcd_panel_io_handle_t tp_io = NULL;
    esp_lcd_panel_io_i2c_config_t tp_io_config = ESP_LCD_TOUCH_IO_I2C_CST9217_CONFIG();
    tp_io_config.scl_speed_hz = I2C_CLK_HZ;
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_i2c(bsp_pmu_i2c_bus(), &tp_io_config, &tp_io));
    ESP_ERROR_CHECK(esp_lcd_touch_new_i2c_cst9217(tp_io, &tp_cfg, &s_touch));

    const esp_lv_adapter_touch_config_t touch_cfg = ESP_LV_ADAPTER_TOUCH_DEFAULT_CONFIG(disp, s_touch);
    return esp_lv_adapter_register_touch(&touch_cfg);
}

lv_display_t *bsp_display_start(void)
{
    // 0. LVGL 适配器（创建 LVGL 任务/锁/tick，注册显示前必须初始化）
    esp_lv_adapter_config_t adapter_cfg = ESP_LV_ADAPTER_DEFAULT_CONFIG();
    adapter_cfg.task_stack_size = 16 * 1024;
    ESP_ERROR_CHECK(esp_lv_adapter_init(&adapter_cfg));

    // 1. 先开屏幕供电轨（ALDO3），等待稳定
    bsp_pmu_display_rail_on();

    // 2. LCD
    lv_display_t *disp = display_lcd_init();
    if (!disp) {
        ESP_LOGE(TAG, "LCD init failed");
        return NULL;
    }

    // 3. 触摸
    s_indev = touch_init(disp);

    // 4. 官方 BSP 同款：亮度 + 启动 LVGL 任务（init 只创建资源，start 才跑渲染）
    brightness_load();                        // 恢复用户上次设定的亮度（无记录默认 50%）
    bsp_display_brightness_set(s_user_pct);
    ESP_ERROR_CHECK(esp_lv_adapter_start());
    ESP_LOGI(TAG, "display started (touch: %s)", s_indev ? "ok" : "none");
    return disp;
}

esp_err_t bsp_display_lock(int timeout_ms)
{
    return esp_lv_adapter_lock(timeout_ms);
}

void bsp_display_unlock(void)
{
    esp_lv_adapter_unlock();
}

esp_err_t bsp_display_brightness_set(int percent)
{
    if (!s_io) return ESP_ERR_INVALID_STATE;
    if (percent < 0 || percent > 100) return ESP_ERR_INVALID_ARG;
    s_brightness = (uint8_t)(percent * 255 / 100);
    // QSPI 编码：0x51 命令（0x02 前缀 = 1 线命令 + 4 线数据）
    uint32_t lcd_cmd = 0x51;
    lcd_cmd &= 0xff;
    lcd_cmd <<= 8;
    lcd_cmd |= 0x02 << 24;
    uint8_t param = s_brightness;
    return esp_lcd_panel_io_tx_param(s_io, lcd_cmd, &param, 1);
}

esp_err_t bsp_display_panel_sleep(void)
{
    if (!s_io) return ESP_ERR_INVALID_STATE;
    // DCS SLPIN(0x10)：面板停扫，电流降到 µA 级（供电轨保持，触摸仍可用作唤醒源）
    uint32_t lcd_cmd = 0x10;
    lcd_cmd &= 0xff;
    lcd_cmd <<= 8;
    lcd_cmd |= 0x02 << 24;
    esp_err_t ret = esp_lcd_panel_io_tx_param(s_io, lcd_cmd, NULL, 0);
    vTaskDelay(pdMS_TO_TICKS(20));   // SLPIN 生效等待
    return ret;
}
