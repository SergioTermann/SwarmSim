#!/usr/bin/env python3
"""
分布式动态估计（AMDE）实验脚本：批量回合、结果汇总、保形校准与作图。

前提：SwarmSim 已运行（./run.command），API 端口 9872。

用法示例：
  # 1) 跑回合：场景 × 规模 × 种子（每个回合写 <tag>_summary.csv / <tag>_nodes.csv / <tag>_meta.json）
  python3 Tools/est_experiments.py run --scenarios E1,E2,E4,E6 --n 12 --seeds 1-10 --dur 600 --out exp/runs

  # 2) 汇总：每回合每方法的逐分量 MAE / 偏差 / 覆盖率 / 事件响应，按条件求均值与 95% 置信区间，配对 Wilcoxon
  python3 Tools/est_experiments.py report --dir exp/runs

  # 3) 保形校准：训练种子拟合尺度模型 θ，校准种子求分位数 q，测试种子离线评估覆盖率；--push 下发到仿真
  python3 Tools/est_experiments.py calibrate --dir exp/runs --train 1-4 --cal 5-7 --test 8-10 --alpha 0.1 --push

  # 4) 作图（误差-丢包率、SCI 时序与区间、覆盖率校准图）
  python3 Tools/est_experiments.py plots --dir exp/runs
"""
import argparse
import csv
import glob
import gzip
import json
import math
import os
import sys
import time
from collections import defaultdict

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

COMP = ["motion", "space", "safety", "topology", "task", "SCI"]

# 场景：标签 → (包送达倍率, [(仿真时刻 s, 事件类型)])
SCENARIOS = {
    "E1": [("E1", 1.0, [])],
    "E2": [(f"E2c{c:g}", c, [(200.0, "interference")]) for c in (0.7, 0.5, 0.3, 0.2, 0.1)],
    "E3": [("E3", 1.0, [(150.0, "actuator_fault"), (260.0, "actuator_fault")])],
    "E4": [("E4", 1.0, [(200.0, "comm_fault")])],
    "E5": [("E5", 1.0, [(200.0, "storm")])],
    "E6": [("E6", 1.0, [(200.0, "compound_fault")])],
    # Gilbert–Elliott 突发丢包（第 4 项：丢包模型 1）
    "E1g": [("E1g", 1.0, [], 1)],
    "E6g": [("E6g", 1.0, [(200.0, "compound_fault")], 1)],
}


def opn(path):
    """读 CSV：优先原文件，其次 .gz"""
    if os.path.exists(path):
        return open(path, newline="")
    return gzip.open(path + ".gz", "rt", newline="")


def exists(path):
    return os.path.exists(path) or os.path.exists(path + ".gz")


def parse_range(s):
    out = []
    for part in str(s).split(","):
        if "-" in part:
            a, b = part.split("-")
            out += list(range(int(a), int(b) + 1))
        elif part:
            out.append(int(part))
    return out


