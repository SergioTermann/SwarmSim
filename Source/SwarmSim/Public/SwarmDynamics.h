#pragma once

#include "CoreMinimal.h"

/**
 * 微型四旋翼刚体动力学与空气动力学模型（实验室 SI 单位：m、s、kg、N、rad）。
 *
 * 坐标系：物理计算使用右手系——世界系 ENU（x 前、y 左、z 上），机体系 FLU。
 * 仿真/引擎坐标（x 前、y 右、z 上，左手系）与之仅差 y 轴取反，换算见 SwarmQuad::ToPhys / FromPhys。
 *
 * 模型组成：
 *  - 6 自由度刚体（四元数姿态，欧拉刚体方程，含旋翼陀螺力矩）
 *  - 4 个电机一阶动态 + 转速饱和（随电池电压下降而降低），旋翼推力 T = kT·ω²、反扭矩 Q = kQ·ω²
 *  - 空气动力：旋翼诱导阻力（桨叶挥舞，正比于转速和与机体平面内相对气流）、机身寄生阻力（随姿态变化的迎风面积）、
 *    多旋翼地面效应（Sanchez-Cuevas 2017，含相邻旋翼与机身项）、上方飞行器下洗气流（圆射流扩散模型，降低推力并施加向下气流）
 *  - 风场：环境气流（可设置）+ 气流扰动区涡旋 + 一阶 Gauss–Markov 湍流（Dryden 简化）
 *  - 电池：2S 锂电开路电压–SOC 曲线、内阻压降、电调/电机效率，按实际电功率放电
 *  - 飞控：位置/速度环（PI，倾角限幅）→ 推力矢量与期望姿态 → 四元数姿态环 → 角速度环（PI）→ 控制分配（偏航优先级最低）
 */

struct FQuadParams
{
	double Mass = 0.13;                    // kg
	double Arm = 0.063;                    // 电机到中心距离 m（X 型）
	double PropR = 0.030;                  // 桨半径 m（约 2.4 英寸）
	FVector Inertia = FVector(1.4e-4, 1.4e-4, 2.4e-4); // kg·m²
	double RotorJ = 1.5e-7;                // 旋翼+转子转动惯量 kg·m²
	double kT = 4.73e-8;                   // 推力系数 N/(rad/s)²
	double kQ = 2.77e-10;                  // 反扭矩系数 N·m/(rad/s)²
	double WMax = 4190.0;                  // 满电空载最高转速 rad/s（约 40000 rpm）
	double TauM = 0.02;                    // 电机时间常数 s
	double kD = 5.0e-6;                    // 旋翼诱导阻力系数 N/(m/s)/(rad/s)
	double Cd = 1.0;                       // 机身阻力系数
	double ATop = 0.0045, ASide = 0.0022;  // 机身俯视 / 侧视迎风面积 m²
	double GearH = 0.02;                   // 起落架高度（机体参考点离地）m
	double RotorH = 0.009;                 // 桨盘高于机体参考点 m
	double BattCap = 0.30 * 3600.0;        // 电池容量 A·s（2S 300 mAh）
	double RInt = 0.12;                    // 电池内阻 Ω
	double VFull = 8.4;                    // 满电电压 V
	double EtaElec = 0.65;                 // 电调 + 电机效率
	double PAvionics = 1.5;                // 飞控 / 通信 / 载荷功耗 W
	double MaxTilt = FMath::DegreesToRadians(35.0);
	double MaxRateRP = FMath::DegreesToRadians(300.0), MaxRateY = FMath::DegreesToRadians(150.0);

	double DiskArea() const { return 4.0 * PI * PropR * PropR; }
	double HoverThrust() const { return Mass * 9.81; }
	double MaxThrust() const { return 4.0 * kT * WMax * WMax; }
};

/** 飞控设定点 */
struct FQuadSetpoint
{
	enum class EMode : uint8 { Idle, Trajectory, Position, Velocity, Attitude };
	EMode Mode = EMode::Idle;
	FVector P = FVector::ZeroVector;       // 位置（Trajectory / Position；Attitude 模式只用 z）
	FVector V = FVector::ZeroVector;       // 速度前馈 / 速度设定
	double VMaxXY = 1.5, VMaxZ = 0.8;      // Position 模式限速
	double Roll = 0, Pitch = 0;            // Attitude 模式（物理系 FLU 欧拉角）
	bool bYawRate = false;
	double Yaw = 0, YawRate = 0;           // 物理系偏航角（逆时针为正）/ 偏航角速度
	double YawTorqueDist = 0;              // 偏航扰动力矩（执行器偏置故障）N·m
};

