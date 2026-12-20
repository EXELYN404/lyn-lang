/* rt_http.c — HTTP/1.1 server: routing, path params, keep-alive, SSE, static. */
#include "lyn_runtime.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#define LYN_MAX_HEADERS 48
#define LYN_MAX_PARAMS 16
#define LYN_MAX_BODY (8 * 1024 * 1024)
#define LYN_WORKERS 8

static LynHttpResponse *resp_new(int status, const char *ctype, LynStr *body);
static void resp_drop(void *p);

typedef struct Route {
    char *method;
    char *pattern;
    char **segs;
    int nsegs;
    LynHandler handler;
    LynHandlerEnv henv;
    void *env;
} Route;

typedef struct StaticMount {
    char *prefix;
    char *dir;
} StaticMount;

typedef struct RateRule {
    char *prefix;
    double max;
    int64_t window_ms;
} RateRule;

typedef struct RateEntry {
    char ip[64];
    const char *prefix;
    double tokens;
    int64_t last_ms;
    struct RateEntry *next;
} RateEntry;

struct LynHttpServer {
    int port;
    char *host;
    Route *routes;
    int nroutes;
    int cap;
    StaticMount *mounts;
    int nmounts;
    RateRule *rules;
    int nrules;
    int rule_cap;
    RateEntry *entries;
    pthread_mutex_t rate_mu;
};

struct LynHttpRequest {
    char *method;
    char *path;
    char *query;
    char *body;
    int http10;
    char *hnames[LYN_MAX_HEADERS];
    char *hvalues[LYN_MAX_HEADERS];
    int nh;
    char *pnames[LYN_MAX_PARAMS];
    char *pvalues[LYN_MAX_PARAMS];
    int np;
};

/* --------------------------------------------------------------- server -- */
LynHttpServer *lyn_http_server_new(LynStr *host, int64_t port) {
    LynHttpServer *s = lyn_http_server();
    s->port = (int)port;
    s->host = strdup(host ? host->data : "0.0.0.0");
    return s;
}

int64_t lyn_http_listen(LynHttpServer *s) { return lyn_http_serve(s, s->port); }

LynHttpResponse *lyn_http_response_new(void) {
    return resp_new(200, "text/plain; charset=utf-8", NULL);
}

LynHttpResponse *lyn_http_res_body(LynHttpResponse *r, int64_t kind, LynStr *body) {
    if (!r) return NULL;
    free(r->ctype);
    r->ctype = strdup(kind == 1 ? "application/json; charset=utf-8"
                                : kind == 2 ? "text/html; charset=utf-8"
                                            : "text/plain; charset=utf-8");
    free(r->body);
    r->blen = body ? (size_t)body->len : 0;
    r->body = (char *)malloc(r->blen + 1);
    if (body) memcpy(r->body, body->data, r->blen);
    r->body[r->blen] = 0;
    return r;
}

LynHttpResponse *lyn_http_res_status(LynHttpResponse *r, int64_t status) {
    if (r) r->status = (int)status;
    return r;
}

int64_t lyn_http_status(LynHttpResponse *r) { return r ? r->status : 0; }

LynStr *lyn_http_body_text(LynHttpResponse *r) {
    if (!r || !r->body) return lyn_str_empty();
    return lyn_str_newn(r->body, r->blen);
}

LynStr *lyn_http_header_get(LynHttpResponse *r, LynStr *name) {
    if (!r || !name) return lyn_str_empty();
    for (int i = 0; i < r->nh; i++)
        if (r->hnames[i] && strcasecmp(r->hnames[i], name->data) == 0)
            return lyn_str_new(r->hvalues[i] ? r->hvalues[i] : "");
    return lyn_str_empty();
}

LynHttpResponse *lyn_http_client_response(int64_t status, const char *body,
                                          size_t len) {
    LynHttpResponse *r = (LynHttpResponse *)lyn_obj_new(sizeof(LynHttpResponse),
                                                        resp_drop);
    r->status = (int)status;
    r->ctype = strdup("application/octet-stream");
    r->blen = len;
    r->body = (char *)malloc(len + 1);
    if (len) memcpy(r->body, body, len);
    r->body[len] = 0;
    return r;
}

