// alert.cpp —— 告警检测与推送实现
#include "alert.h"
#include "config.h"
#include "secrets.h"
#include "net_report.h"
#include "buzzer.h"
#include "actuator.h"
#include <WiFi.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>

static AlertState g_alert;

// 逐个告警的重发计时（各自独立，不会因为一个告警触发就重置另一个）
// ⚠️ 初值必须是"很久以前"，不能是 0：push() 用 (now - lastMs) 做节流，
//    若初值为 0，上电后 10 分钟内 (now - 0) < ALERT_MIN_INTERVAL_MS 恒成立，
//    首次告警会被静默吞掉（曾经踩过这个坑）。
static uint32_t g_lastTempPushMs = 0x80000000UL;
static uint32_t g_lastSmokePushMs = 0x80000000UL;
static uint32_t g_lastTdsPushMs   = 0x80000000UL;
static uint32_t g_lastLightPushMs = 0x80000000UL;
static uint32_t g_lastWaterPushMs = 0x80000000UL;
static uint32_t g_lastFaultPushMs= 0x80000000UL;

static bool g_webhookFailedBefore = false;
static uint32_t g_webhookPausedAt = 0;    // 进入失败退避的时刻

void alert_init() {
    Serial.printf("[Alert] 阈值：气温≥%.0f°C  烟雾原始≥%d  TDS≥%.0fppm  光照<%.0f%%  水位≤%.0f%%\n",
                  ALERT_TEMP_HIGH_C, SMOKE_ALARM_RAW, ALERT_TDS_HIGH_PPM,
                  ALERT_LIGHT_LOW_PCT, WATER_LOW_PCT);
    if (WEBHOOK_ENABLED) {
        Serial.printf("[Alert] 外网推送已启用（%s）\n", WEBHOOK_HOST);
        Serial.println("[Alert] ⚠️ 需要真正的外网；手机热点通常没有，失败会自动退避");
    }
}

// ===== 企业微信 / 钉钉 webhook 推送 =====
// 两者消息体格式相同：{"msgtype":"text","text":{"content":"..."}}
// 失败退避：连续失败 3 次后暂停推送 10 分钟，避免每次主循环都去等 HTTP 超时
static bool postWebhook(const String& text) {
    if (!WEBHOOK_ENABLED) return false;
    if (WiFi.status() != WL_CONNECTED) return false;
    if (g_webhookFailedBefore) {
        if (millis() - g_webhookPausedAt < 600000) return false;   // 10 分钟退避
        g_webhookFailedBefore = false;
        Serial.println("[Alert] 外网推送退避结束，恢复尝试");
    }

    HTTPClient http;
    String url = String("https://") + WEBHOOK_HOST + WEBHOOK_PATH;
    http.setTimeout(3000);            // 超时短一点，别把主循环拖太久
    http.begin(url);
    http.addHeader("Content-Type", "application/json");

    // 钉钉对**完全相同内容**的消息会静默去重（返回 errcode:0 但手机不弹），
    // 表现为"第一次收到，之后内容一样就都不弹"。
    // 解决：给每条消息加唯一后缀（运行毫秒数），保证内容各不相同。
    // 放在末尾用括号，不干扰正文可读性。
    char uniq[24];
    snprintf(uniq, sizeof(uniq), " (%lu)", (unsigned long)millis());

    StaticJsonDocument<512> doc;
    doc["msgtype"] = "text";
    doc["text"]["content"] = text + uniq;
    String body;
    serializeJson(doc, body);

    int code = http.POST(body);

    // 钉钉/企微的关键行为：**请求被限流或拒绝时 HTTP 仍是 200**，
    // 真正的结果在响应体的 errcode 字段里（如 {"errcode":130101,"errmsg":"send too fast"}）。
    // 早期版本只判断 HTTP 状态码，导致推送被钉钉丢弃却打印"成功"，
    // 表现为"第一条收到、后续都收不到但串口说成功"。
    String resp = (code > 0 && code < 400) ? http.getString() : String("");

    if (code <= 0) {
        Serial.printf("[Alert] webhook 连接失败: %s (code=%d)\n",
                      http.errorToString(code).c_str(), code);
    } else if (code >= 400) {
        Serial.printf("[Alert] webhook HTTP %d: %s\n", code, resp.c_str());
    }
    http.end();

    // 解析业务返回值：errcode=0 才是真成功
    bool bizOk = false;
    if (code > 0 && code < 400) {
        StaticJsonDocument<256> rsp;
        if (deserializeJson(rsp, resp) == DeserializationError::Ok && rsp.containsKey("errcode")) {
            int errcode = rsp["errcode"] | -1;
            if (errcode == 0) {
                bizOk = true;
            } else {
                Serial.printf("[Alert] webhook 被拒: errcode=%d errmsg=%s\n",
                              errcode, (const char*)(rsp["errmsg"] | "?"));
            }
        } else {
            // 没带 errcode：可能不是钉钉/企微，按 HTTP 状态处理
            bizOk = true;
        }
    }

    if (bizOk) return true;

    static uint8_t fails = 0;
    if (++fails >= 3) {
        g_webhookFailedBefore = true;
        g_webhookPausedAt = millis();
        fails = 0;
        Serial.println("[Alert] webhook 连续失败，暂停外网推送 10 分钟");
    }
    return false;
}

