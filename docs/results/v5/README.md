# v5：冻结设计验证（TCYB 第 2 轮模拟审稿）

## 数据
- `aggregate_sweep10.csv.gz`：sweep10，共 500 回合，事件按仿真时钟确定性注入（`--sched`）。
  - 种子 21–40：N=12 十个条件，E1/E6 在 N=24、48。
  - 种子 21–40：E1/E6 在 N=24、子群数 G=2/6（新任务模板，`--groups`；默认 G=min(4, round(N/4))=4）。
  - 种子 1–10：N=12/24/48，用于基线选参。
- `aggregate_test_rsfix.csv.gz`：36 回合（E1/E6 × N=12/24/48 × 种子 21–26）。用来检验 AMDE-rsfix：链路离开邻居关系时丢弃 ρ_ij，满足假设 2。

## 分析与表格
- `python3 -I Tools/est_experiments.py report --dir Saved/exp/sweep10`
- `python3 -I Tools/est_review8.py Saved/exp/sweep10 Saved/exp/r8`，生成 `review8.md/json`，内容如下：
  - Flooding 选参；
  - 新种子上的配对比较，含 TOST；
  - 分量 MAE；
  - 分阶段误差与对照分解（含 Oracle-comp）；
  - 决策 AUC；
  - AMDE-H / PI 敏感性。
- `python3 -I Tools/est_paper_tables5.py Saved/exp/sweep10 Saved/exp/r8/review8.json docs/paper/tables`，生成 `tab_frozen`、`tab_components`、`tab_comp_n24`、`tab_comp_tmpl`、`tab_resid`，并写出 `tables5.json`。
- `tab_floodtune` / `tab_auc_frozen` 由 review8.json 直接生成，代码见会话记录。

## 主要结论（种子 21–40）

### 指数 MAE：AMDE 对比调参后的 Flooding（k=15 s、d=60 s）

| 组 | 差值 | 95% CI | 结论 |
|---|---|---|---|
| N=12 | −0.0031 | [−0.0039, −0.0023] | AMDE 更好 |
| N=24 | +0.0001 | — | ±0.005 内等价 |
| N=48 | +0.0062 | [0.0048, 0.0076] | Flooding 更好 |
| G=2 | +0.0032 | — | 显著，但 ±δ 内等价 |
| G=6 | +0.0022 | — | 不显著，±δ 内等价 |

### 对照分解（逐轮指数 MAE）

| N | 分量内混合（AMDE − orComp） | 分区分配（orComp − orEMA） | 遗忘滞后（orEMA − orNow） |
|---|---|---|---|
| 12 | −0.0006 | +0.0023 | +0.0011 |
| 24 | 0.0015 | 0.0009 | 0.0029 |
| 48 | 0.0040 | 0.0015 | 0.0012 |

### 其他
- **AMDE-H**：
  - 空间误差在所有组显著下降；指数误差只在 N=12 显著下降（−0.0011）。
  - 对 c_H ∈ {0.05, 0.1, 0.3} 和阈值 ∈ {0.90, 0.95, 0.99} 不敏感。
- **AMDE-rsfix**：
  - 指数误差 +0.0015（N=12）、+0.0017（N=48，p=0.002）；空间误差 +0.010–0.019。
  - 因此保留现有实现，并在论文中说明假设 2 在这些轮次不成立。
