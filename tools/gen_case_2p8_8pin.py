# -*- coding: utf-8 -*-
"""
0929 外壳「放大版」 —— 适配 2.8 寸 ST7789 240x320 「8 针」模块
=====================================================================
不做新设计，只把 0929 的上盖/下盖按同一套结构关系放大，模块从 3.2 寸换成 2.8 寸。
所有比例关系、板厚、止口、圆角、螺钉规格均沿用 0929 实测值。

【0929 实测结构（放大依据）】外形 73x36x8（上盖）/ 73x36x8（下盖），总厚 16
  上盖：前板 1.0mm；窗口 42.70x22.70 = 1.9 寸有效区；正面 45°x0.5 遮光唇；
        内腔 62.5x30 x 7.0 深；外侧壁 5.25(X) / 3.00(Y)；
        背面最后 1.0mm 外形内缩 2.0mm（73->69, 36->32）= 止口凸台，圆角 R1
  下盖：后壁 1.0mm；开口 69x32（与上盖止口配合）；外壁 2.0mm；直棱柱
  螺钉：M2.5 自攻 x4，位于距外形角 3.5mm 处；下盖背面 Ø5.2x1.05 沉头坑
        + Ø2.6 过孔；上盖 Ø2.05 底孔（前端留 2.0mm 实心）
  外形圆角：R3（上下盖竖直棱），上盖正面 4 条边再倒 R3（枕头形）

【模块实测（2.8 寸 8 针机械图纸，5.377 px/mm 双轴标定，比例尺与标注互验）】
  81.2000 x 51.0000（PCB/PCBA 轮廓）；总厚 3.8000（玻璃面 -> PCB 背面）
  玻璃 BL 69.1998 x 50.0，四周内缩 6.0002(Y) / 0.5(X)
  有效区 AA 57.60 x 43.20
    - 长轴方向：距该轴一端 8.60，另一端 15.00   ← 长轴方向偏心，故开窗不居中
    - 短轴方向：两侧各 3.90，居中
  安装孔 4-Ø3.0000（外圈 4-Ø4.5000），孔中心距 45.0000 x 75.2000（距外轮廓各 3.00）
  8 针排针：位于「长轴一端」的短边上，行中心距该边 2.0000；
            首针距左邻边 16.6100，节距 2.5400（8 针跨 7x2.54 = 17.78，短轴方向居中）
  排针焊盘最远端距玻璃面 11.3000  ->  排针伸出 PCB 背面 11.3-3.8 = 7.50

【放大后的关键尺寸】
  外形 92.7 x 58.0，总厚 14.3（上盖 4.8 + 下盖 9.5）
  内腔（模块腔）82.2 x 52.0 x 3.8 深
  窗口 57.60 x 43.20，左 20.35 / 右 13.95 / 上下各 7.00   ← 左右不对称
  不放电池，下盖内腔为空腔 + 0929 式两条加强筋 + 两个出线孔
  ★下盖加深到 9.5（0929/3.2 寸版为 7.5）：本模块排针伸出 7.5，
    3.2 寸版下盖内空只有 6.0，装排针会顶穿底壁；9.5 给出 8.0 内空。

运行：PYTHONIOENCODING=utf-8 <venv>/python.exe tools/gen_case_2p8_8pin.py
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
P = dict(
    # ---- 模块（2.8 寸 8 针，实测）----
    MOD_W    = 81.2, MOD_H = 51.0, MOD_T = 3.8,
    # AA 偏移/尺寸：MOD_W 方向(长轴) 距"远离排针端" 15.00（另一侧 8.60，偏心）；
    #              MOD_H 方向(短轴) 两侧各 3.90，居中
    AA_X0    = 15.00, AA_Y0 = 3.90, AA_W = 57.60, AA_H = 43.20,
    # 排针行：位于 MOD_W 大端（与 3.2 寸版一致，线从右端出），行中心距该端 2.00
    PIN_EDGE = 2.00,
    # ---- 沿用 0929 的结构比例 ----
    CLEAR    = 0.50,      # 模块单边间隙
    WALL_X   = 5.25,      # 左右壁厚（0929 实测）
    WALL_Y   = 3.00,      # 上下壁厚（0929 实测）
    PLATE_T  = 1.00,      # 前板厚（0929 实测）
    TONGUE   = 1.00,      # 背口止口高（0929 实测）
    INSET    = 1.50,      # 上盖止口内缩量（0929 实测 2.00；★见下方说明，本版取 1.50）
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
    # ---- 下盖：照 0929(1.9寸) 的做法，加强筋为「整条横边」----
    #  0929 实测：内底面上两条 9.0 宽 x 5.0 高的加强筋 + 2.0x2.0 边圈（右段）
    #  本版：筋拉通整条长边（X 到腔壁），取消边圈 —— 既合用户要求，也消掉嘉立创 DFM 的两处薄壁
    LOWER_H  = 9.50,      # ★9.50 而非 7.50：留 8.00 内空给 7.50 长的排针（见文件头说明）
    BACK_T   = 1.50,      # 底壁厚（0929 为 1.0，本版 1.5 更结实）
    RIB_W    = 9.00,      # 加强筋宽（0929 = 9.00）
    RIB_H    = 5.00,      # 加强筋高（0929 = 5.00，自内底面起）
    HOLE_A   = (16.00, 26.50, 9.00),   # Ø9 出线孔（0929: Ø9 @(13.25,-60.52) 按屏等比）
    HOLE_B   = (46.50, 52.00, 5.00),   # Ø5 出线孔（0929: Ø5 @(36.5,-48)，穿过加强筋）
    # ---- 螺钉（0929 同规格 M2.5）----
    SCR_S    = 3.40,      # 距外形角（0929 = 3.50；见上方 INSET 说明，0.1mm 让两侧壁厚均衡）
    CB_D     = 5.20, CB_T = 1.00,      # 沉头坑
    CLR_D    = 2.60,                    # 下盖过孔
    PILOT_D  = 2.05, PILOT_Z0 = 1.50,   # 上盖底孔（前端留 1.5 实心）
)

O = "analysis/外壳_2.8寸8针"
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
# 图纸：排针在模块「长轴一端」短边上，行中心距该边 2.00，8 针节距 2.54，
#      短轴方向居中（首针距邻边 16.61 = (51.0-17.78)/2），伸出 PCB 背面 7.50
PIN_X   = MX0 + (P["MOD_W"] - P["PIN_EDGE"])        # 84.95  排针行中心
PIN_Y0  = MY0 + (P["MOD_H"] - 17.78) / 2.0          # 20.11
PIN_Y1  = MY0 + (P["MOD_H"] + 17.78) / 2.0          # 37.89
PIN_Z1  = UPPER_H + 7.50                            # 排针尖端 Z = 12.30
P["PIN_X"], P["PIN_Y0"], P["PIN_Y1"] = PIN_X, PIN_Y0, PIN_Y1

# 正面凸起件（玻璃 BL 69.1998 x 50.0）：长轴两端各内缩 6.0、短轴两端各内缩 0.5
FRONT = (MX0 + 6.0, MY0 + 0.5, MX0 + 6.0 + 69.1998, MY0 + 0.5 + 50.0)
FRONT_LABEL = "玻璃 69.2x50.0"

print("=" * 78)
print("【放大对照】0929                      ->  本版(2.8 寸)")
print("  外形 73.0 x 36.0                      ->  %.1f x %.1f" % (W, H))
print("  总厚 16.0（上盖 8 + 下盖 8）           ->  %.1f（上盖 %.1f + 下盖 %.1f）"
      % (ZT, UPPER_H, P["LOWER_H"]))
print("  前板 1.0 / 止口 1.0 深 / R3          ->  同（止口内缩 2.0 -> %.2f，见参数说明）" % P["INSET"])
print("  内腔 62.5 x 30.0（装 1.9 寸屏）        ->  %.1f x %.1f x %.1f 深（装 2.8 寸模块）"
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


save(top, "上盖_0929放大_2.8寸8针")
save(bot, "下盖_0929放大_2.8寸8针")

import json
with open("tmp/case_params_2p8.json", "w", encoding="utf-8") as f:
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
                   CLR_D=P["CLR_D"], PILOT_D=P["PILOT_D"]), f, ensure_ascii=False)
print("done")
