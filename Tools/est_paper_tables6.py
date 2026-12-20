"""
论文表格（TCYB 第 3 轮）：全局真值与可观测（所在连通分量）真值两种目标，按目标、按规模在种子 1–10 上选参。

生成 docs/paper/tables/ 下：
  tab_frozen.tex      指数 MAE：A 栏全局真值（†/‡ 相对 AMDE），B 栏可观测真值（†/‡ 相对 AMDE-C*）；行 = 方法，列 = 评估组
  tab_components.tex  全局真值分量 MAE（N=12 / 48）；†/‡ 相对 AMDE
  tab_comp_n24.tex    （补充）N=24
  tab_comp_tmpl.tex   （补充）G=2 / G=6
  tab_comp_obs.tex    （补充）可观测真值分量 MAE（N=12 / 24 / 48）；†/‡ 相对 AMDE-C*
  tab_resid.tex       对照分解：分量与分阶段 MAE（AMDE、AMDE-H、Oracle-comp/-EMA/-now、Flooding*）+ 三项差的 bootstrap CI
  tab_select.tex      （补充）按目标、按规模的选参结果
  tab_floodtune.tex   （补充）Flooding 网格（种子 1–10，逐列最优加粗）
  tab_truth.tex       （补充）真值分布与相对误差（读 review9.json）
  tab_sens.tex        （补充）指数构造敏感性（读 review9.json）

用法：python3 -I Tools/est_paper_tables6.py <sweep_dir> <review9.json> <tables_dir>
"""
import csv
import json
import os
import sys
from collections import defaultdict
from multiprocessing import Pool

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from est_experiments import load_runs, opn  # noqa: E402
from est_review2 import holm, wil, boot_ci, tost  # noqa: E402
import est_review9 as R9  # noqa: E402

EVAL, SEL, EG, SG, SEL_OF, DELTA = R9.EVAL, R9.SEL, R9.EG, R9.SG, R9.SEL_OF, R9.DELTA
GL = {"N=12": r"$N{=}12$", "N=24": r"$N{=}24$", "N=48": r"$N{=}48$", "N=24 G=2": r"$G{=}2$", "N=24 G=6": r"$G{=}6$"}
FAM = dict(R9.FAM)
FAM["AMDE-C"] = lambda m: m.startswith("AMDE-C-")
FAM["AMDE-PI-C"] = lambda m: m.startswith("AMDE-PI-C-")
LAB = {"Legacy": "Legacy$^\\star$", "FODAC": "FODAC$^\\star$", "PushSum": "PushSum$^\\star$", "PI-DAC": "PI-DAC$^\\star$",
       "AMDE-C": "AMDE-C$^\\star$", "AMDE-PI-C": "AMDE-PI-C$^\\star$", "Flooding": "Flooding$^\\star$", "Flood-fresh": "Flood-fresh$^\\star$"}
STATE = ("Central", "Flooding", "Flood-fresh")


def ep(meta):
    acc = defaultdict(lambda: np.zeros((2, 13)))
    with opn(meta["summary"]) as fh:
        for r in csv.DictReader(fh):
            t = float(r["t"])
            if t < 30.0 or t > meta["dur"] or int(r["n"]) <= 0:
                continue
            v = acc[r["method"]][0 if int(r["ncomp"]) <= 1 else 1]
            for k in range(6):
                v[k] += float(r[f"mae{k}"])
                v[6 + k] += float(r[f"cmae{k}"])
            v[12] += 1
    return meta["cond"], meta["n"], meta["seed"], {m: v.tolist() for m, v in acc.items()}, {}, {}


def load(d):
    cache = os.path.join(d, "_ep_cache.json")
    if os.path.exists(cache):
        return [tuple(x) for x in json.load(open(cache))]
    with Pool(6) as p:
        R = p.map(ep, load_runs(d))
    json.dump(R, open(cache, "w"))
    return R


def select(R, methods, key):
    """族 → 组 → 方法（种子 1–10，按规模；G 组沿用 N=24）"""
    out = {}
    for fam, f in FAM.items():
        ms = [m for m in methods if f(m)]
        if not ms:
            continue
        b = {}
        for g, p in SG:
            sc = {m: R9.mean(R, p, m, key, SEL) for m in ms}
            sc = {m: v for m, v in sc.items() if v == v}
            if sc:
                b[g] = (min(sc, key=sc.get), sc)
        out[fam] = {g: b[SEL_OF[g]][0] for g, _ in EG if SEL_OF[g] in b}
        out[fam]["_scores"] = {g: b[g][1] for g in b}
    return out


