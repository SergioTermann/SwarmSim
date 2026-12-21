#!/usr/bin/env python3
"""
AMDE 单轮结构图（论文 Fig. 2）：泳道式画法。

  python3 -I Tools/est_paper_arch.py <输出目录>

左：收到的报文与本机数据 → 局部原语；中：幂等层 / 加性层 / 拓扑层三条泳道，卡片为该层按执行顺序的操作，
虚线为层间耦合；右：代入分量公式、特征缩放区间、一次广播。圆圈编号为一轮内的执行顺序。
内容与论文第 III 节一致；配色与 est_paper_figs6.py 相同。
"""
import os
import sys

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt
from matplotlib.patches import FancyBboxPatch, FancyArrowPatch, Rectangle, Polygon, Circle

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from est_paper_figs6 import style, MM, W2, INK, INK2, BLUE, BLUE2, BLUE3, TERRA, G2, G3  # noqa: E402

SLATE = "#6E7F99"
LANES = [  # 名称, 颜色, 底色, y 中心
    ("Idempotent layer", BLUE2, "#EEF3FA", 30.0),
    ("Additive layer", BLUE, "#E6EDF7", 19.0),
    ("Topology layer", SLATE, "#EFF1F4", 8.0),
]
FS = 5.7


def rbox(ax, x, y, w, h, fc, ec, lw=0.7, r=0.8, z=3, ls="-"):
    ax.add_patch(FancyBboxPatch((x, y), w, h, boxstyle=f"round,pad=0,rounding_size={r}", fc=fc, ec=ec, lw=lw,
                                zorder=z, linestyle=ls))


def chip(ax, x, yc, w, txt, col, h=4.6, fill="white", tc=INK, fs=FS, bold=False):
    rbox(ax, x, yc - h / 2, w, h, fill, col, r=0.7, z=4)
    ax.text(x + w / 2, yc, txt, ha="center", va="center", fontsize=fs, color=tc, zorder=5, linespacing=1.12,
            fontweight="bold" if bold else "normal")
    return x, x + w


def arr(ax, p, q, col=INK2, lw=0.7, ls="-", ms=5, z=3, cs="arc3"):
    ax.add_patch(FancyArrowPatch(p, q, arrowstyle="-|>", mutation_scale=ms, lw=lw, color=col, linestyle=ls,
                                 zorder=z, shrinkA=0, shrinkB=0, connectionstyle=cs))


def step(ax, x, y, n, col=INK):
    ax.add_patch(Circle((x, y), 1.05, fc=col, ec="none", zorder=7))
    ax.text(x, y - 0.05, str(n), ha="center", va="center", fontsize=5.6, color="white", fontweight="bold", zorder=8)


def envelope(ax, x, y, w, h, col, lab):
    ax.add_patch(Rectangle((x, y), w, h, fc="white", ec=col, lw=0.6, zorder=4))
    ax.add_patch(Polygon([(x, y + h), (x + w / 2, y + h * 0.45), (x + w, y + h)], closed=False, fill=False,
                         ec=col, lw=0.6, zorder=5))
    ax.text(x + w + 0.8, y + h / 2, lab, fontsize=FS, va="center", ha="left", color=INK)


