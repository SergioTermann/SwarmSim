#include "SwarmAssets.h"
#include "Engine/StaticMesh.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Components/StaticMeshComponent.h"
#include "GameFramework/Actor.h"

namespace
{
	template <typename T>
	T* LoadCached(const TCHAR* Path)
	{
		static TMap<FString, TWeakObjectPtr<UObject>> Cache;
		if (TWeakObjectPtr<UObject>* Found = Cache.Find(Path))
		{
			if (Found->IsValid()) return Cast<T>(Found->Get());
		}
		T* Obj = LoadObject<T>(nullptr, Path, nullptr, LOAD_NoWarn | LOAD_Quiet);
		if (Obj)
		{
			Obj->AddToRoot();
			Cache.Add(Path, Obj);
		}
		return Obj;
	}

	UMaterialInterface* Fallback()
	{
		return LoadCached<UMaterialInterface>(TEXT("/Engine/BasicShapes/BasicShapeMaterial.BasicShapeMaterial"));
	}

	UMaterialInterface* BaseOr(const TCHAR* Path)
	{
		UMaterialInterface* M = LoadCached<UMaterialInterface>(Path);
		return M ? M : Fallback();
	}
}

namespace SwarmAssets
{
	UStaticMesh* Cube() { return LoadCached<UStaticMesh>(TEXT("/Engine/BasicShapes/Cube.Cube")); }
	UStaticMesh* Sphere() { return LoadCached<UStaticMesh>(TEXT("/Engine/BasicShapes/Sphere.Sphere")); }
	UStaticMesh* Cylinder() { return LoadCached<UStaticMesh>(TEXT("/Engine/BasicShapes/Cylinder.Cylinder")); }
	UStaticMesh* Cone() { return LoadCached<UStaticMesh>(TEXT("/Engine/BasicShapes/Cone.Cone")); }
	UStaticMesh* Plane() { return LoadCached<UStaticMesh>(TEXT("/Engine/BasicShapes/Plane.Plane")); }

	UMaterialInterface* TerrainMaterial() { return BaseOr(TEXT("/Game/SwarmSim/Materials/M_Terrain.M_Terrain")); }

	void SetColor(UMaterialInstanceDynamic* Mat, const FLinearColor& Color)
	{
		if (!Mat) return;
		Mat->SetVectorParameterValue(TEXT("Color"), Color);
		Mat->SetVectorParameterValue(TEXT("BaseColor"), Color);
	}

	UMaterialInstanceDynamic* Lit(UObject* Outer, const FLinearColor& Color, float Metallic, float Roughness, const FLinearColor& Emissive)
	{
		UMaterialInstanceDynamic* M = UMaterialInstanceDynamic::Create(BaseOr(TEXT("/Game/SwarmSim/Materials/M_Lit.M_Lit")), Outer);
		M->SetVectorParameterValue(TEXT("BaseColor"), Color);
		M->SetVectorParameterValue(TEXT("Color"), Color);
		M->SetScalarParameterValue(TEXT("Metallic"), Metallic);
		M->SetScalarParameterValue(TEXT("Roughness"), Roughness);
		M->SetVectorParameterValue(TEXT("Emissive"), Emissive);
		return M;
	}

	UMaterialInstanceDynamic* Emissive(UObject* Outer, const FLinearColor& Color, float Intensity)
	{
		UMaterialInstanceDynamic* M = UMaterialInstanceDynamic::Create(BaseOr(TEXT("/Game/SwarmSim/Materials/M_Emissive.M_Emissive")), Outer);
		M->SetVectorParameterValue(TEXT("Color"), Color);
		M->SetScalarParameterValue(TEXT("Intensity"), Intensity);
		return M;
	}

	UMaterialInstanceDynamic* Holo(UObject* Outer, const FLinearColor& Color, float Opacity, float EdgeBoost, float BaseGlow)
	{
		UMaterialInstanceDynamic* M = UMaterialInstanceDynamic::Create(BaseOr(TEXT("/Game/SwarmSim/Materials/M_Holo.M_Holo")), Outer);
		M->SetVectorParameterValue(TEXT("Color"), Color);
		M->SetScalarParameterValue(TEXT("Opacity"), Opacity);
		M->SetScalarParameterValue(TEXT("EdgeBoost"), EdgeBoost);
		M->SetScalarParameterValue(TEXT("BaseGlow"), BaseGlow);
		return M;
	}

	UStaticMeshComponent* AddPart(AActor* Owner, USceneComponent* Parent, UStaticMesh* Mesh, UMaterialInterface* Mat,
		const FVector& Loc, const FRotator& Rot, const FVector& Scale, bool bShadow)
	{
		UStaticMeshComponent* C = NewObject<UStaticMeshComponent>(Owner);
		C->SetMobility(EComponentMobility::Movable);
		C->SetStaticMesh(Mesh);
		C->SetCollisionEnabled(ECollisionEnabled::NoCollision);
		C->SetGenerateOverlapEvents(false);
		C->SetCastShadow(bShadow);
		C->SetupAttachment(Parent);
		C->SetRelativeLocation(Loc);
		C->SetRelativeRotation(Rot);
		C->SetRelativeScale3D(Scale);
		if (Mat) C->SetMaterial(0, Mat);
		C->RegisterComponent();
		Owner->AddInstanceComponent(C);
		return C;
	}
}
