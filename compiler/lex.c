/* lex.c — Lyn lexer. */
#include "lyn.h"

#include <ctype.h>

typedef struct {
    const char *word;
    TokKind k;
} Kw;

static const Kw KEYWORDS[] = {
    {"fn", TK_FN},         {"let", TK_LET},           {"mut", TK_MUT},
    {"if", TK_IF},         {"else", TK_ELSE},         {"while", TK_WHILE},
    {"for", TK_FOR},       {"in", TK_IN},             {"match", TK_MATCH},
    {"return", TK_RETURN}, {"break", TK_BREAK},       {"continue", TK_CONTINUE},
    {"struct", TK_STRUCT}, {"const", TK_CONST},       {"import", TK_IMPORT},
    {"requires", TK_REQUIRES}, {"ensures", TK_ENSURES},
    {"invariant", TK_INVARIANT}, {"true", TK_TRUE},   {"false", TK_FALSE},
    {"none", TK_NONE},     {"extern", TK_EXTERN},     {"null", TK_NULL},       {"as", TK_AS},
    {"test", TK_TEST},     {"trait", TK_TRAIT},     {"impl", TK_IMPL},
    {"dyn", TK_DYN},       {NULL, TK_EOF}};

void lexer_init(Lexer *lx, Arena *a, Diags *d, const char *path,
                const char *src, size_t len, int line, int col) {
    lx->a = a;
    lx->d = d;
    lx->src = src;
    lx->len = len;
    lx->pos = 0;
    lx->line = line;
    lx->col = col;
    lx->path = path;
}

static int peek(Lexer *lx, size_t off) {
    if (lx->pos + off >= lx->len) return -1;
    return (unsigned char)lx->src[lx->pos + off];
}

static int advance(Lexer *lx) {
    if (lx->pos >= lx->len) return -1;
    int c = (unsigned char)lx->src[lx->pos++];
    if (c == '\n') {
        lx->line++;
        lx->col = 1;
    } else {
        lx->col++;
    }
    return c;
}

static Token mk(Lexer *lx, TokKind k, int line, int col) {
    Token t;
    memset(&t, 0, sizeof t);
    t.k = k;
    t.line = line;
    t.col = col;
    (void)lx;
    return t;
}

static void skip_ws(Lexer *lx) {
    for (;;) {
        int c = peek(lx, 0);
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            advance(lx);
            continue;
        }
        if (c == '/' && peek(lx, 1) == '/') {
            while (peek(lx, 0) != -1 && peek(lx, 0) != '\n') advance(lx);
            continue;
        }
        if (c == '/' && peek(lx, 1) == '*') {
            int sl = lx->line, sc = lx->col;
            advance(lx);
            advance(lx);
            for (;;) {
                if (peek(lx, 0) == -1) {
                    diag_add(lx->d, "E1002", "unterminated_comment", 1, sl, sc,
                             sl, sc, "unterminated block comment", NULL, NULL,
                             NULL);
                    return;
                }
                if (peek(lx, 0) == '*' && peek(lx, 1) == '/') {
                    advance(lx);
                    advance(lx);
                    break;
                }
                advance(lx);
            }
            continue;
        }
        break;
    }
}

static Token lex_string(Lexer *lx, int line, int col, int raw, int hashes) {
    Token t = mk(lx, raw ? TK_RAWSTR : TK_STR, line, col);
    size_t start = lx->pos;
    if (raw) {
        for (;;) {
            if (peek(lx, 0) == -1) break;
            if (peek(lx, 0) == '"') {
                int ok = 1;
                for (int i = 0; i < hashes; i++)
                    if (peek(lx, (size_t)(1 + i)) != '#') ok = 0;
                if (ok) break;
            }
            advance(lx);
        }
        t.s = arena_strndup(lx->a, lx->src + start, lx->pos - start);
        if (peek(lx, 0) == '"') {
            advance(lx);
            for (int i = 0; i < hashes; i++) advance(lx);
        }
        return t;
    }
    for (;;) {
        int c = peek(lx, 0);
        if (c == -1) {
            diag_add(lx->d, "E1003", "unterminated_string", 1, line, col, line,
                     col, "unterminated string literal", NULL, NULL, NULL);
            break;
        }
        if (c == '\\') {
            advance(lx);
            if (peek(lx, 0) != -1) advance(lx);
            continue;
        }
        if (c == '"') break;
        advance(lx);
    }
    t.s = arena_strndup(lx->a, lx->src + start, lx->pos - start);
    if (peek(lx, 0) == '"') advance(lx);
    return t;
}

