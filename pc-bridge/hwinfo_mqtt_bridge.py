#!/usr/bin/env python3
"""
hwinfo_mqtt_bridge.py — 读 HWiNFO 共享内存(SM2)，推送 PC 硬件数据到 MQTT broker

数据源: HWiNFO 8.50+ 的 Shared Memory v2 (Global\\HWiNFO_SENS_SM2)
要求: HWiNFO64 正在运行且设置中启用共享内存 (SensorsSM=1)

用法:
  python hwinfo_mqtt_bridge.py [--broker 192.168.1.100] [--interval 3]
"""
import argparse
import json
import mmap
import os
import struct
import sys
import time

# 计划任务直接调 pythonw 时无 PYTHONPATH — 手动注入 venv site-packages
# ⚠️ 部署前请修改为你的实际路径，或改用 pip install 到系统 Python
_PP = r"C:/path/to/your/venv/Lib/site-packages"
if _PP not in sys.path:
    sys.path.insert(0, _PP)

import paho.mqtt.client as mqtt

# pythonw 下无控制台, sys.stdout/stderr 为 None, print() 会崩 — 重定向到 devnull
if sys.stdout is None:
    sys.stdout = open(os.devnull, "w")
if sys.stderr is None:
    sys.stderr = open(os.devnull, "w")

# ------- HWiNFO Shared Memory v2 -------
SHM_NAME = "Global\\HWiNFO_SENS_SM2"
SHM_SIZE = 118400  # 头部 num_read*size_read 计算, 预留足够

# 单位映射 (HWiNFO 温度单位是 ℃, 固件显示 C)
_TEMP_UNITS = {"℃", "°C", "C", "°F"}


def read_hwinfo_shm():
    """读取 HWiNFO 共享内存, 返回 [(group, label, unit, value)]"""
    try:
        m = mmap.mmap(-1, SHM_SIZE, tagname=SHM_NAME, access=mmap.ACCESS_READ)
    except OSError:
        return None  # HWiNFO 未运行或共享内存未开
    buf = m.read(m.size())
    m.close()

    if len(buf) < 44:
        return None
    sig, ver, rev, poll, off_sens, size_sens, num_sens, off_read, size_read, num_read = \
        struct.unpack_from("<4sIIQIIIIII", buf, 0)
    if sig != b"HWiS":
        return None

    groups = []
    for i in range(num_sens):
        base = off_sens + i * size_sens
        name = buf[base + 136:base + 136 + 128].split(b"\0")[0].decode("gbk", errors="replace")
        if not name:
            name = buf[base + 8:base + 8 + 128].split(b"\0")[0].decode("gbk", errors="replace")
        groups.append(name)

    readings = []
    for i in range(num_read):
        base = off_read + i * size_read
        if base + 284 + 8 > len(buf):
            break
        t, sidx, rid = struct.unpack_from("<III", buf, base)
        label = buf[base + 140:base + 140 + 128].split(b"\0")[0].decode("gbk", errors="replace")
        if not label:
            label = buf[base + 12:base + 12 + 128].split(b"\0")[0].decode("gbk", errors="replace")
        unit = buf[base + 268:base + 268 + 16].split(b"\0")[0].decode("gbk", errors="replace")
        val = struct.unpack_from("<d", buf, base + 284)[0]
        g = groups[sidx] if sidx < len(groups) else f"组{sidx}"
        readings.append((g, label, unit, val))
    return readings


