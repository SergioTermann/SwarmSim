"""
第三轮审稿补充分析（四）：信道争用、名册阈值归因、加性层泄露上界与位置掩码、PI 字节预算。

数据：sweep8/{base,mac2,mac6}（E1/E6 × N=12/24/48 × 种子 1–10；所有方法同一回合内并行、按种子配对）。
  base：无争用；mac2：2 Mbit/s、MTU 250 B；mac6：6 Mbit/s、MTU 1500 B；每帧开销 30 B，轮周期 0.5 s。
用法：python3 -I Tools/est_review6.py <sweep8_dir> <out_dir>
前提：各子目录的 aggregate.csv 已由 est_experiments.py report 生成。
"""
import gzip
import glob
import json
import math
import os
import sys
from collections import defaultdict

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from est_review2 import holm, wil, load_agg, boot_ci  # noqa: E402

NS = [12, 24, 48]
CONDS = ["E1", "E6"]
SETS = [("base", "无争用", 0, 0), ("mac6", "6 Mbit/s, MTU 1500 B", 6e6, 1500), ("mac2", "2 Mbit/s, MTU 250 B", 2e6, 250)]
HDR, TC = 30, 0.5
OUT = []


def emit(s=""):
    OUT.append(s)


def row(c):
    emit("| " + " | ".join(str(x) for x in c) + " |")


def pooled(V, n, m, key="mae_SCI"):
    """E1/E6 合并的按（条件, 种子）配对样本。"""
    out = {}
    for c in CONDS:
        for s, r in V.get((c, n, m), {}).items():
            if r[key] == r[key]:
                out[(c, s)] = r[key]
    return out


def pair(V, n, a, b, key="mae_SCI"):
    x, y = pooled(V, n, a, key), pooled(V, n, b, key)
    ks = sorted(set(x) & set(y))
    return np.array([x[k] for k in ks]), np.array([y[k] for k in ks])


def mpool(V, n, m, key="mae_SCI"):
    v = list(pooled(V, n, m, key).values())
    return float(np.mean(v)) if v else float("nan")


def load_g(bytes_, n, rate, mtu):
    """平均包长近似的提供负载 G 与整包成功率 exp(−G·帧数)。"""
    if rate <= 0 or bytes_ != bytes_:
        return 0.0, 1.0
    fr = max(1, math.ceil(bytes_ / mtu))
    g = (n + 1) * (bytes_ + fr * HDR) * 8.0 / rate / TC
    return g, math.exp(-g * fr)


def sec_mac(VS, S):
    M = ["FODAC", "PushSum", "AMDE", "AMDE-PI", "Flooding"]
    emit("## 1  信道争用下的指数 MAE（E1/E6 合并，每格 20 回合）")
    emit()
    emit("G：单一冲突域的提供负载（平均包长近似，含每帧 30 B 开销，轮周期 0.5 s）；ps：整包送达概率 exp(−G·帧数)。")
    emit()
    S["mac"] = {}
    row(["设置", "N"] + [f"{m} MAE (G, ps)" for m in M])
    row(["---"] * (2 + len(M)))
    for key, lab, rate, mtu in SETS:
        V = VS[key]
        for n in NS:
            cells = []
            for m in M:
                v = mpool(V, n, m)
                b = mpool(V, n, m, "bytes")
                g, ps = load_g(b, n, rate, mtu)
                S["mac"][f"{key}|{n}|{m}"] = dict(mae=v, bytes=b, G=g, ps=ps)
                cells.append(f"{v:.4f}" + (f" ({g:.2f}, {ps:.2f})" if rate > 0 else f" ({b:.0f} B)"))
            row([lab, n] + cells)
    emit()
    emit("### 1.1  配对比较（差值 = 前者 − 后者，均值与 95% bootstrap CI；p 为 Holm 校正后的 Wilcoxon）")
    emit()
    tests = []
    for key, lab, _, _ in SETS:
        for n in NS:
            for a, b in [("AMDE", "Flooding"), ("AMDE-PI", "Flooding"), ("AMDE-PI", "AMDE")]:
                x, y = pair(VS[key], n, a, b)
                tests.append((key, lab, n, a, b, x - y, wil(x, y)))
    adj = holm([t[6] for t in tests])
    row(["设置", "N", "比较", "差值", "95% CI", "p_Holm"])
    row(["---"] * 6)
    S["mac_tests"] = []
    for t, p in zip(tests, adj):
        d = t[5]
        lo, hi = boot_ci(d)
        row([t[1], t[2], f"{t[3]} − {t[4]}", f"{d.mean():+.4f}", f"[{lo:+.4f}, {hi:+.4f}]", f"{p:.3g}"])
        S["mac_tests"].append(dict(set=t[0], n=t[2], a=t[3], b=t[4], d=float(d.mean()), lo=lo, hi=hi, p=p))
    emit()


