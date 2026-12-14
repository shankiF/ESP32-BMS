/**
 * bms_comm — BLE 连接管理器
 *
 * 职责：NimBLE 初始化、扫描目标 BMS、连接、GATT 发现（阻塞式封装）、
 *       通知分发到协议解析模块、周期轮询、断线重连。
 *
 * 状态机：IDLE → SCANNING → CONNECTING → ONLINE → (超时/断开) → SCANNING
 */
#include "bms_comm.h"

#include <string.h>
#include <strings.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "esp_bt.h"
#include "esp_nimble_hci.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/ble_gatt.h"
#include "host/ble_gap.h"
#include "host/ble_att.h"
#include "host/util/util.h"
#include "esp_coexist.h"

static const char *TAG = "bms_comm";

#define MGR_TASK_STACK      6144
#define MGR_TASK_PRIO       5
#define GATT_TIMEOUT_MS     5000
#define SCAN_WINDOW_MS      3000        /* 单次扫描窗口（仅未配置 MAC 时使用） */
#define DATA_TIMEOUT_MS_DEF 20000       /* 数据中断判定阈值默认值（ms，可网页配） */
#define LINK_SILENCE_MS     60000       /* 链路静默：既无通知也无合法帧持续这么久才判死链自断 */

/* 连接参数夹取范围。
   ★ 监督超时依据（2026-09-28 反汇编取证订正，见 analysis/JK连不上对比分析.md）：
     v2.3 曾把 10s 改成 2.56s，理由是"对齐 NimBLE 默认/朋友固件，掉线早发现早重连"，
     结果造成回归（"连上没几秒就断"，v2.0~v2.2 用 10s 时没有），v2.4 已回退 10s。
     推理错在哪：监督超时**不决定**"对端主动断开"的检测速度。对端踢人时会发 LL_TERMINATE_IND，
       主机立刻收到 DISCONNECT 事件，跟 2.56s 还是 10s 完全无关。
       它只决定"链路静默多久判死"：RSSI≈-80dBm（只有 ~8dB 余量）的边际链路上，
       一阵 2.5s 的深衰落就足以判死；每次判死要重走 扫描→直连→通道探测(≥1.5s)。

     ★ 取证订正（重要）：此前记忆里"朋友可连固件全程不调 ble_gap_update_params()"是**错的**。
       反汇编 v1.1正式版.bin：0x4201CA62 处确实调用了 ble_gap_update_params，
       参数 itvl 30~45ms、**监督超时 4s（0x0190）**。
       也就是说参考固件用的是 4s，比我们更激进却从不报断连 ——
       反证"经常断联"的根因在**上行链路/写通道**（P0-1 发射功率、P0-2 只认 FFE1），
       不在监督超时。这里保留 10s 是因为：判死更晚 = 抗衰落更好，
       且链路真死了由 LINK_SILENCE_MS 状态机兜底，不需要靠缩短监督超时来加速。
       不要再改到 4s 以下（v2.3 的 2.56s 已经实测踩过一次）。
   NimBLE 校验式 supervision_timeout > (1+latency)*itvl_max/4（10ms 单位）：
     itvl_max=0x28(50ms) 时下限仅需 >= 11，10s 绰绰有余。 */
#define CONN_ITVL_MIN       0x0010      /* 20ms（0x10 × 1.25ms） */
#define CONN_ITVL_MAX       0x0028      /* 50ms（0x28 × 1.25ms，旧注释误写 40ms） */
#define CONN_SUPV_MIN       1000        /* 10s：v2.0~v2.2 实测值；v2.3 的 2.56s 会误杀边际链路 */
#define CONN_SUPV_MAX       1200        /* 12s：对端要求更长时截断，避免重连拖沓 */

/* 建链请求超时（ble_gap_connect 的 duration）。旧值 15000 = 用户实测"连接很慢"的主因之一：
   板子当时不可连（刚上电/被手机 App 占着/广播停了）时，这 15s 是**全额罚时**，
   罚完才回到扫描重来一轮。正常建链亚秒级完成，扫描路径的对端更是刚刚才见过广播包，
   6s 已经宽到没有理由拒绝。 */
#define CONN_TIMEOUT_MS     6000

/* DATA_GRACE_MS 已删除（2026-09-28 P0-3）：
   旧策略"解析不到数据帧 → 补发查询 + 5s 宽限 → 仍无则本机主动断开(534)"
   把**链路活性**和**解析成功**绑死了：上行发不出去（功率档位/写通道选错）时
   模块仍在推它的杂音，本机却每 25s 自断一次重连 —— 表现出来就是"经常断联"。
   参考固件在同样情况下选择继续挂着链路。现在只用 LINK_SILENCE_MS 判死链。 */
#define POLL_PERIOD_MS      500         /* 协议轮询周期（与原固件一致 ~500ms） */

/* BLE 串口服务 profile：
   - JK/ANT  : FFE0 服务 + 单通道 FFE1（读写同一个特征）
   - JBD     : FF00 服务 + FF01(notify) / FF02(write)，部分板子用 FFE0/FFE1 */
#define BMS_SVC_UUID16      0xFFE0
#define BMS_CHR_UUID16      0xFFE1
#define JBD_SVC_UUID16      0xFF00
#define JBD_CHR_NTF_UUID16  0xFF01
#define JBD_CHR_WR_UUID16   0xFF02
#define CCC_DESC_UUID16     0x2902

/** GATT profile：服务 + 通知特征 + 写特征（notify==write 时为单通道） */
typedef struct {
    uint16_t svc;
    uint16_t chr_notify;
    uint16_t chr_write;
} gatt_profile_t;

/* ------------------------------------------------------------------ */
/* 共享数据                                                            */
/* ------------------------------------------------------------------ */

static bms_data_t   s_data;
static SemaphoreHandle_t s_data_mtx;
static SemaphoreHandle_t s_data_sem;    /* 新数据到达信号（界面任务等待） */
static bms_state_t  s_state = BMS_STATE_IDLE;
static char         s_state_text[48] = "未配置";
static bms_diag_t   s_diag;                 /* 连接诊断计数 */
static bool         s_test_req;             /* 连接测试请求 */

/* 链路活性计时（P0-3：与"解析成功"彻底解耦，单位 esp_timer ms）
     s_last_ntf_ms   —— 最近一条 BLE 通知到达（任何通道，内容是否合法都算）
                        = "模块还在说话"，链路层肯定活着
     s_last_frame_ms —— 最近一条**校验和通过**的协议帧（由各协议层调 bms_comm_rx_activity 上报）
                        = "主控确实在按本协议应答"
   只有两者都超过 LINK_SILENCE_MS 才认为链路死了、由管理任务主动断开；
   "收得到字节但解析不出"属于协议/通道问题，重连也修不好，只报告不踢链。
   旧做法（拿 bms_comm_report 的成功解析当活性）在这两种情况下都会自断：
     ① 上行发不出去（发射功率档位错、写到管理通道）；② JK04 等未知布局解析失败。 */
static volatile uint32_t s_last_ntf_ms;
static volatile uint32_t s_last_frame_ms;

/** 协议层：校验和通过的帧到达时调用（不必等字段解析成功）。
    这是"链路真的在传本协议数据"的最强证据。 */
void bms_comm_rx_activity(void)
{
    s_last_frame_ms = (uint32_t)(esp_timer_get_time() / 1000);
}

static volatile bool s_run;             /* 管理任务运行标志 */
static TaskHandle_t  s_mgr_task;

static uint16_t     s_conn_handle = BLE_HS_CONN_HANDLE_NONE;
static bool         s_connected;
static SemaphoreHandle_t s_conn_sem;    /* connect/disconnect 同步 */

/* 本地设备地址类型（由 ble_hs_id_infer_auto 填充，扫描/连接时使用） */
static uint8_t s_own_addr_type = BLE_OWN_ADDR_PUBLIC;
static volatile bool s_disc_local;      /* 1 = 本机主动断开（terminate） */
static bool          s_attempt_direct;  /* 本次尝试是否为定向直连 */
static uint8_t       s_direct_fail;     /* 定向直连连续失败次数 */
static uint32_t      s_retry_ms = 300;  /* 重连退避（指数递增，上限 5s） */

/* ------------------------------------------------------------------ */
/* 阻塞式 GATT 辅助                                                    */
/* ------------------------------------------------------------------ */

/* JK 注意（2026-09-22 **反汇编**朋友可连固件后订正 —— 同一天早些时候
   "写通道是 0xFF12" 的结论是误读，此处以反汇编为准）：
   实测板 AC:33:44:1E:D4:28 的 FFE0 服务里有 **5 个** 特征：
     0xFFE1(通知/写/写无响应/读 props=0x1E)  0xFFE2(通知/写/写无响应 0x1C)
     0xFFE3(写 0x08)                         0xFF11(写无响应 0x04)
     0xFF12(通知/写无响应 0x14)
   朋友固件（ESP32-C3 RISC-V，JK 相关代码 @0x4201C000~0x4201D600）反汇编事实：
     · chr 回调 @0x4201C4F2 只做 **UUID == 0xFFE1** 的严格比较；
       `props&0x0C → 写句柄`（@0x4201C590）、`props&0x10 → 通知句柄`（@0x4201C5AE）。
     · 整段镜像里 **没有任何 FF11 / FF12 / FFE2 的 UUID 比较**。
     → JK 的真实通道就是 **FFE1 单通道读写**。
     → 0xFF10 服务下的 FF11/FF12 是**模块管理通道**（会自推 `fc aa 06` 杂音），
       写进去 WNR 静默成功但 BMS 收不到 0x96 → 解析 0 帧。
     · dsc 回调 @0x4201C422 找 CCCD；**ENOENT（没有 CCCD）时 @0x4201C5C2 不放弃**，
       而是把 CCCD **盲写到 N+1** 并照样订阅 —— 这类模块推通知根本不校验 CCCD。
   仍然保留的通用做法：**收集服务内全部可写/可通知特征**（诊断页要显示布局、
   也用于 FFE1 缺失时的通用回退扫描），但 JK 的**挑选/订阅/写**三处都只认 0xFFE1。 */
#define MAX_CHR_CAND   8           /* 服务内特征候选上限（实测最多 5 个） */

/* 写/通知通道优先级表（★ 上表结论的代码化，改这里等于改全局行为）
   - JK  **只允许 0xFFE1**（2026-09-28 收紧）：
       写：FFE1 带 WRITE 位 → write-with-response 能拿到真实 rc；
           0xFF11/0xFF12 只有 WRITE_NO_RSP，写进去永远"成功"、是静默黑洞。
       通知：FFE1；0xFF12 是模块管理通道自推 `fc aa 06` 的杂音源。
     旧表把 FFE2/FFE3/FF11/FF12 也列为候选/兜底，后果：
       ① 探测期把 0x96 轮换写进管理通道 → 模块回 `AT\r\n` 回显；
       ② 多路订阅 → 杂音混进同一条接收流污染组帧（半帧溢出直接丢弃整缓冲）。
       朋友的可连固件里**根本没有任何 FF11/FF12/FFE2 的 UUID 比较**（见上表反汇编）。
   - JBD 写：0xFF02 第一（协议规定的命令入口），FFE1 次之（沿用 FFE0 的板子）。 */
static const uint16_t JK_WR_PREF[]           = { 0xFFE1 };
static const uint16_t JK_NT_PREF[]           = { 0xFFE1 };
static const uint16_t WR_PREF_JBD[]          = { 0xFF02, 0xFFE1, 0xFF12 };
#define JK_WR_PREF_N   (sizeof(JK_WR_PREF) / sizeof(JK_WR_PREF[0]))
#define JK_NT_PREF_N   (sizeof(JK_NT_PREF) / sizeof(JK_NT_PREF[0]))
#define WR_PREF_JBD_N  (sizeof(WR_PREF_JBD) / sizeof(WR_PREF_JBD[0]))

static SemaphoreHandle_t s_gatt_sem;
static int               s_gatt_rc;
static gatt_profile_t    s_prof;        /* 当前发现使用的 profile */
static struct {
    uint16_t uuid;
    uint16_t handle;
    uint8_t  props;
} s_cand_ntf[MAX_CHR_CAND], s_cand_wr[MAX_CHR_CAND];
static uint8_t           s_n_ntf, s_n_wr;
static struct {
    uint16_t svc_start;
    uint16_t svc_end;
    uint16_t notify_handle;
    uint16_t write_handle;
    uint16_t notify_uuid;   /* 实际选中的通知特征 UUID（可能 != profile） */
    uint16_t write_uuid;    /* 实际选中的写特征 UUID（可能 != profile） */
    uint16_t cccd_handle;
    uint8_t  notify_props;
    uint8_t  write_props;
    bool     svc_found;
} s_disc;

/* 通知通道候选：通用回退时把所有"可通知且挂了 CCCD"的特征都订阅，
   再由 gatt_probe_data_channel() 按实际收到的帧头锁定真正的数据通道。 */
#define NTF_CAND_MAX  6
typedef struct {
    uint16_t handle;
    uint16_t uuid;
    uint16_t cccd;
    uint16_t svc_uuid;  /* 所属服务 UUID —— 用于识别"写/通知不在同一服务"这种高危错配 */
    uint8_t  props;     /* 该特征的真实属性：写通道可能就复用它，不能丢 WRITE 位 */
} ntf_cand_t;
static ntf_cand_t s_ntf_cand[NTF_CAND_MAX];
static uint8_t    s_ntf_cand_n;

/* 数据通道探测状态（在 NOTIFY_RX 回调里只看不改，任务上下文里判定） */
static volatile uint16_t s_data_handle;      /* 已锁定的数据通道句柄（0=未锁定） */
static volatile uint16_t s_data_uuid;        /* 已锁定的数据通道特征 UUID */
static volatile uint32_t s_ntf_hits[NTF_CAND_MAX];  /* 各候选收到的通知条数 */
static volatile uint16_t s_valid_ntf_handle;        /* 最近一条"像本协议数据"的通知来源句柄
                                                      （粘住不清零，避免被管理通道杂音覆盖） */
static volatile bool     s_wr_prefer_rsp;           /* true = 写命令优先用 WRITE（带回执），见 bms_gatt_write() */

/* 前向声明 */
static bool gatt_wait(void);

