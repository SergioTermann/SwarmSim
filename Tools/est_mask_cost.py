"""
位置掩码的精度代价（离线，sweep8/base；E1/E6 × N12/24/48 × 种子 1–10；与 AMDE 同回合配对）。
用法：
  python3 -I Tools/est_mask_cost.py <repo> <sweep8/base> <ep.json>                 # 逐回合 AUC 与分阶段空间误差
  python3 -I Tools/est_mask_cost.py <repo> <sweep8/base> <ep.json> analyze <tex> <json>  # 配对检验与表格
泄露指标取自 Saved/exp/r6/review6.json（est_review6.py 的加性层上界攻击）。
"""
import csv, glob, json, os, sys
from collections import defaultdict
from multiprocessing import Pool
import numpy as np
sys.path.insert(0, sys.argv[1] + "/Tools")
from est_experiments import load_runs, opn  # noqa
from est_review2 import holm, wil, boot_ci, load_agg  # noqa
D = sys.argv[2]
MS = ["AMDE", "AMDE-atk-m1000", "AMDE-atk-m3000"]
TAUS = [0.05, 0.08, 0.12]
def auc(score, label):
    from scipy.stats import rankdata
    pos = int(label.sum()); neg = len(label) - pos
    if pos == 0 or neg == 0: return float("nan")
    r = rankdata(score); return float((r[label].sum() - pos*(pos+1)/2)/(pos*neg))
def ep(meta):
    sc = defaultdict(list); ph = defaultdict(lambda: np.zeros((2, 3)))
    with opn(meta["summary"]) as fh:
        for r in csv.DictReader(fh):
            t = float(r["t"]); m = r["method"]
            if t < 30 or m not in MS: continue
            tr = float(r["truth5"]); sc[m].append((tr + float(r["bias5"]), tr))
            p = 0 if int(r["ncomp"]) <= 1 else 1
            ph[m][p] += [float(r["mae1"]), float(r["mae5"]), 1]
    a = {m: [auc(-np.array(L)[:, 0], np.array(L)[:, 1] < tau) for tau in TAUS] for m, L in sc.items()}
    return meta["cond"], meta["n"], meta["seed"], a, {m: v.tolist() for m, v in ph.items()}
def collect():
    metas = load_runs(D)
    with Pool(8) as P: R = P.map(ep, metas)
    json.dump(R, open(sys.argv[3], "w"))
    print(len(R), "episodes")


# ---------------------------------------------------------------- 第二步：配对检验与 LaTeX 表
def analyze(root, epj, out_tex, out_json):
    R = json.load(open(epj))
    A = {}
    for r in csv.DictReader(open(os.path.join(root, "Saved/exp/sweep8/base/aggregate.csv"))):
        A[(r["cond"], int(r["n"]), int(r["seed"]), r["method"])] = r
    L6 = json.load(open(os.path.join(root, "Saved/exp/r6/review6.json")))["leak"]
    LK = {0: "AMDE-atk", 1000: "AMDE-atk-m1000", 3000: "AMDE-atk-m3000"}
    MSG = [("AMDE", 0), ("AMDE-atk-m1000", 1000), ("AMDE-atk-m3000", 3000)]
    ks = [(c, s) for c in ("E1", "E6") for s in range(1, 11)]
    col = lambda n, m, k: np.array([float(A[(c, n, s, m)][k]) for c, s in ks])
    rows, tests = [], []
    for n in (12, 24, 48):
        rr = sorted([x for x in R if x[1] == n], key=lambda x: (x[0], x[2]))
        for m, sg in MSG:
            ph = np.zeros((2, 3))
            for x in rr:
                ph += np.array(x[4][m])
            lk = L6[f"{n}|2|{LK[sg]}"]
            rows.append(dict(n=n, sigma=sg, sci=col(n, m, "mae_SCI").mean(), space=col(n, m, "mae_space").mean(),
                             space_conn=ph[0, 0] / ph[0, 2], space_part=ph[1, 0] / ph[1, 2], p_or=lk["p_or"], win=lk["win"],
                             other=max(float(np.abs(col(n, m, k) - col(n, "AMDE", k)).max()) for k in ("mae_motion", "mae_safety", "mae_topology", "mae_task"))))
            if not sg:
                continue
            for k in ("mae_SCI", "mae_space"):
                x, y = col(n, m, k), col(n, "AMDE", k)
                tests.append((n, sg, k, x - y, wil(x, y)))
            a = np.array([x[3][m][1] for x in rr]); a0 = np.array([x[3]["AMDE"][1] for x in rr])
            ok = (a == a) & (a0 == a0)
            tests.append((n, sg, "auc", a[ok] - a0[ok], wil(a[ok], a0[ok])))
    adj = holm([t[4] for t in tests])
    T = {}
    for t, p in zip(tests, adj):
        lo, hi = boot_ci(t[3])
        T[(t[0], t[1], t[2])] = dict(d=float(t[3].mean()), lo=lo, hi=hi, p=float(p))
    L = [r"\begin{tabular}{@{}rr|cc|ccc|c@{}}", r"\toprule",
         r" & & \multicolumn{2}{c|}{Leakage, 2 hops} & \multicolumn{3}{c|}{Space MAE} & \\",
         r"$N$ & $\sigma/d^\star$ & Within $d^\star$ & Win & All & Conn. & Part. & $\Delta$ index \\", r"\midrule"]
    for i, r in enumerate(rows):
        n, sg = r["n"], r["sigma"]
        if sg:
            ts = T[(n, sg, "mae_space")]; ti = T[(n, sg, "mae_SCI")]
            sp = f"{r['space']:.3f} ({100 * ts['d'] / rows[i - (1 if sg == 1000 else 2)]['space']:+.0f}\\%)"
            di = f"$+{ti['d']:.4f}$"
        else:
            sp, di = f"{r['space']:.3f}", "--"
        L.append(f"{n if not sg else ''} & {sg / 420:.1f} & {r['p_or']:.2f} & {r['win']:.2f} & {sp} & {r['space_conn']:.3f} & {r['space_part']:.3f} & {di} \\\\")
        if sg == 3000 and n != 48:
            L.append(r"\midrule")
    L += [r"\bottomrule", r"\end{tabular}"]
    open(out_tex, "w").write("\n".join(L) + "\n")
    json.dump(dict(rows=rows, tests={f"{k[0]}|{k[1]}|{k[2]}": v for k, v in T.items()}), open(out_json, "w"), indent=1)


if __name__ == "__main__":
    if len(sys.argv) > 4 and sys.argv[4] == "analyze":
        analyze(sys.argv[1], sys.argv[3], sys.argv[5], sys.argv[6])
    else:
        collect()
