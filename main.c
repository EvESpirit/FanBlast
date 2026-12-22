// FanBlast.elf - pins the PS5 fan to 100% until stopped.

#define _GNU_SOURCE

#include "fan_icc.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <time.h>
#include <unistd.h>

#define LOG_HEARTBEAT_TICKS  15
#define DUTY_NEAR_MAX_Q10    1000 // ~97.7% PWM

static volatile sig_atomic_t g_stop = 0;

static void on_stop_signal(int sig) {
    (void)sig;
    g_stop = 1;
}

static void install_signals(void) {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_stop_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
}

static void sleep_1s(void) {
    struct timespec req = {1, 0};
    struct timespec rem;
    while (!g_stop && nanosleep(&req, &rem) != 0 && errno == EINTR)
        req = rem;
}

static int acquire_main_lock(void) {
    int fd = open(FANBLAST_LOCK_PATH, O_RDWR | O_CREAT, 0666);
    if (fd < 0)
        return -1;
    if (flock(fd, LOCK_EX | LOCK_NB) == 0)
        return fd;
    close(fd);
    return -1;
}

int main(void) {
    fan_set_proc_name("FanBlast.elf");

    int lock_fd = acquire_main_lock();
    if (lock_fd < 0) {
        fan_notify("FanBlast is already running (MAX)");
        return 0;
    }

    (void)unlink(FANBLAST_STOP_PATH);
    install_signals();

    int stock_c256 = FAN_STOCK_DEFAULT_C256;
    int initial_c256 = fan_icc_get_target_c256();
    if (fan_stock_ok(initial_c256)) {
        stock_c256 = initial_c256;
        fan_stock_save(initial_c256);
    } else {
        int saved = fan_stock_load();
        stock_c256 = fan_stock_ok(saved) ? saved : FAN_STOCK_DEFAULT_C256;
    }

    int active_c256 = FAN_C256(20);
    if (fan_icc_set_target_c256(active_c256) != 0) {
        fan_log("main", "failed to write /dev/icc_fan (initial=%d errno=%d)",
                initial_c256, errno);
        fan_notify("FanBlast error\nCould not access /dev/icc_fan");
        close(lock_fd);
        return 1;
    }

    fan_telemetry_t tel;
    fan_read_telemetry(&tel);
    fan_log("main",
            "started: target=%d C (stock=%d C, initial=%d.%02d C) "
            "CPU=%d C SoC=%d C duty=%d%% (%d/1024)",
            active_c256 / 256, stock_c256 / 256,
            initial_c256 >= 0 ? initial_c256 / 256 : -1,
            initial_c256 >= 0 ? (initial_c256 % 256) * 100 / 256 : 0,
            tel.cpu_c, tel.soc_c, tel.duty_pct, tel.duty_q10);

    fan_notify("FanBlast active -- Fans set to MAX");

    int tick = 0;
    int last_logged_pct = tel.duty_pct;
    int reached_max = 0;

    while (!g_stop) {
        sleep_1s();
        if (g_stop)
            break;
        if (access(FANBLAST_STOP_PATH, F_OK) == 0) {
            fan_log("main", "stop file detected");
            break;
        }

        ++tick;
        fan_read_telemetry(&tel);

        int hit_max_now = (!reached_max && tel.duty_q10 >= DUTY_NEAR_MAX_Q10);
        if (hit_max_now)
            reached_max = 1;

        int pct_delta = (tel.duty_pct >= 0 && last_logged_pct >= 0)
                            ? abs(tel.duty_pct - last_logged_pct)
                            : 0;
        if (hit_max_now || pct_delta >= 5 || (tick % LOG_HEARTBEAT_TICKS == 0)) {
            fan_log("main",
                    "%sCPU=%d C SoC=%d C duty=%d%% (%d/1024) target=%d C stock=%d C",
                    hit_max_now ? "MAX REACHED: " : "",
                    tel.cpu_c, tel.soc_c, tel.duty_pct, tel.duty_q10,
                    active_c256 / 256, stock_c256 / 256);
            last_logged_pct = tel.duty_pct;
        }
    }

    if (fan_icc_set_target_c256(stock_c256) == 0) {
        fan_log("main", "stopped cleanly; restored stock target %d C",
                stock_c256 / 256);
        fan_notify("FanBlast stopped\nFan restored to Auto (%d C)",
                   stock_c256 / 256);
    } else {
        fan_log("main", "stopped; failed to restore stock target");
        fan_notify("FanBlast stopped\nCould not restore fan target");
    }

    (void)unlink(FANBLAST_STOP_PATH);
    close(lock_fd);
    return 0;
}
