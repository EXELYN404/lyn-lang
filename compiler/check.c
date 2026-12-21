/* check.c — type checker, contract verifier, static analysis. */
#include "lyn.h"

typedef struct {
    Arena *a;
    Diags *d;
    Program *p;
    Scope *scope;
    FnDecl *fn;
    int loop_depth;
    int errors;
} Ck;

static Type *chk_expr(Ck *c, Expr *e);
static void chk_stmt(Ck *c, Stmt *s);
static Type *chk_type(Ck *c, Type *t, int line, int col);
static Type *builtin_ret(Ck *c, Expr *e);
static Type *block_value_type(Ck *c, Stmt *s);

static Type *ty_new(Arena *a, TypeKind k) {
    Type *t = (Type *)arena_alloc(a, sizeof(Type));
    t->kind = k;
    return t;
}

static Type *ty_generic(Ck *c, TypeKind k, Type *inner) {
    Type *t = ty_new(c->a, k);
    t->a = inner;
    return t;
}

int type_eq(Type *a, Type *b) {
    if (!a || !b) return 0;
    if (a->kind == TY_ANY || b->kind == TY_ANY) return 1;
    if (a->kind != b->kind) return 0;
    switch (a->kind) {
        case TY_LIST:
        case TY_OPTION:
        case TY_RESULT:
        case TY_CHANNEL:
        case TY_TASK:
        case TY_MUTEX:
        case TY_PTR: return !a->a || !b->a || type_eq(a->a, b->a);
        case TY_MAP: return type_eq(a->a, b->a) && type_eq(a->b, b->b);
        case TY_STRUCT:
            if (a->st && b->st) return a->st == b->st;
            return a->name && b->name && strcmp(a->name, b->name) == 0;
        case TY_DYN:
            if (a->tr && b->tr) return a->tr == b->tr;
            return a->name && b->name && strcmp(a->name, b->name) == 0;
        default: return 1;
    }
}

int type_is_ref(Type *t) {
    if (!t) return 0;
    switch (t->kind) {
        case TY_STR:
        case TY_LIST:
        case TY_MAP:
        case TY_OPTION:
        case TY_RESULT:
        case TY_STRUCT:
        case TY_JSON:
        case TY_DB:
        case TY_SERVER:
        case TY_HTTPREQ:
        case TY_HTTPRESP:
        case TY_CHANNEL:
        case TY_TASK:
        case TY_MUTEX:
        case TY_PROCESS:
        case TY_REGEX:
        case TY_WEBSOCKET:
        case TY_DYN: return 1;
        default: return 0;
    }
}

int type_tag(Type *t) {
    if (!t) return 0;
    switch (t->kind) {
        case TY_INT: return 1;
        case TY_FLOAT: return 2;
        case TY_BOOL: return 3;
        case TY_VOID: return 0;
        default: return 4;
    }
}

int type_is_num(Type *t) {
    return t && (t->kind == TY_INT || t->kind == TY_FLOAT);
}

const char *type_name(Type *t) {
    if (!t) return "?";
    switch (t->kind) {
        case TY_VOID: return "void";
        case TY_INT: return "int";
        case TY_FLOAT: return "float";
        case TY_STR: return "str";
        case TY_BOOL: return "bool";
        case TY_LIST: return "List";
        case TY_MAP: return "Map";
        case TY_OPTION: return "Option";
        case TY_RESULT: return "Result";
        case TY_JSON: return "Json";
        case TY_DB: return "Db";
        case TY_SERVER: return "HttpServer";
        case TY_HTTPREQ: return "HttpRequest";
        case TY_HTTPRESP: return "HttpResponse";
        case TY_CHANNEL: return "Channel";
        case TY_TASK: return "Task";
        case TY_FN: return "Fn";
        case TY_MUTEX: return "Mutex";
        case TY_PROCESS: return "ProcessOutput";
        case TY_REGEX: return "Regex";
        case TY_WEBSOCKET: return "WebSocket";
        case TY_CSTR: return "cstr";
        case TY_PTR: return t->a ? "Ptr" : "ptr";
        case TY_NULL: return "null";
        case TY_ANY: return "any";
        case TY_DYN: return t->name ? t->name : "dyn";
        default: return t->name ? t->name : "?";
    }
}

static const char *type_repr(Ck *c, Type *t) {
    if (!t) return "?";
    switch (t->kind) {
        case TY_LIST: return arena_printf(c->a, "List<%s>", type_repr(c, t->a));
        case TY_OPTION: return arena_printf(c->a, "Option<%s>", type_repr(c, t->a));
        case TY_RESULT: return arena_printf(c->a, "Result<%s>", type_repr(c, t->a));
        case TY_MAP:
            return arena_printf(c->a, "Map<%s, %s>", type_repr(c, t->a),
                                type_repr(c, t->b));
        case TY_CHANNEL:
            return arena_printf(c->a, "Channel<%s>", type_repr(c, t->a));
        case TY_TASK:
            return t->a ? arena_printf(c->a, "Task<%s>", type_repr(c, t->a))
                        : "Task";
        case TY_MUTEX:
            return t->a ? arena_printf(c->a, "Mutex<%s>", type_repr(c, t->a))
                        : "Mutex";
        case TY_PTR:
            return t->a ? arena_printf(c->a, "Ptr<%s>", type_repr(c, t->a))
                        : "ptr";
        default: return type_name(t);
    }
}

Scope *scope_new(Arena *a, Scope *parent) {
    Scope *s = (Scope *)arena_alloc(a, sizeof(Scope));
    s->parent = parent;
    return s;
}

Var *scope_declare(Arena *a, Scope *s, const char *name, Type *ty, int mut,
                   int is_param) {
    if (s->n == s->cap) {
        int nc = s->cap ? s->cap * 2 : 8;
        Var *nv = (Var *)arena_alloc(a, sizeof(Var) * (size_t)nc);
        if (s->vars) memcpy(nv, s->vars, sizeof(Var) * (size_t)s->n);
        s->vars = nv;
        s->cap = nc;
    }
    Var *v = &s->vars[s->n++];
    v->name = name;
    v->ty = ty;
    v->mut = mut;
    v->is_param = is_param;
    return v;
}

Var *scope_lookup(Scope *s, const char *name) {
    for (Scope *cur = s; cur; cur = cur->parent)
        for (int i = cur->n - 1; i >= 0; i--)
            if (strcmp(cur->vars[i].name, name) == 0) return &cur->vars[i];
    return NULL;
}

static Var *scope_lookup_local(Scope *s, const char *name) {
    if (!s) return NULL;
    for (int i = s->n - 1; i >= 0; i--)
        if (strcmp(s->vars[i].name, name) == 0) return &s->vars[i];
    return NULL;
}

static void ck_err(Ck *c, Expr *e, const char *code, const char *kind,
                   const char *msg, const char *hint, const char *symbol) {
    diag_add(c->d, code, kind, 1, e ? e->line : 0, e ? e->col : 0,
             e ? e->line : 0, e ? e->end_col : 0, msg, hint, symbol, NULL);
    c->errors++;
}

static void ck_err_at(Ck *c, int line, int col, const char *code,
                      const char *kind, const char *msg, const char *hint,
                      const char *symbol, const char *ctx) {
    diag_add(c->d, code, kind, 1, line, col, line, col + 1, msg, hint, symbol,
             ctx);
    c->errors++;
}

static StructDecl *find_struct(Program *p, const char *name) {
    for (int i = 0; i < p->nstructs; i++)
        if (strcmp(p->structs[i]->name, name) == 0) return p->structs[i];
    return NULL;
}

static TraitDecl *find_trait(Program *p, const char *name) {
    for (int i = 0; i < p->ntraits; i++)
        if (strcmp(p->traits[i]->name, name) == 0) return p->traits[i];
    return NULL;
}

static FnDecl *find_trait_method(TraitDecl *tr, const char *name) {
    if (!tr) return NULL;
    for (int i = 0; i < tr->nmethods; i++)
        if (strcmp(tr->methods[i]->name, name) == 0) return tr->methods[i];
    return NULL;
}

static FnDecl *find_impl_method(Program *p, StructDecl *st, const char *name) {
    if (!st) return NULL;
    for (int i = 0; i < p->nimpls; i++) {
        ImplDecl *im = p->impls[i];
        if (im->st != st) continue;
        for (int k = 0; k < im->nmethods; k++)
            if (strcmp(im->methods[k]->name, name) == 0) return im->methods[k];
    }
    return NULL;
}

static FnDecl *find_fn(Program *p, const char *name) {
    for (int i = 0; i < p->nfns; i++)
        if (!p->fns[i]->is_impl && strcmp(p->fns[i]->name, name) == 0)
            return p->fns[i];
    return NULL;
}

static ConstDecl *find_const(Program *p, const char *name) {
    for (int i = 0; i < p->nconsts; i++)
        if (strcmp(p->consts[i]->name, name) == 0) return p->consts[i];
    return NULL;
}

static FieldDecl *find_field(StructDecl *s, const char *name) {
    for (int i = 0; i < s->nfields; i++)
        if (strcmp(s->fields[i].name, name) == 0) return &s->fields[i];
    return NULL;
}

static Type *chk_type(Ck *c, Type *t, int line, int col) {
    if (!t) return ty_new(c->a, TY_VOID);
    switch (t->kind) {
        case TY_DYN: {
            TraitDecl *tr = find_trait(c->p, t->name);
            if (!tr) {
                ck_err_at(c, line, col, "E3002", "unknown_type",
                          arena_printf(c->a, "unknown trait `%s`", t->name),
                          "declare the trait or use a concrete type", t->name, NULL);
                return ty_new(c->a, TY_ERR);
            }
            t->tr = tr;
            return t;
        }
        case TY_STRUCT: {
            StructDecl *s = find_struct(c->p, t->name);
            if (!s) {
                ck_err_at(c, line, col, "E3002", "unknown_type",
                          arena_printf(c->a, "unknown type `%s`", t->name),
                          "declare the struct or use a builtin type", t->name, NULL);
                return ty_new(c->a, TY_ERR);
            }
            t->st = s;
            return t;
        }
        case TY_LIST:
        case TY_OPTION:
        case TY_RESULT:
        case TY_CHANNEL:
        case TY_MUTEX:
            t->a = chk_type(c, t->a, line, col);
            return t;
        case TY_TASK:
        case TY_PTR:
            if (t->a) t->a = chk_type(c, t->a, line, col);
            return t;
        case TY_MAP:
            t->a = chk_type(c, t->a, line, col);
            t->b = chk_type(c, t->b, line, col);
            if (t->a->kind != TY_STR && t->a->kind != TY_INT && t->a->kind != TY_ANY)
                ck_err_at(c, line, col, "E3003", "bad_map_key",
                          "Map keys must be `str` or `int`", NULL, NULL, NULL);
            return t;
        default: return t;
    }
}

Type *type_named(Arena *a, Program *p, const char *name) {
    Type *t = ty_new(a, TY_STRUCT);
    t->name = name;
    t->st = find_struct(p, name);
    return t;
}

