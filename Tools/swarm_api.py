"""SwarmSim 交互飞行 Python API（类 AirSim 风格，仅依赖标准库）。

连接仿真（默认 127.0.0.1:9872），对任意一架四旋翼接管控制，其余无人机继续运行集群自主算法，
群聚能力指标对全体（含外部控制的无人机）实时计算。

坐标约定（实验室坐标）：
    原点 = 飞行场地中心；x / y 水平（米）；z = 离地高度（米，向上为正）；yaw 为度（0° 指向 +x，90° 指向 +y）。
    场地防护网约 ±12.4 m，顶部约 4.6 m，最大水平速度 1.5 m/s，最大升降速度 0.8 m/s。

示例：
    from swarm_api import SwarmClient
    c = SwarmClient()
    c.set_drone_count(6)
    c.enable_api_control(0)
    c.takeoff(0, altitude=1.2).join()
    c.move_to_position(0, 2.0, 1.0, 1.5, speed=1.0).join()
    print(c.get_state(0))
    c.land(0).join()
    c.enable_api_control(0, False)   # 交还集群自主控制
"""

from __future__ import annotations

import itertools
import json
import socket
import threading
import time
from typing import Any, Dict, List, Optional, Union

DroneRef = Union[int, str]


class SwarmApiError(RuntimeError):
    pass


class Future:
    """异步指令句柄：.join() 阻塞等待该无人机到达 / 降落 / 指令时长结束（对应 AirSim 的 Async().join()）。"""

    def __init__(self, client: "SwarmClient", drone: DroneRef, kind: str, timeout: float):
        self._c, self._d, self._kind, self._timeout = client, drone, kind, timeout

    def join(self, timeout: Optional[float] = None, poll: float = 0.1) -> Dict[str, Any]:
        deadline = time.time() + (timeout if timeout is not None else self._timeout)
        st: Dict[str, Any] = {}
        while time.time() < deadline:
            st = self._c.get_state(self._d)
            if self._kind == "land":
                if st["landed"]:
                    return st
            elif st["arrived"]:
                return st
            time.sleep(poll)
        raise TimeoutError(f"{self._kind} on drone {self._d} not finished in time; last state={st}")


