#pragma once

#include <stdint.h>

#define FANBLAST_LOCK_PATH       "/system_tmp/fanblast.lock"
#define FANBLAST_STOCK_PATH      "/system_tmp/fanblast.stock"
#define FANBLAST_STOP_PATH       "/system_tmp/fanblast.stop"
#define FANBLAST_LOG_PATH        "/system_tmp/fanblast.log"

#define ICC_FAN_DEV              "/dev/icc_fan"
#define ICC_FAN_GET_CURRENT_DUTY 0xC0148F02UL // 20 B
#define ICC_FAN_SET_AUTOSERVO    0xC01C8F07UL // 28 B
#define ICC_FAN_GET_AUTOSERVO    0xC01C8F08UL // 28 B
#define ICC_FAN_GET_EXTENDED     0xC0148F09UL // 20 B

#define ICC_FAN_OBJ_SIZE         28
#define ICC_FAN_BUF_SIZE         32

#define FAN_C256(c)              ((c) * 256)
#define FAN_STOCK_DEFAULT_C256   FAN_C256(91)

typedef struct fan_telemetry {
    int cpu_c;    // -1 if unavailable
    int soc_c;    // -1 if unavailable
    int duty_q10; // 0..1024, -1 if unavailable
    int duty_pct; // 0..100, -1 if unavailable
} fan_telemetry_t;

void fan_set_proc_name(const char *name);
void fan_notify(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void fan_log(const char *tag, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));

// stock targets are whole degrees in 60..95 C
int  fan_stock_ok(int c256);
int  fan_stock_load(void);
void fan_stock_save(int c256);

int  fan_icc_get_target_c256(void);
int  fan_icc_set_target_c256(int c256);

void fan_read_telemetry(fan_telemetry_t *out);
