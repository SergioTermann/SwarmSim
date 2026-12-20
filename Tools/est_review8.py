"""
第六轮（TCYB 第 2 轮模拟审稿意见）：冻结设计的新种子验证、Flooding 调参、新任务模板、分量级共同主指标、
分区分配误差的分解（含 orComp）、AMDE-H / PI 的敏感性、决策 AUC。

数据：sweep10（种子 21–40：冻结设计评估；种子 1–10：基线选参；E1G2/E6G2、E1G6/E6G6：子群数 2/6 的新任务模板）。
用法：python3 -I Tools/est_review8.py <sweep10_dir> <out_dir>
"""
import csv
import json
import os
import sys
from collections import defaultdict
from multiprocessing import Pool

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from est_experiments import load_runs, opn  # noqa: E402
from est_review2 import holm, wil, load_agg, boot_ci, tost, N12, COMP  # noqa: E402

DELTA = 0.005
SEL = set(range(1, 11))
EVAL = set(range(21, 41))
KEYS = ["mae_SCI"] + [f"mae_{c}" for c in COMP[:5]]
KL = {"mae_SCI": "index", "mae_motion": "motion", "mae_space": "space", "mae_safety": "safety", "mae_topology": "topology", "mae_task": "task"}
# 评估组：(名称, 谓词(cond, n))
EG = [("N=12", lambda c, n: n == 12 and c in N12),
      ("N=24", lambda c, n: n == 24 and c in ("E1", "E6")),
      ("N=48", lambda c, n: n == 48 and c in ("E1", "E6")),
      ("N=24 G=2", lambda c, n: n == 24 and c in ("E1G2", "E6G2")),
      ("N=24 G=6", lambda c, n: n == 24 and c in ("E1G6", "E6G6"))]
SG = EG[:3]
MAIN = ["AMDE", "AMDE-PI", "AMDE-hold", "AMDE-PI-hold"]
BASE = ["FODAC-k1-l0.02", "PushSum-T10", "FODAC", "PushSum", "Legacy"]
PH_M = ["AMDE", "AMDE-hold", "AMDE-PI", "AMDE-orComp", "AMDE-orEMA", "AMDE-orNow", "Flooding"]
TAUS = [0.05, 0.08, 0.12]
OUT = []


def emit(s=""):
    OUT.append(s)


def row(c):
    emit("| " + " | ".join(str(x) for x in c) + " |")


def cells(V, pred, m, k, seeds):
    """(cond, seed) → 值"""
    o = {}
    for (c, n, mm), d in V.items():
        if mm != m or not pred(c, n):
            continue
        for s, r in d.items():
            if s in seeds and r[k] == r[k]:
                o[(c, n, s)] = r[k]
    return o


def pair(V, pred, a, b, k, seeds):
    x, y = cells(V, pred, a, k, seeds), cells(V, pred, b, k, seeds)
    ss = sorted(set(x) & set(y))
    return np.array([x[s] for s in ss]), np.array([y[s] for s in ss])


def mean(V, pred, m, k, seeds):
    v = list(cells(V, pred, m, k, seeds).values())
    return float(np.mean(v)) if v else float("nan")


# ---------------------------------------------------------------- 1 Flooding 选参
def sec_select(V, S):
    floods = sorted({m for (_, _, m) in V if m == "Flooding" or m.startswith("Flood-")} - {"Flood-B256", "Flood-B512", "Flood-B1024", "Flood-q16"})
    emit("## 1  Flooding 选参（种子 1–10，指数 MAE；组均值后再平均）")
    emit()
    row(["变体"] + [g for g, _ in SG] + ["平均"])
    row(["---"] * (len(SG) + 2))
    sc = {}
    for m in floods:
        v = [mean(V, p, m, "mae_SCI", SEL) for _, p in SG]
        sc[m] = float(np.mean(v))
        row([m] + [f"{x:.4f}" for x in v] + [f"{sc[m]:.4f}"])
    best = min(sc, key=sc.get)
    per = {g: min(floods, key=lambda m: mean(V, p, m, "mae_SCI", SEL)) for g, p in SG}
    emit()
    emit(f"全局最优：**{best}**（{sc[best]:.4f}；默认 Flooding {sc['Flooding']:.4f}）；各组最优：{per}")
    emit()
    S["select"] = dict(score=sc, best=best, per_group=per)
    return best


