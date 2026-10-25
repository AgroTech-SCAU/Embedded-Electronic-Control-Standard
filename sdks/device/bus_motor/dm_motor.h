#ifndef _dm_motor_h_
#define _dm_motor_h_

#include "bus_motor.h"

// ! ========================= 接 口 变 量 / Typedef 声 明 ========================= ! //

/**
 * @brief 达妙电机命令帧长度，单位 byte
 */
#define DM_MOTOR_CMD_LEN 8u

/**
 * @brief 达妙电机 MIT 模式默认位置环比例系数
 */
#define DM_MOTOR_DEFAULT_KP 4.0f

/**
 * @brief 达妙电机 MIT 模式默认位置环微分系数
 */
#define DM_MOTOR_DEFAULT_KD 0.04f

/**
 * @brief 达妙电机 MIT 模式默认前馈扭矩
 */
#define DM_MOTOR_DEFAULT_TORQUE 0.0f

/**
 * @brief 达妙电机 MIT 模式 Kp 编码上限
 */
#define DM_MOTOR_MIT_KP_MAX 500.0f

/**
 * @brief 达妙电机 MIT 模式 Kd 编码上限
 */
#define DM_MOTOR_MIT_KD_MAX 5.0f

/**
 * @brief POS_FORCE 模式速度控制值上限
 */
#define DM_MOTOR_POS_FORCE_VEL_MAX 10000u

/**
 * @brief POS_FORCE 模式电流控制值上限
 */
#define DM_MOTOR_POS_FORCE_CURRENT_MAX 10000u

/**
 * @brief 达妙电机型号
 */
typedef enum {
    DM_MOTOR_MODEL_DM3507 = 0u, /**< DM3507 */
    DM_MOTOR_MODEL_DM4310,      /**< DM4310 */
    DM_MOTOR_MODEL_DM4310_48V,  /**< DM4310_48V */
    DM_MOTOR_MODEL_DM4340,      /**< DM4340 */
    DM_MOTOR_MODEL_DM4340_48V,  /**< DM4340_48V */
    DM_MOTOR_MODEL_DM6006,      /**< DM6006 */
    DM_MOTOR_MODEL_DM6248,      /**< DM6248 */
    DM_MOTOR_MODEL_DM8006,      /**< DM8006 */
    DM_MOTOR_MODEL_DM8009,      /**< DM8009 */
    DM_MOTOR_MODEL_DM10010L,    /**< DM10010L */
    DM_MOTOR_MODEL_DM10010,     /**< DM10010 */
    DM_MOTOR_MODEL_DMH3510,     /**< DMH3510 */
    DM_MOTOR_MODEL_DMH6215,     /**< DMH6215 */
    DM_MOTOR_MODEL_DMS3519,     /**< DMS3519 */
    DM_MOTOR_MODEL_DMG6220,     /**< DMG6220 */
    DM_MOTOR_MODEL_CUSTOM,      /**< 显式配置编解码量程，不推断物理型号 */
} DmMotorModel;

/**
 * @brief 达妙电机固件大版本
 */
typedef enum {
    DM_MOTOR_FIRMWARE_UNKNOWN = 0u, /**< 未知固件版本 */
    DM_MOTOR_FIRMWARE_V3 = 3u,      /**< V3 固件 */
    DM_MOTOR_FIRMWARE_V4 = 4u,      /**< V4 固件 */
} DmMotorFirmwareMajor;

/**
 * @brief 达妙电机固件版本信息
 */
typedef struct {
    DmMotorFirmwareMajor major; /**< 固件大版本 */
    uint32_t sw_ver;            /**< sw_ver 寄存器原始值 */
    uint32_t sub_ver;           /**< sub_ver 寄存器原始值 */
} DmMotorFirmwareInfo;

/**
 * @brief 达妙电机 MIT 编解码量程
 */
typedef struct {
    float q_max;   /**< 最大位置绝对值，单位 rad */
    float dq_max;  /**< 最大速度绝对值，单位 rad/s */
    float tau_max; /**< 最大扭矩绝对值，单位 N*m */
} DmMotorLimitParam;

/**
 * @brief 达妙电机控制模式代码
 */
typedef enum {
    DM_MOTOR_MODE_MIT = 1u,       /**< MIT 模式 */
    DM_MOTOR_MODE_POS_VEL = 2u,   /**< POS_VEL 模式 */
    DM_MOTOR_MODE_VEL = 3u,       /**< VEL 模式 */
    DM_MOTOR_MODE_POS_FORCE = 4u, /**< POS_FORCE 模式 */
} DmMotorMode;

