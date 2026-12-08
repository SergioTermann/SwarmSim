"""交互飞行示例：接管一架执行机，起飞 → 绕场一周 → 飞到最近的未完成任务点低空执行 → 返回起降区降落 → 交还自主控制。
期间其余无人机继续按集群算法运行，脚本同步打印群聚能力指标。

用法：先启动仿真（./run.command），再运行  python3 Tools/api_demo.py [--drones 6] [--id 2]
"""

import argparse
import math
import time

from swarm_api import SwarmClient


def show(c: SwarmClient, d: int, tag: str) -> None:
    s, m = c.get_state(d), c.get_metrics()
    x, y, z = s["position"]
    print(f"[{m['time']:6.1f}s] {tag:<14} {s['name']} ({x:+.2f}, {y:+.2f}, {z:.2f}) m  bat {s['battery']:.2f}"
          f"  | 群聚能力 真值 {m['truth']['overall']:.3f} 估计 {m['estimate_mean']['overall']:.3f}  λ2 {m['lambda2']:.3f}"
          f"  任务 {m['tasks_done']}/{m['tasks_total']}")


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--drones", type=int, default=0, help="先把机队设为该规模（0 = 不改）")
    ap.add_argument("--id", type=int, default=-1, help="接管的无人机编号（默认选第一架执行机）")
    a = ap.parse_args()

    with SwarmClient(a.host) as c:
        if a.drones:
            c.set_drone_count(a.drones)
            time.sleep(1.0)
        drones = c.list_drones()
        d = a.id if a.id >= 0 else next((x["drone"] for x in drones if x["role"] == "executor"), 0)
        c.select(d)
        c.set_camera(3)  # 跟随视角
        c.enable_api_control(d)
        show(c, d, "接管")

        st = c.get_state(d)
        if st["landed"]:
            c.takeoff(d, altitude=1.2).join()
            show(c, d, "起飞完成")
        else:
            c.hover(d)

        # 以 3 m 半径绕场地中心飞一圈（8 个航点，机头朝向切向）
        for k in range(9):
            ang = 2 * math.pi * k / 8
            c.move_to_position(d, 3 * math.cos(ang), 3 * math.sin(ang), 1.5, speed=1.2,
                               yaw=math.degrees(ang) + 90).join()
            show(c, d, f"航点 {k}")

        # 前往最近的未完成任务点，低空（0.3 m）悬停即自动执行
        x0, y0, _ = c.get_state(d)["position"]
        todo = [t for t in c.get_tasks() if t["active"] and t["done"] < t["demand"]]
        if todo:
            t = min(todo, key=lambda t: math.dist(t["position"][:2], (x0, y0)))
            tx, ty, _ = t["position"]
            c.move_to_position(d, tx, ty, 1.2, speed=1.4).join()
            c.move_to_position(d, tx, ty, 0.3, speed=0.5).join()
            time.sleep(1.5)
            show(c, d, f"任务点 #{t['task'] + 1}")
            c.move_to_position(d, tx, ty, 1.2).join()

        # 速度模式：0.6 m/s 向 +x 飞 2 s，同时 45°/s 偏航
        c.move_by_velocity(d, 0.6, 0.0, 0.0, duration=2.0, yaw_rate=45).join()
        show(c, d, "速度指令")

        bx, by, _ = c.get_info()["base"]
        c.move_to_position(d, bx, by, 1.0, speed=1.4).join()
        c.land(d).join()
        show(c, d, "降落")
        c.enable_api_control(d, False)
        print("已交还集群自主控制。")


if __name__ == "__main__":
    main()
