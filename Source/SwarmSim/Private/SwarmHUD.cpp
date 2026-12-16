#include "SwarmHUD.h"
#include "SwarmManager.h"
#include "SwarmCameraPawn.h"
#include "SwarmGameMode.h"
#include "SwarmEnvironment.h"
#include "SwarmTerrain.h"
#include "Engine/Canvas.h"
#include "CanvasItem.h"
#include "Engine/TextureRenderTarget2D.h"
#include "TextureResource.h"
#include "Styling/CoreStyle.h"
#include "Framework/Application/SlateApplication.h"
#include "Fonts/FontMeasure.h"
#include "Rendering/SlateRenderer.h"
#include "Engine/Font.h"
#include "Misc/Paths.h"

namespace
{
	// 浅色"论文插图"配色：白底、深灰文字、matplotlib 风格曲线色
	const FLinearColor Ink(0.11f, 0.13f, 0.16f);
	const FLinearColor Accent(0.12f, 0.42f, 0.75f);
	const FLinearColor Dim(0.4f, 0.43f, 0.48f);
	const FLinearColor PanelBg(0.975f, 0.975f, 0.97f, 0.9f);
	const FLinearColor Rule(0, 0, 0, 0.12f);
	const FLinearColor TruthC(0.12f, 0.47f, 0.71f);
	const FLinearColor EstC(0.92f, 0.45f, 0.05f);
	const FLinearColor CoopC(0.17f, 0.6f, 0.17f);

	FString Clock(double T)
	{
		const int32 S = FMath::Max(0, (int32)T);
		return FString::Printf(TEXT("%02d:%02d"), S / 60, S % 60);
	}
	FLinearColor KindColor(ESwarmEventKind K)
	{
		switch (K)
		{
		case ESwarmEventKind::Hazard: return FLinearColor(0.8f, 0.25f, 0.2f);
		case ESwarmEventKind::Fault: return FLinearColor(0.82f, 0.48f, 0.f);
		case ESwarmEventKind::Task: return FLinearColor(0.12f, 0.47f, 0.71f);
		case ESwarmEventKind::Org: return FLinearColor(0.4f, 0.3f, 0.7f);
		case ESwarmEventKind::Game: return FLinearColor(0.17f, 0.6f, 0.17f);
		case ESwarmEventKind::Success: return FLinearColor(0.1f, 0.55f, 0.35f);
		default: return FLinearColor(0.45f, 0.47f, 0.5f);
		}
	}
	const TCHAR* KindTag(ESwarmEventKind K)
	{
		switch (K)
		{
		case ESwarmEventKind::Hazard: return TEXT("扰动");
		case ESwarmEventKind::Fault: return TEXT("故障");
		case ESwarmEventKind::Task: return TEXT("任务");
		case ESwarmEventKind::Org: return TEXT("组织");
		case ESwarmEventKind::Game: return TEXT("博弈");
		case ESwarmEventKind::Success: return TEXT("完成");
		default: return TEXT("信息");
		}
	}
	FString Trunc(const FString& S, int32 N) { return S.Len() > N ? S.Left(N - 1) + TEXT("…") : S; }

	double BannerReal = -100;
	double LastEvtSeen = -100;
	FString BannerText;
	ESwarmEventKind BannerKind = ESwarmEventKind::Info;
	double HudRealTime = 0;
}

// ---------------------------------------------------------------------------
// 绘制原语
// ---------------------------------------------------------------------------

// Canvas 文字需要 UFont 对象：运行时构建 Roboto + DroidSansFallback（中文）复合字体
static UFont* GetCjkFont()
{
	static UFont* F = nullptr;
	if (F) return F;
	F = NewObject<UFont>(GetTransientPackage(), TEXT("SwarmCjkFont"));
	F->AddToRoot();
	F->FontCacheType = EFontCacheType::Runtime;
	F->LegacyFontSize = 14;
	const FString Dir = FPaths::EngineContentDir() / TEXT("Slate/Fonts/");
	FTypeface& T = F->CompositeFont.DefaultTypeface;
	T.AppendFont(TEXT("Regular"), Dir + TEXT("Roboto-Regular.ttf"), EFontHinting::Default, EFontLoadingPolicy::LazyLoad);
	T.AppendFont(TEXT("Bold"), Dir + TEXT("Roboto-Bold.ttf"), EFontHinting::Default, EFontLoadingPolicy::LazyLoad);
	FTypeface& Fb = F->CompositeFont.FallbackTypeface.Typeface;
	Fb.AppendFont(TEXT("Regular"), Dir + TEXT("DroidSansFallback.ttf"), EFontHinting::Default, EFontLoadingPolicy::LazyLoad);
	Fb.AppendFont(TEXT("Bold"), Dir + TEXT("DroidSansFallback.ttf"), EFontHinting::Default, EFontLoadingPolicy::LazyLoad);
	return F;
}

FSlateFontInfo ASwarmHUD::Font(float Size, bool bBold) const
{
	return FSlateFontInfo(GetCjkFont(), (float)FMath::Max(6, FMath::RoundToInt(Size * S)), bBold ? FName(TEXT("Bold")) : FName(TEXT("Regular")));
}

FVector2D ASwarmHUD::Measure(const FString& T, float Size, bool bBold) const
{
	if (!FSlateApplication::IsInitialized()) return FVector2D(T.Len() * Size * S * 0.9f, Size * S * 1.3f);
	return FSlateApplication::Get().GetRenderer()->GetFontMeasureService()->Measure(T, Font(Size, bBold));
}

void ASwarmHUD::Text(const FString& T, float X, float Y, float Size, const FLinearColor& C, bool bBold, int32 Align, bool bShadow)
{
	FVector2D P(X, Y);
	if (Align != 0)
	{
		const FVector2D Sz = Measure(T, Size, bBold);
		P.X -= Align == 1 ? Sz.X * 0.5f : Sz.X;
	}
	FCanvasTextItem It(P, FText::FromString(T), Font(Size, bBold), C);
	if (bShadow && C.R * 0.3f + C.G * 0.59f + C.B * 0.11f > 0.5f) It.EnableShadow(FLinearColor(0, 0, 0, 0.85f), FVector2D(1, 1));
	Canvas->DrawItem(It);
}

void ASwarmHUD::Rect(float X, float Y, float W, float H, const FLinearColor& C)
{
	FCanvasTileItem T(FVector2D(X, Y), GWhiteTexture, FVector2D(W, H), C);
	T.BlendMode = SE_BLEND_Translucent;
	Canvas->DrawItem(T);
}

void ASwarmHUD::Ln(float X1, float Y1, float X2, float Y2, const FLinearColor& C, float Th)
{
	FCanvasLineItem L(FVector2D(X1, Y1), FVector2D(X2, Y2));
	L.SetColor(C);
	L.LineThickness = Th;
	L.BlendMode = SE_BLEND_Translucent;
	Canvas->DrawItem(L);
}

void ASwarmHUD::Frame(float X, float Y, float W, float H, const FLinearColor& C, float Th)
{
	Ln(X, Y, X + W, Y, C, Th); Ln(X + W, Y, X + W, Y + H, C, Th); Ln(X + W, Y + H, X, Y + H, C, Th); Ln(X, Y + H, X, Y, C, Th);
}

void ASwarmHUD::Panel(float X, float Y, float W, float H, const FString& Title)
{
	// 简洁的学术图表风格：平涂底色 + 细边框 + 标题下分隔线
	Rect(X, Y, W, H, PanelBg);
	Frame(X, Y, W, H, FLinearColor(0, 0, 0, 0.14f), 1.f);
	if (!Title.IsEmpty())
	{
		Text(Title, X + 14 * S, Y + 8 * S, 12.5f, Ink, true);
		Ln(X + 14 * S, Y + 31 * S, X + W - 14 * S, Y + 31 * S, Rule, 1.f);
	}
}

void ASwarmHUD::Bar(float X, float Y, float W, float H, float V, const FLinearColor& C)
{
	Rect(X, Y, W, H, FLinearColor(0, 0, 0, 0.08f));
	Rect(X, Y, W * FMath::Clamp(V, 0.f, 1.f), H, FLinearColor(C.R, C.G, C.B, 0.85f));
}

void ASwarmHUD::Tri(const FVector2D& A, const FVector2D& B, const FVector2D& C, const FLinearColor& Col)
{
	FCanvasTriangleItem T(A, B, C, GWhiteTexture);
	T.SetColor(Col);
	T.BlendMode = SE_BLEND_Translucent;
	Canvas->DrawItem(T);
}

// ---------------------------------------------------------------------------

void ASwarmHUD::DrawHUD()
{
	Super::DrawHUD();
	if (!Canvas) return;
	PC = Cast<ASwarmPlayerController>(GetOwningPlayerController());
	if (!PC) return;
	M = PC->GetManager();
	Cam = PC->GetCam();
	if (!M || !Cam || M->Uavs.Num() == 0) return;
	S = FMath::Min(Canvas->ClipY / 1080.f, Canvas->ClipX / 1920.f); // 非 16:9 窗口按较窄一边缩放，避免面板重叠
	HudRealTime = PC->RealTime;
	Buttons.Reset();
	{
		float Mx, My;
		Mouse = PC->GetMousePosition(Mx, My) ? FVector2D(Mx, My) : FVector2D(-1, -1);
	}

	if (M->LastEventTime > LastEvtSeen)
	{
		LastEvtSeen = M->LastEventTime;
		BannerReal = HudRealTime;
		BannerText = M->LastEventText;
		BannerKind = M->Events.Num() ? M->Events.Last().Kind : ESwarmEventKind::Info;
	}

	if (Cam->IsPodLook()) DrawPodOverlay();
	if (M->bShowLabels) DrawWorldLabels();

	if (PC->bShowHud)
	{
		const float W = Canvas->ClipX, H = Canvas->ClipY;
		DrawTopBar();
		DrawCameraBar();
		DrawIncidentStatus();
		DrawScenarioForecast();
		DrawSwarmPanel(14 * S, 70 * S, 372 * S);
		DrawCohesionPanel(W - 14 * S - 430 * S, 70 * S, 430 * S);
		DrawEventLog(14 * S, H - 14 * S - 200 * S, 740 * S, 200 * S);
		const float Mm = 270 * S;
		DrawMinimap(W - 14 * S - Mm, H - 14 * S - Mm, Mm);
		if (PC->InfoPanel == 1) DrawPip(W - 14 * S - 360 * S, H - 14 * S - Mm - 12 * S - 226 * S, 360 * S);
		else if (PC->InfoPanel == 0) DrawDynamics(W - 14 * S - 360 * S, H - 14 * S - Mm - 12 * S - 228 * S, 360 * S);
		DrawSelected(14 * S, 616 * S, 372 * S);
		DrawFleetWidget();
	}
	DrawPilotBar();
	DrawToasts();
	if (M->bMissionComplete && !PC->bSetupOpen) DrawSummary();
	if (PC->bShowHelp) DrawHelp();
	if (PC->bSetupOpen) { Buttons.Reset(); DrawSetup(); } // 设置面板打开时只响应面板内按钮
}

