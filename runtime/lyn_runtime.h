/* lyn_runtime.h — Lyn language runtime (ARC + std library surface).
 * Copyright 2026 Exelyn-Research. Apache-2.0.
 *
 * Every heap value begins with a LynRef header so reference counting is
 * uniform: retain/release operate on void* and dispatch through ->drop.
 */
#ifndef LYN_RUNTIME_H
#define LYN_RUNTIME_H

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct LynStr LynStr;
typedef struct LynList LynList;
typedef struct LynRegex LynRegex;

/* ---------------------------------------------------------------- ARC ---- */
typedef struct LynRef {
    int64_t rc;
    void (*drop)(void *self);
} LynRef;

void *lyn_retain_(void *p);
void lyn_release_(void *p);

#define LYN_RETAIN(p) ((void)lyn_retain_((void *)(p)), (p))
#define LYN_REL(p) lyn_release_((void *)(p))
#define LYN_NEW(type, dropfn) lyn_obj_new(sizeof(type), (dropfn))

void *lyn_obj_new(size_t size, void (*drop)(void *));

/* ------------------------------------------------------------ lifetime --- */
void lyn_rt_init(int argc, char **argv);
void lyn_rt_shutdown(void);
int64_t lyn_rt_argc(void);
char *lyn_rt_argv(int64_t i);
const char *lyn_rt_env(const char *k); /* NULL when unset */

/* Test runners install a hook that longjmps back instead of exiting. */
typedef void (*LynTestFailHook)(const char *kind, const char *msg,
                                const char *file, int line);
void lyn_test_set_failure_hook(LynTestFailHook hook);
void lyn_assert(bool cond, const char *msg, const char *file, int line);
void lyn_assert_eq_int(int64_t a, int64_t b, const char *file, int line);
void lyn_assert_eq_float(double a, double b, const char *file, int line);
void lyn_assert_eq_str(LynStr *a, LynStr *b, const char *file, int line);
void lyn_assert_eq_ptr(void *a, void *b, const char *file, int line);

/* exit 4 — runtime panic (bounds, div-by-zero, unwrap on err/none) */
void lyn_panic(const char *kind, const char *msg, const char *file, int line)
    __attribute__((noreturn));
/* exit 3 — contract violation */
void lyn_contract_fail(const char *fn, const char *clause, const char *text,
                       const char *file, int line) __attribute__((noreturn));

#define LYN_REQUIRE(cond, fn, clause, text, file, line)                        \
    do {                                                                       \
        if (!(cond)) lyn_contract_fail((fn), (clause), (text), (file), (line));\
    } while (0)
#define LYN_ENSURE(cond, fn, clause, text, file, line)                         \
    LYN_REQUIRE(cond, fn, clause, text, file, line)

/* ------------------------------------------------------------- values ---- */
/* Tags used by the boxed dynamic representation (containers, Option/Result). */
enum {
    LYN_TAG_VOID = 0,
    LYN_TAG_INT = 1,
    LYN_TAG_FLOAT = 2,
    LYN_TAG_BOOL = 3,
    LYN_TAG_PTR = 4
};

typedef struct LynValue {
    int tag;
    union {
        int64_t i;
        double f;
        bool b;
        void *p;
    } as;
} LynValue;

static inline LynValue lyn_val_void(void) {
    LynValue v;
    v.tag = LYN_TAG_VOID;
    v.as.i = 0;
    return v;
}
static inline LynValue lyn_val_int(int64_t x) {
    LynValue v;
    v.tag = LYN_TAG_INT;
    v.as.i = x;
    return v;
}
static inline LynValue lyn_val_float(double x) {
    LynValue v;
    v.tag = LYN_TAG_FLOAT;
    v.as.f = x;
    return v;
}
static inline LynValue lyn_val_bool(bool x) {
    LynValue v;
    v.tag = LYN_TAG_BOOL;
    v.as.b = x;
    return v;
}
static inline LynValue lyn_val_ptr(void *p) {
    LynValue v;
    v.tag = LYN_TAG_PTR;
    v.as.p = p;
    return v;
}

/* ------------------------------------------------------------ strings ---- */
struct LynStr {
    LynRef ref;
    int64_t len;
    uint64_t hash;
    char data[];
};

