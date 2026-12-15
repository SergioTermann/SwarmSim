// 三维态势叠加绘制 + UDP 算法接口
#include "SwarmManager.h"
#include "SwarmDynamics.h"
#include "SwarmTerrain.h"
#include "Components/LineBatchComponent.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "Camera/PlayerCameraManager.h"
#include "Sockets.h"
#include "SocketSubsystem.h"
#include "Common/UdpSocketBuilder.h"
#include "Interfaces/IPv4/IPv4Endpoint.h"
#include "Dom/JsonObject.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"

namespace
{
	double Frac(double V) { return V - FMath::FloorToDouble(V); }
	double Hash01(int32 A, int32 B) { return Frac(FMath::Sin((A * 127.1 + B * 311.7)) * 43758.5453); }
}

void ASwarmManager::Line(const FVector& A, const FVector& B, const FLinearColor& C, float Px, uint8 Depth)
{
	const FVector P = FMath::ClosestPointOnSegment(CamLoc, A, B);
	const double D = FMath::Max(FVector::Dist(CamLoc, P), 100.0);
	Batch.Emplace(A, B, C, 0.f, (float)(Px * PxScale * D), Depth);
}

void ASwarmManager::GroundCircle(const FVector& Cm, double R, const FLinearColor& C, float Px, int32 Seg, double Lift, bool bDashed)
{
	FVector Prev;
	for (int32 k = 0; k <= Seg; ++k)
	{
		const double A = k * 2 * PI / Seg;
		const double X = Cm.X + FMath::Cos(A) * R, Y = Cm.Y + FMath::Sin(A) * R;
		const FVector P(X * 100, Y * 100, (GroundZ(X, Y) + Lift) * 100);
		if (k > 0 && (!bDashed || (k % 2))) Line(Prev, P, C, Px);
		Prev = P;
	}
}

void ASwarmManager::AirCircle(const FVector& Ccm, double Rcm, const FLinearColor& C, float Px, int32 Seg, uint8 Depth)
{
	FVector Prev;
	for (int32 k = 0; k <= Seg; ++k)
	{
		const double A = k * 2 * PI / Seg;
		const FVector P = Ccm + FVector(FMath::Cos(A) * Rcm, FMath::Sin(A) * Rcm, 0);
		if (k > 0) Line(Prev, P, C, Px, Depth);
		Prev = P;
	}
}

