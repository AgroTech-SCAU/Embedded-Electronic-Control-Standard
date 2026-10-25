# bus_motor

`bus_motor` 统一业务控制语义，不统一厂家线协议；逻辑电机 ID 表示机器人中的角色；物理 CAN ID、Master ID、型号、方向、机械参数由项目装配层决定

```text
app / service → bus_motor → DM / DJI 后端 → BusMotorPortOps
                              ↑
                 assemble 创建总线上下文和实例存储
```

## 实例与生命周期

每条总线静态持有一个 `DmMotorBus` 或 `DjiMotorBus`，以及实际使用数量的电机实例数组；两条总线可以使用相同的物理 ID，但逻辑 ID 必须在公共 Registry 内唯一

- `bus_motor.init()` 在系统装配开始时调用一次，会清空全部逻辑绑定和组；不能用它单独重启一条总线
- 初始化总线上下文，然后绑定电机，最后开启 RX；bus、实例存储和端口上下文必须覆盖绑定的整个生命周期
- 不得在仍被 Registry 引用时重新初始化 bus 或实例内存；需要重新装配时，先停止输出、停用接收，再重建 Registry 和全部 bus
- 所有 SDK 调用，包括接收解析、命令、模式推进和反馈读取，都由同一主循环/任务串行执行；多任务使用者在外部串行化
- ISR 只校验平台帧类型、长度并复制帧到队列；业务在主循环消费，不能在 ISR 与主循环并发修改电机实例
- 老的 `dm_motor_init/bind`、`dji_motor_init/bind` 等便捷函数仍使用各自的默认 bus；它们不是多总线初始化方法

SDK 不包含 HAL 类型，也不分配堆内存；实例结构公开是为了静态分配，业务不得直接修改内部状态

## 注入端口

新工程使用有上下文、保留结构化错误码的端口

```c
static BusMotorStatus motor_send(void* context, uint32_t id,
                                 const uint8_t* data, uint8_t len);
static uint32_t motor_now_ms(void* context);

static const BusMotorPortOps motor_port = {
    .context = &board_can1,
    .send_frame = motor_send,
    .clock_ms = motor_now_ms,
};
```

`board_can1` 是项目的端口对象，SDK 不知道其类型；平台将 CAN 发送结果转换为 `OK / TX_FULL / TIMEOUT / CANCELLED / BUS_OFF / PORT_ERROR`，驱动原样传播；`OK` 只说明平台接受发送，不代表电机已执行

`clock_ms` 必须返回单调、可自然回绕的 `uint32_t` 毫秒时钟；帧发送回调必须有界、快速返回；不得在其中重新进入同一驱动；接收队列容量、溢出策略、接收时间戳和故障锁存由项目负责

为兼容已有端口，旧 `send / now_ms / delay_ms / read / flush_rx` 字段仍存在；`send_frame` 和 `clock_ms` 优先于旧回调；旧 bool `send` 的失败只能变为 `PORT_ERROR`；DM/DJI 控制实现不再调用 `delay_ms`，也不会从延时函数中隐式调度 RX 或应用任务

## DM 最小接入

```c
static DmMotorBus steer_bus;
static DmMotorInstance steer_storage[1];
enum { MOTOR_STEER_FL = 100 };

static const DmMotorConfig steer_config = {
    .can_id = 1u,
    .master_id = 0x11u,
    .model = DM_MOTOR_MODEL_DM4310,
    .firmware = { .major = DM_MOTOR_FIRMWARE_V3 },
    .default_mode = DM_MOTOR_MODE_POS_VEL,
    .feedback_timeout_ms = 100u,
};

/* System composition root, before RX is enabled. Check each return value */
bus_motor.init();
dm_motor_bus_init(&steer_bus, &motor_port, steer_storage, 1u);
dm_motor_bus_bind(&steer_bus, MOTOR_STEER_FL, &steer_config);
bus_motor.profile.require(MOTOR_STEER_FL, BUS_MOTOR_PROFILE_POSITION);
```

