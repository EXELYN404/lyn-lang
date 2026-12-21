/* gen.c — ARC-aware C99 code generator for Lyn. */
#include "lyn.h"

typedef struct GVar {
    const char *cname;
    Type *ty;
    int owned;
} GVar;

typedef struct GScope {
    struct GScope *parent;
    GVar *vars;
    int n, cap;
    int is_loop;
    int loop_id;
} GScope;

typedef struct {
    Arena *a;
    Diags *d;
    Program *p;
    Buf protos, structs, convs, lambdas, bodies;
    Buf *cur;
    GScope *scope;
    FnDecl *fn;
    int tmp, label, lambda;
    int indent;
    const char *conv_types[128];
    const char *conv_names[128];
    int nconv;
    int in_ensures;
    int in_struct_inv;
    const char *pending[256];
    int npending;
} G;

static char *gen_expr(G *g, Expr *e);
static char *gen_owned(G *g, Expr *e);
static void gen_stmt(G *g, Stmt *s);
static void gen_block(G *g, Stmt *s);
static const char *ctype(G *g, Type *t);
static const char *conv_for(G *g, Type *t);

static void cstr_raw(Buf *b, const char *s, size_t n);

int lyn_line_directives = 1;

static void line_directive(G *g, int line, const char *path) {
    if (!lyn_line_directives || line <= 0 || !path || !*path) return;
    buf_puts(g->cur, "#line ");
    buf_printf(g->cur, "%d ", line);
    cstr_raw(g->cur, path, strlen(path));
    buf_putc(g->cur, '\n');
}

static char *tmpname(G *g, const char *prefix) {
    return arena_printf(g->a, "__%s%d", prefix, ++g->tmp);
}

static void ind(G *g) {
    for (int i = 0; i < g->indent; i++) buf_puts(g->cur, "  ");
}

static void estmt(G *g, const char *fmt, ...) {
    ind(g);
    va_list ap;
    va_start(ap, fmt);
    char tmp[4096];
    int n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if ((size_t)n < sizeof tmp) {
        buf_puts(g->cur, tmp);
    } else {
        char *big = (char *)malloc((size_t)n + 1);
        va_start(ap, fmt);
        vsnprintf(big, (size_t)n + 1, fmt, ap);
        va_end(ap);
        buf_puts(g->cur, big);
        free(big);
    }
    buf_putc(g->cur, '\n');
}

static void cstr_escaped(Buf *b, const char *s, size_t n) {
    for (size_t i = 0; i < n; i++) {
        unsigned char ch = (unsigned char)s[i];
        if (ch == '"' || ch == '\\') {
            buf_putc(b, '\\');
            buf_putc(b, (char)ch);
        } else if (ch == '\n') {
            buf_puts(b, "\\n");
        } else if (ch == '\t') {
            buf_puts(b, "\\t");
        } else if (ch == '\r') {
            buf_puts(b, "\\r");
        } else if (ch >= 0x20 && ch < 0x7f) {
            buf_putc(b, (char)ch);
        } else {
            buf_printf(b, "\\%03o", ch);
        }
    }
}

static void cstr_raw(Buf *b, const char *s, size_t n) {
    buf_putc(b, '"');
    cstr_escaped(b, s, n);
    buf_putc(b, '"');
}

static void cstr(Buf *b, const char *s) {
    size_t n = s ? strlen(s) : 0;
    if (n <= 1000) {
        cstr_raw(b, s ? s : "", n);
        return;
    }
    buf_putc(b, '"');
    for (size_t off = 0; off < n; off += 1000) {
        if (off) buf_puts(b, "\" \"");
        size_t chunk = n - off < 1000 ? n - off : 1000;
        cstr_escaped(b, s + off, chunk);
    }
    buf_putc(b, '"');
}

static char *gen_str_parts_expr(G *g, const char *s) {
    size_t n = s ? strlen(s) : 0;
    if (n <= 1000) {
        Buf b;
        buf_init(&b);
        buf_puts(&b, "lyn_str_new(");
        cstr_raw(&b, s ? s : "", n);
        buf_puts(&b, ")");
        char *r = arena_strdup(g->a, b.data);
        buf_free(&b);
        return r;
    }
    Buf b;
    buf_init(&b);
    buf_puts(&b, "lyn_str_new_parts((const char *const[]){");
    int parts = 0;
    for (size_t off = 0; off < n; off += 1000) {
        if (off) buf_puts(&b, ", ");
        size_t chunk = n - off < 1000 ? n - off : 1000;
        cstr_raw(&b, s + off, chunk);
        parts++;
    }
    buf_printf(&b, "}, %d)", parts);
    char *r = arena_strdup(g->a, b.data);
    buf_free(&b);
    return r;
}

static const char *fn_cname(const FnDecl *f);
static const char *st_cname(const StructDecl *s);
static Expr *block_last_expr(Stmt *s);
static const char *const_cname(const ConstDecl *c);

static const char *ctype(G *g, Type *t) {
    if (!t) return "void";
    switch (t->kind) {
        case TY_VOID: return "void";
        case TY_INT: return "int64_t";
        case TY_FLOAT: return "double";
        case TY_BOOL: return "bool";
        case TY_STR: return "LynStr *";
        case TY_LIST: return "LynList *";
        case TY_MAP: return "LynMap *";
        case TY_OPTION: return "LynOpt *";
        case TY_RESULT: return "LynRes *";
        case TY_JSON: return "LynJson *";
        case TY_DB: return "LynDb *";
        case TY_SERVER: return "LynHttpServer *";
        case TY_HTTPREQ: return "LynHttpRequest *";
        case TY_HTTPRESP: return "LynHttpResponse *";
        case TY_CHANNEL: return "LynChannel *";
        case TY_TASK: return "LynTask *";
        case TY_MUTEX: return "LynMutex *";
        case TY_PROCESS: return "LynProcessOutput *";
        case TY_REGEX: return "LynRegex *";
        case TY_WEBSOCKET: return "LynWebSocket *";
        case TY_CSTR: return "const char *";
        case TY_PTR: return "void *";
        case TY_NULL: return "void *";
        case TY_FN: return "LynFn";
        case TY_STRUCT:
            return arena_printf(g->a, "Lyn_%s *",
                                t->st ? st_cname(t->st)
                                      : (t->name ? t->name : "Unknown"));
        case TY_DYN:
            return arena_printf(g->a, "Lyn_Dyn_%s *",
                                t->tr ? t->tr->name : (t->name ? t->name : "Unknown"));
        default: return "void *";
    }
}

static const char *fn_cname(const FnDecl *f) {
    return f && f->cname ? f->cname : (f ? f->name : "?");
}
static const char *st_cname(const StructDecl *s) {
    return s && s->cname ? s->cname : (s ? s->name : "?");
}
static const char *const_cname(const ConstDecl *c) {
    return c && c->cname ? c->cname : (c ? c->name : "?");
}

static const char *box_call(G *g, Type *t, const char *ce) {
    if (!t) return "lyn_val_void()";
    switch (t->kind) {
        case TY_INT: return arena_printf(g->a, "lyn_val_int(%s)", ce);
        case TY_FLOAT: return arena_printf(g->a, "lyn_val_float(%s)", ce);
        case TY_BOOL: return arena_printf(g->a, "lyn_val_bool(%s)", ce);
        case TY_VOID: return "lyn_val_void()";
        default: return arena_printf(g->a, "lyn_val_ptr((void *)%s)", ce);
    }
}

static const char *unbox(G *g, Type *t, const char *ve) {
    if (!t) return "0";
    switch (t->kind) {
        case TY_INT: return arena_printf(g->a, "(%s).as.i", ve);
        case TY_FLOAT: return arena_printf(g->a, "(%s).as.f", ve);
        case TY_BOOL: return arena_printf(g->a, "(%s).as.b", ve);
        case TY_VOID: return "lyn_val_void()";
        default: return arena_printf(g->a, "(%s)((%s).as.p)", ctype(g, t), ve);
    }
}

static int is_ref(Type *t) { return type_is_ref(t); }

static Type *ty_make(G *g, TypeKind k) {
    Type *t = (Type *)arena_alloc(g->a, sizeof(Type));
    t->kind = k;
    return t;
}

static char *to_json_expr(G *g, Type *t, const char *ce) {
    if (!t) return "lyn_json_null()";
    switch (t->kind) {
        case TY_INT: return arena_printf(g->a, "lyn_json_int(%s)", ce);
        case TY_FLOAT: return arena_printf(g->a, "lyn_json_float(%s)", ce);
        case TY_BOOL: return arena_printf(g->a, "lyn_json_bool(%s)", ce);
        case TY_STR: return arena_printf(g->a, "lyn_json_str(%s)", ce);
        case TY_JSON: return arena_printf(g->a, "LYN_RETAIN(%s)", ce);
        case TY_STRUCT:
            return arena_printf(g->a, "Lyn_%s__to_json(%s)",
                                t->st ? st_cname(t->st) : t->name, ce);
        case TY_LIST:
            return arena_printf(g->a, "lyn_list_to_json(%s, %s)", ce,
                                t->a ? conv_for(g, t->a) : "NULL");
        case TY_MAP:
            return arena_printf(g->a, "lyn_map_to_json(%s, %s, %s)", ce,
                                t->a ? conv_for(g, t->a) : "NULL",
                                t->b ? conv_for(g, t->b) : "NULL");
        case TY_OPTION:
            return arena_printf(g->a, "lyn_opt_to_json(%s, %s)", ce,
                                t->a ? conv_for(g, t->a) : "NULL");
        case TY_RESULT:
            return arena_printf(g->a, "lyn_res_to_json(%s, %s)", ce,
                                t->a ? conv_for(g, t->a) : "NULL");
        default: return "lyn_json_null()";
    }
}

static const char *conv_for(G *g, Type *t) {
    if (!t || t->kind == TY_VOID) return "NULL";
    if (t->kind == TY_INT || t->kind == TY_FLOAT || t->kind == TY_BOOL ||
        t->kind == TY_STR || t->kind == TY_JSON)
        return "NULL";
    char key[256];
    const char *inner = t->a ? type_name(t->a) : "?";
    const char *inner2 = t->b ? type_name(t->b) : "?";
    switch (t->kind) {
        case TY_LIST: snprintf(key, sizeof key, "L:%s", inner); break;
        case TY_MAP: snprintf(key, sizeof key, "M:%s:%s", inner, inner2); break;
        case TY_OPTION: snprintf(key, sizeof key, "O:%s", inner); break;
        case TY_RESULT: snprintf(key, sizeof key, "R:%s", inner); break;
        case TY_STRUCT: snprintf(key, sizeof key, "S:%s", t->name); break;
        default: snprintf(key, sizeof key, "?"); break;
    }
    for (int i = 0; i < g->nconv; i++)
        if (strcmp(g->conv_types[i], key) == 0) return g->conv_names[i];
    if (g->nconv >= 128) return "NULL";
    const char *name = arena_printf(g->a, "lyn_conv_%d", g->nconv);
    g->conv_types[g->nconv] = arena_strdup(g->a, key);
    g->conv_names[g->nconv] = name;
    g->nconv++;
    Buf *saved = g->cur;
    g->cur = &g->convs;
    buf_printf(g->cur, "static LYN_UNUSED LynJson *%s(LynValue v) {\n", name);
    buf_printf(g->cur, "  %s x = %s;\n", ctype(g, t), unbox(g, t, "v"));
    buf_printf(g->cur, "  return %s;\n}\n\n", to_json_expr(g, t, "x"));
    g->cur = saved;
    return name;
}

static GScope *gscope_push(G *g) {
    GScope *s = (GScope *)arena_alloc(g->a, sizeof(GScope));
    s->parent = g->scope;
    g->scope = s;
    return s;
}

static void gscope_pop(G *g) { g->scope = g->scope->parent; }

static GVar *gscope_declare(G *g, const char *cname, Type *ty, int owned) {
    GScope *s = g->scope;
    if (s->n == s->cap) {
        int nc = s->cap ? s->cap * 2 : 8;
        GVar *nv = (GVar *)arena_alloc(g->a, sizeof(GVar) * (size_t)nc);
        if (s->vars) memcpy(nv, s->vars, sizeof(GVar) * (size_t)s->n);
        s->vars = nv;
        s->cap = nc;
    }
    GVar *v = &s->vars[s->n++];
    v->cname = cname;
    v->ty = ty;
    v->owned = owned;
    return v;
}

static void pending_flush(G *g);

static void gen_cleanup(G *g, GScope *from, GScope *to) {
    if (!to) pending_flush(g);
    for (GScope *s = from; s && s != to; s = s->parent)
        for (int i = s->n - 1; i >= 0; i--)
            if (s->vars[i].owned) {
                ind(g);
                if (s->vars[i].ty && s->vars[i].ty->kind == TY_FN)
                    buf_printf(g->cur, "lyn_fn_release(%s);\n", s->vars[i].cname);
                else
                    buf_printf(g->cur, "lyn_release_((void *)%s);\n",
                               s->vars[i].cname);
            }
}

static void pending_add(G *g, const char *name) {
    if (g->npending < 256) g->pending[g->npending++] = name;
}

static void pending_release(G *g, const char *name) {
    estmt(g, "lyn_release_((void *)%s);", name);
    for (int i = 0; i < g->npending; i++)
        if (strcmp(g->pending[i], name) == 0) {
            g->pending[i] = g->pending[--g->npending];
            break;
        }
}

static void pending_flush(G *g) {
    for (int i = 0; i < g->npending; i++) {
        ind(g);
        buf_printf(g->cur, "lyn_release_((void *)%s);\n", g->pending[i]);
    }
    g->npending = 0;
}

static GScope *current_loop(G *g) {
    for (GScope *s = g->scope; s; s = s->parent)
        if (s->is_loop) return s;
    return NULL;
}

static const char *local_name(G *g, const char *name) {
    return arena_printf(g->a, "v_%s", name);
}

static char *gen_interp(G *g, Expr *e) {
    const char *sb = tmpname(g, "sb");
    estmt(g, "LynSb *%s = lyn_sb_new();", sb);
    for (int i = 0; i < e->nparts; i++) {
        StrPart *p = &e->parts[i];
        if (p->lit) {
            Buf b;
            buf_init(&b);
            buf_printf(&b, "lyn_sb_put_c(%s, ", sb);
            cstr(&b, p->lit);
            buf_puts(&b, ");");
            estmt(g, "%s", b.data);
            buf_free(&b);
            continue;
        }
        if (!p->e) continue;
        Type *t = p->e->ty;
        char *ce = gen_owned(g, p->e);
        if (!t) continue;
        if (t->kind == TY_INT) estmt(g, "lyn_sb_put_i(%s, %s);", sb, ce);
        else if (t->kind == TY_FLOAT) estmt(g, "lyn_sb_put_f(%s, %s);", sb, ce);
        else if (t->kind == TY_BOOL) estmt(g, "lyn_sb_put_b(%s, %s);", sb, ce);
        else if (t->kind == TY_STR) estmt(g, "lyn_sb_put_s(%s, %s);", sb, ce);
        else {
            char *j = tmpname(g, "j");
            estmt(g, "LynJson *%s = %s;", j, to_json_expr(g, t, ce));
            estmt(g, "lyn_sb_put_s(%s, lyn_json_to_str(%s));", sb, j);
            estmt(g, "lyn_release_((void *)%s);", j);
            if (is_ref(t)) estmt(g, "lyn_release_((void *)%s);", ce);
        }
    }
    char *res = tmpname(g, "s");
    estmt(g, "LynStr *%s = lyn_sb_finish(%s);", res, sb);
    return arena_strdup(g->a, res);
}

static char *gen_str_concat(G *g, Expr *e) {
    Expr *ops[2] = {e->lhs, e->rhs};
    char *vals[2];
    const char *tmps[2] = {NULL, NULL};
    for (int i = 0; i < 2; i++) {
        char *ce = gen_expr(g, ops[i]);
        if (ops[i]->owned) {
            char *t = tmpname(g, "cc");
            estmt(g, "LynStr *%s = %s;", t, ce);
            tmps[i] = t;
            vals[i] = t;
        } else {
            vals[i] = ce;
        }
    }
    char *res = tmpname(g, "cc");
    estmt(g, "LynStr *%s = lyn_str_concat(%s, %s);", res, vals[0], vals[1]);
    for (int i = 0; i < 2; i++)
        if (tmps[i]) estmt(g, "lyn_release_((void *)%s);", tmps[i]);
    return arena_strdup(g->a, res);
}

static char *gen_binary(G *g, Expr *e) {
    const char *op = e->op;
    Type *ta0 = e->lhs->ty, *tb0 = e->rhs->ty;
    if (!strcmp(op, "+") && ta0 && tb0 && ta0->kind == TY_STR &&
        tb0->kind == TY_STR)
        return gen_str_concat(g, e);
    if (!strcmp(op, "&&") || !strcmp(op, "||")) {
        /* short-circuit: the rhs must not run when the lhs already decides */
        int is_and = op[0] == '&';
        char *a = gen_expr(g, e->lhs);
        char *t = tmpname(g, "lg");
        estmt(g, "bool %s = %s;", t, a);
        estmt(g, "if (%s%s) {", is_and ? "" : "!", t);
        g->indent++;
        char *b = gen_expr(g, e->rhs);
        estmt(g, "%s = %s;", t, b);
        g->indent--;
        estmt(g, "}");
        return arena_strdup(g->a, t);
    }
    char *a = gen_expr(g, e->lhs);
    char *at = NULL;
    if (ta0 && is_ref(ta0) && e->lhs->owned) {
        at = tmpname(g, "ba");
        estmt(g, "%s %s = %s;", ctype(g, ta0), at, a);
        a = at;
    }
    char *b = gen_expr(g, e->rhs);
    char *bt = NULL;
    if (tb0 && is_ref(tb0) && e->rhs->owned) {
        bt = tmpname(g, "bb");
        estmt(g, "%s %s = %s;", ctype(g, tb0), bt, b);
        b = bt;
    }
    Type *ta = ta0, *tb = tb0;
    char *res;
    if (!strcmp(op, "..")) res = arena_printf(g->a, "lyn_range(%s, %s)", a, b);
    else if (!strcmp(op, "/") && ta && ta->kind == TY_INT && tb && tb->kind == TY_INT)
        res = e->proven ? arena_printf(g->a, "(%s / %s)", a, b)
                        : arena_printf(g->a, "lyn_div_i(%s, %s, __FILE__, __LINE__)",
                                       a, b);
    else if (!strcmp(op, "%"))
        res = e->proven ? arena_printf(g->a, "(%s %% %s)", a, b)
                        : arena_printf(g->a, "lyn_mod_i(%s, %s, __FILE__, __LINE__)",
                                       a, b);
    else if ((!strcmp(op, "==") || !strcmp(op, "!=")) && ta && ta->kind == TY_STR)
        res = arena_printf(g->a, "%slyn_str_eq(%s, %s)",
                           !strcmp(op, "==") ? "" : "!", a, b);
    else if ((!strcmp(op, "<") || !strcmp(op, "<=") || !strcmp(op, ">") ||
              !strcmp(op, ">=")) &&
             ta && ta->kind == TY_STR)
        res = arena_printf(g->a, "(lyn_str_cmp(%s, %s) %s 0)", a, b, op);
    else
        res = arena_printf(g->a, "(%s %s %s)", a, op, b);
    if (!at && !bt) return res;
    char *rt = tmpname(g, "bx");
    estmt(g, "%s %s = %s;", ctype(g, e->ty ? e->ty : ta), rt, res);
    if (at) pending_release(g, at);
    if (bt) pending_release(g, bt);
    return arena_strdup(g->a, rt);
}

