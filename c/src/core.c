#include "core.h"

#include <dirent.h>
#include <errno.h>
#include <fts.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/param.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "util.h"

#define MAX_SIZE_WORKERS 3
#define CHAT_THREADS 8
// Defaults, all overridable in ~/.worktree-manager/config.json (see README).
static const char *const DEFAULT_DEP_DIRS[] = {"node_modules", ".next", ".turbo", ".tscache", ".angular", "dist"};
static const char *const DEFAULT_ROOTS[] = {"Documents/GitHub", "GitHub", "code", "src", "dev", "Developer", "Projects", "repos", "workspace"};
#define DEFAULT_EDITOR "Visual Studio Code"
#define DEFAULT_CLAUDE "claude"

// ---------- small helpers ----------
typedef struct {
    char **v;
    size_t n, cap;
} strv;

static void strv_push(strv *s, char *own) {
    if (s->n == s->cap) {
        s->cap = s->cap ? s->cap * 2 : 8;
        s->v = xrealloc(s->v, s->cap * sizeof *s->v);
    }
    s->v[s->n++] = own;
}
static bool strv_has(const strv *s, const char *x) {
    for (size_t i = 0; i < s->n; i++)
        if (strcmp(s->v[i], x) == 0) return true;
    return false;
}
static void strv_free(strv *s) {
    for (size_t i = 0; i < s->n; i++) free(s->v[i]);
    free(s->v);
    s->v = NULL;
    s->n = s->cap = 0;
}

static char *g_home, *g_state_dir, *g_editor, *g_claude, *g_config_error;
static strv g_roots;    // directories whose children are git repositories
static strv g_prefixes; // each root followed by "/", for spotting paths in transcripts
static strv g_depdirs;  // folders "Free dependencies" deletes
static char *read_file(const char *path, size_t *len);
static char *pjoin(const char *a, const char *b);
static bool path_exists(const char *p);

static bool path_exists(const char *p) {
    struct stat st;
    return stat(p, &st) == 0;
}
static char *pjoin(const char *a, const char *b) { return xasprintf("%s/%s", a, b); }
static const char *base_of(const char *p) {
    const char *s = strrchr(p, '/');
    return s ? s + 1 : p;
}
static double mono_secs(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}
static uint64_t now_secs(void) { return (uint64_t)time(NULL); }

