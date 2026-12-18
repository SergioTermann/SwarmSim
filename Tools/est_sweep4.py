"""
sweep4 的分析主体（由 est_review2.py sweep4 调用）。

前提：<sweep4_dir>/aggregate.csv 已由 est_experiments.py report 生成。
"""
import csv
import math
import os
from collections import defaultdict

import numpy as np

from est_experiments import load_runs, opn
from est_review2 import (COMP, COMP5, N12, LABEL, boot_ci, holm, wil, load_agg, get, paired, mean, load_mnodes, gsci, rng)

SPACING = 420.0  # 理想间距（仿真单位），重建误差以它为单位


def mrow(emit, cells):
    emit("| " + " | ".join(str(c) for c in cells) + " |")


# ===========================================================================
# M4：基线等预算调参
# ===========================================================================
FAMILIES = {
    "Legacy": ["Legacy", "Legacy-a0.05", "Legacy-a0.3", "Legacy-a0.5"],
    "FODAC": ["FODAC", "FODAC-k0.5-l0", "FODAC-k1-l0.02", "FODAC-k1-l0.1", "FODAC-k0.5-l0.02", "FODAC-k0.5-l0.1"],
    "PushSum": ["PushSum", "PushSum-T5", "PushSum-T10", "PushSum-T40"],
    "AMDE": ["AMDE", "AMDE-gmin0.01", "AMDE-gmin0.1", "AMDE-gmax0.15", "AMDE-gmax0.6", "AMDE-Tb3", "AMDE-Tb12", "AMDE-ttl2", "AMDE-ttl5"],
}


def sec_tuning(V, S, emit):
    emit("## M4：基线等预算调参（选择种子 1–5，报告种子 6–20）")
    emit()
    sel, evs = set(range(1, 6)), set(range(6, 21))
    chosen = {}
    emit("每族在选择种子上按 N=12 十个条件的平均指数 MAE 选一个配置。AMDE 族为默认值与 8 个单参数变体（与正文敏感性分析相同）；"
         "FODAC 族为增益 {0.5, 1} × 向本机输入的泄漏率 {0, 0.02, 0.1}；PushSum 族为重启周期 {5, 10, 20, 40} s；Legacy 族为锚定系数 {0.05, 0.15, 0.3, 0.5}。")
    emit()
    emit("**表 M4-1  各配置在选择种子 / 评估种子上的 N=12 平均指数 MAE（*：选中）**")
    emit()
    mrow(emit, ["族", "配置", "选择种子", "评估种子"])
    mrow(emit, ["---"] * 4)
    S["tuning"] = {}
    for fam, cfgs in FAMILIES.items():
        scores = {}
        for c in cfgs:
            s1 = np.mean([mean(V, cd, 12, c, seeds=sel) for cd in N12])
            s2 = np.mean([mean(V, cd, 12, c, seeds=evs) for cd in N12])
            scores[c] = (s1, s2)
        best = min(scores, key=lambda c: scores[c][0])
        chosen[fam] = best
        S["tuning"][fam] = dict(chosen=best, scores=scores)
        for c in cfgs:
            mrow(emit, [fam, c + (" *" if c == best else ""), f"{scores[c][0]:.4f}", f"{scores[c][1]:.4f}"])
    emit()
    # 选中配置之间在评估种子上的比较
    cells = [(c, 12) for c in N12] + [(c, n) for c in ("E1", "E6") for n in (24, 48)]
    meths = [chosen["Legacy"], chosen["FODAC"], chosen["PushSum"], "Flooding"]
    ref = chosen["AMDE"]
    tests = []
    for (cd, n) in cells:
        for m in meths:
            x, y = paired(V, cd, n, m, ref, seeds=evs)
            tests.append(((cd, n, m), wil(x, y), (x - y).mean() if len(x) else float("nan")))
    ph = holm([t[1] for t in tests])
    P = {t[0]: (p, t[2]) for t, p in zip(tests, ph)}
    emit(f"**表 M4-2  选中配置在评估种子（6–20）上的指数 MAE；†/‡：Holm 校正后显著差于/优于 {ref}（{len(tests)} 次检验）**")
    emit()
    hdr = [ref, "AMDE"] + meths
    mrow(emit, ["条件", "N"] + hdr)
    mrow(emit, ["---"] * (2 + len(hdr)))
    S["tuning"]["eval"] = {}
    win = defaultdict(int)
    for (cd, n) in cells:
        row = [LABEL.get(cd, cd), n]
        for m in hdr:
            v = mean(V, cd, n, m, seeds=evs)
            mk = ""
            if (cd, n, m) in P:
                p, dlt = P[(cd, n, m)]
                if p < 0.05:
                    mk = "†" if dlt > 0 else "‡"
                    win[(m, mk)] += 1
            row.append(f"{v:.4f}{mk}")
            S["tuning"]["eval"][f"{cd}|{n}|{m}"] = v
        mrow(emit, row)
    emit()
    S["tuning"]["wins"] = {f"{k[0]}{k[1]}": v for k, v in win.items()}
    # 默认 AMDE（未调参）对调参后的基线
    emit(f"**表 M4-3  未调参的默认 AMDE 对调参后的基线（评估种子 6–20）：配对差值（基线 − AMDE）与 Holm 校正后的显著单元格数（{len(cells)} 个单元格）**")
    emit()
    mrow(emit, ["基线", "N=12 平均差值", "N=12：AMDE 显著更准", "N=24：AMDE 显著更准", "N=48：AMDE 显著更准 / 显著更差"])
    mrow(emit, ["---"] * 5)
    tests2 = []
    for m in (chosen["FODAC"], chosen["PushSum"], chosen["Legacy"]):
        for (cd, n) in cells:
            x, y = paired(V, cd, n, m, "AMDE", seeds=evs)
            tests2.append((m, cd, n, wil(x, y), (x - y).mean()))
    ph2 = holm([t[3] for t in tests2])
    S["tuning"]["default_vs_tuned"] = {}
    for m in (chosen["FODAC"], chosen["PushSum"], chosen["Legacy"]):
        rs = [(t, p) for t, p in zip(tests2, ph2) if t[0] == m]
        d12 = np.mean([t[4] for t, p in rs if t[2] == 12])
        c = lambda nn, sgn: sum(1 for t, p in rs if t[2] == nn and p < 0.05 and np.sign(t[4]) == sgn)
        S["tuning"]["default_vs_tuned"][m] = dict(mean_diff_n12=float(d12), win12=c(12, 1), win24=c(24, 1), win48=c(48, 1), lose48=c(48, -1))
        mrow(emit, [m, f"{d12:+.4f}", f"{c(12, 1)} / 10", f"{c(24, 1)} / 2", f"{c(48, 1)} / {c(48, -1)}（共 2）"])
    emit()
    return chosen


