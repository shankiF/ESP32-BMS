#include "meidisi_proto.h"

#include <string.h>
#include <stdio.h>
#include <math.h>

/* ------------------------------------------------------------------ */
/* CRC / 组帧 / 拆帧                                                   */
/* ------------------------------------------------------------------ */

uint16_t meidisi_crc16_ccitt_false(const uint8_t *d, size_t n)
{
    uint16_t crc = 0xFFFF;
    for (size_t i = 0; i < n; i++) {
        crc ^= (uint16_t)d[i] << 8;
        for (int b = 0; b < 8; b++) {
            if (crc & 0x8000) crc = (uint16_t)((crc << 1) ^ 0x1021);
            else              crc = (uint16_t)(crc << 1);
        }
    }
    return crc;
}

size_t meidisi_build(uint8_t *out, size_t cap, uint8_t code, uint8_t module,
                  const uint8_t *data, size_t dlen)
{
    size_t total = MEIDISI_FRAME_OVERHEAD + dlen;
    if (!out || cap < total || dlen > MEIDISI_DATA_MAX) return 0;

    size_t p = 0;
    out[p++] = MEIDISI_HEAD0;
    out[p++] = MEIDISI_HEAD1;
    out[p++] = code;
    out[p++] = module;
    out[p++] = (uint8_t)(dlen >> 8);
    out[p++] = (uint8_t)(dlen & 0xFF);
    if (dlen && data) { memcpy(out + p, data, dlen); p += dlen; }

    uint16_t crc = meidisi_crc16_ccitt_false(out, p);
    out[p++] = (uint8_t)(crc >> 8);
    out[p++] = (uint8_t)(crc & 0xFF);
    out[p++] = MEIDISI_TAIL0;
    out[p++] = MEIDISI_TAIL1;
    return p;
}

size_t meidisi_build_read(uint8_t *out, size_t cap, const uint8_t *ids, size_t n)
{
    return meidisi_build(out, cap, MEIDISI_CMD_READ, 0x00, ids, n);
}

/* 状态轮询的字段顺序 = 小程序 Object.keys(realMap)：
 * 整型键升序在前(70 71 72 73 79 80 81)，其余按插入序(7D 7F 7E 7C 7A 6F)。
 * ⚠ 别改成"按数值排序"——原样复刻才与小程序的请求帧逐字节一致。 */
static const uint8_t k_state_ids[13] = {
    0x70, 0x71, 0x72, 0x73, 0x79, 0x80, 0x81,
    0x7D, 0x7F, 0x7E, 0x7C, 0x7A, 0x6F
};

size_t meidisi_build_state_poll(uint8_t *out, size_t cap)
{
    return meidisi_build_read(out, cap, k_state_ids, sizeof(k_state_ids));
}

bool meidisi_parse(const uint8_t *frame, size_t flen,
                uint8_t *code, uint8_t *module,
                const uint8_t **data, size_t *dlen)
{
    if (!frame || flen < MEIDISI_FRAME_OVERHEAD) return false;
    if (frame[0] != MEIDISI_HEAD0 || frame[1] != MEIDISI_HEAD1) return false;
    if (frame[flen - 2] != MEIDISI_TAIL0 || frame[flen - 1] != MEIDISI_TAIL1) return false;

    size_t len = ((size_t)frame[4] << 8) | frame[5];
    if (len > MEIDISI_DATA_MAX) return false;
    if (MEIDISI_FRAME_OVERHEAD + len != flen) return false;

    uint16_t want = (uint16_t)(((uint16_t)frame[flen - 4] << 8) | frame[flen - 3]);
    if (meidisi_crc16_ccitt_false(frame, flen - 4) != want) return false;

    if (code)   *code   = frame[2];
    if (module) *module = frame[3];
    if (data)   *data   = frame + 6;
    if (dlen)   *dlen   = len;
    return true;
}

