/* BluePatch - common declarations
 * SPDX-License-Identifier: CC-BY-NC-SA-4.0
 */
#ifndef APP_H
#define APP_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#define SCREEN_W 360
#define SCREEN_H 360

#define APP_ROOT     "/tmp/sdcard/BluePatch"
#define THEME_PATH   APP_ROOT "/theme.cfg"
#define SETTINGS_PATH APP_ROOT "/settings.cfg"

#define SYSCONFIG_DB "/usr/data/fiio/db/sysconfig.db"
#define BLUETOOTH_DB "/usr/data/bluetooth.db"

typedef struct {
    uint32_t bg, surface, raised, text, text2, muted, accent, on_accent,
             border, danger, success, track, selected, scrim;
} Palette;

extern Palette pal;
extern int g_theme;

/* ---- util.c ---- */
typedef struct { char *data; size_t len, cap; int max; } Buf;

void bp_log_open(void);
void bp_log(const char *fmt, ...);
long long now_ms(void);
long long now_unix_ms(void);
void sleep_ms(int ms);
void copy_str(char *dst, size_t n, const char *src);
int  ends_with_ci(const char *s, const char *suf);
void sanitize_fname(const char *in, char *out, size_t outn);
int  mkdir_p(const char *path);
int  file_exists(const char *path);
long file_size(const char *path);
char *read_file(const char *path, size_t *len);
int  write_file_atomic(const char *path, const void *data, size_t len);
void fmt_time_ms(int ms, char *out, size_t n);
uint32_t color_mix(uint32_t a, uint32_t b, int t);       /* t 0..256 */
uint32_t color_alpha(uint32_t fg, uint32_t bg, int a);   /* a 0..255 */
int  utf8_len(const char *s);
void utf8_trunc(char *s, size_t maxbytes);
int  parse_int(const char *s, int def);
void buf_init(Buf *b, int max);
void buf_free(Buf *b);
int  buf_append(Buf *b, const void *data, size_t len);

/* ---- gfx.c ---- */
int  gfx_init(const char *font_dir);
void gfx_shutdown(void);
void gfx_flush(void);
void gfx_flush_force(void);
void gfx_clear(uint32_t c);
void gfx_fill(int x, int y, int w, int h, uint32_t c);
void gfx_fill_a(int x, int y, int w, int h, uint32_t c, int alpha);
void gfx_round(int x, int y, int w, int h, int r, uint32_t c);
void gfx_round_a(int x, int y, int w, int h, int r, uint32_t c, int alpha);
void gfx_round_outline(int x, int y, int w, int h, int r, uint32_t c, int thick);
void gfx_circle(int cx, int cy, int r, uint32_t c);
void gfx_circle_a(int cx, int cy, int r, uint32_t c, int alpha);
void gfx_circle_outline(int cx, int cy, int r, uint32_t c, int thick);
void gfx_line(int x0, int y0, int x1, int y1, uint32_t c, int thick);
void gfx_text(int x, int y, const char *s, int size, uint32_t c);
void gfx_text_bold(int x, int y, const char *s, int size, uint32_t c);
int  gfx_text_w(const char *s, int size, int bold);
int  gfx_text_w_clip(const char *s, int size, int bold, int maxw);
void gfx_text_clip(int x, int y, int w, const char *s, int size, uint32_t c, int bold, int align);
void gfx_img_draw(const uint8_t *rgba, int iw, int ih, int x, int y, int w, int h, int radius);
void gfx_clip(int x, int y, int w, int h);
void gfx_clip_reset(void);

typedef struct { uint8_t *rgba; int w, h; } Img;
int  img_load_file(const char *path, Img *out);
int  img_load_mem(const unsigned char *data, int len, Img *out);
void img_free(Img *img);

/* ---- input.c ---- */
typedef struct { int type; int x, y; } TouchEv; /* 0 down, 1 move, 2 up */
int  input_init(void);
void input_shutdown(void);
int  input_poll_touch(TouchEv *ev);
void input_set_awake(int awake);
int  input_poll_key(int *key, int *value);
int  input_poll_key_raw(unsigned int *code, int *value);
int  input_take_power_longpress(void);

