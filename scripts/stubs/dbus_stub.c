/* Link-time stub for libdbus-1.so.3 (the device ships the real library in
 * /usr/lib).  Only used to satisfy the linker; never packaged.
 * SPDX-License-Identifier: CC-BY-NC-SA-4.0
 */
typedef int dbus_bool_t;
typedef unsigned int dbus_uint32_t;
typedef unsigned short dbus_uint16_t;
typedef short dbus_int16_t;

void dbus_error_init(void *e) { (void)e; }
void dbus_error_free(void *e) { (void)e; }
void *dbus_bus_get_private(int type, void *err) { (void)type; (void)err; return 0; }
void dbus_connection_set_exit_on_disconnect(void *c, int b) { (void)c; (void)b; }
int dbus_connection_close(void *c) { (void)c; return 0; }
void dbus_connection_unref(void *c) { (void)c; }
int dbus_connection_get_is_connected(void *c) { (void)c; return 0; }
void *dbus_connection_send_with_reply_and_block(void *c, void *m, int timeout, void *err) {
    (void)c; (void)m; (void)timeout; (void)err; return 0;
}
void *dbus_message_new_method_call(const char *dest, const char *path,
                                   const char *iface, const char *method) {
    (void)dest; (void)path; (void)iface; (void)method; return 0;
}
void dbus_message_unref(void *m) { (void)m; }
int dbus_message_iter_init(void *m, void *it) { (void)m; (void)it; return 0; }
void dbus_message_iter_init_append(void *m, void *it) { (void)m; (void)it; }
int dbus_message_iter_get_arg_type(void *it) { (void)it; return 0; }
void dbus_message_iter_get_basic(void *it, void *val) { (void)it; (void)val; }
int dbus_message_iter_next(void *it) { (void)it; return 0; }
void dbus_message_iter_recurse(void *it, void *sub) { (void)it; (void)sub; }
int dbus_message_iter_append_basic(void *it, int type, const void *val) {
    (void)it; (void)type; (void)val; return 0;
}
int dbus_message_iter_open_container(void *it, int type, const char *sig, void *sub) {
    (void)it; (void)type; (void)sig; (void)sub; return 0;
}
int dbus_message_iter_close_container(void *it, void *sub) { (void)it; (void)sub; return 0; }
int dbus_threads_init_default(void) { return 0; }
