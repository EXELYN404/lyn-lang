/* parse.c — Lyn parser: tokens -> AST, including contract clauses. */
#include "lyn.h"

#include <ctype.h>

typedef struct {
    Arena *a;
    Diags *d;
    Program *p;
    Lexer lx;
    Token cur;
    int allow_struct_lit;
    int errors;
    int depth;
    int type_depth;
    int block_depth;
    const char *generic_name;
    const char *generic_bound;
} P;

static void next(P *p);
static Expr *parse_expr(P *p);
static Stmt *parse_stmt(P *p);
static Stmt *parse_block(P *p);
static Type *parse_type(P *p);

static void *grow_arena(P *p, void *old, size_t elem, int used, int *cap) {
    int next_cap = *cap ? *cap * 2 : 8;
    void *out = arena_alloc(p->a, elem * (size_t)next_cap);
    if (old && used) memcpy(out, old, elem * (size_t)used);
    *cap = next_cap;
    return out;
}

/* --------------------------------------------------------------- utils --- */
static void err(P *p, const char *code, const char *kind, const char *msg,
                const char *hint) {
    diag_add(p->d, code, kind, 1, p->cur.line, p->cur.col, p->cur.line,
             p->cur.col + 1, arena_strdup(p->a, msg), hint ? arena_strdup(p->a, hint) : NULL,
             NULL, NULL);
    p->errors++;
}

static int accept(P *p, TokKind k) {
    if (p->cur.k == k) {
        next(p);
        return 1;
    }
    return 0;
}

static int expect(P *p, TokKind k, const char *what) {
    if (p->cur.k == k) {
        next(p);
        return 1;
    }
    char msg[256];
    snprintf(msg, sizeof msg, "expected %s but found %s", what,
             tok_kind_name(p->cur.k));
    err(p, "E1101", "syntax_error", msg, NULL);
    return 0;
}

static Expr *new_expr(P *p, enum ExprKind k, int line, int col) {
    Expr *e = (Expr *)arena_alloc(p->a, sizeof(Expr));
    e->kind = k;
    e->line = line;
    e->col = col;
    return e;
}

static Stmt *new_stmt(P *p, enum StmtKind k, int line, int col) {
    Stmt *s = (Stmt *)arena_alloc(p->a, sizeof(Stmt));
    s->kind = k;
    s->line = line;
    s->col = col;
    return s;
}

static Type *mk_type(P *p, TypeKind k, const char *name, Type *a, Type *b) {
    Type *t = (Type *)arena_alloc(p->a, sizeof(Type));
    t->kind = k;
    t->name = name;
    t->a = a;
    t->b = b;
    return t;
}

/* --------------------------------------------------------------- lexer --- */
static void next(P *p) { p->cur = lex_next(&p->lx); }

/* ------------------------------------------------------- string parts ---- */
static const char *unescape(P *p, const char *s, size_t n) {
    char *out = (char *)arena_alloc(p->a, n + 1);
    size_t o = 0;
    for (size_t i = 0; i < n; i++) {
        if (s[i] != '\\' || i + 1 >= n) {
            out[o++] = s[i];
            continue;
        }
        char c = s[++i];
        switch (c) {
            case 'n': out[o++] = '\n'; break;
            case 't': out[o++] = '\t'; break;
            case 'r': out[o++] = '\r'; break;
            case '0': out[o++] = '\0'; break;
            case '"': out[o++] = '"'; break;
            case '\\': out[o++] = '\\'; break;
            case '{': out[o++] = '{'; break;
            case '}': out[o++] = '}'; break;
            default: out[o++] = c; break;
        }
    }
    out[o] = 0;
    return out;
}

static Expr *parse_subexpr(P *p, const char *text, size_t n, int line, int col) {
    P sub;
    memset(&sub, 0, sizeof sub);
    sub.a = p->a;
    sub.d = p->d;
    sub.p = p->p;
    sub.allow_struct_lit = 1;
    sub.depth = p->depth;
    sub.type_depth = p->type_depth;
    sub.block_depth = p->block_depth;
    lexer_init(&sub.lx, p->a, p->d, p->lx.path, text, n, line, col);
    next(&sub);
    Expr *e = parse_expr(&sub);
    if (sub.cur.k != TK_EOF) {
        err(&sub, "E1102", "syntax_error",
            "unexpected trailing tokens in interpolation", NULL);
    }
    p->errors += sub.errors;
    return e;
}

static Expr *make_interp(P *p, Token tok) {
    Expr *e = new_expr(p, EX_STR, tok.line, tok.col);
    const char *s = tok.s ? tok.s : "";
    size_t n = strlen(s);
    StrPart *parts = (StrPart *)arena_alloc(p->a, sizeof(StrPart) * (n + 1));
    int np = 0;
    size_t lit_start = 0;
    int has_interp = 0;
    size_t i = 0;
    while (i < n) {
        if (s[i] == '\\' && i + 1 < n) {
            i += 2;
            continue;
        }
        if (s[i] == '{') {
            if (np > 0 || i > lit_start) {
                parts[np].lit = unescape(p, s + lit_start, i - lit_start);
                parts[np].e = NULL;
                np++;
            } else if (i == 0) {
                parts[np].lit = "";
                parts[np].e = NULL;
                np++;
            }
            int depth = 1;
            size_t j = i + 1;
            int in_str = 0;
            while (j < n) {
                char c = s[j];
                if (in_str) {
                    if (c == '\\') j++;
                    else if (c == '"') in_str = 0;
                } else if (c == '"') {
                    in_str = 1;
                } else if (c == '{') {
                    depth++;
                } else if (c == '}') {
                    depth--;
                    if (depth == 0) break;
                }
                j++;
            }
            if (j >= n) {
                diag_add(p->d, "E1005", "bad_interpolation", 1, tok.line, tok.col,
                         tok.line, tok.col + 1,
                         "unterminated `{` in string interpolation",
                         "close the expression with `}`", NULL, NULL);
                p->errors++;
                break;
            }
            Expr *inner = parse_subexpr(p, s + i + 1, j - i - 1, tok.line, tok.col);
            parts[np].e = inner;
            parts[np].lit = NULL;
            np++;
            has_interp = 1;
            i = j + 1;
            lit_start = i;
            continue;
        }
        i++;
    }
    if (lit_start < n || np == 0) {
        parts[np].lit = unescape(p, s + lit_start, n - lit_start);
        parts[np].e = NULL;
        np++;
    }
    e->parts = parts;
    e->nparts = np;
    if (!has_interp) e->kind = EX_STR;
    else e->kind = EX_INTERP;
    return e;
}

