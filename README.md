# SwarmSim：空中无人集群有限合作演化与群聚能力动态估计仿真平台

SwarmSim 是一个用 Unreal Engine 5.6 C++ 实现的三维无人集群仿真实验平台，服务于国家自然科学基金联合基金项目《空中无人集群有限合作演化及群聚能力动态估计》，对应申请书的**研究内容四（集成仿真与分析）**。研究内容一至三的模型与方法都能在平台中复现、观测并定量记录。

平台做三件事：

- **集群仿真**：在 28 m × 28 m 的室内飞行实验室中，2–128 架约 130 g 的四旋翼（默认 6 架）搜索、上报、分配并执行抽象任务点。场景包含异构分工、通信受限、环境扰动、局部故障、时变任务和不完备信息。每架飞行器都有 6 自由度刚体动力学、旋翼与空气动力、电池和级联飞控，物理步频 360 Hz。
- **群聚能力估计**：五维群聚能力指数（SCI）的真值，与一组并行运行的分布式估计器的输出逐轮对比。估计器包括动态平均一致、push-sum、AMDE（只交换汇总量）、全状态泛洪、预测触发泛洪（PTF）等，所有估计器共用同一组丢包实现，并核算每包字节数。
- **可重复实验**：用 Python 批量跑场景 × 规模 × 种子，事件按仿真时钟注入，可配置信道争用、包长相关丢包、突发丢包，结果直接汇总成论文表格。

![全局俯视：子群任务区、通信拓扑、任务点与气流扰动区](docs/images/topdown.jpg)

**演示视频**（2 分 32 秒，中文字幕已嵌入画面）：12 架无人机起飞编队、感知搜索、执行器故障与簇首改选、通信干扰、气流扰动、群聚能力估计、Python API 接管。点击图片观看，或[下载视频](docs/video/swarmsim_demo.mp4)；字幕文本见 [subtitles_zh.srt](docs/video/subtitles_zh.srt)。

[![演示视频：执行器故障后飞控重新分配推力](docs/images/video_cover.jpg)](docs/video/swarmsim_demo.mp4)

## 目录

