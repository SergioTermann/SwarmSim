# 不完备信息下群聚能力的聚合匹配分布式动态估计（AMDE）——方法设计

> 用途：论文方法设计稿（对应基金研究内容三“不完备信息下群聚能力分布式动态估计”）。
> 状态：设计稿，尚未在 SwarmSim 中实现；1.1 节的偏差数据来自现有估计器的实测（单次运行），其余数值均为待实验验证的设计参数。
> 参考文献条目需逐一核对后再引用。

---

## 0. 一句话概括

现有估计器让每架无人机先用一跳邻居算出“局部 SCI 分量”，再对这些**非线性指标**做一致性平均；本文改为让无人机对**能精确聚合的底层统计量**做一致性——可加统计量用带遗忘的抗丢包比例一致性，极值/集合类统计量用带时效（TTL）的幂等合并，连通度用分布式幂迭代——各机再在本地把统计量代入 SCI 定义，并给出经保形校准的置信区间。

暂定名：**AMDE（Aggregation-Matched Dynamic Estimation，聚合匹配动态估计）**。

---

## 1. 现有估计器的问题（论文动机）

代码位置：`Source/SwarmSim/Private/SwarmMetrics.cpp`，`ComputeMetrics()` 与 `Consensus()`。

现有流程：

1. 每架无人机 $i$ 用自身和一跳邻居计算局部观测 $z_i=(z_i^{\text{mot}},\dots,z_i^{\text{task}},z_i^{\text{SCI}})$；
2. 以 4 Hz 执行 $x_i \leftarrow x_i + \varepsilon\sum_{j\in\mathcal N_i,\,\text{收到}}(x_j-x_i) + \alpha(z_i-x_i)$，$\alpha=0.15$，链路按 $Q_{ij}\cdot c_j$ 随机丢包（$c_j=1$ 合作，$0.5$ 背叛）。

存在的问题：

| 编号 | 问题 | 后果 |
|---|---|---|
| G1 | 对非线性指标做平均：$\frac1n\sum_i g(\text{局部数据}_i)\neq g(\text{全局数据})$ | 结构性偏差，不随迭代消失 |
| G2 | 局部观测定义与全局真值定义不一致：拓扑分量用“邻居数/6 + 平均链路质量”，而真值是巨连通分量占比 + $\lambda_2$；安全分量真值取全体最小间距，局部取各自最近邻后再平均 | 估计的不是同一个量 |
| G3 | 锚定项 $\alpha(z_i-x_i)$ 使不动点为 $x^\star=\alpha(\alpha I+\varepsilon L)^{-1}z$，而不是平均值；丢包破坏质量守恒 | 即使网络静止也不收敛到平均值 |
| G4 | 无人机降落充电、迫降、重新起飞会让网络成员频繁进出（churn）；估计器不记录信息时效，离开个体的旧信息残留 | 事件后恢复慢、旧值污染 |
| G5 | 只输出点估计；界面上的带宽是各机估计的最大最小值（分歧），不是误差界；三分支预测为启发式权重 | 无法回答“估计有多可信” |
| G6 | 局部观测直接读取仿真器真值（邻居位置精确、无时延） | 基金想定 1–3（突发威胁、通信受限、局部故障）造成的信息缺失没有进入估计器 |
| G7 | API 不支持随机种子，只记录综合 SCI 的 RMSE | 实验无法逐分量、可重复地统计 |

**实测现象（数值见 1.1）**：两个子群各自编队飞向不同任务区时，每架无人机的一跳邻居几乎都是同组成员，局部极化度接近 1，但全局速度和相互抵消，现有估计器的运动协同偏差约 +0.17～+0.24。

> 注：早期界面截图中“真值 0.18、估计 0.91”的对比受真值实现缺陷影响——`ComputeMetrics` 的速度极化度多除了一次 $N_A$（`MeanVel` 已取平均）。该缺陷已在 `SwarmMetrics.cpp` 修正，本节数值均为修正后结果。

### 1.1 现有估计器逐分量偏差实测

场景 E1（默认任务流程），每回合 600 s 仿真时间，统计 $t\ge30$ s；$N=12$ 为 10 个种子，其余规模 5 个种子。表中为“估计 − 真值”在时间、个体、种子上的平均（mean bias），末行为 SCI 的平均绝对误差。所有方法在同一回合内并行运行、共用同一组数据包送达结果（配对比较）。

| 分量 | $N=6$ | $N=12$ | $N=24$ | $N=48$ |
|---|---|---|---|---|
| 运动协同 | +0.238 | +0.212 | +0.217 | +0.168 |
| 空间聚集 | +0.204 | +0.192 | +0.114 | +0.058 |
| 碰撞安全 | +0.189 | +0.299 | +0.356 | +0.381 |
| 通信拓扑 | +0.055 | +0.205 | +0.313 | +0.303 |
| 任务推进 | +0.014 | +0.300 | +0.409 | +0.296 |
| **SCI 偏差** | **+0.021** | **+0.142** | **+0.266** | **+0.309** |
| SCI MAE | 0.048 | 0.185 | 0.277 | 0.310 |
| （对照）AMDE SCI MAE | 0.025 | 0.057 | 0.068 | 0.081 |

读法：

