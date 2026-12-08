#include "SwarmTerrain.h"
#include "SwarmAssets.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Materials/MaterialInstanceDynamic.h"

// 所有尺寸以"仿真米"给出；渲染世界单位为 cm（×100），与仿真坐标一致。
// 实验室尺度 = 仿真米 × SwarmLab::LenScale（1/500），例如网格间距 500 仿真米 = 1 m。

ASwarmTerrain::ASwarmTerrain()
{
	PrimaryActorTick.bCanEverTick = false;
	Root = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
	RootComponent = Root;
}

UInstancedStaticMeshComponent* ASwarmTerrain::MakeISM(UStaticMesh* InMesh, UMaterialInterface* Mat, bool bShadow)
{
	UInstancedStaticMeshComponent* C = NewObject<UInstancedStaticMeshComponent>(this);
	C->SetStaticMesh(InMesh);
	C->SetMaterial(0, Mat);
	C->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	C->SetCastShadow(bShadow);
	C->SetupAttachment(RootComponent);
	C->RegisterComponent();
	AddInstanceComponent(C);
	return C;
}

void ASwarmTerrain::Build()
{
	BuildBackdrop();
	BuildFloor();
	BuildNetAndTruss();
	BuildBase();
}

// 远处的浅灰色背景（实验厅内墙与顶棚），不投影
void ASwarmTerrain::BuildBackdrop()
{
	UMaterialInterface* Wall = SwarmAssets::Emissive(this, FLinearColor(0.42f, 0.44f, 0.47f), 1.f);
	const double B = 60000, Top = 40000;
	const FVector S[] = { FVector(2 * B, 20, Top), FVector(2 * B, 20, Top), FVector(20, 2 * B, Top), FVector(20, 2 * B, Top), FVector(2 * B, 2 * B, 20) };
	const FVector P[] = { FVector(0, B, Top / 2), FVector(0, -B, Top / 2), FVector(B, 0, Top / 2), FVector(-B, 0, Top / 2), FVector(0, 0, Top) };
	for (int32 k = 0; k < 5; ++k) SwarmAssets::AddPart(this, Root, SwarmAssets::Cube(), Wall, P[k] * 100, FRotator::ZeroRotator, S[k], false);
	// 实验厅外圈地面
	SwarmAssets::AddPart(this, Root, SwarmAssets::Cube(), SwarmAssets::Lit(this, FLinearColor(0.2f, 0.21f, 0.22f), 0, 0.85f),
		FVector(0, 0, -4) * 100, FRotator::ZeroRotator, FVector(2 * B, 2 * B, 2), true);
}

// 场地地面：浅灰环氧地坪 + 1 m 网格（每 5 m 一条粗线）
void ASwarmTerrain::BuildFloor()
{
	SwarmAssets::AddPart(this, Root, SwarmAssets::Cube(), SwarmAssets::Lit(this, FLinearColor(0.46f, 0.47f, 0.48f), 0, 0.6f),
		FVector(0, 0, -1) * 100, FRotator::ZeroRotator, FVector(2 * HalfSize, 2 * HalfSize, 2), true);
	UInstancedStaticMeshComponent* Grid = MakeISM(SwarmAssets::Cube(), SwarmAssets::Lit(this, FLinearColor(0.82f, 0.83f, 0.84f), 0, 0.5f), false);
	const double Span = 2 * NetHalf;
	int32 Idx = 0;
	for (double T = -NetHalf; T <= NetHalf + 1; T += 500, ++Idx)
	{
		const double W = (Idx % 5 == 0) ? 14 : 6;
		Grid->AddInstance(FTransform(FRotator::ZeroRotator, FVector(T, 0, 0.15) * 100, FVector(W, Span, 0.3)), true);
		Grid->AddInstance(FTransform(FRotator::ZeroRotator, FVector(0, T, 0.15) * 100, FVector(Span, W, 0.3)), true);
	}
}

