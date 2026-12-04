#include <Arduino.h>
#include <Wire.h>
#include "config.h"
#include "sensor.h"
#include "actuator.h"
#include "control.h"
#include "alert.h"
#include "net_report.h"
#include "web_server.h"
#include "grow_light.h"
#include "buzzer.h"

// ============================================================
//  智能大棚系统 —— 主程序（v1.3）
//  六路传感器 + 两路执行器 + 闭环控制 + 手机端（Web / MQTT / 外网推送）
//  WS2812 现为**补光灯**（原状态指示功能已删除）
// ============================================================

// 标定模式：true 时每 2s 额外打印原始 ADC 值，用于测 SOIL_*_RAW / PH_*_RAW
#define PRINT_RAW_CALIB  true

// ===== 串口命令（调试用；手机端命令走 Web/MQTT）=====
static char   cmdBuf[32];
static uint8_t cmdLen = 0;

static void printHelp() {
    Serial.println("串口命令: pump on|off | fan on|off|auto（通风窗舵机）| wind on|off（风扇）| alert mute|unmute | servo sweep | beep | beep alert | status | pushed");
    Serial.println("手机端:   同一 WiFi 下浏览器打开 http://<板子IP>/");
}

// 统一动作执行（供串口/Web/MQTT 三处共用）
// arg 语义：
//   ""/"toggle" → 切换当前状态（手机页面按钮用）
//   "on"        → 明确开启
//   "off"       → 明确关闭
static bool execAction(const char* cmd, const char* arg) {
    // 排查用：任何一次动作都留下调用痕迹（含参数），便于定位"自己启动"的来源
    Serial.printf("[execAction] cmd=%s arg=%s\n", cmd, arg);
    bool wantOn  = (strcmp(arg, "on") == 0);
    bool wantOff = (strcmp(arg, "off") == 0);
    bool explicit_ = wantOn || wantOff;

    // ⚠️ 幂等短路：显式 on/off 且设备已处于目标状态时，直接返回成功、不再执行。
    //    这是为了挡住"手机网页重复重发同一条命令"（曾出现每 30 秒自动发一次 pump on，
    //    表现为水泵超时关闭后又被重新打开，看起来像"自己启动"）。
    //    注意：actuator_on/off 内部本身会无条件写一次硬件，所以这里短路不会造成状态不同步。
    if (strcmp(cmd, "pump") == 0) {
        if (wantOn && actuator_is_on(ACT_PUMP)) {
            Serial.println("[CMD] 水泵已是开启状态，忽略重复的开启命令");
            return true;
        }
        if (wantOff && !actuator_is_on(ACT_PUMP)) {
            Serial.println("[CMD] 水泵已是关闭状态，忽略重复的关闭命令");
            return true;
        }
    } else if (strcmp(cmd, "wind") == 0) {
        if (wantOn && actuator_is_on(ACT_FAN)) {
            Serial.println("[CMD] 风扇已是开启状态，忽略重复的开启命令");
            return true;
        }
        if (wantOff && !actuator_is_on(ACT_FAN)) {
            Serial.println("[CMD] 风扇已是关闭状态，忽略重复的关闭命令");
            return true;
        }
    }

    if (strcmp(cmd, "pump") == 0) {
        if (wantOff) { actuator_off(ACT_PUMP); return true; }
        if (wantOn) {
            if (!control_isPumpAllowed(sensor_get_data())) {
                Serial.println("[CMD] 水位过低，拒绝启动水泵");
                return false;
            }
            return actuator_on(ACT_PUMP);
        }
        // 无参数：切换
        if (actuator_is_on(ACT_PUMP)) { actuator_off(ACT_PUMP); return true; }
        if (!control_isPumpAllowed(sensor_get_data())) {
            Serial.println("[CMD] 水位过低，拒绝启动水泵");
            return false;
        }
        return actuator_on(ACT_PUMP);
    }
    if (strcmp(cmd, "fan") == 0) {
        // 命令名保持 "fan" 以兼容手机页面/MQTT，实际驱动的是通风窗舵机
        if (wantOff) { actuator_off(ACT_VENT); return true; }
        if (wantOn)  { return actuator_on(ACT_VENT); }
        if (actuator_is_on(ACT_VENT)) { actuator_off(ACT_VENT); return true; }
        return actuator_on(ACT_VENT);
    }
    if (strcmp(cmd, "wind") == 0) {
        // 风扇（继电器，GPIO26）：与通风窗舵机是两路独立执行器
        if (wantOff) { actuator_off(ACT_FAN); return true; }
        if (wantOn)  { return actuator_on(ACT_FAN); }
        if (actuator_is_on(ACT_FAN)) { actuator_off(ACT_FAN); return true; }
        return actuator_on(ACT_FAN);
    }
    if (strcmp(cmd, "alert") == 0) {
        // 告警静音：只停蜂鸣与推送，告警检测本身照常
        if (strcmp(arg, "mute") == 0)   { alert_mute(0);   return true; }
        if (strcmp(arg, "unmute") == 0) { alert_unmute();  return true; }
        return false;
    }
    (void)explicit_;
    return false;
}