static bool is_id_char(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-' || c == '_'; }
static bool valid_id(const char *s) {
    if (!*s) return false;
    for (; *s; s++)
        if (!is_id_char(*s)) return false;
    return true;
}

static run_out git(const char *cwd, const char *const args[]) {
    // args excludes "git"; build argv on the stack
    const char *argv[24];
    size_t n = 0;
    argv[n++] = "git";
    for (size_t i = 0; args[i] && n < 22; i++) argv[n++] = args[i];
    argv[n] = NULL;
    return run_cmd(cwd, argv);
}

static pthread_rwlock_t g_cfg_lock = PTHREAD_RWLOCK_INITIALIZER; // readers: every API call; writer: saveConfig
static bool g_roots_from_env, g_editor_from_env, g_roots_auto;

static char *expand_home(const char *p) {
    if (p[0] == '~' && (p[1] == '/' || p[1] == 0)) return xasprintf("%s%s", g_home, p + 1);
    return xstrdup(p);
}

static void add_root(const char *raw) {
    if (!raw[0]) return;
    char *r = expand_home(raw);
    size_t n = strlen(r);
    while (n > 1 && r[n - 1] == '/') r[--n] = 0;
    if (strv_has(&g_roots, r)) free(r);
    else strv_push(&g_roots, r);
}

static bool valid_dep_name(const char *d) { // a plain folder name: a path here could delete outside the worktree
    return d[0] && !strchr(d, '/') && strcmp(d, "..") != 0 && strcmp(d, ".") != 0;
}

static void load_config_file(void) {
    char *file = pjoin(g_state_dir, "config.json");
    size_t len = 0;
    char *text = read_file(file, &len);
    free(file);
    if (!text) return;
    span doc = span_trim(text, len);
    jit o;
    span k, v;
    if (doc.n == 0) {
        free(text);
        return;
    }
    if (!jit_object(&o, doc)) {
        g_config_error = xstrdup("config.json is not a JSON object, so it was ignored");
        free(text);
        return;
    }
    strv roots = {0}, deps = {0};
    bool has_roots = false, has_deps = false;
    while (jit_next_member(&o, &k, &v)) {
        if (key_is(k, "roots") || key_is(k, "depDirs")) {
            bool is_roots = key_is(k, "roots");
            jit a;
            span el;
            if (!jit_array(&a, v)) {
                g_config_error = xasprintf("\"%.*s\" in config.json must be a list of strings", (int)k.n, k.p);
                continue;
            }
            if (is_roots) has_roots = true;
            else has_deps = true;
            while (jit_next_element(&a, &el)) {
                char *x = span_decode(el);
                if (x && x[0]) strv_push(is_roots ? &roots : &deps, x);
                else free(x);
            }
        } else if (key_is(k, "editor") || key_is(k, "claudeCommand")) {
            char *x = span_decode(v);
            if (x && x[0]) {
                char **dst = key_is(k, "editor") ? &g_editor : &g_claude;
                free(*dst);
                *dst = x;
            } else {
                free(x);
            }
        }
    }
    if (has_roots) for (size_t i = 0; i < roots.n; i++) add_root(roots.v[i]);
    if (has_deps) {
        strv_free(&g_depdirs);
        for (size_t i = 0; i < deps.n; i++)
            if (valid_dep_name(deps.v[i])) strv_push(&g_depdirs, xstrdup(deps.v[i]));
    }
    strv_free(&roots);
    strv_free(&deps);
    free(text);
}

// Resets every setting from defaults, then config.json, then the environment. Callers hold the write lock after startup.
static void config_load(void) {
    strv_free(&g_roots);
    strv_free(&g_prefixes);
    strv_free(&g_depdirs);
    free(g_editor);
    free(g_claude);
    free(g_config_error);
    g_config_error = NULL;
    g_editor = xstrdup(DEFAULT_EDITOR);
    g_claude = xstrdup(DEFAULT_CLAUDE);
    for (size_t i = 0; i < sizeof DEFAULT_DEP_DIRS / sizeof *DEFAULT_DEP_DIRS; i++) strv_push(&g_depdirs, xstrdup(DEFAULT_DEP_DIRS[i]));

    load_config_file();
    g_roots_from_env = g_editor_from_env = false;
    const char *env = getenv("GIT_ROOT"); // colon-separated; takes precedence over the config file
    if (env && env[0]) {
        g_roots_from_env = true;
        strv_free(&g_roots);
        char *copy = xstrdup(env), *save = NULL;
        for (char *t = strtok_r(copy, ":", &save); t; t = strtok_r(NULL, ":", &save)) add_root(t);
        free(copy);
    }
    const char *ed = getenv("WTM_EDITOR");
    if (ed && ed[0]) {
        g_editor_from_env = true;
        free(g_editor);
        g_editor = xstrdup(ed);
    }
    g_roots_auto = g_roots.n == 0;
    if (g_roots_auto) { // nothing configured: use the usual places that exist
        for (size_t i = 0; i < sizeof DEFAULT_ROOTS / sizeof *DEFAULT_ROOTS; i++) {
            char *d = pjoin(g_home, DEFAULT_ROOTS[i]);
            struct stat st;
            if (stat(d, &st) == 0 && S_ISDIR(st.st_mode)) strv_push(&g_roots, d);
            else free(d);
        }
    }
    for (size_t i = 0; i < g_roots.n; i++) strv_push(&g_prefixes, xasprintf("%s/", g_roots.v[i]));
}

void wtm_init(void) {
    const char *h = getenv("HOME");
    g_home = xstrdup(h ? h : "");
    g_state_dir = pjoin(g_home, ".worktree-manager");
    mkdir(g_state_dir, 0755);
    config_load();
}

const char *wtm_editor(void) { return g_editor; }

// ---------- worktrees ----------
typedef struct {
    char *repo, *path, *branch; // branch is NULL when detached
    char head[8];
    bool is_main, detached, prunable;
} wt_t;
typedef struct {
    wt_t *v;
    size_t n, cap;
} wtv;

static void wtv_push(wtv *w, wt_t x) {
    if (w->n == w->cap) {
        w->cap = w->cap ? w->cap * 2 : 16;
        w->v = xrealloc(w->v, w->cap * sizeof *w->v);
    }
    w->v[w->n++] = x;
}
static void wtv_free(wtv *w) {
    for (size_t i = 0; i < w->n; i++) {
        free(w->v[i].repo);
        free(w->v[i].path);
        free(w->v[i].branch);
    }
    free(w->v);
    memset(w, 0, sizeof *w);
}

static int cmp_str(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static void add_repo_if_git(strv *v, char *dir) { // takes ownership of dir
    char *head = pjoin(dir, ".git/HEAD");
    bool is_repo = path_exists(head);
    free(head);
    if (is_repo && !strv_has(v, dir)) strv_push(v, dir);
    else free(dir);
}

static strv discover_repos(void) {
    strv v = {0};
    for (size_t i = 0; i < g_roots.n; i++) {
        add_repo_if_git(&v, xstrdup(g_roots.v[i]));
        DIR *d = opendir(g_roots.v[i]);
        if (!d) continue;
        struct dirent *e;
        while ((e = readdir(d))) {
            if (e->d_name[0] == '.' && (e->d_name[1] == 0 || (e->d_name[1] == '.' && e->d_name[2] == 0))) continue;
            add_repo_if_git(&v, pjoin(g_roots.v[i], e->d_name));
        }
        closedir(d);
    }
    qsort(v.v, v.n, sizeof *v.v, cmp_str);
    return v;
}

static bool starts_with(const char *s, const char *p) { return strncmp(s, p, strlen(p)) == 0; }

static void parse_worktree_block(wtv *out, const char *repo, const char *blk, size_t n, bool is_main) {
    wt_t w = {0};
    w.repo = xstrdup(repo);
    w.is_main = is_main;
    w.path = xstrdup("");
    char *copy = xstrndup(blk, n);
    char *save = NULL;
    for (char *line = strtok_r(copy, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        if (starts_with(line, "worktree ")) {
            free(w.path);
            w.path = xstrdup(line + 9);
        } else if (starts_with(line, "HEAD ")) {
            strncpy(w.head, line + 5, 7);
            w.head[7] = 0;
        } else if (starts_with(line, "branch ")) {
            const char *b = line + 7;
            if (starts_with(b, "refs/heads/")) b += 11;
            free(w.branch);
            w.branch = xstrdup(b);
        } else if (strcmp(line, "detached") == 0) {
            w.detached = true;
        } else if (starts_with(line, "prunable")) {
            w.prunable = true;
        }
    }
    free(copy);
    wtv_push(out, w);
}

static void list_worktrees(const char *repo, wtv *out) {
    const char *args[] = {"worktree", "list", "--porcelain", NULL};
    run_out r = git(repo, args);
    if (r.ok) {
        const char *p = r.out;
        size_t idx = 0;
        while (*p) {
            const char *sep = strstr(p, "\n\n");
            size_t n = sep ? (size_t)(sep - p) : strlen(p);
            if (n > 0) parse_worktree_block(out, repo, p, n, idx++ == 0);
            if (!sep) break;
            p = sep + 2;
        }
    }
    run_out_free(&r);
}

typedef struct {
    strv *repos;
    wtv *per_repo;
} list_ctx;
static void list_job(void *c, size_t i) {
    list_ctx *x = c;
    list_worktrees(x->repos->v[i], &x->per_repo[i]);
}

static wtv all_worktrees(void) {
    strv repos = discover_repos();
    wtv *per = calloc(repos.n ? repos.n : 1, sizeof *per);
    list_ctx ctx = {&repos, per};
    par_for(repos.n, default_threads(), list_job, &ctx);
    wtv all = {0};
    for (size_t i = 0; i < repos.n; i++) {
        for (size_t j = 0; j < per[i].n; j++) wtv_push(&all, per[i].v[j]); // ownership moves
        free(per[i].v);
    }
    free(per);
    strv_free(&repos);
    return all;
}

// ---------- pull requests (cached) ----------
typedef struct {
    char *branch, *state, *url;
    uint64_t number;
} pr_t;
typedef struct {
    pr_t *v;
    size_t n, cap;
    bool ok;
} prmap;

static void prmap_free(prmap *m) {
    for (size_t i = 0; i < m->n; i++) {
        free(m->v[i].branch);
        free(m->v[i].state);
        free(m->v[i].url);
    }
    free(m->v);
    memset(m, 0, sizeof *m);
}
static prmap prmap_copy(const prmap *m) {
    prmap c = {0};
    c.ok = m->ok;
    c.n = c.cap = m->n;
    c.v = xrealloc(NULL, (m->n ? m->n : 1) * sizeof *c.v);
    for (size_t i = 0; i < m->n; i++) {
        c.v[i] = (pr_t){xstrdup(m->v[i].branch), xstrdup(m->v[i].state), xstrdup(m->v[i].url), m->v[i].number};
    }
    return c;
}
static const pr_t *prmap_find(const prmap *m, const char *branch) {
    for (size_t i = 0; i < m->n; i++)
        if (strcmp(m->v[i].branch, branch) == 0) return &m->v[i];
    return NULL;
}
static void prmap_offer(prmap *m, pr_t p) {
    bool open = strcmp(p.state, "OPEN") == 0;
    for (size_t i = 0; i < m->n; i++) {
        if (strcmp(m->v[i].branch, p.branch) != 0) continue;
        bool prev_open = strcmp(m->v[i].state, "OPEN") == 0;
        bool better = (open && !prev_open) || (!prev_open && p.number > m->v[i].number);
        if (better) {
            free(m->v[i].branch);
            free(m->v[i].state);
            free(m->v[i].url);
            m->v[i] = p;
        } else {
            free(p.branch);
            free(p.state);
            free(p.url);
        }
        return;
    }
    if (m->n == m->cap) {
        m->cap = m->cap ? m->cap * 2 : 16;
        m->v = xrealloc(m->v, m->cap * sizeof *m->v);
    }
    m->v[m->n++] = p;
}

typedef struct {
    char *repo;
    double at;
    prmap m;
} pr_ent;
static pthread_mutex_t pr_mu = PTHREAD_MUTEX_INITIALIZER;
static pr_ent *pr_cache;
static size_t pr_n, pr_cap;

static void pr_cache_clear(void) {
    pthread_mutex_lock(&pr_mu);
    for (size_t i = 0; i < pr_n; i++) {
        free(pr_cache[i].repo);
        prmap_free(&pr_cache[i].m);
    }
    pr_n = 0;
    pthread_mutex_unlock(&pr_mu);
}

static prmap pr_map(const char *repo) {
    pthread_mutex_lock(&pr_mu);
    for (size_t i = 0; i < pr_n; i++) {
        if (strcmp(pr_cache[i].repo, repo) == 0 && mono_secs() - pr_cache[i].at < 90) {
            prmap c = prmap_copy(&pr_cache[i].m);
            pthread_mutex_unlock(&pr_mu);
            return c;
        }
    }
    pthread_mutex_unlock(&pr_mu);

    const char *argv[] = {"gh", "pr", "list", "--author", "@me", "--state", "all", "--limit", "300", "--json", "headRefName,state,number,url", NULL};
    run_out r = run_cmd(repo, argv);
    prmap m = {0};
    m.ok = r.ok;
    if (r.ok) {
        span all = {r.out, strlen(r.out)};
        jit arr;
        span el;
        if (jit_array(&arr, all)) {
            while (jit_next_element(&arr, &el)) {
                jit o;
                span k, v;
                pr_t p = {0};
                if (!jit_object(&o, el)) continue;
                while (jit_next_member(&o, &k, &v)) {
                    if (key_is(k, "headRefName")) p.branch = span_decode(v);
                    else if (key_is(k, "state")) p.state = span_decode(v);
                    else if (key_is(k, "url")) p.url = span_decode(v);
                    else if (key_is(k, "number")) span_u64(v, &p.number);
                }
                if (!p.branch) p.branch = xstrdup("");
                if (!p.state) p.state = xstrdup("");
                if (!p.url) p.url = xstrdup("");
                prmap_offer(&m, p);
            }
        }
    }
    run_out_free(&r);

    pthread_mutex_lock(&pr_mu);
    size_t slot = pr_n;
    for (size_t i = 0; i < pr_n; i++) {
        if (strcmp(pr_cache[i].repo, repo) == 0) {
            slot = i;
            break;
        }
    }
    if (slot == pr_n) {
        if (pr_n == pr_cap) {
            pr_cap = pr_cap ? pr_cap * 2 : 8;
            pr_cache = xrealloc(pr_cache, pr_cap * sizeof *pr_cache);
        }
        pr_cache[pr_n++] = (pr_ent){xstrdup(repo), 0, {0}};
    } else {
        prmap_free(&pr_cache[slot].m);
    }
    pr_cache[slot].at = mono_secs();
    pr_cache[slot].m = prmap_copy(&m);
    pthread_mutex_unlock(&pr_mu);
    return m;
}

// ---------- sizes (background workers, cached on disk) ----------
typedef struct {
    char *path;
    uint64_t total, deps, at;
} sz_t;

static struct {
    pthread_mutex_t mu;
    sz_t *done;
    size_t ndone, cdone;
    strv queue; // waiting
    strv active; // being measured
    int running;
    bool loaded;
} SZ = {.mu = PTHREAD_MUTEX_INITIALIZER};

static sz_t *sz_find(const char *p) {
    for (size_t i = 0; i < SZ.ndone; i++)
        if (strcmp(SZ.done[i].path, p) == 0) return &SZ.done[i];
    return NULL;
}
static void sz_put(const char *p, uint64_t total, uint64_t deps, uint64_t at) {
    sz_t *s = sz_find(p);
    if (!s) {
        if (SZ.ndone == SZ.cdone) {
            SZ.cdone = SZ.cdone ? SZ.cdone * 2 : 32;
            SZ.done = xrealloc(SZ.done, SZ.cdone * sizeof *SZ.done);
        }
        s = &SZ.done[SZ.ndone++];
        s->path = xstrdup(p);
    }
    s->total = total;
    s->deps = deps;
    s->at = at;
}
static void sz_drop(const char *p) {
    for (size_t i = 0; i < SZ.ndone; i++) {
        if (strcmp(SZ.done[i].path, p) == 0) {
            free(SZ.done[i].path);
            SZ.done[i] = SZ.done[--SZ.ndone];
            return;
        }
    }
}

static char *read_file(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    sb b = {0};
    char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) sb_add(&b, buf, n);
    fclose(f);
    if (len) *len = b.n;
    return sb_take(&b);
}

static void sz_load_locked(void) { // SZ.mu held
    if (SZ.loaded) return;
    SZ.loaded = true;
    char *file = pjoin(g_state_dir, "sizes.json");
    size_t len = 0;
    char *text = read_file(file, &len);
    free(file);
    if (!text) return;
    span root = span_trim(text, len);
    jit o;
    span k, v;
    if (jit_object(&o, root)) {
        while (jit_next_member(&o, &k, &v)) {
            uint64_t t = 0, d = 0, a = 0;
            jit o2;
            span k2, v2;
            if (jit_object(&o2, v)) {
                while (jit_next_member(&o2, &k2, &v2)) {
                    if (key_is(k2, "total")) span_u64(v2, &t);
                    else if (key_is(k2, "deps")) span_u64(v2, &d);
                    else if (key_is(k2, "at")) span_u64(v2, &a);
                }
            }
            char *path = span_decode((span){k.p - 1, k.n + 2});
            if (path) sz_put(path, t, d, a);
            free(path);
        }
    }
    free(text);
}

static void sz_save_locked(void) {
    sb b = {0};
    j_open(&b);
    for (size_t i = 0; i < SZ.ndone; i++) {
        j_kopen(&b, SZ.done[i].path);
        j_kint(&b, "total", (long long)SZ.done[i].total);
        j_kint(&b, "deps", (long long)SZ.done[i].deps);
        j_kint(&b, "at", (long long)SZ.done[i].at);
        j_close(&b);
    }
    j_close(&b);
    char *text = j_finish(&b);
    char *file = pjoin(g_state_dir, "sizes.json");
    FILE *f = fopen(file, "wb");
    if (f) {
        fputs(text, f);
        fclose(f);
    }
    free(file);
    free(text);
}

// Disk usage the way `du -sk` reports it: allocated blocks, hard links counted once, rounded up to KiB.
typedef struct {
    dev_t dev;
    ino_t ino;
} ino_key;
typedef struct {
    ino_key *slots;
    size_t cap, n;
} ino_set;

static bool ino_insert(ino_set *s, dev_t dev, ino_t ino) { // true when newly inserted
    if ((s->n + 1) * 2 > s->cap) {
        size_t ncap = s->cap ? s->cap * 2 : 1024;
        ino_key *ns = calloc(ncap, sizeof *ns);
        for (size_t i = 0; i < s->cap; i++) {
            if (s->slots[i].ino == 0) continue;
            size_t h = (size_t)(s->slots[i].ino * 0x9E3779B97F4A7C15ull ^ (uint64_t)s->slots[i].dev) & (ncap - 1);
            while (ns[h].ino) h = (h + 1) & (ncap - 1);
            ns[h] = s->slots[i];
        }
        free(s->slots);
        s->slots = ns;
        s->cap = ncap;
    }
    size_t h = (size_t)(ino * 0x9E3779B97F4A7C15ull ^ (uint64_t)dev) & (s->cap - 1);
    while (s->slots[h].ino) {
        if (s->slots[h].ino == ino && s->slots[h].dev == dev) return false;
        h = (h + 1) & (s->cap - 1);
    }
    s->slots[h] = (ino_key){dev, ino};
    s->n++;
    return true;
}

static uint64_t du_bytes(const char *path) {
    char *const paths[2] = {(char *)path, NULL};
    FTS *f = fts_open(paths, FTS_PHYSICAL | FTS_NOCHDIR, NULL);
    if (!f) return 0;
    ino_set seen = {0};
    uint64_t blocks = 0;
    FTSENT *e;
    while ((e = fts_read(f))) {
        switch (e->fts_info) {
        case FTS_DP:
        case FTS_DC:
        case FTS_NS:
        case FTS_NSOK:
        case FTS_ERR:
            continue;
        default: break;
        }
        const struct stat *st = e->fts_statp;
        if (!S_ISDIR(st->st_mode) && st->st_nlink > 1 && !ino_insert(&seen, st->st_dev, st->st_ino)) continue;
        blocks += (uint64_t)st->st_blocks;
    }
    fts_close(f);
    free(seen.slots);
    return ((blocks + 1) / 2) * 1024;
}

static void *size_worker(void *arg) {
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&SZ.mu);
        if (SZ.queue.n == 0) {
            SZ.running--;
            pthread_mutex_unlock(&SZ.mu);
            return NULL;
        }
        char *p = SZ.queue.v[0];
        memmove(SZ.queue.v, SZ.queue.v + 1, (SZ.queue.n - 1) * sizeof *SZ.queue.v);
        SZ.queue.n--;
        strv_push(&SZ.active, p);
        pthread_mutex_unlock(&SZ.mu);

        uint64_t total = du_bytes(p), deps = 0;
        pthread_rwlock_rdlock(&g_cfg_lock);
        for (size_t i = 0; i < g_depdirs.n; i++) {
            char *dp = pjoin(p, g_depdirs.v[i]);
            if (path_exists(dp)) deps += du_bytes(dp);
            free(dp);
        }
        pthread_rwlock_unlock(&g_cfg_lock);

        pthread_mutex_lock(&SZ.mu);
        sz_put(p, total, deps, now_secs());
        for (size_t i = 0; i < SZ.active.n; i++) {
            if (SZ.active.v[i] == p) {
                SZ.active.v[i] = SZ.active.v[--SZ.active.n];
                break;
            }
        }
        sz_save_locked();
        pthread_mutex_unlock(&SZ.mu);
        free(p);
    }
}

