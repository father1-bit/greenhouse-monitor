// sensor.h —— 大棚传感器统一接口（骨架版 v0.1）
//
// 设计要点：
//   1) 所有传感器读进同一个结构体 GreenhouseData，下游（OLED / MQTT / 控制器）只认这一份数据，
//      不直接碰任何传感器驱动。
//   2) 每一路带 valid 标志：DHT11 读失败、CO₂ 未接、pH 未标定时，该路 valid=false，
//      其余路照常工作，不会因为一路 NaN 污染整包数据。
//   3) 不做单位换算，结构体里就是"最终展示单位"，换算逻辑留在各驱动的实现里。

#pragma once
#include <Arduino.h>

// -------------------- 传感器通道枚举 --------------------
// 用于"这一路到底出了什么错"的定位，也是日志前缀
enum SensorChannel : uint8_t {
    SENSOR_AIR = 0,      // 空气温湿度（DHT11）
    SENSOR_LIGHT,        // 光照
    SENSOR_SOIL,         // 土壤温湿度
    SENSOR_PH,           // 土壤 pH
    SENSOR_EC,           // 水电导率
    SENSOR_SMOKE,        // 烟雾 / 可燃气体（MQ-2 模拟量）
    SENSOR_WATER,        // 水箱水位（Water Sensor）
    SENSOR_CHANNEL_COUNT
};

static const char* const SENSOR_CHANNEL_NAME[SENSOR_CHANNEL_COUNT] = {
    "air", "light", "soil", "ph", "ec", "smoke", "water"
};

// -------------------- 单路读数状态 --------------------
enum SensorStatus : uint8_t {
    SENSOR_OK = 0,          // 本次读取成功
    SENSOR_STALE,           // 本次读取失败，值沿用上一次有效值
    SENSOR_NOT_CONNECTED,   // 编译期/运行期判定未接硬件
    SENSOR_NOT_CALIBRATED   // 已接通但未标定（pH / EC 专用）
};

// -------------------- 统一数据结构 --------------------
// 每个字段的"无数据"语义用字段旁边的默认值表达，读之前应先看对应 status。
struct GreenhouseData {
    // --- 空气（DHT11）---
    float    airTempC      = NAN;
    float    airHumidity   = NAN;   // %RH

    // --- 光照 ---
    int      lightRaw      = -1;    // ADC 原始值 0-4095
    float    lightPct      = NAN;   // 相对光照强度 0~100%（光敏电阻，非真实 Lux，需标定）

    // --- 土壤 ---
    float    soilMoisture  = NAN;   // %VWC，需标定
    float    soilTempC     = NAN;   // 土壤温度（土壤温湿度一体模块才有；当前未接）
    float    soilPh        = NAN;   // pH 0-14
    float    soilTdsPpm    = NAN;   // TDS ppm（TDS Meter V1.0 直接输出值）
    float    soilEcUs      = NAN;   // 电导率 µS/cm（由 TDS 折算，见 config.h 的 TDS_TO_EC）

    // --- 烟雾 / 可燃气体（MQ-2）---
    int      smokeRaw      = -1;    // ADC 原始值 0-4095（分压后）
    float    smokePct      = NAN;   // 相对浓度 0~100%（按洁净/报警两点标定，非真实 ppm）
    bool     smokeAlarm    = false; // 是否超过报警阈值

    // --- 水箱水位 ---
    int      waterRaw      = -1;    // ADC 原始值 0-4095
    float    waterPct      = NAN;   // 水位百分比 0~100%（需标定干/湿两点）
    bool     waterLow      = false; // 水位过低（低于阈值），用于禁止水泵启动

    // --- 状态 ---
    SensorStatus status[SENSOR_CHANNEL_COUNT] = { SENSOR_NOT_CONNECTED };

    // --- 元数据 ---
    uint32_t  readCount    = 0;     // 累计成功读取轮次
    uint32_t  lastReadMs   = 0;     // 最近一次批量读取完成时刻
    uint32_t  errorCount   = 0;     // 累计读取失败次数

    // 便捷判断
    bool isFresh(SensorChannel ch) const { return status[ch] == SENSOR_OK; }
    bool allOk() const {
        for (uint8_t i = 0; i < SENSOR_CHANNEL_COUNT; i++) {
            if (status[i] != SENSOR_OK) return false;
        }
        return true;
    }
};

// -------------------- 对外接口 --------------------

// 初始化：配置 ADC 分辨率/衰减、启动数字传感器、探测 I2C 上的 CO₂ 模块。
// 调用时机：main.setup() 中，Wire.begin() 之后。
void sensor_init();

// 批量读取：把 SENSOR_CHANNEL_COUNT 路全部读一遍，写进内部结构体。
// 非阻塞：每路内部按自己的最小读取间隔节流，未到间隔的通道直接沿用旧值。
// 返回：本次是否有任意一路读取成功（false 表示整轮都没读到新数据）。
bool sensor_read_all();

// 读取当前数据快照（只读引用，调用方不要改）。
const GreenhouseData& sensor_get_data();

// 打印一行摘要到串口，供调试用。
void sensor_print(const GreenhouseData& d);

// 打印标定所需的原始 ADC 值（土壤湿度 / pH），供填 config.h 标定宏用。
void sensor_print_raw();
