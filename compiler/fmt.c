/* fmt.c — deterministic formatter and expression printer. */
#include "lyn.h"

static void fmt_expr_prec(Arena *a, Buf *out, Expr *e, int prec);
static void fmt_stmt(Arena *a, Buf *out, Stmt *s, int indent);
static void fmt_type(Arena *a, Buf *out, Type *t);

static int fmt_indent_ctx;

static void indent_to(Buf *out, int n) {
    for (int i = 0; i < n; i++) buf_puts(out, "    ");
}

static void fmt_type(Arena *a, Buf *out, Type *t) {
    if (!t) {
        buf_puts(out, "void");
        return;
    }
    switch (t->kind) {
        case TY_LIST: {
            buf_puts(out, "List<");
            fmt_type(a, out, t->a);
            buf_puts(out, ">");
            break;
        }
        case TY_MAP: {
            buf_puts(out, "Map<");
            fmt_type(a, out, t->a);
            buf_puts(out, ", ");
            fmt_type(a, out, t->b);
            buf_puts(out, ">");
            break;
        }
        case TY_OPTION: {
            buf_puts(out, "Option<");
            fmt_type(a, out, t->a);
            buf_puts(out, ">");
            break;
        }
        case TY_RESULT: {
            buf_puts(out, "Result<");
            fmt_type(a, out, t->a);
            buf_puts(out, ">");
            break;
        }
        case TY_PTR: {
            buf_puts(out, "Ptr<");
            fmt_type(a, out, t->a);
            buf_puts(out, ">");
            break;
        }
        case TY_DYN: {
            if (t->is_generic) {
                buf_puts(out, t->generic_name ? t->generic_name : (t->name ? t->name : "?"));
                break;
            }
            buf_puts(out, "dyn ");
            buf_puts(out, t->tr ? t->tr->name : (t->name ? t->name : "?"));
            break;
        }
        default: buf_puts(out, type_name(t)); break;
    }
    (void)a;
}

static int op_prec(const char *op) {
    if (!op) return 100;
    if (!strcmp(op, "|>")) return 1;
    if (!strcmp(op, "||")) return 2;
    if (!strcmp(op, "&&")) return 3;
    if (!strcmp(op, "==") || !strcmp(op, "!=")) return 4;
    if (!strcmp(op, "<") || !strcmp(op, "<=") || !strcmp(op, ">") ||
        !strcmp(op, ">="))
        return 5;
    if (!strcmp(op, "..")) return 6;
    if (!strcmp(op, "+") || !strcmp(op, "-")) return 7;
    if (!strcmp(op, "*") || !strcmp(op, "/") || !strcmp(op, "%")) return 8;
    return 9;
}

static void fmt_str_parts(Arena *a, Buf *out, Expr *e) {
    buf_putc(out, '"');
    for (int i = 0; i < e->nparts; i++) {
        if (e->parts[i].lit) {
            for (const char *p = e->parts[i].lit; *p; p++) {
                if (*p == '"' || *p == '\\') {
                    buf_putc(out, '\\');
                    buf_putc(out, *p);
                } else if (*p == '\n') {
                    buf_puts(out, "\\n");
                } else if (*p == '{' || *p == '}') {
                    buf_putc(out, '\\');
                    buf_putc(out, *p);
                } else {
                    buf_putc(out, *p);
                }
            }
        } else if (e->parts[i].e) {
            buf_putc(out, '{');
            fmt_expr_prec(a, out, e->parts[i].e, 0);
            buf_putc(out, '}');
        }
    }
    buf_putc(out, '"');
}

