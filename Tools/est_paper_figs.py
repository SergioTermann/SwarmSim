#!/usr/bin/env python3
"""
论文插图。

  时序图（用校准后的尺度模型离线重算 AMDE 区间）：
    python3 Tools/est_paper_figs.py ts <runs_dir> <calibration.json> <tag> <out.pdf>
  误差-规模 / 误差-送达率双栏图（由 aggregate.csv）：
    python3 Tools/est_paper_figs.py summary <aggregate.csv> <out.pdf>
  覆盖率校准图（校准集分位数 → 测试集经验覆盖率）：
    python3 Tools/est_paper_figs.py reliability <runs_dir> <calibration.json> <out.pdf>
  消息字节-误差图（E1：字节随规模增长；N=12 / N=48 的字节-误差前沿）：
    python3 Tools/est_paper_figs.py pareto <aggregate.csv> <out.pdf>
"""
import csv
import json
import os
import sys
from collections import defaultdict

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt
import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from est_experiments import opn  # noqa: E402  读 .csv 或 .csv.gz

COMP = ["Motion", "Space", "Safety", "Topology", "Task", "SCI"]

# ---- Nature 风格：无衬线 7 pt、粗体小写分图标号、去掉上/右轴线、细线、单栏 89 mm / 双栏 183 mm ----
MM = 1 / 25.4
W1, W2 = 89 * MM, 182 * MM          # 单栏 / 双栏宽度（双栏取 IEEE \textwidth 7.16 in，按 1:1 嵌入）
INK, INK2 = "#191919", "#666666"
# 方法 → 颜色固定绑定（分类色按固定顺序分配，已用 validate_palette.js 校验相邻对）
COLOR = {"AMDE": "#257de0", "Legacy": "#f47230", "Flooding": "#00b894",
         "FODAC": "#f2a600", "PushSum": "#ee7fac", "Central": "#008a17", "AMDE-PI": "#7a4fd6"}
MARK = {"AMDE": "o", "Legacy": "s", "Flooding": "D", "FODAC": "^", "PushSum": "v", "Central": "P", "AMDE-PI": "h"}
LABEL = {}


def nature_style():
    plt.rcParams.update({
        "font.family": "sans-serif", "font.sans-serif": ["Arial", "Helvetica", "DejaVu Sans"],
        "font.size": 7, "axes.titlesize": 7, "axes.labelsize": 7, "xtick.labelsize": 6, "ytick.labelsize": 6,
        "legend.fontsize": 6, "mathtext.fontset": "custom", "mathtext.rm": "Arial", "mathtext.it": "Arial:italic", "mathtext.cal": "Arial", "mathtext.sf": "Arial", "mathtext.bf": "Arial:bold",
        "axes.linewidth": 0.5, "axes.edgecolor": INK, "axes.labelcolor": INK, "text.color": INK,
        "axes.spines.top": False, "axes.spines.right": False, "axes.titlepad": 3,
        "xtick.major.width": 0.5, "ytick.major.width": 0.5, "xtick.major.size": 2.5, "ytick.major.size": 2.5,
        "xtick.minor.size": 0, "ytick.minor.size": 0, "xtick.direction": "out", "ytick.direction": "out",
        "xtick.color": INK, "ytick.color": INK, "lines.linewidth": 0.9, "lines.markersize": 3,
        "legend.frameon": False, "legend.handlelength": 1.6, "legend.columnspacing": 1.2,
        "pdf.fonttype": 42, "ps.fonttype": 42, "savefig.dpi": 600, "figure.dpi": 150,
    })


def panel(ax, letter, dx=-0.16):
    ax.text(dx, 1.04, letter, transform=ax.transAxes, fontsize=8, fontweight="bold", va="bottom", ha="left")


def save(fig, out):
    os.makedirs(os.path.dirname(out) or ".", exist_ok=True)
    fig.savefig(out, bbox_inches="tight", pad_inches=0.02)
    print("->", out)


