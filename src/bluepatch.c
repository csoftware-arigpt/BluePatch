/* bluepatch.c - BluePatch: Bluetooth settings + absolute-volume fix
 *
 * A third-party Bluetooth settings app for the FiiO Snowsky Disc (stock
 * firmware 2.73).  It owns the foreground while spawning the stock
 * /usr/bin/mq_player as a child (so the stock Bluetooth stack comes up),
 * lists paired/discovered devices over D-Bus, and fixes the "absolute
 * volume" issue by clearing BlueALSA's PCM1 SoftVolume flag so player
 * volume is sent to the headphones over AVRCP (MediaTransport1.Volume).
 *
 * SPDX-License-Identifier: CC-BY-NC-SA-4.0
 */
#include "app.h"
#include "disc_hw.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <signal.h>
#include <unistd.h>
#include <fcntl.h>
#include <dirent.h>
#include <ctype.h>
#include <errno.h>

#define VIEW_MAIN   0
#define VIEW_DEVICE 1
#define VIEW_THEME  2

static volatile sig_atomic_t g_quit = 0;

static BtSnapshot g_snap;
static int g_fix_enabled = 1;
static int g_view = VIEW_MAIN;
static char g_sel_addr[24];
static ListState g_ls;
static ListState g_theme_ls;

static int g_vol = 100;
static int g_vol_known = 0;
static int g_vol_drag = 0;
static int g_vol_pending = 0;
static long long g_vol_last_send = 0;

static long long g_last_poll = 0;
static long long g_boot_ms = 0;
static long long g_scan_started = 0;
static long long g_confirm_forget_until = 0;

static void on_sig(int s) { (void)s; g_quit = 1; }

