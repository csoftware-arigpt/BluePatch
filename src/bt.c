/* bt.c - BlueZ / BlueALSA D-Bus backend for BluePatch.
 *
 * Talks to the stock BlueZ 5.54 (`org.bluez`) and BlueALSA (`org.bluealsa`)
 * services over the system bus.  The absolute-volume fix flips the BlueALSA
 * PCM1 `SoftVolume` property to false so PCM volume changes are forwarded
 * over AVRCP (org.bluez.MediaTransport1.Volume) to the headphones.
 *
 * SPDX-License-Identifier: CC-BY-NC-SA-4.0
 */
#include "app.h"
#include "sqlite_min.h"
#include <dbus/dbus.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <time.h>
#include <pthread.h>
#include <dirent.h>
#include <sys/stat.h>
#include <errno.h>
#include <ctype.h>

static DBusConnection *g_conn = NULL;
static long long g_conn_try_ms = 0;
static int g_fail_count = 0;
static long long g_last_fix_ms = 0;
static long long g_last_power_ms = 0;
static int g_last_power_state = -1;

static long long mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static DBusConnection *conn_open(void) {
    DBusError err;
    dbus_error_init(&err);
    DBusConnection *c = dbus_bus_get_private(DBUS_BUS_SYSTEM, &err);
    if (!c) {
        if (err.message) {
            dbus_error_free(&err);
            dbus_error_init(&err);
        }
        setenv("DBUS_SYSTEM_BUS_ADDRESS", "unix:path=/run/dbus/system_bus_socket", 1);
        c = dbus_bus_get_private(DBUS_BUS_SYSTEM, &err);
    }
    dbus_error_free(&err);
    if (c) dbus_connection_set_exit_on_disconnect(c, FALSE);
    return c;
}

static void conn_close(DBusConnection *c) {
    if (!c) return;
    dbus_connection_close(c);
    dbus_connection_unref(c);
}

static DBusMessage *call_block(DBusConnection *c, DBusMessage *m, int timeout_ms) {
    if (!c || !m) {
        if (m) dbus_message_unref(m);
        return NULL;
    }
    DBusError err;
    dbus_error_init(&err);
    DBusMessage *r = dbus_connection_send_with_reply_and_block(c, m, timeout_ms, &err);
    dbus_message_unref(m);
    dbus_error_free(&err);
    return r;
}

static DBusMessage *call_block_err(DBusConnection *c, DBusMessage *m, int timeout_ms,
                                   char *errmsg, size_t errn) {
    if (!c || !m) {
        if (m) dbus_message_unref(m);
        if (errmsg && errn) copy_str(errmsg, errn, "D-Bus not connected");
        return NULL;
    }
    DBusError err;
    dbus_error_init(&err);
    DBusMessage *r = dbus_connection_send_with_reply_and_block(c, m, timeout_ms, &err);
    dbus_message_unref(m);
    if (!r) {
        if (errmsg && errn) {
            if (err.message && err.message[0]) copy_str(errmsg, errn, err.message);
            else if (err.name && err.name[0]) copy_str(errmsg, errn, err.name);
            else copy_str(errmsg, errn, "D-Bus error");
        }
        dbus_error_free(&err);
        return NULL;
    }
    dbus_error_free(&err);
    return r;
}

/* ------------------------------------------------------------------ */
/* property dict helpers                                              */
/* ------------------------------------------------------------------ */
static int dict_lookup(DBusMessageIter *props, const char *key,
                       int wanted_type, void *out) {
    /* props is the sub-iterator returned by dbus_message_iter_recurse() on
     * the a{sv} variant value, so it already points at the first dict entry. */
    DBusMessageIter de = *props;
    while (dbus_message_iter_get_arg_type(&de) == DBUS_TYPE_DICT_ENTRY) {
        DBusMessageIter kv, v;
        dbus_message_iter_recurse(&de, &kv);
        const char *k = NULL;
        dbus_message_iter_get_basic(&kv, &k);
        dbus_message_iter_next(&kv);
        dbus_message_iter_recurse(&kv, &v);
        if (k && !strcmp(k, key)) {
            int t = dbus_message_iter_get_arg_type(&v);
            if (t == wanted_type ||
                (wanted_type == DBUS_TYPE_STRING &&
                 (t == DBUS_TYPE_OBJECT_PATH || t == DBUS_TYPE_STRING))) {
                dbus_message_iter_get_basic(&v, out);
                return 1;
            }
            return 0;
        }
        dbus_message_iter_next(&de);
    }
    return 0;
}

static int dict_str(DBusMessageIter *props, const char *key, char *out, size_t n) {
    const char *s = NULL;
    if (!dict_lookup(props, key, DBUS_TYPE_STRING, &s) || !s) return 0;
    copy_str(out, n, s);
    return 1;
}

static int dict_bool(DBusMessageIter *props, const char *key, int *out) {
    dbus_bool_t b = FALSE;
    if (!dict_lookup(props, key, DBUS_TYPE_BOOLEAN, &b)) return 0;
    *out = b ? 1 : 0;
    return 1;
}

