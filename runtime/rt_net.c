/* rt_net.c — native outbound HTTP/HTTPS client backed by libcurl. */
#include "lyn_runtime.h"

#include <ctype.h>
#include <pthread.h>
#include <time.h>

#if !defined(LYN_DISABLE_CURL) && defined(__has_include)
#  if __has_include(<curl/curl.h>)
#    include <curl/curl.h>
#    define LYN_HAS_CURL 1
#  endif
#endif

static int64_t g_timeout_ms = 30000;
static int g_retry_max = 0;
static int64_t g_retry_backoff_ms = 200;
static pthread_mutex_t g_timeout_mu = PTHREAD_MUTEX_INITIALIZER;
#ifdef LYN_HAS_CURL
static pthread_mutex_t g_share_mu = PTHREAD_MUTEX_INITIALIZER;
static CURLSH *g_share = NULL;
static pthread_once_t g_share_once = PTHREAD_ONCE_INIT;
#endif

void lyn_http_set_timeout(int64_t ms) {
    if (ms <= 0) return;
    pthread_mutex_lock(&g_timeout_mu);
    g_timeout_ms = ms;
    pthread_mutex_unlock(&g_timeout_mu);
}

void lyn_http_set_retry(int64_t max_retries, int64_t backoff_ms) {
    g_retry_max = max_retries > 0 ? (int)max_retries : 0;
    g_retry_backoff_ms = backoff_ms > 0 ? backoff_ms : 200;
}

#ifdef LYN_HAS_CURL
static void share_lock(CURL *handle, curl_lock_data data, curl_lock_access access,
                       void *userptr) {
    (void)handle; (void)data; (void)access; (void)userptr;
    pthread_mutex_lock(&g_share_mu);
}
static void share_unlock(CURL *handle, curl_lock_data data, void *userptr) {
    (void)handle; (void)data; (void)userptr;
    pthread_mutex_unlock(&g_share_mu);
}
static void share_init(void) {
    g_share = curl_share_init();
    if (!g_share) return;
    curl_share_setopt(g_share, CURLSHOPT_LOCKFUNC, share_lock);
    curl_share_setopt(g_share, CURLSHOPT_UNLOCKFUNC, share_unlock);
    curl_share_setopt(g_share, CURLSHOPT_SHARE, CURL_LOCK_DATA_DNS);
    curl_share_setopt(g_share, CURLSHOPT_SHARE, CURL_LOCK_DATA_SSL_SESSION);
#ifdef CURL_LOCK_DATA_CONNECT
    curl_share_setopt(g_share, CURLSHOPT_SHARE, CURL_LOCK_DATA_CONNECT);
#endif
}
#endif

#ifdef LYN_HAS_CURL
static int64_t net_timeout_ms(void) {
    pthread_mutex_lock(&g_timeout_mu);
    int64_t ms = g_timeout_ms;
    pthread_mutex_unlock(&g_timeout_mu);
    return ms;
}
#endif

#ifdef LYN_HAS_CURL
typedef struct {
    char *data;
    size_t len;
    size_t cap;
} NetBuf;

static int buf_reserve(NetBuf *b, size_t extra) {
    if (b->len + extra + 1 <= b->cap) return 0;
    size_t cap = b->cap ? b->cap : 4096;
    while (cap < b->len + extra + 1) cap *= 2;
    char *p = (char *)realloc(b->data, cap);
    if (!p) return -1;
    b->data = p;
    b->cap = cap;
    return 0;
}

static size_t write_body(void *ptr, size_t size, size_t nmemb, void *userdata) {
    NetBuf *b = (NetBuf *)userdata;
    size_t n = size * nmemb;
    if (buf_reserve(b, n) != 0) return 0;
    memcpy(b->data + b->len, ptr, n);
    b->len += n;
    b->data[b->len] = 0;
    return n;
}

static size_t write_header(void *ptr, size_t size, size_t nmemb, void *userdata) {
    LynHttpResponse *r = (LynHttpResponse *)userdata;
    size_t n = size * nmemb;
    char *line = (char *)malloc(n + 1);
    if (!line) return 0;
    memcpy(line, ptr, n);
    line[n] = 0;
    char *end = line + strlen(line);
    while (end > line && (end[-1] == '\r' || end[-1] == '\n')) *--end = 0;
    if (!strncasecmp(line, "HTTP/", 5)) {
        char *sp = strchr(line, ' ');
        if (sp) r->status = atoi(sp + 1);
        free(line);
        return n;
    }
    char *colon = strchr(line, ':');
    if (colon && r->nh < 64) {
        *colon = 0;
        char *v = colon + 1;
        while (*v == ' ' || *v == '\t') v++;
        r->hnames[r->nh] = strdup(line);
        r->hvalues[r->nh] = strdup(v);
        if (r->hnames[r->nh] && r->hvalues[r->nh]) r->nh++;
    }
    free(line);
    return n;
}