LynHttpServer *lyn_http_server(void) {
    LynHttpServer *s = (LynHttpServer *)calloc(1, sizeof(LynHttpServer));
    s->cap = 32;
    s->routes = (Route *)calloc((size_t)s->cap, sizeof(Route));
    s->mounts = (StaticMount *)calloc(32, sizeof(StaticMount));
    pthread_mutex_init(&s->rate_mu, NULL);
    return s;
}

static char **split_segments(const char *path, int *count) {
    char **out = (char **)calloc(64, sizeof(char *));
    int n = 0;
    const char *p = path;
    while (*p == '/') p++;
    while (*p && n < 64) {
        const char *q = strchr(p, '/');
        size_t len = q ? (size_t)(q - p) : strlen(p);
        char *seg = (char *)malloc(len + 1);
        memcpy(seg, p, len);
        seg[len] = 0;
        out[n++] = seg;
        if (!q) break;
        p = q + 1;
    }
    *count = n;
    return out;
}

void lyn_http_route(LynHttpServer *s, const char *method, const char *pattern,
                    LynHandler h) {
    if (s->nroutes == s->cap) {
        s->cap *= 2;
        s->routes = (Route *)realloc(s->routes, sizeof(Route) * (size_t)s->cap);
    }
    Route *r = &s->routes[s->nroutes++];
    r->method = strdup(method);
    r->pattern = strdup(pattern);
    r->segs = split_segments(pattern, &r->nsegs);
    r->handler = h;
    r->henv = NULL;
    r->env = NULL;
}

void lyn_http_route_env(LynHttpServer *s, const char *method, const char *pattern,
                        LynHandlerEnv h, void *env) {
    if (s->nroutes == s->cap) {
        s->cap *= 2;
        s->routes = (Route *)realloc(s->routes, sizeof(Route) * (size_t)s->cap);
    }
    Route *r = &s->routes[s->nroutes++];
    r->method = strdup(method);
    r->pattern = strdup(pattern);
    r->segs = split_segments(pattern, &r->nsegs);
    r->handler = NULL;
    r->henv = h;
    r->env = env;
}

void lyn_http_rate_limit(LynHttpServer *s, const char *prefix, int64_t max_requests,
                         int64_t window_sec) {
    if (max_requests <= 0 || window_sec <= 0) return;
    if (s->nrules == s->rule_cap) {
        s->rule_cap = s->rule_cap ? s->rule_cap * 2 : 8;
        s->rules = (RateRule *)realloc(s->rules, sizeof(RateRule) * (size_t)s->rule_cap);
    }
    RateRule *r = &s->rules[s->nrules++];
    r->prefix = strdup(prefix ? prefix : "");
    r->max = (double)max_requests;
    r->window_ms = window_sec * 1000;
}

/* Token bucket keyed by (client IP, matching prefix). Thread-safe. */
static int rate_allow(LynHttpServer *s, const char *ip, const char *path) {
    if (!s || s->nrules == 0) return 1;
    const RateRule *rule = NULL;
    size_t best = 0;
    for (int i = 0; i < s->nrules; i++) {
        size_t n = strlen(s->rules[i].prefix);
        if (n >= best && strncmp(path, s->rules[i].prefix, n) == 0) {
            rule = &s->rules[i];
            best = n;
        }
    }
    if (!rule) return 1;
    int64_t now = lyn_now_ms();
    int allow = 0;
    pthread_mutex_lock(&s->rate_mu);
    RateEntry *e = s->entries;
    while (e && !(e->prefix == rule->prefix && strcmp(e->ip, ip) == 0)) e = e->next;
    if (!e) {
        e = (RateEntry *)calloc(1, sizeof(RateEntry));
        snprintf(e->ip, sizeof e->ip, "%s", ip);
        e->prefix = rule->prefix;
        e->tokens = rule->max;
        e->last_ms = now;
        e->next = s->entries;
        s->entries = e;
    }
    int64_t elapsed = now - e->last_ms;
    if (elapsed > 0) {
        e->tokens += (double)elapsed * rule->max / (double)rule->window_ms;
        if (e->tokens > rule->max) e->tokens = rule->max;
        e->last_ms = now;
    }
    if (e->tokens >= 1.0) {
        e->tokens -= 1.0;
        allow = 1;
    }
    pthread_mutex_unlock(&s->rate_mu);
    return allow;
}

