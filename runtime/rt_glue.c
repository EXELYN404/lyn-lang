/* rt_glue.c — std library glue: fs, io, db result wrappers, map/json options,
 * and a compact SQL subset over the embedded WAL store. */
#include "lyn_runtime.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <sys/stat.h>
#include <unistd.h>

/* ------------------------------------------------------------------ io --- */
LynOpt *lyn_io_read_line(void) {
    char *line = NULL;
    size_t cap = 0;
    ssize_t n = getline(&line, &cap, stdin);
    if (n <= 0) {
        free(line);
        return lyn_opt_none();
    }
    while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = 0;
    LynStr *s = lyn_str_newn(line, (size_t)n);
    free(line);
    LynOpt *o = lyn_opt_some(lyn_val_ptr(s));
    lyn_release_(s);
    return o;
}

LynList *lyn_io_args(void) {
    LynList *l = lyn_list_new(LYN_TAG_PTR);
    int64_t n = lyn_rt_argc();
    for (int64_t i = 0; i < n; i++) {
        LynStr *s = lyn_str_new(lyn_rt_argv(i));
        lyn_list_push(l, lyn_val_ptr(s));
        lyn_release_(s);
    }
    return l;
}

LynOpt *lyn_io_env(LynStr *key) {
    const char *v = lyn_rt_env(key ? key->data : "");
    if (!v) return lyn_opt_none();
    LynStr *s = lyn_str_new(v);
    LynOpt *o = lyn_opt_some(lyn_val_ptr(s));
    lyn_release_(s);
    return o;
}

/* ------------------------------------------------------------------ fs --- */
static LynRes *res_str_ok(LynStr *s) {
    LynRes *r = lyn_res_ok(lyn_val_ptr(s));
    lyn_release_(s);
    return r;
}

static LynRes *res_bool(bool b) { return lyn_res_ok(lyn_val_bool(b)); }

static char *glue_read_all(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    if (n < 0) n = 0;
    rewind(f);
    char *buf = (char *)malloc((size_t)n + 1);
    size_t got = fread(buf, 1, (size_t)n, f);
    fclose(f);
    buf[got] = 0;
    if (len) *len = got;
    return buf;
}

LynRes *lyn_fs_read_text(LynStr *path) {
    size_t len = 0;
    char *data = glue_read_all(path ? path->data : "", &len);
    if (!data) return lyn_res_err_owned(lyn_str_new("cannot read file"));
    LynStr *s = lyn_str_newn(data, len);
    free(data);
    return res_str_ok(s);
}

LynRes *lyn_fs_write_text(LynStr *path, LynStr *content) {
    FILE *f = fopen(path ? path->data : "", "wb");
    if (!f) return lyn_res_err_owned(lyn_str_new("cannot open file for writing"));
    size_t n = content ? (size_t)content->len : 0;
    size_t w = n ? fwrite(content->data, 1, n, f) : 0;
    fclose(f);
    if (w != n) return lyn_res_err_owned(lyn_str_new("short write"));
    return res_bool(true);
}

LynRes *lyn_fs_append_text(LynStr *path, LynStr *content) {
    FILE *f = fopen(path ? path->data : "", "ab");
    if (!f) return lyn_res_err_owned(lyn_str_new("cannot open file for appending"));
    size_t n = content ? (size_t)content->len : 0;
    if (n) fwrite(content->data, 1, n, f);
    fclose(f);
    return res_bool(true);
}

bool lyn_fs_exists(LynStr *path) {
    struct stat st;
    return path && stat(path->data, &st) == 0;
}

LynRes *lyn_fs_remove(LynStr *path) {
    if (!path) return res_bool(false);
    if (remove(path->data) != 0) return lyn_res_err_owned(lyn_str_new("cannot remove"));
    return res_bool(true);
}

LynRes *lyn_fs_mkdir(LynStr *path) {
    if (!path) return res_bool(false);
    if (mkdir(path->data, 0755) != 0 && errno != EEXIST)
        return lyn_res_err_owned(lyn_str_new("cannot create directory"));
    return res_bool(true);
}

LynRes *lyn_fs_list_dir(LynStr *path) {
    DIR *d = opendir(path ? path->data : ".");
    if (!d) return lyn_res_err_owned(lyn_str_new("cannot open directory"));
    LynList *l = lyn_list_new(LYN_TAG_PTR);
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
        LynStr *s = lyn_str_new(ent->d_name);
        lyn_list_push(l, lyn_val_ptr(s));
        lyn_release_(s);
    }
    closedir(d);
    LynRes *r = lyn_res_ok(lyn_val_ptr(l));
    lyn_release_(l);
    return r;
}

