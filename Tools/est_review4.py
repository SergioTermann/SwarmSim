"""
第三轮审稿补充分析（二）：次序统计量记录的源新鲜度合并（最小间距记录的源头取代 + 相对来源心跳的新鲜度）。
现为所有统计量层方法的默认设置；AMDE-noFresh 为原 TTL 最小值合并。

数据：sweep5（按主研究设计重跑的 400 个回合；所有方法共用同一丢包实现，按种子配对）。
用法：python3 -I Tools/est_review4.py <sweep5_dir> <out_dir>
前提：<sweep5_dir>/aggregate.csv 已由 est_experiments.py report 生成。
"""
import json
import os
import sys
from collections import defaultdict
from multiprocessing import Pool

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from est_experiments import load_runs  # noqa: E402
from est_review2 import COMP, N12, LABEL, boot_ci, holm, wil, tost, load_agg, paired, mean, load_mnodes, gsci  # noqa: E402
from est_review3 import auc, round_mean, key, TAUS, BIN, TRAIN, EVAL  # noqa: E402
from est_sweep4 import decision_metrics  # noqa: E402

EPS = 1e-4
DELTA = 0.005
CELLS = [(c, 12) for c in N12] + [("E1", 6), ("E1", 24), ("E1", 48), ("E6", 6), ("E6", 24), ("E6", 48),
                                  ("E1g", 12), ("E1g", 24), ("E6g", 12), ("E6g", 24)]
TAB = ["FODAC", "PushSum", "AMDE-noFresh", "AMDE", "AMDE-PI", "Central", "Flooding"]
REF = "AMDE"
MN = ["AMDE-noFresh", "AMDE", "AMDE-PI", "FODAC", "Flooding"]
GROUPS = [("N=12", lambda m: m["n"] == 12 and m["cond"] in N12),
          ("N=24", lambda m: m["n"] == 24 and m["cond"] in ("E1", "E6")),
          ("N=48", lambda m: m["n"] == 48 and m["cond"] in ("E1", "E6"))]
OUT = []


def emit(s=""):
    OUT.append(s)


def row(cells):
    emit("| " + " | ".join(str(c) for c in cells) + " |")


def lab(c, n):
    return f"{LABEL.get(c, c)}, N={n}"


def sec_main(V, S):
    emit("## 1  指数 MAE（种子 1–20）；†/‡：Holm 校正后显著差于/优于 AMDE（配对 Wilcoxon，120 次）")
    emit()
    tests = []
    for c, n in CELLS:
        for m in TAB:
            if m == REF:
                continue
            x, y = paired(V, c, n, m, REF)
            tests.append((c, n, m, wil(x, y), float(np.mean(x - y)) if len(x) else 0.0))
    adj = holm([t[3] for t in tests])
    sig = {(t[0], t[1], t[2]): (a, t[4]) for t, a in zip(tests, adj)}
    S["main"] = {}
    row(["条件"] + TAB)
    row(["---"] * (1 + len(TAB)))
    for c, n in CELLS:
        cells = []
        for m in TAB:
            v = mean(V, c, n, m)
            s = f"{v:.4f}"
            if (c, n, m) in sig and sig[(c, n, m)][0] < 0.05:
                s += "†" if sig[(c, n, m)][1] > 0 else "‡"
            cells.append(s)
            S["main"][f"{c}|{n}|{m}"] = v
            if (c, n, m) in sig:
                S["main"][f"{c}|{n}|{m}|p"] = float(sig[(c, n, m)][0])
        row([lab(c, n)] + cells)
    emit()
    cnt = defaultdict(lambda: [0, 0])
    for (c, n, m), (a, d) in sig.items():
        if a < 0.05:
            cnt[m][0 if d > 0 else 1] += 1
    for m in TAB:
        if m != REF:
            emit(f"- {m}：AMDE 显著更准 {cnt[m][0]} 格，显著更差 {cnt[m][1]} 格（共 {len(CELLS)} 格）")
            S["main"][f"count|{m}"] = cnt[m]
    emit()

    emit("## 2  配对差值与等价性（δ = 0.005；90% CI 落在 ±δ 内即 TOST 等价；Holm 校正）")
    emit()
    pairs = [("AMDE", "AMDE-noFresh"), ("Flooding", "AMDE"), ("AMDE-PI", "AMDE"), ("FODAC", "AMDE")]
    res = []
    for a, b in pairs:
        for c, n in CELLS:
            x, y = paired(V, c, n, a, b)
            d = x - y
            res.append((a, b, c, n, d, wil(x, y), tost(d, DELTA)))
    pd_ = holm([r[5] for r in res])
    pt = holm([r[6] for r in res])
    S["pairs"] = {}
    row(["条件"] + [f"{a} − {b}" for a, b in pairs])
    row(["---"] * (1 + len(pairs)))
    k = 0
    tab = defaultdict(dict)
    summ = defaultdict(lambda: defaultdict(int))
    for i, r in enumerate(res):
        a, b, c, n, d, _, _ = r
        lo, hi = boot_ci(d, lev=90)
        eq = pt[i] < 0.05
        df = pd_[i] < 0.05
        tag = "等价" if eq and not df else ("有差异但在 δ 内" if eq else (("更大" if d.mean() > 0 else "更小") if df else "不确定"))
        summ[(a, b)][tag] += 1
        tab[(c, n)][(a, b)] = f"{d.mean():+.4f} [{lo:+.4f}, {hi:+.4f}] {tag}"
        S["pairs"][f"{a}-{b}|{c}|{n}"] = [float(d.mean()), lo, hi, tag]
    for c, n in CELLS:
        row([lab(c, n)] + [tab[(c, n)][p] for p in pairs])
    emit()
    for p in pairs:
        emit(f"- {p[0]} − {p[1]}：" + "，".join(f"{k} {v}" for k, v in summ[p].items()))
        S["pairs"][f"summary|{p[0]}-{p[1]}"] = dict(summ[p])
    emit()


