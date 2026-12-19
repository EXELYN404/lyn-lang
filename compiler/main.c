/* main.c — the `lyn` command line driver. */
#include "lyn.h"

#include <errno.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern const int lyn_rt_count;
extern const char *const lyn_rt_names[];
extern const char *const lyn_rt_texts[];

static void usage(void) {
    printf("lyn %s — contract-verified compiled language for AI agents\n\n",
           LYN_VERSION);
    printf("usage:\n");
    printf("  lyn init <project>            scaffold lyn.toml, src/main.lyn, AGENTS.md\n");
    printf("  lyn run <file.lyn> [-- args]  compile and execute\n");
    printf("  lyn build <file.lyn> [-o out] [--release] [--asan]\n");
    printf("  lyn verify <file.lyn> [--ai-json]\n");
    printf("  lyn fmt <file.lyn> [--check]  deterministic formatter\n");
    printf("  lyn doc --ai                  compact reference for LLM agents\n");
    printf("  lyn version\n");
}

/* ------------------------------------------------------------- helpers --- */
static int mkdir_p(const char *path) {
    char tmp[1024];
    snprintf(tmp, sizeof tmp, "%s", path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p != '/') continue;
        *p = 0;
        if (mkdir(tmp, 0755) != 0 && errno != EEXIST) return -1;
        *p = '/';
    }
    if (mkdir(tmp, 0755) != 0 && errno != EEXIST) return -1;
    return 0;
}

static const char *cache_root(void) {
    const char *x = getenv("LYN_CACHE_DIR");
    if (x && *x) return x;
    static char buf[512];
    const char *home = getenv("HOME");
    if (home && *home) {
        snprintf(buf, sizeof buf, "%s/.cache/lyn", home);
    } else {
        snprintf(buf, sizeof buf, "/tmp/lyn-cache");
    }
    return buf;
}

static uint64_t rt_hash(void) {
    uint64_t h = 1469598103934665603ULL;
    for (int i = 0; i < lyn_rt_count; i++) {
        const char *s = lyn_rt_texts[i];
        for (; *s; s++) {
            h ^= (unsigned char)*s;
            h *= 1099511628211ULL;
        }
    }
    return h;
}

/* Writes the embedded runtime into dir, returns 0 on success. */
static int materialize_runtime(const char *dir) {
    for (int i = 0; i < lyn_rt_count; i++) {
        char path[1024];
        snprintf(path, sizeof path, "%s/%s", dir, lyn_rt_names[i]);
        if (write_file(path, lyn_rt_texts[i], strlen(lyn_rt_texts[i])) != 0) return -1;
    }
    return 0;
}

/* Compiles the runtime sources into .o files inside dir (cached). */
static int build_runtime_objects(const char *dir, const char *cc, int asan,
                                 char *objs, size_t objcap) {
    const char *srcdir = getenv("LYN_RUNTIME_DIR");
    char cmd[8192];
    objs[0] = 0;
    for (int i = 0; i < lyn_rt_count; i++) {
        const char *name = lyn_rt_names[i];
        size_t n = strlen(name);
        if (n < 3 || strcmp(name + n - 2, ".c") != 0) continue;
        char src[1024], obj[1200];
        if (srcdir && *srcdir)
            snprintf(src, sizeof src, "%s/%s", srcdir, name);
        else
            snprintf(src, sizeof src, "%s/%s", dir, name);
        char base[256];
        snprintf(base, sizeof base, "%s", name);
        base[strlen(base) - 2] = 0;
        snprintf(obj, sizeof obj, "%s/%s%s.o", dir, base, asan ? "-asan" : "");
        struct stat st;
        if (stat(obj, &st) != 0) {
            snprintf(cmd, sizeof cmd,
                     "%s -std=c11 -D_GNU_SOURCE -O2 -w%s -I %s -c %s -o %s", cc,
                     asan ? " -fsanitize=address -g" : "", dir, src, obj);
            if (run_cmd((char *const[]){"/bin/sh", "-c", cmd, NULL}) != 0) return -1;
        }
        strncat(objs, " ", objcap - strlen(objs) - 1);
        strncat(objs, obj, objcap - strlen(objs) - 1);
    }
    return 0;
}

/* ------------------------------------------------------------- pipeline -- */
typedef struct {
    Program *prog;
    Diags diags;
    Arena arena;
    char *c_code;
} Compile;