static void fmt_expr_prec(Arena *a, Buf *out, Expr *e, int prec) {
    if (!e) return;
    switch (e->kind) {
        case EX_INT: buf_printf(out, "%lld", (long long)e->ival); break;
        case EX_FLOAT: {
            char tmp[64];
            snprintf(tmp, sizeof tmp, "%g", e->fval);
            if (!strchr(tmp, '.') && !strchr(tmp, 'e') && !strchr(tmp, 'E'))
                strncat(tmp, ".0", sizeof tmp - strlen(tmp) - 1);
            buf_puts(out, tmp);
            break;
        }
        case EX_BOOL: buf_puts(out, e->bval ? "true" : "false"); break;
        case EX_NULL: buf_puts(out, "null"); break;
        case EX_STR:
        case EX_INTERP: fmt_str_parts(a, out, e); break;
        case EX_IDENT: buf_puts(out, e->name ? e->name : "?"); break;
        case EX_BINARY: {
            int p = op_prec(e->op);
            int paren = p < prec;
            if (paren) buf_putc(out, '(');
            fmt_expr_prec(a, out, e->lhs, p);
            buf_printf(out, " %s ", e->op ? e->op : "?");
            fmt_expr_prec(a, out, e->rhs, p + 1);
            if (paren) buf_putc(out, ')');
            break;
        }
        case EX_UNARY: {
            if (e->op && !strcmp(e->op, "?")) {
                fmt_expr_prec(a, out, e->lhs, 9);
                buf_putc(out, '?');
                break;
            }
            buf_puts(out, e->op ? e->op : "-");
            fmt_expr_prec(a, out, e->lhs, 9);
            break;
        }
        case EX_CALL: {
            buf_puts(out, e->name ? e->name : "?");
            buf_putc(out, '(');
            for (int i = 0; i < e->nargs; i++) {
                if (i) buf_puts(out, ", ");
                fmt_expr_prec(a, out, e->args[i], 0);
            }
            buf_putc(out, ')');
            break;
        }
        case EX_METHOD: {
            fmt_expr_prec(a, out, e->lhs, 9);
            buf_printf(out, ".%s(", e->name ? e->name : "?");
            for (int i = 0; i < e->nargs; i++) {
                if (i) buf_puts(out, ", ");
                fmt_expr_prec(a, out, e->args[i], 0);
            }
            buf_putc(out, ')');
            break;
        }
        case EX_FIELD:
            fmt_expr_prec(a, out, e->lhs, 9);
            buf_printf(out, ".%s", e->field ? e->field : "?");
            break;
        case EX_INDEX:
            fmt_expr_prec(a, out, e->lhs, 9);
            buf_putc(out, '[');
            fmt_expr_prec(a, out, e->rhs, 0);
            buf_putc(out, ']');
            break;
        case EX_LIST:
            buf_putc(out, '[');
            for (int i = 0; i < e->nargs; i++) {
                if (i) buf_puts(out, ", ");
                fmt_expr_prec(a, out, e->args[i], 0);
            }
            buf_putc(out, ']');
            break;
        case EX_STRUCTLIT:
            buf_printf(out, "%s { ", e->name ? e->name : "?");
            for (int i = 0; i < e->nsvals; i++) {
                if (i) buf_puts(out, ", ");
                buf_printf(out, "%s: ", e->snames[i]);
                fmt_expr_prec(a, out, e->svals[i], 0);
            }
            buf_puts(out, " }");
            break;
        case EX_LAMBDA:
            buf_putc(out, '|');
            for (int i = 0; i < e->nlparams; i++) {
                if (i) buf_puts(out, ", ");
                buf_puts(out, e->lparams[i].name);
                buf_puts(out, ": ");
                fmt_type(a, out, e->lparams[i].ty);
            }
            buf_puts(out, "| ");
            if (e->lbody) {
                int lambda_indent = fmt_indent_ctx;
                buf_puts(out, "{\n");
                for (int i = 0; i < e->lbody->nstmts; i++)
                    fmt_stmt(a, out, e->lbody->stmts[i], lambda_indent + 1);
                indent_to(out, lambda_indent);
                buf_puts(out, "}");
            } else {
                fmt_expr_prec(a, out, e->rhs, 0);
            }
            break;
        case EX_IF:
            buf_puts(out, "if ");
            fmt_expr_prec(a, out, e->cond, 0);
            buf_puts(out, " { ");
            fmt_expr_prec(a, out, e->then_block && e->then_block->nstmts
                                       ? e->then_block->stmts[0]->expr
                                       : NULL,
                          0);
            buf_puts(out, " } else { ");
            fmt_expr_prec(a, out, e->else_block && e->else_block->nstmts
                                       ? e->else_block->stmts[0]->expr
                                       : NULL,
                          0);
            buf_puts(out, " }");
            break;
        default: buf_puts(out, "..."); break;
    }
}

void fmt_expr(Arena *a, Buf *out, Expr *e) { fmt_expr_prec(a, out, e, 0); }

