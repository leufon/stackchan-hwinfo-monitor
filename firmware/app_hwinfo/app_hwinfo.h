/*
 * SPDX-FileCopyrightText: 2026 M5Stack Technology CO LTD
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once
#include <mooncake.h>

/**
 * @brief HWiNFO PC hardware status display app
 *
 * Connects to a local MQTT broker (192.168.1.100:1883, 部署时改为你的),
 * subscribes to topic "hwinfo/data" (JSON payload with
 * cpu_temp/gpu_temp/cpu_use/gpu_use/ram_use/gpu_fan),
 * and renders the values on the StackChan screen like a
 * mini hardware monitor display.
 */
class AppHwinfo : public mooncake::AppAbility {
public:
    AppHwinfo();

    void onCreate() override;
    void onOpen() override;
    void onRunning() override;
    void onClose() override;
};
