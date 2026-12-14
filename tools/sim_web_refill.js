/* 用真实 DOM 模拟跑一遍 index.html 的 load()，验证「保存过设定 → 再次进配置页」能带出原值。
 *
 * 为什么需要它：tools/check_web_roundtrip.py 只能做静态检查（是否存在赋值语句），
 * 而本次 bug（fill() 不写 sel.value）恰好是「代码里明明有 c.metric_color[i] 被读取」
 * 却仍然回落到第一项 —— 静态检查看不出「读了没赋值」。这里直接执行真 JS 看结果。
 *
 * 用法：node tools/sim_web_refill.js
 */
'use strict';
const fs = require('fs');
const path = require('path');

const ROOT = path.dirname(__dirname);
const html = fs.readFileSync(
    path.join(ROOT, 'components', 'web_interface', 'www', 'index.html'), 'utf8');

/* ---------- 极简 DOM 桩 ---------- */
class El {
    constructor(id, tag) {
        this.id = id; this.tagName = tag || 'div';
        this._innerHTML = ''; this._value = ''; this.checked = false;
        this.style = {}; this.textContent = ''; this._options = [];
        this.classList = { add() {}, remove() {} };
    }
    set innerHTML(v) {
        this._innerHTML = v;
        /* 解析 <option value="X"> 建索引，模拟浏览器行为 */
        this._options = [...v.matchAll(/<option value="([^"]*)"/g)].map(m => m[1]);
        if (this._options.length && !this._options.includes(this._value)) {
            /* ⚠ 浏览器真实行为：innerHTML 重写后 value 未指定时回落第一个 option。
               这里必须照抄，否则「忘了写 value」的 bug 会被掩盖掉。 */
            this._value = this._options[0];
        }
    }
    get innerHTML() { return this._innerHTML; }
    set value(v) {
        const s = String(v);
        /* 只接受存在于 option 列表里的值（浏览器同此行为） */
        if (this._options.length && !this._options.includes(s)) { return; }
        this._value = s;
    }
    get value() { return this._value; }
    addEventListener() {}
    appendChild() {}
}

const registry = new Map();
function getEl(id) {
    if (!registry.has(id)) registry.set(id, new El(id));
    return registry.get(id);
}

/* 从真实 HTML 里抓出所有带 id 的元素，并区分 <select> */
const ids = [...html.matchAll(/<(select|input|textarea|div|span|button)\b[^>]*\sid="([\w]+)"/g)];
for (const m of ids) getEl(m[2]);
for (const m of html.matchAll(/<select\b[^>]*\sid="([\w]+)"/g)) {
    const e = getEl(m[1]); e.tagName = 'select';
    /* 静态 option 也要读进来 */
    const blk = html.match(new RegExp('<select[^>]*id="' + m[1] + '"[^>]*>([\\s\\S]*?)</select>'));
    if (blk) e.innerHTML = blk[1];
}
for (const m of html.matchAll(/<input\b[^>]*\sid="([\w]+)"[^>]*type="checkbox"/g)) {
    getEl(m[1]).checked = false;
}

global.document = {
    getElementById: id => (registry.has(id) ? registry.get(id) : null),
};
global.setTimeout = (fn) => 0;
global.setInterval = () => 0;
global.clearInterval = () => {};
global.confirm = () => false;
global.fetch = async () => { throw new Error('no network'); };

/* ---------- 提取并执行页面脚本 ---------- */
const script = html.match(/<script>([\s\S]*)<\/script>/)[1];
/* 去掉页面末尾的 load().catch(...) 与 addEventListener —— 避免 stub 未备齐时抛错打断 */
const body = script.replace(/^load\(\)\.catch[\s\S]*$/m, '');

