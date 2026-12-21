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

enum class EAddMode : uint8 { Leaky, Restart, Fodac, PiDac };

struct FMassLayer
{
	int32 Q = 0, NN = 0;
	EAddMode Mode = EAddMode::Leaky;
	bool bRS = true;
	bool bRhoDrop = false;           // 链路离开邻居关系时丢弃 ρ_ij，重新接触按首次接触处理（避免把缺席期间发给其他邻居的份额计入）
	bool bInc = false;               // 增量注入：Y ← (1−γ)(Y + U − U_prev) + γU，使总质量等于当前输入之和（无指数平均滞后）
	double Period = RestartPeriod;   // push-sum 重启周期（s）
	double FGain = 1.0, FLeak = 0.0; // FODAC：一致性增益倍率、向本机输入的泄漏率（调参网格）
	double PKi = 0.3;                // PI-DAC（Freeman 等 2006）：积分增益；FGain 为比例增益 Kp，FLeak 为向输入的拉回率 γ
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

		if (Mode == EAddMode::PiDac)
		{
			// 比例-积分动态平均一致性：x ← x + γ(u−x) − Kp(Lx) + Ki(Lw)，w ← w − Ki(Lx)（L 为 Metropolis 拉普拉斯）。
			// 平衡点与 x、w 的初值无关（Σ(Lw)=0），故节点加入 / 离开不留下永久偏差；w 状态存于 Sig
			for (int32 n = 0; n < NN; ++n) if (Part[n] && !Joined[n])
			{
				Joined[n] = 1;
				for (int32 c = 0; c < Q; ++c) { Y[n * Q + c] = U[n * Q + c]; Sig[n * Q + c] = 0; }
			}
			const TArray<double> X = Y, Wz = Sig;
			for (int32 n = 0; n < NN; ++n)
			{
				if (!Part[n]) continue;
				const int32 Dn = Deg(n);
				for (int32 k = 0; k < C.Nb[n].Num(); ++k)
				{
					const int32 j = C.Nb[n][k];
					if (!Eligible(C, bUavOnly, j) || !Part[j] || !C.Got[n][k]) continue;
					const double W = 1.0 / (1.0 + FMath::Max(Dn, Deg(j)));
					for (int32 c = 0; c < Q; ++c)
					{
						const double Lx = W * (X[n * Q + c] - X[j * Q + c]), Lw = W * (Wz[n * Q + c] - Wz[j * Q + c]);
						Y[n * Q + c] += -FGain * Lx + PKi * Lw;
						Sig[n * Q + c] -= PKi * Lx;
					}
				}
				for (int32 c = 0; c < Q; ++c) Y[n * Q + c] += FLeak * (U[n * Q + c] - X[n * Q + c]);
			}
			return;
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
				for (int32 c = 0; c < Q; ++c) { Yn[c] = Mode == EAddMode::Restart ? U[n * Q + c] : 0.0; Sig[n * Q + c] = 0; UPrev[n * Q + c] = 0.0; }
			}
			if (Mode == EAddMode::Leaky)
			{
				const double G = Gamma[n];
				if (bInc) for (int32 c = 0; c < Q; ++c) { Yn[c] = (1.0 - G) * (Yn[c] + U[n * Q + c] - UPrev[n * Q + c]) + G * U[n * Q + c]; UPrev[n * Q + c] = U[n * Q + c]; }
				else for (int32 c = 0; c < Q; ++c) Yn[c] = (1.0 - G) * Yn[c] + G * U[n * Q + c];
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
			if (bRhoDrop && bRS) { for (auto It = Rho[n].CreateIterator(); It; ++It) if (!C.Nb[n].Contains(It.Key())) It.RemoveCurrent(); }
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
	TArray<double> RosterTU;
	TArray<uint8> RosterG;                          // 名册项附带的子群号（与心跳同时刻，LWW 合并；分层 push-sum 的层规模）                        // 只经 UAV 间链路传播的心跳时间（判断 UAV 通信图是否连通）
	TArray<int32> ClaimId; TArray<double> ClaimT;   // (N+1)*N
	TArray<double> AgeEma;
	TArray<double> AgeR;   // TtlSrc==2：名册心跳的最大在期年龄（≈ 心跳传播到最远个体的时延）

	void Init(int32 InN)
	{
		N = InN;
		MinD.Init(FRec(), N + 1); Leader.Init(FRec(), N + 1); LeaderU.Init(FRec(), N + 1); DMax.Init(FRec(), N + 1);
		Epoch.Init(0, N + 1);
		RosterG.Init(0, (N + 1) * N);
		RosterS.Init(0, (N + 1) * N); RosterT.Init(-1e18, (N + 1) * N); RosterTU.Init(-1e18, (N + 1) * N);
		ClaimId.Init(-1, (N + 1) * N); ClaimT.Init(-1e18, (N + 1) * N);
		AgeEma.Init(1.0, N + 1); AgeR.Init(2.0, N + 1);
	}
	double Ttl(int32 n) const { return bTtl ? FMath::Clamp(TtlK * AgeEma[n] + 1.0, 2.0, 20.0) : 1e18; }
	// 名册在期判定的阈值：TtlSrc==2 时与记录 TTL 解耦，取心跳最大传播时延的 1.5 倍 + 1 s
	double RosterTtl(int32 n) const { return TtlSrc == 2 && bTtl ? FMath::Clamp(1.5 * AgeR[n] + 1.0, 2.0, 20.0) : Ttl(n); }
	/** 在期、计入的名册项按子群计数（分层 push-sum 的层规模 n̂_g） */
	void GroupCounts(int32 n, double T, TArray<double>& Cnt) const
	{
		const double Tau = FMath::Min(RosterTtl(n), 1e9);
		for (int32 j = 0; j < N; ++j)
			if (RosterS[n * N + j] == 2 && T - RosterT[n * N + j] <= Tau && Cnt.IsValidIndex(RosterG[n * N + j])) Cnt[RosterG[n * N + j]] += 1.0;
	}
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
				RosterS[n * N + n] = C.Counted[n] ? 2 : 1; RosterT[n * N + n] = T; RosterTU[n * N + n] = T; RosterG[n * N + n] = (uint8)FMath::Clamp(C.Group[n], 0, 255);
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
		const TArray<uint8> RS0 = RosterS, RG0 = RosterG; const TArray<double> RT0 = RosterT, RTU0 = RosterTU;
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
						if (RT0[j * N + q] > RosterT[n * N + q]) { RosterT[n * N + q] = RT0[j * N + q]; RosterS[n * N + q] = RS0[j * N + q]; RosterG[n * N + q] = RG0[j * N + q]; }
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
	double PKi = 0.3;        // PI-DAC 积分增益（见 FMassLayer::PKi）
	bool bRQ = false;        // 幂迭代改用 Rayleigh 商读出：λ2 ≈ Σx(Lx)/Σx²（两个和由加性层给出）
	int32 Bits = 0;          // >0：加性层定点量化位数（running sum 取模传输；位置以地面站为原点）
	int32 RowBits = 8;       // 链路状态行质量量化位数（<8 时使用方法自有的链路状态层）
	// ---- 第三轮审稿补充 ----
	bool bFresh = true;      // 次序统计量记录：源头取代 + 相对来源心跳的新鲜度（默认开启；false 为原 TTL 最小值合并）
	// ---- 第四轮 ----
	int32 TtlSrc = 0;        // 自适应 TTL 的年龄来源：0 最小间距记录；1 领导者记录；2 名册阈值与记录 TTL 解耦
	double HoldK = 0.0;      // >0：分区保持（不可达比例越高，遗忘率越接近 HoldK·γ）
	bool bExclSelf = false;  // 读出时扣除本机保留份额
	bool bInc = false;       // 加性层增量注入（见 FMassLayer::bInc）
	bool bRhoDrop = false;   // 见 FMassLayer::bRhoDrop
	int32 Strata = 0;        // >0：分层 push-sum，按子群分层（最多 Strata 层），每层独立求比值，再按名册层规模加权合成
	bool bStrataPos = true;  // 分层是否包含位置与二阶矩、最近邻距离通道（否则只分层速度与速率）
	int32 OracleAdd = 0;     // 诊断（理想化）：1 加性层换成全局理想的指数平均（同 γ）；2 换成本轮全局精确和
	int32 MixRep = 1;        // 诊断（理想化）：加性层每轮混合 MixRep 次，遗忘率按 1−(1−γ)^(1/MixRep) 折算；不计字节
	int32 TrajOrder = 0;     // 轨迹参数注入：1 位置与二阶矩按 (截距, 斜率) 注入、读出时外推到本机当前时刻；2 再对速度通道按加速度外推
	double MaskStd = 0.0;    // >0：位置通道注入加零均值独立高斯掩码（cm），二阶矩通道按 2|p| 放大
	double HoldThr = 0.95;   // 分区保持的可达比例阈值
	double PiStep = 0.15, PiK3 = 2.0; // 幂迭代步长 ζ·d̂max 与 k3/d̂max（敏感性）
	double ProxyAge = 0.0;   // >0：代理只认领记录年龄不超过 ProxyAge 秒的沉默个体（AMDE-C：只代理可能仍在本分量内的个体）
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
		QT = Q;
		if (!Cfg.bMetricLevel && Cfg.TrajOrder > 0) Q += Cfg.TrajOrder >= 2 ? 7 : 4;
		QS = Q; SW = Cfg.bStrataPos ? 9 : 5;
		if (!Cfg.bMetricLevel && Cfg.Strata > 0) Q += Cfg.Strata * SW;
		OracleY.Reset(); OracleC.Reset(); TRef = -1.0; TPInit.Init(0, N + 1); TPPrev.Init(0.0, 2 * (N + 1)); TPVel.Init(0.0, 2 * (N + 1)); TPVm.Init(0.0, 3 * (N + 1)); TPAcc.Init(0.0, 3 * (N + 1));
		Add.Init(N + 1, Q); Add.Mode = Cfg.Mode; Add.bRS = Cfg.bRS; Add.bInc = Cfg.bInc; Add.bRhoDrop = Cfg.bRhoDrop;
		Add.Period = Cfg.Period; Add.FGain = Cfg.FGain; Add.FLeak = Cfg.FLeak; Add.PKi = Cfg.PKi; Add.Bits = Cfg.Bits;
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
				const double PxA = Cfg.ProxyAge > 0 ? Cfg.ProxyAge : TauMax;
				for (int32 j : Silent) if (j != n && C.Rec(n, j).Known() && C.T - C.Rec(n, j).T <= PxA) Want[n].Add(j);
			}
		}
		// 加性层载荷：running sum 与本轮份额各 Q 个 float；无 running sum 或 FODAC 只发 Q 个；定点变体每值 Bits/8 字节
		const int32 VB = Cfg.Bits > 0 ? (Cfg.Bits + 7) / 8 : 4;
		const int32 AddB = Cfg.Mode == EAddMode::PiDac ? Q * 2 * VB : ((Cfg.Mode == EAddMode::Fodac || !Cfg.bRS) ? Q * VB : Q * 2 * VB); // PI-DAC 发送 x 与 w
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
			if (Cfg.HoldK > 0 && n < N)
			{
				// 分区保持：名册中计入个体只有部分可经 UAV 链路及时听到时，按可达比例降低遗忘率，保留分区前进入本分量的质量
				double Nc, Na; Idem.Roster(n, C.T, Nc, Na, nullptr);
				const double Reach = Nc > 0 ? FMath::Clamp(Idem.CompCount(n, C.T, true, true) / Nc, 0.0, 1.0) : 1.0;
				if (Reach < Cfg.HoldThr) Gamma[n] *= FMath::Lerp(Cfg.HoldK, 1.0, FMath::Square(Reach));
				// HoldK > 1：分量释放（可观测目标）——不可达比例越高，遗忘越快，上限 γ_max
				if (Cfg.HoldK > 1.0) Gamma[n] = FMath::Min(Gamma[n], FMath::Max(Cfg.GMax, Cfg.GMin));
			}
		}

		// ---- 注入向量（含代理注入）----
		TArray<double> In; In.Init(0.0, NN * Q);
		TArray<int32> NProxy; NProxy.Init(0, NN);
		TArray<double> ProxyKappa; ProxyKappa.Init(0.0, NN);
		TArray<TArray<int32>> ProxOf; ProxOf.SetNum(NN);
		for (int32 n = 0; n < N; ++n)
		{
			if (!C.Active[n]) { if (TPInit.IsValidIndex(n)) TPInit[n] = 0; continue; }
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
			StrataAdd(X, C.Group[n], P.V[0], P.V[1], P.V[2], P.S, P.P[0] - O.X, P.P[1] - O.Y, FMath::Square(P.P[0] - O.X) + FMath::Square(P.P[1] - O.Y), P.D, Cn);
			if (Cfg.TrajOrder > 0)
			{
				if (TRef < 0) TRef = C.T;
				const double Px = P.P[0] - O.X, Py = P.P[1] - O.Y;
				double* Pv = &TPPrev[2 * n]; double* Vo = &TPVel[2 * n]; double* Vm = &TPVm[3 * n]; double* Ac = &TPAcc[3 * n];
				if (!TPInit[n]) { TPInit[n] = 1; Vo[0] = P.V[0]; Vo[1] = P.V[1]; for (int32 k = 0; k < 3; ++k) { Vm[k] = P.V[k]; Ac[k] = 0; } }
				else
				{
					// 斜率取本机位置的平滑差分（与位置同口径）；加速度取速度通道的平滑差分
					Vo[0] = 0.6 * Vo[0] + 0.4 * (Px - Pv[0]) / C.Tc; Vo[1] = 0.6 * Vo[1] + 0.4 * (Py - Pv[1]) / C.Tc;
					for (int32 k = 0; k < 3; ++k) { Ac[k] = 0.6 * Ac[k] + 0.4 * (P.V[k] - Vm[k]) / C.Tc; Vm[k] = P.V[k]; }
				}
				Pv[0] = Px; Pv[1] = Py;
				TrajAdd(X, Cn, Px, Py, Vo[0], Vo[1], Vm, Ac, C.T - TRef);
			}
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
				if (Age > (Cfg.ProxyAge > 0 ? Cfg.ProxyAge : TauMax)) continue;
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
				StrataAdd(X, Rc.Group, Vj.X, Vj.Y, Vj.Z, Vj.Size(), Pj.X - O.X, Pj.Y - O.Y, FMath::Square(Pj.X - O.X) + FMath::Square(Pj.Y - O.Y), Rc.D, 1.0);
				if (Cfg.TrajOrder > 0 && TRef >= 0) TrajAdd(X, 1.0, Pj.X - O.X, Pj.Y - O.Y, Vj.X, Vj.Y, nullptr, nullptr, C.T - TRef);
				X[8] += 1.0; X[11] += Rc.T;
				NProxy[n]++; ProxyKappa[n] += Kap;
				if (Cfg.bAttack) ProxOf[n].Add(j);
			}
		}
		if (Cfg.MixRep > 1)
		{
			TArray<double> G2 = Gamma;
			for (double& g : G2) g = 1.0 - FMath::Pow(1.0 - g, 1.0 / Cfg.MixRep);
			for (int32 r = 0; r < Cfg.MixRep; ++r) Add.Round(C, false, Part, In, G2);
		}
		else Add.Round(C, false, Part, In, Gamma);
		if (Cfg.OracleAdd == 1 || Cfg.OracleAdd == 2)
		{
			if (OracleY.Num() != Q) OracleY.Init(0.0, Q);
			const double G = Cfg.OracleAdd == 2 ? 1.0 : (Gamma.Num() ? Gamma[0] : Cfg.GMin);
			for (int32 c = 0; c < Q; ++c)
			{
				double S = 0; for (int32 n = 0; n < N; ++n) if (Part[n]) S += In[n * Q + c];
				OracleY[c] = (1.0 - G) * OracleY[c] + G * S;
			}
			for (int32 n = 0; n < N; ++n) if (Part[n]) for (int32 c = 0; c < Q; ++c) Add.Y[n * Q + c] = OracleY[c];
		}
		if (Cfg.OracleAdd == 3)
		{
			// 分量理想：各节点对本轮所在连通分量（邻居关系，含地面站）内的精确和做指数平均（同 γ），只有分区造成的分配误差
			const int32 NN1 = N + 1;
			if (OracleC.Num() != NN1 * Q) OracleC.Init(0.0, NN1 * Q);
			TArray<int32> Cp; Cp.Init(-1, NN1);
			for (int32 s0 = 0; s0 < NN1; ++s0)
			{
				if (!Part[s0] || Cp[s0] >= 0) continue;
				TArray<int32> St = { s0 }; Cp[s0] = s0;
				while (St.Num()) { const int32 c0 = St.Pop(); for (int32 t : C.Nb[c0]) if (t < NN1 && Part[t] && Cp[t] < 0) { Cp[t] = s0; St.Push(t); } }
			}
			TArray<double> Sum; Sum.Init(0.0, NN1 * Q);
			for (int32 n = 0; n < NN1; ++n) if (Part[n]) for (int32 c = 0; c < Q; ++c) Sum[Cp[n] * Q + c] += In[n * Q + c];
			const double G = Gamma.Num() ? Gamma[0] : Cfg.GMin;
			for (int32 n = 0; n < NN1; ++n)
			{
				if (!Part[n]) continue;
				for (int32 c = 0; c < Q; ++c) { double& Yc = OracleC[n * Q + c]; Yc = (1.0 - G) * Yc + G * Sum[Cp[n] * Q + c]; Add.Y[n * Q + c] = Yc; }
			}
		}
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
				const double K3 = Cfg.PiK3 * D;
				L2PI[n] = FMath::Clamp(K3 * (1.0 - M2), 0.0, 2.0 * D);
				if (Cfg.bRQ) L2PI[n] = Y[13] > 1e-9 ? FMath::Clamp(Y[14] / Y[13], 0.0, 2.0 * D) : 0.0;
				const double Dt = Cfg.PiStep / D;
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
			TArray<double> YX;
			if (Cfg.bExclSelf)
			{
				// 读出时扣除本机保留的份额：只用收到的质量求比值（削弱本机自身输入的过大权重）
				YX.SetNum(Q); for (int32 c = 0; c < Q; ++c) YX[c] = Y[c] - Add.Share[n * Q + c];
				if (YX[8] > 1e-6) Y = YX.GetData();
			}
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
				if (Cs > 1e-9) { MV = FVector(Y[0], Y[1], Y[2]) / Cs; MS = Y[3] / Cs; MP = FVector2D(Y[4], Y[5]) / Cs; MR = Y[6] / Cs; MD = Y[7] / Cs; Aoi = C.T - Y[11] / Cs;
					if (Cfg.TrajOrder > 0 && TRef >= 0)
					{
						const double Tau = C.T - TRef;
						MP += FVector2D(Y[QT], Y[QT + 1]) * (Tau / Cs);
						MR = (Y[6] + 2.0 * Y[QT + 2] * Tau + Y[QT + 3] * Tau * Tau) / Cs;
						if (Cfg.TrajOrder >= 2) MV += FVector(Y[QT + 4], Y[QT + 5], Y[QT + 6]) * (Tau / Cs);
					}
					if (Cfg.Strata > 0)
					{
						// 分层合成：层 g 的比值只依赖层内混合；层规模取名册在期计入项的子群计数；未到达质量的层用全局比值代替
						TArray<double> Ng; Ng.Init(0.0, Cfg.Strata); Idem.GroupCounts(n, C.T, Ng);
						double Wt = 0; FVector SV = FVector::ZeroVector; double SS = 0; FVector2D SP(0, 0); double SR = 0, SD = 0;
						for (int32 g = 0; g < Cfg.Strata; ++g)
						{
							if (Ng[g] <= 0) continue;
							const double* Z = Y + QS + g * SW;
							const double Wg = Z[SW - 1];
							const bool bOk = Wg > 1e-3 * Cs;
							const FVector v = bOk ? FVector(Z[0], Z[1], Z[2]) / Wg : MV;
							const double sp = bOk ? Z[3] / Wg : MS;
							SV += Ng[g] * v; SS += Ng[g] * sp;
							if (SW == 9) { SP += Ng[g] * (bOk ? FVector2D(Z[4], Z[5]) / Wg : MP); SR += Ng[g] * (bOk ? Z[6] / Wg : MR); SD += Ng[g] * (bOk ? Z[7] / Wg : MD); }
							Wt += Ng[g];
						}
						if (Wt > 0)
						{
							MV = SV / Wt; MS = SS / Wt;
							if (SW == 9 && Cfg.TrajOrder == 0) { MP = SP / Wt; MR = SR / Wt; MD = SD / Wt; }
						}
					}
				}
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
		// 混合权重诊断（每 5 s）：各机比值估计中各个体的有效权重按跳数分布、有效样本量与所在分量的计入个体数
		if (C.T >= 30.0 && ((int32)FMath::RoundToDouble(C.T / C.Tc)) % 10 == 0)
		{
			for (int32 n = 0; n < N; ++n)
			{
				if (!C.Active[n] || !C.Counted[n]) continue;
				const double* Wn = Coef.Get(n);
				double S = 0, S2 = 0; for (int32 q = 0; q < N; ++q) { S += Wn[q]; S2 += Wn[q] * Wn[q]; }
				if (S < 1e-9) continue;
				TArray<int32> H; H.Init(-1, N); H[n] = 0; TArray<int32> Qu; Qu.Add(n);
				for (int32 h = 0; h < Qu.Num(); ++h) for (int32 j : C.Nb[Qu[h]]) if (j < N && C.Active[j] && H[j] < 0) { H[j] = H[Qu[h]] + 1; Qu.Add(j); }
				double Wh[5] = { 0, 0, 0, 0, 0 }; int32 Ch[5] = { 0, 0, 0, 0, 0 }; int32 Nc = 0;
				for (int32 q = 0; q < N; ++q)
				{
					const int32 b = H[q] < 0 ? 4 : FMath::Min(H[q], 3);
					Wh[b] += Wn[q] / S;
					if (C.Counted[q]) { Ch[b]++; if (H[q] >= 0) Nc++; }
				}
				Extra.Add(FString::Printf(TEXT("%.2f,MIX,%d,%.3f,%d,%.4f,%.4f,%.4f,%.4f,%.4f,%d,%d,%d,%d\n"), C.T, n, S * S / FMath::Max(S2, 1e-12), Nc,
					Wh[0], Wh[1], Wh[2], Wh[3], Wh[4], Ch[1], Ch[2], Ch[3], Ch[4]));
			}
		}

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
	// 轨迹参数注入：QT 为附加通道起点；TRef 为本回合的公共参考时刻；本机由位置差分得到的速度（斜率）与速度差分得到的加速度
	int32 QT = 12; double TRef = -1.0;
	int32 QS = 12, SW = 9; // 分层通道起点与每层通道数：速度 3、速率、(位置 2、二阶矩、最近邻距离)、权重
	/** 把本机（或代理）已注入的基本通道复制到其子群层 */
	void StrataAdd(double* X, int32 G, double Vx, double Vy, double Vz, double S, double Px, double Py, double Rr, double D, double W) const
	{
		if (Cfg.Strata <= 0 || G < 0 || G >= Cfg.Strata) return;
		double* Z = X + QS + G * SW;
		Z[0] += Vx * W; Z[1] += Vy * W; Z[2] += Vz * W; Z[3] += S * W;
		if (SW == 9) { Z[4] += Px * W; Z[5] += Py * W; Z[6] += Rr * W; Z[7] += D * W; }
		Z[SW - 1] += W;
	}
	TArray<double> OracleY, OracleC;
	TArray<uint8> TPInit; TArray<double> TPPrev, TPVel, TPVm, TPAcc;
	/** 把已按当前值注入的位置/二阶矩（及速度）通道改写为轨迹参数：截距 a = p − v·τ，附加 v、a·v、|v|²（及加速度） */
	void TrajAdd(double* X, double W, double Px, double Py, double Vx, double Vy, const double* Vm, const double* Acc, double Tau) const
	{
		const double Ax = Px - Vx * Tau, Ay = Py - Vy * Tau;
		X[4] += -Vx * Tau * W; X[5] += -Vy * Tau * W;
		X[6] += (Ax * Ax + Ay * Ay - Px * Px - Py * Py) * W;
		X[QT] += Vx * W; X[QT + 1] += Vy * W; X[QT + 2] += (Ax * Vx + Ay * Vy) * W; X[QT + 3] += (Vx * Vx + Vy * Vy) * W;
		if (Cfg.TrajOrder >= 2 && Acc)
			for (int32 k = 0; k < 3; ++k) { X[k] += -Acc[k] * Tau * W; X[QT + 4 + k] += Acc[k] * W; }
	}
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
	bool bLinkTopo = false; // 调参：λ2 改用共享链路状态层（实测链路质量）而非距离模型重建
	double KinH = TauKin, DeadH = TauDead, DecayTau = 0; // 调参：外推时域、陈旧超时（s）；>0 时按记录年龄指数衰减加权
	double SafeH = 0; // >0：最小间距只取年龄 ≤ SafeH 的记录（混合基线：安全分量只用新鲜信息）
	double TopoH = 0; // >DeadH：拓扑重建（巨分量、连通判定、λ2）使用年龄 ≤ TopoH 的记录，运动 / 空间 / 安全仍按 DeadH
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

