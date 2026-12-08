// 外部控制：四旋翼动力学（悬停 / 速度 / 位置模式）与 API / 手动驾驶指令。
// 指令接口使用实验室单位（米、米/秒、度，场地中心为原点，z 向上），内部换算为仿真单位。

#include "SwarmManager.h"
#include "SwarmTerrain.h"
#include "SwarmUAV.h"

namespace
{
	constexpr double LS = SwarmLab::LenScale;
	constexpr double TP = SwarmLab::SimPerLab;

	double LabSpeedToSim(double V) { return V / (LS * TP); }               // 实验室 m/s → 仿真 m/s
	double LabAccelToSim(double A) { return A / LS / (TP * TP); }          // 实验室 m/s² → 仿真 m/s²
	double LabRateToSim(double DegPerS) { return FMath::DegreesToRadians(DegPerS) / TP; } // 实验室 °/s → 仿真 rad/s
	double Wrap(double A) { while (A > PI) A -= 2 * PI; while (A < -PI) A += 2 * PI; return A; }

	FVector ClampXY(const FVector& V, double Max)
	{
		const FVector2D H(V.X, V.Y);
		const double S = H.Size();
		return S > Max ? FVector(V.X * Max / S, V.Y * Max / S, V.Z) : V;
	}
}

FVector ASwarmManager::ToLab(const FVector& SimM) const { return SimM * LS; }
FVector ASwarmManager::FromLab(const FVector& LabM) const { return LabM / LS; }

void ASwarmManager::SetFleetSize(int32 N, bool bResetNow)
{
	FleetSize = FMath::Clamp(N, MinFleet, MaxFleet);
	if (bResetNow) ResetScenario();
}

bool ASwarmManager::SetControl(int32 Id, EControl Mode)
{
	if (!Uavs.IsValidIndex(Id)) return false;
	FUavSim& U = Uavs[Id];
	if (U.Control == Mode) return true;
	if (U.State == EUavState::ForcedLanding) return false;

	if (Mode != EControl::Auto)
	{
		if (U.Control == EControl::Auto)
		{
			// 从集群自主切出：释放任务与簇首身份，保留当前速度
			U.QVel = U.IsAirborne() ? FVector(FMath::Cos(U.Course) * U.Speed, FMath::Sin(U.Course) * U.Speed, U.ClimbRate) : FVector::ZeroVector;
			if (U.Task == ETaskType::Deliver && Sites.IsValidIndex(U.TaskIndex)) Sites[U.TaskIndex].Inflight = FMath::Max(0, Sites[U.TaskIndex].Inflight - U.AssignedKits);
			U.Task = ETaskType::None; U.TaskIndex = -1; U.AssignedKits = 0;
			if (U.bHead) { U.bHead = false; Groups[U.Group].Head = -1; }
			U.State = U.IsAirborne() ? EUavState::External : EUavState::Landed;
			U.bAvoiding = false;
		}
		U.bCmdPos = false; U.CmdVelUntil = 0; U.bLandCmd = false; U.bCmdYaw = false; U.CmdYawRate = 0; U.bCmdAtt = false;
		U.bHoldXY = U.bHoldZ = U.bHoldYaw = false;
		U.ManualIn = FVector::ZeroVector; U.ManualYaw = 0; U.bArrived = true;
		U.Control = Mode;
		Log(ESwarmEventKind::Org, FString::Printf(TEXT("%s 切换为%s"), *U.Name, Mode == EControl::Api ? TEXT("外部 API 控制") : TEXT("手动驾驶")), &U.Pos);
	}
	else
	{
		U.Control = EControl::Auto;
		if (U.State == EUavState::Landed) U.LandedTimer = 1.0;
		else
		{
			U.State = EUavState::Formation;
			U.Speed = FVector2D(U.QVel.X, U.QVel.Y).Size();
			U.Course = U.Speed > 1e-3 ? FMath::Atan2(U.QVel.Y, U.QVel.X) : U.Heading;
			U.ClimbRate = U.QVel.Z;
		}
		Log(ESwarmEventKind::Org, FString::Printf(TEXT("%s 交还集群自主控制"), *U.Name), &U.Pos);
	}
	return true;
}

