/* rt_std.c — standard-library helpers: assertions, time, sync, process, regex, log. */
#include "lyn_runtime.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <regex.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* ---------------------------------------------------------- assertions ---- */
void lyn_assert(bool cond, const char *msg, const char *file, int line) {
    if (!cond) lyn_panic("assert", msg ? msg : "assertion failed", file, line);
}

void lyn_assert_eq_int(int64_t a, int64_t b, const char *file, int line) {
    if (a != b) {
        char msg[160];
        snprintf(msg, sizeof msg, "assert_eq: %lld != %lld", (long long)a,
                 (long long)b);
        lyn_panic("assert_eq", msg, file, line);
    }
}

void lyn_assert_eq_float(double a, double b, const char *file, int line) {
    double d = a - b;
    if (d < 0) d = -d;
    if (d > 1e-9) {
        char msg[200];
        snprintf(msg, sizeof msg, "assert_eq: %.17g != %.17g", a, b);
        lyn_panic("assert_eq", msg, file, line);
    }
}

void lyn_assert_eq_str(LynStr *a, LynStr *b, const char *file, int line) {
    const char *as = a ? a->data : "";
    const char *bs = b ? b->data : "";
    if (strcmp(as, bs) != 0) {
        char msg[512];
        snprintf(msg, sizeof msg, "assert_eq: \"%s\" != \"%s\"", as, bs);
        lyn_panic("assert_eq", msg, file, line);
    }
}

void lyn_assert_eq_ptr(void *a, void *b, const char *file, int line) {
    if (a != b) lyn_panic("assert_eq", "assert_eq: pointer mismatch", file, line);
}