static char *gen_builtin(G *g, Expr *e);

static char *gen_indirect_call(G *g, Expr *e) {
    const char *fv = e->var->is_global ? arena_printf(g->a, "g_%s", e->name)
                                       : local_name(g, e->name);
    char *args[32];
    int owned[32];
    int need = 0;
    for (int i = 0; i < e->nargs && i < 32; i++) {
        Type *at = e->args[i]->ty;
        char *ce = gen_expr(g, e->args[i]);
        owned[i] = is_ref(at) && e->args[i]->owned;
        if (owned[i]) {
            char *t = tmpname(g, "a");
            estmt(g, "%s %s = %s;", ctype(g, at), t, ce);
            args[i] = t;
            need = 1;
        } else {
            args[i] = ce;
        }
    }
    Type *rt = e->ty;
    Buf sig;
    buf_init(&sig);
    buf_printf(&sig, "LynValue (*)(void *");
    for (int i = 0; i < e->nargs && i < 32; i++) buf_puts(&sig, ", LynValue");
    buf_puts(&sig, ")");
    Buf call;
    buf_init(&call);
    buf_printf(&call, "((%s)%s.f.%s)(%s.env", sig.data, fv,
               e->nargs == 2 ? "fn2" : "fn1", fv);
    for (int i = 0; i < e->nargs && i < 32; i++) {
        buf_puts(&call, ", ");
        buf_puts(&call, box_call(g, e->args[i]->ty, args[i]));
    }
    buf_puts(&call, ")");
    char *result = arena_strdup(g->a, call.data);
    buf_free(&call);
    buf_free(&sig);
    if (rt && rt->kind != TY_VOID) {
        char *rv = tmpname(g, "rv");
        char *t = tmpname(g, "r");
        estmt(g, "LynValue %s = %s;", rv, result);
        estmt(g, "%s %s = %s;", ctype(g, rt), t, unbox(g, rt, rv));
        if (need)
            for (int i = 0; i < e->nargs && i < 32; i++)
                if (owned[i]) estmt(g, "lyn_release_((void *)%s);", args[i]);
        return arena_strdup(g->a, t);
    }
    estmt(g, "LynValue __discard = %s; (void)__discard;", result);
    if (need)
        for (int i = 0; i < e->nargs && i < 32; i++)
            if (owned[i]) estmt(g, "lyn_release_((void *)%s);", args[i]);
    return "((void)0)";
}

static char *gen_user_call(G *g, Expr *e) {
    if (e->var && e->var->ty && e->var->ty->kind == TY_FN)
        return gen_indirect_call(g, e);
    char *args[32];
    char *release_expr[32];
    int release_arg[32];
    int need = 0;
    memset(release_arg, 0, sizeof release_arg);
    memset(release_expr, 0, sizeof release_expr);
    for (int i = 0; i < e->nargs && i < 32; i++) {
        Type *at = e->args[i]->ty;
        Type *pt = e->callee && i < e->callee->nparams
                       ? e->callee->params[i].ty
                       : at;
        char *ce = gen_expr(g, e->args[i]);
        if (pt && pt->kind == TY_DYN && at && at->kind == TY_STRUCT && at->st) {
            if (!e->args[i]->owned) ce = arena_printf(g->a, "LYN_RETAIN(%s)", ce);
            ce = arena_printf(g->a, "Lyn_Dyn_%s__wrap(%s, &Lyn_VT_%s__%s)",
                              pt->tr ? pt->tr->name : pt->name, ce,
                              pt->tr ? pt->tr->name : pt->name,
                              st_cname(at->st));
            char *t = tmpname(g, "dyn");
            estmt(g, "%s %s = %s;", ctype(g, pt), t, ce);
            args[i] = t;
            release_expr[i] = t;
            release_arg[i] = 1;
            need = 1;
            continue;
        }
        if (is_ref(at) && e->args[i]->owned) {
            char *t = tmpname(g, "a");
            estmt(g, "%s %s = %s;", ctype(g, at), t, ce);
            args[i] = t;
            release_expr[i] = t;
            release_arg[i] = 1;
            need = 1;
        } else {
            args[i] = ce;
        }
        if (pt && at && pt->kind == TY_CSTR && at->kind == TY_STR) {
            args[i] = arena_printf(g->a, "(%s ? %s->data : NULL)", args[i],
                                   args[i]);
        } else if (pt && at && pt->kind == TY_STR && at->kind == TY_CSTR) {
            args[i] = arena_printf(g->a, "lyn_cstr_to_str(%s)", args[i]);
            release_expr[i] = args[i];
            release_arg[i] = 1;
            need = 1;
        } else if (pt && at && (pt->kind == TY_CSTR || pt->kind == TY_PTR) &&
                   at->kind == TY_NULL) {
            args[i] = "NULL";
        }
    }
    Buf call;
    buf_init(&call);
    buf_printf(&call, "lyn_fn_%s(", fn_cname(e->callee));
    for (int i = 0; i < e->nargs && i < 32; i++) {
        if (i) buf_puts(&call, ", ");
        buf_puts(&call, args[i]);
    }
    buf_puts(&call, ")");
    char *result = arena_strdup(g->a, call.data);
    buf_free(&call);
    if (!need) return result;
    Type *rt = e->ty;
    if (rt && rt->kind != TY_VOID) {
        char *t = tmpname(g, "r");
        estmt(g, "%s %s = %s;", ctype(g, rt), t, result);
        for (int i = 0; i < e->nargs && i < 32; i++)
            if (release_arg[i])
                estmt(g, "lyn_release_((void *)%s);", release_expr[i]);
        return arena_strdup(g->a, t);
    }
    estmt(g, "%s;", result);
    for (int i = 0; i < e->nargs && i < 32; i++)
        if (release_arg[i])
            estmt(g, "lyn_release_((void *)%s);", release_expr[i]);
    return "((void)0)";
}

static char *gen_lambda(G *g, Expr *e) {
    int id = ++g->lambda;
    char *name = arena_printf(g->a, "lyn_lambda_%d", id);
    char *envname = e->ncaps ? arena_printf(g->a, "LynEnv_%d", id) : NULL;
    e->lambda_fn = name;

    if (envname) {
        buf_printf(&g->lambdas, "typedef struct %s {\n  LynRef ref;\n", envname);
        for (int i = 0; i < e->ncaps; i++)
            buf_printf(&g->lambdas, "  %s c_%s;\n", ctype(g, e->cap_tys[i]),
                       e->caps[i]);
        buf_printf(&g->lambdas, "} %s;\n", envname);
        buf_printf(&g->lambdas, "static LYN_UNUSED void %s__drop(void *p) {\n  %s *__e = (%s *)p;\n",
                   envname, envname, envname);
        buf_puts(&g->lambdas, "  (void)__e;\n");
        for (int i = 0; i < e->ncaps; i++)
            if (is_ref(e->cap_tys[i]))
                buf_printf(&g->lambdas, "  lyn_release_((void *)__e->c_%s);\n",
                           e->caps[i]);
        buf_puts(&g->lambdas, "}\n\n");
    }

    /* Build the environment in the enclosing scope. The LynFn value owns it;
     * higher-order calls release it after the callback returns. */
    if (envname) {
        char *envtmp = tmpname(g, "env");
        estmt(g, "%s *%s = (%s *)lyn_obj_new(sizeof(%s), %s__drop);", envname,
              envtmp, envname, envname, envname);
        for (int i = 0; i < e->ncaps; i++) {
            const char *vn = local_name(g, e->caps[i]);
            if (is_ref(e->cap_tys[i]))
                estmt(g, "%s->c_%s = LYN_RETAIN(%s);", envtmp, e->caps[i], vn);
            else
                estmt(g, "%s->c_%s = %s;", envtmp, e->caps[i], vn);
        }
        e->cap_env = envtmp;
    }

    Buf *saved = g->cur;
    GScope *saved_scope = g->scope;
    int saved_indent = g->indent;
    Buf body;
    buf_init(&body);
    g->cur = &body;
    g->scope = NULL;
    g->indent = 1;
    gscope_push(g);
    buf_printf(g->cur, "static LYN_UNUSED LynValue %s(void *__env", name);
    if (e->nlparams == 0) buf_puts(g->cur, ", LynValue __p0");
    for (int i = 0; i < e->nlparams; i++) {
        buf_puts(g->cur, ", ");
        buf_printf(g->cur, "LynValue __p%d", i);
    }
    buf_puts(g->cur, ") {\n");
    if (e->nlparams == 0) buf_puts(g->cur, "  (void)__p0;\n");
    if (envname) {
        buf_printf(g->cur, "  %s *__e = (%s *)__env;\n", envname, envname);
        for (int i = 0; i < e->ncaps; i++) {
            buf_printf(g->cur, "  %s %s = __e->c_%s;\n",
                       ctype(g, e->cap_tys[i]), local_name(g, e->caps[i]),
                       e->caps[i]);
            buf_printf(g->cur, "  (void)%s;\n", local_name(g, e->caps[i]));
        }
    } else {
        buf_puts(g->cur, "  (void)__env;\n");
    }
    for (int i = 0; i < e->nlparams; i++) {
        Type *pt = e->lparams[i].ty;
        const char *cn = local_name(g, e->lparams[i].name);
        estmt(g, "%s %s = %s;", ctype(g, pt), cn,
              unbox(g, pt, arena_printf(g->a, "__p%d", i)));
        gscope_declare(g, cn, pt, 0);
        estmt(g, "(void)%s;", cn);
    }
    if (e->lbody) {
        int explicit_return = 0;
        for (int i = 0; i < e->lbody->nstmts; i++) {
            Stmt *st = e->lbody->stmts[i];
            if (i + 1 == e->lbody->nstmts && st->kind == ST_EXPR)
                continue; /* emitted as the lambda result below */
            if (st->kind == ST_RETURN && st->ret) {
                char *ce = gen_owned(g, st->ret);
                estmt(g, "LynValue __lyn_lr = %s;", box_call(g, st->ret->ty, ce));
                gen_cleanup(g, g->scope, NULL);
                estmt(g, "return __lyn_lr;");
                explicit_return = 1;
                break;
            } else {
                gen_stmt(g, st);
            }
        }
        if (!explicit_return) {
            Expr *last = block_last_expr(e->lbody);
            if (last) {
                char *ce = gen_owned(g, last);
                estmt(g, "LynValue __lyn_lr = %s;", box_call(g, last->ty, ce));
                gen_cleanup(g, g->scope, NULL);
                estmt(g, "return __lyn_lr;");
            } else {
                gen_cleanup(g, g->scope, NULL);
                estmt(g, "return lyn_val_void();");
            }
        }
    } else {
        char *ce = gen_owned(g, e->rhs);
        estmt(g, "return %s;", box_call(g, e->rhs->ty, ce));
    }
    gscope_pop(g);
    buf_puts(g->cur, "}\n\n");
    buf_puts(&g->lambdas, body.data);
    buf_free(&body);
    g->cur = saved;
    g->scope = saved_scope;
    g->indent = saved_indent;
    return arena_printf(g->a,
                        "(LynFn){ .f = { .%s = %s }, .arity = %d, .env = %s }",
                        e->nlparams == 2 ? "fn2" : "fn1", name, e->nlparams,
                        e->cap_env ? e->cap_env : "NULL");
}

static void release_lambda_arg(G *g, Expr *a) {
    if (a && a->kind == EX_LAMBDA && a->cap_env)
        estmt(g, "lyn_release_((void *)%s);", a->cap_env);
}

/* Wrap a lambda handler so it can live in a route table for the lifetime of
 * the server. The environment is owned by the route, not by the temporary. */
static const char *gen_route_lambda(G *g, Expr *h) {
    char *lf = gen_expr(g, h);
    char *tmp = tmpname(g, "lh");
    estmt(g, "LynFn %s = %s;", tmp, lf);
    const char *wrap = arena_printf(g->a, "lyn_route_%s", h->lambda_fn);
    buf_printf(&g->lambdas,
               "static LYN_UNUSED LynHttpResponse *%s(void *env, LynHttpRequest *req) {\n"
               "  LynValue __r = %s(env, lyn_val_ptr((void *)req));\n"
               "  return (LynHttpResponse *)__r.as.p;\n}\n\n",
               wrap, h->lambda_fn);
    return arena_printf(g->a, "%s, %s.env", wrap, tmp);
}

static Expr *block_last_expr(Stmt *s) {
    if (!s || s->nstmts == 0) return NULL;
    Stmt *last = s->stmts[s->nstmts - 1];
    if (last->kind == ST_EXPR) return last->expr;
    return NULL;
}

static char *gen_if_expr(G *g, Expr *e) {
    char *t = tmpname(g, "if");
    Type *rt = e->ty;
    char *cond = gen_expr(g, e->cond);
    estmt(g, "%s %s;", ctype(g, rt), t);
    estmt(g, "if (%s) {", cond);
    g->indent++;
    gscope_push(g);
    Stmt *tb = e->then_block;
    for (int i = 0; i + 1 < tb->nstmts; i++) gen_stmt(g, tb->stmts[i]);
    Expr *tv = block_last_expr(tb);
    if (tv) {
        char *a = gen_owned(g, tv);
        estmt(g, "%s = %s;", t, a);
    }
    gen_cleanup(g, g->scope, g->scope->parent);
    gscope_pop(g);
    g->indent--;
    estmt(g, "} else {");
    g->indent++;
    gscope_push(g);
    Stmt *eb = e->else_block;
    if (eb && eb->kind == ST_BLOCK) {
        for (int i = 0; i + 1 < eb->nstmts; i++) gen_stmt(g, eb->stmts[i]);
        Expr *ev = block_last_expr(eb);
        if (ev) {
            char *b = gen_owned(g, ev);
            estmt(g, "%s = %s;", t, b);
        }
    } else if (eb) {
        gen_stmt(g, eb);
    }
    gen_cleanup(g, g->scope, g->scope->parent);
    gscope_pop(g);
    g->indent--;
    estmt(g, "}");
    return arena_strdup(g->a, t);
}

static char *gen_expr(G *g, Expr *e) {
    if (!e) return "0";
    if (e->c_override) return (char *)e->c_override;
    switch (e->kind) {
        case EX_INT:
            return arena_printf(g->a, "((int64_t)%lldLL)", (long long)e->ival);
        case EX_FLOAT: {
            char buf[64];
            snprintf(buf, sizeof buf, "%.17g", e->fval);
            if (!strchr(buf, '.') && !strchr(buf, 'e') && !strchr(buf, 'E'))
                strncat(buf, ".0", sizeof buf - strlen(buf) - 1);
            return arena_printf(g->a, "((double)%s)", buf);
        }
        case EX_BOOL: return e->bval ? "true" : "false";
        case EX_NULL: return "NULL";
        case EX_STR: {
            Buf b;
            buf_init(&b);
            for (int i = 0; i < e->nparts; i++)
                if (e->parts[i].lit) buf_puts(&b, e->parts[i].lit);
            char *r = gen_str_parts_expr(g, b.data ? b.data : "");
            buf_free(&b);
            return r;
        }
        case EX_INTERP: return gen_interp(g, e);
        case EX_IDENT:
            if (g->in_ensures && !strcmp(e->name, "result")) return "__lyn_result";
            if (g->in_struct_inv && e->var)
                return arena_printf(g->a, "self->%s", e->name);
            if (e->var && e->var->is_global)
                return arena_printf(g->a, "g_%s", e->name);
            if (e->var) return arena_printf(g->a, "%s", local_name(g, e->name));
            if (e->callee) return arena_printf(g->a, "(void *)lyn_fn_%s",
                                               fn_cname(e->callee));
            for (int i = 0; i < g->p->nconsts; i++)
                if (!strcmp(g->p->consts[i]->name, e->name)) {
                    if (g->p->consts[i]->ty->kind == TY_STR)
                        return arena_printf(g->a, "lyn_const_%s()",
                                            const_cname(g->p->consts[i]));
                    break;
                }
            return arena_printf(g->a, "lyn_const_%s", e->name);
        case EX_BINARY: return gen_binary(g, e);
        case EX_UNARY: {
            if (e->op && !strcmp(e->op, "?")) {
                Type *t = e->lhs->ty;
                char *inner = gen_owned(g, e->lhs);
                char *t1 = tmpname(g, "q");
                estmt(g, "%s %s = %s;", ctype(g, t), t1, inner);
                pending_add(g, t1);
                if (t && t->kind == TY_OPTION) {
                    estmt(g, "if (!lyn_opt_is_some(%s)) {", t1);
                    g->indent++;
                    gen_cleanup(g, g->scope, NULL);
                    estmt(g, "return lyn_opt_none();");
                    g->indent--;
                    estmt(g, "}");
                } else {
                    int propagates = g->fn && g->fn->ret &&
                                     (g->fn->ret->kind == TY_RESULT ||
                                      g->fn->ret->kind == TY_OPTION);
                    estmt(g, "if (!lyn_res_is_ok(%s)) {", t1);
                    g->indent++;
                    if (propagates) {
                        estmt(g, "LynRes *__lyn_prop = lyn_res_propagate(%s);", t1);
                        gen_cleanup(g, g->scope, NULL);
                        estmt(g, "return __lyn_prop;");
                    } else {
                        estmt(g, "lyn_panic_str(lyn_res_error(%s));", t1);
                    }
                    g->indent--;
                    estmt(g, "}");
                }
                Type *vt = t && t->a ? t->a : NULL;
                char *t2 = tmpname(g, "u");
                if (vt && is_ref(vt))
                    estmt(g, "%s %s = (%s)LYN_RETAIN(%s->v.as.p);", ctype(g, vt), t2,
                          ctype(g, vt), t1);
                else
                    estmt(g, "%s %s = %s;", ctype(g, vt ? vt : e->ty), t2,
                          unbox(g, vt ? vt : e->ty,
                                arena_printf(g->a, "%s->v", t1)));
                pending_release(g, t1);
                return arena_strdup(g->a, t2);
            }
            {
                char *a = gen_expr(g, e->lhs);
                if (e->op && !strcmp(e->op, "!")) return arena_printf(g->a, "(!%s)", a);
                return arena_printf(g->a, "(-%s)", a);
            }
        }
        case EX_CALL:
        case EX_PIPE: return e->is_builtin ? gen_builtin(g, e) : gen_user_call(g, e);
        case EX_METHOD: return gen_builtin(g, e);
        case EX_FIELD: {
            char *base = gen_expr(g, e->lhs);
            if (e->lhs->ty && e->lhs->ty->kind == TY_HTTPREQ)
                return arena_printf(g->a, "lyn_req_%s(%s)", e->field, base);
            if (e->lhs->ty && e->lhs->ty->kind == TY_PROCESS) {
                const char *fld = !strcmp(e->field, "stdout") ? "stdout_text"
                                 : !strcmp(e->field, "stderr") ? "stderr_text"
                                 : e->field;
                return arena_printf(g->a, "%s->%s", base, fld);
            }
            return arena_printf(g->a, "%s->%s", base, e->field);
        }
        case EX_INDEX: {
            char *base = gen_expr(g, e->lhs);
            char *idx = gen_expr(g, e->rhs);
            Type *bt = e->lhs->ty;
            if (bt && bt->kind == TY_MAP) {
                char *kv = tmpname(g, "mv");
                estmt(g, "LynValue %s = lyn_map_get(%s, %s);", kv, base,
                      box_call(g, bt->a, idx));
                estmt(g, "if (%s.tag == LYN_TAG_VOID) lyn_panic(\"key\", \"map key "
                         "not found\", __FILE__, __LINE__);", kv);
                return arena_strdup(g->a, unbox(g, e->ty, kv));
            }
            return arena_strdup(
                g->a, unbox(g, e->ty,
                            arena_printf(g->a, "lyn_list_get(%s, %s)", base, idx)));
        }
        case EX_LIST: {
            char *t = tmpname(g, "l");
            estmt(g, "LynList *%s = lyn_list_new(%d);", t,
                  type_tag(e->ty && e->ty->a ? e->ty->a : NULL));
            for (int i = 0; i < e->nargs; i++) {
                char *ce = gen_owned(g, e->args[i]);
                Type *et = e->args[i]->ty;
                if (is_ref(et)) {
                    char *tmp = tmpname(g, "el");
                    estmt(g, "%s %s = %s;", ctype(g, et), tmp, ce);
                    estmt(g, "lyn_list_push(%s, %s);", t, box_call(g, et, tmp));
                    estmt(g, "lyn_release_((void *)%s);", tmp);
                } else {
                    estmt(g, "lyn_list_push(%s, %s);", t, box_call(g, et, ce));
                }
            }
            return arena_strdup(g->a, t);
        }
        case EX_STRUCTLIT: {
            StructDecl *s = e->slit;
            if (!s) return "0";
            char *t = tmpname(g, "st");
            estmt(g, "Lyn_%s *%s = Lyn_%s__new();", st_cname(s), t, st_cname(s));
            for (int i = 0; i < e->nsvals; i++) {
                FieldDecl *fd = NULL;
                for (int k = 0; k < s->nfields; k++)
                    if (!strcmp(s->fields[k].name, e->snames[i])) fd = &s->fields[k];
                char *ce = gen_owned(g, e->svals[i]);
                if (fd && is_ref(fd->ty))
                    estmt(g, "if (%s->%s) lyn_release_((void *)%s->%s);", t,
                          e->snames[i], t, e->snames[i]);
                estmt(g, "%s->%s = %s;", t, e->snames[i], ce);
            }
            if (s->ninvs > 0)
                estmt(g, "if (!Lyn_%s__inv(%s)) lyn_contract_fail(\"%s\", "
                         "\"invariant\", \"struct invariant\", __FILE__, __LINE__);",
                      s->name, t, s->name);
            return arena_strdup(g->a, t);
        }
        case EX_LAMBDA: return gen_lambda(g, e);
        case EX_IF: return gen_if_expr(g, e);
        default: return "0";
    }
}

