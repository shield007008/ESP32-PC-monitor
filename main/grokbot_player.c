#include "grokbot_player.h"
#include "bsp_display.h"

#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "miniz.h"
#include <string.h>

static const char *TAG = "grokbot";

// 嵌入的 atlas（CMakeLists EMBED_FILES → C 符号）
extern const uint8_t grokbot_atlas_start[] asm("_binary_grokbot_atlas_start");
extern const uint8_t grokbot_atlas_end[]   asm("_binary_grokbot_atlas_end");

// ---- GBZ1 格式常量（与原项目 grokbot_player.cpp 一致）----
#define GBZ_GLOBAL_HEADER_SIZE 16
#define GBZ_CLIP_HEADER_SIZE   32
#define GBZ_FRAME_INDEX_SIZE   8
#define GBZ_FRAME_HEADER_SIZE   8
#define GBZ_MAX_CLIPS          8

typedef struct {
    char     name[16];
    uint16_t frames;             // 帧数
    uint16_t start_frame;         // 循环起点（烘焙时跳过 morph 前两帧）
    uint32_t offset;              // clip 数据在 atlas 中的偏移
    uint32_t size;
    uint32_t packed_frame_size;   // 400*400/2
} gb_clip_t;

typedef struct {
    const uint8_t *data;          // 压缩数据指针
    uint32_t       compressed_size;
    bool           delta;         // true=XOR 差分帧
} gb_frame_t;

static uint16_t rd_u16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t rd_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

// ---- 播放器状态 ----
static gb_clip_t s_clips[GBZ_MAX_CLIPS];
static int s_clip_count = 0;
static uint16_t s_w, s_h;
static uint8_t s_fps = 0;

static int s_cur_clip = GROKBOT_CLIP_IDLE;
static int s_cur_frame = 0;
static bool s_reverse = false;       // ping-pong 倒放
static volatile bool s_playing = false;
static volatile bool s_rebuild_pending = false;

static uint8_t  *s_packed = NULL;    // 当前帧 4-bit 灰度 packed（400*400/2 = 80KB）
static uint8_t  *s_delta = NULL;     // 解压输出
static uint32_t *s_pair_lut = NULL;  // 256 项：一字节 → 两像素 RGB565（u32）
#define GROKBOT_SOURCE_SIZE 400
#define GROKBOT_ENLARGED_SIZE 440

// 切页淡入会同时绘制两张画布，不同 stride 的画布不能共用像素缓冲。
static uint16_t *s_canvas_buf[2];
static lv_obj_t *s_canvas = NULL;    // 当前显示画布
// 拿不到 LVGL 锁时解码帧前进了、画布没跟上 → 置位；
// 下次成功拿锁时从当前 s_packed 全量展开 + 全画布 invalidate，再恢复局部更新。
// 正放、倒放、重建的锁失败路径都走这条规则。
static volatile bool s_need_full_sync = false;
// 诊断计数只反映播放器标记了多少行/矩形，不等于 QSPI 实际发送字节；
// 验收以实际 flush 矩形/字节数/DMA 耗时为准（shown 同理，锁超时也计入）
static uint32_t s_dirty_rows = 0;
static uint32_t s_dirty_rects = 0;
static int64_t s_decode_us = 0;    // 诊断：解码耗时累计
static int64_t s_present_us = 0;   // 诊断：present（含等锁）耗时累计