static int disc_svc_cb(uint16_t conn_handle, const struct ble_gatt_error *error,
                       const struct ble_gatt_svc *service, void *arg)
{
    if (error->status == 0 && service) {
        s_disc.svc_start = service->start_handle;
        s_disc.svc_end   = service->end_handle;
        s_disc.svc_found = true;
    } else if (error->status == BLE_HS_EDONE) {
        s_gatt_rc = s_disc.svc_found ? 0 : BLE_HS_ENOENT;
        xSemaphoreGive(s_gatt_sem);
    } else if (error->status != 0) {
        /* 对端返回错误（如非法句柄）：立即结束等待，避免空等 5s 超时 */
        ESP_LOGE(TAG, "svc disc err %d", error->status);
        s_gatt_rc = error->status;
        xSemaphoreGive(s_gatt_sem);
    }
    return 0;
}

static int disc_chr_cb(uint16_t conn_handle, const struct ble_gatt_error *error,
                       const struct ble_gatt_chr *chr, void *arg)
{
    if (error->status == 0 && chr) {
        /* 收集**服务内全部**特征（不再按 UUID 过滤）——
           本板写通道 0xFF12、通知通道 0xFFE1 是不同 UUID，按 UUID 过滤必然漏掉写通道。 */
        uint16_t u = ble_uuid_u16(&chr->uuid.u);
        uint8_t  p = chr->properties;
        if (p & BLE_GATT_CHR_PROP_NOTIFY) {
            if (s_n_ntf < MAX_CHR_CAND) {
                s_cand_ntf[s_n_ntf].uuid   = u;
                s_cand_ntf[s_n_ntf].handle = chr->val_handle;
                s_cand_ntf[s_n_ntf].props  = p;
                s_n_ntf++;
            }
        }
        if (p & (BLE_GATT_CHR_PROP_WRITE | BLE_GATT_CHR_PROP_WRITE_NO_RSP)) {
            if (s_n_wr < MAX_CHR_CAND) {
                s_cand_wr[s_n_wr].uuid   = u;
                s_cand_wr[s_n_wr].handle = chr->val_handle;
                s_cand_wr[s_n_wr].props  = p;
                s_n_wr++;
            }
        }
    } else if (error->status == BLE_HS_EDONE) {
        /* 挑选写/通知通道：先按 profile 指定 UUID，再按 JK 优先级表，最后任意可写/可通知。
           核心规则（★ 2026-09-22 反汇编朋友可连固件订正，见文件头部注释）：
             - 写  ：只认 0xFFE1（朋友固件只用 FFE1 读写）；0xFF11/0xFF12 已从表里删掉，
                     它们是模块管理通道，写进去 = 命令进黑洞 + AT 回显污染组帧
             - 通知：同样只认 0xFFE1
             - **写 UUID 与通知 UUID 允许不同**（关键！旧代码强制相同 → 多特征板必挂）
           优先级表在文件作用域定义（JK_WR_PREF / JK_NT_PREF），
           gatt_probe_data_channel() 的写通道候选也复用同一份，避免两处走偏。 */
        /* ---- 写通道 ---- */
        s_disc.write_handle = 0;
        /* 1) profile 指定的写 UUID（JBD FF02 / 老板 FFE1） */
        for (uint8_t i = 0; i < s_n_wr && !s_disc.write_handle; i++) {
            if (s_cand_wr[i].uuid == s_prof.chr_write) {
                s_disc.write_handle = s_cand_wr[i].handle;
                s_disc.write_props  = s_cand_wr[i].props;
                s_disc.write_uuid   = s_cand_wr[i].uuid;
            }
        }
        /* 2) JK 优先级表（仅当 profile 未指定或未命中时） */
        if (!s_disc.write_handle && s_prof.svc == 0xFFE0) {
            for (uint8_t k = 0; k < sizeof(JK_WR_PREF) / sizeof(JK_WR_PREF[0]); k++) {
                for (uint8_t i = 0; i < s_n_wr; i++) {
                    if (s_cand_wr[i].uuid == JK_WR_PREF[k]) {
                        s_disc.write_handle = s_cand_wr[i].handle;
                        s_disc.write_props  = s_cand_wr[i].props;
                        s_disc.write_uuid   = s_cand_wr[i].uuid;
                        break;
                    }
                }
                if (s_disc.write_handle) break;
            }
        }
        /* 3) 任意可写特征兜底 */
        if (!s_disc.write_handle && s_n_wr) {
            s_disc.write_handle = s_cand_wr[0].handle;
            s_disc.write_props  = s_cand_wr[0].props;
            s_disc.write_uuid   = s_cand_wr[0].uuid;
        }

        /* ---- 通知通道 ---- */
        s_disc.notify_handle = 0;
        for (uint8_t i = 0; i < s_n_ntf && !s_disc.notify_handle; i++) {
            if (s_cand_ntf[i].uuid == s_prof.chr_notify) {
                s_disc.notify_handle = s_cand_ntf[i].handle;
                s_disc.notify_props  = s_cand_ntf[i].props;
                s_disc.notify_uuid   = s_cand_ntf[i].uuid;
            }
        }
        if (!s_disc.notify_handle && s_prof.svc == 0xFFE0) {
            for (uint8_t k = 0; k < sizeof(JK_NT_PREF) / sizeof(JK_NT_PREF[0]); k++) {
                for (uint8_t i = 0; i < s_n_ntf; i++) {
                    if (s_cand_ntf[i].uuid == JK_NT_PREF[k]) {
                        s_disc.notify_handle = s_cand_ntf[i].handle;
                        s_disc.notify_props  = s_cand_ntf[i].props;
                        s_disc.notify_uuid   = s_cand_ntf[i].uuid;
                        break;
                    }
                }
                if (s_disc.notify_handle) break;
            }
        }
        if (!s_disc.notify_handle && s_n_ntf) {
            s_disc.notify_handle = s_cand_ntf[0].handle;
            s_disc.notify_props  = s_cand_ntf[0].props;
            s_disc.notify_uuid   = s_cand_ntf[0].uuid;
        }

        /* 极端兜底：只有一边有候选时共用（老单通道板） */
        if (s_disc.notify_handle && !s_disc.write_handle) {
            s_disc.write_handle = s_disc.notify_handle;
            s_disc.write_props  = s_disc.notify_props;
            s_disc.write_uuid   = s_disc.notify_uuid;
        }
        if (s_disc.write_handle && !s_disc.notify_handle) {
            s_disc.notify_handle = s_disc.write_handle;
            s_disc.notify_props  = s_disc.write_props;
            s_disc.notify_uuid   = s_disc.write_uuid;
        }
        ESP_LOGI(TAG, "pick: W %04X h0x%02X(%02X) N %04X h0x%02X(%02X) (Wcand=%u Ncand=%u)",
                 s_disc.write_uuid, s_disc.write_handle, s_disc.write_props,
                 s_disc.notify_uuid, s_disc.notify_handle, s_disc.notify_props,
                 (unsigned)s_n_wr, (unsigned)s_n_ntf);

        /* 注意：这里是 NimBLE 主机任务的回调，绝不能在此发起新的 GATT 过程
           并阻塞等待（会把自己堵死 → 死锁/时序错乱）。
           CCCD 逐个候选的尝试放在 gatt_discover() 的任务上下文里完成。 */
        s_gatt_rc = s_disc.notify_handle && s_disc.write_handle ? 0 : BLE_HS_ENOENT;
        xSemaphoreGive(s_gatt_sem);
    } else if (error->status != 0) {
        ESP_LOGE(TAG, "chr disc err %d", error->status);
        s_gatt_rc = error->status;
        xSemaphoreGive(s_gatt_sem);
    }
    return 0;
}

/* ---------------- 通知候选订阅 / 数据通道自动探测 ---------------- */

/* gatt_done_cb 定义在本节之后：此处前向声明，供 gatt_subscribe_cccd 使用 */
static int gatt_done_cb(uint16_t conn_handle, const struct ble_gatt_error *error,
                        struct ble_gatt_attr *attr, void *arg);

static uint16_t s_cccd_tmp;      /* disc_dsc_tmp_cb 的输出 */

static int disc_dsc_tmp_cb(uint16_t conn_handle, const struct ble_gatt_error *error,
                           uint16_t chr_val_handle, const struct ble_gatt_dsc *dsc, void *arg)
{
    if (error->status == 0 && dsc) {
        /* 只认"归属该特征"的 CCCD：描述符句柄必须紧跟特征值句柄，
           否则会把同范围内其它特征的 CCCD 误当成本特征的（跨特征串扰）。 */
        if (ble_uuid_u16(&dsc->uuid.u) == CCC_DESC_UUID16 && !s_cccd_tmp) {
            if (dsc->handle > chr_val_handle && dsc->handle <= chr_val_handle + 2) {
                s_cccd_tmp = dsc->handle;
            }
        }
    } else if (error->status == BLE_HS_EDONE) {
        s_gatt_rc = s_cccd_tmp ? 0 : BLE_HS_ENOENT;
        xSemaphoreGive(s_gatt_sem);
    } else if (error->status != 0) {
        s_gatt_rc = error->status;
        xSemaphoreGive(s_gatt_sem);
    }
    return 0;
}

/** 查某个特征自己的 CCCD（严格归属判定），找到则通过 out 返回；不修改 s_disc */
static esp_err_t gatt_find_cccd_h(uint16_t conn, uint16_t val_handle, uint16_t svc_end,
                                  uint16_t *out)
{
    s_cccd_tmp = 0;
    uint16_t end = (uint16_t)(val_handle + 0x10);
    if (svc_end > val_handle && svc_end < end) end = svc_end;
    if (ble_gattc_disc_all_dscs(conn, val_handle, end, disc_dsc_tmp_cb, NULL) != 0) {
        return ESP_FAIL;
    }
    if (!gatt_wait() || s_gatt_rc != 0 || !s_cccd_tmp) return ESP_ERR_NOT_FOUND;
    if (out) *out = s_cccd_tmp;
    return ESP_OK;
}

/** 直接对指定 CCCD 写 0x0001（开启通知） */
static esp_err_t gatt_subscribe_cccd(uint16_t conn, uint16_t cccd_handle)
{
    uint8_t val[2] = {0x01, 0x00};
    if (ble_gattc_write_flat(conn, cccd_handle, val, sizeof(val),
                             gatt_done_cb, NULL) != 0) {
        return ESP_FAIL;
    }
    if (!gatt_wait() || s_gatt_rc != 0) return ESP_FAIL;
    return ESP_OK;
}

/** 把候选列表快照到诊断结构（网页可显示），并判定"写/通知是否跨服务" */
static void gatt_snapshot_candidates(void)
{
    uint8_t n = s_ntf_cand_n < 6 ? s_ntf_cand_n : 6;
    s_diag.ntf_cand_count = n;
    bool cross = false;
    for (uint8_t i = 0; i < n; i++) {
        s_diag.ntf_cand_handles[i] = s_ntf_cand[i].handle;
        s_diag.ntf_cand_uuids[i]   = s_ntf_cand[i].uuid;
        s_diag.ntf_cand_svc[i]     = s_ntf_cand[i].svc_uuid;
        s_diag.ntf_cand_props[i]   = s_ntf_cand[i].props;
        s_diag.ntf_hits[i]         = s_ntf_hits[i];
        /* 跨服务 = 通知通道与写通道不在同一个服务，且**不是同一个特征**
           （0xFFE1 与 0xFF12 同属 FFE0 → 不跨服务，属于正常的读写分离）。
           正常板子/读写分离板子都不会触发；只有真的订到别的服务才告警。 */
        if (s_diag.write_svc_uuid && s_ntf_cand[i].handle != s_disc.write_handle &&
            s_ntf_cand[i].svc_uuid != s_diag.write_svc_uuid) {
            cross = true;
        }
    }
    s_diag.ntf_cross_svc = cross ? 1 : 0;
    if (cross) {
        ESP_LOGW(TAG, "⚠ notify channel and write channel are in DIFFERENT services "
                      "(N%04X@svc%04X vs W svc%04X) — replies will never arrive",
                 s_diag.notify_chr_uuid, s_ntf_cand[0].svc_uuid, s_diag.write_svc_uuid);
    }
}

static bool frame_looks_like_data(int type, const uint8_t *d, uint16_t len);

/** CRC 失败计数（由各协议解析器回调）：帧头对上了但整帧校验不过，
    指向「帧长/协议版本不匹配」而不是链路问题。 */
void bms_comm_crc_fail(void) { s_diag.crc_fail++; }

/** 刷新率统计窗口结束时由协议层写入（只用于诊断显示，不参与任何链路/数据判定） */
void bms_comm_report_rate(uint16_t fps_x100, uint16_t avg_ms,
                          uint16_t min_ms, uint16_t max_ms, uint16_t ntf_rate_x10)
{
    s_diag.telem_fps_x100 = fps_x100;
    s_diag.telem_avg_ms   = avg_ms;
    s_diag.telem_min_ms   = min_ms;
    s_diag.telem_max_ms   = max_ms;
    s_diag.ntf_rate_x10   = ntf_rate_x10;
}

/** 按帧类型计数（0x01 设置 / 0x02 遥测 / 0x03 设备信息 / 其它） */
void bms_comm_count_frame_type(uint8_t type)
{
    uint8_t i = (type >= 1 && type <= 3) ? (uint8_t)(type - 1) : 3;
    s_diag.frame_kind[i]++;
}

/** 上报计数（协议层用它判断"这轮连接有没有进展"，不必自己维护时间戳） */
uint32_t bms_comm_report_count(void) { return s_diag.reports; }

/** 转储最近一帧的尾部（偏移 198..299）为 hex，供网页诊断用。
    单体电压区（6..197）是公开布局，未知字段都在尾部 —— JK04 的电流/SOC/
    温度没有公开偏移，只能拿真实帧去逐字节对照。 */
void bms_comm_frame_dump(const uint8_t *f, uint16_t len, bool jk04)
{
    if (jk04) s_diag.jk04_frames++;
    const uint16_t off = 198;
    uint16_t n = (len > off) ? (len - off) : 0;
    if (n > 100) n = 100;
    static const char hexd[] = "0123456789ABCDEF";
    uint16_t o = 0;
    for (uint16_t i = 0; i < n && o + 2 < sizeof(s_diag.frame_tail) - 1; i++) {
        s_diag.frame_tail[o++] = hexd[(f[off + i] >> 4) & 0x0F];
        s_diag.frame_tail[o++] = hexd[f[off + i] & 0x0F];
    }
    s_diag.frame_tail[o] = '\0';
}

