/**
 * bms_jk — JK（极空）BMS BLE 协议
 *
 * 由 v1.1 固件反汇编还原（analysis/逆向分析报告.md 3.1 节）：
 *   接收帧: 55 AA EB 90 <type> … 共 300 字节，CRC = 前 299 字节累加和 & 0xFF
 *           **type 已实测钉死**（23:30 那份日志 + syssi 组件同一套编号）：
 *             0x01 = 设置/寄存器帧   0x02 = 单体遥测帧   0x03 = 设备信息帧
 *           解析仍保留"内容优先"兜底（见 bms_jk_on_notify 的 else 分支），
 *           但原因已经换掉：先前怀疑"这板的遥测帧不叫 0x02"是**错的**，
 *           真正的原因是 0x96 单发换回应答（只回 01/03），遥测 0x02 要 0x97 之后才开始出。
 *   请求帧: AA 55 90 EB <cmd> <len> <data[13]> <crc8累加和>，cmd 0x96=单体数据 0x97=设备信息
 *   布局: 单体(6 起 N×u16 mV) + 内阻(N×u16) + 固定字段区，字段基址 base = 4×(N-24)
 *
 * ★ 发命令的节奏：**连接期 0x97 → 0x96 两条，之后不再周期问**（bms_jk_poll 是纯看门狗）。
 *   实测这块极空板每收到一条 BLE 命令就蜂鸣一声 —— 1s 周期查询 = 一直叫；
 *   而 0x96 单发**问不出遥测**（只回设置帧 01 / 设备信息帧 03），必须先 0x97（见 on_connect 注释）。
 *   参考固件（v1.1正式版.bin，同板）也只在连接初期响几声，之后数据常新；
 *   syssi 的 JK BLE 组件收到一帧后同样彻底停发 → 主控被问对一次就自己持续推。
 */
#include "bms_comm.h"

#include <string.h>
#include "freertos/FreeRTOS.h"
#include "host/ble_hs.h"
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "jk_bms";

#define JK_FRAME_LEN     300
#define JK_CMD_LEN       20

/* 缓冲必须容得下"上一帧的残留 + 一整条通知"：
   CONFIG_BT_NIMBLE_ATT_PREFERRED_MTU=256 → 单条通知最大 253 字节，
   残留最多 299 字节 → 至少 552。旧值 420（照抄原固件，那是 MTU=23 时代）会在
   第二帧还没组完时触发溢出分支、**整缓冲丢弃**（连下一帧的帧头一起扔），
   表现正是"通知几百条、帧头命中、CRC 不报错、解析 0 帧"。 */
#define JK_RX_BUF_SIZE   (2 * JK_FRAME_LEN + 256)

#define JK_CMD_CELL_INFO 0x96
#define JK_CMD_DEV_INFO  0x97

/* 上报冻结多久算"板子不推了"，值得补发一条命令。
   ⚠ 这条路径每走一次，极空板就叫一声蜂鸣（实测：主控每收到一条 BLE 命令响一声），
   所以正常运行时**不该**走到这里；判据是"上报计数不动"，不是"到点了"。 */
#define JK_REVIVE_MS     5000

/* ---------------- 刷新率取证（v2.15：**只测量，不参与任何判定、不改任何行为**） ----------------
 * 现场问题："能不能毫秒级刷新？"
 * 答：BLE 管道本身够快（日志实测 ~85ms/条通知），上限由**板子自己推 0x02 遥测帧的节拍**决定。
 * 想快只能多发 0x96 去催，而实测极空每收一条命令就蜂鸣一声 ⇒ 刷新率与零蜂鸣是同一枚硬币的两面。
 * 所以先把三个数量化出来（遥测帧率、相邻帧间隔 min/avg/max、通知速率、帧类型构成），
 * 再决定往哪边折 —— 不要凭"感觉慢"就改节拍（今晚已经为凭感觉改一次付过学费）。 */
