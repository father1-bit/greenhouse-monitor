// sensor.cpp —— 大棚传感器统一接口的实现（v1.0）
//
// 已实现六路：空气温湿度(DHT11)、光照(光敏电阻模拟)、CO₂(SCD4x)、
//             土壤湿度(ADC)、pH(ADC+两点标定)、TDS/EC(ADC)
//
// 非阻塞设计：各路读取都在自己的节流窗口内执行一次，读完立刻返回。
//   唯一允许的阻塞点是 DHT11（单总线协议本身要求 ~25ms 时序），
//   它被 2s 节流包住，最坏情况是主循环每 2s 被拖慢一次，不影响执行器与网络。

#include "sensor.h"
#include "config.h"
#include <DHT.h>
#include <Wire.h>

// -------------------- 内部状态 --------------------
static GreenhouseData g_data;
static uint32_t g_lastReadMs = 0;
static bool     g_inited     = false;

// DHT11 走单总线，readTemperature() 内部依赖 delay 时序，不能用非阻塞方式替代
static DHT dht(PIN_DHT, DHT_TYPE);

// ============================================================
//  各路读取函数
//  返回值语义（三态，必须区分）：
//    READ_OK      本次读到有效值
//    READ_SKIP    未到本路的读取间隔，本轮跳过（**不是失败**，状态应保持不变）
//    READ_FAIL    到了该读的时刻但读取失败（状态置 STALE）
// ============================================================
enum ReadResult : uint8_t { READ_OK, READ_SKIP, READ_FAIL };

// 节流：返回 true 表示本次可以读
static bool throttle(uint32_t& lastMs, uint32_t intervalMs) {
    uint32_t now = millis();
    if (now - lastMs < intervalMs) return false;
    lastMs = now;
    return true;
}

// --- 空气温湿度（DHT11）---
static ReadResult read_air() {
    static uint32_t lastMs = 0;
    if (!throttle(lastMs, AIR_READ_MS)) return READ_SKIP;
    // DHT11 单次读取约阻塞 25ms（内部拉低总线 + 等 40 位数据），
    // 这是唯一允许的阻塞点；放在 2s 节流之后，主循环里最多每 2s 被拖慢一次。
    float t = dht.readTemperature();
    float h = dht.readHumidity();
    if (isnan(t) || isnan(h)) {
        static uint32_t lastWarnMs = 0;
        // 失败限流打印：DHT11 偶发超时很常见，不要每轮刷屏
        if (millis() - lastWarnMs > 10000) {
            lastWarnMs = millis();
            Serial.printf("[Sensor] DHT11 读取失败：核对 DATA=GPIO%d、%dΩ 上拉、VCC=3V3\n",
                          PIN_DHT, DHT_PULLUP_OHM);
        }
        return READ_FAIL;
    }
    // DHT11 量程 0-50°C / 20-90%RH，超量程说明数据不可信
    if (t < -10.0f || t > 60.0f || h < 0.0f || h > 100.0f) {
        Serial.printf("[Sensor] DHT11 数据超量程: %.1f°C %.1f%%\n", t, h);
        return READ_FAIL;
    }
    g_data.airTempC    = t;
    g_data.airHumidity = h;
    return READ_OK;
}

// ============================================================
//  ADC 公共辅助
// ============================================================

// 过采样 + 中值：一次调用做 ADC_OVERSAMPLE 次采样，去掉最高最低各 2 个后取平均。
// 为什么要中值而不是纯平均：水泵、继电器吸合瞬间会在电源上打出尖峰，
// 纯平均会被单个尖峰拉偏；去掉极值再平均能把这类偶发干扰剔掉。
static uint16_t adcReadFiltered(uint8_t pin) {
    static uint16_t samples[ADC_OVERSAMPLE];

    for (uint8_t i = 0; i < ADC_OVERSAMPLE; i++) {
        samples[i] = analogRead(pin);
    }
    // 插入排序：16 个元素的开销可以忽略，且不占栈（sort 小数组用插入排序足够）
    for (uint8_t i = 1; i < ADC_OVERSAMPLE; i++) {
        uint16_t v = samples[i];
        int8_t j = i - 1;
        while (j >= 0 && samples[j] > v) {
            samples[j + 1] = samples[j];
            j--;
        }
        samples[j + 1] = v;
    }
    // 去掉前后各 2 个极端值
    uint32_t sum = 0;
    for (uint8_t i = 2; i < ADC_OVERSAMPLE - 2; i++) sum += samples[i];
    return (uint16_t)(sum / (ADC_OVERSAMPLE - 4));
}

