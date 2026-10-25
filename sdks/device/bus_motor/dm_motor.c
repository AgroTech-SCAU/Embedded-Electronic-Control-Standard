#include "dm_motor.h"

#include "dm_motor/dm_motor_core.h"
#include "dm_motor/dm_motor_protocol.h"

#include <math.h>
#include <string.h>

#define DM_MOTOR_MODE_ACK_TIMEOUT_MS 100u

/* Compatibility wrappers use this bus only; explicit buses never switch globals */
static DmMotorBus s_default_bus;

static const DmMotorProtocol* dm_motor_get_protocol(const DmMotorInstance* context);
static BusMotorStatus dm_motor_driver_basic(void* driver_context, uint16_t instance, BusMotorBasicAction action);
static BusMotorStatus dm_motor_driver_activate(void* driver_context, uint16_t instance, BusMotorProfile profile);
static BusMotorStatus dm_motor_driver_command(void* driver_context, uint16_t instance, BusMotorCommand command);
static BusMotorStatus dm_motor_driver_feedback(void* driver_context, uint16_t instance, BusMotorFeedback* feedback);

static const BusMotorDriver s_dm_motor_driver = {
    .basic = dm_motor_driver_basic,
    .activate = dm_motor_driver_activate,
    .command = dm_motor_driver_command,
    .feedback = dm_motor_driver_feedback,
    .group_command = 0,
};

static DmMotorBus* dm_motor_bus_for_id(BusMotorId id, DmMotorInstance** context) {
    uint16_t instance;
    DmMotorBus* bus = bus_motor_driver_context(id, &s_dm_motor_driver, &instance);
    *context = bus != 0 ? dm_motor_registry_at(&bus->registry, instance) : 0;
    return bus;
}

static const DmMotorProtocol* dm_motor_get_protocol(const DmMotorInstance* context) {
    if(context == 0) return 0;
    switch(context->firmware.major) {
        case DM_MOTOR_FIRMWARE_V3: return &dm_motor_protocol_v3;
        case DM_MOTOR_FIRMWARE_V4: return &dm_motor_protocol_v4;
        default: return 0;
    }
}

static BusMotorProfileMask dm_motor_get_profiles(const DmMotorInstance* context) {
    const DmMotorProtocol* protocol = dm_motor_get_protocol(context);
    BusMotorProfileMask profiles = 0u;
    if(protocol == 0 || protocol->supports_mode == 0) return 0u;
    if(protocol->supports_mode(DM_MOTOR_MODE_POS_VEL)) profiles |= BUS_MOTOR_PROFILE_POSITION;
    if(protocol->supports_mode(DM_MOTOR_MODE_VEL)) profiles |= BUS_MOTOR_PROFILE_VELOCITY;
    if(protocol->supports_mode(DM_MOTOR_MODE_MIT)) profiles |= BUS_MOTOR_PROFILE_TORQUE | BUS_MOTOR_PROFILE_IMPEDANCE;
    return profiles;
}

static BusMotorStatus dm_motor_profile_to_mode(BusMotorProfile profile, DmMotorMode* mode) {
    switch(profile) {
        case BUS_MOTOR_PROFILE_POSITION: *mode = DM_MOTOR_MODE_POS_VEL; return MOTOR_STATUS_OK;
        case BUS_MOTOR_PROFILE_VELOCITY: *mode = DM_MOTOR_MODE_VEL; return MOTOR_STATUS_OK;
        case BUS_MOTOR_PROFILE_TORQUE:
        case BUS_MOTOR_PROFILE_IMPEDANCE: *mode = DM_MOTOR_MODE_MIT; return MOTOR_STATUS_OK;
        default: return MOTOR_STATUS_UNSUPPORTED;
    }
}