static int dict_u16(DBusMessageIter *props, const char *key, unsigned *out) {
    dbus_uint16_t v = 0;
    if (!dict_lookup(props, key, DBUS_TYPE_UINT16, &v)) return 0;
    *out = v;
    return 1;
}

static int dict_u32(DBusMessageIter *props, const char *key, unsigned *out) {
    dbus_uint32_t v = 0;
    if (!dict_lookup(props, key, DBUS_TYPE_UINT32, &v)) return 0;
    *out = v;
    return 1;
}

static int dict_i16(DBusMessageIter *props, const char *key, int *out) {
    dbus_int16_t v = 0;
    if (!dict_lookup(props, key, DBUS_TYPE_INT16, &v)) return 0;
    *out = v;
    return 1;
}

/* ------------------------------------------------------------------ */
/* managed objects parsing                                            */
/* ------------------------------------------------------------------ */
typedef struct {
    char path[160];
    char dev_path[160];
    int  has_vol;
    unsigned vol;
    char state[16];
} RawTransport;

typedef struct {
    char path[160];
    char dev_path[160];
    int  soft;
    int  has_soft;
    unsigned vol;
    char codec[16];
    unsigned sampling;
} RawPcm;

typedef struct {
    int bluez_ok;
    int bluealsa_ok;
    int powered;
    int discovering;
    char adapter_path[64];
    char adapter_alias[64];
    char adapter_address[24];
    BtDevice dev[BT_MAX_DEVICES];
    int ndev;
    RawTransport tr[BT_MAX_DEVICES];
    int ntr;
    RawPcm pcm[BT_MAX_DEVICES];
    int npcm;
} ParseCtx;

static ParseCtx g_pc;

static void parse_bluez_msg(DBusMessage *r, ParseCtx *ctx) {
    DBusMessageIter it;
    if (!dbus_message_iter_init(r, &it) || dbus_message_iter_get_arg_type(&it) != DBUS_TYPE_ARRAY) return;
    DBusMessageIter ar;
    dbus_message_iter_recurse(&it, &ar);
    while (dbus_message_iter_get_arg_type(&ar) == DBUS_TYPE_DICT_ENTRY) {
        DBusMessageIter oe, ifs;
        dbus_message_iter_recurse(&ar, &oe);
        const char *path = NULL;
        dbus_message_iter_get_basic(&oe, &path);
        if (!path) path = "";
        dbus_message_iter_next(&oe);
        dbus_message_iter_recurse(&oe, &ifs);
        while (dbus_message_iter_get_arg_type(&ifs) == DBUS_TYPE_DICT_ENTRY) {
            DBusMessageIter ie, props;
            dbus_message_iter_recurse(&ifs, &ie);
            const char *iface = NULL;
            dbus_message_iter_get_basic(&ie, &iface);
            dbus_message_iter_next(&ie);
            dbus_message_iter_recurse(&ie, &props);
            if (iface && !strcmp(iface, "org.bluez.Adapter1")) {
                ctx->bluez_ok = 1;
                copy_str(ctx->adapter_path, sizeof ctx->adapter_path, path);
                dict_str(&props, "Alias", ctx->adapter_alias, sizeof ctx->adapter_alias);
                dict_str(&props, "Address", ctx->adapter_address, sizeof ctx->adapter_address);
                dict_bool(&props, "Powered", &ctx->powered);
                dict_bool(&props, "Discovering", &ctx->discovering);
            } else if (iface && !strcmp(iface, "org.bluez.Device1")) {
                if (ctx->ndev < BT_MAX_DEVICES) {
                    BtDevice *d = &ctx->dev[ctx->ndev++];
                    memset(d, 0, sizeof *d);
                    copy_str(d->path, sizeof d->path, path);
                    d->soft_volume = -1;
                    dict_str(&props, "Address", d->address, sizeof d->address);
                    dict_str(&props, "Name", d->name, sizeof d->name);
                    if (!d->name[0]) dict_str(&props, "Alias", d->name, sizeof d->name);
                    if (!d->name[0]) copy_str(d->name, sizeof d->name, d->address);
                    dict_bool(&props, "Paired", &d->paired);
                    dict_bool(&props, "Connected", &d->connected);
                    dict_bool(&props, "Trusted", &d->trusted);
                    int rssi = 0;
                    if (dict_i16(&props, "RSSI", &rssi)) {
                        d->has_rssi = 1;
                        d->rssi = rssi;
                    }
                }
            } else if (iface && !strcmp(iface, "org.bluez.MediaTransport1")) {
                if (ctx->ntr < BT_MAX_DEVICES) {
                    RawTransport *t = &ctx->tr[ctx->ntr++];
                    memset(t, 0, sizeof *t);
                    copy_str(t->path, sizeof t->path, path);
                    dict_str(&props, "Device", t->dev_path, sizeof t->dev_path);
                    dict_str(&props, "State", t->state, sizeof t->state);
                    t->has_vol = dict_u16(&props, "Volume", &t->vol);
                }
            }
            dbus_message_iter_next(&ifs);
        }
        dbus_message_iter_next(&ar);
    }
}

