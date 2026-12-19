#!/usr/bin/env python3
"""
由 aggregate.csv（及 est_review.py 输出的 review_summary.json）生成论文用的 LaTeX 表格。
数值全部来自实验结果，避免手抄。显著性标记：对每张表内全部 (条件, 方法≠AMDE) 的
Wilcoxon 符号秩检验做 Holm 校正，α=0.05；† 表示显著差于 AMDE，‡ 表示显著优于 AMDE。

用法：python3 -I Tools/est_paper_tables.py <aggregate.csv> <review_summary.json> <out_dir>
"""
import csv
import json
import math
import os
import statistics as st
import sys
from collections import defaultdict

import numpy as np
from scipy.stats import wilcoxon

COMPS = ["motion", "space", "safety", "topology", "task", "SCI"]
CHEAD = ["Motion", "Space", "Safety", "Topology", "Task", "SCI"]
CNAME = {"E1": "E1 Nominal", "E2c0.7": r"E2 $\beta{=}0.7$", "E2c0.5": r"E2 $\beta{=}0.5$", "E2c0.3": r"E2 $\beta{=}0.3$",
         "E2c0.2": r"E2 $\beta{=}0.2$", "E2c0.1": r"E2 $\beta{=}0.1$", "E3": "E3 Churn", "E4": "E4 Comm.\\ fault",
         "E5": "E5 Airflow", "E6": "E6 Compound", "E1g": "E1 + GE burst", "E6g": "E6 + GE burst"}
SHORT = {"E2c0.3": r"E2 $\beta{=}0.3$", "E2c0.1": r"E2 $\beta{=}0.1$", "E3": "E3", "E4": "E4", "E5": "E5", "E6": "E6"}
ORDER = ["E1", "E2c0.7", "E2c0.5", "E2c0.3", "E2c0.2", "E2c0.1", "E3", "E4", "E5", "E6"]
# 只交换汇总量的方法在前，交换个体状态的参照方法在后
AGG = ["Legacy", "FODAC", "PushSum", "AMDE", "AMDE-PI"]
STATE = ["Central", "Flooding"]
BASE = AGG + STATE
BHEAD = ["Legacy", "FODAC", "PushSum", "AMDE", "AMDE-PI", "Central", "Flooding"]
ABL = ["AMDE", "AMDE-ML", "AMDE-noRS", "AMDE-noLeak", "AMDE-fixedG", "AMDE-noTTLrec", "AMDE-noFresh", "AMDE-noProxy",
       "AMDE+Impute", "FODAC+P", "PushSum+P"]
ABL_HEAD = ["Full", "ML", "noRS", "noLeak", "fixed$\\gamma$", "noTTL", "noFresh", "noProxy", "+Impute", "FODAC+P", "PushSum+P"]
REF = "AMDE"


def lab(c, n):
    return CNAME[c] if n == 12 else f"{CNAME[c]}, $N{{=}}{n}$"


def ok(v):
    return isinstance(v, float) and v == v


def load(path):
    G = defaultdict(dict)
    for r in csv.DictReader(open(path)):
        for k, v in r.items():
            try:
                r[k] = float(v)
            except ValueError:
                pass
        G[(r["cond"], int(r["n"]))].setdefault(r["method"], {})[int(r["seed"])] = r
    return G


def mean_ci(g, m, key):
    xs = [g[m][s][key] for s in sorted(g[m]) if ok(g[m][s][key])]
    return st.mean(xs), 1.96 * st.stdev(xs) / math.sqrt(len(xs))


def ptest(g, m, key, ref=REF):
    a, b = g[m], g[ref]
    d = [a[s][key] - b[s][key] for s in sorted(set(a) & set(b)) if ok(a[s][key]) and ok(b[s][key])]
    if len(d) < 5 or not any(d):
        return 1.0, 0.0
    return float(wilcoxon(d).pvalue), st.mean(d)


def holm(ps):
    idx = np.argsort(ps)
    m = len(ps)
    adj = np.empty(m)
    run = 0.0
    for k, i in enumerate(idx):
        run = max(run, min(1.0, (m - k) * ps[i]))
        adj[i] = run
    return adj


def marks(G, cells, methods, key):
    """返回 {(cell, m): +1/-1/0} 以及 (检验数, 未校正显著数, 校正后显著数)"""
    tests = []
    for c in cells:
        for m in methods:
            if m != REF and m in G[c]:
                p, d = ptest(G[c], m, key)
                tests.append((c, m, p, d))
    adj = holm([t[2] for t in tests])
    out = {}
    for (c, m, p, d), pa in zip(tests, adj):
        out[(c, m)] = (1 if d > 0 else -1) if pa < 0.05 else 0
    return out, (len(tests), sum(t[2] < 0.05 for t in tests), int(sum(adj < 0.05)))