static char *coerce_value(G *g, Type *dst, Type *src, char *ce) {
    if (!dst || !src) return ce;
    if (dst->kind == TY_STR && src->kind == TY_CSTR)
        return arena_printf(g->a, "lyn_cstr_to_str(%s)", ce);
    if (dst->kind == TY_CSTR && src->kind == TY_STR)
        return arena_printf(g->a, "(%s ? %s->data : NULL)", ce, ce);
    if ((dst->kind == TY_CSTR || dst->kind == TY_PTR) && src->kind == TY_NULL)
        return "NULL";
    return ce;
}

static char *gen_to_dst(G *g, Type *dst, Expr *e) {
    char *ce;
    if (dst && dst->kind == TY_CSTR && e && e->ty && e->ty->kind == TY_STR)
        ce = gen_expr(g, e);
    else
        ce = gen_owned(g, e);
    if (dst && dst->kind == TY_DYN && e && e->ty && e->ty->kind == TY_STRUCT &&
        e->ty->st)
        return arena_printf(g->a, "Lyn_Dyn_%s__wrap(%s, &Lyn_VT_%s__%s)",
                            dst->tr ? dst->tr->name : dst->name, ce,
                            dst->tr ? dst->tr->name : dst->name,
                            st_cname(e->ty->st));
    return coerce_value(g, dst, e ? e->ty : NULL, ce);
}

static char *gen_owned(G *g, Expr *e) {
    char *ce = gen_expr(g, e);
    if (e && e->ty && is_ref(e->ty) && !e->owned)
        return arena_printf(g->a, "LYN_RETAIN(%s)", ce);
    return ce;
}

/* Copy a function value while taking ownership of its environment. Lambdas
 * and calls already return a fresh +1; identifiers and parameters are borrowed. */
static char *gen_fn_owned(G *g, Expr *e) {
    char *ce = gen_expr(g, e);
    if (!e) return ce;
    int fresh = e->kind == EX_LAMBDA || (e->kind == EX_CALL && e->owned);
    if (fresh) return ce;
    char *t = tmpname(g, "fn");
    estmt(g, "LynFn %s = %s;", t, ce);
    estmt(g, "if (%s.env) lyn_retain_(%s.env);", t, t);
    return arena_strdup(g->a, t);
}

static char *finish_release(G *g, Type *rt, char *expr, const char *tmp) {
    if (!tmp) return expr;
    char *t = tmpname(g, "rv");
    if (rt && rt->kind != TY_VOID) {
        estmt(g, "%s %s = %s;", ctype(g, rt), t, expr);
        estmt(g, "lyn_release_((void *)%s);", tmp);
        return arena_strdup(g->a, t);
    }
    estmt(g, "%s;", expr);
    estmt(g, "lyn_release_((void *)%s);", tmp);
    return "((void)0)";
}

static char *retain_if(G *g, Type *t, const char *ce) {
    if (is_ref(t)) return arena_printf(g->a, "LYN_RETAIN(%s)", ce);
    return arena_strdup(g->a, ce);
}

static char *gen_method(G *g, Expr *e) {
    Type *recv = e->lhs->ty;
    const char *m = e->name;
    char *rc;
    const char *recv_tmp = NULL;
    if (recv && is_ref(recv) && e->lhs->owned) {
        recv_tmp = tmpname(g, "rc");
        char *v = gen_expr(g, e->lhs);
        estmt(g, "%s %s = %s;", ctype(g, recv), recv_tmp, v);
        rc = arena_strdup(g->a, recv_tmp);
    } else {
        rc = gen_expr(g, e->lhs);
    }
    int route_method = recv && recv->kind == TY_SERVER &&
                       (!strcmp(m, "get") || !strcmp(m, "post") ||
                        !strcmp(m, "put") || !strcmp(m, "delete") ||
                        !strcmp(m, "ws"));
    char *a0 = e->nargs > 0 ? gen_expr(g, e->args[0]) : NULL;
    char *a1 = e->nargs > 1 &&
                       !(route_method && e->args[1]->kind == EX_LAMBDA)
                   ? gen_expr(g, e->args[1])
                   : NULL;
    char *a2 = e->nargs > 2 ? gen_expr(g, e->args[2]) : NULL;
    char *out = NULL;
    Type *rt = e->ty;
    if (recv && recv->kind == TY_STRUCT && e->callee && e->callee->is_impl) {
        Buf call;
        buf_init(&call);
        buf_printf(&call, "lyn_fn_%s(%s", fn_cname(e->callee), rc);
        if (e->nargs > 0) buf_printf(&call, ", %s", a0);
        if (e->nargs > 1) buf_printf(&call, ", %s", a1);
        if (e->nargs > 2) buf_printf(&call, ", %s", a2);
        buf_puts(&call, ")");
        out = arena_strdup(g->a, call.data);
        buf_free(&call);
        return finish_release(g, rt, out, recv_tmp);
    }
    if (recv && recv->kind == TY_DYN && e->trait_method) {
        Buf call;
        buf_init(&call);
        buf_printf(&call, "%s->vt->m%d(%s->self", rc,
                   e->trait_method->vtable_index, rc);
        if (e->nargs > 0) buf_printf(&call, ", %s", a0);
        if (e->nargs > 1) buf_printf(&call, ", %s", a1);
        if (e->nargs > 2) buf_printf(&call, ", %s", a2);
        buf_puts(&call, ")");
        out = arena_strdup(g->a, call.data);
        buf_free(&call);
        return finish_release(g, rt, out, recv_tmp);
    }
#define RET(expr)                                                              \
    do {                                                                       \
        out = (char *)(expr);                                                  \
        return finish_release(g, rt, out, recv_tmp);                           \
    } while (0)

    if (recv && recv->kind == TY_STR) {
        if (!strcmp(m, "len")) RET(arena_printf(g->a, "lyn_str_len(%s)", rc));
        if (!strcmp(m, "upper")) RET(arena_printf(g->a, "lyn_str_upper(%s)", rc));
        if (!strcmp(m, "lower")) RET(arena_printf(g->a, "lyn_str_lower(%s)", rc));
        if (!strcmp(m, "trim")) RET(arena_printf(g->a, "lyn_str_trim(%s)", rc));
        if (!strcmp(m, "replace"))
            RET(arena_printf(g->a, "lyn_str_replace(%s, %s, %s)", rc, a0, a1));
        if (!strcmp(m, "split")) RET(arena_printf(g->a, "lyn_str_split(%s, %s)", rc, a0));
        if (!strcmp(m, "chars"))
            RET(arena_printf(g->a, "lyn_str_chars_list(%s)", rc));
        if (!strcmp(m, "contains"))
            RET(arena_printf(g->a, "lyn_str_contains(%s, %s)", rc, a0));
        if (!strcmp(m, "starts_with"))
            RET(arena_printf(g->a, "lyn_str_starts_with(%s, %s)", rc, a0));
        if (!strcmp(m, "ends_with"))
            RET(arena_printf(g->a, "lyn_str_ends_with(%s, %s)", rc, a0));
        if (!strcmp(m, "index_of"))
            RET(arena_printf(g->a, "lyn_str_index_of(%s, %s)", rc, a0));
        if (!strcmp(m, "slice"))
            RET(arena_printf(g->a, "lyn_str_slice(%s, %s, %s)", rc, a0, a1));
        if (!strcmp(m, "substr"))
            RET(arena_printf(g->a, "lyn_str_substr(%s, %s, %s)", rc, a0, a1));
        if (!strcmp(m, "repeat"))
            RET(arena_printf(g->a, "lyn_str_repeat(%s, %s)", rc, a0));
        if (!strcmp(m, "char_at"))
            RET(arena_printf(g->a, "lyn_str_char_at(%s, %s)", rc, a0));
        if (!strcmp(m, "is_empty"))
            RET(arena_printf(g->a, "(lyn_str_len(%s) == 0)", rc));
        if (!strcmp(m, "to_int")) RET(arena_printf(g->a, "lyn_str_to_int(%s)", rc));
        if (!strcmp(m, "to_float"))
            RET(arena_printf(g->a, "lyn_str_to_float(%s)", rc));
        if (!strcmp(m, "to_bool")) RET(arena_printf(g->a, "lyn_str_to_bool(%s)", rc));
    }
    if (recv && recv->kind == TY_LIST) {
        Type *elem = recv->a;
        if (!strcmp(m, "len")) RET(arena_printf(g->a, "lyn_list_len(%s)", rc));
        if (!strcmp(m, "is_empty"))
            RET(arena_printf(g->a, "(lyn_list_len(%s) == 0)", rc));
        if (!strcmp(m, "push")) {
            estmt(g, "lyn_list_push(%s, %s);", rc, box_call(g, e->args[0]->ty, a0));
            if (is_ref(e->args[0]->ty) && e->args[0]->owned)
                estmt(g, "lyn_release_((void *)%s);", a0);
            RET("((void)0)");
        }
        if (!strcmp(m, "pop")) {
            char *pv = tmpname(g, "pv");
            estmt(g, "LynValue %s = lyn_list_pop(%s);", pv, rc);
            RET(unbox(g, elem, pv));
        }
        if (!strcmp(m, "get"))
            RET(retain_if(g, elem,
                          unbox(g, elem,
                                arena_printf(g->a, "lyn_list_get(%s, %s)", rc, a0))));
        if (!strcmp(m, "set")) {
            estmt(g, "lyn_list_set(%s, %s, %s);", rc, a0,
                  box_call(g, e->args[1]->ty, a1));
            if (is_ref(e->args[1]->ty) && e->args[1]->owned)
                estmt(g, "lyn_release_((void *)%s);", a1);
            RET("((void)0)");
        }
        if (!strcmp(m, "insert")) {
            estmt(g, "lyn_list_insert(%s, %s, %s);", rc, a0,
                  box_call(g, e->args[1]->ty, a1));
            if (is_ref(e->args[1]->ty) && e->args[1]->owned)
                estmt(g, "lyn_release_((void *)%s);", a1);
            RET("((void)0)");
        }
        if (!strcmp(m, "clear")) {
            estmt(g, "lyn_list_clear(%s);", rc);
            RET("((void)0)");
        }
        if (!strcmp(m, "clone")) RET(arena_printf(g->a, "lyn_list_clone(%s)", rc));
        if (!strcmp(m, "slice"))
            RET(arena_printf(g->a, "lyn_list_slice(%s, %s, %s)", rc, a0, a1));
        if (!strcmp(m, "reverse")) RET(arena_printf(g->a, "lyn_list_reverse(%s)", rc));
        if (!strcmp(m, "join"))
            RET(arena_printf(g->a, "lyn_str_join_list(%s, %s)", rc, a0));
        if (!strcmp(m, "filter") || !strcmp(m, "map") || !strcmp(m, "sort_by")) {
            const char *fn = !strcmp(m, "filter") ? "lyn_filter"
                             : !strcmp(m, "map") ? "lyn_map" : "lyn_sort_by";
            char *t = tmpname(g, "hof");
            estmt(g, "%s %s = %s(%s, %s);", ctype(g, rt), t, fn, rc, a0);
            release_lambda_arg(g, e->args[0]);
            RET(arena_strdup(g->a, t));
        }
        if (!strcmp(m, "for_each")) {
            estmt(g, "lyn_for_each(%s, %s);", rc, a0);
            release_lambda_arg(g, e->args[0]);
            RET("((void)0)");
        }
        if (!strcmp(m, "contains") || !strcmp(m, "index_of")) {
            const char *fn = "lyn_list_index_of_ptr";
            if (elem && elem->kind == TY_INT) fn = "lyn_list_index_of_int";
            else if (elem && elem->kind == TY_STR) fn = "lyn_list_index_of_str";
            const char *idx = tmpname(g, "ix");
            estmt(g, "int64_t %s = %s(%s, %s);", idx, fn, rc,
                  elem && elem->kind == TY_INT ? a0 : (is_ref(elem) ? a0 : "NULL"));
            if (!strcmp(m, "contains")) RET(arena_printf(g->a, "(%s >= 0)", idx));
            RET(arena_strdup(g->a, idx));
        }
    }
    if (recv && recv->kind == TY_MAP) {
        Type *vt = recv->b;
        if (!strcmp(m, "set")) {
            estmt(g, "lyn_map_set(%s, %s, %s);", rc, box_call(g, recv->a, a0),
                  box_call(g, vt, a1));
            if (is_ref(e->args[0]->ty) && e->args[0]->owned)
                estmt(g, "lyn_release_((void *)%s);", a0);
            if (is_ref(e->args[1]->ty) && e->args[1]->owned)
                estmt(g, "lyn_release_((void *)%s);", a1);
            RET("true");
        }
        if (!strcmp(m, "get"))
            RET(arena_printf(g->a, "lyn_map_get_opt(%s, %s)", rc,
                             box_call(g, recv->a, a0)));
        if (!strcmp(m, "get_or"))
            RET(retain_if(g, vt,
                          unbox(g, vt,
                                arena_printf(g->a, "lyn_map_get_or(%s, %s, %s)", rc,
                                             box_call(g, recv->a, a0),
                                             box_call(g, vt, a1)))));
        if (!strcmp(m, "has"))
            RET(arena_printf(g->a, "lyn_map_has(%s, %s)", rc,
                             box_call(g, recv->a, a0)));
        if (!strcmp(m, "delete"))
            RET(arena_printf(g->a, "lyn_map_del(%s, %s)", rc,
                             box_call(g, recv->a, a0)));
        if (!strcmp(m, "len")) RET(arena_printf(g->a, "lyn_map_len(%s)", rc));
        if (!strcmp(m, "is_empty"))
            RET(arena_printf(g->a, "(lyn_map_len(%s) == 0)", rc));
        if (!strcmp(m, "keys")) RET(arena_printf(g->a, "lyn_map_keys(%s)", rc));
        if (!strcmp(m, "values")) RET(arena_printf(g->a, "lyn_map_values(%s)", rc));
    }
    if (recv && (recv->kind == TY_OPTION || recv->kind == TY_RESULT)) {
        Type *vt = recv->a;
        int is_opt = recv->kind == TY_OPTION;
        if (!strcmp(m, "is_some")) RET(arena_printf(g->a, "lyn_opt_is_some(%s)", rc));
        if (!strcmp(m, "is_none")) RET(arena_printf(g->a, "lyn_opt_is_none(%s)", rc));
        if (!strcmp(m, "is_ok")) RET(arena_printf(g->a, "lyn_res_is_ok(%s)", rc));
        if (!strcmp(m, "is_err")) RET(arena_printf(g->a, "lyn_res_is_err(%s)", rc));
        if (!strcmp(m, "error"))
            RET(arena_printf(g->a, "LYN_RETAIN(lyn_res_error(%s))", rc));
        if (!strcmp(m, "unwrap"))
            RET(retain_if(g, vt,
                          unbox(g, vt,
                                arena_printf(g->a, "%s(%s)",
                                             is_opt ? "lyn_opt_get" : "lyn_res_get",
                                             rc))));
        if (!strcmp(m, "unwrap_or"))
            RET(retain_if(g, vt,
                          unbox(g, vt,
                                arena_printf(g->a, "%s(%s, %s)",
                                             is_opt ? "lyn_opt_or" : "lyn_res_or", rc,
                                             box_call(g, vt, a0)))));
    }
    if (recv && recv->kind == TY_JSON) {
        if (!strcmp(m, "get"))
            RET(arena_printf(g->a, "lyn_json_get_opt(%s, %s)", rc, a0));
        if (!strcmp(m, "get_int"))
            RET(arena_printf(g->a, "lyn_json_get_int_opt(%s, %s)", rc, a0));
        if (!strcmp(m, "str")) RET(arena_printf(g->a, "lyn_json_to_str(%s)", rc));
        if (!strcmp(m, "int")) RET(arena_printf(g->a, "lyn_json_to_int(%s)", rc));
        if (!strcmp(m, "bool")) RET(arena_printf(g->a, "lyn_json_to_bool(%s)", rc));
        if (!strcmp(m, "encode")) RET(arena_printf(g->a, "lyn_json_encode(%s)", rc));
        if (!strcmp(m, "len")) RET(arena_printf(g->a, "lyn_json_len(%s)", rc));
    }
    if (recv && recv->kind == TY_HTTPREQ) {
        if (!strcmp(m, "header"))
            RET(arena_printf(g->a, "lyn_req_header(%s, %s)", rc, a0));
        if (!strcmp(m, "query")) RET(arena_printf(g->a, "lyn_req_query(%s, %s)", rc, a0));
        if (!strcmp(m, "param")) RET(arena_printf(g->a, "lyn_req_param(%s, %s)", rc, a0));
    }
    if (recv && recv->kind == TY_HTTPRESP) {
        if (!strcmp(m, "status") && e->nargs == 0)
            RET(arena_printf(g->a, "lyn_http_status(%s)", rc));
        if (!strcmp(m, "status"))
            RET(arena_printf(g->a, "lyn_http_res_status(%s, %s)", rc, a0));
        if (!strcmp(m, "header") && e->nargs == 1)
            RET(arena_printf(g->a, "lyn_http_header_get(%s, %s)", rc, a0));
        if (!strcmp(m, "header")) {
            estmt(g, "lyn_http_header(%s, %s, %s);", rc, a0, a1);
            RET(arena_strdup(g->a, rc));
        }
        if ((!strcmp(m, "json") || !strcmp(m, "html") || !strcmp(m, "text")) &&
            e->nargs == 0)
            RET(arena_printf(g->a, "lyn_http_body_text(%s)", rc));
        if (!strcmp(m, "json"))
            RET(arena_printf(g->a, "lyn_http_res_body(%s, 1, %s)", rc, a0));
        if (!strcmp(m, "html"))
            RET(arena_printf(g->a, "lyn_http_res_body(%s, 2, %s)", rc, a0));
        if (!strcmp(m, "text"))
            RET(arena_printf(g->a, "lyn_http_res_body(%s, 0, %s)", rc, a0));
    }
    if (recv && recv->kind == TY_CHANNEL) {
        Type *elem = recv->a;
        if (!strcmp(m, "send")) {
            estmt(g, "lyn_chan_send(%s, %s);", rc, box_call(g, elem, a0));
            if (is_ref(elem) && e->args[0]->owned)
                estmt(g, "lyn_release_((void *)%s);", a0);
            RET("true");
        }
        if (!strcmp(m, "recv")) RET(arena_printf(g->a, "lyn_chan_recv(%s)", rc));
        if (!strcmp(m, "try_recv"))
            RET(arena_printf(g->a, "lyn_chan_try_recv(%s)", rc));
        if (!strcmp(m, "close")) {
            estmt(g, "lyn_chan_close(%s);", rc);
            RET("((void)0)");
        }
        if (!strcmp(m, "len")) RET(arena_printf(g->a, "lyn_chan_len(%s)", rc));
        if (!strcmp(m, "is_empty"))
            RET(arena_printf(g->a, "(lyn_chan_len(%s) == 0)", rc));
    }
    if (recv && recv->kind == TY_TASK) {
        if (!strcmp(m, "join"))
            RET(arena_printf(g->a, "lyn_task_join(%s)", rc));
    }
    if (recv && recv->kind == TY_MUTEX) {
        if (!strcmp(m, "lock"))
            RET(unbox(g, rt, arena_printf(g->a, "lyn_mutex_lock(%s)", rc)));
        if (!strcmp(m, "unlock")) {
            estmt(g, "lyn_mutex_unlock(%s);", rc);
            RET("((void)0)");
        }
        if (!strcmp(m, "with_lock")) {
            char *t = tmpname(g, "ml");
            estmt(g, "LynValue %s = lyn_mutex_with_lock(%s, %s);", t, rc, a0);
            release_lambda_arg(g, e->args[0]);
            RET(unbox(g, rt, t));
        }
    }
    if (recv && recv->kind == TY_REGEX) {
        if (!strcmp(m, "is_match"))
            RET(arena_printf(g->a, "lyn_regex_is_match(%s, %s)", rc, a0));
        if (!strcmp(m, "find"))
            RET(arena_printf(g->a, "lyn_regex_find(%s, %s)", rc, a0));
        if (!strcmp(m, "find_all"))
            RET(arena_printf(g->a, "lyn_regex_find_all(%s, %s)", rc, a0));
        if (!strcmp(m, "replace_all"))
            RET(arena_printf(g->a, "lyn_regex_replace_all(%s, %s, %s)", rc, a0, a1));
    }
    if (recv && recv->kind == TY_WEBSOCKET) {
        if (!strcmp(m, "send"))
            RET(arena_printf(g->a, "lyn_ws_send(%s, %s, 1)", rc, a0));
        if (!strcmp(m, "send_binary"))
            RET(arena_printf(g->a, "lyn_ws_send(%s, %s, 0)", rc, a0));
        if (!strcmp(m, "close")) {
            estmt(g, "lyn_ws_close(%s, 1000, \"normal\");", rc);
            RET("((void)0)");
        }
    }
    if (recv && recv->kind == TY_SERVER) {
        if (!strcmp(m, "get") || !strcmp(m, "post") || !strcmp(m, "put") ||
            !strcmp(m, "delete")) {
            const char *verb = !strcmp(m, "get") ? "GET"
                               : !strcmp(m, "post") ? "POST"
                               : !strcmp(m, "put") ? "PUT" : "DELETE";
            Expr *h = e->args[1];
            if (h->kind == EX_LAMBDA) {
                const char *reg = gen_route_lambda(g, h);
                estmt(g, "lyn_http_route_env(%s, \"%s\", (%s)->data, %s);", rc,
                      verb, a0, reg);
            } else {
                const char *fnptr =
                    h->callee
                        ? arena_printf(g->a, "lyn_fn_%s", fn_cname(h->callee))
                        : "NULL";
                estmt(g, "lyn_http_route(%s, \"%s\", (%s)->data, (LynHandler)%s);",
                      rc, verb, a0, fnptr);
            }
            RET("((void)0)");
        }
        if (!strcmp(m, "static")) {
            estmt(g, "lyn_http_static(%s, (%s)->data, (%s)->data);", rc, a0, a1);
            RET("((void)0)");
        }
        if (!strcmp(m, "rate_limit")) {
            estmt(g, "lyn_http_rate_limit(%s, (%s)->data, %s, %s);", rc, a0,
                  a1 ? a1 : "0", a2 ? a2 : "0");
            RET("((void)0)");
        }
        if (!strcmp(m, "ws")) {
            Expr *h = e->args[1];
            char *lf = gen_expr(g, h);
            estmt(g, "lyn_http_ws_route(%s, (%s)->data, %s);", rc, a0, lf);
            release_lambda_arg(g, h);
            RET("((void)0)");
        }
        if (!strcmp(m, "listen"))
            RET(arena_printf(g->a, "lyn_http_listen_res(%s)", rc));
    }
    if (recv && recv->kind == TY_INT) {
        if (!strcmp(m, "to_str")) RET(arena_printf(g->a, "lyn_str_from_int(%s)", rc));
        if (!strcmp(m, "abs")) RET(arena_printf(g->a, "llabs(%s)", rc));
        if (!strcmp(m, "min"))
            RET(arena_printf(g->a, "(%s < %s ? %s : %s)", rc, a0, rc, a0));
        if (!strcmp(m, "max"))
            RET(arena_printf(g->a, "(%s > %s ? %s : %s)", rc, a0, rc, a0));
    }
    if (recv && recv->kind == TY_FLOAT) {
        if (!strcmp(m, "to_str"))
            RET(arena_printf(g->a, "lyn_str_from_float(%s)", rc));
        if (!strcmp(m, "to_int")) RET(arena_printf(g->a, "((int64_t)%s)", rc));
    }
#undef RET
    estmt(g, "/* unresolved method %s */", m ? m : "?");
    return finish_release(g, rt, "((void)0)", recv_tmp);
}