def timeseries(d, calp, tag, out):
    cal = json.load(open(calp))
    th, q = np.array(cal["theta"]), np.array(cal["q"])
    meta = json.load(open(os.path.join(d, tag + "_meta.json")))
    by = defaultdict(list)
    for r in csv.DictReader(opn(os.path.join(d, tag + "_summary.csv"))):
        if int(r["n"]) > 0 and float(r["t"]) <= meta["dur"]:
            by[r["method"]].append(r)
    nd = defaultdict(list)
    for r in csv.DictReader(opn(os.path.join(d, tag + "_nodes.csv"))):
        if float(r["t"]) <= meta["dur"]:
            nd[float(r["t"])].append(r)
    ts = sorted(nd)
    lo, hi = np.zeros((6, len(ts))), np.zeros((6, len(ts)))
    for i, t in enumerate(ts):
        rs = nd[t]
        F = np.array([[1.0] + [float(r[f"f{k}"]) for k in range(6)] for r in rs])
        E = np.array([[float(r[f"est{k}"]) for k in range(6)] for r in rs])
        for m in range(6):
            half = q[m] * np.exp(np.clip(F @ th[m], -12, 2))
            lo[m, i] = np.mean(np.clip(E[:, m] - half, 0, 1))
            hi[m, i] = np.mean(np.clip(E[:, m] + half, 0, 1))

    nature_style()
    fig, axes = plt.subplots(2, 3, figsize=(W2, 92 * MM), sharex=True, sharey=True)
    ref = by["AMDE"]
    tt = [float(r["t"]) for r in ref]
    order = ["Legacy", "FODAC", "Flooding", "AMDE"]          # AMDE 最后画，位于最上层
    for k, ax in enumerate(axes.flat):
        ax.fill_between(ts, lo[k], hi[k], color="#b6d5f8", lw=0, label="AMDE 90% interval")
        ax.plot(tt, [float(r[f"truth{k}"]) for r in ref], color=INK, lw=1.1, label="Ground truth")
        for m in order:
            rs = by[m]
            ax.plot([float(r["t"]) for r in rs], [float(r[f"truth{k}"]) + float(r[f"bias{k}"]) for r in rs],
                    color=COLOR[m], lw=1.0 if m == "AMDE" else 0.7, label=LABEL.get(m, m))
        for e in meta["events"]:
            ax.axvline(e["t"], color=INK2, ls=(0, (3, 2)), lw=0.5)
        ax.set_title(COMP[k], loc="left", x=0.0, fontweight="normal")
        ax.set_ylim(0, 1.02)
        ax.set_xlim(0, meta["dur"])
        ax.set_yticks([0, 0.5, 1])
        panel(ax, "abcdef"[k], dx=-0.2 if k % 3 == 0 else -0.1)
    e0 = meta["events"][0]["t"]
    axes[0, 0].text(e0 + 6, 1.03, "Compound fault", fontsize=6, color=INK2, va="bottom", ha="left", clip_on=False)
    for ax in axes[1]:
        ax.set_xlabel("Simulation time (s)")
    for ax in axes[:, 0]:
        ax.set_ylabel("Value")
    h, l = axes[0, 0].get_legend_handles_labels()
    fig.tight_layout(rect=(0, 0, 1, 0.94), w_pad=0.8, h_pad=0.9)
    fig.legend(h, l, loc="lower center", ncol=6, bbox_to_anchor=(0.5, 0.945))
    save(fig, out)


