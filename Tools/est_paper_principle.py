#!/usr/bin/env python3
"""
原理图（论文 Fig. 1），场景主导式画法。

  python3 -I Tools/est_paper_principle.py <输出目录>

a  俯视任务场景：28 m 场地、地面站与充电桩、任务区、两个子群及渐隐轨迹、中继链、报文标签、
   分区后的两个连通分量、被俘中继的一跳范围；右侧为标注栏。
b  速度和的向量几何：局部一致 1.00 与全局 0.71。
c  累计和补回丢包。
d  报文字段；e 源新鲜度合并；f 分区后保留 / 释放（复用 est_paper_schematic.py 中的面板）。
a、b 的数值由场景精确算出（两组各 5 架、等速、朝向相差 90°）；e、f 为示意曲线。
"""
import os
import sys

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt
from matplotlib.patches import FancyBboxPatch, Circle, FancyArrowPatch, Rectangle, Polygon, Arc
from scipy.spatial import ConvexHull
import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from est_paper_figs6 import style, MM, W2, INK, INK2, GRID, BLUE, BLUE2, BLUE3, TERRA, G2, G3  # noqa: E402
from est_paper_schematic import drone, tag, panel_packet, panel_pushsum, panel_fresh, panel_retain  # noqa: E402

FLOOR, FLOOR_LINE = "#FAFAF8", "#ECECE8"
COMP1, COMP2 = "#E3ECF7", "#EAF1FA"
RELAY = "#7D8794"


def blob(ax, pts, pad, fc, ec, z=0.5, ls="-"):
    """点集的圆角凸包，作为连通分量的底色"""
    ang = np.linspace(0, 2 * np.pi, 24, endpoint=False)
    cloud = np.vstack([p + pad * np.c_[np.cos(ang), np.sin(ang)] for p in pts])
    h = ConvexHull(cloud)
    ax.add_patch(Polygon(cloud[h.vertices], closed=True, fc=fc, ec=ec, lw=0.7, ls=ls, zorder=z, joinstyle="round"))


def pkt(ax, p, q, frac, txt, col, z=9):
    """链路上的报文小标签"""
    x, y = p[0] + (q[0] - p[0]) * frac, p[1] + (q[1] - p[1]) * frac
    ax.text(x, y, txt, ha="center", va="center", fontsize=4.9, color="white", fontweight="bold", zorder=z,
            bbox=dict(boxstyle="round,pad=0.18,rounding_size=0.35", fc=col, ec="white", lw=0.4))


def trail(ax, p, hd, col, n=7, step=0.85):
    d = np.array([np.cos(hd), np.sin(hd)])
    for k in range(1, n + 1):
        q = p - d * step * k
        ax.add_patch(Circle(q, 0.17 * (1 - k / (n + 2)), fc=col, ec="none", alpha=0.55 * (1 - k / (n + 1)), zorder=3))


def station(ax, x, y):
    ax.add_patch(FancyBboxPatch((x - 1.0, y - 0.7), 2.0, 1.4, boxstyle="round,pad=0,rounding_size=0.25",
                                fc="#D9D9D6", ec=INK2, lw=0.6, zorder=5))
    ax.plot([x, x], [y + 0.7, y + 1.9], color=INK2, lw=0.8, zorder=5)
    ax.add_patch(Circle((x, y + 2.0), 0.18, fc=INK2, ec="none", zorder=5))
    for r in (0.6, 1.0):
        ax.add_patch(Arc((x, y + 2.0), 2 * r, 2 * r, theta1=25, theta2=155, color=INK2, lw=0.5, zorder=5))


def pad_h(ax, x, y):
    ax.add_patch(Circle((x, y), 0.75, fc="white", ec=G2, lw=0.6, zorder=2))
    ax.text(x, y - 0.03, "H", ha="center", va="center", fontsize=5, color=G2, fontweight="bold", zorder=3)


