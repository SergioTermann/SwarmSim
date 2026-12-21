#!/usr/bin/env python3
"""
正文插图（冻结设计研究，种子 21–40）。数据来自 docs/results/v6 与表格文件。

  python3 -I Tools/est_paper_figs6.py <episodes_sweep14.json.gz> <tables6.json> <tab_mac.tex> <输出目录>

输出 fig_frozen / fig_components / fig_resid 的 .pdf 与 .svg，以及每张图的源数据 _source.csv。

设计约定：
  - 三个色族：AMDE 家族为深蓝及其浅色调（主角）；只交换汇总量的基线为灰阶（背景）；
    转发个体状态的参考方法为陶土红（对照）。同一方法在所有图中颜色与标记不变。
  - 7 pt Arial，细轴线，仅保留浅网格，分组用浅色底带，图例为顶部分组条带。
"""
import csv
import gzip
import json
import os
import re
import sys
from collections import defaultdict

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt
import matplotlib.ticker as mt
from matplotlib.lines import Line2D
import numpy as np

MM = 1 / 25.4
W2 = 182 * MM
INK, INK2, GRID, BAND = "#222222", "#6B6B6B", "#E9E9E9", "#F5F5F3"

GROUPS = ["N=12", "N=24", "N=48", "N=24 G=2", "N=24 G=6"]
GLAB = ["$N$ = 12", "$N$ = 24", "$N$ = 48", "$G$ = 2", "$G$ = 6"]
DELTA = 0.005
COMPS = ["Motion", "Space", "Safety", "Topology", "Task"]

BLUE, BLUE2, BLUE3 = "#1D4F91", "#5C8BC9", "#A9C4E6"
TERRA, TERRA2 = "#C4573A", "#E2A58F"
G1, G2, G3 = "#3F3F3F", "#8C8C8C", "#BDBDBD"

# 方法 → 颜色、标记、大小、填充；fam 决定图例分组（0 AMDE 家族，1 汇总量基线，2 状态共享参考）
STY = {
    "AMDE":     dict(c=BLUE, mk="o", ms=4.6, lab="AMDE", fam=0),
    "AMDE-C":   dict(c=BLUE, mk="o", ms=4.6, lab="AMDE-C$^\\star$", fam=0),
    "AMDE-ret": dict(c=BLUE, mk="o", ms=4.2, lab="AMDE (retaining)", fam=0, hollow=True),
    "AMDE-H":   dict(c=BLUE2, mk="o", ms=3.8, lab="AMDE-H", fam=0),
    "AMDE-PI":  dict(c=BLUE3, mk="o", ms=3.8, lab="AMDE-PI", fam=0, edge=BLUE2),
    "FODAC":    dict(c=G1, mk="s", ms=3.2, lab="FODAC$^\\star$", fam=1),
    "PI-DAC":   dict(c=G2, mk="^", ms=3.6, lab="PI-DAC$^\\star$", fam=1),
    "PushSum":  dict(c=G3, mk="v", ms=3.6, lab="PushSum$^\\star$", fam=1, edge=G2),
    "Flooding": dict(c=TERRA, mk="D", ms=3.6, lab="Flooding$^\\star$", fam=2, hollow=True),
    "Central":  dict(c=TERRA2, mk="P", ms=4.0, lab="Central", fam=2, hollow=True),
}
FROZEN_KEY = {"AMDE-H": "AMDE-hold"}
HEADS = ["Aggregation-matched (ours)", "Aggregate-only baselines", "State-sharing references"]


def style():
    plt.rcParams.update({
        "font.family": "sans-serif", "font.sans-serif": ["Arial", "Helvetica", "DejaVu Sans"],
        # 公式采用 MathType 默认外观：Times New Roman，变量与小写希腊字母斜体，数字与运算符正体
        "mathtext.fontset": "custom", "mathtext.rm": "Times New Roman", "mathtext.it": "Times New Roman:italic",
        "mathtext.bf": "Times New Roman:bold", "mathtext.sf": "Times New Roman", "mathtext.cal": "Times New Roman:italic",
        "mathtext.fallback": "stix",
        "font.size": 7, "axes.labelsize": 7, "axes.titlesize": 7, "xtick.labelsize": 6.5,
        "ytick.labelsize": 6.5, "legend.fontsize": 6.5,
        "axes.linewidth": 0.6, "axes.edgecolor": INK, "axes.labelcolor": INK, "text.color": INK,
        "xtick.color": INK, "ytick.color": INK, "xtick.major.width": 0.6, "ytick.major.width": 0.6,
        "xtick.major.size": 2.5, "ytick.major.size": 2.5, "xtick.minor.size": 0, "ytick.minor.size": 0,
        "axes.spines.top": False, "axes.spines.right": False, "axes.titlepad": 4,
        "axes.labelpad": 3, "legend.frameon": False, "lines.solid_capstyle": "round",
        "pdf.fonttype": 42, "svg.fonttype": "none", "savefig.dpi": 600,
    })


