#include "SwarmManager.h"
#include "SwarmTerrain.h"
#include "SwarmUAV.h"
#include "SwarmAssets.h"
#include "Components/LineBatchComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "Sockets.h"
#include "SocketSubsystem.h"

namespace
{
	constexpr int32 MaxGroups = 4;
	const FLinearColor GroupColors[MaxGroups] = {
		FLinearColor(0.12f, 0.47f, 0.71f), FLinearColor(1.00f, 0.50f, 0.05f),
		FLinearColor(0.17f, 0.63f, 0.17f), FLinearColor(0.58f, 0.40f, 0.74f) }; // 论文常用配色（蓝 / 橙 / 绿 / 紫）
	const TCHAR* GroupNames[MaxGroups] = { TEXT("子群 1"), TEXT("子群 2"), TEXT("子群 3"), TEXT("子群 4") };

	double WrapPi(double A)
	{
		while (A > PI) A -= 2 * PI;
		while (A < -PI) A += 2 * PI;
		return A;
	}
	double Dist2D(const FVector& A, const FVector& B) { return FVector::Dist2D(A, B); }
	FVector Flat(const FVector& V) { return FVector(V.X, V.Y, 0); }
	FVector Vel(const FUavSim& U) { return U.Control != EControl::Auto ? U.QVel : FVector(FMath::Cos(U.Course) * U.Speed, FMath::Sin(U.Course) * U.Speed, U.ClimbRate); }
}

ASwarmManager::ASwarmManager()
{
	PrimaryActorTick.bCanEverTick = true;
	PrimaryActorTick.TickGroup = TG_PrePhysics;
	RootComponent = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
	Lines = CreateDefaultSubobject<ULineBatchComponent>(TEXT("Lines"));
	Lines->SetupAttachment(RootComponent);
	Lines->bCalculateAccurateBounds = false;
}

void ASwarmManager::BeginPlay()
{
	Super::BeginPlay();
	InitUdp();
	InitApi();
}

void ASwarmManager::EndPlay(const EEndPlayReason::Type Reason)
{
	if (TxSocket) { TxSocket->Close(); ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM)->DestroySocket(TxSocket); TxSocket = nullptr; }
	if (RxSocket) { RxSocket->Close(); ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM)->DestroySocket(RxSocket); RxSocket = nullptr; }
	CloseApi();
	Super::EndPlay(Reason);
}

double ASwarmManager::GroundZ(double X, double Y) const { return FMath::Max(ASwarmTerrain::HeightAt(X, Y), ASwarmTerrain::WaterLevel); }

void ASwarmManager::ComputeComposition(int32 N, int32& G, int32& Su, int32& De, int32& Re, int32& Sp)
{
	G = FMath::Clamp(FMath::RoundToInt(N / 4.0), 1, 4);
	Su = FMath::Max(G, FMath::RoundToInt(N * 14 / 48.0));
	De = FMath::Max(G, FMath::RoundToInt(N * 18 / 48.0));
	Re = FMath::RoundToInt(N * 8 / 48.0);
	while (Su + De + Re > N && Re > 0) Re--;
	while (Su + De > N && De > 1) De--;
	while (Su + De > N && Su > 1) Su--;
	Sp = FMath::Max(0, N - Su - De - Re);
}

FVector ASwarmManager::BasePosM() const
{
	const FVector2D B = ASwarmTerrain::BasePos();
	return FVector(B.X, B.Y, ASwarmTerrain::HeightAt(B.X, B.Y));
}

FVector ASwarmManager::PadPos(int32 Id) const
{
	// 起降区 8×8 充电垫（间距 160 仿真米 ≈ 0.32 m），避开地面站三脚架；每架无人机固定一个停机位
	static TArray<FVector2D> Pads;
	if (Pads.Num() == 0)
	{
		const FVector2D Mast(-90, 40);
		for (int32 j = 0; j < 8; ++j)
			for (int32 i = 0; i < 8; ++i)
			{
				const FVector2D P(-560 + i * 160, -560 + j * 160);
				if (FVector2D::Distance(P, Mast) > 170) Pads.Add(P);
			}
	}
	const FVector B = BasePosM();
	const FVector2D& P = Pads[FMath::Abs(Id) % Pads.Num()];
	return FVector(B.X + P.X, B.Y + P.Y, B.Z);
}

FString ASwarmManager::UavName(int32 i) const { return Uavs.IsValidIndex(i) ? Uavs[i].Name : FString(TEXT("-")); }

FVector ASwarmManager::UavRenderPos(int32 i) const
{
	if (!Uavs.IsValidIndex(i)) return FVector::ZeroVector;
	return FMath::Lerp(Uavs[i].PrevPos, Uavs[i].Pos, Alpha) * 100.0;
}

FString ASwarmManager::PhaseText() const
{
	if (bMissionComplete) return TEXT("本轮实验结束 · 结果");
	int32 Departed = 0, Arrived = 0;
	for (const FGroup& G : Groups) { Departed += G.bDeparted; Arrived += G.bArrived; }
	if (Departed < Groups.Num()) return TEXT("起飞汇聚 · 分组调配");
	if (Arrived < Groups.Num()) return TEXT("编队飞行 · 前往任务区");
	return TEXT("区域搜索 · 任务执行");
}

// ============================================================================
// 世界与场景初始化
// ============================================================================

void ASwarmManager::InitWorld()
{
	// 候选任务点位置固定（随机种子 2024），每轮实验随机激活并设定需求
	FRandomStream S(2024);
	const FVector2D B = ASwarmTerrain::BasePos();
	for (int32 Try = 0; Try < 20000 && Sites.Num() < 14; ++Try)
	{
		const double X = S.FRandRange(-3400, 4300), Y = S.FRandRange(-3400, 4300);
		if (FVector2D::Distance(FVector2D(X, Y), B) < 2900) continue;
		bool bOk = true;
		for (const FSite& O : Sites) if (FVector::Dist2D(O.Pos, FVector(X, Y, 0)) < 850) { bOk = false; break; }
		if (!bOk) continue;
		FSite Site;
		Site.Pos = FVector(X, Y, 0);
		Sites.Add(Site);
	}
	if (Terrain) Terrain->Build();
	ResetScenario();
}

void ASwarmManager::ResetScenario()
{
	++RunIndex;
	CurrentSeed = PendingSeed >= 0 ? PendingSeed : 1000 + RunIndex * 7919;
	PendingSeed = -1;
	Rng.Initialize(CurrentSeed);

	for (ASwarmUAV* A : UavActors) if (A) A->Destroy();
	UavActors.Reset();
	for (FHazard& H : Hazards) if (H.Mesh) H.Mesh->DestroyComponent();
	for (FSupplyDrop& D : Drops) { if (D.Box) D.Box->DestroyComponent(); if (D.Chute) D.Chute->DestroyComponent(); }
	for (UStaticMeshComponent* C : TempComponents) if (C) C->DestroyComponent();
	TempComponents.Reset();
	Hazards.Reset(); HazardMats.Reset(); Drops.Reset(); Events.Reset(); Links.Reset();
	TruthHist.Reset(); EstHist.Reset(); EstMinHist.Reset(); EstMaxHist.Reset(); CoopHist.Reset();
	Uavs.Reset(); Groups.Reset(); IntelPoints.Reset(); KMeansHistory.Reset();
	ScheduledEvents.Reset(); FiredEventTimes.Reset();
	SimTime = 0; Accum = 0; bMissionComplete = false; KitsDelivered = 0; SitesReported = 0; Migrations = 0; HeadChangesTotal = 0;
	TCommNext = TGossipNext = TElectNext = TAllocNext = TAuctionNext = TGameNext = TMetricNext = TConsensusNext = TLambdaNext = THistNext = TSlotNext = TForecastNext = 0;
	TEventNext = Rng.FRandRange(22, 32);
	ForecastBranches.Reset(); InformationCoverage = InformationDisagreement = 0.f;
	LastEventTime = -100;

	// --- 机队规模（界面 / API 可设置）：子群数与机型配比随规模自动确定 ---
	const int32 N = FleetSize;
	ComputeComposition(N, NumGroups, NumSurvey, NumDelivery, NumRelay, NumSupport);
	if (GroupOverride > 0)
	{
		NumGroups = FMath::Min(GroupOverride, N);
		NumSurvey = FMath::Max(NumSurvey, NumGroups); NumDelivery = FMath::Max(NumDelivery, NumGroups);
		while (NumSurvey + NumDelivery + NumRelay > N && NumRelay > 0) NumRelay--;
		NumSupport = FMath::Max(0, N - NumSurvey - NumDelivery - NumRelay);
	}
	const int32 ActiveSites = FMath::Clamp(FMath::RoundToInt(N * 10 / 48.0) + 2, 3, 10);

	// --- 任务点：随机 4 个作为后续"时变任务" ---
	TArray<int32> Order; for (int32 k = 0; k < Sites.Num(); ++k) Order.Add(k);
	for (int32 k = Order.Num() - 1; k > 0; --k) Order.Swap(k, Rng.RandRange(0, k));
	KitsDemand = 0;
	for (int32 k = 0; k < Sites.Num(); ++k)
	{
		FSite& St = Sites[k];
		St.Demand = Rng.RandRange(1, N < 16 ? 2 : 3);
		St.Delivered = St.Inflight = 0;
		St.bReported = St.bAnyKnown = false;
		St.DiscoverTime = -1;
		St.bActive = Order.IndexOfByKey(k) < ActiveSites;
		if (St.bActive) KitsDemand += St.Demand;
	}

	// --- 先验信息点：真实任务点附近 + 虚警 ---
	for (const FSite& St : Sites)
	{
		if (!St.bActive) continue;
		const FVector P = St.Pos + FVector(Rng.FRandRange(-350, 350), Rng.FRandRange(-350, 350), 0);
		IntelPoints.Add(FVector(P.X, P.Y, GroundZ(P.X, P.Y)));
	}
	for (int32 k = 0; k < 5; ++k)
	{
		const double X = Rng.FRandRange(-3000, 4000), Y = Rng.FRandRange(-3000, 4000);
		IntelPoints.Add(FVector(X, Y, GroundZ(X, Y)));
	}
	RunKMeans();

	// --- 子群 ---
	for (int32 g = 0; g < NumGroups; ++g)
	{
		FGroup G;
		G.Color = GroupColors[g];
		G.Name = GroupNames[g];
		G.AreaCenter = KMeansHistory.Last()[g];
		const FVector Base = BasePosM();
		const FVector Dir = Flat(G.AreaCenter - Base).GetSafeNormal();
		const FVector Side(-Dir.Y, Dir.X, 0);
		G.Rally = Base + Dir * 1100 + Side * ((g - (NumGroups - 1) * 0.5) * 380);
		G.Rally.Z = GroundZ(G.Rally.X, G.Rally.Y);
		BuildLanes(G, Rng.FRandRange(0, PI));
		Groups.Add(G);
	}
	for (int32 k = 0; k < Sites.Num(); ++k)
	{
		Sites[k].AreaGroup = -1; // 由首次本地发现者决定，不读取真实位置预分组
	}

	// --- 无人机 ---
	for (int32 i = 0; i < N; ++i)
	{
		FUavSim U;
		U.Id = i;
		U.Role = i < NumSurvey ? EUavRole::Survey : i < NumSurvey + NumDelivery ? EUavRole::Delivery : i < NumSurvey + NumDelivery + NumRelay ? EUavRole::Relay : EUavRole::Support;
		U.Name = FString::Printf(TEXT("U%02d"), U.Id + 1); 
		U.Payload = U.Role == EUavRole::Delivery ? 2 : 0;
		U.Battery = Rng.FRandRange(0.92, 1.0);
		U.Strategy = Rng.FRand() < 0.85 ? EStrategy::Cooperate : EStrategy::Defect;
		U.KnownSites.Init(0, Sites.Num());
		U.State = EUavState::Landed;
		Uavs.Add(U);
	}
	AssignGroups();

	// 停机位与起飞顺序（按组依次放飞）
	TArray<int32> LaunchOrder; for (int32 i = 0; i < N; ++i) LaunchOrder.Add(i);
	LaunchOrder.Sort([this](int32 A, int32 B) { return Uavs[A].Group != Uavs[B].Group ? Uavs[A].Group < Uavs[B].Group : A < B; });
	const FVector Base = BasePosM();
	for (int32 k = 0; k < N; ++k)
	{
		FUavSim& U = Uavs[LaunchOrder[k]];
		U.Pos = PadPos(U.Id) + FVector(0, 0, 2.5);
		U.Heading = FMath::Atan2(Base.Y - U.Pos.Y, Base.X - U.Pos.X) + PI; // 机头朝外
		U.PrevPos = U.Pos; U.PrevHeading = U.Heading;
		U.Speed = 0;
		U.LandedTimer = 2.0 + k * 0.55;
		LastLaunch = U.LandedTimer;
	}

	// 可视化 Actor
	FActorSpawnParameters P; P.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
	for (FUavSim& U : Uavs)
	{
		ASwarmUAV* A = GetWorld()->SpawnActor<ASwarmUAV>(ASwarmUAV::StaticClass(), FTransform(U.Pos * 100.0), P);
		A->Init(U, Groups[U.Group].Color, 35.f); // 显示放大：约 90 仿真米 ≈ 实验室 18 cm 级小型四旋翼
		U.Actor = A;
		UavActors.Add(A);
	}

	BaseKnownSites.Init(0, Sites.Num());
	BaseKnownHazards.Reset();

	// 初始：一个已预报的气流扰动单元（地面站已知，经网络下发）
	{
		const FGroup& G = Groups[Rng.RandRange(0, NumGroups - 1)];
		const FVector Mid = (G.AreaCenter + BasePosM()) * 0.5 + FVector(Rng.FRandRange(-500, 500), Rng.FRandRange(-500, 500), 0);
		const int32 H = AddHazard(EHazardType::Storm, Mid, 520, 260, FVector(Rng.FRandRange(-3, 3), Rng.FRandRange(-3, 3), 0));
		BaseKnownHazards[H] = 1;
	}

	Selected = 0; SelectedGroup = 0;
	Log(ESwarmEventKind::Info, FString::Printf(TEXT("第 %d 轮实验开始：%d 架异构无人机、%d 个先验信息点，K-means 划分 %d 个任务区"), RunIndex, N, IntelPoints.Num(), NumGroups));
	Log(ESwarmEventKind::Info, TEXT("实验配置：已知气流扰动区位置由地面站下发"));
	EstBank.Reset(Uavs.Num(), (uint32)CurrentSeed);
}