int32 ASwarmHUD::HitButton(const FVector2D& P) const
{
	for (int32 i = Buttons.Num() - 1; i >= 0; --i) if (Buttons[i].Box.IsInsideOrOn(P)) return Buttons[i].Action;
	return SwarmButton::None;
}

bool ASwarmHUD::Button(float X, float Y, float W, float H, const FString& Label, int32 Action, bool bPrimary, float Size)
{
	const FBox2D Box(FVector2D(X, Y), FVector2D(X + W, Y + H));
	const bool bHover = Box.IsInsideOrOn(Mouse);
	if (bPrimary)
	{
		Rect(X, Y, W, H, bHover ? FLinearColor(Accent.R * 0.8f, Accent.G * 0.8f, Accent.B * 0.8f, 1.f) : FLinearColor(Accent.R, Accent.G, Accent.B, 0.95f));
		Text(Label, X + W * 0.5f, Y + (H - Size * 1.45f * S) * 0.5f, Size, FLinearColor::White, true, 1);
	}
	else
	{
		Rect(X, Y, W, H, bHover ? FLinearColor(0.88f, 0.91f, 0.95f, 0.98f) : FLinearColor(1, 1, 1, 0.92f));
		Frame(X, Y, W, H, bHover ? FLinearColor(Accent.R, Accent.G, Accent.B, 0.8f) : FLinearColor(0, 0, 0, 0.22f));
		Text(Label, X + W * 0.5f, Y + (H - Size * 1.45f * S) * 0.5f, Size, bHover ? Accent : Ink, bHover, 1);
	}
	Buttons.Add({ Box, Action });
	return bHover;
}

namespace
{
	const TCHAR* ControlName(EControl C) { return C == EControl::Api ? TEXT("API 控制") : C == EControl::Manual ? TEXT("手动驾驶") : TEXT("集群自主"); }
	FLinearColor ControlColor(EControl C) { return C == EControl::Api ? FLinearColor(0.75f, 0.2f, 0.55f) : C == EControl::Manual ? FLinearColor(0.85f, 0.4f, 0.f) : FLinearColor(0.4f, 0.43f, 0.48f); }
}

void ASwarmHUD::DrawFleetWidget()
{
	const float W = Canvas->ClipX;
	int32 Ext = 0;
	for (const FUavSim& U : M->Uavs) Ext += U.Control != EControl::Auto;
	const float Bw = 108 * S, Bx = W - 330 * S - Bw;
	Button(Bx, 15 * S, Bw, 28 * S, TEXT("实验设置  O"), SwarmButton::OpenSetup, false, 11.5f);
	const float Tx = Bx - 14 * S;
	Text(FString::Printf(TEXT("机队 %d 架 · %d 个子群%s"), M->Uavs.Num(), M->Groups.Num(), Ext ? *FString::Printf(TEXT(" · 外部控制 %d 架"), Ext) : TEXT("")), Tx, 8 * S, 12.5f, Ink, true, 2);
	const int32 Nc = M->ApiClientCount();
	const bool bRecent = FPlatformTime::Seconds() - M->ApiLastCall < 0.5;
	const FLinearColor Dot = Nc > 0 ? (bRecent ? FLinearColor(0.1f, 0.75f, 0.3f) : CoopC) : FLinearColor(0.6f, 0.6f, 0.6f);
	const FString Api = FString::Printf(TEXT("API  127.0.0.1:%d  ·  %s"), ASwarmManager::ApiPort, Nc > 0 ? *FString::Printf(TEXT("%d 个客户端已连接"), Nc) : TEXT("等待连接"));
	const FVector2D As = Measure(Api, 10.5f);
	Rect(Tx - As.X - 14 * S, 36 * S, 8 * S, 8 * S, Dot);
	Text(Api, Tx, 32 * S, 10.5f, Nc > 0 ? Ink : Dim, false, 2);
}

void ASwarmHUD::DrawSetup()
{
	const float W = Canvas->ClipX, H = Canvas->ClipY;
	Rect(0, 0, W, H, FLinearColor(0.f, 0.f, 0.f, 0.28f));
	const float Pw = 720 * S, Ph = 450 * S, X = (W - Pw) * 0.5f, Y = (H - Ph) * 0.5f;
	Panel(X, Y, Pw, Ph, TEXT("实验设置"));
	float Cy = Y + 44 * S;
	Text(TEXT("设置参与本轮实验的四旋翼数量，系统按规模自动划分子群与角色。"), X + 24 * S, Cy, 11.5f, Dim); Cy += 36 * S;

	// 数量调节
	const int32 N = PC->SetupN;
	const float Cx = X + Pw * 0.5f;
	Button(Cx - 150 * S, Cy + 6 * S, 52 * S, 52 * S, TEXT("−"), SwarmButton::Minus, false, 22);
	Text(FString::Printf(TEXT("%d"), N), Cx - 6 * S, Cy - 2 * S, 44, Ink, true, 1);
	Text(TEXT("架"), Cx + 48 * S, Cy + 30 * S, 13, Dim);
	Button(Cx + 98 * S, Cy + 6 * S, 52 * S, 52 * S, TEXT("+"), SwarmButton::Plus, false, 22);
	Cy += 80 * S;

	// 预设
	static const int32 Presets[] = { 2, 4, 6, 8, 12, 16, 24, 32, 48 };
	const int32 Np = UE_ARRAY_COUNT(Presets);
	const float Pbw = 56 * S, Gap = 8 * S, Px0 = Cx - (Np * Pbw + (Np - 1) * Gap) * 0.5f;
	for (int32 k = 0; k < Np; ++k)
	{
		const float Bx = Px0 + k * (Pbw + Gap);
		Button(Bx, Cy, Pbw, 28 * S, FString::Printf(TEXT("%d"), Presets[k]), SwarmButton::Preset + Presets[k], Presets[k] == N, 12);
	}
	Cy += 46 * S;

	int32 G, Su, De, Re, Sp;
	ASwarmManager::ComputeComposition(N, G, Su, De, Re, Sp);
	Text(FString::Printf(TEXT("子群 %d 个    感知机 %d    执行机 %d    中继机 %d    辅助机 %d"), G, Su, De, Re, Sp), Cx, Cy, 12.5f, Accent, true, 1); Cy += 34 * S;
	Ln(X + 24 * S, Cy, X + Pw - 24 * S, Cy, Rule); Cy += 12 * S;
	const TCHAR* Notes[] = {
		TEXT("键盘驾驶：选中无人机后按 M 接管（WASD 平移 · E/Q 升降 · ←/→ 偏航），再按 M 交还。"),
		TEXT("外部程序：Python 客户端 Tools/swarm_api.py 连接 127.0.0.1:9872，可接管任意无人机。"),
		TEXT("其余个体继续自主协同；外部控制的无人机仍参与通信拓扑与群聚能力估计。") };
	for (const TCHAR* L : Notes) { Text(L, X + 28 * S, Cy, 11, Ink); Cy += 22 * S; }

	const float By = Y + Ph - 56 * S;
	Button(Cx - 170 * S, By, 200 * S, 38 * S, TEXT("开始实验  Enter"), SwarmButton::Start, true, 13);
	Button(Cx + 46 * S, By, 124 * S, 38 * S, PC->bSetupFirst ? TEXT("跳过  Esc") : TEXT("取消  Esc"), SwarmButton::Cancel, false, 12);
}

void ASwarmHUD::DrawPilotBar()
{
	const int32 Pi = M->PilotedUav();
	if (Pi < 0) return;
	const FUavSim& U = M->Uavs[Pi];
	const float W = Canvas->ClipX, H = Canvas->ClipY;
	const float Bw = 620 * S, Bh = 104 * S;
	const float Left = PC->bShowHud ? 768 * S : 14 * S, Right = PC->bShowHud ? W - 298 * S : W - 14 * S;
	const float X = Left + FMath::Max(0.f, (Right - Left - Bw) * 0.5f), Y = H - 44 * S - Bh;
	Rect(X, Y, Bw, Bh, PanelBg);
	Rect(X, Y, 4 * S, Bh, ControlColor(EControl::Manual));
	Frame(X, Y, Bw, Bh, FLinearColor(0, 0, 0, 0.14f));
	const FGroup& G = M->Groups[U.Group];
	Text(FString::Printf(TEXT("手动驾驶  %s"), *U.Name), X + 16 * S, Y + 8 * S, 14, ControlColor(EControl::Manual), true);
	Text(FString::Printf(TEXT("%s机 · %s"), SwarmText::RoleName(U.Role), *G.Name), X + 150 * S, Y + 11 * S, 11, G.Color, true);
	const double Agl = U.Pos.Z - M->GroundZ(U.Pos.X, U.Pos.Y);
	double Yaw = FMath::RadiansToDegrees(U.Heading); if (Yaw < 0) Yaw += 360;
	Text(FString::Printf(TEXT("高度 %.2f m    水平速度 %.2f m/s    升降 %+.2f m/s    航向 %03.0f°    电量 %.0f%%"),
		SwarmLab::Len(Agl), SwarmLab::Speed(U.Speed), SwarmLab::Speed(U.ClimbRate), Yaw, U.Battery * 100), X + 16 * S, Y + 36 * S, 11.5f, Ink);

	FString Hint;
	if (U.State == EUavState::Landed) Hint = FMath::IsNearlyZero(U.Battery - 1.0, 0.001) || FVector::Dist2D(U.Pos, M->BasePosM()) >= 800 ? TEXT("已着陆 —— 按住 E 起飞") : TEXT("已着陆（起降区内充电中） —— 按住 E 起飞");
	else if (U.Role == EUavRole::Delivery && U.Payload > 0)
	{
		int32 Best = -1; double Bd = 1e18;
		for (int32 s = 0; s < M->Sites.Num(); ++s)
		{
			const FSite& St = M->Sites[s];
			if (!St.bActive || St.Done() || St.Delivered + St.Inflight >= St.Demand) continue;
			const double D = FVector::Dist2D(U.Pos, St.Pos);
			if (D < Bd) { Bd = D; Best = s; }
		}
		if (Best >= 0) Hint = FString::Printf(TEXT("最近任务点 #%d  距离 %.1f m —— 飞到其上方并降至 0.5 m 以下即执行（剩余容量 %d）"), Best + 1, SwarmLab::Len(Bd), U.Payload);
		else Hint = TEXT("暂无待执行任务点");
	}
	else if (U.Role == EUavRole::Delivery) Hint = TEXT("任务容量已用完 —— 飞回起降区降落可补充");
	else Hint = TEXT("在场内自由飞行，观察通信拓扑 λ₂ 与群聚能力指标的变化");
	Text(Hint, X + 16 * S, Y + 58 * S, 11, Accent);
	Text(TEXT("W/S 前后  ·  A/D 左右  ·  E/Q 升降  ·  ←/→ 偏航  ·  Shift 加速  ·  M 交还自主"), X + 16 * S, Y + 80 * S, 10.5f, Dim);
}