static char *gen_print(G *g, Expr *e, int nl, int err) {
    Expr *a = e->args[0];
    Type *t = a->ty;
    char *ce = gen_expr(g, a);
    if (t && t->kind == TY_STR) {
        estmt(g, "lyn_%s_str(%s);", err ? "eprintln" : (nl ? "println" : "print"), ce);
    } else if (t && t->kind == TY_INT) {
        estmt(g, "lyn_print%s_int(%s);", nl ? "ln" : "", ce);
    } else if (t && t->kind == TY_FLOAT) {
        estmt(g, "lyn_print%s_float(%s);", nl ? "ln" : "", ce);
    } else if (t && t->kind == TY_BOOL) {
        estmt(g, "lyn_print%s_bool(%s);", nl ? "ln" : "", ce);
    } else if (t && t->kind == TY_LIST && (!t->a || t->a->kind != TY_STR)) {
        estmt(g, "lyn_print%s_list(%s);", nl ? "ln" : "", ce);
    } else {
        char *j = tmpname(g, "pj");
        estmt(g, "LynJson *%s = %s;", j, to_json_expr(g, t, ce));
        estmt(g, "lyn_print%s_json(%s);", nl ? "ln" : "", j);
        estmt(g, "lyn_release_((void *)%s);", j);
    }
    return "((void)0)";
}

static char *gen_builtin_inner(G *g, Expr *e);

/* Builtins borrow their arguments. Any argument that carries an owned
 * reference is materialised into a temporary and released after the call, so
 * that `f(g())` never leaks g()'s result. */
static char *gen_builtin(G *g, Expr *e) {
    int has_owned = 0;
    for (int i = 0; i < e->nargs; i++)
        if (e->args[i]->ty && is_ref(e->args[i]->ty) && e->args[i]->owned)
            has_owned = 1;
    if (!has_owned) return gen_builtin_inner(g, e);
    const char *tmps[16];
    int ntmps = 0;
    for (int i = 0; i < e->nargs && ntmps < 16; i++) {
        Expr *a = e->args[i];
        if (!(a->ty && is_ref(a->ty) && a->owned)) continue;
        char *ce = gen_expr(g, a);
        char *t = tmpname(g, "arg");
        estmt(g, "%s %s = %s;", ctype(g, a->ty), t, ce);
        a->c_override = t;
        a->owned = 0;
        tmps[ntmps++] = t;
    }
    char *res = gen_builtin_inner(g, e);
    Type *rt = e->ty;
    if (!rt || rt->kind == TY_VOID) {
        estmt(g, "%s;", res);
        for (int i = 0; i < ntmps; i++)
            estmt(g, "lyn_release_((void *)%s);", tmps[i]);
        return "((void)0)";
    }
    /* Always stage the result so the argument releases happen after the call
     * but before the enclosing expression consumes it. */
    char *t = tmpname(g, "bres");
    estmt(g, "%s %s = %s;", ctype(g, rt), t, res);
    for (int i = 0; i < ntmps; i++)
        estmt(g, "lyn_release_((void *)%s);", tmps[i]);
    return arena_strdup(g->a, t);
}

