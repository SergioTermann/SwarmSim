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
			U.QVel = U.IsAirborne() ? FVector(FMath::Cos(U.Heading) * U.Speed, FMath::Sin(U.Heading) * U.Speed, U.ClimbRate) : FVector::ZeroVector;
			if (U.Task == ETaskType::Deliver && Sites.IsValidIndex(U.TaskIndex)) Sites[U.TaskIndex].Inflight = FMath::Max(0, Sites[U.TaskIndex].Inflight - U.AssignedKits);
			U.Task = ETaskType::None; U.TaskIndex = -1; U.AssignedKits = 0;
			if (U.bHead) { U.bHead = false; Groups[U.Group].Head = -1; }
			U.State = U.IsAirborne() ? EUavState::External : EUavState::Landed;
			U.bAvoiding = false;
		}
		U.bCmdPos = false; U.CmdVelUntil = 0; U.bLandCmd = false; U.bCmdYaw = false; U.CmdYawRate = 0;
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
			U.Speed = FMath::Max(18.0, FVector2D(U.QVel.X, U.QVel.Y).Size());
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
	U.bCmdPos = true; U.bLandCmd = false; U.bCmdYaw = false; U.CmdYawRate = 0; U.CmdVelUntil = 0;
	U.CmdPos = FVector(U.Pos.X, U.Pos.Y, GroundZ(U.Pos.X, U.Pos.Y) + FMath::Clamp(AltLab, 0.2, 4.0) / LS);
	U.CmdSpeed = LabSpeedToSim(0.8);
	U.bArrived = false;
	return true;
}

bool ASwarmManager::CmdLand(int32 Id)
{
	if (!EnsureExternal(this, Id)) return false;
	FUavSim& U = Uavs[Id];
	U.bLandCmd = true; U.bCmdPos = false; U.CmdVelUntil = 0; U.CmdYawRate = 0; U.bArrived = false;
	return true;
}

bool ASwarmManager::CmdHover(int32 Id)
{
	if (!EnsureExternal(this, Id)) return false;
	FUavSim& U = Uavs[Id];
	U.bLandCmd = false; U.bCmdPos = false; U.CmdVelUntil = 0; U.CmdYawRate = 0; U.bArrived = true;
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
	U.CmdPos = P; U.bCmdPos = true; U.bLandCmd = false; U.CmdVelUntil = 0; U.CmdYawRate = 0;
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
	U.bCmdPos = false; U.bLandCmd = false; U.bCmdYaw = false; U.bArrived = false;
	return true;
}

bool ASwarmManager::CmdYaw(int32 Id, double YawDeg)
{
	if (!EnsureExternal(this, Id)) return false;
	FUavSim& U = Uavs[Id];
	U.bCmdYaw = true; U.CmdYaw = FMath::DegreesToRadians(YawDeg); U.CmdYawRate = 0;
	return true;
}