static void queue_size(const char *p, bool force) {
    pthread_mutex_lock(&SZ.mu);
    sz_load_locked();
    sz_t *s = sz_find(p);
    if (!force && s && now_secs() - s->at < 6 * 3600) goto out;
    if (strv_has(&SZ.queue, p) || strv_has(&SZ.active, p)) goto out;
    strv_push(&SZ.queue, xstrdup(p));
    while (SZ.running < MAX_SIZE_WORKERS && (size_t)SZ.running < SZ.queue.n) {
        pthread_t t;
        if (pthread_create(&t, NULL, size_worker, NULL) != 0) break;
        pthread_detach(t);
        SZ.running++;
    }
out:
    pthread_mutex_unlock(&SZ.mu);
}

void wtm_wait_sizes(void) {
    for (;;) {
        pthread_mutex_lock(&SZ.mu);
        bool idle = SZ.queue.n == 0 && SZ.running == 0;
        pthread_mutex_unlock(&SZ.mu);
        if (idle) return;
        usleep(20000);
    }
}

// ---------- state ----------
typedef struct {
    const wt_t *w;
    bool exists;
    run_out r[3]; // status, unpushed count, last commit time
} insp_t;

typedef struct {
    insp_t *items;
} insp_ctx;

static void insp_job(void *c, size_t i) {
    insp_t *it = &((insp_ctx *)c)->items[i / 3];
    if (!it->exists || it->w->prunable) return;
    static const char *const A0[] = {"status", "--porcelain", NULL};
    static const char *const A1[] = {"rev-list", "--count", "HEAD", "--not", "--remotes", NULL};
    static const char *const A2[] = {"log", "-1", "--format=%ct", NULL};
    static const char *const *const A[3] = {A0, A1, A2};
    it->r[i % 3] = git(it->w->path, A[i % 3]);
}

typedef struct {
    strv *repos;
    prmap *maps;
} pr_ctx;
static void pr_job(void *c, size_t i) {
    pr_ctx *x = c;
    x->maps[i] = pr_map(x->repos->v[i]);
}

static void emit_pr(sb *b, const pr_t *p) {
    j_kopen(b, "pr");
    j_kstr(b, "headRefName", p->branch);
    j_kstr(b, "state", p->state);
    j_kint(b, "number", (long long)p->number);
    j_kstr(b, "url", p->url);
    j_close(b);
}

