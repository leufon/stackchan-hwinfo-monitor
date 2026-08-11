# StackChan HWiNFO Monitor — 桌面硬件监控副屏

把 M5Stack StackChan（CoreS3）变成一台 **PC 硬件实时监控副屏**：不用开显示器，CPU/GPU 温度、功耗、频率、内存占用一眼可见。

> **核心特色：在保留 StackChan 原固件（xiaozhi-esp32）所有功能的前提下，新增一个 HWiNFO 监控 App。** 它仍然是语音助手、仍然能对话，只是多了一块随时瞄一眼的"仪表盘"。

![UI 效果图](docs/ui_preview.png)

## 原理

```
┌─────────────┐   Shared Memory    ┌──────────────────┐   MQTT   ┌─────────────────────┐
│  HWiNFO64   │ ─────────────────▶ │  hwinfo_mqtt_     │ ───────▶ │  N1 Mosquitto Broker │
│  (GPD Win   │   Global\HWiNFO_   │  bridge.py        │  1883    │  192.168.68.160      │
│   Mini)     │   SENS_SM2         │  (每3秒读一次)    │          └──────────┬──────────┘
└─────────────┘                    └──────────────────┘                     │ subscribe
                                                                             ▼
                                                                    ┌─────────────────────┐
                                                                    │ StackChan (CoreS3)  │
                                                                    │ AppHwinfo UI (LVGL) │
                                                                    └─────────────────────┘
```

1. **PC 端（数据采集）**：`hwinfo_mqtt_bridge.py` 直接读 HWiNFO64 的共享内存（Shared Memory v2），提取 CPU 温度/使用率/功耗、GPU 温度/频率/功耗、内存、显存，每 3 秒发布到 MQTT topic `hwinfo/data`
2. **MQTT Broker（消息中转）**：N1 上的 mosquitto（1883 端口），局域网内转发
3. **StackChan 端（显示）**：固件新增 `AppHwinfo`（LVGL UI），订阅 `hwinfo/data`，把 JSON 渲染成 320x240 的深色卡片式仪表盘

**为什么不用 TFT_eSPI 直连？** 因为数据源在 PC（HWiNFO 只有 Windows 版），中间必须有个消息总线。MQTT 是最薄的一层，还能顺带把小米温湿度计、智能插座功耗等数据一起汇总，未来接 Home Assistant 也是现成的。

## 功能

- ✅ CPU：温度（大字）、使用率、封装功耗
- ✅ GPU：温度（大字）、核心频率、功耗
- ✅ RAM / VRAM：使用率进度条
- ✅ 温度变色：CPU 70°C 黄 / 85°C 红；GPU 65°C 黄 / 80°C 红
- ✅ LIVE 指示灯：MQTT 断开自动显示失联
- ✅ 断线自动重连（5 秒间隔）
- ✅ 保留原固件全部功能：语音助手、对话、闹钟等照常可用

## 目录结构

```
stackchan-hwinfo-monitor/
├── pc-bridge/
│   ├── hwinfo_mqtt_bridge.py    # PC 端数据桥接（HWiNFO SM2 → MQTT）
│   ├── watch_hwinfo_bridge.py   # 守护进程（崩溃自动重启）
│   └── start_hwinfo_bridge.cmd  # 计划任务启动入口
├── sensors/
│   └── lywsd03mmc_monitor.py    # 可选：小米蓝牙温湿度计 → MQTT
├── firmware/
│   └── app_hwinfo/
│       ├── app_hwinfo.cpp       # StackChan 监控 App（LVGL UI + MQTT）
│       └── app_hwinfo.h
└── docs/
    └── ui_preview.png           # UI 效果图
```

## 部署

### 1. PC 端（Windows + HWiNFO64）