- 偏差几乎全部为正，且 SCI 偏差随规模从 +0.02 增至 +0.31——现有估计器**系统性高估**群聚能力，规模越大越严重。对决策而言，高估比低估更危险。
- 运动协同偏差稳定为正（≈+0.2），与命题 1 一致：子群分区飞行时局部极化≈1，全局极化低。
- 碰撞安全偏差随规模增大：真值是全体最小间距，局部用各自最近邻再平均，个体越多两者差距越大（$\min$ 与平均不交换）。
- 通信拓扑偏差随规模增大：局部只看到一跳邻居，看不到远处的断连。
- 任务推进偏高：局部只统计“已知任务点”的完成率，而真值的分母包含尚未发现的隐藏需求——这正是不完备信息造成的偏差。

### 1.2 G1 的一个可证明结论（运动协同）

命题 1（并集极化不超过子群极化加权和）。设集群划分为子集 $\{\mathcal C_c\}$，$S_c=\sum_{j\in\mathcal C_c}\|v_j\|$，$S=\sum_c S_c$，$\Phi(\mathcal C)=\|\sum_{j\in\mathcal C}v_j\|/\sum_{j\in\mathcal C}\|v_j\|$。则
$$
\Phi\Big(\bigcup_c\mathcal C_c\Big)\;\le\;\sum_c \frac{S_c}{S}\,\Phi(\mathcal C_c),
$$
当且仅当各子群平均速度方向一致时取等号。

证明：三角不等式 $\|\sum_c\sum_{j\in\mathcal C_c}v_j\|\le\sum_c\|\sum_{j\in\mathcal C_c}v_j\|$，两边除以 $S$。□

推论：只要子群运动方向不一致，对局部极化度做（加权）平均就会**系统性高估**全局运动协同，且偏差不随一致性迭代消失。这正是“分组分区执行任务”时现有估计器的工况。类似地，安全分量是最小值（$\min$ 与平均不交换），拓扑分量是谱量（$\lambda_2$ 不可加），几何平均的 SCI 也不与算术平均交换（Jensen 间隙）。

---

## 2. 问题建模

### 2.1 集群、通信与不完备信息

- 机队名册 $\mathcal V=\{1,\dots,N\}$，$t$ 时刻在役集合 $\mathcal A(t)\subseteq\mathcal V$（空中且健康，对应 `IsActive()`），$n(t)=|\mathcal A(t)|$。
- 通信轮次 $k$（周期 $T_c=0.25$ s），通信图 $\mathcal G(k)=(\mathcal A,\mathcal E(k))$；链路质量 $Q_{ij}(k)\in[0,1]$ 由距离、视距、干扰决定（`LinkQuality()`）。
- $j\to i$ 的数据包以概率 $\pi_{ij}(k)=Q_{ij}(k)\,c_j(k)$ 独立送达，$c_j=1$（合作）或 $c_j<1$（有限合作/背叛个体少共享）。无线广播：每机每轮发送一个包，所有邻居独立接收。
- **个体不完备信息系统**（对应基金式 (19)–(23) 的 $S=\langle U,A,V,b\rangle$）：无人机 $i$ 持有表 $S_i(t)=\langle\mathcal V,\mathcal A_{\text{attr}},V,b_i^t\rangle$，属性 $a\in\{p,v,\text{状态},\text{簇首}\}$，
  $$
  b_i^t(j,a)=\begin{cases}\text{最近一次收到的值},&\tau_{ij}^a(t)\le\tau_{\max}^a\\ *,&\text{否则（缺失）}\end{cases}
  $$
  其中 $\tau_{ij}^a(t)$ 为信息年龄（Age of Information, AoI）。基金的三种想定对应三种缺失机制：
  - 想定 1 突发威胁：部分个体失控，其行记录长时间为 $*$；
  - 想定 2 通信受限：全体记录 AoI 同步增长，个体仍可自主飞行；
  - 想定 3 局部故障：部分个体状态噪声增大、只能部分控制。

### 2.2 估计对象

真值五个分量与 SCI 与现有实现保持一致（`ComputeMetrics()`）：
$$
\mathrm{SCI}(t)=\prod_{m=1}^{5}\Phi_m(t)^{w_m},\qquad \sum_m w_m=1 .
$$

### 2.3 估计目标

每架在役无人机 $i$ 在每轮输出点估计 $\hat\Phi_{i,m}(t)$ 与区间 $\mathcal C_{i,m}(t)$，$m\in\{1,\dots,5,\mathrm{SCI}\}$，满足：

- (O1) 跟踪精度：最小化时间与个体平均误差 $\frac1T\sum_t\frac1{n}\sum_i|\hat\Phi_{i,m}-\Phi_m|$，以及事件后的恢复时间；
- (O2) 覆盖率：$\Pr\{\Phi_m(t)\in\mathcal C_{i,m}(t)\}\ge1-\alpha$，同时区间尽量窄；
- (O3) 通信约束：每机每轮消息长度与 $N$ 无关（任务层除外，其长度随任务点数增长）。

---

## 3. 方法

### 3.1 聚合代数分解：把 SCI 写成可聚合统计量的函数

关键观察：每个分量都是若干**全局统计量**的显式函数，而每个全局统计量按其聚合代数可归入四类之一，每类有一个“不动点恰好等于真值”的分布式原语。