#define JK_RATE_WINDOW_MS 5000
static int64_t   s_rate_win_ms;    /* 窗口起点（0 = 还没开始统计） */
static uint32_t  s_rate_frames;    /* 窗口内成功上报的遥测帧数 */
static uint32_t  s_rate_gap_sum;   /* 相邻遥测帧间隔累加 */
static uint32_t  s_rate_gap_min;    /* 最短间隔（突发能到多快） */
static uint32_t  s_rate_gap_max;    /* 最长间隔（卡顿/丢帧看这里） */
static int64_t   s_rate_last_ms;    /* 上一帧遥测的时刻 */
static uint32_t  s_rate_ntf_base;   /* 窗口起点时的通知条数（算通知速率用） */
static uint32_t  s_rate_kind[4];    /* 窗口内 CRC 通过帧按类型计数：01 / 02 / 03 / 其它 */

static uint8_t  s_rx[JK_RX_BUF_SIZE];
static uint32_t s_rx_len;
static uint16_t s_conn = BLE_HS_CONN_HANDLE_NONE;
static uint32_t s_last_reports;     /* 上次轮询时的上报计数（判断"有没有进展"的唯一依据） */
static int64_t  s_no_report_ms;     /* 上报计数开始不动的时刻（0 = 有进展或还没开始） */
static uint8_t  s_retry_step;       /* 上报冻结后的加力度步数（1=重发 0x96，2=补发 0x97，3=改用带回执的写） */
static uint8_t  s_last_cmd;         /* 最后一条发出去的命令（0x96/0x97），用于因果取证 */
static int64_t  s_last_cmd_ms;      /* 最后一条命令的时刻 */

/* ---------------- 工具 ---------------- */

static uint16_t rd_u16(const uint8_t *p, uint32_t off)
{
    return (uint16_t)(p[off] | (p[off + 1] << 8));
}

static uint32_t rd_u32(const uint8_t *p, uint32_t off)
{
    return (uint32_t)p[off] | ((uint32_t)p[off + 1] << 8) |
           ((uint32_t)p[off + 2] << 16) | ((uint32_t)p[off + 3] << 24);
}

/** IEEE754 单精度（小端）—— JK04 用浮点，JK02 用 u16 mV，这是两代协议最大的差别 */
static float rd_f32(const uint8_t *p, uint32_t off)
{
    uint32_t u = rd_u32(p, off);
    float f;
    memcpy(&f, &u, sizeof(f));
    return f;
}

static uint8_t jk_crc8(const uint8_t *p, uint32_t len)
{
    uint8_t crc = 0;
    for (uint32_t i = 0; i < len; i++) crc += p[i];
    return crc;
}

static esp_err_t jk_send_cmd(uint8_t cmd)
{
    uint8_t frame[JK_CMD_LEN] = {0};
    frame[0] = 0xAA;
    frame[1] = 0x55;
    frame[2] = 0x90;
    frame[3] = 0xEB;
    frame[4] = cmd;
    frame[5] = 0x00;
    frame[19] = jk_crc8(frame, 19);
    /* 记住"最后一条命令"，解析成功时把它打进日志：
       现场靠这个判定到底是哪条命令让板子开始推遥测（0x96 还是 0x97）。 */
    s_last_cmd = cmd;
    s_last_cmd_ms = esp_timer_get_time() / 1000;
    return bms_gatt_write(s_conn, frame, JK_CMD_LEN);
}

/* ---------------- 帧解析 ---------------- */

/**
 * 按指定串数布局解析数据帧，成功返回 true。
 * base = 4×(N-24)；单体电压固定从偏移 6 开始。
 */
