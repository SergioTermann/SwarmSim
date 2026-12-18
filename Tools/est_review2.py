#!/usr/bin/env python3
"""
第二轮模拟审稿的补充实验分析（Major 1–6）。

用法：
  python3 -I Tools/est_review2.py offline <sweep3_dir> <out_dir>   # M5 等价性检验、M6 保形区间的分布变化（只用 sweep3 日志）
  python3 -I Tools/est_review2.py sweep4  <sweep4_dir> <out_dir>   # M1 重建攻击、M2 字节与量化、M3 直径与决策层、M4 调参、M5 ε 与安全分量诊断
输出：<out_dir>/review2_<part>.md 与 review2_<part>.json
"""
import csv
import glob
import gzip
import json
import math
import os
import sys
from collections import defaultdict

import numpy as np
from scipy.stats import ttest_1samp, wilcoxon

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from est_experiments import load_runs, opn  # noqa: E402

COMP = ["motion", "space", "safety", "topology", "task", "SCI"]
COMP5 = COMP[:5]
N12 = ["E1", "E2c0.7", "E2c0.5", "E2c0.3", "E2c0.2", "E2c0.1", "E3", "E4", "E5", "E6"]
LABEL = {"E1": "E1", "E2c0.7": "E2 β=0.7", "E2c0.5": "E2 β=0.5", "E2c0.3": "E2 β=0.3", "E2c0.2": "E2 β=0.2",
         "E2c0.1": "E2 β=0.1", "E3": "E3", "E4": "E4", "E5": "E5", "E6": "E6", "E1g": "E1+GE", "E6g": "E6+GE"}
rng = np.random.default_rng(0)
OUT = []
W5 = np.full(5, 0.2)


def emit(s=""):
    OUT.append(s)


def holm(ps):
    ps = np.asarray(ps, float)
    idx = np.argsort(ps)
    m = len(ps)
    adj = np.empty(m)
    run = 0.0
    for k, i in enumerate(idx):
        run = max(run, min(1.0, (m - k) * ps[i]))
        adj[i] = run
    return adj


def boot_ci(d, B=4000, lev=95):
    d = np.asarray(d, float)
    if len(d) < 2:
        return float("nan"), float("nan")
    bs = rng.choice(d, size=(B, len(d)), replace=True).mean(axis=1)
    a = (100 - lev) / 2
    return float(np.percentile(bs, a)), float(np.percentile(bs, 100 - a))


def wil(x, y):
    x, y = np.asarray(x), np.asarray(y)
    if len(x) < 5 or np.allclose(x, y):
        return 1.0
    return float(wilcoxon(x, y).pvalue)


def tost(d, delta):
    """配对差值 d 的 TOST（两个单侧 t 检验）；返回 max(p_lower, p_upper)"""
    d = np.asarray(d, float)
    if len(d) < 3 or np.std(d) == 0:
        return 0.0 if abs(np.mean(d)) < delta else 1.0
    p1 = ttest_1samp(d, -delta, alternative="greater").pvalue
    p2 = ttest_1samp(d, delta, alternative="less").pvalue
    return float(max(p1, p2))


def load_agg(d):
    rows = list(csv.DictReader(open(os.path.join(d, "aggregate.csv"))))
    V = defaultdict(dict)
    for r in rows:
        for k, v in list(r.items()):
            if k not in ("run", "cond", "method"):
                try:
                    r[k] = float(v)
                except (TypeError, ValueError):
                    r[k] = float("nan")
        r["comp_mae"] = float(np.mean([r[f"mae_{c}"] for c in COMP5]))
        V[(r["cond"], int(r["n"]), r["method"])][int(r["seed"])] = r
    return V


def get(V, cond, n, m, key, seeds=None):
    d = V.get((cond, n, m), {})
    return {s: r[key] for s, r in d.items() if (seeds is None or s in seeds) and r[key] == r[key]}


def paired(V, cond, n, m, ref, key="mae_SCI", seeds=None):
    a, b = get(V, cond, n, m, key, seeds), get(V, cond, n, ref, key, seeds)
    ss = sorted(set(a) & set(b))
    return np.array([a[s] for s in ss]), np.array([b[s] for s in ss])


