# 参考文献核对报告（main.tex / refs.bib）

核对日期：2026-12-17。方法：citecheck CLI 初筛 → Crossref 按题名检索和按 DOI 反查 → 对 Crossref 未收录的条目（NeurIPS、IFAC 2005）用网页检索核对 → 逐处阅读正文中的引用语境，判断是否相关、表述是否准确。

## 汇总
- 参考文献 21 条，正文全部引用到（没有多余条目，也没有未定义的引用）
- 查不到或疑似虚构：0
- 元数据错误（作者、题名、期刊、卷期、页码、年份）：0
- 补全：19 条加了 DOI；Spanos 2005 补了会议地点和月份；Shapiro 2011 补了 LNCS 卷号 6976 和会议地点；Gibbs 2021 的作者名补全为 E. J. Candès；RFC 2328 补了月份
- 引用语境的语义问题：0

## 逐条结果
| 键 | 存在 | 元数据 | DOI / 来源 | 引用处是否恰当 |
|---|---|---|---|---|
| olfati2004consensus | ✅ | ✅ | 10.1109/TAC.2004.834113 | ✅ 静态平均一致性 |
| spanos2005dynamic | ✅ | ✅ | 无 DOI（IFAC 2005 电子论文集，Prague） | ✅ 动态一致性的开创文献；注意同届会议另有一篇 "Distributed sensor fusion using dynamic consensus"，不要混淆 |
| freeman2006stability | ✅ | ✅ | 10.1109/CDC.2006.377078 | ✅ |
| zhu2010discrete | ✅ | ✅ | 10.1016/j.automatica.2009.10.021 | ✅ 也是 FODAC 基线的出处 |
| kia2019tutorial | ✅ | ✅ | 10.1109/MCS.2019.2900783 | ✅ |
| kempe2003gossip | ✅ | ✅ | 10.1109/SFCS.2003.1238221 | ✅ push-sum |
| hadjicostis2016robust | ✅ | ✅ | 10.1109/TAC.2015.2471695 | ✅ 正文“后续包到达即可补回丢失份额”与原文的 running-sum 机制一致 |
| yang2010decentralized | ✅ | ✅ | 10.1016/j.automatica.2009.11.012 | ✅ 分布式幂迭代估计 λ2（另有 ACC 2008 会议版，引期刊版正确） |
| mosk2008fast | ✅ | ✅ | 10.1109/TIT.2008.924648 | ✅ 指数随机变量 + min 传播计算可分函数 |
| baquero2009fast | ✅ | ✅ | 10.1109/ICAS.2009.31 | ✅ extrema propagation |
| kaul2012realtime | ✅ | ✅ | 10.1109/INFCOM.2012.6195689 | ✅ 信息年龄（AoI） |
| vovk2005algorithmic | ✅ | ✅ | 10.1007/b106715（第 1 版；2022 年另有第 2 版） | ✅ |
| lei2018distribution | ✅ | ✅ | 10.1080/01621459.2017.1307116 | ✅ split conformal |
| gibbs2021adaptive | ✅ | ✅ | NeurIPS 34, pp. 1660–1672（论文集无 DOI；arXiv 2106.00170） | ✅ 用于未来工作 |
| pawlak1982rough | ✅ | ✅ | 10.1007/BF01001956 | ✅ |
| kryszkiewicz1998rough | ✅ | ✅ | 10.1016/S0020-0255(98)10019-1 | ✅ 不完备信息系统中的容差关系，与正文定义一致 |
| shapiro2011crdt | ✅ | ✅ | 10.1007/978-3-642-24550-3_29 | ✅ state-based CRDT |
| leblanc2013resilient | ✅ | ✅ | 10.1109/JSAC.2013.130413 | ✅ 用于未来工作（对抗节点） |
| vicsek1995novel | ✅ | ✅ | 10.1103/PhysRevLett.75.1226 | ✅ 极化序参量 |
| fiedler1973algebraic | ✅ | ✅ | 10.21136/CMJ.1973.101168 | ✅ |
| moy1998ospf | ✅ | ✅ | 10.17487/RFC2328 | ✅ 链路状态路由 |

## 说明
1. citecheck CLI 报告“21/21 verified”，但它的匹配很宽松：例如 [2] 被匹配到 "Stabilizing Consensus in Mobile Networks"，[14] 被匹配到一篇 2026 年的量化论文。它给出的主题分（统一为 0.40）不可信，本报告以 Crossref DOI 反查和人工核对为准。
2. 当前使用的 IEEEtran.bst 不会在参考文献表中打印 `doi` 字段，所以 PDF 的外观没有变化。DOI 保留在 bib 中供追溯；IEEE 在排版阶段会自行加注 DOI。
3. Crossref 按题名检索 RFC 2328 时误命中了 RFC 1583/1247。用 DOI 10.17487/RFC2328 反查确认为 "OSPF Version 2"（J. Moy, 1998 年 4 月），原条目正确。
4. 修改前的 bib 已备份到 /tmp/citecheck/refs.bib.bak。

## 补充核对（2026-12-17，按“只交换汇总量”重新定位后新增的 5 条）

| 键 | 文献 | 核对来源 | 结果 | 引用处 |
|---|---|---|---|---|
| beal2015aggregate | Beal, Pianini, Viroli, "Aggregate Programming for the Internet of Things," *Computer* 48(9):22–30, 2015 | Crossref DOI 10.1109/MC.2015.261 | ✅ 作者/卷期/页码一致 | 引言：只交换汇总量的中间件背景 |
| mo2017privacy | Mo, Murray, "Privacy Preserving Average Consensus," *IEEE TAC* 62(2):753–765, 2017 | Crossref DOI 10.1109/TAC.2016.2564339 | ✅ | 引言与未来工作：隐私保护一致性 |
| gilbert1960capacity | Gilbert, "Capacity of a Burst-Noise Channel," *Bell Syst. Tech. J.* 39(5):1253–1265, 1960 | Crossref DOI 10.1002/j.1538-7305.1960.tb03959.x | ✅ | 实验设置：Gilbert–Elliott 突发丢包模型 |
| holm1979simple | Holm, "A Simple Sequentially Rejective Multiple Test Procedure," *Scand. J. Statist.* 6(2):65–70, 1979 | OpenAlex W2121044470（Crossref 无 DOI，JSTOR 收录） | ✅ 卷/页一致；期号 2 按 JSTOR 惯例 | 统计方法：Holm 多重比较校正 |
| gneiting2007strictly | Gneiting, Raftery, "Strictly Proper Scoring Rules, Prediction, and Estimation," *JASA* 102(477):359–378, 2007 | Crossref DOI 10.1198/016214506000001437 | ✅ | 指标：区间分数（interval score） |
