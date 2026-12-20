/* rt_core.c — ARC, strings, containers, Option/Result, printing, HOFs. */
#include "lyn_runtime.h"

#include <ctype.h>
#include <signal.h>
#include <math.h>
#include <time.h>
#include <unistd.h>

/* ---------------------------------------------------------------- ARC ---- */
void *lyn_obj_new(size_t size, void (*drop)(void *)) {
    LynRef *r = (LynRef *)calloc(1, size);
    if (!r) {
        fputs("lyn: out of memory\n", stderr);
        exit(4);
    }
    r->rc = 1;
    r->drop = drop;
    return r;
}

void *lyn_retain_(void *p) {
    if (p) {
        LynRef *r = (LynRef *)p;
        __atomic_add_fetch(&r->rc, 1, __ATOMIC_RELAXED);
    }
    return p;
}

void lyn_release_(void *p) {
    if (!p) return;
    LynRef *r = (LynRef *)p;
    if (__atomic_sub_fetch(&r->rc, 1, __ATOMIC_ACQ_REL) == 0) {
        if (r->drop) r->drop(p);
        free(p);
    }
}

/* ------------------------------------------------------------- panic ---- */
static LynTestFailHook g_test_fail_hook = NULL;
void lyn_test_set_failure_hook(LynTestFailHook hook) { g_test_fail_hook = hook; }

static const char *g_argv0 = "lyn";
static int g_argc = 0;
static char **g_argv = NULL;
static int g_ai_json = -1;

static int ai_json_enabled(void) {
    if (g_ai_json < 0) {
        const char *e = getenv("LYN_AI_JSON");
        g_ai_json = (e && *e && strcmp(e, "0") != 0) ? 1 : 0;
    }
    return g_ai_json;
}

static void json_escape_to(FILE *f, const char *s) {
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        switch (*p) {
            case '"': fputs("\\\"", f); break;
            case '\\': fputs("\\\\", f); break;
            case '\n': fputs("\\n", f); break;
            case '\r': fputs("\\r", f); break;
            case '\t': fputs("\\t", f); break;
            default:
                if (*p < 0x20) fprintf(f, "\\u%04x", *p);
                else fputc(*p, f);
        }
    }
}

void lyn_panic(const char *kind, const char *msg, const char *file, int line) {
    fflush(stdout);
    if (g_test_fail_hook) {
        g_test_fail_hook(kind, msg, file, line);
        abort();
    }
    if (ai_json_enabled()) {
        fputs("{\"error\":\"panic\",\"kind\":\"", stderr);
        json_escape_to(stderr, kind);
        fputs("\",\"message\":\"", stderr);
        json_escape_to(stderr, msg);
        fputs("\",\"file\":\"", stderr);
        json_escape_to(stderr, file);
        fprintf(stderr, "\",\"line\":%d}\n", line);
    } else {
        fprintf(stderr, "%s: panic: %s: %s (%s:%d)\n", g_argv0, kind, msg, file,
                line);
    }
    fflush(stderr);
    exit(4);
}

