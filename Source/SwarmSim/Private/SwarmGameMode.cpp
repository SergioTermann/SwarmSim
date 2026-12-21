#include "SwarmGameMode.h"
#include "SwarmManager.h"
#include "SwarmTerrain.h"
#include "SwarmEnvironment.h"
#include "SwarmCameraPawn.h"
#include "SwarmHUD.h"
#include "EngineUtils.h"
#include "Engine/World.h"
#include "Components/InputComponent.h"
#include "Framework/Application/SlateApplication.h"
#include "UnrealClient.h"
#include "Misc/CommandLine.h"
#include "Misc/Paths.h"

ASwarmGameMode::ASwarmGameMode()
{
	DefaultPawnClass = ASwarmCameraPawn::StaticClass();
	PlayerControllerClass = ASwarmPlayerController::StaticClass();
	HUDClass = ASwarmHUD::StaticClass();
}

void ASwarmGameMode::StartPlay()
{
	UWorld* W = GetWorld();
	FActorSpawnParameters P; P.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
	W->SpawnActor<ASwarmEnvironment>(ASwarmEnvironment::StaticClass(), FTransform::Identity, P);
	ASwarmTerrain* T = W->SpawnActor<ASwarmTerrain>(ASwarmTerrain::StaticClass(), FTransform::Identity, P);
	ASwarmManager* M = W->SpawnActor<ASwarmManager>(ASwarmManager::StaticClass(), FTransform::Identity, P);
	M->SetTerrain(T);
	M->InitWorld();
	Super::StartPlay();
}

// ============================================================================

ASwarmPlayerController::ASwarmPlayerController()
{
	bShowMouseCursor = true;
	bEnableClickEvents = false;
	DefaultMouseCursor = EMouseCursor::Crosshairs;
}

ASwarmCameraPawn* ASwarmPlayerController::GetCam() const { return Cast<ASwarmCameraPawn>(GetPawn()); }

void ASwarmPlayerController::BeginPlay()
{
	Super::BeginPlay();
	FInputModeGameAndUI Mode;
	Mode.SetHideCursorDuringCapture(false);
	Mode.SetLockMouseToViewportBehavior(EMouseLockMode::DoNotLock);
	SetInputMode(Mode);
	Bind();
	bAutoShot = FParse::Param(FCommandLine::Get(), TEXT("autoshot"));
	if (FParse::Param(FCommandLine::Get(), TEXT("high"))) Quality = 0;
	Quality = (Quality + 2) % 3; CycleQuality(); // 应用默认档位
	Toast.Reset();
}

