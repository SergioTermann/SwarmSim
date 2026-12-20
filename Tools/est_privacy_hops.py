#!/usr/bin/env python3
"""AMDE-PI 名册心跳年龄侧信道：以精确跳数为上界攻击者（心跳年龄 ≈ 跳数 × 轮周期 + 丢包延迟）。

攻击者为 k 架合谋机，已知自身位置与彼此跳数，观测其余每架机的跳数向量 h_c(u)。
  (1) 边推断：以 −Σ_c |h_c(u) − h_c(v)| 为分数，AUC 与 precision@|E|（已知真实边数，对攻击者有利）；
  (2) 位置推断：d ≈ ρ·h，多边定位（ρ 由合谋机两两距离/跳数中位数标定），与“猜合谋机质心”基线对比；
  (3) 参照：默认 AMDE 转发邻接行，攻击者知道完整图（边推断精确），位置用 MDS-MAP（最短跳数 × ρ，经合谋锚点 Procrustes 对齐）。
用法：python3 -I Tools/est_privacy_hops.py Saved/exp/sweep10 Saved/exp/r9/privacy_hops.json
"""
import sys, os, gzip, csv, json, glob, collections, zlib
import numpy as np
from multiprocessing import Pool
from scipy.optimize import least_squares
from scipy.sparse.csgraph import shortest_path
from scipy.sparse import csr_matrix

DSTAR = 420.0  # 理想间距（仿真单位）
SNAP_EVERY = 10.0  # s


def load(tag_path):
    geo = collections.defaultdict(dict)
    with gzip.open(tag_path + '_geo.csv.gz', 'rt') as f:
        r = csv.reader(f); next(r)
        for t, i, x, y, z, relay, counted in r:
            geo[float(t)][int(i)] = (float(x), float(y), int(counted))
    edges = collections.defaultdict(list)
    with gzip.open(tag_path + '_edges.csv.gz', 'rt') as f:
        r = csv.reader(f); next(r)
        for t, a, b, q in r:
            edges[float(t)].append((int(a), int(b)))
    return geo, edges


def auc(pos, neg):
    if not len(pos) or not len(neg): return np.nan
    allv = np.concatenate([pos, neg]); rk = allv.argsort().argsort().astype(float) + 1
    # 并列取平均秩
    order = np.argsort(allv); sv = allv[order]; ranks = np.empty(len(allv))
    i = 0
    while i < len(sv):
        j = i
        while j + 1 < len(sv) and sv[j + 1] == sv[i]: j += 1
        ranks[order[i:j + 1]] = (i + j) / 2 + 1; i = j + 1
    rp = ranks[:len(pos)].sum()
    return (rp - len(pos) * (len(pos) + 1) / 2) / (len(pos) * len(neg))


def procrustes_fit(Y, X):
    """找相似变换使 Y→X（Y 为 MDS 坐标，X 为真实锚点坐标），返回变换函数"""
    my, mx = Y.mean(0), X.mean(0); Y0, X0 = Y - my, X - mx
    U, S, Vt = np.linalg.svd(Y0.T @ X0)
    R = U @ Vt
    s = S.sum() / max((Y0 ** 2).sum(), 1e-12)
    return lambda Z: (Z - my) @ R * s + mx