static int assignable(Type *dst, Type *src) {
    if (!dst || !src) return 1;
    if (dst->kind == TY_ERR || src->kind == TY_ERR) return 1;
    if (dst->kind == TY_ANY || src->kind == TY_ANY) return 1;
    if (type_eq(dst, src)) return 1;
    if (dst->kind == TY_FLOAT && src->kind == TY_INT) return 1;
    if (src->kind == TY_NULL &&
        (dst->kind == TY_CSTR || dst->kind == TY_PTR || dst->kind == TY_STRUCT ||
         dst->kind == TY_ANY))
        return 1;
    if (dst->kind == TY_CSTR && src->kind == TY_STR) return 1;
    if (dst->kind == TY_STR && src->kind == TY_CSTR) return 1;
    if (dst->kind == TY_PTR && src->kind == TY_PTR) return 1;
    if (dst->kind == TY_DYN && src->kind == TY_STRUCT) return 1;
    if (dst->kind == TY_DYN && src->kind == TY_DYN) {
        if (dst->tr && src->tr) return dst->tr == src->tr;
        return dst->name && src->name && !strcmp(dst->name, src->name);
    }
    return 0;
}


static int impl_exists(Program *p, TraitDecl *tr, StructDecl *st) {
    if (!tr || !st) return 0;
    for (int i = 0; i < p->nimpls; i++)
        if (p->impls[i]->tr == tr && p->impls[i]->st == st) return 1;
    return 0;
}

static int dyn_impl_ok(Ck *c, Type *dst, Type *src, Expr *where) {
    if (!dst || !src || dst->kind != TY_DYN || src->kind != TY_STRUCT ||
        !src->st || !dst->tr)
        return 1;
    if (impl_exists(c->p, dst->tr, src->st)) return 1;
    ck_err(c, where, "E3005", "missing_impl",
           arena_printf(c->a, "`%s` does not implement trait `%s`", src->st->name,
                        dst->tr->name),
           "add an `impl` block for the trait", dst->tr->name);
    return 0;
}

/* ------------------------------------------------------------ builtins --- */
typedef struct {
    const char *name;
    int nparams;
} BSpec;

static const BSpec BUILTINS[] = {
    {"io.print", 1},          {"io.println", 1},        {"io.eprintln", 1},
    {"io.read_line", 0},      {"io.args", 0},           {"io.env", 1},
    {"io.exit", 1},           {"fs.read_text", 1},      {"fs.write_text", 2},
    {"fs.append_text", 2},    {"fs.exists", 1},         {"fs.remove", 1},
    {"fs.list_dir", 1},       {"fs.mkdir", 1},          {"fs.read", 1},
    {"fs.write", 2},          {"fs.append", 2},         {"fs.list", 1},
    {"json.encode", 1},       {"json.decode", 1},       {"json.parse_or", 2},
    {"json.get", 2},          {"json.get_int", 2},      {"json.get_bool", 2},
    {"json.get_list", 2},     {"json.str", 1},          {"json.int", 1},
    {"json.bool", 1},         {"json.kind", 1},         {"json.object", 0},
    {"json.list", 0},         {"json.set", 3},          {"json.set_str", 3},
    {"json.set_int", 3},      {"json.set_bool", 3},     {"json.push", 2},
    {"json.len", 1},          {"json.encode_map", 1},   {"json.parse_object", 1},
    {"json.get_str", 2},      {"crypto.sha256", 1},     {"crypto.hmac_sha256", 2},
    {"crypto.random_token", 1}, {"crypto.random_hex", 1}, {"crypto.uuid", 0},
    {"crypto.constant_eq", 2}, {"time.now_ms", 0},      {"db.open", 1},
    {"db.insert", 3},
    {"db.get", 3},            {"db.all", 2},            {"db.update", 4},
    {"db.delete", 3},         {"db.find", 4},           {"db.count", 2},
    {"db.flush", 1},          {"db.close", 1},          {"db.exec", 2},
    {"db.query_json", 2},     {"HttpServer.new", 2},    {"http.server", 0},
    {"http.route", 4},        {"http.static", 3},       {"http.json", 2},
    {"http.text", 2},         {"http.html", 2},         {"http.redirect", 1},
    {"http.sse", 1},          {"http.serve", 2},        {"http.header", 3},
    {"http.cors", 2},         {"http.rate_limit", 4},   {"server.rate_limit", 4},
    {"http.get", 2},          {"http.post", 3},         {"http.stream_post", 4},
    {"http.set_timeout", 1},  {"http.set_retry", 2},    {"chan", 1},
    {"spawn", 1},             {"await", 1},             {"assert", 1},
    {"assert_eq", 2},         {"time.now_ns", 0},       {"time.unix_sec", 0},
    {"time.unix_ms", 0},      {"time.iso8601", 1},      {"time.iso8601_now", 0},
    {"time.sleep_ms", 1},     {"sync.mutex", 1},        {"process.run", 2},
    {"process.run_timeout", 3}, {"process.cwd", 0},     {"process.set_cwd", 1},
    {"process.env", 1},       {"process.set_env", 2},   {"regex.compile", 1},
    {"regex.is_match", 2},    {"regex.find", 2},        {"regex.find_all", 2},
    {"regex.replace_all", 3}, {"log.debug", 1},         {"log.info", 1},
    {"log.warn", 1},          {"log.error", 1},         {"log.set_json", 1},
    {"log.set_level", 1},     {"ws.send", 2},           {"ws.close", 1},
    {"ai.tool", 3},           {"ai.call", 2},
    {"ai.result", 3},         {"ai.validate_args", 2},  {"ai.extract_json", 1},
    {"ai.repair", 1},         {"len", 1},               {"filter", 2},
    {"map", -1},              {"reduce", 3},            {"for_each", 2},
    {"any", 2},               {"all", 2},               {"sum", 1},
    {"sort_by", 2},           {"join", 2},              {"range", 2},
    {"panic", 1},             {"ok", 1},                {"err", 1},
    {"some", 1},              {"none", 0},              {"old", 1},
    {"int", 1},               {"float", 1},             {"str", 1},
    {"bool", 1},              {NULL, 0}};

static const BSpec *find_builtin(const char *name) {
    for (int i = 0; BUILTINS[i].name; i++)
        if (strcmp(BUILTINS[i].name, name) == 0) return &BUILTINS[i];
    return NULL;
}

int lyn_is_builtin(const char *name) { return find_builtin(name) != NULL; }

static Type *builtin_ret(Ck *c, Expr *e) {
    const char *n = e->name;
    Type *arg0 = e->nargs > 0 ? e->args[0]->ty : NULL;
    Type *arg1 = e->nargs > 1 ? e->args[1]->ty : NULL;
    Type *any = ty_new(c->a, TY_ANY);
    Type *intt = ty_new(c->a, TY_INT);
    Type *strt = ty_new(c->a, TY_STR);
    Type *boolt = ty_new(c->a, TY_BOOL);
    Type *voidt = ty_new(c->a, TY_VOID);
    Type *json = ty_new(c->a, TY_JSON);
    Type *db = ty_new(c->a, TY_DB);
    Type *srv = ty_new(c->a, TY_SERVER);
    Type *resp = ty_new(c->a, TY_HTTPRESP);

    if (!strcmp(n, "io.print") || !strcmp(n, "io.println") ||
        !strcmp(n, "io.eprintln") || !strcmp(n, "io.exit") ||
        !strcmp(n, "json.set") || !strcmp(n, "json.set_str") ||
        !strcmp(n, "json.set_int") || !strcmp(n, "json.set_bool") ||
        !strcmp(n, "json.push") || !strcmp(n, "db.flush") ||
        !strcmp(n, "db.close") || !strcmp(n, "http.route") ||
        !strcmp(n, "http.static") || !strcmp(n, "http.header") ||
        !strcmp(n, "http.cors") || !strcmp(n, "http.rate_limit") ||
        !strcmp(n, "server.rate_limit") || !strcmp(n, "panic") ||
        !strcmp(n, "for_each"))
        return voidt;
    if (!strcmp(n, "io.read_line") || !strcmp(n, "io.env"))
        return ty_generic(c, TY_OPTION, strt);
    if (!strcmp(n, "io.args")) return ty_generic(c, TY_LIST, strt);
    if (!strcmp(n, "fs.read_text") || !strcmp(n, "fs.read"))
        return ty_generic(c, TY_RESULT, strt);
    if (!strcmp(n, "fs.write_text") || !strcmp(n, "fs.append_text") ||
        !strcmp(n, "fs.write") || !strcmp(n, "fs.append") ||
        !strcmp(n, "fs.remove") || !strcmp(n, "fs.mkdir"))
        return ty_generic(c, TY_RESULT, boolt);
    if (!strcmp(n, "fs.exists")) return boolt;
    if (!strcmp(n, "fs.list_dir") || !strcmp(n, "fs.list"))
        return ty_generic(c, TY_RESULT, ty_generic(c, TY_LIST, strt));
    if (!strcmp(n, "json.encode") || !strcmp(n, "json.encode_map") ||
        !strcmp(n, "json.str") || !strcmp(n, "json.kind"))
        return strt;
    if (!strcmp(n, "json.decode") || !strcmp(n, "json.parse_object"))
        return ty_generic(c, TY_RESULT, json);
    if (!strcmp(n, "json.parse_or") || !strcmp(n, "json.object") ||
        !strcmp(n, "json.list"))
        return json;
    if (!strcmp(n, "json.get") || !strcmp(n, "json.get_str"))
        return ty_generic(c, TY_OPTION, strt);
    if (!strcmp(n, "json.get_int")) return ty_generic(c, TY_OPTION, intt);
    if (!strcmp(n, "json.get_bool")) return ty_generic(c, TY_OPTION, boolt);
    if (!strcmp(n, "json.get_list")) return ty_generic(c, TY_LIST, json);
    if (!strcmp(n, "json.int")) return intt;
    if (!strcmp(n, "json.bool")) return boolt;
    if (!strcmp(n, "json.len")) return intt;
    if (!strcmp(n, "crypto.sha256") || !strcmp(n, "crypto.hmac_sha256") ||
        !strcmp(n, "crypto.random_token") || !strcmp(n, "crypto.random_hex") ||
        !strcmp(n, "crypto.uuid"))
        return strt;
    if (!strcmp(n, "crypto.constant_eq")) return boolt;
    if (!strcmp(n, "time.now_ms") || !strcmp(n, "time.now_ns") ||
        !strcmp(n, "time.unix_sec") || !strcmp(n, "time.unix_ms"))
        return intt;
    if (!strcmp(n, "time.iso8601") || !strcmp(n, "time.iso8601_now") ||
        !strcmp(n, "process.cwd"))
        return strt;
    if (!strcmp(n, "sync.mutex")) return ty_generic(c, TY_MUTEX, arg0 ? arg0 : any);
    if (!strcmp(n, "process.run") || !strcmp(n, "process.run_timeout"))
        return ty_generic(c, TY_RESULT, ty_new(c->a, TY_PROCESS));
    if (!strcmp(n, "process.set_cwd"))
        return ty_generic(c, TY_RESULT, boolt);
    if (!strcmp(n, "process.env")) return ty_generic(c, TY_OPTION, strt);
    if (!strcmp(n, "process.set_env")) return boolt;
    if (!strcmp(n, "regex.compile"))
        return ty_generic(c, TY_RESULT, ty_new(c->a, TY_REGEX));
    if (!strcmp(n, "regex.is_match")) return boolt;
    if (!strcmp(n, "regex.find")) return ty_generic(c, TY_OPTION, strt);
    if (!strcmp(n, "regex.find_all"))
        return ty_generic(c, TY_LIST, strt);
    if (!strcmp(n, "regex.replace_all")) return strt;
    if (!strcmp(n, "ws.send")) return boolt;
    if (!strcmp(n, "db.open")) return ty_generic(c, TY_RESULT, db);
    if (!strcmp(n, "db.insert")) return strt;
    if (!strcmp(n, "db.get") || !strcmp(n, "db.find"))
        return ty_generic(c, TY_OPTION, json);
    if (!strcmp(n, "db.all") || !strcmp(n, "db.query_json"))
        return ty_generic(c, TY_LIST, json);
    if (!strcmp(n, "db.update") || !strcmp(n, "db.delete") ||
        !strcmp(n, "db.exec"))
        return boolt;
    if (!strcmp(n, "db.count")) return intt;
    if (!strcmp(n, "HttpServer.new") || !strcmp(n, "http.server")) return srv;
    if (!strcmp(n, "http.json") || !strcmp(n, "http.text") ||
        !strcmp(n, "http.html") || !strcmp(n, "http.redirect") ||
        !strcmp(n, "http.sse"))
        return resp;
    if (!strcmp(n, "http.serve")) return ty_generic(c, TY_RESULT, boolt);
    if (!strcmp(n, "http.get") || !strcmp(n, "http.post"))
        return ty_generic(c, TY_RESULT, resp);
    if (!strcmp(n, "http.stream_post")) return ty_generic(c, TY_RESULT, intt);
    if (!strcmp(n, "http.set_timeout")) return voidt;
    if (!strcmp(n, "chan")) {
        Type *elem = e->generic ? chk_type(c, e->generic, e->line, e->col)
                                : ty_new(c->a, TY_ANY);
        return ty_generic(c, TY_CHANNEL, elem);
    }
    if (!strcmp(n, "spawn")) {
        Type *t = ty_new(c->a, TY_TASK);
        t->a = (arg0 && arg0->kind == TY_FN) ? arg0->a : any;
        return t;
    }
    if (!strcmp(n, "await")) return intt;
    if (!strcmp(n, "ai.tool") || !strcmp(n, "ai.call") || !strcmp(n, "ai.result"))
        return json;
    if (!strcmp(n, "ai.validate_args")) return ty_generic(c, TY_RESULT, boolt);
    if (!strcmp(n, "ai.extract_json")) return ty_generic(c, TY_RESULT, json);
    if (!strcmp(n, "ai.repair")) return strt;
    if (!strcmp(n, "len")) return intt;
    if (!strcmp(n, "map") && e->nargs == 0) {
        Type *m = ty_new(c->a, TY_MAP);
        m->a = strt;
        m->b = any;
        return m;
    }
    if (!strcmp(n, "filter") || !strcmp(n, "map") || !strcmp(n, "sort_by"))
        return arg0 ? arg0 : ty_generic(c, TY_LIST, any);
    if (!strcmp(n, "reduce")) return arg1 ? arg1 : any;
    if (!strcmp(n, "any") || !strcmp(n, "all")) return boolt;
    if (!strcmp(n, "sum")) {
        if (arg0 && arg0->kind == TY_LIST && arg0->a && arg0->a->kind == TY_FLOAT)
            return ty_new(c->a, TY_FLOAT);
        return intt;
    }
    if (!strcmp(n, "join")) return strt;
    if (!strcmp(n, "range")) return ty_generic(c, TY_LIST, intt);
    if (!strcmp(n, "ok")) return ty_generic(c, TY_RESULT, arg0 ? arg0 : any);
    if (!strcmp(n, "old")) return arg0 ? arg0 : any;
    if (!strcmp(n, "err")) return ty_generic(c, TY_RESULT, any);
    if (!strcmp(n, "some")) return ty_generic(c, TY_OPTION, arg0 ? arg0 : any);
    if (!strcmp(n, "none")) return ty_generic(c, TY_OPTION, any);
    if (!strcmp(n, "int")) return intt;
    if (!strcmp(n, "float")) return ty_new(c->a, TY_FLOAT);
    if (!strcmp(n, "str")) return strt;
    if (!strcmp(n, "bool")) return boolt;
    return voidt;
}

