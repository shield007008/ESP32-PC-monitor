// ES7210 双麦克风采集（移植自微雪官方 Arduino demo 06_ES7210，MIT 协议）
// 板载 ES7210 为 I2S slave：MCLK/BCLK/LRCK 由 ESP32 输出，16kHz/16bit
// 采集 PCM 混单声道后经 WebRTC NS 降噪，再经 pc_link_send_audio 发往 PC 识别
#include "bsp_audio.h"
#include "bsp_pmu.h"
#include "pc_link.h"
#include "webrtc_ns/noise_suppression.h"

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/i2c_master.h"
#include "driver/i2s_std.h"
#include <string.h>

static const char *TAG = "audio";

// ---- 引脚（原理图核实：微雪 ESP32-S3-Touch-AMOLED-1.75C 音频部分）----
#define PIN_AUD_MCLK   GPIO_NUM_16   // ES7210 MCLK（ESP32 输出 256fs = 4.096MHz）
#define PIN_AUD_BCLK   GPIO_NUM_9    // ES7210 SCLK
#define PIN_AUD_LRCK   GPIO_NUM_45   // ES7210 LRCK
#define PIN_AUD_DIN    GPIO_NUM_10   // ES7210 ASDOUT → ESP32

#define ES7210_ADDR     0x40
#define AUD_SAMPLE_RATE 16000
#define AUD_GAIN        0x06         // ES7210 增益档位：0x00=0dB 每+1=+3dB（此处 18dB，可调）

static i2c_master_dev_handle_t s_dev;    // ES7210 I2C 设备（复用 bsp_pmu 总线）
static i2s_chan_handle_t    s_i2s_rx;     // I2S RX 通道（创建后常驻，启停用 enable/disable）
static TaskHandle_t         s_task;
static volatile bool        s_running;
static volatile bool        s_paused;
static volatile bool        s_starting;
static volatile bool        s_start_failed;
static NsHandle           *s_ns;          // WebRTC NS 实例（创建后常驻，~30KB heap）
static uint32_t           s_diag_n;       // 诊断：累计发送帧数
static int                s_diag_peak;    // 诊断：本周期原始 PCM 峰值

// ---- ES7210 寄存器读写（新 I2C master 驱动）----

static esp_err_t es_w(uint8_t reg, uint8_t val)
{
    uint8_t buf[2] = { reg, val };
    return i2c_master_transmit(s_dev, buf, 2, 50);
}

static int es_r(uint8_t reg)
{
    uint8_t val = 0;
    if (i2c_master_transmit_receive(s_dev, &reg, 1, &val, 1, 50) != ESP_OK) return -1;
    return val;
}

// 按位更新（读-改-写）
static esp_err_t es_ub(uint8_t reg, uint8_t mask, uint8_t val)
{
    int r = es_r(reg);
    if (r < 0) return ESP_FAIL;
    return es_w(reg, (uint8_t)((r & ~mask) | (mask & val)));
}

// 初始化序列照搬微雪 demo es7210_adc_init + adc_config_i2s（16k/16bit/I2S 格式/MIC1+MIC2）
static esp_err_t es7210_init(void)
{
    esp_err_t ret = ESP_OK;
    ret |= es_w(0x00, 0xff);                 // 复位
    ret |= es_w(0x00, 0x41);                 // 释放复位
    ret |= es_w(0x01, 0x1f);                 // 配置期间关 ADC 时钟
    ret |= es_w(0x09, 0x30);                 // 芯片初始状态周期
    ret |= es_w(0x0A, 0x30);                 // 上电状态周期
    // 高通滤波（demo 注释保留的 Quick setup 值）：去直流偏置 + 低频噪声
    ret |= es_w(0x22, 0x0a);                 // ADC1/2 HPF1
    ret |= es_w(0x23, 0x2a);                 // ADC1/2 HPF2
    ret |= es_w(0x40, 0xC3);                 // 模拟：vdda=3.3V，VMID 5kΩ 启动
    ret |= es_w(0x41, 0x70);                 // MIC 偏置 2.87V
    ret |= es_w(0x42, 0x70);
    ret |= es_w(0x07, 0x20);                 // OSR
    ret |= es_w(0x02, 0xC1);                 // 主时钟分频：16k@4.096MHz MCLK（dll 使能）
    ret |= es_w(0x04, 0x01);                 // lrck_div 高 8 位
    ret |= es_w(0x05, 0x00);                 // lrck_div 低 8 位
    // MIC1 + MIC2 使能（demo es7210_mic_select）
    for (int i = 0; i < 4; i++) ret |= es_ub(0x43 + i, 0x10, 0x00);
    ret |= es_w(0x4B, 0xff);
    ret |= es_w(0x4C, 0xff);
    ret |= es_ub(0x01, 0x0b, 0x00);          // 开 MIC 通路时钟
    ret |= es_w(0x4B, 0x00);
    ret |= es_ub(0x43, 0x10, 0x10);          // MIC1 使能
    ret |= es_ub(0x44, 0x10, 0x10);          // MIC2 使能
    // I2S 接口：16bit + 标准 I2S 格式，ADC1/2 → SDOUT1
    ret |= es_w(0x11, 0x60);
    ret |= es_w(0x12, 0x00);
    // 增益（两通道同值）
    ret |= es_ub(0x43, 0x0f, AUD_GAIN);
    ret |= es_ub(0x44, 0x0f, AUD_GAIN);
    return ret;
}

