#!/usr/bin/env python3
"""
原理图（论文 Fig. 1）：问题场景、聚合匹配原理、分区后保留 / 释放不可达质量。

  python3 -I Tools/est_paper_schematic.py <输出目录>

a、b 中的数值由图中场景精确算出（两组各 5 架、等速、朝向相差 90°）；
c 为 Corollary 1 在恒定遗忘率、无损链路下的示意曲线，参数取论文默认值。
配色与 est_paper_figs6.py 一致。
"""
import os
import sys

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt
import matplotlib.ticker as mt
from matplotlib.patches import FancyBboxPatch, Circle, FancyArrowPatch, Rectangle
import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from est_paper_figs6 import style, MM, W2, INK, INK2, GRID, BAND, BLUE, BLUE2, BLUE3, TERRA, G2, G3  # noqa: E402

PALE = "#E4ECF6"
SUB1, SUB2 = BLUE, BLUE2


def drone(ax, x, y, hd, col, s=0.2, z=5):
    """俯视四旋翼：机臂 X、四个桨盘、机头方向箭头"""
    for a in (np.pi / 4, 3 * np.pi / 4):
        dx, dy = s * np.cos(a), s * np.sin(a)
        ax.plot([x - dx, x + dx], [y - dy, y + dy], color=col, lw=0.8, zorder=z, solid_capstyle="round")
    for a in np.arange(4) * np.pi / 2 + np.pi / 4:
        ax.add_patch(Circle((x + s * np.cos(a), y + s * np.sin(a)), s * 0.46, fc="white", ec=col, lw=0.6, zorder=z + 1))
    ax.add_patch(Circle((x, y), s * 0.28, fc=col, ec="none", zorder=z + 2))
    ux, uy = np.cos(hd), np.sin(hd)
    ax.add_patch(FancyArrowPatch((x + ux * s * 1.3, y + uy * s * 1.3), (x + ux * s * 3.0, y + uy * s * 3.0),
                                 arrowstyle="-|>", mutation_scale=5, lw=0.8, color=col, zorder=z))


def box(ax, x, y, w, h, txt, fc, ec, tc=INK, fs=6.3, bold=False, z=3, r=0.12):
    """固定位置的圆角框；文字自动缩放检查交给 tag()"""
    ax.add_patch(FancyBboxPatch((x, y), w, h, boxstyle=f"round,pad=0,rounding_size={r}", fc=fc, ec=ec, lw=0.7, zorder=z))
    ax.text(x + w / 2, y + h / 2, txt, ha="center", va="center", fontsize=fs, color=tc, zorder=z + 1,
            fontweight="bold" if bold else "normal", linespacing=1.15)


def tag(ax, x, y, txt, ec, tc=None, fc="white", fs=5.8, ha="center", va="center", z=6):
    """按文字自动撑开的标注框"""
    return ax.text(x, y, txt, ha=ha, va=va, fontsize=fs, color=tc or ec, zorder=z, linespacing=1.1,
                   bbox=dict(boxstyle="round,pad=0.35,rounding_size=0.25", fc=fc, ec=ec, lw=0.6))


def arrow(ax, p, q, col=INK2, lw=0.8, z=2, ms=6, ls="-"):
    ax.add_patch(FancyArrowPatch(p, q, arrowstyle="-|>", mutation_scale=ms, lw=lw, color=col, zorder=z,
                                 shrinkA=0, shrinkB=0, linestyle=ls))


