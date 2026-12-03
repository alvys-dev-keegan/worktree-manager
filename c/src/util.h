// Small shared helpers: growable strings, subprocesses, a bounded thread pool, JSON writing and reading.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// ---------- growable string ----------
typedef struct {
    char *p;
    size_t n, cap;
} sb;

void sb_free(sb *b);
void sb_add(sb *b, const char *s, size_t n);
void sb_puts(sb *b, const char *s);
void sb_putc(sb *b, char c);
void sb_printf(sb *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
char *sb_take(sb *b); // NUL-terminated heap string; the buffer is reset

char *xstrdup(const char *s);
char *xstrndup(const char *s, size_t n);
char *xasprintf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void *xrealloc(void *p, size_t n);

// ---------- subprocesses ----------
typedef struct {
    bool ok;     // exited with status 0
    char *out;   // stdout, trimmed
    char *err;   // stderr, trimmed
} run_out;

// argv is NULL-terminated and argv[0] is looked up on PATH. stdin is /dev/null.
run_out run_cmd(const char *cwd, const char *const argv[]);
void run_out_free(run_out *r);

// ---------- thread pool ----------
typedef void (*job_fn)(void *ctx, size_t index);
// Runs fn(ctx, 0..n-1) on at most `threads` threads and returns when all are done.
void par_for(size_t n, int threads, job_fn fn, void *ctx);
int default_threads(void);

// ---------- JSON writer ----------
// Every value is followed by a comma; closing a container drops the trailing one.
void j_open(sb *b);                        // {
void j_close(sb *b);                       // }
void j_aopen(sb *b);                       // [
void j_aclose(sb *b);                      // ]
void j_kopen(sb *b, const char *k);        // "k":{
void j_kaopen(sb *b, const char *k);       // "k":[
void j_kstr(sb *b, const char *k, const char *v); // v == NULL writes null
void j_kint(sb *b, const char *k, long long v);
void j_kbool(sb *b, const char *k, bool v);
void j_knull(sb *b, const char *k);
void j_str(sb *b, const char *v);          // array element
char *j_finish(sb *b);                     // strips the last comma, returns the heap string

// ---------- JSON reader (no allocation; works on spans of the source text) ----------
typedef struct {
    const char *p;
    size_t n;
} span;

typedef struct {
    const char *cur, *end;
} jit;

const char *js_skip(const char *s, const char *end); // end of the value starting at s, or NULL
bool jit_object(jit *it, span v);                    // v must be an object
bool jit_array(jit *it, span v);                     // v must be an array
bool jit_next_member(jit *it, span *key, span *val); // key is the raw text without quotes
bool jit_next_element(jit *it, span *val);
bool span_is_string(span v);
bool span_streq(span v, const char *lit);            // an undecorated string equal to lit
bool span_lit(span v, const char *lit);              // true / false / null
bool span_u64(span v, uint64_t *out);
char *span_decode(span v);                           // decoded string (heap); NULL if v is not a string
bool key_is(span key, const char *lit);
span span_trim(const char *p, size_t n);