// 把原始 ADC 值按两点线性映射到目标区间
static float mapLinear(float raw, float rawLow, float rawHigh, float outLow, float outHigh) {
    if (rawHigh == rawLow) return NAN;           // 标定点重合，除零保护
    float t = (raw - rawLow) / (rawHigh - rawLow);
    return outLow + t * (outHigh - outLow);
}

// --- 光照（光敏电阻，模拟量）---
// 光敏电阻分压输出：光照越强 → 阻值越小 → AO 电压越低 → ADC 值越低。
// 注意与 BH1750 的根本区别：这里给出的是"相对光照百分比"，不是真实 Lux。
// 光敏电阻的光照-阻值曲线是非线性的，用两点线性标定只是为了得到可比趋势。
static ReadResult read_light() {
    if (!LDR_CALIBRATED) return READ_FAIL;   // 未标定：交给 sensor_read_all() 标 NOT_CALIBRATED

    static uint32_t lastMs = 0;
    if (!throttle(lastMs, LIGHT_READ_MS)) return READ_SKIP;

    uint16_t raw = adcReadFiltered(PIN_LIGHT_LDR);

    // 强光 ADC 低、暗光 ADC 高，映射到 0~100%
    float pct = mapLinear(raw, (float)LDR_DARK_RAW, (float)LDR_BRIGHT_RAW, 0.0f, 100.0f);
    if (isnan(pct)) {
        Serial.println("[Sensor] 光照标定点重合，检查 LDR_DARK_RAW / LDR_BRIGHT_RAW");
        return READ_FAIL;
    }

    g_data.lightRaw = (int)raw;
    g_data.lightPct = constrain(pct, 0.0f, 100.0f);
    return READ_OK;
}

// --- 水箱水位（Water Sensor，电阻式探针）---
// 原理与光敏一致：浸水越深 → 导通面积越大 → 等效电阻越小 → ADC 值越低。
// 用途：水位过低时禁止水泵启动，防止空转烧泵。
static ReadResult read_water() {
    if (!WATER_CALIBRATED) return READ_FAIL;   // 未标定：交给 sensor_read_all() 标 NOT_CALIBRATED

    static uint32_t lastMs = 0;
    if (!throttle(lastMs, WATER_READ_MS)) return READ_SKIP;

    uint16_t raw = adcReadFiltered(PIN_WATER_LEVEL);

    // 干（低 ADC，约 0）→ 0%，浸入水中（高 ADC，约 1355）→ 100%
    float pct = mapLinear(raw, (float)WATER_DRY_RAW, (float)WATER_WET_RAW, 0.0f, 100.0f);
    if (isnan(pct)) {
        Serial.println("[Sensor] 水位标定点重合，检查 WATER_DRY_RAW / WATER_WET_RAW");
        return READ_FAIL;
    }

    g_data.waterRaw = (int)raw;
    g_data.waterPct = constrain(pct, 0.0f, 100.0f);
    g_data.waterLow = (g_data.waterPct < WATER_LOW_PCT);
    return READ_OK;
}

