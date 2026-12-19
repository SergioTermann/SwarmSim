"""
第三轮审稿补充（四）的论文表格：信道争用（tab_mac）与加性层泄露攻击（tab_leakadd）。
用法：python3 -I Tools/est_paper_tables3.py <review6.json> <tables_dir>
"""
import json
import os
import sys

D = 420.0  # 理想间距 d*（仿真单位）
S = json.load(open(sys.argv[1]))
out = sys.argv[2]

SETS = [("base", "none"), ("mac6", "6\\,Mbit/s, 1500\\,B"), ("mac2", "2\\,Mbit/s, 250\\,B")]
L = ["\\begin{tabular}{llccccc}", "\\toprule",
     "Channel & $N$ & FODAC & PushSum & AMDE & AMDE-PI & Flooding \\\\", "\\midrule"]
for i, (k, lab) in enumerate(SETS):
    if i:
        L.append("\\midrule")
    for j, n in enumerate((12, 24, 48)):
        r = {m: S["mac"][f"{k}|{n}|{m}"] for m in ("FODAC", "PushSum", "AMDE", "AMDE-PI", "Flooding")}
        best = min(r[m]["mae"] for m in ("FODAC", "PushSum", "AMDE", "AMDE-PI"))
        cells = []
        for m, v in r.items():
            s = f"{v['mae']:.3f}"
            if m != "Flooding" and v["mae"] == best:
                s = "\\textbf{" + s + "}"
            if k != "base" and m in ("AMDE", "AMDE-PI", "Flooding"):
                s += f" ({v['ps']:.2f})"
            cells.append(s)
        L.append((lab if j == 0 else "") + f" & {n} & " + " & ".join(cells) + " \\\\")
L += ["\\bottomrule", "\\end{tabular}"]
open(os.path.join(out, "tab_mac.tex"), "w").write("\n".join(L) + "\n")

M = [("AMDE-atk", "none"), ("AMDE-atk-m1000", "2.4"), ("AMDE-atk-m3000", "7.1")]
L = ["\\begin{tabular}{rrr|ccc|ccc}", "\\toprule",
     " & & Centroid & \\multicolumn{3}{c|}{Median error, mask $\\sigma/d^\\star$} & \\multicolumn{3}{c}{Within $d^\\star$, mask $\\sigma/d^\\star$} \\\\",
     "$N$ & Hops & median & none & 2.4 & 7.1 & none & 2.4 & 7.1 \\\\", "\\midrule"]
for i, n in enumerate((12, 24, 48)):
    if i:
        L.append("\\midrule")
    for h in (2, 3, 4):
        r = [S["leak"][f"{n}|{h}|{m}"] for m, _ in M]
        c = r[0]
        L.append(f"{n if h == 2 else ''} & {'$\\ge$4' if h == 4 else h} & {c['med_c'] / D:.2f} & "
                 + " & ".join(f"{x['med_or'] / D:.2f}" for x in r) + " & "
                 + " & ".join(f"{x['p_or']:.2f}" for x in r) + f" \\\\")
L += ["\\bottomrule", "\\end{tabular}"]
open(os.path.join(out, "tab_leakadd.tex"), "w").write("\n".join(L) + "\n")
print(open(os.path.join(out, "tab_mac.tex")).read()); print(open(os.path.join(out, "tab_leakadd.tex")).read())
