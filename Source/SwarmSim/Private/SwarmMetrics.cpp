// 研究内容3：无人集群整体性群聚能力表征（行为/结构/自组织/环境效能）与不完备信息下分布式动态估计
#include "SwarmManager.h"

namespace
{
	double Clamp01(double V) { return FMath::Clamp(V, 0.0, 1.0); }
	FVector MetricVelocity(const FUavSim& U)
	{
		return U.Control == EControl::Auto
			? FVector(FMath::Cos(U.Course) * U.Speed, FMath::Sin(U.Course) * U.Speed, U.ClimbRate)
			: U.QVel;
	}
}

void ASwarmManager::ComputeLambda2()
{
	TArray<int32> Nodes; TMap<int32, int32> Map;
	for (const FUavSim& U : Uavs) if (U.IsActive()) { Map.Add(U.Id, Nodes.Num()); Nodes.Add(U.Id); }
	const int32 N = Nodes.Num();
	if (N < 2) { Lambda2 = 0; return; }
	TArray<double> A; A.Init(0.0, N * N);
	auto At = [&](int32 r, int32 c) -> double& { return A[r * N + c]; };
	for (const FCommLink& L : Links)
	{
		if (L.B < 0) continue;
		const int32* Pa = Map.Find(L.A); const int32* Pb = Map.Find(L.B);
		if (!Pa || !Pb) continue;
		At(*Pa, *Pb) -= L.Q; At(*Pb, *Pa) -= L.Q;
		At(*Pa, *Pa) += L.Q; At(*Pb, *Pb) += L.Q;
	}
	// 循环 Jacobi 求对称拉普拉斯矩阵全部特征值
	for (int32 Sweep = 0; Sweep < 12; ++Sweep)
	{
		double Off = 0;
		for (int32 p = 0; p < N; ++p) for (int32 q = p + 1; q < N; ++q) Off += At(p, q) * At(p, q);
		if (Off < 1e-10) break;
		for (int32 p = 0; p < N; ++p)
		{
			for (int32 q = p + 1; q < N; ++q)
			{
				const double Apq = At(p, q);
				if (FMath::Abs(Apq) < 1e-12) continue;
				const double Theta = (At(q, q) - At(p, p)) / (2.0 * Apq);
				const double T = (Theta >= 0 ? 1.0 : -1.0) / (FMath::Abs(Theta) + FMath::Sqrt(Theta * Theta + 1.0));
				const double C = 1.0 / FMath::Sqrt(T * T + 1.0), S = T * C;
				for (int32 k = 0; k < N; ++k)
				{
					const double Akp = At(k, p), Akq = At(k, q);
					At(k, p) = C * Akp - S * Akq;
					At(k, q) = S * Akp + C * Akq;
				}
				for (int32 k = 0; k < N; ++k)
				{
					const double Apk = At(p, k), Aqk = At(q, k);
					At(p, k) = C * Apk - S * Aqk;
					At(q, k) = S * Apk + C * Aqk;
				}
			}
		}
	}
	TArray<double> Eig; for (int32 i = 0; i < N; ++i) Eig.Add(At(i, i));
	Eig.Sort();
	Lambda2 = FMath::Max(0.0, Eig[1]);
}

