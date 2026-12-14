/**
 * car_bms_display — 主程序
 *
 * 启动流程：
 *   1. NVS / 配置初始化
 *   2. 连续重启检测：10 秒内连续重启 3 次 → WiFi 配置模式
 *   3. LCD 初始化（亮度/方向来自配置）
 *   4. 正常模式：BMS 蓝牙连接 + 界面循环
 *      配置模式：热点 CAR-BMS + 强制门户 + 配置页（无授权码）
 *
 * 界面循环按数据变化增量重绘（见 ui_main.c 脏区逻辑）。
 */
#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_system.h"
#include "nvs_flash.h"
#include "nvs.h"

#include "nvs_config.h"
#include "bms_comm.h"
#include "ctrl_comm.h"
#include "range_est.h"
#include "lcd_display.h"
#include "boot_anim.h"
#include "web_interface.h"

static const char *TAG = "car_main";

/* 连续重启检测 */
#define BOOT_NS        "car_boot"
#define BOOT_CNT_KEY   "cnt"
#define BOOT_LIMIT     3
#define BOOT_WINDOW_MS 10000
/* 误入保护的等待时长读配置（cfg->cfg_idle_reboot_s：60 秒 / 5 分钟 / 0=常驻），
   出厂默认值只有一份：nvs_config.h 的 CFG_IDLE_REBOOT_DEFAULT。
   ⚠ 别在这里再写一个 60 —— 那会出现"默认值改了一处没改另一处"。 */

/* ---------------- 连续重启检测 ----------------
 * 计数器持久化在 NVS：开机 +1；正常运行 10 秒后清零；
 * 达到 3 次判定为用户连续快速重启 → 进入配置模式。
 */
static bool boot_count_check(void)
{
    nvs_handle_t h;
    if (nvs_open(BOOT_NS, NVS_READWRITE, &h) != ESP_OK) return false;

    uint8_t cnt = 0;
    nvs_get_u8(h, BOOT_CNT_KEY, &cnt);
    cnt++;
    nvs_set_u8(h, BOOT_CNT_KEY, cnt);
    nvs_commit(h);
    nvs_close(h);

    ESP_LOGI(TAG, "boot count = %u", cnt);
    return cnt >= BOOT_LIMIT;
}

static void boot_count_clear_task(void *arg)
{
    vTaskDelay(pdMS_TO_TICKS(BOOT_WINDOW_MS));
    nvs_handle_t h;
    if (nvs_open(BOOT_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, BOOT_CNT_KEY, 0);
        nvs_commit(h);
        nvs_close(h);
    }
    vTaskDelete(NULL);
}

/* ---------------- 配置模式 ---------------- */

/* "误入保护"的判据：**有人在用**就算。两条都要：
 *  ① 打开过网页/接口；② 手机已经连上 AP 但还没输地址。
 * 只看 ① 会在用户刚连上热点、还没点开浏览器时把设备重启掉（v2.32 踩过）。 */
static bool config_mode_in_use(void)
{
    return web_interface_has_visit() || web_interface_ap_has_client();
}

/** @param accidental_guard 是否启用"误入保护"（60s 无人用 → 重启回正常模式 + 屏幕圆环倒计时）。
 *  只有**已配置**的设备才启用（它只会因"连续重启 3 次"来到这里，多半是无意识误入）；
 *  完全没配置的设备不能启用 —— 它没有正常模式可回，重启只会永远循环在配置页。
 *  ★ AP 排在 BLE 之前起，且蓝牙初始化失败不 abort()：配置模式的唯一目的就是那个 Wi-Fi。 */
