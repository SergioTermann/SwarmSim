#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Pawn.h"
#include "SwarmTypes.h"
#include "SwarmCameraPawn.generated.h"

class UCameraComponent;
class USceneCaptureComponent2D;
class UTextureRenderTarget2D;
class ASwarmManager;

/**
 * 多视角相机：全局环绕 / 自由漫游 / 跟随 / 机载相机 / 子群侧视 / 全局俯视 / 地面观察 / 自动巡览，
 * 模式切换时平滑过渡；另带画中画（选中无人机相机实时画面）。
 */
UCLASS()
class SWARMSIM_API ASwarmCameraPawn : public APawn
{
	GENERATED_BODY()
public:
	ASwarmCameraPawn();
	virtual void Tick(float DeltaSeconds) override;
	virtual void BeginPlay() override;

	void SetManager(ASwarmManager* M) { Manager = M; }
	void SetMode(ECamMode NewMode);
	ECamMode GetMode() const { return Mode; }

	// 输入
	void Look(float DYaw, float DPitch);
	void Zoom(float Steps);
	void Move(const FVector& Local, float Dt);
	void NotifyInput() { IdleTime = 0; }

	bool bPip = true;
	UTextureRenderTarget2D* GetPipTarget() const { return PipRT; }
	FString Caption;        // 自动巡览镜头字幕
	double CaptionTime = 0;
	bool IsPodLook() const { return Mode == ECamMode::Pod || (Mode == ECamMode::Cinematic && ShotType == 3); }

protected:
	UPROPERTY() USceneComponent* Root;
	UPROPERTY() UCameraComponent* Cam;
	UPROPERTY() USceneCaptureComponent2D* Pip;
	UPROPERTY() UTextureRenderTarget2D* PipRT;
	UPROPERTY() ASwarmManager* Manager;

	ECamMode Mode = ECamMode::Orbit;

	// 当前与过渡
	FVector CurLoc; FRotator CurRot; float CurFov = 60;
	FVector FromLoc; FQuat FromRot; float FromFov = 60;
	double BlendT = 1, BlendDur = 1.4;
	double IdleTime = 100;

	// 各模式参数
	FVector OrbitTarget = FVector::ZeroVector;
	float OrbitYaw = 35, OrbitPitch = -28, OrbitDist = 300000;
	FVector FreeLoc = FVector::ZeroVector; FRotator FreeRot = FRotator(-20, 45, 0);
	float ChaseYaw = 0, ChasePitch = -8, ChaseDist = 38000;
	float PodYaw = 0, PodPitch = 0, PodFov = 38;
	float TopHeight = 1000000; FVector TopCenter = FVector::ZeroVector;
	FVector SmoothChase = FVector::ZeroVector; int32 ChaseSubject = -1;
	FVector GroupTarget = FVector::ZeroVector;

	// 自动巡览
	double ShotTimer = 0; int32 ShotType = 0; int32 ShotSubject = 0; FVector ShotAnchor; double ShotStart = 0; double LastFocusedEvent = -100;
	float ShotYaw = 0;
	int32 PipFrame = 0;

	bool ComputeView(ECamMode M, float Dt, FVector& Loc, FRotator& Rot, float& Fov);
	void ComputeCinematic(float Dt, FVector& Loc, FRotator& Rot, float& Fov);
	void NextShot();
	FVector SwarmCentroid() const;
	FVector UavLoc(int32 i) const;
	FRotator UavRot(int32 i) const;
	int32 SelectedIndex() const;
	void ApplyPodLook(bool bOn);
};
