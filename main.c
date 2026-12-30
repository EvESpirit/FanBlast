// FanBlast.elf - pins the PS5 fan to 100% until stopped/killed,
// then restores stock auto control (directly or via the embedded guard).

#define _GNU_SOURCE

#include "fan_icc.h"
#include "guard_blob.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define ELFLDR_PORT          9021
#define GUARD_CHECK_TICKS    5
#define LOG_HEARTBEAT_TICKS  15
#define BOOST_CHECK_TICKS    8
#define BOOST_REVERT_TICKS   4
#define DUTY_NEAR_MAX_Q10    1000 // ~97.7% PWM

_Static_assert(SIG_ATOMIC_MIN <= -1 && SIG_ATOMIC_MAX >= FAN_C256(100),
               "sig_atomic_t too narrow for FanBlast target state");

static volatile sig_atomic_t g_stop = 0;
static volatile sig_atomic_t g_our_c256 = -1;
static volatile sig_atomic_t g_prev_c256 = -1;
static volatile sig_atomic_t g_stock_c256 = FAN_STOCK_DEFAULT_C256;
_Alignas(16) static char g_altstack[64 * 1024];

static void on_stop_signal(int sig) {
    (void)sig;
    g_stop = 1;
}

static void on_fatal_signal(int sig) {
    int ours = (int)g_our_c256;
    int prev = (int)g_prev_c256;
    int stock = (int)g_stock_c256;
    if (ours >= 0 || prev >= 0)
        (void)fan_icc_restore_if_ours(ours, prev, stock);
    raise(sig);
}

static void install_signals(void) {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_stop_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    stack_t ss;
    memset(&ss, 0, sizeof(ss));
    ss.ss_sp = g_altstack;
    ss.ss_size = sizeof(g_altstack);
    (void)sigaltstack(&ss, NULL);

    static const int fatal_sigs[] = {
        SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT, SIGSYS
    };
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_fatal_signal;
    sa.sa_flags = (int)(SA_ONSTACK | SA_RESETHAND);
    sigemptyset(&sa.sa_mask);
    for (size_t i = 0; i < sizeof(fatal_sigs) / sizeof(fatal_sigs[0]); ++i)
        sigaction(fatal_sigs[i], &sa, NULL);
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
    // brief retry in case the previous guard is still restoring
    for (int i = 0; i < 20; ++i) {
        if (flock(fd, LOCK_EX | LOCK_NB) == 0)
            return fd;
        usleep(100000);
    }
    close(fd);
    return -1;
}

static int guard_is_running(void) {
    int fd = open(FANBLAST_GUARD_LOCK_PATH, O_RDWR | O_CREAT, 0666);
    if (fd < 0)
        return -1;
    int busy = (flock(fd, LOCK_EX | LOCK_NB) != 0);
    close(fd);
    return busy;
}

static int send_guard_to_elfldr(void) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;

    struct timeval tv = {2, 0};
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(ELFLDR_PORT);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }

    size_t off = 0;
    while (off < fanblast_guard_elf_len) {
        ssize_t n = send(fd, fanblast_guard_elf + off,
                         fanblast_guard_elf_len - off, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        off += (size_t)n;
    }
    close(fd);
    return (off == fanblast_guard_elf_len) ? 0 : -1;
}

static void ensure_guard(void) {
    static int warned = 0;
    if (guard_is_running() != 0)
        return;
    if (send_guard_to_elfldr() == 0) {
        warned = 0;
        fan_log("main", "guard spawned via 127.0.0.1:%d", ELFLDR_PORT);
    } else if (!warned) {
        warned = 1;
        fan_log("main", "guard unavailable (elfldr 127.0.0.1:%d unreachable)",
                ELFLDR_PORT);
    }
}

// write to lock file before the ioctl so even a mid-ioctl SIGKILL can restore
static int apply_target(int lock_fd, int target_c256) {
    int prev = (int)g_our_c256;
    if (prev != target_c256)
        g_prev_c256 = prev;
    g_our_c256 = target_c256;
    fan_lock_write_record(lock_fd, (int)getpid(), (int)g_our_c256,
                          (int)g_stock_c256, (int)g_prev_c256);

    if (fan_icc_set_target_c256(target_c256) == 0)
        return 0;

    // revert in-memory target on failure, keep attempted value in prev just in case
    g_prev_c256 = target_c256;
    g_our_c256 = prev;
    fan_lock_write_record(lock_fd, (int)getpid(), (int)g_our_c256,
                          (int)g_stock_c256, (int)g_prev_c256);
    return -1;
}

