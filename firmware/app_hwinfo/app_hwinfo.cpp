/*
 * SPDX-FileCopyrightText: 2026 M5Stack Technology CO LTD
 *
 * SPDX-License-Identifier: MIT
 */
#include "app_hwinfo.h"
#include <hal/hal.h>
#include <mooncake.h>
#include <mooncake_log.h>
#include <assets/assets.h>
#include <stackchan/stackchan.h>
#include <apps/common/common.h>
#include <smooth_lvgl.hpp>
#include <ArduinoJson.hpp>
#include <board.h>
#include <mqtt.h>
#include <esp_log.h>

#include <cstdio>
#include <string>
#include <mutex>
#include <queue>
#include <memory>
#include <atomic>

using namespace mooncake;
using namespace stackchan;
using namespace smooth_ui_toolkit::lvgl_cpp;

// ------- config -------
static constexpr const char* MQTT_HOST  = "192.168.1.100";  // ⚠️ 改为你的 broker IP
static constexpr int MQTT_PORT           = 1883;
static constexpr const char* MQTT_CLIENT = "stackchan-hwinfo";
static constexpr const char* SUB_TOPIC   = "hwinfo/data";
static constexpr uint32_t RECONNECT_MS   = 5000;

// ------- 主题色 -------
static const lv_color_t COLOR_BG     = lv_color_hex(0x0B1220);  // 背景
static const lv_color_t COLOR_CARD   = lv_color_hex(0x111C2E);  // 卡片
static const lv_color_t COLOR_CARD_B = lv_color_hex(0x1E304A);  // 卡片描边
static const lv_color_t COLOR_ACCENT = lv_color_hex(0x22C55E);  // 绿色主调
static const lv_color_t COLOR_SLATE  = lv_color_hex(0x94A3B8);  // 灰色标签
static const lv_color_t COLOR_BLUE   = lv_color_hex(0x93C5FD);  // 蓝色数值
static const lv_color_t COLOR_WARN   = lv_color_hex(0xFACC15);  // 黄色
static const lv_color_t COLOR_DANGER = lv_color_hex(0xEF4444);  // 红色
static const lv_color_t COLOR_WHITE  = lv_color_hex(0xF0F4F8);  // 白色

static lv_color_t cpu_temp_color(float t)
{
    if (t < 70.0f) return COLOR_ACCENT;
    if (t < 85.0f) return COLOR_WARN;
    return COLOR_DANGER;
}

static lv_color_t gpu_temp_color(float t)
{
    if (t < 65.0f) return COLOR_ACCENT;
    if (t < 80.0f) return COLOR_WARN;
    return COLOR_DANGER;
}

static lv_color_t use_color(float u)
{
    if (u < 50.0f) return COLOR_ACCENT;
    if (u < 80.0f) return COLOR_WARN;
    return COLOR_DANGER;
}

AppHwinfo::AppHwinfo()
{
    setAppInfo().name = "HWINFO";
    static auto icon  = assets::get_image("icon_ezdata.bin");
    setAppInfo().icon = (void*)&icon;
    static uint32_t theme_color = 0x22C55E;
    setAppInfo().userData       = (void*)&theme_color;
}

// ------------------------------ UI members ------------------------------
static std::unique_ptr<Container> _panel;
static std::unique_ptr<Label> _title_label;
static std::unique_ptr<Container> _live_dot;      // LIVE 指示灯
static std::unique_ptr<Label> _live_label;

// CPU 卡
static std::unique_ptr<Container> _cpu_card;
static std::unique_ptr<Label> _cpu_temp_label;
static std::unique_ptr<Label> _cpu_temp_unit;
static std::unique_ptr<Label> _cpu_load_label;    // "LOAD" 标签
static std::unique_ptr<Label> _cpu_use_label;     // "15%" 数值
static std::unique_ptr<Label> _cpu_pwr_label;     // "PWR" 标签
static std::unique_ptr<Label> _cpu_pwr_val;       // "5W" 数值

