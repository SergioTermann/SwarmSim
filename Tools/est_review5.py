#!/usr/bin/env python3
"""
第四轮（审稿 Major 4）：不需要目标规模标签的跨规模保形区间。

机上已知编队规模 N（名册起飞前给定），把 log2 N 加入尺度模型特征；用留一规模法评估：
在其余规模上拟合尺度模型（种子 1–8）、计算分位数（种子 9–14），在目标规模的测试种子 15–20 上评估。
分位数的三种取法：pooled（合并校准分数）、max（各规模分位数取最大）、extrap（各规模分位数对 log2 N 线性外推）。
对照：N=12 单规模校准直接迁移（正文现有做法）、目标规模用标签重新校准（oracle）。
只用 E1、E6（四个规模都有），独立丢包。

用法：python3 -I Tools/est_review5.py <sweep_dir> <out_dir>
"""
import gzip
import json
import math
import os
import sys
from multiprocessing import Pool

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from est_experiments import load_runs, exists  # noqa: E402

COMP = ["motion", "space", "safety", "topology", "task", "SCI"]
SIZES = [6, 12, 24, 48]
TRAIN, CAL, TEST = set(range(1, 9)), set(range(9, 15)), set(range(15, 21))
ALPHA = 0.1
T0 = 30.0
STRIDE = 2
RIDGE = 1.0


def load_one(meta):
    fp = meta["nodes"]
    if not os.path.exists(fp):
        fp += ".gz"
    with gzip.open(fp, "rt") if fp.endswith(".gz") else open(fp) as fh:
        A = np.loadtxt(fh, delimiter=",", skiprows=1, dtype=np.float64)
    t = A[:, 0]
    k = (t >= T0) & (t <= meta["dur"]) & (np.round(t * 2).astype(int) % STRIDE == 0)
    A = A[k]
    truth, est, feat = A[:, 2:8], A[:, 8:14], A[:, 26:32]
    return dict(n=meta["n"], seed=meta["seed"], tag=meta["tag"], err=np.abs(est - truth), est=est, truth=truth, f=feat)


def design(D, with_n):
    X = [np.ones((len(D["f"]), 1)), D["f"]]
    if with_n:
        X.append(np.full((len(D["f"]), 1), math.log2(D["n"])))
    return np.hstack(X)


def stack(parts, with_n):
    X = np.vstack([design(p, with_n) for p in parts])
    E = np.vstack([p["err"] for p in parts])
    P = np.vstack([p["est"] for p in parts])
    return X, E, P, np.vstack([p["truth"] for p in parts])


def fit_theta(X, E):
    th = []
    for m in range(6):
        y = np.log(E[:, m] + 1e-3)
        lam = np.eye(X.shape[1]) * RIDGE
        lam[0, 0] = 0
        t = np.linalg.solve(X.T @ X + lam, X.T @ y)
        t[0] += 0.58
        th.append(t)
    return th


def gsci(phi, eps=1e-4):
    return np.clip(np.exp((np.log(np.maximum(phi, eps)) * 0.2).sum(-1)), 0, 1)


def evaluate_bonf(th, q, X, E, P, T):
    """分量区间各取 1−α/5 分位数；指数区间由分量区间的端点按几何均值合成（单调），覆盖率有并集界保证"""
    lo, hi, cov, wid = [], [], [], []
    for m in range(5):
        half = np.exp(X @ th[m]) * q[m]
        lo.append(np.maximum(P[:, m] - half, 0)); hi.append(np.minimum(P[:, m] + half, 1))
        cov.append(float(np.mean(E[:, m] <= half))); wid.append(float(np.mean(hi[-1] - lo[-1])))
    L, H = gsci(np.stack(lo, -1)), gsci(np.stack(hi, -1))
    cov.append(float(np.mean((T[:, 5] >= L - 1e-6) & (T[:, 5] <= H + 1e-6)))); wid.append(float(np.mean(H - L)))
    return cov, wid


def qtile(s, alpha=ALPHA):
    k = min(len(s), int(math.ceil((len(s) + 1) * (1 - alpha))))
    return float(np.sort(s)[k - 1])


def evaluate(th, q, X, E, P):
    cov, wid = [], []
    for m in range(6):
        half = np.exp(X @ th[m]) * q[m]
        cov.append(float(np.mean(E[:, m] <= half)))
        wid.append(float(np.mean(np.minimum(P[:, m] + half, 1) - np.maximum(P[:, m] - half, 0))))
    return cov, wid


