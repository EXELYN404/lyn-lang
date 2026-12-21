/* prove.c — contract verification through Microsoft Z3 (SMT-LIB2).
 *
 * The compiler deliberately shells out to the z3 executable: it keeps the
 * compiler binary small and lets every install choose its own Z3 build. When
 * z3 is absent the pass reports UNKNOWN and never changes program semantics.
 */
#include "lyn.h"

#include <limits.h>
#include <sys/wait.h>
#include <unistd.h>

typedef struct {
    Buf proofs;
    Buf cex;
    int failures;
    int unknowns;
} ProveOut;

static int smt_type(Type *t) {
    if (!t) return 0;
    if (t->kind == TY_INT) return 1;
    if (t->kind == TY_BOOL) return 2;
    if (t->kind == TY_FLOAT) return 3;
    return 0;
}

static const char *smt_sort(int kind) {
    return kind == 2 ? "Bool" : kind == 3 ? "Real" : "Int";
}

static int ident_ok(const char *s) {
    if (!s || !*s) return 0;
    for (const char *p = s; *p; p++)
        if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
              (*p >= '0' && *p <= '9') || *p == '_' || *p == '.'))
            return 0;
    return 1;
}

static char *smt_var(Arena *a, const char *name) {
    if (!strcmp(name, "result")) return arena_strdup(a, "result");
    if (!ident_ok(name)) return NULL;
    char buf[512];
    for (size_t i = 0; name[i] && i + 1 < sizeof buf; i++)
        buf[i] = name[i] == '.' ? '_' : name[i];
    size_t n = strlen(name);
    if (n >= sizeof buf) return NULL;
    buf[n] = 0;
    return arena_printf(a, "v_%s", buf);
}

static char *smt_expr(Arena *a, Expr *e) {
    if (!e) return NULL;
    switch (e->kind) {
        case EX_INT: return arena_printf(a, "%lld", (long long)e->ival);
        case EX_BOOL: return arena_strdup(a, e->bval ? "true" : "false");
        case EX_IDENT: return smt_var(a, e->name);
        case EX_UNARY: {
            char *v = smt_expr(a, e->lhs);
            if (!v || !e->op) return NULL;
            if (!strcmp(e->op, "!")) return arena_printf(a, "(not %s)", v);
            if (!strcmp(e->op, "-")) return arena_printf(a, "(- 0 %s)", v);
            return NULL;
        }
        case EX_BINARY: {
            char *x = smt_expr(a, e->lhs);
            char *y = smt_expr(a, e->rhs);
            if (!x || !y || !e->op) return NULL;
            const char *op = e->op;
            if (!strcmp(op, "&&")) return arena_printf(a, "(and %s %s)", x, y);
            if (!strcmp(op, "||")) return arena_printf(a, "(or %s %s)", x, y);
            if (!strcmp(op, "==")) return arena_printf(a, "(= %s %s)", x, y);
            if (!strcmp(op, "!=")) return arena_printf(a, "(distinct %s %s)", x, y);
            if (!strcmp(op, "/")) return arena_printf(a, "(div %s %s)", x, y);
            if (!strcmp(op, "%")) return arena_printf(a, "(mod %s %s)", x, y);
            if (!strcmp(op, "<") || !strcmp(op, "<=") || !strcmp(op, ">") ||
                !strcmp(op, ">=") || !strcmp(op, "+") || !strcmp(op, "-") ||
                !strcmp(op, "*"))
                return arena_printf(a, "(%s %s %s)", op, x, y);
            return NULL;
        }
        case EX_CALL:
            if (e->name && !strcmp(e->name, "old") && e->nargs == 1)
                return smt_expr(a, e->args[0]);
            return NULL;
        default: return NULL;
    }
}

static int z3_available(void) {
    return system("command -v z3 >/dev/null 2>&1") == 0;
}