void ASwarmHUD::DrawTopBar()
{
	const float W = Canvas->ClipX;
	Rect(0, 0, W, 58 * S, FLinearColor(0.985f, 0.985f, 0.98f, 0.93f));
	Rect(0, 58 * S, W, 1.f, Rule);
	Text(TEXT("空中无人集群有限合作演化及群聚能力动态估计  ·  仿真实验平台"), 20 * S, 7 * S, 18, Ink, true);
	Text(FString::Printf(TEXT("国家自然科学基金联合基金项目    实验场景：室内飞行实验室 · 抽象任务点    第 %d 轮    阶段：%s"), M->RunIndex, *M->PhaseText()), 20 * S, 34 * S, 11.5f, Dim);

	const FString Clk = FString::Printf(TEXT("实验时间  %s"), *Clock(SwarmLab::Time(M->SimTime)));
	Text(Clk, W - 20 * S, 6 * S, 20, Accent, true, 2);
	FString Sp = M->bPaused ? TEXT("‖ 暂停") : FString::Printf(TEXT("▶ ×%g"), M->TimeScale);
	FString Tod = PC->GetEnv() ? PC->GetEnv()->TimeOfDayName() : TEXT("");
	Text(FString::Printf(TEXT("%s    %s    视角：%s"), *Sp, *Tod, SwarmText::CamName(Cam->GetMode())), W - 20 * S, 36 * S, 11.5f, M->bPaused ? FLinearColor(0.82f, 0.48f, 0.f) : Dim, false, 2);
}

void ASwarmHUD::DrawIncidentStatus()
{
	const float ScreenW = Canvas->ClipX;
	int32 ActuatorFaults = 0, CommFaults = 0, Forced = 0, Jammed = 0, InterferenceZones = 0;
	FString Aircraft;
	for (const FUavSim& U : M->Uavs)
	{
		if (U.bActuatorFault) ActuatorFaults++;
		if (U.bCommFault) CommFaults++;
		if ((U.bActuatorFault || U.bCommFault) && Aircraft.Len() < 90)
		{
			if (!Aircraft.IsEmpty()) Aircraft += TEXT("  ·  ");
			Aircraft += U.Name;
			Aircraft += U.bActuatorFault && U.bCommFault ? TEXT(" 双重") : U.bActuatorFault ? TEXT(" 执行器") : TEXT(" 通信");
		}
		if (U.State == EUavState::ForcedLanding) Forced++;
		if (U.bInInterference) Jammed++;
	}
	for (const FHazard& H : M->Hazards) if (H.bAlive && H.Type == EHazardType::Interference) InterferenceZones++;
	if (ActuatorFaults == 0 && CommFaults == 0 && Forced == 0 && InterferenceZones == 0) return;

	const float CardW = FMath::Min(326 * S, (ScreenW - 40 * S) * 0.48f), CardH = 49 * S, Gap = 10 * S;
	const int32 CardCount = (ActuatorFaults || CommFaults || Forced ? 1 : 0) + (InterferenceZones ? 1 : 0);
	const float TotalW = CardCount * CardW + (CardCount - 1) * Gap;
	const float X0 = (ScreenW - TotalW) * 0.5f;
	const float Y0 = 101 * S;
	float X = X0;
	if (ActuatorFaults || CommFaults || Forced)
	{
		const FLinearColor Red(0.72f, 0.20f, 0.16f);
		Rect(X, Y0, CardW, CardH, FLinearColor(0.10f, 0.075f, 0.075f, 0.97f));
		Rect(X, Y0, 5 * S, CardH, Red);
		Frame(X, Y0, CardW, CardH, FLinearColor(Red.R, Red.G, Red.B, 0.88f), 1.f);
		const FString Head = FString::Printf(TEXT("故障告警   执行器 %d  ·  通信 %d  · 迫降 %d"), ActuatorFaults, CommFaults, Forced);
		Text(Head, X + 15 * S, Y0 + 7 * S, 11.5f, FLinearColor(1.f, 0.82f, 0.78f), true);
		Text(Aircraft.IsEmpty() ? TEXT("飞行器已进入迫降状态") : Aircraft, X + 15 * S, Y0 + 27 * S, 10.5f, FLinearColor(0.94f, 0.91f, 0.90f));
		X += CardW + Gap;
	}
	if (InterferenceZones)
	{
		const FLinearColor Violet(0.49f, 0.34f, 0.61f);
		Rect(X, Y0, CardW, CardH, FLinearColor(0.085f, 0.07f, 0.10f, 0.97f));
		Rect(X, Y0, 5 * S, CardH, Violet);
		Frame(X, Y0, CardW, CardH, FLinearColor(Violet.R, Violet.G, Violet.B, 0.92f), 1.f);
		Text(FString::Printf(TEXT("通信干扰   区域 %d  ·  影响 %d 架"), InterferenceZones, Jammed), X + 15 * S, Y0 + 7 * S, 11.5f, FLinearColor(0.91f, 0.83f, 0.97f), true);
		int32 LostLinks = 0;
		for (int32 i = 0; i < M->Uavs.Num(); ++i)
		{
			const FUavSim& A = M->Uavs[i];
			for (int32 j = i + 1; j < M->Uavs.Num(); ++j)
			{
				const FUavSim& B = M->Uavs[j];
				if (!A.IsActive() || !B.IsActive() || (!A.bInInterference && !B.bInInterference) || A.Neighbors.Contains(j)) continue;
				const double R = 0.5 * ((A.Role == EUavRole::Relay ? 2600.0 : 1500.0) + (B.Role == EUavRole::Relay ? 2600.0 : 1500.0));
				if (FVector::Dist(A.Pos, B.Pos) < R) LostLinks++;
			}
		}
		Text(FString::Printf(TEXT("通信链路中断 %d 条   ·   紫色区域为干扰范围"), LostLinks), X + 15 * S, Y0 + 27 * S, 10.5f, FLinearColor(0.93f, 0.90f, 0.95f));
	}
}

void ASwarmHUD::DrawScenarioForecast()
{
	if (M->ForecastBranches.Num() < 3) return;
	const float W = Canvas->ClipX, PanelW = 490 * S, PanelH = 126 * S;
	const float X = (W - PanelW) * 0.5f, Y = 158 * S;
	Rect(X, Y, PanelW, PanelH, FLinearColor(0.975f, 0.98f, 0.99f, 0.93f));
	Frame(X, Y, PanelW, PanelH, FLinearColor(0.12f, 0.25f, 0.38f, 0.45f), 1.f);
	Text(TEXT("不完备态势 · 20 s 多分支趋势"), X + 12 * S, Y + 7 * S, 11.5f, Ink, true);
	Text(FString::Printf(TEXT("地面站信息覆盖 %.0f%%  ·  机间认知分歧 %.0f%%"),
		M->InformationCoverage * 100.f, M->InformationDisagreement * 100.f), X + PanelW - 12 * S, Y + 8 * S, 10.f,
		M->InformationCoverage < 0.55f ? FLinearColor(0.78f, 0.34f, 0.08f) : Dim, false, 2);
	Ln(X + 10 * S, Y + 27 * S, X + PanelW - 10 * S, Y + 27 * S, Rule, 1.f);
	const FLinearColor Colors[3] = { FLinearColor(0.12f, 0.47f, 0.71f), FLinearColor(0.17f, 0.60f, 0.34f), FLinearColor(0.78f, 0.28f, 0.20f) };
	for (int32 i = 0; i < 3; ++i)
	{
		const FScenarioForecast& B = M->ForecastBranches[i];
		const float RowY = Y + (35 + i * 28) * S;
		Rect(X + 12 * S, RowY + 3 * S, 5 * S, 13 * S, Colors[i]);
		Text(FString::Printf(TEXT("%s  %.0f%%"), *B.Name, B.Probability * 100.f), X + 24 * S, RowY, 10.5f, Ink, i == 2);
		Bar(X + 190 * S, RowY + 6 * S, 94 * S, 7 * S, B.Probability, Colors[i]);
		Text(FString::Printf(TEXT("SCI %.2f  ·  任务趋势 %.0f%%"), B.PredictedSci, B.PredictedTask * 100.f), X + PanelW - 12 * S, RowY, 10.f, Colors[i], false, 2);
	}
}

void ASwarmHUD::DrawCameraBar()
{
	const float W = Canvas->ClipX;
	const int32 N = (int32)ECamMode::Count;
	const float Cw = 112 * S, Ch = 26 * S, Gap = 6 * S;
	float X = (W - (N * Cw + (N - 1) * Gap)) * 0.5f;
	const float Y = 68 * S;
	for (int32 i = 0; i < N; ++i)
	{
		const bool bOn = (int32)Cam->GetMode() == i;
		Rect(X, Y, Cw, Ch, bOn ? FLinearColor(Accent.R, Accent.G, Accent.B, 0.95f) : FLinearColor(0.975f, 0.975f, 0.97f, 0.85f));
		if (!bOn) Frame(X, Y, Cw, Ch, Rule);
		Text(FString::Printf(TEXT("%d  %s"), i + 1, SwarmText::CamName((ECamMode)i)), X + Cw * 0.5f, Y + 4 * S, 11, bOn ? FLinearColor::White : Dim, bOn, 1);
		X += Cw + Gap;
	}
}

