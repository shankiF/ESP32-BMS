#include "apt_proto.h"

#include <string.h>
#include <stdio.h>

/* ------------------------------------------------------------------ */
/* 厂商校验替换表（两张 256 字节，逆向自小程序 utils/index.js）        */
/* csum = [ t[sum_lo], r[(255 - sum_lo) & 0xFF] ]，sum = payload 字节和 */
/* ------------------------------------------------------------------ */

static const uint8_t k_csum_r[256] = {
     39, 203,   5, 153,   7, 109, 150, 188,  87, 140,  74, 173, 160, 158, 143, 175,
    104,  32, 188,  79,  86,  45,  81, 153, 151,  79, 128, 139, 127, 149, 237, 202,
    116, 230, 179, 148,   8, 148, 167, 246, 101,  52, 224,  63, 238, 174, 119, 180,
     35, 144, 139, 133, 197, 168, 136,   0,  59, 209, 169,   5,  53,  13, 188, 186,
    143, 212,  38, 127, 120, 172,  38,  37, 211, 250,  94,  90, 221,  24, 143, 104,
     17, 167, 164,  32,  73,  39, 242,  16,  37, 197, 190, 253, 176, 115, 255, 141,
     65,  62, 102,  67, 160, 220, 156, 176, 106, 133, 203, 232, 183,   5,  95,  52,
    249,  14,  14,   6,  40, 210,  21,  50,  28, 209, 197,  90,  58, 240,  63, 170,
     82, 204, 124, 198, 200,  77, 144,   1, 242, 126,  47, 208, 194, 156, 112, 126,
    165, 109, 209,  33, 170, 210, 123, 204, 231, 160, 200,   6,  25, 172,   3, 123,
    138,  37, 111, 242,  56,  39, 138, 127,  51, 140, 146, 250,  71,   6,  73, 175,
    219, 107, 246,  87,  25,  79, 172,  72,  79, 216, 206, 232, 149, 206, 211, 103,
    177, 242,  71, 174,  55, 145,  18, 146, 245,  88, 253,  78, 141, 106, 114,  48,
    100, 176, 131, 146, 187, 112,  47,  12,  28,  34, 224, 232, 248, 127,  55, 214,
    142, 218,  12, 225,  14, 179, 177, 162, 255, 138, 119, 180, 222, 241, 116, 104,
      8, 229, 131, 185, 218,  94, 139, 130,  22,  37,   5, 238, 136, 230, 184,  48,
};

static const uint8_t k_csum_t[256] = {
    179, 165, 196,  51, 108,  98,  15,  10,   5, 127,  69,   2, 141, 217, 157,  12,
    127,  19, 253,   0, 162, 232,   5, 146,  46, 191,  79, 131,  48, 128, 245,  20,
     47, 167,  84, 192,  16, 151,  16,  42,  55,  48,  89,  85, 239, 163, 108,  19,
     12, 133,  92, 192, 207,  35,  18,  47,   9,  22, 146, 229, 131,  23, 129, 133,
    158,  20, 228, 140,  55, 131,  43,  62, 205, 246, 110, 225, 230, 239, 246,  40,
    174, 246, 255, 242, 226, 234, 188,  53, 236, 149, 156,  52,  80, 130, 204, 249,
     70,  19, 253, 255, 168, 206, 103,  47,  15, 248,  14,  13,  58, 101,  68,  52,
    175, 142, 111,   0, 164, 228,  12, 138,  31, 100, 244, 217,  93, 108, 222,  86,
    113, 205,  38, 129,  45,  33, 205, 227,  69,  95, 192,  67, 178, 172,  93,  29,
     85, 116,  51,  80, 221, 186,   9,  23, 234, 172,  34,  58, 114, 123, 192, 134,
    101, 105, 231, 122, 140,  36,  99,  67, 183,  82,  13, 235,  23, 109,  73, 205,
    233, 209, 211,  76,  84,  19, 188, 196, 149, 149, 175, 193,  89,  87, 121, 111,
    106,  16, 200,  82, 142, 126,  51,  55, 173, 250, 123, 107,  49,  79,  17,  42,
    178, 204, 216,  90, 211, 152,  43, 122, 103,  70,  34, 213, 217, 169,  17, 251,
    202, 234,  82, 113, 251, 215,  69, 168, 110, 126, 148,  44, 200, 251, 188,  30,
    250, 142, 201, 228,  32, 241,  96,  31, 169, 232,   3, 221, 185,  25, 145,  17,
};

/* ------------------------------------------------------------------ */
/* 校验 / 组帧 / 拆帧                                                  */
/* ------------------------------------------------------------------ */

