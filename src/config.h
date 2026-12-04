#pragma once

// ============================================================
//  智能大棚 —— 硬件引脚与系统参数
//  由 SmartDoorLock1 派生（v2.0：DHT11 / SCD4x / 光敏电阻 / 土壤湿度 / pH / TDS
//                           + 水泵继电器 + SG90 舵机）
//  secrets.h 提供 WIFI_SSID / WIFI_PASS
// ============================================================

#include "secrets.h"

// -------------------- 传感器：模拟量（ADC1，WiFi 开启后仍可用）--------------------
// ⚠️ 仅 ADC1 可用：GPIO32-39。ADC2（GPIO0/2/4/12-15/25-27）在 WiFi 开启后 analogRead 会失败。
// ⚠️ 这些都是"纯输入脚"（无内部上拉/下拉），超压直接损坏，务必确认外设输出不超过 3.3V。
//
// 引脚分配现状（本项目实际硬件）：
//   GPIO34 → 水箱水位（原土壤湿度位置，因无土壤模块而改作水位）
//   GPIO35 → pH（未接，留空）
//   GPIO39 → TDS（已接）
//   GPIO36 → 光敏（已接）
#define PIN_WATER_LEVEL    34      // 水箱水位 AO（ADC1_CH6，纯输入）
#define PIN_SOIL_PH        35      // 土壤 pH AO（ADC1_CH7，纯输入，需外部偏置）
#define PIN_SOIL_EC        39      // 水电导率 EC AO（ADC1_CH3，纯输入，需外部偏置）

// ---------------- 水箱水位标定（Water Sensor）----------------
// 电阻式探针：浸水越深 → 导通面积越大 → 输出电压越高 → ADC 值越大。
// （注：早期注释写的"越湿ADC越低"是错的，实测方向相反，以此处为准。）
// 实测（2026-11，GPIO34，1:1 无分压）：
//   ① 探针离水、擦干 → ADC ≈ 0
//   ② 探针浸入水中（当前水深）→ ADC ≈ 1355
// ⚠️ 探头的金属部分**不要长期完全浸没**，通电状态下会电解腐蚀，缩短寿命。
// ⚠️ 这里的"湿态 1355"是把**当前水深当作满水(100%)**，水位再深会钳到 100%；
//    若以后换了水箱或有明确的高水位线，重新测一次填进来。
#define WATER_DRY_RAW      0       // 完全干燥时的 ADC 值（实测）
#define WATER_WET_RAW      1355    // 浸入水中的 ADC 值（实测，视作满水）
#define WATER_CALIBRATED   true    // 已按实测值标定
#define WATER_READ_MS      2000    // 读数节流
#define WATER_LOW_PCT      15.0f   // 低于此百分比视为"水位过低"，禁止水泵启动

// -------------------- 光照：光敏电阻（模拟）--------------------
// 光敏电阻是模拟量，占一个 ADC1 脚。GPIO36 在改用 BH1750 时腾空过，现重新启用。
#define PIN_LIGHT_LDR      36      // 光敏电阻 AO（ADC1_CH0，纯输入脚）
// 光敏电阻输出随光照增强而**电压下降**（分压接法，光越强阻值越小，AO 越低）。
// 实测（2026-11，室内环境）：遮光约 2400，强光约 500。
// ⚠️ 这是室内灯光的粗标定，室外强日照会低于 500，需要时再复测。
#define LDR_DARK_RAW       2400    // 遮光时的 ADC 值（实测）
#define LDR_BRIGHT_RAW     500     // 强光时的 ADC 值（实测）
#define LDR_CALIBRATED     true    // 已实测标定
#define LIGHT_READ_MS      1000    // 读数节流

// ---------------- ADC 公共配置 ----------------
#define ADC_RESOLUTION     12      // 12 位 → 0-4095
#define ADC_ATTENUATION    ADC_11db // 量程约 0-3.3V
#define ADC_OVERSAMPLE     16      // 每次读数内部累加次数，降噪；代价是单次读数约 1-2ms