struct FQuadBody
{
	FVector P = FVector::ZeroVector;       // 位置（ENU）
	FVector V = FVector::ZeroVector;       // 速度（ENU）
	FQuat Q = FQuat::Identity;             // 机体→世界（Hamilton 四元数，右手系）
	FVector W = FVector::ZeroVector;       // 机体角速度（FLU）
	double Om[4] = { 0, 0, 0, 0 };         // 电机转速 rad/s
	double Eta[4] = { 1, 1, 1, 1 };        // 电机效能（故障时降低）
	FVector VelInt = FVector::ZeroVector;  // 速度环积分
	FVector RateInt = FVector::ZeroVector; // 角速度环积分
	FVector Gust = FVector::ZeroVector;    // 湍流状态
	bool bInit = false;

	// ---- 遥测 ----
	double T[4] = { 0, 0, 0, 0 };          // 各旋翼实际推力 N
	double ThrustTotal = 0;
	double ThrustCmd = 0;
	double GroundEffect = 1.0;             // 地面效应推力系数
	double DownwashW = 0;                  // 来自上方飞行器的下洗速度 m/s
	int32 DownwashFrom = -1;
	double DownwashFactor = 1.0;           // 下洗导致的推力系数
	FVector Wind = FVector::ZeroVector;    // 机体处风速（含湍流、下洗）
	FVector AirVel = FVector::ZeroVector;  // 相对气流速度 v - w
	FVector Drag = FVector::ZeroVector;    // 气动阻力合力 N
	double Voltage = 8.4, Current = 0, Power = 0; // 电池端电压 / 电流 / 电功率
	double InducedVel = 0;                 // 悬停诱导速度 v_h
	bool bOnGround = true;
	bool bSaturated = false;               // 电机饱和（控制分配降级）
	double TrackErr = 0;                   // 位置误差 m（Position / Attitude 模式）
	double VelErr = 0;                     // 速度跟踪误差 m/s
	FVector AccCmd = FVector::ZeroVector;
};

namespace SwarmQuad
{
	// 仿真坐标（仿真米）↔ 物理坐标（实验室米，ENU）
	FVector ToPhys(const FVector& SimM);
	FVector FromPhys(const FVector& PhysM);
	FVector VelToPhys(const FVector& SimMps);
	FVector VelFromPhys(const FVector& PhysMps);

	/** 由角色、剩余载荷与个体编号（制造差异）生成物理参数 */
	FQuadParams MakeParams(int32 RoleIndex, int32 Payload, int32 Id);

	/** 在地面 / 给定位置初始化 */
	void Init(FQuadBody& B, const FQuadParams& P, const FVector& PosPhys, double Yaw);

	/** 地面静止（充电 / 停放）：电机怠速降转，姿态水平 */
	void RestOnGround(FQuadBody& B, const FQuadParams& P, const FVector& PosPhys, double Yaw, double Dt);

	/**
	 * 一个物理步：飞控 + 电机 + 空气动力 + 刚体积分 + 电池。
	 * WindAmb：机体处环境风（含扰动区涡旋，不含湍流）；Turb：湍流强度 σ（m/s）与相关时间 τ；
	 * Soc：电池荷电状态（输入输出）；Rand3：三维标准正态随机数（湍流激励）。
	 */
	void Step(FQuadBody& B, const FQuadParams& P, const FQuadSetpoint& S, const FVector& WindAmb, double TurbSigma, double TurbTau,
		const FVector& Rand3, double& Soc, double Dt);

	/** 物理姿态 → 引擎旋转（用于显示） */
	FRotator ToRotator(const FQuat& Q);
	/** 物理姿态欧拉角（FLU：滚转、俯仰、偏航） */
	FVector Euler(const FQuat& Q);

	/** 电机在机体系中的位置（x, y）与转向（+1 逆时针）。顺序同 PX4 Quad-X：右前、左后、左前、右后 */
	FVector2D MotorPos(const FQuadParams& P, int32 i);
	int32 MotorSpin(int32 i);
}
