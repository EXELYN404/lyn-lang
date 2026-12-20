/* rt_json.c — Lyn JSON engine: parse, encode, path access. */
#include "lyn_runtime.h"

#include <math.h>

static void json_drop(void *self) {
    LynJson *j = (LynJson *)self;
    if (j->kind == 4) lyn_release_(j->as.s);
    if (j->kind == 5) lyn_release_(j->as.l);
    if (j->kind == 6) lyn_release_(j->as.m);
}

static LynJson *jnew(int kind) {
    LynJson *j = (LynJson *)lyn_obj_new(sizeof(LynJson), json_drop);
    j->kind = kind;
    return j;
}

LynJson *lyn_json_null(void) { return jnew(0); }

LynJson *lyn_json_bool(bool v) {
    LynJson *j = jnew(1);
    j->as.b = v;
    return j;
}

LynJson *lyn_json_int(int64_t v) {
    LynJson *j = jnew(2);
    j->as.i = v;
    return j;
}

LynJson *lyn_json_float(double v) {
    LynJson *j = jnew(3);
    j->as.f = v;
    return j;
}

LynJson *lyn_json_str(LynStr *s) {
    LynJson *j = jnew(4);
    j->as.s = LYN_RETAIN(s ? s : lyn_str_empty());
    return j;
}

LynJson *lyn_json_list(void) {
    LynJson *j = jnew(5);
    j->as.l = lyn_list_new(LYN_TAG_PTR);
    return j;
}

LynJson *lyn_json_obj(void) {
    LynJson *j = jnew(6);
    j->as.m = lyn_map_new(LYN_TAG_PTR, LYN_TAG_PTR);
    return j;
}

const char *lyn_json_kind(LynJson *j) {
    if (!j) return "null";
    switch (j->kind) {
        case 0: return "null";
        case 1: return "bool";
        case 2: return "int";
        case 3: return "float";
        case 4: return "str";
        case 5: return "list";
        default: return "object";
    }
}

/* ------------------------------------------------------------- encode ---- */
typedef struct JEnc {
    char *buf;
    size_t len, cap;
} JEnc;

static void enc_need(JEnc *e, size_t n) {
    if (e->len + n + 1 > e->cap) {
        while (e->len + n + 1 > e->cap) e->cap = e->cap ? e->cap * 2 : 256;
        e->buf = (char *)realloc(e->buf, e->cap);
    }
}

static void enc_raw(JEnc *e, const char *s, size_t n) {
    enc_need(e, n);
    memcpy(e->buf + e->len, s, n);
    e->len += n;
    e->buf[e->len] = 0;
}

static void enc_cstr(JEnc *e, const char *s) { enc_raw(e, s, strlen(s)); }

static void enc_escaped(JEnc *e, const char *s, size_t n) {
    enc_need(e, n * 6 + 2);
    e->buf[e->len++] = '"';
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        switch (c) {
            case '"': enc_raw(e, "\\\"", 2); break;
            case '\\': enc_raw(e, "\\\\", 2); break;
            case '\n': enc_raw(e, "\\n", 2); break;
            case '\r': enc_raw(e, "\\r", 2); break;
            case '\t': enc_raw(e, "\\t", 2); break;
            case '\b': enc_raw(e, "\\b", 2); break;
            case '\f': enc_raw(e, "\\f", 2); break;
            default:
                if (c < 0x20) {
                    char tmp[8];
                    snprintf(tmp, sizeof tmp, "\\u%04x", c);
                    enc_raw(e, tmp, strlen(tmp));
                } else {
                    e->buf[e->len++] = (char)c;
                }
        }
    }
    e->buf[e->len++] = '"';
    e->buf[e->len] = 0;
}