def panel(ax, letter, dx=-0.02):
    """小写粗体分图标号，位于坐标区左上角外侧，与标题同一基线"""
    bb = ax.get_position()
    ax.figure.text(bb.x0 + dx, bb.y1 + 0.022, letter, fontsize=8.5, fontweight="bold", va="bottom", ha="right")


def hgrid(ax, axis="y", which="major"):
    ax.grid(True, axis=axis, which=which, color=GRID, lw=0.5, zorder=0)
    ax.set_axisbelow(True)


def bands(ax, n, horiz=False):
    for i in range(0, n, 2):
        (ax.axhspan if horiz else ax.axvspan)(i - 0.5, i + 0.5, color=BAND, lw=0, zorder=0)


def group_of(cond, n):
    if "G" in cond:
        return "N=24 G=" + cond.split("G")[1]
    if n == 12 or cond in ("E1", "E6"):
        return f"N={n}"
    return None


def load_eps(path):
    """组 → 方法 → 每回合误差 (回合数, 12)；检验种子 21–40；连通与分区轮合并"""
    E = defaultdict(lambda: defaultdict(list))
    for cond, n, seed, ms, *_ in json.load(gzip.open(path)):
        if seed < 21:
            continue
        g = group_of(cond, n)
        if g is None:
            continue
        for m, (a, b) in ms.items():
            s = np.array(a) + np.array(b)
            if s[12] > 0:
                E[g][m].append(s[:12] / s[12])
    return {g: {m: np.array(v) for m, v in d.items()} for g, d in E.items()}


def boot_ci(x, B=4000, seed=0):
    r = np.random.default_rng(seed)
    bs = x[r.integers(0, len(x), (B, len(x)))].mean(1)
    return x.mean(), np.percentile(bs, 2.5), np.percentile(bs, 97.5)


def mname(T, tgt, g, fam):
    if fam == "AMDE-ret":
        return "AMDE"
    k = f"{tgt}|{g}|{FROZEN_KEY.get(fam, fam)}"
    return T["frozen"][k]["m"] if k in T["frozen"] else FROZEN_KEY.get(fam, fam)


def dot(ax, x, y, st, lo=None, hi=None, horiz=False, z=3):
    face = "white" if st.get("hollow") else st["c"]
    edge = st.get("edge", st["c"])
    if lo is not None:
        seg = ([lo, hi], [y, y]) if horiz else ([x, x], [lo, hi])
        ax.plot(*seg, color=edge, lw=0.8, zorder=z - 0.5, solid_capstyle="butt")
    ax.plot(x, y, st["mk"], ms=st["ms"], mfc=face, mec=edge, mew=0.8 if st.get("hollow") else 0.4, zorder=z)


def handle(f):
    st = STY[f]
    return Line2D([], [], ls="none", marker=st["mk"], ms=st["ms"], mfc="white" if st.get("hollow") else st["c"],
                  mec=st.get("edge", st["c"]), mew=0.8 if st.get("hollow") else 0.4, label=st["lab"])


def legend_strip(fig, fams, y):
    """顶部分组图例条带：每个方法族一段，段首为灰色粗体小标题，整体居中"""
    cols = defaultdict(list)
    for f in fams:
        cols[STY[f]["fam"]].append(f)
    segs = []
    for k in sorted(cols):
        hs = [handle(f) for f in cols[k]]
        lg = fig.legend(handles=hs, loc="lower left", ncol=len(hs), bbox_to_anchor=(0, y), handletextpad=0.15,
                        columnspacing=0.6, borderaxespad=0, borderpad=0, title=HEADS[k], alignment="left",
                        title_fontproperties=dict(size=6, weight="bold"))
        lg.get_title().set_color(INK2)
        segs.append(lg)
    fig.canvas.draw()
    widths = [lg.get_window_extent().width / fig.bbox.width for lg in segs]
    gap = 0.03
    x = 0.5 - (sum(widths) + gap * (len(segs) - 1)) / 2
    for lg, w in zip(segs, widths):
        lg.set_bbox_to_anchor((x, y), transform=fig.transFigure)
        x += w + gap