// GPU 卡
static std::unique_ptr<Container> _gpu_card;
static std::unique_ptr<Label> _gpu_temp_label;
static std::unique_ptr<Label> _gpu_temp_unit;
static std::unique_ptr<Label> _gpu_clk_label;     // "CLK" 标签
static std::unique_ptr<Label> _gpu_clk_val;       // "1500M" 数值
static std::unique_ptr<Label> _gpu_pwr_label;     // "PWR" 标签
static std::unique_ptr<Label> _gpu_pwr_val;       // "31W" 数值

// 底部汇总卡 (RAM + VRAM)
static std::unique_ptr<Container> _bottom_card;
static std::unique_ptr<Label> _ram_label;
static std::unique_ptr<Label> _ram_use_label;
static std::unique_ptr<Bar> _ram_bar;
static std::unique_ptr<Label> _vram_label;
static std::unique_ptr<Label> _vram_use_label;
static std::unique_ptr<Bar> _vram_bar;

// ------------------------------ MQTT members ------------------------------
static std::unique_ptr<Mqtt> _mqtt;
static std::mutex _msg_mutex;
static std::queue<std::string> _msg_queue;
static std::atomic<bool> _connected{false};
static uint32_t _last_reconnect = 0;

struct SensorValues {
    float cpu_temp = 0;
    float gpu_temp = 0;
    float cpu_use  = 0;
    float gpu_use  = 0;
    float ram_use  = 0;
    float vram_use = 0;   // MB 或 %
    float gpu_clk  = 0;   // MHz
    float cpu_pwr  = 0;   // W
    float gpu_pwr  = 0;   // W
    std::string vram_unit = "MB";
};
static SensorValues _values;

static void set_bar_value(Bar* bar, float value)
{
    if (!bar) return;
    int32_t v = (int32_t)(value + 0.5f);
    if (v < 0) v = 0;
    if (v > 100) v = 100;
    bar->setValue(v, LV_ANIM_ON);
}

static void render_values()
{
    if (!_panel) {
        return;
    }
    char buf[32];

    // CPU 温度 (大字)
    snprintf(buf, sizeof(buf), "%3.0f", _values.cpu_temp);
    _cpu_temp_label->setText(buf);
    _cpu_temp_label->setTextColor(cpu_temp_color(_values.cpu_temp));
    // CPU 使用率
    snprintf(buf, sizeof(buf), "%3.0f%%", _values.cpu_use);
    _cpu_use_label->setText(buf);
    _cpu_use_label->setTextColor(use_color(_values.cpu_use));
    // CPU 功耗
    snprintf(buf, sizeof(buf), "%3.0fW", _values.cpu_pwr);
    _cpu_pwr_val->setText(buf);
    _cpu_pwr_val->setTextColor(use_color(_values.cpu_use));

    // GPU 温度 (大字)
    snprintf(buf, sizeof(buf), "%3.0f", _values.gpu_temp);
    _gpu_temp_label->setText(buf);
    _gpu_temp_label->setTextColor(gpu_temp_color(_values.gpu_temp));
    // GPU 频率
    snprintf(buf, sizeof(buf), "%4.0fM", _values.gpu_clk);
    _gpu_clk_val->setText(buf);
    _gpu_clk_val->setTextColor(use_color(_values.gpu_use));
    // GPU 功耗
    snprintf(buf, sizeof(buf), "%3.0fW", _values.gpu_pwr);
    _gpu_pwr_val->setText(buf);
    _gpu_pwr_val->setTextColor(use_color(_values.gpu_use));

    // RAM
    snprintf(buf, sizeof(buf), "%3.0f%%", _values.ram_use);
    _ram_use_label->setText(buf);
    _ram_use_label->setTextColor(use_color(_values.ram_use));
    set_bar_value(_ram_bar.get(), _values.ram_use);

    // VRAM
    if (_values.vram_unit == "%") {
        snprintf(buf, sizeof(buf), "%3.1fG", _values.vram_use * 12.0f / 100.0f);
    } else {
        snprintf(buf, sizeof(buf), "%3.0fM", _values.vram_use);
    }
    _vram_use_label->setText(buf);
    _vram_use_label->setTextColor(use_color(_values.ram_use));
    if (_values.vram_unit == "%") {
        set_bar_value(_vram_bar.get(), _values.vram_use);
    } else {
        set_bar_value(_vram_bar.get(), 0);
    }
}