def summary(aggp, out):
    import statistics as st

    rows = list(csv.DictReader(open(aggp)))
    nature_style()
    fig, (a1, a2) = plt.subplots(1, 2, figsize=(W2, 58 * MM))
    meths = ["Legacy", "Central", "FODAC", "PushSum", "Flooding", "AMDE"]
    dodge = dict(zip(meths, np.linspace(-1, 1, len(meths))))   # 横向错开，避免误差棒重叠

    def ci(xs):
        return 1.96 * st.stdev(xs) / len(xs) ** 0.5

    ns = [6, 12, 24, 48]
    cs = [1.0, 0.7, 0.5, 0.3, 0.2, 0.1]
    for m in meths:
        kw = dict(color=COLOR[m], marker=MARK[m], ms=3.2, lw=1.1 if m == "AMDE" else 0.8, capsize=1.2,
                  elinewidth=0.5, capthick=0.5, mew=0, label=LABEL.get(m, m), zorder=3 if m == "AMDE" else 2)
        v = [[float(r["mae_SCI"]) for r in rows if r["method"] == m and r["cond"] == "E1" and int(r["n"]) == n] for n in ns]
        a1.errorbar([n * 2 ** (0.035 * dodge[m]) for n in ns], [st.mean(x) for x in v], yerr=[ci(x) for x in v], **kw)
        v = [[float(r["mae_SCI"]) for r in rows if r["method"] == m and int(r["n"]) == 12 and
              (r["cond"] == "E1" if cc == 1.0 else r["cond"] == f"E2c{cc:g}")] for cc in cs]
        a2.errorbar([cc + 0.008 * dodge[m] for cc in cs], [st.mean(x) for x in v], yerr=[ci(x) for x in v], **kw)
    a1.set_xscale("log", base=2)
    a1.set_xticks(ns)
    a1.set_xticklabels([str(n) for n in ns])
    a1.set_xlabel("Swarm size $N$ (scenario E1)")
    a2.set_xticks(cs)
    a2.set_xticklabels([f"{c:g}" for c in cs])
    a2.set_xlabel("Packet delivery scale $\\beta$ ($N=12$)")
    a2.invert_xaxis()
    for a, t in ((a1, "a"), (a2, "b")):
        a.set_ylabel("SCI mean absolute error")
        a.set_ylim(bottom=0)
        panel(a, t, dx=-0.13)
    h, l = a1.get_legend_handles_labels()
    fig.tight_layout(rect=(0, 0, 1, 0.9), w_pad=2.0)
    fig.legend(h, l, loc="lower center", ncol=6, bbox_to_anchor=(0.5, 0.9))
    save(fig, out)



def diffplot(aggp, out):
    """配对差值图：方法 − AMDE（按种子配对）的均值与 95% CI；Legacy 差值约 0.15，超出纵轴，在图注说明"""
    import statistics as st

    rows = list(csv.DictReader(open(aggp)))
    nature_style()
    fig, (a1, a2) = plt.subplots(1, 2, figsize=(W2, 56 * MM))
    meths = ["Central", "FODAC", "PushSum", "Flooding", "AMDE-PI"]
    dodge = dict(zip(meths, np.linspace(-1, 1, len(meths))))
    V = defaultdict(dict)
    for r in rows:
        V[(r["method"], r["cond"], int(r["n"]))][int(r["seed"])] = float(r["mae_SCI"])

    def d(m, cond, n):
        a, b = V.get((m, cond, n), {}), V.get(("AMDE", cond, n), {})
        ss = sorted(set(a) & set(b))
        x = [a[s] - b[s] for s in ss]
        return (st.mean(x), 1.96 * st.stdev(x) / len(x) ** 0.5) if len(x) > 2 else (np.nan, np.nan)

    ns = [6, 12, 24, 48]
    cs = [1.0, 0.7, 0.5, 0.3, 0.2, 0.1]
    for m in meths:
        kw = dict(color=COLOR[m], marker=MARK[m], ms=3.2, lw=0.8, capsize=1.2, elinewidth=0.5, capthick=0.5, mew=0, label=LABEL.get(m, m), zorder=2)
        v = [d(m, "E1", n) for n in ns]
        a1.errorbar([n * 2 ** (0.035 * dodge[m]) for n in ns], [x[0] for x in v], yerr=[x[1] for x in v], **kw)
        v = [d(m, "E1" if cc == 1.0 else f"E2c{cc:g}", 12) for cc in cs]
        a2.errorbar([cc + 0.008 * dodge[m] for cc in cs], [x[0] for x in v], yerr=[x[1] for x in v], **kw)
    a1.set_xscale("log", base=2)
    a1.set_xticks(ns)
    a1.set_xticklabels([str(n) for n in ns])
    a1.set_xlabel("Swarm size $N$ (scenario E1)")
    a2.set_xticks(cs)
    a2.set_xticklabels([f"{c:g}" for c in cs])
    a2.set_xlabel("Packet delivery scale $\\beta$ ($N=12$)")
    a2.invert_xaxis()
    for a, t in ((a1, "a"), (a2, "b")):
        a.axhline(0, color=INK2, lw=0.5, ls="--", zorder=1)
        a.set_ylabel("Index MAE difference to AMDE")
        panel(a, t, dx=-0.13)
    h, l = a1.get_legend_handles_labels()
    fig.tight_layout(rect=(0, 0, 1, 0.9), w_pad=2.0)
    fig.legend(h, l, loc="lower center", ncol=5, bbox_to_anchor=(0.5, 0.9))
    save(fig, out)

