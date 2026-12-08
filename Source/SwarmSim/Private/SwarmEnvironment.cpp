#include "SwarmEnvironment.h"
#include "Components/SkyAtmosphereComponent.h"
#include "Components/DirectionalLightComponent.h"
#include "Components/SkyLightComponent.h"
#include "Components/ExponentialHeightFogComponent.h"
#include "Components/VolumetricCloudComponent.h"
#include "Components/PostProcessComponent.h"
#include "Materials/MaterialInterface.h"

ASwarmEnvironment::ASwarmEnvironment()
{
	PrimaryActorTick.bCanEverTick = true;
	RootComponent = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));

	Sky = CreateDefaultSubobject<USkyAtmosphereComponent>(TEXT("Sky"));
	Sky->SetupAttachment(RootComponent);

	Sun = CreateDefaultSubobject<UDirectionalLightComponent>(TEXT("Sun"));
	Sun->SetupAttachment(RootComponent);
	Sun->SetMobility(EComponentMobility::Movable);
	Sun->SetAtmosphereSunLight(true);
	Sun->SetIntensity(10.f);
	Sun->SetLightColor(FLinearColor(1.f, 0.95f, 0.88f));
	Sun->SetDynamicShadowCascades(4);
	Sun->SetDynamicShadowDistanceMovableLight(400000.f);
	Sun->bCastCloudShadows = true;

	SkyLight = CreateDefaultSubobject<USkyLightComponent>(TEXT("SkyLight"));
	SkyLight->SetupAttachment(RootComponent);
	SkyLight->SetMobility(EComponentMobility::Movable);
	SkyLight->bRealTimeCapture = true;
	SkyLight->SetIntensity(1.f);

	Fog = CreateDefaultSubobject<UExponentialHeightFogComponent>(TEXT("Fog"));
	Fog->SetupAttachment(RootComponent);
	Fog->SetFogDensity(0.f);
	Fog->SetVisibility(false); // 室内实验厅：不加大气雾
	Fog->SetFogHeightFalloff(0.08f);
	Fog->SetFogInscatteringColor(FLinearColor(0.35f, 0.45f, 0.6f));
	Fog->SetDirectionalInscatteringColor(FLinearColor(1.f, 0.75f, 0.45f));
	Fog->SetStartDistance(40000.f);

	Clouds = CreateDefaultSubobject<UVolumetricCloudComponent>(TEXT("Clouds"));
	Clouds->SetupAttachment(RootComponent);
	Clouds->SetLayerBottomAltitude(3.2f);
	Clouds->SetLayerHeight(3.5f);

	Post = CreateDefaultSubobject<UPostProcessComponent>(TEXT("Post"));
	Post->SetupAttachment(RootComponent);
	Post->bUnbound = true;
	FPostProcessSettings& P = Post->Settings;
	P.bOverride_BloomIntensity = true; P.BloomIntensity = 0.5f;
	P.bOverride_VignetteIntensity = true; P.VignetteIntensity = 0.15f;
	P.bOverride_AutoExposureBias = true; P.AutoExposureBias = 0.3f;
	P.bOverride_ColorSaturation = true; P.ColorSaturation = FVector4(1.08, 1.08, 1.08, 1);
	P.bOverride_ColorContrast = true; P.ColorContrast = FVector4(1.04, 1.04, 1.04, 1);
}

void ASwarmEnvironment::BeginPlay()
{
	Super::BeginPlay();
	Clouds->SetVisibility(false); // 室内实验厅：天空被背景墙遮挡，仅保留天空光作环境照明
	ApplyPreset();
	Sun->SetWorldRotation(TargetSun);
}

void ASwarmEnvironment::ApplyPreset()
{
	switch (Preset)
	{
	// 室内顶光照明预设（主光源近乎垂直，模拟顶棚灯阵）
	case 0: TargetSun = FRotator(-72, 140, 0); Sun->SetLightColor(FLinearColor(1.f, 0.98f, 0.95f)); Sun->SetIntensity(6.f); break;  // 标准照明
	case 1: TargetSun = FRotator(-80, 60, 0); Sun->SetLightColor(FLinearColor(0.9f, 0.95f, 1.f)); Sun->SetIntensity(7.f); break;    // 冷白光
	case 2: TargetSun = FRotator(-65, 220, 0); Sun->SetLightColor(FLinearColor(1.f, 0.9f, 0.78f)); Sun->SetIntensity(5.f); break;   // 暖白光
	case 3: TargetSun = FRotator(-55, 300, 0); Sun->SetLightColor(FLinearColor(0.85f, 0.9f, 1.f)); Sun->SetIntensity(1.2f); break;  // 低照度
	default: break;
	}
}

FString ASwarmEnvironment::TimeOfDayName() const
{
	static const TCHAR* N[] = { TEXT("标准照明"), TEXT("冷白光"), TEXT("暖白光"), TEXT("低照度") };
	return N[Preset % 4];
}

void ASwarmEnvironment::CycleTimeOfDay()
{
	Preset = (Preset + 1) % 4;
	ApplyPreset();
}

void ASwarmEnvironment::ToggleClouds()
{
	// 室内场景不使用体积云
}

void ASwarmEnvironment::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);
	const FRotator Cur = Sun->GetComponentRotation();
	const FRotator N = FMath::RInterpTo(Cur, TargetSun, DeltaSeconds, 0.8f);
	if (!N.Equals(Cur, 0.01f)) Sun->SetWorldRotation(N);
}