def extract_values(readings):
    """从读数列表提取 hwinfo 输出字段。"""
    out = {}
    if not readings:
        return out

    # CPU 温度: "CPU (Tctl/Tdie)" 最优先
    for g, label, unit, val in readings:
        if "tctl" in label.lower() or "tdie" in label.lower():
            if val > 0:
                out["cpu_temp"] = val
                break
    if "cpu_temp" not in out:
        for g, label, unit, val in readings:
            if "cpu" in label.lower() and "核心" in label and "temp" not in label.lower() and val > 0:
                out["cpu_temp"] = val
                break

    # CPU 使用率: "CPU 总使用率"
    for g, label, unit, val in readings:
        if label == "CPU 总使用率":
            out["cpu_use"] = val
            break

    # GPU 温度: 优先 NVIDIA/独显组, fallback 核显
    def _prefer_gpu(readings):
        """GPU 相关读数, 独显(NVIDIA/GeForce/RTX)优先"""
        gpu_reads = [(g, label, unit, val) for g, label, unit, val in readings
                     if "gpu" in g.lower()]
        if not gpu_reads:
            return readings
        dgpu = [(g, l, u, v) for g, l, u, v in gpu_reads
                if any(k in g for k in ("NVIDIA", "GeForce", "RTX", "Radeon RX", "Intel Arc"))]
        return dgpu if dgpu else gpu_reads

    # GPU 温度: "GPU 温度"
    for g, label, unit, val in _prefer_gpu(readings):
        if label == "GPU 温度" and val > 0:
            out["gpu_temp"] = val
            break

    # GPU 使用率: "GPU 使用率" / "GPU 核心使用率" (NVIDIA)
    for g, label, unit, val in _prefer_gpu(readings):
        if label in ("GPU 使用率", "GPU 核心使用率") and val > 0:
            out["gpu_use"] = val
            break
    if "gpu_use" not in out:
        for g, label, unit, val in _prefer_gpu(readings):
            if label == "GPU 使用率":
                out["gpu_use"] = val
                break

    # GPU 频率
    for g, label, unit, val in _prefer_gpu(readings):
        if label == "GPU 频率" and val > 0:
            out["gpu_clk"] = val
            break

    # 显存: NVIDIA "显存使用|%" 或 "GPU D3D 专用显存|MB" (核显)
    for g, label, unit, val in _prefer_gpu(readings):
        if label == "显存使用" and unit == "%" and val > 0:
            out["vram_use"] = val
            out["vram_unit"] = "%"
            break
    if "vram_use" not in out:
        for g, label, unit, val in _prefer_gpu(readings):
            if "d3d" in label.lower() and "专用" in label and "显存" in label:
                out["vram_use"] = val
                out["vram_unit"] = "MB"
                break

    # GPU 功耗: NVIDIA "GPU 功率|W" 或核显 "GPU ASIC 功率|W"
    for g, label, unit, val in _prefer_gpu(readings):
        if label == "GPU 功率" and unit == "W" and val > 0:
            out["gpu_pwr"] = val
            break
    if "gpu_pwr" not in out:
        for g, label, unit, val in _prefer_gpu(readings):
            if "asic" in label.lower() and "功率" in label:
                out["gpu_pwr"] = val
                break

    # CPU 功耗: "CPU 封装功率|W"
    for g, label, unit, val in readings:
        if label == "CPU 封装功率" and unit == "W" and val > 0:
            out["cpu_pwr"] = val
            break

    # 内存使用率: "物理内存使用率"
    for g, label, unit, val in readings:
        if label == "物理内存使用率":
            out["ram_use"] = val
            break

    # 磁盘温度: "磁盘温度" (S.M.A.R.T.)
    for g, label, unit, val in readings:
        if label == "磁盘温度" and val > 0:
            out["disk_temp"] = val
            break

    # 风扇: HWiNFO 组里若有 (GPD 无风扇传感器, 保持缺省)
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--broker", default="192.168.1.100", help="MQTT broker IP (默认占位, 请改为你的 broker)")
    ap.add_argument("--port", type=int, default=1883)
    ap.add_argument("--interval", type=float, default=3.0)
    ap.add_argument("--debug", action="store_true")
    args = ap.parse_args()

    client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, client_id="pc-hwinfo-bridge")
    client.connect(args.broker, args.port, keepalive=30)
    client.loop_start()

    print(f"[hwinfo-bridge] HWiNFO SM2 数据源 | broker={args.broker}:{args.port} interval={args.interval}s")
    sys.stdout.flush()

    while True:
        try:
            readings = read_hwinfo_shm()
            if readings is None:
                if args.debug:
                    print("[hwinfo-bridge] ⚠️ HWiNFO 共享内存不可用 (HWiNFO 未运行?)")
                    sys.stdout.flush()
                time.sleep(args.interval)
                continue
            out = extract_values(readings)
            if out:
                payload = json.dumps(out, ensure_ascii=False)
                client.publish("hwinfo/data", payload, qos=0)
                if args.debug:
                    print(payload)
                    sys.stdout.flush()
            time.sleep(args.interval)
        except Exception as e:
            if args.debug:
                print(f"[hwinfo-bridge] 错误: {e}")
                sys.stdout.flush()
            time.sleep(args.interval)


if __name__ == "__main__":
    main()