def mean(V, cond, n, m, key="mae_SCI", seeds=None):
    x = list(get(V, cond, n, m, key, seeds).values())
    return float(np.mean(x)) if x else float("nan")


# ===========================================================================
# M5：等价性检验
# ===========================================================================
def sec_tost(V, S, cells, delta=0.005):
    emit("## M5a：等价性检验（TOST）与配对差值")
    emit()
    pairs = ["AMDE-PI", "FODAC", "PushSum", "Central", "Flooding"]
    rows, ps = [], []
    for (c, n) in cells:
        for m in pairs:
            x, y = paired(V, c, n, m, "AMDE")
            if len(x) < 3:
                continue
            d = x - y
            lo, hi = boot_ci(d, lev=90)
            rows.append((c, n, m, d.mean(), lo, hi, wil(x, y), tost(d, delta)))
    p_diff = holm([r[6] for r in rows])
    p_eq = holm([r[7] for r in rows])
    emit(f"差值 = 方法 − AMDE（指数 MAE；正值表示 AMDE 更准）。等价边界 δ = {delta}（约为 N=12 时 AMDE 误差的 9%）。"
         f"“差异”：配对 Wilcoxon，Holm 校正（{len(rows)} 次）；“等价”：TOST（两个单侧配对 t 检验），Holm 校正；"
         "区间为 bootstrap 90% CI（TOST 在 α=0.05 下等价于 90% CI 落在 ±δ 内）。")
    emit()
    emit("| 条件 | N | 方法 | 均值差 | 90% CI | 差异 p_Holm | 等价 p_Holm | 结论 |")
    emit("|---|---|---|---|---|---|---|---|")
    S["tost"] = []
    cnt = defaultdict(lambda: defaultdict(int))
    for r, pd_, pe in zip(rows, p_diff, p_eq):
        c, n, m, mu, lo, hi = r[:6]
        if pd_ < 0.05 and pe < 0.05:
            v = "有差异但在 δ 内"
        elif pd_ < 0.05:
            v = "AMDE 更准" if mu > 0 else "AMDE 更差"
        elif pe < 0.05:
            v = "等价"
        else:
            v = "不确定"
        cnt[m][v] += 1
        S["tost"].append(dict(cond=c, n=n, method=m, diff=mu, ci90=[lo, hi], p_diff=float(pd_), p_eq=float(pe), verdict=v))
        emit(f"| {LABEL.get(c, c)} | {n} | {m} | {mu:+.4f} | [{lo:+.4f}, {hi:+.4f}] | {pd_:.3g} | {pe:.3g} | {v} |")
    emit()
    emit("**汇总（单元格数）**")
    emit()
    vs = ["AMDE 更准", "AMDE 更差", "有差异但在 δ 内", "等价", "不确定"]
    emit("| 方法 | " + " | ".join(vs) + " |")
    emit("|---|" + "---|" * len(vs))
    for m in pairs:
        emit(f"| {m} | " + " | ".join(str(cnt[m][v]) for v in vs) + " |")
    emit()
    S["tost_summary"] = {m: dict(cnt[m]) for m in pairs}


# ===========================================================================
# M6：保形区间在分布变化下
# ===========================================================================
def load_nodes(runs, pred, stride):
    """返回 T, X(含常数项), P, Y, R(回合), Node"""
    T, X, P, Y, R, ND = [], [], [], [], [], []
    for meta in runs:
        if not pred(meta):
            continue
        fp = meta["nodes"]
        fh = opn(fp)
        hdr = fh.readline().strip().split(",")
        a = np.loadtxt(fh, delimiter=",", ndmin=2)
        fh.close()
        if a.size == 0:
            continue
        ci = {h: k for k, h in enumerate(hdr)}
        t = a[:, ci["t"]]
        k = (t >= 30) & (t <= meta["dur"]) & (np.round(t * 2).astype(int) % stride == 0)
        a = a[k]
        T.append(a[:, ci["t"]])
        X.append(np.c_[np.ones(len(a)), a[:, [ci[f"f{j}"] for j in range(6)]]])
        P.append(a[:, [ci[f"est{j}"] for j in range(6)]])
        Y.append(a[:, [ci[f"truth{j}"] for j in range(6)]])
        R.extend([meta["tag"]] * len(a))
        ND.append(a[:, ci["node"]].astype(int))
    if not T:
        return None
    return dict(T=np.concatenate(T), X=np.concatenate(X), P=np.concatenate(P), Y=np.concatenate(Y),
                R=np.array(R), node=np.concatenate(ND))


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