void ASwarmManager::DrawOverlays()
{
	APlayerController* PC = GetWorld()->GetFirstPlayerController();
	if (PC && PC->PlayerCameraManager)
	{
		CamLoc = PC->PlayerCameraManager->GetCameraLocation();
		int32 W = 1920, H = 1080; PC->GetViewportSize(W, H);
		PxScale = 2.0 * FMath::Tan(FMath::DegreesToRadians(PC->PlayerCameraManager->GetFOVAngle() * 0.5)) / FMath::Max(1, H);
	}
	Batch.Reset();
	const double T = SimTime;

	// ---- K-means 分组过程动画 ----
	if (T < 20 && KMeansHistory.Num())
	{
		const int32 Step = FMath::Min((int32)(T / 1.4), KMeansHistory.Num() - 1);
		const TArray<FVector>& C = KMeansHistory[Step];
		const float Fade = (float)FMath::Clamp((20 - T) / 5.0, 0.0, 1.0);
		for (const FVector& P : IntelPoints)
		{
			int32 Best = 0; double Bd = 1e18;
			for (int32 g = 0; g < C.Num(); ++g) { const double D = FVector::DistSquared2D(P, C[g]); if (D < Bd) { Bd = D; Best = g; } }
			const FVector Pc = FVector(P.X, P.Y, P.Z + 15) * 100;
			Line(Pc - FVector(3000, 0, 0), Pc + FVector(3000, 0, 0), FLinearColor::White * Fade, 2);
			Line(Pc - FVector(0, 3000, 0), Pc + FVector(0, 3000, 0), FLinearColor::White * Fade, 2);
			Line(Pc, FVector(C[Best].X, C[Best].Y, C[Best].Z + 15) * 100, Groups[Best].Color * 0.8f * Fade, 1.2f);
		}
		for (int32 g = 0; g < C.Num() && g < Groups.Num(); ++g) GroundCircle(C[g], 160, Groups[g].Color * Fade * 2.f, 3, 40, 20);
	}

	// ---- 任务区 / 航带 ----
	for (int32 g = 0; g < Groups.Num(); ++g)
	{
		const FGroup& G = Groups[g];
		GroundCircle(G.AreaCenter, 1000, G.Color * 0.7f, 1.6f, 96, 12, true);
		if (G.bArrived)
		{
			for (int32 l = 0; l + 1 < G.Lanes.Num(); l += 2)
			{
				const FVector A = G.Lanes[l], B = G.Lanes[l + 1];
				FVector Prev;
				for (int32 k = 0; k <= 16; ++k)
				{
					const FVector P = FMath::Lerp(A, B, k / 16.0);
					const FVector Pc(P.X * 100, P.Y * 100, (GroundZ(P.X, P.Y) + 10) * 100);
					if (k) Line(Prev, Pc, G.Color * 0.22f, 1.0f);
					Prev = Pc;
				}
			}
		}
	}

	// ---- 任务点标记 ----
	for (int32 s = 0; s < Sites.Num(); ++s)
	{
		const FSite& S = Sites[s];
		FLinearColor C; bool bShow = true;
		const double Pulse = 0.6 + 0.4 * FMath::Sin(T * 4.0 + s);
		if (!S.bActive) { bShow = bOmniscient; C = FLinearColor(0.35f, 0.15f, 0.5f); }
		else if (S.Done()) C = FLinearColor(0.15f, 1.f, 0.3f);
		else if (S.bReported) C = FLinearColor(0.55f, 0.45f, 1.f) * (float)(0.7 + 0.3 * Pulse);
		else if (S.bAnyKnown) C = FLinearColor(1.f, 0.75f, 0.2f);
		else { bShow = bOmniscient; C = FLinearColor(0.45f, 0.45f, 0.45f); }
		if (!bShow) continue;
		const FVector B(S.Pos.X * 100, S.Pos.Y * 100, (S.Pos.Z + 2) * 100);
		Line(B, B + FVector(0, 0, 80000), C, 2.5f);
		GroundCircle(S.Pos, 70 + (S.Done() ? 0 : 25 * Pulse), C, 2.5f, 40, 4);
		if (S.Done()) GroundCircle(S.Pos, 140, C * 0.5f, 1.5f, 40, 4);
	}

	// ---- 任务执行：竖直光束 + 地面扩散环 ----
	for (const FSupplyDrop& D : Drops)
	{
		if (D.Age < 0 || D.bLanded) continue;
		const float A = (float)FMath::Clamp(FMath::Min(D.Age / 0.3, (2.0 - D.Age) / 0.4), 0.0, 1.0);
		const FLinearColor C = FLinearColor(0.3f, 0.95f, 0.9f) * 3.f * A;
		Line(FVector(D.Pos.X, D.Pos.Y, D.StartZ) * 100, FVector(D.Pos.X, D.Pos.Y, D.Pos.Z + 1) * 100, C, 2.f);
		for (int32 r = 0; r < 2; ++r) GroundCircle(D.Pos, 15 + 45 * Frac(D.Age * 0.8 + r * 0.5), C * 0.7f, 1.8f, 32, 3);
	}

	// ---- 扰动区：气流扰动流线 / 通信干扰波纹 ----
	for (int32 h = 0; h < Hazards.Num(); ++h)
	{
		const FHazard& Hz = Hazards[h];
		if (!Hz.bAlive) continue;
		if (Hz.Type == EHazardType::Storm)
		{
			// 气流扰动区：多层旋转流线 + 箭头
			const FLinearColor Wc = FLinearColor(0.35f, 0.65f, 1.f) * 1.1f;
			for (int32 L = 0; L < 2; ++L)
			{
				const double Z = Hz.Pos.Z + 350 + L * 600;
				for (int32 Arm = 0; Arm < 2; ++Arm)
				{
					const double A0 = T * 0.9 + Arm * PI + L * 0.7 + h;
					const double R0 = Hz.Radius * (0.45 + 0.12 * L);
					FVector Prev;
					for (int32 k = 0; k <= 10; ++k)
					{
						const double A = A0 + k * 0.12;
						const FVector P(Hz.Pos.X + FMath::Cos(A) * R0, Hz.Pos.Y + FMath::Sin(A) * R0, Z);
						if (k) Line(Prev * 100, P * 100, Wc * (float)(k / 10.0), 1.3f);
						Prev = P;
					}
					const double Ae = A0 + 1.2;
					const FVector Tip(Hz.Pos.X + FMath::Cos(Ae) * R0, Hz.Pos.Y + FMath::Sin(Ae) * R0, Z);
					const FVector Tan(-FMath::Sin(Ae), FMath::Cos(Ae), 0), Rad(FMath::Cos(Ae), FMath::Sin(Ae), 0);
					Line(Tip * 100, (Tip - Tan * 90 + Rad * 50) * 100, Wc, 1.3f);
					Line(Tip * 100, (Tip - Tan * 90 - Rad * 50) * 100, Wc, 1.3f);
				}
			}
			GroundCircle(Hz.Pos, Hz.Radius, FLinearColor(0.35f, 0.6f, 0.95f), 1.5f, 64, 3, true);
		}
		else
		{
			// Clear fixed perimeter around the translucent interference footprint.
			const FLinearColor Edge(0.55f, 0.34f, 0.65f);
			GroundCircle(Hz.Pos, Hz.Radius, Edge, 2.6f, 64, 17, true);
			for (int32 Side = 0; Side < 4; ++Side)
			{
				const double A = Side * PI * 0.5;
				const FVector Rad(FMath::Cos(A), FMath::Sin(A), 0);
				const FVector P0 = Hz.Pos + Rad * (Hz.Radius - 35);
				const FVector P1 = Hz.Pos + Rad * (Hz.Radius + 90);
				Line(FVector(P0.X, P0.Y, (GroundZ(P0.X, P0.Y) + 20) * 1.0) * 100,
					FVector(P1.X, P1.Y, (GroundZ(P1.X, P1.Y) + 20) * 1.0) * 100, Edge * 1.25f, 2.8f);
			}
		}
	}

	// ---- 航迹 ----
	if (bShowTrails)
	{
		for (int32 i = 0; i < Uavs.Num(); ++i)
		{
			const FUavSim& U = Uavs[i];
			if (U.State == EUavState::Landed || U.Trail.Num() < 2) continue;
			const FLinearColor Base = U.bActuatorFault ? FLinearColor(0.35f, 0.35f, 0.35f) : Groups[U.Group].Color;
			const int32 N = U.Trail.Num();
			for (int32 k = 1; k < N; ++k)
			{
				const float A = (float)k / N;
				Line(U.Trail[k - 1] * 100, U.Trail[k] * 100, Base * (0.05f + 0.75f * A * A), 1.1f);
			}
			if (U.IsAirborne()) Line(U.Trail.Last() * 100, UavRenderPos(i), Base * 0.8f, 1.1f);
		}
	}

	// ---- 通信拓扑与数据包 ----
	if (bShowLinks)
	{
		const FVector Mast = (BasePosM() + FVector(-90, 40, 330)) * 100;
		// 每个节点只画质量最高的 3 条机间链路（拓扑骨架），避免 600+ 条链路糊成一团
		constexpr int32 TopK = 3;
		TArray<TArray<TPair<float, int32>>> Best; Best.SetNum(Uavs.Num());
		for (int32 li = 0; li < Links.Num(); ++li)
		{
			const FCommLink& L = Links[li];
			if (L.B < 0) continue;
			Best[L.A].Add({ L.Q, li }); Best[L.B].Add({ L.Q, li });
		}
		TBitArray<> Keep(false, Links.Num());
		for (TArray<TPair<float, int32>>& Bl : Best)
		{
			Bl.Sort([](const TPair<float, int32>& X, const TPair<float, int32>& Y) { return X.Key > Y.Key; });
			for (int32 k = 0; k < FMath::Min(TopK, Bl.Num()); ++k) Keep[Bl[k].Value] = true;
		}
		for (int32 li = 0; li < Links.Num(); ++li)
		{
			const FCommLink& L = Links[li];
			if (L.B >= 0 && !Keep[li]) continue;
			const FVector A = UavRenderPos(L.A);
			const FVector B = L.B >= 0 ? UavRenderPos(L.B) : Mast;
			const bool bBase = L.B < 0;
			const bool bSame = !bBase && Uavs[L.A].Group == Uavs[L.B].Group;
			// 地面站链路只画中继机与高质量链路，避免基地附近过密
			if (bBase && Uavs[L.A].Role != EUavRole::Relay && L.Q < 0.55f) continue;
			FLinearColor C;
			if (bBase) C = FLinearColor(1.f, 0.65f, 0.12f);
			else if (bSame) C = FMath::Lerp(FLinearColor(1.f, 0.2f, 0.08f), FLinearColor(0.15f, 0.75f, 1.f), L.Q);
			else C = FLinearColor(0.55f, 0.55f, 0.75f);
			const bool bDef = Uavs[L.A].Strategy == EStrategy::Defect || (!bBase && Uavs[L.B].Strategy == EStrategy::Defect);
			Line(A, B, C * (bDef ? 0.3f : 0.75f) * (0.4f + 0.6f * L.Q), 0.45f + 0.8f * L.Q);
			if (bShowPackets && (bSame || bBase) && L.Q > 0.45f)
			{
				const double Ph = Frac(T * (0.35 + 0.3 * Hash01(L.A, L.B + 7)) + Hash01(L.A, L.B));
				const FVector P0 = FMath::Lerp(A, B, Ph), P1 = FMath::Lerp(A, B, FMath::Min(1.0, Ph + 0.025));
				Line(P0, P1, (bBase ? FLinearColor(1.f, 0.8f, 0.4f) : FLinearColor(0.6f, 0.95f, 1.f)) * 3.f, 1.8f);
			}
		}
		// Draw links that interference/faults have removed as dashed warning paths.
		// This makes the change in topology visible where a solid link disappeared.
		TArray<int32> LostPerUav; LostPerUav.Init(0, Uavs.Num());
		for (int32 i = 0; i < Uavs.Num(); ++i)
		{
			const FUavSim& A = Uavs[i];
			if (!A.IsActive()) continue;
			for (int32 j = i + 1; j < Uavs.Num(); ++j)
			{
				const FUavSim& B = Uavs[j];
				if (!B.IsActive() || A.Neighbors.Contains(j) || (!A.bInInterference && !B.bInInterference && !A.bCommFault && !B.bCommFault)) continue;
				const double NominalR = 0.5 * ((A.Role == EUavRole::Relay ? 2600.0 : 1500.0) + (B.Role == EUavRole::Relay ? 2600.0 : 1500.0));
				if (FVector::Dist(A.Pos, B.Pos) >= NominalR || !LineOfSight(A.Pos, B.Pos)) continue;
				if ((A.bInInterference || A.bCommFault) && LostPerUav[i] >= 3) continue;
				if ((B.bInInterference || B.bCommFault) && LostPerUav[j] >= 3) continue;
				LostPerUav[i]++; LostPerUav[j]++;
				const FVector P0 = UavRenderPos(i), P1 = UavRenderPos(j);
				const bool bRadioFault = A.bCommFault || B.bCommFault;
				const FLinearColor C = bRadioFault ? FLinearColor(0.82f, 0.32f, 0.24f) : FLinearColor(0.68f, 0.38f, 0.78f);
				for (int32 k = 0; k < 8; k += 2)
					Line(FMath::Lerp(P0, P1, k / 8.0), FMath::Lerp(P0, P1, (k + 1) / 8.0), C * 1.25f, 2.1f);
			}
		}
	}

	// ---- 簇首 / 选中 / 任务连线 ----
	for (int32 i = 0; i < Uavs.Num(); ++i)
	{
		const FUavSim& U = Uavs[i];
		const FVector P = UavRenderPos(i);
		if (U.bHead && U.IsAirborne())
		{
			// 簇首：细圆环（子群颜色，低亮度，不加多边形框），配一条淡的投影虚线
			const FLinearColor C = Groups[U.Group].Color * 1.1f;
			AirCircle(P, 11000, C, 1.1f, 64, 0);
			const double Gz = GroundZ(U.Pos.X, U.Pos.Y) * 100;
			for (double z = P.Z; z > Gz; z -= 4000) Line(FVector(P.X, P.Y, z), FVector(P.X, P.Y, FMath::Max(Gz, z - 1500)), C * 0.25f, 0.8f);
		}
		if (U.Task == ETaskType::Deliver && Sites.IsValidIndex(U.TaskIndex))
		{
			const FVector S = Sites[U.TaskIndex].Pos * 100 + FVector(0, 0, 2000);
			const int32 Seg = 24;
			for (int32 k = 0; k < Seg; k += 2) Line(FMath::Lerp(P, S, k / (double)Seg), FMath::Lerp(P, S, (k + 1) / (double)Seg), FLinearColor(1.f, 0.5f, 0.05f) * 2.f, 1.6f);
		}
		if (U.State == EUavState::Migrating && Groups[U.Group].Head >= 0)
		{
			const FVector Hp = UavRenderPos(Groups[U.Group].Head);
			const int32 Seg = 30;
			for (int32 k = 0; k < Seg; k += 2) Line(FMath::Lerp(P, Hp, k / (double)Seg), FMath::Lerp(P, Hp, (k + 1) / (double)Seg), FLinearColor(1.f, 0.85f, 0.2f) * 4.f, 2.2f);
		}
		if (U.Role == EUavRole::Relay && U.Task == ETaskType::RelayHold)
		{
			const FVector Hc = FVector(U.HoldPos.X, U.HoldPos.Y, GroundZ(U.HoldPos.X, U.HoldPos.Y) + 20) * 100;
			Line(Hc - FVector(4000, 0, 0), Hc + FVector(4000, 0, 0), Groups[U.Group].Color * 0.4f, 1.2f);
			Line(Hc - FVector(0, 4000, 0), Hc + FVector(0, 4000, 0), Groups[U.Group].Color * 0.4f, 1.2f);
		}
	}
	if (Uavs.IsValidIndex(Selected))
	{
		const FUavSim& U = Uavs[Selected];
		const FVector P = UavRenderPos(Selected);
		// 选中：细白圆环，不脉动、不泛光
		AirCircle(P, 9000, FLinearColor(0.95f, 0.97f, 1.f) * 1.2f, 1.1f, 64, 1);
		if (U.IsAirborne())
		{
			const double R = (U.Role == EUavRole::Relay ? 2600.0 : 1500.0) * (U.bCommFault ? 0.35 : 1.0);
			AirCircle(P, R * 100, FLinearColor(0.6f, 0.9f, 1.f) * 0.5f, 1.0f, 96, 0);
		}
		// 受力可视化：各旋翼推力矢量（沿机体 z 轴，饱和变红）、机体处风速、气动阻力、下洗来源
		if (bShowForces && U.IsAirborne() && U.Body.bInit)
		{
			const double CmPerM = 100.0 / SwarmLab::LenScale; // 实验室 1 m → 引擎厘米
			const FRotator Rot = SwarmQuad::ToRotator(U.Body.Q);
			const FVector Up = Rot.RotateVector(FVector::UpVector);
			auto Arrow = [&](const FVector& A, const FVector& B, const FLinearColor& C, float Px)
			{
				Line(A, B, C, Px, 1);
				const FVector D = B - A;
				const double L = D.Size();
				if (L < 1) return;
				const FVector Dn = D / L;
				FVector Side = FVector::CrossProduct(Dn, (CamLoc - B).GetSafeNormal()).GetSafeNormal();
				const double H = FMath::Min(L * 0.3, 2500.0);
				Line(B, B - Dn * H + Side * H * 0.5, C, Px, 1);
				Line(B, B - Dn * H - Side * H * 0.5, C, Px, 1);
			};
			for (int32 k = 0; k < 4; ++k)
			{
				const FVector2D Mp = SwarmQuad::MotorPos(U.Phys, k);
				const FVector Base = P + Rot.RotateVector(FVector(Mp.X, -Mp.Y, U.Phys.RotorH) * CmPerM);
				const double Frac = U.Body.T[k] / FMath::Max(U.Phys.kT * U.Phys.WMax * U.Phys.WMax, 1e-6);
				const FLinearColor C = Frac > 0.92 ? FLinearColor(3.f, 0.3f, 0.2f) : FLinearColor(0.2f, 2.2f, 0.5f);
				Arrow(Base, Base + Up * (U.Body.T[k] * 0.25 * CmPerM), C, 2.2f);
			}
			const FVector Wd(U.Body.Wind.X, -U.Body.Wind.Y, U.Body.Wind.Z);
			if (Wd.Size() > 0.03) Arrow(P + FVector(0, 0, 3000), P + FVector(0, 0, 3000) + Wd * (0.3 * CmPerM), FLinearColor(0.2f, 1.2f, 3.f), 2.0f);
			const FVector Dg(U.Body.Drag.X, -U.Body.Drag.Y, U.Body.Drag.Z);
			if (Dg.Size() > 0.004) Arrow(P, P + Dg * (1.5 * CmPerM), FLinearColor(3.f, 1.2f, 0.1f), 2.0f);
			if (Uavs.IsValidIndex(U.Body.DownwashFrom))
			{
				const FVector Src = UavRenderPos(U.Body.DownwashFrom);
				for (int32 k = 0; k < 8; ++k) Line(FMath::Lerp(Src, P, k / 8.0), FMath::Lerp(Src, P, (k + 0.5) / 8.0), FLinearColor(0.8f, 0.4f, 2.5f), 1.6f, 1);
			}
		}
	}

	Lines->Flush();
	if (Batch.Num()) Lines->DrawLines(Batch);
}

