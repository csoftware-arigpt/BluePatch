/* player.c - stock mq_player supervisor and mqueue IPC.
 *
 * BluePatch spawns the stock /usr/bin/mq_player as a child so it brings up
 * and owns the whole Bluetooth stack (brcm_patchram_plus, bluetoothd,
 * bluealsa, bt-agent) while BluePatch is the foreground app.  Volume
 * changes are sent to the stock player through its /player message queue.
 *
 * SPDX-License-Identifier: CC-BY-NC-SA-4.0
 */
#include "app.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <mqueue.h>
#include <sys/wait.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/types.h>

static pid_t g_pid = -1;
static mqd_t g_ui = (mqd_t)-1, g_pl = (mqd_t)-1;
static int g_ready = 0;
static int g_volume = -1;
static char g_rx[8224];

static int hexval(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int hex_n(const char *s, int n) {
    int v = 0;
    for (int i = 0; i < n; i++) {
        int h = hexval((unsigned char)s[i]);
        if (h < 0) return -1;
        v = (v << 4) | h;
    }
    return v;
}

static void handle_frame(char *buf, ssize_t n) {
    if (n < 4) return;
    buf[n] = 0;
    if (!strncmp(buf, "a607", 4)) {
        if (n >= 12 && hex_n(buf + 8, 4) == 8) g_ready = 1;
    } else if (!strncmp(buf, "a715", 4)) {
        if (n == 12 && !strncmp(buf, "a715000C", 8)) {
            int v = hex_n(buf + 8, 4);
            if (v >= 0) g_volume = v;
        }
    } else if (!strncmp(buf, "a714", 4)) {
        if (n >= 12) {
            int v = hex_n(buf + 10, 2);
            if (v >= 0) g_volume = v;
        }
    } else if (!strncmp(buf, "aa24", 4)) {
        const char *v = strstr(buf + 8, "\"volume\":");
        if (v) {
            int vol = parse_int(v + 9, -1);
            if (vol >= 0) g_volume = vol;
        }
    }
}

void player_poll(void) {
    if (g_ui == (mqd_t)-1) return;
    for (int i = 0; i < 64; i++) {
        ssize_t n = mq_receive(g_ui, g_rx, 8192, NULL);
        if (n < 0) break;
        handle_frame(g_rx, n);
    }
}

int player_send(const char *frame) {
    if (!frame || !*frame) return -1;
    if (g_pl == (mqd_t)-1) return -1;
    for (int tries = 0; tries < 5; tries++) {
        if (mq_send(g_pl, frame, strlen(frame), 0) == 0) return 0;
        if (errno != EAGAIN) return -1;
        sleep_ms(10);
    }
    return -1;
}

static int open_queues(void) {
    for (int i = 0; i < 120; i++) {
        if (g_ui == (mqd_t)-1) g_ui = mq_open("/ui", O_RDONLY | O_NONBLOCK);
        if (g_pl == (mqd_t)-1) g_pl = mq_open("/player", O_WRONLY | O_NONBLOCK);
        if (g_ui != (mqd_t)-1 && g_pl != (mqd_t)-1) return 0;
        sleep_ms(50);
    }
    return -1;
}

int player_start(void) {
    if (g_pid > 0) return 0;
    mkdir_p(APP_ROOT);
    /* drop stale messages from a previous player generation */
    mqd_t old = mq_open("/ui", O_RDONLY | O_NONBLOCK);
    if (old != (mqd_t)-1) {
        char junk[8192];
        while (mq_receive(old, junk, sizeof junk, NULL) >= 0) {}
        mq_close(old);
    }
    pid_t p = fork();
    if (p < 0) return -1;
    if (p == 0) {
        setsid();
        prctl(PR_SET_PDEATHSIG, SIGKILL);
        if (getppid() == 1) _exit(0);
        int fd = open("/tmp/bluepatch_player.log", O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd >= 0) { dup2(fd, 1); dup2(fd, 2); if (fd > 2) close(fd); }
        int nul = open("/dev/null", O_RDONLY);
        if (nul >= 0) { dup2(nul, 0); if (nul > 0) close(nul); }
        execl("/usr/bin/mq_player", "mq_player", (char *)NULL);
        _exit(127);
    }
    g_pid = p;
    bp_log("player child mq_player pid=%d", (int)p);
    if (open_queues() != 0) {
        fprintf(stderr, "player: could not open mqueues\n");
        return -1;
    }
    /* probe + local work mode + volume readback */
    player_send("02020008");
    player_send("0657000C0008");
    player_send("07140008");
    long long end = now_ms() + 1500;
    while (now_ms() < end && g_volume < 0) {
        player_poll();
        sleep_ms(20);
    }
    g_ready = 1;
    return 0;
}

void player_stop(void) {
    if (g_pid > 0) {
        kill(g_pid, SIGTERM);
        int st = 0;
        int done = 0;
        for (int i = 0; i < 40; i++) {
            pid_t w = waitpid(g_pid, &st, WNOHANG);
            if (w == g_pid) { done = 1; break; }
            sleep_ms(25);
        }
        if (!done) {
            kill(g_pid, SIGKILL);
            waitpid(g_pid, &st, 0);
        }
        g_pid = -1;
    }
    if (g_ui != (mqd_t)-1) { mq_close(g_ui); g_ui = (mqd_t)-1; }
    if (g_pl != (mqd_t)-1) { mq_close(g_pl); g_pl = (mqd_t)-1; }
    g_ready = 0;
}

int player_volume(void) { return g_volume; }

void player_set_volume(int v) {
    if (v < 0) v = 0;
    if (v > 120) v = 120;
    char f[24];
    snprintf(f, sizeof f, "0715000C%04X", (unsigned)v & 0xFFFF);
    player_send(f);
    g_volume = v;
}