def istats(P, Y, half, alpha=0.1):
    lo, hi = np.clip(P - half, 0, 1), np.clip(P + half, 0, 1)
    cov = (Y >= lo - 1e-6) & (Y <= hi + 1e-6)
    w = hi - lo
    wk = w + (2 / alpha) * np.maximum(lo - Y, 0) + (2 / alpha) * np.maximum(Y - hi, 0)
    return cov, w, wk


def aci(D, sig, scores, alpha=0.1, gamma=0.005):
    """自适应保形（Gibbs & Candès 2021）：每个 (回合, 机) 一条时间序列，每轮获得真值后更新 α_t（理想反馈，乐观上界）。
    按序列内步号同步推进，各序列向量化"""
    srt = np.sort(scores)
    nS = len(srt)
    key = np.array([f"{r}|{n}" for r, n in zip(D["R"], D["node"])])
    order = np.lexsort((D["T"], key))
    ks = key[order]
    starts = np.r_[0, np.flatnonzero(ks[1:] != ks[:-1]) + 1]
    lens = np.diff(np.r_[starts, len(ks)])
    cov = np.zeros(len(key), bool)
    half = np.zeros(len(key))
    at = np.full(len(starts), alpha)
    for step in range(lens.max()):
        live = lens > step
        idx = order[starts[live] + step]
        a = at[live]
        j = np.clip(np.ceil((nS + 1) * (1 - np.clip(a, 1e-9, 1))).astype(int) - 1, 0, nS - 1)
        h = np.where(a <= 0, 1.0, np.where(a >= 1, 0.0, srt[j] * sig[idx]))
        lo, hi = np.maximum(0.0, D["P"][idx] - h), np.minimum(1.0, D["P"][idx] + h)
        c = (D["Y"][idx] >= lo - 1e-6) & (D["Y"][idx] <= hi + 1e-6)
        cov[idx], half[idx] = c, h
        at[live] = a + gamma * (alpha - (~c).astype(float))
    return cov, half


