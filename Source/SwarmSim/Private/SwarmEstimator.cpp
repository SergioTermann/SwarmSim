// 研究内容三：AMDE（聚合匹配动态估计）与对比方法的实现。方法说明见 docs/distributed-estimation-design.md。
//   加性层：带 running sum 与自适应遗忘的比例一致性（3.2 节）
//   幂等层：带时效（TTL）的极值、领导者、事件纪元、名册与代理认领合并（3.3 节）
//   谱层：分布式幂迭代 + Rayleigh 商估计代数连通度（3.4 节）
//   不完备信息：信息年龄外推、容差类补全、沉默个体代理注入（3.5 节）
//   区间：归一化保形校准（3.6 节；参数经 API set_calibration 写入）
#include "SwarmEstimator.h"
#include "SwarmManager.h"
#include "HAL/PlatformFileManager.h"
#include "GenericPlatform/GenericPlatformFile.h"
#include "Misc/Paths.h"

namespace
{
	// Box–Muller 标准正态
	double Gauss(FRandomStream& R) { const double U1 = FMath::Max(R.GetFraction(), 1e-12), U2 = R.GetFraction(); return FMath::Sqrt(-2.0 * FMath::Loge(U1)) * FMath::Cos(2.0 * PI * U2); }

	constexpr double IdealSpacing = 420.0;   // 与 ComputeMetrics 一致（仿真米）
	constexpr double RSense = 600.0;         // 机载相对感知半径（仿真米，约 1.2 m）
	constexpr double TauFresh = 1.0;         // 不补全时视为“新鲜”的信息年龄（仿真秒）
	constexpr double TauKin = 15.0;          // 匀速外推上限
	constexpr double TauMax = 60.0;          // 容差类补全上限，超过则视为缺失
	constexpr double TauSilent = 3.0;        // 名册心跳超过此年龄视为沉默
	constexpr double TauDead = 30.0;         // 沉默超过此年龄不再代理补值（但仍计入名册：任务名册事先已知，未获离场消息即视为在役）
	constexpr double FarD = 3000.0;          // 无可用邻居时最近邻距离的截断值
	constexpr double GammaMin = 0.03, GammaMax = 0.30, GammaFixed = 0.08, BoostTime = 6.0;
	constexpr double RestartPeriod = 20.0;

	double Clamp01(double V) { return FMath::Clamp(V, 0.0, 1.0); }

	FVector MetricVelocity(const FUavSim& U)
	{
		return U.Control == EControl::Auto
			? FVector(FMath::Cos(U.Course) * U.Speed, FMath::Sin(U.Course) * U.Speed, U.ClimbRate)
			: U.QVel;
	}

	double GeoSci(const double* Phi, const float* W)
	{
		double L = 0;
		for (int32 m = 0; m < 5; ++m) L += W[m] * FMath::Loge(FMath::Max(Phi[m], 1e-4));
		return Clamp01(FMath::Exp(L));
	}

	/** 由可加统计量与极值、连通度、任务推进代入 SCI 定义（与 ComputeMetrics 的真值公式一致） */
	void EvalSci(double* Phi, const FVector& MeanV, double MeanS, const FVector2D& MeanP, double MeanR, double MeanD,
		double NHat, double MinD, double GiantFrac, double L2, double Task, const float* W)
	{
		Phi[0] = MeanS > 1e-6 ? Clamp01(MeanV.Size() / MeanS) : 0.0;
		const double Spacing = NHat > 1.5 ? FMath::Exp(-FMath::Square((MeanD - IdealSpacing) / IdealSpacing)) : 1.0;
		const double RefRadius = FMath::Max(1.0, FMath::Sqrt(FMath::Max(NHat, 1.0)) * IdealSpacing * 0.5);
		const double Rg = FMath::Sqrt(FMath::Max(0.0, MeanR - MeanP.SizeSquared()));
		const double Compact = FMath::Exp(-FMath::Max(0.0, Rg / RefRadius - 1.0));
		Phi[1] = Clamp01(0.55 * Spacing + 0.45 * Compact);
		Phi[2] = NHat > 1.5 ? Clamp01((MinD - 120.0) / 360.0) : 1.0;
		Phi[3] = Clamp01(0.55 * Clamp01(GiantFrac) + 0.45 * (1.0 - FMath::Exp(-FMath::Max(0.0, L2) / 0.5)));
		Phi[4] = Clamp01(Task);
		Phi[5] = GeoSci(Phi, W);
	}

	/** 仅按距离与机型的链路质量模型（全状态泛洪基线用它从位置表重建通信图；不含视距与干扰） */
	double ModelQ(const FVector& A, bool bRelayA, const FVector& B, bool bRelayB, double RangeScale = 1.0)
	{
		const double R = 0.5 * ((bRelayA ? 2600.0 : 1500.0) + (bRelayB ? 2600.0 : 1500.0)) * RangeScale;
		const double D = FVector::Dist(A, B);
		if (D >= R) return 0;
		const double Q = 1.0 - FMath::Square(D / R);
		return Q < 0.12 ? 0 : Q;
	}

	/** 加权拉普拉斯 λ2：去均值幂迭代 + Rayleigh 商（泛洪基线的本地计算） */
	double Lambda2Power(const TArray<TArray<int32>>& Adj, const TArray<TArray<double>>& W, FRandomStream& R)
	{
		const int32 N = Adj.Num();
		if (N < 2) return 0;
		double DMax = 0;
		for (int32 i = 0; i < N; ++i) { double S = 0; for (double w : W[i]) S += w; DMax = FMath::Max(DMax, S); }
		if (DMax <= 0) return 0;
		const double Alpha = 1.0 / (2.0 * DMax);
		TArray<double> X, Y; X.SetNum(N); Y.SetNum(N);
		for (int32 i = 0; i < N; ++i) X[i] = R.FRandRange(-1.0, 1.0);
		double Lam = 0;
		for (int32 It = 0; It < 40; ++It)
		{
			double Mu = 0; for (double v : X) Mu += v; Mu /= N;
			double Nr = 0; for (double& v : X) { v -= Mu; Nr += v * v; }
			Nr = FMath::Sqrt(Nr); if (Nr < 1e-12) return 0;
			for (double& v : X) v /= Nr;
			double Num = 0;
			for (int32 i = 0; i < N; ++i)
			{
				double Lx = 0;
				for (int32 k = 0; k < Adj[i].Num(); ++k) Lx += W[i][k] * (X[i] - X[Adj[i][k]]);
				Num += X[i] * Lx;
				Y[i] = X[i] - Alpha * Lx;
			}
			Lam = Num;
			Swap(X, Y);
		}
		return FMath::Max(0.0, Lam);
	}
}

/** 加权拉普拉斯 λ2：对 M = L + κ/n·11ᵀ 做 Cholesky 逆迭代（连通图上 M 的最小特征值即 λ2），O(n³) */
double Lambda2Chol(const TArray<TArray<int32>>& Adj, const TArray<TArray<double>>& W)
{
	const int32 N = Adj.Num();
	if (N < 2) return 0;
	TArray<double> M; M.Init(0.0, N * N);
	double DMax = 0;
	for (int32 i = 0; i < N; ++i)
	{
		double S = 0;
		for (int32 k = 0; k < Adj[i].Num(); ++k) { M[i * N + Adj[i][k]] -= W[i][k]; S += W[i][k]; }
		M[i * N + i] += S; DMax = FMath::Max(DMax, S);
	}
	const double Kap = (4.0 * DMax + 1.0) / N;
	for (double& v : M) v += Kap;
	// Cholesky：M = G Gᵀ（下三角存于 M）
	for (int32 j = 0; j < N; ++j)
	{
		double D = M[j * N + j];
		for (int32 k = 0; k < j; ++k) D -= M[j * N + k] * M[j * N + k];
		if (D <= 1e-12) return 0; // 半正定：图不连通
		D = FMath::Sqrt(D); M[j * N + j] = D;
		for (int32 i = j + 1; i < N; ++i)
		{
			double S = M[i * N + j];
			for (int32 k = 0; k < j; ++k) S -= M[i * N + k] * M[j * N + k];
			M[i * N + j] = S / D;
		}
	}
	TArray<double> X, Y; X.SetNum(N); Y.SetNum(N);
	for (int32 i = 0; i < N; ++i) X[i] = FMath::Sin(1.7 * i + 0.3) + 0.01 * i;
	double Mu = 0;
	for (int32 It = 0; It < 30; ++It)
	{
		for (int32 i = 0; i < N; ++i) { double S = X[i]; for (int32 k = 0; k < i; ++k) S -= M[i * N + k] * Y[k]; Y[i] = S / M[i * N + i]; }
		for (int32 i = N - 1; i >= 0; --i) { double S = Y[i]; for (int32 k = i + 1; k < N; ++k) S -= M[k * N + i] * X[k]; X[i] = S / M[i * N + i]; }
		double Nr = 0; for (double v : X) Nr += v * v; Nr = FMath::Sqrt(Nr);
		if (Nr < 1e-300) return 0;
		Mu = 1.0 / Nr; // 逆迭代：‖M⁻¹x‖ → 1/λmin
		for (double& v : X) v /= Nr;
	}
	return FMath::Max(0.0, Mu);
}

// ============================================================================
// 链路状态层：各机广播自己与已知的邻接行（UAV 间链路及质量），按时间戳 LWW 合并；
// 每 8 轮（按编号错开）用本机重建的图计算 λ2。Sel 非空时，发送方 j 本轮只携带 Sel[j*N+q]=1 的行（字节预算）
// ============================================================================
struct FLinkState
{
	int32 N = 0;
	TArray<TSharedPtr<const FLinkRow>> Rows; // (N+1)*N
	TArray<double> L2, L2NoTtl;

	void Reset(int32 InN) { N = InN; Rows.Reset(); Rows.SetNum((N + 1) * N); L2.Init(0.0, N); L2NoTtl.Init(0.0, N); }
	int32 QBits = 8; // 链路质量量化位数（默认 1 B；<8 时质量按 [0.12, 1] 均匀量化，用于降低泄露的变体）
	static int32 RowSize(const FLinkRow& R, int32 Bits = 8) { return 3 + R.Nbr.Num() + (R.Nbr.Num() * Bits + 7) / 8; } // 编号 1 B + 时间戳 2 B + 每条边（编号 1 B + 质量 Bits 位）
	int32 KnownBytes(int32 n) const
	{
		int32 B = 0;
		for (int32 q = 0; q < N; ++q) if (Rows[n * N + q].IsValid()) B += RowSize(*Rows[n * N + q], QBits);
		return B;
	}

	void Round(const FEstContext& C, int32 Rounds, const TArray<uint8>* Sel)
	{
		const double Lv = QBits < 8 ? (double)((1 << QBits) - 1) : 0.0;
		for (int32 n = 0; n < N; ++n)
		{
			if (!C.Active[n]) continue;
			TSharedPtr<FLinkRow> Own = MakeShared<FLinkRow>();
			Own->T = C.T;
			for (int32 k = 0; k < C.Nb[n].Num(); ++k) if (C.Nb[n][k] < N)
			{
				double W = C.Qw[n][k];
				if (Lv > 0) W = 0.12 + 0.88 * FMath::RoundToDouble(FMath::Clamp((W - 0.12) / 0.88, 0.0, 1.0) * Lv) / Lv;
				Own->Nbr.Add(C.Nb[n][k]); Own->W.Add((float)W);
			}
			Rows[n * N + n] = Own;
		}
		const TArray<TSharedPtr<const FLinkRow>> R0 = Rows;
		for (int32 n = 0; n <= N; ++n)
		{
			if (n < N && !C.Active[n]) continue;
			for (int32 k = 0; k < C.Nb[n].Num(); ++k)
			{
				const int32 j = C.Nb[n][k];
				if (!C.Got[n][k]) continue;
				for (int32 q = 0; q < N; ++q)
				{
					if (Sel && !(*Sel)[j * N + q]) continue;
					const TSharedPtr<const FLinkRow>& Src = R0[j * N + q];
					if (Src.IsValid() && (!Rows[n * N + q].IsValid() || Src->T > Rows[n * N + q]->T)) Rows[n * N + q] = Src;
				}
			}
		}
		for (int32 n = 0; n < N; ++n)
		{
			if (!C.Active[n] || (Rounds + n) % 8 != 0) continue;
			for (int32 Pass = 0; Pass < 2; ++Pass)
			{
				const double Tau = Pass == 0 ? 10.0 : 1e18;
				TArray<int32> Map; Map.Init(-1, N); TArray<int32> Nodes;
				for (int32 q = 0; q < N; ++q)
				{
					const TSharedPtr<const FLinkRow>& Rw = Rows[n * N + q];
					if (Rw.IsValid() && C.T - Rw->T <= Tau) { Map[q] = Nodes.Num(); Nodes.Add(q); }
				}
				TArray<TArray<int32>> Adj; TArray<TArray<double>> W; Adj.SetNum(Nodes.Num()); W.SetNum(Nodes.Num());
				TMap<int64, double> Edge;
				for (int32 a = 0; a < Nodes.Num(); ++a)
				{
					const FLinkRow& Rw = *Rows[n * N + Nodes[a]];
					for (int32 k = 0; k < Rw.Nbr.Num(); ++k)
					{
						const int32 b = Map[Rw.Nbr[k]];
						if (b < 0 || b == a) continue;
						const int64 Key = (int64)FMath::Min(a, b) * 4096 + FMath::Max(a, b);
						double& Wv = Edge.FindOrAdd(Key); Wv = FMath::Max(Wv, (double)Rw.W[k]);
					}
				}
				for (const TPair<int64, double>& E : Edge)
				{
					const int32 a = (int32)(E.Key / 4096), b = (int32)(E.Key % 4096);
					Adj[a].Add(b); W[a].Add(E.Value); Adj[b].Add(a); W[b].Add(E.Value);
				}
				(Pass == 0 ? L2 : L2NoTtl)[n] = Lambda2Chol(Adj, W);
			}
		}
	}
};