void ASwarmHUD::DrawSwarmPanel(float X, float Y, float W)
{
	const float H = 534 * S;
	Panel(X, Y, W, H, TEXT("有限合作演化（研究内容一、二）"));
	float Cy = Y + 36 * S;
	int32 Act = 0, Ret = 0, Land = 0, Forced = 0;
	for (const FUavSim& U : M->Uavs)
	{
		if (U.State == EUavState::ForcedLanding) Forced++;
		else if (U.State == EUavState::Landed) Land++;
		else if (U.State == EUavState::Returning) Ret++;
		else Act++;
	}
	Text(FString::Printf(TEXT("在线 %d / %d    返回 %d    充电 %d    应急降落 %d"), Act, M->Uavs.Num(), Ret, Land, Forced), X + 14 * S, Cy, 11.5f, Ink);
	Cy += 24 * S;

	for (int32 g = 0; g < M->Groups.Num(); ++g)
	{
		const FGroup& G = M->Groups[g];
		int32 R[4] = { 0, 0, 0, 0 }, Tot = 0;
		for (const FUavSim& U : M->Uavs) if (U.Group == g && U.State != EUavState::ForcedLanding) { R[(int32)U.Role]++; Tot++; }
		const bool bSel = g == M->SelectedGroup;
		Rect(X + 8 * S, Cy, W - 16 * S, 56 * S, bSel ? FLinearColor(0, 0, 0, 0.05f) : FLinearColor(0, 0, 0, 0));
		Rect(X + 8 * S, Cy, 4 * S, 56 * S, G.Color);
		Text(G.Name, X + 20 * S, Cy + 3 * S, 13, G.Color, true);
		Text(FString::Printf(TEXT("簇首 %s"), G.Head >= 0 ? *M->UavName(G.Head) : TEXT("选举中")), X + 72 * S, Cy + 4 * S, 11.5f, Ink);
		Text(FString::Printf(TEXT("%d 架"), Tot), X + W - 16 * S, Cy + 4 * S, 11.5f, Dim, false, 2);
		Text(FString::Printf(TEXT("感知 %d  执行 %d  中继 %d  辅助 %d"), R[0], R[1], R[2], R[3]), X + 20 * S, Cy + 22 * S, 10.5f, Dim);
		Text(TEXT("合作率"), X + 20 * S, Cy + 38 * S, 10, Dim);
		Bar(X + 66 * S, Cy + 42 * S, W - 140 * S, 7 * S, (float)G.CoopRate, CoopC);
		Text(FString::Printf(TEXT("%.0f%%"), G.CoopRate * 100), X + W - 16 * S, Cy + 37 * S, 10.5f, CoopC, false, 2);
		Cy += 62 * S;
	}
	Cy += 4 * S;
	Rect(X + 12 * S, Cy, W - 24 * S, 1, FLinearColor(0, 0, 0, 0.15f));
	Cy += 8 * S;
	Text(TEXT("通信拓扑（松散时变）"), X + 14 * S, Cy, 11.5f, Accent, true); Cy += 20 * S;
	Text(FString::Printf(TEXT("代数连通度 λ₂ = %.3f     最大连通分量 %d 架"), M->Lambda2, M->GiantSize), X + 14 * S, Cy, 11, Ink); Cy += 18 * S;
	Text(FString::Printf(TEXT("地面站可达 %d 架     链路数 %d"), M->BaseLinked, M->Links.Num()), X + 14 * S, Cy, 11, Ink); Cy += 24 * S;

	Text(TEXT("任务执行"), X + 14 * S, Cy, 11.5f, Accent, true); Cy += 20 * S;
	int32 Act2 = 0, Found = 0, Rep = 0, Done = 0;
	for (const FSite& St : M->Sites) { if (!St.bActive) continue; Act2++; Found += St.bAnyKnown; Rep += St.bReported; Done += St.Done(); }
	Text(FString::Printf(TEXT("任务点  发现 %d · 上报 %d · 完成 %d / 共 %d"), Found, Rep, Done, Act2), X + 14 * S, Cy, 11, Ink); Cy += 18 * S;
	Text(FString::Printf(TEXT("任务执行 %d / %d 次"), M->KitsDelivered, M->KitsDemand), X + 14 * S, Cy, 11, Ink);
	Bar(X + 150 * S, Cy + 5 * S, W - 170 * S, 8 * S, M->KitsDemand ? (float)M->KitsDelivered / M->KitsDemand : 0.f, CoopC);
	Cy += 18 * S;
	Text(FString::Printf(TEXT("组间迁移 %d 次 · 簇首轮换 %d 次"), M->Migrations, M->HeadChangesTotal), X + 14 * S, Cy, 11, Ink);
}

void ASwarmHUD::DrawCohesionPanel(float X, float Y, float W)
{
	const float H = 478 * S;
	Panel(X, Y, W, H, TEXT("群聚能力综合指数（SCI 五维动态估计）"));
	// 雷达图
	const FVector2D C(X + 112 * S, Y + 150 * S);
	const float R = 78 * S;
	auto Axis = [&](int32 k, float V) { const float A = -PI / 2 + k * 2 * PI / 5; return C + FVector2D(FMath::Cos(A), FMath::Sin(A)) * R * V; };
	for (int32 ring = 1; ring <= 4; ++ring)
	{
		const float V = ring / 4.f;
		for (int32 k = 0; k < 5; ++k) { const FVector2D A = Axis(k, V), B = Axis((k + 1) % 5, V); Ln(A.X, A.Y, B.X, B.Y, FLinearColor(0, 0, 0, ring == 4 ? 0.3f : 0.1f)); }
	}
	for (int32 k = 0; k < 5; ++k) { const FVector2D A = Axis(k, 1.f); Ln(C.X, C.Y, A.X, A.Y, FLinearColor(0, 0, 0, 0.15f)); }
	// 估计区间（最小/最大）
	for (int32 k = 0; k < 5; ++k)
	{
		const FVector2D A0 = Axis(k, M->EstMin[k]), A1 = Axis(k, M->EstMax[k]);
		Ln(A0.X, A0.Y, A1.X, A1.Y, EstC * FLinearColor(0, 0, 0, 0.6f), 4.f * S);
	}
	for (int32 k = 0; k < 5; ++k)
	{
		const FVector2D A = Axis(k, M->Truth[k]), B = Axis((k + 1) % 5, M->Truth[(k + 1) % 5]);
		Tri(C, A, B, FLinearColor(TruthC.R, TruthC.G, TruthC.B, 0.22f));
		Ln(A.X, A.Y, B.X, B.Y, TruthC, 2.f * S);
		const FVector2D Ea = Axis(k, M->EstMean[k]), Eb = Axis((k + 1) % 5, M->EstMean[(k + 1) % 5]);
		Ln(Ea.X, Ea.Y, Eb.X, Eb.Y, EstC, 1.6f * S);
	}
	static const TCHAR* Short[] = { TEXT("运动"), TEXT("空间"), TEXT("安全"), TEXT("拓扑"), TEXT("任务") };
	for (int32 k = 0; k < 5; ++k) { const FVector2D P = Axis(k, 1.19f); Text(Short[k], P.X, P.Y - 5 * S, 10.f, Dim, false, P.X < C.X - 8 * S ? 2 : (P.X > C.X + 8 * S ? 0 : 1)); }

	// 指标列表
	float Lx = X + 222 * S, Ly = Y + 52 * S;
	Text(TEXT("真值"), Lx + 118 * S, Ly - 16 * S, 9.5f, TruthC, false, 2);
	Text(TEXT("估计"), Lx + 186 * S, Ly - 16 * S, 9.5f, EstC, false, 2);
	for (int32 k = 0; k < 5; ++k)
	{
		Text(SwarmText::MetricName(k), Lx, Ly, 11, Ink);
		Text(FString::Printf(TEXT("%.2f"), M->Truth[k]), Lx + 118 * S, Ly, 11, TruthC, true, 2);
		Text(FString::Printf(TEXT("%.2f"), M->EstMean[k]), Lx + 186 * S, Ly, 11, EstC, true, 2);
		Bar(Lx, Ly + 19 * S, 190 * S, 4 * S, M->Truth[k], TruthC);
		Bar(Lx, Ly + 24 * S, 190 * S, 3 * S, M->EstMean[k], EstC);
		Ly += 38 * S;
	}
	// 综合指标
	float Ty = Y + 248 * S;
	Text(TEXT("综合群聚能力"), X + 14 * S, Ty, 12, Ink, true);
	Text(FString::Printf(TEXT("%.3f"), M->Truth[5]), X + 140 * S, Ty - 5 * S, 20, TruthC, true);
	Text(FString::Printf(TEXT("分布式估计 %.3f  [%.2f, %.2f]   RMSE %.3f"), M->EstMean[5], M->EstMin[5], M->EstMax[5], M->EstRmse), X + 225 * S, Ty + 2 * S, 10, EstC);

	// 时间序列
	const float Gx = X + 40 * S, Gy = Y + 284 * S, Gw = W - 56 * S, Gh = 150 * S;
	Rect(Gx, Gy, Gw, Gh, FLinearColor(0, 0, 0, 0.03f));
	for (int32 k = 0; k <= 4; ++k)
	{
		const float Yy = Gy + Gh * (1 - k / 4.f);
		Ln(Gx, Yy, Gx + Gw, Yy, FLinearColor(0, 0, 0, k == 0 ? 0.35f : 0.08f));
		if (k % 2 == 0) Text(FString::Printf(TEXT("%.1f"), k / 4.f), Gx - 6 * S, Yy - 8 * S, 9, Dim, false, 2);
	}
	const int32 N = M->TruthHist.Num();
	const int32 Span = 300;
	auto Px = [&](int32 i) { return Gx + Gw * (float)(i + (Span - N)) / (Span - 1); };
	auto Py = [&](float V) { return Gy + Gh * (1 - FMath::Clamp(V, 0.f, 1.f)); };
	for (int32 i = 0; i < N; ++i) Ln(Px(i), Py(M->EstMinHist[i][5]), Px(i), Py(M->EstMaxHist[i][5]), FLinearColor(EstC.R, EstC.G, EstC.B, 0.16f), FMath::Max(1.f, Gw / Span));
	for (int32 i = 1; i < N; ++i)
	{
		Ln(Px(i - 1), Py(M->CoopHist[i - 1]), Px(i), Py(M->CoopHist[i]), CoopC * FLinearColor(0, 0, 0, 0.75f), 1.2f * S);
		Ln(Px(i - 1), Py(M->EstHist[i - 1][5]), Px(i), Py(M->EstHist[i][5]), EstC, 1.6f * S);
		Ln(Px(i - 1), Py(M->TruthHist[i - 1][5]), Px(i), Py(M->TruthHist[i][5]), TruthC, 2.f * S);
	}
	// 事件标记
	for (const FSwarmEventLog& E : M->Events)
	{
		if (E.Kind != ESwarmEventKind::Hazard && E.Kind != ESwarmEventKind::Fault) continue;
		const int32 Idx = N - 1 - (int32)(M->SimTime - E.Time);
		if (Idx < 0 || Idx >= N) continue;
		Ln(Px(Idx), Gy, Px(Idx), Gy + Gh, KindColor(E.Kind) * FLinearColor(0, 0, 0, 0.5f), 1.f);
	}
	const float Ly2 = Gy + Gh + 6 * S;
	Rect(Gx, Ly2 + 6 * S, 14 * S, 3 * S, TruthC); Text(TEXT("综合真值"), Gx + 18 * S, Ly2, 9.5f, Dim);
	Rect(Gx + 90 * S, Ly2 + 6 * S, 14 * S, 3 * S, EstC); Text(TEXT("分布式估计(均值/区间)"), Gx + 108 * S, Ly2, 9.5f, Dim);
	Rect(Gx + 250 * S, Ly2 + 6 * S, 14 * S, 3 * S, CoopC); Text(TEXT("合作率"), Gx + 268 * S, Ly2, 9.5f, Dim);
	Text(TEXT("近 50 s"), Gx + Gw, Ly2, 9.5f, Dim, false, 2);
}