static bool jk_parse_layout(const uint8_t *f, int cells, bms_data_t *out)
{
    int base = 4 * (cells - 24);
    /* 字段区边界检查 */
    if (base + 0x9E >= JK_FRAME_LEN || base + 0x76 < 0x46) return false;

    float total_v = rd_u32(f, base + 0x76) * 0.001f;
    float current = (int32_t)rd_u32(f, base + 0x7E) * 0.001f;
    uint8_t soc   = f[base + 0x8D];

    /* 原固件校验：电压 5–120V、电流 ±500A、SOC ≤100 */
    if (total_v <= 5.0f || total_v >= 120.0f) return false;
    if (current <= -500.0f || current >= 500.0f) return false;
    if (soc > 100) return false;

    memset(out, 0, sizeof(*out));
    out->total_voltage = total_v;
    out->current = current;                 /* JK: +充电 / -放电 */
    out->power = total_v * current;
    out->soc = soc;

    /* 单体电压：偏移 6 起，N×u16 mV */
    out->cell_count = (uint8_t)cells;
    uint16_t mn = 0xFFFF, mx = 0;
    uint32_t sum = 0;
    int mn_idx = 0, mx_idx = 0;
    for (int i = 0; i < cells && i < BMS_MAX_CELLS; i++) {
        uint16_t mv = rd_u16(f, 6 + i * 2);
        out->cell_mv[i] = mv;
        sum += mv;
        if (mv > 0 && mv < mn) { mn = mv; mn_idx = i; }
        if (mv > mx) { mx = mv; mx_idx = i; }
    }
    if (mx > 0 && mn != 0xFFFF) {
        out->cell_min_v = mn * 0.001f;
        out->cell_max_v = mx * 0.001f;
        out->cell_delta_v = (mx - mn) * 0.001f;
        out->cell_avg_v = (cells > 0) ? (float)sum / cells * 0.001f : 0;
        out->cell_min_idx = (uint8_t)(mn_idx + 1);
        out->cell_max_idx = (uint8_t)(mx_idx + 1);
    }

    /* 容量与循环（mAh → Ah） */
    out->remain_capacity = rd_u32(f, base + 0x8E) * 0.001f;
    out->total_capacity  = rd_u32(f, base + 0x92) * 0.001f;
    out->cycle_count     = rd_u32(f, base + 0x96);
    out->cycle_capacity  = rd_u32(f, base + 0x9A) * 0.001f;
    out->soh             = f[base + 0x9E];

    /* 温度（0.1℃）：MOS / 电池1 / 电池2（均衡温度 JK 无，置 -1000） */
    out->temp_mos     = (int16_t)rd_u16(f, base + 0x82) * 0.1f;
    out->temp_battery = (int16_t)rd_u16(f, base + 0x84) * 0.1f;
    out->temp_balance = -1000.0f;

    /* 状态/告警位（大端 u16） */
    out->status_flags = ((uint32_t)f[base + 0x86] << 8) | f[base + 0x87];

    return true;
}

static bool jk_parse_frame(const uint8_t *f, bms_data_t *out)
{
    /* 与原固件一致：先尝试 32 串布局，再 24 串；扩展到 8-32 串自动匹配 */
    for (int cells = 32; cells >= 8; cells -= 4) {
        if (jk_parse_layout(f, cells, out)) {
            if (cells != 32 && cells != 24) {
                ESP_LOGI(TAG, "auto matched %d cells layout", cells);
            }
            return true;
        }
    }
    return false;
}

/* ---------------- JK04（老版本 JK：硬件 ≤3.0 / 软件 3.x） ----------------
 * 与 JK02 的差别只有"字段布局"：帧长同为 300、CRC 同为前 299 字节累加和、
 * 帧类型同为 0x01/0x02/0x03，**但单体电压是 IEEE754 浮点**（JK02 是 u16 mV）。
 * 所以 JK04 的板子会被我们收到帧头、CRC 也过，却整帧解析失败 → 0 上报。
 *
 * 已知偏移（两份独立实现一致：ESPHome jk_bms_ble.cpp decode_jk04_cell_info_()
 * 与 Rust jk_bms crate parse_jk04_cell_info()）：
 *     6   +4×i (i=0..23)  单体电压 V（float）
 *     102 +4×i (i=0..23)  单体内阻 Ω（float）
 *     202 / 206           平均 / 压差（float）
 *     220                均衡动作 0=关 1=充电均衡 2=放电均衡
 *     222                均衡电流 A（float）
 *     286                总运行时间 s（u32）
 * ⚠ 两份实现都**没有** JK04 的电流 / SOC / 温度 / 容量偏移（Rust crate 原注释：
 *   "JK04 doesn't have the same rich set of fields at fixed offsets for SOC/SOH/etc"）。
 *   故这几项先留空（-1000 / 0），SOC 由平均单体电压粗估，
 *   待拿到真实帧尾部转储确认偏移后改回直接读取。
 */

/** 由平均单体电压粗估 SOC（铁锂 OCV 曲线的粗略分段线性化）。
    ⚠ 只是避免老 JK04 板显示成 0%，精度有限、且随放电电流漂移。
    确认 JK04 真实 SOC 偏移后应删掉这段。 */