/* ------------------------------------------------------- map / json opt --- */
LynOpt *lyn_map_get_opt(LynMap *m, LynValue k) {
    LynValue v = lyn_map_get(m, k);
    if (v.tag == LYN_TAG_VOID) return lyn_opt_none();
    LynOpt *o = lyn_opt_some(v);
    return o;
}

LynValue lyn_map_get_or(LynMap *m, LynValue k, LynValue fallback) {
    LynValue v = lyn_map_get(m, k);
    return v.tag == LYN_TAG_VOID ? fallback : v;
}

LynOpt *lyn_json_get_opt(LynJson *j, LynStr *path) {
    if (!path) return lyn_opt_none();
    LynJson *v = lyn_json_path(j, path->data);
    if (!v || v->kind == 0) return lyn_opt_none();
    LynStr *s = lyn_json_to_str(v);
    LynOpt *o = lyn_opt_some(lyn_val_ptr(s));
    lyn_release_(s);
    return o;
}

LynOpt *lyn_json_get_int_opt(LynJson *j, LynStr *path) {
    if (!path) return lyn_opt_none();
    LynJson *v = lyn_json_path(j, path->data);
    if (!v || v->kind == 0) return lyn_opt_none();
    return lyn_opt_some(lyn_val_int(lyn_json_to_int(v)));
}

LynOpt *lyn_json_get_bool_opt(LynJson *j, LynStr *path) {
    if (!path) return lyn_opt_none();
    LynJson *v = lyn_json_path(j, path->data);
    if (!v || v->kind == 0) return lyn_opt_none();
    return lyn_opt_some(lyn_val_bool(lyn_json_to_bool(v)));
}

LynStr *lyn_str_chars(LynStr *s) {
    LynList *l = lyn_list_new(LYN_TAG_PTR);
    if (s)
        for (int64_t i = 0; i < s->len; i++) {
            LynStr *c = lyn_str_newn(s->data + i, 1);
            lyn_list_push(l, lyn_val_ptr(c));
            lyn_release_(c);
        }
    return lyn_join(l, lyn_str_empty());
}

LynList *lyn_str_chars_list(LynStr *s) {
    LynList *l = lyn_list_new(LYN_TAG_PTR);
    if (s)
        for (int64_t i = 0; i < s->len; i++) {
            LynStr *c = lyn_str_newn(s->data + i, 1);
            lyn_list_push(l, lyn_val_ptr(c));
            lyn_release_(c);
        }
    return l;
}

/* ------------------------------------------------------------- db glue --- */
LynRes *lyn_db_open_res(LynStr *path) {
    if (!path) return lyn_res_err_owned(lyn_str_new("no database path"));
    LynDb *db = lyn_db_open(path->data);
    if (!db) return lyn_res_err_owned(lyn_str_new("cannot open database"));
    LynRes *r = lyn_res_ok(lyn_val_ptr(db));
    lyn_release_(db);
    return r;
}

LynOpt *lyn_db_get_opt(LynDb *db, LynStr *table, LynStr *id) {
    if (!db || !table || !id) return lyn_opt_none();
    LynJson *j = lyn_db_get(db, table->data, id->data);
    if (!j) return lyn_opt_none();
    LynOpt *o = lyn_opt_some(lyn_val_ptr(j));
    lyn_release_(j);
    return o;
}

LynOpt *lyn_db_find_opt(LynDb *db, LynStr *table, LynStr *field, LynStr *value) {
    if (!db || !table || !field || !value) return lyn_opt_none();
    LynJson *j = lyn_db_find(db, table->data, field->data, value->data);
    if (!j) return lyn_opt_none();
    LynOpt *o = lyn_opt_some(lyn_val_ptr(j));
    lyn_release_(j);
    return o;
}

/* -------------------------------------------------- SQL subset (exec) ---- */
typedef struct {
    const char *s;
    size_t i;
} SqlCur;

static void sql_ws(SqlCur *c) {
    while (c->s[c->i] && isspace((unsigned char)c->s[c->i])) c->i++;
}

static int sql_word(SqlCur *c, char *out, size_t cap) {
    sql_ws(c);
    size_t n = 0;
    while (c->s[c->i] && (isalnum((unsigned char)c->s[c->i]) || c->s[c->i] == '_')) {
        if (n + 1 < cap) out[n++] = c->s[c->i];
        c->i++;
    }
    out[n] = 0;
    return (int)n;
}

static int sql_ident(SqlCur *c, char *out, size_t cap) {
    sql_ws(c);
    size_t n = 0;
    while (c->s[c->i] && (isalnum((unsigned char)c->s[c->i]) || c->s[c->i] == '_' ||
                          c->s[c->i] == '.')) {
        if (n + 1 < cap) out[n++] = c->s[c->i];
        c->i++;
    }
    out[n] = 0;
    return (int)n;
}