# ---------------------------------------------------------------------------
# run
# ---------------------------------------------------------------------------
def cmd_run(a):
    from swarm_api import SwarmClient

    out = os.path.abspath(a.out)
    os.makedirs(out, exist_ok=True)
    calib = json.load(open(a.calib)) if a.calib else None
    conds = [c for s in a.scenarios.split(",") for c in SCENARIOS[s.strip()]]
    jobs = [(c, n, seed) for c in conds for n in parse_range(a.n) for seed in parse_range(a.seeds)]
    print(f"{len(jobs)} episodes -> {out}")
    with SwarmClient(timeout=60) as s:
        for i, (cnd, n, seed) in enumerate(jobs):
            tag, comm, events = cnd[:3]
            loss = cnd[3] if len(cnd) > 3 else 0
            sfx = (f"r{a.range_scale:g}" if a.range_scale != 1 else "") + (f"p{a.size_ber:g}" if a.size_ber > 0 else "") \
                + (f"m{a.mac_rate:g}u{a.mac_mtu}" if a.mac_rate > 0 else "") + (f"G{a.groups}" if a.groups > 0 else "")
            name = f"{tag}{sfx}_n{n}_s{seed}"
            if not a.force and os.path.exists(os.path.join(out, name + "_meta.json")):
                continue
            t0 = time.time()
            if a.groups > 0 or a.sched:
                s.call("set_groups", value=a.groups)
            s.call("reset", n=n, seed=seed)
            s.call("set_comm_scale", value=comm)
            s.call("set_loss_model", model=loss)
            s.call("set_range_scale", value=a.range_scale)
            s.call("set_size_loss", ber=a.size_ber)
            s.call("set_mac", rate=a.mac_rate, mtu=a.mac_mtu, hdr=a.mac_hdr)
            if calib:
                s.call("set_calibration", theta=calib["theta"], q=calib["q"])
            s.call("est_log", dir=out, tag=name)
            s.set_time_scale(a.time_scale)
            fired, pending = [], sorted(events)
            if a.sched:
                # 确定性调度：事件在仿真内到达预定时刻后的第一个物理步注入（与墙钟无关）
                for te, ty in pending:
                    s.call("schedule_event", type=ty, t=te)
            while True:
                st = s.call("get_estimates")["sim_time"]
                while not a.sched and pending and st >= pending[0][0]:
                    te, ty = pending.pop(0)
                    s.call("inject_event", type=ty)
                    fired.append({"t": st, "scheduled": te, "type": ty})
                if st >= a.dur:
                    break
                time.sleep(0.02)
            if a.sched:
                ft = s.call("fired_events")
                fired = [{"t": t, "scheduled": te, "type": ty} for t, (te, ty) in zip(ft, pending)]
            s.call("est_log", stop=True)
            s.set_time_scale(1)
            meta = dict(tag=name, cond=tag + sfx, base_cond=tag, range_scale=a.range_scale, size_ber=a.size_ber,
                        mac_rate=a.mac_rate, mac_mtu=a.mac_mtu, mac_hdr=a.mac_hdr,
                        n=n, seed=seed, comm=comm, loss=loss, groups=a.groups, dur=a.dur, events=fired,
                        calibrated=bool(calib), wall_s=round(time.time() - t0, 1))
            if a.gzip:
                for suf in ("_summary.csv", "_nodes.csv", "_mnodes.csv", "_geo.csv", "_edges.csv", "_leak.csv"):
                    fp = os.path.join(out, name + suf)
                    if os.path.exists(fp):
                        with open(fp, "rb") as fi, gzip.open(fp + ".gz", "wb", compresslevel=3) as fo:
                            fo.write(fi.read())
                        os.remove(fp)
            json.dump(meta, open(os.path.join(out, name + "_meta.json"), "w"), indent=1)
            print(f"[{i + 1}/{len(jobs)}] {name}  {meta['wall_s']} s")


# ---------------------------------------------------------------------------
# report
# ---------------------------------------------------------------------------
def load_runs(d):
    runs = []
    for mp in sorted(glob.glob(os.path.join(d, "*_meta.json"))):
        meta = json.load(open(mp))
        sp = mp.replace("_meta.json", "_summary.csv")
        if exists(sp):
            meta["summary"] = sp
            meta["nodes"] = mp.replace("_meta.json", "_nodes.csv")
            runs.append(meta)
    return runs


def run_metrics(meta, t0, eps):
    """单回合：每方法的逐分量平均误差与事件响应"""
    by = defaultdict(list)
    for r in csv.DictReader(opn(meta["summary"])):
        if t0 <= float(r["t"]) <= meta["dur"] and int(r["n"]) > 0:
            by[r["method"]].append(r)
    ev = [e["t"] for e in meta.get("events", [])]
    res = {}
    for m, rs in by.items():
        f = lambda k: sum(float(r[k]) for r in rs) / len(rs)
        row = {}
        for k in range(6):
            row[f"mae_{COMP[k]}"] = f(f"mae{k}")
            row[f"bias_{COMP[k]}"] = f(f"bias{k}")
            row[f"maxe_{COMP[k]}"] = f(f"maxe{k}")
            row[f"cover_{COMP[k]}"] = f(f"cover{k}")
            row[f"width_{COMP[k]}"] = f(f"width{k}")
        if "bytes" in rs[0] and rs[0]["bytes"] not in (None, ""):
            row["bytes"] = f("bytes")
            row["maxbytes"] = max(float(r["maxbytes"]) for r in rs)
            row["diam"] = f("diam")
            row["ncomp"] = f("ncomp")
        # 事件响应：事件后 30 s 内 SCI 平均误差积分；恢复时间（误差回到 eps 内并保持 5 s）
        if ev:
            ints, recs = [], []
            for te in ev:
                seg = [(float(r["t"]), float(r["mae5"])) for r in rs if te <= float(r["t"]) <= te + 120]
                if not seg:
                    continue
                ints.append(sum(e for t, e in seg if t <= te + 30) * 0.5)
                rec, ok_since = None, None
                for t, e in seg:
                    if e <= eps:
                        ok_since = t if ok_since is None else ok_since
                        if t - ok_since >= 5:
                            rec = ok_since - te
                            break
                    else:
                        ok_since = None
                recs.append(rec if rec is not None else 120.0)
            row["event_int30"] = sum(ints) / len(ints) if ints else float("nan")
            row["recovery_s"] = sum(recs) / len(recs) if recs else float("nan")
        res[m] = row
    return res


