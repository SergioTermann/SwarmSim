// 空中无人集群有限合作演化及群聚能力动态估计 —— 仿真实验平台（室内飞行实验室场景）
// 公共类型定义。仿真内部统一使用米（m）、秒（s）、弧度（rad），渲染时 ×100 转为 UE 厘米。
#pragma once

#include "CoreMinimal.h"
#include "SwarmDynamics.h"

class ASwarmUAV;

/** 异构无人机类型：感知 / 执行 / 中继 / 辅助（通信增强） */
enum class EUavRole : uint8 { Survey, Delivery, Relay, Support, Count };

/** 离散状态（基于有限状态机的群体状态演化） */
enum class EUavState : uint8
{
	Assemble,      // 汇聚
	Formation,     // 编队
	Tasking,       // 执行任务（区域搜索 / 任务执行 / 中继站位）
	Isolated,      // 孤立（失去通信邻居）
	Avoiding,      // 避障（气流扰动/禁飞）
	Migrating,     // 组间迁移
	Returning,     // 返航
	Landed,        // 着陆充电
	ForcedLanding, // 应急降落
	External,      // 外部控制（API / 手动驾驶）
	Count
};

/** 控制来源：集群自主算法 / 外部 API / 键盘手动驾驶 */
enum class EControl : uint8 { Auto, Api, Manual };

/** 演化博弈策略：合作 / 非合作 */
enum class EStrategy : uint8 { Cooperate, Defect };

enum class ETaskType : uint8 { None, Search, Deliver, RelayHold, Escort };

enum class EHazardType : uint8 { Storm, Interference };

enum class ECamMode : uint8
{
	Orbit,       // 1 全局环绕
	Free,        // 2 自由漫游
	Chase,       // 3 跟随
	Pod,         // 4 机载相机
	GroupSide,   // 5 子群侧视
	TopDown,     // 6 全局俯视
	Ground,      // 7 地面观察
	Cinematic,   // 8 自动巡览
	Count
};

enum class ESwarmEventKind : uint8 { Info, Hazard, Fault, Task, Org, Game, Success };

struct FSwarmEventLog
{
	float Time = 0.f;
	ESwarmEventKind Kind = ESwarmEventKind::Info;
	FString Text;
	FVector Location = FVector::ZeroVector; // 米
	bool bHasLocation = false;
};

/** 五维 SCI（运动/空间/安全/拓扑/任务）+ 加权几何综合指数 */
struct FCohesion
{
	float V[6] = { 0, 0, 0, 0, 0, 0 }; // 运动、空间、安全、拓扑、任务、SCI
	float& operator[](int32 i) { return V[i]; }
	float operator[](int32 i) const { return V[i]; }
};

/** Near-term outcomes under distinct disturbance-response branches. */
struct FScenarioForecast
{
	FString Name;
	float Probability = 0.f;
	float PredictedSci = 0.f;
	float PredictedTask = 0.f;
};

struct FUavSim
{
	int32 Id = 0;
	EUavRole Role = EUavRole::Survey;
	int32 Group = 0;
	bool bHead = false;
	EUavState State = EUavState::Assemble;
	EStrategy Strategy = EStrategy::Cooperate;

	// 连续状态
	FVector Pos = FVector::ZeroVector;   // m
	double Heading = 0;                   // rad（机头朝向）
	double Course = 0;                    // rad（水平运动方向；多旋翼可与机头不一致）
	double Speed = 30;                    // m/s
	double ClimbRate = 0;                 // m/s
	double TurnRate = 0;                  // rad/s
	double Battery = 1.0;                 // 0..1
	int32 Payload = 0;                    // 剩余任务容量
	double Health = 1.0;

	// 故障参数（执行器有效因子 rho 与时变偏置）
	bool bActuatorFault = false;
	bool bCommFault = false;
	double Rho = 1.0;
	double Bias = 0.0;

	// 任务
	ETaskType Task = ETaskType::None;
	int32 TaskIndex = -1;
	FVector TaskPos = FVector::ZeroVector;
	TArray<FVector> Waypoints;
	int32 WpIndex = 0;
	int32 MigrateTo = -1;
	int32 AssignedKits = 0;
	FString Name;
	FVector HoldPos = FVector::ZeroVector;
	int32 SlotIndex = 0;
	double LandedTimer = 0;
	double IsolatedTimer = 0;
	double DropCooldown = 0;