// 启动：开时钟 + 上电（demo es7210_start，reg01=0x14 为 MIC1/2 通路时钟）
static esp_err_t es7210_start(void)
{
    esp_err_t ret = ESP_OK;
    ret |= es_w(0x01, 0x14);                 // 开 MIC1/2 通路时钟
    ret |= es_w(0x4B, 0x00);                 // 恢复 MIC1 bias（init 后配置态为 0x00；stop 下电置 0xff，start 不恢复则采集无声）
    ret |= es_w(0x06, 0x00);                 // 上电
    ret |= es_w(0x47, 0x00);                 // MIC1 电源开
    ret |= es_w(0x48, 0x00);                 // MIC2 电源开
    return ret;
}

// 停止：MIC 下电 + 关全部时钟（demo es7210_stop）
static esp_err_t es7210_stop(void)
{
    esp_err_t ret = ESP_OK;
    ret |= es_w(0x47, 0xff);
    ret |= es_w(0x48, 0xff);
    ret |= es_w(0x4B, 0xff);
    ret |= es_w(0x4C, 0xff);
    ret |= es_w(0x01, 0x7f);                 // 全部时钟关
    ret |= es_w(0x06, 0x07);                 // 下电
    return ret;
}

// ---- 采集任务：I2S 立体声 → 混单声道 → WebRTC NS 降噪 → 二进制帧发 PC ----
// 每帧 320 立体声样本（1280B）→ 320 单声道样本（640B）≈ 20ms
// NS 按 10ms/160 样本一帧处理（算法要求），20ms 帧拆 2 段
static void audio_task(void *arg)
{
    (void)arg;
    static int16_t stereo[640];
    static int16_t mono[320];
    static int16_t ns_out[160];
    for (;;) {
        if (!s_running) {
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }
        size_t filled = 0;
        while (s_running && filled < sizeof(stereo)) {
            size_t br = 0;
            esp_err_t err = i2s_channel_read(
                s_i2s_rx,
                (uint8_t *)stereo + filled,
                sizeof(stereo) - filled,
                &br,
                pdMS_TO_TICKS(250));
            if (err != ESP_OK || br == 0) {
                ESP_LOGW(TAG, "i2s read failed: %s, bytes=%u", esp_err_to_name(err), (unsigned)filled);
                filled = 0;
                break;
            }
            filled += br;
        }
        if (filled != sizeof(stereo)) continue;
        if (s_paused) continue;               // 暂停：照常排空 DMA，仅丢弃不发
        for (int i = 0; i < 320; i++) {
            mono[i] = (int16_t)(((int32_t)stereo[2 * i] + stereo[2 * i + 1]) / 2);
        }
        {
            int peak = 0;
            for (int i = 0; i < 320; i++) {
                int a = mono[i] == INT16_MIN ? INT16_MAX : (mono[i] < 0 ? -mono[i] : mono[i]);
                if (a > peak) peak = a;
            }
            if (peak > s_diag_peak) s_diag_peak = peak;
            if (++s_diag_n % 250 == 0) {
                ESP_LOGI(TAG, "pcm peak=%d frames=%u", s_diag_peak, (unsigned)s_diag_n);
                s_diag_peak = 0;
            }
        }
        if (s_ns) {
            for (int c = 0; c < 320; c += 160) {
                const int16_t *in_ptr = mono + c;
                int16_t *out_ptr = ns_out;
                WebRtcNs_Analyze(s_ns, in_ptr);
                WebRtcNs_Process(s_ns, &in_ptr, 1, &out_ptr);
                memcpy(mono + c, ns_out, 160 * sizeof(int16_t));
            }
        }
        pc_link_send_audio((const uint8_t *)mono, sizeof(mono));
    }
}