| 分量 | 本地原语 $u_i$ | 全局统计量 | 聚合代数 | 分布式原语 |
|---|---|---|---|---|
| 运动协同 | $v_i\in\mathbb R^3$，$s_i=\|v_i\|$ | $\bar v,\ \bar s$ | 可加（均值） | 加性层 3.2 |
| 空间聚集 | $p_i\in\mathbb R^2$，$r_i=\|p_i\|^2$，最近邻距离 $d_i$ | $\bar p,\ \bar r,\ \bar d,\ n$ | 可加 | 加性层 |
| 碰撞安全 | $d_i$ | $\min_i d_i$ | 幂等（极值） | 幂等层 3.3 |
| 通信拓扑 | 本机链路权 $Q_{ij}$，连通分量成员 | 巨分量占比 $n_{\text{gc}}/n$，$\lambda_2(L_Q)$ | 计数 + 谱 | 加性层（计数）+ 谱层 3.4 |
| 任务推进 | 已知任务点、投放计数 | $\sum_s \text{delivered}_s/\sum_s\text{demand}_s$ | 集合并 + 单调计数 | 幂等层（CRDT） |

本地代入：
$$
\begin{aligned}
\hat\Phi_{\text{mot}}&=\|\hat{\bar v}\|/\hat{\bar s},\\
\hat R_g^2&=\hat{\bar r}-\|\hat{\bar p}\|^2,\quad
\hat\Phi_{\text{spa}}=0.55\,e^{-((\hat{\bar d}-d^\star)/d^\star)^2}+0.45\,e^{-\max(0,\hat R_g/R_{\text{ref}}(\hat n)-1)},\\
\hat\Phi_{\text{saf}}&=\mathrm{clip}\big((\widehat{\min d}-120)/360\big),\\
\hat\Phi_{\text{top}}&=0.55\,\widehat{\mathrm{GF}}+0.45\,(1-e^{-\hat\lambda_2/0.5}),\\
\widehat{\mathrm{SCI}}&=\exp\Big(\sum_m w_m\log\max(\hat\Phi_m,10^{-4})\Big).
\end{aligned}
$$

命题 2（精确性）。若通信图静止且强连通、无成员变动、遗忘率 $\gamma\to0$，则各原语收敛到对应全局统计量的真值，因而 $\hat\Phi_{i,m}\to\Phi_m$ 对所有 $i,m$ 成立（连续映射定理）；这与命题 1 所示的“指标平均”形成对比。

### 3.2 加性层：带自适应遗忘的抗丢包比例一致性

每机维护分子 $y_i\in\mathbb R^{q}$（$q$ 个可加通道）与分母 $w_i\in\mathbb R$，以及累计发送量（running sum）$\sigma_i\in\mathbb R^{q+1}$；对每个入邻居 $j$ 记录上次收到的累计量 $\rho_{ij}$。每轮：

1. **遗忘与注入**：$(y_i,w_i)\leftarrow(1-\gamma_i)(y_i,w_i)+\gamma_i(u_i(k),1)$。
2. **分裂与广播**：$d_i=|\mathcal N_i|+1$，份额 $\delta_i=(y_i,w_i)/d_i$；本机保留一份，$\sigma_i\leftarrow\sigma_i+\delta_i$，$(y_i,w_i)\leftarrow\delta_i$；广播 $(\sigma_i,\delta_i)$。
3. **接收**：对收到的 $j$ 的包，若为首次接触则只接收本轮份额 $\delta_j$，否则接收增量 $\sigma_j-\rho_{ij}$（丢失的份额在下次收到时补回）；$\rho_{ij}\leftarrow\sigma_j$。
4. **输出**：$\widehat{\bar u}_i=y_i/w_i$。

通道：$v$（3）、$s$、$p$（2）、$r$、$d$、领导者指示 $\ell$（用于连通分量规模，见 3.4）、注入时刻 $t$（用于估计信息年龄，见 3.6）、谱层所需的两个矩（见 3.4），共 $q=12$。

**为什么同时需要 running sum 和遗忘**：running sum 处理**短暂丢包**（最常见），使质量在链路最终送达时精确守恒（Hadjicostis 等）；遗忘处理**结构变化**（个体离开、链路永久断开、首次接触时的份额错配），这些情况下残留的“幽灵质量”按 $(1-\gamma)^k$ 衰减。两者互补，缺一则要么在丢包下漂移、要么在成员变动后长期偏置。

**自适应遗忘**：$\gamma_i(k)=\gamma_{\min}+(\gamma_{\max}-\gamma_{\min})\,\eta_i(k)$，其中变化指示 $\eta_i\in[0,1]$ 取以下三者的最大值：

- 邻居集合 Jaccard 变化率超过阈值；
- 本地原语新息 $\|u_i(k)-u_i(k-1)\|$ 超过其滑动标准差的 $3$ 倍；
- 收到更大的**事件纪元号**（幂等层以 max 合并传播；任何个体检测到故障/迫降/新任务即令纪元加一），此后 $T_b$ 秒内保持高遗忘。

纪元机制让同一连通分量内的个体几乎同步提高遗忘率，减小异质 $\gamma_i$ 引起的加权偏差。

**命题 3（跟踪误差分解，待严格证明）**。在 $\pi_{ij}\ge\pi_{\min}>0$ 的随机丢包与有界输入变化率 $\|\Delta\bar u\|\le\dot u_{\max}T_c$ 下，期望跟踪误差满足
$$
\mathbb E\|\widehat{\bar u}_i(k)-\bar u(k)\|\;\le\;
\underbrace{C_1\frac{\gamma}{\gamma+\mu}\,\mathrm{spread}(u)}_{\text{局部偏置}}
+\underbrace{C_2\frac{1-\gamma}{\gamma}\,\dot u_{\max}T_c}_{\text{跟踪滞后}}
+\underbrace{C_3(1-\gamma)^{k-k_0}M_{\text{ghost}}}_{\text{幽灵质量}},
$$
$\mu$ 为期望混合矩阵的谱隙。前两项随 $\gamma$ 反向变化，给出最优固定遗忘率 $\gamma^\star$ 的显式权衡；第三项说明事件后提高 $\gamma$ 可加速恢复。证明思路：把遗忘写成向虚拟“源节点”的边，套用带丢包 push-sum 的列随机矩阵乘积收敛分析。

