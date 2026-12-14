/**
 * bms_comm — BMS 蓝牙通信公共接口
 *
 * 支持协议：
 *   - JK（极空）  : 帧 55 AA EB 90，300 字节，累加和 CRC，JK02_24S/32S 布局
 *   - ANT（蚂蚁） : 帧 7E A1 .. CRC16-MODBUS .. AA 55，变长
 *   - JBD（嘉佰达）: 帧 DD <cmd> <len> .. chk16 .. 77，BLE 服务 FF00（写 FF01/通知 FF02 见下）
 *
 * 协议细节见 analysis/逆向分析报告.md 第 3 节；JBD 依据官方《Smart BMS protocol V4》
 * + GitHub 开源实现还原（https://github.com/ethycS0/jbd_bms、syssi/esphome-jbd-bms）。
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"
#include "nvs_config.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BMS_MAX_CELLS 32

/** 共享 BMS 数据（对应原固件 84 字节数据结构的语义重建） */
typedef struct {
    bool     online;                /* 数据有效（在线） */
    uint32_t last_update_ms;        /* 最近一帧有效数据时间 (esp_timer, ms) */

    float    total_voltage;         /* 总电压 V */
    float    current;               /* 电流 A（+充电 / -放电） */
    float    power;                 /* 功率 W（+充电 / -放电） */

    uint8_t  soc;                   /* 电量 % */
    uint8_t  soh;                   /* 健康度 %（无则为 0） */

    float    remain_capacity;       /* 剩余容量 Ah */
    float    total_capacity;        /* 总容量 Ah */
    float    cycle_capacity;        /* 循环容量 Ah */
    uint32_t cycle_count;           /* 循环次数 */

    float    temp_battery;          /* 电池温度 ℃（无数据 -1000） */
    float    temp_mos;              /* MOS 温度 ℃ */
    float    temp_balance;          /* 均衡温度 ℃ */

    uint8_t  cell_count;            /* 串数 */
    uint16_t cell_mv[BMS_MAX_CELLS];/* 单体电压 mV */
    float    cell_min_v;            /* 单体最低 V */
    float    cell_max_v;            /* 单体最高 V */
    float    cell_avg_v;            /* 单体平均 V */
    float    cell_delta_v;          /* 压差 V */
    uint8_t  cell_min_idx;          /* 最低串序号（1 起） */
    uint8_t  cell_max_idx;          /* 最高串序号（1 起） */

    uint32_t status_flags;          /* 状态/告警位（原样透传） */
} bms_data_t;

/** 连接状态（UI 显示用） */
typedef enum {
    BMS_STATE_IDLE = 0,     /* 未配置 MAC */
    BMS_STATE_SCANNING,     /* 扫描中 */
    BMS_STATE_CONNECTING,   /* 连接中 */
    BMS_STATE_ONLINE,       /* 在线 */
    BMS_STATE_ERROR,        /* 错误 */
} bms_state_t;

/** 扫描结果项（Web 配置用） */
typedef struct {
    uint8_t mac[6];
    char    name[32];
    bool    has_name;
    int8_t  rssi;
    char    type[4];        /* "jk" / "ant" / "jbd" / "" */
} bms_scan_item_t;

/* ---------- 生命周期 ---------- */

/** 初始化 NimBLE 与连接管理任务（app 启动时调用一次） */
esp_err_t bms_comm_init(void);

/** 按配置设置 BLE 发射功率（网页改完即时生效，无需重启） */
void bms_comm_apply_tx_power(void);

/** 正常模式：按配置连接 BMS（非阻塞，后台状态机自动重连） */
esp_err_t bms_comm_start(void);

/** 停止连接管理（进入配置模式前调用） */
esp_err_t bms_comm_stop(void);

/* ---------- 数据访问 ---------- */

/** 线程安全地拷贝最新数据 */
void bms_comm_get_data(bms_data_t *out);

/** 等待新数据（最多 timeout_ms）：有数据立即返回 true，超时返回 false */
bool bms_comm_wait_update(uint32_t timeout_ms);

/** 当前连接状态 */
bms_state_t bms_comm_get_state(void);