static void enter_config_mode(bool accidental_guard)
{
    ESP_LOGW(TAG, "enter config mode (AP %s, guard=%d)", WEB_AP_SSID, (int)accidental_guard);
    /* 延迟 10 秒清零（而非立即清零）：若配置模式下 10 秒内异常崩溃重启，
       计数仍 >=3，下次启动自动回到配置模式，不会因单次崩溃掉出 AP。
       ★ 也正因为 10s 就清零，下面的 60s 自动重启**不会**形成重启循环：
         重启后计数从 1 开始 → 正常进骑行界面。 */
    xTaskCreate(boot_count_clear_task, "bootclr", 3072, NULL, 5, NULL);

    esp_err_t we = web_config_start();
    if (we != ESP_OK)
        ESP_LOGE(TAG, "web_config_start: %s —— AP 没起来，配置页打不开", esp_err_to_name(we));
    ui_draw_config_mode(WEB_AP_SSID, WEB_AP_ADDR);

    /* 配置模式也需要 BLE 协议栈（网页"扫描"按钮），
       只 init 不 start：管理任务空转，不会自动连接已配置的 BMS。
       ⚠ 不用 ESP_ERROR_CHECK：内存不足等原因导致协议栈起不来时，只该让"扫描"按钮报错，
         不该 abort() 重启 —— 那正好表现为"配置页 Wi-Fi 永远搜不到"。 */
    esp_err_t e = bms_comm_init();
    if (e != ESP_OK)
        ESP_LOGE(TAG, "bms_comm_init: %s（扫描不可用，AP 不受影响）", esp_err_to_name(e));

    /* 控制器：配置模式同样只 init 不 start（连接测试才由网页触发）。
       NimBLE 由 bms_comm_init 初始化，它失败时这里也没有意义。 */
    if (e == ESP_OK) {
        e = ctrl_comm_init();
        if (e != ESP_OK)
            ESP_LOGE(TAG, "ctrl_comm_init: %s（控制器测试不可用，AP 不受影响）", esp_err_to_name(e));
    }

    /* 误入保护的时长由设置页「配置模式无人重启」决定；0 = 常驻，整段跳过。
       accidental_guard=false（未配置的设备）同样常驻 —— 它没有正常模式可回。 */
    const int idle_s = accidental_guard ? (int)nvs_config_get()->cfg_idle_reboot_s : 0;
    if (idle_s > 0) {
        for (int s = idle_s; s > 0; s--) {
            if (config_mode_in_use()) {
                ESP_LOGI(TAG, "有人在使用配置模式（访问过网页或已连上 AP）→ 取消自动重启，常驻配置模式");
                ui_config_countdown(-1, idle_s);       /* 把环擦掉 */
                break;
            }
            ui_config_countdown(s, idle_s);
            vTaskDelay(pdMS_TO_TICKS(1000));
        }
        if (!config_mode_in_use()) {
            ESP_LOGW(TAG, "%d 秒内无人使用配置模式 → 判定为误入，重启回正常模式", idle_s);
            ui_config_countdown(0, idle_s);            /* 满环 + "0" */
            vTaskDelay(pdMS_TO_TICKS(400));            /* 让最后一帧真的刷出去 */
            esp_restart();
        }
    }

    /* 其余情况：配置模式常驻，直到用户自己重启 */
}

/* 开机画面能否提前结束：口径与 ui_task_fn 切主界面**完全一致**
   （BMS_STATE_ONLINE = 连上且收到过有效数据）→ 画面一停主界面就有真数，
   不会紧接着闪一屏"连接电池中…"。 */
static bool boot_already_connected(void)
{
    return bms_comm_get_state() == BMS_STATE_ONLINE;
}

/* ---------------- 正常模式界面循环 ---------------- */