static void parse_bluealsa_msg(DBusMessage *r, ParseCtx *ctx) {
    DBusMessageIter it;
    if (!dbus_message_iter_init(r, &it) || dbus_message_iter_get_arg_type(&it) != DBUS_TYPE_ARRAY) return;
    DBusMessageIter ar;
    dbus_message_iter_recurse(&it, &ar);
    while (dbus_message_iter_get_arg_type(&ar) == DBUS_TYPE_DICT_ENTRY) {
        DBusMessageIter oe, ifs;
        dbus_message_iter_recurse(&ar, &oe);
        const char *path = NULL;
        dbus_message_iter_get_basic(&oe, &path);
        if (!path) path = "";
        dbus_message_iter_next(&oe);
        dbus_message_iter_recurse(&oe, &ifs);
        while (dbus_message_iter_get_arg_type(&ifs) == DBUS_TYPE_DICT_ENTRY) {
            DBusMessageIter ie, props;
            dbus_message_iter_recurse(&ifs, &ie);
            const char *iface = NULL;
            dbus_message_iter_get_basic(&ie, &iface);
            dbus_message_iter_next(&ie);
            dbus_message_iter_recurse(&ie, &props);
            if (iface && !strcmp(iface, "org.bluealsa.PCM1")) {
                size_t pl = strlen(path);
                const char *suf = "/a2dpsrc/sink";
                size_t sl = strlen(suf);
                if (pl >= sl && !strcmp(path + pl - sl, suf) && ctx->npcm < BT_MAX_DEVICES) {
                    RawPcm *p = &ctx->pcm[ctx->npcm++];
                    memset(p, 0, sizeof *p);
                    copy_str(p->path, sizeof p->path, path);
                    dict_str(&props, "Device", p->dev_path, sizeof p->dev_path);
                    int sv = 0;
                    if (dict_bool(&props, "SoftVolume", &sv)) {
                        p->has_soft = 1;
                        p->soft = sv;
                    }
                    dict_u16(&props, "Volume", &p->vol);
                    dict_str(&props, "Codec", p->codec, sizeof p->codec);
                    dict_u32(&props, "Sampling", &p->sampling);
                }
            }
            dbus_message_iter_next(&ifs);
        }
        dbus_message_iter_next(&ar);
    }
}

static void attach_children(ParseCtx *ctx) {
    for (int i = 0; i < ctx->ndev; i++) {
        BtDevice *d = &ctx->dev[i];
        int best = -1;
        for (int j = 0; j < ctx->ntr; j++) {
            if (strcmp(ctx->tr[j].dev_path, d->path) != 0) continue;
            if (best < 0) best = j;
            else if (!strcmp(ctx->tr[j].state, "active")) best = j;
        }
        if (best >= 0) {
            RawTransport *t = &ctx->tr[best];
            d->has_transport = 1;
            d->transport_volume = t->vol;
            copy_str(d->transport_state, sizeof d->transport_state, t->state);
        }
        for (int j = 0; j < ctx->npcm; j++) {
            RawPcm *p = &ctx->pcm[j];
            if (strcmp(p->dev_path, d->path) != 0) continue;
            d->has_pcm = 1;
            copy_str(d->pcm_path, sizeof d->pcm_path, p->path);
            d->soft_volume = p->has_soft ? p->soft : -1;
            d->pcm_volume = p->vol;
            copy_str(d->codec, sizeof d->codec, p->codec);
            d->sampling = p->sampling;
        }
    }
}

static int dev_keep(const BtDevice *d) {
    if (d->paired || d->connected || d->has_pcm) return 1;
    if (d->has_rssi && d->name[0]) return 1;
    if (d->name[0] && d->address[0] && strcmp(d->name, d->address) != 0) return 1;
    return 0;
}

static int dev_better(const BtDevice *a, const BtDevice *b) {
    int ra = a->connected ? 0 : (a->paired ? 1 : 2);
    int rb = b->connected ? 0 : (b->paired ? 1 : 2);
    if (ra != rb) return ra < rb;
    if (ra == 2) {
        int sa = a->has_rssi ? a->rssi : -999;
        int sb = b->has_rssi ? b->rssi : -999;
        if (sa != sb) return sa > sb;
    }
    return strcasecmp(a->name, b->name) < 0;
}

static void sort_filter(ParseCtx *ctx, BtSnapshot *out) {
    BtDevice tmp[BT_MAX_DEVICES];
    int n = 0;
    for (int i = 0; i < ctx->ndev; i++) {
        if (!dev_keep(&ctx->dev[i])) continue;
        tmp[n++] = ctx->dev[i];
    }
    for (int i = 0; i < n; i++) {
        for (int j = i + 1; j < n; j++) {
            if (dev_better(&tmp[j], &tmp[i])) {
                BtDevice t = tmp[i];
                tmp[i] = tmp[j];
                tmp[j] = t;
            }
        }
    }
    int cc = 0;
    for (int i = 0; i < n; i++) {
        if (tmp[i].connected) cc++;
        out->dev[i] = tmp[i];
    }
    for (int i = n; i < BT_MAX_DEVICES; i++) memset(&out->dev[i], 0, sizeof out->dev[i]);
    out->n = n;
    out->connected_count = cc;
    copy_str(out->adapter_path, sizeof out->adapter_path, ctx->adapter_path);
    copy_str(out->adapter_alias, sizeof out->adapter_alias, ctx->adapter_alias);
    copy_str(out->adapter_address, sizeof out->adapter_address, ctx->adapter_address);
    out->powered = ctx->powered;
    out->discovering = ctx->discovering;
    out->ready = 1;
    out->bluealsa_ready = ctx->bluealsa_ok;
}

