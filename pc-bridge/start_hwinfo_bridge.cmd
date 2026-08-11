@echo off
rem ============================================================
rem  HWiNFO bridge 启动脚本 (Windows 计划任务入口)
rem  ⚠️ 部署前请修改以下两个路径为你机器的实际路径:
rem    1. UV_PYTHONW - uv 原生 pythonw (真GUI, 无窗口弹窗)
rem    2. BRIDGE_SCRIPT - hwinfo_mqtt_bridge.py 的实际位置
rem ============================================================
set PYTHONPATH=C:\path\to\your\venv\Lib\site-packages
"C:\path\to\uv\python\cpython-3.11-windows-x86_64-none\pythonw.exe" "C:\path\to\hwinfo_mqtt_bridge.py"