static char *lower_dup(const char *s) {
    char *d = xstrdup(s);
    for (char *p = d; *p; p++)
        if (*p >= 'A' && *p <= 'Z') *p = (char)(*p + 32);
    return d;
}

static int cmp_base(const void *a, const void *b) { return strcmp(base_of(*(char *const *)a), base_of(*(char *const *)b)); }

static char *state_impl(void) {
    wtv wts = all_worktrees();
    strv repos = {0};
    for (size_t i = 0; i < wts.n; i++)
        if (!strv_has(&repos, wts.v[i].repo)) strv_push(&repos, xstrdup(wts.v[i].repo));

    prmap *maps = calloc(repos.n ? repos.n : 1, sizeof *maps);
    pr_ctx pc = {&repos, maps};
    par_for(repos.n, default_threads(), pr_job, &pc);

    insp_t *items = calloc(wts.n ? wts.n : 1, sizeof *items);
    for (size_t i = 0; i < wts.n; i++) {
        items[i].w = &wts.v[i];
        items[i].exists = path_exists(wts.v[i].path);
    }
    insp_ctx ic = {items};
    par_for(wts.n * 3, default_threads(), insp_job, &ic);

    bool force = getenv("WTM_NOCACHE") != NULL;
    for (size_t i = 0; i < wts.n; i++)
        if (items[i].exists && !wts.v[i].prunable) queue_size(wts.v[i].path, force);

    sb b = {0};
    j_open(&b);
    j_kaopen(&b, "worktrees");
    for (size_t i = 0; i < wts.n; i++) {
        const wt_t *w = &wts.v[i];
        insp_t *it = &items[i];
        size_t ri = 0;
        while (strcmp(repos.v[ri], w->repo) != 0) ri++;

        j_open(&b);
        j_kstr(&b, "repo", w->repo);
        j_kstr(&b, "path", w->path);
        j_kstr(&b, "head", w->head);
        j_kstr(&b, "branch", w->branch);
        j_kbool(&b, "isMain", w->is_main);
        j_kbool(&b, "detached", w->detached);
        j_kbool(&b, "prunable", w->prunable);
        j_kstr(&b, "name", base_of(w->path));
        j_kstr(&b, "repoName", base_of(w->repo));
        j_kbool(&b, "exists", it->exists);

        if (!it->exists || w->prunable) {
            j_kstr(&b, "status", "prunable");
            j_kstr(&b, "reason", "Folder is gone; prune it");
        } else {
            long dirty = 0;
            if (it->r[0].out[0]) {
                dirty = 1;
                for (const char *p = it->r[0].out; *p; p++)
                    if (*p == '\n') dirty++;
            }
            long unpushed = (long)strtoull(it->r[1].out, NULL, 10);
            const pr_t *pr = w->branch ? prmap_find(&maps[ri], w->branch) : NULL;
            const char *pst = pr ? pr->state : "";
            unsigned long long pnum = pr ? pr->number : 0;
            char *pl = lower_dup(pst), *reason;
            const char *status;
            if (w->is_main) {
                status = "main";
                reason = xstrdup("Main checkout");
            } else if (dirty > 0) {
                status = "keep";
                reason = xasprintf("%ld uncommitted change(s)", dirty);
            } else if (strcmp(pst, "MERGED") == 0) {
                status = "safe";
                reason = xasprintf("PR #%llu merged", pnum);
            } else if (strcmp(pst, "OPEN") == 0) {
                status = "active";
                reason = xasprintf("PR #%llu open", pnum);
            } else if (unpushed > 0) {
                status = "review";
                reason = pr ? xasprintf("%ld commit(s) not on any remote, PR #%llu %s", unpushed, pnum, pl)
                            : xasprintf("%ld commit(s) not on any remote, no PR", unpushed);
            } else if (pr) {
                status = "safe";
                reason = xasprintf("PR #%llu %s, nothing unpushed", pnum, pl);
            } else {
                status = "review";
                reason = xstrdup("No PR found; everything is on a remote");
            }
            j_kint(&b, "dirty", dirty);
            j_kint(&b, "unpushed", unpushed);
            if (pr) emit_pr(&b, pr);
            else j_knull(&b, "pr");
            char *endp = NULL;
            unsigned long long ct = strtoull(it->r[2].out, &endp, 10);
            if (it->r[2].out[0] && endp && !*endp) j_kint(&b, "lastCommit", (long long)(ct * 1000));
            else j_knull(&b, "lastCommit");
            j_kstr(&b, "status", status);
            j_kstr(&b, "reason", reason);
            free(reason);
            free(pl);
        }

        pthread_mutex_lock(&SZ.mu);
        sz_t *s = sz_find(w->path);
        if (s) {
            j_kopen(&b, "size");
            j_kint(&b, "total", (long long)s->total);
            j_kint(&b, "deps", (long long)s->deps);
            j_close(&b);
        } else {
            j_knull(&b, "size");
        }
        pthread_mutex_unlock(&SZ.mu);
        j_close(&b);
    }
    j_aclose(&b);

    struct statfs sf;
    long long total = 0, avail = 0;
    if (statfs("/System/Volumes/Data", &sf) == 0 || statfs("/", &sf) == 0) {
        total = (long long)((uint64_t)sf.f_blocks * sf.f_bsize / 1024 * 1024);
        avail = (long long)((uint64_t)sf.f_bavail * sf.f_bsize / 1024 * 1024);
    }
    j_kopen(&b, "disk");
    j_kint(&b, "total", total);
    j_kint(&b, "free", avail);
    j_close(&b);

    pthread_mutex_lock(&SZ.mu);
    long long pending = (long long)SZ.queue.n + SZ.running;
    pthread_mutex_unlock(&SZ.mu);
    j_kint(&b, "sizing", pending);

    bool all_ok = true;
    strv failed = {0};
    for (size_t i = 0; i < repos.n; i++) {
        if (!maps[i].ok) {
            all_ok = false;
            strv_push(&failed, xstrdup(repos.v[i]));
        }
    }
    qsort(failed.v, failed.n, sizeof *failed.v, cmp_base);
    j_kopen(&b, "config");
    j_kaopen(&b, "roots");
    for (size_t i = 0; i < g_roots.n; i++) j_str(&b, g_roots.v[i]);
    j_aclose(&b);
    j_kstr(&b, "editor", g_editor);
    j_kstr(&b, "path", g_state_dir);
    j_kstr(&b, "error", g_config_error);
    j_close(&b);
    j_kbool(&b, "ghOk", all_ok);
    j_kaopen(&b, "ghFailed");
    for (size_t i = 0; i < failed.n; i++) j_str(&b, base_of(failed.v[i]));
    j_aclose(&b);
    j_close(&b);

    for (size_t i = 0; i < wts.n; i++)
        for (int k = 0; k < 3; k++)
            if (items[i].r[k].out) run_out_free(&items[i].r[k]);
    free(items);
    for (size_t i = 0; i < repos.n; i++) prmap_free(&maps[i]);
    free(maps);
    strv_free(&failed);
    strv_free(&repos);
    wtv_free(&wts);
    return j_finish(&b);
}

// ---------- chats ----------
typedef struct {
    char *id, *title, *cwd, *branch;
    uint64_t messages, updated, bytes;
    strv mentions; // directories under the git root the transcript refers to
} chat_t;

static void chat_free(chat_t *c) {
    if (!c) return;
    free(c->id);
    free(c->title);
    free(c->cwd);
    free(c->branch);
    strv_free(&c->mentions);
    free(c);
}

static bool is_end_char(char c) {
    switch (c) {
    case '/': case '"': case '\\': case ' ': case '\'': case '\n': case ')': case ',': case ':': case '`': return true;
    default: return false;
    }
}

static void mention_add(strv *out, char *own) {
    if (strv_has(out, own)) free(own);
    else strv_push(out, own);
}

// A worktree path only counts when followed by '/' or a closing quote.
static void collect_mentions(const char *text, size_t len, const char *prefix, size_t plen, strv *out) {
    static const char NESTED[] = "/.claude/worktrees/";
    const size_t nlen = sizeof NESTED - 1;
    const char *p = text, *end = text + len;
    while (p < end) {
        const char *hit = memmem(p, (size_t)(end - p), prefix, plen);
        if (!hit) break;
        const char *rest = hit + plen;
        const char *e = rest;
        while (e < end && !is_end_char(*e)) e++;
        if (e < end && e > rest && (*e == '/' || *e == '"')) {
            size_t toplen = plen + (size_t)(e - rest);
            if ((size_t)(end - e) >= nlen && memcmp(e, NESTED, nlen) == 0) {
                const char *nm = e + nlen, *q = nm;
                while (q < end && is_id_char(*q)) q++;
                if (q > nm) {
                    sb s = {0};
                    sb_add(&s, hit, toplen);
                    sb_add(&s, NESTED, nlen);
                    sb_add(&s, nm, (size_t)(q - nm));
                    mention_add(out, sb_take(&s));
                }
            }
            mention_add(out, xstrndup(hit, toplen));
        }
        p = rest;
    }
}