protected:
	int32 N = 0, Rounds = 0;
	TArray<FEstRecord> Tab;
	TArray<uint8> Stat;
	TArray<FVector2D> Topo; // 缓存（巨分量占比, λ2）
	TArray<FCohesion> Down; TArray<double> DownT;
	TArray<int32> Cursor; TArray<uint8> Sel;
	FRandomStream R;

	void Evaluate(const FEstContext& C, int32 n, FCohesion& Res)
	{
		TArray<int32> S, A; TArray<FVector> Pp; TArray<double> Wt;
		Pp.SetNum(N);
		int32 NRoster = 0, NAll = 0; // 名册计入个体（不过期），作巨分量占比分母
		for (int32 j = 0; j < N; ++j)
		{
			const FEstRecord& Rc = Tab[n * N + j];
			if (!Rc.Known() || Stat[n * N + j] == 0) continue;
			NRoster += Stat[n * N + j] == 2; ++NAll;
			const double Age = C.T - Rc.T;
			if (Age > FMath::Max(DeadH, TopoH)) continue;
			Pp[j] = Age <= KinH ? Rc.P + Rc.V * Age : Rc.P;
			A.Add(j);
			if (Age > DeadH) continue;
			if (Stat[n * N + j] == 2) { S.Add(j); Wt.Add(DecayTau > 0 ? FMath::Exp(-Age / DecayTau) : 1.0); }
		}
		FVector MV = FVector::ZeroVector; double MS = 0, MR = 0, MD = 0, MinD = FarD; FVector2D MP(0, 0);
		double Ws = 0;
		for (int32 k = 0; k < S.Num(); ++k)
		{
			const int32 j = S[k]; const double w = Wt[k]; Ws += w;
			const FEstRecord& Rc = Tab[n * N + j];
			MV += w * Rc.V; MS += w * Rc.V.Size(); MP += w * FVector2D(Pp[j].X, Pp[j].Y); MR += w * (FMath::Square(Pp[j].X) + FMath::Square(Pp[j].Y));
			MD += w * Rc.D;
			if (SafeH <= 0 || C.T - Rc.T <= SafeH) MinD = FMath::Min(MinD, Rc.D);
		}
		const double Ns = FMath::Max(1, S.Num());
		const double Wn = Ws > 1e-12 ? Ws : 1.0;
		MV /= Wn; MS /= Wn; MP /= Wn; MR /= Wn; MD /= Wn;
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
			Topo[n] = FVector2D(Na ? (double)GiantAll / FMath::Max(Ns, (double)NRoster) : 0.0, bConnU ? (bLinkTopo && C.L2Link.IsValidIndex(n) ? C.L2Link[n] : Lambda2Chol(AdjU, WU)) : 0.0);
		}
		double Phi[6];
		EvalSci(Phi, MV, MS, MP, MR, MD, S.Num(), MinD, Topo[n].X, Topo[n].Y, C.TaskEst[n], C.Weights);
		for (int32 m = 0; m < 6; ++m) Res[m] = (float)Phi[m];
	}
};