static bool EnsureExternal(ASwarmManager* M, int32 Id)
{
	if (!M->Uavs.IsValidIndex(Id)) return false;
	if (M->Uavs[Id].Control != EControl::Api) return M->SetControl(Id, EControl::Api);
	return true;
}

bool ASwarmManager::CmdTakeoff(int32 Id, double AltLab)
{
	if (!EnsureExternal(this, Id)) return false;
	FUavSim& U = Uavs[Id];
	U.bCmdPos = true; U.bLandCmd = false; U.bCmdYaw = false; U.CmdYawRate = 0; U.CmdVelUntil = 0; U.bCmdAtt = false;
	U.CmdPos = FVector(U.Pos.X, U.Pos.Y, GroundZ(U.Pos.X, U.Pos.Y) + FMath::Clamp(AltLab, 0.2, 4.0) / LS);
	U.CmdSpeed = LabSpeedToSim(0.8);
	U.bArrived = false;
	return true;
}

bool ASwarmManager::CmdLand(int32 Id)
{
	if (!EnsureExternal(this, Id)) return false;
	FUavSim& U = Uavs[Id];
	U.bLandCmd = true; U.bCmdPos = false; U.CmdVelUntil = 0; U.CmdYawRate = 0; U.bArrived = false; U.bCmdAtt = false;
	return true;
}

bool ASwarmManager::CmdHover(int32 Id)
{
	if (!EnsureExternal(this, Id)) return false;
	FUavSim& U = Uavs[Id];
	U.bLandCmd = false; U.bCmdPos = false; U.CmdVelUntil = 0; U.CmdYawRate = 0; U.bArrived = true; U.bCmdAtt = false;
	return true;
}

bool ASwarmManager::CmdMoveTo(int32 Id, const FVector& PosLab, double SpeedLab, double YawDeg, bool bYaw)
{
	if (!EnsureExternal(this, Id)) return false;
	FUavSim& U = Uavs[Id];
	const double Lim = ASwarmTerrain::NetHalf - 120;
	FVector P = FromLab(PosLab);
	P.X = FMath::Clamp(P.X, -Lim, Lim); P.Y = FMath::Clamp(P.Y, -Lim, Lim);
	P.Z = FMath::Clamp(P.Z, 40.0, ASwarmTerrain::NetHeight - 200);
	U.CmdPos = P; U.bCmdPos = true; U.bLandCmd = false; U.CmdVelUntil = 0; U.CmdYawRate = 0; U.bCmdAtt = false;
	U.CmdSpeed = LabSpeedToSim(FMath::Clamp(SpeedLab, 0.05, 1.5));
	U.bCmdYaw = bYaw; U.CmdYaw = FMath::DegreesToRadians(YawDeg);
	U.bArrived = false;
	return true;
}

bool ASwarmManager::CmdVelocity(int32 Id, const FVector& VelLab, double Duration, double YawRateDeg)
{
	if (!EnsureExternal(this, Id)) return false;
	FUavSim& U = Uavs[Id];
	U.CmdVel = FVector(LabSpeedToSim(VelLab.X), LabSpeedToSim(VelLab.Y), LabSpeedToSim(VelLab.Z));
	U.CmdVelUntil = SimTime + FMath::Max(0.0, Duration) * TP;
	U.CmdYawRate = LabRateToSim(YawRateDeg);
	U.bCmdPos = false; U.bLandCmd = false; U.bCmdYaw = false; U.bArrived = false; U.bCmdAtt = false;
	return true;
}