static uint8_t jk04_soc_from_cell(float avg_v)
{
    if (avg_v < 2.5f || avg_v > 4.5f) return 0;
    static const float   v[] = {2.90f, 3.10f, 3.20f, 3.25f, 3.30f, 3.35f, 3.40f, 3.45f, 3.60f};
    static const uint8_t s[] = {0, 5, 15, 25, 45, 65, 80, 92, 100};
    for (int i = 0; i < 8; i++) {
        if (avg_v <= v[i + 1]) {
            float t = (avg_v - v[i]) / (v[i + 1] - v[i]);
            return (uint8_t)(s[i] + t * (float)(s[i + 1] - s[i]) + 0.5f);
        }
    }
    return 100;
}

static bool jk_parse_jk04(const uint8_t *f, bms_data_t *out)
{
    float mn = 100.0f, mx = -100.0f, sum = 0.0f;
    int mn_idx = 0, mx_idx = 0, n = 0;
    uint16_t mv[24];

    for (int i = 0; i < 24 && i < BMS_MAX_CELLS; i++) {
        float v = rd_f32(f, 6 + 4 * i);
        mv[i] = (v > 0.0f && v < 6.0f) ? (uint16_t)(v * 1000.0f + 0.5f) : 0;
        if (v > 0.5f && v < 5.0f) {                 /* 合理单体电压区间 */
            n++;
            sum += v;
            if (v < mn) { mn = v; mn_idx = i + 1; }
            if (v > mx) { mx = v; mx_idx = i + 1; }
        }
    }
    /* 与 JK02 同一套合理性校验，避免把 JK02 的字节误判成 JK04 */
    if (n < 4) return false;
    if (sum <= 5.0f || sum >= 120.0f) return false;

    memset(out, 0, sizeof(*out));
    for (int i = 0; i < n; i++) out->cell_mv[i] = mv[i];
    out->online        = true;
    out->total_voltage = sum;
    out->current       = 0.0f;      /* JK04 无已知偏移 */
    out->power         = 0.0f;
    out->cell_count    = (uint8_t)n;
    out->cell_avg_v    = sum / (float)n;
    out->cell_min_v    = mn;
    out->cell_max_v    = mx;
    out->cell_delta_v  = mx - mn;
    out->cell_min_idx  = (uint8_t)mn_idx;
    out->cell_max_idx  = (uint8_t)mx_idx;
    out->soc           = jk04_soc_from_cell(out->cell_avg_v);
    out->temp_mos = out->temp_battery = out->temp_balance = -1000.0f;
    out->status_flags  = f[220];    /* 均衡动作：0 关 / 1 充电均衡 / 2 放电均衡 */
    return true;
}

/* ---------------- 通知接收 ---------------- */

/** 取证用：把前 n 字节转成 hex 打印（默认日志级别是 INFO，
    原先 type!=0x02 走 ESP_LOGD 会完全静默 → "通知几百条、解析 0 帧"却毫无线索）。 */
static void jk_log_hex(const char *what, const uint8_t *d, uint16_t n)
{
    static const char H[] = "0123456789ABCDEF";
    char buf[3 * 16 + 1];
    if (n > 16) n = 16;
    int o = 0;
    for (uint16_t i = 0; i < n; i++) {
        buf[o++] = H[d[i] >> 4];
        buf[o++] = H[d[i] & 0x0F];
        buf[o++] = ' ';
    }
    buf[o] = '\0';
    ESP_LOGW(TAG, "%s: %s", what, buf);
}

/** 帧类型名字（实测 + syssi 组件同一套编号），只为让现场日志一眼可读 */
static const char *jk_frame_kind(uint8_t t)
{
    switch (t) {
    case 0x01: return "settings";     /* 设置/保护参数帧：f[6..]=起始电压/最低电压/均衡电压… */
    case 0x02: return "telemetry";    /* 单体遥测帧（本项目唯一要的） */
    case 0x03: return "device-info";  /* 设备信息帧：f[6..] 是 ASCII 型号，如 "JK-BD6A24S" */
    default:   return "unknown";
    }
}

