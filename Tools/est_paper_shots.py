#!/usr/bin/env python3
"""
论文用仿真截图：E6 复合事件场景，无 HUD、无文字标签，按仿真时刻在几个镜头下截取。

  python3 -I Tools/est_paper_shots.py <输出目录> [--n 24] [--seed 21]

需要仿真器已启动（API 127.0.0.1:9872）且支持 set_view（隐藏 HUD、标签、事件横幅）。
截图前暂停仿真，保证画面稳定；截图与仿真时刻一并写入 shots.json。
"""
import argparse
import json
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from swarm_api import SwarmClient  # noqa: E402

CAM = dict(orbit=1, chase=3, groupside=5, topdown=6, ground=7)
# (仿真时刻 s, 镜头, 文件名, 额外显示设置)
PLAN = [
    (95.0, "topdown", "top_mission", {}),
    (110.0, "orbit", "orbit_swarm", {}),
    (130.0, "groupside", "side_group", {}),
    (150.0, "chase", "chase_forces", {"forces": True}),
    (212.0, "topdown", "top_event", {}),
    (230.0, "orbit", "orbit_event", {}),
]


def wait_until(s, t, poll=0.05):
    while s.call("get_estimates")["sim_time"] < t:
        time.sleep(poll)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("out")
    ap.add_argument("--n", type=int, default=24)
    ap.add_argument("--seed", type=int, default=21)
    ap.add_argument("--scale", type=float, default=4.0)
    a = ap.parse_args()
    out = os.path.abspath(a.out)
    os.makedirs(out, exist_ok=True)
    log = []
    with SwarmClient(timeout=60) as s:
        s.call("set_groups", value=0)
        s.call("reset", n=a.n, seed=a.seed)
        s.call("set_comm_scale", value=1.0)
        s.call("set_loss_model", model=0)
        s.call("schedule_event", type="compound_fault", t=200.0)
        base = dict(hud=False, labels=False, banner=False, links=True, trails=True, packets=True, foot=False, forces=False)
        s.call("set_view", **base)
        s.set_time_scale(a.scale)
        for t, cam, name, extra in PLAN:
            wait_until(s, t - 3.0)
            s.set_camera(CAM[cam])
            s.call("set_view", **dict(base, **extra))
            if cam in ("chase", "groupside"):
                s.select(1)
            wait_until(s, t)
            s.pause(True)
            time.sleep(1.5)                      # 镜头插值与渲染稳定
            p = os.path.join(out, name + ".png")
            s.save_screenshot(p, ui=False)
            time.sleep(1.0)
            st = s.call("get_estimates")["sim_time"]
            log.append(dict(file=name + ".png", sim_time=st, camera=cam, **extra))
            print(f"{name}: t = {st:.1f} s")
            s.pause(False)
        s.set_time_scale(1)
        s.call("set_view", hud=True, labels=True, banner=True, forces=False)
    json.dump(dict(n=a.n, seed=a.seed, scenario="E6", shots=log), open(os.path.join(out, "shots.json"), "w"), indent=1)


if __name__ == "__main__":
    main()