// ============================================================================
// 预测式事件触发泛洪（PF）：逐机状态表 + 发端预测触发 + 按信息价值调度
//   发端：维护已发布版本 (P0,V0,D0,T0)，接收端按匀速外推 P0+V0·(t−T0)；仅当真值偏离预测
//         超过阈值（位置 EpsP、速度 EpsV、最近邻距离 EpsD）、状态改变或距上次发布达 Hb 时发布新版本。
//   转发：每个节点只转发“新闻”（收到后尚未发满 Rep 次的版本），按接收端信息价值排序：
//         VoI = max(|ΔP|/EpsP, |ΔV|/EpsV, |ΔD|/EpsD, ΔT/Hb)，Δ 为新版本相对本地旧版本外推值的偏差；
//         可选计数抑制（同一版本已从 ≥Kdup 个邻居收到则不再转发）。预算模式按 VoI 取前 Cap 项。
//   读出：与全状态泛洪相同（外推 KinH、保留 DeadH）。
// ============================================================================

class FPredFloodEstimator : public FFloodEstimator
{
public:
	double EpsP = 20.0, EpsV = 1.0, EpsD = 20.0, Hb = 5.0;
	int32 Rep = 1, Kdup = 0;
	bool bFill = false;        // 预算模式：新闻不足时以最久未发表项补满（关键帧）
	bool bFifo = false;        // 消融：新闻按到达先后（先到先发）而非信息价值排序
	double Refresh = 0.0;      // >0：已发版本每 Refresh 秒重发一次（反熵）
	double SyncGap = 0.0;      // >0：重连同步——收到一个已超过 SyncGap 秒未听到的邻居后，下一轮发送全表（关键帧，预算模式按新鲜度取）
	int32 DMode = 1;           // 最近邻距离触发：0 原始距离 |ΔD|/EpsD；1 按安全分量灵敏度（[120,480] m 内 |ΔD|/EpsD，区间外 |ΔD|/(5·EpsD)）
	bool bDelta = false;       // 预测编码：心跳帧（只确认预测仍有效）与 8 位残差增量帧；关键帧每 KeyH 秒或残差越界时发
	double KeyH = 20.0;
	static constexpr int32 KeyBytes = 18, DeltaBytes = 12, BeatBytes = 4, StatusBytes = 4;
	FPredFloodEstimator(int32 InBudget = 0) : FFloodEstimator(false, InBudget) { Name = TEXT("PF"); }

	virtual void Reset(int32 InN, uint32 Seed) override
	{
		FFloodEstimator::Reset(InN, Seed);
		Pub.Init(FEstRecord(), N); PubStat.Init(0, N); LastKey.Init(-1e18, N);
		Sent.Init(255, (N + 1) * N); Dup.Init(0, (N + 1) * N);
		Innov.Init(0.f, (N + 1) * N); LastTx.Init(-1e18, (N + 1) * N);
		Heard.Init(-1e18, (N + 1) * (N + 1)); Sync.Init(0, N + 1); RxT.Init(0.0, (N + 1) * N);
		Base.Init(-1e18, (N + 1) * N); Ft.Init(0, (N + 1) * N); TxFt.Init(0, (N + 1) * N);
		for (int64& c : TrigR) c = 0; for (int64& c : FrameCnt) c = 0; Undec = 0;
	}

	virtual void Round(const FEstContext& C) override
	{
		auto Sf = [](double D) { return FMath::Clamp((D - 120.0) / 360.0, 0.0, 1.0); };
		auto ErrD = [&](double D1, double D0)
		{
			if (DMode == 0) return FMath::Abs(D1 - D0) / EpsD;
			return FMath::Max(FMath::Abs(Sf(D1) - Sf(D0)) * 360.0 / EpsD, FMath::Abs(D1 - D0) / (5.0 * EpsD));
		};
		auto Errs = [&](const FEstRecord& Nw, const FEstRecord& Od, double& eP, double& eV, double& eD)
		{
			const double Dt = Nw.T - Od.T;
			const FVector Pp = Od.P + Od.V * FMath::Min(Dt, KinH);
			eP = FVector::Dist(Nw.P, Pp) / EpsP; eV = FVector::Dist(Nw.V, Od.V) / EpsV; eD = ErrD(Nw.D, Od.D);
		};
		// 接收端信息价值：新版本相对本地旧版本外推值的归一化偏差，与刷新年龄取大
		auto Score = [&](const FEstRecord& Nw, const FEstRecord& Od, uint8 SNew, uint8 SOld) -> float
		{
			if (!Od.Known()) return 50.f;
			if (SNew != SOld) return 20.f;
			double eP, eV, eD; Errs(Nw, Od, eP, eV, eD);
			return (float)FMath::Max(FMath::Max(eP, eV), FMath::Max(eD, (Nw.T - Od.T) / Hb));
		};
		auto FrameBytes = [&](uint8 F) { return F == 0 ? KeyBytes : F == 1 ? DeltaBytes : F == 2 ? BeatBytes : StatusBytes; };
		// 1) 发端：本机真值进表（读出用），按预测偏差决定是否发布新版本
		for (int32 n = 0; n < N; ++n)
		{
			if (!C.Active[n]) continue;
			FEstRecord Me; const FEstPrim& P = C.UPlain[n];
			Me.T = C.T; Me.P = C.Pos[n]; Me.V = FVector(P.V[0], P.V[1], P.V[2]); Me.D = P.D;
			Me.bCounted = C.Counted[n] != 0; Me.bRelay = C.Relay[n] != 0;
			const uint8 S = C.Counted[n] ? 2 : 1;
			const FEstRecord Od = Pub[n];
			const bool bHard = !Od.Known() || S != PubStat[n] || Me.bRelay != Od.bRelay;
			double eP = 0, eV = 0, eD = 0;
			if (!bHard) Errs(Me, Od, eP, eV, eD);
			const bool bEvent = eP > 1.0 || eV > 1.0 || eD > 1.0;
			const bool bBeat = C.T - Od.T >= Hb - 1e-6;
			if (bHard || bEvent || bBeat)
			{
				const int32 Rsn = bHard ? 0 : eP > 1.0 ? 1 : eV > 1.0 ? 2 : eD > 1.0 ? 3 : 4;
				++TrigR[Rsn];
				FEstRecord Nw = Me; uint8 F = 0;
				if (bDelta && !bHard && C.T - LastKey[n] < KeyH)
				{
					const double Dt = C.T - Od.T;
					const FVector Pp = Od.P + Od.V * FMath::Min(Dt, KinH);
					if (!bEvent) { F = 2; Nw.P = Pp; Nw.V = Od.V; Nw.D = Od.D; }
					else
					{
						const double qP = 4.0 * EpsP / 255.0, qV = 4.0 * EpsV / 255.0, qD = 4.0 * EpsD / 255.0;
						const FVector dP = Me.P - Pp, dV = Me.V - Od.V; const double dD = Me.D - Od.D;
						const bool bFit = dP.GetAbsMax() <= 127 * qP && dV.GetAbsMax() <= 127 * qV && FMath::Abs(dD) <= 127 * qD;
						if (bFit)
						{
							auto Qz = [](double V, double S) { return FMath::RoundToDouble(V / S) * S; };
							F = 1;
							Nw.P = Pp + FVector(Qz(dP.X, qP), Qz(dP.Y, qP), Qz(dP.Z, qP));
							Nw.V = Od.V + FVector(Qz(dV.X, qV), Qz(dV.Y, qV), Qz(dV.Z, qV));
							Nw.D = Od.D + Qz(dD, qD);
						}
					}
				}
				if (F == 0) LastKey[n] = C.T;
				++FrameCnt[F];
				const float Sc = Score(Nw, Od, S, PubStat[n]);
				Pub[n] = Nw; PubStat[n] = S;
				const int32 x = n * N + n;
				Sent[x] = 0; Dup[x] = 0; Innov[x] = Sc + 100.f; RxT[x] = C.T; Ft[x] = F; Base[x] = F ? Od.T : -1e18;
			}
			// 本机读出用真值；对外发送的是已发布版本（见下方 Snap）
			Tab[n * N + n] = Me; Stat[n * N + n] = S;
		}
		for (int32 j = 0; j < N; ++j)
			if (C.Landed[j] && (Stat[N * N + j] != 0 || C.T - Tab[N * N + j].T >= Hb - 1e-6))
			{
				const bool bChg = Stat[N * N + j] != 0;
				const int32 x = N * N + j;
				Tab[x].T = C.T; Stat[x] = 0;
				Sent[x] = 0; Dup[x] = 0; Innov[x] = bChg ? 20.f : 1.f; Ft[x] = 3; Base[x] = -1e18;
			}
		// 2) 选择本轮发送项：新闻按原帧发送（信息价值排序），同步 / 补发 / 反熵按关键帧发送；按字节贪心装包
		TArray<int32> Cand; TArray<float> Pri; TArray<uint8> CFt;
		Sel.Init(0, (N + 1) * N);
		const int32 CapB = Budget > 0 ? FMath::Max(KeyBytes, Budget - 4) : INT_MAX;
		for (int32 j = 0; j <= N; ++j)
		{
			if (j < N && !C.Active[j]) continue;
			Cand.Reset(); Pri.Reset(); CFt.Reset();
			for (int32 q = 0; q < N; ++q)
			{
				const int32 x = j * N + q;
				const bool bKnown = q == j ? Pub[q].Known() : Tab[x].Known();
				if (!bKnown) continue;
				const uint8 KeyF = (q == j ? false : Stat[x] == 0) ? 3 : 0;
				const bool bNews = Sent[x] < Rep && !(Kdup > 0 && q != j && Dup[x] >= Kdup);
				if (bNews) { Cand.Add(q); CFt.Add(Ft[x]); Pri.Add(1000.f + (bFifo ? (float)FMath::Min(C.T - RxT[x], 499.0) : Innov[x])); continue; }
				const double Ag = C.T - (q == j ? Pub[q].T : Tab[x].T);
				if (Refresh > 0 && C.T - LastTx[x] >= Refresh) { Cand.Add(q); CFt.Add(KeyF); Pri.Add(500.f + (float)(C.T - LastTx[x])); continue; }
				if (Sync[j] && Ag <= DeadH) { Cand.Add(q); CFt.Add(KeyF); Pri.Add(500.f - (float)FMath::Min(Ag, 499.0)); continue; }
				if (Budget > 0 && bFill) { Cand.Add(q); CFt.Add(KeyF); Pri.Add((float)FMath::Min(C.T - LastTx[x], 499.0)); }
			}
			TArray<int32> Ord; Ord.SetNum(Cand.Num());
			for (int32 k = 0; k < Ord.Num(); ++k) Ord[k] = k;
			Ord.Sort([&](int32 a, int32 b) { return Pri[a] > Pri[b]; });
			int32 Used = 0, K = 0;
			for (int32 k = 0; k < Ord.Num(); ++k)
			{
				const int32 Sz = FrameBytes(CFt[Ord[k]]);
				if (Used + Sz > CapB) continue;
				const int32 x = j * N + Cand[Ord[k]];
				Sel[x] = 1; TxFt[x] = CFt[Ord[k]]; LastTx[x] = C.T; if (Sent[x] < 255) ++Sent[x];
				Used += Sz; ++K;
			}
			if (j < N) Out[j].Bytes = (float)(4 + Used);
			Sync[j] = 0;
		}
		// 3) 合并（发送方的本机项取已发布版本；增量 / 心跳帧只有持有其基版本的接收方能解码）
		const TArray<FEstRecord> T0 = Tab; const TArray<uint8> S0 = Stat;
		auto Snap = [&](int32 j, int32 q, FEstRecord& Rc, uint8& St)
		{
			if (j < N && q == j) { Rc = Pub[j]; St = PubStat[j]; }
			else { Rc = T0[j * N + q]; St = S0[j * N + q]; }
		};
		const TArray<double> B0 = Base; const TArray<uint8> F0 = Ft;
		for (int32 n = 0; n <= N; ++n)
		{
			if (n < N && !C.Active[n]) continue;
			for (int32 k = 0; k < C.Nb[n].Num(); ++k)
			{
				const int32 j = C.Nb[n][k];
				if (!C.Got[n][k]) continue;
				double& Hd = Heard[n * (N + 1) + j];
				if (SyncGap > 0 && C.T - Hd > SyncGap) Sync[n] = 1;
				Hd = C.T;
				for (int32 q = 0; q < N; ++q)
				{
					if (q == n || !Sel[j * N + q]) continue;
					FEstRecord Rc; uint8 St; Snap(j, q, Rc, St);
					const int32 x = n * N + q, y = j * N + q;
					if (Rc.T > Tab[x].T)
					{
						const uint8 Fs = TxFt[y];
						if ((Fs == 1 || Fs == 2) && Tab[x].T != B0[y]) { ++Undec; continue; }
						Innov[x] = Score(Rc, Tab[x], St, Stat[x]);
						Tab[x] = Rc; Stat[x] = St; Sent[x] = 0; Dup[x] = 1; RxT[x] = C.T;
						Ft[x] = Fs; Base[x] = (Fs == 1 || Fs == 2) ? B0[y] : -1e18;
					}
					else if (Rc.T == Tab[x].T && Dup[x] < 255) ++Dup[x];
				}
			}
		}
		++Rounds;
		for (int32 n = 0; n < N; ++n)
		{
			Out[n].bValid = C.Active[n] != 0;
			if (!Out[n].bValid) continue;
			FCohesion Phi; Evaluate(C, n, Phi);
			for (int32 m = 0; m < 6; ++m) Out[n].Est[m] = Out[n].Lo[m] = Out[n].Hi[m] = Phi[m];
		}
	}

private:
	TArray<FEstRecord> Pub; TArray<uint8> PubStat; TArray<double> LastKey;
	TArray<uint8> Sent, Dup; TArray<float> Innov; TArray<double> LastTx;
	TArray<double> Heard; TArray<uint8> Sync; TArray<double> RxT;
	TArray<double> Base; TArray<uint8> Ft, TxFt;
	int64 TrigR[5] = { 0, 0, 0, 0, 0 }, FrameCnt[3] = { 0, 0, 0 }, Undec = 0;
};

