/* rt_concurrency.c — bounded MPMC channels and pthread-backed tasks. */
#include "lyn_runtime.h"

#include <pthread.h>

struct LynChannel {
    LynRef ref;
    int64_t cap;
    int tag;
    int closed;
    int64_t len;
    int64_t head;
    LynValue *items;
    pthread_mutex_t mu;
    pthread_cond_t not_empty;
    pthread_cond_t not_full;
};

static void chan_drop(void *self) {
    LynChannel *c = (LynChannel *)self;
    for (int64_t i = 0; i < c->len; i++) {
        LynValue v = c->items[(c->head + i) % c->cap];
        if (v.tag == LYN_TAG_PTR && v.as.p) lyn_release_(v.as.p);
    }
    free(c->items);
    pthread_mutex_destroy(&c->mu);
    pthread_cond_destroy(&c->not_empty);
    pthread_cond_destroy(&c->not_full);
}

LynChannel *lyn_chan_new(int64_t capacity, int tag) {
    LynChannel *c = (LynChannel *)lyn_obj_new(sizeof(LynChannel), chan_drop);
    c->cap = capacity > 0 ? capacity : 1;
    c->tag = tag;
    c->items = (LynValue *)calloc((size_t)c->cap, sizeof(LynValue));
    if (!c->items) {
        fputs("lyn: out of memory\n", stderr);
        exit(4);
    }
    pthread_mutex_init(&c->mu, NULL);
    pthread_cond_init(&c->not_empty, NULL);
    pthread_cond_init(&c->not_full, NULL);
    return c;
}

bool lyn_chan_send(LynChannel *c, LynValue v) {
    if (!c) return false;
    pthread_mutex_lock(&c->mu);
    while (!c->closed && c->len == c->cap)
        pthread_cond_wait(&c->not_full, &c->mu);
    if (c->closed) {
        pthread_mutex_unlock(&c->mu);
        return false;
    }
    if (v.tag == LYN_TAG_PTR && v.as.p) lyn_retain_(v.as.p);
    c->items[(c->head + c->len) % c->cap] = v;
    c->len++;
    pthread_cond_signal(&c->not_empty);
    pthread_mutex_unlock(&c->mu);
    return true;
}

LynOpt *lyn_chan_recv(LynChannel *c) {
    if (!c) return lyn_opt_none();
    pthread_mutex_lock(&c->mu);
    while (!c->closed && c->len == 0)
        pthread_cond_wait(&c->not_empty, &c->mu);
    if (c->len == 0) {
        pthread_mutex_unlock(&c->mu);
        return lyn_opt_none();
    }
    LynValue v = c->items[c->head];
    c->head = (c->head + 1) % c->cap;
    c->len--;
    pthread_cond_signal(&c->not_full);
    pthread_mutex_unlock(&c->mu);
    /* Transfer the channel's reference into the Option. */
    LynOpt *o = lyn_opt_some(v);
    if (v.tag == LYN_TAG_PTR && v.as.p) lyn_release_(v.as.p);
    return o;
}

LynOpt *lyn_chan_try_recv(LynChannel *c) {
    if (!c) return lyn_opt_none();
    pthread_mutex_lock(&c->mu);
    if (c->len == 0) {
        pthread_mutex_unlock(&c->mu);
        return lyn_opt_none();
    }
    LynValue v = c->items[c->head];
    c->head = (c->head + 1) % c->cap;
    c->len--;
    pthread_cond_signal(&c->not_full);
    pthread_mutex_unlock(&c->mu);
    LynOpt *o = lyn_opt_some(v);
    if (v.tag == LYN_TAG_PTR && v.as.p) lyn_release_(v.as.p);
    return o;
}

void lyn_chan_close(LynChannel *c) {
    if (!c) return;
    pthread_mutex_lock(&c->mu);
    c->closed = 1;
    pthread_cond_broadcast(&c->not_empty);
    pthread_cond_broadcast(&c->not_full);
    pthread_mutex_unlock(&c->mu);
}

int64_t lyn_chan_len(LynChannel *c) {
    if (!c) return 0;
    pthread_mutex_lock(&c->mu);
    int64_t n = c->len;
    pthread_mutex_unlock(&c->mu);
    return n;
}

struct LynTask {
    LynRef ref;
    pthread_t thread;
    LynFn fn;
    LynValue result;
    int joined;
};

static void *task_main(void *arg) {
    LynTask *t = (LynTask *)arg;
    t->result = t->fn.f.fn1(t->fn.env, lyn_val_void());
    return NULL;
}

static void task_drop(void *self) {
    LynTask *t = (LynTask *)self;
    if (!t->joined) pthread_join(t->thread, NULL);
    if (t->fn.env) lyn_release_(t->fn.env);
    if (t->result.tag == LYN_TAG_PTR && t->result.as.p)
        lyn_release_(t->result.as.p);
}

LynTask *lyn_task_spawn(LynFn f) {
    if (!f.f.fn1) return NULL;
    LynTask *t = (LynTask *)lyn_obj_new(sizeof(LynTask), task_drop);
    t->fn = f;
    if (pthread_create(&t->thread, NULL, task_main, t) != 0) {
        if (t->fn.env) lyn_release_(t->fn.env);
        t->fn.env = NULL;
        lyn_release_((void *)t);
        return NULL;
    }
    return t;
}

int64_t lyn_task_await(LynTask *t) {
    if (!t) return 0;
    if (!t->joined) {
        pthread_join(t->thread, NULL);
        t->joined = 1;
    }
    if (t->result.tag == LYN_TAG_INT) return t->result.as.i;
    if (t->result.tag == LYN_TAG_BOOL) return t->result.as.b;
    if (t->result.tag == LYN_TAG_FLOAT) return (int64_t)t->result.as.f;
    return 0;
}

LynRes *lyn_task_join(LynTask *t) {
    if (!t) return lyn_res_err_owned(lyn_str_new("task: spawn failed"));
    if (!t->joined) {
        pthread_join(t->thread, NULL);
        t->joined = 1;
    }
    return lyn_res_ok(t->result);
}