/* ---------- 保存过的配置（模拟 NVS 里的已保存值，全部刻意选非默认项） ---------- */
const SAVED = {
    bms_type: 2, ble_name: 'MY-JBD-01', bms_mac: 'AA:BB:CC:DD:EE:FF',
    metric: [4, 5, 3], metric_color: [1, 2, 7],
    bottom_d: 4, bcolor: 6,
    card_bg: 10, scr_bg: 16,             /* 底色：深紫 + 近黑（非默认 NAVY） */
    temp_src: 1, tmp_g_c: 5, tmp_y_c: 45,
    pwr_max_w: 3000, pwr_chg_max_w: 1500, pwr_y_pct: 55, pwr_r_pct: 75,
    lcd_bright: 60, lcd_rot180: 1,
    scr_h: 240, scr_yoff: 30, boot_anim: 2,
    soc_r_pct: 15, soc_y_pct: 35, soc_ch: 5,
    dlt_g_mv: 40, dlt_y_mv: 90, range_mul: 1.25, ble_dto_ms: 25000,
    ble_txp: 8,                       /* 非默认档（12dBm），验证能原样带出 */
    /* 控制器（ctrl_ok=1 → 门控解锁，soc_mode=1 才不会被退回 0） */
    ctrl_type: 1, ctrl_name: 'MDS-TEST', ctrl_mac: '11:22:33:44:55:66',
    ctrl_cdir: 2,
    wheel_mm: 415, speed_max: 120, soc_mode: 1, ctrl_ok: 1,
    range_dyn: 1,                     /* 勾选框：验证 checked 回填 */
    /* 速度表分档配色 */
    sp_th: [30, 60, 90], sp_c: [5, 3, 0, 2],
};

/* 期望回填后的控件值字符串 */
const EXPECT = {
    bms_type: '2', ble_name: 'MY-JBD-01', bms_mac: 'AA:BB:CC:DD:EE:FF',
    m0: '4', m1: '5', m2: '3', c0: '1', c1: '2', c2: '7',
    bottom_d: '4', bcolor: '6', card_bg: '10', scr_bg: '16',
    temp_src: '1', tmp_g_c: '5', tmp_y_c: '45',
    pwr_max_w: '3000', pwr_chg_max_w: '1500', pwr_y_pct: '55', pwr_r_pct: '75',
    lcd_bright: '60', lcd_rot180: '1',
    scr_h: '240', scr_yoff: '30',
    soc_r_pct: '15', soc_y_pct: '35', soc_ch: '5',
    dlt_g_mv: '40', dlt_y_mv: '90', range_mul: '1.25', ble_dto_ms: '25000',
    ble_txp: '8',
    /* 控制器 */
    ctrl_type: '1', ctrl_name: 'MDS-TEST', ctrl_mac: '11:22:33:44:55:66',
    ctrl_cdir: '2',
    wheel_mm: '415', speed_max: '120', soc_mode: '1',
    /* 速度表分档配色 */
    sp_t1: '30', sp_t2: '60', sp_t3: '90',
    sp_c0: '5', sp_c1: '3', sp_c2: '0', sp_c3: '2',
};

global.fetch = async (url) => {
    if (String(url).includes('/api/config')) {
        return { ok: true, status: 200, json: async () => SAVED };
    }
    return { ok: false, status: 404, json: async () => ({}) };
};

/* 执行页面 JS，再手动调 load() */
const vm = require('vm');
vm.createContext(global);
vm.runInThisContext(body +
    '\n;globalThis.__load = load; globalThis.__pickTire = pickTire;'
    + ' globalThis.__pickSize = pickSize; globalThis.__tireSync = tireSync;'
    + ' globalThis.__renderScan = renderScan; globalThis.__scanRefilter = scanRefilter;'
    + ' globalThis.__SCAN = SCAN; globalThis.__ctrlNameAuto = ctrlNameAuto;'
    + ' globalThis.__pickSel = pickSel;');

