/**
 * ctrl_comm — 控制器（美蒂斯 / APT）BLE 连接实现
 *
 * 见 include/ctrl_comm.h 头注释（与 bms_comm 的分工、以及"正常模式只直连不扫描"的理由）。
 */
#include "ctrl_comm.h"
#include "meidisi_proto.h"
#include "apt_proto.h"
#include "nvs_config.h"
#include "bms_comm.h"

#include <string.h>
#include <stdio.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "host/ble_hs.h"
#include "host/ble_gap.h"
#include "host/ble_gatt.h"

static const char *TAG = "ctrl_comm";

/* ---------------- 参数 ---------------- */
#define CTRL_POLL_MS_MEIDISI     1000      /* 美蒂斯：小程序也是 1s，且板子对每命令有反应，别催 */
#define CTRL_POLL_MS_APT       200      /* APT：小程序用 50ms(20Hz)；我们用 200ms(5Hz) 兼顾速度表与带宽 */
#define CTRL_CONN_TIMEOUT_MS  6000      /* 建链请求超时 */
#define CTRL_ITVL_MIN         0x0018    /* 30ms */
#define CTRL_ITVL_MAX         0x0028    /* 50ms */
#define CTRL_SUPV             1000      /* 监督超时 10s（10ms 单位） */
#define CTRL_LINK_SILENCE_MS  30000     /* 既无通知也无合法帧超过此值 → 重连 */
#define CTRL_DATA_TIMEOUT_MS  3000      /* 数据超过此值 → online=false（界面刷"--"） */
#define CTRL_MTU_REQ          200       /* 与小程序一致 */
#define MAX_SVC               12

/* ---------------- 状态 ---------------- */
static uint16_t          s_conn = BLE_HS_CONN_HANDLE_NONE;
static volatile bool     s_connected;
static SemaphoreHandle_t s_conn_sem;
static SemaphoreHandle_t s_gatt_sem;
static int               s_gatt_rc;
static SemaphoreHandle_t s_data_mtx;

static bool              s_run;
static bool              s_inited;
static TaskHandle_t      s_task;
static volatile bool     s_test_req;

static ctrl_state_t      s_state = CTRL_STATE_IDLE;
static char              s_state_text[48] = "未配置控制器";
static ctrl_diag_t       s_diag;
static ctrl_data_t       s_data;
static meidisi_framer_t  s_framer;       /* 美蒂斯：3F3F..3E3E + CRC16 */
static apt_framer_t      s_framer_apt;   /* APT：A8 + 长度 + 厂商校验和 */

static volatile uint32_t s_last_ntf_ms;
static volatile uint32_t s_last_frame_ms;
static volatile uint32_t s_last_update_ms;
/* 配置模式"连接测试"进行中：此时 s_run=false（只 init 没 start），
   但等待连接的逻辑必须照等 —— 见 wait_connected() 的注释。 */
static volatile bool     s_testing;

/* GATT 发现结果（小程序逻辑：取"首个可写"+"首个可通知"，不写死 UUID） */
static struct {
    uint16_t svc_start[MAX_SVC], svc_end[MAX_SVC];
    int      n_svc;
    uint16_t cur_end;                   /* 当前正在枚举特征的服务 end_handle */
    bool     wr_found, ntf_found;
    uint16_t wr_handle, wr_uuid, ntf_handle, ntf_uuid, ntf_cccd, ntf_svc_end;
    uint8_t  wr_props, ntf_props;
    /* 【新】"同一特征既写又通知"的候选（APT 要求；美蒂斯也兼容）。
       找到就优先用它做读写通道，简化订阅与写。 */
    bool     combined_found;
    uint16_t combined_handle, combined_uuid, combined_svc_end;
    uint8_t  combined_props;
} s_d;

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

/** 状态轮询周期：按控制器类型区分（美蒂斯 1s / APT 200ms） */
static uint32_t ctrl_poll_ms(void)
{
    return (nvs_config_get()->ctrl_type == CTRL_TYPE_APT) ? CTRL_POLL_MS_APT
                                                          : CTRL_POLL_MS_MEIDISI;
}

static void set_state(ctrl_state_t st, const char *text)
{
    s_state = st;
    if (text) {
        strncpy(s_state_text, text, sizeof(s_state_text) - 1);
        s_state_text[sizeof(s_state_text) - 1] = '\0';
    }
}

/* ---------------- 通知 → 解析 ---------------- */

