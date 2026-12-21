"""第五轮：预测式事件触发泛洪（PF）vs Flooding 的冻结设计检验

用法：python3 -I Tools/est_review10.py <sweep 目录> [--sel 1-10] [--test 21-40] [--out 结果目录]

每个信道条件子目录（ideal / mac2 / ber / n96）× 规模 × 目标（全局 mae5 / 可观测 cmae5）：
  方法族内在选点种子上取平均误差最小的网格点（保留时域 k、超时 d、拓扑时域 t），
  在检验种子上报告均值、分量、字节，并做配对 Wilcoxon（Holm 校正）与 TOST（±δ）。
"""
import sys, csv, gzip, glob, os, re, json, argparse
from collections import defaultdict
import numpy as np
from scipy import stats

FAM = {
    "Flood": r"^(Flooding|Flood-k\d+-d\d+(-t\d+)?)$",
    "PF": r"^PF-k\d+-d\d+(-t\d+)?$",
    "Flood-B512": r"^Flood-B512-k\d+-d\d+(-t\d+)?$",
    "PF-B512": r"^PF-B512-k\d+-d\d+(-t\d+)?$",
    "PF-B512-FIFO": r"^PF-B512-fifo-k\d+-d\d+(-t\d+)?$",
    "Flood-B256": r"^Flood-B256-k\d+-d\d+(-t\d+)?$",
    "PF-B256": r"^PF-B256-k\d+-d\d+(-t\d+)?$",
    "PF-B256-FIFO": r"^PF-B256-fifo-k\d+-d\d+(-t\d+)?$",
}
FAM["PFl"] = r"^PFl-k\d+-d\d+(-t\d+)?$"
FAM["PFl-B512"] = r"^PFl-B512-k\d+-d\d+(-t\d+)?$"
FAM["PFl-B256"] = r"^PFl-B256-k\d+-d\d+(-t\d+)?$"
FAM["PFl-any"] = "|".join(FAM[k] for k in ("PFl", "PFl-B512", "PFl-B256"))
FAM["Flood-any"] = "|".join(FAM[k] for k in ("Flood", "Flood-B512", "Flood-B256"))
FAM["PF-any"] = "|".join(FAM[k] for k in ("PF", "PF-B512", "PF-B256"))
FIXED = ["AMDE", "Cell-i2", "PF", "PF-r1", "PF-ns", "PF-ns-r1", "PF-e8", "PF-e50", "PF-h10", "PF-d0"]
# 比较对（PF 族, 参照族）
PAIRS = [("PF", "Flood"), ("PF-B512", "Flood-B512"), ("PF-B256", "Flood-B256"), ("PF-any", "Flood-any"),
         ("PF-B512", "PF-B512-FIFO"), ("PF-B256", "PF-B256-FIFO"),
         ("PFl", "Flood"), ("PFl-B512", "Flood-B512"), ("PFl-B256", "Flood-B256"), ("PFl-any", "Flood-any"), ("PFl-any", "PF-any")]
DELTA = 0.005


def seeds(s):
    a, b = s.split("-"); return set(range(int(a), int(b) + 1))


def load(d):
    """{(cond, n): {seed_tag: {method: vec(16)}}}，vec: mae0-5, cmae0-5, bytes"""
    G = defaultdict(dict)
    for f in sorted(glob.glob(os.path.join(d, "*_summary.csv.gz"))):
        b = os.path.basename(f)
        if not os.path.exists(f.replace("_summary.csv.gz", "_meta.json")): continue
        m = re.match(r"(E\d[^_]*)_n(\d+)_s(\d+)", b)
        per = defaultdict(lambda: np.zeros(14))
        with gzip.open(f, "rt") as fh:
            for r in csv.DictReader(fh):
                if float(r["t"]) < 30 or int(r["n"]) <= 0: continue
                v = per[r["method"]]
                for k in range(6): v[k] += float(r[f"mae{k}"]); v[6 + k] += float(r[f"cmae{k}"])
                v[12] += float(r["bytes"]); v[13] += 1
        G[int(m.group(2))][(m.group(1), int(m.group(3)))] = {k: v[:13] / v[13] for k, v in per.items()}
    return G


