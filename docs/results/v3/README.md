# 第三轮审稿补充实验（v3）

在 v2（源新鲜度合并为默认，790 回合）基础上，针对第三轮审稿遗留问题新增的实验与分析。

| 文件 | 内容 | 生成 |
|---|---|---|
| `aggregate_contention_{base,mac6,mac2}.csv.gz` | 争用研究 180 回合的逐回合汇总（E1/E6 × N=12/24/48 × 种子 1–10；无争用 / 6 Mbit/s MTU 1500 B / 2 Mbit/s MTU 250 B） | `scripts/run_sweep8.sh` + `est_experiments.py report` |
| `review6.md/json` | 信道争用、名册阈值归因（AMDE-ttlR）、加性层上界泄露攻击与位置掩码、AMDE-PI 字节预算 | `python3 -I Tools/est_review6.py Saved/exp/sweep8 <out>` |
| `review5_conformal.md/json` | 不需要目标规模标签的跨规模保形区间（留一规模法，数据为 v2 主研究） | `python3 -I Tools/est_review5.py Saved/exp/sweep6 <out>` |

论文表格：`python3 -I Tools/est_paper_tables3.py review6.json docs/paper/tables`（`tab_mac.tex`、`tab_leakadd.tex`）。

新增估计器变体（`SwarmEstimator.cpp`）：
- `AMDE-ttlL`/`AMDE-PI-ttlL`/`AMDE-noFresh-ttlL`：自适应 TTL 的年龄取领导者记录；
- `AMDE-ttlR`/`AMDE-PI-ttlR`：名册在期判定与记录 TTL 解耦（心跳最大在期年龄 ×1.5 + 1 s）；
- `AMDE-PI-B192`/`AMDE-PI-B256`：AMDE-PI 的名册字节预算；
- `AMDE-atk`、`AMDE-atk-m1000`、`AMDE-atk-m3000`：加性层上界攻击（结果写入 `_leak.csv`），后两者加位置掩码 σ = 1000 / 3000 仿真单位（2.4 / 7.1 d*）。

信道争用模型：`set_mac` API 与 `est_experiments.py run --mac-rate --mac-mtu --mac-hdr`；单一冲突域、时隙 ALOHA，帧成功率 exp(−G)，包按 MTU 分片。
