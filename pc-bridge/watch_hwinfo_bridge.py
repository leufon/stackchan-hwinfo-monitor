"""watch_hwinfo_bridge.py - 守护 hwinfo 桥接进程，崩溃自动重启
无窗口运行 (pythonw)，每 30 秒检测一次"""
import os
import sys
import time
import subprocess

# psutil 装在 hwinfo-venv，uv 原生 python 需要注入路径才能 import
sys.path.insert(0, r"C:\Users\Yellow\hwinfo-venv\Lib\site-packages")

BRIDGE_SCRIPT = os.path.expanduser("~/hwinfo_mqtt_bridge.py")
# ⚠️ 必须用 uv 原生 pythonw（真 GUI，无窗口）。venv 的 pythonw 是 stub，会 spawn console 弹窗
UV_PYTHONW = r"C:\Users\Yellow\AppData\Roaming\uv\python\cpython-3.11-windows-x86_64-none\pythonw.exe"
PYTHONW = UV_PYTHONW if os.path.exists(UV_PYTHONW) else os.path.join(os.path.dirname(sys.executable), "pythonw.exe")

def is_bridge_running():
    """检查是否有 hwinfo_mqtt_bridge.py 进程在运行（排除自身）"""
    import psutil
    my_pid = os.getpid()
    for proc in psutil.process_iter(['pid', 'name', 'cmdline']):
        try:
            if proc.info['pid'] == my_pid:
                continue
            cmd = proc.info['cmdline']
            if cmd and any('hwinfo_mqtt_bridge' in part for part in cmd):
                return True
        except (psutil.NoSuchProcess, psutil.AccessDenied):
            continue
    return False

def start_bridge():
    """启动 bridge（无窗口）"""
    try:
        subprocess.Popen(
            [PYTHONW, BRIDGE_SCRIPT],
            creationflags=subprocess.CREATE_NO_WINDOW,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL
        )
        return True
    except Exception as e:
        return False

def main():
    check_interval = 30  # 30 秒检测一次
    fail_count = 0
    while True:
        try:
            if not is_bridge_running():
                ok = start_bridge()
                if ok:
                    fail_count = 0
                else:
                    fail_count += 1
            else:
                fail_count = 0
        except Exception:
            fail_count += 1
        # 如果连续失败 10 次（5 分钟），缩短间隔快速重试
        interval = 10 if fail_count >= 10 else check_interval
        time.sleep(interval)

if __name__ == "__main__":
    main()