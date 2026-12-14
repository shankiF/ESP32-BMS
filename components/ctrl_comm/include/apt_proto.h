/**
 * apt_proto — APT 电动车控制器 BLE 协议（纯逻辑层，无 BLE/平台依赖）
 *
 * 协议逆向自官方微信小程序「APTNeoPolo」（appid wx9e8686e1b223cb6f）。
 *
 * 帧格式：
 *   A8 | 02 | 01 | cmd | sub | len | data[len] | csum(2B)
 *   - 请求 payload = 02 01 cmd sub <data...>；csum 只覆盖 payload（不含 A8）
 *   - csum = [ t[sum & 0xFF], r[(255 - sum & 0xFF) & 0xFF] ]，sum = payload 各字节 16 位累加
 *     （t / r 是厂商两张 256 字节替换表，见 k_csum_t / k_csum_r）
 *   - 响应同构，且 data 段前 5 字节固定为 02 01 cmd sub len
 *
 * 实时状态：cmd=0x24, sub=0x01, data=[0x1F]（请求 31 字节）
 *   响应 data 按小程序 menusList+statusList 排序后的字段表切分（小端）：
 *     +0..1   电压        s16  ÷10  V
 *     +2..3   母线电流     s16  ÷10  A
 *     +4..5   转速        s16  RPM      ← 速度/里程用这个
 *     +6      电控温度     u8   −55 ℃
 *     +7      电机温度     u8   −55 ℃
 *     +8..9   相线峰值电流  u16  ÷10  A
 *     +10..11 油门电压     u16  ÷100 V
 *     +12     档位        u8   高nibble=运行状态(0空闲/1启动/2参数设置/3运行/4停止/5等待/6故障)，低nibble=档位号
 *     +13..14 控制器状态    u16  位域
 *     +15..16 故障信息     u16  位域
 *   （+17 之后为 端口状态/Iq/Id/弱磁/历史故障/线性刹车电压，本模块不解析）
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define APT_HEAD        0xA8
#define APT_PRE1        0x02
#define APT_PRE2        0x01
#define APT_FRAME_OVERHEAD  8       /* A8 + 02 + 01 + cmd + sub + len + csum(2) */
#define APT_DATA_MAX        64
#define APT_FRAME_MAX       (APT_DATA_MAX + APT_FRAME_OVERHEAD)

#define APT_CMD_READ       0x22     /* 读参数 */
#define APT_CMD_WRITE      0x23     /* 写参数 */
#define APT_CMD_STATUS     0x24     /* 实时状态 */
#define APT_SUB_STATUS     0x01
#define APT_STATUS_BYTES   0x1F     /* 状态请求的数据字节数（小程序用值） */

/** 解析出的实时状态（原始整数量，换算见注释 / helper） */
typedef struct {
    bool     valid;
    int16_t  voltage_dv;     /* 电压 0.1V（÷10 → V） */
    int16_t  bus_current_da; /* 母线电流 0.1A（÷10 → A） */
    int16_t  rpm;            /* 转速（RPM，带符号；负=反转） */
    uint8_t  t_ctrl_raw;     /* 电控温度 raw（℃ = raw − 55） */
    uint8_t  t_motor_raw;    /* 电机温度 raw（℃ = raw − 55） */
    uint16_t phase_i_da;     /* 相线峰值电流 0.1A */
    uint16_t throttle_cv;    /* 油门电压 0.01V */
    uint8_t  gear_byte;      /* 档位字节（原样） */
    uint16_t ctrl_status;    /* 控制器状态位域 */
    uint16_t faults;         /* 故障信息位域 */
} apt_status_t;

#define APT_TEMP_OFFSET  55     /* 温度换算偏移（★ 与美蒂斯的 50 不同） */

/* ---------- 校验 / 组帧 / 拆帧 ---------- */

/** 计算 checksum（覆盖 payload），写入 out[0..1] */
void   apt_csum2(const uint8_t *payload, size_t n, uint8_t out[2]);

/** 组一帧：payload = 02 01 cmd sub data...，帧 = A8 + payload + csum。cap 不足返回 0。 */
size_t apt_build(uint8_t *out, size_t cap, uint8_t cmd, uint8_t sub,
                 const uint8_t *data, size_t dlen);

/** 实时状态请求帧（A8 02 01 24 01 1F 3E 4F） */
size_t apt_build_status_poll(uint8_t *out, size_t cap);

/** 拆帧：校验头/长度，填 cmd/sub/data/dlen。成功返回 true。 */
bool   apt_parse(const uint8_t *frame, size_t flen,
                 uint8_t *cmd, uint8_t *sub,
                 const uint8_t **data, size_t *dlen);

/** 解析实时状态 data（见头注释偏移表）；返回识别到的字段数。 */
int    apt_parse_status(const uint8_t *data, size_t dlen, apt_status_t *st);

/** 档位号（低 nibble） */
uint8_t apt_gear_num(uint8_t gear_byte);
/** 运行状态文本（高 nibble：0空闲 1启动 2参数设置 3运行 4停止 5等待 6故障） */
const char *apt_run_status(uint8_t gear_byte);
/** 故障位名（0..14），非法返回 NULL */
const char *apt_fault_name(int bit);

/* ---------- 流式组帧（BLE 通知 → 完整帧） ---------- */

#define APT_RX_BUF  512

typedef void (*apt_frame_cb)(const uint8_t *frame, size_t len, void *user);

typedef struct {
    uint8_t buf[APT_RX_BUF];
    size_t  len;
    uint32_t csum_err;      /* 诊断：校验和不匹配的帧数（不阻断解析） */
} apt_framer_t;

void apt_framer_reset(apt_framer_t *fr);
void apt_framer_feed(apt_framer_t *fr, const uint8_t *d, size_t n,
                     apt_frame_cb cb, void *user);

/** 自检（黄金向量）：全部通过返回 true */
bool apt_selftest(void);

#ifdef __cplusplus
}
#endif