def sec_ttl(V, S):
    M = ["AMDE-noFresh", "AMDE", "AMDE-ttlL", "AMDE-ttlR"]
    emit("## 2  拓扑分量误差的归因：名册在期阈值（base，E1/E6 合并）")
    emit()
    emit("AMDE-ttlL：自适应 TTL 的年龄取领导者记录；AMDE-ttlR：名册在期判定与记录 TTL 解耦（心跳最大在期年龄 ×1.5 + 1 s）。")
    emit()
    keys = [("mae_SCI", "指数 MAE"), ("bias_SCI", "指数偏差"), ("mae_topology", "拓扑 MAE"), ("bias_topology", "拓扑偏差"),
            ("bias_motion", "运动偏差"), ("bias_safety", "安全偏差"), ("bias_space", "空间偏差")]
    S["ttl"] = {}
    row(["N", "方法"] + [k[1] for k in keys])
    row(["---"] * (2 + len(keys)))
    for n in NS:
        for m in M:
            vals = [mpool(V, n, m, k) for k, _ in keys]
            S["ttl"][f"{n}|{m}"] = dict(zip([k for k, _ in keys], vals))
            row([n, m] + [f"{v:+.4f}" if "bias" in k else f"{v:.4f}" for v, (k, _) in zip(vals, keys)])
    emit()
    tests = []
    for n in NS:
        for k in ("mae_topology", "mae_SCI"):
            x, y = pair(V, n, "AMDE-ttlR", "AMDE", k)
            tests.append((n, k, x - y, wil(x, y)))
    adj = holm([t[3] for t in tests])
    row(["N", "量", "AMDE-ttlR − AMDE", "95% CI", "p_Holm"])
    row(["---"] * 5)
    S["ttl_tests"] = []
    for t, p in zip(tests, adj):
        lo, hi = boot_ci(t[2])
        row([t[0], t[1], f"{t[2].mean():+.4f}", f"[{lo:+.4f}, {hi:+.4f}]", f"{p:.3g}"])
        S["ttl_tests"].append(dict(n=t[0], key=t[1], d=float(t[2].mean()), lo=lo, hi=hi, p=p))
    emit()


def load_leak(d):
    D = defaultdict(list)
    for f in glob.glob(os.path.join(d, "*_leak.csv*")):
        n = int(os.path.basename(f).split("_n")[1].split("_")[0])
        op = gzip.open if f.endswith(".gz") else open
        with op(f, "rt") as fh:
            next(fh)
            for ln in fh:
                t, m, a, q, h, eo, ec, no = ln.strip().split(",")
                h = int(h)
                if h < 2:
                    continue  # −1：攻击者与目标不连通（不可辨识）；0/1 为攻击者自身/直接邻居（已知）
                D[(n, m, min(h, 4))].append((float(eo), float(ec)))
    return {k: np.array(v) for k, v in D.items()}