FEstCalib::FEstCalib()
{
	// 未校准时的默认尺度模型（特征：分裂缺口、信息年龄、年龄×变化率、邻居分歧、补全缺口、沉默比例）
	static const float Def[7] = { -3.5f, 2.0f, 0.01f, 0.3f, 1.5f, 1.0f, 2.0f };
	for (int32 m = 0; m < 6; ++m) { for (int32 k = 0; k < 7; ++k) Theta[m][k] = Def[k]; Q[m] = 1.645f; }
}

// ============================================================================
// 加性层：比例一致性（Leaky：遗忘 + running sum；Restart：push-sum 周期重启；Fodac：一阶动态平均一致性）
// ============================================================================

enum class EAddMode : uint8 { Leaky, Restart, Fodac };

struct FMassLayer
{
	int32 Q = 0, NN = 0;
	EAddMode Mode = EAddMode::Leaky;
	bool bRS = true;
	double Period = RestartPeriod;   // push-sum 重启周期（s）
	double FGain = 1.0, FLeak = 0.0; // FODAC：一致性增益倍率、向本机输入的泄漏率（调参网格）
	int32 Bits = 0;                  // >0：running sum 以 Bits 位定点、按 2^Bits 取模传输（接收端取差值解卷绕）
	const double* Step = nullptr;    // 各通道定点步长
	TArray<double> Y, Sig, Share, UPrev;
	TArray<uint8> Joined;
	TArray<int32> Session;
	struct FRho { int32 Session = -1; double LastT = 0; TArray<double> Val; };
	TArray<TMap<int32, FRho>> Rho;
	int64 Epoch = -1;

	void Init(int32 InNN, int32 InQ)
	{
		NN = InNN; Q = InQ;
		Y.Init(0.0, NN * Q); Sig.Init(0.0, NN * Q); Share.Init(0.0, NN * Q); UPrev.Init(0.0, NN * Q);
		Joined.Init(0, NN); Session.Init(0, NN);
		Rho.Reset(); Rho.SetNum(NN);
		Epoch = -1;
	}
	const double* Get(int32 n) const { return &Y[n * Q]; }

	static bool Eligible(const FEstContext& C, bool bUavOnly, int32 j) { return !bUavOnly || j < C.N; }

	void Round(const FEstContext& C, bool bUavOnly, const TArray<uint8>& Part, const TArray<double>& U, const TArray<double>& Gamma)
	{
		auto Deg = [&](int32 n) { int32 D = 0; for (int32 j : C.Nb[n]) D += Eligible(C, bUavOnly, j) && Part[j]; return D; };
		for (int32 n = 0; n < NN; ++n)
		{
			if (Part[n]) continue;
			Joined[n] = 0;
			for (int32 c = 0; c < Q; ++c) Y[n * Q + c] = Sig[n * Q + c] = Share[n * Q + c] = 0;
		}

		if (Mode == EAddMode::Fodac)
		{
			for (int32 n = 0; n < NN; ++n) if (Part[n] && !Joined[n])
			{
				Joined[n] = 1;
				for (int32 c = 0; c < Q; ++c) Y[n * Q + c] = UPrev[n * Q + c] = U[n * Q + c];
			}
			const TArray<double> X = Y;
			for (int32 n = 0; n < NN; ++n)
			{
				if (!Part[n]) continue;
				const int32 Dn = Deg(n);
				for (int32 k = 0; k < C.Nb[n].Num(); ++k)
				{
					const int32 j = C.Nb[n][k];
					if (!Eligible(C, bUavOnly, j) || !Part[j] || !C.Got[n][k]) continue;
					const double W = FGain / (1.0 + FMath::Max(Dn, Deg(j))); // Metropolis 权（需双方都收到才对称）
					for (int32 c = 0; c < Q; ++c) Y[n * Q + c] += W * (X[j * Q + c] - X[n * Q + c]);
				}
				for (int32 c = 0; c < Q; ++c)
				{
					Y[n * Q + c] += U[n * Q + c] - UPrev[n * Q + c]; UPrev[n * Q + c] = U[n * Q + c];
					if (FLeak > 0) Y[n * Q + c] += FLeak * (U[n * Q + c] - Y[n * Q + c]);
				}
			}
			return;
		}

		const int64 E = (int64)FMath::FloorToDouble(C.T / Period);
		const bool bRestart = Mode == EAddMode::Restart && E != Epoch;
		if (Mode == EAddMode::Restart) Epoch = E;
		for (int32 n = 0; n < NN; ++n)
		{
			if (!Part[n]) continue;
			double* Yn = &Y[n * Q];
			if (!Joined[n])
			{
				Joined[n] = 1; Session[n]++;
				for (int32 c = 0; c < Q; ++c) { Yn[c] = Mode == EAddMode::Restart ? U[n * Q + c] : 0.0; Sig[n * Q + c] = 0; }
			}
			if (Mode == EAddMode::Leaky)
			{
				const double G = Gamma[n];
				for (int32 c = 0; c < Q; ++c) Yn[c] = (1.0 - G) * Yn[c] + G * U[n * Q + c];
			}
			else if (bRestart)
			{
				for (int32 c = 0; c < Q; ++c) Yn[c] = U[n * Q + c];
			}
			const double Inv = 1.0 / (Deg(n) + 1.0);
			for (int32 c = 0; c < Q; ++c) { Share[n * Q + c] = Yn[c] * Inv; Yn[c] = Share[n * Q + c]; Sig[n * Q + c] += Share[n * Q + c]; }
		}
		for (int32 n = 0; n < NN; ++n)
		{
			if (!Part[n]) continue;
			double* Yn = &Y[n * Q];
			for (int32 k = 0; k < C.Nb[n].Num(); ++k)
			{
				const int32 j = C.Nb[n][k];
				if (!Eligible(C, bUavOnly, j) || !Part[j] || !C.Got[n][k]) continue;
				if (!bRS) { for (int32 c = 0; c < Q; ++c) Yn[c] += Share[j * Q + c]; continue; }
				FRho* R = Rho[n].Find(j);
				if (Bits > 0)
				{
					// 定点取模传输：发送方 running sum 量化为整数并对 2^Bits 取模；接收端对相邻两次收到的值取差并解卷绕。
					// 差值逐次相加可伸缩求和，量化误差不随时间累积（每条链路有界于一个步长）。间隔超过 4 s 视为重新接触
					const double Mod = (double)(1LL << Bits);
					auto Qi = [&](double V, int32 c) { const double K = FMath::RoundToDouble(V / Step[c]); return K - Mod * FMath::FloorToDouble(K / Mod); };
					if (!R || R->Session != Session[j] || C.T - R->LastT > 4.0)
					{
						FRho& New = Rho[n].Add(j);
						New.Session = Session[j]; New.LastT = C.T; New.Val.SetNum(Q);
						for (int32 c = 0; c < Q; ++c) { Yn[c] += FMath::RoundToDouble(Share[j * Q + c] / Step[c]) * Step[c]; New.Val[c] = Qi(Sig[j * Q + c], c); }
					}
					else
					{
						for (int32 c = 0; c < Q; ++c)
						{
							const double Qn = Qi(Sig[j * Q + c], c);
							double D = Qn - R->Val[c]; D -= Mod * FMath::FloorToDouble(D / Mod); if (D >= Mod / 2) D -= Mod;
							Yn[c] += D * Step[c]; R->Val[c] = Qn;
						}
						R->LastT = C.T;
					}
					continue;
				}
				if (!R || R->Session != Session[j])
				{
					// 首次接触（或对方重新加入）：只接收本轮份额，避免把对方的历史累计量当作增量
					FRho& New = Rho[n].Add(j);
					New.Session = Session[j]; New.LastT = C.T; New.Val.SetNum(Q);
					for (int32 c = 0; c < Q; ++c) { Yn[c] += Share[j * Q + c]; New.Val[c] = Sig[j * Q + c]; }
				}
				else
				{
					for (int32 c = 0; c < Q; ++c) { Yn[c] += Sig[j * Q + c] - R->Val[c]; R->Val[c] = Sig[j * Q + c]; }
					R->LastT = C.T;
				}
			}
			if (((int32)(C.T / C.Tc) + n) % 40 == 0)
			{
				for (auto It = Rho[n].CreateIterator(); It; ++It) if (C.T - It.Value().LastT > 30.0) It.RemoveCurrent();
			}
		}
	}
};

// ============================================================================
// 幂等层：带时效的极值 / 领导者 / 事件纪元 / 名册（LWW）/ 代理认领
// ============================================================================

struct FIdemLayer
{
	struct FRec { double V = 1e18; int32 Id = -1; double T = -1e18; };
	int32 N = 0;
	bool bTtl = true;
	double TtlK = 3.0;
	// 第三轮审稿：源头取代（同一来源的记录以较新者为准，不论大小）+ 相对来源心跳的新鲜度（记录早于该来源已知最新心跳
	// FreshSlack 秒以上即作废），使次序统计量记录随来源的当前值更新，而不是等 TTL 到期。不增加报文字段
	bool bFresh = false;
	double FreshSlack = 1.0;
	// 第四轮：自适应 TTL 的年龄来源。0：收到的最小间距记录（原设计）；1：收到的领导者记录（最小编号个体每轮刷新，
	// 其年龄即从该个体出发的传播时延，与次序统计量的合并规则无关）
	int32 TtlSrc = 0;
	TArray<FRec> MinD, Leader, LeaderU, DMax;      // N+1；DMax 以 -值 存储做最小合并
	TArray<int32> Epoch;
	TArray<uint8> RosterS; TArray<double> RosterT;  // (N+1)*N：0 离场 / 1 在役（汇聚）/ 2 在役计入
	TArray<double> RosterTU;                        // 只经 UAV 间链路传播的心跳时间（判断 UAV 通信图是否连通）
	TArray<int32> ClaimId; TArray<double> ClaimT;   // (N+1)*N
	TArray<double> AgeEma;
	TArray<double> AgeR;   // TtlSrc==2：名册心跳的最大在期年龄（≈ 心跳传播到最远个体的时延）

	void Init(int32 InN)
	{
		N = InN;
		MinD.Init(FRec(), N + 1); Leader.Init(FRec(), N + 1); LeaderU.Init(FRec(), N + 1); DMax.Init(FRec(), N + 1);
		Epoch.Init(0, N + 1);
		RosterS.Init(0, (N + 1) * N); RosterT.Init(-1e18, (N + 1) * N); RosterTU.Init(-1e18, (N + 1) * N);
		ClaimId.Init(-1, (N + 1) * N); ClaimT.Init(-1e18, (N + 1) * N);
		AgeEma.Init(1.0, N + 1); AgeR.Init(2.0, N + 1);
	}
	double Ttl(int32 n) const { return bTtl ? FMath::Clamp(TtlK * AgeEma[n] + 1.0, 2.0, 20.0) : 1e18; }
	// 名册在期判定的阈值：TtlSrc==2 时与记录 TTL 解耦，取心跳最大传播时延的 1.5 倍 + 1 s
	double RosterTtl(int32 n) const { return TtlSrc == 2 && bTtl ? FMath::Clamp(1.5 * AgeR[n] + 1.0, 2.0, 20.0) : Ttl(n); }
	int32 RosterKnown(int32 n) const { int32 K = 0; for (int32 q = 0; q < N; ++q) K += RosterT[n * N + q] > -1e17; return K; }
	int32 ClaimsValid(int32 n, double T) const { int32 K = 0; for (int32 q = 0; q < N; ++q) K += ClaimId[n * N + q] >= 0 && T - ClaimT[n * N + q] <= Ttl(n); return K; }
	bool Valid(const FRec& R, int32 n, double T) const { return R.Id >= 0 && T - R.T <= Ttl(n); }
	/** 次序统计量记录（最小间距、最大度）的有效性：bFresh 时还要求不早于来源的已知最新心跳 − FreshSlack */
	bool ValidOS(const FRec& R, int32 n, double T) const
	{
		if (!Valid(R, n, T)) return false;
		return !bFresh || R.Id >= N || R.T >= RosterT[n * N + R.Id] - FreshSlack;
	}

	/** 连通分量规模：心跳年龄不超过 TTL 的个体数（幂等，不受混合偏置影响）。bUavOnly 只计经 UAV 链路传来的心跳 */
	double CompCount(int32 n, double T, bool bUavOnly, bool bCountedOnly) const
	{
		const double Tau = FMath::Min(RosterTtl(n), 1e9);
		double K = 0;
		for (int32 j = 0; j < N; ++j)
		{
			const uint8 S = RosterS[n * N + j];
			if (S == 0 || (bCountedOnly && S != 2)) continue;
			K += T - (bUavOnly ? RosterTU[n * N + j] : RosterT[n * N + j]) <= Tau;
		}
		return K;
	}

	/** 名册推断：计入个体数、在役无人机数、沉默个体 */
	void Roster(int32 n, double T, double& NCounted, double& NActive, TArray<int32>* Silent) const
	{
		NCounted = 0; NActive = 0;
		for (int32 j = 0; j < N; ++j)
		{
			const double Age = T - RosterT[n * N + j];
			const uint8 S = RosterS[n * N + j];
			if (S == 0) continue;
			NActive += 1; NCounted += S == 2;
			if (Silent && S == 2 && Age > TauSilent && Age <= TauDead) Silent->Add(j);
		}
	}

