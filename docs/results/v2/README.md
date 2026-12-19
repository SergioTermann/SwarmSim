# 源新鲜度合并设为默认后的全部结果（论文当前版本所用数据）

AMDE 的最小间距、最大度记录改为“源新鲜度合并”：同一来源的记录以较新者为准；记录早于其来源最新心跳 1 s 以上即作废；不增加报文字段。FODAC、PushSum、AMDE-PI 等共用这一层。原来的纯 TTL 最小值合并保留为消融变体 AMDE-noFresh。

## 数据

- 主研究 sweep6：400 个回合（N=12 十个条件；E1/E6 在 N=6/24/48；E1g/E6g 在 N=12/24；种子 1–20）。汇总在 `aggregate_main.csv.gz`。
- 补充研究 sweep7：390 个回合（同 sweep4 设计：逐机日志、通信半径缩放、包长相关丢包）。汇总在 `aggregate_supp.csv.gz`。
- 原始日志在 `Saved/exp/sweep6`、`Saved/exp/sweep7`，未纳入版本库。

## 文件

| 文件 | 内容 |
| --- | --- |
| `review_experiments.md` / `review_summary.json` | 主研究：Holm 校正主表、分量、字节、消融、敏感性、区间 |
| `calibration.json` | 保形区间标定（训练 1–8、校准 9–14、测试 15–20） |
| `review2_offline.*` | 主研究：TOST 等价性、区间在分布变化下的覆盖 |
| `review4.*` | 主研究：AMDE 对 AMDE-noFresh 的诊断（置零率、记录年龄、AUC、Const-t、安全分量替换） |
| `sci_decomp_E1.txt` | E1 指数的对数比分解（N=12、48） |
| `review2_sweep4.*` | 补充研究：重建攻击、量化、包长丢包、通信半径、决策层、等预算调参、ε 敏感性 |
| `review3.*` / `review3_AMDE-noFresh.*` | 补充研究：平凡基准与分量替换归因（默认 AMDE / 旧规则） |

## 复现

```bash
docs/results/v2/scripts/run_sweep67.sh   # 跑两组实验（需先启动模拟器）
docs/results/v2/scripts/regen_v2.sh      # 重算本目录、论文表格与图
```

论文表格由 `Tools/est_paper_tables.py`（主研究）与 `Tools/est_paper_tables2.py`（补充研究）生成。