/**
 * @brief 单台达妙电机配置
 */
typedef struct {
    uint16_t can_id;              /**< 电机 CAN ID */
    uint16_t master_id;           /**< 电机反馈使用的 Master ID */
    DmMotorModel model;           /**< 电机型号 */
    DmMotorFirmwareInfo firmware; /**< 固件版本 */
    DmMotorMode default_mode;     /**< 绑定时的硬件控制模式 */
    uint32_t feedback_timeout_ms; /**< 0 保留原行为，非零启用反馈超时检查 */
    const DmMotorLimitParam* limits_override; /**< 可选量程，绑定时复制；CUSTOM 必填 */
    float pos_vel_max_speed_rad_s; /**< POS_VEL 速度绝对值上限；0 使用最终 dq_max */
} DmMotorConfig;

/**
 * @brief 单台达妙电机实例存储
 *
 * 该类型用于由 assemble 按实际硬件数量提供静态实例内存
 * assemble 只负责分配存储，不应直接读写实例成员
 */
typedef struct {
    bool registered;                     /**< 实例是否已注册 */
    BusMotorId motor_id;                 /**< 业务逻辑电机 ID */
    uint16_t can_id;                     /**< 电机 CAN ID */
    uint16_t master_id;                  /**< 电机反馈使用的 Master ID */
    DmMotorModel model;                  /**< 电机型号 */
    DmMotorFirmwareInfo firmware;        /**< 固件版本 */
    DmMotorLimitParam limits;            /**< 当前 MIT 编解码量程 */
    float pos_vel_max_speed_rad_s;       /**< 独立的 POS_VEL 速度绝对值上限 */
    DmMotorMode mode;                    /**< 当前硬件控制模式 */
    bool mode_confirmed;                 /**< 当前硬件控制模式是否已由应答确认 */
    float position;                      /**< 目标位置 */
    float velocity;                      /**< 目标速度 */
    float torque;                        /**< 目标扭矩 */
    float kp;                            /**< MIT 模式 Kp */
    float kd;                            /**< MIT 模式 Kd */
    bool has_feedback;                   /**< 是否收到有效反馈 */
    BusMotorFeedback feedback;           /**< 最近一次反馈 */
    uint32_t last_rx_ms;                 /**< 最近一次反馈时间 */
    uint32_t feedback_timeout_ms;       /**< 反馈超时阈值 */
    uint32_t rx_count;                   /**< 已接收反馈帧数量 */
    uint32_t mode_ack_sequence; /**< 模式应答序号 */
    uint32_t mode_ack_value;    /**< 最近一次模式应答值 */
    bool mode_pending;                   /**< 非阻塞模式事务正在等待应答 */
    DmMotorMode requested_mode;          /**< 本次事务的目标模式 */
    uint32_t mode_request_ms;            /**< 本次请求发送时间 */
    uint32_t mode_request_ack_sequence;  /**< 发送前应答序号 */
    bool mode_quarantine;               /**< 取消后暂不接受新模式事务 */
    uint32_t mode_cancel_ms;             /**< 取消后的应答隔离起点 */
    bool mode_uncertain;                /**< 硬件可能已切到被取消的目标模式 */
    DmMotorMode uncertain_mode;          /**< 失能时须同时覆盖的目标模式 */
} DmMotorInstance;

/** @brief 每路总线独立的实例表；由调用者静态持有 */
typedef struct {
    DmMotorInstance* instances;
    uint16_t capacity;
    uint16_t count;
} DmMotorRegistry;

/**
 * @brief 每路达妙总线的驱动上下文，不共享活动总线或注册表
 * @details 首次使用须以 {0} 初始化；bus、instances 和 ops.context 的生命周期须覆盖绑定的所有电机
 * 仍有公共绑定引用该 bus 时 init 返回 ALREADY_BOUND，不改变端口及实例
 * 先安全停止硬件、bus_motor.init() 清除全部公共绑定后，才可重新初始化
 * 所有 receive/控制调用须由同一个主循环或受外部串行化保护的任务执行
 */
typedef struct {
    BusMotorPortOps ops;
    DmMotorRegistry registry;
    bool initialized;
} DmMotorBus;

BusMotorStatus dm_motor_bus_init(DmMotorBus* bus, const BusMotorPortOps* ops,
                                 DmMotorInstance* instances, uint16_t capacity);
BusMotorStatus dm_motor_bus_bind(DmMotorBus* bus, BusMotorId motor_id, const DmMotorConfig* config);