static void enc_json(JEnc *e, LynJson *j) {
    if (!j) {
        enc_cstr(e, "null");
        return;
    }
    switch (j->kind) {
        case 0: enc_cstr(e, "null"); break;
        case 1: enc_cstr(e, j->as.b ? "true" : "false"); break;
        case 2: {
            char tmp[32];
            snprintf(tmp, sizeof tmp, "%lld", (long long)j->as.i);
            enc_cstr(e, tmp);
            break;
        }
        case 3: {
            char tmp[64];
            double d = j->as.f;
            if (isfinite(d) && d == (double)(int64_t)d && fabs(d) < 1e15)
                snprintf(tmp, sizeof tmp, "%.1f", d);
            else
                snprintf(tmp, sizeof tmp, "%.17g", d);
            enc_cstr(e, tmp);
            break;
        }
        case 4:
            enc_escaped(e, j->as.s ? j->as.s->data : "", j->as.s ? (size_t)j->as.s->len : 0);
            break;
        case 5: {
            enc_cstr(e, "[");
            for (int64_t i = 0; i < j->as.l->len; i++) {
                if (i) enc_cstr(e, ",");
                enc_json(e, (LynJson *)j->as.l->items[i].as.p);
            }
            enc_cstr(e, "]");
            break;
        }
        default: {
            enc_cstr(e, "{");
            int first = 1;
            LynMap *m = j->as.m;
            for (int64_t i = 0; i < m->cap; i++) {
                if (m->entries[i].state != 1) continue;
                if (!first) enc_cstr(e, ",");
                first = 0;
                LynStr *k = (LynStr *)m->entries[i].key.as.p;
                enc_escaped(e, k->data, (size_t)k->len);
                enc_cstr(e, ":");
                enc_json(e, (LynJson *)m->entries[i].val.as.p);
            }
            enc_cstr(e, "}");
        }
    }
}

LynStr *lyn_json_encode(LynJson *j) {
    JEnc e = {0};
    enc_need(&e, 8);
    enc_json(&e, j);
    LynStr *s = lyn_str_newn(e.buf ? e.buf : "", e.len);
    free(e.buf);
    return s;
}

/* ------------------------------------------------------------- decode ---- */
typedef struct JP {
    const char *s;
    size_t i, n;
    char err[160];
    int failed;
} JP;

static void jp_fail(JP *p, const char *msg) {
    if (p->failed) return;
    p->failed = 1;
    snprintf(p->err, sizeof p->err, "%s at offset %zu", msg, p->i);
}

static void jp_ws(JP *p) {
    while (p->i < p->n) {
        char c = p->s[p->i];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') p->i++;
        else break;
    }
}

static LynJson *jp_value(JP *p, int depth);

static int jp_hex4(JP *p) {
    if (p->i + 4 > p->n) {
        jp_fail(p, "truncated \\u escape");
        return 0;
    }
    int v = 0;
    for (int k = 0; k < 4; k++) {
        char c = p->s[p->i++];
        v <<= 4;
        if (c >= '0' && c <= '9') v |= c - '0';
        else if (c >= 'a' && c <= 'f') v |= c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') v |= c - 'A' + 10;
        else {
            jp_fail(p, "bad hex digit in \\u escape");
            return 0;
        }
    }
    return v;
}

