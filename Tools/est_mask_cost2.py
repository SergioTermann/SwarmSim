"""
位置掩码的精度代价与泄露（sweep12mask：冻结设计新种子 21–40，E1/E6 × N12/24/48，共 120 集）。

方法：AMDE-atk（σ=0）与 AMDE-atk-m{500,1000,2000,3000,6000}，
      AMDE-PI 与 AMDE-PI-m{1000,3000,6000}。
- 攻击评估不影响估计，所以 AMDE-atk-m* 的估计与同 σ 的 AMDE 加掩码完全相同。
- 掩码随机数流按种子初始化，配对基准为同回合的 AMDE / AMDE-PI。

summary 与 aggregate 一律按列名读取。
用法：python3 -I Tools/est_mask_cost2.py <sweep12mask_dir> <out_dir>
前提：<sweep12mask_dir>/aggregate.csv 已由 `est_experiments.py report` 生成。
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
from est_experiments import load_runs, opn  # noqa: E402
from est_review2 import holm, wil, boot_ci  # noqa: E402

DSTAR = 420.0
NS = [12, 24, 48]
SIG_A = [0, 500, 1000, 2000, 3000, 6000]
SIG_P = [0, 1000, 3000, 6000]
NAME_A = {s: ("AMDE" if s == 0 else f"AMDE-atk-m{s}") for s in SIG_A}
NAME_P = {s: ("AMDE-PI" if s == 0 else f"AMDE-PI-m{s}") for s in SIG_P}
LEAK_A = {s: ("AMDE-atk" if s == 0 else f"AMDE-atk-m{s}") for s in SIG_A}
ALL_M = set(NAME_A.values()) | set(NAME_P.values())
TAUS = [0.05, 0.08, 0.12]
COMP = ["motion", "space", "safety", "topology", "task", "SCI"]


def auc(score, label):
    from scipy.stats import rankdata
    pos = int(label.sum())
    neg = len(label) - pos
    if pos == 0 or neg == 0:
        return float("nan")
    r = rankdata(score)
    return float((r[label].sum() - pos * (pos + 1) / 2) / (pos * neg))


def ep(meta):
    """逐回合：决策 AUC（群体均值估计的指数为得分，真值 < τ 为标签）与分阶段空间误差。"""
    sc = defaultdict(list)
    ph = defaultdict(lambda: np.zeros((2, 3)))
    with opn(meta["summary"]) as fh:
        for r in csv.DictReader(fh):
            m = r["method"]
            if float(r["t"]) < 30 or m not in ALL_M:
                continue
            tr = float(r["truth5"])
            sc[m].append((tr + float(r["bias5"]), tr))
            p = 0 if int(r["ncomp"]) <= 1 else 1
            ph[m][p] += [float(r["mae1"]), float(r["mae5"]), 1]
    a = {}
    for m, L in sc.items():
        x = np.array(L)
        a[m] = [auc(-x[:, 0], x[:, 1] < tau) for tau in TAUS]
    return meta["cond"], int(meta["n"]), int(meta["seed"]), a, {m: v.tolist() for m, v in ph.items()}


def load_leak(d):
    """泄露攻击：hops ≥ 2 的目标（−1 不连通、0/1 已知）。返回 {(n, 方法, 跳数≤4): [(err_or, err_c)]}。"""
    D = defaultdict(list)
    for f in glob.glob(os.path.join(d, "*_leak.csv*")):
        n = int(os.path.basename(f).split("_n")[1].split("_")[0])
        op = gzip.open if f.endswith(".gz") else open
        with op(f, "rt") as fh:
            hdr = next(fh).strip().split(",")
            ix = {k: i for i, k in enumerate(hdr)}
            for ln in fh:
                c = ln.strip().split(",")
                if len(c) != len(hdr) or c[ix["method"]] not in LEAK_A.values():
                    continue
                h = int(c[ix["hops"]])
                if h < 2:
                    continue
                D[(n, c[ix["method"]], min(h, 4))].append((float(c[ix["err_or"]]), float(c[ix["err_c"]])))
    return {k: np.array(v) for k, v in D.items()}


def main():
    d, out = sys.argv[1], sys.argv[2]
    os.makedirs(out, exist_ok=True)
    A = {}
    for r in csv.DictReader(open(os.path.join(d, "aggregate.csv"))):
        A[(r["cond"], int(r["n"]), int(r["seed"]), r["method"])] = r
    with Pool(8) as P:
        R = P.map(ep, load_runs(d))
    LK = load_leak(d)
    S = dict(acc=[], leak=[], tests={})

    def col(n, m, k):
        ks = sorted((c, s) for (c, nn, s, mm) in A if nn == n and mm == m)
        return ks, np.array([float(A[(c, n, s, m)][k]) for c, s in ks])

    tests = []
    for fam, names, ref in (("AMDE", NAME_A, "AMDE"), ("AMDE-PI", NAME_P, "AMDE-PI")):
        for n in NS:
            rr = {(x[0], x[2]): x for x in R if x[1] == n}
            for sg, m in names.items():
                ks, sci = col(n, m, "mae_SCI")
                if not len(ks):
                    continue
                ph = np.zeros((2, 3))
                for x in rr.values():
                    if m in x[4]:
                        ph += np.array(x[4][m])
                comp = {c: float(col(n, m, f"mae_{c}")[1].mean()) for c in COMP}
                oth = max(float(np.abs(col(n, m, f"mae_{c}")[1] - col(n, ref, f"mae_{c}")[1]).max()) for c in ("motion", "safety", "topology", "task"))
                au = np.array([rr[k][3].get(m, [np.nan] * 3)[1] for k in ks if k in rr], float)
                S["acc"].append(dict(fam=fam, n=n, sigma=sg, k=len(ks), **{f"mae_{c}": v for c, v in comp.items()},
                                     space_conn=ph[0, 0] / max(ph[0, 2], 1), space_part=ph[1, 0] / max(ph[1, 2], 1),
                                     frac_part=ph[1, 2] / max(ph.sum(0)[2], 1), auc08=float(np.nanmean(au)), max_other_diff=oth))
                if sg == 0:
                    continue
                for k in ("mae_SCI", "mae_space"):
                    x, y = col(n, m, k)[1], col(n, ref, k)[1]
                    tests.append((fam, n, sg, k, x - y, wil(x, y), float(y.mean())))
                a0 = np.array([rr[k][3][ref][1] for k in ks if k in rr], float)
                ok = (au == au) & (a0 == a0)
                tests.append((fam, n, sg, "auc08", au[ok] - a0[ok], wil(au[ok], a0[ok]), float(a0[ok].mean())))
    adj = holm([t[5] for t in tests])
    for t, p in zip(tests, adj):
        lo, hi = boot_ci(t[4])
        S["tests"][f"{t[0]}|{t[1]}|{t[2]}|{t[3]}"] = dict(ref=t[6], d=float(t[4].mean()), rel=float(t[4].mean() / t[6]), lo=lo, hi=hi, p_holm=float(p), k=len(t[4]))
    for n in NS:
        for h in (2, 3, 4):
            for sg, m in LEAK_A.items():
                a = LK.get((n, m, h))
                if a is None or not len(a):
                    continue
                S["leak"].append(dict(n=n, hops=h, sigma=sg, k=len(a), med_or=float(np.median(a[:, 0]) / DSTAR), med_c=float(np.median(a[:, 1]) / DSTAR),
                                      p_or=float((a[:, 0] < DSTAR).mean()), p_c=float((a[:, 1] < DSTAR).mean()), win=float((a[:, 0] < a[:, 1]).mean())))
    json.dump(S, open(os.path.join(out, "maskcost2.json"), "w"), indent=1)
    write_tex(S, out)
    write_md(S, out)


def get(S, key, **kw):
    for r in S[key]:
        if all(r[k] == v for k, v in kw.items()):
            return r
    return None


def write_tex(S, out):
    T = S["tests"]
    L = [r"\begin{tabular}{@{}rr|ccc|cccc|cc@{}}", r"\toprule",
         r" & & \multicolumn{3}{c|}{Leakage, 2 hops} & \multicolumn{4}{c|}{AMDE} & \multicolumn{2}{c}{AMDE-PI} \\",
         r"$N$ & $\sigma/d^\star$ & Within $d^\star$ & Win & Median & Index & Space & Space, conn. & AUC & Index & Space \\", r"\midrule"]
    for n in NS:
        for sg in SIG_A:
            lk = get(S, "leak", n=n, hops=2, sigma=sg)
            a = get(S, "acc", fam="AMDE", n=n, sigma=sg)
            if a is None:
                continue
            p = get(S, "acc", fam="AMDE-PI", n=n, sigma=sg) if sg in SIG_P else None

            def rel(fam, k, base):
                if sg == 0:
                    return f"{base:.3f}" if k == "mae_space" else f"{base:.4f}"
                t = T[f"{fam}|{n}|{sg}|{k}"]
                mark = "" if t["p_holm"] < 0.05 else r"$^{\circ}$"
                return (f"{base:.3f} ({100 * t['rel']:+.0f}\\%)" if k == "mae_space" else f"{base:.4f}") + mark

            au = f"{a['auc08']:.3f}"
            if sg:
                t = T[f"AMDE|{n}|{sg}|auc08"]
                au += "" if t["p_holm"] < 0.05 else r"$^{\circ}$"
            cells = [str(n) if sg == 0 else "", f"{sg / DSTAR:.1f}",
                     f"{lk['p_or']:.2f}" if lk else "--", f"{lk['win']:.2f}" if lk else "--", f"{lk['med_or']:.1f}" if lk else "--",
                     rel("AMDE", "mae_SCI", a["mae_SCI"]), rel("AMDE", "mae_space", a["mae_space"]), f"{a['space_conn']:.3f}", au,
                     rel("AMDE-PI", "mae_SCI", p["mae_SCI"]) if p else "", rel("AMDE-PI", "mae_space", p["mae_space"]) if p else ""]
            L.append(" & ".join(cells) + r" \\")
        if L[-1] != r"\midrule":
            L.append(r"\midrule")
    if L[-1] == r"\midrule":
        L.pop()
    L += [r"\bottomrule", r"\end{tabular}"]
    open(os.path.join(out, "tab_maskcost.tex"), "w").write("\n".join(L) + "\n")


def write_md(S, out):
    T = S["tests"]
    o = ["# 位置掩码的精度代价与泄露（sweep12mask，种子 21–40，E1/E6 合并）", "",
         f"Holm 族：{len(T)} 项（{{index, space, AUC τ=0.08}} × σ × N × {{AMDE, AMDE-PI}}）。差值 = 加掩码 − 同回合无掩码。", ""]
    o.append("| 族 | N | σ/d* | k | 指数 MAE | 空间 MAE | 连通 / 分区空间 MAE | 其他分量最大差 | AUC | Δ指数 [CI] p | Δ空间 [CI] p | ΔAUC [CI] p |")
    o.append("|" + "---|" * 12)
    for r in S["acc"]:
        c = [r["fam"], r["n"], f"{r['sigma'] / DSTAR:.1f}", r["k"], f"{r['mae_SCI']:.4f}", f"{r['mae_space']:.4f}",
             f"{r['space_conn']:.3f} / {r['space_part']:.3f}", f"{r['max_other_diff']:.1e}", f"{r['auc08']:.4f}"]
        for k in ("mae_SCI", "mae_space", "auc08"):
            t = T.get(f"{r['fam']}|{r['n']}|{r['sigma']}|{k}")
            c.append(f"{t['d']:+.4f} [{t['lo']:+.4f}, {t['hi']:+.4f}] {t['p_holm']:.2g}" if t else "—")
        o.append("| " + " | ".join(str(x) for x in c) + " |")
    o += ["", "## 泄露（AMDE 加性层上界攻击；误差以 d* 为单位）", "", "| N | 跳数 | σ/d* | 样本 | 中位 攻击 | 中位 质心 | P<d* 攻击 | P<d* 质心 | 胜率 |", "|" + "---|" * 9]
    for r in S["leak"]:
        o.append(f"| {r['n']} | {'≥4' if r['hops'] == 4 else r['hops']} | {r['sigma'] / DSTAR:.1f} | {r['k']} | {r['med_or']:.2f} | {r['med_c']:.2f} | {r['p_or']:.2f} | {r['p_c']:.2f} | {r['win']:.2f} |")
    open(os.path.join(out, "maskcost2.md"), "w").write("\n".join(o) + "\n")


if __name__ == "__main__":
    main()
