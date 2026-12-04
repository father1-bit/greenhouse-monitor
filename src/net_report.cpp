// net_report.cpp —— WiFi + MQTT 上报实现
#include "net_report.h"
#include "config.h"
#include "secrets.h"
#include <WiFi.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>

static WiFiClient   g_wifiClient;
static PubSubClient g_mqtt(g_wifiClient);
static NetStatus    g_net;
static String       g_cmdTopic;
static String       g_mac;
static CommandHandler g_handler = nullptr;
static bool         g_onlineReported = false;

// 标记位精度（JSON）
static inline float cleanNaN(float v) { return isnan(v) ? 0.0f : v; }

static String macFlat() {
    uint8_t m[6];
    esp_read_mac(m, ESP_MAC_WIFI_STA);
    char s[13];
    sprintf(s, "%02X%02X%02X%02X%02X%02X", m[0], m[1], m[2], m[3], m[4], m[5]);
    return String(s);
}

void net_setCommandHandler(CommandHandler handler) { g_handler = handler; }

// 把 MQTT 收到的 payload 交给统一命令处理
// ⚠️ 必须挡住 retained 旧命令：
//   若手机 App 发布命令时带了 retain 标志，broker 会把这条消息存下来，
//   之后每次订阅（板子重连、WiFi 波动、复位）都会**立刻重投一次**。
//   表现就是"过一会儿水泵自己启动"，而且关掉后过一阵又启动。
//   PubSubClient 的回调不暴露 retain 标志，因此用时间窗兜底：
//   连接成功后的 MQTT_CMD_IGNORE_MS 内收到的命令一律丢弃。
static uint32_t g_mqttConnMs = 0;
static bool     g_ignoreEarlyCmd = false;

static void onMqttMessage(char* topic, uint8_t* payload, unsigned int length) {
    String msg;
    msg.reserve(length);
    for (unsigned int i = 0; i < length; i++) msg += (char)payload[i];

    // 刚连上就来的消息 = broker 重投的 retained 旧命令，丢弃
    if (g_ignoreEarlyCmd && (millis() - g_mqttConnMs) < MQTT_CMD_IGNORE_MS) {
        Serial.printf("[MQTT] 丢弃 retained 旧命令（连接后 %lums）：%s\n",
                      (unsigned long)(millis() - g_mqttConnMs), msg.c_str());
        return;
    }

    Serial.printf("[MQTT] <- %s\n", msg.c_str());

    StaticJsonDocument<256> doc;
    if (deserializeJson(doc, msg) != DeserializationError::Ok) {
        Serial.println("[MQTT] JSON 解析失败，忽略");
        return;
    }
    const char* cmd = doc["cmd"] | "";
    const char* arg = doc["arg"] | "";
    if (g_handler && strlen(cmd) > 0) {
        bool ok = g_handler(cmd, arg);
        net_publishState(ok ? "{\"ack\":\"ok\"}" : "{\"ack\":\"rejected\"}");
    }
}

static bool connectWifiOnce() {
    if (WiFi.status() == WL_CONNECTED) return true;
    Serial.printf("[Net] 连接 WiFi %s ...\n", WIFI_SSID);
    WiFi.mode(WIFI_STA);
    WiFi.setSleep(false);   // 关闭省电，提高手机热点兼容性（门锁实测结论）
    WiFi.begin(WIFI_SSID, WIFI_PASS);
    return false;           // 非阻塞：不在这里死等，由 update() 轮询
}

static bool connectMqtt() {
    String clientId = String("gh_") + g_mac + "_" + String(random(1000, 9999));
    // Last Will：掉线后 broker 自动发 offline，手机端能立刻知道设备失联
    if (g_mqtt.connect(clientId.c_str(), nullptr, nullptr,
                       "{\"online\":false}", 1, true, "{\"online\":false}")) {
        g_mqtt.subscribe(g_cmdTopic.c_str());
        g_mqttConnMs = millis();
        g_ignoreEarlyCmd = true;    // 订阅后短时间内到达的都是 retained 旧命令
        Serial.printf("[MQTT] 已连接并订阅 %s\n", g_cmdTopic.c_str());
        if (!g_onlineReported) {
            g_mqtt.publish(MQTT_TOPIC_STATE, "{\"online\":true}", true);
            g_onlineReported = true;
        }
        g_net.mqttFailCount = 0;
        return true;
    }
    Serial.printf("[MQTT] 连接失败 rc=%d\n", g_mqtt.state());
    return false;
}

