// FanBlast-guard.elf - watchdog embedded in FanBlast.elf.
// Payload Manager sends SIGKILL which we can't catch, so this sleeps on
// flock(fanblast.lock) and restores stock fan control as soon as main dies.

#include "fan_icc.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <unistd.h>

int main(void) {
    fan_set_proc_name("FanBlast-guard.elf");

    int gfd = open(FANBLAST_GUARD_LOCK_PATH, O_RDWR | O_CREAT, 0666);
    if (gfd < 0)
        return 0;
    if (flock(gfd, LOCK_EX | LOCK_NB) != 0) {
        close(gfd);
        return 0; // another guard is already running
    }

    int lfd = open(FANBLAST_LOCK_PATH, O_RDWR, 0);
    if (lfd < 0) {
        close(gfd);
        return 0;
    }

    while (flock(lfd, LOCK_EX) != 0) {
        if (errno != EINTR) {
            close(lfd);
            close(gfd);
            return 1;
        }
    }

    // main exited or got SIGKILLed
    char buf[64];
    memset(buf, 0, sizeof(buf));
    int ours_c256 = -1;
    int stock_c256 = -1;
    int prev_c256 = -1;
    int fields = 0;

    if (pread(lfd, buf, sizeof(buf) - 1, 0) > 0)
        fields = sscanf(buf, "%*d %d %d %d", &ours_c256, &stock_c256, &prev_c256);

    if (ours_c256 >= 0 || prev_c256 >= 0) {
        fan_lock_write_record(lfd, (int)getpid(), ours_c256, stock_c256, prev_c256);

        if (fields < 2 || !fan_stock_ok(stock_c256)) {
            int loaded = fan_stock_load();
            stock_c256 = fan_stock_ok(loaded) ? loaded : FAN_STOCK_DEFAULT_C256;
        }

        int r = fan_icc_restore_if_ours(ours_c256, prev_c256, stock_c256);
        if (r < 0) {
            // read-check failed transiently, just force write stock
            r = (fan_icc_set_target_c256(stock_c256) == 0) ? 1 : -1;
        }

        if (r > 0) {
            fan_log("guard", "FanBlast terminated; restored stock target %d C",
                    stock_c256 / 256);
            fan_notify("FanBlast stopped\nFan restored to Auto (%d C)",
                       stock_c256 / 256);
        } else if (r == 0) {
            fan_log("guard", "FanBlast terminated; fan already at stock/auto");
            fan_notify("FanBlast stopped\nFan restored to Auto");
        } else {
            fan_log("guard", "FanBlast terminated; failed to restore stock target");
            fan_notify("FanBlast stopped\nCould not restore fan target");
        }

        if (r >= 0)
            fan_lock_write_record(lfd, (int)getpid(), -1, stock_c256, -1);
    }

    // drop guard lock first so a fresh FanBlast launch doesn't see a stale guard
    close(gfd);
    close(lfd);
    return 0;
}
