/**
 * bms_jbd — 嘉佰达 JBD / XiaoXiang BMS BLE 协议
 *
 * 依据官方《Smart BMS protocol V4》并结合开源实现还原：
 *   github.com/ethycS0/jbd_bms、github.com/syssi/esphome-jbd-bms、
 *   FurTrader/OverkillSolarBMS 寄存器表。
 *
 * BLE（这里走的是板载蓝牙串口透传）：
 *   服务 FF00；通知(读) FF01；命令(写) FF02 —— 部分板子沿用 FFE0/FFE1，已做兼容。
 * 请求帧（7 字节，固定）：
 *   基本信息: DD A5 03 00 FF FD 77
 *   单体电压: DD A5 04 00 FF FC 77
 * 响应帧：
 *   DD <cmd> <status(00=OK/80=ERR)> <len> <data[len]> <chk16_hi> <chk16_lo> 77
 *   chk16 = (0x10000 - (cmd?见下))：
 *     响应: chk = 0x10000 - (status + len + Σdata)
 *     请求: chk = 0x10000 - (cmd + len + Σdata)（本文件直接写死已知帧）
 * 基本信息 data[len] 布局：
 *   +0  u16 总电压 0.01V      +2  i16 电流 0.01A（充电为正、放电为负）
 *   +4  u16 剩余容量 0.01Ah   +6  u16 标称容量 0.01Ah
 *   +8  u16 循环次数          +10 u16 生产日期
 *   +12 u32 均衡状态位图      +16 u16 保护状态位图
 *   +18 u8  软件版本          +19 u8  SOC%
 *   +20 u8  MOS 状态(bit0充电/bit1放电)  +21 u8 串数  +22 u8 NTC 数
 *   +23 ..  NTC[N] u16 0.1K → ℃ = raw/10 - 273.1
 * 单体电压 data：每串 u16 mV（大端）
 *
 * 说明：JBD 不主动推送，靠轮询；蓝牙透传会把一帧拆成多条通知，故需缓存拼接。
 */
#include "bms_comm.h"

#include <string.h>
#include "freertos/FreeRTOS.h"
#include "host/ble_hs.h"
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "jbd_bms";

#define JBD_RX_BUF_SIZE   256            /* 单帧最长 4 + 60 + 3 左右，足够 */
#define JBD_HDR_LEN       4              /* DD cmd status len */
#define JBD_TAIL_LEN      3              /* chk16 + 0x77 */
#define JBD_MIN_FRAME     7

/* 请求帧（固定，已含校验） */
static const uint8_t JBD_REQ_BASIC[] = {0xDD, 0xA5, 0x03, 0x00, 0xFF, 0xFD, 0x77};
static const uint8_t JBD_REQ_CELLS[] = {0xDD, 0xA5, 0x04, 0x00, 0xFF, 0xFC, 0x77};

#define JBD_CMD_BASIC     0x03
#define JBD_CMD_CELLS     0x04

static uint8_t  s_rx[JBD_RX_BUF_SIZE];
static uint32_t s_rx_len;
static uint16_t s_conn = BLE_HS_CONN_HANDLE_NONE;
static int64_t  s_last_query_ms;
static bool     s_query_toggle;

/* 两类帧分别更新，合并后统一上报（界面需要同一时刻的完整快照） */
static bms_data_t s_cur;
static bool       s_have_basic;
static bool       s_have_cells;

/* ---------------- 工具 ---------------- */

/** chk = 0x10000 - (status + len + Σdata) */
static uint16_t jbd_chk16(const uint8_t *f, uint32_t len_field)
{
    uint16_t sum = 0;
    sum += f[2];                  /* status */
    sum += f[3];                  /* length */
    for (uint32_t i = 0; i < len_field; i++) sum += f[JBD_HDR_LEN + i];
    return (uint16_t)(0x10000u - sum);
}

static uint16_t rd_u16_be(const uint8_t *p, uint32_t off)
{
    return (uint16_t)((p[off] << 8) | p[off + 1]);
}

static esp_err_t jbd_send_req(const uint8_t *frame, uint32_t len)
{
    return bms_gatt_write(s_conn, frame, (uint16_t)len);
}