static void handleSerialCommand(const char* line) {
    if (strcmp(line, "pump on") == 0) {
        if (!control_isPumpAllowed(sensor_get_data())) {
            Serial.println("[CMD] 水位过低，拒绝启动水泵");
        } else if (actuator_on(ACT_PUMP)) {
            // 成功
        } else {
            Serial.println("[CMD] 水泵启动被拒绝");
        }
    } else if (strcmp(line, "pump off") == 0) {
        actuator_off(ACT_PUMP);
    } else if (strcmp(line, "fan on") == 0) {
        actuator_on(ACT_VENT);
    } else if (strcmp(line, "fan off") == 0) {
        actuator_off(ACT_VENT);
    } else if (strcmp(line, "fan auto") == 0) {
        actuator_set_auto(ACT_VENT, !actuator_is_auto(ACT_VENT));
    } else if (strcmp(line, "wind on") == 0) {
        actuator_on(ACT_FAN);
    } else if (strcmp(line, "wind off") == 0) {
        actuator_off(ACT_FAN);
    } else if (strcmp(line, "alert mute") == 0) {
        alert_mute(0);
    } else if (strcmp(line, "alert unmute") == 0) {
        alert_unmute();
    } else if (strcmp(line, "adcscan") == 0) {
        // 排查用：一次性打印所有模拟引脚的原始 ADC 值。
        // 用途：判断"某一路读 0"到底是引脚损坏，还是传感器本身没输出。
        // 正常板子上，接好的通道会给出与 [Raw] 行一致的值；未接的通道读 0 或噪声。
        const uint8_t pins[] = {32, 33, 34, 35, 36, 39};
        Serial.print("[ADCScan]");
        for (uint8_t i = 0; i < sizeof(pins); i++) {
            Serial.printf("  GPIO%d=%u", pins[i], analogRead(pins[i]));
        }
        Serial.println();
    } else if (strcmp(line, "status") == 0) {
        sensor_print(sensor_get_data());
        actuator_print();
        const ControlStatus& c = control_getStatus();
        Serial.printf("[Control] 模式=%d 水位=%s(%.0f%%) TDS=%s(%.0fppm)\n",
                      (int)c.mode,
                      c.waterLow ? "低" : "正常",
                      isnan(c.lastWaterPct) ? 0.0f : c.lastWaterPct,
                      c.tdsHigh ? "过高" : "正常",
                      isnan(c.lastTdsPpm) ? 0.0f : c.lastTdsPpm);
        const NetStatus& n = net_getStatus();
        Serial.printf("[Net] WiFi=%s IP=%s RSSI=%d MQTT=%s 上报=%u次\n",
                      n.wifiConnected ? "OK" : "DOWN", n.ip.c_str(), n.rssi,
                      n.mqttConnected ? "OK" : "DOWN", (unsigned)n.reportCount);
        const AlertState& a = alert_getState();
        Serial.printf("[Alert] 气温高=%d 烟雾=%d TDS高=%d 光照低=%d 故障=%d 已推送=%u次%s\n",
                      a.tempHigh, a.smokeAlarm, a.tdsHigh, a.lightLow, a.controlFault,
                      (unsigned)a.pushCount, a.muted ? " [静音中]" : "");
    } else if (strcmp(line, "pushed") == 0) {
        alert_pushTest();
    } else if (strcmp(line, "beep") == 0) {
        // 测试蜂鸣器：短鸣 + 长鸣 + 告警音
        buzzer.beepShort();
        Serial.println("[CMD] 蜂鸣器测试：短鸣");
    } else if (strcmp(line, "servo sweep") == 0) {
        actuator_servoSweepStart();
    } else if (strcmp(line, "beep alert") == 0) {
        buzzer.beepAlert();
        Serial.println("[CMD] 蜂鸣器测试：告警音");
    } else if (strcmp(line, "help") == 0 || line[0] == '?') {
        printHelp();
    } else {
        Serial.printf("[CMD] 未知命令: %s\n", line);
        printHelp();
    }
}