void apt_csum2(const uint8_t *payload, size_t n, uint8_t out[2])
{
    uint32_t sum = 0;
    for (size_t i = 0; i < n; i++) sum += payload[i];
    uint8_t lo = (uint8_t)(sum & 0xFF);
    out[0] = k_csum_t[lo];
    out[1] = k_csum_r[(uint8_t)(255u - lo)];
}

size_t apt_build(uint8_t *out, size_t cap, uint8_t cmd, uint8_t sub,
                 const uint8_t *data, size_t dlen)
{
    size_t plen = 4 + dlen;                     /* 02 01 cmd sub + data */
    size_t total = 1 + plen + 2;                /* + A8 + csum */
    if (!out || cap < total || dlen > APT_DATA_MAX) return 0;

    size_t p = 0;
    out[p++] = APT_PRE1;
    out[p++] = APT_PRE2;
    out[p++] = cmd;
    out[p++] = sub;
    if (dlen && data) { memcpy(out + p, data, dlen); p += dlen; }

    uint8_t cs[2];
    apt_csum2(out, p, cs);                      /* csum 只覆盖 payload */

    /* 组装最终帧：A8 + payload + csum —— 先移位腾出首字节 */
    memmove(out + 1, out, p);
    out[0] = APT_HEAD;
    out[1 + p]     = cs[0];
    out[1 + p + 1] = cs[1];
    return total;
}

size_t apt_build_status_poll(uint8_t *out, size_t cap)
{
    const uint8_t d[1] = { APT_STATUS_BYTES };
    return apt_build(out, cap, APT_CMD_STATUS, APT_SUB_STATUS, d, 1);
}

bool apt_parse(const uint8_t *f, size_t flen,
               uint8_t *cmd, uint8_t *sub,
               const uint8_t **data, size_t *dlen)
{
    if (!f || flen < APT_FRAME_OVERHEAD) return false;
    if (f[0] != APT_HEAD || f[1] != APT_PRE1 || f[2] != APT_PRE2) return false;

    size_t len = f[5];
    if (len > APT_DATA_MAX) return false;
    if (APT_FRAME_OVERHEAD + len != flen) return false;

    if (cmd)  *cmd  = f[3];
    if (sub)  *sub  = f[4];
    if (data) *data = f + 6;
    if (dlen) *dlen = len;
    return true;
}

/* ------------------------------------------------------------------ */
/* 实时状态解析（小端；偏移见头文件）                                   */
/* ------------------------------------------------------------------ */

static int16_t rd_s16(const uint8_t *p) { return (int16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8)); }
static uint16_t rd_u16(const uint8_t *p) { return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8)); }

int apt_parse_status(const uint8_t *d, size_t n, apt_status_t *st)
{
    if (!d || !st) return 0;
    memset(st, 0, sizeof(*st));
    int cnt = 0;
    const size_t need = 17;                     /* 我们解析到 +16 */
    if (n < need) return 0;

    st->voltage_dv     = rd_s16(d + 0);  cnt++;
    st->bus_current_da = rd_s16(d + 2);  cnt++;
    st->rpm            = rd_s16(d + 4);  cnt++;
    st->t_ctrl_raw     = d[6];           cnt++;
    st->t_motor_raw    = d[7];           cnt++;
    st->phase_i_da     = rd_u16(d + 8);  cnt++;
    st->throttle_cv    = rd_u16(d + 10); cnt++;
    st->gear_byte      = d[12];          cnt++;
    st->ctrl_status    = rd_u16(d + 13); cnt++;
    st->faults         = rd_u16(d + 15); cnt++;

    st->valid = true;
    return cnt;
}

uint8_t apt_gear_num(uint8_t g) { return (uint8_t)(g & 0x0F); }

const char *apt_run_status(uint8_t g)
{
    switch ((g >> 4) & 0x0F) {
    case 0: return "空闲";
    case 1: return "启动";
    case 2: return "参数设置";
    case 3: return "运行";
    case 4: return "停止";
    case 5: return "等待";
    case 6: return "故障";
    default: return "?";
    }
}

const char *apt_fault_name(int bit)
{
    switch (bit) {
    case  0: return "霍尔故障";
    case  1: return "硬件过流";
    case  2: return "相过流";
    case  3: return "过压";
    case  4: return "欠压";
    case  5: return "转把故障";
    case  6: return "控制器过温";
    case  7: return "电机过温";
    case  8: return "堵转保护";
    case  9: return "缺相保护";
    case 10: return "Mosfet故障";
    case 11: return "相传感器偏置故障";
    case 12: return "母线传感器偏置故障";
    case 13: return "控制器温度传感器故障";
    case 14: return "电机温度传感器故障";
    default: return NULL;
    }
}

/* ------------------------------------------------------------------ */
/* 流式组帧                                                            */
/* ------------------------------------------------------------------ */