/* ------------------------------------------------------------------ */
/* property Set helpers                                               */
/* ------------------------------------------------------------------ */
static int set_prop_bool_conn(DBusConnection *c, const char *dest, const char *path,
                              const char *iface, const char *prop, int val) {
    if (!c) return -1;
    DBusMessage *m = dbus_message_new_method_call(dest, path,
            "org.freedesktop.DBus.Properties", "Set");
    if (!m) return -1;
    DBusMessageIter it, var;
    dbus_message_iter_init_append(m, &it);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &iface);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &prop);
    dbus_message_iter_open_container(&it, DBUS_TYPE_VARIANT, "b", &var);
    dbus_bool_t b = val ? TRUE : FALSE;
    dbus_message_iter_append_basic(&var, DBUS_TYPE_BOOLEAN, &b);
    dbus_message_iter_close_container(&it, &var);
    DBusMessage *r = call_block(c, m, 1500);
    if (!r) return -1;
    dbus_message_unref(r);
    return 0;
}

static int set_prop_u16_conn(DBusConnection *c, const char *dest, const char *path,
                             const char *iface, const char *prop, unsigned val) {
    if (!c) return -1;
    DBusMessage *m = dbus_message_new_method_call(dest, path,
            "org.freedesktop.DBus.Properties", "Set");
    if (!m) return -1;
    DBusMessageIter it, var;
    dbus_message_iter_init_append(m, &it);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &iface);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &prop);
    dbus_message_iter_open_container(&it, DBUS_TYPE_VARIANT, "q", &var);
    dbus_uint16_t v = (dbus_uint16_t)val;
    dbus_message_iter_append_basic(&var, DBUS_TYPE_UINT16, &v);
    dbus_message_iter_close_container(&it, &var);
    DBusMessage *r = call_block(c, m, 1500);
    if (!r) return -1;
    dbus_message_unref(r);
    return 0;
}

static int set_soft_volume_conn(DBusConnection *c, const char *pcm_path, int soft_volume) {
    return set_prop_bool_conn(c, "org.bluealsa", pcm_path, "org.bluealsa.PCM1",
                              "SoftVolume", soft_volume);
}

int bt_set_fix_for_device(const char *pcm_path, int enable) {
    if (!g_conn || !pcm_path || !pcm_path[0]) return -1;
    return set_soft_volume_conn(g_conn, pcm_path, enable ? 0 : 1);
}

/* ------------------------------------------------------------------ */
/* BlueALSA state files                                               */
/*                                                                    */
/* FiiO's bluealsa persists per-device PCM state (including           */
/* SoftVolume) under /usr/data/fiio/bluealsa/lib/bluealsa/<MAC> and   */
/* reads it back whenever a PCM is created for that device.  Updating */
/* the file as soon as the fix is applied (and when it is disabled)   */
/* makes the patch permanent across app exit, stock-player restarts,  */
/* reconnects and reboots, until it is turned off in BluePatch.       */
/* ------------------------------------------------------------------ */
#define BLUEALSA_STORAGE_DIR "/usr/data/fiio/bluealsa/lib/bluealsa"

static void addr_dev_name(const char *addr, char *out, size_t n) {
    size_t j = 0;
    for (size_t i = 0; addr && addr[i] && j + 1 < n; i++)
        out[j++] = (addr[i] == ':') ? '_' : (char)toupper((unsigned char)addr[i]);
    out[j] = 0;
}

static int storage_append(char **out, size_t *len, size_t *cap, const char *s, size_t n) {
    if (*len + n + 1 > *cap) {
        size_t nc = *cap ? *cap * 2 : 512;
        while (nc < *len + n + 1) nc *= 2;
        char *p = realloc(*out, nc);
        if (!p) return -1;
        *out = p;
        *cap = nc;
    }
    memcpy(*out + *len, s, n);
    *len += n;
    (*out)[*len] = 0;
    return 0;
}

static int storage_append_str(char **out, size_t *len, size_t *cap, const char *s) {
    return storage_append(out, len, cap, s, strlen(s));
}