/* Reads a literal value and appends it to obj under key. */
static int sql_value(SqlCur *c, LynJson *obj, const char *key) {
    sql_ws(c);
    if (c->s[c->i] == '\'' || c->s[c->i] == '"') {
        char q = c->s[c->i++];
        size_t cap = 256, n = 0;
        char *buf = (char *)malloc(cap);
        while (c->s[c->i] && c->s[c->i] != q) {
            if (n + 2 > cap) {
                cap *= 2;
                buf = (char *)realloc(buf, cap);
            }
            buf[n++] = c->s[c->i++];
        }
        if (c->s[c->i] == q) c->i++;
        buf[n] = 0;
        LynStr *v = lyn_str_newn(buf, n);
        free(buf);
        LynStr *k = lyn_str_new(key);
        lyn_json_set_str(obj, k, v);
        lyn_release_(k);
        lyn_release_(v);
        return 1;
    }
    size_t start = c->i;
    while (c->s[c->i] && (isdigit((unsigned char)c->s[c->i]) || c->s[c->i] == '-' ||
                          c->s[c->i] == '.')) c->i++;
    if (c->i == start) {
        char w[64];
        sql_word(c, w, sizeof w);
        if (strcmp(w, "true") == 0 || strcmp(w, "false") == 0) {
            LynStr *k = lyn_str_new(key);
            lyn_json_set_bool(obj, k, strcmp(w, "true") == 0);
            lyn_release_(k);
            return 1;
        }
        if (strcmp(w, "null") == 0) return 1;
        return 0;
    }
    char num[64];
    size_t n = c->i - start;
    if (n >= sizeof num) n = sizeof num - 1;
    memcpy(num, c->s + start, n);
    num[n] = 0;
    LynStr *k = lyn_str_new(key);
    if (strchr(num, '.')) lyn_json_set_json(obj, k, lyn_json_float(strtod(num, NULL)));
    else lyn_json_set_int(obj, k, strtoll(num, NULL, 10));
    lyn_release_(k);
    return 1;
}

/* WHERE col = 'value' */
static int sql_where(SqlCur *c, char *col, size_t colcap, char *val, size_t valcap) {
    sql_ws(c);
    char kw[32];
    size_t save = c->i;
    sql_word(c, kw, sizeof kw);
    if (strcasecmp(kw, "WHERE") != 0) {
        c->i = save;
        return 0;
    }
    sql_ident(c, col, colcap);
    sql_ws(c);
    if (c->s[c->i] == '=') c->i++;
    sql_ws(c);
    if (c->s[c->i] == '\'' || c->s[c->i] == '"') {
        char q = c->s[c->i++];
        size_t n = 0;
        while (c->s[c->i] && c->s[c->i] != q) {
            if (n + 1 < valcap) val[n++] = c->s[c->i];
            c->i++;
        }
        if (c->s[c->i] == q) c->i++;
        val[n] = 0;
    } else {
        sql_ident(c, val, valcap);
    }
    return 1;
}

static int starts_ci(const char *s, const char *prefix) {
    while (*prefix) {
        if (tolower((unsigned char)*s) != tolower((unsigned char)*prefix)) return 0;
        s++;
        prefix++;
    }
    return 1;
}

bool lyn_db_exec(LynDb *db, LynStr *sql) {
    if (!db || !sql) return false;
    SqlCur c = {sql->data, 0};
    char w[32];
    sql_word(&c, w, sizeof w);
    if (starts_ci(w, "CREATE")) return true;
    if (starts_ci(w, "INSERT")) {
        sql_word(&c, w, sizeof w);
        if (!starts_ci(w, "INTO")) return false;
        char table[128];
        if (!sql_ident(&c, table, sizeof table)) return false;
        sql_ws(&c);
        char cols[32][64];
        int ncols = 0;
        if (c.s[c.i] == '(') {
            c.i++;
            for (;;) {
                if (!sql_ident(&c, cols[ncols], sizeof cols[0])) break;
                ncols++;
                sql_ws(&c);
                if (c.s[c.i] == ',') {
                    c.i++;
                    continue;
                }
                if (c.s[c.i] == ')') c.i++;
                break;
            }
        }
        sql_word(&c, w, sizeof w);
        if (!starts_ci(w, "VALUES")) return false;
        sql_ws(&c);
        if (c.s[c.i] == '(') c.i++;
        LynJson *doc = lyn_json_obj();
        for (int i = 0; i < ncols; i++) {
            sql_value(&c, doc, cols[i]);
            sql_ws(&c);
            if (c.s[c.i] == ',') c.i++;
            sql_ws(&c);
        }
        LynStr *id = lyn_db_insert(db, table, doc);
        lyn_release_(id);
        lyn_release_(doc);
        return true;
    }
    if (starts_ci(w, "DELETE")) {
        sql_word(&c, w, sizeof w);
        if (!starts_ci(w, "FROM")) return false;
        char table[128];
        if (!sql_ident(&c, table, sizeof table)) return false;
        char col[64] = "", val[256] = "";
        sql_where(&c, col, sizeof col, val, sizeof val);
        LynList *rows = lyn_db_all(db, table);
        for (int64_t i = 0; i < rows->len; i++) {
            LynJson *row = (LynJson *)rows->items[i].as.p;
            LynStr *idv = lyn_json_path_str(row, "id");
            if (col[0]) {
                LynStr *fv = lyn_json_path_str(row, col);
                int match = strcmp(fv->data, val) == 0;
                lyn_release_(fv);
                if (!match) {
                    lyn_release_(idv);
                    continue;
                }
            }
            lyn_db_delete(db, table, idv->data);
            lyn_release_(idv);
        }
        lyn_release_(rows);
        return true;
    }
    return false;
}