void ASwarmHUD::DrawEventLog(float X, float Y, float W, float H)
{
	Panel(X, Y, W, H, TEXT("事件与决策日志"));
	float Cy = Y + 36 * S;
	const int32 Show = 8;
	for (int32 k = M->Events.Num() - 1, n = 0; k >= 0 && n < Show; --k, ++n)
	{
		const FSwarmEventLog& E = M->Events[k];
		const float A = 1.f - n * 0.07f;
		const FLinearColor Kc = KindColor(E.Kind);
		Text(FString::Printf(TEXT("%s"), *Clock(SwarmLab::Time(E.Time))), X + 14 * S, Cy, 10.5f, Dim * FLinearColor(Ink.R, Ink.G, Ink.B, A));
		Rect(X + 62 * S, Cy + 2 * S, 34 * S, 15 * S, FLinearColor(Kc.R, Kc.G, Kc.B, 0.22f));
		Text(KindTag(E.Kind), X + 79 * S, Cy + 1 * S, 9.5f, Kc, true, 1);
		Text(Trunc(E.Text, 52), X + 104 * S, Cy, 11, FLinearColor(Ink.R, Ink.G, Ink.B, A));
		Cy += 19.5f * S;
	}
}

void ASwarmHUD::DrawMinimap(float X, float Y, float Sz)
{
	Panel(X, Y - 24 * S, Sz, Sz + 24 * S, TEXT("空间分布与通信拓扑"));
	Rect(X + 4 * S, Y + 4 * S, Sz - 8 * S, Sz - 8 * S, FLinearColor(0.93f, 0.95f, 0.92f, 1.f));
	const double Range = 6500;
	auto Map = [&](const FVector& Pm) { return FVector2D(X + Sz * 0.5f + (float)(Pm.Y / Range) * Sz * 0.48f, Y + Sz * 0.5f - (float)(Pm.X / Range) * Sz * 0.48f); };
	auto In = [&](const FVector2D& P) { return P.X > X + 4 * S && P.X < X + Sz - 4 * S && P.Y > Y + 4 * S && P.Y < Y + Sz - 4 * S; };
	// 场地网格（5 m）与防护网边界
	const double Nh = ASwarmTerrain::NetHalf;
	for (double T = -Nh; T <= Nh + 1; T += 2500)
	{
		const FVector2D A1 = Map(FVector(T, -Nh, 0)), B1 = Map(FVector(T, Nh, 0));
		const FVector2D A2 = Map(FVector(-Nh, T, 0)), B2 = Map(FVector(Nh, T, 0));
		Ln(A1.X, A1.Y, B1.X, B1.Y, FLinearColor(0, 0, 0, 0.07f)); Ln(A2.X, A2.Y, B2.X, B2.Y, FLinearColor(0, 0, 0, 0.07f));
	}
	{
		const FVector2D C0 = Map(FVector(-Nh, -Nh, 0)), C1 = Map(FVector(Nh, Nh, 0));
		Frame(FMath::Min(C0.X, C1.X), FMath::Min(C0.Y, C1.Y), FMath::Abs(C1.X - C0.X), FMath::Abs(C1.Y - C0.Y), FLinearColor(0, 0, 0, 0.35f), 1.5f);
	}
	auto Circle = [&](const FVector& Cm, double R, const FLinearColor& Col, float Th)
	{
		FVector2D P0;
		for (int32 k = 0; k <= 32; ++k)
		{
			const double A = k * 2 * PI / 32;
			const FVector2D P = Map(Cm + FVector(FMath::Cos(A) * R, FMath::Sin(A) * R, 0));
			if (k && In(P) && In(P0)) Ln(P0.X, P0.Y, P.X, P.Y, Col, Th);
			P0 = P;
		}
	};
	for (const FGroup& G : M->Groups) Circle(G.AreaCenter, 1000, G.Color * FLinearColor(0, 0, 0, 0.5f), 1.f);
	for (const FHazard& Hz : M->Hazards) if (Hz.bAlive) Circle(Hz.Pos, Hz.Radius, Hz.Type == EHazardType::Storm ? FLinearColor(0.35f, 0.45f, 0.65f, 0.9f) : FLinearColor(0.55f, 0.25f, 0.75f, 0.9f), 1.5f * S);
	for (const FSite& St : M->Sites)
	{
		if (!St.bActive || (!St.bAnyKnown && !M->bOmniscient)) continue;
		const FVector2D P = Map(St.Pos);
		const FLinearColor Col = St.Done() ? FLinearColor(0.1f, 0.55f, 0.2f) : St.bReported ? FLinearColor(0.4f, 0.3f, 0.8f) : St.bAnyKnown ? FLinearColor(0.85f, 0.55f, 0.f) : FLinearColor(0.5f, 0.5f, 0.5f);
		Rect(P.X - 3 * S, P.Y - 3 * S, 6 * S, 6 * S, Col);
	}
	for (const FCommLink& L : M->Links)
	{
		const FVector2D A = Map(M->Uavs[L.A].Pos);
		const FVector2D B = L.B >= 0 ? Map(M->Uavs[L.B].Pos) : Map(M->BasePosM());
		Ln(A.X, A.Y, B.X, B.Y, FLinearColor(0.25f, 0.3f, 0.4f, 0.08f + 0.25f * L.Q));
	}
	const FVector2D Bp = Map(M->BasePosM());
	Rect(Bp.X - 5 * S, Bp.Y - 5 * S, 10 * S, 10 * S, Ink);
	for (int32 i = 0; i < M->Uavs.Num(); ++i)
	{
		const FUavSim& U = M->Uavs[i];
		if (U.State == EUavState::Landed) continue;
		const FVector2D P = Map(U.Pos);
		const float R = (U.bHead ? 4.5f : 2.5f) * S;
		const FLinearColor Col = U.State == EUavState::ForcedLanding ? FLinearColor(0.8f, 0.1f, 0.1f) : M->Groups[U.Group].Color;
		Rect(P.X - R, P.Y - R, 2 * R, 2 * R, Col);
		if (i == M->Selected) Frame(P.X - 6 * S, P.Y - 6 * S, 12 * S, 12 * S, Ink, 1.5f);
	}
	// 相机位置与朝向
	const FVector CL = Cam->GetActorLocation() / 100.0;
	const FVector2D Cp = Map(CL);
	const FVector Fw = Cam->GetActorForwardVector();
	const FVector2D Cd = Map(CL + FVector(Fw.X, Fw.Y, 0).GetSafeNormal() * 500);
	if (In(Cp)) { Ln(Cp.X, Cp.Y, Cd.X, Cd.Y, Ink, 1.5f * S); Rect(Cp.X - 2 * S, Cp.Y - 2 * S, 4 * S, 4 * S, Ink); }
	Text(TEXT("N↑"), X + Sz - 10 * S, Y + 6 * S, 10, Dim, false, 2);
}

