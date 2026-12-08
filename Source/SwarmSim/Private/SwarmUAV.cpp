#include "SwarmUAV.h"
#include "SwarmAssets.h"
#include "Components/StaticMeshComponent.h"
#include "Materials/MaterialInstanceDynamic.h"

ASwarmUAV::ASwarmUAV()
{
	PrimaryActorTick.bCanEverTick = false;
	Root = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
	RootComponent = Root;
	Root->SetMobility(EComponentMobility::Movable);
	Model = CreateDefaultSubobject<USceneComponent>(TEXT("Model"));
	Model->SetupAttachment(Root);
}

static FLinearColor RoleColor(EUavRole R)
{
	switch (R)
	{
	case EUavRole::Survey: return FLinearColor(0.92f, 0.92f, 0.92f);   // 感知：白
	case EUavRole::Delivery: return FLinearColor(0.95f, 0.62f, 0.2f);  // 执行：浅橙
	case EUavRole::Relay: return FLinearColor(0.35f, 0.58f, 0.92f);    // 中继：浅蓝
	case EUavRole::Support: return FLinearColor(0.3f, 0.72f, 0.62f);   // 辅助：青绿
	default: return FLinearColor::Gray;
	}
}

void ASwarmUAV::Init(const FUavSim& S, const FLinearColor& GroupColor, float InVisualScale)
{
	using namespace SwarmAssets;
	Role = S.Role;
	VisualScale = InVisualScale;
	Model->SetRelativeScale3D(FVector(VisualScale));

	BodyMat = Lit(this, RoleColor(S.Role), 0.1f, 0.35f);
	GroupMat = Lit(this, GroupColor, 0.2f, 0.4f, GroupColor * 2.f);
	UMaterialInstanceDynamic* Dark = Lit(this, FLinearColor(0.05f, 0.05f, 0.055f), 0.3f, 0.4f);
	UMaterialInstanceDynamic* Arm = Lit(this, FLinearColor(0.22f, 0.23f, 0.25f), 0.3f, 0.45f);
	UMaterialInstanceDynamic* Light = Lit(this, FLinearColor(0.85f, 0.86f, 0.88f), 0.1f, 0.4f);
	UMaterialInstanceDynamic* Disk = Holo(this, FLinearColor(0.8f, 0.82f, 0.85f), 0.10f, 0.4f, 0.05f);

	// 四旋翼：机身 / 机臂 / 电机 / 旋翼 / 起落架（以 1×比例 cm 计，整体由 Model 放大）
	AddPart(this, Model, Cube(), BodyMat, FVector(0, 0, 0), FRotator::ZeroRotator, FVector(0.46, 0.34, 0.14));
	AddPart(this, Model, Sphere(), BodyMat, FVector(0, 0, 6), FRotator::ZeroRotator, FVector(0.52, 0.4, 0.22));
	AddPart(this, Model, Cube(), GroupMat, FVector(24, 0, 2), FRotator::ZeroRotator, FVector(0.06, 0.3, 0.06)); // 机头编组色条，指示航向
	// 子群色 LED 灯带（自发光，远景下也能分辨个体与子群）
	LedMat = Emissive(this, GroupColor, 6.f);
	AddPart(this, Model, Cube(), LedMat, FVector(0, 0, -5), FRotator::ZeroRotator, FVector(0.5, 0.38, 0.035), false);
	for (int32 k = 0; k < 4; ++k)
	{
		const float Yaw = 45.f + 90.f * k;
		const FVector D = FRotator(0, Yaw, 0).Vector();
		AddPart(this, Model, Cylinder(), Arm, D * 48 + FVector(0, 0, 2), FRotator(90, Yaw, 0), FVector(0.07, 0.07, 0.8));
		AddPart(this, Model, Cylinder(), Dark, D * 90 + FVector(0, 0, 3), FRotator::ZeroRotator, FVector(0.13, 0.13, 0.12));
		AddPart(this, Model, Cylinder(), GroupMat, D * 90 + FVector(0, 0, 10), FRotator::ZeroRotator, FVector(0.1, 0.1, 0.03));
		AddPart(this, Model, Cylinder(), Disk, D * 90 + FVector(0, 0, 13), FRotator::ZeroRotator, FVector(0.78, 0.78, 0.004), false);
		Rotors.Add(AddPart(this, Model, Cube(), Dark, D * 90 + FVector(0, 0, 13), FRotator(0, k * 30.f, 0), FVector(0.74, 0.05, 0.008), false));
	}
	for (int32 sy = -1; sy <= 1; sy += 2)
	{
		for (int32 sx = -1; sx <= 1; sx += 2)
			AddPart(this, Model, Cylinder(), Dark, FVector(sx * 16, sy * 20, -17), FRotator::ZeroRotator, FVector(0.025, 0.025, 0.22));
		AddPart(this, Model, Cube(), Dark, FVector(0, sy * 20, -28), FRotator::ZeroRotator, FVector(0.56, 0.03, 0.03));
	}

	// 航行灯：左前红、右前绿，顶部白色频闪
	AddPart(this, Model, Sphere(), Emissive(this, FLinearColor(1, 0.02f, 0.01f), 60.f), FRotator(0, -45, 0).Vector() * 90 + FVector(0, 0, -6), FRotator::ZeroRotator, FVector(0.06), false);
	AddPart(this, Model, Sphere(), Emissive(this, FLinearColor(0.02f, 1, 0.08f), 60.f), FRotator(0, 45, 0).Vector() * 90 + FVector(0, 0, -6), FRotator::ZeroRotator, FVector(0.06), false);
	Strobe = AddPart(this, Model, Sphere(), Emissive(this, FLinearColor(1, 1, 1), 120.f), FVector(-12, 0, 18), FRotator::ZeroRotator, FVector(0.06), false);

	// 演化博弈策略指示灯（合作=青 / 非合作=琥珀）
	BeaconMat = Emissive(this, FLinearColor(0.1f, 0.9f, 1.f), 25.f);
	Beacon = AddPart(this, Model, Sphere(), BeaconMat, FVector(8, 0, 17), FRotator::ZeroRotator, FVector(0.1), false);

	switch (S.Role)
	{
	case EUavRole::Survey:
		// 机头下方的多光谱相机云台
		AddPart(this, Model, Sphere(), Light, FVector(22, 0, -13), FRotator::ZeroRotator, FVector(0.16));
		AddPart(this, Model, Cylinder(), Dark, FVector(29, 0, -13), FRotator(90, 0, 0), FVector(0.08, 0.08, 0.03));
		break;
	case EUavRole::Delivery:
		// 机腹两个任务载荷盒（剩余任务容量）
		for (int32 k = -1; k <= 1; k += 2)
			PayloadPods.Add(AddPart(this, Model, Cube(), Lit(this, FLinearColor(0.95f, 0.92f, 0.65f), 0, 0.6f), FVector(0, k * 9, -16), FRotator::ZeroRotator, FVector(0.2, 0.16, 0.12)));
		break;
	case EUavRole::Relay:
		// 顶部双天线
		for (int32 k = -1; k <= 1; k += 2)
		{
			AddPart(this, Model, Cylinder(), Dark, FVector(-14, k * 10, 28), FRotator::ZeroRotator, FVector(0.018, 0.018, 0.4));
			AddPart(this, Model, Sphere(), Light, FVector(-14, k * 10, 48), FRotator::ZeroRotator, FVector(0.05));
		}
		break;
	case EUavRole::Support:
		// 顶部通信增强罩
		AddPart(this, Model, Sphere(), Light, FVector(-12, 0, 15), FRotator::ZeroRotator, FVector(0.26, 0.26, 0.12));
		break;
	default: break;
	}

	// 感知相机视场（世界空间竖直向下）
	if (S.Role == EUavRole::Survey)
	{
		FootMat = Holo(this, FLinearColor(0.15f, 0.65f, 1.f), 0.10f, 1.5f, 0.25f);
		Footprint = AddPart(this, Root, Cone(), FootMat, FVector::ZeroVector, FRotator::ZeroRotator, FVector(1), false);
		Footprint->SetUsingAbsoluteRotation(true);
		Footprint->SetUsingAbsoluteScale(true);
		Footprint->SetVisibility(false);
	}
}

