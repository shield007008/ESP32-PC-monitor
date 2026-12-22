#pragma once
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// ---- PC 推送的数据模型 ----

// 游戏场景数据（1~2Hz 更新）
typedef struct {
    float fps, ft;                          // 帧率、帧时间 ms
    float cpu, cpu_t, cpu_v, cpu_f;         // 占用%、温度、电压、频率 MHz
    float cpu_w;                            // CPU 功耗 W
    float gpu, gpu_t, gpu_f, gpu_m;         // 占用%、温度、核心频率、显存占用
    float gpu_w;                            // GPU 功耗 W
    float ram;                              // 内存占用 %
} pc_game_data_t;

// 浏览器/日常场景数据
typedef struct {
    char  clock[12];                        // "HH:MM:SS"
    char  uptime[16];                       // "H:MM:SS"
    char  title[48];                        // 前台窗口标题
    int   use_s;                            // 浏览器累计使用秒（电脑开机周期内累计）
    int64_t clock_recv_ms;                   // 时钟串接收时刻（本地走秒）
} pc_web_data_t;

// 音乐场景数据
#define PC_MUSIC_BANDS 31
typedef struct {
    char  title[96];               // UTF-8，中文歌名约 32 字
    char  artist[96];
    int   pos;                  // 进度 0-100
    int   cur_s, dur_s;         // 当前秒/总秒
    bool  playing;
    bool  active;               // 收到过音乐数据
    uint32_t color;             // 专辑主色 0xRRGGBB，0=未取到（用音乐强调色）
    uint8_t  bands[PC_MUSIC_BANDS];  // 实时频谱电平 0-255（PC 10Hz 下发）
    int64_t  bands_ms;               // 频谱接收时刻
} pc_music_data_t;

// 天气（open-meteo）
#define PC_WEATHER_DAYS 3
typedef struct {
    bool  valid;
    int   code;                 // WMO 天气码
    float tmax, tmin;           // 摄氏度
} pc_weather_day_t;

typedef struct {
    bool  valid;
    int   code;                 // WMO 天气码
    float temp;                 // 摄氏度
    pc_weather_day_t daily[PC_WEATHER_DAYS];   // 未来三天（今天起）
} pc_weather_t;

// 语音输入状态（CODING 页）
typedef enum {
    PC_VOICE_IDLE = 0,       // 未开启
    PC_VOICE_LISTENING,      // 采集中
    PC_VOICE_PAUSED,         // 暂停
} pc_voice_state_t;

// 语音输入数据（PC 下发 {"t":"vc","st":..,"txt":..}）
typedef struct {
    uint8_t st;              // pc_voice_state_t
    char    text[96];        // 当前识别文本（UTF-8，截断保护）
} pc_coding_data_t;

typedef enum {
    PC_SCENE_NONE = 0,
    PC_SCENE_GAME,
    PC_SCENE_WEB,
    PC_SCENE_IDLE,
    PC_SCENE_MUSIC,
    PC_SCENE_CODING,
} pc_scene_t;

typedef struct {
    pc_game_data_t game;
    pc_web_data_t  web;
    pc_music_data_t music;
    pc_coding_data_t coding;
    pc_weather_t   weather;
    pc_scene_t     pc_scene;     // PC 判定的自动场景
    bool           link_alive;
    int64_t        last_rx_ms;
    int            ai_s;         // PC 键鼠空闲秒（"i" 场景下发；待机页 3min 定格表情用）
    int64_t        ai_recv_ms;   // ai_s 更新时刻（过期值不采信，防切页误判）
    // 本机
    int            batt_pct;
    bool           charging;      // 充电中
    bool           touch_wake;    // 触摸/深睡定时器唤醒的周期：无交互 90s 快速回睡（防毛刺循环）
} pc_model_t;

extern pc_model_t g_model;

// 测试：串口下发 {"t":"dslp"} → 强制进深睡（30s 定时器兜底唤醒）
extern volatile bool g_dslp_req;

// 启动 USB-Serial-JTAG 链路任务（行式 JSON 协议）
void pc_link_start(void);

// 发送控制指令到 PC（音乐控制 / 语音输入 von、voff、vpause、vresume）
void pc_link_send_ctrl(const char *action);

// 发送音频二进制帧到 PC（16kHz/16bit/单声道 PCM）
// 帧格式：AA 55 len_lo len_hi + len 字节数据（无校验，与客户端 SerialLink 解析器一致）
void pc_link_send_audio(const uint8_t *pcm, size_t len);

#ifdef __cplusplus
}
#endif