void ASwarmPlayerController::TickAutoShot(float Dt)
{
	if (!Manager) return;
	AutoT += Dt;
	struct FStep { double T; int32 Action; int32 Arg; const TCHAR* Name; };
	// Action: 0=时间倍率 1=切视角 2=截图 3=事件 4=帮助开关 5=退出 6=选簇首
	static const FStep Steps[] = {
		{ 2, 0, 4, nullptr }, { 3, 1, 8, nullptr },
		{ 30, 3, 0, nullptr }, { 34, 3, 1, nullptr },
		{ 44, 0, 2, nullptr }, { 45, 6, 1, nullptr },
		{ 46, 1, 1, nullptr }, { 54, 2, 0, TEXT("01_orbit") },
		{ 56, 1, 6, nullptr }, { 63, 2, 0, TEXT("02_topdown") },
		{ 65, 1, 3, nullptr }, { 72, 2, 0, TEXT("03_chase") },
		{ 74, 1, 4, nullptr }, { 80, 2, 0, TEXT("04_pod") },
		{ 82, 1, 5, nullptr }, { 90, 2, 0, TEXT("05_groupside") },
		{ 92, 1, 7, nullptr }, { 99, 2, 0, TEXT("06_ground") },
		{ 101, 1, 2, nullptr }, { 108, 2, 0, TEXT("07_free") },
		{ 110, 1, 8, nullptr }, { 118, 2, 0, TEXT("08_cinematic") },
		{ 120, 0, 8, nullptr }, { 160, 0, 2, nullptr }, { 161, 1, 1, nullptr }, { 169, 2, 0, TEXT("09_orbit_late") },
		{ 171, 4, 0, nullptr }, { 173, 2, 0, TEXT("10_help") }, { 175, 4, 0, nullptr },
		{ 180, 5, 0, nullptr } };
	while (AutoStep < (int32)UE_ARRAY_COUNT(Steps) && AutoT >= Steps[AutoStep].T)
	{
		const FStep& St = Steps[AutoStep++];
		switch (St.Action)
		{
		case 0: Manager->SetTimeScale((float)St.Arg / 4.f); break; // 步骤表按旧仿真倍率给出，换算为实验室倍率
		case 1: Cam(St.Arg); break;
		case 2:
		{
			const FString F = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("Shots") / FString(St.Name) + TEXT(".png"));
			FScreenshotRequest::RequestScreenshot(F, true, false);
			UE_LOG(LogTemp, Log, TEXT("AutoShot: %s"), *F);
			break;
		}
		case 3: Manager->InjectEvent(St.Arg == 0 ? ASwarmManager::EInject::Storm : ASwarmManager::EInject::Interference); break;
		case 4: bShowHelp = !bShowHelp; break;
		case 5: if (FParse::Param(FCommandLine::Get(), TEXT("autoshotquit"))) ConsoleCommand(TEXT("quit")); break;
		case 6:
		{
			for (int32 g = 0; g < Manager->Groups.Num(); ++g) if (Manager->Groups[g].Head >= 0) { Manager->SelectUav(Manager->Groups[g].Head); break; }
			for (const FUavSim& U : Manager->Uavs) if (U.Role == EUavRole::Survey && U.State == EUavState::Tasking) { Manager->SelectUav(U.Id); break; }
			break;
		}
		default: break;
		}
	}
}

void ASwarmPlayerController::Bind()
{
	if (!Manager) for (TActorIterator<ASwarmManager> It(GetWorld()); It; ++It) { Manager = *It; break; }
	if (!Env) for (TActorIterator<ASwarmEnvironment> It(GetWorld()); It; ++It) { Env = *It; break; }
	if (ASwarmCameraPawn* C = GetCam()) C->SetManager(Manager);
}