/* Returns 1 = unsat/proven, 0 = sat, -1 = unknown/tool missing. */
static int run_z3(const char *smt, char *model, size_t model_cap) {
    if (model) model[0] = 0;
    char path[] = "/tmp/lyn-prove-XXXXXX";
    int fd = mkstemp(path);
    if (fd < 0) return -1;
    size_t len = strlen(smt);
    if (write(fd, smt, len) != (ssize_t)len) {
        close(fd);
        unlink(path);
        return -1;
    }
    close(fd);
    char cmd[PATH_MAX + 64];
    snprintf(cmd, sizeof cmd, "z3 -smt2 '%s' 2>&1", path);
    FILE *f = popen(cmd, "r");
    if (!f) {
        unlink(path);
        return -1;
    }
    char out[8192];
    size_t n = fread(out, 1, sizeof out - 1, f);
    out[n] = 0;
    int rc = pclose(f);
    unlink(path);
    if (rc != 0 && !strstr(out, "unsat") && !strstr(out, "sat"))
        return -1;
    if (model) {
        const char *m = strstr(out, "(define-fun");
        if (m) snprintf(model, model_cap, "%s", m);
    }
    if (strstr(out, "unsat")) return 1;
    if (strstr(out, "sat")) return 0;
    return -1;
}

static void json_escape(char *dst, size_t cap, const char *src) {
    size_t j = 0;
    for (size_t i = 0; src && src[i] && j + 2 < cap; i++) {
        char c = src[i];
        if (c == '\n') {
            dst[j++] = '\\';
            dst[j++] = 'n';
        } else if (c == '\r') {
            dst[j++] = '\\';
            dst[j++] = 'r';
        } else if (c == '\t') {
            dst[j++] = '\\';
            dst[j++] = 't';
        } else if (c == '"' || c == '\\') {
            dst[j++] = '\\';
            dst[j++] = c;
        } else {
            dst[j++] = c;
        }
    }
    dst[j] = 0;
}

static void proof_line(ProveOut *po, int ai, const char *fn, const char *kind,
                       int index, int status, const char *model) {
    if (ai) {
        char esc[4096];
        json_escape(esc, sizeof esc, model);
        if (status == 1)
            buf_printf(&po->proofs,
                       "%s{\"function\":\"%s\",\"clause\":\"%s #%d\","
                       "\"status\":\"proven\"}",
                       po->proofs.len ? "," : "", fn, kind, index);
        else
            buf_printf(&po->cex,
                       "%s{\"function\":\"%s\",\"clause\":\"%s #%d\","
                       "\"status\":\"%s\",\"model\":\"%s\"}",
                       po->cex.len ? "," : "", fn, kind, index,
                       status == 0 ? "counterexample" : "unknown", esc);
    } else if (status == 1) {
        printf("lyn: prove: fn %s %s #%d proven\n", fn, kind, index);
    } else if (status == 0) {
        printf("lyn: prove: fn %s %s #%d counterexample%s%s\n", fn, kind, index,
               model && *model ? ": " : "", model ? model : "");
    } else {
        printf("lyn: prove: fn %s %s #%d unknown (Z3 unavailable or unsupported)\n",
               fn, kind, index);
    }
}

static void collect_divisions(Arena *a, Expr *e, Expr ***out, int *n, int *cap) {
    if (!e) return;
    if (e->kind == EX_BINARY && e->op &&
        (!strcmp(e->op, "/") || !strcmp(e->op, "%")) && e->rhs) {
        if (*n == *cap) {
            *cap = *cap ? *cap * 2 : 8;
            *out = (Expr **)arena_alloc(a, sizeof(Expr *) * (size_t)*cap);
        }
        (*out)[(*n)++] = e;
    }
    collect_divisions(a, e->lhs, out, n, cap);
    collect_divisions(a, e->rhs, out, n, cap);
    for (int i = 0; i < e->nargs; i++) collect_divisions(a, e->args[i], out, n, cap);
    for (int i = 0; i < e->nparts; i++)
        collect_divisions(a, e->parts[i].e, out, n, cap);
}

static void collect_stmt_divisions(Arena *a, Stmt *s, Expr ***out, int *n, int *cap) {
    if (!s) return;
    collect_divisions(a, s->init, out, n, cap);
    collect_divisions(a, s->value, out, n, cap);
    collect_divisions(a, s->expr, out, n, cap);
    collect_divisions(a, s->cond, out, n, cap);
    collect_divisions(a, s->iter, out, n, cap);
    collect_divisions(a, s->lo, out, n, cap);
    collect_divisions(a, s->hi, out, n, cap);
    collect_divisions(a, s->subject, out, n, cap);
    collect_divisions(a, s->ret, out, n, cap);
    collect_stmt_divisions(a, s->then_s, out, n, cap);
    collect_stmt_divisions(a, s->else_s, out, n, cap);
    for (int i = 0; i < s->nstmts; i++) collect_stmt_divisions(a, s->stmts[i], out, n, cap);
    for (int i = 0; i < s->narms; i++) collect_stmt_divisions(a, s->arms[i].body, out, n, cap);
}

