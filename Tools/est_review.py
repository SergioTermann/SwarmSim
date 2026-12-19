#!/usr/bin/env python3
"""
审稿意见补充实验的分析（对应 docs/paper 模拟审稿的 Major 1–8）。

前提：先用 est_experiments.py report 生成 <runs>/aggregate.csv。
用法：
  python3 Tools/est_review.py <runs_dir> <out_dir>
输出：<out_dir>/review_experiments.md（全部表格）、review_summary.json、fig_pareto.png
"""
import csv
import json
import math
import os
import sys
from collections import defaultdict

import numpy as np
from scipy.stats import wilcoxon

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from est_experiments import load_runs, opn  # noqa: E402

COMP = ["motion", "space", "safety", "topology", "task", "SCI"]
COMP5 = COMP[:5]
BASE = ["Legacy", "Central", "FODAC", "PushSum", "Flooding", "AMDE"]
N12 = ["E1", "E2c0.7", "E2c0.5", "E2c0.3", "E2c0.2", "E2c0.1", "E3", "E4", "E5", "E6"]
LABEL = {"E1": "E1 Nominal", "E2c0.7": "E2 β=0.7", "E2c0.5": "E2 β=0.5", "E2c0.3": "E2 β=0.3", "E2c0.2": "E2 β=0.2",
         "E2c0.1": "E2 β=0.1", "E3": "E3 Churn", "E4": "E4 Comm. fault", "E5": "E5 Airflow", "E6": "E6 Compound",
         "E1g": "E1 + GE bursts", "E6g": "E6 + GE bursts"}
REF = "AMDE"
rng = np.random.default_rng(0)
OUT = []


def emit(s=""):
    OUT.append(s)


# ---------------------------------------------------------------------------
# 数据与统计工具
# ---------------------------------------------------------------------------
def load_agg(d):
    rows = list(csv.DictReader(open(os.path.join(d, "aggregate.csv"))))
    for r in rows:
        r["n"] = int(r["n"])
        r["seed"] = int(r["seed"])
        for k, v in list(r.items()):
            if k not in ("run", "cond", "method", "n", "seed"):
                try:
                    r[k] = float(v)
                except (TypeError, ValueError):
                    r[k] = float("nan")
        r["comp_mae"] = float(np.mean([r[f"mae_{c}"] for c in COMP5]))
    return rows


class Agg:
    def __init__(self, rows):
        self.v = defaultdict(dict)  # (cond, n, method) -> {seed: row}
        for r in rows:
            self.v[(r["cond"], r["n"], r["method"])][r["seed"]] = r

    def get(self, cond, n, m, key, seeds=None):
        d = self.v.get((cond, n, m), {})
        return {s: r[key] for s, r in d.items() if (seeds is None or s in seeds) and r[key] == r[key]}

    def mean(self, cond, n, m, key, seeds=None):
        x = list(self.get(cond, n, m, key, seeds).values())
        return float(np.mean(x)) if x else float("nan")

    def ci(self, cond, n, m, key):
        x = list(self.get(cond, n, m, key).values())
        return 1.96 * float(np.std(x, ddof=1)) / math.sqrt(len(x)) if len(x) > 1 else float("nan")

    def paired(self, cond, n, m, key, ref=REF, seeds=None):
        a, b = self.get(cond, n, m, key, seeds), self.get(cond, n, ref, key, seeds)
        ss = sorted(set(a) & set(b))
        return np.array([a[s] for s in ss]), np.array([b[s] for s in ss])


def wil(x, y):
    if len(x) < 5 or np.allclose(x, y):
        return 1.0
    return float(wilcoxon(x, y).pvalue)


def holm(ps):
    """Holm 逐步校正；输入 p 值列表，返回校正后 p 值（同序）"""
    idx = np.argsort(ps)
    m = len(ps)
    adj = np.empty(m)
    run = 0.0
    for k, i in enumerate(idx):
        run = max(run, min(1.0, (m - k) * ps[i]))
        adj[i] = run
    return adj