/* 各品牌的默认母线电流极性（ctrl_cur_dir = 自动 时用）。
 *   美蒂斯：0x7E 在协议里是**大端无符号幅值**（没有方向位），方向只能由现场判定 ——
 *     2026-10-09 用户实拍确认：保护板断开时屏幕上显示的就是控制器电流，
 *     但放电被画成了充电、功率条也朝充电走 ⇒ 原始值为正 = 放电。
 *   APT：+2..3 是 s16（协议带符号），但哪边是放电**尚未实车验证** → 先按同一默认，
 *     反了的话在网页"控制器电流方向"里切到"正=充电"即可，不必改固件。 */
static uint8_t ctrl_cur_default_dir(uint8_t type)
{
    (void)type;
    return CTRL_CUR_POS_DISCH;
}

/** 把控制器母线电流换算到**本项目统一约定**：+充电 / −放电（见 bms_comm.h）。
 *  只在这里换算一次，下游（三格电流/功率卡片、功率条、离线兜底）就都与 BMS 同号了。 */
static float ctrl_cur_signed(float raw_a)
{
    const app_config_t *cfg = nvs_config_get();
    uint8_t dir = cfg->ctrl_cur_dir;
    if (dir == CTRL_CUR_AUTO) dir = ctrl_cur_default_dir(cfg->ctrl_type);
    return (dir == CTRL_CUR_POS_DISCH) ? -raw_a : raw_a;
}

static void update_from_status(const meidisi_status_t *st)
{
    const app_config_t *cfg = nvs_config_get();
    if (xSemaphoreTake(s_data_mtx, pdMS_TO_TICKS(50)) != pdTRUE) {
        s_diag.update_drop++;      /* 丢整帧是要能看见的，不是 return 了就当没发生 */
        return;
    }
    s_data.rpm        = st->rpm;
    s_data.speed_kmh  = meidisi_speed_kmh(st->rpm, cfg->wheel_mm);
    s_data.gear       = st->gear;
    meidisi_gear_str(st->gear, s_data.gear_str, sizeof(s_data.gear_str));
    s_data.vbus       = st->vbus_raw * 0.5f;
    s_data.ibus       = ctrl_cur_signed(st->ibus_raw / 16.0f);   /* 见 ctrl_cur_signed */
    s_data.power_w    = s_data.vbus * s_data.ibus;
    s_data.throttle_v = st->throttle_raw * 0.02f;
    s_data.phase_a    = st->phase_i_raw / 16.0f;
    s_data.t_ctrl     = (float)st->t_ctrl_raw - 50.0f;
    s_data.t_motor    = (float)st->t_motor_raw - 50.0f;
    s_data.faults     = st->faults;
    memcpy(s_data.status_hex, st->status_hex, sizeof(s_data.status_hex));
    s_data.online     = true;
    s_data.age_ms     = 0;
    xSemaphoreGive(s_data_mtx);
    s_last_update_ms  = now_ms();
}

/** 组帧器回调（NimBLE 主机回调上下文：只做解析+存数据，不发 GATT 过程） */
static void on_frame(const uint8_t *frame, size_t len, void *user)
{
    (void)user;
    uint8_t code, module;
    const uint8_t *data;
    size_t dlen;
    if (!meidisi_parse(frame, len, &code, &module, &data, &dlen)) return;

    s_last_frame_ms = now_ms();
    s_diag.frames++;
    if (code == (uint8_t)(MEIDISI_CMD_READ + 0x80)) {
        meidisi_status_t st;
        if (meidisi_parse_values(data, dlen, &st) > 0) update_from_status(&st);
    }
}

/* ---------------- APT 状态入库 / 组帧器回调 ---------------- */

