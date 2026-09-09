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
typedef struct {
    char  title[48];
    char  artist[48];
    int   pos;                  // 进度 0-100
    int   cur_s, dur_s;         // 当前秒/总秒
    bool  playing;
    bool  active;               // 收到过音乐数据
} pc_music_data_t;

// 天气（open-meteo）
typedef struct {
    bool  valid;
    int   code;                 // WMO 天气码
    float temp;                 // 摄氏度
} pc_weather_t;

typedef enum {
    PC_SCENE_NONE = 0,
    PC_SCENE_GAME,
    PC_SCENE_WEB,
    PC_SCENE_IDLE,
    PC_SCENE_MUSIC,
} pc_scene_t;

typedef struct {
    pc_game_data_t game;
    pc_web_data_t  web;
    pc_music_data_t music;
    pc_weather_t   weather;
    pc_scene_t     pc_scene;     // PC 判定的自动场景
    bool           link_alive;
    int64_t        last_rx_ms;
    // 本机
    int            batt_pct;
    bool           charging;      // 充电中
} pc_model_t;

extern pc_model_t g_model;

// 测试：串口下发 {"t":"dslp"} → 强制进深睡（30s 定时器兜底唤醒）
extern volatile bool g_dslp_req;

// 启动 USB-Serial-JTAG 链路任务（行式 JSON 协议）
void pc_link_start(void);

// 发送控制指令到 PC（音乐控制等）
void pc_link_send_ctrl(const char *action);

#ifdef __cplusplus
}
#endif