// 防护网、立柱、顶部桁架与动捕相机
void ASwarmTerrain::BuildNetAndTruss()
{
	const double N = NetHalf, H = NetHeight;
	UMaterialInterface* Metal = SwarmAssets::Lit(this, FLinearColor(0.12f, 0.12f, 0.13f), 0.7f, 0.35f);
	UMaterialInterface* NetMat = SwarmAssets::Holo(this, FLinearColor(0.25f, 0.27f, 0.3f), 0.05f, 0.25f, 0.06f);
	UInstancedStaticMeshComponent* Cords = MakeISM(SwarmAssets::Cube(), SwarmAssets::Lit(this, FLinearColor(0.08f, 0.08f, 0.09f), 0, 0.8f), false);

	for (int32 Side = 0; Side < 4; ++Side)
	{
		// Side 0/1：y = ±N 的两面；Side 2/3：x = ±N 的两面
		const bool bAlongX = Side < 2;
		const double Sgn = (Side % 2 == 0) ? 1.0 : -1.0;
		auto At = [&](double T, double Z) { return bAlongX ? FVector(T, Sgn * N, Z) : FVector(Sgn * N, T, Z); };
		const FVector Ext = bAlongX ? FVector(2 * N, 1, H) : FVector(1, 2 * N, H);

		SwarmAssets::AddPart(this, Root, SwarmAssets::Cube(), NetMat, At(0, H / 2) * 100, FRotator::ZeroRotator, Ext, false);
		for (double T = -N; T <= N + 1; T += 400)
			Cords->AddInstance(FTransform(FRotator::ZeroRotator, At(T, H / 2) * 100, FVector(3, 3, H)), true);
		for (double Z = 300; Z < H; Z += 400)
			Cords->AddInstance(FTransform(FRotator::ZeroRotator, At(0, Z) * 100, bAlongX ? FVector(2 * N, 3, 3) : FVector(3, 2 * N, 3)), true);
		for (double T = -N; T <= N + 1; T += 3100)
			SwarmAssets::AddPart(this, Root, SwarmAssets::Cylinder(), Metal, At(T, H / 2) * 100, FRotator::ZeroRotator, FVector(36, 36, H));
		// 顶部桁架（上下弦杆）
		const FVector Chord = bAlongX ? FVector(2 * N + 80, 36, 36) : FVector(36, 2 * N + 80, 36);
		SwarmAssets::AddPart(this, Root, SwarmAssets::Cube(), Metal, At(0, H + 20) * 100, FRotator::ZeroRotator, Chord);
		SwarmAssets::AddPart(this, Root, SwarmAssets::Cube(), Metal, At(0, H - 160) * 100, FRotator::ZeroRotator, Chord);

		// 动捕相机：朝向场地中心并向下俯视
		const FVector Inward = bAlongX ? FVector(0, -Sgn, 0) : FVector(-Sgn, 0, 0);
		const FVector Fwd = (Inward + FVector(0, 0, -0.7)).GetSafeNormal();
		const FRotator BodyRot = FRotationMatrix::MakeFromX(Fwd).Rotator();
		const FRotator RingRot = FRotationMatrix::MakeFromZ(Fwd).Rotator();
		for (int32 k = 0; k < 8; ++k)
		{
			const double T = -N + 700 + k * (2 * N - 1400) / 7.0;
			const FVector P = At(T, H - 70) + Inward * 70;
			SwarmAssets::AddPart(this, Root, SwarmAssets::Cube(), SwarmAssets::Lit(this, FLinearColor(0.02f, 0.02f, 0.025f), 0.3f, 0.4f), P * 100, BodyRot, FVector(70, 50, 50));
			SwarmAssets::AddPart(this, Root, SwarmAssets::Cylinder(), SwarmAssets::Emissive(this, FLinearColor(1.f, 0.08f, 0.05f), 18.f), (P + Fwd * 38) * 100, RingRot, FVector(42, 42, 4), false);
		}
	}
}