def boot_ci(d, B=4000):
    if len(d) < 2:
        return float("nan"), float("nan")
    bs = rng.choice(d, size=(B, len(d)), replace=True).mean(axis=1)
    return float(np.percentile(bs, 2.5)), float(np.percentile(bs, 97.5))


def sig_table(A, cells, methods, key="mae_SCI", title="", fmt="{:.3f}", show_ci=True):
    """cells：[(cond, n)]；对所有 (cell, method≠AMDE) 的配对检验做 Holm 校正，同时给出未校正标记数"""
    tests = []
    for c in cells:
        for m in methods:
            if m == REF:
                continue
            x, y = A.paired(c[0], c[1], m, key)
            if len(x):
                tests.append((c, m, wil(x, y), float(np.mean(x - y))))
    adj = holm([t[2] for t in tests]) if tests else []
    mark = {}
    raw_sig = hol_sig = 0
    for (c, m, p, dmean), pa in zip(tests, adj):
        raw_sig += p < 0.05
        hol_sig += pa < 0.05
        mark[(c, m)] = ("†" if dmean > 0 else "‡") if pa < 0.05 else ""
    emit(f"**{title}**（{key}；†/‡：Holm 校正后显著差于/优于 AMDE，α=0.05；检验 {len(tests)} 次，"
         f"未校正显著 {raw_sig} 个，校正后 {hol_sig} 个）")
    emit()
    emit("| 条件 | N | " + " | ".join(methods) + " |")
    emit("|---|---|" + "---|" * len(methods))
    for c in cells:
        vals = [A.mean(c[0], c[1], m, key) for m in methods]
        best = np.nanmin(vals) if np.any(np.isfinite(vals)) else None
        cells_s = []
        for m, v in zip(methods, vals):
            s = fmt.format(v) if v == v else "–"
            if show_ci and v == v:
                s += f"±{A.ci(c[0], c[1], m, key):.3f}"
            if best is not None and v == best:
                s = f"**{s}**"
            cells_s.append(s + mark.get((c, m), ""))
        emit(f"| {LABEL.get(c[0], c[0])} | {c[1]} | " + " | ".join(cells_s) + " |")
    emit()
    return tests, adj


# ---------------------------------------------------------------------------
# 各项分析
# ---------------------------------------------------------------------------
def sec_main(A, S):
    emit("## M7 / 主结果：Holm 校正与配对差值")
    emit()
    cells12 = [(c, 12) for c in N12]
    cells_sc = [(c, n) for c in ("E1", "E6") for n in (6, 24, 48)]
    t1, a1 = sig_table(A, cells12, BASE, title="表 R1a  N=12 指数 MAE（均值 ± 95% CI，20 个种子）")
    t2, a2 = sig_table(A, cells_sc, BASE, title="表 R1b  规模研究 指数 MAE")
    emit("**表 R1c  AMDE 与各基线的配对差值（基线 − AMDE；均值与 bootstrap 95% CI；正值表示 AMDE 更好）**")
    emit()
    emit("| 条件 | N | " + " | ".join(m for m in BASE if m != REF) + " |")
    emit("|---|---|" + "---|" * (len(BASE) - 1))
    S["paired"] = {}
    for c in cells12 + cells_sc:
        cs = []
        for m in BASE:
            if m == REF:
                continue
            x, y = A.paired(c[0], c[1], m, "mae_SCI")
            d = x - y
            lo, hi = boot_ci(d)
            cs.append(f"{d.mean():+.4f} [{lo:+.4f}, {hi:+.4f}]")
            S["paired"][f"{c[0]}|{c[1]}|{m}"] = [float(d.mean()), lo, hi]
        emit(f"| {LABEL.get(c[0], c[0])} | {c[1]} | " + " | ".join(cs) + " |")
    emit()
    sig_table(A, cells12 + cells_sc, BASE, key="comp_mae",
              title="表 R1d  分量平均 MAE（五个分量 MAE 的算术平均，不受分量偏差抵消影响）")


