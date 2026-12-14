/**
 * web_interface — WiFi AP 配置模式实现
 *
 * 结构：
 *   1. WiFi SoftAP "CAR-BMS"（开放网络，192.168.4.1）
 *   2. 内置 DNS 应答器（所有域名 → 192.168.4.1，强制门户）
 *   3. HTTP 服务：
 *        GET  /                  嵌入式配置页 index.html
 *        POST /api/login         {pwd} → 会话 Cookie（默认密码 123456）
 *        GET  /api/config        当前配置 JSON
 *        POST /api/save          保存配置（body: 配置 JSON）
 *        POST /api/password      {old, new} 修改登录密码
 *        POST /api/scan          开始 BLE 扫描（结果跨次累积，不清空）
 *        GET  /api/scan          扫描结果 JSON（最多 40 条）
 *        POST /api/scan_stop     停止扫描（选定设备后让出射频，不清结果）
 *        POST /api/scan_clear    清空累积的扫描结果
 *        POST /api/restart       重启设备
 *        POST /api/factory_reset 恢复出厂并重启
 *
 * 已移除原固件的 /auth 授权码端点与锁定逻辑【新功能：去授权】
 */
#include "web_interface.h"
#include "nvs_config.h"
#include "bms_comm.h"
#include "ctrl_comm.h"
#include "range_est.h"        /* 动态续航取证：工况 / 学到的续航率 */
#include "temp_health.h"      /* 温度通道取证：这一路到底有没有接传感器 */

#include <string.h>
#include <stdio.h>
#include <stdlib.h>          /* malloc/free（扫描结果缓冲） */
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_netif.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "cJSON.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "web_config";

/* 嵌入的配置页 */
extern const uint8_t index_html_start[] asm("_binary_index_html_start");
extern const uint8_t index_html_end[]   asm("_binary_index_html_end");

static httpd_handle_t s_httpd;
static bool           s_active;
static TaskHandle_t   s_dns_task;

/* 配置模式"误入保护"用：开机以来**有没有人真正用过**这个配置页。
 * ① 最后一次真正服务了页面/接口的时刻（只在 HTTP 处理函数里打点，0 = 从来没人来过）；
 * ② AP 上现在有没有已关联的客户端 —— 手机从翻设置到连上 Wi-Fi 常常就要几十秒，
 *    只看 ① 会在用户刚连上、还没点开浏览器时把设备重启掉（v2.32 踩过的坑）。 */
static volatile uint32_t s_last_hit_ms;

static void web_note_hit(void)
{
    s_last_hit_ms = (uint32_t)(esp_timer_get_time() / 1000);
}

bool web_interface_has_visit(void)
{
    return s_last_hit_ms != 0;
}

bool web_interface_ap_has_client(void)
{
    wifi_sta_list_t list;
    memset(&list, 0, sizeof(list));
    if (esp_wifi_ap_get_sta_list(&list) != ESP_OK) return false;
    return list.num > 0;              /* 结构是 { sta[], num }，没有 .ap 这层（IDF v6） */
}

/* ---------------- 登录 / 会话：已移除 ----------------
 *
 * 按用户要求去掉设置页的密码功能：配置模式本身已经是「开机连 3 次重启才进得来」的
 * 物理近场操作（见 main.c 的进入条件），再套一层密码只是徒增麻烦 —— 密码忘了反而
 * 连页面都进不去。所以：
 *   - 删除 s_session 令牌与 session_new()/session_valid() 校验
 *   - 删除 /api/login 与 /api/password 两个端点及 h_login()/h_password()
 *   - nvs 里的 web_pwd 键保留不读不用（回滚旧固件时配置不会错乱）
 *
 * 注意：**不要再引入**任何形式的鉴权。若日后确实需要外部可访问的配置页，
 * 应当在 AP 层（WiFi 加密）而不是这里做。
 */

static esp_err_t resp_json(httpd_req_t *req, cJSON *json, int status)
{
    char *p = cJSON_PrintUnformatted(json);
    if (!p) {
        /* 低堆时这里会返回 NULL。以前不判空直接 strlen(p) → 空指针 panic → 整机复位，
           而复位会计入 car_boot/cnt，连撞 3 次就把设备钉在配置模式（现场表现为"莫名进 AP"）。 */
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "oom");
        return ESP_ERR_NO_MEM;
    }
    httpd_resp_set_type(req, "application/json");
    /* 禁止缓存：避免浏览器用旧页面/旧配置覆盖新功能（如 SOC 高电量颜色） */
    httpd_resp_set_hdr(req, "Cache-Control", "no-store, no-cache, must-revalidate");
    /* 不加 CSP：整页都是内联 onclick/onchange，放宽到 'unsafe-inline' 等于没挡（onerror 照样跑）。
       外部可控的广播名改由前端 escName() 转义解决 —— 见 index.html。 */
    if (status != 200) {
        /* 状态码要透传：以前 500 也被发成 400，前端/抓包无法区分"我发错了"与"设备坏了" */
        httpd_resp_set_status(req, status == 401 ? "401 Unauthorized"
                              : status == 500 ? "500 Internal Server Error"
                                              : "400 Bad Request");
    }
    httpd_resp_send(req, p, HTTPD_RESP_USE_STRLEN);
    cJSON_free(p);
    return ESP_OK;
}

static esp_err_t resp_err(httpd_req_t *req, int status, const char *msg)
{
    cJSON *j = cJSON_CreateObject();
    cJSON_AddStringToObject(j, "error", msg);
    esp_err_t e = resp_json(req, j, status);
    cJSON_Delete(j);
    return e;
}

/* 读取 POST body */
static char *read_body(httpd_req_t *req)
{
    int total = req->content_len;
    if (total <= 0 || total > 2048) return NULL;
    char *buf = malloc(total + 1);
    if (!buf) return NULL;
    int received = 0;
    while (received < total) {
        int r = httpd_req_recv(req, buf + received, total - received);
        if (r <= 0) { free(buf); return NULL; }
        received += r;
    }
    buf[total] = '\0';
    return buf;
}

/* ---------------- 配置 JSON ---------------- */

