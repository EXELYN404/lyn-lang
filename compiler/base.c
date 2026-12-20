/* base.c — arena, growable buffers, diagnostics, file helpers. */
#include "lyn.h"

#include <errno.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

/* ------------------------------------------------------------- arena ---- */
void arena_init(Arena *a) { a->head = NULL; }

void *arena_alloc(Arena *a, size_t n) {
    n = (n + 15) & ~(size_t)15;
    ArenaBlock *b = a->head;
    if (!b || b->used + n > b->cap) {
        size_t cap = n > 65536 ? n : 65536;
        b = (ArenaBlock *)calloc(1, sizeof(ArenaBlock));
        b->data = (char *)malloc(cap);
        b->cap = cap;
        b->used = 0;
        b->next = a->head;
        a->head = b;
    }
    void *p = b->data + b->used;
    b->used += n;
    memset(p, 0, n);
    return p;
}

char *arena_strndup(Arena *a, const char *s, size_t n) {
    char *p = (char *)arena_alloc(a, n + 1);
    if (n) memcpy(p, s, n);
    p[n] = 0;
    return p;
}

char *arena_strdup(Arena *a, const char *s) {
    return arena_strndup(a, s, s ? strlen(s) : 0);
}

char *arena_printf(Arena *a, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    char tmp[1024];
    int n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n < 0) n = 0;
    if ((size_t)n < sizeof tmp) return arena_strndup(a, tmp, (size_t)n);
    char *big = (char *)malloc((size_t)n + 1);
    va_start(ap, fmt);
    vsnprintf(big, (size_t)n + 1, fmt, ap);
    va_end(ap);
    char *out = arena_strndup(a, big, (size_t)n);
    free(big);
    return out;
}

void arena_free(Arena *a) {
    ArenaBlock *b = a->head;
    while (b) {
        ArenaBlock *n = b->next;
        free(b->data);
        free(b);
        b = n;
    }
    a->head = NULL;
}

/* --------------------------------------------------------------- buf ---- */
void buf_init(Buf *b) {
    b->data = NULL;
    b->len = b->cap = 0;
}

static void buf_need(Buf *b, size_t n) {
    if (b->len + n + 1 <= b->cap) return;
    size_t cap = b->cap ? b->cap : 256;
    while (b->len + n + 1 > cap) cap *= 2;
    b->data = (char *)realloc(b->data, cap);
    b->cap = cap;
}

void buf_putc(Buf *b, char c) {
    buf_need(b, 1);
    b->data[b->len++] = c;
    b->data[b->len] = 0;
}

void buf_puts(Buf *b, const char *s) {
    size_t n = strlen(s);
    buf_need(b, n);
    memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = 0;
}

void buf_printf(Buf *b, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    char tmp[2048];
    int n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if ((size_t)n < sizeof tmp) {
        buf_puts(b, tmp);
        return;
    }
    buf_need(b, (size_t)n);
    va_start(ap, fmt);
    vsnprintf(b->data + b->len, (size_t)n + 1, fmt, ap);
    va_end(ap);
    b->len += (size_t)n;
}

void buf_free(Buf *b) {
    free(b->data);
    b->data = NULL;
    b->len = b->cap = 0;
}

/* -------------------------------------------------------------- diags --- */
void diags_init(Diags *d, Arena *a) {
    d->items = NULL;
    d->n = d->cap = 0;
    d->errors = d->warnings = 0;
    d->a = a;
}

void diag_add(Diags *d, const char *code, const char *kind, int is_error,
              int line, int col, int end_line, int end_col, const char *message,
              const char *hint, const char *symbol, const char *context) {
    if (d->n == d->cap) {
        d->cap = d->cap ? d->cap * 2 : 16;
        d->items = (Diag *)realloc(d->items, sizeof(Diag) * (size_t)d->cap);
    }
    Diag *g = &d->items[d->n++];
    g->code = code;
    g->kind = kind;
    g->severity = is_error ? "error" : "warning";
    g->message = message;
    g->hint = hint;
    g->symbol = symbol;
    g->context = context;
    g->line = line;
    g->col = col;
    g->end_line = end_line ? end_line : line;
    g->end_col = end_col ? end_col : col;
    if (is_error) d->errors++;
    else d->warnings++;
}