static void pollSerial() {
    while (Serial.available()) {
        char c = Serial.read();
        if (c == '\n' || c == '\r') {
            if (cmdLen > 0) {
                cmdBuf[cmdLen] = '\0';
                handleSerialCommand(cmdBuf);
                cmdLen = 0;
            }
        } else if (cmdLen < sizeof(cmdBuf) - 1) {
            cmdBuf[cmdLen++] = c;
        }
    }
}

void setup() {
    // ⚠️ 上电第一件事：把两路继电器拉到"释放"电平。
    //    两路极性不同（见 config.h 的 PUMP_ON_LEVEL / FAN_ON_LEVEL），各自取反。
    digitalWrite(PIN_PUMP, !PUMP_ON_LEVEL);
    pinMode(PIN_PUMP, OUTPUT);
    digitalWrite(PIN_FAN, !FAN_ON_LEVEL);
    pinMode(PIN_FAN, OUTPUT);

    Serial.begin(SERIAL_BAUD);
    delay(500);
    Serial.println("\n=== Smart Greenhouse System (v1.3) ===");

    // 执行器初始化（继电器电平已在上方抢跑，这里做剩余配置）
    actuator_init();
    grow_light_init();
    buzzer.init();

    Wire.begin(I2C_SDA, I2C_SCL);
    Serial.printf("[BOOT] I2C: SDA=%d SCL=%d\n", I2C_SDA, I2C_SCL);

    sensor_init();
    control_init();
    alert_init();

    net_init();     // WiFi 连接是非阻塞的，这里只发起
    web_init();
    net_setCommandHandler(execAction);
    web_setCommandHandler(execAction);

    Serial.println("System Ready.");
    printHelp();
}

void loop() {
    static uint32_t lastRawMs = 0;
    static uint32_t lastActMs = 0;

    const GreenhouseData& d = sensor_get_data();

    pollSerial();

    if (sensor_read_all()) {
        sensor_print(d);
    }

    // ===== 控制层（100ms）=====
    if (millis() - lastActMs >= 100) {
        lastActMs = millis();
        actuator_update(d.airTempC);
        control_update(d);          // 策略评估：能看到执行器最新状态
    }

    // ===== 告警检测 =====
    alert_update(d, control_getStatus());

    // ===== 网络 + 上报（内部各自节流）=====
    net_update(d, control_getStatus());

    // ===== 手机页面 =====
    web_update(d, control_getStatus(), alert_getState(), net_getStatus());

    // ===== 补光灯（光照过低时点亮，由 alert 的光照告警状态驱动）=====
    grow_light_update(alert_getState().lightLow);

    // ===== 蜂鸣器（非阻塞推进，必须每轮调用）=====
    buzzer.update();

    // ===== 标定辅助 =====
    if (PRINT_RAW_CALIB && millis() - lastRawMs >= 2000) {
        lastRawMs = millis();
        sensor_print_raw();
    }
}
