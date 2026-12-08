// 微型四旋翼刚体动力学、空气动力学、电池与串级飞控（实验室 SI 单位，右手系 ENU / FLU）。
// 参数经离线原型标定：0.13 kg 机体悬停约 24800 rpm、机械功率约 19 W；2 m 平移约 2.5 s 收敛；
// 1.2 m/s 侧风叠加 σ=0.6 m/s 湍流时定点误差约 0.1 m。

#include "SwarmDynamics.h"
#include "SwarmTypes.h"

namespace
{
	constexpr double G = 9.81;
	constexpr double RhoAir = 1.204;

	// Hamilton 四元数（w, x, y, z）——自行实现，避免依赖引擎的左手系约定
	struct Qd { double W, X, Y, Z; };
	Qd Q(const FQuat& q) { return { q.W, q.X, q.Y, q.Z }; }
	FQuat Q(const Qd& q) { return FQuat(q.X, q.Y, q.Z, q.W); }
	Qd Mul(const Qd& a, const Qd& b)
	{
		return { a.W * b.W - a.X * b.X - a.Y * b.Y - a.Z * b.Z,
				 a.W * b.X + a.X * b.W + a.Y * b.Z - a.Z * b.Y,
				 a.W * b.Y - a.X * b.Z + a.Y * b.W + a.Z * b.X,
				 a.W * b.Z + a.X * b.Y - a.Y * b.X + a.Z * b.W };
	}
	Qd Conj(const Qd& q) { return { q.W, -q.X, -q.Y, -q.Z }; }
	Qd Norm(const Qd& q)
	{
		const double n = FMath::Sqrt(q.W * q.W + q.X * q.X + q.Y * q.Y + q.Z * q.Z);
		return n > 0 ? Qd{ q.W / n, q.X / n, q.Y / n, q.Z / n } : Qd{ 1, 0, 0, 0 };
	}
	// 旋转矩阵列向量（机体轴在世界系中的表示）
	void Axes(const Qd& q, FVector& Xb, FVector& Yb, FVector& Zb)
	{
		const double w = q.W, x = q.X, y = q.Y, z = q.Z;
		Xb = FVector(1 - 2 * (y * y + z * z), 2 * (x * y + w * z), 2 * (x * z - w * y));
		Yb = FVector(2 * (x * y - w * z), 1 - 2 * (x * x + z * z), 2 * (y * z + w * x));
		Zb = FVector(2 * (x * z + w * y), 2 * (y * z - w * x), 1 - 2 * (x * x + y * y));
	}
	FVector ToWorld(const Qd& q, const FVector& v) { FVector X, Y, Z; Axes(q, X, Y, Z); return X * v.X + Y * v.Y + Z * v.Z; }
	FVector ToBody(const Qd& q, const FVector& v) { FVector X, Y, Z; Axes(q, X, Y, Z); return FVector(FVector::DotProduct(X, v), FVector::DotProduct(Y, v), FVector::DotProduct(Z, v)); }
	Qd FromAxes(const FVector& Xb, const FVector& Yb, const FVector& Zb)
	{
		// R = [Xb Yb Zb]（列）
		const double R00 = Xb.X, R10 = Xb.Y, R20 = Xb.Z, R01 = Yb.X, R11 = Yb.Y, R21 = Yb.Z, R02 = Zb.X, R12 = Zb.Y, R22 = Zb.Z;
		const double Tr = R00 + R11 + R22;
		if (Tr > 0)
		{
			const double s = FMath::Sqrt(Tr + 1) * 2;
			return Norm({ 0.25 * s, (R21 - R12) / s, (R02 - R20) / s, (R10 - R01) / s });
		}
		if (R00 > R11 && R00 > R22)
		{
			const double s = FMath::Sqrt(1 + R00 - R11 - R22) * 2;
			return Norm({ (R21 - R12) / s, 0.25 * s, (R01 + R10) / s, (R02 + R20) / s });
		}
		if (R11 > R22)
		{
			const double s = FMath::Sqrt(1 + R11 - R00 - R22) * 2;
			return Norm({ (R02 - R20) / s, (R01 + R10) / s, 0.25 * s, (R12 + R21) / s });
		}
		const double s = FMath::Sqrt(1 + R22 - R00 - R11) * 2;
		return Norm({ (R10 - R01) / s, (R02 + R20) / s, (R12 + R21) / s, 0.25 * s });
	}
	Qd YawQuat(double Yaw) { return { FMath::Cos(Yaw * 0.5), 0, 0, FMath::Sin(Yaw * 0.5) }; }
	double YawOf(const Qd& q) { FVector X, Y, Z; Axes(q, X, Y, Z); return FMath::Atan2(X.Y, X.X); }
	FVector Mul3(const FVector& a, const FVector& b) { return FVector(a.X * b.X, a.Y * b.Y, a.Z * b.Z); }
	FVector ClampVec(const FVector& v, double m) { const double s = v.Size(); return s > m ? v * (m / s) : v; }

