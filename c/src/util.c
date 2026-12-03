#include "util.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

// ---------- memory and strings ----------
void *xrealloc(void *p, size_t n) {
    void *q = realloc(p, n ? n : 1);
    if (!q) {
        fputs("out of memory\n", stderr);
        abort();
    }
    return q;
}

char *xstrndup(const char *s, size_t n) {
    char *d = xrealloc(NULL, n + 1);
    memcpy(d, s, n);
    d[n] = 0;
    return d;
}

char *xstrdup(const char *s) { return xstrndup(s, strlen(s)); }

char *xasprintf(const char *fmt, ...) {
    va_list ap, ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    char *d = xrealloc(NULL, (size_t)n + 1);
    vsnprintf(d, (size_t)n + 1, fmt, ap2);
    va_end(ap2);
    return d;
}

static void sb_reserve(sb *b, size_t extra) {
    if (b->n + extra + 1 <= b->cap) return;
    size_t cap = b->cap ? b->cap : 256;
    while (cap < b->n + extra + 1) cap *= 2;
    b->p = xrealloc(b->p, cap);
    b->cap = cap;
}

void sb_add(sb *b, const char *s, size_t n) {
    sb_reserve(b, n);
    memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = 0;
}
void sb_puts(sb *b, const char *s) { sb_add(b, s, strlen(s)); }
void sb_putc(sb *b, char c) { sb_add(b, &c, 1); }

void sb_printf(sb *b, const char *fmt, ...) {
    va_list ap, ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    sb_reserve(b, (size_t)n);
    vsnprintf(b->p + b->n, (size_t)n + 1, fmt, ap2);
    va_end(ap2);
    b->n += (size_t)n;
}

char *sb_take(sb *b) {
    if (!b->p) return xstrdup("");
    char *r = b->p;
    b->p = NULL;
    b->n = b->cap = 0;
    return r;
}
void sb_free(sb *b) {
    free(b->p);
    b->p = NULL;
    b->n = b->cap = 0;
}

static char *trim_take(sb *b) {
    char *s = sb_take(b);
    size_t n = strlen(s), a = 0;
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\n' || s[n - 1] == '\r' || s[n - 1] == '\t')) n--;
    while (a < n && (s[a] == ' ' || s[a] == '\n' || s[a] == '\r' || s[a] == '\t')) a++;
    memmove(s, s + a, n - a);
    s[n - a] = 0;
    return s;
}

// ---------- subprocesses ----------
void run_out_free(run_out *r) {
    free(r->out);
    free(r->err);
    r->out = r->err = NULL;
}

