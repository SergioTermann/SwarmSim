#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "SwarmTypes.h"
#include "SwarmEstimator.h"
#include "Components/LineBatchComponent.h"
#include "SwarmManager.generated.h"

class ULineBatchComponent;
class ASwarmTerrain;
class ASwarmUAV;
class FSocket;
class UMaterialInstanceDynamic;

struct FCommLink
{
	int32 A = -1;
	int32 B = -1; // -1 表示地面站
	float Q = 0;
};

/**
 * 仿真核心：
 *  研究内容1 多模态有限合作机制：K-means 分组调配、加权簇首选举、组内合作任务分配、组间市场竞拍迁移、预测式分布式控制
 *  研究内容2 群体行为-状态自适应演化：有限状态机 + 多元公共品演化博弈（费米规则 + 合作竞争机制）
 *  研究内容3 群聚能力表征与不完备信息下分布式动态估计：五维 SCI + 动态平均一致性估计（丢包）
 *  研究内容4 集成仿真：不确定随机事件注入、三维视景、UDP 接口
 */
UCLASS()
class SWARMSIM_API ASwarmManager : public AActor
{
	GENERATED_BODY()
public:
	ASwarmManager();
	virtual void BeginPlay() override;
	virtual void EndPlay(const EEndPlayReason::Type Reason) override;
	virtual void Tick(float DeltaSeconds) override;

	void SetTerrain(ASwarmTerrain* InTerrain) { Terrain = InTerrain; }
	void InitWorld();
	void ResetScenario();

	// ---- 交互 ----
	enum class EInject : uint8 { Storm, Interference, ActuatorFault, CommFault, NewSite, Random, CompoundFault };
	void InjectEvent(EInject Kind, const FVector* AtMeters = nullptr);
	// 确定性事件调度：在仿真时刻到达后的第一个物理步注入（与墙钟无关，可逐回合复现）
	TArray<TPair<double, EInject>> ScheduledEvents;
	int32 GroupOverride = 0; // >0：子群数覆盖（结构不同的任务模板）
	TArray<double> FiredEventTimes;
	void SelectNext(int32 Dir);
	void SelectGroupNext();
	void SelectUav(int32 Index);
	int32 PickUavAtScreen(const FVector2D& Screen, class APlayerController* PC) const;
	void SetTimeScale(float S, float MaxScale = 4.f) { TimeScale = FMath::Clamp(S, 0.0625f, MaxScale); } // API 批量实验可放宽上限

	// ---- 机队规模（界面 / API 设置，下一轮生效或立即重置） ----
	int32 FleetSize = 6;
	int32 NumGroups = 2, NumSurvey = 2, NumDelivery = 2, NumRelay = 1, NumSupport = 1;
	void SetFleetSize(int32 N, bool bResetNow);
	static constexpr int32 MinFleet = 2;
	static constexpr int32 MaxFleet = 128; // 估计器位图按 128 位实现
	static void ComputeComposition(int32 N, int32& Groups, int32& Survey, int32& Exec, int32& Relay, int32& Support);
	int32 PilotedUav() const { return Uavs.IndexOfByPredicate([](const FUavSim& U) { return U.Control == EControl::Manual; }); }

	// ---- 外部控制（API / 手动驾驶），单位为实验室米、米/秒、度 ----
	bool SetControl(int32 Id, EControl Mode);
	bool CmdTakeoff(int32 Id, double AltLab);
	bool CmdLand(int32 Id);
	bool CmdHover(int32 Id);
	bool CmdMoveTo(int32 Id, const FVector& PosLab, double SpeedLab, double YawDeg, bool bYaw);
	bool CmdVelocity(int32 Id, const FVector& VelLab, double Duration, double YawRateDeg);
	bool CmdYaw(int32 Id, double YawDeg);
	bool CmdAttitude(int32 Id, double RollDeg, double PitchDeg, double YawRateDeg, double ZLab, double Duration);
	FVector AmbientWindLab = FVector::ZeroVector; // 环境气流（实验室坐标 m/s，如风扇），API set_wind 设置
	FVector WindAt(const FVector& PhysPos, double& Sigma, double& Tau) const; // 物理系风场
	FVector ToLab(const FVector& SimM) const;   // 仿真米 → 实验室米（场地中心为原点，z 向上）
	FVector FromLab(const FVector& LabM) const;