def sec_components(A, S):
    emit("## M2 / M3：各规模的分量误差与偏差")
    emit()
    S["components"] = {}
    for cond in ("E1", "E6"):
        for n in (6, 12, 24, 48):
            emit(f"**表 R2  {LABEL[cond]}，N={n}：分量 MAE（括号内为偏差）**")
            emit()
            emit("| 方法 | " + " | ".join(COMP) + " | 分量平均 |")
            emit("|---|" + "---|" * 7)
            for m in BASE + ["AMDE-PI"]:
                cs = [f"{A.mean(cond, n, m, f'mae_{c}'):.3f} ({A.mean(cond, n, m, f'bias_{c}'):+.3f})" for c in COMP]
                emit(f"| {m} | " + " | ".join(cs) + f" | {A.mean(cond, n, m, 'comp_mae'):.3f} |")
                S["components"][f"{cond}|{n}|{m}"] = {c: [A.mean(cond, n, m, f"mae_{c}"), A.mean(cond, n, m, f"bias_{c}")] for c in COMP}
            emit()
    emit("**表 R3  E1 中各方法的分量偏差随规模的变化（Legacy 的指数偏差来源）**")
    emit()
    emit("| 方法 | N | " + " | ".join(COMP) + " |")
    emit("|---|---|" + "---|" * 6)
    for m in ("Legacy", "AMDE-ML", "FODAC", "AMDE", "Flooding"):
        for n in (6, 12, 24, 48):
            emit(f"| {m} | {n} | " + " | ".join(f"{A.mean('E1', n, m, f'bias_{c}'):+.3f}" for c in COMP) + " |")
    emit()