def main():
    out = sys.argv[1]
    style()
    fig = plt.figure(figsize=(W2, 56 * MM))
    ax = fig.add_axes([0, 0, 1, 1])
    ax.set_xlim(0, 100)
    ax.set_ylim(0.2, 31.0)
    ax.axis("off")
    fs = 5.3
    yI, yA, yT = 25.0, 15.2, 5.4          # 泳道中心
    LH = 8.8                               # 泳道高度
    x0, x1 = 26.2, 77.6                    # 泳道左右边界
    top, bot = 29.6, 1.0                   # 两侧大框上下沿

    # ---------- 左：输入 ----------
    envelope(ax, 0.8, 26.4, 3.0, 2.1, G2, "packet of $j_1$")
    envelope(ax, 0.8, 22.9, 3.0, 2.1, G2, "packet of $j_2$")
    for yy in (20.4, 21.0, 21.6):
        ax.add_patch(Circle((2.3, yy), 0.15, fc=G2, ec="none"))
    envelope(ax, 0.8, 17.0, 3.0, 2.1, TERRA, "lost on a")
    ax.text(4.6, 16.65, "fading link", fontsize=FS, va="center", ha="left")
    ax.plot([0.6, 4.0], [16.8, 19.3], color=TERRA, lw=0.7, zorder=6)
    rbox(ax, 0.6, 4.2, 12.4, 7.4, "#F4F4F2", G3, r=0.7)
    ax.text(6.8, 7.9, "own state $(p_i, v_i)$\nsensing within $r_s$\nfaults, landings", fontsize=FS,
            ha="center", va="center", linespacing=1.25)

    # 局部原语
    rbox(ax, 14.4, bot, 9.4, top - bot, "white", INK2, r=0.9)
    step(ax, 15.9, top - 1.7, 1)
    ax.text(19.6, top - 4.3, "Local\nprimitives $u_i$", fontsize=6.0, fontweight="bold", ha="center", va="center", linespacing=1.1)
    ax.text(19.1, 12.6, "$v_i,\\ s_i,\\ r_i,\\ p_i^{xy}$\n$d_i$ from verified\nneighbours\n\nproxies for\nsilent vehicles\n\nadjacency row",
            fontsize=fs, ha="center", va="center", linespacing=1.28, color=INK)
    for yy in (27.45, 23.95):
        arr(ax, (12.4, yy), (14.4, yy), col=G2)
    arr(ax, (13.0, 7.9), (14.4, 7.9), col=G2)

    # ---------- 中：三条泳道 ----------
    lanes = [("Idempotent layer", BLUE2, "#EEF3FA", yI, 2, "merged first"),
             ("Additive layer", BLUE, "#E7EEF7", yA, 3, ""),
             ("Topology layer", SLATE, "#EFF1F4", yT, 4, "")]
    for name, col, bg, yc, n, note in lanes:
        rbox(ax, x0, yc - LH / 2, x1 - x0, LH, bg, "none", r=1.0, z=1)
        ax.add_patch(Rectangle((x0, yc - LH / 2), 0.55, LH, fc=col, ec="none", zorder=2))
        step(ax, x0 + 2.2, yc + 2.95, n, col)
        ax.text(x0 + 3.7, yc + 2.95, name, fontsize=6.1, fontweight="bold", color=col, va="center")
        if note:
            ax.text(x0 + 15.6, yc + 2.95, note, fontsize=5.2, color=col, va="center", style="italic")
    yc, H = -1.0, 4.2
    y = yI + yc
    A = chip(ax, 27.6, y, 9.6, "roster\nlast writer wins", BLUE2, fs=fs, h=H)
    B = chip(ax, 38.8, y, 10.2, "epoch: max\ntasks: CRDT", BLUE2, fs=fs, h=H)
    C = chip(ax, 50.6, y, 12.0, "TTL records, merged\nby source freshness", BLUE2, fs=fs, h=H)
    O = chip(ax, 65.4, y, 11.0, "$\\min d_i$,  $\\hat n_c/\\hat n$\ntask ratio,  $\\varrho_i$", BLUE2, fill="#DCE7F5", fs=fs, h=H)
    for p_, q_ in ((A, B), (B, C), (C, O)):
        arr(ax, (p_[1], y), (q_[0], y), col=BLUE2)
    y = yA + yc
    A = chip(ax, 27.6, y, 8.4, "rate $\\gamma_i$:\n$\\gamma_{\\min}$ or $\\gamma_{\\max}$", BLUE, fs=fs, h=H)
    B = chip(ax, 37.6, y, 9.6, "leak\n$(1-\\gamma_i)\\,y_i+\\gamma_i\\xi_i$", BLUE, fs=fs, h=H)
    C = chip(ax, 48.8, y, 7.0, "split\ninto shares", BLUE, fs=fs, h=H)
    D = chip(ax, 57.4, y, 6.4, "credit\n$\\sigma_j-\\rho_{ij}$", BLUE, fs=fs, h=H)
    O = chip(ax, 65.4, y, 11.0, "$\\bar v,\\ \\bar s,\\ \\bar p,\\ \\bar r,\\ \\bar d$\nage $\\hat a_i$", BLUE, fill="#D3E0F1", fs=fs, h=H)
    for p_, q_ in ((A, B), (B, C), (C, D), (D, O)):
        arr(ax, (p_[1], y), (q_[0], y), col=BLUE)
    arr(ax, (44.0, yI + yc - H / 2), (44.0, yA + yc + H / 2), col=BLUE2, ls=(0, (2, 1.4)), lw=0.7)
    ax.text(44.9, yA + 2.95, "epoch and reach $\\varrho_i$ set $\\gamma_i$ (AMDE-H, AMDE-C)", fontsize=5.2, color=BLUE2,
            va="center", ha="left")
    y = yT + yc
    A = chip(ax, 27.6, y, 15.6, "link-state rows (AMDE):\ninverse iteration every 8 rounds", SLATE, fs=fs, h=H)
    B = chip(ax, 45.6, y, 14.6, "or power iteration on $z_i$\n(AMDE-PI, no adjacency)", SLATE, fill="#F7F8FA", fs=fs, h=H)
    O = chip(ax, 65.4, y, 11.0, "$\\hat\\lambda_2$\n(0 if split)", SLATE, fill="#E3E7EE", fs=fs, h=H)
    arr(ax, (B[1], y), (O[0], y), col=SLATE)
    ax.add_patch(FancyArrowPatch((A[0] + 7.8, y - H / 2), (O[0] + 1.5, y - H / 2), arrowstyle="-|>", mutation_scale=5,
                                 lw=0.7, color=SLATE, connectionstyle="arc3,rad=0.07", zorder=3, shrinkA=0, shrinkB=0))
    arr(ax, (52.3, yA + yc - H / 2), (52.3, y + H / 2), col=SLATE, ls=(0, (2, 1.4)), lw=0.6)
    ax.text(53.0, (yA + yT) / 2 - 1.0, "moments of $z$ via additive channels", fontsize=5.0, color=SLATE, ha="left", va="center")
    for yy in (yI + yc, yA + yc, yT + yc):
        arr(ax, (23.8, yy), (27.6, yy), col=INK2)

    # ---------- 右：读出、区间、广播 ----------
    rbox(ax, 79.6, bot, 11.6, top - bot, "white", INK2, r=0.9)
    step(ax, 81.1, top - 1.7, 5)
    ax.text(86.2, top - 1.7, "Read out", fontsize=6.0, fontweight="bold", ha="center", va="center")
    ax.text(85.4, top - 4.6, "substitute into\n(8) and (7)", fontsize=fs, ha="center", va="center", linespacing=1.15, color=INK2)
    comps = [("$\\hat\\Phi_1$", 0.71, 0.8), ("$\\hat\\Phi_2$", 0.62, 1.1), ("$\\hat\\Phi_3$", 0.80, 1.5),
             ("$\\hat\\Phi_4$", 0.55, 0.9), ("$\\hat\\Phi_5$", 0.40, 1.2), ("SCI", 0.60, 1.0)]
    for k, (lab, v, w) in enumerate(comps):
        yy = 20.6 - k * 2.45
        col = BLUE if lab == "SCI" else BLUE2
        ax.text(80.6, yy, lab, fontsize=5.5, va="center", ha="left", fontweight="bold" if lab == "SCI" else "normal")
        ax.add_patch(Rectangle((84.0, yy - 0.55), 6.4, 1.1, fc="#EEF0F3", ec="none", zorder=3))
        ax.add_patch(Rectangle((84.0, yy - 0.55), 6.4 * v, 1.1, fc=col, ec="none", zorder=4))
        xc = 84.0 + 6.4 * v
        ax.plot([xc - w, xc + w], [yy, yy], color=INK, lw=0.55, zorder=5)
        for xx in (xc - w, xc + w):
            ax.plot([xx, xx], [yy - 0.4, yy + 0.4], color=INK, lw=0.55, zorder=5)
    ax.text(85.4, 3.4, "conformal interval\nscaled by features $f_i$", fontsize=fs, ha="center", va="center",
            linespacing=1.15, color=INK2)
    for yy in (yI + yc, yA + yc, yT + yc):
        arr(ax, (76.4, yy), (79.6, yy), col=INK2)

    step(ax, 95.6, top - 1.7, 6, TERRA)
    envelope(ax, 93.2, 13.6, 4.8, 3.2, BLUE, "")
    arr(ax, (91.2, 15.2), (93.2, 15.2), col=BLUE)
    ax.text(95.6, 12.4, "one\nbroadcast\nper round", fontsize=fs, ha="center", va="top", linespacing=1.15)
    ax.text(95.6, 22.0, "own state\n$(\\sigma_i,\\ \\delta_i)$\nrecords\nroster\nrows or $z_i$", fontsize=5.0,
            ha="center", va="center", linespacing=1.15, color=INK2)
    for ext in ("pdf", "svg"):
        fig.savefig(os.path.join(out, f"fig_arch.{ext}"), bbox_inches="tight", pad_inches=0.02)


if __name__ == "__main__":
    main()
