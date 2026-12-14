# -*- coding: utf-8 -*-
"""
0929 外壳「放大版」 —— 适配 2.4 寸 ST7789 240x320 「8 针」模块
=====================================================================
不做新设计，只把 0929 的上盖/下盖按同一套结构关系放大，模块从 3.2/2.8 寸换成 2.4 寸。
所有比例关系、板厚、止口、圆角、螺钉规格均沿用 0929 实测值。
★ 唯一例外：用户要求「长度不能超过 80」，见文件头「紧凑版」一节 —— 那里把螺钉
  从 M2.5 降到 M2（并收了间隙/止口/壁厚），否则 080 物理上做不到。

【0929 实测结构（放大依据）】外形 73x36x8（上盖）/ 73x36x8（下盖），总厚 16
  上盖：前板 1.0mm；窗口 42.70x22.70 = 1.9 寸有效区；正面 45°x0.5 遮光唇；
        内腔 62.5x30 x 7.0 深；外侧壁 5.25(X) / 3.00(Y)；
        背面最后 1.0mm 外形内缩 2.0mm（73->69, 36->32）= 止口凸台，圆角 R1
  下盖：后壁 1.0mm；开口 69x32（与上盖止口配合）；外壁 2.0mm；直棱柱
  螺钉：M2.5 自攻 x4，位于距外形角 3.5mm 处；下盖背面 Ø5.2x1.05 沉头坑
        + Ø2.6 过孔；上盖 Ø2.05 底孔（前端留 2.0mm 实心）
  外形圆角：R3（上下盖竖直棱），上盖正面 4 条边再倒 R3（枕头形）

【模块实测（2.4 寸 8 针机械图纸 GoldenMorning，12.9332 px/mm 标定，比例尺与标注互验）】
  46.90 x 71.00（PCB 轮廓）；金属壳 43.50 x 61.10（居中，距 PCB 长轴两端 4.95）；
  另有 42.72 与 58.80 两级台阶
  有效区 VA 37.42 x 49.66
    - 短轴方向：两侧各 4.74，居中
    - 长轴方向：距"排针侧"边 7.95（= 2.50 + 2.80 + 2.65 链式标注），另一端 13.39
    - 同轴 49.80「壳」比 VA 大 0.14（几乎与 VA 重合）
  安装孔 4 个：孔距 37.70（短轴）× 约 65.0（长轴），孔径约 Ø2.0
  8 针排针：位于「长轴一端」的短边上，行中心距该边 2.10；
            首针距邻边 14.56 = (46.90-17.78)/2，节距 2.5400（8 针跨 17.78，短轴方向居中）
  ⚠ 本图纸**没有厚度剖面**（下半页是"定制流程"营销图），故：
     总厚 3.8000（玻璃面 -> PCB 背面）与 排针伸出 PCB 背面 7.5000 沿用同系列 2.8 寸图纸的数值。
     两者对装配都不敏感：腔深 ±0.3 只是面板前/后移一点；排针留 0.5 余量。
     拿到实物请量一下"玻璃面→PCB背面"和"PCB背面→排针尖端"，不对的话改 MOD_T / PIN_OUT 即可。

【0929 原比例放大后的关键尺寸（= original 版）】
  外形 82.5 x 53.9，总厚 14.3（上盖 4.8 + 下盖 9.5）
  内腔（模块腔）72.0 x 47.9 x 3.8 深
  窗口 49.66 x 37.42，左 19.14 / 右 13.70 / 上下各 8.24   ← 左右不对称
  不放电池，下盖内腔为空腔 + 0929 式两条加强筋 + 两个出线孔
  ★下盖 9.5（0929/3.2 寸版为 7.5）：本系列排针伸出 7.5，3.2 寸版下盖内空只有 6.0，
    装排针会顶穿底壁；9.5 给出 8.0 内空。

=====================================================================
★★★ 当前版：tight80 —— 内腔卡死 PCB 尺寸 / 螺钉 M2.5 / 外形长 80.00
      （用户 2026-10-12 指定：「2.4的按PCB尺寸，把内壁尺寸限制死，
        螺丝还是用M2.5的，成品外径长80mm」；并要求"先别考虑薄壁问题"）
=====================================================================
【三条硬约束怎么同时满足】
  ① 内腔 = PCB 轮廓：MOD_W 71.00 / MOD_H 46.90，CLEAR = 0（内壁尺寸限制死）
  ② 外形长 = 80.00  ->  2·WALL_X = 80.00 - 71.00 = 9.00  ->  WALL_X = 4.50
  ③ 螺钉回 M2.5：Ø2.05 底孔 / Ø2.60 过孔 / Ø5.20 沉头（= 0929 原规格）
  H = MOD_H + 2·WALL_Y = 46.90 + 6.00 = 52.90（WALL_Y 沿用 0929 的 3.00，不受 80 约束）

【4.50 这一侧怎么分（从外形往里）】
  ┌ 外壁 1.55         ← INSET（上盖止口内缩 = 这一段的宽度）
  │ 止口带 2.95       ← 上盖背面最后 1mm 只剩这一段，里面塞 Ø2.05 螺钉柱
  └ 内腔壁 = PCB 边
  止口带 2.95 = Ø2.05 + t_out 0.45 + t_in 0.45

【★ 一个必须知道的 trade-off（"不考虑薄壁"也绕不开）】
  在这条链上  t_out + 沉头圈边 = WALL_X - 3.625 = 0.875（定值），
  两个数此消彼长，**等分时最小壁面取到极大值 0.4375mm**。本版取 0.45 / 0.45 / 0.425：
      t_in       = SCR_S - Ø2.05/2 - INSET      = 0.45
      t_out      = WALL_X - SCR_S - Ø2.05/2     = 0.45
      沉头圈边   = R_OUT - Ø5.20/2              = 0.425
  ★ 这三处已经不可能再厚了 —— 不是"暂时不管薄壁"，而是 80mm + M2.5 + Ø5.2 沉头
    这个组合的数学上限。要 0.8mm 壁面就必须回到 compact 版（换 M2 + 长 79.9）。
  ⚠ 沉头圈边 0.425mm 意味着：摔一下/拧猛了，角上那圈薄边可能崩。可接受就这么用。

【其它随之改变的】
  R_CAV 1.00 -> 0.00：内腔卡死在 PCB 尺寸后，**任何腔角圆角都会啃 PCB 直角**
    （侵入量 = 0.2929·R），所以内腔四角必须是直角。
  INSET 1.55 / INSET_D 1.85（上下盖配合间隙 0.30，与其余版本一致）
  R_OUT = SCR_S = 3.025（螺钉落在圆角弧圆心 -> 到外形边界净距最大 = R_OUT）
  窗口：左 17.49 / 右 12.05 / 上下各 7.34；下盖开口 76.90 x 49.20
  出线孔 Ø9 @(14.00, 25.00)、Ø5 @(41.40, 46.55)（落在上侧加强筋里）

【其它两个版本（改文件末尾的 VARIANT 切换）】
  compact  —— 内腔 +0.6、M2、外形长 79.90，三处壁面全 0.85（DFM 干净）
  original —— 0929 原比例放大、M2.5、外形长 82.50

=====================================================================
历史记录：compact 版（长度 ≤ 80，M2）是怎么省出 2.6 的
=====================================================================
【为什么 0929 原比例到不了 80】长向尺寸 = MOD_W + 2·CLEAR + 2·WALL_X，
  而 WALL_X 被"模块间隙 + 转角螺钉柱"锁死：
      WALL_X ≥ INSET(止口内缩) + PILOT_D(自攻底孔) + 2 × 最薄壁(0.80)
  代 M2.5 的实测值（INSET 1.50 / Ø2.05 / t 0.80）-> WALL_X ≥ 5.15
      -> W ≥ 71.0 + 1.0 + 10.30 = 82.3，**在"壁面 0.8mm"前提下无法 ≤ 80**。
  （tight80 版就是把这 0.8 让到 0.45 才换来的 80 —— 见上。）
【compact 版怎么省出 2.6】
  ① CLEAR   0.50 -> 0.30   （单边省 0.20 x2）
  ② 螺钉     M2.5 -> M2     （Ø2.05 -> Ø1.60，沉头 Ø5.2 -> Ø3.30）★关键
  ③ INSET   1.50 -> 0.85   （止口带变窄，让 Ø1.6 两侧各留 0.85）
  ④ WALL_X  5.25 -> 4.15
  合计 2·(0.20) + 2·(1.10) = 2.60 -> 外形长 82.5 -> 79.90 ✓
【三联约束：螺钉 - 外形圆角 - 沉头圈（改一个必须重解）】
  螺钉中心到外形边界的净距，在 SCR_S == R_OUT 时取到**最大值 = R_OUT**
  （螺钉正好落在圆角弧的圆心上；偏离这个关系净距只会更小）。于是：
      t_in   = SCR_S - Ø底孔/2 - INSET   = 0.85      （指向腔体一侧）
      t_out  = WALL_X - SCR_S - Ø底孔/2  = 0.85      （指向外形一侧）
      沉头圈边 = R_OUT - 沉头Ø/2         = 0.85      （角上最薄处）
  化简后只有两条式子，很好记：
      ★ WALL_X = R_OUT + 1.65
      ★ W(长)  = 76.0 + 2·CLEAR + 沉头Ø
  → 「模块间隙」与「沉头圈口径」此消彼长，只能二选一：
      CLEAR 0.15+Ø3.60 / 0.20+Ø3.50 / 0.25+Ø3.40 / 0.30+Ø3.30
    本版取 CLEAR 0.30（模块好装）+ Ø3.30。
  实测教训：R_OUT 保留 3.00 时角上沉头圈边只剩 0.46 -> thin_wall 报 20 处
  0.74~0.76mm（全在 Z 13.7/14.0 的沉头坑边）；把 R_OUT 对齐到 SCR_S 才到 0.85。
【第四个坑：腔体内圆角会"啃"PCB 直角】
  腔体四角内圆角 R_CAV 的侵入量 = R_CAV·(1-1/√2) = 0.2929·R_CAV，必须 < CLEAR。
  R_CAV 1.00 时是 0.293，几乎等于 CLEAR 0.30 -> 实测 PCB ∩ 上盖 = 0.0195mm³（四个角
  各啃掉 0.09mm 深的小三角）。本版把 R_CAV 降到 0.70（侵入 0.205，留 0.095 余量）。
【紧凑版关键尺寸】
  外形 79.90 x 53.50，总厚 14.3（上盖 4.8 + 下盖 9.5，不变）
  内腔 71.60 x 47.50 x 3.8 深；窗口 49.66 x 37.42（左 17.44 / 右 12.00 / 上下各 7.64）
  止口 0.85 内缩 x 1.0 高；下盖开口 1.15 内缩（配合间隙 0.30）
  螺钉 M2 自攻 x4，距边 2.50；外形圆角 R2.50；腔角 R0.70
【沉头圈口径 —— 买螺钉时注意】
  角上沉头圈只做到 Ø3.30（再大角上就破口）。常见 M2 十字沉头头径 3.5~3.8。
  三个选择：
    a) 买 **M2 小头沉头**（头径 ≤3.3，很常见，如 GB819 M2 的小头版）或 M2 盘头；
    b) 用 Ø3.50 沉头圈 → 需把 CLEAR 让到 0.20（改 `CLEAR=0.20, CB_D=3.50`，
       WALL_X/R_OUT/SCR_S/INSET 不变，长仍是 79.90）—— 模块会紧 0.1；
    c) 不做沉头，用 Ø2.30 通孔 + M2 盘头（头高 1.3 会露出底面 1.3mm）。
  版本切换：改文件下方 `VARIANT = "tight80" / "compact" / "original"`。

运行：PYTHONIOENCODING=utf-8 <venv>/python.exe tools/gen_case_2p4_8pin.py
"""
import os
import sys