// ---------------- 土壤湿度标定（电容式 v1.2 模块）----------------
// 电容式模块输出与含水量近似线性，但绝对电平因模块而异，必须实测两点：
//   ① 把探头插进"完全干燥"的土（或直接空气里），读 SOIL_DRY_RAW
//   ② 插进"浸透水"的土里（别浸纯水，纯水电导率低测不准），读 SOIL_WET_RAW
// 测法：上电后看串口 [Raw] 行的"土壤湿度"值，或临时把 SOIL_AUTO_CALIB 置 true 自动抓取上下限。
// 注意电容式模块是"干高湿低"（干土 ADC 值大），与电阻式相反。
#define SOIL_DRY_RAW       2900    // 干燥时的 ADC 值（占位默认值，必须实测替换）
#define SOIL_WET_RAW       1200    // 浸透时的 ADC 值（占位默认值，必须实测替换）
#define SOIL_AUTO_CALIB    false   // true=运行时自动跟踪极值当标定（适合现场快速试，但会被异常值污染）
#define SOIL_READ_MS       2000
// ⚠️ 未标定前，SOIL_DRY_RAW / SOIL_WET_RAW 是占位值，算出的百分比不可信。
//    保持 false 时土壤湿度通道报 NOT_CALIBRATED，自动浇水策略会拒绝触发（见 control.cpp）。
//    标定流程：PRINT_RAW_CALIB=true 烧录 → 看串口 [Raw] 的"土壤湿度"值 →
//      干土读数填 SOIL_DRY_RAW，浸透读数填 SOIL_WET_RAW → 本宏改 true → 重新烧录。
#define SOIL_CALIBRATED    false

// ---------------- 土壤 pH 标定（模拟 pH 模块 + 玻璃电极）----------------
// ⚠️ 供电与电平（必看，接错会打坏 ADC）：
//   常见模拟 pH 模块（BNC 版）标称供电 5V，其 AO 输出在整个 pH 区间内约 0.5~3.0V，
//   但不同批次差异很大，可能超过 3.3V。
//   当前配置：**无万用表**，因此默认加 1:1 分压（两枚 10kΩ）保护 GPIO35，
//   并把 PH_DIVIDER 设为 2.0。分压后即使 AO 是 5V，GPIO 也只看到 2.5V，安全。
//   若将来借到万用表量得 AO 全程 ≤3.3V，可去掉分压并把 PH_DIVIDER 改回 1.0。
//   另：模块 5V 供电时 AO 相对 GND 的电位可能带偏置，电极未标定时读数无意义，属正常。
#define PH_DIVIDER         2.0f    // 1:1 分压（10kΩ + 10kΩ）；直连时改 1.0
#define PH_NEUTRAL_RAW     2048    // pH=7.00 缓冲液时读到的 ADC 值（必须实测）
#define PH_ACID_RAW        2900    // pH=4.00 缓冲液时读到的 ADC 值（必须实测）
#define PH_ACID_VALUE      4.00f   // 上面对应的标准液 pH
#define PH_NEUTRAL_VALUE   7.00f   // 上面对应的标准液 pH
// 线性换算：pH = 中性pH + (RAW - 中性RAW) * (酸pH - 中性pH) / (酸RAW - 中性RAW)
// 若你的模块方向相反（酸液读数更低），把两个 RAW 值对调即可，公式不用改。
#define PH_CALIBRATED      false   // ⚠️ 未实测标定前保持 false，pH 通道会报 NOT_CALIBRATED 而不是给假数据
#define PH_READ_MS         2000
#define PH_MIN             0.0f    // 换算结果超出此范围视为无效
#define PH_MAX             14.0f