static void update_from_status_apt(const apt_status_t *st)
{
    const app_config_t *cfg = nvs_config_get();
    if (xSemaphoreTake(s_data_mtx, pdMS_TO_TICKS(50)) != pdTRUE) {
        s_diag.update_drop++;               /* 整帧数据丢弃，必须有痕迹 */
        return;
    }

    /* 转速带符号（负=反转），显示/里程取绝对值 */
    uint16_t rpm = (uint16_t)(st->rpm < 0 ? -(int32_t)st->rpm : st->rpm);

    s_data.rpm       = rpm;
    /* 轮系换算与协议无关：速度 = (wheel_mm/1e6)·π·rpm·60（同美蒂斯的换算函数） */
    s_data.speed_kmh = meidisi_speed_kmh(rpm, cfg->wheel_mm);

    uint8_t g = apt_gear_num(st->gear_byte);
    s_data.gear = g;
    snprintf(s_data.gear_str, sizeof(s_data.gear_str), "%u", (unsigned)g);

    s_data.vbus       = (float)st->voltage_dv * 0.1f;      /* 电压 ÷10 → V */
    s_data.ibus       = ctrl_cur_signed((float)st->bus_current_da * 0.1f);  /* ÷10 + 定向 */
    s_data.power_w    = s_data.vbus * s_data.ibus;
    s_data.throttle_v = (float)st->throttle_cv * 0.01f;    /* 油门电压 ÷100 → V */
    s_data.phase_a    = (float)st->phase_i_da * 0.1f;      /* 相线峰值电流 ÷10 → A */
    s_data.t_ctrl     = (float)st->t_ctrl_raw  - (float)APT_TEMP_OFFSET;   /* −55 */
    s_data.t_motor    = (float)st->t_motor_raw - (float)APT_TEMP_OFFSET;
    s_data.faults     = st->faults;
    s_data.status_hex[0] = '\0';                            /* APT 无状态 hex 字 */
    s_data.online     = true;
    s_data.age_ms     = 0;

    xSemaphoreGive(s_data_mtx);
    s_last_update_ms = now_ms();
}

/** APT 组帧器回调（NimBLE 主机回调上下文：只解析+存数据，不发 GATT 过程） */
static void on_frame_apt(const uint8_t *frame, size_t len, void *user)
{
    (void)user;
    uint8_t cmd, sub;
    const uint8_t *data;
    size_t dlen;
    if (!apt_parse(frame, len, &cmd, &sub, &data, &dlen)) return;

    s_last_frame_ms = now_ms();
    s_diag.frames++;
    if (cmd == APT_CMD_STATUS) {
        apt_status_t st;
        if (apt_parse_status(data, dlen, &st) > 0) update_from_status_apt(&st);
    }
}

/* ---------------- GATT 写 ---------------- */

static void write_frame(const uint8_t *buf, uint16_t len)
{
    if (!s_connected || !s_d.wr_handle) return;
    int rc;
    if (s_d.wr_props & BLE_GATT_CHR_PROP_WRITE) {
        rc = ble_gattc_write_flat(s_conn, s_d.wr_handle, buf, len, NULL, NULL);
    } else {
        rc = ble_gattc_write_no_rsp_flat(s_conn, s_d.wr_handle, buf, len);
    }
    if (rc != 0) ESP_LOGW(TAG, "write rc=%d", rc);
}

#define CTRL_FRAME_MAX        160   /* 容纳任一协议的最大帧（美蒂斯 138 / APT 72） */

static void poll_once(void)
{
    uint8_t frame[CTRL_FRAME_MAX];
    size_t n = 0;
    switch ((ctrl_type_t)nvs_config_get()->ctrl_type) {
    case CTRL_TYPE_APT:
        n = apt_build_status_poll(frame, sizeof(frame));      /* A8 02 01 24 01 1F .. */
        break;
    default:
        n = meidisi_build_state_poll(frame, sizeof(frame));      /* 3F3F 0100 000D .. */
        break;
    }
    if (n) write_frame(frame, (uint16_t)n);
}

/* ---------------- GATT 发现（阻塞式，任务上下文调用） ---------------- */

static bool gatt_wait(void)
{
    if (xSemaphoreTake(s_gatt_sem, pdMS_TO_TICKS(6000)) != pdTRUE) {
        s_gatt_rc = BLE_HS_ETIMEOUT;
        return false;
    }
    return s_gatt_rc == 0;
}

static int svc_cb(uint16_t conn_handle, const struct ble_gatt_error *error,
                  const struct ble_gatt_svc *service, void *arg)
{
    (void)conn_handle; (void)arg;
    if (error->status == 0 && service) {
        if (s_d.n_svc < MAX_SVC) {
            s_d.svc_start[s_d.n_svc] = service->start_handle;
            s_d.svc_end[s_d.n_svc]   = service->end_handle;
            s_d.n_svc++;
        }
    } else if (error->status == BLE_HS_EDONE) {
        s_gatt_rc = 0;
        xSemaphoreGive(s_gatt_sem);
    } else if (error->status != 0) {
        s_gatt_rc = error->status;
        xSemaphoreGive(s_gatt_sem);
    }
    return 0;
}

