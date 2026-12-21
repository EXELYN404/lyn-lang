/* main.c — the Lyn command line driver. */
#include "lyn.h"

#include <ctype.h>
#include <dirent.h>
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
    printf("  lyn run <file.lyn> [--target wasm32-wasi] [-- args]  compile and execute\n");
    printf("  lyn build <file.lyn> [-o out] [--release] [--asan] [--ubsan] [--prove] [--test]\n");
    printf("                            [--target native|wasm32-wasi|windows-x86_64] [--static]\n");
    printf("                            [--emit-c out.c] [--no-line-directives]\n");
    printf("  lyn test [path] [--fuzz N] [--asan] [--ai-json]\n");
    printf("  lyn verify <file.lyn|dir> [--ai-json] [--prove]\n");
    printf("  lyn fmt <file.lyn> [--check]  deterministic formatter\n");
    printf("  lyn doc [--ai]                compact reference for humans and tooling\n");
    printf("  lyn lsp                       stdio Language Server Protocol server\n");
    printf("  lyn doctor                    check LYN_HOME, compiler and sanitizers\n");
    printf("  lyn add <git-url>[@tag]       content-addressed dependency install\n");
    printf("  lyn fetch                     restore dependencies from lyn.toml\n");
    printf("  lyn update [--check] [--version <tag>]\n");
    printf("  lyn upgrade                   alias for lyn update\n");
    printf("  lyn version\n");
}

/* ------------------------------------------------------- installation --- */
static char g_home[PATH_MAX];
static char g_home_src[32];
static char g_runtime_dir[PATH_MAX];
static char g_std_dir[PATH_MAX];
static int g_offline = 0;
static const char *g_target = "native";
static const char *g_emit_c = NULL;
static int g_static = 0;

static int target_is_wasm(void) {
    return !strcmp(g_target, "wasm32-wasi") || !strcmp(g_target, "wasm32-wasi-preview1") ||
           !strcmp(g_target, "wasm32") || !strcmp(g_target, "wasi");
}

static int target_is_windows(void) {
    return !strcmp(g_target, "windows-x86_64") || !strcmp(g_target, "windows");
}

static int target_valid(void) {
    return !strcmp(g_target, "native") || target_is_wasm() ||
           target_is_windows();
}

static int wasm_runtime_source(const char *name) {
    return !strcmp(name, "rt_core.c") || !strcmp(name, "rt_json.c");
}
static int g_prove = 0;
static const char *pkg_root(void);
static int pkg_resolve(const char *name, char *out, size_t cap);
static int pkg_verify_offline(void);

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

