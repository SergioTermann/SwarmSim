#!/usr/bin/env python3
"""
论文插图。

  时序图（用校准后的尺度模型离线重算 AMDE 区间）：
    python3 Tools/est_paper_figs.py ts <runs_dir> <calibration.json> <tag> <out.pdf>
  误差-规模 / 误差-送达率双栏图（由 aggregate.csv）：
    python3 Tools/est_paper_figs.py summary <aggregate.csv> <out.pdf>
  覆盖率校准图（校准集分位数 → 测试集经验覆盖率）：
    python3 Tools/est_paper_figs.py reliability <runs_dir> <calibration.json> <out.pdf>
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

COMP = ["Motion", "Space", "Safety", "Topology", "Task", "SCI"]
METHODS = [("Legacy", "#3b6fb6"), ("FODAC", "#f08a24"), ("Flooding", "#c93b33"), ("AMDE", "#7b4fb0")]


def timeseries(d, calp, tag, out):
    cal = json.load(open(calp))
    th, q = np.array(cal["theta"]), np.array(cal["q"])
    meta = json.load(open(os.path.join(d, tag + "_meta.json")))
    by = defaultdict(list)
    for r in csv.DictReader(open(os.path.join(d, tag + "_summary.csv"))):
        if int(r["n"]) > 0 and float(r["t"]) <= meta["dur"]:
            by[r["method"]].append(r)
    nd = defaultdict(list)
    for r in csv.DictReader(open(os.path.join(d, tag + "_nodes.csv"))):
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

    plt.rcParams.update({"font.size": 8, "font.family": "serif"})
    fig, axes = plt.subplots(2, 3, figsize=(7.16, 3.9), sharex=True)
    ref = by["AMDE"]
    tt = [float(r["t"]) for r in ref]
    for k, ax in enumerate(axes.flat):
        ax.fill_between(ts, lo[k], hi[k], color="#7b4fb0", alpha=0.16, lw=0, label="AMDE 90% interval (mean)")
        ax.plot(tt, [float(r[f"truth{k}"]) for r in ref], "k", lw=1.4, label="Ground truth")
        for m, c in METHODS:
            rs = by[m]
            ax.plot([float(r["t"]) for r in rs], [float(r[f"truth{k}"]) + float(r[f"bias{k}"]) for r in rs], color=c, lw=0.8, label=m)
        for e in meta["events"]:
            ax.axvline(e["t"], color="0.4", ls="--", lw=0.7)
        ax.set_title(COMP[k], fontsize=8.5)
        ax.set_ylim(-0.02, 1.02)
        ax.grid(alpha=0.25, lw=0.4)
    for ax in axes[1]:
        ax.set_xlabel("Simulation time (s)")
    for ax in axes[:, 0]:
        ax.set_ylabel("Value")
    h, l = axes[0, 0].get_legend_handles_labels()
    fig.legend(h, l, loc="lower center", ncol=6, fontsize=7, frameon=False, bbox_to_anchor=(0.5, -0.01))
    fig.tight_layout(rect=(0, 0.05, 1, 1))
    os.makedirs(os.path.dirname(out) or ".", exist_ok=True)
    fig.savefig(out, bbox_inches="tight")
    print("->", out)


def summary(aggp, out):
    import statistics as st

    rows = list(csv.DictReader(open(aggp)))
    plt.rcParams.update({"font.size": 8, "font.family": "serif"})
    fig, (a1, a2) = plt.subplots(1, 2, figsize=(7.16, 2.5))
    meths = [("Legacy", "#3b6fb6", "o"), ("Central", "#6a9f3a", "v"), ("FODAC", "#f08a24", "s"),
             ("PushSum", "#2a9d8f", "^"), ("Flooding", "#c93b33", "D"), ("AMDE", "#7b4fb0", "*")]

    def ci(xs):
        return 1.96 * st.stdev(xs) / len(xs) ** 0.5

    for m, c, mk in meths:
        ns = [6, 12, 24, 48]
        v = [[float(r["mae_SCI"]) for r in rows if r["method"] == m and r["cond"] == "E1" and int(r["n"]) == n] for n in ns]
        a1.errorbar(ns, [st.mean(x) for x in v], yerr=[ci(x) for x in v], color=c, marker=mk, ms=4, lw=1, capsize=2, label=m)
        cs = [1.0, 0.7, 0.5, 0.3, 0.2, 0.1]
        v = [[float(r["mae_SCI"]) for r in rows if r["method"] == m and int(r["n"]) == 12 and
              (r["cond"] == "E1" if cc == 1.0 else r["cond"] == f"E2c{cc:g}")] for cc in cs]
        a2.errorbar(cs, [st.mean(x) for x in v], yerr=[ci(x) for x in v], color=c, marker=mk, ms=4, lw=1, capsize=2, label=m)
    a1.set_xscale("log", base=2)
    a1.set_xticks([6, 12, 24, 48])
    a1.set_xticklabels(["6", "12", "24", "48"])
    a1.set_xlabel("Swarm size $N$ (scenario E1)")
    a2.set_xlabel("Packet delivery scale $\\beta$ ($N=12$)")
    a2.invert_xaxis()
    for a, t in ((a1, "(a)"), (a2, "(b)")):
        a.set_ylabel("SCI MAE")
        a.grid(alpha=0.25, lw=0.4)
        a.set_title(t, fontsize=8.5)
    a1.legend(fontsize=6.5, ncol=2, frameon=False)
    fig.tight_layout()
    fig.savefig(out, bbox_inches="tight")
    print("->", out)


def reliability(d, calp, out):
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    from est_experiments import load_nodes, load_runs

    c = json.load(open(calp))
    runs = load_runs(d)
    sz, stride = set(c["n"]) if c.get("n") else None, c.get("stride", 1)
    X, E, _, _ = load_nodes(runs, set(c["test"]), 30, sz, stride)
    Xc, Ec, _, _ = load_nodes(runs, set(c["cal"]), 30, sz, stride)
    plt.rcParams.update({"font.size": 8, "font.family": "serif"})
    fig, ax = plt.subplots(figsize=(3.4, 3.0))
    lv = np.linspace(0.5, 0.98, 13)
    for m in range(6):
        t = np.array(c["theta"][m])
        sc = Ec[:, m] / np.exp(Xc @ t)
        stt = E[:, m] / np.exp(X @ t)
        ax.plot(lv, [np.mean(stt <= np.quantile(sc, l)) for l in lv], marker=".", ms=4, lw=1, label=COMP[m])
    ax.plot([0.5, 1], [0.5, 1], "k--", lw=0.7)
    ax.set_xlabel("Nominal coverage $1-\\alpha$")
    ax.set_ylabel("Empirical coverage (test seeds)")
    ax.grid(alpha=0.25, lw=0.4)
    ax.legend(fontsize=7, frameon=False)
    fig.tight_layout()
    fig.savefig(out, bbox_inches="tight")
    print("->", out)


if __name__ == "__main__":
    cmd = sys.argv[1]
    if cmd == "ts":
        timeseries(*sys.argv[2:6])
    elif cmd == "summary":
        summary(*sys.argv[2:4])
    elif cmd == "reliability":
        reliability(*sys.argv[2:5])
    else:
        sys.exit(__doc__)