/** 状态文本（连接界面显示，如 "连接电池中..."） */
const char *bms_comm_get_state_text(void);

/* ---------- 配置模式扫描（Web 用） ---------- */

/** 开始扫描附近设备。★ 结果**跨次累积**（不清空），需要清空用 bms_scanner_clear() */
esp_err_t bms_scanner_start(void);

/** 清空已收集的扫描结果（配置页"清空"按钮） */
void bms_scanner_clear(void);

/** 停止扫描 */
void bms_scanner_stop(void);

/** 是否正在扫描 */
bool bms_scanner_is_running(void);

/** 拷贝扫描结果，返回条目数（最多 max） */
int bms_scanner_get_results(bms_scan_item_t *out, int max);

/* ---------- 协议内部接口（bms_jk/bms_ant/bms_comm 之间） ---------- */

struct ble_gap_event;

/** 协议模块：GAP 事件处理（仅 JBD 有实现；JK/ANT 的 GAP 事件统一由 bms_comm.c 的
 *  gap_cb 分发到 on_connect/on_disconnect/on_notify —— 这里曾声明过
 *  bms_jk_gap_event / bms_ant_gap_event 但全仓无实现，属于会误导人的死声明，已删） */
bool bms_jbd_gap_event(struct ble_gap_event *ev, void *arg);

/** 协议模块：周期性调用（轮询/超时检测），由管理任务驱动 */
void bms_jk_poll(void);
void bms_ant_poll(void);
void bms_jbd_poll(void);

/** 协议模块：连接建立后发起 GATT 发现（阻塞式，管理任务上下文调用） */
esp_err_t bms_jk_on_connect(uint16_t conn_handle);
esp_err_t bms_ant_on_connect(uint16_t conn_handle);
esp_err_t bms_jbd_on_connect(uint16_t conn_handle);

/** 协议模块：断开清理 */
void bms_jk_on_disconnect(void);
void bms_ant_on_disconnect(void);
void bms_jbd_on_disconnect(void);

/** 数据上报（协议解析成功后调用，线程安全） */
void bms_comm_report(const bms_data_t *data);

/** 链路活性上报（协议层在**校验和通过**后调用，不必等字段解析成功）。
 *  管理任务用它判定"链路是否还活着"：只要还有通知或还有合法帧，就不主动断开。
 *  这样"收得到字节但解析不出"（未知布局/JK04）不再被误判成断线。 */
void bms_comm_rx_activity(void);

/** CRC 失败计数（协议层校验不过时调用，诊断页显示"帧长/协议版本不匹配"信号） */
void bms_comm_crc_fail(void);

/** 刷新率统计上报（协议层在每个统计窗口结束时调用；只进诊断页与日志，不参与任何判定） */
void bms_comm_report_rate(uint16_t fps_x100, uint16_t avg_ms,
                          uint16_t min_ms, uint16_t max_ms, uint16_t ntf_rate_x10);

/** 遥测帧类型计数（0x01 设置帧 / 0x02 遥测帧 / 0x03 设备信息帧 / 其它），协议层取证用 */
void bms_comm_count_frame_type(uint8_t type);

/** 累计成功上报帧数（协议层用它判断"这轮连接有没有进展"，例如 JK 的补发查询状态机） */
uint32_t bms_comm_report_count(void);

/** 改判查询命令的写类型：true = 优先用带回执的 WRITE，false = 恢复默认的 WRITE_NO_RSP。
 *  只在"命令发出去却完全换不到数据帧"时由协议层改判（每次连接开始自动复位）。 */
void bms_comm_write_prefer_rsp(bool on);

/** 当前生效的 BMS 类型（配置） */
bms_type_t bms_comm_get_type(void);

/** 目标 MAC（配置，未配置返回 false） */
bool bms_comm_get_target_mac(uint8_t mac_out[6]);

/** BLE 名称过滤器（配置） */
const char *bms_comm_get_name_filter(void);

/** 状态文本更新（协议层调用，如 "BMS online"） */
void bms_comm_set_state(bms_state_t st, const char *text);