static cJSON *config_to_json(void)
{
    const app_config_t *c = nvs_config_get();
    /* ⚠ 走统一转换：NVS 里存的是小端原始字节，回填给页面必须转成大端字符串，
       否则与扫描列表显示不一致（曾导致"显示的 MAC 和填进去的对不上"）。 */
    char mac[18];
    bms_mac_to_str(c->bms_mac, mac);

    cJSON *j = cJSON_CreateObject();
    cJSON_AddNumberToObject(j, "bms_type", c->bms_type);
    cJSON_AddStringToObject(j, "bms_mac", c->bms_mac_valid ? mac : "");
    cJSON_AddStringToObject(j, "ble_name", c->ble_name_filter);

    /* uint8_t 数组不能强转 int* 用 cJSON_CreateIntArray（会越界读），逐个构造 */
    cJSON *metric = cJSON_CreateArray();
    for (int i = 0; i < 3; i++) cJSON_AddItemToArray(metric, cJSON_CreateNumber(c->metric[i]));
    cJSON_AddItemToObject(j, "metric", metric);
    cJSON *mcolor = cJSON_CreateArray();
    for (int i = 0; i < 3; i++) cJSON_AddItemToArray(mcolor, cJSON_CreateNumber(c->metric_color[i]));
    cJSON_AddItemToObject(j, "metric_color", mcolor);

    cJSON_AddNumberToObject(j, "bottom_d", c->bottom_display);
    cJSON_AddNumberToObject(j, "bcolor", c->bottom_color);
    /* 【新】数值界面底色：card_bg=圆角卡片面板 / scr_bg=卡片外整屏背景。
     * 两者都是 ui_color_id_t 的**底色段**（8..15），Web 端用独立下拉框选。 */
    cJSON_AddNumberToObject(j, "card_bg", c->card_bg_color);
    cJSON_AddNumberToObject(j, "scr_bg",  c->scr_bg_color);
    cJSON_AddNumberToObject(j, "temp_src", c->temp_source);
    cJSON_AddNumberToObject(j, "tmp_g_c", c->temp_green_c);
    cJSON_AddNumberToObject(j, "tmp_y_c", c->temp_yellow_c);

    cJSON_AddNumberToObject(j, "pwr_max_w", c->power_max_w);
    cJSON_AddNumberToObject(j, "pwr_chg_max_w", c->charge_power_max_w);
    cJSON_AddNumberToObject(j, "pwr_dis_base", c->discharge_power_base);
    cJSON_AddNumberToObject(j, "pwr_chg_base", c->charge_power_base);
    cJSON_AddNumberToObject(j, "pwr_y_pct", c->pbar_yellow_pct);
    cJSON_AddNumberToObject(j, "pwr_r_pct", c->pbar_red_pct);
    /* 功率条长度/旁显已改为固定布局（对齐安时框 + MAX/MIN 卡片），不再可配 */

    cJSON_AddNumberToObject(j, "lcd_bright", c->screen_brightness);
    cJSON_AddNumberToObject(j, "lcd_rot180", c->screen_rotate);
    cJSON_AddNumberToObject(j, "scr_h", c->screen_h);
    cJSON_AddNumberToObject(j, "scr_yoff", c->screen_yoff);
    cJSON_AddNumberToObject(j, "boot_anim", c->boot_anim);
    cJSON_AddNumberToObject(j, "cfg_ird", c->cfg_idle_reboot_s);
    cJSON_AddNumberToObject(j, "soc_r_pct", c->soc_red_pct);
    cJSON_AddNumberToObject(j, "soc_y_pct", c->soc_yellow_pct);
    cJSON_AddNumberToObject(j, "soc_ch", c->soc_color_hi);
    cJSON_AddNumberToObject(j, "dlt_g_mv", c->delta_green_mv);
    cJSON_AddNumberToObject(j, "dlt_y_mv", c->delta_yellow_mv);
    cJSON_AddNumberToObject(j, "range_mul", c->range_mul);
    cJSON_AddNumberToObject(j, "range_dyn", c->range_dyn);
    cJSON_AddNumberToObject(j, "ble_dto_ms", c->ble_data_timeout_ms);
    cJSON_AddNumberToObject(j, "ble_txp", c->ble_tx_power);

    /* 【新】控制器（第三方电动车控制器） */
    char cmac[18];
    bms_mac_to_str(c->ctrl_mac, cmac);
    cJSON_AddNumberToObject(j, "ctrl_type", c->ctrl_type);
    cJSON_AddNumberToObject(j, "ctrl_cdir", c->ctrl_cur_dir);
    cJSON_AddStringToObject(j, "ctrl_mac", c->ctrl_mac_valid ? cmac : "");
    cJSON_AddStringToObject(j, "ctrl_name", c->ctrl_name_filter);
    cJSON_AddNumberToObject(j, "wheel_mm", c->wheel_mm);
    cJSON_AddNumberToObject(j, "speed_max", c->speed_max_kmh);
    cJSON_AddNumberToObject(j, "soc_mode", c->soc_mode);
    cJSON_AddNumberToObject(j, "ctrl_ok", c->ctrl_ok);

    /* 【新】速度表分档配色：3 个阈值 + 4 档颜色（前景色） */
    cJSON *sth = cJSON_CreateArray();
    for (int i = 0; i < 3; i++) cJSON_AddItemToArray(sth, cJSON_CreateNumber(c->speed_th[i]));
    cJSON_AddItemToObject(j, "sp_th", sth);
    cJSON *scol = cJSON_CreateArray();
    for (int i = 0; i < 4; i++) cJSON_AddItemToArray(scol, cJSON_CreateNumber(c->speed_color[i]));
    cJSON_AddItemToObject(j, "sp_c", scol);
    return j;
}

static bool num_get(cJSON *j, const char *k, float *out)
{
    cJSON *n = cJSON_GetObjectItem(j, k);
    if (!cJSON_IsNumber(n)) return false;
    *out = (float)n->valuedouble;
    return true;
}

/* 应用配置 JSON（部分字段允许缺省），返回错误消息或 NULL */
/* 解析用的暂存副本：整份合法才 nvs_config_commit() 落到活配置。
   ⚠ 以前是直接往 nvs_config_edit() 返回的**活配置**上逐字段写，再由 nvs_config_save()
   校验并拒绝 —— 拒绝时 RAM 里已经是新（非法）值：屏幕当场按坏值渲染，重启后又"莫名恢复"，
   用户只看到一句"保存失败"，极难归因（而且中途状态会被 UI/BLE 任务读到）。 */
static app_config_t s_pending;

