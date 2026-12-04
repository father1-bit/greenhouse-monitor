// alert.h —— 告警检测与外网推送
//
// 两路推送：
//   ① MQTT 告警主题（局域网即可，手机 MQTT App 订阅即收）
//   ② 企业微信/钉钉机器人 webhook（需外网，能真的弹到微信里）
//
// 每个告警条件都有滞回：触发后必须回到 RESTORE 值才解除，
// 避免在阈值附近反复推送把手机刷屏。

#pragma once
#include <Arduino.h>
#include "sensor.h"
#include "control.h"

// 告警等级
enum AlertLevel : uint8_t {
    ALERT_NONE = 0,
    ALERT_WARN,   // 数值越界
    ALERT_FAULT   // 系统故障（控制策略锁存等）
};

struct AlertState {
    bool  tempHigh    = false;
    bool  smokeAlarm  = false;   // 烟雾 / 可燃气体超标
    bool  tdsHigh     = false;   // TDS / EC 过高（水质矿化度偏高）
    bool  lightLow    = false;   // 光照过低（补光灯已开启）
    bool  waterLow    = false;   // 水位过低
    bool  controlFault = false;
    bool  anyActive   = false;
    AlertLevel worst  = ALERT_NONE;
    // 全局推送节流计时。初值取"很久以前"（非 0），否则上电后首次推送会被
    // (now - lastPushMs) < ALERT_PUSH_COOLDOWN_MS 误判为"刚推过"而吞掉。
    uint32_t lastPushMs = 0x80000000UL;
    uint32_t pushCount  = 0;

    // 静音标志：由网页/串口手动清除，复位后自动失效（不写 Flash）。
    // 静音期间仍然检测告警状态（状态灯、网页横幅照常显示），
    // 只是不再蜂鸣、不再推送——用于"已知晓，别再吵"的场景。
    bool     muted      = false;
    uint32_t muteUntilMs = 0;   // 静音到期时刻（0=未静音）
};

void alert_init();
// 周期调用，检测阈值并推送
void alert_update(const GreenhouseData& d, const ControlStatus& ctrl);

// 手动推送一条（串口命令测试用）
void alert_pushTest();

// 静音/取消静音。ms=0 表示永久静音（直到下次复位或手动解除）。
// 静音只影响"蜂鸣 + 推送"，不影响告警状态本身。
void alert_mute(uint32_t ms);
void alert_unmute();
bool alert_isMuted();

const AlertState& alert_getState();
