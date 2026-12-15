#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
SwarmSim UDP 接口示例（外部算法 / MATLAB / Python 模块接入）

仿真 → 外部：127.0.0.1:9870，10 Hz JSON 状态（真值与分布式估计的群聚能力、每架无人机状态）
外部 → 仿真：127.0.0.1:9871，JSON 指令

用法：
  python3 swarm_client.py monitor                 # 实时打印群聚能力与集群状态
  python3 swarm_client.py record out.csv          # 记录群聚能力时间序列到 CSV
  python3 swarm_client.py event storm [x y]       # 注入事件：storm / interference / actuator_fault / comm_fault / new_site / random
  python3 swarm_client.py camera 8                # 切换视角 1..8
  python3 swarm_client.py timescale 4             # 时间倍率
  python3 swarm_client.py pause 1|0
  python3 swarm_client.py select 12               # 选中无人机
  python3 swarm_client.py weights 0.2 0.2 0.2 0.2 0.2 # 运动/空间/安全/拓扑/任务 权重
  python3 swarm_client.py assign 20 3             # 外部策略（如 MARL）指派投放机 20 → 受困点索引 3（0 起）
  python3 swarm_client.py strategy 5 D            # 强制个体策略 C/D
  python3 swarm_client.py reset
  python3 swarm_client.py greedy                  # 示例：用一个外部贪心策略持续接管投放分配
"""
import json
import math
import socket
import sys
import time

STATE_PORT = 9870
CMD_ADDR = ("127.0.0.1", 9871)
ROLE = ["测绘", "投放", "中继", "辅助"]
STATE = ["汇聚", "编队", "执行任务", "孤立", "避障", "组间迁移", "返航", "着陆充电", "应急降落"]
METRIC = ["运动", "空间", "安全", "拓扑", "任务", "SCI"]


def send(cmd):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.sendto(json.dumps(cmd).encode("utf-8"), CMD_ADDR)
    s.close()


def listen():
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.bind(("127.0.0.1", STATE_PORT))
    while True:
        data, _ = s.recvfrom(65535)
        try:
            yield json.loads(data.decode("utf-8"))
        except ValueError:
            continue


def monitor():
    last = 0
    for st in listen():
        if time.time() - last < 1.0:
            continue
        last = time.time()
        tr, es = st["truth"], st["est_mean"]
        line = "  ".join("%s %.2f/%.2f" % (METRIC[i], tr[i], es[i]) for i in range(6))
        counts = {}
        for u in st["uavs"]:
            counts[STATE[u["state"]]] = counts.get(STATE[u["state"]], 0) + 1
        print("[t=%7.1f] %s | λ2=%.3f 物资 %d/%d RMSE=%.3f | %s" % (
            st["t"], line, st["lambda2"], st["kits"][0], st["kits"][1], st["rmse"],
            " ".join("%s:%d" % kv for kv in counts.items())))


def record(path):
    with open(path, "w", encoding="utf-8") as f:
        f.write("t," + ",".join("truth_" + m for m in METRIC) + "," + ",".join("est_" + m for m in METRIC) + ",lambda2,coop,rmse\n")
        for st in listen():
            coop = sum(u["coop"] for u in st["uavs"]) / max(1, len(st["uavs"]))
            f.write("%.2f,%s,%s,%.4f,%.3f,%.4f\n" % (st["t"], ",".join("%.4f" % v for v in st["truth"]),
                                               ",".join("%.4f" % v for v in st["est_mean"]), st["lambda2"], coop, st["rmse"]))
            f.flush()


def greedy():
    """外部策略接入示例：每 3 s 将空闲投放机指派给最近的受困点（仅演示接口，受困点坐标需自行维护）。"""
    print("示例：外部策略需结合自身掌握的受困点信息调用 assign；此处仅打印空闲投放机。")
    last = 0
    for st in listen():
        if time.time() - last < 3:
            continue
        last = time.time()
        idle = [u for u in st["uavs"] if u["role"] == 1 and u["payload"] > 0 and u["state"] == 1]
        print("t=%.0f 空闲投放机：%s" % (st["t"], ", ".join(u["name"] for u in idle) or "无"))


def main(argv):
    if len(argv) < 2:
        print(__doc__)
        return
    c = argv[1]
    if c == "monitor":
        monitor()
    elif c == "record":
        record(argv[2] if len(argv) > 2 else "cohesion.csv")
    elif c == "greedy":
        greedy()
    elif c == "event":
        cmd = {"cmd": "event", "type": argv[2] if len(argv) > 2 else "random"}
        if len(argv) > 4:
            cmd["x"], cmd["y"] = float(argv[3]), float(argv[4])
        send(cmd)
    elif c == "camera":
        send({"cmd": "camera", "mode": int(argv[2])})
    elif c == "timescale":
        send({"cmd": "timescale", "value": float(argv[2])})
    elif c == "pause":
        send({"cmd": "pause", "value": argv[2] not in ("0", "false")})
    elif c == "select":
        send({"cmd": "select", "id": int(argv[2])})
    elif c == "weights":
        send({"cmd": "weights", "w": [float(v) for v in argv[2:6]]})
    elif c == "assign":
        send({"cmd": "assign", "uav": int(argv[2]), "site": int(argv[3])})
    elif c == "strategy":
        send({"cmd": "strategy", "uav": int(argv[2]), "value": argv[3]})
    elif c == "reset":
        send({"cmd": "reset"})
    else:
        print(__doc__)


if __name__ == "__main__":
    try:
        main(sys.argv)
    except KeyboardInterrupt:
        pass