def reliability(d, calp, out):
    from est_experiments import load_nodes, load_runs

    c = json.load(open(calp))
    runs = load_runs(d)
    sz, stride = set(c["n"]) if c.get("n") else None, c.get("stride", 1)
    X, E, _, _ = load_nodes(runs, set(c["test"]), 30, sz, stride)
    Xc, Ec, _, _ = load_nodes(runs, set(c["cal"]), 30, sz, stride)
    nature_style()
    fig, ax = plt.subplots(figsize=(W1, 76 * MM))
    lv = np.linspace(0.5, 0.98, 13)
    ccol = ["#257de0", "#f47230", "#00b894", "#f2a600", "#ee7fac", INK]
    cmk = ["o", "s", "D", "^", "v", "o"]
    ax.plot([0.5, 1], [0.5, 1], color=INK2, ls=(0, (3, 2)), lw=0.5, zorder=1, label="Ideal")
    for m in range(6):
        t = np.array(c["theta"][m])
        sc = Ec[:, m] / np.exp(Xc @ t)
        stt = E[:, m] / np.exp(X @ t)
        ax.plot(lv, [np.mean(stt <= np.quantile(sc, l)) for l in lv], color=ccol[m], marker=cmk[m],
                ms=2.6 if m < 5 else 3, mew=0, lw=1.1 if m == 5 else 0.8, label=COMP[m], zorder=3 if m == 5 else 2)
    ax.set_xlim(0.48, 1.0)
    ax.set_ylim(0.4, 1.0)
    ax.set_aspect("equal", adjustable="box")
    ax.set_xlabel("Nominal coverage $1-\\alpha$")
    ax.set_ylabel("Empirical coverage (test seeds)")
    h, l = ax.get_legend_handles_labels()
    ax.legend(h[1:] + h[:1], l[1:] + l[:1], loc="upper left", ncol=1)
    fig.tight_layout()
    save(fig, out)


