"""API 自检：连接正在运行的仿真，逐项验证接口与飞行行为（python3 Tools/api_selftest.py）。"""

import math
import socket
import sys
import time

from swarm_api import SwarmApiError, SwarmClient


def connect(retry_s: float = 240) -> SwarmClient:
    t0 = time.time()
    while True:
        try:
            return SwarmClient()
        except OSError:
            if time.time() - t0 > retry_s:
                raise
            time.sleep(2)


def check(cond: bool, msg: str) -> None:
    print(("  OK   " if cond else "  FAIL ") + msg)
    if not cond:
        check.failed += 1


check.failed = 0


def main() -> int:
    c = connect()
    print("connected")
    time.sleep(8)  # 等场景与界面稳定
    info = c.get_info()
    check(info["num_drones"] >= 2, f"get_info: {info['num_drones']} drones, arena ±{info['arena_half_m']:.1f} m, ceiling {info['ceiling_m']:.1f} m")
    print("  shot:", c.save_screenshot("Saved/Shots/t01_setup.png"))
    time.sleep(2)

    r = c.set_drone_count(8)
    check(r["num_drones"] == 8, f"set_drone_count(8) -> {r}")
    c.set_time_scale(2)
    drones = c.list_drones()
    check(len(drones) == 8, "list_drones: " + ", ".join(f"{d['name']}:{d['role']}" for d in drones))
    d = next(x["drone"] for x in drones if x["role"] == "executor")
    c.select(d)
    c.set_camera(3)

    # 错误处理
    try:
        c.call("no_such_method")
        check(False, "unknown method should error")
    except SwarmApiError as e:
        check("unknown method" in str(e), f"unknown method -> {e}")
    try:
        c.get_state(99)
        check(False, "bad drone should error")
    except SwarmApiError as e:
        check("unknown drone" in str(e), f"bad drone -> {e}")

    time.sleep(6)  # 让集群起飞一会儿
    check(c.enable_api_control(d), "enable_api_control")
    s = c.get_state(d)
    check(s["control"] == "api", f"control={s['control']} state={s['state']} landed={s['landed']} pos={s['position']}")

    if s["landed"]:
        t0 = time.time()
        s = c.takeoff(d, altitude=1.2).join()
        check(abs(s["position"][2] - 1.2) < 0.1, f"takeoff -> z={s['position'][2]:.2f} m in {time.time()-t0:.1f}s real")
    else:
        c.hover(d)

    tgt = (2.0, -1.0, 1.5)
    t0 = time.time()
    s = c.move_to_position(d, *tgt, speed=1.2, yaw=90).join()
    err = math.dist(s["position"], tgt)
    check(err < 0.1, f"move_to_position {tgt} -> {s['position']} err {err:.3f} m, yaw {s['yaw']:.0f}° ({time.time()-t0:.1f}s real)")
    check(abs(((s["yaw"] - 90) + 180) % 360 - 180) < 5, f"yaw -> {s['yaw']}")
    c.save_screenshot("Saved/Shots/t02_api_chase.png")

    p0 = c.get_state(d)["position"]
    s = c.move_by_velocity(d, 0.5, 0.0, 0.0, duration=2.0).join()
    dx = s["position"][0] - p0[0]
    check(0.6 < dx < 1.3, f"move_by_velocity 0.5 m/s × 2 s -> dx {dx:.2f} m")

    c.rotate_to_yaw(d, -45)
    time.sleep(3)
    check(abs(((c.get_state(d)["yaw"] + 45) + 180) % 360 - 180) < 5, f"rotate_to_yaw(-45) -> {c.get_state(d)['yaw']}")

    # 低空飞到任务点执行
    m0 = c.get_metrics()
    todo = [t for t in c.get_tasks() if t["active"] and t["done"] + t["in_progress"] < t["demand"]]
    check(len(todo) > 0, f"get_tasks: {len(todo)} open")
    if todo:
        x0, y0, _ = c.get_state(d)["position"]
        t = min(todo, key=lambda t: math.dist(t["position"][:2], (x0, y0)))
        tx, ty, _ = t["position"]
        c.move_to_position(d, tx, ty, 1.0, speed=1.5).join()
        c.move_to_position(d, tx, ty, 0.3, speed=0.5).join()
        c.set_camera(1)
        time.sleep(5)
        m1 = c.get_metrics()
        check(m1["tasks_done"] > m0["tasks_done"], f"task execution: tasks_done {m0['tasks_done']} -> {m1['tasks_done']}")
        c.move_to_position(d, tx, ty, 1.0).join()

    m = c.get_metrics()
    check(0 <= m["truth"]["overall"] <= 1, f"metrics: truth {m['truth']['overall']:.3f} est {m['estimate_mean']['overall']:.3f} λ2 {m['lambda2']:.3f} coop {m['cooperation_ratio']:.2f}")

    # 降落 / 交还
    bx, by, _ = info["base"]
    c.move_to_position(d, bx + 0.5, by + 0.5, 1.0, speed=1.5).join()
    s = c.land(d).join()
    check(s["landed"] and s["position"][2] < 0.05, f"land -> landed={s['landed']} z={s['position'][2]:.3f}")
    c.enable_api_control(d, False)
    time.sleep(1)
    check(c.get_state(d)["control"] == "auto", "enable_api_control(False) -> auto")

    # 第二架：手动模式切换由 API 设置，界面显示驾驶条
    d2 = next(x["drone"] for x in c.list_drones() if x["drone"] != d and not x["landed"])
    c.call("set_control", drone=d2, mode="manual")
    c.select(d2)
    c.set_camera(3)
    time.sleep(3)
    c.save_screenshot("Saved/Shots/t03_manual.png")
    time.sleep(2)
    c.call("set_control", drone=d2, mode="auto")
    c.set_camera(1)
    time.sleep(3)
    c.save_screenshot("Saved/Shots/t04_overview.png")
    time.sleep(2)
    c.close()
    print("FAILED" if check.failed else "ALL PASSED", check.failed)
    return 1 if check.failed else 0


if __name__ == "__main__":
    sys.exit(main())