from OCP.gp import gp_Pnt, gp_Dir, gp_Ax2
from OCP.BRepPrimAPI import BRepPrimAPI_MakeBox, BRepPrimAPI_MakeCylinder
from OCP.BRepAlgoAPI import BRepAlgoAPI_Cut, BRepAlgoAPI_Fuse
from OCP.BRepFilletAPI import BRepFilletAPI_MakeFillet, BRepFilletAPI_MakeChamfer
from OCP.BRepTools import BRepTools
from OCP.TopExp import TopExp_Explorer
from OCP.TopAbs import TopAbs_EDGE, TopAbs_FACE, TopAbs_WIRE
from OCP.TopoDS import TopoDS
from OCP.BRepAdaptor import BRepAdaptor_Curve, BRepAdaptor_Surface
from OCP.GeomAbs import GeomAbs_Line, GeomAbs_Plane
from OCP.Bnd import Bnd_Box
from OCP.BRepBndLib import BRepBndLib
from OCP.STEPControl import STEPControl_Writer, STEPControl_AsIs
from OCP.BRepMesh import BRepMesh_IncrementalMesh
from OCP.StlAPI import StlAPI_Writer


# ============================ 参数 ============================
# ★ 版本选择（三套参数同一个脚本，见文件头）：
#   "tight80"  —— ★当前版：内腔卡死在 PCB 尺寸、螺钉 M2.5、外形长 80.00（用户 2026-10-12 指定）
#   "compact"  —— 上一版：内腔 +0.6、螺钉 M2、外形长 79.90（薄壁全 0.85，DFM 友好）
#   "original" —— 0929 原比例放大：内腔 +1.0、螺钉 M2.5、外形长 82.5
# 也可用命令行指定：python tools/gen_case_2p4_8pin.py compact
VARIANT = sys.argv[1] if len(sys.argv) > 1 else "tight80"