### 3.3 幂等层：带时效的极值与集合合并

记录 $\mathcal R=(\text{值},\text{来源 id},\text{时间戳})$。合并规则对重复和丢包天然稳健（幂等、交换、结合）：

- **最小间距**：每机每轮刷新本机记录 $(d_i,i,t)$；合并时取未过期（年龄 $<\mathrm{TTL}$）记录中的最小值。个体离开后，其记录在 TTL 后过期。
- **领导者**：未过期记录中最小 id（实现中保留，供代理认领等使用）。
- **名册（LWW）**：每机每轮刷新本机记录（在役/计入/离场状态、时间戳），另记一份“只经 UAV 间链路传来”的时间戳。**名册条目不因沉默而过期**：任务名册事先已知，未收到离场（降落、迫降）消息即视为在役。若按心跳超时删除条目，完全断开超过超时的子群会“忘记”机队其余部分，把自身当成全体（实测拓扑分量偏差因此达 +0.25），这一点是实现中发现的关键设计约束。
- **事件纪元**：取最大值。
- **任务层（CRDT）**：每个任务点的“已知”取或，“已投放数”取最大值，需求取最大值。消息长度随任务点数线性增长。
- **任务推进的分母**：总需求在回合中约增长 3 倍（新任务点陆续出现），固定先验会严重低估分母。实现中由地面站广播“已获情报的线索数” $K$（取最大值传播），本机估计 $\hat\Phi_{\text{task}}=D/(D_k+(K-K_k)\bar h)$，其中 $D$ 为已投放量，$D_k$、$K_k$ 为本机已知任务点的需求与个数，$\bar h$ 为已知任务点平均需求。

TTL 的选择：值沿最短路每轮以至少 $\pi_{\min}$ 的概率前进一跳，故 $\mathrm{TTL}\gtrsim D\,T_c/\pi_{\min}$（$D$ 为直径）可避免正常情况下的记录闪断；过大则离开个体的旧值残留更久。采用自适应 TTL：取本机观测到的记录年龄分布的 95% 分位乘以 1.5。

### 3.4 拓扑分量：名册心跳 + 链路状态层

- **分量规模**：$\hat n_c$ = 本机名册中心跳年龄不超过 TTL 的个体数（幂等，不受加性层混合偏置影响）。早期实现用“领导者注入 1”的比例估计 $1/\hat{\bar\ell}$，实测在 $n_c=12$ 时波动于 5～29，已弃用；心跳计数在连通时精确为 12/12，分裂后为 5～6。
- **机队在役数** $\hat n$：名册中未离场的个体数（不过期，见 3.3）。
- **巨分量占比与断连判定**：$\widehat{\mathrm{GF}}=\hat n_c/\hat n$；若只经 UAV 链路的心跳计数小于 $\hat n$，UAV 通信图不连通，$\hat\lambda_2=0$ 精确成立。
- **代数连通度（链路状态层）**：每机广播自己的 UAV 间邻接行（邻居 id 与链路质量 $Q$，带时间戳），并转发已知的全部行，按时间戳 LWW 合并（与 OSPF 的链路状态泛洪同构，幂等）。每机每 8 轮（按编号错开）用本机重建的图计算 $\lambda_2$：对 $M=L+\kappa\mathbf 1\mathbf 1^\top/n$ 做 Cholesky 分解后逆迭代（连通图上 $M$ 的最小特征值即 $\lambda_2$），行记录时效 10 s。
- **为何不用分布式幂迭代**：原设计按 Yang 等（Automatica 2010）对 $(I-\alpha L_Q)$ 做去均值的分布式幂迭代，所需均值与二阶矩由加性层提供。离线复现表明：均值精确时约 50 轮收敛；但均值来自带丢包、带遗忘的 push-sum 时，均值估计的滞后使共模分量主导或振荡，在所测全部参数组合（去均值增益 0.05～1.0、$\gamma$ 0.03～0.3、归一化指数 0.25/0.5）下约 120 轮后坍缩到 0 或发散；仿真内 $\hat\lambda_2$ 为 0.01～0.5（真值 0.9～6.3）。改用链路状态层后，$\hat\lambda_2$ 与真值一致（6.4～6.7 对 6.39；0.99～1.13 对 0.98；分裂后 0）。代价是消息长度 $O(|E|)$，见 3.7。$O(1)$ 消息的稳定谱估计留作开放问题。

### 3.5 不完备信息的处理：只用可验证信息 + 可补全度作为不确定度特征

本地原语 $d_i$（最近邻距离）需要邻居位置。**AMDE 的点估计只使用可验证的信息**：

1. 机载相对感知范围内：直接测量；
2. 感知范围外：只用年龄不超过 $\tau_{\text{fresh}}=1$ s 的邻居记录（且只在预测距离大于感知半径时采纳——感知范围内未见到即说明对方已不在该处）。