static bool atlas_parse(void)
{
    const uint8_t *d = grokbot_atlas_start;
    size_t size = (size_t)(grokbot_atlas_end - grokbot_atlas_start);
    if (size < GBZ_GLOBAL_HEADER_SIZE || memcmp(d, "GBZ1", 4) != 0 || rd_u16(d + 4) != 1) {
        ESP_LOGE(TAG, "invalid atlas magic");
        return false;
    }
    s_w = rd_u16(d + 6);
    s_h = rd_u16(d + 8);
    s_fps = d[10];
    s_clip_count = d[11];
    if (s_w != 400 || s_h != 400 || s_fps == 0 || s_clip_count <= 0 || s_clip_count > GBZ_MAX_CLIPS) {
        ESP_LOGE(TAG, "unsupported atlas %ux%u fps=%u clips=%d", s_w, s_h, s_fps, s_clip_count);
        return false;
    }
    for (int i = 0; i < s_clip_count; i++) {
        const uint8_t *h = d + GBZ_GLOBAL_HEADER_SIZE + i * GBZ_CLIP_HEADER_SIZE;
        gb_clip_t *c = &s_clips[i];
        memcpy(c->name, h, 15);
        c->name[15] = 0;
        c->frames = rd_u16(h + 16);
        c->start_frame = rd_u16(h + 18);
        c->offset = rd_u32(h + 20);
        c->size = rd_u32(h + 24);
        c->packed_frame_size = rd_u32(h + 28);
        if (c->frames == 0 || c->start_frame >= c->frames || c->packed_frame_size != (uint32_t)(400 * 400 / 2)) {
            ESP_LOGE(TAG, "bad clip %d (%s)", i, c->name);
            return false;
        }
    }
    ESP_LOGI(TAG, "atlas ok: %d clips, %u fps, idle=%u frames, listening=%u frames",
             s_clip_count, s_fps, s_clips[0].frames, s_clips[1].frames);
    return true;
}

// 取指定帧的压缩数据
static bool frame_info(int clip, int fi, gb_frame_t *out)
{
    if (clip < 0 || clip >= s_clip_count) return false;
    const gb_clip_t *c = &s_clips[clip];
    if (fi < 0 || fi >= c->frames) return false;
    const uint8_t *entry = grokbot_atlas_start + c->offset + (uint32_t)fi * GBZ_FRAME_INDEX_SIZE;
    uint32_t rec_off = rd_u32(entry);
    uint32_t size_flags = rd_u32(entry + 4);
    uint32_t comp = size_flags & 0x7fffffffu;
    const uint8_t *rec = grokbot_atlas_start + c->offset + rec_off;
    if (rd_u32(rec) != comp) return false;
    out->data = rec + GBZ_FRAME_HEADER_SIZE;
    out->compressed_size = comp;
    out->delta = (size_flags >> 31) != 0;
    return true;
}

// 解压一帧到 s_delta，并更新 s_packed（delta 帧 XOR 重建 / 全帧直取）
// XOR 用 32 位字操作：PSRAM 总线访问次数 ÷4（逐字节 80000 次访问是解码耗时大头）
static bool decode_frame(const gb_frame_t *f)
{
    size_t packed_size = s_clips[s_cur_clip].packed_frame_size;
    size_t got = tinfl_decompress_mem_to_mem(s_delta, packed_size, f->data, f->compressed_size,
                                             TINFL_FLAG_PARSE_ZLIB_HEADER);
    if (got != packed_size) {
        ESP_LOGE(TAG, "inflate failed %u/%u", (unsigned)got, (unsigned)packed_size);
        return false;
    }
    if (f->delta) {
        uint32_t *p = (uint32_t *)s_packed;
        const uint32_t *d = (const uint32_t *)s_delta;
        size_t words = packed_size / 4;
        for (size_t i = 0; i < words; i++) p[i] ^= d[i];
    } else {
        memcpy(s_packed, s_delta, packed_size);
    }
    return true;
}

// 倒放解压：当前帧差分 XOR 反推出上一帧
static bool decode_backward(const gb_frame_t *f)
{
    if (!f->delta) return false;
    size_t packed_size = s_clips[s_cur_clip].packed_frame_size;
    size_t got = tinfl_decompress_mem_to_mem(s_delta, packed_size, f->data, f->compressed_size,
                                             TINFL_FLAG_PARSE_ZLIB_HEADER);
    if (got != packed_size) return false;
    uint32_t *p = (uint32_t *)s_packed;
    const uint32_t *d = (const uint32_t *)s_delta;
    size_t words = packed_size / 4;
    for (size_t i = 0; i < words; i++) p[i] ^= d[i];
    return true;
}

