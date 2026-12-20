"""
论文表格（第六轮，TCYB 第 2 轮）：冻结设计验证（种子 21–40，新任务模板，调参基线）。

生成 docs/paper/tables/ 下：
  tab_frozen.tex      指数 MAE：行 = 方法，列 = 评估组（N=12 十个条件、N=24、N=48、子群数 2/6 的新模板）；†/‡ 相对 AMDE（Holm）
  tab_components.tex  分量 MAE：N=12 / 24 / 48 × 方法；†/‡ 相对 AMDE（Holm）
  tab_resid.tex       分阶段与对照分解：AMDE、AMDE-H、AMDE-T、AMDE-TH、Oracle-comp / -EMA / -now、调参 Flooding
  tab_comp_tmpl.tex   （补充材料）新模板 G=2 / G=6 的分量 MAE
基线的调参版本在种子 1–10 上选定（est_review8 的选参结果）。

用法：python3 -I Tools/est_paper_tables5.py <sweep10_dir> <review8.json> <tables_dir>
"""
import json
import os
import sys
from multiprocessing import Pool

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from est_experiments import load_runs  # noqa: E402
from est_review2 import holm, wil, load_agg  # noqa: E402
import est_review8 as R8  # noqa: E402

EVAL = R8.EVAL
SEL = R8.SEL
EG = R8.EG
GL = {"N=12": r"$N{=}12$", "N=24": r"$N{=}24$", "N=48": r"$N{=}48$", "N=24 G=2": r"$G{=}2$", "N=24 G=6": r"$G{=}6$"}
COMPK = ["mae_motion", "mae_space", "mae_safety", "mae_topology", "mae_task", "mae_SCI"]


def best_of(V, prefix_fn):
    ms = sorted({m for (_, _, m) in V if prefix_fn(m)})
    sc = {m: np.mean([R8.mean(V, p, m, "mae_SCI", SEL) for _, p in R8.SG]) for m in ms}
    sc = {m: v for m, v in sc.items() if v == v}
    if not sc:
        return min(ms, key=len), sc
    return min(sc, key=sc.get), sc


def mark(V, pred, m, k, store):
    if m == "AMDE":
        return ""
    t = store.get((pred, m, k))
    if t is None or t[0] >= 0.05:
        return ""
    return r"$^{\dagger}$" if t[1] > 0 else r"$^{\ddagger}$"


def tests_for(V, groups, methods, keys):
    T = []
    for g, p in groups:
        for m in methods:
            if m == "AMDE":
                continue
            for k in keys:
                x, y = R8.pair(V, p, m, "AMDE", k, EVAL)
                if len(x) < 5:
                    continue
                T.append(((g, m, k), wil(x, y), float((x - y).mean())))
    adj = holm([t[1] for t in T]) if T else []
    return {t[0]: (pa, t[2]) for t, pa in zip(T, adj)}, len(T)