**评估过但未采纳的补全**（保留为对照变体 AMDE+Impute）：对较旧的记录，$\tau_{ij}\le\tau_{\text{kin}}$ 时按最近一次广播的速度匀速外推 $\hat p_j=p_j+v_j\tau_{ij}$；$\tau_{ij}>\tau_{\text{kin}}$ 时按**粗糙集容差类**补全——容差关系 $T(j,l)$ 要求双方在均已知的属性（所属簇、飞行状态）上取值相同，用与 $j$ 容差的、记录新鲜的个体的平均速度外推 $j$ 的位置。20 个种子的全量扫描表明，加入这一补全在任何条件下都没有降低误差，并在 $N=12$ 的 10 个条件中有 5 个（均为通信退化或复合冲击条件）显著变差（约 +0.001 SCI MAE）。原因是外推位置在机动频繁时偏离真实位置，引入的虚假近邻使最近邻距离偏小，抵消了信息量的增加。因此 AMDE 不在点估计中使用补全。

**可补全度仍作为不确定度特征**：$\kappa_i=$ 本机旧记录所在容差类中记录新鲜的比例（基金所述“计算相容类与属性可补全度”），不参与点估计，只作为 3.6 区间尺度模型的特征 $1-\kappa_i$：信息越不完备，区间越宽。这样粗糙集只用于度量不完备程度，而不是把不完备信息当作确定值补齐。

**沉默个体代理注入（想定 1、3）**：仍在役但长时间不发包的个体 $j$，其原语无法由自己注入加性层。由“最近与 $j$ 有新鲜接触的个体中 id 最小者”（经幂等层确定，唯一）代为注入 $j$ 最近一次记录的原语（不做外推，见 3.5），避免该个体从统计中消失；$j$ 恢复发包后代理自动撤销（遗忘机制清除代理质量）。

### 3.6 经保形校准的不确定度

**本地误差特征** $f_{i}=(1-\hat n_c/\hat n,\ \hat a_i,\ \hat a_i\cdot|\dot{\hat\Phi}_i|,\ \hat\Delta_i,\ 1-\bar\kappa_i,\ \hat n_{\text{silent}}/\hat n)$：

- $\hat a_i=t-\hat{\bar t}_i$：加性层“注入时刻”通道给出的平均信息年龄（常数长度消息即可估计 AoI）；
- $\dot{\hat\Phi}_i$：本机估计的近期变化率；
- $\hat\Delta_i$：本轮收到的邻居估计与本机估计的最大差（未混合程度）；
- $\kappa_i$：本机旧记录的可补全度（见 3.5；只作特征）。

**尺度模型**：$\hat\sigma_{i,m}=\exp(\theta_m^\top[1;f_i])$，在训练回合上用 $\log|\hat\Phi-\Phi|$ 回归拟合。

**归一化分裂保形**：在与训练、测试回合种子不重叠的校准回合上计算归一化分数 $s=|\hat\Phi_{i,m}-\Phi_m|/\hat\sigma_{i,m}$，取 $\hat q_m$ 为 $\lceil(n_{\text{cal}}+1)(1-\alpha)\rceil$ 阶次序统计量，部署时
$$
\mathcal C_{i,m}=\big[\hat\Phi_{i,m}-\hat q_m\hat\sigma_{i,m},\ \hat\Phi_{i,m}+\hat q_m\hat\sigma_{i,m}\big]\cap[0,1]\cap\mathcal B_{i,m},
$$
$\mathcal B_{i,m}$ 为逻辑硬界（如断连时 $\lambda_2=0$；任务推进的上下界 $[D/(D_k+H_{\max}),\,D/D_k]$，$H_{\max}$ 为先验情报给出的隐藏需求上界）。

**保证**：若每个校准回合只抽取一个 (时刻, 个体) 样本，则校准样本与测试样本可交换，边际覆盖率 $\ge1-\alpha$（Vovk 等；Lei 等）。使用回合内全部样本时为近似保证，需在实验中报告实际覆盖率。

**在线修正（可选）**：当个体与地面站重新连通、地面站下发回放得到的真值标签时，用自适应保形推断（Gibbs & Candès 2021）更新 $\alpha_t$，在分布漂移下保持长期覆盖率。

SCI 区间：直接对 SCI 校准；或用分量区间的单调传播 $[\prod L_m^{w_m},\prod U_m^{w_m}]$ 作保守备选。

### 3.7 复杂度与消息长度

| 方法 | 每机每轮消息 | 随 $N$ 增长 |
|---|---|---|
| AMDE（不含拓扑链路状态） | 加性层 13 个浮点数 + 运行和 13 个 + 幂等记录约 5 条 + 名册 $N$ 个状态位与时间戳 + 任务层 $2\times$任务点数 | 名册与任务层线性，其余否 |
| AMDE 链路状态层 | 已知邻接行，$O(|E|)=O(N\bar d)$ | 是（可改为只发变化行） |
| 全状态泛洪（上界基线） | $N\times$（位置、速度、最近邻距离、时间戳） | 是，$O(N)$ |
| 现有估计器 | 6 个浮点数 | 否 |

$N=48$ 时 AMDE 的统计量部分约 0.2 kB，全状态泛洪约 1.5 kB（均为 4 Hz）。链路状态层在全量转发时与泛洪同阶；只发生变化的行（增量）可显著降低，但尚未实现与测量。H4 需据此表述为“除拓扑层外消息长度与 $N$ 无关”。

---

## 4. 理论结果清单（论文第 IV 节）