static void push(const char* level, const String& text, uint32_t& lastMs) {
    uint32_t now = millis();
    if (now - lastMs < ALERT_MIN_INTERVAL_MS) return;   // 同类告警 10 分钟内不重发
    // 全局节流：两次任意推送至少隔开，防止多个告警同时触发时 flooding
    if (now - g_alert.lastPushMs < ALERT_PUSH_COOLDOWN_MS) return;

    lastMs = now;
    g_alert.lastPushMs = now;
    g_alert.pushCount++;

    // 静音期间不推送，但仍记录次数与串口日志（便于确认检测本身是好的）
    if (g_alert.muted) {
        Serial.printf("[Alert] (静音中，不推送) %s: %s\n", level, text.c_str());
        return;
    }

    net_publishAlert(level, text.c_str());
    Serial.printf("[Alert] %s: %s\n", level, text.c_str());

    if (postWebhook(String("[sensor] ") + text)) {
        Serial.println("[Alert] 外网推送成功");
    }
}

// ---------- 静音控制 ----------
void alert_mute(uint32_t ms) {
    g_alert.muted = true;
    g_alert.muteUntilMs = (ms == 0) ? 0 : (millis() + ms);
    if (ms == 0) Serial.println("[Alert] 告警已静音（永久，直到复位或手动解除）");
    else         Serial.printf("[Alert] 告警已静音 %lu 秒\n", (unsigned long)(ms / 1000));
}

void alert_unmute() {
    g_alert.muted = false;
    g_alert.muteUntilMs = 0;
    Serial.println("[Alert] 告警静音已解除");
}

bool alert_isMuted() { return g_alert.muted; }