BusMotorStatus dm_motor_bus_init(DmMotorBus* bus, const BusMotorPortOps* ops,
                                 DmMotorInstance* instances, uint16_t capacity) {
    BusMotorStatus status;
    if(bus == 0 || ops == 0 || (ops->send == 0 && ops->send_frame == 0) || instances == 0 || capacity == 0u)
        return MOTOR_STATUS_INVALID_PARAM;
    /* Registry entries refer to this exact bus and instance index. Replacing
     * its storage while bound would alias old logical IDs to unrelated motors */
    if(bus_motor_driver_has_context(bus)) return MOTOR_STATUS_ALREADY_BOUND;
    /* ops may be &bus->ops during a legal reset after clearing bindings */
    {
        const BusMotorPortOps saved_ops = *ops;
        memset(bus, 0, sizeof(*bus));
        bus->ops = saved_ops;
    }
    status = dm_motor_registry_init(&bus->registry, instances, capacity);
    if(status == MOTOR_STATUS_OK) bus->initialized = true;
    return status;
}

BusMotorStatus dm_motor_init(const BusMotorPortOps* ops, DmMotorInstance* instances, uint16_t capacity) {
    return dm_motor_bus_init(&s_default_bus, ops, instances, capacity);
}

BusMotorStatus dm_motor_bus_bind(DmMotorBus* bus, BusMotorId motor_id, const DmMotorConfig* config) {
    const DmMotorProtocol* protocol;
    DmMotorInstance* context;
    BusMotorStatus status;
    uint16_t instance;
    if(bus == 0 || !bus->initialized) return MOTOR_STATUS_NOT_INITIALIZE;
    if(config == 0 || config->feedback_timeout_ms >= 0x80000000u ||
       (config->feedback_timeout_ms != 0u && !bus_motor_port_has_clock(&bus->ops)))
        return MOTOR_STATUS_INVALID_PARAM;
    status = dm_motor_registry_register(&bus->registry, motor_id, config, &instance, &context);
    if(status != MOTOR_STATUS_OK) return status;
    protocol = dm_motor_get_protocol(context);
    if(protocol == 0 || protocol->supports_mode == 0 || !protocol->supports_mode(context->mode)) {
        (void)dm_motor_registry_unregister(&bus->registry, instance);
        return MOTOR_STATUS_UNSUPPORTED;
    }
    status = bus_motor_driver_register_with_context(motor_id, &s_dm_motor_driver, bus, instance,
                                                    dm_motor_get_profiles(context));
    if(status != MOTOR_STATUS_OK) (void)dm_motor_registry_unregister(&bus->registry, instance);
    return status;
}

BusMotorStatus dm_motor_bind(BusMotorId motor_id, const DmMotorConfig* config) {
    return dm_motor_bus_bind(&s_default_bus, motor_id, config);
}

/* A parameter response must match both its full payload CAN ID and the master ID
 * The position byte can be 0x33/0x55; it is not a frame-type discriminator alone */
static DmMotorInstance* dm_motor_parameter_context(DmMotorBus* bus, uint32_t frame_id, const uint8_t* data) {
    uint16_t can_id = (uint16_t)data[0] | ((uint16_t)data[1] << 8);
    DmMotorInstance* context = dm_motor_registry_find_by_can_id(&bus->registry, can_id);
    const DmMotorProtocol* protocol = dm_motor_get_protocol(context);
    if(context == 0 || context->master_id != frame_id || protocol == 0 ||
       protocol->is_parameter == 0 || !protocol->is_parameter(data)) return 0;
    return context;
}

static void dm_motor_accept_parameter(DmMotorBus* bus, DmMotorInstance* context, const uint8_t* data,
                                      uint32_t received_ms) {
    const DmMotorProtocol* protocol = dm_motor_get_protocol(context);
    const uint32_t elapsed_ms = bus_motor_port_now_ms(&bus->ops) - context->mode_request_ms;
    const uint32_t arrival_ms = received_ms - context->mode_request_ms;
    /* Preserve ISR arrival time: an ACK queued before a new request cannot
     * confirm that request merely because it is parsed afterwards. Unsigned
     * subtraction rejects pre-request timestamps and handles clock wrap */
    if(context->mode_pending && elapsed_ms < DM_MOTOR_MODE_ACK_TIMEOUT_MS &&
       arrival_ms <= elapsed_ms && arrival_ms < DM_MOTOR_MODE_ACK_TIMEOUT_MS &&
       protocol != 0 && protocol->parse_parameter != 0) {
        (void)protocol->parse_parameter(context, data);
    }
}