def mk(t):
    if t is None or t[0] >= 0.05:
        return ""
    return r"$^{\dagger}$" if t[1] > 0 else r"$^{\ddagger}$"


def resolve(m, g, sel):
    return sel[m][g] if m in sel else m


def tests(R, rows, ref, key, sel):
    T = []
    for g, p in EG:
        rr = resolve(ref, g, sel)
        for m in rows:
            mm = resolve(m, g, sel)
            if mm == rr:
                continue
            x, y = R9.pair(R, p, mm, rr, key, EVAL)
            if len(x) < 5:
                continue
            T.append(((g, m, key), wil(x, y), float((x - y).mean())))
    return T


def main():
    d, js, out = sys.argv[1], sys.argv[2], sys.argv[3]
    R = load(d)
    S9 = json.load(open(js)) if os.path.exists(js) else {}
    methods = sorted({m for r in R for m in r[3]})
    selG, selO = select(R, methods, 5), select(R, methods, 11)
    J = dict(selG={f: {g: v for g, v in s.items() if g != "_scores"} for f, s in selG.items()},
             selO={f: {g: v for g, v in s.items() if g != "_scores"} for f, s in selO.items()})
    print("selG", J["selG"])
    print("selO", J["selO"])

    # ---------------- tab_frozen：A 全局、B 可观测
    rowsA = ["Legacy", "FODAC", "PushSum", "PI-DAC", "AMDE", "AMDE-PI", "AMDE-hold", "AMDE-C", "Central", "Flooding", "Flood-fresh"]
    rowsB = ["Legacy", "FODAC", "PushSum", "PI-DAC", "AMDE", "AMDE-hold", "AMDE-C", "AMDE-PI-C", "Central", "Flooding", "Flood-fresh"]
    names = dict(LAB, **{"AMDE": "AMDE", "AMDE-PI": "AMDE-PI", "AMDE-hold": "AMDE-H", "Central": "Central"})
    TA = tests(R, [m for m in rowsA if m != "AMDE"], "AMDE", 5, selG)
    TB = tests(R, [m for m in rowsB if m != "AMDE-C"], "AMDE-C", 11, selO)
    allT = TA + TB
    adj = holm([t[1] for t in allT])
    st = {t[0]: (pa, t[2]) for t, pa in zip(allT, adj)}
    J["n_tests_frozen"] = len(allT)
    L = [r"\begin{tabular}{l" + "c" * len(EG) + "}", r"\toprule", "Method & " + " & ".join(GL[g] for g, _ in EG) + r" \\"]
    J["frozen"] = {}
    for panel, rows, key, sel, ref in (("A", rowsA, 5, selG, "AMDE"), ("B", rowsB, 11, selO, "AMDE-C")):
        title = r"(a) Global target" if panel == "A" else r"(b) Observable target (own component)"
        L += [r"\midrule", r"\multicolumn{" + str(len(EG) + 1) + r"}{l}{\emph{" + title + r"}} \\", r"\midrule"]
        agg = [m for m in rows if m not in STATE]
        best = {g: min(agg, key=lambda m: R9.mean(R, p, resolve(m, g, sel), key, EVAL)) for g, p in EG}
        for m in rows:
            if m == "Central":
                L.append(r"\cmidrule(l){2-" + str(len(EG) + 1) + "}")
            cells = []
            for g, p in EG:
                v = R9.mean(R, p, resolve(m, g, sel), key, EVAL)
                J["frozen"][f"{panel}|{g}|{m}"] = dict(m=resolve(m, g, sel), v=v)
                s = f"{v:.4f}"
                if m == best[g]:
                    s = r"\textbf{" + s + "}"
                cells.append(s + ("" if m == ref else mk(st.get((g, m, key)))))
            L.append(names.get(m, m) + " & " + " & ".join(cells) + r" \\")
    L += [r"\bottomrule", r"\end{tabular}"]
    open(os.path.join(out, "tab_frozen.tex"), "w").write("\n".join(L) + "\n")
    print("\n".join(L))

    # 配对差（文中引用）：全局 AMDE/AMDE-H/AMDE-PI − Flooding*；可观测 AMDE-C*/AMDE-PI-C* − Flooding*、− 最优加性基线
    J["diff"] = {}
    for key, sel, pairs in ((5, selG, [("AMDE", "Flooding"), ("AMDE-hold", "Flooding"), ("AMDE-PI", "Flooding"), ("AMDE-PI", "AMDE"),
                                        ("AMDE", "Flood-fresh"), ("AMDE", "FODAC"), ("AMDE", "PI-DAC"), ("AMDE-hold", "AMDE"), ("AMDE-C", "AMDE")]),
                            (11, selO, [("AMDE-C", "Flooding"), ("AMDE-PI-C", "Flooding"), ("AMDE-C", "FODAC"), ("AMDE-C", "PushSum"),
                                         ("AMDE-C", "PI-DAC"), ("AMDE-C", "AMDE"), ("AMDE-PI-C", "AMDE-C"), ("AMDE-C", "Flood-fresh")])):
        for a, b in pairs:
            for g, p in EG:
                x, y = R9.pair(R, p, resolve(a, g, sel), resolve(b, g, sel), key, EVAL)
                if len(x) < 5:
                    continue
                dd = x - y
                lo, hi = boot_ci(dd)
                J["diff"][f"{key}|{g}|{a}|{b}"] = dict(d=float(dd.mean()), lo=lo, hi=hi, p=float(wil(x, y)), tost=float(tost(dd, DELTA)), n=len(dd))
    for k, v in J["diff"].items():
        print(f"{k:45s} {v['d']:+.4f} [{v['lo']:+.4f},{v['hi']:+.4f}] p={v['p']:.2g} tost={v['tost']:.2g}")

    # ---------------- 分量表
    COMP_ROWS = ["FODAC", "PushSum", "PI-DAC", "AMDE", "AMDE-PI", "AMDE-hold", "AMDE-C", "Central", "Flooding"]

    def comp_table(groups, fname, base, sel, ref, rows):
        T = []
        for g, p in groups:
            rr = resolve(ref, g, sel)
            for m in rows:
                mm = resolve(m, g, sel)
                if mm == rr:
                    continue
                for k in range(6):
                    x, y = R9.pair(R, p, mm, rr, base + k, EVAL)
                    if len(x) >= 5:
                        T.append(((g, m, base + k), wil(x, y), float((x - y).mean())))
        adj = holm([t[1] for t in T]) if T else []
        s2 = {t[0]: (pa, t[2]) for t, pa in zip(T, adj)}
        L = [r"\begin{tabular}{llccccccc}", r"\toprule",
             r"Group & Method & Motion & Space & Safety & Topology & Task & Index & Comp.\ mean \\", r"\midrule"]
        for g, p in groups:
            first = True
            for m in rows:
                mm = resolve(m, g, sel)
                vals = [R9.mean(R, p, mm, base + k, EVAL) for k in range(6)]
                if vals[-1] != vals[-1]:
                    continue
                if m == "Central":
                    L.append(r"\cmidrule(l){2-9}")
                cells = [(f"{v:.4f}" if k == 5 else f"{v:.3f}") + ("" if m == ref else mk(s2.get((g, m, base + k)))) for k, v in enumerate(vals)]
                cells.append(f"{np.mean(vals[:5]):.3f}")
                L.append((GL[g] if first else "") + f" & {names.get(m, m)} & " + " & ".join(cells) + r" \\")
                first = False
            L.append(r"\midrule")
        L[-1] = r"\bottomrule"
        L.append(r"\end{tabular}")
        open(os.path.join(out, fname), "w").write("\n".join(L) + "\n")
        print(fname, len(T), "tests")
        return len(T)

    J["n_tests_comp"] = comp_table([EG[0], EG[2]], "tab_components.tex", 0, selG, "AMDE", COMP_ROWS)
    comp_table([EG[1]], "tab_comp_n24.tex", 0, selG, "AMDE", COMP_ROWS)
    comp_table(EG[3:], "tab_comp_tmpl.tex", 0, selG, "AMDE", COMP_ROWS)
    J["n_tests_comp_obs"] = comp_table(EG[:3], "tab_comp_obs.tex", 6, selO,
                                       "AMDE-C", ["FODAC", "PushSum", "PI-DAC", "AMDE", "AMDE-hold", "AMDE-C", "AMDE-PI-C", "Central", "Flooding", "Flood-fresh"])

    # ---------------- tab_resid：分量/分阶段（逐回合平均；分阶段为轮池化）+ 三项差 CI
    RM = [("AMDE", "AMDE"), ("AMDE-hold", "AMDE-H"), ("AMDE-orComp", "Oracle-comp"), ("AMDE-orEMA", "Oracle-EMA"), ("AMDE-orNow", "Oracle-now"), ("Flooding", "Flooding$^\\star$")]
    L = [r"\begin{tabular}{llccccc}", r"\toprule", r"$N$ & Method & Motion & Space & Index & Conn. & Part. \\", r"\midrule"]
    J["resid"] = {}
    for g, p in SG:
        tot = defaultdict(lambda: np.zeros((2, 13)))
        for cond, n, seed, acc, _, _ in R:
            if seed in EVAL and p(cond, n):
                for m, v in acc.items():
                    tot[m] += np.array(v)
        fr = tot["AMDE"][1, 12] / tot["AMDE"][:, 12].sum()
        first = True
        for m, nm in RM:
            mm = resolve(m, g, selG)
            if mm not in tot:
                continue
            em = [R9.mean(R, p, mm, k, EVAL) for k in (0, 1, 5)]
            c, q = tot[mm][0], tot[mm][1]
            conn, part = c[5] / max(c[12], 1), q[5] / max(q[12], 1)
            J["resid"][f"{g}|{m}"] = dict(motion=em[0], space=em[1], index=em[2], conn=conn, part=part, frac=float(fr))
            if m == "AMDE-orComp":
                L.append(r"\cmidrule(l){2-7}")
            head = (f"${g.split('=')[1]}$ ({fr:.0%})".replace("%", r"\%")) if first else ""
            L.append(f"{head} & {nm} & {em[0]:.3f} & {em[1]:.3f} & {em[2]:.4f} & {conn:.4f} & {part:.4f}" + r" \\")
            first = False
        # 三项差 CI
        vs = [R9.val(R, p, m, 5, EVAL) for m in R9.DEC]
        ks = sorted(set.intersection(*[set(v) for v in vs]))
        X = np.array([[v[k] for k in ks] for v in vs])
        terms = [X[0] - X[1], X[1] - X[2], X[2] - X[3]]
        cis = [boot_ci(t) for t in terms]
        J["resid"][f"{g}|terms"] = [[float(t.mean()), c[0], c[1]] for t, c in zip(terms, cis)]
        L.append(r"\cmidrule(l){2-7}")
        for nm, t, c in zip(("Mixing", "Partition", "Lag"), terms, cis):
            L.append(f" & $\\Delta$ {nm} & & & ${t.mean():+.4f}$ & " + r"\multicolumn{2}{c}{" + f"$[{c[0]:+.4f},{c[1]:+.4f}]$" + r"} \\")
        L.append(r"\midrule")
    L[-1] = r"\bottomrule"
    L.append(r"\end{tabular}")
    open(os.path.join(out, "tab_resid.tex"), "w").write("\n".join(L) + "\n")
    print("\n".join(L))

    # ---------------- tab_select（补充）
    FN = {"Flooding": "Flooding", "FODAC": "FODAC", "PushSum": "PushSum", "Legacy": "Legacy", "PI-DAC": "PI-DAC", "Flood-fresh": "Flood-fresh",
          "AMDE-C": "AMDE-C", "AMDE-PI-C": "AMDE-PI-C"}

    def short(m):
        return m.replace("Flood-", "").replace("FODAC-", "").replace("PushSum-", "").replace("Legacy-", "").replace("PIDAC-", "") \
                .replace("AMDE-PI-C-", "").replace("AMDE-C-", "")

    L = [r"\begin{tabular}{lcccccc}", r"\toprule", r" & \multicolumn{3}{c}{Global target} & \multicolumn{3}{c}{Observable target} \\",
         r"\cmidrule(lr){2-4}\cmidrule(lr){5-7}", r"Family & $N{=}12$ & $N{=}24$ & $N{=}48$ & $N{=}12$ & $N{=}24$ & $N{=}48$ \\", r"\midrule"]
    for fam in FN:
        if fam not in selG:
            continue
        cells = []
        for sel in (selG, selO):
            for g, _ in SG:
                m = sel[fam].get(g)
                sc = sel[fam]["_scores"].get(g, {}).get(m, float("nan"))
                cells.append(r"\texttt{" + short(m) + "} (" + f"{sc:.4f}" + ")" if m else "")
        L.append(FN[fam] + " & " + " & ".join(cells) + r" \\")
    L += [r"\bottomrule", r"\end{tabular}"]
    open(os.path.join(out, "tab_select.tex"), "w").write("\n".join(L).replace("_", r"\_") + "\n")

    # ---------------- tab_floodtune（补充，逐列最优加粗）
    fl = sorted(m for m in methods if FAM["Flooding"](m))
    sc = {m: [R9.mean(R, p, m, 5, SEL) for _, p in SG] for m in fl}
    sc = {m: v for m, v in sc.items() if all(x == x for x in v)}
    order = sorted(sc, key=lambda m: np.mean(sc[m]))
    colbest = [min(sc, key=lambda m: sc[m][i]) for i in range(3)]
    mbest = order[0]
    L = [r"\begin{tabular}{lcccc}", r"\toprule", r"Flooding variant & $N{=}12$ & $N{=}24$ & $N{=}48$ & Mean \\", r"\midrule"]
    for m in order:
        cells = [(r"\textbf{%.4f}" if colbest[i] == m else "%.4f") % sc[m][i] for i in range(3)]
        mm = np.mean(sc[m])
        cells.append((r"\textbf{%.4f}" if m == mbest else "%.4f") % mm)
        L.append(r"\texttt{" + m.replace("Flood-", "") + "} & " + " & ".join(cells) + r" \\")
    L += [r"\bottomrule", r"\end{tabular}"]
    open(os.path.join(out, "tab_floodtune.tex"), "w").write("\n".join(L) + "\n")

    # ---------------- tab_truth、tab_sens（补充，读 review9.json）
    if "truth" in S9:
        L = [r"\begin{tabular}{lcccccccc}", r"\toprule",
             r"Group & Mean & SD (within) & SD (between) & P5 & P50 & P95 & AMDE MAE & MAE / SD (within) \\", r"\midrule"]
        for g, _ in EG:
            t = S9["truth"].get(g)
            if t:
                L.append(f"{GL[g]} & {t['mean']:.3f} & {t['sd_within']:.3f} & {t['sd_between']:.3f} & {t['p5']:.3f} & {t['p50']:.3f} & {t['p95']:.3f} & {t['amde']:.4f} & {t['rel_sd']:.2f}" + r" \\")
        L += [r"\bottomrule", r"\end{tabular}"]
        open(os.path.join(out, "tab_truth.tex"), "w").write("\n".join(L) + "\n")
    if "index_sens" in S9:
        SN = {"geo": "geometric (paper)", "loo_motion": "without motion", "loo_space": "without space", "loo_safety": "without safety",
              "loo_topology": "without topology", "loo_task": "without task", "arith": "arithmetic mean", "eps0.05": r"$\epsilon=0.05$",
              "safety0.4": "safety weight $0.4$"}
        L = [r"\begin{tabular}{llccccc}", r"\toprule", r"Group & Index construction & Truth mean & AMDE & Flooding$^\star$ & Difference [95\% CI] & Diff./mean \\", r"\midrule"]
        for g, _ in SG:
            first = True
            for s in R9.SCHEMES:
                v = S9["index_sens"].get(f"{g}|{s}")
                if not v:
                    continue
                L.append((GL[g] if first else "") + f" & {SN[s]} & {v['truth']:.3f} & {v['means']['AMDE']:.4f} & {v['means']['Flood-k15-d60']:.4f} & "
                         f"${v['d']:+.4f}$ $[{v['lo']:+.4f},{v['hi']:+.4f}]$ & ${v['rel']:+.3f}$" + r" \\")
                first = False
            L.append(r"\midrule")
        L[-1] = r"\bottomrule"
        L.append(r"\end{tabular}")
        open(os.path.join(out, "tab_sens.tex"), "w").write("\n".join(L) + "\n")
    json.dump(J, open(os.path.join(os.path.dirname(js), "tables6.json"), "w"), indent=1, default=float)


if __name__ == "__main__":
    main()