static const char *config_from_json(const char *body)
{
    cJSON *j = cJSON_Parse(body);
    if (!j) return "JSON 解析失败";
    s_pending = *nvs_config_get();          /* 从当前生效配置出发，只覆盖页面发来的字段 */
    app_config_t *c = &s_pending;
    float v;

    /* MAC 先解析并校验，避免"格式不对却已改了别的字段"的半写状态 */
    cJSON *n = cJSON_GetObjectItem(j, "bms_mac");
    bool set_mac = false, clr_mac = false;
    uint8_t mac_new[6];
    if (cJSON_IsString(n) && n->valuestring[0]) {
        /* ⚠ 必须用 bms_mac_from_str（大端字符串 → 小端 val，内部做倒序）。
           曾经这里 sscanf 后**按输入顺序直接存**，与 NimBLE 的小端字节序相反，
           导致 memcmp 永不相等 → 填了正确 MAC 也永远搜不到设备。 */
        if (bms_mac_from_str(n->valuestring, mac_new)) {
            set_mac = true;
        } else if (strcmp(n->valuestring, "clear") == 0) {
            clr_mac = true;
        } else {
            /* 格式不对时必须报错：早先静默保留旧值，页面照样显示"已保存"，
               用户会以为存上了 —— 实际测试仍报"未配置"，很难排查。 */
            cJSON_Delete(j);
            return "MAC 格式应为 AA:BB:CC:DD:EE:FF";
        }
    }

    if (num_get(j, "bms_type", &v))
        c->bms_type = (v >= 2) ? BMS_TYPE_JBD : ((v == 1) ? BMS_TYPE_ANT : BMS_TYPE_JK);

    if (set_mac) {
        memcpy(c->bms_mac, mac_new, 6);
        c->bms_mac_valid = true;
    } else if (clr_mac) {
        c->bms_mac_valid = false;
    }

    n = cJSON_GetObjectItem(j, "ble_name");
    if (cJSON_IsString(n)) {
        strncpy(c->ble_name_filter, n->valuestring, CFG_BLE_FILTER_MAX - 1);
        c->ble_name_filter[CFG_BLE_FILTER_MAX - 1] = '\0';
    }

    cJSON *arr = cJSON_GetObjectItem(j, "metric");
    if (cJSON_IsArray(arr) && cJSON_GetArraySize(arr) == 3)
        for (int i = 0; i < 3; i++) {
            cJSON *e = cJSON_GetArrayItem(arr, i);
            uint8_t mv = (uint8_t)e->valueint;
            if (nvs_config_is_valid_metric(mv)) c->metric[i] = mv;
        }
    arr = cJSON_GetObjectItem(j, "metric_color");
    if (cJSON_IsArray(arr) && cJSON_GetArraySize(arr) == 3)
        for (int i = 0; i < 3; i++) {
            cJSON *e = cJSON_GetArrayItem(arr, i);
            uint8_t cv = (uint8_t)e->valueint;
            if (nvs_config_is_valid_color(cv)) c->metric_color[i] = cv;
        }

    if (num_get(j, "bottom_d", &v) && nvs_config_is_valid_bottom((uint8_t)v))
        c->bottom_display = (uint8_t)v;
    if (num_get(j, "bcolor", &v) && nvs_config_is_valid_color((uint8_t)v))
        c->bottom_color = (uint8_t)v;
    /* 【新】底色必须用 is_valid_bg_color（只认 8..15）而不是 is_valid_color：
       后者会放行 0..7 的前景色，黄/白这类高亮色当底色会让深色文字完全看不清。 */
    if (num_get(j, "card_bg", &v) && nvs_config_is_valid_bg_color((uint8_t)v))
        c->card_bg_color = (uint8_t)v;
    if (num_get(j, "scr_bg", &v) && nvs_config_is_valid_bg_color((uint8_t)v))
        c->scr_bg_color = (uint8_t)v;
    if (num_get(j, "temp_src", &v) && nvs_config_is_valid_temp_source((uint8_t)v))
        c->temp_source = (uint8_t)v;

    if (num_get(j, "tmp_g_c", &v))   c->temp_green_c  = v;
    if (num_get(j, "tmp_y_c", &v))   c->temp_yellow_c = v;
    if (num_get(j, "pwr_max_w", &v) && v >= 100 && v <= 100000) c->power_max_w = v;
    /* 充电功率上限：0 = 跟随 power_max_w（默认），否则 100..100000 */
    if (num_get(j, "pwr_chg_max_w", &v) && (v == 0 || (v >= 100 && v <= 100000)))
        c->charge_power_max_w = v;
    if (num_get(j, "pwr_dis_base", &v)) c->discharge_power_base = (v > 0 && v < 100000) ? v : c->discharge_power_base;
    if (num_get(j, "pwr_chg_base", &v))  c->charge_power_base    = (v > 0 && v < 100000) ? v : c->charge_power_base;
    if (num_get(j, "pwr_y_pct", &v)) c->pbar_yellow_pct = (uint8_t)v;
    if (num_get(j, "pwr_r_pct", &v)) c->pbar_red_pct    = (uint8_t)v;

    if (num_get(j, "lcd_bright", &v) && v >= 0 && v <= 100)
        c->screen_brightness = (uint8_t)v;
    if (num_get(j, "lcd_rot180", &v)) c->screen_rotate = v ? 1 : 0;
    if (num_get(j, "scr_h", &v) && v >= 60 && v <= 240) c->screen_h = (uint16_t)v;
    if (num_get(j, "scr_yoff", &v) && v >= 0 && v <= 180) c->screen_yoff = (uint8_t)v;
    if (num_get(j, "boot_anim", &v) && v >= 0 && v <= 2) c->boot_anim = (uint8_t)v;
    /* 误入保护时长：只认 60 / 300 / 0 三档（与下拉一一对应）。
       不收任意秒数 —— 塞进 1 就会让设备每次进配置页 1 秒后重启，谁也改不回来。 */
    if (num_get(j, "cfg_ird", &v)) {
        uint16_t iv = (uint16_t)v;
        if (nvs_config_is_valid_idle_reboot(iv)) c->cfg_idle_reboot_s = iv;
    }
    if (num_get(j, "soc_r_pct", &v))  c->soc_red_pct    = (uint8_t)v;
    if (num_get(j, "soc_y_pct", &v))  c->soc_yellow_pct = (uint8_t)v;
    if (num_get(j, "soc_ch", &v) && nvs_config_is_valid_color((uint8_t)v))
        c->soc_color_hi = (uint8_t)v;
    if (num_get(j, "dlt_g_mv", &v))   c->delta_green_mv = (uint16_t)v;
    if (num_get(j, "dlt_y_mv", &v))   c->delta_yellow_mv = (uint16_t)v;
    if (num_get(j, "range_mul", &v) && v >= 0.1f && v <= 20.0f)
        c->range_mul = v;
    /* 【新】剩余里程动态估算开关（勾选框） */
    if (num_get(j, "range_dyn", &v)) c->range_dyn = v ? 1 : 0;
    if (num_get(j, "ble_dto_ms", &v) && v >= 5000 && v <= 60000)
        c->ble_data_timeout_ms = (uint16_t)v;
    if (num_get(j, "ble_txp", &v) && nvs_config_is_valid_tx_power((uint8_t)v))
        c->ble_tx_power = (uint8_t)v;

    /* 【新】控制器（第三方电动车控制器） */
    if (num_get(j, "ctrl_type", &v) && nvs_config_is_valid_ctrl_type((uint8_t)v))
        c->ctrl_type = (uint8_t)v;
    if (num_get(j, "ctrl_cdir", &v) && nvs_config_is_valid_ctrl_cur_dir((uint8_t)v))
        c->ctrl_cur_dir = (uint8_t)v;
    n = cJSON_GetObjectItem(j, "ctrl_mac");
    if (cJSON_IsString(n)) {
        uint8_t cm[6];
        if (n->valuestring[0] == '\0') {
            c->ctrl_mac_valid = false;
        } else if (bms_mac_from_str(n->valuestring, cm)) {
            memcpy(c->ctrl_mac, cm, 6);
            c->ctrl_mac_valid = true;
        } else {
            cJSON_Delete(j);
            return "控制器 MAC 格式应为 AA:BB:CC:DD:EE:FF";
        }
    }
    n = cJSON_GetObjectItem(j, "ctrl_name");
    if (cJSON_IsString(n)) {
        strncpy(c->ctrl_name_filter, n->valuestring, CFG_BLE_FILTER_MAX - 1);
        c->ctrl_name_filter[CFG_BLE_FILTER_MAX - 1] = '\0';
    }
    if (num_get(j, "wheel_mm", &v) && v >= 100 && v <= 2000)   c->wheel_mm = (uint16_t)v;
    if (num_get(j, "speed_max", &v) && v >= 20 && v <= 300)    c->speed_max_kmh = (uint16_t)v;
    if (num_get(j, "soc_mode", &v) && nvs_config_is_valid_soc_mode((uint8_t)v))
        c->soc_mode = (uint8_t)v;
    /* ctrl_ok 由网页在"控制器连接测试通过"后置 1（门控用），非用户直接编辑项 */
    if (num_get(j, "ctrl_ok", &v)) c->ctrl_ok = v ? 1 : 0;

    /* 【新】速度表分档配色：阈值必须递增才接受（否则整组忽略）；颜色只收前景色 */
    arr = cJSON_GetObjectItem(j, "sp_th");
    if (cJSON_IsArray(arr) && cJSON_GetArraySize(arr) == 3) {
        uint16_t t[3];
        for (int i = 0; i < 3; i++) t[i] = (uint16_t)cJSON_GetArrayItem(arr, i)->valueint;
        if (t[0] >= 1 && t[0] < t[1] && t[1] < t[2] && t[2] <= 300) {
            c->speed_th[0] = t[0]; c->speed_th[1] = t[1]; c->speed_th[2] = t[2];
        }
    }
    arr = cJSON_GetObjectItem(j, "sp_c");
    if (cJSON_IsArray(arr) && cJSON_GetArraySize(arr) == 4) {
        for (int i = 0; i < 4; i++) {
            uint8_t cv = (uint8_t)cJSON_GetArrayItem(arr, i)->valueint;
            if (nvs_config_is_valid_color(cv) && cv < UI_COLOR_CARD_NAVY) c->speed_color[i] = cv;
        }
    }

    cJSON_Delete(j);
    return NULL;
}

