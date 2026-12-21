#!/usr/bin/env python3
"""
数据图第三版：以时间动态为主（冻结设计研究，检验种子 21–40）。

  python3 -I Tools/est_paper_figs8.py <sweep14 目录> <tables6.json> <tab_mac.tex> <输出目录> [--ep E6_n24_s21]

fig_frozen      a 示例回合中 SCI 真值与各方法估计随时间（AMDE 含机间范围）；b 同一回合的误差；
                c 按复合事件对齐的平均误差（N=12/24/48，E6 全部检验回合）；d 误差–报文字节前沿
fig_components  示例回合中 5 个分量的真值与估计随时间（分区时段加底色）
fig_resid       a 按分区开始对齐的误差（全局 / 可观测目标；保留与释放）；b 信道竞争热力矩阵
所选网格点与 tables6.json 一致（selG 用于全局目标，selO 用于可观测目标）。
"""
import argparse
import csv
import gzip
import json
import os
import pickle
import sys
from collections import defaultdict

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt
import matplotlib.ticker as mt
from matplotlib.colors import LogNorm
from matplotlib.lines import Line2D
import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from est_paper_figs6 import (style, MM, W2, INK, INK2, GRID, BLUE, BLUE2, BLUE3, TERRA, G1, G2, G3, STY,  # noqa: E402
                             handle, legend_strip, save, hgrid)
from est_paper_figs7 import heat, read_mac_p  # noqa: E402

NS = [12, 24, 48]
SEEDS = range(21, 41)
T_EVENT = 200.0
COLS = ["t", "method", "truth0", "truth1", "truth2", "truth3", "truth4", "truth5", "mae0", "mae1", "mae2", "mae3",
        "mae4", "mae5", "bias0", "bias1", "bias2", "bias3", "bias4", "bias5", "bytes", "ncomp", "cmae5"]
COMP = ["Motion", "Space", "Safety", "Topology", "Task"]


def selections(T):
    """规模 → {族: 方法名}，分全局 (G) 与可观测 (O) 目标"""
    out = {}
    for tgt, key in (("G", "selG"), ("O", "selO")):
        for n in NS:
            d = {fam: v[f"N={n}"] for fam, v in T[key].items() if f"N={n}" in v}
            d.update({"AMDE": "AMDE", "AMDE-PI": "AMDE-PI", "AMDE-H": "AMDE-hold"})
            out[(tgt, n)] = d
    return out


def read_episode(path, methods):
    r = csv.reader(gzip.open(path, "rt"))
    h = next(r)
    idx = [h.index(c) for c in COLS]
    acc = defaultdict(list)
    for row in r:
        if row[1] in methods:
            acc[row[1]].append([float(row[i]) if k != 1 else 0.0 for k, i in enumerate(idx)])
    return {m: np.array(v) for m, v in acc.items()}


def load(d, T, cache):
    if os.path.exists(cache):
        return pickle.load(open(cache, "rb"))
    sel = selections(T)
    D = {}
    for n in NS:
        meths = set(sel[("G", n)].values()) | set(sel[("O", n)].values())
        for cond in ("E1", "E6"):
            for s in SEEDS:
                p = os.path.join(d, f"{cond}_n{n}_s{s}_summary.csv.gz")
                if os.path.exists(p):
                    D[(cond, n, s)] = read_episode(p, meths)
        print(f"N={n}: {sum(1 for k in D if k[1] == n)} episodes")
    pickle.dump(D, open(cache, "wb"))
    return D


def col(a, name):
    return a[:, COLS.index(name)]


def nodes(path):
    """逐机 AMDE 估计 → 每轮的 10/50/90 百分位与区间均值（SCI）"""
    r = csv.reader(gzip.open(path, "rt"))
    h = next(r)
    it, ie, il, ih = (h.index(c) for c in ("t", "est5", "lo5", "hi5"))
    by = defaultdict(list)
    for row in r:
        by[float(row[it])].append((float(row[ie]), float(row[il]), float(row[ih])))
    ts = np.array(sorted(by))
    q = np.array([np.percentile([e for e, _, _ in by[t]], [10, 50, 90]) for t in ts])
    iv = np.array([np.mean([[l, u] for _, l, u in by[t]], axis=0) for t in ts])
    return ts, q, iv


def runs(mask):
    """布尔序列 → [(开始下标, 结束下标)]"""
    out, start = [], None
    for i, v in enumerate(mask):
        if v and start is None:
            start = i
        if not v and start is not None:
            out.append((start, i - 1))
            start = None
    if start is not None:
        out.append((start, len(mask) - 1))
    return out