def episode(path):
    rng = np.random.default_rng(zlib.crc32(os.path.basename(path).encode()))
    geo, edges = load(path)
    times = sorted(t for t in edges if t >= 30.0)
    out = collections.defaultdict(list)
    last = -1e9
    for t in times:
        if t - last < SNAP_EVERY: continue
        g = geo.get(t)
        if not g: continue
        ids = sorted(i for i, v in g.items() if v[2])
        if len(ids) < 6: continue
        ix = {u: k for k, u in enumerate(ids)}; n = len(ids)
        P = np.array([g[u][:2] for u in ids])
        A = np.zeros((n, n), bool)
        for a, b in edges[t]:
            if a in ix and b in ix: A[ix[a], ix[b]] = A[ix[b], ix[a]] = True
        H = shortest_path(csr_matrix(A.astype(float)), unweighted=True)
        c = int(rng.integers(n))
        C = np.array([c] + list(np.flatnonzero(A[c])))          # 被俘机 + 一跳邻居（其名册随广播收到，状态已知）
        T = np.flatnonzero(np.isfinite(H[c]) & (H[c] >= 2))       # 同分量、两跳及以上
        if len(T) < 3 or len(C) < 3: continue
        last = t
        comp = np.flatnonzero(np.isfinite(H[c]))
        cen = P[comp].mean(0)                                     # 只知聚合量的攻击者：分量质心
        out['base'].append(np.median(np.linalg.norm(P[T] - cen, axis=1)) / DSTAR)
        hc = H[np.ix_(C, C)]; dc = np.linalg.norm(P[C][:, None] - P[C][None], axis=2)
        m = np.isfinite(hc) & (hc > 0)
        x = hc[m] - 0.5; rho = float((x * dc[m]).sum() / (x * x).sum())
        for J in (0, 2):
            hv = H[np.ix_(C, T)]
            if J:
                hv = hv + np.array([[rng.integers(0, J + 1, size=int(h)).sum() for h in row] for row in hv])
            # 边推断：T 内的点对
            iu, ju = np.triu_indices(len(T), 1)
            truth = A[T[iu], T[ju]]
            score = -np.abs(hv[:, iu] - hv[:, ju]).sum(0)
            if truth.any() and (~truth).any():
                out[f'auc_J{J}'].append(auc(score[truth], score[~truth])); out['dens'].append(truth.mean()) if J == 0 else None
            # 多边定位
            scale = rho / (1.0 + J / 2.0)
            errs, within = [], []
            for col in range(len(T)):
                d = scale * np.maximum(hv[:, col] - 0.5, 0.0)
                f = lambda z: np.linalg.norm(P[C] - z, axis=1) - d
                z = least_squares(f, cen).x
                e = np.linalg.norm(z - P[T[col]]) / DSTAR
                errs.append(e); within.append(e <= 1.0)
            out[f'mlat_J{J}'].append(np.median(errs)); out[f'win_J{J}'].append(np.mean(within))
        out['win_base'].append(np.mean(np.linalg.norm(P[T] - cen, axis=1) / DSTAR <= 1.0))
        out['deg'].append(len(C) - 1); out['nfar'].append(len(T) / (n - 1))
    return os.path.basename(path), {k: float(np.nanmean(v)) for k, v in out.items() if len(v)}


def main():
    src, dst = sys.argv[1], sys.argv[2]
    paths = sorted(p[:-len('_edges.csv.gz')] for p in glob.glob(os.path.join(src, 'E[16]_n*_s*_edges.csv.gz')))
    paths = [p for p in paths if int(p.rsplit('_s', 1)[1]) >= 21]
    with Pool(4) as pool: res = pool.map(episode, paths)
    agg = collections.defaultdict(lambda: collections.defaultdict(list))
    for tag, d in res:
        n = int(tag.split('_n')[1].split('_')[0])
        g = f'N={n}' + ('/G' + tag.split('_g')[1].split('_')[0] if '_g' in tag else '')
        for k, v in d.items(): agg[g][k].append(v)
    rep = {}
    for g, d in sorted(agg.items()):
        rep[g] = {}
        for k, v in sorted(d.items()):
            v = np.array(v); v = v[np.isfinite(v)]
            if not len(v): continue
            rb = np.random.default_rng(0); bs = [rb.choice(v, len(v)).mean() for _ in range(2000)]
            rep[g][k] = dict(mean=float(v.mean()), lo=float(np.percentile(bs, 2.5)), hi=float(np.percentile(bs, 97.5)), n=int(len(v)))
        print(g, ' '.join(f"{k}={x['mean']:.3f}" for k, x in rep[g].items()))
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    json.dump(rep, open(dst, 'w'), indent=1)


if __name__ == '__main__':
    main()
