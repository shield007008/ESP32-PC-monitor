#include "bsp_display.h"   // 引脚定义
#include "bsp_pmu.h"

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define XPOWERS_CHIP_AXP2101
#include "XPowersLib.h"

static const char *TAG = "pmu";
static XPowersPMU s_pmu;
static bool s_ok = false;
static i2c_master_bus_handle_t s_i2c_bus = NULL;
static i2c_master_dev_handle_t s_pmu_dev = NULL;

// ---- I2C port 层（XPowersLib 回调）----
static int pmu_reg_read(uint8_t devAddr, uint8_t regAddr, uint8_t *data, uint8_t len)
{
    esp_err_t ret = i2c_master_transmit_receive(s_pmu_dev, &regAddr, 1, data, len, 100);
    return ret == ESP_OK ? 0 : -1;
}

static int pmu_reg_write(uint8_t devAddr, uint8_t regAddr, uint8_t *data, uint8_t len)
{
    uint8_t buf[16];
    buf[0] = regAddr;
    memcpy(&buf[1], data, len);
    esp_err_t ret = i2c_master_transmit(s_pmu_dev, buf, len + 1, 100);
    return ret == ESP_OK ? 0 : -1;
}

esp_err_t bsp_pmu_init(void)
{
    // I2C 主总线（板级引脚 SCL=14 SDA=15）
    // C++ 下 -Werror=missing-field-initializers 要求全部字段初始化，故用零初始化+逐项赋值
    i2c_master_bus_config_t bus_config = {};
    bus_config.i2c_port = I2C_NUM_0;
    bus_config.sda_io_num = PIN_I2C_SDA;
    bus_config.scl_io_num = PIN_I2C_SCL;
    bus_config.clk_source = I2C_CLK_SRC_DEFAULT;
    ESP_ERROR_CHECK(i2c_new_master_bus(&bus_config, &s_i2c_bus));

    i2c_device_config_t dev_config = {};
    dev_config.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    dev_config.device_address = AXP2101_SLAVE_ADDRESS;   // 0x34
    dev_config.scl_speed_hz = 400000;
    ESP_ERROR_CHECK(i2c_master_bus_add_device(s_i2c_bus, &dev_config, &s_pmu_dev));

    if (!s_pmu.begin(AXP2101_SLAVE_ADDRESS, pmu_reg_read, pmu_reg_write)) {
        ESP_LOGE(TAG, "AXP2101 begin failed");
        return ESP_FAIL;
    }

    // 充电策略：4.2V / 500mA
    s_pmu.setPrechargeCurr(XPOWERS_AXP2101_PRECHARGE_50MA);
    s_pmu.setChargerConstantCurr(XPOWERS_AXP2101_CHG_CUR_500MA);
    s_pmu.setChargerTerminationCurr(XPOWERS_AXP2101_CHG_ITERM_25MA);
    s_pmu.setChargeTargetVoltage(XPOWERS_AXP2101_CHG_VOL_4V2);

    // 测量使能
    s_pmu.enableVbusVoltageMeasure();
    s_pmu.enableBattVoltageMeasure();
    s_pmu.enableSystemVoltageMeasure();
    s_pmu.enableTemperatureMeasure();
    // 无 TS 温度检测的板子需要关掉，否则充电异常（官方例程注释）
    s_pmu.disableTSPinMeasure();

    // 中断：只要电源键事件（轮询方式）
    s_pmu.disableIRQ(XPOWERS_AXP2101_ALL_IRQ);
    s_pmu.clearIrqStatus();
    s_pmu.enableIRQ(XPOWERS_AXP2101_PKEY_SHORT_IRQ | XPOWERS_AXP2101_PKEY_LONG_IRQ);

    s_ok = true;
    ESP_LOGI(TAG, "AXP2101 ready, batt=%d%% (%dmV) vbus=%dmV",
             s_pmu.getBatteryPercent(), s_pmu.getBattVoltage(), s_pmu.getVbusVoltage());
    return ESP_OK;
}

void bsp_pmu_display_rail_on(void)
{
    if (!s_ok) return;
    // ALDO3 = 屏幕供电轨（原理图：面板 VL 轨 = 3.0V）
    // 显式设电压：AXP2101 ALDO3 默认值取决于 OTP，不能依赖默认
    s_pmu.setALDO3Voltage(3000);
    s_pmu.enableALDO3();
    vTaskDelay(pdMS_TO_TICKS(50));   // AMOLED 上电稳定
    ESP_LOGI(TAG, "ALDO3: en=%d vol=%dmV reg90=0x%02X",
             s_pmu.isEnableALDO3(), s_pmu.getALDO3Voltage(),
             s_pmu.readRegister(0x90));
}

i2c_master_bus_handle_t bsp_pmu_i2c_bus(void)
{
    return s_i2c_bus;
}

int bsp_pmu_battery_percent(void)
{
    if (!s_ok || !s_pmu.isBatteryConnect()) return -1;
    return s_pmu.getBatteryPercent();
}

int bsp_pmu_battery_voltage_mv(void)
{
    return s_ok ? s_pmu.getBattVoltage() : 0;
}

bool bsp_pmu_usb_connected(void)
{
    return s_ok && (s_pmu.getVbusVoltage() > 4000);
}

bool bsp_pmu_is_charging(void)
{
    if (!s_ok) return false;
    // 充电激活（VBUS 在位）且未处于满电截止状态
    return s_pmu.isCharging();
}

int bsp_pmu_pekey_event(void)
{
    if (!s_ok) return 0;
    s_pmu.getIrqStatus();
    if (s_pmu.isPekeyShortPressIrq()) { s_pmu.clearIrqStatus(); return 1; }
    if (s_pmu.isPekeyLongPressIrq())  { s_pmu.clearIrqStatus(); return 2; }
    return 0;
}

void bsp_pmu_shutdown(void)
{
    if (s_ok) s_pmu.shutdown();
}