static void handle_payload(const std::string& payload)
{
    ArduinoJson::JsonDocument doc;
    auto error = ArduinoJson::deserializeJson(doc, payload);
    if (error) {
        return;
    }
    if (doc["cpu_temp"].is<float>())  _values.cpu_temp  = doc["cpu_temp"].as<float>();
    if (doc["gpu_temp"].is<float>())  _values.gpu_temp  = doc["gpu_temp"].as<float>();
    if (doc["cpu_use"].is<float>())   _values.cpu_use   = doc["cpu_use"].as<float>();
    if (doc["gpu_use"].is<float>())   _values.gpu_use   = doc["gpu_use"].as<float>();
    if (doc["ram_use"].is<float>())   _values.ram_use   = doc["ram_use"].as<float>();
    if (doc["vram_use"].is<float>())  _values.vram_use  = doc["vram_use"].as<float>();
    if (doc["gpu_clk"].is<float>())   _values.gpu_clk   = doc["gpu_clk"].as<float>();
    if (doc["cpu_pwr"].is<float>())   _values.cpu_pwr   = doc["cpu_pwr"].as<float>();
    if (doc["gpu_pwr"].is<float>())   _values.gpu_pwr   = doc["gpu_pwr"].as<float>();
    if (doc["vram_unit"].is<const char*>()) {
        _values.vram_unit = doc["vram_unit"].as<const char*>();
    }
}

static void connect_mqtt()
{
    if (_mqtt) {
        return;
    }
    auto& board  = Board::GetInstance();
    auto network = board.GetNetwork();
    _mqtt = network->CreateMqtt(2);
    if (!_mqtt) {
        return;
    }
    _mqtt->SetKeepAlive(30);
    _mqtt->OnConnected([&]() {
        ESP_LOGI("HwInfo", "MQTT connected");
        _connected = true;
        _mqtt->Subscribe(SUB_TOPIC, 0);
    });
    _mqtt->OnDisconnected([&]() {
        ESP_LOGI("HwInfo", "MQTT disconnected");
        _connected = false;
    });
    _mqtt->OnMessage([&](const std::string& topic, const std::string& payload) {
        if (topic == SUB_TOPIC) {
            std::lock_guard<std::mutex> lock(_msg_mutex);
            _msg_queue.push(payload);
        }
    });
    ESP_LOGI("HwInfo", "Connecting MQTT %s:%d", MQTT_HOST, MQTT_PORT);
    _mqtt->Connect(MQTT_HOST, MQTT_PORT, MQTT_CLIENT, "", "");
    _last_reconnect = GetHAL().millis();
}

// ---------- 卡片创建辅助 ----------
static void create_card(std::unique_ptr<Container>& card, Container& parent,
                        int x, int y, int w, int h)
{
    card = std::make_unique<Container>(parent);
    card->setSize(w, h);
    card->align(LV_ALIGN_TOP_LEFT, x, y);
    card->setBgColor(COLOR_CARD);
    card->setBorderWidth(1);
    card->setBorderColor(COLOR_CARD_B);
    card->setRadius(10);
    card->setPadding(0, 0, 0, 0);
}