# ===========================================================================
# M2：量化与包长相关丢包
# ===========================================================================
def sec_bytes(V, S, emit):
    emit("## M2：统一量化口径与包长相关丢包")
    emit()
    ms = ["AMDE", "AMDE-q24", "AMDE-q16", "AMDE-PI", "AMDE-RQ", "AMDE-row2b", "Flooding", "Flood-q16"]
    cells = [("E1", 12), ("E6", 12), ("E1", 24), ("E6", 24), ("E1", 48), ("E6", 48)]
    emit("**表 M2-1  量化变体：指数 MAE / 空间分量 MAE / 平均字节（种子 1–20）**")
    emit()
    emit("AMDE-q24 / q16：加性层 running sum 与份额以 24 / 16 位定点、按模传输（位置以地面站为原点，间隔超过 4 s 的邻居按重新接触处理）；"
         "Flood-q16：位置、速度、最近邻距离按 16 位定点量化后再参与计算；AMDE-RQ：幂迭代改用 Rayleigh 商读出 λ2；"
         "AMDE-row2b：链路行质量量化为 2 位。")
    emit()
    mrow(emit, ["条件", "N"] + ms)
    mrow(emit, ["---"] * (2 + len(ms)))
    S["quant"] = {}
    for cd, n in cells:
        row = [cd, n]
        for m in ms:
            a, sp, b = mean(V, cd, n, m), mean(V, cd, n, m, "mae_space"), mean(V, cd, n, m, "bytes")
            row.append(f"{a:.4f} / {sp:.3f} / {b:.0f}")
            S["quant"][f"{cd}|{n}|{m}"] = dict(sci=a, space=sp, bytes=b)
        mrow(emit, row)
    emit()
    # 量化的配对检验（相对 AMDE、Flooding）
    emit("**表 M2-2  量化的影响：配对差值（变体 − 原方法，指数 MAE）与 bootstrap 95% CI**")
    emit()
    mrow(emit, ["条件", "N", "q24 − AMDE", "q16 − AMDE", "q16 − q24", "Flood-q16 − Flooding", "topology：RQ − PI", "topology：row2b − AMDE"])
    mrow(emit, ["---"] * 8)
    for cd, n in cells:
        row = [cd, n]
        for a, b, key in (("AMDE-q24", "AMDE", "mae_SCI"), ("AMDE-q16", "AMDE", "mae_SCI"), ("AMDE-q16", "AMDE-q24", "mae_SCI"),
                          ("Flood-q16", "Flooding", "mae_SCI"), ("AMDE-RQ", "AMDE-PI", "mae_topology"), ("AMDE-row2b", "AMDE", "mae_topology")):
            x, y = paired(V, cd, n, a, b, key)
            d = x - y
            lo, hi = boot_ci(d)
            row.append(f"{d.mean():+.4f} [{lo:+.4f}, {hi:+.4f}]")
        mrow(emit, row)
    emit()

    # 包长相关丢包
    ms2 = ["FODAC", "PushSum", "AMDE", "AMDE-q16", "AMDE-PI", "AMDE-B256", "AMDE-B512", "Flooding", "Flood-B256", "Flood-B512", "Central"]
    sd = set(range(1, 11))
    emit("**表 M2-3  包长相关丢包（等效误比特率 5×10⁻⁵，100 B 包额外丢失 4%，1000 B 丢失 33%，5000 B 丢失 86%）："
         "指数 MAE（理想链路下同种子的值），种子 1–10；†/‡：Holm 校正后显著差于/优于 AMDE**")
    emit()
    tests = []
    cells2 = [(c, n) for c in ("E1", "E6") for n in (12, 24, 48)]
    for cd, n in cells2:
        for m in ms2:
            if m == "AMDE":
                continue
            x, y = paired(V, cd + "p5e-05", n, m, "AMDE")
            tests.append(((cd, n, m), wil(x, y), (x - y).mean() if len(x) else 0))
    ph = holm([t[1] for t in tests])
    P = {t[0]: (p, t[2]) for t, p in zip(tests, ph)}
    mrow(emit, ["条件", "N"] + ms2)
    mrow(emit, ["---"] * (2 + len(ms2)))
    S["sizeloss"] = {}
    for cd, n in cells2:
        row = [cd, n]
        for m in ms2:
            v = mean(V, cd + "p5e-05", n, m)
            v0 = mean(V, cd, n, m, seeds=sd)
            mk = ""
            if (cd, n, m) in P and P[(cd, n, m)][0] < 0.05:
                mk = "†" if P[(cd, n, m)][1] > 0 else "‡"
            row.append(f"{v:.4f}{mk} ({v0:.4f})")
            S["sizeloss"][f"{cd}|{n}|{m}"] = dict(per=v, ideal=v0, bytes=mean(V, cd + "p5e-05", n, m, "bytes"))
        mrow(emit, row)
    emit()
    emit("每格只有 10 个种子，Holm 校正（60 次）后配对 Wilcoxon 的最小可达 p 值约为 0.12，因此表中不可能出现显著标记；下表改报配对差值。")
    emit()
    emit("**表 M2-3b  包长相关丢包 − 理想链路（同种子配对，指数 MAE），bootstrap 95% CI；以及包长丢包下 方法 − AMDE 的配对差值**")
    emit()
    ms3 = ["FODAC", "AMDE", "AMDE-PI", "AMDE-B512", "Flooding", "Flood-B256"]
    mrow(emit, ["条件", "N"] + [f"{m}：丢包−理想" for m in ms3] + ["PI − AMDE", "Flooding − AMDE"])
    mrow(emit, ["---"] * (2 + len(ms3) + 2))
    S["sizeloss_diff"] = {}
    for cd, n in cells2:
        row = [cd, n]
        for m in ms3:
            a_, b_ = get(V, cd + "p5e-05", n, m, "mae_SCI"), get(V, cd, n, m, "mae_SCI", sd)
            ss = sorted(set(a_) & set(b_))
            dd = np.array([a_[x] - b_[x] for x in ss])
            lo, hi = boot_ci(dd)
            row.append(f"{dd.mean():+.4f} [{lo:+.4f}, {hi:+.4f}]")
            S["sizeloss_diff"][f"{cd}|{n}|{m}"] = [float(dd.mean()), lo, hi]
        for m in ("AMDE-PI", "Flooding"):
            x, y = paired(V, cd + "p5e-05", n, m, "AMDE")
            lo, hi = boot_ci(x - y)
            row.append(f"{(x - y).mean():+.4f} [{lo:+.4f}, {hi:+.4f}]")
        mrow(emit, row)
    emit()
    emit("**表 M2-4  包长相关丢包下的平均字节（括号内为理想链路）**")
    emit()
    mrow(emit, ["条件", "N"] + ms2)
    mrow(emit, ["---"] * (2 + len(ms2)))
    for cd, n in cells2:
        mrow(emit, [cd, n] + [f"{mean(V, cd + 'p5e-05', n, m, 'bytes'):.0f} ({mean(V, cd, n, m, 'bytes', seeds=sd):.0f})" for m in ms2])
    emit()


