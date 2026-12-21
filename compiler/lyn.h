/* lyn.h — shared definitions for the Lyn compiler (C11). */
#ifndef LYN_H
#define LYN_H

#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LYN_VERSION "1.3.0"

/* ------------------------------------------------------------- arena ---- */
typedef struct ArenaBlock {
    struct ArenaBlock *next;
    size_t used, cap;
    char *data;
} ArenaBlock;

typedef struct {
    ArenaBlock *head;
} Arena;

void arena_init(Arena *a);
void *arena_alloc(Arena *a, size_t n);
char *arena_strdup(Arena *a, const char *s);
char *arena_strndup(Arena *a, const char *s, size_t n);
char *arena_printf(Arena *a, const char *fmt, ...);
void arena_free(Arena *a);

/* --------------------------------------------------------------- buf ---- */
typedef struct {
    char *data;
    size_t len, cap;
} Buf;

void buf_init(Buf *b);
void buf_putc(Buf *b, char c);
void buf_puts(Buf *b, const char *s);
void buf_printf(Buf *b, const char *fmt, ...);
void buf_free(Buf *b);

/* -------------------------------------------------------- diagnostics ---- */
typedef struct {
    const char *code;
    const char *kind;
    const char *severity; /* "error" | "warning" */
    const char *message;
    const char *hint;
    const char *symbol;
    const char *context; /* raw JSON object or NULL */
    int line, col, end_line, end_col;
} Diag;

typedef struct {
    Diag *items;
    int n, cap;
    int errors, warnings;
    Arena *a;
} Diags;

void diags_init(Diags *d, Arena *a);
void diag_add(Diags *d, const char *code, const char *kind, int is_error,
              int line, int col, int end_line, int end_col, const char *message,
              const char *hint, const char *symbol, const char *context);
void diags_print_human(Diags *d, const char *path);
void diags_print_json(Diags *d, const char *path, FILE *out);

/* ------------------------------------------------------------- tokens ---- */
typedef enum {
    TK_EOF = 0,
    TK_IDENT,
    TK_INT,
    TK_FLOAT,
    TK_STR,
    TK_RAWSTR,
    /* keywords */
    TK_FN,
    TK_LET,
    TK_MUT,
    TK_IF,
    TK_ELSE,
    TK_WHILE,
    TK_FOR,
    TK_IN,
    TK_MATCH,
    TK_RETURN,
    TK_BREAK,
    TK_CONTINUE,
    TK_STRUCT,
    TK_CONST,
    TK_IMPORT,
    TK_REQUIRES,
    TK_ENSURES,
    TK_INVARIANT,
    TK_TRUE,
    TK_FALSE,
    TK_NONE,
    TK_EXTERN,
    TK_NULL,
    TK_AS,
    TK_TEST,
    TK_TRAIT,
    TK_IMPL,
    TK_DYN,
    /* punctuation */
    TK_LPAREN,
    TK_RPAREN,
    TK_LBRACE,
    TK_RBRACE,
    TK_LBRACKET,
    TK_RBRACKET,
    TK_COMMA,
    TK_COLON,
    TK_SEMI,
    TK_DOT,
    TK_DOTDOT,
    TK_ARROW,
    TK_FATARROW,
    TK_PIPE,
    TK_PIPEGT,
    TK_QUESTION,
    TK_PLUS,
    TK_MINUS,
    TK_STAR,
    TK_SLASH,
    TK_PERCENT,
    TK_ASSIGN,
    TK_PLUSEQ,
    TK_MINUSEQ,
    TK_STAREQ,
    TK_SLASHEQ,
    TK_EQ,
    TK_NE,
    TK_LT,
    TK_LE,
    TK_GT,
    TK_GE,
    TK_AND,
    TK_OR,
    TK_NOT,
    TK_AT,
    TK_HASH
} TokKind;

typedef struct {
    TokKind k;
    const char *s; /* ident text / string body / raw string body */
    int64_t i;
    double f;
    int line, col;
} Token;

typedef struct {
    Arena *a;
    Diags *d;
    const char *src;
    size_t len, pos;
    int line, col;
    const char *path;
} Lexer;

void lexer_init(Lexer *lx, Arena *a, Diags *d, const char *path,
                const char *src, size_t len, int line, int col);
Token lex_next(Lexer *lx);
const char *tok_kind_name(TokKind k);

