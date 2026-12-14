/* host_main.c — 在 PC 上跑 components/ 里的**真**自检（不是 Python 镜像）
 *
 * 由 tools/run_host_selftest.py 用 MSVC 编译。存在的意义：
 *   - range_est / apt / meidisi 的黄金向量原本只在设备上开机跑一次，
 *     现场不刷固件就没人知道它红过（APT 自检就因此**一直**是红的而无人察觉）。
 *   - 这里还能加"改完代码立刻验"的行为抽查（工况、冻结、上限、丢弃计数）。
 */
#include <stdio.h>
#include <string.h>
#include <stdarg.h>
#include <stdbool.h>
#include <math.h>

#include "range_est.h"
#include "apt_proto.h"
#include "meidisi_proto.h"
#include "temp_health.h"

static int g_fail;

static void chk(const char *name, bool cond, const char *extra)
{
    printf("  %s %s%s%s\n", cond ? "OK  " : "FAIL", name,
           (cond || !extra) ? "" : "   ", (cond || !extra) ? "" : extra);
    if (!cond) g_fail++;
}

static char nb[96];
static const char *n(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(nb, sizeof(nb), fmt, ap);
    va_end(ap);
    return nb;
}

static range_est_in_t mk(float v, float p, float vol, float ah, bool fresh,
                         bool ctrl, bool bms)
{
    range_est_in_t in;
    memset(&in, 0, sizeof(in));
    in.speed_kmh   = v;
    in.power_w     = p;                 /* 本项目约定：+充 / −放 */
    in.volt        = vol;
    in.remain_ah   = ah;
    in.ctrl_online = ctrl;
    in.bms_online  = bms;
    in.fresh       = fresh;
    return in;
}