/**
 * @brief 单一接收入口，校验完整参数路由及普通反馈电机 ID
 * @return OK + is_feedback=true 为普通反馈；OK + false 为参数应答
 * NOT_FOUND 为非本总线实例，INVALID_PARAM 为帧长度或参数错误
 * 可识别迟到参数应答，但仅正在等待的事务可用它确认目标模式
 */
BusMotorStatus dm_motor_bus_receive(DmMotorBus* bus, uint32_t frame_id, const uint8_t* data,
                                    uint8_t len, BusMotorFeedback* feedback, bool* is_feedback);

/**
 * @brief 带原始到达时间的主循环接收入口；排队接收必须使用此接口
 * @param received_ms 与端口单调时钟同源的帧到达时间（ISR 入队时记录）
 * @details ACK 到达时间须属于本次请求窗口，解析时事务也须尚未超时
 * 普通反馈的新鲜度按到达时间计算，排队不延长有效期
 */
BusMotorStatus dm_motor_bus_receive_at(DmMotorBus* bus, uint32_t frame_id, const uint8_t* data,
                                       uint8_t len, uint32_t received_ms,
                                       BusMotorFeedback* feedback, bool* is_feedback);

// ! ========================= 接 口 函 数 声 明 ========================= ! //

/**
 * @brief 初始化达妙电机驱动
 * @param ops 底层总线端口函数表
 * @param instances assemble 提供的达妙电机实例数组
 * @param capacity 实例数组容量
 * @return 电机状态码
 */
BusMotorStatus dm_motor_init(const BusMotorPortOps* ops, DmMotorInstance* instances, uint16_t capacity);

/**
 * @brief 将业务逻辑电机 ID 绑定为达妙电机实例
 * @param motor_id 业务逻辑电机 ID
 * @param config 达妙电机配置
 * @return 电机状态码
 */
BusMotorStatus dm_motor_bind(BusMotorId motor_id, const DmMotorConfig* config);

/**
 * @brief 解析达妙电机反馈帧
 * @param frame_id CAN 反馈帧 ID
 * @param data 8 字节反馈数据
 * @param feedback 输出统一电机反馈，可为 0
 * @return 电机状态码
 */
BusMotorStatus dm_motor_parse_feedback_frame(uint32_t frame_id, const uint8_t data[DM_MOTOR_CMD_LEN],
                                             BusMotorFeedback* feedback);

/**
 * @brief 解析达妙电机参数读写应答
 * @param frame_id CAN 应答帧 ID
 * @param data 8 字节应答数据
 * @return true 表示该帧属于参数应答，false 表示应继续按状态反馈解析
 */
bool dm_motor_parse_parameter_frame(uint32_t frame_id, const uint8_t data[DM_MOTOR_CMD_LEN]);

/**
 * @brief 清除指定达妙电机错误
 * @param motor_id 业务逻辑电机 ID
 * @return 电机状态码
 */
BusMotorStatus dm_motor_clear_error(BusMotorId motor_id);

/**
 * @brief 保存指定达妙电机当前位置为零点
 * @param motor_id 业务逻辑电机 ID
 * @return 电机状态码
 */
BusMotorStatus dm_motor_save_zero(BusMotorId motor_id);

/**
 * @brief 非阻塞切换指定达妙电机硬件模式
 * @details 首次发送返回 BUSY；主循环接收帧后重复调用，匹配应答后返回 OK
 * 必须注入单调 ms 时钟，100ms 超时；期间控制返回 BUSY
 * disable/stop 取消事务并隔离迟到应答 100ms，等待隔离期间请求返回 BUSY
 * 协议没有事务序号：平台必须保证排队/线上应答延迟不超过该隔离窗口
 * @param motor_id 业务逻辑电机 ID
 * @param mode 达妙硬件控制模式
 * @return 电机状态码
 */
BusMotorStatus dm_motor_switch_mode(BusMotorId motor_id, DmMotorMode mode);

/**
 * @brief 发送达妙 POS_VEL 控制指令
 * @param motor_id 业务逻辑电机 ID
 * @param position 目标位置，单位 rad
 * @param velocity 目标速度，单位 rad/s
 * @return 电机状态码
 */
BusMotorStatus dm_motor_set_pos_vel(BusMotorId motor_id, float position, float velocity);

/**
 * @brief 发送达妙 POS_FORCE 控制指令
 * @param motor_id 业务逻辑电机 ID
 * @param position 目标位置，单位 rad
 * @param velocity 速度控制值，范围 0-10000
 * @param current 电流控制值，范围 0-10000
 * @return 电机状态码
 */
BusMotorStatus dm_motor_set_pos_force(BusMotorId motor_id, float position, uint16_t velocity, uint16_t current);

#endif
