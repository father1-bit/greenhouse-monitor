// actuator.cpp —— 两路执行器实现（水泵 / 舵机通风窗）
//
// 两路驱动方式完全不同：
//   水泵：继电器开关。L 档模块，LOW=吸合。
//         ⚠️ 门锁 README 记录过：H/L 跳线帽没真正拨到 L 侧，表现为"没反应"。
//   通风窗：SG90 舵机，靠 50Hz PWM 的脉宽定位。
//         舵机不是马达，不能用继电器通断电驱动——断电它只会失去保持力矩。

#include "actuator.h"
#include "config.h"

// 名称表（与 ActuatorId 顺序对应）
static const char* ACT_NAMES[ACT_COUNT] = { "水泵", "通风窗", "风扇" };

static ActuatorState g_act[ACT_COUNT];

// ============================================================
//  底层写入
// ============================================================

// 继电器类执行器：**关闭时置高阻，而不是输出高电平**
//
// 实测依据（这套模块的输入是 5V 光耦回路：5V → 限流电阻 → 光耦LED → IN）：
//   ① IN 接 GND  → 压差 5V，光耦导通 → 继电器吸合
//   ② IN 悬空    → 回路断开，无电流   → 继电器释放
//   ③ IN 接 3.3V → 压差仅 1.7V，仍足以点亮光耦 → 继电器**依然吸合**
// 所以用 3.3V 高电平"关"是关不掉的——这正是"网页点了关闭但过一会儿又启动/关不掉"的原因。
// 唯一可靠的关闭方式：把引脚切回 INPUT（高阻），等效于"IN 悬空"。
//
// 两路继电器：跳线帽都在 H 端，极性一致（低电平吸合）
static inline void writeRelayPin(uint8_t pin, bool on, uint8_t onLevel) {
    digitalWrite(pin, on ? onLevel : !onLevel);
    pinMode(pin, OUTPUT);
}

static inline void writePumpRelay(bool on) {
    writeRelayPin(PIN_PUMP, on, PUMP_ON_LEVEL);
}

static inline void writeFanRelay(bool on) {
    writeRelayPin(PIN_FAN, on, FAN_ON_LEVEL);
}

// 通风窗：舵机角度 → 脉宽 → LEDC 占空比
// SG90 标准：0.5ms = 0°，2.5ms = 180°，线性插值
static uint32_t servoDutyForAngle(uint8_t angle) {
    if (angle > 180) angle = 180;
    // 脉宽（微秒）
    float us = 500.0f + (angle / 180.0f) * 2000.0f;
    // 占空比 = 脉宽 / 周期(20ms) * (2^res - 1)
    const uint32_t maxDuty = (1UL << SERVO_RES_BITS) - 1;
    return (uint32_t)((us / 20000.0f) * maxDuty);
}

static void servoWriteAngle(uint8_t angle) {
    ledcWrite(SERVO_LEDC_CH, servoDutyForAngle(angle));
}

// ============================================================
//  初始化
// ============================================================