// ============================================================================
// 簇记录泛洪（Cell）：一跳成簇 → 簇头汇总成员原语 → 簇记录按新鲜度泛洪
//   个体状态只到一跳簇头；越过一跳的只有簇级和、极值、成员位图与簇间链路权重。
//   对可加/极值统计量，簇记录是充分统计量：与全状态泛洪同源同龄（至多晚一轮）。
//   λ2 用簇商图的广义特征值 L_c x = λ D_c x（D_c 为簇规模，分片常数试探向量给出 λ2 的上界）。
// ============================================================================

namespace
{
	/** 对称矩阵全部特征值（循环 Jacobi），升序 */
	void SymEig(TArray<double>& A, int32 N, TArray<double>& Ev)
	{
		auto At = [&](int32 r, int32 c) -> double& { return A[r * N + c]; };
		for (int32 Sweep = 0; Sweep < 30; ++Sweep)
		{
			double Off = 0;
			for (int32 p = 0; p < N; ++p) for (int32 q = p + 1; q < N; ++q) Off += At(p, q) * At(p, q);
			if (Off < 1e-14) break;
			for (int32 p = 0; p < N; ++p)
				for (int32 q = p + 1; q < N; ++q)
				{
					const double Apq = At(p, q);
					if (FMath::Abs(Apq) < 1e-15) continue;
					const double Th = (At(q, q) - At(p, p)) / (2.0 * Apq);
					const double T = (Th >= 0 ? 1.0 : -1.0) / (FMath::Abs(Th) + FMath::Sqrt(Th * Th + 1.0));
					const double Cs = 1.0 / FMath::Sqrt(T * T + 1.0), Sn = T * Cs;
					for (int32 k = 0; k < N; ++k) { const double Akp = At(k, p), Akq = At(k, q); At(k, p) = Cs * Akp - Sn * Akq; At(k, q) = Sn * Akp + Cs * Akq; }
					for (int32 k = 0; k < N; ++k) { const double Apk = At(p, k), Aqk = At(q, k); At(p, k) = Cs * Apk - Sn * Aqk; At(q, k) = Sn * Apk + Cs * Aqk; }
				}
		}
		Ev.SetNum(N);
		for (int32 i = 0; i < N; ++i) Ev[i] = At(i, i);
		Ev.Sort();
	}
}

class FCellEstimator : public FSwarmEstimator
{
public:
	double KinH = 15.0, DeadH = 60.0; // 外推时域、保留超时（s）
	bool bSticky = true;              // 多跳区域成簇的滞回
	int32 Hk = 1;                     // 区域半径（跳）：1 为一跳簇；>1 为多跳区域，子树汇总沿生成树逐级上传
	bool bObs = false;                // 可观测目标：只用可达（新鲜）簇记录
	int32 TopoMode = 0;               // 0：簇商图 λ2；1：共享链路状态层 λ2（不计其字节，仅诊断）
	int32 Budget = 0;                 // >0：每包字节上限，本簇记录必发，其余记录轮转
	double HoldT = 2.5;               // 成员未收到簇头 / 簇头未收到成员的最长保持时间
	double FreshSlack = 6.0;          // 可达判据：记录年龄 ≤ FreshSlack + FreshHop·跳数
	double FreshHop = 1.0;
	double RetH = 60.0;               // 簇头保留沉默成员的最长时间
	int32 L2Mode = 0;                 // λ2 近似：0 商图与簇内串联；1 仅商图（上界）；2 取两者较小
	int32 IsoMode = 0;                // 0：久未出现的保留成员视为孤立；1：计入其最后所属簇（仅阻断 λ2）
	double TopoH = 1e9;               // 拓扑用记录的最长年龄（超过 DeadH 的记录只保留最后已知簇结构）
	double LinkH = 10.0;              // 邻接摘要：弱链路上最近 LinkH 秒内收到过的邻居声明仍计入（链路存在即计）
	bool bRetain = true;              // 簇头保留沉默成员（全局目标）
	double L2Scale = 1.0;             // 商图 λ2 的标定系数
	static constexpr int32 NS = 10;   // Σvx Σvy Σvz Σ|v| Σpx Σpy Σ|p|² ΣD Σp·v Σ|v_xy|²
	struct FRec
	{
		double T = -1e18; int32 Hop = 0; double Cnt = 0; int32 NMem = 0; double S[NS] = {};
		double MinD = FarD; uint64 M[2] = { 0, 0 }, MA[2] = { 0, 0 }; bool bBase = false; bool bDead = false; double L2In = 0;
		double CntR = 0, SR[NS] = {}, MinDR = FarD, RetOld = 0; uint64 MR[2] = { 0, 0 }; // 保留块：簇头失联（沉默）成员的外推状态
		TArray<int32> AdjH; TArray<float> AdjW;
		bool Known() const { return T > -1e17 && !bDead; }
	};
	struct FMem { double T = -1e18; FEstPrim P; bool bCounted = false; bool bBase = false; bool bLeft = false; TArray<int32> AdjH; TArray<float> AdjW, InW; TArray<int32> InJ; };

	FCellEstimator(const FString& InName) { Name = InName; }

	virtual void Reset(int32 InN, uint32 Seed) override
	{
		N = InN;
		Out.Init(FEstNodeOut(), N);
		Tab.Init(FRec(), (N + 1) * N);
		Decl.Init(-1, N); Decl0.Init(-1, N); HeadT.Init(-1e18, N); NoMemT.Init(-1e18, N);
		Mem.Init(FMem(), N * N);
		AdjH0.SetNum(N); AdjW0.SetNum(N); Base0.Init(0, N); InJ0.SetNum(N); InW0.SetNum(N);
		for (int32 i = 0; i < N; ++i) { AdjH0[i].Reset(); AdjW0[i].Reset(); InJ0[i].Reset(); InW0[i].Reset(); }
		LandM.Init(0, 2 * (N + 1)); LandT.Init(-1e18, N + 1); BaseLM.Init(0, 2 * (N + 1)); StaT.Init(-1e18, N);
		NbDecl.Init(-1, N * N); NbDeclT.Init(-1e18, N * N); BaseT.Init(-1e18, N); SeenM.Init(0, 2 * (N + 1));
		Topo.Init(FVector2D(1, 0), N);
		Cursor.Init(0, N + 1);
		DbgK.Init(0, N); DbgC.Init(0, N); DbgF.Init(0, N);
		Dist.Init(0, N); Dist0.Init(0, N); Par.Init(-1, N); Par0.Init(-1, N); NbDist.Init(0, N * N); NbPar.Init(-1, N * N);
		Agg.Init(FAgg(), N); Agg0.Init(FAgg(), N); Kid.Init(FAgg(), N * N);
		Rounds = 0;
	}