def sec_bytes(A, S, out):
    emit("## M1：通信开销（每轮每机广播载荷字节）与误差–带宽权衡")
    emit()
    emit("字节按 16 位量化的状态字段与 32 位浮点的 running sum 计算，包头 4 B；规则见本文件末尾。")
    emit()
    meths = ["Legacy", "Central", "FODAC", "PushSum", "Flooding", "AMDE", "AMDE-PI",
             "AMDE-B256", "AMDE-B512", "AMDE-B1024", "Flood-B256", "Flood-B512", "Flood-B1024"]
    S["bytes"] = {}
    for cond in ("E1", "E6"):
        emit(f"**表 R4  {LABEL[cond]}：平均字节 / 最大字节 / 指数 MAE / 分量平均 MAE**")
        emit()
        emit("| 方法 | " + " | ".join(f"N={n}" for n in (6, 12, 24, 48)) + " |")
        emit("|---|" + "---|" * 4)
        for m in meths:
            cs = []
            for n in (6, 12, 24, 48):
                b = A.mean(cond, n, m, "bytes")
                if b != b:
                    cs.append("–")
                    continue
                mb = A.mean(cond, n, m, "maxbytes")
                e = A.mean(cond, n, m, "mae_SCI")
                ce = A.mean(cond, n, m, "comp_mae")
                cs.append(f"{b:.0f} / {mb:.0f} B · {e:.3f} · {ce:.3f}")
                S["bytes"][f"{cond}|{n}|{m}"] = dict(bytes=b, maxbytes=mb, mae=e, comp=ce)
            emit(f"| {m} | " + " | ".join(cs) + " |")
        emit()
    # 相同预算下 AMDE-B 与 Flood-B 的配对比较
    emit("**表 R5  相同字节预算下 AMDE-B 与截断泛洪 Flood-B 的指数 MAE（配对差值 Flood-B − AMDE-B，bootstrap 95% CI；Wilcoxon p，Holm 校正）**")
    emit()
    rows, ps = [], []
    for cond in ("E1", "E6"):
        for n in (12, 24, 48):
            for B in (256, 512, 1024):
                x, y = A.paired(cond, n, f"Flood-B{B}", "mae_SCI", ref=f"AMDE-B{B}")
                if not len(x):
                    continue
                d = x - y
                lo, hi = boot_ci(d)
                rows.append((cond, n, B, A.mean(cond, n, f"AMDE-B{B}", "mae_SCI"), A.mean(cond, n, f"Flood-B{B}", "mae_SCI"),
                             A.mean(cond, n, f"AMDE-B{B}", "bytes"), A.mean(cond, n, f"Flood-B{B}", "bytes"), d.mean(), lo, hi))
                ps.append(wil(x, y))
    adj = holm(ps) if ps else []
    emit("| 条件 | N | 预算 | AMDE-B MAE | Flood-B MAE | AMDE-B 实际字节 | Flood-B 实际字节 | 差值 [95% CI] | Holm p |")
    emit("|---|---|---|---|---|---|---|---|---|")
    for r, pa in zip(rows, adj):
        emit(f"| {LABEL[r[0]]} | {r[1]} | {r[2]} | {r[3]:.3f} | {r[4]:.3f} | {r[5]:.0f} | {r[6]:.0f} | "
             f"{r[7]:+.4f} [{r[8]:+.4f}, {r[9]:+.4f}] | {pa:.3g} |")
    emit()
    # Pareto 图（检查用）
    import matplotlib

    matplotlib.use("Agg")
    import matplotlib.pyplot as plt

    fig, axes = plt.subplots(2, 3, figsize=(12, 7))
    for i, key in enumerate(("mae_SCI", "comp_mae")):
        for j, n in enumerate((12, 24, 48)):
            ax = axes[i, j]
            for m in meths:
                b, e = A.mean("E6", n, m, "bytes"), A.mean("E6", n, m, key)
                if b == b:
                    ax.scatter(b, e, s=18)
                    ax.annotate(m, (b, e), fontsize=6)
            ax.set_xscale("log")
            ax.set_title(f"E6 N={n} {key}")
            ax.set_xlabel("mean bytes / packet")
    fig.tight_layout()
    fig.savefig(os.path.join(out, "fig_pareto.png"), dpi=130)


def sec_ablation(A, S):
    emit("## M4：基线隔离、TTL 拆分与幂迭代 λ2 基线")
    emit()
    cells = [(c, 12) for c in N12] + [("E1", n) for n in (6, 24, 48)] + [("E6", n) for n in (24, 48)]
    sig_table(A, cells, ["FODAC", "FODAC+P", "PushSum", "PushSum+P", "AMDE"],
              title="表 R6  加上代理注入后的 FODAC / PushSum（与 AMDE 只差加性层）", show_ci=False)
    sig_table(A, cells, ["AMDE-noTTL", "AMDE-noTTLrec", "AMDE-noTTLrow", "AMDE"],
              title="表 R7  TTL 拆分：记录不过期 / 链路行不过期", show_ci=False)
    sig_table(A, cells, ["AMDE-ML", "AMDE-noRS", "AMDE-noLeak", "AMDE-fixedG", "AMDE+Impute", "AMDE-noProxy", "AMDE-noFresh", "AMDE"],
              title="表 R8  原消融（重跑，Holm 校正）", show_ci=False)
    sig_table(A, cells, ["AMDE-PI", "AMDE"], key="mae_topology",
              title="表 R9a  拓扑分量 MAE：分布式幂迭代（AMDE-PI）与链路状态重建（AMDE）", show_ci=True)
    sig_table(A, cells, ["AMDE-PI", "AMDE"], title="表 R9b  指数 MAE：AMDE-PI 与 AMDE", show_ci=True)


SENS = ["AMDE", "AMDE-gmin0.01", "AMDE-gmin0.1", "AMDE-gmax0.15", "AMDE-gmax0.6", "AMDE-Tb3", "AMDE-Tb12", "AMDE-ttl2", "AMDE-ttl5"]