def save(fig, out, rows, head):
    fig.savefig(out + ".pdf", bbox_inches="tight", pad_inches=0.02)
    fig.savefig(out + ".svg", bbox_inches="tight", pad_inches=0.02)
    with open(out + "_source.csv", "w", newline="") as fh:
        w = csv.writer(fh)
        w.writerow(head)
        w.writerows(rows)
    plt.close(fig)


def dotpanel(ax, E, T, tgt, fams, key, rows, tag):
    off = np.linspace(-0.32, 0.32, len(fams))
    bands(ax, len(GROUPS))
    for j, fam in enumerate(fams):
        for i, g in enumerate(GROUPS):
            m = mname(T, tgt, g, fam)
            if m not in E[g]:
                continue
            y, lo, hi = boot_ci(E[g][m][:, key])
            dot(ax, i + off[j], y, STY[fam], lo, hi, z=4 if STY[fam]["fam"] == 0 else 3)
            rows.append([tag, g, fam, m, len(E[g][m]), f"{y:.5f}", f"{lo:.5f}", f"{hi:.5f}"])
    ax.set_xticks(range(len(GROUPS)), GLAB)
    ax.tick_params(axis="x", length=0, pad=4)
    ax.set_xlim(-0.5, len(GROUPS) - 0.5)
    ax.spines["bottom"].set_visible(False)
    ax.yaxis.set_major_locator(mt.MultipleLocator(0.01))
    ax.yaxis.set_major_formatter(mt.FormatStrFormatter("%.2f"))
    hgrid(ax)


def fig_frozen(E, T, out):
    fig = plt.figure(figsize=(W2, 66 * MM))
    gs = fig.add_gridspec(1, 3, width_ratios=[1.3, 0.85, 1.3], wspace=0.34, left=0.06, right=0.995,
                          bottom=0.1, top=0.76)
    rows = []

    pa = fig.add_subplot(gs[0])
    dotpanel(pa, E, T, "A", ["AMDE", "AMDE-PI", "FODAC", "PI-DAC", "PushSum", "Flooding", "Central"], 5, rows, "global")
    pa.set_ylabel("Index MAE")
    pa.set_ylim(0.035, 0.09)
    pa.set_title("Global target", loc="left", fontweight="bold")

    pb = fig.add_subplot(gs[1])
    bands(pb, len(GROUPS), horiz=True)
    pb.axvspan(-DELTA, DELTA, color="#E4ECF6", lw=0, zorder=0.5)
    pb.axvline(0, color=INK2, lw=0.6, zorder=1)
    off = np.array([-0.24, 0, 0.24])
    for j, fam in enumerate(["AMDE", "AMDE-H", "AMDE-PI"]):
        for i, g in enumerate(GROUPS):
            d = T["diff"].get(f"5|{g}|{FROZEN_KEY.get(fam, fam)}|Flooding")
            if d is None:
                continue
            dot(pb, d["d"], i + off[j], STY[fam], d["lo"], d["hi"], horiz=True, z=4)
            rows.append(["diff_vs_flooding", g, fam, "", d["n"], f"{d['d']:.5f}", f"{d['lo']:.5f}", f"{d['hi']:.5f}"])
    pb.set_yticks(range(len(GROUPS)), GLAB)
    pb.tick_params(axis="y", length=0, pad=3)
    pb.spines["left"].set_visible(False)
    pb.set_ylim(len(GROUPS) - 0.5 + 0.45, -0.5)
    pb.set_xlim(-0.008, 0.011)
    pb.xaxis.set_major_locator(mt.MultipleLocator(0.005))
    pb.xaxis.set_major_formatter(mt.FuncFormatter(lambda v, _: "0" if abs(v) < 1e-9 else f"{v:+.3f}"))
    pb.set_xlabel("$\\Delta$ index MAE vs Flooding$^\\star$")
    yb = len(GROUPS) - 0.5 + 0.25
    pb.text(0.0047, -0.47, "$\\pm\\delta$", ha="right", va="top", fontsize=6, color=BLUE2)
    pb.annotate("", xy=(-0.0077, yb), xytext=(-0.0057, yb), arrowprops=dict(arrowstyle="-|>", lw=0.5, color=INK2, mutation_scale=5))
    pb.text(-0.0054, yb, "better", fontsize=5.8, color=INK2, va="center", ha="left")
    pb.annotate("", xy=(0.0107, yb), xytext=(0.0087, yb), arrowprops=dict(arrowstyle="-|>", lw=0.5, color=INK2, mutation_scale=5))
    pb.text(0.0084, yb, "worse", fontsize=5.8, color=INK2, va="center", ha="right")
    pb.set_title("Paired difference, global target", loc="left", fontweight="bold")

    pc = fig.add_subplot(gs[2])
    dotpanel(pc, E, T, "B", ["AMDE-C", "AMDE-ret", "FODAC", "PI-DAC", "PushSum", "Flooding"], 11, rows, "observable")
    pc.set_ylabel("Index MAE")
    pc.set_ylim(0.025, 0.08)
    pc.set_title("Observable target", loc="left", fontweight="bold")

    for a, L in zip((pa, pb, pc), "abc"):
        panel(a, L, dx=-0.035 if L != "b" else -0.045)
    legend_strip(fig, ["AMDE", "AMDE-H", "AMDE-PI", "AMDE-C", "AMDE-ret", "FODAC", "PI-DAC", "PushSum", "Flooding", "Central"], 0.885)
    save(fig, os.path.join(out, "fig_frozen"), rows, ["panel", "group", "family", "method", "n", "mean", "lo", "hi"])