static void jk_rate_new_window(int64_t now)
{
    bms_diag_t dg;
    s_rate_win_ms  = now;
    s_rate_frames  = 0;
    s_rate_gap_sum = 0;
    s_rate_gap_min = s_rate_gap_max = 0;
    s_rate_last_ms = 0;
    memset(s_rate_kind, 0, sizeof(s_rate_kind));
    bms_comm_get_diag(&dg);
    s_rate_ntf_base = dg.notify_rx;
}

/** 一帧遥测解析成功 → 记一次间隔（now 由调用方给，避免重复读定时器） */
static void jk_rate_note_report(int64_t now)
{
    s_rate_frames++;
    if (s_rate_last_ms) {
        uint32_t gap = (uint32_t)(now - s_rate_last_ms);
        s_rate_gap_sum += gap;
        if (s_rate_gap_min == 0 || gap < s_rate_gap_min) s_rate_gap_min = gap;
        if (gap > s_rate_gap_max) s_rate_gap_max = gap;
    }
    s_rate_last_ms = now;
}

/** 窗口结算：算速率 → 写进诊断 → 采样打日志（由 bms_jk_poll 每 tick 调，500ms 精度足够） */
static void jk_rate_window_tick(int64_t now)
{
    if (s_rate_win_ms == 0) { jk_rate_new_window(now); return; }
    int64_t el = now - s_rate_win_ms;
    if (el < JK_RATE_WINDOW_MS) return;

    uint32_t gaps = (s_rate_frames > 1) ? (s_rate_frames - 1) : 0;
    uint16_t avg  = gaps ? (uint16_t)(s_rate_gap_sum / gaps) : 0;
    /* n 帧 / el 毫秒 → 帧/秒 ×100；同理通知条数 → 条/秒 ×10 */
    uint16_t fps_x100   = (uint16_t)((uint64_t)s_rate_frames * 100000ULL / (uint64_t)el);
    uint16_t ntf_rate_x10 = 0;
    bms_diag_t dg;
    bms_comm_get_diag(&dg);
    if (dg.notify_rx >= s_rate_ntf_base)
        ntf_rate_x10 = (uint16_t)((dg.notify_rx - s_rate_ntf_base) * 10000ULL / (uint64_t)el);
    bms_comm_report_rate(fps_x100, avg, (uint16_t)s_rate_gap_min,
                         (uint16_t)s_rate_gap_max, ntf_rate_x10);

    /* 日志取样：前 6 个窗口 + 之后每分钟一次，别刷屏 */
    static uint32_t s_win;
    if (++s_win <= 6 || s_win % 12 == 0) {
        ESP_LOGW(TAG, "RATE %us: 遥测 %u 帧 = %u.%02u f/s  间隔 avg %ums min %u max %u"
                      "  通知 %u.%u/s  帧构成 01:%u 02:%u 03:%u ?:%u",
                 (unsigned)(el / 1000), (unsigned)s_rate_frames,
                 fps_x100 / 100, fps_x100 % 100, (unsigned)avg,
                 (unsigned)s_rate_gap_min, (unsigned)s_rate_gap_max,
                 ntf_rate_x10 / 10, ntf_rate_x10 % 10,
                 (unsigned)s_rate_kind[0], (unsigned)s_rate_kind[1],
                 (unsigned)s_rate_kind[2], (unsigned)s_rate_kind[3]);
    }
    jk_rate_new_window(now);
}