/* ---- theme.c ---- */
int  theme_count(void);
const char *theme_name(int i);
void theme_get(int i, Palette *out);
void theme_apply(int i);
void theme_load(void);
void theme_save(int i);

/* ---- player.c (child mq_player supervisor, mqueue IPC) ---- */
int  player_start(void);
void player_stop(void);
void player_poll(void);
int  player_send(const char *frame);
int  player_volume(void);
void player_set_volume(int v);

/* ---- ui.c ---- */
typedef struct {
    int scroll, vel, dragging, moved, start_scroll, last_y;
    long long press_ms, last_ms;
    int press_idx;
    int long_fired;
    int content_h;
} ListState;

typedef struct {
    const char *title;
    const char *sub;
    const char *right;
    int         id;
    uint32_t    color;   /* 0 = default, else accent dot colour */
} ListRow;

void ui_begin(void);
void ui_header(const char *title, int show_back);
void ui_header_right(const char *label, int active);
void ui_list_draw(ListState *ls, const ListRow *rows, int n, int x, int y, int w, int h, int rowh, int selected);
int  ui_list_touch(ListState *ls, const TouchEv *ev, int x, int y, int w, int h, int rowh, int n);
void ui_list_tick(ListState *ls, int y, int h, int rowh, int n);
void ui_button(int x, int y, int w, int h, const char *label, int filled, int enabled);
void ui_toast(const char *msg);
void ui_toast_draw(void);
int  ui_toast_active(void);
void ui_spinner(const char *msg);
void ui_progress(const char *title, const char *sub, int pct);
int  ui_hit(int x, int y, int w, int h, int tx, int ty);
void ui_scrim(void);

/* ---- bt.c (BlueZ / BlueALSA D-Bus backend) ---- */
#define BT_MAX_DEVICES 24

typedef struct {
    char path[128];
    char address[24];
    char name[96];
    int  paired;
    int  connected;
    int  trusted;
    int  has_rssi;
    int  rssi;
    char pcm_path[160];
    int  has_pcm;
    int  soft_volume;       /* -1 unknown, 0 = no software volume (fix active), 1 = software volume */
    unsigned pcm_volume;    /* packed uint16 */
    char codec[16];
    unsigned sampling;
    int  has_transport;
    unsigned transport_volume;
    char transport_state[16];
} BtDevice;

typedef struct {
    int ready;              /* org.bluez available */
    int bluealsa_ready;
    int powered;
    int discovering;
    char adapter_path[64];
    char adapter_alias[64];
    char adapter_address[24];
    BtDevice dev[BT_MAX_DEVICES];
    int n;
    int connected_count;
} BtSnapshot;

int  bt_init(void);
void bt_shutdown(void);
void bt_poll(BtSnapshot *snap, int fix_enabled);
int  bt_set_fix_for_device(const char *pcm_path, int enable); /* 1 -> SoftVolume=false */
int  bt_storage_set_fix(const char *address, int fix_enabled);
int  bt_storage_apply_all(int fix_enabled);
int  bt_sysconfig_set_bt(int on);
int  bt_db_volume_get(const char *addr, int *vol);
int  bt_db_volume_set(const char *addr, int vol);
int  bt_db_delete_device(const char *addr);

enum {
    BT_ACT_NONE = 0,
    BT_ACT_SCAN_START,
    BT_ACT_SCAN_STOP,
    BT_ACT_CONNECT,
    BT_ACT_DISCONNECT,
    BT_ACT_PAIR,
    BT_ACT_FORGET,
};
int  bt_action_submit(int kind, const char *path, const char *name);
int  bt_action_busy(void);
int  bt_action_take(int *ok, char *msg, size_t n);  /* returns 1 if a result was consumed */

/* ---- bluepatch.c ---- */
int bluepatch_main(void);

#endif