/* ---------------------------------------------------------------- types -- */
static Type *parse_type(P *p) {
    if (p->cur.k == TK_DYN) {
        int line = p->cur.line, col = p->cur.col;
        next(p);
        if (p->cur.k != TK_IDENT) {
            err(p, "E1126", "syntax_error", "expected a trait name after `dyn`", NULL);
            p->type_depth--;
            return mk_type(p, TY_ERR, "?", NULL, NULL);
        }
        const char *name = p->cur.s;
        next(p);
        (void)line; (void)col;
        return mk_type(p, TY_DYN, name, NULL, NULL);
    }
    if (p->type_depth++ > 256) {
        err(p, "E1118", "nesting_too_deep", "type nesting exceeds 256 levels",
            "simplify the type expression");
        p->type_depth--;
        return mk_type(p, TY_ERR, "?", NULL, NULL);
    }
    if (p->cur.k != TK_IDENT && p->cur.k != TK_NULL) {
        err(p, "E1103", "syntax_error", "expected a type name", NULL);
        p->type_depth--;
        return mk_type(p, TY_ERR, "?", NULL, NULL);
    }
    const char *name = p->cur.s;
    int line = p->cur.line, col = p->cur.col;
    next(p);
    Type *t;
    if (p->generic_name && strcmp(name, p->generic_name) == 0) {
        t = mk_type(p, TY_DYN, p->generic_bound ? p->generic_bound : name, NULL, NULL);
        t->is_generic = 1;
        t->generic_name = name;
    } else if (strcmp(name, "int") == 0) t = mk_type(p, TY_INT, name, NULL, NULL);
    else if (strcmp(name, "float") == 0) t = mk_type(p, TY_FLOAT, name, NULL, NULL);
    else if (strcmp(name, "str") == 0) t = mk_type(p, TY_STR, name, NULL, NULL);
    else if (strcmp(name, "bool") == 0) t = mk_type(p, TY_BOOL, name, NULL, NULL);
    else if (strcmp(name, "void") == 0) t = mk_type(p, TY_VOID, name, NULL, NULL);
    else if (strcmp(name, "cstr") == 0) t = mk_type(p, TY_CSTR, name, NULL, NULL);
    else if (strcmp(name, "null") == 0) t = mk_type(p, TY_NULL, name, NULL, NULL);
    else if (strcmp(name, "ptr") == 0 || strcmp(name, "Ptr") == 0) {
        Type *a = NULL;
        if (accept(p, TK_LT)) {
            a = parse_type(p);
            expect(p, TK_GT, "`>`");
        }
        t = mk_type(p, TY_PTR, name, a, NULL);
    }
    else if (strcmp(name, "Json") == 0) t = mk_type(p, TY_JSON, name, NULL, NULL);
    else if (strcmp(name, "Db") == 0) t = mk_type(p, TY_DB, name, NULL, NULL);
    else if (strcmp(name, "HttpServer") == 0)
        t = mk_type(p, TY_SERVER, name, NULL, NULL);
    else if (strcmp(name, "HttpRequest") == 0 || strcmp(name, "Request") == 0)
        t = mk_type(p, TY_HTTPREQ, name, NULL, NULL);
    else if (strcmp(name, "HttpResponse") == 0 || strcmp(name, "Response") == 0)
        t = mk_type(p, TY_HTTPRESP, name, NULL, NULL);
    else if (strcmp(name, "Fn") == 0) t = mk_type(p, TY_FN, name, NULL, NULL);
    else if (strcmp(name, "Task") == 0) {
        t = mk_type(p, TY_TASK, name, NULL, NULL);
        if (accept(p, TK_LT)) {
            t->a = parse_type(p);
            expect(p, TK_GT, "`>`");
        }
    } else if (strcmp(name, "Mutex") == 0) {
        expect(p, TK_LT, "`<`");
        Type *a = parse_type(p);
        expect(p, TK_GT, "`>`");
        t = mk_type(p, TY_MUTEX, name, a, NULL);
    } else if (strcmp(name, "ProcessOutput") == 0)
        t = mk_type(p, TY_PROCESS, name, NULL, NULL);
    else if (strcmp(name, "Regex") == 0)
        t = mk_type(p, TY_REGEX, name, NULL, NULL);
    else if (strcmp(name, "WebSocket") == 0)
        t = mk_type(p, TY_WEBSOCKET, name, NULL, NULL);
    else if (strcmp(name, "Channel") == 0) {
        expect(p, TK_LT, "`<`");
        Type *a = parse_type(p);
        expect(p, TK_GT, "`>`");
        t = mk_type(p, TY_CHANNEL, name, a, NULL);
    } else if (strcmp(name, "List") == 0) {
        expect(p, TK_LT, "`<`");
        Type *a = parse_type(p);
        expect(p, TK_GT, "`>`");
        t = mk_type(p, TY_LIST, name, a, NULL);
    } else if (strcmp(name, "Map") == 0) {
        expect(p, TK_LT, "`<`");
        Type *a = parse_type(p);
        expect(p, TK_COMMA, "`,`");
        Type *b = parse_type(p);
        expect(p, TK_GT, "`>`");
        t = mk_type(p, TY_MAP, name, a, b);
    } else if (strcmp(name, "Option") == 0) {
        expect(p, TK_LT, "`<`");
        Type *a = parse_type(p);
        expect(p, TK_GT, "`>`");
        t = mk_type(p, TY_OPTION, name, a, NULL);
    } else if (strcmp(name, "Result") == 0) {
        expect(p, TK_LT, "`<`");
        Type *a = parse_type(p);
        expect(p, TK_GT, "`>`");
        t = mk_type(p, TY_RESULT, name, a, NULL);
    } else {
        t = mk_type(p, TY_STRUCT, name, NULL, NULL);
    }
    while (accept(p, TK_STAR))
        t = mk_type(p, TY_PTR, "Ptr", t, NULL);
    (void)line;
    (void)col;
    p->type_depth--;
    return t;
}