def fmt(mu, ci=None, sig=0, bold=False, nd=3):
    s = f"{mu:.{nd}f}"
    if bold:
        s = r"\textbf{" + s + "}"
    if ci is not None:
        s += r"{\scriptsize$\pm$" + f"{ci:.{nd}f}" + "}"
    if sig == 1:
        s += r"$^{\dagger}$"
    elif sig == -1:
        s += r"$^{\ddagger}$"
    return s


def write(od, name, L):
    open(os.path.join(od, name), "w").write("\n".join(L) + "\n")


def tab_main(G, od, log):
    cells = [(c, 12) for c in ORDER] + [("E1", n) for n in (6, 24, 48)] + [("E6", n) for n in (6, 24, 48)] \
        + [("E1g", 12), ("E1g", 24), ("E6g", 12), ("E6g", 24)]
    mk, cnt = marks(G, cells, BASE, "mae_SCI")
    log["main"] = cnt
    L = [r"\begin{tabular}{l" + "c" * len(AGG) + "|" + "c" * len(STATE) + "}", r"\toprule",
         r" & \multicolumn{%d}{c|}{Aggregate-only} & \multicolumn{%d}{c}{State-sharing reference} \\" % (len(AGG), len(STATE)),
         "Condition & " + " & ".join(BHEAD) + r" \\", r"\midrule"]
    for i, c in enumerate(cells):
        if i in (len(ORDER), len(ORDER) + 6):
            L.append(r"\midrule")
        g = G[c]
        vals = [mean_ci(g, m, "mae_SCI") for m in BASE]
        best = min(v[0] for v in vals[:len(AGG)])
        L.append(lab(*c) + " & " + " & ".join(
            fmt(v[0], v[1], mk.get((c, m), 0), bold=(m in AGG and round(v[0], 3) == round(best, 3)))
            for m, v in zip(BASE, vals)) + r" \\")
    L += [r"\bottomrule", r"\end{tabular}"]
    write(od, "tab_main.tex", L)


def tab_components(G, od):
    L = [r"\begin{tabular}{ll" + "c" * 7 + "}", r"\toprule",
         r"Scen. & Method & " + " & ".join(CHEAD) + r" & Comp.\ mean \\", r"\midrule"]
    for c in (("E1", 12), ("E1", 48)):
        g = G[c]
        for j, m in enumerate(BASE):
            a = g[m]
            cells = []
            for k in COMPS:
                mae = st.mean(a[s]["mae_" + k] for s in a)
                b = st.mean(a[s]["bias_" + k] for s in a)
                cells.append(f"{mae:.3f} ({b:+.3f})")
            cm = st.mean(st.mean(a[s]["mae_" + k] for k in COMPS[:5]) for s in a)
            cells.append(f"{cm:.3f}")
            nm = BHEAD[BASE.index(m)]
            L.append((f"$N{{=}}{c[1]}$" if j == 0 else "") + " & " + nm + " & " + " & ".join(cells) + r" \\")
            if j == len(AGG) - 1:
                L.append(r"\cmidrule(l){2-9}")
        if c[1] == 12:
            L.append(r"\midrule")
    L += [r"\bottomrule", r"\end{tabular}"]
    write(od, "tab_components.tex", L)


def tab_bytes(G, od, log):
    """E1：每轮每机平均（最大）消息字节；等预算变体的 SCI MAE 与实测字节"""
    ms = ["Legacy", "FODAC", "PushSum", "AMDE", "AMDE-PI", "Central", "Flooding"]
    ns = (6, 12, 24, 48)
    L = [r"\begin{tabular}{l" + "c" * len(ns) + "}", r"\toprule",
         "Method & " + " & ".join(f"$N{{=}}{n}$" for n in ns) + r" \\", r"\midrule",
         r"\multicolumn{%d}{l}{\emph{Mean (max) bytes per vehicle per round}} \\" % (len(ns) + 1)]
    for m in ms:
        cells = []
        for n in ns:
            a = G[("E1", n)][m]
            b = st.mean(a[s]["bytes"] for s in a)
            mx = max(a[s]["maxbytes"] for s in a)
            cells.append(f"{b:.0f} ({mx:.0f})")
        L.append(BHEAD[BASE.index(m)] + " & " + " & ".join(cells) + r" \\")
    L.append(r"\midrule")
    L.append(r"\multicolumn{%d}{l}{\emph{Byte-capped variants: SCI MAE [mean bytes]}} \\" % (len(ns) + 1))
    for b in (256, 512, 1024):
        for pre in ("AMDE", "Flood"):
            m = f"{pre}-B{b}"
            cells = []
            for n in ns:
                a = G[("E1", n)][m]
                cells.append(f"{st.mean(a[s]['mae_SCI'] for s in a):.3f} [{st.mean(a[s]['bytes'] for s in a):.0f}]")
            L.append(("AMDE" if pre == "AMDE" else "Flooding") + f", {b}\\,B & " + " & ".join(cells) + r" \\")
    L += [r"\bottomrule", r"\end{tabular}"]
    write(od, "tab_bytes.tex", L)