def sec_leak(d, V, S):
    L = load_leak(d)
    M = [("AMDE-atk", "无掩码"), ("AMDE-atk-m1000", "σ=1000"), ("AMDE-atk-m3000", "σ=3000")]
    emit("## 3  加性层泄露的上界攻击（base；已知真实混合系数与一跳邻居位置的岭回归反演）")
    emit()
    emit("err_or：攻击估计的目标位置误差；err_c：以攻击者本地质心估计为猜测的误差（无反演基线）。距离单位为仿真单位，420 = 理想间距。")
    emit("P<420：误差小于理想间距的比例；胜率：err_or < err_c 的比例。")
    emit()
    S["leak"] = {}
    row(["N", "跳数", "掩码", "样本", "中位 err_or", "中位 err_c", "P<420 攻击", "P<420 质心", "胜率"])
    row(["---"] * 9)
    for n in NS:
        for h in (2, 3, 4):
            for m, lab in M:
                a = L.get((n, m, h))
                if a is None or not len(a):
                    continue
                r = dict(k=len(a), med_or=float(np.median(a[:, 0])), med_c=float(np.median(a[:, 1])),
                         p_or=float((a[:, 0] < 420).mean()), p_c=float((a[:, 1] < 420).mean()), win=float((a[:, 0] < a[:, 1]).mean()))
                S["leak"][f"{n}|{h}|{m}"] = r
                row([n, "≥4" if h == 4 else h, lab, r["k"], f"{r['med_or']:.0f}", f"{r['med_c']:.0f}", f"{r['p_or']:.2f}", f"{r['p_c']:.2f}", f"{r['win']:.2f}"])
    emit()
    emit("### 3.1  掩码的精度代价（与 AMDE 同回合配对，E1/E6 合并）")
    emit()
    row(["N", "掩码", "指数 MAE", "Δ vs AMDE", "95% CI", "p"])
    row(["---"] * 6)
    S["mask_cost"] = {}
    for n in NS:
        for m, lab in M[1:]:
            x, y = pair(V, n, m, "AMDE")
            lo, hi = boot_ci(x - y)
            p = wil(x, y)
            S["mask_cost"][f"{n}|{m}"] = dict(mae=float(x.mean()), d=float((x - y).mean()), lo=lo, hi=hi, p=p)
            row([n, lab, f"{x.mean():.4f}", f"{(x - y).mean():+.4f}", f"[{lo:+.4f}, {hi:+.4f}]", f"{p:.3g}"])
    emit()


def sec_budget(V, S):
    M = ["AMDE-PI", "AMDE-PI-B256", "AMDE-PI-B192", "AMDE", "Flooding"]
    emit("## 4  AMDE-PI 的名册字节预算（base，E1/E6 合并）")
    emit()
    row(["N", "方法", "平均字节", "指数 MAE", "拓扑 MAE"])
    row(["---"] * 5)
    S["budget"] = {}
    for n in NS:
        for m in M:
            r = dict(bytes=mpool(V, n, m, "bytes"), mae=mpool(V, n, m), topo=mpool(V, n, m, "mae_topology"))
            S["budget"][f"{n}|{m}"] = r
            row([n, m, f"{r['bytes']:.0f}", f"{r['mae']:.4f}", f"{r['topo']:.4f}"])
    emit()


def main():
    d, out = sys.argv[1], sys.argv[2]
    os.makedirs(out, exist_ok=True)
    VS = {}
    for k, *_ in SETS:
        V = load_agg(os.path.join(d, k))
        VS[k] = {(c[:2], n, m): v for (c, n, m), v in V.items()}  # 争用子目录的条件名带后缀（E1m2e+06u250）
    S = {}
    emit("# 第三轮审稿补充分析（四）")
    emit()
    sec_mac(VS, S)
    sec_ttl(VS["base"], S)
    sec_leak(os.path.join(d, "base"), VS["base"], S)
    sec_budget(VS["base"], S)
    open(os.path.join(out, "review6.md"), "w").write("\n".join(OUT) + "\n")
    json.dump(S, open(os.path.join(out, "review6.json"), "w"), indent=1, ensure_ascii=False)
    print("\n".join(OUT))


if __name__ == "__main__":
    main()