static void ui_task_fn(void *arg)
{
    (void)arg;
    bms_data_t data;
    enum { SCR_NONE, SCR_MAIN, SCR_CONN, SCR_IDLE } screen = SCR_NONE;

    while (1) {
        /* 数据到达立即被唤醒（不再等轮询），最多等 100ms 兜底 */
        bms_comm_wait_update(100);
        bms_comm_get_data(&data);
        bms_state_t st = bms_comm_get_state();

        /* P0-3：界面切不切"连接中"只看**状态机**，不再拿"解析成功"当链路活性。
           连上且拿到过数据 → ONLINE（数据过期时各卡片自己刷 "--"）；
           首帧之前 → CONNECTING（"已连接，读取数据..." / "数据中断 Ns（链路正常）"）。 */
        bool online = (st == BMS_STATE_ONLINE);
        if (online) {
            if (screen != SCR_MAIN) {
                ESP_LOGI(TAG, "screen: main");
                /* 从别的界面切回主界面：整屏重画一次，
                   否则上一屏（"连接电池中…"等）的文字像素可能残留在卡片缝隙里 */
                ui_invalidate();
                screen = SCR_MAIN;
            }
            ui_draw_main(&data);
        } else if (st == BMS_STATE_IDLE) {
            /* 未配置保护板：显示引导界面（只画一次） */
            if (screen != SCR_IDLE) {
                ESP_LOGI(TAG, "screen: idle");
                ui_draw_idle();
                screen = SCR_IDLE;
            }
        } else {
            /* 扫描中/连接中：每 1 秒重绘一次，显示实时阶段文本（便于排查卡点） */
            static int conn_tick;
            if (screen != SCR_CONN || (++conn_tick % 10) == 0) {
                if (screen != SCR_CONN) {
                    ESP_LOGI(TAG, "screen: connecting (state=%d)", (int)st);
                    ui_invalidate();
                }
                ui_draw_connecting();
                screen = SCR_CONN;
            }
        }

        /* 数据未变化时 bms_comm_wait_update 会等待，此处仅作兜底 */
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

/* ---------------- 入口 ---------------- */

void app_main(void)
{
    /* NVS */
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    /* 配置 */
    ESP_ERROR_CHECK(nvs_config_init());
    const app_config_t *cfg = nvs_config_get();

    /* 连续重启检测 */
    bool config_mode = boot_count_check();

    /* 估算里程（剩余续航）模块：初始化 + 黄金向量自检 */
    range_est_init();
    if (!range_est_selftest())
        ESP_LOGE(TAG, "range_est selftest FAILED —— 动态剩余里程不可信");
    else
        ESP_LOGI(TAG, "range_est selftest OK");

    /* LCD */
    ESP_ERROR_CHECK(lcd_display_init());
    lcd_set_height(cfg->screen_h);
    lcd_set_y_offset(cfg->screen_yoff);
    lcd_set_brightness(cfg->screen_brightness);
    lcd_set_rotate180(cfg->screen_rotate != 0);

    /* 未配置 = MAC 没填**且**名称过滤也没填（与 bms_comm.c 里判定"未配置"的口径一致）。
       只用名称过滤是受支持的连法，旧判据把"没填 MAC"当未配置 → 这类设备永远进不了
       正常模式（屏幕一直停在 AP 配置页，看起来像"设置没生效"）。 */
    bool not_configured = !cfg->bms_mac_valid && cfg->ble_name_filter[0] == '\0';
    const bool normal_mode = !(config_mode || not_configured);

    /* ★ 正常模式：**先**把蓝牙起来，**再**放开机画面。
       以前是"开机画面播完（动画 2.5s / 品牌页再死等 2.5s）才 bms_comm_init"，
       那段时间射频根本没开 → 画面期间永远不可能连上，用户只能干等一遍动画。
       现在两者并行：动画每帧问一次"连上了没"，连上就立刻结束画面进主界面。
       ⚠ bms_comm_init() **不幂等**（再跑一遍 nimble_port_init 会挂），
         所以配置模式仍然只在 enter_config_mode() 里 init 一次，两条路径各 init 一次。 */
    if (normal_mode) {
        xTaskCreate(boot_count_clear_task, "bootclr", 3072, NULL, 5, NULL);
        ESP_ERROR_CHECK(bms_comm_init());
        ESP_ERROR_CHECK(bms_comm_start());

        /* 控制器蓝牙（第二条连接）。未配置控制器（ctrl_type == NONE）时任务空转，
           行为与旧固件完全一致；配置了才按 MAC 直连（正常模式不扫描，避免与 BMS 抢扫描）。 */
        ESP_ERROR_CHECK(ctrl_comm_init());
        ESP_ERROR_CHECK(ctrl_comm_start());
    }

    /* 开机画面：boot_anim 0=品牌页 / 1=小摩托 / 2=小兔子（各约 1.5s，可被"已连上"打断） */
    ui_boot_abort_cb done_cb = normal_mode ? boot_already_connected : NULL;
    if (cfg->boot_anim != BOOT_ANIM_OFF) {
        ui_draw_boot_anim(done_cb);
        ESP_LOGI(TAG, "boot anim %s shown: %dx%d yoff=%d",
                 cfg->boot_anim == BOOT_ANIM_RABBIT ? "rabbit" : "moto",
                 LCD_WIDTH, lcd_height(), lcd_y_offset());
    } else {
        ui_draw_splash(done_cb);
        ESP_LOGI(TAG, "splash shown: %dx%d yoff=%d", LCD_WIDTH, lcd_height(),
                 lcd_y_offset());
    }

    if (!normal_mode) {
        /* 进配置模式：要么连续重启 3 次，要么压根没配置过。
           ⚠ "没配置"的判据用 not_configured 而不是 !bms_mac_valid：只用"名称过滤"连板子
             是受支持的配法，那种设备 mac_valid=0 但确实已配置，不能每次开机都踢进配置页。
           ⚠ "误入保护"同样按 not_configured 关：未配置设备没有正常模式可回，
             重启只会 60 秒一次永远循环在配置页。 */
        ESP_LOGW(TAG, "enter config mode (configured=%d, AP %s)",
                 cfg->bms_mac_valid, WEB_AP_SSID);
        enter_config_mode(!not_configured);
        return;     /* app_main 返回，任务调度继续 */
    }

    /* 界面循环 */
    xTaskCreate(ui_task_fn, "ui", 4096, NULL, 5, NULL);

    ESP_LOGI(TAG, "car bms display running (bms=%s)",
             cfg->bms_type == BMS_TYPE_ANT ? "ant" :
             (cfg->bms_type == BMS_TYPE_JBD ? "jbd" : "jk"));
}