def fig_components(E, T, out):
    fams = ["PushSum", "PI-DAC", "FODAC", "Flooding", "AMDE-PI", "AMDE"]
    fig = plt.figure(figsize=(W2, 58 * MM))
    gs = fig.add_gridspec(1, 2, wspace=0.06, left=0.075, right=0.995, bottom=0.14, top=0.76)
    rows = []
    off = np.linspace(-0.26, 0.26, len(fams))
    axs = []
    for k, (g, ttl) in enumerate(zip(["N=12", "N=48"], ["$N$ = 12, ten conditions", "$N$ = 48, E1 and E6"])):
        ax = fig.add_subplot(gs[k], sharey=axs[0] if axs else None)
        bands(ax, 5, horiz=True)
        for i in range(5):
            vals = []
            for j, fam in enumerate(fams):
                m = mname(T, "A", g, fam)
                y, lo, hi = boot_ci(E[g][m][:, i])
                vals.append(y)
                dot(ax, y, i + off[j], STY[fam], lo, hi, horiz=True, z=4 if STY[fam]["fam"] == 0 else 3)
                rows.append([g, COMPS[i], fam, m, len(E[g][m]), f"{y:.5f}", f"{lo:.5f}", f"{hi:.5f}"])
        ax.set_ylim(4.5, -0.5)
        ax.set_xlim(0, 0.345)
        ax.xaxis.set_major_locator(mt.MultipleLocator(0.1))
        ax.xaxis.set_minor_locator(mt.MultipleLocator(0.05))
        hgrid(ax, "x", "both")
        ax.spines["left"].set_visible(False)
        ax.tick_params(axis="y", length=0, pad=3)
        ax.set_xlabel("Component MAE, global target")
        ax.set_title(ttl, loc="left", fontweight="bold")
        if k == 0:
            ax.set_yticks(range(5), COMPS)
        else:
            plt.setp(ax.get_yticklabels(), visible=False)
        axs.append(ax)
    for ax, L in zip(axs, "ab"):
        panel(ax, L, dx=-0.065 if L == "a" else -0.01)
    legend_strip(fig, ["AMDE", "AMDE-PI", "FODAC", "PI-DAC", "PushSum", "Flooding"], 0.875)
    save(fig, os.path.join(out, "fig_components"), rows, ["group", "component", "family", "method", "n", "mean", "lo", "hi"])