void bms_jk_on_notify(const uint8_t *data, uint16_t len)
{
    if (s_rx_len + len > JK_RX_BUF_SIZE) {
        /* 极端情况下对端连推多帧仍塞不下：往前丢一半并按帧头重新同步。
           不要整缓冲清零 —— 那会把下一帧的帧头也一起扔掉（旧行为=丢帧+失步）。 */
        ESP_LOGW(TAG, "RX overflow %u + %u", (unsigned)s_rx_len, (unsigned)len);
        uint32_t keep = s_rx_len / 2;
        memmove(s_rx, s_rx + keep, s_rx_len - keep);
        s_rx_len -= keep;
    }
    memcpy(s_rx + s_rx_len, data, len);
    s_rx_len += len;

    /* 取证：一条通知多大、缓冲累积到多少。
       若一直是 20B 碎片且 buf 从不接近 300 的整数倍，说明帧被中途打断（MTU/杂音）。 */
    static uint32_t s_chunk;
    if (++s_chunk <= 3 || s_chunk % 100 == 0) {
        ESP_LOGI(TAG, "chunk #%u len %u buf %u",
                 (unsigned)s_chunk, (unsigned)len, (unsigned)s_rx_len);
    }

    while (s_rx_len >= JK_FRAME_LEN) {
        /* 帧头对齐：55 AA EB 90 */
        if (s_rx[0] != 0x55 || s_rx[1] != 0xAA || s_rx[2] != 0xEB || s_rx[3] != 0x90) {
            /* 在缓冲中找下一个帧头 */
            uint32_t i = 1;
            for (; i + 4 <= s_rx_len; i++) {
                if (s_rx[i] == 0x55 && s_rx[i+1] == 0xAA &&
                    s_rx[i+2] == 0xEB && s_rx[i+3] == 0x90) break;
            }
            if (i + 4 > s_rx_len) {
                /* 攒够 300B 却整段里没有帧头 = 推来的不是 JK 遥测帧，
                   以前这里静默清空整缓冲（零日志），只能靠网页"通知构成"反推 */
                static uint32_t s_no_hdr;
                if (++s_no_hdr <= 3 || s_no_hdr % 20 == 0) {
                    ESP_LOGW(TAG, "NO HEADER in %u B (#%u)",
                             (unsigned)s_rx_len, (unsigned)s_no_hdr);
                    jk_log_hex("bytes", s_rx, 16);
                }
                s_rx_len = 0;
                return;
            }
            memmove(s_rx, s_rx + i, s_rx_len - i);
            s_rx_len -= i;
            if (s_rx_len < JK_FRAME_LEN) return;
        }

        /* CRC 校验：前 299 字节累加和 == 第 299 字节 */
        uint8_t crc = jk_crc8(s_rx, JK_FRAME_LEN - 1);
        if (crc != s_rx[JK_FRAME_LEN - 1]) {
            extern void bms_comm_crc_fail(void);
            bms_comm_crc_fail();
            static uint32_t s_crc_fail;
            ESP_LOGW(TAG, "CRC fail %u (calc %02X got %02X)",
                     (unsigned)++s_crc_fail, crc, s_rx[JK_FRAME_LEN - 1]);
            /* 丢弃首字节重新对齐 */
            memmove(s_rx, s_rx + 1, s_rx_len - 1);
            s_rx_len -= 1;
            continue;
        }

        /* 校验通过的帧 = 链路在按本协议传数据（P0-3 活性证据，不等字段解析成功） */
        bms_comm_rx_activity();

        /* 每次拿到合法帧都转储尾部（198..299）供网页诊断：
           JK04 的未知字段（电流/SOC/温度）只能靠真实帧去挖。 */
        extern void bms_comm_frame_dump(const uint8_t *f, uint16_t len, bool jk04);
        bms_comm_frame_dump(s_rx, JK_FRAME_LEN, false);

        uint8_t type = s_rx[4];
        /* 帧类型计数（累计进诊断 + 本窗口局部计数）：
           与 reports 一比就能回答"板子推得多，但推的不是遥测帧"这个怀疑。 */
        bms_comm_count_frame_type(type);
        s_rate_kind[(type >= 1 && type <= 3) ? (type - 1) : 3]++;
        bms_data_t d;
        bool parsed = false;

        if (type == 0x02) {
            /* 两代协议自动识别：先按 JK02（u16 mV），失败再按 JK04（float）。
               两边都有合理性校验，不会互相误判，也无需用户配置。 */
            if (jk_parse_frame(s_rx, &d)) {
                parsed = true;
            } else if (jk_parse_jk04(s_rx, &d)) {
                static uint32_t s_jk04_ok;
                ESP_LOGI(TAG, "JK04 layout: %d cells, %.2fV, soc~%u%%",
                         d.cell_count, d.total_voltage, d.soc);
                bms_comm_frame_dump(s_rx, JK_FRAME_LEN, true);
                if (++s_jk04_ok == 1) {
                    ESP_LOGW(TAG, "JK04（老版本 JK）协议：单体电压为浮点；"
                                  "电流/SOC/温度无已知偏移，SOC 暂由电压粗估");
                }
                parsed = true;
            } else {
                ESP_LOGW(TAG, "Parse failed");
            }
        } else {
            /* 内容优先兜底：type 不是 0x02 的帧也按内容试解一次。
               ⚠ 这条分支的**原始理由已被 23:30 的现场日志证伪**：
                 当时以为"这板的遥测帧不叫 0x02"，实际是 01(设置)/03(设备信息) 两种非遥测帧，
                 真正的 0x02 一直没错，只是要先发 0x97 才开始出（见 on_connect 注释）。
               留着它的理由只剩两条，都很弱但都不为零：
                 · 不同批次的极空板确实可能给同类帧打不同标记；
                 · 万一再出现"合法帧却 0 上报"，这里至少能解出来并留日志，不至于静默。
               两个解析器都带强合理性校验（总压 5~120V、电流 ±500A、SOC≤100、单体区间），
               设置帧/设备信息帧那种内容必然被拒（实测 01/03 都进的是下面的取证分支）。 */
            if (jk_parse_frame(s_rx, &d) || jk_parse_jk04(s_rx, &d)) {
                static uint32_t s_other_parsed;
                if (++s_other_parsed <= 3) {
                    ESP_LOGW(TAG, "FRAME type %02X (%s) parsed as telemetry (#%u)",
                             type, jk_frame_kind(type), (unsigned)s_other_parsed);
                }
                parsed = true;
            } else {
                /* ⚠ 这里原先是 ESP_LOGD：默认日志级别 INFO 下**完全静默**，
                   "通知几百条、解析 0 帧"就再也问不出来了。 */
                static uint32_t s_other_type;
                if (++s_other_type <= 5 || s_other_type % 30 == 0) {
                    ESP_LOGW(TAG, "FRAME type %02X (%s) #%u, len %u",
                             type, jk_frame_kind(type),
                             (unsigned)s_other_type, JK_FRAME_LEN);
                    jk_log_hex("frame", s_rx, 16);
                }
            }
        }

        if (parsed) {
            bms_comm_report(&d);
            jk_rate_note_report(esp_timer_get_time() / 1000);
            /* ★ 因果取证：到底是哪条命令让这块板开始推遥测（前 3 次 + 每 100 次）。
               23:30 那份日志就是这样定性的 —— 只发 0x96 时板子永远回 01/03 帧，
               发出 0x97 之后才出 0x02，于是连接期握手必须保留 0x97。 */
            static uint32_t s_telem_log;
            if (++s_telem_log <= 3 || s_telem_log % 100 == 0) {
                ESP_LOGW(TAG, "TELEM #%u type=%02X +%lldms after cmd %02X",
                         (unsigned)s_telem_log, type,
                         (long long)(esp_timer_get_time() / 1000 - s_last_cmd_ms),
                         s_last_cmd);
            }
        }

        memmove(s_rx, s_rx + JK_FRAME_LEN, s_rx_len - JK_FRAME_LEN);
        s_rx_len -= JK_FRAME_LEN;
    }
}