// ============================================================================
// UDP：状态广播 127.0.0.1:9870，指令监听 0.0.0.0:9871（JSON）
// ============================================================================

void ASwarmManager::InitUdp()
{
	RxSocket = FUdpSocketBuilder(TEXT("SwarmRx")).AsNonBlocking().AsReusable()
		.BoundToEndpoint(FIPv4Endpoint(FIPv4Address::Any, 9871)).WithReceiveBufferSize(1 << 16).Build();
	TxSocket = FUdpSocketBuilder(TEXT("SwarmTx")).AsNonBlocking().AsReusable().WithSendBufferSize(1 << 17).Build();
	UE_LOG(LogTemp, Log, TEXT("SwarmSim UDP: rx %s, tx %s"), RxSocket ? TEXT("ok") : TEXT("fail"), TxSocket ? TEXT("ok") : TEXT("fail"));
}

void ASwarmManager::PumpUdp(float RealDt)
{
	ISocketSubsystem* SS = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
	if (RxSocket)
	{
		uint32 Size = 0;
		int32 Guard = 0;
		while (RxSocket->HasPendingData(Size) && Guard++ < 32)
		{
			TArray<uint8> Buf; Buf.SetNumUninitialized(FMath::Min<uint32>(FMath::Max<uint32>(Size, 1), 65507));
			int32 Read = 0;
			TSharedRef<FInternetAddr> From = SS->CreateInternetAddr();
			if (RxSocket->RecvFrom(Buf.GetData(), Buf.Num(), Read, *From) && Read > 0)
			{
				FUTF8ToTCHAR Conv(reinterpret_cast<const ANSICHAR*>(Buf.GetData()), Read);
				HandleCommand(FString(Conv.Length(), Conv.Get()));
			}
		}
	}
	UdpTimer += RealDt;
	if (!TxSocket || UdpTimer < 0.1) return;
	UdpTimer = 0;
	FString J = FString::Printf(TEXT("{\"t\":%.2f,\"run\":%d,\"phase\":\"%s\",\"lambda2\":%.4f,\"giant\":%d,\"base_linked\":%d,\"kits\":[%d,%d],\"rmse\":%.4f,"),
		SimTime, RunIndex, *PhaseText(), Lambda2, GiantSize, BaseLinked, KitsDelivered, KitsDemand, EstRmse);
	auto Arr = [](const FCohesion& C) { return FString::Printf(TEXT("[%.4f,%.4f,%.4f,%.4f,%.4f,%.4f]"), C[0], C[1], C[2], C[3], C[4], C[5]); };
	J += FString::Printf(TEXT("\"truth\":%s,\"est_mean\":%s,\"est_min\":%s,\"est_max\":%s,\"uavs\":["), *Arr(Truth), *Arr(EstMean), *Arr(EstMin), *Arr(EstMax));
	for (int32 i = 0; i < Uavs.Num(); ++i)
	{
		const FUavSim& U = Uavs[i];
		J += FString::Printf(TEXT("%s{\"id\":%d,\"name\":\"%s\",\"role\":%d,\"group\":%d,\"head\":%d,\"state\":%d,\"coop\":%d,\"pos\":[%.1f,%.1f,%.1f],\"hdg\":%.3f,\"v\":%.1f,\"bat\":%.3f,\"payload\":%d,\"nbr\":%d,\"est\":%.4f,\"fault\":%d}"),
			i ? TEXT(",") : TEXT(""), U.Id, *U.Name, (int32)U.Role, U.Group, U.bHead ? 1 : 0, (int32)U.Shown(), U.Strategy == EStrategy::Cooperate ? 1 : 0,
			U.Pos.X, U.Pos.Y, U.Pos.Z, U.Heading, U.Speed, U.Battery, U.Payload, U.Neighbors.Num(), U.Est[5], (U.bActuatorFault ? 1 : 0) | (U.bCommFault ? 2 : 0));
	}
	J += TEXT("]}");
	FTCHARToUTF8 Utf8(*J);
	TSharedRef<FInternetAddr> To = SS->CreateInternetAddr();
	bool bValid = false;
	To->SetIp(TEXT("127.0.0.1"), bValid);
	To->SetPort(9870);
	int32 Sent = 0;
	TxSocket->SendTo(reinterpret_cast<const uint8*>(Utf8.Get()), Utf8.Length(), Sent, *To);
}