/** 通知到达时调用（NOTIFY_RX 回调内，仅记录不做判定/阻塞）：
    统计各候选命中数，保存最近一条的 handle 与前 16 字节供网页显示，
    **并留下一条"粘住"的合法帧标记**给数据通道探测用。
    ⚠ 为什么需要粘住的标记：`ntf_raw` 只保留**最后一条**通知，而 0xFF10 管理通道
      会高频自推 `fc aa 06` 杂音把合法帧覆盖掉 —— 探测任务每 50ms 采样一次根本抢不过。 */
static void gatt_on_notify_hit(uint16_t attr_handle, const uint8_t *data, uint16_t len)
{
    /* 链路活性：只要有通知进来就算链路活着，**与内容是否可解析无关**（P0-3） */
    s_last_ntf_ms = (uint32_t)(esp_timer_get_time() / 1000);

    s_diag.ntf_raw_handle = attr_handle;
    uint8_t n = len < 16 ? (uint8_t)len : 16;
    s_diag.ntf_raw_len = (uint8_t)n;
    for (uint8_t i = 0; i < n; i++) s_diag.ntf_raw[i] = data[i];

    if (frame_looks_like_data(bms_comm_get_type(), data, len)) {
        s_valid_ntf_handle = attr_handle;      /* 粘住，由探测任务每轮清一次 */
        s_diag.ntf_head_ok++;
        /* 取证：帧头出现在**没被锁定**的句柄上 = 真正的数据通道可能另有其路
           （本板 FFE0 服务里实测有 2 个可通知特征，而 JK 只订 FFE1）。
           只打日志、不改行为：多路订阅会把两条流的半帧混进同一个组帧缓冲，
           那才是"帧头命中、CRC 全过、解析 0 帧"的经典成因。 */
        if (s_data_handle && attr_handle != s_data_handle) {
            static uint32_t s_foreign_hdr;
            if (++s_foreign_hdr <= 3 || s_foreign_hdr % 20 == 0) {
                ESP_LOGW(TAG, "data-frame header on UNLOCKED handle h0x%02X (#%u, locked h0x%02X)",
                         attr_handle, (unsigned)s_foreign_hdr, s_data_handle);
            }
        }
    }
    /* "AT\r\n"（0x41 0x54 0x0D 0x0A）是 BLE 串口桥模块的文本，不是 BMS 主控的帧。
       两种可能都能解释它：① 模块把我们的写当成 AT 命令收下了（没转发给主控）；
       ② 它本来就是模块的自推提示。实测最近一条（4 字节 `41 54 0d 0a`）来自**已锁定的
       句柄 0x0E**，所以两种解释都还没被排除。
       单独计数用来区分"链路/写通道问题"和"组帧/协议版本问题"，
       ⚠ 不要再凭它断言"命令一定没进主控"。 */
    if (len >= 4 && data[0] == 'A' && data[1] == 'T') {
        s_diag.ntf_at_echo++;
    }

    for (uint8_t i = 0; i < s_ntf_cand_n; i++) {
        if (s_ntf_cand[i].handle == attr_handle) {
            s_ntf_hits[i]++;
            break;
        }
    }
}

/** 在候选里按"帧头像本协议数据"锁定数据通道。
    判定依据是数据本身，不是服务/特征名 —— 所以对未知布局的板子也有效。 */
static bool frame_looks_like_data(int type, const uint8_t *d, uint16_t len)
{
    if (len < 2) return false;
    switch (type) {
    case BMS_TYPE_JBD:
        return d[0] == 0xDD && (d[1] == 0x03 || d[1] == 0x04);
    case BMS_TYPE_ANT:
        return d[0] == 0x7E && d[1] == 0xA1;
    default:   /* JK：55 AA EB 90，需 4 字节 */
        return len >= 4 && d[0] == 0x55 && d[1] == 0xAA && d[2] == 0xEB && d[3] == 0x90;
    }
}

static int gatt_done_cb(uint16_t conn_handle, const struct ble_gatt_error *error,
                        struct ble_gatt_attr *attr, void *arg)
{
    s_gatt_rc = error->status;
    xSemaphoreGive(s_gatt_sem);
    return 0;
}

static int mtu_cb(uint16_t conn_handle, const struct ble_gatt_error *error,
                  uint16_t mtu, void *arg)
{
    s_gatt_rc = error->status;
    xSemaphoreGive(s_gatt_sem);
    return 0;
}

/* 上一次等待是否超过时（那样就可能有一颗"迟到的 give"还留在信号量上） */
static volatile bool s_gatt_stale;

static bool gatt_wait(void)
{
    /* ⚠ 上一轮超时留下的那颗信号必须先排空：否则这一轮 xSemaphoreTake 会**立刻返回**，
       调用方拿着**上一个过程**的 s_gatt_rc / s_cccd_tmp 当本次结论（句柄/结果串味）。 */
    if (s_gatt_stale) {
        (void)xSemaphoreTake(s_gatt_sem, 0);
        s_gatt_stale = false;
    }
    if (xSemaphoreTake(s_gatt_sem, pdMS_TO_TICKS(GATT_TIMEOUT_MS)) == pdTRUE) return true;
    s_gatt_stale = true;
    s_gatt_rc = BLE_HS_ETIMEOUT;      /* 别让调用方读到上一次过程留下的 0 */
    return false;
}

/** 按指定 profile 发现服务 + 通知/写特征 + CCCD 并返回属性句柄（阻塞） */
static esp_err_t gatt_discover(uint16_t conn, const gatt_profile_t *prof)
{
    memset(&s_disc, 0, sizeof(s_disc));
    s_n_ntf = s_n_wr = 0;
    memset(s_cand_ntf, 0, sizeof(s_cand_ntf));
    memset(s_cand_wr, 0, sizeof(s_cand_wr));
    s_prof = *prof;

    /* v6: BLE_UUID16_INIT 展开为初始化器，须先声明变量再取地址 */
    ble_uuid16_t svc_uuid = BLE_UUID16_INIT(prof->svc);
    if (ble_gattc_disc_svc_by_uuid(conn, (const ble_uuid_t *)&svc_uuid,
                                   disc_svc_cb, NULL) != 0) {
        return ESP_FAIL;
    }
    if (!gatt_wait() || s_gatt_rc != 0) {
        ESP_LOGE(TAG, "No %04X svc", prof->svc);
        return ESP_ERR_NOT_FOUND;
    }
    ESP_LOGI(TAG, "SVC %02X-%02X", s_disc.svc_start, s_disc.svc_end);

    if (ble_gattc_disc_all_chrs(conn, s_disc.svc_start, s_disc.svc_end,
                                disc_chr_cb, NULL) != 0) {
        return ESP_FAIL;
    }
    if (!gatt_wait() || s_gatt_rc != 0) {
        ESP_LOGE(TAG, "No %04X/%04X char", prof->chr_notify, prof->chr_write);
        return ESP_ERR_NOT_FOUND;
    }

    /* CCCD（0x2902）：在任务上下文里对**选中的那个通知特征**订阅。
       2026-09-28 收紧：不再"把所有带 NOTIFY 的候选全订一遍"。
       多路订阅的坏处是实测出来的 —— 0xFF10 管理通道会自推 `fc aa 06`、
       模块还会回 `AT\r\n` 文本，这些字节和 JK 的 300 字节帧混进同一条接收流，
       组帧只能靠帧头重新同步，半帧溢出时整缓冲被丢弃 → 通知几百条、解析 0 帧。
       真通道由 UUID 表（JK=FFE1）决定；通用回退扫描（FFE1 缺失的板子）仍保留多路订阅+帧头探测。
       缺 CCCD 时保留朋友固件的做法：盲写 val_handle+1 并照样订阅。 */
    s_ntf_cand_n = 0;
    for (uint8_t i = 0; i < s_n_ntf; i++) {
        if (s_cand_ntf[i].handle != s_disc.notify_handle) continue;   /* 只订选中的 */
        if (!(s_cand_ntf[i].props & BLE_GATT_CHR_PROP_NOTIFY)) break;
        if (s_ntf_cand_n >= NTF_CAND_MAX) break;
        uint16_t cccd = 0;
        if (gatt_find_cccd_h(conn, s_cand_ntf[i].handle, s_disc.svc_end, &cccd) != ESP_OK) {
            /* ★ 朋友固件 @0x4201C5C2：ENOENT（特征没挂 CCCD）时**不放弃**，
               直接把 CCCD 盲写到 val_handle+1 并照样订阅。
               实测这类 JK 模块推通知**根本不校验 CCCD** —— "缺 CCCD"是红鲱鱼。 */
            cccd = (uint16_t)(s_cand_ntf[i].handle + 1);
            if (s_diag.ntf_cccd_missing < 255) s_diag.ntf_cccd_missing++;
            ESP_LOGW(TAG, "no CCCD under %04X h0x%02X -> blind sub 0x%02X (N+1)",
                     s_cand_ntf[i].uuid, s_cand_ntf[i].handle, cccd);
        }
        if (gatt_subscribe_cccd(conn, cccd) != ESP_OK) {
            /* 写失败也照样登记 —— 板子不校验 CCCD 也会推通知，
               是否真通由后面的帧头探测/上报计数说话，不要在这里静默跳过。 */
            ESP_LOGW(TAG, "subscribe %04X h0x%02X cccd 0x%02X failed (keep anyway)",
                     s_cand_ntf[i].uuid, s_cand_ntf[i].handle, cccd);
        }
        s_ntf_cand[s_ntf_cand_n].handle = s_cand_ntf[i].handle;
        s_ntf_cand[s_ntf_cand_n].uuid   = s_cand_ntf[i].uuid;
        s_ntf_cand[s_ntf_cand_n].cccd   = cccd;
        s_ntf_cand[s_ntf_cand_n].svc_uuid = prof->svc;
        s_ntf_cand[s_ntf_cand_n].props  = s_cand_ntf[i].props;
        s_ntf_cand_n++;
        ESP_LOGI(TAG, "subscribed N %04X h0x%02X cccd 0x%02X",
                 s_cand_ntf[i].uuid, s_cand_ntf[i].handle, cccd);
        break;
    }
    if (!s_ntf_cand_n) {
        ESP_LOGE(TAG, "No CCCD (candidates=%u)", (unsigned)s_n_ntf);
        return ESP_ERR_NOT_FOUND;
    }
    /* 保留已选中的 notify_handle / notify_props（绝不写死成 NOTIFY 位——
       写通道可能复用它，丢 WRITE 位会导致每次写失败）。 */
    s_disc.cccd_handle     = s_ntf_cand[0].cccd;
    s_diag.notify_chr_uuid = s_disc.notify_uuid;
    ESP_LOGI(TAG, "USE N %04X h0x%02X(%02X) W %04X h0x%02X(%02X) C 0x%02X cand=%u",
             s_disc.notify_uuid, s_disc.notify_handle, s_disc.notify_props,
             s_disc.write_uuid, s_disc.write_handle, s_disc.write_props,
             s_disc.cccd_handle, (unsigned)s_ntf_cand_n);

    /* 快照到诊断数据（Web 诊断页可读） */
    s_diag.svc_start = s_disc.svc_start;
    s_diag.svc_end = s_disc.svc_end;
    s_diag.notify_handle = s_disc.notify_handle;
    s_diag.write_handle = s_disc.write_handle;
    s_diag.cccd_handle = s_disc.cccd_handle;
    s_diag.notify_props = s_disc.notify_props;
    s_diag.write_props = s_disc.write_props;
    s_diag.write_chr_uuid = s_disc.write_uuid;
    s_diag.write_svc_uuid = prof->svc;
    s_diag.ntf_equals_wr = (s_disc.notify_handle == s_disc.write_handle) ? 1 : 0;
    gatt_snapshot_candidates();
    return ESP_OK;
}

/** 枚举设备的全部 16-bit GATT 服务（诊断用：判断设备实际类型与布局） */
#define SVC_LIST_MAX 8
typedef struct {
    uint16_t uuid;
    uint16_t start;
    uint16_t end;
} svc_info_t;
static svc_info_t s_svc_list[SVC_LIST_MAX];
static uint8_t    s_svc_list_n;

static int disc_all_svc_cb(uint16_t conn_handle, const struct ble_gatt_error *error,
                           const struct ble_gatt_svc *service, void *arg)
{
    if (error->status == 0 && service) {
        if (service->uuid.u.type == BLE_UUID_TYPE_16 && s_svc_list_n < SVC_LIST_MAX) {
            s_svc_list[s_svc_list_n].uuid  = ble_uuid_u16(&service->uuid.u);
            s_svc_list[s_svc_list_n].start = service->start_handle;
            s_svc_list[s_svc_list_n].end   = service->end_handle;
            s_svc_list_n++;
        }
    } else if (error->status == BLE_HS_EDONE) {
        s_gatt_rc = 0;
        xSemaphoreGive(s_gatt_sem);
    } else {
        /* ★ 真错误也必须 give：以前只有 EDONE 分支唤醒，一旦对端返回错误，
           gatt_wait() 会白等满 5s 才返回，而且那颗**迟到的 give** 会污染下一个 GATT 过程
           （对照 disc_svc_cb 就是有错误分支的）。 */
        ESP_LOGE(TAG, "svc list err %d", error->status);
        s_gatt_rc = error->status;
        xSemaphoreGive(s_gatt_sem);
    }
    return 0;
}

static esp_err_t gatt_enumerate_services(uint16_t conn)
{
    s_svc_list_n = 0;
    memset(s_svc_list, 0, sizeof(s_svc_list));
    if (ble_gattc_disc_all_svcs(conn, disc_all_svc_cb, NULL) != 0) return ESP_FAIL;
    gatt_wait();

    s_diag.svc_uuid_count = s_svc_list_n;
    for (uint8_t i = 0; i < s_svc_list_n; i++) {
        s_diag.svc_uuids[i] = s_svc_list[i].uuid;
    }
    ESP_LOGI(TAG, "SVC LIST: %u services", s_svc_list_n);
    for (uint8_t i = 0; i < s_svc_list_n; i++) {
        ESP_LOGI(TAG, "  svc %04X [%02X-%02X]",
                 s_svc_list[i].uuid, s_svc_list[i].start, s_svc_list[i].end);
    }
    return s_svc_list_n ? ESP_OK : ESP_ERR_NOT_FOUND;
}