def panel_a(ax):
    ax.set_xlim(0, 10)
    ax.set_ylim(0, 7.4)
    ax.set_aspect("equal")
    ax.axis("off")
    # 地面站
    ax.add_patch(Rectangle((0.3, 0.75), 0.8, 0.55, fc=G3, ec=INK2, lw=0.6, zorder=4))
    ax.plot([0.7, 0.7], [1.3, 1.75], color=INK2, lw=0.7, zorder=4)
    ax.add_patch(Circle((0.7, 1.8), 0.08, fc=INK2, ec="none", zorder=4))
    ax.text(0.7, 0.55, "ground station", ha="center", va="top", fontsize=5.6, color=INK2)
    # 子群 1 向东，子群 2 向北
    g1 = np.array([[1.9, 4.6], [2.9, 5.2], [3.0, 4.0], [3.9, 4.7], [2.1, 3.4]])
    g2 = np.array([[6.4, 1.9], [7.4, 2.6], [7.5, 1.3], [8.5, 2.0], [6.7, 3.2]])
    for g in (g1, g2):
        for i in range(len(g)):
            for j in range(i + 1, len(g)):
                if np.linalg.norm(g[i] - g[j]) < 1.35:
                    ax.plot(*zip(g[i], g[j]), color=G3, lw=0.6, zorder=2)
    for p in g1:
        drone(ax, *p, 0.0, SUB1, s=0.24)
    for p in g2:
        drone(ax, *p, np.pi / 2, SUB2, s=0.24)
    dash = dict(color=G2, lw=0.7, ls=(0, (2, 1.5)), zorder=2)
    ax.plot([1.1, 2.1], [1.3, 3.4], **dash)
    ax.plot([3.9, 5.1], [4.7, 3.65], **dash)
    ax.plot([5.5, 6.7], [3.4, 3.2], **dash)
    ax.text(5.3, 3.5, "×", ha="center", va="center", fontsize=11, color=TERRA, fontweight="bold", zorder=6)
    ax.text(5.0, 3.12, "partition", ha="left", va="top", fontsize=5.8, color=TERRA)
    ax.text(0.15, 5.75, "subgroup 1:  $\\Phi_1 = 1.00$", ha="left", va="bottom", fontsize=6, color=SUB1)
    ax.text(7.5, 0.55, "subgroup 2:  $\\Phi_1 = 1.00$", ha="center", va="top", fontsize=6, color=SUB2)
    ax.text(7.55, 4.35, "global  $\\Phi_1 = 0.71$", ha="center", va="center", fontsize=6.5, fontweight="bold", color=INK)
    # 报文约束
    cx, cy = g1[3]
    ax.add_patch(Circle((cx, cy), 1.22, fc=TERRA, alpha=0.06, ec="none", zorder=1))
    ax.add_patch(Circle((cx, cy), 1.22, fc="none", ec=TERRA, lw=0.6, ls=(0, (2, 1.5)), zorder=1))
    ax.add_patch(Circle((cx, cy), 0.42, fc="none", ec=TERRA, lw=0.9, zorder=8))
    ax.text(cx, cy - 1.32, "captured relay\n(one-hop range)", ha="center", va="top", fontsize=5.4, color=TERRA, linespacing=1.0)
    tag(ax, 10.0, 7.0, "relayed: sums, order statistics, roster", BLUE, ha="right")
    tag(ax, 10.0, 6.1, "never another vehicle's state", TERRA, ha="right")
    ax.plot([5.0, 4.05], [6.8, 4.95], color=BLUE, lw=0.5, zorder=2)


