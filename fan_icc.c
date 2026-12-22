#define _GNU_SOURCE

#include "fan_icc.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

typedef struct notify_req {
    char reserved[45];
    char msg[3075];
} notify_req_t;

extern int sceKernelSendNotificationRequest(int device, notify_req_t *req,
                                            size_t size, int blocking)
    __attribute__((weak));
extern int sceKernelSetProcessName(const char *name) __attribute__((weak));

static uint32_t load_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void store_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

void fan_set_proc_name(const char *name) {
    if (sceKernelSetProcessName)
        (void)sceKernelSetProcessName(name);
    (void)syscall(SYS_thr_set_name, -1, name);
}

void fan_notify(const char *fmt, ...) {
    if (!sceKernelSendNotificationRequest)
        return;
    notify_req_t req;
    memset(&req, 0, sizeof(req));
    va_list ap;
    va_start(ap, fmt);
    (void)vsnprintf(req.msg, sizeof(req.msg), fmt, ap);
    va_end(ap);
    (void)sceKernelSendNotificationRequest(0, &req, sizeof(req), 0);
}

void fan_log(const char *tag, const char *fmt, ...) {
    FILE *f = fopen(FANBLAST_LOG_PATH, "a");
    if (!f)
        return;

    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    fprintf(f, "[%lld.%03ld] %s: ",
            (long long)ts.tv_sec, ts.tv_nsec / 1000000L, tag);

    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);

    fputc('\n', f);
    fclose(f);
}

int fan_stock_ok(int c256) {
    return c256 >= FAN_C256(60) && c256 <= FAN_C256(95) && (c256 % 256) == 0;
}

int fan_stock_load(void) {
    FILE *f = fopen(FANBLAST_STOCK_PATH, "r");
    if (!f)
        return -1;
    int val = -1;
    if (fscanf(f, "%d", &val) != 1 || !fan_stock_ok(val))
        val = -1;
    fclose(f);
    return val;
}

void fan_stock_save(int c256) {
    if (!fan_stock_ok(c256))
        return;
    const char *tmp = FANBLAST_STOCK_PATH ".tmp";
    FILE *f = fopen(tmp, "w");
    if (!f)
        return;
    int ok = fprintf(f, "%d\n", c256) > 0;
    if (fflush(f) != 0)
        ok = 0;
    if (fclose(f) != 0)
        ok = 0;
    if (!ok || rename(tmp, FANBLAST_STOCK_PATH) != 0)
        (void)unlink(tmp);
}

static int icc_ioctl(unsigned long req, uint8_t buf[ICC_FAN_BUF_SIZE]) {
    int fd = open(ICC_FAN_DEV, O_RDWR, 0);
    if (fd < 0)
        fd = open(ICC_FAN_DEV, O_RDONLY, 0);
    if (fd < 0)
        return -1;
    int rc = ioctl(fd, req, buf);
    int saved = errno;
    close(fd);
    errno = saved;
    return rc < 0 ? -1 : 0;
}

int fan_icc_get_target_c256(void) {
    uint8_t b[ICC_FAN_BUF_SIZE];
    memset(b, 0, sizeof(b));
    if (icc_ioctl(ICC_FAN_GET_AUTOSERVO, b) != 0 || b[0] != 0 || b[1] != 0)
        return -1;
    uint32_t v = load_le32(b + 4);
    if (v > 255u * 256u)
        return -1;
    return (int)v;
}

int fan_icc_set_target_c256(int c256) {
    if (c256 < 0)
        c256 = 0;
    if (c256 > FAN_C256(100))
        c256 = FAN_C256(100);

    uint8_t b[ICC_FAN_BUF_SIZE];
    memset(b, 0, sizeof(b));
    if (icc_ioctl(ICC_FAN_GET_AUTOSERVO, b) != 0 || b[0] != 0 || b[1] != 0)
        return -1;

    b[0] = 0;
    b[1] = 0;
    b[2] = 0;
    store_le32(b + 4, (uint32_t)c256);

    if (icc_ioctl(ICC_FAN_SET_AUTOSERVO, b) != 0 || b[0] != 0 || b[1] != 0)
        return -1;
    return 0;
}