| 编号 | 内容 | 状态 |
|---|---|---|
| 命题 1 | 局部极化平均系统性高估全局运动协同 | 已证 |
| 命题 2 | 静态无丢包下 AMDE 各分量精确收敛 | 由各原语经典结果 + 连续映射定理直接得到 |
| 命题 3 | 遗忘-丢包-成员变动下的跟踪误差三项分解与最优 $\gamma^\star$ | 需严格证明（基于带丢包 push-sum 的随机矩阵乘积分析） |
| 命题 4 | 幂等层记录的期望传播时延与 TTL 下界 | 首达时间分析，难度低 |
| 命题 5 | 归一化分裂保形的边际覆盖率 | 直接引用 |

---

## 5. 实验设计（在 SwarmSim 中）

### 5.1 研究问题与假设

- H1（偏差）：AMDE 消除现有估计器在分组分区执行任务时的结构性偏差，尤其是运动协同与拓扑分量。
- H2（鲁棒）：在丢包率 0–70%、成员变动和网络分裂下，AMDE 的误差与恢复时间显著优于不含 running sum 或不含遗忘的变体。
- H3（不确定度）：校准区间在常规与事件条件下的经验覆盖率接近 $1-\alpha$，宽度随信息年龄与分裂程度单调变化。
- H4（代价）：AMDE 的精度接近全状态泛洪，而消息长度不随 $N$ 增长。

### 5.2 场景

| 场景 | 设置 | 对应想定 |
|---|---|---|
| E1 常规 | 默认任务流程 | — |
| E2 通信退化 | 包送达概率整体乘以 $\{1, 0.7, 0.5, 0.3\}$；干扰区 | 想定 2 |
| E3 成员变动 | 执行器故障致迫降、降落充电与再起飞 | 想定 1 |
| E4 网络分裂 | 子群分赴远距任务区、中继机失效 | 想定 2 |
| E5 局部故障 | 执行器退化、状态噪声增大 | 想定 3 |
| E6 复合冲击 | `compound_fault` | 1+2+3 |
| E7 有限合作 | 背叛个体比例 $\{0,0.15,0.3,0.5\}$ | 研究内容一、二的耦合 |
| 规模 | $N\in\{6,12,24,48\}$ | — |

每个条件至少 20 个随机种子；训练、校准、测试种子互不重叠。

### 5.3 对比方法

- B0 现有 SwarmSim 估计器（指标层平均 + 锚定）；
- B1 一阶动态平均一致性（Zhu & Martínez 2010），作用在与 AMDE 相同的统计量上——用于分离“分解”与“鲁棒跟踪”两项贡献；
- B2 比例-积分动态一致性（Freeman 等 2006）；
- B3 push-sum（Kempe 等 2003）+ 周期重启；
- B4 全状态泛洪 + AoI 外推（精度上界，通信代价 $O(N)$）；
- B5 地面站集中式（只用与地面站连通个体的数据，再下发）。

### 5.4 消融

去掉：统计量分解（退回指标层平均）、running sum、遗忘（$\gamma=0$+重启）、自适应遗忘（固定 $\gamma$）、TTL、代理注入、保形校准（只用启发式 $\hat\sigma$）；另加一个“加入”变体：AMDE+Impute（信息年龄外推 + 容差类补全）。

### 5.5 指标

- 逐分量与 SCI：时间-个体平均绝对误差、RMSE、偏差、最差个体误差；
- 事件响应：恢复时间（误差回到 $\epsilon$ 以内并保持 5 s）、事件后 30 s 内的误差积分；
- 不确定度：经验覆盖率、平均区间宽度、按事件/非事件分段的覆盖率；
- 代价：每机每秒字节数、每轮计算时间；
- 统计检验：按种子配对的 Wilcoxon 符号秩检验，报告均值与 95% 置信区间。

### 5.6 计划中的主要图表

1. 示意图：四类聚合代数与原语的映射（方法总图）；
2. 复合冲击前后 SCI 及五分量的真值、各方法估计与 AMDE 区间时序图；
3. 误差-丢包率曲线（各方法）；
4. 误差-规模曲线与消息长度-规模曲线（双轴）；
5. 覆盖率-名义水平校准图（reliability diagram），以及区间宽度-信息年龄散点；
6. 消融表；
7. 遗忘率 $\gamma$ 的偏置-滞后权衡曲线（验证命题 3）。

---

## 6. SwarmSim 实现状态

| 项 | 文件 | 状态 |
|---|---|---|
| 估计器模块 | `Public/SwarmEstimator.h`、`Private/SwarmEstimator.cpp` | 已实现：加性层（Leaky / Restart / FODAC 三种模式）、幂等层（TTL 极值、名册、代理认领、事件纪元）、链路状态拓扑层、沉默个体代理注入、保形区间；AoI 外推与容差类补全只在 AMDE+Impute 变体中启用 |
| 方法组 | `FEstimatorBank` | 13 个方法在同一回合内并行运行、共用每轮的数据包送达掩码（配对比较），只读不回馈控制：Legacy、FODAC、PushSum、Flooding、Central、AMDE、AMDE-ML（指标层平均）、AMDE-noRS、-noLeak、-fixedG、-noTTL、-noProxy、AMDE+Impute |
| 调度 | `SwarmManager.cpp` | 每 0.5 s 仿真时间一轮，紧随 `ComputeMetrics()` |
| 可重复 | `reset {n, seed}` | 固定场景随机数；注意帧时间不同仍会使同种子回合有轻微差异，因此比较一律在回合内配对 |
| 通信退化 | `set_comm_scale {value}` | 只缩放估计器数据包的送达概率 |
| 输出 | `get_estimates {estimator?}`、`est_log {dir, tag}` | 每方法汇总（MAE、偏差、最大误差、覆盖率、宽度）；AMDE 逐机估计、区间、特征写 CSV |
| 校准 | `set_calibration {theta[6][7], q[6]}` | 下发尺度模型与分位数 |
| 批量实验 | `Tools/est_experiments.py` | `run`（场景 × 规模 × 种子）、`report`（均值 ± 95% CI、配对 Wilcoxon）、`calibrate`（训练/校准/测试种子分离，离线评估覆盖率）、`plots` |
| 未实现 | — | E7 背叛比例的 API 控制；B2 比例-积分一致性；HUD 中显示区间；链路状态增量发送 |

