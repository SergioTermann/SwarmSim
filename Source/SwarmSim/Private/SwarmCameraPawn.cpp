#include "SwarmCameraPawn.h"
#include "SwarmManager.h"
#include "SwarmUAV.h"
#include "SwarmTerrain.h"
#include "Camera/CameraComponent.h"
#include "Components/SceneCaptureComponent2D.h"
#include "Engine/TextureRenderTarget2D.h"
#include "Kismet/KismetMathLibrary.h"

ASwarmCameraPawn::ASwarmCameraPawn()
{
	PrimaryActorTick.bCanEverTick = true;
	PrimaryActorTick.TickGroup = TG_PostUpdateWork;
	Root = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
	RootComponent = Root;
	Cam = CreateDefaultSubobject<UCameraComponent>(TEXT("Camera"));
	Cam->SetupAttachment(Root);
	Cam->bConstrainAspectRatio = false;
	Pip = CreateDefaultSubobject<USceneCaptureComponent2D>(TEXT("Pip"));
	Pip->SetupAttachment(Root);
	Pip->SetUsingAbsoluteLocation(true);
	Pip->SetUsingAbsoluteRotation(true);
	Pip->bCaptureEveryFrame = true;
	Pip->bCaptureOnMovement = false;
	Pip->CaptureSource = ESceneCaptureSource::SCS_FinalColorLDR;
	Pip->FOVAngle = 40;
	AutoPossessPlayer = EAutoReceiveInput::Disabled;
}

void ASwarmCameraPawn::BeginPlay()
{
	Super::BeginPlay();
	PipRT = NewObject<UTextureRenderTarget2D>(this);
	PipRT->InitCustomFormat(512, 288, PF_B8G8R8A8, false);
	PipRT->ClearColor = FLinearColor::Black;
	PipRT->UpdateResourceImmediate(true);
	Pip->TextureTarget = PipRT;
	// 机载相机：自然色彩，略提对比与饱和以抵消远景大气散射
	FPostProcessSettings& P = Pip->PostProcessSettings;
	P.bOverride_ColorSaturation = true; P.ColorSaturation = FVector4(1.1, 1.1, 1.1, 1);
	P.bOverride_ColorContrast = true; P.ColorContrast = FVector4(1.1, 1.1, 1.1, 1);
	P.bOverride_VignetteIntensity = true; P.VignetteIntensity = 0.25f;
	Pip->PostProcessBlendWeight = 1.f;

	const FVector2D B = ASwarmTerrain::BasePos();
	FreeLoc = FVector(B.X * 100 - 60000, B.Y * 100 - 60000, 60000);
	OrbitTarget = FVector(B.X * 100, B.Y * 100, 30000);
	CurLoc = OrbitTarget + FVector(-200000, -200000, 120000);
	CurRot = (OrbitTarget - CurLoc).Rotation();
	SetActorLocationAndRotation(CurLoc, CurRot);
	TopCenter = FVector(0, 0, 0);
}

void ASwarmCameraPawn::SetMode(ECamMode NewMode)
{
	FromLoc = CurLoc; FromRot = CurRot.Quaternion(); FromFov = CurFov;
	BlendT = 0;
	BlendDur = (NewMode == ECamMode::Pod || Mode == ECamMode::Pod) ? 0.8 : 1.5;
	if (NewMode == ECamMode::Free) { FreeLoc = CurLoc; FreeRot = CurRot; FreeRot.Roll = 0; }
	if (NewMode == ECamMode::Chase) { ChaseYaw = 0; ChasePitch = -8; ChaseSubject = -1; }
	if (NewMode == ECamMode::Pod) { PodYaw = 0; PodPitch = 0; PodFov = 38; }
	if (NewMode == ECamMode::Cinematic) { ShotTimer = 0; }
	if (NewMode == ECamMode::TopDown) TopCenter = SwarmCentroid();
	Mode = NewMode;
	IdleTime = 0;
}

void ASwarmCameraPawn::Look(float DYaw, float DPitch)
{
	IdleTime = 0;
	switch (Mode)
	{
	case ECamMode::Orbit: OrbitYaw += DYaw; OrbitPitch = FMath::Clamp(OrbitPitch + DPitch, -88.f, -3.f); break;
	case ECamMode::Free: FreeRot.Yaw += DYaw; FreeRot.Pitch = FMath::Clamp(FreeRot.Pitch + DPitch, -89.f, 89.f); break;
	case ECamMode::Chase: case ECamMode::GroupSide: ChaseYaw += DYaw; ChasePitch = FMath::Clamp(ChasePitch + DPitch, -80.f, 30.f); break;
	case ECamMode::Pod: PodYaw = FMath::Clamp(PodYaw + DYaw, -120.f, 120.f); PodPitch = FMath::Clamp(PodPitch + DPitch, -50.f, 38.f); break;
	case ECamMode::TopDown: TopCenter += FVector(-DPitch, DYaw, 0) * TopHeight * 0.002f; break;
	default: break;
	}
}