// --- 土壤 pH ---
static ReadResult read_ph() {
    if (!PH_CALIBRATED) return READ_FAIL;   // 未标定：交给 sensor_read_all() 标 NOT_CALIBRATED

    static uint32_t lastMs = 0;
    if (!throttle(lastMs, PH_READ_MS)) return READ_SKIP;

    float raw = adcReadFiltered(PIN_SOIL_PH);
    // 有分压时还原到模块实际输出电平对应的等效 ADC 值
    if (PH_DIVIDER != 1.0f) raw *= PH_DIVIDER;

    float ph = mapLinear(raw,
                        (float)PH_NEUTRAL_RAW, (float)PH_ACID_RAW,
                        PH_NEUTRAL_VALUE, PH_ACID_VALUE);

    if (isnan(ph) || ph < PH_MIN || ph > PH_MAX) {
        Serial.printf("[Sensor] pH 换算结果异常: %.2f（原始 %.0f），检查标定点\n", ph, raw);
        return READ_FAIL;
    }
    g_data.soilPh = ph;
    return READ_OK;
}

// --- 水导 / TDS（TDS Meter V1.0）---
// 换算链路：ADC 原始值 → 电压 V → 三次多项式得 ppm → 温度补偿到 25°C → 折算 µS/cm
static ReadResult read_ec() {
    static uint32_t lastMs = 0;
    if (!throttle(lastMs, EC_READ_MS)) return READ_SKIP;

    uint16_t raw = adcReadFiltered(PIN_SOIL_EC);

    // ① ADC → 电压
    float v = (float)raw * TDS_VREF / TDS_ADC_MAX;

    // ② TDS Meter V1.0 的官方三次多项式（模块手册给出，按 5V 供电标定）
    //    TDS = (133.42V³ - 255.86V² + 857.39V) × 0.5
    float tds = (133.42f * v * v * v - 255.86f * v * v + 857.39f * v) * 0.5f;

    // ③ 温度补偿到 25°C
    //    没有土壤温度探头，用空气温度近似（已知误差来源，见 config.h）
    if (TDS_TC_ENABLED) {
        float t = g_data.airTempC;
        if (isnan(t)) {
            // 空气温度还没读到：本轮不做补偿，也不报错，等 DHT11 就绪后自然生效。
            // 注意这里只能"原值输出"，不能假装补偿过——下游要能分辨。
            static uint32_t lastWarnMs = 0;
            if (millis() - lastWarnMs > 30000) {
                lastWarnMs = millis();
                Serial.println("[Sensor] EC 温度补偿未生效：空气温度尚不可用，当前为原始换算值");
            }
        } else {
            float factor = 1.0f + TDS_TC_COEF * (t - TDS_REF_TEMP);
            // 因子超出合理范围说明温度数据不可信：放弃本轮补偿并报失败，
            // 而不是把 factor 钳到极小值（那样会把 TDS 放大十倍，比不补偿更糟）。
            if (factor < TDS_TC_FACTOR_MIN || factor > TDS_TC_FACTOR_MAX) {
                static uint32_t lastWarnMs = 0;
                if (millis() - lastWarnMs > 10000) {
                    lastWarnMs = millis();
                    Serial.printf("[Sensor] EC 补偿因子异常 %.2f（气温 %.1f°C），本轮丢弃\n",
                                  factor, t);
                }
                return READ_FAIL;
            }
            tds /= factor;
        }
    }

    // ④ 越界判定：负值或远超量程说明接线/供电有问题
    if (tds < 0.0f) {
        Serial.printf("[Sensor] TDS 换算为负（%.1f），检查模块供电与 AO 接线\n", tds);
        return READ_FAIL;
    }
    if (tds > TDS_WARN_PPM) {
        // 超过公式有效上限：数值仍保留以便观察趋势，但明确提示不可信
        static uint32_t lastWarnMs = 0;
        if (millis() - lastWarnMs > 10000) {
            lastWarnMs = millis();
            Serial.printf("[Sensor] TDS 超出有效范围（%.0fppm > %.0f），数值仅供趋势参考\n",
                          tds, TDS_WARN_PPM);
        }
    }

    g_data.soilTdsPpm = tds;
    g_data.soilEcUs   = tds * TDS_TO_EC;
    return READ_OK;
}

