"""
第五轮（面向 IEEE TCYB）：剩余误差的来源与年龄 / 分区感知加性层。

1. 理想化对照分解：AMDE、AMDE-orEMA（加性层换成全局理想指数平均，同 γ）、AMDE-orNow（本轮全局精确和）与 Flooding，
   按连通（UAV 图 1 个分量）与分区阶段分开（逐轮误差，t ≥ 30 s）。
2. 加性层信息年龄（nodes 的特征 f1 = t − 平均注入时刻）。
3. 混合权重诊断（_leak.csv 的 MIX 行）：有效样本量 / 本分量计入个体数、按跳数的权重与均匀权重。
4. 变体：AMDE-hold（分区保持）、AMDE-TP1（轨迹参数注入）、AMDE-TP1-hold、AMDE-PI-hold 与 AMDE 的配对比较（分量与指数，Holm）。
5. 一致性：本次 AMDE 与 v2（sweep6）逐回合指数误差的最大差。

数据：sweep9（主研究设计 400 回合）。用法：python3 -I Tools/est_review7.py <sweep9_dir> <out_dir> [<sweep6_dir>]
"""
import csv
import glob
import gzip
import json
import os
import sys
from collections import defaultdict
from multiprocessing import Pool

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from est_experiments import load_runs, opn, COMP  # noqa: E402
from est_review2 import holm, wil, load_agg, boot_ci  # noqa: E402

PH_M = ["AMDE", "AMDE-hold", "AMDE-TP1", "AMDE-TP1-hold", "AMDE-PI-hold", "AMDE-orEMA", "AMDE-orNow", "Flooding"]
VAR = ["AMDE-hold", "AMDE-TP1", "AMDE-TP1-hold", "AMDE-PI-hold"]
GROUPS = [("N=6", lambda m: m["n"] == 6), ("N=12", lambda m: m["n"] == 12 and m["cond"] in ("E1", "E6")),
          ("N=12 all", lambda m: m["n"] == 12 and not m["cond"].endswith("g")), ("N=24", lambda m: m["n"] == 24 and m["cond"] in ("E1", "E6")),
          ("N=48", lambda m: m["n"] == 48)]
OUT = []


def emit(s=""):
    OUT.append(s)


def row(c):
    emit("| " + " | ".join(str(x) for x in c) + " |")


def ep_phase(meta):
    """单回合：各方法按阶段（连通 / 分区）的逐轮误差和与轮数。"""
    acc = defaultdict(lambda: np.zeros((2, 7)))
    with opn(meta["summary"]) as fh:
        for r in csv.DictReader(fh):
            if float(r["t"]) < 30 or r["method"] not in PH_M:
                continue
            ph = 0 if int(r["ncomp"]) <= 1 else 1
            v = acc[r["method"]][ph]
            for k in range(6):
                v[k] += float(r[f"mae{k}"])
            v[6] += 1
    aoi = []
    if os.path.exists(meta["nodes"]) or os.path.exists(meta["nodes"] + ".gz"):
        with opn(meta["nodes"]) as fh:
            next(fh)
            for i, ln in enumerate(fh):
                if i % 7:
                    continue
                p = ln.split(",")
                if float(p[0]) >= 30:
                    aoi.append(float(p[27]))
    mix = []
    lp = meta["summary"].replace("_summary.csv", "_leak.csv")
    if os.path.exists(lp) or os.path.exists(lp + ".gz"):
        seen = set()
        with opn(lp) as fh:
            for ln in fh:
                if ",MIX," not in ln:
                    continue
                p = ln.strip().split(",")
                if (p[0], p[2]) in seen:
                    continue
                seen.add((p[0], p[2]))
                mix.append([float(x) for x in p[3:]])
    return meta["cond"], meta["n"], {m: v.tolist() for m, v in acc.items()}, aoi, mix


def sec_phase(R, S):
    emit("## 1  理想化对照分解（逐轮平均误差，t ≥ 30 s；连通 = UAV 通信图只有 1 个分量）")
    emit()
    emit("orEMA：加性层换成全局理想的指数平均（相同遗忘率，无分区、无混合误差）；orNow：换成本轮全局精确和（再去掉指数平均滞后）。")
    emit()
    S["phase"] = {}
    row(["组", "阶段", "轮占比"] + [f"{m} 运动/空间/指数" for m in PH_M])
    row(["---"] * (3 + len(PH_M)))
    for g, pred in GROUPS:
        tot = {m: np.zeros((2, 7)) for m in PH_M}
        for cond, n, acc, _, _ in R:
            if not pred(dict(cond=cond, n=n)):
                continue
            for m in PH_M:
                if m in acc:
                    tot[m] += np.array(acc[m])
        nr = tot["AMDE"][:, 6].sum()
        if nr == 0:
            continue
        for ph, lab in ((0, "连通"), (1, "分区"), (2, "全部")):
            cells = []
            for m in PH_M:
                v = tot[m].sum(0) if ph == 2 else tot[m][ph]
                mm = v[:6] / max(v[6], 1)
                cells.append(f"{mm[0]:.3f} / {mm[1]:.3f} / {mm[5]:.4f}")
                S["phase"][f"{g}|{lab}|{m}"] = dict(motion=mm[0], space=mm[1], safety=mm[2], topology=mm[3], task=mm[4], sci=mm[5])
            frac = 1.0 if ph == 2 else tot["AMDE"][ph, 6] / nr
            S["phase"][f"{g}|{lab}|frac"] = frac
            row([g, lab, f"{frac:.2f}"] + cells)
    emit()