1. [快速开始](#1-快速开始)
2. [场景与研究内容](#2-场景与研究内容)
3. [飞行器与空气动力学模型](#3-飞行器与空气动力学模型)
4. [集群算法（研究内容一、二）](#4-集群算法研究内容一二)
5. [群聚能力表征与分布式估计（研究内容三）](#5-群聚能力表征与分布式估计研究内容三)
6. [批量实验与论文结果](#6-批量实验与论文结果)
7. [交互：键盘驾驶与 Python API](#7-交互键盘驾驶与-python-api)
8. [视角与界面](#8-视角与界面)
9. [工程结构](#9-工程结构)
10. [二次开发与本机说明](#10-二次开发与本机说明)

---

## 1. 快速开始

独立仿真窗口默认使用 **2560×1440（2K）**，HUD 随窗口缩放。屏幕可用空间不足时，UE 可能自动缩小窗口。编辑器内嵌预览的尺寸仍由编辑器决定。

**Windows（UE 5.7）** 编译 SwarmSimEditor 后双击 `run.bat`，或在 PowerShell 中运行 `.\run.bat -1080p` 切换到 1920×1080。脚本从注册表查找引擎，也可用环境变量 `UE_ROOT` 指定安装目录。

**macOS**

```bash
./build.sh          # 编译 C++ 模块；首次运行还会用 Python 生成材质与关卡
./run.command       # 默认 2560×1440，可写 ./run.command 1920 1080
./edit.command      # 在 UE 编辑器中打开工程
```

- 引擎路径默认是 `/Users/zinger/airsim/UE_5.6`，可用环境变量 `UE_ROOT` 修改。首次启动要编译着色器，需要几分钟，之后走缓存。
- 启动后先弹出**实验设置**面板：选择机队规模后点"开始实验"或按 Enter。游戏中按 `O` 或点右上角"实验设置"可随时重设。
- 一轮实验结束、全部无人机返回后会自动开始下一轮，适合无人值守展示；按 `8` 进入自动巡览。
- 自动截图：`./run.command -autoshot -autoshotquit` 依次拍下 8 个视角，保存在 `Saved/Shots/`，约 3 分钟后自动退出。
- 交互飞行：选中一架无人机后按 `M` 用键盘驾驶，或用 Python 通过 API 接管（第 7 节）。
- 批量实验：保持仿真运行，再执行 `Tools/est_experiments.py`（第 6 节）。

## 2. 场景与研究内容

| 研究内容 | 科学问题 | 平台中可观测、可记录的量 |
|---|---|---|
| 一、多模态有限合作机制 | 个体自主、信息不完备时，异构集群如何分组、选簇首、分配任务、组间调度 | 分组结果、簇首轮换、拍卖分配、组间迁移次数 |
| 二、群体行为-状态自适应演化 | 环境压力如何驱动合作 / 非合作策略演化，策略又如何反作用于集群行为 | 各子群合作率时间序列、搭便车与合作涌现事件 |
| 三、群聚能力表征与动态估计 | 如何从运动、空间、安全、拓扑、任务五个维度刻画群聚能力，并在不完备信息下分布式估计 | 五维 SCI 真值与各估计器输出、误差、每包字节、信息年龄 |
| 四、集成仿真与分析 | 方法的综合验证与可视化 | 三维视景、交互界面、交互飞行 API、批量实验脚本 |

| 建模要素 | 场景中的实现 |
|---|---|
| 实验场地 | 28 m × 28 m 室内飞行场：1 m 网格地坪、四周防护网、顶部桁架上的 32 台动捕相机、起降与充电区、通信基站（地面站）、网外操作台 |
| 异构个体 | 四类机型按比例分配：**感知机**（相机云台，按航带搜索任务点）、**执行机**（任务容量 2，飞抵任务点执行）、**中继机**（通信半径大，在地面站与任务区之间站位）、**辅助机**（进入干扰区附近恢复邻居链路） |
| 中等规模、松散结构 | 默认按规模分 min{4, round(N/4)} 个子群，可用 API 改为 1–8 个；松散楔形编队；通信拓扑随距离和干扰时变 |
| 环境扰动 | 移动的气流扰动区（涡旋、上升气流、湍流增强，耗电上升，可能导致执行器部分失效）、可设置的环境风、机间下洗 |
| 通信受限 | 通信干扰区、通信模块降级、按链路质量随机丢包，可选 Gilbert–Elliott 突发丢包 |
| 局部故障 | 执行器失效（电机最大推力降为 0.7 + 0.3ρ，时变偏置表现为偏航扰动力矩）、通信发射功率下降 |
| 时变任务 | 实验中新增任务点，经中继网络从地面站下发 |
| 不完备信息 | 每架无人机只知道自己探测到的和经网络传来的信息；任务点要多跳回传到地面站才算"上报"；非合作个体转发率减半 |

**核心挑战场景**：无人机只掌握局部任务信息，有损通信造成认知分歧；执行器、通信、气流与隐藏新任务可以同时突发。理论映射、观测量与复现实验见[不完备信息与分支故障场景](docs/scenario-challenges.md)。

**尺度换算**：仿真内部用"仿真米 / 仿真秒"计算，界面统一换算到实验室尺度：1 仿真米 = 2 mm，1 实验室秒 = 6 仿真秒（`SwarmTypes.h` 中的 `SwarmLab`）。巡航速度约 0.35 m/s，飞行高度约 0.4–1.4 m，一轮实验约 1.5–2 min；时间倍率 ×1 即实验室实时。UDP 输出和估计器日志仍用仿真单位。

## 3. 飞行器与空气动力学模型

每架无人机按真实的微型四旋翼建模（约 130 g，2S 300 mAh，2.4 英寸桨，X 型布局）。飞控算出电机指令，电机转速产生推力和力矩，刚体动力学积分得到运动。集群算法只给出参考轨迹，飞行器要靠飞控跟上它。物理计算在实验室 SI 单位下以 360 Hz 进行，代码在 `SwarmDynamics.h/.cpp`，风场和下洗在 `SwarmControl.cpp`。

| 动力学面板与受力矢量 | 下洗：上方飞行器的尾流作用在下方飞行器上 |
|---|---|
| ![动力学面板](docs/images/dynamics_panel.jpg) | ![下洗](docs/images/dynamics_downwash.jpg) |

**刚体**：世界系 ENU、机体系 FLU（与引擎坐标只差 y 轴取反，见 `SwarmQuad::ToPhys` / `FromPhys`）；姿态用四元数，半隐式欧拉积分：

- m·v̇ = R(q)·[0, 0, ΣTᵢ]ᵀ + F_drag − m·g·e_z
- J·ω̇ = τ_rotor + τ_dist − ω × (J·ω + h_r) − c_ω·ω，q̇ = ½ q ⊗ [0, ω]，h_r = Σ sᵢ J_r Ωᵢ e_z 为旋翼角动量
- 地面接触：起落架高 2 cm，推力不足以离地时由地面支撑，姿态被扶正、积分器清零。

**旋翼与电机**：Tᵢ = k_T Ωᵢ² · k_GE · k_DW，Qᵢ = k_Q Ωᵢ²；电机一阶惯性跟踪指令转速，最高转速随电池端电压和该电机效能 ηᵢ 下降；电机顺序同 PX4 Quad-X。

| 效应 | 模型 |
|---|---|
| 旋翼诱导阻力 | F_rd = −k_D · ΣΩᵢ · (I − z_b z_bᵀ) · v_air，只作用在桨盘平面内 |
| 机身寄生阻力 | F_pd = −½ ρ C_d A(α) ‖v_air‖ v_air，迎风面积随气流与桨盘法向的夹角插值 |
| 地面效应 | 多旋翼模型（Sanchez-Cuevas 等，2017），计入相邻旋翼、对角旋翼和机身的镜像涡贡献，T_IGE/T_OGE 限制在 1–1.6 |
| 下洗 | 圆射流扩散：w(Δz, Δr) = 2v_h (R₀/R_w)² exp(−(Δr/R_w)²)，R_w = R₀ + 0.12Δz；下方飞行器推力 k_DW = 1 − 0.35 w/v_h（下限 0.6） |
| 风场 | 全场环境风（API `set_wind`）；气流扰动区为 Rankine 涡旋（峰值 1.3 m/s，核心内最高 0.35 m/s 上升气流，6 s 渐入渐出）；湍流为一阶 Gauss–Markov 过程 |
| 电池 | 2S 锂电，V_oc = 6.8 + 1.0·SOC + 0.6·SOC⁴；按电功率放电并计内阻压降，端电压下降会限制最高转速 |

**飞控**（逐级串联）：

1. 位置 / 速度环：期望加速度 a = K_v(v_sp − v) + K_i∫(v_sp − v)，水平 K_v = 4、K_i = 1.5，竖直 K_v = 6、K_i = 4。
2. 推力矢量：F = m(a + g e_z)，最大倾角 35°。
3. 四元数姿态环：滚转、俯仰增益 9，偏航增益 3.5。
4. 角速度 PI 环，含陀螺补偿。
5. 控制分配：X 型分配矩阵解析求逆；电机饱和时按 PX4 方式逐级降级（先平移总推力，再缩减偏航力矩，最后才缩减滚转 / 俯仰力矩），故障飞行器仍能保持水平。
6. 集群自主飞行：位置反馈 + 速度前馈跟踪制导参考，参考位置最多领先实际位置 0.25 m，跟踪误差不会累积成编队漂移。
7. 姿态模式（`move_by_attitude`）：直接给定滚转、俯仰和偏航角速度，高度由 z 通道保持。

| 参数 | 数值 | 参数 | 数值 |
|---|---|---|---|
| 质量 | 118–142 g（随机型、载荷变化） | 轴距 | 63 mm |
| 桨半径 | 30 mm | 转动惯量 Jxx / Jyy / Jzz | 1.4 / 1.4 / 2.4 × 10⁻⁴ kg·m² |
| k_T | 4.73 × 10⁻⁸ N/(rad/s)² | k_Q | 2.77 × 10⁻¹⁰ N·m/(rad/s)² |
| 最高转速 | 4190 rad/s（约 40000 rpm） | 电机时间常数 | 20 ms |
| 电池 | 2S 300 mAh，内阻 0.12 Ω | 电调+电机效率 / 机载功耗 | 0.65 / 1.5 W（中继机 2.4 W） |

机型间有质量和功耗差异（感知机 135 g，执行机 118 g，每件载荷另加 18 g，中继机 142 g，辅助机 128 g）。另外按编号确定性地给质量、k_T、k_Q、k_D、电机时间常数和电池容量加几个百分点的制造偏差。

**验证**：`python3 Tools/physics_check.py`（需仿真已在运行）检查悬停、地面效应、抗风、姿态指令、下洗和集群跟踪。本机一次运行的结果：悬停推力 1.261 N 对重力 1.265 N，估算悬停续航约 4.6 min；1 m/s 迎面风下定点误差 1.5 cm；自主飞行的速度跟踪误差均值 2.8 cm/s。以 `-SwarmKinematic` 参数启动时，自主个体绕过物理层直接沿制导参考运动，可以用来对照物理模型对任务完成率的影响。

## 4. 集群算法（研究内容一、二）

算法在 `SwarmManager.cpp` 中，代码注释标注了对应的研究内容。

**研究内容一：多模态有限合作机制**
- **分组调配**：对先验信息点（真实任务点附近的点加上虚警点）做 k-means++ 聚类得到任务区，开场 20 s 会动画演示聚类迭代；执行机按各任务区的信息密度比例分配。
- **簇首选举**：加权评分 = 0.25×速度相似度 + 0.30×组内节点度 + 0.20×(1−平均距离/R) + 0.25×剩余电量，再加角色适配项。新候选需领先 30%，且距上次轮换超过 25 s 才替换；簇首失效或返航时立即重选。
- **组内任务分配**：簇首只能用自己掌握的（不完备）信息做序贯拍卖，效能 J = 2×优先级 − 0.6×路径代价 − 1.2×风险代价 + 0.3×电量；只有与簇首连通的执行机可以竞标。子群内没有其他可用执行机时，由执行机簇首自己接任务。外部算法可通过 UDP `assign` 接管分配。
- **组间动态迁移**：子群出现资源缺口时簇首招标，骨干网可达的簇首按冗余资源、载荷、电量和距离报价，最优报价中标；非合作个体不参与迁移。
- **预测式分布式控制**：按 2 仿真秒预测相对位置做椭球安全区避碰，加上邻居速度一致项、扰动区排斥与绕行、防护网内推和高度保持。

**研究内容二：群体行为-状态自适应演化**
- **有限状态机**：汇聚、编队、执行任务、孤立、避障、组间迁移、返航、着陆充电、应急降落。
- **空间公共品演化博弈**：每 3 s 在子群内进行一次，协同增益 r = 1.5 + 2.0×H + 0.6×[有待办任务]，H 为子群内受扰动个体比例；收益计入通信邻域中合作者的比例 Fc。策略按费米规则 P = 1/(1+exp((Πᵢ−Πⱼ)/K)) 更新，K = 0.8，突变概率 1.5%。
- **可观察到的现象**：环境平静时出现搭便车，合作率回落到约 60%；出现扰动或有待办任务时，合作率回升到接近 100%。策略会反作用于行为：非合作个体转发概率低、编队权重低、不参与迁移。

## 5. 群聚能力表征与分布式估计（研究内容三）

### 5.1 五维群聚能力指数

| 分量 | 定义 |
|---|---|
| 运动协同 Φ₁ | 速度极化度 ‖Σvᵢ‖ / Σ‖vᵢ‖ |
| 空间聚集 Φ₂ | 0.55·exp(−((d̄ − d*)/d*)²) + 0.45·exp(−max(0, R_g/R_ref − 1))，d̄ 为平均最近邻距离，R_g 为水平回转半径 |
| 碰撞安全 Φ₃ | clip((min dᵢ − d₀)/d₁) |
| 拓扑健康 Φ₄ | 0.55·最大连通分量占比 + 0.45·(1 − exp(−λ₂/λ₀))，λ₂ 为链路质量加权拉普拉斯矩阵的代数连通度 |
| 任务推进 Φ₅ | 已交付载荷 / 全部活跃任务点的需求（含未发现的） |

综合指数是加权几何均值 SCI = Π max(Φ_m, ε)^{w_m}，任何薄弱分项都会拉低总分；默认五项等权，权重可通过 UDP 实时调整。真值在 `SwarmMetrics.cpp` 中按全体在役个体计算。

### 5.2 界面内的估计

HUD 雷达图和 300 s 时间序列同时显示真值、估计均值、估计区间 [min, max] 和 RMSE，并标注事件时刻，可以直接观察扰动对估计误差的冲击和随后的收敛。界面使用的是内置的动态平均一致性估计：每架无人机用自身和一跳邻居的信息算本地观测 zᵢ，再迭代 xᵢ ← xᵢ + ε Σⱼ(xⱼ − xᵢ) + α(zᵢ − xᵢ)。

### 5.3 估计器组（`SwarmEstimator.cpp`）

研究用的估计器在 `FEstimatorBank` 中并行运行，每 0.5 仿真秒与真值同步更新一次。它们读取同一张通信图和同一组逐链路送达结果，所以误差差异只来自方法本身，可以逐回合配对比较。每个方法都按实际包格式核算每包字节。估计器是被动的，不影响集群行为。

| 方法族 | 名称（示例） | 思路 |
|---|---|---|
| 局部指标一致 | `Legacy` | 平台原有估计：对一跳局部指标做锚定一致 |
| 动态平均一致 / push-sum | `FODAC`、`PIDAC-*`、`PushSum` | 一阶 / 比例-积分动态平均一致、push-sum；与 AMDE 共用分解和其他层，只替换加性层 |
| AMDE（只交换汇总量） | `AMDE`、`AMDE-PI`、`AMDE-C-*`、消融变体 | 把指数改写为全局统计量的函数：running-sum push-sum 估计均值，源新鲜度 TTL 记录估计极值和名册，链路状态重建或幂迭代估计 λ₂；带保形区间 |
| 全状态泛洪 | `Flooding`、`Flood-k*-d*`、`Flood-B256/512-*` | 每轮广播整张状态表（每条 18 B），按时间戳合并；预算版按轮转发送子集 |
| 预测触发泛洪（PTF） | `PF`、`PF-k*-d*`、`PF-B256/512-*`、`PF-*-fifo-*`、`PFl-*` | 状态偏离接收方匀速预测时才发布新版本；中继按信息价值排序转发新版本；重连后补发全表。`fifo` 为先到先发消融，`PFl` 为只转发一次、不同步的精简版 |
| 簇记录泛洪 | `Cell`、`Cell-i2` 等 | 一跳簇头汇总成员后泛洪簇记录（探索性，效果不如 Flooding） |
| 集中式 | `Central` | 地面站用自身状态表计算指数后下发 |

后缀约定：`-k{K}` 为匀速外推时域（s），`-d{D}` 为记录保留超时（s），`-t{T}` 为拓扑重建使用的记录时域（s），`-B{B}` 为每包字节上限。

**两种目标**：网络分区后，任何估计器都无法知道不可达个体的当前状态（论文中的不可区分性命题）。因此日志同时记录两种误差：`mae` 对全局真值，`cmae` 对"可观测真值"，后者的运动、空间、安全只在本机所在连通分量内计算，拓扑和任务仍取全局值。

**信道模型**（通过 API 设置，所有方法使用公共随机数）：

| 模型 | API | 作用 |
|---|---|---|
| 送达倍率 | `set_comm_scale value` | 所有估计器数据包的送达概率乘以 β |
| 突发丢包 | `set_loss_model model=1 g2b b2g bad` | 每条有向链路一个 Gilbert–Elliott 两态链 |
| 包长相关丢包 | `set_size_loss ber` | 送达概率再乘 (1 − BER)^(8·包长) |
| 信道争用 | `set_mac rate mtu hdr` | 单一冲突域、时隙 ALOHA：按各方法自己的总空口时间算负载 G，每帧成功概率 e^(−G)，按 MTU 分片 |
| 通信半径 | `set_range_scale value` | UAV 间通信半径倍率，同时影响集群行为 |

## 6. 批量实验与论文结果

### 6.1 跑实验

先启动仿真（`./run.command 1280 720`），再用 `Tools/est_experiments.py`：

```bash
# 场景 × 规模 × 种子；--sched 让事件按仿真时钟注入，回合可完全复现
python3 -I Tools/est_experiments.py run --scenarios E1,E6 --n 12,24,48 --seeds 1-10 \
    --dur 600 --gzip --sched --out Saved/exp/myrun
# 信道条件
python3 -I Tools/est_experiments.py run ... --mac-rate 2e6 --mac-mtu 250   # 2 Mbit/s 争用
python3 -I Tools/est_experiments.py run ... --size-ber 5e-5                # 包长相关丢包
python3 -I Tools/est_experiments.py run ... --range-scale 1.4              # 通信半径倍率
# 汇总、保形校准、作图
python3 -I Tools/est_experiments.py report --dir Saved/exp/myrun
python3 -I Tools/est_experiments.py calibrate --dir Saved/exp/myrun --train 1-4 --cal 5-7 --test 8-10
python3 -I Tools/est_experiments.py plots --dir Saved/exp/myrun
```

| 场景 | 设置 |
|---|---|
| E1 | 标准任务：集结、分组、搜索、交付、充电 |
| E2 | 200 s 时在地面站与任务区之间出现干扰区；送达倍率 β ∈ {0.7, 0.5, 0.3, 0.2, 0.1} |
| E3 | 150 s 与 260 s 时两架随机个体执行器故障，可能应急降落 |
| E4 | 200 s 时一架在役个体通信半径降至 35% |
| E5 | 200 s 时任务区附近出现移动气流扰动区 |
| E6 | 200 s 时复合事件：簇首执行器退化、中继通信故障、干扰区、气流区、隐藏新任务 |
| E1g / E6g | E1 / E6 加 Gilbert–Elliott 突发丢包 |

每个回合输出 `<tag>_summary.csv.gz`（每轮每方法的分量误差、偏差、字节、连通分量数）、`_nodes` / `_mnodes`（逐机估计）、`_geo`（位置）、`_edges`（链路）、`_leak` 和 `_meta.json`。已完成的回合会自动跳过，中断后重跑同一条命令即可续跑。

**注意**：实验用 Python 须加 `-I`，以免被工作目录下同名模块覆盖；依赖 numpy、scipy、matplotlib。规模越大越慢：N=48 每回合约 2–4 分钟，N=96 约 15 分钟（时间倍率 32）。

### 6.2 分析与论文

| 内容 | 位置 |
|---|---|
| AMDE 论文（只交换汇总量，IEEE TCYB 稿） | `docs/paper/main.tex`、`supp.tex`、`sec_analysis.tex`、`supp_proofs.tex`、`tables/` |
| PTF 论文（预测触发泛洪，撰写中） | `docs/paper_pf/main.tex`、`supp.tex` |
| 各轮结果归档与说明 | `docs/results/v2`–`v6`（每个目录的 README 说明数据、分析命令和主要结论） |
| 估计器设计与方法说明 | `docs/distributed-estimation-design.md`、`docs/paper-methods.md` |
| 冻结设计检验（选参种子 1–10，检验种子 21–40，配对 Wilcoxon + Holm、TOST） | `Tools/est_review9.py`（AMDE）、`Tools/est_review10.py`（PTF vs Flooding） |
| 论文表格与插图（Nature 风格） | `Tools/est_paper_tables*.py`、`Tools/est_paper_tables_pf.py`、`Tools/est_paper_figs.py` |

论文编译：在论文目录下按 main、supp、main、supp 的顺序运行 `tectonic --keep-logs --keep-intermediates <文件>.tex`，以解析两份文档之间的交叉引用。

## 7. 交互：键盘驾驶与 Python API

每架无人机都可以单独处于三种控制方式之一：

| 控制方式 | 进入方式 | 行为 |
|---|---|---|
| 集群自主 | 默认 | 由第 4 节的算法决策 |
| 手动驾驶 | 选中后按 `M`，再按 `M` 交还 | 键盘控制的四旋翼 |
| API 控制 | Python 发出飞行指令，或调用 `enable_api_control` | 按外部指令飞行 |

被外部控制的无人机会退出簇首选举、任务拍卖和组间迁移，但仍参与通信拓扑、信息转发和群聚能力的真值与估计，因此可以直接观察人为干预的影响，例如把中继机拉走后 λ₂ 的变化。外部控制的执行机飞到未完成任务点正上方、降到离地 0.5 m 以下时自动执行任务（消耗 1 点容量）；电量低于 3% 时自动就地降落。实验室尺度下的限值为水平 1.5 m/s、升降 0.8 m/s、偏航 120°/s。

| 实验设置 | API 控制（其余个体继续自主协同） | 键盘驾驶（底部驾驶条） |
|---|---|---|
| ![实验设置面板](docs/images/setup.jpg) | ![API 控制的执行机悬停在已完成任务点上方](docs/images/api_control.jpg) | ![手动驾驶与任务点距离提示](docs/images/manual_pilot.jpg) |

**键盘驾驶**：`M` 接管 / 交还；`W`/`S`、`A`/`D` 在机体坐标系中前后、左右平移（Shift 加速）；`E`/`Q` 上升 / 下降（着陆时按住 `E` 起飞）；`←`/`→` 偏航；`Backspace` 收回选中无人机的 API 控制。驾驶条显示高度、速度、航向、电量和最近待执行任务点的距离。

**Python API（类 AirSim）**：TCP `127.0.0.1:9872`，每行一个 JSON 请求和应答；以 `-SwarmApiAny` 启动时监听所有网卡。客户端 `Tools/swarm_api.py` 只依赖标准库。坐标为实验室坐标：原点在场地中心，x/y 水平、z 为离地高度，单位米；yaw 单位为度，0° 指向 +x。

```python
from swarm_api import SwarmClient

c = SwarmClient()                      # 默认 127.0.0.1:9872
c.set_drone_count(8)                   # 机队规模，立即重新开始
d = 2                                  # 无人机编号（也可写名字 "U03"）
c.enable_api_control(d)                # 接管；其余无人机继续自主协同
c.takeoff(d, altitude=1.2).join()      # .join() 阻塞直到到达
c.move_to_position(d, 2.0, -1.0, 1.5, speed=1.0, yaw=90).join()
c.move_by_velocity(d, 0.5, 0, 0, duration=2).join()
print(c.get_state(d))                  # 位置 / 速度 / 偏航 / 电量 / 控制方式 / 合作策略 / 动力学…
c.set_wind(0.8, 0, 0)                  # 0.8 m/s 环境风
print(c.get_metrics()["truth"])        # 五维 SCI 真值
c.land(d).join()
c.enable_api_control(d, False)         # 交还集群自主控制
```

| 类别 | 方法 |
|---|---|
| 信息与重置 | `ping`、`get_info`、`set_drone_count` / `reset`（`n`、`seed`）、`set_groups` |
| 个体状态 | `list_drones` / `get_all_states`、`get_state`（含 `dynamics`：姿态、电机转速与推力、风、阻力、地面效应、下洗、电池电压 / 电流 / 功率等） |
| 飞行控制 | `enable_api_control` / `set_control`（`auto` / `api` / `manual`）、`takeoff`、`land`、`hover`、`move_to_position`、`move_by_velocity`、`rotate_to_yaw`、`move_by_attitude` |
| 环境与事件 | `set_wind`、`inject_event`（`airflow` / `interference` / `actuator_fault` / `comm_fault` / `new_task` / `random` / `compound_fault`）、`schedule_event`（按仿真时刻注入）、`fired_events` |
| 指标与任务 | `get_metrics`（SCI 真值、界面估计、RMSE、λ₂）、`get_tasks` |
| 估计器组 | `get_estimates`（真值，以及各方法逐分量的误差、偏差、区间覆盖率与宽度）、`est_log`（`dir`、`tag`，写 CSV 日志；`stop`）、`set_calibration`（保形区间参数） |
| 信道 | `set_comm_scale`、`set_loss_model`、`set_size_loss`、`set_mac`、`set_range_scale` |
| 仿真与视角 | `set_time_scale`、`pause`、`set_camera`、`select`、`save_screenshot` |

请求格式：`{"id": 1, "method": "move_to_position", "params": {"drone": 0, "x": 1, "y": 2, "z": 1.5}}`；应答为 `{"id": 1, "result": ...}`，失败时为 `{"id": 1, "error": "..."}`。其他语言（C++、MATLAB、ROS 节点）用普通 TCP 套接字即可接入。

```bash
python3 Tools/api_demo.py --drones 6    # 接管一架执行机：起飞、绕场、执行任务点、返回降落
python3 Tools/api_selftest.py           # 逐项验证接口与飞行行为
```

**UDP 接口**：状态以 10 Hz 发到 `127.0.0.1:9870`，指令在 `9871` 端口接收（`Tools/swarm_client.py`）：

```bash
python3 Tools/swarm_client.py monitor                     # 实时打印五维 SCI（真值 / 估计）
python3 Tools/swarm_client.py record run1.csv             # 记录真值、估计、λ2、合作率、RMSE
python3 Tools/swarm_client.py event storm                 # storm / interference / actuator_fault / comm_fault / new_site / random
python3 Tools/swarm_client.py weights 0.2 0.2 0.2 0.2 0.2 # 运动 / 空间 / 安全 / 拓扑 / 任务权重
python3 Tools/swarm_client.py assign 20 3                 # 外部策略指派
```

## 8. 视角与界面

启动时先显示浅色封面，介绍项目的四项核心内容：按 `Enter`、空格或点击进入实验设置，按 `Esc` 直接进入仿真。外部程序一旦调用控制类 API，封面自动收起；加启动参数 `-nocover` 可跳过封面。

| 键 | 视角 | 说明 |
|---|---|---|
| 1 | 全局环绕 | 围绕集群质心；无操作 6 s 后自动缓慢旋转 |
| 2 | 自由漫游 | WASD 移动，Q/E 升降，Shift 加速，右键拖动转向 |
| 3 | 跟随 | 追随选中的无人机，镜头随机体滚转倾斜 |
| 4 | 机载相机 | 选中无人机的第一人称画面，右键转动云台，滚轮变焦 |
| 5 | 子群侧视 | 从侧面拍摄整个子群，G 键切换子群 |
| 6 | 全局俯视 | 高空俯视，WASD 平移，滚轮调整高度 |
| 7 | 地面观察 | 从任务点附近的地面仰视集群 |
| 8 | 自动巡览 | 自动运镜，出现事件时自动切到现场并配字幕 |

| 全局环绕 | 跟随视角 | 子群侧视 |
|---|---|---|
| ![全局环绕](docs/images/orbit.jpg) | ![跟随视角：感知机与相机视场](docs/images/chase.jpg) | ![子群侧视：簇首标识与编队](docs/images/groupside.jpg) |

- 三维叠加层：通信拓扑（每节点质量最高的 3 条链路，`L`/`J`）、渐隐航迹（`T`）、相机视场（`F`）、任务点状态（橙 = 已发现未回传，紫 = 已上报待执行，绿 = 已完成）、执行航线与迁移连线、气流流线与干扰波纹。
- 右侧显示群聚能力动态评估和空间分布小地图。顶部对照 SCI 综合真值、分布式估计与均方根误差，下方展示五维雷达图和变化趋势。
- 左侧显示集群协作与最近三类关键事件，每类只显示最新一条。所有事件仍写入 UE 运行日志。
- `P` 开关选中无人机的机载相机画中画，`0` 开关受力矢量（推力、风、阻力、下洗连线）。
- `U` 在"全局真值"与"集群视角"之间切换，直观对比信息不完备的程度。
- 事件注入：`Z` 气流扰动、`X` 通信干扰、`C` 执行器故障、`V` 通信故障、`B` 隐藏新任务、`N` 随机事件、`Shift+N` 复合突发故障。
- 其他：`Y` 照明预设、`I` 画质档位、`F1` 隐藏界面、`H` 帮助；空格暂停，↑/↓ 调整时间倍率，`R` 重置。

## 9. 工程结构

```
SwarmSim/
├── SwarmSim.uproject           UE 5.6 工程
├── build.sh / run.command / edit.command
├── Config/                     渲染（Lumen/VSM/TSR）、输入、默认关卡与 GameMode
├── Scripts/setup_assets.py     生成材质与空关卡
├── Source/SwarmSim/
│   ├── SwarmTypes.h            个体、状态、事件等数据结构，实验室尺度换算
│   ├── SwarmManager.*          仿真核心（研究内容一、二）、机队规模
│   ├── SwarmDynamics.*         四旋翼刚体动力学、旋翼与空气动力、电池、级联飞控
│   ├── SwarmControl.cpp        风场、下洗、物理步调度、API / 手动驾驶指令
│   ├── SwarmMetrics.cpp        SCI 真值与界面内的一致性估计
│   ├── SwarmEstimator.*        估计器组：AMDE、一致性基线、Flooding、PTF、Cell、Central，信道与字节模型，CSV 日志
│   ├── SwarmApi.cpp            TCP JSON 接口（端口 9872）
│   ├── SwarmManagerViz.cpp     三维叠加绘制与 UDP 接口
│   ├── SwarmHUD.*              浅色界面：实验设置、驾驶条、合作演化、雷达图与时间序列、日志、小地图
│   ├── SwarmCameraPawn.*       8 种视角、平滑过渡、自动巡览、画中画
│   ├── SwarmTerrain.* / SwarmUAV.* / SwarmEnvironment.* / SwarmGameMode.*
├── Tools/
│   ├── swarm_api.py            交互飞行 Python 客户端；api_demo.py、api_selftest.py、physics_check.py
│   ├── swarm_client.py         UDP 算法接入与数据记录
│   ├── est_experiments.py      批量实验：run / report / calibrate / plots
│   ├── est_review*.py          各轮审稿实验分析（冻结设计检验、分解、敏感性）
│   └── est_paper_tables*.py / est_paper_figs*.py   论文表格与插图
├── docs/
│   ├── paper/                  AMDE 论文与补充材料
│   ├── paper_pf/               PTF 论文（撰写中）
│   ├── results/                各轮实验结果归档（v2–v6）
│   ├── images/ / video/        README 截图与演示视频
│   └── *.md                    场景、估计器设计与方法说明
└── Saved/exp/                  实验原始数据与运行脚本（不纳入版本库）
```

## 10. 二次开发与本机说明

- **替换集群算法**：分配、迁移、博弈、一致性估计都是 `ASwarmManager` 中的独立函数（`AllocateTasks`、`AuctionMigration`、`EvolutionGame`、`Consensus`），可以直接改写，也可以通过 UDP 由外部程序接管。
- **新增估计器**：继承 `FSwarmEstimator`，实现 `Reset` 和 `Round`（读取 `FEstContext` 中的通信图、本轮送达结果和本地原语，写 `Out[i].Est` 与 `Out[i].Bytes`），在 `FEstimatorBank` 构造函数里注册即可。新方法自动获得配对的真值误差、信道模型和字节核算；需要逐机日志时，把名字加进 `WriteLog` 的 `Logged` 列表。
- **规模与参数**：机队规模上限为 128（估计器的成员位图按 128 位实现）。角色比例由 `ASwarmManager::ComputeComposition` 决定；通信半径、簇首选举权重、费米温度等参数写在对应函数里。
- **模型显示放大**：无人机模型的显示尺寸由 `ASwarmUAV::Init` 的 `InVisualScale` 控制（默认 35），不影响动力学和通信计算。
- **本机兼容**：本机 Xcode 为 27.2，已将 `UE_5.6/Engine/Config/Apple/Apple_SDK.json` 中的 `MaxVersion` 放宽到 `27.99.0`，原文件备份在 `airsim/downloads/Apple_SDK.original.json`。这只是本机的兼容配置，并不代表 Epic 官方支持该版本 Xcode。
