// 类 AirSim 的外部交互飞行接口：TCP 127.0.0.1:9872，每行一个 JSON 请求 / 应答。
//   请求  {"id": 1, "method": "move_to_position", "params": {"drone": 0, "x": 1.0, "y": 2.0, "z": 1.5}}
//   应答  {"id": 1, "result": {...}}  或  {"id": 1, "error": "..."}
// 坐标为实验室坐标：原点在飞行场地中心，x/y 水平（米），z 为离地高度（米）；时间为实验室秒；角度为度。
// 监听在游戏线程 Tick 中轮询（非阻塞），所有指令与仿真步在同一线程执行，无需加锁。

#include "SwarmManager.h"
#include "SwarmTerrain.h"
#include "Sockets.h"
#include "SocketSubsystem.h"
#include "Common/TcpSocketBuilder.h"
#include "Interfaces/IPv4/IPv4Endpoint.h"
#include "Dom/JsonObject.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "HAL/PlatformTime.h"
#include "UnrealClient.h"
#include "Misc/Paths.h"

namespace
{
	using FObj = TSharedPtr<FJsonObject>;
	using FVal = TSharedPtr<FJsonValue>;

	const TCHAR* RoleKey(EUavRole R)
	{
		switch (R)
		{
		case EUavRole::Survey: return TEXT("survey");
		case EUavRole::Delivery: return TEXT("executor");
		case EUavRole::Relay: return TEXT("relay");
		default: return TEXT("support");
		}
	}
	const TCHAR* StateKey(EUavState S)
	{
		static const TCHAR* N[] = { TEXT("assemble"), TEXT("formation"), TEXT("tasking"), TEXT("isolated"), TEXT("avoiding"), TEXT("migrating"),
			TEXT("returning"), TEXT("landed"), TEXT("emergency_landed"), TEXT("external") };
		const int32 I = (int32)S;
		return I >= 0 && I < UE_ARRAY_COUNT(N) ? N[I] : TEXT("unknown");
	}
	const TCHAR* ControlKey(EControl C) { return C == EControl::Api ? TEXT("api") : C == EControl::Manual ? TEXT("manual") : TEXT("auto"); }

	FVal Num(double V) { return MakeShared<FJsonValueNumber>(V); }
	FVal Vec(const FVector& V)
	{
		TArray<FVal> A;
		A.Add(Num(FMath::RoundToDouble(V.X * 1000) / 1000)); A.Add(Num(FMath::RoundToDouble(V.Y * 1000) / 1000)); A.Add(Num(FMath::RoundToDouble(V.Z * 1000) / 1000));
		return MakeShared<FJsonValueArray>(A);
	}
	FObj Cohesion(const FCohesion& C)
	{
		FObj O = MakeShared<FJsonObject>();
		O->SetNumberField(TEXT("motion"), C[0]); O->SetNumberField(TEXT("space"), C[1]);
		O->SetNumberField(TEXT("behavior"), C[0]); O->SetNumberField(TEXT("structure"), C[3]); O->SetNumberField(TEXT("self_organization"), C[4]);
		O->SetNumberField(TEXT("safety"), C[2]); O->SetNumberField(TEXT("topology"), C[3]);
		O->SetNumberField(TEXT("task_progress"), C[4]); O->SetNumberField(TEXT("overall"), C[5]);
		return O;
	}
	double GetNum(const FObj& P, const TCHAR* K, double Def)
	{
		double V;
		return P.IsValid() && P->TryGetNumberField(K, V) ? V : Def;
	}
	bool GetBool(const FObj& P, const TCHAR* K, bool Def)
	{
		bool V;
		return P.IsValid() && P->TryGetBoolField(K, V) ? V : Def;
	}
	FString JsonText(const FObj& O)
	{
		FString S;
		TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> W = TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&S);
		FJsonSerializer::Serialize(O.ToSharedRef(), W);
		return S;
	}

	struct FApiError { FString Msg; };
}

void ASwarmManager::InitApi()
{
	// 默认只监听本机；以 -SwarmApiAny 启动则监听所有网卡（局域网内其他电脑连接）
	const bool bAny = FParse::Param(FCommandLine::Get(), TEXT("SwarmApiAny"));
	const FIPv4Endpoint Ep(bAny ? FIPv4Address::Any : FIPv4Address(127, 0, 0, 1), ApiPort);
	ApiListener = FTcpSocketBuilder(TEXT("SwarmApi")).AsNonBlocking().AsReusable().BoundToEndpoint(Ep).Listening(8).Build();
	UE_LOG(LogTemp, Log, TEXT("SwarmSim API: tcp %s:%d %s"), bAny ? TEXT("0.0.0.0") : TEXT("127.0.0.1"), ApiPort, ApiListener ? TEXT("listening") : TEXT("FAILED"));
}

