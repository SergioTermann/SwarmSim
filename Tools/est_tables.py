#!/usr/bin/env python3
"""
由 est_experiments.py report 生成的 aggregate.csv 输出论文用的 Markdown 表格。

用法：python3 Tools/est_tables.py <aggregate.csv> > docs/results/sweep_tables.md
"""
import csv
import math
import statistics as st
import sys
from collections import defaultdict

from scipy.stats import wilcoxon

COMPS = ["motion", "space", "safety", "topology", "task", "SCI"]
ORDER = ["E1", "E2c0.7", "E2c0.5", "E2c0.3", "E2c0.2", "E2c0.1", "E3", "E4", "E5", "E6"]
BASE = ["Legacy", "Central", "FODAC", "PushSum", "Flooding", "AMDE"]
ABL = ["AMDE", "AMDE-ML", "AMDE-noRS", "AMDE-noLeak", "AMDE-fixedG", "AMDE-noTTL", "AMDE-noProxy", "AMDE+Impute"]
SIZES = [6, 12, 24, 48]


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


def cell(g, m, key="mae_SCI", ref="AMDE"):
    """均值 ± 95% CI；↑/↓：与 ref 的按种子配对 Wilcoxon p<0.05 且该方法更差/更好"""
    a = g[m]
    xs = [a[s][key] for s in sorted(a)]
    mu = st.mean(xs)
    ci = 1.96 * st.stdev(xs) / math.sqrt(len(xs)) if len(xs) > 1 else float("nan")
    mark = ""
    if m != ref and ref in g:
        common = sorted(set(a) & set(g[ref]))
        d = [a[s][key] - g[ref][s][key] for s in common]
        if len(d) >= 5 and any(d) and wilcoxon(d).pvalue < 0.05:
            mark = "↑" if st.mean(d) > 0 else "↓"
    return f"{mu:.3f}±{ci:.3f}{mark}"


def mean_of(a, key):
    xs = [a[s][key] for s in a if a[s][key] == a[s][key]]
    return st.mean(xs) if xs else float("nan")


def main():
    G = load(sys.argv[1])
    print("# 全量扫描结果（20 个种子/条件，600 s 回合，t≥30 s）\n")
    print("单元格：SCI MAE 均值 ± 95% CI；↑/↓ 表示与 AMDE 的按种子配对 Wilcoxon 检验 p<0.05 且该方法更差/更好。\n")
    for title, ms, sizes, conds in [
        ("表 1  主对比（N=12）", BASE, [12], ORDER),
        ("表 2  消融（N=12）", ABL, [12], ORDER),
        ("表 3  规模（主对比）", BASE, SIZES, ["E1", "E6"]),
        ("表 4  规模（消融）", ABL, SIZES, ["E1", "E6"]),
    ]:
        print(f"## {title}\n")
        print("| 条件 | " + " | ".join(ms) + " |")
        print("|" + "---|" * (len(ms) + 1))
        for c in conds:
            for n in sizes:
                g = G.get((c, n))
                if not g:
                    continue
                lab = c if len(sizes) == 1 else f"{c} N={n}"
                print(f"| {lab} | " + " | ".join(cell(g, m) if m in g else "—" for m in ms) + " |")
        print()

    print("## 表 5  AMDE 逐分量（N=12）：MAE / 偏差\n")
    print("| 条件 | " + " | ".join(COMPS) + " |")
    print("|" + "---|" * 7)
    for c in ORDER:
        if (c, 12) in G:
            a = G[(c, 12)]["AMDE"]
            print(f"| {c} | " + " | ".join(f"{mean_of(a, 'mae_' + k):.3f} / {mean_of(a, 'bias_' + k):+.3f}" for k in COMPS) + " |")

    print("\n## 表 6  Legacy 逐分量偏差（E1）\n")
    print("| N | " + " | ".join(COMPS) + " |")
    print("|" + "---|" * 7)
    for n in SIZES:
        if ("E1", n) in G:
            a = G[("E1", n)]["Legacy"]
            print(f"| {n} | " + " | ".join(f"{mean_of(a, 'bias_' + k):+.3f}" for k in COMPS) + " |")

    print("\n## 表 7  事件响应（N=12）：事件后 30 s SCI 误差积分 / 恢复时间 s\n")
    print("| 条件 | " + " | ".join(BASE) + " |")
    print("|" + "---|" * (len(BASE) + 1))
    for c in ["E2c0.3", "E2c0.1", "E3", "E4", "E5", "E6"]:
        if (c, 12) in G:
            g = G[(c, 12)]
            print(f"| {c} | " + " | ".join(f"{mean_of(g[m], 'event_int30'):.2f} / {mean_of(g[m], 'recovery_s'):.1f}" for m in BASE) + " |")


if __name__ == "__main__":
    main()
