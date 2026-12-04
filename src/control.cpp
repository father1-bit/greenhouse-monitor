// control.cpp —— 大棚安全保护策略
//
// 本项目从"自动浇水"改为"水位保护"：
//   原设计依赖土壤湿度传感器判断是否浇水，但本项目没有该硬件，
//   因此改为更务实的目标：**水位过低时禁止水泵启动**，防止空转烧泵。
//
// 职责边界（重要）：
//   本模块**只决定"允不允许动作"**，实际开关继电器交给 actuator 模块。
//   这样安全限制（水泵 30s 上限、20s 冷却）永远由 actuator 兜底。

#include "control.h"
#include "actuator.h"
#include "config.h"

static ControlStatus g_status;

void control_init() {
    g_status.mode = CTRL_IDLE;

    Serial.println("[Control] 安全策略：");
    Serial.printf("[Control]   水位 < %.0f%% → 禁止水泵启动（防止空转烧泵）\n", WATER_LOW_PCT);
    Serial.printf("[Control]   TDS ≥ %.0fppm → 禁止水泵启动（水质矿化度过高，避免把高盐水浇进棚内）\n",
                  ALERT_TDS_HIGH_PPM);
    Serial.printf("[Control]   水泵硬上限 %lums（由 actuator 独立执行）\n",
                  (unsigned long)PUMP_MAX_ON_MS);

    if (!WATER_CALIBRATED) {
        Serial.println("[Control] ⚠️ 水位未标定，水位保护**不会生效**（无法判断水位高低）");
    }
}

void control_update(const GreenhouseData& d) {
    bool waterUsable = (d.status[SENSOR_WATER] == SENSOR_OK) && !isnan(d.waterPct);
    bool tdsUsable   = (d.status[SENSOR_EC]    == SENSOR_OK) && !isnan(d.soilTdsPpm);

    g_status.waterUsable  = waterUsable;
    g_status.lastWaterPct = d.waterPct;
    g_status.waterLow     = d.waterLow;
    g_status.tdsUsable    = tdsUsable;
    g_status.lastTdsPpm   = d.soilTdsPpm;

    // TDS 过高判定（带滞回，与告警层保持一致）
    if (tdsUsable) {
        if (!g_status.tdsHigh && d.soilTdsPpm >= ALERT_TDS_HIGH_PPM) {
            g_status.tdsHigh = true;
            Serial.printf("[Control] ⚠️ TDS 过高 %.0fppm ≥ %.0f，禁止水泵启动\n",
                          d.soilTdsPpm, ALERT_TDS_HIGH_PPM);
        } else if (g_status.tdsHigh && d.soilTdsPpm <= ALERT_TDS_HIGH_RESTORE) {
            g_status.tdsHigh = false;
            Serial.printf("[Control] TDS 恢复 %.0fppm，解除水泵限制\n", d.soilTdsPpm);
        }
    } else {
        g_status.tdsHigh = false;
    }

    // ===== TDS 过高：优先级高于水位（水质问题比缺水更该拦）=====
    if (g_status.tdsHigh) {
        g_status.mode = CTRL_TDS_HIGH;
        if (actuator_is_on(ACT_PUMP)) {
            Serial.println("[Control] TDS 过高，强制停止水泵");
            actuator_off(ACT_PUMP);
        }
        return;
    }

    if (!waterUsable) {
        // 水位不可用：不拦截（否则一拔线就不能浇水了），但标记状态
        g_status.mode = CTRL_IDLE;
        return;
    }

    if (d.waterLow) {
        if (g_status.mode != CTRL_WATER_LOW) {
            Serial.printf("[Control] ⚠️ 水位过低 %.0f%% < %.0f%%，禁止水泵启动\n",
                          d.waterPct, WATER_LOW_PCT);
        }
        g_status.mode = CTRL_WATER_LOW;
        // 若水泵正在运行，立即停止
        if (actuator_is_on(ACT_PUMP)) {
            Serial.println("[Control] 水位过低，强制停止水泵");
            actuator_off(ACT_PUMP);
        }
    } else {
        g_status.mode = CTRL_IDLE;
    }
}

// 水泵是否允许启动（命令处理时调用）
bool control_isPumpAllowed(const GreenhouseData& d) {
    // ① TDS 过高：一律禁止（水质问题，浇了反而伤植物）
    if (d.status[SENSOR_EC] == SENSOR_OK && !isnan(d.soilTdsPpm)
        && d.soilTdsPpm >= ALERT_TDS_HIGH_PPM) {
        return false;
    }

    // ② 水位过低：禁止
    //    水位数据不可用时不拦截（避免拔线就无法浇水）
    if (d.status[SENSOR_WATER] != SENSOR_OK) return true;
    if (isnan(d.waterPct)) return true;
    return !d.waterLow;
}

const ControlStatus& control_getStatus() { return g_status; }