/* NimBLE 广播包结构（仅需前向声明） */
struct ble_gap_disc_desc;

/** 按广播包猜测 BMS 类型："jk"/"ant"/"jbd"/""（扫描与 Web 共用） */
void bms_comm_guess_type(const char *adv_name, char type_out[4]);

/** 同上，但包含服务 UUID 判断（JBD 广播 0xFF00），需要广播原始包 */
void bms_comm_guess_type_ex(const struct ble_gap_disc_desc *desc, char type_out[4]);

/** 连接测试结果 */
typedef enum {
    BMS_TEST_NONE = 0,          /* 未运行 */
    BMS_TEST_RUNNING = 1,       /* 测试中 */
    BMS_TEST_OK = 2,            /* 通过：已读到数据 */
    BMS_TEST_ERR_NO_TARGET = 3, /* 扫描不到目标设备 */
    BMS_TEST_ERR_CONNECT = 4,   /* 找到了但连接失败 */
    BMS_TEST_ERR_GATT = 5,      /* 连上了但 GATT 发现/订阅失败 */
    BMS_TEST_ERR_NODATA = 6,    /* GATT 正常但没返回数据 */
    BMS_TEST_ERR_NOCONF = 7,    /* 未配置 MAC/名称过滤 */
    BMS_TEST_ERR_XSVC = 8,      /* 通道错配：通知与写不在同一服务（应答永远回不来） */
} bms_test_result_t;

