// net_report.h —— WiFi + MQTT 上报（由门锁 mqtt_module 改造而来）
//
// 保留了门锁框架里的这些经过实战验证的部分：
//   - WiFi 连接 + 断开重连
//   - PubSubClient 连接、订阅命令主题、Last Will "offline"
//   - "连续 N 次连接失败就放弃重连"的节流（门锁实测：broker 不在时
//     单次 connect() 阻塞约 3 秒，会把主循环卡死，键盘扫描被饿死）
//
// 去掉了对大棚无意义的部分：
//   - HMAC-SHA256 验签、nonce 去重、NTP 时间窗（防"伪造开门"用的，
//     大棚指令被伪造的后果只是多浇点水，不值得付 NTP 依赖的代价）

#pragma once
#include <Arduino.h>
#include "sensor.h"
#include "control.h"

// 网络状态（给 Web 页和 LED 用）
struct NetStatus {
    bool     wifiConnected = false;
    bool     mqttConnected = false;
    String   ip;
    int      rssi          = 0;
    uint32_t lastReportMs  = 0;
    uint32_t reportCount   = 0;
    uint32_t mqttFailCount = 0;
};

// 命令回调：收到 JSON 命令时调用。返回 true 表示已处理。
typedef bool (*CommandHandler)(const char* cmd, const char* arg);

void net_init();
void net_update(const GreenhouseData& d, const ControlStatus& ctrl);

// 注册命令处理函数（Web 与 MQTT 共用）
void net_setCommandHandler(CommandHandler handler);

// 主动发布（告警、执行器状态等外部触发用）
bool net_publishSensor(const GreenhouseData& d);
bool net_publishAlert(const char* level, const char* msg);
bool net_publishState(const char* json);

const NetStatus& net_getStatus();