def mean_ci(xs):
    xs = [x for x in xs if x == x]
    if not xs:
        return float("nan"), float("nan")
    mu = sum(xs) / len(xs)
    if len(xs) < 2:
        return mu, float("nan")
    sd = math.sqrt(sum((x - mu) ** 2 for x in xs) / (len(xs) - 1))
    return mu, 1.96 * sd / math.sqrt(len(xs))


def cmd_report(a):
    runs = load_runs(a.dir)
    if not runs:
        sys.exit(f"no runs in {a.dir}")
    rows = []
    for meta in runs:
        for m, row in run_metrics(meta, a.t0, a.eps).items():
            rows.append(dict(run=meta["tag"], cond=meta["cond"], n=meta["n"], seed=meta["seed"], comm=meta["comm"], method=m, **row))
    keys = sorted({k for r in rows for k in r})
    head = ["run", "cond", "n", "seed", "comm", "method"]
    keys = head + [k for k in keys if k not in head]
    outp = os.path.join(a.dir, "aggregate.csv")
    with open(outp, "w", newline="") as fh:
        w = csv.DictWriter(fh, keys)
        w.writeheader()
        w.writerows(rows)
    print(f"per-run metrics -> {outp}\n")

    try:
        from scipy.stats import wilcoxon
    except ImportError:
        wilcoxon = None
    groups = defaultdict(list)
    for r in rows:
        groups[(r["cond"], r["n"])].append(r)
    ref = a.ref
    for (cond, n), rs in sorted(groups.items()):
        seeds = sorted({r["seed"] for r in rs})
        print(f"== {cond}  N={n}  seeds={len(seeds)}")
        print(f"{'method':14s} " + " ".join(f"{c[:6]:>13s}" for c in COMP) + f" {'biasSCI':>8s} {'covSCI':>6s} {'recov':>6s}  p(vs {ref})")
        meths = []
        for r in rs:
            if r["method"] not in meths:
                meths.append(r["method"])
        refv = {r["seed"]: r["mae_SCI"] for r in rs if r["method"] == ref}
        for m in meths:
            mr = [r for r in rs if r["method"] == m]
            cells = []
            for c in COMP:
                mu, ci = mean_ci([r[f"mae_{c}"] for r in mr])
                cells.append(f"{mu:6.3f}±{ci:5.3f}" if ci == ci else f"{mu:6.3f}      ")
            b, _ = mean_ci([r["bias_SCI"] for r in mr])
            cv, _ = mean_ci([r["cover_SCI"] for r in mr])
            rc, _ = mean_ci([r.get("recovery_s", float("nan")) for r in mr])
            p = ""
            if wilcoxon and m != ref:
                pairs = [(refv[r["seed"]], r["mae_SCI"]) for r in mr if r["seed"] in refv]
                if len(pairs) >= 5 and any(x != y for x, y in pairs):
                    p = f"{wilcoxon([x for x, _ in pairs], [y for _, y in pairs]).pvalue:.3g}"
            print(f"{m:14s} " + " ".join(cells) + f" {b:+8.3f} {cv:6.2f} {rc:6.1f}  {p}")
        print()


# ---------------------------------------------------------------------------
# calibrate
# ---------------------------------------------------------------------------
def load_nodes(runs, seeds, t0, sizes=None, stride=1):
    """AMDE 逐机记录。sizes：只取这些规模；stride：每 stride 轮取一轮（控制内存）"""
    import numpy as np

    X, E, R, P = [], [], [], []
    for meta in runs:
        if meta["seed"] not in seeds or not exists(meta["nodes"]):
            continue
        if sizes and meta["n"] not in sizes:
            continue
        with opn(meta["nodes"]) as fh:
            for r in csv.DictReader(fh):
                t = float(r["t"])
                if t < t0 or t > meta["dur"] or int(round(t * 2)) % stride:
                    continue
                X.append([1.0] + [float(r[f"f{k}"]) for k in range(6)])
                E.append([abs(float(r[f"est{k}"]) - float(r[f"truth{k}"])) for k in range(6)])
                P.append([float(r[f"est{k}"]) for k in range(6)])
                R.append(meta["tag"])
    return np.array(X), np.array(E), np.array(R), np.array(P)