LynStr *lyn_str_new(const char *s);
LynStr *lyn_cstr_to_str(const char *s);
LynStr *lyn_str_newn(const char *s, size_t n);
LynStr *lyn_str_new_parts(const char *const *parts, int n);
LynStr *lyn_str_empty(void);
LynStr *lyn_str_from_int(int64_t v);
LynStr *lyn_str_from_float(double v);
LynStr *lyn_str_from_bool(bool v);
LynStr *lyn_str_concat(LynStr *a, LynStr *b);
LynStr *lyn_str_repeat(LynStr *a, int64_t n);
LynStr *lyn_str_slice(LynStr *s, int64_t start, int64_t end);
LynStr *lyn_str_char_at(LynStr *s, int64_t i);
LynStr *lyn_str_upper(LynStr *s);
LynStr *lyn_str_lower(LynStr *s);
LynStr *lyn_str_trim(LynStr *s);
LynStr *lyn_str_replace(LynStr *s, LynStr *from, LynStr *to);
LynStr *lyn_str_substr(LynStr *s, int64_t start, int64_t len);
int64_t lyn_str_len(LynStr *s);
int64_t lyn_str_index_of(LynStr *s, LynStr *needle);
bool lyn_str_eq(LynStr *a, LynStr *b);
bool lyn_str_ne(LynStr *a, LynStr *b);
int lyn_str_cmp(LynStr *a, LynStr *b);
bool lyn_str_contains(LynStr *s, LynStr *needle);
bool lyn_str_starts_with(LynStr *s, LynStr *p);
bool lyn_str_ends_with(LynStr *s, LynStr *p);
int64_t lyn_str_to_int(LynStr *s);
double lyn_str_to_float(LynStr *s);
bool lyn_str_to_bool(LynStr *s);
struct LynList;
LynStr *lyn_str_join_list(LynList *parts, LynStr *sep);
LynList *lyn_str_split(LynStr *s, LynStr *sep);

/* -------------------------------------------------------------- lists ---- */
struct LynList {
    LynRef ref;
    int64_t len;
    int64_t cap;
    int tag;
    LynValue *items;
};

LynList *lyn_list_new(int tag);
void lyn_list_reserve(LynList *l, int64_t cap);
void lyn_list_push(LynList *l, LynValue v); /* retains ptr payload */
LynValue lyn_list_get(LynList *l, int64_t i);
void lyn_list_set(LynList *l, int64_t i, LynValue v);
int64_t lyn_list_len(LynList *l);
bool lyn_list_empty(LynList *l);
void lyn_list_clear(LynList *l);
void lyn_list_insert(LynList *l, int64_t at, LynValue v);
LynValue lyn_list_pop(LynList *l);
LynList *lyn_list_clone(LynList *l);
LynList *lyn_list_slice(LynList *l, int64_t start, int64_t end);
int64_t lyn_list_index_of_ptr(LynList *l, void *p);
int64_t lyn_list_index_of_int(LynList *l, int64_t v);
int64_t lyn_list_index_of_str(LynList *l, LynStr *s);

/* --------------------------------------------------------------- maps ---- */
typedef struct LynMapEntry {
    LynValue key;
    LynValue val;
    int state; /* 0 empty, 1 used, 2 tombstone */
} LynMapEntry;

typedef struct LynMap {
    LynRef ref;
    int ktag;
    int vtag;
    int64_t len;
    int64_t cap;
    int64_t used;
    LynMapEntry *entries;
} LynMap;

LynMap *lyn_map_new(int ktag, int vtag);
void lyn_map_set(LynMap *m, LynValue k, LynValue v);
LynValue lyn_map_get(LynMap *m, LynValue k); /* LYN_TAG_VOID when absent */
bool lyn_map_has(LynMap *m, LynValue k);
bool lyn_map_del(LynMap *m, LynValue k);
int64_t lyn_map_len(LynMap *m);
LynList *lyn_map_keys(LynMap *m);
LynList *lyn_map_values(LynMap *m);

/* ------------------------------------------------------ option/result ---- */
typedef struct LynOpt {
    LynRef ref;
    int is_some;
    LynValue v;
} LynOpt;