int meidisi_parse_values(const uint8_t *data, size_t dlen, meidisi_status_t *st)
{
    if (!data || !st) return 0;
    memset(st, 0, sizeof(*st));

    int cnt = 0;
    size_t i = 0;
    while (i + 2 <= dlen) {
        uint8_t pid = data[i];
        uint8_t len = data[i + 1];
        if (i + 2 + len > dlen) break;              /* 半截字段：丢弃 */
        const uint8_t *v = data + i + 2;

        uint32_t val = 0;                           /* 大端无符号 */
        for (uint8_t k = 0; k < len; k++) val = (val << 8) | v[k];

        switch (pid) {
        case MEIDISI_ID_RPM:      st->rpm          = (uint16_t)val; cnt++; break;
        case MEIDISI_ID_GEAR:     st->gear         = (uint8_t)val;  cnt++; break;
        case MEIDISI_ID_VBUS:     st->vbus_raw     = (uint16_t)val; cnt++; break;
        case MEIDISI_ID_IBUS:     st->ibus_raw     = (uint16_t)val; cnt++; break;
        case MEIDISI_ID_THROTTLE: st->throttle_raw = (uint16_t)val; cnt++; break;
        case MEIDISI_ID_PHASE_I:  st->phase_i_raw  = (uint16_t)val; cnt++; break;
        case MEIDISI_ID_T_CTRL:   st->t_ctrl_raw   = (uint8_t)val;  cnt++; break;
        case MEIDISI_ID_T_MOTOR:  st->t_motor_raw  = (uint8_t)val;  cnt++; break;
        case MEIDISI_ID_FAULT0:   st->faults = (st->faults & ~0x000000FFu) | ((val & 0xFFu) << 0);  cnt++; break;
        case MEIDISI_ID_FAULT1:   st->faults = (st->faults & ~0x0000FF00u) | ((val & 0xFFu) << 8);  cnt++; break;
        case MEIDISI_ID_FAULT2:   st->faults = (st->faults & ~0x00FF0000u) | ((val & 0xFFu) << 16); cnt++; break;
        case MEIDISI_ID_FAULT3:   st->faults = (st->faults & ~0xFF000000u) | ((val & 0xFFu) << 24); cnt++; break;
        case MEIDISI_ID_STATUS: {
            size_t hn = len > 8 ? 8 : len;          /* 状态字原样为 hex 串 */
            st->status_hex[0] = '\0';
            for (size_t k = 0; k < hn; k++)
                snprintf(st->status_hex + k * 2, 3, "%02X", v[k]);
            cnt++;
            break;
        }
        default: break;
        }
        i += 2 + len;
    }
    st->valid = (cnt > 0);
    return cnt;
}

/* ------------------------------------------------------------------ */
/* 派生量                                                              */
/* ------------------------------------------------------------------ */

float meidisi_speed_kmh(uint16_t rpm, uint16_t wheel_mm)
{
    /* 照抄小程序 index 页：
       currentSpeed = (wheel/1e3/1e3) * π * rpm * 60  （wheel 单位 mm） */
    return (float)wheel_mm / 1e6f * 3.14159265f * (float)rpm * 60.0f;
}

void meidisi_gear_str(uint8_t gear, char *out, size_t n)
{
    if (!out || n == 0) return;
    const char *s = NULL;
    switch (gear) {
    case 0:  s = "P"; break;
    case 10: s = "R"; break;
    case 9:  s = "A"; break;
    case 8:  s = "C"; break;
    case 7:  s = "H"; break;
    case 6:  s = "F"; break;
    default: s = NULL; break;
    }
    if (s) snprintf(out, n, "%s", s);
    else   snprintf(out, n, "%u", (unsigned)gear);
}

/* ------------------------------------------------------------------ */
/* 流式组帧                                                            */
/* ------------------------------------------------------------------ */

void meidisi_framer_reset(meidisi_framer_t *fr)
{
    if (fr) fr->len = 0;
}

static size_t find_head(const uint8_t *b, size_t n)
{
    for (size_t i = 0; i + 1 < n; i++) {
        if (b[i] == MEIDISI_HEAD0 && b[i + 1] == MEIDISI_HEAD1) return i;
    }
    return n;   /* 未找到 */
}

void meidisi_framer_feed(meidisi_framer_t *fr, const uint8_t *d, size_t n,
                      meidisi_frame_cb cb, void *user)
{
    if (!fr || !d || n == 0) return;

    /* 入缓冲；溢出时丢最旧的，保留尾部（可能含半帧） */
    if (fr->len + n > MEIDISI_RX_BUF) {
        size_t keep = MEIDISI_RX_BUF / 2;
        if (fr->len > keep) {
            memmove(fr->buf, fr->buf + (fr->len - keep), keep);
            fr->len = keep;
        }
        if (n > MEIDISI_RX_BUF - fr->len) {
            size_t skip = n - (MEIDISI_RX_BUF - fr->len);
            d += skip;
            n -= skip;
        }
    }
    memcpy(fr->buf + fr->len, d, n);
    fr->len += n;

    size_t start = 0;
    while (1) {
        size_t h = find_head(fr->buf + start, fr->len - start);
        if (h >= fr->len - start) {
            /* 没有帧头：全部丢弃，只留结尾一个 0x3F（可能是半个帧头） */
            if (fr->len - start >= 1 && fr->buf[fr->len - 1] == MEIDISI_HEAD0)
                start = fr->len - 1;
            else
                start = fr->len;
            break;
        }
        start += h;

        size_t avail = fr->len - start;
        if (avail < 6) break;                       /* 头部都不够，等更多 */
        size_t dataLen = ((size_t)fr->buf[start + 4] << 8) | fr->buf[start + 5];
        if (dataLen > MEIDISI_DATA_MAX) {              /* 不是本协议：跳过伪头 */
            start += 2;
            continue;
        }
        size_t total = MEIDISI_FRAME_OVERHEAD + dataLen;
        if (avail < total) break;                   /* 帧未收全 */

        uint16_t want = (uint16_t)(((uint16_t)fr->buf[start + total - 4] << 8) |
                                   fr->buf[start + total - 3]);
        if (fr->buf[start + total - 2] == MEIDISI_TAIL0 &&
            fr->buf[start + total - 1] == MEIDISI_TAIL1 &&
            meidisi_crc16_ccitt_false(fr->buf + start, total - 4) == want) {
            if (cb) cb(fr->buf + start, total, user);
            start += total;
        } else {
            fr->crc_err++;                      /* 计数但不停解析：可能只是伪头 */
            start += 2;                             /* CRC 不过：跳过伪头 */
        }
    }

    if (start > 0) {
        memmove(fr->buf, fr->buf + start, fr->len - start);
        fr->len -= start;
    }
}