void ASwarmManager::RunKMeans()
{
	// k-means++ 初始化
	TArray<FVector> C;
	C.Add(IntelPoints[Rng.RandRange(0, IntelPoints.Num() - 1)]);
	while (C.Num() < NumGroups)
	{
		TArray<double> D2; double Sum = 0;
		for (const FVector& P : IntelPoints)
		{
			double Best = 1e18;
			for (const FVector& Cc : C) Best = FMath::Min(Best, FVector::DistSquared2D(P, Cc));
			D2.Add(Best); Sum += Best;
		}
		double R = Rng.FRand() * Sum;
		int32 Pick = 0;
		for (; Pick < D2.Num() - 1; ++Pick) { R -= D2[Pick]; if (R <= 0) break; }
		C.Add(IntelPoints[Pick]);
	}
	KMeansHistory.Add(C);
	for (int32 It = 0; It < 10; ++It)
	{
		TArray<FVector> Sum; Sum.Init(FVector::ZeroVector, NumGroups);
		TArray<int32> Cnt; Cnt.Init(0, NumGroups);
		for (const FVector& P : IntelPoints)
		{
			int32 Best = 0; double Bd = 1e18;
			for (int32 g = 0; g < NumGroups; ++g) { const double D = FVector::DistSquared2D(P, C[g]); if (D < Bd) { Bd = D; Best = g; } }
			Sum[Best] += P; Cnt[Best]++;
		}
		bool bMoved = false;
		for (int32 g = 0; g < NumGroups; ++g)
		{
			if (Cnt[g] == 0) continue;
			FVector NC = Sum[g] / Cnt[g];
			NC.Z = GroundZ(NC.X, NC.Y);
			if (FVector::Dist2D(NC, C[g]) > 1) bMoved = true;
			C[g] = NC;
		}
		KMeansHistory.Add(C);
		if (!bMoved) break;
	}
	// 按方位角排序使组号稳定
	const FVector B = BasePosM();
	TArray<FVector>& Final = KMeansHistory.Last();
	TArray<int32> Idx; for (int32 g = 0; g < NumGroups; ++g) Idx.Add(g);
	Idx.Sort([&](int32 A, int32 Bb) { return FMath::Atan2(Final[A].Y - B.Y, Final[A].X - B.X) < FMath::Atan2(Final[Bb].Y - B.Y, Final[Bb].X - B.X); });
	for (TArray<FVector>& Step : KMeansHistory)
	{
		TArray<FVector> Copy = Step;
		for (int32 g = 0; g < NumGroups; ++g) Step[g] = Copy[Idx[g]];
	}
}

void ASwarmManager::AssignGroups()
{
	// 面向任务资源需求的分组调配：执行机按任务区信息点数量比例分配，其余平均
	TArray<double> W; W.Init(0.5, NumGroups);
	for (const FVector& P : IntelPoints)
	{
		int32 Best = 0; double Bd = 1e18;
		for (int32 g = 0; g < NumGroups; ++g) { const double D = FVector::DistSquared2D(P, Groups[g].AreaCenter); if (D < Bd) { Bd = D; Best = g; } }
		W[Best] += 1.0;
	}
	double WSum = 0; for (double V : W) WSum += V;
	TArray<int32> DelQuota; DelQuota.Init(0, NumGroups);
	int32 Given = 0;
	for (int32 g = 0; g < NumGroups; ++g) { DelQuota[g] = FMath::Max(1, (int32)FMath::Floor(NumDelivery * W[g] / WSum)); Given += DelQuota[g]; }
	while (Given < NumDelivery) { int32 g = 0; double Best = -1; for (int32 k = 0; k < NumGroups; ++k) { const double Need = NumDelivery * W[k] / WSum - DelQuota[k]; if (Need > Best) { Best = Need; g = k; } } DelQuota[g]++; Given++; }
	while (Given > NumDelivery) { int32 g = 0; for (int32 k = 0; k < NumGroups; ++k) if (DelQuota[k] > DelQuota[g]) g = k; DelQuota[g]--; Given--; }

	int32 Rr[4] = { 0, 0, 0, 0 };
	int32 DelGroup = 0, DelCount = 0;
	for (FUavSim& U : Uavs)
	{
		if (U.Role == EUavRole::Delivery)
		{
			while (DelGroup < NumGroups - 1 && DelCount >= DelQuota[DelGroup]) { DelGroup++; DelCount = 0; }
			U.Group = DelGroup; DelCount++;
		}
		else
		{
			U.Group = (Rr[0]++) % NumGroups; // 非执行机共用轮转计数，小规模时各子群人数均衡
		}
	}
}

void ASwarmManager::BuildLanes(FGroup& G, double Angle)
{
	G.Lanes.Reset();
	const FVector Dir(FMath::Cos(Angle), FMath::Sin(Angle), 0), Side(-Dir.Y, Dir.X, 0);
	const double Half = 900, Spacing = 300;
	int32 k = 0;
	for (double s = -Half + Spacing * 0.5; s < Half; s += Spacing, ++k)
	{
		const FVector A = G.AreaCenter + Side * s - Dir * Half;
		const FVector B = G.AreaCenter + Side * s + Dir * Half;
		G.Lanes.Add(k % 2 ? B : A);
		G.Lanes.Add(k % 2 ? A : B);
	}
}

int32 ASwarmManager::AddHazard(EHazardType Type, const FVector& Pos, double Radius, double Life, const FVector& Vel)
{
	FHazard H;
	H.Type = Type; H.Pos = Pos; H.Radius = Radius; H.Life = Life; H.Vel = Vel;
	UMaterialInstanceDynamic* M = Type == EHazardType::Storm
		? SwarmAssets::Holo(this, FLinearColor(0.35f, 0.6f, 0.9f), 0.05f, 0.6f, 0.08f)
		: SwarmAssets::Holo(this, FLinearColor(0.48f, 0.34f, 0.58f), 0.07f, 0.6f, 0.06f);
	H.Mesh = SwarmAssets::AddPart(this, RootComponent, SwarmAssets::Cylinder(), M,
		FVector::ZeroVector, FRotator::ZeroRotator, FVector(1), false);
	H.Mesh->SetUsingAbsoluteLocation(true);
	H.Mesh->SetUsingAbsoluteScale(true);
	HazardMats.Add(M);
	const int32 Idx = Hazards.Add(H);
	for (FUavSim& U : Uavs) U.KnownHazards.SetNumZeroed(Hazards.Num());
	BaseKnownHazards.SetNumZeroed(Hazards.Num());
	return Idx;
}

void ASwarmManager::SetUavGroup(int32 Index, int32 Group)
{
	FUavSim& U = Uavs[Index];
	U.Group = Group;
	U.bHead = false;
	if (U.Actor) U.Actor->SetGroupColor(Groups[Group].Color);
}

// ============================================================================
// 主循环
// ============================================================================

void ASwarmManager::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);
	if (Uavs.Num() == 0) return;
	PumpApi();

	if (!bPaused)
	{
		Accum += FMath::Min((double)DeltaSeconds, 0.1) * TimeScale * SwarmLab::SimPerLab; // TimeScale 以实验室时间计
		int32 Guard = 0;
		const int32 MaxSteps = TimeScale > 4.f ? 4000 : 400;
		while (Accum >= Dt && Guard++ < MaxSteps)
		{
			for (FUavSim& U : Uavs) { U.PrevPos = U.Pos; U.PrevHeading = U.Heading; }
			Step();
			Accum -= Dt;
		}
		if (Accum > 2 * Dt) Accum = Dt; // 算力跟不上时丢弃积压，避免切回常速后继续快进
		Alpha = FMath::Clamp(Accum / Dt, 0.0, 1.0);
	}

	for (int32 i = 0; i < Uavs.Num(); ++i)
	{
		FUavSim& U = Uavs[i];
		if (!U.Actor) continue;
		FUavSim V = U;
		V.Pos = FMath::Lerp(U.PrevPos, U.Pos, Alpha);
		V.Heading = U.PrevHeading + WrapPi(U.Heading - U.PrevHeading) * Alpha;
		U.Actor->UpdateVisual(V, SimTime, V.Pos.Z - GroundZ(V.Pos.X, V.Pos.Y), bShowFootprints && U.Role == EUavRole::Survey && U.State == EUavState::Tasking);
	}
	DrawOverlays();
	PumpUdp(DeltaSeconds);
}

