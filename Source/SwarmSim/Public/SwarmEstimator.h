// 研究内容三：不完备信息下群聚能力分布式动态估计 —— AMDE 与对比方法（见 docs/distributed-estimation-design.md）
// 所有方法在同一条仿真轨迹、同一组丢包实现上并行运行，只读取仿真状态，不影响集群行为，因此可做成对比较。
#pragma once

#include "CoreMinimal.h"
#include "SwarmTypes.h"

class ASwarmManager;
class IFileHandle;

/** 估计器每机输出：点估计、区间与误差特征 */
struct FEstNodeOut
{
	bool bValid = false;
	float Est[6] = { 0, 0, 0, 0, 0, 0 };
	float Lo[6] = { 0, 0, 0, 0, 0, 0 };
	float Hi[6] = { 0, 0, 0, 0, 0, 0 };
	float Feat[6] = { 0, 0, 0, 0, 0, 0 };
	float Dbg[4] = { 0, 0, 0, 0 }; // 调试：λ2 估计、UAV 分量规模、名册在役数、巨分量占比估计
	float Bytes = 0;               // 本轮该机广播的估计载荷字节数（按字段量化规则计算，见 docs/results/review_experiments.md）
	float Aux = -1;                // 诊断：统计量层方法的最小间距记录年龄（s；无记录为 -1）
};

/** 每轮按方法汇总（参与统计的个体：在役且非汇聚状态，与真值口径一致） */
struct FEstSummary
{
	int32 N = 0;
	float Mae[6] = {}, Bias[6] = {}, MaxE[6] = {}, Cover[6] = {}, Width[6] = {};
	float CMae[6] = {}; // 相对“所在连通分量”的可观测真值（运动 / 空间 / 安全按分量内个体计算，拓扑与任务同全局真值）
	float Bytes = 0, MaxBytes = 0; // 在役无人机每轮广播载荷的平均 / 最大字节数
};

/** 本地原语：可加通道的原始量 */
struct FEstPrim
{
	double V[3] = { 0, 0, 0 };
	double S = 0;
	double P[2] = { 0, 0 };
	double R = 0;
	double D = 0;
	double Kappa = 1; // 本机使用的容差类补全的平均可补全度（无补全为 1）
};

/** 邻居表记录：i 最近一次收到 j 的广播时 j 的状态 */
struct FEstRecord
{
	double T = -1e18;
	FVector P = FVector::ZeroVector;
	FVector V = FVector::ZeroVector;
	double D = 0;
	int32 Group = -1;
	uint8 State = 0;
	bool bCounted = false;
	bool bRelay = false;
	bool Known() const { return T > -1e17; }
};

/** 每轮共享视图：通信图、本轮送达结果、本地原语、任务层 */
struct FEstContext
{
	double T = 0;
	double Tc = 0.5;
	int32 N = 0;                          // 无人机数；节点 N 为地面站
	TArray<uint8> Active, Counted, Landed;
	TArray<int32> Group;                  // 各机当前所属子群（本机已知；分层 push-sum 的分层键）
	TArray<FVector> Pos;                  // 真实位置（只用于本机自身与机载相对感知）
	TArray<TArray<int32>> Nb;             // N+1 个节点（含地面站）的邻居
	TArray<TArray<float>> Qw;
	TArray<TArray<uint8>> Got;            // Got[i][k]：Nb[i][k] 本轮的广播是否送达 i
	TArray<uint8> Relay;
	TArray<FEstPrim> UPlain, UImp;        // 只用新鲜信息 / 信息年龄外推 + 容差类补全
	TArray<FCohesion> LegacyObs;          // 现有估计器的指标层局部观测
	TArray<uint8> Event;                  // 本机本轮检测到突发事件
	TArray<double> TaskEst;               // 每个节点的任务推进估计（N+1，统计量层方法共用）
	TArray<int32> CueCount; TArray<double> CueT; // 任务线索数（地面站发布，经网络传播；位置与需求未知）
	TArray<FEstRecord> Table;             // N*N 邻居表（i*N+j）
	TArray<double> L2Link, L2LinkNoTtl;   // 链路状态层：各机由重建拓扑计算的 λ2（记录时效 10 s / 不过期）
	TArray<int32> TaskBytes;              // N+1：任务层载荷字节（已知任务点 × 3 + 线索数 4）
	TArray<int32> RowBytes;               // N+1：共享链路状态层中该节点已知的全部邻接行字节数
	int32 Diam = 0, NComp = 0;            // 在役 UAV 通信图：最大连通分量的跳数直径、连通分量个数
	bool bSizeLoss = false;               // 包长相关丢包：各方法按自身包长另行抽样送达（Got 为该方法的送达结果；链路状态层改用各方法自有的）
	double RangeScale = 1.0;              // 通信半径倍率（与 ASwarmManager::CommRangeScale 一致，泛洪基线重建通信图时使用）
	FCohesion Truth;
	float Weights[5] = { 0.2f, 0.2f, 0.2f, 0.2f, 0.2f };
	FVector BaseMast = FVector::ZeroVector;
	const FEstRecord& Rec(int32 i, int32 j) const { return Table[i * N + j]; }
};