// 输出像素 d 采样 floor(d * 10 / 11)，所以源区间边界向上取整。
static inline int canvas_edge(int source_edge, bool enlarged)
{
    return enlarged ? source_edge + (source_edge + 9) / 10 : source_edge;
}

// 源矩形为半开区间，写入和失效区域使用同一套边界映射。
static void expand_rect(const lv_draw_buf_t *buf, bool enlarged, const lv_area_t *src_rect)
{
    const int bpr = GROKBOT_SOURCE_SIZE / 2;
    const int start = src_rect->x1 / 2;
    const int end = src_rect->x2 / 2;
    const int dst_x = canvas_edge(src_rect->x1, enlarged);
    const int dst_w = canvas_edge(src_rect->x2, enlarged) - dst_x;
    const size_t stride = buf->header.stride;

    for (int y = src_rect->y1; y < src_rect->y2; y++) {
        const uint8_t *src = s_packed + y * bpr;
        uint16_t *dst = (uint16_t *)(buf->data + canvas_edge(y, enlarged) * stride) + dst_x;
        if (!enlarged) {
            uint32_t *pairs = (uint32_t *)dst;
            for (int i = start; i < end; i++) *pairs++ = s_pair_lut[src[i]];
        } else {
            uint16_t *out = dst;
            for (int i = start; i < end; i++) {
                uint32_t pair = s_pair_lut[src[i]];
                *out++ = (uint16_t)pair;
                if (i % 5 == 0) *out++ = (uint16_t)pair;
                *out++ = (uint16_t)(pair >> 16);
            }
            if (y % 10 == 0) {
                memcpy((uint8_t *)dst + stride, dst, dst_w * sizeof(*dst));
            }
        }
    }
}

// 行脏检测 + 横向变化范围（32 位字扫描，4 字节合一次总线访问）。
// 返回 false = 该行无变化；否则给出变化像素的包围范围（word 粒度：每 word=8 像素）。
static bool row_span(const uint8_t *row_bytes, int bpr, int *x0, int *x1)
{
    const uint32_t *r = (const uint32_t *)row_bytes;
    int words = bpr / 4;
    int first = -1, last = -1;
    for (int i = 0; i < words; i++) {
        if (r[i]) {
            if (first < 0) first = i;
            last = i;
        }
    }
    if (first < 0) return false;
    *x0 = first * 8;
    *x1 = last * 8 + 7;
    return true;
}

// 相邻行矩形合并的横向阈值：两行的变化范围间距 ≤ 32px 就并为一个矩形，
// 减少 invalidate/flush 次数（每字节=2 像素，范围天然 2px 对齐，BSP rounder 再对齐 flush）
#define RECT_MERGE_X 32