void ASwarmManager::Step()
{
	SimTime += Dt;
	while (ScheduledEvents.Num() && SimTime >= ScheduledEvents[0].Key)
	{
		const EInject K = ScheduledEvents[0].Value; ScheduledEvents.RemoveAt(0);
		FiredEventTimes.Add(SimTime); InjectEvent(K);
	}

	if (SimTime >= TCommNext) { UpdateComm(); TCommNext = SimTime + 0.2; }
	if (SimTime >= TGossipNext) { Gossip(); TGossipNext = SimTime + 0.5; }
	if (SimTime >= TElectNext) { ElectHeads(); TElectNext = SimTime + 2.0; }
	if (SimTime >= TSlotNext) { UpdateSlots(); TSlotNext = SimTime + 1.0; }
	if (SimTime >= TAllocNext) { AllocateTasks(); TAllocNext = SimTime + 2.0; }
	if (SimTime >= TAuctionNext) { AuctionMigration(); TAuctionNext = SimTime + 3.0; }
	if (SimTime >= TGameNext) { EvolutionGame(); TGameNext = SimTime + 3.0; }
	if (SimTime >= TLambdaNext) { ComputeLambda2(); TLambdaNext = SimTime + 0.5; }
	if (SimTime >= TMetricNext) { ComputeMetrics(); EstBank.Round(*this); TMetricNext = SimTime + 0.5; } // 估计器与真值同一时刻
	if (SimTime >= TConsensusNext) { Consensus(); TConsensusNext = SimTime + 0.25; }
	if (SimTime >= THistNext)
	{
		TruthHist.Add(Truth); EstHist.Add(EstMean); EstMinHist.Add(EstMin); EstMaxHist.Add(EstMax);
		double Coop = 0; int32 Na = 0;
		for (const FUavSim& U : Uavs) if (U.IsActive()) { Coop += U.Strategy == EStrategy::Cooperate; Na++; }
		CoopHist.Add(Na ? Coop / Na : 0);
		const int32 MaxN = 300;
		if (TruthHist.Num() > MaxN) { TruthHist.RemoveAt(0); EstHist.RemoveAt(0); EstMinHist.RemoveAt(0); EstMaxHist.RemoveAt(0); CoopHist.RemoveAt(0); }
		THistNext = SimTime + 1.0;
	}
	if (SimTime >= TEventNext && !bMissionComplete) { ScheduleEvents(); TEventNext = SimTime + Rng.FRandRange(22, 36); }
	if (SimTime >= TForecastNext) { UpdateForecastBranches(); TForecastNext = SimTime + 1.0; }

	// 群组出发 / 到达判定
	for (int32 g = 0; g < Groups.Num(); ++g)
	{
		FGroup& G = Groups[g];
		int32 Total = 0, Ready = 0;
		for (const FUavSim& U : Uavs)
		{
			if (U.Group != g) continue;
			Total++;
			if (U.State == EUavState::Formation || (U.State == EUavState::Assemble && Dist2D(U.Pos, G.Rally) < 450)) Ready++;
		}
		if (!G.bDeparted && G.Head >= 0 && (Ready >= Total * 0.7 || SimTime > LastLaunch + 35))
		{
			G.bDeparted = true;
			Log(ESwarmEventKind::Org, FString::Printf(TEXT("%s 完成汇聚（%d/%d），簇首 %s 带领子群飞往任务区"), *G.Name, Ready, Total, *UavName(G.Head)), &G.Rally);
		}
		if (G.bDeparted && !G.bArrived && G.Head >= 0 && Dist2D(Uavs[G.Head].Pos, G.AreaCenter) < 700)
		{
			G.bArrived = true;
			Log(ESwarmEventKind::Org, FString::Printf(TEXT("%s 抵达任务区，感知机展开区域搜索"), *G.Name), &G.AreaCenter);
		}
	}

	UpdateDownwash();
	for (FUavSim& U : Uavs)
	{
		if (U.Control == EControl::Auto)
		{
			// 对照实验：以 -SwarmKinematic 启动时自主个体不经过物理层，直接沿参考轨迹运动（旧版运动学模型）
			static const bool bKinematic = FParse::Param(FCommandLine::Get(), TEXT("SwarmKinematic"));
			if (bKinematic)
			{
				DecideState(U); Guidance(U);
				if (U.State != EUavState::Landed) U.Battery -= Dt / 1000.0 * FMath::Square(U.Speed / 30.0) * (U.bInStorm ? 3.0 : 1.0);
			}
			else
			{
				// 制导层在持续的参考位置上运行（不被跟踪误差带偏），飞控以位置反馈跟踪参考；
				// 跟不上时（如执行器故障、推力饱和）参考被“牵引绳”拉住，最多领先实际位置 RefLeash
				const FVector Actual = U.Pos;
				if (!U.bRefInit || FVector::Dist(U.RefPos, Actual) > 4.0 * RefLeash) U.RefPos = Actual;
				U.bRefInit = true;
				U.Pos = U.RefPos;
				DecideState(U); Guidance(U); // 算法层：推进参考轨迹
				FVector D = U.Pos - Actual;
				if (D.Size() > RefLeash) U.Pos = Actual + D.GetSafeNormal() * RefLeash;
				U.RefPos = U.Pos;
				FlyAuto(U, Actual);          // 物理层：飞控 + 刚体 + 空气动力跟踪参考
				if (!U.IsAirborne()) U.RefPos = U.Pos;
			}
		}
		else { U.bRefInit = false; QuadStep(U); }
		Detect(U);
	}
	UpdateDrops(Dt);
	UpdateHazards(Dt);
	CheckMissionEnd();
}

// ============================================================================
// 通信拓扑（松散时变）：距离衰减 + 地形遮挡 + 干扰区 + 辅助机抗干扰
// ============================================================================

bool ASwarmManager::LineOfSight(const FVector& A, const FVector& B) const
{
	for (int32 k = 1; k <= 5; ++k)
	{
		const FVector P = FMath::Lerp(A, B, k / 6.0);
		if (ASwarmTerrain::HeightAt(P.X, P.Y) > P.Z - 5) return false;
	}
	return true;
}

bool ASwarmManager::SupportNear(const FVector& P) const
{
	for (const FUavSim& S : Uavs)
	{
		if (S.Role == EUavRole::Support && S.IsActive() && S.Strategy == EStrategy::Cooperate && FVector::Dist(S.Pos, P) < 800) return true;
	}
	return false;
}

double ASwarmManager::LinkQuality(const FUavSim& A, const FUavSim& B) const
{
	const double RA = (A.Role == EUavRole::Relay ? 2600.0 : 1500.0) * (A.bCommFault ? 0.35 : 1.0) * CommRangeScale;
	const double RB = (B.Role == EUavRole::Relay ? 2600.0 : 1500.0) * (B.bCommFault ? 0.35 : 1.0) * CommRangeScale;
	const double R = 0.5 * (RA + RB);
	const double D = FVector::Dist(A.Pos, B.Pos);
	if (D >= R) return 0;
	double Q = 1.0 - FMath::Square(D / R);
	if (A.bInInterference) Q *= SupportNear(A.Pos) ? 0.7 : 0.28;
	if (B.bInInterference) Q *= SupportNear(B.Pos) ? 0.7 : 0.28;
	if (!LineOfSight(A.Pos, B.Pos)) Q *= 0.15;
	return Q;
}

void ASwarmManager::UpdateComm()
{
	const int32 N = Uavs.Num();
	Links.Reset();
	for (FUavSim& U : Uavs)
	{
		U.Neighbors.Reset(); U.LinkQ.Reset(); U.bLinkedToBase = false;
		U.bInInterference = U.IsAirborne() && InHazard(U.Pos, EHazardType::Interference);
	}
	for (int32 i = 0; i < N; ++i)
	{
		FUavSim& A = Uavs[i];
		if (!A.IsActive()) continue;
		for (int32 j = i + 1; j < N; ++j)
		{
			FUavSim& B = Uavs[j];
			if (!B.IsActive()) continue;
			const double Q = LinkQuality(A, B);
			if (Q < 0.12) continue;
			A.Neighbors.Add(j); A.LinkQ.Add(Q);
			B.Neighbors.Add(i); B.LinkQ.Add(Q);
			Links.Add({ i, j, (float)Q });
		}
	}
	// 地面站节点
	BaseNeighbors.Reset(); BaseLinkQ.Reset();
	const FVector Mast = BasePosM() + FVector(-90, 40, 330);
	for (int32 i = 0; i < N; ++i)
	{
		FUavSim& U = Uavs[i];
		if (U.State == EUavState::ForcedLanding) continue;
		const double D = FVector::Dist(U.Pos, Mast);
		const double R = 3200;
		if (D > R) continue;
		double Q = 1 - FMath::Square(D / R);
		if (U.State != EUavState::Landed && !LineOfSight(Mast, U.Pos)) Q *= 0.15;
		if (U.bInInterference) Q *= 0.3;
		if (Q < 0.12) continue;
		BaseNeighbors.Add(i); BaseLinkQ.Add(Q);
		U.bLinkedToBase = true;
		if (U.IsActive()) Links.Add({ i, -1, (float)Q });
	}

	// 连通分量（含地面站，编号 N）
	TArray<int32> Comp; Comp.Init(-1, N + 1);
	int32 NextComp = 0; GiantSize = 0; BaseLinked = 0;
	for (int32 s = 0; s <= N; ++s)
	{
		if (Comp[s] >= 0) continue;
		if (s < N && !Uavs[s].IsActive()) continue;
		TArray<int32> Stack = { s }; Comp[s] = NextComp; int32 Size = 0;
		while (Stack.Num())
		{
			const int32 c = Stack.Pop();
			if (c < N) Size++;
			const TArray<int32>& Nb = c < N ? Uavs[c].Neighbors : BaseNeighbors;
			for (int32 n : Nb)
			{
				if (Comp[n] < 0 && Uavs[n].IsActive()) { Comp[n] = NextComp; Stack.Push(n); }
			}
			if (c < N && Uavs[c].bLinkedToBase && Comp[N] < 0) { Comp[N] = NextComp; Stack.Push(N); }
		}
		GiantSize = FMath::Max(GiantSize, Size);
		NextComp++;
	}
	for (int32 i = 0; i < N; ++i)
	{
		Uavs[i].Component = Comp[i];
		if (Uavs[i].IsActive() && Comp[i] == Comp[N]) BaseLinked++;
	}
	// 簇首可达时更新"最后已知簇首位置"
	for (FUavSim& U : Uavs)
	{
		const FGroup& G = Groups[U.Group];
		if (G.Head >= 0 && Uavs[G.Head].Component == U.Component) U.LastHeadPos = Uavs[G.Head].Pos;
	}
}

// 信息扩散（不完备信息）：按链路质量随机丢包，非合作个体转发概率低
void ASwarmManager::Gossip()
{
	auto Merge = [this](TArray<uint8>& Dst, const TArray<uint8>& Src, int32 Receiver)
	{
		for (int32 k = 0; k < Src.Num() && k < Dst.Num(); ++k)
		{
			if (Src[k] && !Dst[k]) Dst[k] = 1;
		}
	};
	for (const FCommLink& L : Links)
	{
		if (L.B < 0) continue;
		FUavSim& A = Uavs[L.A];
		FUavSim& B = Uavs[L.B];
		if (Rng.FRand() < L.Q * (A.Strategy == EStrategy::Cooperate ? 1.0 : 0.35)) { Merge(B.KnownSites, A.KnownSites, L.B); Merge(B.KnownHazards, A.KnownHazards, L.B); }
		if (Rng.FRand() < L.Q * (B.Strategy == EStrategy::Cooperate ? 1.0 : 0.35)) { Merge(A.KnownSites, B.KnownSites, L.A); Merge(A.KnownHazards, B.KnownHazards, L.A); }
	}
	for (int32 k = 0; k < BaseNeighbors.Num(); ++k)
	{
		FUavSim& U = Uavs[BaseNeighbors[k]];
		const double Q = BaseLinkQ[k];
		if (Rng.FRand() < Q)
		{
			for (int32 s = 0; s < Sites.Num(); ++s)
			{
				if (U.KnownSites[s] && !BaseKnownSites[s])
				{
					BaseKnownSites[s] = 1;
					if (!Sites[s].bReported)
					{
						Sites[s].bReported = true; SitesReported++;
						Log(ESwarmEventKind::Task, FString::Printf(TEXT("地面站收到任务点 #%d 位置（经 %s 回传，需执行 %d 次）"), s + 1, *U.Name, Sites[s].Demand), &Sites[s].Pos);
					}
				}
			}
			for (int32 h = 0; h < Hazards.Num(); ++h) if (U.KnownHazards[h]) BaseKnownHazards[h] = 1;
		}
		if (Rng.FRand() < Q)
		{
			Merge(U.KnownSites, BaseKnownSites, U.Id);
			Merge(U.KnownHazards, BaseKnownHazards, U.Id);
		}
	}
}

