#pragma once

#include "CoreMinimal.h"

class UStaticMesh;
class UMaterialInterface;
class UMaterialInstanceDynamic;
class UStaticMeshComponent;
class USceneComponent;
class AActor;

/** 运行时资产访问：引擎基础几何体 + Scripts/setup_assets.py 生成的材质（缺失时回退到引擎材质）。 */
namespace SwarmAssets
{
	UStaticMesh* Cube();
	UStaticMesh* Sphere();
	UStaticMesh* Cylinder();
	UStaticMesh* Cone();
	UStaticMesh* Plane();

	UMaterialInterface* TerrainMaterial();

	UMaterialInstanceDynamic* Lit(UObject* Outer, const FLinearColor& Color, float Metallic = 0.1f, float Roughness = 0.5f, const FLinearColor& Emissive = FLinearColor::Black);
	UMaterialInstanceDynamic* Emissive(UObject* Outer, const FLinearColor& Color, float Intensity = 10.f);
	UMaterialInstanceDynamic* Holo(UObject* Outer, const FLinearColor& Color, float Opacity = 0.25f, float EdgeBoost = 2.f, float BaseGlow = 0.35f);

	void SetColor(UMaterialInstanceDynamic* Mat, const FLinearColor& Color);

	/** 在 Actor 上创建并挂接一个静态网格部件（运行时）。Scale 以引擎 100cm 基础体为单位。 */
	UStaticMeshComponent* AddPart(AActor* Owner, USceneComponent* Parent, UStaticMesh* Mesh, UMaterialInterface* Mat,
		const FVector& Loc, const FRotator& Rot, const FVector& Scale, bool bShadow = true);
}
