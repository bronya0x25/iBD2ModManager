// skelconv.c -- Spine 4.1 JSON skeleton -> Spine 4.1 binary (.skel), in the dylib (0.6.12).
//
// An implementation of the Spine 4.1 JSON and binary formats as Esoteric Software documents them (no Spine Runtimes
// code). It is tools/spine_json2skel.py ported function by function, and its output is byte-identical to the Python tool's:
// regtest/run.sh compares the two on the fixtures under regtest/skel/, and the 197 JSON skeletons of the installed mods
// compared equal when it was written (regtest/skelconv_test.c --check). The two tools differ
// only on malformed input, where Python is sometimes more lenient (hex colors with signs or spaces, duplicate keys, lone
// surrogates in strings that are never written): both still refuse it, or the game never sees the difference.
//
// The JSON is tokenized into one flat array (16 bytes a token) over the file's own bytes: strings and numbers stay where
// they are and are decoded when used, and an array of numbers (vertices, uvs, triangles, curves: most of a skeleton's
// bytes) is one token holding the span, so a 54 MiB skeleton needs some 40 MiB of tokens, not a tree of millions of
// nodes. Numbers follow the Python tool: decimal -> double -> float32. The Clinger fast path (an exact mantissa under
// 2^53 and an exponent within +-22: one correctly rounded multiplication or division) gives the same double as strtod,
// which handles everything else.
#include "skelconv.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdarg.h>
#include <setjmp.h>
#include <math.h>

// ---------------------------------------------------------------- tokens ----
enum { T_NULL, T_FALSE, T_TRUE, T_NUM, T_STR, T_ARR, T_OBJ, T_NUMS };
// T_STR: off/len = the raw bytes between the quotes, esc = holds a backslash. T_NUM: off/len = the text. T_ARR/T_OBJ:
// n = elements / members, len = the index of the first token after the value (its children follow it; a member is a
// key token and its value). T_NUMS: an array of numbers, off/len = the text between the brackets, n = the count.
typedef struct { uint8_t t, esc; uint16_t pad; uint32_t off, len, n; } tok_t;
typedef struct { unsigned char *p; size_t n, cap; } buf_t;
typedef struct { uint32_t koff, klen, hash; int32_t val; } sent_t;
typedef struct { uint32_t *slots; uint32_t cap; sent_t *ents; uint32_t n, capents; buf_t keys; } smap_t;   // string -> int, insertion ordered
typedef struct { const unsigned char *p; size_t n; } sv_t;
#define ROOT 1u   // token 0 is a dummy, so that 0 means "absent" everywhere

typedef struct {
    const unsigned char *src; size_t n, pos;
    tok_t *tok; uint32_t ntok, captok;
    jmp_buf jb; int rc; char err[240];
    bool nonessential;
    buf_t body, abuf, tbuf, s1, s2, s3; buf_t *cur;  // the body; an animation; a timeline; string scratches (s3: key_is only)
    smap_t strings, bones, slots, ik, transform, pathc, events, skins;
    uint32_t *skin_order; uint32_t nskins;           // skin tokens in binary order: the default skin(s) first
} cx_t;

static void fail(cx_t *c, int rc, const char *fmt, ...) __attribute__((noreturn, format(printf, 3, 4)));
static void fail(cx_t *c, int rc, const char *fmt, ...) {
    va_list ap; va_start(ap, fmt); vsnprintf(c->err, sizeof c->err, fmt, ap); va_end(ap);
    c->rc = rc; longjmp(c->jb, 1);
}
static void buf_reserve(cx_t *c, buf_t *b, size_t extra) {
    if (b->n + extra <= b->cap) return;
    size_t nc = b->cap ? b->cap * 2 : 4096; while (nc < b->n + extra) nc *= 2;
    unsigned char *np = realloc(b->p, nc); if (!np) fail(c, 1, "out of memory (%zu bytes)", nc);
    b->p = np; b->cap = nc;
}
static void buf_add(cx_t *c, buf_t *b, const void *p, size_t n) { buf_reserve(c, b, n); memcpy(b->p + b->n, p, n); b->n += n; }
static void buf_byte(cx_t *c, buf_t *b, unsigned v) { buf_reserve(c, b, 1); b->p[b->n++] = (unsigned char)v; }

// ---------------------------------------------------------------- string map ----
static uint32_t fnv(const unsigned char *s, size_t n) { uint32_t h = 2166136261u; for (size_t i = 0; i < n; i++) { h ^= s[i]; h *= 16777619u; } return h; }
static void smap_free(smap_t *m) { free(m->slots); free(m->ents); free(m->keys.p); memset(m, 0, sizeof *m); }
static void smap_rehash(cx_t *c, smap_t *m) {
    uint32_t nc = m->cap ? m->cap * 2 : 64;
    uint32_t *ns = calloc(nc, sizeof *ns); if (!ns) fail(c, 1, "out of memory");
    for (uint32_t i = 0; i < m->n; i++) { uint32_t j = m->ents[i].hash & (nc - 1); while (ns[j]) j = (j + 1) & (nc - 1); ns[j] = i + 1; }
    free(m->slots); m->slots = ns; m->cap = nc;
}
static int32_t smap_find(smap_t *m, const unsigned char *k, size_t n, uint32_t h, uint32_t *slot) {   // the entry index, -1 absent
    if (!m->cap) { *slot = 0; return -1; }
    uint32_t j = h & (m->cap - 1);
    for (;;) {
        uint32_t e = m->slots[j]; if (!e) { *slot = j; return -1; }
        sent_t *s = &m->ents[e - 1];
        if (s->hash == h && s->klen == n && !memcmp(m->keys.p + s->koff, k, n)) { *slot = j; return (int32_t)(e - 1); }
        j = (j + 1) & (m->cap - 1);
    }
}
static int32_t smap_get(smap_t *m, const unsigned char *k, size_t n) { uint32_t s; int32_t e = smap_find(m, k, n, fnv(k, n), &s); return e < 0 ? -1 : m->ents[e].val; }
// Inserts k -> v, or replaces the value when the key is there (a Python dict comprehension: the later wins). Returns the
// entry index (insertion order), and reports whether it was new.
static uint32_t smap_put(cx_t *c, smap_t *m, const unsigned char *k, size_t n, int32_t v, bool *isnew) {
    uint32_t h = fnv(k, n), slot; int32_t e = smap_find(m, k, n, h, &slot);
    if (e >= 0) { m->ents[e].val = v; if (isnew) *isnew = false; return (uint32_t)e; }
    if ((m->n + 1) * 2 > m->cap) { smap_rehash(c, m); smap_find(m, k, n, h, &slot); }
    if (m->n == m->capents) { uint32_t nc = m->capents ? m->capents * 2 : 64; sent_t *ne = realloc(m->ents, (size_t)nc * sizeof *ne); if (!ne) fail(c, 1, "out of memory"); m->ents = ne; m->capents = nc; }
    sent_t *s = &m->ents[m->n]; s->koff = (uint32_t)m->keys.n; s->klen = (uint32_t)n; s->hash = h; s->val = v;
    buf_add(c, &m->keys, k, n);
    m->slots[slot] = m->n + 1; if (isnew) *isnew = true;
    return m->n++;
}