static BusMotorStatus dm_motor_receive_feedback(DmMotorBus* bus, uint32_t frame_id, const uint8_t* data,
                                                uint32_t received_ms, BusMotorFeedback* feedback) {
    BusMotorFeedback parsed = { 0 };
    const uint16_t payload_id = (uint16_t)(data[0] & 0x0Fu);
    DmMotorInstance* context = dm_motor_registry_find_by_feedback(&bus->registry, (uint16_t)frame_id, payload_id);
    const DmMotorProtocol* protocol;
    BusMotorStatus status;
    if(context == 0 || context->master_id != frame_id || payload_id != (context->can_id & 0x0Fu))
        return MOTOR_STATUS_NOT_FOUND;
    protocol = dm_motor_get_protocol(context);
    if(protocol == 0 || protocol->decode_feedback == 0) return MOTOR_STATUS_UNSUPPORTED;
    status = protocol->decode_feedback(context, data, &parsed);
    if(status != MOTOR_STATUS_OK) return status;
    parsed.id = context->motor_id;
    context->feedback = parsed;
    context->has_feedback = true;
    context->rx_count++;
    context->last_rx_ms = received_ms;
    if(feedback != 0) *feedback = parsed;
    return MOTOR_STATUS_OK;
}

BusMotorStatus dm_motor_bus_receive_at(DmMotorBus* bus, uint32_t frame_id, const uint8_t* data,
                                       uint8_t len, uint32_t received_ms,
                                       BusMotorFeedback* feedback, bool* is_feedback) {
    DmMotorInstance* context;
    BusMotorStatus status;
    if(is_feedback != 0) *is_feedback = false;
    if(bus == 0 || !bus->initialized) return MOTOR_STATUS_NOT_INITIALIZE;
    if(data == 0 || len != DM_MOTOR_CMD_LEN || frame_id > 0x7FFu) return MOTOR_STATUS_INVALID_PARAM;
    context = dm_motor_parameter_context(bus, frame_id, data);
    if(context != 0) {
        dm_motor_accept_parameter(bus, context, data, received_ms);
        return MOTOR_STATUS_OK;
    }
    status = dm_motor_receive_feedback(bus, frame_id, data, received_ms, feedback);
    if(status == MOTOR_STATUS_OK && is_feedback != 0) *is_feedback = true;
    return status;
}

BusMotorStatus dm_motor_bus_receive(DmMotorBus* bus, uint32_t frame_id, const uint8_t* data,
                                    uint8_t len, BusMotorFeedback* feedback, bool* is_feedback) {
    if(bus == 0 || !bus->initialized) return MOTOR_STATUS_NOT_INITIALIZE;
    return dm_motor_bus_receive_at(bus, frame_id, data, len, bus_motor_port_now_ms(&bus->ops), feedback, is_feedback);
}

BusMotorStatus dm_motor_parse_feedback_frame(uint32_t frame_id, const uint8_t data[DM_MOTOR_CMD_LEN],
                                             BusMotorFeedback* feedback) {
    if(!s_default_bus.initialized) return MOTOR_STATUS_NOT_INITIALIZE;
    if(data == 0 || frame_id > 0x7FFu) return MOTOR_STATUS_INVALID_PARAM;
    return dm_motor_receive_feedback(&s_default_bus, frame_id, data, bus_motor_port_now_ms(&s_default_bus.ops), feedback);
}