/* ---------------------------------------------------------- expressions -- */
static Expr *parse_primary(P *p) {
    int line = p->cur.line, col = p->cur.col;
    switch (p->cur.k) {
        case TK_INT: {
            Expr *e = new_expr(p, EX_INT, line, col);
            e->ival = p->cur.i;
            next(p);
            return e;
        }
        case TK_FLOAT: {
            Expr *e = new_expr(p, EX_FLOAT, line, col);
            e->fval = p->cur.f;
            next(p);
            return e;
        }
        case TK_TRUE:
        case TK_FALSE: {
            Expr *e = new_expr(p, EX_BOOL, line, col);
            e->bval = p->cur.k == TK_TRUE;
            next(p);
            return e;
        }
        case TK_STR:
        case TK_RAWSTR: {
            Token tok = p->cur;
            next(p);
            if (tok.k == TK_RAWSTR) {
                Expr *e = new_expr(p, EX_STR, line, col);
                StrPart *parts = (StrPart *)arena_alloc(p->a, sizeof(StrPart));
                parts[0].lit = tok.s ? tok.s : "";
                parts[0].e = NULL;
                e->parts = parts;
                e->nparts = 1;
                return e;
            }
            return make_interp(p, tok);
        }
        case TK_LPAREN: {
            next(p);
            Expr *e = parse_expr(p);
            expect(p, TK_RPAREN, "`)`");
            return e;
        }
        case TK_LBRACKET: {
            Expr *e = new_expr(p, EX_LIST, line, col);
            next(p);
            Expr **items = NULL;
            int n = 0, cap = 0;
            while (p->cur.k != TK_RBRACKET && p->cur.k != TK_EOF) {
                if (n == cap) {
                    int nc = cap ? cap * 2 : 8;
                    Expr **ni = (Expr **)arena_alloc(p->a, sizeof(Expr *) * (size_t)nc);
                    if (items) memcpy(ni, items, sizeof(Expr *) * (size_t)n);
                    items = ni;
                    cap = nc;
                }
                items[n++] = parse_expr(p);
                if (!accept(p, TK_COMMA)) break;
            }
            expect(p, TK_RBRACKET, "`]`");
            e->args = items;
            e->nargs = n;
            return e;
        }
        case TK_PIPE: {
            /* lambda |a: T, b: T| expr */
            Expr *e = new_expr(p, EX_LAMBDA, line, col);
            next(p);
            Param *ps = NULL;
            int n = 0, cap = 0;
            while (p->cur.k != TK_PIPE && p->cur.k != TK_EOF) {
                if (p->cur.k != TK_IDENT) break;
                if (n == cap)
                    ps = (Param *)grow_arena(p, ps, sizeof(Param), n, &cap);
                Param *pr = &ps[n++];
                pr->name = p->cur.s;
                pr->line = p->cur.line;
                next(p);
                if (accept(p, TK_COLON)) pr->ty = parse_type(p);
                else pr->ty = mk_type(p, TY_ERR, "?", NULL, NULL);
                if (!accept(p, TK_COMMA)) break;
            }
            expect(p, TK_PIPE, "`|`");
            e->lparams = ps;
            e->nlparams = n;
            if (p->cur.k == TK_LBRACE) e->lbody = parse_block(p);
            else e->rhs = parse_expr(p);
            return e;
        }
        case TK_OR: {
            /* || expr or || { ... } — zero-parameter lambda. */
            Expr *e = new_expr(p, EX_LAMBDA, line, col);
            next(p);
            e->nlparams = 0;
            if (p->cur.k == TK_LBRACE) e->lbody = parse_block(p);
            else e->rhs = parse_expr(p);
            return e;
        }
        case TK_IF: {
            Expr *e = new_expr(p, EX_IF, line, col);
            next(p);
            int saved = p->allow_struct_lit;
            p->allow_struct_lit = 0;
            e->cond = parse_expr(p);
            p->allow_struct_lit = saved;
            e->then_block = parse_block(p);
            if (accept(p, TK_ELSE)) {
                if (p->cur.k == TK_IF) {
                    Stmt *s = new_stmt(p, ST_IF, p->cur.line, p->cur.col);
                    Expr *nested = parse_primary(p);
                    s->cond = nested->cond;
                    s->then_s = nested->then_block;
                    s->else_s = nested->else_block;
                    e->else_block = s;
                } else {
                    e->else_block = parse_block(p);
                }
            } else {
                err(p, "E1104", "syntax_error",
                    "`if` used as an expression requires an `else` branch", NULL);
            }
            return e;
        }
        case TK_IDENT: {
            const char *name = p->cur.s;
            int is_struct_name = name[0] >= 'A' && name[0] <= 'Z';
            next(p);
            if (!strcmp(name, "chan") && p->cur.k == TK_LT) {
                next(p);
                Type *elem = parse_type(p);
                expect(p, TK_GT, "`>`");
                expect(p, TK_LPAREN, "`(`");
                Expr *cap = parse_expr(p);
                expect(p, TK_RPAREN, "`)`");
                Expr *e = new_expr(p, EX_CALL, line, col);
                e->name = "chan";
                e->nargs = 1;
                e->args = (Expr **)arena_alloc(p->a, sizeof(Expr *));
                e->args[0] = cap;
                e->generic = elem;
                return e;
            }
            if (!strcmp(name, "spawn") && p->cur.k != TK_LPAREN) {
                Expr *e = new_expr(p, EX_CALL, line, col);
                e->name = "spawn";
                e->nargs = 1;
                e->args = (Expr **)arena_alloc(p->a, sizeof(Expr *));
                e->args[0] = parse_expr(p);
                return e;
            }
            if (p->allow_struct_lit && p->cur.k == TK_LBRACE && is_struct_name) {
                Expr *e = new_expr(p, EX_STRUCTLIT, line, col);
                e->name = name;
                next(p);
                const char **names = NULL;
                Expr **vals = NULL;
                int n = 0, cap = 0;
                while (p->cur.k != TK_RBRACE && p->cur.k != TK_EOF) {
                    if (p->cur.k != TK_IDENT) break;
                    if (n == cap) {
                        names = (const char **)grow_arena(
                            p, names, sizeof(char *), n, &cap);
                        vals = (Expr **)grow_arena(
                            p, vals, sizeof(Expr *), n, &cap);
                    }
                    names[n] = p->cur.s;
                    next(p);
                    expect(p, TK_COLON, "`:`");
                    vals[n] = parse_expr(p);
                    n++;
                    if (!accept(p, TK_COMMA)) break;
                }
                expect(p, TK_RBRACE, "`}`");
                e->snames = names;
                e->svals = vals;
                e->nsvals = n;
                return e;
            }
            Expr *e = new_expr(p, EX_IDENT, line, col);
            e->name = name;
            return e;
        }
        case TK_NULL: {
            Expr *e = new_expr(p, EX_NULL, line, col);
            next(p);
            return e;
        }
        case TK_NONE: {
            Expr *e = new_expr(p, EX_CALL, line, col);
            e->name = "none";
            e->nargs = 0;
            next(p);
            if (p->cur.k == TK_LPAREN) {
                next(p);
                expect(p, TK_RPAREN, "`)`");
            }
            return e;
        }
        default:
            err(p, "E1105", "syntax_error", "expected an expression", NULL);
            next(p);
            return new_expr(p, EX_ERROR, line, col);
    }
}

static int is_module_name(const char *n) {
    return !strcmp(n, "io") || !strcmp(n, "fs") || !strcmp(n, "json") ||
           !strcmp(n, "crypto") || !strcmp(n, "db") || !strcmp(n, "http") ||
           !strcmp(n, "ai") || !strcmp(n, "time") || !strcmp(n, "sync") ||
           !strcmp(n, "process") || !strcmp(n, "regex") || !strcmp(n, "log") ||
           !strcmp(n, "server") || !strcmp(n, "HttpServer") ||
           !strcmp(n, "HttpResponse") || !strcmp(n, "std");
}

static void chain_guard(P *p, int *n, int line, int col) {
    if (++*n == 4097)
        err(p, "E1118", "nesting_too_deep",
            "expression chain exceeds 4096 operations",
            "split the expression into smaller statements");
}