(async () => {
    await globalThis.__load();

    let fail = 0;
    console.log('模拟「保存过设定 → 重新进入配置模式 → 页面回填」\n');
    for (const [id, want] of Object.entries(EXPECT)) {
        const el = registry.get(id);
        const got = el ? el.value : '(缺元素)';
        const ok = got === want;
        if (!ok) fail++;
        console.log('  ' + (ok ? 'OK  ' : 'FAIL') +
            ' #' + id.padEnd(13) + ' 期望=' + want.padEnd(12) + ' 实际=' + got);
    }
    /* 复选框与只读显示单独看 */
    /* boot_anim 原是复选框，2026-09-22 改为三选下拉（0=品牌页 1=小摩托 2=小兔子） */
    const ck = registry.get('boot_anim');
    const ckOk = ck && ck.value === '2';
    if (!ckOk) fail++;
    console.log('  ' + (ckOk ? 'OK  ' : 'FAIL') + ' #boot_anim     期望=2            实际=' + (ck ? ck.value : '?'));
    const bv = registry.get('lcd_bright_v');
    /* 亮度全程是百分比 → 页面上必须带 % 单位（以前只显示裸数字，量纲看着不对） */
    const bvOk = bv && bv.textContent === '60%';
    if (!bvOk) fail++;
    console.log('  ' + (bvOk ? 'OK  ' : 'FAIL') + ' #lcd_bright_v  期望=60%(带单位)  实际=' + (bv ? bv.textContent : '?'));
    /* 勾选框按 checked 判定（不是 value） */
    const rd = registry.get('range_dyn');
    const rdOk = rd && rd.checked === true;
    if (!rdOk) fail++;
    console.log('  ' + (rdOk ? 'OK  ' : 'FAIL') + ' #range_dyn    期望=checked     实际=' + (rd ? rd.checked : '?'));

    /* 两级轮胎规格选择器：不入库，只做"填一次轮径" + "按当前轮径对齐两级"。
       保存的配置里 wheel_mm=415 不在表里 → 首屏尺寸/规格都为空，且 415 不被覆盖。 */
    console.log('\n轮胎规格（两级）→ 轮径联动（#tire_size / #tire_spec 不写 NVS）');
    const tsz = registry.get('tire_size'), ts = registry.get('tire_spec'), wm = registry.get('wheel_mm');
    const step = (name, ok, got) => {
        if (!ok) fail++;
        console.log('  ' + (ok ? 'OK  ' : 'FAIL') + ' ' + name.padEnd(36) + ' 实际=' + got);
    };
    step('首屏：415 不在表里 → 尺寸留空', tsz && tsz.value === '', tsz ? (tsz.value || '(空)') : '?');
    step('首屏：规格列表只有占位项', ts && ts._options.length === 1, ts ? ts._options.length : '?');
    step('首屏：不覆盖已保存的轮径', wm && wm.value === '415', wm ? wm.value : '?');
    globalThis.__pickSize('14');
    step('选 14 寸 → 列表只列该组(13+1)', ts && ts._options.length === 14, ts ? ts._options.length : '?');
    step('选尺寸不改轮径', wm.value === '415', wm.value);
    globalThis.__pickTire('516');                      /* 100/80-14 */
    step('选 100/80-14 → 轮径填 516', wm.value === '516', wm.value);
    globalThis.__tireSync();
    step('tireSync：尺寸自动对上 14', tsz.value === '14', tsz.value);
    step('tireSync：规格自动对上 516', ts.value === '516', ts.value);
    wm.value = '415'; globalThis.__tireSync();          /* 用户手改成表外值 */
    step('手改 415 → 规格回落自定义', ts.value === '', ts.value || '(空=自定义)');
    step('手改的值不被回写覆盖', wm.value === '415', wm.value);
    globalThis.__pickSize('13');
    step('切到 13 寸 → 列表换成该组(9+1)', ts._options.length === 10, ts._options.length);

    /* ---------- 扫描列表的名称过滤（2026-10-27 补，与 2.4 那份同一套断言） ----------
     * 用户报"填了名称过滤，扫描还是带出一堆不相关的名字"。查清是 renderScan() 从头到尾
     * 没看过过滤词（后端 bms_scanner_on_disc 也不看），而页面文案早就承诺过"只影响列表显示谁"。
     * 静态检查看不出这种"字段读得见、就是没人用"，所以这里用真 DOM 桩把筛/不筛的几种组合跑一遍。 */
    console.log('\n扫描列表按名称过滤（前端筛，规则须与固件 strcasestr 一致）');
    const ITEMS = [
        { mac: 'AA:01', name: 'JK-BMS-01', rssi: -40, type: 'jk' },
        { mac: 'AA:02', name: 'MDS-775', rssi: -55, type: '' },
        { mac: 'AA:03', name: 'ant-99', rssi: -70, type: 'ant' },
        { mac: 'AA:04', name: '', rssi: -80, type: '' },       /* 无名设备 */
    ];
    const bsel = registry.get('scan_sel'), bst = registry.get('scan_state');
    const bopt = () => bsel._options.join(',');
    registry.get('ble_name').value = '';        /* load() 回填的是 'MY-JBD-01'，先清成"没过滤词" */
    globalThis.__renderScan(ITEMS, false, 'bms');
    step('过滤词为空 → 4 条全列出（含无名）', bsel._options.length === 4, bopt());
    step('无过滤词时不报"筛出"', /已发现 4 个/.test(bst.textContent)
        && !/筛出|含/.test(bst.textContent), bst.textContent);

    registry.get('ble_name').value = 'jk';
    globalThis.__scanRefilter('bms');
    step('★ 小写「jk」命中 JK-BMS-01（大小写不敏感 + 子串，与固件同规则）',
        bopt() === 'AA:01', bopt());
    step('计数同时报"发现 4 / 筛出 1"（只报一个数就会被当成扫不到）',
        /4 个/.test(bst.textContent) && /1 个/.test(bst.textContent), bst.textContent);

    registry.get('ble_name').value = 'mds';
    globalThis.__scanRefilter('bms');
    step('★ 换成「mds」立刻重筛出 MDS-775，不用重新扫描', bopt() === 'AA:02', bopt());

    registry.get('ble_name').value = 'zzz';
    globalThis.__scanRefilter('bms');
    step('填了命中不了的词 → 只剩占位项，且占位话说清是"过滤词没命中"',
        bsel._options.length === 1 && /过滤词没命中/.test(bsel._innerHTML),
        bsel._innerHTML.replace(/<[^>]*>/g, ''));

    registry.get('ble_name').value = '99';
    globalThis.__scanRefilter('bms');
    step('无名设备在非空过滤词下不显示（固件那边也没名字可匹配）', bopt() === 'AA:03', bopt());

    registry.get('ble_name').value = '';
    globalThis.__scanRefilter('bms');
    step('清空过滤词 → 立刻回到全量（不会把设备"筛没了"要重扫才回来）',
        bsel._options.length === 4, bopt());

    /* 选中项与筛后列表必须自洽：留着选项指向一台已经看不见的设备，
       填进配置的 MAC 就不是用户看到的那台（这类错配极难归因）。 */
    registry.get('ble_name').value = 'j';
    globalThis.__scanRefilter('bms');
    registry.get('scan_sel').value = 'AA:01';
    registry.get('ble_name').value = 'mds';
    globalThis.__scanRefilter('bms');
    step('★ 原选中设备被筛掉时不硬保留（选项落到占位项，不会指向看不见的设备）',
        bsel.value === 'AA:02' || bsel.value === '', bsel.value);
    registry.get('ble_name').value = '';
    globalThis.__scanRefilter('bms');
    bsel.value = 'AA:03';
    registry.get('ble_name').value = 'ant';
    globalThis.__scanRefilter('bms');
    step('原选中设备仍在筛后列表 → 选择保留', bsel.value === 'AA:03', bsel.value);
    /* 筛过的列表里选中，类型仍要从**全量** items 回查（只存筛后的就会查不到、把类型填错） */
    await globalThis.__pickSel('AA:03', 'bms');
    step('筛后仍能按 MAC 回查到类型（ANT → bms_type=1）',
        registry.get('bms_mac').value === 'AA:03' && registry.get('bms_type').value === '1',
        registry.get('bms_mac').value + '/' + registry.get('bms_type').value);

    /* 控制器卡：选「美蒂斯」自动带出 MDS —— 页面注释承诺"列表立刻清爽"，现在得真做到 */
    console.log('\n控制器卡：选美蒂斯带出 MDS 后，列表必须当场只剩 MDS');
    const csel = registry.get('ctrl_scan_sel');
    registry.get('ctrl_name').value = '';
    globalThis.__renderScan(ITEMS, false, 'ctrl');
    step('未带出前 4 条全列', csel._options.length === 4, csel._options.join(','));
    globalThis.__ctrlNameAuto();
    step('★ ctrlNameAuto() 填上 MDS 并当场重筛（不是等下一次轮询）',
        registry.get('ctrl_name').value === 'MDS' && csel._options.join(',') === 'AA:02',
        registry.get('ctrl_name').value + ' / ' + csel._options.join(','));

    console.log('\n' + '='.repeat(54));
    console.log(fail ? (fail + ' 项未带出 ✗') : '全部带出 ✓');
    process.exit(fail ? 1 : 0);
})();