static char *normalize_title(const char *s) { // collapse whitespace, keep at most 120 characters
    sb out = {0};
    size_t chars = 0;
    bool pending_space = false;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r' || *p == '\f' || *p == '\v') {
            pending_space = out.n > 0;
            continue;
        }
        bool lead = (*p & 0xC0) != 0x80;
        if (lead) {
            if (chars >= 120) break;
            if (pending_space) {
                if (chars + 1 >= 120) break;
                sb_putc(&out, ' ');
                chars++;
            }
            pending_space = false;
            chars++;
        }
        sb_putc(&out, (char)*p);
    }
    return sb_take(&out);
}

// The first text of a message's content, when content is a string or an array of blocks.
static char *first_text(span message) {
    jit o;
    span k, v;
    if (!jit_object(&o, message)) return NULL;
    while (jit_next_member(&o, &k, &v)) {
        if (!key_is(k, "content")) continue;
        if (span_is_string(v)) return span_decode(v);
        jit a;
        span el;
        if (!jit_array(&a, v)) return NULL;
        while (jit_next_element(&a, &el)) {
            jit eo;
            span ek, ev, text = {0}, type = {0};
            if (!jit_object(&eo, el)) continue;
            while (jit_next_member(&eo, &ek, &ev)) {
                if (key_is(ek, "type")) type = ev;
                else if (key_is(ek, "text")) text = ev;
            }
            if (type.n && span_streq(type, "text")) return text.n ? span_decode(text) : NULL;
        }
        return NULL;
    }
    return NULL;
}

static chat_t *parse_chat(const char *file, uint64_t mtime, uint64_t bytes) {
    chat_t *c = calloc(1, sizeof *c);
    c->updated = mtime;
    c->bytes = bytes;
    const char *slash = strrchr(file, '/');
    const char *dot = strrchr(file, '.');
    const char *bn = slash ? slash + 1 : file;
    c->id = xstrndup(bn, dot && dot > bn ? (size_t)(dot - bn) : strlen(bn));

    char *title = NULL, *first_user = NULL;

    FILE *f = fopen(file, "rb");
    if (f) {
        static const size_t BUF = 256 * 1024;
        setvbuf(f, NULL, _IOFBF, BUF);
        char *line = NULL;
        size_t cap = 0;
        ssize_t len;
        while ((len = getline(&line, &cap, f)) >= 0) {
            for (size_t i = 0; i < g_prefixes.n; i++) collect_mentions(line, (size_t)len, g_prefixes.v[i], strlen(g_prefixes.v[i]), &c->mentions);
            bool is_user = memmem(line, (size_t)len, "\"type\":\"user\"", 13) != NULL;
            if (!(is_user || memmem(line, (size_t)len, "\"aiTitle\"", 9) || !c->cwd)) continue;
            span doc = span_trim(line, (size_t)len);
            jit o;
            span k, v, message = {0};
            if (!jit_object(&o, doc)) continue;
            bool type_user = false, meta = false, side = false;
            while (jit_next_member(&o, &k, &v)) {
                if (key_is(k, "aiTitle")) {
                    char *t = span_decode(v);
                    if (t) {
                        free(title);
                        title = t;
                    }
                } else if (key_is(k, "cwd")) {
                    if (!c->cwd) c->cwd = span_decode(v);
                } else if (key_is(k, "gitBranch")) {
                    char *t = span_decode(v);
                    if (t) {
                        free(c->branch);
                        c->branch = t;
                    }
                } else if (key_is(k, "type")) {
                    type_user = span_streq(v, "user");
                } else if (key_is(k, "isMeta")) {
                    meta = span_lit(v, "true");
                } else if (key_is(k, "isSidechain")) {
                    side = span_lit(v, "true");
                } else if (key_is(k, "message")) {
                    message = v;
                }
            }
            if (type_user && !meta && !side) {
                c->messages++;
                if (!first_user && message.n) {
                    char *t = first_text(message);
                    if (t && t[0] && t[0] != '<') first_user = normalize_title(t);
                    free(t);
                }
            }
        }
        free(line);
        fclose(f);
    }
    c->title = title ? title : first_user ? first_user : xstrdup("(untitled)");
    if (title) free(first_user);
    return c;
}

typedef struct {
    char *path;
    uint64_t mtime, bytes;
    chat_t *parsed;
} chat_file;

typedef struct {
    char *path;
    uint64_t mtime;
    chat_t *c;
} chat_ent;
static chat_ent *chat_cache;
static size_t chat_cache_n, chat_cache_cap;
static pthread_mutex_t chats_mu = PTHREAD_MUTEX_INITIALIZER; // held while a listing uses the cache

static chat_ent *chat_cache_find(const char *path) {
    for (size_t i = 0; i < chat_cache_n; i++)
        if (strcmp(chat_cache[i].path, path) == 0) return &chat_cache[i];
    return NULL;
}

static void parse_job(void *ctx, size_t i) {
    chat_file *f = &((chat_file *)ctx)[i];
    f->parsed = parse_chat(f->path, f->mtime, f->bytes);
}

typedef struct {
    char **keys, **vals;
    size_t n, cap;
} links_t;

static char *links_path(void) { return pjoin(g_state_dir, "links.json"); }

static void links_free(links_t *l) {
    for (size_t i = 0; i < l->n; i++) {
        free(l->keys[i]);
        free(l->vals[i]);
    }
    free(l->keys);
    free(l->vals);
    memset(l, 0, sizeof *l);
}
static void links_set(links_t *l, const char *k, const char *v) { // v == NULL removes
    for (size_t i = 0; i < l->n; i++) {
        if (strcmp(l->keys[i], k) != 0) continue;
        free(l->vals[i]);
        if (v) {
            l->vals[i] = xstrdup(v);
        } else {
            free(l->keys[i]);
            l->keys[i] = l->keys[l->n - 1];
            l->vals[i] = l->vals[l->n - 1];
            l->n--;
        }
        return;
    }
    if (!v) return;
    if (l->n == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 8;
        l->keys = xrealloc(l->keys, l->cap * sizeof *l->keys);
        l->vals = xrealloc(l->vals, l->cap * sizeof *l->vals);
    }
    l->keys[l->n] = xstrdup(k);
    l->vals[l->n++] = xstrdup(v);
}
static const char *links_get(const links_t *l, const char *k) {
    for (size_t i = 0; i < l->n; i++)
        if (strcmp(l->keys[i], k) == 0) return l->vals[i];
    return NULL;
}
static links_t read_links(void) {
    links_t l = {0};
    char *file = links_path();
    size_t len = 0;
    char *text = read_file(file, &len);
    free(file);
    if (!text) return l;
    jit o;
    span k, v;
    if (jit_object(&o, span_trim(text, len))) {
        while (jit_next_member(&o, &k, &v)) {
            char *key = span_decode((span){k.p - 1, k.n + 2}), *val = span_decode(v);
            if (key && val) links_set(&l, key, val);
            free(key);
            free(val);
        }
    }
    free(text);
    return l;
}

typedef struct {
    const chat_t *c;
    const char *linked; // owned by the cache, the links table or the worktree list
    bool autolink;
} cview;

static int cmp_view(const void *a, const void *b) {
    uint64_t x = ((const cview *)a)->c->updated, y = ((const cview *)b)->c->updated;
    return x < y ? 1 : x > y ? -1 : 0;
}