// ============================================================================
// 研究内容1：自组织分层管理架构 —— 加权簇首选举（速度相似度/节点度/平均距离/剩余能量，带稳定性滞回）
// ============================================================================

void ASwarmManager::ElectHeads()
{
	for (int32 g = 0; g < Groups.Num(); ++g)
	{
		FGroup& G = Groups[g];
		TArray<int32> Cand;
		FVector MeanV = FVector::ZeroVector;
		for (const FUavSim& U : Uavs)
		{
			if (U.Group != g || !U.IsActive() || U.Control != EControl::Auto) continue;
			if (U.State == EUavState::Returning || U.State == EUavState::Migrating || U.bCommFault || U.bActuatorFault) continue;
			if (U.State == EUavState::Assemble && Dist2D(U.Pos, G.Rally) > 600) continue;
			if (U.State == EUavState::Tasking && U.Task == ETaskType::Deliver) continue;
			if (U.Role == EUavRole::Relay && G.bDeparted) continue;
			Cand.Add(U.Id);
			MeanV += Vel(U);
		}
		auto Score = [&](int32 i) -> double
		{
			const FUavSim& U = Uavs[i];
			const FVector V = Vel(U);
			const FVector MV = MeanV / FMath::Max(1, Cand.Num());
			const double SpeedSim = FMath::Clamp(1.0 - (V - MV).Size() / 25.0, 0.0, 1.0);
			int32 Deg = 0; double DSum = 0;
			for (int32 c : Cand) if (c != i) { const double D = FVector::Dist(U.Pos, Uavs[c].Pos); DSum += D; if (U.Neighbors.Contains(c)) Deg++; }
			const double DegN = Cand.Num() > 1 ? (double)Deg / (Cand.Num() - 1) : 1.0;
			const double AvgD = Cand.Num() > 1 ? DSum / (Cand.Num() - 1) : 0.0;
			// Local topology proxy: combine usable degree with redundant links
			// between neighbors, so leadership can move away from fragile cut points.
			int32 NeighborEdges = 0, PossibleEdges = 0;
			for (int32 a = 0; a < U.Neighbors.Num(); ++a)
			{
				for (int32 b = a + 1; b < U.Neighbors.Num(); ++b)
				{
					if (Uavs[U.Neighbors[a]].Neighbors.Contains(U.Neighbors[b])) NeighborEdges++;
					PossibleEdges++;
				}
			}
			const double Redundancy = PossibleEdges ? (double)NeighborEdges / PossibleEdges : 0.0;
			const double LocalTopology = 0.65 * DegN + 0.35 * Redundancy;
			const double RoleFit = U.Role == EUavRole::Support ? 0.08 : (U.Role == EUavRole::Delivery && U.Payload > 0 ? -0.12 : 0.0); // 载荷平台优先执行任务
			return 0.25 * SpeedSim + 0.15 * DegN + 0.15 * FMath::Clamp(1.0 - AvgD / 1500.0, 0.0, 1.0) + 0.20 * U.Battery + 0.25 * LocalTopology + RoleFit;
		};
		int32 Best = -1; double BestS = -1;
		for (int32 c : Cand) { const double S = Score(c); if (S > BestS) { BestS = S; Best = c; } }
		if (Best < 0) continue;

		const bool bHeadValid = G.Head >= 0 && Cand.Contains(G.Head);
		int32 NewHead = G.Head;
		if (!bHeadValid) NewHead = Best;
		else if (Best != G.Head && SimTime - G.LastHeadChange > 25.0 && BestS > Score(G.Head) * 1.3) NewHead = Best; // 稳定性滞回 + 最短任期

		if (NewHead != G.Head)
		{
			const int32 Old = G.Head;
			if (Old >= 0) Uavs[Old].bHead = false;
			Uavs[NewHead].bHead = true;
			G.Head = NewHead;
			G.LastHeadChange = SimTime;
			if (Old >= 0 && G.bDeparted)
			{
				G.HeadChanges++; HeadChangesTotal++;
				G.HeadChangeTimes.Add(SimTime);
				Log(ESwarmEventKind::Org, FString::Printf(TEXT("%s 簇首重选：%s → %s（加权评分 %.2f）"), *G.Name, *UavName(Old), *UavName(NewHead), BestS), &Uavs[NewHead].Pos);
			}
		}
	}
}

void ASwarmManager::UpdateSlots()
{
	for (int32 g = 0; g < Groups.Num(); ++g)
	{
		int32 k = 0;
		for (FUavSim& U : Uavs)
		{
			if (U.Group == g && !U.bHead && (U.State == EUavState::Formation || U.State == EUavState::Assemble)) U.SlotIndex = ++k;
		}
		// 中继机沿"地面站—任务区"链路分布
		TArray<int32> Relays;
		for (const FUavSim& U : Uavs) if (U.Group == g && U.Role == EUavRole::Relay && U.IsActive() && U.Control == EControl::Auto && U.State != EUavState::Returning) Relays.Add(U.Id);
		const FVector B = BasePosM();
		for (int32 r = 0; r < Relays.Num(); ++r)
		{
			const double Frac = (r + 1.0) / (Relays.Num() + 1.0) * 0.9 + 0.08;
			FVector P = FMath::Lerp(B, Groups[g].AreaCenter, Frac);
			const FVector Dir = Flat(Groups[g].AreaCenter - B).GetSafeNormal();
			P += FVector(-Dir.Y, Dir.X, 0) * ((r % 2) ? 250 : -250);
			Uavs[Relays[r]].HoldPos = P;
		}
		// 感知机航带分配
		TArray<int32> Sv;
		for (const FUavSim& U : Uavs) if (U.Group == g && U.Role == EUavRole::Survey && U.IsActive() && U.Control == EControl::Auto && U.State != EUavState::Returning) Sv.Add(U.Id);
		const TArray<FVector>& L = Groups[g].Lanes;
		const int32 NumLanes = L.Num() / 2;
		for (int32 s = 0; s < Sv.Num(); ++s)
		{
			FUavSim& U = Uavs[Sv[s]];
			TArray<FVector> Wp;
			for (int32 l = s; l < NumLanes; l += Sv.Num()) { Wp.Add(L[l * 2]); Wp.Add(L[l * 2 + 1]); }
			if (Wp.Num() != U.Waypoints.Num() || (Wp.Num() && !Wp[0].Equals(U.Waypoints[0], 1.0)))
			{
				U.Waypoints = Wp; U.WpIndex = 0;
			}
		}
	}
}

int32 ASwarmManager::CountRemaining(int32 Site) const
{
	const FSite& S = Sites[Site];
	return S.bActive ? FMath::Max(0, S.Demand - S.Delivered - S.Inflight) : 0;
}

// 组内合作任务分配：效能函数 J = 优先级·价值 − 路径代价 − 风险代价，按簇首掌握的（不完备）信息序贯拍卖
void ASwarmManager::AllocateTasks()
{
	for (int32 g = 0; g < Groups.Num(); ++g)
	{
		const FGroup& G = Groups[g];
		if (G.Head < 0 || !G.bDeparted) continue;
		const FUavSim& H = Uavs[G.Head];
		TArray<int32> Tasks;
		for (int32 s = 0; s < Sites.Num(); ++s)
		{
			if (Sites[s].AreaGroup == g && H.KnownSites[s] && CountRemaining(s) > 0) Tasks.Add(s);
		}
		TArray<int32> Bidders;
		bool bHeadCanBid = false;
		for (const FUavSim& U : Uavs)
		{
			if (U.Group != g || U.Role != EUavRole::Delivery || U.Payload <= 0 || !U.IsActive() || U.Control != EControl::Auto) continue;
			if (U.State != EUavState::Formation && U.State != EUavState::Isolated) continue;
			if (U.Task == ETaskType::Deliver) continue;
			if (U.Component != H.Component) continue; // 必须能与簇首通信
			if (U.bHead) { bHeadCanBid = true; continue; }
			Bidders.Add(U.Id);
		}
		// 没有其他可用执行机时，由执行机簇首自己接任务（小规模子群往往只有一架执行机）；
		// 执行期间它退出选举，有合格候选时簇首在下一次选举移交，否则由它继续担任
		if (!Bidders.Num() && bHeadCanBid) Bidders.Add(G.Head);
		while (Tasks.Num() && Bidders.Num())
		{
			double BestJ = -1e9; int32 Bi = -1, Ti = -1;
			for (int32 b : Bidders)
			{
				const FUavSim& U = Uavs[b];
				for (int32 t : Tasks)
				{
					const FSite& S = Sites[t];
					const double Prio = 1.0 + 0.35 * CountRemaining(t) + (S.DiscoverTime > 0 ? FMath::Min(1.0, (SimTime - S.DiscoverTime) / 120.0) : 0);
					const double Path = Dist2D(U.Pos, S.Pos) / 1000.0;
					double Threat = 0;
					for (int32 h = 0; h < Hazards.Num(); ++h)
					{
						if (!Hazards[h].bAlive || !U.KnownHazards.IsValidIndex(h) || !U.KnownHazards[h]) continue;
						const FVector C = FMath::ClosestPointOnSegment(Flat(Hazards[h].Pos), Flat(U.Pos), Flat(S.Pos));
						if (Dist2D(C, Hazards[h].Pos) < Hazards[h].Radius + 200) Threat += 1;
					}
					const double J = Prio * 2.0 - 0.6 * Path - 1.2 * Threat + 0.3 * U.Battery;
					if (J > BestJ) { BestJ = J; Bi = b; Ti = t; }
				}
			}
			if (Bi < 0) break;
			FUavSim& U = Uavs[Bi];
			FSite& S = Sites[Ti];
			const int32 Kits = FMath::Min(U.Payload, CountRemaining(Ti));
			U.Task = ETaskType::Deliver; U.TaskIndex = Ti; U.TaskPos = S.Pos; U.AssignedKits = Kits;
			U.State = EUavState::Tasking;
			S.Inflight += Kits;
			Log(ESwarmEventKind::Task, FString::Printf(TEXT("%s 簇首 %s 分配：%s → 任务点 #%d 执行 %d 次（效能 J=%.2f）"), *G.Name, *H.Name, *U.Name, Ti + 1, Kits, BestJ), &S.Pos);
			Bidders.Remove(Bi);
			if (CountRemaining(Ti) <= 0) Tasks.Remove(Ti);
		}
	}
}