def cmd_calibrate(a):
    import numpy as np

    runs = load_runs(a.dir)
    tr, ca, te = (set(parse_range(x)) for x in (a.train, a.cal, a.test))
    if tr & ca or tr & te or ca & te:
        sys.exit("train / cal / test seeds must not overlap")
    sizes = set(parse_range(a.n)) if a.n else None
    Xtr, Etr, _, _ = load_nodes(runs, tr, a.t0, sizes, a.stride)
    Xca, Eca, Rca, _ = load_nodes(runs, ca, a.t0, sizes, a.stride)
    if not len(Xtr) or not len(Xca):
        sys.exit("need node logs for train and cal seeds")
    rng = np.random.default_rng(0)
    theta, q = [], []
    for m in range(6):
        # 尺度模型：log|err| ~ θᵀ[1,f]（岭回归，截距不罚）；log|err| 的期望比 log E|err| 小约 0.63（指数误差近似），对截距修正
        y = np.log(Etr[:, m] + 1e-3)
        lam = np.eye(7) * a.ridge
        lam[0, 0] = 0
        th = np.linalg.solve(Xtr.T @ Xtr + lam, Xtr.T @ y)
        th[0] += 0.58
        sig = np.exp(Xca @ th)
        s = Eca[:, m] / sig
        if a.one_per_episode:
            # 每个校准回合只取一个 (时刻, 个体) 样本：严格可交换，覆盖率保证成立
            idx = [rng.choice(np.flatnonzero(Rca == r)) for r in np.unique(Rca)]
            s = s[idx]
        k = min(len(s), int(math.ceil((len(s) + 1) * (1 - a.alpha))))
        theta.append([float(v) for v in th])
        q.append(float(np.sort(s)[k - 1]))
    calib = dict(theta=theta, q=q, alpha=a.alpha, train=sorted(tr), cal=sorted(ca), test=sorted(te),
                 n=sorted(sizes) if sizes else None, stride=a.stride, one_per_episode=a.one_per_episode)
    outp = a.out or os.path.join(a.dir, "calibration.json")
    json.dump(calib, open(outp, "w"), indent=1)
    print(f"calibration -> {outp}")
    print("q =", [round(v, 3) for v in q])

    Xte, Ete, _, Pte = load_nodes(runs, te, a.t0, sizes, a.stride)
    if len(Xte):
        def width(est, half):  # 与 [0,1] 求交后的区间宽度
            return np.mean(np.minimum(est + half, 1.0) - np.maximum(est - half, 0.0))

        print(f"\noffline test on seeds {sorted(te)} ({len(Xte)} node-rounds), nominal {1 - a.alpha:.2f}")
        print(f"{'comp':10s} {'cover':>6s} {'width':>6s}   | constant-width conformal: {'cover':>6s} {'width':>6s}")
        for m in range(6):
            half = np.exp(Xte @ np.array(theta[m])) * q[m]
            cov = np.mean(Ete[:, m] <= half)
            # 对照：不用特征的常数宽度分裂保形（校准集 |err| 的分位数）
            k = min(len(Eca), int(math.ceil((len(Eca) + 1) * (1 - a.alpha))))
            h0 = np.sort(Eca[:, m])[k - 1]
            print(f"{COMP[m]:10s} {cov:6.3f} {width(Pte[:, m], half):6.3f}   |                           "
                  f"{np.mean(Ete[:, m] <= h0):6.3f} {width(Pte[:, m], h0):6.3f}")
    if a.push:
        from swarm_api import SwarmClient

        with SwarmClient() as s:
            s.call("set_calibration", theta=theta, q=q)
        print("pushed to simulator")