LynList *lyn_db_query_json(LynDb *db, LynStr *sql) {
    LynList *out = lyn_list_new(LYN_TAG_PTR);
    if (!db || !sql) return out;
    SqlCur c = {sql->data, 0};
    char w[32];
    sql_word(&c, w, sizeof w);
    if (!starts_ci(w, "SELECT")) return out;
    /* skip projection */
    while (c.s[c.i] && !isspace((unsigned char)c.s[c.i])) c.i++;
    sql_word(&c, w, sizeof w);
    if (!starts_ci(w, "FROM")) return out;
    char table[128];
    if (!sql_ident(&c, table, sizeof table)) return out;
    char col[64] = "", val[256] = "";
    sql_where(&c, col, sizeof col, val, sizeof val);
    LynList *rows = lyn_db_all(db, table);
    for (int64_t i = 0; i < rows->len; i++) {
        LynJson *row = (LynJson *)rows->items[i].as.p;
        if (col[0]) {
            LynStr *fv = lyn_json_path_str(row, col);
            int match = strcmp(fv->data, val) == 0;
            lyn_release_(fv);
            if (!match) continue;
        }
        lyn_list_push(out, lyn_val_ptr(row));
    }
    lyn_release_(rows);
    return out;
}

/* --------------------------------------------------------- extra glue --- */
LynList *lyn_list_reverse(LynList *l) {
    LynList *r = lyn_list_new(l ? l->tag : LYN_TAG_VOID);
    if (l)
        for (int64_t i = l->len - 1; i >= 0; i--) lyn_list_push(r, l->items[i]);
    return r;
}

LynStr *lyn_db_insert_s(LynDb *db, LynStr *table, LynJson *doc) {
    if (!db || !table) return lyn_str_empty();
    return lyn_db_insert(db, table->data, doc);
}

LynList *lyn_db_all_s(LynDb *db, LynStr *table) {
    if (!db || !table) return lyn_list_new(LYN_TAG_PTR);
    return lyn_db_all(db, table->data);
}

bool lyn_db_update_s(LynDb *db, LynStr *table, LynStr *id, LynJson *doc) {
    if (!db || !table || !id) return false;
    return lyn_db_update(db, table->data, id->data, doc);
}

bool lyn_db_delete_s(LynDb *db, LynStr *table, LynStr *id) {
    if (!db || !table || !id) return false;
    return lyn_db_delete(db, table->data, id->data);
}

int64_t lyn_db_count_s(LynDb *db, LynStr *table) {
    if (!db || !table) return 0;
    return lyn_db_count(db, table->data);
}

void lyn_panic_str(LynStr *msg) {
    lyn_panic("panic", msg ? msg->data : "panic", __FILE__, __LINE__);
}

LynRes *lyn_http_serve_res(LynHttpServer *s, int64_t port) {
    int64_t rc = lyn_http_serve(s, port);
    if (rc != 0) {
        char buf[128];
        snprintf(buf, sizeof buf, "cannot bind to port %lld (errno %lld)",
                 (long long)port, (long long)rc);
        return lyn_res_err_owned(lyn_str_new(buf));
    }
    return lyn_res_ok(lyn_val_bool(true));
}

LynRes *lyn_http_listen_res(LynHttpServer *s) {
    int64_t rc = lyn_http_listen(s);
    if (rc != 0) {
        char buf[128];
        snprintf(buf, sizeof buf, "listen failed (errno %lld)", (long long)rc);
        return lyn_res_err_owned(lyn_str_new(buf));
    }
    return lyn_res_ok(lyn_val_bool(true));
}