void ASwarmHUD::DrawSelected(float X, float Y, float W)
{
	if (!M->Uavs.IsValidIndex(M->Selected)) return;
	const FUavSim& U = M->Uavs[M->Selected];
	const FGroup& G = M->Groups[U.Group];
	const float H = 238 * S;
	if (!M->Groups.IsValidIndex(U.Group)) return;
	Panel(X, Y, W, H, FString::Printf(TEXT("选中个体  %s"), *U.Name));
	Text(ControlName(U.Control), X + W - 14 * S, Y + 9 * S, 11, ControlColor(U.Control), true, 2);
	const float By = Y + H - 30 * S;
	if (U.Control == EControl::Manual) Button(X + 14 * S, By, 150 * S, 22 * S, TEXT("交还自主  M"), SwarmButton::Pilot, false, 10.5f);
	else if (U.State != EUavState::ForcedLanding) Button(X + 14 * S, By, 150 * S, 22 * S, TEXT("手动驾驶  M"), SwarmButton::Pilot, true, 10.5f);
	if (U.Control == EControl::Api) Button(X + 174 * S, By, 160 * S, 22 * S, TEXT("交还自主  Backspace"), SwarmButton::Release, false, 10.5f);
	float Cy = Y + 36 * S;
	Text(FString::Printf(TEXT("%s机 · %s%s"), SwarmText::RoleName(U.Role), *G.Name, U.bHead ? TEXT(" · 簇首") : TEXT("")), X + 14 * S, Cy, 12, G.Color, true);
	const FLinearColor Sc = U.Strategy == EStrategy::Cooperate ? FLinearColor(0.f, 0.5f, 0.65f) : FLinearColor(0.85f, 0.45f, 0.f);
	Text(U.Strategy == EStrategy::Cooperate ? TEXT("合作策略") : TEXT("非合作策略"), X + W - 14 * S, Cy, 11, Sc, true, 2);
	Cy += 22 * S;
	Text(FString::Printf(TEXT("状态：%s    收益 %.2f"), SwarmText::StateName(U.Shown()), U.Payoff), X + 14 * S, Cy, 11, Ink); Cy += 19 * S;
	const double Agl = U.Pos.Z - M->GroundZ(U.Pos.X, U.Pos.Y);
	Text(FString::Printf(TEXT("速度 %.2f m/s   高度 %.2f m   (%.0f, %.0f) cm"), SwarmLab::Speed(U.Speed), SwarmLab::Len(Agl), SwarmLab::Len(U.Pos.X) * 100, SwarmLab::Len(U.Pos.Y) * 100), X + 14 * S, Cy, 11, Ink); Cy += 19 * S;
	Text(TEXT("电量"), X + 14 * S, Cy, 11, Dim);
	Bar(X + 52 * S, Cy + 5 * S, W - 120 * S, 8 * S, (float)U.Battery, U.Battery < 0.25 ? FLinearColor(0.8f, 0.2f, 0.15f) : CoopC);
	Text(FString::Printf(TEXT("%.0f%%"), U.Battery * 100), X + W - 14 * S, Cy, 11, Ink, false, 2); Cy += 19 * S;
	FString Task = TEXT("无");
	switch (U.Task)
	{
	case ETaskType::Search: Task = FString::Printf(TEXT("区域搜索 %d/%d"), U.Waypoints.Num() ? U.WpIndex % U.Waypoints.Num() + 1 : 0, U.Waypoints.Num()); break;
	case ETaskType::Deliver: Task = FString::Printf(TEXT("执行 → 任务点 #%d（%d 次）"), U.TaskIndex + 1, U.AssignedKits); break;
	case ETaskType::RelayHold: Task = TEXT("中继站位保持"); break;
	case ETaskType::Escort: Task = TEXT("链路增强"); break;
	default: break;
	}
	Text(FString::Printf(TEXT("任务：%s    剩余任务容量 %d"), *Task, U.Payload), X + 14 * S, Cy, 11, Ink); Cy += 19 * S;
	Text(FString::Printf(TEXT("通信邻居 %d    地面站%s"), U.Neighbors.Num(), U.bLinkedToBase ? TEXT("直连") : TEXT("不可直达")), X + 14 * S, Cy, 11, Ink); Cy += 19 * S;
	FString F = TEXT("正常");
	if (U.bActuatorFault && U.bCommFault) F = FString::Printf(TEXT("双重故障：电机 %d 效能 %.0f%% · 通信半径 35%%"), U.Id % 4 + 1, U.Rho * 100);
	else if (U.bActuatorFault) F = FString::Printf(TEXT("执行器故障：电机 %d 效能 %.0f%% · 偏置 %.3f rad/s"), U.Id % 4 + 1, U.Rho * 100, U.Bias);
	else if (U.bCommFault) F = TEXT("通信故障：发射功率降低 · 半径缩至 35%");
	Text(FString::Printf(TEXT("健康：%s"), *F), X + 14 * S, Cy, 11, (U.bActuatorFault || U.bCommFault) ? FLinearColor(0.9f, 0.2f, 0.08f) : Ink); Cy += 19 * S;
	Text(FString::Printf(TEXT("本机 SCI 估计 %.3f（真值 %.3f，误差 %+.3f）"), U.Est[5], M->Truth[5], U.Est[5] - M->Truth[5]), X + 14 * S, Cy, 10.5f, EstC);
}

void ASwarmHUD::DrawDynamics(float X, float Y, float W)
{
	if (!M->Uavs.IsValidIndex(M->Selected)) return;
	const FUavSim& U = M->Uavs[M->Selected];
	const FQuadBody& B = U.Body;
	const FQuadParams& P = U.Phys;
	const float H = 228 * S;
	Panel(X, Y, W, H, FString::Printf(TEXT("飞行器动力学 · %s"), *U.Name));
	Text(FString::Printf(TEXT("%.0f g · %s"), P.Mass * 1000, B.bOnGround ? TEXT("着地") : TEXT("飞行中")), X + W - 14 * S, Y + 9 * S, 10.5f, Dim, false, 2);
	if (!B.bInit) return;

	// 俯视图（机头朝上）：电机圆圈颜色 = 油门，数字 = 千转/分
	const float Cx = X + 72 * S, Cy = Y + 104 * S, Sc = 0.55f * S * 1000.f; // 1 m → 550 px
	auto Scr = [&](const FVector2D& Mb) { return FVector2D(Cx - Mb.Y * Sc, Cy - Mb.X * Sc); }; // 机体 x 前 → 屏幕上，y 左 → 屏幕左
	for (int32 k = 0; k < 4; ++k) { const FVector2D A = Scr(SwarmQuad::MotorPos(P, k)); Ln(Cx, Cy, A.X, A.Y, FLinearColor(0.3f, 0.32f, 0.35f), 3.f * S); }
	Rect(Cx - 9 * S, Cy - 12 * S, 18 * S, 24 * S, FLinearColor(0.25f, 0.27f, 0.3f));
	Tri(FVector2D(Cx, Cy - 22 * S), FVector2D(Cx - 6 * S, Cy - 13 * S), FVector2D(Cx + 6 * S, Cy - 13 * S), Accent);
	for (int32 k = 0; k < 4; ++k)
	{
		const FVector2D A = Scr(SwarmQuad::MotorPos(P, k));
		const double Wm = P.WMax * B.Eta[k];
		const float Fr = (float)FMath::Clamp(B.Om[k] / FMath::Max(Wm, 1.0), 0.0, 1.0);
		const FLinearColor C = FMath::Lerp(FLinearColor(0.2f, 0.6f, 0.95f), FLinearColor(0.9f, 0.25f, 0.15f), FMath::Clamp((Fr - 0.4f) / 0.55f, 0.f, 1.f));
		const float R = 17 * S;
		for (int32 a = 0; a < 20; ++a)
		{
			const float A0 = a / 20.f * 2 * PI, A1 = (a + 1) / 20.f * 2 * PI;
			Tri(A, A + FVector2D(FMath::Cos(A0), FMath::Sin(A0)) * R, A + FVector2D(FMath::Cos(A1), FMath::Sin(A1)) * R, FLinearColor(C.R, C.G, C.B, 0.25f + 0.6f * Fr));
		}
		if (B.Eta[k] < 0.99) { Frame(A.X - R, A.Y - R, 2 * R, 2 * R, FLinearColor(0.85f, 0.2f, 0.1f), 2.f); }
		Text(FString::Printf(TEXT("%.1fk"), B.Om[k] * 60.0 / (2 * PI) / 1000.0), A.X, A.Y - 7 * S, 9.5f, Ink, true, 1, false);
		Text(SwarmQuad::MotorSpin(k) > 0 ? TEXT("↺") : TEXT("↻"), A.X, A.Y + 22 * S * (A.Y > Cy ? 1.f : -1.4f), 9, Dim, false, 1, false);
	}
	Text(TEXT("转速（千转/分）"), Cx, Y + H - 22 * S, 9.5f, Dim, false, 1);

	// 数值
	const FVector E = SwarmQuad::Euler(B.Q);
	const double Twr = P.MaxThrust() * FMath::Square(FMath::Clamp(B.Voltage / P.VFull, 0.5, 1.0)) / (P.Mass * 9.81);
	const float Tx = X + 150 * S;
	float Ty = Y + 38 * S;
	auto Row = [&](const FString& K, const FString& V, const FLinearColor& C)
	{
		Text(K, Tx, Ty, 10.5f, Dim); Text(V, X + W - 14 * S, Ty, 10.5f, C, false, 2); Ty += 20 * S;
	};
	Row(TEXT("滚转/俯仰"), FString::Printf(TEXT("%+.1f° / %+.1f°"), FMath::RadiansToDegrees(E.X), -FMath::RadiansToDegrees(E.Y)), Ink);
	Row(TEXT("推力"), FString::Printf(TEXT("%.2f N · 推重比 %.1f"), B.ThrustTotal, Twr), B.bSaturated ? FLinearColor(0.85f, 0.2f, 0.1f) : Ink);
	Row(TEXT("空速/风速"), FString::Printf(TEXT("%.2f / %.2f m/s"), B.AirVel.Size(), B.Wind.Size()), Ink);
	Row(TEXT("气动阻力"), FString::Printf(TEXT("%.3f N"), B.Drag.Size()), Ink);
	Row(TEXT("地面效应"), FString::Printf(TEXT("×%.3f"), B.GroundEffect), B.GroundEffect > 1.01 ? Accent : Ink);
	Row(TEXT("下洗"), M->Uavs.IsValidIndex(B.DownwashFrom) ? FString::Printf(TEXT("%.2f m/s ← %s ×%.2f"), B.DownwashW, *M->Uavs[B.DownwashFrom].Name, B.DownwashFactor) : FString(TEXT("无")),
		M->Uavs.IsValidIndex(B.DownwashFrom) ? FLinearColor(0.55f, 0.25f, 0.75f) : Ink);
	Row(TEXT("电池"), FString::Printf(TEXT("%.2f V · %.1f A · %.0f W"), B.Voltage, B.Current, B.Power), U.Battery < 0.25 ? FLinearColor(0.85f, 0.2f, 0.1f) : Ink);
	if (U.Control == EControl::Auto) Row(TEXT("速度跟踪"), FString::Printf(TEXT("误差 %.1f cm/s%s"), B.VelErr * 100.0, B.bSaturated ? TEXT(" · 饱和") : TEXT("")), B.bSaturated ? FLinearColor(0.85f, 0.2f, 0.1f) : Ink);
	else Row(TEXT("位置误差"), FString::Printf(TEXT("%.1f cm%s"), B.TrackErr * 100.0, B.bSaturated ? TEXT(" · 饱和") : TEXT("")), B.bSaturated ? FLinearColor(0.85f, 0.2f, 0.1f) : Ink);
	if (U.bActuatorFault) Text(FString::Printf(TEXT("电机 %d 效能 %.0f%%（执行器故障）"), U.Id % 4 + 1, B.Eta[U.Id % 4] * 100), Tx, Ty, 10, FLinearColor(0.85f, 0.45f, 0.f));
}