def sec_comp(V, S):
    emit("## 3  分量 MAE（偏差）与字节，E1，种子 1–20")
    emit()
    S["comp"] = {}
    row(["N", "方法"] + COMP + ["字节"])
    row(["---"] * (3 + len(COMP)))
    for n in (12, 48):
        for m in ("FODAC", "AMDE-noFresh", "AMDE", "AMDE-PI", "Flooding"):
            cells = []
            for cmp in COMP:
                mv = mean(V, "E1", n, m, f"mae_{cmp}")
                bv = mean(V, "E1", n, m, f"bias_{cmp}")
                cells.append(f"{mv:.3f} ({bv:+.3f})")
                S["comp"][f"{n}|{m}|{cmp}"] = [mv, bv]
            by = mean(V, "E1", n, m, "bytes")
            S["comp"][f"{n}|{m}|bytes"] = by
            row([n, m] + cells + [f"{by:.0f}"])
    emit()


def worker(meta):
    M = load_mnodes(meta)
    r = dict(cond=meta["cond"], n=meta["n"], seed=meta["seed"], auc={}, dm={}, zero={}, age={}, sci={}, sub={})
    D = {}
    for m in MN:
        if m in M:
            x = M[m]
            k = x["t"] >= 30
            D[m] = {kk: v[k] for kk, v in x.items()}
    A = D["AMDE"]
    u, idx, cnt = np.unique(A["t"], return_index=True, return_counts=True)
    r["rounds"] = dict(t=u.tolist(), truth=A["truth"][idx].tolist(), nv=cnt.tolist())
    for m, x in D.items():
        r["auc"][m] = [auc(-x["est"][:, 5], x["truth"][:, 5] < tau) for tau in TAUS]
        r["dm"][m] = decision_metrics(x, 0.08)[:2]
        r["sci"][m] = round_mean(x["t"], np.abs(x["est"][:, 5] - x["truth"][:, 5]))
        if m.startswith("AMDE") or m.startswith("FODAC"):
            z = (x["est"][:, 2] < 1e-3) & (x["truth"][:, 2] > 0.05)
            r["zero"][m] = float(z.mean())
            r["age"][m] = [float(np.median(x["aux"][z])) if z.any() else float("nan"), float(np.median(x["aux"][~z & (x["aux"] >= 0)]))]
        elif m == "Flooding":
            r["zero"][m] = float(((x["est"][:, 2] < 1e-3) & (x["truth"][:, 2] > 0.05)).mean())
    # 分量替换：AMDE 的 safety ← 真值 / Flooding
    F = D["Flooding"]
    ka, kf = key(A["t"], A["node"]), key(F["t"], F["node"])
    o = np.argsort(kf)
    pos = np.clip(np.searchsorted(kf[o], ka), 0, len(kf) - 1)
    ok = kf[o][pos] == ka
    EA, TA, EF, tt = A["est"][ok, :5], A["truth"][ok], F["est"][o[pos[ok]], :5], A["t"][ok]
    r["sub"]["base"] = round_mean(tt, np.abs(gsci(EA, EPS) - TA[:, 5]))
    r["sub"]["flood"] = round_mean(tt, np.abs(gsci(EF, EPS) - TA[:, 5]))
    for dn, src in (("truth", TA[:, :5]), ("Flooding", EF)):
        X = EA.copy()
        X[:, 2] = src[:, 2]
        r["sub"][dn] = round_mean(tt, np.abs(gsci(X, EPS) - TA[:, 5]))
    X = EF.copy()
    X[:, 2] = TA[:, 2]
    r["sub"]["flood_truth"] = round_mean(tt, np.abs(gsci(X, EPS) - TA[:, 5]))
    return r