/** 连接诊断数据（Web 诊断页 / 连接测试用） */
typedef struct {
    int      state;             /* bms_state_t */
    char     text[48];          /* 状态文本 */
    int      type;              /* bms_type_t */

    uint32_t scan_rounds;       /* 启动扫描轮数 */
    uint32_t adv_seen;          /* 目标广播命中次数 */
    int32_t  adv_rssi;          /* 最近一次命中的信号强度 */
    uint32_t conn_ok;           /* BLE 连接成功次数 */
    uint32_t conn_fail;         /* BLE 连接失败次数 */
    int      last_conn_status;  /* 最近一次连接失败状态 */
    uint32_t disc_count;        /* 断开次数 */
    int      last_disc_reason;  /* 最近一次断开原因 */
    uint8_t  disc_local;        /* 1 = 最近一次断开由本机主动发起（534） */
    uint8_t  param_req;         /* 对端请求修改连接参数的次数 */
    uint16_t conn_itvl;         /* 实际生效的连接间隔（1.25ms 单位，0=未知） */
    uint16_t conn_supv;         /* 实际生效的监督超时（10ms 单位，0=未知） */
    uint16_t conn_latency;      /* 实际生效的从机延迟（连接事件数） */
    int8_t   reset_reason;      /* 当前启动的 esp_reset_reason（用于排除 brownout） */
    int8_t   tx_power_level;    /* 当前 BLE 发射功率档位，-1=未知 */
    uint32_t notify_rx;         /* 收到通知条数 */
    uint32_t reports;           /* 成功解析上报次数 */
    uint32_t write_fail;        /* 写失败次数 */
    uint32_t ntf_head_ok;       /* 通知里帧头(如 55 AA EB 90)命中的条数 */
    uint32_t ntf_at_echo;       /* 通知里 "AT..." 文本回显条数（命令没进主控的信号） */
    uint32_t crc_fail;          /* 组帧后 CRC 校验失败次数（帧长/协议版本不对的信号） */
    uint32_t jk04_frames;       /* 按 JK04（老版本 JK，浮点单体电压）解析成功的帧数 */
    char     frame_tail[205];   /* 最近一帧尾部 198..299 的 hex，用于挖未知字段 */
    uint32_t age_ms;            /* 距最近一次有效数据 (ms)，0xFFFFFFFF=无数据 */

    /* 遥测**刷新率**取证（2026-09-28 v2.15，只测量、不改任何行为）。
     * 起因：现场问"能不能毫秒级刷新"。答案取决于板子自己推 0x02 帧的节拍 ——
     * 我们发命令去催是可以更快的，但实测极空每收一条 BLE 命令就蜂鸣一声，
     * 所以"刷新率"和"零蜂鸣"是同一枚硬币的两面，必须先量出来再决定往哪边折。
     * 统计窗口 = 5s（JK_RATE_WINDOW_MS），窗口结束时由协议层写进来。 */
    uint16_t telem_fps_x100;    /* 窗口内遥测帧率 ×100（单位 0.01 帧/秒；320 = 3.20 f/s） */
    uint16_t telem_avg_ms;      /* 相邻两帧平均间隔 ms */
    uint16_t telem_min_ms;      /* 最短间隔 ms（突发有多快） */
    uint16_t telem_max_ms;      /* 最长间隔 ms（卡顿/丢帧看这里） */
    uint16_t ntf_rate_x10;      /* 同窗口通知速率 ×10（条/秒；116 = 11.6 条/秒） */
    uint32_t frame_kind[4];     /* CRC 通过的 300B 帧按类型计数：[0]=0x01 设置 [1]=0x02 遥测
                                 * [2]=0x03 设备信息 [3]=其它。
                                 * 与 reports 一比就知道"板子推得多但没用在显示上"是不是这个原因。 */

    /* 最近一次 GATT 发现结果 */
    uint16_t svc_start, svc_end;
    uint16_t notify_handle, write_handle, cccd_handle;
    uint8_t  notify_props, write_props;
    uint8_t  ntf_equals_wr;     /* 1 = 读写同一句柄（老模块） */

    /* 连接测试 */
    int      test_result;       /* bms_test_result_t */
    int      test_step;         /* 1 扫描 2 连接 3 GATT 4 等数据 5 结束 */
    uint32_t test_notify;       /* 测试期间收到的通知条数 */
    uint32_t test_frames;       /* 测试期间解析成功帧数 */
    int8_t   test_type_used;    /* 测试最终使用的协议类型（-1=未确定） */
    uint8_t  svc_uuid_count;    /* 设备实际 GATT 服务数（16-bit UUID） */
    uint16_t svc_uuids[8];      /* 设备 GATT 服务列表 */
    uint8_t  chr_uuid_count;    /* 设备特征数（≤8，通用回退扫描时填充） */
    uint16_t chr_uuids[8];      /* 特征 UUID 列表 */
    uint8_t  chr_props[8];      /* 特征属性（位：2 读 4 写无响应 8 写 16 通知） */
    uint16_t notify_chr_uuid;   /* 实际选中的通知特征 UUID */
    uint16_t write_chr_uuid;    /* 实际选中的写特征 UUID */

    /* 通知通道自动探测（订阅多路，按收到的帧头锁定真正在推数据的那一路） */
    uint8_t  ntf_cand_count;    /* 已订阅的通知候选数 */
    uint16_t ntf_cand_handles[6];  /* 候选句柄列表 */
    uint16_t ntf_cand_uuids[6];    /* 候选特征 UUID */
    uint8_t  ntf_cand_props[6];    /* 候选真实属性（位：2 读 4 写无响应 8 写 16 通知） */
    uint8_t  ntf_probe_done;    /* 1 = 探测已完成（锁定或判定失败） */
    uint8_t  ntf_probe_ok;      /* 1 = 成功锁定数据通道 */
    uint16_t ntf_data_handle;    /* 锁定到的数据通道句柄 */
    uint16_t ntf_data_uuid;      /* 锁定到的数据通道特征 UUID */
    uint8_t  ntf_raw_len;        /* 最近一条通知长度（前 16 字节见下） */
    uint16_t ntf_raw_handle;     /* 最近一条通知的来源句柄 */
    uint8_t  ntf_raw[16];        /* 最近一条通知的前 16 字节 */
    uint32_t ntf_hits[6];        /* 各候选收到的通知条数（配合帧头判定） */

    /* 通道选择的"决策足迹"——用于诊断"为什么锁到了某个通道"。
     * 起因：朋友的极空板子 0xFFE1 声明了 NOTIFY 却没挂 CCCD，
     * 固件跨服务兜底订到了 0xFF10 服务的 0xFF12，导致写 FFE1 有回应却没人收。
     * 单候选分支不做帧头校验就"锁定"，诊断还显示"已自动锁定"，属于假阳性。
     * 有了下面这几个字段就能一眼看出卡在哪一步。 */
    uint8_t  ntf_cccd_missing;   /* 有 NOTIFY 属性但找不到 CCCD 的特征数（本次发现里） */
    uint8_t  ntf_cross_svc;      /* 1 = 最终锁定/选中的通知通道与写通道**不在同一服务**（高危信号） */
    uint16_t ntf_cand_svc[6];    /* 各候选所属服务 UUID，用于判断是否跨服务 */
    uint16_t write_svc_uuid;     /* 写通道所属服务 UUID */
    uint8_t  ntf_generic_used;   /* 1 = profile 路径失败、走了通用回退扫描 */

    /* 测试启动时的配置快照：用于区分"没保存"与"根本没填" */
    uint8_t  cfg_mac_valid;      /* 1 = NVS 里有已保存的 MAC */
    uint8_t  cfg_name_len;       /* 已保存的名称过滤长度（0 = 空） */
} bms_diag_t;