LynOpt *lyn_opt_some(LynValue v);
LynOpt *lyn_opt_none(void);
bool lyn_opt_is_some(LynOpt *o);
bool lyn_opt_is_none(LynOpt *o);
LynValue lyn_opt_get(LynOpt *o); /* panics on none */
LynValue lyn_opt_or(LynOpt *o, LynValue fallback);

typedef struct LynRes {
    LynRef ref;
    int is_ok;
    LynValue v;
    LynStr *err;
} LynRes;

LynRes *lyn_res_ok(LynValue v);
LynRes *lyn_res_err(LynStr *msg); /* retains msg */
LynRes *lyn_res_err_owned(LynStr *msg); /* takes ownership */
bool lyn_res_is_ok(LynRes *r);
bool lyn_res_is_err(LynRes *r);
LynValue lyn_res_get(LynRes *r); /* panics on err */
LynStr *lyn_res_error(LynRes *r);
LynValue lyn_res_or(LynRes *r, LynValue fallback);
LynRes *lyn_res_propagate(LynRes *r); /* new err Result carrying r's message */

/* ------------------------------------------------------ string builder --- */
typedef struct LynSb {
    char *buf;
    size_t len, cap;
} LynSb;

LynSb *lyn_sb_new(void);
void lyn_sb_put_s(LynSb *sb, LynStr *owned); /* consumes the reference */
void lyn_sb_put_c(LynSb *sb, const char *s);
void lyn_sb_put_i(LynSb *sb, int64_t v);
void lyn_sb_put_f(LynSb *sb, double v);
void lyn_sb_put_b(LynSb *sb, bool v);
LynStr *lyn_sb_finish(LynSb *sb);

/* ------------------------------------------------------ safe arithmetic --- */
int64_t lyn_div_i(int64_t a, int64_t b, const char *file, int line);
int64_t lyn_mod_i(int64_t a, int64_t b, const char *file, int line);

/* ---------------------------------------------------------- printing ---- */
void lyn_print_str(LynStr *s);
void lyn_print_int(int64_t v);
void lyn_print_float(double v);
void lyn_print_bool(bool v);
void lyn_println_str(LynStr *s);
void lyn_println_int(int64_t v);
void lyn_println_float(double v);
void lyn_println_bool(bool v);
void lyn_println_json(void *json);
void lyn_print_json(void *json);
void lyn_print_list(LynList *l);
void lyn_println_list(LynList *l);
void lyn_eprintln_str(LynStr *s);
void lyn_println_void(void);
void lyn_fflush_all(void);

/* -------------------------------------------------------------- json ---- */
typedef struct LynJson {
    LynRef ref;
    int kind; /* 0 null 1 bool 2 int 3 float 4 str 5 list 6 obj */
    union {
        bool b;
        int64_t i;
        double f;
        LynStr *s;
        LynList *l;
        LynMap *m;
    } as;
} LynJson;

LynJson *lyn_json_null(void);
LynJson *lyn_json_bool(bool v);
LynJson *lyn_json_int(int64_t v);
LynJson *lyn_json_float(double v);
LynJson *lyn_json_str(LynStr *s); /* retains */
LynJson *lyn_json_list(void);
LynJson *lyn_json_obj(void);
LynStr *lyn_json_encode(LynJson *j);
LynRes *lyn_json_decode(LynStr *s); /* ok(Json) | err(msg) */
LynJson *lyn_json_parse_or(LynStr *s, LynJson *fallback);
const char *lyn_json_kind(LynJson *j);
LynJson *lyn_json_path(LynJson *j, const char *path); /* NULL if missing */
LynStr *lyn_json_path_str(LynJson *j, const char *path);
int64_t lyn_json_path_int(LynJson *j, const char *path);
bool lyn_json_path_bool(LynJson *j, const char *path);
LynList *lyn_json_path_list(LynJson *j, const char *path);
LynJson *lyn_json_get_key(LynJson *j, LynStr *k);
void lyn_json_set_key(LynJson *j, LynStr *k, LynJson *v);
void lyn_json_set_str(LynJson *j, LynStr *k, LynStr *v);
void lyn_json_set_int(LynJson *j, LynStr *k, int64_t v);
void lyn_json_set_bool(LynJson *j, LynStr *k, bool v);
void lyn_json_set_json(LynJson *j, LynStr *k, LynJson *v);
void lyn_json_append(LynJson *j, LynJson *v);
int64_t lyn_json_len(LynJson *j);
LynStr *lyn_json_to_str(LynJson *j); /* string form of scalar, encode for others */
int64_t lyn_json_to_int(LynJson *j);
bool lyn_json_to_bool(LynJson *j);
LynJson *lyn_json_from_value(LynValue v);
LynValue lyn_json_to_value(LynJson *j);
typedef LynJson *(*LynConv)(LynValue);
void lyn_json_put(LynJson *obj, const char *key, LynJson *owned_value);
LynJson *lyn_list_to_json(LynList *l, LynConv conv);
LynJson *lyn_map_to_json(LynMap *m, LynConv kconv, LynConv vconv);
LynJson *lyn_opt_to_json(LynOpt *o, LynConv conv);
LynJson *lyn_res_to_json(LynRes *r, LynConv conv);
LynJson *lyn_conv_any(LynValue v);