	/**
	 * OwnD：计入个体的本机最近邻距离（<0 表示不提供）；OwnDeg：本机 UAV 链路加权度；
	 * Raise：本机检测到事件；Want：本机想认领代理的个体列表
	 */
	void Round(const FEstContext& C, const TArray<double>& OwnD, const TArray<double>& OwnDeg, const TArray<uint8>& Raise, const TArray<TArray<int32>>& Want,
		const TArray<uint8>* SelRoster = nullptr)
	{
		const double T = C.T;
		// 1) 刷新本机记录
		for (int32 n = 0; n <= N; ++n)
		{
			const bool bUav = n < N && C.Active[n];
			if (n < N && !C.Active[n]) continue;
			if (bUav)
			{
				if (OwnD[n] >= 0 && (!ValidOS(MinD[n], n, T) || OwnD[n] <= MinD[n].V || MinD[n].Id == n)) MinD[n] = { OwnD[n], n, T };
				if (!Valid(Leader[n], n, T) || n <= Leader[n].Id) Leader[n] = { (double)n, n, T };
				if (!Valid(LeaderU[n], n, T) || n <= LeaderU[n].Id) LeaderU[n] = { (double)n, n, T };
				if (!ValidOS(DMax[n], n, T) || -OwnDeg[n] <= DMax[n].V || DMax[n].Id == n) DMax[n] = { -OwnDeg[n], n, T };
				if (Raise[n]) Epoch[n]++;
				RosterS[n * N + n] = C.Counted[n] ? 2 : 1; RosterT[n * N + n] = T; RosterTU[n * N + n] = T;
				for (int32 j : Want[n])
				{
					const int32 Idx = n * N + j;
					if (ClaimId[Idx] < 0 || T - ClaimT[Idx] > Ttl(n) || n <= ClaimId[Idx]) { ClaimId[Idx] = n; ClaimT[Idx] = T; }
				}
			}
			else
			{
				// 地面站：知道起降区内已着陆的个体
				for (int32 j = 0; j < N; ++j) if (C.Landed[j]) { RosterS[N * N + j] = 0; RosterT[N * N + j] = T; }
			}
		}
		// 2) 与收到的邻居记录合并（同步：使用本轮开始时的快照）
		const TArray<FRec> M0 = MinD, L0 = Leader, LU0 = LeaderU, D0 = DMax;
		const TArray<int32> E0 = Epoch;
		const TArray<uint8> RS0 = RosterS; const TArray<double> RT0 = RosterT, RTU0 = RosterTU;
		const TArray<int32> CI0 = ClaimId; const TArray<double> CT0 = ClaimT;
		auto MergeMin = [&](FRec& Dst, const FRec& Src, int32 n, bool bById)
		{
			if (!Valid(Src, n, T)) return;
			const double Sv = bById ? Src.Id : Src.V, Dv = bById ? Dst.Id : Dst.V;
			if (!Valid(Dst, n, T) || Sv < Dv || (Sv == Dv && Src.T > Dst.T)) Dst = Src;
		};
		// 次序统计量：bFresh 时同源取较新者，且按来源心跳判新鲜度（在名册合并之后进行，见下）
		auto MergeOS = [&](FRec& Dst, const FRec& Src, int32 n)
		{
			if (!bFresh) { MergeMin(Dst, Src, n, false); return; }
			if (!ValidOS(Src, n, T)) return;
			if (Src.Id == Dst.Id) { if (Src.T > Dst.T) Dst = Src; return; }
			if (!ValidOS(Dst, n, T) || Src.V < Dst.V || (Src.V == Dst.V && Src.T > Dst.T)) Dst = Src;
		};
		for (int32 n = 0; n <= N; ++n)
		{
			if (n < N && !C.Active[n]) continue;
			for (int32 k = 0; k < C.Nb[n].Num(); ++k)
			{
				const int32 j = C.Nb[n][k];
				if (!C.Got[n][k]) continue;
				{
					const FRec& Ar = TtlSrc == 1 ? L0[j] : M0[j];
					if (Ar.Id >= 0 && Ar.Id != n) AgeEma[n] = 0.9 * AgeEma[n] + 0.1 * (T - Ar.T);
					if (TtlSrc == 2)
					{
						const double Tr = RosterTtl(n); double Mx = 0;
						for (int32 q = 0; q < N; ++q)
						{
							if (q == n || q == j || RS0[j * N + q] == 0) continue;
							const double A = T - RT0[j * N + q];
							if (A <= Tr) Mx = FMath::Max(Mx, A);
						}
						AgeR[n] = 0.9 * AgeR[n] + 0.1 * Mx;
					}
				}
				MergeMin(Leader[n], L0[j], n, true);
				if (j < N && n < N) MergeMin(LeaderU[n], LU0[j], n, true);
				Epoch[n] = FMath::Max(Epoch[n], E0[j]);
				for (int32 q = 0; q < N; ++q)
				{
					if (!SelRoster || (*SelRoster)[j * N + q])
					{
						if (RT0[j * N + q] > RosterT[n * N + q]) { RosterT[n * N + q] = RT0[j * N + q]; RosterS[n * N + q] = RS0[j * N + q]; }
						if (j < N && n < N && RTU0[j * N + q] > RosterTU[n * N + q]) RosterTU[n * N + q] = RTU0[j * N + q];
					}
					const int32 Cs = CI0[j * N + q];
					if (Cs >= 0 && T - CT0[j * N + q] <= Ttl(n))
					{
						const int32 Cd = ClaimId[n * N + q];
						if (Cd < 0 || T - ClaimT[n * N + q] > Ttl(n) || Cs < Cd || (Cs == Cd && CT0[j * N + q] > ClaimT[n * N + q])) { ClaimId[n * N + q] = Cs; ClaimT[n * N + q] = CT0[j * N + q]; }
					}
				}
			}
		}
		// 3) 次序统计量合并（名册心跳已更新，供 bFresh 判新鲜度；bFresh=false 时与原顺序合并结果相同）
		for (int32 n = 0; n <= N; ++n)
		{
			if (n < N && !C.Active[n]) continue;
			for (int32 k = 0; k < C.Nb[n].Num(); ++k)
			{
				const int32 j = C.Nb[n][k];
				if (!C.Got[n][k]) continue;
				MergeOS(MinD[n], M0[j], n);
				MergeOS(DMax[n], D0[j], n);
			}
			if (bFresh && n < N)
			{
				// 合并后若持有的记录已被其来源的更新心跳淘汰，退回本机记录
				if (!ValidOS(MinD[n], n, T)) MinD[n] = OwnD[n] >= 0 ? FRec{ OwnD[n], n, T } : FRec();
				if (!ValidOS(DMax[n], n, T)) DMax[n] = FRec{ -OwnDeg[n], n, T };
			}
		}
	}
};

// ============================================================================
// 统计量层估计器：AMDE 及其消融、FODAC、push-sum 重启（共用分解与幂等层）
// ============================================================================

struct FStatConfig
{
	EAddMode Mode = EAddMode::Leaky;
	// bImpute：最近邻距离原语与代理原语使用信息年龄外推 + 容差类补全。全量扫描表明它对精度无益（去掉后略好），
	// 故 AMDE 默认关闭，只保留为对照变体 AMDE+Impute；可补全度 κ 仍作为区间特征使用
	bool bRS = true, bAdaptive = true, bTtl = true, bImpute = false, bProxy = true, bIntervals = false, bMetricLevel = false;
	bool bTtlRow = true;     // 链路状态行 10 s 时效（false：行永不过期）
	bool bPowerIter = false; // 拓扑层改为分布式幂迭代（Yang 等 2010）估计 λ2，替代链路状态重建
	int32 Budget = 0;        // >0：每包字节预算，名册项与链路行按轮转子集发送
	double GMin = GammaMin, GMax = GammaMax, Tb = BoostTime, TtlK = 3.0;
	// ---- 第二轮审稿补充 ----
	double Period = RestartPeriod, FGain = 1.0, FLeak = 0.0; // 基线调参网格（push-sum 重启周期；FODAC 增益与泄漏）
	bool bRQ = false;        // 幂迭代改用 Rayleigh 商读出：λ2 ≈ Σx(Lx)/Σx²（两个和由加性层给出）
	int32 Bits = 0;          // >0：加性层定点量化位数（running sum 取模传输；位置以地面站为原点）
	int32 RowBits = 8;       // 链路状态行质量量化位数（<8 时使用方法自有的链路状态层）
	// ---- 第三轮审稿补充 ----
	bool bFresh = true;      // 次序统计量记录：源头取代 + 相对来源心跳的新鲜度（默认开启；false 为原 TTL 最小值合并）
	// ---- 第四轮 ----
	int32 TtlSrc = 0;        // 自适应 TTL 的年龄来源：0 最小间距记录；1 领导者记录；2 名册阈值与记录 TTL 解耦
	double MaskStd = 0.0;    // >0：位置通道注入加零均值独立高斯掩码（cm），二阶矩通道按 2|p| 放大
	bool bAttack = false;    // 加性层泄露的上界攻击（已知真实混合系数的最小二乘反演；只用于评估，不影响估计）
};

class FStatEstimator : public FSwarmEstimator
{
public:
	FStatConfig Cfg;
	const FEstCalib* Calib = nullptr;
	FStatEstimator(const FString& InName, const FStatConfig& InCfg, const FEstCalib* InCalib) : Cfg(InCfg), Calib(InCalib) { Name = InName; }
	virtual bool HasIntervals() const override { return Cfg.bIntervals; }

	virtual void Reset(int32 InN, uint32 Seed) override
	{
		N = InN;
		Out.Init(FEstNodeOut(), N);
		Q = Cfg.bMetricLevel ? 10 : (Cfg.bPowerIter ? 15 : 12);
		Add.Init(N + 1, Q); Add.Mode = Cfg.Mode; Add.bRS = Cfg.bRS;
		Add.Period = Cfg.Period; Add.FGain = Cfg.FGain; Add.FLeak = Cfg.FLeak; Add.Bits = Cfg.Bits;
		if (Cfg.Bits > 0)
		{
			// 通道满量程 F = 数值上界 × 质量上界 3；步长保证 8 轮（4 s）内的增量不越过半个模
			static const double Vmax[15] = { 40, 40, 40, 40, 8192, 8192, 6.7e7, 3000, 1, 1, 1, 1000, 4, 16, 400 };
			Steps.SetNum(Q);
			for (int32 c = 0; c < Q; ++c) Steps[c] = 3.0 * Vmax[c] / (double)(1LL << (Cfg.Bits - 4));
			Add.Step = Steps.GetData();
		}
		LinkOwn.QBits = Cfg.RowBits;
		MaskR.Initialize((int32)(Seed * 104729u + 11u));
		if (Cfg.bAttack) { Coef.Init(N + 1, N); Coef.Mode = Cfg.Mode; Coef.bRS = Cfg.bRS; AttR.Initialize((int32)(Seed * 7919u + 3u)); AttBlock = -1; Att = -1; Obs.Reset(); }
		Idem.Init(N); Idem.bTtl = Cfg.bTtl; Idem.TtlK = Cfg.TtlK; Idem.bFresh = Cfg.bFresh; Idem.TtlSrc = Cfg.TtlSrc;
		LinkOwn.Reset(N); Cursor.Init(0, N + 1); SentBytes.Init(0, N + 1); RoundCount = 0;
		PX.Init(0.0, N); PXJoined.Init(0, N); RecvX.Init(0.0, N * N); RecvT.Init(-1e18, N * N); L2PI.Init(0.0, N); LX.Init(0.0, N);
		SeenEpoch.Init(0, N + 1); BoostUntil.Init(-1e9, N + 1);
		PrevSci.Init(0.0, N); Rate.Init(0.0, N);
		R.Initialize((int32)(Seed ^ GetTypeHash(Name)));
	}