static int home_has_payload(const char *dir) {
    char runtime[PATH_MAX], stdlib[PATH_MAX];
    snprintf(runtime, sizeof runtime, "%s/runtime", dir);
    snprintf(stdlib, sizeof stdlib, "%s/std", dir);
    return is_dir(runtime) || is_dir(stdlib);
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
            if (is_dir(cand) && home_has_payload(cand)) {
                if (!realpath(cand, g_home))
                    copy_path(g_home, sizeof g_home, cand);
                snprintf(g_home_src, sizeof g_home_src, "executable");
            } else if (is_dir(dir) && home_has_payload(dir)) {
                snprintf(g_home, sizeof g_home, "%s", dir);
                snprintf(g_home_src, sizeof g_home_src, "executable");
            }
        }
        if (!g_home[0] && is_dir("/usr/local/share/lyn") &&
            home_has_payload("/usr/local/share/lyn")) {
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
static int curl_available(void) {
    if (system("pkg-config --exists libcurl >/dev/null 2>&1") == 0) return 1;
    if (access("/usr/include/x86_64-linux-gnu/curl/curl.h", R_OK) == 0) return 1;
    if (access("/usr/include/curl/curl.h", R_OK) == 0) return 1;
    return 0;
}

static int build_runtime_objects(const char *dir, const char *srcdir, const char *cc,
                                 int asan, int ubsan, char *objs, size_t objcap) {
    char cmd[PATH_MAX * 8];
    objs[0] = 0;
    for (int i = 0; i < lyn_rt_count; i++) {
        const char *name = lyn_rt_names[i];
        size_t n = strlen(name);
        if (n < 3 || strcmp(name + n - 2, ".c") != 0) continue;
        if (target_is_wasm() && !wasm_runtime_source(name)) continue;
        char src[PATH_MAX * 2], obj[PATH_MAX * 2];
        if (srcdir && *srcdir)
            snprintf(src, sizeof src, "%s/%s", srcdir, name);
        else
            snprintf(src, sizeof src, "%s/%s", dir, name);
        char base[256];
        snprintf(base, sizeof base, "%s", name);
        base[strlen(base) - 2] = 0;
        snprintf(obj, sizeof obj, "%s/%s%s%s%s.o", dir, base,
                 target_is_wasm() ? "-wasm" : "",
                 g_static ? "-static" : "",
                 asan && ubsan ? "-asan-ubsan" : asan ? "-asan" : ubsan ? "-ubsan" : "");
        struct stat st;
        if (stat(obj, &st) != 0) {
            const char *san = asan && ubsan ? " -fsanitize=address,undefined -g"
                              : asan ? " -fsanitize=address -g"
                              : ubsan ? " -fsanitize=undefined -g" : "";
            if (target_is_wasm())
                snprintf(cmd, sizeof cmd,
                         "%s --target=wasm32-wasi -std=c11 -D_GNU_SOURCE -O2 -w "
                         "-D_WASI_EMULATED_SIGNAL -D_WASI_EMULATED_PROCESS_CLOCKS "
                         "-I %s -c %s -o %s",
                         cc, dir, src, obj);
            else
                snprintf(cmd, sizeof cmd,
                         "%s -std=c11 -D_GNU_SOURCE -O2 -w%s%s -I %s "
                         "-I /usr/include/x86_64-linux-gnu -c %s -o %s",
                         cc, san, g_static ? " -DLYN_DISABLE_CURL" : "", dir, src,
                         obj);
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
    return pkg_resolve(name, out, cap);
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
    for (int i = 0; i < src->ntests; i++) {
        TestDecl *t = src->tests[i];
        int found = 0;
        for (int j = 0; j < dst->ntests; j++)
            if (dst->tests[j] == t) { found = 1; break; }
        if (!found) {
            dst->tests = (TestDecl **)realloc(
                dst->tests, sizeof(TestDecl *) * (size_t)(dst->ntests + 1));
            dst->tests[dst->ntests++] = t;
        }
    }
    for (int i = 0; i < src->nlinks; i++) {
        int found = 0;
        for (int j = 0; j < dst->nlinks; j++)
            if (!strcmp(dst->links[j], src->links[i])) { found = 1; break; }
        if (!found) {
            dst->links = (const char **)realloc(
                dst->links, sizeof(char *) * (size_t)(dst->nlinks + 1));
            dst->links[dst->nlinks++] = src->links[i];
        }
    }
    for (int i = 0; i < src->ntraits; i++) {
        int found = 0;
        for (int j = 0; j < dst->ntraits; j++)
            if (!strcmp(dst->traits[j]->name, src->traits[i]->name)) {
                found = 1;
                break;
            }
        if (!found) {
            dst->traits = (TraitDecl **)realloc(
                dst->traits, sizeof(TraitDecl *) * (size_t)(dst->ntraits + 1));
            dst->traits[dst->ntraits++] = src->traits[i];
        }
    }
    for (int i = 0; i < src->nimpls; i++) {
        int found = 0;
        for (int j = 0; j < dst->nimpls; j++)
            if (!strcmp(dst->impls[j]->trait_name, src->impls[i]->trait_name) &&
                !strcmp(dst->impls[j]->type_name, src->impls[i]->type_name)) {
                found = 1;
                break;
            }
        if (!found) {
            dst->impls = (ImplDecl **)realloc(
                dst->impls, sizeof(ImplDecl *) * (size_t)(dst->nimpls + 1));
            dst->impls[dst->nimpls++] = src->impls[i];
        }
    }
    for (int i = 0; i < src->ncimports; i++) {
        int found = 0;
        for (int j = 0; j < dst->ncimports; j++)
            if (!strcmp(dst->cimports[j], src->cimports[i])) {
                found = 1;
                break;
            }
        if (!found) {
            dst->cimports = (const char **)realloc(
                dst->cimports, sizeof(char *) * (size_t)(dst->ncimports + 1));
            dst->cimports[dst->ncimports++] = src->cimports[i];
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

static const char *pkg_prefix_for_path(Arena *a, const char *path) {
    const char *p = strstr(path, "/pkg/");
    if (!p) return NULL;
    p += 5;
    char name[128];
    size_t j = 0;
    for (; p[j] && p[j] != '/'; j++)
        if (j + 1 < sizeof name) name[j] = p[j];
    name[j < sizeof name ? j : sizeof name - 1] = 0;
    for (size_t i = 0; name[i]; i++)
        if (!((name[i] >= 'a' && name[i] <= 'z') ||
              (name[i] >= 'A' && name[i] <= 'Z') ||
              (name[i] >= '0' && name[i] <= '9')))
            name[i] = '_';
    return arena_printf(a, "pkg_%s_", name);
}

static void pkg_assign_cnames(Arena *a, Program *p) {
    if (!p->pkg_prefix) return;
    for (int i = 0; i < p->nfns; i++)
        if (!p->fns[i]->cname)
            p->fns[i]->cname = arena_printf(a, "%s%s", p->pkg_prefix,
                                            p->fns[i]->name);
    for (int i = 0; i < p->nstructs; i++)
        if (!p->structs[i]->cname)
            p->structs[i]->cname = arena_printf(a, "%s%s", p->pkg_prefix,
                                                p->structs[i]->name);
    for (int i = 0; i < p->nconsts; i++)
        if (!p->consts[i]->cname)
            p->consts[i]->cname = arena_printf(a, "%s%s", p->pkg_prefix,
                                               p->consts[i]->name);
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
    prog->pkg_prefix = pkg_prefix_for_path(a, canon);
    pkg_assign_cnames(a, prog);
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

static void free_program_arrays(Program *p) {
    free(p->fns);
    free(p->structs);
    free(p->consts);
    free(p->tests);
    free(p->globals);
    free(p->imports);
    free(p->links);
    free(p->traits);
    free(p->impls);
    free(p->cimports);
    p->fns = NULL;
    p->structs = NULL;
    p->consts = NULL;
    p->tests = NULL;
    p->globals = NULL;
    p->imports = NULL;
    p->nfns = p->nstructs = p->nconsts = p->ntests = 0;
    p->nglobals = p->nimports = p->nlinks = 0;
    p->ntraits = p->nimpls = p->ncimports = 0;
}

void load_local_imports(Arena *a, Diags *d, Program *prog) {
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
    for (int i = 0; i < mods.n; i++) free_program_arrays(mods.items[i].prog);
    free(mods.items);
}

/* ------------------------------------------------------------- pipeline -- */
typedef struct {
    Program *prog;
    Diags diags;
    Arena arena;
    char *c_code;
} Compile;

static FnDecl *cimp_find_fn(Program *p, const char *name) {
    for (int i = 0; i < p->nfns; i++)
        if (!strcmp(p->fns[i]->name, name)) return p->fns[i];
    return NULL;
}

static void cimp_add_fn(Arena *a, Program *p, const char *name, Type *ret,
                        int nparams, Type **params) {
    if (cimp_find_fn(p, name)) return;
    FnDecl *f = (FnDecl *)arena_alloc(a, sizeof(FnDecl));
    f->name = arena_strdup(a, name);
    f->cname = arena_strdup(a, name);
    f->ret = ret;
    f->nparams = nparams;
    f->params = (Param *)arena_alloc(
        a, sizeof(Param) * (size_t)(nparams ? nparams : 1));
    for (int i = 0; i < nparams; i++) {
        f->params[i].name = arena_printf(a, "arg%d", i);
        f->params[i].ty = params[i];
    }
    f->is_extern = 1;
    f->is_cimport = 1;
    f->path = p->path;
    p->fns = (FnDecl **)realloc(p->fns,
                                sizeof(FnDecl *) * (size_t)(p->nfns + 1));
    p->fns[p->nfns++] = f;
}

static void cimp_add_const(Arena *a, Program *p, const char *name, Type *ty,
                           int is_int, int64_t iv, double fv) {
    for (int i = 0; i < p->nconsts; i++)
        if (!strcmp(p->consts[i]->name, name)) return;
    ConstDecl *k = (ConstDecl *)arena_alloc(a, sizeof(ConstDecl));
    k->name = arena_strdup(a, name);
    k->ty = ty;
    k->path = p->path;
    k->is_cimport = 1;
    if (is_int) {
        k->is_const_int = 1;
        k->ival = iv;
        k->init = (Expr *)arena_alloc(a, sizeof(Expr));
        k->init->kind = EX_INT;
        k->init->ival = iv;
    } else {
        k->is_const_float = 1;
        k->fval = fv;
        k->init = (Expr *)arena_alloc(a, sizeof(Expr));
        k->init->kind = EX_FLOAT;
        k->init->fval = fv;
    }
    p->consts = (ConstDecl **)realloc(
        p->consts, sizeof(ConstDecl *) * (size_t)(p->nconsts + 1));
    p->consts[p->nconsts++] = k;
}

void load_cimports(Arena *a, Diags *d, Program *p) {
    (void)d;
    Type *i64 = (Type *)arena_alloc(a, sizeof(Type));
    Type *f64 = (Type *)arena_alloc(a, sizeof(Type));
    Type *str = (Type *)arena_alloc(a, sizeof(Type));
    i64->kind = TY_INT;
    f64->kind = TY_FLOAT;
    str->kind = TY_CSTR;
    for (int i = 0; i < p->ncimports; i++) {
        const char *raw = p->cimports[i];
        const char *h = raw ? raw : "";
        char header[256];
        size_t n = strlen(h);
        if (n >= 2 && h[0] == '<' && h[n - 1] == '>') {
            h++;
            n -= 2;
        }
        if (n >= sizeof header) n = sizeof header - 1;
        memcpy(header, h, n);
        header[n] = 0;
        for (size_t k = 0; k < n; k++)
            if (header[k] == '"' || header[k] == '\n' || header[k] == '\r')
                header[k] = ' ';
        if (strstr(header, "math.h")) {
            Type *fp[2] = {f64, f64};
            const char *one[] = {"sqrt", "sin", "cos", "tan", "asin", "acos",
                                 "atan", "exp", "log", "log10", "floor",
                                 "ceil", "round", "fabs"};
            for (size_t k = 0; k < sizeof one / sizeof one[0]; k++)
                cimp_add_fn(a, p, one[k], f64, 1, fp);
            const char *two[] = {"pow", "fmod", "atan2", "hypot"};
            for (size_t k = 0; k < sizeof two / sizeof two[0]; k++)
                cimp_add_fn(a, p, two[k], f64, 2, fp);
            cimp_add_const(a, p, "M_PI", f64, 0, 0, 3.14159265358979323846);
            cimp_add_const(a, p, "M_E", f64, 0, 0, 2.71828182845904523536);
        } else if (strstr(header, "stdlib.h")) {
            Type *ip[1] = {i64};
            Type *cp[1] = {str};
            Type *pp[2] = {str, str};
            cimp_add_fn(a, p, "abs", i64, 1, ip);
            cimp_add_fn(a, p, "labs", i64, 1, ip);
            cimp_add_fn(a, p, "atoi", i64, 1, cp);
            cimp_add_fn(a, p, "atof", f64, 1, cp);
            cimp_add_fn(a, p, "getenv", str, 1, cp);
            Type *vp[1] = {NULL};
            (void)pp; (void)vp;
        } else if (strstr(header, "string.h")) {
            Type *cp[1] = {str};
            Type *cp2[2] = {str, str};
            cimp_add_fn(a, p, "strlen", i64, 1, cp);
            cimp_add_fn(a, p, "strcmp", i64, 2, cp2);
            cimp_add_fn(a, p, "strcpy", str, 2, cp2);
            cimp_add_fn(a, p, "strcat", str, 2, cp2);
        } else if (strstr(header, "unistd.h")) {
            cimp_add_fn(a, p, "getpid", i64, 0, NULL);
            Type *ip[1] = {i64};
            cimp_add_fn(a, p, "sleep", i64, 1, ip);
        } else if (strstr(header, "stdio.h")) {
            Type *cp[1] = {str};
            cimp_add_fn(a, p, "puts", i64, 1, cp);
            cimp_add_fn(a, p, "getchar", i64, 0, NULL);
        }
    }
}

static int compile_file_mode(const char *path, Compile *out, int want_code,
                             int with_imports, int test_mode, int fuzz_iterations) {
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
    if (out->diags.errors == 0) load_cimports(&out->arena, &out->diags, out->prog);
    if (out->diags.errors == 0) check_program(&out->arena, &out->diags, out->prog);
    if (want_code && out->diags.errors == 0) {
        if (test_mode)
            out->c_code = gen_program_test(&out->arena, out->prog, &out->diags,
                                           fuzz_iterations);
        else
            out->c_code = gen_program(&out->arena, out->prog, &out->diags);
    }
    return out->diags.errors == 0 ? 0 : 2;
}

static int compile_file(const char *path, Compile *out, int want_code,
                        int with_imports) {
    return compile_file_mode(path, out, want_code, with_imports, 0, 0);
}

static int cmd_verify(const char *path, int ai_json, int prove);

static int cmd_verify_file(const char *path, int ai_json, int prove) {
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
    if (rc == 0 && prove) {
        int prc = prove_program(&c.arena, c.prog, ai_json);
        if (prc != 0) rc = prc;
    }
    return rc;
}

static int cmd_build_mode(const char *path, const char *outpath, int release,
                          int asan, int ubsan, int test_mode, int fuzz_iterations) {
    if (!target_valid()) {
        fprintf(stderr,
                "lyn: unknown target `%s` (expected native, wasm32-wasi, or windows-x86_64)\n",
                g_target);
        return 1;
    }
    if (g_offline && pkg_verify_offline() != 0) return 1;
    Compile c;
    int rc = compile_file_mode(path, &c, 1, 1, test_mode, fuzz_iterations);
    if (rc == 0 && target_is_wasm()) {
        for (int i = 0; i < c.prog->nfns; i++) {
            if (c.prog->fns[i]->is_extern) {
                fprintf(stderr,
                        "lyn: C FFI is native-only; `%s` cannot be used with %s\n",
                        c.prog->fns[i]->name, g_target);
                return 1;
            }
        }
    }
    if (rc == 0 && g_prove && !test_mode) {
        int prc = prove_program(&c.arena, c.prog, 0);
        if (prc != 0) return prc;
        c.c_code = gen_program(&c.arena, c.prog, &c.diags);
    }
    if (rc != 0) {
        diags_print_human(&c.diags, path);
        return rc;
    }
    int has_main = 0;
    for (int i = 0; i < c.prog->nfns; i++)
        if (strcmp(c.prog->fns[i]->name, "main") == 0) has_main = 1;
    if (!has_main && !test_mode) {
        fprintf(stderr,
                "lyn: error[E1119]: build target has no `main` function\n"
                "  hint: add `fn main() -> int { return 0 }`\n");
        return 2;
    }
    if (g_emit_c) {
        if (write_file(g_emit_c, c.c_code, strlen(c.c_code)) != 0) {
            fprintf(stderr, "lyn: cannot write %s\n", g_emit_c);
            return 1;
        }
        return 0;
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
    if (!cc || !*cc) {
        if (target_is_wasm() && find_in_path("clang", ccbuf, sizeof ccbuf)) cc = ccbuf;
        else cc = detect_cc(ccbuf, sizeof ccbuf) ? ccbuf : "cc";
    }
    if (target_is_wasm() && strstr(cc, "clang") == NULL) {
        fprintf(stderr, "lyn: target %s requires clang with wasi-libc\n", g_target);
        return 1;
    }
    if (target_is_windows()) {
        char wincc[PATH_MAX];
        if (!find_in_path("x86_64-w64-mingw32-gcc", wincc, sizeof wincc)) {
            fprintf(stderr,
                    "lyn: target %s requires x86_64-w64-mingw32-gcc on PATH\n",
                    g_target);
            return 1;
        }
        cc = wincc;
    }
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
#if defined(__APPLE__)
    const char *curl_libs = (!g_static && curl_available()) ? " -lcurl" : "";
#else
    const char *curl_libs = (!g_static && curl_available()) ? " -lcurl -lssl -lcrypto" : "";
#endif
    Buf ffi_libs;
    buf_init(&ffi_libs);
    for (int i = 0; i < c.prog->nlinks; i++) {
        const char *l = c.prog->links[i];
        if (!l || !*l) continue;
        if (l[0] == '-') buf_printf(&ffi_libs, " %s", l);
        else buf_printf(&ffi_libs, " -l%s", l);
    }
    if (target_is_wasm()) {
        snprintf(cmd, sizeof cmd,
                 "%s --target=wasm32-wasi -O2 -s -Wl,--export=_start "
                 "-Wl,--export=__main_void -I %s %s%s %s %s -o %s -lm "
                 "-lwasi-emulated-signal -lwasi-emulated-process-clocks%s",
                 cc, rt_dir, srcdir ? "-I " : "", srcdir ? srcdir : "", cpath,
                 objs, out, ffi_libs.data ? ffi_libs.data : "");
    } else {
        snprintf(cmd, sizeof cmd, "%s -std=c11 -D_GNU_SOURCE %s%s%s -I %s %s%s %s %s -o %s "
                                  "-lpthread -lm%s%s",
                 cc, release ? "-O2 -s " : "-O1 -g ", g_static ? "-static " : "",
                 san,
                 rt_dir, srcdir ? "-I " : "", srcdir ? srcdir : "", cpath, objs, out,
                 curl_libs, ffi_libs.data ? ffi_libs.data : "");
    }
    buf_free(&ffi_libs);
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

static int cmd_build(const char *path, const char *outpath, int release, int asan,
                     int ubsan) {
    return cmd_build_mode(path, outpath, release, asan, ubsan, 0, 0);
}

static int run_wasm_node(const char *wasm, int argc, char **argv) {
    const char *node = NULL;
    char nodebuf[PATH_MAX];
    if (find_in_path("node", nodebuf, sizeof nodebuf)) node = nodebuf;
    if (!node) {
        fprintf(stderr, "lyn: wasm target needs `wasmtime` or `node` to run\n");
        return 1;
    }
    char script[PATH_MAX];
    snprintf(script, sizeof script, "%s/lyn-wasi-%d.js", cache_root(), (int)getpid());
    const char *js =
        "const {WASI}=require('wasi');const fs=require('fs');\n"
        "const wasi=new WASI({version:'preview1',args:['lyn',...process.argv.slice(3)],env:process.env,preopens:{'/':'/'}});\n"
        "const bytes=fs.readFileSync(process.argv[2]);\n"
        "const inst=new WebAssembly.Instance(new WebAssembly.Module(bytes),{wasi_snapshot_preview1:wasi.wasiImport});\n"
        "process.exitCode=wasi.start(inst)||0;\n";
    if (write_file(script, js, strlen(js)) != 0) return 1;
    char **args = (char **)calloc((size_t)argc + 5, sizeof(char *));
    if (!args) return 1;
    args[0] = (char *)node;
    args[1] = (char *)"--no-warnings";
    args[2] = script;
    args[3] = (char *)wasm;
    for (int i = 0; i < argc; i++) args[i + 4] = argv[i];
    pid_t pid = fork();
    if (pid == 0) {
        execv(node, args);
        _exit(127);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    free(args);
    remove(script);
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    return 1;
}

static int run_wasm_file(const char *path, int argc, char **argv, int asan, int ubsan) {
    char out[PATH_MAX];
    snprintf(out, sizeof out, "%s/lyn-run-%d.wasm", cache_root(), (int)getpid());
    int rc = cmd_build(path, out, 0, asan, ubsan);
    if (rc != 0) return rc;
    char wt[PATH_MAX];
    if (find_in_path("wasmtime", wt, sizeof wt)) {
        char **args = (char **)calloc((size_t)argc + 3, sizeof(char *));
        if (!args) return 1;
        args[0] = wt;
        args[1] = (char *)"--dir=.";
        args[2] = out;
        for (int i = 0; i < argc; i++) args[i + 3] = argv[i];
        pid_t pid = fork();
        if (pid == 0) {
            execv(wt, args);
            _exit(127);
        }
        int status = 0;
        waitpid(pid, &status, 0);
        free(args);
        remove(out);
        if (WIFEXITED(status)) return WEXITSTATUS(status);
        return 1;
    }
    rc = run_wasm_node(out, argc, argv);
    remove(out);
    return rc;
}

static int cmd_run(const char *path, int argc, char **argv, int asan, int ubsan) {
    if (!target_valid()) {
        fprintf(stderr,
                "lyn: unknown target `%s` (expected native, wasm32-wasi, or windows-x86_64)\n",
                g_target);
        return 1;
    }
    if (target_is_wasm()) return run_wasm_file(path, argc, argv, asan, ubsan);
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
    "}\n"
    "\n"
    "test \"greet includes the name\" {\n"
    "    assert(greet(\"lyn\").contains(\"lyn\"))\n"
    "}\n";

static const char *INIT_UTIL =
    "// Local module. `import util` in main.lyn merges this file into the same\n"
    "// symbol namespace; split code across files without duplicate C symbols.\n"
    "fn greet(name: str) -> str {\n"
    "    return \"hello, \" + name + \" from Lyn\"\n"
    "}\n";

static const char *INIT_AGENTS_A =
    "# AGENTS.md — writing Lyn\n"
    "\n"
    "[![Lyn](https://raw.githubusercontent.com/Exelyn-Research/lyn-lang/main/assets/logo.svg)](https://github.com/Exelyn-Research/lyn-lang)\n"
    "\n"
    "Maintained by **Exelyn-Research** <gegenasrul@gmail.com>.\n"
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
    "  `Result<T>`, structs, and FFI `cstr` `ptr` `null`. No implicit conversion\n"
    "  except int -> float and str -> cstr at a foreign call.\n"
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
    "## Traits and dynamic dispatch\n"
    "\n"
    "```lyn\n"
    "trait Store {\n"
    "    fn get(self, key: str) -> str requires key != \"\"\n"
    "}\n"
    "impl Store for FileStore {\n"
    "    fn get(self, key: str) -> str { return self.root + key }\n"
    "}\n"
    "fn load<S: Store>(store: S) -> str { return store.get(\"k\") }\n"
    "let backend: dyn Store = FileStore { root: \"/data/\" }\n"
    "```\n"
    "\n"
    "A trait is a set of method signatures; an `impl Trait for Type` block\n"
    "provides them. Trait contracts are inherited by every implementation.\n"
    "`dyn Trait` values use an ARC-managed vtable; concrete receivers dispatch\n"
    "statically and generic `T: Trait` parameters dispatch through the same\n"
    "vtable. Method bodies use `self` and fields normally.\n"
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
    "\n";

static const char *INIT_AGENTS_B =
    "## Tests and the language server\n"
    "\n"
    "```lyn\n"
    "test \"charge keeps a non-negative balance\" {\n"
    "    assert_eq(charge(10, 3).unwrap(), 7)\n"
    "}\n"
    "```\n"
    "\n"
    "Run `lyn test src` for every `test` block in the project, `lyn test src --fuzz 500`\n"
    "to generate contract-constrained inputs for scalar-parameter functions, and\n"
    "`lyn test src --asan` to run the same suite under AddressSanitizer.\n"
    "`lyn lsp` starts the stdio Language Server Protocol server used by the VS Code\n"
    "extension: diagnostics, hover, go-to-definition, document symbols, completion.\n"
    "\n"
    "## Concurrency and HTTP client\n"
    "\n"
    "`Channel<T>` is a bounded MPMC channel: `ch.send(v)`, `ch.recv()`,\n"
    "`ch.try_recv()->Option<T>`, `ch.close()`, `ch.len()`. `spawn(|| expr)` returns a\n"
    "`Task`; `await(t)` and `t.join()->Result<T>` wait for it. Captured locals are\n"
    "ARC-retained for the task. `sync.mutex(value)` returns `Mutex<T>` with\n"
    "`lock()`, `unlock()`, and `with_lock(|v: T| expr)`.\n"
    "\n"
    "`srv.ws(\"/socket\", |ws: WebSocket, msg: str| ws.send(msg))` upgrades a\n"
    "WebSocket route and handles ping/pong and clean close frames.\n"
    "\n"
    "Outbound HTTP lives in `std.net.http`: `http.get(url, headers)`,\n"
    "`http.post(url, body, headers)`, `http.stream_post(url, body, headers, cb)`,\n"
    "`http.set_timeout(ms)`. Responses expose `status()`, `text()`, `header(k)`.\n"
    "\n"
    "## Packages\n"
    "\n"
    "`lyn add <git-url>[@tag]` clones a dependency into a content-addressed cache,\n"
    "records `lyn.lock` (commit + SHA-256 tree hash), and adds it to `lyn.toml`.\n"
    "`lyn fetch` restores a cache from `lyn.toml`; `lyn build --offline` refuses a\n"
    "cache whose tree hash no longer matches the lock. Import a package by name:\n"
    "`import my_package`.\n"
    "\n"
    "## C FFI and WebAssembly\n"
    "\n"
    "Declare C symbols with `@link(\"lib\")` and `extern \"C\" fn`; no glue C file\n"
    "is needed. `cstr` is a borrowed NUL-terminated string, `ptr` is an opaque\n"
    "pointer, and `null` is a literal. Contracts run before the foreign call.\n"
    "\n"
    "```lyn\n"
    "@link(\"c\")\n"
    "extern \"C\" fn strlen(s: cstr) -> int\n"
    "    requires s != null\n"
    "    ensures result >= 0\n"
    "```\n"
    "\n"
    "`lyn build src/main.lyn --target wasm32-wasi -o app.wasm` emits a WASI\n"
    "command module. The portable core runtime includes ARC, strings, lists,\n"
    "maps, JSON, contracts, printing, args and env; HTTP and database stay\n"
    "native. `--emit-c out.c` writes generated C99 for inspection.\n"
    "\n"
    "## Proofs\n"
    "\n"
    "`lyn verify src/main.lyn --prove` translates integer/boolean `requires`,\n"
    "`ensures`, `old(x)` and `result` into SMT-LIB2, asks Z3, and reports PROVEN\n"
    "or a counterexample model. A proven denominator lets the C99 emitter use a\n"
    "bare `/` with no trap check. `--prove --ai-json` adds a machine-readable\n"
    "proof object after the diagnostics document.\n"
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
    "`std.time` `std.sync` `std.process` `std.regex` `std.log` `std.ai`.\n"
    "Run `lyn doc --ai` for exact signatures. `assert`/`assert_eq` are builtins.\n";

static int append_file(const char *path, const char *data, size_t len) {
    FILE *f = fopen(path, "ab");
    if (!f) return -1;
    size_t n = fwrite(data, 1, len, f);
    fclose(f);
    return n == len ? 0 : -1;
}

static int cmd_init(const char *dir) {
    char path[1024];
    if (mkdir_p(dir) != 0) {
        fprintf(stderr, "lyn: cannot create %s\n", dir);
        return 1;
    }
    snprintf(path, sizeof path, "%s/lyn.toml", dir);
    const char *toml = "[package]\nname = \"app\"\nversion = \"0.1.0\"\n"
                       "authors = [\"Exelyn-Research\"]\nlicense = \"Apache-2.0\"\n\n"
                       "[build]\nopt = \"O2\"\ncc = \"cc\"\n\n"
                       "[dependencies]\n";
    write_file(path, toml, strlen(toml));
    char src[1024];
    snprintf(src, sizeof src, "%s/src", dir);
    mkdir_p(src);
    snprintf(path, sizeof path, "%s/src/main.lyn", dir);
    write_file(path, INIT_MAIN, strlen(INIT_MAIN));
    snprintf(path, sizeof path, "%s/src/util.lyn", dir);
    write_file(path, INIT_UTIL, strlen(INIT_UTIL));
    snprintf(path, sizeof path, "%s/AGENTS.md", dir);
    write_file(path, INIT_AGENTS_A, strlen(INIT_AGENTS_A));
    append_file(path, INIT_AGENTS_B, strlen(INIT_AGENTS_B));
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
    printf("           Channel<T> Task HttpServer HttpRequest HttpResponse cstr ptr null + structs\n");
    printf("           dyn Trait (ARC vtable)  T in fn<T: Trait> (bounded generic)\n");
    printf("DECL       import std.io | import util | @cimport(\"math.h\") | const N: int = 1\n");
    printf("           struct S { f: T = default  invariant expr }\n");
    printf("           trait T { fn m(self, a: T) -> U requires C }\n");
    printf("           impl T for S { fn m(self, a: T) -> U requires C { ... } }\n");
    printf("           fn f(a: T) -> U requires C ensures C { ... }\n");
    printf("           fn f<T: Trait>(x: T) -> U { ... }  // generic dispatch\n");
    printf("           @link(\"m\") extern \"C\" fn libc_fn(s: cstr) -> int requires s != null\n");
    printf("           test \"name\" { assert(c)  assert_eq(a, b) }\n");
    printf("STMT       let x = e | let mut x: T = e | x = e | x += e | if/else | while |\n");
    printf("           for v in list | for i in 0..n | match e { p => {..} } | return | break | continue\n");
    printf("EXPR       \"a {x} b\" | [1,2] | S { f: 1 } | f(a) | x.m(a) | x.f | x[i] |\n");
    printf("           -x | !b | a+b | a==b | a && b | data |> f(a) | |x: int| x*2 | r?\n");
    printf("           chan<T>(n) | spawn(|| expr) | await(task) | task.join()\n");
    printf("           sync.mutex(v).lock()/.unlock()/.with_lock(|v: T| e)\n");
    printf("CLOSURE    lambdas annotate params and capture outer locals by value with ARC:\n");
    printf("           let bonus = 7  map(xs, |x: int| x + bonus)\n");
    printf("           block body: |x: int| { let y = x + 1  return y }\n");
    printf("           route handlers: srv.get(\"/x\", |req: Request| http.text(200, \"ok\"))\n");
    printf("FFI        @link(\"m\") extern \"C\" fn cos(x: float) -> float\n");
    printf("           cstr/ptr/null; str->cstr at calls; cstr->str on return; requires checked first\n");
    printf("           @cimport(\"math.h\") binds sqrt/pow/M_PI; stdlib/string/unistd/stdio helpers\n");
    printf("MODULES    import util -> util.lyn beside the file (or src/util.lyn, app.util)\n");
    printf("           declarations merge into one namespace; duplicate names -> E3009\n");
    printf("CONTRACT   requires (caller)  ensures (callee, binds result)  old(x)  invariant\n");
    printf("CONCURRENCY Channel<T>: send(v)->bool recv()->Option<T> try_recv()->Option<T>\n");
    printf("            close() len() is_empty(); spawn(lambda)->Task; await(task)->int\n");
    printf("            Task.join()->Result<T>; Mutex<T> lock/unlock/with_lock\n");
    printf("RATE       srv.rate_limit(prefix, max_requests, window_sec) -> 429 + Retry-After\n");
    printf("TARGETS    native (default) | wasm32-wasi (clang + wasi-libc; core runtime)\n");
    printf("           windows-x86_64 (mingw-w64; --emit-c works without the cross compiler)\n");
    printf("BIND       --static links libc statically; curl/TLS is omitted for zero deps\n");
    printf("CLI        lyn init P | lyn run F [--target wasm32-wasi]\n");
    printf("           lyn build F -o B --release [--offline] [--static] [--target wasm32-wasi|windows-x86_64]\n");
    printf("           lyn build F --emit-c out.c [--no-line-directives] (inspect C99)\n");
    printf("           lyn build F --test [--fuzz N] | lyn test [path] [--fuzz N] [--asan]\n");
    printf("           lyn verify <F|dir> --ai-json [--prove] | lyn add URL[@tag] | lyn fetch\n");
    printf("           lyn update [--check] [--version TAG] | lyn upgrade\n");
    printf("           lyn fmt F | lyn doc --ai | lyn doctor | lyn lsp\n");
    printf("UPDATE     lyn update checks GitHub, verifies the release SHA-256, and\n");
    printf("           atomically replaces bin/lyn, share/lyn runtime/std/editors/SPEC.\n");
    printf("           --check reports status only; --version TAG pins or rolls back.\n\n");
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
    printf("           srv.ws(pattern, |ws: WebSocket, msg: str| ...) WebSocket send/close\n");
    printf("           srv.rate_limit(prefix,max,window_sec) srv.static(prefix,dir)\n");
    printf("           srv.listen()->Result<bool>\n");
    printf("           http.json(code,body) http.text http.html http.redirect http.sse(events)\n");
    printf("           req.method req.path req.body req.header(n) req.query(n) req.param(n)\n");
    printf("           HttpResponse.new() res.status(n) res.header(k,v) res.json(b) res.html(b)\n");
    printf("           client: http.get(url,h)->Result<HttpResponse> http.post(url,b,h)\n");
    printf("           http.stream_post(url,b,h,|chunk: str| bool)->Result<int>\n");
    printf("           http.set_timeout(ms) http.set_retry(max,backoff_ms)\n");
    printf("           res.status() res.text() res.header(k)\n");
    printf("std.time   time.now_ms() time.now_ns() time.unix_sec() time.unix_ms()\n");
    printf("           time.iso8601(ms) time.iso8601_now() time.sleep_ms(ms)\n");
    printf("std.process process.run(cmd,args)->Result<ProcessOutput> process.run_timeout(cmd,args,ms)\n");
    printf("           process.cwd() process.set_cwd(p) process.env(k) process.set_env(k,v)\n");
    printf("std.regex  regex.compile(p)->Result<Regex> regex.is_match(re,s) regex.find(re,s)\n");
    printf("           regex.find_all(re,s)->List<str> regex.replace_all(re,s,repl)\n");
    printf("std.log    log.debug/info/warn/error(msg) log.set_json(b) log.set_level(l)\n");
    printf("ASSERT     assert(cond) assert_eq(a,b) -> exit 3 / test failure\n");
    printf("std.ai     ai.tool(name,desc,params) ai.call(name,args) ai.result(name,ok,out)\n");
    printf("           ai.validate_args(args,required) ai.extract_json(text) ai.repair(diag)\n");
    printf("BUILTINS   len(x) filter(l,f) map(l,f) reduce(l,init,f) sort_by(l,f) any/all(l,f)\n");
    printf("           spawn(f) await(t) chan<T>(n)\n");
    printf("           sum(l) join(l,sep) range(a,b) ok(v) err(m) some(v) none() int/float/str/bool(x)\n");
    printf("METHODS    str: len upper lower trim replace split contains starts_with ends_with\n");
    printf("             index_of slice substr repeat char_at to_int to_float is_empty\n");
    printf("           List: push pop get set insert len clear clone slice reverse join filter\n");
    printf("             map sort_by for_each contains index_of is_empty\n");
    printf("           Map: set get get_or has delete len keys values is_empty\n");
    printf("           Option: is_some is_none unwrap unwrap_or\n");
    printf("           Regex: is_match find find_all replace_all\n");
    printf("           WebSocket: send send_binary close\n");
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
    printf("  libcurl/TLS      : %s\n", curl_available() ? "available" : "unavailable (outbound http disabled)");
    char z3[PATH_MAX];
    int have_z3 = find_in_path("z3", z3, sizeof z3);
    printf("  Z3 SMT solver    : %s\n", have_z3 ? z3 : "unavailable (--prove falls back)");
    char clang[PATH_MAX];
    int have_clang = find_in_path("clang", clang, sizeof clang);
    int have_wasi = access("/usr/include/wasm32-wasi/stdio.h", R_OK) == 0 ||
                    access("/usr/share/wasi-sysroot/include/stdio.h", R_OK) == 0;
    char wasmld[PATH_MAX];
    int have_wasmld = find_in_path("wasm-ld", wasmld, sizeof wasmld) ||
                      find_in_path("wasm-ld-19", wasmld, sizeof wasmld) ||
                      find_in_path("wasm-ld-18", wasmld, sizeof wasmld);
    printf("  WebAssembly      : %s\n",
           have_clang && have_wasi && have_wasmld ? "ready (wasm32-wasi)" :
           have_clang && have_wasi ? "wasi-libc found, wasm-ld missing" :
           have_clang ? "clang found, wasi-libc missing" : "unavailable");
    printf("  status           : %s\n",
           have ? (asan && curl_available() && have_z3 ? "ready" : "ready (optional tooling missing)")
                : "not ready");
    return have ? 0 : 1;
}

/* ------------------------------------------------------------- packages -- */
/* A deliberately small content-addressed package cache. No central registry:
 * a dependency is identified by its Git URL, resolved revision and tree hash. */
typedef struct {
    uint32_t h[8];
    uint64_t bits;
    unsigned char buf[64];
    size_t n;
} Sha256;

static uint32_t rotr32(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

static void sha256_block(Sha256 *s, const unsigned char *p) {
    static const uint32_t K[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b,
        0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01,
        0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7,
        0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc,
        0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152,
        0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
        0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc,
        0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819,
        0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08,
        0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f,
        0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
        0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
    uint32_t w[64];
    for (int i = 0; i < 16; i++)
        w[i] = ((uint32_t)p[i * 4] << 24) | ((uint32_t)p[i * 4 + 1] << 16) |
               ((uint32_t)p[i * 4 + 2] << 8) | p[i * 4 + 3];
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = s->h[0], b = s->h[1], c = s->h[2], d = s->h[3];
    uint32_t e = s->h[4], f = s->h[5], g = s->h[6], h = s->h[7];
    for (int i = 0; i < 64; i++) {
        uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        uint32_t ch = (e & f) ^ (~e & g);
        uint32_t t1 = h + S1 + ch + K[i] + w[i];
        uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = S0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    s->h[0] += a; s->h[1] += b; s->h[2] += c; s->h[3] += d;
    s->h[4] += e; s->h[5] += f; s->h[6] += g; s->h[7] += h;
}

static void sha256_init(Sha256 *s) {
    s->h[0] = 0x6a09e667; s->h[1] = 0xbb67ae85; s->h[2] = 0x3c6ef372;
    s->h[3] = 0xa54ff53a; s->h[4] = 0x510e527f; s->h[5] = 0x9b05688c;
    s->h[6] = 0x1f83d9ab; s->h[7] = 0x5be0cd19;
    s->bits = 0;
    s->n = 0;
}

static void sha256_update(Sha256 *s, const void *data, size_t len) {
    const unsigned char *p = (const unsigned char *)data;
    s->bits += (uint64_t)len * 8;
    while (len) {
        size_t take = 64 - s->n;
        if (take > len) take = len;
        memcpy(s->buf + s->n, p, take);
        s->n += take;
        p += take;
        len -= take;
        if (s->n == 64) {
            sha256_block(s, s->buf);
            s->n = 0;
        }
    }
}

static void sha256_final(Sha256 *s, char out[65]) {
    uint64_t bits = s->bits;
    unsigned char pad = 0x80;
    sha256_update(s, &pad, 1);
    unsigned char zero = 0;
    while (s->n != 56) sha256_update(s, &zero, 1);
    unsigned char len[8];
    for (int i = 0; i < 8; i++) len[7 - i] = (unsigned char)(bits >> (i * 8));
    sha256_update(s, len, 8);
    static const char hex[] = "0123456789abcdef";
    for (int i = 0; i < 8; i++)
        for (int j = 0; j < 4; j++) {
            out[i * 8 + j * 2] = hex[(s->h[i] >> (28 - j * 8)) & 0xf];
            out[i * 8 + j * 2 + 1] = hex[(s->h[i] >> (24 - j * 8)) & 0xf];
        }
    out[64] = 0;
}

typedef struct {
    char **items;
    int n, cap;
} PathList;

static void pathlist_add(PathList *l, const char *p) {
    if (l->n == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 64;
        l->items = (char **)realloc(l->items, sizeof(char *) * (size_t)l->cap);
    }
    l->items[l->n++] = strdup(p);
}

static int cmp_path(const void *a, const void *b) {
    return strcmp(*(char *const *)a, *(char *const *)b);
}

static void walk_files(const char *root, const char *rel, PathList *out) {
    char dir[PATH_MAX];
    if (*rel) snprintf(dir, sizeof dir, "%s/%s", root, rel);
    else snprintf(dir, sizeof dir, "%s", root);
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (!strcmp(e->d_name, ".git")) continue;
        char child[PATH_MAX * 2], relchild[PATH_MAX * 2];
        snprintf(child, sizeof child, "%s/%s", dir, e->d_name);
        if (*rel) snprintf(relchild, sizeof relchild, "%s/%s", rel, e->d_name);
        else snprintf(relchild, sizeof relchild, "%s", e->d_name);
        struct stat st;
        if (stat(child, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) walk_files(root, relchild, out);
        else if (S_ISREG(st.st_mode)) pathlist_add(out, relchild);
    }
    closedir(d);
}

static int pkg_tree_hash(const char *dir, char out[65]) {
    PathList list;
    memset(&list, 0, sizeof list);
    walk_files(dir, "", &list);
    qsort(list.items, (size_t)list.n, sizeof(char *), cmp_path);
    Sha256 s;
    sha256_init(&s);
    for (int i = 0; i < list.n; i++) {
        char path[PATH_MAX];
        snprintf(path, sizeof path, "%s/%s", dir, list.items[i]);
        size_t len = 0;
        char *data = read_file(path, &len);
        sha256_update(&s, list.items[i], strlen(list.items[i]));
        sha256_update(&s, "\0", 1);
        if (data) sha256_update(&s, data, len);
        free(data);
        free(list.items[i]);
    }
    free(list.items);
    sha256_final(&s, out);
    return 0;
}

static void rm_rf(const char *path) {
    char tool[PATH_MAX];
    if (!find_in_path("rm", tool, sizeof tool)) return;
    char *argv[] = {tool, "-rf", "--", (char *)path, NULL};
    (void)run_cmd(argv);
}

static const char *pkg_root(void) {
    static char buf[PATH_MAX];
    if (buf[0]) return buf;
    const char *x = getenv("LYN_PKG_DIR");
    if (x && *x) snprintf(buf, sizeof buf, "%s", x);
    else {
        const char *h = getenv("LYN_HOME");
        if (h && *h) snprintf(buf, sizeof buf, "%s/pkg", h);
        else {
            const char *home = getenv("HOME");
            if (home && *home)
                snprintf(buf, sizeof buf, "%s/.local/share/lyn/pkg", home);
            else snprintf(buf, sizeof buf, "/tmp/lyn-pkg");
        }
    }
    if (mkdir_p(buf) != 0) snprintf(buf, sizeof buf, "/tmp/lyn-pkg");
    mkdir_p(buf);
    return buf;
}

static int pkg_find_dir(const char *name, char *out, size_t cap) {
    DIR *d = opendir(pkg_root());
    if (!d) return 0;
    struct dirent *e;
    size_t n = strlen(name);
    while ((e = readdir(d)) != NULL) {
        if (!strncmp(e->d_name, name, n) &&
            (e->d_name[n] == 0 || e->d_name[n] == '-')) {
            char full[PATH_MAX * 2];
            snprintf(full, sizeof full, "%s/%s", pkg_root(), e->d_name);
            copy_path(out, cap, full);
            closedir(d);
            return 1;
        }
    }
    closedir(d);
    return 0;
}

static int pkg_resolve(const char *name, char *out, size_t cap) {
    char dir[PATH_MAX];
    if (!pkg_find_dir(name, dir, sizeof dir)) return 0;
    const char *base = strrchr(name, '.');
    base = base ? base + 1 : name;
    const char *cands[] = {"src/lib.lyn", "lib.lyn", "src/main.lyn", NULL};
    for (int i = 0; cands[i]; i++) {
        char p[PATH_MAX * 2];
        snprintf(p, sizeof p, "%s/%s", dir, cands[i]);
        if (is_file(p)) {
            if (!realpath(p, out)) copy_path(out, cap, p);
            return 1;
        }
    }
    char p[PATH_MAX * 2];
    snprintf(p, sizeof p, "%s/src/%s.lyn", dir, base);
    if (is_file(p)) {
        if (!realpath(p, out)) copy_path(out, cap, p);
        return 1;
    }
    snprintf(p, sizeof p, "%s/%s.lyn", dir, base);
    if (is_file(p)) {
        if (!realpath(p, out)) copy_path(out, cap, p);
        return 1;
    }
    return 0;
}

static void pkg_name_from_url(const char *url, char *out, size_t cap) {
    const char *p = strrchr(url, '/');
    p = p ? p + 1 : url;
    size_t n = strlen(p);
    if (n > 4 && !strcmp(p + n - 4, ".git")) n -= 4;
    if (!n) {
        snprintf(out, cap, "package");
        return;
    }
    size_t j = 0;
    for (size_t i = 0; i < n && j + 1 < cap; i++) {
        char c = p[i];
        out[j++] = (c == '-' || c == '_' || (c >= 'a' && c <= 'z') ||
                    (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))
                       ? c : '_';
    }
    out[j] = 0;
}

static int pkg_clone(const char *url, const char *tag, char *tmp, size_t cap) {
    char full[PATH_MAX * 2];
    snprintf(full, sizeof full, "%s/.tmp-%d", pkg_root(), (int)getpid());
    copy_path(tmp, cap, full);
    rm_rf(tmp);
    char cmd[PATH_MAX * 3];
    if (tag && *tag)
        snprintf(cmd, sizeof cmd, "git clone --depth 1 --branch '%s' -- '%s' '%s'",
                 tag, url, tmp);
    else
        snprintf(cmd, sizeof cmd, "git clone --depth 1 -- '%s' '%s'", url, tmp);
    return system(cmd) == 0 ? 0 : 1;
}

static void pkg_rev(const char *dir, char *out, size_t cap) {
    char cmd[PATH_MAX * 2];
    snprintf(cmd, sizeof cmd, "git -C '%s' rev-parse HEAD 2>/dev/null", dir);
    out[0] = 0;
    FILE *f = popen(cmd, "r");
    if (!f) return;
    if (fgets(out, (int)cap, f)) out[strcspn(out, "\n")] = 0;
    pclose(f);
}

static void pkg_lock_append(const char *name, const char *url, const char *tag,
                            const char *rev, const char *hash,
                            const char *path) {
    FILE *f = fopen("lyn.lock", "a");
    if (!f) return;
    fprintf(f, "[[package]]\nname = \"%s\"\ngit = \"%s\"\n", name, url);
    if (tag && *tag) fprintf(f, "tag = \"%s\"\n", tag);
    fprintf(f, "rev = \"%s\"\nhash = \"sha256:%s\"\npath = \"%s\"\n\n", rev,
            hash, path);
    fclose(f);
}

static void pkg_toml_add(const char *name, const char *url, const char *tag) {
    size_t len = 0;
    char *src = read_file("lyn.toml", &len);
    if (!src) return;
    char needle[256];
    snprintf(needle, sizeof needle, "%s = {", name);
    if (!strstr(src, needle)) {
        Buf b;
        buf_init(&b);
        buf_puts(&b, src);
        if (!strstr(src, "[dependencies]")) buf_puts(&b, "\n[dependencies]\n");
        if (tag && *tag)
            buf_printf(&b, "%s = { git = \"%s\", tag = \"%s\" }\n", name, url, tag);
        else
            buf_printf(&b, "%s = { git = \"%s\" }\n", name, url);
        write_file("lyn.toml", b.data, b.len);
        buf_free(&b);
    }
    free(src);
}

static int pkg_install(const char *name, const char *url, const char *tag,
                       int write_toml) {
    char tmp[PATH_MAX], hash[65], rev[128], dest[PATH_MAX * 2];
    if (pkg_clone(url, tag, tmp, sizeof tmp) != 0) {
        fprintf(stderr, "lyn: cannot clone %s\n", url);
        return 1;
    }
    pkg_tree_hash(tmp, hash);
    pkg_rev(tmp, rev, sizeof rev);
    snprintf(dest, sizeof dest, "%s/%s-%.16s", pkg_root(), name, hash);
    if (is_dir(dest)) rm_rf(tmp);
    else if (rename(tmp, dest) != 0) {
        fprintf(stderr, "lyn: cannot install package into %s\n", dest);
        rm_rf(tmp);
        return 1;
    }
    pkg_lock_append(name, url, tag, rev, hash, dest);
    if (write_toml) pkg_toml_add(name, url, tag);
    printf("lyn: %s %s -> %s\n", name, rev[0] ? rev : "unknown", dest);
    return 0;
}

static int cmd_add(const char *spec) {
    char url[PATH_MAX], tag[256] = "";
    snprintf(url, sizeof url, "%s", spec);
    char *at = strrchr(url, '@');
    if (at && strchr(at, '/') == NULL && at != url) {
        *at = 0;
        snprintf(tag, sizeof tag, "%s", at + 1);
    }
    char name[128];
    pkg_name_from_url(url, name, sizeof name);
    return pkg_install(name, url, tag, 1);
}

static int pkg_verify_offline(void) {
    size_t len = 0;
    char *src = read_file("lyn.lock", &len);
    if (!src) return 0;
    int rc = 0;
    char cur_path[PATH_MAX * 2] = "", cur_hash[65] = "";
    char *save = NULL;
    for (char *line = strtok_r(src, "\n", &save); line;
         line = strtok_r(NULL, "\n", &save)) {
        if (strstr(line, "[[package]]")) {
            cur_path[0] = cur_hash[0] = 0;
            continue;
        }
        char *h = strstr(line, "hash = \"sha256:");
        if (h) {
            h += 15;
            char *q = strchr(h, '"');
            if (q) snprintf(cur_hash, sizeof cur_hash, "%.*s", (int)(q - h), h);
        }
        char *p = strstr(line, "path = \"");
        if (p) {
            p += 8;
            char *q = strchr(p, '"');
            if (q) snprintf(cur_path, sizeof cur_path, "%.*s", (int)(q - p), p);
            if (cur_path[0] && cur_hash[0]) {
                char got[65];
                if (!is_dir(cur_path) || pkg_tree_hash(cur_path, got) != 0 ||
                    strcmp(got, cur_hash)) {
                    fprintf(stderr, "lyn: offline verification failed for %s\n",
                            cur_path);
                    rc = 1;
                }
            }
        }
    }
    free(src);
    return rc;
}
static int cmd_fetch(void) {
    size_t len = 0;
    char *src = read_file("lyn.toml", &len);
    if (!src) {
        fprintf(stderr, "lyn: lyn.toml not found\n");
        return 1;
    }
    int rc = 0;
    char *save = NULL;
    for (char *line = strtok_r(src, "\n", &save); line;
         line = strtok_r(NULL, "\n", &save)) {
        char *eq = strstr(line, "= {");
        char *git = strstr(line, "git = \"");
        if (!eq || !git) continue;
        char name[128];
        size_t n = (size_t)(eq - line);
        while (n && (line[n - 1] == ' ' || line[n - 1] == '\t')) n--;
        if (!n || n >= sizeof name) continue;
        snprintf(name, sizeof name, "%.*s", (int)n, line);
        git += 7;
        char *ge = strchr(git, '"');
        if (!ge) continue;
        char url[PATH_MAX], tag[256] = "";
        snprintf(url, sizeof url, "%.*s", (int)(ge - git), git);
        char *t = strstr(ge, "tag = \"");
        if (t) {
            t += 7;
            char *te = strchr(t, '"');
            if (te) snprintf(tag, sizeof tag, "%.*s", (int)(te - t), t);
        }
        char dir[PATH_MAX];
        if (!pkg_find_dir(name, dir, sizeof dir)) {
            if (pkg_install(name, url, tag, 0) != 0) rc = 1;
        } else {
            printf("lyn: %s cached at %s\n", name, dir);
        }
    }
    free(src);
    return rc;
}


/* --------------------------------------------------------------- update --- */
/* Self-update is deliberately dependency-light: it uses the host curl/wget
 * and tar, verifies the published SHA-256, and swaps files with rename(2)
 * inside the target filesystem. The running binary is never overwritten in
 * place, so Linux and macOS do not hit ETXTBSY. */

static const char *update_basename(const char *p) {
    const char *s = strrchr(p, '/');
    return s ? s + 1 : p;
}

static void tag_without_v(const char *in, char *out, size_t cap) {
    const char *p = in ? in : "";
    while (*p == 'v' || *p == 'V') p++;
    snprintf(out, cap, "%s", p);
}

static int version_cmp(const char *a, const char *b) {
    int av[3] = {0, 0, 0}, bv[3] = {0, 0, 0};
    char an[256], bn[256];
    tag_without_v(a, an, sizeof an);
    tag_without_v(b, bn, sizeof bn);
    sscanf(an, "%d.%d.%d", &av[0], &av[1], &av[2]);
    sscanf(bn, "%d.%d.%d", &bv[0], &bv[1], &bv[2]);
    for (int i = 0; i < 3; i++) {
        if (av[i] < bv[i]) return -1;
        if (av[i] > bv[i]) return 1;
    }
    return 0;
}

static int valid_tag(const char *tag) {
    if (!tag || !*tag) return 0;
    for (const char *p = tag; *p; p++)
        if (!isalnum((unsigned char)*p) && *p != '.' && *p != '-' && *p != '_')
            return 0;
    return 1;
}

static int normalize_tag(const char *in, char *out, size_t cap) {
    if (!in || !*in || strlen(in) + 2 > cap) return -1;
    if (in[0] == 'v' || in[0] == 'V')
        snprintf(out, cap, "%s", in);
    else
        snprintf(out, cap, "v%s", in);
    return valid_tag(out) ? 0 : -1;
}

static int make_update_temp(char *out, size_t cap) {
    const char *tmp = getenv("TMPDIR");
    if (!tmp || !*tmp) tmp = "/tmp";
    snprintf(out, cap, "%s/lyn-update-XXXXXX", tmp);
    return mkdtemp(out) ? 0 : -1;
}

static int sha256_file(const char *path, char out[65]) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    Sha256 s;
    sha256_init(&s);
    unsigned char buf[8192];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) sha256_update(&s, buf, n);
    int bad = ferror(f);
    fclose(f);
    if (bad) return -1;
    sha256_final(&s, out);
    return 0;
}

static int download_file(const char *url, const char *out) {
    char tool[PATH_MAX];
    if (find_in_path("curl", tool, sizeof tool)) {
        char *argv[] = {tool, "-fsSL", "--retry", "2", "--connect-timeout",
                        "15", "-o", (char *)out, (char *)url, NULL};
        return run_cmd(argv);
    }
    if (find_in_path("wget", tool, sizeof tool)) {
        char *argv[] = {tool, "-qO", (char *)out, (char *)url, NULL};
        return run_cmd(argv);
    }
    fprintf(stderr, "lyn: curl or wget is required to update\n");
    return -1;
}

static int fetch_latest_tag(char *out, size_t cap) {
    const char *api = getenv("LYN_API_URL");
    const char *repo = getenv("LYN_REPO");
    if (!api || !*api) api = "https://api.github.com";
    if (!repo || !*repo) repo = "Exelyn-Research/lyn-lang";
    char base[PATH_MAX];
    snprintf(base, sizeof base, "%s", api);
    size_t n = strlen(base);
    while (n > 0 && base[n - 1] == '/') base[--n] = 0;

    char url[PATH_MAX * 3];
    snprintf(url, sizeof url, "%s/repos/%s/releases/latest", base, repo);

    char tmp[PATH_MAX];
    if (make_update_temp(tmp, sizeof tmp) != 0) {
        fprintf(stderr, "lyn: cannot create a temporary directory\n");
        return -1;
    }
    char meta[PATH_MAX * 3];
    snprintf(meta, sizeof meta, "%s/release.json", tmp);
    if (download_file(url, meta) != 0) {
        fprintf(stderr, "lyn: cannot query releases at %s\n", url);
        rm_rf(tmp);
        return -1;
    }
    size_t len = 0;
    char *json = read_file(meta, &len);
    if (!json) {
        fprintf(stderr, "lyn: release metadata is empty\n");
        rm_rf(tmp);
        return -1;
    }
    char *p = strstr(json, "\"tag_name\"");
    char *tag = NULL;
    if (p) {
        p = strchr(p, ':');
        if (p) p = strchr(p, '"');
        if (p) {
            char *end = strchr(p + 1, '"');
            if (end && (size_t)(end - p - 1) < cap) {
                *end = 0;
                tag = p + 1;
            }
        }
    }
    if (!tag || !*tag) {
        fprintf(stderr, "lyn: release metadata has no tag_name\n");
        free(json);
        rm_rf(tmp);
        return -1;
    }
    snprintf(out, cap, "%s", tag);
    free(json);
    rm_rf(tmp);
    return 0;
}

static void expand_release_template(const char *tpl, const char *tag,
                                    const char *asset, Buf *out) {
    const char *p = tpl;
    while (*p) {
        if (!strncmp(p, "{tag}", 5)) {
            buf_puts(out, tag);
            p += 5;
        } else if (!strncmp(p, "{version}", 9)) {
            const char *v = tag;
            while (*v == 'v' || *v == 'V') v++;
            buf_puts(out, v);
            p += 9;
        } else if (!strncmp(p, "{asset}", 7)) {
            buf_puts(out, asset);
            p += 7;
        } else {
            buf_putc(out, *p++);
        }
    }
}

static const char *release_asset(void) {
    const char *override = getenv("LYN_RELEASE_ASSET");
    if (override && *override) return override;
#if defined(__APPLE__)
# if defined(__aarch64__) || defined(__arm64__)
    return "lyn-darwin-arm64.tar.gz";
# else
    return "lyn-darwin-x86_64.tar.gz";
# endif
#elif defined(__aarch64__) || defined(__arm64__)
    return "lyn-linux-aarch64.tar.gz";
#else
    return "lyn-linux-x86_64.tar.gz";
#endif
}

static void release_urls(const char *tag, char *archive, size_t acap,
                         char *checksum, size_t ccap) {
    const char *asset = release_asset();
    const char *repo = getenv("LYN_REPO");
    const char *override = getenv("LYN_RELEASE_URL");
    const char *api = getenv("LYN_API_URL");
    if (!repo || !*repo) repo = "Exelyn-Research/lyn-lang";

    Buf b;
    buf_init(&b);
    if (override && *override) {
        size_t n = strlen(override);
        if (override[n - 1] == '/') {
            buf_puts(&b, override);
            buf_puts(&b, asset);
        } else {
            expand_release_template(override, tag, asset, &b);
        }
    } else if (api && *api && strcmp(api, "https://api.github.com") != 0) {
        char base[PATH_MAX];
        snprintf(base, sizeof base, "%s", api);
        size_t n = strlen(base);
        while (n > 0 && base[n - 1] == '/') base[--n] = 0;
        buf_printf(&b, "%s/releases/download/%s/%s", base, tag, asset);
    } else {
        buf_printf(&b, "https://github.com/%s/releases/download/%s/%s",
                   repo, tag, asset);
    }
    snprintf(archive, acap, "%s", b.data ? b.data : "");
    snprintf(checksum, ccap, "%s.sha256", archive);
    buf_free(&b);
}

static int verify_checksum(const char *archive, const char *checksum_path) {
    size_t len = 0;
    char *text = read_file(checksum_path, &len);
    if (!text) {
        fprintf(stderr, "lyn: cannot read checksum file %s\n", checksum_path);
        return -1;
    }
    char *p = text;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (!strncmp(p, "sha256:", 7)) p += 7;
    char expected[65];
    size_t n = 0;
    while (n < 64 && p[n] && strchr("0123456789abcdefABCDEF", p[n])) n++;
    if (n != 64) {
        fprintf(stderr, "lyn: checksum file is malformed\n");
        free(text);
        return -1;
    }
    for (size_t i = 0; i < 64; i++)
        expected[i] = (char)tolower((unsigned char)p[i]);
    expected[64] = 0;
    char actual[65];
    if (sha256_file(archive, actual) != 0) {
        fprintf(stderr, "lyn: cannot hash %s\n", archive);
        free(text);
        return -1;
    }
    if (strcmp(expected, actual) != 0) {
        fprintf(stderr, "lyn: checksum verification failed for %s\n", archive);
        fprintf(stderr, "lyn: expected %s, got %s\n", expected, actual);
        free(text);
        return -1;
    }
    free(text);
    return 0;
}

static int find_release_root(const char *tmp, char *out, size_t cap) {
    char cand[PATH_MAX * 3];
    snprintf(cand, sizeof cand, "%s/bin/lyn", tmp);
    if (is_file(cand)) {
        snprintf(out, cap, "%s", tmp);
        return 0;
    }
    DIR *d = opendir(tmp);
    if (!d) return -1;
    struct dirent *e;
    int found = -1;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        snprintf(cand, sizeof cand, "%s/%s/bin/lyn", tmp, e->d_name);
        if (is_file(cand)) {
            snprintf(out, cap, "%s/%s", tmp, e->d_name);
            found = 0;
            break;
        }
    }
    closedir(d);
    return found;
}

static int copy_file_mode(const char *src, const char *dst, mode_t mode) {
    size_t len = 0;
    char *data = read_file(src, &len);
    if (!data) return -1;
    int rc = write_file(dst, data, len);
    free(data);
    if (rc != 0) return -1;
    if (chmod(dst, mode) != 0) return -1;
    return 0;
}

static int atomic_install_file(const char *src, const char *dst, mode_t mode) {
    char tmp[PATH_MAX * 3];
    snprintf(tmp, sizeof tmp, "%s.lyn-new.%ld", dst, (long)getpid());
    unlink(tmp);
    if (copy_file_mode(src, tmp, mode) != 0) {
        unlink(tmp);
        return -1;
    }
    if (rename(tmp, dst) != 0) {
        fprintf(stderr, "lyn: cannot replace %s: %s\n", dst, strerror(errno));
        unlink(tmp);
        return -1;
    }
    return 0;
}

static int replace_dir(const char *src, const char *dst, const char *stage_root) {
    char stage[PATH_MAX * 4], backup[PATH_MAX * 4], tool[PATH_MAX];
    snprintf(stage, sizeof stage, "%s/%s", stage_root, update_basename(dst));
    snprintf(backup, sizeof backup, "%s.lyn-old.%ld", dst, (long)getpid());
    rm_rf(stage);
    if (!find_in_path("cp", tool, sizeof tool)) {
        fprintf(stderr, "lyn: cp is required to update\n");
        return -1;
    }
    char *cp_argv[] = {tool, "-R", (char *)src, stage, NULL};
    if (run_cmd(cp_argv) != 0) {
        fprintf(stderr, "lyn: cannot stage %s\n", src);
        return -1;
    }
    rm_rf(backup);
    int had = is_dir(dst);
    if (had && rename(dst, backup) != 0) {
        fprintf(stderr, "lyn: cannot move %s aside: %s\n", dst, strerror(errno));
        rm_rf(stage);
        return -1;
    }
    if (rename(stage, dst) != 0) {
        fprintf(stderr, "lyn: cannot install %s: %s\n", dst, strerror(errno));
        if (had) rename(backup, dst);
        rm_rf(stage);
        return -1;
    }
    if (had) rm_rf(backup);
    return 0;
}

static int detect_update_prefix(char *out, size_t cap) {
    const char *env = getenv("LYN_PREFIX");
    if (env && *env) {
        snprintf(out, cap, "%s", env);
        size_t n = strlen(out);
        while (n > 1 && out[n - 1] == '/') out[--n] = 0;
        return 0;
    }
    char exe[PATH_MAX], real[PATH_MAX];
    if (exe_path(exe, sizeof exe) != 0 || !realpath(exe, real)) {
        fprintf(stderr, "lyn: cannot locate the running binary\n");
        return -1;
    }
    char dir[PATH_MAX];
    snprintf(dir, sizeof dir, "%s", real);
    char *slash = strrchr(dir, '/');
    if (!slash) {
        fprintf(stderr, "lyn: cannot detect installation prefix; set LYN_PREFIX\n");
        return -1;
    }
    *slash = 0;
    if (strcmp(update_basename(dir), "bin") != 0) {
        fprintf(stderr, "lyn: cannot detect installation prefix; set LYN_PREFIX\n");
        return -1;
    }
    slash = strrchr(dir, '/');
    if (!slash) {
        fprintf(stderr, "lyn: cannot detect installation prefix; set LYN_PREFIX\n");
        return -1;
    }
    *slash = 0;
    if (!dir[0]) snprintf(dir, sizeof dir, "/");
    snprintf(out, cap, "%s", dir);
    return 0;
}

static int run_installed_doctor(const char *prefix) {
    char bin[PATH_MAX * 3], home[PATH_MAX * 3];
    snprintf(bin, sizeof bin, "%s/bin/lyn", prefix);
    snprintf(home, sizeof home, "%s/share/lyn", prefix);
    char *saved = NULL;
    const char *old = getenv("LYN_HOME");
    if (old) saved = strdup(old);
    setenv("LYN_HOME", home, 1);
    fflush(stdout);
    char *argv[] = {bin, "doctor", NULL};
    int rc = run_cmd(argv);
    if (saved) {
        setenv("LYN_HOME", saved, 1);
        free(saved);
    } else {
        unsetenv("LYN_HOME");
    }
    return rc;
}

static int install_release(const char *tag, const char *prefix, const char *tmp) {
    char archive_url[PATH_MAX * 3], checksum_url[PATH_MAX * 4];
    release_urls(tag, archive_url, sizeof archive_url,
                 checksum_url, sizeof checksum_url);
    char archive[PATH_MAX * 3], checksum[PATH_MAX * 4];
    const char *asset = release_asset();
    snprintf(archive, sizeof archive, "%s/%s", tmp, asset);
    snprintf(checksum, sizeof checksum, "%s/%s.sha256", tmp, asset);
    printf("lyn: downloading %s\n", archive_url);
    if (download_file(archive_url, archive) != 0) {
        fprintf(stderr, "lyn: cannot download release archive\n");
        return -1;
    }
    if (download_file(checksum_url, checksum) != 0) {
        fprintf(stderr, "lyn: cannot download checksum for %s\n", tag);
        return -1;
    }
    if (verify_checksum(archive, checksum) != 0) return -1;

    char tar[PATH_MAX];
    if (!find_in_path("tar", tar, sizeof tar)) {
        fprintf(stderr, "lyn: tar is required to update\n");
        return -1;
    }
    char *tar_argv[] = {tar, "-xzf", archive, "-C", (char *)tmp, NULL};
    if (run_cmd(tar_argv) != 0) {
        fprintf(stderr, "lyn: cannot extract release archive\n");
        return -1;
    }
    char root[PATH_MAX * 3];
    if (find_release_root(tmp, root, sizeof root) != 0) {
        fprintf(stderr, "lyn: release archive has no bin/lyn\n");
        return -1;
    }
    char src[PATH_MAX * 4];
    snprintf(src, sizeof src, "%s/runtime", root);
    if (!is_dir(src))
        snprintf(src, sizeof src, "%s/share/lyn/runtime", root);
    if (!is_dir(src)) {
        fprintf(stderr, "lyn: release archive has no runtime/\n");
        return -1;
    }
    char stdsrc[PATH_MAX * 4];
    snprintf(stdsrc, sizeof stdsrc, "%s/std", root);
    if (!is_dir(stdsrc))
        snprintf(stdsrc, sizeof stdsrc, "%s/share/lyn/std", root);
    if (!is_dir(stdsrc)) {
        fprintf(stderr, "lyn: release archive has no std/\n");
        return -1;
    }
    char spec[PATH_MAX * 4];
    snprintf(spec, sizeof spec, "%s/SPEC.md", root);
    if (!is_file(spec))
        snprintf(spec, sizeof spec, "%s/share/lyn/SPEC.md", root);
    if (!is_file(spec)) {
        fprintf(stderr, "lyn: release archive has no SPEC.md\n");
        return -1;
    }

    char bin_dir[PATH_MAX * 3], share[PATH_MAX * 3], stage_root[PATH_MAX * 4];
    snprintf(bin_dir, sizeof bin_dir, "%s/bin", prefix);
    snprintf(share, sizeof share, "%s/share/lyn", prefix);
    if (mkdir_p(bin_dir) != 0 || mkdir_p(share) != 0) {
        fprintf(stderr, "lyn: cannot create installation directories under %s\n", prefix);
        return -1;
    }
    snprintf(stage_root, sizeof stage_root, "%s/.update.%ld", share, (long)getpid());
    rm_rf(stage_root);
    if (mkdir_p(stage_root) != 0) {
        fprintf(stderr, "lyn: cannot create staging directory\n");
        return -1;
    }

    int rc = -1;
    char dst[PATH_MAX * 4];
    snprintf(dst, sizeof dst, "%s/runtime", share);
    if (replace_dir(src, dst, stage_root) != 0) goto done;
    snprintf(dst, sizeof dst, "%s/std", share);
    if (replace_dir(stdsrc, dst, stage_root) != 0) goto done;
    char editors[PATH_MAX * 4];
    snprintf(editors, sizeof editors, "%s/editors", root);
    if (!is_dir(editors))
        snprintf(editors, sizeof editors, "%s/share/lyn/editors", root);
    if (is_dir(editors)) {
        snprintf(dst, sizeof dst, "%s/editors", share);
        if (replace_dir(editors, dst, stage_root) != 0) goto done;
    }
    snprintf(dst, sizeof dst, "%s/SPEC.md", share);
    if (atomic_install_file(spec, dst, 0644) != 0) goto done;
    char newbin[PATH_MAX * 4];
    snprintf(newbin, sizeof newbin, "%s/bin/lyn", root);
    snprintf(dst, sizeof dst, "%s/lyn", bin_dir);
    if (atomic_install_file(newbin, dst, 0755) != 0) goto done;
    rc = 0;

done:
    rm_rf(stage_root);
    return rc;
}

static int cmd_update(int check, const char *requested) {
    char target[256];
    int pinned = requested && *requested;
    if (pinned) {
        if (normalize_tag(requested, target, sizeof target) != 0) {
            fprintf(stderr, "lyn: invalid version tag\n");
            return 1;
        }
    } else if (fetch_latest_tag(target, sizeof target) != 0) {
        return 1;
    }
    if (!valid_tag(target)) {
        fprintf(stderr, "lyn: release tag is not valid\n");
        return 1;
    }

    int cmp = version_cmp(target, LYN_VERSION);
    if (cmp == 0) {
        printf("lyn %s is already up to date\n", LYN_VERSION);
        return 0;
    }
    if (!pinned && cmp < 0) {
        printf("lyn %s is already up to date\n", LYN_VERSION);
        return 0;
    }
    if (check) {
        if (pinned)
            printf("lyn %s is installed; %s is requested\n", LYN_VERSION, target);
        else
            printf("lyn %s can update to %s\n", LYN_VERSION, target);
        return 0;
    }

    char prefix[PATH_MAX];
    if (detect_update_prefix(prefix, sizeof prefix) != 0) return 1;
    printf("lyn: %s %s\n", cmp > 0 ? "updating to" : "switching to", target);

    char tmp[PATH_MAX];
    if (make_update_temp(tmp, sizeof tmp) != 0) {
        fprintf(stderr, "lyn: cannot create a temporary directory\n");
        return 1;
    }
    int rc = install_release(target, prefix, tmp);
    rm_rf(tmp);
    if (rc != 0) return 1;

    printf("lyn: updated %s/bin/lyn\n", prefix);
    printf("lyn: running doctor\n");
    return run_installed_doctor(prefix) == 0 ? 0 : 1;
}


/* --------------------------------------------------------------- tests --- */
typedef struct {
    char **items;
    int n, cap;
} StrList;

static void strlist_add(StrList *l, const char *s) {
    if (l->n == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 16;
        l->items = (char **)realloc(l->items, sizeof(char *) * (size_t)l->cap);
    }
    l->items[l->n++] = strdup(s);
}

static int has_suffix(const char *s, const char *suf) {
    size_t n = strlen(s), m = strlen(suf);
    return n >= m && strcmp(s + n - m, suf) == 0;
}

static int collect_lyn_files(const char *path, StrList *out) {
    struct stat st;
    if (stat(path, &st) != 0) return -1;
    if (S_ISREG(st.st_mode)) {
        if (has_suffix(path, ".lyn")) strlist_add(out, path);
        return 0;
    }
    if (!S_ISDIR(st.st_mode)) return 0;
    DIR *d = opendir(path);
    if (!d) return -1;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (!strcmp(ent->d_name, ".") || !strcmp(ent->d_name, "..") ||
            !strcmp(ent->d_name, ".git") || !strcmp(ent->d_name, ".build") ||
            !strcmp(ent->d_name, "build") || !strcmp(ent->d_name, "target") ||
            !strcmp(ent->d_name, "node_modules") || !strcmp(ent->d_name, "data"))
            continue;
        char child[PATH_MAX];
        snprintf(child, sizeof child, "%s/%s", path, ent->d_name);
        collect_lyn_files(child, out);
    }
    closedir(d);
    return 0;
}

static char *capture_verify_json(Diags *d, const char *path, size_t *out_len) {
    FILE *f = tmpfile();
    if (!f) return NULL;
    diags_print_json(d, path, f);
    if (fflush(f) != 0 || fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }
    long n = ftell(f);
    if (n < 0 || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return NULL;
    }
    char *buf = (char *)malloc((size_t)n + 1);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    size_t got = fread(buf, 1, (size_t)n, f);
    fclose(f);
    buf[got] = 0;
    if (out_len) *out_len = got;
    return buf;
}

static void free_verify_docs(char **docs, size_t *lens, int n) {
    for (int i = 0; i < n; i++) free(docs[i]);
    free(docs);
    free(lens);
}

static int cmd_verify_dir(const char *path, int ai_json, int prove) {
    StrList files;
    memset(&files, 0, sizeof files);
    if (collect_lyn_files(path, &files) != 0 || files.n == 0) {
        fprintf(stderr, "lyn: no .lyn files found under %s\n", path);
        free(files.items);
        if (ai_json) {
            printf("{\n  \"tool\": \"lyn\",\n  \"version\": \"%s\",\n"
                   "  \"files\": [],\n  \"ok\": false\n}\n", LYN_VERSION);
        }
        return 1;
    }

    char **docs = NULL;
    size_t *lens = NULL;
    if (ai_json) {
        docs = (char **)calloc((size_t)files.n, sizeof(char *));
        lens = (size_t *)calloc((size_t)files.n, sizeof(size_t));
        if (!docs || !lens) {
            free(docs);
            free(lens);
            free(files.items);
            fprintf(stderr, "lyn: out of memory\n");
            return 1;
        }
    }

    int failures = 0;
    int total_errors = 0;
    int total_warnings = 0;
    for (int i = 0; i < files.n; i++) {
        Compile c;
        int rc = compile_file(files.items[i], &c, 0, 1);
        if (ai_json) {
            docs[i] = capture_verify_json(&c.diags, files.items[i], &lens[i]);
        } else {
            printf("== %s ==\n", files.items[i]);
            diags_print_human(&c.diags, files.items[i]);
        }
        total_errors += c.diags.errors;
        total_warnings += c.diags.warnings;
        if (rc == 0 && prove) {
            if (ai_json) {
                FILE *sink = tmpfile();
                int prc = prove_program_to(&c.arena, c.prog, 1, sink ? sink : stdout);
                if (sink) fclose(sink);
                if (prc != 0) rc = prc;
            } else {
                int prc = prove_program(&c.arena, c.prog, 0);
                if (prc != 0) rc = prc;
            }
        }
        if (rc != 0) failures++;
        arena_free(&c.arena);
    }

    if (ai_json) {
        printf("{\n  \"tool\": \"lyn\",\n  \"version\": \"%s\",\n"
               "  \"files\": [\n", LYN_VERSION);
        for (int i = 0; i < files.n; i++) {
            if (i) printf(",\n");
            printf("    ");
            if (docs[i]) fwrite(docs[i], 1, lens[i], stdout);
            else printf("{\"ok\":false,\"errors\":1,\"diagnostics\":[]}");
        }
        printf("\n  ],\n  \"errors\": %d,\n  \"warnings\": %d,\n  \"ok\": %s\n}\n",
               total_errors, total_warnings, failures == 0 ? "true" : "false");
        free_verify_docs(docs, lens, files.n);
    } else {
        printf("lyn: verified %d file(s) under %s — %d error(s), %d warning(s)\n",
               files.n, path, total_errors, total_warnings);
    }
    for (int i = 0; i < files.n; i++) free(files.items[i]);
    free(files.items);
    return failures == 0 ? 0 : 1;
}

static int cmd_verify(const char *path, int ai_json, int prove) {
    struct stat st;
    if (stat(path, &st) == 0 && S_ISDIR(st.st_mode))
        return cmd_verify_dir(path, ai_json, prove);
    return cmd_verify_file(path, ai_json, prove);
}

static int cmd_test(const char *path, int fuzz, int asan) {
    StrList files;
    memset(&files, 0, sizeof files);
    if (collect_lyn_files(path, &files) != 0 || files.n == 0) {
        fprintf(stderr, "lyn: no .lyn files found under %s\n", path);
        free(files.items);
        return 1;
    }
    char cache[1024];
    snprintf(cache, sizeof cache, "%s", cache_root());
    mkdir_p(cache);
    int failures = 0;
    for (int i = 0; i < files.n; i++) {
        char out[PATH_MAX * 2];
        snprintf(out, sizeof out, "%s/lyn-test-%d-%d", cache, (int)getpid(), i);
        printf("== %s ==\n", files.items[i]);
        fflush(stdout);
        int rc = cmd_build_mode(files.items[i], out, 0, asan, 0, 1, fuzz);
        if (rc != 0) {
            failures++;
            continue;
        }
        pid_t pid = fork();
        if (pid == 0) {
            setenv("LYN_PROG_NAME", files.items[i], 1);
            char *args[] = {out, NULL};
            execv(out, args);
            _exit(127);
        }
        int status = 0;
        waitpid(pid, &status, 0);
        if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) failures++;
        remove(out);
    }
    for (int i = 0; i < files.n; i++) free(files.items[i]);
    free(files.items);
    if (failures) {
        fprintf(stderr, "lyn: %d test target(s) failed\n", failures);
        return 1;
    }
    printf("lyn: %d test target(s) passed\n", files.n);
    return 0;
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
    if (!strcmp(cmd, "lsp")) return lsp_run();
    if (!strcmp(cmd, "update") || !strcmp(cmd, "upgrade")) {
        int check = 0;
        const char *version = NULL;
        for (int i = 2; i < argc; i++) {
            if (!strcmp(argv[i], "--check")) {
                check = 1;
            } else if (!strcmp(argv[i], "--version") && i + 1 < argc) {
                version = argv[++i];
            } else if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
                printf("usage: lyn update [--check] [--version <tag>]\n");
                printf("       lyn upgrade [--check] [--version <tag>]\n");
                return 0;
            } else {
                fprintf(stderr, "lyn: unknown update option `%s`\n", argv[i]);
                return 1;
            }
        }
        return cmd_update(check, version);
    }
    if (!strcmp(cmd, "add")) {
        if (argc < 3) {
            fprintf(stderr, "lyn: add needs a git URL\n");
            return 1;
        }
        return cmd_add(argv[2]);
    }
    if (!strcmp(cmd, "fetch")) return cmd_fetch();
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
        int ai = 0, prove = 0;
        for (int i = 3; i < argc; i++) {
            if (!strcmp(argv[i], "--ai-json")) ai = 1;
            else if (!strcmp(argv[i], "--prove")) prove = 1;
        }
        return cmd_verify(argv[2], ai, prove);
    }
    if (!strcmp(cmd, "test")) {
        const char *path = argc > 2 && argv[2][0] != '-' ? argv[2] : ".";
        int fuzz = 0, asan = 0;
        for (int i = 2; i < argc; i++) {
            if (!strcmp(argv[i], "--fuzz") && i + 1 < argc)
                fuzz = atoi(argv[++i]);
            else if (!strcmp(argv[i], "--asan")) asan = 1;
            else if (!strcmp(argv[i], "--ai-json")) { /* runner output is line based */ }
            else if (argv[i][0] != '-' && strcmp(argv[i], path) != 0) path = argv[i];
        }
        return cmd_test(path, fuzz, asan);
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
            else if (!strcmp(argv[i], "--offline")) g_offline = 1;
            else if (!strcmp(argv[i], "--static")) g_static = 1;
            else if (!strcmp(argv[i], "--prove")) g_prove = 1;
            else if (!strcmp(argv[i], "--no-line-directives")) lyn_line_directives = 0;
            else if (!strcmp(argv[i], "--target") && i + 1 < argc) g_target = argv[++i];
            else if (!strcmp(argv[i], "--emit-c") && i + 1 < argc) g_emit_c = argv[++i];
            else if (!strcmp(argv[i], "--test")) {
                int fuzz = 0;
                if (i + 1 < argc && !strcmp(argv[i + 1], "--fuzz") && i + 2 < argc) {
                    fuzz = atoi(argv[i + 2]);
                    i += 2;
                }
                return cmd_build_mode(argv[2], out, release, asan, ubsan, 1, fuzz);
            }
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
            else if (!strcmp(argv[i], "--prove")) g_prove = 1;
            else if (!strcmp(argv[i], "--no-line-directives")) lyn_line_directives = 0;
            else if (!strcmp(argv[i], "--target") && i + 1 < argc) g_target = argv[++i];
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