/* ------------------------------------------------------------ folding --- */
typedef struct {
    int valid;
    int64_t v;
} Fold;

typedef struct {
    const char **names;
    Fold *vals;
    int n;
} FoldEnv;

static Fold fold_expr(Ck *c, Expr *e, FoldEnv *env);

static Fold fold_lookup(FoldEnv *env, const char *name) {
    Fold f = {0, 0};
    if (!env) return f;
    for (int i = 0; i < env->n; i++)
        if (strcmp(env->names[i], name) == 0) return env->vals[i];
    return f;
}

static Fold fold_expr(Ck *c, Expr *e, FoldEnv *env) {
    Fold f = {0, 0};
    if (!e) return f;
    switch (e->kind) {
        case EX_INT:
            f.valid = 1;
            f.v = e->ival;
            return f;
        case EX_BOOL:
            f.valid = 1;
            f.v = e->bval;
            return f;
        case EX_UNARY: {
            Fold a = fold_expr(c, e->lhs, env);
            if (!a.valid || !e->op) return f;
            if (!strcmp(e->op, "-")) {
                f.valid = 1;
                f.v = -a.v;
            } else if (!strcmp(e->op, "!")) {
                f.valid = 1;
                f.v = !a.v;
            }
            return f;
        }
        case EX_IDENT: {
            Fold local = fold_lookup(env, e->name);
            if (local.valid) return local;
            ConstDecl *k = find_const(c->p, e->name);
            if (k && k->is_const_int) {
                f.valid = 1;
                f.v = k->ival;
            }
            return f;
        }
        case EX_BINARY: {
            Fold a = fold_expr(c, e->lhs, env);
            Fold b = fold_expr(c, e->rhs, env);
            if (!a.valid || !b.valid || !e->op) return f;
            f.valid = 1;
            if (!strcmp(e->op, "+")) f.v = a.v + b.v;
            else if (!strcmp(e->op, "-")) f.v = a.v - b.v;
            else if (!strcmp(e->op, "*")) f.v = a.v * b.v;
            else if (!strcmp(e->op, "/")) {
                if (b.v == 0) return (Fold){0, 0};
                f.v = a.v / b.v;
            } else if (!strcmp(e->op, "%")) {
                if (b.v == 0) return (Fold){0, 0};
                f.v = a.v % b.v;
            } else if (!strcmp(e->op, "==")) f.v = a.v == b.v;
            else if (!strcmp(e->op, "!=")) f.v = a.v != b.v;
            else if (!strcmp(e->op, "<")) f.v = a.v < b.v;
            else if (!strcmp(e->op, "<=")) f.v = a.v <= b.v;
            else if (!strcmp(e->op, ">")) f.v = a.v > b.v;
            else if (!strcmp(e->op, ">=")) f.v = a.v >= b.v;
            else if (!strcmp(e->op, "&&")) f.v = (a.v && b.v);
            else if (!strcmp(e->op, "||")) f.v = (a.v || b.v);
            else f.valid = 0;
            return f;
        }
        default: return f;
    }
}

/* ----------------------------------------------------------- contracts --- */
typedef struct {
    const char *var;
    int has_lo, has_hi;
    int64_t lo, hi;
} Range;

/* Collects interval constraints `x > c`, `x >= c`, `x < c`, `x <= c`, `x == c`
 * from the preconditions so that contradictory clauses are caught even when
 * each clause is individually satisfiable. */
static void collect_range(Ck *c, Expr *e, Range *rs, int *nrs) {
    if (!e || e->kind != EX_BINARY || !e->op) return;
    const char *op = e->op;
    if (strcmp(op, ">") && strcmp(op, ">=") && strcmp(op, "<") &&
        strcmp(op, "<=") && strcmp(op, "=="))
        return;
    Expr *var = e->lhs;
    Expr *num = e->rhs;
    int flipped = 0;
    if (var->kind != EX_IDENT) {
        var = e->rhs;
        num = e->lhs;
        flipped = 1;
    }
    if (var->kind != EX_IDENT) return;
    Fold f = fold_expr(c, num, NULL);
    if (!f.valid) return;
    const char *vname = var->name;
    int idx = -1;
    for (int i = 0; i < *nrs; i++)
        if (!strcmp(rs[i].var, vname)) idx = i;
    if (idx < 0) {
        if (*nrs >= 32) return;
        idx = (*nrs)++;
        rs[idx].var = vname;
        rs[idx].has_lo = rs[idx].has_hi = 0;
        rs[idx].lo = rs[idx].hi = 0;
    }
    if (flipped) {
        if (!strcmp(op, ">")) op = "<";
        else if (!strcmp(op, ">=")) op = "<=";
        else if (!strcmp(op, "<")) op = ">";
        else if (!strcmp(op, "<=")) op = ">=";
    }
    if (!strcmp(op, ">")) {
        int64_t v = f.v + 1;
        if (!rs[idx].has_lo || v > rs[idx].lo) { rs[idx].has_lo = 1; rs[idx].lo = v; }
    } else if (!strcmp(op, ">=")) {
        int64_t v = f.v;
        if (!rs[idx].has_lo || v > rs[idx].lo) { rs[idx].has_lo = 1; rs[idx].lo = v; }
    } else if (!strcmp(op, "<")) {
        int64_t v = f.v - 1;
        if (!rs[idx].has_hi || v < rs[idx].hi) { rs[idx].has_hi = 1; rs[idx].hi = v; }
    } else if (!strcmp(op, "<=")) {
        int64_t v = f.v;
        if (!rs[idx].has_hi || v < rs[idx].hi) { rs[idx].has_hi = 1; rs[idx].hi = v; }
    } else {
        if (!rs[idx].has_lo || f.v > rs[idx].lo) { rs[idx].has_lo = 1; rs[idx].lo = f.v; }
        if (!rs[idx].has_hi || f.v < rs[idx].hi) { rs[idx].has_hi = 1; rs[idx].hi = f.v; }
    }
}

