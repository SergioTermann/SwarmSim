# 第四轮（面向 IEEE TCYB）：剩余误差来源与年龄 / 分区感知加性层（v4）

在 v3 基础上，按主研究设计重跑 400 回合（sweep9：10 个 N=12 条件 + E1/E6 的 N=6/24/48 + E1g/E6g 的 N=12/24，种子 1–20），加入理想化对照与扩展变体。事件由实验控制器按实时注入，注入时刻与 v2 不同；无脚本事件的 120 回合（E1、E1g）逐回合完全复现 v2。

| 文件 | 内容 | 生成 |
|---|---|---|
| `aggregate_sweep9.csv.gz` | 400 回合逐回合汇总 | `scripts/run_sweep9.sh` + `est_experiments.py report` |
| `review7.md/json` | 理想化对照分解（连通 / 分区阶段）、信息年龄、混合权重、变体配对检验（Holm）、与 v2 一致性 | `python3 -I Tools/est_review7.py Saved/exp/sweep9 <out> Saved/exp/sweep6` |

论文表格：`python3 -I Tools/est_paper_tables4.py review7.json docs/paper/tables`（`tab_resid.tex`）。

新增估计器变体（`SwarmEstimator.cpp`）：
- `AMDE-hold`（论文 AMDE-H）：名册可达比例 ϱ<0.95 时遗忘率乘 κ+(1−κ)ϱ²，κ=0.1；`AMDE-PI-hold` 同理；
- `AMDE-TP1`（AMDE-T）：轨迹参数注入（截距 + 斜率 + 三个二阶矩通道）；`AMDE-TP1-hold`（AMDE-TH）；`AMDE-TP2` 加加速度外推；
- `AMDE-orEMA` / `AMDE-orNow`：加性层换成全局理想指数平均 / 本轮精确和（仅作分析对照，不可分布式实现）；
- `AMDE-mixdiag`：每 10 轮写出各节点按跳数的源权重（`_leak.csv` 的 MIX 行）；
- 其余诊断变体（ST/STv 分层、inc 增量注入、xs 排除自身、mix4/mix16 多次混合）快测无收益，未进入论文。

主要结论：N=48 时 Oracle-EMA（0.0507）与 Flooding（0.0504）持平，差距在加性层；AMDE 与 Oracle-EMA 之差 77%（N=48）至 94–99%（N≤24）来自分区轮。AMDE-H 在 N=6/12 显著降低指数误差（−0.0030 / −0.0016），在 N=24/48 不变；所有规模下空间误差显著下降。