// ---------------- 水导 / TDS（TDS Meter V1.0）----------------
// ⚠️ 供电必须 5V：该模块的换算公式按 5V 供电标定，AO 输出 0~2.3V 对应 0~1000ppm。
//    若用 3.3V 供电，输出范围与零点都会变，公式失效（读数会系统性偏低）。
//    ESP32 的 ADC 满量程 3.3V，2.3V 在范围内可直接接 GPIO39，无需分压。
//    注意：GPIO39 是纯输入脚，超压不可逆，接线前确认模块确实由 5V 供电、AO 未超过 VCC。
#define EC_READ_MS         1500    // 读数节流（比网页刷新 2000ms 快，避免网页抓到 SKIP 显示空白）
#define TDS_VREF           3.3f    // ADC 参考电压，用于把 ADC 原始值换算成电压
#define TDS_MAX_PPM        1000.0f // 模块标称量程上限
#define TDS_ADC_MAX        4095.0f // 12 位 ADC 满量程
// ⚠️ 注意实测差异：2.3V 处三次多项式给出约 1119ppm，比标称 1000ppm 高约 12%。
//    公式的有效范围比标称量程宽，此处按"公式值"设告警线，避免正常读数被误报。
#define TDS_WARN_PPM       1200.0f

// TDS 温度补偿：电导率随温度升高而增大，约 +2%/°C。
// 本工程无土壤温度探头，用 DHT11 的空气温度近似（棚内土温与气温通常差几度，属已知误差）。
// 补偿公式：TDS_25 = TDS_meas / (1 + TDS_TC_COEF * (T_air - 25))
// ⚠️ 补偿影响很大：15°C 与 35°C 之间的补偿量相差约 50%，
//    而气温近似土温的几度误差本身就会带来 6~10% 的偏差，读数只能当趋势看。
#define TDS_TC_ENABLED     true
#define TDS_TC_COEF        0.02f   // 2% / °C
#define TDS_REF_TEMP       25.0f
// 补偿因子的合法范围：超出说明环境温度极端或 DHT11 数据异常，此时放弃补偿并报失败，
// 而不是把 factor 钳到一个小值（那样会把 TDS 放大十倍，比不补偿更糟）。
#define TDS_TC_FACTOR_MIN  0.5f    // 对应 ≈ 0°C
#define TDS_TC_FACTOR_MAX  2.0f    // 对应 ≈ 75°C

// TDS(ppm) → 电导率(µS/cm) 的经验折算系数。
// 常用近似：1 ppm ≈ 1.56 µS/cm（以 NaCl 标定，500ppm ≈ 1000µS/cm 的典型换算）。
// ⚠️ 这是经验值，不是物理常数：不同溶质（营养液 vs 自来水）差异明显，仅用于趋势参考。
#define TDS_TO_EC          1.56f

// -------------------- 传感器：数字量 --------------------
#define PIN_DHT            19      // 空气温湿度 DATA（DHT11）
#define DHT_TYPE           DHT11
#define DHT_PULLUP_OHM     4700    // 4-pin 裸传感器必装；3-pin 模块板自带可省
#define AIR_READ_MS        2000    // DHT11 两次读取必须 ≥1s，取 2s 余量更足

// -------------------- 烟雾 / 可燃气体（MQ-2，模拟量）--------------------
// ⚠️ MQ-2 测的是可燃气体与烟雾（液化气、丙烷、氢气、烟雾），**不能测 CO₂**。
//    本项目原设计用 SCD4x（I2C 数字）测 CO₂，现改为 MQ-2 模拟量做烟雾报警。
// 供电：MQ 系列加热丝需 5V（约 150mA），接充电头 5V 轨，不能接 3.3V。
// 输出：AO 在洁净空气中约 0.1~0.5V，遇烟雾/可燃气体升高；5V 供电下最高可达 4~5V，
//       **超过 ESP32 ADC 的 3.3V 量程**，因此必须 1:1 分压（两枚 10kΩ）后再接 GPIO。
//       分压后 5V → 2.5V，安全；SMOKE_DIVIDER 设为 2.0 换算回原值。
// DO：数字输出，超过电位器阈值时输出高/低，本项目不用（用 AO 做连续读数）。
#define PIN_SMOKE          33      // MQ-2 AO（经 1:1 分压）→ ADC1_CH5
                                   // 注：原定 GPIO37，但该板未引出 37/38（PSRAM 专用）