def panel_bias(ax):
    ax.set_xlim(0, 10)
    ax.set_ylim(0, 7.4)
    ax.axis("off")
    # 两条通道：度量层一致（灰） vs 聚合匹配（蓝）
    y1, y2, h = 5.15, 1.75, 1.15
    ax.add_patch(FancyBboxPatch((0.0, y1 - 0.55), 10, h + 1.1, boxstyle="round,pad=0,rounding_size=0.15",
                                fc="#F4F4F2", ec="none", zorder=0))
    ax.add_patch(FancyBboxPatch((0.0, y2 - 0.55), 10, h + 1.1, boxstyle="round,pad=0,rounding_size=0.15",
                                fc=PALE, ec="none", zorder=0))
    ax.text(0.15, y1 + h + 0.38, "Metric-level consensus", fontsize=6.5, fontweight="bold", color=INK2, va="center")
    ax.text(0.15, y2 + h + 0.38, "Aggregation-matched estimation (AMDE)", fontsize=6.5, fontweight="bold", color=BLUE, va="center")

    box(ax, 0.15, y1, 2.55, h, "local metric\n$\\Phi_1(\\mathcal{N}_i)$", "white", G2, fs=6)
    box(ax, 3.3, y1, 2.55, h, "consensus\naverage over $i$", "white", G2, fs=6)
    box(ax, 6.5, y1, 1.55, h, "1.00", "white", G2, tc=INK2, fs=8, bold=True)
    arrow(ax, (2.7, y1 + h / 2), (3.3, y1 + h / 2))
    arrow(ax, (5.85, y1 + h / 2), (6.5, y1 + h / 2))
    ax.text(8.3, y1 + h / 2, "biased by\nthe partition", fontsize=5.8, color=TERRA, va="center", linespacing=1.1)

    box(ax, 0.15, y2, 2.55, h, "global statistics\n$\\bar v,\\ \\bar s$", "white", BLUE, fs=6)
    box(ax, 3.3, y2, 2.55, h, "push-sum on\nsums (additive)", "white", BLUE, fs=6)
    box(ax, 6.5, y2, 1.55, h, "0.71", BLUE, BLUE, tc="white", fs=8, bold=True)
    arrow(ax, (2.7, y2 + h / 2), (3.3, y2 + h / 2), col=BLUE)
    arrow(ax, (5.85, y2 + h / 2), (6.5, y2 + h / 2), col=BLUE)
    ax.text(8.3, y2 + h / 2 + 0.25, "$\\|\\bar v\\|/\\bar s$", fontsize=6.3, color=BLUE, va="center")
    ax.text(8.3, y2 + h / 2 - 0.3, "= truth", fontsize=5.8, color=BLUE, va="center")

    # 代数匹配表
    rows = [("additive", "means of $v, s, p, r, d$", "running-sum push-sum"),
            ("idempotent", "$\\min\\,d_i$, roster, tasks", "source-fresh TTL records"),
            ("structural", "$\\lambda_2(L_Q)$", "link state / power iteration")]
    y = 0.85
    for k, (a, s, p) in enumerate(rows):
        yy = y - k * 0.5
        ax.text(0.2, yy, a, fontsize=5.6, color=BLUE, fontweight="bold", va="center")
        ax.text(2.05, yy, s, fontsize=5.6, color=INK, va="center")
        ax.text(6.0, yy, "→ " + p, fontsize=5.6, color=INK2, va="center")


def panel_retain(ax):
    Tc, rho, w0 = 0.5, 0.5, 0.5
    t = np.linspace(0, 60, 400)
    k = t / Tc
    gmin, gmax, cH = 0.03, 0.3, 0.1
    curves = [("AMDE-H, retain", gmin * (cH + (1 - cH) * rho ** 2), BLUE2, "-"),
              ("AMDE", gmin, BLUE, "-"),
              ("AMDE-C, release", gmax, BLUE, (0, (2.5, 1.3)))]
    ax.axhspan(-0.02, 0.02, color="#F1F1EF", lw=0, zorder=0)
    ax.axhline(w0, color=TERRA, lw=0.7, ls=(0, (1.2, 1.2)), zorder=1)
    ax.text(59, w0 + 0.018, "global target", ha="right", va="bottom", fontsize=5.8, color=TERRA)
    ax.text(7, 0.008, "observable target", ha="left", va="bottom", fontsize=5.8, color=INK2)
    for lab, g, col, ls in curves:
        y = w0 * (1 - g) ** k
        ax.plot(t, y, color=col, lw=1.3, ls=ls, zorder=3)
    ax.text(31, w0 * (1 - curves[0][1]) ** (31 / Tc) + 0.03, "AMDE-H (retain)", fontsize=5.9, color=BLUE2, ha="left")
    ax.text(9.5, w0 * (1 - gmin) ** (9.5 / Tc) + 0.03, "AMDE", fontsize=5.9, color=BLUE, ha="left")
    ax.text(4.2, 0.1, "AMDE-C\n(release)", fontsize=5.9, color=BLUE, ha="left", va="center", linespacing=1.05)
    ax.set_xlim(-2, 60)
    ax.set_ylim(-0.02, 0.58)
    ax.xaxis.set_major_locator(mt.MultipleLocator(20))
    ax.yaxis.set_major_locator(mt.MultipleLocator(0.25))
    ax.yaxis.set_major_formatter(mt.FormatStrFormatter("%.2f"))
    ax.grid(True, axis="y", color=GRID, lw=0.5)
    ax.set_axisbelow(True)
    ax.set_xlabel("Time after split (s)")
    ax.set_ylabel("Weight of unreachable vehicles")