/* ---------------- URI 处理器 ---------------- */

static esp_err_t h_index(httpd_req_t *req)
{
    web_note_hit();          /* 有人打开了配置页 → 取消"误入配置模式 60s 自动重启" */
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    /* 强制不缓存：升级固件后浏览器必须重新拉取页面，否则会继续显示旧界面 */
    httpd_resp_set_hdr(req, "Cache-Control", "no-store, no-cache, must-revalidate");
    httpd_resp_send(req, (const char *)index_html_start,
                    (int)(index_html_end - index_html_start));
    return ESP_OK;
}

static esp_err_t h_get_config(httpd_req_t *req)
{
    web_note_hit();
    cJSON *j = config_to_json();
    esp_err_t e = resp_json(req, j, 200);
    cJSON_Delete(j);
    return e;
}

static esp_err_t h_save(httpd_req_t *req)
{
    web_note_hit();
    char *body = read_body(req);
    if (!body) return resp_err(req, 400, "请求体无效");

    const char *err = config_from_json(body);
    free(body);
    if (err) return resp_err(req, 400, err);

    /* 校验通过才提交（副本 → 活配置 → flash）；失败时设备仍按旧配置运行 */
    esp_err_t e = nvs_config_commit(&s_pending);
    if (e != ESP_OK)
        return resp_err(req, 400, "有字段超出允许范围，整份未保存（字段名见设备串口日志）");

    /* 发射功率保存后**立即生效**（esp_ble_tx_power_set 支持运行时调用），
       用户调档后不用重启就能去诊断页看"发射功率"是否真的变了。 */
    bms_comm_apply_tx_power();

    cJSON *j = cJSON_CreateObject();
    cJSON_AddBoolToObject(j, "ok", true);
    e = resp_json(req, j, 200);
    cJSON_Delete(j);
    return e;
}

static esp_err_t h_scan_start(httpd_req_t *req)
{
    esp_err_t e = bms_scanner_start();
    cJSON *j = cJSON_CreateObject();
    cJSON_AddBoolToObject(j, "ok", e == ESP_OK);
    e = resp_json(req, j, 200);
    cJSON_Delete(j);
    return e;
}

/** 停止扫描（不丢已扫到的结果）。
 *  网页"选定设备"后就调它：扫描器只有一份、和连接测试抢同一个 discover 态，
 *  早点停手，测试才能立刻开始连（旧版只能等 10s 窗口自己到点）。 */