int bt_storage_set_fix(const char *address, int fix_enabled) {
    if (!address || !address[0]) return -1;
    char dev[48];
    addr_dev_name(address, dev, sizeof dev);
    char section[160];
    snprintf(section, sizeof section,
             "[/org/bluealsa/hci0/dev_%s/a2dpsrc/sink]", dev);
    const char *val = fix_enabled ? "SoftVolume=false" : "SoftVolume=true";
    char path[256];
    snprintf(path, sizeof path, "%s/%s", BLUEALSA_STORAGE_DIR, address);

    size_t len = 0;
    char *data = read_file(path, &len);
    char *out = NULL;
    size_t outlen = 0, cap = 0;
    int in_sink = 0, found_sink = 0, rc = -1;

    if (data && len > 0) {
        const char *p = data;
        while (*p) {
            const char *nl = strchr(p, '\n');
            size_t ll = nl ? (size_t)(nl - p + 1) : strlen(p);
            size_t l = ll;
            while (l > 0 && (p[l - 1] == '\n' || p[l - 1] == '\r')) l--;
            if (l > 0 && p[0] == '[') {
                in_sink = (l == strlen(section) && !strncmp(p, section, l));
                if (in_sink) found_sink = 1;
                if (storage_append(&out, &outlen, &cap, p, ll) != 0) goto done;
                if (nl == NULL && storage_append_str(&out, &outlen, &cap, "\n") != 0) goto done;
                if (in_sink) {
                    if (storage_append_str(&out, &outlen, &cap, val) != 0 ||
                        storage_append_str(&out, &outlen, &cap, "\n") != 0) goto done;
                }
            } else if (in_sink && l >= 11 && !strncmp(p, "SoftVolume=", 11)) {
                /* replaced by the value inserted right after the header */
                if (nl == NULL) { /* nothing */ }
            } else {
                if (storage_append(&out, &outlen, &cap, p, ll) != 0) goto done;
                if (nl == NULL && storage_append_str(&out, &outlen, &cap, "\n") != 0) goto done;
            }
            p += ll;
        }
    }
    if (!found_sink) {
        if (outlen > 0) {
            if (out[outlen - 1] != '\n') {
                if (storage_append_str(&out, &outlen, &cap, "\n") != 0) goto done;
            }
            if (storage_append_str(&out, &outlen, &cap, "\n") != 0) goto done;
        }
        if (storage_append_str(&out, &outlen, &cap, section) != 0 ||
            storage_append_str(&out, &outlen, &cap, "\n") != 0 ||
            storage_append_str(&out, &outlen, &cap, val) != 0 ||
            storage_append_str(&out, &outlen, &cap, "\n") != 0) goto done;
    }

    if (data && len == outlen && !memcmp(data, out, len)) {
        rc = 0; /* already up to date */
    } else {
        mkdir_p(BLUEALSA_STORAGE_DIR);
        rc = write_file_atomic(path, out, outlen);
    }
done:
    free(data);
    free(out);
    return rc;
}

int bt_storage_apply_all(int fix_enabled) {
    DIR *d = opendir(BLUEALSA_STORAGE_DIR);
    if (!d) return 0;
    int n = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        char path[256];
        snprintf(path, sizeof path, "%s/%s", BLUEALSA_STORAGE_DIR, de->d_name);
        struct stat st;
        if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) continue;
        /* only touch state files that already carry an A2DP-source playback
         * PCM section, leaving phone/sink-role files untouched */
        size_t flen = 0;
        char *fdata = read_file(path, &flen);
        int has_sink = fdata && strstr(fdata, "/a2dpsrc/sink]") != NULL;
        free(fdata);
        if (!has_sink) continue;
        if (bt_storage_set_fix(de->d_name, fix_enabled) == 0) n++;
    }
    closedir(d);
    return n;
}

/* ------------------------------------------------------------------ */
/* poll: refresh snapshot, auto-apply absolute volume fix             */
/* ------------------------------------------------------------------ */
int bt_init(void) {
    dbus_threads_init_default();
    return 0;
}

void bt_poll(BtSnapshot *out, int fix_enabled) {
    long long now = mono_ms();
    if (!g_conn) {
        if (now - g_conn_try_ms < 500) return;
        g_conn_try_ms = now;
        g_conn = conn_open();
        if (!g_conn) return;
        g_fail_count = 0;
    }

    DBusMessage *m = dbus_message_new_method_call("org.bluez", "/",
            "org.freedesktop.DBus.ObjectManager", "GetManagedObjects");
    DBusMessage *r = call_block(g_conn, m, 1500);
    if (!r) {
        if (g_fail_count == 0) bp_log("waiting for org.bluez...");
        if (++g_fail_count >= 2) {
            out->ready = 0;
            out->n = 0;
            out->connected_count = 0;
            conn_close(g_conn);
            g_conn = NULL;
            g_conn_try_ms = mono_ms();
        }
        return;
    }
    g_fail_count = 0;

    memset(&g_pc, 0, sizeof g_pc);
    parse_bluez_msg(r, &g_pc);
    dbus_message_unref(r);

    DBusMessage *m2 = dbus_message_new_method_call("org.bluealsa", "/org/bluealsa",
            "org.freedesktop.DBus.ObjectManager", "GetManagedObjects");
    DBusMessage *r2 = call_block(g_conn, m2, 1200);
    if (r2) {
        g_pc.bluealsa_ok = 1;
        parse_bluealsa_msg(r2, &g_pc);
        dbus_message_unref(r2);
    }
    attach_children(&g_pc);

    /* keep adapter powered (mq_player normally does this) */
    if (g_pc.bluez_ok && !g_pc.powered && g_pc.adapter_path[0]) {
        if (g_last_power_state != 0 || now - g_last_power_ms > 5000) {
            g_last_power_ms = now;
            g_last_power_state = set_prop_bool_conn(g_conn, "org.bluez",
                    g_pc.adapter_path, "org.bluez.Adapter1", "Powered", 1);
        }
    } else if (g_pc.powered) {
        g_last_power_state = 1;
    }

    /* auto-apply (or revert) the absolute volume fix on connected PCMs */
    int desired_soft = fix_enabled ? 0 : 1;
    for (int i = 0; i < g_pc.ndev; i++) {
        BtDevice *d = &g_pc.dev[i];
        if (!d->has_pcm || !d->pcm_path[0]) continue;
        /* keep the persistent BlueALSA state file in sync as well */
        bt_storage_set_fix(d->address, fix_enabled);
        if (d->soft_volume == desired_soft) continue;
        if (now - g_last_fix_ms < 350) break;
        g_last_fix_ms = now;
        int frc = set_soft_volume_conn(g_conn, d->pcm_path, desired_soft);
        bp_log("fix apply %s soft=%d rc=%d (%s)", d->address, desired_soft, frc, d->pcm_path);
        if (frc == 0) {
            d->soft_volume = desired_soft;
            /* SoftVolume=false changes how PCM volume maps to the transport;
             * re-send the current PCM volume so the headphones get the right
             * AVRCP level right away instead of staying at the old one. */
            if (desired_soft == 0) {
                int vrc = set_prop_u16_conn(g_conn, "org.bluealsa", d->pcm_path,
                                            "org.bluealsa.PCM1", "Volume", d->pcm_volume);
                bp_log("fix volume refresh %s vol=%u rc=%d", d->address, d->pcm_volume, vrc);
            }
        }
    }

    sort_filter(&g_pc, out);
}