def sec_shift(runs, S, alpha=0.1):
    emit("## M6：保形区间在分布变化下的覆盖率")
    emit()
    noloss = lambda m: not m.get("loss", 0)
    tr = load_nodes(runs, lambda m: m["n"] == 12 and noloss(m) and m["seed"] <= 8, 2)
    ca = load_nodes(runs, lambda m: m["n"] == 12 and noloss(m) and 9 <= m["seed"] <= 14, 2)
    th = fit_theta(tr["X"], np.abs(tr["P"] - tr["Y"]))
    sig_ca = np.exp(np.clip(ca["X"] @ th.T, -12, 2))
    sc = np.abs(ca["P"] - ca["Y"]) / sig_ca
    q = np.array([qhat(sc[:, m], alpha) for m in range(6)])
    q0 = np.array([qhat(np.abs(ca["P"] - ca["Y"])[:, m], alpha) for m in range(6)])
    S["shift"] = dict(q=q.tolist(), q_const=q0.tolist())
    emit(f"尺度模型 θ 在 N=12、无突发丢包的种子 1–8 上拟合，分位数 q 在种子 9–14 上计算（与正文相同；q = "
         + ", ".join(f"{v:.3f}" for v in q) + "）。下列测试集均未参与拟合与校准；名义覆盖 0.90。")
    emit()
    tests = [
        ("N=12 同分布（种子 15–20）", lambda m: m["n"] == 12 and noloss(m) and m["seed"] >= 15, 2),
        ("N=6（E1、E6）", lambda m: m["n"] == 6, 2),
        ("N=24（E1、E6）", lambda m: m["n"] == 24 and noloss(m), 2),
        ("N=48（E1、E6）", lambda m: m["n"] == 48 and noloss(m), 4),
        ("N=12 突发丢包（E1g、E6g）", lambda m: m["n"] == 12 and m.get("loss", 0) == 1, 2),
        ("N=24 突发丢包（E1g、E6g）", lambda m: m["n"] == 24 and m.get("loss", 0) == 1, 2),
    ]
    emit("**表 M6-1  迁移覆盖率 / 平均宽度（特征缩放，N=12 校准）；括号内为常数宽度区间的覆盖率**")
    emit()
    emit("| 测试集 | 样本数 | " + " | ".join(COMP) + " |")
    emit("|---|---|" + "---|" * 6)
    S["shift"]["transfer"] = {}
    store = {}
    for name, pred, stride in tests:
        D = load_nodes(runs, pred, stride)
        if D is None:
            continue
        sig = np.exp(np.clip(D["X"] @ th.T, -12, 2))
        cov, w, wk = istats(D["P"], D["Y"], sig * q, alpha)
        cov0, w0, _ = istats(D["P"], D["Y"], np.tile(q0, (len(D["P"]), 1)), alpha)
        store[name] = (D, sig)
        S["shift"]["transfer"][name] = dict(n=len(D["P"]), cover=cov.mean(0).tolist(), width=w.mean(0).tolist(),
                                           score=wk.mean(0).tolist(), cover_const=cov0.mean(0).tolist())
        emit(f"| {name} | {len(D['P'])} | " + " | ".join(f"{cov[:, m].mean():.3f} / {w[:, m].mean():.3f} ({cov0[:, m].mean():.3f})" for m in range(6)) + " |")
    emit()

    # 在目标分布上重新校准（θ 不变，q 用目标种子 1–10，测试 11–20）对比直接迁移
    emit("**表 M6-2  目标分布重新校准 vs 直接迁移（测试种子 11–20；θ 不变）：覆盖率 / 平均宽度**")
    emit()
    emit("| 测试集 | 方案 | " + " | ".join(COMP) + " |")
    emit("|---|---|" + "---|" * 6)
    S["shift"]["recal"] = {}
    for name, (D, sig) in store.items():
        if name.startswith("N=12 同分布"):
            continue
        seed = np.array([int(r.rsplit("_s", 1)[1]) for r in D["R"]])
        cal, te = seed <= 10, seed > 10
        E = np.abs(D["P"] - D["Y"])
        qr = np.array([qhat(E[cal, m] / sig[cal, m], alpha) for m in range(6)])
        res = {}
        for sn, qq in (("直接迁移", q), ("目标重新校准", qr)):
            cov, w, _ = istats(D["P"][te], D["Y"][te], sig[te] * qq, alpha)
            res[sn] = dict(cover=cov.mean(0).tolist(), width=w.mean(0).tolist(), q=qq.tolist())
            emit(f"| {name} | {sn} | " + " | ".join(f"{cov[:, m].mean():.3f} / {w[:, m].mean():.3f}" for m in range(6)) + " |")
        S["shift"]["recal"][name] = res
    emit()

    # ACI（理想标签反馈）
    emit("**表 M6-3  自适应保形（ACI，γ=0.005，每机一条序列，每轮获得真值：乐观上界）：覆盖率 / 平均宽度**")
    emit()
    emit("| 测试集 | " + " | ".join(COMP) + " |")
    emit("|---|" + "---|" * 6)
    S["shift"]["aci"] = {}
    for name, (D, sig) in store.items():
        cs, ws = [], []
        for m in range(6):
            sub = dict(P=D["P"][:, m], Y=D["Y"][:, m], R=D["R"], node=D["node"], T=D["T"])
            c, h = aci(sub, sig[:, m], sc[:, m], alpha)
            lo, hi = np.clip(sub["P"] - h, 0, 1), np.clip(sub["P"] + h, 0, 1)
            cs.append(c.mean())
            ws.append((hi - lo).mean())
        S["shift"]["aci"][name] = dict(cover=cs, width=ws)
        emit(f"| {name} | " + " | ".join(f"{c:.3f} / {w:.3f}" for c, w in zip(cs, ws)) + " |")
    emit()

    # 严格版本（每个校准回合 1 个样本）的抽样分布
    D, sig = store["N=12 同分布（种子 15–20）"]
    eps_ = np.unique(ca["R"])
    idx_by = {r: np.flatnonzero(ca["R"] == r) for r in eps_}
    covs, qs = [], []
    for _ in range(200):
        one = np.array([rng.choice(idx_by[r]) for r in eps_])
        q1 = np.array([qhat(sc[one, m], alpha) for m in range(6)])
        cov, w, _ = istats(D["P"], D["Y"], sig * q1, alpha)
        covs.append(cov.mean(0))
        qs.append(q1)
    covs, qs = np.array(covs), np.array(qs)
    S["shift"]["strict"] = dict(episodes=len(eps_), cover_mean=covs.mean(0).tolist(), cover_p5=np.percentile(covs, 5, 0).tolist(),
                                cover_p95=np.percentile(covs, 95, 0).tolist(), q_p5=np.percentile(qs, 5, 0).tolist(),
                                q_p95=np.percentile(qs, 95, 0).tolist())
    emit(f"**表 M6-4  严格版本（每个校准回合随机取 1 个样本，{len(eps_)} 个样本）重复 200 次：测试覆盖率均值 [5%, 95% 分位]；q 的 [5%, 95%] 分位**")
    emit()
    emit("| 量 | " + " | ".join(COMP) + " |")
    emit("|---|" + "---|" * 6)
    emit("| 覆盖率 | " + " | ".join(f"{covs[:, m].mean():.3f} [{np.percentile(covs[:, m], 5):.3f}, {np.percentile(covs[:, m], 95):.3f}]" for m in range(6)) + " |")
    emit("| q | " + " | ".join(f"[{np.percentile(qs[:, m], 5):.2f}, {np.percentile(qs[:, m], 95):.2f}]" for m in range(6)) + " |")
    emit()


