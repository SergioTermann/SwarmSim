#!/usr/bin/env python3
"""
把 AMDE 的 SCI 误差分解到各分量的对数比贡献：log(SCI_hat/SCI) = Σ_m w_m log(max(Φ̂_m,ε)/max(Φ_m,ε))。
读 <runs_dir>/E1_n{N}_s{seed}_nodes.csv(.gz)（逐机逐轮的 AMDE 估计与真值），t ≥ 30 s。

用法：python3 -I Tools/est_sci_decomp.py <runs_dir> [N ...]
"""
import csv
import math
import os
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from est_experiments import opn  # noqa: E402

EPS, W = 1e-4, 0.2
COMP = ["motion", "space", "safety", "topology", "task"]

d = sys.argv[1]
for n in [int(x) for x in sys.argv[2:]] or [12, 48]:
    C, B = [], []
    for s in range(1, 21):
        for r in csv.DictReader(opn(os.path.join(d, f"E1_n{n}_s{s}_nodes.csv"))):
            if float(r["t"]) < 30:
                continue
            tr = [float(r[f"truth{k}"]) for k in range(6)]
            es = [float(r[f"est{k}"]) for k in range(6)]
            C.append([W * math.log(max(es[k], EPS) / max(tr[k], EPS)) for k in range(5)])
            B.append(es[5] - tr[5])
    C, B = np.array(C), np.array(B)
    print(f"N={n}: SCI bias {B.mean():+.4f}, MAE {np.abs(B).mean():.4f}")
    for k, nm in enumerate(COMP):
        print(f"  {nm:9s} mean log-ratio {C[:, k].mean():+.4f}  mean |log-ratio| {np.abs(C[:, k]).mean():.4f}")