型号与量程必须按真实硬件配置；`limits_override` 在绑定时复制；使用 `CUSTOM` 时必须提供有限、正值的 P/V/T 编解码量程；`pos_vel_max_speed_rad_s` 单独约束 POS_VEL 浮点速度指令，不能拿它修改 MIT 反馈量程

`default_mode` 只是绑定时的硬件模式假设，不表示已经确认模式；仍须调用 `profile.activate()` 并等待成功

主循环从平台队列取出完整帧后，只调用一个接收入口

```c
BusMotorFeedback feedback;
bool is_feedback;
BusMotorStatus status = dm_motor_bus_receive_at(&steer_bus, frame_id,
    data, len, received_ms, &feedback, &is_feedback);
if(status == MOTOR_STATUS_OK && is_feedback) {
    /* Record this logical motor's receive time / feedback sequence */
}
```

- `OK + is_feedback=true`：普通反馈已更新
- `OK + false`：参数应答已识别；它不能刷新普通状态反馈的新鲜度
- `NOT_FOUND`：不是本 bus 的实例或路由不匹配
- `INVALID_PARAM`：长度或参数错误

`received_ms` 必须在 ISR 入队时从同一端口毫秒时钟记录，不能使用出队时刻；这样先前到达、稍后才解析的旧 ACK 不能确认新的请求，反馈新鲜度也不会因排队而被刷新；无接收队列、立即串行处理的调用者可以使用 `dm_motor_bus_receive()`，它以当前端口时钟包装上述入口

DM 驱动负责完整模式 ACK 格式、Master ID 和 payload ID 的交叉校验；装配层不再用 `data[2] == 0x33/0x55` 判断帧类型；旧的分开解析函数仅供默认 bus 兼容使用

## 非阻塞模式与启动

`bus_motor.profile.activate()`、`dm_motor_switch_mode()` 是非阻塞事务

1. 首次请求成功发出后返回 `BUSY`
2. 主循环持续消费 RX、检查遥控和系统安全条件，再调用同一个激活请求推进事务
3. 匹配模式 ACK 后返回 `OK`，公共当前 Profile 才变为目标 Profile
4. 100ms 内未完成返回 `TIMEOUT`；事务进行中或失败后，旧 Profile 不再允许继续提交运动命令

```c
/* Called once per scheduler cycle in the application's preparing state */
BusMotorStatus status = bus_motor.profile.activate(MOTOR_STEER_FL,
                                                  BUS_MOTOR_PROFILE_POSITION);
if(status == MOTOR_STATUS_BUSY) {
    return; /* Keep processing safety and RX on the next cycle */
}
if(status != MOTOR_STATUS_OK) {
    /* Stop all outputs and enter the application's fault policy */
    return;
}
/* Application advances to the next preparation phase, once */
```

不要在 500Hz 任务中用 while 等待 `BUSY`；`group.activate()` 也是多次推进，非事务回滚接口；成员不必同一周期完成

项目应按阶段执行：清错、失能、激活模式、确认反馈、以当前位置建立零速度目标、使能、等待新一帧 enabled 反馈；所有电机就绪前保持驱动零输出；切换完成只表示模式确认，不表示运动就绪

`disable` 和准备中的 `stop` 会取消模式事务；取消/超时后有 100ms 非阻塞应答隔离；V4 对未确认模式下的失能覆盖旧模式与请求模式地址

推进新准备步骤前先消费已有 RX；带到达时间的入口还会拒绝早于本次请求的旧 ACK；线协议没有 transaction token，完全相同的八字节载荷，以及超过隔离窗口才到达的旧同值 ACK，不能仅靠软件无条件区分；平台须保证线上应答延迟在窗口内；不能把 SDK 的确认解释为无条件的硬件执行保证

## 通用反馈与状态