/* --------------------------------------------------------------- types --- */
typedef enum {
    TY_ERR = 0,
    TY_VOID,
    TY_INT,
    TY_FLOAT,
    TY_STR,
    TY_BOOL,
    TY_LIST,
    TY_MAP,
    TY_OPTION,
    TY_RESULT,
    TY_STRUCT,
    TY_JSON,
    TY_DB,
    TY_SERVER,
    TY_HTTPREQ,
    TY_HTTPRESP,
    TY_CHANNEL,
    TY_TASK,
    TY_FN,
    TY_MUTEX,
    TY_PROCESS,
    TY_REGEX,
    TY_WEBSOCKET,
    TY_CSTR,
    TY_PTR,
    TY_NULL,
    TY_ANY,
    TY_DYN
} TypeKind;

typedef struct TraitDecl TraitDecl;

typedef struct Type Type;
struct Type {
    TypeKind kind;
    Type *a, *b;
    Type **params;
    int nparams;
    const char *name;
    struct StructDecl *st;
    TraitDecl *tr;
    int is_generic;
    const char *generic_name;
};

/* ---------------------------------------------------------------- ast ---- */
typedef struct Expr Expr;
typedef struct Stmt Stmt;

typedef struct {
    const char *lit; /* literal segment (already unescaped) */
    Expr *e;         /* interpolation expression, or NULL */
} StrPart;

typedef struct Pat {
    int kind; /* 0 wild, 1 int, 2 str, 3 bool, 4 range, 5 ok, 6 err, 7 some,
                 8 none, 9 bind-only */
    int64_t i, i2;
    const char *s;
    int b;
    const char *bind;
} Pat;

typedef struct Arm {
    Pat *pats;
    int npats;
    Stmt *body;
    int line;
} Arm;

enum ExprKind {
    EX_INT,
    EX_FLOAT,
    EX_BOOL,
    EX_STR,
    EX_NULL,
    EX_INTERP,
    EX_IDENT,
    EX_BINARY,
    EX_UNARY,
    EX_CALL,
    EX_METHOD,
    EX_FIELD,
    EX_INDEX,
    EX_LIST,
    EX_STRUCTLIT,
    EX_LAMBDA,
    EX_PIPE,
    EX_IF,
    EX_MATCH,
    EX_ERROR
};

struct Expr {
    enum ExprKind kind;
    int line, col, end_col;
    Type *ty;
    /* literals */
    int64_t ival;
    double fval;
    int bval;
    StrPart *parts;
    int nparts;
    /* ident */
    const char *name;
    struct Var *var;
    /* operators / calls */
    const char *op;
    Expr *lhs, *rhs;
    Expr **args;
    int nargs;
    /* field / index */
    const char *field;
    /* list literal */
    /* struct literal */
    struct StructDecl *slit;
    const char **snames;
    Expr **svals;
    int nsvals;
    /* lambda */
    struct Param *lparams;
    int nlparams;
    Stmt *lbody;         /* block-bodied lambda, or NULL */
    const char **caps;   /* free variable names captured by value */
    Type **cap_tys;
    int ncaps;
    const char *lambda_fn; /* codegen: generated C function name */
    const char *cap_env;   /* codegen: temporary environment expression */
    /* if expression */
    Expr *cond;
    Stmt *then_block, *else_block;
    /* match expression (unused as expr) */
    Arm *arms;
    int narms;
    /* resolution */
    struct FnDecl *callee;
    int builtin;      /* codegen id for builtin calls, 0 = user fn */
    int is_builtin;   /* 1 when resolved to a std builtin */
    int owned;        /* cached: expression yields +1 reference */
    int proven;       /* SMT proved this division cannot trap */
    Type *generic;    /* explicit generic argument, e.g. chan<T> */
    const char *c_override; /* pre-materialised C expression (codegen) */
    struct FnDecl *trait_method; /* dynamic trait dispatch target */
};

enum StmtKind {
    ST_LET,
    ST_ASSIGN,
    ST_EXPR,
    ST_IF,
    ST_WHILE,
    ST_FOR,
    ST_MATCH,
    ST_RETURN,
    ST_BREAK,
    ST_CONTINUE,
    ST_BLOCK
};

struct Stmt {
    enum StmtKind kind;
    int line, col;
    /* let */
    const char *name;
    Type *ty;
    int ty_explicit;
    int mut;
    Expr *init;
    /* assign */
    Expr *target;
    const char *op;
    Expr *value;
    /* expr */
    Expr *expr;
    /* if/while */
    Expr *cond;
    Stmt *then_s, *else_s;
    /* for */
    const char *var;
    Expr *iter;
    Expr *lo, *hi;
    int is_range;
    /* match */
    Expr *subject;
    Arm *arms;
    int narms;
    /* return */
    Expr *ret;
    /* block */
    Stmt **stmts;
    int nstmts;
};

typedef struct Param {
    const char *name;
    Type *ty;
    int line;
    int is_self;
} Param;