	// 个体制造差异（确定性伪随机，±幅度）
	double Var(int32 Id, int32 Salt, double Amp)
	{
		uint32 h = (uint32)(Id * 2654435761u) ^ (uint32)(Salt * 40503u + 0x9E3779B9u);
		h ^= h >> 15; h *= 0x2C1B3C6Du; h ^= h >> 12; h *= 0x297A2D39u; h ^= h >> 15;
		return 1.0 + Amp * (((h & 0xFFFF) / 65535.0) * 2.0 - 1.0);
	}
}

namespace SwarmQuad
{
	FVector ToPhys(const FVector& S) { return FVector(S.X, -S.Y, S.Z) * SwarmLab::LenScale; }
	FVector FromPhys(const FVector& P) { return FVector(P.X, -P.Y, P.Z) / SwarmLab::LenScale; }
	FVector VelToPhys(const FVector& S) { return FVector(S.X, -S.Y, S.Z) * (SwarmLab::LenScale * SwarmLab::SimPerLab); }
	FVector VelFromPhys(const FVector& P) { return FVector(P.X, -P.Y, P.Z) / (SwarmLab::LenScale * SwarmLab::SimPerLab); }

	FVector2D MotorPos(const FQuadParams& P, int32 i)
	{
		const double a = P.Arm / FMath::Sqrt(2.0);
		static const int32 Sx[4] = { 1, -1, 1, -1 }, Sy[4] = { -1, 1, 1, -1 };
		return FVector2D(Sx[i] * a, Sy[i] * a);
	}
	int32 MotorSpin(int32 i) { return i < 2 ? 1 : -1; }

	FQuadParams MakeParams(int32 Role, int32 Payload, int32 Id)
	{
		FQuadParams P;
		// 角色差异：感知机带两轴云台相机，执行机按剩余任务载荷增重，中继机双天线 + 中继电台，辅助机最轻
		switch (Role)
		{
		case 0: P.Mass = 0.135; break;
		case 1: P.Mass = 0.118 + 0.018 * Payload; break;
		case 2: P.Mass = 0.142; P.PAvionics = 2.4; break;
		default: P.Mass = 0.128; break;
		}
		P.Mass *= Var(Id, 1, 0.02);
		P.Inertia = FVector(1.4e-4, 1.4e-4, 2.4e-4) * (P.Mass / 0.13);
		P.kT *= Var(Id, 2, 0.03);
		P.kQ *= Var(Id, 3, 0.03);
		P.kD *= Var(Id, 4, 0.08);
		P.TauM *= Var(Id, 5, 0.1);
		P.BattCap *= Var(Id, 6, 0.04);
		return P;
	}