// Caller holds chats_mu and keeps `links` and `wts` alive while the views are used.
static size_t list_chats_locked(const wtv *wts, const links_t *links, cview **out) {
    chat_file *files = NULL;
    size_t nf = 0, cf = 0;
    char *proj = pjoin(g_home, ".claude/projects");
    DIR *pd = opendir(proj);
    if (pd) {
        struct dirent *de;
        while ((de = readdir(pd))) {
            if (de->d_name[0] == '.') continue;
            char *dir = pjoin(proj, de->d_name);
            DIR *d = opendir(dir);
            if (d) {
                struct dirent *fe;
                while ((fe = readdir(d))) {
                    size_t nl = strlen(fe->d_name);
                    if (nl < 7 || strcmp(fe->d_name + nl - 6, ".jsonl") != 0) continue;
                    char *p = pjoin(dir, fe->d_name);
                    struct stat st;
                    if (stat(p, &st) != 0) {
                        free(p);
                        continue;
                    }
                    if (nf == cf) {
                        cf = cf ? cf * 2 : 128;
                        files = xrealloc(files, cf * sizeof *files);
                    }
                    uint64_t ms = (uint64_t)st.st_mtimespec.tv_sec * 1000 + (uint64_t)st.st_mtimespec.tv_nsec / 1000000;
                    files[nf++] = (chat_file){p, ms, (uint64_t)st.st_size, NULL};
                }
                closedir(d);
            }
            free(dir);
        }
        closedir(pd);
    }
    free(proj);

    // Parse only transcripts that changed since the last listing.
    chat_file *stale = xrealloc(NULL, (nf ? nf : 1) * sizeof *stale);
    size_t ns = 0;
    for (size_t i = 0; i < nf; i++) {
        chat_ent *e = chat_cache_find(files[i].path);
        if (!e || e->mtime != files[i].mtime) stale[ns++] = files[i];
    }
    par_for(ns, CHAT_THREADS, parse_job, stale);
    for (size_t i = 0; i < ns; i++) {
        chat_ent *e = chat_cache_find(stale[i].path);
        if (e) {
            chat_free(e->c);
        } else {
            if (chat_cache_n == chat_cache_cap) {
                chat_cache_cap = chat_cache_cap ? chat_cache_cap * 2 : 128;
                chat_cache = xrealloc(chat_cache, chat_cache_cap * sizeof *chat_cache);
            }
            e = &chat_cache[chat_cache_n++];
            e->path = xstrdup(stale[i].path);
        }
        e->mtime = stale[i].mtime;
        e->c = stale[i].parsed;
    }
    free(stale);

    cview *views = xrealloc(NULL, (nf ? nf : 1) * sizeof *views);
    size_t nv = 0;
    for (size_t i = 0; i < nf; i++) {
        chat_ent *e = chat_cache_find(files[i].path);
        if (!e) continue;
        const chat_t *c = e->c;
        const char *linked = links_get(links, c->id);
        bool autolink = false;
        if (!linked) {
            for (size_t j = 0; j < wts->n; j++) {
                const wt_t *w = &wts->v[j];
                if (!w->is_main && ((c->cwd && strcmp(c->cwd, w->path) == 0) || strv_has(&c->mentions, w->path))) {
                    linked = w->path;
                    autolink = true;
                    break;
                }
            }
        }
        views[nv++] = (cview){c, linked, autolink};
    }
    for (size_t i = 0; i < nf; i++) free(files[i].path);
    free(files);
    qsort(views, nv, sizeof *views, cmp_view);
    *out = views;
    return nv;
}

static char *chats_impl(void) {
    wtv wts = all_worktrees();
    links_t links = read_links();
    pthread_mutex_lock(&chats_mu);
    cview *views = NULL;
    size_t nv = list_chats_locked(&wts, &links, &views);
    sb b = {0};
    j_open(&b);
    j_kaopen(&b, "chats");
    for (size_t i = 0; i < nv; i++) {
        const chat_t *c = views[i].c;
        j_open(&b);
        j_kstr(&b, "id", c->id);
        j_kstr(&b, "title", c->title);
        j_kstr(&b, "cwd", c->cwd);
        j_kstr(&b, "branch", c->branch);
        j_kint(&b, "messages", (long long)c->messages);
        j_kint(&b, "updated", (long long)c->updated);
        j_kint(&b, "bytes", (long long)c->bytes);
        j_kstr(&b, "linked", views[i].linked);
        j_kbool(&b, "auto", views[i].autolink);
        j_close(&b);
    }
    j_aclose(&b);
    j_close(&b);
    pthread_mutex_unlock(&chats_mu);
    free(views);
    links_free(&links);
    wtv_free(&wts);
    return j_finish(&b);
}

// ---------- actions ----------
static void osa(const char *script, const char *a1, const char *a2, const char *a3) {
    const char *argv[9];
    size_t n = 0;
    argv[n++] = "osascript";
    argv[n++] = "-e";
    argv[n++] = script;
    if (a1) argv[n++] = a1;
    if (a2) argv[n++] = a2;
    if (a3) argv[n++] = a3;
    argv[n] = NULL;
    run_out r = run_cmd(NULL, argv);
    run_out_free(&r);
}

static char *body_str(const char *body, size_t n, const char *key) {
    jit o;
    span k, v;
    if (!body || !jit_object(&o, span_trim(body, n))) return NULL;
    while (jit_next_member(&o, &k, &v))
        if (key_is(k, key)) return span_decode(v);
    return NULL;
}
static bool body_true(const char *body, size_t n, const char *key) {
    jit o;
    span k, v;
    if (!body || !jit_object(&o, span_trim(body, n))) return false;
    while (jit_next_member(&o, &k, &v))
        if (key_is(k, key)) return span_lit(v, "true");
    return false;
}

static int rm_rf(const char *path, char **err) {
    struct stat st;
    if (lstat(path, &st) != 0) return 0;
    if (!S_ISDIR(st.st_mode)) {
        if (unlink(path) != 0) {
            *err = xstrdup(strerror(errno));
            return -1;
        }
        return 0;
    }
    char *const paths[2] = {(char *)path, NULL};
    FTS *f = fts_open(paths, FTS_PHYSICAL | FTS_NOCHDIR, NULL);
    if (!f) {
        *err = xstrdup(strerror(errno));
        return -1;
    }
    FTSENT *e;
    int rc = 0;
    while ((e = fts_read(f))) {
        if (e->fts_info == FTS_D) continue;
        int r = e->fts_info == FTS_DP ? rmdir(e->fts_path) : unlink(e->fts_path);
        if (r != 0 && rc == 0) {
            rc = -1;
            *err = xstrdup(strerror(errno));
        }
    }
    fts_close(f);
    return rc;
}

static char *error_json(const char *msg) {
    sb b = {0};
    j_open(&b);
    j_kstr(&b, "error", msg);
    j_close(&b);
    return j_finish(&b);
}

// Looks up a known, non-main worktree. On failure *err is set.
static bool guard(const char *p, char **repo, char **branch, const char **err) {
    wtv wts = all_worktrees();
    bool found = false;
    *err = NULL;
    for (size_t i = 0; i < wts.n; i++) {
        if (strcmp(wts.v[i].path, p) != 0) continue;
        found = true;
        if (wts.v[i].is_main) {
            *err = "Refusing: main checkout";
        } else {
            *repo = xstrdup(wts.v[i].repo);
            *branch = wts.v[i].branch ? xstrdup(wts.v[i].branch) : NULL;
        }
        break;
    }
    if (!found) *err = "Not a known worktree";
    wtv_free(&wts);
    return *err == NULL;
}

// True for any known worktree or main checkout.
static bool is_known_path(const char *p) {
    wtv wts = all_worktrees();
    bool found = false;
    for (size_t i = 0; i < wts.n && !found; i++) found = strcmp(wts.v[i].path, p) == 0;
    wtv_free(&wts);
    return found;
}

static char *ok_json(void) {
    sb b = {0};
    j_open(&b);
    j_kbool(&b, "ok", true);
    j_close(&b);
    return j_finish(&b);
}

