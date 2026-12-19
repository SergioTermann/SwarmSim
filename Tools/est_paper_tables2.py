#!/usr/bin/env python3
"""
由补充分析的 JSON 生成论文表格：tab_attack、tab_diam（est_review2.py sweep4）、tab_trivial、tab_attrib（est_review3.py）。

用法：python3 -I Tools/est_paper_tables2.py <review2_sweep4.json> <review3.json> <out_dir> [review3_AMDE-noFresh.json]
"""
import json
import os
import sys


def write(od, name, L):
    open(os.path.join(od, name), "w").write("\n".join(L) + "\n")
    print("->", os.path.join(od, name))


def tab_attack(S, od):
    A = S["attack"]
    L = [r"\begin{tabular}{rccc|ccc}", r"\toprule",
         r" & \multicolumn{2}{c}{Vehicles beyond one hop} & Aggregates & \multicolumn{3}{c}{Relayed adjacency rows} \\",
         r"$N$ & fraction & connected & only & 8-bit quality & 2-bit quality & identifiers only \\", r"\midrule"]
    for n in ("12", "24", "48"):
        a = A[n]
        L.append(f"{n} & {a['far_frac']:.2f} & {a['connected_frac']:.2f} & {a['centroid_median']:.2f} & "
                 + " & ".join(f"{a[k]['anchor_median']:.2f} ({a[k]['best_median']:.2f})" for k in ("q8", "q2", "hop")) + r" \\")
    L += [r"\bottomrule", r"\end{tabular}"]
    write(od, "tab_attack.tex", L)


def tab_diam(S, od):
    D = S["diam"]
    rows = [("E1r0.6", 12, "0.6"), ("E1", 12, "1.0"), ("E1r0.7", 24, "0.7"), ("E1", 24, "1.0"), ("E1r1.4", 24, "1.4"),
            ("E1", 48, "1.0"), ("E1r1.4", 48, "1.4"), ("E1r2", 48, "2.0")]
    ms = ["FODAC", "PushSum", "AMDE", "AMDE-PI", "Central", "Flooding"]
    L = [r"\begin{tabular}{rrcc|cccc|cc}", r"\toprule",
         r"$N$ & Range & Diam. & Comp. & FODAC & PushSum & AMDE & AMDE-PI & Central & Flooding \\", r"\midrule"]
    for c, n, r in rows:
        d = D[f"{c}|{n}"]
        best = min(round(d[m], 3) for m in ms[:4])
        cells = []
        for m in ms:
            s = f"{d[m]:.3f}"
            if m in ms[:4] and round(d[m], 3) == best:
                s = r"\textbf{" + s + "}"
            cells.append(s)
        L.append(f"{n} & $\\times{r}$ & {d['diam']:.2f} & {d['ncomp']:.2f} & " + " & ".join(cells) + r" \\")
    L += [r"\bottomrule", r"\end{tabular}"]
    write(od, "tab_diam.tex", L)


def tab_trivial(T, od):
    L = [r"\begin{tabular}{@{}l|cccc|ccc@{}}", r"\toprule",
         r" & \multicolumn{4}{c|}{Index MAE} & \multicolumn{3}{c}{AUC, $\tau=0.08$} \\",
         r"$N$ & AMDE & Flooding & Const & Const-t & AMDE & Flooding & Const-t \\", r"\midrule"]
    for g in ("N=12", "N=24", "N=48"):
        a = lambda m: T[f"group|{g}|{m}"][5]
        u = lambda m: T[f"auc|{g}|0.08|{m}"][0]
        L.append(f"{g[2:]} & {a('AMDE'):.3f} & {a('Flooding'):.3f} & {a('Const'):.3f} & {a('Const-t'):.3f} & "
                 f"{u('AMDE'):.3f} & {u('Flooding'):.3f} & {u('Const-t'):.3f} \\\\")
    L += [r"\bottomrule", r"\end{tabular}"]
    write(od, "tab_trivial.tex", L)


def tab_attrib(B, od, B0=None):
    """B：默认 AMDE 的替换结果；B0（可选）：AMDE-noFresh 的替换结果（review3_AMDE-noFresh.json 的 sub）。"""
    if B0 is None:
        L = [r"\begin{tabular}{@{}l|cc|ccc|c@{}}", r"\toprule",
             r" & & & \multicolumn{3}{c|}{AMDE with one component replaced} & Flooding, \\",
             r"$N$ & AMDE & Flooding & safety$\leftarrow$truth & safety$\leftarrow$Flooding & topology$\leftarrow$truth & safety$\leftarrow$truth \\",
             r"\midrule"]
        for g in ("N=12", "N=24", "N=48"):
            L.append(f"{g[2:]} & {B[f'{g}|AMDE']:.3f} & {B[f'{g}|Flooding']:.3f} & {B[f'{g}|safety|truth'][0]:.3f} & "
                     f"{B[f'{g}|safety|Flooding']:.3f} & {B[f'{g}|topology|truth'][0]:.3f} & {B[f'{g}|Flooding|safety|truth']:.3f} \\\\")
    else:
        L = [r"\begin{tabular}{@{}l|ccc|cccc|cc@{}}", r"\toprule",
             r" & \multicolumn{3}{c|}{AMDE-noFresh} & \multicolumn{4}{c|}{AMDE} & \multicolumn{2}{c}{Flooding} \\",
             r"$N$ & -- & S$\leftarrow$T & S$\leftarrow$F & -- & S$\leftarrow$T & S$\leftarrow$F & G$\leftarrow$T & -- & S$\leftarrow$T \\",
             r"\midrule"]
        for g in ("N=12", "N=24", "N=48"):
            L.append(f"{g[2:]} & {B0[f'{g}|AMDE']:.3f} & {B0[f'{g}|safety|truth'][0]:.3f} & {B0[f'{g}|safety|Flooding']:.3f} & "
                     f"{B[f'{g}|AMDE']:.3f} & {B[f'{g}|safety|truth'][0]:.3f} & {B[f'{g}|safety|Flooding']:.3f} & {B[f'{g}|topology|truth'][0]:.3f} & "
                     f"{B[f'{g}|Flooding']:.3f} & {B[f'{g}|Flooding|safety|truth']:.3f} \\\\")
    L += [r"\bottomrule", r"\end{tabular}"]
    write(od, "tab_attrib.tex", L)


def main():
    S2 = json.load(open(sys.argv[1]))
    S3 = json.load(open(sys.argv[2]))
    od = sys.argv[3]
    B0 = json.load(open(sys.argv[4]))["sub"] if len(sys.argv) > 4 else None
    tab_attack(S2, od)
    tab_diam(S2, od)
    tab_trivial(S3["trivial"], od)
    tab_attrib(S3["sub"], od, B0)


if __name__ == "__main__":
    main()
