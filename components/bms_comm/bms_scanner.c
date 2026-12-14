/**
 * bms_scanner — BLE 扫描结果收集（Web 配置界面用）
 *
 * 配置模式下连接管理器已停止，本模块独立启动一轮扫描并收集结果；
 * 正常模式下连接管理器扫描时也会顺带把结果喂给本模块。
 */
#include "bms_comm.h"

#include <string.h>
#include <strings.h>
#include <stdio.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "host/ble_hs.h"
#include "host/ble_gap.h"

static const char *TAG = "bms_scanner";

#define SCAN_MAX_ITEMS    48
/* 2026-10-09：占空比提到 100%（30/30ms）后 10s 足够扫全；
   旧参数 30/50ms 只有 60% 占空比，会漏掉不少广播 → 用户体感"搜得慢、搜不全"。 */
#define SCAN_DURATION_MS  10000

static bms_scan_item_t s_items[SCAN_MAX_ITEMS];
static int             s_count;
static bool            s_running;
static int64_t         s_start_ms;
static SemaphoreHandle_t s_mtx;

static int scanner_gap_cb(struct ble_gap_event *ev, void *arg)
{
    if (ev->type == BLE_GAP_EVENT_DISC) {
        bms_scanner_on_disc(&ev->disc);
    } else if (ev->type == BLE_GAP_EVENT_DISC_COMPLETE) {
        /* 扫描窗口到点（控制器侧自己停的）：这里落状态。
           以前只有网页轮询 is_running() 才会 cancel —— 页面一关就一直占着射频扫。 */
        s_running = false;
        ESP_LOGI(TAG, "scan window done (%dms), %d devices", SCAN_DURATION_MS, s_count);
    }
    return 0;
}

/* ---------------- MAC 字节序统一转换（全项目唯一入口） ----------------
 *
 * ⚠ 详见 bms_comm.h 里的约定说明。核心：NimBLE 的 addr.val[] 是**小端**
 *   （线上先发最低字节），而字符串必须按**大端**给用户看/给用户填。
 *   所以两个方向都要做倒序，任何一处漏了都会导致 memcmp 永远不相等。
 */
void bms_mac_to_str(const uint8_t val[6], char *out)
{
    /* 小端 val → 大端字符串：必须倒序 */
    snprintf(out, 18, "%02X:%02X:%02X:%02X:%02X:%02X",
             val[5], val[4], val[3], val[2], val[1], val[0]);
}

bool bms_mac_from_str(const char *str, uint8_t val[6])
{
    unsigned m[6];
    if (!str || sscanf(str, "%02X:%02X:%02X:%02X:%02X:%02X",
                       &m[0], &m[1], &m[2], &m[3], &m[4], &m[5]) != 6) {
        return false;
    }
    /* 大端字符串 → 小端 val：同样倒序，与 bms_mac_to_str 严格互逆 */
    for (int i = 0; i < 6; i++) val[i] = (uint8_t)m[5 - i];
    return true;
}

void bms_scanner_on_disc(const struct ble_gap_disc_desc *desc)
{
    if (!s_running) return;

    /* 解析广播名 */
    char name[32] = {0};
    bool has_name = false;
    struct ble_hs_adv_fields fields;
    if (ble_hs_adv_parse_fields(&fields, desc->data, desc->length_data) == 0 &&
        fields.name_len > 0) {
        int n = fields.name_len < 31 ? fields.name_len : 31;
        memcpy(name, fields.name, n);
        name[n] = '\0';
        has_name = true;
    }

    if (!s_mtx) return;
    if (xSemaphoreTake(s_mtx, pdMS_TO_TICKS(50)) != pdTRUE) return;

    /* 按 MAC 去重，保留最强信号 */
    int idx = -1;
    for (int i = 0; i < s_count; i++) {
        if (memcmp(s_items[i].mac, desc->addr.val, 6) == 0) { idx = i; break; }
    }
    if (idx < 0 && s_count < SCAN_MAX_ITEMS) {
        idx = s_count++;
    }
    if (idx < 0) {
        /* ★ 列表已满：挤掉**信号最弱**的那条（新设备更强才顶替）。
           旧版直接丢弃新设备 → 目标设备排在满了之后永远进不来。 */
        int weak = 0;
        for (int i = 1; i < s_count; i++) {
            if (s_items[i].rssi < s_items[weak].rssi) weak = i;
        }
        if (desc->rssi > s_items[weak].rssi) {
            idx = weak;
            /* 顶替过来的是**另一台设备**：名字/类型必须一起清掉。
               否则下面 `if (has_name)` 不成立时，这条会挂着上一台设备的名字 ——
               用户"按名字挑设备"，写进配置的却是别的 MAC（这种错配极难查）。 */
            s_items[weak].name[0]  = '\0';
            s_items[weak].has_name = false;
            s_items[weak].type[0]  = '\0';
        }
    }
    if (idx >= 0) {
        bms_scan_item_t *it = &s_items[idx];
        memcpy(it->mac, desc->addr.val, 6);
        if (has_name) {
            /* 手动限长拷贝，避免 v6 编译器 stringop-truncation 警告 */
            size_t nl = strlen(name);
            if (nl > sizeof(it->name) - 1) nl = sizeof(it->name) - 1;
            memcpy(it->name, name, nl);
            it->name[nl] = '\0';
            it->has_name = true;
        }
        it->rssi = desc->rssi;
        /* 含广播服务 UUID 判断（JBD 广播 0xFF00） */
        bms_comm_guess_type_ex(desc, it->type);
    }

    xSemaphoreGive(s_mtx);
}