	virtual void Round(const FEstContext& C) override
	{
		const double T = C.T;
		Decl0 = Decl; Dist0 = Dist; Par0 = Par;
		const TArray<TArray<int32>> AH = AdjH0; const TArray<TArray<float>> AW = AdjW0; const TArray<uint8> B0 = Base0;
		const TArray<TArray<int32>> IJ = InJ0; const TArray<TArray<float>> IW = InW0;
		// 1) 成簇：最低编号簇头规则 + 保持（多跳区域见 RegionCluster）
		if (Hk > 1) RegionCluster(C);
		else for (int32 i = 0; i < N; ++i)
		{
			if (!C.Active[i]) { Decl[i] = -1; continue; }
			int32 BestH = -1; double BestQ = -1; bool bLower = false; int32 Claim = 0; bool bCurHeard = false;
			for (int32 k = 0; k < C.Nb[i].Num(); ++k)
			{
				const int32 j = C.Nb[i][k];
				if (j >= N || !C.Got[i][k] || !C.Active[j]) continue;
				if (Decl0[j] == j) { if (C.Qw[i][k] > BestQ) { BestQ = C.Qw[i][k]; BestH = j; } if (j < i) bLower = true; }
				if (Decl0[j] == i) Claim++;
				if (j == Decl0[i]) bCurHeard = Decl0[j] == j;
			}
			if (Decl0[i] == i)
			{
				if (Claim > 0) NoMemT[i] = T;
				// 无成员且听到更低编号簇头：并入
				if (Claim == 0 && bLower && BestH >= 0) { Decl[i] = BestH; HeadT[i] = T; }
				else Decl[i] = i;
			}
			else
			{
				if (Decl0[i] >= 0 && bCurHeard) { Decl[i] = Decl0[i]; HeadT[i] = T; }
				else if (Decl0[i] >= 0 && T - HeadT[i] <= HoldT && Decl0[Decl0[i]] == Decl0[i]) Decl[i] = Decl0[i];
				else if (BestH >= 0) { Decl[i] = BestH; HeadT[i] = T; }
				else { Decl[i] = i; NoMemT[i] = T; }
			}
		}
		// 2) 本轮各机的簇间邻接摘要（随下一轮信标发出）与地面站可达：邻居的簇头取最近 HoldT 内收到的声明
		for (int32 i = 0; i < N; ++i)
		{
			if (!C.Active[i]) continue;
			for (int32 k = 0; k < C.Nb[i].Num(); ++k)
			{
				const int32 j = C.Nb[i][k];
				if (!C.Got[i][k]) continue;
				if (j >= N) { BaseT[i] = T; continue; }
				NbDecl[i * N + j] = Decl0[j]; NbDeclT[i * N + j] = T;
			}
		}
		for (int32 i = 0; i < N; ++i)
		{
			AdjH0[i].Reset(); AdjW0[i].Reset(); Base0[i] = 0; InJ0[i].Reset(); InW0[i].Reset();
			if (!C.Active[i]) continue;
			Base0[i] = T - BaseT[i] <= LinkH;
			for (int32 k = 0; k < C.Nb[i].Num(); ++k)
			{
				const int32 j = C.Nb[i][k];
				if (j >= N || T - NbDeclT[i * N + j] > LinkH) continue;
				const int32 Hj = NbDecl[i * N + j];
				if (Hj >= 0 && (Hj == Decl[i] || j == Decl[i])) { InJ0[i].Add(j); InW0[i].Add(C.Qw[i][k]); }
				if (Hj < 0 || Hj == Decl[i]) continue;
				// 簇外邻接按个体编号上报（读出时映射到该个体当前所属记录，不受簇头更替影响）
				const int32 Ix = AdjH0[i].Find(j);
				if (Ix == INDEX_NONE) { AdjH0[i].Add(j); AdjW0[i].Add(C.Qw[i][k]); } else AdjW0[i][Ix] = FMath::Max(AdjW0[i][Ix], C.Qw[i][k]);
			}
		}
		// 3) 簇头更新成员缓存并生成本簇记录（多跳区域：子树汇总，见 RegionAggregate）
		if (Hk > 1) RegionAggregate(C);
		else for (int32 h = 0; h < N; ++h)
		{
			if (!C.Active[h] || Decl[h] != h) continue;
			for (int32 k = 0; k < C.Nb[h].Num(); ++k)
			{
				const int32 j = C.Nb[h][k];
				if (j >= N || !C.Got[h][k] || !C.Active[j]) continue;
				FMem& Mm = Mem[h * N + j];
				if (Decl0[j] == h) { Mm.T = T; Mm.bLeft = false; Mm.P = C.UPlain[j]; Mm.bCounted = C.Counted[j] != 0; Mm.bBase = B0[j] != 0; Mm.AdjH = AH[j]; Mm.AdjW = AW[j]; Mm.InJ = IJ[j]; Mm.InW = IW[j]; }
				else Mm.bLeft = true; // 已声明其他簇头：不再保留
			}
			FRec R; R.T = T; R.Hop = 0;
			TArray<int32> MemIds; TArray<const TArray<int32>*> MemInJ; TArray<const TArray<float>*> MemInW;
			auto AddMem = [&](int32 j, const FEstPrim& P, bool bCnt, bool bB, const TArray<int32>& AdjH, const TArray<float>& AdjW, const TArray<int32>& InJ, const TArray<float>& InW)
			{
				R.NMem++;
				R.MA[j >> 6] |= (1ull << (j & 63));
				MemIds.Add(j); MemInJ.Add(&InJ); MemInW.Add(&InW);
				R.bBase |= bB;
				for (int32 a = 0; a < AdjH.Num(); ++a)
				{
					const int32 Ix = R.AdjH.Find(AdjH[a]);
					if (Ix == INDEX_NONE) { R.AdjH.Add(AdjH[a]); R.AdjW.Add(AdjW[a]); } else R.AdjW[Ix] += AdjW[a];
				}
				if (!bCnt) return;
				R.M[j >> 6] |= (1ull << (j & 63));
				R.Cnt += 1;
				R.S[0] += P.V[0]; R.S[1] += P.V[1]; R.S[2] += P.V[2]; R.S[3] += P.S;
				R.S[4] += P.P[0]; R.S[5] += P.P[1]; R.S[6] += P.P[0] * P.P[0] + P.P[1] * P.P[1]; R.S[7] += P.D;
				R.S[8] += P.P[0] * P.V[0] + P.P[1] * P.V[1]; R.S[9] += P.V[0] * P.V[0] + P.V[1] * P.V[1];
				R.MinD = FMath::Min(R.MinD, P.D);
			};
			AddMem(h, C.UPlain[h], C.Counted[h] != 0, Base0[h] != 0, AdjH0[h], AdjW0[h], InJ0[h], InW0[h]);
			for (int32 j = 0; j < N; ++j)
			{
				if (j == h) continue;
				const FMem& Mm = Mem[h * N + j];
				if (Mm.bLeft || Mm.T < -1e17) continue;
				const double Ag = T - Mm.T;
				if (Ag <= HoldT) { AddMem(j, Mm.P, Mm.bCounted, Mm.bBase, Mm.AdjH, Mm.AdjW, Mm.InJ, Mm.InW); continue; }
				if (!bRetain || bObs || Ag > FMath::Min(DeadH, RetH) || !Mm.bCounted) continue;
				// 沉默成员：按最后速度外推（至多 KinH）后计入保留块
				const double A = FMath::Min(Ag, KinH);
				FEstPrim P = Mm.P; P.P[0] += P.V[0] * A; P.P[1] += P.V[1] * A;
				R.MR[j >> 6] |= (1ull << (j & 63)); R.CntR += 1; R.RetOld += Ag > FreshSlack;
				R.SR[0] += P.V[0]; R.SR[1] += P.V[1]; R.SR[2] += P.V[2]; R.SR[3] += P.S;
				R.SR[4] += P.P[0]; R.SR[5] += P.P[1]; R.SR[6] += P.P[0] * P.P[0] + P.P[1] * P.P[1]; R.SR[7] += P.D;
				R.SR[8] += P.P[0] * P.V[0] + P.P[1] * P.V[1]; R.SR[9] += P.V[0] * P.V[0] + P.V[1] * P.V[1];
				R.MinDR = FMath::Min(R.MinDR, P.D);
			}
			// 簇内图 λ2（簇头由成员一跳上报的簇内邻接计算）
			{
				const int32 K = MemIds.Num();
				if (K >= 2)
				{
					TArray<double> A; A.Init(0.0, K * K);
					for (int32 a = 0; a < K; ++a)
						for (int32 e = 0; e < MemInJ[a]->Num(); ++e)
						{
							const int32 b = MemIds.Find((*MemInJ[a])[e]);
							if (b == INDEX_NONE || b == a) continue;
							const double w = 0.5 * (*MemInW[a])[e];
							A[a * K + b] -= w; A[b * K + a] -= w; A[a * K + a] += w; A[b * K + b] += w;
						}
					TArray<double> Ev; SymEig(A, K, Ev);
					R.L2In = FMath::Max(0.0, Ev[1]);
				}
			}
			Tab[h * N + h] = R;
		}
		// 地面站：降落集合（带时间戳，按新鲜度合并）
		{
			uint64* L = &LandM[2 * N]; L[0] = L[1] = 0;
			for (int32 j = 0; j < N; ++j) if (C.Landed[j]) L[j >> 6] |= (1ull << (j & 63));
			LandT[N] = T;
			// 地面站直连集合：最近 LinkH 内听到的个体（用于纠正陈旧记录的地面站可达标志）
			for (int32 k = 0; k < C.Nb[N].Num(); ++k) { const int32 j = C.Nb[N][k]; if (j < N && C.Got[N][k]) StaT[j] = T; }
			uint64* Bl = &BaseLM[2 * N]; Bl[0] = Bl[1] = 0;
			for (int32 j = 0; j < N; ++j) if (C.Active[j] && T - StaT[j] <= LinkH) Bl[j >> 6] |= (1ull << (j & 63));
		}
		// 预算：本簇记录必发，其余已知记录轮转
		TArray<uint8> Sel; Sel.Init(1, (N + 1) * N);
		TArray<int32> SentB; SentB.Init(0, N + 1);
		const int32 RecHdr = 1 + 2 + 1 + 1 + 1 + 2 + (N + 7) / 8; // 编号、时间、跳数、计数、成员数、最小间距、成员位图
		auto AdjBytes = [&](int32 Na) { return Hk > 1 ? FMath::Min(3 * Na, (N + 7) / 8 + 1) : 3 * Na; };
		auto RecBytes = [&](const FRec& R) { return RecHdr + 2 + 6 * 2 + 4 * 4 + AdjBytes(R.AdjH.Num()) + (Hk > 1 ? 1 + FMath::Max(0, R.NMem - (int32)R.Cnt) : 0) + (R.CntR > 0 ? 1 + 2 + 6 * 2 + 4 * 4 + (N + 7) / 8 : 0); };
		for (int32 j = 0; j <= N; ++j)
		{
			if (j < N && !C.Active[j]) continue;
			int32 Own0 = 0;
			if (j < N && Hk > 1)
			{
				// 信标：簇头/距离/父节点 + 子树汇总（计数、最小间距、和、成员位图、簇外邻接、簇内边表、保留块）
				const FAgg& A = Agg[j];
				Own0 = 3 + 1 + 1 + 2 + 6 * 2 + 4 * 4 + 2 * ((N + 7) / 8) + AdjBytes(A.R.AdjH.Num()) + 3 * A.EA.Num() + (A.R.CntR > 0 ? 1 + 2 + 6 * 2 + 4 * 4 + (N + 7) / 8 : 0);
			}
			else if (j < N) Own0 = 1 + 12 + 3 * AdjH0[j].Num() + 2 * InJ0[j].Num();
			const int32 Base = 4 + Own0 + (j < N ? C.TaskBytes[j] : 0) + 1 + 2 * ((N + 7) / 8);
			int32 B = Base;
			if (Budget > 0)
			{
				for (int32 q = 0; q < N; ++q) Sel[j * N + q] = 0;
				const int32 Own = j < N ? Decl[j] : -1;
				if (Own >= 0 && Tab[j * N + Own].Known()) { Sel[j * N + Own] = 1; B += RecBytes(Tab[j * N + Own]); }
				const int32 S0 = Cursor[j] % N; int32 Step = 0;
				for (int32 st = 0; st < N; ++st)
				{
					const int32 q = (S0 + st) % N; Step = st + 1;
					if (q == Own || !Tab[j * N + q].Known() || T - Tab[j * N + q].T > FMath::Max(DeadH, TopoH)) continue;
					const int32 Rb = RecBytes(Tab[j * N + q]);
					if (B + Rb > Budget) break;
					Sel[j * N + q] = 1; B += Rb;
				}
				Cursor[j] = (S0 + FMath::Max(Step, 1)) % N;
			}
			else for (int32 q = 0; q < N; ++q)
			{
				Sel[j * N + q] = Tab[j * N + q].Known() && T - Tab[j * N + q].T <= FMath::Max(DeadH, TopoH);
				if (Sel[j * N + q]) B += RecBytes(Tab[j * N + q]);
			}
			SentB[j] = B;
		}
		// 4) 合并邻居的记录表（按时间戳取新，跳数 +1）
		const TArray<FRec> T0 = Tab; const TArray<uint64> L0 = LandM; const TArray<uint64> BL0 = BaseLM; const TArray<double> LT0 = LandT;
		for (int32 n = 0; n <= N; ++n)
		{
			if (n < N && !C.Active[n]) continue;
			for (int32 k = 0; k < C.Nb[n].Num(); ++k)
			{
				const int32 j = C.Nb[n][k];
				if (!C.Got[n][k]) continue;
				for (int32 q = 0; q < N; ++q)
				{
					const FRec& Rj = T0[j * N + q];
					if (!Rj.Known() || !Sel[j * N + q]) continue;
					if (Rj.T > Tab[n * N + q].T) { Tab[n * N + q] = Rj; Tab[n * N + q].Hop = Rj.Hop + 1; }
				}
				if (LT0[j] > LandT[n]) { LandT[n] = LT0[j]; LandM[2 * n] = L0[2 * j]; LandM[2 * n + 1] = L0[2 * j + 1]; BaseLM[2 * n] = BL0[2 * j]; BaseLM[2 * n + 1] = BL0[2 * j + 1]; }
			}
		}
		++Rounds;
		// 5) 读出
		for (int32 n = 0; n < N; ++n)
		{
			Out[n].bValid = C.Active[n] != 0;
			if (!Out[n].bValid) continue;
			Out[n].Bytes = (float)SentB[n];
			struct FUse { int32 H; double W; double Age; bool bFresh; };
			Prune.Reset();
			TArray<FUse> Use;
			TArray<int32> Ord;
			for (int32 q = 0; q < N; ++q)
			{
				const FRec& R = Tab[n * N + q];
				if (R.T < -1e17) continue; // 墓碑记录也参与本轮判定（只停止转发），其覆盖者撤销后可恢复
				const double Age = T - R.T;
				if (Age > FMath::Max(DeadH, TopoH)) continue;
				const bool bFresh = Age <= FreshSlack + FreshHop * R.Hop;
				if (bObs && !bFresh) continue;
				Ord.Add(q);
			}
			Ord.Sort([&](int32 a, int32 b) { return Tab[n * N + a].T > Tab[n * N + b].T; });
			// 名册（闭世界）：见过的全部计入个体（不过期），扣除降落
			for (int32 q = 0; q < N; ++q)
			{
				const FRec& R = Tab[n * N + q];
				if (R.T < -1e17) continue;
				SeenM[2 * n] |= R.M[0] | R.MR[0]; SeenM[2 * n + 1] |= R.M[1] | R.MR[1];
			}
			const double Roster = FMath::CountBits(SeenM[2 * n] & ~LandM[2 * n]) + FMath::CountBits(SeenM[2 * n + 1] & ~LandM[2 * n + 1]);
			// 近期出现过的个体（含墓碑记录）：用于区分短暂丢包与真正失联
			uint64 Recent[2] = { LandM[2 * n], LandM[2 * n + 1] };
			for (int32 q = 0; q < N; ++q)
			{
				const FRec& R = Tab[n * N + q];
				if (R.T < -1e17 || T - R.T > FreshSlack + FreshHop * R.Hop) continue;
				Recent[0] |= R.M[0] | R.MR[0]; Recent[1] |= R.M[1] | R.MR[1];
			}
			double Unreach = FMath::CountBits(SeenM[2 * n] & ~Recent[0]) + FMath::CountBits(SeenM[2 * n + 1] & ~Recent[1]);
			uint64 Cov[2] = { LandM[2 * n], LandM[2 * n + 1] }, CovA[2] = { 0, 0 }, PendA[2] = { 0, 0 }; double PendT = 1e18;
			double Cnt = 0, S[NS] = {}, MinD = FarD;
			for (int32 q : Ord)
			{
				const FRec& R = Tab[n * N + q];
				const int32 Nm = FMath::CountBits(R.M[0]) + FMath::CountBits(R.M[1]);
				const int32 Ov = FMath::CountBits(R.M[0] & Cov[0]) + FMath::CountBits(R.M[1] & Cov[1]);
				const double Age = T - R.T;
				double W = Nm > 0 ? (double)(Nm - Ov) / Nm : (R.NMem > 0 ? 1.0 : 0.0);
				if (R.T < PendT) { CovA[0] |= PendA[0]; CovA[1] |= PendA[1]; PendA[0] = PendA[1] = 0; PendT = R.T; }
				if ((CovA[q >> 6] >> (q & 63)) & 1ull) W = 0; // 簇头已出现在严格更新的记录中：此记录作废
				if (W <= 0) { if (!bObs) Prune.Add(n * N + q); continue; }
				Tab[n * N + q].bDead = false;
				Cov[0] |= R.M[0]; Cov[1] |= R.M[1]; PendA[0] |= R.MA[0]; PendA[1] |= R.MA[1];
				Use.Add({ q, W, Age, Age <= FreshSlack + FreshHop * R.Hop });
				if (R.Cnt <= 0 || Age > DeadH) continue; // 超时记录只用于拓扑（最后已知簇结构）
				const double A = FMath::Min(Age, KinH);
				Cnt += W * R.Cnt;
				S[0] += W * R.S[0]; S[1] += W * R.S[1]; S[2] += W * R.S[2]; S[3] += W * R.S[3];
				S[4] += W * (R.S[4] + A * R.S[0]); S[5] += W * (R.S[5] + A * R.S[1]);
				S[6] += W * (R.S[6] + 2.0 * A * R.S[8] + A * A * R.S[9]); S[7] += W * R.S[7];
				MinD = FMath::Min(MinD, R.MinD);
			}
			// 保留块：只计未出现在任何活跃成员集合与已计保留集合中的个体
			double RetTot = 0; TArray<double> RetSz, RetOldSz; uint64 CovAll[2] = { 0, 0 };
			{
				uint64 CovR[2] = { Cov[0], Cov[1] };
				for (const FUse& U : Use)
				{
					const FRec& R = Tab[n * N + U.H];
					RetSz.Add(0.0); RetOldSz.Add(0.0);
					if (R.CntR <= 0) continue;
					const int32 Nm = FMath::CountBits(R.MR[0]) + FMath::CountBits(R.MR[1]);
					const int32 Ov = FMath::CountBits(R.MR[0] & CovR[0]) + FMath::CountBits(R.MR[1] & CovR[1]);
					const double W = Nm > 0 ? (double)(Nm - Ov) / Nm : 0.0;
					if (W <= 0) continue;
					CovR[0] |= R.MR[0]; CovR[1] |= R.MR[1];
					RetSz.Last() = W * R.CntR; RetOldSz.Last() = W * R.RetOld;
					if (U.Age > DeadH) continue;
					const double A = FMath::Min(U.Age, KinH);
					Cnt += W * R.CntR;
					S[0] += W * R.SR[0]; S[1] += W * R.SR[1]; S[2] += W * R.SR[2]; S[3] += W * R.SR[3];
					S[4] += W * (R.SR[4] + A * R.SR[0]); S[5] += W * (R.SR[5] + A * R.SR[1]);
					S[6] += W * (R.SR[6] + 2.0 * A * R.SR[8] + A * A * R.SR[9]); S[7] += W * R.SR[7];
					MinD = FMath::Min(MinD, R.MinDR);
					RetTot += W * R.CntR; Unreach += W * R.RetOld;
				}
				CovAll[0] = CovR[0]; CovAll[1] = CovR[1];
			}
			FVector MV; double MS, MR, MD; FVector2D MP;
			if (Cnt > 0)
			{
				MV = FVector(S[0], S[1], S[2]) / Cnt; MS = S[3] / Cnt; MP = FVector2D(S[4], S[5]) / Cnt; MR = S[6] / Cnt; MD = S[7] / Cnt;
			}
			else
			{
				const FEstPrim& P = C.UPlain[n]; MV = FVector(P.V[0], P.V[1], P.V[2]); MS = P.S; MP = FVector2D(P.P[0], P.P[1]); MR = P.R; MD = P.D; Cnt = 1;
			}
			// 拓扑：簇商图（含地面站）。链路以较新记录的报告为准（相近新鲜度时取或），
			// 久未出现的保留成员与名册缺失个体作为孤立质量；UAV 商图连通且无孤立质量时求 λ2
			if ((Rounds + n) % 4 == 0)
			{
				const int32 K = Use.Num();
				TArray<double> Wm; Wm.Init(0.0, K * K);
				// 个体归属：包含该个体的最新记录（成员集合优先，其次保留块）
				TArray<int32> Own; Own.Init(-1, N);
				for (int32 a = 0; a < K; ++a)
				{
					const FRec& Ra = Tab[n * N + Use[a].H];
					for (int32 j = 0; j < N; ++j) if (Own[j] < 0 && ((Ra.MA[j >> 6] >> (j & 63)) & 1ull)) Own[j] = a;
				}
				for (int32 a = 0; a < K; ++a)
				{
					const FRec& Ra = Tab[n * N + Use[a].H];
					for (int32 j = 0; j < N; ++j) if (Own[j] < 0 && ((Ra.MR[j >> 6] >> (j & 63)) & 1ull)) Own[j] = a;
				}
				TArray<double> RepW; RepW.Init(0.0, K * K);
				for (int32 a = 0; a < K; ++a)
				{
					const FRec& Ra = Tab[n * N + Use[a].H];
					for (int32 e = 0; e < Ra.AdjH.Num(); ++e)
					{
						const int32 j = Ra.AdjH[e];
						if (j < 0 || j >= N || Own[j] < 0 || Own[j] == a) continue;
						RepW[a * K + Own[j]] += Ra.AdjW[e];
					}
				}
				auto Rep = [&](int32 a, int32 b) -> double { return RepW[a * K + b]; };
				for (int32 a = 0; a < K; ++a)
					for (int32 b = a + 1; b < K; ++b)
					{
						const double Wab = Rep(a, b), Wba = Rep(b, a);
						double Wv;
						if (FMath::Abs(Use[a].Age - Use[b].Age) <= 2.0) Wv = (Wab > 0 && Wba > 0) ? 0.5 * (Wab + Wba) : FMath::Max(Wab, Wba);
						else Wv = Use[a].Age < Use[b].Age ? Wab : Wba;
						if (Wv <= 0) continue;
						Wm[a * K + b] = Wm[b * K + a] = Wv;
					}
				TArray<double> Sz; Sz.SetNum(K); double Tot = 0, Iso = 0, IsoMax = 0; uint64 PresA[2] = { CovAll[0], CovAll[1] }; double RetBlk = 0;
				for (int32 a = 0; a < K; ++a)
				{
					const FRec& Ra = Tab[n * N + Use[a].H];
					Sz[a] = Use[a].W * FMath::Max(Ra.Cnt, (double)Ra.NMem) + (IsoMode >= 1 ? RetSz[a] : RetSz[a] - RetOldSz[a]);
					PresA[0] |= Ra.MA[0]; PresA[1] |= Ra.MA[1];
					Tot += Sz[a]; if (IsoMode == 0) { Iso += RetOldSz[a]; IsoMax = FMath::Max(IsoMax, RetOldSz[a]); } else RetBlk += RetOldSz[a];
				}
				const double Missing = FMath::CountBits(SeenM[2 * n] & ~PresA[0]) + FMath::CountBits(SeenM[2 * n + 1] & ~PresA[1]);
				Iso += Missing; IsoMax = FMath::Max(IsoMax, Missing > 0 ? 1.0 : 0.0);
				Tot += Iso;
				auto IsB = [&](int32 a) -> bool
				{
					const FRec& Ra = Tab[n * N + Use[a].H];
					if (LandT[n] > Ra.T) return ((BaseLM[2 * n] & Ra.MA[0]) | (BaseLM[2 * n + 1] & Ra.MA[1])) != 0;
					return Ra.bBase;
				};
				TArray<int32> Cp; Cp.Init(-1, K + 1); double Best = 0;
				for (int32 s = 0; s <= K; ++s)
				{
					if (Cp[s] >= 0) continue;
					TArray<int32> St = { s }; Cp[s] = s; double Szc = 0;
					while (St.Num())
					{
						const int32 c = St.Pop();
						if (c < K) Szc += Sz[c];
						for (int32 t = 0; t <= K; ++t)
						{
							if (Cp[t] >= 0) continue;
							bool bE = false;
							if (c < K && t < K) bE = Wm[c * K + t] > 0;
							else if (c < K && t == K) bE = IsB(c);
							else if (c == K && t < K) bE = IsB(t);
							if (bE) { Cp[t] = s; St.Push(t); }
						}
					}
					Best = FMath::Max(Best, Szc);
				}
				Best = FMath::Max(Best, IsoMax);
				int32 NCompU = 0;
				TArray<int32> Cu; Cu.Init(-1, K);
				for (int32 s = 0; s < K; ++s)
				{
					if (Cu[s] >= 0) continue;
					NCompU++;
					TArray<int32> St = { s }; Cu[s] = s;
					while (St.Num()) { const int32 c = St.Pop(); for (int32 t = 0; t < K; ++t) if (Cu[t] < 0 && Wm[c * K + t] > 0) { Cu[t] = s; St.Push(t); } }
				}
				double L2 = 0;
				double L2InMin = 1e9;
				for (int32 a = 0; a < K; ++a) { const FRec& Ra = Tab[n * N + Use[a].H]; if (Ra.NMem >= 2) L2InMin = FMath::Min(L2InMin, Ra.L2In); }
				const bool bConn = NCompU == 1 && (IsoMode == 2 ? Missing < 0.5 : Iso + RetBlk < 0.5);
				if (!bConn) L2 = 0;
				else if (TopoMode == 1 && C.L2Link.IsValidIndex(n)) L2 = C.L2Link[n];
				else if (K == 1) L2 = L2InMin < 1e8 ? L2InMin : 0.0;
				else
				{
					TArray<double> A; A.Init(0.0, K * K);
					for (int32 a = 0; a < K; ++a)
					{
						double Dg = 0;
						for (int32 b = 0; b < K; ++b) if (b != a) { Dg += Wm[a * K + b]; A[a * K + b] = -Wm[a * K + b] / FMath::Sqrt(FMath::Max(Sz[a], 0.5) * FMath::Max(Sz[b], 0.5)); }
						A[a * K + a] = Dg / FMath::Max(Sz[a], 0.5);
					}
					TArray<double> Ev; SymEig(A, K, Ev);
					const double Lq = FMath::Max(1e-9, Ev[1]);
					// 两级串联近似：簇间（商图上界）与最弱簇内连通度
					if (L2Mode == 1) L2 = L2Scale * Lq;
					else if (L2Mode == 2) L2 = L2Scale * (L2InMin < 1e8 ? FMath::Min(Lq, L2InMin) : Lq);
					else L2 = L2Scale / (1.0 / Lq + (L2InMin < 1e8 ? 1.0 / FMath::Max(1e-9, L2InMin) : 0.0));
				}
				Tot = FMath::Max(Tot, Roster);
				Topo[n] = FVector2D(Tot > 0 ? Best / Tot : 1.0, L2);
				DbgK[n] = K; DbgC[n] = NCompU; DbgF[n] = (int32)Missing;
			}
			double Phi[6];
			EvalSci(Phi, MV, MS, MP, MR, MD, Cnt, MinD, Topo[n].X, Topo[n].Y, C.TaskEst[n], C.Weights);
			for (int32 m = 0; m < 6; ++m) Out[n].Est[m] = Out[n].Lo[m] = Out[n].Hi[m] = (float)Phi[m];
			Out[n].Dbg[0] = (float)Use.Num(); Out[n].Dbg[1] = (float)Cnt;
			for (int32 x : Prune) Tab[x].bDead = true; // 墓碑：保留时间戳，阻止旧副本被重新并入
		}
	}

private:
	int32 N = 0, Rounds = 0;
	TArray<FRec> Tab;
	TArray<int32> Decl, Decl0;
	TArray<double> HeadT, NoMemT;
	TArray<FMem> Mem;
	TArray<TArray<int32>> AdjH0, InJ0; TArray<TArray<float>> AdjW0, InW0; TArray<uint8> Base0;
	TArray<uint64> LandM, BaseLM; TArray<double> LandT, StaT;
	TArray<int32> NbDecl; TArray<double> NbDeclT, BaseT; TArray<uint64> SeenM;
	TArray<FVector2D> Topo;
	TArray<int32> Cursor;
	TArray<int32> Prune;
	TArray<int32> DbgK, DbgC, DbgF;
	// 多跳区域
	struct FAgg { FRec R; TArray<int32> EA, EB; TArray<float> EW; };
	TArray<int32> Dist, Dist0, Par, Par0, NbDist, NbPar;
	TArray<FAgg> Agg, Agg0, Kid;

