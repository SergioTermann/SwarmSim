#!/usr/bin/env python3
"""PTF 论文插图（Nature 风格，沿用 est_paper_figs 的样式）

用法：python3 -I Tools/est_paper_figs_pf.py <sweep 目录> <输出目录> [--sel 1-10] [--test 21-40]

  fig_front.pdf     N=48 字节–误差前沿：各族全部网格点（检验种子均值），三种信道 × 两种目标
  fig_paired.pdf    逐回合配对差 PTF*−Flood*（等预算 256 B / 各自最优预算），各条件、两种目标
  fig_scaling.pdf   理想信道下每包字节与指数误差随规模的变化
  fig_ablation.pdf  N=48 可观测目标：误差随字节预算的变化（Flooding / PTF / PTF-FIFO）
"""
import argparse, os, re, sys
import numpy as np
import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from est_paper_figs import nature_style, panel, save, W1, W2, INK, INK2  # noqa: E402
from est_review10 import load, seeds  # noqa: E402

GRID = r"-k\d+-d\d+(-t\d+)?$"
FAMS = {  # 族名 → (正则, 颜色)
    "Flooding": (r"^(Flooding|Flood(-B\d+)?" + GRID + ")", "#00b894"),
    "PTF": (r"^PF(-B\d+)?" + GRID, "#257de0"),
    "PTF-FIFO": (r"^PF-B\d+-fifo" + GRID, "#f47230"),
    "PTF-lean": (r"^PFl(-B\d+)?" + GRID, "#7a4fd6"),
}
BUDGET_MARK = {0: "o", 512: "s", 256: "^"}
CHAN = [("ideal", "Ideal channel"), ("mac2", "Contention (2 Mbit/s)"), ("ber", "Size-dependent loss")]
TGT = [(5, "Global target"), (11, "Observable target")]


def budget(m):
    if m == "Flooding": return 0
    g = re.search(r"-B(\d+)", m); return int(g.group(1)) if g else 0


def fam_pat(name, b=None):
    """族内某一预算档的正则（b=None：全部预算）"""
    if b is None: return FAMS[name][0]
    pre = {"Flooding": "Flood", "PTF": "PF", "PTF-FIFO": "PF", "PTF-lean": "PFl"}[name]
    if name == "PTF-FIFO": return rf"^PF-B{b}-fifo" + GRID
    if b == 0: return r"^(Flooding|Flood" + GRID + ")" if name == "Flooding" else rf"^{pre}" + GRID
    return rf"^{pre}-B{b}" + GRID


class Data:
    def __init__(self, root, sel, test):
        self.G = {}
        for c in ("ideal", "mac2", "ber", "n96"):
            d = os.path.join(root, c)
            if os.path.isdir(d): self.G[c] = load(d)
        self.sel, self.test = sel, test

    def eps(self, c, n):
        E = self.G.get(c, {}).get(n, {})
        S = [e for e in E if e[1] in self.sel]; T = [e for e in E if e[1] in self.test]
        if not S or not T: return None, [], [], set()
        meths = set.intersection(*[set(E[e]) for e in S + T])
        return E, S, T, meths

    def pick(self, c, n, pat, col):
        """在选参种子上取误差最小的网格点；返回 (方法名, 检验种子上的逐回合误差, 字节均值)"""
        E, S, T, meths = self.eps(c, n)
        if E is None: return None
        cand = [m for m in meths if re.match(pat, m)]
        if not cand: return None
        mb = min(cand, key=lambda m: np.mean([E[e][m][col] for e in S]))
        T = sorted(T)
        return mb, np.array([E[e][mb][col] for e in T]), float(np.mean([E[e][mb][12] for e in T]))

    def all_points(self, c, n, pat, col):
        E, S, T, meths = self.eps(c, n)
        if E is None: return []
        return [(m, float(np.mean([E[e][m][12] for e in T])), float(np.mean([E[e][m][col] for e in T])))
                for m in sorted(meths) if re.match(pat, m)]