/** 清空已收集的结果（配置页"清空"按钮；扫描期间也可调用） */
void bms_scanner_clear(void)
{
    if (!s_mtx) return;
    if (xSemaphoreTake(s_mtx, pdMS_TO_TICKS(100)) != pdTRUE) return;
    s_count = 0;
    memset(s_items, 0, sizeof(s_items));
    xSemaphoreGive(s_mtx);
}

esp_err_t bms_scanner_start(void)
{
    if (!s_mtx) s_mtx = xSemaphoreCreateMutex();

    if (xSemaphoreTake(s_mtx, pdMS_TO_TICKS(100)) != pdTRUE) {
        /* 拿不到锁就明确失败：以前会继续往下走（起 disc 但 s_running 没置真），
           结果 on_disc 因 !s_running 直接 return —— 表现为"点了扫描永远空表"且无任何线索 */
        ESP_LOGW(TAG, "scanner busy (lock timeout)");
        return ESP_ERR_TIMEOUT;
    }
    /* ★ 不再清空结果：**多次扫描累积**。
       旧版每次点扫描都 s_count=0，附近的设备多于一次能扫完的数量时，
       用户必须反复点、每次看到的还是前一批 —— 就是"搜了几次才搜出想要的"。
       需要清空请调用 bms_scanner_clear()（网页上有"清空"按钮）。 */
    s_running = true;
    s_start_ms = esp_timer_get_time() / 1000;
    xSemaphoreGive(s_mtx);

    ble_gap_disc_cancel();
    struct ble_gap_disc_params params = {
        .itvl = 0x30,          /* 30ms */
        .window = 0x30,        /* = itvl → **100% 占空比**（旧 0x30/0x50 只有 60%） */
        .filter_policy = 0,
        .limited = 0,
        .passive = 0,
        .filter_duplicates = 0,
    };
    /* ★ 时长交给控制器（毫秒），不要 BLE_HS_FOREVER：
       旧写法只有网页轮询 is_running() 时才会去 cancel，用户扫完直接关页面 → 射频一直占着扫描。 */
    int rc = ble_gap_disc(bms_comm_own_addr_type(), SCAN_DURATION_MS, &params,
                          scanner_gap_cb, NULL);
    if (rc != 0) {
        ESP_LOGE(TAG, "scan start failed: %d", rc);
        s_running = false;
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "Scanning %dms (accumulated list keeps %d entries)",
             SCAN_DURATION_MS, s_count);
    return ESP_OK;
}

void bms_scanner_stop(void)
{
    s_running = false;
    ble_gap_disc_cancel();
}

bool bms_scanner_is_running(void)
{
    if (!s_running) return false;
    if ((esp_timer_get_time() / 1000 - s_start_ms) > SCAN_DURATION_MS) {
        s_running = false;
        ble_gap_disc_cancel();
        return false;
    }
    return true;
}

int bms_scanner_get_results(bms_scan_item_t *out, int max)
{
    int n = 0;
    if (!s_mtx) return 0;
    if (xSemaphoreTake(s_mtx, pdMS_TO_TICKS(100)) != pdTRUE) return 0;
    for (int i = 0; i < s_count && n < max; i++) {
        out[n++] = s_items[i];
    }
    xSemaphoreGive(s_mtx);

    /* ★ 按信号强度降序返回：累积是**插入顺序**，而调用方只取前 max 条
       （网页取 40，扫描器可存 48）。不排序的话，一个很近的目标可能仅仅因为
       "登记得晚"被截掉 —— 那正是这次改动要解决的"搜不到"残留。 */
    for (int i = 1; i < n; i++) {            /* n ≤ 48，插入排序足够 */
        bms_scan_item_t key = out[i];
        int j = i - 1;
        while (j >= 0 && out[j].rssi < key.rssi) { out[j + 1] = out[j]; j--; }
        out[j + 1] = key;
    }
    return n;
}