	// 多跳成簇：邻居提供（簇头, 距离+1 ≤ Hk）中取最低编号簇头，次取最短距离、最强链路；不接受以自己为父的邻居（防环）
	void RegionCluster(const FEstContext& C)
	{
		const double T = C.T;
		for (int32 i = 0; i < N; ++i)
		{
			if (!C.Active[i]) { Decl[i] = -1; Dist[i] = 0; Par[i] = -1; continue; }
			for (int32 k = 0; k < C.Nb[i].Num(); ++k)
			{
				const int32 j = C.Nb[i][k];
				if (j >= N || !C.Got[i][k] || !C.Active[j]) continue;
				NbDecl[i * N + j] = Decl0[j]; NbDist[i * N + j] = Dist0[j]; NbPar[i * N + j] = Par0[j]; NbDeclT[i * N + j] = T;
			}
			int32 H = i, D = 0, P = -1; double Qb = -1;
			int32 Hc = -1, Dc = 0, Pc = -1; double Qc = -1; bool bKids = false;
			for (int32 k = 0; k < C.Nb[i].Num(); ++k)
			{
				const int32 j = C.Nb[i][k];
				if (j >= N || T - NbDeclT[i * N + j] > HoldT) continue;
				if (NbPar[i * N + j] == i) { bKids = true; continue; }
				const int32 Hj = NbDecl[i * N + j], Dj = NbDist[i * N + j] + 1;
				if (Hj < 0 || Hj == i || Dj > Hk) continue;
				const double Q = C.Qw[i][k];
				if (Hj < H || (Hj == H && (Dj < D || (Dj == D && Q > Qb)))) { H = Hj; D = Dj; P = j; Qb = Q; }
				if (Hj == Decl0[i] && (Hc < 0 || Dj < Dc || (Dj == Dc && Q > Qc))) { Hc = Hj; Dc = Dj; Pc = j; Qc = Q; }
			}
			// 保持（滞回）：现簇头仍可达则不换；簇头有子节点时不让位
			if (bSticky)
			{
				if (Decl0[i] == i && bKids) { H = i; }
				else if (Decl0[i] != i && Hc >= 0) { H = Hc; D = Dc; P = Pc; }
			}
			Decl[i] = H; Dist[i] = H == i ? 0 : D; Par[i] = H == i ? -1 : P;
		}
	}

	static void AddSums(double* Dst, const double* Src, double A, double W = 1.0)
	{
		Dst[0] += W * Src[0]; Dst[1] += W * Src[1]; Dst[2] += W * Src[2]; Dst[3] += W * Src[3];
		Dst[4] += W * (Src[4] + A * Src[0]); Dst[5] += W * (Src[5] + A * Src[1]);
		Dst[6] += W * (Src[6] + 2.0 * A * Src[8] + A * A * Src[9]); Dst[7] += W * Src[7];
		Dst[8] += W * (Src[8] + A * Src[9]); Dst[9] += W * Src[9];
	}