void lyn_http_static(LynHttpServer *s, const char *prefix, const char *dir) {
    s->mounts[s->nmounts].prefix = strdup(prefix);
    s->mounts[s->nmounts].dir = strdup(dir);
    s->nmounts++;
}

/* ------------------------------------------------------------ response --- */
static void resp_drop(void *p) {
    LynHttpResponse *r = (LynHttpResponse *)p;
    free(r->ctype);
    free(r->body);
    for (int i = 0; i < r->nh; i++) {
        free(r->hnames[i]);
        free(r->hvalues[i]);
    }
    if (r->events) lyn_release_((void *)r->events);
}

static LynHttpResponse *resp_new(int status, const char *ctype, LynStr *body) {
    LynHttpResponse *r = (LynHttpResponse *)lyn_obj_new(sizeof(LynHttpResponse),
                                                        resp_drop);
    r->status = status;
    r->ctype = strdup(ctype);
    if (body) {
        r->blen = (size_t)body->len;
        r->body = (char *)malloc(r->blen + 1);
        memcpy(r->body, body->data, r->blen);
        r->body[r->blen] = 0;
    } else {
        r->body = strdup("");
    }
    return r;
}

LynHttpResponse *lyn_http_json(int64_t status, LynStr *body) {
    return resp_new((int)status, "application/json; charset=utf-8", body);
}
LynHttpResponse *lyn_http_text(int64_t status, LynStr *body) {
    return resp_new((int)status, "text/plain; charset=utf-8", body);
}
LynHttpResponse *lyn_http_html(int64_t status, LynStr *body) {
    return resp_new((int)status, "text/html; charset=utf-8", body);
}

static void resp_header_c(LynHttpResponse *r, const char *n, const char *v) {
    if (!r || r->nh >= LYN_MAX_HEADERS) return;
    r->hnames[r->nh] = strdup(n);
    r->hvalues[r->nh] = strdup(v);
    r->nh++;
}

LynHttpResponse *lyn_http_redirect(LynStr *url) {
    LynHttpResponse *r = resp_new(302, "text/plain; charset=utf-8", url);
    resp_header_c(r, "Location", url ? url->data : "/");
    return r;
}

LynHttpResponse *lyn_http_sse(LynList *events) {
    LynHttpResponse *r = resp_new(200, "text/event-stream; charset=utf-8", NULL);
    r->sse = 1;
    r->events = LYN_RETAIN(events);
    return r;
}

void lyn_http_header(LynHttpResponse *r, LynStr *name, LynStr *value) {
    if (!r || r->nh >= LYN_MAX_HEADERS) return;
    r->hnames[r->nh] = strdup(name ? name->data : "");
    r->hvalues[r->nh] = strdup(value ? value->data : "");
    r->nh++;
}

void lyn_http_cors(LynHttpResponse *r, LynStr *origin) {
    resp_header_c(r, "Access-Control-Allow-Origin",
                  origin && origin->len ? origin->data : "*");
    resp_header_c(r, "Access-Control-Allow-Headers",
                  "Content-Type, Authorization");
    resp_header_c(r, "Access-Control-Allow-Methods",
                  "GET, POST, PUT, DELETE, OPTIONS");
}

/* ------------------------------------------------------------- request --- */
LynStr *lyn_req_method(LynHttpRequest *r) {
    return lyn_str_new(r && r->method ? r->method : "GET");
}
LynStr *lyn_req_path(LynHttpRequest *r) {
    return lyn_str_new(r && r->path ? r->path : "/");
}
LynStr *lyn_req_body(LynHttpRequest *r) {
    return lyn_str_new(r && r->body ? r->body : "");
}

static const char *hdr_find(LynHttpRequest *r, const char *name) {
    for (int i = 0; i < r->nh; i++)
        if (strcasecmp(r->hnames[i], name) == 0) return r->hvalues[i];
    return NULL;
}

LynStr *lyn_req_header(LynHttpRequest *r, LynStr *name) {
    if (!r || !name) return lyn_str_empty();
    const char *v = hdr_find(r, name->data);
    return lyn_str_new(v ? v : "");
}