#define SMOKE_DIVIDER      2.0f    // 1:1 分压；直连时改 1.0
#define SMOKE_ENABLED      true
#define SMOKE_READ_MS      1000    // MQ 传感器响应慢，1s 足够
#define SMOKE_WARMUP_MS    60000   // MQ 加热丝需要预热才能稳定，上电 60s 内的读数仅供参考
#define SMOKE_ADC_MAX      4095.0f // 12 位 ADC 满量程
#define SMOKE_VREF         3.3f    // ADC 参考电压
// 标定：洁净空气与烟雾环境的 ADC 原始值（分压后，未换算）
// 实测（2026-11，室内，打火机放气靠近传感器）：
//   洁净基线 ≈ 2205~2411（随预热/温湿度缓慢漂移），气体响应峰值 ≈ 2711。
// ⚠️ 阈值设为 2350，落在基线中段：灵敏度高、轻微气味即可触发，
//    但环境温湿度变化或附近气味也会引起误报。需要稳定时上调到 2550~2676。
#define SMOKE_CLEAN_RAW    2320    // 洁净空气（分压后 ADC 值）实测中值
#define SMOKE_ALARM_RAW    2350    // 烟雾报警线（用户指定）

// -------------------- I2C 总线 --------------------
#define I2C_SDA            21
#define I2C_SCL            22

// -------------------- 执行器 --------------------
// 三路：水泵（继电器）+ 通风窗（SG90 舵机）+ 风扇（继电器）
//
// 水泵/风扇：光耦继电器模块，但**两路跳线帽位置不同，极性必须分开配**。
//   实测记录（务必保留，别再来回改）：
//     ① 跳线帽 H 端：IN 接 GND → 吸合；IN 接 3.3V → 仍吸合；IN 悬空 → 释放
//        （风扇用这个极性：LOW=吸合，工作正常）
//     ② 跳线帽 L 端：极性反相，HIGH=吸合
//        （水泵改用这个极性，解决"3.3V 关不断、水泵关不掉"的问题）
// 舵机：SG90 4.8V，**不能**用继电器通断电驱动——它是舵机不是马达，
//       必须靠 50Hz PWM 给定脉宽来定位。ESP32 用 LEDC 外设产生。
#define PIN_PUMP           23     // 水泵继电器 IN（跳线帽 H 端 → LOW=吸合）
                                   // ⚠️ 原 GPIO27 实测：输出低电平 read=0，但继电器不吸合，
                                   //    短接 GND 却能吸合 → 该引脚驱动能力受损（过热事故后），改用 23
#define PIN_SERVO          32     // SG90 信号线（橙/黄）
#define PIN_FAN            26     // 风扇继电器 IN
// 两路继电器的跳线帽都在 H 端，触发极性一致：
#define PUMP_ON_LEVEL      LOW    // 水泵：跳线帽 H 端 → 低电平吸合
#define FAN_ON_LEVEL       LOW    // 风扇：跳线帽 H 端 → 低电平吸合（实测可用）

// --- SG90 舵机参数 ---
// 4.8V 供电的 SG90 典型脉宽范围。不同批次有差异，转不到位时微调这两个角度。
#define SERVO_LEDC_CH      0      // LEDC 通道（与其它 LEDC 使用者不能冲突）
#define SERVO_FREQ_HZ      50     // 舵机标准频率，周期 20ms
#define SERVO_RES_BITS     16     // 16 位分辨率：50Hz 下每 bit 约 0.305µs
#define SERVO_ANGLE_CLOSED 10     // "关窗"角度
#define SERVO_ANGLE_OPEN   90     // "开窗"角度
#define SERVO_MOVE_MS      600    // 从关到开所需时间，状态机节流用
#define SERVO_SETTLE_MS    500    // 上电归位后等待舵机停稳，再进入主循环