/* ------------------------------------------------------------ crypto ---- */
LynStr *lyn_sha256(LynStr *s);
LynStr *lyn_hmac_sha256(LynStr *key, LynStr *msg);
LynStr *lyn_random_token(int64_t bytes);
LynStr *lyn_uuid(void);
bool lyn_constant_eq(LynStr *a, LynStr *b);

/* ---------------------------------------------------------------- db ---- */
typedef struct LynDb LynDb;
LynDb *lyn_db_open(const char *path);
LynStr *lyn_db_insert(LynDb *db, const char *table, LynJson *doc);
LynJson *lyn_db_get(LynDb *db, const char *table, const char *id);
LynList *lyn_db_all(LynDb *db, const char *table);
bool lyn_db_update(LynDb *db, const char *table, const char *id, LynJson *doc);
bool lyn_db_delete(LynDb *db, const char *table, const char *id);
LynJson *lyn_db_find(LynDb *db, const char *table, const char *field,
                     const char *value);
int64_t lyn_db_count(LynDb *db, const char *table);
void lyn_db_flush(LynDb *db);
void lyn_db_close(LynDb *db);

/* ------------------------------------------------------------- clock ---- */
int64_t lyn_now_ms(void);
int64_t lyn_time_now_ns(void);
int64_t lyn_time_unix_sec(void);
int64_t lyn_time_unix_ms(void);
LynStr *lyn_time_iso8601(int64_t unix_ms);
LynStr *lyn_time_iso8601_now(void);
void lyn_time_sleep_ms(int64_t ms);

/* ------------------------------------------------------------- process --- */
typedef struct LynProcessOutput {
    LynRef ref;
    int64_t exit_code;
    LynStr *stdout_text;
    LynStr *stderr_text;
} LynProcessOutput;

LynRes *lyn_process_run(LynStr *cmd, LynList *args);
LynRes *lyn_process_run_timeout(LynStr *cmd, LynList *args, int64_t timeout_ms);
LynStr *lyn_process_cwd(void);
LynRes *lyn_process_set_cwd(LynStr *path);
LynOpt *lyn_process_env(LynStr *name);
bool lyn_process_set_env(LynStr *name, LynStr *value);

/* --------------------------------------------------------------- regex --- */
LynRes *lyn_regex_compile(LynStr *pattern);
bool lyn_regex_is_match(LynRegex *re, LynStr *text);
LynOpt *lyn_regex_find(LynRegex *re, LynStr *text);
LynList *lyn_regex_find_all(LynRegex *re, LynStr *text);
LynStr *lyn_regex_replace_all(LynRegex *re, LynStr *text, LynStr *repl);

/* ----------------------------------------------------------------- log --- */
void lyn_log_write(const char *level, LynStr *msg);
void lyn_log_set_json(bool on);
void lyn_log_set_level(LynStr *level);

/* ------------------------------------------------- higher-order calls --- */
typedef LynValue (*LynFn1)(void *env, LynValue);
typedef LynValue (*LynFn2)(void *env, LynValue, LynValue);

typedef struct LynFn {
    union {
        LynFn1 fn1;
        LynFn2 fn2;
    } f;
    int arity;
    void *env; /* owned closure environment, or NULL */
} LynFn;