void lyn_contract_fail(const char *fn, const char *clause, const char *text,
                       const char *file, int line) {
    fflush(stdout);
    if (g_test_fail_hook) {
        char msg[512];
        snprintf(msg, sizeof msg, "%s `%s` in fn %s", clause, text, fn);
        g_test_fail_hook("contract_violation", msg, file, line);
        abort();
    }
    if (ai_json_enabled()) {
        fputs("{\"error\":\"contract_violation\",\"function\":\"", stderr);
        json_escape_to(stderr, fn);
        fputs("\",\"clause\":\"", stderr);
        json_escape_to(stderr, clause);
        fputs("\",\"contract\":\"", stderr);
        json_escape_to(stderr, text);
        fputs("\",\"file\":\"", stderr);
        json_escape_to(stderr, file);
        fprintf(stderr, "\",\"line\":%d,\"hint\":\"the caller must satisfy "
                        "the precondition, or the callee must satisfy its "
                        "postcondition\"}\n",
                line);
    } else {
        fprintf(stderr,
                "%s: contract violation: %s `%s` in fn %s (%s:%d)\n", g_argv0,
                clause, text, fn, file, line);
    }
    fflush(stderr);
    exit(3);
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

void lyn_rt_init(int argc, char **argv) {
    g_argc = argc;
    g_argv = argv;
    const char *override_name = getenv("LYN_PROG_NAME");
    if (override_name && *override_name) {
        g_argv0 = override_name;
    } else if (argc > 0 && argv[0]) {
        const char *slash = strrchr(argv[0], '/');
        g_argv0 = slash ? slash + 1 : argv[0];
    }
    signal(SIGPIPE, SIG_IGN);
}

void lyn_rt_shutdown(void) {
    fflush(stdout);
    fflush(stderr);
}

int64_t lyn_rt_argc(void) { return g_argc > 1 ? g_argc - 1 : 0; }

char *lyn_rt_argv(int64_t i) {
    int64_t idx = i + 1;
    if (idx < 0 || idx >= g_argc) return (char *)"";
    return g_argv[idx];
}

const char *lyn_rt_env(const char *k) { return getenv(k); }

/* ----------------------------------------------------------- strings ---- */
static uint64_t str_hash(const char *s, size_t n) {
    uint64_t h = 1469598103934665603ULL;
    for (size_t i = 0; i < n; i++) {
        h ^= (unsigned char)s[i];
        h *= 1099511628211ULL;
    }
    return h ? h : 1;
}

static void str_drop(void *self) { (void)self; }

LynStr *lyn_str_newn(const char *s, size_t n) {
    LynStr *r = (LynStr *)lyn_obj_new(sizeof(LynStr) + n + 1, str_drop);
    r->len = (int64_t)n;
    if (n) memcpy(r->data, s, n);
    r->data[n] = 0;
    r->hash = str_hash(r->data, n);
    return r;
}

LynStr *lyn_str_new(const char *s) { return lyn_str_newn(s, strlen(s)); }
LynStr *lyn_cstr_to_str(const char *s) { return lyn_str_new(s ? s : ""); }
LynStr *lyn_str_new_parts(const char *const *parts, int n) {
    size_t total = 0;
    for (int i = 0; i < n; i++) total += strlen(parts[i]);
    LynStr *r = (LynStr *)lyn_obj_new(sizeof(LynStr) + total + 1, str_drop);
    r->len = (int64_t)total;
    size_t off = 0;
    for (int i = 0; i < n; i++) {
        size_t len = strlen(parts[i]);
        memcpy(r->data + off, parts[i], len);
        off += len;
    }
    r->data[total] = 0;
    r->hash = str_hash(r->data, total);
    return r;
}
LynStr *lyn_str_empty(void) { return lyn_str_newn("", 0); }

LynStr *lyn_str_from_int(int64_t v) {
    char buf[32];
    int n = snprintf(buf, sizeof buf, "%lld", (long long)v);
    return lyn_str_newn(buf, (size_t)n);
}

LynStr *lyn_str_from_float(double v) {
    char buf[64];
    int n = snprintf(buf, sizeof buf, "%.6f", v);
    /* trim trailing zeros but keep at least one decimal */
    while (n > 2 && buf[n - 1] == '0' && buf[n - 2] != '.') buf[--n] = 0;
    return lyn_str_newn(buf, (size_t)n);
}

LynStr *lyn_str_from_bool(bool v) {
    return lyn_str_new(v ? "true" : "false");
}

LynStr *lyn_str_concat(LynStr *a, LynStr *b) {
    if (!a) a = lyn_str_empty();
    if (!b) b = lyn_str_empty();
    LynStr *r = (LynStr *)lyn_obj_new(sizeof(LynStr) + a->len + b->len + 1,
                                      str_drop);
    r->len = a->len + b->len;
    memcpy(r->data, a->data, (size_t)a->len);
    memcpy(r->data + a->len, b->data, (size_t)b->len);
    r->data[r->len] = 0;
    r->hash = str_hash(r->data, (size_t)r->len);
    return r;
}

LynStr *lyn_str_repeat(LynStr *a, int64_t n) {
    if (!a || n <= 0) return lyn_str_empty();
    size_t total = (size_t)a->len * (size_t)n;
    LynStr *r = (LynStr *)lyn_obj_new(sizeof(LynStr) + total + 1, str_drop);
    for (int64_t i = 0; i < n; i++)
        memcpy(r->data + (size_t)a->len * (size_t)i, a->data, (size_t)a->len);
    r->len = (int64_t)total;
    r->data[total] = 0;
    r->hash = str_hash(r->data, total);
    return r;
}

int64_t lyn_str_len(LynStr *s) { return s ? s->len : 0; }

LynStr *lyn_str_slice(LynStr *s, int64_t start, int64_t end) {
    if (!s) return lyn_str_empty();
    if (start < 0) start = 0;
    if (end > s->len) end = s->len;
    if (end < start) end = start;
    return lyn_str_newn(s->data + start, (size_t)(end - start));
}

LynStr *lyn_str_substr(LynStr *s, int64_t start, int64_t len) {
    return lyn_str_slice(s, start, start + len);
}

LynStr *lyn_str_char_at(LynStr *s, int64_t i) {
    if (!s || i < 0 || i >= s->len)
        lyn_panic("index", "string index out of bounds", __FILE__, __LINE__);
    return lyn_str_newn(s->data + i, 1);
}

LynStr *lyn_str_upper(LynStr *s) {
    if (!s) return lyn_str_empty();
    LynStr *r = lyn_str_newn(s->data, (size_t)s->len);
    for (int64_t i = 0; i < r->len; i++)
        r->data[i] = (char)toupper((unsigned char)r->data[i]);
    r->hash = str_hash(r->data, (size_t)r->len);
    return r;
}

LynStr *lyn_str_lower(LynStr *s) {
    if (!s) return lyn_str_empty();
    LynStr *r = lyn_str_newn(s->data, (size_t)s->len);
    for (int64_t i = 0; i < r->len; i++)
        r->data[i] = (char)tolower((unsigned char)r->data[i]);
    r->hash = str_hash(r->data, (size_t)r->len);
    return r;
}

LynStr *lyn_str_trim(LynStr *s) {
    if (!s) return lyn_str_empty();
    int64_t a = 0, b = s->len;
    while (a < b && isspace((unsigned char)s->data[a])) a++;
    while (b > a && isspace((unsigned char)s->data[b - 1])) b--;
    return lyn_str_newn(s->data + a, (size_t)(b - a));
}

LynStr *lyn_str_replace(LynStr *s, LynStr *from, LynStr *to) {
    if (!s) return lyn_str_empty();
    if (!from || from->len == 0) return lyn_str_newn(s->data, (size_t)s->len);
    if (!to) to = lyn_str_empty();
    size_t cap = (size_t)s->len + 16, n = 0;
    char *buf = (char *)malloc(cap);
    for (int64_t i = 0; i < s->len;) {
        if (i + from->len <= s->len &&
            memcmp(s->data + i, from->data, (size_t)from->len) == 0) {
            size_t need = n + (size_t)to->len + 1;
            if (need > cap) {
                cap = need * 2;
                buf = (char *)realloc(buf, cap);
            }
            memcpy(buf + n, to->data, (size_t)to->len);
            n += (size_t)to->len;
            i += from->len;
        } else {
            if (n + 2 > cap) {
                cap = (n + 2) * 2;
                buf = (char *)realloc(buf, cap);
            }
            buf[n++] = s->data[i++];
        }
    }
    LynStr *r = lyn_str_newn(buf, n);
    free(buf);
    return r;
}

bool lyn_str_eq(LynStr *a, LynStr *b) {
    if (a == b) return true;
    if (!a || !b) return false;
    if (a->hash != b->hash || a->len != b->len) return false;
    return memcmp(a->data, b->data, (size_t)a->len) == 0;
}

bool lyn_str_ne(LynStr *a, LynStr *b) { return !lyn_str_eq(a, b); }

int lyn_str_cmp(LynStr *a, LynStr *b) {
    if (!a) a = lyn_str_empty();
    if (!b) b = lyn_str_empty();
    int64_t n = a->len < b->len ? a->len : b->len;
    int c = memcmp(a->data, b->data, (size_t)n);
    if (c) return c < 0 ? -1 : 1;
    if (a->len == b->len) return 0;
    return a->len < b->len ? -1 : 1;
}

bool lyn_str_contains(LynStr *s, LynStr *needle) {
    if (!s || !needle) return false;
    if (needle->len == 0) return true;
    if (needle->len > s->len) return false;
    for (int64_t i = 0; i + needle->len <= s->len; i++)
        if (memcmp(s->data + i, needle->data, (size_t)needle->len) == 0)
            return true;
    return false;
}

int64_t lyn_str_index_of(LynStr *s, LynStr *needle) {
    if (!s || !needle) return -1;
    if (needle->len == 0) return 0;
    for (int64_t i = 0; i + needle->len <= s->len; i++)
        if (memcmp(s->data + i, needle->data, (size_t)needle->len) == 0)
            return i;
    return -1;
}

bool lyn_str_starts_with(LynStr *s, LynStr *p) {
    if (!s || !p || p->len > s->len) return false;
    return memcmp(s->data, p->data, (size_t)p->len) == 0;
}

bool lyn_str_ends_with(LynStr *s, LynStr *p) {
    if (!s || !p || p->len > s->len) return false;
    return memcmp(s->data + (s->len - p->len), p->data, (size_t)p->len) == 0;
}

int64_t lyn_str_to_int(LynStr *s) {
    if (!s) return 0;
    return (int64_t)strtoll(s->data, NULL, 10);
}

double lyn_str_to_float(LynStr *s) {
    if (!s) return 0;
    return strtod(s->data, NULL);
}

bool lyn_str_to_bool(LynStr *s) {
    if (!s) return false;
    return strcmp(s->data, "true") == 0 || strcmp(s->data, "1") == 0;
}

/* ------------------------------------------------------------- lists ---- */
static void list_drop(void *self) {
    LynList *l = (LynList *)self;
    if (l->tag == LYN_TAG_PTR)
        for (int64_t i = 0; i < l->len; i++)
            lyn_release_(l->items[i].as.p);
    free(l->items);
}

LynList *lyn_list_new(int tag) {
    LynList *l = (LynList *)lyn_obj_new(sizeof(LynList), list_drop);
    l->tag = tag;
    return l;
}

void lyn_list_reserve(LynList *l, int64_t cap) {
    if (cap <= l->cap) return;
    int64_t nc = l->cap ? l->cap * 2 : 8;
    if (nc < cap) nc = cap;
    l->items = (LynValue *)realloc(l->items, sizeof(LynValue) * (size_t)nc);
    if (!l->items) {
        fputs("lyn: out of memory\n", stderr);
        exit(4);
    }
    l->cap = nc;
}

void lyn_list_push(LynList *l, LynValue v) {
    lyn_list_reserve(l, l->len + 1);
    if (v.tag == LYN_TAG_PTR) lyn_retain_(v.as.p);
    l->items[l->len++] = v;
}

void lyn_list_insert(LynList *l, int64_t at, LynValue v) {
    if (at < 0) at = 0;
    if (at > l->len) at = l->len;
    lyn_list_reserve(l, l->len + 1);
    if (v.tag == LYN_TAG_PTR) lyn_retain_(v.as.p);
    memmove(l->items + at + 1, l->items + at,
            sizeof(LynValue) * (size_t)(l->len - at));
    l->items[at] = v;
    l->len++;
}

LynValue lyn_list_get(LynList *l, int64_t i) {
    if (!l || i < 0 || i >= l->len) {
        char msg[128];
        snprintf(msg, sizeof msg, "list index %lld out of bounds (len %lld)",
                 (long long)i, (long long)(l ? l->len : 0));
        lyn_panic("index", msg, __FILE__, __LINE__);
    }
    return l->items[i];
}

void lyn_list_set(LynList *l, int64_t i, LynValue v) {
    if (!l || i < 0 || i >= l->len) {
        char msg[128];
        snprintf(msg, sizeof msg, "list index %lld out of bounds (len %lld)",
                 (long long)i, (long long)(l ? l->len : 0));
        lyn_panic("index", msg, __FILE__, __LINE__);
    }
    if (v.tag == LYN_TAG_PTR) lyn_retain_(v.as.p);
    if (l->items[i].tag == LYN_TAG_PTR) lyn_release_(l->items[i].as.p);
    l->items[i] = v;
}

int64_t lyn_list_len(LynList *l) { return l ? l->len : 0; }
bool lyn_list_empty(LynList *l) { return !l || l->len == 0; }

void lyn_list_clear(LynList *l) {
    if (!l) return;
    if (l->tag == LYN_TAG_PTR)
        for (int64_t i = 0; i < l->len; i++) lyn_release_(l->items[i].as.p);
    l->len = 0;
}

LynValue lyn_list_pop(LynList *l) {
    if (!l || l->len == 0) return lyn_val_void();
    LynValue v = l->items[--l->len];
    return v;
}

LynList *lyn_list_clone(LynList *l) {
    LynList *r = lyn_list_new(l ? l->tag : LYN_TAG_VOID);
    if (l)
        for (int64_t i = 0; i < l->len; i++) lyn_list_push(r, l->items[i]);
    return r;
}

LynList *lyn_list_slice(LynList *l, int64_t start, int64_t end) {
    if (!l) return lyn_list_new(LYN_TAG_VOID);
    if (start < 0) start = 0;
    if (end > l->len) end = l->len;
    if (end < start) end = start;
    LynList *r = lyn_list_new(l->tag);
    for (int64_t i = start; i < end; i++) lyn_list_push(r, l->items[i]);
    return r;
}

int64_t lyn_list_index_of_ptr(LynList *l, void *p) {
    if (!l) return -1;
    for (int64_t i = 0; i < l->len; i++)
        if (l->items[i].tag == LYN_TAG_PTR && l->items[i].as.p == p) return i;
    return -1;
}

int64_t lyn_list_index_of_int(LynList *l, int64_t v) {
    if (!l) return -1;
    for (int64_t i = 0; i < l->len; i++)
        if (l->items[i].tag == LYN_TAG_INT && l->items[i].as.i == v) return i;
    return -1;
}

int64_t lyn_list_index_of_str(LynList *l, LynStr *s) {
    if (!l) return -1;
    for (int64_t i = 0; i < l->len; i++)
        if (l->items[i].tag == LYN_TAG_PTR &&
            lyn_str_eq((LynStr *)l->items[i].as.p, s))
            return i;
    return -1;
}

/* -------------------------------------------------------------- maps ---- */
static void map_drop(void *self) {
    LynMap *m = (LynMap *)self;
    for (int64_t i = 0; i < m->cap; i++) {
        if (m->entries[i].state != 1) continue;
        if (m->entries[i].key.tag == LYN_TAG_PTR)
            lyn_release_(m->entries[i].key.as.p);
        if (m->entries[i].val.tag == LYN_TAG_PTR)
            lyn_release_(m->entries[i].val.as.p);
    }
    free(m->entries);
}

static uint64_t val_hash(LynValue v) {
    switch (v.tag) {
        case LYN_TAG_INT: return (uint64_t)v.as.i * 1099511628211ULL;
        case LYN_TAG_BOOL: return v.as.b ? 0x9e3779b97f4a7c15ULL : 3;
        case LYN_TAG_PTR: return ((LynStr *)v.as.p)->hash;
        default: return 7;
    }
}

static bool val_eq(LynValue a, LynValue b) {
    if (a.tag != b.tag) return false;
    switch (a.tag) {
        case LYN_TAG_INT: return a.as.i == b.as.i;
        case LYN_TAG_BOOL: return a.as.b == b.as.b;
        case LYN_TAG_FLOAT: return a.as.f == b.as.f;
        case LYN_TAG_PTR: return lyn_str_eq((LynStr *)a.as.p, (LynStr *)b.as.p);
        default: return true;
    }
}

LynMap *lyn_map_new(int ktag, int vtag) {
    LynMap *m = (LynMap *)lyn_obj_new(sizeof(LynMap), map_drop);
    m->ktag = ktag;
    m->vtag = vtag;
    m->cap = 16;
    m->entries = (LynMapEntry *)calloc((size_t)m->cap, sizeof(LynMapEntry));
    return m;
}

static void map_grow(LynMap *m) {
    int64_t oc = m->cap;
    LynMapEntry *old = m->entries;
    m->cap = oc * 2;
    m->entries = (LynMapEntry *)calloc((size_t)m->cap, sizeof(LynMapEntry));
    m->used = 0;
    for (int64_t i = 0; i < oc; i++) {
        if (old[i].state != 1) continue;
        uint64_t h = val_hash(old[i].key) & (uint64_t)(m->cap - 1);
        while (m->entries[h].state == 1) h = (h + 1) & (uint64_t)(m->cap - 1);
        m->entries[h] = old[i];
        m->used++;
    }
    free(old);
}

static LynMapEntry *map_slot(LynMap *m, LynValue k, bool create) {
    if ((m->used + 1) * 4 >= m->cap * 3) map_grow(m);
    uint64_t mask = (uint64_t)(m->cap - 1);
    uint64_t h = val_hash(k) & mask;
    LynMapEntry *tomb = NULL;
    for (;;) {
        LynMapEntry *e = &m->entries[h];
        if (e->state == 0) {
            if (!create) return NULL;
            return tomb ? tomb : e;
        }
        if (e->state == 2) {
            if (!tomb) tomb = e;
        } else if (val_eq(e->key, k)) {
            return e;
        }
        h = (h + 1) & mask;
    }
}

void lyn_map_set(LynMap *m, LynValue k, LynValue v) {
    LynMapEntry *e = map_slot(m, k, true);
    if (e->state == 1) {
        if (e->val.tag == LYN_TAG_PTR) lyn_release_(e->val.as.p);
        if (v.tag == LYN_TAG_PTR) lyn_retain_(v.as.p);
        e->val = v;
        return;
    }
    if (k.tag == LYN_TAG_PTR) lyn_retain_(k.as.p);
    if (v.tag == LYN_TAG_PTR) lyn_retain_(v.as.p);
    e->key = k;
    e->val = v;
    e->state = 1;
    m->used++;
    m->len++;
}

LynValue lyn_map_get(LynMap *m, LynValue k) {
    if (!m) return lyn_val_void();
    LynMapEntry *e = map_slot(m, k, false);
    if (!e || e->state != 1) return lyn_val_void();
    return e->val;
}

bool lyn_map_has(LynMap *m, LynValue k) {
    if (!m) return false;
    LynMapEntry *e = map_slot(m, k, false);
    return e && e->state == 1;
}

bool lyn_map_del(LynMap *m, LynValue k) {
    if (!m) return false;
    LynMapEntry *e = map_slot(m, k, false);
    if (!e || e->state != 1) return false;
    if (e->key.tag == LYN_TAG_PTR) lyn_release_(e->key.as.p);
    if (e->val.tag == LYN_TAG_PTR) lyn_release_(e->val.as.p);
    e->state = 2;
    m->len--;
    return true;
}

int64_t lyn_map_len(LynMap *m) { return m ? m->len : 0; }

LynList *lyn_map_keys(LynMap *m) {
    LynList *l = lyn_list_new(m ? m->ktag : LYN_TAG_VOID);
    if (m)
        for (int64_t i = 0; i < m->cap; i++)
            if (m->entries[i].state == 1)
                lyn_list_push(l, m->entries[i].key);
    return l;
}

LynList *lyn_map_values(LynMap *m) {
    LynList *l = lyn_list_new(m ? m->vtag : LYN_TAG_VOID);
    if (m)
        for (int64_t i = 0; i < m->cap; i++)
            if (m->entries[i].state == 1)
                lyn_list_push(l, m->entries[i].val);
    return l;
}

/* ------------------------------------------------------ option/result ---- */
static void opt_drop(void *self) {
    LynOpt *o = (LynOpt *)self;
    if (o->is_some && o->v.tag == LYN_TAG_PTR) lyn_release_(o->v.as.p);
}

LynOpt *lyn_opt_some(LynValue v) {
    LynOpt *o = (LynOpt *)lyn_obj_new(sizeof(LynOpt), opt_drop);
    o->is_some = 1;
    o->v = v;
    if (v.tag == LYN_TAG_PTR) lyn_retain_(v.as.p);
    return o;
}

LynOpt *lyn_opt_none(void) {
    LynOpt *o = (LynOpt *)lyn_obj_new(sizeof(LynOpt), opt_drop);
    return o;
}

bool lyn_opt_is_some(LynOpt *o) { return o && o->is_some; }
bool lyn_opt_is_none(LynOpt *o) { return !o || !o->is_some; }

LynValue lyn_opt_get(LynOpt *o) {
    if (!o || !o->is_some)
        lyn_panic("unwrap", "unwrap() on none", __FILE__, __LINE__);
    return o->v;
}

LynValue lyn_opt_or(LynOpt *o, LynValue fallback) {
    return (o && o->is_some) ? o->v : fallback;
}

static void res_drop(void *self) {
    LynRes *r = (LynRes *)self;
    if (r->is_ok && r->v.tag == LYN_TAG_PTR) lyn_release_(r->v.as.p);
    lyn_release_(r->err);
}

LynRes *lyn_res_ok(LynValue v) {
    LynRes *r = (LynRes *)lyn_obj_new(sizeof(LynRes), res_drop);
    r->is_ok = 1;
    r->v = v;
    if (v.tag == LYN_TAG_PTR) lyn_retain_(v.as.p);
    return r;
}

LynRes *lyn_res_err(LynStr *msg) {
    LynRes *r = (LynRes *)lyn_obj_new(sizeof(LynRes), res_drop);
    r->is_ok = 0;
    r->err = LYN_RETAIN(msg ? msg : lyn_str_empty());
    return r;
}
LynRes *lyn_res_err_owned(LynStr *msg) {
    LynRes *r = (LynRes *)lyn_obj_new(sizeof(LynRes), res_drop);
    r->is_ok = 0;
    r->err = msg ? msg : lyn_str_empty();
    return r;
}

bool lyn_res_is_ok(LynRes *r) { return r && r->is_ok; }
bool lyn_res_is_err(LynRes *r) { return !r || !r->is_ok; }

LynValue lyn_res_get(LynRes *r) {
    if (!r || !r->is_ok) {
        const char *m = (r && r->err) ? r->err->data : "error";
        lyn_panic("unwrap", m, __FILE__, __LINE__);
    }
    return r->v;
}

LynStr *lyn_res_error(LynRes *r) {
    if (!r) return lyn_str_empty();
    return r->err ? r->err : lyn_str_empty();
}

LynValue lyn_res_or(LynRes *r, LynValue fallback) {
    return (r && r->is_ok) ? r->v : fallback;
}

LynRes *lyn_res_propagate(LynRes *r) {
    return lyn_res_err(lyn_res_error(r));
}

/* ----------------------------------------------------------- printing ---- */
void lyn_print_str(LynStr *s) { fwrite(s ? s->data : "", 1, s ? (size_t)s->len : 0, stdout); }
void lyn_print_int(int64_t v) { printf("%lld", (long long)v); }
void lyn_print_float(double v) {
    char buf[64];
    int n = snprintf(buf, sizeof buf, "%.6f", v);
    while (n > 2 && buf[n - 1] == '0' && buf[n - 2] != '.') buf[--n] = 0;
    fwrite(buf, 1, (size_t)n, stdout);
}
void lyn_print_bool(bool v) { fputs(v ? "true" : "false", stdout); }

void lyn_println_str(LynStr *s) {
    lyn_print_str(s);
    fputc('\n', stdout);
}
void lyn_println_int(int64_t v) {
    lyn_print_int(v);
    fputc('\n', stdout);
}
void lyn_println_float(double v) {
    lyn_print_float(v);
    fputc('\n', stdout);
}
void lyn_println_bool(bool v) {
    lyn_print_bool(v);
    fputc('\n', stdout);
}
void lyn_println_void(void) { fputc('\n', stdout); }
void lyn_eprintln_str(LynStr *s) {
    fwrite(s ? s->data : "", 1, s ? (size_t)s->len : 0, stderr);
    fputc('\n', stderr);
}
void lyn_fflush_all(void) {
    fflush(stdout);
    fflush(stderr);
}

/* ------------------------------------------------------ string builder --- */
LynSb *lyn_sb_new(void) {
    LynSb *sb = (LynSb *)calloc(1, sizeof(LynSb));
    sb->cap = 64;
    sb->buf = (char *)malloc(sb->cap);
    sb->buf[0] = 0;
    return sb;
}

static void sb_need(LynSb *sb, size_t n) {
    if (sb->len + n + 1 <= sb->cap) return;
    while (sb->len + n + 1 > sb->cap) sb->cap *= 2;
    sb->buf = (char *)realloc(sb->buf, sb->cap);
}

void lyn_sb_put_c(LynSb *sb, const char *s) {
    if (!sb || !s) return;
    size_t n = strlen(s);
    sb_need(sb, n);
    memcpy(sb->buf + sb->len, s, n);
    sb->len += n;
    sb->buf[sb->len] = 0;
}

void lyn_sb_put_s(LynSb *sb, LynStr *owned) {
    if (!sb) return;
    if (owned) {
        sb_need(sb, (size_t)owned->len);
        memcpy(sb->buf + sb->len, owned->data, (size_t)owned->len);
        sb->len += (size_t)owned->len;
        sb->buf[sb->len] = 0;
        lyn_release_(owned);
    }
}

void lyn_sb_put_i(LynSb *sb, int64_t v) {
    char tmp[32];
    int n = snprintf(tmp, sizeof tmp, "%lld", (long long)v);
    sb_need(sb, (size_t)n);
    memcpy(sb->buf + sb->len, tmp, (size_t)n);
    sb->len += (size_t)n;
    sb->buf[sb->len] = 0;
}

void lyn_sb_put_f(LynSb *sb, double v) {
    char tmp[64];
    int n = snprintf(tmp, sizeof tmp, "%.6f", v);
    while (n > 2 && tmp[n - 1] == '0' && tmp[n - 2] != '.') tmp[--n] = 0;
    sb_need(sb, (size_t)n);
    memcpy(sb->buf + sb->len, tmp, (size_t)n);
    sb->len += (size_t)n;
    sb->buf[sb->len] = 0;
}

void lyn_sb_put_b(LynSb *sb, bool v) {
    const char *t = v ? "true" : "false";
    size_t n = strlen(t);
    sb_need(sb, n);
    memcpy(sb->buf + sb->len, t, n);
    sb->len += n;
    sb->buf[sb->len] = 0;
}

LynStr *lyn_sb_finish(LynSb *sb) {
    if (!sb) return lyn_str_empty();
    LynStr *r = lyn_str_newn(sb->buf, sb->len);
    free(sb->buf);
    free(sb);
    return r;
}

/* ----------------------------------------------------- safe arithmetic --- */
int64_t lyn_div_i(int64_t a, int64_t b, const char *file, int line) {
    if (b == 0) lyn_panic("division_by_zero", "integer division by zero", file, line);
    return a / b;
}

int64_t lyn_mod_i(int64_t a, int64_t b, const char *file, int line) {
    if (b == 0) lyn_panic("division_by_zero", "integer modulo by zero", file, line);
    return a % b;
}

/* -------------------------------------------------------- higher order --- */
static bool val_truthy(LynValue v) {
    switch (v.tag) {
        case LYN_TAG_BOOL: return v.as.b;
        case LYN_TAG_INT: return v.as.i != 0;
        case LYN_TAG_PTR: return v.as.p != NULL;
        default: return false;
    }
}

LynList *lyn_filter(LynList *l, LynFn f) {
    LynList *out = lyn_list_new(l ? l->tag : LYN_TAG_VOID);
    if (!l) return out;
    LynFn1 fn = f.f.fn1;
    for (int64_t i = 0; i < l->len; i++) {
        LynValue v = l->items[i];
        lyn_retain_(v.tag == LYN_TAG_PTR ? v.as.p : NULL);
        if (val_truthy(fn(f.env, v))) lyn_list_push(out, v);
        if (v.tag == LYN_TAG_PTR) lyn_release_(v.as.p);
    }
    return out;
}

LynList *lyn_map(LynList *l, LynFn f) {
    LynList *out = lyn_list_new(LYN_TAG_VOID);
    if (!l) return out;
    LynFn1 fn = f.f.fn1;
    for (int64_t i = 0; i < l->len; i++) {
        LynValue r = fn(f.env, l->items[i]);
        if (i == 0) out->tag = r.tag;
        if (r.tag == LYN_TAG_PTR) {
            lyn_list_push(out, r);
            lyn_release_(r.as.p);
        } else {
            lyn_list_push(out, r);
        }
    }
    return out;
}

LynValue lyn_reduce(LynList *l, LynValue init, LynFn f) {
    LynValue acc = init;
    if (init.tag == LYN_TAG_PTR) lyn_retain_(init.as.p);
    if (!l) return acc;
    LynFn2 fn = f.f.fn2;
    for (int64_t i = 0; i < l->len; i++) {
        LynValue r = fn(f.env, acc, l->items[i]);
        if (r.tag == LYN_TAG_PTR) lyn_retain_(r.as.p);
        if (acc.tag == LYN_TAG_PTR) lyn_release_(acc.as.p);
        acc = r;
    }
    return acc;
}

void lyn_for_each(LynList *l, LynFn f) {
    if (!l) return;
    LynFn1 fn = f.f.fn1;
    for (int64_t i = 0; i < l->len; i++) {
        LynValue v = l->items[i];
        LynValue r = fn(f.env, v);
        if (r.tag == LYN_TAG_PTR) lyn_release_(r.as.p);
    }
}

bool lyn_any(LynList *l, LynFn f) {
    if (!l) return false;
    LynFn1 fn = f.f.fn1;
    for (int64_t i = 0; i < l->len; i++)
        if (val_truthy(fn(f.env, l->items[i]))) return true;
    return false;
}

bool lyn_all(LynList *l, LynFn f) {
    if (!l) return true;
    LynFn1 fn = f.f.fn1;
    for (int64_t i = 0; i < l->len; i++)
        if (!val_truthy(fn(f.env, l->items[i]))) return false;
    return true;
}

int64_t lyn_sum_int(LynList *l) {
    int64_t s = 0;
    if (!l) return 0;
    for (int64_t i = 0; i < l->len; i++)
        if (l->items[i].tag == LYN_TAG_INT) s += l->items[i].as.i;
    return s;
}

double lyn_sum_float(LynList *l) {
    double s = 0;
    if (!l) return 0;
    for (int64_t i = 0; i < l->len; i++) {
        if (l->items[i].tag == LYN_TAG_FLOAT) s += l->items[i].as.f;
        else if (l->items[i].tag == LYN_TAG_INT) s += (double)l->items[i].as.i;
    }
    return s;
}

LynList *lyn_sort_by(LynList *l, LynFn f) {
    LynList *out = lyn_list_clone(l);
    if (!out || out->len < 2) return out;
    LynFn1 fn = f.f.fn1;
    for (int64_t i = 1; i < out->len; i++) {
        LynValue key = out->items[i];
        lyn_retain_(key.tag == LYN_TAG_PTR ? key.as.p : NULL);
        LynValue kv = fn(f.env, key);
        int64_t j = i - 1;
        while (j >= 0) {
            LynValue pv = fn(f.env, out->items[j]);
            bool greater = false;
            if (kv.tag == LYN_TAG_INT && pv.tag == LYN_TAG_INT)
                greater = pv.as.i > kv.as.i;
            else if (kv.tag == LYN_TAG_FLOAT && pv.tag == LYN_TAG_FLOAT)
                greater = pv.as.f > kv.as.f;
            else if (kv.tag == LYN_TAG_INT && pv.tag == LYN_TAG_FLOAT)
                greater = pv.as.f > (double)kv.as.i;
            else if (kv.tag == LYN_TAG_FLOAT && pv.tag == LYN_TAG_INT)
                greater = (double)pv.as.i > kv.as.f;
            if (!greater) break;
            out->items[j + 1] = out->items[j];
            j--;
        }
        out->items[j + 1] = key;
    }
    return out;
}

LynStr *lyn_join(LynList *l, LynStr *sep) { return lyn_str_join_list(l, sep); }

LynStr *lyn_str_join_list(LynList *l, LynStr *sep) {
    if (!sep) sep = lyn_str_empty();
    size_t cap = 64, n = 0;
    char *buf = (char *)malloc(cap);
    buf[0] = 0;
    if (l) {
        for (int64_t i = 0; i < l->len; i++) {
            LynStr *piece = NULL;
            if (l->items[i].tag == LYN_TAG_PTR)
                piece = (LynStr *)l->items[i].as.p;
            else if (l->items[i].tag == LYN_TAG_INT)
                piece = lyn_str_from_int(l->items[i].as.i);
            size_t plen = piece ? (size_t)piece->len : 0;
            size_t need = n + plen + (size_t)sep->len + 2;
            if (need > cap) {
                cap = need * 2;
                buf = (char *)realloc(buf, cap);
            }
            if (i && sep->len) {
                memcpy(buf + n, sep->data, (size_t)sep->len);
                n += (size_t)sep->len;
            }
            if (plen) {
                memcpy(buf + n, piece->data, plen);
                n += plen;
            }
            if (l->items[i].tag == LYN_TAG_INT) lyn_release_(piece);
        }
    }
    LynStr *r = lyn_str_newn(buf, n);
    free(buf);
    return r;
}

LynList *lyn_str_split(LynStr *s, LynStr *sep) {
    LynList *l = lyn_list_new(LYN_TAG_PTR);
    if (!s) return l;
    if (!sep || sep->len == 0) {
        LynStr *piece = lyn_str_newn(s->data, (size_t)s->len);
        lyn_list_push(l, lyn_val_ptr(piece));
        lyn_release_(piece);
        return l;
    }
    int64_t start = 0;
    for (int64_t i = 0; i + sep->len <= s->len;) {
        if (memcmp(s->data + i, sep->data, (size_t)sep->len) == 0) {
            LynStr *piece = lyn_str_newn(s->data + start, (size_t)(i - start));
            lyn_list_push(l, lyn_val_ptr(piece));
            lyn_release_(piece);
            i += sep->len;
            start = i;
        } else {
            i++;
        }
    }
    LynStr *tail = lyn_str_newn(s->data + start, (size_t)(s->len - start));
    lyn_list_push(l, lyn_val_ptr(tail));
    lyn_release_(tail);
    return l;
}

int64_t lyn_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

LynList *lyn_range(int64_t a, int64_t b) {
    LynList *l = lyn_list_new(LYN_TAG_INT);
    for (int64_t i = a; i < b; i++) lyn_list_push(l, lyn_val_int(i));
    return l;
}