/* ---------- BLE MAC 地址：字节序统一约定（踩坑后固化，勿再各写各的） ----------
 *
 * ⚠ 背景（2026-09-22）：朋友的极空板子在网页扫描列表里显示成 `AC:33:44:1E:D4:28`，
 *   而他参考的另一个项目显示 `28:D4:1E:44:33:AC` —— 两者**完全倒序**。
 *   后果：照着填 `28:D4:...` 后 `memcmp` 与 NimBLE 给的原始字节永不相等 → 死也搜不到；
 *   反而不填 MAC（走名称过滤）能连上。日志打印又是倒序的（对的），网页是正序的（错的），
 *   同一个固件里三种写法并存，非常难查。
 *
 * 统一约定（**全项目只允许用下面两个函数转换**）：
 *   - NimBLE 的 `addr.val[6]` 是**线上小端序**（先发最低字节）→ 内部就用它，不做任何翻转。
 *   - 字符串一律是**人类可读的大端/IEEE 显示序**（手机 App、路由器后台都是这个）。
 *   - `NVS 里存的也是字符串序`，保证「页面显示 == 手工填写 == 配置文件」三者一致。
 */
/** val[6]（小端）→ "AA:BB:CC:DD:EE:FF"（大端字符串，out 至少 18 字节） */
void bms_mac_to_str(const uint8_t val[6], char *out);
/** "AA:BB:CC:DD:EE:FF"（大端）→ val[6]（小端）；成功返回 true */
bool bms_mac_from_str(const char *str, uint8_t val[6]);

/** 拷贝诊断数据（线程安全近似：各字段为独立标量） */
void bms_comm_get_diag(bms_diag_t *out);

/** 发起一次连接测试（后台一次性执行，结果通过 bms_comm_get_diag 查询） */
esp_err_t bms_comm_test_start(void);

/* ---------- GATT 辅助（协议模块使用，阻塞式） ---------- */

/** 发现指定服务/特征 + CCCD 并订阅通知（JBD 等专用 profile 使用） */
esp_err_t bms_gatt_prepare_ex(uint16_t conn, uint16_t svc_uuid,
                              uint16_t chr_notify_uuid, uint16_t chr_write_uuid);

/** 发现 FFE0/FFE1 + CCCD 并订阅通知（JK/ANT 通用，连接建立后调用） */
esp_err_t bms_gatt_prepare(uint16_t conn);

/** 写特征值（自动选择 write / write-no-rsp） */
esp_err_t bms_gatt_write(uint16_t conn, const uint8_t *data, uint16_t len);

/** 当前连接句柄（BLE_HS_CONN_HANDLE_NONE 表示未连接） */
/** 本机 BLE 地址类型（扫描器等共用） */
uint8_t  bms_comm_own_addr_type(void);

uint16_t bms_gatt_notify_handle(void);
uint8_t  bms_gatt_notify_props(void);

/* ---------- 扫描器内部 ---------- */
struct ble_gap_disc_desc;
void bms_scanner_on_disc(const struct ble_gap_disc_desc *desc);

#ifdef __cplusplus
}
#endif