static const char *url_decode(const char *s, size_t n, char *out, size_t outcap) {
    size_t o = 0;
    for (size_t i = 0; i < n && o + 1 < outcap; i++) {
        if (s[i] == '%' && i + 2 < n && isxdigit((unsigned char)s[i + 1]) &&
            isxdigit((unsigned char)s[i + 2])) {
            char hex[3] = {s[i + 1], s[i + 2], 0};
            out[o++] = (char)strtol(hex, NULL, 16);
            i += 2;
        } else if (s[i] == '+') {
            out[o++] = ' ';
        } else {
            out[o++] = s[i];
        }
    }
    out[o] = 0;
    return out;
}

LynOpt *lyn_req_query(LynHttpRequest *r, LynStr *name) {
    if (!r || !r->query || !name) return lyn_opt_none();
    const char *p = r->query;
    while (*p) {
        const char *amp = strchr(p, '&');
        size_t len = amp ? (size_t)(amp - p) : strlen(p);
        const char *eq = memchr(p, '=', len);
        size_t klen = eq ? (size_t)(eq - p) : len;
        if (klen == (size_t)name->len && memcmp(p, name->data, klen) == 0) {
            char buf[1024];
            const char *v = eq ? eq + 1 : "";
            size_t vlen = eq ? len - klen - 1 : 0;
            url_decode(v, vlen, buf, sizeof buf);
            LynStr *s = lyn_str_new(buf);
            LynOpt *o = lyn_opt_some(lyn_val_ptr(s));
            lyn_release_(s);
            return o;
        }
        if (!amp) break;
        p = amp + 1;
    }
    return lyn_opt_none();
}

LynOpt *lyn_req_param(LynHttpRequest *r, LynStr *name) {
    if (!r || !name) return lyn_opt_none();
    for (int i = 0; i < r->np; i++)
        if (strcmp(r->pnames[i], name->data) == 0) {
            LynStr *s = lyn_str_new(r->pvalues[i]);
            LynOpt *o = lyn_opt_some(lyn_val_ptr(s));
            lyn_release_(s);
            return o;
        }
    return lyn_opt_none();
}

/* -------------------------------------------------------------- routing -- */
static Route *match_route(LynHttpServer *s, LynHttpRequest *req) {
    int n = 0;
    char **segs = split_segments(req->path, &n);
    Route *found = NULL;
    for (int i = 0; i < s->nroutes && !found; i++) {
        Route *r = &s->routes[i];
        if (strcmp(r->method, req->method) != 0 && strcmp(r->method, "*") != 0)
            continue;
        if (r->nsegs != n) continue;
        int ok = 1;
        for (int k = 0; k < n && ok; k++) {
            if (r->segs[k][0] == ':') continue;
            if (strcmp(r->segs[k], segs[k]) != 0) ok = 0;
        }
        if (!ok) continue;
        req->np = 0;
        for (int k = 0; k < n && req->np < LYN_MAX_PARAMS; k++) {
            if (r->segs[k][0] != ':') continue;
            req->pnames[req->np] = r->segs[k] + 1;
            char buf[1024];
            url_decode(segs[k], strlen(segs[k]), buf, sizeof buf);
            req->pvalues[req->np] = strdup(buf);
            req->np++;
        }
        found = r;
    }
    for (int i = 0; i < n; i++) free(segs[i]);
    free(segs);
    return found;
}

static const char *ctype_for(const char *path) {
    const char *dot = strrchr(path, '.');
    if (!dot) return "application/octet-stream";
    if (!strcmp(dot, ".html")) return "text/html; charset=utf-8";
    if (!strcmp(dot, ".css")) return "text/css; charset=utf-8";
    if (!strcmp(dot, ".js")) return "application/javascript; charset=utf-8";
    if (!strcmp(dot, ".json")) return "application/json; charset=utf-8";
    if (!strcmp(dot, ".svg")) return "image/svg+xml";
    if (!strcmp(dot, ".png")) return "image/png";
    if (!strcmp(dot, ".ico")) return "image/x-icon";
    if (!strcmp(dot, ".woff2")) return "font/woff2";
    return "text/plain; charset=utf-8";
}