void apt_framer_reset(apt_framer_t *fr)
{
    if (!fr) return;
    fr->len = 0;
    /* ★ 计数不清：诊断页上的 csum_err/crc_err 是"开机以来一共多少次"，
       每次重连就归零的话，现场正好看不出"重连后开始大量丢帧"这种模式。 */
}

void apt_framer_feed(apt_framer_t *fr, const uint8_t *d, size_t n,
                     apt_frame_cb cb, void *user)
{
    if (!fr || !d || n == 0) return;

    if (fr->len + n > APT_RX_BUF) {
        size_t keep = APT_RX_BUF / 2;
        if (fr->len > keep) {
            memmove(fr->buf, fr->buf + (fr->len - keep), keep);
            fr->len = keep;
        }
        if (n > APT_RX_BUF - fr->len) {
            size_t skip = n - (APT_RX_BUF - fr->len);
            d += skip;
            n -= skip;
        }
    }
    memcpy(fr->buf + fr->len, d, n);
    fr->len += n;

    size_t pos = 0;
    while (1) {
        /* 找 0xA8 */
        while (pos < fr->len && fr->buf[pos] != APT_HEAD) pos++;
        if (fr->len - pos < APT_FRAME_OVERHEAD) break;      /* 不够一帧头，等更多 */

        if (fr->buf[pos + 1] != APT_PRE1 || fr->buf[pos + 2] != APT_PRE2) {
            pos += 1;                                       /* 伪头，前移一个字节 */
            continue;
        }
        size_t len = fr->buf[pos + 5];
        if (len > APT_DATA_MAX) { pos += 1; continue; }

        size_t total = APT_FRAME_OVERHEAD + len;
        if (fr->len - pos < total) break;                   /* 帧未收全 */

        /* 校验和只做诊断：小程序本身不校验响应，避免因厂商差异把帧全丢了 */
        uint8_t want[2];
        apt_csum2(fr->buf + pos + 1, total - 3, want);
        if (want[0] != fr->buf[pos + total - 2] || want[1] != fr->buf[pos + total - 1])
            fr->csum_err++;

        if (cb) cb(fr->buf + pos, total, user);
        pos += total;
    }

    if (pos > 0) {
        memmove(fr->buf, fr->buf + pos, fr->len - pos);
        fr->len -= pos;
    }
}

/* ------------------------------------------------------------------ */
/* 自检                                                                */
/* ------------------------------------------------------------------ */

/* 自检用的帧收集（累加条数，便于一次喂多帧） */
static uint8_t s_apt_cap[APT_FRAME_MAX];
static void apt_selftest_cb(const uint8_t *fr_, size_t len, void *user)
{
    size_t *pn = (size_t *)user;
    if (!fr_ || !pn || len > APT_FRAME_MAX) return;
    memcpy(s_apt_cap, fr_, len);
    *pn += 1;
}