	// 通信与知识（不完备信息）
	TArray<int32> Neighbors;
	TArray<float> LinkQ;
	TArray<uint8> KnownSites;
	TArray<uint8> KnownHazards;
	bool bInInterference = false;
	bool bInStorm = false;

	// 演化博弈
	double Payoff = 0;

	// 行为指标观测
	double HeadingErr = 0;
	double SlotErr = 0;
	FVector DesiredDir = FVector::ForwardVector;

	// 分布式群聚能力估计：本地观测 z 与估计 x
	FCohesion Obs;
	FCohesion Est;

	bool bAvoiding = false;
	FVector PrevPos = FVector::ZeroVector;
	double PrevHeading = 0;
	FVector LastHeadPos = FVector::ZeroVector;
	int32 Component = -1;
	bool bLinkedToBase = false;

	// 可视化
	TArray<FVector> Trail;
	double TrailTimer = 0;
	ASwarmUAV* Actor = nullptr;

	// ---- 外部控制（四旋翼动力学，单位：仿真米 / 仿真秒） ----
	EControl Control = EControl::Auto;
	FVector QVel = FVector::ZeroVector;     // 当前速度
	bool bCmdPos = false;                   // 位置模式
	FVector CmdPos = FVector::ZeroVector;
	double CmdSpeed = 0;
	FVector CmdVel = FVector::ZeroVector;   // 速度模式（世界系）
	double CmdVelUntil = 0;
	double CmdYawRate = 0;                  // rad/s
	bool bCmdYaw = false; double CmdYaw = 0;
	bool bLandCmd = false;
	bool bArrived = true;
	FVector ManualIn = FVector::ZeroVector; // 手动驾驶输入（机体系，-1..1）
	double ManualYaw = 0;
	bool bCmdAtt = false;                   // 姿态模式（API move_by_attitude）
	double CmdRoll = 0, CmdPitch = 0, CmdAttZ = 0, CmdAttUntil = 0; // rad（API 约定）/ 实验室 m / 仿真 s

	// ---- 物理模型（实验室 SI 单位，ENU 右手系；见 SwarmDynamics.h） ----
	FQuadParams Phys;
	FQuadBody Body;
	FVector HoldP = FVector::ZeroVector;    // 悬停锚点（物理系）
	FVector RefPos = FVector::ZeroVector;  // 集群自主：制导层的持续参考位置（仿真米），飞控跟踪它
	bool bRefInit = false;
	bool bHoldXY = false, bHoldZ = false;
	double HoldYaw = 0;                     // 物理系偏航保持
	bool bHoldYaw = false;

	bool IsAirborne() const { return State != EUavState::Landed && State != EUavState::ForcedLanding; }
	bool IsActive() const { return IsAirborne() && Health > 0; }
	EUavState Shown() const { return (bAvoiding && (State == EUavState::Formation || State == EUavState::Tasking)) ? EUavState::Avoiding : State; }
};

struct FSite
{
	FVector Pos = FVector::ZeroVector;
	int32 Demand = 1;       // 需执行次数
	int32 Delivered = 0;
	int32 Inflight = 0;
	bool bActive = true;    // 时变任务：后续上报的任务点初始为 false
	bool bReported = false; // 是否已回传至地面站
	bool bAnyKnown = false;
	float DiscoverTime = -1;
	int32 AreaGroup = 0;
	bool Done() const { return Delivered >= Demand; }
};

struct FHazard
{
	EHazardType Type = EHazardType::Storm;
	FVector Pos = FVector::ZeroVector; // 中心（地面高度忽略）
	FVector Vel = FVector::ZeroVector;
	double Radius = 600;
	double Life = 120;
	double Age = 0;
	bool bAlive = true;
	class UStaticMeshComponent* Mesh = nullptr;
};