	void Init(FQuadBody& B, const FQuadParams& P, const FVector& Pos, double Yaw)
	{
		B = FQuadBody();
		B.P = Pos; B.P.Z = FMath::Max(Pos.Z, P.GearH);
		B.Q = Q(YawQuat(Yaw));
		B.bOnGround = B.P.Z <= P.GearH + 1e-4;
		const double Wh = FMath::Sqrt(P.HoverThrust() / 4.0 / P.kT);
		for (int32 i = 0; i < 4; ++i) B.Om[i] = B.bOnGround ? 0.0 : Wh;
		B.bInit = true;
	}

	void RestOnGround(FQuadBody& B, const FQuadParams& P, const FVector& Pos, double Yaw, double Dt)
	{
		if (!B.bInit) Init(B, P, Pos, Yaw);
		B.P = FVector(Pos.X, Pos.Y, P.GearH);
		B.V = FVector::ZeroVector; B.W = FVector::ZeroVector;
		B.Q = Q(YawQuat(Yaw));
		B.VelInt = FVector::ZeroVector; B.RateInt = FVector::ZeroVector;
		for (int32 i = 0; i < 4; ++i) { B.Om[i] *= FMath::Exp(-Dt / 0.25); B.T[i] = P.kT * B.Om[i] * B.Om[i]; }
		B.ThrustTotal = B.T[0] + B.T[1] + B.T[2] + B.T[3];
		B.bOnGround = true; B.Current = 0; B.Power = P.PAvionics; B.DownwashW = 0; B.DownwashFrom = -1;
		B.AirVel = -B.Wind; B.Drag = FVector::ZeroVector; B.TrackErr = 0;
	}