static void create_bar(std::unique_ptr<Bar>& bar, Container& card,
                       int x, int y, int w, int h)
{
    bar = std::make_unique<Bar>(card);
    bar->setSize(w, h);
    bar->align(LV_ALIGN_TOP_LEFT, x, y);
    bar->setRange(0, 100);
    bar->setValue(0, LV_ANIM_OFF);
    bar->setRadius(h / 2, LV_PART_MAIN);
    bar->setRadius(h / 2, LV_PART_INDICATOR);
    bar->setBgColor(lv_color_hex(0x1E304A), LV_PART_MAIN);
    bar->setBgColor(COLOR_ACCENT, LV_PART_INDICATOR);
}

void AppHwinfo::onCreate()
{
    mclog::tagInfo(getAppInfo().name, "on create");
}

void AppHwinfo::onOpen()
{
    mclog::tagInfo(getAppInfo().name, "on open");

    // Make sure WiFi is up (no-op if already connected)
    GetHAL().startNetwork(nullptr);

    {
        LvglLockGuard lock;

        _panel = std::make_unique<Container>(lv_screen_active());
        _panel->setSize(320, 240);
        _panel->setAlign(LV_ALIGN_TOP_LEFT);
        _panel->setBgColor(COLOR_BG);
        _panel->setBorderWidth(0);
        _panel->setRadius(0);
        _panel->setPadding(0, 0, 0, 0);

        // ---------- 标题栏 ----------
        _title_label = std::make_unique<Label>(*_panel);
        _title_label->setText("PC MONITOR");
        _title_label->setTextFont(&lv_font_montserrat_16);
        _title_label->setTextColor(COLOR_ACCENT);
        _title_label->align(LV_ALIGN_TOP_LEFT, 16, 10);

        // LIVE 指示灯
        _live_dot = std::make_unique<Container>(*_panel);
        _live_dot->setSize(10, 10);
        _live_dot->align(LV_ALIGN_TOP_RIGHT, -22, 12);
        _live_dot->setBgColor(COLOR_ACCENT);
        _live_dot->setBorderWidth(0);
        _live_dot->setRadius(5);

        _live_label = std::make_unique<Label>(*_panel);
        _live_label->setText("LIVE");
        _live_label->setTextFont(&lv_font_montserrat_10);
        _live_label->setTextColor(COLOR_SLATE);
        _live_label->align(LV_ALIGN_TOP_RIGHT, -48, 9);

        // ---------- CPU 卡片 (40号温度 + LOAD/PWR 两行 14号) ----------
        create_card(_cpu_card, *_panel, 16, 38, 140, 120);
        {
            auto& c = *_cpu_card;
            auto lbl = std::make_unique<Label>(c);
            lbl->setText("CPU");
            lbl->setTextFont(&lv_font_montserrat_10);
            lbl->setTextColor(COLOR_SLATE);
            lbl->align(LV_ALIGN_TOP_LEFT, 10, 8);
        }
        {
            auto& c = *_cpu_card;
            _cpu_temp_label = std::make_unique<Label>(c);
            _cpu_temp_label->setText("--");
            _cpu_temp_label->setTextFont(&lv_font_montserrat_40);
            _cpu_temp_label->setTextColor(COLOR_ACCENT);
            _cpu_temp_label->align(LV_ALIGN_TOP_LEFT, 8, 20);

            _cpu_temp_unit = std::make_unique<Label>(c);
            _cpu_temp_unit->setText("°C");
            _cpu_temp_unit->setTextFont(&lv_font_montserrat_18);
            _cpu_temp_unit->setTextColor(COLOR_ACCENT);
            _cpu_temp_unit->align(LV_ALIGN_TOP_LEFT, 86, 50);

            _cpu_load_label = std::make_unique<Label>(c);
            _cpu_load_label->setText("LOAD");
            _cpu_load_label->setTextFont(&lv_font_montserrat_14);
            _cpu_load_label->setTextColor(COLOR_WHITE);
            _cpu_load_label->align(LV_ALIGN_TOP_LEFT, 10, 80);

            _cpu_use_label = std::make_unique<Label>(c);
            _cpu_use_label->setText("--%");
            _cpu_use_label->setTextFont(&lv_font_montserrat_14);
            _cpu_use_label->setTextColor(COLOR_ACCENT);
            _cpu_use_label->align(LV_ALIGN_TOP_LEFT, 54, 80);

            _cpu_pwr_label = std::make_unique<Label>(c);
            _cpu_pwr_label->setText("PWR");
            _cpu_pwr_label->setTextFont(&lv_font_montserrat_14);
            _cpu_pwr_label->setTextColor(COLOR_WHITE);
            _cpu_pwr_label->align(LV_ALIGN_TOP_LEFT, 10, 100);

            _cpu_pwr_val = std::make_unique<Label>(c);
            _cpu_pwr_val->setText("--W");
            _cpu_pwr_val->setTextFont(&lv_font_montserrat_14);
            _cpu_pwr_val->setTextColor(COLOR_ACCENT);
            _cpu_pwr_val->align(LV_ALIGN_TOP_LEFT, 54, 100);
        }

        // ---------- GPU 卡片 (40号温度 + CLK/PWR 两行 14号) ----------
        create_card(_gpu_card, *_panel, 164, 38, 140, 120);
        {
            auto& c = *_gpu_card;
            auto lbl = std::make_unique<Label>(c);
            lbl->setText("GPU");
            lbl->setTextFont(&lv_font_montserrat_10);
            lbl->setTextColor(COLOR_SLATE);
            lbl->align(LV_ALIGN_TOP_LEFT, 10, 8);
        }
        {
            auto& c = *_gpu_card;
            _gpu_temp_label = std::make_unique<Label>(c);
            _gpu_temp_label->setText("--");
            _gpu_temp_label->setTextFont(&lv_font_montserrat_40);
            _gpu_temp_label->setTextColor(COLOR_ACCENT);
            _gpu_temp_label->align(LV_ALIGN_TOP_LEFT, 8, 20);

            _gpu_temp_unit = std::make_unique<Label>(c);
            _gpu_temp_unit->setText("°C");
            _gpu_temp_unit->setTextFont(&lv_font_montserrat_18);
            _gpu_temp_unit->setTextColor(COLOR_ACCENT);
            _gpu_temp_unit->align(LV_ALIGN_TOP_LEFT, 86, 50);

            _gpu_clk_label = std::make_unique<Label>(c);
            _gpu_clk_label->setText("CLK");
            _gpu_clk_label->setTextFont(&lv_font_montserrat_14);
            _gpu_clk_label->setTextColor(COLOR_WHITE);
            _gpu_clk_label->align(LV_ALIGN_TOP_LEFT, 10, 80);

            _gpu_clk_val = std::make_unique<Label>(c);
            _gpu_clk_val->setText("--M");
            _gpu_clk_val->setTextFont(&lv_font_montserrat_14);
            _gpu_clk_val->setTextColor(COLOR_ACCENT);
            _gpu_clk_val->align(LV_ALIGN_TOP_LEFT, 54, 80);

            _gpu_pwr_label = std::make_unique<Label>(c);
            _gpu_pwr_label->setText("PWR");
            _gpu_pwr_label->setTextFont(&lv_font_montserrat_14);
            _gpu_pwr_label->setTextColor(COLOR_WHITE);
            _gpu_pwr_label->align(LV_ALIGN_TOP_LEFT, 10, 100);

            _gpu_pwr_val = std::make_unique<Label>(c);
            _gpu_pwr_val->setText("--W");
            _gpu_pwr_val->setTextFont(&lv_font_montserrat_14);
            _gpu_pwr_val->setTextColor(COLOR_ACCENT);
            _gpu_pwr_val->align(LV_ALIGN_TOP_LEFT, 54, 100);
        }

        // ---------- 底部汇总卡 (RAM 绿bar + VRAM 绿bar, 16号) ----------
        create_card(_bottom_card, *_panel, 16, 168, 288, 66);
        {
            auto& c = *_bottom_card;
            _ram_label = std::make_unique<Label>(c);
            _ram_label->setText("RAM");
            _ram_label->setTextFont(&lv_font_montserrat_16);
            _ram_label->setTextColor(COLOR_SLATE);
            _ram_label->align(LV_ALIGN_TOP_LEFT, 14, 6);

            _ram_use_label = std::make_unique<Label>(c);
            _ram_use_label->setText("--%");
            _ram_use_label->setTextFont(&lv_font_montserrat_16);
            _ram_use_label->setTextColor(COLOR_ACCENT);
            _ram_use_label->align(LV_ALIGN_TOP_RIGHT, -14, 5);

            create_bar(_ram_bar, c, 14, 26, 230, 6);

            _vram_label = std::make_unique<Label>(c);
            _vram_label->setText("VRAM");
            _vram_label->setTextFont(&lv_font_montserrat_16);
            _vram_label->setTextColor(COLOR_SLATE);
            _vram_label->align(LV_ALIGN_TOP_LEFT, 14, 38);

            _vram_use_label = std::make_unique<Label>(c);
            _vram_use_label->setText("--");
            _vram_use_label->setTextFont(&lv_font_montserrat_16);
            _vram_use_label->setTextColor(COLOR_ACCENT);
            _vram_use_label->align(LV_ALIGN_TOP_RIGHT, -14, 37);

            create_bar(_vram_bar, c, 14, 58, 230, 6);
        }

        view::create_home_indicator([&]() { close(); }, 0x22C55E, 0x0B1220);
        view::create_status_bar(0x22C55E, 0x0B1220);
    }

    // Reset state
    {
        std::lock_guard<std::mutex> lock(_msg_mutex);
        while (!_msg_queue.empty()) {
            _msg_queue.pop();
        }
    }
    _connected = false;
    connect_mqtt();
}

