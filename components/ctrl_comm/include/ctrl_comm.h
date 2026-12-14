/**
 * ctrl_comm — 第三方控制器（电动车控制器）BLE 连接
 *
 * 与 bms_comm 的关系（重要）：
 *   - NimBLE 主机由 bms_comm 初始化；本模块**不**再 init，只发起第 2 条连接。
 *   - 正常模式下**只做定向直连（按配置的 MAC），不扫描** —— 避免与 bms_comm
 *     的扫描抢同一个 ble_gap_disc（NimBLE 同时只允许一路扫描）。
 *     因此控制器必须先在**配置模式**里扫描选中 MAC（配置模式 bms_comm 已停、
 *     射频空闲，扫描由 bms_scanner 完成）。
 *   - 连接 / GATT 发现 / 轮询 / 解析全部独立，互不干扰。
 *
 * 协议：美蒂斯（components/ctrl_comm/meidisi_proto.c，
 *       analysis/美蒂斯控制器BLE协议逆向.md）、APT（apt_proto.c）
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 控制器实时数据（已换算的工程值） */
typedef struct {
    bool     online;            /* 数据有效（近期收到帧） */
    uint32_t age_ms;            /* 距最近有效帧 ms（0xFFFFFFFF = 从未收到） */

    uint16_t rpm;               /* 0x7D 电机转速 RPM */
    float    speed_kmh;         /* 由 rpm + 轮径换算的速度 */
    uint8_t  gear;              /* 0x7F 档位原始值 */
    char     gear_str[4];       /* 档位文本：P/R/A/C/H/F 或十进制 */
    float    vbus;              /* 0x81 母线电压 V（×0.5） */
    float    ibus;              /* 母线电流 A —— ★ 已换算成本项目约定：**+充电 / −放电**
                                 *   （美蒂斯 0x7E 是无符号幅值、APT 是 s16，极性由
                                 *    cfg->ctrl_cur_dir 决定，见 ctrl_comm.c::ctrl_cur_signed） */
    float    power_w;           /* 母线电压 × 母线电流 W（与 ibus 同号：+充 / −放） */
    float    throttle_v;        /* 0x79 转把电压 V（×0.02） */
    float    phase_a;           /* 0x80 相电流 A（÷16） */
    float    t_ctrl;            /* 0x7C 控制器温度 ℃（−50） */
    float    t_motor;           /* 0x7A 电机温度 ℃（−50） */

    uint32_t faults;            /* 6F/70/71/72 合成故障位 */
    char     status_hex[17];    /* 0x73 状态字（原样 hex） */
} ctrl_data_t;

typedef enum {
    CTRL_STATE_IDLE = 0,        /* 未配置控制器 / 未启用 */
    CTRL_STATE_SCANNING,        /* 扫描中（仅配置模式测试用） */
    CTRL_STATE_CONNECTING,      /* 连接/发现中 */
    CTRL_STATE_ONLINE,          /* 在线 */
    CTRL_STATE_ERROR,           /* 错误 */
} ctrl_state_t;

typedef enum {
    CTRL_TEST_NONE      = 0,    /* 未运行 */
    CTRL_TEST_RUNNING   = 1,
    CTRL_TEST_OK        = 2,    /* 通过：已读到控制器数据 */
    CTRL_TEST_ERR_NOCONF= 3,    /* 未配置 MAC（需先扫描选择） */
    CTRL_TEST_ERR_CONNECT = 4,  /* 连不上 */
    CTRL_TEST_ERR_GATT  = 5,    /* 连上但没找到可写/可通知通道 */
    CTRL_TEST_ERR_NODATA= 6,    /* 通道正常但没数据 */
} ctrl_test_result_t;

/** 连接诊断（Web 用） */
typedef struct {
    int      state;             /* ctrl_state_t */
    char     text[48];
    int      test_result;       /* ctrl_test_result_t */
    int      test_step;         /* 1 连接 2 发现通道 3 等数据 4 结束 */
    uint32_t conn_ok, conn_fail, disc_count;
    int      last_disc_reason;
    uint32_t notify_rx;         /* 收到的通知条数 */
    uint32_t frames;            /* CRC 通过并解析的帧数 */
    /* 【新 2026-10-09】取证三件套：现场"连上但没数据/数据断断续续"靠这几个数分辨，
       以前这些丢弃点是**静默**的（`if (len > sizeof(buf)) break;` 一句就走），
       日志里啥也看不到，只能靠猜。都是"开机以来累计"，重连不清零。 */
    uint32_t ntf_oversize;      /* 单条通知超过缓冲上限被整条丢弃（=MTU/固件缓冲不匹配） */
    uint32_t csum_err;          /* APT：帧形对但厂商校验和不过（只诊断，不阻断解析） */
    uint32_t crc_err;           /* 美蒂斯：找到 3F3F+长度合理但 CRC/尾标志不过 */
    uint32_t update_drop;       /* 拿不到数据锁 → 整帧数据被丢（UI 卡住时才可能连续出现） */
    uint16_t notify_handle, write_handle;
    uint16_t notify_uuid,  write_uuid;
    uint8_t  notify_props, write_props;
    uint32_t age_ms;
    uint8_t  wheel_mm_lo, wheel_mm_hi;   /* 当前轮径（诊断显示用，小端拼 16 位） */
    uint8_t  addr_type;                  /* 当前生效的地址类型 0=PUBLIC 1=RANDOM */
} ctrl_diag_t;

/* ---------- 生命周期 ---------- */

/** 初始化（NimBLE 已由 bms_comm 初始化；这里只建状态/任务） */
esp_err_t ctrl_comm_init(void);

/** 正常模式：按配置启动控制器连接（ctrl_type == NONE 时空转） */
esp_err_t ctrl_comm_start(void);

/** 停止连接管理（进配置模式前调用） */
esp_err_t ctrl_comm_stop(void);

/* ---------- 数据访问 ---------- */

/** 线程安全地拷贝最新数据 */
void ctrl_comm_get_data(ctrl_data_t *out);

/** 当前状态 / 状态文本 */
ctrl_state_t ctrl_comm_get_state(void);
const char  *ctrl_comm_get_state_text(void);

/** 是否在线（近期有数据） */
bool ctrl_comm_online(void);

/* ---------- 配置模式：一次性连接测试（结果供网页"控制器"段用） ---------- */

/** 启动一次测试（后台执行）；结果通过 ctrl_comm_get_diag 查询 */
esp_err_t ctrl_comm_test_start(void);

/** 拷贝诊断 */
void ctrl_comm_get_diag(ctrl_diag_t *out);

/** 控制器协议自检（各协议黄金向量）；启动时调用一次 */
bool ctrl_comm_selftest(void);

#ifdef __cplusplus
}
#endif