static char *gen_builtin_inner(G *g, Expr *e) {
    if (e->kind == EX_METHOD) return gen_method(g, e);
    const char *n = e->name;
    if (!n) return "0";
    Type *rt = e->ty;
    Expr **a = e->args;

    if (!strcmp(n, "io.print")) return gen_print(g, e, 0, 0);
    if (!strcmp(n, "io.println")) return gen_print(g, e, 1, 0);
    if (!strcmp(n, "io.eprintln")) return gen_print(g, e, 1, 1);
    if (!strcmp(n, "io.read_line")) return "lyn_io_read_line()";
    if (!strcmp(n, "io.args")) return "lyn_io_args()";
    if (!strcmp(n, "io.env")) {
        char *x = gen_expr(g, a[0]);
        return arena_printf(g->a, "lyn_io_env(%s)", x);
    }
    if (!strcmp(n, "io.exit")) {
        char *x = gen_expr(g, a[0]);
        estmt(g, "exit((int)(%s));", x);
        return "((void)0)";
    }
    if (!strcmp(n, "fs.read_text") || !strcmp(n, "fs.read")) {
        char *x = gen_expr(g, a[0]);
        return arena_printf(g->a, "lyn_fs_read_text(%s)", x);
    }
    if (!strcmp(n, "fs.write_text") || !strcmp(n, "fs.write")) {
        char *x = gen_expr(g, a[0]);
        char *y = gen_expr(g, a[1]);
        return arena_printf(g->a, "lyn_fs_write_text(%s, %s)", x, y);
    }
    if (!strcmp(n, "fs.append_text") || !strcmp(n, "fs.append")) {
        char *x = gen_expr(g, a[0]);
        char *y = gen_expr(g, a[1]);
        return arena_printf(g->a, "lyn_fs_append_text(%s, %s)", x, y);
    }
    if (!strcmp(n, "fs.exists")) {
        char *x = gen_expr(g, a[0]);
        return arena_printf(g->a, "lyn_fs_exists(%s)", x);
    }
    if (!strcmp(n, "fs.remove")) {
        char *x = gen_expr(g, a[0]);
        return arena_printf(g->a, "lyn_fs_remove(%s)", x);
    }
    if (!strcmp(n, "fs.mkdir")) {
        char *x = gen_expr(g, a[0]);
        return arena_printf(g->a, "lyn_fs_mkdir(%s)", x);
    }
    if (!strcmp(n, "fs.list_dir") || !strcmp(n, "fs.list")) {
        char *x = gen_expr(g, a[0]);
        return arena_printf(g->a, "lyn_fs_list_dir(%s)", x);
    }
    if (!strcmp(n, "json.encode") || !strcmp(n, "json.encode_map")) {
        char *x = gen_expr(g, a[0]);
        char *j = tmpname(g, "ej");
        estmt(g, "LynJson *%s = %s;", j, to_json_expr(g, a[0]->ty, x));
        char *s = tmpname(g, "es");
        estmt(g, "LynStr *%s = lyn_json_encode(%s);", s, j);
        estmt(g, "lyn_release_((void *)%s);", j);
        return arena_strdup(g->a, s);
    }
    if (!strcmp(n, "json.decode") || !strcmp(n, "json.parse_object")) {
        char *x = gen_expr(g, a[0]);
        return arena_printf(g->a, "lyn_json_decode(%s)", x);
    }
    if (!strcmp(n, "json.parse_or")) {
        char *x = gen_expr(g, a[0]);
        char *y = gen_expr(g, a[1]);
        return arena_printf(g->a, "lyn_json_parse_or(%s, %s)", x, y);
    }
    if (!strcmp(n, "json.get") || !strcmp(n, "json.get_str")) {
        char *x = gen_expr(g, a[0]);
        char *y = gen_expr(g, a[1]);
        return arena_printf(g->a, "lyn_json_get_opt(%s, %s)", x, y);
    }
    if (!strcmp(n, "json.get_int")) {
        char *x = gen_expr(g, a[0]);
        char *y = gen_expr(g, a[1]);
        return arena_printf(g->a, "lyn_json_get_int_opt(%s, %s)", x, y);
    }
    if (!strcmp(n, "json.get_bool")) {
        char *x = gen_expr(g, a[0]);
        char *y = gen_expr(g, a[1]);
        return arena_printf(g->a, "lyn_json_get_bool_opt(%s, %s)", x, y);
    }
    if (!strcmp(n, "json.get_list")) {
        char *x = gen_expr(g, a[0]);
        char *y = gen_expr(g, a[1]);
        return arena_printf(g->a, "lyn_json_path_list(%s, (%s)->data)", x, y);
    }
    if (!strcmp(n, "json.str")) {
        char *x = gen_expr(g, a[0]);
        return arena_printf(g->a, "lyn_json_to_str(%s)", x);
    }
    if (!strcmp(n, "json.int")) {
        char *x = gen_expr(g, a[0]);
        return arena_printf(g->a, "lyn_json_to_int(%s)", x);
    }
    if (!strcmp(n, "json.bool")) {
        char *x = gen_expr(g, a[0]);
        return arena_printf(g->a, "lyn_json_to_bool(%s)", x);
    }
    if (!strcmp(n, "json.kind")) {
        char *x = gen_expr(g, a[0]);
        return arena_printf(g->a, "lyn_str_new(lyn_json_kind(%s))", x);
    }
    if (!strcmp(n, "json.object")) return "lyn_json_obj()";
    if (!strcmp(n, "json.list")) return "lyn_json_list()";
    if (!strcmp(n, "json.len")) {
        char *x = gen_expr(g, a[0]);
        return arena_printf(g->a, "lyn_json_len(%s)", x);
    }
    if (!strcmp(n, "json.set")) {
        char *x = gen_expr(g, a[0]);
        char *y = gen_expr(g, a[1]);
        char *z = gen_expr(g, a[2]);
        if (a[2]->owned) {
            char *t = tmpname(g, "zv");
            estmt(g, "LynJson *%s = %s;", t, z);
            estmt(g, "lyn_json_set_json(%s, %s, %s);", x, y, t);
            estmt(g, "lyn_release_((void *)%s);", t);
        } else {
            estmt(g, "lyn_json_set_json(%s, %s, %s);", x, y, z);
        }
        return "((void)0)";
    }
    if (!strcmp(n, "json.set_str") || !strcmp(n, "json.set_int") ||
        !strcmp(n, "json.set_bool")) {
        char *x = gen_expr(g, a[0]);
        char *y = gen_expr(g, a[1]);
        char *z = gen_expr(g, a[2]);
        const char *fn = !strcmp(n, "json.set_str") ? "lyn_json_set_str"
                         : !strcmp(n, "json.set_int") ? "lyn_json_set_int"
                                                      : "lyn_json_set_bool";
        estmt(g, "%s(%s, %s, %s);", fn, x, y, z);
        return "((void)0)";
    }
    if (!strcmp(n, "json.push")) {
        char *x = gen_expr(g, a[0]);
        char *y = gen_expr(g, a[1]);
        if (a[1]->owned) {
            char *t = tmpname(g, "pv");
            estmt(g, "LynJson *%s = %s;", t, y);
            estmt(g, "lyn_json_append(%s, %s);", x, t);
            estmt(g, "lyn_release_((void *)%s);", t);
        } else {
            estmt(g, "lyn_json_append(%s, %s);", x, y);
        }
        return "((void)0)";
    }
    if (!strcmp(n, "crypto.sha256")) {
        char *x = gen_expr(g, a[0]);
        return arena_printf(g->a, "lyn_sha256(%s)", x);
    }
    if (!strcmp(n, "crypto.hmac_sha256")) {
        char *x = gen_expr(g, a[0]);
        char *y = gen_expr(g, a[1]);
        return arena_printf(g->a, "lyn_hmac_sha256(%s, %s)", x, y);
    }
    if (!strcmp(n, "crypto.random_token") || !strcmp(n, "crypto.random_hex")) {
        char *x = gen_expr(g, a[0]);
        return arena_printf(g->a, "lyn_random_token(%s)", x);
    }
    if (!strcmp(n, "crypto.uuid")) return "lyn_uuid()";
    if (!strcmp(n, "crypto.constant_eq")) {
        char *x = gen_expr(g, a[0]);
        char *y = gen_expr(g, a[1]);
        return arena_printf(g->a, "lyn_constant_eq(%s, %s)", x, y);
    }
    if (!strcmp(n, "db.open")) {
        char *x = gen_expr(g, a[0]);
        return arena_printf(g->a, "lyn_db_open_res(%s)", x);
    }
    if (!strcmp(n, "db.insert")) {
        char *x = gen_expr(g, a[0]);
        char *y = gen_expr(g, a[1]);
        char *z = gen_expr(g, a[2]);
        return arena_printf(g->a, "lyn_db_insert_s(%s, %s, %s)", x, y, z);
    }
    if (!strcmp(n, "db.get")) {
        char *x = gen_expr(g, a[0]);
        char *y = gen_expr(g, a[1]);
        char *z = gen_expr(g, a[2]);
        return arena_printf(g->a, "lyn_db_get_opt(%s, %s, %s)", x, y, z);
    }
    if (!strcmp(n, "db.all")) {
        char *x = gen_expr(g, a[0]);
        char *y = gen_expr(g, a[1]);
        return arena_printf(g->a, "lyn_db_all_s(%s, %s)", x, y);
    }
    if (!strcmp(n, "db.update")) {
        char *x = gen_expr(g, a[0]);
        char *y = gen_expr(g, a[1]);
        char *z = gen_expr(g, a[2]);
        char *w = gen_expr(g, a[3]);
        return arena_printf(g->a, "lyn_db_update_s(%s, %s, %s, %s)", x, y, z, w);
    }
    if (!strcmp(n, "db.delete")) {
        char *x = gen_expr(g, a[0]);
        char *y = gen_expr(g, a[1]);
        char *z = gen_expr(g, a[2]);
        return arena_printf(g->a, "lyn_db_delete_s(%s, %s, %s)", x, y, z);
    }
    if (!strcmp(n, "db.find")) {
        char *x = gen_expr(g, a[0]);
        char *y = gen_expr(g, a[1]);
        char *z = gen_expr(g, a[2]);
        char *w = gen_expr(g, a[3]);
        return arena_printf(g->a, "lyn_db_find_opt(%s, %s, %s, %s)", x, y, z, w);
    }
    if (!strcmp(n, "db.count")) {
        char *x = gen_expr(g, a[0]);
        char *y = gen_expr(g, a[1]);
        return arena_printf(g->a, "lyn_db_count_s(%s, %s)", x, y);
    }
    if (!strcmp(n, "db.flush")) {
        char *x = gen_expr(g, a[0]);
        estmt(g, "lyn_db_flush(%s);", x);
        return "((void)0)";
    }
    if (!strcmp(n, "db.close")) {
        char *x = gen_expr(g, a[0]);
        estmt(g, "lyn_db_close(%s);", x);
        return "((void)0)";
    }
    if (!strcmp(n, "db.exec")) {
        char *x = gen_expr(g, a[0]);
        char *y = gen_expr(g, a[1]);
        return arena_printf(g->a, "lyn_db_exec(%s, %s)", x, y);
    }
    if (!strcmp(n, "db.query_json")) {
        char *x = gen_expr(g, a[0]);
        char *y = gen_expr(g, a[1]);
        return arena_printf(g->a, "lyn_db_query_json(%s, %s)", x, y);
    }
    if (!strcmp(n, "HttpServer.new")) {
        char *x = gen_expr(g, a[0]);
        char *y = gen_expr(g, a[1]);
        return arena_printf(g->a, "lyn_http_server_new(%s, %s)", x, y);
    }
    if (!strcmp(n, "time.now_ms")) return "lyn_now_ms()";
    if (!strcmp(n, "time.now_ns")) return "lyn_time_now_ns()";
    if (!strcmp(n, "time.unix_sec")) return "lyn_time_unix_sec()";
    if (!strcmp(n, "time.unix_ms")) return "lyn_time_unix_ms()";
    if (!strcmp(n, "time.iso8601")) {
        char *x = gen_expr(g, a[0]);
        return arena_printf(g->a, "lyn_time_iso8601(%s)", x);
    }
    if (!strcmp(n, "time.iso8601_now")) return "lyn_time_iso8601_now()";
    if (!strcmp(n, "time.sleep_ms")) {
        char *x = gen_expr(g, a[0]);
        estmt(g, "lyn_time_sleep_ms(%s);", x);
        return "((void)0)";
    }
    if (!strcmp(n, "sync.mutex")) {
        char *x = gen_expr(g, a[0]);
        int tag = a[0]->ty ? type_tag(a[0]->ty) : 4;
        return arena_printf(g->a, "lyn_mutex_new(%s, %d)", box_call(g, a[0]->ty, x), tag);
    }
    if (!strcmp(n, "process.run") || !strcmp(n, "process.run_timeout")) {
        char *x = gen_expr(g, a[0]);
        char *y = gen_expr(g, a[1]);
        if (!strcmp(n, "process.run"))
            return arena_printf(g->a, "lyn_process_run(%s, %s)", x, y);
        char *z = gen_expr(g, a[2]);
        return arena_printf(g->a, "lyn_process_run_timeout(%s, %s, %s)", x, y, z);
    }
    if (!strcmp(n, "process.cwd")) return "lyn_process_cwd()";
    if (!strcmp(n, "process.set_cwd")) {
        char *x = gen_expr(g, a[0]);
        return arena_printf(g->a, "lyn_process_set_cwd(%s)", x);
    }
    if (!strcmp(n, "process.env")) {
        char *x = gen_expr(g, a[0]);
        return arena_printf(g->a, "lyn_process_env(%s)", x);
    }
    if (!strcmp(n, "process.set_env")) {
        char *x = gen_expr(g, a[0]);
        char *y = gen_expr(g, a[1]);
        return arena_printf(g->a, "lyn_process_set_env(%s, %s)", x, y);
    }
    if (!strcmp(n, "regex.compile")) {
        char *x = gen_expr(g, a[0]);
        return arena_printf(g->a, "lyn_regex_compile(%s)", x);
    }
    if (!strcmp(n, "regex.is_match") || !strcmp(n, "regex.find") ||
        !strcmp(n, "regex.find_all") || !strcmp(n, "regex.replace_all")) {
        char *x = gen_expr(g, a[0]);
        char *y = gen_expr(g, a[1]);
        if (!strcmp(n, "regex.is_match"))
            return arena_printf(g->a, "lyn_regex_is_match(%s, %s)", x, y);
        if (!strcmp(n, "regex.find"))
            return arena_printf(g->a, "lyn_regex_find(%s, %s)", x, y);
        if (!strcmp(n, "regex.find_all"))
            return arena_printf(g->a, "lyn_regex_find_all(%s, %s)", x, y);
        char *z = gen_expr(g, a[2]);
        return arena_printf(g->a, "lyn_regex_replace_all(%s, %s, %s)", x, y, z);
    }
    if (!strcmp(n, "log.debug") || !strcmp(n, "log.info") ||
        !strcmp(n, "log.warn") || !strcmp(n, "log.error")) {
        char *x = gen_expr(g, a[0]);
        const char *lvl = !strcmp(n, "log.debug") ? "debug"
                          : !strcmp(n, "log.info") ? "info"
                          : !strcmp(n, "log.warn") ? "warn" : "error";
        estmt(g, "lyn_log_write(\"%s\", %s);", lvl, x);
        return "((void)0)";
    }
    if (!strcmp(n, "log.set_json")) {
        char *x = gen_expr(g, a[0]);
        estmt(g, "lyn_log_set_json(%s);", x);
        return "((void)0)";
    }
    if (!strcmp(n, "log.set_level")) {
        char *x = gen_expr(g, a[0]);
        estmt(g, "lyn_log_set_level(%s);", x);
        return "((void)0)";
    }
    if (!strcmp(n, "assert")) {
        char *x = gen_expr(g, a[0]);
        estmt(g, "lyn_assert(%s, \"assert\", __FILE__, __LINE__);", x);
        return "((void)0)";
    }
    if (!strcmp(n, "assert_eq")) {
        char *x = gen_expr(g, a[0]);
        char *y = gen_expr(g, a[1]);
        Type *t = a[0]->ty;
        if (t && t->kind == TY_STR)
            estmt(g, "lyn_assert_eq_str(%s, %s, __FILE__, __LINE__);", x, y);
        else if (t && t->kind == TY_FLOAT)
            estmt(g, "lyn_assert_eq_float(%s, %s, __FILE__, __LINE__);", x, y);
        else if (t && (t->kind == TY_INT || t->kind == TY_BOOL))
            estmt(g, "lyn_assert_eq_int((int64_t)(%s), (int64_t)(%s), __FILE__, __LINE__);", x, y);
        else
            estmt(g, "lyn_assert_eq_ptr((void *)(%s), (void *)(%s), __FILE__, __LINE__);", x, y);
        return "((void)0)";
    }
    if (!strcmp(n, "ws.send")) {
        char *x = gen_expr(g, a[0]);
        char *y = gen_expr(g, a[1]);
        return arena_printf(g->a, "lyn_ws_send(%s, %s, 1)", x, y);
    }
    if (!strcmp(n, "ws.close")) {
        char *x = gen_expr(g, a[0]);
        estmt(g, "lyn_ws_close(%s, 1000, \"normal\");", x);
        return "((void)0)";
    }
    if (!strcmp(n, "http.set_retry")) {
        char *x = gen_expr(g, a[0]);
        char *y = gen_expr(g, a[1]);
        estmt(g, "lyn_http_set_retry(%s, %s);", x, y);
        return "((void)0)";
    }
    if (!strcmp(n, "http.server")) return "lyn_http_server()";
    if (!strcmp(n, "http.route")) {
        char *x = gen_expr(g, a[0]);
        char *y = gen_expr(g, a[1]);
        char *z = gen_expr(g, a[2]);
        Expr *h = a[3];
        if (h->kind == EX_LAMBDA) {
            const char *reg = gen_route_lambda(g, h);
            estmt(g, "lyn_http_route_env(%s, (%s)->data, (%s)->data, %s);", x, y,
                  z, reg);
        } else {
            const char *fp =
                h->callee ? arena_printf(g->a, "lyn_fn_%s", fn_cname(h->callee))
                          : "NULL";
            estmt(g, "lyn_http_route(%s, (%s)->data, (%s)->data, (LynHandler)%s);",
                  x, y, z, fp);
        }
        return "((void)0)";
    }
    if (!strcmp(n, "http.rate_limit") || !strcmp(n, "server.rate_limit")) {
        char *x = gen_expr(g, a[0]);
        char *y = gen_expr(g, a[1]);
        char *z = gen_expr(g, a[2]);
        char *w = gen_expr(g, a[3]);
        estmt(g, "lyn_http_rate_limit(%s, (%s)->data, %s, %s);", x, y, z, w);
        return "((void)0)";
    }
    if (!strcmp(n, "http.static")) {
        char *x = gen_expr(g, a[0]);
        char *y = gen_expr(g, a[1]);
        char *z = gen_expr(g, a[2]);
        estmt(g, "lyn_http_static(%s, (%s)->data, (%s)->data);", x, y, z);
        return "((void)0)";
    }
    if (!strcmp(n, "http.json") || !strcmp(n, "http.text") || !strcmp(n, "http.html")) {
        char *x = gen_expr(g, a[0]);
        char *y = gen_expr(g, a[1]);
        const char *fn = !strcmp(n, "http.json") ? "lyn_http_json"
                         : !strcmp(n, "http.text") ? "lyn_http_text"
                                                   : "lyn_http_html";
        return arena_printf(g->a, "%s(%s, %s)", fn, x, y);
    }
    if (!strcmp(n, "http.redirect")) {
        char *x = gen_expr(g, a[0]);
        return arena_printf(g->a, "lyn_http_redirect(%s)", x);
    }
    if (!strcmp(n, "http.sse")) {
        char *x = gen_expr(g, a[0]);
        return arena_printf(g->a, "lyn_http_sse(%s)", x);
    }
    if (!strcmp(n, "http.serve")) {
        char *x = gen_expr(g, a[0]);
        char *y = gen_expr(g, a[1]);
        return arena_printf(g->a, "lyn_http_serve_res(%s, %s)", x, y);
    }
    if (!strcmp(n, "http.get") || !strcmp(n, "http.post")) {
        char *url = gen_expr(g, a[0]);
        if (!strcmp(n, "http.get")) {
            char *hdrs = gen_expr(g, a[1]);
            return arena_printf(g->a, "lyn_http_client_get(%s, %s)", url, hdrs);
        }
        char *body = gen_expr(g, a[1]);
        char *hdrs = gen_expr(g, a[2]);
        return arena_printf(g->a, "lyn_http_client_post(%s, %s, %s)", url, body,
                            hdrs);
    }
    if (!strcmp(n, "http.stream_post")) {
        char *url = gen_expr(g, a[0]);
        char *body = gen_expr(g, a[1]);
        char *hdrs = gen_expr(g, a[2]);
        char *cb = gen_expr(g, a[3]);
        char *t = tmpname(g, "stream");
        estmt(g, "LynRes *%s = lyn_http_client_stream_post(%s, %s, %s, %s);", t,
              url, body, hdrs, cb);
        release_lambda_arg(g, a[3]);
        return arena_strdup(g->a, t);
    }
    if (!strcmp(n, "http.set_timeout")) {
        char *x = gen_expr(g, a[0]);
        return arena_printf(g->a, "lyn_http_set_timeout(%s)", x);
    }
    if (!strcmp(n, "chan")) {
        char *x = gen_expr(g, a[0]);
        int tag = e->generic ? type_tag(e->generic) : 4;
        return arena_printf(g->a, "lyn_chan_new(%s, %d)", x, tag);
    }
    if (!strcmp(n, "spawn")) {
        Expr *arg = a[0];
        char *f;
        if (arg->kind == EX_LAMBDA) {
            f = gen_expr(g, arg);
        } else if (arg->kind == EX_IDENT && arg->callee) {
            f = arena_printf(g->a,
                             "(LynFn){ .f.fn1 = (LynFn1)lyn_fn_%s, .arity = 0, "
                             ".env = NULL }",
                             fn_cname(arg->callee));
        } else {
            f = gen_expr(g, arg);
        }
        char *t = tmpname(g, "task");
        estmt(g, "LynTask *%s = lyn_task_spawn(%s);", t, f);
        return arena_strdup(g->a, t);
    }
    if (!strcmp(n, "await")) {
        char *x = gen_expr(g, a[0]);
        return arena_printf(g->a, "lyn_task_await(%s)", x);
    }
    if (!strcmp(n, "http.header")) {
        char *x = gen_expr(g, a[0]);
        char *y = gen_expr(g, a[1]);
        char *z = gen_expr(g, a[2]);
        estmt(g, "lyn_http_header(%s, %s, %s);", x, y, z);
        return "((void)0)";
    }
    if (!strcmp(n, "http.cors")) {
        char *x = gen_expr(g, a[0]);
        char *y = gen_expr(g, a[1]);
        estmt(g, "lyn_http_cors(%s, %s);", x, y);
        return "((void)0)";
    }
    if (!strcmp(n, "ai.tool") || !strcmp(n, "ai.call") || !strcmp(n, "ai.result")) {
        char *x = gen_expr(g, a[0]);
        char *y = gen_expr(g, a[1]);
        char *z = gen_expr(g, a[2]);
        const char *fn = !strcmp(n, "ai.tool") ? "lyn_ai_tool"
                         : !strcmp(n, "ai.call") ? "lyn_ai_call"
                                                 : "lyn_ai_result";
        return arena_printf(g->a, "%s(%s, %s, %s)", fn, x, y, z);
    }
    if (!strcmp(n, "ai.validate_args")) {
        char *x = gen_expr(g, a[0]);
        char *y = gen_expr(g, a[1]);
        return arena_printf(g->a, "lyn_ai_validate_args(%s, %s)", x, y);
    }
    if (!strcmp(n, "ai.extract_json")) {
        char *x = gen_expr(g, a[0]);
        return arena_printf(g->a, "lyn_ai_extract_json(%s)", x);
    }
    if (!strcmp(n, "ai.repair")) {
        char *x = gen_expr(g, a[0]);
        return arena_printf(g->a, "lyn_ai_repair(%s)", x);
    }
    if (!strcmp(n, "len")) {
        Type *t = a[0]->ty;
        char *x = gen_expr(g, a[0]);
        if (t && t->kind == TY_STR) return arena_printf(g->a, "lyn_str_len(%s)", x);
        if (t && t->kind == TY_LIST) return arena_printf(g->a, "lyn_list_len(%s)", x);
        if (t && t->kind == TY_MAP) return arena_printf(g->a, "lyn_map_len(%s)", x);
        if (t && t->kind == TY_JSON) return arena_printf(g->a, "lyn_json_len(%s)", x);
        return "0";
    }
    if (!strcmp(n, "map") && e->nargs == 0) return "lyn_map_new(4, 0)";
    if (!strcmp(n, "filter") || !strcmp(n, "map") || !strcmp(n, "sort_by") ||
        !strcmp(n, "for_each") || !strcmp(n, "any") || !strcmp(n, "all")) {
        char *x = gen_expr(g, a[0]);
        char *f = gen_expr(g, a[1]);
        const char *fn = !strcmp(n, "filter") ? "lyn_filter"
                         : !strcmp(n, "map") ? "lyn_map"
                         : !strcmp(n, "sort_by") ? "lyn_sort_by"
                         : !strcmp(n, "for_each") ? "lyn_for_each"
                         : !strcmp(n, "any") ? "lyn_any"
                                             : "lyn_all";
        if (!strcmp(n, "for_each")) {
            estmt(g, "%s(%s, %s);", fn, x, f);
            release_lambda_arg(g, a[1]);
            return "((void)0)";
        }
        char *t = tmpname(g, "hof");
        estmt(g, "%s %s = %s(%s, %s);", ctype(g, rt), t, fn, x, f);
        release_lambda_arg(g, a[1]);
        return arena_strdup(g->a, t);
    }
    if (!strcmp(n, "reduce")) {
        char *x = gen_expr(g, a[0]);
        char *init = gen_expr(g, a[1]);
        char *f = gen_expr(g, a[2]);
        char *t = tmpname(g, "rd");
        estmt(g, "LynValue %s = lyn_reduce(%s, %s, %s);", t, x,
              box_call(g, a[1]->ty, init), f);
        release_lambda_arg(g, a[2]);
        const char *u = unbox(g, rt, t);
        if (is_ref(rt)) return arena_printf(g->a, "LYN_RETAIN(%s)", u);
        return arena_strdup(g->a, u);
    }
    if (!strcmp(n, "sum")) {
        char *x = gen_expr(g, a[0]);
        if (rt && rt->kind == TY_FLOAT) return arena_printf(g->a, "lyn_sum_float(%s)", x);
        return arena_printf(g->a, "lyn_sum_int(%s)", x);
    }
    if (!strcmp(n, "join")) {
        char *x = gen_expr(g, a[0]);
        char *y = gen_expr(g, a[1]);
        return arena_printf(g->a, "lyn_str_join_list(%s, %s)", x, y);
    }
    if (!strcmp(n, "range")) {
        char *x = gen_expr(g, a[0]);
        char *y = gen_expr(g, a[1]);
        return arena_printf(g->a, "lyn_range(%s, %s)", x, y);
    }
    if (!strcmp(n, "panic")) {
        char *x = gen_expr(g, a[0]);
        estmt(g, "lyn_panic_str(%s);", x);
        return "((void)0)";
    }
    if (!strcmp(n, "ok")) {
        char *x = gen_expr(g, a[0]);
        return arena_printf(g->a, "lyn_res_ok(%s)", box_call(g, a[0]->ty, x));
    }
    if (!strcmp(n, "err")) {
        char *x = gen_expr(g, a[0]);
        return arena_printf(g->a, "lyn_res_err(%s)", x);
    }
    if (!strcmp(n, "some")) {
        char *x = gen_expr(g, a[0]);
        return arena_printf(g->a, "lyn_opt_some(%s)", box_call(g, a[0]->ty, x));
    }
    if (!strcmp(n, "none")) return "lyn_opt_none()";
    if (!strcmp(n, "int")) {
        Type *t = a[0]->ty;
        char *x = gen_expr(g, a[0]);
        if (t && t->kind == TY_STR) return arena_printf(g->a, "lyn_str_to_int(%s)", x);
        return arena_printf(g->a, "((int64_t)(%s))", x);
    }
    if (!strcmp(n, "float")) {
        Type *t = a[0]->ty;
        char *x = gen_expr(g, a[0]);
        if (t && t->kind == TY_STR) return arena_printf(g->a, "lyn_str_to_float(%s)", x);
        return arena_printf(g->a, "((double)(%s))", x);
    }
    if (!strcmp(n, "str")) {
        Type *t = a[0]->ty;
        char *x = gen_expr(g, a[0]);
        if (t && t->kind == TY_INT) return arena_printf(g->a, "lyn_str_from_int(%s)", x);
        if (t && t->kind == TY_FLOAT)
            return arena_printf(g->a, "lyn_str_from_float(%s)", x);
        if (t && t->kind == TY_BOOL)
            return arena_printf(g->a, "lyn_str_from_bool(%s)", x);
        return arena_printf(g->a, "LYN_RETAIN(%s)", x);
    }
    if (!strcmp(n, "bool")) {
        Type *t = a[0]->ty;
        char *x = gen_expr(g, a[0]);
        if (t && t->kind == TY_STR) return arena_printf(g->a, "lyn_str_to_bool(%s)", x);
        return arena_printf(g->a, "((%s) != 0)", x);
    }
    if (!strcmp(n, "old")) {
        if (a[0]->kind == EX_IDENT) return arena_printf(g->a, "__old_%s", a[0]->name);
        return "0";
    }
    estmt(g, "/* unhandled builtin %s */", n);
    return "0";
}