void ASwarmUAV::SetGroupColor(const FLinearColor& C)
{
	if (LedMat) LedMat->SetVectorParameterValue(TEXT("Color"), C);
	if (GroupMat)
	{
		GroupMat->SetVectorParameterValue(TEXT("BaseColor"), C);
		GroupMat->SetVectorParameterValue(TEXT("Color"), C);
		GroupMat->SetVectorParameterValue(TEXT("Emissive"), C * 2.f);
	}
}

void ASwarmUAV::UpdateVisual(const FUavSim& S, float SimTime, double Agl, bool bShowFootprint)
{
	// 四旋翼姿态：前飞时机体前倾，转弯时向内侧倾斜
	double Pitch = -FMath::Min(S.Speed * 0.45, 14.0);
	double Bank = FMath::RadiansToDegrees(FMath::Atan(S.Speed * S.TurnRate / 9.81));
	Bank = FMath::Clamp(Bank, -30.0, 30.0);
	if (S.Control != EControl::Auto)
	{
		// 外部控制的四旋翼可侧飞 / 倒飞：按机体系速度前倾、侧倾（满速约 16°）
		const double Vf = S.QVel.X * FMath::Cos(S.Heading) + S.QVel.Y * FMath::Sin(S.Heading);
		const double Vr = -S.QVel.X * FMath::Sin(S.Heading) + S.QVel.Y * FMath::Cos(S.Heading);
		const double VMax = 1.5 / (SwarmLab::LenScale * SwarmLab::SimPerLab);
		Pitch = -FMath::Clamp(Vf / VMax * 16.0, -16.0, 16.0);
		Bank = FMath::Clamp(Vr / VMax * 16.0, -16.0, 16.0);
	}
	if (!S.IsAirborne()) { Bank = 0; Pitch = 0; }
	const FRotator Rot(Pitch, FMath::RadiansToDegrees(S.Heading), Bank);
	SetActorLocationAndRotation(S.Pos * 100.0, Rot);

	if (S.IsAirborne()) PropAngle = FMath::Fmod(PropAngle + 61.0, 360.0);
	for (int32 k = 0; k < Rotors.Num(); ++k)
		Rotors[k]->SetRelativeRotation(FRotator(0, (k % 2 ? -PropAngle : PropAngle) + k * 30.0, 0));
	const bool bStrobeOn = FMath::Fmod(SimTime + S.Id * 0.137, 1.2) < 0.08;
	Strobe->SetVisibility(bStrobeOn && S.State != EUavState::Landed);

	FLinearColor BC = S.Strategy == EStrategy::Cooperate ? FLinearColor(0.1f, 0.9f, 1.f) : FLinearColor(1.f, 0.55f, 0.05f);
	if (S.State == EUavState::ForcedLanding) BC = (FMath::Fmod(SimTime, 0.8) < 0.4) ? FLinearColor(1, 0.05f, 0.02f) : FLinearColor::Black;
	BeaconMat->SetVectorParameterValue(TEXT("Color"), BC);

	for (int32 k = 0; k < PayloadPods.Num(); ++k)
	{
		PayloadPods[k]->SetVisibility(k < S.Payload);
	}

	if (Footprint)
	{
		const bool bShow = bShowFootprint && S.IsAirborne() && S.State != EUavState::Returning && Agl > 30;
		Footprint->SetVisibility(bShow);
		if (bShow)
		{
			const double R = Agl * FMath::Tan(FMath::DegreesToRadians(32.0));
			Footprint->SetWorldLocation(S.Pos * 100.0 - FVector(0, 0, Agl * 50.0));
			Footprint->SetWorldRotation(FRotator::ZeroRotator);
			Footprint->SetWorldScale3D(FVector(R * 2.0, R * 2.0, Agl));
		}
	}
}

FTransform ASwarmUAV::GetPodTransform() const
{
	const FRotator R = GetActorRotation();
	const FRotator Flat(0, R.Yaw, 0);
	const FVector Loc = GetActorLocation() + Flat.RotateVector(FVector(32, 0, -20) * VisualScale);
	return FTransform(FRotator(-38, R.Yaw, 0), Loc);
}