void ASwarmPlayerController::SetupInputComponent()
{
	Super::SetupInputComponent();
	UInputComponent* I = InputComponent;
	I->BindKey(EKeys::One, IE_Pressed, this, &ASwarmPlayerController::Cam1);
	I->BindKey(EKeys::Two, IE_Pressed, this, &ASwarmPlayerController::Cam2);
	I->BindKey(EKeys::Three, IE_Pressed, this, &ASwarmPlayerController::Cam3);
	I->BindKey(EKeys::Four, IE_Pressed, this, &ASwarmPlayerController::Cam4);
	I->BindKey(EKeys::Five, IE_Pressed, this, &ASwarmPlayerController::Cam5);
	I->BindKey(EKeys::Six, IE_Pressed, this, &ASwarmPlayerController::Cam6);
	I->BindKey(EKeys::Seven, IE_Pressed, this, &ASwarmPlayerController::Cam7);
	I->BindKey(EKeys::Eight, IE_Pressed, this, &ASwarmPlayerController::Cam8);
	I->BindKey(EKeys::Tab, IE_Pressed, this, &ASwarmPlayerController::NextUav);
	I->BindKey(EKeys::Right, IE_Pressed, this, &ASwarmPlayerController::NextUav);
	I->BindKey(EKeys::Left, IE_Pressed, this, &ASwarmPlayerController::PrevUav);
	I->BindKey(EKeys::G, IE_Pressed, this, &ASwarmPlayerController::NextGroup);
	I->BindKey(EKeys::SpaceBar, IE_Pressed, this, &ASwarmPlayerController::TogglePause);
	I->BindKey(EKeys::Equals, IE_Pressed, this, &ASwarmPlayerController::Faster);
	I->BindKey(EKeys::Add, IE_Pressed, this, &ASwarmPlayerController::Faster);
	I->BindKey(EKeys::Up, IE_Pressed, this, &ASwarmPlayerController::Faster);
	I->BindKey(EKeys::Hyphen, IE_Pressed, this, &ASwarmPlayerController::Slower);
	I->BindKey(EKeys::Subtract, IE_Pressed, this, &ASwarmPlayerController::Slower);
	I->BindKey(EKeys::Down, IE_Pressed, this, &ASwarmPlayerController::Slower);
	I->BindKey(EKeys::L, IE_Pressed, this, &ASwarmPlayerController::ToggleLinks);
	I->BindKey(EKeys::T, IE_Pressed, this, &ASwarmPlayerController::ToggleTrails);
	I->BindKey(EKeys::K, IE_Pressed, this, &ASwarmPlayerController::ToggleLabels);
	I->BindKey(EKeys::F, IE_Pressed, this, &ASwarmPlayerController::ToggleFoot);
	I->BindKey(EKeys::U, IE_Pressed, this, &ASwarmPlayerController::ToggleOmni);
	I->BindKey(EKeys::J, IE_Pressed, this, &ASwarmPlayerController::TogglePackets);
	I->BindKey(EKeys::H, IE_Pressed, this, &ASwarmPlayerController::ToggleHelp);
	I->BindKey(EKeys::F1, IE_Pressed, this, &ASwarmPlayerController::ToggleHud);
	I->BindKey(EKeys::P, IE_Pressed, this, &ASwarmPlayerController::TogglePip);
	I->BindKey(EKeys::Y, IE_Pressed, this, &ASwarmPlayerController::CycleTod);
	I->BindKey(EKeys::Z, IE_Pressed, this, &ASwarmPlayerController::EvStorm);
	I->BindKey(EKeys::X, IE_Pressed, this, &ASwarmPlayerController::EvIntf);
	I->BindKey(EKeys::C, IE_Pressed, this, &ASwarmPlayerController::EvFault);
	I->BindKey(EKeys::V, IE_Pressed, this, &ASwarmPlayerController::EvComm);
	I->BindKey(EKeys::B, IE_Pressed, this, &ASwarmPlayerController::EvSite);
	I->BindKey(EKeys::N, IE_Pressed, this, &ASwarmPlayerController::EvRandom);
	I->BindKey(EKeys::I, IE_Pressed, this, &ASwarmPlayerController::CycleQuality);
	I->BindKey(EKeys::R, IE_Pressed, this, &ASwarmPlayerController::ResetSim);
	I->BindKey(EKeys::LeftMouseButton, IE_Pressed, this, &ASwarmPlayerController::Click);
	I->BindKey(EKeys::MouseScrollUp, IE_Pressed, this, &ASwarmPlayerController::WheelUp);
	I->BindKey(EKeys::MouseScrollDown, IE_Pressed, this, &ASwarmPlayerController::WheelDown);
	I->BindKey(EKeys::Escape, IE_Pressed, this, &ASwarmPlayerController::Quit);
	I->BindKey(EKeys::M, IE_Pressed, this, &ASwarmPlayerController::TogglePilot);
	I->BindKey(EKeys::Zero, IE_Pressed, this, &ASwarmPlayerController::ToggleForces);
	I->BindKey(EKeys::O, IE_Pressed, this, &ASwarmPlayerController::ToggleSetupKey);
	I->BindKey(EKeys::Enter, IE_Pressed, this, &ASwarmPlayerController::EnterKey);
	I->BindKey(EKeys::BackSpace, IE_Pressed, this, &ASwarmPlayerController::ReleaseApi);
}