/* ---------------- 连接 / 轮询 ---------------- */

/** 连接期握手：0x97(Init dev) → 0x96(Init data)，两条命令之间留 200ms。
    连接与"上报冻结"的补发都走这里，别再两处各写一遍（两遍就会走偏）。 */
static void jk_send_init_pair(void)
{
    jk_send_cmd(JK_CMD_DEV_INFO);
    vTaskDelay(pdMS_TO_TICKS(200));
    jk_send_cmd(JK_CMD_CELL_INFO);
}

esp_err_t bms_jk_on_connect(uint16_t conn_handle)
{
    s_conn = conn_handle;
    s_rx_len = 0;
    s_last_reports = bms_comm_report_count();
    s_no_report_ms = 0;
    s_retry_step = 0;
    s_rate_win_ms = 0;            /* 刷新率统计从头一个窗口开始（新连接的速率才有意义） */

    esp_err_t err = bms_gatt_prepare(conn_handle);
    if (err != ESP_OK) return err;

    /* ★ 连接期握手：0x97 → 0x96，两条都必须发（现场 A/B 实证，2026-09-28 23:30 日志）。
       同一块 JK-BD6A24S：
         v2.11（发 0x97 + 200ms + 0x96）  → 连上就出数据（当时的问题是"每秒一响"，不是慢）；
         v2.12/2.13（我只留 0x96 想省一声）→ 0x96 只换回 type 01（设置帧，
             `...90 01 7C AC 0D 00 00 C4 09 00 00 54 0B`，f[6]=0x0DAC=3.500V 起始电压）
             和 type 03（设备信息帧，`...90 03 A5 4A 4B 2D 42 44...` = "JK-BD6A24S"），
             **一帧 0x02 遥测都没有**；直到看门狗第 2 档在 16.0s 补发 0x97，
             16.5s 才 FIRST DATA。⇒ 慢 8~16 倍，蜂鸣反而 3 声。
       与参考固件反汇编一致：连接初期是 Init dev(0x97) → Init data(0x96)。
       ⚠ 200ms 间隔不要改成 0：两条 20B 命令零间隔进串口桥有被并成一个包的风险。 */
    ESP_LOGI(TAG, "BMS init: 0x97 then 0x96");
    jk_send_init_pair();
    return ESP_OK;
}