static struct curl_slist *build_headers(LynMap *headers) {
    struct curl_slist *list = NULL;
    if (!headers) return list;
    for (int64_t i = 0; i < headers->cap; i++) {
        LynMapEntry *e = &headers->entries[i];
        if (e->state != 1 || e->key.tag != LYN_TAG_PTR || e->val.tag != LYN_TAG_PTR)
            continue;
        LynStr *k = (LynStr *)e->key.as.p;
        LynStr *v = (LynStr *)e->val.as.p;
        if (!k || !v) continue;
        size_t n = (size_t)k->len + (size_t)v->len + 3;
        char *line = (char *)malloc(n);
        if (!line) continue;
        snprintf(line, n, "%s: %s", k->data, v->data);
        list = curl_slist_append(list, line);
        free(line);
    }
    return list;
}

static void resp_clear_headers(LynHttpResponse *r) {
    for (int i = 0; i < r->nh; i++) {
        free(r->hnames[i]);
        free(r->hvalues[i]);
        r->hnames[i] = NULL;
        r->hvalues[i] = NULL;
    }
    r->nh = 0;
}

static LynRes *request(LynStr *url, LynStr *body, LynMap *headers, int post,
                       LynFn *stream) {
    if (!url || !url->data[0]) return lyn_res_err_owned(lyn_str_new("http: empty URL"));
    CURL *c = curl_easy_init();
    if (!c) return lyn_res_err_owned(lyn_str_new("http: cannot initialize libcurl"));
    pthread_once(&g_share_once, share_init);
    if (g_share) curl_easy_setopt(c, CURLOPT_SHARE, g_share);

    LynHttpResponse *resp = lyn_http_client_response(0, "", 0);

    NetBuf out;
    memset(&out, 0, sizeof out);
    struct curl_slist *hdrs = build_headers(headers);
    char errbuf[CURL_ERROR_SIZE];
    errbuf[0] = 0;
    curl_easy_setopt(c, CURLOPT_URL, (char *)url->data);
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(c, CURLOPT_MAXREDIRS, 8L);
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(c, CURLOPT_SSL_VERIFYHOST, 2L);
    curl_easy_setopt(c, CURLOPT_USERAGENT, "lyn/1.3.0");
    curl_easy_setopt(c, CURLOPT_TIMEOUT_MS, (long)net_timeout_ms());
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT_MS, (long)net_timeout_ms());
    curl_easy_setopt(c, CURLOPT_ERRORBUFFER, errbuf);
    if (hdrs) curl_easy_setopt(c, CURLOPT_HTTPHEADER, hdrs);
    curl_easy_setopt(c, CURLOPT_HEADERFUNCTION, write_header);
    curl_easy_setopt(c, CURLOPT_HEADERDATA, resp);
    if (post) {
        const char *data = body ? (char *)body->data : "";
        curl_easy_setopt(c, CURLOPT_POST, 1L);
        curl_easy_setopt(c, CURLOPT_POSTFIELDS, data);
        curl_easy_setopt(c, CURLOPT_POSTFIELDSIZE, (long)(body ? body->len : 0));
    }
    if (stream) {
        /* Stream chunks through the Lyn callback. */
        curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, NULL);
    } else {
        curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, write_body);
        curl_easy_setopt(c, CURLOPT_WRITEDATA, &out);
    }
    CURLcode rc = CURLE_OK;
    int attempt = 0;
    for (;;) {
        out.len = 0;
        if (out.data) out.data[0] = 0;
        resp_clear_headers(resp);
        rc = curl_easy_perform(c);
        if (rc == CURLE_OK || attempt >= g_retry_max) break;
        attempt++;
        struct timespec ts;
        ts.tv_sec = (time_t)(g_retry_backoff_ms / 1000);
        ts.tv_nsec = (long)((g_retry_backoff_ms % 1000) * 1000000L);
        nanosleep(&ts, NULL);
    }
    if (rc != CURLE_OK) {
        LynStr *s = lyn_str_new_parts(
            (const char *const[]){"http: ", errbuf[0] ? errbuf : curl_easy_strerror(rc)},
            2);
        if (hdrs) curl_slist_free_all(hdrs);
        curl_easy_cleanup(c);
        free(out.data);
        lyn_release_((void *)resp);
        return lyn_res_err_owned(s);
    }
    long status = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &status);
    if (hdrs) curl_slist_free_all(hdrs);
    curl_easy_cleanup(c);
    if (out.data) {
        LynHttpResponse *fresh = lyn_http_client_response(status, out.data, out.len);
        /* transfer captured headers and status */
        for (int i = 0; i < resp->nh && i < 64; i++) {
            fresh->hnames[i] = strdup(resp->hnames[i] ? resp->hnames[i] : "");
            fresh->hvalues[i] = strdup(resp->hvalues[i] ? resp->hvalues[i] : "");
        }
        fresh->nh = resp->nh;
        lyn_release_((void *)resp);
        resp = fresh;
    }
    free(out.data);
    LynRes *result = lyn_res_ok(lyn_val_ptr((void *)resp));
    lyn_release_((void *)resp);
    return result;
}