bool dm_motor_parse_parameter_frame(uint32_t frame_id, const uint8_t data[DM_MOTOR_CMD_LEN]) {
    DmMotorInstance* context;
    if(!s_default_bus.initialized || data == 0 || frame_id > 0x7FFu) return false;
    context = dm_motor_parameter_context(&s_default_bus, frame_id, data);
    if(context == 0) return false;
    dm_motor_accept_parameter(&s_default_bus, context, data, bus_motor_port_now_ms(&s_default_bus.ops));
    return true;
}

static BusMotorStatus dm_motor_send_frame(DmMotorBus* bus, const DmMotorProtocolFrame* frame) {
    if(bus == 0 || !bus->initialized) return MOTOR_STATUS_NOT_INITIALIZE;
    if(frame == 0) return MOTOR_STATUS_INVALID_PARAM;
    return bus_motor_port_send(&bus->ops, frame->id, frame->data, frame->len);
}

static BusMotorStatus dm_motor_send_special(DmMotorBus* bus, DmMotorInstance* context, DmMotorSpecialCommand command) {
    DmMotorProtocolFrame frame;
    const DmMotorProtocol* protocol = dm_motor_get_protocol(context);
    BusMotorStatus status;
    if(protocol == 0 || protocol->build_special == 0) return MOTOR_STATUS_UNSUPPORTED;
    status = protocol->build_special(context, command, &frame);
    return status == MOTOR_STATUS_OK ? dm_motor_send_frame(bus, &frame) : status;
}

static void dm_motor_cancel_mode(DmMotorBus* bus, DmMotorInstance* context) {
    if(context->mode_pending) {
        context->mode_pending = false;
        context->mode_confirmed = false;
        context->mode_uncertain = true;
        context->uncertain_mode = context->requested_mode;
        context->mode_quarantine = true;
        context->mode_cancel_ms = bus_motor_port_now_ms(&bus->ops);
    }
    (void)bus_motor_driver_reset_profile(context->motor_id);
}

static BusMotorStatus dm_motor_disable(DmMotorBus* bus, DmMotorInstance* context) {
    BusMotorStatus status;
    dm_motor_cancel_mode(bus, context);
    status = dm_motor_send_special(bus, context, DM_MOTOR_SPECIAL_DISABLE);
    if(context->mode_uncertain && context->uncertain_mode != context->mode &&
       context->firmware.major == DM_MOTOR_FIRMWARE_V4) {
        DmMotorInstance target = *context;
        BusMotorStatus target_status;
        target.mode = context->uncertain_mode;
        target_status = dm_motor_send_special(bus, &target, DM_MOTOR_SPECIAL_DISABLE);
        if(status == MOTOR_STATUS_OK) status = target_status;
    }
    return status;
}

static BusMotorStatus dm_motor_switch_mode_context(DmMotorBus* bus, DmMotorInstance* context, DmMotorMode mode) {
    const DmMotorProtocol* protocol = dm_motor_get_protocol(context);
    DmMotorProtocolFrame frame;
    BusMotorStatus status;
    uint32_t now;
    if(protocol == 0 || protocol->supports_mode == 0 || protocol->build_switch_mode == 0 ||
       !protocol->supports_mode(mode)) return MOTOR_STATUS_UNSUPPORTED;
    if(!bus_motor_port_has_clock(&bus->ops)) return MOTOR_STATUS_PORT_ERROR;
    now = bus_motor_port_now_ms(&bus->ops);
    if(context->mode_pending) {
        if((uint32_t)(now - context->mode_request_ms) >= DM_MOTOR_MODE_ACK_TIMEOUT_MS) {
            dm_motor_cancel_mode(bus, context);
            return MOTOR_STATUS_TIMEOUT;
        }
        if(context->requested_mode != mode) return MOTOR_STATUS_BUSY;
        if(context->mode_ack_sequence != context->mode_request_ack_sequence && context->mode_ack_value == (uint32_t)mode) {
            context->mode = mode;
            context->mode_confirmed = true;
            context->mode_pending = false;
            context->mode_uncertain = false;
            return MOTOR_STATUS_OK;
        }
        return MOTOR_STATUS_BUSY;
    }
    if(context->mode_quarantine) {
        if((uint32_t)(now - context->mode_cancel_ms) < DM_MOTOR_MODE_ACK_TIMEOUT_MS) return MOTOR_STATUS_BUSY;
        context->mode_quarantine = false;
    }
    if(context->mode == mode && context->mode_confirmed) return MOTOR_STATUS_OK;
    status = protocol->build_switch_mode(context, mode, &frame);
    if(status != MOTOR_STATUS_OK) return status;
    status = dm_motor_send_frame(bus, &frame);
    if(status != MOTOR_STATUS_OK) return status;
    context->requested_mode = mode;
    context->mode_request_ms = now;
    context->mode_request_ack_sequence = context->mode_ack_sequence;
    context->mode_pending = true;
    (void)bus_motor_driver_reset_profile(context->motor_id);
    return MOTOR_STATUS_BUSY;
}

