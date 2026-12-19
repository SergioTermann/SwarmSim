"""
第三轮审稿补充分析（离线，基于 sweep4 的逐机日志 _mnodes.csv）：

  A. 平凡基准：常数估计（训练种子 1–5 上真值的中位数）与时间剖面估计（同一条件、同一时刻真值的中位数），
     在评估种子 6–20 上与各方法比较指数/分量 MAE、与阈值无关的决策 AUC；
  B. 分量替换归因：把 AMDE 的某一分量换成真值或 Flooding 的估计（其余不变）后重算 SCI 误差，
     量化各分量对“AMDE − Flooding”差距与 N 增大时误差增长的贡献。

用法：python3 -I Tools/est_review3.py <sweep4_dir> <out_dir>
"""
import json
import os
import sys
from collections import defaultdict
from multiprocessing import Pool

import numpy as np
from scipy.stats import rankdata

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from est_experiments import load_runs  # noqa: E402
from est_review2 import COMP, N12, LABEL, boot_ci, holm, wil, load_mnodes, gsci  # noqa: E402

EPS = 1e-4
T0 = 30.0
TRAIN = set(range(1, 6))
EVAL = set(range(6, 21))
TAUS = [0.05, 0.08, 0.12]
BIN = 5.0
METHODS = ["Legacy", "FODAC", "PushSum", "AMDE", "AMDE-PI", "Central", "Flooding"]
# 环境变量 R3_REF 指定用哪种方法顶替“AMDE”的位置做分析（例如 AMDE-noFresh 做消融对照）
REF = os.environ.get("R3_REF", "AMDE")
if REF not in METHODS:
    METHODS.append(REF)
DONORS = ["truth", "Flooding"]
GROUPS = [("N=12", lambda m: m["n"] == 12 and m["cond"] in N12),
          ("N=24", lambda m: m["n"] == 24 and m["cond"] in ("E1", "E6")),
          ("N=48", lambda m: m["n"] == 48 and m["cond"] in ("E1", "E6"))]
OUT = []


def emit(s=""):
    OUT.append(s)


def row(cells):
    emit("| " + " | ".join(str(c) for c in cells) + " |")


def auc(score, label):
    """Mann–Whitney AUC；score 越大越倾向“应触发”"""
    pos = label.sum()
    neg = len(label) - pos
    if pos == 0 or neg == 0:
        return float("nan")
    r = rankdata(score)
    return float((r[label].sum() - pos * (pos + 1) / 2) / (pos * neg))


def round_mean(t, err):
    """逐轮先对机平均，再对轮平均（与 aggregate 的口径一致）"""
    u, inv = np.unique(t, return_inverse=True)
    s = np.bincount(inv, weights=err, minlength=len(u))
    c = np.bincount(inv, minlength=len(u))
    return float(np.mean(s / c))


def key(t, node):
    return np.round(t * 100).astype(np.int64) * 1000 + node.astype(np.int64)


