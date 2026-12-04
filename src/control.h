// control.h —— 大棚安全保护策略
//
// 本项目没有土壤湿度传感器，因此不做"自动浇水"，
// 改为**水位保护**：水位过低时禁止水泵启动，防止空转烧泵。

#pragma once
#include <Arduino.h>
#include "sensor.h"

// 策略当前状态
enum ControlMode : uint8_t {
    CTRL_IDLE = 0,     // 空闲，无限制
    CTRL_WATER_LOW,    // 水位过低，禁止水泵
    CTRL_TDS_HIGH,     // TDS 过高（水质矿化度偏高），禁止水泵
    CTRL_FAULT         // 保留（未使用）
};

struct ControlStatus {
    ControlMode mode       = CTRL_IDLE;
    bool   waterUsable     = false;  // 水位数据是否可信
    bool   waterLow        = false;  // 水位是否过低
    bool   tdsUsable       = false;  // TDS 数据是否可信
    bool   tdsHigh         = false;  // TDS 是否过高
    float  lastWaterPct    = NAN;
    float  lastTdsPpm      = NAN;
};

// 初始化：打印当前策略参数
void control_init();

// 周期调用（建议 100ms~1s）。传入最新传感器数据。
void control_update(const GreenhouseData& d);

// 水泵是否允许启动（命令处理时检查）
bool control_isPumpAllowed(const GreenhouseData& d);

// 查询当前状态（给 Web/APP 显示）
const ControlStatus& control_getStatus();