/* ------------------------------------------------------------------ */
/* 自检（黄金向量来自已逐字节核对的 Python 参考实现）                   */
/* ------------------------------------------------------------------ */

static bool eq(const uint8_t *a, const uint8_t *b, size_t n)
{
    return memcmp(a, b, n) == 0;
}

/* 自检用的"收集最后一帧"回调 */
typedef struct {
    uint8_t f[MEIDISI_FRAME_MAX];
    size_t  n;
} meidisi_cap_t;

static void capture_cb(const uint8_t *frame, size_t len, void *user)
{
    meidisi_cap_t *c = (meidisi_cap_t *)user;
    if (!c || len > sizeof(c->f)) return;
    memcpy(c->f, frame, len);
    c->n = len;
}

bool meidisi_selftest(void)
{
    uint8_t f[MEIDISI_FRAME_MAX];

    /* 1) 状态轮询帧：必须与小程序实算逐字节一致 */
    static const uint8_t g_poll[] = {
        0x3F, 0x3F, 0x01, 0x00, 0x00, 0x0D,
        0x70, 0x71, 0x72, 0x73, 0x79, 0x80, 0x81, 0x7D, 0x7F, 0x7E, 0x7C, 0x7A, 0x6F,
        0x62, 0xF5, 0x3E, 0x3E
    };
    size_t n = meidisi_build_state_poll(f, sizeof(f));
    if (n != sizeof(g_poll) || !eq(f, g_poll, n)) return false;

    /* 2) 连接后读设备信息/参数帧 */
    static const uint8_t ids2[] = { 0x01, 0x02, 0x03, 0x6B, 0x6C, 0x62, 0x66, 0x44, 0x1B };
    static const uint8_t g_info[] = {
        0x3F, 0x3F, 0x01, 0x00, 0x00, 0x09,
        0x01, 0x02, 0x03, 0x6B, 0x6C, 0x62, 0x66, 0x44, 0x1B,
        0x2F, 0xDE, 0x3E, 0x3E
    };
    n = meidisi_build_read(f, sizeof(f), ids2, sizeof(ids2));
    if (n != sizeof(g_info) || !eq(f, g_info, n)) return false;

    /* 3) 合成一条响应并回解：rpm=3000 / gear=6 / vbus=394(→197.0V) / ibus=160(→10.0A) */
    static const uint8_t resp_data[] = {
        0x7D, 0x02, 0x0B, 0xB8,
        0x7F, 0x01, 0x06,
        0x81, 0x02, 0x01, 0x8A,
        0x7E, 0x01, 0xA0,
    };
    n = meidisi_build(f, sizeof(f), (uint8_t)(MEIDISI_CMD_READ + 0x80), 0x00,
                   resp_data, sizeof(resp_data));
    if (n == 0) return false;

    uint8_t code, module;
    const uint8_t *data;
    size_t dlen;
    if (!meidisi_parse(f, n, &code, &module, &data, &dlen)) return false;
    if (code != 0x81 || dlen != sizeof(resp_data)) return false;

    meidisi_status_t st;
    if (meidisi_parse_values(data, dlen, &st) != 4) return false;
    if (st.rpm != 3000 || st.gear != 6 || st.vbus_raw != 394 || st.ibus_raw != 160) return false;
    if ((int)(st.vbus_raw * 0.5f + 0.5f) != 197) return false;
    if ((int)(st.ibus_raw / 16.0f + 0.5f) != 10) return false;

    char gear[8];
    meidisi_gear_str(st.gear, gear, sizeof(gear));
    if (gear[0] != 'F' || gear[1] != '\0') return false;

    /* 速度：wheel=420mm rpm=3000 → (420/1e6)*π*3000*60 ≈ 237.5 */
    float sp = meidisi_speed_kmh(3000, 420);
    if (sp < 236.0f || sp > 239.0f) return false;

    /* 4) 流式组帧：逐字节分片喂入也要能拼出同一帧 */
    meidisi_framer_t fr;
    meidisi_framer_reset(&fr);
    meidisi_cap_t got;
    got.n = 0;
    for (size_t i = 0; i < n; i++)
        meidisi_framer_feed(&fr, f + i, 1, capture_cb, &got);
    if (got.n != n || !eq(got.f, f, n)) return false;

    return true;
}