def worker(meta):
    M = load_mnodes(meta)
    res = dict(tag=meta["tag"], cond=meta["cond"], n=meta["n"], seed=meta["seed"], mae={}, auc={}, sub={})
    D = {}
    for m in METHODS:
        if m not in M:
            continue
        x = M[m]
        k = x["t"] >= T0
        D[m] = {kk: v[k] for kk, v in x.items()}
    if REF != "AMDE":
        D["AMDE"] = D[REF]
    A = D["AMDE"]
    # 每轮真值与在役机数（真值对所有机相同）
    u, idx, cnt = np.unique(A["t"], return_index=True, return_counts=True)
    res["rounds"] = dict(t=u.tolist(), truth=A["truth"][idx].tolist(), nv=cnt.tolist())
    for m, x in D.items():
        err = np.abs(x["est"] - x["truth"])
        res["mae"][m] = [round_mean(x["t"], err[:, c]) for c in range(6)]
        res["auc"][m] = [auc(-x["est"][:, 5], x["truth"][:, 5] < tau) for tau in TAUS]
    # 一致性检查：真值分量的几何均值 vs 真值 SCI；AMDE 分量的几何均值 vs AMDE 的 SCI
    res["chk_truth"] = float(np.mean(np.abs(gsci(A["truth"][:, :5], EPS) - A["truth"][:, 5])))
    res["chk_amde"] = float(np.mean(np.abs(gsci(A["est"][:, :5], EPS) - A["est"][:, 5])))

    # 分量替换：AMDE 的分量 c ← 供体（真值 / Flooding 同机同轮的估计）；以及 Flooding 的分量 c ← AMDE
    F = D["Flooding"]
    ka, kf = key(A["t"], A["node"]), key(F["t"], F["node"])
    o = np.argsort(kf)
    pos = np.searchsorted(kf[o], ka)
    pos = np.clip(pos, 0, len(kf) - 1)
    ok = kf[o][pos] == ka
    fi = o[pos[ok]]
    EA, TA = A["est"][ok, :5], A["truth"][ok]
    EF = F["est"][fi, :5]
    tt = A["t"][ok]
    res["sub"]["aligned"] = float(ok.mean())
    base_a = round_mean(tt, np.abs(gsci(EA, EPS) - TA[:, 5]))
    base_f = round_mean(tt, np.abs(gsci(EF, EPS) - TA[:, 5]))
    res["sub"]["AMDE"] = base_a
    res["sub"]["Flooding"] = base_f
    for c in range(5):
        for dn, src in (("truth", TA[:, :5]), ("Flooding", EF)):
            X = EA.copy()
            X[:, c] = src[:, c]
            res["sub"][f"AMDE|{c}|{dn}"] = round_mean(tt, np.abs(gsci(X, EPS) - TA[:, 5]))
        X = EF.copy()
        X[:, c] = EA[:, c]
        res["sub"][f"Flooding|{c}|AMDE"] = round_mean(tt, np.abs(gsci(X, EPS) - TA[:, 5]))
        X = EF.copy()
        X[:, c] = TA[:, c]
        res["sub"][f"Flooding|{c}|truth"] = round_mean(tt, np.abs(gsci(X, EPS) - TA[:, 5]))
    # 全部分量换成真值以外，只保留 AMDE 的某一分量（“单独由该分量造成的误差”）
    for c in range(5):
        X = TA[:, :5].copy()
        X[:, c] = EA[:, c]
        res["sub"][f"only|{c}"] = round_mean(tt, np.abs(gsci(X, EPS) - TA[:, 5]))
    return res


