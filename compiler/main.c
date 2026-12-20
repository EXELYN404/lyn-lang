/* main.c — the Lyn 1.0.1 `lyn` command line driver. */
#include "lyn.h"

#include <errno.h>
#include <limits.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

extern const int lyn_rt_count;
extern const char *const lyn_rt_names[];
extern const char *const lyn_rt_texts[];

static void usage(void) {
    printf("lyn %s — contract-verified compiled language for AI agents\n\n",
           LYN_VERSION);
    printf("usage:\n");
    printf("  lyn init <project>            scaffold lyn.toml, src/main.lyn, src/util.lyn, AGENTS.md\n");
    printf("  lyn run <file.lyn> [-- args]  compile and execute\n");
    printf("  lyn build <file.lyn> [-o out] [--release] [--asan] [--ubsan]\n");
    printf("  lyn verify <file.lyn> [--ai-json]\n");
    printf("  lyn fmt <file.lyn> [--check]  deterministic formatter\n");
    printf("  lyn doc [--ai]                reference for humans and LLM agents\n");
    printf("  lyn doctor                    check LYN_HOME, compiler and sanitizers\n");
    printf("  lyn version\n");
}

/* ------------------------------------------------------- installation --- */
static char g_home[PATH_MAX];
static char g_home_src[32];
static char g_runtime_dir[PATH_MAX];
static char g_std_dir[PATH_MAX];

static int is_dir(const char *p) {
    struct stat st;
    return p && *p && stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}

static int is_file(const char *p) {
    struct stat st;
    return p && *p && stat(p, &st) == 0 && S_ISREG(st.st_mode);
}

static void copy_path(char *dst, size_t cap, const char *src) {
    if (!cap) return;
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = 0;
}

static int exe_path(char *out, size_t cap) {
#ifdef __APPLE__
    uint32_t n = (uint32_t)cap;
    if (_NSGetExecutablePath(out, &n) != 0) return -1;
    return 0;
#else
    ssize_t n = readlink("/proc/self/exe", out, cap - 1);
    if (n <= 0) return -1;
    out[n] = 0;
    return 0;
#endif
}

static void resolve_lyn_home(void) {
    g_home[0] = g_home_src[0] = 0;
    const char *env = getenv("LYN_HOME");
    if (env && *env) {
        snprintf(g_home, sizeof g_home, "%s", env);
        snprintf(g_home_src, sizeof g_home_src, "LYN_HOME");
    } else {
        char exe[PATH_MAX], real[PATH_MAX];
        if (exe_path(exe, sizeof exe) == 0 && realpath(exe, real)) {
            char dir[PATH_MAX];
            snprintf(dir, sizeof dir, "%s", real);
            char *slash = strrchr(dir, '/');
            if (slash) *slash = 0;
            char cand[PATH_MAX + 32];
            snprintf(cand, sizeof cand, "%s/../share/lyn", dir);
            if (is_dir(cand)) {
                if (!realpath(cand, g_home))
                    copy_path(g_home, sizeof g_home, cand);
                snprintf(g_home_src, sizeof g_home_src, "executable");
            } else if (is_dir(dir)) {
                snprintf(g_home, sizeof g_home, "%s", dir);
                snprintf(g_home_src, sizeof g_home_src, "executable");
            }
        }
        if (!g_home[0] && is_dir("/usr/local/share/lyn")) {
            snprintf(g_home, sizeof g_home, "/usr/local/share/lyn");
            snprintf(g_home_src, sizeof g_home_src, "system");
        }
    }
    if (g_home[0]) {
        snprintf(g_runtime_dir, sizeof g_runtime_dir, "%s/runtime", g_home);
        if (!is_dir(g_runtime_dir)) g_runtime_dir[0] = 0;
        snprintf(g_std_dir, sizeof g_std_dir, "%s/std", g_home);
        if (!is_dir(g_std_dir)) g_std_dir[0] = 0;
    }
}

static int find_in_path(const char *name, char *out, size_t cap) {
    if (!name || !*name) return 0;
    if (strchr(name, '/')) {
        if (access(name, X_OK) == 0) {
            snprintf(out, cap, "%s", name);
            return 1;
        }
        return 0;
    }
    const char *path = getenv("PATH");
    if (!path) return 0;
    const char *p = path;
    while (*p) {
        const char *q = strchr(p, ':');
        size_t n = q ? (size_t)(q - p) : strlen(p);
        char cand[PATH_MAX];
        snprintf(cand, sizeof cand, "%.*s/%s", (int)n, p, name);
        if (access(cand, X_OK) == 0) {
            snprintf(out, cap, "%s", cand);
            return 1;
        }
        if (!q) break;
        p = q + 1;
    }
    return 0;
}