def holm(ps):
    o = np.argsort(ps); m = len(ps); adj = np.empty(m); run = 0
    for r, i in enumerate(o):
        run = max(run, (m - r) * ps[i]); adj[i] = min(1.0, run)
    return adj


def analyze(d, sel, test):
    G = load(d); out = []
    cond = os.path.basename(d.rstrip("/"))
    for n, eps in sorted(G.items()):
        S = [e for e in eps if e[1] in sel]; T = [e for e in eps if e[1] in test]
        if not S or not T: continue
        meths = set.intersection(*[set(eps[e]) for e in S + T])
        for tgt, col in (("global", 5), ("observable", 11)):
            best = {}
            for fam, pat in FAM.items():
                cand = [m for m in meths if re.match(pat, m)]
                if cand: best[fam] = min(cand, key=lambda m: np.mean([eps[e][m][col] for e in S]))
            rows = {}
            for fam, mb in list(best.items()) + [("fix:" + f, f) for f in FIXED if f in meths]:
                a = np.array([eps[e][mb][col] for e in T])
                c0 = 6 if col == 11 else 0
                rows[fam] = dict(method=mb, mean=float(a.mean()), sd=float(a.std(ddof=1)),
                                 comp=[float(np.mean([eps[e][mb][c0 + k] for e in T])) for k in range(5)],
                                 bytes=float(np.mean([eps[e][mb][12] for e in T])), vals=a.tolist())
            tests = []
            for f1, f0 in PAIRS:
                if f1 not in rows or f0 not in rows: continue
                a, b = np.array(rows[f1]["vals"]), np.array(rows[f0]["vals"]); dd = a - b
                p = stats.wilcoxon(a, b).pvalue if np.any(dd != 0) else 1.0
                se = dd.std(ddof=1) / np.sqrt(len(dd)); df = len(dd) - 1
                pt = max(stats.t.sf((dd.mean() + DELTA) / se, df), stats.t.cdf((dd.mean() - DELTA) / se, df)) if se > 0 else 0.0
                ci = stats.t.ppf(0.975, df) * se
                tests.append(dict(a=f1, b=f0, d=float(dd.mean()), ci=float(ci), p=float(p), p_tost=float(pt),
                                  win=int(np.sum(dd < 0)), n=len(dd)))
            out.append(dict(cond=cond, n=n, target=tgt, n_sel=len(S), n_test=len(T), rows=rows, tests=tests))
    return out


def main():
    ap = argparse.ArgumentParser(); ap.add_argument("root"); ap.add_argument("--sel", default="1-10")
    ap.add_argument("--test", default="21-40"); ap.add_argument("--out", default="")
    a = ap.parse_args()
    sel, test = seeds(a.sel), seeds(a.test)
    res = []
    subs = [os.path.join(a.root, s) for s in ("ideal", "mac2", "ber", "n96") if os.path.isdir(os.path.join(a.root, s))] or [a.root]
    for d in subs: res += analyze(d, sel, test)
    # Holm 校正：全部 PF vs Flooding 比较一起
    allt = [t for r in res for t in r["tests"]]
    if allt:
        adj = holm(np.array([t["p"] for t in allt]))
        for t, p in zip(allt, adj): t["p_holm"] = float(p)
    lines = []
    for r in res:
        lines.append(f"## {r['cond']} N={r['n']} {r['target']}  (sel {r['n_sel']}, test {r['n_test']})")
        for fam, v in r["rows"].items():
            lines.append(f"  {fam:13s} {v['method']:24s} {v['mean']:.4f}±{v['sd']:.4f} [{' '.join(f'{x:.3f}' for x in v['comp'])}] B {v['bytes']:6.0f}")
        for t in r["tests"]:
            lines.append(f"    {t['a']} − {t['b']}: {t['d']:+.4f} ±{t['ci']:.4f}  win {t['win']}/{t['n']}  p_holm {t.get('p_holm', t['p']):.3g}  TOST p {t['p_tost']:.3g}")
    txt = "\n".join(lines); print(txt)
    if a.out:
        os.makedirs(a.out, exist_ok=True)
        open(os.path.join(a.out, "pf_frozen.txt"), "w").write(txt + "\n")
        json.dump(res, open(os.path.join(a.out, "pf_frozen.json"), "w"), indent=1)


if __name__ == "__main__":
    main()