static Expr *parse_postfix(P *p) {
    Expr *e = parse_primary(p);
    int chain = 0;
    for (;;) {
        chain_guard(p, &chain, p->cur.line, p->cur.col);
        if (p->cur.k == TK_DOT) {
            next(p);
            if (p->cur.k != TK_IDENT) {
                err(p, "E1106", "syntax_error", "expected a field or method name",
                    NULL);
                return e;
            }
            const char *name = p->cur.s;
            int line = p->cur.line, col = p->cur.col;
            next(p);
            if (e->kind == EX_IDENT && is_module_name(e->name) &&
                p->cur.k == TK_LPAREN) {
                Expr *call = new_expr(p, EX_CALL, line, col);
                call->name = arena_printf(p->a, "%s.%s", e->name, name);
                next(p);
                Expr **args = NULL;
                int n = 0, cap = 0;
                while (p->cur.k != TK_RPAREN && p->cur.k != TK_EOF) {
                    if (n == cap) {
                        int nc = cap ? cap * 2 : 4;
                        Expr **na =
                            (Expr **)arena_alloc(p->a, sizeof(Expr *) * (size_t)nc);
                        if (args) memcpy(na, args, sizeof(Expr *) * (size_t)n);
                        args = na;
                        cap = nc;
                    }
                    args[n++] = parse_expr(p);
                    if (!accept(p, TK_COMMA)) break;
                }
                expect(p, TK_RPAREN, "`)`");
                call->args = args;
                call->nargs = n;
                e = call;
                continue;
            }
            if (p->cur.k == TK_LPAREN) {
                Expr *call = new_expr(p, EX_METHOD, line, col);
                call->lhs = e;
                call->name = name;
                next(p);
                Expr **args = NULL;
                int n = 0, cap = 0;
                while (p->cur.k != TK_RPAREN && p->cur.k != TK_EOF) {
                    if (n == cap) {
                        int nc = cap ? cap * 2 : 4;
                        Expr **na = (Expr **)arena_alloc(p->a, sizeof(Expr *) * (size_t)nc);
                        if (args) memcpy(na, args, sizeof(Expr *) * (size_t)n);
                        args = na;
                        cap = nc;
                    }
                    args[n++] = parse_expr(p);
                    if (!accept(p, TK_COMMA)) break;
                }
                expect(p, TK_RPAREN, "`)`");
                call->args = args;
                call->nargs = n;
                e = call;
            } else {
                Expr *f = new_expr(p, EX_FIELD, line, col);
                f->lhs = e;
                f->field = name;
                e = f;
            }
            continue;
        }
        if (p->cur.k == TK_LBRACKET) {
            int line = p->cur.line, col = p->cur.col;
            next(p);
            Expr *idx = parse_expr(p);
            expect(p, TK_RBRACKET, "`]`");
            Expr *e2 = new_expr(p, EX_INDEX, line, col);
            e2->lhs = e;
            e2->rhs = idx;
            e = e2;
            continue;
        }
        if (p->cur.k == TK_LPAREN) {
            int line = p->cur.line, col = p->cur.col;
            next(p);
            Expr *call = new_expr(p, EX_CALL, line, col);
            call->name = e->kind == EX_IDENT ? e->name : NULL;
            call->lhs = e;
            Expr **args = NULL;
            int n = 0, cap = 0;
            while (p->cur.k != TK_RPAREN && p->cur.k != TK_EOF) {
                if (n == cap) {
                    int nc = cap ? cap * 2 : 4;
                    Expr **na = (Expr **)arena_alloc(p->a, sizeof(Expr *) * (size_t)nc);
                    if (args) memcpy(na, args, sizeof(Expr *) * (size_t)n);
                    args = na;
                    cap = nc;
                }
                args[n++] = parse_expr(p);
                if (!accept(p, TK_COMMA)) break;
            }
            expect(p, TK_RPAREN, "`)`");
            call->args = args;
            call->nargs = n;
            e = call;
            continue;
        }
        if (p->cur.k == TK_QUESTION) {
            Expr *e2 = new_expr(p, EX_UNARY, p->cur.line, p->cur.col);
            e2->op = "?";
            e2->lhs = e;
            next(p);
            e = e2;
            continue;
        }
        break;
    }
    return e;
}

static Expr *parse_unary(P *p) {
    if (p->cur.k == TK_MINUS || p->cur.k == TK_NOT) {
        int line = p->cur.line, col = p->cur.col;
        const char *op = p->cur.k == TK_MINUS ? "-" : "!";
        if (p->depth++ > 256) {
            err(p, "E1118", "nesting_too_deep",
                "unary expression nesting exceeds 256 levels",
                "split the expression into smaller statements");
            p->depth--;
            next(p);
            return new_expr(p, EX_ERROR, line, col);
        }
        next(p);
        Expr *e = new_expr(p, EX_UNARY, line, col);
        e->op = op;
        e->lhs = parse_unary(p);
        p->depth--;
        return e;
    }
    return parse_postfix(p);
}

static Expr *parse_factor(P *p) {
    Expr *e = parse_unary(p);
    int chain = 0;
    while (p->cur.k == TK_STAR || p->cur.k == TK_SLASH || p->cur.k == TK_PERCENT) {
        chain_guard(p, &chain, p->cur.line, p->cur.col);
        int line = p->cur.line, col = p->cur.col;
        const char *op = p->cur.k == TK_STAR ? "*" : p->cur.k == TK_SLASH ? "/" : "%";
        next(p);
        Expr *b = new_expr(p, EX_BINARY, line, col);
        b->op = op;
        b->lhs = e;
        b->rhs = parse_unary(p);
        e = b;
    }
    return e;
}

static Expr *parse_term(P *p) {
    Expr *e = parse_factor(p);
    int chain = 0;
    while (p->cur.k == TK_PLUS || p->cur.k == TK_MINUS) {
        chain_guard(p, &chain, p->cur.line, p->cur.col);
        int line = p->cur.line, col = p->cur.col;
        const char *op = p->cur.k == TK_PLUS ? "+" : "-";
        next(p);
        Expr *b = new_expr(p, EX_BINARY, line, col);
        b->op = op;
        b->lhs = e;
        b->rhs = parse_factor(p);
        e = b;
    }
    return e;
}

static Expr *parse_range(P *p) {
    Expr *e = parse_term(p);
    if (p->cur.k == TK_DOTDOT) {
        int line = p->cur.line, col = p->cur.col;
        next(p);
        Expr *b = new_expr(p, EX_BINARY, line, col);
        b->op = "..";
        b->lhs = e;
        b->rhs = parse_term(p);
        e = b;
    }
    return e;
}

static Expr *parse_compare(P *p) {
    Expr *e = parse_range(p);
    int chain = 0;
    while (p->cur.k == TK_LT || p->cur.k == TK_LE || p->cur.k == TK_GT ||
           p->cur.k == TK_GE) {
        chain_guard(p, &chain, p->cur.line, p->cur.col);
        int line = p->cur.line, col = p->cur.col;
        const char *op = p->cur.k == TK_LT ? "<" : p->cur.k == TK_LE ? "<="
                          : p->cur.k == TK_GT ? ">" : ">=";
        next(p);
        Expr *b = new_expr(p, EX_BINARY, line, col);
        b->op = op;
        b->lhs = e;
        b->rhs = parse_range(p);
        e = b;
    }
    return e;
}