void ASwarmHUD::DrawPip(float X, float Y, float W)
{
	UTextureRenderTarget2D* RT = Cam->GetPipTarget();
	if (!RT || !RT->GetResource()) return;
	const float H = W * 9.f / 16.f;
	Panel(X, Y, W, H + 26 * S, FString::Printf(TEXT("画中画 · %s 机载相机"), *M->UavName(M->Selected)));
	const float Iy = Y + 24 * S;
	FCanvasTileItem T(FVector2D(X + 2 * S, Iy), RT->GetResource(), FVector2D(W - 4 * S, H), FLinearColor::White);
	T.BlendMode = SE_BLEND_Opaque;
	Canvas->DrawItem(T);
	const FUavSim& U = M->Uavs[M->Selected];
	Rect(X + 2 * S, Iy + H - 22 * S, W - 4 * S, 22 * S, FLinearColor(0, 0, 0, 0.45f));
	Text(FString::Printf(TEXT("高度 %.2f m   速度 %.2f m/s   航向 %03.0f°"), SwarmLab::Len(U.Pos.Z), SwarmLab::Speed(U.Speed), FMath::Fmod(FMath::RadiansToDegrees(U.Heading) + 360.0, 360.0)), X + W - 10 * S, Iy + H - 19 * S, 9.5f, FLinearColor::White, false, 2);
}

void ASwarmHUD::DrawWorldLabels()
{
	const FVector CL = Cam->GetActorLocation();
	auto Proj = [&](const FVector& W, FVector2D& Out) { return PC->ProjectWorldLocationToScreen(W, Out, false); };
	FVector2D P;
	// 地面站
	const FVector B = M->BasePosM() * 100 + FVector(0, 0, 48000);
	if (Proj(B, P)) { Text(TEXT("地面站"), P.X, P.Y, 11, FLinearColor(1, 0.8f, 0.3f), true, 1); }
	// 任务区
	for (const FGroup& G : M->Groups)
	{
		if (Proj(FVector(G.AreaCenter.X, G.AreaCenter.Y, G.AreaCenter.Z + 60) * 100, P)) Text(FString::Printf(TEXT("%s任务区"), *G.Name), P.X, P.Y, 10.5f, FMath::Lerp(G.Color, FLinearColor::White, 0.45f), false, 1);
	}
	// 任务点
	for (int32 s = 0; s < M->Sites.Num(); ++s)
	{
		const FSite& St = M->Sites[s];
		if (!St.bActive || (!St.bAnyKnown && !M->bOmniscient)) continue;
		if (!Proj(St.Pos * 100 + FVector(0, 0, 82000), P)) continue;
		const FLinearColor C = St.Done() ? FLinearColor(0.3f, 1, 0.4f) : St.bReported ? FLinearColor(1, 0.4f, 0.25f) : St.bAnyKnown ? FLinearColor(1, 0.85f, 0.2f) : FLinearColor(0.6f, 0.6f, 0.6f);
		const FString Tag = St.Done() ? TEXT("已完成") : St.bReported ? TEXT("待执行") : St.bAnyKnown ? TEXT("未回传") : TEXT("未发现");
		Text(FString::Printf(TEXT("任务点 #%d  %d/%d  %s"), s + 1, St.Delivered, St.Demand, *Tag), P.X, P.Y - 16 * S, 10.5f, C, true, 1);
	}
	// 风险区
	for (const FHazard& Hz : M->Hazards)
	{
		if (!Hz.bAlive) continue;
		const FVector W = FVector(Hz.Pos.X, Hz.Pos.Y, Hz.Pos.Z + (Hz.Type == EHazardType::Storm ? 1750 : Hz.Radius + 200)) * 100;
		if (!Proj(W, P)) continue;
		if (Hz.Type == EHazardType::Storm)
		{
			Text(FString::Printf(TEXT("气流扰动区  半径 %.1f m  ·  剩余 %.0f s"), SwarmLab::Len(Hz.Radius), SwarmLab::Time(Hz.Life - Hz.Age)), P.X, P.Y, 11, FLinearColor(0.75f, 0.85f, 1.f), true, 1);
		}
		else
		{
			int32 Affected = 0, LostLinks = 0;
			for (int32 i = 0; i < M->Uavs.Num(); ++i)
			{
				const FUavSim& A = M->Uavs[i];
				if (A.bInInterference) Affected++;
				for (int32 j = i + 1; j < M->Uavs.Num(); ++j)
				{
					const FUavSim& Other = M->Uavs[j];
					if (!A.IsActive() || !Other.IsActive() || (!A.bInInterference && !Other.bInInterference) || A.Neighbors.Contains(j)) continue;
					const double R = 0.5 * ((A.Role == EUavRole::Relay ? 2600.0 : 1500.0) + (Other.Role == EUavRole::Relay ? 2600.0 : 1500.0));
					if (FVector::Dist(A.Pos, Other.Pos) < R) LostLinks++;
				}
			}
			const FString Tag = FString::Printf(TEXT("通信干扰  ·  影响 %d 架  ·  断链 %d 条  ·  剩余 %.0f s"), Affected, LostLinks, SwarmLab::Time(Hz.Life - Hz.Age));
			const FVector2D TagSize = Measure(Tag, 12, true);
			const float TagW = TagSize.X + 26 * S, TagH = 27 * S;
			Rect(P.X - TagW * 0.5f, P.Y - TagH * 0.5f, TagW, TagH, FLinearColor(0.08f, 0.07f, 0.1f, 0.94f));
			Rect(P.X - TagW * 0.5f, P.Y - TagH * 0.5f, 4 * S, TagH, FLinearColor(0.58f, 0.38f, 0.7f));
			Frame(P.X - TagW * 0.5f, P.Y - TagH * 0.5f, TagW, TagH, FLinearColor(0.58f, 0.38f, 0.7f, 0.75f), 1.f);
			Text(Tag, P.X, P.Y - 7 * S, 12, FLinearColor(0.95f, 0.9f, 0.98f), true, 1);
		}
	}
	// 无人机
	for (int32 i = 0; i < M->Uavs.Num(); ++i)
	{
		const FUavSim& U = M->Uavs[i];
		if (U.State == EUavState::Landed && U.Control == EControl::Auto) continue;
		const FVector W = M->UavRenderPos(i);
		const double D = FVector::Dist(W, CL);
		const bool bImportant = U.bHead || i == M->Selected || U.State == EUavState::ForcedLanding || U.bActuatorFault || U.bCommFault;
		if (D > 450000 && !bImportant) continue;
		if (D > 1200000 && i != M->Selected) continue;
		if (!Proj(W + FVector(0, 0, 9000), P)) continue;
		const FLinearColor Gc = FMath::Lerp(M->Groups[U.Group].Color, FLinearColor::White, 0.45f);
		FString L = U.Name;
		if (U.bHead) L = FString::Printf(TEXT("[簇首] %s"), *U.Name);
		const EUavState Sh = U.Shown();
		if (Sh == EUavState::Isolated || Sh == EUavState::Avoiding || Sh == EUavState::Migrating || Sh == EUavState::ForcedLanding || Sh == EUavState::Returning) L += FString::Printf(TEXT(" · %s"), SwarmText::StateName(Sh));
		if (U.bActuatorFault && U.bCommFault) L += TEXT(" · 执行器故障 + 通信衰减");
		else if (U.bActuatorFault) L += FString::Printf(TEXT(" · 执行器故障 ρ=%.2f"), U.Rho);
		else if (U.bCommFault) L += TEXT(" · 通信半径 35%");
		if (U.Control != EControl::Auto) L = FString::Printf(TEXT("%s · %s"), *L, U.Control == EControl::Api ? TEXT("API") : TEXT("手动"));
		const float Sz = U.bHead || i == M->Selected ? 11.f : 9.5f;
		const FLinearColor LabelColor = U.bActuatorFault && U.bCommFault ? FLinearColor(0.82f, 0.32f, 0.18f)
			: U.bActuatorFault ? FLinearColor(0.84f, 0.26f, 0.20f)
			: U.bCommFault ? FLinearColor(0.56f, 0.42f, 0.68f)
			: U.Control != EControl::Auto ? FMath::Lerp(ControlColor(U.Control), FLinearColor::White, 0.35f)
			: i == M->Selected ? FLinearColor::White : Gc;
		const bool bFaultLabel = U.bActuatorFault || U.bCommFault || Sh == EUavState::ForcedLanding;
		const bool bBold = U.bHead || i == M->Selected || U.Control != EControl::Auto || bFaultLabel;
		if (bFaultLabel)
		{
			const FVector2D LabelSize = Measure(L, Sz, bBold);
			const float LabelW = LabelSize.X + 18 * S, LabelH = 23 * S;
			const float LabelX = P.X - LabelW * 0.5f, LabelY = P.Y - 25 * S;
			const FLinearColor BadgeColor = Sh == EUavState::ForcedLanding ? FLinearColor(0.78f, 0.18f, 0.15f) : LabelColor;
			Rect(LabelX, LabelY, LabelW, LabelH, FLinearColor(0.07f, 0.075f, 0.085f, 0.96f));
			Rect(LabelX, LabelY, 4 * S, LabelH, BadgeColor);
			Frame(LabelX, LabelY, LabelW, LabelH, FLinearColor(BadgeColor.R, BadgeColor.G, BadgeColor.B, 0.8f), 1.f);
			Text(L, P.X, P.Y - 19 * S, Sz, FLinearColor(0.98f, 0.96f, 0.94f), true, 1);
		}
		else
		{
			Text(L, P.X, P.Y - 14 * S, Sz, LabelColor, bBold, 1);
		}
	}
}