P = dict(
    # ---- 模块（2.4 寸 8 针，实测）----
    MOD_W    = 71.0, MOD_H = 46.9, MOD_T = 3.8,
    # AA 偏移/尺寸：MOD_W 方向(长轴) 距"远离排针端" 13.39（排针侧为 7.95，偏心）；
    #              MOD_H 方向(短轴) 两侧各 4.74，居中
    AA_X0    = 13.39, AA_Y0 = 4.74, AA_W = 49.66, AA_H = 37.42,
    # 排针行：位于 MOD_W 大端（与 3.2/2.8 寸版一致，线从右端出），行中心距该端 2.10
    PIN_EDGE = 2.10,
    PIN_OUT  = 7.50,      # 排针伸出 PCB 背面长度（图纸未给，沿用同系列 2.8 寸图纸的 11.30-3.80）
    # ---- 沿用 0929 的结构比例 ----
    CLEAR    = 0.50,      # 模块单边间隙
    WALL_X   = 5.25,      # 左右壁厚（0929 实测）
    WALL_Y   = 3.00,      # 上下壁厚（0929 实测）
    PLATE_T  = 1.00,      # 前板厚（0929 实测）
    TONGUE   = 1.00,      # 背口止口高（0929 实测）
    INSET    = 1.50,      # 上盖止口内缩量（0929 实测 2.00；原版取 1.50，紧凑版 0.90）
    INSET_D  = 2.00,      # 下盖开口内缩量 = 下盖外壁厚（0929 实测 2.00，本版不变）
    R_OUT    = 3.00,      # 外形圆角（0929 实测）
    R_FRONT  = 3.00,      # 上盖正面边圆角（0929 实测）
    R_CAV    = 1.00,
    R_WIN    = 2.00,      # 0929 窗口 R2
    LIP      = 0.40,      # 45° 遮光唇（0929 为 0.5；此处 0.5 内核算不出，取 0.4）
    # ★ 止口内缩量 0929 = 2.00，本版取 1.50：
    #   上盖止口带（最后 1mm 外圈）里，Ø 底孔与止口外壁之间只剩 (SCR_S - PILOT_D/2 - INSET)。
    #   INSET=2.00 / 螺钉 3.50 时它只有 0.475mm（0929 原型 0.46mm）-> 嘉立创 DFM 薄壁检测报红。
    #   减小 INSET 是唯一既不动外形、又不动腔体、又能让止口整圈连续（不用四角加实心块）的杠杆：
    #   INSET=1.50 + 螺钉 3.40 -> 止口带两侧壁厚 0.875 / 0.825mm，四角与 0929 完全一致。
    #   ★ 紧凑版（≤80）再压：INSET=0.90 + 螺钉 2.525 + Ø1.60 -> 两侧壁厚 0.825 / 0.825mm。
    # ---- 下盖：照 0929(1.9寸) 的做法，加强筋为「整条横边」----
    #  0929 实测：内底面上两条 9.0 宽 x 5.0 高的加强筋 + 2.0x2.0 边圈（右段）
    #  本版：筋拉通整条长边（X 到腔壁），取消边圈 —— 既合用户要求，也消掉嘉立创 DFM 的两处薄壁
    LOWER_H  = 9.50,      # ★9.50 而非 7.50：留 8.00 内空给 7.50 长的排针（见文件头说明）
    BACK_T   = 1.50,      # 底壁厚（0929 为 1.0，本版 1.5 更结实）
    RIB_W    = 9.00,      # 加强筋宽（0929 = 9.00）
    RIB_H    = 5.00,      # 加强筋高（0929 = 5.00，自内底面起）
    HOLE_A   = (14.25, 24.60, 9.00),   # Ø9 出线孔（按 2.8 寸版等比缩到 W=82.5）
    HOLE_B   = (41.40, 48.30, 5.00),   # Ø5 出线孔（落在下侧加强筋 42.90..51.90 内）
    # ★ 两个孔都随 W/H 变化，紧凑版另给一组（见下方 P.update）
    # ---- 螺钉（原版 0929 同规格 M2.5；紧凑版降为 M2，见文件头）----
    SCR_S    = 3.40,      # 距外形角（0929 = 3.50；原版 3.40，紧凑版 2.525）
    CB_D     = 5.20, CB_T = 1.00,      # 沉头坑
    CLR_D    = 2.60,                    # 下盖过孔
    PILOT_D  = 2.05, PILOT_Z0 = 1.50,   # 上盖底孔（前端留 1.5 实心）
)