bool ASwarmManager::CmdYaw(int32 Id, double YawDeg)
{
	if (!EnsureExternal(this, Id)) return false;
	FUavSim& U = Uavs[Id];
	U.bCmdYaw = true; U.CmdYaw = FMath::DegreesToRadians(YawDeg); U.CmdYawRate = 0;
	return true;
}

// ============================================================================
// 物理飞行：风场、下洗、参考轨迹跟踪（集群自主）与外部控制（API / 手动）
// ============================================================================

double ASwarmManager::Gauss()
{
	const double U1 = FMath::Max(Rng.FRand(), 1e-9), U2 = Rng.FRand();
	return FMath::Sqrt(-2.0 * FMath::Loge(U1)) * FMath::Cos(2.0 * PI * U2);
}

// 机体处环境风（物理系 ENU，m/s）：可设置的环境气流 + 气流扰动区（Rankine 涡 + 核心上升气流）；同时给出湍流强度
FVector ASwarmManager::WindAt(const FVector& Pp, double& Sigma, double& Tau) const
{
	FVector W(AmbientWindLab.X, -AmbientWindLab.Y, AmbientWindLab.Z);
	Sigma = 0.04 + 0.1 * W.Size(); Tau = 2.0; // 室内空调气流的微弱湍流
	for (const FHazard& Hz : Hazards)
	{
		if (!Hz.bAlive || Hz.Type != EHazardType::Storm) continue;
		const FVector C = SwarmQuad::ToPhys(Hz.Pos);
		const FVector R(Pp.X - C.X, Pp.Y - C.Y, 0);
		const double D = R.Size(), Rz = Hz.Radius * LS, Rc = 0.35 * Rz;
		if (D > 1.3 * Rz || D < 1e-3) continue;
		const double Fade = FMath::Clamp(FMath::Min(Hz.Age / 6.0, (Hz.Life - Hz.Age) / 6.0), 0.0, 1.0); // 生成 / 消散渐变
		const double Taper = D < Rz ? 1.0 : 1.0 - (D - Rz) / (0.3 * Rz);
		const double Umax = 1.3;
		const double Ut = (D < Rc ? Umax * D / Rc : Umax * Rc / D) * Taper * Fade;
		W += FVector(-R.Y, R.X, 0) / D * Ut;
		if (D < Rc) W.Z += 0.35 * (1.0 - D / Rc) * Fade;
		const double In = FMath::Clamp(1.2 - D / Rz, 0.0, 1.0) * Fade;
		Sigma = FMath::Max(Sigma, 0.45 * In);
		if (In > 0.2) Tau = 0.35;
	}
	return W;
}

// 下洗：上方飞行器的尾流按圆射流扩散，w(Δz, Δr) = 2 v_h (R0/Rw)² exp(-(Δr/Rw)²)，Rw = R0 + 0.12 Δz
void ASwarmManager::UpdateDownwash()
{
	for (FUavSim& U : Uavs) { U.Body.DownwashW = 0; U.Body.DownwashFrom = -1; }
	double Best[64];
	for (int32 i = 0; i < Uavs.Num(); ++i)
	{
		FUavSim& A = Uavs[i];
		if (!A.IsAirborne() || !A.Body.bInit) continue;
		double Sum = 0, Bw = 0; int32 Src = -1;
		for (int32 j = 0; j < Uavs.Num(); ++j)
		{
			const FUavSim& B = Uavs[j];
			if (j == i || !B.IsAirborne() || !B.Body.bInit || B.Body.bOnGround) continue;
			const double Dz = B.Body.P.Z - A.Body.P.Z;
			if (Dz < 0.03 || Dz > 3.0) continue;
			const double Dr = FVector2D(B.Body.P.X - A.Body.P.X, B.Body.P.Y - A.Body.P.Y).Size();
			const double R0 = B.Phys.Arm + B.Phys.PropR, Rw = R0 + 0.12 * Dz;
			if (Dr > 2.5 * Rw) continue;
			const double Vh = FMath::Sqrt(FMath::Max(B.Body.ThrustTotal, 0.0) / (2.0 * 1.204 * B.Phys.DiskArea()));
			const double W = 2.0 * Vh * FMath::Square(R0 / Rw) * FMath::Exp(-FMath::Square(Dr / Rw));
			Sum += W;
			if (W > Bw) { Bw = W; Src = j; }
		}
		A.Body.DownwashW = FMath::Min(Sum, 6.0);
		A.Body.DownwashFrom = Sum > 0.05 ? Src : -1;
	}
	(void)Best;
}