void ASwarmHUD::DrawPodOverlay()
{
	const float W = Canvas->ClipX, H = Canvas->ClipY;
	// 机载相机：只给出一行飞行参数说明，不加准星/取景框
	if (!M->Uavs.IsValidIndex(M->Selected)) return;
	const FUavSim& U = M->Uavs[M->Selected];
	const double Agl = U.Pos.Z - M->GroundZ(U.Pos.X, U.Pos.Y);
	const FString Info = FString::Printf(TEXT("机载相机 · %s（%s机）    高度 %.2f m · 速度 %.2f m/s · 电量 %.0f%% · 通信邻居 %d · %s"),
		*U.Name, SwarmText::RoleName(U.Role), SwarmLab::Len(Agl), SwarmLab::Speed(U.Speed), U.Battery * 100, U.Neighbors.Num(), SwarmText::StateName(U.Shown()));
	const FVector2D Isz = Measure(Info, 11.5f, false);
	const float Iy = H - 262 * S;
	Rect((W - Isz.X) * 0.5f - 16 * S, Iy - 6 * S, Isz.X + 32 * S, 30 * S, PanelBg);
	Text(Info, W * 0.5f, Iy, 11.5f, Ink, false, 1);
	// 视场内任务点标记
	for (int32 s = 0; s < M->Sites.Num(); ++s)
	{
		const FSite& St = M->Sites[s];
		if (!St.bActive || !(St.bAnyKnown || M->bOmniscient)) continue;
		FVector2D P;
		if (!PC->ProjectWorldLocationToScreen(St.Pos * 100, P, false)) continue;
		if (P.X < 0 || P.Y < 0 || P.X > W || P.Y > H) continue;
		const FLinearColor C = St.Done() ? FLinearColor(0.3f, 1, 0.4f) : FLinearColor(1, 0.85f, 0.2f);
		Frame(P.X - 28 * S, P.Y - 28 * S, 56 * S, 56 * S, C, 2);
		Text(FString::Printf(TEXT("任务点 #%d  需执行 %d 次"), s + 1, St.Demand), P.X + 34 * S, P.Y - 10 * S, 11, C, true);
	}
}

void ASwarmHUD::DrawToasts()
{
	const float W = Canvas->ClipX, H = Canvas->ClipY;
	// 事件横幅
	const double Age = HudRealTime - BannerReal;
	if (Age < 5.0 && !BannerText.IsEmpty() && Cam->GetMode() != ECamMode::Cinematic)
	{
		const float A = (float)FMath::Clamp(FMath::Min(Age / 0.3, (5.0 - Age) / 0.6), 0.0, 1.0);
		const FLinearColor Kc = KindColor(BannerKind);
		const FVector2D Sz = Measure(BannerText, 14, true);
		const float Bw = Sz.X + 90 * S, Bx = (W - Bw) * 0.5f, By = 104 * S;
		Rect(Bx, By, Bw, 34 * S, FLinearColor(PanelBg.R, PanelBg.G, PanelBg.B, 0.92f * A));
		Rect(Bx, By, 4 * S, 34 * S, FLinearColor(Kc.R, Kc.G, Kc.B, A));
		Text(KindTag(BannerKind), Bx + 16 * S, By + 7 * S, 12, FLinearColor(Kc.R, Kc.G, Kc.B, A), true);
		Text(BannerText, Bx + 62 * S, By + 6 * S, 14, FLinearColor(Ink.R, Ink.G, Ink.B, A), true);
	}
	// 电影字幕
	if (Cam->GetMode() == ECamMode::Cinematic && !Cam->Caption.IsEmpty())
	{
		const float A = (float)FMath::Clamp(Cam->CaptionTime / 0.6, 0.0, 1.0);
		const float Y = H - 250 * S;
		const FVector2D Sz = Measure(Cam->Caption, 17, true);
		Rect((W - Sz.X) * 0.5f - 30 * S, Y - 8 * S, Sz.X + 60 * S, 44 * S, FLinearColor(PanelBg.R, PanelBg.G, PanelBg.B, 0.9f * A));
		Text(Cam->Caption, W * 0.5f, Y, 17, FLinearColor(Ink.R, Ink.G, Ink.B, A), true, 1);
	}
	// 按键反馈
	const double Ta = HudRealTime - PC->ToastTime;
	if (Ta < 1.6 && !PC->Toast.IsEmpty())
	{
		const float A = (float)FMath::Clamp((1.6 - Ta) / 0.4, 0.0, 1.0);
		Text(PC->Toast, W * 0.5f, H - 300 * S, 15, FLinearColor(1, 1, 1, A), true, 1);
	}
	if (!PC->bShowHelp && PC->bShowHud)
	{
		const FString Hint = TEXT("H 帮助  ·  O 实验设置  ·  M 手动驾驶  ·  1-8 视角  ·  Tab 切换无人机  ·  Z/X/C/V/B 注入事件  ·  Shift+N 复合故障");
		const FVector2D Hs = Measure(Hint, 10.5f, false);
		Rect((W - Hs.X) * 0.5f - 12 * S, H - 32 * S, Hs.X + 24 * S, 22 * S, FLinearColor(PanelBg.R, PanelBg.G, PanelBg.B, 0.8f));
		Text(Hint, W * 0.5f, H - 30 * S, 10.5f, Dim, false, 1);
	}
}

void ASwarmHUD::DrawHelp()
{
	const float W = Canvas->ClipX, H = Canvas->ClipY;
	const float Pw = 800 * S, Ph = 600 * S, X = (W - Pw) * 0.5f, Y = (H - Ph) * 0.5f;
	Panel(X, Y, Pw, Ph, TEXT("操作说明"));
	const TCHAR* Left[] = {
		TEXT("视角"),
		TEXT("1 全局环绕（无操作时自动旋转）"), TEXT("2 自由漫游（WASD 移动 Q/E 升降 Shift 加速）"), TEXT("3 跟随选中无人机"), TEXT("4 机载相机（右键转动云台，滚轮变焦）"),
		TEXT("5 子群侧视（G 切换子群）"), TEXT("6 全局俯视（WASD 平移）"), TEXT("7 地面观察（任务点仰视）"), TEXT("8 自动巡览（自动运镜，事件自动跟拍）"),
		TEXT(""), TEXT("鼠标：右键拖动旋转 · 滚轮缩放 · 左键选中（再点进入跟随）"), TEXT("Tab / ← → 切换无人机"),
		TEXT(""), TEXT("交互飞行"), TEXT("M 手动驾驶选中无人机 / 交还集群自主"), TEXT("W/S 前后  A/D 左右  E/Q 升降  ←/→ 偏航  Shift 加速") };
	const TCHAR* Right[] = {
		TEXT("仿真与事件"),
		TEXT("空格 暂停/继续    ↑/+ 加速    ↓/- 减速"), TEXT("R 重置场景（自动循环演示）"),
		TEXT("Z 气流扰动    X 通信干扰    C 执行器故障"), TEXT("V 通信故障    B 隐藏坐标新任务    N 随机事件    Shift+N 复合故障"),
		TEXT(""), TEXT("显示"),
		TEXT("L 通信拓扑    J 数据包流动    T 航迹"), TEXT("K 标签    F 相机视场    U 全局真值/集群视角"),
		TEXT("Y 切换照明    I 画质档位    0 受力矢量"), TEXT("P 右侧面板：动力学 / 画中画 / 关"), TEXT("F1 隐藏界面    H 关闭帮助    Esc 退出"),
		TEXT(""), TEXT("实验设置"), TEXT("O 设置机队规模（2–48 架）"), TEXT("Backspace 收回选中无人机的 API 控制") };
	float Cy = Y + 44 * S;
	for (const TCHAR* L : Left) { const FString Ls(L); const bool bH = Cy == Y + 44 * S || Ls == TEXT("交互飞行"); Text(L, X + 24 * S, Cy, bH ? 13.f : 11.5f, bH ? Accent : Ink, bH); Cy += 26 * S; }
	Cy = Y + 44 * S;
	for (const TCHAR* L : Right) { const FString Ls(L); const bool bH = Ls == TEXT("仿真与事件") || Ls == TEXT("显示") || Ls == TEXT("实验设置"); Text(Ls, X + 410 * S, Cy, bH ? 13.f : 11.5f, bH ? Accent : Ink, bH); Cy += 26 * S; }
	Text(FString::Printf(TEXT("交互飞行 API：TCP 127.0.0.1:%d（Tools/swarm_api.py）    状态广播：UDP 9870 / 指令 9871（Tools/swarm_client.py）"), ASwarmManager::ApiPort), X + 24 * S, Y + Ph - 40 * S, 10.5f, Dim);
}

void ASwarmHUD::DrawSummary()
{
	const float W = Canvas->ClipX, H = Canvas->ClipY;
	const float Pw = 560 * S, Ph = 250 * S, X = (W - Pw) * 0.5f, Y = H * 0.30f;
	Panel(X, Y, Pw, Ph, TEXT("本轮实验结束 · 结果"));
	float Cy = Y + 44 * S;
	auto Row = [&](const FString& K, const FString& V) { Text(K, X + 30 * S, Cy, 12, Dim); Text(V, X + Pw - 30 * S, Cy, 12, Ink, true, 2); Cy += 26 * S; };
	Row(TEXT("任务执行"), FString::Printf(TEXT("%d / %d 次"), M->KitsDelivered, M->KitsDemand));
	Row(TEXT("综合群聚能力 SCI（真值 / 分布式估计）"), FString::Printf(TEXT("%.3f / %.3f"), M->Truth[5], M->EstMean[5]));
	Row(TEXT("组间迁移成交 / 簇首轮换"), FString::Printf(TEXT("%d / %d"), M->Migrations, M->HeadChangesTotal));
	int32 Forced = 0; for (const FUavSim& U : M->Uavs) Forced += U.State == EUavState::ForcedLanding;
	Row(TEXT("应急降落"), FString::Printf(TEXT("%d 架"), Forced));
	Row(TEXT("用时"), Clock(SwarmLab::Time(M->CompleteTime)));
	Text(M->bAutoLoop ? TEXT("全部返回后自动开始下一轮实验") : TEXT("按 R 重新开始"), X + Pw * 0.5f, Cy + 4 * S, 10.5f, Accent, false, 1);
}