static void gatt_list_services(uint16_t conn)
{
    gatt_enumerate_services(conn);
}

/* ---------- 回退通道发现：枚举全部特征，按"可通知/可写"属性挑选 ---------- */

#define CHR_LIST_MAX 16
typedef struct {
    uint16_t svc_uuid;
    uint16_t chr_uuid;
    uint16_t handle;
    uint16_t svc_end;
    uint8_t  props;
} chr_info_t;
static chr_info_t s_chr_list[CHR_LIST_MAX];
static uint8_t    s_chr_n;
static uint16_t   s_cur_svc_uuid, s_cur_svc_end;

static int disc_all_chr_cb(uint16_t conn_handle, const struct ble_gatt_error *error,
                           const struct ble_gatt_chr *chr, void *arg)
{
    if (error->status == 0 && chr) {
        if (s_chr_n < CHR_LIST_MAX) {
            s_chr_list[s_chr_n].svc_uuid = s_cur_svc_uuid;
            s_chr_list[s_chr_n].svc_end  = s_cur_svc_end;
            s_chr_list[s_chr_n].chr_uuid = ble_uuid_u16(&chr->uuid.u);
            s_chr_list[s_chr_n].handle   = chr->val_handle;
            s_chr_list[s_chr_n].props    = chr->properties;
            s_chr_n++;
        }
    } else if (error->status == BLE_HS_EDONE) {
        s_gatt_rc = 0;
        xSemaphoreGive(s_gatt_sem);
    } else {
        /* 同 disc_all_svc_cb：错误也必须唤醒，别让 gatt_wait 白等 5s + 污染下一个过程 */
        ESP_LOGE(TAG, "chr list err %d", error->status);
        s_gatt_rc = error->status;
        xSemaphoreGive(s_gatt_sem);
    }
    return 0;
}

/**
 * 通用回退发现：当按已知 UUID（FFE0/FFE1、FF00/FF01-02）找不到通道时，
 * 枚举设备全部服务与特征，按属性自动挑"通知通道"和"写通道"。
 * 这样可以兼容 JK 老模块多出的 FFE2(只写)、不同句柄布局、或其它串口服��变体。
 */
static esp_err_t gatt_discover_generic(uint16_t conn)
{
    if (gatt_enumerate_services(conn) != ESP_OK) return ESP_ERR_NOT_FOUND;

    s_chr_n = 0;
    memset(s_chr_list, 0, sizeof(s_chr_list));
    for (uint8_t i = 0; i < s_svc_list_n; i++) {
        if (s_svc_list[i].uuid == 0x1800 || s_svc_list[i].uuid == 0x1801) continue;
        s_cur_svc_uuid = s_svc_list[i].uuid;
        s_cur_svc_end  = s_svc_list[i].end;
        if (ble_gattc_disc_all_chrs(conn, s_svc_list[i].start, s_svc_list[i].end,
                                    disc_all_chr_cb, NULL) == 0) {
            gatt_wait();
        }
    }

    /* 快照特征列表到诊断数据（Web 可显示） */
    uint8_t n = s_chr_n < 8 ? s_chr_n : 8;
    s_diag.chr_uuid_count = n;
    for (uint8_t i = 0; i < n; i++) {
        s_diag.chr_uuids[i] = s_chr_list[i].chr_uuid;
        s_diag.chr_props[i] = s_chr_list[i].props;
    }
    for (uint8_t i = 0; i < s_chr_n; i++) {
        ESP_LOGI(TAG, "  chr svc %04X uuid %04X h%02X props %02X",
                 s_chr_list[i].svc_uuid, s_chr_list[i].chr_uuid,
                 s_chr_list[i].handle, s_chr_list[i].props);
    }

    /* 写通道：按协议优先级挑。
       JK  **0xFFE1 第一**（★ 朋友可连固件反汇编结论：JK 只有 FFE1 是数据通道，
           0xFF10 服务下的 0xFF11/0xFF12 是模块管理通道，写进去静默吞掉命令）。
       JBD 0xFF02 第一（协议规定的命令入口）。 */
    int wr = -1;
    const uint16_t *pref = (bms_comm_get_type() == BMS_TYPE_JBD) ? WR_PREF_JBD : JK_WR_PREF;
    const int pref_n = (bms_comm_get_type() == BMS_TYPE_JBD) ? (int)WR_PREF_JBD_N
                                                             : (int)JK_WR_PREF_N;
    for (int k = 0; k < pref_n && wr < 0; k++) {
        for (uint8_t i = 0; i < s_chr_n; i++) {
            if (s_chr_list[i].chr_uuid == pref[k] &&
                (s_chr_list[i].props & (BLE_GATT_CHR_PROP_WRITE | BLE_GATT_CHR_PROP_WRITE_NO_RSP))) {
                wr = (int)i; break;
            }
        }
    }
    if (wr < 0) {
        for (uint8_t i = 0; i < s_chr_n; i++)
            if (s_chr_list[i].props & (BLE_GATT_CHR_PROP_WRITE | BLE_GATT_CHR_PROP_WRITE_NO_RSP)) {
                wr = (int)i; break;
            }
    }
    if (wr < 0) {
        ESP_LOGE(TAG, "generic scan: no write char");
        return ESP_ERR_NOT_FOUND;
    }

    /* 通知通道：不预先判定"哪个是对的"，而是把所有带 NOTIFY 的特征全部订阅
       （**不要求它真的挂了 CCCD** —— 缺 CCCD 时盲写 N+1；按 与写通道同服务 → 其余 的
       顺序）。
       订阅到哪个真正在推数据，由 gatt_probe_data_channel() 用帧头自动锁定。
       这样既兼容 FFE1 无 CCCD 的板子，也不会因为猜错特征而"订阅成功却收不到数据"。 */
    memset(&s_disc, 0, sizeof(s_disc));
    s_ntf_cand_n = 0;
    for (int pass = 0; pass < 2; pass++) {
        for (uint8_t i = 0; i < s_chr_n; i++) {
            if (!(s_chr_list[i].props & BLE_GATT_CHR_PROP_NOTIFY)) continue;
            /* 分轮：0 = 与写通道同服务；1 = 跨服务（最后兜底，避免跳到 0xFF10 之类无关服务） */
            bool same_svc = (s_chr_list[i].svc_uuid == s_chr_list[wr].svc_uuid);
            if (pass == 0 && !same_svc) continue;
            if (pass == 1 && same_svc) continue;
            if (s_ntf_cand_n >= NTF_CAND_MAX) break;

            uint16_t cccd = 0;
            if (gatt_find_cccd_h(conn, s_chr_list[i].handle, s_chr_list[i].svc_end, &cccd) != ESP_OK) {
                /* 与 profile 路径同款处理：没有 CCCD 就**盲写 N+1 并照样订阅**
                   （朋友固件 @0x4201C5C2 的行为）。缺 CCCD ≠ 收不到通知。 */
                cccd = (uint16_t)(s_chr_list[i].handle + 1);
                if (s_diag.ntf_cccd_missing < 255) s_diag.ntf_cccd_missing++;
                ESP_LOGW(TAG, "no CCCD under %04X h0x%02X -> blind sub 0x%02X (N+1)",
                         s_chr_list[i].chr_uuid, s_chr_list[i].handle, cccd);
            }
            if (gatt_subscribe_cccd(conn, cccd) != ESP_OK) {
                /* 写失败也保留候选（板子不校验 CCCD 照样推），真通道由帧头探测定夺 */
                ESP_LOGW(TAG, "subscribe %04X h0x%02X cccd 0x%02X failed (keep anyway)",
                         s_chr_list[i].chr_uuid, s_chr_list[i].handle, cccd);
            }
            /* ★ handle 必须一起填：下游全部按句柄比对
               （通知来源归属 s_ntf_hits[]、帧头探测锁定、solo 捷径、退订其余候选、
               s_disc.notify_handle）。漏了这一项 → 候选句柄恒 0 →
               通用回退路径"订阅成功却一条数据都收不到"，solo 也失效（连接期多发命令=多声蜂鸣）。
               对照 profile 路径 :636 是有 .handle 的。 */
            s_ntf_cand[s_ntf_cand_n].handle    = s_chr_list[i].handle;
            s_ntf_cand[s_ntf_cand_n].uuid   = s_chr_list[i].chr_uuid;
            s_ntf_cand[s_ntf_cand_n].cccd   = cccd;
            s_ntf_cand[s_ntf_cand_n].svc_uuid = s_chr_list[i].svc_uuid;
            s_ntf_cand[s_ntf_cand_n].props  = s_chr_list[i].props;
            s_ntf_cand_n++;
            ESP_LOGI(TAG, "subscribed N %04X h0x%02X cccd 0x%02X (pass %d)",
                     s_chr_list[i].chr_uuid, s_chr_list[i].handle, cccd, pass);
        }
        if (s_ntf_cand_n) break;      /* 本轮有候选就够了，不再放宽 */
    }
    if (!s_ntf_cand_n) {
        ESP_LOGE(TAG, "generic scan: no notify char with CCCD");
        return ESP_ERR_NOT_FOUND;
    }
    /* 从候选里挑"通知通道"：优先与写通道同服务下、UUID 最像 FFE1 的那个；
       真正的通道仍由后续帧头探测决定（这里只是给个更靠谱的初值）。 */
    int nt = 0;
    for (uint8_t i = 0; i < s_ntf_cand_n; i++) {
        if (s_ntf_cand[i].uuid == 0xFFE1) { nt = (int)i; break; }
    }
    s_disc.notify_handle   = s_ntf_cand[nt].handle;
    s_disc.notify_props    = s_ntf_cand[nt].props;   /* 带真实属性，勿写死 NOTIFY */
    s_disc.notify_uuid     = s_ntf_cand[nt].uuid;
    s_disc.cccd_handle     = s_ntf_cand[nt].cccd;
    s_disc.write_handle    = s_chr_list[wr].handle;
    s_disc.write_props     = s_chr_list[wr].props;
    s_disc.write_uuid      = s_chr_list[wr].chr_uuid;
    s_diag.notify_chr_uuid = s_disc.notify_uuid;
    s_diag.write_chr_uuid  = s_disc.write_uuid;
    s_diag.write_svc_uuid  = s_chr_list[wr].svc_uuid;
    s_diag.ntf_generic_used = 1;
    ESP_LOGW(TAG, "GENERIC: W %04X h0x%02X(%02X) N %04X h0x%02X(%02X) cand=%u",
             s_disc.write_uuid, s_disc.write_handle, s_disc.write_props,
             s_disc.notify_uuid, s_disc.notify_handle, s_disc.notify_props,
             (unsigned)s_ntf_cand_n);
    s_diag.notify_handle = s_disc.notify_handle;
    s_diag.write_handle  = s_disc.write_handle;
    s_diag.notify_props  = s_disc.notify_props;
    s_diag.write_props   = s_disc.write_props;
    s_diag.ntf_equals_wr = (s_disc.notify_handle == s_disc.write_handle) ? 1 : 0;
    /* 快照候选列表到诊断，便于网页显示 */
    gatt_snapshot_candidates();
    return ESP_OK;
}

/** 交换 MTU（尽力而为） */
static void gatt_exchange_mtu(uint16_t conn)
{
    if (ble_gattc_exchange_mtu(conn, mtu_cb, NULL) == 0) {
        gatt_wait();
    }
}

/* ---- 协议模块可调用接口 ---- */

/** 本机 BLE 地址类型（扫描器等共用） */
uint8_t bms_comm_own_addr_type(void) { return s_own_addr_type; }

uint16_t bms_gatt_notify_handle(void)  { return s_disc.notify_handle; }
uint8_t  bms_gatt_notify_props(void)   { return s_disc.notify_props; }

/** 前向声明：探测期间需要发查询 */
static void proto_poll_now(void);

/** 把写通道切到指定句柄（带出真实属性并同步诊断）。
    单通道板（写句柄 == 通知句柄、不在 s_cand_wr 里）回退到 notify_props。 */
static void gatt_use_write_handle(uint16_t h)
{
    uint8_t  props = s_disc.write_props;
    uint16_t uuid  = s_disc.write_uuid;
    bool found = false;
    for (uint8_t i = 0; i < s_n_wr; i++) {
        if (s_cand_wr[i].handle == h) {
            props = s_cand_wr[i].props;
            uuid  = s_cand_wr[i].uuid;
            found = true;
            break;
        }
    }
    if (!found && h == s_disc.notify_handle) {
        props = s_disc.notify_props;
        uuid  = s_disc.notify_uuid;
    }
    s_disc.write_handle = h;
    s_disc.write_props  = props;
    s_disc.write_uuid   = uuid;
    s_diag.write_handle = h;
    s_diag.write_props  = props;
    s_diag.write_chr_uuid = uuid;
}

/** 收集"可写"句柄并按协议优先级排序（当前选中的排第一）。
    ⚠ 为什么探测阶段还要轮换写通道：bms_gatt_write() 的**失败轮换对 WNR 通道无效** ——
      写无响应没有回执，命令写进 0xFF12 这种模块管理通道永远返回"成功"、被静默吞掉
      （本板日志表现：write fails = 0、通知 60 条、解析 0 帧）。
      所以只能以"有没有收到合法数据帧"为准轮换。
    ★ 2026-09-28：只列出**优先级表里出现过**的句柄（JK = 仅 0xFFE1），
      不再把"服务内其它可写特征"也塞进来兜底 —— 那等于把 0x96 往管理通道里灌，
      换来的只有 `AT\r\n` 回显和组帧污染。表里没列到的板子靠通用回退扫描兜底。 */