static LynHttpResponse *serve_static(LynHttpServer *s, LynHttpRequest *req) {
    for (int i = 0; i < s->nmounts; i++) {
        StaticMount *m = &s->mounts[i];
        size_t plen = strlen(m->prefix);
        if (plen && strncmp(req->path, m->prefix, plen) != 0) continue;
        const char *rel = req->path + plen;
        while (*rel == '/') rel++;
        if (strstr(rel, "..")) return NULL;
        char full[2048];
        snprintf(full, sizeof full, "%s/%s", m->dir, rel);
        struct stat st;
        if (stat(full, &st) != 0 || !S_ISREG(st.st_mode)) continue;
        FILE *f = fopen(full, "rb");
        if (!f) continue;
        char *buf = (char *)malloc((size_t)st.st_size + 1);
        size_t got = fread(buf, 1, (size_t)st.st_size, f);
        fclose(f);
        buf[got] = 0;
        LynHttpResponse *r = resp_new(200, ctype_for(full), NULL);
        free(r->body);
        r->body = buf;
        r->blen = got;
        return r;
    }
    return NULL;
}

/* --------------------------------------------------------- connection ---- */
static char *find_bytes(char *buf, size_t len, const char *needle, size_t nlen) {
    if (nlen == 0 || len < nlen) return NULL;
    for (size_t i = 0; i + nlen <= len; i++)
        if (memcmp(buf + i, needle, nlen) == 0) return buf + i;
    return NULL;
}

static int read_request(int fd, LynHttpRequest *req, char **bufp, size_t *lenp,
                        size_t *capp) {
    if (!*bufp) {
        *capp = 65536;
        *bufp = (char *)malloc(*capp);
        if (!*bufp) return 400;
        *lenp = 0;
        (*bufp)[0] = 0;
    }
    char *buf = *bufp;
    size_t cap = *capp, len = *lenp;
    char *hdr_end = NULL;
    /* headers */
    for (;;) {
        hdr_end = find_bytes(buf, len, "\r\n\r\n", 4);
        if (hdr_end) break;
        if (len > 32768) return 413;
        if (len + 1 >= cap) return 413;
        ssize_t n = recv(fd, buf + len, cap - len - 1, 0);
        if (n == 0) return len > 0 ? 400 : 0;
        if (n < 0) return len > 0 ? 400 : 0;
        len += (size_t)n;
        buf[len] = 0;
    }
    size_t hdr_len = (size_t)(hdr_end - buf) + 4;
    if (hdr_len > 32768) return 413;

    /* request line */
    char *line_end = find_bytes(buf, hdr_len, "\r\n", 2);
    if (!line_end) return 400;
    *line_end = 0;
    char *sp1 = strchr(buf, ' ');
    if (!sp1 || sp1 == buf) return 400;
    *sp1 = 0;
    req->method = strdup(buf);
    char *target = sp1 + 1;
    char *sp2 = strchr(target, ' ');
    if (!sp2 || sp2 == target) return 400;
    *sp2 = 0;
    if (strncmp(sp2 + 1, "HTTP/", 5) != 0) return 400;
    req->http10 = strncmp(sp2 + 1, "HTTP/1.0", 8) == 0;
    char *q = strchr(target, '?');
    if (q) {
        *q = 0;
        req->query = strdup(q + 1);
    }
    req->path = strdup(target);

    /* headers */
    char *p = line_end + 2;
    int content_lengths = 0;
    while (p < buf + hdr_len) {
        char *e = find_bytes(p, (size_t)(buf + hdr_len - p), "\r\n", 2);
        if (!e || e == p) break;
        if (req->nh >= LYN_MAX_HEADERS) return 413;
        *e = 0;
        char *colon = strchr(p, ':');
        if (!colon || colon == p) return 400;
        *colon = 0;
        char *v = colon + 1;
        while (*v == ' ') v++;
        if (strcasecmp(p, "Content-Length") == 0) content_lengths++;
        if (strcasecmp(p, "Transfer-Encoding") == 0) return 400;
        req->hnames[req->nh] = strdup(p);
        req->hvalues[req->nh] = strdup(v);
        req->nh++;
        p = e + 2;
    }
    if (content_lengths > 1) return 400;

    /* body */
    size_t body_len = 0;
    const char *cl = hdr_find(req, "Content-Length");
    if (cl) {
        char *end = NULL;
        unsigned long long parsed = strtoull(cl, &end, 10);
        while (end && (*end == ' ' || *end == '\t')) end++;
        if (!end || end == cl || *end != 0) return 400;
        if (parsed > LYN_MAX_BODY) return 413;
        body_len = (size_t)parsed;
    }
    size_t have = len > hdr_len ? len - hdr_len : 0;
    char *body = (char *)malloc(body_len + 1);
    if (!body) return 400;
    if (have > body_len) have = body_len;
    if (have) memcpy(body, buf + hdr_len, have);
    while (have < body_len) {
        ssize_t n = recv(fd, body + have, body_len - have, 0);
        if (n <= 0) {
            free(body);
            return 400;
        }
        have += (size_t)n;
    }
    body[have] = 0;
    req->body = body;

    size_t consumed = hdr_len + body_len;
    size_t left = len > consumed ? len - consumed : 0;
    if (left) memmove(buf, buf + consumed, left);
    buf[left] = 0;
    *lenp = left;
    *capp = cap;
    *bufp = buf;
    return 1;
}