/* ---------------------------------------------------------------- time ---- */
static int64_t clock_ms(clockid_t id) {
    struct timespec ts;
    clock_gettime(id, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

int64_t lyn_time_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

int64_t lyn_time_unix_sec(void) { return (int64_t)time(NULL); }
int64_t lyn_time_unix_ms(void) { return clock_ms(CLOCK_REALTIME); }

LynStr *lyn_time_iso8601(int64_t unix_ms) {
    time_t sec = (time_t)(unix_ms / 1000);
    int ms = (int)(unix_ms % 1000);
    if (ms < 0) { ms += 1000; sec--; }
    struct tm tmv;
    gmtime_r(&sec, &tmv);
    char buf[80];
    snprintf(buf, sizeof buf, "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ",
             tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday, tmv.tm_hour,
             tmv.tm_min, tmv.tm_sec, ms);
    return lyn_str_new(buf);
}

LynStr *lyn_time_iso8601_now(void) { return lyn_time_iso8601(lyn_time_unix_ms()); }

void lyn_time_sleep_ms(int64_t ms) {
    if (ms <= 0) return;
    struct timespec ts;
    ts.tv_sec = (time_t)(ms / 1000);
    ts.tv_nsec = (long)((ms % 1000) * 1000000L);
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {}
}

/* ---------------------------------------------------------------- sync ---- */
struct LynMutex {
    LynRef ref;
    pthread_mutex_t mu;
    LynValue value;
    int tag;
};

static void mutex_drop(void *self) {
    LynMutex *m = (LynMutex *)self;
    if (m->value.tag == LYN_TAG_PTR && m->value.as.p)
        lyn_release_(m->value.as.p);
    pthread_mutex_destroy(&m->mu);
}

LynMutex *lyn_mutex_new(LynValue init, int tag) {
    LynMutex *m = (LynMutex *)lyn_obj_new(sizeof(LynMutex), mutex_drop);
    pthread_mutex_init(&m->mu, NULL);
    m->tag = tag;
    m->value = init;
    if (init.tag == LYN_TAG_PTR && init.as.p) lyn_retain_(init.as.p);
    return m;
}

LynValue lyn_mutex_lock(LynMutex *m) {
    if (!m) return lyn_val_void();
    pthread_mutex_lock(&m->mu);
    LynValue v = m->value;
    if (v.tag == LYN_TAG_PTR && v.as.p) lyn_retain_(v.as.p);
    return v;
}

void lyn_mutex_unlock(LynMutex *m) {
    if (m) pthread_mutex_unlock(&m->mu);
}

LynValue lyn_mutex_with_lock(LynMutex *m, LynFn f) {
    if (!m) return lyn_val_void();
    pthread_mutex_lock(&m->mu);
    LynValue out = lyn_val_void();
    if (f.f.fn1) {
        if (f.arity >= 1) out = f.f.fn1(f.env, m->value);
        else out = f.f.fn1(f.env, lyn_val_void());
    }
    pthread_mutex_unlock(&m->mu);
    return out;
}

/* ------------------------------------------------------------- process ---- */
static void process_drop(void *self) {
    LynProcessOutput *o = (LynProcessOutput *)self;
    if (o->stdout_text) lyn_release_(o->stdout_text);
    if (o->stderr_text) lyn_release_(o->stderr_text);
}

typedef struct {
    char *data;
    size_t len, cap;
} Buf;

static int buf_put(Buf *b, const char *p, size_t n) {
    if (b->len + n + 1 > b->cap) {
        size_t cap = b->cap ? b->cap : 1024;
        while (cap < b->len + n + 1) cap *= 2;
        char *q = (char *)realloc(b->data, cap);
        if (!q) return -1;
        b->data = q;
        b->cap = cap;
    }
    memcpy(b->data + b->len, p, n);
    b->len += n;
    b->data[b->len] = 0;
    return 0;
}

static char **process_argv(LynStr *cmd, LynList *args) {
    int64_t n = lyn_list_len(args);
    char **argv = (char **)calloc((size_t)n + 2, sizeof(char *));
    if (!argv) return NULL;
    argv[0] = cmd ? cmd->data : "";
    for (int64_t i = 0; i < n; i++) {
        LynValue v = lyn_list_get(args, i);
        if (v.tag == LYN_TAG_PTR && v.as.p) argv[i + 1] = ((LynStr *)v.as.p)->data;
        else argv[i + 1] = "";
    }
    argv[n + 1] = NULL;
    return argv;
}

static LynRes *process_run_impl(LynStr *cmd, LynList *args, int64_t timeout_ms) {
    if (!cmd || !*cmd->data)
        return lyn_res_err_owned(lyn_str_new("process: empty command"));
    int outfd[2], errfd[2];
    if (pipe(outfd) != 0 || pipe(errfd) != 0)
        return lyn_res_err_owned(lyn_str_new("process: pipe failed"));
    char **argv = process_argv(cmd, args);
    if (!argv) return lyn_res_err_owned(lyn_str_new("process: out of memory"));
    pid_t pid = fork();
    if (pid < 0) {
        free(argv);
        return lyn_res_err_owned(lyn_str_new("process: fork failed"));
    }
    if (pid == 0) {
        dup2(outfd[1], STDOUT_FILENO);
        dup2(errfd[1], STDERR_FILENO);
        close(outfd[0]); close(outfd[1]);
        close(errfd[0]); close(errfd[1]);
        execvp(argv[0], argv);
        _exit(127);
    }
    free(argv);
    close(outfd[1]); close(errfd[1]);
    fcntl(outfd[0], F_SETFL, O_NONBLOCK);
    fcntl(errfd[0], F_SETFL, O_NONBLOCK);
    Buf ob = {0}, eb = {0};
    int open_out = 1, open_err = 1;
    int64_t deadline = timeout_ms > 0 ? lyn_now_ms() + timeout_ms : 0;
    int timed_out = 0;
    while (open_out || open_err) {
        struct pollfd pfd[2];
        int nf = 0;
        if (open_out) { pfd[nf].fd = outfd[0]; pfd[nf].events = POLLIN; nf++; }
        if (open_err) { pfd[nf].fd = errfd[0]; pfd[nf].events = POLLIN; nf++; }
        int wait = 100;
        if (deadline) {
            int64_t left = deadline - lyn_now_ms();
            if (left <= 0) { timed_out = 1; break; }
            if (left < wait) wait = (int)left;
        }
        int pr = poll(pfd, (nfds_t)nf, wait);
        if (pr < 0 && errno == EINTR) continue;
        if (pr < 0) break;
        for (int i = 0; i < nf; i++) {
            if (!(pfd[i].revents & (POLLIN | POLLHUP | POLLERR))) continue;
            char tmp[4096];
            ssize_t r;
            while ((r = read(pfd[i].fd, tmp, sizeof tmp)) > 0) {
                if (pfd[i].fd == outfd[0]) buf_put(&ob, tmp, (size_t)r);
                else buf_put(&eb, tmp, (size_t)r);
            }
            if (r == 0) {
                if (pfd[i].fd == outfd[0]) open_out = 0;
                else open_err = 0;
            }
        }
    }
    if (timed_out) kill(pid, SIGKILL);
    int status = 0;
    waitpid(pid, &status, 0);
    close(outfd[0]); close(errfd[0]);
    if (timed_out) {
        free(ob.data); free(eb.data);
        return lyn_res_err_owned(lyn_str_new("process: timeout"));
    }
    LynProcessOutput *o = (LynProcessOutput *)lyn_obj_new(sizeof(LynProcessOutput),
                                                          process_drop);
    o->exit_code = WIFEXITED(status) ? WEXITSTATUS(status)
                                     : (WIFSIGNALED(status) ? 128 + WTERMSIG(status) : -1);
    o->stdout_text = lyn_str_new(ob.data ? ob.data : "");
    o->stderr_text = lyn_str_new(eb.data ? eb.data : "");
    free(ob.data); free(eb.data);
    LynRes *res = lyn_res_ok(lyn_val_ptr(o));
    lyn_release_((void *)o);
    return res;
}

LynRes *lyn_process_run(LynStr *cmd, LynList *args) {
    return process_run_impl(cmd, args, 0);
}
LynRes *lyn_process_run_timeout(LynStr *cmd, LynList *args, int64_t timeout_ms) {
    return process_run_impl(cmd, args, timeout_ms);
}

LynStr *lyn_process_cwd(void) {
    char buf[4096];
    if (!getcwd(buf, sizeof buf)) return lyn_str_new("");
    return lyn_str_new(buf);
}

LynRes *lyn_process_set_cwd(LynStr *path) {
    if (!path) return lyn_res_err_owned(lyn_str_new("process: invalid path"));
    if (chdir(path->data) != 0) return lyn_res_err_owned(lyn_str_new("process: chdir failed"));
    return lyn_res_ok(lyn_val_bool(true));
}

LynOpt *lyn_process_env(LynStr *name) {
    const char *v = name ? getenv(name->data) : NULL;
    if (!v) return lyn_opt_none();
    LynStr *s = lyn_str_new(v);
    LynOpt *o = lyn_opt_some(lyn_val_ptr(s));
    lyn_release_((void *)s);
    return o;
}

bool lyn_process_set_env(LynStr *name, LynStr *value) {
    if (!name || !value) return false;
    return setenv(name->data, value->data, 1) == 0;
}

/* --------------------------------------------------------------- regex ---- */
struct LynRegex {
    LynRef ref;
    regex_t re;
    int valid;
};

static void regex_drop(void *self) {
    LynRegex *r = (LynRegex *)self;
    if (r->valid) regfree(&r->re);
}

LynRes *lyn_regex_compile(LynStr *pattern) {
    if (!pattern) return lyn_res_err_owned(lyn_str_new("regex: empty pattern"));
    LynRegex *r = (LynRegex *)lyn_obj_new(sizeof(LynRegex), regex_drop);
    int rc = regcomp(&r->re, pattern->data, REG_EXTENDED);
    if (rc != 0) {
        char err[256];
        regerror(rc, &r->re, err, sizeof err);
        lyn_release_((void *)r);
        return lyn_res_err_owned(lyn_str_new(err));
    }
    r->valid = 1;
    LynRes *res = lyn_res_ok(lyn_val_ptr(r));
    lyn_release_((void *)r);
    return res;
}

bool lyn_regex_is_match(LynRegex *re, LynStr *text) {
    if (!re || !re->valid || !text) return false;
    return regexec(&re->re, text->data, 0, NULL, 0) == 0;
}

LynOpt *lyn_regex_find(LynRegex *re, LynStr *text) {
    if (!re || !re->valid || !text) return lyn_opt_none();
    regmatch_t m;
    if (regexec(&re->re, text->data, 1, &m, 0) != 0) return lyn_opt_none();
    if (m.rm_so < 0 || m.rm_eo < m.rm_so) return lyn_opt_none();
    LynStr *s = lyn_str_newn(text->data + m.rm_so, (size_t)(m.rm_eo - m.rm_so));
    LynOpt *o = lyn_opt_some(lyn_val_ptr(s));
    lyn_release_((void *)s);
    return o;
}

LynList *lyn_regex_find_all(LynRegex *re, LynStr *text) {
    LynList *out = lyn_list_new(3);
    if (!re || !re->valid || !text) return out;
    const char *p = text->data;
    regmatch_t m;
    while (regexec(&re->re, p, 1, &m, 0) == 0 && m.rm_so >= 0) {
        LynStr *s = lyn_str_newn(p + m.rm_so, (size_t)(m.rm_eo - m.rm_so));
        lyn_list_push(out, lyn_val_ptr(s));
        lyn_release_((void *)s);
        if (m.rm_eo == 0) p++;
        else p += m.rm_eo;
        if (!*p) break;
    }
    return out;
}

LynStr *lyn_regex_replace_all(LynRegex *re, LynStr *text, LynStr *repl) {
    if (!re || !re->valid || !text) return lyn_str_new("");
    LynStr *fallback = NULL;
    if (!repl) { fallback = lyn_str_new(""); repl = fallback; }
    Buf b = {0};
    const char *p = text->data;
    regmatch_t m;
    while (regexec(&re->re, p, 1, &m, 0) == 0 && m.rm_so >= 0) {
        buf_put(&b, p, (size_t)m.rm_so);
        buf_put(&b, repl->data, (size_t)repl->len);
        if (m.rm_eo == 0) { buf_put(&b, p, 1); p++; }
        else p += m.rm_eo;
        if (!*p) break;
    }
    buf_put(&b, p, strlen(p));
    LynStr *out = lyn_str_new(b.data ? b.data : "");
    free(b.data);
    if (fallback) lyn_release_((void *)fallback);
    return out;
}

/* ----------------------------------------------------------------- log ---- */
static pthread_mutex_t g_log_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_log_json = 0;
static int g_log_level = 1; /* 0 debug, 1 info, 2 warn, 3 error */

static int log_rank(const char *s) {
    if (!s) return 1;
    if (!strcmp(s, "debug")) return 0;
    if (!strcmp(s, "warn") || !strcmp(s, "warning")) return 2;
    if (!strcmp(s, "error")) return 3;
    return 1;
}

void lyn_log_set_json(bool on) { g_log_json = on ? 1 : 0; }

void lyn_log_set_level(LynStr *level) {
    g_log_level = log_rank(level ? level->data : "info");
}

static void json_log_escape(const char *s) {
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') { fputc('\\', stderr); fputc(c, stderr); }
        else if (c == '\n') fputs("\\n", stderr);
        else if (c < 0x20) fprintf(stderr, "\\u%04x", c);
        else fputc(c, stderr);
    }
}

void lyn_log_write(const char *level, LynStr *msg) {
    int rank = log_rank(level);
    if (rank < g_log_level) return;
    pthread_mutex_lock(&g_log_mu);
    if (g_log_json) {
        LynStr *ts = lyn_time_iso8601_now();
        fputs("{\"ts\":\"", stderr);
        json_log_escape(ts->data);
        fputs("\",\"level\":\"", stderr);
        json_log_escape(level);
        fputs("\",\"msg\":\"", stderr);
        json_log_escape(msg ? msg->data : "");
        fputs("\"}\n", stderr);
        lyn_release_((void *)ts);
    } else {
        LynStr *ts = lyn_time_iso8601_now();
        fprintf(stderr, "%s [%s] %s\n", ts->data, level, msg ? msg->data : "");
        lyn_release_((void *)ts);
    }
    fflush(stderr);
    pthread_mutex_unlock(&g_log_mu);
}