时间尺度 32 时 600 s 回合约 3.5 s（$N=48$ 约 6 s），每个条件 20 个种子的完整扫描在数分钟内完成。

### 6.1 全量扫描结果（20 个种子/条件）

完整表格见 [results/sweep_tables.md](results/sweep_tables.md)（由 `Tools/est_tables.py` 生成），逐回合指标见 `results/aggregate.csv`，图见 `results/*.png`。共 320 个回合：$N=12$ 下 E1–E6（E2 含送达 ×0.7/0.5/0.3/0.2/0.1）共 10 个条件，另有 E1、E6 在 $N=6/24/48$ 下的规模扫描。以下为 AMDE 去掉补全后的结果。

**SCI MAE（$N=12$）**：

| 场景 | Legacy | Central | FODAC | PushSum | Flooding | **AMDE** |
|---|---|---|---|---|---|---|
| E1 常规 | 0.202 | 0.087 | 0.067 | 0.071 | 0.049 | **0.056** |
| E2 送达 ×0.3 | 0.200 | 0.093 | 0.073 | 0.080 | 0.056 | **0.059** |
| E2 送达 ×0.1 | 0.206 | 0.099 | 0.071 | 0.079 | 0.058 | **0.058** |
| E3 成员变动 | 0.201 | 0.076 | 0.065 | 0.070 | 0.050 | **0.057** |
| E4 中继失效 | 0.202 | 0.094 | 0.070 | 0.074 | 0.054 | **0.060** |
| E5 气流扰动 | 0.190 | 0.082 | 0.066 | 0.069 | 0.049 | **0.055** |
| E6 复合冲击 | 0.216 | 0.087 | 0.075 | 0.081 | 0.057 | **0.062** |

**SCI MAE 随规模（E1）**：

| $N$ | Legacy | Central | FODAC | PushSum | Flooding | **AMDE** |
|---|---|---|---|---|---|---|
| 6 | 0.088 | 0.049 | 0.044 | 0.053 | 0.042 | **0.038** |
| 12 | 0.202 | 0.087 | 0.067 | 0.071 | 0.049 | **0.056** |
| 24 | 0.265 | 0.065 | 0.077 | 0.078 | 0.044 | **0.069** |
| 48 | 0.308 | 0.071 | 0.080 | 0.082 | 0.048 | **0.080** |

结论（按种子配对 Wilcoxon，$p<0.05$）：

1. **H1 成立**：现有估计器的 SCI 偏差随规模从 +0.05 增至 +0.31；AMDE 在全部 $N=12$ 条件下显著优于 Legacy、Central、FODAC、PushSum，误差约为 Legacy 的 1/3～1/4。
2. **与上界的差距**：全状态泛洪在 10 个 $N=12$ 条件中的 9 个显著优于 AMDE（差 0.003～0.008），只在送达 ×0.1 时持平；$N=6$ 时 AMDE 在 E1、E6 中都显著优于泛洪。
3. **规模优势收窄**：AMDE 相对 FODAC 的优势从 $N=12$ 的约 0.011 降到 $N=48$ 的 0～0.001；$N=48$ 的 E1 中地面站集中式（Central）显著优于 AMDE（E6 中不显著）。H4 需改写：AMDE 的优势集中在中小规模（$N\le24$）。
4. **SCI 偏差近零部分来自抵消**：AMDE 的运动、空间、安全分量偏正，拓扑偏负，在几何平均后相互抵消（见 `sweep_tables.md` 表 5）。论文应报告逐分量误差，不能只报 SCI。
5. **消融**：统计量分解（AMDE-ML 的 SCI MAE 为 0.16～0.29）是最主要的贡献；running sum（noRS）、TTL（noTTL）、代理注入（noProxy）在全部条件下显著有益。遗忘（noLeak）与自适应遗忘（fixedG）在 $N\le12$ 下有小而显著的收益（约 0.002～0.005），在 $N\ge24$ 时多不显著。**补全（AMDE+Impute）在任何条件下都不更好，在 5 个 $N=12$ 条件中显著更差**，因此已从 AMDE 中去掉（见 3.5）。
6. **事件响应**：事件后 30 s 误差积分 AMDE（0.88～1.42）与 FODAC/PushSum 相当或略好，显著好于 Legacy（3.6～4.3）与 Central（2.0～2.4），但不如泛洪（0.47～0.94）。“恢复时间”对阈值 0.05 敏感、波动大，宜只报告积分指标。
7. **保形区间**（$N=12$，训练种子 1–8、校准 9–14、测试 15–20，$\alpha=0.1$）：测试覆盖率运动 0.90、空间 0.92、安全 0.91、拓扑 0.95、任务 0.84、SCI 0.89。任务分量覆盖不足（事件导致分布漂移，回合内样本不可交换），可采用每回合单样本校准或自适应保形。特征尺度模型使安全区间较常数宽度窄 20%（0.65 对 0.81），运动、空间略窄，拓扑、任务、SCI 反而更宽。全规模联合校准（$N=6$–48）覆盖率 0.86～0.93。