static esp_err_t h_scan_stop(httpd_req_t *req)
{
    const bool was = bms_scanner_is_running();
    if (was) {
        bms_scanner_stop();
        ESP_LOGI(TAG, "网页已选定设备 → 停止扫描，让出射频给连接测试");
    }
    cJSON *j = cJSON_CreateObject();
    cJSON_AddBoolToObject(j, "ok", true);
    cJSON_AddBoolToObject(j, "was_scanning", was);
    esp_err_t e = resp_json(req, j, 200);
    cJSON_Delete(j);
    return e;
}

/** 清空累积的扫描结果（配置页"清空"按钮） */
static esp_err_t h_scan_clear(httpd_req_t *req)
{
    (void)req;
    bms_scanner_clear();
    cJSON *j = cJSON_CreateObject();
    cJSON_AddBoolToObject(j, "ok", true);
    esp_err_t e = resp_json(req, j, 200);
    cJSON_Delete(j);
    return e;
}

static esp_err_t h_scan_results(httpd_req_t *req)
{

    /* ★ 2026-10-09：上限从 12 提到 40（扫描器可存 48）。
       旧版只回传前 12 条，附近设备一多目标就被截掉，用户只能反复扫 ——
       "搜了几次才搜出想要的"。前端还会按信号强度排序，最近的排在最前。
       ⚠ 用堆分配而不是 static：httpd 可能并发处理多个请求，
         static 缓冲会被两个请求互相踩（40×44B≈1.8KB，堆完全放得下）。 */
    bms_scan_item_t *items = malloc(sizeof(bms_scan_item_t) * 40);
    if (!items) { return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "oom"); }
    int cnt = bms_scanner_get_results(items, 40);

    cJSON *j = cJSON_CreateObject();
    cJSON_AddBoolToObject(j, "scanning", bms_scanner_is_running());
    cJSON_AddNumberToObject(j, "count", cnt);
    cJSON *arr = cJSON_CreateArray();
    for (int i = 0; i < cnt; i++) {
        cJSON *it = cJSON_CreateObject();
        /* ⚠ 必须走 bms_mac_to_str 统一转换（小端 val → 大端字符串）。
           曾经这里按 mac[0..5] 正序打印，显示成 `AC:33:44:1E:D4:28`（倒序），
           用户照此填写后与 NimBLE 原始字节比对永不相等 → 搜不到设备。 */
        char mac[18];
        bms_mac_to_str(items[i].mac, mac);
        cJSON_AddStringToObject(it, "mac", mac);
        cJSON_AddStringToObject(it, "name", items[i].has_name ? items[i].name : "");
        cJSON_AddNumberToObject(it, "rssi", items[i].rssi);
        cJSON_AddStringToObject(it, "type", items[i].type);
        cJSON_AddItemToArray(arr, it);
    }
    cJSON_AddItemToObject(j, "items", arr);
    esp_err_t e = resp_json(req, j, 200);
    cJSON_Delete(j);
    free(items);
    return e;
}

static esp_err_t h_restart(httpd_req_t *req)
{
    cJSON *j = cJSON_CreateObject();
    cJSON_AddBoolToObject(j, "ok", true);
    esp_err_t e = resp_json(req, j, 200);
    cJSON_Delete(j);
    ESP_LOGW(TAG, "web restart requested");
    /* 给响应留出发送时间 */
    vTaskDelay(pdMS_TO_TICKS(300));
    esp_restart();
    return e;
}

static esp_err_t h_factory_reset(httpd_req_t *req)
{
    /* 返回值必须透传：以前无条件报 ok:true，NVS 擦写失败时用户以为清干净了就带走设备 */
    esp_err_t r = nvs_config_factory_reset();
    cJSON *j = cJSON_CreateObject();
    cJSON_AddBoolToObject(j, "ok", r == ESP_OK);
    if (r != ESP_OK) cJSON_AddStringToObject(j, "error", esp_err_to_name(r));
    esp_err_t e = resp_json(req, j, r == ESP_OK ? 200 : 500);
    cJSON_Delete(j);
    if (r != ESP_OK) return e;
    vTaskDelay(pdMS_TO_TICKS(300));
    esp_restart();
    return e;
}

/* ---------------- 连接诊断 / 连接测试 ---------------- */

