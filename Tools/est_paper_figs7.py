#!/usr/bin/env python3
"""
数据图第二版画法（冻结设计研究，种子 21–40）。

  python3 -I Tools/est_paper_figs7.py <episodes_sweep14.json.gz> <tables6.json> <tab_mac.tex> <输出目录>

fig_frozen      a/b 方法 × 评估组的误差热力矩阵（全局 / 可观测目标），c 逐回合配对差值的雨云图
fig_components  5 个分量与 SCI 的小多图，横轴为规模 N
fig_resid       a 预言机分解的堆叠面积图（随 N），b 信道竞争的方法 ×（信道, N）热力矩阵
数值与 tables6.json / tab_mac.tex 一致；配色与样式沿用 est_paper_figs6.py。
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
from matplotlib.colors import LinearSegmentedColormap, LogNorm
from matplotlib.patches import Rectangle
import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from est_paper_figs6 import (style, MM, W2, INK, INK2, GRID, BAND, BLUE, BLUE2, BLUE3, TERRA, G2, G3, STY,  # noqa: E402
                             FROZEN_KEY, GROUPS, DELTA, COMPS, group_of, boot_ci, mname, dot, handle, legend_strip,
                             save, hgrid, read_mac)

GLAB2 = ["$N$=12", "$N$=24", "$N$=48", "$G$=2", "$G$=6"]
CMAP = LinearSegmentedColormap.from_list("err", ["#FBF8F2", "#F3E2C7", "#E9B98E", "#D7835F", "#B0503A", "#6E2A1F"])


def load_paired(path):
    """组 → 回合 → 方法 → 误差 (12,)；检验种子 21–40"""
    P = defaultdict(dict)
    for cond, n, seed, ms, *_ in json.load(gzip.open(path)):
        if seed < 21:
            continue
        g = group_of(cond, n)
        if g is None:
            continue
        d = {}
        for m, (a, b) in ms.items():
            s = np.array(a) + np.array(b)
            if s[12] > 0:
                d[m] = s[:12] / s[12]
        P[g][(cond, n, seed)] = d
    return P


def as_arrays(P):
    return {g: {m: np.array([e[m] for e in eps.values() if m in e])
                for m in set().union(*[e.keys() for e in eps.values()])} for g, eps in P.items()}


def heat(ax, M, rows, cols, norm, best_rows, fmt, sep=None, rowlab=True, pct=None):
    """误差热力矩阵：格内数值（×10⁻³），每列聚合匹配之外最优者加描边"""
    ax.imshow(M, cmap=CMAP, norm=norm, aspect="auto", interpolation="nearest")
    for i in range(M.shape[0]):
        for j in range(M.shape[1]):
            v = M[i, j]
            if np.isnan(v):
                continue
            rgb = CMAP(norm(v))[:3]
            lum = 0.299 * rgb[0] + 0.587 * rgb[1] + 0.114 * rgb[2]
            txt = fmt(v) if pct is None or np.isnan(pct[i, j]) else f"{fmt(v)}\n({pct[i, j]:.2f})"
            ax.text(j, i, txt, ha="center", va="center", fontsize=5.4 if pct is None else 4.9,
                    color="white" if lum < 0.55 else INK, linespacing=1.15,
                    fontweight="bold" if (i, j) in best_rows else "normal")
    for (i, j) in best_rows:
        ax.add_patch(Rectangle((j - 0.5, i - 0.5), 1, 1, fill=False, ec=BLUE, lw=1.1, zorder=5))
    ax.set_xticks(range(len(cols)), cols)
    ax.set_yticks(range(len(rows)), rows if rowlab else [""] * len(rows))
    ax.tick_params(length=0, pad=2)
    ax.xaxis.set_ticks_position("top")
    for s in ax.spines.values():
        s.set_visible(False)
    if sep is not None:
        for y in sep:
            ax.axhline(y, color="white", lw=2.2)
    ax.set_xticks(np.arange(-0.5, len(cols)), minor=True)
    ax.set_yticks(np.arange(-0.5, len(rows)), minor=True)
    ax.grid(which="minor", color="white", lw=0.6)
    ax.tick_params(which="minor", length=0)


def fig_frozen(P, T, out):
    rows_g = [("AMDE", "AMDE"), ("AMDE-hold", "AMDE-H"), ("AMDE-PI", "AMDE-PI"), ("FODAC", "FODAC$^\\star$"),
              ("PI-DAC", "PI-DAC$^\\star$"), ("PushSum", "PushSum$^\\star$"), ("Legacy", "Legacy$^\\star$"),
              ("Flooding", "Flooding$^\\star$"), ("Flood-fresh", "Flood-fresh$^\\star$"), ("Central", "Central")]
    rows_o = [("AMDE-C", "AMDE-C$^\\star$"), ("AMDE", "AMDE"), ("AMDE-PI-C", "AMDE-PI-C$^\\star$"), ("FODAC", "FODAC$^\\star$"),
              ("PI-DAC", "PI-DAC$^\\star$"), ("PushSum", "PushSum$^\\star$"), ("Legacy", "Legacy$^\\star$"),
              ("Flooding", "Flooding$^\\star$"), ("Flood-fresh", "Flood-fresh$^\\star$"), ("Central", "Central")]
    agg = 7  # 前 7 行只交换汇总量
    norm = LogNorm(0.03, 0.32)
    rows_csv = []
    fig = plt.figure(figsize=(W2, 74 * MM))
    axA = fig.add_axes([0.088, 0.12, 0.235, 0.66])
    axB = fig.add_axes([0.43, 0.12, 0.235, 0.66])
    axC = fig.add_axes([0.735, 0.17, 0.26, 0.61])
    for ax, tgt, rows, ttl in ((axA, "A", rows_g, "Global target"), (axB, "B", rows_o, "Observable target")):
        M = np.full((len(rows), len(GROUPS)), np.nan)
        for i, (k, _) in enumerate(rows):
            for j, g in enumerate(GROUPS):
                e = T["frozen"].get(f"{tgt}|{g}|{k}")
                if e:
                    M[i, j] = e["v"]
                    rows_csv.append([tgt, g, k, e["m"], f"{e['v']:.5f}"])
        best = {(int(np.nanargmin(M[:agg, j])), j) for j in range(M.shape[1])}
        heat(ax, M, [r[1] for r in rows], GLAB2, norm, best, lambda v: f"{1000 * v:.0f}" if v >= 0.1 else f"{1000 * v:.1f}",
             sep=[agg - 0.5], rowlab=True)
        ax.set_title(ttl, loc="left", fontweight="bold", pad=14)
        ax.text(-0.5, len(rows) - 0.1, "", fontsize=5)
    for ax in (axA, axB):
        ax.text(-0.62, 7.0, "state\nsharing", rotation=90, fontsize=5.2, color=TERRA, ha="right", va="center",
                transform=ax.transData, linespacing=0.95) if False else None
    # 色标
    cax = fig.add_axes([0.088, 0.055, 0.577, 0.02])
    cb = fig.colorbar(plt.cm.ScalarMappable(norm=norm, cmap=CMAP), cax=cax, orientation="horizontal")
    cb.set_ticks([0.03, 0.05, 0.1, 0.2, 0.3], labels=["30", "50", "100", "200", "300"])
    cb.ax.tick_params(length=2, labelsize=5.8, pad=1)
    cb.ax.xaxis.set_minor_formatter(mt.NullFormatter())
    cb.ax.tick_params(which="minor", length=0)
    cb.outline.set_visible(False)
    cb.set_label("Index MAE (×10$^{-3}$); boxed: lowest aggregate-only error; rows below the white rule relay states",
                 fontsize=5.8, labelpad=2)

    # c：逐回合配对差值雨云图
    ax = axC
    ax.axvspan(-DELTA, DELTA, color="#E4ECF6", lw=0, zorder=0)
    ax.axvline(0, color=INK2, lw=0.6, zorder=1)
    rng = np.random.default_rng(3)
    refs = [("Flooding", TERRA, "vs Flooding$^\\star$"), ("FODAC", G2, "vs FODAC$^\\star$")]
    for i, g in enumerate(GROUPS):
        for k, (ref, col, lab) in enumerate(refs):
            mr = mname(T, "A", g, ref)
            d = np.array([e["AMDE"][5] - e[mr][5] for e in P[g].values() if "AMDE" in e and mr in e])
            y0 = i + (k - 0.5) * 0.42
            # 半边小提琴（上方）
            kde_x = np.linspace(-0.03, 0.03, 300)
            bw = 0.9 * min(d.std(), np.subtract(*np.percentile(d, [75, 25])) / 1.34) * len(d) ** -0.2
            dens = np.exp(-0.5 * ((kde_x[:, None] - d[None, :]) / bw) ** 2).sum(1)
            dens = dens / dens.max() * 0.17
            keep = dens > 0.004
            ax.fill_between(kde_x[keep], y0, y0 - dens[keep], color=col, alpha=0.28, lw=0, zorder=2)
            ax.plot(kde_x[keep], y0 - dens[keep], color=col, lw=0.5, zorder=2)
            # 逐回合散点（下方）
            ax.scatter(d, y0 + 0.07 + rng.uniform(0, 0.1, len(d)), s=1.2, color=col, alpha=0.55, lw=0, zorder=3)
            m, lo, hi = boot_ci(d)
            ax.plot([lo, hi], [y0, y0], color=INK, lw=1.0, zorder=4, solid_capstyle="butt")
            ax.plot(m, y0, "o", ms=3.2, mfc=col, mec=INK, mew=0.5, zorder=5)
            rows_csv.append(["paired", g, "AMDE-" + ref, mr, len(d), f"{m:.5f}", f"{lo:.5f}", f"{hi:.5f}"])
    ax.set_yticks(range(len(GROUPS)), GLAB2)
    ax.set_ylim(len(GROUPS) - 0.45, -0.75)
    ax.set_xlim(-0.03, 0.025)
    ax.xaxis.set_major_locator(mt.MultipleLocator(0.01))
    ax.xaxis.set_major_formatter(mt.FuncFormatter(lambda v, _: "0" if abs(v) < 1e-9 else f"{v:+.2f}"))
    ax.tick_params(axis="y", length=0)
    ax.spines["left"].set_visible(False)
    hgrid(ax, "x")
    ax.set_xlabel("Per-episode $\\Delta$ index MAE (AMDE $-$ reference)")
    ax.set_title("Paired differences per episode", loc="left", fontweight="bold", pad=14)
    from matplotlib.lines import Line2D
    ax.legend(handles=[Line2D([], [], ls="none", marker="o", ms=3.2, mfc=c, mec=INK, mew=0.5, label=l) for _, c, l in refs]
              + [plt.Rectangle((0, 0), 1, 1, color="#E4ECF6", label="$\\pm\\delta$")],
              loc="lower left", bbox_to_anchor=(0.0, 1.0), ncol=3, fontsize=5.8, handletextpad=0.3, columnspacing=0.9,
              borderaxespad=0.1)
    for a, L in ((axA, "a"), (axB, "b"), (axC, "c")):
        bb = a.get_position()
        fig.text(bb.x0 - (0.08 if L == "a" else (0.085 if L == "b" else 0.04)), 0.975, L, fontsize=8.5,
                 fontweight="bold", va="top")
    save(fig, os.path.join(out, "fig_frozen"), rows_csv, ["panel", "group", "method", "selected", "n_or_value", "mean", "lo", "hi"])


def fig_components(E, T, out):
    fams = ["PushSum", "PI-DAC", "FODAC", "Flooding", "AMDE-PI", "AMDE"]
    Ns = ["N=12", "N=24", "N=48"]
    xs = np.log2([12, 24, 48])
    fig = plt.figure(figsize=(W2, 52 * MM))
    rows = []
    names = COMPS + ["SCI"]
    axs = []
    w, gap, x0 = 0.13, 0.035, 0.055
    for k, cname in enumerate(names):
        ax = fig.add_axes([x0 + k * (w + gap), 0.17, w, 0.6])
        if k == 5:
            ax.set_facecolor("#F3F6FA")
        for fam in fams:
            st = STY[fam]
            ys, los, his = [], [], []
            for g in Ns:
                m = mname(T, "A", g, fam)
                y, lo, hi = boot_ci(E[g][m][:, k])
                ys.append(y), los.append(lo), his.append(hi)
                rows.append([cname, g, fam, m, len(E[g][m]), f"{y:.5f}", f"{lo:.5f}", f"{hi:.5f}"])
            hero = st["fam"] == 0
            col = st.get("edge", st["c"]) if fam == "AMDE-PI" else st["c"]
            if fam in ("AMDE", "Flooding"):
                ax.fill_between(xs, los, his, color=col, alpha=0.15, lw=0, zorder=2)
            ax.plot(xs, ys, color=col, lw=1.3 if hero else 0.85, zorder=3 + hero,
                    ls=(0, (2.4, 1.2)) if fam == "Flooding" else "-")
            for x, y in zip(xs, ys):
                dot(ax, x, y, st, z=5 if hero else 4)
        ax.set_xticks(xs, ["12", "24", "48"])
        ax.set_xlim(xs[0] - 0.25, xs[-1] + 0.25)
        if k == 5:
            ax.set_ylim(0.035, 0.075)
        else:
            ax.set_ylim(bottom=0)
        ax.yaxis.set_major_locator(mt.MaxNLocator(4))
        ax.yaxis.set_major_formatter(mt.FuncFormatter(lambda v, _: f"{v:.2f}".rstrip("0").rstrip(".") if v else "0"))
        hgrid(ax)
        ax.set_title(cname if k < 5 else "Index (SCI)", loc="left", fontweight="bold", fontsize=6.8)
        if k == 0:
            ax.set_ylabel("MAE, global target")
        ax.set_xlabel("$N$", labelpad=1)
        axs.append(ax)
    for a, L in zip(axs, "abcdef"):
        bb = a.get_position()
        fig.text(bb.x0 - 0.035, bb.y1 + 0.05, L, fontsize=8.5, fontweight="bold", va="bottom")
    legend_strip(fig, ["AMDE", "AMDE-PI", "FODAC", "PI-DAC", "PushSum", "Flooding"], 0.885)
    save(fig, os.path.join(out, "fig_components"), rows, ["component", "group", "family", "method", "n", "mean", "lo", "hi"])


def read_mac_p(path):
    """tab_mac.tex → {信道: {N: {方法: (误差, 包成功率或 nan)}}}"""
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
        row = {}
        for c, v in zip(cols, p[2:]):
            nums = re.findall(r"\d+\.\d+", v)
            row[c] = (float(nums[0]), float(nums[1]) if len(nums) > 1 else np.nan)
        M[cur][int(p[1])] = row
    return M


def fig_resid(T, macp, out):
    fig = plt.figure(figsize=(W2, 62 * MM))
    rows = []
    # a：堆叠面积
    ax = fig.add_axes([0.07, 0.16, 0.30, 0.66])
    R = T["resid"]
    Ns = ["N=12", "N=24", "N=48"]
    xs = np.log2([12, 24, 48])
    lv = {k: np.array([R[f"{g}|{k}"]["index"] for g in Ns]) for k in ("AMDE-orNow", "AMDE-orEMA", "AMDE-orComp", "AMDE", "Flooding")}
    ax.fill_between(xs, 0.034, lv["AMDE-orNow"], color="#F1F1EF", lw=0, zorder=1)
    for a, b, col, lab in (("AMDE-orNow", "AMDE-orEMA", BLUE3, "lag"), ("AMDE-orEMA", "AMDE-orComp", BLUE2, "partition"),
                           ("AMDE-orComp", "AMDE", BLUE, "mixing")):
        ax.fill_between(xs, lv[a], lv[b], color=col, lw=0, zorder=2, alpha=0.95)
        for g, va, vb in zip(Ns, lv[a], lv[b]):
            rows.append(["area", g, lab, f"{va:.5f}", f"{vb:.5f}"])
    ax.plot(xs, lv["AMDE-orNow"], color=INK2, lw=0.8, zorder=3)
    ax.plot(xs, lv["AMDE"], color=BLUE, lw=1.4, zorder=4, marker="o", ms=3.6, mec="white", mew=0.5)
    ax.plot(xs, lv["Flooding"], color=TERRA, lw=1.1, ls=(0, (2.4, 1.3)), zorder=4, marker="D", ms=3.2, mfc="white", mec=TERRA, mew=0.8)
    ax.text(xs[1], lv["AMDE-orNow"][1] - 0.0009, "Oracle-now", fontsize=5.6, color=INK2, ha="center", va="top")
    ax.text(xs[2] - 0.04, lv["AMDE"][2] + 0.0006, "AMDE", fontsize=6, color=BLUE, ha="right", va="bottom", fontweight="bold")
    ax.text(xs[0] + 0.08, lv["Flooding"][0] + 0.0004, "Flooding$^\\star$", fontsize=5.8, color=TERRA, ha="left", va="bottom")
    ax.legend(handles=[plt.Rectangle((0, 0), 1, 1, color=c, label=l) for c, l in ((BLUE3, "+ lag"), (BLUE2, "+ partition"), (BLUE, "+ mixing"))],
              loc="upper center", ncol=3, fontsize=5.8, handlelength=1.0, handleheight=0.7, columnspacing=0.8, handletextpad=0.3,
              bbox_to_anchor=(0.5, 1.0))
    ax.set_xticks(xs, ["12", "24", "48"])
    ax.set_xlim(xs[0] - 0.1, xs[-1] + 0.1)
    ax.set_ylim(0.035, 0.0575)
    ax.yaxis.set_major_locator(mt.MultipleLocator(0.005))
    ax.yaxis.set_major_formatter(mt.FormatStrFormatter("%.3f"))
    hgrid(ax)
    ax.set_xlabel("Swarm size $N$")
    ax.set_ylabel("Index MAE, global target")
    ax.set_title("Oracle decomposition across sizes", loc="left", fontweight="bold")

    # b：信道竞争热力矩阵
    M = read_mac_p(macp)
    chans = list(M)
    meth = ["AMDE", "AMDE-PI", "FODAC", "PushSum", "Flooding"]
    cols, V, Pp = [], [], []
    for ch in chans:
        for n in sorted(M[ch]):
            cols.append(n)
            V.append([M[ch][n][m][0] for m in meth])
            Pp.append([M[ch][n][m][1] for m in meth])
            for m in meth:
                rows.append(["contention", ch, m, n, f"{M[ch][n][m][0]:.3f}", M[ch][n][m][1]])
    V, Pp = np.array(V).T, np.array(Pp).T
    axb = fig.add_axes([0.49, 0.2, 0.505, 0.52])
    norm = LogNorm(0.04, 0.25)
    best = {(int(np.argmin(V[:4, j])), j) for j in range(V.shape[1])}
    heat(axb, V, ["AMDE", "AMDE-PI", "FODAC", "PushSum", "Flooding"], [f"{c}" for c in cols], norm, best,
         lambda v: f"{v:.3f}", sep=[3.5], pct=Pp)
    for k in (2.5, 5.5):
        axb.axvline(k, color="white", lw=2.6)
    for k, ch in enumerate(chans):
        lab = {"none": "no contention"}.get(ch, ch.replace(", ", " · ") + " frames")
        axb.text(1 + 3 * k, -1.05, lab, ha="center", va="bottom", fontsize=6, fontweight="bold", color=INK)
    axb.text(4, 4.85, "columns: swarm size $N$; in parentheses: packet success probability at the mean packet length;\n"
                      "boxed: lowest aggregate-only error; Flooding relays individual states", ha="center", va="top",
             fontsize=5.4, color=INK2, linespacing=1.2)
    axb.set_title("Index MAE under shared-channel contention", loc="left", fontweight="bold", pad=24)
    for a, L, dx in ((ax, "a", 0.06), (axb, "b", 0.07)):
        bb = a.get_position()
        fig.text(bb.x0 - dx, 0.975, L, fontsize=8.5, fontweight="bold", va="top")
    save(fig, os.path.join(out, "fig_resid"), rows, ["panel", "group", "item", "a", "b", "c"])


def main():
    epp, tp, macp, out = sys.argv[1:5]
    style()
    P = load_paired(epp)
    E = as_arrays(P)
    T = json.load(open(tp))
    fig_frozen(P, T, out)
    fig_components(E, T, out)
    fig_resid(T, macp, out)


if __name__ == "__main__":
    main()