// 起降与充电区、通信基站（地面站）、操作台
void ASwarmTerrain::BuildBase()
{
	const FVector2D B = BasePos();
	const FVector C(B.X, B.Y, 0);
	UMaterialInterface* Yellow = SwarmAssets::Lit(this, FLinearColor(0.95f, 0.72f, 0.05f), 0, 0.5f);
	UMaterialInterface* White = SwarmAssets::Lit(this, FLinearColor(0.85f, 0.86f, 0.87f), 0, 0.5f);
	UMaterialInterface* Dark = SwarmAssets::Lit(this, FLinearColor(0.05f, 0.05f, 0.06f), 0.3f, 0.5f);

	// 起降区边框
	const double Hs = 750;
	for (int32 s = -1; s <= 1; s += 2)
	{
		SwarmAssets::AddPart(this, Root, SwarmAssets::Cube(), Yellow, (C + FVector(s * Hs, 0, 0.3)) * 100, FRotator::ZeroRotator, FVector(24, 2 * Hs + 24, 0.6), false);
		SwarmAssets::AddPart(this, Root, SwarmAssets::Cube(), Yellow, (C + FVector(0, s * Hs, 0.3)) * 100, FRotator::ZeroRotator, FVector(2 * Hs + 24, 24, 0.6), false);
	}
	// 充电垫阵列
	UInstancedStaticMeshComponent* Pads = MakeISM(SwarmAssets::Cube(), SwarmAssets::Lit(this, FLinearColor(0.16f, 0.17f, 0.18f), 0, 0.6f), false);
	for (int32 i = 0; i < 8; ++i)
		for (int32 j = 0; j < 8; ++j)
			Pads->AddInstance(FTransform(FRotator::ZeroRotator, (C + FVector(-560 + i * 160, -560 + j * 160, 0.4)) * 100, FVector(110, 110, 0.8)), true);

	// 通信基站：三脚架 + 路由器 + 双天线（顶部约 0.66 m）
	const FVector M = C + FVector(-90, 40, 0);
	for (int32 k = 0; k < 3; ++k)
	{
		const double A = k * 2 * PI / 3;
		const FVector Foot = M + FVector(FMath::Cos(A) * 90, FMath::Sin(A) * 90, 0);
		const FVector Top = M + FVector(0, 0, 280);
		SwarmAssets::AddPart(this, Root, SwarmAssets::Cylinder(), Dark, (Foot + Top) * 50, FRotationMatrix::MakeFromZ(Top - Foot).Rotator(), FVector(7, 7, (Top - Foot).Size()));
	}
	SwarmAssets::AddPart(this, Root, SwarmAssets::Cube(), White, (M + FVector(0, 0, 300)) * 100, FRotator::ZeroRotator, FVector(70, 50, 22));
	for (int32 s = -1; s <= 1; s += 2)
		SwarmAssets::AddPart(this, Root, SwarmAssets::Cylinder(), Dark, (M + FVector(0, s * 22, 345)) * 100, FRotator::ZeroRotator, FVector(5, 5, 70));
	SwarmAssets::AddPart(this, Root, SwarmAssets::Sphere(), SwarmAssets::Emissive(this, FLinearColor(0.1f, 1.f, 0.3f), 15.f), (M + FVector(30, 0, 313)) * 100, FRotator::ZeroRotator, FVector(8), false);

	// 操作台（网外）：桌面 + 桌腿 + 三块显示器
	const FVector Dk(-NetHalf - 450, B.Y, 0);
	SwarmAssets::AddPart(this, Root, SwarmAssets::Cube(), White, (Dk + FVector(0, 0, 370)) * 100, FRotator::ZeroRotator, FVector(320, 1000, 12));
	for (int32 i = -1; i <= 1; i += 2)
		for (int32 j = -1; j <= 1; j += 2)
			SwarmAssets::AddPart(this, Root, SwarmAssets::Cube(), Dark, (Dk + FVector(i * 140, j * 470, 182)) * 100, FRotator::ZeroRotator, FVector(14, 14, 364));
	for (int32 k = -1; k <= 1; ++k)
	{
		const FVector Sc = Dk + FVector(-60, k * 300, 500);
		const FRotator R(0, k * -12.f, 0);
		SwarmAssets::AddPart(this, Root, SwarmAssets::Cube(), Dark, Sc * 100, R, FVector(10, 270, 170));
		SwarmAssets::AddPart(this, Root, SwarmAssets::Cube(), SwarmAssets::Emissive(this, FLinearColor(0.25f, 0.5f, 0.85f), 3.f), (Sc + R.RotateVector(FVector(6, 0, 0))) * 100, R, FVector(2, 250, 150), false);
		SwarmAssets::AddPart(this, Root, SwarmAssets::Cube(), Dark, (Dk + FVector(-60, k * 300, 410)) * 100, FRotator::ZeroRotator, FVector(14, 14, 70));
	}
}
