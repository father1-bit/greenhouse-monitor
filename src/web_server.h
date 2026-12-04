// web_server.h —— 手机网页端（保留门锁 WebServer 框架，换数据字段）
//
// 门锁的做法很实用：手机连同一 WiFi，浏览器打开板子 IP 就能用，
// 不需要装 App、不需要 broker。这套框架保留下来。

#pragma once
#include <Arduino.h>
#include "sensor.h"
#include "control.h"
#include "alert.h"
#include "net_report.h"

void web_init();
void web_update(const GreenhouseData& d, const ControlStatus& ctrl,
                const AlertState& alert, const NetStatus& net);
// 注册命令处理入口（main.cpp 提供，与 MQTT 共用同一套动作）
void web_setCommandHandler(CommandHandler handler);