static void gen_ensures(G *g, FnDecl *fn) {
    if (fn->nens == 0) return;
    for (int i = 0; i < fn->nens; i++) {
        Buf txt;
        buf_init(&txt);
        fmt_expr(g->a, &txt, fn->ens[i]);
        char *ce = gen_expr(g, fn->ens[i]);
        Buf esc;
        buf_init(&esc);
        cstr(&esc, txt.data ? txt.data : "ensures");
        estmt(g, "LYN_ENSURE(%s, \"%s\", \"ensures\", %s, \"%s\", %d);", ce,
              fn->name, esc.data, g->p->path ? g->p->path : "?", fn->ens[i]->line);
        buf_free(&esc);
        buf_free(&txt);
    }
}

static void gen_stmt(G *g, Stmt *s) {
    if (!s) return;
    line_directive(g, s->line, g->fn && g->fn->path ? g->fn->path : g->p->path);
    switch (s->kind) {
        case ST_LET: {
            const char *cn = local_name(g, s->name);
            char *ce = s->init ? (s->ty && s->ty->kind == TY_FN
                                      ? gen_fn_owned(g, s->init)
                                      : gen_to_dst(g, s->ty, s->init))
                               : "0";
            if (s->ty && s->ty->kind == TY_FN) {
                estmt(g, "LynFn %s = %s;", cn, ce);
                estmt(g, "(void)%s;", cn);
                gscope_declare(g, cn, s->ty, 1);
                break;
            }
            estmt(g, "%s %s = %s;", ctype(g, s->ty), cn, ce);
            estmt(g, "(void)%s;", cn);
            gscope_declare(g, cn, s->ty, is_ref(s->ty));
            break;
        }
        case ST_ASSIGN: {
            Expr *t = s->target;
            if (t->kind == EX_IDENT) {
                const char *cn = (t->var && t->var->is_global)
                                     ? arena_printf(g->a, "g_%s", t->name)
                                     : local_name(g, t->name);
                Type *ty = t->var ? t->var->ty : t->ty;
                if (ty && ty->kind == TY_FN && !strcmp(s->op, "=")) {
                    char *v = gen_fn_owned(g, s->value);
                    char *tmp = tmpname(g, "fn");
                    estmt(g, "LynFn %s = %s;", tmp, v);
                    estmt(g, "lyn_fn_release(%s);", cn);
                    estmt(g, "%s = %s;", cn, tmp);
                    break;
                }
                char *val;
                if (!strcmp(s->op, "=")) {
                    val = gen_to_dst(g, ty, s->value);
                } else {
                    char *v = gen_expr(g, s->value);
                    if (ty && ty->kind == TY_STR)
                        val = arena_printf(g->a, "lyn_str_concat(%s, %s)", cn, v);
                    else
                        val = arena_printf(g->a, "(%s %c %s)", cn, s->op[0], v);
                }
                if (is_ref(ty)) {
                    /* the RHS may read the old value (acc = acc + x) */
                    char *t = tmpname(g, "asg");
                    estmt(g, "%s %s = %s;", ctype(g, ty), t, val);
                    estmt(g, "lyn_release_((void *)%s);", cn);
                    estmt(g, "%s = %s;", cn, t);
                } else {
                    estmt(g, "%s = %s;", cn, val);
                }
                break;
            }
            if (t->kind == EX_FIELD) {
                char *base = gen_expr(g, t->lhs);
                Type *sty = t->lhs->ty;
                FieldDecl *fd = NULL;
                if (sty && sty->st)
                    for (int i = 0; i < sty->st->nfields; i++)
                        if (!strcmp(sty->st->fields[i].name, t->field))
                            fd = &sty->st->fields[i];
                char *val;
                if (!strcmp(s->op, "=")) {
                    val = gen_to_dst(g, fd ? fd->ty : s->value->ty, s->value);
                } else {
                    char *v = gen_expr(g, s->value);
                    if (fd && fd->ty && fd->ty->kind == TY_STR)
                        val = arena_printf(g->a, "lyn_str_concat(%s->%s, %s)", base,
                                           t->field, v);
                    else
                        val = arena_printf(g->a, "(%s->%s %c %s)", base, t->field,
                                           s->op[0], v);
                }
                if (fd && is_ref(fd->ty)) {
                    char *tmp = tmpname(g, "asg");
                    estmt(g, "%s %s = %s;", ctype(g, fd->ty), tmp, val);
                    estmt(g, "if (%s->%s) lyn_release_((void *)%s->%s);", base,
                          t->field, base, t->field);
                    estmt(g, "%s->%s = %s;", base, t->field, tmp);
                } else {
                    estmt(g, "%s->%s = %s;", base, t->field, val);
                }
                if (sty && sty->st && sty->st->ninvs > 0)
                    estmt(g, "if (!Lyn_%s__inv(%s)) lyn_contract_fail(\"%s\", "
                             "\"invariant\", \"struct invariant\", __FILE__, __LINE__);",
                          sty->st->name, base, sty->st->name);
                break;
            }
            if (t->kind == EX_INDEX) {
                char *base = gen_expr(g, t->lhs);
                char *idx = gen_expr(g, t->rhs);
                Type *bt = t->lhs->ty;
                char *v = gen_owned(g, s->value);
                if (bt && bt->kind == TY_MAP)
                    estmt(g, "lyn_map_set(%s, %s, %s);", base, box_call(g, bt->a, idx),
                          box_call(g, t->ty, v));
                else
                    estmt(g, "lyn_list_set(%s, %s, %s);", base, idx,
                          box_call(g, t->ty, v));
                if (is_ref(t->ty)) estmt(g, "lyn_release_((void *)%s);", v);
                break;
            }
            gen_expr(g, s->value);
            break;
        }
        case ST_EXPR: {
            char *ce = s->expr->ty && s->expr->ty->kind == TY_FN
                           ? gen_fn_owned(g, s->expr)
                           : gen_expr(g, s->expr);
            if (s->expr->ty && s->expr->ty->kind == TY_FN) {
                char *t = tmpname(g, "fn");
                estmt(g, "LynFn %s = %s;", t, ce);
                estmt(g, "lyn_fn_release(%s);", t);
            } else if (s->expr->ty && is_ref(s->expr->ty))
                estmt(g, "lyn_release_((void *)(%s));", ce);
            else if (s->expr->ty && s->expr->ty->kind == TY_VOID)
                estmt(g, "%s;", ce);
            else if (s->expr->ty)
                estmt(g, "(void)(%s);", ce);
            break;
        }
        case ST_IF: {
            char *cond = gen_expr(g, s->cond);
            estmt(g, "if (%s) {", cond);
            g->indent++;
            gen_block(g, s->then_s);
            g->indent--;
            if (s->else_s) {
                estmt(g, "} else {");
                g->indent++;
                if (s->else_s->kind == ST_BLOCK) gen_block(g, s->else_s);
                else gen_stmt(g, s->else_s);
                g->indent--;
            }
            estmt(g, "}");
            break;
        }
        case ST_WHILE: {
            int id = ++g->label;
            estmt(g, "for (;;) {");
            g->indent++;
            char *cond = gen_expr(g, s->cond);
            estmt(g, "if (!(%s)) break;", cond);
            GScope *sc = gscope_push(g);
            sc->is_loop = 1;
            sc->loop_id = id;
            for (int i = 0; i < s->then_s->nstmts; i++)
                gen_stmt(g, s->then_s->stmts[i]);
            gen_cleanup(g, g->scope, sc->parent);
            estmt(g, "__cont%d: LYN_UNUSED;", id);
            gscope_pop(g);
            g->indent--;
            estmt(g, "}");
            estmt(g, "__brk%d: LYN_UNUSED;", id);
            break;
        }
        case ST_FOR: {
            int id = ++g->label;
            estmt(g, "{");
            g->indent++;
            const char *cn = local_name(g, s->var);
            if (s->is_range) {
                char *lo = gen_expr(g, s->lo);
                char *hi = gen_expr(g, s->hi);
                estmt(g, "int64_t %s = %s;", cn, lo);
                estmt(g, "int64_t __hi%d = %s;", id, hi);
                estmt(g, "for (; %s < __hi%d; %s++) {", cn, id, cn);
                g->indent++;
                GScope *sc = gscope_push(g);
                sc->is_loop = 1;
                sc->loop_id = id;
                for (int i = 0; i < s->then_s->nstmts; i++)
                    gen_stmt(g, s->then_s->stmts[i]);
                gen_cleanup(g, g->scope, sc->parent);
                estmt(g, "__cont%d: LYN_UNUSED;", id);
                gscope_pop(g);
                g->indent--;
                estmt(g, "}");
                estmt(g, "__brk%d: LYN_UNUSED;", id);
            } else {
                char *it = tmpname(g, "it");
                char *ce = gen_owned(g, s->iter);
                estmt(g, "LynList *%s = %s;", it, ce);
                pending_add(g, it);
                estmt(g,
                      "for (int64_t _lyn_idx_%d = 0; _lyn_idx_%d < lyn_list_len(%s); _lyn_idx_%d++) {",
                      id, id, it, id);
                g->indent++;
                GScope *sc = gscope_push(g);
                sc->is_loop = 1;
                sc->loop_id = id;
                Type *elem = (s->iter->ty && s->iter->ty->kind == TY_LIST)
                                 ? s->iter->ty->a
                                 : NULL;
                const char *u =
                    unbox(g, elem, arena_printf(g->a, "%s->items[_lyn_idx_%d]", it, id));
                if (is_ref(elem))
                    estmt(g, "%s %s = (%s)LYN_RETAIN(%s);", ctype(g, elem), cn,
                          ctype(g, elem), u);
                else
                    estmt(g, "%s %s = %s;", ctype(g, elem), cn, u);
                gscope_declare(g, cn, elem, is_ref(elem));
                for (int i = 0; i < s->then_s->nstmts; i++)
                    gen_stmt(g, s->then_s->stmts[i]);
                gen_cleanup(g, g->scope, sc->parent);
                estmt(g, "__cont%d: LYN_UNUSED;", id);
                gscope_pop(g);
                g->indent--;
                estmt(g, "}");
                estmt(g, "__brk%d: LYN_UNUSED;", id);
                pending_release(g, it);
            }
            g->indent--;
            estmt(g, "}");
            break;
        }
        case ST_MATCH: {
            Type *st = s->subject->ty;
            char *sub = tmpname(g, "sub");
            char *ce = gen_owned(g, s->subject);
            estmt(g, "%s %s = %s;", ctype(g, st), sub, ce);
            if (is_ref(st)) pending_add(g, sub);
            int first = 1;
            int has_wild = 0;
            for (int i = 0; i < s->narms; i++)
                for (int k = 0; k < s->arms[i].npats; k++)
                    if (s->arms[i].pats[k].kind == 0) has_wild = 1;
            for (int i = 0; i < s->narms; i++) {
                Arm *arm = &s->arms[i];
                Buf test;
                buf_init(&test);
                int all_wild = 1;
                for (int k = 0; k < arm->npats; k++) {
                    Pat *pt = &arm->pats[k];
                    if (pt->kind == 0) continue;
                    all_wild = 0;
                    if (test.len) buf_puts(&test, " || ");
                    switch (pt->kind) {
                        case 1:
                            buf_printf(&test, "(%s == %lldLL)", sub, (long long)pt->i);
                            break;
                        case 2: {
                            Buf q;
                            buf_init(&q);
                            cstr(&q, pt->s);
                            buf_printf(&test, "lyn_str_eq(%s, lyn_str_new(%s))", sub,
                                       q.data);
                            buf_free(&q);
                            break;
                        }
                        case 3:
                            buf_printf(&test, "(%s == %s)", sub, pt->b ? "true" : "false");
                            break;
                        case 4:
                            buf_printf(&test, "(%s >= %lldLL && %s < %lldLL)", sub,
                                       (long long)pt->i, sub, (long long)pt->i2);
                            break;
                        case 5: buf_printf(&test, "lyn_res_is_ok(%s)", sub); break;
                        case 6: buf_printf(&test, "lyn_res_is_err(%s)", sub); break;
                        case 7: buf_printf(&test, "lyn_opt_is_some(%s)", sub); break;
                        case 8: buf_printf(&test, "lyn_opt_is_none(%s)", sub); break;
                        case 9: break;
                    }
                }
                if (all_wild) estmt(g, "%s{", first ? "" : "else ");
                else estmt(g, "%sif (%s) {", first ? "" : "else ", test.data);
                first = 0;
                buf_free(&test);
                g->indent++;
                gscope_push(g);
                for (int k = 0; k < arm->npats; k++) {
                    Pat *pt = &arm->pats[k];
                    if (!pt->bind) continue;
                    Type *bt = NULL;
                    if (pt->kind == 6) bt = ty_make(g, TY_STR);
                    else if (pt->kind == 5 || pt->kind == 7)
                        bt = st && st->a ? st->a : NULL;
                    else if (pt->kind == 9)
                        bt = st;
                    if (!bt) continue;
                    const char *bn = local_name(g, pt->bind);
                    const char *u;
                    if (pt->kind == 6)
                        u = arena_printf(g->a, "(LynStr *)lyn_res_error(%s)", sub);
                    else if (pt->kind == 5 || pt->kind == 7)
                        u = unbox(g, bt, arena_printf(g->a, "%s->v", sub));
                    else
                        u = arena_printf(g->a, "%s", sub);
                    if (is_ref(bt))
                        estmt(g, "%s %s = (%s)LYN_RETAIN(%s);", ctype(g, bt), bn,
                              ctype(g, bt), u);
                    else
                        estmt(g, "%s %s = %s;", ctype(g, bt), bn, u);
                    gscope_declare(g, bn, bt, is_ref(bt));
                }
                for (int k = 0; k < arm->body->nstmts; k++)
                    gen_stmt(g, arm->body->stmts[k]);
                gen_cleanup(g, g->scope, g->scope->parent);
                gscope_pop(g);
                g->indent--;
                estmt(g, "}");
            }
            if (!has_wild) {
                estmt(g, "%s{", first ? "" : "else ");
                g->indent++;
                estmt(g, "lyn_panic(\"match\", \"no match arm matched\", __FILE__, "
                         "__LINE__);");
                g->indent--;
                estmt(g, "}");
            }
            if (is_ref(st)) pending_release(g, sub);
            break;
        }
        case ST_RETURN: {
            Type *rt = g->fn ? g->fn->ret : NULL;
            if (!s->ret) {
                if (g->fn && g->fn->nens > 0) gen_ensures(g, g->fn);
                gen_cleanup(g, g->scope, NULL);
                estmt(g, "return;");
                break;
            }
            char *ce = gen_to_dst(g, rt, s->ret);
            int has_ens = g->fn && g->fn->nens > 0;
            if (rt && rt->kind == TY_FN) {
                char *t = tmpname(g, "retfn");
                estmt(g, "LynFn %s = %s;", t, ce);
                int fresh = s->ret->kind == EX_LAMBDA ||
                            (s->ret->kind == EX_CALL && s->ret->owned);
                if (!fresh) estmt(g, "if (%s.env) lyn_retain_(%s.env);", t, t);
                gen_cleanup(g, g->scope, NULL);
                estmt(g, "return %s;", t);
                break;
            }
            if (!has_ens && rt && rt->kind != TY_VOID && is_ref(rt)) {
                char *t = tmpname(g, "ret");
                estmt(g, "%s %s = %s;", ctype(g, rt), t, ce);
                gen_cleanup(g, g->scope, NULL);
                estmt(g, "return %s;", t);
                break;
            }
            if (has_ens && rt &&
                (rt->kind == TY_RESULT || rt->kind == TY_OPTION)) {
                /* `result` binds the success payload; postconditions only apply
                 * when the call succeeded. */
                estmt(g, "%s __lyn_ret = %s;", ctype(g, rt), ce);
                estmt(g, "if (%s(__lyn_ret)) {",
                      rt->kind == TY_RESULT ? "lyn_res_is_ok" : "lyn_opt_is_some");
                g->indent++;
                Type *inner = rt->a;
                if (inner && is_ref(inner))
                    estmt(g, "%s __lyn_result = (%s)__lyn_ret->v.as.p;",
                          ctype(g, inner), ctype(g, inner));
                else
                    estmt(g, "%s __lyn_result = %s;",
                          ctype(g, inner ? inner : rt),
                          unbox(g, inner, "__lyn_ret->v"));
                int saved = g->in_ensures;
                g->in_ensures = 1;
                gen_ensures(g, g->fn);
                g->in_ensures = saved;
                g->indent--;
                estmt(g, "}");
                gen_cleanup(g, g->scope, NULL);
                estmt(g, "return __lyn_ret;");
            } else if (has_ens) {
                estmt(g, "%s __lyn_result = %s;", ctype(g, rt), ce);
                int saved = g->in_ensures;
                g->in_ensures = 1;
                gen_ensures(g, g->fn);
                g->in_ensures = saved;
                gen_cleanup(g, g->scope, NULL);
                estmt(g, "return __lyn_result;");
            } else {
                if (rt && rt->kind != TY_VOID) {
                    char *t = tmpname(g, "ret");
                    estmt(g, "%s %s = %s;", ctype(g, rt), t, ce);
                    gen_cleanup(g, g->scope, NULL);
                    estmt(g, "return %s;", t);
                } else {
                    gen_cleanup(g, g->scope, NULL);
                    estmt(g, "return;");
                }
            }
            break;
        }
        case ST_BREAK: {
            GScope *loop = current_loop(g);
            if (loop) {
                gen_cleanup(g, g->scope, loop->parent);
                estmt(g, "goto __brk%d;", loop->loop_id);
            }
            break;
        }
        case ST_CONTINUE: {
            GScope *loop = current_loop(g);
            if (loop) {
                gen_cleanup(g, g->scope, loop->parent);
                estmt(g, "goto __cont%d;", loop->loop_id);
            }
            break;
        }
        case ST_BLOCK: gen_block(g, s); break;
    }
}