	virtual void Round(const FEstContext& C) override
	{
		const int32 NN = N + 1;
		const TArray<FEstPrim>& U = Cfg.bImpute ? C.UImp : C.UPlain;
		TArray<uint8> Part, PartU; Part.Init(0, NN); PartU.Init(0, NN);
		for (int32 n = 0; n < N; ++n) Part[n] = PartU[n] = C.Active[n];
		Part[N] = 1;

		// ---- 幂等层 ----
		TArray<double> OwnD, OwnDeg; OwnD.Init(-1.0, NN); OwnDeg.Init(0.0, NN);
		TArray<uint8> Raise; Raise.Init(0, NN);
		TArray<TArray<int32>> Want; Want.SetNum(NN);
		for (int32 n = 0; n < N; ++n)
		{
			if (!C.Active[n]) continue;
			if (C.Counted[n]) OwnD[n] = U[n].D;
			for (int32 k = 0; k < C.Nb[n].Num(); ++k) if (C.Nb[n][k] < N) OwnDeg[n] += C.Qw[n][k];
			Raise[n] = Cfg.bAdaptive && C.Event[n];
			if (Cfg.bProxy)
			{
				TArray<int32> Silent; double Nc, Na;
				Idem.Roster(n, C.T, Nc, Na, &Silent);
				for (int32 j : Silent) if (j != n && C.Rec(n, j).Known() && C.T - C.Rec(n, j).T <= TauMax) Want[n].Add(j);
			}
		}
		// 加性层载荷：running sum 与本轮份额各 Q 个 float；无 running sum 或 FODAC 只发 Q 个；定点变体每值 Bits/8 字节
		const int32 VB = Cfg.Bits > 0 ? (Cfg.Bits + 7) / 8 : 4;
		const int32 AddB = (Cfg.Mode == EAddMode::Fodac || !Cfg.bRS) ? Q * VB : Q * 2 * VB;
		const bool bRows = !Cfg.bMetricLevel && !Cfg.bPowerIter;
		const bool bOwnLink = bRows && (Cfg.Budget > 0 || C.bSizeLoss || Cfg.RowBits < 8);
		auto CoreBytes = [&](int32 j)
		{
			// 包头 4 + 加性层 + 4 条 TTL 记录（值 4 + 编号 1 + 时间戳 2）与纪元 2 + 任务层 + 代理认领（每条 4）
			return 4 + AddB + 30 + (Cfg.bMetricLevel ? 0 : C.TaskBytes[j]) + 4 * Idem.ClaimsValid(j, C.T) + (Cfg.bPowerIter ? 4 : 0);
		};
		// 字节预算：核心字段与本机名册项、本机邻接行必发，其余名册项（每项 6 B）与已知邻接行轮转填满预算
		TArray<uint8> SelR, SelRow;
		if (Cfg.Budget > 0)
		{
			SelR.Init(0, NN * N); SelRow.Init(0, NN * N);
			for (int32 j = 0; j <= N; ++j)
			{
				if (j < N && !C.Active[j]) continue;
				int32 Used = CoreBytes(j);
				if (j < N)
				{
					SelR[j * N + j] = 1; Used += 6;
					int32 Deg = 0; for (int32 q : C.Nb[j]) Deg += q < N;
					if (bRows) { SelRow[j * N + j] = 1; Used += 3 + 2 * Deg; }
				}
				const int32 M = bRows ? 2 * N : N;
				const int32 S0 = Cursor[j] % M;
				int32 Step = 0;
				for (int32 st = 0; st < M; ++st)
				{
					const int32 It = (S0 + st) % M, q = It % N;
					const bool bRow = It >= N;
					if (q == j) { Step = st + 1; continue; }
					int32 Sz = 0;
					if (!bRow) { if (Idem.RosterT[j * N + q] < -1e17) { Step = st + 1; continue; } Sz = 6; }
					else { const TSharedPtr<const FLinkRow>& Rw = LinkOwn.Rows[j * N + q]; if (!Rw.IsValid()) { Step = st + 1; continue; } Sz = FLinkState::RowSize(*Rw, LinkOwn.QBits); }
					if (Used + Sz > Cfg.Budget) break;
					(bRow ? SelRow : SelR)[j * N + q] = 1; Used += Sz; Step = st + 1;
				}
				Cursor[j] = (S0 + FMath::Max(Step, 1)) % M;
				SentBytes[j] = Used;
			}
		}
		Idem.Round(C, OwnD, OwnDeg, Raise, Want, Cfg.Budget > 0 ? &SelR : nullptr);

		// 幂迭代基线：接收邻居上一轮的 x_j，计算 (L x)_i（记录不超过 2 s）
		if (Cfg.bPowerIter)
		{
			for (int32 n = 0; n < N; ++n)
			{
				if (!C.Active[n]) continue;
				for (int32 k = 0; k < C.Nb[n].Num(); ++k)
				{
					const int32 j = C.Nb[n][k];
					if (j < N && C.Got[n][k] && PXJoined[j]) { RecvX[n * N + j] = PX[j]; RecvT[n * N + j] = C.T; }
				}
			}
			for (int32 n = 0; n < N; ++n)
			{
				if (!C.Active[n]) { PXJoined[n] = 0; continue; }
				if (!PXJoined[n]) { PX[n] = R.FRandRange(-1.0, 1.0); PXJoined[n] = 1; }
				double L = 0;
				for (int32 k = 0; k < C.Nb[n].Num(); ++k)
				{
					const int32 j = C.Nb[n][k];
					if (j < N && C.Active[j] && C.T - RecvT[n * N + j] <= 2.0) L += C.Qw[n][k] * (PX[n] - RecvX[n * N + j]);
				}
				LX[n] = L;
			}
		}

		// ---- 遗忘率 ----
		TArray<double> Gamma; Gamma.Init(GammaFixed, NN);
		for (int32 n = 0; n < NN; ++n)
		{
			if (!Part[n]) continue;
			if (Cfg.bAdaptive)
			{
				if (Idem.Epoch[n] > SeenEpoch[n]) { SeenEpoch[n] = Idem.Epoch[n]; BoostUntil[n] = C.T + Cfg.Tb; }
				Gamma[n] = C.T < BoostUntil[n] ? Cfg.GMax : Cfg.GMin;
			}
		}

		// ---- 注入向量（含代理注入）----
		TArray<double> In; In.Init(0.0, NN * Q);
		TArray<int32> NProxy; NProxy.Init(0, NN);
		TArray<double> ProxyKappa; ProxyKappa.Init(0.0, NN);
		TArray<TArray<int32>> ProxOf; ProxOf.SetNum(NN);
		for (int32 n = 0; n < N; ++n)
		{
			if (!C.Active[n]) continue;
			double* X = &In[n * Q];
			const double Cn = C.Counted[n] ? 1.0 : 0.0;
			const double Ln = Idem.Leader[n].Id == n ? 1.0 : 0.0;
			if (Cfg.bMetricLevel)
			{
				for (int32 m = 0; m < 6; ++m) X[m] = C.LegacyObs[n][m] * Cn;
				X[6] = Cn; X[7] = 1.0; X[8] = Ln; X[9] = C.T * Cn;
				continue;
			}
			const FEstPrim& P = U[n];
			// 定点变体：位置以地面站为原点（回转半径只依赖二阶中心矩，平移不变）
			const FVector2D O = Cfg.Bits > 0 ? FVector2D(C.BaseMast.X, C.BaseMast.Y) : FVector2D(0, 0);
			X[0] = P.V[0] * Cn; X[1] = P.V[1] * Cn; X[2] = P.V[2] * Cn; X[3] = P.S * Cn;
			X[4] = (P.P[0] - O.X) * Cn; X[5] = (P.P[1] - O.Y) * Cn; X[6] = (FMath::Square(P.P[0] - O.X) + FMath::Square(P.P[1] - O.Y)) * Cn; X[7] = P.D * Cn;
			X[8] = Cn; X[9] = 1.0; X[10] = Ln; X[11] = C.T * Cn;
			if (Cfg.MaskStd > 0 && Cn > 0)
			{
				const double Sg = Cfg.MaskStd, Rad = FMath::Sqrt(FMath::Square(P.P[0] - O.X) + FMath::Square(P.P[1] - O.Y));
				X[4] += Sg * Gauss(MaskR); X[5] += Sg * Gauss(MaskR); X[6] += 2.0 * Rad * Sg * Gauss(MaskR);
			}
			if (Cfg.bPowerIter) { X[12] = PX[n]; X[13] = PX[n] * PX[n]; X[14] = PX[n] * LX[n]; }
			if (!Cfg.bProxy) continue;
			double Nc, Na; TArray<int32> Silent; Idem.Roster(n, C.T, Nc, Na, &Silent);
			for (int32 j : Silent)
			{
				if (Idem.ClaimId[n * N + j] != n || C.T - Idem.ClaimT[n * N + j] > Idem.Ttl(n)) continue;
				const FEstRecord& Rc = C.Rec(n, j);
				if (!Rc.Known()) continue;
				const double Age = C.T - Rc.T;
				if (Age > TauMax) continue;
				FVector Vj = Rc.V, Pj = Rc.P;
				double Kap = 1.0;
				if (Cfg.bImpute)
				{
					if (Age <= TauKin) Pj = Rc.P + Rc.V * Age;
					else
					{
						// 容差类补全：同簇、同状态、记录新鲜的个体平均速度
						FVector Sum = FVector::ZeroVector; int32 Fresh = 0, All = 0;
						for (int32 l = 0; l < N; ++l)
						{
							const FEstRecord& Rl = C.Rec(n, l);
							if (l == j || !Rl.Known() || Rl.Group != Rc.Group || Rl.State != Rc.State) continue;
							All++;
							if (C.T - Rl.T <= TauFresh) { Sum += Rl.V; Fresh++; }
						}
						Kap = All ? (double)Fresh / All : 0.0;
						if (Fresh) Vj = Sum / Fresh;
						Pj = Rc.P + Vj * Age;
					}
				}
				X[0] += Vj.X; X[1] += Vj.Y; X[2] += Vj.Z; X[3] += Vj.Size();
				X[4] += Pj.X - O.X; X[5] += Pj.Y - O.Y; X[6] += FMath::Square(Pj.X - O.X) + FMath::Square(Pj.Y - O.Y); X[7] += Rc.D;
				X[8] += 1.0; X[11] += Rc.T;
				NProxy[n]++; ProxyKappa[n] += Kap;
				if (Cfg.bAttack) ProxOf[n].Add(j);
			}
		}
		Add.Round(C, false, Part, In, Gamma);
		if (Cfg.bAttack) AttackRound(C, Part, ProxOf, Gamma);

		// 幂迭代（Yang 等 2010）：ẋ = −k1·Ave(x) − k2·Lx − k3·(Ave(x²) − 1)·x，λ2 ≈ (k3/k2)(1 − Ave(x²))；
		// k2 = 1，k1 = k3 = 2·d̂max（d̂max 由幂等层的最大加权度记录给出），步长 0.15/d̂max；均值由加性层估计
		if (Cfg.bPowerIter)
		{
			for (int32 n = 0; n < N; ++n)
			{
				if (!C.Active[n]) continue;
				const double* Y = Add.Get(n);
				const double Cn = Y[9];
				double Mu = 0, M2 = 1;
				if (Cn > 1e-9) { Mu = Y[12] / Cn; M2 = Y[13] / Cn; }
				const double D = FMath::Max3(Idem.DMax[n].Id >= 0 ? -Idem.DMax[n].V : 0.0, OwnDeg[n], 1e-3);
				const double K3 = 2.0 * D;
				L2PI[n] = FMath::Clamp(K3 * (1.0 - M2), 0.0, 2.0 * D);
				if (Cfg.bRQ) L2PI[n] = Y[13] > 1e-9 ? FMath::Clamp(Y[14] / Y[13], 0.0, 2.0 * D) : 0.0;
				const double Dt = 0.15 / D;
				PX[n] = PX[n] - Dt * (K3 * Mu + LX[n] + K3 * (M2 - 1.0) * PX[n]);
			}
		}
		if (bOwnLink) LinkOwn.Round(C, RoundCount, Cfg.Budget > 0 ? &SelRow : nullptr);
		++RoundCount;

		// ---- 拓扑层：链路状态（各机邻接行按时间戳 LWW 合并，本地计算 λ2；由估计器组共享计算）----
		TArray<double> L2Hat; L2Hat.Init(0.0, N);
		if (!Cfg.bMetricLevel)
		{
			for (int32 n = 0; n < N; ++n)
			{
				if (!C.Active[n]) continue;
				double Nc, Na; Idem.Roster(n, C.T, Nc, Na, nullptr);
				const bool bSplit = Idem.CompCount(n, C.T, true, false) < Na - 0.5; // UAV 通信图不连通：λ2 = 0
				double L2v;
				if (Cfg.bPowerIter) L2v = L2PI[n];
				else if (bOwnLink) L2v = Cfg.bTtlRow ? LinkOwn.L2[n] : LinkOwn.L2NoTtl[n];
				else L2v = Cfg.bTtlRow ? C.L2Link[n] : C.L2LinkNoTtl[n];
				L2Hat[n] = bSplit ? 0.0 : L2v;
			}
		}

		// ---- 本地代入、特征与区间 ----
		const TArray<double> Sci0 = PrevSci;
		for (int32 n = 0; n < N; ++n)
		{
			FEstNodeOut& O = Out[n];
			O.bValid = C.Active[n] != 0;
			if (!O.bValid) continue;
			const double* Y = Add.Get(n);
			double Phi[6];
			double NComp = 1, Cov = 1, Aoi = 0;
			double Nc, Na; TArray<int32> Silent; Idem.Roster(n, C.T, Nc, Na, &Silent);
			if (Cfg.bMetricLevel)
			{
				const double Cs = Y[6];
				for (int32 m = 0; m < 6; ++m) Phi[m] = Cs > 1e-9 ? Clamp01(Y[m] / Cs) : C.LegacyObs[n][m];
				Aoi = Cs > 1e-9 ? C.T - Y[9] / Cs : 0.0;
			}
			else
			{
				const double Cs = Y[8];
				FVector MV; double MS, MR, MD; FVector2D MP;
				if (Cs > 1e-9) { MV = FVector(Y[0], Y[1], Y[2]) / Cs; MS = Y[3] / Cs; MP = FVector2D(Y[4], Y[5]) / Cs; MR = Y[6] / Cs; MD = Y[7] / Cs; Aoi = C.T - Y[11] / Cs; }
				else { const FEstPrim& P = U[n]; MV = FVector(P.V[0], P.V[1], P.V[2]); MS = P.S; MP = FVector2D(P.P[0], P.P[1]); MR = P.R; MD = P.D; }
				const double NCompC = FMath::Max(1.0, Idem.CompCount(n, C.T, false, true) + NProxy[n]);
				NComp = FMath::Max(1.0, Idem.CompCount(n, C.T, false, false));
				const double NHat = FMath::Max3(1.0, Nc, NCompC);
				Cov = FMath::Min(1.0, NCompC / NHat);
				const double MinD = Idem.MinD[n].Id >= 0 ? Idem.MinD[n].V : FarD;
				// 空间紧凑度的参考半径按实际参与平均的个体数（分量 + 代理）计，与 Rg 的统计口径一致
				EvalSci(Phi, MV, MS, MP, MR, MD, NCompC, MinD, NComp / FMath::Max(1.0, Nc), L2Hat[n], C.TaskEst[n], C.Weights);
				O.Dbg[0] = (float)L2Hat[n]; O.Dbg[1] = (float)Idem.CompCount(n, C.T, true, false); O.Dbg[2] = (float)Na; O.Dbg[3] = (float)(NComp / FMath::Max(1.0, Nc));
			}
			for (int32 m = 0; m < 6; ++m) O.Est[m] = O.Lo[m] = O.Hi[m] = (float)Phi[m];

			// 特征：分裂缺口、信息年龄、年龄×变化率、邻居分歧、补全缺口、沉默比例
			Rate[n] = 0.8 * Rate[n] + 0.2 * FMath::Abs(Phi[5] - Sci0[n]) / C.Tc;
			double Dis = 0;
			for (int32 k = 0; k < C.Nb[n].Num(); ++k)
			{
				const int32 j = C.Nb[n][k];
				if (j < N && C.Got[n][k] && Out[j].bValid) Dis = FMath::Max(Dis, FMath::Abs(Sci0[j] - Phi[5]));
			}
			const double Kap = Cfg.bImpute ? (U[n].Kappa + ProxyKappa[n]) / (1.0 + NProxy[n]) : C.UImp[n].Kappa; // 信息完备度特征（不参与点估计）
			const double F[6] = { 1.0 - Cov, FMath::Max(0.0, Aoi), FMath::Max(0.0, Aoi) * Rate[n], Dis, 1.0 - Kap, Silent.Num() / FMath::Max(1.0, Nc) };
			for (int32 k = 0; k < 6; ++k) O.Feat[k] = (float)F[k];
			if (Cfg.bIntervals && Calib)
			{
				for (int32 m = 0; m < 6; ++m)
				{
					double Ls = Calib->Theta[m][0];
					for (int32 k = 0; k < 6; ++k) Ls += Calib->Theta[m][k + 1] * F[k];
					const double Half = Calib->Q[m] * FMath::Exp(FMath::Clamp(Ls, -12.0, 2.0));
					O.Lo[m] = (float)Clamp01(Phi[m] - Half); O.Hi[m] = (float)Clamp01(Phi[m] + Half);
				}
			}
			PrevSci[n] = Phi[5];
			O.Bytes = Cfg.Budget > 0 ? (float)SentBytes[n]
				: (float)(CoreBytes(n) + 6 * Idem.RosterKnown(n) + (bRows ? (bOwnLink ? LinkOwn.KnownBytes(n) : C.RowBytes[n]) : 0));
			O.Aux = Idem.MinD[n].Id >= 0 ? (float)(C.T - Idem.MinD[n].T) : -1.f;
		}
	}

private:
	// ---- 加性层泄露的上界攻击（第四轮，审稿 Major 2）----
	// 用独热注入并行运行一份加性层（相同遗忘率、相同送达），得到每份份额对各个体注入值的真实混合系数 K_jq；
	// 每 20 s 随机俘获一架在役个体 a，记录 10 轮内收到的邻居份额（位置和 / 权重），已知 a 与其一跳邻居的位置，
	// 假设其余个体在窗口内静止，以岭回归（先验为 a 自身的质心估计）反解其余个体位置。实际攻击者不知道 K，故为上界。
	FMassLayer Coef;
	FRandomStream AttR, MaskR;
	double AttBlock = -1; int32 Att = -1;
	struct FAttObs { TArray<double> K; double Sx = 0, Sy = 0, Sw = 0; TArray<FVector2D> Pos; TArray<uint8> Known; };
	TArray<FAttObs> Obs;
	int32 ObsRounds = 0;