def main():
    d, js, out = sys.argv[1], sys.argv[2], sys.argv[3]
    V = load_agg(d)
    S = json.load(open(js))
    fb = S["select"]["best"]
    fo, _ = best_of(V, lambda m: m == "FODAC" or m.startswith("FODAC-"))
    ps, _ = best_of(V, lambda m: m == "PushSum" or m.startswith("PushSum-"))
    lg, _ = best_of(V, lambda m: m == "Legacy" or m.startswith("Legacy-"))
    print("tuned:", fb, fo, ps, lg)
    rows = [("Legacy", "Legacy"), (lg, "Legacy$^\\star$"), ("FODAC", "FODAC"), (fo, "FODAC$^\\star$"), ("PushSum", "PushSum"),
            (ps, "PushSum$^\\star$"), ("AMDE", "AMDE"), ("AMDE-PI", "AMDE-PI"), ("AMDE-hold", "AMDE-H"), ("AMDE-PI-hold", "AMDE-PI-H"),
            ("Central", "Central"), ("Flooding", "Flooding"), (fb, "Flooding$^\\star$")]
    seen, R = set(), []
    for m, nm in rows:
        if m not in seen:
            seen.add(m)
            R.append((m, nm))
    aggonly = [m for m, _ in R if m not in ("Central", "Flooding", fb)]

    # ---------------- tab_frozen
    st, nt = tests_for(V, EG, [m for m, _ in R], ["mae_SCI"])
    L = [r"\begin{tabular}{l" + "c" * len(EG) + "}", r"\toprule",
         "Method & " + " & ".join(GL[g] for g, _ in EG) + r" \\", r"\midrule"]
    best = {g: min(aggonly, key=lambda m: R8.mean(V, p, m, "mae_SCI", EVAL)) for g, p in EG}
    for m, nm in R:
        if m == "Central":
            L.append(r"\midrule")
        cells = []
        for g, p in EG:
            v = R8.mean(V, p, m, "mae_SCI", EVAL)
            t = st.get((g, m, "mae_SCI"))
            mk = "" if (t is None or t[0] >= 0.05) else (r"$^{\dagger}$" if t[1] > 0 else r"$^{\ddagger}$")
            s = f"{v:.4f}"
            if m == best[g]:
                s = r"\textbf{" + s + "}"
            cells.append(s + mk)
        L.append(nm + " & " + " & ".join(cells) + r" \\")
    # 配对差 AMDE − Flooding*
    DIFF = {}
    L.append(r"\midrule")
    for ref, lab in ((fb, "Flooding$^\\star$"),):
        for m, nm in (("AMDE", "AMDE"), ("AMDE-hold", "AMDE-H")):
            cells = []
            for g, p in EG:
                x, y = R8.pair(V, p, m, ref, "mae_SCI", EVAL)
                dd = x - y
                lo, hi = R8.boot_ci(dd)
                cells.append(f"${dd.mean():+.4f}$")
                DIFF[f"{g}|{m}|{ref}"] = [float(dd.mean()), lo, hi]
            L.append(f"{nm} $-$ {lab} & " + " & ".join(cells) + r" \\")
    L += [r"\bottomrule", r"\end{tabular}"]
    open(os.path.join(out, "tab_frozen.tex"), "w").write("\n".join(L) + "\n")
    print("\n".join(L))
    print("tab_frozen tests:", nt)

    # ---------------- tab_components（N=12/24/48）
    CG = EG[:3]
    CM = [(fo, "FODAC$^\\star$"), (ps, "PushSum$^\\star$"), ("AMDE", "AMDE"), ("AMDE-PI", "AMDE-PI"), ("AMDE-hold", "AMDE-H"),
          ("Central", "Central"), (fb, "Flooding$^\\star$")]
    CM = list(dict(CM).items())
    st2, nt2 = tests_for(V, CG, [m for m, _ in CM], COMPK)

    def comp_table(groups, fname, store):
        L = [r"\begin{tabular}{llccccccc}", r"\toprule",
             r"Group & Method & Motion & Space & Safety & Topology & Task & Index & Comp.\ mean \\", r"\midrule"]
        for g, p in groups:
            first = True
            for m, nm in CM:
                vals = [R8.mean(V, p, m, k, EVAL) for k in COMPK]
                if vals[-1] != vals[-1]:
                    continue
                if m == "Central":
                    L.append(r"\cmidrule(l){2-9}")
                cells = []
                for k, v in zip(COMPK, vals):
                    t = store.get((g, m, k))
                    mk = "" if (t is None or t[0] >= 0.05) else (r"$^{\dagger}$" if t[1] > 0 else r"$^{\ddagger}$")
                    cells.append((f"{v:.4f}" if k == "mae_SCI" else f"{v:.3f}") + mk)
                cells.append(f"{np.mean(vals[:5]):.3f}")
                L.append((GL[g] if first else "") + f" & {nm} & " + " & ".join(cells) + r" \\")
                first = False
            L.append(r"\midrule")
        L[-1] = r"\bottomrule"
        L.append(r"\end{tabular}")
        open(os.path.join(out, fname), "w").write("\n".join(L) + "\n")
        print("\n".join(L))

    comp_table([CG[0], CG[2]], "tab_components.tex", st2)
    comp_table([CG[1]], "tab_comp_n24.tex", st2)
    print("tab_components tests:", nt2)
    st3, nt3 = tests_for(V, EG[3:], [m for m, _ in CM], COMPK)
    comp_table(EG[3:], "tab_comp_tmpl.tex", st3)
    print("tab_comp_tmpl tests:", nt3)

    # ---------------- tab_resid（分阶段，种子 21–40）
    runs = [r for r in load_runs(d) if r["seed"] in EVAL]
    with Pool(8) as pool:
        RR = pool.map(R8.ep_phase, runs)
    RM = [("AMDE", "AMDE"), ("AMDE-hold", "AMDE-H"),
          ("AMDE-orComp", "Oracle-comp"), ("AMDE-orEMA", "Oracle-EMA"), ("AMDE-orNow", "Oracle-now"), (fb, "Flooding$^\\star$")]
    st4, nt4 = tests_for(V, CG, ["AMDE-hold", "AMDE-TP1", "AMDE-TP1-hold"], ["mae_motion", "mae_space", "mae_SCI"])
    L = [r"\begin{tabular}{llccccc}", r"\toprule", r"$N$ & Method & Motion & Space & Index & Conn. & Part. \\", r"\midrule"]
    PH = {}
    for g, p in CG:
        tot = {}
        for cond, n, seed, acc, _ in RR:
            if not p(cond, n):
                continue
            for m, v in acc.items():
                tot[m] = tot.get(m, 0) + np.array(v)
        if "AMDE" not in tot:
            continue
        fr = tot["AMDE"][1, 6] / tot["AMDE"][:, 6].sum()
        first = True
        for m, nm in RM:
            if m not in tot:
                continue
            a = tot[m].sum(0)
            am = a[:6] / a[6]
            cm = tot[m][0, :6] / max(tot[m][0, 6], 1)
            pm = tot[m][1, :6] / max(tot[m][1, 6], 1)
            PH[f"{g}|{m}"] = dict(all=am.tolist(), conn=cm.tolist(), part=pm.tolist(), frac=float(fr))
            cells = []
            for k, j, f in (("mae_motion", 0, "{:.3f}"), ("mae_space", 1, "{:.3f}"), ("mae_SCI", 5, "{:.4f}")):
                t = st4.get((g, m, k))
                mk = "" if (t is None or t[0] >= 0.05) else (r"$^{\dagger}$" if t[1] > 0 else r"$^{\ddagger}$")
                cells.append(f.format(am[j]) + mk)
            cells += [f"{cm[5]:.4f}", f"{pm[5]:.4f}"]
            if m == "AMDE-orComp":
                L.append(r"\cmidrule(l){2-7}")
            head = (f"$" + g.split("=")[1] + "$" + f" ({fr:.0%})".replace("%", r"\%")) if first else ""
            L.append(f"{head} & {nm} & " + " & ".join(cells) + r" \\")
            first = False
        L.append(r"\midrule")
    L[-1] = r"\bottomrule"
    L.append(r"\end{tabular}")
    open(os.path.join(out, "tab_resid.tex"), "w").write("\n".join(L) + "\n")
    print("\n".join(L))
    print("tab_resid tests:", nt4)
    json.dump(dict(diff=DIFF, tuned=dict(flood=fb, fodac=fo, pushsum=ps, legacy=lg), phase=PH, n_tests=dict(frozen=nt, comp=nt2, tmpl=nt3, resid=nt4)),
              open(os.path.join(os.path.dirname(js), "tables5.json"), "w"), indent=1)


if __name__ == "__main__":
    main()