static BusMotorStatus dm_motor_apply_command(DmMotorBus* bus, DmMotorInstance* context) {
    const DmMotorProtocol* protocol = dm_motor_get_protocol(context);
    DmMotorProtocolFrame frame;
    BusMotorStatus status;
    if(context->mode_pending) return MOTOR_STATUS_BUSY;
    if(!context->mode_confirmed) return MOTOR_STATUS_PROFILE_MISMATCH;
    if(protocol == 0 || protocol->build_control == 0) return MOTOR_STATUS_UNSUPPORTED;
    status = protocol->build_control(context, &frame);
    return status == MOTOR_STATUS_OK ? dm_motor_send_frame(bus, &frame) : status;
}

BusMotorStatus dm_motor_clear_error(BusMotorId motor_id) {
    DmMotorInstance* context;
    DmMotorBus* bus = dm_motor_bus_for_id(motor_id, &context);
    if(context == 0) return MOTOR_STATUS_NOT_FOUND;
    if(context->mode_pending) return MOTOR_STATUS_BUSY;
    return dm_motor_send_special(bus, context, DM_MOTOR_SPECIAL_CLEAR_ERROR);
}

BusMotorStatus dm_motor_save_zero(BusMotorId motor_id) {
    DmMotorInstance* context;
    DmMotorBus* bus = dm_motor_bus_for_id(motor_id, &context);
    if(context == 0) return MOTOR_STATUS_NOT_FOUND;
    if(context->mode_pending) return MOTOR_STATUS_BUSY;
    return dm_motor_send_special(bus, context, DM_MOTOR_SPECIAL_SAVE_ZERO);
}

BusMotorStatus dm_motor_switch_mode(BusMotorId motor_id, DmMotorMode mode) {
    DmMotorInstance* context;
    DmMotorBus* bus = dm_motor_bus_for_id(motor_id, &context);
    BusMotorStatus status;
    if(context == 0) return MOTOR_STATUS_NOT_FOUND;
    status = dm_motor_switch_mode_context(bus, context, mode);
    if(status == MOTOR_STATUS_OK) (void)bus_motor_driver_reset_profile(motor_id);
    return status;
}

BusMotorStatus dm_motor_set_pos_vel(BusMotorId motor_id, float position, float velocity) {
    DmMotorInstance* context;
    DmMotorBus* bus = dm_motor_bus_for_id(motor_id, &context);
    if(context == 0) return MOTOR_STATUS_NOT_FOUND;
    if(context->mode_pending) return MOTOR_STATUS_BUSY;
    if(context->mode != DM_MOTOR_MODE_POS_VEL || !context->mode_confirmed) return MOTOR_STATUS_PROFILE_MISMATCH;
    if(!isfinite(position) || !isfinite(velocity) || position < -context->limits.q_max || position > context->limits.q_max ||
       velocity < -context->pos_vel_max_speed_rad_s || velocity > context->pos_vel_max_speed_rad_s)
        return MOTOR_STATUS_INVALID_PARAM;
    context->position = position;
    context->velocity = velocity;
    return dm_motor_apply_command(bus, context);
}

