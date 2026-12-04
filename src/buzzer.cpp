// buzzer.cpp —— 有源蜂鸣器实现（从门锁项目复用）
#include "buzzer.h"
#include "config.h"

BuzzerModule buzzer;

// 鸣叫段：on=false 表示静音等待
struct BeepSeg { bool on; uint16_t ms; };

static BeepSeg   segs[BUZZER_MAX_SEGS];
static uint8_t   segCount = 0;
static uint8_t   segIdx   = 0;
static uint32_t  segStart = 0;

// 有源蜂鸣器：SIG 高电平鸣叫
static inline void writeBuzzer(bool on) {
    digitalWrite(PIN_BUZZER, on ? HIGH : LOW);
}

// 启动一个鸣叫序列（非阻塞）
static void startBeep(const BeepSeg* pattern, uint8_t n) {
    segCount = (n > BUZZER_MAX_SEGS) ? BUZZER_MAX_SEGS : n;
    for (uint8_t i = 0; i < segCount; i++) segs[i] = pattern[i];
    segIdx   = 0;
    segStart = millis();
    writeBuzzer(segs[0].on);
}

void BuzzerModule::init() {
    pinMode(PIN_BUZZER, OUTPUT);
    writeBuzzer(false);          // 上电保持静音
    Serial.printf("[Buzzer] 有源蜂鸣器初始化完成（GPIO%d，SIG 串 %dΩ）\n",
                  PIN_BUZZER, BUZZER_SERIES_OHM);
}

void BuzzerModule::beepShort() {
    static const BeepSeg p[] = { { true, 100 } };
    startBeep(p, 1);
}

void BuzzerModule::beepLong() {
    static const BeepSeg p[] = { { true, 1000 } };
    startBeep(p, 1);
}

void BuzzerModule::beepError() {
    // 三短声：响 100ms / 停 100ms ×3
    static const BeepSeg p[] = {
        { true, 100 }, { false, 100 },
        { true, 100 }, { false, 100 },
        { true, 100 }, { false, 100 }
    };
    startBeep(p, 6);
}

void BuzzerModule::beepAlert() {
    // 两声长鸣：告警音，比 beepError 更醒目
    static const BeepSeg p[] = {
        { true, 300 }, { false, 150 },
        { true, 300 }, { false, 150 }
    };
    startBeep(p, 4);
}

void BuzzerModule::off() {
    segCount = 0;
    segIdx   = 0;
    writeBuzzer(false);
}

bool BuzzerModule::isBusy() { return segIdx < segCount; }

void BuzzerModule::update() {
    if (segIdx >= segCount) return;            // 无进行中的序列

    uint32_t now = millis();
    if (now - segStart < segs[segIdx].ms) return;

    segIdx++;
    segStart = now;
    if (segIdx >= segCount) {
        writeBuzzer(false);                    // 收尾确保静音
        return;
    }
    writeBuzzer(segs[segIdx].on);
}
