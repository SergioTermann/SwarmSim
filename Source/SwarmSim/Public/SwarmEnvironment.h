#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "SwarmEnvironment.generated.h"

class USkyAtmosphereComponent;
class UDirectionalLightComponent;
class USkyLightComponent;
class UExponentialHeightFogComponent;
class UVolumetricCloudComponent;
class UPostProcessComponent;

/** 大气天空 + 太阳 + 天光 + 体积云 + 高度雾 + 全局后处理，支持时段切换 */
UCLASS()
class SWARMSIM_API ASwarmEnvironment : public AActor
{
	GENERATED_BODY()
public:
	ASwarmEnvironment();
	virtual void BeginPlay() override;
	virtual void Tick(float DeltaSeconds) override;

	void CycleTimeOfDay();
	void ToggleClouds();
	FString TimeOfDayName() const;

protected:
	UPROPERTY() USkyAtmosphereComponent* Sky;
	UPROPERTY() UDirectionalLightComponent* Sun;
	UPROPERTY() USkyLightComponent* SkyLight;
	UPROPERTY() UExponentialHeightFogComponent* Fog;
	UPROPERTY() UVolumetricCloudComponent* Clouds;
	UPROPERTY() UPostProcessComponent* Post;

	int32 Preset = 0;
	FRotator TargetSun;
	void ApplyPreset();
};