// 差分感知展示（LVGL 锁内调用）：
// 用 delta 非零字检测脏行 + 横向变化范围，只展开对应像素到 canvas 缓冲，
// invalidate 用【显示坐标】：lv_obj_invalidate_area 接收的是屏幕坐标，不是 canvas 局部
// 坐标——画布不在 (0,0) 时传局部坐标会刷错屏幕区域（残影/错位，易被误判为撕裂）。
// 相邻行横向范围接近的合并为一个矩形。由 LVGL 合成 canvas 与上层 UI
// （电池弧/天气/时钟/页点）后 flush，不走直推 draw_bitmap（会盖住上层 UI）。
static void present_delta(bool delta_valid)
{
    const int BPR = GROKBOT_SOURCE_SIZE / 2;
    const lv_draw_buf_t *buf = lv_canvas_get_draw_buf(s_canvas);
    const bool enlarged = buf->header.w == GROKBOT_ENLARGED_SIZE;
    lv_area_t oc;
    lv_obj_get_coords(s_canvas, &oc);           // 画布在屏幕上的显示坐标（局部→显示的平移量）
    int row = 0;
    while (row < 400) {
        int x0 = 0, x1 = 399;
        bool dirty = delta_valid ? row_span(s_delta + row * BPR, BPR, &x0, &x1) : true;
        if (!dirty) { row++; continue; }
        int r0 = row, rx0 = x0, rx1 = x1;
        row++;
        // 向下合并相邻脏行中横向范围接近的行
        while (row < 400) {
            int nx0 = 0, nx1 = 399;
            bool d2 = delta_valid ? row_span(s_delta + row * BPR, BPR, &nx0, &nx1) : true;
            if (!d2) break;
            if (nx0 > rx1 + RECT_MERGE_X || rx0 > nx1 + RECT_MERGE_X) break;  // 横向相距太远 → 拆开
            if (nx0 < rx0) rx0 = nx0;
            if (nx1 > rx1) rx1 = nx1;
            row++;
        }
        int r2 = row - 1;                       // 合并后的行区间 [r0, r2]
        const lv_area_t src_rect = { rx0, r0, rx1 + 1, row };
        expand_rect(buf, enlarged, &src_rect);
        // 半开源区间映射到显示坐标，再还原为 LVGL 的闭区间。
        lv_area_t a = { oc.x1 + canvas_edge(src_rect.x1, enlarged),
                        oc.y1 + canvas_edge(src_rect.y1, enlarged),
                        oc.x1 + canvas_edge(src_rect.x2, enlarged) - 1,
                        oc.y1 + canvas_edge(src_rect.y2, enlarged) - 1 };
        lv_obj_invalidate_area(s_canvas, &a);
        s_dirty_rows += r2 - r0 + 1;
        s_dirty_rects++;
    }
}

// 拿锁展示的统一入口（正放/倒放/重建共用）：
// 锁超时 → 解码帧已前进、画布没跟上，置全量同步标记后直接返回；
// 下次成功拿锁时先从当前 s_packed 全量展开 + 全画布 invalidate，再恢复局部更新。
static void present_locked(bool delta_valid)
{
    if (!s_canvas) return;    // 无画布（UI 未创建）时无需展示
    if (bsp_display_lock(50) != ESP_OK) {
        s_need_full_sync = true;
        return;
    }
    if (!s_rebuild_pending) {
        present_delta(delta_valid && !s_need_full_sync);
        s_need_full_sync = false;
    }
    bsp_display_unlock();
}

// 换 clip 后从第 0 帧全帧重建到起始帧（防 XOR 基准残留）
static void rebuild_to_start(void)
{
    s_cur_frame = 0;
    gb_frame_t f;
    for (int i = 0; i <= s_clips[s_cur_clip].start_frame; i++) {
        if (!frame_info(s_cur_clip, i, &f) || !decode_frame(&f)) {
            ESP_LOGE(TAG, "rebuild failed at %d", i);
            return;
        }
    }
    s_cur_frame = s_clips[s_cur_clip].start_frame;
}

static void show_current(void)
{
    gb_frame_t f;
    if (!frame_info(s_cur_clip, s_cur_frame, &f)) return;
    int64_t t0 = esp_timer_get_time();
    if (!decode_frame(&f)) return;
    int64_t t1 = esp_timer_get_time();
    present_locked(f.delta);
    s_decode_us += t1 - t0;
    s_present_us += esp_timer_get_time() - t1;
}

// ---- 播放任务 ----
// 播放速率 30fps：动画采样是 60fps 密度（帧间内容步进 1/60s），30fps 播放 = 半速悠闲观感。
// 50fps 实测无收益：瓶颈在 LVGL 渲染节拍门（REFR_PERIOD=20ms）+ 锁串行化，
// 管线上限 ~25fps 与目标帧率无关（30/50 档 shown 均为 ~120/5s），30fps 掉帧计数更干净
#define GROKBOT_PLAY_FPS 30