	// 子树汇总：本机原语 + 子节点上一轮的子树汇总（HoldT 内为活跃，超时至 RetH 内整体转入保留块）
	void RegionAggregate(const FEstContext& C)
	{
		const double T = C.T;
		for (int32 i = 0; i < N; ++i)
		{
			FAgg& A = Agg[i]; A = FAgg();
			if (!C.Active[i]) continue;
			for (int32 k = 0; k < C.Nb[i].Num(); ++k)
			{
				const int32 c = C.Nb[i][k];
				if (c >= N || !C.Got[i][k] || !C.Active[c]) continue;
				FAgg& Kc = Kid[i * N + c];
				if (Par0[c] == i && Decl0[c] == Decl[i]) { Kc = Agg0[c]; Kc.R.T = T; }
				else Kc.R.T = -1e18; // 子节点已改投其他父节点 / 区域
			}
			FRec& R = A.R; R.T = T; R.Hop = 0;
			auto Bit = [](uint64* M, int32 j) { M[j >> 6] |= (1ull << (j & 63)); };
			// 本机
			R.NMem = 1; Bit(R.MA, i); R.bBase = Base0[i] != 0;
			if (C.Counted[i])
			{
				const FEstPrim& P = C.UPlain[i];
				Bit(R.M, i); R.Cnt = 1;
				R.S[0] = P.V[0]; R.S[1] = P.V[1]; R.S[2] = P.V[2]; R.S[3] = P.S; R.S[4] = P.P[0]; R.S[5] = P.P[1];
				R.S[6] = P.P[0] * P.P[0] + P.P[1] * P.P[1]; R.S[7] = P.D; R.S[8] = P.P[0] * P.V[0] + P.P[1] * P.V[1]; R.S[9] = P.V[0] * P.V[0] + P.V[1] * P.V[1];
				R.MinD = P.D;
			}
			R.AdjH = AdjH0[i]; R.AdjW = AdjW0[i];
			for (int32 e = 0; e < InJ0[i].Num(); ++e) { A.EA.Add(FMath::Min(i, InJ0[i][e])); A.EB.Add(FMath::Max(i, InJ0[i][e])); A.EW.Add(InW0[i][e]); }
			auto Over = [](const uint64* X, const uint64* Y) { return ((X[0] & Y[0]) | (X[1] & Y[1])) != 0; };
			for (int32 c = 0; c < N; ++c)
			{
				const FAgg& Kc = Kid[i * N + c];
				if (c == i || Kc.R.T < -1e17) continue;
				const double Ag = T - Kc.R.T;
				const FRec& Q = Kc.R;
				if (Ag <= HoldT)
				{
					if (Over(Q.MA, R.MA) || Over(Q.MA, R.MR)) continue; // 重复计数保护：成员已由其他子树报告
					R.NMem += Q.NMem; R.MA[0] |= Q.MA[0]; R.MA[1] |= Q.MA[1]; R.M[0] |= Q.M[0]; R.M[1] |= Q.M[1];
					R.Cnt += Q.Cnt; AddSums(R.S, Q.S, 0.0); R.MinD = FMath::Min(R.MinD, Q.MinD); R.bBase |= Q.bBase;
					for (int32 a = 0; a < Q.AdjH.Num(); ++a)
					{
						const int32 Ix = R.AdjH.Find(Q.AdjH[a]);
						if (Ix == INDEX_NONE) { R.AdjH.Add(Q.AdjH[a]); R.AdjW.Add(Q.AdjW[a]); } else R.AdjW[Ix] = FMath::Max(R.AdjW[Ix], Q.AdjW[a]);
					}
					A.EA.Append(Kc.EA); A.EB.Append(Kc.EB); A.EW.Append(Kc.EW);
					if (Q.CntR > 0 && !Over(Q.MR, R.MA) && !Over(Q.MR, R.MR))
					{
						R.CntR += Q.CntR; AddSums(R.SR, Q.SR, 0.0); R.MinDR = FMath::Min(R.MinDR, Q.MinDR); R.RetOld += Q.RetOld;
						R.MR[0] |= Q.MR[0]; R.MR[1] |= Q.MR[1];
					}
				}
				else if (bRetain && !bObs && Ag <= FMath::Min(DeadH, RetH))
				{
					// 沉默子树：活跃部分按速度外推后与其保留块一并转入保留块
					const uint64 Mx[2] = { Q.M[0] | Q.MR[0], Q.M[1] | Q.MR[1] };
					if (Over(Mx, R.MA) || Over(Mx, R.MR)) continue;
					const double Ae = FMath::Min(Ag, KinH);
					R.CntR += Q.Cnt + Q.CntR; AddSums(R.SR, Q.S, Ae); AddSums(R.SR, Q.SR, Ae);
					R.MinDR = FMath::Min(R.MinDR, FMath::Min(Q.MinD, Q.MinDR));
					R.RetOld += Ag > FreshSlack ? Q.Cnt + Q.CntR : Q.RetOld;
					R.MR[0] |= Mx[0]; R.MR[1] |= Mx[1];
				}
			}
			// 簇外邻接去掉已在本子树内的个体
			for (int32 a = R.AdjH.Num() - 1; a >= 0; --a) if ((R.MA[R.AdjH[a] >> 6] >> (R.AdjH[a] & 63)) & 1ull) { R.AdjH.RemoveAt(a); R.AdjW.RemoveAt(a); }
			// 边表去重（保留较大权重）
			{
				TMap<int32, float> Em;
				for (int32 e = 0; e < A.EA.Num(); ++e) { float& W = Em.FindOrAdd(A.EA[e] * N + A.EB[e]); W = FMath::Max(W, A.EW[e]); }
				A.EA.Reset(); A.EB.Reset(); A.EW.Reset();
				for (const auto& P : Em) { A.EA.Add(P.Key / N); A.EB.Add(P.Key % N); A.EW.Add(P.Value); }
			}
		}
		Agg0 = Agg;
		// 区域头生成记录：簇内 λ2 由边表计算；簇外邻接若以位图编码则权重取均值
		for (int32 h = 0; h < N; ++h)
		{
			if (!C.Active[h] || Decl[h] != h) continue;
			FRec R = Agg[h].R;
			TArray<int32> Ids;
			for (int32 j = 0; j < N; ++j) if ((R.MA[j >> 6] >> (j & 63)) & 1ull) Ids.Add(j);
			const int32 K = Ids.Num();
			R.L2In = 0;
			if (K >= 2)
			{
				TArray<double> L; L.Init(0.0, K * K);
				const FAgg& A = Agg[h];
				for (int32 e = 0; e < A.EA.Num(); ++e)
				{
					const int32 a = Ids.Find(A.EA[e]), b = Ids.Find(A.EB[e]);
					if (a == INDEX_NONE || b == INDEX_NONE || a == b) continue;
					const double w = A.EW[e];
					L[a * K + b] -= w; L[b * K + a] -= w; L[a * K + a] += w; L[b * K + b] += w;
				}
				TArray<double> Ev; SymEig(L, K, Ev);
				R.L2In = FMath::Max(0.0, Ev[1]);
			}
			if (3 * R.AdjH.Num() > (N + 7) / 8 + 1 && R.AdjW.Num())
			{
				double Mw = 0; for (float w : R.AdjW) Mw += w; Mw /= R.AdjW.Num();
				for (float& w : R.AdjW) w = (float)Mw;
			}
			Tab[h * N + h] = R;
		}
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
	// 第五轮：Flooding 等预算调参网格（外推时域 × 陈旧超时）与按年龄衰减加权
	for (double Kh : { 0.0, 5.0, 15.0 })
		for (double Dh : { 10.0, 30.0, 60.0 })
		{
			if (Kh == 15.0 && Dh == 30.0) continue; // 即默认 Flooding
			TSharedPtr<FFloodEstimator> F = MakeShared<FFloodEstimator>(false); F->KinH = Kh; F->DeadH = Dh;
			F->Name = FString::Printf(TEXT("Flood-k%g-d%g"), Kh, Dh); Methods.Add(F);
		}
	{ TSharedPtr<FFloodEstimator> F = MakeShared<FFloodEstimator>(false); F->bLinkTopo = true; F->Name = TEXT("Flood-LS"); Methods.Add(F); }
	for (double Tw : { 5.0, 15.0 })
	{
		TSharedPtr<FFloodEstimator> F = MakeShared<FFloodEstimator>(false); F->DecayTau = Tw; F->DeadH = 60.0;
		F->Name = FString::Printf(TEXT("Flood-w%g"), Tw); Methods.Add(F);
	}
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
	Stat(TEXT("AMDE-TP1"), [](FStatConfig& c) { c.TrajOrder = 1; });
	Stat(TEXT("AMDE-ST"), [](FStatConfig& c) { c.Strata = 16; });
	Stat(TEXT("AMDE-inc"), [](FStatConfig& c) { c.bInc = true; });
	Stat(TEXT("AMDE-rsfix"), [](FStatConfig& c) { c.bRhoDrop = true; });
	Stat(TEXT("AMDE-hold-rsfix"), [](FStatConfig& c) { c.bRhoDrop = true; c.HoldK = 0.1; });
	Stat(TEXT("AMDE-PI-rsfix"), [](FStatConfig& c) { c.bRhoDrop = true; c.bPowerIter = true; });
	Stat(TEXT("AMDE-xs"), [](FStatConfig& c) { c.bExclSelf = true; });
	Stat(TEXT("AMDE-hold"), [](FStatConfig& c) { c.HoldK = 0.1; });
	Stat(TEXT("AMDE-TP1-hold"), [](FStatConfig& c) { c.TrajOrder = 1; c.HoldK = 0.1; });
	Stat(TEXT("AMDE-hold03"), [](FStatConfig& c) { c.HoldK = 0.3; });
	Stat(TEXT("AMDE-PI-hold"), [](FStatConfig& c) { c.bPowerIter = true; c.HoldK = 0.1; });
	Stat(TEXT("AMDE-PI-TP1-hold"), [](FStatConfig& c) { c.bPowerIter = true; c.TrajOrder = 1; c.HoldK = 0.1; });
	Stat(TEXT("AMDE-inc-hold"), [](FStatConfig& c) { c.bInc = true; c.HoldK = 0.1; });
	Stat(TEXT("AMDE-inc-hold-nP"), [](FStatConfig& c) { c.bInc = true; c.HoldK = 0.1; c.bProxy = false; });
	Stat(TEXT("AMDE-inc-hold0"), [](FStatConfig& c) { c.bInc = true; c.HoldK = 0.01; });
	Stat(TEXT("AMDE-mixdiag"), [](FStatConfig& c) { c.bAttack = true; c.bInc = false; });
	Stat(TEXT("AMDE-inc-g01"), [](FStatConfig& c) { c.bInc = true; c.GMin = 0.01; });
	Stat(TEXT("AMDE-inc-g1"), [](FStatConfig& c) { c.bInc = true; c.GMin = 0.1; });
	Stat(TEXT("AMDE-PI-inc"), [](FStatConfig& c) { c.bPowerIter = true; c.bInc = true; });
	Stat(TEXT("AMDE-STv"), [](FStatConfig& c) { c.Strata = 16; c.bStrataPos = false; });
	Stat(TEXT("AMDE-PI-ST"), [](FStatConfig& c) { c.bPowerIter = true; c.Strata = 16; });
	Stat(TEXT("AMDE-PI-STv"), [](FStatConfig& c) { c.bPowerIter = true; c.Strata = 16; c.bStrataPos = false; });
	Stat(TEXT("AMDE-mix4"), [](FStatConfig& c) { c.MixRep = 4; });
	Stat(TEXT("AMDE-orEMA"), [](FStatConfig& c) { c.OracleAdd = 1; });
	Stat(TEXT("AMDE-orComp"), [](FStatConfig& c) { c.OracleAdd = 3; });
	Stat(TEXT("AMDE-hold-k05"), [](FStatConfig& c) { c.HoldK = 0.05; });
	Stat(TEXT("AMDE-hold-t90"), [](FStatConfig& c) { c.HoldK = 0.1; c.HoldThr = 0.9; });
	Stat(TEXT("AMDE-hold-t99"), [](FStatConfig& c) { c.HoldK = 0.1; c.HoldThr = 0.99; });
	Stat(TEXT("AMDE-PI-z05"), [](FStatConfig& c) { c.bPowerIter = true; c.PiStep = 0.05; });
	Stat(TEXT("AMDE-PI-z30"), [](FStatConfig& c) { c.bPowerIter = true; c.PiStep = 0.3; });
	Stat(TEXT("AMDE-PI-k1"), [](FStatConfig& c) { c.bPowerIter = true; c.PiK3 = 1.0; });
	Stat(TEXT("AMDE-PI-k4"), [](FStatConfig& c) { c.bPowerIter = true; c.PiK3 = 4.0; });
	Stat(TEXT("AMDE-orNow"), [](FStatConfig& c) { c.OracleAdd = 2; });
	Stat(TEXT("AMDE-orEMA-TP1"), [](FStatConfig& c) { c.OracleAdd = 1; c.TrajOrder = 1; });
	Stat(TEXT("AMDE-mix16"), [](FStatConfig& c) { c.MixRep = 16; });
	Stat(TEXT("AMDE-g01"), [](FStatConfig& c) { c.GMin = 0.01; c.GMax = 0.1; });
	Stat(TEXT("AMDE-TP2"), [](FStatConfig& c) { c.TrajOrder = 2; });
	Stat(TEXT("AMDE-PI-TP1"), [](FStatConfig& c) { c.bPowerIter = true; c.TrajOrder = 1; });
	Stat(TEXT("AMDE-TP1-g01"), [](FStatConfig& c) { c.TrajOrder = 1; c.GMin = 0.01; });
	Stat(TEXT("AMDE-TP1-g1"), [](FStatConfig& c) { c.TrajOrder = 1; c.GMin = 0.1; });
	Stat(TEXT("AMDE-atk-m1000"), [](FStatConfig& c) { c.bAttack = true; c.MaskStd = 1000.0; });
	Stat(TEXT("AMDE-atk-m3000"), [](FStatConfig& c) { c.bAttack = true; c.MaskStd = 3000.0; });
	// ---- 掩码精度代价（sweep12mask）：更细的 σ 网格与 AMDE-PI 加掩码 ----
	for (double Sg : { 500.0, 2000.0, 6000.0 })
		Stat(*FString::Printf(TEXT("AMDE-atk-m%g"), Sg), [Sg](FStatConfig& c) { c.bAttack = true; c.MaskStd = Sg; });
	for (double Sg : { 1000.0, 3000.0, 6000.0 })
		Stat(*FString::Printf(TEXT("AMDE-PI-m%g"), Sg), [Sg](FStatConfig& c) { c.bPowerIter = true; c.MaskStd = Sg; });
	// ---- TCYB 第三轮：鲁棒动态平均一致性基线（PI-DAC，Freeman 等 2006）与 Flooding 新鲜安全混合基线 ----
	for (double Gm : { 0.05, 0.2 }) for (double Ki : { 0.1, 0.3 })
		Stat(*FString::Printf(TEXT("PIDAC-g%g-i%g"), Gm, Ki), [Gm, Ki](FStatConfig& c) { c.Mode = EAddMode::PiDac; c.bRS = false; c.bAdaptive = false; c.bProxy = false; c.FGain = 0.5; c.FLeak = Gm; c.PKi = Ki; });
	for (double Sh : { 2.0, 5.0 })
	{
		TSharedPtr<FFloodEstimator> F = MakeShared<FFloodEstimator>(false); F->KinH = 15.0; F->DeadH = 60.0; F->SafeH = Sh;
		F->Name = FString::Printf(TEXT("Flood-k15-d60-s%g"), Sh); Methods.Add(F);
	}
	// ---- TCYB 第三轮 b：分量目标读出 AMDE-C（无代理注入；分区时按可达比例加快遗忘，或全程较大遗忘率）----
	for (double Kr : { 3.0, 10.0 })
	{
		Stat(*FString::Printf(TEXT("AMDE-C-k%g"), Kr), [Kr](FStatConfig& c) { c.bProxy = false; c.HoldK = Kr; });
		Stat(*FString::Printf(TEXT("AMDE-PI-C-k%g"), Kr), [Kr](FStatConfig& c) { c.bPowerIter = true; c.bProxy = false; c.HoldK = Kr; });
	}
	// 分量释放 + 代理：全部沉默个体（60 s）或只代理记录不超过 5 / 15 s 的沉默个体
	Stat(TEXT("AMDE-C-p-k10"), [](FStatConfig& c) { c.HoldK = 10.0; });
	Stat(TEXT("AMDE-C-p5-k10"), [](FStatConfig& c) { c.HoldK = 10.0; c.ProxyAge = 5.0; });
	Stat(TEXT("AMDE-C-p15-k10"), [](FStatConfig& c) { c.HoldK = 10.0; c.ProxyAge = 15.0; });
	Stat(TEXT("AMDE-PI-C-p5-k10"), [](FStatConfig& c) { c.bPowerIter = true; c.HoldK = 10.0; c.ProxyAge = 5.0; });
	Stat(TEXT("AMDE-PI-C-p15-k10"), [](FStatConfig& c) { c.bPowerIter = true; c.HoldK = 10.0; c.ProxyAge = 15.0; });
	for (double Gm : { 0.1, 0.3 })
	{
		Stat(*FString::Printf(TEXT("AMDE-C-g%g"), Gm), [Gm](FStatConfig& c) { c.bProxy = false; c.GMin = Gm; c.GMax = FMath::Max(Gm, 0.3); });
		Stat(*FString::Printf(TEXT("AMDE-PI-C-g%g"), Gm), [Gm](FStatConfig& c) { c.bPowerIter = true; c.bProxy = false; c.GMin = Gm; c.GMax = FMath::Max(Gm, 0.3); });
	}
	// ---- 第四轮：簇记录泛洪（Cell） ----
	auto Cell = [&](const FString& Nm, TFunctionRef<void(FCellEstimator&)> Ed) { TSharedPtr<FCellEstimator> E = MakeShared<FCellEstimator>(Nm); Ed(*E); Methods.Add(E); };
	Cell(TEXT("Cell"), [](FCellEstimator&) {});
	Cell(TEXT("Cell-LS"), [](FCellEstimator& e) { e.TopoMode = 1; });
	Cell(TEXT("Cell-F"), [](FCellEstimator& e) { e.bObs = true; });
	Cell(TEXT("Cell-i1"), [](FCellEstimator& e) { e.IsoMode = 1; });
	Cell(TEXT("Cell-L1"), [](FCellEstimator& e) { e.L2Mode = 1; });
	Cell(TEXT("Cell-L2"), [](FCellEstimator& e) { e.L2Mode = 2; });
	Cell(TEXT("Cell-i2"), [](FCellEstimator& e) { e.IsoMode = 2; });
	for (double Kh : { 0.0, 15.0 })
		for (double Dh : { 10.0, 30.0, 60.0 })
		{
			if (Kh == 15.0 && Dh == 60.0) continue;
			Cell(FString::Printf(TEXT("Cell-k%g-d%g"), Kh, Dh), [Kh, Dh](FCellEstimator& e) { e.KinH = Kh; e.DeadH = Dh; });
		}
	for (int32 B : { 256, 512, 1024 }) Cell(FString::Printf(TEXT("Cell-B%d"), B), [B](FCellEstimator& e) { e.Budget = B; });
	// 多跳区域汇总泛洪（Region）：区域半径 h 跳；全局目标长保留（d1e4），可观测目标短超时（k0-d10）
	for (int32 B : { 256, 512 })
	{
		TSharedPtr<FFloodEstimator> Fg = MakeShared<FFloodEstimator>(false, B); Fg->KinH = 15.0; Fg->DeadH = 1e4; Fg->Name = FString::Printf(TEXT("Flood-g-B%d"), B); Methods.Add(Fg);
		TSharedPtr<FFloodEstimator> Fo = MakeShared<FFloodEstimator>(false, B); Fo->KinH = 0.0; Fo->DeadH = 10.0; Fo->Name = FString::Printf(TEXT("Flood-o-B%d"), B); Methods.Add(Fo);
	}
	for (double Dh : { 120.0, 10000.0 })
	{
		Cell(FString::Printf(TEXT("Cell-k15-d%g"), Dh), [Dh](FCellEstimator& e) { e.DeadH = Dh; });
		Cell(FString::Printf(TEXT("Cell-k15-d%g-i1"), Dh), [Dh](FCellEstimator& e) { e.DeadH = Dh; e.IsoMode = 1; });
		Cell(FString::Printf(TEXT("Cell-k15-d%g-r1e4"), Dh), [Dh](FCellEstimator& e) { e.DeadH = Dh; e.RetH = 1e4; });
		TSharedPtr<FFloodEstimator> F = MakeShared<FFloodEstimator>(false); F->KinH = 15.0; F->DeadH = Dh;
		F->Name = FString::Printf(TEXT("Flood-k15-d%g"), Dh); Methods.Add(F);
	}
	// 预测式事件触发泛洪（PF）：默认 重连同步 3 s、每版本转发 2 次、预算模式补满
	auto PF = [&](const FString& Nm, int32 B, TFunctionRef<void(FPredFloodEstimator&)> Ed) { TSharedPtr<FPredFloodEstimator> E = MakeShared<FPredFloodEstimator>(B); E->Name = Nm; E->SyncGap = 3; E->Rep = 2; E->bFill = B > 0; Ed(*E); Methods.Add(E); };
	PF(TEXT("PF"), 0, [](FPredFloodEstimator&) {});
	PF(TEXT("PF-r1"), 0, [](FPredFloodEstimator& e) { e.Rep = 1; });
	PF(TEXT("PF-ns"), 0, [](FPredFloodEstimator& e) { e.SyncGap = 0; });
	PF(TEXT("PF-ns-r1"), 0, [](FPredFloodEstimator& e) { e.SyncGap = 0; e.Rep = 1; });
	PF(TEXT("PF-e8"), 0, [](FPredFloodEstimator& e) { e.EpsP = 8; e.EpsV = 0.4; e.EpsD = 8; });
	PF(TEXT("PF-e50"), 0, [](FPredFloodEstimator& e) { e.EpsP = 50; e.EpsV = 2.5; e.EpsD = 50; });
	PF(TEXT("PF-h10"), 0, [](FPredFloodEstimator& e) { e.Hb = 10; });
	PF(TEXT("PF-fifo"), 0, [](FPredFloodEstimator& e) { e.bFifo = true; });
	PF(TEXT("PF-d0"), 0, [](FPredFloodEstimator& e) { e.DMode = 0; });
	// 保留网格（与 Flooding 同网格，各自按目标与规模调优）
	for (int32 B : { 0, 256, 512 })
		for (const FVector& KD : { FVector(0, 10, 0), FVector(15, 10, 0), FVector(15, 30, 0), FVector(15, 1e4, 0), FVector(0, 10, 30), FVector(15, 10, 30) })
		{
			const FString Bs = B > 0 ? FString::Printf(TEXT("-B%d"), B) : FString();
			const FString Ks = KD.Z > 0 ? FString::Printf(TEXT("-k%g-d%g-t%g"), KD.X, KD.Y, KD.Z) : FString::Printf(TEXT("-k%g-d%g"), KD.X, KD.Y);
			PF(FString::Printf(TEXT("PF%s%s"), *Bs, *Ks), B, [KD](FPredFloodEstimator& e) { e.KinH = KD.X; e.DeadH = KD.Y; e.TopoH = KD.Z; });
			if (B > 0) PF(FString::Printf(TEXT("PF%s-fifo%s"), *Bs, *Ks), B, [KD](FPredFloodEstimator& e) { e.KinH = KD.X; e.DeadH = KD.Y; e.TopoH = KD.Z; e.bFifo = true; });
			// 精简版（PFl）：每版本只转发一次、无重连同步
			PF(FString::Printf(TEXT("PFl%s%s"), *Bs, *Ks), B, [KD](FPredFloodEstimator& e) { e.KinH = KD.X; e.DeadH = KD.Y; e.TopoH = KD.Z; e.Rep = 1; e.SyncGap = 0; });
			if (B > 0 || KD.Z > 0)
			{
				TSharedPtr<FFloodEstimator> F = MakeShared<FFloodEstimator>(false, B); F->KinH = KD.X; F->DeadH = KD.Y; F->TopoH = KD.Z;
				F->Name = FString::Printf(TEXT("Flood%s%s"), *Bs, *Ks); Methods.Add(F);
			}
		}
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
	C.Group.Init(0, N); C.Active.Init(0, N); C.Counted.Init(0, N); C.Landed.Init(0, N); C.Relay.Init(0, N); C.Pos.SetNum(N);
	for (int32 i = 0; i < N; ++i)
	{
		const FUavSim& U = M.Uavs[i];
		C.Active[i] = U.IsActive();
		C.Counted[i] = U.IsActive() && U.State != EUavState::Assemble; C.Group[i] = U.Group;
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
	// 可观测目标：每架机所在连通分量（通信图，含地面站）内计入个体的运动 / 空间 / 安全分量；拓扑与任务沿用全局真值
	TArray<FCohesion> CT; CT.SetNum(C.N);
	{
		const int32 NN = C.Nb.Num();
		TArray<int32> Comp; Comp.Init(-1, NN);
		for (int32 s0 = 0; s0 < NN; ++s0)
		{
			if (Comp[s0] >= 0 || (s0 < C.N && !C.Active[s0])) continue;
			TArray<int32> St = { s0 }, Mem; Comp[s0] = s0;
			while (St.Num()) { const int32 c = St.Pop(); if (c < C.N && C.Counted[c]) Mem.Add(c); for (int32 t : C.Nb[c]) if (Comp[t] < 0 && (t >= C.N || C.Active[t])) { Comp[t] = s0; St.Push(t); } }
			if (!Mem.Num()) continue;
			FVector MV = FVector::ZeroVector; double MS = 0, MR = 0, MD = 0, MinD = FarD; FVector2D MP(0, 0);
			for (int32 i : Mem)
			{
				const FEstPrim& P = C.UPlain[i];
				MV += FVector(P.V[0], P.V[1], P.V[2]); MS += P.S; MP += FVector2D(P.P[0], P.P[1]); MR += P.R;
				double Nd = FarD;
				for (int32 j : Mem) if (j != i) Nd = FMath::Min(Nd, FVector::Dist(C.Pos[i], C.Pos[j]));
				if (Mem.Num() > 1) { MD += Nd; MinD = FMath::Min(MinD, Nd); }
			}
			const double K = Mem.Num();
			MV /= K; MS /= K; MP /= K; MR /= K; MD /= K;
			double Phi[6];
			EvalSci(Phi, MV, MS, MP, MR, MD, K, MinD, 1.0, 0.0, 0.0, C.Weights);
			Phi[3] = C.Truth[3]; Phi[4] = C.Truth[4]; Phi[5] = GeoSci(Phi, C.Weights);
			for (int32 i : Mem) for (int32 m = 0; m < 6; ++m) CT[i][m] = (float)Phi[m];
		}
	}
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
				S.CMae[m] += FMath::Abs(E.Out[i].Est[m] - CT[i][m]);
			}
		}
		if (S.N) for (int32 m = 0; m < 6; ++m) { S.Mae[m] /= S.N; S.CMae[m] /= S.N; S.Bias[m] /= S.N; S.Cover[m] /= S.N; S.Width[m] /= S.N; }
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
	const FString H1 = TEXT("t,method,n,last_event") + Cols(TEXT("truth")) + Cols(TEXT("mae")) + Cols(TEXT("bias")) + Cols(TEXT("maxe")) + Cols(TEXT("cover")) + Cols(TEXT("width")) + TEXT(",bytes,maxbytes,diam,ncomp") + Cols(TEXT("cmae")) + TEXT("\n");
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
			+ FString::Printf(TEXT(",%.1f,%.0f,%d,%d"), S.Bytes, S.MaxBytes, C.Diam, C.NComp) + Six(S.CMae) + TEXT("\n");
	}
	FTCHARToUTF8 A(*Sum);
	SumFile->Write((const uint8*)A.Get(), A.Length());

	// 多方法逐机估计
	{
		static const TCHAR* Logged[] = { TEXT("Legacy"), TEXT("FODAC"), TEXT("PushSum"), TEXT("Flooding"), TEXT("Central"), TEXT("AMDE"), TEXT("AMDE-PI"), TEXT("AMDE-RQ"), TEXT("AMDE-q16"), TEXT("AMDE-noFresh"), TEXT("AMDE-ttlL"), TEXT("AMDE-PI-ttlL"), TEXT("AMDE-noFresh-ttlL"), TEXT("AMDE-ttlR"), TEXT("AMDE-PI-ttlR"), TEXT("AMDE-PI-B192"), TEXT("AMDE-PI-B256"), TEXT("AMDE-atk-m1000"), TEXT("AMDE-atk-m3000"), TEXT("AMDE-TP1"), TEXT("AMDE-TP2"), TEXT("AMDE-PI-TP1"), TEXT("AMDE-hold"), TEXT("AMDE-TP1-hold"), TEXT("AMDE-PI-hold"), TEXT("AMDE-PI-TP1-hold"), TEXT("AMDE-ST"), TEXT("AMDE-STv"), TEXT("AMDE-PI-ST"), TEXT("AMDE-PI-STv"), TEXT("Flood-k15-d60"), TEXT("FODAC-k1-l0.02"), TEXT("PushSum-T10"), TEXT("AMDE-orComp"), TEXT("Cell"), TEXT("Cell-k15-d30"), TEXT("Cell-i2"), TEXT("PF"), TEXT("PF-k15-d10000"), TEXT("PF-k0-d10") };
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