static uint8_t gatt_write_cand_list(uint16_t *out, uint8_t max)
{
    uint8_t n = 0;
    if (s_disc.write_handle) out[n++] = s_disc.write_handle;
    if (!s_n_wr) return n;                 /* 通用回退路径没填 s_cand_wr */

    const bool jbd = (bms_comm_get_type() == BMS_TYPE_JBD);
    const uint16_t *pref   = jbd ? WR_PREF_JBD : JK_WR_PREF;
    const uint8_t   pref_n = jbd ? (uint8_t)WR_PREF_JBD_N : (uint8_t)JK_WR_PREF_N;

    for (uint8_t k = 0; k < pref_n && n < max; k++) {
        for (uint8_t i = 0; i < s_n_wr; i++) {
            if (s_cand_wr[i].uuid != pref[k]) continue;
            uint16_t h = s_cand_wr[i].handle;
            bool dup = false;
            for (uint8_t j = 0; j < n; j++) if (out[j] == h) { dup = true; break; }
            if (!dup) out[n++] = h;
            break;
        }
    }
    return n;
}

#define PROBE_WAIT_MS   1500     /* 每个写通道等待合法数据帧的时间 */

/**
 * 数据通道自动探测：在任务上下文调用（内部会发查询并等待通知）。
 * 已订阅的每个候选都收得到通知；对每个"可写候选"发一次查询、最多等 PROBE_WAIT_MS，
 * 谁的字节流以本协议的帧头开头，谁就是数据通道；其余订阅随后取消。
 *
 * 判定依据是"帧内容"而不是服务/特征 UUID —— 所以对未知布局的板子同样有效，
 * 也不会因为某块板子 FFE1 没挂 CCCD 就被挤掉、只剩管理通道。
 */
static void gatt_probe_data_channel(uint16_t conn)
{
    if (s_ntf_cand_n == 0) {
        s_diag.ntf_probe_done = 1;
        s_diag.ntf_probe_ok   = 0;
        return;
    }

    uint16_t wl[MAX_CHR_CAND];
    uint8_t  n_wl = gatt_write_cand_list(wl, MAX_CHR_CAND);
    if (n_wl > 3) n_wl = 3;

    ESP_LOGI(TAG, "probe: %u ntf cand / %u write cand, waiting for data frame...",
             (unsigned)s_ntf_cand_n, (unsigned)n_wl);

    bool locked = false;
    /* ★ 唯一候选捷径（v2.12 蜂鸣订正）：JK profile 路径按设计**只订阅一个**通知特征（0xFFE1），
       写候选也只有它，此时探测实际退化成"再发一条 0x96、等一帧回来"——
       而调用方 `bms_jk_on_connect()` 紧接着还要发**同一条** 0x96。
       实测极空主控每收到一条 BLE 命令蜂鸣一声 → 连接期白响两声，还多花最多 PROBE_WAIT_MS，
       现场表现就是"连得慢 + 响好几声才出数据"。
       所以候选唯一且写=通知同句柄时：直接锁定，**一个包都不发、一次都不等**，
       kick 交给调用方那一条 0x96（代价是这条路径不再"用帧内容验一遍通道"；
       真选错了由 poll 的 5s 冻结补发兜住，不会是静默无数据）。
       多候选（通用回退扫描 / JBD 那种写通知分开的板子）仍然走完整探测。 */
    const bool solo = (s_ntf_cand_n == 1 && n_wl == 1 && wl[0] == s_ntf_cand[0].handle);
    if (solo) {
        gatt_use_write_handle(wl[0]);
        s_data_handle = s_ntf_cand[0].handle;
        s_data_uuid   = s_ntf_cand[0].uuid;
        locked = true;
        ESP_LOGI(TAG, "probe: single candidate N%04X h0x%02X == W h0x%02X -> "
                      "lock by construction, no probe command",
                 s_data_uuid, s_data_handle, wl[0]);
    }
    for (uint8_t w = 0; !locked && w < n_wl; w++) {
        gatt_use_write_handle(wl[w]);
        for (uint8_t i = 0; i < s_ntf_cand_n; i++) s_ntf_hits[i] = 0;
        s_valid_ntf_handle = 0;           /* 本轮重新计：只认这一轮发查询后回来的帧 */

        proto_poll_now();
        int64_t deadline = esp_timer_get_time() / 1000 + PROBE_WAIT_MS;
        while (esp_timer_get_time() / 1000 < deadline) {
            uint16_t h = s_valid_ntf_handle;
            if (h) {
                s_data_handle = h;
                for (uint8_t i = 0; i < s_ntf_cand_n; i++) {
                    if (s_ntf_cand[i].handle == h) { s_data_uuid = s_ntf_cand[i].uuid; break; }
                }
                locked = true;
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(50));
        }
        if (!locked) {
            ESP_LOGW(TAG, "probe: W %04X h0x%02X no data frame in %dms -> next write chan",
                     s_disc.write_uuid, wl[w], PROBE_WAIT_MS);
        }
    }

    if (n_wl == 0) {
        /* 没有任何写候选（理论上不会发生）：直接锁定首个通知候选 */
        s_data_handle = s_ntf_cand[0].handle;
        s_data_uuid   = s_ntf_cand[0].uuid;
        s_diag.ntf_probe_ok = 0;
    } else if (locked) {
        s_diag.ntf_probe_ok = 1;
        ESP_LOGW(TAG, "probe: DATA channel = N%04X h0x%02X / W%04X h0x%02X",
                 s_data_uuid, s_data_handle, s_disc.write_uuid, s_disc.write_handle);
    } else {
        /* 帧头一直没等到：按**候选偏好顺序**退化 —— 不再用"谁的噪声条数多就用谁"：
           0xFF10 管理通道自推的 `fc aa 06` 杂音条数最多，按 hits 选必然选错（旧 bug）。 */
        int best = 0;
        for (uint8_t i = 0; i < s_ntf_cand_n; i++) {
            if (s_ntf_cand[i].uuid == 0xFFE1) { best = (int)i; break; }
        }
        s_data_handle = s_ntf_cand[best].handle;
        s_data_uuid   = s_ntf_cand[best].uuid;
        gatt_use_write_handle(wl[0]);     /* 写通道回到优先级最高的那个 */
        s_diag.ntf_probe_ok = 0;
        ESP_LOGW(TAG, "probe: no frame header, fallback N%04X h0x%02X / W%04X h0x%02X",
                 s_data_uuid, s_data_handle, s_disc.write_uuid, s_disc.write_handle);
    }

    /* 把已锁定的通道同步到 s_disc，供 gatt_write / 诊断显示使用。
       ⚠ 必须带上候选的真实属性：JK 常见"写/通知同一特征"（如 0xFFE1 属性 0x1c
       = WRITE|WRITE_NO_RSP|NOTIFY）。早先这里写死 NOTIFY(0x10)，
       导致 bms_gatt_write() 取到 props=0x10 → 两个分支都不进 → 每次写都失败。 */
    s_disc.notify_handle = s_data_handle;
    uint8_t locked_props = BLE_GATT_CHR_PROP_NOTIFY;
    for (uint8_t i = 0; i < s_ntf_cand_n; i++) {
        if (s_ntf_cand[i].handle == s_data_handle) {
            locked_props = s_ntf_cand[i].props;
            break;
        }
    }
    s_disc.notify_props  = locked_props;
    s_diag.notify_handle = s_data_handle;
    s_diag.notify_props  = locked_props;
    s_diag.notify_chr_uuid = s_data_uuid;
    s_diag.ntf_probe_done = 1;
    s_diag.ntf_data_handle = s_data_handle;
    s_diag.ntf_data_uuid   = s_data_uuid;

    /* 取消其余候选的订阅（继续收只会浪费功耗并产生无关噪声） */
    for (uint8_t i = 0; i < s_ntf_cand_n; i++) {
        if (s_ntf_cand[i].handle == s_data_handle) continue;
        uint8_t off[2] = {0x00, 0x00};
        if (ble_gattc_write_flat(conn, s_ntf_cand[i].cccd, off, sizeof(off),
                                 gatt_done_cb, NULL) == 0) {
            gatt_wait();
        }
        ESP_LOGI(TAG, "probe: unsubscribed %04X h0x%02X",
                 s_ntf_cand[i].uuid, s_ntf_cand[i].handle);
    }
    gatt_snapshot_candidates();
}

/** 改判写类型（协议层在"命令发出去却完全没有数据帧"时调用；每次连接开始时复位）。
    注意这只改**首选**类型，另一种仍是兜底。 */
void bms_comm_write_prefer_rsp(bool on)
{
    if (s_wr_prefer_rsp == on) return;
    s_wr_prefer_rsp = on;
    ESP_LOGW(TAG, "query write type -> %s", on ? "WRITE (with response)" : "WRITE_NO_RSP (default)");
}

/** 写类型开关：默认 WNR 优先，协议层可在"发了好几轮命令却一帧数据都没回来"时改判 WR 优先。
    依据（2026-09-28 重读反汇编）：朋友固件的请求函数在 @0x4201C1E8 用
    **一个 RAM 标志字节**（0x3fca2:-0x410）在两个写函数之间分叉
    （置位走 @0x4201C1FA → sub_0x42023f94，清零走 @0x4201C24A → sub_0x42024032），
    两者写的是同一个 20 字节缓冲、同一长度 —— 也就是说**它两种写法都有**。
    ⇒ 旧结论"必须只用 WNR"是过度推断（那条 `(props>>2)&1` 只证明了选句柄时看属性位，
      没证明写类型只能是一种）。这里保留 WNR 作默认，但允许运行期按
      "有没有换回数据"改判 WR —— 判据始终是数据帧，不是 ATT 回执。
    ⚠ 仍然不要恢复"失败自动轮换到下一个可写特征"：轮换对象是 0xFF11/0xFF12 这种
      模块管理通道，写进去 ATT 层永远成功（所以旧逻辑一次都不会轮换），
      实际只是把命令灌进黑洞并让模块回 `AT\r\n`。通道选错由连接期
      gatt_probe_data_channel() 按帧头解决。 */
esp_err_t bms_gatt_write(uint16_t conn, const uint8_t *data, uint16_t len)
{
    if (s_disc.write_handle == 0) return ESP_ERR_INVALID_STATE;

    uint16_t h = s_disc.write_handle;
    uint8_t  props = s_disc.write_props;
    for (uint8_t i = 0; i < s_n_wr; i++) {
        if (s_cand_wr[i].handle == h) { props = s_cand_wr[i].props; break; }
    }
    /* 单通道板：写/通知同一特征，属性取 notify_props（可能含 WRITE 位） */
    if (h == s_disc.notify_handle) props = s_disc.notify_props;

    bool ok = false;
    bool wr_first = s_wr_prefer_rsp && (props & BLE_GATT_CHR_PROP_WRITE);

    if (wr_first) {
        if (ble_gattc_write_flat(conn, h, data, len, gatt_done_cb, NULL) == 0) {
            if (gatt_wait() && s_gatt_rc == 0) ok = true;
        }
    }
    if (!ok && (props & BLE_GATT_CHR_PROP_WRITE_NO_RSP)) {
        /* write-no-rsp 无回执：发出成功即视为成功 */
        if (ble_gattc_write_no_rsp_flat(conn, h, data, len) == 0) ok = true;
    }
    if (!ok && !wr_first && (props & BLE_GATT_CHR_PROP_WRITE)) {
        if (ble_gattc_write_flat(conn, h, data, len, gatt_done_cb, NULL) == 0) {
            if (gatt_wait() && s_gatt_rc == 0) ok = true;
        }
    }

    if (ok) return ESP_OK;

    ESP_LOGW(TAG, "Write fail 0x%02X props %02X len %u",
             s_disc.write_handle, (unsigned)props, (unsigned)len);
    s_diag.write_fail++;
    return ESP_FAIL;
}

/* ------------------------------------------------------------------ */
/* 数据上报 / 状态                                                     */
/* ------------------------------------------------------------------ */