| 字段 | 单位/语义 |
|---|---|
| position | rad |
| velocity | rad/s；DJI 为减速箱输出轴 |
| torque | N·m，只在对应有效位存在时使用 |
| current | A，只在确认换算且 CURRENT 有效时使用 |
| current_raw | 厂家原始值，不能当作 A 或 N·m |
| temperature | degC |
| state | UNKNOWN / DISABLED / ENABLED / FAULT |
| error_code | 原始厂家诊断码，业务不得比较其数值判断通用故障 |

先检查读取返回值，再检查 `valid`；通讯超时与电机故障是不同状态；`STATE` 有效位表示有统一状态语义，并不意味着设备在线；在线性由读取结果和项目接收时间戳确认

DM 的 state 来自真实状态反馈；DJI 当前协议不提供同等硬件使能确认，state 表示驱动的软件输出使能状态；不得据此宣称物理电调已确认使能或无硬件故障

## DJI 接入和控制

使用 `dji_motor_bus_init/bind/update/disable_all`，每个 bus 自己持有端口、实例和零输出重试状态；队列消费者调用 `dji_motor_bus_parse_feedback_frame_at(bus, id, data, received_ms, feedback)`，传入 ISR 到达时间；立即串行处理可用旧的 `parse_feedback_frame` 当前时钟包装

- 当前支持 M2006/C610、M3508/C620，物理 ID 1–8
- 每个周期消费 RX，并调用该 bus 的 `update()` 维护反馈超时
- `VELOCITY` 在 SDK 内执行速度 PID，输出限幅电流；`CURRENT_Q` 直接设置安培目标
- PID 的 `control_period_s` 是配置周期；项目应监测实际调度耗时和漏周期；不能把配置值当作实时性已经得到保证
- `feedback_current_a_per_lsb=0` 时只有原始电流有效；不猜测换算系数
- 同一 bank 的命令帧还携带其他槽位，使用部分成员组时应理解这一物理行为

`dji_motor_bus_disable_all()` 先清零、失能全部软件实例，再逐 bank 发零帧；发送失败会保留该 bus 的 `zero_pending`，后续显式重试；在零帧尚未接受前不允许重新使能

## Group 保证

Group 由装配层用逻辑 ID 绑定，不允许未注册成员或重复 ID

| 操作/策略 | 保证 |
|---|---|
| enable | 逐成员调用，遇首错返回；应用负责清理已成功成员 |
| disable / stop / brake | 全部成员都尝试，最终返回第一个错误；不保证全部成功 |
| activate | 逐成员推进，BUSY 后需再次调用；部分成功不自动回滚 |
| DEFAULT command | 优先厂家原生 Group，UNSUPPORTED 时允许逐台退化 |
| SYNCHRONIZED / ATOMIC command | 不允许静默退化，不支持就返回 UNSUPPORTED |

原生 Group 要求同一 Driver 和同一 bus context；DJI 同 bank 最多4台先校验再一次提交；跨 bank、跨 bus 的严格组命令会被拒绝；DM 当前没有原生 Group，只有 DEFAULT 可逐台发送

这里的原子边界是单个组帧提交，不是电机实际执行完成，也不是 CAN 交付确认

## 扩展驱动与业务边界

`BusMotorDriver` 回调的首参是显式 `void* context`，随后是内部实例编号；使用

```c
bus_motor_driver_register_with_context(logical_id, &driver, bus_context,
                                       instance_index, supported_profiles);
```

旧 `bus_motor_driver_register()` 以 NULL context 注册，只适合确实不需要上下文的实现；自定义 Driver 的函数签名也必须升级

稳定、厂家无关的控制语义进入 Profile/Command/Feedback；寄存器、零点保存、固件信息等保留厂家扩展 API；组帧优化放在 `group_command` 后端，不能把某厂家的“一拖四”变成所有电机都必须支持的单电机能力

业务依赖逻辑角色、统一单位、能力和状态；装配层绑定型号、CAN、方向、零位、机构参数；协议层负责字节和应答分类；固定四舵轮业务模型可以保留，逻辑电机 ID 映射应作为项目配置