// 帧指针不变量：s_packed 始终对应「最近一次解码并展示」的帧，s_cur_frame 指向该帧；
// 正放解码下一帧 f[s_cur_frame+1]（delta 从当前帧 XOR 重建），
// 倒放 decode_backward(f[s_cur_frame]) 反推上一帧。
static void grokbot_task(void *arg)
{
    (void)arg;
    const int64_t frame_us = 1000000LL / GROKBOT_PLAY_FPS;
    int64_t next_frame = esp_timer_get_time();
    uint32_t shown = 0, dropped = 0;
    int64_t stat_at = next_frame;

    for (;;) {
        if (!s_playing || !s_canvas) {
            vTaskDelay(pdMS_TO_TICKS(50));
            next_frame = esp_timer_get_time();
            continue;
        }

        if (s_rebuild_pending) {
            s_rebuild_pending = false;
            rebuild_to_start();
            ESP_LOGI(TAG, "rebuild clip=%d canvas=%p", s_cur_clip, (void *)s_canvas);
            // 重建后全量展示：delta_valid=false → present_delta 全行全宽
            // = 从 s_packed 全量展开 + 全画布 invalidate（buffer 里可能还是上个 clip 的残影）。
            // 锁失败 → present_locked 内部置全量同步标记，下次拿锁补刷。
            present_locked(false);
            s_reverse = false;
            // 重建已解到 start_frame 并已展示；下一轮正放从 start_frame+1 继续——
            // 若再解一次 start_frame，XOR delta 会被反向抵消成上一帧。
            // 单帧（start_frame+1 >= frames）时由正放分支的 next>=frames 兜底（静止展示该帧）。
        } else if (!s_reverse) {
            // 正放：s_packed 已是 frame[s_cur_frame]（上一轮已展示）
            if (s_cur_frame + 1 >= s_clips[s_cur_clip].frames) {
                s_reverse = true;               // 末帧已展示 → 转倒放
            } else {
                s_cur_frame++;                 // 从下一帧继续
                show_current();
            }
        } else {
            // 倒放：用当前帧差分反推上一帧
            gb_frame_t f;
            int lower = s_clips[s_cur_clip].start_frame;
            if (s_cur_frame <= lower) {
                s_reverse = false;               // 回到循环起点 → 转正放（s_packed 已是 frame[lower]）
            } else if (frame_info(s_cur_clip, s_cur_frame, &f) && f.delta) {
                // 倒放：解码在锁外（避免 tinfl+XOR 长时间持 LVGL 锁饿死渲染），
                // 锁超时由 present_locked 置全量同步标记
                if (decode_backward(&f)) {
                    present_locked(true);
                }
                s_cur_frame--;
            } else {
                s_reverse = false;
            }
        }

        // 帧率控制：粗睡 vTaskDelay（让出 CPU 防 task watchdog），不做忙等精调
        next_frame += frame_us;
        int64_t now = esp_timer_get_time();
        if (next_frame > now) {
            int64_t wait = next_frame - now;
            if (wait >= 2000) vTaskDelay(pdMS_TO_TICKS((wait - 1000) / 1000));
            else vTaskDelay(1);
        } else if (now - next_frame > frame_us) {
            next_frame = now;                    // 落后一整帧 → 跳帧对齐
            dropped++;
        }

        shown++;
        if (now - stat_at >= 5000000) {
            ESP_LOGI(TAG, "clip=%s frame=%d/%d shown=%lu drop=%lu dirty=%lu rects=%lu dec=%ldms pres=%ldms",
                     s_clips[s_cur_clip].name, s_cur_frame, s_clips[s_cur_clip].frames,
                     (unsigned long)shown, (unsigned long)dropped,
                     (unsigned long)s_dirty_rows, (unsigned long)s_dirty_rects,
                     (long)(s_decode_us / 1000), (long)(s_present_us / 1000));
            shown = 0;
            dropped = 0;
            s_dirty_rows = 0;
            s_dirty_rects = 0;
            s_decode_us = 0;
            s_present_us = 0;
            stat_at = now;
        }
    }
}