static void verify_contracts(Ck *c, FnDecl *fn) {
    FoldEnv env;
    memset(&env, 0, sizeof env);
    size_t env_cap = (size_t)fn->nparams + 1;
    env.names = (const char **)arena_alloc(c->a, sizeof(char *) * env_cap);
    env.vals = (Fold *)arena_alloc(c->a, sizeof(Fold) * env_cap);
    env.n = 0;
    for (int i = 0; i < fn->nparams; i++) {
        env.names[env.n] = fn->params[i].name;
        env.vals[env.n].valid = 0;
        env.n++;
    }
    env.names[env.n] = "result";
    env.vals[env.n].valid = 0;
    env.n++;

    for (int i = 0; i < fn->nreqs; i++) {
        Expr *r = fn->reqs[i];
        if (r->ty && r->ty->kind != TY_BOOL && r->ty->kind != TY_ERR)
            ck_err(c, r, "E2006", "contract_type_error",
                   arena_printf(c->a,
                                "precondition of `%s` must be `bool`, found `%s`",
                                fn->name, type_repr(c, r->ty)),
                   "`requires` takes a boolean expression", fn->name);
        Fold f = fold_expr(c, r, &env);
        if (f.valid && f.v == 0)
            ck_err(c, r, "E2001", "contract_unsatisfiable",
                   arena_printf(c->a,
                                "precondition #%d of `%s` is always false: the "
                                "function can never be called",
                                i + 1, fn->name),
                   "remove the precondition or make it satisfiable", fn->name);
    }
    {
        Range rs[32];
        int nrs = 0;
        for (int i = 0; i < fn->nreqs; i++) collect_range(c, fn->reqs[i], rs, &nrs);
        for (int i = 0; i < nrs; i++) {
            if (rs[i].has_lo && rs[i].has_hi && rs[i].lo > rs[i].hi)
                ck_err_at(c, fn->line, fn->col, "E2001", "contract_unsatisfiable",
                          arena_printf(c->a,
                                       "preconditions of `%s` contradict each other: "
                                       "`%s` must be >= %lld and <= %lld",
                                       fn->name, rs[i].var, (long long)rs[i].lo,
                                       (long long)rs[i].hi),
                          "relax or remove one of the conflicting clauses", fn->name,
                          NULL);
        }
    }
    for (int i = 0; i < fn->nens; i++) {
        Expr *r = fn->ens[i];
        if (r->ty && r->ty->kind != TY_BOOL && r->ty->kind != TY_ERR)
            ck_err(c, r, "E2006", "contract_type_error",
                   arena_printf(c->a,
                                "postcondition of `%s` must be `bool`, found `%s`",
                                fn->name, type_repr(c, r->ty)),
                   "`ensures` takes a boolean expression", fn->name);
        Fold f = fold_expr(c, r, &env);
        if (f.valid && f.v == 0)
            ck_err(c, r, "E2002", "contract_unsatisfiable",
                   arena_printf(c->a,
                                "postcondition #%d of `%s` is always false: no "
                                "return value can satisfy it",
                                i + 1, fn->name),
                   "weaken the postcondition", fn->name);
        else if (f.valid && f.v == 1)
            diag_add(c->d, "W2001", "vacuous_contract", 0, r->line, r->col, r->line,
                     r->end_col,
                     arena_printf(c->a, "postcondition of `%s` is always true",
                                  fn->name),
                     "this contract proves nothing", fn->name, NULL);
    }
}

static void check_call_contracts(Ck *c, Expr *call, FnDecl *callee) {
    if (!callee || callee->nreqs == 0) return;
    FoldEnv env;
    memset(&env, 0, sizeof env);
    size_t env_cap = (size_t)callee->nparams;
    env.names = (const char **)arena_alloc(c->a, sizeof(char *) * env_cap);
    env.vals = (Fold *)arena_alloc(c->a, sizeof(Fold) * env_cap);
    env.n = 0;
    int any_known = 0;
    for (int i = 0; i < callee->nparams && i < call->nargs; i++) {
        env.names[env.n] = callee->params[i].name;
        env.vals[env.n] = fold_expr(c, call->args[i], NULL);
        if (env.vals[env.n].valid) any_known = 1;
        env.n++;
    }
    if (!any_known) return;
    for (int i = 0; i < callee->nreqs; i++) {
        Fold f = fold_expr(c, callee->reqs[i], &env);
        if (f.valid && f.v == 0) {
            char *ctx = arena_printf(c->a,
                                     "{\"callee\":\"%s\",\"requires_index\":%d}",
                                     callee->name, i + 1);
            diag_add(c->d, "E2003", "contract_call_violation", 1, call->line,
                     call->col, call->line, call->end_col,
                     arena_printf(c->a,
                                  "precondition #%d of `%s` may be violated: a "
                                  "constant argument does not satisfy `requires`",
                                  i + 1, callee->name),
                     "pass arguments that satisfy the precondition, or relax the "
                     "precondition",
                     callee->name, ctx);
            c->errors++;
        }
    }
}

/* ---------------------------------------------------------- expr checks -- */
static Type *chk_str_expr(Ck *c, Expr *e) {
    for (int i = 0; i < e->nparts; i++)
        if (e->parts[i].e) chk_expr(c, e->parts[i].e);
    return ty_new(c->a, TY_STR);
}

static Type *chk_binary(Ck *c, Expr *e) {
    Type *a = chk_expr(c, e->lhs);
    Type *b = chk_expr(c, e->rhs);
    const char *op = e->op;
    Type *boolt = ty_new(c->a, TY_BOOL);
    if (!op) return ty_new(c->a, TY_ERR);
    if (!strcmp(op, "&&") || !strcmp(op, "||")) {
        if (a->kind != TY_BOOL && a->kind != TY_ERR)
            ck_err(c, e, "E3004", "type_mismatch",
                   arena_printf(c->a, "operator `%s` requires `bool` operands", op),
                   NULL, NULL);
        return boolt;
    }
    if (!strcmp(op, "==") || !strcmp(op, "!=")) {
        if (!assignable(a, b) && !assignable(b, a))
            ck_err(c, e, "E3004", "type_mismatch",
                   arena_printf(c->a, "cannot compare `%s` with `%s`",
                                type_repr(c, a), type_repr(c, b)),
                   NULL, NULL);
        return boolt;
    }
    if (!strcmp(op, "<") || !strcmp(op, "<=") || !strcmp(op, ">") ||
        !strcmp(op, ">=")) {
        if (!(type_is_num(a) && type_is_num(b)) &&
            !(a->kind == TY_STR && b->kind == TY_STR))
            ck_err(c, e, "E3004", "type_mismatch",
                   arena_printf(c->a, "operator `%s` requires numbers or strings",
                                op),
                   NULL, NULL);
        return boolt;
    }
    if (!strcmp(op, "..")) return ty_generic(c, TY_LIST, ty_new(c->a, TY_INT));
    if (!strcmp(op, "+") && a->kind == TY_STR && b->kind == TY_STR) {
        e->owned = 1;
        return ty_new(c->a, TY_STR);
    }
    if (type_is_num(a) && type_is_num(b)) {
        if (!strcmp(op, "%") && (a->kind == TY_FLOAT || b->kind == TY_FLOAT))
            ck_err(c, e, "E3005", "type_mismatch",
                   "`%` requires integer operands", NULL, NULL);
        if (a->kind == TY_FLOAT || b->kind == TY_FLOAT)
            return ty_new(c->a, TY_FLOAT);
        return ty_new(c->a, TY_INT);
    }
    ck_err(c, e, "E3004", "type_mismatch",
           arena_printf(c->a, "operator `%s` is not defined for `%s` and `%s`", op,
                        type_repr(c, a), type_repr(c, b)),
           NULL, NULL);
    return ty_new(c->a, TY_ERR);
}

static Type *chk_method(Ck *c, Expr *e) {
    Type *recv = chk_expr(c, e->lhs);
    const char *m = e->name;
    for (int i = 0; i < e->nargs; i++) chk_expr(c, e->args[i]);
    if ((!strcmp(m, "filter") || !strcmp(m, "map") || !strcmp(m, "sort_by") ||
         !strcmp(m, "for_each")) &&
        e->nargs == 1 && e->args[0] && e->args[0]->kind == EX_LAMBDA &&
        e->args[0]->nlparams != 1)
        ck_err_at(c, e->line, e->col, "E3024", "bad_lambda_arity",
                  arena_printf(c->a,
                               "`%s` takes a one-parameter lambda; a two-argument "
                               "comparator is not supported — return a sort key "
                               "instead, e.g. `.sort_by(|x| 0 - x.score)`",
                               m),
                  NULL, m, NULL);
    e->owned = 1;
    Type *intt = ty_new(c->a, TY_INT);
    Type *boolt = ty_new(c->a, TY_BOOL);
    Type *strt = ty_new(c->a, TY_STR);
    Type *voidt = ty_new(c->a, TY_VOID);
    Type *out = NULL;
    if (recv->kind == TY_STRUCT && recv->st) {
        FnDecl *impl = find_impl_method(c->p, recv->st, m);
        if (impl) {
            e->callee = impl;
            e->owned = 1;
            return impl->ret ? impl->ret : ty_new(c->a, TY_VOID);
        }
    }
    if (recv->kind == TY_DYN) {
        FnDecl *tm = find_trait_method(recv->tr, m);
        if (tm) {
            e->trait_method = tm;
            e->owned = 1;
            return tm->ret ? tm->ret : ty_new(c->a, TY_VOID);
        }
    }
    if (recv->kind == TY_STR) {
        if (!strcmp(m, "len") || !strcmp(m, "index_of")) out = intt;
        else if (!strcmp(m, "upper") || !strcmp(m, "lower") ||
                 !strcmp(m, "trim") || !strcmp(m, "replace") ||
                 !strcmp(m, "slice") || !strcmp(m, "substr") ||
                 !strcmp(m, "repeat") || !strcmp(m, "char_at"))
            out = strt;
        else if (!strcmp(m, "contains") || !strcmp(m, "starts_with") ||
                 !strcmp(m, "ends_with") || !strcmp(m, "is_empty"))
            out = boolt;
        else if (!strcmp(m, "split") || !strcmp(m, "chars"))
            out = ty_generic(c, TY_LIST, strt);
        else if (!strcmp(m, "to_int")) out = intt;
        else if (!strcmp(m, "to_float")) out = ty_new(c->a, TY_FLOAT);
        else if (!strcmp(m, "to_bool")) out = boolt;
    } else if (recv->kind == TY_LIST) {
        Type *elem = recv->a ? recv->a : ty_new(c->a, TY_ANY);
        if (!strcmp(m, "push") || !strcmp(m, "set") || !strcmp(m, "insert") ||
            !strcmp(m, "clear") || !strcmp(m, "for_each"))
            out = voidt;
        else if (!strcmp(m, "pop") || !strcmp(m, "get")) out = elem;
        else if (!strcmp(m, "len") || !strcmp(m, "index_of")) out = intt;
        else if (!strcmp(m, "is_empty") || !strcmp(m, "contains")) out = boolt;
        else if (!strcmp(m, "clone") || !strcmp(m, "slice") ||
                 !strcmp(m, "filter") || !strcmp(m, "map") ||
                 !strcmp(m, "sort_by") || !strcmp(m, "reverse"))
            out = recv;
        else if (!strcmp(m, "join")) out = strt;
    } else if (recv->kind == TY_MAP) {
        Type *vt = recv->b ? recv->b : ty_new(c->a, TY_ANY);
        if (!strcmp(m, "set") || !strcmp(m, "delete") || !strcmp(m, "clear"))
            out = boolt;
        else if (!strcmp(m, "get")) out = ty_generic(c, TY_OPTION, vt);
        else if (!strcmp(m, "get_or")) out = vt;
        else if (!strcmp(m, "has")) out = boolt;
        else if (!strcmp(m, "len")) out = intt;
        else if (!strcmp(m, "is_empty")) out = boolt;
        else if (!strcmp(m, "keys")) out = ty_generic(c, TY_LIST, recv->a);
        else if (!strcmp(m, "values")) out = ty_generic(c, TY_LIST, vt);
    } else if (recv->kind == TY_OPTION) {
        Type *vt = recv->a ? recv->a : ty_new(c->a, TY_ANY);
        if (!strcmp(m, "is_some") || !strcmp(m, "is_none")) out = boolt;
        else if (!strcmp(m, "unwrap") || !strcmp(m, "unwrap_or")) out = vt;
    } else if (recv->kind == TY_RESULT) {
        Type *vt = recv->a ? recv->a : ty_new(c->a, TY_ANY);
        if (!strcmp(m, "is_ok") || !strcmp(m, "is_err")) out = boolt;
        else if (!strcmp(m, "unwrap") || !strcmp(m, "unwrap_or")) out = vt;
        else if (!strcmp(m, "error")) out = strt;
    } else if (recv->kind == TY_JSON) {
        if (!strcmp(m, "get")) out = ty_generic(c, TY_OPTION, strt);
        else if (!strcmp(m, "get_int")) out = ty_generic(c, TY_OPTION, intt);
        else if (!strcmp(m, "str")) out = strt;
        else if (!strcmp(m, "int")) out = intt;
        else if (!strcmp(m, "bool")) out = boolt;
        else if (!strcmp(m, "encode")) out = strt;
        else if (!strcmp(m, "len")) out = intt;
    } else if (recv->kind == TY_HTTPREQ) {
        if (!strcmp(m, "header")) out = strt;
        else if (!strcmp(m, "query") || !strcmp(m, "param"))
            out = ty_generic(c, TY_OPTION, strt);
    } else if (recv->kind == TY_HTTPRESP) {
        if (!strcmp(m, "status"))
            out = e->nargs == 0 ? intt : recv;
        else if (!strcmp(m, "header"))
            out = e->nargs == 1 ? strt : recv;
        else if (!strcmp(m, "json") || !strcmp(m, "html") || !strcmp(m, "text"))
            out = e->nargs == 0 ? strt : recv;
    } else if (recv->kind == TY_CHANNEL) {
        Type *vt = recv->a ? recv->a : ty_new(c->a, TY_ANY);
        if (!strcmp(m, "send")) out = boolt;
        else if (!strcmp(m, "recv")) out = ty_generic(c, TY_OPTION, vt);
        else if (!strcmp(m, "try_recv"))
            out = ty_generic(c, TY_OPTION, vt);
        else if (!strcmp(m, "close")) out = voidt;
        else if (!strcmp(m, "len")) out = intt;
        else if (!strcmp(m, "is_empty")) out = boolt;
    } else if (recv->kind == TY_TASK) {
        if (!strcmp(m, "join"))
            out = ty_generic(c, TY_RESULT, recv->a ? recv->a : ty_new(c->a, TY_ANY));
    } else if (recv->kind == TY_MUTEX) {
        if (!strcmp(m, "lock")) out = recv->a ? recv->a : ty_new(c->a, TY_ANY);
        else if (!strcmp(m, "unlock")) out = voidt;
        else if (!strcmp(m, "with_lock")) {
            Type *fn = e->nargs ? e->args[0]->ty : NULL;
            out = (fn && fn->kind == TY_FN && fn->a) ? fn->a
                                                     : (recv->a ? recv->a : voidt);
        }
    } else if (recv->kind == TY_REGEX) {
        if (!strcmp(m, "is_match")) out = boolt;
        else if (!strcmp(m, "find")) out = ty_generic(c, TY_OPTION, strt);
        else if (!strcmp(m, "find_all")) out = ty_generic(c, TY_LIST, strt);
        else if (!strcmp(m, "replace_all")) out = strt;
    } else if (recv->kind == TY_WEBSOCKET) {
        if (!strcmp(m, "send") || !strcmp(m, "send_binary")) out = boolt;
        else if (!strcmp(m, "close")) out = voidt;
    } else if (recv->kind == TY_SERVER) {
        if (!strcmp(m, "get") || !strcmp(m, "post") || !strcmp(m, "put") ||
            !strcmp(m, "delete") || !strcmp(m, "static") ||
            !strcmp(m, "rate_limit"))
            out = voidt;
        else if (!strcmp(m, "ws")) out = voidt;
        else if (!strcmp(m, "listen")) out = ty_generic(c, TY_RESULT, boolt);
    } else if (recv->kind == TY_INT) {
        if (!strcmp(m, "to_str")) out = strt;
        else if (!strcmp(m, "abs") || !strcmp(m, "min") || !strcmp(m, "max"))
            out = intt;
    } else if (recv->kind == TY_FLOAT) {
        if (!strcmp(m, "to_str")) out = strt;
        else if (!strcmp(m, "to_int")) out = intt;
    }
    if (out) return out;
    ck_err(c, e, "E3006", "unknown_method",
           arena_printf(c->a, "type `%s` has no method `%s`", type_repr(c, recv), m),
           NULL, m);
    return ty_new(c->a, TY_ERR);
}