def hero(ax):
    ax.set_xlim(-0.6, 41.5)
    ax.set_ylim(-0.8, 28.8)
    ax.set_aspect("equal")
    ax.axis("off")
    # 场地与网格
    ax.add_patch(Rectangle((0, 0), 28, 28, fc=FLOOR, ec=G2, lw=0.7, zorder=0))
    for v in range(2, 28, 2):
        ax.plot([v, v], [0, 28], color=FLOOR_LINE, lw=0.4, zorder=0.1)
        ax.plot([0, 28], [v, v], color=FLOOR_LINE, lw=0.4, zorder=0.1)
    ax.text(27.7, 0.35, "28 m × 28 m arena", ha="right", va="bottom", fontsize=5.2, color=G2)
    # 任务区
    for (x, y, lab) in [(2.0, 22.6, "task area"), (20.0, 22.6, "task area"), (22.3, 13.4, "task area")]:
        ax.add_patch(FancyBboxPatch((x, y), 5.2, 4.2, boxstyle="round,pad=0,rounding_size=0.6", fc="none",
                                    ec="#C9B79C", lw=0.7, ls=(0, (3, 1.6)), zorder=0.6))
        ax.text(x + 2.6, y + 3.75, lab, ha="center", va="center", fontsize=4.8, color="#A8977C", zorder=0.7)
    # 地面站与充电桩
    station(ax, 2.6, 2.4)
    for i in range(3):
        pad_h(ax, 6.0 + 1.9 * i, 1.4)
    ax.text(2.6, 0.9, "ground station", ha="center", va="top", fontsize=5.0, color=INK2, zorder=6)

    # 中继链与两个子群
    relays = np.array([[4.2, 7.4], [5.6, 12.0]])
    g1 = np.array([[7.4, 18.6], [9.2, 19.8], [9.0, 17.0], [10.9, 18.2], [7.6, 15.6]])
    g2 = np.array([[18.6, 6.6], [20.4, 7.8], [20.6, 5.2], [22.4, 6.4], [19.0, 9.4]])
    comp1 = np.vstack([[[2.6, 2.6]], relays, g1])
    blob(ax, comp1, 1.6, COMP1, BLUE2, z=0.8)
    blob(ax, g2, 1.6, COMP2, BLUE3, z=0.8, ls=(0, (3, 1.5)))
    ax.text(0.7, 20.4, "component 1", fontsize=5.4, color=BLUE, ha="left", va="center", fontweight="bold")
    ax.text(16.4, 3.6, "component 2", fontsize=5.4, color=BLUE2, ha="right", va="center", fontweight="bold")

    def link(p, q, col=G2, ls="-", lw=0.6, z=2):
        ax.plot([p[0], q[0]], [p[1], q[1]], color=col, lw=lw, ls=ls, zorder=z, solid_capstyle="round")

    for g in (g1, g2):
        for i in range(len(g)):
            for j in range(i + 1, len(g)):
                if np.linalg.norm(g[i] - g[j]) < 2.4:
                    link(g[i], g[j], col="#C4C4C0")
    chain = [np.array([2.6, 3.6]), relays[0], relays[1], g1[4]]
    for p, q in zip(chain[:-1], chain[1:]):
        link(p, q, col=G2, ls=(0, (2.4, 1.4)), lw=0.7)
    # 断开的跨分量链路
    brk = (g1[3], g2[4])
    mid = (brk[0] + brk[1]) / 2
    link(brk[0], mid - (brk[1] - brk[0]) * 0.07, col=G2, ls=(0, (2.4, 1.4)), lw=0.7)
    link(mid + (brk[1] - brk[0]) * 0.07, brk[1], col=G2, ls=(0, (2.4, 1.4)), lw=0.7)
    ax.text(*mid, "×", ha="center", va="center", fontsize=10, color=TERRA, fontweight="bold", zorder=9)
    ax.text(mid[0] + 0.9, mid[1] + 0.2, "split", fontsize=5.4, color=TERRA, ha="left", va="center", zorder=9)

    # 报文标签
    pkt(ax, chain[0], chain[1], 0.5, "Σ", BLUE)
    pkt(ax, chain[1], chain[2], 0.5, "min", BLUE2)
    pkt(ax, chain[2], chain[3], 0.55, "R", BLUE2)
    pkt(ax, g1[0], g1[1], 0.5, "Σ", BLUE)
    pkt(ax, g2[0], g2[2], 0.5, "min", BLUE2)
    pkt(ax, g2[1], g2[3], 0.5, "Σ", BLUE)

    # 无人机与轨迹
    for p in g1:
        trail(ax, p, 0.0, BLUE)
        drone(ax, *p, 0.0, BLUE, s=0.42, z=6)
    for p in g2:
        trail(ax, p, np.pi / 2, BLUE2)
        drone(ax, *p, np.pi / 2, BLUE2, s=0.42, z=6)
    for k, p in enumerate(relays):
        drone(ax, *p, np.pi / 3, RELAY, s=0.42, z=6)
    # 被俘中继
    cr = relays[1]
    ax.add_patch(Circle(cr, 4.6, fc=TERRA, alpha=0.05, ec="none", zorder=1))
    ax.add_patch(Circle(cr, 4.6, fc="none", ec=TERRA, lw=0.6, ls=(0, (2, 1.5)), zorder=1.1))
    ax.add_patch(Circle(cr, 1.0, fc="none", ec=TERRA, lw=1.0, zorder=8))

    # 右侧标注栏
    xs = 29.6
    items = [
        (25.6, "Subgroups", BLUE, "two subgroups fly to separate task\nareas; each is aligned, $\\Phi_1 = 1.00$,\nbut the swarm is not: $\\Phi_1 = 0.71$"),
        (19.3, "Partition", TERRA, "after the split, component 2 cannot\nbe heard by component 1; its last\ncontribution can only be retained"),
        (13.0, "Captured relay", TERRA, "reads every packet it relays, but\nlearns individual states only within\nits one-hop range (dashed)"),
        (6.7, "Aggregate-only packets", BLUE, None),
    ]
    for y, head, col, body in items:
        ax.add_patch(Rectangle((xs, y - 0.15), 0.35, 1.2, fc=col, ec="none", zorder=5))
        ax.text(xs + 0.9, y + 0.45, head, fontsize=5.7, fontweight="bold", color=col, va="center")
        if body:
            ax.text(xs + 0.9, y - 0.65, body, fontsize=5.1, color=INK2, va="top", linespacing=1.18)
    for k, (g, col, lab) in enumerate([("Σ", BLUE, "running sums and shares"), ("min", BLUE2, "order-statistic records"),
                                       ("R", BLUE2, "roster and heartbeats")]):
        y = 5.2 - k * 1.55
        ax.text(xs + 2.0, y, g, ha="center", va="center", fontsize=4.9, color="white", fontweight="bold",
                bbox=dict(boxstyle="round,pad=0.18,rounding_size=0.35", fc=col, ec="white", lw=0.4))
        ax.text(xs + 3.6, y, lab, fontsize=5.1, color=INK2, va="center")
    ax.text(xs + 0.9, 0.35, "never another vehicle's state", fontsize=5.1, color=TERRA, va="center", style="italic")
    # 标注引线
    for (x0, y0), (x1, y1), col in [((xs - 0.2, 26.0), (11.6, 18.4), BLUE), ((xs - 0.2, 19.7), (mid[0] + 0.5, mid[1] + 0.4), TERRA),
                                    ((xs - 0.2, 13.4), (cr[0] + 4.2, cr[1] + 1.6), TERRA)]:
        ax.plot([x0, x1], [y0, y1], color=col, lw=0.4, zorder=7, alpha=0.8)