// --- 水泵安全限制 ---
// 连续运行超过上限自动断电，避免忘记关泵把水箱抽干/泵体空转烧毁。
// ⚠️ 冷却期已移除：原设计"两次启动强制间隔 20s"在手动调试时表现为
//    "点了开没反应"，实际是被冷却拒绝，容易误判成硬件故障，故取消。
// ⚠️ 上限从 30s 放宽到 5 分钟：30s 太短，调试时水泵刚启动就被强制关，
//    紧接着网页/重发命令又打开，形成"自己启动"的假象。
#define PUMP_MAX_ON_MS      300000 // 单次最长连续运行 5 分钟

// --- 通风（舵机）温控回差 ---
#define FAN_ON_TEMP_C       28.0f   // ≥28°C 开窗通风
#define FAN_OFF_TEMP_C      26.0f   // ≤26°C 关窗（回差 2°C，避免阈值附近频繁动作）

// -------------------- 自动控制策略（闭环）--------------------
// 主策略：土壤湿度低于阈值 → 开泵浇水（水泵带喷淋头，同一水路）
#define AUTO_IRRIGATION_ENABLED  true
#define SOIL_MOISTURE_LOW_PCT    25.0f  // 低于此值触发浇水
#define SOIL_MOISTURE_STOP_PCT   35.0f  // 回升到此值视为浇够，停止（必须 > LOW，回差 10pp）
// 阈值为什么从 30/45 降到 25/35：
//   电容式探头测的是局部含水率，土壤保水能力有限。若 STOP 定得比土壤实际能保持的
//   含水量还高，策略永远达不到停止条件，会反复启动水泵直到触发故障锁存。
//   标定后如果你的土壤确实能保到 45%，可以把 STOP 调回去。
// 回差 10pp 仍然足够大：浇水后表面湿度立刻上升、底部还干，回差太小会频繁启停。
#define CONTROL_EVAL_MS          1000   // 控制策略评估周期
// 浇水期间若土壤湿度迟迟不涨（探头脱落/水箱没水/管路堵塞），超过此时长强制停止并报警
#define IRRIGATION_MAX_MS        60000  // 单次浇水策略上限 60s（水泵自身还有 30s 硬上限兜底）
// 连续浇水 N 轮后湿度仍未达到 STOP_PCT，判定"浇不进去"（水箱空/堵管/探头脱落），
// 停止自动浇水并进入故障锁存，直到手动干预。防止无人值守时无限循环抽水。
#define IRRIGATION_MAX_ROUNDS    3      // 连续 3 轮无改善则锁存故障
// 水泵停机后的"渗透等待"轮数（每轮 = CONTROL_EVAL_MS = 1s）。
// 水从地表渗到探头需要时间，这段时间内不判定、不重启，否则会把探头滞后当成浇水失败。
#define IRRIGATION_SEEK_ROUNDS   30     // 约 30 秒渗透期

// -------------------- 报警阈值（触发手机推送）--------------------
// 每个条件有独立的滞回：触发后要恢复到 RESTORE 值才解除，避免在阈值附近反复推送
#define ALERT_TEMP_HIGH_C      29.0f   // 空气温度过高（≥29°C 触发）
#define ALERT_TEMP_HIGH_RESTORE 28.0f  // 回落到 ≤28°C 才解除（滞回 1°C）
#define ALERT_SOIL_DRY_PCT     20.0f   // 土壤过干（比浇水阈值更低，说明浇水没起作用）
#define ALERT_SOIL_DRY_RESTORE 25.0f
// TDS / EC 异常（水质变差：溶解盐分过高，可能伤根）
// 实测自来水/营养液通常 50~300ppm；超过 800ppm 说明矿化度过高，需换水。
// 滞回 100ppm，避免在阈值附近反复推送。
#define ALERT_TDS_HIGH_PPM     800.0f  // TDS 过高阈值
#define ALERT_TDS_HIGH_RESTORE 700.0f  // 回落到此值以下才解除
// 光照过低（需要补光）：触发后灯带切换为白光补光模式
// 滞回 5%，避免在阈值附近反复开关灯
#define ALERT_LIGHT_LOW_PCT    5.0f    // 光照 <5% 触发
#define ALERT_LIGHT_LOW_RESTORE 10.0f  // 回升到 >10% 才解除
#define ALERT_MIN_INTERVAL_MS  600000  // 同一告警最短重发间隔 10 分钟（防刷屏）
#define ALERT_PUSH_COOLDOWN_MS 30000   // 两次任意推送之间的最小间隔