def main():
    d, out = sys.argv[1], sys.argv[2]
    os.makedirs(out, exist_ok=True)
    runs = [m for m in load_runs(d) if m["cond"] in ("E1", "E6") and m["n"] in SIZES and exists(m["nodes"])]
    print(len(runs), "episodes", flush=True)
    with Pool(max(2, os.cpu_count() - 2)) as pool:
        R = pool.map(load_one, runs, chunksize=1)
    by = lambda sizes, seeds: [r for r in R if r["n"] in sizes and r["seed"] in seeds]

    res = {}
    lines = ["# 第四轮：不需要目标规模标签的跨规模保形区间（留一规模法）", "",
             f"数据：{d} 中 E1、E6，N ∈ {{6, 12, 24, 48}}，每规模 40 个回合；训练种子 1–8、校准 9–14、测试 15–20；每 2 轮取 1 轮；名义覆盖 0.90。", "",
             "方案：", "- N12-only：只用 N=12 拟合与校准、直接迁移（正文现有做法，特征不含 N）",
             "- pooled / max / extrap：在其余三个规模上拟合尺度模型（特征含 log2 N），分位数分别为合并、各规模取最大、对 log2 N 线性外推",
             "- oracle：在目标规模上用标签拟合与校准（上界，部署中不可用）", ""]
    for tgt in SIZES:
        src = [s for s in SIZES if s != tgt]
        Xte, Ete, Pte, Tte = stack(by([tgt], TEST), True)
        Xte0 = Xte[:, :-1]
        rows = {}
        # N12-only 直接迁移
        if tgt != 12:
            X0, E0, _, _ = stack(by([12], TRAIN), False)
            th0 = fit_theta(X0, E0)
            Xc, Ec, _, _ = stack(by([12], CAL), False)
            q0 = [qtile(Ec[:, m] / np.exp(Xc @ th0[m])) for m in range(6)]
            rows["N12-only"] = evaluate(th0, q0, Xte0, Ete, Pte)
        # 跨规模：尺度模型含 log2 N
        Xs, Es, _, _ = stack(by(src, TRAIN), True)
        th = fit_theta(Xs, Es)
        qs = {}
        for s in src:
            Xc, Ec, _, _ = stack(by([s], CAL), True)
            qs[s] = [Ec[:, m] / np.exp(Xc @ th[m]) for m in range(6)]
        q_pool = [qtile(np.concatenate([qs[s][m] for s in src])) for m in range(6)]
        q_max = [max(qtile(qs[s][m]) for s in src) for m in range(6)]
        q_ext = []
        for m in range(6):
            xs = np.array([math.log2(s) for s in src])
            ys = np.array([math.log(qtile(qs[s][m])) for s in src])
            b, a = np.polyfit(xs, ys, 1)
            q_ext.append(float(math.exp(a + b * math.log2(tgt))))
        # 尺度模型不含 N、分位数取各规模最大
        Xn, En, _, _ = stack(by(src, TRAIN), False)
        thn = fit_theta(Xn, En)
        qn = {}
        for s_ in src:
            Xc, Ec, _, _ = stack(by([s_], CAL), False)
            qn[s_] = [Ec[:, m] / np.exp(Xc @ thn[m]) for m in range(6)]
        rows["noN-max"] = evaluate(thn, [max(qtile(qn[s_][m]) for s_ in src) for m in range(6)], Xte0, Ete, Pte)
        # Bonferroni 合成：分量 1−α/5，取各规模最大；指数区间由分量区间合成
        qb = [max(qtile(qs[s_][m], ALPHA / 5) for s_ in src) for m in range(5)]
        rows["bonf-max"] = evaluate_bonf(th, qb, Xte, Ete, Pte, Tte)
        rows["pooled"] = evaluate(th, q_pool, Xte, Ete, Pte)
        rows["max"] = evaluate(th, q_max, Xte, Ete, Pte)
        rows["extrap"] = evaluate(th, q_ext, Xte, Ete, Pte)
        # oracle：目标规模上用标签
        Xo, Eo, _, _ = stack(by([tgt], TRAIN), True)
        tho = fit_theta(Xo, Eo)
        Xc, Ec, _, _ = stack(by([tgt], CAL), True)
        qo = [qtile(Ec[:, m] / np.exp(Xc @ tho[m])) for m in range(6)]
        rows["oracle"] = evaluate(tho, qo, Xte, Ete, Pte)
        qob = [qtile(Ec[:, m] / np.exp(Xc @ tho[m]), ALPHA / 5) for m in range(5)]
        rows["oracle-bonf"] = evaluate_bonf(tho, qob, Xte, Ete, Pte, Tte)
        res[str(tgt)] = {k: dict(cover=v[0], width=v[1]) for k, v in rows.items()}
        res[str(tgt)]["n_test"] = int(len(Xte))
        lines += [f"## 目标 N={tgt}（测试样本 {len(Xte)}；源规模 {src}）", "",
                  "| 方案 | " + " | ".join(COMP) + " |", "|" + "---|" * 7]
        for k, (c, w) in rows.items():
            lines.append(f"| {k} | " + " | ".join(f"{c[m]:.3f} / {w[m]:.3f}" for m in range(6)) + " |")
        lines.append("")
    lines.append("表中为覆盖率 / 平均宽度（与 [0,1] 求交后）。")
    open(os.path.join(out, "review5_conformal.md"), "w").write("\n".join(lines) + "\n")
    json.dump(res, open(os.path.join(out, "review5_conformal.json"), "w"), indent=1)
    print("\n".join(lines))


if __name__ == "__main__":
    main()