void ASwarmCameraPawn::Zoom(float Steps)
{
	IdleTime = 0;
	const float F = FMath::Pow(0.87f, Steps);
	switch (Mode)
	{
	case ECamMode::Orbit: OrbitDist = FMath::Clamp(OrbitDist * F, 8000.f, 1500000.f); break;
	case ECamMode::Chase: case ECamMode::GroupSide: ChaseDist = FMath::Clamp(ChaseDist * F, 6000.f, 150000.f); break;
	case ECamMode::Pod: PodFov = FMath::Clamp(PodFov * F, 5.f, 70.f); break;
	case ECamMode::TopDown: TopHeight = FMath::Clamp(TopHeight * F, 150000.f, 2500000.f); break;
	case ECamMode::Free: FreeLoc += FreeRot.Vector() * Steps * 8000.f; break;
	default: break;
	}
}

void ASwarmCameraPawn::Move(const FVector& L, float Dt)
{
	if (L.IsNearlyZero()) return;
	IdleTime = 0;
	if (Mode == ECamMode::Free)
	{
		const double Agl = FMath::Max(2000.0, FreeLoc.Z - ASwarmTerrain::HeightAt(FreeLoc.X / 100, FreeLoc.Y / 100) * 100);
		const double Speed = FMath::Clamp(Agl * 1.2, 3000.0, 400000.0);
		const FRotator Yaw(0, FreeRot.Yaw, 0);
		FreeLoc += (FreeRot.Vector() * L.X + Yaw.RotateVector(FVector::RightVector) * L.Y + FVector::UpVector * L.Z) * Speed * Dt;
	}
	else if (Mode == ECamMode::TopDown)
	{
		TopCenter += FVector(L.X, L.Y, 0) * TopHeight * 0.6f * Dt;
	}
	else if (Mode == ECamMode::Orbit)
	{
		const FRotator Yaw(0, OrbitYaw, 0);
		OrbitTarget += (Yaw.RotateVector(FVector::ForwardVector) * L.X + Yaw.RotateVector(FVector::RightVector) * L.Y) * OrbitDist * 0.6f * Dt;
	}
}

FVector ASwarmCameraPawn::UavLoc(int32 i) const { return Manager ? Manager->UavRenderPos(i) : FVector::ZeroVector; }

FRotator ASwarmCameraPawn::UavRot(int32 i) const
{
	if (Manager && Manager->Uavs.IsValidIndex(i) && Manager->Uavs[i].Actor) return Manager->Uavs[i].Actor->GetActorRotation();
	return FRotator::ZeroRotator;
}

int32 ASwarmCameraPawn::SelectedIndex() const { return Manager ? Manager->Selected : 0; }

FVector ASwarmCameraPawn::SwarmCentroid() const
{
	if (!Manager) return FVector::ZeroVector;
	FVector C = FVector::ZeroVector; int32 N = 0;
	for (int32 i = 0; i < Manager->Uavs.Num(); ++i)
	{
		const FUavSim& U = Manager->Uavs[i];
		if (!U.IsAirborne() || U.State == EUavState::Returning) continue;
		C += UavLoc(i); N++;
	}
	if (!N) { const FVector B = Manager->BasePosM(); return FVector(B.X * 100, B.Y * 100, B.Z * 100 + 20000); }
	return C / N;
}

void ASwarmCameraPawn::ApplyPodLook(bool bOn)
{
	FPostProcessSettings& P = Cam->PostProcessSettings;
	P.bOverride_ColorSaturation = bOn; P.ColorSaturation = FVector4(1.1, 1.1, 1.1, 1);
	P.bOverride_ColorContrast = bOn; P.ColorContrast = FVector4(1.1, 1.1, 1.1, 1);
	P.bOverride_VignetteIntensity = true; P.VignetteIntensity = bOn ? 0.25f : 0.35f;
	Cam->PostProcessBlendWeight = 1.f;
}

