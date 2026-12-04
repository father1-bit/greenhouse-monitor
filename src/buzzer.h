// buzzer.h —— 有源蜂鸣器（从门锁项目复用）
//
// 门锁项目的蜂鸣器是"有源蜂鸣器模块"：给高电平就响，不需要 PWM。
// SIG 串 1kΩ 限流（门锁实测口径）。
//
// 非阻塞设计：所有鸣叫都是 millis 计时的状态机，update() 必须每轮调用。
// 门锁踩过的坑：阻塞式 delay() 会让键盘扫描饿死，这里坚决不用。

#pragma once
#include <Arduino.h>

class BuzzerModule {
public:
    void init();
    void update();          // 非阻塞推进，必须每轮 loop 调用

    void beepShort();       // 短鸣 100ms：操作确认
    void beepLong();        // 长鸣 1000ms：重要告警
    void beepError();       // 三短声：错误
    void beepAlert();       // 两声长鸣：告警（超温/CO₂高/水位低）

    void off();             // 立即静音
    bool isBusy();          // 是否正在鸣叫
};

extern BuzzerModule buzzer;