# ---------------------------------------------------------------- 2 冻结设计：主比较
def sec_main(V, S, fbest):
    refs = ["Flooding", fbest] if fbest != "Flooding" else ["Flooding"]
    emit(f"## 2  冻结设计在新种子 21–40 上的配对比较（差值 = 方法 − 参照；Holm 对本节全部检验；TOST δ={DELTA} 只对指数）")
    emit()
    tests = []
    for g, p in EG:
        for m in MAIN:
            for ref in refs:
                for k in KEYS:
                    x, y = pair(V, p, m, ref, k, EVAL)
                    if len(x) < 5:
                        continue
                    tests.append((g, m, ref, k, x, y, wil(x, y)))
    adj = holm([t[6] for t in tests])
    S["main"] = []
    row(["组", "方法", "参照", "量", "k", "方法", "参照", "差值", "95% CI", "p_Holm", "p_TOST"])
    row(["---"] * 11)
    for t, pa in zip(tests, adj):
        g, m, ref, k, x, y, _ = t
        d = x - y
        lo, hi = boot_ci(d)
        pt = tost(d, DELTA) if k == "mae_SCI" else float("nan")
        S["main"].append(dict(group=g, m=m, ref=ref, key=k, n=len(d), v=float(x.mean()), r=float(y.mean()), d=float(d.mean()), lo=lo, hi=hi, p=pa, ptost=pt))
        if k == "mae_SCI" or m == "AMDE":
            row([g, m, ref, KL[k], len(d), f"{x.mean():.4f}", f"{y.mean():.4f}", f"{d.mean():+.4f}", f"[{lo:+.4f}, {hi:+.4f}]", f"{pa:.2g}", f"{pt:.2g}" if pt == pt else ""])
    emit()


# ---------------------------------------------------------------- 3 分量级表（所有方法）
def sec_comp(V, S, fbest):
    ms = MAIN + ["Flooding"] + ([fbest] if fbest != "Flooding" else []) + BASE + ["Central"]
    emit("## 3  分量级 MAE（种子 21–40；组内回合平均）")
    emit()
    S["comp"] = {}
    for g, p in EG:
        emit(f"**{g}**")
        emit()
        row(["方法"] + [KL[k] for k in KEYS])
        row(["---"] * (len(KEYS) + 1))
        for m in ms:
            v = [mean(V, p, m, k, EVAL) for k in KEYS]
            if all(x != x for x in v):
                continue
            S["comp"][f"{g}|{m}"] = dict(zip([KL[k] for k in KEYS], v))
            row([m] + [f"{x:.4f}" for x in v])
        emit()


# ---------------------------------------------------------------- 4 分阶段与对照分解（逐轮）
def ep_phase(meta):
    acc = defaultdict(lambda: np.zeros((2, 7)))
    sc = defaultdict(list)  # 方法 → [(t, 群体均值估计的指数, 真值)]
    with opn(meta["summary"]) as fh:
        for r in csv.DictReader(fh):
            t = float(r["t"])
            if t < 30:
                continue
            m = r["method"]
            if m in PH_M or m.startswith("Flood") or m.startswith("AMDE-TP1"):
                ph = 0 if int(r["ncomp"]) <= 1 else 1
                v = acc[m][ph]
                for k in range(6):
                    v[k] += float(r[f"mae{k}"])
                v[6] += 1
            if m in AUC_M:
                tr = float(r["truth5"])
                sc[m].append((tr + float(r["bias5"]), tr))
    aucs = {}
    for m, L in sc.items():
        a = np.array(L)
        aucs[m] = [auc(-a[:, 0], a[:, 1] < tau) for tau in TAUS]
    return meta["cond"], meta["n"], meta["seed"], {m: v.tolist() for m, v in acc.items()}, aucs