# ============================ 版本参数表 ============================
# ★ 所有版本共用「螺钉 - 外形圆角 - 沉头圈」这条链，只是取值不同。链的推导：
#   螺钉中心到外形边界的净距在 SCR_S == R_OUT 时取**最大值 = R_OUT**
#   （螺钉正好落在圆角弧的圆心上；偏离这个关系净距只会更小）。于是：
#       t_in   = SCR_S - PILOT_D/2 - INSET      （指向腔体一侧）
#       t_out  = WALL_X - SCR_S - PILOT_D/2     （指向外形一侧）
#       沉头圈边 = R_OUT - CB_D/2                （角上最薄处）
#   且三者满足  t_out + 沉头圈边 = WALL_X - 3.625（M2.5）/ WALL_X - 2.60（M2）
#   —— 壁面越厚，沉头圈边就越薄，是一对硬 trade-off。
VARIANTS = {
    # ------------------------------------------------------------------
    # ★ 当前版（用户 2026-10-12 指定：内腔卡死 PCB 尺寸 / M2.5 / 外形长 80.00）
    #   W = PCB 71.0 + 2 x 4.50 = 80.00  ；  H = PCB 46.9 + 2 x 3.00 = 52.90
    #   4.50 的断面分配（从外向内）：外壁 1.55 | 止口带 2.95（含 Ø2.05 螺钉柱）| 内腔
    #   ★ 在「M2.5 + Ø5.20 沉头 + WALL_X 4.50」这套约束下，t_in / t_out / 沉头圈边
    #     三者之和固定，等分时最小壁面取到极大值 0.4375mm。本表取 0.45 / 0.45 / 0.425，
    #     是这套约束下最好的解 —— 已经是"不再考虑薄壁"的极限，不是随手写的。
    # ------------------------------------------------------------------
    "tight80": dict(
        CLEAR   = 0.00,      # 内腔 = PCB 尺寸（用户：把内壁尺寸限制死）
        WALL_X  = 4.50,      # → 外形长 80.00
        INSET   = 1.55, INSET_D = 1.85,
        PILOT_D = 2.05, CLR_D = 2.60, CB_D = 5.20, CB_T = 1.00,   # ← 回到 0929 的 M2.5
        SCR_S   = 3.025, R_OUT = 3.025,
        R_CAV   = 0.00,      # ★ 内腔四角必须是直角，否则任何圆角都会啃掉 PCB 直角
        HOLE_A  = (14.00, 25.00, 9.00),   # Ø9：夹在两条筋之间（筋 Y 1.85..10.85 / 42.05..51.05）
        HOLE_B  = (41.40, 46.55, 5.00),   # Ø5：落在上侧加强筋里
    ),
    # ------------------------------------------------------------------
    # 上一版：内腔 +0.6、M2、外形长 79.90（三处壁面全 0.85，DFM 干净）
    #   WALL_X = R_OUT + 1.65 ；  W(长) = 76.0 + 2·CLEAR + 沉头Ø
    # ------------------------------------------------------------------
    "compact": dict(
        CLEAR = 0.30, WALL_X = 4.15, INSET = 0.85, INSET_D = 1.15,
        PILOT_D = 1.60, CLR_D = 2.20, CB_D = 3.30, CB_T = 0.85,
        # ★ R_CAV 0.70 -> 1.00（用户 2026-10-12 指定「紧凑版腔角改成 R1」）
        #   注意：腔角圆角对 PCB 直角的侵入量 = R_CAV·(1-1/√2) = 0.2929·R_CAV
        #   R1.00 -> 0.2929，而 CLEAR = 0.300，只剩 0.0071mm 余量，
        #   布尔/网格容差会把这点余量吃掉 -> fit_check 会报一个很小的 PCB∩上盖 干涉。
        #   真机上 PCB 四角有铣刀圆角，实际不会顶；要干净数据就把 CLEAR 加到 0.35（长变 80.00）。
        SCR_S = 2.50, R_OUT = 2.50, R_CAV = 1.00,
        HOLE_A = (14.00, 25.00, 9.00), HOLE_B = (41.40, 47.50, 5.00),
    ),
    # ------------------------------------------------------------------
    # 0929 原比例放大版：内腔 +1.0、M2.5、外形长 82.5
    # ------------------------------------------------------------------
    "original": dict(),
}
P.update(VARIANTS[VARIANT])
SCR_NAME = {"tight80": "M2.5", "compact": "M2", "original": "M2.5"}[VARIANT]