def sec_sensitivity(A, S):
    emit("## M2：超参数敏感性与独立选参")
    emit()
    tune, test = set(range(1, 6)), set(range(6, 21))
    emit("选参协议：只用种子 1–5（全部 10 个 N=12 条件）的指数 MAE 均值选择配置；种子 6–20 只用于报告。")
    emit()
    score = {m: np.mean([A.mean(c, 12, m, "mae_SCI", tune) for c in N12]) for m in SENS}
    pick = min(score, key=score.get)
    emit("| 配置 | 选参分（种子 1–5，N=12 均值） | 测试 N=12 均值 | E1 N=6 | E1 N=24 | E1 N=48 | E6 N=48 |")
    emit("|---|---|---|---|---|---|---|")
    S["sensitivity"] = {}
    for m in SENS:
        t12 = np.mean([A.mean(c, 12, m, "mae_SCI", test) for c in N12])
        o = [A.mean(c, n, m, "mae_SCI", test) for c, n in (("E1", 6), ("E1", 24), ("E1", 48), ("E6", 48))]
        S["sensitivity"][m] = dict(tune=score[m], test12=t12, e1_6=o[0], e1_24=o[1], e1_48=o[2], e6_48=o[3])
        star = " ←选中" if m == pick else ""
        emit(f"| {m}{star} | {score[m]:.4f} | {t12:.4f} | " + " | ".join(f"{v:.4f}" for v in o) + " |")
    emit()
    S["sensitivity_pick"] = pick
    # 选中配置与 Flooding 在测试种子上的配对比较
    emit(f"**表 R14  测试种子 6–20 上选中配置 {pick} 与 Flooding 的指数 MAE（Holm 校正）**")
    emit()
    cells = [(c, 12) for c in N12] + [(c, n) for c in ("E1", "E6") for n in (6, 24, 48)]
    ps, rows = [], []
    for c, n in cells:
        x, y = A.paired(c, n, "Flooding", "mae_SCI", ref=pick, seeds=test)
        ps.append(wil(x, y))
        rows.append((c, n, y.mean(), x.mean(), A.mean(c, n, "AMDE", "mae_SCI", test)))
    emit(f"| 条件 | N | {pick} | Flooding | AMDE（默认 k=3） | Holm p |")
    emit("|---|---|---|---|---|---|")
    S["pick_vs_flood"] = {}
    for r, pa in zip(rows, holm(ps)):
        S["pick_vs_flood"][f"{r[0]}|{r[1]}"] = [float(r[2]), float(r[3]), float(pa)]
        emit(f"| {LABEL[r[0]]} | {r[1]} | {r[2]:.4f} | {r[3]:.4f} | {r[4]:.4f} | {pa:.3g} |")
    emit()
    # N=48：最佳敏感性变体能否追上 Central / Flooding
    best48 = min(SENS, key=lambda m: A.mean("E1", 48, m, "mae_SCI", test))
    emit(f"E1 N=48 测试种子上最好的配置是 {best48}（{A.mean('E1', 48, best48, 'mae_SCI', test):.4f}），"
         f"Central {A.mean('E1', 48, 'Central', 'mae_SCI', test):.4f}，Flooding {A.mean('E1', 48, 'Flooding', 'mae_SCI', test):.4f}，"
         f"FODAC {A.mean('E1', 48, 'FODAC', 'mae_SCI', test):.4f}。")
    emit()