bool ASwarmCameraPawn::ComputeView(ECamMode M, float Dt, FVector& Loc, FRotator& Rot, float& Fov)
{
	if (!Manager || Manager->Uavs.Num() == 0) return false;
	const int32 Sel = SelectedIndex();
	switch (M)
	{
	case ECamMode::Orbit:
	{
		OrbitTarget = FMath::VInterpTo(OrbitTarget, SwarmCentroid(), Dt, 0.6f);
		if (IdleTime > 6) OrbitYaw += Dt * 3.0f;
		Rot = FRotator(OrbitPitch, OrbitYaw, 0);
		Loc = OrbitTarget - Rot.Vector() * OrbitDist;
		const double Gz = ASwarmTerrain::HeightAt(Loc.X / 100, Loc.Y / 100) * 100 + 8000;
		if (Loc.Z < Gz) { Loc.Z = Gz; Rot = (OrbitTarget - Loc).Rotation(); }
		Fov = 55;
		return true;
	}
	case ECamMode::Free:
	{
		const double Gz = ASwarmTerrain::HeightAt(FreeLoc.X / 100, FreeLoc.Y / 100) * 100 + 500;
		FreeLoc.Z = FMath::Max(FreeLoc.Z, Gz);
		Loc = FreeLoc; Rot = FreeRot; Fov = 70;
		return true;
	}
	case ECamMode::Chase:
	{
		const FVector P = UavLoc(Sel);
		const FRotator R = UavRot(Sel);
		if (ChaseSubject != Sel) { ChaseSubject = Sel; SmoothChase = P; }
		SmoothChase = FMath::VInterpTo(SmoothChase, P, Dt, 6.f);
		const FRotator View(ChasePitch, R.Yaw + ChaseYaw, 0);
		Loc = SmoothChase - View.Vector() * ChaseDist + FVector(0, 0, ChaseDist * 0.18f);
		Rot = (P + FRotator(0, R.Yaw, 0).Vector() * 1500 - Loc).Rotation();
		Rot.Roll = R.Roll * 0.25f;
		Fov = 68;
		return true;
	}
	case ECamMode::Pod:
	{
		const ASwarmUAV* A = Manager->Uavs.IsValidIndex(Sel) ? Manager->Uavs[Sel].Actor : nullptr;
		if (!A) return false;
		const FTransform T = A->GetPodTransform();
		Loc = T.GetLocation();
		FRotator R = T.Rotator();
		R.Yaw += PodYaw; R.Pitch = FMath::Clamp(R.Pitch + PodPitch, -89.f, 10.f);
		Rot = R; Fov = PodFov;
		return true;
	}
	case ECamMode::GroupSide:
	{
		const int32 G = Manager->SelectedGroup;
		FVector C = FVector::ZeroVector; int32 N = 0; double Hd = 0;
		for (int32 i = 0; i < Manager->Uavs.Num(); ++i)
		{
			const FUavSim& U = Manager->Uavs[i];
			if (U.Group != G || !U.IsAirborne() || (U.State != EUavState::Formation && U.State != EUavState::Assemble && U.State != EUavState::Migrating)) continue;
			C += UavLoc(i); N++;
		}
		const int32 H = Manager->Groups.IsValidIndex(G) ? Manager->Groups[G].Head : -1;
		if (H >= 0) Hd = UavRot(H).Yaw; else Hd = UavRot(Sel).Yaw;
		if (!N) C = UavLoc(H >= 0 ? H : Sel); else C /= N;
		GroupTarget = FMath::VInterpTo(GroupTarget.IsNearlyZero() ? C : GroupTarget, C, Dt, 2.f);
		const FRotator View(-10 + ChasePitch * 0.5f, Hd + 90 + ChaseYaw, 0);
		Loc = GroupTarget - View.Vector() * (65000 + ChaseDist * 4.f);
		const double Gz = ASwarmTerrain::HeightAt(Loc.X / 100, Loc.Y / 100) * 100 + 6000;
		Loc.Z = FMath::Max(Loc.Z, Gz);
		Rot = (GroupTarget - Loc).Rotation();
		Fov = 42;
		return true;
	}
	case ECamMode::TopDown:
	{
		Loc = FVector(TopCenter.X, TopCenter.Y, 0) + FVector(0, 0, TopHeight);
		Rot = FRotator(-89.9f, 0, 0);
		Fov = 50;
		return true;
	}
	case ECamMode::Ground:
	{
		// 地面视角：位于距选中机最近的任务点附近，仰望集群
		const FVector P = UavLoc(Sel);
		int32 Best = -1; double Bd = 1e18;
		for (int32 s = 0; s < Manager->Sites.Num(); ++s)
		{
			if (!Manager->Sites[s].bActive) continue;
			const double D = FVector::Dist2D(Manager->Sites[s].Pos * 100, P);
			if (D < Bd) { Bd = D; Best = s; }
		}
		FVector S = Best >= 0 ? Manager->Sites[Best].Pos : Manager->BasePosM();
		const FVector Off = FVector(Manager->BasePosM() - S).GetSafeNormal2D() * 260;
		FVector G(S.X + Off.X, S.Y + Off.Y, 0);
		G.Z = ASwarmTerrain::HeightAt(G.X, G.Y) + 2.5;
		Loc = G * 100;
		Rot = (P - Loc).Rotation();
		Rot.Pitch = FMath::Clamp(Rot.Pitch, -10.f, 75.f);
		Fov = 60;
		return true;
	}
	case ECamMode::Cinematic:
		ComputeCinematic(Dt, Loc, Rot, Fov);
		return true;
	default: return false;
	}
}