def panel_packet(ax):
    """一个报文的字段：内容、离开一跳的形式、长度是否随规模增长"""
    ax.set_xlim(0, 10)
    ax.set_ylim(0, 7.4)
    ax.axis("off")
    rows = [("own state $p_i, v_i$", "one hop only", G3, INK2, ""),
            ("sums $\\sigma_i$, shares $\\delta_i$", "sums (12 ch)", BLUE, BLUE, ""),
            ("TTL records $(d, s, t_0)$", "order statistics", BLUE, BLUE, ""),
            ("epoch, task state", "max / CRDT merge", BLUE2, BLUE2, ""),
            ("roster, heartbeats", "membership", BLUE2, BLUE2, "6 B · N"),
            ("link-state rows (AMDE)", "adjacency", TERRA, TERRA, "$\\propto |\\mathcal{E}|$"),
            ("$z_i$ (AMDE-PI)", "one hop only", G3, INK2, "")]
    ax.text(0.05, 7.15, "field", fontsize=5.8, color=INK2, fontweight="bold", va="center")
    ax.text(5.55, 7.15, "leaves one hop as", fontsize=5.8, color=INK2, fontweight="bold", va="center")
    h, y0 = 0.74, 6.55
    for k, (f, how, col, tc, grow) in enumerate(rows):
        y = y0 - k * 0.88
        if k == 6:
            y -= 0.3
        ax.add_patch(FancyBboxPatch((0.0, y - h / 2), 5.25, h, boxstyle="round,pad=0,rounding_size=0.12",
                                    fc="white", ec=col, lw=0.7, zorder=3))
        ax.add_patch(Rectangle((0.0, y - h / 2), 0.22, h, fc=col, ec="none", zorder=4))
        ax.text(0.4, y, f, fontsize=5.7, va="center", ha="left", color=INK, zorder=5)
        ax.text(5.55, y, how, fontsize=5.7, va="center", ha="left", color=tc)
        if grow:
            ax.text(9.95, y, grow, fontsize=5.5, va="center", ha="right", color=INK2)
    ax.text(2.7, y0 - 5 * 0.88 - 0.6, "or", fontsize=5.5, color=INK2, ha="center", va="center", style="italic")
    # 右侧括注：恒定长度 / 随规模增长
    def brace(y1, y2, txt, col):
        ax.plot([9.98, 10.12, 10.12, 9.98], [y1, y1, y2, y2], color=col, lw=0.5, clip_on=False)
        ax.text(10.25, (y1 + y2) / 2, txt, rotation=90, fontsize=5.3, color=col, va="center", ha="left", clip_on=False)
    brace(y0 + 0.37, y0 - 3 * 0.88 - 0.37, "constant", INK2)
    brace(y0 - 4 * 0.88 + 0.37, y0 - 5 * 0.88 - 0.37, "grows", TERRA)