Token lex_next(Lexer *lx) {
    skip_ws(lx);
    int line = lx->line, col = lx->col;
    int c = peek(lx, 0);
    if (c == -1) return mk(lx, TK_EOF, line, col);

    if (isalpha(c) || c == '_') {
        size_t start = lx->pos;
        while (isalnum(peek(lx, 0)) || peek(lx, 0) == '_') advance(lx);
        const char *word = arena_strndup(lx->a, lx->src + start, lx->pos - start);
        for (int i = 0; KEYWORDS[i].word; i++) {
            if (strcmp(KEYWORDS[i].word, word) == 0) {
                Token t = mk(lx, KEYWORDS[i].k, line, col);
                t.s = word;
                return t;
            }
        }
        if (strcmp(word, "r") == 0 && (peek(lx, 0) == '"' || peek(lx, 0) == '#')) {
            int hashes = 0;
            while (peek(lx, 0) == '#') {
                hashes++;
                advance(lx);
            }
            if (peek(lx, 0) == '"') {
                advance(lx);
                return lex_string(lx, line, col, 1, hashes);
            }
            diag_add(lx->d, "E1004", "bad_raw_string", 1, line, col, line, col,
                     "raw string prefix `r` must be followed by \" or #\"", NULL,
                     NULL, NULL);
        }
        Token t = mk(lx, TK_IDENT, line, col);
        t.s = word;
        return t;
    }

    if (isdigit(c)) {
        size_t start = lx->pos;
        int is_float = 0;
        if (c == '0' && (peek(lx, 1) == 'x' || peek(lx, 1) == 'X')) {
            advance(lx);
            advance(lx);
            while (isxdigit(peek(lx, 0)) || peek(lx, 0) == '_') advance(lx);
            const char *txt = arena_strndup(lx->a, lx->src + start, lx->pos - start);
            char *clean = arena_alloc(lx->a, strlen(txt) + 1);
            size_t n = 0;
            for (size_t i = 2; txt[i]; i++)
                if (txt[i] != '_') clean[n++] = txt[i];
            Token t = mk(lx, TK_INT, line, col);
            t.i = (int64_t)strtoull(clean, NULL, 16);
            return t;
        }
        if (c == '0' && (peek(lx, 1) == 'b' || peek(lx, 1) == 'B')) {
            advance(lx);
            advance(lx);
            int64_t v = 0;
            while (peek(lx, 0) == '0' || peek(lx, 0) == '1' || peek(lx, 0) == '_') {
                int d = advance(lx);
                if (d == '0' || d == '1') v = v * 2 + (d - '0');
            }
            Token t = mk(lx, TK_INT, line, col);
            t.i = v;
            return t;
        }
        while (isdigit(peek(lx, 0)) || peek(lx, 0) == '_') advance(lx);
        if (peek(lx, 0) == '.' && peek(lx, 1) != '.') {
            is_float = 1;
            advance(lx);
            while (isdigit(peek(lx, 0)) || peek(lx, 0) == '_') advance(lx);
        }
        if (peek(lx, 0) == 'e' || peek(lx, 0) == 'E') {
            is_float = 1;
            advance(lx);
            if (peek(lx, 0) == '+' || peek(lx, 0) == '-') advance(lx);
            while (isdigit(peek(lx, 0))) advance(lx);
        }
        const char *txt = arena_strndup(lx->a, lx->src + start, lx->pos - start);
        char *clean = arena_alloc(lx->a, strlen(txt) + 1);
        size_t n = 0;
        for (size_t i = 0; txt[i]; i++)
            if (txt[i] != '_') clean[n++] = txt[i];
        Token t = mk(lx, is_float ? TK_FLOAT : TK_INT, line, col);
        if (is_float) t.f = strtod(clean, NULL);
        else t.i = (int64_t)strtoll(clean, NULL, 10);
        return t;
    }

    if (c == '"') {
        advance(lx);
        return lex_string(lx, line, col, 0, 0);
    }

#define OP2(a, b, kind)                                                        \
    if (c == (a) && peek(lx, 1) == (b)) {                                      \
        advance(lx);                                                           \
        advance(lx);                                                           \
        return mk(lx, kind, line, col);                                        \
    }
#define OP1(ch, kind)                                                          \
    if (c == (ch)) {                                                           \
        advance(lx);                                                           \
        return mk(lx, kind, line, col);                                        \
    }

    OP2('|', '>', TK_PIPEGT)
    OP2('=', '=', TK_EQ)
    OP2('!', '=', TK_NE)
    OP2('<', '=', TK_LE)
    OP2('>', '=', TK_GE)
    OP2('&', '&', TK_AND)
    OP2('|', '|', TK_OR)
    OP2('=', '>', TK_FATARROW)
    OP2('-', '>', TK_ARROW)
    OP2('.', '.', TK_DOTDOT)
    OP2('+', '=', TK_PLUSEQ)
    OP2('-', '=', TK_MINUSEQ)
    OP2('*', '=', TK_STAREQ)
    OP2('/', '=', TK_SLASHEQ)

    OP1('(', TK_LPAREN)
    OP1(')', TK_RPAREN)
    OP1('{', TK_LBRACE)
    OP1('}', TK_RBRACE)
    OP1('[', TK_LBRACKET)
    OP1(']', TK_RBRACKET)
    OP1(',', TK_COMMA)
    OP1(':', TK_COLON)
    OP1(';', TK_SEMI)
    OP1('.', TK_DOT)
    OP1('|', TK_PIPE)
    OP1('?', TK_QUESTION)
    OP1('+', TK_PLUS)
    OP1('-', TK_MINUS)
    OP1('*', TK_STAR)
    OP1('/', TK_SLASH)
    OP1('%', TK_PERCENT)
    OP1('=', TK_ASSIGN)
    OP1('<', TK_LT)
    OP1('>', TK_GT)
    OP1('!', TK_NOT)
    OP1('@', TK_AT)
    OP1('#', TK_HASH)

    advance(lx);
    char msg[64];
    snprintf(msg, sizeof msg, "unexpected character `%c` (0x%02x)", c, c);
    diag_add(lx->d, "E1001", "unexpected_character", 1, line, col, line, col + 1,
             arena_strdup(lx->a, msg), NULL, NULL, NULL);
    return mk(lx, TK_EOF, line, col);
}