/* ---------------- 帧解析 ---------------- */

/** 解析基本信息帧 data 段（df 指向 data 起始，len = data 长度） */
static bool jbd_parse_basic(const uint8_t *df, uint32_t len, bms_data_t *out)
{
    if (len < 23) { ESP_LOGW(TAG, "basic short len %u", (unsigned)len); return false; }

    float total_v  = rd_u16_be(df, 0) * 0.01f;
    float current  = (int16_t)rd_u16_be(df, 2) * 0.01f;
    uint8_t soc    = df[19];
    uint8_t cells  = df[21];
    uint8_t ntc    = df[22];

    /* 有效性校验（与 JK/ANT 同风格）：电压 5–120V、电流 ±500A、SOC ≤100 */
    if (total_v <= 5.0f || total_v >= 120.0f) { ESP_LOGW(TAG, "bad V %.2f", total_v); return false; }
    if (current <= -500.0f || current >= 500.0f) { ESP_LOGW(TAG, "bad I %.2f", current); return false; }
    if (soc > 100) { ESP_LOGW(TAG, "bad SOC %u", soc); return false; }

    float remain_ah = rd_u16_be(df, 4) * 0.01f;
    float full_ah   = rd_u16_be(df, 6) * 0.01f;

    out->total_voltage = total_v;
    out->current       = current;          /* JBD: +充电 / -放电 */
    out->power         = total_v * current;
    out->soc           = soc;
    out->soh           = 0;                /* JBD 无 SOH */
    out->remain_capacity = remain_ah;
    out->total_capacity  = full_ah;
    out->cycle_capacity  = 0;
    out->cycle_count     = rd_u16_be(df, 8);

    out->cell_count = cells;               /* 供界面显示串数 */

    /* 温度：NTC[] 为绝对温度 0.1K（2731 = 0℃） */
    out->temp_battery = -1000.0f;
    out->temp_mos     = -1000.0f;
    out->temp_balance = -1000.0f;
    uint32_t need = 23u + 2u * ntc;
    if (ntc > 0 && len >= need) {
        float t0 = rd_u16_be(df, 23) * 0.1f - 273.1f;
        out->temp_battery = t0;
        if (ntc >= 2) out->temp_mos = rd_u16_be(df, 25) * 0.1f - 273.1f;
        if (ntc >= 3) out->temp_balance = rd_u16_be(df, 27) * 0.1f - 273.1f;
    }

    /* 状态：保护位图(16bit) + MOS 状态(bit16/17) */
    out->status_flags = (uint32_t)rd_u16_be(df, 16) | ((uint32_t)(df[20] & 0x03) << 16);

    return true;
}

/** 解析单体电压帧 data 段 */
static bool jbd_parse_cells(const uint8_t *df, uint32_t len, bms_data_t *out)
{
    uint32_t n = len / 2;
    if (n == 0 || n > BMS_MAX_CELLS) { ESP_LOGW(TAG, "cells bad n %u", (unsigned)n); return false; }

    uint16_t mn = 0xFFFF, mx = 0;
    uint32_t sum = 0, valid = 0;
    int mn_idx = 0, mx_idx = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint16_t mv = rd_u16_be(df, i * 2);
        if (mv == 0 || mv > 6000) {         /* 未接线/异常串忽略统计 */
            out->cell_mv[i] = 0;
            continue;
        }
        out->cell_mv[i] = mv;
        sum += mv;
        valid++;
        if (mv < mn) { mn = mv; mn_idx = (int)i; }
        if (mv > mx) { mx = mv; mx_idx = (int)i; }
    }
    if (valid == 0) return false;

    out->cell_count  = (uint8_t)n;
    out->cell_min_v  = mn * 0.001f;
    out->cell_max_v  = mx * 0.001f;
    out->cell_avg_v  = (float)sum / valid * 0.001f;
    out->cell_delta_v = (mx - mn) * 0.001f;
    out->cell_min_idx = (uint8_t)(mn_idx + 1);
    out->cell_max_idx = (uint8_t)(mx_idx + 1);
    return true;
}