# ===========================================================================
# M3：直径与规模、决策层指标
# ===========================================================================
def sec_diam(V, S, emit):
    emit("## M3a：固定规模、改变通信半径（直径）")
    emit()
    cfgs = [("E1r0.6", 12), ("E1", 12), ("E1r0.7", 24), ("E1", 24), ("E1r1.4", 24), ("E1r1.4", 48), ("E1r2", 48), ("E1", 48)]
    ms = ["FODAC", "PushSum", "AMDE", "AMDE-PI", "Central", "Flooding"]
    sd = set(range(1, 11))
    emit("E1，种子 1–10。通信半径倍率同时作用于集群自身的通信（集群行为随之改变）。直径为在役 UAV 最大连通分量的跳数直径（回合内平均），分量数为连通分量个数。")
    emit()
    mrow(emit, ["条件", "N", "直径", "分量数"] + ms + ["FODAC − AMDE"])
    mrow(emit, ["---"] * (5 + len(ms)))
    S["diam"] = {}
    pts = []
    for cd, n in cfgs:
        dm, nc = mean(V, cd, n, "AMDE", "diam", sd), mean(V, cd, n, "AMDE", "ncomp", sd)
        x, y = paired(V, cd, n, "FODAC", "AMDE", seeds=sd)
        d = x - y
        lo, hi = boot_ci(d)
        vals = {m: mean(V, cd, n, m, seeds=sd) for m in ms}
        S["diam"][f"{cd}|{n}"] = dict(diam=dm, ncomp=nc, **vals, fodac_gap=[float(d.mean()), lo, hi])
        mrow(emit, [cd, n, f"{dm:.2f}", f"{nc:.2f}"] + [f"{vals[m]:.4f}" for m in ms] + [f"{d.mean():+.4f} [{lo:+.4f}, {hi:+.4f}]"])
        for s, r in V.get((cd, n, "AMDE"), {}).items():
            if s in sd:
                pts.append((n, r["diam"], r["ncomp"], r["mae_SCI"], V[(cd, n, "Flooding")][s]["mae_SCI"]))
    emit()
    P = np.array(pts)
    X = np.c_[np.ones(len(P)), np.log2(P[:, 0]), P[:, 1], P[:, 2]]
    for name, y in (("AMDE", P[:, 3]), ("AMDE − Flooding", P[:, 3] - P[:, 4])):
        b, *_ = np.linalg.lstsq(X, y, rcond=None)
        res = y - X @ b
        s2 = res @ res / (len(y) - X.shape[1])
        se = np.sqrt(np.diag(s2 * np.linalg.inv(X.T @ X)))
        r2 = 1 - res @ res / ((y - y.mean()) @ (y - y.mean()))
        emit(f"- 回合级线性回归（{len(y)} 个回合）：{name} 指数 MAE = {b[0]:.4f} + {b[1]:+.4f}·log2 N (±{1.96 * se[1]:.4f}) "
             f"{b[2]:+.4f}·直径 (±{1.96 * se[2]:.4f}) {b[3]:+.4f}·分量数 (±{1.96 * se[3]:.4f})，R²={r2:.2f}")
        S["diam"][f"reg|{name}"] = dict(coef=b.tolist(), ci=(1.96 * se).tolist(), r2=float(r2))
    emit()