static int utf8_len(const unsigned char *p) {
    if (p[0] >= 0xC2 && p[0] <= 0xDF)
        return p[1] >= 0x80 && p[1] <= 0xBF ? 2 : 0;
    if (p[0] == 0xE0)
        return p[1] >= 0xA0 && p[1] <= 0xBF && p[2] >= 0x80 && p[2] <= 0xBF ? 3 : 0;
    if (p[0] >= 0xE1 && p[0] <= 0xEC)
        return p[1] >= 0x80 && p[1] <= 0xBF && p[2] >= 0x80 && p[2] <= 0xBF ? 3 : 0;
    if (p[0] == 0xED)
        return p[1] >= 0x80 && p[1] <= 0x9F && p[2] >= 0x80 && p[2] <= 0xBF ? 3 : 0;
    if (p[0] >= 0xEE && p[0] <= 0xEF)
        return p[1] >= 0x80 && p[1] <= 0xBF && p[2] >= 0x80 && p[2] <= 0xBF ? 3 : 0;
    if (p[0] == 0xF0)
        return p[1] >= 0x90 && p[1] <= 0xBF && p[2] >= 0x80 && p[2] <= 0xBF &&
                       p[3] >= 0x80 && p[3] <= 0xBF
                   ? 4
                   : 0;
    if (p[0] >= 0xF1 && p[0] <= 0xF3)
        return p[1] >= 0x80 && p[1] <= 0xBF && p[2] >= 0x80 && p[2] <= 0xBF &&
                       p[3] >= 0x80 && p[3] <= 0xBF
                   ? 4
                   : 0;
    if (p[0] == 0xF4)
        return p[1] >= 0x80 && p[1] <= 0x8F && p[2] >= 0x80 && p[2] <= 0xBF &&
                       p[3] >= 0x80 && p[3] <= 0xBF
                   ? 4
                   : 0;
    return 0;
}

static void json_escape(Buf *b, const char *s) {
    if (!s) return;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        switch (*p) {
            case '"': buf_puts(b, "\\\""); break;
            case '\\': buf_puts(b, "\\\\"); break;
            case '\n': buf_puts(b, "\\n"); break;
            case '\r': buf_puts(b, "\\r"); break;
            case '\t': buf_puts(b, "\\t"); break;
            default:
                if (*p < 0x20) {
                    buf_printf(b, "\\u%04x", *p);
                } else if (*p < 0x80) {
                    buf_putc(b, (char)*p);
                } else {
                    int n = utf8_len(p);
                    if (n == 0) {
                        buf_puts(b, "\\ufffd");
                    } else {
                        for (int i = 0; i < n; i++) buf_putc(b, (char)p[i]);
                        p += n - 1;
                    }
                }
        }
    }
}

void diags_print_human(Diags *d, const char *path) {
    for (int i = 0; i < d->n; i++) {
        Diag *g = &d->items[i];
        fprintf(stderr, "%s:%d:%d: %s[%s]: %s\n", path, g->line, g->col,
                g->severity, g->code, g->message);
        if (g->hint) fprintf(stderr, "  hint: %s\n", g->hint);
    }
}

void diags_print_json(Diags *d, const char *path, FILE *out) {
    Buf b;
    buf_init(&b);
    buf_puts(&b, "{\n  \"tool\": \"lyn\",\n  \"version\": \"");
    buf_puts(&b, LYN_VERSION);
    buf_puts(&b, "\",\n  \"file\": \"");
    json_escape(&b, path);
    buf_printf(&b, "\",\n  \"ok\": %s,\n  \"errors\": %d,\n  \"warnings\": %d,\n",
               d->errors == 0 ? "true" : "false", d->errors, d->warnings);
    buf_puts(&b, "  \"diagnostics\": [");
    for (int i = 0; i < d->n; i++) {
        Diag *g = &d->items[i];
        buf_puts(&b, i ? ",\n    {" : "\n    {");
        buf_puts(&b, "\"code\": \"");
        json_escape(&b, g->code);
        buf_puts(&b, "\", \"severity\": \"");
        json_escape(&b, g->severity);
        buf_puts(&b, "\", \"kind\": \"");
        json_escape(&b, g->kind);
        buf_puts(&b, "\", \"message\": \"");
        json_escape(&b, g->message);
        buf_printf(&b, "\", \"line\": %d, \"col\": %d, \"end_line\": %d, "
                       "\"end_col\": %d",
                   g->line, g->col, g->end_line, g->end_col);
        if (g->symbol) {
            buf_puts(&b, ", \"symbol\": \"");
            json_escape(&b, g->symbol);
            buf_puts(&b, "\"");
        }
        if (g->hint) {
            buf_puts(&b, ", \"hint\": \"");
            json_escape(&b, g->hint);
            buf_puts(&b, "\"");
        }
        if (g->context) {
            buf_puts(&b, ", \"context\": ");
            buf_puts(&b, g->context);
        }
        buf_puts(&b, "}");
    }
    buf_puts(&b, d->n ? "\n  ]\n}\n" : "]\n}\n");
    fputs(b.data, out);
    buf_free(&b);
}

/* ------------------------------------------------------------ helpers --- */
char *read_file(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }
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

int write_file(const char *path, const char *data, size_t len) {
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    size_t w = fwrite(data, 1, len, f);
    fclose(f);
    return w == len ? 0 : -1;
}

int run_cmd(char *const argv[]) {
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        execvp(argv[0], argv);
        _exit(127);
    }
    int status = 0;
    if (waitpid(pid, &status, 0) < 0) return -1;
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    return -1;
}

char *path_dirname(Arena *a, const char *path) {
    const char *slash = strrchr(path, '/');
    if (!slash) return arena_strdup(a, ".");
    return arena_strndup(a, path, (size_t)(slash - path));
}