static int compile_file(const char *path, Compile *out, int want_code) {
    memset(out, 0, sizeof *out);
    arena_init(&out->arena);
    diags_init(&out->diags, &out->arena);
    size_t len = 0;
    char *src = read_file(path, &len);
    if (!src) {
        fprintf(stderr, "lyn: cannot read `%s`\n", path);
        return 1;
    }
    out->prog = parse_program(&out->arena, &out->diags, path, src, len);
    free(src);
    if (out->diags.errors == 0) check_program(&out->arena, &out->diags, out->prog);
    if (want_code && out->diags.errors == 0)
        out->c_code = gen_program(&out->arena, out->prog, &out->diags);
    return out->diags.errors == 0 ? 0 : 2;
}

static int cmd_verify(const char *path, int ai_json) {
    Compile c;
    int rc = compile_file(path, &c, 0);
    if (ai_json) {
        diags_print_json(&c.diags, path, stdout);
    } else {
        diags_print_human(&c.diags, path);
        if (rc == 0)
            printf("lyn: verified %s — %d error(s), %d warning(s)\n", path,
                   c.diags.errors, c.diags.warnings);
    }
    return rc;
}

static int cmd_build(const char *path, const char *outpath, int release, int asan) {
    Compile c;
    int rc = compile_file(path, &c, 1);
    if (rc != 0) {
        diags_print_human(&c.diags, path);
        return rc;
    }
    char rt_dir[1024];
    snprintf(rt_dir, sizeof rt_dir, "%s/rt-%016llx", cache_root(),
             (unsigned long long)rt_hash());
    if (mkdir_p(rt_dir) != 0) {
        fprintf(stderr, "lyn: cannot create cache directory %s\n", rt_dir);
        return 1;
    }
    if (!getenv("LYN_RUNTIME_DIR") && materialize_runtime(rt_dir) != 0) {
        fprintf(stderr, "lyn: cannot write runtime sources\n");
        return 1;
    }
    const char *cc = getenv("LYN_CC");
    if (!cc || !*cc) cc = "cc";
    char objs[4096];
    if (build_runtime_objects(rt_dir, cc, asan, objs, sizeof objs) != 0) {
        fprintf(stderr, "lyn: runtime compilation failed\n");
        return 1;
    }
    char cpath[1200], out[1024];
    snprintf(cpath, sizeof cpath, "%s/gen-%d.c", rt_dir, (int)getpid());
    snprintf(out, sizeof out, "%s", outpath ? outpath : "a.out");
    if (write_file(cpath, c.c_code, strlen(c.c_code)) != 0) {
        fprintf(stderr, "lyn: cannot write generated C\n");
        return 1;
    }
    char cmd[8192];
    snprintf(cmd, sizeof cmd, "%s -std=c11 -D_GNU_SOURCE %s%s -I %s %s %s -o %s "
                              "-lpthread -lm",
             cc, release ? "-O2 -s " : "-O1 -g ", asan ? "-fsanitize=address -g " : "",
             rt_dir, cpath, objs, out);
    int brc = run_cmd((char *const[]){"/bin/sh", "-c", cmd, NULL});
    if (getenv("LYN_KEEP_C")) fprintf(stderr, "lyn: generated C kept at %s\n", cpath);
    else remove(cpath);
    if (brc != 0) {
        fprintf(stderr, "lyn: C compilation failed\n");
        return 1;
    }
    return 0;
}

