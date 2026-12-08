// 研究内容3：无人集群整体性群聚能力表征（行为/结构/自组织/环境效能）与不完备信息下分布式动态估计
#include "SwarmManager.h"

namespace
{
	double Clamp01(double V) { return FMath::Clamp(V, 0.0, 1.0); }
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
	int32 Alive = 0; for (const FUavSim& U : Uavs) if (U.State != EUavState::ForcedLanding) Alive++;

	// ---- 行为效能：指令响应、航迹匹配、时间协同 ----
	double Cmd = 0, Trk = 0; int32 NTrk = 0;
	for (int32 i : Act)
	{
		const FUavSim& U = Uavs[i];
		Cmd += FMath::Exp(-U.HeadingErr / 0.6);
		if (U.State == EUavState::Formation && !U.bHead) { Trk += FMath::Exp(-U.SlotErr / 250.0); NTrk++; }
	}
	Cmd = NA ? Cmd / NA : 1; Trk = NTrk ? Trk / NTrk : 0.9;
	double TimeC = 0; int32 NG = 0;
	for (int32 g = 0; g < Groups.Num(); ++g)
	{
		TArray<double> Eta;
		for (int32 i : Act) { const FUavSim& U = Uavs[i]; if (U.Group == g && U.State == EUavState::Formation && !U.bHead) Eta.Add(U.SlotErr / FMath::Max(U.Speed, 10.0)); }
		if (Eta.Num() < 2) continue;
		double M = 0; for (double E : Eta) M += E; M /= Eta.Num();
		double V = 0; for (double E : Eta) V += FMath::Square(E - M); V = FMath::Sqrt(V / Eta.Num());
		TimeC += FMath::Exp(-V / 12.0); NG++;
	}
	TimeC = NG ? TimeC / NG : 0.9;
	Truth[0] = Clamp01(0.4 * Cmd + 0.35 * Trk + 0.25 * TimeC);

	// ---- 结构效能：通信连通（巨分量占比、代数连通度）、群聚可靠度、冲突消解 ----
	int32 Near = 0;
	for (int32 a = 0; a < NA; ++a) for (int32 b = a + 1; b < NA; ++b) if (FVector::Dist(Uavs[Act[a]].Pos, Uavs[Act[b]].Pos) < 35) Near++;
	const double Conflict = Clamp01(Near / FMath::Max(1.0, 0.08 * NA));
	const double GiantFrac = NA ? Clamp01((double)GiantSize / FMath::Max(1, NA)) : 0;
	const double L2n = 1.0 - FMath::Exp(-Lambda2 / 0.5);
	const double Reliab = (double)Alive / FMath::Max(1, Uavs.Num());
	Truth[1] = Clamp01(0.35 * GiantFrac + 0.25 * L2n + 0.2 * Reliab + 0.2 * (1 - Conflict));

	// ---- 自组织效能：簇首稳定、迁移成功率、任务覆盖率、合作率 ----
	double HeadStab = 0;
	for (const FGroup& G : Groups)
	{
		int32 Recent = 0; for (double T : G.HeadChangeTimes) if (SimTime - T < 90) Recent++;
		HeadStab += FMath::Exp(-Recent / 2.5);
	}
	HeadStab /= FMath::Max(1, Groups.Num());
	int32 Tenders = 0, Filled = 0; for (const FGroup& G : Groups) { Tenders += G.TendersIssued; Filled += G.TendersFilled; }
	const double MigOk = Tenders ? (double)Filled / Tenders : 1.0;
	int32 KnownNeed = 0, Covered = 0;
	for (int32 s = 0; s < Sites.Num(); ++s)
	{
		const FSite& S = Sites[s];
		if (!S.bActive || !S.bAnyKnown) continue;
		KnownNeed += S.Demand; Covered += S.Delivered + S.Inflight;
	}
	const double Coverage = KnownNeed ? Clamp01((double)Covered / KnownNeed) : 1.0;
	double Coop = 0; for (int32 i : Act) Coop += Uavs[i].Strategy == EStrategy::Cooperate; Coop = NA ? Coop / NA : 1;
	Truth[2] = Clamp01(0.25 * HeadStab + 0.2 * MigOk + 0.3 * Coverage + 0.25 * Coop);

	// ---- 环境效能：风险暴露、干扰下链路保持、任务进展 ----
	int32 Exposed = 0, InIntf = 0; double IntfQ = 0;
	for (int32 i : Act)
	{
		const FUavSim& U = Uavs[i];
		if (U.bInStorm || U.bAvoiding) Exposed++;
		if (U.bInInterference) { InIntf++; double Q = 0; for (float q : U.LinkQ) Q = FMath::Max(Q, (double)q); IntfQ += Q; }
	}
	const double Safety = NA ? 1.0 - (double)Exposed / NA : 1;
	const double AntiJam = InIntf ? Clamp01(IntfQ / InIntf / 0.6) : 1.0;
	const double Progress = KitsDemand ? (double)KitsDelivered / KitsDemand : 0;
	Truth[3] = Clamp01(0.4 * Safety + 0.3 * AntiJam + 0.3 * Progress);
	Truth[4] = Clamp01(Weights[0] * Truth[0] + Weights[1] * Truth[1] + Weights[2] * Truth[2] + Weights[3] * Truth[3]);

