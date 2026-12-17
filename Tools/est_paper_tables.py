#!/usr/bin/env python3
"""
由 aggregate.csv 生成论文用的 LaTeX 表格（数值全部来自实验结果，避免手抄）。

用法：python3 Tools/est_paper_tables.py <aggregate.csv> <out_dir>
"""
import csv
import math
import os
import statistics as st
import sys
from collections import defaultdict

from scipy.stats import wilcoxon

COMPS = ["motion", "space", "safety", "topology", "task", "SCI"]
CNAME = {"E1": "E1 Nominal", "E2c0.7": r"E2 $\beta{=}0.7$", "E2c0.5": r"E2 $\beta{=}0.5$", "E2c0.3": r"E2 $\beta{=}0.3$",
         "E2c0.2": r"E2 $\beta{=}0.2$", "E2c0.1": r"E2 $\beta{=}0.1$", "E3": "E3 Churn", "E4": "E4 Comm.\\ fault",
         "E5": "E5 Airflow", "E6": "E6 Compound"}
ORDER = ["E1", "E2c0.7", "E2c0.5", "E2c0.3", "E2c0.2", "E2c0.1", "E3", "E4", "E5", "E6"]
BASE = ["Legacy", "Central", "FODAC", "PushSum", "Flooding", "AMDE"]
ABL = ["AMDE", "AMDE-ML", "AMDE-noRS", "AMDE-noLeak", "AMDE-fixedG", "AMDE-noTTL", "AMDE-noProxy", "AMDE+Impute"]
ABL_HEAD = ["Full", "ML", "noRS", "noLeak", "fixedG", "noTTL", "noProxy", "+Impute"]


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


def stat(g, m, key="mae_SCI", ref="AMDE"):
    ok = lambda v: isinstance(v, float) and v == v  # 去掉 NaN（如事件后窗口为空的回合）
    a = g[m]
    xs = [a[s][key] for s in sorted(a) if ok(a[s][key])]
    mu = st.mean(xs)
    ci = 1.96 * st.stdev(xs) / math.sqrt(len(xs))
    sig = 0
    if m != ref:
        d = [a[s][key] - g[ref][s][key] for s in sorted(set(a) & set(g[ref])) if ok(a[s][key]) and ok(g[ref][s][key])]
        if any(d) and wilcoxon(d).pvalue < 0.05:
            sig = 1 if st.mean(d) > 0 else -1  # 1：该方法显著更差；-1：显著更好
    return mu, ci, sig


def fmt(mu, ci, sig, bold=False, show_ci=True):
    s = f"{mu:.3f}"
    if bold:
        s = r"\textbf{" + s + "}"
    if show_ci:
        s += r"{\scriptsize$\pm$" + f"{ci:.3f}" + "}"
    if sig == 1:
        s += r"$^{\dagger}$"
    elif sig == -1:
        s += r"$^{\ddagger}$"
    return s


def main():
    G = load(sys.argv[1])
    od = sys.argv[2]
    os.makedirs(od, exist_ok=True)

    # 主对比：N=12 全部条件 + 规模
    L = [r"\begin{tabular}{l" + "c" * len(BASE) + "}", r"\toprule",
         "Condition & " + " & ".join(BASE) + r" \\", r"\midrule"]
    rows = [(c, 12) for c in ORDER] + [("E1", n) for n in (6, 24, 48)] + [("E6", n) for n in (6, 24, 48)]
    for i, (c, n) in enumerate(rows):
        if i == len(ORDER):
            L.append(r"\midrule")
        g = G[(c, n)]
        vals = [stat(g, m) for m in BASE]
        best = min(v[0] for v in vals)
        lab = CNAME[c] if n == 12 else f"{CNAME[c]}, $N{{=}}{n}$"
        L.append(lab + " & " + " & ".join(fmt(*v, bold=abs(v[0] - best) < 1e-12) for v in vals) + r" \\")
    L += [r"\bottomrule", r"\end{tabular}"]
    open(os.path.join(od, "tab_main.tex"), "w").write("\n".join(L) + "\n")

    # 逐分量：E1 与 E6，N=12，MAE（偏差）
    L = [r"\begin{tabular}{ll" + "c" * 6 + "}", r"\toprule",
         r"Scen. & Method & Motion & Space & Safety & Topology & Task & SCI \\", r"\midrule"]
    for c in ("E1", "E6"):
        g = G[(c, 12)]
        for j, m in enumerate(BASE):
            a = g[m]
            cells = []
            for k in COMPS:
                mae = st.mean(a[s]["mae_" + k] for s in a)
                b = st.mean(a[s]["bias_" + k] for s in a)
                cells.append(f"{mae:.3f} ({b:+.3f})")
            L.append((c if j == 0 else "") + " & " + m + " & " + " & ".join(cells) + r" \\")
        if c == "E1":
            L.append(r"\midrule")
    L += [r"\bottomrule", r"\end{tabular}"]
    open(os.path.join(od, "tab_components.tex"), "w").write("\n".join(L) + "\n")

    # 消融
    L = [r"\begin{tabular}{l" + "c" * len(ABL) + "}", r"\toprule",
         "Condition & " + " & ".join(ABL_HEAD) + r" \\", r"\midrule"]
    rows = [(c, 12) for c in ("E1", "E2c0.3", "E2c0.1", "E3", "E4", "E5", "E6")] + [("E1", 6), ("E1", 24), ("E1", 48)]
    for i, (c, n) in enumerate(rows):
        if i == 7:
            L.append(r"\midrule")
        g = G[(c, n)]
        lab = CNAME[c] if n == 12 else f"{CNAME[c]}, $N{{=}}{n}$"
        L.append(lab + " & " + " & ".join(fmt(*stat(g, m), show_ci=False) for m in ABL) + r" \\")
    L += [r"\bottomrule", r"\end{tabular}"]
    open(os.path.join(od, "tab_ablation.tex"), "w").write("\n".join(L) + "\n")

    # 事件响应：事件后 30 s SCI 误差积分
    L = [r"\begin{tabular}{l" + "c" * len(BASE) + "}", r"\toprule",
         "Condition & " + " & ".join(BASE) + r" \\", r"\midrule"]
    for c in ("E2c0.3", "E2c0.1", "E3", "E4", "E5", "E6"):
        g = G[(c, 12)]
        vals = [stat(g, m, key="event_int30") for m in BASE]
        best = min(v[0] for v in vals)
        L.append(CNAME[c] + " & " + " & ".join(
            fmt(v[0], v[1], v[2], bold=abs(v[0] - best) < 1e-12, show_ci=False).replace(f"{v[0]:.3f}", f"{v[0]:.2f}") for v in vals) + r" \\")
    L += [r"\bottomrule", r"\end{tabular}"]
    open(os.path.join(od, "tab_event.tex"), "w").write("\n".join(L) + "\n")
    print("tables ->", od)


if __name__ == "__main__":
    main()