run_out run_cmd(const char *cwd, const char *const argv[]) {
    run_out r = {false, xstrdup(""), xstrdup("")};
    int po[2], pe[2];
    if (pipe(po) != 0) {
        free(r.err);
        r.err = xstrdup(strerror(errno));
        return r;
    }
    if (pipe(pe) != 0) {
        close(po[0]);
        close(po[1]);
        free(r.err);
        r.err = xstrdup(strerror(errno));
        return r;
    }
    posix_spawn_file_actions_t fa;
    posix_spawnattr_t at;
    posix_spawn_file_actions_init(&fa);
    posix_spawnattr_init(&at);
    // Children inherit only what is listed below, so concurrent spawns never hold each other's pipes open.
    posix_spawnattr_setflags(&at, POSIX_SPAWN_CLOEXEC_DEFAULT);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_adddup2(&fa, po[1], 1);
    posix_spawn_file_actions_adddup2(&fa, pe[1], 2);
    if (cwd) posix_spawn_file_actions_addchdir_np(&fa, cwd);

    pid_t pid;
    int rc = posix_spawnp(&pid, argv[0], &fa, &at, (char *const *)argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&at);
    close(po[1]);
    close(pe[1]);
    if (rc != 0) {
        close(po[0]);
        close(pe[0]);
        free(r.err);
        r.err = xstrdup(strerror(rc));
        return r;
    }

    sb out = {0}, err = {0};
    struct pollfd fds[2] = {{po[0], POLLIN, 0}, {pe[0], POLLIN, 0}};
    int open_fds = 2;
    char buf[65536];
    while (open_fds > 0) {
        if (poll(fds, 2, -1) < 0) {
            if (errno == EINTR) continue;
            break;
        }
        for (int i = 0; i < 2; i++) {
            if (fds[i].fd < 0 || !(fds[i].revents & (POLLIN | POLLHUP | POLLERR))) continue;
            ssize_t n = read(fds[i].fd, buf, sizeof buf);
            if (n > 0) {
                sb_add(i == 0 ? &out : &err, buf, (size_t)n);
            } else if (n == 0 || errno != EINTR) {
                close(fds[i].fd);
                fds[i].fd = -1;
                open_fds--;
            }
        }
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    free(r.out);
    free(r.err);
    r.out = trim_take(&out);
    r.err = trim_take(&err);
    r.ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
    return r;
}

// ---------- thread pool ----------
typedef struct {
    size_t n;
    size_t next;
    job_fn fn;
    void *ctx;
} par_state;

static void *par_main(void *arg) {
    par_state *s = arg;
    for (;;) {
        size_t i = __atomic_fetch_add(&s->next, 1, __ATOMIC_RELAXED);
        if (i >= s->n) return NULL;
        s->fn(s->ctx, i);
    }
}

int default_threads(void) {
    const char *e = getenv("WTM_THREADS");
    int n = e ? atoi(e) : 0;
    return n > 0 ? n : 12;
}

void par_for(size_t n, int threads, job_fn fn, void *ctx) {
    if (n == 0) return;
    par_state s = {n, 0, fn, ctx};
    size_t extra = (size_t)(threads > 1 ? threads - 1 : 0);
    if (extra > n - 1) extra = n - 1;
    pthread_t tids[64];
    if (extra > 64) extra = 64;
    size_t started = 0;
    for (; started < extra; started++) {
        if (pthread_create(&tids[started], NULL, par_main, &s) != 0) break;
    }
    par_main(&s);
    for (size_t i = 0; i < started; i++) pthread_join(tids[i], NULL);
}

// ---------- JSON writer ----------
static void j_escape(sb *b, const char *s) {
    sb_putc(b, '"');
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        switch (*p) {
        case '"': sb_puts(b, "\\\""); break;
        case '\\': sb_puts(b, "\\\\"); break;
        case '\n': sb_puts(b, "\\n"); break;
        case '\r': sb_puts(b, "\\r"); break;
        case '\t': sb_puts(b, "\\t"); break;
        default:
            if (*p < 0x20) sb_printf(b, "\\u%04x", *p);
            else sb_putc(b, (char)*p);
        }
    }
    sb_putc(b, '"');
}
static void j_key_only(sb *b, const char *k) {
    j_escape(b, k);
    sb_putc(b, ':');
}
static void j_end(sb *b, char c) {
    if (b->n && b->p[b->n - 1] == ',') b->n--;
    sb_putc(b, c);
    sb_putc(b, ',');
}
void j_open(sb *b) { sb_putc(b, '{'); }
void j_close(sb *b) { j_end(b, '}'); }
void j_aopen(sb *b) { sb_putc(b, '['); }
void j_aclose(sb *b) { j_end(b, ']'); }
void j_kopen(sb *b, const char *k) {
    j_key_only(b, k);
    sb_putc(b, '{');
}
void j_kaopen(sb *b, const char *k) {
    j_key_only(b, k);
    sb_putc(b, '[');
}
void j_kstr(sb *b, const char *k, const char *v) {
    j_key_only(b, k);
    if (v) j_escape(b, v);
    else sb_puts(b, "null");
    sb_putc(b, ',');
}
void j_kint(sb *b, const char *k, long long v) {
    j_key_only(b, k);
    sb_printf(b, "%lld,", v);
}
void j_kbool(sb *b, const char *k, bool v) {
    j_key_only(b, k);
    sb_puts(b, v ? "true," : "false,");
}
void j_knull(sb *b, const char *k) {
    j_key_only(b, k);
    sb_puts(b, "null,");
}
void j_str(sb *b, const char *v) {
    j_escape(b, v);
    sb_putc(b, ',');
}
char *j_finish(sb *b) {
    if (b->n && b->p[b->n - 1] == ',') b->n--, b->p[b->n] = 0;
    return sb_take(b);
}

// ---------- JSON reader ----------
static const char *skip_ws(const char *s, const char *e) {
    while (s < e && (*s == ' ' || *s == '\n' || *s == '\t' || *s == '\r')) s++;
    return s;
}

static const char *skip_string(const char *s, const char *e) { // s is at the opening quote
    s++;
    while (s < e) {
        char c = *s;
        if (c == '\\') {
            s += 2;
            continue;
        }
        if (c == '"') return s + 1;
        s++;
    }
    return NULL;
}

const char *js_skip(const char *s, const char *e) {
    s = skip_ws(s, e);
    if (s >= e) return NULL;
    char c = *s;
    if (c == '"') return skip_string(s, e);
    if (c == '{' || c == '[') {
        int depth = 0;
        while (s < e) {
            c = *s;
            if (c == '"') {
                s = skip_string(s, e);
                if (!s) return NULL;
                continue;
            }
            if (c == '{' || c == '[') depth++;
            else if (c == '}' || c == ']') {
                if (--depth == 0) return s + 1;
            }
            s++;
        }
        return NULL;
    }
    while (s < e && *s != ',' && *s != '}' && *s != ']' && *s != ' ' && *s != '\n' && *s != '\t' && *s != '\r') s++;
    return s;
}

bool jit_object(jit *it, span v) {
    if (v.n < 2 || v.p[0] != '{') return false;
    it->cur = v.p + 1;
    it->end = v.p + v.n;
    return true;
}
bool jit_array(jit *it, span v) {
    if (v.n < 2 || v.p[0] != '[') return false;
    it->cur = v.p + 1;
    it->end = v.p + v.n;
    return true;
}