void bms_jk_poll(void)
{
    if (s_conn == BLE_HS_CONN_HANDLE_NONE) return;

    /* ★ 连接之后**不再周期发命令**，只在"上报停了"时补发一次：
       实测（同一块极空板）——我们的板子每收到一条 BLE 命令就蜂鸣一声，
       旧的 1s 周期查询 = 每秒一响；参考固件（v1.1正式版.bin）只在连接初期响一声，
       之后一直有数据显示。syssi 的 JK BLE 组件（tmp/jk_bms_ble.cpp:541 + :958）同理：
       收到过一帧之后 `status_notification_received_` 置位，此后**一条命令都不再发**
       → 极空主控被问一次就自己持续推遥测帧，周期重问纯属多余。
       正常运行时本函数不发任何东西（零命令、零蜂鸣、不占上行）。 */
    int64_t now = esp_timer_get_time() / 1000;

    jk_rate_window_tick(now);   /* 刷新率统计（只读只写诊断，不影响下面的判定） */

    uint32_t rep = bms_comm_report_count();
    if (rep != s_last_reports) {
        s_last_reports = rep;
        s_no_report_ms = 0;      /* 数据在流 → 闭嘴 */
        s_retry_step = 0;
        return;
    }
    if (s_no_report_ms == 0) {
        s_no_report_ms = now;
        return;
    }
    if (now - s_no_report_ms < JK_REVIVE_MS) return;

    /* 上报冻结 JK_REVIVE_MS（5s）→ 逐级加力度。
       补发**一律重放整条握手（0x97 → 0x96）**，不要只发 0x96：
       上面那份日志已经证明这块板"只发 0x96"永远换不到 0x02 遥测帧（换了三轮 01/03 帧），
       先 0x97 才通 —— 单发 0x96 的补发等于白叫一声。
         第 1 档：重放握手
         第 2 档：查询改用带回执的 WRITE 再重放握手 —— WNR 连续几个周期换不到数据帧时，
                  "模块把 ATT 包收下却没交给 UART"是唯一还没排除的解释（见 bms_gatt_write 注释）
       ⚠ 握手内部自带 200ms 间隔，不要在同一个 tick 里再连发两条独立命令。 */
    unsigned silent = (unsigned)((now - s_no_report_ms) / 1000);
    s_no_report_ms = now;
    if (++s_retry_step == 1) {
        ESP_LOGW(TAG, "no report %us -> replay init (0x97 + 0x96)", silent);
    } else {
        if (s_retry_step == 2)
            ESP_LOGW(TAG, "still no report %us -> replay init with response", silent);
        bms_comm_write_prefer_rsp(true);
    }
    jk_send_init_pair();
}

/** 立即重放一次连接握手（连接测试 / 通道探测路径用；正常运行不该走到这里） */
void bms_jk_poll_now(void)
{
    if (s_conn == BLE_HS_CONN_HANDLE_NONE) return;
    /* 重新计时：否则下一个 poll tick 会把它当成"冻结 5s"再补发一次（多一声蜂鸣） */
    s_last_reports = bms_comm_report_count();
    s_no_report_ms = esp_timer_get_time() / 1000;
    s_retry_step = 0;
    jk_send_init_pair();
}

void bms_jk_on_disconnect(void)
{
    s_conn = BLE_HS_CONN_HANDLE_NONE;
    s_rx_len = 0;
}