static void gen_block(G *g, Stmt *s) {
    estmt(g, "{");
    g->indent++;
    gscope_push(g);
    for (int i = 0; i < s->nstmts; i++) gen_stmt(g, s->stmts[i]);
    gen_cleanup(g, g->scope, g->scope->parent);
    gscope_pop(g);
    g->indent--;
    estmt(g, "}");
}

static void gen_struct(G *g, StructDecl *s) {
    Buf *saved = g->cur;
    g->cur = &g->structs;
    g->indent = 0;
    const char *cn = st_cname(s);
    buf_printf(g->cur, "struct Lyn_%s {\n  LynRef ref;\n", cn);
    for (int i = 0; i < s->nfields; i++)
        buf_printf(g->cur, "  %s %s;\n", ctype(g, s->fields[i].ty),
                   s->fields[i].name);
    buf_puts(g->cur, "};\n\n");
    buf_printf(g->cur, "static LYN_UNUSED void Lyn_%s__drop(void *self) {\n", cn);
    buf_printf(g->cur, "  Lyn_%s *s = (Lyn_%s *)self;\n", cn, cn);
    for (int i = 0; i < s->nfields; i++)
        if (is_ref(s->fields[i].ty))
            buf_printf(g->cur, "  if (s->%s) lyn_release_((void *)s->%s);\n",
                       s->fields[i].name, s->fields[i].name);
    buf_puts(g->cur, "}\n\n");
    buf_printf(g->cur, "static LYN_UNUSED Lyn_%s *Lyn_%s__new(void) {\n", cn, cn);
    buf_printf(g->cur,
               "  Lyn_%s *o = (Lyn_%s *)lyn_obj_new(sizeof(Lyn_%s), "
               "Lyn_%s__drop);\n",
               cn, cn, cn, cn);
    for (int i = 0; i < s->nfields; i++) {
        FieldDecl *f = &s->fields[i];
        if (!f->def) continue;
        char *ce = gen_owned(g, f->def);
        buf_printf(g->cur, "  o->%s = %s;\n", f->name, ce);
    }
    buf_puts(g->cur, "  return o;\n}\n\n");
    buf_printf(g->cur, "static LYN_UNUSED bool Lyn_%s__inv(Lyn_%s *self) {\n", cn, cn);
    if (s->ninvs == 0) {
        buf_puts(g->cur, "  (void)self;\n  return true;\n}\n\n");
    } else {
        buf_puts(g->cur, "  return ");
        g->in_struct_inv = 1;
        for (int i = 0; i < s->ninvs; i++) {
            char *ce = gen_expr(g, s->invs[i]);
            if (i) buf_puts(g->cur, "\n      && ");
            buf_printf(g->cur, "(%s)", ce);
        }
        g->in_struct_inv = 0;
        buf_puts(g->cur, ";\n}\n\n");
    }
    buf_printf(g->cur, "static LYN_UNUSED LynJson *Lyn_%s__to_json(Lyn_%s *self) {\n", cn,
               cn);
    buf_puts(g->cur, "  LynJson *o = lyn_json_obj();\n");
    for (int i = 0; i < s->nfields; i++) {
        char *ce = to_json_expr(g, s->fields[i].ty,
                                arena_printf(g->a, "self->%s", s->fields[i].name));
        buf_printf(g->cur, "  lyn_json_put(o, \"%s\", %s);\n", s->fields[i].name, ce);
    }
    buf_puts(g->cur, "  return o;\n}\n\n");
    g->cur = saved;
}

static int expr_has_old_rec(Expr *e) {
    if (!e) return 0;
    if (e->kind == EX_CALL && e->name && !strcmp(e->name, "old")) return 1;
    if (expr_has_old_rec(e->lhs) || expr_has_old_rec(e->rhs)) return 1;
    for (int i = 0; i < e->nargs; i++)
        if (expr_has_old_rec(e->args[i])) return 1;
    for (int i = 0; i < e->nparts; i++)
        if (e->parts[i].e && expr_has_old_rec(e->parts[i].e)) return 1;
    return 0;
}

static int fn_has_old(FnDecl *f) {
    for (int i = 0; i < f->nens; i++)
        if (expr_has_old_rec(f->ens[i])) return 1;
    return 0;
}

static void gen_extern_fn(G *g, FnDecl *f) {
    Buf *saved = g->cur;
    Buf body;
    buf_init(&body);
    g->fn = f;
    g->tmp = 0;
    g->cur = &body;
    g->indent = 1;
    g->scope = NULL;
    gscope_push(g);
    line_directive(g, f->line, f->path ? f->path : g->p->path);
    for (int i = 0; i < f->nparams; i++)
        estmt(g, "(void)%s;", local_name(g, f->params[i].name));
    for (int i = 0; i < f->nreqs; i++) {
        Buf txt, esc;
        buf_init(&txt);
        buf_init(&esc);
        fmt_expr(g->a, &txt, f->reqs[i]);
        cstr(&esc, txt.data ? txt.data : "requires");
        char *ce = gen_expr(g, f->reqs[i]);
        estmt(g, "LYN_REQUIRE(%s, \"%s\", \"requires\", %s, \"%s\", %d);", ce,
              f->name, esc.data, g->p->path ? g->p->path : "?", f->reqs[i]->line);
        buf_free(&esc);
        buf_free(&txt);
    }
    Buf call;
    buf_init(&call);
    buf_printf(&call, "lyn_ffi_%s(", fn_cname(f));
    for (int i = 0; i < f->nparams; i++) {
        if (i) buf_puts(&call, ", ");
        buf_puts(&call, local_name(g, f->params[i].name));
    }
    buf_puts(&call, ")");
    if (f->ret && f->ret->kind != TY_VOID) {
        estmt(g, "%s __lyn_result = %s;", ctype(g, f->ret), call.data);
        int saved_ens = g->in_ensures;
        g->in_ensures = 1;
        gen_ensures(g, f);
        g->in_ensures = saved_ens;
        gen_cleanup(g, g->scope, NULL);
        estmt(g, "return __lyn_result;");
    } else {
        estmt(g, "%s;", call.data);
        gen_cleanup(g, g->scope, NULL);
        estmt(g, "return;");
    }
    buf_free(&call);
    gscope_pop(g);
    g->indent = 0;
    g->cur = saved;

    buf_printf(&g->bodies, "static LYN_UNUSED %s lyn_fn_%s(", ctype(g, f->ret),
               fn_cname(f));
    if (f->nparams == 0) buf_puts(&g->bodies, "void");
    for (int i = 0; i < f->nparams; i++) {
        if (i) buf_puts(&g->bodies, ", ");
        buf_printf(&g->bodies, "%s %s", ctype(g, f->params[i].ty),
                   local_name(g, f->params[i].name));
    }
    buf_puts(&g->bodies, ") {\n");
    buf_puts(&g->bodies, body.data ? body.data : "");
    buf_puts(&g->bodies, "}\n\n");
    buf_free(&body);
    g->fn = NULL;
}

static void gen_fn(G *g, FnDecl *f) {
    Buf *saved = g->cur;
    g->fn = f;
    g->tmp = 0;
    Buf body;
    buf_init(&body);
    g->cur = &body;
    g->indent = 1;
    g->scope = NULL;
    gscope_push(g);
    line_directive(g, f->line, f->path ? f->path : g->p->path);
    for (int i = 0; i < f->nparams; i++)
        estmt(g, "(void)%s;", local_name(g, f->params[i].name));

    if (fn_has_old(f)) {
        for (int i = 0; i < f->nparams; i++) {
            Type *pt = f->params[i].ty;
            const char *cn = local_name(g, f->params[i].name);
            const char *snap = arena_printf(g->a, "__old_%s", f->params[i].name);
            if (is_ref(pt)) {
                estmt(g, "%s %s = LYN_RETAIN(%s);", ctype(g, pt), snap, cn);
                gscope_declare(g, snap, pt, 1);
            } else {
                estmt(g, "%s %s = %s;", ctype(g, pt), snap, cn);
            }
            estmt(g, "(void)%s;", snap);
        }
        for (int gi = 0; gi < g->p->nglobals; gi++) {
            const char *gname = g->p->globals[gi]->name;
            char needle[160];
            snprintf(needle, sizeof needle, "old(%s)", gname);
            int used = 0;
            for (int i = 0; i < f->nens && !used; i++) {
                Buf t;
                buf_init(&t);
                fmt_expr(g->a, &t, f->ens[i]);
                if (t.data && strstr(t.data, needle)) used = 1;
                buf_free(&t);
            }
            if (!used) continue;
            Type *gt = g->p->globals[gi]->ty;
            const char *snap = arena_printf(g->a, "__old_%s", gname);
            if (is_ref(gt)) {
                estmt(g, "%s %s = LYN_RETAIN(g_%s);", ctype(g, gt), snap, gname);
                gscope_declare(g, snap, gt, 1);
            } else {
                estmt(g, "%s %s = g_%s;", ctype(g, gt), snap, gname);
            }
        }
    }
    for (int i = 0; i < f->nreqs; i++) {
        Buf txt;
        buf_init(&txt);
        fmt_expr(g->a, &txt, f->reqs[i]);
        char *ce = gen_expr(g, f->reqs[i]);
        Buf esc;
        buf_init(&esc);
        cstr(&esc, txt.data ? txt.data : "requires");
        estmt(g, "LYN_REQUIRE(%s, \"%s\", \"requires\", %s, \"%s\", %d);", ce,
              f->name, esc.data, g->p->path ? g->p->path : "?", f->reqs[i]->line);
        buf_free(&esc);
        buf_free(&txt);
    }
    for (int i = 0; i < f->body->nstmts; i++) gen_stmt(g, f->body->stmts[i]);
    gen_cleanup(g, g->scope, NULL);
    if (f->ret && f->ret->kind != TY_VOID)
        estmt(g, "lyn_panic(\"return\", \"control reached the end of `%s`\", "
                 "__FILE__, __LINE__);",
              f->name);
    else
        estmt(g, "return;");
    gscope_pop(g);
    g->indent = 0;
    g->cur = saved;

    buf_printf(&g->bodies, "static LYN_UNUSED %s lyn_fn_%s(", ctype(g, f->ret),
               fn_cname(f));
    if (f->nparams == 0) buf_puts(&g->bodies, "void");
    for (int i = 0; i < f->nparams; i++) {
        if (i) buf_puts(&g->bodies, ", ");
        buf_printf(&g->bodies, "%s %s", ctype(g, f->params[i].ty),
                   local_name(g, f->params[i].name));
    }
    buf_puts(&g->bodies, ") {\n");
    buf_puts(&g->bodies, body.data);
    buf_puts(&g->bodies, "}\n\n");
    buf_free(&body);
    g->fn = NULL;
}

static FnDecl *impl_method_named(ImplDecl *im, const char *name) {
    for (int i = 0; i < im->nmethods; i++)
        if (!strcmp(im->methods[i]->name, name)) return im->methods[i];
    return NULL;
}

static void gen_traits(G *g) {
    Buf *out = &g->structs;
    for (int i = 0; i < g->p->ntraits; i++) {
        TraitDecl *tr = g->p->traits[i];
        buf_printf(out, "typedef struct Lyn_VT_%s Lyn_VT_%s;\n", tr->name, tr->name);
        buf_printf(out, "struct Lyn_VT_%s {\n", tr->name);
        for (int k = 0; k < tr->nmethods; k++) {
            FnDecl *m = tr->methods[k];
            buf_printf(out, "  %s (*m%d)(void *", ctype(g, m->ret), k);
            for (int j = 0; j < m->nparams; j++) {
                if (m->params[j].is_self) continue;
                buf_printf(out, ", %s", ctype(g, m->params[j].ty));
            }
            buf_puts(out, ");\n");
        }
        buf_puts(out, "};\n");
        buf_printf(out, "struct Lyn_Dyn_%s {\n  LynRef ref;\n  void *self;\n  const Lyn_VT_%s *vt;\n};\n",
                   tr->name, tr->name);
        buf_printf(out,
                   "static void Lyn_Dyn_%s__drop(void *p) {\n"
                   "  Lyn_Dyn_%s *d = (Lyn_Dyn_%s *)p;\n"
                   "  if (d->self) lyn_release_(d->self);\n}\n",
                   tr->name, tr->name, tr->name);
        buf_printf(out,
                   "static Lyn_Dyn_%s *Lyn_Dyn_%s__wrap(void *self, const Lyn_VT_%s *vt) {\n"
                   "  Lyn_Dyn_%s *d = (Lyn_Dyn_%s *)lyn_obj_new(sizeof(Lyn_Dyn_%s), Lyn_Dyn_%s__drop);\n"
                   "  d->self = self;\n  d->vt = vt;\n  return d;\n}\n",
                   tr->name, tr->name, tr->name, tr->name, tr->name, tr->name,
                   tr->name);
        for (int k = 0; k < g->p->nimpls; k++) {
            ImplDecl *im = g->p->impls[k];
            if (im->tr != tr) continue;
            for (int j = 0; j < im->nmethods; j++) {
                FnDecl *m = im->methods[j];
                char *wn = arena_printf(g->a, "Lyn_%s__%s__%s", tr->name,
                                        im->type_name, m->name);
                m->wrapper = wn;
                buf_printf(out, "static %s %s(void *self", ctype(g, m->ret), wn);
                for (int x = 0; x < m->nparams; x++) {
                    if (m->params[x].is_self) continue;
                    buf_printf(out, ", %s %s", ctype(g, m->params[x].ty),
                               local_name(g, m->params[x].name));
                }
                buf_printf(out, ") {\n  return lyn_fn_%s((Lyn_%s *)self",
                           fn_cname(m), st_cname(im->st));
                for (int x = 0; x < m->nparams; x++) {
                    if (m->params[x].is_self) continue;
                    buf_printf(out, ", %s", local_name(g, m->params[x].name));
                }
                buf_puts(out, ");\n}\n");
            }
            buf_printf(out, "static const Lyn_VT_%s Lyn_VT_%s__%s = {\n", tr->name,
                       tr->name, im->type_name);
            for (int j = 0; j < tr->nmethods; j++) {
                FnDecl *tm = tr->methods[j];
                FnDecl *m = impl_method_named(im, tm->name);
                buf_printf(out, "  %s,\n", m && m->wrapper ? m->wrapper : "NULL");
            }
            buf_puts(out, "};\n");
        }
    }
    buf_putc(out, '\n');
}

static void gen_test_fn(G *g, TestDecl *t, int idx) {
    Buf body;
    buf_init(&body);
    Buf *saved = g->cur;
    GScope *saved_scope = g->scope;
    int saved_indent = g->indent;
    g->cur = &body;
    g->scope = NULL;
    g->indent = 1;
    gscope_push(g);
    g->fn = NULL;
    if (t->body)
        for (int i = 0; i < t->body->nstmts; i++) gen_stmt(g, t->body->stmts[i]);
    gen_cleanup(g, g->scope, NULL);
    gscope_pop(g);
    g->cur = saved;
    g->scope = saved_scope;
    g->indent = saved_indent;
    buf_printf(&g->bodies, "static void lyn_test_%d(void) {\n", idx);
    buf_puts(&g->bodies, body.data ? body.data : "");
    buf_puts(&g->bodies, "}\n\n");
    buf_free(&body);
}

