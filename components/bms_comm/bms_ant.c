/**
 * bms_ant — ANT（蚂蚁）BMS BLE 协议
 *
 * 由 v1.1 固件反汇编完整还原（analysis/逆向分析报告.md 3.2 节）：
 *   帧格式: 7E A1 <cmd> … <crc16_lo> <crc16_hi> AA 55
 *   CRC16-MODBUS（初值 0xFFFF，反射多项式 0xA001），范围 = [0xA1 .. 载荷末尾]
 *   帧长 = 字节[5] + 10；类型 0x11=实时数据 0x12=设备信息
 *   轮询: 7E A1 01 00 00 BE <crc> AA 55（~500ms）
 */
#include "bms_comm.h"

#include <string.h>
#include "freertos/FreeRTOS.h"
#include "host/ble_hs.h"
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "ant_bms";

/* ★ 缓冲必须容得下"上一帧残留 + 一整条通知"：
   CONFIG_BT_NIMBLE_ATT_PREFERRED_MTU=256 → 单条通知最长 253B，旧值 224（照抄原固件）
   在一条长通知上会**越界 memcpy 写坏紧邻的 static**（s_rx_len / s_conn / s_last_query_ms）。
   变长帧本身上限是 s_rx[5]+10 ≤ 265，所以 512 足够。 */
#define ANT_RX_BUF_SIZE   512
#define ANT_MIN_FRAME     0x80          /* 有效数据帧最小长度 */

static uint8_t  s_rx[ANT_RX_BUF_SIZE];
static uint32_t s_rx_len;
static uint16_t s_conn = BLE_HS_CONN_HANDLE_NONE;
static int64_t  s_last_query_ms;

/* ---------------- CRC16-MODBUS ---------------- */

static uint16_t ant_crc16(const uint8_t *p, uint32_t len)
{
    uint16_t crc = 0xFFFF;
    for (uint32_t i = 0; i < len; i++) {
        crc ^= p[i];
        for (int b = 0; b < 8; b++) {
            if (crc & 1) crc = (crc >> 1) ^ 0xA001;
            else         crc >>= 1;
        }
    }
    return crc;
}

static uint16_t rd_u16(const uint8_t *p, uint32_t off)
{
    return (uint16_t)(p[off] | (p[off + 1] << 8));
}

static uint32_t rd_u32(const uint8_t *p, uint32_t off)
{
    return (uint32_t)rd_u16(p, off) | ((uint32_t)rd_u16(p, off + 2) << 16);
}

/* ---------------- 命令 ---------------- */

static esp_err_t ant_send_cmd(uint8_t cmd, uint16_t p1, uint8_t p2)
{
    uint8_t frame[10];
    frame[0] = 0x7E;
    frame[1] = 0xA1;
    frame[2] = cmd;
    frame[3] = (uint8_t)(p1 & 0xFF);
    frame[4] = (uint8_t)(p1 >> 8);
    frame[5] = p2;
    uint16_t crc = ant_crc16(&frame[1], 5);     /* [0xA1 .. p2] */
    frame[6] = (uint8_t)(crc & 0xFF);
    frame[7] = (uint8_t)(crc >> 8);
    frame[8] = 0xAA;
    frame[9] = 0x55;
    return bms_gatt_write(s_conn, frame, sizeof(frame));
}

/* ---------------- 实时帧解析（0x11） ---------------- */