# ---------------------------------------------------------------------------
# plots
# ---------------------------------------------------------------------------
def cmd_plots(a):
    import matplotlib

    matplotlib.use("Agg")
    import matplotlib.pyplot as plt
    import numpy as np

    runs = load_runs(a.dir)
    od = os.path.join(a.dir, "figs")
    os.makedirs(od, exist_ok=True)
    meths = [m.strip() for m in a.methods.split(",")]

    # 图 1：SCI 误差-包送达倍率
    pts = defaultdict(lambda: defaultdict(list))
    for meta in runs:
        if meta["n"] == a.main_n and (meta["cond"] == "E1" or meta["cond"].startswith("E2")):
            for m, row in run_metrics(meta, a.t0, 0.05).items():
                pts[m][meta["comm"]].append(row["mae_SCI"])
    if pts:
        fig, ax = plt.subplots(figsize=(5, 3.4))
        for m in meths:
            if m in pts:
                cs = sorted(pts[m])
                mu = [np.mean(pts[m][c]) for c in cs]
                ci = [1.96 * np.std(pts[m][c], ddof=1) / math.sqrt(len(pts[m][c])) if len(pts[m][c]) > 1 else 0 for c in cs]
                ax.errorbar(cs, mu, yerr=ci, marker="o", capsize=3, label=m)
        ax.set_xlabel("packet delivery scale")
        ax.set_ylabel("SCI MAE")
        ax.invert_xaxis()
        ax.grid(alpha=0.3)
        ax.legend(fontsize=7)
        fig.tight_layout()
        fig.savefig(os.path.join(od, "err_vs_comm.pdf"))
        plt.close(fig)

    # 图 1b：SCI 误差-规模（E1）
    pn = defaultdict(lambda: defaultdict(list))
    for meta in runs:
        if meta["cond"] == "E1":
            for m, row in run_metrics(meta, a.t0, 0.05).items():
                pn[m][meta["n"]].append(row["mae_SCI"])
    if pn and len(next(iter(pn.values()))) > 1:
        fig, ax = plt.subplots(figsize=(5, 3.4))
        for m in meths:
            if m in pn:
                ns = sorted(pn[m])
                mu = [np.mean(pn[m][n]) for n in ns]
                ci = [1.96 * np.std(pn[m][n], ddof=1) / math.sqrt(len(pn[m][n])) if len(pn[m][n]) > 1 else 0 for n in ns]
                ax.errorbar(ns, mu, yerr=ci, marker="o", capsize=3, label=m)
        ax.set_xscale("log", base=2)
        ax.set_xticks(sorted(next(iter(pn.values()))))
        ax.set_xticklabels([str(n) for n in sorted(next(iter(pn.values())))])
        ax.set_xlabel("swarm size N")
        ax.set_ylabel("SCI MAE")
        ax.grid(alpha=0.3)
        ax.legend(fontsize=7)
        fig.tight_layout()
        fig.savefig(os.path.join(od, "err_vs_n.pdf"))
        plt.close(fig)

    # 图 2：一个事件回合的 SCI 真值、各方法平均估计（AMDE 含平均区间）
    ev = [m for m in runs if m.get("events") and m["n"] == a.main_n and m["cond"] == a.ts_cond and os.path.exists(m["nodes"])]
    if ev:
        meta = ev[0]
        by = defaultdict(list)
        for r in csv.DictReader(opn(meta["summary"])):
            if int(r["n"]) > 0:
                by[r["method"]].append(r)
        nd = defaultdict(list)
        for r in csv.DictReader(opn(meta["nodes"])):
            nd[float(r["t"])].append(r)
        fig, axes = plt.subplots(2, 3, figsize=(11, 5.5), sharex=True)
        for k, ax in enumerate(axes.flat):
            rs = by[meths[0]] if meths[0] in by else next(iter(by.values()))
            ax.plot([float(r["t"]) for r in rs], [float(r[f"truth{k}"]) for r in rs], "k", lw=1.6, label="truth")
            for m in meths:
                if m in by:
                    ax.plot([float(r["t"]) for r in by[m]], [float(r[f"truth{k}"]) + float(r[f"bias{k}"]) for r in by[m]], lw=0.9, label=m)
            ts = sorted(nd)
            ax.fill_between(ts, [np.mean([float(r[f"lo{k}"]) for r in nd[t]]) for t in ts],
                            [np.mean([float(r[f"hi{k}"]) for r in nd[t]]) for t in ts], alpha=0.2, label="AMDE interval")
            for e in meta["events"]:
                ax.axvline(e["t"], color="r", ls="--", lw=0.8)
            ax.set_title(COMP[k])
            ax.set_ylim(-0.02, 1.02)
        axes[0, 0].legend(fontsize=6)
        fig.suptitle(meta["tag"])
        fig.tight_layout()
        fig.savefig(os.path.join(od, f"timeseries_{meta['tag']}.pdf"))
        plt.close(fig)

    # 图 3：覆盖率校准图（AMDE 节点区间）
    cal = os.path.join(a.dir, "calibration.json")
    if os.path.exists(cal):
        c = json.load(open(cal))
        te = set(c.get("test") or ({m["seed"] for m in runs} - set(c["train"]) - set(c["cal"])))
        sz, st_ = set(c["n"]) if c.get("n") else None, c.get("stride", 1)
        X, E, _, _ = load_nodes(runs, te, a.t0, sz, st_)
        Xc, Ec, _, _ = load_nodes(runs, set(c["cal"]), a.t0, sz, st_)
        if len(X) and len(Xc):
            fig, ax = plt.subplots(figsize=(3.6, 3.6))
            lv = np.linspace(0.5, 0.98, 13)
            for m in range(6):
                th = np.array(c["theta"][m])
                sc = Ec[:, m] / np.exp(Xc @ th)       # 校准集归一化分数
                st = E[:, m] / np.exp(X @ th)         # 测试集归一化分数
                emp = [np.mean(st <= np.quantile(sc, l)) for l in lv]
                ax.plot(lv, emp, marker=".", label=COMP[m])
            ax.plot([0.5, 1], [0.5, 1], "k--", lw=0.8)
            ax.set_xlabel("nominal")
            ax.set_ylabel("empirical")
            ax.legend(fontsize=7)
            fig.tight_layout()
            fig.savefig(os.path.join(od, "reliability.pdf"))
            plt.close(fig)
    print(f"figures -> {od}")


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sp = p.add_subparsers(dest="cmd", required=True)
    r = sp.add_parser("run")
    r.add_argument("--scenarios", default="E1")
    r.add_argument("--n", default="12")
    r.add_argument("--seeds", default="1-3")
    r.add_argument("--dur", type=float, default=600)
    r.add_argument("--time-scale", type=float, default=32)
    r.add_argument("--gzip", action="store_true", help="每回合结束后压缩 CSV 日志")
    r.add_argument("--groups", type=int, default=0, help="子群数覆盖（0：按规模自动）")
    r.add_argument("--sched", action="store_true", help="事件由仿真内按仿真时刻确定性注入（schedule_event）")
    r.add_argument("--calib", default="")
    r.add_argument("--out", default="exp/runs")
    r.add_argument("--force", action="store_true")
    r.add_argument("--range-scale", type=float, default=1.0, help="UAV 间通信半径倍率")
    r.add_argument("--size-ber", type=float, default=0.0, help=">0：包长相关丢包的等效误比特率")
    r.add_argument("--mac-rate", type=float, default=0.0, help=">0：信道争用模型的物理层速率（bit/s）")
    r.add_argument("--mac-mtu", type=int, default=250, help="信道争用模型：每帧最大载荷（字节）")
    r.add_argument("--mac-hdr", type=int, default=30, help="信道争用模型：每帧开销（字节）")
    r.set_defaults(fn=cmd_run)
    q = sp.add_parser("report")
    q.add_argument("--dir", default="exp/runs")
    q.add_argument("--t0", type=float, default=30)
    q.add_argument("--eps", type=float, default=0.05)
    q.add_argument("--ref", default="AMDE")
    q.set_defaults(fn=cmd_report)
    c = sp.add_parser("calibrate")
    c.add_argument("--dir", default="exp/runs")
    c.add_argument("--train", required=True)
    c.add_argument("--cal", required=True)
    c.add_argument("--test", default="")
    c.add_argument("--alpha", type=float, default=0.1)
    c.add_argument("--ridge", type=float, default=1.0)
    c.add_argument("--t0", type=float, default=30)
    c.add_argument("--one-per-episode", action="store_true")
    c.add_argument("--n", default="", help="只用这些规模的回合，如 12 或 6,12")
    c.add_argument("--stride", type=int, default=1, help="每 stride 轮取一轮")
    c.add_argument("--out", default="")
    c.add_argument("--push", action="store_true")
    c.set_defaults(fn=cmd_calibrate)
    g = sp.add_parser("plots")
    g.add_argument("--dir", default="exp/runs")
    g.add_argument("--t0", type=float, default=30)
    g.add_argument("--methods", default="Legacy,FODAC,PushSum,Flooding,AMDE")
    g.add_argument("--main-n", type=int, default=12)
    g.add_argument("--ts-cond", default="E6", help="时序图所用场景")
    g.set_defaults(fn=cmd_plots)
    a = p.parse_args()
    a.fn(a)


if __name__ == "__main__":
    main()