void bt_shutdown(void) {
    if (g_conn) {
        conn_close(g_conn);
        g_conn = NULL;
    }
}

/* ------------------------------------------------------------------ */
/* SQLite helpers (sysconfig.db BT_STATUS, bluetooth.db volumes)      */
/* ------------------------------------------------------------------ */
static sqlite3 *db_open(const char *path) {
    sqlite3 *db = NULL;
    if (sqlite3_open_v2(path, &db, SQLITE_OPEN_READWRITE, NULL) != SQLITE_OK) {
        if (db) sqlite3_close(db);
        return NULL;
    }
    sqlite3_busy_timeout(db, 3000);
    return db;
}

int bt_sysconfig_set_bt(int on) {
    sqlite3 *db = db_open(SYSCONFIG_DB);
    if (!db) return -1;
    int ok = 0;
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(db, "UPDATE SYSCONFIG SET BT_STATUS=?;", -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_int(st, 1, on ? 1 : 0);
        if (sqlite3_step(st) == SQLITE_DONE) ok = 1;
        sqlite3_finalize(st);
    }
    sqlite3_close(db);
    return ok ? 0 : -1;
}

int bt_db_volume_get(const char *addr, int *vol) {
    if (!addr || !addr[0]) return -1;
    sqlite3 *db = db_open(BLUETOOTH_DB);
    if (!db) return -1;
    int found = 0;
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(db, "SELECT VOLUME FROM bt_devices WHERE ADDR=? LIMIT 1;", -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, addr, -1, SQLITE_TRANSIENT);
        if (sqlite3_step(st) == SQLITE_ROW) {
            *vol = sqlite3_column_int(st, 0);
            found = 1;
        }
        sqlite3_finalize(st);
    }
    sqlite3_close(db);
    return found ? 0 : -1;
}

int bt_db_volume_set(const char *addr, int vol) {
    if (!addr || !addr[0]) return -1;
    sqlite3 *db = db_open(BLUETOOTH_DB);
    if (!db) return -1;
    int ok = 0;
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(db, "UPDATE bt_devices SET VOLUME=? WHERE ADDR=?;", -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_int(st, 1, vol);
        sqlite3_bind_text(st, 2, addr, -1, SQLITE_TRANSIENT);
        if (sqlite3_step(st) == SQLITE_DONE) ok = 1;
        sqlite3_finalize(st);
    }
    sqlite3_close(db);
    return ok ? 0 : -1;
}

int bt_db_delete_device(const char *addr) {
    if (!addr || !addr[0]) return -1;
    sqlite3 *db = db_open(BLUETOOTH_DB);
    if (!db) return -1;
    int ok = 0;
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(db, "DELETE FROM bt_devices WHERE ADDR=?;", -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_text(st, 1, addr, -1, SQLITE_TRANSIENT);
        if (sqlite3_step(st) == SQLITE_DONE) ok = 1;
        sqlite3_finalize(st);
    }
    sqlite3_close(db);
    return ok ? 0 : -1;
}

/* ------------------------------------------------------------------ */
/* worker thread for potentially slow Bluetooth actions               */
/* ------------------------------------------------------------------ */
typedef struct {
    int kind;
    char path[160];
    char name[96];
} BtAction;

static pthread_mutex_t g_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cv = PTHREAD_COND_INITIALIZER;
static int g_thread_started = 0;
static int g_busy = 0;
static BtAction g_req;
static int g_res_pending = 0, g_res_ok = 0;
static char g_res_msg[160];
static char g_worker_scan_adapter[64];