bool apt_selftest(void)
{
    uint8_t f[APT_FRAME_MAX];

    /* 1) 状态请求帧：A8 02 01 24 01 1F 3E 4F */
    static const uint8_t g_poll[] = { 0xA8, 0x02, 0x01, 0x24, 0x01, 0x1F, 0x3E, 0x4F };
    size_t n = apt_build_status_poll(f, sizeof(f));
    if (n != sizeof(g_poll) || memcmp(f, g_poll, n) != 0) return false;

    /* 2) 读控制器信息帧：A8 02 01 22 0A 2A 95 8A */
    static const uint8_t g_info[] = { 0xA8, 0x02, 0x01, 0x22, 0x0A, 0x2A, 0x95, 0x8A };
    n = apt_build(f, sizeof(f), APT_CMD_READ, 0x0A, (const uint8_t[]){0x2A}, 1);
    if (n != sizeof(g_info) || memcmp(f, g_info, n) != 0) return false;

    /* 3) 合成一条状态响应并回解
       ★ 2026-10-09 修正：响应比请求**多一个长度字节**（f[5]=后续 data 字节数），
         apt_parse / apt_framer_feed 都按 `total = 8 + f[5]` 收帧。这里以前直接把
         31 字节 payload 交给 apt_build()，于是 data[0]（电压低字节 0x58）被当成长度，
         解出的帧长 8+88=96 ≠ 实际的 38 → apt_parse 判 false → **APT 自检一直是失败的**
         （开机日志报"APT 协议自检失败"，但没人把它和"自检从来没绿过"联系起来）。
         正确做法：把长度字节作为 data 的第一个字节传进去。 */
    uint8_t data[31];
    memset(data, 0, sizeof(data));
    data[0] = 0x58; data[1] = 0x02;     /* 电压 600 → 60.0V */
    data[2] = 0x64; data[3] = 0x00;     /* 母线电流 100 → 10.0A */
    data[4] = 0xB0; data[5] = 0x04;     /* 转速 1200 */
    data[6] = 55 + 35;                  /* 电控温度 90 → 35℃ */
    data[7] = 55 + 42;                  /* 电机温度 97 → 42℃ */
    data[8] = 0x2C; data[9] = 0x01;     /* 相线峰值电流 300 → 30.0A */
    data[10] = 0x84; data[11] = 0x03;   /* 油门电压 900 → 9.00V */
    data[12] = 0x32;                    /* 档位：高nibble=3(运行) 低nibble=2 */
    data[13] = 0x02; data[14] = 0x00;   /* 控制器状态位1 */
    data[15] = 0x21; data[16] = 0x00;   /* 故障位0 + 位5 */

    /* 长度字节 + payload = 响应的 data 段 */
    uint8_t resp_data[1 + sizeof(data)];
    resp_data[0] = (uint8_t)sizeof(data);
    memcpy(resp_data + 1, data, sizeof(data));
    n = apt_build(f, sizeof(f), APT_CMD_STATUS, APT_SUB_STATUS,
                  resp_data, sizeof(resp_data));
    if (n == 0) return false;
    /* 形状自检：总长必须 = 8 + f[5]，否则 apt_parse / 组帧器会把它当半帧丢掉 */
    if (f[5] != (uint8_t)sizeof(data)) return false;
    if (n != APT_FRAME_OVERHEAD + sizeof(data)) return false;

    uint8_t cmd, sub;
    const uint8_t *pd;
    size_t dl;
    if (!apt_parse(f, n, &cmd, &sub, &pd, &dl)) return false;
    if (cmd != APT_CMD_STATUS || sub != APT_SUB_STATUS || dl != sizeof(data)) return false;

    apt_status_t st;
    if (apt_parse_status(pd, dl, &st) != 10) return false;
    if (st.voltage_dv != 600) return false;
    if (st.bus_current_da != 100) return false;
    if (st.rpm != 1200) return false;
    if ((int)st.t_ctrl_raw - APT_TEMP_OFFSET != 35) return false;
    if ((int)st.t_motor_raw - APT_TEMP_OFFSET != 42) return false;
    if (st.phase_i_da != 300) return false;
    if (st.throttle_cv != 900) return false;
    if (apt_gear_num(st.gear_byte) != 2) return false;
    if (strcmp(apt_run_status(st.gear_byte), "运行") != 0) return false;
    if (st.ctrl_status != 0x0002) return false;
    if (st.faults != 0x0021) return false;
    if (!apt_fault_name(0) || !apt_fault_name(5) || apt_fault_name(15) != NULL) return false;

    /* 4) 逐字节分片喂入也要能拼出同一帧 */
    static size_t capn;
    apt_framer_t fr;
    apt_framer_reset(&fr);
    capn = 0;
    for (size_t i = 0; i < n; i++)
        apt_framer_feed(&fr, f + i, 1, apt_selftest_cb, &capn);
    if (capn != 1 || memcmp(s_apt_cap, f, n) != 0) return false;

    /* 5) ★ 校验和只做诊断、不阻断（2026-10-09 逆向文档 §5 的既定行为，锁进自检）：
          把末字节的 csum 改坏 → 帧照样回调，但 csum_err 计数 +1。
          响应帧与请求帧**同构**（analysis/APT控制器BLE协议逆向.md:34），所以上面用
          apt_build 合成的响应形状是对的；真正没验证的是响应校验和的覆盖范围，
          这条恰好把"因此不强制校验"这个取舍固定下来，将来有人改成阻断就会红。 */
    {
        uint8_t bad[APT_FRAME_MAX];
        memcpy(bad, f, n);
        bad[n - 1] ^= 0xFF;
        apt_framer_reset(&fr);
        fr.csum_err = 0;                  /* 这一段单独计量 */
        capn = 0;
        apt_framer_feed(&fr, bad, n, apt_selftest_cb, &capn);
        if (capn != 1) return false;      /* 没被丢弃 */
        if (fr.csum_err != 1) return false;
        fr.csum_err = 0;
    }

    /* 6) 前面混垃圾（含伪头 A8 3F 3F）也要能重新同步到真帧 */
    {
        uint8_t noisy[APT_FRAME_MAX + 8];
        size_t m = 0;
        noisy[m++] = 0xA8; noisy[m++] = 0x3F; noisy[m++] = 0x3F;   /* 伪头：前缀不对 */
        noisy[m++] = 0x11; noisy[m++] = 0x22;
        memcpy(noisy + m, f, n); m += n;
        apt_framer_reset(&fr);
        capn = 0;
        apt_framer_feed(&fr, noisy, m, apt_selftest_cb, &capn);
        if (capn != 1 || memcmp(s_apt_cap, f, n) != 0) return false;
    }

    return true;
}