void net_init() {
    g_mac = macFlat();
    g_cmdTopic = String(MQTT_TOPIC_CMD_PREFIX) + g_mac;
    Serial.printf("[Net] MAC=%s 命令主题=%s\n", g_mac.c_str(), g_cmdTopic.c_str());

    connectWifiOnce();

    g_mqtt.setServer(MQTT_HOST, MQTT_PORT);
    g_mqtt.setCallback(onMqttMessage);
    g_mqtt.setKeepAlive(30);
    // ⚠️ 关键：PubSubClient 的 MQTT_SOCKET_TIMEOUT 默认是 15 秒。
    //    broker 不在线时 connect() 是同步阻塞的，3 次重连 = 45 秒主循环卡死，
    //    期间水泵超时保护、舵机控制、传感器读取全部停摆。
    //    这里压到 3 秒：全局最坏阻塞 3×3=9 秒，且失败后退避不再重试。
    g_mqtt.setSocketTimeout(MQTT_SOCKET_TIMEOUT_S);
}

void net_update(const GreenhouseData& d, const ControlStatus& ctrl) {
    uint32_t now = millis();

    // ===== WiFi =====
    wl_status_t ws = WiFi.status();
    g_net.wifiConnected = (ws == WL_CONNECTED);
    if (g_net.wifiConnected) {
        g_net.ip   = WiFi.localIP().toString();
        g_net.rssi = WiFi.RSSI();
    } else {
        // 非阻塞重连：每 WIFI_RETRY_MS 尝试一次，绝不死循环等待
        static uint32_t lastTry = 0;
        if (now - lastTry >= WIFI_RETRY_MS) {
            lastTry = now;
            Serial.println("[Net] WiFi 断开，重试连接");
            WiFi.disconnect();
            connectWifiOnce();
        }
        g_net.mqttConnected = false;
        return;
    }

    // ===== MQTT =====
    if (!g_mqtt.connected()) {
        g_net.mqttConnected = false;
        // 门锁经验：连续失败 3 次就停手，避免每次 connect() 阻塞 3 秒拖垮主循环
        static uint32_t lastTry = 0;
        if (g_net.mqttFailCount >= 3) return;
        if (now - lastTry >= 5000) {
            lastTry = now;
            if (!connectMqtt()) {
                g_net.mqttFailCount++;
                if (g_net.mqttFailCount >= 3) {
                    Serial.println("[MQTT] 连续 3 次失败，停止重连（不影响 Web 页面与本地控制）");
                }
            }
        }
        return;
    }
    g_net.mqttConnected = true;
    g_mqtt.loop();

    // ===== 周期上报 =====
    if (now - g_net.lastReportMs >= REPORT_SENSOR_MS) {
        g_net.lastReportMs = now;
        net_publishSensor(d);
        g_net.reportCount++;
    }
}

bool net_publishSensor(const GreenhouseData& d) {
    if (!g_mqtt.connected() && !g_net.mqttConnected) return false;

    StaticJsonDocument<512> doc;
    doc["t"]   = cleanNaN(d.airTempC);
    doc["rh"]  = cleanNaN(d.airHumidity);
    doc["light"] = cleanNaN(d.lightPct);   // 相对光照 %（光敏电阻，非真实 Lux）
    doc["water"] = cleanNaN(d.waterPct);
    doc["ph"]  = cleanNaN(d.soilPh);
    doc["tds"] = cleanNaN(d.soilTdsPpm);
    doc["ec"]  = cleanNaN(d.soilEcUs);
    doc["smoke"] = cleanNaN(d.smokePct);
    // 每路有效性，手机端据此判断哪些值可以显示
    doc["ok_air"]   = d.status[SENSOR_AIR]   == SENSOR_OK;
    doc["ok_light"] = d.status[SENSOR_LIGHT] == SENSOR_OK;
    doc["ok_water"] = d.status[SENSOR_WATER] == SENSOR_OK;
    doc["ok_ph"]    = d.status[SENSOR_PH]    == SENSOR_OK;
    doc["ok_ec"]    = d.status[SENSOR_EC]    == SENSOR_OK;
    doc["ok_smoke"] = d.status[SENSOR_SMOKE] == SENSOR_OK;

    char buf[512];
    size_t n = serializeJson(doc, buf, sizeof(buf));
    return g_mqtt.publish(MQTT_TOPIC_SENSOR, (const uint8_t*)buf, n, false);
}

bool net_publishAlert(const char* level, const char* msg) {
    if (!g_mqtt.connected()) return false;
    StaticJsonDocument<256> doc;
    doc["level"] = level;   // info / warn / fault
    doc["msg"]   = msg;
    doc["ts"]    = millis() / 1000;
    char buf[256];
    size_t n = serializeJson(doc, buf, sizeof(buf));
    return g_mqtt.publish(MQTT_TOPIC_ALERT, (const uint8_t*)buf, n, false);
}

bool net_publishState(const char* json) {
    if (!g_mqtt.connected()) return false;
    return g_mqtt.publish(MQTT_TOPIC_STATE, json, false);
}

const NetStatus& net_getStatus() { return g_net; }