static void utf8_put(char *buf, size_t *n, unsigned cp) {
    if (cp < 0x80) {
        buf[(*n)++] = (char)cp;
    } else if (cp < 0x800) {
        buf[(*n)++] = (char)(0xC0 | (cp >> 6));
        buf[(*n)++] = (char)(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        buf[(*n)++] = (char)(0xE0 | (cp >> 12));
        buf[(*n)++] = (char)(0x80 | ((cp >> 6) & 0x3F));
        buf[(*n)++] = (char)(0x80 | (cp & 0x3F));
    } else {
        buf[(*n)++] = (char)(0xF0 | (cp >> 18));
        buf[(*n)++] = (char)(0x80 | ((cp >> 12) & 0x3F));
        buf[(*n)++] = (char)(0x80 | ((cp >> 6) & 0x3F));
        buf[(*n)++] = (char)(0x80 | (cp & 0x3F));
    }
}

static LynJson *jp_string(JP *p) {
    p->i++; /* opening quote */
    size_t cap = 32, n = 0;
    char *buf = (char *)malloc(cap);
    while (p->i < p->n) {
        char c = p->s[p->i++];
        if (c == '"') {
            LynStr *tmp = lyn_str_newn(buf, n);
            LynJson *j = lyn_json_str(tmp);
            lyn_release_(tmp);
            free(buf);
            return j;
        }
        if (n + 8 > cap) {
            cap *= 2;
            buf = (char *)realloc(buf, cap);
        }
        if (c == '\\') {
            if (p->i >= p->n) break;
            char e = p->s[p->i++];
            switch (e) {
                case '"': buf[n++] = '"'; break;
                case '\\': buf[n++] = '\\'; break;
                case '/': buf[n++] = '/'; break;
                case 'b': buf[n++] = '\b'; break;
                case 'f': buf[n++] = '\f'; break;
                case 'n': buf[n++] = '\n'; break;
                case 'r': buf[n++] = '\r'; break;
                case 't': buf[n++] = '\t'; break;
                case 'u': {
                    unsigned cp = (unsigned)jp_hex4(p);
                    if (cp >= 0xD800 && cp <= 0xDBFF && p->i + 6 <= p->n &&
                        p->s[p->i] == '\\' && p->s[p->i + 1] == 'u') {
                        p->i += 2;
                        unsigned lo = (unsigned)jp_hex4(p);
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    }
                    utf8_put(buf, &n, cp);
                    break;
                }
                default:
                    jp_fail(p, "bad escape");
                    free(buf);
                    return NULL;
            }
        } else {
            buf[n++] = c;
        }
    }
    jp_fail(p, "unterminated string");
    free(buf);
    return NULL;
}

static LynJson *jp_number(JP *p) {
    size_t start = p->i;
    int is_float = 0;
    if (p->i < p->n && (p->s[p->i] == '-' || p->s[p->i] == '+')) p->i++;
    while (p->i < p->n) {
        char c = p->s[p->i];
        if (c >= '0' && c <= '9') {
            p->i++;
        } else if (c == '.' || c == 'e' || c == 'E' || c == '+' || c == '-') {
            if (c == '.' || c == 'e' || c == 'E') is_float = 1;
            p->i++;
        } else {
            break;
        }
    }
    if (p->i == start) {
        jp_fail(p, "bad number");
        return NULL;
    }
    char tmp[64];
    size_t len = p->i - start;
    if (len >= sizeof tmp) len = sizeof tmp - 1;
    memcpy(tmp, p->s + start, len);
    tmp[len] = 0;
    if (is_float) return lyn_json_float(strtod(tmp, NULL));
    return lyn_json_int((int64_t)strtoll(tmp, NULL, 10));
}

static LynJson *jp_value(JP *p, int depth) {
    if (depth > 64) {
        jp_fail(p, "nesting too deep");
        return NULL;
    }
    jp_ws(p);
    if (p->i >= p->n) {
        jp_fail(p, "unexpected end of input");
        return NULL;
    }
    char c = p->s[p->i];
    if (c == '{') {
        p->i++;
        LynJson *j = lyn_json_obj();
        jp_ws(p);
        if (p->i < p->n && p->s[p->i] == '}') {
            p->i++;
            return j;
        }
        for (;;) {
            jp_ws(p);
            if (p->i >= p->n || p->s[p->i] != '"') {
                jp_fail(p, "expected object key");
                lyn_release_(j);
                return NULL;
            }
            LynJson *k = jp_string(p);
            if (!k) {
                lyn_release_(j);
                return NULL;
            }
            jp_ws(p);
            if (p->i >= p->n || p->s[p->i] != ':') {
                jp_fail(p, "expected ':'");
                lyn_release_(k);
                lyn_release_(j);
                return NULL;
            }
            p->i++;
            LynJson *v = jp_value(p, depth + 1);
            if (!v) {
                lyn_release_(k);
                lyn_release_(j);
                return NULL;
            }
            lyn_json_set_key(j, k->as.s, v);
            lyn_release_(k);
            lyn_release_(v);
            jp_ws(p);
            if (p->i < p->n && p->s[p->i] == ',') {
                p->i++;
                continue;
            }
            if (p->i < p->n && p->s[p->i] == '}') {
                p->i++;
                return j;
            }
            jp_fail(p, "expected ',' or '}'");
            lyn_release_(j);
            return NULL;
        }
    }
    if (c == '[') {
        p->i++;
        LynJson *j = lyn_json_list();
        jp_ws(p);
        if (p->i < p->n && p->s[p->i] == ']') {
            p->i++;
            return j;
        }
        for (;;) {
            LynJson *v = jp_value(p, depth + 1);
            if (!v) {
                lyn_release_(j);
                return NULL;
            }
            lyn_json_append(j, v);
            lyn_release_(v);
            jp_ws(p);
            if (p->i < p->n && p->s[p->i] == ',') {
                p->i++;
                continue;
            }
            if (p->i < p->n && p->s[p->i] == ']') {
                p->i++;
                return j;
            }
            jp_fail(p, "expected ',' or ']'");
            lyn_release_(j);
            return NULL;
        }
    }
    if (c == '"') return jp_string(p);
    if (c == 't' && p->i + 4 <= p->n && memcmp(p->s + p->i, "true", 4) == 0) {
        p->i += 4;
        return lyn_json_bool(true);
    }
    if (c == 'f' && p->i + 5 <= p->n && memcmp(p->s + p->i, "false", 5) == 0) {
        p->i += 5;
        return lyn_json_bool(false);
    }
    if (c == 'n' && p->i + 4 <= p->n && memcmp(p->s + p->i, "null", 4) == 0) {
        p->i += 4;
        return lyn_json_null();
    }
    return jp_number(p);
}

LynRes *lyn_json_decode(LynStr *s) {
    JP p;
    memset(&p, 0, sizeof p);
    if (!s) return lyn_res_err_owned(lyn_str_new("empty json"));
    p.s = s->data;
    p.n = (size_t)s->len;
    LynJson *j = jp_value(&p, 0);
    if (!j) return lyn_res_err_owned(lyn_str_new(p.err[0] ? p.err : "invalid json"));
    jp_ws(&p);
    if (p.i != p.n) {
        lyn_release_(j);
        char msg[200];
        snprintf(msg, sizeof msg, "trailing characters at offset %zu", p.i);
        return lyn_res_err_owned(lyn_str_new(msg));
    }
    LynRes *r = lyn_res_ok(lyn_val_ptr(j));
    lyn_release_(j);
    return r;
}

LynJson *lyn_json_parse_or(LynStr *s, LynJson *fallback) {
    LynRes *r = lyn_json_decode(s);
    if (lyn_res_is_ok(r)) {
        /* res_drop releases the payload, so the returned value needs its own ref */
        LynJson *j = LYN_RETAIN((LynJson *)lyn_res_get(r).as.p);
        lyn_release_(r);
        return j;
    }
    lyn_release_(r);
    return LYN_RETAIN(fallback);
}

/* -------------------------------------------------------------- access --- */
LynJson *lyn_json_get_key(LynJson *j, LynStr *k) {
    if (!j || j->kind != 6) return NULL;
    LynValue v = lyn_map_get(j->as.m, lyn_val_ptr(k));
    return v.tag == LYN_TAG_PTR ? (LynJson *)v.as.p : NULL;
}

LynJson *lyn_json_path(LynJson *j, const char *path) {
    if (!j) return NULL;
    if (!path || !*path) return j;
    const char *seg = path;
    while (*seg && j) {
        const char *dot = strchr(seg, '.');
        size_t n = dot ? (size_t)(dot - seg) : strlen(seg);
        if (j->kind == 6) {
            LynStr *k = lyn_str_newn(seg, n);
            j = lyn_json_get_key(j, k);
            lyn_release_(k);
        } else if (j->kind == 5) {
            char tmp[32];
            if (n >= sizeof tmp) return NULL;
            memcpy(tmp, seg, n);
            tmp[n] = 0;
            long idx = strtol(tmp, NULL, 10);
            if (idx < 0 || idx >= j->as.l->len) return NULL;
            LynValue v = j->as.l->items[idx];
            j = v.tag == LYN_TAG_PTR ? (LynJson *)v.as.p : NULL;
        } else {
            return NULL;
        }
        if (!dot) break;
        seg = dot + 1;
    }
    return j;
}

LynStr *lyn_json_path_str(LynJson *j, const char *path) {
    LynJson *v = lyn_json_path(j, path);
    if (!v) return lyn_str_empty();
    return lyn_json_to_str(v);
}

int64_t lyn_json_path_int(LynJson *j, const char *path) {
    LynJson *v = lyn_json_path(j, path);
    return v ? lyn_json_to_int(v) : 0;
}

bool lyn_json_path_bool(LynJson *j, const char *path) {
    LynJson *v = lyn_json_path(j, path);
    return v ? lyn_json_to_bool(v) : false;
}

LynList *lyn_json_path_list(LynJson *j, const char *path) {
    LynJson *v = lyn_json_path(j, path);
    if (v && v->kind == 5) return LYN_RETAIN(v->as.l);
    return lyn_list_new(LYN_TAG_PTR);
}

void lyn_json_set_key(LynJson *j, LynStr *k, LynJson *v) {
    if (!j || j->kind != 6) return;
    lyn_map_set(j->as.m, lyn_val_ptr(k), lyn_val_ptr(v));
}

void lyn_json_set_json(LynJson *j, LynStr *k, LynJson *v) { lyn_json_set_key(j, k, v); }

void lyn_json_set_str(LynJson *j, LynStr *k, LynStr *v) {
    LynJson *jv = lyn_json_str(v);
    lyn_json_set_key(j, k, jv);
    lyn_release_(jv);
}

void lyn_json_set_int(LynJson *j, LynStr *k, int64_t v) {
    LynJson *jv = lyn_json_int(v);
    lyn_json_set_key(j, k, jv);
    lyn_release_(jv);
}

void lyn_json_set_bool(LynJson *j, LynStr *k, bool v) {
    LynJson *jv = lyn_json_bool(v);
    lyn_json_set_key(j, k, jv);
    lyn_release_(jv);
}

void lyn_json_append(LynJson *j, LynJson *v) {
    if (!j || j->kind != 5) return;
    lyn_list_push(j->as.l, lyn_val_ptr(v));
}

int64_t lyn_json_len(LynJson *j) {
    if (!j) return 0;
    if (j->kind == 5) return j->as.l->len;
    if (j->kind == 6) return j->as.m->len;
    if (j->kind == 4) return j->as.s->len;
    return 0;
}

LynStr *lyn_json_to_str(LynJson *j) {
    if (!j) return lyn_str_empty();
    switch (j->kind) {
        case 0: return lyn_str_new("null");
        case 1: return lyn_str_from_bool(j->as.b);
        case 2: return lyn_str_from_int(j->as.i);
        case 3: return lyn_str_from_float(j->as.f);
        case 4: return LYN_RETAIN(j->as.s);
        default: return lyn_json_encode(j);
    }
}

int64_t lyn_json_to_int(LynJson *j) {
    if (!j) return 0;
    if (j->kind == 2) return j->as.i;
    if (j->kind == 3) return (int64_t)j->as.f;
    if (j->kind == 1) return j->as.b ? 1 : 0;
    if (j->kind == 4) return lyn_str_to_int(j->as.s);
    return 0;
}

bool lyn_json_to_bool(LynJson *j) {
    if (!j) return false;
    if (j->kind == 1) return j->as.b;
    if (j->kind == 2) return j->as.i != 0;
    if (j->kind == 4) return lyn_str_to_bool(j->as.s);
    return false;
}

LynJson *lyn_json_from_value(LynValue v) {
    switch (v.tag) {
        case LYN_TAG_INT: return lyn_json_int(v.as.i);
        case LYN_TAG_FLOAT: return lyn_json_float(v.as.f);
        case LYN_TAG_BOOL: return lyn_json_bool(v.as.b);
        case LYN_TAG_PTR: return LYN_RETAIN((LynJson *)v.as.p);
        default: return lyn_json_null();
    }
}

LynValue lyn_json_to_value(LynJson *j) {
    if (!j) return lyn_val_void();
    return lyn_val_ptr(LYN_RETAIN(j));
}

void lyn_json_put(LynJson *obj, const char *key, LynJson *owned_value) {
    if (!obj || obj->kind != 6) {
        lyn_release_(owned_value);
        return;
    }
    LynStr *k = lyn_str_new(key);
    lyn_map_set(obj->as.m, lyn_val_ptr(k), lyn_val_ptr(owned_value));
    lyn_release_(k);
    lyn_release_(owned_value);
}

LynJson *lyn_conv_any(LynValue v) {
    switch (v.tag) {
        case LYN_TAG_INT: return lyn_json_int(v.as.i);
        case LYN_TAG_FLOAT: return lyn_json_float(v.as.f);
        case LYN_TAG_BOOL: return lyn_json_bool(v.as.b);
        case LYN_TAG_PTR: return LYN_RETAIN((LynJson *)v.as.p);
        default: return lyn_json_null();
    }
}

LynJson *lyn_list_to_json(LynList *l, LynConv conv) {
    LynJson *arr = lyn_json_list();
    if (!l) return arr;
    for (int64_t i = 0; i < l->len; i++) {
        LynJson *item = conv ? conv(l->items[i]) : lyn_conv_any(l->items[i]);
        lyn_json_append(arr, item);
        lyn_release_(item);
    }
    return arr;
}

LynJson *lyn_map_to_json(LynMap *m, LynConv kconv, LynConv vconv) {
    LynJson *obj = lyn_json_obj();
    if (!m) return obj;
    for (int64_t i = 0; i < m->cap; i++) {
        if (m->entries[i].state != 1) continue;
        LynJson *kv = kconv ? kconv(m->entries[i].key)
                            : lyn_conv_any(m->entries[i].key);
        LynStr *key = lyn_json_to_str(kv);
        lyn_release_(kv);
        LynJson *vv = vconv ? vconv(m->entries[i].val)
                            : lyn_conv_any(m->entries[i].val);
        lyn_json_put(obj, key->data, vv);
        lyn_release_(key);
    }
    return obj;
}

LynJson *lyn_opt_to_json(LynOpt *o, LynConv conv) {
    if (!o || !o->is_some) return lyn_json_null();
    return conv ? conv(o->v) : lyn_conv_any(o->v);
}

LynJson *lyn_res_to_json(LynRes *r, LynConv conv) {
    LynJson *obj = lyn_json_obj();
    if (!r) return obj;
    lyn_json_put(obj, "ok", lyn_json_bool(r->is_ok));
    if (r->is_ok) {
        LynJson *v = conv ? conv(r->v) : lyn_conv_any(r->v);
        lyn_json_put(obj, "value", v);
    } else {
        LynJson *v = lyn_json_str(r->err);
        lyn_json_put(obj, "error", v);
    }
    return obj;
}

void lyn_print_json(void *json) {
    LynStr *s = lyn_json_encode((LynJson *)json);
    lyn_print_str(s);
    lyn_release_(s);
}

void lyn_println_json(void *json) {
    lyn_print_json(json);
    fputc('\n', stdout);
}

void lyn_print_list(LynList *l) {
    LynJson *j = lyn_json_list();
    if (l)
        for (int64_t i = 0; i < l->len; i++)
            lyn_json_append(j, lyn_json_from_value(l->items[i]));
    lyn_print_json(j);
    lyn_release_(j);
}

void lyn_println_list(LynList *l) {
    lyn_print_list(l);
    fputc('\n', stdout);
}
