// grow_light.h —— WS2812 补光灯
//
// 原设计里这根灯带是"状态指示灯"（绿=正常/蓝呼吸=断网/黄闪=告警/红快闪=故障）。
// 现按需求改为**纯补光灯**：只在光照过低时点亮，其余时间熄灭。
// 状态指示功能已删除，系统状态改由网页/串口/MQTT 查看。
//
// 控制策略：光照 < ALERT_LIGHT_LOW_PCT 时开灯，回升到 > ALERT_LIGHT_LOW_RESTORE 时关灯。
// 开关由 alert 模块的光照告警状态驱动，这里只负责按状态点亮/熄灭。

#pragma once
#include <Arduino.h>

void grow_light_init();

// 每轮调用。on=true 点亮补光，false 熄灭。
// 非阻塞：内部按固定间隔刷新，避免每轮都刷灯带拖慢主循环。
void grow_light_update(bool on);