def const_profiles(runs_res):
    """训练种子上每个（条件, N）的常数与时间剖面（真值中位数）"""
    P = {}
    by = defaultdict(list)
    for r in runs_res:
        if r["seed"] in TRAIN:
            by[(r["cond"], r["n"])].append(r)
    for ck, rs in by.items():
        t = np.concatenate([np.array(r["rounds"]["t"]) for r in rs])
        tr = np.concatenate([np.array(r["rounds"]["truth"]) for r in rs])
        med = np.median(tr, axis=0)
        bins = defaultdict(list)
        for ti, v in zip(t, tr[:, 5]):
            bins[int(ti // BIN)].append(v)
        prof = {b: float(np.median(v)) for b, v in bins.items()}
        P[ck] = dict(med=med, prof=prof)
    return P


def apply_const(r, P):
    p = P[(r["cond"], r["n"])]
    t = np.array(r["rounds"]["t"])
    tr = np.array(r["rounds"]["truth"])
    nv = np.array(r["rounds"]["nv"])
    prof = np.array([p["prof"].get(int(x // BIN), p["med"][5]) for x in t])
    out = {}
    out["Const"] = [float(np.mean(np.abs(p["med"][c] - tr[:, c]))) for c in range(6)]
    out["Const-t"] = out["Const"][:5] + [float(np.mean(np.abs(prof - tr[:, 5])))]
    # AUC 按机·轮展开（同一轮所有机得分相同）
    lab = np.repeat(tr[:, 5], nv)
    a_c = [auc(np.full(len(lab), -p["med"][5]), lab < tau) for tau in TAUS]
    a_t = [auc(-np.repeat(prof, nv), lab < tau) for tau in TAUS]
    return out, {"Const": a_c, "Const-t": a_t}


def sec_trivial(R, P, S):
    emit("## A：平凡基准（训练种子 1–5 定常数/时间剖面，评估种子 6–20）")
    emit()
    emit("Const：该条件（场景, N）训练回合中真值的中位数（每个分量、指数各自一个常数，对所有机、所有时刻相同）；"
         "Const-t：该条件训练回合中同一 5 s 时间窗内真值指数的中位数（知道任务脚本的时间剖面；分量仍用常数）。"
         "两者都不需要任何通信，但需要同条件的离线仿真真值。")
    emit()
    ms = METHODS + ["Const", "Const-t"]
    S["trivial"] = {}
    # 表 A-1：逐条件指数 MAE
    emit("**表 A-1  指数 MAE（评估种子 6–20 的均值）；†/‡：Holm 校正后 Const-t 显著差于/优于 AMDE（配对 Wilcoxon）**")
    emit()
    conds = [(c, 12) for c in N12] + [("E1", 24), ("E6", 24), ("E1", 48), ("E6", 48)]
    row(["条件", "N"] + ms)
    row(["---"] * (2 + len(ms)))
    tests = []
    cells_all = []
    for c, n in conds:
        rs = sorted([r for r in R if r["cond"] == c and r["n"] == n and r["seed"] in EVAL], key=lambda r: r["seed"])
        vals = {m: np.array([r["mae"][m][5] for r in rs]) for m in ms}
        for m in ("Const", "Const-t"):
            tests.append((c, n, m, wil(vals[m], vals["AMDE"]), float(np.mean(vals[m] - vals["AMDE"]))))
            lo, hi = boot_ci(vals[m] - vals["AMDE"])
            S["trivial"][f"{c}|{n}|{m}|diff"] = [float(np.mean(vals[m] - vals["AMDE"])), lo, hi]
        cells_all.append((c, n, vals))
        for m in ms:
            S["trivial"][f"{c}|{n}|{m}|sci"] = float(np.mean(vals[m]))
    adj = holm([x[3] for x in tests])
    sig = {(x[0], x[1], x[2]): (a < 0.05, x[4]) for x, a in zip(tests, adj)}
    for x, a in zip(tests, adj):
        S["trivial"][f"{x[0]}|{x[1]}|{x[2]}|p_holm"] = float(a)
    for c, n, vals in cells_all:
        cells = []
        for m in ms:
            s = f"{np.mean(vals[m]):.4f}"
            if (c, n, m) in sig and sig[(c, n, m)][0]:
                s += "†" if sig[(c, n, m)][1] > 0 else "‡"
            cells.append(s)
        row([LABEL.get(c, c), n] + cells)
    emit()
    nsig = sum(1 for v in sig.values() if v[0] and v[1] > 0)
    emit(f"Holm 校正（{len(tests)} 次）后常数/时间剖面基准显著差于 AMDE 的单元格：{nsig} / {len(tests)}。")
    emit()
    emit("Const-t − AMDE 的配对差值（bootstrap 95% CI）与 Holm 校正 p：")
    emit()
    for c, n, _ in cells_all:
        d = S["trivial"][f"{c}|{n}|Const-t|diff"]
        emit(f"- {LABEL.get(c, c)}, N={n}: {d[0]:+.4f} [{d[1]:+.4f}, {d[2]:+.4f}], p_Holm={S['trivial'][f'{c}|{n}|Const-t|p_holm']:.3g}")
    S["trivial"]["n_sig_worse"] = nsig
    S["trivial"]["n_tests"] = len(tests)
    emit()

    # 表 A-2：分组的分量 MAE
    emit("**表 A-2  分组平均的分量 MAE（评估种子 6–20）：AMDE / Flooding / Const（Const 为各分量常数）**")
    emit()
    row(["组", "方法"] + COMP)
    row(["---"] * (2 + len(COMP)))
    for gname, pred in GROUPS:
        rs = [r for r in R if pred(r) and r["seed"] in EVAL]
        for m in ("Legacy", "AMDE", "Flooding", "Const", "Const-t"):
            v = np.mean([r["mae"][m] for r in rs], axis=0)
            row([gname, m] + [f"{x:.3f}" for x in v])
            S["trivial"][f"group|{gname}|{m}"] = v.tolist()
    emit()

    # 表 A-3：AUC
    emit("**表 A-3  与阈值无关的决策质量：以估计指数为得分、真值指数 < τ 为标签的 AUC（逐机·轮，回合内计算后对回合平均；"
         "括号为回合 bootstrap 95% CI）。Const 的 AUC 恒为 0.5**")
    emit()
    row(["组", "τ", "真值<τ 占比"] + ms[:-2] + ["Const-t"])
    row(["---"] * (3 + len(ms) - 1))
    for gname, pred in GROUPS:
        rs = [r for r in R if pred(r) and r["seed"] in EVAL]
        for ti, tau in enumerate(TAUS):
            fr = np.mean([np.mean(np.array(r["rounds"]["truth"])[:, 5] < tau) for r in rs])
            cells = []
            for m in ms[:-2] + ["Const-t"]:
                a = np.array([r["auc"][m][ti] for r in rs], float)
                a = a[~np.isnan(a)]
                lo, hi = boot_ci(a)
                cells.append(f"{np.mean(a):.3f} [{lo:.3f}, {hi:.3f}]" if len(a) else "—")
                S["trivial"][f"auc|{gname}|{tau}|{m}"] = [float(np.mean(a)) if len(a) else float("nan"), lo, hi, int(len(a))]
            row([gname, tau, f"{fr:.2f}"] + cells)
    emit()
    # AMDE − Const-t 的 AUC 配对差
    emit("**表 A-4  AUC 配对差值（AMDE − Const-t、AMDE − Flooding），回合 bootstrap 95% CI**")
    emit()
    row(["组", "τ", "AMDE − Const-t", "AMDE − Flooding", "AMDE − FODAC"])
    row(["---"] * 5)
    for gname, pred in GROUPS:
        rs = [r for r in R if pred(r) and r["seed"] in EVAL]
        for ti, tau in enumerate(TAUS):
            cells = []
            for ref in ("Const-t", "Flooding", "FODAC"):
                d = np.array([r["auc"]["AMDE"][ti] - r["auc"][ref][ti] for r in rs], float)
                d = d[~np.isnan(d)]
                lo, hi = boot_ci(d)
                cells.append(f"{np.mean(d):+.3f} [{lo:+.3f}, {hi:+.3f}]")
                S["trivial"][f"aucdiff|{gname}|{tau}|{ref}"] = [float(np.mean(d)), lo, hi]
            row([gname, tau] + cells)
    emit()


def sec_sub(R, S):
    emit("## B：分量替换归因（种子 1–20）")
    emit()
    emit("对 AMDE 的逐机逐轮估计，把一个分量换成真值（oracle）或同机同轮 Flooding 的估计，其余分量不变，按 (3) 重算指数并与真值比较。"
         "“差距解释比例” = (AMDE − 替换后) / (AMDE − Flooding)。另给出只保留 AMDE 某一分量、其余为真值时的指数误差（该分量单独造成的误差），"
         "以及 Flooding 的分量换成 AMDE 后误差的增加。")
    emit()
    names = ["motion", "space", "safety", "topology", "task"]
    S["sub"] = {}
    chk = [(r["chk_truth"], r["chk_amde"], r["sub"]["aligned"]) for r in R]
    emit(f"一致性检查：真值分量几何均值与真值指数的平均绝对差 {np.mean([c[0] for c in chk]):.2e}；"
         f"AMDE 分量几何均值与其指数的平均绝对差 {np.mean([c[1] for c in chk]):.2e}；AMDE 与 Flooding 机·轮对齐比例 {np.mean([c[2] for c in chk]):.4f}。")
    emit()
    emit("**表 B-1  AMDE 指数 MAE 在单一分量替换后的值（括号为相对 AMDE 的配对变化的 bootstrap 95% CI）**")
    emit()
    row(["组", "AMDE", "Flooding"] + [f"{x} ← 真值" for x in names] + ["Flooding，safety ← 真值"])
    row(["---"] * (4 + len(names)))
    for gname, pred in GROUPS:
        rs = [r for r in R if pred(r)]
        a = np.array([r["sub"]["AMDE"] for r in rs])
        f = np.array([r["sub"]["Flooding"] for r in rs])
        cells = [f"{a.mean():.4f}", f"{f.mean():.4f}"]
        for c in range(5):
            x = np.array([r["sub"][f"AMDE|{c}|truth"] for r in rs])
            lo, hi = boot_ci(x - a)
            cells.append(f"{x.mean():.4f} ({lo:+.4f}, {hi:+.4f})")
            S["sub"][f"{gname}|{names[c]}|truth"] = [float(x.mean()), lo, hi]
        S["sub"][f"{gname}|AMDE"] = float(a.mean())
        S["sub"][f"{gname}|Flooding"] = float(f.mean())
        fs = np.array([r["sub"]["Flooding|2|truth"] for r in rs])
        S["sub"][f"{gname}|Flooding|safety|truth"] = float(fs.mean())
        dd = x = np.array([r["sub"]["AMDE|2|truth"] for r in rs]) - fs
        lo, hi = boot_ci(dd)
        S["sub"][f"{gname}|AMDEsafeT-FloodsafeT"] = [float(dd.mean()), lo, hi]
        cells.append(f"{fs.mean():.4f}（AMDE − Flooding：{dd.mean():+.4f} [{lo:+.4f}, {hi:+.4f}]）")
        row([gname] + cells)
    emit()
    emit("**表 B-2  “AMDE − Flooding”差距的解释比例：AMDE 的分量换成 Flooding 的估计（括号为回合 bootstrap 95% CI）**")
    emit()
    row(["组", "差距 AMDE − Flooding"] + [f"{x} ← Flooding" for x in names] + ["比例之和"])
    row(["---"] * (3 + len(names)))
    for gname, pred in GROUPS:
        rs = [r for r in R if pred(r)]
        a = np.array([r["sub"]["AMDE"] for r in rs])
        f = np.array([r["sub"]["Flooding"] for r in rs])
        g = a - f
        cells = [f"{g.mean():+.4f}"]
        tot = 0
        for c in range(5):
            x = np.array([r["sub"][f"AMDE|{c}|Flooding"] for r in rs])
            red = a - x
            # 比例的 bootstrap：对回合重抽样，比值取均值之比
            idx = np.random.default_rng(1).integers(0, len(rs), size=(4000, len(rs)))
            frac_bs = red[idx].mean(1) / g[idx].mean(1)
            fr = red.mean() / g.mean()
            tot += fr
            cells.append(f"{fr:.2f} ({np.percentile(frac_bs, 2.5):.2f}, {np.percentile(frac_bs, 97.5):.2f})")
            S["sub"][f"{gname}|{names[c]}|Flooding_frac"] = [float(fr), float(np.percentile(frac_bs, 2.5)), float(np.percentile(frac_bs, 97.5))]
            S["sub"][f"{gname}|{names[c]}|Flooding"] = float(x.mean())
        cells.append(f"{tot:.2f}")
        row([gname] + cells)
    emit()
    emit("**表 B-3  反向：Flooding 的一个分量换成 AMDE 的估计后指数 MAE 的增加（均值）；以及只保留 AMDE 某一分量（其余为真值）时的指数 MAE**")
    emit()
    row(["组"] + [f"Flooding[{x}←AMDE] − Flooding" for x in names] + [f"仅 {x} 为 AMDE" for x in names])
    row(["---"] * (1 + 2 * len(names)))
    for gname, pred in GROUPS:
        rs = [r for r in R if pred(r)]
        f = np.array([r["sub"]["Flooding"] for r in rs])
        c1 = [f"{np.mean([r['sub'][f'Flooding|{c}|AMDE'] for r in rs]) - f.mean():+.4f}" for c in range(5)]
        c2 = [f"{np.mean([r['sub'][f'only|{c}'] for r in rs]):.4f}" for c in range(5)]
        for c in range(5):
            S["sub"][f"{gname}|{names[c]}|rev"] = float(np.mean([r['sub'][f'Flooding|{c}|AMDE'] for r in rs]) - f.mean())
            S["sub"][f"{gname}|{names[c]}|only"] = float(np.mean([r['sub'][f'only|{c}'] for r in rs]))
        row([gname] + c1 + c2)
    emit()
    # N 增长的归因：E1/E6 上 N=12 → 48
    emit("**表 B-4  E1、E6 上 N=12 → N=48 的指数误差增长：原始 AMDE 与单一分量换成真值后的增长**")
    emit()
    row(["量", "N=12", "N=24", "N=48", "增长 12→48"])
    row(["---"] * 5)
    def g_of(n, k):
        rs = [r for r in R if r["n"] == n and r["cond"] in ("E1", "E6")]
        return np.mean([r["sub"][k] for r in rs])
    for lab, k in [("AMDE", "AMDE"), ("Flooding", "Flooding")] + [(f"AMDE，{names[c]} ← 真值", f"AMDE|{c}|truth") for c in range(5)] + \
                  [(f"AMDE，{names[c]} ← Flooding", f"AMDE|{c}|Flooding") for c in range(5)]:
        v = [g_of(n, k) for n in (12, 24, 48)]
        row([lab] + [f"{x:.4f}" for x in v] + [f"{v[2] - v[0]:+.4f}"])
        S["sub"][f"growth|{lab}"] = v
    emit()


def main():
    d, out = sys.argv[1], sys.argv[2]
    os.makedirs(out, exist_ok=True)
    runs = [m for m in load_runs(d) if m.get("size_ber", 0) == 0 and m.get("range_scale", 1) == 1
            and any(p(m) for _, p in GROUPS)]
    print(len(runs), "episodes", flush=True)
    with Pool(max(2, os.cpu_count() - 2)) as pool:
        R = pool.map(worker, runs, chunksize=1)
    P = const_profiles(R)
    for r in R:
        o, a = apply_const(r, P)
        r["mae"].update(o)
        r["auc"].update(a)
    S = {}
    emit("# 第三轮审稿补充分析：平凡基准与分量替换归因")
    emit()
    emit(f"数据：补充研究中 {len(R)} 个回合（N=12 十个条件、N=24/48 的 E1 与 E6，种子 1–20，理想链路、默认通信半径）；t ≥ 30 s。")
    emit()
    sec_trivial(R, P, S)
    sec_sub(R, S)
    sfx = "" if REF == "AMDE" else "_" + REF
    if sfx:
        OUT.insert(1, f"\n（本文件中“AMDE”指 {REF}。）")
    open(os.path.join(out, f"review3{sfx}.md"), "w").write("\n".join(OUT) + "\n")
    json.dump(S, open(os.path.join(out, f"review3{sfx}.json"), "w"), indent=1, ensure_ascii=False, default=float)
    print("->", os.path.join(out, f"review3{sfx}.md"))


if __name__ == "__main__":
    main()