static int clamp_i(int v, int lo, int hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static int hit_circle(int cx, int cy, int r, int x, int y) {
    int dx = x - cx, dy = y - cy;
    return dx * dx + dy * dy <= r * r;
}

static BtDevice *find_dev(const char *addr) {
    if (!addr || !addr[0]) return NULL;
    for (int i = 0; i < g_snap.n; i++) {
        if (!strcasecmp(g_snap.dev[i].address, addr)) return &g_snap.dev[i];
    }
    return NULL;
}

static BtDevice *first_connected_pcm(void) {
    for (int i = 0; i < g_snap.n; i++) {
        BtDevice *d = &g_snap.dev[i];
        if (d->connected && d->has_pcm) return d;
    }
    return NULL;
}

static void load_settings(void) {
    size_t len = 0;
    char *d = read_file(SETTINGS_PATH, &len);
    if (!d) return;
    char *p = strstr(d, "fix=");
    if (p) g_fix_enabled = atoi(p + 4) ? 1 : 0;
    free(d);
}

static void save_settings(void) {
    mkdir_p(APP_ROOT);
    char b[32];
    int n = snprintf(b, sizeof b, "fix=%d\n", g_fix_enabled ? 1 : 0);
    write_file_atomic(SETTINGS_PATH, b, (size_t)n);
}

static void send_volume(int v, int force) {
    v = clamp_i(v, 0, 120);
    long long t = now_ms();
    if (!force && t - g_vol_last_send < 60) {
        g_vol_pending = 1;
        return;
    }
    g_vol_last_send = t;
    g_vol_pending = 0;
    player_set_volume(v);
}

static void set_vol_from_x(int x, int force) {
    int v = (x - 70) * 120 / 220;
    v = clamp_i(v, 0, 120);
    if (v != g_vol) {
        g_vol = v;
        g_vol_known = 1;
    }
    send_volume(g_vol, force);
}

/* ------------------------------------------------------------------ */
/* main view                                                          */
/* ------------------------------------------------------------------ */
static const char *fix_state_text(uint32_t *col) {
    if (!g_fix_enabled) {
        *col = pal.muted;
        return "Off \xC2\xB7 software volume only";
    }
    int conn = 0, pcm = 0, fixed = 0, pending = 0;
    for (int i = 0; i < g_snap.n; i++) {
        BtDevice *d = &g_snap.dev[i];
        if (!d->connected) continue;
        conn++;
        if (!d->has_pcm) continue;
        pcm++;
        if (d->soft_volume == 0) fixed++;
        else if (d->soft_volume == 1) pending++;
    }
    if (!conn) {
        *col = pal.text2;
        return "On \xC2\xB7 auto-applies to headphones";
    }
    if (!pcm) {
        *col = pal.accent;
        return "Connecting audio...";
    }
    if (pending) {
        *col = pal.accent;
        return "Applying fix to headphones...";
    }
    if (fixed) {
        *col = pal.success;
        return "Fixed \xC2\xB7 volume reaches headphones";
    }
    *col = pal.accent;
    return "Waiting for device...";
}

static void draw_fix_card(int x, int y, int w) {
    int h = 44;
    gfx_round(x, y, w, h, 14, pal.surface);
    gfx_round_outline(x, y, w, h, 14, g_fix_enabled ? pal.accent : pal.border, 1);
    gfx_text_clip(x + 12, y + 7, 176, "Absolute volume", 13, pal.text, 1, 0);
    uint32_t sc = pal.text2;
    const char *sub = fix_state_text(&sc);
    gfx_text_clip(x + 12, y + 25, w - 72, sub, 10, sc, 0, 0);
    int tx = x + w - 42, ty = y + 12;
    gfx_round(tx, ty, 36, 20, 10, g_fix_enabled ? pal.accent : pal.track);
    gfx_circle(g_fix_enabled ? tx + 26 : tx + 10, ty + 10, 7,
               g_fix_enabled ? pal.on_accent : pal.text2);
}

static void draw_main(void) {
    ui_begin();
    ui_header("BluePatch", 0);
    ui_header_right("BT", g_snap.connected_count > 0);
    draw_fix_card(56, 60, 248);

    static ListRow rows[BT_MAX_DEVICES];
    static char subs[BT_MAX_DEVICES][110];
    static char rights[BT_MAX_DEVICES][20];
    int n = g_snap.n;
    if (n > BT_MAX_DEVICES) n = BT_MAX_DEVICES;
    for (int i = 0; i < n; i++) {
        BtDevice *d = &g_snap.dev[i];
        rows[i].title = d->name[0] ? d->name : d->address;
        rows[i].sub = subs[i];
        rows[i].right = rights[i];
        rows[i].id = i;
        rows[i].color = d->connected ? pal.success : (d->paired ? pal.accent : pal.muted);
        rights[i][0] = 0;
        if (d->connected) {
            char extra[40] = "";
            if (d->has_pcm && d->codec[0]) snprintf(extra, sizeof extra, " \xC2\xB7 %s", d->codec);
            const char *fx = "";
            if (d->has_pcm) {
                if (d->soft_volume == 0) fx = " \xC2\xB7 Fix on";
                else if (d->soft_volume == 1) fx = g_fix_enabled ? " \xC2\xB7 Fixing" : " \xC2\xB7 Fix off";
            }
            snprintf(subs[i], sizeof subs[i], "Connected%s%s", extra, fx);
        } else if (d->paired) {
            snprintf(subs[i], sizeof subs[i], "Paired \xC2\xB7 %s", d->address);
        } else {
            if (d->has_rssi) snprintf(subs[i], sizeof subs[i], "Tap to pair \xC2\xB7 %d dBm", d->rssi);
            else snprintf(subs[i], sizeof subs[i], "Tap to pair");
        }
    }
    if (n > 0) {
        ui_list_draw(&g_ls, rows, n, 56, 108, 248, 170, 44, -1);
    } else if (g_snap.discovering) {
        gfx_text_clip(56, 168, 248, "Scanning...", 15, pal.text, 1, 1);
        gfx_text_clip(56, 192, 248, "Put headphones in pairing mode", 11, pal.text2, 0, 1);
    } else {
        gfx_text_clip(56, 164, 248, "No paired devices", 15, pal.text, 1, 1);
        gfx_text_clip(56, 188, 248, "Tap Scan to find headphones", 11, pal.text2, 0, 1);
    }

    int scanning = g_snap.discovering;
    int busy = bt_action_busy();
    ui_button(60, 288, 72, 24, scanning ? "Stop" : "Scan", scanning, !busy);
    ui_button(144, 288, 72, 24, "Theme", 0, 1);
    ui_button(228, 288, 72, 24, "Exit", 0, 1);
}

static void handle_main_touch(const TouchEv *ev) {
    if (ev->type == 0) {
        if (ui_hit(56, 60, 248, 44, ev->x, ev->y)) {
            g_fix_enabled = !g_fix_enabled;
            bp_log("fix toggled -> %d", g_fix_enabled);
            save_settings();
            int nst = bt_storage_apply_all(g_fix_enabled);
            bp_log("storage synced for %d device files", nst);
            ui_toast(g_fix_enabled ? "Absolute volume fix: on" : "Absolute volume fix: off");
            g_last_poll = 0; /* apply on next loop */
            return;
        }
        if (ui_hit(60, 288, 72, 24, ev->x, ev->y)) {
            if (!bt_action_busy()) {
                if (g_snap.discovering) {
                    bt_action_submit(BT_ACT_SCAN_STOP, g_snap.adapter_path, "");
                    ui_toast("Stopping scan...");
                } else {
                    bt_action_submit(BT_ACT_SCAN_START,
                                     g_snap.adapter_path[0] ? g_snap.adapter_path : "/org/bluez/hci0", "");
                    ui_toast("Scanning for devices...");
                }
                g_scan_started = now_ms();
            }
            return;
        }
        if (ui_hit(144, 288, 72, 24, ev->x, ev->y)) {
            g_theme_ls.scroll = 0;
            g_theme_ls.vel = 0;
            g_theme_ls.dragging = 0;
            g_view = VIEW_THEME;
            return;
        }
        if (ui_hit(228, 288, 72, 24, ev->x, ev->y)) {
            g_quit = 1;
            return;
        }
    }
    if (g_snap.n <= 0) return;
    if (g_snap.n > BT_MAX_DEVICES) return;
    int idx = ui_list_touch(&g_ls, ev, 56, 108, 248, 170, 44, g_snap.n);
    if (idx >= 0 && idx < g_snap.n) {
        BtDevice *d = &g_snap.dev[idx];
        if (d->paired) {
            copy_str(g_sel_addr, sizeof g_sel_addr, d->address);
            g_view = VIEW_DEVICE;
            g_confirm_forget_until = 0;
            if (g_snap.discovering && !bt_action_busy()) {
                bt_action_submit(BT_ACT_SCAN_STOP, g_snap.adapter_path, "");
                g_scan_started = now_ms();
            }
        } else {
            if (bt_action_busy()) {
                ui_toast("Bluetooth busy...");
                return;
            }
            bp_log("submit pair %s (%s)", d->name, d->address);
            bt_action_submit(BT_ACT_PAIR, d->path, d->name);
            char m[110];
            snprintf(m, sizeof m, "Pairing %.70s...", d->name[0] ? d->name : d->address);
            ui_toast(m);
            g_scan_started = now_ms();
        }
    }
}

/* ------------------------------------------------------------------ */
/* device detail view                                                 */
/* ------------------------------------------------------------------ */
static int detail_ctrl_y(const BtDevice *d) {
    int connected_pcm = d && d->connected && d->has_pcm;
    return connected_pcm ? 214 : 190;
}

static void draw_device(void) {
    ui_begin();
    ui_header("Device", 1);
    BtDevice *d = find_dev(g_sel_addr);
    if (!d) return;
    gfx_text_clip(56, 62, 248, d->name[0] ? d->name : d->address, 17, pal.text, 1, 1);
    char addrline[64];
    snprintf(addrline, sizeof addrline, "%s%s", d->address, d->paired ? "" : "");
    gfx_text_clip(56, 86, 248, addrline, 11, pal.text2, 0, 1);

    gfx_round(56, 104, 248, 54, 14, pal.surface);
    gfx_round_outline(56, 104, 248, 54, 14, d->connected ? pal.accent : pal.border, 1);
    char line1[96];
    if (d->connected) {
        if (d->has_pcm && d->codec[0] && d->sampling) {
            unsigned k10 = d->sampling / 100;
            snprintf(line1, sizeof line1, "Connected \xC2\xB7 %s \xC2\xB7 %u.%u kHz",
                     d->codec, k10 / 10, k10 % 10);
        } else if (d->has_pcm && d->codec[0]) {
            snprintf(line1, sizeof line1, "Connected \xC2\xB7 %s", d->codec);
        } else {
            snprintf(line1, sizeof line1, "Connected");
        }
    } else {
        snprintf(line1, sizeof line1, "Not connected");
    }
    gfx_text_clip(68, 113, 224, line1, 13, pal.text, 1, 0);
    const char *line2;
    uint32_t c2;
    if (d->connected && d->has_pcm) {
        if (!g_fix_enabled) {
            line2 = "Fix off \xC2\xB7 software volume only";
            c2 = pal.muted;
        } else if (d->soft_volume == 0) {
            line2 = "Absolute volume fixed";
            c2 = pal.success;
        } else if (d->soft_volume == 1) {
            line2 = "Applying absolute volume fix...";
            c2 = pal.accent;
        } else {
            line2 = "Absolute volume fix on";
            c2 = pal.text2;
        }
    } else if (d->connected) {
        line2 = "Setting up audio...";
        c2 = pal.accent;
    } else {
        line2 = g_fix_enabled ? "Fix applies on connect" : "Absolute volume fix off";
        c2 = pal.text2;
    }
    gfx_text_clip(68, 134, 224, line2, 11, c2, 0, 0);

    int connected_pcm = d->connected && d->has_pcm;
    if (connected_pcm) {
        gfx_text_clip(64, 166, 160, "Headphone volume", 11, pal.text2, 0, 0);
        char vb[16];
        snprintf(vb, sizeof vb, "%d", g_vol);
        gfx_text_clip(244, 165, 52, vb, 12, pal.text, 1, 2);
        gfx_round(70, 189, 220, 6, 3, pal.track);
        int knob_x = 70 + (g_vol * 220) / 120;
        if (knob_x > 70) gfx_round(70, 189, knob_x - 70, 6, 3, pal.accent);
        gfx_circle(knob_x, 192, 9, pal.accent);
        gfx_circle(knob_x, 192, 5, pal.on_accent);
    }

    int ctrl_y = detail_ctrl_y(d);
    int busy = bt_action_busy();
    const char *bl = busy ? "Working..." : (d->connected ? "Disconnect" : "Connect");
    ui_button(76, ctrl_y, 208, 30, bl, 1, !busy);

    int confirm = now_ms() < g_confirm_forget_until;
    gfx_round(116, ctrl_y + 42, 128, 26, 13, pal.surface);
    gfx_round_outline(116, ctrl_y + 42, 128, 26, 13,
                      confirm ? pal.danger : pal.border, 1);
    gfx_text_clip(122, ctrl_y + 50, 116, confirm ? "Tap again to forget" : "Forget device",
                  11, confirm ? pal.danger : pal.text2, 0, 1);
}

static void handle_device_touch(const TouchEv *ev) {
    BtDevice *d = find_dev(g_sel_addr);
    if (ev->type == 0 && hit_circle(84, 42, 19, ev->x, ev->y)) {
        g_view = VIEW_MAIN;
        return;
    }
    int connected_pcm = d && d->connected && d->has_pcm;
    int ctrl_y = detail_ctrl_y(d);

    if (connected_pcm) {
        if (ev->type == 0 && ui_hit(56, 172, 248, 40, ev->x, ev->y)) {
            g_vol_drag = 1;
            set_vol_from_x(ev->x, 1);
            return;
        }
        if (ev->type == 1 && g_vol_drag) {
            set_vol_from_x(ev->x, 0);
            return;
        }
        if (ev->type == 2 && g_vol_drag) {
            set_vol_from_x(ev->x, 1);
            g_vol_drag = 0;
            if (d) bt_db_volume_set(d->address, g_vol);
            return;
        }
    }
    if (ev->type != 0 || !d) return;
    if (ui_hit(76, ctrl_y, 208, 30, ev->x, ev->y)) {
        if (bt_action_busy()) return;
        if (d->connected) {
            bp_log("submit disconnect %s", d->address);
            bt_action_submit(BT_ACT_DISCONNECT, d->path, d->name);
            ui_toast("Disconnecting...");
        } else {
            bp_log("submit connect %s", d->address);
            bt_action_submit(BT_ACT_CONNECT, d->path, d->name);
            ui_toast("Connecting...");
        }
        return;
    }
    if (ui_hit(116, ctrl_y + 42, 128, 26, ev->x, ev->y)) {
        if (bt_action_busy()) return;
        long long now = now_ms();
        if (now < g_confirm_forget_until) {
            g_confirm_forget_until = 0;
            bp_log("submit forget %s", d->address);
            bt_action_submit(BT_ACT_FORGET, d->path, d->name);
            ui_toast("Forgetting...");
        } else {
            g_confirm_forget_until = now + 2500;
        }
    }
}

/* ------------------------------------------------------------------ */
/* theme view                                                         */
/* ------------------------------------------------------------------ */
static void draw_theme_list(void) {
    ui_begin();
    ui_header("Theme", 1);
    ListRow rows[32];
    int n = theme_count();
    if (n > 32) n = 32;
    for (int i = 0; i < n; i++) {
        rows[i].title = theme_name(i);
        rows[i].sub = NULL;
        rows[i].right = (i == g_theme) ? "active" : NULL;
        rows[i].id = i;
        rows[i].color = 0;
    }
    ui_list_draw(&g_theme_ls, rows, n, 56, 68, 248, 232, 44, g_theme);
}

static void handle_theme_touch(const TouchEv *ev) {
    if (ev->type == 0 && hit_circle(84, 42, 19, ev->x, ev->y)) {
        g_view = VIEW_MAIN;
        return;
    }
    int n = theme_count();
    if (n > 32) n = 32;
    int idx = ui_list_touch(&g_theme_ls, ev, 56, 68, 248, 232, 44, n);
    if (idx >= 0 && idx < n) {
        theme_save(idx);
        char msg[64];
        snprintf(msg, sizeof msg, "Theme: %s", theme_name(idx));
        ui_toast(msg);
        g_view = VIEW_MAIN;
    }
}

/* ------------------------------------------------------------------ */
/* boot view                                                          */
/* ------------------------------------------------------------------ */
static int boot_exit_rect_hit(const TouchEv *ev) {
    return ev->type == 0 && ui_hit(130, 262, 100, 28, ev->x, ev->y);
}

static void draw_boot(void) {
    ui_begin();
    gfx_text_clip(56, 86, 248, "BluePatch", 22, pal.text, 1, 1);
    gfx_text_clip(56, 118, 248, "Bluetooth settings", 12, pal.text2, 0, 1);
    long long el = now_ms() - g_boot_ms;
    ui_spinner("Starting Bluetooth...");
    if (el > 6000) {
        gfx_text_clip(56, 236, 248, "First start can take a few seconds", 10, pal.muted, 0, 1);
    }
    if (el > 3000) {
        ui_button(130, 262, 100, 28, "Exit", 0, 1);
    }
    gfx_flush();
}

static void draw(void) {
    if (!g_snap.ready) {
        draw_boot();
        return;
    }
    if (g_view == VIEW_THEME) draw_theme_list();
    else if (g_view == VIEW_DEVICE) draw_device();
    else draw_main();
    ui_toast_draw();
    gfx_flush();
}

/* ------------------------------------------------------------------ */
/* clean shutdown of stock Bluetooth daemons                          */
/* ------------------------------------------------------------------ */
static int proc_comm(pid_t pid, char *out, size_t n) {
    char path[64];
    snprintf(path, sizeof path, "/proc/%d/comm", (int)pid);
    int fd = open(path, O_RDONLY);
    if (fd < 0) return 0;
    ssize_t r = read(fd, out, n - 1);
    close(fd);
    if (r <= 0) return 0;
    out[r] = 0;
    char *nl = strchr(out, '\n');
    if (nl) *nl = 0;
    return 1;
}

static int kill_all_named(const char *name, int sig) {
    DIR *dir = opendir("/proc");
    if (!dir) return 0;
    int sent = 0;
    pid_t self = getpid();
    struct dirent *de;
    while ((de = readdir(dir)) != NULL) {
        if (!isdigit((unsigned char)de->d_name[0])) continue;
        pid_t pid = (pid_t)atoi(de->d_name);
        if (pid <= 1 || pid == self) continue;
        char comm[64];
        if (!proc_comm(pid, comm, sizeof comm)) continue;
        if (strcmp(comm, name) != 0) continue;
        if (kill(pid, sig) == 0) sent++;
    }
    closedir(dir);
    return sent;
}

static int name_alive(const char *name) {
    DIR *dir = opendir("/proc");
    if (!dir) return 0;
    int alive = 0;
    pid_t self = getpid();
    struct dirent *de;
    while ((de = readdir(dir)) != NULL) {
        if (!isdigit((unsigned char)de->d_name[0])) continue;
        pid_t pid = (pid_t)atoi(de->d_name);
        if (pid <= 1 || pid == self) continue;
        char comm[64];
        if (!proc_comm(pid, comm, sizeof comm)) continue;
        if (strcmp(comm, name) == 0) { alive = 1; break; }
    }
    closedir(dir);
    return alive;
}

static void wait_gone(const char *name, int ms) {
    long long end = now_ms() + ms;
    while (now_ms() < end) {
        if (!name_alive(name)) return;
        sleep_ms(60);
    }
}

static void stop_daemons_on_exit(void) {
    player_stop();
    /* BlueALSA saves its per-device state (including SoftVolume) on SIGTERM;
     * let it exit cleanly so the fix persists for the stock player. */
    kill_all_named("bluealsa", SIGTERM);
    wait_gone("bluealsa", 2500);
    kill_all_named("bluealsa", SIGKILL);

    static const char *const names[] = {
        "bt-agent", "fiio_bluetoothctl", "bluetoothd", "brcm_patchram_plus"
    };
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++)
        kill_all_named(names[i], SIGTERM);
    long long end = now_ms() + 1200;
    while (now_ms() < end) {
        int any = 0;
        for (size_t i = 0; i < sizeof names / sizeof names[0]; i++)
            if (name_alive(names[i])) any = 1;
        if (!any) break;
        sleep_ms(60);
    }
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++)
        kill_all_named(names[i], SIGKILL);
    /* leave Bluetooth enabled so the stock player keeps using the fixed path */
    bt_sysconfig_set_bt(1);
}