# ---- 复核（任一条不满足直接挂，别等到渲染/thin_wall 才发现）----
_t_in  = P["SCR_S"] - P["PILOT_D"] / 2.0 - P["INSET"]
_t_out = P["WALL_X"] - P["SCR_S"] - P["PILOT_D"] / 2.0
_t_cb  = P["R_OUT"] - P["CB_D"] / 2.0
_intr  = P["R_CAV"] * (1.0 - 1.0 / 2 ** 0.5)   # 腔体圆角对 PCB 直角的侵入量
assert abs(P["R_OUT"] - P["SCR_S"]) < 1e-9, "R_OUT 必须 = SCR_S（圆角弧圆心对准螺钉）"
assert P["INSET_D"] > P["INSET"], "下盖开口内缩必须大于上盖止口内缩"
assert 71.0 + 2 * P["CLEAR"] + 2 * P["WALL_X"] <= 80.0 + 1e-9, "外形长度超 80"
assert _intr <= P["CLEAR"] + 1e-9, "腔体圆角侵入 %.3f > 模块间隙 %.3f，PCB 角会被啃" % (_intr, P["CLEAR"])
assert min(_t_in, _t_out, _t_cb) > 0.0, "螺钉柱/沉头圈已经破口"
print("[%s] 螺钉 %s  止口带两壁 %.3f / %.3f ；沉头圈边 %.3f ；外形 %.2f x %.2f ；腔角侵入 %.3f"
      % (VARIANT, SCR_NAME, _t_in, _t_out, _t_cb,
         71.0 + 2 * P["CLEAR"] + 2 * P["WALL_X"], 46.9 + 2 * P["WALL_Y"], _intr))

# 每个版本各占一个目录，互不覆盖
O = {"tight80":  "analysis/外壳_2.4寸8针",
     "compact":  "analysis/外壳_2.4寸8针_紧凑版79.9",
     "original": "analysis/外壳_2.4寸8针_原版82.5"}[VARIANT]
os.makedirs(O, exist_ok=True)


# ============================ 工具 ============================
def rbox(x0, y0, z0, x1, y1, z1, r=0.0):
    """带竖直(Z向)圆角的盒"""
    b = BRepPrimAPI_MakeBox(gp_Pnt(x0, y0, z0), gp_Pnt(x1, y1, z1)).Shape()
    if r <= 0:
        return b
    mk = BRepFilletAPI_MakeFillet(b)
    e = TopExp_Explorer(b, TopAbs_EDGE)
    while e.More():
        ed = TopoDS.Edge(e.Current())
        c = BRepAdaptor_Curve(ed)
        if c.GetType() == GeomAbs_Line:
            d = c.Line().Direction()
            if abs(abs(d.Z()) - 1.0) < 1e-7:
                mk.Add(r, ed)
        e.Next()
    mk.Build()
    return mk.Shape()


def pcyl(x, y, z, r, h):
    return BRepPrimAPI_MakeCylinder(gp_Ax2(gp_Pnt(x, y, z), gp_Dir(0, 0, 1)), r, h).Shape()


def cut(a, b):
    return BRepAlgoAPI_Cut(a, b).Shape()


def fuse(a, b):
    return BRepAlgoAPI_Fuse(a, b).Shape()


def face_at_z(shape, z, tol=1e-6):
    """取位于 z 高度、且法线为 ±Z 的平面面"""
    e = TopExp_Explorer(shape, TopAbs_FACE)
    while e.More():
        f = TopoDS.Face(e.Current())
        ad = BRepAdaptor_Surface(f)
        if ad.GetType() == GeomAbs_Plane:
            n = ad.Plane().Axis().Direction()
            if abs(abs(n.Z()) - 1.0) < 1e-6:
                bb = Bnd_Box(); BRepBndLib.Add_s(f, bb)
                c1, c2 = bb.CornerMin(), bb.CornerMax()
                if abs(c1.Z() - z) < tol and abs(c2.Z() - z) < tol:
                    return f
        e.Next()
    return None


def round_front(shape, r):
    """把 Z=0 正面的一圈边全部倒圆（0929 的枕头形）"""
    f = face_at_z(shape, 0.0)
    mk = BRepFilletAPI_MakeFillet(shape)
    e = TopExp_Explorer(f, TopAbs_EDGE)
    n = 0
    while e.More():
        mk.Add(r, TopoDS.Edge(e.Current())); n += 1
        e.Next()
    mk.Build()
    print("    正面倒圆 R%.1f，边数 %d" % (r, n))
    return mk.Shape()