def panel_pushsum(ax):
    """带累计和的 push-sum：第 k 轮丢包，第 k+1 轮由 σ_j − ρ_ij 补回"""
    ax.set_xlim(0, 10)
    ax.set_ylim(-0.75, 6.2)
    ax.axis("off")
    ys, yr = 4.3, 1.25
    xr = [3.4, 7.3]
    ax.text(0.0, ys + 0.05, "sender $j$", fontsize=6.2, color=INK, fontweight="bold", va="center")
    ax.text(0.0, ys - 0.45, "running sum $\\sigma_j$", fontsize=5.6, color=INK2, va="center")
    ax.text(0.0, yr + 0.05, "receiver $i$", fontsize=6.2, color=INK, fontweight="bold", va="center")
    ax.text(0.0, yr - 0.45, "credited mass", fontsize=5.6, color=INK2, va="center")
    for x, lab in zip(xr, ["round $k$", "round $k{+}1$"]):
        ax.text(x, 6.05, lab, ha="center", va="center", fontsize=6.2, color=INK2)
        ax.plot([x, x], [0.35, 5.75], color=GRID, lw=0.6, zorder=0)
    bw, bh = 0.62, 0.42

    def brick(x, y, col, lab=None, tc="white"):
        ax.add_patch(FancyBboxPatch((x - bw / 2, y), bw, bh, boxstyle="round,pad=0,rounding_size=0.06", fc=col, ec="white", lw=0.5, zorder=4))
        if lab:
            ax.text(x, y + bh / 2, lab, ha="center", va="center", fontsize=5.0, color=tc, zorder=5)
    # 发送端累计和：k 轮 [旧, δ(k)]；k+1 轮 [旧, δ(k), δ(k+1)]
    base = ys - 0.25
    for x, n in zip(xr, (2, 3)):
        brick(x - 0.75, base, G3, None)
        if n >= 2:
            brick(x - 0.75, base + bh, BLUE2, "$\\delta_k$")
        if n >= 3:
            brick(x - 0.75, base + 2 * bh, BLUE, "$\\delta_{k+1}$")
    # 第 k 轮：丢包
    arrow(ax, (xr[0], ys - 0.35), (xr[0], yr + 1.0), col=G2, lw=0.8, ls=(0, (2, 1.5)))
    ax.text(xr[0], (ys + yr) / 2 + 0.25, "×", fontsize=11, color=TERRA, fontweight="bold", ha="center", va="center", zorder=6,
            bbox=dict(boxstyle="circle,pad=0.05", fc="white", ec="none"))
    ax.text(xr[0] + 0.3, (ys + yr) / 2 - 0.35, "packet lost", fontsize=5.6, color=TERRA, va="center")
    # 第 k+1 轮：送达，差分携带两份
    arrow(ax, (xr[1], ys - 0.35), (xr[1], yr + 1.0), col=BLUE, lw=0.9)
    ax.text(xr[1] + 0.25, (ys + yr) / 2 + 0.1, "$\\sigma_j - \\rho_{ij}$", fontsize=6.2, color=BLUE, va="center")
    brick(xr[1] + 0.75, yr - 0.2, BLUE2, "$\\delta_k$")
    brick(xr[1] + 0.75, yr - 0.2 + bh, BLUE, "$\\delta_{k+1}$")
    ax.text(xr[1] + 1.25, yr + 0.05, "lost share\nrecovered", fontsize=5.6, color=BLUE, va="center", linespacing=1.05)
    ax.text(xr[0] + 0.75, yr + 0.0, "nothing\ncredited", fontsize=5.6, color=INK2, va="center", ha="center", linespacing=1.05)
    ax.text(5.0, -0.75, "$y_i \\leftarrow y_i + \\sum_j(\\sigma_j-\\rho_{ij}),\\ \\ \\rho_{ij}\\leftarrow\\sigma_j$",
            fontsize=6.2, color=INK, ha="center", va="bottom")