void alert_update(const GreenhouseData& d, const ControlStatus& ctrl) {
    AlertLevel worst = ALERT_NONE;

    // ===== 温度过高 =====
    if (!isnan(d.airTempC)) {
        if (!g_alert.tempHigh && d.airTempC >= ALERT_TEMP_HIGH_C) {
            g_alert.tempHigh = true;
            char buf[96];
            snprintf(buf, sizeof(buf), "气温过高 %.1f°C（阈值 %.0f°C）",
                     d.airTempC, ALERT_TEMP_HIGH_C);
            push("warn", buf, g_lastTempPushMs);
        } else if (g_alert.tempHigh && d.airTempC <= ALERT_TEMP_HIGH_RESTORE) {
            g_alert.tempHigh = false;
            Serial.printf("[Alert] 气温恢复正常 %.1f°C\n", d.airTempC);
        }
    }
    if (g_alert.tempHigh) worst = ALERT_WARN;

    // ===== 烟雾 / 可燃气体（MQ-2）=====
    if (!isnan(d.smokePct)) {
        if (!g_alert.smokeAlarm && d.smokeAlarm) {
            g_alert.smokeAlarm = true;
            char buf[96];
            snprintf(buf, sizeof(buf), "检测到烟雾/可燃气体（%d%%，原始 %d）",
                     (int)d.smokePct, d.smokeRaw);
            push("fault", buf, g_lastSmokePushMs);
        } else if (g_alert.smokeAlarm && !d.smokeAlarm) {
            g_alert.smokeAlarm = false;
            Serial.printf("[Alert] 烟雾告警解除（%d%%）\n", (int)d.smokePct);
        }
    }
    if (g_alert.smokeAlarm) worst = ALERT_FAULT;   // 烟雾按最高等级处理

    // ===== 光照过低（需要补光）=====
    // 只在光照通道有效时判断；未标定时 lightPct 为 NaN，不会误触发。
    if (d.status[SENSOR_LIGHT] == SENSOR_OK && !isnan(d.lightPct)) {
        if (!g_alert.lightLow && d.lightPct < ALERT_LIGHT_LOW_PCT) {
            g_alert.lightLow = true;
            char buf[96];
            snprintf(buf, sizeof(buf), "光照过低 %.1f%%（低于 %.0f%%，已开启补光）",
                     d.lightPct, ALERT_LIGHT_LOW_PCT);
            push("warn", buf, g_lastLightPushMs);
        } else if (g_alert.lightLow && d.lightPct > ALERT_LIGHT_LOW_RESTORE) {
            g_alert.lightLow = false;
            Serial.printf("[Alert] 光照恢复 %.1f%%，关闭补光\n", d.lightPct);
        }
    }
    if (g_alert.lightLow && worst < ALERT_WARN) worst = ALERT_WARN;

    // ===== 水箱水位过低 =====
    if (!isnan(d.waterPct) && d.status[SENSOR_WATER] == SENSOR_OK) {
        if (!g_alert.waterLow && d.waterLow) {
            g_alert.waterLow = true;
            char buf[96];
            snprintf(buf, sizeof(buf), "水箱水位过低 %.0f%%（低于 %.0f%%，已禁止水泵）",
                     d.waterPct, WATER_LOW_PCT);
            push("warn", buf, g_lastWaterPushMs);
        } else if (g_alert.waterLow && !d.waterLow) {
            g_alert.waterLow = false;
            Serial.printf("[Alert] 水位恢复 %.0f%%\n", d.waterPct);
        }
    }

    // ===== TDS / EC 过高（水质矿化度偏高）=====
    // 只在 EC 通道有效时判断，避免拿未接传感器的 0 值误报。
    if (d.status[SENSOR_EC] == SENSOR_OK && !isnan(d.soilTdsPpm)) {
        if (!g_alert.tdsHigh && d.soilTdsPpm >= ALERT_TDS_HIGH_PPM) {
            g_alert.tdsHigh = true;
            char buf[96];
            snprintf(buf, sizeof(buf), "TDS 过高 %.0fppm（阈值 %.0f，约 %.0fµS）",
                     d.soilTdsPpm, ALERT_TDS_HIGH_PPM,
                     isnan(d.soilEcUs) ? 0.0f : d.soilEcUs);
            push("warn", buf, g_lastTdsPushMs);
        } else if (g_alert.tdsHigh && d.soilTdsPpm <= ALERT_TDS_HIGH_RESTORE) {
            g_alert.tdsHigh = false;
            Serial.printf("[Alert] TDS 恢复正常 %.0fppm\n", d.soilTdsPpm);
        }
    }
    if (g_alert.tdsHigh && worst < ALERT_WARN) worst = ALERT_WARN;

    // ===== 控制策略故障锁存（保留） =====
    if (ctrl.mode == CTRL_FAULT) {
        if (!g_alert.controlFault) {
            g_alert.controlFault = true;
            push("fault", "控制策略故障锁存，请检查设备",
                 g_lastFaultPushMs);
        }
        worst = ALERT_FAULT;
    } else if (g_alert.controlFault) {
        g_alert.controlFault = false;
        Serial.println("[Alert] 控制故障锁存已清除");
    }

    g_alert.worst = worst;
    g_alert.anyActive = (worst != ALERT_NONE);

    // ===== 本地蜂鸣器：有新告警时响，带冷却防吵 =====
    // 只在"从无告警变为有告警"的那一刻响，避免持续告警时一直叫。
    // ⚠️ lastBeepMs 初值必须是"很久以前"，不能是 0——否则上电后 60 秒内的
    //    首次告警会被 (now - 0) < BUZZER_ALERT_COOLDOWN_MS 拦掉，蜂鸣器不响。
    static bool prevAnyActive = false;
    static uint32_t lastBeepMs = 0x80000000UL;
    if (g_alert.anyActive && !prevAnyActive) {
        uint32_t now = millis();
        if (now - lastBeepMs >= BUZZER_ALERT_COOLDOWN_MS) {
            lastBeepMs = now;
            if (g_alert.muted) {
                Serial.println("[Alert] (静音中，不鸣叫)");
            } else if (worst == ALERT_FAULT) {
                buzzer.beepError();
            } else {
                buzzer.beepAlert();
            }
        }
    }
    prevAnyActive = g_alert.anyActive;

    // ===== 烟雾联动：关水泵 + 开风扇 =====
    // 安全逻辑：检测到烟雾/可燃气体时，立即停水泵（避免电机电刷打火引燃），
    // 并启动风扇排风。只做一次动作，靠状态判断避免每轮重复调用。
    static bool smokeActionDone = false;
    if (g_alert.smokeAlarm) {
        if (!smokeActionDone) {
            smokeActionDone = true;
            Serial.println("[Alert] 烟雾联动：关闭水泵 + 启动风扇");
            actuator_off(ACT_PUMP);
            actuator_on(ACT_FAN);
        }
    } else {
        smokeActionDone = false;   // 告警解除后允许下次再联动
    }
}

void alert_pushTest() {
    // 绕过节流直接推一条，用于验证 webhook 配置是否正确
    net_publishAlert("info", "测试推送");
    Serial.println("[Alert] 测试推送已发出（MQTT）");
    if (postWebhook("[sensor] 测试推送"))
        Serial.println("[Alert] 测试推送成功（外网）");
    else
        Serial.println("[Alert] 测试推送失败（检查 WEBHOOK_HOST/PATH 与外网）");
}

const AlertState& alert_getState() { return g_alert; }