def read_mac(path):
    """tab_mac.tex → {信道: {N: {方法: 误差}}}"""
    cols, cur, M = None, None, defaultdict(dict)
    for ln in open(path):
        ln = ln.strip().rstrip("\\").strip()
        if ln.startswith("Channel"):
            cols = [c.strip() for c in ln.split("&")][2:]
            continue
        if cols is None or "&" not in ln:
            continue
        p = [c.strip() for c in ln.split("&")]
        if p[0]:
            cur = re.sub(r"\\,", " ", p[0])
        vals = [float(re.search(r"\d+\.\d+", c).group()) for c in p[2:]]
        M[cur][int(p[1])] = dict(zip(cols, vals))
    return M


def fig_resid(T, macp, out):
    fig = plt.figure(figsize=(W2, 58 * MM))
    gs = fig.add_gridspec(1, 3, width_ratios=[1.35, 1, 1], wspace=0.3, left=0.07, right=0.985,
                          bottom=0.15, top=0.74)
    rows = []

    # a：横向瀑布图 Oracle-now → +lag → +partition → +mixing = AMDE；虚线为 Flooding
    pa = fig.add_subplot(gs[0])
    R = T["resid"]
    steps = [("Lag", "AMDE-orNow", "AMDE-orEMA", BLUE3), ("Partition", "AMDE-orEMA", "AMDE-orComp", BLUE2),
             ("Mixing", "AMDE-orComp", "AMDE", BLUE)]
    bands(pa, 3, horiz=True)
    h, dy = 0.16, 0.19
    for i, g in enumerate(["N=12", "N=24", "N=48"]):
        x0 = R[f"{g}|AMDE-orNow"]["index"]
        for j, (lab, a, b, col) in enumerate(steps):
            va, vb = R[f"{g}|{a}"]["index"], R[f"{g}|{b}"]["index"]
            y = i - dy + j * dy
            pa.barh(y, vb - va, left=va, height=h, color=col, lw=0, zorder=3)
            if j < 2:
                pa.plot([vb, vb], [y + h / 2, y + dy - h / 2], color=INK2, lw=0.4, zorder=2)
            rows.append(["waterfall", g, lab, f"{va:.5f}", f"{vb:.5f}", f"{vb - va:+.5f}"])
        pa.plot(x0, i - dy, "o", ms=3.4, mfc="white", mec=INK2, mew=0.7, zorder=4)
        xa, xf = R[f"{g}|AMDE"]["index"], R[f"{g}|Flooding"]["index"]
        pa.plot(xa, i + dy, "o", ms=4.4, color=BLUE, mec="white", mew=0.5, zorder=5)
        pa.plot([xf, xf], [i - 0.42, i + 0.42], color=TERRA, lw=1.0, ls=(0, (2.2, 1.4)), zorder=4)
        rows.append(["levels", g, "Oracle-now/AMDE/Flooding", f"{x0:.5f}", f"{xa:.5f}", f"{xf:.5f}"])
    pa.set_yticks(range(3), ["$N$ = 12", "$N$ = 24", "$N$ = 48"])
    pa.set_ylim(2.5, -0.5)
    pa.tick_params(axis="y", length=0, pad=3)
    pa.spines["left"].set_visible(False)
    pa.set_xlim(0.0355, 0.0565)
    pa.xaxis.set_major_locator(mt.MultipleLocator(0.005))
    pa.xaxis.set_major_formatter(mt.FormatStrFormatter("%.3f"))
    hgrid(pa, "x")
    pa.set_xlabel("Index MAE, global target")
    pa.set_title("Decomposition of the additive-layer error", loc="left", fontweight="bold")
    hs = [Line2D([], [], ls="none", marker="o", ms=3.4, mfc="white", mec=INK2, label="Oracle-now"),
          plt.Rectangle((0, 0), 1, 1, color=BLUE3, label="+ lag"),
          plt.Rectangle((0, 0), 1, 1, color=BLUE2, label="+ partition"),
          plt.Rectangle((0, 0), 1, 1, color=BLUE, label="+ mixing"),
          Line2D([], [], ls="none", marker="o", ms=4.4, color=BLUE, mec="white", mew=0.5, label="= AMDE"),
          Line2D([], [], color=TERRA, lw=1.0, ls=(0, (2.2, 1.4)), label="Flooding$^\\star$")]

    # b, c：信道竞争
    M = read_mac(macp)
    chans = list(M)[1:]
    axs = []
    for k, ch in enumerate(chans):
        ax = fig.add_subplot(gs[1 + k], sharey=axs[0] if axs else None)
        Nn = sorted(M[ch])
        for fam in ["PushSum", "FODAC", "Flooding", "AMDE-PI", "AMDE"]:
            st = STY[fam]
            y = [M[ch][n][fam] for n in Nn]
            hero = st["fam"] == 0
            ax.plot(Nn, y, "-", color=st.get("edge", st["c"]), lw=1.3 if hero else 0.9, zorder=3 + hero)
            for n, v in zip(Nn, y):
                dot(ax, n, v, st, z=5 if hero else 4)
                rows.append(["contention", ch, fam, n, f"{v:.3f}", ""])
        ax.set_yscale("log")
        ax.set_xscale("log", base=2)
        ax.set_xticks([12, 24, 48], ["12", "24", "48"])
        ax.set_yticks([0.04, 0.06, 0.1, 0.2], ["0.04", "0.06", "0.1", "0.2"])
        ax.yaxis.set_minor_formatter(mt.NullFormatter())
        ax.xaxis.set_minor_formatter(mt.NullFormatter())
        ax.set_ylim(0.038, 0.3)
        ax.set_xlim(10.5, 55)
        hgrid(ax)
        ax.set_xlabel("Swarm size $N$")
        rate, frame = [s.strip() for s in ch.split(",")]
        ax.set_title(f"{rate}, {frame} frames", loc="left", fontweight="bold")
        if k == 0:
            ax.set_ylabel("Index MAE under contention")
        else:
            plt.setp(ax.get_yticklabels(), visible=False)
        axs.append(ax)
    c = axs[1]
    c.annotate("link-state rows\nsaturate the channel", xy=(46, 0.212), xytext=(24, 0.16), fontsize=5.8, color=INK2,
               ha="center", va="center", arrowprops=dict(arrowstyle="-", lw=0.5, color=INK2, shrinkA=2, shrinkB=2))
    c.annotate("AMDE-PI ≈ Flooding", xy=(47, 0.064), xytext=(17.5, 0.082), fontsize=5.8, color=BLUE,
               ha="center", va="center", arrowprops=dict(arrowstyle="-", lw=0.5, color=BLUE2, shrinkA=2, shrinkB=2))
    fig.canvas.draw()
    for ax, L in zip([pa] + axs, "abc"):
        panel(ax, L, dx=-0.05 if L == "a" else (-0.045 if L == "b" else -0.012))
    # 顶部两段图例：a 的编码 | b–c 的方法
    la = fig.legend(handles=hs, loc="lower left", ncol=6, bbox_to_anchor=(0, 0.885), handlelength=1.1,
                    handleheight=0.7, columnspacing=0.8, handletextpad=0.3, borderaxespad=0, borderpad=0,
                    title="Oracle decomposition (a)", alignment="left", title_fontproperties=dict(size=6, weight="bold"))
    lb = fig.legend(handles=[handle(f) for f in ["AMDE", "AMDE-PI", "FODAC", "PushSum", "Flooding"]],
                    loc="lower left", ncol=5, bbox_to_anchor=(0, 0.885), handletextpad=0.2, columnspacing=0.85,
                    borderaxespad=0, borderpad=0, title="Shared-channel contention (b, c)", alignment="left",
                    title_fontproperties=dict(size=6, weight="bold"))
    for lg in (la, lb):
        lg.get_title().set_color(INK2)
    fig.canvas.draw()
    wa, wb = (lg.get_window_extent().width / fig.bbox.width for lg in (la, lb))
    x = 0.5 - (wa + wb + 0.05) / 2
    la.set_bbox_to_anchor((x, 0.885), transform=fig.transFigure)
    lb.set_bbox_to_anchor((x + wa + 0.05, 0.885), transform=fig.transFigure)
    save(fig, os.path.join(out, "fig_resid"), rows, ["panel", "group", "item", "a", "b", "c"])


def main():
    epp, tp, macp, out = sys.argv[1:5]
    style()
    E = load_eps(epp)
    T = json.load(open(tp))
    fig_frozen(E, T, out)
    fig_components(E, T, out)
    fig_resid(T, macp, out)


if __name__ == "__main__":
    main()
