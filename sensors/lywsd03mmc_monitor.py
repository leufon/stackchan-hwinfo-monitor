#!/usr/bin/env python3
"""
LYWSD03MMC 小米蓝牙温湿度计 → MQTT
连接设备，订阅 notify 读取温度/湿度/电池，发布到 MQTT broker
"""

import asyncio
import struct
import sys
from datetime import datetime

# 使用 Python 3.10（已装 bleak）
import subprocess
# ⚠️ 部署前请改为你的 Python 3.10 路径
PY310 = r"C:\path\to\Python310\python.exe"
import os
if sys.executable.lower() != PY310.lower():
    os.execv(PY310, [PY310] + sys.argv)

from bleak import BleakScanner, BleakClient
import paho.mqtt.client as mqtt

# ============ 配置 ============
# ⚠️ 请改为你的设备地址
DEVICE_ADDR = "AA:BB:CC:DD:EE:FF"
MQTT_HOST = "192.168.1.100"  # ⚠️ 请改为你的 MQTT broker IP
MQTT_PORT = 1883
MQTT_TOPIC = "home/lywsd03mmc"
INTERVAL = 300  # 每5分钟读一次
# ============ 配置结束 ============

# 此设备的服务 UUID（注意：是 6ff2997da3a6，不是常见的 6ffed7a8b9a2）
TEMP_CHAR = "ebe0ccc1-7a0a-4b0c-8a1a-6ff2997da3a6"
BATT_CHAR = "ebe0ccc4-7a0a-4b0c-8a1a-6ff2997da3a6"


def mqtt_connect():
    try:
        client = mqtt.Client()
        client.connect(MQTT_HOST, MQTT_PORT)
        client.loop_start()  # 启动后台网络线程（保活+重连+真正发送）
        return client
    except Exception as e:
        print(f"MQTT 连接失败: {e}")
        return None


def mqtt_publish(temp, humi, batt):
    # 每次重新连接，确保消息能发出去
    try:
        c = mqtt.Client()
        c.connect(MQTT_HOST, MQTT_PORT, 5)
        c.loop_start()
        ts = datetime.now().strftime("%Y-%m-%d %H:%M:%S")
        payload = f'{{"temp":{temp:.1f},"humi":{humi:.1f},"batt":{batt},"time":"{ts}"}}'
        c.publish(MQTT_TOPIC, payload, retain=True)
        import time
        time.sleep(1)  # 等后台线程发送完成
        c.loop_stop()
        c.disconnect()
        print(f"  → MQTT: {payload}")
    except Exception as e:
        print(f"  MQTT 发布失败: {e}")


async def read_once():
    """等待广播→连接→订阅notify→读数据"""
    fut = asyncio.get_event_loop().create_future()

    def cb(device, adv):
        if device.address.upper() == DEVICE_ADDR.upper() and not fut.done():
            fut.set_result(device)

    scanner = BleakScanner(detection_callback=cb)
    await scanner.start()
    try:
        device = await asyncio.wait_for(fut, 30)
    except asyncio.TimeoutError:
        print("  ❌ 30秒内没抓到设备广播（温度计会定期自动广播，稍后再试）")
        return None, None, None
    finally:
        await scanner.stop()

    result = [None, None, None]
    print(f"  ✅ 抓到广播，连接 {device.address} ...")

    try:
        async with BleakClient(device, timeout=15.0) as client:
            await asyncio.sleep(2)

            def callback(sender, data):
                if len(data) >= 3:
                    temp = struct.unpack("<h", data[0:2])[0] / 100
                    humi = data[2]
                    print(f"  温度: {temp:.1f}°C  湿度: {humi}%")
                    result[0], result[1] = temp, humi

            await client.start_notify(TEMP_CHAR, callback)
            print("  等待数据推送...")
            await asyncio.sleep(6)
            await client.stop_notify(TEMP_CHAR)

            # 读电池
            try:
                b = await client.read_gatt_char(BATT_CHAR)
                result[2] = b[0]
                print(f"  电池: {result[2]}%")
            except Exception as e:
                print(f"  电池读取失败: {e}")
    except Exception as e:
        print(f"  ❌ 连接失败: {type(e).__name__}: {e}")
        return None, None, None

    return result


async def main():
    print(f"=== LYWSD03MMC 温湿度监测 ===")
    print(f"设备: {DEVICE_ADDR}")
    print(f"MQTT: {MQTT_HOST}:{MQTT_PORT} topic={MQTT_TOPIC}")
    print(f"间隔: {INTERVAL}s  Ctrl+C 停止")
    print()

    while True:
        temp, humi, batt = await read_once()
        if temp is not None:
            ts = datetime.now().strftime("%H:%M:%S")
            print(f"  [{ts}] {temp:.1f}°C / {humi:.1f}% / {batt}%")
            mqtt_publish(temp, humi, batt)

        print(f"  等待 {INTERVAL}s ...")
        await asyncio.sleep(INTERVAL)


if __name__ == "__main__":
    try:
        asyncio.run(main())
    except KeyboardInterrupt:
        print("\n停止")
        sys.exit(0)