// ---------------------------------------------------------------- tokenizer ----
static uint32_t tok_push(cx_t *c, int t, uint32_t off, uint32_t len, uint32_t n, int esc) {
    if (c->ntok == c->captok) {
        uint32_t nc = c->captok ? c->captok * 2 : 4096; if (nc < c->captok) fail(c, 1, "too many tokens");
        tok_t *nt = realloc(c->tok, (size_t)nc * sizeof *nt); if (!nt) fail(c, 1, "out of memory (%u tokens)", nc);
        c->tok = nt; c->captok = nc;
    }
    tok_t *k = &c->tok[c->ntok]; k->t = (uint8_t)t; k->esc = (uint8_t)esc; k->pad = 0; k->off = off; k->len = len; k->n = n;
    return c->ntok++;
}
static inline bool isdig(unsigned ch) { return ch >= '0' && ch <= '9'; }
static void ws(cx_t *c) { while (c->pos < c->n) { unsigned char ch = c->src[c->pos]; if (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r') c->pos++; else break; } }
// A JSON number at c->pos (Python's json also takes NaN, Infinity and -Infinity); advances past it, or returns false.
static bool scan_number(cx_t *c) {
    size_t p = c->pos, n = c->n; const unsigned char *s = c->src;
    if (p < n && s[p] == '-') p++;
    if (p < n && s[p] == 'I') { if (n - p >= 8 && !memcmp(s + p, "Infinity", 8)) { c->pos = p + 8; return true; } return false; }
    if (p < n && s[p] == 'N') { if (p == c->pos && n - p >= 3 && !memcmp(s + p, "NaN", 3)) { c->pos = p + 3; return true; } return false; }
    if (p >= n || !isdig(s[p])) return false;
    if (s[p] == '0') p++; else while (p < n && isdig(s[p])) p++;
    if (p < n && s[p] == '.') { p++; if (p >= n || !isdig(s[p])) return false; while (p < n && isdig(s[p])) p++; }
    if (p < n && (s[p] == 'e' || s[p] == 'E')) { p++; if (p < n && (s[p] == '+' || s[p] == '-')) p++; if (p >= n || !isdig(s[p])) return false; while (p < n && isdig(s[p])) p++; }
    c->pos = p; return true;
}
static int hexv(unsigned ch) { return isdig(ch) ? (int)(ch - '0') : (ch >= 'a' && ch <= 'f') ? (int)(ch - 'a' + 10) : (ch >= 'A' && ch <= 'F') ? (int)(ch - 'A' + 10) : -1; }
static void scan_string(cx_t *c, uint32_t *off, uint32_t *len, int *esc) {   // at the opening quote; strict UTF-8, no control characters
    size_t p = c->pos + 1, n = c->n; const unsigned char *s = c->src; *esc = 0; *off = (uint32_t)p;
    for (;;) {
        if (p >= n) fail(c, 1, "unterminated string");
        unsigned char ch = s[p];
        if (ch == '"') break;
        if (ch == '\\') {
            *esc = 1; p++; if (p >= n) fail(c, 1, "unterminated string");
            unsigned char e = s[p++];
            if (e == 'u') { for (int i = 0; i < 4; i++, p++) if (p >= n || hexv(s[p]) < 0) fail(c, 1, "bad \\u escape"); }
            else if (!strchr("\"\\/bfnrt", e)) fail(c, 1, "bad escape \\%c", e);
            continue;
        }
        if (ch < 0x20) fail(c, 1, "control character in a string");
        if (ch < 0x80) { p++; continue; }
        size_t need; unsigned lo = 0x80, hi = 0xBF;
        if (ch >= 0xC2 && ch <= 0xDF) need = 1;
        else if (ch == 0xE0) { need = 2; lo = 0xA0; }
        else if (ch >= 0xE1 && ch <= 0xEC) need = 2;
        else if (ch == 0xED) { need = 2; hi = 0x9F; }
        else if (ch >= 0xEE && ch <= 0xEF) need = 2;
        else if (ch == 0xF0) { need = 3; lo = 0x90; }
        else if (ch >= 0xF1 && ch <= 0xF3) need = 3;
        else if (ch == 0xF4) { need = 3; hi = 0x8F; }
        else fail(c, 1, "invalid UTF-8");
        if (n - p <= need) fail(c, 1, "invalid UTF-8");
        if (s[p + 1] < lo || s[p + 1] > hi) fail(c, 1, "invalid UTF-8");
        for (size_t i = 2; i <= need; i++) if (s[p + i] < 0x80 || s[p + i] > 0xBF) fail(c, 1, "invalid UTF-8");
        p += need + 1;
    }
    *len = (uint32_t)(p - *off); c->pos = p + 1;
}
static uint32_t parse_value(cx_t *c, int depth);
static bool parse_numbers(cx_t *c, uint32_t *count) {   // at the first element of an array that starts with a number; false = not all numbers
    size_t save = c->pos; uint32_t k = 0;
    for (;;) {
        ws(c);
        if (!scan_number(c)) { c->pos = save; return false; }
        k++; ws(c);
        if (c->pos < c->n && c->src[c->pos] == ',') { c->pos++; continue; }
        if (c->pos < c->n && c->src[c->pos] == ']') { *count = k; return true; }
        c->pos = save; return false;
    }
}
static uint32_t parse_value(cx_t *c, int depth) {
    if (depth > 64) fail(c, 1, "nesting too deep");
    ws(c);
    if (c->pos >= c->n) fail(c, 1, "unexpected end of the JSON");
    unsigned char ch = c->src[c->pos];
    if (ch == '{') {
        uint32_t me = tok_push(c, T_OBJ, (uint32_t)c->pos, 0, 0, 0), count = 0; c->pos++;
        ws(c);
        if (c->pos < c->n && c->src[c->pos] == '}') { c->pos++; }
        else for (;;) {
            ws(c);
            if (c->pos >= c->n || c->src[c->pos] != '"') fail(c, 1, "expected a key at byte %zu", c->pos);
            uint32_t off, len; int esc; scan_string(c, &off, &len, &esc); tok_push(c, T_STR, off, len, 0, esc);
            ws(c); if (c->pos >= c->n || c->src[c->pos] != ':') fail(c, 1, "expected ':' at byte %zu", c->pos); c->pos++;
            parse_value(c, depth + 1); count++;
            ws(c);
            if (c->pos < c->n && c->src[c->pos] == ',') { c->pos++; continue; }
            if (c->pos < c->n && c->src[c->pos] == '}') { c->pos++; break; }
            fail(c, 1, "expected ',' or '}' at byte %zu", c->pos);
        }
        c->tok[me].n = count; c->tok[me].len = c->ntok; return me;
    }
    if (ch == '[') {
        size_t open = c->pos; c->pos++; ws(c);
        if (c->pos < c->n && c->src[c->pos] == ']') { c->pos++; uint32_t me = tok_push(c, T_ARR, (uint32_t)open, 0, 0, 0); c->tok[me].len = c->ntok; return me; }
        if (c->pos < c->n && (c->src[c->pos] == '-' || isdig(c->src[c->pos]) || c->src[c->pos] == 'N' || c->src[c->pos] == 'I')) {
            size_t first = c->pos; uint32_t count;
            if (parse_numbers(c, &count)) { size_t close = c->pos; c->pos++; return tok_push(c, T_NUMS, (uint32_t)first, (uint32_t)(close - first), count, 0); }
        }
        uint32_t me = tok_push(c, T_ARR, (uint32_t)open, 0, 0, 0), count = 0;
        for (;;) {
            parse_value(c, depth + 1); count++;
            ws(c);
            if (c->pos < c->n && c->src[c->pos] == ',') { c->pos++; continue; }
            if (c->pos < c->n && c->src[c->pos] == ']') { c->pos++; break; }
            fail(c, 1, "expected ',' or ']' at byte %zu", c->pos);
        }
        c->tok[me].n = count; c->tok[me].len = c->ntok; return me;
    }
    if (ch == '"') { uint32_t off, len; int esc; scan_string(c, &off, &len, &esc); return tok_push(c, T_STR, off, len, 0, esc); }
    if (ch == 't' && c->n - c->pos >= 4 && !memcmp(c->src + c->pos, "true", 4)) { c->pos += 4; return tok_push(c, T_TRUE, 0, 0, 0, 0); }
    if (ch == 'f' && c->n - c->pos >= 5 && !memcmp(c->src + c->pos, "false", 5)) { c->pos += 5; return tok_push(c, T_FALSE, 0, 0, 0, 0); }
    if (ch == 'n' && c->n - c->pos >= 4 && !memcmp(c->src + c->pos, "null", 4)) { c->pos += 4; return tok_push(c, T_NULL, 0, 0, 0, 0); }
    size_t start = c->pos;
    if (scan_number(c)) return tok_push(c, T_NUM, (uint32_t)start, (uint32_t)(c->pos - start), 0, 0);
    fail(c, 1, "unexpected '%c' at byte %zu", ch, c->pos);
}

// ---------------------------------------------------------------- numbers ----
static const double P10[] = { 1e0, 1e1, 1e2, 1e3, 1e4, 1e5, 1e6, 1e7, 1e8, 1e9, 1e10, 1e11, 1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22 };
// The value of a validated number text of `len` bytes, as Python's json + float32 packing sees it: an integer literal
// is an int (so "-0" is +0) and anything else a float; both then round to double.
static double num_parse(const unsigned char *s, size_t len) {
    size_t i = 0; bool neg = false;
    if (s[i] == '-') { neg = true; i++; }
    if (s[i] == 'I') return neg ? -INFINITY : INFINITY;
    if (s[i] == 'N') return NAN;
    uint64_t mant = 0; int nd = 0, e10 = 0; bool big = false, isint = true;
    for (; i < len && isdig(s[i]); i++) { if (nd < 19) { if (mant || s[i] != '0') { mant = mant * 10 + (s[i] - '0'); nd++; } } else big = true; }
    if (i < len && s[i] == '.') {
        isint = false; i++;
        for (; i < len && isdig(s[i]); i++) { if (nd < 19) { if (mant || s[i] != '0') { mant = mant * 10 + (s[i] - '0'); nd++; } e10--; } else big = true; }
    }
    if (i < len && (s[i] == 'e' || s[i] == 'E')) {
        isint = false; i++; bool eneg = false; int e = 0;
        if (s[i] == '+' || s[i] == '-') { eneg = s[i] == '-'; i++; }
        for (; i < len && isdig(s[i]); i++) { if (e < 100000) e = e * 10 + (s[i] - '0'); }
        e10 += eneg ? -e : e;
    }
    if (!big) {
        if (isint) { double v = (double)mant; return (neg && mant) ? -v : v; }   // int("-0") is 0: +0.0, unlike float("-0.0")
        if (mant <= (1ULL << 53) && e10 >= -22 && e10 <= 22) { double v = e10 >= 0 ? (double)mant * P10[e10] : (double)mant / P10[-e10]; return neg ? -v : v; }
    }
    char tmp[64]; char *heap = NULL; const char *txt = tmp;
    if (len < sizeof tmp) { memcpy(tmp, s, len); tmp[len] = 0; } else { heap = malloc(len + 1); if (!heap) return 0; memcpy(heap, s, len); heap[len] = 0; txt = heap; }
    double v = strtod(txt, NULL); free(heap); return v;
}
static inline uint32_t f32bits(cx_t *c, double d) {
    float f = (float)d; if (isinf(f) && !isinf(d)) fail(c, 1, "float too large");
    uint32_t u; memcpy(&u, &f, 4); return u;
}
static int64_t jint(cx_t *c, double d) {   // SkeletonJson.GetInt: (int)(float)value
    float f = (float)d;
    if (!(fabsf(f) < 9.2e18f)) fail(c, 1, "integer out of range");
    return (int64_t)f;
}
// Walks the numbers of a list: a T_NUMS span, or the elements of a T_ARR (numbers, true, false).
typedef struct { const unsigned char *p, *e; uint32_t tok, left; bool span; } numit_t;
static void numit_init(cx_t *c, numit_t *it, uint32_t t) {
    tok_t *k = &c->tok[t]; it->left = k->n; it->span = k->t == T_NUMS;
    if (it->span) { it->p = c->src + k->off; it->e = it->p + k->len; } else { it->tok = t + 1; }
}
static double num_of(cx_t *c, uint32_t t) {
    tok_t *k = &c->tok[t];
    if (k->t == T_NUM) return num_parse(c->src + k->off, k->len);
    if (k->t == T_TRUE) return 1; if (k->t == T_FALSE) return 0;
    fail(c, 1, "expected a number");
}
static uint32_t skip(cx_t *c, uint32_t i) { tok_t *t = &c->tok[i]; return (t->t == T_ARR || t->t == T_OBJ) ? t->len : i + 1; }
static double numit_next(cx_t *c, numit_t *it) {
    if (!it->left) fail(c, 1, "list index out of range");
    it->left--;
    if (!it->span) { double v = num_of(c, it->tok); it->tok = skip(c, it->tok); return v; }
    const unsigned char *p = it->p, *e = it->e;
    while (p < e && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) p++;
    const unsigned char *s = p;
    while (p < e && *p != ',' && *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r') p++;
    double v = num_parse(s, (size_t)(p - s));
    while (p < e && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) p++;
    if (p < e && *p == ',') p++;
    it->p = p; return v;
}

// ---------------------------------------------------------------- strings ----
static void put_utf8(cx_t *c, buf_t *b, uint32_t cp) {
    unsigned char u[4]; int n;
    if (cp < 0x80) { u[0] = (unsigned char)cp; n = 1; }
    else if (cp < 0x800) { u[0] = (unsigned char)(0xC0 | (cp >> 6)); u[1] = (unsigned char)(0x80 | (cp & 0x3F)); n = 2; }
    else if (cp < 0x10000) { u[0] = (unsigned char)(0xE0 | (cp >> 12)); u[1] = (unsigned char)(0x80 | ((cp >> 6) & 0x3F)); u[2] = (unsigned char)(0x80 | (cp & 0x3F)); n = 3; }
    else { u[0] = (unsigned char)(0xF0 | (cp >> 18)); u[1] = (unsigned char)(0x80 | ((cp >> 12) & 0x3F)); u[2] = (unsigned char)(0x80 | ((cp >> 6) & 0x3F)); u[3] = (unsigned char)(0x80 | (cp & 0x3F)); n = 4; }
    buf_add(c, b, u, (size_t)n);
}
static unsigned hex4(const unsigned char *s) { return (unsigned)(hexv(s[0]) << 12 | hexv(s[1]) << 8 | hexv(s[2]) << 4 | hexv(s[3])); }
static sv_t str_of(cx_t *c, uint32_t t, buf_t *b) {   // the decoded text of a T_STR token; in `b` when it has escapes
    tok_t *k = &c->tok[t];
    if (k->t != T_STR) fail(c, 1, "expected a string");
    const unsigned char *s = c->src + k->off, *e = s + k->len;
    if (!k->esc) { sv_t v = { s, k->len }; return v; }
    b->n = 0;
    while (s < e) {
        if (*s != '\\') { buf_byte(c, b, *s++); continue; }
        unsigned char x = s[1]; s += 2;
        switch (x) {
        case '"': buf_byte(c, b, '"'); break; case '\\': buf_byte(c, b, '\\'); break; case '/': buf_byte(c, b, '/'); break;
        case 'b': buf_byte(c, b, '\b'); break; case 'f': buf_byte(c, b, '\f'); break; case 'n': buf_byte(c, b, '\n'); break;
        case 'r': buf_byte(c, b, '\r'); break; case 't': buf_byte(c, b, '\t'); break;
        default: {   // \uXXXX, with a surrogate pair joined like Python's json
            uint32_t cp = hex4(s); s += 4;
            if (cp >= 0xD800 && cp <= 0xDBFF && e - s >= 6 && s[0] == '\\' && s[1] == 'u') {
                uint32_t lo = hex4(s + 2);
                if (lo >= 0xDC00 && lo <= 0xDFFF) { cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00); s += 6; }
            }
            if (cp >= 0xD800 && cp <= 0xDFFF) fail(c, 1, "lone surrogate in a string");
            put_utf8(c, b, cp);
        } }
    }
    sv_t v = { b->p, b->n }; return v;
}
static bool key_is(cx_t *c, uint32_t t, const char *lit, size_t ll) {
    tok_t *k = &c->tok[t];
    if (!k->esc) return k->len == ll && !memcmp(c->src + k->off, lit, ll);
    sv_t v = str_of(c, t, &c->s3); return v.n == ll && !memcmp(v.p, lit, ll);
}
static bool sv_eq(sv_t a, sv_t b) { return a.n == b.n && !memcmp(a.p, b.p, a.n); }

// ---------------------------------------------------------------- object access (Python dict semantics) ----
static tok_t *T(cx_t *c, uint32_t t) { return &c->tok[t]; }
// The value token of `key` in object `o` (0 = an empty object), 0 when absent. Like a dict, the last of duplicate keys wins.
static uint32_t obj_get(cx_t *c, uint32_t o, const char *key) {
    if (!o) return 0;
    if (T(c, o)->t != T_OBJ) fail(c, 1, "expected an object");
    uint32_t end = T(c, o)->len, found = 0; size_t kl = strlen(key);
    for (uint32_t k = o + 1; k < end; k = skip(c, k + 1)) if (key_is(c, k, key, kl)) found = k + 1;
    return found;
}
static bool is_null(cx_t *c, uint32_t t) { return t && T(c, t)->t == T_NULL; }
static bool is_list(cx_t *c, uint32_t t) { return t && (T(c, t)->t == T_ARR || T(c, t)->t == T_NUMS); }
static uint32_t getobj(cx_t *c, uint32_t o, const char *key) {   // o.get(key, {}): 0 for an empty object
    uint32_t t = obj_get(c, o, key); if (!t) return 0;
    if (T(c, t)->t != T_OBJ) fail(c, 1, "'%s' is not an object", key);
    return t;
}
static uint32_t getlist(cx_t *c, uint32_t o, const char *key) {   // o.get(key, []): 0 for an empty list
    uint32_t t = obj_get(c, o, key); if (!t) return 0;
    if (!is_list(c, t)) fail(c, 1, "'%s' is not a list", key);
    return t;
}
static uint32_t list_len(cx_t *c, uint32_t t) { return t ? T(c, t)->n : 0; }
static uint32_t list_first(cx_t *c, uint32_t t) { return t && T(c, t)->t == T_ARR && T(c, t)->n ? t + 1 : 0; }   // element tokens of a T_ARR (a T_NUMS has none)
static uint32_t list_next(cx_t *c, uint32_t t, uint32_t e) { uint32_t nx = skip(c, e); return nx < T(c, t)->len ? nx : 0; }
static uint32_t obj_first(cx_t *c, uint32_t o) { return o && T(c, o)->n ? o + 1 : 0; }   // key tokens; the value is key + 1
static uint32_t obj_next(cx_t *c, uint32_t o, uint32_t k) { uint32_t nx = skip(c, k + 1); return nx < T(c, o)->len ? nx : 0; }
static uint32_t need_obj(cx_t *c, uint32_t t, const char *what) { if (!t || T(c, t)->t != T_OBJ) fail(c, 1, "%s is not an object", what); return t; }
static double getnum(cx_t *c, uint32_t o, const char *key, double def) { uint32_t t = obj_get(c, o, key); return t ? num_of(c, t) : def; }
static double need_num(cx_t *c, uint32_t o, const char *key) { uint32_t t = obj_get(c, o, key); if (!t) fail(c, 1, "'%s' missing", key); return num_of(c, t); }
static bool truthy(cx_t *c, uint32_t t) {
    if (!t) return false;
    tok_t *k = T(c, t);
    switch (k->t) {
    case T_NULL: case T_FALSE: return false;
    case T_TRUE: return true;
    case T_NUM: return num_parse(c->src + k->off, k->len) != 0;
    case T_STR: return k->len > 0;
    default: return k->n > 0;
    }
}
static bool getbool(cx_t *c, uint32_t o, const char *key, bool def) { uint32_t t = obj_get(c, o, key); return t ? truthy(c, t) : def; }
static sv_t need_str(cx_t *c, uint32_t o, const char *key, buf_t *b) { uint32_t t = obj_get(c, o, key); if (!t) fail(c, 1, "'%s' missing", key); return str_of(c, t, b); }
static uint32_t enum_index(cx_t *c, uint32_t o, const char *key, const char *const *names, int count, int def, const char *what) {
    uint32_t t = obj_get(c, o, key); if (!t) return (uint32_t)def;
    sv_t v = str_of(c, t, &c->s1);   // Python: value.lower()
    char low[64]; if (v.n >= sizeof low) fail(c, 2, "unknown %s", what);
    for (size_t i = 0; i < v.n; i++) low[i] = (v.p[i] >= 'A' && v.p[i] <= 'Z') ? (char)(v.p[i] + 32) : (char)v.p[i];
    low[v.n] = 0;
    for (int i = 0; i < count; i++) if (!strcmp(low, names[i])) return (uint32_t)i;
    fail(c, 2, "unknown %s: '%s'", what, low);
}
static int32_t find_in(cx_t *c, smap_t *m, uint32_t t, const char *what) {   // self.find(table, name, what)
    sv_t v = str_of(c, t, &c->s1); int32_t i = smap_get(m, v.p, v.n);
    if (i < 0) fail(c, 1, "%s not found: %.*s", what, (int)(v.n > 80 ? 80 : v.n), (const char *)v.p);
    return i;
}
static int32_t find_key(cx_t *c, smap_t *m, uint32_t o, const char *key, const char *what) { uint32_t t = obj_get(c, o, key); if (!t) fail(c, 1, "'%s' missing", key); return find_in(c, m, t, what); }
static uint32_t rgba(cx_t *c, sv_t v, int digits) {   // SkeletonJson.ToColor packed 0xRRGGBBAA (8 digits) or 0xRRGGBB (6)
    if (v.n < (size_t)digits) fail(c, 1, "color must have %d hex digits", digits);
    uint32_t x = 0; for (int i = 0; i < digits; i++) { int h = hexv(v.p[i]); if (h < 0) fail(c, 1, "bad hex color"); x = x << 4 | (uint32_t)h; }
    return x;
}
static uint32_t color_of(cx_t *c, uint32_t o, const char *key, const char *def, int digits) {
    uint32_t t = obj_get(c, o, key); sv_t v;
    if (t) v = str_of(c, t, &c->s1); else { v.p = (const unsigned char *)def; v.n = strlen(def); }
    return rgba(c, v, digits);
}

// ---------------------------------------------------------------- output (SkeletonInput in reverse) ----
static void put(cx_t *c, const void *p, size_t n) { buf_add(c, c->cur, p, n); }
static void put_byte(cx_t *c, unsigned v) { buf_byte(c, c->cur, v); }
static void put_bool(cx_t *c, bool v) { put_byte(c, v ? 1 : 0); }
static void put_int32(cx_t *c, uint32_t v) { unsigned char b[4] = { (unsigned char)(v >> 24), (unsigned char)(v >> 16), (unsigned char)(v >> 8), (unsigned char)v }; put(c, b, 4); }
static void put_int64(cx_t *c, int64_t v) { uint64_t u = (uint64_t)v; unsigned char b[8]; for (int i = 0; i < 8; i++) b[i] = (unsigned char)(u >> (56 - 8 * i)); put(c, b, 8); }
static void put_varint(cx_t *c, uint32_t v) { while (v > 0x7F) { put_byte(c, (v & 0x7F) | 0x80); v >>= 7; } put_byte(c, v); }
static void put_varint_of(cx_t *c, int64_t v, bool optimize_positive) {   // Output.varint on a Python int: the low 32 bits after the zigzag
    uint64_t u = (uint64_t)v;
    if (!optimize_positive) u = (u << 1) ^ (uint64_t)(v >> 31);
    put_varint(c, (uint32_t)u);
}
static void put_f32(cx_t *c, double d) { put_int32(c, f32bits(c, d)); }
static void put_floats(cx_t *c, numit_t *it, uint32_t count) { for (uint32_t i = 0; i < count; i++) put_f32(c, numit_next(c, it)); }
static void put_sv(cx_t *c, sv_t v) { put_varint(c, (uint32_t)v.n + 1); put(c, v.p, v.n); }
static void put_string(cx_t *c, uint32_t t) {   // o.string(x): a string token, or None (absent / null) -> 0
    if (!t || is_null(c, t)) { put_varint(c, 0); return; }
    put_sv(c, str_of(c, t, &c->s1));
}
static void put_ref_sv(cx_t *c, sv_t v) {
    int32_t i = smap_get(&c->strings, v.p, v.n);
    if (i < 0) { i = (int32_t)c->strings.n; smap_put(c, &c->strings, v.p, v.n, i, NULL); }
    put_varint(c, (uint32_t)i + 1);
}
static void put_ref(cx_t *c, uint32_t t) {   // o.ref(x): None -> 0, else its index in the string table + 1
    if (!t || is_null(c, t)) { put_varint(c, 0); return; }
    put_ref_sv(c, str_of(c, t, &c->s1));
}
static void put_shorts(cx_t *c, uint32_t t) {   // Output.shorts: a mesh index outside 0..65535 is Unsupported (struct.error in Python)
    uint32_t n = list_len(c, t); put_varint(c, n);
    numit_t it; if (t) numit_init(c, &it, t);
    for (uint32_t i = 0; i < n; i++) { int64_t v = jint(c, numit_next(c, &it)); if (v < 0 || v > 65535) fail(c, 2, "mesh index above 65535 (the binary stores triangles and edges as shorts)"); unsigned char b[2] = { (unsigned char)(v >> 8), (unsigned char)v }; put(c, b, 2); }
}

// ---------------------------------------------------------------- ReadSkeletonData ----
static const char *const TRANSFORM_MODES[] = { "normal", "onlytranslation", "norotationorreflection", "noscale", "noscaleorreflection" };
static const char *const BLEND_MODES[] = { "normal", "additive", "multiply", "screen" };
static const char *const POSITION_MODES[] = { "fixed", "percent" };
static const char *const SPACING_MODES[] = { "length", "fixed", "percent", "proportional" };
static const char *const ROTATE_MODES[] = { "tangent", "chain", "chainscale" };
static const char *const ATTACHMENT_TYPES[] = { "region", "boundingbox", "mesh", "linkedmesh", "path", "point", "clipping" };
static const char *const SEQUENCE_MODES[] = { "hold", "once", "loop", "pingpong", "oncereverse", "loopreverse", "pingpongreverse" };
enum { SLOT_ATTACHMENT, SLOT_RGBA, SLOT_RGB, SLOT_RGBA2, SLOT_RGB2, SLOT_ALPHA };
enum { ATTACHMENT_DEFORM, ATTACHMENT_SEQUENCE };
enum { PATH_POSITION, PATH_SPACING, PATH_MIX };
enum { CURVE_LINEAR, CURVE_STEPPED, CURVE_BEZIER };

static void build_name_map(cx_t *c, smap_t *m, uint32_t list, const char *what) {   // {x["name"]: i for i, x in enumerate(list)}
    int32_t i = 0;
    for (uint32_t e = list_first(c, list); e; e = list_next(c, list, e), i++) {
        need_obj(c, e, what); sv_t v = need_str(c, e, "name", &c->s1); smap_put(c, m, v.p, v.n, i, NULL);
    }
    if (list && T(c, list)->t == T_NUMS && T(c, list)->n) fail(c, 1, "%s is a list of numbers", what);
}

static void write_bones(cx_t *c) {
    uint32_t bones = getlist(c, ROOT, "bones"); put_varint(c, list_len(c, bones));
    uint32_t i = 0;
    for (uint32_t b = list_first(c, bones); b; b = list_next(c, bones, b), i++) {
        sv_t name = need_str(c, b, "name", &c->s2); put_sv(c, name);
        uint32_t parent = obj_get(c, b, "parent");
        if (i == 0) { if (parent) fail(c, 1, "first bone %.*s has a parent", (int)name.n, (const char *)name.p); }
        else {
            if (!parent) fail(c, 2, "second root bone %.*s (the binary gives every bone after the first a parent)", (int)name.n, (const char *)name.p);
            int32_t p = find_in(c, &c->bones, parent, "parent bone");
            if ((uint32_t)p >= i) fail(c, 1, "bone %.*s comes before its parent", (int)name.n, (const char *)name.p);
            put_varint(c, (uint32_t)p);
        }
        put_f32(c, getnum(c, b, "rotation", 0)); put_f32(c, getnum(c, b, "x", 0)); put_f32(c, getnum(c, b, "y", 0));
        put_f32(c, getnum(c, b, "scaleX", 1)); put_f32(c, getnum(c, b, "scaleY", 1));
        put_f32(c, getnum(c, b, "shearX", 0)); put_f32(c, getnum(c, b, "shearY", 0)); put_f32(c, getnum(c, b, "length", 0));
        put_varint(c, enum_index(c, b, "transform", TRANSFORM_MODES, 5, 0, "bone transform"));
        put_bool(c, getbool(c, b, "skin", false));
        if (c->nonessential) put_int32(c, color_of(c, b, "color", "989898ff", 8));
    }
}
static void write_slots(cx_t *c) {
    uint32_t slots = getlist(c, ROOT, "slots"); put_varint(c, list_len(c, slots));
    for (uint32_t s = list_first(c, slots); s; s = list_next(c, slots, s)) {
        put_sv(c, need_str(c, s, "name", &c->s2));
        put_varint(c, (uint32_t)find_key(c, &c->bones, s, "bone", "slot bone"));
        put_int32(c, color_of(c, s, "color", "ffffffff", 8));
        uint32_t dark = obj_get(c, s, "dark");
        put_int32(c, dark ? rgba(c, str_of(c, dark, &c->s1), 6) : 0xFFFFFFFFu);
        put_ref(c, obj_get(c, s, "attachment"));
        put_varint(c, enum_index(c, s, "blend", BLEND_MODES, 4, 0, "blend mode"));
    }
}
static void constraint_head(cx_t *c, uint32_t k) {
    put_sv(c, need_str(c, k, "name", &c->s2));
    put_varint_of(c, jint(c, getnum(c, k, "order", 0)), true);
    put_bool(c, getbool(c, k, "skin", false));
    uint32_t bones = getlist(c, k, "bones"); put_varint(c, list_len(c, bones));
    if (bones && T(c, bones)->t == T_NUMS && T(c, bones)->n) fail(c, 1, "constraint bone is not a name");
    for (uint32_t e = list_first(c, bones); e; e = list_next(c, bones, e)) put_varint(c, (uint32_t)find_in(c, &c->bones, e, "constraint bone"));
}
static void write_ik(cx_t *c) {
    uint32_t list = getlist(c, ROOT, "ik"); put_varint(c, list_len(c, list));
    for (uint32_t k = list_first(c, list); k; k = list_next(c, list, k)) {
        constraint_head(c, k);
        put_varint(c, (uint32_t)find_key(c, &c->bones, k, "target", "IK target bone"));
        put_f32(c, getnum(c, k, "mix", 1)); put_f32(c, getnum(c, k, "softness", 0));
        put_byte(c, getbool(c, k, "bendPositive", true) ? 1 : 0xFF);
        put_bool(c, getbool(c, k, "compress", false)); put_bool(c, getbool(c, k, "stretch", false)); put_bool(c, getbool(c, k, "uniform", false));
    }
}
static void write_transform(cx_t *c) {
    uint32_t list = getlist(c, ROOT, "transform"); put_varint(c, list_len(c, list));
    for (uint32_t k = list_first(c, list); k; k = list_next(c, list, k)) {
        constraint_head(c, k);
        put_varint(c, (uint32_t)find_key(c, &c->bones, k, "target", "transform constraint target bone"));
        put_bool(c, getbool(c, k, "local", false)); put_bool(c, getbool(c, k, "relative", false));
        put_f32(c, getnum(c, k, "rotation", 0)); put_f32(c, getnum(c, k, "x", 0)); put_f32(c, getnum(c, k, "y", 0));
        put_f32(c, getnum(c, k, "scaleX", 0)); put_f32(c, getnum(c, k, "scaleY", 0)); put_f32(c, getnum(c, k, "shearY", 0));
        double mixX = getnum(c, k, "mixX", 1), mixScaleX = getnum(c, k, "mixScaleX", 1);
        put_f32(c, getnum(c, k, "mixRotate", 1)); put_f32(c, mixX); put_f32(c, getnum(c, k, "mixY", mixX));
        put_f32(c, mixScaleX); put_f32(c, getnum(c, k, "mixScaleY", mixScaleX)); put_f32(c, getnum(c, k, "mixShearY", 1));
    }
}
static void write_path(cx_t *c) {
    uint32_t list = getlist(c, ROOT, "path"); put_varint(c, list_len(c, list));
    for (uint32_t k = list_first(c, list); k; k = list_next(c, list, k)) {
        constraint_head(c, k);
        put_varint(c, (uint32_t)find_key(c, &c->slots, k, "target", "path target slot"));
        put_varint(c, enum_index(c, k, "positionMode", POSITION_MODES, 2, 1, "position mode"));
        put_varint(c, enum_index(c, k, "spacingMode", SPACING_MODES, 4, 0, "spacing mode"));
        put_varint(c, enum_index(c, k, "rotateMode", ROTATE_MODES, 3, 0, "rotate mode"));
        put_f32(c, getnum(c, k, "rotation", 0)); put_f32(c, getnum(c, k, "position", 0)); put_f32(c, getnum(c, k, "spacing", 0));
        double mixX = getnum(c, k, "mixX", 1);
        put_f32(c, getnum(c, k, "mixRotate", 1)); put_f32(c, mixX); put_f32(c, getnum(c, k, "mixY", mixX));
    }
}

// ---------------------------------------------------------------- ReadSkin / ReadAttachment ----
static void write_sequence(cx_t *c, uint32_t seq) {
    bool has = seq && !is_null(c, seq); put_bool(c, has); if (!has) return;
    need_obj(c, seq, "sequence");
    put_varint_of(c, jint(c, need_num(c, seq, "count")), true);
    put_varint_of(c, jint(c, getnum(c, seq, "start", 1)), true);
    put_varint_of(c, jint(c, getnum(c, seq, "digits", 0)), true);
    put_varint_of(c, jint(c, getnum(c, seq, "setup", 0)), true);
}
static void write_vertices(cx_t *c, uint32_t a, int64_t vertex_count) {   // ReadVertices: unweighted when the JSON holds exactly 2 floats per vertex
    uint32_t v = obj_get(c, a, "vertices"); if (!v) fail(c, 1, "'vertices' missing");
    if (!is_list(c, v)) fail(c, 1, "'vertices' is not a list");
    uint32_t n = T(c, v)->n; numit_t it; numit_init(c, &it, v);
    if ((int64_t)n == vertex_count * 2) { put_bool(c, false); put_floats(c, &it, n); return; }
    put_bool(c, true);
    uint64_t i = 0, written = 0;
    while (i < n) {
        int64_t bc = jint(c, numit_next(c, &it)); i++;
        put_varint_of(c, bc, true);
        for (int64_t b = 0; b < bc; b++) {
            if (i >= n) fail(c, 1, "weighted vertices end early");
            put_varint_of(c, jint(c, numit_next(c, &it)), true);
            for (int q = 0; q < 3 && i + 1 + (uint64_t)q < n; q++) put_f32(c, numit_next(c, &it));
            i += 4;
        }
        written++;
    }
    if (i != n || (int64_t)written != vertex_count) fail(c, 1, "weighted vertices hold %llu vertices, expected %lld", (unsigned long long)written, (long long)vertex_count);
}
static void write_attachment(cx_t *c, uint32_t a, uint32_t key) {
    need_obj(c, a, "attachment");
    uint32_t kind = enum_index(c, a, "type", ATTACHMENT_TYPES, 7, 0, "attachment type");
    uint32_t parent = obj_get(c, a, "parent");
    if (kind == 2 || kind == 3) kind = (parent && !is_null(c, parent)) ? 3 : 2;   // SkeletonJson decides mesh vs linked mesh by "parent"
    sv_t keyv = str_of(c, key, &c->s1);
    // name = a.get("name", key); o.ref(None if name == key else name)
    uint32_t name_t = obj_get(c, a, "name"); bool name_none = name_t && is_null(c, name_t);
    sv_t name = keyv; if (name_t && !name_none) name = str_of(c, name_t, &c->s2);
    if (name_none || sv_eq(name, keyv)) put_varint(c, 0); else put_ref_sv(c, name);
    if (!name_none && name.p != c->s2.p) { c->s2.n = 0; buf_add(c, &c->s2, name.p, name.n); name.p = c->s2.p; name.n = c->s2.n; }   // keep the name in s2
    put_byte(c, kind);
    // path = a.get("path", name); path_ref = None if path == name else path
    uint32_t path_t = obj_get(c, a, "path"); bool path_ref_none; sv_t path = { NULL, 0 };
    if (!path_t) path_ref_none = true;
    else if (is_null(c, path_t)) path_ref_none = name_none;   // None == name only when the name is None too
    else { path = str_of(c, path_t, &c->s1); path_ref_none = !name_none && sv_eq(path, name); }
    if (kind == 0) {   // region
        if (path_ref_none) put_varint(c, 0); else put_ref_sv(c, path);
        put_f32(c, getnum(c, a, "rotation", 0)); put_f32(c, getnum(c, a, "x", 0)); put_f32(c, getnum(c, a, "y", 0));
        put_f32(c, getnum(c, a, "scaleX", 1)); put_f32(c, getnum(c, a, "scaleY", 1));
        put_f32(c, getnum(c, a, "width", 32)); put_f32(c, getnum(c, a, "height", 32));
        put_int32(c, color_of(c, a, "color", "ffffffff", 8));
        write_sequence(c, obj_get(c, a, "sequence"));
    } else if (kind == 1) {   // bounding box
        int64_t n = jint(c, getnum(c, a, "vertexCount", 0)); put_varint_of(c, n, true);
        write_vertices(c, a, n);
        if (c->nonessential) put_int32(c, color_of(c, a, "color", "60f000ff", 8));
    } else if (kind == 2) {   // mesh
        if (path_ref_none) put_varint(c, 0); else put_ref_sv(c, path);
        put_int32(c, color_of(c, a, "color", "ffffffff", 8));
        uint32_t uvs = obj_get(c, a, "uvs"); if (!uvs) fail(c, 1, "'uvs' missing"); if (!is_list(c, uvs)) fail(c, 1, "'uvs' is not a list");
        uint32_t nu = T(c, uvs)->n; if (nu & 1) fail(c, 1, "odd uvs length");
        uint32_t n = nu >> 1; put_varint(c, n);
        numit_t it; numit_init(c, &it, uvs); put_floats(c, &it, nu);
        uint32_t tri = obj_get(c, a, "triangles"); if (!tri) fail(c, 1, "'triangles' missing"); if (!is_list(c, tri)) fail(c, 1, "'triangles' is not a list");
        put_shorts(c, tri);
        write_vertices(c, a, n);
        put_varint_of(c, jint(c, getnum(c, a, "hull", 0)), true);
        write_sequence(c, obj_get(c, a, "sequence"));
        if (c->nonessential) {
            uint32_t edges = getlist(c, a, "edges"); put_shorts(c, edges);
            put_f32(c, getnum(c, a, "width", 0)); put_f32(c, getnum(c, a, "height", 0));
        }
    } else if (kind == 3) {   // linked mesh
        if (path_ref_none) put_varint(c, 0); else put_ref_sv(c, path);
        put_int32(c, color_of(c, a, "color", "ffffffff", 8));
        put_ref(c, obj_get(c, a, "skin"));
        put_ref(c, parent);
        put_bool(c, getbool(c, a, "timelines", true));
        write_sequence(c, obj_get(c, a, "sequence"));
        if (c->nonessential) { put_f32(c, getnum(c, a, "width", 0)); put_f32(c, getnum(c, a, "height", 0)); }
    } else if (kind == 4) {   // path
        put_bool(c, getbool(c, a, "closed", false)); put_bool(c, getbool(c, a, "constantSpeed", true));
        int64_t n = jint(c, getnum(c, a, "vertexCount", 0)); put_varint_of(c, n, true);
        write_vertices(c, a, n);
        uint32_t lengths = obj_get(c, a, "lengths"); if (!lengths) fail(c, 1, "'lengths' missing"); if (!is_list(c, lengths)) fail(c, 1, "'lengths' is not a list");
        if ((int64_t)T(c, lengths)->n != n / 3) fail(c, 1, "path has %u lengths for %lld vertices", T(c, lengths)->n, (long long)n);
        numit_t it; numit_init(c, &it, lengths); put_floats(c, &it, T(c, lengths)->n);
        if (c->nonessential) put_int32(c, color_of(c, a, "color", "ff7f00ff", 8));
    } else if (kind == 5) {   // point
        put_f32(c, getnum(c, a, "rotation", 0)); put_f32(c, getnum(c, a, "x", 0)); put_f32(c, getnum(c, a, "y", 0));
        if (c->nonessential) put_int32(c, color_of(c, a, "color", "f1f100ff", 8));
    } else {   // clipping
        uint32_t end = obj_get(c, a, "end");
        if (!end || is_null(c, end)) fail(c, 2, "clipping attachment without an end slot (the binary always names one)");
        put_varint(c, (uint32_t)find_in(c, &c->slots, end, "clipping end slot"));
        int64_t n = jint(c, getnum(c, a, "vertexCount", 0)); put_varint_of(c, n, true);
        write_vertices(c, a, n);
        if (c->nonessential) put_int32(c, color_of(c, a, "color", "ce3a3aff", 8));
    }
}
static void write_skin_attachments(cx_t *c, uint32_t skin) {
    uint32_t slots = getobj(c, skin, "attachments"); put_varint(c, slots ? T(c, slots)->n : 0);
    for (uint32_t sk = obj_first(c, slots); sk; sk = obj_next(c, slots, sk)) {
        put_varint(c, (uint32_t)find_in(c, &c->slots, sk, "skin slot"));
        uint32_t atts = need_obj(c, sk + 1, "skin slot attachments"); put_varint(c, T(c, atts)->n);
        for (uint32_t ak = obj_first(c, atts); ak; ak = obj_next(c, atts, ak)) { put_ref(c, ak); write_attachment(c, ak + 1, ak); }
    }
}
static void write_skins(cx_t *c) {
    bool has_default = c->nskins > 0 && key_is(c, obj_get(c, c->skin_order[0], "name"), "default", 7);   // a string: build_maps checked
    if (has_default) {
        uint32_t skin = c->skin_order[0];
        static const char *const K[] = { "bones", "ik", "transform", "path" };
        for (int i = 0; i < 4; i++) if (truthy(c, obj_get(c, skin, K[i]))) fail(c, 2, "default skin with %s (the binary default skin has none)", K[i]);
        write_skin_attachments(c, skin);
    } else put_varint(c, 0);
    uint32_t first = has_default ? 1 : 0;
    put_varint(c, c->nskins - first);
    for (uint32_t i = first; i < c->nskins; i++) {
        uint32_t skin = c->skin_order[i];
        put_ref(c, obj_get(c, skin, "name"));
        smap_t *maps[4] = { &c->bones, &c->ik, &c->transform, &c->pathc };
        static const char *const K[] = { "bones", "ik", "transform", "path" };
        static const char *const W[] = { "skin bone", "skin IK constraint", "skin transform constraint", "skin path constraint" };
        for (int j = 0; j < 4; j++) {
            uint32_t names = getlist(c, skin, K[j]); put_varint(c, list_len(c, names));
            if (names && T(c, names)->t == T_NUMS && T(c, names)->n) fail(c, 1, "%s is not a name", W[j]);
            for (uint32_t e = list_first(c, names); e; e = list_next(c, names, e)) put_varint(c, (uint32_t)find_in(c, maps[j], e, W[j]));
        }
        write_skin_attachments(c, skin);
    }
}

// ---------------------------------------------------------------- ReadEvents ----
static void write_events(cx_t *c) {
    uint32_t events = getobj(c, ROOT, "events"); put_varint(c, events ? T(c, events)->n : 0);
    for (uint32_t k = obj_first(c, events); k; k = obj_next(c, events, k)) {
        uint32_t e = need_obj(c, k + 1, "event");
        put_ref(c, k);
        put_varint_of(c, jint(c, getnum(c, e, "int", 0)), false);
        put_f32(c, getnum(c, e, "float", 0));
        uint32_t s = obj_get(c, e, "string"); if (!s) put_varint(c, 1); else put_string(c, s);   // e.get("string", "")
        uint32_t audio = obj_get(c, e, "audio"); put_string(c, audio);
        if (audio && !is_null(c, audio)) { put_f32(c, getnum(c, e, "volume", 1)); put_f32(c, getnum(c, e, "balance", 0)); }
    }
}

// ---------------------------------------------------------------- ReadAnimation ----
static uint32_t need_frames(cx_t *c, uint32_t frames) {   // a non-empty list of key-frame objects (callers filtered the empty ones)
    if (!frames || T(c, frames)->t != T_ARR || !T(c, frames)->n) fail(c, 1, "key frames are not a list of objects");
    return frames;
}
static uint32_t frame_obj(cx_t *c, uint32_t e) { return need_obj(c, e, "key frame"); }
// Writes the curve between `key` and the next frame; returns the bezier count it adds.
static uint32_t curve(cx_t *c, uint32_t key, uint32_t n_values) {
    uint32_t cv = obj_get(c, key, "curve");
    if (is_list(c, cv)) {
        if (T(c, cv)->n < n_values * 4) fail(c, 1, "curve has %u values, needs %u", T(c, cv)->n, n_values * 4);
        put_byte(c, CURVE_BEZIER);
        numit_t it; numit_init(c, &it, cv); put_floats(c, &it, n_values * 4);
        return n_values;
    }
    put_byte(c, cv && T(c, cv)->t == T_STR && key_is(c, cv, "stepped", 7) ? CURVE_STEPPED : CURVE_LINEAR);
    return 0;
}
enum { V_BONE1, V_BONE2, V_IK, V_TRANSFORM, V_PATH1, V_PATHMIX };
static void frame_values(cx_t *c, uint32_t f, int vkind, double def) {
    switch (vkind) {
    case V_BONE1: put_f32(c, getnum(c, f, "value", def)); break;
    case V_BONE2: put_f32(c, getnum(c, f, "x", def)); put_f32(c, getnum(c, f, "y", def)); break;
    case V_IK:
        put_f32(c, getnum(c, f, "mix", 1)); put_f32(c, getnum(c, f, "softness", 0));
        break;
    case V_TRANSFORM: {
        double mixX = getnum(c, f, "mixX", 1), mixScaleX = getnum(c, f, "mixScaleX", 1);
        put_f32(c, getnum(c, f, "mixRotate", 1)); put_f32(c, mixX); put_f32(c, getnum(c, f, "mixY", mixX));
        put_f32(c, mixScaleX); put_f32(c, getnum(c, f, "mixScaleY", mixScaleX)); put_f32(c, getnum(c, f, "mixShearY", 1));
        break; }
    case V_PATH1: put_f32(c, getnum(c, f, "value", 0)); break;
    default: {
        double mixX = getnum(c, f, "mixX", 1);
        put_f32(c, getnum(c, f, "mixRotate", 1)); put_f32(c, mixX); put_f32(c, getnum(c, f, "mixY", mixX));
    } }
}
static void ik_extra(cx_t *c, uint32_t f) {
    put_byte(c, getbool(c, f, "bendPositive", true) ? 1 : 0xFF);
    put_bool(c, getbool(c, f, "compress", false)); put_bool(c, getbool(c, f, "stretch", false));
}
// Generic CurveTimeline body into c->tbuf: frame 0's values, then per later frame its values and the previous frame's
// curve (plus the IK booleans after each frame). Returns the bezier count.
static uint32_t curve_timeline(cx_t *c, uint32_t frames, int vkind, double def, uint32_t n_values, bool ik) {
    buf_t *main = c->cur; c->tbuf.n = 0; c->cur = &c->tbuf;
    uint32_t bezier = 0, prev = frame_obj(c, list_first(c, frames));
    put_f32(c, getnum(c, prev, "time", 0)); frame_values(c, prev, vkind, def); if (ik) ik_extra(c, prev);
    for (uint32_t key = list_next(c, frames, prev); key; prev = key, key = list_next(c, frames, key)) {
        frame_obj(c, key);
        put_f32(c, getnum(c, key, "time", 0)); frame_values(c, key, vkind, def);
        bezier += curve(c, prev, n_values);
        if (ik) ik_extra(c, key);
    }
    c->cur = main; return bezier;
}
static void emit_timeline(cx_t *c, uint32_t bezier) { put_varint(c, bezier); put(c, c->tbuf.p, c->tbuf.n); }

static void color_frame(cx_t *c, uint32_t f, int kind) {   // one byte a channel
    if (kind == SLOT_ALPHA) {
        // nearest of 256 steps (Python's round: half to even), clamped
        double v = nearbyint(getnum(c, f, "value", 0) * 255.0);
        int b = v < 0 ? 0 : v > 255 ? 255 : (int)v;
        put_byte(c, (unsigned)b); return;
    }
    const char *k1 = kind == SLOT_RGBA || kind == SLOT_RGB ? "color" : "light"; int d1 = kind == SLOT_RGBA || kind == SLOT_RGBA2 ? 8 : 6;
    sv_t v = need_str(c, f, k1, &c->s1); if (v.n < (size_t)d1) fail(c, 1, "color must have %d hex digits", d1);
    for (int i = 0; i < d1; i += 2) { int a = hexv(v.p[i]), b = hexv(v.p[i + 1]); if (a < 0 || b < 0) fail(c, 1, "bad hex color"); put_byte(c, (unsigned)(a << 4 | b)); }
    if (kind == SLOT_RGBA2 || kind == SLOT_RGB2) {
        v = need_str(c, f, "dark", &c->s1); if (v.n < 6) fail(c, 1, "color must have 6 hex digits");
        for (int i = 0; i < 6; i += 2) { int a = hexv(v.p[i]), b = hexv(v.p[i + 1]); if (a < 0 || b < 0) fail(c, 1, "bad hex color"); put_byte(c, (unsigned)(a << 4 | b)); }
    }
}
static uint32_t color_timeline(cx_t *c, uint32_t frames, int kind, uint32_t n_values) {
    buf_t *main = c->cur; c->tbuf.n = 0; c->cur = &c->tbuf;
    uint32_t bezier = 0, prev = frame_obj(c, list_first(c, frames));
    put_f32(c, getnum(c, prev, "time", 0)); color_frame(c, prev, kind);
    for (uint32_t key = list_next(c, frames, prev); key; prev = key, key = list_next(c, frames, key)) {
        frame_obj(c, key);
        put_f32(c, getnum(c, key, "time", 0)); color_frame(c, key, kind);
        bezier += curve(c, prev, n_values);
    }
    c->cur = main; return bezier;
}
static uint32_t count_truthy(cx_t *c, uint32_t o) { uint32_t n = 0; for (uint32_t k = obj_first(c, o); k; k = obj_next(c, o, k)) if (truthy(c, k + 1)) n++; return n; }

static uint32_t anim_slots(cx_t *c, uint32_t slots) {
    uint32_t entries = 0;   // slots with at least one truthy timeline
    for (uint32_t sk = obj_first(c, slots); sk; sk = obj_next(c, slots, sk)) { need_obj(c, sk + 1, "slot timelines"); if (count_truthy(c, sk + 1)) entries++; }
    put_varint(c, entries);
    uint32_t count = 0;
    for (uint32_t sk = obj_first(c, slots); sk; sk = obj_next(c, slots, sk)) {
        uint32_t tl = sk + 1, ntl = count_truthy(c, tl); if (!ntl) continue;
        put_varint(c, (uint32_t)find_in(c, &c->slots, sk, "slot"));
        put_varint(c, ntl);
        for (uint32_t kk = obj_first(c, tl); kk; kk = obj_next(c, tl, kk)) {
            uint32_t frames = kk + 1; if (!truthy(c, frames)) continue;
            count++;
            if (key_is(c, kk, "attachment", 10)) {
                need_frames(c, frames);
                put_byte(c, SLOT_ATTACHMENT); put_varint(c, T(c, frames)->n);
                for (uint32_t f = list_first(c, frames); f; f = list_next(c, frames, f)) { frame_obj(c, f); put_f32(c, getnum(c, f, "time", 0)); put_ref(c, obj_get(c, f, "name")); }
                continue;
            }
            int t; uint32_t n;
            if (key_is(c, kk, "rgba", 4)) { t = SLOT_RGBA; n = 4; }
            else if (key_is(c, kk, "rgb", 3)) { t = SLOT_RGB; n = 3; }
            else if (key_is(c, kk, "rgba2", 5)) { t = SLOT_RGBA2; n = 7; }
            else if (key_is(c, kk, "rgb2", 4)) { t = SLOT_RGB2; n = 6; }
            else if (key_is(c, kk, "alpha", 5)) { t = SLOT_ALPHA; n = 1; }
            else { sv_t v = str_of(c, kk, &c->s1); fail(c, 1, "invalid timeline type for a slot: %.*s", (int)(v.n > 40 ? 40 : v.n), (const char *)v.p); }
            need_frames(c, frames);
            put_byte(c, (unsigned)t); put_varint(c, T(c, frames)->n);
            emit_timeline(c, color_timeline(c, frames, t, n));
        }
    }
    return count;
}
static uint32_t anim_bones(cx_t *c, uint32_t bones) {
    static const char *const NAMES[] = { "rotate", "translate", "translatex", "translatey", "scale", "scalex", "scaley", "shear", "shearx", "sheary" };
    uint32_t entries = 0;
    for (uint32_t bk = obj_first(c, bones); bk; bk = obj_next(c, bones, bk)) { need_obj(c, bk + 1, "bone timelines"); if (count_truthy(c, bk + 1)) entries++; }
    put_varint(c, entries);
    uint32_t count = 0;
    for (uint32_t bk = obj_first(c, bones); bk; bk = obj_next(c, bones, bk)) {
        uint32_t tl = bk + 1, ntl = count_truthy(c, tl); if (!ntl) continue;
        put_varint(c, (uint32_t)find_in(c, &c->bones, bk, "bone"));
        put_varint(c, ntl);
        for (uint32_t kk = obj_first(c, tl); kk; kk = obj_next(c, tl, kk)) {
            uint32_t frames = kk + 1; if (!truthy(c, frames)) continue;
            int t = -1; for (int i = 0; i < 10; i++) if (key_is(c, kk, NAMES[i], strlen(NAMES[i]))) { t = i; break; }
            if (t < 0) { sv_t v = str_of(c, kk, &c->s1); fail(c, 1, "invalid timeline type for a bone: %.*s", (int)(v.n > 40 ? 40 : v.n), (const char *)v.p); }
            need_frames(c, frames);
            double def = (t >= 4 && t <= 6) ? 1 : 0;   // scale*
            uint32_t bezier = (t == 1 || t == 4 || t == 7) ? curve_timeline(c, frames, V_BONE2, def, 2, false) : curve_timeline(c, frames, V_BONE1, def, 1, false);
            put_byte(c, (unsigned)t); put_varint(c, T(c, frames)->n);
            emit_timeline(c, bezier);
            count++;
        }
    }
    return count;
}
static uint32_t anim_constraints(cx_t *c, uint32_t o, smap_t *m, const char *what, int vkind, uint32_t n_values, bool ik) {   // anim_ik / anim_transform
    uint32_t entries = count_truthy(c, o); put_varint(c, entries);
    for (uint32_t k = obj_first(c, o); k; k = obj_next(c, o, k)) {
        uint32_t frames = k + 1; if (!truthy(c, frames)) continue;
        put_varint(c, (uint32_t)find_in(c, m, k, what));
        need_frames(c, frames); put_varint(c, T(c, frames)->n);
        emit_timeline(c, curve_timeline(c, frames, vkind, 0, n_values, ik));
    }
    return entries;
}
static uint32_t anim_path(cx_t *c, uint32_t path) {
    put_varint(c, path ? T(c, path)->n : 0);
    uint32_t count = 0;
    for (uint32_t k = obj_first(c, path); k; k = obj_next(c, path, k)) {
        put_varint(c, (uint32_t)find_in(c, &c->pathc, k, "path constraint"));
        uint32_t tl = need_obj(c, k + 1, "path timelines"), kept = 0;
        for (uint32_t kk = obj_first(c, tl); kk; kk = obj_next(c, tl, kk))   // SkeletonJson skips empty and unknown path timelines
            if (truthy(c, kk + 1) && (key_is(c, kk, "position", 8) || key_is(c, kk, "spacing", 7) || key_is(c, kk, "mix", 3))) kept++;
        put_varint(c, kept);
        for (uint32_t kk = obj_first(c, tl); kk; kk = obj_next(c, tl, kk)) {
            uint32_t frames = kk + 1; if (!truthy(c, frames)) continue;
            int t; if (key_is(c, kk, "position", 8)) t = PATH_POSITION; else if (key_is(c, kk, "spacing", 7)) t = PATH_SPACING; else if (key_is(c, kk, "mix", 3)) t = PATH_MIX; else continue;
            need_frames(c, frames);
            uint32_t bezier = t == PATH_MIX ? curve_timeline(c, frames, V_PATHMIX, 0, 3, false) : curve_timeline(c, frames, V_PATH1, 0, 1, false);
            put_byte(c, (unsigned)t); put_varint(c, T(c, frames)->n);
            emit_timeline(c, bezier);
            count++;
        }
    }
    return count;
}
static uint32_t deform_timeline(cx_t *c, uint32_t frames) {
    buf_t *main = c->cur; c->tbuf.n = 0; c->cur = &c->tbuf;
    uint32_t bezier = 0, key = frame_obj(c, list_first(c, frames));
    put_f32(c, getnum(c, key, "time", 0));
    for (; key; ) {
        uint32_t vertices = obj_get(c, key, "vertices");
        if (!vertices || !truthy(c, vertices)) put_varint(c, 0);
        else {
            if (!is_list(c, vertices)) fail(c, 1, "deform vertices are not a list");
            put_varint(c, T(c, vertices)->n);
            put_varint_of(c, jint(c, getnum(c, key, "offset", 0)), true);
            numit_t it; numit_init(c, &it, vertices); put_floats(c, &it, T(c, vertices)->n);
        }
        uint32_t next = list_next(c, frames, key); if (!next) break;
        frame_obj(c, next);
        put_f32(c, getnum(c, next, "time", 0));
        bezier += curve(c, key, 1);
        key = next;
    }
    c->cur = main; return bezier;
}
static uint32_t anim_attachments(cx_t *c, uint32_t attachments) {
    put_varint(c, attachments ? T(c, attachments)->n : 0);
    uint32_t count = 0;
    for (uint32_t sk = obj_first(c, attachments); sk; sk = obj_next(c, attachments, sk)) {
        put_varint(c, (uint32_t)find_in(c, &c->skins, sk, "skin"));
        uint32_t slots = need_obj(c, sk + 1, "attachment timelines"); put_varint(c, T(c, slots)->n);
        for (uint32_t sl = obj_first(c, slots); sl; sl = obj_next(c, slots, sl)) {
            put_varint(c, (uint32_t)find_in(c, &c->slots, sl, "slot"));
            uint32_t per = need_obj(c, sl + 1, "attachment timelines"), entries = 0;
            for (uint32_t ak = obj_first(c, per); ak; ak = obj_next(c, per, ak)) {
                uint32_t tls = need_obj(c, ak + 1, "attachment timelines");
                for (uint32_t kk = obj_first(c, tls); kk; kk = obj_next(c, tls, kk)) if (truthy(c, kk + 1) && (key_is(c, kk, "deform", 6) || key_is(c, kk, "sequence", 8))) entries++;
            }
            put_varint(c, entries);
            for (uint32_t ak = obj_first(c, per); ak; ak = obj_next(c, per, ak)) {
                uint32_t tls = ak + 1;
                for (uint32_t kk = obj_first(c, tls); kk; kk = obj_next(c, tls, kk)) {
                    uint32_t frames = kk + 1; if (!truthy(c, frames)) continue;
                    bool deform = key_is(c, kk, "deform", 6); if (!deform && !key_is(c, kk, "sequence", 8)) continue;
                    put_ref(c, ak);
                    count++;
                    need_frames(c, frames);
                    if (deform) { put_byte(c, ATTACHMENT_DEFORM); put_varint(c, T(c, frames)->n); emit_timeline(c, deform_timeline(c, frames)); }
                    else {
                        put_byte(c, ATTACHMENT_SEQUENCE); put_varint(c, T(c, frames)->n);
                        double last_delay = 0;
                        for (uint32_t f = list_first(c, frames); f; f = list_next(c, frames, f)) {
                            frame_obj(c, f);
                            double delay = getnum(c, f, "delay", last_delay);
                            uint32_t mode = enum_index(c, f, "mode", SEQUENCE_MODES, 7, 0, "sequence mode");
                            put_f32(c, getnum(c, f, "time", 0));
                            put_int32(c, (uint32_t)(((uint64_t)jint(c, getnum(c, f, "index", 0)) << 4) | mode));
                            put_f32(c, delay);
                            last_delay = delay;
                        }
                    }
                }
            }
        }
    }
    return count;
}
static uint32_t anim_draw_order(cx_t *c, uint32_t frames) {
    if (!truthy(c, frames)) { put_varint(c, 0); return 0; }
    need_frames(c, frames); put_varint(c, T(c, frames)->n);
    for (uint32_t f = list_first(c, frames); f; f = list_next(c, frames, f)) {
        frame_obj(c, f);
        put_f32(c, getnum(c, f, "time", 0));
        uint32_t offsets = getlist(c, f, "offsets"); put_varint(c, list_len(c, offsets));
        if (offsets && T(c, offsets)->t == T_NUMS && T(c, offsets)->n) fail(c, 1, "draw order offsets are not objects");
        for (uint32_t o = list_first(c, offsets); o; o = list_next(c, offsets, o)) {
            need_obj(c, o, "draw order offset");
            put_varint(c, (uint32_t)find_key(c, &c->slots, o, "slot", "draw order slot"));
            put_varint_of(c, jint(c, need_num(c, o, "offset")), true);
        }
    }
    return 1;
}
static uint32_t anim_events(cx_t *c, uint32_t frames) {
    if (!truthy(c, frames)) { put_varint(c, 0); return 0; }
    need_frames(c, frames); put_varint(c, T(c, frames)->n);
    uint32_t events = obj_get(c, ROOT, "events"); if (!events) fail(c, 1, "'events' missing"); need_obj(c, events, "events");
    for (uint32_t f = list_first(c, frames); f; f = list_next(c, frames, f)) {
        frame_obj(c, f);
        uint32_t name = obj_get(c, f, "name"); if (!name) fail(c, 1, "'name' missing");
        sv_t nv = str_of(c, name, &c->s1); int32_t idx = smap_get(&c->events, nv.p, nv.n);
        if (idx < 0) fail(c, 1, "event not found: %.*s", (int)(nv.n > 80 ? 80 : nv.n), (const char *)nv.p);
        // data = events.get(name): the event object, by its (decoded) name
        uint32_t data = 0;
        for (uint32_t k = obj_first(c, events); k; k = obj_next(c, events, k)) { sv_t kv = str_of(c, k, &c->s2); if (sv_eq(kv, nv)) data = k + 1; }
        need_obj(c, data, "event");
        put_f32(c, getnum(c, f, "time", 0));
        put_varint(c, (uint32_t)idx);
        { uint32_t t = obj_get(c, f, "int"); put_varint_of(c, jint(c, t ? num_of(c, t) : getnum(c, data, "int", 0)), false); }
        { uint32_t t = obj_get(c, f, "float"); put_f32(c, t ? num_of(c, t) : getnum(c, data, "float", 0)); }
        uint32_t s = obj_get(c, f, "string"); put_bool(c, s != 0);
        if (s) put_string(c, s);
        uint32_t audio = obj_get(c, data, "audio");
        if (audio && !is_null(c, audio)) {
            uint32_t t = obj_get(c, f, "volume"); put_f32(c, t ? num_of(c, t) : getnum(c, data, "volume", 1));
            t = obj_get(c, f, "balance"); put_f32(c, t ? num_of(c, t) : getnum(c, data, "balance", 0));
        }
    }
    return 1;
}
static void write_animation(cx_t *c, uint32_t anim) {
    need_obj(c, anim, "animation");
    buf_t *main = c->cur; c->abuf.n = 0; c->cur = &c->abuf;   // sections first: the reader wants the timeline count up front
    uint32_t count = 0;
    count += anim_slots(c, getobj(c, anim, "slots"));
    count += anim_bones(c, getobj(c, anim, "bones"));
    count += anim_constraints(c, getobj(c, anim, "ik"), &c->ik, "IK constraint", V_IK, 2, true);
    count += anim_constraints(c, getobj(c, anim, "transform"), &c->transform, "transform constraint", V_TRANSFORM, 6, false);
    count += anim_path(c, getobj(c, anim, "path"));
    count += anim_attachments(c, getobj(c, anim, "attachments"));
    count += anim_draw_order(c, obj_get(c, anim, "drawOrder"));
    count += anim_events(c, obj_get(c, anim, "events"));
    c->cur = main;
    put_varint(c, count); put(c, c->abuf.p, c->abuf.n);
}

// ---------------------------------------------------------------- the hash, the head, the whole file ----
// The binary stores the hash as a long (0 = none) that the reader turns back into a decimal string. The editor's JSON
// hash is the base64 of 8 bytes (11 characters): those bytes. Some authors replace it with a number ("1", "123"):
// that number, which reads back as the same string. Anything else: 0.
static int64_t skeleton_hash(cx_t *c, uint32_t t) {
    if (!t) return 0;
    tok_t *k = T(c, t);
    if (k->t == T_NULL || k->t == T_FALSE) return 0;
    if (k->t == T_NUM) { if (num_parse(c->src + k->off, k->len) == 0) return 0; fail(c, 1, "hash is a number"); }
    if (k->t == T_ARR || k->t == T_NUMS || k->t == T_OBJ) { if (!k->n) return 0; fail(c, 1, "hash is not a string"); }
    if (k->t != T_STR) fail(c, 1, "hash is not a string");
    sv_t v = str_of(c, t, &c->s1); if (!v.n) return 0;
    if (v.n != 11) {   // h.lstrip("-").isdigit() and int(h) in range and str(int(h)) == h
        size_t i = 0; while (i < v.n && v.p[i] == '-') i++;
        bool digits = i < v.n; for (size_t j = i; j < v.n; j++) if (!isdig(v.p[j])) digits = false;
        if (digits) {
            if (i > 1) fail(c, 1, "bad hash");   // int("--1") raises in Python
            bool canonical = (v.n - i == 1 && v.p[i] == '0' && i == 0) || v.p[i] != '0';
            uint64_t m = 0; bool over = false;
            for (size_t j = i; j < v.n; j++) { if (m > (UINT64_MAX - 9) / 10) over = true; else m = m * 10 + (v.p[j] - '0'); }
            if (!over && canonical) {
                if (i == 0 && m <= (uint64_t)INT64_MAX) return (int64_t)m;
                if (i == 1 && m <= (uint64_t)INT64_MAX + 1) return (int64_t)(0 - m);
            }
        }
    }
    // base64 with the padding Python adds; validate=True: only the alphabet, then at most two '='
    size_t pad = (4 - v.n % 4) % 4, total = v.n + pad, data = 0; unsigned char raw[16]; size_t nraw = 0; uint32_t acc = 0; int bits = 0;
    for (size_t i = 0; i < total; i++) {
        unsigned ch = i < v.n ? v.p[i] : '=';
        if (ch == '=') { for (size_t j = i; j < total; j++) if ((j < v.n ? v.p[j] : '=') != '=') return 0; if (total - i > 2) return 0; break; }
        int d = (ch >= 'A' && ch <= 'Z') ? (int)(ch - 'A') : (ch >= 'a' && ch <= 'z') ? (int)(ch - 'a' + 26) : isdig(ch) ? (int)(ch - '0' + 52) : ch == '+' ? 62 : ch == '/' ? 63 : -1;
        if (d < 0) return 0;
        data++; acc = acc << 6 | (uint32_t)d; bits += 6;
        if (bits >= 8) { bits -= 8; if (nraw < sizeof raw) raw[nraw] = (unsigned char)(acc >> bits); nraw++; acc &= (1u << bits) - 1; }
    }
    if (data % 4 == 1) return 0;   // "cannot be 1 more than a multiple of 4"
    if (nraw != 8) return 0;
    uint64_t u = 0; for (int i = 0; i < 8; i++) u = u << 8 | raw[i];
    return (int64_t)u;
}
static void build_maps(cx_t *c) {
    build_name_map(c, &c->bones, getlist(c, ROOT, "bones"), "bone");
    build_name_map(c, &c->slots, getlist(c, ROOT, "slots"), "slot");
    build_name_map(c, &c->ik, getlist(c, ROOT, "ik"), "IK constraint");
    build_name_map(c, &c->transform, getlist(c, ROOT, "transform"), "transform constraint");
    build_name_map(c, &c->pathc, getlist(c, ROOT, "path"), "path constraint");
    uint32_t events = getobj(c, ROOT, "events"); int32_t i = 0;
    for (uint32_t k = obj_first(c, events); k; k = obj_next(c, events, k), i++) { sv_t v = str_of(c, k, &c->s1); smap_put(c, &c->events, v.p, v.n, i, NULL); }
    uint32_t skins = obj_get(c, ROOT, "skins");
    if (skins && T(c, skins)->t == T_OBJ) fail(c, 2, "skins as an object (pre-3.8 JSON)");
    if (skins && !is_list(c, skins)) fail(c, 1, "'skins' is not a list");
    if (skins && T(c, skins)->t == T_NUMS && T(c, skins)->n) fail(c, 1, "skins are not objects");
    uint32_t n = list_len(c, skins);
    c->skin_order = calloc(n ? n : 1, sizeof *c->skin_order); if (!c->skin_order) fail(c, 1, "out of memory");
    // the binary stores the default skin first and the rest in order
    for (int pass = 0; pass < 2; pass++)
        for (uint32_t s = list_first(c, skins); s; s = list_next(c, skins, s)) {
            need_obj(c, s, "skin"); uint32_t nm = obj_get(c, s, "name"); if (!nm) fail(c, 1, "'name' missing");
            bool def = T(c, nm)->t == T_STR && key_is(c, nm, "default", 7);
            if (def == (pass == 0)) c->skin_order[c->nskins++] = s;
        }
    for (uint32_t j = 0; j < c->nskins; j++) { sv_t v = str_of(c, obj_get(c, c->skin_order[j], "name"), &c->s1); smap_put(c, &c->skins, v.p, v.n, (int32_t)j, NULL); }
}
static void write_all(cx_t *c, buf_t *head) {
    if (T(c, ROOT)->t != T_OBJ) fail(c, 1, "not a Spine skeleton (top level is not an object)");
    build_maps(c);
    uint32_t skeleton = getobj(c, ROOT, "skeleton");
    uint32_t ver = obj_get(c, skeleton, "spine"); sv_t version = { (const unsigned char *)"", 0 };
    if (ver && truthy(c, ver)) version = str_of(c, ver, &c->s2);   // skeleton.get("spine") or ""
    if (version.n < 4 || memcmp(version.p, "4.1.", 4)) fail(c, 2, "skeleton version '%.*s' (this writer is 4.1 only)", (int)(version.n > 20 ? 20 : version.n), (const char *)version.p);
    c->cur = head;
    put_int64(c, skeleton_hash(c, obj_get(c, skeleton, "hash")));
    if (ver && truthy(c, ver)) version = str_of(c, ver, &c->s2);
    put_sv(c, version);
    put_f32(c, getnum(c, skeleton, "x", 0)); put_f32(c, getnum(c, skeleton, "y", 0)); put_f32(c, getnum(c, skeleton, "width", 0)); put_f32(c, getnum(c, skeleton, "height", 0));
    put_bool(c, c->nonessential);
    if (c->nonessential) { put_f32(c, getnum(c, skeleton, "fps", 30)); put_string(c, obj_get(c, skeleton, "images")); put_string(c, obj_get(c, skeleton, "audio")); }
    c->cur = &c->body;
    write_bones(c); write_slots(c); write_ik(c); write_transform(c); write_path(c); write_skins(c); write_events(c);
    uint32_t animations = getobj(c, ROOT, "animations"); put_varint(c, animations ? T(c, animations)->n : 0);
    for (uint32_t k = obj_first(c, animations); k; k = obj_next(c, animations, k)) { put_sv(c, str_of(c, k, &c->s2)); write_animation(c, k + 1); }
}

int bd2_skel_convert(const unsigned char *json, size_t n, bool nonessential, unsigned char **out, size_t *outlen, char *err, size_t errcap, size_t *peak) {
    cx_t *c = calloc(1, sizeof *c); if (!c) { if (err && errcap) snprintf(err, errcap, "out of memory"); return 1; }
    buf_t head = { 0 }, table = { 0 };
    if (n >= 3 && json[0] == 0xEF && json[1] == 0xBB && json[2] == 0xBF) { json += 3; n -= 3; }
    c->src = json; c->n = n; c->nonessential = nonessential; c->cur = &c->body;
    *out = NULL; *outlen = 0;
    if (setjmp(c->jb) == 0) {
        tok_push(c, T_NULL, 0, 0, 0, 0); parse_value(c, 0); ws(c);
        if (c->pos != c->n) fail(c, 1, "extra data after the JSON at byte %zu", c->pos);
        write_all(c, &head);
        // the string table goes between the head and the body; indices were handed out while the body was written
        c->cur = &table; put_varint(c, c->strings.n);
        for (uint32_t i = 0; i < c->strings.n; i++) { sv_t v = { c->strings.keys.p + c->strings.ents[i].koff, c->strings.ents[i].klen }; put_sv(c, v); }
        size_t total = head.n + table.n + c->body.n;
        unsigned char *o = malloc(total ? total : 1); if (!o) fail(c, 1, "out of memory (%zu bytes)", total);
        memcpy(o, head.p, head.n); memcpy(o + head.n, table.p, table.n); memcpy(o + head.n + table.n, c->body.p, c->body.n);
        *out = o; *outlen = total; c->rc = 0;
    }
    if (err && errcap) snprintf(err, errcap, "%s", c->rc ? c->err : "");
    if (peak) *peak = (size_t)c->captok * sizeof(tok_t) + c->body.cap + c->abuf.cap + c->tbuf.cap + c->s1.cap + c->s2.cap + c->s3.cap + head.cap + table.cap
                      + c->strings.keys.cap + (size_t)c->strings.capents * sizeof(sent_t) + (size_t)c->strings.cap * 4 + (c->rc ? 0 : *outlen);
    int rc = c->rc;
    free(c->tok); free(c->body.p); free(c->abuf.p); free(c->tbuf.p); free(c->s1.p); free(c->s2.p); free(c->s3.p); free(head.p); free(table.p); free(c->skin_order);
    smap_free(&c->strings); smap_free(&c->bones); smap_free(&c->slots); smap_free(&c->ik); smap_free(&c->transform); smap_free(&c->pathc); smap_free(&c->events); smap_free(&c->skins);
    free(c);
    return rc;
}