def sec_nodes(R, S):
    emit("## 4  逐机分析（N=12 十个条件、N=24/48 的 E1 与 E6）")
    emit()
    S["nodes"] = {}
    emit("**表 4-1  安全分量被置零（估计 < 0.001 而真值 > 0.05）的机·轮占比；置零时与其余时刻最小间距记录年龄中位数（s）**")
    emit()
    row(["组"] + [m for m in MN])
    row(["---"] * (1 + len(MN)))
    for g, p in GROUPS:
        rs = [r for r in R if p(r)]
        cells = []
        for m in MN:
            z = np.mean([r["zero"][m] for r in rs])
            if m in rs[0]["age"]:
                a0 = np.nanmedian([r["age"][m][0] for r in rs])
                a1 = np.nanmedian([r["age"][m][1] for r in rs])
                cells.append(f"{z:.3f} ({a0:.1f} / {a1:.1f})")
                S["nodes"][f"zero|{g}|{m}"] = [float(z), float(a0), float(a1)]
            else:
                cells.append(f"{z:.3f}")
                S["nodes"][f"zero|{g}|{m}"] = [float(z)]
        row([g] + cells)
    emit()
    emit("**表 4-2  AUC（估计指数检测真值 < τ）与 τ = 0.08 时的漏报率 / 误报率；种子 1–20**")
    emit()
    row(["组", "τ"] + MN)
    row(["---"] * (2 + len(MN)))
    for g, p in GROUPS:
        rs = [r for r in R if p(r)]
        for ti, tau in enumerate(TAUS):
            cells = []
            for m in MN:
                a = np.array([r["auc"][m][ti] for r in rs], float)
                a = a[~np.isnan(a)]
                cells.append(f"{a.mean():.3f}")
                S["nodes"][f"auc|{g}|{tau}|{m}"] = float(a.mean())
            row([g, tau] + cells)
        cells = []
        for m in MN:
            dm = np.array([r["dm"][m] for r in rs])
            cells.append(f"{dm[:, 0].mean():.3f} / {dm[:, 1].mean():.3f}")
            S["nodes"][f"dm|{g}|{m}"] = dm.mean(0).tolist()
        row([g, "漏报/误报 τ=0.08"] + cells)
    emit()
    emit("**表 4-3  AUC 配对差值（AMDE − 参照），回合 bootstrap 95% CI**")
    emit()
    row(["组", "τ", "− AMDE-noFresh", "− Flooding", "− FODAC"])
    row(["---"] * 5)
    for g, p in GROUPS:
        rs = [r for r in R if p(r)]
        for ti, tau in enumerate(TAUS):
            cells = []
            for ref in ("AMDE-noFresh", "Flooding", "FODAC"):
                d = np.array([r["auc"]["AMDE"][ti] - r["auc"][ref][ti] for r in rs], float)
                d = d[~np.isnan(d)]
                lo, hi = boot_ci(d)
                cells.append(f"{d.mean():+.3f} [{lo:+.3f}, {hi:+.3f}]")
                S["nodes"][f"aucdiff|{g}|{tau}|{ref}"] = [float(d.mean()), lo, hi]
            row([g, tau] + cells)
    emit()
    # 时间剖面先验（训练种子 1–5，评估 6–20）
    emit("**表 4-4  与时间剖面先验 Const-t 的比较（评估种子 6–20；Const-t 由本数据集训练种子 1–5 构造）：指数 MAE 与 τ=0.08 的 AUC**")
    emit()
    prof = {}
    by = defaultdict(list)
    for r in R:
        if r["seed"] in TRAIN:
            by[(r["cond"], r["n"])].append(r)
    for ck, rs in by.items():
        t = np.concatenate([r["rounds"]["t"] for r in rs])
        v = np.concatenate([np.array(r["rounds"]["truth"])[:, 5] for r in rs])
        bins = defaultdict(list)
        for ti, vi in zip(t, v):
            bins[int(ti // BIN)].append(vi)
        prof[ck] = ({b: float(np.median(x)) for b, x in bins.items()}, float(np.median(v)))
    row(["组", "AMDE-noFresh", "AMDE", "Flooding", "Const-t", "AMDE − Const-t（95% CI）", "AUC AMDE", "AUC Const-t"])
    row(["---"] * 8)
    for g, p in GROUPS:
        rs = [r for r in R if p(r) and r["seed"] in EVAL]
        ct, au = [], []
        for r in rs:
            pf, md = prof[(r["cond"], r["n"])]
            t = np.array(r["rounds"]["t"])
            tr = np.array(r["rounds"]["truth"])[:, 5]
            pr = np.array([pf.get(int(x // BIN), md) for x in t])
            ct.append(float(np.mean(np.abs(pr - tr))))
            au.append(auc(-np.repeat(pr, r["rounds"]["nv"]), np.repeat(tr, r["rounds"]["nv"]) < 0.08))
        ct = np.array(ct)
        af = np.array([r["sci"]["AMDE"] for r in rs])
        lo, hi = boot_ci(af - ct)
        a1 = np.nanmean([r["auc"]["AMDE"][1] for r in rs])
        row([g, f"{np.mean([r['sci']['AMDE-noFresh'] for r in rs]):.4f}", f"{af.mean():.4f}", f"{np.mean([r['sci']['Flooding'] for r in rs]):.4f}",
             f"{ct.mean():.4f}", f"{(af - ct).mean():+.4f} [{lo:+.4f}, {hi:+.4f}]", f"{a1:.3f}", f"{np.nanmean(au):.3f}"])
        S["nodes"][f"constt|{g}"] = dict(amde=float(np.mean([r['sci']['AMDE-noFresh'] for r in rs])), fresh=float(af.mean()),
                                         flood=float(np.mean([r['sci']['Flooding'] for r in rs])), constt=float(ct.mean()),
                                         diff=[float((af - ct).mean()), lo, hi], auc_fresh=float(a1), auc_constt=float(np.nanmean(au)))
    emit()
    emit("**表 4-5  AMDE 的分量替换：safety ← 真值 / Flooding（种子 1–20）**")
    emit()
    row(["组", "AMDE", "Flooding", "safety ← 真值", "safety ← Flooding", "Flooding，safety ← 真值"])
    row(["---"] * 6)
    for g, p in GROUPS:
        rs = [r for r in R if p(r)]
        v = [np.mean([r["sub"][k] for r in rs]) for k in ("base", "flood", "truth", "Flooding", "flood_truth")]
        row([g] + [f"{x:.4f}" for x in v])
        S["nodes"][f"sub|{g}"] = [float(x) for x in v]
    emit()


def main():
    d, out = sys.argv[1], sys.argv[2]
    os.makedirs(out, exist_ok=True)
    V = load_agg(d)
    S = {}
    emit("# 第三轮审稿补充分析（二）：源新鲜度合并设为默认后（AMDE；AMDE-noFresh 为原 TTL 最小值合并）")
    emit()
    emit("源新鲜度合并（默认）：最小间距（以及幂迭代用的最大度）记录按来源取代——同一来源的记录以较新者为准，不论大小——"
         "且记录早于其来源的已知最新心跳 1 s 以上即作废；不增加报文字段。所有统计量层方法（FODAC、PushSum、AMDE、AMDE-PI）共用。"
         "AMDE-noFresh 为原 TTL 最小值合并。")
    emit()
    sec_main(V, S)
    sec_comp(V, S)
    runs = [m for m in load_runs(d) if any(p(m) for _, p in GROUPS)]
    with Pool(max(2, os.cpu_count() - 2)) as pool:
        R = pool.map(worker, runs, chunksize=1)
    sec_nodes(R, S)
    open(os.path.join(out, "review4.md"), "w").write("\n".join(OUT) + "\n")
    json.dump(S, open(os.path.join(out, "review4.json"), "w"), indent=1, ensure_ascii=False, default=float)
    print("->", os.path.join(out, "review4.md"))


if __name__ == "__main__":
    main()