static esp_err_t h_get_diag(httpd_req_t *req)
{
    web_note_hit();
    bms_diag_t d;
    bms_comm_get_diag(&d);
    cJSON *j = cJSON_CreateObject();
    cJSON_AddNumberToObject(j, "state", d.state);
    cJSON_AddStringToObject(j, "text", d.text);
    cJSON_AddNumberToObject(j, "type", d.type);
    cJSON_AddNumberToObject(j, "scan_rounds", d.scan_rounds);
    cJSON_AddNumberToObject(j, "adv_seen", d.adv_seen);
    cJSON_AddNumberToObject(j, "adv_rssi", d.adv_rssi);
    cJSON_AddNumberToObject(j, "conn_ok", d.conn_ok);
    cJSON_AddNumberToObject(j, "conn_fail", d.conn_fail);
    cJSON_AddNumberToObject(j, "last_conn_status", d.last_conn_status);
    cJSON_AddNumberToObject(j, "disc_count", d.disc_count);
    cJSON_AddNumberToObject(j, "last_disc_reason", d.last_disc_reason);
    cJSON_AddNumberToObject(j, "disc_local", d.disc_local);
    cJSON_AddNumberToObject(j, "param_req", d.param_req);
    cJSON_AddNumberToObject(j, "conn_itvl", d.conn_itvl);
    cJSON_AddNumberToObject(j, "conn_supv", d.conn_supv);
    cJSON_AddNumberToObject(j, "conn_latency", d.conn_latency);
    cJSON_AddNumberToObject(j, "reset_reason", d.reset_reason);
    cJSON_AddNumberToObject(j, "tx_power", d.tx_power_level);
    /* ---- 动态续航取证（range_est）：现场"续航看着不对"时先看这几样 ----
       cond    : 0无效 1停车 2插枪充电 3动能回收 4放电行驶 5滑行 6异常超速
       kf_x10000: 学到的续航率 k [km/Wh] ×10000（0.05 km/Wh = 500 = 20Wh/km）
       valid   : 是否已经学到（false 时屏幕走静态系数续航）
       warm_left / drop_over / drop_band / capped: 学不出来或被压住时到底是哪一步挡住的 */
    cJSON_AddNumberToObject(j, "range_cond", (int)range_est_cond());
    cJSON_AddNumberToObject(j, "range_kf_x10000", (int)(range_est_rate() * 10000.0f));
    cJSON_AddNumberToObject(j, "range_valid", range_est_valid() ? 1 : 0);
    {
        range_est_diag_t rd;
        range_est_get_diag(&rd);
        cJSON_AddNumberToObject(j, "range_warm_left", rd.warm_left);
        cJSON_AddNumberToObject(j, "range_drop_over", (double)rd.drop_over);
        cJSON_AddNumberToObject(j, "range_drop_band", (double)rd.drop_band);
        cJSON_AddNumberToObject(j, "range_capped", rd.capped);
    }
    /* ---- 温度通道健康度取证（temp_health）：现场"电机温度一直是 0"到底是没传感器
       还是真 0 度，看这三组就够：
         th_*_sl  : 1 = 判定该通道没接传感器（屏幕/轮播会把它当"无数据"显示 --）
         th_*_why : 位掩码 1=正好 0.0℃ 而另一路已 ≥5℃（raw 恒等于偏置）
                    位掩码 2=骑行中 ≥10 分钟纹丝不动而参考通道一直在动
         th_*_flat: 该通道已连续"骑行中纹丝不动"多少秒
         th_ref_flat: 最"活"的那一路参考多少秒没动（-1 = 没有活参考，判据②不会下结论） ---- */
    {
        th_status_t th;
        temp_health_get(&th);
        static const char *k_sl[]   = { "th_batt_sl",  "th_ctrl_sl",  "th_motor_sl"  };
        static const char *k_why[]  = { "th_batt_why", "th_ctrl_why", "th_motor_why" };
        static const char *k_flat[] = { "th_batt_flat","th_ctrl_flat","th_motor_flat"};
        for (int i = 0; i < TH_CH_NUM; i++) {
            cJSON_AddNumberToObject(j, k_sl[i],   th.sensorless[i] ? 1 : 0);
            cJSON_AddNumberToObject(j, k_why[i],  th.why[i]);
            cJSON_AddNumberToObject(j, k_flat[i], (double)(th.flat_ms[i] / 1000u));
        }
        cJSON_AddNumberToObject(j, "th_ref_flat",
                                th.ref_flat_ms == 0xFFFFFFFFu
                                    ? -1 : (double)(th.ref_flat_ms / 1000u));
    }
    cJSON_AddNumberToObject(j, "notify_rx", d.notify_rx);
    cJSON_AddNumberToObject(j, "reports", d.reports);
    cJSON_AddNumberToObject(j, "write_fail", d.write_fail);
    cJSON_AddNumberToObject(j, "ntf_head_ok", d.ntf_head_ok);
    cJSON_AddNumberToObject(j, "ntf_at_echo", d.ntf_at_echo);
    cJSON_AddNumberToObject(j, "crc_fail", d.crc_fail);
    cJSON_AddNumberToObject(j, "jk04_frames", d.jk04_frames);
    /* 刷新率取证（固件里按 5s 窗口结算；倍数值为了避开浮点） */
    cJSON_AddNumberToObject(j, "telem_fps_x100", d.telem_fps_x100);
    cJSON_AddNumberToObject(j, "telem_avg_ms", d.telem_avg_ms);
    cJSON_AddNumberToObject(j, "telem_min_ms", d.telem_min_ms);
    cJSON_AddNumberToObject(j, "telem_max_ms", d.telem_max_ms);
    cJSON_AddNumberToObject(j, "ntf_rate_x10", d.ntf_rate_x10);
    cJSON_AddNumberToObject(j, "frame_01", d.frame_kind[0]);
    cJSON_AddNumberToObject(j, "frame_02", d.frame_kind[1]);
    cJSON_AddNumberToObject(j, "frame_03", d.frame_kind[2]);
    cJSON_AddNumberToObject(j, "frame_x", d.frame_kind[3]);
    cJSON_AddStringToObject(j, "frame_tail", d.frame_tail);
    cJSON_AddNumberToObject(j, "age_ms", d.age_ms);
    cJSON_AddNumberToObject(j, "svc", d.svc_start);
    cJSON_AddNumberToObject(j, "ntf_h", d.notify_handle);
    cJSON_AddNumberToObject(j, "wr_h", d.write_handle);
    cJSON_AddNumberToObject(j, "ntf_props", d.notify_props);
    cJSON_AddNumberToObject(j, "wr_props", d.write_props);
    cJSON_AddNumberToObject(j, "same_chr", d.ntf_equals_wr);
    cJSON_AddNumberToObject(j, "test_result", d.test_result);
    cJSON_AddNumberToObject(j, "test_step", d.test_step);
    cJSON_AddNumberToObject(j, "test_notify", d.test_notify);
    cJSON_AddNumberToObject(j, "test_frames", d.test_frames);
    cJSON_AddNumberToObject(j, "notify_chr", d.notify_chr_uuid);
    cJSON_AddNumberToObject(j, "write_chr", d.write_chr_uuid);
    cJSON_AddNumberToObject(j, "test_type_used", d.test_type_used);
    cJSON_AddNumberToObject(j, "cfg_mac_ok", d.cfg_mac_valid);
    cJSON_AddNumberToObject(j, "cfg_name_len", d.cfg_name_len);
    /* 数据通道自动探测结果 */
    cJSON_AddNumberToObject(j, "ntf_cands", d.ntf_cand_count);
    cJSON_AddNumberToObject(j, "probe_done", d.ntf_probe_done);
    cJSON_AddNumberToObject(j, "probe_ok", d.ntf_probe_ok);
    cJSON_AddNumberToObject(j, "data_chr", d.ntf_data_uuid);
    cJSON_AddNumberToObject(j, "data_h", d.ntf_data_handle);
    cJSON_AddNumberToObject(j, "raw_len", d.ntf_raw_len);
    cJSON_AddNumberToObject(j, "raw_h", d.ntf_raw_handle);
    /* 通道选择"决策足迹"：定位"为什么锁到了某个通道" */
    cJSON_AddNumberToObject(j, "cccd_miss", d.ntf_cccd_missing);
    cJSON_AddNumberToObject(j, "cross_svc", d.ntf_cross_svc);
    cJSON_AddNumberToObject(j, "generic_used", d.ntf_generic_used);
    cJSON_AddNumberToObject(j, "write_svc", d.write_svc_uuid);
    cJSON *raw = cJSON_CreateArray();
    for (int i = 0; i < d.ntf_raw_len && i < 16; i++)
        cJSON_AddItemToArray(raw, cJSON_CreateNumber(d.ntf_raw[i]));
    cJSON_AddItemToObject(j, "raw", raw);
    cJSON *cands = cJSON_CreateArray();
    for (int i = 0; i < d.ntf_cand_count && i < 6; i++) {
        cJSON_AddItemToArray(cands, cJSON_CreateNumber(d.ntf_cand_uuids[i]));
    }
    cJSON_AddItemToObject(j, "ntf_cands", cands);
    /* ⚠ 曾经这里写死 0x10(NOTIFY)，导致网页永远显示"(通知)"，
       把候选自己的真实属性盖掉了 —— 看不出"写/通知同特征"。现改为透传真值。 */
    cJSON *cprops = cJSON_CreateArray();
    for (int i = 0; i < d.ntf_cand_count && i < 6; i++)
        cJSON_AddItemToArray(cprops, cJSON_CreateNumber(d.ntf_cand_props[i]));
    cJSON_AddItemToObject(j, "ntf_cand_props", cprops);
    cJSON *csvc = cJSON_CreateArray();
    for (int i = 0; i < d.ntf_cand_count && i < 6; i++)
        cJSON_AddItemToArray(csvc, cJSON_CreateNumber(d.ntf_cand_svc[i]));
    cJSON_AddItemToObject(j, "ntf_cand_svc", csvc);
    cJSON *svcs = cJSON_CreateArray();
    for (int i = 0; i < d.svc_uuid_count; i++)
        cJSON_AddItemToArray(svcs, cJSON_CreateNumber(d.svc_uuids[i]));
    cJSON_AddItemToObject(j, "svcs", svcs);
    cJSON *chrs = cJSON_CreateArray();
    for (int i = 0; i < d.chr_uuid_count; i++)
        cJSON_AddItemToArray(chrs, cJSON_CreateNumber(d.chr_uuids[i]));
    cJSON_AddItemToObject(j, "chrs", chrs);
    cJSON *props = cJSON_CreateArray();
    for (int i = 0; i < d.chr_uuid_count; i++)
        cJSON_AddItemToArray(props, cJSON_CreateNumber(d.chr_props[i]));
    cJSON_AddItemToObject(j, "chr_props", props);
    esp_err_t e = resp_json(req, j, 200);
    cJSON_Delete(j);
    return e;
}