void ASwarmManager::CloseApi()
{
	ISocketSubsystem* SS = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
	for (FApiClient& C : ApiClients) if (C.Sock) { C.Sock->Close(); SS->DestroySocket(C.Sock); }
	ApiClients.Reset();
	if (ApiListener) { ApiListener->Close(); SS->DestroySocket(ApiListener); ApiListener = nullptr; }
}

void ASwarmManager::PumpApi()
{
	if (!ApiListener) return;
	ISocketSubsystem* SS = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);

	bool bPending = false;
	while (ApiListener->HasPendingConnection(bPending) && bPending && ApiClients.Num() < 16)
	{
		FSocket* S = ApiListener->Accept(TEXT("SwarmApiClient"));
		if (!S) break;
		S->SetNonBlocking(true);
		S->SetNoDelay(true);
		FApiClient C; C.Sock = S;
		ApiClients.Add(MoveTemp(C));
		Log(ESwarmEventKind::Info, FString::Printf(TEXT("API 客户端已连接（当前 %d 个）"), ApiClients.Num()));
	}

	for (int32 c = ApiClients.Num() - 1; c >= 0; --c)
	{
		FApiClient& C = ApiClients[c];
		bool bClosed = false;
		uint8 Buf[8192];
		for (int32 Guard = 0; Guard < 64; ++Guard)
		{
			int32 Read = 0;
			if (!C.Sock->Recv(Buf, sizeof(Buf), Read)) { bClosed = true; break; }
			if (Read <= 0) break;
			C.In.Append(Buf, Read);
		}

		// 逐行处理
		int32 Start = 0;
		for (int32 i = 0; i < C.In.Num(); ++i)
		{
			if (C.In[i] != '\n') continue;
			const int32 Len = i - Start;
			if (Len > 0)
			{
				FUTF8ToTCHAR Conv(reinterpret_cast<const ANSICHAR*>(C.In.GetData() + Start), Len);
				const FString Reply = HandleApi(FString(Conv.Length(), Conv.Get()).TrimStartAndEnd()) + TEXT("\n");
				FTCHARToUTF8 Utf8(*Reply);
				C.Out.Append(reinterpret_cast<const uint8*>(Utf8.Get()), Utf8.Length());
			}
			Start = i + 1;
		}
		if (Start > 0) C.In.RemoveAt(0, Start, EAllowShrinking::No);
		if (C.In.Num() > (1 << 20)) bClosed = true; // 防止异常客户端占满内存

		while (!bClosed && C.Out.Num() > 0)
		{
			int32 Sent = 0;
			if (!C.Sock->Send(C.Out.GetData(), C.Out.Num(), Sent)) { bClosed = true; break; }
			if (Sent <= 0) break;
			C.Out.RemoveAt(0, Sent, EAllowShrinking::No);
		}

		if (bClosed)
		{
			C.Sock->Close(); SS->DestroySocket(C.Sock);
			ApiClients.RemoveAt(c);
			Log(ESwarmEventKind::Info, FString::Printf(TEXT("API 客户端已断开（当前 %d 个）"), ApiClients.Num()));
		}
	}
}