static Type *chk_field(Ck *c, Expr *e) {
    Type *recv = chk_expr(c, e->lhs);
    if (recv->kind == TY_PROCESS) {
        if (!strcmp(e->field, "exit_code")) return ty_new(c->a, TY_INT);
        if (!strcmp(e->field, "stdout") || !strcmp(e->field, "stderr") ||
            !strcmp(e->field, "stdout_text") || !strcmp(e->field, "stderr_text"))
            return ty_new(c->a, TY_STR);
    }
    if (recv->kind == TY_HTTPREQ &&
        (!strcmp(e->field, "method") || !strcmp(e->field, "path") ||
         !strcmp(e->field, "body")))
        return ty_new(c->a, TY_STR);
    if (recv->kind == TY_STRUCT && recv->st) {
        FieldDecl *f = find_field(recv->st, e->field);
        if (f) return f->ty;
    }
    ck_err(c, e, "E3007", "unknown_field",
           arena_printf(c->a, "type `%s` has no field `%s`", type_repr(c, recv),
                        e->field),
           NULL, e->field);
    return ty_new(c->a, TY_ERR);
}

static Type *chk_index(Ck *c, Expr *e) {
    Type *base = chk_expr(c, e->lhs);
    Type *idx = chk_expr(c, e->rhs);
    if (base->kind == TY_LIST) {
        if (idx->kind != TY_INT && idx->kind != TY_ERR)
            ck_err(c, e, "E3008", "type_mismatch", "list index must be `int`", NULL,
                   NULL);
        return base->a ? base->a : ty_new(c->a, TY_ANY);
    }
    if (base->kind == TY_MAP) {
        if (!assignable(base->a, idx) && !assignable(idx, base->a))
            ck_err(c, e, "E3008", "type_mismatch",
                   arena_printf(c->a, "map key must be `%s`",
                                type_repr(c, base->a)),
                   NULL, NULL);
        return base->b ? base->b : ty_new(c->a, TY_ANY);
    }
    if (base->kind == TY_STR)
        ck_err(c, e, "E3008", "type_mismatch",
               "strings are not indexable; use `.char_at(i)`", NULL, NULL);
    else if (base->kind != TY_ERR)
        ck_err(c, e, "E3008", "type_mismatch",
               arena_printf(c->a, "type `%s` is not indexable", type_repr(c, base)),
               NULL, NULL);
    return ty_new(c->a, TY_ERR);
}

static Type *chk_list_lit(Ck *c, Expr *e) {
    Type *elem = NULL;
    for (int i = 0; i < e->nargs; i++) {
        Type *t = chk_expr(c, e->args[i]);
        if (!elem) elem = t;
        else if (!type_eq(elem, t)) {
            if (assignable(elem, t)) continue;
            if (assignable(t, elem)) {
                elem = t;
                continue;
            }
            elem = ty_new(c->a, TY_ANY);
        }
    }
    if (!elem) elem = ty_new(c->a, TY_ANY);
    e->owned = 1;
    return ty_generic(c, TY_LIST, elem);
}

static Type *chk_struct_lit(Ck *c, Expr *e) {
    StructDecl *s = find_struct(c->p, e->name);
    if (!s) {
        ck_err(c, e, "E3002", "unknown_type",
               arena_printf(c->a, "unknown struct `%s`", e->name), NULL, e->name);
        return ty_new(c->a, TY_ERR);
    }
    e->slit = s;
    int *seen = (int *)arena_alloc(c->a, sizeof(int) * (size_t)(s->nfields + 1));
    for (int i = 0; i < e->nsvals; i++) {
        FieldDecl *f = find_field(s, e->snames[i]);
        if (!f) {
            ck_err(c, e, "E3007", "unknown_field",
                   arena_printf(c->a, "struct `%s` has no field `%s`", s->name,
                                e->snames[i]),
                   NULL, e->snames[i]);
            continue;
        }
        for (int k = 0; k < s->nfields; k++)
            if (&s->fields[k] == f) seen[k] = 1;
        Type *vt = chk_expr(c, e->svals[i]);
        if (!assignable(f->ty, vt))
            ck_err(c, e, "E3004", "type_mismatch",
                   arena_printf(c->a, "field `%s` expects `%s`, found `%s`", f->name,
                                type_repr(c, f->ty), type_repr(c, vt)),
                   NULL, f->name);
    }
    for (int i = 0; i < s->nfields; i++)
        if (!seen[i] && !s->fields[i].def)
            ck_err(c, e, "E3012", "missing_field",
                   arena_printf(c->a, "missing field `%s` in `%s` literal",
                                s->fields[i].name, s->name),
                   "give the field a default value or initialise it", s->name);
    Type *t = ty_new(c->a, TY_STRUCT);
    t->name = s->name;
    t->st = s;
    e->owned = 1;
    return t;
}

/* A closure captures, by value, every identifier that resolves to a binding
 * in the enclosing function scope. Bindings introduced inside the lambda body
 * (or a nested lambda's parameters) resolve to a different Var and are not
 * captured. */
typedef struct {
    const char **names;
    Type **tys;
    int n;
    Arena *a;
} CapSet;

static void cap_add(CapSet *cs, const char *name, Type *ty) {
    for (int i = 0; i < cs->n; i++)
        if (!strcmp(cs->names[i], name)) return;
    if (cs->n >= 64) return;
    cs->names[cs->n] = name;
    cs->tys[cs->n] = ty;
    cs->n++;
}

static void collect_caps_expr(CapSet *cs, Expr *e, Scope *outer);
static void collect_caps_stmt(CapSet *cs, Stmt *s, Scope *outer);

static void collect_caps_stmt(CapSet *cs, Stmt *s, Scope *outer) {
    if (!s) return;
    collect_caps_expr(cs, s->init, outer);
    collect_caps_expr(cs, s->target, outer);
    collect_caps_expr(cs, s->value, outer);
    collect_caps_expr(cs, s->expr, outer);
    collect_caps_expr(cs, s->cond, outer);
    collect_caps_expr(cs, s->iter, outer);
    collect_caps_expr(cs, s->lo, outer);
    collect_caps_expr(cs, s->hi, outer);
    collect_caps_expr(cs, s->subject, outer);
    collect_caps_expr(cs, s->ret, outer);
    collect_caps_stmt(cs, s->then_s, outer);
    collect_caps_stmt(cs, s->else_s, outer);
    for (int i = 0; i < s->nstmts; i++) collect_caps_stmt(cs, s->stmts[i], outer);
    for (int i = 0; i < s->narms; i++) collect_caps_stmt(cs, s->arms[i].body, outer);
}

static void collect_caps_expr(CapSet *cs, Expr *e, Scope *outer) {
    if (!e) return;
    if (e->kind == EX_IDENT && e->var && !e->var->is_global) {
        Var *ov = scope_lookup(outer, e->name);
        if (ov == e->var) cap_add(cs, e->name, e->var->ty);
    }
    collect_caps_expr(cs, e->lhs, outer);
    collect_caps_expr(cs, e->rhs, outer);
    collect_caps_expr(cs, e->cond, outer);
    for (int i = 0; i < e->nargs; i++) collect_caps_expr(cs, e->args[i], outer);
    for (int i = 0; i < e->nparts; i++) collect_caps_expr(cs, e->parts[i].e, outer);
    for (int i = 0; i < e->nsvals; i++) collect_caps_expr(cs, e->svals[i], outer);
    collect_caps_stmt(cs, e->then_block, outer);
    collect_caps_stmt(cs, e->else_block, outer);
    for (int i = 0; i < e->narms; i++) collect_caps_stmt(cs, e->arms[i].body, outer);
}