def auc(score, label):
    from scipy.stats import rankdata
    pos = int(label.sum())
    neg = len(label) - pos
    if pos == 0 or neg == 0:
        return float("nan")
    r = rankdata(score)
    return float((r[label].sum() - pos * (pos + 1) / 2) / (pos * neg))


AUC_M = MAIN + ["Flooding"]


def sec_phase(R, S):
    emit("## 4  分阶段误差与加性层对照分解（种子 21–40；逐轮平均，t ≥ 30 s）")
    emit()
    emit("orComp：加性层换成各机所在连通分量内的精确和的指数平均（相同 γ）→ AMDE − orComp = 分量内混合误差；orComp − orEMA = 分区分配误差；orEMA − orNow = 遗忘滞后。")
    emit()
    S["phase"] = {}
    row(["组", "阶段", "轮占比"] + [f"{m} 运动/空间/安全/指数" for m in PH_M])
    row(["---"] * (3 + len(PH_M)))
    for g, p in EG:
        tot = {m: np.zeros((2, 7)) for m in PH_M}
        for cond, n, seed, acc, _ in R:
            if seed not in EVAL or not p(cond, n):
                continue
            for m in PH_M:
                if m in acc:
                    tot[m] += np.array(acc[m])
        nr = tot["AMDE"][:, 6].sum()
        if nr == 0:
            continue
        for ph, lab in ((0, "连通"), (1, "分区"), (2, "全部")):
            cl = []
            for m in PH_M:
                v = tot[m].sum(0) if ph == 2 else tot[m][ph]
                mm = v[:6] / max(v[6], 1)
                cl.append(f"{mm[0]:.3f}/{mm[1]:.3f}/{mm[2]:.3f}/{mm[5]:.4f}")
                S["phase"][f"{g}|{lab}|{m}"] = dict(zip(["motion", "space", "safety", "topology", "task", "sci"], mm.tolist()))
            frac = 1.0 if ph == 2 else tot["AMDE"][ph, 6] / nr
            S["phase"][f"{g}|{lab}|frac"] = float(frac)
            row([g, lab, f"{frac:.2f}"] + cl)
    emit()


def sec_auc(R, S):
    emit("## 5  决策 AUC（群体均值估计的指数为得分，真值指数 < τ 为标签；逐轮，回合内计算后平均；括号为 AMDE − Flooding 的回合 bootstrap CI）")
    emit()
    S["auc"] = {}
    row(["组", "τ"] + AUC_M + ["AMDE − Flooding"])
    row(["---"] * (len(AUC_M) + 3))
    for g, p in EG:
        rs = [r for r in R if r[2] in EVAL and p(r[0], r[1])]
        for ti, tau in enumerate(TAUS):
            cl = []
            for m in AUC_M:
                a = np.array([r[4].get(m, [np.nan] * 3)[ti] for r in rs], float)
                a = a[a == a]
                cl.append(f"{a.mean():.3f} ({len(a)})" if len(a) else "—")
                S["auc"][f"{g}|{tau}|{m}"] = float(a.mean()) if len(a) else None
            d = np.array([r[4]["AMDE"][ti] - r[4]["Flooding"][ti] for r in rs if "AMDE" in r[4] and "Flooding" in r[4]], float)
            d = d[d == d]
            lo, hi = boot_ci(d) if len(d) > 1 else (float("nan"), float("nan"))
            S["auc"][f"{g}|{tau}|diff"] = [float(d.mean()) if len(d) else None, lo, hi]
            row([g, tau] + cl + [f"{d.mean():+.3f} [{lo:+.3f}, {hi:+.3f}]" if len(d) else "—"])
    emit()