def vectors(ax):
    """两个子群的速度和首尾相接：合成长度 / 速度和 = 0.71"""
    ax.set_xlim(-0.6, 10.6)
    ax.set_ylim(-0.3, 6.4)
    ax.set_aspect("equal")
    ax.axis("off")
    o = np.array([0.3, 0.8])
    v1, v2 = np.array([4.3, 0]), np.array([0, 4.3])

    def varrow(p, d, col, lw=1.6, ms=8, z=4, ls="-"):
        ax.add_patch(FancyArrowPatch(tuple(p), tuple(p + d), arrowstyle="-|>", mutation_scale=ms, lw=lw, color=col,
                                     zorder=z, shrinkA=0, shrinkB=0, linestyle=ls))
    varrow(o, v1, BLUE)
    varrow(o + v1, v2, BLUE2)
    varrow(o, v1 + v2, INK, lw=1.2, ms=7, z=5)
    ax.add_patch(Arc(tuple(o + v1), 1.1, 1.1, theta1=90, theta2=180, color=INK2, lw=0.5))
    ax.text(*(o + v1 / 2 + [0, -0.55]), "$V_1$, $S_1 = 5$", ha="center", va="top", fontsize=5.6, color=BLUE)
    ax.text(*(o + v1 + v2 / 2 + [-0.25, -0.35]), "$V_2$\n$S_2 = 5$", ha="right", va="center", fontsize=5.6, color=BLUE2, linespacing=1.1)
    ax.text(*(o + (v1 + v2) / 2 + [-0.45, 0.45]), "$V_1 + V_2$", ha="right", va="bottom", fontsize=5.6, color=INK, rotation=45,
            rotation_mode="anchor")
    # 右侧两行对比
    x = 6.0
    ax.text(x, 5.6, "metric-level consensus", fontsize=5.6, color=INK2, fontweight="bold", va="center")
    ax.text(x, 4.75, "$\\frac{1}{2}\\,(\\Phi_1(\\mathcal{C}_1) + \\Phi_1(\\mathcal{C}_2))$", fontsize=6.0, color=INK2, va="center")
    ax.text(x, 3.85, "$= 1.00$", fontsize=7.5, color=INK2, fontweight="bold", va="center")
    ax.text(x, 2.65, "AMDE", fontsize=5.6, color=BLUE, fontweight="bold", va="center")
    ax.text(x, 1.8, "$\\|V_1 + V_2\\| \\,/\\, (S_1 + S_2)$", fontsize=6.0, color=BLUE, va="center")
    ax.text(x, 0.9, "$= 0.71$", fontsize=7.5, color=BLUE, fontweight="bold", va="center")
    ax.text(x + 2.55, 0.9, "= truth", fontsize=5.4, color=BLUE, va="center")
    ax.plot([x - 0.35, x - 0.35], [0.4, 6.0], color=GRID, lw=0.6)