// --- 烟雾 / 可燃气体（MQ-2，模拟量）---
// MQ-2 是加热丝 + 气敏电阻：加热丝需 5V 供电（约 150mA），气敏电阻随烟雾浓度降低阻值，
// 经板上分压后从 AO 输出模拟电压。浓度越高，AO 电压越高。
// ⚠️ 5V 供电时 AO 最高可达 4~5V，超过 ESP32 ADC 的 3.3V 量程，必须 1:1 分压后再接 GPIO。
// ⚠️ MQ 系列需要预热（加热丝升温到工作温度），上电初期读数会持续漂移，不能当准数用。
static uint32_t s_smokeBootMs = 0;

static void smokeInit() {
    if (!SMOKE_ENABLED) return;
    pinMode(PIN_SMOKE, INPUT);
    s_smokeBootMs = millis();
    Serial.printf("[Sensor] MQ-2 烟雾传感器就绪（GPIO%d，1:%.0f 分压），预热 %dms\n",
                  PIN_SMOKE, SMOKE_DIVIDER, SMOKE_WARMUP_MS);
}

static ReadResult read_smoke() {
    if (!SMOKE_ENABLED) return READ_FAIL;

    static uint32_t lastMs = 0;
    if (!throttle(lastMs, SMOKE_READ_MS)) return READ_SKIP;

    int raw = adcReadFiltered(PIN_SMOKE);
    g_data.smokeRaw = raw;

    // 预热期内读数不可信，但仍然记录下来（便于观察漂移），状态标为 STALE 而不是 OK
    bool warmedUp = (millis() - s_smokeBootMs) >= SMOKE_WARMUP_MS;

    // 把分压后的 ADC 值按洁净/报警两点线性映射到 0~100%
    // 注意：这是**相对百分比**，不是真实浓度（ppm）。MQ-2 的输出与浓度是非线性的，
    //      要得到 ppm 需要查标定曲线并做温湿度补偿，本项目不做。
    float span = (float)SMOKE_ALARM_RAW - (float)SMOKE_CLEAN_RAW;
    float pct;
    if (fabsf(span) < 1.0f) {
        pct = 0.0f;   // 标定值配置错误（两点重合），避免除零
    } else {
        pct = ((float)raw - (float)SMOKE_CLEAN_RAW) / span * 100.0f;
    }
    if (pct < 0.0f)   pct = 0.0f;
    if (pct > 100.0f) pct = 100.0f;

    g_data.smokePct   = pct;
    g_data.smokeAlarm = (raw >= SMOKE_ALARM_RAW);

    if (!warmedUp) {
        static uint32_t lastWarnMs = 0;
        if (millis() - lastWarnMs > 15000) {
            lastWarnMs = millis();
            Serial.printf("[Sensor] MQ-2 预热中（%.0fs/%.0fs），读数仅供参考\n",
                          (millis() - s_smokeBootMs) / 1000.0f, SMOKE_WARMUP_MS / 1000.0f);
        }
        return READ_FAIL;   // 预热期不置 OK，避免下游把它当真值
    }
    return READ_OK;
}

// ============================================================
//  对外接口实现
// ============================================================