void ASwarmManager::ComputeMetrics()
{
	TArray<int32> Act;
	for (const FUavSim& U : Uavs) if (U.IsActive() && U.State != EUavState::Assemble) Act.Add(U.Id);
	const int32 NA = Act.Num();
	// 五项 SCI：局部速度有序、合理间距、最近碰撞裕度、通信图健康度、实际任务进度。
	double SpeedSum = 0, MeanSpacing = 0, Compactness = 0, MinSeparation = TNumericLimits<double>::Max();
	FVector Center = FVector::ZeroVector, MeanVel = FVector::ZeroVector;
	for (int32 i : Act) { Center += Uavs[i].Pos; MeanVel += MetricVelocity(Uavs[i]); SpeedSum += MetricVelocity(Uavs[i]).Size(); }
	if (NA) { Center /= NA; MeanVel /= NA; }
	for (int32 i : Act)
	{
		const FUavSim& U = Uavs[i];
		double Nearest = TNumericLimits<double>::Max();
		for (int32 j : Act) if (j != i)
		{
			const double D = FVector::Dist(U.Pos, Uavs[j].Pos);
			Nearest = FMath::Min(Nearest, D);
			MinSeparation = FMath::Min(MinSeparation, D);
		}
		if (Nearest < TNumericLimits<double>::Max()) MeanSpacing += Nearest;
		Compactness += FVector::DistSquared2D(U.Pos, Center);
	}
	Truth[0] = SpeedSum > 1e-6 ? Clamp01(MeanVel.Size() * NA / SpeedSum) : 0.0; // 速度极化度 |Σv| / Σ|v|（MeanVel 已除以 NA）
	const double IdealSpacing = 420.0; // 仿真米；约 0.84 m 的理想最近邻间距
	const double SpacingScore = NA > 1 ? FMath::Exp(-FMath::Square((MeanSpacing / NA - IdealSpacing) / IdealSpacing)) : 1.0;
	const double RefRadius = FMath::Max(1.0, FMath::Sqrt((double)NA) * IdealSpacing * 0.5);
	const double Rg = NA ? FMath::Sqrt(Compactness / NA) : 0.0;
	const double CompactScore = NA ? FMath::Exp(-FMath::Max(0.0, Rg / RefRadius - 1.0)) : 0.0;
	Truth[1] = Clamp01(0.55 * SpacingScore + 0.45 * CompactScore);
	const double SafeScore = NA > 1 ? Clamp01((MinSeparation - 120.0) / 360.0) : 1.0;
	Truth[2] = SafeScore;
	const double GiantFrac = NA ? Clamp01((double)GiantSize / NA) : 0.0;
	const double L2n = 1.0 - FMath::Exp(-Lambda2 / 0.5);
	Truth[3] = Clamp01(0.55 * GiantFrac + 0.45 * L2n);
	Truth[4] = KitsDemand > 0 ? Clamp01((double)KitsDelivered / KitsDemand) : 0.0;
	double LogSci = 0.0;
	for (int32 m = 0; m < 5; ++m) LogSci += Weights[m] * FMath::Loge(FMath::Max((double)Truth[m], 1e-4));
	Truth[5] = Clamp01(FMath::Exp(LogSci));

	// ---- 个体本地观测 z_i（仅使用自身与一跳邻居信息） ----
	for (FUavSim& U : Uavs)
	{
		if (!U.IsActive()) continue;
		const FVector MyVel = MetricVelocity(U);
		FVector LocalCenter = U.Pos;
		FVector LocalMeanVelocity = MyVel;
		double LocalSpeedSum = MyVel.Size(), Near = TNumericLimits<double>::Max();
		for (int32 n : U.Neighbors) LocalCenter += Uavs[n].Pos;
		const int32 LocalCount = U.Neighbors.Num() + 1;
		LocalCenter /= LocalCount;
		for (int32 n : U.Neighbors)
		{
			const FVector OtherVel = MetricVelocity(Uavs[n]);
			LocalMeanVelocity += OtherVel;
			LocalSpeedSum += OtherVel.Size();
			Near = FMath::Min(Near, FVector::Dist(U.Pos, Uavs[n].Pos));
		}
		U.Obs[0] = LocalSpeedSum > 1e-6 ? Clamp01(LocalMeanVelocity.Size() / LocalSpeedSum) : 0.0;
		const double LocalRefRadius = FMath::Max(1.0, FMath::Sqrt((double)LocalCount) * IdealSpacing * 0.5);
		U.Obs[1] = U.Neighbors.Num() ? Clamp01(0.55 * FMath::Exp(-FMath::Square((Near - IdealSpacing) / IdealSpacing)) + 0.45 * FMath::Exp(-FMath::Max(0.0, FVector::Dist2D(U.Pos, LocalCenter) / LocalRefRadius - 1.0))) : 0.0;
		U.Obs[2] = U.Neighbors.Num() ? Clamp01((Near - 120.0) / 360.0) : 0.5;
		double Qs = 0; for (float q : U.LinkQ) Qs += q;
		U.Obs[3] = Clamp01(0.5 * (U.Neighbors.Num() / 6.0) + 0.5 * (U.LinkQ.Num() ? Qs / U.LinkQ.Num() : 0.0));
		int32 KnownDemand = 0, KnownDelivered = 0;
		for (int32 s = 0; s < Sites.Num() && s < U.KnownSites.Num(); ++s)
		{
			if (!U.KnownSites[s]) continue;
			KnownDemand += Sites[s].Demand;
			KnownDelivered += Sites[s].Delivered;
		}
		U.Obs[4] = KnownDemand > 0 ? Clamp01((double)KnownDelivered / KnownDemand) : 0.0;
		double LocalLogSci = 0.0;
		for (int32 m = 0; m < 5; ++m) LocalLogSci += Weights[m] * FMath::Loge(FMath::Max((double)U.Obs[m], 1e-4));
		U.Obs[5] = Clamp01(FMath::Exp(LocalLogSci));
	}
}