static Expr *parse_equality(P *p) {
    Expr *e = parse_compare(p);
    int chain = 0;
    while (p->cur.k == TK_EQ || p->cur.k == TK_NE) {
        chain_guard(p, &chain, p->cur.line, p->cur.col);
        int line = p->cur.line, col = p->cur.col;
        const char *op = p->cur.k == TK_EQ ? "==" : "!=";
        next(p);
        Expr *b = new_expr(p, EX_BINARY, line, col);
        b->op = op;
        b->lhs = e;
        b->rhs = parse_compare(p);
        e = b;
    }
    return e;
}

static Expr *parse_logic(P *p) {
    Expr *e = parse_equality(p);
    int chain = 0;
    while (p->cur.k == TK_AND || p->cur.k == TK_OR) {
        chain_guard(p, &chain, p->cur.line, p->cur.col);
        int line = p->cur.line, col = p->cur.col;
        const char *op = p->cur.k == TK_AND ? "&&" : "||";
        next(p);
        Expr *b = new_expr(p, EX_BINARY, line, col);
        b->op = op;
        b->lhs = e;
        b->rhs = parse_equality(p);
        e = b;
    }
    return e;
}

static Expr *parse_pipeline(P *p) {
    Expr *e = parse_logic(p);
    int chain = 0;
    while (p->cur.k == TK_PIPEGT) {
        chain_guard(p, &chain, p->cur.line, p->cur.col);
        int line = p->cur.line, col = p->cur.col;
        next(p);
        Expr *rhs = parse_logic(p);
        Expr *pipe = new_expr(p, EX_PIPE, line, col);
        pipe->lhs = e;
        pipe->rhs = rhs;
        e = pipe;
    }
    return e;
}

static Expr *parse_expr(P *p) {
    if (p->depth++ > 256) {
        err(p, "E1118", "nesting_too_deep", "expression nesting exceeds 256 levels",
            "split the expression into smaller statements");
        p->depth--;
        if (p->cur.k != TK_EOF) next(p);
        return new_expr(p, EX_ERROR, p->cur.line, p->cur.col);
    }
    Expr *e = parse_pipeline(p);
    p->depth--;
    return e;
}

/* ------------------------------------------------------------ patterns --- */
static Pat *parse_patterns(P *p, int *count) {
    Pat *pats = NULL;
    int n = 0, cap = 0;
    for (;;) {
        if (n == cap)
            pats = (Pat *)grow_arena(p, pats, sizeof(Pat), n, &cap);
        Pat *pat = &pats[n];
        memset(pat, 0, sizeof *pat);
        if (p->cur.k == TK_IDENT && strcmp(p->cur.s, "_") == 0) {
            pat->kind = 0;
            next(p);
        } else if (p->cur.k == TK_INT) {
            pat->kind = 1;
            pat->i = p->cur.i;
            next(p);
            if (p->cur.k == TK_DOTDOT) {
                next(p);
                pat->kind = 4;
                if (p->cur.k == TK_INT) {
                    pat->i2 = p->cur.i;
                    next(p);
                }
            }
        } else if (p->cur.k == TK_STR || p->cur.k == TK_RAWSTR) {
            pat->kind = 2;
            pat->s = p->cur.s;
            next(p);
        } else if (p->cur.k == TK_TRUE || p->cur.k == TK_FALSE) {
            pat->kind = 3;
            pat->b = p->cur.k == TK_TRUE;
            next(p);
        } else if (p->cur.k == TK_NONE) {
            pat->kind = 8;
            next(p);
            if (p->cur.k == TK_LPAREN) {
                next(p);
                expect(p, TK_RPAREN, "`)`");
            }
        } else if (p->cur.k == TK_IDENT) {
            const char *name = p->cur.s;
            next(p);
            if (p->cur.k == TK_LPAREN) {
                next(p);
                if (strcmp(name, "ok") == 0) pat->kind = 5;
                else if (strcmp(name, "err") == 0) pat->kind = 6;
                else if (strcmp(name, "some") == 0) pat->kind = 7;
                else {
                    err(p, "E1107", "syntax_error",
                        "unknown pattern constructor (expected ok/err/some)", NULL);
                    pat->kind = 0;
                }
                if (p->cur.k == TK_IDENT) {
                    pat->bind = p->cur.s;
                    next(p);
                }
                expect(p, TK_RPAREN, "`)`");
            } else {
                pat->kind = 9;
                pat->bind = name;
            }
        } else {
            err(p, "E1108", "syntax_error", "expected a match pattern", NULL);
            next(p);
            pat->kind = 0;
        }
        n++;
        if (p->cur.k == TK_PIPE) {
            next(p);
            continue;
        }
        break;
    }
    *count = n;
    return pats;
}

/* ----------------------------------------------------------- statements -- */
static void skip_balanced(P *p, TokKind open, TokKind close) {
    int depth = 0;
    while (p->cur.k != TK_EOF) {
        if (p->cur.k == open) depth++;
        else if (p->cur.k == close) {
            depth--;
            if (depth <= 0) {
                next(p);
                return;
            }
        }
        next(p);
    }
}

static Stmt *parse_block(P *p) {
    Stmt *s = new_stmt(p, ST_BLOCK, p->cur.line, p->cur.col);
    if (p->block_depth++ > 256) {
        err(p, "E1118", "nesting_too_deep", "block nesting exceeds 256 levels",
            "split the block into smaller functions");
        p->block_depth--;
        skip_balanced(p, TK_LBRACE, TK_RBRACE);
        return s;
    }
    if (!expect(p, TK_LBRACE, "`{`")) {
        p->block_depth--;
        return s;
    }
    Stmt **items = NULL;
    int n = 0, cap = 0;
    while (p->cur.k != TK_RBRACE && p->cur.k != TK_EOF) {
        Stmt *st = parse_stmt(p);
        if (!st) break;
        if (n == cap) {
            int nc = cap ? cap * 2 : 8;
            Stmt **ni = (Stmt **)arena_alloc(p->a, sizeof(Stmt *) * (size_t)nc);
            if (items) memcpy(ni, items, sizeof(Stmt *) * (size_t)n);
            items = ni;
            cap = nc;
        }
        items[n++] = st;
    }
    expect(p, TK_RBRACE, "`}`");
    s->stmts = items;
    s->nstmts = n;
    p->block_depth--;
    return s;
}