void sensor_init() {
    // 上电先把所有通道标记为"未接通"，读到有效值后再升级为 OK
    for (uint8_t i = 0; i < SENSOR_CHANNEL_COUNT; i++) {
        g_data.status[i] = SENSOR_NOT_CONNECTED;
    }
    g_data.readCount  = 0;
    g_data.errorCount = 0;

    // --- 空气温湿度：DHT11 ---
    // 注意：DHT11 手册要求上电后 1 秒内不发读取命令。
    // DHT 库的 begin() 通过 (millis() - MIN_INTERVAL) 让第一次读取"立即"可执行，
    // 并不保证稳定期；本工程靠 setup 里 delay(500) + AIR_READ_MS(2000) 达成，
    // 实际首次读取发生在上电 ~1.5s 之后，满足要求。
    dht.begin();
    Serial.printf("[Sensor] DHT11 初始化完成（GPIO%d，%dΩ 上拉）\n", PIN_DHT, DHT_PULLUP_OHM);

    // --- 烟雾：MQ-2（模拟量，GPIO37 经分压）---
    smokeInit();

    // --- 模拟量：配置 ADC 公共参数 ---
    analogReadResolution(ADC_RESOLUTION);
    analogSetAttenuation(ADC_ATTENUATION);
    // 纯输入脚无需 pinMode，但显式声明 INPUT 便于阅读与排查
    pinMode(PIN_WATER_LEVEL, INPUT);
    pinMode(PIN_SOIL_PH, INPUT);
    pinMode(PIN_SOIL_EC, INPUT);
    pinMode(PIN_LIGHT_LDR, INPUT);
    Serial.printf("[Sensor] ADC 配置完成：%d 位、衰减 %d、过采样 %d 次\n",
                  ADC_RESOLUTION, (int)ADC_ATTENUATION, ADC_OVERSAMPLE);
    Serial.printf("[Sensor] 光照=GPIO%d  水位=GPIO%d  pH=GPIO%d  TDS=GPIO%d\n",
                  PIN_LIGHT_LDR, PIN_WATER_LEVEL, PIN_SOIL_PH, PIN_SOIL_EC);

    if (!PH_CALIBRATED) {
        Serial.println("[Sensor] ⚠️ pH 未标定（PH_CALIBRATED=false），该通道将报 NOT_CALIBRATED");
    }
    if (!WATER_CALIBRATED) {
        Serial.println("[Sensor] ⚠️ 水箱水位未标定（WATER_CALIBRATED=false），该通道将报 NOT_CALIBRATED");
    }
    if (!LDR_CALIBRATED) {
        Serial.println("[Sensor] ⚠️ 光照未标定（LDR_CALIBRATED=false），该通道将报 NOT_CALIBRATED");
    }

    g_inited = true;
    Serial.println("[Sensor] 初始化完成（标定状态见上方警告）");
}

bool sensor_read_all() {
    if (!g_inited) return false;

    uint32_t now = millis();
    // 整轮节流：未到间隔直接返回，不重复打数据
    if (now - g_lastReadMs < SENSOR_READ_MS) return false;
    g_lastReadMs = now;

    bool anyOk = false;
    struct { SensorChannel ch; ReadResult (*fn)(); } table[] = {
        { SENSOR_AIR,   read_air   },
        { SENSOR_LIGHT, read_light },
        { SENSOR_WATER, read_water },
        { SENSOR_PH,    read_ph    },
        { SENSOR_EC,    read_ec    },
        { SENSOR_SMOKE, read_smoke },
    };

    for (auto& e : table) {
        ReadResult r = e.fn();

        if (r == READ_SKIP) {
            // 本路还没到自己的读取间隔（例如 CO₂ 5s、整轮 2s）：
            // **状态保持原样**。早期版本这里当成失败，导致 CO2 状态每 2 秒在
            // OK/STALE 之间翻转，手机上数值跟着闪。
            continue;
        }

        if (r == READ_OK) {
            g_data.status[e.ch] = SENSOR_OK;
            anyOk = true;
        } else if (e.ch == SENSOR_PH && !PH_CALIBRATED) {
            // pH 是"能读到、但不敢给数"：与"读了失败"要区分开，否则会被误判为传感器坏了
            g_data.status[e.ch] = SENSOR_NOT_CALIBRATED;
        } else if (e.ch == SENSOR_WATER && !WATER_CALIBRATED) {
            // 水位同理：未标定时百分比没有意义
            g_data.status[e.ch] = SENSOR_NOT_CALIBRATED;
        } else if (e.ch == SENSOR_LIGHT && !LDR_CALIBRATED) {
            // 光敏电阻同样需要两点标定才能给出有意义的百分比
            g_data.status[e.ch] = SENSOR_NOT_CALIBRATED;
        } else {
            // 读过但没读到 → 陈旧；从没读到过 → 保持"未接通"
            if (g_data.status[e.ch] == SENSOR_OK) g_data.status[e.ch] = SENSOR_STALE;
        }
    }

    if (anyOk) {
        g_data.readCount++;
        g_data.lastReadMs = now;
    } else {
        g_data.errorCount++;
    }
    return anyOk;
}