/** 测试前要先把配置页的扫描停下来：NimBLE 同时只有一个 discover 态，
 *  否则测试内部的 ble_gap_disc 直接回 EALREADY → 明明设备在列表里却报"扫描不到目标设备"。
 *  （用户最自然的流程就是"扫出来 → 立刻点开始测试"，正好落在 10s 扫描窗口内。） */
static void stop_page_scan(const char *why)
{
    if (bms_scanner_is_running()) {
        bms_scanner_stop();
        ESP_LOGI(TAG, "%s: 先停掉配置页扫描，让出 discover 态", why);
    }
}

static esp_err_t h_test_start(httpd_req_t *req)
{
    stop_page_scan("BMS 连接测试");
    esp_err_t err = bms_comm_test_start();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) return resp_err(req, 400, "无法启动测试");
    cJSON *j = cJSON_CreateObject();
    cJSON_AddBoolToObject(j, "ok", true);
    esp_err_t e = resp_json(req, j, 200);
    cJSON_Delete(j);
    return e;
}

/* ---------------- 控制器（第三方电动车控制器） ---------------- */

/** 启动一次控制器连接测试（后台执行，结果查 /api/ctrl_diag） */
static esp_err_t h_ctrl_test_start(httpd_req_t *req)
{
    stop_page_scan("控制器连接测试");
    esp_err_t err = ctrl_comm_test_start();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE)
        return resp_err(req, 400, "无法启动控制器测试");
    cJSON *j = cJSON_CreateObject();
    cJSON_AddBoolToObject(j, "ok", true);
    esp_err_t e = resp_json(req, j, 200);
    cJSON_Delete(j);
    return e;
}

static esp_err_t h_ctrl_diag(httpd_req_t *req)
{
    web_note_hit();
    ctrl_diag_t d;
    ctrl_comm_get_diag(&d);
    cJSON *j = cJSON_CreateObject();
    cJSON_AddNumberToObject(j, "state", d.state);
    cJSON_AddStringToObject(j, "text", d.text);
    cJSON_AddNumberToObject(j, "test_result", d.test_result);
    cJSON_AddNumberToObject(j, "test_step", d.test_step);
    cJSON_AddNumberToObject(j, "conn_ok", d.conn_ok);
    cJSON_AddNumberToObject(j, "conn_fail", d.conn_fail);
    cJSON_AddNumberToObject(j, "disc_count", d.disc_count);
    cJSON_AddNumberToObject(j, "last_disc_reason", d.last_disc_reason);
    cJSON_AddNumberToObject(j, "notify_rx", d.notify_rx);
    cJSON_AddNumberToObject(j, "frames", d.frames);
    /* 丢弃点全部可见（以前这几处是静默 return/break，现场只能靠猜） */
    cJSON_AddNumberToObject(j, "ntf_oversize", (double)d.ntf_oversize);
    cJSON_AddNumberToObject(j, "csum_err", (double)d.csum_err);
    cJSON_AddNumberToObject(j, "crc_err", (double)d.crc_err);
    cJSON_AddNumberToObject(j, "update_drop", (double)d.update_drop);
    cJSON_AddNumberToObject(j, "notify_uuid", d.notify_uuid);
    cJSON_AddNumberToObject(j, "write_uuid", d.write_uuid);
    cJSON_AddNumberToObject(j, "notify_props", d.notify_props);
    cJSON_AddNumberToObject(j, "write_props", d.write_props);
    cJSON_AddNumberToObject(j, "age_ms", d.age_ms);
    cJSON_AddNumberToObject(j, "wheel_mm", (int)d.wheel_mm_lo | ((int)d.wheel_mm_hi << 8));
    cJSON_AddNumberToObject(j, "addr_type", d.addr_type);
    esp_err_t e = resp_json(req, j, 200);
    cJSON_Delete(j);
    return e;
}

/* ---------------- DNS 强制门户 ---------------- */