def decision_metrics(D, tau, delay_win=30.0):
    """逐机逐轮：真值 SCI < τ 为“应触发”；返回 (漏报率, 误报率, 检测时延中位数, 漏检比例)"""
    t, node, est, tru = D["t"], D["node"], D["est"][:, 5], D["truth"][:, 5]
    pos, alarm = tru < tau, est < tau
    miss = float((pos & ~alarm).sum() / max(1, pos.sum()))
    fa = float((~pos & alarm).sum() / max(1, (~pos).sum()))
    # 真值下穿 τ 且至少保持 5 s 的时刻；各机首次报警的时延
    ts = np.unique(t)
    tv = {}
    for tt, v in zip(t, tru):
        tv[tt] = v
    tr = np.array([tv[x] for x in ts])
    onsets = []
    for k in range(1, len(ts)):
        if tr[k] < tau <= tr[k - 1]:
            j = k
            while j < len(ts) and tr[j] < tau:
                j += 1
            if ts[min(j, len(ts) - 1)] - ts[k] >= 5:
                onsets.append(ts[k])
    delays, misses = [], 0
    for on in onsets:
        for nd in np.unique(node):
            k = (node == nd) & (t >= on) & (t <= on + delay_win) & alarm
            if k.any():
                delays.append(t[k].min() - on)
            else:
                misses += 1
    nev = len(delays) + misses
    return miss, fa, (float(np.median(delays)) if delays else float("nan")), (misses / nev if nev else float("nan")), nev, float(pos.mean())