/** 合并两类帧后上报（基本信息已到即可显示，单体到达后补全） */
static void jbd_commit(void)
{
    if (!s_have_basic) return;
    bms_data_t snap = s_cur;
    if (!s_have_cells) {
        /* 尚未拿到单体：清空单体统计，避免显示上一轮残留 */
        memset(snap.cell_mv, 0, sizeof(snap.cell_mv));
        snap.cell_min_v = snap.cell_max_v = snap.cell_avg_v = snap.cell_delta_v = 0;
        snap.cell_min_idx = snap.cell_max_idx = 0;
    }
    bms_comm_report(&snap);
}

/* ---------------- 帧处理 ---------------- */

/** 处理一整帧（含头尾），成功返回 true */
static bool jbd_handle_frame(const uint8_t *f, uint32_t flen)
{
    if (flen < JBD_MIN_FRAME) return false;
    if (f[0] != 0xDD || f[flen - 1] != 0x77) return false;

    uint8_t cmd     = f[1];
    uint8_t status  = f[2];
    uint32_t dlen   = f[3];
    if (status != 0x00) { ESP_LOGW(TAG, "status %02X cmd %02X", status, cmd); return false; }
    if (flen != JBD_HDR_LEN + dlen + JBD_TAIL_LEN) return false;

    uint16_t calc = jbd_chk16(f, dlen);
    uint16_t got  = (uint16_t)((f[JBD_HDR_LEN + dlen] << 8) | f[JBD_HDR_LEN + dlen + 1]);
    if (calc != got) {
        ESP_LOGW(TAG, "chk fail cmd %02X (calc %04X got %04X)", cmd, calc, got);
        return false;
    }
    bms_comm_rx_activity();   /* chk16 通过 = 链路在按本协议传数据（P0-3 活性证据） */

    const uint8_t *df = f + JBD_HDR_LEN;
    switch (cmd) {
    case JBD_CMD_BASIC: {
        bms_data_t part;
        memset(&part, 0, sizeof(part));
        if (!jbd_parse_basic(df, dlen, &part)) return false;
        /* 用基本信息覆盖主字段，保留已有单体数据 */
        uint16_t keep_mv[BMS_MAX_CELLS];
        bool had_cells = s_have_cells;
        memcpy(keep_mv, s_cur.cell_mv, sizeof(keep_mv));
        float mn = s_cur.cell_min_v, mxv = s_cur.cell_max_v;
        float av = s_cur.cell_avg_v, dl = s_cur.cell_delta_v;
        uint8_t mni = s_cur.cell_min_idx, mxi = s_cur.cell_max_idx;
        part.cell_count = s_cur.cell_count ? s_cur.cell_count : part.cell_count;
        s_cur = part;
        if (had_cells) {
            memcpy(s_cur.cell_mv, keep_mv, sizeof(keep_mv));
            s_cur.cell_min_v = mn; s_cur.cell_max_v = mxv;
            s_cur.cell_avg_v = av; s_cur.cell_delta_v = dl;
            s_cur.cell_min_idx = mni; s_cur.cell_max_idx = mxi;
        }
        s_have_basic = true;
        jbd_commit();
        return true;
    }
    case JBD_CMD_CELLS: {
        if (!jbd_parse_cells(df, dlen, &s_cur)) return false;
        s_have_cells = true;
        jbd_commit();
        return true;
    }
    default:
        ESP_LOGD(TAG, "frame cmd %02X len %u", cmd, (unsigned)dlen);
        return true;
    }
}

