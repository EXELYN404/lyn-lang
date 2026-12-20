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

typedef struct WsRoute {
    char *path;
    LynFn handler;
} WsRoute;

struct LynWebSocket {
    int fd;
    pthread_mutex_t mu;
    int closed;
};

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
    WsRoute *ws_routes;
    int nws;
    int ws_cap;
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

void lyn_http_ws_route(LynHttpServer *s, const char *path, LynFn handler) {
    if (!s || !path || !handler.f.fn1) return;
    if (s->nws == s->ws_cap) {
        s->ws_cap = s->ws_cap ? s->ws_cap * 2 : 4;
        s->ws_routes = (WsRoute *)realloc(s->ws_routes,
                                          sizeof(WsRoute) * (size_t)s->ws_cap);
    }
    WsRoute *r = &s->ws_routes[s->nws++];
    r->path = strdup(path);
    r->handler = handler;
    if (r->handler.env) lyn_retain_(r->handler.env);
}

static WsRoute *match_ws(LynHttpServer *s, const char *path) {
    if (!s) return NULL;
    for (int i = 0; i < s->nws; i++)
        if (strcmp(s->ws_routes[i].path, path) == 0) return &s->ws_routes[i];
    return NULL;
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
                     "HTTP/1.1 %d %s\r\nServer: lyn/1.1.0\r\nContent-Type: %s\r\n",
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


/* ----------------------------------------------------------- websocket ---- */
typedef struct {
    uint32_t h[5];
    uint64_t len;
    unsigned char buf[64];
    size_t n;
} Sha1;

static uint32_t rol32(uint32_t x, int n) { return (x << n) | (x >> (32 - n)); }

static void sha1_block(Sha1 *s, const unsigned char *p) {
    uint32_t w[80];
    for (int i = 0; i < 16; i++)
        w[i] = ((uint32_t)p[i * 4] << 24) | ((uint32_t)p[i * 4 + 1] << 16) |
               ((uint32_t)p[i * 4 + 2] << 8) | p[i * 4 + 3];
    for (int i = 16; i < 80; i++)
        w[i] = rol32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    uint32_t a = s->h[0], b = s->h[1], c = s->h[2], d = s->h[3], e = s->h[4];
    for (int i = 0; i < 80; i++) {
        uint32_t f, k;
        if (i < 20) { f = (b & c) | ((~b) & d); k = 0x5A827999; }
        else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1; }
        else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDC; }
        else { f = b ^ c ^ d; k = 0xCA62C1D6; }
        uint32_t t = rol32(a, 5) + f + e + k + w[i];
        e = d; d = c; c = rol32(b, 30); b = a; a = t;
    }
    s->h[0] += a; s->h[1] += b; s->h[2] += c; s->h[3] += d; s->h[4] += e;
}

static void sha1_init(Sha1 *s) {
    s->h[0] = 0x67452301; s->h[1] = 0xEFCDAB89; s->h[2] = 0x98BADCFE;
    s->h[3] = 0x10325476; s->h[4] = 0xC3D2E1F0;
    s->len = 0; s->n = 0;
}

static void sha1_update(Sha1 *s, const void *data, size_t len) {
    const unsigned char *p = (const unsigned char *)data;
    s->len += len;
    while (len) {
        size_t take = 64 - s->n;
        if (take > len) take = len;
        memcpy(s->buf + s->n, p, take);
        s->n += take; p += take; len -= take;
        if (s->n == 64) { sha1_block(s, s->buf); s->n = 0; }
    }
}

static void sha1_final(Sha1 *s, unsigned char out[20]) {
    uint64_t bits = s->len * 8;
    unsigned char pad = 0x80;
    sha1_update(s, &pad, 1);
    unsigned char zero = 0;
    while (s->n != 56) sha1_update(s, &zero, 1);
    unsigned char lenbuf[8];
    for (int i = 0; i < 8; i++) lenbuf[i] = (unsigned char)(bits >> (56 - i * 8));
    sha1_update(s, lenbuf, 8);
    for (int i = 0; i < 5; i++) {
        out[i * 4] = (unsigned char)(s->h[i] >> 24);
        out[i * 4 + 1] = (unsigned char)(s->h[i] >> 16);
        out[i * 4 + 2] = (unsigned char)(s->h[i] >> 8);
        out[i * 4 + 3] = (unsigned char)s->h[i];
    }
}