static int chr_cb(uint16_t conn_handle, const struct ble_gatt_error *error,
                  const struct ble_gatt_chr *chr, void *arg)
{
    (void)conn_handle; (void)arg;
    if (error->status == 0 && chr) {
        uint16_t u = ble_uuid_u16(&chr->uuid.u);
        uint8_t  p = chr->properties;
        bool can_wr = (p & (BLE_GATT_CHR_PROP_WRITE | BLE_GATT_CHR_PROP_WRITE_NO_RSP)) != 0;
        bool can_nt = (p & (BLE_GATT_CHR_PROP_NOTIFY | BLE_GATT_CHR_PROP_INDICATE)) != 0;

        /* 【新】优先记录"既写又通知"的同一特征（APT 就是这种；美蒂斯也兼容） */
        if (can_wr && can_nt && !s_d.combined_found) {
            s_d.combined_handle  = chr->val_handle;
            s_d.combined_uuid    = u;
            s_d.combined_props   = p;
            s_d.combined_svc_end = s_d.cur_end;
            s_d.combined_found   = true;
        }
        if (can_wr && !s_d.wr_found) {
            s_d.wr_handle = chr->val_handle;
            s_d.wr_uuid   = u;
            s_d.wr_props  = p;
            s_d.wr_found  = true;
        }
        if ((p & BLE_GATT_CHR_PROP_NOTIFY) && !s_d.ntf_found) {
            s_d.ntf_handle = chr->val_handle;
            s_d.ntf_uuid   = u;
            s_d.ntf_props  = p;
            s_d.ntf_svc_end = s_d.cur_end;
            s_d.ntf_found  = true;
        }
    } else if (error->status == BLE_HS_EDONE) {
        s_gatt_rc = 0;
        xSemaphoreGive(s_gatt_sem);
    } else if (error->status != 0) {
        s_gatt_rc = error->status;
        xSemaphoreGive(s_gatt_sem);
    }
    return 0;
}

static int dsc_cb(uint16_t conn_handle, const struct ble_gatt_error *error,
                  uint16_t chr_val_handle, const struct ble_gatt_dsc *dsc, void *arg)
{
    (void)conn_handle; (void)chr_val_handle; (void)arg;
    if (error->status == 0 && dsc) {
        /* CCCD = 0x2902 */
        if (ble_uuid_u16(&dsc->uuid.u) == 0x2902 && !s_d.ntf_cccd) {
            s_d.ntf_cccd = dsc->handle;
        }
    } else if (error->status == BLE_HS_EDONE) {
        s_gatt_rc = 0;
        xSemaphoreGive(s_gatt_sem);
    } else if (error->status != 0) {
        s_gatt_rc = error->status;
        xSemaphoreGive(s_gatt_sem);
    }
    return 0;
}

static int mtu_cb(uint16_t conn_handle, const struct ble_gatt_error *error,
                  uint16_t mtu, void *arg)
{
    (void)conn_handle; (void)arg;
    if (error->status == 0) ESP_LOGI(TAG, "MTU = %u", (unsigned)mtu);
    s_gatt_rc = 0;
    xSemaphoreGive(s_gatt_sem);
    return 0;
}

static void gatt_exchange_mtu(void)
{
    if (ble_gattc_exchange_mtu(s_conn, mtu_cb, NULL) == 0) gatt_wait();
}