static char *do_action(const char *name, const char *body, size_t bn, char **fail) {
#define NEED(var, key)                                  \
    char *var = body_str(body, bn, key);                \
    if (!var) {                                         \
        *fail = xasprintf("Missing %s", key);           \
        return NULL;                                    \
    }
    if (strcmp(name, "remove") == 0) {
        NEED(p, "path");
        char *repo = NULL, *branch = NULL;
        const char *gerr;
        if (!guard(p, &repo, &branch, &gerr)) {
            *fail = xstrdup(gerr);
            free(p);
            return NULL;
        }
        const char *args[8];
        size_t n = 0;
        args[n++] = "worktree";
        args[n++] = "remove";
        if (body_true(body, bn, "force")) args[n++] = "--force";
        args[n++] = p;
        args[n] = NULL;
        run_out r = git(repo, args);
        if (!r.ok) {
            *fail = xstrdup(r.err[0] ? r.err : "git worktree remove failed");
            run_out_free(&r);
            free(p), free(repo), free(branch);
            return NULL;
        }
        run_out_free(&r);
        if (body_true(body, bn, "deleteBranch") && branch) {
            const char *bargs[] = {"branch", "-D", branch, NULL};
            run_out br = git(repo, bargs);
            run_out_free(&br);
        }
        pthread_mutex_lock(&SZ.mu);
        sz_drop(p);
        pthread_mutex_unlock(&SZ.mu);
        sb b = {0};
        j_open(&b);
        j_kstr(&b, "removed", p);
        j_close(&b);
        free(p), free(repo), free(branch);
        return j_finish(&b);
    }
    if (strcmp(name, "cleanDeps") == 0) {
        NEED(p, "path");
        char *repo = NULL, *branch = NULL;
        const char *gerr;
        if (!guard(p, &repo, &branch, &gerr)) {
            *fail = xstrdup(gerr);
            free(p);
            return NULL;
        }
        free(repo), free(branch);
        sb b = {0};
        j_open(&b);
        j_kaopen(&b, "cleaned");
        for (size_t i = 0; i < g_depdirs.n; i++) {
            char *dp = pjoin(p, g_depdirs.v[i]);
            struct stat st;
            if (lstat(dp, &st) == 0) {
                char *err = NULL;
                if (rm_rf(dp, &err) != 0) {
                    *fail = xasprintf("%s: %s", g_depdirs.v[i], err ? err : "failed");
                    free(err), free(dp), free(p), sb_free(&b);
                    return NULL;
                }
                j_str(&b, g_depdirs.v[i]);
            }
            free(dp);
        }
        j_aclose(&b);
        j_close(&b);
        queue_size(p, true);
        free(p);
        return j_finish(&b);
    }
    if (strcmp(name, "prune") == 0) {
        NEED(repo, "repo");
        strv repos = discover_repos();
        bool known = strv_has(&repos, repo);
        strv_free(&repos);
        if (!known) {
            *fail = xstrdup("Unknown repo");
            free(repo);
            return NULL;
        }
        const char *args[] = {"worktree", "prune", NULL};
        run_out r = git(repo, args);
        sb b = {0};
        j_open(&b);
        j_kbool(&b, "ok", r.ok);
        j_close(&b);
        run_out_free(&r);
        free(repo);
        return j_finish(&b);
    }
    if (strcmp(name, "open") == 0) {
        NEED(p, "path");
        char *app = body_str(body, bn, "app");
        if (!path_exists(p)) {
            *fail = xstrdup("Path missing");
        } else if (!is_known_path(p)) {
            *fail = xstrdup("Not a known worktree");
        } else if (!app) {
            *fail = xstrdup("Missing app");
        } else if (strcmp(app, "editor") == 0 || strcmp(app, "code") == 0) {
            const char *argv[] = {"open", "-a", g_editor, p, NULL};
            run_out r = run_cmd(NULL, argv);
            if (!r.ok) *fail = xasprintf("Could not open %s (is it installed? Set \"editor\" in ~/.worktree-manager/config.json): %s", g_editor, r.err);
            run_out_free(&r);
        } else if (strcmp(app, "finder") == 0) {
            const char *argv[] = {"open", p, NULL};
            run_out r = run_cmd(NULL, argv);
            run_out_free(&r);
        } else if (strcmp(app, "terminal") == 0) {
            osa("on run a\ntell application \"Terminal\"\nactivate\ndo script \"cd \" & quoted form of item 1 of a\nend tell\nend run", p, NULL, NULL);
        } else {
            *fail = xstrdup("Unknown app");
        }
        free(app);
        free(p);
        return *fail ? NULL : ok_json();
    }
    if (strcmp(name, "openUrl") == 0) {
        NEED(u, "url");
        if (!starts_with(u, "https://")) {
            *fail = xstrdup("Only https links");
            free(u);
            return NULL;
        }
        const char *argv[] = {"open", u, NULL};
        run_out r = run_cmd(NULL, argv);
        run_out_free(&r);
        free(u);
        return ok_json();
    }
    if (strcmp(name, "newChat") == 0) {
        NEED(p, "path");
        if (!path_exists(p) || !is_known_path(p)) {
            *fail = xstrdup("Not a known worktree");
            free(p);
            return NULL;
        }
        osa("on run a\ntell application \"Terminal\"\nactivate\ndo script \"cd \" & quoted form of item 1 of a & \" && \" & item 2 of a\nend tell\nend run", p, g_claude, NULL);
        free(p);
        return ok_json();
    }
    if (strcmp(name, "resumeChat") == 0) {
        NEED(id, "id");
        if (!(id[0] == 0 || valid_id(id))) {
            *fail = xstrdup("Bad id");
            free(id);
            return NULL;
        }
        wtv wts = all_worktrees();
        links_t links = read_links();
        pthread_mutex_lock(&chats_mu);
        cview *views = NULL;
        size_t nv = list_chats_locked(&wts, &links, &views);
        char *dir = NULL;
        bool found = false;
        for (size_t i = 0; i < nv; i++) {
            if (strcmp(views[i].c->id, id) != 0) continue;
            found = true;
            const char *cwd = views[i].c->cwd;
            dir = xstrdup(cwd && path_exists(cwd) ? cwd : g_roots.n ? g_roots.v[0] : g_home);
            break;
        }
        pthread_mutex_unlock(&chats_mu);
        free(views);
        links_free(&links);
        wtv_free(&wts);
        if (!found) {
            *fail = xstrdup("Chat not found");
            free(id);
            return NULL;
        }
        osa("on run a\ntell application \"Terminal\"\nactivate\ndo script \"cd \" & quoted form of item 1 of a & \" && \" & item 3 of a & \" --resume \" & item 2 of a\nend tell\nend run", dir, id, g_claude);
        free(dir);
        free(id);
        return ok_json();
    }
    if (strcmp(name, "linkChat") == 0) {
        NEED(id, "id");
        if (!valid_id(id)) {
            *fail = xstrdup("Bad id");
            free(id);
            return NULL;
        }
        char *path = body_str(body, bn, "path");
        links_t links = read_links();
        links_set(&links, id, path && path[0] ? path : NULL);
        sb b = {0};
        if (links.n == 0) {
            sb_puts(&b, "{}");
        } else {
            sb_puts(&b, "{\n");
            for (size_t i = 0; i < links.n; i++) {
                sb tmp = {0};
                j_str(&tmp, links.keys[i]);
                tmp.n--; // drop the comma
                sb tmp2 = {0};
                j_str(&tmp2, links.vals[i]);
                tmp2.n--;
                sb_printf(&b, "  %.*s: %.*s%s\n", (int)tmp.n, tmp.p, (int)tmp2.n, tmp2.p, i + 1 < links.n ? "," : "");
                sb_free(&tmp);
                sb_free(&tmp2);
            }
            sb_puts(&b, "}");
        }
        char *file = links_path();
        FILE *f = fopen(file, "wb");
        if (!f) {
            *fail = xstrdup(strerror(errno));
        } else {
            fwrite(b.p, 1, b.n, f);
            fclose(f);
        }
        free(file);
        sb_free(&b);
        links_free(&links);
        free(path);
        free(id);
        return *fail ? NULL : ok_json();
    }
    *fail = xstrdup("unknown action");
    return NULL;
#undef NEED
}

// ---------- settings ----------
static const char *const EDITOR_CHOICES[] = {"Visual Studio Code", "Cursor", "Windsurf", "Zed", "Sublime Text", "IntelliJ IDEA", "IntelliJ IDEA CE", "WebStorm", "PyCharm", "PyCharm CE", "GoLand", "RustRover", "Android Studio", "Xcode", "Nova", "BBEdit", "TextMate", "Fleet"};

static bool app_installed(const char *name) {
    if (name[0] == '/') return path_exists(name);
    static const char *const DIRS[] = {"/Applications", "/System/Applications", "/Applications/Utilities", NULL};
    char *full = NULL;
    bool found = false;
    for (size_t i = 0; DIRS[i] && !found; i++) {
        full = xasprintf("%s/%s.app", DIRS[i], name);
        found = path_exists(full);
        free(full);
    }
    if (!found) {
        full = xasprintf("%s/Applications/%s.app", g_home, name);
        found = path_exists(full);
        free(full);
    }
    return found;
}

static size_t count_repos_under(const char *root) {
    strv v = {0};
    add_repo_if_git(&v, xstrdup(root));
    DIR *d = opendir(root);
    if (d) {
        struct dirent *e;
        while ((e = readdir(d))) {
            if (e->d_name[0] == '.' && (e->d_name[1] == 0 || (e->d_name[1] == '.' && e->d_name[2] == 0))) continue;
            add_repo_if_git(&v, pjoin(root, e->d_name));
        }
        closedir(d);
    }
    size_t n = v.n;
    strv_free(&v);
    return n;
}

static void emit_str_list(sb *b, const char *key, const char *const *v, size_t n) {
    j_kaopen(b, key);
    for (size_t i = 0; i < n; i++) j_str(b, v[i]);
    j_aclose(b);
}

char *wtm_config(void) {
    pthread_rwlock_rdlock(&g_cfg_lock);
    sb b = {0};
    j_open(&b);
    j_kaopen(&b, "roots");
    for (size_t i = 0; i < g_roots.n; i++) {
        struct stat st;
        bool exists = stat(g_roots.v[i], &st) == 0 && S_ISDIR(st.st_mode);
        j_open(&b);
        j_kstr(&b, "path", g_roots.v[i]);
        j_kbool(&b, "exists", exists);
        j_kint(&b, "repos", exists ? (long long)count_repos_under(g_roots.v[i]) : 0);
        j_close(&b);
    }
    j_aclose(&b);
    j_kbool(&b, "rootsAuto", g_roots_auto);
    j_kbool(&b, "rootsFromEnv", g_roots_from_env);
    j_kstr(&b, "editor", g_editor);
    j_kbool(&b, "editorFound", app_installed(g_editor));
    j_kbool(&b, "editorFromEnv", g_editor_from_env);
    j_kaopen(&b, "installedEditors");
    for (size_t i = 0; i < sizeof EDITOR_CHOICES / sizeof *EDITOR_CHOICES; i++)
        if (app_installed(EDITOR_CHOICES[i])) j_str(&b, EDITOR_CHOICES[i]);
    j_aclose(&b);
    emit_str_list(&b, "depDirs", (const char *const *)g_depdirs.v, g_depdirs.n);
    j_kstr(&b, "claudeCommand", g_claude);
    j_kopen(&b, "defaults");
    j_kstr(&b, "editor", DEFAULT_EDITOR);
    j_kstr(&b, "claudeCommand", DEFAULT_CLAUDE);
    emit_str_list(&b, "depDirs", DEFAULT_DEP_DIRS, sizeof DEFAULT_DEP_DIRS / sizeof *DEFAULT_DEP_DIRS);
    j_close(&b);
    j_kstr(&b, "path", g_state_dir);
    j_kstr(&b, "error", g_config_error);
    j_close(&b);
    pthread_rwlock_unlock(&g_cfg_lock);
    return j_finish(&b);
}

