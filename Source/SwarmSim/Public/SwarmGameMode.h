#pragma once

#include "CoreMinimal.h"
#include "GameFramework/GameModeBase.h"
#include "GameFramework/PlayerController.h"
#include "SwarmGameMode.generated.h"

class ASwarmManager;
class ASwarmEnvironment;
class ASwarmCameraPawn;

UCLASS()
class SWARMSIM_API ASwarmGameMode : public AGameModeBase
{
	GENERATED_BODY()
public:
	ASwarmGameMode();
	virtual void StartPlay() override;
};

UCLASS()
class SWARMSIM_API ASwarmPlayerController : public APlayerController
{
	GENERATED_BODY()
public:
	ASwarmPlayerController();
	virtual void BeginPlay() override;
	virtual void SetupInputComponent() override;
	virtual void PlayerTick(float DeltaTime) override;

	ASwarmManager* GetManager() const { return Manager; }
	ASwarmEnvironment* GetEnv() const { return Env; }
	ASwarmCameraPawn* GetCam() const;

	bool bShowHud = true;
	bool bShowHelp = false;
	int32 InfoPanel = 0; // 右侧信息面板：0 飞行器动力学 / 1 画中画 / 2 关闭（P 键循环）
	FString Toast;
	double ToastTime = -100;
	double RealTime = 0;

	// -autoshot：自动遍历视角并截图（用于验证与文档配图）
	bool bAutoShot = false;
	double AutoT = 0;
	int32 AutoStep = 0;
	void TickAutoShot(float Dt);

	// 实验设置面板（机队规模）与界面按钮
	bool bSetupOpen = false;
	bool bSetupFirst = true;
	int32 SetupN = 6;
	void OpenSetup();
	void CloseSetup(bool bApply);
	void HandleButton(int32 Action);

	// 键盘驾驶：M 接管 / 交还选中无人机
	int32 PilotIndex() const;

protected:
	UPROPERTY() ASwarmManager* Manager = nullptr;
	UPROPERTY() ASwarmEnvironment* Env = nullptr;

	void Bind();
	void Say(const FString& S);
	void Cam(int32 M);
	void Cam1(); void Cam2(); void Cam3(); void Cam4(); void Cam5(); void Cam6(); void Cam7(); void Cam8();
	void NextUav(); void PrevUav(); void NextGroup();
	void TogglePause(); void Faster(); void Slower();
	void ToggleLinks(); void ToggleTrails(); void ToggleLabels(); void ToggleFoot(); void ToggleOmni(); void TogglePackets();
	void ToggleHelp(); void ToggleHud(); void TogglePip(); void ToggleClouds(); void CycleTod();
	void EvStorm(); void EvIntf(); void EvFault(); void EvComm(); void EvSite(); void EvRandom();
	void CycleQuality(); int32 Quality = 1;
	void ResetSim(); void Click(); void WheelUp(); void WheelDown(); void Quit();
	void TogglePilot(); void ToggleSetupKey(); void EnterKey(); void ReleaseApi(); void ToggleForces();
	bool bPausedBeforeSetup = false;
	bool bSetupPending = true;
};
