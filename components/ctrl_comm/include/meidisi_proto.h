/**
 * meidisi_proto — 美蒂斯电动车控制器 BLE 协议（纯逻辑层，无 BLE/平台依赖）
 *
 * 协议逆向自官方微信小程序「美蒂斯控制器」（该小程序是**通用**的，不限具体型号）。
 * 完整说明见 analysis/美蒂斯控制器BLE协议逆向.md
 * 参考实现（Python，已逐字节核对）：tools/meidisi_proto.py
 *
 * 帧格式（BLE 上为串口透传）：
 *   3F 3F | code(1B) | module(1B) | len(2B 大端) | data | CRC16-CCITT-FALSE(2B 大端) | 3E 3E
 *   响应 code = 请求 code + 0x80
 *   CRC-16/CCITT-FALSE：init 0xFFFF、poly 0x1021、不反转、不异或，覆盖 3F3F 起至 CRC 前
 *   len = data 的**字节数**
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---------- 常量 ---------- */

#define MEIDISI_HEAD0   0x3F
#define MEIDISI_HEAD1   0x3F
#define MEIDISI_TAIL0   0x3E
#define MEIDISI_TAIL1   0x3E

#define MEIDISI_FRAME_OVERHEAD  10      /* 3F3F(2)+code(1)+module(1)+len(2)+crc(2)+3E3E(2) */
/* 单帧 data 上限：
 *   请求：状态轮询 13B / 读设备信息 9B
 *   响应：13 个字段各 [id][len][val] 最坏 ~51B，读参数响应可能更长
 *   → 取 128 留足余量（len 字段本身是 2 字节，能表达更大值） */
#define MEIDISI_DATA_MAX        128
#define MEIDISI_FRAME_MAX       (MEIDISI_DATA_MAX + MEIDISI_FRAME_OVERHEAD)

#define MEIDISI_CMD_READ    0x01
#define MEIDISI_CMD_WRITE   0x02

/* 实时状态字段 ID（首页每秒轮询这 13 个） */
#define MEIDISI_ID_FAULT0   0x6F
#define MEIDISI_ID_FAULT1   0x70
#define MEIDISI_ID_FAULT2   0x71
#define MEIDISI_ID_FAULT3   0x72
#define MEIDISI_ID_STATUS   0x73
#define MEIDISI_ID_THROTTLE 0x79
#define MEIDISI_ID_T_MOTOR  0x7A
#define MEIDISI_ID_T_CTRL   0x7C
#define MEIDISI_ID_RPM      0x7D
#define MEIDISI_ID_IBUS     0x7E
#define MEIDISI_ID_GEAR     0x7F
#define MEIDISI_ID_PHASE_I  0x80
#define MEIDISI_ID_VBUS     0x81

/** 解析出的实时状态（原始量，换算见下方 helper） */
typedef struct {
    bool     valid;
    uint16_t rpm;           /* 0x7D 电机转速（RPM） */
    uint8_t  gear;          /* 0x7F 原始档位值 */
    uint16_t vbus_raw;      /* 0x81 母线电压（V = raw × 0.5） */
    uint16_t ibus_raw;      /* 0x7E 母线电流（A = raw ÷ 16） */
    uint16_t throttle_raw;  /* 0x79 转把电压（V = raw × 0.02） */
    uint16_t phase_i_raw;   /* 0x80 相电流（A = raw ÷ 16） */
    uint8_t  t_ctrl_raw;    /* 0x7C 控制器温度（℃ = raw − 50） */
    uint8_t  t_motor_raw;   /* 0x7A 电机温度（℃ = raw − 50） */
    uint32_t faults;        /* 6F/70/71/72 合成的 32 位故障位（bit0..31） */
    char     status_hex[17];/* 0x73 原样 hex（最多 8 字节） */
} meidisi_status_t;

/* ---------- 纯函数 ---------- */

/** CRC-16/CCITT-FALSE */
uint16_t meidisi_crc16_ccitt_false(const uint8_t *d, size_t n);

/** 组一帧（含头尾与 CRC）。cap 不足返回 0。 */
size_t meidisi_build(uint8_t *out, size_t cap, uint8_t code, uint8_t module,
                  const uint8_t *data, size_t dlen);

/** 组"读"请求（code=0x01, module=0x00），ids 为要读的参数 ID 列表。 */
size_t meidisi_build_read(uint8_t *out, size_t cap, const uint8_t *ids, size_t n);

/** 首页状态轮询帧（读 13 个实时字段）。 */
size_t meidisi_build_state_poll(uint8_t *out, size_t cap);

/** 校验并拆帧；成功时填 code/module/data/dlen 并返回 true。 */
bool meidisi_parse(const uint8_t *frame, size_t flen,
                uint8_t *code, uint8_t *module,
                const uint8_t **data, size_t *dlen);

/** 解析 read 响应 data（重复的 [id][len][val]）到 status；返回识别到的字段数。 */
int meidisi_parse_values(const uint8_t *data, size_t dlen, meidisi_status_t *st);

/** 速度换算（照抄小程序）：speed_kmh = wheel_mm/1e6 · π · rpm · 60 */
float meidisi_speed_kmh(uint16_t rpm, uint16_t wheel_mm);

/** 档位文本：0→"P" 10→"R" 9→"A" 8→"C" 7→"H" 6→"F"，其余转十进制。 */
void meidisi_gear_str(uint8_t gear, char *out, size_t n);

/* ---------- 流式组帧（BLE 通知分片 → 完整帧） ---------- */

#define MEIDISI_RX_BUF  512

typedef void (*meidisi_frame_cb)(const uint8_t *frame, size_t len, void *user);

typedef struct {
    uint8_t  buf[MEIDISI_RX_BUF];
    size_t   len;
    uint32_t crc_err;     /* 帧形对但 CRC/尾标志不过的次数（"连上但读不到数据"时的第一手证据） */
} meidisi_framer_t;

void meidisi_framer_reset(meidisi_framer_t *fr);
/** 喂入一段通知数据；每提取出一条 CRC 通过的完整帧就回调一次。 */
void meidisi_framer_feed(meidisi_framer_t *fr, const uint8_t *d, size_t n,
                      meidisi_frame_cb cb, void *user);

/** 自检：与 Python 参考实现核对过的黄金向量。全部通过返回 true。 */
bool meidisi_selftest(void);

#ifdef __cplusplus
}
#endif