def sec_aoi_mix(R, S):
    emit("## 2  加性层信息年龄与混合权重")
    emit()
    row(["组", "AoI 中位 (s)", "AoI p10–p90", "ESS/分量计入数 中位", "自身权重", "一跳", "两跳", "≥三跳", "不可达", "不可达（均匀）"])
    row(["---"] * 10)
    S["aoi_mix"] = {}
    for g, pred in GROUPS:
        A, X = [], []
        for cond, n, _, aoi, mix in R:
            if pred(dict(cond=cond, n=n)):
                A += aoi
                X += mix
        if not A:
            continue
        A = np.array(A)
        r = dict(aoi_med=float(np.median(A)), aoi_p10=float(np.percentile(A, 10)), aoi_p90=float(np.percentile(A, 90)))
        cells = [f"{r['aoi_med']:.1f}", f"{r['aoi_p10']:.1f}–{r['aoi_p90']:.1f}"]
        if X:
            X = np.array(X)  # ess, nc, w0..w3, wun, c1, c2, c3, cun
            tot = X[:, 7:11].sum(1) + 1
            r.update(ess_ratio=float(np.median(X[:, 0] / np.maximum(X[:, 1], 1))), w=X[:, 2:7].mean(0).tolist(),
                     un_uniform=float((X[:, 10] / tot).mean()))
            cells += [f"{r['ess_ratio']:.2f}"] + [f"{w:.3f}" for w in r["w"]] + [f"{r['un_uniform']:.3f}"]
        else:
            cells += ["—"] * 7
        S["aoi_mix"][g] = r
        row([g] + cells)
    emit()


def sec_variants(V, S):
    emit("## 3  年龄 / 分区感知变体与 AMDE 的配对比较（E1/E6 合并 + N=12 全部条件；差值 = 变体 − AMDE，p 为 Holm 校正）")
    emit()
    keys = ["mae_SCI", "mae_motion", "mae_space", "mae_safety", "mae_topology", "bytes"]
    cells_def = [("N=6", lambda c, n: n == 6), ("N=12", lambda c, n: n == 12 and not c.endswith("g")),
                 ("N=24", lambda c, n: n == 24 and not c.endswith("g")), ("N=48", lambda c, n: n == 48)]
    tests, rows = [], []
    for g, pred in cells_def:
        for m in VAR:
            for k in keys[:5]:
                x, y = [], []
                for (c, n, mm), d in V.items():
                    if mm != m or not pred(c, n):
                        continue
                    ref = V.get((c, n, "AMDE"), {})
                    for s, r in d.items():
                        if s in ref and r[k] == r[k]:
                            x.append(r[k]); y.append(ref[s][k])
                x, y = np.array(x), np.array(y)
                if len(x) < 5:
                    continue
                tests.append((g, m, k, x, y, wil(x, y)))
    adj = holm([t[5] for t in tests])
    S["variants"] = []
    row(["组", "变体", "量", "AMDE", "变体", "差值", "95% CI", "p_Holm"])
    row(["---"] * 8)
    for t, p in zip(tests, adj):
        d = t[3] - t[4]
        lo, hi = boot_ci(d)
        S["variants"].append(dict(group=t[0], m=t[1], key=t[2], ref=float(t[4].mean()), v=float(t[3].mean()), d=float(d.mean()), lo=lo, hi=hi, p=p))
        row([t[0], t[1], t[2], f"{t[4].mean():.4f}", f"{t[3].mean():.4f}", f"{d.mean():+.4f}", f"[{lo:+.4f}, {hi:+.4f}]", f"{p:.3g}"])
    emit()


def sec_consistency(V, d6, S):
    if not d6:
        return
    V6 = load_agg(d6)
    diff = []
    for (c, n, m), d in V.items():
        if m != "AMDE":
            continue
        for s, r in d.items():
            r6 = V6.get((c, n, m), {}).get(s)
            if r6:
                diff.append(abs(r["mae_SCI"] - r6["mae_SCI"]))
    S["consistency"] = dict(k=len(diff), max=float(max(diff)) if diff else None)
    emit(f"## 4  一致性：本次 AMDE 与 v2（sweep6）逐回合指数 MAE 的最大绝对差 = {S['consistency']['max']}（{len(diff)} 回合）")
    emit()


def main():
    d, out = sys.argv[1], sys.argv[2]
    d6 = sys.argv[3] if len(sys.argv) > 3 else None
    os.makedirs(out, exist_ok=True)
    runs = load_runs(d)
    with Pool(8) as p:
        R = p.map(ep_phase, runs)
    V = load_agg(d)
    S = {}
    emit("# 第五轮：剩余误差的来源与年龄 / 分区感知加性层")
    emit()
    sec_phase(R, S)
    sec_aoi_mix(R, S)
    sec_variants(V, S)
    sec_consistency(V, d6, S)
    open(os.path.join(out, "review7.md"), "w").write("\n".join(OUT) + "\n")
    json.dump(S, open(os.path.join(out, "review7.json"), "w"), indent=1, ensure_ascii=False)
    print("\n".join(OUT))


if __name__ == "__main__":
    main()