void ASwarmManager::HandleCommand(const FString& Json)
{
	TSharedPtr<FJsonObject> O;
	TSharedRef<TJsonReader<>> R = TJsonReaderFactory<>::Create(Json);
	if (!FJsonSerializer::Deserialize(R, O) || !O.IsValid()) return;
	const FString Cmd = O->GetStringField(TEXT("cmd"));
	if (Cmd == TEXT("event"))
	{
		const FString Ty = O->GetStringField(TEXT("type"));
		EInject K = EInject::Random;
		if (Ty == TEXT("storm")) K = EInject::Storm;
		else if (Ty == TEXT("interference")) K = EInject::Interference;
		else if (Ty == TEXT("actuator_fault")) K = EInject::ActuatorFault;
		else if (Ty == TEXT("comm_fault")) K = EInject::CommFault;
		else if (Ty == TEXT("new_site")) K = EInject::NewSite;
		double X, Y;
		if (O->TryGetNumberField(TEXT("x"), X) && O->TryGetNumberField(TEXT("y"), Y))
		{
			const FVector P(X, Y, GroundZ(X, Y));
			InjectEvent(K, &P);
		}
		else InjectEvent(K);
	}
	else if (Cmd == TEXT("timescale")) SetTimeScale((float)O->GetNumberField(TEXT("value")));
	else if (Cmd == TEXT("pause")) bPaused = O->GetBoolField(TEXT("value"));
	else if (Cmd == TEXT("reset")) ResetScenario();
	else if (Cmd == TEXT("select")) SelectUav((int32)O->GetNumberField(TEXT("id")));
	else if (Cmd == TEXT("camera")) PendingCamMode = (int32)O->GetNumberField(TEXT("mode"));
	else if (Cmd == TEXT("weights"))
	{
		const TArray<TSharedPtr<FJsonValue>>* W;
		if (O->TryGetArrayField(TEXT("w"), W) && (W->Num() == 4 || W->Num() == 5))
		{
			TArray<double> Requested;
			if (W->Num() == 5) { for (const TSharedPtr<FJsonValue>& V : *W) Requested.Add(V->AsNumber()); }
			else { const double Motion = (*W)[0]->AsNumber(), Topology = (*W)[1]->AsNumber(), Task = (*W)[2]->AsNumber(), Safety = (*W)[3]->AsNumber(); Requested = { Motion * 0.5, Motion * 0.5, Safety, Topology, Task }; }
			double S = 0; for (double V : Requested) S += V;
			if (S > 0) for (int32 k = 0; k < 5; ++k) Weights[k] = (float)(Requested[k] / S);
			Log(ESwarmEventKind::Info, FString::Printf(TEXT("SCI 五维权重更新为 [%.2f %.2f %.2f %.2f %.2f]"), Weights[0], Weights[1], Weights[2], Weights[3], Weights[4]));
		}
	}
	else if (Cmd == TEXT("assign"))
	{
		// 外部（如多智能体强化学习）分配策略注入
		const int32 Id = (int32)O->GetNumberField(TEXT("uav")), S = (int32)O->GetNumberField(TEXT("site"));
		if (Uavs.IsValidIndex(Id) && Sites.IsValidIndex(S) && Uavs[Id].Role == EUavRole::Delivery && Uavs[Id].Payload > 0 && Uavs[Id].IsActive() && Sites[S].bActive)
		{
			FUavSim& U = Uavs[Id];
			if (U.Task == ETaskType::Deliver && Sites.IsValidIndex(U.TaskIndex)) Sites[U.TaskIndex].Inflight = FMath::Max(0, Sites[U.TaskIndex].Inflight - U.AssignedKits);
			const int32 Kits = FMath::Max(1, FMath::Min(U.Payload, CountRemaining(S)));
			U.Task = ETaskType::Deliver; U.TaskIndex = S; U.TaskPos = Sites[S].Pos; U.AssignedKits = Kits; U.State = EUavState::Tasking;
			Sites[S].Inflight += Kits;
			Log(ESwarmEventKind::Task, FString::Printf(TEXT("外部策略指派：%s → 任务点 #%d"), *U.Name, S + 1), &Sites[S].Pos);
		}
	}
	else if (Cmd == TEXT("strategy"))
	{
		const int32 Id = (int32)O->GetNumberField(TEXT("uav"));
		if (Uavs.IsValidIndex(Id)) Uavs[Id].Strategy = O->GetStringField(TEXT("value")) == TEXT("D") ? EStrategy::Defect : EStrategy::Cooperate;
	}
}