const char *tok_kind_name(TokKind k) {
    switch (k) {
        case TK_EOF: return "end of file";
        case TK_IDENT: return "identifier";
        case TK_INT: return "integer";
        case TK_FLOAT: return "float";
        case TK_STR: return "string";
        case TK_RAWSTR: return "raw string";
        case TK_FN: return "`fn`";
        case TK_LET: return "`let`";
        case TK_MUT: return "`mut`";
        case TK_IF: return "`if`";
        case TK_ELSE: return "`else`";
        case TK_WHILE: return "`while`";
        case TK_FOR: return "`for`";
        case TK_IN: return "`in`";
        case TK_MATCH: return "`match`";
        case TK_RETURN: return "`return`";
        case TK_STRUCT: return "`struct`";
        case TK_CONST: return "`const`";
        case TK_IMPORT: return "`import`";
        case TK_REQUIRES: return "`requires`";
        case TK_ENSURES: return "`ensures`";
        case TK_INVARIANT: return "`invariant`";
        case TK_TEST: return "`test`";
        case TK_LPAREN: return "`(`";
        case TK_RPAREN: return "`)`";
        case TK_LBRACE: return "`{`";
        case TK_RBRACE: return "`}`";
        case TK_LBRACKET: return "`[`";
        case TK_RBRACKET: return "`]`";
        case TK_COMMA: return "`,`";
        case TK_COLON: return "`:`";
        case TK_SEMI: return "`;`";
        case TK_DOT: return "`.`";
        case TK_DOTDOT: return "`..`";
        case TK_ARROW: return "`->`";
        case TK_FATARROW: return "`=>`";
        case TK_PIPE: return "`|`";
        case TK_PIPEGT: return "`|>`";
        case TK_ASSIGN: return "`=`";
        default: return "token";
    }
}
