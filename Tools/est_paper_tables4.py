"""
论文表格（第五轮，TCYB）：剩余误差来源与年龄 / 分区感知变体。

读取 est_review7.py 的 review7.json，生成 docs/paper/tables/tab_resid.tex：
按 N 分块，行 = AMDE、AMDE-H（hold）、AMDE-T（TP1）、AMDE-TH（TP1-hold）、理想化对照 orEMA / orNow 与 Flooding；
列 = 运动 / 空间分量 MAE、指数 MAE（全部 / 连通 / 分区阶段）。变体相对 AMDE 的显著差异（Holm）以 †/‡ 标注。

用法：python3 -I Tools/est_paper_tables4.py <review7.json> <tables_dir>
"""
import json
import os
import sys

ROWS = [("AMDE", "AMDE"), ("AMDE-hold", "AMDE-H"), ("AMDE-TP1", "AMDE-T"), ("AMDE-TP1-hold", "AMDE-TH"),
        ("AMDE-orEMA", "Oracle-EMA"), ("AMDE-orNow", "Oracle-now"), ("Flooding", "Flooding")]
GROUPS = [("N=12 all", "N=12", "$12$"), ("N=24", "N=24", "$24$"), ("N=48", "N=48", "$48$")]
KEY = {"motion": "mae_motion", "space": "mae_space", "sci": "mae_SCI"}


def main():
    S = json.load(open(sys.argv[1]))
    out = sys.argv[2]
    ph = S["phase"]
    var = {(v["group"], v["m"], v["key"]): v for v in S["variants"]}
    L = [r"\begin{tabular}{llccccc}", r"\toprule",
         r"$N$ & Method & Motion & Space & Index & Conn. & Part. \\", r"\midrule"]
    for gp, gv, lab in GROUPS:
        fp = ph.get(f"{gp}|分区|frac")
        first = True
        for m, name in ROWS:
            a = ph.get(f"{gp}|全部|{m}")
            if a is None:
                continue
            c = ph[f"{gp}|连通|{m}"]
            p = ph[f"{gp}|分区|{m}"]
            cells = []
            for q, fmt in (("motion", "{:.3f}"), ("space", "{:.3f}"), ("sci", "{:.4f}")):
                s = fmt.format(a[q])
                v = var.get((gv, m, KEY[q]))
                if v and v["p"] < 0.05:
                    s += r"$^{\dagger}$" if v["d"] > 0 else r"$^{\ddagger}$"
                cells.append(s)
            cells += [f"{c['sci']:.4f}", f"{p['sci']:.4f}"]
            if m == "AMDE-orEMA":
                L.append(r"\cmidrule(l){2-7}")
            head = (lab + f" ({fp:.0%})".replace("%", r"\%")) if first else ""
            L.append(f"{head} & {name} & " + " & ".join(cells) + r" \\")
            first = False
        L.append(r"\midrule")
    L[-1] = r"\bottomrule"
    L.append(r"\end{tabular}")
    open(os.path.join(out, "tab_resid.tex"), "w").write("\n".join(L) + "\n")
    print("\n".join(L))


if __name__ == "__main__":
    main()