const GreenhouseData& sensor_get_data() { return g_data; }

// 打印辅助：无效值（NAN）显示 "--"，避免串口一片 nan 看不出哪路坏了
static void fmtF(char* out, size_t n, float v, uint8_t decimals) {
    if (isnan(v)) snprintf(out, n, "--");
    else          snprintf(out, n, "%.*f", decimals, v);
}

void sensor_print(const GreenhouseData& d) {
    char airT[8], airH[8], lightPct[8], waterPct[8], ph[8], ec[8], tds[8], smoke[8];
    fmtF(airT,     sizeof(airT),     d.airTempC,     1);
    fmtF(airH,     sizeof(airH),     d.airHumidity,  1);
    fmtF(waterPct, sizeof(waterPct), d.waterPct,     0);
    fmtF(ph,       sizeof(ph),       d.soilPh,       2);
    fmtF(ec,       sizeof(ec),       d.soilEcUs,     0);
    fmtF(tds,      sizeof(tds),      d.soilTdsPpm,   0);
    fmtF(smoke,    sizeof(smoke),    d.smokePct,     0);
    fmtF(lightPct, sizeof(lightPct), d.lightPct,     0);

    // 未标定的通道明确标注，避免看着 "--" 以为是传感器坏了
    const char* phTag    = (d.status[SENSOR_PH]    == SENSOR_NOT_CALIBRATED) ? "(未标定)" : "";
    const char* waterTag = (d.status[SENSOR_WATER] == SENSOR_NOT_CALIBRATED) ? "(未标定)" : "";
    const char* lightTag = (d.status[SENSOR_LIGHT] == SENSOR_NOT_CALIBRATED) ? "(未标定)" : "";
    const char* lowTag   = d.waterLow ? " [水位低!]" : "";
    const char* smokeTag = d.smokeAlarm ? " [烟雾!]" : "";

    Serial.printf("[Sensor] 空 %s°C/%s%%  光照 %s%%%s  烟雾 %s%%%s | 水位 %s%%%s%s pH %s%s TDS %sppm EC %sµS\n",
                  airT, airH, lightPct, lightTag, smoke, smokeTag,
                  waterPct, waterTag, lowTag, ph, phTag, tds, ec);
}

// 标定辅助：直接打印标定需要的原始值（不经过换算）。
// 用途：把探头分别置于已知状态，记下这里的读数，填回 config.h 的标定宏。
void sensor_print_raw() {
    const uint16_t ecRaw = adcReadFiltered(PIN_SOIL_EC);
    float ecV = (float)ecRaw * TDS_VREF / TDS_ADC_MAX;
    // 标称量程 1000ppm 对应约 2.3V，这里给出当前电压距上限的比例，便于判断是否接近饱和
    Serial.printf("[Raw] 光照=%u  水位=%u  pH=%u  EC=%u(%.3fV，标称上限 2.30V/%.0fppm)  烟雾=%u(%.3fV)（%d 次过采样）\n",
                  adcReadFiltered(PIN_LIGHT_LDR),
                  adcReadFiltered(PIN_WATER_LEVEL),
                  adcReadFiltered(PIN_SOIL_PH),
                  ecRaw, ecV, TDS_MAX_PPM,
                  adcReadFiltered(PIN_SMOKE),
                  (float)adcReadFiltered(PIN_SMOKE) * SMOKE_VREF / SMOKE_ADC_MAX,
                  ADC_OVERSAMPLE);
}