# ---------------------------------------------------------------- 6 敏感性
def sec_sens(V, S):
    emit("## 6  敏感性（种子 21–40；差值 = 变体 − 基准；Holm 对本节全部检验）")
    emit()
    pairs = [("AMDE-hold", "AMDE"), ("AMDE-hold-k05", "AMDE"), ("AMDE-hold03", "AMDE"), ("AMDE-hold-t90", "AMDE"), ("AMDE-hold-t99", "AMDE"),
             ("AMDE-PI-z05", "AMDE-PI"), ("AMDE-PI-z30", "AMDE-PI"), ("AMDE-PI-k1", "AMDE-PI"), ("AMDE-PI-k4", "AMDE-PI")]
    tests = []
    for g, p in EG:
        for m, ref in pairs:
            for k in ("mae_SCI", "mae_topology", "mae_motion", "mae_space"):
                x, y = pair(V, p, m, ref, k, EVAL)
                if len(x) < 5:
                    continue
                tests.append((g, m, ref, k, x, y, wil(x, y)))
    adj = holm([t[6] for t in tests])
    S["sens"] = []
    row(["组", "变体", "基准", "量", "基准", "变体", "差值", "95% CI", "p_Holm"])
    row(["---"] * 9)
    for t, pa in zip(tests, adj):
        g, m, ref, k, x, y, _ = t
        d = x - y
        lo, hi = boot_ci(d)
        S["sens"].append(dict(group=g, m=m, ref=ref, key=k, r=float(y.mean()), v=float(x.mean()), d=float(d.mean()), lo=lo, hi=hi, p=pa))
        if k in ("mae_SCI",) or (k == "mae_topology" and "PI" in m) or (k == "mae_space" and "hold" in m):
            row([g, m, ref, KL[k], f"{y.mean():.4f}", f"{x.mean():.4f}", f"{d.mean():+.4f}", f"[{lo:+.4f}, {hi:+.4f}]", f"{pa:.2g}"])
    emit()


# ---------------------------------------------------------------- 7 与 v4（sweep9）同条件的一致性
def sec_repl(V, S):
    emit("## 7  冻结设计：新种子与旧种子（1–20，sweep9）均值对照")
    emit()
    S["repl"] = {}
    d9 = os.path.join(os.path.dirname(os.path.abspath(sys.argv[1])), "sweep9")
    if not os.path.exists(os.path.join(d9, "aggregate.csv")):
        emit("（缺 sweep9）")
        return
    V9 = load_agg(d9)
    row(["组", "方法", "种子 1–20 指数", "种子 21–40 指数"])
    row(["---"] * 4)
    for g, p in SG:
        for m in ["AMDE", "AMDE-PI", "AMDE-hold", "Flooding"]:
            a, b = mean(V9, p, m, "mae_SCI", set(range(1, 21))), mean(V, p, m, "mae_SCI", EVAL)
            S["repl"][f"{g}|{m}"] = [a, b]
            row([g, m, f"{a:.4f}", f"{b:.4f}"])
    emit()


def main():
    d, out = sys.argv[1], sys.argv[2]
    os.makedirs(out, exist_ok=True)
    V = load_agg(d)
    runs = load_runs(d)
    with Pool(8) as p:
        R = p.map(ep_phase, runs)
    S = {}
    emit("# 第六轮：冻结设计验证、调参基线、新任务模板与误差分解")
    emit()
    fbest = sec_select(V, S)
    sec_main(V, S, fbest)
    sec_comp(V, S, fbest)
    sec_phase(R, S)
    sec_auc(R, S)
    sec_sens(V, S)
    sec_repl(V, S)
    open(os.path.join(out, "review8.md"), "w").write("\n".join(OUT) + "\n")
    json.dump(S, open(os.path.join(out, "review8.json"), "w"), indent=1, ensure_ascii=False, default=float)
    print("\n".join(OUT))


if __name__ == "__main__":
    main()