/** 发现 + 订阅。成功返回 ESP_OK。 */
static esp_err_t ctrl_discover(void)
{
    memset(&s_d, 0, sizeof(s_d));

    if (ble_gattc_disc_all_svcs(s_conn, svc_cb, NULL) != 0) return ESP_FAIL;
    if (!gatt_wait()) { ESP_LOGW(TAG, "svc disc fail"); return ESP_FAIL; }

    for (int i = 0; i < s_d.n_svc; i++) {
        if (s_d.wr_found && s_d.ntf_found) break;
        s_d.cur_end = s_d.svc_end[i];
        if (ble_gattc_disc_all_chrs(s_conn, s_d.svc_start[i], s_d.svc_end[i], chr_cb, NULL) != 0)
            continue;
        gatt_wait();
    }

    /* 优先用"写+通知同一特征"（APT 的通道形态；美蒂斯若有会更好） */
    if (s_d.combined_found) {
        s_d.wr_found = s_d.ntf_found = true;
        s_d.wr_handle = s_d.ntf_handle = s_d.combined_handle;
        s_d.wr_uuid   = s_d.ntf_uuid   = s_d.combined_uuid;
        s_d.wr_props  = s_d.ntf_props  = s_d.combined_props;
        s_d.ntf_svc_end = s_d.combined_svc_end;
    }

    if (!s_d.wr_found || !s_d.ntf_found) {
        ESP_LOGW(TAG, "channel missing: wr=%d ntf=%d (svc=%d)",
                 (int)s_d.wr_found, (int)s_d.ntf_found, s_d.n_svc);
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "channels: wr=0x%04X(props 0x%02X) ntf=0x%04X(props 0x%02X)%s",
             s_d.wr_uuid, s_d.wr_props, s_d.ntf_uuid, s_d.ntf_props,
             s_d.combined_found ? "(同一特征)" : "");

    /* 订阅通知：找 CCCD 写 0x0001；缺 CCCD 则盲写 N+1（同 bms_comm 对廉价模块的做法） */
    if (ble_gattc_disc_all_dscs(s_conn, s_d.ntf_handle, s_d.ntf_svc_end, dsc_cb, NULL) == 0)
        gatt_wait();

    uint16_t cccd = s_d.ntf_cccd ? s_d.ntf_cccd : (uint16_t)(s_d.ntf_handle + 1);
    uint8_t  en[2] = { 0x01, 0x00 };
    int rc = ble_gattc_write_flat(s_conn, cccd, en, sizeof(en), NULL, NULL);
    ESP_LOGI(TAG, "subscribe CCCD=0x%04X rc=%d%s", cccd, rc,
             s_d.ntf_cccd ? "" : "(盲写N+1)");

    s_diag.notify_handle = s_d.ntf_handle;
    s_diag.write_handle  = s_d.wr_handle;
    s_diag.notify_uuid   = s_d.ntf_uuid;
    s_diag.write_uuid    = s_d.wr_uuid;
    s_diag.notify_props  = s_d.ntf_props;
    s_diag.write_props   = s_d.wr_props;
    return ESP_OK;
}

/* ---------------- 连接 ---------------- */

static int ctrl_gap_cb(struct ble_gap_event *ev, void *arg);

static int direct_connect(const uint8_t mac[6], uint8_t addr_type)
{
    struct ble_gap_conn_params params = {
        .scan_itvl = 0x0010,
        .scan_window = 0x0010,
        .itvl_min = CTRL_ITVL_MIN,
        .itvl_max = CTRL_ITVL_MAX,
        .latency = 0,
        .supervision_timeout = CTRL_SUPV,
        .min_ce_len = 0,
        .max_ce_len = 0,
    };
    ble_addr_t addr;
    memset(&addr, 0, sizeof(addr));
    addr.type = addr_type;
    memcpy(addr.val, mac, 6);
    int rc = ble_gap_connect(bms_comm_own_addr_type(), &addr, CTRL_CONN_TIMEOUT_MS,
                             &params, ctrl_gap_cb, NULL);
    if (rc != 0) ESP_LOGE(TAG, "direct connect rc=%d", rc);
    return rc;
}