static inline void lyn_fn_release(LynFn f) {
    if (f.env) lyn_release_(f.env);
}

/* -------------------------------------------------------- concurrency ---- */
typedef struct LynChannel LynChannel;
typedef struct LynTask LynTask;
typedef struct LynMutex LynMutex;
typedef struct LynWebSocket LynWebSocket;

LynChannel *lyn_chan_new(int64_t capacity, int tag);
bool lyn_chan_send(LynChannel *c, LynValue v);
LynOpt *lyn_chan_recv(LynChannel *c);
LynOpt *lyn_chan_try_recv(LynChannel *c);
void lyn_chan_close(LynChannel *c);
int64_t lyn_chan_len(LynChannel *c);
LynTask *lyn_task_spawn(LynFn f);
int64_t lyn_task_await(LynTask *t);
LynRes *lyn_task_join(LynTask *t);

LynMutex *lyn_mutex_new(LynValue init, int tag);
LynValue lyn_mutex_lock(LynMutex *m);
void lyn_mutex_unlock(LynMutex *m);
LynValue lyn_mutex_with_lock(LynMutex *m, LynFn f);

/* -------------------------------------------------------------- http ---- */
typedef struct LynHttpServer LynHttpServer;
typedef struct LynHttpRequest LynHttpRequest;
typedef struct LynHttpResponse LynHttpResponse;
typedef LynHttpResponse *(*LynHandler)(LynHttpRequest *);
typedef LynHttpResponse *(*LynHandlerEnv)(void *env, LynHttpRequest *);

struct LynHttpResponse {
    LynRef ref;
    int status;
    char *ctype;
    char *body;
    size_t blen;
    char *hnames[64];
    char *hvalues[64];
    int nh;
    int sse;
    LynList *events;
};

/* Outbound HTTP client. TLS verification is enabled by default. */
LynRes *lyn_http_client_get(LynStr *url, LynMap *headers);
LynRes *lyn_http_client_post(LynStr *url, LynStr *body, LynMap *headers);
LynRes *lyn_http_client_stream_post(LynStr *url, LynStr *body, LynMap *headers,
                                    LynFn on_chunk);
void lyn_http_set_timeout(int64_t ms);
void lyn_http_set_retry(int64_t max_retries, int64_t backoff_ms);
LynHttpResponse *lyn_http_client_response(int64_t status, const char *body,
                                          size_t len);
int64_t lyn_http_status(LynHttpResponse *r);
LynStr *lyn_http_body_text(LynHttpResponse *r);
LynStr *lyn_http_header_get(LynHttpResponse *r, LynStr *name);

LynHttpServer *lyn_http_server(void);
void lyn_http_route(LynHttpServer *s, const char *method, const char *pattern,
                    LynHandler h);
void lyn_http_route_env(LynHttpServer *s, const char *method, const char *pattern,
                        LynHandlerEnv h, void *env);
void lyn_http_rate_limit(LynHttpServer *s, const char *prefix, int64_t max_requests,
                         int64_t window_sec);
void lyn_http_static(LynHttpServer *s, const char *prefix, const char *dir);
LynHttpResponse *lyn_http_json(int64_t status, LynStr *body);
LynHttpResponse *lyn_http_text(int64_t status, LynStr *body);
LynHttpResponse *lyn_http_html(int64_t status, LynStr *body);
LynHttpResponse *lyn_http_redirect(LynStr *url);
LynHttpResponse *lyn_http_sse(LynList *events);
void lyn_http_header(LynHttpResponse *r, LynStr *name, LynStr *value);
void lyn_http_cors(LynHttpResponse *r, LynStr *origin);
int64_t lyn_http_serve(LynHttpServer *s, int64_t port);

LynStr *lyn_req_method(LynHttpRequest *r);
LynStr *lyn_req_path(LynHttpRequest *r);
LynStr *lyn_req_body(LynHttpRequest *r);
LynStr *lyn_req_header(LynHttpRequest *r, LynStr *name);
LynOpt *lyn_req_query(LynHttpRequest *r, LynStr *name);
LynOpt *lyn_req_param(LynHttpRequest *r, LynStr *name);