void ASwarmManager::PhysStep(FUavSim& U, FQuadSetpoint& S)
{
	U.Phys = SwarmQuad::MakeParams((int32)U.Role, U.Payload, U.Id);
	const FVector Pp = SwarmQuad::ToPhys(U.Pos);
	if (!U.Body.bInit || (Pp - U.Body.P).Size() > 0.05) SwarmQuad::Init(U.Body, U.Phys, Pp, -U.Heading); // 首次或被瞬移（重置）

	// 执行器故障：编号对应电机的最大推力降为 (0.7 + 0.3ρ)（部分失效：仍能悬停，机动时易饱和），
	// 偏置表现为偏航扰动力矩（约占偏航控制能力的一成：不加控制时产生明显的偏航漂移，飞控可以压住）
	for (int32 i = 0; i < 4; ++i) U.Body.Eta[i] = 1.0;
	if (U.bActuatorFault) U.Body.Eta[U.Id % 4] = FMath::Sqrt(0.7 + 0.3 * U.Rho); // Eta 作用于最高转速，推力 ∝ Eta²
	S.YawTorqueDist = U.bActuatorFault ? U.Phys.Inertia.Z * 2.5 * (-U.Bias * TP) : 0.0;

	double Sigma, TauT;
	const FVector W = WindAt(U.Body.P, Sigma, TauT);
	U.bInStorm = InHazard(U.Pos, EHazardType::Storm);
	double Soc = U.Battery;
	SwarmQuad::Step(U.Body, U.Phys, S, W, Sigma, TauT, FVector(Gauss(), Gauss(), Gauss()), Soc, Dt / TP);
	U.Battery = Soc;

	// 防护网与顶部桁架：碰网后沿法向速度清零
	const double Lim = (ASwarmTerrain::NetHalf - 60) * LS, Ceil = (ASwarmTerrain::NetHeight - 120) * LS;
	if (FMath::Abs(U.Body.P.X) > Lim) { U.Body.P.X = FMath::Sign(U.Body.P.X) * Lim; U.Body.V.X = 0; }
	if (FMath::Abs(U.Body.P.Y) > Lim) { U.Body.P.Y = FMath::Sign(U.Body.P.Y) * Lim; U.Body.V.Y = 0; }
	if (U.Body.P.Z > Ceil) { U.Body.P.Z = Ceil; U.Body.V.Z = FMath::Min(0.0, U.Body.V.Z); }

	U.Pos = SwarmQuad::FromPhys(U.Body.P);
	U.QVel = SwarmQuad::VelFromPhys(U.Body.V);
}

// 集群自主：Guidance 给出的运动学状态作为参考轨迹（位置 + 速度前馈 + 航向），由飞控与刚体模型跟踪
void ASwarmManager::FlyAuto(FUavSim& U, const FVector& P0)
{
	const bool bGround = U.State == EUavState::Landed || (U.State == EUavState::ForcedLanding && U.Speed == 0 && U.ClimbRate == 0);
	if (bGround)
	{
		U.Phys = SwarmQuad::MakeParams((int32)U.Role, U.Payload, U.Id);
		SwarmQuad::RestOnGround(U.Body, U.Phys, SwarmQuad::ToPhys(U.Pos), -U.Heading, Dt / TP);
		U.Pos = SwarmQuad::FromPhys(U.Body.P);
		U.QVel = FVector::ZeroVector;
		return;
	}
	FQuadSetpoint S;
	S.Mode = FQuadSetpoint::EMode::Trajectory;
	S.P = SwarmQuad::ToPhys(U.Pos);
	S.V = SwarmQuad::VelToPhys(FVector(FMath::Cos(U.Course) * U.Speed, FMath::Sin(U.Course) * U.Speed, U.ClimbRate));
	S.Yaw = -U.Heading;
	U.Pos = P0;
	PhysStep(U, S);
}

