/**
 * @file assemble_motor.c
 * @brief 达妙电机硬件映射与 CAN1 驱动装配
 */

#include "assemble.h"

#include "bus_motor/bus_motor.h"
#include "bus_motor/dm_motor.h"
#include "delay.h"
#include "log.h"
#include "main.h"
#include "motor_test.h"
#include "stm32_hal_can.h"

#include <string.h>

#define MOTOR_CAN_ENABLE_DELAY_MS 10u

/**
 * 逻辑 ID 标识业务中的电机角色 can_id 是电机接收命令的物理 CAN 地址
 * master_id 是主控接收该电机反馈的物理 CAN 地址
 */
typedef struct {
    BusMotorId logical_id;
    DmMotorConfig dm_config;
} DmMotorBinding;

static const DmMotorBinding s_motor_bindings[] = {
    {
        .logical_id = (BusMotorId)MOTOR_TEST_ID_MAIN,
        .dm_config = {
            .can_id = 0x01u,
            .master_id = 0x11u,
            .model = DM_MOTOR_MODEL_DMG6220,
            .firmware = {
                .major = DM_MOTOR_FIRMWARE_V4,
            },
            .default_mode = DM_MOTOR_MODE_POS_VEL,
            .feedback_timeout_ms = 100u,
        },
    },
};

/** 驱动实例池与硬件绑定表保持一一对应 */
static DmMotorInstance s_dm_instances[sizeof(s_motor_bindings) / sizeof(s_motor_bindings[0])];

static DmMotorBus s_dm_bus;
#define MOTOR_RX_CAPACITY 64u
typedef struct { uint32_t id; uint32_t received_ms; uint8_t data[8]; } MotorRxFrame;
static MotorRxFrame s_rx_frames[MOTOR_RX_CAPACITY];
static volatile uint8_t s_rx_head;
static volatile uint8_t s_rx_tail;
static volatile bool s_rx_overflow;
static BusMotorStatus assemble_motor_can_send(void* context, uint32_t id, const uint8_t* data, uint8_t len);
static uint32_t assemble_motor_clock(void* context) { (void)context; return HAL_GetTick(); }

static const BusMotorPortOps s_motor_ops = {
    .context = &hfdcan1,
    .send_frame = assemble_motor_can_send,
    .clock_ms = assemble_motor_clock,
};

static void assemble_motor_can_rx(FDCAN_HandleTypeDef* hcan,
                                  const FDCAN_RxHeaderTypeDef* header,
                                  const uint8_t data[8],
                                  void* user);

SystemStatus assemble_motor(void) {
    uint16_t i;

    if(bus_motor.init() != MOTOR_STATUS_OK) {
        return SYSTEM_STATUS_ERROR;
    }
    if(dm_motor_bus_init(&s_dm_bus, &s_motor_ops,
                     s_dm_instances,
                     (uint16_t)(sizeof(s_dm_instances) / sizeof(s_dm_instances[0]))) != MOTOR_STATUS_OK) {
        return SYSTEM_STATUS_ERROR;
    }

    for(i = 0u; i < (uint16_t)(sizeof(s_motor_bindings) / sizeof(s_motor_bindings[0])); i++) {
        if(dm_motor_bus_bind(&s_dm_bus, s_motor_bindings[i].logical_id, &s_motor_bindings[i].dm_config) != MOTOR_STATUS_OK) {
            return SYSTEM_STATUS_ERROR;
        }
    }

    for(i = 0u; i < (uint16_t)(sizeof(s_motor_bindings) / sizeof(s_motor_bindings[0])); i++) {
        const DmMotorBinding* binding = &s_motor_bindings[i];

        log_info("MOTOR binding: logical_id=%u can_id=0x%02X master_id=0x%02X model=%u firmware=%u default_mode=%u",
                 (unsigned int)binding->logical_id,
                 (unsigned int)binding->dm_config.can_id,
                 (unsigned int)binding->dm_config.master_id,
                 (unsigned int)binding->dm_config.model,
                 (unsigned int)binding->dm_config.firmware.major,
                 (unsigned int)binding->dm_config.default_mode);
    }

    s_rx_head = 0u; s_rx_tail = 0u; s_rx_overflow = false;

    /* 按板级定义使能 CAN1 收发器，等待稳定后启动 FDCAN */
    HAL_GPIO_WritePin(CAN1_EN_GPIO_Port, CAN1_EN_Pin, GPIO_PIN_SET);
    delay_ms(MOTOR_CAN_ENABLE_DELAY_MS);

    if(can_register_rx_callback(&hfdcan1, assemble_motor_can_rx, 0) != STM32_HAL_CAN_OK) {
        return SYSTEM_STATUS_ERROR;
    }
    if(can_filter_init(&hfdcan1) != STM32_HAL_CAN_OK) {
        return SYSTEM_STATUS_ERROR;
    }
    if(can_start(&hfdcan1) != STM32_HAL_CAN_OK) {
        return SYSTEM_STATUS_ERROR;
    }

    return SYSTEM_STATUS_OK;
}

static BusMotorStatus assemble_motor_can_send(void* context, uint32_t id, const uint8_t* data, uint8_t len) {
    BspCanStatus status = can_send((FDCAN_HandleTypeDef*)context, id, data, len);
    switch(status) {
        case STM32_HAL_CAN_OK: return MOTOR_STATUS_OK;
        case STM32_HAL_CAN_INVALID_PARAM:
        case STM32_HAL_CAN_INVALID_DLC: return MOTOR_STATUS_INVALID_PARAM;
        case STM32_HAL_CAN_TX_MAILBOX_TIMEOUT: return MOTOR_STATUS_TX_FULL;
        default: return MOTOR_STATUS_PORT_ERROR;
    }
}

static void assemble_motor_can_rx(FDCAN_HandleTypeDef* hcan,
                                  const FDCAN_RxHeaderTypeDef* header,
                                  const uint8_t data[8], void* user) {
    (void)hcan; (void)user;
    if(header == 0 || data == 0 || header->IdType != FDCAN_STANDARD_ID ||
       header->RxFrameType != FDCAN_DATA_FRAME || header->DataLength != FDCAN_DLC_BYTES_8) return;
    uint8_t head = s_rx_head;
    uint8_t next = (uint8_t)((head + 1u) % MOTOR_RX_CAPACITY);
    if(next == s_rx_tail) { s_rx_overflow = true; return; }
    s_rx_frames[head].id = header->Identifier;
    s_rx_frames[head].received_ms = HAL_GetTick();
    memcpy(s_rx_frames[head].data, data, 8u);
    __DMB();
    s_rx_head = next;
}

SystemStatus assemble_motor_process(void) {
    uint32_t primask = __get_PRIMASK();
    __disable_irq();
    bool overflow = s_rx_overflow;
    s_rx_overflow = false;
    __set_PRIMASK(primask);
    while(s_rx_tail != s_rx_head) {
        uint8_t tail = s_rx_tail;
        __DMB();
        MotorRxFrame frame = s_rx_frames[tail];
        __DMB();
        s_rx_tail = (uint8_t)((tail + 1u) % MOTOR_RX_CAPACITY);
        BusMotorFeedback feedback;
        bool is_feedback = false;
        BusMotorStatus status = dm_motor_bus_receive_at(&s_dm_bus, frame.id, frame.data, 8u, frame.received_ms, &feedback, &is_feedback);
        if(status == MOTOR_STATUS_OK && is_feedback) motor_test_on_feedback(&feedback);
    }
    return overflow ? SYSTEM_STATUS_ERROR : SYSTEM_STATUS_OK;
}