def pareto(pts):
    pts = sorted(pts, key=lambda p: (p[0], p[1])); out = []; best = np.inf
    for x, y in pts:
        if y < best: out.append((x, y)); best = y
    return out


def fig_front(D, out):
    fig, axs = plt.subplots(2, 3, figsize=(W2, 0.52 * W2), sharex=True)
    for j, (c, cname) in enumerate(CHAN):
        for i, (col, tname) in enumerate(TGT):
            ax = axs[i, j]
            for fam, (pat, color) in FAMS.items():
                P = D.all_points(c, 48, pat, col)
                if not P: continue
                for m, x, y in P:
                    ax.plot(x, y, BUDGET_MARK[budget(m)], ms=2.6, mfc="none" if fam == "PTF-FIFO" else color, mec=color, mew=0.6, alpha=0.85)
                # 每个预算档内的最低误差点按字节连线
                bb = {}
                for m, x, y in P:
                    b = budget(m)
                    if b not in bb or y < bb[b][1]: bb[b] = (x, y)
                fr = sorted(bb.values())
                ax.plot([p[0] for p in fr], [p[1] for p in fr], "-", color=color, lw=0.8, label=fam)
            ax.set_xlim(200, 950); ax.set_xticks([256, 512, 868])
            if i == 0: ax.set_title(cname)
            if j == 0: ax.set_ylabel(f"{tname}\nindex MAE")
            if i == 1: ax.set_xlabel("Bytes per packet")
            panel(ax, "abcdef"[3 * i + j], dx=-0.28 if j == 0 else -0.18)
    h, l = axs[0, 0].get_legend_handles_labels()
    for b, mk in BUDGET_MARK.items():
        h.append(plt.Line2D([], [], ls="", marker=mk, ms=3, mfc="none", mec=INK2, mew=0.6)); l.append("unlimited" if b == 0 else f"{b} B")
    fig.legend(h, l, loc="upper center", ncol=len(l), bbox_to_anchor=(0.5, 1.04))
    fig.tight_layout(h_pad=0.6, w_pad=0.6)
    save(fig, os.path.join(out, "fig_front.pdf"))


def fig_paired(D, out):
    conds = [("ideal", 12, "Ideal\n12"), ("ideal", 24, "Ideal\n24"), ("ideal", 48, "Ideal\n48"), ("n96", 96, "Ideal\n96"),
             ("mac2", 48, "Cont.\n48"), ("ber", 48, "Size\nloss 48")]
    modes = [("Equal budget (256 B)", ("PTF", 256), ("Flooding", 256)), ("Best budget per family", ("PTF", None), ("Flooding", None))]
    fig, axs = plt.subplots(2, 1, figsize=(W1, 0.95 * W1), sharex=True)
    rng = np.random.default_rng(0)
    for a, (title, f1, f0) in enumerate(modes):
        ax = axs[a]; ax.axhline(0, color=INK2, lw=0.5)
        for k, (c, n, lab) in enumerate(conds):
            for t, (col, tname) in enumerate(TGT):
                p1 = D.pick(c, n, fam_pat(*f1), col); p0 = D.pick(c, n, fam_pat(*f0), col)
                if not p1 or not p0: continue
                d = p1[1] - p0[1]; x = k + (t - 0.5) * 0.36
                color = ["#257de0", "#ee7fac"][t]
                ax.plot(x + rng.uniform(-0.07, 0.07, len(d)), d, "o", ms=1.6, color=color, alpha=0.45, mew=0)
                ci = 1.96 * d.std(ddof=1) / np.sqrt(len(d)) if len(d) > 1 else 0
                ax.errorbar(x, d.mean(), yerr=ci, fmt="_", ms=6, color=INK, lw=0.8, capsize=0)
        ax.set_ylabel("PTF$^\\star$ − Flood$^\\star$\nindex MAE"); ax.set_title(title, loc="left", x=0.02)
        panel(ax, "ab"[a], dx=-0.22)
    axs[1].set_xticks(range(len(conds))); axs[1].set_xticklabels([c[2] for c in conds])
    h = [plt.Line2D([], [], ls="", marker="o", ms=3, color=c) for c in ("#257de0", "#ee7fac")]
    axs[0].legend(h, [t[1] for t in TGT], loc="lower left", ncol=2)
    fig.tight_layout(h_pad=0.5)
    save(fig, os.path.join(out, "fig_paired.pdf"))