def sec_diam(A, S):
    emit("## M2：通信图结构与事件后恢复")
    emit()
    emit("| 条件 | N | 平均跳数直径 | 平均连通分量数 | AMDE 事件后 30 s 误差积分 | FODAC | Central | Flooding |")
    emit("|---|---|---|---|---|---|---|---|")
    S["graph"] = {}
    for cond in ("E1", "E6"):
        for n in (6, 12, 24, 48):
            dm, nc = A.mean(cond, n, "AMDE", "diam"), A.mean(cond, n, "AMDE", "ncomp")
            ev = [A.mean(cond, n, m, "event_int30") for m in ("AMDE", "FODAC", "Central", "Flooding")]
            S["graph"][f"{cond}|{n}"] = dict(diam=dm, ncomp=nc)
            emit(f"| {LABEL[cond]} | {n} | {dm:.2f} | {nc:.2f} | " + " | ".join("–" if v != v else f"{v:.2f}" for v in ev) + " |")
    emit()


def sec_ge(A, S):
    emit("## M8：Gilbert–Elliott 突发丢包")
    emit()
    emit("每条有向链路一个两状态马尔可夫链：好→坏 0.02/轮，坏→好 0.1/轮（平均突发 5 s，稳态坏状态占 1/6），坏状态送达概率 ×0.1。")
    emit()
    cells = [(c, n) for c in ("E1g", "E6g") for n in (12, 24)]
    sig_table(A, cells, BASE, title="表 R10  突发丢包下的指数 MAE")
    emit("| 条件 | N | " + " | ".join(BASE) + " |")
    emit("|---|---|" + "---|" * len(BASE))
    for c in ("E1", "E6"):
        for n in (12, 24):
            emit(f"| {LABEL[c]}（独立丢包，对照） | {n} | " + " | ".join(f"{A.mean(c, n, m, 'mae_SCI'):.3f}" for m in BASE) + " |")
    emit()


# ---------------------------------------------------------------------------
# M6：区间
# ---------------------------------------------------------------------------
def load_nodes_t(runs, seeds, n, t0=30.0, stride=2):
    T, X, E, P, Y, R = [], [], [], [], [], []
    for meta in runs:
        if meta["seed"] not in seeds or meta["n"] != n or meta.get("loss", 0):
            continue
        with opn(meta["nodes"]) as fh:
            for r in csv.DictReader(fh):
                t = float(r["t"])
                if t < t0 or t > meta["dur"] or int(round(t * 2)) % stride:
                    continue
                T.append(t)
                X.append([1.0] + [float(r[f"f{k}"]) for k in range(6)])
                P.append([float(r[f"est{k}"]) for k in range(6)])
                Y.append([float(r[f"truth{k}"]) for k in range(6)])
                R.append(meta["tag"])
    P, Y = np.array(P), np.array(Y)
    return np.array(T), np.array(X), P, Y, np.abs(P - Y), np.array(R)


def fit_theta(X, E, ridge=1.0):
    th = []
    for m in range(6):
        y = np.log(E[:, m] + 1e-3)
        lam = np.eye(X.shape[1]) * ridge
        lam[0, 0] = 0
        t = np.linalg.solve(X.T @ X + lam, X.T @ y)
        t[0] += 0.58
        th.append(t)
    return np.array(th)


def qhat(s, alpha):
    k = min(len(s), int(math.ceil((len(s) + 1) * (1 - alpha))))
    return float(np.sort(s)[k - 1])


def interval_stats(P, Y, half, alpha):
    lo, hi = np.clip(P - half, 0, 1), np.clip(P + half, 0, 1)
    cov = (Y >= lo - 1e-6) & (Y <= hi + 1e-6)
    w = hi - lo
    wink = w + (2 / alpha) * np.maximum(lo - Y, 0) + (2 / alpha) * np.maximum(Y - hi, 0)
    return cov, w, wink


