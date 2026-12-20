"""
TCYB 第 3 轮（第 2 轮模拟审稿意见）：
  1 按规模选参的基线（Flooding / FODAC / PushSum / Legacy / PI-DAC），种子 1–10 选参、21–40 报告；
  2 主比较：全局真值（指数与分量）与“所在连通分量”可观测真值（cmae）；Holm + TOST；
  3 真值分布与相对误差；
  4 指数构造敏感性（逐机分量估计重算：留一权重、算术平均、下限 ε、安全加权）；
  5 加性层对照分解（与主表同一平均口径：回合内逐轮平均 → 回合间平均），回合 bootstrap CI；
  6 分阶段（连通 / 分区）误差，含 Central 与 Flooding 混合基线。
用法：python3 -I Tools/est_review9.py <sweep11_dir> <out_dir>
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
from est_review2 import holm, wil, boot_ci, tost, N12  # noqa: E402

DELTA = 0.005
SEL = set(range(1, 11))
EVAL = set(range(21, 41))
EG = [("N=12", lambda c, n: n == 12 and c in N12),
      ("N=24", lambda c, n: n == 24 and c in ("E1", "E6")),
      ("N=48", lambda c, n: n == 48 and c in ("E1", "E6")),
      ("N=24 G=2", lambda c, n: n == 24 and c in ("E1G2", "E6G2")),
      ("N=24 G=6", lambda c, n: n == 24 and c in ("E1G6", "E6G6"))]
SG = EG[:3]
SEL_OF = {"N=12": "N=12", "N=24": "N=24", "N=48": "N=48", "N=24 G=2": "N=24", "N=24 G=6": "N=24"}
FAM = {
    "Flooding": lambda m: (m == "Flooding" or m.startswith("Flood-k") or m.startswith("Flood-w") or m == "Flood-LS") and "-s" not in m,
    "FODAC": lambda m: m == "FODAC" or m.startswith("FODAC-k"),
    "PushSum": lambda m: m == "PushSum" or m.startswith("PushSum-T"),
    "Legacy": lambda m: m == "Legacy" or m.startswith("Legacy-a"),
    "PI-DAC": lambda m: m.startswith("PIDAC-"),
    "Flood-fresh": lambda m: m.startswith("Flood-k15-d60-s"),
}
MAIN = ["AMDE", "AMDE-PI", "AMDE-hold"]
DEC = ["AMDE", "AMDE-orComp", "AMDE-orEMA", "AMDE-orNow"]
PH_M = ["AMDE", "AMDE-PI", "AMDE-hold", "Flood-k15-d60", "Flood-k15-d60-s2", "Flooding", "Central", "FODAC-k1-l0.02"]
SENS_M = ["AMDE", "AMDE-PI", "AMDE-hold", "Flood-k15-d60", "FODAC-k1-l0.02", "PushSum-T10"]
SCHEMES = ["geo", "loo_motion", "loo_space", "loo_safety", "loo_topology", "loo_task", "arith", "eps0.05", "safety0.4"]
OUT = []


def emit(s=""):
    OUT.append(s)


def row(c):
    emit("| " + " | ".join(str(x) for x in c) + " |")


def index(phi, scheme):
    """phi: (..., 5) 分量 → 指数"""
    w = np.full(5, 0.2)
    eps = 1e-4
    if scheme.startswith("loo_"):
        k = ["motion", "space", "safety", "topology", "task"].index(scheme[4:])
        w[k] = 0
        w /= w.sum()
    elif scheme == "arith":
        return phi @ w
    elif scheme == "min":
        return phi.min(-1)
    elif scheme == "eps0.05":
        eps = 0.05
    elif scheme == "safety0.4":
        w = np.array([0.15, 0.15, 0.4, 0.15, 0.15])
    return np.exp(np.log(np.maximum(phi, eps)) @ w)


def ep(meta):
    t0, dur = 30.0, meta["dur"]
    acc = defaultdict(lambda: np.zeros((2, 13)))  # 方法 × 阶段 × (mae0..5, cmae0..5, 轮数)
    tr5, trc = [], []
    truth = {}
    with opn(meta["summary"]) as fh:
        for r in csv.DictReader(fh):
            t = float(r["t"])
            if t < t0 or t > dur or int(r["n"]) <= 0:
                continue
            m = r["method"]
            ph = 0 if int(r["ncomp"]) <= 1 else 1
            v = acc[m][ph]
            for k in range(6):
                v[k] += float(r[f"mae{k}"])
                v[6 + k] += float(r[f"cmae{k}"])
            v[12] += 1
            if m == "AMDE":
                tr = [float(r[f"truth{k}"]) for k in range(6)]
                truth[r["t"]] = np.array(tr[:5])
                tr5.append(tr[5])
                trc.append(tr[:5])
    # 指数构造敏感性
    sens = {}
    mp = meta["summary"].replace("_summary.csv", "_mnodes.csv")
    if os.path.exists(mp) or os.path.exists(mp + ".gz"):
        per = defaultdict(lambda: defaultdict(list))  # 方法 → t → [est0..4]
        with opn(mp) as fh:
            for r in csv.DictReader(fh):
                m = r["method"]
                if m not in SENS_M or r["t"] not in truth:
                    continue
                per[m][r["t"]].append([float(r[f"est{k}"]) for k in range(5)])
        for m, d in per.items():
            res = {s: [] for s in SCHEMES}
            for t, L in d.items():
                E = np.array(L)
                T = truth[t]
                for s in SCHEMES:
                    res[s].append(float(np.mean(np.abs(index(E, s) - index(T, s)))))
            sens[m] = {s: float(np.mean(v)) for s, v in res.items() if v}
        sens["_truth"] = {s: float(np.mean([index(T, s) for T in truth.values()])) for s in SCHEMES} if truth else {}
    tr5 = np.array(tr5)
    trc = np.array(trc) if trc else np.zeros((0, 5))
    tstat = dict(mean=float(tr5.mean()) if len(tr5) else np.nan, sd=float(tr5.std()) if len(tr5) else np.nan,
                 sample=tr5[::20].tolist(), comp_mean=trc.mean(0).tolist() if len(trc) else [],
                 comp_sd=trc.std(0).tolist() if len(trc) else [])
    return meta["cond"], meta["n"], meta["seed"], {m: v.tolist() for m, v in acc.items()}, sens, tstat


def val(R, pred, m, key, seeds, phase=None):
    """(cond, seed) → 回合值；key: 0..5 mae, 6..11 cmae"""
    o = {}
    for cond, n, seed, acc, _, _ in R:
        if seed not in seeds or not pred(cond, n) or m not in acc:
            continue
        a = np.array(acc[m])
        v = a.sum(0) if phase is None else a[phase]
        if v[12] > 0:
            o[(cond, n, seed)] = v[key] / v[12]
    return o


def pair(R, pred, a, b, key, seeds, phase=None):
    x, y = val(R, pred, a, key, seeds, phase), val(R, pred, b, key, seeds, phase)
    ss = sorted(set(x) & set(y))
    return np.array([x[s] for s in ss]), np.array([y[s] for s in ss])


def mean(R, pred, m, key, seeds):
    v = list(val(R, pred, m, key, seeds).values())
    return float(np.mean(v)) if v else float("nan")


def sec_select(R, S, methods):
    emit("## 1  按规模选参（种子 1–10，指数 MAE；G=2/6 沿用 N=24 的选择）")
    emit()
    S["select"] = {}
    best = {}
    row(["族"] + [g for g, _ in SG] + ["默认值 N=12/24/48"])
    row(["---"] * (len(SG) + 2))
    for fam, f in FAM.items():
        ms = [m for m in methods if f(m)]
        if not ms:
            continue
        cl, b = [], {}
        for g, p in SG:
            sc = {m: mean(R, p, m, 5, SEL) for m in ms}
            sc = {m: v for m, v in sc.items() if v == v}
            if not sc:
                continue
            bm = min(sc, key=sc.get)
            b[g] = bm
            cl.append(f"{bm} ({sc[bm]:.4f})")
        dflt = {"Flooding": "Flooding", "FODAC": "FODAC", "PushSum": "PushSum", "Legacy": "Legacy"}.get(fam)
        dv = "/".join(f"{mean(R, p, dflt, 5, SEL):.4f}" for _, p in SG) if dflt else ""
        row([fam] + cl + [dv])
        best[fam] = b
        S["select"][fam] = b
    emit()
    return best


def tests_block(R, S, best, key_set, name, keys):
    tests = []
    for g, p in EG:
        sg = SEL_OF[g]
        refs = [(fam, best[fam][sg]) for fam in best if sg in best[fam]]
        for m in MAIN:
            for fam, ref in refs:
                for k in keys:
                    x, y = pair(R, p, m, ref, k, EVAL)
                    if len(x) < 5:
                        continue
                    tests.append((g, m, fam, ref, k, x, y, wil(x, y)))
    adj = holm([t[7] for t in tests])
    out = []
    for t, pa in zip(tests, adj):
        g, m, fam, ref, k, x, y, _ = t
        d = x - y
        lo, hi = boot_ci(d)
        pt = tost(d, DELTA) if k in (5, 11) else float("nan")
        out.append(dict(group=g, m=m, fam=fam, ref=ref, key=k, n=len(d), v=float(x.mean()), r=float(y.mean()), d=float(d.mean()), lo=lo, hi=hi, p=float(pa), ptost=pt))
    S[key_set] = out
    return out


KN = ["motion", "space", "safety", "topology", "task", "index"]


def sec_main(R, S, best):
    emit(f"## 2  主比较（种子 21–40；差值 = 方法 − 按规模选参的基线；Holm 对每张表全部检验；TOST δ={DELTA} 只对指数）")
    emit()
    for key_set, title, keys in (("main_global", "全局真值", list(range(6))), ("main_obs", "所在连通分量的可观测真值（cmae）", list(range(6, 12)))):
        out = tests_block(R, S, best, key_set, title, keys)
        emit(f"### {title}（{len(out)} 项检验）")
        emit()
        row(["组", "方法", "基线", "量", "k", "方法", "基线", "差值", "95% CI", "p_Holm", "p_TOST"])
        row(["---"] * 11)
        for o in out:
            if o["key"] % 6 == 5 or o["m"] == "AMDE":
                row([o["group"], o["m"], o["ref"], KN[o["key"] % 6], o["n"], f"{o['v']:.4f}", f"{o['r']:.4f}", f"{o['d']:+.4f}",
                     f"[{o['lo']:+.4f}, {o['hi']:+.4f}]", f"{o['p']:.2g}", f"{o['ptost']:.2g}" if o["ptost"] == o["ptost"] else ""])
        emit()


def sec_truth(R, S):
    emit("## 3  真值分布与相对误差（种子 21–40；t ≥ 30 s）")
    emit()
    S["truth"] = {}
    row(["组", "指数均值", "回合内 SD", "回合间 SD", "P5", "P50", "P95", "AMDE MAE", "MAE/均值", "MAE/回合内 SD", "Flood* MAE", "分量均值 运动/空间/安全/拓扑/任务"])
    row(["---"] * 12)
    for g, p in EG:
        sam, means, sds, cm = [], [], [], []
        for cond, n, seed, _, _, ts in R:
            if seed in EVAL and p(cond, n) and ts["sample"]:
                sam += ts["sample"]; means.append(ts["mean"]); sds.append(ts["sd"]); cm.append(ts["comp_mean"])
        if not sam:
            continue
        sam = np.array(sam)
        a = mean(R, p, "AMDE", 5, EVAL)
        f = mean(R, p, "Flood-k15-d60", 5, EVAL)
        q = np.percentile(sam, [5, 50, 95])
        cmv = np.mean(cm, 0)
        S["truth"][g] = dict(mean=float(np.mean(means)), sd_within=float(np.mean(sds)), sd_between=float(np.std(means)), p5=q[0], p50=q[1], p95=q[2],
                             amde=a, flood=f, rel=a / np.mean(means), rel_sd=a / np.mean(sds), comp=cmv.tolist())
        row([g, f"{np.mean(means):.3f}", f"{np.mean(sds):.3f}", f"{np.std(means):.3f}", f"{q[0]:.3f}", f"{q[1]:.3f}", f"{q[2]:.3f}", f"{a:.4f}",
             f"{a / np.mean(means):.3f}", f"{a / np.mean(sds):.2f}", f"{f:.4f}", "/".join(f"{x:.2f}" for x in cmv)])
    emit()


def sec_sens(R, S):
    emit("## 4  指数构造敏感性（逐机分量估计重算；种子 21–40；AMDE − Flood* 的配对差值与 95% CI）")
    emit()
    S["index_sens"] = {}
    row(["组", "构造", "真值均值"] + [f"{m}" for m in SENS_M] + ["AMDE − Flood*", "95% CI", "差值/真值均值"])
    row(["---"] * (len(SENS_M) + 6))
    for g, p in EG:
        for s in SCHEMES:
            mv = {}
            per = defaultdict(dict)
            for cond, n, seed, _, sens, _ in R:
                if seed in EVAL and p(cond, n):
                    for m in SENS_M:
                        if m in sens and s in sens[m]:
                            per[m][(cond, seed)] = sens[m][s]
            for m in SENS_M:
                mv[m] = float(np.mean(list(per[m].values()))) if per[m] else float("nan")
            ks = sorted(set(per["AMDE"]) & set(per["Flood-k15-d60"]))
            if not ks:
                continue
            d = np.array([per["AMDE"][k] - per["Flood-k15-d60"][k] for k in ks])
            lo, hi = boot_ci(d)
            tm = float(np.mean([sens["_truth"][s] for cond, n, seed, _, sens, _ in R if seed in EVAL and p(cond, n) and sens.get("_truth")]))
            S["index_sens"][f"{g}|{s}"] = dict(means=mv, d=float(d.mean()), lo=lo, hi=hi, n=len(d), truth=tm, rel=float(d.mean() / tm))
            row([g, s, f"{tm:.3f}"] + [f"{mv[m]:.4f}" for m in SENS_M] + [f"{d.mean():+.4f}", f"[{lo:+.4f}, {hi:+.4f}]", f"{d.mean() / tm:+.3f}"])
    emit()


def sec_dec(R, S):
    emit("## 5  加性层对照分解（指数 MAE；与主表同一口径；回合配对 bootstrap 95% CI；种子 21–40）")
    emit()
    emit("项：A = AMDE − orComp（分量内传播：混合与传输延迟）；B = orComp − orEMA（分区间分配）；C = orEMA − orNow（遗忘滞后）；D = orNow（非加性层与原语残差）")
    emit()
    S["dec"] = {}
    row(["组", "AMDE", "orComp", "orEMA", "orNow", "A", "B", "C", "D", "Flood*"])
    row(["---"] * 10)
    for g, p in EG:
        vs = [val(R, p, m, 5, EVAL) for m in DEC]
        ks = sorted(set.intersection(*[set(v) for v in vs]))
        if not ks:
            continue
        X = np.array([[v[k] for k in ks] for v in vs])
        terms = [X[0] - X[1], X[1] - X[2], X[2] - X[3], X[3]]
        cis = [boot_ci(t) for t in terms]
        fl = mean(R, p, "Flood-k15-d60", 5, EVAL)
        S["dec"][g] = dict(m=X.mean(1).tolist(), terms=[float(t.mean()) for t in terms], ci=cis, flood=fl, n=len(ks))
        row([g] + [f"{x:.4f}" for x in X.mean(1)] + [f"{t.mean():+.4f} [{c[0]:+.4f}, {c[1]:+.4f}]" for t, c in zip(terms, cis)] + [f"{fl:.4f}"])
    emit()


def sec_phase(R, S):
    emit("## 6  分阶段误差（指数 MAE；全局真值 / 可观测真值；种子 21–40）")
    emit()
    S["phase"] = {}
    row(["组", "阶段", "轮占比"] + PH_M)
    row(["---"] * (3 + len(PH_M)))
    for g, p in EG:
        tot = {m: np.zeros((2, 13)) for m in PH_M}
        for cond, n, seed, acc, _, _ in R:
            if seed in EVAL and p(cond, n):
                for m in PH_M:
                    if m in acc:
                        tot[m] += np.array(acc[m])
        nr = tot["AMDE"][:, 12].sum()
        if nr == 0:
            continue
        for ph, lab in ((0, "连通"), (1, "分区")):
            fr = tot["AMDE"][ph, 12] / nr
            cl = []
            for m in PH_M:
                v = tot[m][ph]
                a, c = v[5] / max(v[12], 1), v[11] / max(v[12], 1)
                cl.append(f"{a:.4f}/{c:.4f}")
                S["phase"][f"{g}|{lab}|{m}"] = dict(mae=a, cmae=c)
            S["phase"][f"{g}|{lab}|frac"] = float(fr)
            row([g, lab, f"{fr:.2f}"] + cl)
    emit()


def sec_comp(R, S, best):
    emit("## 7  分量 MAE 均值（种子 21–40；全局真值 / 可观测真值）")
    emit()
    ms = MAIN + sorted({best[f][g] for f in best for g in best[f]}) + ["Central", "AMDE-orComp"]
    S["comp"] = {}
    row(["组", "方法"] + KN)
    row(["---"] * 8)
    for g, p in EG:
        for m in ms:
            cl = []
            for k in range(6):
                a, c = mean(R, p, m, k, EVAL), mean(R, p, m, 6 + k, EVAL)
                S["comp"][f"{g}|{m}|{KN[k]}"] = dict(mae=a, cmae=c)
                cl.append(f"{a:.4f}/{c:.4f}")
            if cl[0] != "nan/nan":
                row([g, m] + cl)
    emit()


def main():
    d, out = sys.argv[1], sys.argv[2]
    os.makedirs(out, exist_ok=True)
    runs = load_runs(d)
    with Pool(6) as p:
        R = p.map(ep, runs)
    methods = sorted({m for r in R for m in r[3]})
    S = {}
    emit("# TCYB 第 3 轮：按规模选参、可观测真值、指数构造敏感性与对照分解")
    emit()
    best = sec_select(R, S, methods)
    sec_main(R, S, best)
    sec_truth(R, S)
    sec_sens(R, S)
    sec_dec(R, S)
    sec_phase(R, S)
    sec_comp(R, S, best)
    open(os.path.join(out, "review9.md"), "w").write("\n".join(OUT) + "\n")
    json.dump(S, open(os.path.join(out, "review9.json"), "w"), indent=1, ensure_ascii=False, default=float)
    print("\n".join(OUT))


if __name__ == "__main__":
    main()