	void AttackRound(const FEstContext& C, const TArray<uint8>& Part, const TArray<TArray<int32>>& ProxOf, const TArray<double>& Gamma)
	{
		const int32 NN = N + 1;
		TArray<double> InC; InC.Init(0.0, NN * N);
		for (int32 n = 0; n < N; ++n)
		{
			if (!C.Active[n]) continue;
			if (C.Counted[n]) InC[n * N + n] = 1.0;
			for (int32 j : ProxOf[n]) InC[n * N + j] += 1.0;
		}
		Coef.Round(C, false, Part, InC, Gamma);

		const double Blk = FMath::FloorToDouble(C.T / 20.0);
		if (Blk != AttBlock)
		{
			AttBlock = Blk; Att = -1; Obs.Reset(); ObsRounds = 0;
			TArray<int32> Cand; for (int32 n = 0; n < N; ++n) if (C.Active[n] && C.Counted[n]) Cand.Add(n);
			if (Cand.Num() && C.T >= 30.0) Att = Cand[AttR.RandRange(0, Cand.Num() - 1)];
		}
		if (Att < 0) return;
		const int32 A = Att;
		if (!C.Active[A]) { Att = -1; return; }
		TArray<FVector2D> Pos; Pos.SetNum(N);
		for (int32 q = 0; q < N; ++q) Pos[q] = FVector2D(C.Pos[q].X, C.Pos[q].Y);
		TArray<uint8> Known; Known.Init(0, N); Known[A] = 1;
		for (int32 j : C.Nb[A]) if (j < N) Known[j] = 1;
		for (int32 k = 0; k < C.Nb[A].Num(); ++k)
		{
			const int32 j = C.Nb[A][k];
			if (j >= N || !C.Got[A][k] || !Part[j]) continue;
			const double Sw = Add.Share[j * Q + 8];
			if (Sw <= 1e-9) continue;
			FAttObs O; O.Sw = Sw; O.Sx = Add.Share[j * Q + 4]; O.Sy = Add.Share[j * Q + 5];
			O.K.SetNum(N); for (int32 q = 0; q < N; ++q) O.K[q] = Coef.Share[j * N + q];
			O.Pos = Pos; O.Known = Known;
			Obs.Add(MoveTemp(O));
		}
		if (++ObsRounds < 10) return;

		// 求解：未知量为最终时刻不在 a 一跳内的计入个体
		TArray<int32> Uk; TArray<int32> Col; Col.Init(-1, N);
		for (int32 q = 0; q < N; ++q) if (!Known[q] && C.Active[q] && C.Counted[q]) { Col[q] = Uk.Num(); Uk.Add(q); }
		const int32 M = Uk.Num();
		const double* Ya = Add.Get(A);
		const FVector2D Prior = Ya[8] > 1e-9 ? FVector2D(Ya[4] / Ya[8], Ya[5] / Ya[8]) : Pos[A];
		if (M > 0 && Obs.Num() > 0)
		{
			TArray<double> G; G.Init(0.0, M * M);
			TArray<double> Bx, By; Bx.Init(0.0, M); By.Init(0.0, M);
			for (const FAttObs& O : Obs)
			{
				double Rx = O.Sx, Ry = O.Sy;
				TArray<double> Row; Row.Init(0.0, M);
				for (int32 q = 0; q < N; ++q)
				{
					if (O.K[q] == 0.0) continue;
					if (Col[q] >= 0) Row[Col[q]] = O.K[q] / O.Sw;
					else { Rx -= O.K[q] * O.Pos[q].X; Ry -= O.K[q] * O.Pos[q].Y; } // 已知个体（或不计入者，按真实位置扣除：对攻击者有利）
				}
				Rx /= O.Sw; Ry /= O.Sw;
				for (int32 u = 0; u < M; ++u)
				{
					if (Row[u] == 0.0) continue;
					Bx[u] += Row[u] * Rx; By[u] += Row[u] * Ry;
					for (int32 v = 0; v < M; ++v) G[u * M + v] += Row[u] * Row[v];
				}
			}
			double Dmax = 0; for (int32 u = 0; u < M; ++u) Dmax = FMath::Max(Dmax, G[u * M + u]);
			const double Lam = 1e-3 * Dmax + 1e-12;
			for (int32 u = 0; u < M; ++u) { G[u * M + u] += Lam; Bx[u] += Lam * Prior.X; By[u] += Lam * Prior.Y; }
			// 高斯消元（对称正定）
			TArray<double> Gm = G;
			for (int32 c = 0; c < M; ++c)
			{
				const double Pv = Gm[c * M + c];
				for (int32 r = c + 1; r < M; ++r)
				{
					const double F = Gm[r * M + c] / Pv;
					if (F == 0.0) continue;
					for (int32 v = c; v < M; ++v) Gm[r * M + v] -= F * Gm[c * M + v];
					Bx[r] -= F * Bx[c]; By[r] -= F * By[c];
				}
			}
			TArray<double> X, Yv; X.Init(0.0, M); Yv.Init(0.0, M);
			for (int32 r = M - 1; r >= 0; --r)
			{
				double Sx = Bx[r], Sy = By[r];
				for (int32 v = r + 1; v < M; ++v) { Sx -= Gm[r * M + v] * X[v]; Sy -= Gm[r * M + v] * Yv[v]; }
				X[r] = Sx / Gm[r * M + r]; Yv[r] = Sy / Gm[r * M + r];
			}
			// 一跳之外、与 a 连通的个体（UAV 通信图，BFS 跳数）
			TArray<int32> Hop; Hop.Init(-1, N); Hop[A] = 0;
			TArray<int32> Qu; Qu.Add(A);
			for (int32 h = 0; h < Qu.Num(); ++h)
				for (int32 j : C.Nb[Qu[h]]) if (j < N && C.Active[j] && Hop[j] < 0) { Hop[j] = Hop[Qu[h]] + 1; Qu.Add(j); }
			for (int32 u = 0; u < M; ++u)
			{
				const int32 q = Uk[u];
				const double Eo = FVector2D::Distance(FVector2D(X[u], Yv[u]), Pos[q]);
				const double Ec = FVector2D::Distance(Prior, Pos[q]);
				Extra.Add(FString::Printf(TEXT("%.2f,%s,%d,%d,%d,%.1f,%.1f,%d\n"), C.T, *Name, A, q, Hop[q], Eo, Ec, Obs.Num()));
			}
		}
		Att = -1; Obs.Reset();
	}

	int32 N = 0, Q = 12, RoundCount = 0;
	FLinkState LinkOwn;                 // 字节预算变体自有的链路状态层
	TArray<int32> Cursor, SentBytes;
	TArray<double> PX, RecvX, RecvT, L2PI, LX; // 幂迭代状态
	TArray<uint8> PXJoined;
	FMassLayer Add;
	FIdemLayer Idem;
	TArray<double> PrevSci, Rate, BoostUntil, Steps;
	TArray<int32> SeenEpoch;
	FRandomStream R;
};

// ============================================================================
// B0：现有估计器（指标层平均 + 锚定），在共享丢包实现上重放
// ============================================================================

class FLegacyEstimator : public FSwarmEstimator
{
public:
	double Anchor = 0.15;
	FLegacyEstimator(double InAnchor = 0.15) : Anchor(InAnchor) { Name = InAnchor == 0.15 ? FString(TEXT("Legacy")) : FString::Printf(TEXT("Legacy-a%g"), InAnchor); }
	virtual void Reset(int32 InN, uint32 Seed) override { N = InN; Out.Init(FEstNodeOut(), N); X.Init(FCohesion(), N); }
	virtual void Round(const FEstContext& C) override
	{
		TArray<FCohesion> Next = X;
		for (int32 i = 0; i < N; ++i)
		{
			Out[i].bValid = C.Active[i] != 0;
			if (!C.Active[i]) continue;
			int32 Deg = 0; for (int32 j : C.Nb[i]) Deg += j < N;
			const double Eps = 1.0 / (Deg + 2.0);
			for (int32 m = 0; m < 6; ++m)
			{
				double Acc = 0;
				for (int32 k = 0; k < C.Nb[i].Num(); ++k) { const int32 j = C.Nb[i][k]; if (j < N && C.Got[i][k]) Acc += X[j][m] - X[i][m]; }
				Next[i][m] = (float)Clamp01(X[i][m] + Eps * Acc + Anchor * (C.LegacyObs[i][m] - X[i][m]));
			}
		}
		X = Next;
		for (int32 i = 0; i < N; ++i) if (Out[i].bValid) { for (int32 m = 0; m < 6; ++m) Out[i].Est[m] = Out[i].Lo[m] = Out[i].Hi[m] = X[i][m]; Out[i].Bytes = 4 + 6 * 2; }
	}
private:
	int32 N = 0;
	TArray<FCohesion> X;
};

// ============================================================================
// B4 全状态泛洪（每机持有全体状态表，本地按真值公式计算）/ B5 地面站集中式
// ============================================================================

class FFloodEstimator : public FSwarmEstimator
{
public:
	bool bCentral = false;
	int32 Budget = 0; // >0：每包字节预算，状态表按轮转子集发送（本机表项必发）
	bool bQ16 = false; // 位置、速度、最近邻距离按 16 位定点量化后再参与计算（与字节口径一致）
	static constexpr int32 EntryBytes = 18; // 编号 1 + 位置 3×2 + 速度 3×2 + 最近邻距离 2 + 状态 1 + 时间戳 2（16 位量化）
	FFloodEstimator(bool bInCentral, int32 InBudget = 0) : bCentral(bInCentral), Budget(InBudget)
	{
		Name = bInCentral ? TEXT("Central") : (Budget > 0 ? FString::Printf(TEXT("Flood-B%d"), Budget) : TEXT("Flooding"));
	}

	virtual void Reset(int32 InN, uint32 Seed) override
	{
		N = InN;
		Out.Init(FEstNodeOut(), N);
		Tab.Init(FEstRecord(), (N + 1) * N); Stat.Init(0, (N + 1) * N);
		Topo.Init(FVector2D(1, 0), N + 1);
		Down.Init(FCohesion(), N + 1); DownT.Init(-1e18, N + 1);
		Cursor.Init(0, N + 1); Sel.Init(0, (N + 1) * N);
		R.Initialize((int32)(Seed ^ (bCentral ? 0xC3u : 0xF1u)));
		Rounds = 0;
	}