	// ---- 数据（HUD / 相机读取） ----
	TArray<FUavSim> Uavs;
	TArray<FGroup> Groups;
	TArray<FSite> Sites;
	TArray<FHazard> Hazards;
	TArray<FVector> IntelPoints;
	TArray<TArray<FVector>> KMeansHistory;
	TArray<FCommLink> Links;
	TArray<FSupplyDrop> Drops;
	TArray<FSwarmEventLog> Events;

	FCohesion Truth, EstMean, EstMin, EstMax;
	TArray<FCohesion> TruthHist, EstHist, EstMinHist, EstMaxHist;
	TArray<float> CoopHist;
	float Weights[5] = { 0.20f, 0.20f, 0.20f, 0.20f, 0.20f };
	TArray<FScenarioForecast> ForecastBranches;
	/** 研究内容三：AMDE 与对比估计器（并行、只读） */
	FEstimatorBank EstBank;
	double CommRangeScale = 1.0; // 通信半径倍率（补充实验：固定规模改变图直径；经 API set_range_scale 设置）
	int32 PendingSeed = -1;   // API reset 指定的随机种子（下一次重置生效）
	int32 CurrentSeed = 0;
	float InformationCoverage = 0.f;
	float InformationDisagreement = 0.f;
	double Lambda2 = 0;
	int32 GiantSize = 0;
	int32 BaseLinked = 0;
	double EstRmse = 0;

	double SimTime = 0;
	float TimeScale = 1.f;
	bool bPaused = false;
	bool bMissionComplete = false;
	double CompleteTime = 0;
	bool bAutoLoop = true;
	int32 RunIndex = 0;
	int32 KitsDelivered = 0;
	int32 KitsDemand = 0;
	int32 SitesReported = 0;
	int32 Migrations = 0;
	int32 HeadChangesTotal = 0;

	int32 Selected = 0;
	int32 SelectedGroup = 0;

	bool bShowLinks = true;
	bool bShowTrails = false; // 默认关闭航迹，突出无人机本体（T 键开启）
	bool bShowLabels = true;
	bool bShowFootprints = true;
	bool bOmniscient = false;
	bool bShowPackets = true;
	bool bShowForces = true; // 选中无人机的受力矢量（推力 / 风 / 阻力 / 下洗）
	/** 自主个体参考位置最多领先实际位置的距离（仿真米；125 = 实验室 0.25 m） */
	static constexpr double RefLeash = 125.0;

	int32 PendingCamMode = -1; // UDP 指令请求的相机模式（1..8）
	FVector LastEventPos = FVector::ZeroVector; // m
	double LastEventTime = -100;
	FString LastEventText;

	FVector BasePosM() const;
	/** 每架无人机在起降区的固定停机位（充电垫） */
	FVector PadPos(int32 Id) const;
	FVector UavRenderPos(int32 i) const; // cm（插值后）
	double GroundZ(double X, double Y) const;
	FString UavName(int32 i) const;
	FString PhaseText() const;
	static FVector ToCm(const FVector& M) { return M * 100.0; }

private:
	UPROPERTY() ASwarmTerrain* Terrain = nullptr;
	UPROPERTY() ULineBatchComponent* Lines = nullptr;
	UPROPERTY() TArray<ASwarmUAV*> UavActors;
	UPROPERTY() TArray<UMaterialInstanceDynamic*> HazardMats;
	UPROPERTY() TArray<UStaticMeshComponent*> TempComponents;

	FRandomStream Rng;
	double Accum = 0;
	double Alpha = 1;
	static constexpr double Dt = 1.0 / 60.0;