static int detect_cc(char *out, size_t cap) {
    const char *env = getenv("LYN_CC");
    if (env && *env && find_in_path(env, out, cap)) return 1;
    const char *cands[] = {"cc", "gcc", "clang", NULL};
    for (int i = 0; cands[i]; i++)
        if (find_in_path(cands[i], out, cap)) return 1;
    return 0;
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

static uint64_t hash_bytes(uint64_t h, const char *s, size_t n) {
    for (size_t i = 0; i < n; i++) {
        h ^= (unsigned char)s[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static uint64_t rt_hash(void) {
    uint64_t h = 1469598103934665603ULL;
    if (g_runtime_dir[0]) {
        for (int i = 0; i < lyn_rt_count; i++) {
            char path[PATH_MAX * 2];
            snprintf(path, sizeof path, "%s/%s", g_runtime_dir, lyn_rt_names[i]);
            size_t n = 0;
            char *data = read_file(path, &n);
            if (data) {
                h = hash_bytes(h, data, n);
                free(data);
            }
        }
        return h;
    }
    for (int i = 0; i < lyn_rt_count; i++)
        h = hash_bytes(h, lyn_rt_texts[i], strlen(lyn_rt_texts[i]));
    return h;
}

/* Writes the embedded runtime into dir, returns 0 on success. */
static int materialize_runtime(const char *dir) {
    for (int i = 0; i < lyn_rt_count; i++) {
        char path[PATH_MAX * 2];
        snprintf(path, sizeof path, "%s/%s", dir, lyn_rt_names[i]);
        if (write_file(path, lyn_rt_texts[i], strlen(lyn_rt_texts[i])) != 0) return -1;
    }
    return 0;
}

/* Compiles the runtime sources into .o files inside dir (cached). */
static int build_runtime_objects(const char *dir, const char *srcdir, const char *cc,
                                 int asan, int ubsan, char *objs, size_t objcap) {
    char cmd[PATH_MAX * 8];
    objs[0] = 0;
    for (int i = 0; i < lyn_rt_count; i++) {
        const char *name = lyn_rt_names[i];
        size_t n = strlen(name);
        if (n < 3 || strcmp(name + n - 2, ".c") != 0) continue;
        char src[PATH_MAX * 2], obj[PATH_MAX * 2];
        if (srcdir && *srcdir)
            snprintf(src, sizeof src, "%s/%s", srcdir, name);
        else
            snprintf(src, sizeof src, "%s/%s", dir, name);
        char base[256];
        snprintf(base, sizeof base, "%s", name);
        base[strlen(base) - 2] = 0;
        snprintf(obj, sizeof obj, "%s/%s%s.o", dir, base,
                 asan && ubsan ? "-asan-ubsan" : asan ? "-asan" : ubsan ? "-ubsan" : "");
        struct stat st;
        if (stat(obj, &st) != 0) {
            const char *san = asan && ubsan ? " -fsanitize=address,undefined -g"
                              : asan ? " -fsanitize=address -g"
                              : ubsan ? " -fsanitize=undefined -g" : "";
            snprintf(cmd, sizeof cmd,
                     "%s -std=c11 -D_GNU_SOURCE -O2 -w%s -I %s -c %s -o %s", cc,
                     san, dir, src, obj);
            if (getenv("LYN_DEBUG")) fprintf(stderr, "lyn: %s\n", cmd);
            if (run_cmd((char *const[]){"/bin/sh", "-c", cmd, NULL}) != 0) return -1;
        }
        size_t used = strlen(objs);
        size_t olen = strlen(obj);
        if (used + olen + 2 > objcap) return -1;
        if (used) objs[used++] = ' ';
        memcpy(objs + used, obj, olen + 1);
    }
    return 0;
}

/* ---------------------------------------------------------- modules ----- */
typedef struct {
    char *path;
    Program *prog;
} Mod;

typedef struct {
    Mod *items;
    int n, cap;
} Mods;

static int mod_find(Mods *m, const char *path) {
    for (int i = 0; i < m->n; i++)
        if (!strcmp(m->items[i].path, path)) return i;
    return -1;
}

static int mod_add(Mods *m, char *path, Program *prog) {
    if (m->n == m->cap) {
        m->cap = m->cap ? m->cap * 2 : 8;
        m->items = (Mod *)realloc(m->items, sizeof(Mod) * (size_t)m->cap);
    }
    m->items[m->n].path = path;
    m->items[m->n].prog = prog;
    return m->n++;
}

static int resolve_local_import(const char *importer, const char *name, char *out,
                                size_t cap) {
    if (!name || !*name) return 0;
    if (!strcmp(name, "std") || !strncmp(name, "std.", 4)) return 0;
    char dir[PATH_MAX];
    snprintf(dir, sizeof dir, "%s", importer);
    char *slash = strrchr(dir, '/');
    if (slash) *slash = 0;
    else snprintf(dir, sizeof dir, ".");
    char parent[PATH_MAX];
    snprintf(parent, sizeof parent, "%s", dir);
    slash = strrchr(parent, '/');
    if (slash) *slash = 0;
    else snprintf(parent, sizeof parent, ".");

    char dotted[PATH_MAX];
    snprintf(dotted, sizeof dotted, "%s", name);
    for (char *p = dotted; *p; p++)
        if (*p == '.') *p = '/';
    const char *base = strrchr(name, '.');
    base = base ? base + 1 : name;

    const char *bases[] = {dir, parent, ".", NULL};
    const char *cands[] = {name, dotted, base, NULL};
    for (int b = 0; bases[b]; b++) {
        for (int c = 0; cands[c]; c++) {
            char try1[PATH_MAX * 2], try2[PATH_MAX * 2], try3[PATH_MAX * 2];
            snprintf(try1, sizeof try1, "%s/%s.lyn", bases[b], cands[c]);
            snprintf(try2, sizeof try2, "%s/%s", bases[b], cands[c]);
            snprintf(try3, sizeof try3, "%s/src/%s.lyn", bases[b], cands[c]);
            if (is_file(try1)) {
                if (!realpath(try1, out))
                    copy_path(out, cap, try1);
                return 1;
            }
            if (is_file(try2)) {
                if (!realpath(try2, out))
                    copy_path(out, cap, try2);
                return 1;
            }
            if (is_file(try3)) {
                if (!realpath(try3, out))
                    copy_path(out, cap, try3);
                return 1;
            }
        }
    }
    return 0;
}

static void merge_program(Arena *a, Diags *d, Program *dst, Program *src) {
    for (int i = 0; i < src->nstructs; i++) {
        StructDecl *s = src->structs[i];
        int found = 0;
        for (int k = 0; k < dst->nstructs; k++)
            if (dst->structs[k] == s || !strcmp(dst->structs[k]->name, s->name)) {
                found = 1;
                break;
            }
        if (!found) {
            dst->structs = (StructDecl **)realloc(
                dst->structs, sizeof(StructDecl *) * (size_t)(dst->nstructs + 1));
            dst->structs[dst->nstructs++] = s;
        }
    }
    for (int i = 0; i < src->nconsts; i++) {
        ConstDecl *k = src->consts[i];
        int found = 0;
        for (int j = 0; j < dst->nconsts; j++)
            if (dst->consts[j] == k || !strcmp(dst->consts[j]->name, k->name)) {
                found = 1;
                break;
            }
        if (!found) {
            dst->consts = (ConstDecl **)realloc(
                dst->consts, sizeof(ConstDecl *) * (size_t)(dst->nconsts + 1));
            dst->consts[dst->nconsts++] = k;
        }
    }
    for (int i = 0; i < src->nfns; i++) {
        FnDecl *f = src->fns[i];
        int found = 0;
        for (int j = 0; j < dst->nfns; j++)
            if (dst->fns[j] == f || !strcmp(dst->fns[j]->name, f->name)) {
                found = 1;
                if (dst->fns[j] != f)
                    diag_add(d, "E3009", "duplicate_symbol", 1, f->line, f->col,
                             f->line, f->col,
                             arena_printf(a, "function `%s` is defined twice", f->name),
                             "rename one definition or remove the duplicate import",
                             f->name, NULL);
                break;
            }
        if (!found) {
            dst->fns = (FnDecl **)realloc(
                dst->fns, sizeof(FnDecl *) * (size_t)(dst->nfns + 1));
            dst->fns[dst->nfns++] = f;
        }
    }
    for (int i = 0; i < src->nglobals; i++) {
        Stmt *g = src->globals[i];
        int found = 0;
        for (int j = 0; j < dst->nglobals; j++)
            if (dst->globals[j] == g ||
                (dst->globals[j]->name && g->name &&
                 !strcmp(dst->globals[j]->name, g->name))) {
                found = 1;
                break;
            }
        if (!found) {
            dst->globals = (Stmt **)realloc(
                dst->globals, sizeof(Stmt *) * (size_t)(dst->nglobals + 1));
            dst->globals[dst->nglobals++] = g;
        }
    }
    for (int i = 0; i < src->nimports; i++) {
        int found = 0;
        for (int j = 0; j < dst->nimports; j++)
            if (!strcmp(dst->imports[j], src->imports[i])) {
                found = 1;
                break;
            }
        if (!found) {
            dst->imports = (const char **)realloc(
                dst->imports, sizeof(char *) * (size_t)(dst->nimports + 1));
            dst->imports[dst->nimports++] = src->imports[i];
        }
    }
}

static int load_one(Arena *a, Diags *d, Mods *mods, const char *path) {
    char canon[PATH_MAX];
    if (!realpath(path, canon)) copy_path(canon, sizeof canon, path);
    int idx = mod_find(mods, canon);
    if (idx >= 0) return idx;
    size_t len = 0;
    char *src = read_file(canon, &len);
    if (!src) {
        diag_add(d, "E1002", "import_not_found", 1, 0, 0, 0, 0,
                 arena_printf(a, "cannot read module `%s`", canon),
                 "check the import path", NULL, NULL);
        return -1;
    }
    Program *prog = parse_program(a, d, arena_strdup(a, canon), src, len);
    free(src);
    idx = mod_add(mods, arena_strdup(a, canon), prog);
    int nimp = prog->nimports;
    for (int i = 0; i < nimp; i++) {
        char child[PATH_MAX];
        if (!resolve_local_import(canon, prog->imports[i], child, sizeof child))
            continue;
        int ci = load_one(a, d, mods, child);
        if (ci >= 0) merge_program(a, d, prog, mods->items[ci].prog);
    }
    return idx;
}

static void load_local_imports(Arena *a, Diags *d, Program *prog) {
    Mods mods;
    memset(&mods, 0, sizeof mods);
    int nimp = prog->nimports;
    for (int i = 0; i < nimp; i++) {
        char path[PATH_MAX];
        if (!resolve_local_import(prog->path, prog->imports[i], path, sizeof path))
            continue;
        int idx = load_one(a, d, &mods, path);
        if (idx >= 0) merge_program(a, d, prog, mods.items[idx].prog);
    }
    free(mods.items);
}

/* ------------------------------------------------------------- pipeline -- */
typedef struct {
    Program *prog;
    Diags diags;
    Arena arena;
    char *c_code;
} Compile;

static int compile_file(const char *path, Compile *out, int want_code,
                        int with_imports) {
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
    if (with_imports && out->diags.errors == 0)
        load_local_imports(&out->arena, &out->diags, out->prog);
    if (out->diags.errors == 0) check_program(&out->arena, &out->diags, out->prog);
    if (want_code && out->diags.errors == 0)
        out->c_code = gen_program(&out->arena, out->prog, &out->diags);
    return out->diags.errors == 0 ? 0 : 2;
}

static int cmd_verify(const char *path, int ai_json) {
    Compile c;
    int rc = compile_file(path, &c, 0, 1);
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

static int cmd_build(const char *path, const char *outpath, int release, int asan,
                     int ubsan) {
    Compile c;
    int rc = compile_file(path, &c, 1, 1);
    if (rc != 0) {
        diags_print_human(&c.diags, path);
        return rc;
    }
    int has_main = 0;
    for (int i = 0; i < c.prog->nfns; i++)
        if (strcmp(c.prog->fns[i]->name, "main") == 0) has_main = 1;
    if (!has_main) {
        fprintf(stderr,
                "lyn: error[E1119]: build target has no `main` function\n"
                "  hint: add `fn main() -> int { return 0 }`\n");
        return 2;
    }
    char rt_dir[1024];
    snprintf(rt_dir, sizeof rt_dir, "%s/rt-%016llx", cache_root(),
             (unsigned long long)rt_hash());
    if (mkdir_p(rt_dir) != 0) {
        fprintf(stderr, "lyn: cannot create cache directory %s\n", rt_dir);
        return 1;
    }
    const char *srcdir = NULL;
    const char *env_rt = getenv("LYN_RUNTIME_DIR");
    if (env_rt && *env_rt) srcdir = env_rt;
    else if (g_runtime_dir[0]) srcdir = g_runtime_dir;
    if (!srcdir && materialize_runtime(rt_dir) != 0) {
        fprintf(stderr, "lyn: cannot write runtime sources\n");
        return 1;
    }
    char ccbuf[PATH_MAX];
    const char *cc = getenv("LYN_CC");
    if (!cc || !*cc) cc = detect_cc(ccbuf, sizeof ccbuf) ? ccbuf : "cc";
    char objs[4096];
    if (build_runtime_objects(rt_dir, srcdir, cc, asan, ubsan, objs, sizeof objs) != 0) {
        fprintf(stderr, "lyn: runtime compilation failed\n");
        return 1;
    }
    char cpath[PATH_MAX * 2], out[PATH_MAX * 2];
    snprintf(cpath, sizeof cpath, "%s/gen-%d.c", rt_dir, (int)getpid());
    snprintf(out, sizeof out, "%s", outpath ? outpath : "a.out");
    if (write_file(cpath, c.c_code, strlen(c.c_code)) != 0) {
        fprintf(stderr, "lyn: cannot write generated C\n");
        return 1;
    }
    char cmd[PATH_MAX * 8];
    const char *san = asan && ubsan ? "-fsanitize=address,undefined -g "
                      : asan ? "-fsanitize=address -g "
                      : ubsan ? "-fsanitize=undefined -g " : "";
    snprintf(cmd, sizeof cmd, "%s -std=c11 -D_GNU_SOURCE %s%s -I %s %s%s %s %s -o %s "
                              "-lpthread -lm",
             cc, release ? "-O2 -s " : "-O1 -g ", san,
             rt_dir, srcdir ? "-I " : "", srcdir ? srcdir : "", cpath, objs, out);
    if (getenv("LYN_DEBUG")) fprintf(stderr, "lyn link: %s\n", cmd);
    int brc = run_cmd((char *const[]){"/bin/sh", "-c", cmd, NULL});
    if (getenv("LYN_KEEP_C")) fprintf(stderr, "lyn: generated C kept at %s\n", cpath);
    else remove(cpath);
    if (brc != 0) {
        fprintf(stderr, "lyn: C compilation failed\n");
        return 1;
    }
    return 0;
}

static int cmd_run(const char *path, int argc, char **argv, int asan, int ubsan) {
    char out[1024];
    snprintf(out, sizeof out, "%s/lyn-run-%d", cache_root(), (int)getpid());
    char dir[1024];
    snprintf(dir, sizeof dir, "%s", cache_root());
    mkdir_p(dir);
    int rc = cmd_build(path, out, 0, asan, ubsan);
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
    int rc = compile_file(path, &c, 0, 0);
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
    "import util\n"
    "\n"
    "fn main() -> int {\n"
    "    io.println(greet(\"world\"))\n"
    "    return 0\n"
    "}\n";

static const char *INIT_UTIL =
    "// Local module. `import util` in main.lyn merges this file into the same\n"
    "// symbol namespace; split code across files without duplicate C symbols.\n"
    "fn greet(name: str) -> str {\n"
    "    return \"hello, \" + name + \" from Lyn\"\n"
    "}\n";

static const char *INIT_AGENTS =
    "# AGENTS.md — writing Lyn\n"
    "\n"
    "[![Lyn](https://raw.githubusercontent.com/Exelyn-Research/lyn-lang/main/assets/logo.svg)](https://github.com/Exelyn-Research/lyn-lang)\n"
    "\n"
    "Maintained by **Exelyn-Research** <research@exelyn.dev>.\n"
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
    "4. `lyn doctor` — confirm LYN_HOME, the C compiler and ASan.\n"
    "\n"
    "## Syntax\n"
    "\n"
    "```lyn\n"
    "import std.io\n"
    "import std.json\n"
    "import util              // local src/util.lyn, same namespace\n"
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
    "    let bonus = 7\n"
    "    let adjusted = map([1, 2, 3], |x: int| x + bonus)   // captures bonus\n"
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
    "* Lambdas annotate parameters and may capture outer locals by value; ARC\n"
    "  retains/releases the captured values. Use them with filter/map/reduce,\n"
    "  for_each, any/all, sort_by and HTTP route handlers.\n"
    "* Every path of a non-void function must `return`.\n"
    "* ARC is automatic: do not think about ownership, just never rely on\n"
    "  aliasing a value after its scope ends (you cannot express that anyway).\n"
    "\n"
    "## Modules\n"
    "\n"
    "`import util` loads `util.lyn` relative to the importing file (also tries\n"
    "`src/util.lyn` and dotted paths such as `import app.util`). All declarations\n"
    "share one namespace and are merged into a single C99 translation unit;\n"
    "duplicate names are rejected with `E3009`. `std.*` imports are builtins.\n"
    "\n"
    "## HTTP rate limiting\n"
    "\n"
    "`srv.rate_limit(\"/api/playground\", 30, 60)` installs a thread-safe token\n"
    "bucket for every path with that prefix. Rejected requests receive HTTP 429\n"
    "with `Retry-After: 1`.\n"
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
                       "authors = [\"Exelyn-Research\"]\nlicense = \"Apache-2.0\"\n\n"
                       "[build]\nopt = \"O2\"\ncc = \"cc\"\n";
    write_file(path, toml, strlen(toml));
    char src[1024];
    snprintf(src, sizeof src, "%s/src", dir);
    mkdir_p(src);
    snprintf(path, sizeof path, "%s/src/main.lyn", dir);
    write_file(path, INIT_MAIN, strlen(INIT_MAIN));
    snprintf(path, sizeof path, "%s/src/util.lyn", dir);
    write_file(path, INIT_UTIL, strlen(INIT_UTIL));
    snprintf(path, sizeof path, "%s/AGENTS.md", dir);
    write_file(path, INIT_AGENTS, strlen(INIT_AGENTS));
    printf("lyn: created %s (lyn.toml, src/main.lyn, src/util.lyn, AGENTS.md)\n",
           dir);
    printf("next: lyn run %s/src/main.lyn\n", dir);
    return 0;
}

/* ----------------------------------------------------------------- doc --- */
static int cmd_doc(int ai) {
    printf("LYN %s — %s reference\n\n", LYN_VERSION,
           ai ? "token-efficient AI agent" : "compact");
    printf("TYPES      int float str bool void List<T> Map<K,V> Option<T> Result<T> Json Db\n");
    printf("           HttpServer HttpRequest HttpResponse + structs\n");
    printf("DECL       import std.io | import util | const N: int = 1\n");
    printf("           struct S { f: T = default  invariant expr }\n");
    printf("           fn f(a: T) -> U requires C ensures C { ... }\n");
    printf("STMT       let x = e | let mut x: T = e | x = e | x += e | if/else | while |\n");
    printf("           for v in list | for i in 0..n | match e { p => {..} } | return | break | continue\n");
    printf("EXPR       \"a {x} b\" | [1,2] | S { f: 1 } | f(a) | x.m(a) | x.f | x[i] |\n");
    printf("           -x | !b | a+b | a==b | a && b | data |> f(a) | |x: int| x*2 | r?\n");
    printf("CLOSURE    lambdas annotate params and capture outer locals by value with ARC:\n");
    printf("           let bonus = 7  map(xs, |x: int| x + bonus)\n");
    printf("           route handlers: srv.get(\"/x\", |req: Request| http.text(200, \"ok\"))\n");
    printf("MODULES    import util -> util.lyn beside the file (or src/util.lyn, app.util)\n");
    printf("           declarations merge into one namespace; duplicate names -> E3009\n");
    printf("CONTRACT   requires (caller)  ensures (callee, binds result)  old(x)  invariant\n");
    printf("RATE       srv.rate_limit(prefix, max_requests, window_sec) -> 429 + Retry-After\n");
    printf("CLI        lyn init P | lyn run F | lyn build F -o B --release | lyn verify F --ai-json\n");
    printf("           lyn fmt F | lyn doc --ai | lyn doctor\n\n");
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
    printf("           srv.rate_limit(prefix,max,window_sec) srv.static(prefix,dir)\n");
    printf("           srv.listen()->Result<bool>\n");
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

/* -------------------------------------------------------------- doctor --- */
static int asan_supported(const char *cc) {
    char tmpl[] = "/tmp/lyn-doctor-XXXXXX";
    char *dir = mkdtemp(tmpl);
    if (!dir) return 0;
    char src[PATH_MAX], bin[PATH_MAX];
    snprintf(src, sizeof src, "%s/t.c", dir);
    snprintf(bin, sizeof bin, "%s/t", dir);
    const char *prog = "int main(void) { return 0; }\n";
    if (write_file(src, prog, strlen(prog)) != 0) {
        rmdir(dir);
        return 0;
    }
    char cmd[PATH_MAX * 3 + 64];
    snprintf(cmd, sizeof cmd, "%s -fsanitize=address -x c %s -o %s >/dev/null 2>&1",
             cc, src, bin);
    int ok = system(cmd) == 0;
    if (ok) {
        char run[PATH_MAX + 32];
        snprintf(run, sizeof run, "%s >/dev/null 2>&1", bin);
        ok = system(run) == 0;
    }
    unlink(src);
    unlink(bin);
    rmdir(dir);
    return ok;
}

static int cmd_doctor(void) {
    resolve_lyn_home();
    printf("lyn doctor — %s\n", LYN_VERSION);
    printf("  LYN_HOME         : %s (%s)\n",
           g_home[0] ? g_home : "(not found; embedded fallback)",
           g_home_src[0] ? g_home_src : "fallback");
    printf("  runtime          : %s\n",
           g_runtime_dir[0] ? g_runtime_dir : "embedded in compiler binary");
    printf("  std              : %s\n",
           g_std_dir[0] ? g_std_dir : "builtin module surface");
    char cc[PATH_MAX];
    int have = detect_cc(cc, sizeof cc);
    printf("  C compiler       : %s\n", have ? cc : "MISSING (install gcc or clang)");
    if (have) {
        char cmd[PATH_MAX + 32];
        snprintf(cmd, sizeof cmd, "%s --version 2>/dev/null", cc);
        FILE *f = popen(cmd, "r");
        if (f) {
            char line[256];
            if (fgets(line, sizeof line, f)) {
                line[strcspn(line, "\n")] = 0;
                printf("  compiler version : %s\n", line);
            }
            pclose(f);
        }
    }
    int asan = have ? asan_supported(cc) : 0;
    printf("  AddressSanitizer : %s\n", asan ? "supported" : "unavailable");
    printf("  status           : %s\n",
           have ? (asan ? "ready" : "ready (ASan unavailable)") : "not ready");
    return have ? 0 : 1;
}

/* ---------------------------------------------------------------- main --- */
int main(int argc, char **argv) {
    if (argc < 2) {
        usage();
        return 1;
    }
    resolve_lyn_home();
    const char *cmd = argv[1];
    if (!strcmp(cmd, "version") || !strcmp(cmd, "--version") || !strcmp(cmd, "-v")) {
        printf("lyn %s (C11, ARC, contract-verified)\n", LYN_VERSION);
        return 0;
    }
    if (!strcmp(cmd, "help") || !strcmp(cmd, "--help") || !strcmp(cmd, "-h")) {
        usage();
        return 0;
    }
    if (!strcmp(cmd, "doctor")) return cmd_doctor();
    if (!strcmp(cmd, "doc")) {
        int ai = 0;
        for (int i = 2; i < argc; i++)
            if (!strcmp(argv[i], "--ai")) ai = 1;
        return cmd_doc(ai);
    }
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
        int release = 0, asan = 0, ubsan = 0;
        for (int i = 3; i < argc; i++) {
            if (!strcmp(argv[i], "-o") && i + 1 < argc) out = argv[++i];
            else if (!strcmp(argv[i], "--release")) release = 1;
            else if (!strcmp(argv[i], "--asan")) asan = 1;
            else if (!strcmp(argv[i], "--ubsan")) ubsan = 1;
        }
        return cmd_build(argv[2], out, release, asan, ubsan);
    }
    if (!strcmp(cmd, "run")) {
        if (argc < 3) {
            fprintf(stderr, "lyn: run needs a file\n");
            return 1;
        }
        int sep = argc;
        int asan = 0, ubsan = 0;
        for (int i = 3; i < argc; i++) {
            if (!strcmp(argv[i], "--")) {
                sep = i;
                break;
            }
            if (!strcmp(argv[i], "--asan")) asan = 1;
            else if (!strcmp(argv[i], "--ubsan")) ubsan = 1;
        }
        int nargs = sep < argc ? argc - sep - 1 : 0;
        char **args = sep < argc ? &argv[sep + 1] : NULL;
        return cmd_run(argv[2], nargs, args, asan, ubsan);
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