void grokbot_init(void)
{
    if (!atlas_parse()) return;

    size_t packed_size = 400 * 400 / 2;
    // packed/delta 都放 PSRAM：内部 RAM 被这 80KB 挤掉会导致 WiFi/LVGL NO_MEM panic
    // （实测过 packed 内部 RAM 即崩溃；顺序流访问 PSRAM cache 命中率尚可）
    s_packed = heap_caps_malloc(packed_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_delta = heap_caps_malloc(packed_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    for (int i = 0; i < 2; i++) {
        int size = i ? GROKBOT_ENLARGED_SIZE : GROKBOT_SOURCE_SIZE;
        size_t stride = lv_draw_buf_width_to_stride(size, LV_COLOR_FORMAT_RGB565);
        s_canvas_buf[i] = heap_caps_calloc(size, stride, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    s_pair_lut = heap_caps_malloc(256 * sizeof(uint32_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!s_packed || !s_delta || !s_canvas_buf[0] || !s_canvas_buf[1] || !s_pair_lut) {
        ESP_LOGE(TAG, "buffers alloc failed");
        return;
    }

    // 灰度调色板：16 级灰（v = i*17）→ RGB565
    // packed 高半字节 = 偶像素（u32 低 16bit），低半字节 = 奇像素（u32 高 16bit）
    for (int i = 0; i < 256; i++) {
        uint8_t v0 = (uint8_t)((i >> 4) * 17);   // 偶像素灰度
        uint8_t v1 = (uint8_t)((i & 0x0f) * 17); // 奇像素灰度
        uint16_t c0 = (uint16_t)(((v0 >> 3) << 11) | ((v0 >> 2) << 5) | (v0 >> 3));
        uint16_t c1 = (uint16_t)(((v1 >> 3) << 11) | ((v1 >> 2) << 5) | (v1 >> 3));
        s_pair_lut[i] = (uint32_t)c0 | ((uint32_t)c1 << 16);
    }

    // 预解码首帧（进页面立即可见，避免黑屏一瞬）
    rebuild_to_start();

    // 栈 20KB：tinfl_decompress_mem_to_mem 在任务栈上放 ~10KB 的解压器结构体，4KB 会溢出
    xTaskCreatePinnedToCore(grokbot_task, "grokbot", 20480, NULL, 5, NULL, 1);
}

lv_obj_t *grokbot_canvas_create(lv_obj_t *parent, bool enlarged)
{
    lv_obj_t *cv = lv_canvas_create(parent);
    int size = enlarged ? GROKBOT_ENLARGED_SIZE : GROKBOT_SOURCE_SIZE;
    if (s_canvas_buf[enlarged]) {
        lv_canvas_set_buffer(cv, s_canvas_buf[enlarged], size, size, LV_COLOR_FORMAT_RGB565);
    }
    lv_obj_set_size(cv, size, size);
    return cv;
}

void grokbot_set_view(lv_obj_t *cv, grokbot_clip_t c)
{
    if ((int)c >= s_clip_count) return;
    ESP_LOGI(TAG, "set_view clip=%d canvas=%p (cur clip=%d)", (int)c, (void *)cv, s_cur_clip);
    bool clip_changed = ((int)c != s_cur_clip) || s_rebuild_pending;
    bool canvas_changed = (cv != s_canvas);
    s_canvas = cv;
    s_cur_clip = c;
    if (clip_changed || canvas_changed) {
        s_rebuild_pending = true;      // 换画布/换动画：重建基准帧
        s_reverse = false;
    }
}

void grokbot_play(bool en)
{
    s_playing = en;
}

void grokbot_pause_at_start(void)
{
    s_playing = false;
    s_reverse = false;
    s_rebuild_pending = true;   // 恢复播放时重建基准帧 → 从起始帧开始
}

void grokbot_set_clip(grokbot_clip_t c)
{
    ESP_LOGI(TAG, "set_clip req=%d (cur=%d pending=%d)", (int)c, s_cur_clip, s_rebuild_pending);
    if ((int)c >= s_clip_count) return;
    if ((int)c == s_cur_clip && !s_rebuild_pending) return;
    s_cur_clip = c;
    s_rebuild_pending = true;
}