// 组间市场竞拍迁移：资源缺口簇首招标，其余簇首按冗余资源投标，最优报价中标
void ASwarmManager::AuctionMigration()
{
	for (int32 g = 0; g < Groups.Num(); ++g)
	{
		FGroup& G = Groups[g];
		if (G.Head < 0 || !G.bArrived || SimTime - G.LastTender < 12) continue;
		const FUavSim& H = Uavs[G.Head];
		int32 Need = 0;
		for (int32 s = 0; s < Sites.Num(); ++s) if (Sites[s].AreaGroup == g && H.KnownSites[s]) Need += CountRemaining(s);
		int32 Supply = 0; int32 Surveyors = 0;
		for (const FUavSim& U : Uavs)
		{
			if (U.Group != g || !U.IsActive() || U.Control != EControl::Auto) continue;
			if (U.Role == EUavRole::Delivery && U.Task != ETaskType::Deliver) Supply += U.Payload;
			if (U.Role == EUavRole::Survey && U.State != EUavState::Returning) Surveyors++;
		}
		const bool bNeedDelivery = Need > Supply;
		const bool bNeedSurvey = Surveyors == 0;
		if (!bNeedDelivery && !bNeedSurvey) continue;
		const EUavRole Want = bNeedDelivery ? EUavRole::Delivery : EUavRole::Survey;

		G.LastTender = SimTime; G.TendersIssued++;
		double BestBid = -1e9; int32 Winner = -1; int32 FromGroup = -1;
		for (int32 o = 0; o < Groups.Num(); ++o)
		{
			if (o == g || Groups[o].Head < 0) continue;
			const FUavSim& OH = Uavs[Groups[o].Head];
			if (OH.Component != H.Component) continue; // 簇首骨干网不可达则无法参与竞拍
			int32 ONeed = 0, OSupply = 0, OSurvey = 0;
			for (int32 s = 0; s < Sites.Num(); ++s) if (Sites[s].AreaGroup == o && OH.KnownSites[s]) ONeed += CountRemaining(s);
			for (const FUavSim& U : Uavs)
			{
				if (U.Group != o || !U.IsActive() || U.Control != EControl::Auto) continue;
				if (U.Role == EUavRole::Delivery && U.Task != ETaskType::Deliver) OSupply += U.Payload;
				if (U.Role == EUavRole::Survey) OSurvey++;
			}
			const int32 Surplus = Want == EUavRole::Delivery ? OSupply - ONeed : OSurvey - 2;
			if (Surplus <= 0) continue;
			for (const FUavSim& U : Uavs)
			{
				if (U.Group != o || U.Role != Want || !U.IsActive() || U.bHead) continue;
				if (U.Strategy != EStrategy::Cooperate) continue; // 非合作个体不参与组间资源交换
				if (U.State != EUavState::Formation && U.State != EUavState::Tasking) continue;
				if (U.Task == ETaskType::Deliver) continue;
				if (Want == EUavRole::Delivery && U.Payload <= 0) continue;
				const double Bid = 0.4 * Surplus + 0.5 * U.Payload + 0.5 * U.Battery - Dist2D(U.Pos, G.AreaCenter) / 2500.0;
				if (Bid > BestBid) { BestBid = Bid; Winner = U.Id; FromGroup = o; }
			}
		}
		if (Winner >= 0)
		{
			G.TendersFilled++; Migrations++;
			SetUavGroup(Winner, g);
			FUavSim& U = Uavs[Winner];
			U.State = EUavState::Migrating; U.MigrateTo = g; U.Task = ETaskType::None;
			Log(ESwarmEventKind::Org, FString::Printf(TEXT("竞拍成交：%s 由%s迁移至%s（缺口 %d，报价 %.2f）"), *U.Name, *Groups[FromGroup].Name, *G.Name, bNeedDelivery ? Need - Supply : 1, BestBid), &U.Pos);
		}
		else if (SimTime - G.LastTenderLog > 120.0)
		{
			G.LastTenderLog = SimTime;
			Log(ESwarmEventKind::Org, FString::Printf(TEXT("%s 发布组间调度招标（缺%s资源），暂无可达簇首投标"), *G.Name, Want == EUavRole::Delivery ? TEXT("执行") : TEXT("感知")), &G.AreaCenter);
		}
	}
}

// ============================================================================
// 研究内容2：多元公共品演化博弈 + 费米规则 + 合作竞争机制
// ============================================================================

void ASwarmManager::EvolutionGame()
{
	for (int32 g = 0; g < Groups.Num(); ++g)
	{
		FGroup& G = Groups[g];
		TArray<int32> M;
		for (const FUavSim& U : Uavs) if (U.Group == g && U.IsActive()) M.Add(U.Id);
		if (M.Num() < 2)
		{
			// 在空个体不足时不博弈，但合作率按全组策略统计（避免起飞阶段显示停留在初值）
			int32 All = 0, C = 0;
			for (const FUavSim& U : Uavs) if (U.Group == g) { All++; C += U.Strategy == EStrategy::Cooperate; }
			if (All) G.CoopRate = (double)C / All;
			continue;
		}
		int32 Nc = 0, Pressure = 0;
		for (int32 i : M)
		{
			const FUavSim& U = Uavs[i];
			Nc += U.Strategy == EStrategy::Cooperate;
			Pressure += (U.bAvoiding || U.State == EUavState::Isolated || U.bInInterference || U.bInStorm || U.bActuatorFault) ? 1 : 0;
		}
		bool bPending = false;
		for (int32 s = 0; s < Sites.Num(); ++s) if (Sites[s].AreaGroup == g && Sites[s].bAnyKnown && CountRemaining(s) + Sites[s].Inflight > 0) bPending = true;
		const double Hp = (double)Pressure / M.Num();
		const double R = 1.5 + 2.0 * Hp + (bPending ? 0.6 : 0.0); // 协同增益随环境压力变化
		const double Pool = R * Nc / M.Num();

		for (int32 i : M)
		{
			FUavSim& U = Uavs[i];
			int32 Cn = 0, Tn = 0;
			for (int32 n : U.Neighbors) if (Uavs[n].Group == g) { Tn++; Cn += Uavs[n].Strategy == EStrategy::Cooperate; }
			const double Fc = Tn ? (double)Cn / Tn : 0.0;
			if (U.Strategy == EStrategy::Cooperate)
				U.Payoff = Pool - 1.0 + 0.9 * Fc + 1.4 * Hp + (bPending ? 0.5 : 0.0); // 贡献成本 + 邻域互惠 + 环境压力下的协同收益
			else
				U.Payoff = Pool + 0.27 * Fc - 1.6 * (1.0 - Fc); // 搭便车：非合作邻域中局部公共品失效
		}
		for (int32 i : M)
		{
			FUavSim& U = Uavs[i];
			TArray<int32> Peers;
			for (int32 n : U.Neighbors) if (Uavs[n].Group == g && Uavs[n].IsActive()) Peers.Add(n);
			if (!Peers.Num()) Peers = M;
			const int32 j = Peers[Rng.RandRange(0, Peers.Num() - 1)];
			if (j == i) continue;
			const double P = 1.0 / (1.0 + FMath::Exp((U.Payoff - Uavs[j].Payoff) / 0.8)); // 费米规则（K=0.8）
			if (Rng.FRand() < P * 0.5) U.Strategy = Uavs[j].Strategy; // 每轮半数个体参与学习
			if (Rng.FRand() < 0.015) U.Strategy = U.Strategy == EStrategy::Cooperate ? EStrategy::Defect : EStrategy::Cooperate;
		}
		Nc = 0; for (int32 i : M) Nc += Uavs[i].Strategy == EStrategy::Cooperate;
		const double Old = G.CoopRate;
		G.CoopRate = (double)Nc / M.Num();
		if (G.CoopRate < 0.55 && Old >= 0.55)
			Log(ESwarmEventKind::Game, FString::Printf(TEXT("%s 合作率降至 %.0f%%（环境压力低，出现搭便车行为）"), *G.Name, G.CoopRate * 100), &G.AreaCenter);
		if (G.CoopRate > 0.8 && Old <= 0.8)
			Log(ESwarmEventKind::Game, FString::Printf(TEXT("%s 合作率回升至 %.0f%%（突发事件促使群体合作涌现）"), *G.Name, G.CoopRate * 100), &G.AreaCenter);
	}
}

// ============================================================================
// 状态机 + 预测式分布式控制
// ============================================================================

double ASwarmManager::RoleAgl(EUavRole R) const
{
	switch (R)
	{
	case EUavRole::Survey: return 210;
	case EUavRole::Delivery: return 260;
	case EUavRole::Relay: return 460;
	case EUavRole::Support: return 310;
	default: return 250;
	}
}

FVector ASwarmManager::SlotPos(const FUavSim& U) const
{
	const FGroup& G = Groups[U.Group];
	if (G.Head < 0) return G.AreaCenter;
	const FUavSim& H = Uavs[G.Head];
	const int32 K = FMath::Max(1, U.SlotIndex);
	const int32 Row = (K + 1) / 2;
	const double Side = (K % 2) ? 1.0 : -1.0;
	const double Lx = -Row * 210.0, Ly = Side * Row * 230.0; // 楔形编队间距（约 0.4 m）
	const double C = FMath::Cos(H.Heading), S = FMath::Sin(H.Heading);
	return H.Pos + FVector(C * Lx - S * Ly, S * Lx + C * Ly, Row * 10.0) + Vel(H) * 1.5;
}

bool ASwarmManager::InHazard(const FVector& P, EHazardType Type, double Margin) const
{
	for (const FHazard& H : Hazards)
	{
		if (!H.bAlive || H.Type != Type) continue;
		if (Type == EHazardType::Storm)
		{
			if (Dist2D(P, H.Pos) < H.Radius + Margin && P.Z < GroundZ(H.Pos.X, H.Pos.Y) + 1700) return true;
		}
		else if (FVector::Dist(P, H.Pos) < H.Radius + Margin) return true;
	}
	return false;
}