void actuator_init() {
    // ---------- 水泵：置高阻（释放） ----------
    // 该模块"拉高"关不掉，只有高阻才释放，详见 writeRelay 的实测说明。
    writePumpRelay(false);
    g_act[ACT_PUMP] = ActuatorState();

    // ---------- 通风窗：配置 LEDC 并归到关闭角度 ----------
    // ledcSetup 返回实际频率，返回 0 表示配置失败（频率/分辨率超出硬件能力）。
    // 失败时通道没有定时器，ledcAttachPin 挂上去也不会有波形，表现为"舵机完全不动"。
    double actualFreq = ledcSetup(SERVO_LEDC_CH, SERVO_FREQ_HZ, SERVO_RES_BITS);
    if (actualFreq == 0) {
        Serial.printf("[Actuator] ⚠️ LEDC 配置失败：ch=%d freq=%dHz res=%dbit\n",
                      SERVO_LEDC_CH, SERVO_FREQ_HZ, SERVO_RES_BITS);
    } else {
        Serial.printf("[Actuator] LEDC OK：ch=%d 实际频率=%.1fHz 分辨率=%dbit\n",
                      SERVO_LEDC_CH, actualFreq, SERVO_RES_BITS);
    }
    ledcAttachPin(PIN_SERVO, SERVO_LEDC_CH);
    servoWriteAngle(SERVO_ANGLE_CLOSED);
    Serial.printf("[Actuator] 舵机归位：%d° → duty=%lu\n",
                  SERVO_ANGLE_CLOSED, (unsigned long)servoDutyForAngle(SERVO_ANGLE_CLOSED));
    // ⚠️ SG90 没有缓动：给定角度后会立刻以最大扭矩转向目标位置。
    //    如果上电时窗扇正处于开位，这次归位会成为一次"猛拽"，
    //    机械上可能损伤窗扇或舵机齿轮。延时只是让 PWM 先稳定，无法避免冲击；
    //    根治办法是选上电时窗扇已在关闭位置，或改用带缓动的数字舵机。
    delay(SERVO_SETTLE_MS);
    g_act[ACT_VENT] = ActuatorState();

    // ---------- 风扇：同水泵，置高阻（释放） ----------
    writeFanRelay(false);
    g_act[ACT_FAN] = ActuatorState();

    Serial.printf("[Actuator] 初始化完成：水泵=GPIO%d（继电器），通风窗=GPIO%d（舵机），风扇=GPIO%d（继电器）\n",
                  PIN_PUMP, PIN_SERVO, PIN_FAN);
    Serial.printf("[Actuator] 水泵限制：单次最长 %lums（无冷却期，可立即重启）\n",
                  (unsigned long)PUMP_MAX_ON_MS);
    Serial.printf("[Actuator] 通风温控：≥%.0f°C 开窗（%d°），≤%.0f°C 关窗（%d°）\n",
                  FAN_ON_TEMP_C, SERVO_ANGLE_OPEN, FAN_OFF_TEMP_C, SERVO_ANGLE_CLOSED);
}

// ============================================================
//  开关动作
// ============================================================

bool actuator_on(ActuatorId id) {
    if (id >= ACT_COUNT) return false;
    ActuatorState& a = g_act[id];

    // ⚠️ 硬件必须**无条件**写一次，不能因为"状态已经是开"就提前 return。
    //    与 actuator_off 同理：状态与硬件可能不同步（如继电器被外部干扰、触点未释放），
    //    若走幂等短路，用户点"开"时硬件永远不会被驱动，表现为"点了没反应"。
    uint32_t now = millis();

    if (id == ACT_PUMP) {
        writePumpRelay(true);
    } else if (id == ACT_FAN) {
        writeFanRelay(true);
    } else {
        servoWriteAngle(SERVO_ANGLE_OPEN);
        a.moving      = true;                 // 舵机需要时间转到目标角度
        a.moveStartMs = now;
    }

    if (a.on) return true;                    // 状态本来就是开：硬件已补写，直接返回

    a.on        = true;
    a.onSinceMs = now;
    Serial.printf("[Actuator] %s 开启\n", ACT_NAMES[id]);
    return true;
}

bool actuator_off(ActuatorId id) {
    if (id >= ACT_COUNT) return false;
    ActuatorState& a = g_act[id];

    // ⚠️ 硬件必须**无条件**写一次，不能因为"状态已经是关"就提前 return。
    //    原因：固件状态可能因为超时保护自动置为 OFF，而继电器因电平问题实际仍在吸合。
    //    此时用户点关闭，若走幂等短路，硬件永远不会被操作，表现为"关不掉"。
    if (id == ACT_PUMP) {
        writePumpRelay(false);
    } else if (id == ACT_FAN) {
        writeFanRelay(false);
    } else {
        servoWriteAngle(SERVO_ANGLE_CLOSED);
        a.moving      = true;
        a.moveStartMs = millis();
    }

    if (!a.on) return true;                   // 状态本来就是关的：硬件已补写，直接返回

    uint32_t now = millis();
    a.totalOnMs += now - a.onSinceMs;
    a.on        = false;
    a.lastOffMs = now;
    Serial.printf("[Actuator] %s 关闭（本次开启 %lums）\n",
                  ACT_NAMES[id], (unsigned long)(now - a.onSinceMs));
    return true;
}

void actuator_set_auto(ActuatorId id, bool enable) {
    if (id >= ACT_COUNT) return;
    g_act[id].autoMode = enable;
    Serial.printf("[Actuator] %s 自动模式：%s\n", ACT_NAMES[id], enable ? "ON" : "OFF");
}

// ---------- 舵机扫动测试 ----------
// 用于排查"舵机完全不动"：让 GPIO32 输出覆盖整个脉宽范围，
// 若舵机仍不动，说明信号线没通（固件侧已由 LEDC 诊断日志确认有波形）。
static bool     sweepActive = false;
static uint8_t  sweepAngle  = 0;
static bool     sweepUp     = true;
static uint32_t sweepLastMs = 0;