def cmd_offline(d, out):
    V = load_agg(d)
    runs = load_runs(d)
    S = {}
    emit("# 第二轮审稿补充分析（一）：sweep3 离线")
    emit()
    emit(f"数据：{d}（{len(runs)} 个回合）。")
    emit()
    cells = [(c, 12) for c in N12] + [(c, n) for c in ("E1", "E6") for n in (6, 24, 48)] + [(c, n) for c in ("E1g", "E6g") for n in (12, 24)]
    sec_tost(V, S, cells)
    sec_shift(runs, S)
    return S


# ===========================================================================
# sweep4
# ===========================================================================
def gsci(phi, eps):
    return np.clip(np.exp((np.log(np.maximum(phi, eps)) * 0.2).sum(-1)), 0, 1)


def load_mnodes(meta):
    """逐机多方法估计 + 该轮真值（来自 summary）"""
    fp = meta["summary"].replace("_summary.csv", "_mnodes.csv")
    truth = {}
    with opn(meta["summary"]) as fh:
        rd = csv.reader(fh)
        h = next(rd)
        ti = h.index("t")
        tc = [h.index(f"truth{k}") for k in range(6)]
        for r in rd:
            t = r[ti]
            if t not in truth:
                truth[t] = [float(r[k]) for k in tc]
    by = defaultdict(lambda: defaultdict(list))
    with opn(fp) as fh:
        rd = csv.reader(fh)
        next(rd)
        for r in rd:
            by[r[1]]["t"].append(float(r[0]))
            by[r[1]]["node"].append(int(r[2]))
            by[r[1]]["est"].append([float(x) for x in r[3:9]])
            by[r[1]]["aux"].append(float(r[9]))
            by[r[1]]["truth"].append(truth[r[0]])
    return {m: {k: np.array(v) for k, v in d.items()} for m, d in by.items()}


def cmd_sweep4(d, out):
    from est_sweep4 import run_all  # 分析主体放在单独文件，便于迭代
    S = {}
    run_all(d, out, S, emit)
    return S


def main():
    part, d, out = sys.argv[1], sys.argv[2], sys.argv[3]
    os.makedirs(out, exist_ok=True)
    S = cmd_offline(d, out) if part == "offline" else cmd_sweep4(d, out)
    open(os.path.join(out, f"review2_{part}.md"), "w").write("\n".join(OUT) + "\n")
    json.dump(S, open(os.path.join(out, f"review2_{part}.json"), "w"), indent=1, ensure_ascii=False, default=float)
    print("->", os.path.join(out, f"review2_{part}.md"))


if __name__ == "__main__":
    main()