static Stmt *parse_stmt(P *p) {
    int line = p->cur.line, col = p->cur.col;
    switch (p->cur.k) {
        case TK_LET: {
            Stmt *s = new_stmt(p, ST_LET, line, col);
            next(p);
            if (accept(p, TK_MUT)) s->mut = 1;
            if (p->cur.k != TK_IDENT) {
                err(p, "E1109", "syntax_error", "expected a variable name", NULL);
                return s;
            }
            s->name = p->cur.s;
            next(p);
            if (accept(p, TK_COLON)) {
                s->ty = parse_type(p);
                s->ty_explicit = 1;
            }
            if (expect(p, TK_ASSIGN, "`=`")) s->init = parse_expr(p);
            return s;
        }
        case TK_IF: {
            Stmt *s = new_stmt(p, ST_IF, line, col);
            next(p);
            int saved = p->allow_struct_lit;
            p->allow_struct_lit = 0;
            s->cond = parse_expr(p);
            p->allow_struct_lit = saved;
            s->then_s = parse_block(p);
            if (accept(p, TK_ELSE)) {
                if (p->cur.k == TK_IF) s->else_s = parse_stmt(p);
                else s->else_s = parse_block(p);
            }
            return s;
        }
        case TK_WHILE: {
            Stmt *s = new_stmt(p, ST_WHILE, line, col);
            next(p);
            int saved = p->allow_struct_lit;
            p->allow_struct_lit = 0;
            s->cond = parse_expr(p);
            p->allow_struct_lit = saved;
            s->then_s = parse_block(p);
            return s;
        }
        case TK_FOR: {
            Stmt *s = new_stmt(p, ST_FOR, line, col);
            next(p);
            if (p->cur.k != TK_IDENT) {
                err(p, "E1110", "syntax_error", "expected a loop variable", NULL);
                return s;
            }
            s->var = p->cur.s;
            next(p);
            expect(p, TK_IN, "`in`");
            int saved = p->allow_struct_lit;
            p->allow_struct_lit = 0;
            Expr *iter = parse_expr(p);
            p->allow_struct_lit = saved;
            if (iter->kind == EX_BINARY && strcmp(iter->op, "..") == 0) {
                s->is_range = 1;
                s->lo = iter->lhs;
                s->hi = iter->rhs;
            } else {
                s->iter = iter;
            }
            s->then_s = parse_block(p);
            return s;
        }
        case TK_MATCH: {
            Stmt *s = new_stmt(p, ST_MATCH, line, col);
            next(p);
            int saved = p->allow_struct_lit;
            p->allow_struct_lit = 0;
            s->subject = parse_expr(p);
            p->allow_struct_lit = saved;
            expect(p, TK_LBRACE, "`{`");
            Arm *arms = NULL;
            int n = 0, cap = 0;
            while (p->cur.k != TK_RBRACE && p->cur.k != TK_EOF) {
                if (n == cap)
                    arms = (Arm *)grow_arena(p, arms, sizeof(Arm), n, &cap);
                Arm *arm = &arms[n++];
                arm->line = p->cur.line;
                arm->pats = parse_patterns(p, &arm->npats);
                expect(p, TK_FATARROW, "`=>`");
                if (p->cur.k == TK_LBRACE) {
                    arm->body = parse_block(p);
                } else {
                    Stmt *wrap = new_stmt(p, ST_BLOCK, p->cur.line, p->cur.col);
                    Stmt **one = (Stmt **)arena_alloc(p->a, sizeof(Stmt *));
                    one[0] = parse_stmt(p);
                    wrap->stmts = one;
                    wrap->nstmts = 1;
                    arm->body = wrap;
                }
                accept(p, TK_COMMA);
            }
            expect(p, TK_RBRACE, "`}`");
            s->arms = arms;
            s->narms = n;
            return s;
        }
        case TK_RETURN: {
            Stmt *s = new_stmt(p, ST_RETURN, line, col);
            next(p);
            if (p->cur.k != TK_RBRACE && p->cur.k != TK_SEMI && p->cur.k != TK_EOF)
                s->ret = parse_expr(p);
            return s;
        }
        case TK_BREAK: {
            Stmt *s = new_stmt(p, ST_BREAK, line, col);
            next(p);
            return s;
        }
        case TK_CONTINUE: {
            Stmt *s = new_stmt(p, ST_CONTINUE, line, col);
            next(p);
            return s;
        }
        case TK_LBRACE:
            return parse_block(p);
        case TK_SEMI:
            while (p->cur.k == TK_SEMI) next(p);
            return parse_stmt(p);
        default: {
            Expr *e = parse_expr(p);
            if (p->cur.k == TK_ASSIGN || p->cur.k == TK_PLUSEQ ||
                p->cur.k == TK_MINUSEQ || p->cur.k == TK_STAREQ ||
                p->cur.k == TK_SLASHEQ) {
                Stmt *s = new_stmt(p, ST_ASSIGN, line, col);
                s->target = e;
                switch (p->cur.k) {
                    case TK_ASSIGN: s->op = "="; break;
                    case TK_PLUSEQ: s->op = "+="; break;
                    case TK_MINUSEQ: s->op = "-="; break;
                    case TK_STAREQ: s->op = "*="; break;
                    default: s->op = "/="; break;
                }
                next(p);
                s->value = parse_expr(p);
                return s;
            }
            Stmt *s = new_stmt(p, ST_EXPR, line, col);
            s->expr = e;
            return s;
        }
    }
}

/* ------------------------------------------------------------ top level -- */
static void parse_import(P *p) {
    next(p);
    Buf b;
    buf_init(&b);
    if (p->cur.k == TK_IDENT) {
        buf_puts(&b, p->cur.s);
        next(p);
        while (p->cur.k == TK_DOT) {
            next(p);
            if (p->cur.k != TK_IDENT) break;
            buf_putc(&b, '.');
            buf_puts(&b, p->cur.s);
            next(p);
        }
    }
    p->p->imports = (const char **)realloc(
        p->p->imports, sizeof(char *) * (size_t)(p->p->nimports + 1));
    p->p->imports[p->p->nimports++] = arena_strdup(p->a, b.data ? b.data : "");
    buf_free(&b);
}

static void parse_struct(P *p) {
    int line = p->cur.line, col = p->cur.col;
    next(p);
    if (p->cur.k != TK_IDENT) {
        err(p, "E1111", "syntax_error", "expected a struct name", NULL);
        return;
    }
    StructDecl *s = (StructDecl *)arena_alloc(p->a, sizeof(StructDecl));
    s->name = p->cur.s;
    s->line = line;
    s->col = col;
    s->path = p->p->path;
    next(p);
    expect(p, TK_LBRACE, "`{`");
    FieldDecl *fields = NULL;
    Expr **invs = NULL;
    int nf = 0, fcap = 0, ni = 0, icap = 0;
    while (p->cur.k != TK_RBRACE && p->cur.k != TK_EOF) {
        if (p->cur.k == TK_INVARIANT) {
            if (ni == icap)
                invs = (Expr **)grow_arena(p, invs, sizeof(Expr *), ni, &icap);
            next(p);
            invs[ni++] = parse_expr(p);
            continue;
        }
        if (p->cur.k != TK_IDENT) {
            err(p, "E1112", "syntax_error", "expected a field declaration", NULL);
            next(p);
            continue;
        }
        if (nf == fcap)
            fields = (FieldDecl *)grow_arena(p, fields, sizeof(FieldDecl), nf, &fcap);
        FieldDecl *f = &fields[nf];
        f->name = p->cur.s;
        f->line = p->cur.line;
        next(p);
        expect(p, TK_COLON, "`:`");
        f->ty = parse_type(p);
        if (accept(p, TK_ASSIGN)) f->def = parse_expr(p);
        nf++;
    }
    expect(p, TK_RBRACE, "`}`");
    s->fields = fields;
    s->nfields = nf;
    s->invs = invs;
    s->ninvs = ni;
    p->p->structs = (StructDecl **)realloc(
        p->p->structs, sizeof(StructDecl *) * (size_t)(p->p->nstructs + 1));
    p->p->structs[p->p->nstructs++] = s;
}