void ASwarmCameraPawn::NextShot()
{
	if (!Manager) return;
	TArray<int32> Active;
	for (const FUavSim& U : Manager->Uavs) if (U.IsAirborne() && U.State != EUavState::Returning && U.State != EUavState::Assemble) Active.Add(U.Id);
	if (!Active.Num()) for (const FUavSim& U : Manager->Uavs) if (U.IsAirborne()) Active.Add(U.Id);
	ShotStart = Manager->SimTime;
	ShotTimer = 7.5 + FMath::FRand() * 3;
	ShotYaw = FMath::FRandRange(0.f, 360.f);
	if (!Active.Num()) { ShotType = 5; Caption = TEXT("全景 · 地面站"); return; }

	const bool bEvent = Manager->LastEventTime > LastFocusedEvent && Manager->SimTime - Manager->LastEventTime < 3.0;
	if (bEvent)
	{
		LastFocusedEvent = Manager->LastEventTime;
		ShotType = 4; ShotAnchor = Manager->LastEventPos * 100; ShotTimer = 9;
		Caption = Manager->LastEventText;
		return;
	}
	static const int32 Seq[] = { 5, 0, 1, 2, 3, 0, 6, 1, 2 };
	static int32 SeqIdx = 0;
	ShotType = Seq[SeqIdx++ % UE_ARRAY_COUNT(Seq)];
	ShotSubject = Active[FMath::RandRange(0, Active.Num() - 1)];
	if (ShotType == 0 || ShotType == 2)
	{
		TArray<int32> Heads; for (const FGroup& G : Manager->Groups) if (G.Head >= 0 && Manager->Uavs[G.Head].IsAirborne()) Heads.Add(G.Head);
		if (Heads.Num()) ShotSubject = Heads[FMath::RandRange(0, Heads.Num() - 1)];
	}
	if (ShotType == 3)
	{
		TArray<int32> Sv; for (const FUavSim& U : Manager->Uavs) if (U.Role == EUavRole::Survey && U.State == EUavState::Tasking) Sv.Add(U.Id);
		if (Sv.Num()) ShotSubject = Sv[FMath::RandRange(0, Sv.Num() - 1)]; else ShotType = 1;
	}
	const FUavSim& U = Manager->Uavs[ShotSubject];
	const FString& Gn = Manager->Groups[U.Group].Name;
	switch (ShotType)
	{
	case 0: Caption = FString::Printf(TEXT("%s · 簇首 %s 环绕镜头"), *Gn, *U.Name); break;
	case 1: Caption = FString::Printf(TEXT("%s · %s 跟随 · %s"), *Gn, *U.Name, SwarmText::StateName(U.Shown())); break;
	case 2:
	{
		Caption = FString::Printf(TEXT("%s · 编队低空飞越"), *Gn);
		const FVector P = UavLoc(ShotSubject); const FRotator R = UavRot(ShotSubject);
		const FVector F = FRotator(0, R.Yaw, 0).Vector(), S = FRotator(0, R.Yaw + 90, 0).Vector();
		ShotAnchor = P + F * 45000 + S * 9000;
		const double Gz = ASwarmTerrain::HeightAt(ShotAnchor.X / 100, ShotAnchor.Y / 100) * 100 + 3000;
		ShotAnchor.Z = FMath::Max(P.Z - 3000, Gz);
		break;
	}
	case 3: Caption = FString::Printf(TEXT("%s · %s 机载相机 · 区域搜索"), *Gn, *U.Name); break;
	case 5: Caption = TEXT("全局视角 · 空中无人集群"); break;
	case 6: Caption = TEXT("地面视角 · 任务点仰视集群"); break;
	default: break;
	}
}

