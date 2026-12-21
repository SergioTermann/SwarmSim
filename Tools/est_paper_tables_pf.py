"""PTF 论文表格：由 est_review10.py 输出的 pf_frozen.json 生成 LaTeX 表格

用法：python3 -I Tools/est_paper_tables_pf.py <pf_frozen.json> <输出目录>
生成 tab_frozen.tex（主表：各信道 / 规模 / 目标的索引误差与字节）、
     tab_comp.tex（N=48 各分量）、tab_ablation.tex（FIFO 与固定变体）。
"""
import sys, json, os

COND = {"ideal": "Ideal", "mac2": "Contention", "ber": "Size loss", "n96": "Ideal"}
COLS = [("Flood", "PF"), ("Flood-B512", "PF-B512"), ("Flood-B256", "PF-B256"), ("Flood-any", "PF-any")]
COLHEAD = ["Unlimited", "512\\,B", "256\\,B", "Best budget"]


def mark(t):
    """显著标记：PTF 显著更好 / 更差 / 等价"""
    if t is None: return ""
    p = t.get("p_holm", t["p"])
    if p < 0.05: return "$^{\\ddagger}$" if t["d"] < 0 else "$^{\\dagger}$"
    if t["p_tost"] < 0.05: return "$^{\\approx}$"
    return ""


def frozen(res, out):
    L = ["\\begin{tabular}{@{}llr" + "rr" * len(COLS) + "@{}}", "\\toprule",
         "Channel & Target & $N$ & " + " & ".join(f"\\multicolumn{{2}}{{c}}{{{h}}}" for h in COLHEAD) + " \\\\",
         " & & & " + " & ".join(["Flood$^\\star$ & PTF$^\\star$"] * len(COLS)) + " \\\\", "\\midrule"]
    for r in res:
        cells = []
        for f0, f1 in COLS:
            a, b = r["rows"].get(f0), r["rows"].get(f1)
            t = next((t for t in r["tests"] if t["a"] == f1 and t["b"] == f0), None)
            if a and b:
                bold0, bold1 = (a["mean"] <= b["mean"]), (b["mean"] < a["mean"])
                fa = f"{a['mean']:.4f}"; fb = f"{b['mean']:.4f}{mark(t)}"
                cells += [f"\\textbf{{{fa}}}" if bold0 else fa, f"\\textbf{{{fb}}}" if bold1 else fb]
            else:
                cells += ["--", "--"]
        L.append(f"{COND.get(r['cond'], r['cond'])} & {r['target'][:3].capitalize()}. & {r['n']} & " + " & ".join(cells) + " \\\\")
        by = [r["rows"][f]["bytes"] for f in ("Flood", "PF") if f in r["rows"]]
        if len(by) == 2:
            L.append(f" & \\multicolumn{{2}}{{r}}{{\\footnotesize bytes}} & \\footnotesize {by[0]:.0f} & \\footnotesize {by[1]:.0f}" + " & " * (2 * len(COLS) - 2) + " \\\\")
    L += ["\\bottomrule", "\\end{tabular}"]
    open(os.path.join(out, "tab_frozen.tex"), "w").write("\n".join(L) + "\n")


def comp(res, out):
    L = ["\\begin{tabular}{@{}lll" + "r" * 6 + "@{}}", "\\toprule",
         "Channel & Target & Method & Motion & Space & Safety & Topology & Task & Bytes \\\\", "\\midrule"]
    for r in res:
        if r["n"] != 48: continue
        for f in ("Flood", "PF", "Flood-B256", "PF-B256", "PF-B256-FIFO"):
            v = r["rows"].get(f)
            if not v: continue
            nm = f.replace("PF", "PTF").replace("-FIFO", "-FIFO") + "$^\\star$"
            L.append(f"{COND[r['cond']]} & {r['target'][:3].capitalize()}. & {nm} & " + " & ".join(f"{x:.3f}" for x in v["comp"]) + f" & {v['bytes']:.0f} \\\\")
        L.append("\\midrule")
    L[-1] = "\\bottomrule"; L.append("\\end{tabular}")
    open(os.path.join(out, "tab_comp.tex"), "w").write("\n".join(L) + "\n")


def ablation(res, out):
    fx = [("fix:PF", "PTF (default)"), ("fix:PF-r1", "$R=1$"), ("fix:PF-ns", "No sync."), ("fix:PF-ns-r1", "No sync., $R=1$"),
          ("fix:PF-e8", "$\\varepsilon\\times0.4$"), ("fix:PF-e50", "$\\varepsilon\\times2.5$"), ("fix:PF-h10", "$H_b=10$\\,s"),
          ("fix:PF-d0", "Raw distance trigger")]
    sel = [r for r in res if r["n"] == 48 and r["target"] == "observable"]
    L = ["\\begin{tabular}{@{}l" + "rr" * len(sel) + "@{}}", "\\toprule",
         "Variant & " + " & ".join(f"\\multicolumn{{2}}{{c}}{{{COND[r['cond']]}}}" for r in sel) + " \\\\",
         " & " + " & ".join(["Error & Bytes"] * len(sel)) + " \\\\", "\\midrule"]
    for k, nm in fx:
        cells = []
        for r in sel:
            v = r["rows"].get(k)
            cells += [f"{v['mean']:.4f}", f"{v['bytes']:.0f}"] if v else ["--", "--"]
        L.append(f"{nm} & " + " & ".join(cells) + " \\\\")
    L += ["\\bottomrule", "\\end{tabular}"]
    open(os.path.join(out, "tab_ablation.tex"), "w").write("\n".join(L) + "\n")


if __name__ == "__main__":
    res = json.load(open(sys.argv[1])); out = sys.argv[2]; os.makedirs(out, exist_ok=True)
    frozen(res, out); comp(res, out); ablation(res, out)
    print("written", out)