// -------------------- 本地状态指示（WS2812）--------------------
// 不接 OLED，本地反馈由灯带承担：绿=正常 / 蓝呼吸=断网 / 黄闪=告警 / 红快闪=故障
#define PIN_LED_STRIP      25     // WS2812 DIN
#define NUM_LEDS           8
#define LED_BRIGHTNESS     40

// -------------------- 蜂鸣器（从门锁项目复用）--------------------
// 有源蜂鸣器**模块**（三针 VCC/GND/SIG，带三极管驱动板）：
//   SIG 高电平鸣叫，不需要 PWM。
//   ⚠️ 直连 GPIO 是安全的：模块内部有基极电阻，GPIO 只提供几 mA 基极电流。
//   ⚠️ 但若是**两脚裸蜂鸣器**（无驱动板），必须串 1kΩ，否则瞬间 20~30mA 会损伤 GPIO。
//   本项目用模块，直连，不串电阻。
#define PIN_BUZZER         18     // 蜂鸣器 SIG（直连 GPIO，不串电阻）
#define BUZZER_SERIES_OHM  0      // 0 = 直连；裸蜂鸣器请改 1000 并串电阻
#define BUZZER_MAX_SEGS    6      // 最长鸣叫段数（三短声 = 6 段）
#define BUZZER_ALERT_COOLDOWN_MS  60000  // 同一告警最短鸣叫间隔 60s（防吵）

// -------------------- MQTT 主题（与服务器端约定）--------------------
#define MQTT_TOPIC_SENSOR       "greenhouse/sensor"   // 周期性环境数据上报（JSON）
#define MQTT_TOPIC_STATE        "greenhouse/state"    // 在线状态 / 命令应答
#define MQTT_TOPIC_ALERT        "greenhouse/alert"    // 告警事件（JSON），手机订阅这个主题
#define MQTT_TOPIC_CMD_PREFIX   "greenhouse/cmd/"     // + MAC，命令下发

// -------------------- 数据上报节奏 --------------------
#define REPORT_SENSOR_MS    5000    // 环境数据上报间隔
#define WIFI_RETRY_MS       30000   // WiFi 断开后重连间隔（非阻塞）
// MQTT 单次连接的超时时间（秒）。
// ⚠️ PubSubClient 默认 15 秒，broker 不在线时 connect() 会阻塞这么久。
//    连续 3 次重试意味着主循环可能卡死 45 秒——期间水泵超时保护失效。
//    压到 3 秒后最坏阻塞 9 秒，且失败 3 次后自动停止重试。
#define MQTT_SOCKET_TIMEOUT_S  3

// MQTT 连接成功后，这段时间内收到的命令一律丢弃。
// ⚠️ 用途：挡住 broker 重投的 retained 旧命令。
//    若手机 App 发布命令时带了 retain 标志，每次重连都会立刻收到那条旧命令，
//    表现为"过一会儿水泵/风扇自己启动，而且关了又来"。
//    取 3 秒：足够覆盖 retained 消息的即时重投，又不会误伤用户真正的操作。
#define MQTT_CMD_IGNORE_MS     3000

// 网页命令去重窗口：完全相同的 /api/cmd 请求在此时间内只执行一次。
// 防止浏览器（缓存旧 JS / 多标签页 / 后台保活）重复提交导致设备"自己反复启动"。
#define WEB_CMD_DEDUP_MS       3000

// 网页服务总开关。排查"设备自己启动"时临时置 false，
// 若此时不再自启动，即可确认命令来自手机网页；查完记得改回 true。
#define WEB_SERVER_ENABLED     true

// -------------------- 系统参数 --------------------
#define SENSOR_READ_MS     2000    // 传感器批量读取间隔
#define SERIAL_BAUD        115200
