/* Link-time stub for libsqlite3.so.0 (the device ships the real library in
 * /usr/lib).  Only used to satisfy the linker; never packaged.
 * SPDX-License-Identifier: CC-BY-NC-SA-4.0
 */
typedef struct sqlite3 sqlite3;
typedef struct sqlite3_stmt sqlite3_stmt;
typedef long long sqlite3_int64;

int sqlite3_open_v2(const char *filename, sqlite3 **db, int flags, const char *vfs) {
    (void)filename; (void)db; (void)flags; (void)vfs; return 0;
}
int sqlite3_close(sqlite3 *db) { (void)db; return 0; }
int sqlite3_exec(sqlite3 *db, const char *sql, int (*cb)(void *, int, char **, char **),
                 void *arg, char **err) {
    (void)db; (void)sql; (void)cb; (void)arg; (void)err; return 0;
}
int sqlite3_prepare_v2(sqlite3 *db, const char *sql, int nbyte, sqlite3_stmt **stmt,
                       const char **tail) {
    (void)db; (void)sql; (void)nbyte; (void)stmt; (void)tail; return 0;
}
int sqlite3_step(sqlite3_stmt *stmt) { (void)stmt; return 101; }
int sqlite3_reset(sqlite3_stmt *stmt) { (void)stmt; return 0; }
int sqlite3_finalize(sqlite3_stmt *stmt) { (void)stmt; return 0; }
int sqlite3_bind_text(sqlite3_stmt *stmt, int idx, const char *val, int n,
                      void (*destructor)(void *)) {
    (void)stmt; (void)idx; (void)val; (void)n; (void)destructor; return 0;
}
int sqlite3_bind_int(sqlite3_stmt *stmt, int idx, int val) { (void)stmt; (void)idx; (void)val; return 0; }
int sqlite3_bind_int64(sqlite3_stmt *stmt, int idx, sqlite3_int64 val) {
    (void)stmt; (void)idx; (void)val; return 0;
}
int sqlite3_bind_double(sqlite3_stmt *stmt, int idx, double val) {
    (void)stmt; (void)idx; (void)val; return 0;
}
int sqlite3_bind_null(sqlite3_stmt *stmt, int idx) { (void)stmt; (void)idx; return 0; }
const unsigned char *sqlite3_column_text(sqlite3_stmt *stmt, int col) { (void)stmt; (void)col; return 0; }
int sqlite3_column_int(sqlite3_stmt *stmt, int col) { (void)stmt; (void)col; return 0; }
sqlite3_int64 sqlite3_column_int64(sqlite3_stmt *stmt, int col) { (void)stmt; (void)col; return 0; }
double sqlite3_column_double(sqlite3_stmt *stmt, int col) { (void)stmt; (void)col; return 0; }
int sqlite3_column_type(sqlite3_stmt *stmt, int col) { (void)stmt; (void)col; return 5; }
int sqlite3_changes(sqlite3 *db) { (void)db; return 0; }
void sqlite3_free(void *p) { (void)p; }
const char *sqlite3_errmsg(sqlite3 *db) { (void)db; return "stub"; }
int sqlite3_busy_timeout(sqlite3 *db, int ms) { (void)db; (void)ms; return 0; }