static bool ant_parse_status(const uint8_t *f, uint32_t len, bms_data_t *out)
{
    if (len < ANT_MIN_FRAME) { ESP_LOGW(TAG, "Bad ANT frame"); return false; }
    if (f[2] != 0x11) return false;

    uint8_t temp_count = f[8];
    uint8_t cell_count = f[9];
    if (temp_count >= 7 || cell_count == 0 || cell_count > BMS_MAX_CELLS) {
        ESP_LOGW(TAG, "Bad ANT frame (t=%u c=%u)", temp_count, cell_count);
        return false;
    }
    uint32_t need = 2u * (cell_count + temp_count) + 0x56;
    if (len < need) { ESP_LOGW(TAG, "ANT short frame"); return false; }

    const uint32_t cell_off = 0x22;
    const uint32_t temp_off = 0x22 + 2u * cell_count;
    const uint32_t E        = 0x22 + 2u * (cell_count + temp_count);

    /* 校验（与原固件一致）：电压 5-120V、电流 ±500A、功率 ±50000W、SOC/SOH ≤100 */
    float total_v = rd_u16(f, E + 4) * 0.01f;
    float current = (int16_t)rd_u16(f, E + 6) * 0.1f;
    float power   = rd_u32(f, E + 0x1C) * 0.001f;
    uint16_t soc  = rd_u16(f, E + 8);
    uint16_t soh  = rd_u16(f, E + 0x0A);
    if (total_v <= 5.0f || total_v >= 120.0f)  { ESP_LOGW(TAG, "ANT data bad (V)"); return false; }
    if (current <= -500.0f || current >= 500.0f) { ESP_LOGW(TAG, "ANT data bad (I)"); return false; }
    if (power > 50000.0f)                      { ESP_LOGW(TAG, "ANT data bad (P)"); return false; }
    if (soc > 100 || soh > 100)                { ESP_LOGW(TAG, "ANT data bad (SOC)"); return false; }

    memset(out, 0, sizeof(*out));
    out->total_voltage = total_v;
    out->current = -current;                /* ANT 原始为正=放电 → 取反为 +充/-放 */
    out->power   = -power;
    out->soc     = (uint8_t)soc;
    out->soh     = (uint8_t)soh;

    /* 单体电压 + 本地 min/max/avg/delta */
    out->cell_count = cell_count;
    uint16_t mn = 0xFFFF, mx = 0;
    uint32_t sum = 0;
    int mn_idx = 0, mx_idx = 0;
    for (int i = 0; i < cell_count; i++) {
        uint16_t mv = rd_u16(f, cell_off + i * 2);
        out->cell_mv[i] = mv;
        sum += mv;
        if (mv > 0 && mv < mn) { mn = mv; mn_idx = i; }
        if (mv > mx) { mx = mv; mx_idx = i; }
    }
    bool local_ok = (mx > 0 && mn != 0xFFFF);
    if (local_ok) {
        out->cell_min_v = mn * 0.001f;
        out->cell_max_v = mx * 0.001f;
        out->cell_avg_v = (float)sum / cell_count * 0.001f;
        out->cell_delta_v = (mx - mn) * 0.001f;
        out->cell_min_idx = (uint8_t)(mn_idx + 1);
        out->cell_max_idx = (uint8_t)(mx_idx + 1);
    } else {
        /* 回退到 BMS 上报值 */
        out->cell_min_v = rd_u16(f, E + 0x28) * 0.001f;
        out->cell_max_v = rd_u16(f, E + 0x2C) * 0.001f;
        out->cell_delta_v = rd_u16(f, E + 0x30) * 0.001f;
        out->cell_min_idx = f[E + 0x2A];
        out->cell_max_idx = f[E + 0x2E];
    }

    /* 温度：探头数组（i16 整℃）+ E+0 附加温度（MOS） */
    out->temp_battery = -1000.0f;
    out->temp_balance = -1000.0f;
    float tmax = -1000.0f;
    for (int i = 0; i < temp_count; i++) {
        float t = (int16_t)rd_u16(f, temp_off + i * 2);
        if (t <= -40.0f || t >= 125.0f) continue;   /* 有效性范围检查（与原固件一致） */
        if (i == 0) out->temp_battery = t;
        if (i == 1) out->temp_balance = t;
        if (t > tmax) tmax = t;
    }
    if (tmax > -1000.0f && out->temp_battery <= -1000.0f) out->temp_battery = tmax;
    out->temp_mos = (int16_t)rd_u16(f, E + 0);

    /* 容量（µAh → Ah）与循环 */
    out->total_capacity  = rd_u32(f, E + 0x10) * 1e-6f;
    out->remain_capacity = rd_u32(f, E + 0x14) * 1e-6f;
    out->cycle_capacity  = rd_u32(f, E + 0x18) * 0.001f;
    out->cycle_count     = 0;   /* ANT 实时帧未解析循环次数（字段未使用） */

    /* 状态/告警位 */
    out->status_flags = (uint32_t)rd_u16(f, 0x0A) | ((uint32_t)rd_u16(f, 0x12) << 16);

    return true;
}

/* ---------------- 帧校验与接收 ---------------- */