int main(void)
{
    printf("=== 1) 模块自检（components 里的黄金向量，真代码）===\n");
    chk("range_est_selftest()", range_est_selftest(), "详见上面/下面的 ESP_LOG 行");
    chk("apt_selftest()",       apt_selftest(),       "APT 帧/校验表/组帧器");
    chk("meidisi_selftest()",   meidisi_selftest(),   "美蒂斯帧/CRC16/字段");
    {
        int thf = temp_health_selftest();
        chk("temp_health_selftest()", thf == 0, "温度通道无传感器两条判据 + 不误判");
        if (thf) printf("      （%d 个用例失败，细节见上面 ESP_LOGE）\n", thf);
    }

    printf("\n=== 2) range_est 行为抽查（改完立刻验，不靠镜像）===\n");

    /* a) 重复帧不计数（2026-10-09 第 7 条订正） */
    range_est_init();
    range_est_in_t stale = mk(30.0f, -600.0f, 48.0f, 20.0f, false, true, true);
    for (int i = 0; i < 30; i++) range_est_update(&stale, 0.1f);
    chk("★ 同一帧重喂 30 次仍然学不到 k", !range_est_valid(), NULL);
    {
        range_est_diag_t dg;
        range_est_get_diag(&dg);
        chk("warm_left 未被重喂消耗", dg.warm_left == 5, n("warm_left=%d", dg.warm_left));
    }

    /* b) 新帧才攒名额 */
    range_est_in_t fresh = mk(30.0f, -600.0f, 48.0f, 20.0f, true, true, true);
    for (int i = 0; i < 4; i++) range_est_update(&fresh, 0.2f);
    chk("4 个新帧还差 1 个", !range_est_valid(), NULL);
    range_est_update(&fresh, 0.2f);
    chk("第 5 个新帧生效", range_est_valid(), NULL);
    chk("k = 30/600 = 0.05 km/Wh", fabsf(range_est_rate() - 0.05f) < 1e-5f, n("rate_x1e5=%d",
          (int)(range_est_rate() * 1e5)));

    /* c) 能量基准 + 静态上限 */
    {
        float km = range_est_km(&fresh, 1000.0f);
        chk("R = k × remain × V = 0.05×20×48 = 48km", fabsf(km - 48.0f) < 0.2f, n("km=%d", (int)km));
        float capped = range_est_km(&fresh, 30.0f);
        range_est_diag_t dg;
        range_est_get_diag(&dg);
        chk("★ 动态值被 cap 夹到 30 且 capped=1",
            fabsf(capped - 30.0f) < 0.01f && dg.capped == 1, n("km=%d capped=%d", (int)capped, dg.capped));
        range_est_km(&fresh, 1000.0f);
        range_est_get_diag(&dg);
        chk("cap 宽松时不报 capped", dg.capped == 0, NULL);
    }

    /* d) 停车/回收冻结，且回收充回电量后 R 回升 */
    {
        float r0 = range_est_km(&fresh, 1000.0f);
        range_est_in_t park = mk(0.0f, -5.0f, 48.0f, 20.0f, true, true, true);
        for (int i = 0; i < 60; i++) range_est_update(&park, 0.1f);
        chk("停车 6s：工况 stopped 且 R 一动不动",
            range_est_cond() == RANGE_COND_STOPPED && range_est_km(&fresh, 1000.0f) == r0, NULL);
        range_est_in_t regen = mk(25.0f, 800.0f, 48.0f, 20.0f, true, true, true);
        for (int i = 0; i < 30; i++) range_est_update(&regen, 0.1f);
        chk("动能回收：工况 regen 且 k 未被污染",
            range_est_cond() == RANGE_COND_REGEN && fabsf(range_est_rate() - 0.05f) < 1e-5f, NULL);
        range_est_in_t charged = mk(25.0f, 800.0f, 48.0f, 20.4f, true, true, true);
        chk("回收充回 0.4Ah → R 自动回升", range_est_km(&charged, 1000.0f) > r0, NULL);
    }

    /* e) 断链即清 k + 离线返回 -1 */
    {
        range_est_in_t off = mk(30.0f, -600.0f, 48.0f, 20.0f, true, false, true);
        range_est_update(&off, 0.1f);
        chk("★ 控制器掉一帧 → 学到的 k 作废", !range_est_valid(), NULL);
        chk("离线时 range_est_km() 返回 <0", range_est_km(&off, 1000.0f) < 0.0f, NULL);
        for (int i = 0; i < 5; i++) range_est_update(&fresh, 0.2f);
        chk("重连后重新学到 k", fabsf(range_est_rate() - 0.05f) < 1e-5f, NULL);
    }

    /* f) 丢弃计数（"学不出来"要能归因） */
    {
        range_est_init();
        range_est_in_t over = mk(200.0f, -600.0f, 48.0f, 20.0f, true, true, true);
        range_est_in_t band = mk(50.0f, -200.0f, 48.0f, 20.0f, true, true, true);  /* k=0.25 出带 */
        for (int i = 0; i < 6; i++) range_est_update(&over, 0.1f);
        for (int i = 0; i < 3; i++) range_est_update(&band, 0.1f);
        range_est_diag_t dg;
        range_est_get_diag(&dg);
        chk("drop_over / drop_band 各自计数",
            dg.drop_over == 6 && dg.drop_band == 3,
            n("over=%d band=%d", (int)dg.drop_over, (int)dg.drop_band));
        chk("两个挡点都没让 k 生效", !range_est_valid(), NULL);
    }

    /* g) 容量/总压未知 → -1（老板不能显示 "1KM" 假数据） */
    {
        range_est_in_t noAh = mk(30.0f, -600.0f, 48.0f, 0.0f, true, true, true);
        for (int i = 0; i < 5; i++) range_est_update(&noAh, 0.2f);
        chk("remain=0 时输出 -1 而不是 1KM",
            range_est_valid() && range_est_km(&noAh, 1000.0f) < 0.0f, NULL);
    }

    /* h) 参数注入：配置页"速度满量程"就是超速门限（v_max） */
    {
        range_est_cfg_t rc;
        range_est_cfg_defaults(&rc);
        chk("defaults 抄出来是出厂值（v_max=120 / p_min=50）",
            fabsf(rc.v_max_kmh - 120.0f) < 1e-6f && fabsf(rc.p_min_w - 50.0f) < 1e-6f, NULL);

        range_est_init();
        rc.v_max_kmh = 60.0f;                 /* 用户把表盘量程设成 60 */
        range_est_set_cfg(&rc);
        range_est_in_t fast = mk(70.0f, -600.0f, 48.0f, 20.0f, true, true, true);
        for (int i = 0; i < 8; i++) range_est_update(&fast, 0.2f);
        range_est_diag_t dg;
        range_est_get_diag(&dg);
        chk("★ 量程设 60 → 70km/h 判 OVERRANGE 且计入 drop_over",
            range_est_cond() == RANGE_COND_OVERRANGE && dg.drop_over == 8,
            n("cond=%d over=%d", (int)range_est_cond(), (int)dg.drop_over));
        chk("超速段不学习（k 还没建立）", !range_est_valid(), NULL);

        range_est_cfg_defaults(&rc);          /* 回到出厂 120 */
        rc.v_max_kmh = 120.0f;
        range_est_set_cfg(&rc);
        for (int i = 0; i < 5; i++) range_est_update(&fast, 0.2f);
        chk("量程放回 120 后同样 70km/h 能正常学习",
            range_est_valid() && range_est_cond() == RANGE_COND_DRIVING, NULL);
    }

    range_est_init();     /* 不留状态 */
    printf("\n==================================================\n");
    printf(g_fail ? "%d 项失败\n" : "全部通过\n", g_fail);
    return g_fail ? 1 : 0;
}
