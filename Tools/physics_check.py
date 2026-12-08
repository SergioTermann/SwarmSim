"""物理模型检查：悬停推力 / 功率、地面效应、抗风姿态、姿态指令方向、下洗、集群跟踪误差（python3 Tools/physics_check.py）。"""

import math
import statistics
import sys
import time

from swarm_api import SwarmClient

fails = 0


def check(cond, msg):
    global fails
    print(("  OK   " if cond else "  FAIL ") + msg)
    fails += 0 if cond else 1


def settle(c, d, s=3.0):
    time.sleep(s)
    return c.get_state(d)


def main():
    c = None
    for _ in range(120):
        try:
            c = SwarmClient(); break
        except OSError:
            time.sleep(2)
    time.sleep(6)
    c.set_drone_count(8)
    c.set_time_scale(1)
    time.sleep(12)
    ds = c.list_drones()
    ds = sorted(c.get_all_states(), key=lambda d: -d["battery"])   # 选电量最高的两架
    a, b = ds[0]["drone"], ds[1]["drone"]
    c.select(a); c.set_camera(3)

    # 1. 悬停
    c.enable_api_control(a)
    st = c.get_state(a)
    if st["landed"]:
        c.takeoff(a, 1.0).join()
    c.move_to_position(a, 0, 0, 1.0, speed=1.2).join()
    st = settle(c, a, 3)
    dy = st["dynamics"]
    w = dy["mass_kg"] * 9.81
    check(abs(dy["thrust_n"] - w) / w < 0.06, f"悬停推力 {dy['thrust_n']:.3f} N vs 重力 {w:.3f} N（质量 {dy['mass_kg']*1000:.0f} g）")
    rpm = statistics.mean(dy["motor_rpm"])
    check(20000 < rpm < 32000, f"悬停转速 {rpm:.0f} rpm，功率 {dy['power_w']:.1f} W，电流 {dy['battery_current_a']:.2f} A，电压 {dy['battery_voltage']:.2f} V")
    print(f"       估算悬停续航 ≈ {0.30 * 3600 / max(dy['battery_current_a'], 0.1) / 60:.1f} min（300 mAh）")
    check(abs(dy["attitude_deg"]["roll"]) < 3 and abs(dy["attitude_deg"]["pitch"]) < 3, f"悬停姿态 roll {dy['attitude_deg']['roll']}° pitch {dy['attitude_deg']['pitch']}°")
    check(dy["ground_effect"] < 1.005, f"1 m 高度地面效应 ×{dy['ground_effect']}")

    # 2. 地面效应
    c.move_to_position(a, 0, 0, 0.08, speed=0.5).join()
    st = settle(c, a, 2)
    check(st["dynamics"]["ground_effect"] > 1.03, f"0.08 m 高度地面效应 ×{st['dynamics']['ground_effect']}，转速 {statistics.mean(st['dynamics']['motor_rpm']):.0f} rpm（应低于悬停）")
    c.move_to_position(a, 0, 0, 1.0, speed=1.0).join()

    # 3. 抗风：+x 方向 1.0 m/s 环境风
    c.rotate_to_yaw(a, 0); time.sleep(2)
    c.set_wind(1.0, 0, 0)
    st = settle(c, a, 4)
    dy = st["dynamics"]
    err = math.dist(st["position"], (0, 0, 1.0))
    check(dy["attitude_deg"]["pitch"] > 1.0, f"迎风姿态：机头朝 +x、风 +x → 抬头抗风 pitch {dy['attitude_deg']['pitch']:+.1f}°，阻力 {dy['drag_n']}")
    check(err < 0.15, f"1 m/s 风中定点误差 {err*100:.1f} cm")
    c.set_wind(0, 0, 0)
    c.move_to_position(a, 0, 0, 1.0).join()

    # 4. 姿态指令：右滚 15° → 向 +y 加速（API 坐标 y 向右）
    p0 = c.get_state(a)["position"]
    c.move_by_attitude(a, roll=15, pitch=0, z=1.0, duration=1.0).join()
    st = c.get_state(a)
    check(st["position"][1] - p0[1] > 0.15, f"move_by_attitude roll=15° 1 s → Δy {st['position'][1]-p0[1]:+.2f} m，Δz {st['position'][2]-1.0:+.3f} m")
    c.move_to_position(a, 0, 0, 1.0).join()
    c.rotate_to_yaw(a, 0); time.sleep(2.5)   # 姿态指令相对机体：先转到机头朝 +x
    p0 = c.get_state(a)["position"]
    c.move_by_attitude(a, roll=0, pitch=-15, z=1.0, duration=1.0).join()
    st = c.get_state(a)
    check(st["position"][0] - p0[0] > 0.15, f"move_by_attitude pitch=-15°（低头）→ Δx {st['position'][0]-p0[0]:+.2f} m")

    # 5. 下洗：B 悬停在 A 正上方 0.5 m
    c.move_to_position(a, 0, 0, 1.0).join()
    c.enable_api_control(b)
    sb = c.get_state(b)
    if sb["landed"]:
        c.takeoff(b, 1.6).join()
    c.move_to_position(b, 0.6, 0.0, 1.5, speed=1.0).join()
    base = settle(c, a, 2)["dynamics"]
    c.move_to_position(b, 0.0, 0.0, 1.5, speed=0.5).join()
    zmin = 9; dw = 0; frm = ""
    for _ in range(15):
        st = c.get_state(a); zmin = min(zmin, st["position"][2])
        if st["dynamics"]["downwash_mps"] > dw:
            dw = st["dynamics"]["downwash_mps"]; frm = st["dynamics"]["downwash_from"]
        time.sleep(0.2)
    check(dw > 0.5 and frm == c.get_state(b)["name"], f"下洗：上方 0.5 m 处 {frm} 产生 {dw:.2f} m/s 下洗，A 最低 z {zmin:.3f} m，转速 {statistics.mean(base['motor_rpm']):.0f}→{statistics.mean(c.get_state(a)['dynamics']['motor_rpm']):.0f} rpm")
    c.select(a); c.set_camera(3); time.sleep(2)
    print("  shot:", c.save_screenshot("Saved/Shots/phys_downwash.png"))
    time.sleep(1)
    c.move_to_position(b, 1.5, 1.5, 1.2).join()
    c.land(a); c.land(b); time.sleep(6)
    c.enable_api_control(a, False); c.enable_api_control(b, False)

    # 6. 集群跟踪误差
    errs = []
    for _ in range(10):
        for d in c.get_all_states():
            if d["control"] == "auto" and not d["landed"] and not d["dynamics"]["on_ground"]:
                errs.append(d["dynamics"]["velocity_error_mps"])
        time.sleep(0.5)
    if errs:
        check(statistics.mean(errs) < 0.08, f"集群自主参考速度跟踪误差 均值 {statistics.mean(errs)*100:.1f} cm/s，最大 {max(errs)*100:.1f} cm/s（n={len(errs)}）")
    grounded = [d["name"] for d in c.get_all_states() if d["control"] == "auto" and d["state"] not in ("landed", "emergency_landed") and d["dynamics"]["on_ground"]]
    check(not grounded, f"无“应在空中却贴地”的个体 {grounded}")
    m = c.get_metrics()
    print(f"       群聚能力真值 {m['truth']['overall']:.3f}，任务 {m['tasks_done']}/{m['tasks_total']}，λ2 {m['lambda2']:.3f}")
    c.inject_event("airflow"); time.sleep(4)
    c.set_camera(1); time.sleep(3)
    sel = next((d for d in c.get_all_states() if not d["landed"]), None)
    if sel:
        c.select(sel["drone"]); c.set_camera(3); time.sleep(4)
        print("  shot:", c.save_screenshot("Saved/Shots/phys_panel.png"))
    time.sleep(1)
    c.close()
    print("ALL PASSED" if not fails else f"FAILED {fails}")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