static void dns_task_fn(void *arg)
{
    (void)arg;
    int sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (sock < 0) { vTaskDelete(NULL); return; }

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(53);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(sock, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(sock);
        vTaskDelete(NULL);
        return;
    }

    /* 非 255.255.255.255 的任意域名 → 192.168.4.1 */
    static const uint8_t ap_ip[4] = {192, 168, 4, 1};
    uint8_t buf[512];
    ESP_LOGI(TAG, "captive DNS on :53");

    while (1) {
        struct sockaddr_in src;
        socklen_t slen = sizeof(src);
        int r = recvfrom(sock, buf, sizeof(buf), 0,
                         (struct sockaddr *)&src, &slen);
        if (r < 12) continue;

        /* 定位问题段末尾：跳过 QNAME 各标签，越过 NULL + QTYPE/QCLASS */
        int qend = 12;
        while (qend < r && buf[qend] != 0) qend += buf[qend] + 1;
        qend += 5;
        if (qend > r) continue;                 /* 畸形包丢弃 */

        /* 应答 = [头部+问题段(qend)] + [答案 16 字节]，不再重复问题段
           （旧代码重复复制问题段导致 malloc(r+16) 堆溢出，手机 captive
            portal 探测一发 DNS 查询就踩堆崩溃 —— 闪屏重启的元凶） */
        uint8_t *resp = malloc(qend + 16);
        if (!resp) continue;
        memcpy(resp, buf, qend);
        resp[2] = 0x81; resp[3] = 0x80;              /* QR=1, RD=1 */
        resp[6] = 0;  resp[7] = 1;                   /* ANCOUNT=1 */
        int off = qend;
        resp[off++] = 0xC0; resp[off++] = 0x0C;       /* 指针 → 问题名 */
        resp[off++] = 0;   resp[off++] = 1;           /* A */
        resp[off++] = 0;   resp[off++] = 1;           /* IN */
        resp[off++] = 0;   resp[off++] = 0;           /* TTL */
        resp[off++] = 0;   resp[off++] = 60;
        resp[off++] = 0;   resp[off++] = 4;           /* RDLENGTH */
        memcpy(resp + off, ap_ip, 4); off += 4;
        sendto(sock, resp, off, 0, (struct sockaddr *)&src, slen);
        free(resp);
    }
}

/* ---------------- 生命周期 ---------------- */

bool web_config_active(void) { return s_active; }

/* "已经建过"不是错误：IDF 这几个 create/init/start 第二次调用回 ESP_ERR_INVALID_STATE，
 * 用 ESP_ERROR_CHECK 就等于 abort() → 整机重启 → AP 永远起不来，
 * 现场表现正是"进得去配置界面却搜不到 CAR-BMS"。 */
static esp_err_t wifi_err_ok(esp_err_t e)
{
    return (e == ESP_ERR_INVALID_STATE) ? ESP_OK : e;
}

esp_err_t web_config_start(void)
{
    esp_err_t err;

    /* WiFi AP */
    err = wifi_err_ok(esp_netif_init());
    if (err != ESP_OK) return err;
    err = wifi_err_ok(esp_event_loop_create_default());
    if (err != ESP_OK) return err;
    esp_netif_t *netif = esp_netif_create_default_wifi_ap();
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    err = wifi_err_ok(esp_wifi_init(&cfg));
    if (err != ESP_OK) return err;

    /* AP 静态 IP 192.168.4.1（esp_netif 默认已是该网段，这里显式确认） */
    if (netif) {
        esp_netif_ip_info_t ip;
        IP4_ADDR(&ip.ip, 192, 168, 4, 1);
        IP4_ADDR(&ip.gw, 192, 168, 4, 1);
        IP4_ADDR(&ip.netmask, 255, 255, 255, 0);
        esp_netif_dhcps_stop(netif);
        esp_netif_set_ip_info(netif, &ip);
        esp_netif_dhcps_start(netif);
    }

    wifi_config_t wifi = { 0 };
    strcpy((char *)wifi.ap.ssid, WEB_AP_SSID);
    wifi.ap.ssid_len = strlen(WEB_AP_SSID);
    wifi.ap.channel = 1;
    wifi.ap.max_connection = 4;
    wifi.ap.authmode = WIFI_AUTH_OPEN;

    err = wifi_err_ok(esp_wifi_set_mode(WIFI_MODE_APSTA));   /* AP+STA 共存（BLE 共存已配置） */
    if (err == ESP_OK) err = esp_wifi_set_config(WIFI_IF_AP, &wifi);
    if (err == ESP_OK) err = wifi_err_ok(esp_wifi_start());
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "AP 起不来: %s（配置页无法访问，其余功能不受影响）", esp_err_to_name(err));
        return err;
    }

    /* DNS 强制门户 */
    if (xTaskCreate(dns_task_fn, "dns", 4096, NULL, 5, &s_dns_task) != pdPASS) {
        ESP_LOGW(TAG, "dns task create failed");
    }

    /* HTTP */
    httpd_config_t hc = HTTPD_DEFAULT_CONFIG();
    hc.max_uri_handlers = 16;
    hc.uri_match_fn = httpd_uri_match_wildcard;
    err = httpd_start(&s_httpd, &hc);
    if (err != ESP_OK) return err;

    static const httpd_uri_t uris[] = {
        {"/",               HTTP_GET,  h_index,         NULL},
        {"/api/config",     HTTP_GET,  h_get_config,    NULL},
        {"/api/save",       HTTP_POST, h_save,          NULL},
        {"/api/scan",       HTTP_POST, h_scan_start,    NULL},
        {"/api/scan",       HTTP_GET,  h_scan_results,  NULL},
        {"/api/scan_stop",  HTTP_POST, h_scan_stop,     NULL},
        {"/api/scan_clear", HTTP_POST, h_scan_clear,    NULL},
        {"/api/restart",    HTTP_POST, h_restart,       NULL},
        {"/api/factory_reset", HTTP_POST, h_factory_reset, NULL},
        {"/api/diag",       HTTP_GET,  h_get_diag,      NULL},
        {"/api/test",       HTTP_POST, h_test_start,    NULL},
        {"/api/ctrl_test",  HTTP_POST, h_ctrl_test_start, NULL},
        {"/api/ctrl_diag",  HTTP_GET,  h_ctrl_diag,     NULL},
    };
    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++)
        httpd_register_uri_handler(s_httpd, &uris[i]);

    s_active = true;
    ESP_LOGI(TAG, "config mode: AP %s @ %s", WEB_AP_SSID, WEB_AP_ADDR);
    return ESP_OK;
}

void web_config_stop(void)
{
    if (s_httpd) { httpd_stop(s_httpd); s_httpd = NULL; }
    if (s_dns_task) { vTaskDelete(s_dns_task); s_dns_task = NULL; }
    esp_wifi_stop();
    s_active = false;
}