static void parse_const(P *p) {
    int line = p->cur.line, col = p->cur.col;
    next(p);
    if (p->cur.k != TK_IDENT) {
        err(p, "E1113", "syntax_error", "expected a constant name", NULL);
        return;
    }
    ConstDecl *c = (ConstDecl *)arena_alloc(p->a, sizeof(ConstDecl));
    c->name = p->cur.s;
    c->line = line;
    c->col = col;
    c->path = p->p->path;
    next(p);
    expect(p, TK_COLON, "`:`");
    c->ty = parse_type(p);
    expect(p, TK_ASSIGN, "`=`");
    c->init = parse_expr(p);
    p->p->consts = (ConstDecl **)realloc(
        p->p->consts, sizeof(ConstDecl *) * (size_t)(p->p->nconsts + 1));
    p->p->consts[p->p->nconsts++] = c;
}

static FnDecl *parse_fn(P *p, int is_extern, int trait_signature) {
    int line = p->cur.line, col = p->cur.col;
    next(p);
    if (p->cur.k != TK_IDENT) {
        err(p, "E1114", "syntax_error", "expected a function name", NULL);
        return NULL;
    }
    FnDecl *f = (FnDecl *)arena_alloc(p->a, sizeof(FnDecl));
    f->name = p->cur.s;
    f->line = line;
    f->col = col;
    f->path = p->p->path;
    next(p);
    const char *saved_generic = p->generic_name;
    const char *saved_bound = p->generic_bound;
    if (accept(p, TK_LT)) {
        if (p->cur.k != TK_IDENT) {
            err(p, "E1127", "syntax_error", "expected a type parameter name", NULL);
        } else {
            const char *tp = p->cur.s;
            next(p);
            expect(p, TK_COLON, "`:`");
            if (p->cur.k != TK_IDENT) {
                err(p, "E1128", "syntax_error", "expected a trait bound", NULL);
            } else {
                p->generic_name = tp;
                p->generic_bound = p->cur.s;
                f->type_param = tp;
                f->type_bound = p->cur.s;
                next(p);
            }
            expect(p, TK_GT, "`>`");
        }
    }
    expect(p, TK_LPAREN, "`(`");
    Param *params = NULL;
    int n = 0, pcap = 0;
    while (p->cur.k != TK_RPAREN && p->cur.k != TK_EOF) {
        if (p->cur.k != TK_IDENT) {
            err(p, "E1115", "syntax_error", "expected a parameter name", NULL);
            break;
        }
        if (n == pcap)
            params = (Param *)grow_arena(p, params, sizeof(Param), n, &pcap);
        params[n].name = p->cur.s;
        params[n].line = p->cur.line;
        if (!strcmp(p->cur.s, "self") &&
            (p->lx.pos < p->lx.len)) {
            /* `self` is an implicit receiver with no explicit type. */
            int is_self = 0;
            next(p);
            if (p->cur.k == TK_COMMA || p->cur.k == TK_RPAREN) {
                params[n].is_self = 1;
                params[n].ty = mk_type(p, TY_STRUCT, "Self", NULL, NULL);
                is_self = 1;
            } else {
                expect(p, TK_COLON, "`:`");
                params[n].ty = parse_type(p);
            }
            (void)is_self;
            n++;
            if (!accept(p, TK_COMMA)) break;
            continue;
        }
        next(p);
        expect(p, TK_COLON, "`:`");
        params[n].ty = parse_type(p);
        n++;
        if (!accept(p, TK_COMMA)) break;
    }
    expect(p, TK_RPAREN, "`)`");
    f->params = params;
    f->nparams = n;
    if (accept(p, TK_ARROW)) f->ret = parse_type(p);
    else f->ret = mk_type(p, TY_VOID, "void", NULL, NULL);

    Expr **reqs = NULL;
    Expr **ens = NULL;
    int nreq = 0, rcap = 0, nens = 0, ecap = 0;
    for (;;) {
        if (p->cur.k == TK_REQUIRES) {
            if (nreq == rcap)
                reqs = (Expr **)grow_arena(p, reqs, sizeof(Expr *), nreq, &rcap);
            next(p);
            reqs[nreq++] = parse_expr(p);
            continue;
        }
        if (p->cur.k == TK_ENSURES) {
            if (nens == ecap)
                ens = (Expr **)grow_arena(p, ens, sizeof(Expr *), nens, &ecap);
            next(p);
            ens[nens++] = parse_expr(p);
            continue;
        }
        break;
    }
    f->reqs = reqs;
    f->nreqs = nreq;
    f->ens = ens;
    f->nens = nens;
    f->is_extern = is_extern;
    f->is_trait_sig = trait_signature;

    if (trait_signature) {
        accept(p, TK_SEMI);
    } else if (p->cur.k == TK_LBRACE && !is_extern) f->body = parse_block(p);
    else if (is_extern) {
        f->is_extern = 1;
        accept(p, TK_SEMI);
    } else if (accept(p, TK_SEMI)) f->is_extern = 1;
    else err(p, "E1116", "syntax_error", "expected a function body", NULL);
    p->generic_name = saved_generic;
    p->generic_bound = saved_bound;

    if (!trait_signature) {
        p->p->fns = (FnDecl **)realloc(
            p->p->fns, sizeof(FnDecl *) * (size_t)(p->p->nfns + 1));
        p->p->fns[p->p->nfns++] = f;
    }
    return f;
}

static void parse_trait(P *p) {
    int line = p->cur.line, col = p->cur.col;
    next(p);
    if (p->cur.k != TK_IDENT) {
        err(p, "E1129", "syntax_error", "expected a trait name", NULL);
        return;
    }
    TraitDecl *t = (TraitDecl *)arena_alloc(p->a, sizeof(TraitDecl));
    t->name = p->cur.s;
    t->line = line;
    t->col = col;
    t->path = p->p->path;
    next(p);
    expect(p, TK_LBRACE, "`{`");
    FnDecl **methods = NULL;
    int n = 0, cap = 0;
    while (p->cur.k != TK_RBRACE && p->cur.k != TK_EOF) {
        if (p->cur.k != TK_FN) {
            err(p, "E1130", "syntax_error", "expected `fn` in trait declaration", NULL);
            next(p);
            continue;
        }
        FnDecl *f = parse_fn(p, 0, 1);
        if (!f) continue;
        if (n == cap)
            methods = (FnDecl **)grow_arena(p, methods, sizeof(FnDecl *), n, &cap);
        methods[n++] = f;
    }
    t->methods = methods;
    t->nmethods = n;
    expect(p, TK_RBRACE, "`}`");
    p->p->traits = (TraitDecl **)realloc(
        p->p->traits, sizeof(TraitDecl *) * (size_t)(p->p->ntraits + 1));
    p->p->traits[p->p->ntraits++] = t;
}