def sec_decision(runs, S, emit):
    emit("## M3b：决策层指标（以 SCI 低于阈值 τ 作为重新集结触发）")
    emit()
    ms = ["Legacy", "FODAC", "PushSum", "AMDE", "AMDE-PI", "Central", "Flooding"]
    groups = [("N=12（10 个条件）", lambda m: m["n"] == 12 and m["cond"] in N12), ("N=24（E1、E6）", lambda m: m["n"] == 24 and m["cond"] in ("E1", "E6")),
              ("N=48（E1、E6）", lambda m: m["n"] == 48 and m["cond"] in ("E1", "E6"))]
    taus = [0.05, 0.08, 0.12]
    emit("逐机逐轮判定（t ≥ 30 s）：真值 SCI < τ 为应触发。漏报率 = 应触发轮次中未触发的比例；误报率 = 不应触发轮次中触发的比例；"
         "时延 = 真值下穿 τ（并保持 ≥5 s）后各机首次触发的时间（30 s 内未触发记为漏检）。各回合等权平均。")
    emit()
    S["decision"] = {}
    for gname, pred in groups:
        sel = [m for m in runs if pred(m) and m.get("size_ber", 0) == 0 and m.get("range_scale", 1) == 1]
        acc = defaultdict(list)
        for meta in sel:
            M = load_mnodes(meta)
            for m in ms:
                if m not in M:
                    continue
                D = M[m]
                k = D["t"] >= 30
                D = {kk: v[k] for kk, v in D.items()}
                for tau in taus:
                    acc[(m, tau)].append(decision_metrics(D, tau))
        emit(f"**{gname}，{len(sel)} 个回合：漏报率 / 误报率 / 时延中位数（s）/ 漏检比例**")
        emit()
        mrow(emit, ["τ", "真值 < τ 的轮次占比"] + ms)
        mrow(emit, ["---"] * (2 + len(ms)))
        for tau in taus:
            cells = []
            for m in ms:
                a = np.array(acc[(m, tau)], float)
                if not len(a):
                    cells.append("—")
                    continue
                cells.append(f"{np.nanmean(a[:, 0]):.3f} / {np.nanmean(a[:, 1]):.3f} / {np.nanmedian(a[:, 2]):.1f} / {np.nansum(a[:, 3] * a[:, 4]) / max(1, np.nansum(a[:, 4])):.2f}")
                S["decision"][f"{gname}|{tau}|{m}"] = dict(miss=float(np.nanmean(a[:, 0])), fa=float(np.nanmean(a[:, 1])),
                                                          delay=float(np.nanmedian(a[:, 2])), undetected=float(np.nansum(a[:, 3] * a[:, 4]) / max(1, np.nansum(a[:, 4]))))
            frac_pos = np.nanmean([x[5] for x in acc[("AMDE", tau)]]) if acc[("AMDE", tau)] else float("nan")
            mrow(emit, [tau, f"{frac_pos:.2f}"] + cells)
        emit()


