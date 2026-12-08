#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "SwarmTerrain.generated.h"

class UInstancedStaticMeshComponent;

/**
 * 室内飞行实验室（动捕实验场）：地面网格、防护网、动捕相机桁架、起降充电区、操作台。
 * 仿真在"仿真米"下进行，按 SwarmLab::LenScale 换算到实验室尺度（1 仿真米 = 2 mm），
 * 因此 14 km 的仿真区域对应 28 m × 28 m 的飞行场地。地面平坦，HeightAt 恒为 0。
 */
UCLASS()
class SWARMSIM_API ASwarmTerrain : public AActor
{
	GENERATED_BODY()
public:
	ASwarmTerrain();

	static constexpr double HalfSize = 7000.0;      // 场地半宽（仿真米）
	static constexpr double NetHalf = 6200.0;       // 防护网半宽（仿真米）
	static constexpr double NetHeight = 2300.0;     // 防护网 / 桁架高度（仿真米，约 4.6 m）
	static constexpr double WaterLevel = 0.0;
	static FVector2D BasePos() { return FVector2D(-4600.0, -4300.0); }

	static double HeightAt(double X, double Y) { return 0.0; }

	void Build();

protected:
	UPROPERTY() USceneComponent* Root;

	UInstancedStaticMeshComponent* MakeISM(UStaticMesh* Mesh, UMaterialInterface* Mat, bool bShadow);
	void BuildFloor();
	void BuildNetAndTruss();
	void BuildBase();
	void BuildBackdrop();
};