### 6.2 已知局限

1. **安全分量**：全体最小间距是快速变化的瞬时量，TTL 极值传播有数秒滞后，所有闲聊类方法安全分量 MAE 约 0.20（泛洪 0.14）。可考虑在极值记录中携带闭合速率做外推。
2. **完全分区**：断开超过 30 s 的子群无法观测对方的速度与位置，运动分量偏高、拓扑分量偏低（只知本分量规模而非巨分量规模）。这是信息论意义上的限制，所有分布式方法（包括泛洪）同样受限。
3. **通信退化不敏感**：网状链路冗余高，送达降到 ×0.1 时 AMDE 的 SCI MAE 只从 0.057 升到 0.059；但逐分量误差明显上升（运动 0.19→0.26，拓扑 0.07→0.13），SCI 上被抵消。
4. **链路状态层消息长度** $O(|E|)$，与泛洪同阶；增量发送尚未实现。

## 7. 论文结构建议（IEEE Trans 风格，前人工作并入引言）

- **题目候选**：*Aggregation-Matched Distributed Dynamic Estimation of UAV Swarm Cohesion Capability under Incomplete Information*
- **I. Introduction**：群聚能力评估的意义 → 现有评估依赖全局信息 → 分布式估计的三个难点（非线性复合指标、丢包与成员变动、不完备信息下缺少可信度）→ 前人工作（动态平均一致性、push-sum 与 running sum、极值传播、分布式代数连通度估计、信息年龄、保形预测、粗糙集不完备信息系统）及其不足 → 贡献三条：
  1. 聚合代数分解，证明指标层平均的系统偏差并给出无偏的统计量层估计；
  2. running sum + 事件纪元驱动的自适应遗忘，统一处理丢包、成员变动和网络分裂，给出跟踪误差分解；
  3. 不完备信息下只用可验证信息做点估计、以可补全度与信息年龄驱动的分布式保形置信区间（并报告补全的负结果：外推补全不提高精度）。
- **II. Problem Formulation**：第 2 节内容。
- **III. Method**：第 3 节内容。
- **IV. Analysis**：第 4 节命题。
- **V. Experiments**：第 5 节；先说明面临的现实挑战（分区任务、通信退化、故障），再给数据、指标、基线与配置。
- **VI. Discussion and Limitations**：真值只能在仿真或动捕实验中获得；保形保证依赖校准与部署场景可交换；未考虑恶意篡改（拜占庭）个体，可结合 W-MSR 类弹性一致性扩展；分簇两级聚合（簇首聚合后经网关转发）可进一步缩短跨簇混合时间，留作扩展。
- **VII. Conclusion**。

实物验证（可选）：若有 Crazyflie + 动作捕捉条件，可用动捕真值在实物飞行中做校准与覆盖率检验，直接回应“仿真真值”的局限。

---

## 8. 参考文献（待逐条核对）

1. R. Olfati-Saber, R. M. Murray, “Consensus problems in networks of agents with switching topology and time-delays,” *IEEE TAC*, 2004.
2. D. P. Spanos, R. Olfati-Saber, R. M. Murray, “Dynamic consensus on mobile networks,” *IFAC World Congress*, 2005.
3. R. A. Freeman, P. Yang, K. M. Lynch, “Stability and convergence properties of dynamic average consensus estimators,” *IEEE CDC*, 2006.
4. M. Zhu, S. Martínez, “Discrete-time dynamic average consensus,” *Automatica*, 2010.
5. S. S. Kia et al., “Tutorial on dynamic average consensus: The problem, its applications, and the algorithms,” *IEEE Control Systems Magazine*, 2019.
6. D. Kempe, A. Dobra, J. Gehrke, “Gossip-based computation of aggregate information,” *FOCS*, 2003.
7. C. N. Hadjicostis, N. H. Vaidya, A. D. Domínguez-García, “Robust distributed average consensus via exchange of running sums,” *IEEE TAC*, 2016.
8. P. Yang et al., “Decentralized estimation and control of graph connectivity for mobile sensor networks,” *Automatica*, 2010.
9. D. Mosk-Aoyama, D. Shah, “Fast distributed algorithms for computing separable functions,” *IEEE Trans. Inf. Theory*, 2008.
10. C. Baquero, P. S. Almeida, R. Menezes, “Fast estimation of aggregates in unstructured networks,” *ICAS*, 2009（极值传播）.
11. S. Kaul, R. Yates, M. Gruteser, “Real-time status: How often should one update?” *IEEE INFOCOM*, 2012.
12. V. Vovk, A. Gammerman, G. Shafer, *Algorithmic Learning in a Random World*, Springer, 2005.
13. J. Lei et al., “Distribution-free predictive inference for regression,” *JASA*, 2018.
14. I. Gibbs, E. Candès, “Adaptive conformal inference under distribution shift,” *NeurIPS*, 2021.
15. Z. Pawlak, “Rough sets,” *Int. J. Computer and Information Sciences*, 1982.
16. M. Kryszkiewicz, “Rough set approach to incomplete information systems,” *Information Sciences*, 1998.
17. M. Shapiro et al., “Conflict-free replicated data types,” *SSS*, 2011.
18. H. J. LeBlanc et al., “Resilient asymptotic consensus in robust networks,” *IEEE JSAC*, 2013.
19. T. Vicsek et al., “Novel type of phase transition in a system of self-driven particles,” *Phys. Rev. Lett.*, 1995.