esp_err_t bsp_audio_start(void)
{
    if (s_running) return ESP_OK;
    esp_err_t err;

    // 1. ES7210（I2C 挂 bsp_pmu 共享总线，首次创建设备句柄）
    if (!s_dev) {
        i2c_device_config_t dc = {
            .dev_addr_length = I2C_ADDR_BIT_LEN_7,
            .device_address  = ES7210_ADDR,
            .scl_speed_hz    = 400000,
        };
        err = i2c_master_bus_add_device(bsp_pmu_i2c_bus(), &dc, &s_dev);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "es7210 i2c add failed: %s", esp_err_to_name(err));
            return err;
        }
    }
    err = es7210_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "es7210 init failed (chip not found?)");
        return ESP_FAIL;
    }
    es7210_stop();   // init 序列已开 MIC 时钟/使能/VMID，配置完立即下电待命（start 时会重新上电），避免待机漏电

    // 2. I2S RX 通道（常驻，重复启停只 enable/disable）
    if (!s_i2s_rx) {
        i2s_chan_config_t cc = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_AUTO, I2S_ROLE_MASTER);
        err = i2s_new_channel(&cc, NULL, &s_i2s_rx);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "i2s new channel failed: %s", esp_err_to_name(err));
            return err;
        }
        i2s_std_config_t std_cfg = {
            .clk_cfg  = I2S_STD_CLK_DEFAULT_CONFIG(AUD_SAMPLE_RATE),
            .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
            .gpio_cfg = {
                .mclk = PIN_AUD_MCLK,
                .bclk = PIN_AUD_BCLK,
                .ws   = PIN_AUD_LRCK,
                .dout = GPIO_NUM_NC,
                .din  = PIN_AUD_DIN,
                .invert_flags = { .mclk_inv = false, .bclk_inv = false, .ws_inv = false },
            },
        };
        err = i2s_channel_init_std_mode(s_i2s_rx, &std_cfg);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "i2s init failed: %s", esp_err_to_name(err));
            return err;
        }
    }

    // 3. WebRTC NS（首次创建常驻，每次启动 Init 重置状态；policy 1=中等降噪）
    if (!s_ns) {
        s_ns = WebRtcNs_Create();
        if (!s_ns) {
            ESP_LOGE(TAG, "webrtc ns create failed (no mem?)");
            return ESP_FAIL;
        }
    }
    err = WebRtcNs_Init(s_ns, AUD_SAMPLE_RATE);
    if (err != 0) {
        ESP_LOGE(TAG, "webrtc ns init failed: %d", err);
        return ESP_FAIL;
    }
    err = WebRtcNs_set_policy(s_ns, 1);
    if (err != 0) {
        ESP_LOGE(TAG, "webrtc ns policy failed: %d", err);
        return ESP_FAIL;
    }

    // 4. 上电采集
    s_paused = false;
    err = es7210_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "es7210 start failed: %s", esp_err_to_name(err));
        return err;
    }
    err = i2s_channel_enable(s_i2s_rx);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "i2s enable failed: %s", esp_err_to_name(err));
        es7210_stop();
        return err;
    }
    s_running = true;

    if (!s_task) {
        BaseType_t task_ok = xTaskCreatePinnedToCore(
            audio_task,
            "audio",
            8192,
            NULL,
            5,
            &s_task,
            0);
        if (task_ok != pdPASS) {
            s_running = false;
            i2s_channel_disable(s_i2s_rx);
            es7210_stop();
            ESP_LOGE(TAG, "audio task create failed");
            return ESP_ERR_NO_MEM;
        }
    }
    ESP_LOGI(TAG, "audio capture started");
    return ESP_OK;
}

esp_err_t bsp_audio_stop(void)
{
    esp_err_t err;
    if (s_running) {
        s_running = false;
        vTaskDelay(pdMS_TO_TICKS(60));            // 等任务退出当前帧处理
        err = i2s_channel_disable(s_i2s_rx);
        if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
            ESP_LOGE(TAG, "i2s disable failed: %s", esp_err_to_name(err));
        }
    }
    // 无条件下电 ES7210（MIC 下电+关全部时钟）：即使从未采集，芯片 init 态也会在息屏/深睡中 mA 级漏电
    err = es7210_stop();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "es7210 stop failed: %s", esp_err_to_name(err));
    }
    ESP_LOGI(TAG, "audio capture stopped");
    return ESP_OK;
}

bool bsp_audio_is_running(void)
{
    return s_running;
}

void bsp_audio_set_paused(bool paused)
{
    s_paused = paused;
}