void ASwarmPlayerController::PlayerTick(float Dt)
{
	Super::PlayerTick(Dt);
	RealTime += Dt;
	if (!Manager || !Env || (GetCam() && !GetCam()->GetPipTarget())) Bind();
	ASwarmCameraPawn* C = GetCam();
	if (!C) return;
	if (!Manager) return;
	if (bAutoShot) TickAutoShot(Dt);
	C->bPip = InfoPanel == 1;
	if (Manager->PendingCamMode >= 1 && Manager->PendingCamMode <= 8) { Cam(Manager->PendingCamMode); Manager->PendingCamMode = -1; }

	// 启动时弹出实验设置；外部 API 一旦开始调用则自动收起，避免遮挡
	if (bSetupPending)
	{
		bSetupPending = false;
		if (!bAutoShot) { if (FParse::Param(FCommandLine::Get(), TEXT("nocover"))) OpenSetup(); else OpenCover(); }
	}
	static int32 LastApiCalls = 0;
	if (bCoverOpen && Manager->ApiCalls != LastApiCalls) CloseCover(false);
	if (bSetupOpen && bSetupFirst && Manager->ApiCalls != LastApiCalls) CloseSetup(false);
	LastApiCalls = Manager->ApiCalls;

	if (IsInputKeyDown(EKeys::RightMouseButton) || IsInputKeyDown(EKeys::MiddleMouseButton))
	{
		float Dx = 0, Dy = 0;
		GetInputMouseDelta(Dx, Dy);
		if (Dx != 0 || Dy != 0) C->Look(Dx * 2.2f, Dy * 2.2f);
	}
	// 键盘驾驶：机体坐标系 W/S 前后、A/D 左右、E/Q 升降、←/→ 偏航（Shift 加速）
	const int32 Pi = PilotIndex();
	if (Pi >= 0)
	{
		FUavSim& U = Manager->Uavs[Pi];
		FVector In = FVector::ZeroVector;
		if (IsInputKeyDown(EKeys::W)) In.X += 1;
		if (IsInputKeyDown(EKeys::S)) In.X -= 1;
		if (IsInputKeyDown(EKeys::D)) In.Y += 1;
		if (IsInputKeyDown(EKeys::A)) In.Y -= 1;
		if (IsInputKeyDown(EKeys::E)) In.Z += 1;
		if (IsInputKeyDown(EKeys::Q)) In.Z -= 1;
		const double Boost = IsInputKeyDown(EKeys::LeftShift) ? 1.0 : 0.6;
		In.X *= Boost; In.Y *= Boost;
		U.ManualIn = In;
		U.ManualYaw = (IsInputKeyDown(EKeys::Right) ? 1.0 : 0.0) - (IsInputKeyDown(EKeys::Left) ? 1.0 : 0.0);
		return; // 驾驶时键盘不再移动自由相机
	}

	FVector Mv = FVector::ZeroVector;
	if (IsInputKeyDown(EKeys::W)) Mv.X += 1;
	if (IsInputKeyDown(EKeys::S)) Mv.X -= 1;
	if (IsInputKeyDown(EKeys::D)) Mv.Y += 1;
	if (IsInputKeyDown(EKeys::A)) Mv.Y -= 1;
	if (IsInputKeyDown(EKeys::E)) Mv.Z += 1;
	if (IsInputKeyDown(EKeys::Q)) Mv.Z -= 1;
	if (IsInputKeyDown(EKeys::LeftShift)) Mv *= 3;
	C->Move(Mv, Dt);
}

void ASwarmPlayerController::Say(const FString& S) { Toast = S; ToastTime = RealTime; }

void ASwarmPlayerController::Cam(int32 M)
{
	if (ASwarmCameraPawn* C = GetCam())
	{
		C->SetMode((ECamMode)FMath::Clamp(M - 1, 0, (int32)ECamMode::Count - 1));
		Say(FString::Printf(TEXT("视角：%s"), SwarmText::CamName(C->GetMode())));
	}
}
void ASwarmPlayerController::Cam1() { Cam(1); }
void ASwarmPlayerController::Cam2() { Cam(2); }
void ASwarmPlayerController::Cam3() { Cam(3); }
void ASwarmPlayerController::Cam4() { Cam(4); }
void ASwarmPlayerController::Cam5() { Cam(5); }
void ASwarmPlayerController::Cam6() { Cam(6); }
void ASwarmPlayerController::Cam7() { Cam(7); }
void ASwarmPlayerController::Cam8() { Cam(8); }