void ASwarmManager::DecideState(FUavSim& U)
{
	FGroup& G = Groups[U.Group];
	auto ReleaseTask = [this, &U]()
	{
		if (U.Task == ETaskType::Deliver && Sites.IsValidIndex(U.TaskIndex)) Sites[U.TaskIndex].Inflight = FMath::Max(0, Sites[U.TaskIndex].Inflight - U.AssignedKits);
		U.Task = ETaskType::None; U.TaskIndex = -1; U.AssignedKits = 0;
	};

	if (U.State == EUavState::Landed)
	{
		U.Speed = 0; U.ClimbRate = 0; U.TurnRate = 0;
		U.LandedTimer -= Dt;
		U.Battery = FMath::Min(1.0, U.Battery + Dt / 25.0);
		if (U.LandedTimer <= 0 && U.Battery > 0.95 && !bMissionComplete)
		{
			if (U.Role == EUavRole::Delivery) U.Payload = 2;
			U.bActuatorFault = false; U.Rho = 1; U.Bias = 0; U.bCommFault = false;
			U.State = EUavState::Assemble;
			U.Speed = 0; U.ClimbRate = 6; U.Course = U.Heading;
		}
		return;
	}
	if (U.State == EUavState::ForcedLanding) return;

	if (U.bHead && (U.State == EUavState::Returning)) { U.bHead = false; G.Head = -1; }

	// 返航判据：电量 / 严重故障 / 执行机载荷耗尽
	if (U.State != EUavState::Returning)
	{
		const bool bLowBat = U.Battery < 0.2;
		const bool bSevere = U.bActuatorFault && U.Rho < 0.42;
		const bool bEmpty = U.Role == EUavRole::Delivery && U.Payload == 0 && U.Task == ETaskType::None && U.State != EUavState::Assemble;
		if (bLowBat || bSevere || bEmpty || bMissionComplete)
		{
			ReleaseTask();
			if (U.bHead) { U.bHead = false; G.Head = -1; }
			U.State = EUavState::Returning;
			if (!bMissionComplete && (bLowBat || bSevere))
				Log(bSevere ? ESwarmEventKind::Fault : ESwarmEventKind::Info, FString::Printf(TEXT("%s %s，脱离子群返航"), *U.Name, bSevere ? TEXT("执行器严重失效") : TEXT("电量低于 20%")), &U.Pos);
			return;
		}
	}
	else
	{
		return;
	}

	// 孤立检测
	const bool bConnected = U.Neighbors.Num() > 0 || U.bLinkedToBase;
	if (!bConnected && U.State != EUavState::Assemble && !(U.State == EUavState::Tasking && U.Task == ETaskType::Deliver))
	{
		U.IsolatedTimer += Dt;
		if (U.IsolatedTimer > 3.0 && U.State != EUavState::Isolated)
		{
			U.State = EUavState::Isolated;
			Log(ESwarmEventKind::Info, FString::Printf(TEXT("%s 失去全部通信邻居，进入孤立态，爬升并飞向最后已知簇首位置"), *U.Name), &U.Pos);
		}
		return;
	}
	U.IsolatedTimer = 0;
	if (U.State == EUavState::Isolated) U.State = EUavState::Formation;

	if (U.State == EUavState::Migrating)
	{
		if (G.Head >= 0 && FVector::Dist(U.Pos, Uavs[G.Head].Pos) < 450)
		{
			U.State = EUavState::Formation; U.MigrateTo = -1;
		}
		return;
	}
	if (U.State == EUavState::Assemble)
	{
		const FVector Target = (G.bDeparted && G.Head >= 0) ? Uavs[G.Head].Pos : G.Rally + FVector(0, 0, GroundZ(G.Rally.X, G.Rally.Y));
		if (Dist2D(U.Pos, Target) < 450 && U.Pos.Z - GroundZ(U.Pos.X, U.Pos.Y) > 120) U.State = EUavState::Formation;
		return;
	}
	if (U.State == EUavState::Tasking && U.Task == ETaskType::Deliver) return;

	if (U.bHead) { U.State = EUavState::Formation; U.Task = ETaskType::None; return; }

	switch (U.Role)
	{
	case EUavRole::Survey:
		if (G.bArrived && U.Waypoints.Num()) { U.State = EUavState::Tasking; U.Task = ETaskType::Search; }
		else { U.State = EUavState::Formation; U.Task = ETaskType::None; }
		break;
	case EUavRole::Relay:
		if (G.bDeparted) { U.State = EUavState::Tasking; U.Task = ETaskType::RelayHold; }
		else U.State = EUavState::Formation;
		break;
	case EUavRole::Support:
	{
		bool bNeed = false;
		if (U.Strategy == EStrategy::Cooperate && G.bDeparted)
		{
			for (const FUavSim& O : Uavs) if (O.Group == U.Group && O.bInInterference && O.IsActive()) { bNeed = true; break; }
		}
		if (bNeed) { U.State = EUavState::Tasking; U.Task = ETaskType::Escort; }
		else { U.State = EUavState::Formation; U.Task = ETaskType::None; }
		break;
	}
	default:
		U.State = EUavState::Formation; U.Task = ETaskType::None;
		break;
	}
}

void ASwarmManager::Guidance(FUavSim& U)
{
	if (U.State == EUavState::Landed) return;
	if (U.State == EUavState::ForcedLanding)
	{
		const double Gz = GroundZ(U.Pos.X, U.Pos.Y);
		if (U.Pos.Z > Gz + 12.0) // 起落架高度 0.02 m = 10 仿真米
		{
			U.Speed = FMath::Max(0.0, U.Speed - 4.0 * Dt);
			U.ClimbRate = -5.0; U.TurnRate *= 0.98;
			U.Heading += U.TurnRate * Dt;
			U.Pos += FVector(FMath::Cos(U.Course) * U.Speed, FMath::Sin(U.Course) * U.Speed, U.ClimbRate) * Dt;
			if (U.Pos.Z <= Gz + 12.0)
			{
				U.Pos.Z = Gz + 10.0; U.Speed = 0; U.ClimbRate = 0; U.TurnRate = 0;
				Log(ESwarmEventKind::Fault, FString::Printf(TEXT("%s 已应急降落，位置已上报待回收"), *U.Name), &U.Pos);
			}
		}
		return;
	}

	FGroup& G = Groups[U.Group];
	const FUavSim* Head = G.Head >= 0 ? &Uavs[G.Head] : nullptr;
	FVector Goal = G.AreaCenter;
	double Agl = RoleAgl(U.Role) + U.Group * 18.0;
	double Vd = 32;
	double WGoal = 1.0, WForm = 1.0;
	bool bArrive = false;      // 点目标：接近时减速并悬停（多旋翼），而不是绕点盘旋
	double VFollow = -1;       // 编队跟随：期望速度大小（领机速度 + 槽位误差修正）
	auto Orbit = [&](const FVector& C, double R, double Lead) -> FVector
	{
		const double A = FMath::Atan2(U.Pos.Y - C.Y, U.Pos.X - C.X) + Lead;
		return C + FVector(FMath::Cos(A) * R, FMath::Sin(A) * R, 0);
	};

	switch (U.State)
	{
	case EUavState::Assemble:
		if (G.bDeparted && Head) { Goal = Head->Pos; Vd = 40; }
		else
		{
			// 集结点周围分散悬停（黄金角分布），等待子群出发
			const double A = U.Id * 2.39996, R = 180.0 + (U.Id % 3) * 70.0;
			Goal = G.Rally + FVector(FMath::Cos(A) * R, FMath::Sin(A) * R, 0); Vd = 28; bArrive = true;
		}
		break;
	case EUavState::Formation:
		if (U.bHead || !Head)
		{
			if (!G.bDeparted) { Goal = G.Rally; Vd = 26; bArrive = true; }
			else if (!G.bArrived) { Goal = G.AreaCenter; Vd = 29; }
			else { Goal = Orbit(G.AreaCenter, 520, 0.55); Vd = 28; }
		}
		else
		{
			Goal = SlotPos(U);
			const FVector Fwd(FMath::Cos(Head->Heading), FMath::Sin(Head->Heading), 0);
			U.SlotErr = FVector::Dist(Goal, U.Pos);
			WForm = U.Strategy == EStrategy::Cooperate ? 1.0 : 0.55;
			// 编队跟随：v = v_领机 + k·(槽位 − 位置)；领机悬停时跟随机也能停在槽位上
			VFollow = FMath::Min((Flat(Vel(*Head)) + Flat(Goal - U.Pos) * (0.15 * WForm)).Size(), 46.0);
			Vd = 46;
			Agl += (U.SlotIndex + 1) / 2 * 10.0;
		}
		break;
	case EUavState::Tasking:
		switch (U.Task)
		{
		case ETaskType::Search:
			if (U.Waypoints.Num())
			{
				Goal = U.Waypoints[U.WpIndex % U.Waypoints.Num()];
				if (Dist2D(U.Pos, Goal) < 140) U.WpIndex = (U.WpIndex + 1) % U.Waypoints.Num();
			}
			Vd = 27;
			break;
		case ETaskType::Deliver:
		{
			Goal = U.TaskPos; bArrive = true;
			const double D = Dist2D(U.Pos, Goal);
			if (D < 1100) Agl = 120;
			Vd = D < 600 ? 24 : 36;
			U.DropCooldown -= Dt;
			if (D < 70 && U.Pos.Z - GroundZ(U.Pos.X, U.Pos.Y) < 180)
			{
				SpawnDrop(U, U.TaskIndex);
			}
			break;
		}
		case ETaskType::RelayHold:
			Goal = U.HoldPos; Vd = 27; Agl = RoleAgl(EUavRole::Relay); bArrive = true;
			break;
		case ETaskType::Escort:
		{
			FVector C = FVector::ZeroVector; int32 Nn = 0;
			for (const FUavSim& O : Uavs) if (O.Group == U.Group && O.bInInterference && O.IsActive()) { C += O.Pos; Nn++; }
			Goal = Nn ? C / Nn : G.AreaCenter; Vd = 38; bArrive = true;
			break;
		}
		default: break;
		}
		break;
	case EUavState::Isolated:
		Goal = U.LastHeadPos.IsNearlyZero() ? G.AreaCenter : U.LastHeadPos;
		Agl += 220; Vd = 34; bArrive = true;
		break;
	case EUavState::Migrating:
		Goal = Head ? Head->Pos : G.AreaCenter; Vd = 40;
		break;
	case EUavState::Returning:
	{
		const FVector B = BasePosM();
		Goal = PadPos(U.Id);
		bArrive = true;
		const double D = Dist2D(U.Pos, Goal);
		Vd = D < 700 ? 20 : 36;
		if (D < 1300) Agl = FMath::Lerp(15.0, 180.0, FMath::Clamp((D - 120) / 1180.0, 0.0, 1.0));
		if (D < 60 && U.Pos.Z - B.Z < 25)
		{
			U.State = EUavState::Landed;
			U.Pos = FVector(Goal.X, Goal.Y, B.Z + 10.0);
			U.Speed = 0; U.ClimbRate = 0; U.TurnRate = 0;
			U.LandedTimer = 18.0;
			U.bAvoiding = false;
			return;
		}
		break;
	}
	default: break;
	}

	// 目标保持在防护网内
	const double GoalLim = ASwarmTerrain::NetHalf - 300.0;
	Goal.X = FMath::Clamp(Goal.X, -GoalLim, GoalLim); Goal.Y = FMath::Clamp(Goal.Y, -GoalLim, GoalLim);

	// ---- 期望方向合成：目标 + 预测式分离 + 速度一致 + 已知风险避障 + 防护网 ----
	// 点目标：靠近时目标吸引按距离减弱（弹簧式），使相邻个体的分离在悬停时占主导
	if (bArrive) WGoal *= FMath::Clamp(Dist2D(Goal, U.Pos) / 300.0, 0.0, 1.0);
	FVector Dir = Flat(Goal - U.Pos).GetSafeNormal() * WGoal * WForm;
	FVector Extra = FVector::ZeroVector; // 分离 / 避障 / 防护网（悬停时也要响应）
	if (U.State == EUavState::Formation && !U.bHead && Head)
	{
		Dir = Flat(Goal - U.Pos).GetSafeNormal() * FMath::Clamp(U.SlotErr / 150.0, 0.3, 1.0) + Flat(Vel(*Head)).GetSafeNormal() * 0.7;
	}
	const double Tau = 2.0;
	const FVector Pi = U.Pos + Vel(U) * Tau;
	for (const FUavSim& O : Uavs)
	{
		if (O.Id == U.Id || !O.IsAirborne()) continue;
		// 预测式分离：竖直方向按 1/3 计距（椭球安全区，约 0.32 m × 1 m），避免上下叠飞时被下洗压低
		const FVector Rel = Pi - (O.Pos + Vel(O) * Tau);
		const double D = FVector(Rel.X, Rel.Y, Rel.Z / 3.0).Size();
		// 当前距离过近（桨尖接触约 0.19 m）时分离权重随距离平方增大
		const double Dn = FVector(U.Pos.X - O.Pos.X, U.Pos.Y - O.Pos.Y, (U.Pos.Z - O.Pos.Z) / 3.0).Size();
		if (Dn < 180 && Dn > 0.1)
		{
			FVector Away = Flat(U.Pos - O.Pos).GetSafeNormal();
			if (Away.IsNearlyZero()) Away = FVector(FMath::Cos(U.Id * 2.4), FMath::Sin(U.Id * 2.4), 0);
			Extra += Away * 10.0 * FMath::Square((180 - Dn) / 180);
		}
		if (D < 160 && D > 0.1)
		{
			FVector Away = Flat(Rel).GetSafeNormal();
			if (Away.IsNearlyZero()) Away = FVector(FMath::Cos(U.Id * 2.4), FMath::Sin(U.Id * 2.4), 0); // 正上下方：按编号错开
			Extra += Away * (160 - D) / 160 * 2.5;
		}
	}
	if (U.Strategy == EStrategy::Cooperate && U.State == EUavState::Formation)
	{
		FVector Al = FVector::ZeroVector; int32 Nn = 0;
		for (int32 n : U.Neighbors) if (Uavs[n].Group == U.Group && FVector::Dist(Uavs[n].Pos, U.Pos) < 400) { Al += Flat(Vel(Uavs[n])).GetSafeNormal(); Nn++; }
		if (Nn) Dir += Al / Nn * 0.25;
	}
	U.bAvoiding = false;
	for (int32 h = 0; h < Hazards.Num(); ++h)
	{
		const FHazard& Hz = Hazards[h];
		if (!Hz.bAlive || !U.KnownHazards.IsValidIndex(h) || !U.KnownHazards[h]) continue;
		if (Hz.Type == EHazardType::Interference && U.Role == EUavRole::Support) continue;
		if (U.State == EUavState::Tasking && U.Task == ETaskType::Escort) continue;
		const double R = Hz.Radius + (Hz.Type == EHazardType::Storm ? 280 : 120);
		const double D = Dist2D(U.Pos, Hz.Pos);
		if (D > R + 500) continue;
		const FVector Away = Flat(U.Pos - Hz.Pos).GetSafeNormal();
		FVector Tan(-Away.Y, Away.X, 0);
		if (FVector::DotProduct(Tan, Flat(Goal - U.Pos)) < 0) Tan = -Tan;
		const double S = FMath::Clamp((R + 500 - D) / 500.0, 0.0, 2.0) * (Hz.Type == EHazardType::Storm ? 3.0 : 1.5);
		Extra += Away * S + Tan * S * 0.9;
		if (D < R + 150) U.bAvoiding = true;
	}
	// 防护网：靠近网面时向内推
	const double NetIn = ASwarmTerrain::NetHalf - 350.0;
	if (FMath::Abs(U.Pos.X) > NetIn) Extra.X -= FMath::Sign(U.Pos.X) * (FMath::Abs(U.Pos.X) - NetIn) / 120.0;
	if (FMath::Abs(U.Pos.Y) > NetIn) Extra.Y -= FMath::Sign(U.Pos.Y) * (FMath::Abs(U.Pos.Y) - NetIn) / 120.0;
	Dir += Extra;
	if (Dir.IsNearlyZero()) Dir = FVector(FMath::Cos(U.Heading), FMath::Sin(U.Heading), 0);
	Dir = Dir.GetSafeNormal();
	U.DesiredDir = Dir;

	// 期望速度大小：点目标接近时线性减速（制动距离约 0.6 m），编队跟随按领机速度；需要分离 / 避障时仍保持一定速度
	double Vt = Vd;
	if (VFollow >= 0) Vt = VFollow;
	else if (bArrive) Vt = Vd * FMath::Clamp(Dist2D(Goal, U.Pos) / 300.0, 0.0, 1.0);
	Vt = FMath::Max(Vt, FMath::Min(Vd, Extra.Size() * Vd));

	// ---- 地形跟随（前视） ----
	const FVector Fwd(FMath::Cos(U.Heading), FMath::Sin(U.Heading), 0);
	double Hz = GroundZ(U.Pos.X, U.Pos.Y);
	for (double Look : { 150.0, 350.0, 600.0 })
	{
		const FVector P = U.Pos + Fwd * Look;
		Hz = FMath::Max(Hz, GroundZ(P.X, P.Y) - Look * 0.08);
	}
	const double AltD = Hz + Agl;

	// ---- 多旋翼运动学：水平速度矢量按加速度上限趋近期望速度（可横移、可悬停，不绕圈）；
	//      机头在运动时转向运动方向，偏航角速度上限约 90°/s（实验室时间）；执行器故障按 ρ 降低加速度与偏航能力，偏置产生偏航漂移 ----
	const FVector Vcur(FMath::Cos(U.Course) * U.Speed, FMath::Sin(U.Course) * U.Speed, 0);
	FVector DV = Dir * Vt - Vcur;
	const double AMax = 6.0 * (0.5 + 0.5 * U.Rho); // 仿真米/仿真秒²（≈ 0.43 m/s² 实验室）
	if (DV.Size() > AMax * Dt) DV = DV.GetSafeNormal() * AMax * Dt;
	const FVector Vn = Vcur + DV;
	U.Speed = Vn.Size();
	if (U.Speed > 1e-3) U.Course = FMath::Atan2(Vn.Y, Vn.X);
	U.HeadingErr = (Vt > 3.0 && U.Speed > 3.0) ? FMath::Abs(WrapPi(FMath::Atan2(Dir.Y, Dir.X) - U.Course)) : 0.0;
	const double Err = U.Speed > 3.0 ? WrapPi(U.Course - U.Heading) : 0.0;
	const double WMax = FMath::DegreesToRadians(90.0) / SwarmLab::SimPerLab * U.Rho;
	const double Cmd = FMath::Clamp(0.8 * Err, -WMax, WMax) + U.Bias;
	U.TurnRate += (Cmd - U.TurnRate) * FMath::Min(1.0, Dt * 3.0);
	U.Heading = WrapPi(U.Heading + U.TurnRate * Dt);
	const double ClimbD = FMath::Clamp((AltD - U.Pos.Z) * 0.35, -7.0, 9.0);
	U.ClimbRate += (ClimbD - U.ClimbRate) * FMath::Min(1.0, Dt * 2.0);
	U.Pos += FVector(Vn.X, Vn.Y, U.ClimbRate) * Dt;
	const double Floor = GroundZ(U.Pos.X, U.Pos.Y) + (U.State == EUavState::Returning ? 2.0 : 25.0);
	if (U.Pos.Z < Floor && U.State != EUavState::Assemble) { U.Pos.Z = Floor; U.ClimbRate = FMath::Max(U.ClimbRate, 1.0); }
	if (U.Pos.Z < GroundZ(U.Pos.X, U.Pos.Y) + 1.0) U.Pos.Z = GroundZ(U.Pos.X, U.Pos.Y) + 1.0;

	// ---- 能量 / 气流扰动影响 ----
	U.bInStorm = InHazard(U.Pos, EHazardType::Storm);
	// 电池由物理层按实际电功率放电（见 SwarmDynamics）
	if (U.bInStorm)
	{
		if (!U.bActuatorFault && Rng.FRand() < 0.035 * Dt)
		{
			U.bActuatorFault = true; U.Rho = Rng.FRandRange(0.45, 0.75); U.Bias = Rng.FRandRange(-0.03, 0.03);
			Log(ESwarmEventKind::Fault, FString::Printf(TEXT("%s 受气流扰动，执行器部分失效（ρ=%.2f）"), *U.Name, U.Rho), &U.Pos);
		}
		else if (U.bActuatorFault && Rng.FRand() < 0.006 * Dt)
		{
			if (U.bHead) { U.bHead = false; G.Head = -1; }
			if (U.Task == ETaskType::Deliver && Sites.IsValidIndex(U.TaskIndex)) Sites[U.TaskIndex].Inflight = FMath::Max(0, Sites[U.TaskIndex].Inflight - U.AssignedKits);
			U.Task = ETaskType::None;
			U.State = EUavState::ForcedLanding;
			Log(ESwarmEventKind::Fault, FString::Printf(TEXT("%s 在扰动区内故障加剧，执行应急降落"), *U.Name), &U.Pos);
		}
	}

	// 航迹
	U.TrailTimer -= Dt;
	if (U.TrailTimer <= 0)
	{
		U.Trail.Add(U.Pos);
		if (U.Trail.Num() > 70) U.Trail.RemoveAt(0);
		U.TrailTimer = 0.6;
	}
}