BusMotorStatus dm_motor_set_pos_force(BusMotorId motor_id, float position, uint16_t velocity, uint16_t current) {
    DmMotorProtocolFrame frame;
    DmMotorInstance* context;
    DmMotorBus* bus = dm_motor_bus_for_id(motor_id, &context);
    const DmMotorProtocol* protocol = dm_motor_get_protocol(context);
    BusMotorStatus status;
    if(context == 0) return MOTOR_STATUS_NOT_FOUND;
    if(context->mode_pending) return MOTOR_STATUS_BUSY;
    if(!context->mode_confirmed || context->mode != DM_MOTOR_MODE_POS_FORCE) return MOTOR_STATUS_PROFILE_MISMATCH;
    if(!isfinite(position) || position < -context->limits.q_max || position > context->limits.q_max ||
       velocity > DM_MOTOR_POS_FORCE_VEL_MAX || current > DM_MOTOR_POS_FORCE_CURRENT_MAX)
        return MOTOR_STATUS_INVALID_PARAM;
    if(protocol == 0 || protocol->build_pos_force == 0) return MOTOR_STATUS_UNSUPPORTED;
    status = protocol->build_pos_force(context, position, velocity, current, &frame);
    if(status != MOTOR_STATUS_OK) return status;
    context->position = position;
    return dm_motor_send_frame(bus, &frame);
}

static BusMotorStatus dm_motor_driver_basic(void* driver_context, uint16_t instance, BusMotorBasicAction action) {
    DmMotorBus* bus = driver_context;
    DmMotorInstance* context = bus != 0 ? dm_motor_registry_at(&bus->registry, instance) : 0;
    if(context == 0) return MOTOR_STATUS_NOT_FOUND;
    if(action == BUS_MOTOR_BASIC_DISABLE) return dm_motor_disable(bus, context);
    if(action == BUS_MOTOR_BASIC_STOP && (context->mode_pending || !context->mode_confirmed))
        return dm_motor_disable(bus, context);
    if(context->mode_pending) return MOTOR_STATUS_BUSY;
    switch(action) {
        case BUS_MOTOR_BASIC_ENABLE:
            if(!context->mode_confirmed) return MOTOR_STATUS_PROFILE_MISMATCH;
            return dm_motor_send_special(bus, context, DM_MOTOR_SPECIAL_ENABLE);
        case BUS_MOTOR_BASIC_STOP:
            context->velocity = 0.0f;
            context->torque = 0.0f;
            return dm_motor_apply_command(bus, context);
        case BUS_MOTOR_BASIC_BRAKE:
            if(context->mode == DM_MOTOR_MODE_VEL || context->mode == DM_MOTOR_MODE_POS_FORCE) return MOTOR_STATUS_UNSUPPORTED;
            if(context->has_feedback) context->position = context->feedback.position;
            context->velocity = 0.0f;
            context->torque = 0.0f;
            if(context->mode == DM_MOTOR_MODE_MIT) {
                context->kp = DM_MOTOR_DEFAULT_KP;
                context->kd = DM_MOTOR_DEFAULT_KD;
            }
            return dm_motor_apply_command(bus, context);
        default: return MOTOR_STATUS_INVALID_PARAM;
    }
}

static BusMotorStatus dm_motor_driver_activate(void* driver_context, uint16_t instance, BusMotorProfile profile) {
    DmMotorBus* bus = driver_context;
    DmMotorInstance* context = bus != 0 ? dm_motor_registry_at(&bus->registry, instance) : 0;
    DmMotorMode mode;
    BusMotorStatus status;
    if(context == 0) return MOTOR_STATUS_NOT_FOUND;
    status = dm_motor_profile_to_mode(profile, &mode);
    return status == MOTOR_STATUS_OK ? dm_motor_switch_mode_context(bus, context, mode) : status;
}