void bms_comm_report(const bms_data_t *data)
{
    if (xSemaphoreTake(s_data_mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
        s_data = *data;
        s_data.online = true;
        s_data.last_update_ms = (uint32_t)(esp_timer_get_time() / 1000);
        s_diag.age_ms = 0;
        s_diag.reports++;
        xSemaphoreGive(s_data_mtx);
    }
    /* 唤醒界面任务：数据一到就重绘，不再等轮询周期 */
    if (s_data_sem) xSemaphoreGive(s_data_sem);
    if (s_state != BMS_STATE_ONLINE) {
        bms_comm_set_state(BMS_STATE_ONLINE, "BMS online");
    }
}

/** 等待新数据（最多 timeout_ms ms）：有数据立即返回 true，超时返回 false */
bool bms_comm_wait_update(uint32_t timeout_ms)
{
    if (!s_data_sem) {
        vTaskDelay(pdMS_TO_TICKS(timeout_ms));
        return false;
    }
    return xSemaphoreTake(s_data_sem, pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
}

/** 当前数据超时阈值（ms）：取自配置，异常回退默认值。
    用于 UI 与管理任务判定一致。 */
static uint32_t cfg_data_timeout_ms(void)
{
    uint16_t v = nvs_config_get()->ble_data_timeout_ms;
    if (v < 5000 || v > 60000) return DATA_TIMEOUT_MS_DEF;
    return v;
}

void bms_comm_get_data(bms_data_t *out)
{
    /* ★ 取锁失败也必须写 *out：两个调用方（main.c 的 UI 任务、本文件在线循环）都是
       栈上的 `bms_data_t d;` 未初始化，不写就是把随机值/NaN 送进渲染与判定。 */
    if (xSemaphoreTake(s_data_mtx, pdMS_TO_TICKS(50)) != pdTRUE) {
        memcpy(out, &s_data, sizeof(*out));   /* 无锁读快照：可能撕裂，但绝不是随机值 */
        return;
    }
    *out = s_data;
    /* 超时视为离线 */
    uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
    if (s_data.online && (now - s_data.last_update_ms) > cfg_data_timeout_ms()) {
        out->online = false;
    }
    xSemaphoreGive(s_data_mtx);
}

void bms_comm_set_state(bms_state_t st, const char *text)
{
    s_state = st;
    if (text) {
        strncpy(s_state_text, text, sizeof(s_state_text) - 1);
        s_state_text[sizeof(s_state_text) - 1] = '\0';
    }
}

bms_state_t bms_comm_get_state(void)        { return s_state; }
const char *bms_comm_get_state_text(void)   { return s_state_text; }

/** 拷贝诊断数据 */
void bms_comm_get_diag(bms_diag_t *out)
{
    *out = s_diag;
    out->state = (int)s_state;
    strncpy(out->text, s_state_text, sizeof(out->text) - 1);
    out->text[sizeof(out->text) - 1] = '\0';
    out->type = (int)bms_comm_get_type();
    out->reset_reason = (int8_t)esp_reset_reason();
    out->tx_power_level = (int8_t)esp_ble_tx_power_get(ESP_BLE_PWR_TYPE_DEFAULT);
    if (s_data.last_update_ms) {
        out->age_ms = (uint32_t)(esp_timer_get_time() / 1000) - s_data.last_update_ms;
    } else {
        out->age_ms = 0xFFFFFFFF;
    }
}

esp_err_t bms_comm_test_start(void)
{
    uint8_t mac[6];
    /* 记录配置快照：测试读的是"已保存配置"，不是网页输入框当前值。
       页面上选了设备但没点保存 → 这里必然判未配置，靠这两个字段一眼可辨。 */
    s_diag.cfg_mac_valid = bms_comm_get_target_mac(mac) ? 1 : 0;
    s_diag.cfg_name_len  = (uint8_t)strlen(bms_comm_get_name_filter());
    if (!s_diag.cfg_mac_valid && s_diag.cfg_name_len == 0) {
        s_diag.test_result = BMS_TEST_ERR_NOCONF;
        s_diag.test_step = 5;
        return ESP_ERR_INVALID_STATE;
    }
    if (s_diag.test_result == BMS_TEST_RUNNING) return ESP_ERR_INVALID_STATE;
    s_diag.test_result = BMS_TEST_RUNNING;
    s_diag.test_step = 1;
    s_diag.test_notify = 0;
    s_diag.test_frames = 0;
    s_test_req = true;
    return ESP_OK;
}

bms_type_t bms_comm_get_type(void)
{
    return nvs_config_get()->bms_type;
}

bool bms_comm_get_target_mac(uint8_t mac_out[6])
{
    const app_config_t *c = nvs_config_get();
    if (!c->bms_mac_valid) return false;
    memcpy(mac_out, c->bms_mac, 6);
    return true;
}

const char *bms_comm_get_name_filter(void)  { return nvs_config_get()->ble_name_filter; }

/** 枚举 → 类型名（"jk"/"ant"/"jbd"） */
static const char *bms_type_name(bms_type_t t)
{
    switch (t) {
    case BMS_TYPE_ANT: return "ant";
    case BMS_TYPE_JBD: return "jbd";
    default:           return "jk";
    }
}

void bms_comm_guess_type_ex(const struct ble_gap_disc_desc *desc, char type_out[4])
{
    type_out[0] = '\0';
    if (!desc) return;

    char name[32] = {0};
    struct ble_hs_adv_fields f;
    if (ble_hs_adv_parse_fields(&f, desc->data, desc->length_data) == 0) {
        /* JBD/小象蓝牙模块：广播服务 UUID 0xFF00（比名称更可靠） */
        for (uint8_t i = 0; i < f.num_uuids16; i++) {
            if (ble_uuid_u16(&f.uuids16[i].u) == JBD_SVC_UUID16) {
                strcpy(type_out, "jbd");
                return;
            }
        }
        if (f.name_len > 0) {
            int n = f.name_len < (int)sizeof(name) - 1 ? f.name_len : (int)sizeof(name) - 1;
            memcpy(name, f.name, n);
            name[n] = '\0';
        }
    }
    bms_comm_guess_type(name, type_out);
}

void bms_comm_guess_type(const char *adv_name, char type_out[4])
{
    type_out[0] = '\0';
    if (!adv_name) return;
    if (strcasestr(adv_name, "JBD") || strcasestr(adv_name, "xiaoxiang") ||
        strcasestr(adv_name, "jiabaida")) {
        strcpy(type_out, "jbd");
    } else if (strcasestr(adv_name, "JK") || strcasestr(adv_name, "jikong")) {
        strcpy(type_out, "jk");
    } else if (strcasestr(adv_name, "ANT")) {
        strcpy(type_out, "ant");
    }
}

/* ------------------------------------------------------------------ */
/* GAP 事件                                                            */
/* ------------------------------------------------------------------ */

/** 把对端请求的连接参数夹到可接受范围内。
    仅修改数值，不发起任何 GATT 过程、不阻塞 —— 遵守
    “NimBLE 回调内不做阻塞操作”的硬规则。 */
static void clamp_conn_params(struct ble_gap_upd_params *p)
{
    if (!p) return;

    if (p->itvl_min < CONN_ITVL_MIN) p->itvl_min = CONN_ITVL_MIN;
    if (p->itvl_max > CONN_ITVL_MAX) p->itvl_max = CONN_ITVL_MAX;
    if (p->itvl_max < CONN_ITVL_MIN) p->itvl_max = CONN_ITVL_MIN;
    if (p->itvl_min > p->itvl_max) p->itvl_min = p->itvl_max;

    p->latency = 0;                     /* 不接受从机延迟，保证断链可及时发现 */

    if (p->supervision_timeout < CONN_SUPV_MIN) p->supervision_timeout = CONN_SUPV_MIN;
    if (p->supervision_timeout > CONN_SUPV_MAX) p->supervision_timeout = CONN_SUPV_MAX;

    /* NimBLE 校验式：timeout > (1+latency)*itvl_max/4（10ms 单位）。
       不满足会被拒回并触发断连，故主动抬到合法下限。 */
    uint16_t need = (uint16_t)(((1 + p->latency) * p->itvl_max) / 4 + 1);
    if (p->supervision_timeout < need) p->supervision_timeout = need;
    if (p->supervision_timeout > CONN_SUPV_MAX) p->supervision_timeout = CONN_SUPV_MAX;
    if (p->supervision_timeout < CONN_SUPV_MIN) p->supervision_timeout = CONN_SUPV_MIN;
}

/** 抓取当前实际生效的连接参数（间隔/从机延迟/监督超时）写入诊断并显示到网页。
    确认过 GAP 回调是在**未持有主机锁**时被调用的（ble_gap_call_event_cb 里有
    BLE_HS_DBG_ASSERT(!ble_hs_locked_by_cur_task())），且 ble_gap_conn_find() 只是查表、
    不发起任何 GATT 过程，所以在回调里调用是安全的。 */
static void diag_snapshot_conn_params(uint16_t handle)
{
    struct ble_gap_conn_desc d;
    if (ble_gap_conn_find(handle, &d) != 0) return;
    s_diag.conn_itvl    = d.conn_itvl;
    s_diag.conn_latency = d.conn_latency;
    s_diag.conn_supv    = d.supervision_timeout;
    ESP_LOGI(TAG, "conn params: itvl=%u(*1.25ms) lat=%u supv=%u(*10ms)",
             (unsigned)d.conn_itvl, (unsigned)d.conn_latency,
             (unsigned)d.supervision_timeout);
}

static int gap_cb(struct ble_gap_event *ev, void *arg);

static void start_scan_for_target(void);

/** 直接向已知 MAC 发起连接（定向直连，NimBLE 发起态自带扫描），
    跳过 3s 广播发现窗口，把重连延迟从 ~2-3s 降到亚秒级。
    返回 0 表示已发起（结果在 gap_cb 中异步给出）。 */
static int start_direct_connect(const uint8_t mac[6])
{
    struct ble_gap_conn_params params = {
        .scan_itvl = 0x0010,
        .scan_window = 0x0010,
        .itvl_min = CONN_ITVL_MIN,
        .itvl_max = CONN_ITVL_MAX,
        .latency = 0,
        .supervision_timeout = CONN_SUPV_MIN,
        .min_ce_len = 0,
        .max_ce_len = 0,
    };
    ble_addr_t addr;
    memset(&addr, 0, sizeof(addr));
    addr.type = BLE_ADDR_PUBLIC;
    memcpy(addr.val, mac, 6);

    bms_comm_set_state(BMS_STATE_CONNECTING, "连接电池中...");
    int rc = ble_gap_connect(s_own_addr_type, &addr, CONN_TIMEOUT_MS, &params, gap_cb, NULL);
    if (rc != 0) ESP_LOGE(TAG, "direct connect rc=%d", rc);
    return rc;
}

static void handle_disc(struct ble_gap_event *ev)
{
    /* 扫描结果：先交给 Web 扫描列表，再检查是否为连接目标 */
    extern void bms_scanner_on_disc(const struct ble_gap_disc_desc *desc);
    bms_scanner_on_disc(&ev->disc);

    if (s_state != BMS_STATE_SCANNING) return;

    const app_config_t *cfg = nvs_config_get();
    bool match = false;

    if (cfg->bms_mac_valid) {
        match = (memcmp(ev->disc.addr.val, cfg->bms_mac, 6) == 0);
    } else {
        /* 未指定 MAC：按名称过滤器匹配 */
        struct ble_hs_adv_fields fields;
        if (ble_hs_adv_parse_fields(&fields, ev->disc.data, ev->disc.length_data) == 0 &&
            fields.name_len > 0) {
            char name[32];
            int n = fields.name_len < 31 ? fields.name_len : 31;
            memcpy(name, fields.name, n);
            name[n] = '\0';
            char type[4];
            bms_comm_guess_type_ex(&ev->disc, type);
            const char *filter = cfg->ble_name_filter;
            bool filter_ok = (filter[0] == '\0') || (strcasestr(name, filter) != NULL);
            bool type_ok = (type[0] != '\0') &&
                           (strcmp(type, bms_type_name(cfg->bms_type)) == 0);
            match = filter_ok && type_ok;
        }
    }

    if (match) {
        s_diag.adv_seen++;
        s_diag.adv_rssi = ev->disc.rssi;
        ble_gap_disc_cancel();
        bms_comm_set_state(BMS_STATE_CONNECTING, "连接电池中...");
        ble_addr_t addr = ev->disc.addr;
        struct ble_gap_conn_params params = {
            .scan_itvl = 0x0010,
            .scan_window = 0x0010,
            .itvl_min = CONN_ITVL_MIN,              /* 20ms */
            .itvl_max = CONN_ITVL_MAX,              /* 50ms */
            .latency = 0,
            .supervision_timeout = CONN_SUPV_MIN,   /* 2.56s，与夹取下限一致 */
            .min_ce_len = 0,
            .max_ce_len = 0,
        };
        char mac_str[18];
        bms_mac_to_str(addr.val, mac_str);
        ESP_LOGI(TAG, "FOUND BMS rssi=%d %s", (int)ev->disc.rssi, mac_str);
        int rc = ble_gap_connect(s_own_addr_type, &addr, CONN_TIMEOUT_MS, &params, gap_cb, NULL);
        if (rc != 0) {
            ESP_LOGE(TAG, "CONN RC%d", rc);
            start_scan_for_target();
        }
    }
}

static int gap_cb(struct ble_gap_event *ev, void *arg)
{
    switch (ev->type) {
    case BLE_GAP_EVENT_DISC:
        handle_disc(ev);
        break;

    case BLE_GAP_EVENT_DISC_COMPLETE:
        if (s_state == BMS_STATE_SCANNING) {
            /* 窗口结束未找到 → 重新扫描 */
            if (!s_attempt_direct) start_scan_for_target();
        }
        break;

    case BLE_GAP_EVENT_CONNECT:
        if (ev->connect.status == 0) {
            s_attempt_direct = false;      /* 已连上，清除直连标记 */
            s_direct_fail = 0;
            s_retry_ms = 300;              /* 重连退避复位 */
            s_conn_handle = ev->connect.conn_handle;
            s_connected = true;
            s_diag.conn_ok++;
            /* 链路活性计时归零：新连接从头算，避免上一轮的残留时刻立刻触发静默判定 */
            s_last_ntf_ms = s_last_frame_ms = (uint32_t)(esp_timer_get_time() / 1000);
            ESP_LOGI(TAG, "Connected, handle=%d", s_conn_handle);
            /* ★ 2026-09-24：这里原先无条件调用 ble_gap_update_params() 重申参数，已删除。
               复查发现它请求的 itvl 20~50ms / supv 与 ble_gap_connect() 提交的参数
               **完全相同**，是一次毫无收益的 LL Connection Update 过程：
                 - 建链时主机给的参数已经生效，重申只是让链路多走一次参数协商；
                 - 廉价 BLE 从机模块（JK 这类）处理非自己发起的连接更新时行为不可靠，
                   边际链路上容易被对端直接判死，正好对应"连上没几秒就断"。
               ⚠ 旧注释里"朋友那版稳定固件全程不调用 ble_gap_update_params()"这句是**错的**
                 （2026-09-28 反汇编订正：v1.1正式版.bin 在 0x4201CA62 确实调用它，
                  请求 itvl 30~45ms、监督超时 4s，与它建链时的参数**不同**，
                  所以那次 LL 更新是有意义的；我们这里重复的是同一组参数，才该删）。
               若对端自己发起参数请求，走 BLE_GAP_EVENT_CONN_UPDATE_REQ 分支夹取即可。 */
            /* 记录建链时真正生效的参数（诊断用：确认对端有没有把我们的参数改掉） */
            diag_snapshot_conn_params(ev->connect.conn_handle);
        } else {
            ESP_LOGE(TAG, "Connect failed %d", ev->connect.status);
            s_diag.conn_fail++;
            s_diag.last_conn_status = ev->connect.status;
            s_connected = false;
            xSemaphoreGive(s_conn_sem);
            /* 关键：异步连接失败必须回到扫描状态重新开始，
               否则 mgr_task 在 CONNECTING 状态死等，永远无法重连 */
            if (s_run) {
                if (s_attempt_direct) {
                    /* 定向直连失败（电池暂不可连/已被占用）：回退到扫描发现 */
                    if (s_direct_fail < 255) s_direct_fail++;
                    s_attempt_direct = false;
                }
                start_scan_for_target();
            }
        }
        break;

    case BLE_GAP_EVENT_DISCONNECT:
        /* ★ 只认当前这条链：上一轮的 DISCONNECT 可能迟到（本机主动断开后立刻重连成功）。
           不按 handle 过滤就会把**新链路**记成"已断开"（清 handle、give 信号量、disc_count++），
           管理任务随即在还连着的链路上重开一轮 —— 现场表现为"莫名随机掉线又马上重连"，
           而且诊断里 disc_local 会把对端断开误记成本机主动断开。 */
        if (ev->disconnect.conn.conn_handle != s_conn_handle) {
            ESP_LOGW(TAG, "忽略迟到的 DISCONNECT h%d（当前 h%d，reason=%d）",
                     ev->disconnect.conn.conn_handle, s_conn_handle, ev->disconnect.reason);
            break;
        }
        ESP_LOGW(TAG, "Disconnected %d", ev->disconnect.reason);
        s_diag.disc_count++;
        s_diag.disc_local = s_disc_local ? 1 : 0;
        s_disc_local = false;      /* 本次标记已消费 */
        s_diag.last_disc_reason = ev->disconnect.reason;
        s_connected = false;
        s_conn_handle = BLE_HS_CONN_HANDLE_NONE;
        xSemaphoreGive(s_conn_sem);
        break;

    case BLE_GAP_EVENT_CONN_UPDATE_REQ:
        /* 对端请求修改连接参数：夹取到可接受范围后回复。
           这里只改数值，不发起 GATT 过程、不阻塞（NimBLE 回调硬规则）。 */
        clamp_conn_params(ev->conn_update_req.self_params);
        ESP_LOGI(TAG, "conn param req: itvl %u-%u supv %u",
                 (unsigned)ev->conn_update_req.self_params->itvl_min,
                 (unsigned)ev->conn_update_req.self_params->itvl_max,
                 (unsigned)ev->conn_update_req.self_params->supervision_timeout);
        s_diag.param_req++;
        break;

    case BLE_GAP_EVENT_CONN_UPDATE:
        /* 连接参数更新完成（含对端发起、经 clamp_conn_params 夹取后的结果）。
           记下最终生效值，便于判断"我们申请的 10s 有没有被改小"。 */
        ESP_LOGI(TAG, "conn update status=%d handle=%d",
                 ev->conn_update.status, ev->conn_update.conn_handle);
        if (ev->conn_update.status == 0) {
            diag_snapshot_conn_params(ev->conn_update.conn_handle);
        }
        break;

    case BLE_GAP_EVENT_NOTIFY_RX: {
        /* 通知 → 协议解析 */
        if (!s_connected) break;
        uint16_t len = OS_MBUF_PKTLEN(ev->notify_rx.om);
        uint8_t buf[512];
        if (len > sizeof(buf)) {
            ESP_LOGW(TAG, "RX too large %u", len);
            break;
        }
        ble_hs_mbuf_to_flat(ev->notify_rx.om, buf, len, NULL);
        s_diag.notify_rx++;
        /* 记录来源句柄与前 16 字节：既供网页诊断显示，
           也供数据通道自动探测判定（此处只记录，不做阻塞/判定） */
        gatt_on_notify_hit(ev->notify_rx.attr_handle, buf, len);
        /* 已锁定数据通道时，忽略其它候选通道的通知（避免自定义服务噪声干扰解析） */
        if (s_data_handle && ev->notify_rx.attr_handle != s_data_handle) {
            break;
        }
        switch (bms_comm_get_type()) {
        case BMS_TYPE_JBD: {
            extern void bms_jbd_on_notify(const uint8_t *data, uint16_t len);
            bms_jbd_on_notify(buf, len);
            break;
        }
        case BMS_TYPE_ANT: {
            extern void bms_ant_on_notify(const uint8_t *data, uint16_t len);
            bms_ant_on_notify(buf, len);
            break;
        }
        default: {
            extern void bms_jk_on_notify(const uint8_t *data, uint16_t len);
            bms_jk_on_notify(buf, len);
            break;
        }
        }
        break;
    }

    default:
        break;
    }
    return 0;
}

static int64_t s_scan_ms;               /* 当前扫描轮开始时间 */
static volatile bool s_scan_retry;      /* ble_gap_disc 发起失败 → 交管理任务退避重试 */

static void start_scan_for_target(void)
{
    bms_comm_set_state(BMS_STATE_SCANNING, "搜索保护板...");
    s_scan_ms = esp_timer_get_time() / 1000;
    s_diag.scan_rounds++;
    /* 连续扫描（window = itvl）：最快重新发现目标，缩短断连后的重连耗时 */
    struct ble_gap_disc_params params = {
        .itvl = 0x40,                           /* 40ms */
        .window = 0x40,                         /* 连续扫描 */
        .filter_policy = 0,
        .limited = 0,
        .passive = 0,
        .filter_duplicates = 0,
    };
    int rc = ble_gap_disc(s_own_addr_type, SCAN_WINDOW_MS, &params, gap_cb, NULL);
    if (rc != 0) {
        /* ★ 这里**绝不能睡**：本函数也会从 gap_cb（NimBLE 主机任务）被调用，
           vTaskDelay(1000) 会把整条 BLE 主机冻 1 秒，期间通知/断链事件全停。
           改成留个标记，由管理任务（任务上下文）退避后重试。 */
        ESP_LOGE(TAG, "scan start failed: %d (由管理任务稍后重试)", rc);
        s_scan_retry = true;
    }
}

/* ------------------------------------------------------------------ */
/* 连接管理任务                                                        */
/* ------------------------------------------------------------------ */

/** 协议初始化（按类型发现 + 订阅 + 首帧查询） */
static esp_err_t proto_init(uint16_t conn)
{
    esp_err_t err;
    switch (bms_comm_get_type()) {
    case BMS_TYPE_JBD: err = bms_jbd_on_connect(conn); break;
    case BMS_TYPE_ANT: err = bms_ant_on_connect(conn); break;
    default:           err = bms_jk_on_connect(conn);  break;
    }
    return err;
}

static void proto_poll(void)
{
    switch (bms_comm_get_type()) {
    case BMS_TYPE_JBD: bms_jbd_poll(); break;
    case BMS_TYPE_ANT: bms_ant_poll(); break;
    default:           bms_jk_poll();  break;
    }
}

/** 立即强制发一次查询（宽限期内补发用） */
static void proto_poll_now(void)
{
    switch (bms_comm_get_type()) {
    case BMS_TYPE_JBD: {
        extern void bms_jbd_poll_now(void);
        bms_jbd_poll_now();
        break;
    }
    case BMS_TYPE_ANT: {
        extern void bms_ant_poll_now(void);
        bms_ant_poll_now();
        break;
    }
    default: {
        extern void bms_jk_poll_now(void);
        bms_jk_poll_now();
        break;
    }
    }
}

static void proto_disconnect(void)
{
    switch (bms_comm_get_type()) {
    case BMS_TYPE_JBD: bms_jbd_on_disconnect(); break;
    case BMS_TYPE_ANT: bms_ant_on_disconnect(); break;
    default:           bms_jk_on_disconnect();  break;
    }
}

static bool has_svc(uint16_t u)
{
    for (uint8_t i = 0; i < s_diag.svc_uuid_count; i++) {
        if (s_diag.svc_uuids[i] == u) return true;
    }
    return false;
}

/** 本机主动断开：先置标记再 terminate，使 DISCONNECT 事件能区分发起方
    （534=本机主动，其他=对端/链路）。只设标记不阻塞。 */
static void conn_terminate(uint16_t conn, uint8_t reason)
{
    s_disc_local = true;
    ble_gap_terminate(conn, reason);
}

/** 单次连接测试：扫描 → 连接 → 枚举服务/特征 → 按配置类型初始化 → 读数据 */

static void bms_test_run(void)
{
    uint32_t ntf0 = s_diag.notify_rx;
    uint32_t adv0 = s_diag.adv_seen;
    s_diag.test_type_used = -1;

    s_diag.test_step = 1;               /* 扫描 + 连接 */
    int64_t t0 = esp_timer_get_time() / 1000;
    start_scan_for_target();
    /* ★ 扫描窗口只有 SCAN_WINDOW_MS(3s)，而测试预算 15s：
       旧代码起一轮扫描后就干等，目标板在那 3s 里没广播（JK 广播间隔会随连接被拒变长、
       或被手机 App 占着时更飘）就直接判 NO_TARGET —— 用户体感"明明在列表里却测不到"。
       现在窗口到点就重新起一轮，直到连上或预算用尽。 */
    while (!s_connected && (esp_timer_get_time() / 1000 - t0) < 15000) {
        int64_t el = esp_timer_get_time() / 1000;
        if (el - s_scan_ms > SCAN_WINDOW_MS) start_scan_for_target();
        vTaskDelay(pdMS_TO_TICKS(200));
    }
    ble_gap_disc_cancel();

    if (s_diag.adv_seen == adv0) {
        s_diag.test_result = BMS_TEST_ERR_NO_TARGET;
        goto done;
    }
    if (!s_connected) {
        s_diag.test_result = BMS_TEST_ERR_CONNECT;
        goto done;
    }

    s_diag.test_step = 2;               /* MTU + 枚举服务 + 协议初始化（含通用回退） */
    gatt_exchange_mtu(s_conn_handle);
    gatt_list_services(s_conn_handle);
    if (proto_init(s_conn_handle) != ESP_OK) {
        s_diag.test_result = BMS_TEST_ERR_GATT;
        goto done;
    }
    s_diag.test_type_used = (int8_t)bms_comm_get_type();

    s_diag.test_step = 3;               /* 等待数据 */
    uint32_t rep0 = s_diag.reports;
    int64_t now = esp_timer_get_time() / 1000;
    int64_t last_poll = 0;
    while (s_connected && (esp_timer_get_time() / 1000 - now) < 10000) {
        int64_t t = esp_timer_get_time() / 1000;
        if (t - last_poll >= POLL_PERIOD_MS) { last_poll = t; proto_poll(); }
        if (s_diag.reports > rep0) break;
        vTaskDelay(pdMS_TO_TICKS(200));
    }
    s_diag.test_notify = s_diag.notify_rx - ntf0;
    s_diag.test_frames = s_diag.reports - rep0;
    if (s_diag.test_frames > 0) {
        s_diag.test_result = BMS_TEST_OK;
    } else if (s_diag.ntf_cross_svc) {
        /* 通道错配：通知与写不在同一服务 —— 写成功但应答永远回不来。
           单独报出来，否则会被误报成笼统的"没返回数据"，看不出真正原因。 */
        s_diag.test_result = BMS_TEST_ERR_XSVC;
    } else {
        s_diag.test_result = BMS_TEST_ERR_NODATA;
    }

done:
    ESP_LOGI(TAG, "TEST done result=%d svc:FFE0=%d FF00=%d chrs=%u",
             (int)s_diag.test_result, (int)has_svc(0xFFE0), (int)has_svc(0xFF00),
             (unsigned)s_diag.chr_uuid_count);
    bms_comm_set_state(BMS_STATE_SCANNING, "测试结束");
    s_diag.test_step = 5;
    if (s_connected) {
        proto_disconnect();
        conn_terminate(s_conn_handle, BLE_ERR_REM_USER_CONN_TERM);
        xSemaphoreTake(s_conn_sem, pdMS_TO_TICKS(2000));
    }
    ble_gap_disc_cancel();
}

static void mgr_task(void *arg)
{
    while (1) {
        /* 连接测试优先：无需 s_run（配置模式下也可跑，结果写进 diag） */
        if (s_test_req) {
            s_test_req = false;
            bms_test_run();
            continue;
        }

        if (!s_run) {
            vTaskDelay(pdMS_TO_TICKS(200));
            continue;
        }

        uint8_t mac[6];
        if (!bms_comm_get_target_mac(mac) && bms_comm_get_name_filter()[0] == '\0') {
            bms_comm_set_state(BMS_STATE_IDLE, "未配置保护板");
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }

        /* 1. 连接：已配置 MAC 时定向直连（跳过 3s 扫描窗口）；否则靠扫描发现 */
        s_disc_local = false;               /* 新一轮：清除上轮残留的主动断开标记 */
        bool have_mac = bms_comm_get_target_mac(mac);
        if (have_mac && s_direct_fail < 3) {
            s_attempt_direct = true;
            if (start_direct_connect(mac) != 0) {
                s_attempt_direct = false;
                s_direct_fail++;
                start_scan_for_target();
            }
        } else {
            s_attempt_direct = false;
            start_scan_for_target();
        }

        while (s_run && !s_connected && s_state != BMS_STATE_IDLE) {
            /* 扫描没开起来（多半是配置页扫描/连接测试正占着 discover 态）：
               在任务上下文里退避重试。发起方是主机回调，绝不能在那边睡。 */
            if (s_scan_retry) {
                s_scan_retry = false;
                vTaskDelay(pdMS_TO_TICKS(1000));
                if (!s_connected) start_scan_for_target();
            }
            vTaskDelay(pdMS_TO_TICKS(100));
        }
        if (!s_run) continue;
        if (!s_connected) {
            /* 本轮未连上：指数退避后重试（300ms 起，上限 5s） */
            vTaskDelay(pdMS_TO_TICKS(s_retry_ms));
            if (s_retry_ms < 5000) s_retry_ms *= 2;
            if (s_retry_ms > 5000) s_retry_ms = 5000;
            continue;
        }

        /* 2. GATT 发现 + 订阅（阻塞式，管理任务上下文） */
        gatt_exchange_mtu(s_conn_handle);

        esp_err_t err = proto_init(s_conn_handle);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "protocol init failed: %s", esp_err_to_name(err));
            conn_terminate(s_conn_handle, BLE_ERR_REM_USER_CONN_TERM);
            xSemaphoreTake(s_conn_sem, pdMS_TO_TICKS(3000));
            continue;
        }
        bms_comm_set_state(BMS_STATE_CONNECTING, "已连接，读取数据...");
        int64_t conn_ms = esp_timer_get_time() / 1000;   /* 已连上但还没出数据的计时起点 */

        /* 3. 在线循环：轮询 + 链路活性检测（P0-3：活性 ≠ 解析成功）
           只有"链路彻底静默"（LINK_SILENCE_MS 内既没有任何通知、也没有任何校验通过的帧）
           才由本机主动断开 —— 那是真死链（正常情况下监督超时 520 会更先报）。
           "有通知但解析不出数据帧"属于协议/通道问题，重连修不好它，
           只会让屏幕反复闪"连接电池中"（旧表现：每 25s 自断一次 = "经常断联"），
           现在改为：保持链路 + 界面按数据过期显示 "--" + 状态文本给出中断秒数。 */
        int64_t last_poll = 0;
        bool stalled = false;             /* 已处于"数据中断"提示态 */
        bool first_logged = false;        /* 本次连接的第一帧延迟是否已经打过（判"连得慢"用） */
        int64_t shown_sec = -1;           /* 上次写进状态文本的秒数（避免 10Hz 刷文本） */
        const uint32_t data_to = cfg_data_timeout_ms();
        while (s_run && s_connected) {
            int64_t now = esp_timer_get_time() / 1000;

            /* ★ 网页点了「连接测试」：先让出当前链路（测试要从扫描→建链→GATT 完整跑一遍）。
               以前 s_test_req 只在外层 while 顶部被消费，而设备已经连着时本循环永不退出
               → 测试永不执行，诊断页一直卡在"测试中…"。 */
            if (s_test_req) {
                ESP_LOGI(TAG, "收到连接测试请求：主动断开当前链路，交给测试流程");
                conn_terminate(s_conn_handle, BLE_ERR_REM_USER_CONN_TERM);
                xSemaphoreTake(s_conn_sem, pdMS_TO_TICKS(3000));
                break;
            }
            if (now - last_poll >= POLL_PERIOD_MS) {
                last_poll = now;
                proto_poll();
            }
            bms_data_t d;
            bms_comm_get_data(&d);      /* 内部已按 data_to 把过期数据标为 online=false */
            bool disconnected = false;

            /* 链路活性：最近一次通知 / 最近一次校验通过帧，取较新的一次 */
            uint32_t act = (s_last_ntf_ms > s_last_frame_ms) ? s_last_ntf_ms : s_last_frame_ms;
            int64_t quiet_ms = now - (int64_t)act;
            if (quiet_ms >= (int64_t)LINK_SILENCE_MS) {
                ESP_LOGW(TAG, "LINK SILENT %us (无通知也无合法帧) -> reconnect "
                              "notify=%u reports=%u write_fail=%u",
                         (unsigned)(quiet_ms / 1000), (unsigned)s_diag.notify_rx,
                         (unsigned)s_diag.reports, (unsigned)s_diag.write_fail);
                bms_comm_set_state(BMS_STATE_CONNECTING, "链路无响应，重连...");
                conn_terminate(s_conn_handle, BLE_ERR_REM_USER_CONN_TERM);
                disconnected = true;
            }

            if (!disconnected) {
                if (d.online) {
                    if (!first_logged) {
                        first_logged = true;
                        /* "连得慢"取证：这条时刻 - 上面 Connected 那条日志 = 端到端建链耗时
                           （扫描/直连 + GATT 发现订阅 + 等第一帧）。 */
                        ESP_LOGW(TAG, "FIRST DATA after %us (notify=%u reports=%u)",
                                 (unsigned)((now - conn_ms) / 1000),
                                 (unsigned)s_diag.notify_rx, (unsigned)s_diag.reports);
                    }
                    if (stalled) {
                        ESP_LOGI(TAG, "data resumed (link was kept, no reconnect)");
                        bms_comm_set_state(BMS_STATE_ONLINE, "BMS online");
                        stalled = false;
                        shown_sec = -1;
                    }
                    s_retry_ms = 300;   /* 数据正常 → 退避复位 */
                } else {
                    /* 数据过期（含"这条连接从未解析成功"）：只报状态，不动链路 */
                    int64_t since = s_data.last_update_ms
                                      ? (now - (int64_t)s_data.last_update_ms)
                                      : (now - conn_ms);
                    if (since >= (int64_t)data_to && !stalled) {
                        stalled = true;
                        ESP_LOGW(TAG, "DATA STALL %us (connected %us reports=%u notify=%u "
                                      "write_fail=%u): 保持链路",
                                 (unsigned)(since / 1000), (unsigned)((now - conn_ms) / 1000),
                                 (unsigned)s_diag.reports, (unsigned)s_diag.notify_rx,
                                 (unsigned)s_diag.write_fail);
                        /* ★ 2026-09-28 v2.13：JK 不再在这里补发 —— `bms_jk_poll()` 的
                           "上报冻结 5s"看门狗已经是唯一发命令的地方，这里再发一次就是
                           重复命令，而极空主控每收一条 BLE 命令蜂鸣一声。
                           ANT/JBD 没有那种看门狗（它们必须周期问才回），保持原样。 */
                        if (bms_comm_get_type() != BMS_TYPE_JK) proto_poll_now();
                    } else if (stalled) {
                        int64_t sec = since / 1000;
                        if (sec != shown_sec) {
                            shown_sec = sec;
                            char txt[48];
                            snprintf(txt, sizeof(txt), "数据中断 %us（链路正常）",
                                     (unsigned)sec);
                            /* 状态档位不变（首帧前 CONNECTING / 首帧后 ONLINE），只换文本。
                               界面由 data.online=false 自己把数值刷成 "--"。 */
                            bms_comm_set_state(s_state, txt);
                        }
                    }
                }
            }
            if (disconnected) {
                /* 等 DISCONNECT 事件落地再进入下一轮：否则下一轮开头的
                   s_disc_local 清零会抢在迟到的事件之前，把"本机主动断开"
                   误记成"对端断开"（诊断误判）。 */
                xSemaphoreTake(s_conn_sem, pdMS_TO_TICKS(3000));
            }
            vTaskDelay(pdMS_TO_TICKS(100));
        }

        /* 4. 断开清理与退避
           断开后从基准退避起（300ms）快速重连；连续失败才在下一轮递增。
           稳定在线期间长退避已在数据正常时复位为基准值。 */
        proto_disconnect();
        /* 若本机主动断了但事件未及时被消费，在这里补等一次，避免残留标记
           被下一轮开头的清零抢掉（导致断开发起方误判）。 */
        if (s_disc_local) xSemaphoreTake(s_conn_sem, pdMS_TO_TICKS(1000));
        if (s_run) {
            bms_comm_set_state(BMS_STATE_SCANNING, "搜索保护板...");
            vTaskDelay(pdMS_TO_TICKS(s_retry_ms));
            s_retry_ms = 300;
        }
    }
}