def sec_uq(runs, S, alpha=0.1):
    emit("## M6：区间的覆盖率、宽度与 interval score")
    emit()
    tr, ca, te = set(range(1, 9)), set(range(9, 15)), set(range(15, 21))
    Ttr, Xtr, Ptr, Ytr, Etr, _ = load_nodes_t(runs, tr, 12)
    Tca, Xca, Pca, Yca, Eca, Rca = load_nodes_t(runs, ca, 12)
    Tte, Xte, Pte, Yte, Ete, Rte = load_nodes_t(runs, te, 12)
    th = fit_theta(Xtr, Etr)
    sig_ca, sig_te = np.exp(np.clip(Xca @ th.T, -12, 2)), np.exp(np.clip(Xte @ th.T, -12, 2))
    q = np.array([qhat(Eca[:, m] / sig_ca[:, m], alpha) for m in range(6)])
    q0 = np.array([qhat(Eca[:, m], alpha) for m in range(6)])
    # 每个校准回合只取一个样本：严格可交换，边际覆盖保证成立
    eps_ = np.unique(Rca)
    one = np.array([rng.choice(np.flatnonzero(Rca == r)) for r in eps_])
    q1 = np.array([qhat(Eca[one, m] / sig_ca[one, m], alpha) for m in range(6)])
    # Mondrian：按是否分裂（f0 = 1 − n̂_c/n̂ > 0）分组校准
    gca, gte = Xca[:, 1] > 1e-6, Xte[:, 1] > 1e-6
    qm = np.array([[qhat(Eca[g == gca][:, m] / sig_ca[g == gca][:, m], alpha) for m in range(6)] for g in (False, True)])
    qm0 = np.array([[qhat(Eca[g == gca][:, m], alpha) for m in range(6)] for g in (False, True)])
    S["uq"] = dict(n_train=len(Xtr), n_cal=len(Xca), n_test=len(Xte), cal_episodes=len(eps_))
    schemes = {
        "特征缩放（全部校准样本）": sig_te * q,
        "特征缩放（每回合 1 个样本，严格保证）": sig_te * q1,
        "常数宽度": np.tile(q0, (len(Xte), 1)),
        "Mondrian 常数宽度（按分裂）": np.where(gte[:, None], qm0[1], qm0[0]),
        "Mondrian 特征缩放（按分裂）": sig_te * np.where(gte[:, None], qm[1], qm[0]),
    }
    emit(f"训练种子 1–8，校准 9–14（{len(eps_)} 个回合），测试 15–20；N=12，每 2 轮取一轮；名义覆盖 {1 - alpha:.2f}。"
         f"测试样本 {len(Xte)} 个（机·轮）。")
    emit()
    emit("**表 R11  边际覆盖率 / 平均宽度 / interval score（Winkler，越小越好）**")
    emit()
    emit("| 方案 | " + " | ".join(COMP) + " |")
    emit("|---|" + "---|" * 6)
    S["uq"]["marginal"] = {}
    for name, half in schemes.items():
        cov, w, wk = interval_stats(Pte, Yte, half, alpha)
        S["uq"]["marginal"][name] = [[float(cov[:, m].mean()), float(w[:, m].mean()), float(wk[:, m].mean())] for m in range(6)]
        emit(f"| {name} | " + " | ".join(f"{cov[:, m].mean():.3f} / {w[:, m].mean():.3f} / {wk[:, m].mean():.3f}" for m in range(6)) + " |")
    emit()
    # 回合级覆盖率分布
    cov, w, wk = interval_stats(Pte, Yte, schemes["特征缩放（全部校准样本）"], alpha)
    emit("**表 R12  特征缩放区间的回合级覆盖率（测试集 60 个回合：均值、bootstrap 95% CI、最小值、低于 0.8 的回合数）**")
    emit()
    emit("| 分量 | 均值 | 95% CI | 最小 | <0.8 的回合 |")
    emit("|---|---|---|---|---|")
    S["uq"]["episode"] = {}
    for m in range(6):
        per = np.array([cov[Rte == r, m].mean() for r in np.unique(Rte)])
        lo, hi = boot_ci(per)
        S["uq"]["episode"][COMP[m]] = [float(per.mean()), lo, hi, float(per.min()), int((per < 0.8).sum())]
        emit(f"| {COMP[m]} | {per.mean():.3f} | [{lo:.3f}, {hi:.3f}] | {per.min():.3f} | {(per < 0.8).sum()} / {len(per)} |")
    emit()
    # 条件覆盖：事件前 / 事件后 30 s / 分裂中 / 未分裂
    ev = {meta["tag"]: [e["t"] for e in meta.get("events", [])] for meta in runs}
    first = np.array([min(ev.get(r, [1e9]) or [1e9]) for r in Rte])
    after30 = np.array([any(0 <= t - e <= 30 for e in ev.get(r, [])) for t, r in zip(Tte, Rte)])
    phases = {"事件前": Tte < first, "事件后 30 s 内": after30, "分裂中（f0>0）": gte, "未分裂": ~gte}
    emit("**表 R13  条件覆盖率 / 平均宽度（特征缩放 vs 常数宽度 vs Mondrian 特征缩放）**")
    emit()
    emit("| 时段 | 样本占比 | 方案 | " + " | ".join(COMP) + " |")
    emit("|---|---|---|" + "---|" * 6)
    S["uq"]["conditional"] = {}
    for pn, mask in phases.items():
        for sn in ("特征缩放（全部校准样本）", "常数宽度", "Mondrian 特征缩放（按分裂）"):
            c, w, _ = interval_stats(Pte[mask], Yte[mask], schemes[sn][mask], alpha)
            S["uq"]["conditional"][f"{pn}|{sn}"] = [[float(c[:, m].mean()), float(w[:, m].mean())] for m in range(6)]
            emit(f"| {pn} | {mask.mean():.2f} | {sn} | " + " | ".join(f"{c[:, m].mean():.3f} / {w[:, m].mean():.3f}" for m in range(6)) + " |")
    emit()