// 外部控制（API / 手动）：按指令生成飞控设定点
void ASwarmManager::QuadStep(FUavSim& U)
{
	U.Phys = SwarmQuad::MakeParams((int32)U.Role, U.Payload, U.Id);
	FQuadBody& B = U.Body;
	const double Psi = B.bInit ? SwarmQuad::Euler(B.Q).Z : -U.Heading;

	if (U.State == EUavState::ForcedLanding)
	{
		SwarmQuad::RestOnGround(B, U.Phys, SwarmQuad::ToPhys(U.Pos), Psi, Dt / TP);
		U.QVel = FVector::ZeroVector; U.Speed = 0; U.ClimbRate = 0; U.TurnRate = 0;
		return;
	}

	// 着陆：在起降区内充电、补充任务载荷；收到上升指令才起飞
	if (U.State == EUavState::Landed)
	{
		U.QVel = FVector::ZeroVector; U.Speed = 0; U.ClimbRate = 0; U.TurnRate = 0;
		if (FVector::Dist2D(U.Pos, BasePosM()) < 800)
		{
			U.Battery = FMath::Min(1.0, U.Battery + Dt / 60.0);
			if (U.Role == EUavRole::Delivery) U.Payload = 2;
			U.bActuatorFault = false; U.Rho = 1; U.Bias = 0;
		}
		const bool bUp = (U.bCmdPos && U.CmdPos.Z > GroundZ(U.Pos.X, U.Pos.Y) + 20) || (U.CmdVelUntil > SimTime && U.CmdVel.Z > 0)
			|| (U.Control == EControl::Manual && U.ManualIn.Z > 0.1) || (U.bCmdAtt && SimTime < U.CmdAttUntil && U.CmdAttZ > 0.1);
		if (!bUp)
		{
			SwarmQuad::RestOnGround(B, U.Phys, SwarmQuad::ToPhys(U.Pos), Psi, Dt / TP);
			U.Pos = SwarmQuad::FromPhys(B.P);
			U.bHoldXY = U.bHoldZ = U.bHoldYaw = false;
			return;
		}
		U.State = EUavState::External;
	}

	// 电量保护：低于 3% 时强制就地降落
	if (U.Battery < 0.03 && !U.bLandCmd)
	{
		U.bLandCmd = true; U.bCmdPos = false; U.CmdVelUntil = 0; U.bCmdAtt = false; U.bArrived = false;
		Log(ESwarmEventKind::Fault, FString::Printf(TEXT("%s 电量不足，外部控制下自动就地降落"), *U.Name), &U.Pos);
	}

	const FVector Pp = B.bInit ? B.P : SwarmQuad::ToPhys(U.Pos);
	auto LatchXY = [&]() { if (!U.bHoldXY) { U.HoldP.X = Pp.X; U.HoldP.Y = Pp.Y; U.bHoldXY = true; } };
	auto LatchZ = [&]() { if (!U.bHoldZ) { U.HoldP.Z = FMath::Max(Pp.Z, 0.15); U.bHoldZ = true; } };
	auto LatchYaw = [&]() { if (!U.bHoldYaw) { U.HoldYaw = Psi; U.bHoldYaw = true; } };

	FQuadSetpoint S;
	S.VMaxXY = 1.5; S.VMaxZ = 0.8;
	bool bYawSet = false;
	bool bDescend = false;

	if (U.bLandCmd)
	{
		LatchXY(); U.bHoldZ = false;
		S.Mode = FQuadSetpoint::EMode::Velocity;
		S.V = FVector((U.HoldP.X - Pp.X) * 1.5, (U.HoldP.Y - Pp.Y) * 1.5, Pp.Z > 0.25 ? -0.4 : -0.2); // 近地减速
		bDescend = true;
	}
	else if (U.Control == EControl::Manual)
	{
		const FVector Fw(FMath::Cos(Psi), FMath::Sin(Psi), 0), Rt(FMath::Sin(Psi), -FMath::Cos(Psi), 0);
		const FVector2D In(U.ManualIn.X, U.ManualIn.Y);
		S.Mode = FQuadSetpoint::EMode::Velocity;
		if (In.Size() > 0.05) { U.bHoldXY = false; S.V = (Fw * In.X + Rt * In.Y) * 1.25; }
		else { LatchXY(); S.V = FVector((U.HoldP.X - Pp.X) * 1.5, (U.HoldP.Y - Pp.Y) * 1.5, 0); }
		if (FMath::Abs(U.ManualIn.Z) > 0.05) { U.bHoldZ = false; S.V.Z = U.ManualIn.Z * 0.8; bDescend = U.ManualIn.Z < 0; }
		else { LatchZ(); S.V.Z = FMath::Clamp((U.HoldP.Z - Pp.Z) * 1.5, -0.8, 0.8); }
		S.bYawRate = true; S.YawRate = -U.ManualYaw * FMath::DegreesToRadians(120.0); // → 键为顺时针（俯视）
		U.bHoldYaw = false; bYawSet = true;
	}
	else if (U.bCmdAtt && SimTime < U.CmdAttUntil)
	{
		U.bHoldXY = false; U.bHoldZ = false;
		S.Mode = FQuadSetpoint::EMode::Attitude;
		S.Roll = U.CmdRoll; S.Pitch = -U.CmdPitch;          // API：滚转右倾为正、俯仰抬头为正
		S.P = FVector(Pp.X, Pp.Y, U.CmdAttZ);
		S.bYawRate = true; S.YawRate = -U.CmdYawRate * TP;
		U.bHoldYaw = false; bYawSet = true;
	}
	else if (U.bCmdPos)
	{
		U.bHoldXY = U.bHoldZ = false;
		S.Mode = FQuadSetpoint::EMode::Position;
		S.P = SwarmQuad::ToPhys(U.CmdPos);
		S.VMaxXY = FMath::Min(U.CmdSpeed * LS * TP, 1.5);
		if ((S.P - Pp).Size() < 0.05 && B.V.Size() < 0.08) U.bArrived = true;
	}
	else if (SimTime < U.CmdVelUntil)
	{
		U.bHoldXY = U.bHoldZ = false;
		S.Mode = FQuadSetpoint::EMode::Velocity;
		S.V = SwarmQuad::VelToPhys(U.CmdVel);
		const FVector2D H(S.V.X, S.V.Y);
		if (H.Size() > 1.5) { S.V.X *= 1.5 / H.Size(); S.V.Y *= 1.5 / H.Size(); }
		S.V.Z = FMath::Clamp(S.V.Z, -0.8, 0.8);
		bDescend = S.V.Z < -0.05;
		if (U.CmdYawRate != 0) { S.bYawRate = true; S.YawRate = -U.CmdYawRate * TP; U.bHoldYaw = false; bYawSet = true; }
	}
	else
	{
		// 悬停：锁定当前位置
		if (!U.bArrived && (U.CmdVelUntil > 0 || U.bCmdAtt)) U.bArrived = true;
		U.bCmdAtt = false;
		LatchXY(); LatchZ();
		S.Mode = FQuadSetpoint::EMode::Position;
		S.P = U.HoldP;
	}

	if (!bYawSet)
	{
		const double Vh = FVector2D(B.V.X, B.V.Y).Size();
		if (U.bCmdYaw) { S.Yaw = -U.CmdYaw; U.bHoldYaw = false; }
		else if (Vh > 0.15 && S.Mode != FQuadSetpoint::EMode::Position) { S.Yaw = FMath::Atan2(B.V.Y, B.V.X); U.bHoldYaw = false; }
		else if (S.Mode == FQuadSetpoint::EMode::Position && U.bCmdPos && FVector2D(S.P.X - Pp.X, S.P.Y - Pp.Y).Size() > 0.3)
		{
			S.Yaw = FMath::Atan2(S.P.Y - Pp.Y, S.P.X - Pp.X); U.bHoldYaw = false; // 无偏航指令时机头朝向目标
		}
		else { LatchYaw(); S.Yaw = U.HoldYaw; }
	}

	PhysStep(U, S);

	// 触地：下降中接触地面即判定着陆
	if (B.bOnGround && bDescend)
	{
		U.State = EUavState::Landed;
		if (U.bLandCmd) { U.bLandCmd = false; U.bArrived = true; }
		U.bCmdPos = false; U.CmdVelUntil = 0; U.bCmdAtt = false;
		U.bHoldXY = U.bHoldZ = U.bHoldYaw = false;
	}

	// 供算法 / 界面使用的运动学量（仿真单位）
	U.Heading = -SwarmQuad::Euler(B.Q).Z;
	U.Speed = FVector2D(U.QVel.X, U.QVel.Y).Size();
	if (U.Speed > 1e-3) U.Course = FMath::Atan2(U.QVel.Y, U.QVel.X);
	U.ClimbRate = U.QVel.Z;
	U.TurnRate = -B.W.Z / TP;

	if (U.State == EUavState::External) QuadExecute(U);
}