static Type *chk_lambda(Ck *c, Expr *e) {
    Scope *outer = c->scope;
    c->scope = scope_new(c->a, outer);
    for (int i = 0; i < e->nlparams; i++) {
        Type *pt = chk_type(c, e->lparams[i].ty, e->line, e->col);
        if (pt->kind == TY_ERR)
            ck_err(c, e, "E3013", "lambda_annotation",
                   arena_printf(c->a, "lambda parameter `%s` needs a type annotation",
                                e->lparams[i].name),
                   "write `|x: int| ...`", e->lparams[i].name);
        e->lparams[i].ty = pt;
        scope_declare(c->a, c->scope, e->lparams[i].name, pt, 0, 1);
    }
    Type *body_ty = NULL;
    if (e->lbody) {
        body_ty = block_value_type(c, e->lbody);
    } else {
        chk_expr(c, e->rhs);
        body_ty = e->rhs ? e->rhs->ty : NULL;
    }
    CapSet cs;
    memset(&cs, 0, sizeof cs);
    cs.a = c->a;
    cs.names = (const char **)arena_alloc(c->a, sizeof(char *) * 64);
    cs.tys = (Type **)arena_alloc(c->a, sizeof(Type *) * 64);
    if (e->lbody) collect_caps_stmt(&cs, e->lbody, outer);
    else collect_caps_expr(&cs, e->rhs, outer);
    e->caps = cs.names;
    e->cap_tys = cs.tys;
    e->ncaps = cs.n;
    c->scope = outer;
    Type *t = ty_new(c->a, TY_FN);
    t->a = body_ty;
    t->nparams = e->nlparams;
    if (e->nlparams) {
        t->params = (Type **)arena_alloc(c->a, sizeof(Type *) * (size_t)e->nlparams);
        for (int i = 0; i < e->nlparams; i++) t->params[i] = e->lparams[i].ty;
    }
    return t;
}

static Type *chk_call(Ck *c, Expr *e) {
    if (e->kind == EX_PIPE) {
        Expr *target = e->rhs;
        Expr *call = (Expr *)arena_alloc(c->a, sizeof(Expr));
        memset(call, 0, sizeof *call);
        call->line = e->line;
        call->col = e->col;
        call->end_col = e->end_col;
        if (target->kind == EX_CALL || target->kind == EX_IDENT) {
            call->kind = EX_CALL;
            call->name = target->name;
            call->nargs = target->nargs + 1;
            call->args = (Expr **)arena_alloc(c->a, sizeof(Expr *) * (size_t)call->nargs);
            call->args[0] = e->lhs;
            for (int i = 0; i < target->nargs; i++)
                call->args[i + 1] = target->args[i];
        } else {
            ck_err(c, e, "E3014", "bad_pipeline",
                   "the right side of `|>` must be a function call", NULL, NULL);
            return ty_new(c->a, TY_ERR);
        }
        Type *t = chk_call(c, call);
        e->kind = call->kind;
        e->name = call->name;
        e->args = call->args;
        e->nargs = call->nargs;
        e->callee = call->callee;
        e->is_builtin = call->is_builtin;
        e->owned = 1;
        return t;
    }
    if (e->nargs > 32) {
        ck_err(c, e, "E3018", "too_many_arguments",
               arena_printf(c->a, "a call may have at most 32 arguments, got %d",
                            e->nargs),
               "group related values into a struct", NULL);
    }
    if (!e->name) {
        ck_err(c, e, "E3015", "not_callable", "only named functions can be called",
               NULL, NULL);
        return ty_new(c->a, TY_ERR);
    }
    FnDecl *fn = find_fn(c->p, e->name);
    if (fn) {
        e->callee = fn;
        if (e->nargs != fn->nparams)
            ck_err(c, e, "E3016", "arity_mismatch",
                   arena_printf(c->a, "`%s` expects %d argument(s), got %d", fn->name,
                                fn->nparams, e->nargs),
                   NULL, fn->name);
        for (int i = 0; i < e->nargs; i++) {
            Type *at = chk_expr(c, e->args[i]);
            if (i < fn->nparams && !assignable(fn->params[i].ty, at))
                ck_err(c, e, "E3004", "type_mismatch",
                       arena_printf(c->a,
                                    "argument `%s` of `%s` expects `%s`, found `%s`",
                                    fn->params[i].name, fn->name,
                                    type_repr(c, fn->params[i].ty),
                                    type_repr(c, at)),
                       NULL, fn->name);
            if (i < fn->nparams)
                dyn_impl_ok(c, fn->params[i].ty, at, e->args[i]);
        }
        check_call_contracts(c, e, fn);
        e->owned = 1;
        return fn->ret ? fn->ret : ty_new(c->a, TY_VOID);
    }
    const BSpec *b = find_builtin(e->name);
    if (b) {
        e->is_builtin = 1;
        if (b->nparams >= 0 && e->nargs != b->nparams)
            ck_err(c, e, "E3016", "arity_mismatch",
                   arena_printf(c->a, "`%s` expects %d argument(s), got %d", e->name,
                                b->nparams, e->nargs),
                   NULL, e->name);
        for (int i = 0; i < e->nargs; i++) chk_expr(c, e->args[i]);
        e->owned = 1;
        return builtin_ret(c, e);
    }
    Var *fv = scope_lookup(c->scope, e->name);
    if (fv && fv->ty && fv->ty->kind == TY_FN) {
        e->var = fv;
        Type *ft = fv->ty;
        if (ft->nparams >= 0 && e->nargs != ft->nparams)
            ck_err(c, e, "E3016", "arity_mismatch",
                   arena_printf(c->a, "`%s` expects %d argument(s), got %d", e->name,
                                ft->nparams, e->nargs),
                   NULL, e->name);
        for (int i = 0; i < e->nargs; i++) {
            Type *at = chk_expr(c, e->args[i]);
            if (i < ft->nparams && !assignable(ft->params[i], at))
                ck_err(c, e, "E3004", "type_mismatch",
                       arena_printf(c->a,
                                    "argument %d of `%s` expects `%s`, found `%s`",
                                    i + 1, e->name,
                                    type_repr(c, ft->params[i]),
                                    type_repr(c, at)),
                       NULL, e->name);
        }
        e->owned = 1;
        return ft->a ? ft->a : ty_new(c->a, TY_VOID);
    }
    ck_err(c, e, "E3001", "undefined_symbol",
           arena_printf(c->a, "undefined function `%s`", e->name),
           "declare it with `fn` or import the std module", e->name);
    return ty_new(c->a, TY_ERR);
}

static Type *chk_if_expr(Ck *c, Expr *e) {
    Type *cond = chk_expr(c, e->cond);
    if (cond->kind != TY_BOOL && cond->kind != TY_ERR)
        ck_err(c, e, "E3004", "type_mismatch", "`if` condition must be `bool`", NULL,
               NULL);
    Type *a = block_value_type(c, e->then_block);
    Type *b = block_value_type(c, e->else_block);
    if (!a) return b ? b : ty_new(c->a, TY_VOID);
    if (!b) return a;
    if (assignable(a, b)) return a;
    if (assignable(b, a)) return b;
    ck_err(c, e, "E3011", "type_mismatch",
           arena_printf(c->a, "`if` branches produce `%s` and `%s`",
                        type_repr(c, a), type_repr(c, b)),
           NULL, NULL);
    return a;
}

static Type *chk_expr(Ck *c, Expr *e) {
    if (!e) return ty_new(c->a, TY_VOID);
    if (e->ty && e->ty->kind != TY_ERR) return e->ty;
    Type *t = NULL;
    switch (e->kind) {
        case EX_INT: t = ty_new(c->a, TY_INT); break;
        case EX_FLOAT: t = ty_new(c->a, TY_FLOAT); break;
        case EX_BOOL: t = ty_new(c->a, TY_BOOL); break;
        case EX_STR:
        case EX_INTERP:
            t = chk_str_expr(c, e);
            e->owned = 1;
            break;
        case EX_NULL: t = ty_new(c->a, TY_NULL); break;
        case EX_IDENT: {
            Var *v = scope_lookup(c->scope, e->name);
            if (v) {
                e->var = v;
                t = v->ty;
            } else {
                ConstDecl *k = find_const(c->p, e->name);
                if (k) {
                    t = k->ty;
                    if (type_is_ref(t)) e->owned = 1;
                } else {
                    FnDecl *fn = find_fn(c->p, e->name);
                    if (fn) {
                        e->callee = fn;
                        t = ty_new(c->a, TY_FN);
                    } else {
                        ck_err(c, e, "E3001", "undefined_symbol",
                               arena_printf(c->a, "undefined symbol `%s`", e->name),
                               "declare it with `let` or check the spelling",
                               e->name);
                        t = ty_new(c->a, TY_ERR);
                    }
                }
            }
            break;
        }
        case EX_BINARY: t = chk_binary(c, e); break;
        case EX_UNARY: {
            if (e->op && !strcmp(e->op, "?")) {
                Type *inner = chk_expr(c, e->lhs);
                if (inner->kind != TY_RESULT && inner->kind != TY_OPTION &&
                    inner->kind != TY_ERR) {
                    ck_err(c, e, "E3017", "bad_propagation",
                           arena_printf(c->a,
                                        "`?` requires `Result<T>` or `Option<T>`, "
                                        "found `%s`",
                                        type_repr(c, inner)),
                           NULL, NULL);
                    t = ty_new(c->a, TY_ERR);
                } else {
                    if (c->fn) c->fn->has_result_binding = 1;
                    t = inner->a ? inner->a : ty_new(c->a, TY_ANY);
                    e->owned = 1;
                }
            } else {
                Type *a = chk_expr(c, e->lhs);
                if (e->op && !strcmp(e->op, "!")) {
                    if (a->kind != TY_BOOL && a->kind != TY_ERR)
                        ck_err(c, e, "E3004", "type_mismatch", "`!` requires `bool`",
                               NULL, NULL);
                    t = ty_new(c->a, TY_BOOL);
                } else {
                    if (!type_is_num(a) && a->kind != TY_ERR)
                        ck_err(c, e, "E3004", "type_mismatch",
                               "unary `-` requires a number", NULL, NULL);
                    t = a;
                }
            }
            break;
        }
        case EX_CALL:
        case EX_PIPE: t = chk_call(c, e); break;
        case EX_METHOD: t = chk_method(c, e); break;
        case EX_FIELD: t = chk_field(c, e); break;
        case EX_INDEX: t = chk_index(c, e); break;
        case EX_LIST: t = chk_list_lit(c, e); break;
        case EX_STRUCTLIT: t = chk_struct_lit(c, e); break;
        case EX_LAMBDA: t = chk_lambda(c, e); break;
        case EX_IF: t = chk_if_expr(c, e); break;
        default: t = ty_new(c->a, TY_ERR); break;
    }
    e->ty = t ? t : ty_new(c->a, TY_ERR);
    return e->ty;
}