static void req_free(LynHttpRequest *req) {
    free(req->method);
    free(req->path);
    free(req->query);
    free(req->body);
    for (int i = 0; i < req->nh; i++) {
        free(req->hnames[i]);
        free(req->hvalues[i]);
    }
    for (int i = 0; i < req->np; i++) free(req->pvalues[i]);
}

static const char *status_text(int s) {
    switch (s) {
        case 200: return "OK";
        case 201: return "Created";
        case 204: return "No Content";
        case 301: return "Moved Permanently";
        case 302: return "Found";
        case 304: return "Not Modified";
        case 400: return "Bad Request";
        case 401: return "Unauthorized";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 409: return "Conflict";
        case 413: return "Payload Too Large";
        case 422: return "Unprocessable Entity";
        case 429: return "Too Many Requests";
        case 500: return "Internal Server Error";
        case 503: return "Service Unavailable";
        default: return "OK";
    }
}

static void send_all(int fd, const char *buf, size_t n) {
    size_t sent = 0;
    while (sent < n) {
        ssize_t w = send(fd, buf + sent, n - sent, MSG_NOSIGNAL);
        if (w <= 0) return;
        sent += (size_t)w;
    }
}

static void send_response(int fd, LynHttpResponse *r, int keep_alive) {
    char head[4096];
    int n = snprintf(head, sizeof head,
                     "HTTP/1.1 %d %s\r\nServer: lyn/1.0.1\r\nContent-Type: %s\r\n",
                     r->status, status_text(r->status), r->ctype);
    send_all(fd, head, (size_t)n);
    for (int i = 0; i < r->nh; i++) {
        n = snprintf(head, sizeof head, "%s: %s\r\n", r->hnames[i], r->hvalues[i]);
        send_all(fd, head, (size_t)n);
    }
    if (r->sse) {
        n = snprintf(head, sizeof head,
                     "Cache-Control: no-cache\r\nConnection: close\r\nX-Accel-Buffering: no\r\n\r\n");
        send_all(fd, head, (size_t)n);
        for (int64_t i = 0; r->events && i < r->events->len; i++) {
            LynValue v = r->events->items[i];
            const char *s = v.tag == LYN_TAG_PTR ? ((LynStr *)v.as.p)->data : "";
            size_t sl = v.tag == LYN_TAG_PTR ? (size_t)((LynStr *)v.as.p)->len : 0;
            send_all(fd, "data: ", 6);
            send_all(fd, s, sl);
            send_all(fd, "\n\n", 2);
            usleep(20000);
        }
        return;
    }
    n = snprintf(head, sizeof head, "Content-Length: %zu\r\nConnection: %s\r\n\r\n",
                 r->blen, keep_alive ? "keep-alive" : "close");
    send_all(fd, head, (size_t)n);
    if (r->blen) send_all(fd, r->body, r->blen);
}

static LynHttpResponse *error_response(int status, const char *msg) {
    char buf[512];
    snprintf(buf, sizeof buf, "{\"error\":\"%s\",\"status\":%d}", msg, status);
    LynStr *body = lyn_str_new(buf);
    LynHttpResponse *r = resp_new(status, "application/json; charset=utf-8", body);
    lyn_release_(body);
    return r;
}

static void resp_free(LynHttpResponse *resp) {
    lyn_release_((void *)resp);
}

