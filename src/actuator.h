// actuator.h —— 大棚执行器统一接口（v2.0）
//
// 两路执行器驱动方式**不同**，但对外接口统一：
//   水泵（ACT_PUMP）：继电器开关，带单次上限 + 冷却期，防止忘关把水箱抽干
//   通风窗（ACT_VENT）：SG90 舵机 PWM 定位，只有温控回差，可长时间保持开启
//
// 设计要点：
//   1) 统一 init / update / on / off 接口，下游不需要知道底层是继电器还是舵机
//   2) 所有动作非阻塞：on() 只置标志并发起动作，实际计时由 update() 推进
//   3) 返回值如实反映"是否真的动作了"，被冷却/超限拒绝时返回 false，不谎报成功

#pragma once
#include <Arduino.h>

// 执行器编号
enum ActuatorId : uint8_t {
    ACT_PUMP = 0,   // 水泵（继电器，GPIO27）
    ACT_VENT,       // 通风窗（SG90 舵机，GPIO32，PWM 直驱）
    ACT_FAN,        // 风扇（继电器，GPIO26）—— 从门锁项目复用
    ACT_COUNT
};

// 单路执行器状态
struct ActuatorState {
    bool     on          = false;   // 当前是否处于"开"状态
    uint32_t onSinceMs   = 0;       // 本次开启起始时刻
    uint32_t lastOffMs   = 0;       // 上次关闭时刻（冷却期计算用）
    uint32_t totalOnMs   = 0;       // 累计开启时长（统计用）
    bool     autoMode    = false;   // 是否处于自动控制模式
    bool     moving      = false;   // 舵机：是否正在转动（到角度需时间）
    uint32_t moveStartMs = 0;
};

// -------------------- 对外接口 --------------------

// 初始化：先把继电器置于"断开"电平，再配置引脚；舵机归到关闭角度。
// ⚠️ 水泵顺序很重要：必须先写断开电平再 pinMode，避免上电瞬间继电器误吸合。
void actuator_init();

// 周期调用：推进计时、执行超限断电、处理通风温控、推进舵机移动状态。
// airTempC：当前空气温度，用于通风自动模式；传 NAN 表示温度不可用。
void actuator_update(float airTempC);

// 手动开启/关闭。返回 true 表示动作被接受，false 表示被安全策略拒绝。
bool actuator_on(ActuatorId id);
bool actuator_off(ActuatorId id);

// 切换自动模式。水泵自动模式由控制策略驱动；通风自动模式即温控。
void actuator_set_auto(ActuatorId id, bool enable);

// 查询
bool actuator_is_on(ActuatorId id);
bool actuator_is_auto(ActuatorId id);
// 该路当前是否因冷却/超限而拒绝启动（用于提示）
bool actuator_is_blocked(ActuatorId id);

// 打印两路当前状态到串口
void actuator_print();

// 舵机扫动测试：从 0° 扫到 180° 再扫回，用于确认信号通路是否正常。
// 非阻塞：由 actuator_update 推进，扫完自动停在关闭角度。
void actuator_servoSweepStart();