static Type *block_value_type(Ck *c, Stmt *s) {
    if (!s) return NULL;
    Scope *outer = c->scope;
    c->scope = scope_new(c->a, outer);
    Type *t = NULL;
    for (int i = 0; i < s->nstmts; i++) {
        chk_stmt(c, s->stmts[i]);
        t = NULL;
        if (s->stmts[i]->kind == ST_EXPR) t = s->stmts[i]->expr->ty;
        else if (s->stmts[i]->kind == ST_RETURN && s->stmts[i]->ret)
            t = s->stmts[i]->ret->ty;
    }
    c->scope = outer;
    return t;
}

/* ---------------------------------------------------------- statements --- */
static int stmt_returns(Stmt *s) {
    if (!s) return 0;
    switch (s->kind) {
        case ST_RETURN: return 1;
        case ST_BLOCK:
            for (int i = 0; i < s->nstmts; i++)
                if (stmt_returns(s->stmts[i])) return 1;
            return 0;
        case ST_IF:
            if (!s->else_s) return 0;
            return stmt_returns(s->then_s) && stmt_returns(s->else_s);
        case ST_MATCH: {
            int has_wild = 0, has_ok = 0, has_err = 0, has_some = 0, has_none = 0;
            int has_true = 0, has_false = 0;
            for (int i = 0; i < s->narms; i++)
                for (int k = 0; k < s->arms[i].npats; k++) {
                    int pk = s->arms[i].pats[k].kind;
                    if (pk == 0 || pk == 9) has_wild = 1;
                    else if (pk == 5) has_ok = 1;
                    else if (pk == 6) has_err = 1;
                    else if (pk == 7) has_some = 1;
                    else if (pk == 8) has_none = 1;
                    else if (pk == 3) {
                        if (s->arms[i].pats[k].b) has_true = 1;
                        else has_false = 1;
                    }
                }
            if (!has_wild && !((has_ok && has_err) || (has_some && has_none) ||
                               (has_true && has_false)))
                return 0;
            for (int i = 0; i < s->narms; i++)
                if (!stmt_returns(s->arms[i].body)) return 0;
            return 1;
        }
        default: return 0;
    }
}

static void chk_assign(Ck *c, Stmt *s) {
    Type *target = chk_expr(c, s->target);
    Type *val = chk_expr(c, s->value);
    if (s->target->kind == EX_IDENT) {
        if (!s->target->var)
            ck_err(c, s->target, "E3019", "immutable",
                   arena_printf(c->a, "cannot assign to `%s`", s->target->name),
                   "declare it with `let mut`", s->target->name);
        else if (!s->target->var->mut)
            ck_err(c, s->target, "E3019", "immutable",
                   arena_printf(c->a,
                                "cannot assign to immutable `%s`; declare it with "
                                "`let mut`",
                                s->target->name),
                   "use `let mut` for mutable bindings", s->target->name);
    } else if (s->target->kind != EX_FIELD && s->target->kind != EX_INDEX) {
        ck_err(c, s->target, "E3020", "not_assignable",
               "the left side of an assignment must be a variable, field or index",
               NULL, NULL);
    }
    if (!strcmp(s->op, "=")) {
        if (!assignable(target, val))
            ck_err(c, s->value, "E3004", "type_mismatch",
                   arena_printf(c->a, "cannot assign `%s` to `%s`", type_repr(c, val),
                                type_repr(c, target)),
                   NULL, NULL);
        else
            dyn_impl_ok(c, target, val, s->value);
        return;
    }
    if (!type_is_num(target) && !(target->kind == TY_STR && !strcmp(s->op, "+=")))
        ck_err(c, s->value, "E3004", "type_mismatch",
               arena_printf(c->a, "operator `%s` needs a numeric target", s->op), NULL,
               NULL);
    else if (!assignable(target, val))
        ck_err(c, s->value, "E3004", "type_mismatch",
               arena_printf(c->a, "operator `%s` cannot combine `%s` with `%s`",
                            s->op, type_repr(c, target), type_repr(c, val)),
               NULL, NULL);
}

static void chk_stmt(Ck *c, Stmt *s) {
    if (!s) return;
    switch (s->kind) {
        case ST_LET: {
            Type *declared = s->ty ? chk_type(c, s->ty, s->line, s->col) : NULL;
            Type *init = s->init ? chk_expr(c, s->init) : NULL;
            Type *ty = declared;
            if (!ty) {
                if (!init) {
                    ck_err_at(c, s->line, s->col, "E3021", "missing_type",
                              arena_printf(c->a,
                                           "`%s` needs a type annotation because it "
                                           "has no initialiser",
                                           s->name),
                              "write `let x: int = 0`", s->name, NULL);
                    ty = ty_new(c->a, TY_ANY);
                } else {
                    ty = init;
                }
            } else if (init && ty->kind == TY_FN && init->kind == TY_FN &&
                       !ty->a) {
                ty = init;
            } else if (init && !assignable(ty, init)) {
                ck_err_at(c, s->line, s->col, "E3004", "type_mismatch",
                          arena_printf(c->a,
                                       "`%s` is declared `%s` but initialised with `%s`",
                                       s->name, type_repr(c, ty), type_repr(c, init)),
                          NULL, s->name, NULL);
            } else if (init) {
                dyn_impl_ok(c, ty, init, s->value);
            }
            s->ty = ty;
            if (scope_lookup_local(c->scope, s->name))
                ck_err_at(c, s->line, s->col, "E3022", "duplicate_binding",
                          arena_printf(c->a,
                                       "`%s` is already declared in this scope",
                                       s->name),
                          "use a different name", s->name, NULL);
            scope_declare(c->a, c->scope, s->name, ty, s->mut, 0);
            break;
        }
        case ST_ASSIGN: chk_assign(c, s); break;
        case ST_EXPR: chk_expr(c, s->expr); break;
        case ST_IF: {
            Type *cond = chk_expr(c, s->cond);
            if (cond->kind != TY_BOOL && cond->kind != TY_ERR)
                ck_err(c, s->cond, "E3004", "type_mismatch",
                       "`if` condition must be `bool`", NULL, NULL);
            Scope *outer = c->scope;
            c->scope = scope_new(c->a, outer);
            for (int i = 0; i < s->then_s->nstmts; i++)
                chk_stmt(c, s->then_s->stmts[i]);
            c->scope = outer;
            if (s->else_s) {
                c->scope = scope_new(c->a, outer);
                if (s->else_s->kind == ST_BLOCK) {
                    for (int i = 0; i < s->else_s->nstmts; i++)
                        chk_stmt(c, s->else_s->stmts[i]);
                } else {
                    chk_stmt(c, s->else_s);
                }
                c->scope = outer;
            }
            break;
        }
        case ST_WHILE: {
            Type *cond = chk_expr(c, s->cond);
            if (cond->kind != TY_BOOL && cond->kind != TY_ERR)
                ck_err(c, s->cond, "E3004", "type_mismatch",
                       "`while` condition must be `bool`", NULL, NULL);
            Scope *outer = c->scope;
            c->scope = scope_new(c->a, outer);
            c->loop_depth++;
            for (int i = 0; i < s->then_s->nstmts; i++)
                chk_stmt(c, s->then_s->stmts[i]);
            c->loop_depth--;
            c->scope = outer;
            break;
        }
        case ST_FOR: {
            Scope *outer = c->scope;
            c->scope = scope_new(c->a, outer);
            Type *elem = NULL;
            if (s->is_range) {
                Type *lo = chk_expr(c, s->lo);
                Type *hi = chk_expr(c, s->hi);
                if (lo->kind != TY_INT && lo->kind != TY_ERR)
                    ck_err(c, s->lo, "E3004", "type_mismatch",
                           "range bounds must be `int`", NULL, NULL);
                if (hi->kind != TY_INT && hi->kind != TY_ERR)
                    ck_err(c, s->hi, "E3004", "type_mismatch",
                           "range bounds must be `int`", NULL, NULL);
                elem = ty_new(c->a, TY_INT);
            } else {
                Type *it = chk_expr(c, s->iter);
                if (it->kind == TY_LIST) elem = it->a ? it->a : ty_new(c->a, TY_ANY);
                else if (it->kind == TY_STR) elem = ty_new(c->a, TY_STR);
                else {
                    if (it->kind != TY_ERR)
                        ck_err(c, s->iter, "E3004", "type_mismatch",
                               arena_printf(c->a, "`for` expects a List, found `%s`",
                                            type_repr(c, it)),
                               NULL, NULL);
                    elem = ty_new(c->a, TY_ANY);
                }
            }
            scope_declare(c->a, c->scope, s->var, elem, 0, 0);
            c->loop_depth++;
            for (int i = 0; i < s->then_s->nstmts; i++)
                chk_stmt(c, s->then_s->stmts[i]);
            c->loop_depth--;
            c->scope = outer;
            break;
        }
        case ST_MATCH: {
            Type *subj = chk_expr(c, s->subject);
            for (int i = 0; i < s->narms; i++) {
                Scope *outer = c->scope;
                c->scope = scope_new(c->a, outer);
                for (int k = 0; k < s->arms[i].npats; k++) {
                    Pat *pt = &s->arms[i].pats[k];
                    if (pt->kind == 5 || pt->kind == 6) {
                        if (subj->kind != TY_RESULT && subj->kind != TY_ERR)
                            ck_err_at(c, s->arms[i].line, 1, "E3023",
                                      "pattern_type_mismatch",
                                      "`ok`/`err` patterns require a `Result<T>`", NULL,
                                      NULL, NULL);
                        if (pt->bind)
                            scope_declare(c->a, c->scope, pt->bind,
                                          pt->kind == 6
                                              ? ty_new(c->a, TY_STR)
                                              : (subj->a ? subj->a
                                                         : ty_new(c->a, TY_ANY)),
                                          0, 0);
                    } else if (pt->kind == 7) {
                        if (subj->kind != TY_OPTION && subj->kind != TY_ERR)
                            ck_err_at(c, s->arms[i].line, 1, "E3023",
                                      "pattern_type_mismatch",
                                      "`some` pattern requires an `Option<T>`", NULL,
                                      NULL, NULL);
                        if (pt->bind)
                            scope_declare(c->a, c->scope, pt->bind,
                                          subj->a ? subj->a : ty_new(c->a, TY_ANY), 0,
                                          0);
                    } else if (pt->kind == 9) {
                        scope_declare(c->a, c->scope, pt->bind, subj, 0, 0);
                    }
                }
                for (int k = 0; k < s->arms[i].body->nstmts; k++)
                    chk_stmt(c, s->arms[i].body->stmts[k]);
                c->scope = outer;
            }
            break;
        }
        case ST_RETURN: {
            Type *ret = s->ret ? chk_expr(c, s->ret) : NULL;
            if (c->fn) {
                Type *want = c->fn->ret ? c->fn->ret : ty_new(c->a, TY_VOID);
                if (want->kind == TY_VOID && s->ret)
                    ck_err(c, s->ret, "E3024", "type_mismatch",
                           arena_printf(c->a,
                                        "`%s` returns `void` but `return` has a value",
                                        c->fn->name),
                           "remove the value", c->fn->name);
                else if (want->kind != TY_VOID && !s->ret)
                    ck_err_at(c, s->line, s->col, "E3025", "missing_value",
                              arena_printf(c->a, "`%s` must return `%s`", c->fn->name,
                                           type_repr(c, want)),
                              NULL, c->fn->name, NULL);
                else if (ret && !assignable(want, ret))
                    ck_err(c, s->ret, "E3004", "type_mismatch",
                           arena_printf(c->a, "`%s` returns `%s`, found `%s`",
                                        c->fn->name, type_repr(c, want),
                                        type_repr(c, ret)),
                           NULL, c->fn->name);
                else if (ret)
                    dyn_impl_ok(c, want, ret, s->ret);
            }
            break;
        }
        case ST_BREAK:
        case ST_CONTINUE:
            if (c->loop_depth == 0)
                ck_err_at(c, s->line, s->col, "E3026", "bad_control_flow",
                          "`break`/`continue` outside of a loop", NULL, NULL, NULL);
            break;
        case ST_BLOCK: {
            Scope *outer = c->scope;
            c->scope = scope_new(c->a, outer);
            for (int i = 0; i < s->nstmts; i++) chk_stmt(c, s->stmts[i]);
            c->scope = outer;
            break;
        }
    }
}

