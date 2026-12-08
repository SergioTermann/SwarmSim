#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "SwarmTypes.h"
#include "SwarmUAV.generated.h"

class UStaticMeshComponent;
class UMaterialInstanceDynamic;

/** 四旋翼无人机可视化体。动力学与决策在 ASwarmManager 中计算，本类只负责外观。 */
UCLASS()
class SWARMSIM_API ASwarmUAV : public AActor
{
	GENERATED_BODY()
public:
	ASwarmUAV();

	void Init(const FUavSim& S, const FLinearColor& GroupColor, float InVisualScale);
	void UpdateVisual(const FUavSim& S, float SimTime, double Agl, bool bShowFootprint);
	void SetGroupColor(const FLinearColor& C);

	/** 机载相机位姿（世界坐标，cm） */
	FTransform GetPodTransform() const;
	FVector GetWorldPos() const { return GetActorLocation(); }

	float VisualScale = 3.f;

protected:
	UPROPERTY() USceneComponent* Root;
	UPROPERTY() USceneComponent* Model;
	UPROPERTY() TArray<UStaticMeshComponent*> Rotors;
	UPROPERTY() UStaticMeshComponent* Strobe;
	UPROPERTY() UStaticMeshComponent* Beacon;
	UPROPERTY() UStaticMeshComponent* Footprint;
	UPROPERTY() TArray<UStaticMeshComponent*> PayloadPods;
	UPROPERTY() UMaterialInstanceDynamic* BeaconMat;
	UPROPERTY() UMaterialInstanceDynamic* GroupMat;
	UPROPERTY() UMaterialInstanceDynamic* BodyMat;
	UPROPERTY() UMaterialInstanceDynamic* FootMat;
	UPROPERTY() UMaterialInstanceDynamic* LedMat = nullptr;
	double RotorAngle[4] = { 0, 0, 0, 0 };
	EUavRole Role = EUavRole::Survey;
};