int bluepatch_main(void) {
    signal(SIGTERM, on_sig);
    signal(SIGINT, on_sig);
    signal(SIGHUP, on_sig);
    signal(SIGPIPE, SIG_IGN);

    bp_log_open();
    bp_log("bluepatch start pid=%d", (int)getpid());
    mkdir_p(APP_ROOT);
    theme_load();
    load_settings();
    int nst = bt_storage_apply_all(g_fix_enabled);
    bp_log("fix=%d storage synced for %d device files", g_fix_enabled, nst);
    if (gfx_init(NULL) != 0) {
        fprintf(stderr, "bluepatch: gfx_init failed\n");
        return 1;
    }
    input_init();
    bt_init();
    disc_hw_screen_set(37);
    bt_sysconfig_set_bt(1);
    player_start();
    g_boot_ms = now_ms();
    g_last_poll = 0;

    while (!g_quit) {
        TouchEv ev;
        while (input_poll_touch(&ev)) {
            if (!g_snap.ready) {
                if (boot_exit_rect_hit(&ev) && now_ms() - g_boot_ms > 3000) g_quit = 1;
            } else if (g_view == VIEW_THEME) {
                handle_theme_touch(&ev);
            } else if (g_view == VIEW_DEVICE) {
                handle_device_touch(&ev);
            } else {
                handle_main_touch(&ev);
            }
        }
        int key, val;
        while (input_poll_key(&key, &val)) {
            if (!val) continue;
            if (key == DISC_HW_KEY_POWER) g_quit = 1;
            else if (key == DISC_HW_KEY_VOLUME_UP) {
                g_vol = clamp_i(g_vol + 2, 0, 120);
                g_vol_known = 1;
                send_volume(g_vol, 1);
            } else if (key == DISC_HW_KEY_VOLUME_DOWN) {
                g_vol = clamp_i(g_vol - 2, 0, 120);
                g_vol_known = 1;
                send_volume(g_vol, 1);
            }
        }
        if (input_take_power_longpress()) g_quit = 1;
        player_poll();

        int ok = 0;
        char msg[160];
        if (bt_action_take(&ok, msg, sizeof msg)) {
            bp_log("action result ok=%d: %s", ok, msg);
            ui_toast(msg);
        }

        long long now = now_ms();
        if (now - g_last_poll >= 650) {
            static int was_ready = 0, was_conn = -1, was_disc = -1, was_fix = -1;
            g_last_poll = now;
            bt_poll(&g_snap, g_fix_enabled);
            if (g_snap.ready != was_ready || g_snap.connected_count != was_conn ||
                g_snap.discovering != was_disc || g_fix_enabled != was_fix) {
                bp_log("state ready=%d devices=%d connected=%d discovering=%d fix=%d",
                       g_snap.ready, g_snap.n, g_snap.connected_count,
                       g_snap.discovering, g_fix_enabled);
                for (int i = 0; i < g_snap.n; i++) {
                    BtDevice *d = &g_snap.dev[i];
                    if (!d->connected) continue;
                    bp_log("  connected %s (%s) pcm=%d soft=%d transport=%u pcm_vol=%u",
                           d->name, d->address, d->has_pcm, d->soft_volume,
                           d->transport_volume, d->pcm_volume);
                }
                was_ready = g_snap.ready;
                was_conn = g_snap.connected_count;
                was_disc = g_snap.discovering;
                was_fix = g_fix_enabled;
            }
        }

        if (g_snap.ready) {
            int pv = player_volume();
            if (pv >= 0) {
                if (!g_vol_drag) {
                    g_vol = clamp_i(pv, 0, 120);
                    g_vol_known = 1;
                }
            } else if (!g_vol_known) {
                BtDevice *cd = first_connected_pcm();
                if (cd) {
                    g_vol = clamp_i((int)(cd->pcm_volume & 0x7F), 0, 120);
                    g_vol_known = 1;
                }
            }

            if (g_snap.discovering) {
                if (!g_scan_started) g_scan_started = now;
                if (now - g_scan_started > 30000 && !bt_action_busy()) {
                    bt_action_submit(BT_ACT_SCAN_STOP, g_snap.adapter_path, "");
                    ui_toast("Scan finished");
                    g_scan_started = now;
                }
            } else {
                g_scan_started = 0;
            }

            if (g_vol_pending && !g_vol_drag && now - g_vol_last_send >= 60) {
                send_volume(g_vol, 0);
            }

            if (g_view == VIEW_DEVICE && !find_dev(g_sel_addr)) g_view = VIEW_MAIN;
            if (g_view == VIEW_THEME) ui_list_tick(&g_theme_ls, 68, 232, 44, theme_count());
            else if (g_view == VIEW_MAIN) ui_list_tick(&g_ls, 108, 170, 44, g_snap.n);
        }

        draw();
        sleep_ms(16);
    }

    bp_log("bluepatch quitting");
    save_settings();
    bt_shutdown();
    stop_daemons_on_exit();
    bp_log("daemons stopped");
    input_shutdown();
    gfx_shutdown();
    return 0;
}