static DBusMessage *method_call(const char *dest, const char *path, const char *iface,
                                const char *method) {
    return dbus_message_new_method_call(dest, path, iface, method);
}

static int call_void(DBusConnection *c, const char *dest, const char *path,
                     const char *iface, const char *method, int timeout_ms,
                     char *err, size_t errn) {
    DBusMessage *m = method_call(dest, path, iface, method);
    if (!m) return -1;
    DBusMessage *r = call_block_err(c, m, timeout_ms, err, errn);
    if (!r) return -1;
    dbus_message_unref(r);
    return 0;
}

static int call_objpath(DBusConnection *c, const char *dest, const char *path,
                        const char *iface, const char *method, const char *arg,
                        int timeout_ms, char *err, size_t errn) {
    DBusMessage *m = method_call(dest, path, iface, method);
    if (!m) return -1;
    DBusMessageIter it;
    dbus_message_iter_init_append(m, &it);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_OBJECT_PATH, &arg);
    DBusMessage *r = call_block_err(c, m, timeout_ms, err, errn);
    if (!r) return -1;
    dbus_message_unref(r);
    return 0;
}

static int call_string(DBusConnection *c, const char *dest, const char *path,
                       const char *iface, const char *method, const char *arg,
                       int timeout_ms, char *err, size_t errn) {
    DBusMessage *m = method_call(dest, path, iface, method);
    if (!m) return -1;
    DBusMessageIter it;
    dbus_message_iter_init_append(m, &it);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &arg);
    DBusMessage *r = call_block_err(c, m, timeout_ms, err, errn);
    if (!r) return -1;
    dbus_message_unref(r);
    return 0;
}

static void adapter_path_of(const char *dev_path, char *out, size_t n) {
    copy_str(out, n, dev_path ? dev_path : "");
    char *p = strstr(out, "/dev_");
    if (p) *p = 0;
}

static void address_from_path(const char *dev_path, char *out, size_t n) {
    out[0] = 0;
    const char *p = strstr(dev_path ? dev_path : "", "dev_");
    if (!p) return;
    p += 4;
    size_t j = 0;
    for (; *p && j + 1 < n; p++) {
        if (j + 1 < n) out[j++] = (*p == '_') ? ':' : *p;
    }
    out[j] = 0;
}

static void do_action(DBusConnection *c, const BtAction *a, int *ok, char *msg, size_t n) {
    *ok = 0;
    copy_str(msg, n, "");
    char err[128] = "";
    if (!c) {
        copy_str(msg, n, "Bluetooth not ready");
        return;
    }
    switch (a->kind) {
    case BT_ACT_SCAN_START: {
        char adapter[64];
        adapter_path_of(a->path, adapter, sizeof adapter);
        if (!adapter[0]) copy_str(adapter, sizeof adapter, "/org/bluez/hci0");
        set_prop_bool_conn(c, "org.bluez", adapter, "org.bluez.Adapter1", "Powered", 1);
        if (call_void(c, "org.bluez", adapter, "org.bluez.Adapter1", "StartDiscovery",
                      5000, err, sizeof err) == 0) {
            *ok = 1;
            copy_str(msg, n, "Scanning for devices");
        } else {
            if (strstr(err, "InProgress") || strstr(err, "In progress")) {
                *ok = 1;
                copy_str(msg, n, "Scanning for devices");
            } else {
                snprintf(msg, n, "Scan failed: %.80s", err);
            }
        }
        break;
    }
    case BT_ACT_SCAN_STOP: {
        char adapter[64];
        adapter_path_of(a->path, adapter, sizeof adapter);
        if (!adapter[0]) copy_str(adapter, sizeof adapter, "/org/bluez/hci0");
        call_void(c, "org.bluez", adapter, "org.bluez.Adapter1", "StopDiscovery",
                  3000, err, sizeof err);
        *ok = 1;
        copy_str(msg, n, "Scan stopped");
        break;
    }
    case BT_ACT_CONNECT: {
        if (call_void(c, "org.bluez", a->path, "org.bluez.Device1", "Connect",
                      12000, err, sizeof err) == 0) {
            *ok = 1;
            snprintf(msg, n, "Connected: %.70s", a->name);
        } else {
            char e2[128] = "";
            if (call_string(c, "org.bluez", a->path, "org.bluez.Device1", "ConnectProfile",
                            "0000110B-0000-1000-8000-00805F9B34FB", 12000, e2, sizeof e2) == 0) {
                *ok = 1;
                snprintf(msg, n, "Connected: %.70s", a->name);
            } else {
                snprintf(msg, n, "Connect failed: %.80s", e2[0] ? e2 : err);
            }
        }
        break;
    }
    case BT_ACT_DISCONNECT: {
        if (call_void(c, "org.bluez", a->path, "org.bluez.Device1", "Disconnect",
                      8000, err, sizeof err) == 0) {
            *ok = 1;
            snprintf(msg, n, "Disconnected: %.70s", a->name);
        } else {
            snprintf(msg, n, "Disconnect failed: %.80s", err);
        }
        break;
    }
    case BT_ACT_PAIR: {
        char adapter[64];
        adapter_path_of(a->path, adapter, sizeof adapter);
        if (!adapter[0]) copy_str(adapter, sizeof adapter, "/org/bluez/hci0");
        call_void(c, "org.bluez", adapter, "org.bluez.Adapter1", "StopDiscovery",
                  2000, NULL, 0);
        if (call_void(c, "org.bluez", a->path, "org.bluez.Device1", "Pair",
                      30000, err, sizeof err) != 0) {
            snprintf(msg, n, "Pair failed: %.80s", err);
            break;
        }
        set_prop_bool_conn(c, "org.bluez", a->path, "org.bluez.Device1", "Trusted", 1);
        char cerr[128] = "";
        if (call_void(c, "org.bluez", a->path, "org.bluez.Device1", "Connect",
                      12000, cerr, sizeof cerr) != 0) {
            if (call_string(c, "org.bluez", a->path, "org.bluez.Device1", "ConnectProfile",
                            "0000110B-0000-1000-8000-00805F9B34FB", 12000, cerr, sizeof cerr) != 0) {
                *ok = 1;
                snprintf(msg, n, "Paired (connect failed)");
                break;
            }
        }
        *ok = 1;
        snprintf(msg, n, "Paired: %.70s", a->name);
        break;
    }
    case BT_ACT_FORGET: {
        char adapter[64];
        adapter_path_of(a->path, adapter, sizeof adapter);
        if (!adapter[0]) copy_str(adapter, sizeof adapter, "/org/bluez/hci0");
        call_void(c, "org.bluez", a->path, "org.bluez.Device1", "Disconnect",
                  2000, NULL, 0);
        if (call_objpath(c, "org.bluez", adapter, "org.bluez.Adapter1", "RemoveDevice",
                         a->path, 6000, err, sizeof err) == 0) {
            char addr[24];
            address_from_path(a->path, addr, sizeof addr);
            if (addr[0]) bt_db_delete_device(addr);
            *ok = 1;
            snprintf(msg, n, "Forgot: %.70s", a->name);
        } else {
            snprintf(msg, n, "Forget failed: %.80s", err);
        }
        break;
    }
    default:
        break;
    }
}