def panel_fresh(ax):
    """源新鲜度合并：纯最小值合并把近距离接近保留到 TTL 过期；源新鲜合并只滞后心跳延迟"""
    t = np.linspace(0, 20, 801)
    d = lambda x: 1.6 - 1.3 * np.exp(-((x - 5) / 1.0) ** 2)
    L, TTL, d0 = 1.5, 10.0, 0.6
    fresh = d(t - L)
    pure = np.array([d(np.linspace(max(-5, ti - TTL), ti - L, 200)).min() for ti in t])
    ax.axhline(d0, color=INK2, lw=0.5, ls=(0, (1.2, 1.2)), zorder=1)
    ax.text(12.0, d0 - 0.05, "safety margin $d_0$", fontsize=5.6, color=INK2, ha="center", va="top")
    bad = (pure < d0) & (d(t) > d0) & (t > 6)
    ax.fill_between(t, 0, 1.85, where=bad, color=TERRA, alpha=0.08, lw=0, zorder=0)
    ax.text(10.6, 1.72, "false safety zero", fontsize=5.6, color=TERRA, ha="center", va="center")
    ax.plot(t, d(t), color=G2, lw=0.9, zorder=2)
    ax.plot(t, pure, color=TERRA, lw=1.2, ls=(0, (2.5, 1.3)), zorder=3)
    ax.plot(t, fresh, color=BLUE, lw=1.3, zorder=4)
    ax.text(1.0, 1.66, "true $d_s$", fontsize=5.8, color=G2)
    ax.text(10.6, 0.17, "pure minimum, held until TTL", fontsize=5.8, color=TERRA, ha="center", va="center")
    ax.annotate("source-fresh", xy=(7.6, d(7.6 - L)), xytext=(9.6, 1.12), fontsize=5.8, color=BLUE, ha="left",
                va="center", arrowprops=dict(arrowstyle="-", lw=0.5, color=BLUE, shrinkA=1, shrinkB=1))
    ax.set_xlim(0, 20)
    ax.set_ylim(0, 1.85)
    ax.xaxis.set_major_locator(mt.MultipleLocator(5))
    ax.yaxis.set_major_locator(mt.MultipleLocator(0.5))
    ax.grid(True, axis="y", color=GRID, lw=0.5)
    ax.set_axisbelow(True)
    ax.set_xlabel("Time (s)")
    ax.set_ylabel("Min. separation (m)")


def main():
    out = sys.argv[1]
    style()
    fig = plt.figure(figsize=(W2, 118 * MM))
    r1, h1 = 0.555, 0.385
    r2, h2 = 0.075, 0.33
    pa = fig.add_axes([0.0, r1, 0.34, h1])
    pb = fig.add_axes([0.365, r1 + 0.01, 0.235, h1 - 0.02])
    pc = fig.add_axes([0.645, r1, 0.355, h1])
    pd = fig.add_axes([0.0, r2 - 0.02, 0.36, h2 + 0.03])
    pe = fig.add_axes([0.45, r2 + 0.02, 0.215, h2 - 0.02])
    pf = fig.add_axes([0.775, r2 + 0.02, 0.215, h2 - 0.02])
    panel_a(pa)
    panel_packet(pb)
    panel_bias(pc)
    panel_pushsum(pd)
    panel_fresh(pe)
    panel_retain(pf)
    titles = [(0.0, r1 + h1 + 0.05, "a", "Partitioned swarm, aggregate-only relaying"),
              (0.36, r1 + h1 + 0.05, "b", "What one packet carries"),
              (0.64, r1 + h1 + 0.05, "c", "Evaluate the index on matched statistics"),
              (0.0, r2 + h2 + 0.085, "d", "Running sums recover lost shares"),
              (0.385, r2 + h2 + 0.085, "e", "Source-fresh order statistics"),
              (0.71, r2 + h2 + 0.085, "f", "Retain or release after a split")]
    for x, y, L, t in titles:
        fig.text(x + 0.005, y, L, fontsize=8.5, fontweight="bold", va="top", ha="left")
        fig.text(x + 0.023, y - 0.003, t, fontsize=7, fontweight="bold", va="top", ha="left")
    fig.add_artist(Line2DSep(0.0, 1.0, r2 + h2 + 0.115))
    for ext in ("pdf", "svg"):
        fig.savefig(os.path.join(out, f"fig_principle.{ext}"), bbox_inches="tight", pad_inches=0.02)


def Line2DSep(x0, x1, y):
    from matplotlib.lines import Line2D
    return Line2D([x0, x1], [y, y], transform=plt.gcf().transFigure, color=GRID, lw=0.6)


if __name__ == "__main__":
    main()