static bool wait_connected(uint32_t timeout_ms)
{
    uint32_t t0 = now_ms();
    /* ★ 必须放行两种情况：
       - 正常模式：s_run=true
       - 配置模式的连接测试：s_run=false（只 init 没 start），靠 s_testing 放行
       ⚠ 曾漏掉后者 → 测试里这个循环一次都不进、直接返回 false，
         于是"控制器连接测试"**永远**报"连不上控制器"（与真实连接无关）。 */
    while ((s_run || s_testing) && !s_connected && (now_ms() - t0) < timeout_ms) {
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    return s_connected;
}

/** 按"记住的地址类型 → 另一种"依次尝试连接，成功就把类型记住（存 NVS）。
 *  为什么需要：部分控制器用**随机地址**广播，用 PUBLIC 连必然失败；
 *  而扫描接口没把地址类型带出来，所以这里两种都试一遍并学习。 */
static bool connect_addr_learned(const uint8_t mac[6])
{
    const app_config_t *cfg = nvs_config_get();
    uint8_t first  = (cfg->ctrl_addr_type <= 1) ? cfg->ctrl_addr_type : (uint8_t)BLE_ADDR_PUBLIC;
    uint8_t second = (first == BLE_ADDR_PUBLIC) ? (uint8_t)BLE_ADDR_RANDOM
                                                : (uint8_t)BLE_ADDR_PUBLIC;

    for (int i = 0; i < 2; i++) {
        uint8_t t = (i == 0) ? first : second;
        if (direct_connect(mac, t) == 0 &&
            wait_connected(CTRL_CONN_TIMEOUT_MS + 2000)) {
            if (t != cfg->ctrl_addr_type) {
                nvs_config_edit()->ctrl_addr_type = t;      /* 记住，下次直接用它 */
                if (nvs_config_save() == ESP_OK)
                    ESP_LOGW(TAG, "记住控制器地址类型 = %s",
                             t == BLE_ADDR_PUBLIC ? "PUBLIC" : "RANDOM");
            }
            return true;
        }
        ESP_LOGW(TAG, "connect failed (addr type %s)",
                 t == BLE_ADDR_PUBLIC ? "PUBLIC" : "RANDOM");
    }
    return false;
}

static bool wait_disconnected(uint32_t timeout_ms)
{
    uint32_t t0 = now_ms();
    while (s_connected && (now_ms() - t0) < timeout_ms) {
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    return !s_connected;
}

static void conn_terminate(void)
{
    if (s_conn != BLE_HS_CONN_HANDLE_NONE) {
        ble_gap_terminate(s_conn, BLE_ERR_REM_USER_CONN_TERM);
    }
}

static int ctrl_gap_cb(struct ble_gap_event *ev, void *arg)
{
    (void)arg;
    switch (ev->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (ev->connect.status == 0) {
            s_conn = ev->connect.conn_handle;
            s_connected = true;
            s_last_ntf_ms = s_last_frame_ms = now_ms();
            /* ★ 组帧缓冲必须清空：上一段连接留下的半帧会被接到这一段的开头，
               表现是"重连后头几帧解析不出来"。缓冲只由通知回调碰，和这里同线程，
               所以在回调里重置是安全的；诊断计数**不**清（要的是开机以来累计）。 */
            meidisi_framer_reset(&s_framer);
            apt_framer_reset(&s_framer_apt);
            ESP_LOGI(TAG, "controller connected, handle=%d", s_conn);
        } else {
            ESP_LOGW(TAG, "controller connect failed %d", ev->connect.status);
            s_connected = false;
            s_diag.conn_fail++;
            s_diag.last_disc_reason = ev->connect.status;
            xSemaphoreGive(s_conn_sem);
        }
        break;

    case BLE_GAP_EVENT_DISCONNECT:
        ESP_LOGW(TAG, "controller disconnected %d", ev->disconnect.reason);
        s_connected = false;
        s_conn = BLE_HS_CONN_HANDLE_NONE;
        s_diag.disc_count++;
        s_diag.last_disc_reason = ev->disconnect.reason;
        xSemaphoreGive(s_conn_sem);
        break;

    case BLE_GAP_EVENT_NOTIFY_RX: {
        uint16_t len = OS_MBUF_PKTLEN(ev->notify_rx.om);
        uint8_t buf[512];
        if (len > sizeof(buf)) {
            /* 以前这里静默 break：现场只看到"通知数在涨但没有数据"，谁都猜不到是这条 */
            s_diag.ntf_oversize++;
            ESP_LOGW(TAG, "notify too long %u > %u, dropped", (unsigned)len,
                     (unsigned)sizeof(buf));
            break;
        }
        ble_hs_mbuf_to_flat(ev->notify_rx.om, buf, len, NULL);
        s_last_ntf_ms = now_ms();
        s_diag.notify_rx++;
        /* 只喂组帧器，判定/解析在组帧器回调里完成；不在此发起任何 GATT 过程 */
        if (nvs_config_get()->ctrl_type == CTRL_TYPE_APT) {
            apt_framer_feed(&s_framer_apt, buf, len, on_frame_apt, NULL);
            s_diag.csum_err = s_framer_apt.csum_err;
        } else {
            meidisi_framer_feed(&s_framer, buf, len, on_frame, NULL);
            s_diag.crc_err = s_framer.crc_err;
        }
        break;
    }

    default:
        break;
    }
    return 0;
}

/* ---------------- 主任务 ---------------- */

/** 正常模式：连一次并保持；返回后由调用方退避重试 */
static void run_connected_loop(void)
{
    set_state(CTRL_STATE_CONNECTING, "控制器已连接，读取数据...");
    gatt_exchange_mtu();
    if (ctrl_discover() != ESP_OK) {
        s_diag.last_disc_reason = BLE_HS_ENOTSUP;
        conn_terminate();
        wait_disconnected(3000);
        return;
    }
    s_diag.conn_ok++;

    bool online_reported = false;
    uint32_t last_poll = 0;
    while (s_run && s_connected) {
        uint32_t now = now_ms();
        if (now - last_poll >= ctrl_poll_ms()) {
            last_poll = now;
            poll_once();
        }

        bool online;
        xSemaphoreTake(s_data_mtx, portMAX_DELAY);
        online = s_data.online && (now - s_last_update_ms) < CTRL_DATA_TIMEOUT_MS;
        s_data.online = online;
        s_data.age_ms = s_last_update_ms ? (now - s_last_update_ms) : 0xFFFFFFFFu;
        xSemaphoreGive(s_data_mtx);

        if (online && !online_reported) {
            online_reported = true;
            set_state(CTRL_STATE_ONLINE, "控制器在线");
            ESP_LOGI(TAG, "controller online (frames=%u notify=%u)",
                     (unsigned)s_diag.frames, (unsigned)s_diag.notify_rx);
        }

        uint32_t act = (s_last_ntf_ms > s_last_frame_ms) ? s_last_ntf_ms : s_last_frame_ms;
        if (now - act >= CTRL_LINK_SILENCE_MS) {
            ESP_LOGW(TAG, "controller link silent %us -> reconnect",
                     (unsigned)((now - act) / 1000));
            set_state(CTRL_STATE_CONNECTING, "控制器无响应，重连...");
            conn_terminate();
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    wait_disconnected(3000);
}

/** 配置模式的一次性测试：连接 → 发现 → 读一帧 → 结束 */
static void ctrl_test_run(void)
{
    const app_config_t *cfg = nvs_config_get();
    s_diag.test_step = 1;
    s_diag.test_result = CTRL_TEST_RUNNING;
    s_diag.notify_rx = 0;
    s_diag.frames = 0;

    if (!cfg->ctrl_mac_valid) {
        /* 配置模式要求先在网页扫描并选中控制器（正常模式只直连不扫描） */
        s_diag.test_result = CTRL_TEST_ERR_NOCONF;
        s_diag.test_step = 4;
        set_state(CTRL_STATE_IDLE, "未选择控制器");
        return;
    }

    set_state(CTRL_STATE_CONNECTING, "连接控制器中...");
    if (!connect_addr_learned(cfg->ctrl_mac)) {
        s_diag.test_result = CTRL_TEST_ERR_CONNECT;
        s_diag.test_step = 4;
        set_state(CTRL_STATE_ERROR, "控制器连接失败");
        wait_disconnected(1000);
        return;
    }

    s_diag.test_step = 2;
    gatt_exchange_mtu();
    if (ctrl_discover() != ESP_OK) {
        s_diag.test_result = CTRL_TEST_ERR_GATT;
        s_diag.test_step = 4;
        set_state(CTRL_STATE_ERROR, "未找到控制器数据通道");
        conn_terminate();
        wait_disconnected(3000);
        return;
    }

    s_diag.test_step = 3;
    uint32_t t0 = now_ms();
    uint32_t frames0 = s_diag.frames;
    uint32_t last_poll = 0;
    while (s_connected && (now_ms() - t0) < 8000) {
        uint32_t now = now_ms();
        if (now - last_poll >= ctrl_poll_ms()) { last_poll = now; poll_once(); }
        if (s_diag.frames > frames0) break;
        vTaskDelay(pdMS_TO_TICKS(100));
    }

    s_diag.test_result = (s_diag.frames > frames0) ? CTRL_TEST_OK : CTRL_TEST_ERR_NODATA;
    s_diag.test_step = 4;
    set_state(s_diag.test_result == CTRL_TEST_OK ? CTRL_STATE_ONLINE : CTRL_STATE_ERROR,
              s_diag.test_result == CTRL_TEST_OK ? "控制器测试通过" : "通道正常但无数据");

    conn_terminate();
    wait_disconnected(3000);
}

static void ctrl_task(void *arg)
{
    (void)arg;
    while (1) {
        if (s_test_req) {
            s_test_req = false;
            s_testing = true;          /* 放行 wait_connected（配置模式下 s_run=false） */
            ctrl_test_run();
            s_testing = false;
            continue;
        }
        if (!s_run) {
            vTaskDelay(pdMS_TO_TICKS(200));
            continue;
        }

        const app_config_t *cfg = nvs_config_get();
        if (cfg->ctrl_type == CTRL_TYPE_NONE) {
            set_state(CTRL_STATE_IDLE, "未配置控制器");
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }
        if (!cfg->ctrl_mac_valid) {
            set_state(CTRL_STATE_IDLE, "控制器未选设备");
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }

        set_state(CTRL_STATE_CONNECTING, "连接控制器中...");
        if (!connect_addr_learned(cfg->ctrl_mac)) {
            vTaskDelay(pdMS_TO_TICKS(2000));
            continue;
        }
        run_connected_loop();
        vTaskDelay(pdMS_TO_TICKS(500));
    }
}

/* ---------------- 对外接口 ---------------- */

bool ctrl_comm_selftest(void)
{
    bool ok = true;
    if (!meidisi_selftest()) { ESP_LOGE(TAG, "美蒂斯协议自检失败（请求帧/解析可能不对）"); ok = false; }
    if (!apt_selftest())  { ESP_LOGE(TAG, "APT 协议自检失败（帧格式/校验表可能不对）"); ok = false; }
    return ok;
}

esp_err_t ctrl_comm_init(void)
{
    if (s_inited) return ESP_OK;
    s_conn_sem = xSemaphoreCreateBinary();
    s_gatt_sem = xSemaphoreCreateBinary();
    s_data_mtx = xSemaphoreCreateMutex();
    if (!s_conn_sem || !s_gatt_sem || !s_data_mtx) return ESP_ERR_NO_MEM;
    meidisi_framer_reset(&s_framer);
    apt_framer_reset(&s_framer_apt);
    memset(&s_data, 0, sizeof(s_data));
    s_data.age_ms = 0xFFFFFFFFu;
    s_inited = true;

    if (!ctrl_comm_selftest()) {
        /* 具体是哪个协议挂的由 ctrl_comm_selftest() 自己打，这里不再重复归因。
           （旧文案写成"美蒂斯协议自检失败/OK"，但它其实覆盖美蒂斯 + APT 两套，
             APT 挂的时候日志会让人去查美蒂斯 —— 归因错误比没日志更坏。） */
        ESP_LOGE(TAG, "controller protocol selftest FAILED → 控制器功能不可信（见上一条具体协议）");
    } else {
        ESP_LOGI(TAG, "controller protocol selftest OK (meidisi + apt)");
    }

    if (xTaskCreate(ctrl_task, "ctrl_ble", 4096, NULL, 4, &s_task) != pdPASS) {
        s_inited = false;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t ctrl_comm_start(void)
{
    if (!s_inited) return ESP_ERR_INVALID_STATE;
    s_run = true;
    return ESP_OK;
}

esp_err_t ctrl_comm_stop(void)
{
    s_run = false;
    if (s_connected) {
        conn_terminate();
        wait_disconnected(2000);
    }
    return ESP_OK;
}

void ctrl_comm_get_data(ctrl_data_t *out)
{
    if (!out) return;
    if (!s_inited) { memset(out, 0, sizeof(*out)); out->age_ms = 0xFFFFFFFFu; return; }
    xSemaphoreTake(s_data_mtx, portMAX_DELAY);
    *out = s_data;
    if (s_last_update_ms) {
        uint32_t age = now_ms() - s_last_update_ms;
        out->age_ms = age;
        out->online = (age < CTRL_DATA_TIMEOUT_MS);
    }
    xSemaphoreGive(s_data_mtx);
}

ctrl_state_t ctrl_comm_get_state(void) { return s_state; }
const char  *ctrl_comm_get_state_text(void) { return s_state_text; }

bool ctrl_comm_online(void)
{
    ctrl_data_t d;
    ctrl_comm_get_data(&d);
    return d.online;
}

esp_err_t ctrl_comm_test_start(void)
{
    if (!s_inited) return ESP_ERR_INVALID_STATE;
    if (s_test_req) return ESP_ERR_INVALID_STATE;
    s_test_req = true;
    return ESP_OK;
}

void ctrl_comm_get_diag(ctrl_diag_t *out)
{
    if (!out) return;
    *out = s_diag;
    out->state = (int)s_state;
    strncpy(out->text, s_state_text, sizeof(out->text) - 1);
    out->text[sizeof(out->text) - 1] = '\0';
    uint16_t wh = nvs_config_get()->wheel_mm;
    out->wheel_mm_lo = (uint8_t)(wh & 0xFF);
    out->wheel_mm_hi = (uint8_t)(wh >> 8);
    out->addr_type   = nvs_config_get()->ctrl_addr_type;
    if (s_last_update_ms) out->age_ms = now_ms() - s_last_update_ms;
    else                  out->age_ms = 0xFFFFFFFFu;
}