static void *action_thread(void *arg) {
    (void)arg;
    DBusConnection *wc = NULL;
    for (;;) {
        pthread_mutex_lock(&g_mtx);
        while (g_req.kind == BT_ACT_NONE) pthread_cond_wait(&g_cv, &g_mtx);
        BtAction a = g_req;
        pthread_mutex_unlock(&g_mtx);

        if (!wc) wc = conn_open();
        int ok = 0;
        char msg[160] = "";
        do_action(wc, &a, &ok, msg, sizeof msg);
        bp_log("action kind=%d path=%s -> ok=%d msg=%s", a.kind, a.path, ok, msg);
        if (wc && !dbus_connection_get_is_connected(wc)) {
            conn_close(wc);
            wc = NULL;
        }

        pthread_mutex_lock(&g_mtx);
        g_req.kind = BT_ACT_NONE;
        g_busy = 0;
        g_res_pending = 1;
        g_res_ok = ok;
        copy_str(g_res_msg, sizeof g_res_msg, msg);
        pthread_mutex_unlock(&g_mtx);
    }
    return NULL;
}

int bt_action_submit(int kind, const char *path, const char *name) {
    pthread_mutex_lock(&g_mtx);
    if (g_busy) {
        pthread_mutex_unlock(&g_mtx);
        return -1;
    }
    if (kind == BT_ACT_SCAN_START || kind == BT_ACT_SCAN_STOP) {
        char adapter[64];
        adapter_path_of(path, adapter, sizeof adapter);
        if (adapter[0]) copy_str(g_worker_scan_adapter, sizeof g_worker_scan_adapter, adapter);
    }
    g_req.kind = kind;
    copy_str(g_req.path, sizeof g_req.path, path ? path : "");
    copy_str(g_req.name, sizeof g_req.name, name ? name : "");
    g_busy = 1;
    g_res_pending = 0;
    if (!g_thread_started) {
        pthread_t th;
        if (pthread_create(&th, NULL, action_thread, NULL) == 0) {
            pthread_detach(th);
            g_thread_started = 1;
        } else {
            g_busy = 0;
            g_req.kind = BT_ACT_NONE;
            pthread_mutex_unlock(&g_mtx);
            return -1;
        }
    }
    pthread_cond_signal(&g_cv);
    pthread_mutex_unlock(&g_mtx);
    return 0;
}

int bt_action_busy(void) {
    pthread_mutex_lock(&g_mtx);
    int b = g_busy;
    pthread_mutex_unlock(&g_mtx);
    return b;
}

int bt_action_take(int *ok, char *msg, size_t n) {
    pthread_mutex_lock(&g_mtx);
    if (!g_res_pending) {
        pthread_mutex_unlock(&g_mtx);
        return 0;
    }
    g_res_pending = 0;
    if (ok) *ok = g_res_ok;
    if (msg && n) copy_str(msg, n, g_res_msg);
    pthread_mutex_unlock(&g_mtx);
    return 1;
}