def fig_scaling(D, out):
    sizes = [(12, "ideal"), (24, "ideal"), (48, "ideal"), (96, "n96")]
    fig, axs = plt.subplots(1, 2, figsize=(W1, 0.5 * W1))
    for fam, b, ls in (("Flooding", 0, "-"), ("PTF", 0, "-"), ("Flooding", 256, "--"), ("PTF", 256, "--")):
        color = FAMS[fam][1]; xs, by, er = [], [], []
        for n, c in sizes:
            p = D.pick(c, n, fam_pat(fam, b), 11)
            if p: xs.append(n); by.append(p[2]); er.append(p[1].mean())
        if not xs: continue
        lab = f"{fam}{'' if b == 0 else f'-B{b}'}"
        axs[0].plot(xs, by, ls, marker="o", color=color, label=lab); axs[1].plot(xs, er, ls, marker="o", color=color, label=lab)
    for ax in axs: ax.set_xscale("log", base=2); ax.set_xticks([12, 24, 48, 96]); ax.set_xticklabels(["12", "24", "48", "96"]); ax.set_xlabel("Swarm size $N$")
    axs[0].set_ylabel("Bytes per packet"); axs[1].set_ylabel("Observable index MAE")
    axs[0].legend(loc="upper left", fontsize=5.5, handlelength=3.2)
    panel(axs[0], "a", dx=-0.36); panel(axs[1], "b", dx=-0.36)
    fig.tight_layout(w_pad=0.8)
    save(fig, os.path.join(out, "fig_scaling.pdf"))


def fig_ablation(D, out):
    fig, axs = plt.subplots(1, 3, figsize=(W2 * 0.62, 0.24 * W2), sharey=False)
    for j, (c, cname) in enumerate(CHAN):
        ax = axs[j]
        for fam in ("Flooding", "PTF", "PTF-FIFO", "PTF-lean"):
            xs, ys, cis = [], [], []
            for b in (256, 512, 0):
                if fam == "PTF-FIFO" and b == 0: continue
                p = D.pick(c, 48, fam_pat(fam, b), 11)
                if not p: continue
                xs.append(p[2]); ys.append(p[1].mean()); cis.append(1.96 * p[1].std(ddof=1) / np.sqrt(len(p[1])))
            if xs: ax.errorbar(xs, ys, yerr=cis, fmt="-o", color=FAMS[fam][1], label=fam, capsize=1.2, elinewidth=0.5)
        ax.set_xlim(200, 950); ax.set_xticks([256, 512, 868])
        ax.set_title(cname); ax.set_xlabel("Bytes per packet")
        if j == 0: ax.set_ylabel("Observable index MAE")
        panel(ax, "abc"[j], dx=-0.3 if j == 0 else -0.2)
    axs[0].legend(loc="upper right", fontsize=5.5)
    fig.tight_layout(w_pad=0.6)
    save(fig, os.path.join(out, "fig_ablation.pdf"))


def main():
    ap = argparse.ArgumentParser(); ap.add_argument("root"); ap.add_argument("out")
    ap.add_argument("--sel", default="1-10"); ap.add_argument("--test", default="21-40")
    a = ap.parse_args(); nature_style()
    D = Data(a.root, seeds(a.sel), seeds(a.test))
    for f in (fig_front, fig_paired, fig_scaling, fig_ablation): f(D, a.out)


if __name__ == "__main__":
    main()