def main():
    d, out = sys.argv[1], sys.argv[2]
    os.makedirs(out, exist_ok=True)
    A = Agg(load_agg(d))
    runs = load_runs(d)
    S = {}
    emit("# 审稿意见补充实验结果")
    emit()
    emit(f"数据：{d}，{len(runs)} 个回合（各条件 20 个种子）。统计：双侧 Wilcoxon 符号秩检验（按种子配对），每张表内 Holm 校正。")
    emit()
    sec_main(A, S)
    sec_components(A, S)
    sec_bytes(A, S, out)
    sec_ablation(A, S)
    sec_sensitivity(A, S)
    sec_diam(A, S)
    sec_ge(A, S)
    sec_uq(runs, S)
    emit("## 字节计算规则")
    emit()
    emit("- 包头 4 B。Legacy：6 个 16 位指标 = 16 B。")
    emit("- 泛洪：每个状态表项 18 B（编号 1、位置 3×2、速度 3×2、最近邻距离 2、状态 1、时间戳 2）；Central 另加下行结果 14 B。")
    emit("- 统计量层：加性层 running sum 与本轮份额各 Q 个 32 位浮点（无 running sum 或 FODAC 只发 Q 个）；"
         "4 条 TTL 记录（值 4、编号 1、时间戳 2）与纪元 2 B；任务层 4 B + 每个已知任务点 3 B；每条代理认领 4 B；"
         "名册每项 6 B（编号 1、状态 1、两个时间戳各 2）；链路状态行 3 B + 每条边 2 B；幂迭代另加 x_i 4 B。")
    emit("- 字节预算变体：核心字段、本机名册项、本机邻接行必发，其余名册项与邻接行（泛洪为状态表项）按轮转顺序填满预算；"
         "核心字段本身超过预算时照发，按实际字节记录。")
    open(os.path.join(out, "review_experiments.md"), "w").write("\n".join(OUT) + "\n")
    json.dump(S, open(os.path.join(out, "review_summary.json"), "w"), indent=1, ensure_ascii=False)
    print("->", os.path.join(out, "review_experiments.md"))


if __name__ == "__main__":
    main()