	virtual void Round(const FEstContext& C) override
	{
		// 本机表项刷新
		for (int32 n = 0; n < N; ++n)
		{
			if (!C.Active[n]) continue;
			FEstRecord& Me = Tab[n * N + n];
			const FEstPrim& P = C.UPlain[n];
			Me.T = C.T; Me.P = C.Pos[n]; Me.V = FVector(P.V[0], P.V[1], P.V[2]); Me.D = P.D; Me.bCounted = C.Counted[n] != 0; Me.bRelay = C.Relay[n] != 0;
			if (bQ16)
			{
				// 位置 ±16384（步长 0.5）、速度 ±128（步长 1/256）、距离 0–6553.5（步长 0.1），以地面站为原点
				auto Qz = [](double V, double S) { return FMath::RoundToDouble(V / S) * S; };
				const FVector Rel = Me.P - C.BaseMast;
				Me.P = C.BaseMast + FVector(Qz(Rel.X, 0.5), Qz(Rel.Y, 0.5), Qz(Rel.Z, 0.5));
				Me.V = FVector(Qz(Me.V.X, 1.0 / 256), Qz(Me.V.Y, 1.0 / 256), Qz(Me.V.Z, 1.0 / 256));
				Me.D = Qz(Me.D, 0.1);
			}
			Stat[n * N + n] = C.Counted[n] ? 2 : 1;
		}
		for (int32 j = 0; j < N; ++j) if (C.Landed[j]) { Tab[N * N + j].T = C.T; Stat[N * N + j] = 0; }
		if (Budget > 0)
		{
			const int32 Cap = FMath::Max(1, (Budget - 4) / EntryBytes);
			for (int32 j = 0; j <= N; ++j)
			{
				for (int32 q = 0; q < N; ++q) Sel[j * N + q] = 0;
				if (j < N && !C.Active[j]) continue;
				int32 Cnt = 0;
				if (j < N) { Sel[j * N + j] = 1; Cnt = 1; }
				const int32 S0 = Cursor[j] % N;
				int32 Step = 0;
				for (int32 st = 0; st < N && Cnt < Cap; ++st)
				{
					const int32 q = (S0 + st) % N;
					Step = st + 1;
					if (q == j || !Tab[j * N + q].Known()) continue;
					Sel[j * N + q] = 1; ++Cnt;
				}
				Cursor[j] = (S0 + FMath::Max(Step, 1)) % N;
			}
		}
		// 合并邻居的整张表（按时间戳取新）
		const TArray<FEstRecord> T0 = Tab; const TArray<uint8> S0 = Stat;
		for (int32 n = 0; n <= N; ++n)
		{
			if (n < N && !C.Active[n]) continue;
			for (int32 k = 0; k < C.Nb[n].Num(); ++k)
			{
				const int32 j = C.Nb[n][k];
				if (!C.Got[n][k]) continue;
				for (int32 q = 0; q < N; ++q)
				{
					if (Budget > 0 && !Sel[j * N + q]) continue;
					if (T0[j * N + q].T > Tab[n * N + q].T) { Tab[n * N + q] = T0[j * N + q]; Stat[n * N + q] = S0[j * N + q]; }
				}
			}
		}
		++Rounds;
		for (int32 n = 0; n < N; ++n)
		{
			if (!C.Active[n]) continue;
			int32 K = 0;
			for (int32 q = 0; q < N; ++q) K += Budget > 0 ? Sel[n * N + q] : Tab[n * N + q].Known();
			Out[n].Bytes = (float)(4 + EntryBytes * K + (bCentral ? 14 : 0));
		}
		if (bCentral)
		{
			FCohesion Base; Evaluate(C, N, Base);
			const TArray<FCohesion> D0 = Down; const TArray<double> DT0 = DownT;
			Down[N] = Base; DownT[N] = C.T;
			for (int32 n = 0; n < N; ++n)
			{
				if (!C.Active[n]) continue;
				for (int32 k = 0; k < C.Nb[n].Num(); ++k)
				{
					const int32 j = C.Nb[n][k];
					if (C.Got[n][k] && DT0[j] > DownT[n]) { Down[n] = D0[j]; DownT[n] = DT0[j]; }
				}
			}
			for (int32 n = 0; n < N; ++n)
			{
				Out[n].bValid = C.Active[n] != 0;
				if (Out[n].bValid) for (int32 m = 0; m < 6; ++m) Out[n].Est[m] = Out[n].Lo[m] = Out[n].Hi[m] = Down[n][m];
			}
			return;
		}
		for (int32 n = 0; n < N; ++n)
		{
			Out[n].bValid = C.Active[n] != 0;
			if (!Out[n].bValid) continue;
			FCohesion Phi; Evaluate(C, n, Phi);
			for (int32 m = 0; m < 6; ++m) Out[n].Est[m] = Out[n].Lo[m] = Out[n].Hi[m] = Phi[m];
		}
	}

private:
	int32 N = 0, Rounds = 0;
	TArray<FEstRecord> Tab;
	TArray<uint8> Stat;
	TArray<FVector2D> Topo; // 缓存（巨分量占比, λ2）
	TArray<FCohesion> Down; TArray<double> DownT;
	TArray<int32> Cursor; TArray<uint8> Sel;
	FRandomStream R;

	void Evaluate(const FEstContext& C, int32 n, FCohesion& Res)
	{
		TArray<int32> S, A; TArray<FVector> Pp;
		Pp.SetNum(N);
		int32 NRoster = 0, NAll = 0; // 名册计入个体（不过期），作巨分量占比分母
		for (int32 j = 0; j < N; ++j)
		{
			const FEstRecord& Rc = Tab[n * N + j];
			if (!Rc.Known() || Stat[n * N + j] == 0) continue;
			NRoster += Stat[n * N + j] == 2; ++NAll;
			const double Age = C.T - Rc.T;
			if (Age > TauDead) continue;
			Pp[j] = Age <= TauKin ? Rc.P + Rc.V * Age : Rc.P;
			A.Add(j);
			if (Stat[n * N + j] == 2) S.Add(j);
		}
		FVector MV = FVector::ZeroVector; double MS = 0, MR = 0, MD = 0, MinD = FarD; FVector2D MP(0, 0);
		for (int32 j : S)
		{
			const FEstRecord& Rc = Tab[n * N + j];
			MV += Rc.V; MS += Rc.V.Size(); MP += FVector2D(Pp[j].X, Pp[j].Y); MR += FMath::Square(Pp[j].X) + FMath::Square(Pp[j].Y);
			MD += Rc.D; MinD = FMath::Min(MinD, Rc.D);
		}
		const double Ns = FMath::Max(1, S.Num());
		MV /= Ns; MS /= Ns; MP /= Ns; MR /= Ns; MD /= Ns;
		// 拓扑：按位置表重建通信图（每 4 轮更新一次，按编号错开）
		if ((Rounds + n) % 4 == 0)
		{
			const int32 Na = A.Num();
			TArray<TArray<int32>> Adj, AdjU; TArray<TArray<double>> W, WU;
			Adj.SetNum(Na + 1); AdjU.SetNum(Na); W.SetNum(Na + 1); WU.SetNum(Na);
			for (int32 a = 0; a < Na; ++a)
			{
				for (int32 b = a + 1; b < Na; ++b)
				{
					const double Qm = ModelQ(Pp[A[a]], Tab[n * N + A[a]].bRelay, Pp[A[b]], Tab[n * N + A[b]].bRelay, C.RangeScale);
					if (Qm <= 0) continue;
					Adj[a].Add(b); Adj[b].Add(a); W[a].Add(Qm); W[b].Add(Qm);
					AdjU[a].Add(b); AdjU[b].Add(a); WU[a].Add(Qm); WU[b].Add(Qm);
				}
				const double D = FVector::Dist(Pp[A[a]], C.BaseMast);
				if (D < 3200 && 1 - FMath::Square(D / 3200) >= 0.12) { Adj[a].Add(Na); Adj[Na].Add(a); W[a].Add(1); W[Na].Add(1); }
			}
			auto Giant = [&](const TArray<TArray<int32>>& G, int32 NUav) -> int32
			{
				TArray<int32> Comp; Comp.Init(-1, G.Num()); int32 Best = 0;
				for (int32 s = 0; s < G.Num(); ++s)
				{
					if (Comp[s] >= 0) continue;
					TArray<int32> St = { s }; Comp[s] = s; int32 Sz = 0;
					while (St.Num()) { const int32 c = St.Pop(); Sz += c < NUav; for (int32 t : G[c]) if (Comp[t] < 0) { Comp[t] = s; St.Push(t); } }
					Best = FMath::Max(Best, Sz);
				}
				return Best;
			};
			const int32 GiantAll = Giant(Adj, Na);
			const bool bConnU = Na > 1 && Na == NAll && Giant(AdjU, Na) == Na;
			Topo[n] = FVector2D(Na ? (double)GiantAll / FMath::Max(Ns, (double)NRoster) : 0.0, bConnU ? Lambda2Chol(AdjU, WU) : 0.0);
		}
		double Phi[6];
		EvalSci(Phi, MV, MS, MP, MR, MD, S.Num(), MinD, Topo[n].X, Topo[n].Y, C.TaskEst[n], C.Weights);
		for (int32 m = 0; m < 6; ++m) Res[m] = (float)Phi[m];
	}
};

// ============================================================================
// 估计器组
// ============================================================================

FEstimatorBank::FEstimatorBank()
{
	auto Stat = [&](const TCHAR* Name, TFunctionRef<void(FStatConfig&)> Edit)
	{
		FStatConfig Cfg; Edit(Cfg);
		Methods.Add(MakeShared<FStatEstimator>(Name, Cfg, &Calib));
	};
	Methods.Add(MakeShared<FLegacyEstimator>());
	Stat(TEXT("FODAC"), [](FStatConfig& c) { c.Mode = EAddMode::Fodac; c.bRS = false; c.bAdaptive = false; c.bProxy = false; });
	Stat(TEXT("PushSum"), [](FStatConfig& c) { c.Mode = EAddMode::Restart; c.bRS = false; c.bAdaptive = false; c.bProxy = false; });
	Methods.Add(MakeShared<FFloodEstimator>(false));
	Methods.Add(MakeShared<FFloodEstimator>(true));
	Stat(TEXT("AMDE"), [](FStatConfig& c) { c.bIntervals = true; });
	Stat(TEXT("AMDE-ML"), [](FStatConfig& c) { c.bMetricLevel = true; c.bProxy = false; });
	Stat(TEXT("AMDE-noRS"), [](FStatConfig& c) { c.bRS = false; });
	Stat(TEXT("AMDE-noLeak"), [](FStatConfig& c) { c.Mode = EAddMode::Restart; c.bAdaptive = false; });
	Stat(TEXT("AMDE-fixedG"), [](FStatConfig& c) { c.bAdaptive = false; });
	Stat(TEXT("AMDE-noTTL"), [](FStatConfig& c) { c.bTtl = false; c.bTtlRow = false; });
	Stat(TEXT("AMDE+Impute"), [](FStatConfig& c) { c.bImpute = true; });
	Stat(TEXT("AMDE-noProxy"), [](FStatConfig& c) { c.bProxy = false; });
	// ---- 审稿意见补充实验 ----
	// 基线隔离：FODAC / PushSum 加上与 AMDE 相同的代理注入；noTTL 拆为“记录不过期”与“链路行不过期”
	Stat(TEXT("FODAC+P"), [](FStatConfig& c) { c.Mode = EAddMode::Fodac; c.bRS = false; c.bAdaptive = false; });
	Stat(TEXT("PushSum+P"), [](FStatConfig& c) { c.Mode = EAddMode::Restart; c.bRS = false; c.bAdaptive = false; });
	Stat(TEXT("AMDE-noTTLrec"), [](FStatConfig& c) { c.bTtl = false; c.bTtlRow = true; });
	Stat(TEXT("AMDE-noTTLrow"), [](FStatConfig& c) { c.bTtlRow = false; });
	// 拓扑层基线：分布式幂迭代估计 λ2（不需要链路状态行）
	Stat(TEXT("AMDE-PI"), [](FStatConfig& c) { c.bPowerIter = true; });
	// 字节预算：AMDE（名册与链路行轮转）与截断泛洪（状态表轮转）
	for (int32 B : { 256, 512, 1024 })
	{
		Stat(*FString::Printf(TEXT("AMDE-B%d"), B), [B](FStatConfig& c) { c.Budget = B; });
		Methods.Add(MakeShared<FFloodEstimator>(false, B));
	}
	// 超参数敏感性（一次只改一个）
	Stat(TEXT("AMDE-gmin0.01"), [](FStatConfig& c) { c.GMin = 0.01; });
	Stat(TEXT("AMDE-gmin0.1"), [](FStatConfig& c) { c.GMin = 0.10; });
	Stat(TEXT("AMDE-gmax0.15"), [](FStatConfig& c) { c.GMax = 0.15; });
	Stat(TEXT("AMDE-gmax0.6"), [](FStatConfig& c) { c.GMax = 0.60; });
	Stat(TEXT("AMDE-Tb3"), [](FStatConfig& c) { c.Tb = 3.0; });
	Stat(TEXT("AMDE-Tb12"), [](FStatConfig& c) { c.Tb = 12.0; });
	Stat(TEXT("AMDE-ttl2"), [](FStatConfig& c) { c.TtlK = 2.0; });
	Stat(TEXT("AMDE-ttl5"), [](FStatConfig& c) { c.TtlK = 5.0; });
	// ---- 第二轮审稿补充 ----
	// 基线等预算调参网格（选择种子 1–5 选参，6–20 报告）
	for (double G : { 0.5, 1.0 }) for (double Lk : { 0.0, 0.02, 0.1 })
	{
		if (G == 1.0 && Lk == 0.0) continue;
		Stat(*FString::Printf(TEXT("FODAC-k%g-l%g"), G, Lk), [G, Lk](FStatConfig& c) { c.Mode = EAddMode::Fodac; c.bRS = false; c.bAdaptive = false; c.bProxy = false; c.FGain = G; c.FLeak = Lk; });
	}
	for (double Pd : { 5.0, 10.0, 40.0 })
		Stat(*FString::Printf(TEXT("PushSum-T%g"), Pd), [Pd](FStatConfig& c) { c.Mode = EAddMode::Restart; c.bRS = false; c.bAdaptive = false; c.bProxy = false; c.Period = Pd; });
	for (double An : { 0.05, 0.3, 0.5 }) Methods.Add(MakeShared<FLegacyEstimator>(An));
	// 拓扑层：幂迭代 + Rayleigh 商读出
	Stat(TEXT("AMDE-RQ"), [](FStatConfig& c) { c.bPowerIter = true; c.bRQ = true; });
	// 统一量化口径：加性层 16 / 24 位定点；泛洪 16 位量化参与计算
	Stat(TEXT("AMDE-q16"), [](FStatConfig& c) { c.Bits = 16; });
	Stat(TEXT("AMDE-q24"), [](FStatConfig& c) { c.Bits = 24; });
	{ TSharedPtr<FFloodEstimator> F = MakeShared<FFloodEstimator>(false); F->bQ16 = true; F->Name = TEXT("Flood-q16"); Methods.Add(F); }
	// 链路行质量粗量化（2 位）：降低泄露的代价
	Stat(TEXT("AMDE-row2b"), [](FStatConfig& c) { c.RowBits = 2; });
	// ---- 第三轮审稿补充：次序统计量记录的源新鲜度合并已设为默认（所有统计量层方法共用）；消融：恢复原 TTL 最小值合并 ----
	Stat(TEXT("AMDE-noFresh"), [](FStatConfig& c) { c.bFresh = false; });
	Stat(TEXT("AMDE-PI-noFresh"), [](FStatConfig& c) { c.bPowerIter = true; c.bFresh = false; });
	// ---- 第四轮：TTL 年龄来源改为领导者记录；幂迭代层 + 名册轮转字节预算（受限信道） ----
	Stat(TEXT("AMDE-ttlL"), [](FStatConfig& c) { c.TtlSrc = 1; });
	Stat(TEXT("AMDE-PI-ttlL"), [](FStatConfig& c) { c.bPowerIter = true; c.TtlSrc = 1; });
	Stat(TEXT("AMDE-noFresh-ttlL"), [](FStatConfig& c) { c.bFresh = false; c.TtlSrc = 1; });
	Stat(TEXT("AMDE-ttlR"), [](FStatConfig& c) { c.TtlSrc = 2; });
	Stat(TEXT("AMDE-PI-ttlR"), [](FStatConfig& c) { c.bPowerIter = true; c.TtlSrc = 2; });
	for (int32 B : { 192, 256 })
		Stat(*FString::Printf(TEXT("AMDE-PI-B%d"), B), [B](FStatConfig& c) { c.bPowerIter = true; c.Budget = B; });
	Stat(TEXT("AMDE-atk"), [](FStatConfig& c) { c.bAttack = true; });
	Stat(TEXT("AMDE-atk-m1000"), [](FStatConfig& c) { c.bAttack = true; c.MaskStd = 1000.0; });
	Stat(TEXT("AMDE-atk-m3000"), [](FStatConfig& c) { c.bAttack = true; c.MaskStd = 3000.0; });
	Link = MakeShared<FLinkState>();
	Summary.SetNum(Methods.Num());
}