def pareto(aggp, out):
    import statistics as st

    rows = list(csv.DictReader(open(aggp)))

    def get(m, n, key, cond="E1"):
        return [float(r[key]) for r in rows if r["method"] == m and r["cond"] == cond and int(r["n"]) == n]

    nature_style()
    fig, axes = plt.subplots(1, 3, figsize=(W2, 60 * MM))
    ns = [6, 12, 24, 48]
    meths = ["Legacy", "FODAC", "PushSum", "AMDE", "AMDE-PI", "Central", "Flooding"]
    state = {"Central", "Flooding"}

    def sty(m, **kw):
        d = dict(color=COLOR[m], marker=MARK[m], ms=3.4, lw=1.1 if m.startswith("AMDE") else 0.8, label=LABEL.get(m, m),
                 zorder=3 if m.startswith("AMDE") else 2)
        if m in state:
            d.update(mfc="white", mew=0.8)
        else:
            d.update(mew=0)
        d.update(kw)
        return d

    a = axes[0]
    for m in meths:
        if m == "PushSum":  # 与 FODAC 的字节完全相同，不重复画
            continue
        a.plot(ns, [st.mean(get(m, n, "bytes")) for n in ns], **sty(m))
    a.set_xscale("log", base=2)
    a.set_yscale("log")
    a.set_xticks(ns)
    a.set_xticklabels([str(n) for n in ns])
    a.set_xlabel("Swarm size $N$ (E1)")
    a.set_ylabel("Mean bytes per vehicle per round")
    panel(a, "a", dx=-0.2)

    for a, n, t in ((axes[1], 12, "b"), (axes[2], 48, "c")):
        for pre, m0 in (("AMDE", "AMDE"), ("Flood", "Flooding")):
            bx = [st.mean(get(f"{pre}-B{b}", n, "bytes")) for b in (256, 512, 1024)]
            by = [st.mean(get(f"{pre}-B{b}", n, "mae_SCI")) for b in (256, 512, 1024)]
            a.plot(bx, by, color=COLOR[m0], ls=(0, (2, 1.5)), lw=0.6, marker="x", ms=3, mew=0.7, zorder=1,
                   label="AMDE, byte-capped" if pre == "AMDE" else "Flooding, byte-capped")
        for m in meths:
            if m == "Legacy":
                continue
            x, y = st.mean(get(m, n, "bytes")), get(m, n, "mae_SCI")
            ci = 1.96 * st.stdev(y) / len(y) ** 0.5
            a.errorbar([x], [st.mean(y)], yerr=[ci], capsize=1.2, elinewidth=0.5, capthick=0.5, **sty(m))
        from matplotlib.ticker import FixedLocator, NullFormatter, NullLocator
        a.set_xscale("log")
        tk = [200, 250, 300, 400] if n == 12 else [300, 500, 1000, 2000]
        a.xaxis.set_major_locator(FixedLocator(tk))
        a.xaxis.set_minor_locator(NullLocator())
        a.xaxis.set_minor_formatter(NullFormatter())
        a.set_xticklabels([str(v) for v in tk])
        a.set_xlabel("Mean bytes per vehicle per round")
        a.set_ylabel("SCI mean absolute error")
        a.set_title(f"E1, $N={n}$", loc="left", fontweight="normal")
        panel(a, t, dx=-0.2)
    h, l = axes[2].get_legend_handles_labels()
    h0, l0 = axes[0].get_legend_handles_labels()
    hl = dict(zip(l, h))
    for hh, ll in zip(h0, l0):
        hl.setdefault(ll, hh)
    order = ["Legacy", "FODAC", "PushSum", "AMDE", "AMDE-PI", "Central", "Flooding", "AMDE, byte-capped", "Flooding, byte-capped"]
    fig.tight_layout(rect=(0, 0, 1, 0.86), w_pad=1.6)
    fig.legend([hl[k] for k in order if k in hl], [k for k in order if k in hl], loc="lower center", ncol=5,
               bbox_to_anchor=(0.5, 0.86))
    save(fig, out)


if __name__ == "__main__":
    cmd = sys.argv[1]
    if cmd == "ts":
        timeseries(*sys.argv[2:6])
    elif cmd == "summary":
        summary(*sys.argv[2:4])
    elif cmd == "diff":
        diffplot(*sys.argv[2:4])
    elif cmd == "reliability":
        reliability(*sys.argv[2:5])
    elif cmd == "pareto":
        pareto(*sys.argv[2:4])
    else:
        sys.exit(__doc__)