def chamfer_window(shape, d):
    """给正面窗口开口打 45° 遮光唇；内核算不出时退回 R 圆角"""
    f = face_at_z(shape, 0.0)
    outer = BRepTools.OuterWire_s(f)
    edges = []
    e = TopExp_Explorer(f, TopAbs_WIRE)
    while e.More():
        w = TopoDS.Wire(e.Current())
        if not w.IsSame(outer):
            ee = TopExp_Explorer(w, TopAbs_EDGE)
            while ee.More():
                edges.append(TopoDS.Edge(ee.Current())); ee.Next()
        e.Next()
    for mode in ("chamfer", "fillet"):
        try:
            if mode == "chamfer":
                mk = BRepFilletAPI_MakeChamfer(shape)
                for ed in edges:
                    mk.Add(d, d, ed, f)
            else:
                mk = BRepFilletAPI_MakeFillet(shape)
                for ed in edges:
                    mk.Add(d, ed)
            mk.Build()
            if mk.IsDone():
                print("    窗口遮光唇 %s %.2f  OK（边数 %d）" % (mode, d, len(edges)))
                return mk.Shape()
        except Exception as ex:
            print("    窗口遮光唇 %s 失败，换法：%s" % (mode, type(ex).__name__))
    print("    !! 遮光唇跳过（窗口为直角口）")
    return shape


# ============================ 几何推导 ============================
CAV_W = P["MOD_W"] + 2 * P["CLEAR"]          # 82.2
CAV_H = P["MOD_H"] + 2 * P["CLEAR"]          # 52.0
W = CAV_W + 2 * P["WALL_X"]                  # 92.7
H = CAV_H + 2 * P["WALL_Y"]                  # 58.0
CX0, CX1 = P["WALL_X"], W - P["WALL_X"]      # 腔 5.25 .. 87.45
CY0, CY1 = P["WALL_Y"], H - P["WALL_Y"]      # 腔 3.00 .. 55.00
MX0, MY0 = CX0 + P["CLEAR"], CY0 + P["CLEAR"]  # 模块 5.75 / 3.50

UPPER_H = P["PLATE_T"] + P["MOD_T"]          # 4.8
ZT = UPPER_H + P["LOWER_H"]                  # 14.3
ZT_R = ZT - P["BACK_T"]                      # 后腔内底 12.8

# 有效区 / 窗口
AA_X0, AA_X1 = MX0 + P["AA_X0"], MX0 + P["AA_X0"] + P["AA_W"]
AA_Y0, AA_Y1 = MY0 + P["AA_Y0"], MY0 + P["AA_Y0"] + P["AA_H"]
WIN_F = (AA_X0 - P["LIP"], AA_Y0 - P["LIP"], AA_X1 + P["LIP"], AA_Y1 + P["LIP"])
WIN_B = (AA_X0, AA_Y0, AA_X1, AA_Y1)

# 螺钉
HOLES = [(P["SCR_S"], P["SCR_S"]),
         (W - P["SCR_S"], P["SCR_S"]),
         (P["SCR_S"], H - P["SCR_S"]),
         (W - P["SCR_S"], H - P["SCR_S"])]

# ---- 8 针排针行（图纸量测，仅作参考：告诉用户线从哪来）----
# 图纸：排针在模块「长轴一端」短边上，行中心距该边 2.10，8 针节距 2.54，
#      短轴方向居中（首针距邻边 14.56 = (46.90-17.78)/2），伸出 PCB 背面 7.50
PIN_X   = MX0 + (P["MOD_W"] - P["PIN_EDGE"])        # 排针行中心
PIN_Y0  = MY0 + (P["MOD_H"] - 17.78) / 2.0
PIN_Y1  = MY0 + (P["MOD_H"] + 17.78) / 2.0
PIN_Z1  = UPPER_H + P["PIN_OUT"]                    # 排针尖端 Z
P["PIN_X"], P["PIN_Y0"], P["PIN_Y1"] = PIN_X, PIN_Y0, PIN_Y1

# 正面凸起件（图纸「壳」43.50 x 61.10）：短轴两端各内缩 1.70、长轴两端各内缩 4.95
FRONT = (MX0 + 4.95, MY0 + 1.70, MX0 + 4.95 + 61.10, MY0 + 1.70 + 43.50)
FRONT_LABEL = "金属壳 61.1x43.5"

print("=" * 78)
print("【放大对照】0929                      ->  本版(2.4 寸)")
print("  外形 73.0 x 36.0                      ->  %.1f x %.1f" % (W, H))
print("  总厚 16.0（上盖 8 + 下盖 8）           ->  %.1f（上盖 %.1f + 下盖 %.1f）"
      % (ZT, UPPER_H, P["LOWER_H"]))
print("  前板 1.0 / 止口 1.0 深 / R3          ->  同（止口内缩 2.0 -> %.2f，见参数说明）" % P["INSET"])
print("  内腔 62.5 x 30.0（装 1.9 寸屏）        ->  %.1f x %.1f x %.1f 深（装 2.4 寸模块）"
      % (CAV_W, CAV_H, P["MOD_T"]))