static void fmt_stmt(Arena *a, Buf *out, Stmt *s, int ind) {
    fmt_indent_ctx = ind;
    if (!s) return;
    switch (s->kind) {
        case ST_LET:
            indent_to(out, ind);
            buf_puts(out, "let ");
            if (s->mut) buf_puts(out, "mut ");
            buf_puts(out, s->name);
            if (s->ty && s->ty_explicit) {
                buf_puts(out, ": ");
                fmt_type(a, out, s->ty);
            }
            buf_puts(out, " = ");
            fmt_expr(a, out, s->init);
            buf_putc(out, '\n');
            break;
        case ST_ASSIGN:
            indent_to(out, ind);
            fmt_expr(a, out, s->target);
            buf_printf(out, " %s ", s->op);
            fmt_expr(a, out, s->value);
            buf_putc(out, '\n');
            break;
        case ST_EXPR:
            indent_to(out, ind);
            fmt_expr(a, out, s->expr);
            buf_putc(out, '\n');
            break;
        case ST_IF: {
            indent_to(out, ind);
            buf_puts(out, "if ");
            fmt_expr(a, out, s->cond);
            buf_puts(out, " {\n");
            for (int i = 0; i < s->then_s->nstmts; i++)
                fmt_stmt(a, out, s->then_s->stmts[i], ind + 1);
            indent_to(out, ind);
            if (s->else_s) {
                buf_puts(out, "} else ");
                if (s->else_s->kind == ST_IF) {
                    buf_putc(out, '\n');
                    fmt_stmt(a, out, s->else_s, ind);
                } else {
                    buf_puts(out, "{\n");
                    for (int i = 0; i < s->else_s->nstmts; i++)
                        fmt_stmt(a, out, s->else_s->stmts[i], ind + 1);
                    indent_to(out, ind);
                    buf_puts(out, "}\n");
                }
            } else {
                buf_puts(out, "}\n");
            }
            break;
        }
        case ST_WHILE:
            indent_to(out, ind);
            buf_puts(out, "while ");
            fmt_expr(a, out, s->cond);
            buf_puts(out, " {\n");
            for (int i = 0; i < s->then_s->nstmts; i++)
                fmt_stmt(a, out, s->then_s->stmts[i], ind + 1);
            indent_to(out, ind);
            buf_puts(out, "}\n");
            break;
        case ST_FOR:
            indent_to(out, ind);
            buf_printf(out, "for %s in ", s->var);
            if (s->is_range) {
                fmt_expr(a, out, s->lo);
                buf_puts(out, "..");
                fmt_expr(a, out, s->hi);
            } else {
                fmt_expr(a, out, s->iter);
            }
            buf_puts(out, " {\n");
            for (int i = 0; i < s->then_s->nstmts; i++)
                fmt_stmt(a, out, s->then_s->stmts[i], ind + 1);
            indent_to(out, ind);
            buf_puts(out, "}\n");
            break;
        case ST_MATCH: {
            indent_to(out, ind);
            buf_puts(out, "match ");
            fmt_expr(a, out, s->subject);
            buf_puts(out, " {\n");
            for (int i = 0; i < s->narms; i++) {
                Arm *arm = &s->arms[i];
                indent_to(out, ind + 1);
                for (int k = 0; k < arm->npats; k++) {
                    Pat *pt = &arm->pats[k];
                    if (k) buf_puts(out, " | ");
                    switch (pt->kind) {
                        case 0: buf_puts(out, "_"); break;
                        case 1: buf_printf(out, "%lld", (long long)pt->i); break;
                        case 2: buf_printf(out, "\"%s\"", pt->s); break;
                        case 3: buf_puts(out, pt->b ? "true" : "false"); break;
                        case 4:
                            buf_printf(out, "%lld..%lld", (long long)pt->i,
                                       (long long)pt->i2);
                            break;
                        case 5:
                            buf_printf(out, "ok(%s)", pt->bind ? pt->bind : "_");
                            break;
                        case 6:
                            buf_printf(out, "err(%s)", pt->bind ? pt->bind : "_");
                            break;
                        case 7:
                            buf_printf(out, "some(%s)", pt->bind ? pt->bind : "_");
                            break;
                        case 8: buf_puts(out, "none"); break;
                        case 9: buf_puts(out, pt->bind ? pt->bind : "_"); break;
                    }
                }
                buf_puts(out, " => {\n");
                for (int k = 0; k < arm->body->nstmts; k++)
                    fmt_stmt(a, out, arm->body->stmts[k], ind + 2);
                indent_to(out, ind + 1);
                buf_puts(out, "}\n");
            }
            indent_to(out, ind);
            buf_puts(out, "}\n");
            break;
        }
        case ST_RETURN:
            indent_to(out, ind);
            buf_puts(out, "return");
            if (s->ret) {
                buf_putc(out, ' ');
                fmt_expr(a, out, s->ret);
            }
            buf_putc(out, '\n');
            break;
        case ST_BREAK:
            indent_to(out, ind);
            buf_puts(out, "break\n");
            break;
        case ST_CONTINUE:
            indent_to(out, ind);
            buf_puts(out, "continue\n");
            break;
        case ST_BLOCK:
            indent_to(out, ind);
            buf_puts(out, "{\n");
            for (int i = 0; i < s->nstmts; i++)
                fmt_stmt(a, out, s->stmts[i], ind + 1);
            indent_to(out, ind);
            buf_puts(out, "}\n");
            break;
    }
}