void bms_jbd_on_notify(const uint8_t *data, uint16_t len)
{
    if (len > sizeof(s_rx)) {          /* 理论不会发生（MTU256→253B），但绝不越界写 */
        ESP_LOGW(TAG, "JBD notify too long %u", (unsigned)len);
        return;
    }
    if (s_rx_len + len > sizeof(s_rx)) {
        /* 溢出别整缓冲清零（会把下一帧帧头一起扔）：丢前半，下面按 0xDD 重新对齐 */
        ESP_LOGW(TAG, "RX overflow %u + %u", (unsigned)s_rx_len, (unsigned)len);
        uint32_t keep = s_rx_len / 2;
        memmove(s_rx, s_rx + keep, s_rx_len - keep);
        s_rx_len -= keep;
    }
    memcpy(s_rx + s_rx_len, data, len);
    s_rx_len += len;

    while (s_rx_len >= JBD_HDR_LEN) {
        /* 帧头对齐 0xDD */
        if (s_rx[0] != 0xDD) {
            uint32_t i = 1;
            for (; i < s_rx_len; i++) {
                if (s_rx[i] == 0xDD) break;
            }
            if (i >= s_rx_len) { s_rx_len = 0; return; }
            memmove(s_rx, s_rx + i, s_rx_len - i);
            s_rx_len -= i;
        }
        if (s_rx_len < JBD_HDR_LEN) return;

        uint32_t expect = JBD_HDR_LEN + (uint32_t)s_rx[3] + JBD_TAIL_LEN;
        if (expect > JBD_RX_BUF_SIZE) {       /* 异常长度 → 丢弃重新对齐 */
            ESP_LOGW(TAG, "bad len %u, resync", (unsigned)s_rx[3]);
            memmove(s_rx, s_rx + 1, s_rx_len - 1);
            s_rx_len -= 1;
            continue;
        }
        if (s_rx_len < expect) return;        /* 未收齐（蓝牙可能分片） */

        jbd_handle_frame(s_rx, expect);
        memmove(s_rx, s_rx + expect, s_rx_len - expect);
        s_rx_len -= expect;
    }
}

/* ---------------- 连接 / 轮询 ---------------- */

esp_err_t bms_jbd_on_connect(uint16_t conn_handle)
{
    s_conn = conn_handle;
    s_rx_len = 0;
    s_last_query_ms = 0;
    s_query_toggle = false;
    s_have_basic = s_have_cells = false;
    memset(&s_cur, 0, sizeof(s_cur));
    s_cur.temp_battery = s_cur.temp_mos = s_cur.temp_balance = -1000.0f;

    /* 标准 JBD 蓝牙板：FF00 + FF01(通知) / FF02(写)；少数板子沿用 FFE0/FFE1 */
    esp_err_t err = bms_gatt_prepare_ex(conn_handle, 0xFF00, 0xFF01, 0xFF02);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "FF00 profile failed (%s), try FFE0/FFE1", esp_err_to_name(err));
        err = bms_gatt_prepare_ex(conn_handle, 0xFFE0, 0xFFE1, 0xFFE1);
    }
    if (err != ESP_OK) return err;

    ESP_LOGI(TAG, "JBD query");
    jbd_send_req(JBD_REQ_BASIC, sizeof(JBD_REQ_BASIC));
    vTaskDelay(pdMS_TO_TICKS(120));
    jbd_send_req(JBD_REQ_CELLS, sizeof(JBD_REQ_CELLS));
    return ESP_OK;
}

void bms_jbd_poll(void)
{
    if (s_conn == BLE_HS_CONN_HANDLE_NONE) return;

    /* 蓝牙透传较慢：每 1s 交替请求基本信息 / 单体电压（内部限流，外层 500ms 调用） */
    int64_t now = esp_timer_get_time() / 1000;
    if (now - s_last_query_ms >= 1000) {
        s_last_query_ms = now;
        s_query_toggle = !s_query_toggle;
        if (s_query_toggle) jbd_send_req(JBD_REQ_BASIC, sizeof(JBD_REQ_BASIC));
        else                jbd_send_req(JBD_REQ_CELLS, sizeof(JBD_REQ_CELLS));
    }
}

/** 立即补发一次基本信息请求（时间宽限期内使用） */
void bms_jbd_poll_now(void)
{
    if (s_conn == BLE_HS_CONN_HANDLE_NONE) return;
    s_last_query_ms = esp_timer_get_time() / 1000;
    jbd_send_req(JBD_REQ_BASIC, sizeof(JBD_REQ_BASIC));
}

void bms_jbd_on_disconnect(void)
{
    s_conn = BLE_HS_CONN_HANDLE_NONE;
    s_rx_len = 0;
    s_have_basic = s_have_cells = false;
}

bool bms_jbd_gap_event(struct ble_gap_event *ev, void *arg)
{
    (void)ev; (void)arg;
    return false;   /* 事件由连接管理器统一处理，这里无需拦截 */
}