// 动态平均一致性：x_i ← x_i + ε Σ_{j∈N_i, 收到}(x_j − x_i) + α (z_i − x_i)，链路按质量随机丢包
void ASwarmManager::Consensus()
{
	TArray<FCohesion> Next; Next.SetNum(Uavs.Num());
	for (int32 i = 0; i < Uavs.Num(); ++i)
	{
		const FUavSim& U = Uavs[i];
		Next[i] = U.Est;
		if (!U.IsActive()) continue;
		const double Eps = 1.0 / (U.Neighbors.Num() + 2.0);
		for (int32 m = 0; m < 6; ++m)
		{
			double Acc = 0;
			for (int32 k = 0; k < U.Neighbors.Num(); ++k)
			{
				const FUavSim& O = Uavs[U.Neighbors[k]];
				const double Pr = U.LinkQ[k] * (O.Strategy == EStrategy::Cooperate ? 1.0 : 0.5);
				if (Rng.FRand() < Pr) Acc += O.Est[m] - U.Est[m];
			}
			Next[i][m] = (float)Clamp01(U.Est[m] + Eps * Acc + 0.15 * (U.Obs[m] - U.Est[m]));
		}
	}
	int32 N = 0; double Se = 0;
	for (int32 m = 0; m < 6; ++m) { EstMean[m] = 0; EstMin[m] = 1; EstMax[m] = 0; }
	for (int32 i = 0; i < Uavs.Num(); ++i)
	{
		Uavs[i].Est = Next[i];
		if (!Uavs[i].IsActive() || Uavs[i].State == EUavState::Assemble) continue;
		N++;
		for (int32 m = 0; m < 6; ++m)
		{
			EstMean[m] += Next[i][m];
			EstMin[m] = FMath::Min(EstMin[m], Next[i][m]);
			EstMax[m] = FMath::Max(EstMax[m], Next[i][m]);
		}
		Se += FMath::Square(Next[i][5] - Truth[5]);
	}
	if (N)
	{
		for (int32 m = 0; m < 6; ++m) EstMean[m] /= N;
		EstRmse = FMath::Sqrt(Se / N);
	}
	else
	{
		for (int32 m = 0; m < 6; ++m) { EstMean[m] = EstMin[m] = EstMax[m] = 0; }
	}
}