print("  窗口 42.70 x 22.70                     ->  %.2f x %.2f" % (P["AA_W"], P["AA_H"]))
print("-" * 78)
print("外形            %.2f x %.2f   总厚 %.2f" % (W, H, ZT))
print("  上盖 Z 0..%.2f （前板 %.2f 厚；背面最后 %.2f 外形内缩 %.1f 做止口，"
      "整圈连续、四角与 0929 一致；止口带两侧壁厚 %.3f / %.3f）"
      % (UPPER_H, P["PLATE_T"], P["TONGUE"], P["INSET"],
         P["SCR_S"] - P["PILOT_D"] / 2.0 - P["INSET"],
         P["WALL_X"] - P["SCR_S"] - P["PILOT_D"] / 2.0))
print("  下盖 Z %.2f..%.2f（底壁 %.2f，开口 %.1f x %.1f；0929 式内部：加强筋 %.1f 宽 x %.1f 高，"
      "拉通整条横边 + 两个出线孔）"
      % (UPPER_H, ZT, P["BACK_T"], W - 2 * P["INSET_D"], H - 2 * P["INSET_D"],
         P["RIB_W"], P["RIB_H"]))
print("模块腔          X %.2f..%.2f  Y %.2f..%.2f  (%.1f x %.1f) 深 %.2f"
      % (CX0, CX1, CY0, CY1, CAV_W, CAV_H, P["MOD_T"]))
print("模块落位        X %.2f..%.2f  Y %.2f..%.2f  Z %.2f..%.2f"
      % (MX0, MX0 + P["MOD_W"], MY0, MY0 + P["MOD_H"], P["PLATE_T"], UPPER_H))
print("有效区          X %.2f..%.2f  Y %.2f..%.2f  (%.2f x %.2f)"
      % (AA_X0, AA_X1, AA_Y0, AA_Y1, P["AA_W"], P["AA_H"]))
print("窗口(腔口)      X %.2f..%.2f  Y %.2f..%.2f" % (WIN_B[0], WIN_B[2], WIN_B[1], WIN_B[3]))
print("窗口(正面口)    X %.2f..%.2f  Y %.2f..%.2f  (45°唇 %.2f)"
      % (WIN_F[0], WIN_F[2], WIN_F[1], WIN_F[3], P["LIP"]))
print("窗口对边框      左 %.2f   右 %.2f   上 %.2f   下 %.2f   ← 左右不等（有效区偏心）"
      % (WIN_F[0], W - WIN_F[2], WIN_F[1], H - WIN_F[3]))
print("下盖内腔        X %.2f..%.2f  Y %.2f..%.2f  Z %.2f..%.2f（自开口到底壁 %.2f 深）"
      % (P["INSET_D"], W - P["INSET_D"], P["INSET_D"], H - P["INSET_D"], UPPER_H, ZT_R,
         ZT_R - UPPER_H))
print("  加强筋        Y %.2f..%.2f  与  Y %.2f..%.2f ；X %.2f..%.2f（整条横边）；Z %.2f..%.2f"
      % (P["INSET_D"], P["INSET_D"] + P["RIB_W"], H - P["INSET_D"] - P["RIB_W"],
         H - P["INSET_D"], P["INSET_D"], W - P["INSET_D"], ZT_R - P["RIB_H"], ZT_R))
print("8 针排针行      X %.2f（距右端 %.2f）  Y %.2f..%.2f（跨 %.2f）"
      % (PIN_X, W - PIN_X, PIN_Y0, PIN_Y1, PIN_Y1 - PIN_Y0))
print("  排针尖端 Z %.2f（伸出 PCB 背面 Z=%.2f 后 %.2f）；下盖内空 Z %.2f..%.2f -> 余量 %.2f"
      % (PIN_Z1, UPPER_H, PIN_Z1 - UPPER_H, UPPER_H, ZT_R, ZT_R - PIN_Z1))
print("螺钉孔          " + "  ".join("(%.2f,%.2f)" % h for h in HOLES)
      + "   间距 %.2f x %.2f" % (W - 2 * P["SCR_S"], H - 2 * P["SCR_S"]))
print("出线孔 A(底壁)  Ø%.1f  @ (%.2f, %.2f)     [0929: Ø9   @ (13.25, -60.52)]"
      % (P["HOLE_A"][2], P["HOLE_A"][0], P["HOLE_A"][1]))
print("出线孔 B(底壁)  Ø%.1f   @ (%.2f, %.2f)     [0929: Ø5   @ (36.5, -48) 穿过筋]"
      % (P["HOLE_B"][2], P["HOLE_B"][0], P["HOLE_B"][1]))
print("=" * 78)


# ============================ 上盖（前框） ============================
top = rbox(0, 0, 0, W, H, UPPER_H, P["R_OUT"])
top = round_front(top, P["R_FRONT"])                                   # 枕头形
top = cut(top, rbox(CX0, CY0, P["PLATE_T"], CX1, CY1, UPPER_H + 1, P["R_CAV"]))   # 模块腔
top = cut(top, rbox(WIN_B[0], WIN_B[1], -1, WIN_B[2], WIN_B[3], P["PLATE_T"] + 0.2, P["R_WIN"]))  # 窗口
top = chamfer_window(top, P["LIP"])                                    # 45° 遮光唇
# 背口止口：把外形最外 INSET 在最后 1mm 去掉（0929 原版做法，整圈连续、四角与直边一致）
#   ⚠ 不要在这里给四角/螺钉四周加"加实心块"的让位 —— 那样止口环在四角变宽，
#     嘉立创 DFM 会报「底部装夹面检测」不通过（用户实测截图确认）。
z0 = UPPER_H - P["TONGUE"]
ring = cut(rbox(0, 0, z0, W, H, UPPER_H + 0.5, P["R_OUT"]),
           rbox(P["INSET"], P["INSET"], z0 - 0.5, W - P["INSET"], H - P["INSET"],
                UPPER_H + 1.0, P["R_OUT"] - P["INSET"]))