void AppHwinfo::onRunning()
{
    LvglLockGuard lock;

    GetStackChan().update();
    view::update_home_indicator();
    view::update_status_bar();

    if (_mqtt) {
        if (!_mqtt->IsConnected()) {
            if (GetHAL().millis() - _last_reconnect > RECONNECT_MS) {
                _last_reconnect = GetHAL().millis();
                _mqtt.reset();
                connect_mqtt();
            }
            _live_dot->setBgColor(COLOR_DANGER);
            _live_label->setText("OFF");
        } else {
            _live_dot->setBgColor(_connected ? COLOR_ACCENT : COLOR_WARN);
            _live_label->setText(_connected ? "LIVE" : "SUB");
        }
    }

    // Drain message queue
    bool dirty = false;
    {
        std::lock_guard<std::mutex> lock(_msg_mutex);
        while (!_msg_queue.empty()) {
            handle_payload(_msg_queue.front());
            _msg_queue.pop();
            dirty = true;
        }
    }
    if (dirty) {
        render_values();
    }
}

void AppHwinfo::onClose()
{
    mclog::tagInfo(getAppInfo().name, "on close");

    _mqtt.reset();
    _connected = false;

    LvglLockGuard lock;
    _panel.reset();
    _title_label.reset();
    _live_dot.reset();
    _live_label.reset();
    _cpu_card.reset();
    _cpu_temp_label.reset();
    _cpu_temp_unit.reset();
    _cpu_load_label.reset();
    _cpu_use_label.reset();
    _cpu_pwr_label.reset();
    _cpu_pwr_val.reset();
    _gpu_card.reset();
    _gpu_temp_label.reset();
    _gpu_temp_unit.reset();
    _gpu_clk_label.reset();
    _gpu_clk_val.reset();
    _gpu_pwr_label.reset();
    _gpu_pwr_val.reset();
    _bottom_card.reset();
    _ram_label.reset();
    _ram_use_label.reset();
    _ram_bar.reset();
    _vram_label.reset();
    _vram_use_label.reset();
    _vram_bar.reset();

    view::destroy_home_indicator();
    view::destroy_status_bar();
}
