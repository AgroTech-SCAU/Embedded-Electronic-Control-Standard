# 架构边界

## 项目分层

```text
app
 ↓
service
 ├─ assemble
 ↓
device / domain / infra
 ↑
platform 通过 PortOps 注入底层能力
```

| 层 | 职责 |
|---|---|
| app | 任务流程 状态和用户输入 |
| service | 组合设备 算法与安全策略 |
| service/assemble | 初始化 PortOps 实例和真实硬件绑定 |
| device | 设备协议 命令 反馈与恢复 |
| domain | 运动学 几何与纯算法 |
| infra | PID 日志 状态机 解析器等基础设施 |
| platform | HAL RTOS CAN UART SPI GPIO 时基等板级能力 |

Standard 正式 SDK 只包含 `infra / domain / device`

## 依赖规则

- app 只通过 service 使用系统能力
- device 和需要外部能力的 infra 通过 PortOps 或等价注入使用 platform
- domain 不接触真实设备和平台句柄
- public header 不直接包含项目 HAL FSP CubeMX 头文件
- 项目参数和厂家绑定放在 service/assemble

## 数据约定

- position 使用 rad
- velocity 使用 rad/s
- length 使用 m
- torque 只表示 N·m
- 原始电流和换算电流使用独立字段
- 舵轮坐标固定为 `+x 前 +y 左 +z 上 +wz 逆时针`
- 舵轮顺序固定为 `FL FR RR RL`

## 边界

Standard 不维护完整机器人业务和 Chip SDK

CAN 分配 电机方向 舵角偏置 机械补偿 比赛逻辑和平台初始化都属于成员项目

厂家特有能力保留在对应厂家扩展接口，不为了单一设备扩大所有公共 API

## 运行契约

- 电机逻辑 ID 在系统 Registry 内唯一，物理 ID 由每条总线的独立上下文管理；相同厂家、多路 CAN 不共享活动端口或注册表
- 总线和实例内存必须覆盖所有绑定的生命周期；仍有逻辑绑定时禁止重新初始化总线上下文，避免旧逻辑 ID 指向新的物理实例
- ISR 负责复制原始帧和记录到达时间；设备协议解析、控制与快照读取在主循环/同一任务串行执行；采用其他并发模型时由调用者提供外部串行化
- 模式激活可返回 BUSY，由应用逐周期推进并继续检查安全条件；SDK 延时接口不承担应用调度
- 通用业务使用反馈有效位、统一运行状态和通讯新鲜度，厂家原始状态码仅用于诊断
- 停止、失能与制动组操作尝试全部成员并报告错误；同步/原子命令不允许静默退化；发送被接受不等于电机已执行
- 任务配置周期是控制假设，需要实际耗时、漏周期统计或其他实时性证据验证
