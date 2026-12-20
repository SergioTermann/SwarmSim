# v6：两种真值与目标可选遗忘（TCYB 第 3 轮模拟审稿）

## 数据
`episodes_sweep14.json.gz` 是 sweep14 的逐回合、逐方法误差累计。
- 共 500 回合，设计同 sweep10，事件按仿真时钟注入（`--sched`）。
- 每条记录为 `[cond, N, seed, {method: [[全回合累计], [分区回合累计]]}]`。
- 每个累计是 13 个数：`mae0-5`、`cmae0-5` 和回合数。
- mae 对应全局真值，cmae 对应可观测真值：运动、空间、安全按本机所在连通分量内被计数的个体计算，拓扑和任务仍用全局值。

与 sweep13 相比，sweep14 新增保留部分代理的 AMDE-C 变体：`AMDE-C-p-k10`、`AMDE-C-p5-k10`、`AMDE-C-p15-k10`，以及对应的 PI 版本。其余方法的结果与 sweep13 完全一致。

运行脚本在 `scripts/run_sweep13.sh` 和 `scripts/run_sweep14.sh`。

## 新增方法
- **PI-DAC**：比例-积分动态平均一致（Freeman 2006），网格为 `PIDAC-g{γ}-i{Ki}`。
- **Flood-fresh**：Flooding 的最小间距只取不超过 5 s 的记录，网格为 `Flood-k15-d60-s5`。
- **AMDE-C**：面向可观测目标，名册可达比例低于 0.95 时加快遗忘。
  - `AMDE-C-k{3,10}`：不注入代理，HoldK>1 时释放不可达质量。
  - `AMDE-C-g{0.1,0.3}`：恒定的更大 γ_min。
  - `-p{5,15}`：只代理记录不超过 5 s 或 15 s 的沉默个体。
  - `-p`：代理全部沉默个体。
- **选参规则**：每个基线族和 AMDE-C 都按目标、按规模，在种子 1–10 上选指数误差最低的网格点。G=2/6 用 N=24 的选择。

## 分析
```bash
python3 -I Tools/est_review9.py Saved/exp/sweep13 Saved/exp/r10
python3 -I Tools/est_paper_tables6.py Saved/exp/sweep14 Saved/exp/r11/review9.json docs/paper/tables
python3 -I Saved/exp/r9/allm.py Saved/exp/sweep14 Saved/exp/r11/allm14.json
```
- 第一条输出 `review9.md/json`：真值分布、指数构造敏感性、选参。
- 第二条输出 `tab_frozen`、`tab_components`、`tab_comp_*`、`tab_resid`、`tab_select`、`tab_floodtune`、`tab_truth`、`tab_sens`，以及 `tables6.json`。
- 第三条输出 `allm14.json`：所有方法在两种真值下的组均值。

## 主要结论（种子 21–40，指数 MAE）

### 全局真值
AMDE 在 5 组中都显著优于所有只交换汇总量的基线（FODAC、PushSum、PI-DAC）。

与调参后的 Flooding 相比（AMDE − Flooding）：

| 组 | 差值 | 95% CI | 结论 |
|---|---|---|---|
| N=12 | −0.0031 | [−0.0039, −0.0023] | AMDE 更准 |
| N=24 | +0.0001 | [−0.0011, +0.0013] | ±0.005 内等价 |
| N=48 | +0.0069 | [+0.0057, +0.0081] | Flooding 更准 |
| G=2 | +0.0032 | — | 显著，但 ±δ 内等价 |
| G=6 | +0.0022 | — | 显著，但 ±δ 内等价 |

### 可观测真值
- AMDE-C\*（k10，无代理）在 4/5 组中是只交换汇总量方法里最准的。
- N=12 时 FODAC\* 比它低 0.0010，原因是安全分量：AMDE-C 为 0.071，AMDE 为 0.052。
- 各组都不如 Flooding（k0-d10），差距在 +0.0020（N=12）到 +0.0103（N=48）之间。

### 保留代理的取舍（N=12）

| 变体 | 安全 | 运动 | 指数 |
|---|---|---|---|
| p5 | 0.063 | 0.133 | 0.0569 |
| p15 | 0.054 | 0.137 | 0.0599 |
| p | 0.052 | 0.155 | 0.0637 |
| 无代理 | 0.071 | 0.138 | 0.0561 |

代理改善了安全分量，但也把可能已离开本分量的个体位置计入均值，综合指数反而变差，因此选参没有选中它们。

### 对照分解
与 v5 相同：N=12 以分区分配为主，N=48 以分量内混合为主。