FString ASwarmManager::HandleApi(const FString& Line)
{
	FObj Req;
	TSharedRef<TJsonReader<>> R = TJsonReaderFactory<>::Create(Line);
	FObj Resp = MakeShared<FJsonObject>();
	if (!FJsonSerializer::Deserialize(R, Req) || !Req.IsValid())
	{
		Resp->SetField(TEXT("id"), MakeShared<FJsonValueNull>());
		Resp->SetStringField(TEXT("error"), TEXT("invalid JSON"));
		return JsonText(Resp);
	}
	if (Req->HasField(TEXT("id"))) Resp->SetField(TEXT("id"), Req->TryGetField(TEXT("id")));
	const FString M = Req->GetStringField(TEXT("method"));
	const TSharedPtr<FJsonObject>* PP = nullptr;
	FObj P = Req->TryGetObjectField(TEXT("params"), PP) ? *PP : MakeShared<FJsonObject>();

	ApiLastCall = FPlatformTime::Seconds();
	static const TSet<FString> ReadOnly = { TEXT("ping"), TEXT("get_info"), TEXT("list_drones"), TEXT("get_state"), TEXT("get_all_states"),
		TEXT("get_metrics"), TEXT("get_tasks"), TEXT("save_screenshot"), TEXT("get_estimates") }; // set_wind 等均视为控制类
	if (!ReadOnly.Contains(M)) ++ApiCalls; // 仅控制类调用计数（界面据此自动收起启动设置面板）

	auto Fail = [&](const FString& Msg) { Resp->SetStringField(TEXT("error"), Msg); return JsonText(Resp); };
	auto Ok = [&](const FVal& V) { Resp->SetField(TEXT("result"), V); return JsonText(Resp); };
	auto OkObj = [&](const FObj& O) { return Ok(MakeShared<FJsonValueObject>(O)); };
	auto OkTrue = [&]() { return Ok(MakeShared<FJsonValueBoolean>(true)); };

	// 无人机编号：params.drone（0 起）或 params.name（如 "U03"）
	auto Drone = [&](int32& Out) -> bool
	{
		double D;
		FString N;
		if (P->TryGetNumberField(TEXT("drone"), D)) Out = (int32)D;
		else if (P->TryGetStringField(TEXT("name"), N)) Out = Uavs.IndexOfByPredicate([&](const FUavSim& U) { return U.Name == N; });
		else Out = Selected;
		return Uavs.IsValidIndex(Out);
	};

	auto StateOf = [&](int32 i)
	{
		const FUavSim& U = Uavs[i];
		FObj O = MakeShared<FJsonObject>();
		O->SetNumberField(TEXT("drone"), i);
		O->SetStringField(TEXT("name"), U.Name);
		O->SetStringField(TEXT("role"), RoleKey(U.Role));
		O->SetNumberField(TEXT("group"), U.Group);
		O->SetBoolField(TEXT("head"), U.bHead);
		O->SetStringField(TEXT("control"), ControlKey(U.Control));
		O->SetStringField(TEXT("state"), StateKey(U.Shown()));
		O->SetField(TEXT("position"), Vec(ToLab(FVector(U.Pos.X, U.Pos.Y, U.Pos.Z - GroundZ(U.Pos.X, U.Pos.Y)))));
		const FVector V = U.Control == EControl::Auto ? FVector(FMath::Cos(U.Course) * U.Speed, FMath::Sin(U.Course) * U.Speed, U.ClimbRate) : U.QVel;
		O->SetField(TEXT("velocity"), Vec(V * SwarmLab::LenScale * SwarmLab::SimPerLab));
		O->SetNumberField(TEXT("yaw"), FMath::RoundToDouble(FMath::RadiansToDegrees(U.Heading) * 10) / 10);
		O->SetNumberField(TEXT("battery"), FMath::RoundToDouble(U.Battery * 1000) / 1000);
		O->SetNumberField(TEXT("payload"), U.Payload);
		O->SetBoolField(TEXT("landed"), !U.IsAirborne());
		O->SetBoolField(TEXT("arrived"), U.Control == EControl::Auto ? true : U.bArrived);
		O->SetStringField(TEXT("strategy"), U.Strategy == EStrategy::Cooperate ? TEXT("cooperate") : TEXT("defect"));
		O->SetNumberField(TEXT("neighbors"), U.Neighbors.Num());
		int32 KnownTaskCount = 0, KnownHazardCount = 0;
		for (uint8 K : U.KnownSites) KnownTaskCount += K != 0;
		for (uint8 K : U.KnownHazards) KnownHazardCount += K != 0;
		O->SetNumberField(TEXT("known_task_hypotheses"), KnownTaskCount);
		O->SetNumberField(TEXT("known_hazard_hypotheses"), KnownHazardCount);
		O->SetNumberField(TEXT("estimated_capability"), U.Est[5]);
		O->SetBoolField(TEXT("actuator_fault"), U.bActuatorFault);
		O->SetBoolField(TEXT("comm_fault"), U.bCommFault);

		// 物理模型遥测（API 坐标：x 前、y 右、z 上；滚转右倾为正、俯仰抬头为正、偏航同 yaw）
		const FQuadBody& B = U.Body;
		const FQuadParams& Ph = U.Phys;
		auto Api = [](const FVector& Pv) { return FVector(Pv.X, -Pv.Y, Pv.Z); };
		auto R3 = [](double V, double K = 1000.0) { return FMath::RoundToDouble(V * K) / K; };
		FObj D = MakeShared<FJsonObject>();
		const FVector E = SwarmQuad::Euler(B.Q);
		FObj Att = MakeShared<FJsonObject>();
		Att->SetNumberField(TEXT("roll"), R3(FMath::RadiansToDegrees(E.X), 10));
		Att->SetNumberField(TEXT("pitch"), R3(-FMath::RadiansToDegrees(E.Y), 10));
		Att->SetNumberField(TEXT("yaw"), R3(-FMath::RadiansToDegrees(E.Z), 10));
		D->SetObjectField(TEXT("attitude_deg"), Att);
		D->SetField(TEXT("angular_rate_dps"), Vec(FVector(FMath::RadiansToDegrees(B.W.X), -FMath::RadiansToDegrees(B.W.Y), -FMath::RadiansToDegrees(B.W.Z))));
		D->SetNumberField(TEXT("mass_kg"), R3(Ph.Mass));
		TArray<FVal> Rpm, Thr;
		for (int32 k = 0; k < 4; ++k) { Rpm.Add(Num(FMath::RoundToDouble(B.Om[k] * 60.0 / (2 * PI)))); Thr.Add(Num(R3(B.T[k]))); }
		D->SetArrayField(TEXT("motor_rpm"), Rpm);
		D->SetArrayField(TEXT("motor_thrust_n"), Thr);
		D->SetNumberField(TEXT("thrust_n"), R3(B.ThrustTotal));
		D->SetNumberField(TEXT("thrust_to_weight_max"), R3(Ph.MaxThrust() * FMath::Square(FMath::Clamp(B.Voltage / Ph.VFull, 0.5, 1.0)) / (Ph.Mass * 9.81), 100));
		D->SetNumberField(TEXT("ground_effect"), R3(B.GroundEffect));
		D->SetNumberField(TEXT("downwash_mps"), R3(B.DownwashW));
		D->SetStringField(TEXT("downwash_from"), Uavs.IsValidIndex(B.DownwashFrom) ? Uavs[B.DownwashFrom].Name : TEXT(""));
		D->SetField(TEXT("wind_mps"), Vec(Api(B.Wind)));
		D->SetNumberField(TEXT("airspeed_mps"), R3(B.AirVel.Size()));
		D->SetField(TEXT("drag_n"), Vec(Api(B.Drag)));
		D->SetNumberField(TEXT("battery_voltage"), R3(B.Voltage, 100));
		D->SetNumberField(TEXT("battery_current_a"), R3(B.Current, 100));
		D->SetNumberField(TEXT("power_w"), R3(B.Power, 10));
		D->SetBoolField(TEXT("motor_saturated"), B.bSaturated);
		D->SetNumberField(TEXT("position_error_m"), R3(B.TrackErr));
		D->SetNumberField(TEXT("velocity_error_mps"), R3(B.VelErr));
		D->SetBoolField(TEXT("on_ground"), B.bOnGround);
		O->SetObjectField(TEXT("dynamics"), D);
		return O;
	};

	int32 Id = -1;

	if (M == TEXT("ping")) return Ok(MakeShared<FJsonValueString>(TEXT("pong")));

	if (M == TEXT("get_info"))
	{
		FObj O = MakeShared<FJsonObject>();
		O->SetStringField(TEXT("sim"), TEXT("SwarmSim indoor flight lab"));
		O->SetNumberField(TEXT("api_version"), 1);
		O->SetNumberField(TEXT("fleet_size"), FleetSize);
		O->SetNumberField(TEXT("num_drones"), Uavs.Num());
		O->SetNumberField(TEXT("num_groups"), NumGroups);
		O->SetNumberField(TEXT("min_fleet"), MinFleet);
		O->SetNumberField(TEXT("max_fleet"), MaxFleet);
		O->SetNumberField(TEXT("arena_half_m"), SwarmLab::Len(ASwarmTerrain::NetHalf));
		O->SetNumberField(TEXT("ceiling_m"), SwarmLab::Len(ASwarmTerrain::NetHeight));
		O->SetField(TEXT("base"), Vec(ToLab(BasePosM())));
		O->SetNumberField(TEXT("max_speed_mps"), 1.5);
		O->SetNumberField(TEXT("max_climb_mps"), 0.8);
		O->SetField(TEXT("ambient_wind_mps"), Vec(AmbientWindLab));
		O->SetNumberField(TEXT("physics_rate_hz"), SwarmLab::SimPerLab * 60.0);
		O->SetNumberField(TEXT("time"), SwarmLab::Time(SimTime));
		O->SetNumberField(TEXT("time_scale"), TimeScale);
		O->SetBoolField(TEXT("paused"), bPaused);
		O->SetNumberField(TEXT("run"), RunIndex);
		return OkObj(O);
	}

	if (M == TEXT("set_drone_count") || M == TEXT("reset"))
	{
		const int32 N = (int32)GetNum(P, TEXT("n"), FleetSize);
		const bool bReset = M == TEXT("reset") || GetBool(P, TEXT("reset"), true);
		double Seed;
		if (P->TryGetNumberField(TEXT("seed"), Seed)) PendingSeed = FMath::Max(0, (int32)Seed); // 固定随机种子，便于重复实验
		SetFleetSize(N, bReset);
		Log(ESwarmEventKind::Info, FString::Printf(TEXT("API：机队规模设为 %d 架%s"), FleetSize, bReset ? TEXT("，重新开始实验") : TEXT("（下一轮生效）")));
		FObj O = MakeShared<FJsonObject>();
		O->SetNumberField(TEXT("fleet_size"), FleetSize);
		O->SetNumberField(TEXT("num_drones"), Uavs.Num());
		O->SetNumberField(TEXT("seed"), CurrentSeed);
		return OkObj(O);
	}

	if (M == TEXT("list_drones") || M == TEXT("get_all_states"))
	{
		TArray<FVal> A;
		for (int32 i = 0; i < Uavs.Num(); ++i) A.Add(MakeShared<FJsonValueObject>(StateOf(i)));
		return Ok(MakeShared<FJsonValueArray>(A));
	}

	if (M == TEXT("get_state"))
	{
		if (!Drone(Id)) return Fail(TEXT("unknown drone"));
		return OkObj(StateOf(Id));
	}

	if (M == TEXT("enable_api_control") || M == TEXT("set_control"))
	{
		if (!Drone(Id)) return Fail(TEXT("unknown drone"));
		EControl C = EControl::Api;
		FString Mode;
		if (P->TryGetStringField(TEXT("mode"), Mode)) C = Mode == TEXT("auto") ? EControl::Auto : Mode == TEXT("manual") ? EControl::Manual : EControl::Api;
		else if (!GetBool(P, TEXT("enable"), true)) C = EControl::Auto;
		if (!SetControl(Id, C)) return Fail(TEXT("drone cannot switch control now (emergency landed?)"));
		return OkTrue();
	}

	if (M == TEXT("takeoff"))
	{
		if (!Drone(Id)) return Fail(TEXT("unknown drone"));
		return CmdTakeoff(Id, GetNum(P, TEXT("altitude"), 1.0)) ? OkTrue() : Fail(TEXT("takeoff rejected"));
	}
	if (M == TEXT("land"))
	{
		if (!Drone(Id)) return Fail(TEXT("unknown drone"));
		return CmdLand(Id) ? OkTrue() : Fail(TEXT("land rejected"));
	}
	if (M == TEXT("hover"))
	{
		if (!Drone(Id)) return Fail(TEXT("unknown drone"));
		return CmdHover(Id) ? OkTrue() : Fail(TEXT("hover rejected"));
	}
	if (M == TEXT("move_to_position"))
	{
		if (!Drone(Id)) return Fail(TEXT("unknown drone"));
		const FUavSim& U = Uavs[Id];
		const FVector Cur = ToLab(U.Pos);
		const FVector Target(GetNum(P, TEXT("x"), Cur.X), GetNum(P, TEXT("y"), Cur.Y), GetNum(P, TEXT("z"), Cur.Z));
		double Yaw = 0;
		const bool bYaw = P->TryGetNumberField(TEXT("yaw"), Yaw);
		return CmdMoveTo(Id, Target, GetNum(P, TEXT("speed"), 0.8), Yaw, bYaw) ? OkTrue() : Fail(TEXT("move rejected"));
	}
	if (M == TEXT("move_by_velocity"))
	{
		if (!Drone(Id)) return Fail(TEXT("unknown drone"));
		const FVector V(GetNum(P, TEXT("vx"), 0), GetNum(P, TEXT("vy"), 0), GetNum(P, TEXT("vz"), 0));
		return CmdVelocity(Id, V, GetNum(P, TEXT("duration"), 1.0), GetNum(P, TEXT("yaw_rate"), 0)) ? OkTrue() : Fail(TEXT("velocity rejected"));
	}
	if (M == TEXT("move_by_attitude"))
	{
		// 姿态模式：滚转 / 俯仰角（度）+ 偏航角速度（度/秒）+ 高度保持 z（米），持续 duration 秒后悬停
		if (!Drone(Id)) return Fail(TEXT("unknown drone"));
		const double Z = GetNum(P, TEXT("z"), ToLab(Uavs[Id].Pos).Z);
		return CmdAttitude(Id, GetNum(P, TEXT("roll"), 0), GetNum(P, TEXT("pitch"), 0), GetNum(P, TEXT("yaw_rate"), 0), Z, GetNum(P, TEXT("duration"), 1.0))
			? OkTrue() : Fail(TEXT("attitude rejected"));
	}
	if (M == TEXT("set_wind"))
	{
		// 环境气流（如风扇），实验室坐标 m/s，各分量限幅 ±3
		AmbientWindLab = FVector(FMath::Clamp(GetNum(P, TEXT("x"), 0), -3.0, 3.0), FMath::Clamp(GetNum(P, TEXT("y"), 0), -3.0, 3.0), FMath::Clamp(GetNum(P, TEXT("z"), 0), -1.0, 1.0));
		Log(ESwarmEventKind::Hazard, FString::Printf(TEXT("外部指令：环境气流设为 (%.2f, %.2f, %.2f) m/s"), AmbientWindLab.X, AmbientWindLab.Y, AmbientWindLab.Z));
		return Ok(Vec(AmbientWindLab));
	}
	if (M == TEXT("rotate_to_yaw"))
	{
		if (!Drone(Id)) return Fail(TEXT("unknown drone"));
		return CmdYaw(Id, GetNum(P, TEXT("yaw"), 0)) ? OkTrue() : Fail(TEXT("yaw rejected"));
	}

	if (M == TEXT("get_metrics"))
	{
		FObj O = MakeShared<FJsonObject>();
		O->SetNumberField(TEXT("time"), SwarmLab::Time(SimTime));
		O->SetStringField(TEXT("phase"), PhaseText());
		O->SetObjectField(TEXT("truth"), Cohesion(Truth));
		O->SetObjectField(TEXT("estimate_mean"), Cohesion(EstMean));
		O->SetObjectField(TEXT("estimate_min"), Cohesion(EstMin));
		O->SetObjectField(TEXT("estimate_max"), Cohesion(EstMax));
		O->SetNumberField(TEXT("estimate_rmse"), EstRmse);
		O->SetNumberField(TEXT("lambda2"), Lambda2);
		O->SetNumberField(TEXT("giant_component"), GiantSize);
		O->SetNumberField(TEXT("linked_to_ground"), BaseLinked);
		O->SetNumberField(TEXT("cooperation_ratio"), CoopHist.Num() ? CoopHist.Last() : 0.0);
		O->SetNumberField(TEXT("tasks_done"), KitsDelivered);
		O->SetNumberField(TEXT("tasks_total"), KitsDemand);
		O->SetNumberField(TEXT("migrations"), Migrations);
		O->SetNumberField(TEXT("head_changes"), HeadChangesTotal);
		O->SetNumberField(TEXT("information_coverage"), InformationCoverage);
		O->SetNumberField(TEXT("information_disagreement"), InformationDisagreement);
		TArray<FVal> Branches;
		for (const FScenarioForecast& B : ForecastBranches)
		{
			FObj Branch = MakeShared<FJsonObject>();
			Branch->SetStringField(TEXT("name"), B.Name);
			Branch->SetNumberField(TEXT("probability"), B.Probability);
			Branch->SetNumberField(TEXT("predicted_sci"), B.PredictedSci);
			Branch->SetNumberField(TEXT("predicted_task_progress"), B.PredictedTask);
			Branches.Add(MakeShared<FJsonValueObject>(Branch));
		}
		O->SetArrayField(TEXT("forecast_branches"), Branches);
		O->SetBoolField(TEXT("complete"), bMissionComplete);
		return OkObj(O);
	}

	if (M == TEXT("get_tasks"))
	{
		TArray<FVal> A;
		for (int32 s = 0; s < Sites.Num(); ++s)
		{
			const FSite& St = Sites[s];
			const bool bKnownToStation = BaseKnownSites.IsValidIndex(s) && BaseKnownSites[s];
			FObj O = MakeShared<FJsonObject>();
			O->SetNumberField(TEXT("task"), s);
			O->SetBoolField(TEXT("active"), bKnownToStation);
			O->SetBoolField(TEXT("known"), bKnownToStation);
			if (bKnownToStation)
			{
				O->SetField(TEXT("position"), Vec(ToLab(St.Pos)));
				O->SetNumberField(TEXT("demand"), St.Demand);
				O->SetNumberField(TEXT("done"), St.Delivered);
				O->SetNumberField(TEXT("in_progress"), St.Inflight);
			}
			A.Add(MakeShared<FJsonValueObject>(O));
		}
		return Ok(MakeShared<FJsonValueArray>(A));
	}

	if (M == TEXT("schedule_event"))
	{
		const FString Ty = P->GetStringField(TEXT("type"));
		EInject K;
		if (Ty == TEXT("airflow") || Ty == TEXT("storm")) K = EInject::Storm;
		else if (Ty == TEXT("interference")) K = EInject::Interference;
		else if (Ty == TEXT("actuator_fault")) K = EInject::ActuatorFault;
		else if (Ty == TEXT("comm_fault")) K = EInject::CommFault;
		else if (Ty == TEXT("new_task")) K = EInject::NewSite;
		else if (Ty == TEXT("random")) K = EInject::Random;
		else if (Ty == TEXT("compound_fault")) K = EInject::CompoundFault;
		else return Fail(TEXT("unknown event type"));
		const double Te = GetNum(P, TEXT("t"), 0);
		int32 At = ScheduledEvents.Num();
		for (int32 k = 0; k < ScheduledEvents.Num(); ++k) if (ScheduledEvents[k].Key > Te) { At = k; break; }
		ScheduledEvents.Insert(TPair<double, EInject>(Te, K), At);
		return OkTrue();
	}

	if (M == TEXT("fired_events"))
	{
		TArray<TSharedPtr<FJsonValue>> A;
		for (double t : FiredEventTimes) A.Add(MakeShared<FJsonValueNumber>(t));
		return Ok(MakeShared<FJsonValueArray>(A));
	}

	if (M == TEXT("inject_event"))
	{
		const FString Ty = P->GetStringField(TEXT("type"));
		EInject K;
		if (Ty == TEXT("airflow") || Ty == TEXT("storm")) K = EInject::Storm;
		else if (Ty == TEXT("interference")) K = EInject::Interference;
		else if (Ty == TEXT("actuator_fault")) K = EInject::ActuatorFault;
		else if (Ty == TEXT("comm_fault")) K = EInject::CommFault;
		else if (Ty == TEXT("new_task")) K = EInject::NewSite;
		else if (Ty == TEXT("random")) K = EInject::Random;
		else if (Ty == TEXT("compound_fault")) K = EInject::CompoundFault;
		else return Fail(TEXT("type must be airflow / interference / actuator_fault / comm_fault / new_task / random / compound_fault"));
		double X, Y;
		if (P->TryGetNumberField(TEXT("x"), X) && P->TryGetNumberField(TEXT("y"), Y))
		{
			FVector W = FromLab(FVector(X, Y, 0));
			W.Z = GroundZ(W.X, W.Y);
			InjectEvent(K, &W);
		}
		else InjectEvent(K);
		return OkTrue();
	}

	if (M == TEXT("set_time_scale")) { SetTimeScale((float)GetNum(P, TEXT("value"), 1), 64.f); return Ok(Num(TimeScale)); }

	// ---- 研究内容三：分布式群聚能力估计实验接口 ----
	if (M == TEXT("set_comm_scale"))
	{
		EstBank.CommScale = FMath::Clamp((float)GetNum(P, TEXT("value"), 1), 0.f, 1.f); // 只作用于估计器数据包
		return Ok(Num(EstBank.CommScale));
	}
	if (M == TEXT("set_loss_model"))
	{
		// model：0 独立 Bernoulli；1 Gilbert–Elliott 突发丢包（g2b / b2g：每轮转移概率，bad：坏状态送达倍率）
		EstBank.LossModel = FMath::Clamp((int32)GetNum(P, TEXT("model"), 0), 0, 1);
		EstBank.GeG2B = FMath::Clamp((float)GetNum(P, TEXT("g2b"), 0.02), 0.f, 1.f);
		EstBank.GeB2G = FMath::Clamp((float)GetNum(P, TEXT("b2g"), 0.1), 0.f, 1.f);
		EstBank.GeBad = FMath::Clamp((float)GetNum(P, TEXT("bad"), 0.1), 0.f, 1.f);
		return Ok(Num(EstBank.LossModel));
	}
	if (M == TEXT("set_groups"))
	{
		GroupOverride = FMath::Clamp((int32)GetNum(P, TEXT("value"), 0), 0, 8); // 子群数（0：按规模自动），下一次重置生效
		return Ok(Num(GroupOverride));
	}

	if (M == TEXT("set_range_scale"))
	{
		CommRangeScale = FMath::Clamp(GetNum(P, TEXT("value"), 1), 0.2, 3.0); // UAV 间通信半径倍率（影响集群行为与估计器）
		return Ok(Num(CommRangeScale));
	}
	if (M == TEXT("set_size_loss"))
	{
		EstBank.SizeBer = FMath::Clamp((float)GetNum(P, TEXT("ber"), 0), 0.f, 0.01f); // 0 关闭
		return Ok(Num(EstBank.SizeBer));
	}
	if (M == TEXT("set_mac"))
	{
		// 信道争用模型（第四轮）：rate 物理层速率 bit/s（0 关闭），mtu 每帧最大载荷字节，hdr 每帧开销字节
		EstBank.MacRate = FMath::Max(0.f, (float)GetNum(P, TEXT("rate"), 0));
		EstBank.MacMtu = FMath::Clamp((int32)GetNum(P, TEXT("mtu"), 250), 16, 65535);
		EstBank.MacHdr = FMath::Clamp((int32)GetNum(P, TEXT("hdr"), 30), 0, 1000);
		return Ok(Num(EstBank.MacRate));
	}
	if (M == TEXT("est_log"))
	{
		if (GetBool(P, TEXT("stop"), false)) { EstBank.StopLog(); return OkTrue(); }
		FString Dir, Tag;
		if (!P->TryGetStringField(TEXT("dir"), Dir) || Dir.IsEmpty()) Dir = FPaths::ProjectSavedDir() / TEXT("EstLogs");
		if (FPaths::IsRelative(Dir)) Dir = FPaths::ProjectDir() / Dir;
		Dir = FPaths::ConvertRelativePathToFull(Dir);
		if (!P->TryGetStringField(TEXT("tag"), Tag) || Tag.IsEmpty()) Tag = FString::Printf(TEXT("seed%d"), CurrentSeed);
		if (!EstBank.StartLog(Dir, Tag)) return Fail(TEXT("cannot open log files in ") + Dir);
		return Ok(MakeShared<FJsonValueString>(Dir / Tag));
	}
	if (M == TEXT("set_calibration"))
	{
		const TArray<FVal>* Th = nullptr; const TArray<FVal>* Qs = nullptr;
		if (P->TryGetArrayField(TEXT("theta"), Th) && Th->Num() == 6)
			for (int32 m = 0; m < 6; ++m)
			{
				const TArray<FVal>& Row = (*Th)[m]->AsArray();
				for (int32 k = 0; k < 7 && k < Row.Num(); ++k) EstBank.Calib.Theta[m][k] = (float)Row[k]->AsNumber();
			}
		if (P->TryGetArrayField(TEXT("q"), Qs) && Qs->Num() == 6)
			for (int32 m = 0; m < 6; ++m) EstBank.Calib.Q[m] = (float)(*Qs)[m]->AsNumber();
		return OkTrue();
	}
	if (M == TEXT("get_estimates"))
	{
		auto Arr6 = [](const float* V) { TArray<FVal> A; for (int32 m = 0; m < 6; ++m) A.Add(Num(V[m])); return MakeShared<FJsonValueArray>(A); };
		FObj O = MakeShared<FJsonObject>();
		O->SetNumberField(TEXT("sim_time"), EstBank.T);
		O->SetNumberField(TEXT("seed"), CurrentSeed);
		O->SetNumberField(TEXT("comm_scale"), EstBank.CommScale);
		O->SetField(TEXT("truth"), Arr6(EstBank.Truth.V));
		TArray<FVal> Ms;
		for (int32 e = 0; e < EstBank.Methods.Num(); ++e)
		{
			const FEstSummary& S = EstBank.Summary[e];
			FObj Mo = MakeShared<FJsonObject>();
			Mo->SetStringField(TEXT("name"), EstBank.Methods[e]->Name);
			Mo->SetNumberField(TEXT("n"), S.N);
			Mo->SetField(TEXT("mae"), Arr6(S.Mae)); Mo->SetField(TEXT("bias"), Arr6(S.Bias)); Mo->SetField(TEXT("max_err"), Arr6(S.MaxE));
			Mo->SetField(TEXT("coverage"), Arr6(S.Cover)); Mo->SetField(TEXT("width"), Arr6(S.Width));
			Ms.Add(MakeShared<FJsonValueObject>(Mo));
		}
		O->SetArrayField(TEXT("methods"), Ms);
		FString Want;
		if (P->TryGetStringField(TEXT("estimator"), Want))
		{
			const int32 e = EstBank.Find(Want);
			if (e < 0) return Fail(TEXT("unknown estimator ") + Want);
			TArray<FVal> Ns;
			const FSwarmEstimator& E = *EstBank.Methods[e];
			for (int32 i = 0; i < E.Out.Num(); ++i)
			{
				const FEstNodeOut& Nd = E.Out[i];
				if (!Nd.bValid) continue;
				FObj Mo = MakeShared<FJsonObject>();
				Mo->SetNumberField(TEXT("drone"), i);
				Mo->SetField(TEXT("est"), Arr6(Nd.Est)); Mo->SetField(TEXT("lo"), Arr6(Nd.Lo)); Mo->SetField(TEXT("hi"), Arr6(Nd.Hi)); Mo->SetField(TEXT("features"), Arr6(Nd.Feat));
				{ TArray<FVal> Dg; for (int32 k = 0; k < 4; ++k) Dg.Add(Num(Nd.Dbg[k])); Mo->SetArrayField(TEXT("debug"), Dg); }
				Ns.Add(MakeShared<FJsonValueObject>(Mo));
			}
			O->SetArrayField(TEXT("nodes"), Ns);
		}
		return OkObj(O);
	}
	if (M == TEXT("pause")) { bPaused = GetBool(P, TEXT("value"), true); return OkTrue(); }
	if (M == TEXT("set_camera"))
	{
		const int32 Mode = (int32)GetNum(P, TEXT("mode"), 1);
		if (Mode < 1 || Mode > 8) return Fail(TEXT("mode must be 1..8"));
		PendingCamMode = Mode;
		return OkTrue();
	}
	if (M == TEXT("select"))
	{
		if (!Drone(Id)) return Fail(TEXT("unknown drone"));
		SelectUav(Id);
		return OkTrue();
	}

	if (M == TEXT("save_screenshot"))
	{
		// 保存当前画面（含界面）为 PNG；默认路径 Saved/Shots/api_<时间>.png
		FString Path;
		if (!P->TryGetStringField(TEXT("path"), Path) || Path.IsEmpty())
			Path = FPaths::ProjectSavedDir() / TEXT("Shots") / FString::Printf(TEXT("api_%s.png"), *FDateTime::Now().ToString(TEXT("%Y%m%d_%H%M%S")));
		if (FPaths::IsRelative(Path)) Path = FPaths::ProjectDir() / Path; // 相对路径以工程目录为基准
		Path = FPaths::ConvertRelativePathToFull(Path);
		FScreenshotRequest::RequestScreenshot(Path, GetBool(P, TEXT("ui"), true), false);
		return Ok(MakeShared<FJsonValueString>(Path));
	}

	return Fail(FString::Printf(TEXT("unknown method '%s'"), *M));
}