/* ------------------------------------------------------------------ */
/* NimBLE 初始化                                                       */
/* ------------------------------------------------------------------ */


static void on_sync(void)
{
    /* 注意：第二个参数是输出参数，必须传有效地址（传 NULL 会在
       ble_hs_id.c 的 *out_addr_type = addr_type 处 Store access fault 崩溃）。
       第一个参数为 privacy：0 = 优先使用公共地址 */
    int rc = ble_hs_id_infer_auto(0, &s_own_addr_type);
    if (rc != 0) {
        ESP_LOGW(TAG, "ble_hs_id_infer_auto failed (%d), fallback public", rc);
        s_own_addr_type = BLE_OWN_ADDR_PUBLIC;
        rc = 0;
    }
    ESP_LOGI(TAG, "BLE host synced (own_addr_type=%d)", s_own_addr_type);
}

static void on_reset(int reason)
{
    ESP_LOGE(TAG, "NimBLE reset: %d", reason);
}

static void host_task(void *param)
{
    nimble_port_run();
    nimble_port_freertos_deinit();
}

esp_err_t bms_comm_init(void)
{
    s_data_mtx = xSemaphoreCreateMutex();
    s_data_sem = xSemaphoreCreateBinary();
    s_gatt_sem = xSemaphoreCreateBinary();
    s_conn_sem = xSemaphoreCreateBinary();
    s_data.temp_battery = s_data.temp_mos = s_data.temp_balance = -1000.0f;

    ESP_ERROR_CHECK(nimble_port_init());

    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.reset_cb = on_reset;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;

    /* 纯中心设备（central-only），无需 GAP service（ble_svc_gap_init），
       v6 在 ROLE_PERIPHERAL=n 时不编译该服务，调用会链接失败 */

    /* 发射功率由配置决定（默认拉满 P20，可在网页"蓝牙发射功率"里手动改）。
       历史背景（实测）：-88dBm 连不上、-79dBm 不稳，说明接收链路余量本就不足，
       所以**默认**不降档 —— 降功率会进一步恶化距离余量。
       硬件侧建议（消除隐患，非本现象主因）：3.3V 轨增加 >=100uF 低 ESR 体电容，
       并核对 AMS1117 在峰值电流下的压差与热余量；brownout 在本工程必然表现为
       整机复位（LVL=7 + USE_INTR，ISR 直接 software_reset），不会表现为 2~3s 重连。 */
    bms_comm_apply_tx_power();
    esp_coex_preference_set(ESP_COEX_PREFER_BALANCE);

    nimble_port_freertos_init(host_task);

    xTaskCreate(mgr_task, "bms_mgr", MGR_TASK_STACK, NULL, MGR_TASK_PRIO, &s_mgr_task);
    return ESP_OK;
}