/* -------------------------------------------------------------- glue ---- */
LynOpt *lyn_io_read_line(void);
LynList *lyn_io_args(void);
LynOpt *lyn_io_env(LynStr *key);
LynRes *lyn_fs_read_text(LynStr *path);
LynRes *lyn_fs_write_text(LynStr *path, LynStr *content);
LynRes *lyn_fs_append_text(LynStr *path, LynStr *content);
bool lyn_fs_exists(LynStr *path);
LynRes *lyn_fs_remove(LynStr *path);
LynRes *lyn_fs_mkdir(LynStr *path);
LynRes *lyn_fs_list_dir(LynStr *path);
LynOpt *lyn_map_get_opt(LynMap *m, LynValue k);
LynValue lyn_map_get_or(LynMap *m, LynValue k, LynValue fallback);
LynOpt *lyn_json_get_opt(LynJson *j, LynStr *path);
LynOpt *lyn_json_get_int_opt(LynJson *j, LynStr *path);
LynOpt *lyn_json_get_bool_opt(LynJson *j, LynStr *path);
LynStr *lyn_str_chars(LynStr *s);
LynList *lyn_str_chars_list(LynStr *s);
LynRes *lyn_db_open_res(LynStr *path);
LynOpt *lyn_db_get_opt(LynDb *db, LynStr *table, LynStr *id);
LynOpt *lyn_db_find_opt(LynDb *db, LynStr *table, LynStr *field, LynStr *value);
bool lyn_db_exec(LynDb *db, LynStr *sql);
LynList *lyn_db_query_json(LynDb *db, LynStr *sql);
LynHttpServer *lyn_http_server_new(LynStr *host, int64_t port);
int64_t lyn_http_listen(LynHttpServer *s);
LynHttpResponse *lyn_http_response_new(void);
LynHttpResponse *lyn_http_res_body(LynHttpResponse *r, int64_t kind, LynStr *body);
LynHttpResponse *lyn_http_res_status(LynHttpResponse *r, int64_t status);

LynList *lyn_list_reverse(LynList *l);
LynStr *lyn_db_insert_s(LynDb *db, LynStr *table, LynJson *doc);
LynList *lyn_db_all_s(LynDb *db, LynStr *table);
bool lyn_db_update_s(LynDb *db, LynStr *table, LynStr *id, LynJson *doc);
bool lyn_db_delete_s(LynDb *db, LynStr *table, LynStr *id);
int64_t lyn_db_count_s(LynDb *db, LynStr *table);
void lyn_panic_str(LynStr *msg);
LynRes *lyn_http_serve_res(LynHttpServer *s, int64_t port);
LynRes *lyn_http_listen_res(LynHttpServer *s);
void lyn_http_ws_route(LynHttpServer *s, const char *path, LynFn handler);
bool lyn_ws_send(LynWebSocket *ws, LynStr *text, int text_frame);
void lyn_ws_close(LynWebSocket *ws, int code, const char *reason);

/* ---------------------------------------------------------------- ai ---- */
LynJson *lyn_ai_tool(LynStr *name, LynStr *desc, LynJson *params);
LynJson *lyn_ai_call(LynStr *name, LynJson *args);
LynJson *lyn_ai_result(LynStr *name, bool ok, LynStr *out);
LynRes *lyn_ai_validate_args(LynJson *args, LynList *required);
LynRes *lyn_ai_extract_json(LynStr *text);
LynStr *lyn_ai_repair(LynStr *diag);

LynList *lyn_filter(LynList *l, LynFn f);
LynList *lyn_map(LynList *l, LynFn f);
LynValue lyn_reduce(LynList *l, LynValue init, LynFn f);
void lyn_for_each(LynList *l, LynFn f);
bool lyn_any(LynList *l, LynFn f);
bool lyn_all(LynList *l, LynFn f);
int64_t lyn_sum_int(LynList *l);
double lyn_sum_float(LynList *l);
LynList *lyn_sort_by(LynList *l, LynFn f);
LynStr *lyn_join(LynList *l, LynStr *sep);
LynList *lyn_range(int64_t a, int64_t b);

#ifdef __cplusplus
}
#endif
#endif /* LYN_RUNTIME_H */
