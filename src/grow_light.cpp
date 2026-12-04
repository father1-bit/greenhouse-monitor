// grow_light.cpp —— WS2812 补光灯实现
// 沿用门锁项目的经验：Adafruit_NeoPixel 走 ESP32 RMT 硬件外设，时序稳定；
// FastLED 在本环境会走软件时钟，受 WiFi 中断影响出现乱色。
#include "grow_light.h"
#include "config.h"
#include <Adafruit_NeoPixel.h>

static Adafruit_NeoPixel strip(NUM_LEDS, PIN_LED_STRIP, NEO_GRB + NEO_KHZ800);

// 上次写入的状态，避免重复刷新同一种颜色（strip.show() 会阻塞约 30µs/颗）
static bool g_lastOn = false;
static bool g_written = false;

void grow_light_init() {
    strip.begin();
    strip.setBrightness(LED_BRIGHTNESS);
    strip.fill(strip.Color(0, 0, 0));   // 上电熄灭
    strip.show();
    Serial.printf("[Light] WS2812 补光灯初始化完成（GPIO%d，%d 颗）\n",
                  PIN_LED_STRIP, NUM_LEDS);
}

void grow_light_update(bool on) {
    if (g_written && on == g_lastOn) return;   // 状态没变，不必重刷
    g_written = true;
    g_lastOn  = on;

    if (on) {
        // 白光补光：RGB 三通道同值即白光
        strip.fill(strip.Color(255, 255, 255));
        Serial.println("[Light] 光照过低，补光灯开启");
    } else {
        strip.fill(strip.Color(0, 0, 0));
        Serial.println("[Light] 光照恢复，补光灯关闭");
    }
    strip.show();
}
