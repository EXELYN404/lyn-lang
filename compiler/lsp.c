/* lsp.c — minimal Language Server Protocol implementation for Lyn.
 *
 * The server speaks LSP over stdio, parses and checks the open document with
 * the same front end as the compiler, and answers hover, definition,
 * document-symbol, and completion requests. It intentionally has no external
 * JSON dependency.
 */
#include "lyn.h"

#include <ctype.h>
#include <unistd.h>

/* --------------------------------------------------------------- JSON ---- */
typedef enum { J_NULL, J_BOOL, J_NUM, J_STR, J_ARR, J_OBJ } JKind;

typedef struct JVal {
    JKind kind;
    int b;
    double num;
    char *str;
    struct JVal **items;
    char **keys;
    int n;
} JVal;

typedef struct {
    const char *s;
    size_t i, n;
} JP;

static void *jalloc(size_t n) {
    void *p = calloc(1, n);
    if (!p) { fputs("lyn lsp: out of memory\n", stderr); exit(1); }
    return p;
}

static void jskip(JP *p) {
    while (p->i < p->n && (p->s[p->i] == ' ' || p->s[p->i] == '\t' ||
                           p->s[p->i] == '\r' || p->s[p->i] == '\n'))
        p->i++;
}

static void utf8_put(char **out, size_t *cap, size_t *len, unsigned cp) {
    char tmp[4];
    size_t n = 0;
    if (cp < 0x80) tmp[n++] = (char)cp;
    else if (cp < 0x800) {
        tmp[n++] = (char)(0xC0 | (cp >> 6));
        tmp[n++] = (char)(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        tmp[n++] = (char)(0xE0 | (cp >> 12));
        tmp[n++] = (char)(0x80 | ((cp >> 6) & 0x3F));
        tmp[n++] = (char)(0x80 | (cp & 0x3F));
    } else {
        tmp[n++] = (char)(0xF0 | (cp >> 18));
        tmp[n++] = (char)(0x80 | ((cp >> 12) & 0x3F));
        tmp[n++] = (char)(0x80 | ((cp >> 6) & 0x3F));
        tmp[n++] = (char)(0x80 | (cp & 0x3F));
    }
    if (*len + n + 1 > *cap) {
        *cap = (*cap ? *cap * 2 : 64);
        while (*cap < *len + n + 1) *cap *= 2;
        *out = (char *)realloc(*out, *cap);
    }
    memcpy(*out + *len, tmp, n);
    *len += n;
    (*out)[*len] = 0;
}

static char *jparse_string(JP *p) {
    if (p->i >= p->n || p->s[p->i] != '"') return NULL;
    p->i++;
    char *out = NULL;
    size_t cap = 0, len = 0;
    while (p->i < p->n) {
        unsigned char c = (unsigned char)p->s[p->i++];
        if (c == '"') break;
        if (c != '\\') {
            utf8_put(&out, &cap, &len, c);
            continue;
        }
        if (p->i >= p->n) break;
        char e = p->s[p->i++];
        switch (e) {
            case '"': case '\\': case '/': utf8_put(&out, &cap, &len, (unsigned)e); break;
            case 'b': utf8_put(&out, &cap, &len, 8); break;
            case 'f': utf8_put(&out, &cap, &len, 12); break;
            case 'n': utf8_put(&out, &cap, &len, 10); break;
            case 'r': utf8_put(&out, &cap, &len, 13); break;
            case 't': utf8_put(&out, &cap, &len, 9); break;
            case 'u': {
                unsigned cp = 0;
                for (int k = 0; k < 4 && p->i < p->n; k++) {
                    char h = p->s[p->i++];
                    cp <<= 4;
                    if (h >= '0' && h <= '9') cp |= (unsigned)(h - '0');
                    else if (h >= 'a' && h <= 'f') cp |= (unsigned)(h - 'a' + 10);
                    else if (h >= 'A' && h <= 'F') cp |= (unsigned)(h - 'A' + 10);
                }
                if (cp >= 0xD800 && cp <= 0xDBFF && p->i + 6 <= p->n &&
                    p->s[p->i] == '\\' && p->s[p->i + 1] == 'u') {
                    p->i += 2;
                    unsigned lo = 0;
                    for (int k = 0; k < 4 && p->i < p->n; k++) {
                        char h = p->s[p->i++];
                        lo <<= 4;
                        if (h >= '0' && h <= '9') lo |= (unsigned)(h - '0');
                        else if (h >= 'a' && h <= 'f') lo |= (unsigned)(h - 'a' + 10);
                        else if (h >= 'A' && h <= 'F') lo |= (unsigned)(h - 'A' + 10);
                    }
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                }
                utf8_put(&out, &cap, &len, cp);
                break;
            }
            default: break;
        }
    }
    if (!out) out = strdup("");
    return out;
}

static JVal *jparse_value(JP *p, int depth);

static JVal *jparse_array(JP *p, int depth) {
    JVal *v = (JVal *)jalloc(sizeof(JVal));
    v->kind = J_ARR;
    p->i++;
    jskip(p);
    if (p->i < p->n && p->s[p->i] == ']') { p->i++; return v; }
    for (;;) {
        JVal *item = jparse_value(p, depth + 1);
        v->items = (JVal **)realloc(v->items, sizeof(JVal *) * (size_t)(v->n + 1));
        v->items[v->n++] = item;
        jskip(p);
        if (p->i < p->n && p->s[p->i] == ',') { p->i++; continue; }
        if (p->i < p->n && p->s[p->i] == ']') { p->i++; break; }
        break;
    }
    return v;
}

static JVal *jparse_object(JP *p, int depth) {
    JVal *v = (JVal *)jalloc(sizeof(JVal));
    v->kind = J_OBJ;
    p->i++;
    jskip(p);
    if (p->i < p->n && p->s[p->i] == '}') { p->i++; return v; }
    for (;;) {
        jskip(p);
        char *key = jparse_string(p);
        jskip(p);
        if (p->i < p->n && p->s[p->i] == ':') p->i++;
        JVal *item = jparse_value(p, depth + 1);
        v->keys = (char **)realloc(v->keys, sizeof(char *) * (size_t)(v->n + 1));
        v->items = (JVal **)realloc(v->items, sizeof(JVal *) * (size_t)(v->n + 1));
        v->keys[v->n] = key;
        v->items[v->n] = item;
        v->n++;
        jskip(p);
        if (p->i < p->n && p->s[p->i] == ',') { p->i++; continue; }
        if (p->i < p->n && p->s[p->i] == '}') { p->i++; break; }
        break;
    }
    return v;
}

static JVal *jparse_value(JP *p, int depth) {
    if (depth > 128) return NULL;
    jskip(p);
    if (p->i >= p->n) return NULL;
    char c = p->s[p->i];
    if (c == '{') return jparse_object(p, depth);
    if (c == '[') return jparse_array(p, depth);
    if (c == '"') {
        JVal *v = (JVal *)jalloc(sizeof(JVal));
        v->kind = J_STR;
        v->str = jparse_string(p);
        return v;
    }
    if (c == 't' && p->i + 4 <= p->n && !strncmp(p->s + p->i, "true", 4)) {
        p->i += 4;
        JVal *v = (JVal *)jalloc(sizeof(JVal));
        v->kind = J_BOOL; v->b = 1; return v;
    }
    if (c == 'f' && p->i + 5 <= p->n && !strncmp(p->s + p->i, "false", 5)) {
        p->i += 5;
        JVal *v = (JVal *)jalloc(sizeof(JVal));
        v->kind = J_BOOL; v->b = 0; return v;
    }
    if (c == 'n' && p->i + 4 <= p->n && !strncmp(p->s + p->i, "null", 4)) {
        p->i += 4;
        JVal *v = (JVal *)jalloc(sizeof(JVal));
        v->kind = J_NULL; return v;
    }
    char *end = NULL;
    double d = strtod(p->s + p->i, &end);
    if (end && end > p->s + p->i) {
        p->i = (size_t)(end - p->s);
        JVal *v = (JVal *)jalloc(sizeof(JVal));
        v->kind = J_NUM; v->num = d; return v;
    }
    p->i++;
    return NULL;
}

static JVal *jget(JVal *v, const char *key) {
    if (!v || v->kind != J_OBJ) return NULL;
    for (int i = 0; i < v->n; i++)
        if (v->keys[i] && !strcmp(v->keys[i], key)) return v->items[i];
    return NULL;
}

static const char *jstr(JVal *v) { return v && v->kind == J_STR ? v->str : NULL; }
static int jint(JVal *v) { return v && v->kind == J_NUM ? (int)v->num : 0; }

static void jfree(JVal *v) {
    if (!v) return;
    free(v->str);
    for (int i = 0; i < v->n; i++) {
        free(v->keys ? v->keys[i] : NULL);
        jfree(v->items[i]);
    }
    free(v->keys);
    free(v->items);
    free(v);
}

/* ------------------------------------------------------------- output ---- */
static void json_quote(Buf *b, const char *s) {
    buf_putc(b, '"');
    for (const unsigned char *p = (const unsigned char *)(s ? s : ""); *p; p++) {
        unsigned c = *p;
        if (c == '"' || c == '\\') { buf_putc(b, '\\'); buf_putc(b, (char)c); }
        else if (c == '\n') buf_puts(b, "\\n");
        else if (c == '\r') buf_puts(b, "\\r");
        else if (c == '\t') buf_puts(b, "\\t");
        else if (c < 0x20) buf_printf(b, "\\u%04x", c);
        else buf_putc(b, (char)c);
    }
    buf_putc(b, '"');
}

static void send_json(const char *json) {
    printf("Content-Length: %zu\r\n\r\n%s", strlen(json), json);
    fflush(stdout);
}

static void send_result(JVal *id, const char *result) {
    Buf b;
    buf_init(&b);
    buf_puts(&b, "{\"jsonrpc\":\"2.0\",\"id\":");
    if (!id) buf_puts(&b, "null");
    else if (id->kind == J_NUM) buf_printf(&b, "%.0f", id->num);
    else json_quote(&b, id->str ? id->str : "");
    buf_puts(&b, ",\"result\":");
    buf_puts(&b, result ? result : "null");
    buf_puts(&b, "}");
    send_json(b.data ? b.data : "{}");
    buf_free(&b);
}

static void send_error(JVal *id, int code, const char *msg) {
    Buf b;
    buf_init(&b);
    buf_puts(&b, "{\"jsonrpc\":\"2.0\",\"id\":");
    if (!id) buf_puts(&b, "null");
    else if (id->kind == J_NUM) buf_printf(&b, "%.0f", id->num);
    else json_quote(&b, id->str ? id->str : "");
    buf_printf(&b, ",\"error\":{\"code\":%d,\"message\":", code);
    json_quote(&b, msg);
    buf_puts(&b, "}}");
    send_json(b.data ? b.data : "{}");
    buf_free(&b);
}

static void send_notification(const char *method, const char *params) {
    Buf b;
    buf_init(&b);
    buf_puts(&b, "{\"jsonrpc\":\"2.0\",\"method\":");
    json_quote(&b, method);
    buf_puts(&b, ",\"params\":");
    buf_puts(&b, params ? params : "{}");
    buf_puts(&b, "}");
    send_json(b.data ? b.data : "{}");
    buf_free(&b);
}

/* ----------------------------------------------------------- documents --- */
typedef struct {
    char *uri;
    char *path;
    char *text;
    size_t len;
    int version;
} Doc;

static Doc **g_docs;
static int g_ndocs;

static Doc *doc_find(const char *uri) {
    for (int i = 0; i < g_ndocs; i++)
        if (!strcmp(g_docs[i]->uri, uri)) return g_docs[i];
    return NULL;
}

static char *uri_to_path(const char *uri) {
    if (!uri) return strdup("");
    if (strncmp(uri, "file://", 7) != 0) return strdup(uri);
    const char *p = uri + 7;
    char *out = (char *)malloc(strlen(p) + 1);
    size_t j = 0;
    for (size_t i = 0; p[i]; i++) {
        if (p[i] == '%' && isxdigit((unsigned char)p[i + 1]) &&
            isxdigit((unsigned char)p[i + 2])) {
            char h[3] = {p[i + 1], p[i + 2], 0};
            out[j++] = (char)strtol(h, NULL, 16);
            i += 2;
        } else out[j++] = p[i];
    }
    out[j] = 0;
    return out;
}

static char *path_to_uri(const char *path) {
    if (!path || !*path) return strdup("");
    Buf b;
    buf_init(&b);
    buf_puts(&b, "file://");
    for (const unsigned char *p = (const unsigned char *)path; *p; p++) {
        if (isalnum(*p) || *p == '/' || *p == '-' || *p == '_' || *p == '.' ||
            *p == '~')
            buf_putc(&b, (char)*p);
        else buf_printf(&b, "%%%02X", *p);
    }
    return b.data;
}

static Doc *doc_add(const char *uri, const char *text, int version) {
    Doc *d = doc_find(uri);
    if (!d) {
        d = (Doc *)calloc(1, sizeof(Doc));
        d->uri = strdup(uri ? uri : "");
        d->path = uri_to_path(uri);
        g_docs = (Doc **)realloc(g_docs, sizeof(Doc *) * (size_t)(g_ndocs + 1));
        g_docs[g_ndocs++] = d;
    }
    free(d->text);
    d->text = strdup(text ? text : "");
    d->len = strlen(d->text);
    d->version = version;
    return d;
}

static void doc_remove(const char *uri) {
    for (int i = 0; i < g_ndocs; i++) {
        if (!strcmp(g_docs[i]->uri, uri)) {
            free(g_docs[i]->uri);
            free(g_docs[i]->path);
            free(g_docs[i]->text);
            free(g_docs[i]);
            g_docs[i] = g_docs[--g_ndocs];
            return;
        }
    }
}

/* ------------------------------------------------------------- analysis -- */
typedef struct {
    Arena a;
    Diags d;
    Program *p;
} Analysis;

static void analysis_free(Analysis *an) {
    free(an->d.items);
    if (an->p) {
        free(an->p->fns);
        free(an->p->structs);
        free(an->p->consts);
        free(an->p->tests);
        free(an->p->globals);
        free(an->p->imports);
        free(an->p->traits);
        free(an->p->impls);
        free(an->p->cimports);
    }
    arena_free(&an->a);
    memset(an, 0, sizeof *an);
}

static int analyze(Doc *doc, Analysis *an) {
    memset(an, 0, sizeof *an);
    arena_init(&an->a);
    diags_init(&an->d, &an->a);
    an->p = parse_program(&an->a, &an->d, doc->path, doc->text, doc->len);
    if (an->d.errors == 0) load_local_imports(&an->a, &an->d, an->p);
    if (an->d.errors == 0) load_cimports(&an->a, &an->d, an->p);
    if (an->d.errors == 0) check_program(&an->a, &an->d, an->p);
    return an->d.errors;
}

static size_t line_start(const char *s, size_t len, int line) {
    size_t off = 0;
    for (int l = 0; l < line && off < len; l++) {
        const char *nl = memchr(s + off, '\n', len - off);
        if (!nl) return len;
        off = (size_t)(nl - s) + 1;
    }
    return off;
}

static size_t offset_at(const char *s, size_t len, int line, int character) {
    size_t off = line_start(s, len, line);
    int col = 0;
    while (off < len && s[off] != '\n' && s[off] != '\r' && col < character) {
        unsigned char c = (unsigned char)s[off];
        if ((c & 0xC0) != 0x80) col++;
        off++;
    }
    return off;
}

static void offset_to_pos(const char *s, size_t len, size_t off, int *line, int *ch) {
    int l = 0, c = 0;
    if (off > len) off = len;
    for (size_t i = 0; i < off; i++) {
        if (s[i] == '\n') { l++; c = 0; }
        else if (((unsigned char)s[i] & 0xC0) != 0x80) c++;
    }
    *line = l;
    *ch = c;
}

static void pos_range(Buf *b, int line, int col, int end_line, int end_col) {
    if (line < 0) line = 0;
    if (col < 0) col = 0;
    if (end_line < line) end_line = line;
    if (end_col < 0) end_col = 0;
    buf_printf(b, "{\"start\":{\"line\":%d,\"character\":%d},"
                  "\"end\":{\"line\":%d,\"character\":%d}}",
               line, col, end_line, end_col);
}

static void publish_diagnostics(Doc *doc, Analysis *an) {
    Buf params;
    buf_init(&params);
    buf_puts(&params, "{\"uri\":");
    json_quote(&params, doc->uri);
    buf_puts(&params, ",\"version\":");
    buf_printf(&params, "%d", doc->version);
    buf_puts(&params, ",\"diagnostics\":[");
    for (int i = 0; i < an->d.n; i++) {
        Diag *d = &an->d.items[i];
        if (i) buf_puts(&params, ",");
        buf_puts(&params, "{\"range\":");
        pos_range(&params, d->line > 0 ? d->line - 1 : 0,
                  d->col > 0 ? d->col - 1 : 0,
                  d->end_line > 0 ? d->end_line - 1 : d->line - 1,
                  d->end_col > 0 ? d->end_col - 1 : d->col);
        buf_puts(&params, ",\"severity\":");
        buf_printf(&params, "%d", strcmp(d->severity, "warning") == 0 ? 2 : 1);
        buf_puts(&params, ",\"source\":\"lyn\",\"code\":");
        json_quote(&params, d->code ? d->code : "E0000");
        buf_puts(&params, ",\"message\":");
        json_quote(&params, d->message ? d->message : "error");
        if (d->hint) {
            buf_puts(&params, ",\"data\":{\"hint\":");
            json_quote(&params, d->hint);
            buf_puts(&params, "}");
        }
        buf_puts(&params, "}");
    }
    buf_puts(&params, "]}");
    send_notification("textDocument/publishDiagnostics", params.data);
    buf_free(&params);
}

/* ----------------------------------------------------------- formatting -- */
static const char *ty_repr(Arena *a, Type *t) {
    if (!t) return "?";
    switch (t->kind) {
        case TY_LIST: return arena_printf(a, "List<%s>", ty_repr(a, t->a));
        case TY_MAP: return arena_printf(a, "Map<%s, %s>", ty_repr(a, t->a),
                                         ty_repr(a, t->b));
        case TY_OPTION: return arena_printf(a, "Option<%s>", ty_repr(a, t->a));
        case TY_RESULT: return arena_printf(a, "Result<%s>", ty_repr(a, t->a));
        case TY_CHANNEL: return arena_printf(a, "Channel<%s>", ty_repr(a, t->a));
        case TY_TASK:
            return t->a ? arena_printf(a, "Task<%s>", ty_repr(a, t->a)) : "Task";
        case TY_MUTEX: return arena_printf(a, "Mutex<%s>", ty_repr(a, t->a));
        default: return type_name(t);
    }
}

static FnDecl *find_fn_decl(Program *p, const char *name) {
    for (int i = 0; i < p->nfns; i++)
        if (!strcmp(p->fns[i]->name, name)) return p->fns[i];
    return NULL;
}
static TraitDecl *find_trait_decl(Program *p, const char *name) {
    for (int i = 0; i < p->ntraits; i++)
        if (!strcmp(p->traits[i]->name, name)) return p->traits[i];
    return NULL;
}
static ImplDecl *find_impl_decl(Program *p, const char *name) {
    for (int i = 0; i < p->nimpls; i++)
        if (!strcmp(p->impls[i]->type_name, name) ||
            !strcmp(p->impls[i]->trait_name, name))
            return p->impls[i];
    return NULL;
}
static StructDecl *find_struct_decl(Program *p, const char *name) {
    for (int i = 0; i < p->nstructs; i++)
        if (!strcmp(p->structs[i]->name, name)) return p->structs[i];
    return NULL;
}
static ConstDecl *find_const_decl(Program *p, const char *name) {
    for (int i = 0; i < p->nconsts; i++)
        if (!strcmp(p->consts[i]->name, name)) return p->consts[i];
    return NULL;
}
static TestDecl *find_test_decl(Program *p, const char *name) {
    for (int i = 0; i < p->ntests; i++)
        if (!strcmp(p->tests[i]->name, name)) return p->tests[i];
    return NULL;
}

static char *word_at(Doc *doc, int line, int ch) {
    size_t off = offset_at(doc->text, doc->len, line, ch);
    size_t a = off, b = off;
    while (a > 0 && (isalnum((unsigned char)doc->text[a - 1]) ||
                     doc->text[a - 1] == '_' || doc->text[a - 1] == '.'))
        a--;
    while (b < doc->len && (isalnum((unsigned char)doc->text[b]) ||
                            doc->text[b] == '_' || doc->text[b] == '.'))
        b++;
    char *s = (char *)malloc(b - a + 1);
    memcpy(s, doc->text + a, b - a);
    s[b - a] = 0;
    return s;
}

static const char *std_doc(const char *name) {
    static const struct { const char *n, *s; } tab[] = {
        {"io.println", "io.println(value) -> void\nPrint a value followed by a newline."},
        {"io.print", "io.print(value) -> void\nPrint a value."},
        {"io.eprintln", "io.eprintln(value) -> void\nPrint to stderr."},
        {"fs.read_text", "fs.read_text(path: str) -> Result<str>"},
        {"fs.write_text", "fs.write_text(path: str, body: str) -> Result<bool>"},
        {"fs.exists", "fs.exists(path: str) -> bool"},
        {"json.encode", "json.encode(value) -> str"},
        {"json.decode", "json.decode(text: str) -> Result<Json>"},
        {"crypto.sha256", "crypto.sha256(text: str) -> str"},
        {"db.open", "db.open(path: str) -> Result<Db>"},
        {"http.get", "http.get(url: str, headers: Map<str,str>) -> Result<HttpResponse>"},
        {"http.post", "http.post(url: str, body: str, headers: Map<str,str>) -> Result<HttpResponse>"},
        {"http.set_timeout", "http.set_timeout(ms: int) -> void"},
        {"http.set_retry", "http.set_retry(max_retries: int, backoff_ms: int) -> void"},
        {"time.now_ms", "time.now_ms() -> int\nMonotonic milliseconds."},
        {"time.now_ns", "time.now_ns() -> int\nMonotonic nanoseconds."},
        {"time.unix_ms", "time.unix_ms() -> int\nWall-clock Unix milliseconds."},
        {"time.iso8601", "time.iso8601(unix_ms: int) -> str"},
        {"time.sleep_ms", "time.sleep_ms(ms: int) -> void"},
        {"sync.mutex", "sync.mutex(value: T) -> Mutex<T>"},
        {"process.run", "process.run(cmd: str, args: List<str>) -> Result<ProcessOutput>"},
        {"process.run_timeout", "process.run_timeout(cmd: str, args: List<str>, timeout_ms: int) -> Result<ProcessOutput>"},
        {"regex.compile", "regex.compile(pattern: str) -> Result<Regex>"},
        {"regex.is_match", "regex.is_match(re: Regex, text: str) -> bool"},
        {"log.info", "log.info(message: str) -> void"},
        {"log.warn", "log.warn(message: str) -> void"},
        {"log.error", "log.error(message: str) -> void"},
        {"assert", "assert(condition: bool) -> void"},
        {"assert_eq", "assert_eq(left: T, right: T) -> void"},
        {NULL, NULL}
    };
    for (int i = 0; tab[i].n; i++)
        if (!strcmp(tab[i].n, name)) return tab[i].s;
    return NULL;
}

static char *hover_text(Analysis *an, const char *word) {
    Buf b;
    buf_init(&b);
    FnDecl *f = find_fn_decl(an->p, word);
    if (f) {
        buf_printf(&b, "```lyn\nfn %s(", f->name);
        for (int i = 0; i < f->nparams; i++) {
            if (i) buf_puts(&b, ", ");
            buf_printf(&b, "%s: %s", f->params[i].name,
                       ty_repr(&an->a, f->params[i].ty));
        }
        buf_printf(&b, ") -> %s\n", ty_repr(&an->a, f->ret));
        for (int i = 0; i < f->nreqs; i++) {
            Buf t; buf_init(&t); fmt_expr(&an->a, &t, f->reqs[i]);
            buf_printf(&b, "requires %s\n", t.data ? t.data : "");
            buf_free(&t);
        }
        for (int i = 0; i < f->nens; i++) {
            Buf t; buf_init(&t); fmt_expr(&an->a, &t, f->ens[i]);
            buf_printf(&b, "ensures %s\n", t.data ? t.data : "");
            buf_free(&t);
        }
        buf_puts(&b, "```");
        return b.data;
    }
    StructDecl *s = find_struct_decl(an->p, word);
    if (s) {
        buf_printf(&b, "```lyn\nstruct %s {\n", s->name);
        for (int i = 0; i < s->nfields; i++)
            buf_printf(&b, "  %s: %s\n", s->fields[i].name,
                       ty_repr(&an->a, s->fields[i].ty));
        for (int i = 0; i < s->ninvs; i++) {
            Buf t; buf_init(&t); fmt_expr(&an->a, &t, s->invs[i]);
            buf_printf(&b, "  invariant %s\n", t.data ? t.data : "");
            buf_free(&t);
        }
        buf_puts(&b, "}\n```");
        return b.data;
    }
    TraitDecl *tr = find_trait_decl(an->p, word);
    if (tr) {
        buf_printf(&b, "```lyn\ntrait %s {\n", tr->name);
        for (int i = 0; i < tr->nmethods; i++) {
            FnDecl *m = tr->methods[i];
            buf_printf(&b, "  fn %s(", m->name);
            for (int k = 0; k < m->nparams; k++) {
                if (k) buf_puts(&b, ", ");
                if (m->params[k].is_self) buf_puts(&b, "self");
                else buf_printf(&b, "%s: %s", m->params[k].name,
                                ty_repr(&an->a, m->params[k].ty));
            }
            buf_printf(&b, ") -> %s\n", ty_repr(&an->a, m->ret));
        }
        buf_puts(&b, "}\n```");
        return b.data;
    }
    ImplDecl *im = find_impl_decl(an->p, word);
    if (im) {
        buf_printf(&b, "```lyn\nimpl %s for %s\n```", im->trait_name,
                   im->type_name);
        return b.data;
    }
    ConstDecl *c = find_const_decl(an->p, word);
    if (c) {
        buf_printf(&b, "```lyn\nconst %s: %s\n```", c->name,
                   ty_repr(&an->a, c->ty));
        return b.data;
    }
    TestDecl *t = find_test_decl(an->p, word);
    if (t) {
        buf_printf(&b, "```lyn\ntest \"%s\"\n```", t->name);
        return b.data;
    }
    const char *sd = std_doc(word);
    if (sd) {
        buf_printf(&b, "```lyn\n%s\n```", sd);
        return b.data;
    }
    buf_free(&b);
    return NULL;
}

/* ------------------------------------------------------------- handlers -- */
static void handle_hover(Doc *doc, JVal *id, JVal *params) {
    Analysis an;
    analyze(doc, &an);
    JVal *pos = jget(params, "position");
    int line = jint(jget(pos, "line")), ch = jint(jget(pos, "character"));
    char *word = word_at(doc, line, ch);
    char *text = hover_text(&an, word);
    if (!text) {
        send_result(id, "null");
    } else {
        Buf b;
        buf_init(&b);
        buf_puts(&b, "{\"contents\":{\"kind\":\"markdown\",\"value\":");
        json_quote(&b, text);
        buf_puts(&b, "},\"range\":");
        size_t off = offset_at(doc->text, doc->len, line, ch);
        int sl, sc, el, ec;
        offset_to_pos(doc->text, doc->len, off, &sl, &sc);
        size_t e = off;
        while (e < doc->len && (isalnum((unsigned char)doc->text[e]) ||
                                doc->text[e] == '_')) e++;
        offset_to_pos(doc->text, doc->len, e, &el, &ec);
        pos_range(&b, sl, sc, el, ec);
        buf_puts(&b, "}");
        send_result(id, b.data);
        buf_free(&b);
        free(text);
    }
    free(word);
    analysis_free(&an);
}

static void handle_definition(Doc *doc, JVal *id, JVal *params) {
    Analysis an;
    analyze(doc, &an);
    JVal *pos = jget(params, "position");
    int line = jint(jget(pos, "line")), ch = jint(jget(pos, "character"));
    char *word = word_at(doc, line, ch);
    const char *path = NULL;
    int dline = 0, dcol = 0;
    FnDecl *f = find_fn_decl(an.p, word);
    if (f) { path = f->path; dline = f->line; dcol = f->col; }
    StructDecl *s = find_struct_decl(an.p, word);
    if (!path && s) { path = s->path; dline = s->line; dcol = s->col; }
    TraitDecl *tr = find_trait_decl(an.p, word);
    if (!path && tr) { path = tr->path; dline = tr->line; dcol = tr->col; }
    ImplDecl *im = find_impl_decl(an.p, word);
    if (!path && im) { path = im->path; dline = im->line; dcol = im->col; }
    ConstDecl *c = find_const_decl(an.p, word);
    if (!path && c) { path = c->path; dline = c->line; dcol = c->col; }
    TestDecl *t = find_test_decl(an.p, word);
    if (!path && t) { path = t->path; dline = t->line; dcol = t->col; }
    if (!path) {
        send_result(id, "null");
    } else {
        char *uri = path_to_uri(path);
        Buf b;
        buf_init(&b);
        buf_puts(&b, "{\"uri\":");
        json_quote(&b, uri);
        buf_puts(&b, ",\"range\":");
        pos_range(&b, dline > 0 ? dline - 1 : 0, dcol > 0 ? dcol - 1 : 0,
                  dline > 0 ? dline - 1 : 0, dcol);
        buf_puts(&b, "}");
        send_result(id, b.data);
        buf_free(&b);
        free(uri);
    }
    free(word);
    analysis_free(&an);
}

static void symbol_item(Buf *b, const char *name, int kind, int line, int col,
                        const char *detail) {
    buf_puts(b, "{\"name\":");
    json_quote(b, name);
    buf_printf(b, ",\"kind\":%d,\"detail\":", kind);
    json_quote(b, detail ? detail : "");
    buf_puts(b, ",\"range\":");
    pos_range(b, line > 0 ? line - 1 : 0, col > 0 ? col - 1 : 0,
              line > 0 ? line - 1 : 0, col);
    buf_puts(b, ",\"selectionRange\":");
    pos_range(b, line > 0 ? line - 1 : 0, col > 0 ? col - 1 : 0,
              line > 0 ? line - 1 : 0, col);
    buf_puts(b, "}");
}

static void handle_symbols(Doc *doc, JVal *id) {
    Analysis an;
    analyze(doc, &an);
    Buf b;
    buf_init(&b);
    buf_puts(&b, "[");
    int first = 1;
    for (int i = 0; i < an.p->nfns; i++) {
        FnDecl *f = an.p->fns[i];
        if (f->path && strcmp(f->path, doc->path) != 0) continue;
        if (!first) buf_puts(&b, ",");
        first = 0;
        symbol_item(&b, f->name, 12, f->line, f->col, "fn");
    }
    for (int i = 0; i < an.p->nstructs; i++) {
        StructDecl *s = an.p->structs[i];
        if (s->path && strcmp(s->path, doc->path) != 0) continue;
        if (!first) buf_puts(&b, ",");
        first = 0;
        symbol_item(&b, s->name, 23, s->line, s->col, "struct");
    }
    for (int i = 0; i < an.p->ntraits; i++) {
        TraitDecl *tr = an.p->traits[i];
        if (tr->path && strcmp(tr->path, doc->path) != 0) continue;
        if (!first) buf_puts(&b, ",");
        first = 0;
        symbol_item(&b, tr->name, 11, tr->line, tr->col, "trait");
    }
    for (int i = 0; i < an.p->nimpls; i++) {
        ImplDecl *im = an.p->impls[i];
        if (im->path && strcmp(im->path, doc->path) != 0) continue;
        if (!first) buf_puts(&b, ",");
        first = 0;
        symbol_item(&b, im->type_name, 5, im->line, im->col, "impl");
    }
    for (int i = 0; i < an.p->nconsts; i++) {
        ConstDecl *c = an.p->consts[i];
        if (c->path && strcmp(c->path, doc->path) != 0) continue;
        if (!first) buf_puts(&b, ",");
        first = 0;
        symbol_item(&b, c->name, 14, c->line, c->col, "const");
    }
    for (int i = 0; i < an.p->ntests; i++) {
        TestDecl *t = an.p->tests[i];
        if (t->path && strcmp(t->path, doc->path) != 0) continue;
        if (!first) buf_puts(&b, ",");
        first = 0;
        symbol_item(&b, t->name, 12, t->line, t->col, "test");
    }
    buf_puts(&b, "]");
    send_result(id, b.data);
    buf_free(&b);
    analysis_free(&an);
}

static void handle_completion(Doc *doc, JVal *id) {
    Analysis an;
    analyze(doc, &an);
    Buf b;
    buf_init(&b);
    buf_puts(&b, "[");
    int first = 1;
    static const char *kw[] = {"fn", "let", "mut", "if", "else", "while", "for",
                               "in", "match", "return", "struct", "const",
                               "import", "requires", "ensures", "invariant",
                               "true", "false", "none", "spawn", "test",
                               "trait", "impl", "dyn", "cimport", "assert",
                               "assert_eq", NULL};
    for (int i = 0; kw[i]; i++) {
        if (!first) buf_puts(&b, ",");
        first = 0;
        buf_puts(&b, "{\"label\":");
        json_quote(&b, kw[i]);
        buf_printf(&b, ",\"kind\":%d}", i < 12 ? 14 : 3);
    }
    for (int i = 0; i < an.p->nfns; i++) {
        if (!first) buf_puts(&b, ",");
        first = 0;
        buf_puts(&b, "{\"label\":");
        json_quote(&b, an.p->fns[i]->name);
        buf_puts(&b, ",\"kind\":3,\"detail\":\"fn\"}");
    }
    for (int i = 0; i < an.p->ntraits; i++) {
        if (!first) buf_puts(&b, ",");
        first = 0;
        buf_puts(&b, "{\"label\":");
        json_quote(&b, an.p->traits[i]->name);
        buf_puts(&b, ",\"kind\":11,\"detail\":\"trait\"}");
    }
    for (int i = 0; i < an.p->nstructs; i++) {
        if (!first) buf_puts(&b, ",");
        first = 0;
        buf_puts(&b, "{\"label\":");
        json_quote(&b, an.p->structs[i]->name);
        buf_puts(&b, ",\"kind\":22,\"detail\":\"struct\"}");
    }
    for (int i = 0; i < an.p->nconsts; i++) {
        if (!first) buf_puts(&b, ",");
        first = 0;
        buf_puts(&b, "{\"label\":");
        json_quote(&b, an.p->consts[i]->name);
        buf_puts(&b, ",\"kind\":21,\"detail\":\"const\"}");
    }
    static const char *mods[] = {"std.io", "std.fs", "std.json", "std.crypto",
                                 "std.db", "std.http", "std.time", "std.sync",
                                 "std.process", "std.regex", "std.log", "std.ai",
                                 NULL};
    for (int i = 0; mods[i]; i++) {
        if (!first) buf_puts(&b, ",");
        first = 0;
        buf_puts(&b, "{\"label\":");
        json_quote(&b, mods[i]);
        buf_puts(&b, ",\"kind\":9,\"detail\":\"module\"}");
    }
    buf_puts(&b, "]");
    send_result(id, b.data);
    buf_free(&b);
    analysis_free(&an);
}

static void handle_change(Doc *doc, JVal *params) {
    JVal *changes = jget(params, "contentChanges");
    JVal *ver = jget(params, "textDocument");
    if (ver && jget(ver, "version")) doc->version = jint(jget(ver, "version"));
    if (changes && changes->kind == J_ARR) {
        for (int i = 0; i < changes->n; i++) {
            JVal *c = changes->items[i];
            const char *text = jstr(jget(c, "text"));
            if (!text) continue;
            JVal *range = jget(c, "range");
            if (!range) {
                free(doc->text);
                doc->text = strdup(text);
                doc->len = strlen(doc->text);
                continue;
            }
            JVal *st = jget(range, "start"), *en = jget(range, "end");
            size_t a = offset_at(doc->text, doc->len, jint(jget(st, "line")),
                                 jint(jget(st, "character")));
            size_t z = offset_at(doc->text, doc->len, jint(jget(en, "line")),
                                 jint(jget(en, "character")));
            if (a > z) { size_t t = a; a = z; z = t; }
            size_t tl = strlen(text);
            size_t nl = a + tl + (doc->len - z);
            char *out = (char *)malloc(nl + 1);
            memcpy(out, doc->text, a);
            memcpy(out + a, text, tl);
            memcpy(out + a + tl, doc->text + z, doc->len - z);
            out[nl] = 0;
            free(doc->text);
            doc->text = out;
            doc->len = nl;
        }
    }
}

/* ----------------------------------------------------------------- main --- */
static char *read_message(size_t *out_len) {
    char line[256];
    size_t len = 0;
    while (fgets(line, sizeof line, stdin)) {
        if (!strcmp(line, "\r\n") || !strcmp(line, "\n")) break;
        if (sscanf(line, "Content-Length: %zu", &len) != 1)
            sscanf(line, "content-length: %zu", &len);
    }
    if (!len) return NULL;
    char *buf = (char *)malloc(len + 1);
    size_t got = fread(buf, 1, len, stdin);
    buf[got] = 0;
    *out_len = got;
    return buf;
}

int lsp_run(void) {
    for (;;) {
        size_t len = 0;
        char *msg = read_message(&len);
        if (!msg) break;
        JP jp = {msg, 0, len};
        JVal *root = jparse_value(&jp, 0);
        if (!root) { free(msg); continue; }
        const char *method = jstr(jget(root, "method"));
        JVal *id = jget(root, "id");
        JVal *params = jget(root, "params");
        if (method && !strcmp(method, "initialize")) {
            send_result(id, "{\"capabilities\":{\"textDocumentSync\":{\"openClose\":true,"
                            "\"change\":2},\"hoverProvider\":true,"
                            "\"definitionProvider\":true,"
                            "\"documentSymbolProvider\":true,"
                            "\"completionProvider\":{\"triggerCharacters\":[\".\",\"<\"]}},"
                            "\"serverInfo\":{\"name\":\"lyn\",\"version\":\"" LYN_VERSION "\"}}");
        } else if (method && !strcmp(method, "shutdown")) {
            send_result(id, "null");
        } else if (method && !strcmp(method, "exit")) {
            jfree(root);
            free(msg);
            break;
        } else if (method && !strcmp(method, "textDocument/didOpen")) {
            JVal *td = jget(params, "textDocument");
            const char *uri = jstr(jget(td, "uri"));
            const char *text = jstr(jget(td, "text"));
            if (uri) {
                Doc *doc = doc_add(uri, text, jint(jget(td, "version")));
                Analysis an;
                analyze(doc, &an);
                publish_diagnostics(doc, &an);
                analysis_free(&an);
            }
        } else if (method && !strcmp(method, "textDocument/didChange")) {
            JVal *td = jget(params, "textDocument");
            const char *uri = jstr(jget(td, "uri"));
            Doc *doc = uri ? doc_find(uri) : NULL;
            if (doc) {
                handle_change(doc, params);
                Analysis an;
                analyze(doc, &an);
                publish_diagnostics(doc, &an);
                analysis_free(&an);
            }
        } else if (method && !strcmp(method, "textDocument/didSave")) {
            JVal *td = jget(params, "textDocument");
            const char *uri = jstr(jget(td, "uri"));
            Doc *doc = uri ? doc_find(uri) : NULL;
            if (doc) {
                Analysis an;
                analyze(doc, &an);
                publish_diagnostics(doc, &an);
                analysis_free(&an);
            }
        } else if (method && !strcmp(method, "textDocument/didClose")) {
            JVal *td = jget(params, "textDocument");
            const char *uri = jstr(jget(td, "uri"));
            if (uri) {
                Doc *doc = doc_find(uri);
                if (doc) {
                    Buf b;
                    buf_init(&b);
                    buf_puts(&b, "{\"uri\":");
                    json_quote(&b, uri);
                    buf_puts(&b, ",\"diagnostics\":[]}");
                    send_notification("textDocument/publishDiagnostics", b.data);
                    buf_free(&b);
                }
                doc_remove(uri);
            }
        } else if (method && !strcmp(method, "textDocument/hover")) {
            JVal *td = jget(params, "textDocument");
            const char *uri = jstr(jget(td, "uri"));
            Doc *doc = uri ? doc_find(uri) : NULL;
            if (doc) handle_hover(doc, id, params);
            else send_result(id, "null");
        } else if (method && !strcmp(method, "textDocument/definition")) {
            JVal *td = jget(params, "textDocument");
            const char *uri = jstr(jget(td, "uri"));
            Doc *doc = uri ? doc_find(uri) : NULL;
            if (doc) handle_definition(doc, id, params);
            else send_result(id, "null");
        } else if (method && !strcmp(method, "textDocument/documentSymbol")) {
            JVal *td = jget(params, "textDocument");
            const char *uri = jstr(jget(td, "uri"));
            Doc *doc = uri ? doc_find(uri) : NULL;
            if (doc) handle_symbols(doc, id);
            else send_result(id, "[]");
        } else if (method && !strcmp(method, "textDocument/completion")) {
            JVal *td = jget(params, "textDocument");
            const char *uri = jstr(jget(td, "uri"));
            Doc *doc = uri ? doc_find(uri) : NULL;
            if (doc) handle_completion(doc, id);
            else send_result(id, "[]");
        } else if (id) {
            send_error(id, -32601, "method not found");
        }
        jfree(root);
        free(msg);
    }
    return 0;
}