bool ASwarmManager::CmdAttitude(int32 Id, double RollDeg, double PitchDeg, double YawRateDeg, double ZLab, double Duration)
{
	if (!EnsureExternal(this, Id)) return false;
	FUavSim& U = Uavs[Id];
	U.bCmdAtt = true; U.bCmdPos = false; U.CmdVelUntil = 0; U.bLandCmd = false; U.bCmdYaw = false; U.bArrived = false;
	U.CmdRoll = FMath::DegreesToRadians(FMath::Clamp(RollDeg, -35.0, 35.0));
	U.CmdPitch = FMath::DegreesToRadians(FMath::Clamp(PitchDeg, -35.0, 35.0));
	U.CmdYawRate = LabRateToSim(FMath::Clamp(YawRateDeg, -150.0, 150.0));
	U.CmdAttZ = FMath::Clamp(ZLab, 0.0, (ASwarmTerrain::NetHeight - 200) * LS);
	U.CmdAttUntil = SimTime + FMath::Max(0.0, Duration) * TP;
	return true;
}

// 外部控制的执行机飞到任务点上方低空（离地 < 0.5 m）即自动执行任务
void ASwarmManager::QuadExecute(FUavSim& U)
{
	if (U.Role != EUavRole::Delivery || U.Payload <= 0) return;
	const double Agl = U.Pos.Z - GroundZ(U.Pos.X, U.Pos.Y);
	if (Agl > 250) return;
	for (int32 s = 0; s < Sites.Num(); ++s)
	{
		FSite& St = Sites[s];
		if (!St.bActive || St.Done()) continue;
		const int32 Remain = St.Demand - St.Delivered - St.Inflight;
		if (Remain <= 0 || FVector::Dist2D(U.Pos, St.Pos) > 120) continue;
		if (U.KnownSites.IsValidIndex(s)) U.KnownSites[s] = 1;
		St.bAnyKnown = true;
		U.AssignedKits = FMath::Min(U.Payload, Remain);
		St.Inflight += U.AssignedKits;
		SpawnDrop(U, s);
		U.State = EUavState::External;
		return;
	}
}