// 四旋翼动力学：期望速度 → 加速度受限跟踪（执行器有效因子 ρ 降低可用加速度，偏置造成偏航漂移）
void ASwarmManager::QuadStep(FUavSim& U)
{
	const double VMax = LabSpeedToSim(1.5), VzMax = LabSpeedToSim(0.8);
	const double AMax = LabAccelToSim(2.5) * U.Rho;
	const double YawMax = LabRateToSim(120.0);
	const double Gz = GroundZ(U.Pos.X, U.Pos.Y);
	const FVector Fwd(FMath::Cos(U.Heading), FMath::Sin(U.Heading), 0), Right(-FMath::Sin(U.Heading), FMath::Cos(U.Heading), 0);

	if (U.State == EUavState::ForcedLanding) { U.QVel = FVector::ZeroVector; U.Speed = 0; U.ClimbRate = 0; U.TurnRate = 0; return; }

	// 着陆状态：在起降区内充电、补充任务载荷；收到上升指令才起飞
	if (U.State == EUavState::Landed)
	{
		U.QVel = FVector::ZeroVector; U.Speed = 0; U.ClimbRate = 0; U.TurnRate = 0;
		if (FVector::Dist2D(U.Pos, BasePosM()) < 800)
		{
			U.Battery = FMath::Min(1.0, U.Battery + Dt / 60.0);
			if (U.Role == EUavRole::Delivery) U.Payload = 2;
			U.bActuatorFault = false; U.Rho = 1; U.Bias = 0;
		}
		const bool bUp = (U.bCmdPos && U.CmdPos.Z > Gz + 20) || (U.CmdVelUntil > SimTime && U.CmdVel.Z > 0) || (U.Control == EControl::Manual && U.ManualIn.Z > 0.1);
		if (!bUp) return;
		U.State = EUavState::External;
	}

	// 电量保护：低于 3% 时强制就地降落
	if (U.Battery < 0.03 && !U.bLandCmd)
	{
		U.bLandCmd = true; U.bCmdPos = false; U.CmdVelUntil = 0; U.bArrived = false;
		Log(ESwarmEventKind::Fault, FString::Printf(TEXT("%s 电量不足，外部控制下自动就地降落"), *U.Name), &U.Pos);
	}

	// ---- 期望速度 ----
	FVector Vd = FVector::ZeroVector;
	double YawRate = 0;
	if (U.bLandCmd)
	{
		Vd = FVector(0, 0, -LabSpeedToSim(0.4));
	}
	else if (U.Control == EControl::Manual)
	{
		Vd = (Fwd * U.ManualIn.X + Right * U.ManualIn.Y) * VMax * 0.8 + FVector(0, 0, U.ManualIn.Z * VzMax);
		YawRate = U.ManualYaw * YawMax;
	}
	else if (U.bCmdPos)
	{
		const FVector D = U.CmdPos - U.Pos;
		Vd = D * (1.2 / TP);                       // 位置环：实验室增益 1.2 /s
		Vd = ClampXY(Vd, FMath::Min(U.CmdSpeed, VMax));
		Vd.Z = FMath::Clamp(Vd.Z, -VzMax, VzMax);
		if (D.Size() < 25 && U.QVel.Size() < LabSpeedToSim(0.08)) U.bArrived = true;
	}
	else if (SimTime < U.CmdVelUntil)
	{
		Vd = ClampXY(U.CmdVel, VMax);
		Vd.Z = FMath::Clamp(Vd.Z, -VzMax, VzMax);
		YawRate = FMath::Clamp(U.CmdYawRate, -YawMax, YawMax);
	}
	else if (!U.bArrived && U.CmdVelUntil > 0)
	{
		U.bArrived = true; // 速度指令时长结束，转入悬停
	}

	// ---- 气流扰动：区域内受切向风推动并加剧耗电 ----
	U.bInStorm = InHazard(U.Pos, EHazardType::Storm);
	FVector Wind = FVector::ZeroVector;
	for (const FHazard& Hz : Hazards)
	{
		if (!Hz.bAlive || Hz.Type != EHazardType::Storm) continue;
		const FVector R = FVector(U.Pos.X - Hz.Pos.X, U.Pos.Y - Hz.Pos.Y, 0);
		const double D = R.Size();
		if (D > Hz.Radius || D < 1) continue;
		Wind += FVector(-R.Y, R.X, 0) / D * LabAccelToSim(1.2) * (1.0 - D / Hz.Radius);
	}

	// ---- 加速度受限的速度跟踪 ----
	FVector DV = Vd - U.QVel;
	const double Step = AMax * Dt;
	if (DV.Size() > Step) DV = DV.GetSafeNormal() * Step;
	U.QVel += DV + Wind * Dt;
	U.Pos += U.QVel * Dt;

	// 防护网与顶部桁架约束
	const double Lim = ASwarmTerrain::NetHalf - 60;
	if (FMath::Abs(U.Pos.X) > Lim) { U.Pos.X = FMath::Sign(U.Pos.X) * Lim; U.QVel.X = 0; }
	if (FMath::Abs(U.Pos.Y) > Lim) { U.Pos.Y = FMath::Sign(U.Pos.Y) * Lim; U.QVel.Y = 0; }
	const double Ceil = ASwarmTerrain::NetHeight - 120;
	if (U.Pos.Z > Ceil) { U.Pos.Z = Ceil; U.QVel.Z = FMath::Min(0.0, U.QVel.Z); }

	// 触地即着陆
	if (U.Pos.Z <= Gz + 1.5 && U.QVel.Z <= 0)
	{
		U.Pos.Z = Gz + 1.5;
		U.QVel = FVector::ZeroVector;
		U.State = EUavState::Landed;
		if (U.bLandCmd) { U.bLandCmd = false; U.bArrived = true; }
		U.bCmdPos = false; U.CmdVelUntil = 0;
	}

	// ---- 偏航 ----
	if (U.bCmdYaw) YawRate = FMath::Clamp(Wrap(U.CmdYaw - U.Heading) * (2.0 / TP), -YawMax, YawMax);
	else if (U.Control != EControl::Manual && YawRate == 0 && FVector2D(U.QVel.X, U.QVel.Y).Size() > LabSpeedToSim(0.15))
		YawRate = FMath::Clamp(Wrap(FMath::Atan2(U.QVel.Y, U.QVel.X) - U.Heading) * (1.5 / TP), -YawMax, YawMax); // 无偏航指令时机头朝向速度方向
	YawRate += U.Bias;
	U.Heading = Wrap(U.Heading + YawRate * Dt);
	U.TurnRate = YawRate;
	U.Speed = FVector2D(U.QVel.X, U.QVel.Y).Size();
	U.ClimbRate = U.QVel.Z;

	// 能耗（悬停也耗电）
	U.Battery = FMath::Max(0.0, U.Battery - Dt / 1400.0 * (0.6 + FMath::Square(U.Speed / VMax)) * (U.bInStorm ? 2.5 : 1.0));

	if (U.State == EUavState::External) QuadExecute(U);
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