void ASwarmManager::UpdateForecastBranches()
{
	int32 ActiveSites = 0, ReportedSites = 0;
	for (int32 s = 0; s < Sites.Num(); ++s)
	{
		if (!Sites[s].bActive) continue;
		ActiveSites++;
		if (BaseKnownSites.IsValidIndex(s) && BaseKnownSites[s]) ReportedSites++;
	}
	InformationCoverage = ActiveSites ? (float)ReportedSites / ActiveSites : 1.f;

	// Disagreement is the mean Bernoulli variance of each aircraft's local site map.
	float Variance = 0.f; int32 ComparedSites = 0;
	for (int32 s = 0; s < Sites.Num(); ++s)
	{
		if (!Sites[s].bActive) continue;
		int32 Observers = 0, Knows = 0;
		for (const FUavSim& U : Uavs) if (U.IsActive() && U.State != EUavState::Assemble)
		{
			Observers++;
			if (U.KnownSites.IsValidIndex(s) && U.KnownSites[s]) Knows++;
		}
		if (!Observers) continue;
		const float P = (float)Knows / Observers;
		Variance += 4.f * P * (1.f - P);
		ComparedSites++;
	}
	InformationDisagreement = ComparedSites ? Variance / ComparedSites : 0.f;

	int32 Active = 0, Actuator = 0, Comm = 0;
	for (const FUavSim& U : Uavs) if (U.IsActive()) { Active++; Actuator += U.bActuatorFault; Comm += U.bCommFault; }
	const float Lost = Active ? 1.f - FMath::Clamp((float)BaseLinked / Active, 0.f, 1.f) : 1.f;
	const float Stress = FMath::Clamp(0.48f * (Active ? (float)Actuator / Active : 0.f) + 0.32f * (Active ? (float)Comm / Active : 0.f) + 0.20f * Lost, 0.f, 1.f);
	float Slope = 0.f;
	if (TruthHist.Num() >= 5)
	{
		const int32 N = TruthHist.Num();
		Slope = (TruthHist[N - 1][5] - TruthHist[N - 5][5]) / 4.f;
	}
	const float Sci = Truth[5];
	const float Task = Truth[4];
	const float Uncertainty = FMath::Clamp(0.55f * (1.f - InformationCoverage) + 0.45f * InformationDisagreement, 0.f, 1.f);

	ForecastBranches.Reset();
	FScenarioForecast& Continue = ForecastBranches.AddDefaulted_GetRef();
	Continue.Name = TEXT("态势延续");
	Continue.Probability = 0.56f - 0.38f * Stress;
	Continue.PredictedSci = FMath::Clamp(Sci + Slope * 15.f - 0.025f * Uncertainty, 0.f, 1.f);
	Continue.PredictedTask = FMath::Clamp(Task + 0.06f * InformationCoverage * (1.f - Stress), 0.f, 1.f);

	FScenarioForecast& Recover = ForecastBranches.AddDefaulted_GetRef();
	Recover.Name = TEXT("局部重构恢复");
	Recover.Probability = 0.25f + 0.36f * Stress;
	Recover.PredictedSci = FMath::Clamp(Sci + FMath::Max(0.f, Slope) * 8.f + 0.12f * Stress + 0.04f * (1.f - InformationCoverage), 0.f, 1.f);
	Recover.PredictedTask = FMath::Clamp(Task + 0.12f * (0.35f + 0.65f * InformationCoverage), 0.f, 1.f);

	FScenarioForecast& Cascade = ForecastBranches.AddDefaulted_GetRef();
	Cascade.Name = TEXT("故障级联 / 任务迟滞");
	Cascade.Probability = 0.19f + 0.02f * Stress;
	Cascade.PredictedSci = FMath::Clamp(Sci + FMath::Min(0.f, Slope) * 10.f - 0.20f * Stress - 0.08f * Uncertainty, 0.f, 1.f);
	Cascade.PredictedTask = FMath::Clamp(Task + 0.025f * InformationCoverage - 0.10f * Stress - 0.08f * Uncertainty, 0.f, 1.f);

	float Psum = 0.f; for (const FScenarioForecast& Branch : ForecastBranches) Psum += Branch.Probability;
	if (Psum > 0.f) for (FScenarioForecast& Branch : ForecastBranches) Branch.Probability /= Psum;
}