# ===========================================================================
# M5：ε 敏感性与安全分量诊断
# ===========================================================================
def sec_eps(runs, S, emit):
    emit("## M5b：指数下限 ε 的敏感性与安全分量诊断")
    emit()
    ms = ["Legacy", "FODAC", "PushSum", "AMDE", "AMDE-PI", "Central", "Flooding"]
    epss = [1e-4, 1e-3, 1e-2, 5e-2]
    groups = [("N=12（10 个条件）", lambda m: m["n"] == 12 and m["cond"] in N12), ("N=48（E1、E6）", lambda m: m["n"] == 48 and m["cond"] in ("E1", "E6"))]
    S["eps"], S["safety"] = {}, {}
    for gname, pred in groups:
        sel = [m for m in runs if pred(m) and m.get("size_ber", 0) == 0 and m.get("range_scale", 1) == 1]
        per = defaultdict(list)
        diag = defaultdict(list)
        for meta in sel:
            M = load_mnodes(meta)
            for m in ms:
                if m not in M:
                    continue
                D = M[m]
                k = D["t"] >= 30
                est, tru, aux = D["est"][k], D["truth"][k], D["aux"][k]
                for e in epss:
                    per[(m, e)].append(np.abs(gsci(est[:, :5], e) - gsci(tru[:, :5], e)).mean())
                z = (est[:, 2] < 0.01) & (tru[:, 2] > 0.05)
                diag[m].append((z.mean(), (tru[:, 2] < 0.01).mean(), (est[:, 2] < 0.01).mean(),
                                np.median(aux[z]) if z.any() and (aux[z] >= 0).any() else np.nan,
                                np.median(aux[~z & (aux >= 0)]) if (~z & (aux >= 0)).any() else np.nan))
        emit(f"**表 M5-ε  {gname}（{len(sel)} 个回合）：不同 ε 下重算的指数 MAE（真值与估计用同一 ε）；括号内为该 ε 下的名次**")
        emit()
        mrow(emit, ["ε"] + ms)
        mrow(emit, ["---"] * (1 + len(ms)))
        for e in epss:
            v = {m: float(np.mean(per[(m, e)])) for m in ms if per[(m, e)]}
            order = sorted(v, key=v.get)
            mrow(emit, [f"{e:g}"] + [f"{v[m]:.4f} ({order.index(m) + 1})" if m in v else "—" for m in ms])
            for m in v:
                S["eps"][f"{gname}|{e}|{m}"] = v[m]
        emit()
        emit(f"**表 M5-safety  {gname}：安全分量“估计为 0、真值 > 0.05”的机·轮占比；真值 < 0.01 占比；估计 < 0.01 占比；"
             "统计量层方法另给出这些机·轮与其余机·轮上最小间距记录年龄的中位数（s）**")
        emit()
        mrow(emit, ["方法", "估计≈0 且真值>0.05", "真值<0.01", "估计<0.01", "记录年龄（置零时）", "记录年龄（其余）"])
        mrow(emit, ["---"] * 6)
        for m in ms:
            a = np.array(diag[m], float)
            if not len(a):
                continue
            S["safety"][f"{gname}|{m}"] = np.nanmean(a, 0).tolist()
            mrow(emit, [m, f"{np.nanmean(a[:, 0]):.3f}", f"{np.nanmean(a[:, 1]):.3f}", f"{np.nanmean(a[:, 2]):.3f}",
                        f"{np.nanmedian(a[:, 3]):.1f}" if m not in ("Legacy", "Central", "Flooding") else "—",
                        f"{np.nanmedian(a[:, 4]):.1f}" if m not in ("Legacy", "Central", "Flooding") else "—"])
        emit()


# ===========================================================================
# M1：重建攻击
# ===========================================================================
def load_geo(meta):
    base = meta["summary"].replace("_summary.csv", "")
    G = defaultdict(dict)
    with opn(base + "_geo.csv") as fh:
        rd = csv.reader(fh)
        next(rd)
        for r in rd:
            G[r[0]][int(r[1])] = (float(r[2]), float(r[3]), float(r[4]), int(r[5]), int(r[6]))
    E = defaultdict(list)
    with opn(base + "_edges.csv") as fh:
        rd = csv.reader(fh)
        next(rd)
        for r in rd:
            E[r[0]].append((int(r[1]), int(r[2]), float(r[3])))
    return G, E


def quantq(q, bits):
    if bits is None:
        return q
    L = (1 << bits) - 1
    return 0.12 + 0.88 * np.round(np.clip((q - 0.12) / 0.88, 0, 1) * L) / L


def sp_complete(Dm):
    """Floyd–Warshall：只给已知边长的矩阵补全为最短路距离"""
    D = Dm.copy()
    n = len(D)
    for k in range(n):
        D = np.minimum(D, D[:, k:k + 1] + D[k:k + 1, :])
    return D


def cmds(D, dim=2):
    n = len(D)
    J = np.eye(n) - 1.0 / n
    B = -0.5 * J @ (D ** 2) @ J
    w, v = np.linalg.eigh(B)
    idx = np.argsort(w)[::-1][:dim]
    return v[:, idx] * np.sqrt(np.maximum(w[idx], 0))