1. 安装 [HWiNFO64](https://www.hwinfo.com/)（8.50+），**设置里必须开启共享内存**（Sensors → Settings → Shared Memory Support，注册表 `SensorsSM=1`）
2. 安装 Python 依赖：`pip install paho-mqtt`
3. 修改 `hwinfo_mqtt_bridge.py` 里的 broker 地址，然后运行：

```bash
python pc-bridge/hwinfo_mqtt_bridge.py --broker 192.168.68.160 --interval 3
```

**注意：HWiNFO 必须在运行中**，否则共享内存不存在，脚本会静默等待。

### 2. MQTT Broker（N1 / 任意 Linux）

```bash
sudo apt install mosquitto
sudo systemctl enable --now mosquitto
```

### 3. StackChan 固件（CoreS3）

把 `firmware/app_hwinfo/` 复制到固件工程的 `main/apps/` 下，注册 App 后编译烧录：

```bash
cd stackchan-fw
./build_fw.sh          # 编译
./flash.bat            # 烧录
```

打开方式：长按屏幕 → 应用列表 → **HWINFO**。App 会自动连 WiFi → 连 MQTT → 开始显示。

## 踩过的坑（重要）

### PC 端

| 坑 | 现象 | 解决 |
|----|------|------|
| **pythonw 下 print 崩溃** | 计划任务用 `pythonw` 启动，`sys.stdout` 为 None，`print()` 直接崩 | 启动时检测 `sys.stdout is None` 则重定向到 devnull |
| **pythonw 找不到 paho** | 计划任务环境无 `PYTHONPATH` | 脚本开头手动 `sys.path.insert(0, venv site-packages)` |
| **HWiNFO 单位编码** | 读共享内存的传感器名/单位是 GBK 编码，直接 UTF-8 解码乱码 | `decode("gbk", errors="replace")` |
| **GPU 独显/核显混乱** | 插了独显后读数重复，桥接脚本拿到核显数据 | 按 group 名优先级过滤：NVIDIA/GeForce/RTX 优先，无独显自动回退核显（ASIC 功率 / D3D 专用显存） |
| **CPU 温度取错** | 多个温度传感器，取到"CPU 封装"而不是核心温度 | 优先匹配 `Tctl/Tdie`，再匹配"核心" |
| **显存单位不一致** | 独显给 `%`，核显给 `MB` | 统一带上 `vram_unit` 字段，固件按单位分别渲染进度条/数值 |

### 固件端

| 坑 | 现象 | 解决 |
|----|------|------|
| **MQTT 客户端必须在网络就绪后创建** | `onOpen` 里直接 `CreateMqtt` 偶发空指针 | 先 `GetHAL().startNetwork(nullptr)` 确保 WiFi 起来 |
| **消息回调跨线程** | MQTT 回调线程直接改 LVGL 控件 → 花屏/崩溃 | 回调只入队（`std::queue` + mutex），`onRunning` 里取队列渲染 |
| **JSON 字段类型判断** | 缺字段时 `as<float>()` 返回 0，显示假数据 | 先 `doc["x"].is<float>()` 再取，缺了就保持上次值 |
| **ArduinoJson 版本差异** | 旧版 `JsonDocument` 不支持大文档 | 用新版 API，栈上小文档刚好够 |
| **温度阈值配色** | 单一阈值所有数值变色 | CPU/GPU 分开阈值（见上），负载用 50/80 两档 |

### 部署坑

| 坑 | 现象 | 解决 |
|----|------|------|
| **venv 的 pythonw 是 stub** | `uv venv` 创建的 venv，pythonw 会 spawn 控制台弹窗 | 用 uv 原生 pythonw（`~/.local/share/uv/python/.../pythonw.exe`），真 GUI 无窗口 |
| **守护进程自愈** | bridge 崩溃后无人拉起 | `watch_hwinfo_bridge.py` 每 30 秒检测，连续失败 10 次自动缩短到 10 秒重试 |
| **MQTT keepalive** | 小智云 websocket 与本地 MQTT 的 keepalive 时长不同 | 本地 MQTT 设 30s keepalive，与固件网络栈兼容 |

## 可选扩展

- **小米温湿度计**：`sensors/lywsd03mmc_monitor.py` 通过 BLE 读温湿度/电量，发布到 `home/lywsd03mmc`（retain=True，新订阅者即时拿最近值）
- 桥接脚本 + 守护进程已配成 Windows 计划任务（开机自启、崩溃自愈），长期无人值守运行

## 致谢

- [StackChan](https://github.com/stack-chan) / xiaozhi-esp32 固件生态
- [HWiNFO](https://www.hwinfo.com/) 共享内存接口
- MQTT 数据格式参考 [HWInfo-MQTT-Bridge](https://github.com/) 相关社区方案

## License

MIT