struct FGroup
{
	FLinearColor Color;
	double LastTenderLog = -1e9; // 招标无人响应日志限频
	FVector AreaCenter = FVector::ZeroVector;
	int32 Head = -1;
	int32 HeadChanges = 0;
	TArray<double> HeadChangeTimes;
	TArray<FVector> Lanes; // 搜索航带端点（成对）
	double CoopRate = 1;
	double LastTender = -100;
	double LastHeadChange = -100;
	int32 TendersIssued = 0;
	int32 TendersFilled = 0;
	double LoiterPhase = 0;
	bool bDeparted = false;
	bool bArrived = false;
	FVector Rally = FVector::ZeroVector;
	FString Name;
	bool bLowCoopWarned = false;
};

/** 一次任务执行过程（Pos 为地面任务点，StartZ 为执行机高度） */
struct FSupplyDrop
{
	FVector Pos;
	double StartZ = 0;
	FVector Vel;
	int32 Site = -1;
	bool bLanded = false;
	double Age = 0;
	class UStaticMeshComponent* Box = nullptr;
	class UStaticMeshComponent* Chute = nullptr;
};

/**
 * 实验室尺度换算：仿真在"仿真米 / 仿真秒"下进行，显示时换算到室内飞行实验室。
 * 1 仿真米 = 2 mm（14 km 区域 → 28 m 场地）；1 实验室秒 = 6 仿真秒。
 * 因此巡航 29 仿真米/秒 ≈ 0.35 m/s，飞行高度 200–700 仿真米 ≈ 0.4–1.4 m。
 */
namespace SwarmLab
{
	constexpr double LenScale = 1.0 / 500.0;
	constexpr double SimPerLab = 6.0;
	inline double Len(double SimM) { return SimM * LenScale; }
	inline double Speed(double SimMps) { return SimMps * LenScale * SimPerLab; }
	inline double Time(double SimS) { return SimS / SimPerLab; }
}

namespace SwarmText
{
	inline const TCHAR* RoleName(EUavRole R)
	{
		switch (R)
		{
		case EUavRole::Survey: return TEXT("感知");
		case EUavRole::Delivery: return TEXT("执行");
		case EUavRole::Relay: return TEXT("中继");
		case EUavRole::Support: return TEXT("辅助");
		default: return TEXT("?");
		}
	}
	inline const TCHAR* RolePrefix(EUavRole R)
	{
		switch (R)
		{
		case EUavRole::Survey: return TEXT("SV");
		case EUavRole::Delivery: return TEXT("DL");
		case EUavRole::Relay: return TEXT("RL");
		case EUavRole::Support: return TEXT("SP");
		default: return TEXT("??");
		}
	}
	inline const TCHAR* StateName(EUavState S)
	{
		switch (S)
		{
		case EUavState::Assemble: return TEXT("汇聚");
		case EUavState::Formation: return TEXT("编队");
		case EUavState::Tasking: return TEXT("执行任务");
		case EUavState::Isolated: return TEXT("孤立");
		case EUavState::Avoiding: return TEXT("避障");
		case EUavState::Migrating: return TEXT("组间迁移");
		case EUavState::Returning: return TEXT("返回");
		case EUavState::Landed: return TEXT("着陆充电");
		case EUavState::ForcedLanding: return TEXT("应急降落");
		case EUavState::External: return TEXT("外部控制");
		default: return TEXT("?");
		}
	}
	inline const TCHAR* CamName(ECamMode M)
	{
		switch (M)
		{
		case ECamMode::Orbit: return TEXT("全局环绕");
		case ECamMode::Free: return TEXT("自由漫游");
		case ECamMode::Chase: return TEXT("跟随视角");
		case ECamMode::Pod: return TEXT("机载相机");
		case ECamMode::GroupSide: return TEXT("子群侧视");
		case ECamMode::TopDown: return TEXT("全局俯视");
		case ECamMode::Ground: return TEXT("地面观察");
		case ECamMode::Cinematic: return TEXT("自动巡览");
		default: return TEXT("?");
		}
	}
	inline const TCHAR* MetricName(int32 i)
	{
		static const TCHAR* N[] = { TEXT("运动协同"), TEXT("空间聚集"), TEXT("碰撞安全"), TEXT("拓扑健康"), TEXT("任务推进"), TEXT("群聚综合指数") };
		return N[FMath::Clamp(i, 0, 4)];
	}
}