def smacof(X, D, W, it=150):
    """加权应力最小化（Guttman 变换）；W 为 0/1 权重（只用已知边）"""
    n = len(X)
    V = -W.copy()
    np.fill_diagonal(V, W.sum(1))
    Vp = np.linalg.pinv(V)
    for _ in range(it):
        dx = np.sqrt(((X[:, None, :] - X[None, :, :]) ** 2).sum(-1)) + 1e-9
        Bm = -W * D / dx
        np.fill_diagonal(Bm, 0)
        np.fill_diagonal(Bm, -Bm.sum(1))
        X = Vp @ Bm @ X
    return X


def similarity_fit(A, B, scale=True):
    """求 s,R,t 使 s·A R + t ≈ B（允许反射）"""
    ma, mb = A.mean(0), B.mean(0)
    A0, B0 = A - ma, B - mb
    U, s, Vt = np.linalg.svd(A0.T @ B0)
    R = U @ Vt
    sc = s.sum() / max(1e-12, (A0 ** 2).sum()) if scale else 1.0
    return lambda Z: sc * (Z - ma) @ R + mb


def attack_snapshot(pos, edges, att, mode):
    """被俘中继 att 的重建。返回 dict：一跳之外个体数、其中位于攻击者所在分量（可重建）的个体上的误差
    （锚点对齐 / 全局最佳对齐 / 只放在质心），单位为理想间距"""
    ids = sorted(pos)
    ix = {k: i for i, k in enumerate(ids)}
    n = len(ids)
    P = np.array([pos[k][:2] for k in ids])
    nb = {att}
    for a, b, q in edges:
        if a == att:
            nb.add(b)
        if b == att:
            nb.add(a)
    far = np.array([k not in nb for k in ids])
    Dm = np.full((n, n), np.inf)
    np.fill_diagonal(Dm, 0)
    W = np.zeros((n, n))
    for a, b, q in edges:
        if a not in ix or b not in ix:
            continue
        if mode == "hop":
            d = 1.0
        else:
            qq = quantq(q, 8 if mode == "q8" else 2)
            R = 0.5 * ((2600 if pos[a][3] else 1500) + (2600 if pos[b][3] else 1500))
            d = R * math.sqrt(max(0.0, 1 - qq))
        Dm[ix[a], ix[b]] = Dm[ix[b], ix[a]] = d
        W[ix[a], ix[b]] = W[ix[b], ix[a]] = 1
    comp = np.isfinite(sp_complete(np.where(np.isfinite(Dm), 1, np.inf))[ix[att]])
    tgt = far & comp
    res = dict(far=int(far.sum()), tgt=int(tgt.sum()))
    if tgt.sum() == 0:
        return res
    ctr = P[comp].mean(0)  # 攻击者分量的质心（汇总量可给出）
    res["centroid"] = np.sqrt(((P[tgt] - ctr) ** 2).sum(1)) / SPACING
    ci = np.flatnonzero(comp)
    Ds = sp_complete(Dm[np.ix_(ci, ci)])
    X = cmds(Ds)
    if mode != "hop":
        X = smacof(X, np.where(W[np.ix_(ci, ci)] > 0, Dm[np.ix_(ci, ci)], 0), W[np.ix_(ci, ci)])
    Pt = P[ci]
    tg = tgt[ci]
    anc = np.array([ids[i] in nb for i in ci])
    res["best"] = np.sqrt(((similarity_fit(X, Pt)(X) - Pt) ** 2).sum(1))[tg] / SPACING
    if anc.sum() >= 3:
        # 锚点（攻击者及其一跳邻居）只够定刚体变换；尺度由距离模型给出（跳数模式另估尺度）
        res["anchor"] = np.sqrt(((similarity_fit(X[anc], Pt[anc], scale=(mode == "hop"))(X) - Pt) ** 2).sum(1))[tg] / SPACING
    return res