top = cut(top, ring)
# 螺钉底孔
for (hx, hy) in HOLES:
    top = cut(top, pcyl(hx, hy, P["PILOT_Z0"], P["PILOT_D"] / 2.0, UPPER_H - P["PILOT_Z0"] + 1))


# ============================ 下盖（后壳，0929 做法） ============================
bot = rbox(0, 0, UPPER_H, W, H, ZT, P["R_OUT"])
bot = cut(bot, rbox(P["INSET_D"], P["INSET_D"], UPPER_H - 1,
                    W - P["INSET_D"], H - P["INSET_D"], ZT_R, P["R_CAV"]))   # 内腔（壁厚 INSET_D）

# ① 两条加强筋：站在内底面上，贴上下两条长边，9 宽 x 5 高，X 拉通整条横边（到腔壁）
for (ry0, ry1) in ((P["INSET_D"], P["INSET_D"] + P["RIB_W"]),
                   (H - P["INSET_D"] - P["RIB_W"], H - P["INSET_D"])):
    bot = fuse(bot, rbox(P["INSET_D"] - 0.1, ry0, ZT_R - P["RIB_H"],
                         W - P["INSET_D"] + 0.1, ry1, ZT_R + 0.1, 0.8))

# ② 两个出线孔：贯通底壁（以及挡在路上的加强筋）
for (hx, hy, hd) in (P["HOLE_A"], P["HOLE_B"]):
    bot = cut(bot, pcyl(hx, hy, UPPER_H - 1, hd / 2.0, ZT - UPPER_H + 1.5))

# ③ 螺钉：底壁上的沉头坑 + 贯通底壁的过孔（材料由加强筋提供，0929 同）
for (hx, hy) in HOLES:
    bot = cut(bot, pcyl(hx, hy, UPPER_H - 1, P["CLR_D"] / 2.0, ZT - P["CB_T"] - UPPER_H + 1.1))
for (hx, hy) in HOLES:
    bot = cut(bot, pcyl(hx, hy, ZT - P["CB_T"], P["CB_D"] / 2.0, P["CB_T"] + 0.5))


def save(shape, name):
    w = STEPControl_Writer()
    w.Transfer(shape, STEPControl_AsIs)
    w.Write(os.path.join(O, name + ".STEP"))
    BRepMesh_IncrementalMesh(shape, 0.05, False, 0.3, True)
    os.makedirs("tmp", exist_ok=True)
    tmp = "tmp/_stl_out.stl"
    wr = StlAPI_Writer()
    ok = wr.Write(shape, tmp)
    if ok and os.path.exists(tmp):
        os.replace(tmp, os.path.join(O, name + ".STL"))
    print("  -> %s   STL_ok=%s" % (os.path.join(O, name + ".STEP/.STL"), bool(ok)))


save(top, "上盖_0929放大_2.4寸8针")
save(bot, "下盖_0929放大_2.4寸8针")

import json
_PJ = {"tight80": "tmp/case_params_2p4.json",
       "compact": "tmp/case_params_2p4_compact.json",
       "original": "tmp/case_params_2p4_original.json"}[VARIANT]
with open(_PJ, "w", encoding="utf-8") as f:
    json.dump(dict(W=W, H=H, ZT=ZT, UPPER_H=UPPER_H, PLATE_T=P["PLATE_T"],
                   MX0=MX0, MY0=MY0, MOD_W=P["MOD_W"], MOD_H=P["MOD_H"], MOD_T=P["MOD_T"],
                   CX0=CX0, CX1=CX1, CY0=CY0, CY1=CY1,
                   AA_X0=AA_X0, AA_X1=AA_X1, AA_Y0=AA_Y0, AA_Y1=AA_Y1,
                   WIN_F=list(WIN_F), WIN_B=list(WIN_B), LIP=P["LIP"],
                   HOLES=HOLES, ZT_R=ZT_R, BACK_T=P["BACK_T"],
                   R_OUT=P["R_OUT"], R_FRONT=P["R_FRONT"],
                   RIB_W=P["RIB_W"], RIB_H=P["RIB_H"],
                   HOLE_A=list(P["HOLE_A"]), HOLE_B=list(P["HOLE_B"]),
                   PIN_X=PIN_X, PIN_Y0=PIN_Y0, PIN_Y1=PIN_Y1, PIN_Z1=PIN_Z1,
                   FRONT=list(FRONT), FRONT_LABEL=FRONT_LABEL,
                   LOWER_H=P["LOWER_H"], INSET=P["INSET"], INSET_D=P["INSET_D"],
                   SCR_S=P["SCR_S"], CB_D=P["CB_D"], CB_T=P["CB_T"],
                   CLR_D=P["CLR_D"], PILOT_D=P["PILOT_D"],
                   R_CAV=P["R_CAV"],
                   CADV_W=CAV_W, CADV_H=CAV_H,
                   SCR_NAME=SCR_NAME), f, ensure_ascii=False)
print("done")