	double TCommNext = 0, TGossipNext = 0, TElectNext = 0, TAllocNext = 0, TAuctionNext = 0, TGameNext = 0,
		TMetricNext = 0, TConsensusNext = 0, TLambdaNext = 0, THistNext = 0, TEventNext = 0, TSlotNext = 0, TForecastNext = 0;
	double LastLaunch = 0;
	TArray<uint8> BaseKnownSites;
	TArray<uint8> BaseKnownHazards;
	TArray<int32> BaseNeighbors;
	TArray<float> BaseLinkQ;

	// 模拟步
	void Step();
	void UpdateComm();
	void Gossip();
	void ElectHeads();
	void AllocateTasks();
	void AuctionMigration();
	void EvolutionGame();
	void UpdateSlots();
	void ComputeMetrics();
	void Consensus();
	void ComputeLambda2();
	void ScheduleEvents();
	void UpdateForecastBranches();
	void DecideState(FUavSim& U);
	void QuadStep(FUavSim& U);
	void FlyAuto(FUavSim& U, const FVector& P0);
	void PhysStep(FUavSim& U, FQuadSetpoint& S);
	void UpdateDownwash();
	double Gauss();
	void QuadExecute(FUavSim& U);
	void Guidance(FUavSim& U);
	void Detect(FUavSim& U);
	void UpdateDrops(double DtS);
	void UpdateHazards(double DtS);
	void CheckMissionEnd();

	// 辅助
	void Log(ESwarmEventKind Kind, const FString& Text, const FVector* Where = nullptr);
	bool LineOfSight(const FVector& A, const FVector& B) const;
	double LinkQuality(const FUavSim& A, const FUavSim& B) const;
	bool InHazard(const FVector& P, EHazardType Type, double Margin = 0) const;
	bool SupportNear(const FVector& P) const;
	double RoleAgl(EUavRole R) const;
	FVector SlotPos(const FUavSim& U) const;
	int32 AddHazard(EHazardType Type, const FVector& Pos, double Radius, double Life, const FVector& Vel);
	void SpawnDrop(FUavSim& U, int32 Site);
	void BuildLanes(FGroup& G, double Angle);
	void RunKMeans();
	void AssignGroups();
	void SetUavGroup(int32 Index, int32 Group);
	int32 CountRemaining(int32 Site) const;

	// 可视化
	void DrawOverlays();
	void Line(const FVector& A, const FVector& B, const FLinearColor& C, float Px, uint8 Depth = 0);
	void GroundCircle(const FVector& CenterM, double RadiusM, const FLinearColor& C, float Px, int32 Seg = 64, double Lift = 8, bool bDashed = false);
	void AirCircle(const FVector& CenterCm, double RadiusCm, const FLinearColor& C, float Px, int32 Seg = 32, uint8 Depth = 0);
	TArray<FBatchedLine> Batch;
	FVector CamLoc = FVector::ZeroVector;
	double PxScale = 0.001;

	// UDP
	FSocket* TxSocket = nullptr;
	FSocket* RxSocket = nullptr;
	double UdpTimer = 0;
	void InitUdp();
	void PumpUdp(float RealDt);
	void HandleCommand(const FString& Json);

	// TCP JSON-lines API（端口 9872，类 AirSim 的外部交互飞行接口）
public:
	static constexpr int32 ApiPort = 9872;
	int32 ApiClientCount() const { return ApiClients.Num(); }
	double ApiLastCall = -100; // 实际时间（秒），HUD 显示 API 活动
	int32 ApiCalls = 0; // 控制类 API 调用次数
private:
	struct FApiClient { FSocket* Sock = nullptr; TArray<uint8> In; TArray<uint8> Out; };
	FSocket* ApiListener = nullptr;
	TArray<FApiClient> ApiClients;
	void InitApi();
	void PumpApi();
	void CloseApi();
	FString HandleApi(const FString& Line);
};