static void fuzz_bounds(Expr *e, const char *param, int64_t *lo, int64_t *hi) {
    if (!e) return;
    if (e->kind == EX_BINARY && e->lhs && e->rhs && e->lhs->kind == EX_IDENT &&
        e->lhs->name && strcmp(e->lhs->name, param) == 0 &&
        e->rhs->kind == EX_INT && e->op) {
        int64_t v = e->rhs->ival;
        if (!strcmp(e->op, ">=")) { if (v > *lo) *lo = v; }
        else if (!strcmp(e->op, ">")) { if (v + 1 > *lo) *lo = v + 1; }
        else if (!strcmp(e->op, "<=")) { if (v < *hi) *hi = v; }
        else if (!strcmp(e->op, "<")) { if (v - 1 < *hi) *hi = v - 1; }
        else if (!strcmp(e->op, "==")) { *lo = v; *hi = v; }
    }
    if (e->kind == EX_BINARY && e->op &&
        (!strcmp(e->op, "&&") || !strcmp(e->op, "||"))) {
        fuzz_bounds(e->lhs, param, lo, hi);
        fuzz_bounds(e->rhs, param, lo, hi);
    }
}

static int fuzz_param_index(FnDecl *f, const char *name) {
    for (int i = 0; i < f->nparams; i++)
        if (f->params[i].name && !strcmp(f->params[i].name, name)) return i;
    return -1;
}

static void fuzz_relation(Expr *e, const char *param, FnDecl *f,
                          int *lo_idx, int *hi_idx, int *lo_adj, int *hi_adj) {
    if (!e || e->kind != EX_BINARY || !e->op || !e->lhs || !e->rhs) return;
    if (!strcmp(e->op, "&&") || !strcmp(e->op, "||")) {
        fuzz_relation(e->lhs, param, f, lo_idx, hi_idx, lo_adj, hi_adj);
        fuzz_relation(e->rhs, param, f, lo_idx, hi_idx, lo_adj, hi_adj);
        return;
    }
    if (e->lhs->kind != EX_IDENT || !e->lhs->name ||
        e->rhs->kind != EX_IDENT || !e->rhs->name)
        return;
    int lhs_is = !strcmp(e->lhs->name, param);
    int rhs_is = !strcmp(e->rhs->name, param);
    if (lhs_is == rhs_is) return;
    int other = lhs_is ? fuzz_param_index(f, e->rhs->name)
                       : fuzz_param_index(f, e->lhs->name);
    if (other < 0) return;
    const char *op = e->op;
    if (!lhs_is) {
        if (!strcmp(op, ">=")) op = "<=";
        else if (!strcmp(op, ">")) op = "<";
        else if (!strcmp(op, "<=")) op = ">=";
        else if (!strcmp(op, "<")) op = ">";
    }
    if (!strcmp(op, ">=")) { *lo_idx = other; *lo_adj = 0; }
    else if (!strcmp(op, ">")) { *lo_idx = other; *lo_adj = 1; }
    else if (!strcmp(op, "<=")) { *hi_idx = other; *hi_adj = 0; }
    else if (!strcmp(op, "<")) { *hi_idx = other; *hi_adj = -1; }
}

static int fuzz_param_ok(Type *t) {
    return t && (t->kind == TY_INT || t->kind == TY_FLOAT || t->kind == TY_BOOL ||
                 t->kind == TY_STR);
}

static void gen_fuzz_all(G *g, int iterations) {
    if (iterations <= 0) return;
    buf_puts(&g->bodies, "static int64_t lyn_fuzz_between(int64_t lo, int64_t hi) {\n"
                         "  if (hi < lo) { int64_t t = lo; lo = hi; hi = t; }\n"
                         "  if (hi - lo > 2000000) hi = lo + 2000000;\n"
                         "  return lo + (int64_t)(rand() % (int)(hi - lo + 1));\n}\n");
    buf_puts(&g->bodies, "static int lyn_fuzz_all(int iterations) {\n");
    buf_puts(&g->bodies, "  srand((unsigned)lyn_time_unix_ms());\n");
    buf_puts(&g->bodies, "  int failures = 0;\n");
    for (int i = 0; i < g->p->nfns; i++) {
        FnDecl *f = g->p->fns[i];
        if (f->is_extern || !strcmp(f->name, "main")) continue;
        int ok = 1;
        for (int k = 0; k < f->nparams; k++)
            if (!fuzz_param_ok(f->params[k].ty)) ok = 0;
        if (!ok) continue;
        buf_printf(&g->bodies, "  {\n    int __failed = 0;\n"
                               "    for (int __i = 0; __i < iterations; __i++) {\n");
        for (int k = 0; k < f->nparams; k++) {
            Type *pt = f->params[k].ty;
            int64_t lo = -1000, hi = 1000;
            int lo_idx = -1, hi_idx = -1, lo_adj = 0, hi_adj = 0;
            for (int r = 0; r < f->nreqs; r++) {
                fuzz_bounds(f->reqs[r], f->params[k].name, &lo, &hi);
                fuzz_relation(f->reqs[r], f->params[k].name, f, &lo_idx, &hi_idx,
                              &lo_adj, &hi_adj);
                if (lo_idx >= k) lo_idx = -1;
                if (hi_idx >= k) hi_idx = -1;
            }
            if (lo > hi) { lo = -1000; hi = 1000; }
            if (hi - lo > 2000000) hi = lo + 2000000;
            char lo_expr[64], hi_expr[64];
            if (lo_idx >= 0)
                snprintf(lo_expr, sizeof lo_expr, "__a%d + %d", lo_idx, lo_adj);
            else
                snprintf(lo_expr, sizeof lo_expr, "%lldLL", (long long)lo);
            if (hi_idx >= 0)
                snprintf(hi_expr, sizeof hi_expr, "__a%d + %d", hi_idx, hi_adj);
            else
                snprintf(hi_expr, sizeof hi_expr, "%lldLL", (long long)hi);
            if (pt->kind == TY_STR) {
                buf_printf(&g->bodies, "      LynStr *__a%d = lyn_str_new(\"fuzz\");\n", k);
            } else if (pt->kind == TY_BOOL) {
                buf_printf(&g->bodies, "      bool __a%d = (rand() & 1) != 0;\n", k);
            } else if (pt->kind == TY_FLOAT) {
                buf_printf(&g->bodies, "      double __a%d = (double)lyn_fuzz_between((int64_t)(%s), (int64_t)(%s)) / 10.0;\n",
                           k, lo_expr, hi_expr);
            } else {
                buf_printf(&g->bodies, "      int64_t __a%d = lyn_fuzz_between((int64_t)(%s), (int64_t)(%s));\n",
                           k, lo_expr, hi_expr);
            }
        }
        buf_printf(&g->bodies, "      if (setjmp(lyn_test_env) == 0) {\n        ");
        if (f->ret && f->ret->kind != TY_VOID && is_ref(f->ret))
            buf_printf(&g->bodies, "%s __r = ", ctype(g, f->ret));
        else if (f->ret && f->ret->kind != TY_VOID)
            buf_printf(&g->bodies, "%s __r = ", ctype(g, f->ret));
        buf_printf(&g->bodies, "lyn_fn_%s(", fn_cname(f));
        for (int k = 0; k < f->nparams; k++) {
            if (k) buf_puts(&g->bodies, ", ");
            buf_printf(&g->bodies, "__a%d", k);
        }
        buf_puts(&g->bodies, ");\n");
        if (f->ret && f->ret->kind != TY_VOID && is_ref(f->ret))
            buf_puts(&g->bodies, "        lyn_release_((void *)__r);\n");
        buf_puts(&g->bodies, "      } else { __failed = 1; break; }\n");
        for (int k = 0; k < f->nparams; k++)
            if (f->params[k].ty->kind == TY_STR)
                buf_printf(&g->bodies, "      lyn_release_((void *)__a%d);\n", k);
        buf_puts(&g->bodies, "    }\n");
        buf_printf(&g->bodies, "    if (__failed) { printf(\"FAIL fuzz %s\\n\"); failures++; }\n"
                               "    else printf(\"ok   fuzz %s (%%d iterations)\\n\", iterations);\n"
                               "  }\n", f->name, f->name);
    }
    buf_puts(&g->bodies, "  return failures;\n}\n\n");
}

static char *gen_program_mode(Arena *a, Program *p, Diags *d, int test_mode,
                              int fuzz_iterations) {
    G g;
    memset(&g, 0, sizeof g);
    g.a = a;
    g.d = d;
    g.p = p;
    buf_init(&g.protos);
    buf_init(&g.structs);
    buf_init(&g.convs);
    buf_init(&g.lambdas);
    buf_init(&g.bodies);

    for (int i = 0; i < p->nfns; i++) {
        FnDecl *f = p->fns[i];
        if (f->is_extern) {
            buf_printf(&g.protos, "extern %s lyn_ffi_%s(", ctype(&g, f->ret),
                       fn_cname(f));
            if (f->nparams == 0) buf_puts(&g.protos, "void");
            for (int k = 0; k < f->nparams; k++) {
                if (k) buf_puts(&g.protos, ", ");
                buf_printf(&g.protos, "%s", ctype(&g, f->params[k].ty));
            }
            buf_printf(&g.protos, ") __asm__(\"%s\");\n", fn_cname(f));
        }
        buf_printf(&g.protos, "static LYN_UNUSED %s lyn_fn_%s(", ctype(&g, f->ret),
                   fn_cname(f));
        if (f->nparams == 0) buf_puts(&g.protos, "void");
        for (int k = 0; k < f->nparams; k++) {
            if (k) buf_puts(&g.protos, ", ");
            buf_printf(&g.protos, "%s %s", ctype(&g, f->params[k].ty),
                       local_name(&g, f->params[k].name));
        }
        buf_puts(&g.protos, ");\n");
    }
    buf_puts(&g.protos, "\n");
    for (int i = 0; i < p->nstructs; i++) {
        const char *sc = st_cname(p->structs[i]);
        buf_printf(&g.protos, "static LYN_UNUSED Lyn_%s *Lyn_%s__new(void);\n", sc,
                   sc);
        buf_printf(&g.protos, "static LYN_UNUSED bool Lyn_%s__inv(Lyn_%s *self);\n",
                   sc, sc);
        buf_printf(&g.protos, "static LYN_UNUSED LynJson *Lyn_%s__to_json(Lyn_%s *self);\n",
                   sc, sc);
    }
    buf_puts(&g.protos, "\n");

    for (int i = 0; i < p->nstructs; i++) gen_struct(&g, p->structs[i]);
    gen_traits(&g);
    for (int i = 0; i < p->nfns; i++) {
        if (p->fns[i]->is_extern) gen_extern_fn(&g, p->fns[i]);
        else gen_fn(&g, p->fns[i]);
    }
    if (test_mode) {
        buf_puts(&g.bodies,
                 "static jmp_buf lyn_test_env;\n"
                 "static int lyn_test_failed;\n"
                 "static char lyn_test_msg_buf[512];\n"
                 "static const char *lyn_test_msg;\n"
                 "static const char *lyn_test_file;\n"
                 "static int lyn_test_line;\n"
                 "static void lyn_test_hook(const char *kind, const char *msg, "
                 "const char *file, int line) {\n"
                 "  (void)kind; lyn_test_failed = 1;\n"
                 "  snprintf(lyn_test_msg_buf, sizeof lyn_test_msg_buf, \"%s\", "
                 "msg ? msg : \"\");\n"
                 "  lyn_test_msg = lyn_test_msg_buf; "
                 "lyn_test_file = file; lyn_test_line = line;\n"
                 "  longjmp(lyn_test_env, 1);\n}\n\n");
        for (int i = 0; i < p->ntests; i++) gen_test_fn(&g, p->tests[i], i);
        gen_fuzz_all(&g, fuzz_iterations);
    }

    Buf out;
    buf_init(&out);
    buf_puts(&out, "/* generated by lyn " LYN_VERSION " — do not edit */\n");
    for (int i = 0; i < p->ncimports; i++) {
        const char *h = p->cimports[i];
        if (!h) continue;
        if (h[0] == '<') buf_printf(&out, "#include %s\n", h);
        else buf_printf(&out, "#include <%s>\n", h);
    }
    buf_puts(&out, "#include \"lyn_runtime.h\"\n");
    if (test_mode) buf_puts(&out, "#include <setjmp.h>\n");
    buf_puts(&out, "\n");
    buf_puts(&out, "#if defined(__GNUC__) || defined(__clang__)\n"
                   "#define LYN_UNUSED __attribute__((unused))\n"
                   "#else\n#define LYN_UNUSED\n#endif\n\n");
    for (int i = 0; i < p->nstructs; i++) {
        const char *sc = st_cname(p->structs[i]);
        buf_printf(&out, "typedef struct Lyn_%s Lyn_%s;\n", sc, sc);
    }
    for (int i = 0; i < p->ntraits; i++) {
        const char *tn = p->traits[i]->name;
        buf_printf(&out, "typedef struct Lyn_Dyn_%s Lyn_Dyn_%s;\n", tn, tn);
        buf_printf(&out, "typedef struct Lyn_VT_%s Lyn_VT_%s;\n", tn, tn);
    }
    buf_puts(&out, "\n");
    for (int i = 0; i < p->nconsts; i++) {
        ConstDecl *k = p->consts[i];
        if (k->ty->kind == TY_STR) {
            buf_printf(&out, "static LYN_UNUSED LynStr *lyn_const_%s(void);\n",
                       const_cname(k));
        } else if (k->ty->kind == TY_FLOAT) {
            buf_printf(&out, "static const double lyn_const_%s = %s;\n",
                       const_cname(k),
                       (k->init && k->init->kind == EX_FLOAT)
                           ? arena_printf(a, "%.17g", k->init->fval)
                           : "0.0");
        } else if (k->ty->kind == TY_BOOL) {
            buf_printf(&out, "static const bool lyn_const_%s = %s;\n",
                       const_cname(k),
                       (k->init && k->init->kind == EX_BOOL && k->init->bval) ? "true"
                                                                            : "false");
        } else {
            buf_printf(&out, "static const int64_t lyn_const_%s = %lldLL;\n",
                       const_cname(k),
                       (long long)k->ival);
        }
    }
    buf_puts(&out, "\n");
    for (int i = 0; i < p->nconsts; i++) {
        ConstDecl *k = p->consts[i];
        if (k->ty->kind != TY_STR) continue;
        const char *lit = "";
        if (k->init && k->init->kind == EX_STR && k->init->nparts > 0 &&
            k->init->parts[0].lit)
            lit = k->init->parts[0].lit;
        char *expr = gen_str_parts_expr(&g, lit);
        buf_printf(&out, "static LYN_UNUSED LynStr *lyn_const_%s(void) {\n  return %s;\n}\n\n",
                   const_cname(k), expr);
    }
    for (int i = 0; i < g.nconv; i++)
        buf_printf(&out, "static LYN_UNUSED LynJson *%s(LynValue v);\n", g.conv_names[i]);
    buf_puts(&out, "\n");
    buf_puts(&out, g.protos.data ? g.protos.data : "");
    buf_puts(&out, g.structs.data ? g.structs.data : "");
    buf_puts(&out, g.convs.data ? g.convs.data : "");
    buf_puts(&out, g.lambdas.data ? g.lambdas.data : "");
    if (p->nglobals > 0) {
        Buf ginit;
        buf_init(&ginit);
        g.cur = &ginit;
        g.indent = 1;
        g.scope = gscope_push(&g);
        buf_puts(&out, "/* module globals */\n");
        for (int i = 0; i < p->nglobals; i++) {
            Stmt *gs = p->globals[i];
            buf_printf(&out, "static %s g_%s;\n", ctype(&g, gs->ty), gs->name);
        }
        for (int i = 0; i < p->nglobals; i++) {
            Stmt *gs = p->globals[i];
            if (!gs->init) continue;
            char *v = gen_expr(&g, gs->init);
            estmt(&g, "g_%s = %s;", gs->name, v);
        }
        g.cur = NULL;
        g.scope = NULL;
        buf_puts(&out, "static LYN_UNUSED void lyn_globals_init(void) {\n");
        buf_puts(&out, ginit.data ? ginit.data : "");
        buf_puts(&out, "}\n\n");
        buf_free(&ginit);
    }
    buf_puts(&out, g.bodies.data ? g.bodies.data : "");

    FnDecl *main_fn = NULL;
    for (int i = 0; i < p->nfns; i++)
        if (strcmp(p->fns[i]->name, "main") == 0) main_fn = p->fns[i];
    if (test_mode) {
        buf_puts(&out, "int main(int argc, char **argv) {\n"
                       "  lyn_rt_init(argc, argv);\n"
                       "  lyn_test_set_failure_hook(lyn_test_hook);\n");
        if (p->nglobals > 0) buf_puts(&out, "  lyn_globals_init();\n");
        buf_puts(&out, "  int failures = 0;\n");
        for (int i = 0; i < p->ntests; i++) {
            Buf nm, path;
            buf_init(&nm);
            buf_init(&path);
            cstr(&nm, p->tests[i]->name ? p->tests[i]->name : "test");
            cstr(&path, p->tests[i]->path ? p->tests[i]->path : "?");
            buf_printf(&out,
                       "  lyn_test_failed = 0;\n"
                       "  if (setjmp(lyn_test_env) == 0) {\n"
                       "    lyn_test_%d();\n"
                       "    printf(\"ok   %%s\\n\", %s);\n"
                       "  } else {\n"
                       "    printf(\"FAIL %%s: %%s (%%s:%%d)\\n\", %s, lyn_test_msg, "
                       "%s, %d);\n"
                       "    failures++;\n"
                       "  }\n",
                       i, nm.data, nm.data, path.data, p->tests[i]->line);
            buf_free(&nm);
            buf_free(&path);
        }
        if (fuzz_iterations > 0)
            buf_printf(&out, "  failures += lyn_fuzz_all(%d);\n", fuzz_iterations);
        buf_puts(&out, "  lyn_rt_shutdown();\n  return failures ? 1 : 0;\n}\n");
    } else if (main_fn) {
        buf_puts(&out, "int main(int argc, char **argv) {\n");
        buf_puts(&out, "  lyn_rt_init(argc, argv);\n");
        if (p->nglobals > 0) buf_puts(&out, "  lyn_globals_init();\n");
        if (main_fn->ret && main_fn->ret->kind == TY_INT) {
            buf_puts(&out, "  int64_t __rc = lyn_fn_main();\n");
            buf_puts(&out, "  lyn_rt_shutdown();\n");
            buf_puts(&out, "  return (int)__rc;\n");
        } else {
            buf_puts(&out, "  lyn_fn_main();\n");
            buf_puts(&out, "  lyn_rt_shutdown();\n");
            buf_puts(&out, "  return 0;\n");
        }
        buf_puts(&out, "}\n");
    }
    buf_free(&g.protos);
    buf_free(&g.structs);
    buf_free(&g.convs);
    buf_free(&g.lambdas);
    buf_free(&g.bodies);
    return arena_strdup(a, out.data ? out.data : "");
}

char *gen_program(Arena *a, Program *p, Diags *d) {
    return gen_program_mode(a, p, d, 0, 0);
}

char *gen_program_test(Arena *a, Program *p, Diags *d, int fuzz_iterations) {
    return gen_program_mode(a, p, d, 1, fuzz_iterations);
}