bool jit_next_member(jit *it, span *key, span *val) {
    const char *s = it->cur;
    while (s < it->end && (*s == ',' || *s == ' ' || *s == '\n' || *s == '\t' || *s == '\r')) s++;
    if (s >= it->end || *s != '"') return false;
    const char *ke = skip_string(s, it->end);
    if (!ke) return false;
    key->p = s + 1;
    key->n = (size_t)(ke - s) - 2;
    s = skip_ws(ke, it->end);
    if (s >= it->end || *s != ':') return false;
    s = skip_ws(s + 1, it->end);
    const char *ve = js_skip(s, it->end);
    if (!ve) return false;
    val->p = s;
    val->n = (size_t)(ve - s);
    it->cur = ve;
    return true;
}

bool jit_next_element(jit *it, span *val) {
    const char *s = it->cur;
    while (s < it->end && (*s == ',' || *s == ' ' || *s == '\n' || *s == '\t' || *s == '\r')) s++;
    if (s >= it->end || *s == ']') return false;
    const char *ve = js_skip(s, it->end);
    if (!ve) return false;
    val->p = s;
    val->n = (size_t)(ve - s);
    it->cur = ve;
    return true;
}

bool span_is_string(span v) { return v.n >= 2 && v.p[0] == '"'; }
bool span_streq(span v, const char *lit) {
    size_t n = strlen(lit);
    return span_is_string(v) && v.n == n + 2 && memcmp(v.p + 1, lit, n) == 0;
}
bool span_lit(span v, const char *lit) { return v.n == strlen(lit) && memcmp(v.p, lit, v.n) == 0; }
bool key_is(span key, const char *lit) { return key.n == strlen(lit) && memcmp(key.p, lit, key.n) == 0; }

bool span_u64(span v, uint64_t *out) {
    if (v.n == 0) return false;
    uint64_t x = 0;
    for (size_t i = 0; i < v.n; i++) {
        if (v.p[i] < '0' || v.p[i] > '9') return false;
        x = x * 10 + (uint64_t)(v.p[i] - '0');
    }
    *out = x;
    return true;
}

static int hex4(const char *s, const char *e, unsigned *out) {
    if (e - s < 4) return 0;
    unsigned x = 0;
    for (int i = 0; i < 4; i++) {
        char c = s[i];
        x <<= 4;
        if (c >= '0' && c <= '9') x |= (unsigned)(c - '0');
        else if (c >= 'a' && c <= 'f') x |= (unsigned)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') x |= (unsigned)(c - 'A' + 10);
        else return 0;
    }
    *out = x;
    return 1;
}

static char *put_utf8(char *d, unsigned cp) {
    if (cp < 0x80) *d++ = (char)cp;
    else if (cp < 0x800) {
        *d++ = (char)(0xC0 | (cp >> 6));
        *d++ = (char)(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        *d++ = (char)(0xE0 | (cp >> 12));
        *d++ = (char)(0x80 | ((cp >> 6) & 0x3F));
        *d++ = (char)(0x80 | (cp & 0x3F));
    } else {
        *d++ = (char)(0xF0 | (cp >> 18));
        *d++ = (char)(0x80 | ((cp >> 12) & 0x3F));
        *d++ = (char)(0x80 | ((cp >> 6) & 0x3F));
        *d++ = (char)(0x80 | (cp & 0x3F));
    }
    return d;
}

char *span_decode(span v) {
    if (!span_is_string(v) || v.p[v.n - 1] != '"') return NULL;
    const char *s = v.p + 1, *e = v.p + v.n - 1;
    char *out = xrealloc(NULL, v.n + 4), *d = out;
    while (s < e) {
        if (*s != '\\') {
            *d++ = *s++;
            continue;
        }
        s++;
        if (s >= e) break;
        switch (*s++) {
        case 'n': *d++ = '\n'; break;
        case 't': *d++ = '\t'; break;
        case 'r': *d++ = '\r'; break;
        case 'b': *d++ = '\b'; break;
        case 'f': *d++ = '\f'; break;
        case 'u': {
            unsigned cp;
            if (!hex4(s, e, &cp)) break;
            s += 4;
            if (cp >= 0xD800 && cp < 0xDC00 && e - s >= 6 && s[0] == '\\' && s[1] == 'u') {
                unsigned lo;
                if (hex4(s + 2, e, &lo) && lo >= 0xDC00 && lo < 0xE000) {
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    s += 6;
                }
            }
            if (cp >= 0xD800 && cp < 0xE000) cp = 0xFFFD;
            d = put_utf8(d, cp);
            break;
        }
        default: *d++ = s[-1]; // \" \\ \/ and anything unknown
        }
    }
    *d = 0;
    return out;
}

span span_trim(const char *p, size_t n) {
    while (n > 0 && (p[n - 1] == '\n' || p[n - 1] == '\r' || p[n - 1] == ' ' || p[n - 1] == '\t')) n--;
    while (n > 0 && (*p == ' ' || *p == '\t')) p++, n--;
    return (span){p, n};
}