/* ------------------------------------------------------------- program --- */
static void check_struct_recursion(Ck *c, StructDecl *s, StructDecl **stack,
                                   int depth) {
    for (int i = 0; i < depth; i++)
        if (stack[i] == s) return;
    if (depth >= 32) return;
    stack[depth] = s;
    for (int f = 0; f < s->nfields; f++) {
        Type *ft = s->fields[f].ty;
        if (ft && ft->kind == TY_STRUCT && ft->st) {
            if (ft->st == s)
                ck_err_at(c, s->fields[f].line, 1, "E3027", "recursive_value_type",
                          arena_printf(c->a,
                                       "struct `%s` cannot contain itself by value; "
                                       "use `List<%s>`",
                                       s->name, s->name),
                          NULL, s->name, NULL);
            else
                check_struct_recursion(c, ft->st, stack, depth + 1);
        }
    }
}

void check_program(Arena *a, Diags *d, Program *p) {
    Ck c;
    memset(&c, 0, sizeof c);
    c.a = a;
    c.d = d;
    c.p = p;

    for (int i = 0; i < p->nconsts; i++) {
        ConstDecl *k = p->consts[i];
        k->ty = chk_type(&c, k->ty, k->line, 1);
        Type *init = chk_expr(&c, k->init);
        if (!assignable(k->ty, init))
            ck_err_at(&c, k->line, 1, "E3004", "type_mismatch",
                      arena_printf(a,
                                   "constant `%s` is `%s` but initialised with `%s`",
                                   k->name, type_repr(&c, k->ty), type_repr(&c, init)),
                      NULL, k->name, NULL);
        if (k->init && k->init->kind == EX_INT) {
            k->is_const_int = 1;
            k->ival = k->init->ival;
        } else if (k->init && k->init->kind == EX_UNARY && k->init->op &&
                   !strcmp(k->init->op, "-") && k->init->lhs->kind == EX_INT) {
            k->is_const_int = 1;
            k->ival = -k->init->lhs->ival;
        } else if (k->init && k->init->kind == EX_FLOAT) {
            k->is_const_float = 1;
            k->fval = k->init->fval;
        }
    }

    for (int i = 0; i < p->nstructs; i++) {
        StructDecl *s = p->structs[i];
        for (int f = 0; f < s->nfields; f++)
            s->fields[f].ty = chk_type(&c, s->fields[f].ty, s->fields[f].line, 1);
    }
    for (int i = 0; i < p->nstructs; i++) {
        StructDecl *s = p->structs[i];
        for (int f = 0; f < s->nfields; f++) {
            if (!s->fields[f].def) continue;
            Type *dt = chk_expr(&c, s->fields[f].def);
            if (!assignable(s->fields[f].ty, dt))
                ck_err_at(&c, s->fields[f].line, 1, "E3004", "type_mismatch",
                          arena_printf(a, "default of `%s` is `%s`, expected `%s`",
                                       s->fields[f].name, type_repr(&c, dt),
                                       type_repr(&c, s->fields[f].ty)),
                          NULL, s->fields[f].name, NULL);
        }
        StructDecl *stack[32];
        check_struct_recursion(&c, s, stack, 0);
    }
    for (int i = 0; i < p->nstructs; i++) {
        StructDecl *s = p->structs[i];
        c.scope = scope_new(a, NULL);
        for (int f = 0; f < s->nfields; f++)
            scope_declare(a, c.scope, s->fields[f].name, s->fields[f].ty, 1, 0);
        for (int k = 0; k < s->ninvs; k++) {
            Type *it = chk_expr(&c, s->invs[k]);
            if (it->kind != TY_BOOL && it->kind != TY_ERR)
                ck_err(&c, s->invs[k], "E2005", "contract_type_error",
                       arena_printf(a, "invariant of `%s` must be `bool`", s->name), NULL,
                       s->name);
        }
        c.scope = NULL;
    }

    for (int i = 0; i < p->ntraits; i++) {
        TraitDecl *tr = p->traits[i];
        for (int k = 0; k < tr->nmethods; k++) {
            FnDecl *m = tr->methods[k];
            for (int j = 0; j < m->nparams; j++) {
                if (m->params[j].is_self)
                    m->params[j].ty = ty_new(a, TY_DYN), m->params[j].ty->name = tr->name,
                    m->params[j].ty->tr = tr;
                else
                    m->params[j].ty = chk_type(&c, m->params[j].ty, m->params[j].line, 1);
            }
            m->ret = chk_type(&c, m->ret, m->line, m->col);
        }
    }
    for (int i = 0; i < p->nimpls; i++) {
        ImplDecl *im = p->impls[i];
        im->tr = find_trait(p, im->trait_name);
        im->st = find_struct(p, im->type_name);
        if (!im->tr)
            ck_err_at(&c, im->line, im->col, "E3002", "unknown_type",
                      arena_printf(a, "unknown trait `%s`", im->trait_name), NULL,
                      im->trait_name, NULL);
        if (!im->st)
            ck_err_at(&c, im->line, im->col, "E3002", "unknown_type",
                      arena_printf(a, "unknown type `%s`", im->type_name), NULL,
                      im->type_name, NULL);
        if (im->tr) {
            for (int t = 0; t < im->tr->nmethods; t++) {
                FnDecl *want = im->tr->methods[t];
                int found = 0;
                for (int k = 0; k < im->nmethods; k++)
                    if (!strcmp(im->methods[k]->name, want->name)) found = 1;
                if (!found)
                    ck_err_at(&c, im->line, im->col, "E3006", "missing_method",
                              arena_printf(a, "`impl %s for %s` is missing `%s`",
                                           im->trait_name, im->type_name, want->name),
                              "implement every trait method", want->name, NULL);
            }
        }
        for (int k = 0; k < im->nmethods; k++) {
            FnDecl *m = im->methods[k];
            m->trait_name = im->trait_name;
            m->impl_type = im->type_name;
            m->cname = arena_printf(a, "%s__%s__%s", im->trait_name,
                                    im->type_name, m->name);
            for (int j = 0; j < m->nparams; j++)
                if (m->params[j].is_self)
                    m->params[j].ty = type_named(a, p, im->type_name);
            FnDecl *tm = find_trait_method(im->tr, m->name);
            if (!tm && im->tr)
                ck_err_at(&c, m->line, m->col, "E3006", "unknown_method",
                          arena_printf(a, "trait `%s` has no method `%s`",
                                       im->tr->name, m->name),
                          NULL, m->name, NULL);
            if (tm) {
                m->vtable_index = tm->vtable_index;
                int nr = m->nreqs + tm->nreqs;
                if (nr) {
                    Expr **r = (Expr **)arena_alloc(
                        a, sizeof(Expr *) * (size_t)nr);
                    memcpy(r, m->reqs, sizeof(Expr *) * (size_t)m->nreqs);
                    memcpy(r + m->nreqs, tm->reqs,
                           sizeof(Expr *) * (size_t)tm->nreqs);
                    m->reqs = r;
                    m->nreqs = nr;
                    m->inherited_reqs = tm->nreqs;
                }
                int ne = m->nens + tm->nens;
                if (ne) {
                    Expr **e = (Expr **)arena_alloc(
                        a, sizeof(Expr *) * (size_t)ne);
                    memcpy(e, m->ens, sizeof(Expr *) * (size_t)m->nens);
                    memcpy(e + m->nens, tm->ens,
                           sizeof(Expr *) * (size_t)tm->nens);
                    m->ens = e;
                    m->nens = ne;
                    m->inherited_ens = tm->nens;
                }
            }
        }
    }
    for (int i = 0; i < p->ntraits; i++)
        for (int k = 0; k < p->traits[i]->nmethods; k++)
            p->traits[i]->methods[k]->vtable_index = k;

    for (int i = 0; i < p->nfns; i++) {
        FnDecl *f = p->fns[i];
        for (int k = 0; k < f->nparams; k++)
            f->params[k].ty = chk_type(&c, f->params[k].ty, f->params[k].line, 1);
        f->ret = chk_type(&c, f->ret, f->line, f->col);
    }

    Scope *gscope = scope_new(a, NULL);
    for (int i = 0; i < p->nglobals; i++) {
        c.scope = gscope;
        chk_stmt(&c, p->globals[i]);
        Var *gv = scope_lookup_local(gscope, p->globals[i]->name);
        if (gv) gv->is_global = 1;
    }

    for (int i = 0; i < p->nfns; i++) {
        FnDecl *f = p->fns[i];
        c.fn = f;
        c.loop_depth = 0;
        c.scope = scope_new(a, gscope);
        for (int k = 0; k < f->nparams; k++)
            scope_declare(a, c.scope, f->params[k].name, f->params[k].ty, 0, 1);
        for (int k = 0; k < f->nreqs; k++) chk_expr(&c, f->reqs[k]);
        for (int k = 0; k < f->nens; k++) {
            Type *rt = f->ret;
            if (rt && (rt->kind == TY_RESULT || rt->kind == TY_OPTION) && rt->a)
                rt = rt->a;
            scope_declare(a, c.scope, "result", rt, 0, 0);
            chk_expr(&c, f->ens[k]);
        }
        if (f->body)
            for (int k = 0; k < f->body->nstmts; k++)
                chk_stmt(&c, f->body->stmts[k]);
        if (f->body && f->ret && f->ret->kind != TY_VOID && !stmt_returns(f->body)) {
            f->returns_on_all_paths = 0;
            ck_err_at(&c, f->line, f->col, "E3010", "missing_return",
                      arena_printf(a,
                                   "`%s` returns `%s` but a path reaches the end "
                                   "without `return`",
                                   f->name, type_repr(&c, f->ret)),
                      "add a `return` on every path", f->name, NULL);
        } else {
            f->returns_on_all_paths = 1;
        }
        verify_contracts(&c, f);
        c.scope = NULL;
    }
    for (int i = 0; i < p->ntests; i++) {
        TestDecl *t = p->tests[i];
        c.fn = NULL;
        c.loop_depth = 0;
        c.scope = scope_new(a, gscope);
        if (t->body)
            for (int k = 0; k < t->body->nstmts; k++)
                chk_stmt(&c, t->body->stmts[k]);
        c.scope = NULL;
    }
    c.fn = NULL;
}