FEstimatorBank::~FEstimatorBank() { StopLog(); }

int32 FEstimatorBank::Find(const FString& Name) const
{
	return Methods.IndexOfByPredicate([&](const TSharedPtr<FSwarmEstimator>& E) { return E->Name.Equals(Name, ESearchCase::IgnoreCase); });
}

void FEstimatorBank::Reset(int32 N, uint32 Seed)
{
	Rng.Initialize((int32)(Seed * 2654435761u + 17u));
	SizeRng.Initialize((int32)(Seed * 40503u + 911u));
	for (const TSharedPtr<FSwarmEstimator>& E : Methods) E->Reset(N, Seed);
	Summary.Init(FEstSummary(), Methods.Num());
	C = FEstContext();
	C.N = N;
	C.Table.Init(FEstRecord(), N * N);
	C.L2Link.Init(0.0, N); C.L2LinkNoTtl.Init(0.0, N);
	Link->Reset(N); GeState.Reset();
	PrevFault.Init(0, N); PrevNb.Reset(); PrevNb.SetNum(N); PrevD.Init(FarD, N);
	T = 0; Rounds = 0; LastEventTime = -1e9;
}

void FEstimatorBank::BuildContext(const ASwarmManager& M)
{
	const int32 N = M.Uavs.Num();
	if (C.N != N || C.Table.Num() != N * N) Reset(N, 0);
	C.T = M.SimTime; C.Tc = 0.5;
	C.RangeScale = M.CommRangeScale;
	C.bSizeLoss = SizeBer > 0 || MacRate > 0;
	C.Truth = M.Truth;
	for (int32 m = 0; m < 5; ++m) C.Weights[m] = M.Weights[m];
	C.BaseMast = M.BasePosM() + FVector(-90, 40, 330);
	C.Active.Init(0, N); C.Counted.Init(0, N); C.Landed.Init(0, N); C.Relay.Init(0, N); C.Pos.SetNum(N);
	for (int32 i = 0; i < N; ++i)
	{
		const FUavSim& U = M.Uavs[i];
		C.Active[i] = U.IsActive();
		C.Counted[i] = U.IsActive() && U.State != EUavState::Assemble;
		C.Landed[i] = U.State == EUavState::Landed;
		C.Relay[i] = U.Role == EUavRole::Relay && !U.bCommFault;
		C.Pos[i] = U.Pos;
	}

	// 通信图（含地面站节点 N）与本轮送达结果：所有方法共用同一组随机实现
	C.Nb.Reset(); C.Nb.SetNum(N + 1); C.Qw.Reset(); C.Qw.SetNum(N + 1);
	for (const FCommLink& L : M.Links)
	{
		const int32 A = L.A, B = L.B < 0 ? N : L.B;
		if (A < 0 || A >= N || !C.Active[A] || (B < N && !C.Active[B])) continue;
		C.Nb[A].Add(B); C.Qw[A].Add(L.Q); C.Nb[B].Add(A); C.Qw[B].Add(L.Q);
	}
	C.Got.Reset(); C.Got.SetNum(N + 1);
	for (int32 i = 0; i <= N; ++i)
	{
		C.Got[i].Init(0, C.Nb[i].Num());
		for (int32 k = 0; k < C.Nb[i].Num(); ++k)
		{
			const int32 j = C.Nb[i][k];
			const double Coop = j < N && M.Uavs[j].Strategy != EStrategy::Cooperate ? 0.5 : 1.0;
			double P = C.Qw[i][k] * Coop * CommScale;
			if (LossModel == 1)
			{
				uint8& Bad = GeState.FindOrAdd((int64)i * 4096 + j);
				const float Ru = Rng.FRand();
				Bad = Bad ? (Ru < GeB2G ? 0 : 1) : (Ru < GeG2B ? 1 : 0);
				if (Bad) P *= GeBad;
			}
			C.Got[i][k] = Rng.FRand() < P;
		}
	}

	// 在役 UAV 通信图的连通分量个数与最大分量的跳数直径（记录用，供分析混合时间）
	{
		TArray<int32> Comp; Comp.Init(-1, N);
		int32 NC = 0, BestC = -1, BestSz = 0;
		for (int32 s0 = 0; s0 < N; ++s0)
		{
			if (!C.Active[s0] || Comp[s0] >= 0) continue;
			TArray<int32> St = { s0 }; Comp[s0] = NC; int32 Sz = 0;
			while (St.Num()) { const int32 u = St.Pop(); ++Sz; for (int32 v : C.Nb[u]) if (v < N && Comp[v] < 0) { Comp[v] = NC; St.Push(v); } }
			if (Sz > BestSz) { BestSz = Sz; BestC = NC; }
			++NC;
		}
		int32 Diam = 0;
		for (int32 s0 = 0; s0 < N; ++s0)
		{
			if (Comp[s0] != BestC || BestC < 0) continue;
			TArray<int32> Dist; Dist.Init(-1, N); Dist[s0] = 0;
			TArray<int32> Qu = { s0 };
			for (int32 h = 0; h < Qu.Num(); ++h)
			{
				const int32 u = Qu[h];
				for (int32 v : C.Nb[u]) if (v < N && Dist[v] < 0) { Dist[v] = Dist[u] + 1; Diam = FMath::Max(Diam, Dist[v]); Qu.Add(v); }
			}
		}
		C.Diam = Diam; C.NComp = NC;
	}

	// 邻居表：只有收到广播才更新（共享，所有方法看到同样的不完备信息）
	for (int32 i = 0; i < N; ++i)
	{
		if (!C.Active[i]) continue;
		for (int32 k = 0; k < C.Nb[i].Num(); ++k)
		{
			const int32 j = C.Nb[i][k];
			if (j >= N || !C.Got[i][k]) continue;
			const FUavSim& Uj = M.Uavs[j];
			FEstRecord& Rc = C.Table[i * N + j];
			Rc.T = C.T; Rc.P = Uj.Pos; Rc.V = MetricVelocity(Uj); Rc.D = PrevD[j]; Rc.Group = Uj.Group; Rc.State = (uint8)Uj.State;
			Rc.bCounted = C.Counted[j] != 0; Rc.bRelay = C.Relay[j] != 0;
		}
	}

	// 本地原语：自身状态精确；最近邻距离 = 机载感知（RSense 内精确）∪ 邻居表（新鲜 / 外推 / 容差类补全）
	C.UPlain.SetNum(N); C.UImp.SetNum(N);
	for (int32 i = 0; i < N; ++i)
	{
		FEstPrim P;
		const FVector V = MetricVelocity(M.Uavs[i]);
		P.V[0] = V.X; P.V[1] = V.Y; P.V[2] = V.Z; P.S = V.Size();
		P.P[0] = C.Pos[i].X; P.P[1] = C.Pos[i].Y; P.R = FMath::Square(C.Pos[i].X) + FMath::Square(C.Pos[i].Y);
		FEstPrim Pi = P;
		double DPlain = FarD, DImp = FarD, KapSum = 0; int32 KapN = 0;
		if (C.Active[i])
		{
			// 容差类（同簇、同状态）新鲜记录的平均速度
			TMap<int32, FVector> ClsSum; TMap<int32, int32> ClsFresh, ClsAll;
			for (int32 l = 0; l < N; ++l)
			{
				const FEstRecord& Rl = C.Rec(i, l);
				if (l == i || !Rl.Known()) continue;
				const int32 Key = Rl.Group * 16 + Rl.State;
				ClsAll.FindOrAdd(Key)++;
				if (C.T - Rl.T <= TauFresh) { ClsSum.FindOrAdd(Key) += Rl.V; ClsFresh.FindOrAdd(Key)++; }
			}
			for (int32 j = 0; j < N; ++j)
			{
				if (j == i) continue;
				const double TrueD = FVector::Dist(C.Pos[i], C.Pos[j]);
				if (C.Counted[j] && TrueD <= RSense) { DPlain = FMath::Min(DPlain, TrueD); DImp = FMath::Min(DImp, TrueD); continue; }
				const FEstRecord& Rc = C.Rec(i, j);
				if (!Rc.Known() || !Rc.bCounted) continue;
				const double Age = C.T - Rc.T;
				if (Age <= TauFresh)
				{
					const double D = FVector::Dist(C.Pos[i], Rc.P);
					if (D > RSense) DPlain = FMath::Min(DPlain, D); // 感知范围内未见到即说明对方已不在该处
				}
				FVector Pj;
				if (Age <= TauKin) Pj = Rc.P + Rc.V * Age;
				else if (Age <= TauMax)
				{
					const int32 Key = Rc.Group * 16 + Rc.State;
					const int32 Fresh = ClsFresh.FindRef(Key), All = ClsAll.FindRef(Key);
					const FVector Vc = Fresh ? ClsSum.FindRef(Key) / Fresh : Rc.V;
					Pj = Rc.P + Vc * Age;
					KapSum += All ? (double)Fresh / All : 0.0; KapN++;
				}
				else continue;
				const double D = FVector::Dist(C.Pos[i], Pj);
				if (D > RSense) DImp = FMath::Min(DImp, D);
			}
		}
		P.D = DPlain; Pi.D = DImp; Pi.Kappa = KapN ? KapSum / KapN : 1.0;
		C.UPlain[i] = P; C.UImp[i] = Pi;
	}
	for (int32 i = 0; i < N; ++i) PrevD[i] = C.UImp[i].D;

	// 链路状态层（共享，不限字节）：所有统计量层方法共用（只依赖共享的送达结果）
	Link->Round(C, Rounds, nullptr);
	C.L2Link = Link->L2; C.L2LinkNoTtl = Link->L2NoTtl;
	C.RowBytes.Init(0, N + 1);
	for (int32 n = 0; n <= N; ++n) C.RowBytes[n] = Link->KnownBytes(n);

	// 指标层局部观测（现有估计器）
	C.LegacyObs.SetNum(N);
	for (int32 i = 0; i < N; ++i) C.LegacyObs[i] = M.Uavs[i].Obs;

	// 事件检测：自身故障出现、邻居集合剧变、原邻居迫降
	C.Event.Init(0, N);
	for (int32 i = 0; i < N; ++i)
	{
		const FUavSim& U = M.Uavs[i];
		const uint8 Fault = (U.bActuatorFault ? 1 : 0) | (U.bCommFault ? 2 : 0);
		TArray<int32> NbU; for (int32 j : C.Nb[i]) if (j < N) NbU.Add(j);
		if (C.Active[i])
		{
			bool bEv = (Fault & ~PrevFault[i]) != 0;
			int32 Inter = 0; for (int32 j : NbU) Inter += PrevNb[i].Contains(j);
			const int32 Uni = NbU.Num() + PrevNb[i].Num() - Inter;
			if (PrevNb[i].Num() >= 2 && Uni > 0 && 1.0 - (double)Inter / Uni > 0.5) bEv = true;
			for (int32 j : PrevNb[i]) if (M.Uavs[j].State == EUavState::ForcedLanding) bEv = true;
			C.Event[i] = bEv;
		}
		PrevFault[i] = Fault; PrevNb[i] = NbU;
	}

	// 任务层：线索数由地面站发布并经网络传播（只知道存在，不知道位置与需求）；
	// 估计 = 已知任务点完成量 / (已知需求 + 未定位线索数 × 期望需求)
	const double MeanDemand = (1.0 + (M.FleetSize < 16 ? 2 : 3)) * 0.5;
	int32 ActiveCues = 0; for (const FSite& St : M.Sites) ActiveCues += St.bActive;
	if (C.CueCount.Num() != N + 1) { C.CueCount.Init(0, N + 1); C.CueT.Init(-1e18, N + 1); }
	C.CueCount[N] = ActiveCues; C.CueT[N] = C.T;
	{
		const TArray<int32> Q0 = C.CueCount; const TArray<double> T0 = C.CueT;
		for (int32 n = 0; n < N; ++n)
		{
			if (!C.Active[n]) continue;
			for (int32 k = 0; k < C.Nb[n].Num(); ++k)
			{
				const int32 j = C.Nb[n][k];
				if (C.Got[n][k] && T0[j] > C.CueT[n]) { C.CueCount[n] = Q0[j]; C.CueT[n] = T0[j]; }
			}
		}
	}
	C.TaskEst.Init(0.0, N + 1); C.TaskBytes.Init(4, N + 1);
	for (int32 n = 0; n <= N; ++n)
	{
		double Dk = 0, Del = 0; int32 Kk = 0;
		for (int32 s = 0; s < M.Sites.Num(); ++s)
		{
			const FSite& St = M.Sites[s];
			if (!St.bActive) continue;
			const bool bKnown = n < N ? (M.Uavs[n].KnownSites.IsValidIndex(s) && M.Uavs[n].KnownSites[s]) : St.bReported;
			if (!bKnown) continue;
			Dk += St.Demand; Del += St.Delivered; Kk++;
		}
		C.TaskBytes[n] = 4 + 3 * Kk; // 线索数 4 B；每个已知任务点：编号 1 + 已送达 1 + 需求 1
		const int32 Cues = FMath::Max(C.CueCount[n], Kk);
		const double Den = Dk + (Cues - Kk) * MeanDemand;
		C.TaskEst[n] = Den > 0 ? Clamp01(Del / Den) : 0.0;
	}
}