static char *join_list(const strv *v) {
    sb b = {0};
    for (size_t i = 0; i < v->n; i++) {
        sb_puts(&b, v->v[i]);
        sb_putc(&b, '\n');
    }
    return sb_take(&b);
}

static void pretty_list(sb *out, const char *key, const strv *v, bool *first) {
    sb_printf(out, "%s  ", *first ? "" : ",\n");
    *first = false;
    sb k = {0};
    j_str(&k, key);
    sb_printf(out, "%.*s: [", (int)k.n - 1, k.p);
    sb_free(&k);
    for (size_t i = 0; i < v->n; i++) {
        sb e = {0};
        j_str(&e, v->v[i]);
        sb_printf(out, "%s%.*s", i ? ", " : "", (int)e.n - 1, e.p);
        sb_free(&e);
    }
    sb_putc(out, ']');
}
static void pretty_str(sb *out, const char *key, const char *val, bool *first) {
    sb k = {0}, v = {0};
    j_str(&k, key);
    j_str(&v, val);
    sb_printf(out, "%s  %.*s: %.*s", *first ? "" : ",\n", (int)k.n - 1, k.p, (int)v.n - 1, v.p);
    *first = false;
    sb_free(&k);
    sb_free(&v);
}

// Replaces config.json with the submitted settings (anything equal to its default is left out) and reloads.
static char *do_save_config(const char *body, size_t bn, char **fail) {
    strv roots = {0}, deps = {0};
    char *editor = NULL, *claude = NULL;
    jit o;
    span k, v;
    if (!body || !jit_object(&o, span_trim(body, bn))) {
        *fail = xstrdup("Expected a JSON object");
        return NULL;
    }
    while (!*fail && jit_next_member(&o, &k, &v)) {
        if (key_is(k, "roots") || key_is(k, "depDirs")) {
            bool is_roots = key_is(k, "roots");
            jit a;
            span el;
            if (!jit_array(&a, v)) {
                *fail = xasprintf("\"%.*s\" must be a list", (int)k.n, k.p);
                break;
            }
            while (jit_next_element(&a, &el)) {
                char *x = span_decode(el);
                if (!x) {
                    *fail = xasprintf("\"%.*s\" must contain only text", (int)k.n, k.p);
                    break;
                }
                // trim surrounding spaces
                size_t n = strlen(x), st = 0;
                while (n > st && (x[n - 1] == ' ' || x[n - 1] == '\t')) n--;
                while (st < n && (x[st] == ' ' || x[st] == '\t')) st++;
                char *t = xstrndup(x + st, n - st);
                free(x);
                if (!t[0]) {
                    free(t);
                    continue;
                }
                if (is_roots) {
                    char *e = expand_home(t);
                    size_t en = strlen(e);
                    while (en > 1 && e[en - 1] == '/') e[--en] = 0;
                    struct stat sts;
                    if (stat(e, &sts) != 0 || !S_ISDIR(sts.st_mode)) *fail = xasprintf("Folder not found: %s", t);
                    else if (!strv_has(&roots, e)) {
                        strv_push(&roots, e);
                        e = NULL;
                    }
                    free(e);
                    free(t);
                } else {
                    if (!valid_dep_name(t)) *fail = xasprintf("“%s” is not a folder name; use names like node_modules, not paths", t);
                    else if (!strv_has(&deps, t)) {
                        strv_push(&deps, t);
                        t = NULL;
                    }
                    free(t);
                }
                if (*fail) break;
            }
        } else if (key_is(k, "editor") || key_is(k, "claudeCommand")) {
            char *x = span_decode(v);
            if (x) {
                size_t n = strlen(x), st = 0;
                while (n > st && (x[n - 1] == ' ' || x[n - 1] == '\t')) n--;
                while (st < n && (x[st] == ' ' || x[st] == '\t')) st++;
                char *t = xstrndup(x + st, n - st);
                free(x);
                x = t;
            }
            if (!x || !x[0]) *fail = xasprintf("%s can't be empty", key_is(k, "editor") ? "The editor" : "The Claude command");
            else if (strpbrk(x, "\n\r")) *fail = xstrdup("Values can't contain line breaks");
            else if (key_is(k, "editor")) {
                free(editor);
                editor = x;
                x = NULL;
            } else {
                free(claude);
                claude = x;
                x = NULL;
            }
            free(x);
        }
    }
    if (*fail) goto out;

    sb file = {0};
    bool first = true;
    sb_puts(&file, "{\n");
    if (roots.n) pretty_list(&file, "roots", &roots, &first);
    if (editor && strcmp(editor, DEFAULT_EDITOR) != 0) pretty_str(&file, "editor", editor, &first);
    bool deps_default = deps.n == sizeof DEFAULT_DEP_DIRS / sizeof *DEFAULT_DEP_DIRS;
    for (size_t i = 0; deps_default && i < deps.n; i++) deps_default = strcmp(deps.v[i], DEFAULT_DEP_DIRS[i]) == 0;
    if (deps.n && !deps_default) pretty_list(&file, "depDirs", &deps, &first);
    if (claude && strcmp(claude, DEFAULT_CLAUDE) != 0) pretty_str(&file, "claudeCommand", claude, &first);
    sb_puts(&file, first ? "}\n" : "\n}\n");
    if (first) { // everything is default
        file.n = 0;
        sb_puts(&file, "{}\n");
    }

    char *path = pjoin(g_state_dir, "config.json"), *tmp = pjoin(g_state_dir, "config.json.tmp");
    FILE *f = fopen(tmp, "wb");
    if (!f || fwrite(file.p, 1, file.n, f) != file.n || fclose(f) != 0 || rename(tmp, path) != 0)
        *fail = xasprintf("Couldn't write %s: %s", path, strerror(errno));
    free(path);
    free(tmp);
    sb_free(&file);
    if (*fail) goto out;

    pthread_rwlock_wrlock(&g_cfg_lock);
    char *old_roots = join_list(&g_roots), *old_deps = join_list(&g_depdirs);
    config_load();
    char *new_roots = join_list(&g_roots), *new_deps = join_list(&g_depdirs);
    bool roots_changed = strcmp(old_roots, new_roots) != 0, deps_changed = strcmp(old_deps, new_deps) != 0;
    free(old_roots), free(new_roots), free(old_deps), free(new_deps);
    if (deps_changed) { // cached "dependency size" figures no longer match; measure again on the next refresh
        pthread_mutex_lock(&SZ.mu);
        for (size_t i = 0; i < SZ.ndone; i++) SZ.done[i].at = 0;
        pthread_mutex_unlock(&SZ.mu);
    }
    if (roots_changed) { // transcript mentions were matched against the old folders
        pthread_mutex_lock(&chats_mu);
        for (size_t i = 0; i < chat_cache_n; i++) {
            free(chat_cache[i].path);
            chat_free(chat_cache[i].c);
        }
        chat_cache_n = 0;
        pthread_mutex_unlock(&chats_mu);
    }
    pthread_rwlock_unlock(&g_cfg_lock);
out:
    strv_free(&roots);
    strv_free(&deps);
    free(editor);
    free(claude);
    return *fail ? NULL : ok_json();
}

// ---------- entry points ----------
char *wtm_state(void) {
    pthread_rwlock_rdlock(&g_cfg_lock);
    char *r = state_impl();
    pthread_rwlock_unlock(&g_cfg_lock);
    return r;
}

char *wtm_chats(void) {
    pthread_rwlock_rdlock(&g_cfg_lock);
    char *r = chats_impl();
    pthread_rwlock_unlock(&g_cfg_lock);
    return r;
}

char *wtm_action(const char *name, const char *body, size_t body_len, int *status) {
    char *fail = NULL;
    char *res;
    if (strcmp(name, "saveConfig") == 0) { // takes the write lock itself
        res = do_save_config(body, body_len, &fail);
    } else {
        pthread_rwlock_rdlock(&g_cfg_lock);
        res = do_action(name, body, body_len, &fail);
        pthread_rwlock_unlock(&g_cfg_lock);
    }
    if (res && !fail) {
        pr_cache_clear();
        *status = 200;
        return res;
    }
    free(res);
    *status = 500;
    char *j = error_json(fail ? fail : "failed");
    free(fail);
    return j;
}