def tab_ablation(G, od, log):
    cells = [(c, 12) for c in ("E1", "E2c0.3", "E2c0.1", "E3", "E4", "E5", "E6")] + [("E1", 6), ("E1", 24), ("E1", 48)]
    mk, cnt = marks(G, cells, ABL, "mae_SCI")
    log["ablation"] = cnt
    L = [r"\begin{tabular}{l" + "c" * (len(ABL) - 2) + "|cc}", r"\toprule",
         "Condition & " + " & ".join(ABL_HEAD) + r" \\", r"\midrule"]
    for i, c in enumerate(cells):
        if i == 7:
            L.append(r"\midrule")
        g = G[c]
        L.append(lab(*c) + " & " + " & ".join(fmt(mean_ci(g, m, "mae_SCI")[0], None, mk.get((c, m), 0)) for m in ABL) + r" \\")
    L += [r"\bottomrule", r"\end{tabular}"]
    write(od, "tab_ablation.tex", L)


def tab_event(G, od, log):
    cells = [(c, 12) for c in ("E2c0.3", "E2c0.1", "E3", "E4", "E5", "E6")] + [("E6", n) for n in (6, 24, 48)]
    mk, cnt = marks(G, cells, BASE, "event_int30")
    log["event"] = cnt
    L = [r"\begin{tabular}{l" + "c" * len(AGG) + "|" + "c" * len(STATE) + "}", r"\toprule",
         "Condition & " + " & ".join(BHEAD) + r" \\", r"\midrule"]
    for i, c in enumerate(cells):
        if i == 6:
            L.append(r"\midrule")
        g = G[c]
        vals = [mean_ci(g, m, "event_int30")[0] for m in BASE]
        best = min(vals[:len(AGG)])
        L.append(SHORT[c[0]] + ("" if c[1] == 12 else f", $N{{=}}{c[1]}$") + " & " + " & ".join(
            fmt(v, None, mk.get((c, m), 0), bold=(m in AGG and round(v, 2) == round(best, 2)), nd=2)
            for m, v in zip(BASE, vals)) + r" \\")
    L += [r"\bottomrule", r"\end{tabular}"]
    write(od, "tab_event.tex", L)


def tab_cov(S, od):
    U = S["uq"]
    mg, cd = U["marginal"], U["conditional"]
    F, C, MF = "特征缩放（全部校准样本）", "常数宽度", "Mondrian 特征缩放（按分裂）"
    L = [r"\begin{tabular}{l ccc ccc ccc ccc}", r"\toprule",
         r" & \multicolumn{3}{c}{Constant width} & \multicolumn{3}{c}{Feature-scaled} & "
         r"\multicolumn{3}{c}{Coverage, split phase} & \multicolumn{3}{c}{Coverage, unsplit} \\",
         r"\cmidrule(lr){2-4}\cmidrule(lr){5-7}\cmidrule(lr){8-10}\cmidrule(lr){11-13}",
         r"Comp. & Cov. & Width & IS & Cov. & Width & IS & Const. & Feat. & Mondr. & Const. & Feat. & Mondr. \\",
         r"\midrule"]
    sp, un = "分裂中（f0>0）|", "未分裂|"
    for i, nm in enumerate(CHEAD):
        c, f = mg[C][i], mg[F][i]
        row = [f"{c[0]:.3f}", f"{c[1]:.3f}", f"{c[2]:.3f}", f"{f[0]:.3f}", f"{f[1]:.3f}", f"{f[2]:.3f}"]
        for pre in (sp, un):
            for k in (C, F, MF):
                row.append(f"{cd[pre + k][i][0]:.3f}")
        L.append(nm + " & " + " & ".join(row) + r" \\")
    L += [r"\bottomrule", r"\end{tabular}"]
    write(od, "tab_cov.tex", L)


def main():
    G = load(sys.argv[1])
    S = json.load(open(sys.argv[2]))
    od = sys.argv[3]
    os.makedirs(od, exist_ok=True)
    log = {}
    tab_main(G, od, log)
    tab_components(G, od)
    tab_bytes(G, od, log)
    tab_ablation(G, od, log)
    tab_event(G, od, log)
    tab_cov(S, od)
    for k, (n, raw, hol) in log.items():
        print(f"{k}: tests={n} raw_sig={raw} holm_sig={hol}")
    print("tables ->", od)


if __name__ == "__main__":
    main()