/** esp_power_level_t 索引 → dBm（ESP32-C3 表，见 esp32c3/include/esp_bt.h:570）。
    与网页里的 TX_LVL 必须一致，改一处就要改另一处。 */
static int txpwr_lvl_to_dbm(uint8_t lvl)
{
    static const int8_t dbm[] = {
        -24, -21, -18, -15, -12, -9, -6, -3, 0, 3, 6, 9, 12, 15, 18, 20
    };
    if ((unsigned)lvl >= sizeof(dbm) / sizeof(dbm[0])) return 0;
    return dbm[lvl];
}

/** 按配置设置 BLE 发射功率（DEFAULT/SCAN 两类一起设，ADV 在 C3 上与 DEFAULT 同源，一并设）。
    可在任意时刻调用：网页保存配置后即时生效，无需重启。

    ★ 档位是 esp_power_level_t 的**索引**，不是 dBm：C3 上 15 才是 +20dBm，
      11 只有 +9dBm（旧代码把 11 当最大值 = "拉满 20dBm"，实际少了 11dB 上行功率）。
    ★ 控制器里 ble_txpwr_set() 是预编译库符号，超出硬件能力的档位可能被静默截断，
      所以设完必须 esp_ble_tx_power_get() 读回并打印 —— 诊断页的"发射功率"就是它。 */
void bms_comm_apply_tx_power(void)
{
    const app_config_t *cfg = nvs_config_get();
    uint8_t lvl = cfg->ble_tx_power;
    if (!nvs_config_is_valid_tx_power(lvl)) lvl = BLE_TX_POWER_DEFAULT;

    esp_err_t e1 = esp_ble_tx_power_set(ESP_BLE_PWR_TYPE_DEFAULT, (esp_power_level_t)lvl);
    esp_err_t e2 = esp_ble_tx_power_set(ESP_BLE_PWR_TYPE_ADV,    (esp_power_level_t)lvl);
    esp_err_t e3 = esp_ble_tx_power_set(ESP_BLE_PWR_TYPE_SCAN,   (esp_power_level_t)lvl);
    uint8_t actual = (uint8_t)esp_ble_tx_power_get(ESP_BLE_PWR_TYPE_DEFAULT);

    ESP_LOGI(TAG, "BLE TX power req=%u set=%d/%d/%d readback=%u (%d dBm)",
             (unsigned)lvl, e1, e2, e3, (unsigned)actual, txpwr_lvl_to_dbm(actual));
    if (actual != lvl) {
        ESP_LOGW(TAG, "BLE TX power 未生效（请求 %u 实际 %u）", (unsigned)lvl, (unsigned)actual);
    }
}

esp_err_t bms_comm_start(void)
{
    /* 启动即进入扫描态，避免 UI 在 mgr_task 首次调度前误显"未配置" */
    if (bms_comm_get_target_mac((uint8_t[6]){0}) ||
        bms_comm_get_name_filter()[0] != '\0') {
        bms_comm_set_state(BMS_STATE_SCANNING, "Scanning");
    }
    s_run = true;
    return ESP_OK;
}

esp_err_t bms_comm_stop(void)
{
    s_run = false;
    if (s_connected) {
        conn_terminate(s_conn_handle, BLE_ERR_REM_USER_CONN_TERM);
    }
    ble_gap_disc_cancel();
    return ESP_OK;
}

/* 协议模块共用：发现+订阅（在各自的 on_connect 中调用） */
esp_err_t bms_gatt_prepare_ex(uint16_t conn, uint16_t svc,
                              uint16_t chr_notify, uint16_t chr_write)
{
    /* 新一次连接：清除上一轮的通道锁定与候选状态 */
    s_data_handle = 0;
    s_data_uuid = 0;
    s_valid_ntf_handle = 0;
    s_ntf_cand_n = 0;
    bms_comm_write_prefer_rsp(false);       /* 写类型改判是"这次连接"的结论，别带进下一次 */
    memset(s_ntf_cand, 0, sizeof(s_ntf_cand));
    for (uint8_t i = 0; i < NTF_CAND_MAX; i++) s_ntf_hits[i] = 0;
    s_diag.ntf_probe_done = 0;
    s_diag.ntf_probe_ok = 0;
    s_diag.ntf_data_handle = 0;
    s_diag.ntf_data_uuid = 0;
    s_diag.ntf_cand_count = 0;
    s_diag.ntf_cccd_missing = 0;
    s_diag.ntf_cross_svc = 0;
    s_diag.ntf_generic_used = 0;
    s_diag.write_svc_uuid = 0;
    memset(s_diag.ntf_cand_svc, 0, sizeof(s_diag.ntf_cand_svc));

    gatt_profile_t prof = { .svc = svc, .chr_notify = chr_notify, .chr_write = chr_write };
    esp_err_t err = gatt_discover(conn, &prof);
    if (err != ESP_OK) {
        /* 已知 UUID 找不到（例如极空老模块多一个 FFE2 只写特征、或句柄布局不同）
           → 枚举全部服务与特征，按属性自动挑通道 */
        ESP_LOGW(TAG, "profile %04X/%04X-%04X failed, generic scan",
                 svc, chr_notify, chr_write);
        err = gatt_discover_generic(conn);
    }
    if (err != ESP_OK) return err;

    /* 关键：不假设"订阅到的就是数据通道"，用实际帧头探测锁定。
       多候选时最多多花 3s；单候选立即返回（对自己板子零影响）。 */
    gatt_probe_data_channel(conn);
    return ESP_OK;
}

esp_err_t bms_gatt_prepare(uint16_t conn)
{
    /* JK/ANT：FFE0 + 单通道 FFE1 */
    return bms_gatt_prepare_ex(conn, BMS_SVC_UUID16, BMS_CHR_UUID16, BMS_CHR_UUID16);
}