	void Step(FQuadBody& B, const FQuadParams& P, const FQuadSetpoint& S, const FVector& WindAmb, double TurbSigma, double TurbTau,
		const FVector& Rand3, double& Soc, double Dt)
	{
		Qd q = Q(B.Q);
		FVector Xb, Yb, Zb;
		Axes(q, Xb, Yb, Zb);
		const double m = P.Mass;

		// ================= 风场：环境 + 湍流（一阶 Gauss–Markov）+ 下洗 =================
		const double Tt = FMath::Max(TurbTau, 0.05);
		B.Gust += (-B.Gust / Tt) * Dt + Rand3 * (TurbSigma * FMath::Sqrt(2.0 * Dt / Tt));
		B.Wind = WindAmb + B.Gust + FVector(0, 0, -B.DownwashW);

		// ================= 飞控 =================
		FVector Acc = FVector::ZeroVector;
		double YawD = YawOf(q);
		Qd Qd_;
		double Tcmd;
		const double Vh = FMath::Sqrt(P.HoverThrust() / (2.0 * RhoAir * P.DiskArea()));
		B.InducedVel = Vh;

		if (S.Mode == FQuadSetpoint::EMode::Attitude)
		{
			// 姿态模式：给定滚转 / 俯仰 / 偏航角速度，高度由 z 通道保持
			const double Vz = 1.5 * (S.P.Z - B.P.Z);
			const double Az = 4.0 * (FMath::Clamp(Vz, -S.VMaxZ, S.VMaxZ) - B.V.Z) + B.VelInt.Z;
			B.VelInt.Z = FMath::Clamp(B.VelInt.Z + 1.5 * (FMath::Clamp(Vz, -S.VMaxZ, S.VMaxZ) - B.V.Z) * Dt, -3.0, 3.0);
			YawD = YawOf(q);
			const double R = FMath::Clamp(S.Roll, -P.MaxTilt, P.MaxTilt), Pt = FMath::Clamp(S.Pitch, -P.MaxTilt, P.MaxTilt);
			// Rz(ψ)·Ry(θ)·Rx(φ)
			const Qd qz = YawQuat(YawD), qy{ FMath::Cos(Pt * 0.5), 0, FMath::Sin(Pt * 0.5), 0 }, qx{ FMath::Cos(R * 0.5), FMath::Sin(R * 0.5), 0, 0 };
			Qd_ = Norm(Mul(qz, Mul(qy, qx)));
			FVector Xd, Yd, Zd; Axes(Qd_, Xd, Yd, Zd);
			Tcmd = m * (G + Az) / FMath::Max(Zd.Z, 0.5);
			B.AccCmd = FVector(0, 0, Az);
			B.TrackErr = FMath::Abs(S.P.Z - B.P.Z);
		}
		else
		{
			FVector Vsp = FVector::ZeroVector;
			switch (S.Mode)
			{
			case FQuadSetpoint::EMode::Trajectory:
				Vsp = S.V + (S.P - B.P) * 2.0; // 参考轨迹：速度前馈 + 位置误差修正
				B.TrackErr = 0;
				break;
			case FQuadSetpoint::EMode::Position:
			{
				const FVector D = S.P - B.P;
				Vsp = D * 1.2;
				const FVector2D H(Vsp.X, Vsp.Y);
				if (H.Size() > S.VMaxXY) { Vsp.X *= S.VMaxXY / H.Size(); Vsp.Y *= S.VMaxXY / H.Size(); }
				Vsp.Z = FMath::Clamp(Vsp.Z, -S.VMaxZ, S.VMaxZ);
				B.TrackErr = D.Size();
				break;
			}
			case FQuadSetpoint::EMode::Velocity:
				Vsp = S.V; B.TrackErr = (S.V - B.V).Size();
				break;
			default:
				Vsp = FVector::ZeroVector; break;
			}
			const FVector Ev = Vsp - B.V;
			B.VelErr = (S.Mode == FQuadSetpoint::EMode::Trajectory ? S.V - B.V : Ev).Size();
			// 速度环 PI：竖直通道增益更高（抵抗下洗、地面效应、载荷变化等推力扰动）
			Acc = Ev * FVector(4.0, 4.0, 6.0) + B.VelInt;
			B.VelInt = ClampVec(B.VelInt + Ev * FVector(1.5, 1.5, 4.0) * Dt, 4.0);

			// 期望推力矢量（倾角限幅：保证垂向分量，水平分量按最大倾角截断）
			FVector F = (Acc + FVector(0, 0, G)) * m;
			F.Z = FMath::Max(F.Z, 0.2 * m * G);
			const double HMax = F.Z * FMath::Tan(P.MaxTilt);
			const FVector2D Fh(F.X, F.Y);
			if (Fh.Size() > HMax) { F.X *= HMax / Fh.Size(); F.Y *= HMax / Fh.Size(); }
			B.AccCmd = F / m - FVector(0, 0, G);

			YawD = S.bYawRate ? YawOf(q) + S.YawRate * 0.25 : S.Yaw;
			const FVector Zd = F.GetSafeNormal();
			const FVector Xc(FMath::Cos(YawD), FMath::Sin(YawD), 0);
			FVector Yd = FVector::CrossProduct(Zd, Xc).GetSafeNormal();
			if (Yd.IsNearlyZero()) Yd = Yb;
			const FVector Xd = FVector::CrossProduct(Yd, Zd);
			Qd_ = FromAxes(Xd, Yd, Zd);
			Tcmd = FVector::DotProduct(F, Zb); // 推力投影到当前机体 z 轴
		}
		if (S.Mode == FQuadSetpoint::EMode::Idle) Tcmd = 0;

		// 四元数姿态误差 → 期望角速度（倾斜通道增益高于偏航）
		Qd Qe = Mul(Conj(q), Qd_);
		if (Qe.W < 0) Qe = { -Qe.W, -Qe.X, -Qe.Y, -Qe.Z };
		FVector Wd(2 * 9.0 * Qe.X, 2 * 9.0 * Qe.Y, 2 * 3.5 * Qe.Z);
		if (S.bYawRate) Wd.Z = S.YawRate;
		Wd.X = FMath::Clamp(Wd.X, -P.MaxRateRP, P.MaxRateRP);
		Wd.Y = FMath::Clamp(Wd.Y, -P.MaxRateRP, P.MaxRateRP);
		Wd.Z = FMath::Clamp(Wd.Z, -P.MaxRateY, P.MaxRateY);

		// 角速度环（PI）+ 陀螺补偿
		const FVector Ew = Wd - B.W;
		if (!B.bOnGround) B.RateInt = ClampVec(B.RateInt + Ew * Dt, 1.0);
		const FVector Jw = Mul3(P.Inertia, B.W);
		FVector Tau = Mul3(P.Inertia, Mul3(FVector(28, 28, 12), Ew) + Mul3(FVector(4, 4, 2), B.RateInt)) + FVector::CrossProduct(B.W, Jw);

		// 控制分配：[T, τx, τy, τz] = A·[T1..T4]（X 型，c = kQ/kT），解析伪逆。
		// 饱和处理（与 PX4 类似）：优先保证滚转 / 俯仰力矩，其次总推力，最后偏航——
		//   1) 允许整体平移总推力，使各电机落入 [0, T_max,i]；
		//   2) 仍不可行时按最大可行比例缩减偏航力矩（二分）；
		//   3) 偏航为零仍不可行（如单电机效能严重下降），再缩减滚转 / 俯仰力矩。
		const double c = P.kQ / P.kT;
		const double Vfac = FMath::Clamp(B.Voltage / P.VFull, 0.5, 1.0);
		double Tm[4], TmaxI[4];
		for (int32 i = 0; i < 4; ++i) { const double Wm = P.WMax * Vfac * B.Eta[i]; TmaxI[i] = P.kT * Wm * Wm; }
		auto Alloc = [&](double Kxy, double Kz)
		{
			for (int32 i = 0; i < 4; ++i)
			{
				const FVector2D r = MotorPos(P, i);
				Tm[i] = Tcmd / 4.0 + Kxy * (Tau.X / (4.0 * r.Y) - Tau.Y / (4.0 * r.X)) + Kz * Tau.Z / (4.0 * -MotorSpin(i) * c);
			}
		};
		// 可行性：是否存在整体平移 δ 使 0 ≤ Tm+δ ≤ Tmax；可行时取最接近 0 的 δ（尽量不改变总推力）
		auto Fit = [&](double Kxy, double Kz, double& Shift) -> bool
		{
			Alloc(Kxy, Kz);
			double Lo = -1e9, Hi = 1e9;
			for (int32 i = 0; i < 4; ++i) { Lo = FMath::Max(Lo, -Tm[i]); Hi = FMath::Min(Hi, TmaxI[i] - Tm[i]); }
			if (Lo > Hi) return false;
			Shift = FMath::Clamp(0.0, Lo, Hi);
			return true;
		};
		double Shift = 0, Kxy = 1, Kz = 1;
		if (!Fit(1, 1, Shift))
		{
			auto Bisect = [&](TFunctionRef<bool(double)> Ok) { double A = 0, Bk = 1; for (int32 k = 0; k < 10; ++k) { const double M = 0.5 * (A + Bk); (Ok(M) ? A : Bk) = M; } return A; };
			double Tmp;
			if (Fit(1, 0, Tmp)) Kz = Bisect([&](double K) { return Fit(1, K, Tmp); });
			else { Kz = 0; Kxy = Bisect([&](double K) { return Fit(K, 0, Tmp); }); }
			Fit(Kxy, Kz, Shift);
		}
		for (int32 i = 0; i < 4; ++i) Tm[i] = FMath::Clamp(Tm[i] + Shift, 0.0, TmaxI[i]);
		B.bSaturated = Kz < 0.999 || Kxy < 0.999 || FMath::Abs(Shift) > 1e-4 * Tcmd + 1e-6;
		B.ThrustCmd = Tcmd;

		// ================= 电机一阶动态 =================
		const double Am = FMath::Min(1.0, Dt / P.TauM);
		for (int32 i = 0; i < 4; ++i)
		{
			const double Wmax = P.WMax * Vfac * B.Eta[i];
			const double Wc = FMath::Sqrt(FMath::Clamp(Tm[i], 0.0, TmaxI[i]) / P.kT);
			B.Om[i] += (FMath::Clamp(Wc, 0.0, Wmax) - B.Om[i]) * Am;
		}

		// ================= 空气动力 =================
		// 多旋翼地面效应（Sanchez-Cuevas et al. 2017）：在单旋翼 Cheeseman–Bennett 项之外，计入相邻旋翼（间距 d）、
		// 对角旋翼（√2 d）与机身升力（旋翼到中心距离 b，K_b ≈ 2）的镜像涡贡献
		//   T_IGE / T_OGE = 1 / [1 - (R/4z)² - R² z/(d²+4z²)^{3/2} - (R²/2) z/(2d²+4z²)^{3/2} - 2R² z K_b/(b²+4z²)^{3/2}]
		const double Zr = FMath::Max(B.P.Z + P.RotorH, P.PropR * 0.3);
		{
			const double R2 = P.PropR * P.PropR, Z2 = 4.0 * Zr * Zr;
			const double Dd = P.Arm * FMath::Sqrt(2.0), Bb = P.Arm, Kb = 2.0;
			const double Den = 1.0 - FMath::Square(P.PropR / (4.0 * Zr))
				- R2 * Zr / FMath::Pow(Dd * Dd + Z2, 1.5)
				- 0.5 * R2 * Zr / FMath::Pow(2.0 * Dd * Dd + Z2, 1.5)
				- 2.0 * R2 * Zr * Kb / FMath::Pow(Bb * Bb + Z2, 1.5);
			B.GroundEffect = FMath::Clamp(1.0 / FMath::Max(Den, 0.6), 1.0, 1.6);
		}
		// 下洗：上方来流等效于爬升入流，按动量理论降低推力
		B.DownwashFactor = FMath::Clamp(1.0 - 0.35 * B.DownwashW / Vh, 0.6, 1.0);
		double OmSum = 0, Tsum = 0;
		FVector Mrot = FVector::ZeroVector;
		double Hr = 0, Pmech = 0;
		for (int32 i = 0; i < 4; ++i)
		{
			const double w = B.Om[i];
			B.T[i] = P.kT * w * w * B.GroundEffect * B.DownwashFactor;
			const FVector2D r = MotorPos(P, i);
			Mrot += FVector(r.Y * B.T[i], -r.X * B.T[i], -MotorSpin(i) * P.kQ * w * w);
			Hr += MotorSpin(i) * P.RotorJ * w;
			OmSum += w; Tsum += B.T[i];
			Pmech += P.kQ * w * w * w;
		}
		B.ThrustTotal = Tsum;

		B.AirVel = B.V - B.Wind;
		// 旋翼诱导阻力（桨叶挥舞）：F = -kD·Σω·(I - z_b z_bᵀ)·v_air
		const FVector Vin = B.AirVel - Zb * FVector::DotProduct(Zb, B.AirVel);
		const FVector Frd = -Vin * (P.kD * OmSum);
		// 机身寄生阻力：F = -½ρ C_d A(α) |v| v，迎风面积随气流与桨盘法向夹角插值
		const double Sp = B.AirVel.Size();
		const double CosA = Sp > 1e-6 ? FMath::Abs(FVector::DotProduct(Zb, B.AirVel)) / Sp : 0.0;
		const double Aeff = P.ATop * CosA + P.ASide * (1.0 - CosA);
		const FVector Fpd = -B.AirVel * (0.5 * RhoAir * P.Cd * Aeff * Sp);
		B.Drag = Frd + Fpd;

		// ================= 刚体积分（半隐式欧拉）=================
		FVector F = Zb * Tsum + B.Drag + FVector(0, 0, -m * G);
		// 地面支撑：推力不足以离地时由起落架承载
		const bool bContact = B.P.Z <= P.GearH + 1e-4;
		if (bContact && F.Z < 0) F.Z = 0;
		B.V += F / m * Dt;
		B.P += B.V * Dt;

		FVector Mtot = Mrot + FVector(0, 0, S.YawTorqueDist);
		Mtot -= FVector::CrossProduct(B.W, Mul3(P.Inertia, B.W) + FVector(0, 0, Hr)); // 刚体 + 旋翼陀螺力矩
		Mtot -= B.W * 2.0e-5;                                                         // 旋翼气动阻尼
		B.W += FVector(Mtot.X / P.Inertia.X, Mtot.Y / P.Inertia.Y, Mtot.Z / P.Inertia.Z) * Dt;
		const Qd Dq = Mul(q, Qd{ 0, B.W.X, B.W.Y, B.W.Z });
		q = Norm({ q.W + 0.5 * Dq.W * Dt, q.X + 0.5 * Dq.X * Dt, q.Y + 0.5 * Dq.Y * Dt, q.Z + 0.5 * Dq.Z * Dt });

		// 地面接触：不穿地，水平摩擦，姿态被起落架扶正
		B.bOnGround = false;
		if (B.P.Z <= P.GearH)
		{
			B.P.Z = P.GearH;
			if (B.V.Z < 0) B.V.Z = 0;
			if (Tsum < m * G * 0.98)
			{
				B.bOnGround = true;
				B.V.X *= FMath::Exp(-Dt / 0.05); B.V.Y *= FMath::Exp(-Dt / 0.05);
				q = Norm(YawQuat(YawOf(q)));
				B.W *= 0.5;
				B.VelInt = FVector::ZeroVector;
				B.RateInt = FVector::ZeroVector;
			}
		}
		B.Q = Q(q);

		// ================= 电池：P_e = P_mech/η + P_av；I = (V_oc - √(V_oc² - 4 R P_e)) / 2R =================
		const double S0 = FMath::Clamp(Soc, 0.0, 1.0);
		const double Voc = 6.8 + 1.0 * S0 + 0.6 * FMath::Pow(S0, 4.0);
		const double Pe = Pmech / P.EtaElec + P.PAvionics;
		const double Disc = FMath::Max(Voc * Voc - 4.0 * P.RInt * Pe, 0.0);
		B.Current = (Voc - FMath::Sqrt(Disc)) / (2.0 * P.RInt);
		B.Voltage = Voc - B.Current * P.RInt;
		B.Power = Pe;
		Soc = FMath::Max(0.0, Soc - B.Current * Dt / P.BattCap);
	}

	FRotator ToRotator(const FQuat& Qp)
	{
		FVector X, Y, Z;
		Axes(Q(Qp), X, Y, Z);
		// 物理（右手，y 左）→ 引擎（左手，y 右）：翻转 y 分量
		const FVector Fwd(X.X, -X.Y, X.Z), Up(Z.X, -Z.Y, Z.Z);
		return FRotationMatrix::MakeFromXZ(Fwd, Up).Rotator();
	}

	FVector Euler(const FQuat& Qp)
	{
		const Qd q = Q(Qp);
		const double Roll = FMath::Atan2(2 * (q.W * q.X + q.Y * q.Z), 1 - 2 * (q.X * q.X + q.Y * q.Y));
		const double Pitch = FMath::Asin(FMath::Clamp(2 * (q.W * q.Y - q.Z * q.X), -1.0, 1.0));
		const double Yaw = FMath::Atan2(2 * (q.W * q.Z + q.X * q.Y), 1 - 2 * (q.Y * q.Y + q.Z * q.Z));
		return FVector(Roll, Pitch, Yaw);
	}
}