void actuator_servoSweepStart() {
    sweepActive  = true;
    sweepAngle   = 0;
    sweepUp      = true;
    sweepLastMs  = millis();
    servoWriteAngle(0);
    Serial.println("[Actuator] 舵机扫动测试开始：0° → 180° → 0°，每步 20ms");
}

// 由 actuator_update 推进（非阻塞）
static void servoSweepUpdate(uint32_t now) {
    if (!sweepActive) return;
    if (now - sweepLastMs < 20) return;
    sweepLastMs = now;

    if (sweepUp) {
        if (sweepAngle >= 180) { sweepUp = false; }
        else sweepAngle += 2;
    } else {
        if (sweepAngle <= 0) {
            sweepActive = false;
            servoWriteAngle(SERVO_ANGLE_CLOSED);
            Serial.println("[Actuator] 舵机扫动测试结束，已回到关闭角度");
            return;
        }
        sweepAngle -= 2;
    }
    servoWriteAngle(sweepAngle);
}

// ============================================================
//  周期更新
// ============================================================

void actuator_update(float airTempC) {
    uint32_t now = millis();

    servoSweepUpdate(now);

    // ===== 水泵：超时保护 =====
    if (g_act[ACT_PUMP].on) {
        uint32_t runMs = now - g_act[ACT_PUMP].onSinceMs;
        if (runMs >= PUMP_MAX_ON_MS) {
            Serial.printf("[Actuator] ⚠️ 水泵运行达上限 %lums，强制关闭\n",
                          (unsigned long)PUMP_MAX_ON_MS);
            actuator_off(ACT_PUMP);
        }
    }

    // ===== 舵机：移动状态推进 =====
    // 舵机转到位需要时间，这段时间记为 moving。到时间后清除标志。
    // 注意：这里只是记录"已到位"，不重复写角度（重复写会让舵机抖动）。
    if (g_act[ACT_VENT].moving && (now - g_act[ACT_VENT].moveStartMs >= SERVO_MOVE_MS)) {
        g_act[ACT_VENT].moving = false;
    }

    // 说明：原先这里有一段"输出锁存一致性检查"，靠 digitalRead 判断引脚是否被误写成吸合电平。
    // 改为高阻关闭后，关闭态引脚是 INPUT，digitalRead 读到的是外部电平而非锁存值，
    // 这项检查已失去意义，故移除。真正的保护改为"关闭即置高阻"这一条路径。

    // ===== 通风窗：温控回差 =====
    if (g_act[ACT_VENT].autoMode && !isnan(airTempC)) {
        if (!g_act[ACT_VENT].on && airTempC >= FAN_ON_TEMP_C) {
            actuator_on(ACT_VENT);
        } else if (g_act[ACT_VENT].on && airTempC <= FAN_OFF_TEMP_C) {
            actuator_off(ACT_VENT);
        }
    }
}

// ============================================================
//  查询与打印
// ============================================================

bool actuator_is_on(ActuatorId id)   { return id < ACT_COUNT && g_act[id].on; }
bool actuator_is_auto(ActuatorId id) { return id < ACT_COUNT && g_act[id].autoMode; }

bool actuator_is_blocked(ActuatorId id) {
    // 冷却期已取消：水泵不再有"冷却中被拒绝"的状态
    (void)id;
    return false;
}

void actuator_print() {
    uint32_t now = millis();
    for (uint8_t i = 0; i < ACT_COUNT; i++) {
        const ActuatorState& a = g_act[i];
        if (a.on) {
            Serial.printf("[Actuator] %s: ON %lums%s", ACT_NAMES[i],
                          (unsigned long)(now - a.onSinceMs),
                          a.autoMode ? " (auto)" : "");
            if (i == ACT_PUMP) {
                Serial.printf(" [剩余 %ldms]", (long)PUMP_MAX_ON_MS - (long)(now - a.onSinceMs));
            }
            if (a.moving) Serial.print(" [转动中]");
            Serial.println();
        } else {
            Serial.printf("[Actuator] %s: OFF%s%s%s\n", ACT_NAMES[i],
                          a.autoMode ? " (auto)" : "",
                          actuator_is_blocked((ActuatorId)i) ? " [冷却中]" : "",
                          a.moving ? " [转动中]" : "");
        }
    }
}