void ASwarmManager::Detect(FUavSim& U)
{
	if (!U.IsAirborne()) return;
	const double Agl = U.Pos.Z - GroundZ(U.Pos.X, U.Pos.Y);
	const double R = U.Role == EUavRole::Survey ? FMath::Clamp(Agl * 1.1, 120.0, 380.0) : 110.0;
	for (int32 s = 0; s < Sites.Num(); ++s)
	{
		FSite& S = Sites[s];
		if (!S.bActive || U.KnownSites[s]) continue;
		if (Dist2D(U.Pos, S.Pos) < R)
		{
			U.KnownSites[s] = 1;
			if (!S.bAnyKnown)
			{
				S.bAnyKnown = true; S.DiscoverTime = SimTime; S.AreaGroup = U.Group;
				Log(ESwarmEventKind::Task, FString::Printf(TEXT("%s 本地发现任务点 #%d；位置先由%s掌握，等待链路回传"), *U.Name, s + 1, *Groups[U.Group].Name));
			}
		}
	}
	for (int32 h = 0; h < Hazards.Num(); ++h)
	{
		const FHazard& Hz = Hazards[h];
		if (!Hz.bAlive || U.KnownHazards[h]) continue;
		const bool bSee = Hz.Type == EHazardType::Storm ? Dist2D(U.Pos, Hz.Pos) < Hz.Radius + 900 : U.bInInterference && FVector::Dist(U.Pos, Hz.Pos) < Hz.Radius;
		if (bSee)
		{
			U.KnownHazards[h] = 1;
		}
	}
}

void ASwarmManager::SpawnDrop(FUavSim& U, int32 SiteIdx)
{
	// 任务执行：执行机飞经任务点时开始执行，每次耗时约 2 仿真秒，结果计入任务点
	if (!Sites.IsValidIndex(SiteIdx)) return;
	for (int32 k = 0; k < U.AssignedKits; ++k)
	{
		FSupplyDrop D;
		D.Site = SiteIdx;
		D.Pos = FVector(U.Pos.X, U.Pos.Y, GroundZ(U.Pos.X, U.Pos.Y)) - FVector(FMath::Cos(U.Heading), FMath::Sin(U.Heading), 0) * (k * 25.0);
		D.Pos.Z = GroundZ(D.Pos.X, D.Pos.Y);
		D.StartZ = U.Pos.Z;
		D.Age = -k * 0.8;
		Drops.Add(D);
	}
	U.Payload -= U.AssignedKits;
	Log(ESwarmEventKind::Task, FString::Printf(TEXT("%s 抵达任务点 #%d，开始执行（%d 次）"), *U.Name, SiteIdx + 1, U.AssignedKits), &Sites[SiteIdx].Pos);
	U.AssignedKits = 0;
	U.Task = ETaskType::None; U.TaskIndex = -1;
	U.State = U.Payload > 0 ? EUavState::Assemble : EUavState::Formation; // 仍有任务容量则归队，否则返回起降区
}

void ASwarmManager::UpdateDrops(double DtS)
{
	for (FSupplyDrop& D : Drops)
	{
		D.Age += DtS;
		if (D.bLanded || D.Age < 2.0) continue;
		D.bLanded = true;
		FSite& S = Sites[D.Site];
		S.Inflight = FMath::Max(0, S.Inflight - 1);
		S.Delivered++;
		KitsDelivered++;
		if (S.Done()) Log(ESwarmEventKind::Success, FString::Printf(TEXT("任务点 #%d 完成（%d/%d）"), D.Site + 1, S.Delivered, S.Demand), &S.Pos);
	}
}