def sec_attack(runs, S, emit):
    emit("## M1：被俘中继的相对位置重建攻击")
    emit()
    emit("攻击者：随机一架在役 UAV 被俘，持有某一时刻其所在连通分量的全部链路状态行（当前邻接与链路质量，按协议量化）、"
         "自身与一跳邻居的状态（所有协议都有），以及加性层给出的质心。重建：链路质量按距离模型反解边长 d = R·sqrt(1−q)"
         "（R 由机型确定；视距遮挡与干扰未知，会使边长被高估），最短路补全 + 经典 MDS + SMACOF 应力最小化（只用已知边）；"
         "“只有邻接”时以跳数为距离（MDS-MAP，尺度由锚点估计）。对齐：用攻击者与其一跳邻居（真实位置已知）做刚体对齐（需 ≥3 个锚点），"
         "即实际攻击者能做的对齐；“形状”为对真值的最佳相似对齐。误差只统计攻击者一跳之外、但与其连通的个体（约束要保护、且行可达的对象），"
         "单位为理想间距 420；对照“质心”为只知道汇总量时把这些个体放在分量质心的误差（AMDE-PI 的情形）。每回合每 20 s 一个快照。"
         "泛洪中继直接持有全体位置（16 位量化），误差约为 0。")
    emit()
    modes = [("q8", "AMDE：8 位质量（正文配置）"), ("q2", "2 位质量"), ("hop", "只有邻接（跳数）")]
    groups = [(n, lambda m, n=n: m["n"] == n and m["cond"] in ("E1", "E6") and m.get("size_ber", 0) == 0 and m.get("range_scale", 1) == 1) for n in (12, 24, 48)]
    mrow(emit, ["N", "快照", "一跳之外个体占比", "其中与攻击者连通", "质心（只有汇总量）"] + [f"{lab}：锚点对齐（形状）" for _, lab in modes] + ["8 位质量：误差 <0.5 间距的比例"])
    mrow(emit, ["---"] * (6 + len(modes)))
    S["attack"] = {}
    for n, pred in groups:
        sel = [m for m in runs if pred(m)]
        acc = defaultdict(list)
        farf, tgtf, snaps = [], [], 0
        for meta in sel:
            G, E = load_geo(meta)
            for t in sorted(G, key=float):
                if float(t) < 30 or int(round(float(t))) % 20 > 1:
                    continue
                pos = G[t]
                if len(pos) < 5:
                    continue
                att = int(rng.choice(sorted(pos)))
                snaps += 1
                for mode, _ in modes:
                    r = attack_snapshot(pos, E[t], att, mode)
                    if mode == "q8":
                        farf.append(r["far"] / (len(pos) - 1))
                        tgtf.append(r["tgt"] / max(1, r["far"]) if r["far"] else np.nan)
                        if "centroid" in r:
                            acc["centroid"].append(r["centroid"])
                    for k in ("anchor", "best"):
                        if k in r:
                            acc[(mode, k)].append(r[k])
        if not snaps:
            continue
        cat = {k: np.concatenate(v) if v else np.array([]) for k, v in acc.items()}
        rms = lambda a: float(np.sqrt((a ** 2).mean())) if len(a) else float("nan")
        med = lambda a: float(np.median(a)) if len(a) else float("nan")
        cells = [n, snaps, f"{np.mean(farf):.2f}", f"{np.nanmean(tgtf):.2f}", f"{med(cat['centroid']):.2f}"]
        S["attack"][n] = dict(snapshots=snaps, far_frac=float(np.mean(farf)), connected_frac=float(np.nanmean(tgtf)), centroid_median=med(cat["centroid"]))
        for mode, _ in modes:
            a, b = cat.get((mode, "anchor"), np.array([])), cat.get((mode, "best"), np.array([]))
            cells.append(f"{med(a):.2f} ({med(b):.2f})")
            S["attack"][n][mode] = dict(anchor_median=med(a), best_median=med(b), anchor_p90=float(np.percentile(a, 90)) if len(a) else float("nan"),
                                        frac_below_half=float((a < 0.5).mean()) if len(a) else float("nan"))
        a = cat.get(("q8", "anchor"), np.array([]))
        cells.append(f"{(a < 0.5).mean():.2f}" if len(a) else "—")
        mrow(emit, cells)
    emit()
    emit("表中误差为个体误差的中位数（理想间距单位）。")
    emit()


def run_all(d, out, S, emit):
    V = load_agg(d)
    runs = load_runs(d)
    emit("# 第二轮审稿补充分析（二）：sweep4")
    emit()
    emit(f"数据：{d}（{len(runs)} 个回合）。所有方法在同一轨迹、同一丢包实现上并行运行（包长相关丢包另用公共随机数），按种子配对。")
    emit()
    sec_attack(runs, S, emit)
    sec_bytes(V, S, emit)
    sec_diam(V, S, emit)
    sec_decision(runs, S, emit)
    sec_tuning(V, S, emit)
    sec_eps(runs, S, emit)
