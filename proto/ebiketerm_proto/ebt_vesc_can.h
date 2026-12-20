#pragma once
// ============================================================================
//  Парсери штатних CAN-кадрів VESC (FW 6.02). Усе big-endian.
//  ext_id = (CMD << 8) | VESC_ID.  Вмикати STATUS-кадри у VESC Tool.
// ============================================================================
#include <stdint.h>

#define VESC_EID(cmd, id)       (((uint32_t)(cmd) << 8) | ((uint32_t)(id) & 0xFF))
#define VESC_CMD_FROM_EID(eid)  (((eid) >> 8) & 0xFF)
#define VESC_ID_FROM_EID(eid)   ((eid) & 0xFF)

enum {
    VESC_CMD_SET_DUTY            = 0,
    VESC_CMD_SET_CURRENT         = 1,
    VESC_CMD_SET_CURRENT_BRAKE   = 2,
    VESC_CMD_SET_RPM             = 3,
    VESC_CMD_STATUS              = 9,
    VESC_CMD_SET_CURRENT_REL     = 10,
    VESC_CMD_STATUS_2            = 14,
    VESC_CMD_STATUS_3            = 15,
    VESC_CMD_STATUS_4            = 16,
    VESC_CMD_STATUS_5            = 27,
    VESC_CMD_STATUS_6            = 58,
	VESC_CMD_SET_CURRENT_BRAKE_REL = 11,
};

static inline int16_t vesc_be_i16(const uint8_t *d, int o){ return (int16_t)((d[o]<<8)|d[o+1]); }
static inline int32_t vesc_be_i32(const uint8_t *d, int o){
    return (int32_t)(((uint32_t)d[o]<<24)|((uint32_t)d[o+1]<<16)|((uint32_t)d[o+2]<<8)|d[o+3]);
}

// STATUS (9): ERPM, Current, Duty
typedef struct { float erpm; float current_a; float duty; } vesc_status_t;
static inline void vesc_parse_status(const uint8_t d[8], vesc_status_t *s){
    s->erpm = (float)vesc_be_i32(d,0);
    s->current_a = vesc_be_i16(d,4) / 10.0f;
    s->duty = vesc_be_i16(d,6) / 1000.0f;
}

// STATUS_4 (16): Temp FET, Temp Motor, Current In, PID pos
typedef struct { float t_fet; float t_mot; float current_in_a; float pid_pos; } vesc_status4_t;
static inline void vesc_parse_status4(const uint8_t d[8], vesc_status4_t *s){
    s->t_fet = vesc_be_i16(d,0) / 10.0f;
    s->t_mot = vesc_be_i16(d,2) / 10.0f;
    s->current_in_a = vesc_be_i16(d,4) / 10.0f;
    s->pid_pos = vesc_be_i16(d,6) / 50.0f;
}

// STATUS_5 (27): Tachometer, Voltage In
typedef struct { int32_t tacho; float v_in; } vesc_status5_t;
static inline void vesc_parse_status5(const uint8_t d[8], vesc_status5_t *s){
    s->tacho = vesc_be_i32(d,0);
    s->v_in = vesc_be_i16(d,4) / 10.0f;
}

// STATUS_6 (28): ADC1, ADC2, ADC3, PPM  -> газ / гальмо / PAS-через-PPM
// УВАГА: масштаб (scale) перевірити для 6.02 у datatypes.h/comm_can.c.
//        Тип — scaled int16; типово scale = 1e3. Тут поки /1000.
typedef struct { float adc1; float adc2; float adc3; float ppm; } vesc_status6_t;
static inline void vesc_parse_status6(const uint8_t d[8], vesc_status6_t *s){
    s->adc1 = vesc_be_i16(d,0) / 1000.0f; // TODO: verify scale
    s->adc2 = vesc_be_i16(d,2) / 1000.0f; // TODO: verify scale
    s->adc3 = vesc_be_i16(d,4) / 1000.0f; // TODO: verify scale
    s->ppm  = vesc_be_i16(d,6) / 1000.0f; // TODO: verify scale
}