LynRes *lyn_http_client_get(LynStr *url, LynMap *headers) {
    return request(url, NULL, headers, 0, NULL);
}

LynRes *lyn_http_client_post(LynStr *url, LynStr *body, LynMap *headers) {
    return request(url, body, headers, 1, NULL);
}

typedef struct {
    LynFn fn;
    int ok;
} StreamCtx;

static size_t write_stream(void *ptr, size_t size, size_t nmemb, void *userdata) {
    StreamCtx *ctx = (StreamCtx *)userdata;
    size_t n = size * nmemb;
    LynStr *chunk = lyn_str_newn((const char *)ptr, n);
    LynValue r = ctx->fn.f.fn1(ctx->fn.env, lyn_val_ptr((void *)chunk));
    bool keep = r.tag == LYN_TAG_BOOL ? r.as.b : true;
    lyn_release_((void *)chunk);
    if (!keep) {
        ctx->ok = 0;
        return 0;
    }
    return n;
}

LynRes *lyn_http_client_stream_post(LynStr *url, LynStr *body, LynMap *headers,
                                    LynFn on_chunk) {
    if (!on_chunk.f.fn1)
        return lyn_res_err_owned(lyn_str_new("http: stream callback is empty"));
    if (!url || !url->data[0]) return lyn_res_err_owned(lyn_str_new("http: empty URL"));
    CURL *c = curl_easy_init();
    if (!c) return lyn_res_err_owned(lyn_str_new("http: cannot initialize libcurl"));
    pthread_once(&g_share_once, share_init);
    if (g_share) curl_easy_setopt(c, CURLOPT_SHARE, g_share);
    struct curl_slist *hdrs = build_headers(headers);
    char errbuf[CURL_ERROR_SIZE];
    errbuf[0] = 0;
    StreamCtx ctx;
    ctx.fn = on_chunk;
    ctx.ok = 1;
    curl_easy_setopt(c, CURLOPT_URL, (char *)url->data);
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(c, CURLOPT_SSL_VERIFYHOST, 2L);
    curl_easy_setopt(c, CURLOPT_USERAGENT, "lyn/1.3.0");
    curl_easy_setopt(c, CURLOPT_TIMEOUT_MS, (long)net_timeout_ms());
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT_MS, (long)net_timeout_ms());
    curl_easy_setopt(c, CURLOPT_ERRORBUFFER, errbuf);
    curl_easy_setopt(c, CURLOPT_POST, 1L);
    curl_easy_setopt(c, CURLOPT_POSTFIELDS, body ? (char *)body->data : "");
    curl_easy_setopt(c, CURLOPT_POSTFIELDSIZE, (long)(body ? body->len : 0));
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, write_stream);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &ctx);
    if (hdrs) curl_easy_setopt(c, CURLOPT_HTTPHEADER, hdrs);
    CURLcode rc = curl_easy_perform(c);
    long status = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &status);
    if (hdrs) curl_slist_free_all(hdrs);
    curl_easy_cleanup(c);
    if (rc != CURLE_OK) {
        LynStr *s = lyn_str_new_parts(
            (const char *const[]){"http: ", errbuf[0] ? errbuf : curl_easy_strerror(rc)},
            2);
        return lyn_res_err_owned(s);
    }
    if (!ctx.ok) return lyn_res_err_owned(lyn_str_new("http: stream callback stopped"));
    return lyn_res_ok(lyn_val_int(status));
}

#else /* LYN_HAS_CURL */

LynRes *lyn_http_client_get(LynStr *url, LynMap *headers) {
    (void)url; (void)headers;
    return lyn_res_err_owned(lyn_str_new("http: libcurl/TLS support is not installed"));
}
LynRes *lyn_http_client_post(LynStr *url, LynStr *body, LynMap *headers) {
    (void)url; (void)body; (void)headers;
    return lyn_res_err_owned(lyn_str_new("http: libcurl/TLS support is not installed"));
}
LynRes *lyn_http_client_stream_post(LynStr *url, LynStr *body, LynMap *headers,
                                    LynFn on_chunk) {
    (void)url; (void)body; (void)headers; (void)on_chunk;
    return lyn_res_err_owned(lyn_str_new("http: libcurl/TLS support is not installed"));
}

#endif