/** 链路状态行：某架无人机的 UAV 间邻接表与链路质量（不可变，按指针共享） */
struct FLinkRow
{
	double T = -1e18;
	TArray<int32> Nbr;
	TArray<float> W;
};

struct FLinkState;

/** 保形校准参数：log σ_m = θ_m0 + Σ_k θ_mk f_k，区间半宽 = q_m σ_m */
struct FEstCalib
{
	float Theta[6][7];
	float Q[6];
	FEstCalib();
};

class FSwarmEstimator
{
public:
	virtual ~FSwarmEstimator() {}
	FString Name;
	TArray<FEstNodeOut> Out; // 每架无人机
	double ChannelLoad = 0;  // 信道争用模型下该方法的归一化负载 G（诊断用）
	TArray<FString> Extra;   // 附加日志行（泄露攻击评估），由估计器组写出后清空
	virtual void Reset(int32 N, uint32 Seed) = 0;
	virtual void Round(const FEstContext& C) = 0;
	virtual bool HasIntervals() const { return false; }
};

/** 估计器组 */
class SWARMSIM_API FEstimatorBank
{
public:
	FEstimatorBank();
	~FEstimatorBank();
	void Reset(int32 N, uint32 Seed);
	void Round(const ASwarmManager& M);
	int32 Find(const FString& Name) const;
	bool StartLog(const FString& Dir, const FString& Tag);
	void StopLog();
	bool IsLogging() const { return SumFile != nullptr; }

	TArray<TSharedPtr<FSwarmEstimator>> Methods;
	TArray<FEstSummary> Summary;
	FCohesion Truth;
	double T = 0;
	float CommScale = 1.f;   // 估计器数据包送达概率整体缩放（场景 E2）
	int32 LossModel = 0;     // 0：逐链路独立 Bernoulli；1：Gilbert–Elliott 突发丢包（每条有向链路一个两状态马尔可夫链）
	float GeG2B = 0.02f, GeB2G = 0.1f, GeBad = 0.1f; // 每轮 好→坏 / 坏→好 转移概率；坏状态送达概率倍率
	float SizeBer = 0.f;     // >0：包长相关丢包，送达概率再乘 (1−BER)^(8·发送方上一轮包长字节)；各方法分别抽样（公共随机数）
	float MacRate = 0.f;     // >0：信道争用模型的物理层速率（bit/s）；单一冲突域、时隙 ALOHA、按 MTU 分片
	int32 MacMtu = 250, MacHdr = 30; // 每帧最大载荷与每帧开销（字节）
	int32 Rounds = 0;
	FEstCalib Calib;
	FString LogDir;

private:
	FRandomStream Rng, SizeRng;
	FEstContext C;
	TArray<uint8> PrevFault;
	TArray<TArray<int32>> PrevNb;
	TArray<double> PrevD;
	TSharedPtr<FLinkState> Link;             // 共享链路状态层（不限字节）
	TMap<int64, uint8> GeState;              // Gilbert–Elliott：有向链路 (i,j) 是否处于坏状态
	IFileHandle* SumFile = nullptr;
	IFileHandle* NodeFile = nullptr;
	IFileHandle* LeakFile = nullptr;         // 第四轮：加性层泄露攻击结果
	IFileHandle* MNodeFile = nullptr;        // 多方法逐机估计（决策层指标、ε 敏感性）
	IFileHandle* GeoFile = nullptr;          // 每 4 轮：在役 UAV 位置
	IFileHandle* EdgeFile = nullptr;         // 每 4 轮：UAV 间链路及质量（重建攻击分析）
	double LastEventTime = -1e9;
	void BuildContext(const ASwarmManager& M);
	void Summarize();
	void WriteLog();
};