static BusMotorStatus dm_motor_driver_command(void* driver_context, uint16_t instance, BusMotorCommand command) {
    DmMotorBus* bus = driver_context;
    DmMotorInstance* context = bus != 0 ? dm_motor_registry_at(&bus->registry, instance) : 0;
    const BusMotorImpedanceCommand* imp;
    if(context == 0) return MOTOR_STATUS_NOT_FOUND;
    if(context->mode_pending) return MOTOR_STATUS_BUSY;
    if(!context->mode_confirmed) return MOTOR_STATUS_PROFILE_MISMATCH;
    if(command.type == BUS_MOTOR_CMD_IMPEDANCE) {
        imp = &command.data.imp;
        if(!isfinite(imp->position) || !isfinite(imp->velocity) || !isfinite(imp->kp) ||
           !isfinite(imp->kd) || !isfinite(imp->torque)) return MOTOR_STATUS_INVALID_PARAM;
    }
    else if((command.type == BUS_MOTOR_CMD_POSITION || command.type == BUS_MOTOR_CMD_VELOCITY ||
             command.type == BUS_MOTOR_CMD_TORQUE) && !isfinite(command.data.scalar)) return MOTOR_STATUS_INVALID_PARAM;
    switch(command.type) {
        case BUS_MOTOR_CMD_POSITION: return dm_motor_set_pos_vel(context->motor_id, command.data.scalar, context->velocity);
        case BUS_MOTOR_CMD_VELOCITY:
            if(context->mode != DM_MOTOR_MODE_VEL) return MOTOR_STATUS_PROFILE_MISMATCH;
            if(command.data.scalar < -context->limits.dq_max || command.data.scalar > context->limits.dq_max)
                return MOTOR_STATUS_INVALID_PARAM;
            context->velocity = command.data.scalar;
            return dm_motor_apply_command(bus, context);
        case BUS_MOTOR_CMD_TORQUE:
            if(context->mode != DM_MOTOR_MODE_MIT || command.data.scalar < -context->limits.tau_max ||
               command.data.scalar > context->limits.tau_max) return MOTOR_STATUS_INVALID_PARAM;
            context->position = 0.0f;
            context->velocity = 0.0f;
            context->kp = 0.0f;
            context->kd = 0.0f;
            context->torque = command.data.scalar;
            return dm_motor_apply_command(bus, context);
        case BUS_MOTOR_CMD_IMPEDANCE:
            imp = &command.data.imp;
            if(context->mode != DM_MOTOR_MODE_MIT || imp->position < -context->limits.q_max || imp->position > context->limits.q_max ||
               imp->velocity < -context->limits.dq_max || imp->velocity > context->limits.dq_max ||
               imp->kp < 0.0f || imp->kp > DM_MOTOR_MIT_KP_MAX || imp->kd < 0.0f || imp->kd > DM_MOTOR_MIT_KD_MAX ||
               imp->torque < -context->limits.tau_max || imp->torque > context->limits.tau_max) return MOTOR_STATUS_INVALID_PARAM;
            context->position = imp->position;
            context->velocity = imp->velocity;
            context->kp = imp->kp;
            context->kd = imp->kd;
            context->torque = imp->torque;
            return dm_motor_apply_command(bus, context);
        default: return MOTOR_STATUS_UNSUPPORTED;
    }
}

static BusMotorStatus dm_motor_driver_feedback(void* driver_context, uint16_t instance, BusMotorFeedback* feedback) {
    const DmMotorBus* bus = driver_context;
    const DmMotorInstance* context = bus != 0 ? dm_motor_registry_at_const(&bus->registry, instance) : 0;
    if(context == 0) return MOTOR_STATUS_NOT_FOUND;
    if(feedback == 0) return MOTOR_STATUS_INVALID_PARAM;
    if(!context->has_feedback) return MOTOR_STATUS_NO_FEEDBACK;
    if(context->feedback_timeout_ms != 0u &&
       (uint32_t)(bus_motor_port_now_ms(&bus->ops) - context->last_rx_ms) >= context->feedback_timeout_ms)
        return MOTOR_STATUS_TIMEOUT;
    *feedback = context->feedback;
    return MOTOR_STATUS_OK;
}