static void parse_impl(P *p) {
    int line = p->cur.line, col = p->cur.col;
    next(p);
    if (p->cur.k != TK_IDENT) {
        err(p, "E1131", "syntax_error", "expected a trait name after `impl`", NULL);
        return;
    }
    ImplDecl *im = (ImplDecl *)arena_alloc(p->a, sizeof(ImplDecl));
    im->trait_name = p->cur.s;
    im->line = line;
    im->col = col;
    im->path = p->p->path;
    next(p);
    if (p->cur.k != TK_FOR) {
        /* `for` is currently a keyword token, handled below. */
    }
    expect(p, TK_FOR, "`for`");
    if (p->cur.k != TK_IDENT) {
        err(p, "E1132", "syntax_error", "expected a type name after `for`", NULL);
        return;
    }
    im->type_name = p->cur.s;
    next(p);
    expect(p, TK_LBRACE, "`{`");
    FnDecl **methods = NULL;
    int n = 0, cap = 0;
    while (p->cur.k != TK_RBRACE && p->cur.k != TK_EOF) {
        if (p->cur.k != TK_FN) {
            err(p, "E1133", "syntax_error", "expected `fn` in impl block", NULL);
            next(p);
            continue;
        }
        size_t before = (size_t)p->p->nfns;
        parse_fn(p, 0, 0);
        if ((size_t)p->p->nfns > before) {
            FnDecl *f = p->p->fns[p->p->nfns - 1];
            f->is_impl = 1;
            f->trait_name = im->trait_name;
            f->impl_type = im->type_name;
            if (n == cap)
                methods = (FnDecl **)grow_arena(p, methods, sizeof(FnDecl *), n,
                                                &cap);
            methods[n++] = f;
        }
    }
    expect(p, TK_RBRACE, "`}`");
    im->methods = methods;
    im->nmethods = n;
    p->p->impls = (ImplDecl **)realloc(
        p->p->impls, sizeof(ImplDecl *) * (size_t)(p->p->nimpls + 1));
    p->p->impls[p->p->nimpls++] = im;
}

static void parse_test(P *p) {
    int line = p->cur.line, col = p->cur.col;
    next(p);
    if (p->cur.k != TK_STR && p->cur.k != TK_RAWSTR) {
        err(p, "E1120", "syntax_error", "expected a test description string", NULL);
        return;
    }
    TestDecl *t = (TestDecl *)arena_alloc(p->a, sizeof(TestDecl));
    t->name = p->cur.s ? p->cur.s : "";
    t->line = line;
    t->col = col;
    t->path = p->p->path;
    next(p);
    if (p->cur.k != TK_LBRACE) {
        err(p, "E1121", "syntax_error", "expected `{` after test description", NULL);
        return;
    }
    t->body = parse_block(p);
    p->p->tests = (TestDecl **)realloc(
        p->p->tests, sizeof(TestDecl *) * (size_t)(p->p->ntests + 1));
    p->p->tests[p->p->ntests++] = t;
}

Program *parse_program(Arena *a, Diags *d, const char *path, const char *src,
                       size_t len) {
    P p;
    memset(&p, 0, sizeof p);
    p.a = a;
    p.d = d;
    p.allow_struct_lit = 1;
    Program *prog = (Program *)arena_alloc(a, sizeof(Program));
    prog->path = path;
    p.p = prog;
    lexer_init(&p.lx, a, d, path, src, len, 1, 1);
    next(&p);
    while (p.cur.k != TK_EOF) {
        if (p.cur.k == TK_IMPORT) {
            parse_import(&p);
            continue;
        }
        if (p.cur.k == TK_CONST) {
            parse_const(&p);
            continue;
        }
        if (p.cur.k == TK_STRUCT) {
            parse_struct(&p);
            continue;
        }
        if (p.cur.k == TK_TRAIT) {
            parse_trait(&p);
            continue;
        }
        if (p.cur.k == TK_IMPL) {
            parse_impl(&p);
            continue;
        }
        if (p.cur.k == TK_FN) {
            parse_fn(&p, 0, 0);
            continue;
        }
        if (p.cur.k == TK_EXTERN) {
            next(&p);
            if (p.cur.k == TK_STR && p.cur.s && strcmp(p.cur.s, "C") == 0) next(&p);
            else err(&p, "E1122", "syntax_error",
                     "expected `\"C\"` after `extern`", NULL);
            if (p.cur.k != TK_FN) {
                err(&p, "E1123", "syntax_error", "expected `fn` after `extern`", NULL);
                continue;
            }
            parse_fn(&p, 1, 0);
            continue;
        }
        if (p.cur.k == TK_AT) {
            next(&p);
            if (p.cur.k == TK_IDENT && p.cur.s && strcmp(p.cur.s, "cimport") == 0) {
                next(&p);
                expect(&p, TK_LPAREN, "`(`");
                if (p.cur.k != TK_STR && p.cur.k != TK_RAWSTR) {
                    err(&p, "E1134", "syntax_error",
                        "expected a C header name string", NULL);
                    continue;
                }
                prog->cimports = (const char **)realloc(
                    prog->cimports,
                    sizeof(char *) * (size_t)(prog->ncimports + 1));
                prog->cimports[prog->ncimports++] = p.cur.s;
                next(&p);
                expect(&p, TK_RPAREN, "`)`");
                accept(&p, TK_SEMI);
                continue;
            }
            if (p.cur.k != TK_IDENT || !p.cur.s || strcmp(p.cur.s, "link") != 0) {
                err(&p, "E1124", "syntax_error", "expected `@link(\"library\")`", NULL);
                continue;
            }
            next(&p);
            expect(&p, TK_LPAREN, "`(`");
            if (p.cur.k != TK_STR && p.cur.k != TK_RAWSTR) {
                err(&p, "E1125", "syntax_error", "expected a library name string", NULL);
                continue;
            }
            prog->links = (const char **)realloc(
                prog->links, sizeof(char *) * (size_t)(prog->nlinks + 1));
            prog->links[prog->nlinks++] = p.cur.s;
            next(&p);
            expect(&p, TK_RPAREN, "`)`");
            accept(&p, TK_SEMI);
            continue;
        }
        if (p.cur.k == TK_TEST) {
            parse_test(&p);
            continue;
        }
        if (p.cur.k == TK_LET) {
            Stmt *g = parse_stmt(&p);
            prog->globals = (Stmt **)realloc(
                prog->globals, sizeof(Stmt *) * (size_t)(prog->nglobals + 1));
            prog->globals[prog->nglobals++] = g;
            continue;
        }
        if (p.cur.k == TK_SEMI) {
            next(&p);
            continue;
        }
        {
            char msg[200];
            snprintf(msg, sizeof msg,
                     "expected a top-level declaration (import, const, struct, "
                     "fn) but found %s",
                     tok_kind_name(p.cur.k));
            err(&p, "E1117", "syntax_error", msg, NULL);
        }
        while (p.cur.k != TK_EOF && p.cur.k != TK_FN && p.cur.k != TK_STRUCT &&
               p.cur.k != TK_CONST && p.cur.k != TK_IMPORT &&
               p.cur.k != TK_LET && p.cur.k != TK_TRAIT &&
               p.cur.k != TK_IMPL && p.cur.k != TK_AT)
            next(&p);
    }
    return prog;
}