static int pick_initial_max_target(int lock_fd) {
    // 20C hits 100% PWM on normal temps; higher fallbacks if a fw enforces a floor
    static const int candidates_c[] = {20, 25, 30, 35};
    for (size_t i = 0; i < sizeof(candidates_c) / sizeof(candidates_c[0]); ++i) {
        int c256 = FAN_C256(candidates_c[i]);
        if (apply_target(lock_fd, c256) == 0)
            return c256;
    }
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

    int initial_c256 = fan_icc_get_target_c256();
    if (fan_stock_ok(initial_c256)) {
        g_stock_c256 = initial_c256;
        fan_stock_save(initial_c256);
    } else {
        int saved = fan_stock_load();
        g_stock_c256 = fan_stock_ok(saved) ? saved : FAN_STOCK_DEFAULT_C256;
    }

    fan_lock_write_record(lock_fd, (int)getpid(), -1, (int)g_stock_c256, -1);

    int active_c256 = pick_initial_max_target(lock_fd);
    if (active_c256 < 0) {
        fan_log("main", "failed to write /dev/icc_fan (initial=%d errno=%d)",
                initial_c256, errno);
        fan_notify("FanBlast error\nCould not access /dev/icc_fan");
        fan_lock_write_record(lock_fd, (int)getpid(), -1, (int)g_stock_c256, -1);
        close(lock_fd);
        return 1;
    }

    ensure_guard();

    fan_telemetry_t tel;
    fan_read_telemetry(&tel);
    fan_log("main",
            "started: target=%d C (stock=%d C, initial=%d.%02d C) "
            "CPU=%d C SoC=%d C duty=%d%% (%d/1024)",
            active_c256 / 256, (int)g_stock_c256 / 256,
            initial_c256 >= 0 ? initial_c256 / 256 : -1,
            initial_c256 >= 0 ? (initial_c256 % 256) * 100 / 256 : 0,
            tel.cpu_c, tel.soc_c, tel.duty_pct, tel.duty_q10);

    fan_notify("FanBlast active -- Fans set to MAX\nKill FanBlast.elf to restore Auto");

    int tick = 0;
    int last_logged_pct = tel.duty_pct;
    int reached_max = 0;
    int low_duty_ticks = 0;
    int stepped_down = 0;
    int step_check_ticks = 0;
    int duty_before_step = -1;
    int floor_locked = 0;

    while (!g_stop) {
        sleep_1s();
        if (g_stop)
            break;
        if (access(FANBLAST_STOP_PATH, F_OK) == 0) {
            fan_log("main", "stop file detected");
            break;
        }

        ++tick;
        if (tick % GUARD_CHECK_TICKS == 0)
            ensure_guard();

        // ShellCore resets ch0 when switching home <-> game fan curves
        int cur = fan_icc_get_target_c256();
        if (cur >= 0 && cur != active_c256) {
            if (fan_stock_ok(cur)) {
                g_stock_c256 = cur;
                fan_stock_save(cur);
                fan_log("main",
                        "firmware reset target to %d C (updated stock); re-applying %d C",
                        cur / 256, active_c256 / 256);
            } else {
                fan_log("main",
                        "target drifted to %d.%02d C; re-applying %d C",
                        cur / 256, (cur % 256) * 100 / 256, active_c256 / 256);
            }
            if (apply_target(lock_fd, active_c256) != 0) {
                fan_log("main", "re-apply target %d C failed (errno=%d)",
                        active_c256 / 256, errno);
            }
        }

        fan_read_telemetry(&tel);

        // cold boot: if duty sits below ~98% after 8s, step 20 -> 15 -> 10C (revert if it drops)
        if (stepped_down && tel.duty_q10 >= 0) {
            ++step_check_ticks;
            if (step_check_ticks >= BOOST_REVERT_TICKS) {
                if (duty_before_step >= 0 && tel.duty_q10 + 50 < duty_before_step) {
                    fan_log("main",
                            "duty dropped (%d -> %d Q10) at %d C; reverting to 20 C",
                            duty_before_step, tel.duty_q10, active_c256 / 256);
                    active_c256 = FAN_C256(20);
                    (void)apply_target(lock_fd, active_c256);
                    floor_locked = 1;
                }
                stepped_down = 0;
                step_check_ticks = 0;
            }
        } else if (!floor_locked && tel.duty_q10 >= 0 &&
                   tel.duty_q10 < DUTY_NEAR_MAX_Q10 &&
                   active_c256 > FAN_C256(10)) {
            ++low_duty_ticks;
            if (low_duty_ticks >= BOOST_CHECK_TICKS) {
                int next_c256 = active_c256 - FAN_C256(5);
                if (next_c256 < FAN_C256(10))
                    next_c256 = FAN_C256(10);
                duty_before_step = tel.duty_q10;
                if (apply_target(lock_fd, next_c256) == 0) {
                    fan_log("main",
                            "duty %d%% (%d/1024) below max; stepped target %d C -> %d C",
                            tel.duty_pct, tel.duty_q10,
                            active_c256 / 256, next_c256 / 256);
                    active_c256 = next_c256;
                    stepped_down = 1;
                    step_check_ticks = 0;
                } else {
                    floor_locked = 1;
                }
                low_duty_ticks = 0;
            }
        } else {
            low_duty_ticks = 0;
        }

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
                    active_c256 / 256, (int)g_stock_c256 / 256);
            last_logged_pct = tel.duty_pct;
        }
    }

    // clean exit: restore stock before clearing lock record
    int stock_c256 = (int)g_stock_c256;
    int restored = fan_icc_restore_if_ours((int)g_our_c256, (int)g_prev_c256,
                                           stock_c256);
    if (restored < 0)
        restored = (fan_icc_set_target_c256(stock_c256) == 0) ? 1 : -1;

    g_our_c256 = -1;
    g_prev_c256 = -1;
    fan_lock_write_record(lock_fd, (int)getpid(), -1, stock_c256, -1);
    (void)unlink(FANBLAST_STOP_PATH);

    if (restored > 0) {
        fan_log("main", "stopped cleanly; restored stock target %d C",
                stock_c256 / 256);
        fan_notify("FanBlast stopped\nFan restored to Auto (%d C)",
                   stock_c256 / 256);
    } else if (restored == 0) {
        fan_log("main", "stopped cleanly; fan already on stock/auto");
        fan_notify("FanBlast stopped\nFan restored to Auto");
    } else {
        fan_log("main", "stopped; failed to restore stock target");
        fan_notify("FanBlast stopped\nCould not restore fan target");
    }

    close(lock_fd);
    return 0;
}