void FEstimatorBank::Round(const ASwarmManager& M)
{
	if (M.Uavs.Num() == 0) return;
	BuildContext(M);
	if (SizeBer > 0 || MacRate > 0)
	{
		// 包长相关丢包：公共随机数 U[i][k] 对所有方法相同；方法 e 的送达 = 基础送达 ∧ U < (1−BER)^(8·B_j^e)，
		// B_j^e 为发送方 j 在该方法下上一轮的包长（地面站取在役 UAV 平均）
		const TArray<TArray<uint8>> G0 = C.Got;
		TArray<TArray<float>> Uu; Uu.SetNum(C.N + 1);
		for (int32 i = 0; i <= C.N; ++i) { Uu[i].SetNum(C.Nb[i].Num()); for (float& u : Uu[i]) u = SizeRng.FRand(); }
		const double Lb = SizeBer > 0 ? FMath::Loge(1.0 - (double)SizeBer) * 8.0 : 0.0;
		for (const TSharedPtr<FSwarmEstimator>& E : Methods)
		{
			double Avg = 0; int32 Cnt = 0;
			for (const FEstNodeOut& O : E->Out) if (O.bValid) { Avg += O.Bytes; ++Cnt; }
			Avg = Cnt ? Avg / Cnt : 0.0;
			auto BytesOf = [&](int32 j) { return j < C.N && E->Out.IsValidIndex(j) && E->Out[j].bValid ? (double)E->Out[j].Bytes : Avg; };
			auto Frames = [&](double B) { return FMath::Max(1.0, FMath::CeilToDouble(B / FMath::Max(1, MacMtu))); };
			// 信道争用（第四轮）：全场单一冲突域；各方法按“只有该协议在信道上”计算负载 G = Σ 空口时间 / 轮周期，
			// 每帧成功概率 exp(−G)（时隙 ALOHA，泊松近似）；包按 MTU 分片，任一分片失败即整包丢失
			double LogPf = 0.0;
			if (MacRate > 0)
			{
				double Air = 0.0;
				for (int32 j = 0; j <= C.N; ++j)
				{
					if (j < C.N && !C.Active[j]) continue;
					const double B = BytesOf(j);
					Air += (B + Frames(B) * MacHdr) * 8.0 / (double)MacRate;
				}
				LogPf = -Air / C.Tc;
				E->ChannelLoad = Air / C.Tc;
			}
			for (int32 i = 0; i <= C.N; ++i)
				for (int32 k = 0; k < C.Nb[i].Num(); ++k)
				{
					const int32 j = C.Nb[i][k];
					const double B = BytesOf(j);
					C.Got[i][k] = G0[i][k] && Uu[i][k] < FMath::Exp(Lb * B + (MacRate > 0 ? LogPf * Frames(B) : 0.0));
				}
			E->Round(C);
		}
		C.Got = G0;
	}
	else for (const TSharedPtr<FSwarmEstimator>& E : Methods) E->Round(C);
	T = C.T; Truth = C.Truth; ++Rounds;
	LastEventTime = M.LastEventTime;
	Summarize();
	if (SumFile) WriteLog();
	else for (const TSharedPtr<FSwarmEstimator>& Mt : Methods) Mt->Extra.Reset();
}

void FEstimatorBank::Summarize()
{
	for (int32 e = 0; e < Methods.Num(); ++e)
	{
		FEstSummary S;
		const FSwarmEstimator& E = *Methods[e];
		for (int32 i = 0; i < C.N; ++i)
		{
			if (!C.Counted[i] || !E.Out[i].bValid) continue;
			S.N++;
			for (int32 m = 0; m < 6; ++m)
			{
				const float Er = E.Out[i].Est[m] - C.Truth[m];
				S.Mae[m] += FMath::Abs(Er); S.Bias[m] += Er; S.MaxE[m] = FMath::Max(S.MaxE[m], FMath::Abs(Er));
				S.Cover[m] += C.Truth[m] >= E.Out[i].Lo[m] - 1e-6f && C.Truth[m] <= E.Out[i].Hi[m] + 1e-6f;
				S.Width[m] += E.Out[i].Hi[m] - E.Out[i].Lo[m];
			}
		}
		if (S.N) for (int32 m = 0; m < 6; ++m) { S.Mae[m] /= S.N; S.Bias[m] /= S.N; S.Cover[m] /= S.N; S.Width[m] /= S.N; }
		int32 NB = 0;
		for (int32 i = 0; i < C.N; ++i)
		{
			if (!C.Active[i] || !E.Out[i].bValid) continue;
			S.Bytes += E.Out[i].Bytes; S.MaxBytes = FMath::Max(S.MaxBytes, E.Out[i].Bytes); ++NB;
		}
		if (NB) S.Bytes /= NB;
		Summary[e] = S;
	}
}

bool FEstimatorBank::StartLog(const FString& Dir, const FString& Tag)
{
	StopLog();
	IPlatformFile& PF = FPlatformFileManager::Get().GetPlatformFile();
	PF.CreateDirectoryTree(*Dir);
	LogDir = Dir;
	SumFile = PF.OpenWrite(*(Dir / (Tag + TEXT("_summary.csv"))));
	NodeFile = PF.OpenWrite(*(Dir / (Tag + TEXT("_nodes.csv"))));
	MNodeFile = PF.OpenWrite(*(Dir / (Tag + TEXT("_mnodes.csv"))));
	LeakFile = PF.OpenWrite(*(Dir / (Tag + TEXT("_leak.csv"))));
	GeoFile = PF.OpenWrite(*(Dir / (Tag + TEXT("_geo.csv"))));
	EdgeFile = PF.OpenWrite(*(Dir / (Tag + TEXT("_edges.csv"))));
	if (!SumFile || !NodeFile || !MNodeFile || !GeoFile || !EdgeFile) { StopLog(); return false; }
	auto Put = [](IFileHandle* F, const FString& S) { FTCHARToUTF8 U(*S); F->Write((const uint8*)U.Get(), U.Length()); };
	Put(MNodeFile, TEXT("t,method,node,est0,est1,est2,est3,est4,est5,aux\n"));
	Put(GeoFile, TEXT("t,i,x,y,z,relay,counted\n"));
	Put(EdgeFile, TEXT("t,a,b,q\n"));
	if (LeakFile) Put(LeakFile, TEXT("t,method,att,q,hops,err_or,err_c,nobs\n"));
	auto Cols = [](const TCHAR* P) { FString S; for (int32 m = 0; m < 6; ++m) S += FString::Printf(TEXT(",%s%d"), P, m); return S; };
	const FString H1 = TEXT("t,method,n,last_event") + Cols(TEXT("truth")) + Cols(TEXT("mae")) + Cols(TEXT("bias")) + Cols(TEXT("maxe")) + Cols(TEXT("cover")) + Cols(TEXT("width")) + TEXT(",bytes,maxbytes,diam,ncomp\n");
	const FString H2 = TEXT("t,node") + Cols(TEXT("truth")) + Cols(TEXT("est")) + Cols(TEXT("lo")) + Cols(TEXT("hi")) + Cols(TEXT("f")) + TEXT("\n");
	FTCHARToUTF8 A(*H1), B(*H2);
	SumFile->Write((const uint8*)A.Get(), A.Length());
	NodeFile->Write((const uint8*)B.Get(), B.Length());
	return true;
}

void FEstimatorBank::StopLog()
{
	if (SumFile) { SumFile->Flush(); delete SumFile; SumFile = nullptr; }
	if (NodeFile) { NodeFile->Flush(); delete NodeFile; NodeFile = nullptr; }
	for (IFileHandle** F : { &MNodeFile, &GeoFile, &EdgeFile, &LeakFile }) if (*F) { (*F)->Flush(); delete *F; *F = nullptr; }
}

void FEstimatorBank::WriteLog()
{
	auto Six = [](const float* V) { FString S; for (int32 m = 0; m < 6; ++m) S += FString::Printf(TEXT(",%.5f"), V[m]); return S; };
	FString Sum;
	for (int32 e = 0; e < Methods.Num(); ++e)
	{
		const FEstSummary& S = Summary[e];
		Sum += FString::Printf(TEXT("%.2f,%s,%d,%.2f"), T, *Methods[e]->Name, S.N, LastEventTime) + Six(Truth.V) + Six(S.Mae) + Six(S.Bias) + Six(S.MaxE) + Six(S.Cover) + Six(S.Width)
			+ FString::Printf(TEXT(",%.1f,%.0f,%d,%d\n"), S.Bytes, S.MaxBytes, C.Diam, C.NComp);
	}
	FTCHARToUTF8 A(*Sum);
	SumFile->Write((const uint8*)A.Get(), A.Length());

	// 多方法逐机估计
	{
		static const TCHAR* Logged[] = { TEXT("Legacy"), TEXT("FODAC"), TEXT("PushSum"), TEXT("Flooding"), TEXT("Central"), TEXT("AMDE"), TEXT("AMDE-PI"), TEXT("AMDE-RQ"), TEXT("AMDE-q16"), TEXT("AMDE-noFresh"), TEXT("AMDE-ttlL"), TEXT("AMDE-PI-ttlL"), TEXT("AMDE-noFresh-ttlL"), TEXT("AMDE-ttlR"), TEXT("AMDE-PI-ttlR"), TEXT("AMDE-PI-B192"), TEXT("AMDE-PI-B256"), TEXT("AMDE-atk-m1000"), TEXT("AMDE-atk-m3000") };
		FString Ms;
		for (const TCHAR* Nm : Logged)
		{
			const int32 e = Find(Nm);
			if (e < 0) continue;
			const FSwarmEstimator& E = *Methods[e];
			for (int32 i = 0; i < C.N; ++i)
			{
				if (!C.Counted[i] || !E.Out[i].bValid) continue;
				const FEstNodeOut& O = E.Out[i];
				Ms += FString::Printf(TEXT("%.2f,%s,%d,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.1f\n"), T, Nm, i, O.Est[0], O.Est[1], O.Est[2], O.Est[3], O.Est[4], O.Est[5], O.Aux);
			}
		}
		FTCHARToUTF8 U(*Ms); MNodeFile->Write((const uint8*)U.Get(), U.Length());
	}
	// 泄露攻击结果（只有带攻击评估的方法产生）
	{
		FString Ls;
		for (const TSharedPtr<FSwarmEstimator>& Mt : Methods) { for (const FString& Row : Mt->Extra) Ls += Row; Mt->Extra.Reset(); }
		if (LeakFile && !Ls.IsEmpty()) { FTCHARToUTF8 U(*Ls); LeakFile->Write((const uint8*)U.Get(), U.Length()); }
	}
	// 几何与链路（每 4 轮）
	if (Rounds % 4 == 0)
	{
		FString Gs, Es;
		for (int32 i = 0; i < C.N; ++i)
		{
			if (!C.Active[i]) continue;
			Gs += FString::Printf(TEXT("%.2f,%d,%.1f,%.1f,%.1f,%d,%d\n"), T, i, C.Pos[i].X, C.Pos[i].Y, C.Pos[i].Z, (int32)C.Relay[i], (int32)C.Counted[i]);
			for (int32 k = 0; k < C.Nb[i].Num(); ++k) if (C.Nb[i][k] < C.N && C.Nb[i][k] > i) Es += FString::Printf(TEXT("%.2f,%d,%d,%.4f\n"), T, i, C.Nb[i][k], C.Qw[i][k]);
		}
		FTCHARToUTF8 U1(*Gs), U2(*Es);
		GeoFile->Write((const uint8*)U1.Get(), U1.Length()); EdgeFile->Write((const uint8*)U2.Get(), U2.Length());
	}

	const int32 Amde = Find(TEXT("AMDE"));
	if (Amde < 0) return;
	FString Nodes;
	const FSwarmEstimator& E = *Methods[Amde];
	for (int32 i = 0; i < C.N; ++i)
	{
		if (!C.Counted[i] || !E.Out[i].bValid) continue;
		const FEstNodeOut& O = E.Out[i];
		Nodes += FString::Printf(TEXT("%.2f,%d"), T, i) + Six(Truth.V) + Six(O.Est) + Six(O.Lo) + Six(O.Hi) + Six(O.Feat) + TEXT("\n");
	}
	FTCHARToUTF8 B(*Nodes);
	NodeFile->Write((const uint8*)B.Get(), B.Length());
}