void ASwarmPlayerController::NextUav() { if (Manager && PilotIndex() < 0) { Manager->SelectNext(1); Say(FString::Printf(TEXT("选中 %s"), *Manager->UavName(Manager->Selected))); } }
void ASwarmPlayerController::PrevUav() { if (Manager && PilotIndex() < 0) { Manager->SelectNext(-1); Say(FString::Printf(TEXT("选中 %s"), *Manager->UavName(Manager->Selected))); } }
void ASwarmPlayerController::NextGroup() { if (Manager) { Manager->SelectGroupNext(); Say(FString::Printf(TEXT("关注 %s"), *Manager->Groups[Manager->SelectedGroup].Name)); } }
void ASwarmPlayerController::TogglePause() { if (bCoverOpen) { CloseCover(true); return; } if (Manager) { Manager->bPaused = !Manager->bPaused; Say(Manager->bPaused ? TEXT("仿真暂停") : TEXT("仿真继续")); } }
void ASwarmPlayerController::Faster() { if (Manager) { Manager->SetTimeScale(Manager->TimeScale * 2); Say(FString::Printf(TEXT("时间倍率 ×%g"), Manager->TimeScale)); } }
void ASwarmPlayerController::Slower() { if (Manager) { Manager->SetTimeScale(Manager->TimeScale * 0.5f); Say(FString::Printf(TEXT("时间倍率 ×%g"), Manager->TimeScale)); } }
void ASwarmPlayerController::ToggleLinks() { if (Manager) { Manager->bShowLinks = !Manager->bShowLinks; Say(Manager->bShowLinks ? TEXT("显示通信拓扑") : TEXT("隐藏通信拓扑")); } }
void ASwarmPlayerController::ToggleTrails() { if (Manager) { Manager->bShowTrails = !Manager->bShowTrails; Say(Manager->bShowTrails ? TEXT("显示航迹") : TEXT("隐藏航迹")); } }
void ASwarmPlayerController::ToggleLabels() { if (Manager) { Manager->bShowLabels = !Manager->bShowLabels; Say(Manager->bShowLabels ? TEXT("显示标签") : TEXT("隐藏标签")); } }
void ASwarmPlayerController::ToggleFoot() { if (Manager) { Manager->bShowFootprints = !Manager->bShowFootprints; Say(Manager->bShowFootprints ? TEXT("显示传感器视锥") : TEXT("隐藏传感器视锥")); } }
void ASwarmPlayerController::ToggleOmni() { if (Manager) { Manager->bOmniscient = !Manager->bOmniscient; Say(Manager->bOmniscient ? TEXT("全局真值：显示尚未发现的任务点") : TEXT("集群视角：仅显示已知信息")); } }
void ASwarmPlayerController::TogglePackets() { if (Manager) { Manager->bShowPackets = !Manager->bShowPackets; } }
void ASwarmPlayerController::ToggleHelp() { bShowHelp = !bShowHelp; }
void ASwarmPlayerController::ToggleHud() { bShowHud = !bShowHud; }
void ASwarmPlayerController::TogglePip()
{
	InfoPanel = (InfoPanel + 1) % 2;
	Say(InfoPanel == 1 ? TEXT("画中画：机载相机") : TEXT("画中画：关闭"));
}
void ASwarmPlayerController::ToggleForces() { if (Manager) { Manager->bShowForces = !Manager->bShowForces; Say(Manager->bShowForces ? TEXT("显示受力矢量（推力 / 风 / 阻力 / 下洗）") : TEXT("隐藏受力矢量")); } }
void ASwarmPlayerController::ToggleClouds() { if (Env) { Env->ToggleClouds(); Say(TEXT("切换体积云")); } }
void ASwarmPlayerController::CycleTod() { if (Env) { Env->CycleTimeOfDay(); Say(FString::Printf(TEXT("照明：%s"), *Env->TimeOfDayName())); } }
void ASwarmPlayerController::EvStorm() { if (Manager) Manager->InjectEvent(ASwarmManager::EInject::Storm); }
void ASwarmPlayerController::EvIntf() { if (Manager) Manager->InjectEvent(ASwarmManager::EInject::Interference); }
void ASwarmPlayerController::EvFault() { if (Manager) Manager->InjectEvent(ASwarmManager::EInject::ActuatorFault); }
void ASwarmPlayerController::EvComm() { if (Manager) Manager->InjectEvent(ASwarmManager::EInject::CommFault); }
void ASwarmPlayerController::EvSite() { if (Manager) Manager->InjectEvent(ASwarmManager::EInject::NewSite); }
void ASwarmPlayerController::EvRandom()
{
	if (Manager) Manager->InjectEvent(IsInputKeyDown(EKeys::LeftShift) || IsInputKeyDown(EKeys::RightShift)
		? ASwarmManager::EInject::CompoundFault : ASwarmManager::EInject::Random);
}
void ASwarmPlayerController::ResetSim() { if (Manager) { Manager->ResetScenario(); Say(TEXT("场景重置")); } }
void ASwarmPlayerController::CycleQuality()
{
	Quality = (Quality + 1) % 3;
	static const TCHAR* Names[] = { TEXT("高画质（原生分辨率）"), TEXT("均衡（75% + TSR 超分）"), TEXT("流畅（55% + 简化阴影）") };
	static const TCHAR* Sp[] = { TEXT("100"), TEXT("75"), TEXT("55") };
	static const TCHAR* Sg[] = { TEXT("3"), TEXT("2"), TEXT("1") };
	ConsoleCommand(FString::Printf(TEXT("r.ScreenPercentage %s"), Sp[Quality]));
	ConsoleCommand(FString::Printf(TEXT("sg.ShadowQuality %s"), Sg[Quality]));
	ConsoleCommand(FString::Printf(TEXT("sg.GlobalIlluminationQuality %s"), Sg[Quality]));
	ConsoleCommand(FString::Printf(TEXT("sg.ReflectionQuality %s"), Sg[Quality]));
	ConsoleCommand(FString::Printf(TEXT("sg.EffectsQuality %s"), Sg[Quality]));
	Say(FString::Printf(TEXT("画质：%s"), Names[Quality]));
}