typedef struct FieldDecl {
    const char *name;
    Type *ty;
    Expr *def;
    int line;
} FieldDecl;

typedef struct StructDecl {
    const char *name;
    FieldDecl *fields;
    int nfields;
    Expr **invs;
    int ninvs;
    int line, col;
    const char *path;
    const char *cname; /* optional package-namespaced C symbol */
} StructDecl;

typedef struct FnDecl {
    const char *name;
    Param *params;
    int nparams;
    Type *ret;
    Expr **reqs, **ens;
    int nreqs, nens;
    Stmt *body;
    int line, col;
    int is_extern;
    int returns_on_all_paths;
    int has_result_binding;
    const char *path;
    const char *cname; /* optional package-namespaced C symbol */
    int is_trait_sig;
    int is_impl;
    const char *trait_name;
    const char *impl_type;
    const char *type_param;
    const char *type_bound;
    int vtable_index;
    const char *wrapper;
    int is_cimport;
    int inherited_reqs;
    int inherited_ens;
} FnDecl;

typedef struct ConstDecl {
    const char *name;
    Type *ty;
    Expr *init;
    int64_t ival;
    double fval;
    int is_const_int;
    int is_const_float;
    int line, col;
    const char *path;
    const char *cname; /* optional package-namespaced C symbol */
    int is_cimport;
} ConstDecl;

typedef struct TestDecl {
    const char *name;
    Stmt *body;
    int line, col;
    const char *path;
} TestDecl;

typedef struct TraitDecl {
    const char *name;
    FnDecl **methods;
    int nmethods;
    int line, col;
    const char *path;
} TraitDecl;

typedef struct ImplDecl {
    const char *trait_name;
    const char *type_name;
    TraitDecl *tr;
    StructDecl *st;
    FnDecl **methods;
    int nmethods;
    int line, col;
    const char *path;
} ImplDecl;

typedef struct {
    FnDecl **fns;
    int nfns;
    StructDecl **structs;
    int nstructs;
    ConstDecl **consts;
    int nconsts;
    TestDecl **tests;
    int ntests;
    Stmt **globals;
    int nglobals;
    const char **imports;
    int nimports;
    const char **links;
    int nlinks;
    TraitDecl **traits;
    int ntraits;
    ImplDecl **impls;
    int nimpls;
    const char **cimports;
    int ncimports;
    const char *path;
    const char *pkg_prefix; /* set for content-addressed package modules */
} Program;

/* ---------------------------------------------------------- resolution --- */
typedef struct Var {
    const char *name;
    Type *ty;
    int mut;
    int is_param;
    int is_global;
} Var;

typedef struct Scope {
    struct Scope *parent;
    Var *vars;
    int n, cap;
} Scope;

Scope *scope_new(Arena *a, Scope *parent);
Var *scope_declare(Arena *a, Scope *s, const char *name, Type *ty, int mut,
                   int is_param);
Var *scope_lookup(Scope *s, const char *name);

typedef struct Ctx {
    Arena *a;
    Diags *d;
    Program *prog;
    Scope *scope;
    FnDecl *fn;
    int loop_depth;
} Ctx;

/* -------------------------------------------------------------- parser --- */
Program *parse_program(Arena *a, Diags *d, const char *path, const char *src,
                       size_t len);

/* ------------------------------------------------------------- checker --- */
void check_program(Arena *a, Diags *d, Program *p);
Type *type_named(Arena *a, Program *p, const char *name);
const char *type_name(Type *t);
int type_eq(Type *a, Type *b);
int type_is_ref(Type *t);
int type_tag(Type *t);
int type_is_num(Type *t);

/* --------------------------------------------------------------- codegen - */
char *gen_program(Arena *a, Program *p, Diags *d);
char *gen_program_test(Arena *a, Program *p, Diags *d, int fuzz_iterations);
int prove_program(Arena *a, Program *p, int ai_json);
int prove_program_to(Arena *a, Program *p, int ai_json, FILE *out);

/* ---------------------------------------------------------- integration -- */
void load_local_imports(Arena *a, Diags *d, Program *p);
void load_cimports(Arena *a, Diags *d, Program *p);
int lsp_run(void);

/* ------------------------------------------------------------- formatter - */
void fmt_program(Arena *a, Program *p, Buf *out);
void fmt_expr(Arena *a, Buf *out, Expr *e);

/* --------------------------------------------------------------- helpers - */
char *read_file(const char *path, size_t *len);
int write_file(const char *path, const char *data, size_t len);
int run_cmd(char *const argv[]);
extern int lyn_line_directives;
char *path_dirname(Arena *a, const char *path);

#endif /* LYN_H */