/** 校验帧头/尾/CRC，返回帧类型（0 表示无效） */
static uint8_t ant_validate(const uint8_t *f, uint32_t len)
{
    if (len < 10) return 0;
    if (f[0] != 0x7E || f[1] != 0xA1) return 0;
    if (f[len - 2] != 0xAA || f[len - 1] != 0x55) return 0;
    uint16_t calc = ant_crc16(f + 1, len - 5);
    uint16_t got  = (uint16_t)(f[len - 4] | (f[len - 3] << 8));
    if (calc != got) {
        ESP_LOGW(TAG, "ANT CRC fail (calc %04X got %04X)", calc, got);
        return 0;
    }
    bms_comm_rx_activity();   /* CRC 通过 = 链路在按本协议传数据（P0-3 活性证据） */
    uint8_t type = f[2];
    return (type == 0x11 || type == 0x12) ? type : 0;
}

void bms_ant_on_notify(const uint8_t *data, uint16_t len)
{
    if (len > sizeof(s_rx)) {
        /* 一条通知就比整个缓冲还长：丢掉这一条，绝不能 memcpy 越界 */
        ESP_LOGW(TAG, "ANT notify too long %u", (unsigned)len);
        return;
    }
    if (s_rx_len + len > sizeof(s_rx)) {
        /* 溢出不要整缓冲清零 —— 那会把下一帧的帧头一起扔掉（= 丢帧 + 失步）。
           丢前半，下面循环会按 7E A1 重新对齐。 */
        ESP_LOGW(TAG, "ANT RX overflow %u + %u", (unsigned)s_rx_len, (unsigned)len);
        uint32_t keep = s_rx_len / 2;
        memmove(s_rx, s_rx + keep, s_rx_len - keep);
        s_rx_len -= keep;
    }
    memcpy(s_rx + s_rx_len, data, len);
    s_rx_len += len;

    while (s_rx_len >= 10) {
        /* 帧头对齐：7E A1 */
        if (s_rx[0] != 0x7E || s_rx[1] != 0xA1) {
            uint32_t i = 1;
            for (; i + 2 <= s_rx_len; i++) {
                if (s_rx[i] == 0x7E && s_rx[i+1] == 0xA1) break;
            }
            if (i + 2 > s_rx_len) { s_rx_len = 0; return; }
            memmove(s_rx, s_rx + i, s_rx_len - i);
            s_rx_len -= i;
            if (s_rx_len < 10) return;
        }

        /* 期望帧长 = [5] + 10，等待收齐 */
        uint32_t expect = (uint32_t)s_rx[5] + 10;
        if (expect > ANT_RX_BUF_SIZE) { s_rx_len = 0; return; }
        if (s_rx_len < expect) return;

        uint8_t type = ant_validate(s_rx, expect);
        if (type == 0x11) {
            bms_data_t d;
            if (ant_parse_status(s_rx, expect, &d)) {
                bms_comm_report(&d);
            }
        } else if (type == 0x12) {
            ESP_LOGI(TAG, "ANT info ok");
        }

        memmove(s_rx, s_rx + expect, s_rx_len - expect);
        s_rx_len -= expect;
    }
}

/* ---------------- 连接 / 轮询 ---------------- */

esp_err_t bms_ant_on_connect(uint16_t conn_handle)
{
    s_conn = conn_handle;
    s_rx_len = 0;
    s_last_query_ms = 0;

    esp_err_t err = bms_gatt_prepare(conn_handle);
    if (err != ESP_OK) return err;

    ESP_LOGI(TAG, "ANT query");
    ant_send_cmd(0x02, 0x026C, 0x20);       /* 信息请求（与原固件一致） */
    vTaskDelay(pdMS_TO_TICKS(100));
    ant_send_cmd(0x01, 0x0000, 0xBE);       /* 实时数据请求 */
    return ESP_OK;
}

void bms_ant_poll(void)
{
    if (s_conn == BLE_HS_CONN_HANDLE_NONE) return;

    /* ~500ms 轮询实时数据（与原固件一致） */
    int64_t now = esp_timer_get_time() / 1000;
    if (now - s_last_query_ms >= 500) {
        s_last_query_ms = now;
        ant_send_cmd(0x01, 0x0000, 0xBE);
    }
}

/** 立即补发一次实时数据请求（时间宽限期内使用） */
void bms_ant_poll_now(void)
{
    if (s_conn == BLE_HS_CONN_HANDLE_NONE) return;
    s_last_query_ms = esp_timer_get_time() / 1000;
    ant_send_cmd(0x01, 0x0000, 0xBE);
}

void bms_ant_on_disconnect(void)
{
    s_conn = BLE_HS_CONN_HANDLE_NONE;
    s_rx_len = 0;
}