void ASwarmPlayerController::WheelUp() { if (ASwarmCameraPawn* C = GetCam()) C->Zoom(1); }
void ASwarmPlayerController::WheelDown() { if (ASwarmCameraPawn* C = GetCam()) C->Zoom(-1); }
void ASwarmPlayerController::Quit()
{
	if (bCoverOpen) { CloseCover(false); return; }
	if (bSetupOpen) { CloseSetup(false); return; }
	if (bShowHelp) { bShowHelp = false; return; }
	ConsoleCommand(TEXT("quit"));
}

int32 ASwarmPlayerController::PilotIndex() const { return Manager ? Manager->PilotedUav() : -1; }

void ASwarmPlayerController::OpenCover()
{
	if (!Manager || bCoverOpen) return;
	bCoverOpen = true;
	CoverT0 = RealTime;
}

void ASwarmPlayerController::CloseCover(bool bToSetup)
{
	if (!bCoverOpen) return;
	bCoverOpen = false;
	if (bToSetup) OpenSetup(); else bSetupFirst = false;
}

void ASwarmPlayerController::OpenSetup()
{
	if (!Manager || bSetupOpen) return;
	SetupN = Manager->FleetSize;
	bSetupOpen = true;
}

void ASwarmPlayerController::CloseSetup(bool bApply)
{
	if (!bSetupOpen) return;
	bSetupOpen = false;
	bSetupFirst = false;
	if (bApply && Manager)
	{
		Manager->SetFleetSize(SetupN, true);
		Manager->bPaused = false;
		Say(FString::Printf(TEXT("实验开始：%d 架四旋翼"), Manager->FleetSize));
	}
}