static int cmd_run(const char *path, int argc, char **argv, int asan) {
    char out[1024];
    snprintf(out, sizeof out, "%s/lyn-run-%d", cache_root(), (int)getpid());
    char dir[1024];
    snprintf(dir, sizeof dir, "%s", cache_root());
    mkdir_p(dir);
    int rc = cmd_build(path, out, 0, asan);
    if (rc != 0) return rc;
    pid_t pid = fork();
    if (pid == 0) {
        const char *base = strrchr(path, '/');
        setenv("LYN_PROG_NAME", base ? base + 1 : path, 1);
        char **args = (char **)calloc((size_t)argc + 2, sizeof(char *));
        args[0] = out;
        for (int i = 0; i < argc; i++) args[i + 1] = argv[i];
        execv(out, args);
        _exit(127);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    remove(out);
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    return 1;
}

static int cmd_fmt(const char *path, int check_only) {
    Compile c;
    int rc = compile_file(path, &c, 0);
    if (rc != 0) {
        diags_print_human(&c.diags, path);
        return rc;
    }
    Buf out;
    buf_init(&out);
    fmt_program(&c.arena, c.prog, &out);
    if (check_only) {
        size_t len = 0;
        char *orig = read_file(path, &len);
        int same = orig && strlen(orig) == out.len && memcmp(orig, out.data, out.len) == 0;
        free(orig);
        if (!same) {
            fprintf(stderr, "lyn: %s is not formatted\n", path);
            buf_free(&out);
            return 1;
        }
        printf("lyn: %s is formatted\n", path);
        buf_free(&out);
        return 0;
    }
    write_file(path, out.data, out.len);
    printf("lyn: formatted %s\n", path);
    buf_free(&out);
    return 0;
}

/* ---------------------------------------------------------------- init --- */
static const char *INIT_MAIN =
    "import std.io\n"
    "\n"
    "fn main() -> int {\n"
    "    io.println(\"hello from Lyn\")\n"
    "    return 0\n"
    "}\n";

static const char *INIT_AGENTS =
    "# AGENTS.md — writing Lyn\n"
    "\n"
    "This project is written in **Lyn** (`.lyn`, compiler `lyn`). Lyn compiles to\n"
    "native binaries through C99. Write Lyn, never C.\n"
    "\n"
    "## Loop\n"
    "\n"
    "1. `lyn verify src/main.lyn --ai-json` — read `diagnostics[]`, fix, repeat\n"
    "   until `\"ok\": true`.\n"
    "2. `lyn run src/main.lyn` — compile and execute.\n"
    "3. `lyn build src/main.lyn -o app --release` — ship.\n"
    "\n"
    "## Syntax\n"
    "\n"
    "```lyn\n"
    "import std.io\n"
    "import std.json\n"
    "\n"
    "const LIMIT: int = 100\n"
    "\n"
    "struct Account {\n"
    "    owner: str\n"
    "    credits: int = 0\n"
    "    invariant credits >= 0\n"
    "}\n"
    "\n"
    "fn charge(balance: int, amount: int) -> Result<int>\n"
    "    requires amount > 0\n"
    "    requires balance >= amount\n"
    "    ensures result >= 0\n"
    "    ensures result == old(balance) - amount\n"
    "{\n"
    "    return ok(balance - amount)\n"
    "}\n"
    "\n"
    "fn main() -> int {\n"
    "    let mut acc = Account { owner: \"ada\" }\n"
    "    acc.credits = 50\n"
    "    match charge(acc.credits, 20) {\n"
    "        ok(left) => io.println(\"left {left}\")\n"
    "        err(e) => io.println(\"error: {e}\")\n"
    "    }\n"
    "    for i in 0..3 { io.println(\"i={i}\") }\n"
    "    return 0\n"
    "}\n"
    "```\n"
    "\n"
    "## Rules an agent must not break\n"
    "\n"
    "* Types: `int` `float` `str` `bool` `void` `List<T>` `Map<K,V>` `Option<T>`\n"
    "  `Result<T>` and structs. No implicit conversion except int -> float.\n"
    "* `let` is immutable; use `let mut` to assign. Fields and indexes are\n"
    "  assignable through any binding.\n"
    "* Strings are immutable and interpolate with `{expr}`; a literal brace is\n"
    "  `\\{`. Raw strings: `r#\"...\"#`.\n"
    "* `requires` guards the caller, `ensures` guards the callee and binds\n"
    "  `result`, `old(x)` snapshots a parameter at entry, `invariant` guards a\n"
    "  struct and is checked on construction and field assignment.\n"
    "* `?` propagates `Result`/`Option` and only works in a function returning\n"
    "  `Result<T>` / `Option<T>`.\n"
    "* Lambdas must annotate parameters and cannot capture locals.\n"
    "* Every path of a non-void function must `return`.\n"
    "* ARC is automatic: do not think about ownership, just never rely on\n"
    "  aliasing a value after its scope ends (you cannot express that anyway).\n"
    "\n"
    "## Diagnostics\n"
    "\n"
    "`lyn verify --ai-json` returns `{ok, errors, warnings, diagnostics[]}` where\n"
    "each diagnostic has `code`, `kind`, `message`, `line`, `col`, `hint` and\n"
    "sometimes `symbol`/`context`. Codes: `E1xxx` lexical/syntax, `E2xxx`\n"
    "contracts, `E3xxx` types. Runtime contract violations exit with code 3 and\n"
    "print `contract violation: requires ...`; set `LYN_AI_JSON=1` for JSON.\n"
    "\n"
    "## Std library\n"
    "\n"
    "`std.io` `std.fs` `std.json` `std.crypto` `std.db.sqlite` `std.net.http`\n"
    "`std.ai`. Run `lyn doc --ai` for exact signatures.\n";

static int cmd_init(const char *dir) {
    char path[1024];
    if (mkdir_p(dir) != 0) {
        fprintf(stderr, "lyn: cannot create %s\n", dir);
        return 1;
    }
    snprintf(path, sizeof path, "%s/lyn.toml", dir);
    const char *toml = "[package]\nname = \"app\"\nversion = \"0.1.0\"\n"
                       "authors = [\"EXELYN RESEARCH\"]\nlicense = \"Apache-2.0\"\n\n"
                       "[build]\nopt = \"O2\"\ncc = \"cc\"\n";
    write_file(path, toml, strlen(toml));
    char src[1024];
    snprintf(src, sizeof src, "%s/src", dir);
    mkdir_p(src);
    snprintf(path, sizeof path, "%s/src/main.lyn", dir);
    write_file(path, INIT_MAIN, strlen(INIT_MAIN));
    snprintf(path, sizeof path, "%s/AGENTS.md", dir);
    write_file(path, INIT_AGENTS, strlen(INIT_AGENTS));
    printf("lyn: created %s (lyn.toml, src/main.lyn, AGENTS.md)\n", dir);
    printf("next: lyn run %s/src/main.lyn\n", dir);
    return 0;
}

/* ----------------------------------------------------------------- doc --- */
static int cmd_doc(void) {
    printf("LYN %s — compact reference for LLM agents\n\n", LYN_VERSION);
    printf("TYPES      int float str bool void List<T> Map<K,V> Option<T> Result<T> Json Db\n");
    printf("           HttpServer HttpRequest HttpResponse + structs\n");
    printf("DECL       import std.io | const N: int = 1 | struct S { f: T = default  invariant expr }\n");
    printf("           fn f(a: T) -> U requires C ensures C { ... }\n");
    printf("STMT       let x = e | let mut x: T = e | x = e | x += e | if/else | while |\n");
    printf("           for v in list | for i in 0..n | match e { p => {..} } | return | break | continue\n");
    printf("EXPR       \"a {x} b\" | [1,2] | S { f: 1 } | f(a) | x.m(a) | x.f | x[i] |\n");
    printf("           -x | !b | a+b | a==b | a && b | data |> f(a) | |x: int| x*2 | r?\n");
    printf("CONTRACT   requires (caller)  ensures (callee, binds result)  old(x)  invariant\n");
    printf("CLI        lyn init P | lyn run F | lyn build F -o B --release | lyn verify F --ai-json | lyn fmt F\n\n");
    printf("std.io     io.print(v) io.println(v) io.eprintln(v) io.read_line()->Option<str>\n");
    printf("           io.args()->List<str> io.env(k)->Option<str> io.exit(n)\n");
    printf("std.fs     fs.read_text(p)->Result<str> fs.write_text(p,s)->Result<bool>\n");
    printf("           fs.append_text(p,s) fs.exists(p)->bool fs.remove(p) fs.list_dir(p) fs.mkdir(p)\n");
    printf("std.json   json.encode(v)->str json.decode(s)->Result<Json> json.parse_object(s)\n");
    printf("           json.get(v,k)->Option<str> json.get_int(v,k) json.get_bool(v,k)\n");
    printf("           json.get_str(v,k) json.get_list(v,k)->List<Json> json.object() json.list()\n");
    printf("           json.set(o,k,v) json.set_str(o,k,s) json.set_int(o,k,i) json.set_bool(o,k,b)\n");
    printf("           json.push(a,v) json.len(v) json.str(v) json.int(v) json.bool(v) json.kind(v)\n");
    printf("std.crypto crypto.sha256(s)->str crypto.hmac_sha256(k,m) crypto.random_hex(n)\n");
    printf("           crypto.random_token(n) crypto.uuid() crypto.constant_eq(a,b)\n");
    printf("std.db     db.open(p)->Result<Db> db.insert(db,t,doc)->str db.get(db,t,id)->Option<Json>\n");
    printf("           db.all(db,t) db.update(db,t,id,doc) db.delete(db,t,id) db.find(db,t,f,v)\n");
    printf("           db.count(db,t) db.exec(db,sql) db.query_json(db,sql) db.flush(db) db.close(db)\n");
    printf("std.net.http HttpServer.new(host,port) srv.get/post/put/delete(pattern,handler)\n");
    printf("           srv.static(prefix,dir) srv.listen()->Result<bool>\n");
    printf("           http.json(code,body) http.text http.html http.redirect http.sse(events)\n");
    printf("           req.method req.path req.body req.header(n) req.query(n) req.param(n)\n");
    printf("           HttpResponse.new() res.status(n) res.header(k,v) res.json(b) res.html(b)\n");
    printf("std.ai     ai.tool(name,desc,params) ai.call(name,args) ai.result(name,ok,out)\n");
    printf("           ai.validate_args(args,required) ai.extract_json(text) ai.repair(diag)\n");
    printf("BUILTINS   len(x) filter(l,f) map(l,f) reduce(l,init,f) sort_by(l,f) any/all(l,f)\n");
    printf("           sum(l) join(l,sep) range(a,b) ok(v) err(m) some(v) none() int/float/str/bool(x)\n");
    printf("METHODS    str: len upper lower trim replace split contains starts_with ends_with\n");
    printf("             index_of slice substr repeat char_at to_int to_float is_empty\n");
    printf("           List: push pop get set insert len clear clone slice reverse join filter\n");
    printf("             map sort_by for_each contains index_of is_empty\n");
    printf("           Map: set get get_or has delete len keys values is_empty\n");
    printf("           Option: is_some is_none unwrap unwrap_or\n");
    printf("           Result: is_ok is_err unwrap unwrap_or error\n");
    return 0;
}

/* ---------------------------------------------------------------- main --- */
int main(int argc, char **argv) {
    if (argc < 2) {
        usage();
        return 1;
    }
    const char *cmd = argv[1];
    if (!strcmp(cmd, "version") || !strcmp(cmd, "--version") || !strcmp(cmd, "-v")) {
        printf("lyn %s (C11, ARC, contract-verified)\n", LYN_VERSION);
        return 0;
    }
    if (!strcmp(cmd, "help") || !strcmp(cmd, "--help") || !strcmp(cmd, "-h")) {
        usage();
        return 0;
    }
    if (!strcmp(cmd, "doc")) return cmd_doc();
    if (!strcmp(cmd, "init")) {
        if (argc < 3) {
            fprintf(stderr, "lyn: init needs a project directory\n");
            return 1;
        }
        return cmd_init(argv[2]);
    }
    if (!strcmp(cmd, "verify")) {
        if (argc < 3) {
            fprintf(stderr, "lyn: verify needs a file\n");
            return 1;
        }
        int ai = 0;
        for (int i = 3; i < argc; i++)
            if (!strcmp(argv[i], "--ai-json")) ai = 1;
        return cmd_verify(argv[2], ai);
    }
    if (!strcmp(cmd, "build")) {
        if (argc < 3) {
            fprintf(stderr, "lyn: build needs a file\n");
            return 1;
        }
        const char *out = NULL;
        int release = 0, asan = 0;
        for (int i = 3; i < argc; i++) {
            if (!strcmp(argv[i], "-o") && i + 1 < argc) out = argv[++i];
            else if (!strcmp(argv[i], "--release")) release = 1;
            else if (!strcmp(argv[i], "--asan")) asan = 1;
        }
        return cmd_build(argv[2], out, release, asan);
    }
    if (!strcmp(cmd, "run")) {
        if (argc < 3) {
            fprintf(stderr, "lyn: run needs a file\n");
            return 1;
        }
        int sep = argc;
        int asan = 0;
        for (int i = 3; i < argc; i++) {
            if (!strcmp(argv[i], "--")) {
                sep = i;
                break;
            }
            if (!strcmp(argv[i], "--asan")) asan = 1;
        }
        int nargs = sep < argc ? argc - sep - 1 : 0;
        char **args = sep < argc ? &argv[sep + 1] : NULL;
        return cmd_run(argv[2], nargs, args, asan);
    }
    if (!strcmp(cmd, "fmt")) {
        if (argc < 3) {
            fprintf(stderr, "lyn: fmt needs a file\n");
            return 1;
        }
        int check = 0;
        for (int i = 3; i < argc; i++)
            if (!strcmp(argv[i], "--check")) check = 1;
        return cmd_fmt(argv[2], check);
    }
    fprintf(stderr, "lyn: unknown command `%s`\n\n", cmd);
    usage();
    return 1;
}