static char *base64_encode(const unsigned char *data, size_t len) {
    static const char tbl[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t n = ((len + 2) / 3) * 4;
    char *out = (char *)malloc(n + 1);
    size_t j = 0;
    for (size_t i = 0; i < len; i += 3) {
        uint32_t v = (uint32_t)data[i] << 16;
        if (i + 1 < len) v |= (uint32_t)data[i + 1] << 8;
        if (i + 2 < len) v |= data[i + 2];
        out[j++] = tbl[(v >> 18) & 63];
        out[j++] = tbl[(v >> 12) & 63];
        out[j++] = i + 1 < len ? tbl[(v >> 6) & 63] : '=';
        out[j++] = i + 2 < len ? tbl[v & 63] : '=';
    }
    out[j] = 0;
    return out;
}

static int ws_send_frame(LynWebSocket *ws, int opcode, const char *data, size_t len) {
    if (!ws || ws->fd < 0 || ws->closed) return 0;
    unsigned char head[10];
    size_t hn = 0;
    head[hn++] = (unsigned char)(0x80 | (opcode & 0x0f));
    if (len < 126) {
        head[hn++] = (unsigned char)len;
    } else if (len <= 0xffff) {
        head[hn++] = 126;
        head[hn++] = (unsigned char)(len >> 8);
        head[hn++] = (unsigned char)len;
    } else {
        head[hn++] = 127;
        for (int i = 7; i >= 0; i--) head[hn++] = (unsigned char)((uint64_t)len >> (i * 8));
    }
    pthread_mutex_lock(&ws->mu);
    send_all(ws->fd, (const char *)head, hn);
    if (len) send_all(ws->fd, data, len);
    pthread_mutex_unlock(&ws->mu);
    return 1;
}

bool lyn_ws_send(LynWebSocket *ws, LynStr *text, int text_frame) {
    if (!text) return ws_send_frame(ws, text_frame ? 1 : 2, "", 0) != 0;
    return ws_send_frame(ws, text_frame ? 1 : 2, text->data, (size_t)text->len) != 0;
}

void lyn_ws_close(LynWebSocket *ws, int code, const char *reason) {
    if (!ws || ws->closed) return;
    unsigned char payload[128];
    size_t rn = reason ? strlen(reason) : 0;
    if (rn > 120) rn = 120;
    payload[0] = (unsigned char)(code >> 8);
    payload[1] = (unsigned char)code;
    if (rn) memcpy(payload + 2, reason, rn);
    ws_send_frame(ws, 8, (const char *)payload, rn + 2);
    ws->closed = 1;
    shutdown(ws->fd, SHUT_RDWR);
}

static int ws_read_exact(int fd, void *buf, size_t n) {
    size_t got = 0;
    while (got < n) {
        ssize_t r = recv(fd, (char *)buf + got, n - got, 0);
        if (r == 0) return 0;
        if (r < 0) { if (errno == EINTR) continue; return -1; }
        got += (size_t)r;
    }
    return 1;
}

static void ws_handle(LynHttpServer *s, int fd, LynHttpRequest *req, WsRoute *route) {
    (void)s;
    const char *key = hdr_find(req, "Sec-WebSocket-Key");
    if (!key) {
        const char *bad = "HTTP/1.1 400 Bad Request\r\nConnection: close\r\n\r\n";
        send_all(fd, bad, strlen(bad));
        return;
    }
    char concat[256];
    snprintf(concat, sizeof concat, "%s258EAFA5-E914-47DA-95CA-C5AB0DC85B11", key);
    Sha1 sh;
    sha1_init(&sh);
    sha1_update(&sh, concat, strlen(concat));
    unsigned char digest[20];
    sha1_final(&sh, digest);
    char *accept = base64_encode(digest, sizeof digest);
    char head[512];
    int n = snprintf(head, sizeof head,
                     "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\n"
                     "Connection: Upgrade\r\nSec-WebSocket-Accept: %s\r\n\r\n",
                     accept);
    free(accept);
    send_all(fd, head, (size_t)n);

    LynWebSocket ws;
    ws.fd = fd;
    ws.closed = 0;
    pthread_mutex_init(&ws.mu, NULL);
    for (;;) {
        unsigned char h[2];
        int rr = ws_read_exact(fd, h, 2);
        if (rr <= 0) break;
        int fin = h[0] & 0x80;
        int opcode = h[0] & 0x0f;
        int masked = h[1] & 0x80;
        uint64_t len = h[1] & 0x7f;
        if (len == 126) {
            unsigned char x[2];
            if (ws_read_exact(fd, x, 2) <= 0) break;
            len = ((uint64_t)x[0] << 8) | x[1];
        } else if (len == 127) {
            unsigned char x[8];
            if (ws_read_exact(fd, x, 8) <= 0) break;
            len = 0;
            for (int i = 0; i < 8; i++) len = (len << 8) | x[i];
        }
        if (len > 8 * 1024 * 1024) break;
        unsigned char mask[4] = {0, 0, 0, 0};
        if (masked && ws_read_exact(fd, mask, 4) <= 0) break;
        char *payload = (char *)malloc((size_t)len + 1);
        if (!payload) break;
        if (len && ws_read_exact(fd, payload, (size_t)len) <= 0) { free(payload); break; }
        if (masked)
            for (uint64_t i = 0; i < len; i++) payload[i] ^= (char)mask[i % 4];
        payload[len] = 0;
        if (opcode == 8) {
            lyn_ws_close(&ws, 1000, "normal");
            free(payload);
            break;
        }
        if (opcode == 9) {
            ws_send_frame(&ws, 10, payload, (size_t)len);
            free(payload);
            continue;
        }
        if (opcode == 10) { free(payload); continue; }
        if (opcode == 1 || opcode == 2) {
            LynStr *msg = lyn_str_newn(payload, (size_t)len);
            free(payload);
            LynValue out = lyn_val_void();
            if (route->handler.f.fn1) {
                if (route->handler.arity >= 2)
                    out = route->handler.f.fn2(route->handler.env,
                                               lyn_val_ptr(&ws), lyn_val_ptr(msg));
                else if (route->handler.arity == 1)
                    out = route->handler.f.fn1(route->handler.env, lyn_val_ptr(msg));
                else
                    out = route->handler.f.fn1(route->handler.env, lyn_val_void());
            }
            if (out.tag == LYN_TAG_PTR && out.as.p) lyn_release_(out.as.p);
            lyn_release_((void *)msg);
            if (ws.closed) break;
            (void)fin;
            continue;
        }
        free(payload);
        lyn_ws_close(&ws, 1003, "unsupported");
        break;
    }
    ws.closed = 1;
    pthread_mutex_destroy(&ws.mu);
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
        const char *upgrade = hdr_find(&req, "Upgrade");
        WsRoute *wsr = match_ws(s, req.path);
        if (upgrade && wsr && strcasecmp(upgrade, "websocket") == 0) {
            ws_handle(s, fd, &req, wsr);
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