void ASwarmPlayerController::ToggleSetupKey() { if (bCoverOpen) { CloseCover(true); return; } if (bSetupOpen) CloseSetup(false); else OpenSetup(); }
void ASwarmPlayerController::EnterKey() { if (bCoverOpen) CloseCover(true); else if (bSetupOpen) CloseSetup(true); }

void ASwarmPlayerController::HandleButton(int32 Action)
{
	if (Action >= SwarmButton::Preset) { SetupN = FMath::Clamp(Action - SwarmButton::Preset, ASwarmManager::MinFleet, ASwarmManager::MaxFleet); return; }
	switch (Action)
	{
	case SwarmButton::OpenSetup: ToggleSetupKey(); break;
	case SwarmButton::Minus: SetupN = FMath::Max(ASwarmManager::MinFleet, SetupN - 1); break;
	case SwarmButton::Plus: SetupN = FMath::Min(ASwarmManager::MaxFleet, SetupN + 1); break;
	case SwarmButton::Start: CloseSetup(true); break;
	case SwarmButton::Cancel: CloseSetup(false); break;
	case SwarmButton::CoverStart: CloseCover(true); break;
	case SwarmButton::CoverSkip: CloseCover(false); break;
	case SwarmButton::Pilot: TogglePilot(); break;
	case SwarmButton::Release: ReleaseApi(); break;
	default: break;
	}
}

void ASwarmPlayerController::TogglePilot()
{
	if (!Manager || bSetupOpen) return;
	const int32 Pi = PilotIndex();
	if (Pi >= 0)
	{
		Manager->SetControl(Pi, EControl::Auto);
		Say(FString::Printf(TEXT("%s 交还集群自主控制"), *Manager->UavName(Pi)));
		return;
	}
	const int32 Id = Manager->Selected;
	if (!Manager->Uavs.IsValidIndex(Id)) return;
	if (!Manager->SetControl(Id, EControl::Manual)) { Say(TEXT("该无人机已应急降落，无法接管")); return; }
	if (ASwarmCameraPawn* C = GetCam()) if (C->GetMode() != ECamMode::Chase && C->GetMode() != ECamMode::Pod) Cam(3);
	Say(FString::Printf(TEXT("手动驾驶 %s  ·  W/S 前后  A/D 左右  E/Q 升降  ←/→ 偏航  M 交还"), *Manager->UavName(Id)));
}

void ASwarmPlayerController::ReleaseApi()
{
	if (!Manager || !Manager->Uavs.IsValidIndex(Manager->Selected)) return;
	const FUavSim& U = Manager->Uavs[Manager->Selected];
	if (U.Control == EControl::Auto) return;
	Manager->SetControl(U.Id, EControl::Auto);
	Say(FString::Printf(TEXT("%s 交还集群自主控制"), *U.Name));
}

void ASwarmPlayerController::Click()
{
	if (!Manager) return;
	float X, Y;
	if (!GetMousePosition(X, Y)) return;
	if (ASwarmHUD* Hud = Cast<ASwarmHUD>(GetHUD()))
	{
		const int32 A = Hud->HitButton(FVector2D(X, Y));
		if (A != SwarmButton::None) { HandleButton(A); return; }
	}
	if (bCoverOpen) { CloseCover(true); return; } // 封面上点击任意位置即进入实验设置
	if (bSetupOpen) return;
	const int32 I = Manager->PickUavAtScreen(FVector2D(X, Y), this);
	if (I >= 0)
	{
		const bool bAgain = I == Manager->Selected;
		Manager->SelectUav(I);
		Say(FString::Printf(TEXT("选中 %s"), *Manager->UavName(I)));
		if (bAgain) Cam(3);
	}
}