def main():
    out = sys.argv[1]
    style()
    fig = plt.figure(figsize=(W2, 118 * MM))
    # 上：主场景 a + 右列 b、c；下：d、e、f
    pa = fig.add_axes([0.0, 0.40, 0.60, 0.555])
    pb = fig.add_axes([0.625, 0.715, 0.375, 0.235])
    pc = fig.add_axes([0.625, 0.405, 0.375, 0.255])
    pd = fig.add_axes([0.0, 0.035, 0.255, 0.27])
    pe = fig.add_axes([0.355, 0.07, 0.25, 0.24])
    pf = fig.add_axes([0.735, 0.07, 0.25, 0.24])
    hero(pa)
    vectors(pb)
    panel_pushsum(pc)
    panel_packet(pd)
    panel_fresh(pe)
    panel_retain(pf)
    titles = [(0.0, 0.995, "a", "Mission scene: a partitioned swarm under aggregate-only relaying"),
              (0.62, 0.995, "b", "Why averaging local metrics is biased"),
              (0.62, 0.69, "c", "Running sums recover lost shares"),
              (0.0, 0.37, "d", "What one packet carries"),
              (0.29, 0.37, "e", "Source-fresh order statistics"),
              (0.66, 0.37, "f", "Retain or release after a split")]
    for x, y, L, t in titles:
        fig.text(x + 0.004, y, L, fontsize=8.5, fontweight="bold", va="top", ha="left")
        fig.text(x + 0.022, y - 0.003, t, fontsize=7, fontweight="bold", va="top", ha="left")
    from matplotlib.lines import Line2D
    fig.add_artist(Line2D([0.0, 1.0], [0.385, 0.385], transform=fig.transFigure, color=GRID, lw=0.6))
    fig.add_artist(Line2D([0.612, 0.612], [0.405, 0.99], transform=fig.transFigure, color=GRID, lw=0.6))
    for ext in ("pdf", "svg"):
        fig.savefig(os.path.join(out, f"fig_principle.{ext}"), bbox_inches="tight", pad_inches=0.02)


if __name__ == "__main__":
    main()