void ASwarmCameraPawn::ComputeCinematic(float Dt, FVector& Loc, FRotator& Rot, float& Fov)
{
	ShotTimer -= Dt;
	const bool bNewEvent = Manager->LastEventTime > LastFocusedEvent && Manager->SimTime - Manager->LastEventTime < 1.5 && (Manager->SimTime - ShotStart) > 3.0;
	if (ShotTimer <= 0 || bNewEvent || !Manager->Uavs.IsValidIndex(ShotSubject))
	{
		NextShot();
		CaptionTime = 0;
		BlendT = 1; // 硬切
	}
	CaptionTime += Dt;
	const double Age = Manager->SimTime - ShotStart;
	ShotYaw += Dt * 7.f;
	switch (ShotType)
	{
	case 0:
	{
		const FVector P = UavLoc(ShotSubject);
		const FRotator V(-14, ShotYaw, 0);
		Loc = P - V.Vector() * 90000; Rot = (P - Loc).Rotation(); Fov = 50;
		break;
	}
	case 1:
	{
		const FVector P = UavLoc(ShotSubject); const FRotator R = UavRot(ShotSubject);
		const FRotator V(-6, R.Yaw + 25 * FMath::Sin(Age * 0.3), 0);
		Loc = P - V.Vector() * 34000 + FVector(0, 0, 6000);
		Rot = (P + FRotator(0, R.Yaw, 0).Vector() * 14000 - Loc).Rotation(); Rot.Roll = R.Roll * 0.3f; Fov = 62;
		break;
	}
	case 2:
	{
		const FVector P = UavLoc(ShotSubject);
		Loc = ShotAnchor; Rot = (P - Loc).Rotation(); Fov = 40;
		break;
	}
	case 3:
	{
		const ASwarmUAV* A = Manager->Uavs[ShotSubject].Actor;
		const FTransform T = A ? A->GetPodTransform() : FTransform::Identity;
		Loc = T.GetLocation(); Rot = T.Rotator(); Rot.Pitch = -55; Fov = 32;
		break;
	}
	case 4:
	{
		const FRotator V(-24, ShotYaw, 0);
		const FVector Tgt = ShotAnchor + FVector(0, 0, 15000);
		Loc = Tgt - V.Vector() * 110000;
		const double Gz = ASwarmTerrain::HeightAt(Loc.X / 100, Loc.Y / 100) * 100 + 8000;
		Loc.Z = FMath::Max(Loc.Z, Gz);
		Rot = (Tgt - Loc).Rotation(); Fov = 50;
		break;
	}
	case 6:
	{
		FRotator R; float F;
		ComputeView(ECamMode::Ground, Dt, Loc, R, F);
		Rot = R; Fov = 55;
		break;
	}
	case 5:
	default:
	{
		const FVector C = SwarmCentroid();
		const FRotator V(-30, ShotYaw, 0);
		Loc = C - V.Vector() * 380000; Rot = (C - Loc).Rotation(); Fov = 52;
		break;
	}
	}
}

void ASwarmCameraPawn::Tick(float Dt)
{
	Super::Tick(Dt);
	IdleTime += Dt;
	if (!Manager) return;

	FVector Loc = CurLoc; FRotator Rot = CurRot; float Fov = CurFov;
	if (ComputeView(Mode, Dt, Loc, Rot, Fov))
	{
		if (BlendT < 1)
		{
			BlendT = FMath::Min(1.0, BlendT + Dt / BlendDur);
			const float A = FMath::InterpEaseInOut(0.f, 1.f, (float)BlendT, 2.5f);
			// 远距离切换时抬升弧线，避免穿地
			const FVector Mid = FMath::Lerp(FromLoc, Loc, A) + FVector(0, 0, FMath::Sin(A * PI) * FMath::Min(150000.0, FVector::Dist(FromLoc, Loc) * 0.25));
			Loc = Mid;
			Rot = FQuat::Slerp(FromRot, Rot.Quaternion(), A).Rotator();
			Fov = FMath::Lerp(FromFov, Fov, A);
		}
		CurLoc = Loc; CurRot = Rot; CurFov = Fov;
	}
	SetActorLocationAndRotation(CurLoc, CurRot);
	Cam->SetFieldOfView(CurFov);
	ApplyPodLook(IsPodLook());

	// 画中画：选中机相机
	Pip->bCaptureEveryFrame = false;
	if (bPip && Manager->Uavs.IsValidIndex(Manager->Selected) && Manager->Uavs[Manager->Selected].Actor && (++PipFrame % 2 == 0))
	{
		const FTransform T = Manager->Uavs[Manager->Selected].Actor->GetPodTransform();
		Pip->SetWorldLocationAndRotation(T.GetLocation(), T.Rotator());
		Pip->CaptureSceneDeferred(); // 画中画半帧率刷新，降低 GPU 开销
	}
}
