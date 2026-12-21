#pragma once

#include "CoreMinimal.h"
#include "GameFramework/HUD.h"
#include "Fonts/SlateFontInfo.h"
#include "SwarmHUD.generated.h"

class ASwarmManager;
class ASwarmCameraPawn;
class ASwarmPlayerController;

/** 界面按钮动作编号（HUD 绘制时登记区域，PlayerController 点击时命中测试） */
namespace SwarmButton
{
	enum : int32 { None = 0, OpenSetup, Minus, Plus, Start, Cancel, Pilot, Release, CoverStart, CoverSkip, Preset = 100 };
}

UCLASS()
class SWARMSIM_API ASwarmHUD : public AHUD
{
	GENERATED_BODY()
public:
	virtual void DrawHUD() override;
	int32 HitButton(const FVector2D& P) const;

private:
	float S = 1.f; // 分辨率缩放（基准 1080p）
	ASwarmManager* M = nullptr;
	ASwarmCameraPawn* Cam = nullptr;
	ASwarmPlayerController* PC = nullptr;

	FSlateFontInfo Font(float Size, bool bBold = false) const;
	FVector2D Measure(const FString& T, float Size, bool bBold = false) const;
	void Text(const FString& T, float X, float Y, float Size, const FLinearColor& C, bool bBold = false, int32 Align = 0, bool bShadow = true);
	void Rect(float X, float Y, float W, float H, const FLinearColor& C);
	void Frame(float X, float Y, float W, float H, const FLinearColor& C, float Th = 1.f);
	void Panel(float X, float Y, float W, float H, const FString& Title);
	void Bar(float X, float Y, float W, float H, float V, const FLinearColor& C);
	void Tri(const FVector2D& A, const FVector2D& B, const FVector2D& C, const FLinearColor& Col);
	void Ln(float X1, float Y1, float X2, float Y2, const FLinearColor& C, float Th = 1.f);

	void DrawTopBar();
	void DrawIncidentStatus();
	void DrawScenarioForecast();
	void DrawSwarmPanel(float X, float Y, float W);
	void DrawCohesionPanel(float X, float Y, float W);
	void DrawEventLog(float X, float Y, float W, float H);
	void DrawMinimap(float X, float Y, float W, float H);
	void DrawSelected(float X, float Y, float W);
	void DrawPip(float X, float Y, float W);
	void DrawWorldLabels();
	void DrawCameraBar();
	void DrawPodOverlay();
	void DrawHelp();
	void DrawToasts();
	void DrawSummary();
	void DrawSetup();
	void DrawCover();
	void DrawPilotBar();
	void DrawFleetWidget();
	bool Button(float X, float Y, float W, float H, const FString& Label, int32 Action, bool bPrimary = false, float Size = 12.f);

	struct FBtn { FBox2D Box; int32 Action; };
	TArray<FBtn> Buttons;
	FVector2D Mouse = FVector2D(-1, -1);
};