static int prove_function(Arena *a, FnDecl *fn, ProveOut *po, int ai) {
    for (int i = 0; i < fn->nparams; i++)
        if (!smt_type(fn->params[i].ty)) return 0;
    Buf base;
    buf_init(&base);
    buf_puts(&base, "(set-logic QF_LIA)\n");
    for (int i = 0; i < fn->nparams; i++) {
        char *v = smt_var(a, fn->params[i].name);
        if (!v) {
            buf_free(&base);
            return 0;
        }
        buf_printf(&base, "(declare-const %s %s)\n", v,
                   smt_sort(smt_type(fn->params[i].ty)));
    }
    int rt = smt_type(fn->ret);
    if (rt) {
        buf_printf(&base, "(declare-const result %s)\n", smt_sort(rt));
        /* Straight-line functions expose their return value to the solver. */
        Stmt *last = fn->body && fn->body->nstmts
                         ? fn->body->stmts[fn->body->nstmts - 1]
                         : NULL;
        if (last && last->kind == ST_RETURN && last->ret) {
            char *rv = smt_expr(a, last->ret);
            if (rv) buf_printf(&base, "(assert (= result %s))\n", rv);
        }
    }
    for (int i = 0; i < fn->nreqs; i++) {
        char *r = smt_expr(a, fn->reqs[i]);
        if (!r) {
            buf_free(&base);
            return 0;
        }
        buf_printf(&base, "(assert %s)\n", r);
    }
    for (int i = 0; i < fn->nens; i++) {
        char *r = smt_expr(a, fn->ens[i]);
        if (!r) {
            buf_free(&base);
            return 0;
        }
        Buf q;
        buf_init(&q);
        buf_puts(&q, base.data);
        buf_printf(&q, "(assert (not %s))\n(check-sat)\n(get-model)\n", r);
        char model[4096];
        int st = run_z3(q.data, model, sizeof model);
        proof_line(po, ai, fn->name, "ensures", i + 1, st, model);
        if (st == 0) po->failures++;
        if (st < 0) po->unknowns++;
        buf_free(&q);
    }
    /* Division traps: if requires imply the denominator is non-zero, the
     * generated C can use a bare `/` instead of the checked helper. */
    Expr **divs = NULL;
    int nd = 0, cap = 0;
    collect_stmt_divisions(a, fn->body, &divs, &nd, &cap);
    for (int i = 0; i < nd; i++) {
        char *d = smt_expr(a, divs[i]->rhs);
        if (!d) continue;
        Buf q;
        buf_init(&q);
        buf_puts(&q, base.data);
        buf_printf(&q, "(assert (= %s 0))\n(check-sat)\n(get-model)\n", d);
        char model[4096];
        int st = run_z3(q.data, model, sizeof model);
        if (st == 1) divs[i]->proven = 1;
        proof_line(po, ai, fn->name, "division", i + 1, st, model);
        if (st == 0) po->failures++;
        if (st < 0) po->unknowns++;
        buf_free(&q);
    }
    buf_free(&base);
    return 0;
}

int prove_program_to(Arena *a, Program *p, int ai_json, FILE *out) {
    ProveOut po;
    memset(&po, 0, sizeof po);
    buf_init(&po.proofs);
    buf_init(&po.cex);
    int have_z3 = z3_available();
    if (!have_z3) po.unknowns++;
    for (int i = 0; i < p->nfns; i++)
        prove_function(a, p->fns[i], &po, ai_json);
    if (ai_json) {
        fprintf(out, "{\"ok\":%s,\"proofs\":[%s],\"counterexamples\":[%s],"
                    "\"z3\":%s}\n",
               po.failures == 0 ? "true" : "false",
               po.proofs.data ? po.proofs.data : "",
               po.cex.data ? po.cex.data : "",
               have_z3 ? "true" : "false");
    }
    buf_free(&po.proofs);
    buf_free(&po.cex);
    return po.failures == 0 ? 0 : 3;
}

int prove_program(Arena *a, Program *p, int ai_json) {
    return prove_program_to(a, p, ai_json, stdout);
}