static void handle_conn(LynHttpServer *s, int fd) {
    struct timeval tv = {5, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    char client_ip[64] = "unknown";
    struct sockaddr_in peer;
    socklen_t plen = sizeof peer;
    if (getpeername(fd, (struct sockaddr *)&peer, &plen) == 0)
        inet_ntop(AF_INET, &peer.sin_addr, client_ip, sizeof client_ip);
    char *pending = NULL;
    size_t pending_len = 0, pending_cap = 0;
    for (int round = 0; round < 100000; round++) {
        LynHttpRequest req;
        memset(&req, 0, sizeof req);
        int rr = read_request(fd, &req, &pending, &pending_len, &pending_cap);
        if (rr == 0) {
            req_free(&req);
            free(pending);
            return;
        }
        if (rr != 1) {
            LynHttpResponse *err = error_response(
                rr, rr == 413 ? "payload_too_large" : "bad_request");
            send_response(fd, err, 0);
            resp_free(err);
            req_free(&req);
            free(pending);
            return;
        }
        int keep = req.http10 ? 0 : 1;
        const char *conn = hdr_find(&req, "Connection");
        if (conn && strcasecmp(conn, "close") == 0) keep = 0;
        else if (conn && strcasecmp(conn, "keep-alive") == 0) keep = 1;

        LynHttpResponse *resp = NULL;
        if (!rate_allow(s, client_ip, req.path)) {
            resp = error_response(429, "rate_limited");
            resp_header_c(resp, "Retry-After", "1");
        } else if (strcmp(req.method, "OPTIONS") == 0) {
            resp = resp_new(204, "text/plain", NULL);
            lyn_http_cors(resp, NULL);
        } else {
            Route *r = match_route(s, &req);
            if (r) {
                resp = r->henv ? r->henv(r->env, &req) : r->handler(&req);
            } else {
                resp = serve_static(s, &req);
                if (!resp) resp = error_response(404, "not_found");
            }
        }
        if (!resp) resp = error_response(500, "handler_returned_null");
        if (resp->sse) keep = 0;
        send_response(fd, resp, keep);
        resp_free(resp);
        req_free(&req);
        if (!keep) {
            free(pending);
            return;
        }
    }
    free(pending);
}

/* ---------------------------------------------------------- thread pool -- */
typedef struct {
    int fd;
} Conn;

static struct {
    LynHttpServer *srv;
    Conn queue[4096];
    int head, tail, count;
    pthread_mutex_t mu;
    pthread_cond_t cv;
} g_pool;

static void *worker_main(void *arg) {
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&g_pool.mu);
        while (g_pool.count == 0) pthread_cond_wait(&g_pool.cv, &g_pool.mu);
        Conn c = g_pool.queue[g_pool.head];
        g_pool.head = (g_pool.head + 1) % 4096;
        g_pool.count--;
        pthread_mutex_unlock(&g_pool.mu);
        handle_conn(g_pool.srv, c.fd);
        close(c.fd);
    }
    return NULL;
}

int64_t lyn_http_serve(LynHttpServer *s, int64_t port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return 1;
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons((uint16_t)port);
    if (bind(fd, (struct sockaddr *)&addr, sizeof addr) != 0) {
        close(fd);
        return errno ? errno : 1;
    }
    if (listen(fd, 512) != 0) {
        close(fd);
        return 2;
    }
    g_pool.srv = s;
    pthread_mutex_init(&g_pool.mu, NULL);
    pthread_cond_init(&g_pool.cv, NULL);
    for (int i = 0; i < LYN_WORKERS; i++) {
        pthread_t t;
        pthread_create(&t, NULL, worker_main, NULL);
        pthread_detach(t);
    }
    printf("lyn: listening on http://0.0.0.0:%lld\n", (long long)port);
    fflush(stdout);
    for (;;) {
        int c = accept(fd, NULL, NULL);
        if (c < 0) {
            if (errno == EINTR) continue;
            break;
        }
        pthread_mutex_lock(&g_pool.mu);
        if (g_pool.count < 4096) {
            g_pool.queue[g_pool.tail] = (Conn){c};
            g_pool.tail = (g_pool.tail + 1) % 4096;
            g_pool.count++;
            pthread_cond_signal(&g_pool.cv);
            pthread_mutex_unlock(&g_pool.mu);
        } else {
            pthread_mutex_unlock(&g_pool.mu);
            close(c);
        }
    }
    close(fd);
    return 0;
}