void ASwarmManager::UpdateHazards(double DtS)
{
	for (int32 h = 0; h < Hazards.Num(); ++h)
	{
		FHazard& H = Hazards[h];
		if (!H.bAlive) continue;
		H.Age += DtS;
		H.Pos += H.Vel * DtS;
		H.Pos.Z = GroundZ(H.Pos.X, H.Pos.Y);
		const double Fade = FMath::Clamp(FMath::Min(H.Age / 6.0, (H.Life - H.Age) / 8.0), 0.0, 1.0);
		if (H.Mesh)
		{
			if (H.Type == EHazardType::Storm)
			{
				H.Mesh->SetWorldLocation(FVector(H.Pos.X, H.Pos.Y, H.Pos.Z + 850) * 100.0);
				H.Mesh->SetWorldScale3D(FVector(H.Radius * 2.0, H.Radius * 2.0, 1700.0));
			}
			else
			{
				// Flat, muted footprint: no animated sphere or expanding wave effect.
				H.Mesh->SetWorldLocation(FVector(H.Pos.X, H.Pos.Y, H.Pos.Z + 7.5) * 100.0);
				H.Mesh->SetWorldScale3D(FVector(H.Radius * 2.0, H.Radius * 2.0, 14.0));
			}
			if (HazardMats.IsValidIndex(h)) HazardMats[h]->SetScalarParameterValue(TEXT("Opacity"), (H.Type == EHazardType::Storm ? 0.24f : 0.15f) * Fade);
		}
		if (H.Age > H.Life)
		{
			H.bAlive = false;
			if (H.Mesh) H.Mesh->SetVisibility(false);
			Log(ESwarmEventKind::Info, H.Type == EHazardType::Storm ? TEXT("气流扰动区消失") : TEXT("通信干扰区解除"), &H.Pos);
		}
	}
}

void ASwarmManager::CheckMissionEnd()
{
	if (bMissionComplete)
	{
		if (bAutoLoop && SimTime - CompleteTime > 45)
		{
			bool bAllHome = true;
			for (const FUavSim& U : Uavs) if (U.State != EUavState::Landed && U.State != EUavState::ForcedLanding) { bAllHome = false; break; }
			if (bAllHome || SimTime - CompleteTime > 120) ResetScenario();
		}
		return;
	}
	bool bAllDone = true; bool bAnyInactive = false;
	for (const FSite& S : Sites) { if (!S.bActive) bAnyInactive = true; else if (!S.Done()) bAllDone = false; }
	if ((bAllDone && !bAnyInactive) || SimTime > 1500)
	{
		bMissionComplete = true; CompleteTime = SimTime;
		Log(ESwarmEventKind::Success, FString::Printf(TEXT("本轮结束：完成任务 %d/%d 次，迁移 %d 次，簇首轮换 %d 次，全部无人机返回"), KitsDelivered, KitsDemand, Migrations, HeadChangesTotal));
	}
}

// ============================================================================
// 不确定随机事件
// ============================================================================

void ASwarmManager::ScheduleEvents()
{
	TArray<EInject> Pool = { EInject::Storm, EInject::Interference, EInject::ActuatorFault, EInject::CommFault };
	// Burst failures create a genuine compound incident instead of isolated, scripted hazards.
	if (Rng.FRand() < 0.24f) Pool.Add(EInject::CompoundFault);
	for (const FSite& S : Sites) if (!S.bActive) { Pool.Add(EInject::NewSite); Pool.Add(EInject::NewSite); break; }
	InjectEvent(Pool[Rng.RandRange(0, Pool.Num() - 1)]);
}

void ASwarmManager::InjectEvent(EInject Kind, const FVector* At)
{
	if (Uavs.Num() == 0) return;
	if (Kind == EInject::Random) { ScheduleEvents(); return; }
	const int32 g = Rng.RandRange(0, Groups.Num() - 1);
	const FGroup& G = Groups[g];
	auto PickUav = [this]() -> int32
	{
		TArray<int32> C;
		for (const FUavSim& U : Uavs) if (U.IsActive() && U.State != EUavState::Assemble && U.State != EUavState::Returning) C.Add(U.Id);
		return C.Num() ? C[Rng.RandRange(0, C.Num() - 1)] : -1;
	};
	switch (Kind)
	{
	case EInject::Storm:
	{
		FVector P = At ? *At : G.AreaCenter + FVector(Rng.FRandRange(-1300, 1300), Rng.FRandRange(-1300, 1300), 0);
		const FVector V = Flat(G.AreaCenter - P).GetSafeNormal() * Rng.FRandRange(2.5, 5.0);
		AddHazard(EHazardType::Storm, P, Rng.FRandRange(420, 650), Rng.FRandRange(140, 200), V);
		Log(ESwarmEventKind::Hazard, FString::Printf(TEXT("环境扰动：%s任务区附近出现气流扰动区，正在移动"), *G.Name), &P);
		break;
	}
	case EInject::Interference:
	{
		FVector P = At ? *At : FMath::Lerp(BasePosM(), G.AreaCenter, Rng.FRandRange(0.45, 0.85));
		AddHazard(EHazardType::Interference, P, Rng.FRandRange(650, 950), Rng.FRandRange(110, 160), FVector::ZeroVector);
		Log(ESwarmEventKind::Hazard, TEXT("通信受限：受损变电设施产生通信干扰区，链路质量骤降"), &P);
		break;
	}
	case EInject::ActuatorFault:
	{
		const int32 i = PickUav(); if (i < 0) break;
		FUavSim& U = Uavs[i];
		U.bActuatorFault = true; U.Rho = Rng.FRandRange(0.35, 0.7); U.Bias = Rng.FRandRange(-0.035, 0.035);
		Log(ESwarmEventKind::Fault, FString::Printf(TEXT("局部故障：%s 执行器失效，有效因子 ρ=%.2f、偏置 %.3f rad/s"), *U.Name, U.Rho, U.Bias), &U.Pos);
		if (!Uavs.IsValidIndex(Selected) || Uavs[Selected].Control == EControl::Auto) Selected = i;
		break;
	}
	case EInject::CommFault:
	{
		const int32 i = PickUav(); if (i < 0) break;
		FUavSim& U = Uavs[i];
		U.bCommFault = true;
		Log(ESwarmEventKind::Fault, FString::Printf(TEXT("局部故障：%s 通信模块发射功率下降，通信半径缩减至 35%%"), *U.Name), &U.Pos);
		if (!Uavs.IsValidIndex(Selected) || Uavs[Selected].Control == EControl::Auto) Selected = i;
		break;
	}
	case EInject::NewSite:
	{
		TArray<int32> C; for (int32 s = 0; s < Sites.Num(); ++s) if (!Sites[s].bActive) C.Add(s);
		if (!C.Num()) { Log(ESwarmEventKind::Info, TEXT("无可新增的任务点")); break; }
		const int32 s = C[Rng.RandRange(0, C.Num() - 1)];
		FSite& S = Sites[s];
		S.bActive = true; S.bReported = false; S.bAnyKnown = false; S.DiscoverTime = -1; S.AreaGroup = -1;
		KitsDemand += S.Demand;
		BaseKnownSites[s] = 0;
		Log(ESwarmEventKind::Task, FString::Printf(TEXT("突发任务线索 #%d：位置与需求尚未确认，等待无人机本地搜索"), s + 1));
		break;
	}
	case EInject::CompoundFault:
	{
		const int32 Head = G.Head >= 0 && Uavs.IsValidIndex(G.Head) && Uavs[G.Head].IsActive() ? G.Head : PickUav();
		if (Head < 0) break;
		FUavSim& H = Uavs[Head];
		H.bActuatorFault = true; H.Rho = Rng.FRandRange(0.38, 0.62); H.Bias = Rng.FRandRange(-0.035, 0.035);
		if (!Uavs.IsValidIndex(Selected) || Uavs[Selected].Control == EControl::Auto) Selected = Head;

		int32 Relay = -1;
		for (const FUavSim& Candidate : Uavs)
			if (Candidate.Id != Head && Candidate.IsActive() && Candidate.Group == H.Group && Candidate.Role == EUavRole::Relay) { Relay = Candidate.Id; break; }
		if (Relay < 0) for (const FUavSim& Candidate : Uavs)
			if (Candidate.Id != Head && Candidate.IsActive() && Candidate.Group == H.Group) { Relay = Candidate.Id; break; }
		if (Relay >= 0) Uavs[Relay].bCommFault = true;

		const FVector Risk = (BasePosM() + G.AreaCenter) * 0.5;
		const FVector Flow = Flat(G.AreaCenter - Risk).GetSafeNormal() * 3.5;
		AddHazard(EHazardType::Interference, Risk, 700, 95, FVector::ZeroVector);
		AddHazard(EHazardType::Storm, G.AreaCenter, 420, 80, Flow);
		Log(ESwarmEventKind::Fault, FString::Printf(TEXT("突发复合故障：%s 执行器退化%s通信链路受损；同时出现未知任务线索，启动换首与跨群重构"),
			*H.Name, Relay >= 0 ? *FString::Printf(TEXT("、%s 中继"), *UavName(Relay)) : TEXT("")), &H.Pos);
		TArray<int32> Hidden; for (int32 s = 0; s < Sites.Num(); ++s) if (!Sites[s].bActive) Hidden.Add(s);
		if (Hidden.Num())
		{
			const int32 s = Hidden[Rng.RandRange(0, Hidden.Num() - 1)]; FSite& Site = Sites[s];
			Site.bActive = true; Site.bReported = false; Site.bAnyKnown = false; Site.DiscoverTime = -1; Site.AreaGroup = -1;
			KitsDemand += Site.Demand; if (BaseKnownSites.IsValidIndex(s)) BaseKnownSites[s] = 0;
			Log(ESwarmEventKind::Task, FString::Printf(TEXT("多分支态势：任务点 #%d 可能为新增需求；其坐标未进入地面站态势图"), s + 1));
		}
		break;
	}
	default: break;
	}
}

void ASwarmManager::Log(ESwarmEventKind Kind, const FString& Text, const FVector* Where)
{
	FSwarmEventLog E;
	E.Time = SimTime; E.Kind = Kind; E.Text = Text;
	if (Where) { E.Location = *Where; E.bHasLocation = true; }
	Events.Add(E);
	if (Events.Num() > 80) Events.RemoveAt(0);
	if (Where && Kind != ESwarmEventKind::Info)
	{
		LastEventPos = *Where; LastEventTime = SimTime; LastEventText = Text;
	}
	UE_LOG(LogTemp, Log, TEXT("[Swarm %.1fs] %s"), SimTime, *Text);
}

// ============================================================================
// 选择
// ============================================================================

void ASwarmManager::SelectUav(int32 Index) { if (Uavs.IsValidIndex(Index)) { Selected = Index; SelectedGroup = Uavs[Index].Group; } }

void ASwarmManager::SelectNext(int32 Dir)
{
	if (!Uavs.Num()) return;
	for (int32 k = 1; k <= Uavs.Num(); ++k)
	{
		const int32 i = (Selected + Dir * k + Uavs.Num() * 4) % Uavs.Num();
		if (Uavs[i].IsAirborne()) { SelectUav(i); return; }
	}
}

void ASwarmManager::SelectGroupNext()
{
	if (!Groups.Num()) return;
	SelectedGroup = (SelectedGroup + 1) % Groups.Num();
	if (Groups[SelectedGroup].Head >= 0) Selected = Groups[SelectedGroup].Head;
}

int32 ASwarmManager::PickUavAtScreen(const FVector2D& Screen, APlayerController* PC) const
{
	int32 Best = -1; double Bd = 45.0;
	for (int32 i = 0; i < Uavs.Num(); ++i)
	{
		FVector2D S;
		if (PC->ProjectWorldLocationToScreen(UavRenderPos(i), S, true))
		{
			const double D = FVector2D::Distance(S, Screen);
			if (D < Bd) { Bd = D; Best = i; }
		}
	}
	return Best;
}