	// ---- 个体本地观测 z_i（仅使用自身与一跳邻居信息） ----
	for (FUavSim& U : Uavs)
	{
		if (!U.IsActive()) continue;
		double TrkI = U.State == EUavState::Formation && !U.bHead ? FMath::Exp(-U.SlotErr / 250.0) : 0.9;
		double CmdI = FMath::Exp(-U.HeadingErr / 0.6);
		double EtaV = 0.9;
		{
			TArray<double> E;
			if (U.State == EUavState::Formation) E.Add(U.SlotErr / FMath::Max(U.Speed, 10.0));
			for (int32 n : U.Neighbors) if (Uavs[n].Group == U.Group && Uavs[n].State == EUavState::Formation) E.Add(Uavs[n].SlotErr / FMath::Max(Uavs[n].Speed, 10.0));
			if (E.Num() >= 2) { double M = 0; for (double e : E) M += e; M /= E.Num(); double V = 0; for (double e : E) V += FMath::Square(e - M); EtaV = FMath::Exp(-FMath::Sqrt(V / E.Num()) / 12.0); }
		}
		U.Obs[0] = Clamp01(0.4 * CmdI + 0.35 * TrkI + 0.25 * EtaV);

		double Qs = 0; for (float q : U.LinkQ) Qs += q;
		const double Deg = Clamp01(U.Neighbors.Num() / 6.0);
		const double AvgQ = U.LinkQ.Num() ? Qs / U.LinkQ.Num() : 0;
		int32 LocalNear = 0; for (int32 n : U.Neighbors) if (FVector::Dist(U.Pos, Uavs[n].Pos) < 35) LocalNear++;
		U.Obs[1] = Clamp01(0.35 * Deg + 0.25 * AvgQ + 0.2 * (U.bLinkedToBase || U.Neighbors.Num() > 2 ? 1.0 : 0.5) + 0.2 * (1 - Clamp01(LocalNear / 2.0)));

		const FGroup& G = Groups[U.Group];
		int32 Rec = 0; for (double T : G.HeadChangeTimes) if (SimTime - T < 90) Rec++;
		int32 Cn = U.Strategy == EStrategy::Cooperate, Tn = 1;
		for (int32 n : U.Neighbors) { Tn++; Cn += Uavs[n].Strategy == EStrategy::Cooperate; }
		int32 KN = 0, KC = 0;
		for (int32 s = 0; s < Sites.Num(); ++s) if (U.KnownSites[s]) { KN += Sites[s].Demand; KC += Sites[s].Delivered + Sites[s].Inflight; }
		U.Obs[2] = Clamp01(0.25 * FMath::Exp(-Rec / 2.5) + 0.2 * (G.TendersIssued ? (double)G.TendersFilled / G.TendersIssued : 1.0) + 0.3 * (KN ? Clamp01((double)KC / KN) : 1.0) + 0.25 * (double)Cn / Tn);

		int32 Ex = (U.bInStorm || U.bAvoiding) ? 1 : 0, Tt = 1;
		for (int32 n : U.Neighbors) { Tt++; Ex += (Uavs[n].bInStorm || Uavs[n].bAvoiding) ? 1 : 0; }
		double MaxQ = 0; for (float q : U.LinkQ) MaxQ = FMath::Max(MaxQ, (double)q);
		const double AJ = U.bInInterference ? Clamp01(MaxQ / 0.6) : 1.0;
		int32 KD = 0; for (int32 s = 0; s < Sites.Num(); ++s) if (U.KnownSites[s]) KD += Sites[s].Delivered;
		U.Obs[3] = Clamp01(0.4 * (1.0 - (double)Ex / Tt) + 0.3 * AJ + 0.3 * (KitsDemand ? (double)KD / KitsDemand : 0));
		U.Obs[4] = Clamp01(Weights[0] * U.Obs[0] + Weights[1] * U.Obs[1] + Weights[2] * U.Obs[2] + Weights[3] * U.Obs[3]);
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
		for (int32 m = 0; m < 5; ++m)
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
	for (int32 m = 0; m < 5; ++m) { EstMean[m] = 0; EstMin[m] = 1; EstMax[m] = 0; }
	for (int32 i = 0; i < Uavs.Num(); ++i)
	{
		Uavs[i].Est = Next[i];
		if (!Uavs[i].IsActive() || Uavs[i].State == EUavState::Assemble) continue;
		N++;
		for (int32 m = 0; m < 5; ++m)
		{
			EstMean[m] += Next[i][m];
			EstMin[m] = FMath::Min(EstMin[m], Next[i][m]);
			EstMax[m] = FMath::Max(EstMax[m], Next[i][m]);
		}
		Se += FMath::Square(Next[i][4] - Truth[4]);
	}
	if (N)
	{
		for (int32 m = 0; m < 5; ++m) EstMean[m] /= N;
		EstRmse = FMath::Sqrt(Se / N);
	}
	else
	{
		for (int32 m = 0; m < 5; ++m) { EstMean[m] = EstMin[m] = EstMax[m] = 0; }
	}
}