static void fmt_fn_decl(Arena *a, Buf *out, FnDecl *f, int ind) {
    indent_to(out, ind);
    if (f->is_extern) buf_puts(out, "extern \"C\" ");
    buf_printf(out, "fn %s", f->name);
    if (f->type_param)
        buf_printf(out, "<%s: %s>", f->type_param,
                   f->type_bound ? f->type_bound : "?");
    buf_putc(out, '(');
    for (int k = 0; k < f->nparams; k++) {
        if (k) buf_puts(out, ", ");
        if (f->params[k].is_self) {
            buf_puts(out, "self");
            continue;
        }
        buf_printf(out, "%s: ", f->params[k].name);
        fmt_type(a, out, f->params[k].ty);
    }
    buf_putc(out, ')');
    if (f->ret && f->ret->kind != TY_VOID) {
        buf_puts(out, " -> ");
        fmt_type(a, out, f->ret);
    }
    buf_putc(out, '\n');
    int shown_reqs = f->nreqs - f->inherited_reqs;
    if (shown_reqs < 0) shown_reqs = 0;
    for (int k = 0; k < shown_reqs; k++) {
        indent_to(out, ind + 1);
        buf_puts(out, "requires ");
        fmt_expr(a, out, f->reqs[k]);
        buf_putc(out, '\n');
    }
    int shown_ens = f->nens - f->inherited_ens;
    if (shown_ens < 0) shown_ens = 0;
    for (int k = 0; k < shown_ens; k++) {
        indent_to(out, ind + 1);
        buf_puts(out, "ensures ");
        fmt_expr(a, out, f->ens[k]);
        buf_putc(out, '\n');
    }
    if (f->is_trait_sig) return;
    if (f->is_extern || !f->body) {
        buf_putc(out, '\n');
        return;
    }
    indent_to(out, ind);
    buf_puts(out, "{\n");
    for (int k = 0; k < f->body->nstmts; k++)
        fmt_stmt(a, out, f->body->stmts[k], ind + 1);
    indent_to(out, ind);
    buf_puts(out, "}\n\n");
}

void fmt_program(Arena *a, Program *p, Buf *out) {
    for (int i = 0; i < p->nlinks; i++)
        buf_printf(out, "@link(\"%s\")\n", p->links[i]);
    if (p->nlinks) buf_putc(out, '\n');
    for (int i = 0; i < p->ncimports; i++)
        buf_printf(out, "@cimport(\"%s\")\n", p->cimports[i]);
    if (p->ncimports) buf_putc(out, '\n');
    for (int i = 0; i < p->nimports; i++) buf_printf(out, "import %s\n", p->imports[i]);
    if (p->nimports) buf_putc(out, '\n');
    for (int i = 0; i < p->nconsts; i++) {
        ConstDecl *k = p->consts[i];
        if (k->is_cimport) continue;
        buf_printf(out, "const %s: ", k->name);
        fmt_type(a, out, k->ty);
        buf_puts(out, " = ");
        fmt_expr(a, out, k->init);
        buf_puts(out, "\n\n");
    }
    for (int i = 0; i < p->nstructs; i++) {
        StructDecl *s = p->structs[i];
        buf_printf(out, "struct %s {\n", s->name);
        for (int f = 0; f < s->nfields; f++) {
            buf_printf(out, "    %s: ", s->fields[f].name);
            fmt_type(a, out, s->fields[f].ty);
            if (s->fields[f].def) {
                buf_puts(out, " = ");
                fmt_expr(a, out, s->fields[f].def);
            }
            buf_putc(out, '\n');
        }
        for (int k = 0; k < s->ninvs; k++) {
            buf_puts(out, "    invariant ");
            fmt_expr(a, out, s->invs[k]);
            buf_putc(out, '\n');
        }
        buf_puts(out, "}\n\n");
    }
    for (int i = 0; i < p->ntraits; i++) {
        TraitDecl *tr = p->traits[i];
        buf_printf(out, "trait %s {\n", tr->name);
        for (int k = 0; k < tr->nmethods; k++)
            fmt_fn_decl(a, out, tr->methods[k], 1);
        buf_puts(out, "}\n\n");
    }
    for (int i = 0; i < p->nimpls; i++) {
        ImplDecl *im = p->impls[i];
        buf_printf(out, "impl %s for %s {\n", im->trait_name, im->type_name);
        for (int k = 0; k < im->nmethods; k++)
            fmt_fn_decl(a, out, im->methods[k], 1);
        buf_puts(out, "}\n\n");
    }
    for (int i = 0; i < p->nfns; i++) {
        FnDecl *f = p->fns[i];
        if (f->is_impl || f->is_cimport) continue;
        fmt_fn_decl(a, out, f, 0);
    }
    for (int i = 0; i < p->ntests; i++) {
        TestDecl *t = p->tests[i];
        buf_printf(out, "test \"%s\" {\n", t->name ? t->name : "");
        if (t->body)
            for (int k = 0; k < t->body->nstmts; k++)
                fmt_stmt(a, out, t->body->stmts[k], 1);
        buf_puts(out, "}\n\n");
    }
}