class SwarmClient:
    def __init__(self, host: str = "127.0.0.1", port: int = 9872, timeout: float = 10.0):
        self._sock = socket.create_connection((host, port), timeout=timeout)
        self._sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self._rfile = self._sock.makefile("r", encoding="utf-8", newline="\n")
        self._ids = itertools.count(1)
        self._lock = threading.Lock()

    # ------------------------------------------------------------------ 基础
    def close(self) -> None:
        try:
            self._rfile.close()
        finally:
            self._sock.close()

    def __enter__(self) -> "SwarmClient":
        return self

    def __exit__(self, *exc) -> None:
        self.close()

    def call(self, method: str, **params: Any) -> Any:
        """发送一条 JSON 请求并等待应答（同一连接内按序应答，线程安全）。"""
        rid = next(self._ids)
        msg = json.dumps({"id": rid, "method": method, "params": params}, ensure_ascii=False) + "\n"
        with self._lock:
            self._sock.sendall(msg.encode("utf-8"))
            line = self._rfile.readline()
        if not line:
            raise ConnectionError("SwarmSim closed the connection")
        resp = json.loads(line)
        if "error" in resp:
            raise SwarmApiError(f"{method}: {resp['error']}")
        return resp.get("result")

    @staticmethod
    def _ref(drone: DroneRef) -> Dict[str, Any]:
        return {"name": drone} if isinstance(drone, str) else {"drone": int(drone)}

    # ------------------------------------------------------------------ 仿真
    def ping(self) -> str:
        return self.call("ping")

    def get_info(self) -> Dict[str, Any]:
        return self.call("get_info")

    def set_drone_count(self, n: int, reset: bool = True) -> Dict[str, Any]:
        """设置机队规模（2–48）。reset=True 立即重新开始实验。"""
        return self.call("set_drone_count", n=n, reset=reset)

    def reset(self, n: Optional[int] = None) -> Dict[str, Any]:
        return self.call("reset", **({"n": n} if n is not None else {}))

    def set_time_scale(self, value: float) -> float:
        return self.call("set_time_scale", value=value)

    def pause(self, value: bool = True) -> bool:
        return self.call("pause", value=value)

    def set_camera(self, mode: int) -> bool:
        """1 全局环绕 2 自由漫游 3 跟随 4 机载相机 5 子群侧视 6 全局俯视 7 地面观察 8 自动巡览"""
        return self.call("set_camera", mode=mode)

    def select(self, drone: DroneRef) -> bool:
        return self.call("select", **self._ref(drone))

    def save_screenshot(self, path: str = "", ui: bool = True) -> str:
        """保存当前画面为 PNG（默认 Saved/Shots/api_<时间>.png），返回绝对路径。"""
        return self.call("save_screenshot", path=path, ui=ui)

    def inject_event(self, type: str, x: Optional[float] = None, y: Optional[float] = None) -> bool:
        """type: airflow / interference / actuator_fault / comm_fault / new_task / random / compound_fault.

        new_task adds hidden demand without broadcasting its location; compound_fault couples
        leader actuator degradation, a local communication failure, hazards, and a hidden task.
        """
        p: Dict[str, Any] = {"type": type}
        if x is not None and y is not None:
            p.update(x=x, y=y)
        return self.call("inject_event", **p)

    # ------------------------------------------------------------------ 查询
    def list_drones(self) -> List[Dict[str, Any]]:
        return self.call("list_drones")

    def get_state(self, drone: DroneRef) -> Dict[str, Any]:
        return self.call("get_state", **self._ref(drone))

    def get_all_states(self) -> List[Dict[str, Any]]:
        return self.call("get_all_states")

    def get_metrics(self) -> Dict[str, Any]:
        return self.call("get_metrics")

    def get_tasks(self) -> List[Dict[str, Any]]:
        return self.call("get_tasks")

    # ------------------------------------------------------------------ 控制
    def enable_api_control(self, drone: DroneRef, enable: bool = True) -> bool:
        """接管（True）或交还集群自主控制（False）。下列飞行指令也会自动接管。"""
        return self.call("enable_api_control", enable=enable, **self._ref(drone))

    def takeoff(self, drone: DroneRef, altitude: float = 1.0, timeout: float = 30) -> Future:
        self.call("takeoff", altitude=altitude, **self._ref(drone))
        return Future(self, drone, "move", timeout)

    def land(self, drone: DroneRef, timeout: float = 60) -> Future:
        self.call("land", **self._ref(drone))
        return Future(self, drone, "land", timeout)

    def hover(self, drone: DroneRef) -> bool:
        return self.call("hover", **self._ref(drone))

    def move_to_position(self, drone: DroneRef, x: float, y: float, z: float, speed: float = 0.8,
                         yaw: Optional[float] = None, timeout: float = 120) -> Future:
        p: Dict[str, Any] = dict(x=x, y=y, z=z, speed=speed, **self._ref(drone))
        if yaw is not None:
            p["yaw"] = yaw
        self.call("move_to_position", **p)
        return Future(self, drone, "move", timeout)

    def move_by_velocity(self, drone: DroneRef, vx: float, vy: float, vz: float = 0.0, duration: float = 1.0,
                         yaw_rate: float = 0.0) -> Future:
        self.call("move_by_velocity", vx=vx, vy=vy, vz=vz, duration=duration, yaw_rate=yaw_rate, **self._ref(drone))
        return Future(self, drone, "move", duration + 30)

    def move_by_attitude(self, drone: DroneRef, roll: float, pitch: float, yaw_rate: float = 0.0,
                         z: Optional[float] = None, duration: float = 1.0) -> Future:
        """姿态模式：滚转 / 俯仰角（度，滚转右倾为正、俯仰抬头为正）+ 偏航角速度（度/秒），高度保持在 z（米）。
        持续 duration 秒后自动转为悬停。限幅 ±35°。"""
        p: Dict[str, Any] = dict(roll=roll, pitch=pitch, yaw_rate=yaw_rate, duration=duration, **self._ref(drone))
        if z is not None:
            p["z"] = z
        self.call("move_by_attitude", **p)
        return Future(self, drone, "move", duration + 30)

    def set_wind(self, x: float = 0.0, y: float = 0.0, z: float = 0.0) -> List[float]:
        """设置环境气流（实验室坐标 m/s，类似 AirSim simSetWind），作用于全部无人机的空气动力模型。"""
        return self.call("set_wind", x=x, y=y, z=z)

    def get_dynamics(self, drone: DroneRef) -> Dict[str, Any]:
        """物理模型遥测：姿态、角速度、电机转速 / 推力、地面效应、下洗、风、阻力、电池电压 / 电流 / 功率等。"""
        return self.get_state(drone)["dynamics"]

    def rotate_to_yaw(self, drone: DroneRef, yaw: float) -> bool:
        return self.call("rotate_to_yaw", yaw=yaw, **self._ref(drone))


if __name__ == "__main__":
    # 快速连通性检查：python3 swarm_api.py
    with SwarmClient() as c:
        info = c.get_info()
        print("connected:", info["sim"], "| drones:", info["num_drones"], "| t =", round(info["time"], 1), "s")
        for d in c.list_drones():
            print(f"  {d['drone']:2d} {d['name']}  {d['role']:<9} group {d['group']}  {d['control']:<6} {d['state']:<10} pos {d['position']}")