def shade_partitions(ax, t, nc, y0=0, y1=1, label=False):
    for a, b in runs(nc > 1):
        if t[b] - t[a] < 2:
            continue
        ax.axvspan(t[a], t[b], color="#EDE7DD", lw=0, zorder=0)
    ax.axvline(T_EVENT, color=TERRA, lw=0.7, ls=(0, (1.5, 1.2)), zorder=1)


def smooth(y, k=9):
    if len(y) < k:
        return y
    w = np.ones(k) / k
    return np.convolve(np.pad(y, (k // 2, k // 2), mode="edge"), w, mode="valid")


FAMS = [("AMDE", BLUE, 1.4, "-"), ("Flooding", TERRA, 1.0, (0, (2.6, 1.3))), ("FODAC", G1, 0.9, "-"), ("PushSum", G3, 0.9, "-")]


def fig_frozen(D, T, d, ep, out):
    sel = selections(T)
    cond, n, s = ep
    E = D[ep]
    sg = sel[("G", n)]
    rows = []
    fig = plt.figure(figsize=(W2, 98 * MM))
    axA = fig.add_axes([0.065, 0.585, 0.56, 0.30])
    axB = fig.add_axes([0.065, 0.405, 0.56, 0.15], sharex=axA)
    axD = fig.add_axes([0.715, 0.405, 0.275, 0.48])
    axC = [fig.add_axes([0.065 + k * 0.315, 0.075, 0.27, 0.215]) for k in range(3)]

    # a：示例回合 SCI
    a0 = E["AMDE"]
    t = col(a0, "t")
    m = t >= 30
    nc = col(a0, "ncomp")
    shade_partitions(axA, t, nc)
    ts, q, iv = nodes(os.path.join(d, f"{cond}_n{n}_s{s}_nodes.csv.gz"))
    mm = ts >= 30
    axA.fill_between(ts[mm], q[mm, 0], q[mm, 2], color=BLUE2, alpha=0.45, lw=0, zorder=2)
    truth = col(a0, "truth5")
    axA.plot(t[m], truth[m], color=INK, lw=0.9, zorder=5)
    for fam, c, lw, ls in FAMS:
        a = E[sg.get(fam, fam)]
        est = col(a, "truth5") + col(a, "bias5")
        tt = col(a, "t")
        k = tt >= 30
        axA.plot(tt[k], est[k], color=c, lw=lw * 0.8, ls=ls, zorder=4 if fam == "AMDE" else 3)
        rows.append(["episode_mean_abs_err", f"{cond}_n{n}_s{s}", fam, sg.get(fam, fam), f"{np.mean(col(a, 'mae5')[k]):.5f}"])
    axA.set_ylabel("Cohesion index")
    axA.set_ylim(0, 0.5)
    hgrid(axA)
    plt.setp(axA.get_xticklabels(), visible=False)
    ymax = axA.get_ylim()[1]
    axA.text(T_EVENT + 3, ymax * 0.97, "compound event", fontsize=5.8, color=TERRA, va="top")
    pr = runs(nc > 1)
    if pr:
        a_, b_ = max(pr, key=lambda r: t[r[1]] - t[r[0]])
        axA.text((t[a_] + t[b_]) / 2, ymax * 0.97, "partitioned", fontsize=5.8, color="#9B8B73", ha="center", va="top")
    hs = [Line2D([], [], color=INK, lw=1.3, label="truth"),
          Line2D([], [], color=BLUE, lw=1.4, label="AMDE (mean)"),
          plt.Rectangle((0, 0), 1, 1, color=BLUE2, alpha=0.45, label="AMDE, 10–90% of vehicles"),
          Line2D([], [], color=TERRA, lw=1.0, ls=(0, (2.6, 1.3)), label="Flooding$^\\star$"),
          Line2D([], [], color=G1, lw=0.9, label="FODAC$^\\star$"), Line2D([], [], color=G3, lw=0.9, label="PushSum$^\\star$")]
    axA.legend(handles=hs, loc="lower left", bbox_to_anchor=(0, 1.0), ncol=4, fontsize=5.8, handlelength=1.6,
               columnspacing=0.9, handletextpad=0.4, borderaxespad=0.15)
    axA.set_title(f"E6, $N$ = {n}, seed {s}", loc="right", fontsize=6.2, color=INK2, pad=14)

    # b：同一回合的误差
    shade_partitions(axB, t, nc)
    for fam, c, lw, ls in FAMS:
        a = E[sg.get(fam, fam)]
        tt = col(a, "t")
        k = tt >= 30
        axB.plot(tt[k], smooth(col(a, "mae5")[k]), color=c, lw=lw * 0.9, ls=ls, zorder=4 if fam == "AMDE" else 3)
    axB.set_xlim(30, 600)
    axB.set_ylim(0, None)
    axB.yaxis.set_major_locator(mt.MaxNLocator(3))
    hgrid(axB)
    axB.set_ylabel("|error|")
    axB.set_xlabel("Simulation time (s)")

    # c：按事件对齐（E6 全部检验回合）
    win = np.arange(-30, 150.5, 0.5)
    for k, n2 in enumerate(NS):
        ax = axC[k]
        sg2 = sel[("G", n2)]
        ax.axvspan(-30, 0, color="#F6F6F4", lw=0, zorder=0)
        ax.axvline(0, color=TERRA, lw=0.7, ls=(0, (1.5, 1.2)))
        for fam, c, lw, ls in FAMS:
            Y = []
            for s2 in SEEDS:
                a = D.get(("E6", n2, s2), {}).get(sg2.get(fam, fam))
                if a is None:
                    continue
                Y.append(np.interp(T_EVENT + win, col(a, "t"), col(a, "mae5")))
            Y = np.array(Y)
            mu = smooth(Y.mean(0), 9)
            se = smooth(Y.std(0) / np.sqrt(len(Y)), 9)
            ax.fill_between(win, mu - 1.96 * se, mu + 1.96 * se, color=c, alpha=0.15 if fam in ("AMDE", "Flooding") else 0.0, lw=0)
            ax.plot(win, mu, color=c, lw=lw, ls=ls, zorder=4 if fam == "AMDE" else 3)
            for w_, v_ in zip(win[::10], mu[::10]):
                rows.append(["event_aligned", f"N={n2}", fam, sg2.get(fam, fam), f"{w_:.1f}", f"{v_:.5f}", len(Y)])
        ax.set_xlim(-30, 150)
        ax.set_ylim(0, None)
        ax.yaxis.set_major_locator(mt.MaxNLocator(4))
        hgrid(ax)
        ax.set_title(f"$N$ = {n2}  ({len(Y)} E6 episodes)", loc="left", fontsize=6.4, fontweight="bold")
        ax.set_xlabel("Time since compound event (s)")
        if k == 0:
            ax.set_ylabel("Mean |error| of index")

    # d：误差–字节
    ax = axD
    for fam in ("AMDE", "AMDE-PI", "FODAC", "PI-DAC", "PushSum", "Flooding"):
        st = STY[fam]
        X, Y = [], []
        for n2 in NS:
            name = sel[("G", n2)].get(fam, fam)
            e_, b_ = [], []
            for cond2 in ("E1", "E6"):
                for s2 in SEEDS:
                    a = D.get((cond2, n2, s2), {}).get(name)
                    if a is None:
                        continue
                    k = col(a, "t") >= 30
                    e_.append(col(a, "mae5")[k].mean())
                    b_.append(col(a, "bytes")[k].mean())
            X.append(np.mean(b_)), Y.append(np.mean(e_))
            rows.append(["pareto", f"N={n2}", fam, name, f"{np.mean(b_):.1f}", f"{np.mean(e_):.5f}", len(e_)])
        c = st.get("edge", st["c"]) if fam == "AMDE-PI" else st["c"]
        ax.plot(X, Y, color=c, lw=0.8, zorder=2, alpha=0.8)
        for x_, y_, n2 in zip(X, Y, NS):
            face = "white" if st.get("hollow") else st["c"]
            ax.plot(x_, y_, st["mk"], ms=st["ms"] + (n2 / 24), mfc=face, mec=st.get("edge", st["c"]), mew=0.6, zorder=4)
        if fam in ("AMDE", "Flooding", "AMDE-PI"):
            for x_, y_, n2 in zip(X, Y, NS):
                ax.annotate(f"{n2}", (x_, y_), xytext=(3, 3 if fam != "Flooding" else -7), textcoords="offset points",
                            fontsize=5.2, color=c)
    ax.set_xscale("log")
    ax.set_xlabel("Bytes per vehicle per round")
    ax.set_ylabel("Index MAE, global target")
    ax.set_xticks([200, 500, 1000, 2000], ["200", "500", "1000", "2000"])
    ax.xaxis.set_minor_formatter(mt.NullFormatter())
    hgrid(ax)
    ax.grid(True, axis="x", color=GRID, lw=0.5)
    ax.legend(handles=[handle(f) for f in ("AMDE", "AMDE-PI", "FODAC", "PI-DAC", "PushSum", "Flooding")],
              loc="upper right", fontsize=5.6, handletextpad=0.2, borderaxespad=0.2, ncol=2, columnspacing=0.6)
    ax.text(0.97, 0.03, "labels: swarm size $N$", transform=ax.transAxes, fontsize=5.3, color=INK2, ha="right")

    for ax_, L, dx, dy in ((axA, "a", 0.055, 0.06), (axB, "b", 0.055, 0.0), (axD, "c", 0.05, 0.06), (axC[0], "d", 0.055, 0.03)):
        bb = ax_.get_position()
        fig.text(bb.x0 - dx, bb.y1 + dy, L, fontsize=8.5, fontweight="bold", va="top")
    save(fig, os.path.join(out, "fig_frozen"), rows, ["panel", "group", "family", "method", "x", "y", "n"])


def fig_components(D, T, d, ep, out):
    sel = selections(T)
    cond, n, s = ep
    E = D[ep]
    sg = sel[("G", n)]
    rows = []
    fig = plt.figure(figsize=(W2, 56 * MM))
    axs = []
    h, top = 0.138, 0.86
    for k in range(5):
        ax = fig.add_axes([0.085, top - (k + 1) * (h + 0.018), 0.905, h], sharex=axs[0] if axs else None)
        a0 = E["AMDE"]
        t = col(a0, "t")
        m = t >= 30
        shade_partitions(ax, t, col(a0, "ncomp"))
        ax.plot(t[m], col(a0, f"truth{k}")[m], color=INK, lw=1.1, zorder=5)
        for fam, c, lw, ls in FAMS[:3]:
            a = E[sg.get(fam, fam)]
            tt = col(a, "t")
            kk = tt >= 30
            est = col(a, f"truth{k}") + col(a, f"bias{k}")
            ax.plot(tt[kk], est[kk], color=c, lw=lw * 0.85, ls=ls, zorder=4 if fam == "AMDE" else 3)
            rows.append([COMP[k], fam, sg.get(fam, fam), f"{np.mean(col(a, f'mae{k}')[kk]):.5f}"])
        ax.set_ylim(-0.05, 1.08)
        ax.set_yticks([0, 1], ["0", "1"])
        hgrid(ax)
        ax.text(-0.035, 0.5, COMP[k], transform=ax.transAxes, rotation=0, fontsize=6.4, ha="right", fontweight="bold",
                va="center")
        if k < 4:
            plt.setp(ax.get_xticklabels(), visible=False)
        axs.append(ax)
    axs[-1].set_xlim(30, 600)
    axs[-1].set_xlabel("Simulation time (s)")
    axs[0].text(T_EVENT + 3, 1.02, "compound event", fontsize=5.6, color=TERRA, va="top")
    hs = [Line2D([], [], color=INK, lw=1.1, label="truth"), Line2D([], [], color=BLUE, lw=1.2, label="AMDE (mean over vehicles)"),
          Line2D([], [], color=TERRA, lw=0.85, ls=(0, (2.6, 1.3)), label="Flooding$^\\star$"),
          Line2D([], [], color=G1, lw=0.8, label="FODAC$^\\star$"),
          plt.Rectangle((0, 0), 1, 1, color="#EDE7DD", label="partitioned")]
    fig.legend(handles=hs, loc="lower center", bbox_to_anchor=(0.5, 0.905), ncol=5, fontsize=6, handlelength=1.6,
               columnspacing=1.2)
    save(fig, os.path.join(out, "fig_components"), rows, ["component", "family", "method", "episode_mae"])


def fig_resid(D, T, macp, out):
    sel = selections(T)
    rows = []
    fig = plt.figure(figsize=(W2, 58 * MM))
    win = np.arange(-20, 90.5, 0.5)
    fams = [("AMDE-H", BLUE2, "-", 1.1), ("AMDE", BLUE, "-", 1.3), ("AMDE-C", BLUE, (0, (2.6, 1.3)), 1.1), ("Flooding", TERRA, (0, (1.4, 1.2)), 1.0)]
    axs = []
    for j, (tgt, key, ttl) in enumerate((("G", "mae5", "Global target"), ("O", "cmae5", "Observable target"))):
        ax = fig.add_axes([0.065 + j * 0.25, 0.17, 0.2, 0.6])
        ax.axvspan(0, 90, color="#F3EEE6", lw=0, zorder=0)
        ax.axvline(0, color=INK2, lw=0.6)
        for fam, c, ls, lw in fams:
            Y = []
            for (cond, n, s), E in D.items():
                if n != 24:
                    continue
                name = sel[(tgt, n)].get(fam, fam)
                a = E.get(name)
                if a is None:
                    continue
                t, nc = col(a, "t"), col(a, "ncomp")
                for st_, en_ in runs(nc > 1):
                    if t[st_] < 40 or t[en_] - t[st_] < 30 or (st_ > 0 and nc[max(0, st_ - 40):st_].max() > 1):
                        continue
                    yy = np.interp(t[st_] + win, t, col(a, key), right=np.nan)
                    yy[win > t[en_] - t[st_]] = np.nan
                    Y.append(yy)
            Y = np.array(Y)
            mu = np.nanmean(Y, 0)
            ax.plot(win, smooth(mu, 9), color=c, ls=ls, lw=lw, zorder=3)
            for w_, v_ in zip(win[::10], mu[::10]):
                rows.append(["split_aligned", tgt, fam, sel[(tgt, 24)].get(fam, fam), f"{w_:.1f}", f"{v_:.5f}", len(Y)])
        ax.set_xlim(-20, 90)
        ax.set_ylim(0, None)
        ax.yaxis.set_major_locator(mt.MaxNLocator(4))
        hgrid(ax)
        ax.set_xlabel("Time since split (s)")
        ax.set_title(ttl, loc="left", fontweight="bold")
        if j == 0:
            ax.set_ylabel("Mean |error| of index, $N$ = 24")
        ax.text(2, ax.get_ylim()[1] * 0.97, f"partitioned\n({len(Y)} splits)", fontsize=5.5, color="#9B8B73", va="top", linespacing=1.05)
        axs.append(ax)
    axs[0].legend(handles=[Line2D([], [], color=c, ls=ls, lw=lw, label=lab) for (f, c, ls, lw), lab in
                           zip(fams, ["AMDE-H (retain)", "AMDE", "AMDE-C$^\\star$ (release)", "Flooding$^\\star$"])],
                  loc="lower left", bbox_to_anchor=(0.0, 1.07), ncol=4, fontsize=5.8, handlelength=1.8, columnspacing=1.0,
                  borderaxespad=0)

    M = read_mac_p(macp)
    chans = list(M)
    meth = ["AMDE", "AMDE-PI", "FODAC", "PushSum", "Flooding"]
    cols, V, Pp = [], [], []
    for ch in chans:
        for n in sorted(M[ch]):
            cols.append(n)
            V.append([M[ch][n][m][0] for m in meth])
            Pp.append([M[ch][n][m][1] for m in meth])
    V, Pp = np.array(V).T, np.array(Pp).T
    axb = fig.add_axes([0.615, 0.2, 0.38, 0.52])
    best = {(int(np.argmin(V[:4, j])), j) for j in range(V.shape[1])}
    heat(axb, V, meth, [f"{c}" for c in cols], LogNorm(0.04, 0.25), best, lambda v: f"{v:.3f}", sep=[3.5], pct=Pp)
    for k in (2.5, 5.5):
        axb.axvline(k, color="white", lw=2.6)
    for k, ch in enumerate(chans):
        lab = {"none": "no contention"}.get(ch, ch.replace(", ", " · "))
        axb.text(1 + 3 * k, -1.05, lab, ha="center", va="bottom", fontsize=5.8, fontweight="bold", color=INK)
    axb.text(4, 4.85, "columns: $N$; parentheses: packet success probability; boxed: lowest aggregate-only error",
             ha="center", va="top", fontsize=5.2, color=INK2)
    axb.set_title("Index MAE under contention", loc="left", fontweight="bold", pad=22)
    for a, L, dx in ((axs[0], "a", 0.055), (axs[1], "b", 0.035), (axb, "c", 0.065)):
        bb = a.get_position()
        fig.text(bb.x0 - dx, 0.975, L, fontsize=8.5, fontweight="bold", va="top")
    save(fig, os.path.join(out, "fig_resid"), rows, ["panel", "target", "family", "method", "x", "y", "n"])


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("sweep")
    ap.add_argument("tables")
    ap.add_argument("mac")
    ap.add_argument("out")
    ap.add_argument("--ep", default="E6_n24_s21")
    ap.add_argument("--cache", default="/tmp/figs8_cache.pkl")
    a = ap.parse_args()
    style()
    T = json.load(open(a.tables))
    D = load(a.sweep, T, a.cache)
    # 与表格口径一致：只用仿真时刻不超过回合时长（600 s）的轮次
    D = {k: {m: x[x[:, 0] <= 600.0] for m, x in v.items()} for k, v in D.items()}
    c, n, s = a.ep.split("_")
    ep = (c, int(n[1:]), int(s[1:]))
    fig_frozen(D, T, a.sweep, ep, a.out)
    fig_components(D, T, a.sweep, ep, a.out)
    fig_resid(D, T, a.mac, a.out)


if __name__ == "__main__":
    main()
