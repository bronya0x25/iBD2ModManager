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
//
// The second half of the file (0.8.1) is the Spine 4.1 binary -> Spine 4.2 binary converter, bd2_skel_41to42, the port of
// tools/spine_skel41to42.py, and bd2_skel_version, which reads the Spine version a skeleton file names. Their notes are
// above their code.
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
    // 4.1 binary -> 4.2 binary (bd2_skel_41to42): src is the 4.1 file, body the 4.2 file
    buf_t stroff, audio, skinref;                    // every 16th string's offset in src (4 bytes); an event has audio (1 byte); a named skin's name (4 bytes: a string, 0 none)
    uint32_t nstr; bool has_default; int meshes, restated;
    uint64_t inplace_left;                           // the bytes skin and event names may still add (they are written in place at every use)
    uint32_t *skin_of, *skin_work, *skin_sorted, nskin_sorted, skin_none; size_t skin_bytes;   // linked meshes: see skin_index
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
static void put_varint(cx_t *c, uint64_t v) { while (v > 0x7F) { put_byte(c, (unsigned)(v & 0x7F) | 0x80); v >>= 7; } put_byte(c, (unsigned)v); }   // 64 bits: the 4.1 -> 4.2 converter carries numbers of up to 35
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

// ================================================================ Spine 4.1 binary -> Spine 4.2 binary ================
// bd2_skel_41to42 is tools/spine_skel41to42.py ported function by function. It gives the same bytes and the same result
// (0, 1, 2) as the Python tool: regtest/run.sh compares the two on small skeletons and on damaged ones, and
// regtest/skelconv_test.c --check42 on the installed mods. The 4.1 file is read once from c->src and the 4.2 file is
// written to c->body. Where the two layouts agree the bytes are copied as one range, and floats and colours are
// compared and copied as bytes, never decoded. The head of the Python tool lists what changes between the versions.
//
// The input is a file somebody downloaded. Every read is checked against the end of the input (take, rd_u8). Every loop
// reads at least one byte a turn, so a count that lies runs into the end of the input, and no count sizes an allocation.
// Nothing recurses. A number in the file is a varint of up to five bytes, which the Python tool reads as up to 35 bits:
// uint64_t here. Besides the input the conversion holds the output buffer (reserved at 17/16 of the input, which real
// skeletons do not fill because 4.2 is the smaller format. The output is never more than three times the input, so the
// buffer, which doubles when it is full, never more than 4.25 times), a quarter byte a string, 1 byte an event, 4 bytes
// a named skin (growing buffers: up to twice that) and, only when a linked mesh names a skin other than the default
// one, 4 bytes a string and 8 a named skin. A string takes at least 1 byte of the input and a named skin 6, so a file
// made to cost memory costs some five times its size besides the output buffer, and a real skeleton a few kilobytes.
//
// It differs from the Python tool on purpose in two places, both on files no editor writes, and both give 1: an input of
// 2 GiB or more, and an input whose skin and event names, which 4.2 writes in place at every use, would add more than
// the input's own size plus 64 KiB (a million skins that share one long name would make gigabytes).
#define IN41_MAX ((size_t)0x7FFFFFFF)
static void cut(cx_t *c) __attribute__((noreturn));
static void cut(cx_t *c) { fail(c, 1, "the file ends in the middle of a value (at byte %zu)", c->pos); }
static inline const unsigned char *take(cx_t *c, uint64_t n) {   // the next n bytes, where they are
    if (n > (uint64_t)(c->n - c->pos)) cut(c);
    const unsigned char *p = c->src + c->pos; c->pos += (size_t)n; return p;
}
static inline unsigned rd_u8(cx_t *c) { if (c->pos >= c->n) cut(c); return c->src[c->pos++]; }
static inline bool rd_bool(cx_t *c) { return rd_u8(c) != 0; }
static uint64_t rd_varint_long(cx_t *c) {
    uint64_t v = 0;
    for (int shift = 0; ; shift += 7) {
        unsigned b = rd_u8(c); v |= (uint64_t)(b & 0x7F) << shift;
        if (!(b & 0x80)) return v;
        if (shift == 28) fail(c, 1, "a number is longer than five bytes (at byte %zu)", c->pos);
    }
}
static inline uint64_t rd_varint(cx_t *c) { return (c->pos < c->n && c->src[c->pos] < 0x80) ? c->src[c->pos++] : rd_varint_long(c); }
static void skip_varints(cx_t *c, uint64_t n) { for (; n; n--) rd_varint(c); }
// Reading and writing at once. A varint is decoded and written again, like the Python tool does: a number that the file
// spells with more bytes than it needs comes out in its shortest form.
static void cp(cx_t *c, uint64_t n) { const unsigned char *p = take(c, n); put(c, p, (size_t)n); }
static void cp_since(cx_t *c, size_t start) { put(c, c->src + start, c->pos - start); }   // w.raw(r.b[start:r.p])
static uint64_t cp_varint(cx_t *c) { uint64_t v = rd_varint(c); put_varint(c, v); return v; }
static void cp_varints(cx_t *c, uint64_t n) { for (; n; n--) cp_varint(c); }
static bool cp_string(cx_t *c) {   // w.string(r.string()): a string written in place, false when it is null
    uint64_t v = cp_varint(c); if (!v) return false;
    cp(c, v - 1); return true;
}
// The Python tool compares floats and colours as the four bytes they are.
static inline bool f_zero(const unsigned char *p) { return !(p[0] | p[1] | p[2] | p[3]); }
static inline bool f_one(const unsigned char *p) { return p[0] == 0x3F && p[1] == 0x80 && !p[2] && !p[3]; }
static inline bool is_white(const unsigned char *p) { return (p[0] & p[1] & p[2] & p[3]) == 0xFF; }
static inline bool bend_positive(unsigned b) { return b >= 1 && b <= 127; }   // a signed byte above zero

// ---------------------------------------------------------------- 4.1 -> 4.2: head, strings, bones, slots, constraints ----
static void to42_head(cx_t *c) {
    cp(c, 8);                                             // hash
    uint64_t v = rd_varint(c); const unsigned char *ver = v ? take(c, v - 1) : NULL;
    if (!ver || v - 1 < 3 || memcmp(ver, "4.1", 3)) {
        char shown[24] = "none"; size_t k = 0;
        for (; ver && k < v - 1 && k < sizeof shown - 1; k++) shown[k] = (ver[k] >= 0x20 && ver[k] < 0x7F) ? (char)ver[k] : '?';
        if (ver) shown[k] = 0;
        fail(c, 1, "not a Spine 4.1 binary skeleton (version: %s)", shown);
    }
    put_varint(c, 7); put(c, "4.2.43", 6);
    cp(c, 16); put(c, "\x42\xc8\x00\x00", 4);             // x, y, width, height, then the reference scale (100, the default)
    c->nonessential = rd_bool(c); put_bool(c, c->nonessential);
    if (c->nonessential) { cp(c, 4); cp_string(c); cp_string(c); }   // fps, images path, audio path
}
// The string table is the same in both versions. Skins, events and linked meshes name strings of it later, so where
// every 16th string starts is kept (a table can claim a string per byte of the file: this costs a quarter byte each).
enum { STR_STRIDE = 16 };
static void to42_strings(cx_t *c) {
    for (uint64_t n = cp_varint(c); n; n--) {
        if (c->nstr % STR_STRIDE == 0) { uint32_t off = (uint32_t)c->pos; buf_add(c, &c->stroff, &off, 4); }
        cp_string(c); c->nstr++;
    }
}
// String `ref` of the table (1 to nstr, the caller checked): false when it is null, else its bytes in the input. It
// walks from the last kept start. Those strings were read once already, so they end inside the input.
static bool str_at(cx_t *c, uint32_t ref, sv_t *s) {
    uint32_t off; memcpy(&off, c->stroff.p + (size_t)((ref - 1) / STR_STRIDE) * 4, 4);
    const unsigned char *p = c->src + off;
    for (uint32_t skip_n = (ref - 1) % STR_STRIDE; ; skip_n--) {
        uint64_t v = 0; unsigned b; int shift = 0;
        do { b = *p++; v |= (uint64_t)(b & 0x7F) << shift; shift += 7; } while (b & 0x80);
        if (!skip_n) { if (!v) return false; s->p = p; s->n = (size_t)(v - 1); return true; }
        if (v) p += v - 1;
    }
}
// w.string(string_at(ref, what)): a skin's or an event's name, a reference in 4.1 and the text itself in 4.2.
static void put_named(cx_t *c, uint64_t ref, const char *what) {
    sv_t s;
    if (ref > c->nstr) fail(c, 1, "%s refers to string %llu of %u", what, (unsigned long long)ref, c->nstr);
    if (!ref || !str_at(c, (uint32_t)ref, &s)) { put_varint(c, 0); return; }
    if (s.n > c->inplace_left) fail(c, 1, "the names of the skins and events, written in place, would add more than the size of the file");
    c->inplace_left -= s.n;
    put_sv(c, s);
}
static void to42_bones(cx_t *c) {
    uint64_t n = cp_varint(c);
    for (uint64_t i = 0; i < n; i++) {
        cp_string(c);
        if (i) cp_varint(c);                              // parent
        cp(c, 32);                                        // rotation, x, y, scaleX, scaleY, shearX, shearY, length
        cp_varint(c);                                     // how it inherits: the same five values in the same order
        put_byte(c, rd_u8(c));                            // needs a skin
        if (c->nonessential) { cp(c, 4); put_byte(c, 0); put_byte(c, 1); }   // colour, then 4.2's editor data: no icon, visible
    }
}
static void to42_slots(cx_t *c) {
    for (uint64_t n = cp_varint(c); n; n--) {
        cp_string(c); cp_varint(c); cp(c, 8);             // name, bone, colour and dark colour
        cp_varint(c); cp_varint(c);                       // attachment, blend mode
        if (c->nonessential) put_byte(c, 1);              // visible
    }
}
static void to42_ik(cx_t *c) {
    for (uint64_t n = cp_varint(c); n; n--) {
        cp_string(c); cp_varint(c);                       // name, order
        bool skin = rd_bool(c);
        cp_varints(c, cp_varint(c)); cp_varint(c);        // bones, target
        const unsigned char *f = take(c, 8);              // mix, softness
        unsigned bend = rd_u8(c); bool compress = rd_bool(c), stretch = rd_bool(c), uniform = rd_bool(c);
        unsigned flags = (skin ? 1u : 0) | (bend_positive(bend) ? 2u : 0) | (compress ? 4u : 0) | (stretch ? 8u : 0) | (uniform ? 16u : 0);
        if (!f_zero(f)) { flags |= 32; if (!f_one(f)) flags |= 64; }
        if (!f_zero(f + 4)) flags |= 128;
        put_byte(c, flags);
        if (flags & 64) put(c, f, 4);
        if (flags & 128) put(c, f + 4, 4);
    }
}
static void to42_transform(cx_t *c) {
    for (uint64_t n = cp_varint(c); n; n--) {
        cp_string(c); cp_varint(c);
        bool skin = rd_bool(c);
        cp_varints(c, cp_varint(c)); cp_varint(c);
        bool local = rd_bool(c), relative = rd_bool(c);
        const unsigned char *v = take(c, 48);             // 6 offsets (rotation, x, y, scaleX, scaleY, shearY), then 6 mixes
        unsigned flags = (skin ? 1u : 0) | (local ? 2u : 0) | (relative ? 4u : 0);
        for (int i = 0; i < 5; i++) if (!f_zero(v + 4 * i)) flags |= 8u << i;
        put_byte(c, flags);
        for (int i = 0; i < 5; i++) if (!f_zero(v + 4 * i)) put(c, v + 4 * i, 4);
        flags = 0;                                        // the second flags byte: the sixth offset, then the mixes
        for (int i = 5; i < 12; i++) if (!f_zero(v + 4 * i)) flags |= 1u << (i - 5);
        put_byte(c, flags);
        for (int i = 5; i < 12; i++) if (!f_zero(v + 4 * i)) put(c, v + 4 * i, 4);
    }
}
static void to42_path(cx_t *c) {
    for (uint64_t n = cp_varint(c); n; n--) {
        cp_string(c); cp_varint(c); put_byte(c, rd_u8(c));   // name, order, needs a skin
        cp_varints(c, cp_varint(c)); cp_varint(c);        // bones, target slot
        uint64_t position = rd_varint(c), spacing = rd_varint(c), rotate = rd_varint(c);
        if (position > 1 || spacing > 3 || rotate > 2) fail(c, 1, "a path constraint with an unknown mode");
        const unsigned char *rotation = take(c, 4);
        unsigned flags = (unsigned)(position | spacing << 1 | rotate << 3); if (!f_zero(rotation)) flags |= 128;
        put_byte(c, flags);
        if (flags & 128) put(c, rotation, 4);
        cp(c, 20);                                        // position, spacing, mixRotate, mixX, mixY
    }
}

// ---------------------------------------------------------------- 4.1 -> 4.2: skins and attachments ----
enum { A_REGION, A_BOUNDINGBOX, A_MESH, A_LINKEDMESH, A_PATH, A_POINT, A_CLIPPING };   // the same numbers in both versions
static bool rd_sequence(cx_t *c, uint64_t seq[4]) {   // 4.1: a presence byte, then count, start, digits, setup index
    if (!rd_bool(c)) return false;
    for (int i = 0; i < 4; i++) seq[i] = rd_varint(c);
    return true;
}
static void put_sequence(cx_t *c, const uint64_t seq[4]) { for (int i = 0; i < 4; i++) put_varint(c, seq[i]); }
// The vertices themselves, the same bytes in both versions (the count and the weighted mark are not part of them).
static void skip_vertices(cx_t *c, uint64_t count, bool weighted) {
    if (!weighted) { take(c, count * 8); return; }
    for (; count; count--) for (uint64_t bones = rd_varint(c); bones; bones--) { rd_varint(c); take(c, 12); }
}
static void cp_vertices(cx_t *c, uint64_t count, bool weighted) { size_t start = c->pos; skip_vertices(c, count, weighted); cp_since(c, start); }
static void put_shorts_as_varints(cx_t *c, const unsigned char *p, uint64_t n) {   // triangles and edges: big-endian shorts in 4.1
    size_t need = (size_t)n;                              // one byte each, a second from 128 on, a third from 16384 on
    for (uint64_t i = 0; i < n; i++) need += (size_t)((p[2 * i] | (p[2 * i + 1] & 0x80)) != 0) + (size_t)(p[2 * i] >= 0x40);
    buf_reserve(c, c->cur, need);
    unsigned char *o = c->cur->p + c->cur->n;
    for (; n; n--, p += 2) {
        unsigned v = (unsigned)p[0] << 8 | p[1];
        if (v > 0x7F) { *o++ = (unsigned char)(v | 0x80); v >>= 7; if (v > 0x7F) { *o++ = (unsigned char)(v | 0x80); v >>= 7; } }
        *o++ = (unsigned char)v;
    }
    c->cur->n = (size_t)(o - c->cur->p);
}
// A mesh, from its path to its sequence. The 4.2 binary does not say how many triangles a mesh has: its reader takes
// (2 x vertices - hull - 2) x 3 indices, the size of a full triangulation. A mesh with another number of triangles gets
// its hull count restated so that the reader takes exactly the triangles the mesh has (the hull count is not used to
// draw). False when no hull count gives that number: the reader is then in front of the mesh's editor data, not past it.
typedef struct { uint64_t path, count, ntri, hull, nedges, seq[4]; const unsigned char *color, *uvs, *tri, *edges, *size; size_t body, body_end; bool weighted, has_seq, restated; } mesh_t;   // edges, size: the editor data (edges, then width and height), NULL without it
static bool rd_mesh(cx_t *c, mesh_t *m) {
    m->path = rd_varint(c); m->color = take(c, 4);
    m->count = rd_varint(c); m->uvs = take(c, m->count * 8);
    m->ntri = rd_varint(c); m->tri = take(c, m->ntri * 2);
    m->weighted = rd_bool(c);
    m->body = c->pos; skip_vertices(c, m->count, m->weighted); m->body_end = c->pos;
    m->hull = rd_varint(c); m->has_seq = rd_sequence(c, m->seq); m->restated = false;
    m->nedges = 0; m->edges = m->size = NULL;
    if (c->nonessential) { m->nedges = rd_varint(c); m->edges = take(c, m->nedges * 2); m->size = take(c, 8); }   // read before the mesh is judged: the walk stays in step either way
    // both took their bytes from the input, so count and ntri are far below 2^31, and hull is below 2^35
    if ((int64_t)m->ntri != (2 * (int64_t)m->count - (int64_t)m->hull - 2) * 3) {
        int64_t hull = 2 * (int64_t)m->count - 2 - (int64_t)(m->ntri / 3);
        if (m->ntri % 3 || hull < 0) return false;
        m->hull = (uint64_t)hull; m->restated = true;
    }
    return true;
}
// One attachment of the walk that only reads (scan_skins). It reads what to42_attachment reads, with one exception that
// the Python tool has and this keeps: after a mesh that 4.2 cannot carry, the Python walk goes on right behind the mesh's
// sequence, where the mesh's editor data (edges, width, height) still lies in a file that has editor data, and reads
// that as the next attachment. It then usually ends in an error (result 1 where 2 was meant), and when it does not, the
// names it collected are the ones the real pass uses up to that mesh.
static void scan_attachment(cx_t *c) {
    rd_varint(c);                                         // name
    unsigned kind = rd_u8(c); uint64_t seq[4], count; mesh_t m; bool ne = c->nonessential;
    switch (kind) {
    case A_REGION: rd_varint(c); take(c, 32); rd_sequence(c, seq); break;
    case A_BOUNDINGBOX: case A_CLIPPING:
        if (kind == A_CLIPPING) rd_varint(c);             // the end slot
        count = rd_varint(c); skip_vertices(c, count, rd_bool(c)); if (ne) take(c, 4); break;
    case A_MESH: rd_mesh(c, &m); break;               // whether 4.2 can carry it is the writing walk's business
    case A_LINKEDMESH: rd_varint(c); take(c, 4); rd_varint(c); rd_varint(c); rd_bool(c); rd_sequence(c, seq); if (ne) take(c, 8); break;
    case A_PATH: rd_bool(c); rd_bool(c); count = rd_varint(c); skip_vertices(c, count, rd_bool(c)); take(c, count / 3 * 4); if (ne) take(c, 4); break;
    case A_POINT: take(c, ne ? 16 : 12); break;
    default: fail(c, 1, "an unknown attachment type %u", kind);
    }
}
static void scan_slots(cx_t *c, uint64_t count) {
    for (; count; count--) { rd_varint(c); for (uint64_t a = rd_varint(c); a; a--) { rd_varint(c); scan_attachment(c); } }
}
// scan_skin_names: the names of the named skins, in order, before any of them is written. A linked mesh names its skin
// by index in 4.2, and that skin may come later in the file. This walks the skins without writing anything, and comes
// back to where it started. A skin's name is kept as its string reference, 0 when it has none (no reference, or one
// outside the table).
static void scan_skins(cx_t *c) {
    size_t start = c->pos;
    uint64_t count = rd_varint(c); c->has_default = count > 0;
    scan_slots(c, count);
    for (uint64_t n = rd_varint(c); n; n--) {
        uint64_t ref = rd_varint(c); uint32_t name = ref <= c->nstr ? (uint32_t)ref : 0;
        buf_add(c, &c->skinref, &name, 4);
        for (int i = 0; i < 4; i++) skip_varints(c, rd_varint(c));   // bones, IK, transform and path constraints
        scan_slots(c, rd_varint(c));
    }
    c->pos = start;
}

// The 4.2 index of the skin a linked mesh names (skin_index in the Python tool): 0 is the default skin, and the named
// skins follow in order. The Python tool looks the name's text up in the list of skin names, so the first skin with
// that text wins, also when the string table holds the text twice and the two use different references, and a skin
// without a name matches a reference to a null string. To keep that without comparing every linked mesh with every
// skin (a file can hold hundreds of thousands of both), skin_of[] remembers the answer per string: 0 not asked yet,
// 1 no such skin, else the skin's index + 2. skin_index_build fills it for the strings the skins use, and sorts those
// by text (a merge sort: every pass compares each string's bytes at most once, and they all lie in the input, so the
// whole sort costs the input's size times the number of passes) so that any other string finds its text by bisection,
// once.
static int ref_cmp(cx_t *c, uint32_t a, uint32_t b) {   // two non-null strings of the table by their text: length first, then bytes
    sv_t x, y;
    if (a == b) return 0;
    str_at(c, a, &x); str_at(c, b, &y);
    return x.n != y.n ? (x.n < y.n ? -1 : 1) : memcmp(x.p, y.p, x.n);
}
static void skin_index_build(cx_t *c) {
    uint32_t nskins = (uint32_t)(c->skinref.n / 4), used = 0;
    c->skin_bytes = ((size_t)c->nstr + 1) * 4 + (size_t)nskins * 8;
    c->skin_of = calloc((size_t)c->nstr + 1, 4); c->skin_work = malloc((size_t)nskins * 8 + 8);
    if (!c->skin_of || !c->skin_work) fail(c, 1, "out of memory (%zu bytes)", c->skin_bytes);
    uint32_t *a = c->skin_work, *t = a + nskins;
    c->skin_none = 1;
    for (uint32_t i = 0; i < nskins; i++) {               // the first skin of every string, and the first skin without a name
        uint32_t ref; sv_t s; memcpy(&ref, c->skinref.p + (size_t)i * 4, 4);
        if (!ref || !str_at(c, ref, &s)) { if (c->skin_none == 1) c->skin_none = i + 2; }
        else if (!c->skin_of[ref]) { c->skin_of[ref] = i + 2; a[used++] = ref; }
    }
    for (uint32_t w = 1; w < used; w *= 2) {              // a[0..used) by text
        for (uint32_t lo = 0; lo < used; lo += 2 * w) {
            uint32_t mid = used - lo > w ? lo + w : used, hi = used - lo > 2 * w ? lo + 2 * w : used, i = lo, j = mid, k = lo;
            while (i < mid && j < hi) t[k++] = ref_cmp(c, a[j], a[i]) < 0 ? a[j++] : a[i++];
            while (i < mid) t[k++] = a[i++];
            while (j < hi) t[k++] = a[j++];
        }
        uint32_t *swap = a; a = t; t = swap;
    }
    uint32_t distinct = 0;
    for (uint32_t i = 0, j; i < used; i = j) {            // strings with the same text all stand for the earliest of their skins
        uint32_t first = c->skin_of[a[i]];
        for (j = i + 1; j < used && !ref_cmp(c, a[j], a[i]); j++) if (c->skin_of[a[j]] < first) first = c->skin_of[a[j]];
        for (uint32_t k = i; k < j; k++) c->skin_of[a[k]] = first;
        t[distinct++] = a[i];
    }
    c->skin_sorted = t; c->nskin_sorted = distinct;
}
static uint64_t skin_index(cx_t *c, uint64_t ref) {
    if (!ref) { if (!c->has_default) fail(c, 1, "a linked mesh names the default skin, and there is none"); return 0; }
    if (ref > c->nstr) fail(c, 1, "a linked mesh's skin refers to string %llu of %u", (unsigned long long)ref, c->nstr);
    if (!c->skin_of) skin_index_build(c);
    uint32_t v = c->skin_of[ref];
    if (!v) {                                             // the first linked mesh that uses this string, which no skin uses
        sv_t s; v = 1;
        if (!str_at(c, (uint32_t)ref, &s)) v = c->skin_none;
        else for (uint32_t lo = 0, hi = c->nskin_sorted; lo < hi; ) {
            uint32_t mid = lo + (hi - lo) / 2; int d = ref_cmp(c, (uint32_t)ref, c->skin_sorted[mid]);
            if (!d) { v = c->skin_of[c->skin_sorted[mid]]; break; }
            if (d < 0) hi = mid; else lo = mid + 1;
        }
        c->skin_of[ref] = v;
    }
    if (v == 1) fail(c, 1, "a linked mesh names a skin that does not exist");
    return (uint64_t)(v - 2) + (c->has_default ? 1 : 0);
}

// In 4.2 a flags byte replaces the type byte and says which optional fields follow: the type in its low three bits, 8
// for a name that is not the key, and the rest by type.
static void to42_attachment(cx_t *c, uint64_t key) {
    uint64_t name = rd_varint(c);                         // a string reference, 0 when the name is the key
    unsigned kind = rd_u8(c), flags = kind; uint64_t seq[4], count; bool ne = c->nonessential;
    if (name && name != key) flags |= 8;
    switch (kind) {
    case A_REGION: {
        uint64_t path = rd_varint(c); const unsigned char *rotation = take(c, 4), *rest = take(c, 24), *color = take(c, 4);
        bool has_seq = rd_sequence(c, seq);
        if (path) flags |= 16;
        if (!is_white(color)) flags |= 32;
        if (has_seq) flags |= 64;
        if (!f_zero(rotation)) flags |= 128;
        put_byte(c, flags);
        if (flags & 8) put_varint(c, name);
        if (flags & 16) put_varint(c, path);
        if (flags & 32) put(c, color, 4);
        if (flags & 64) put_sequence(c, seq);
        if (flags & 128) put(c, rotation, 4);
        put(c, rest, 24);                                 // x, y, scaleX, scaleY, width, height
        break; }
    case A_BOUNDINGBOX: case A_CLIPPING: {
        uint64_t end_slot = kind == A_CLIPPING ? rd_varint(c) : 0;
        count = rd_varint(c); bool weighted = rd_bool(c);
        if (weighted) flags |= 16;
        put_byte(c, flags);
        if (flags & 8) put_varint(c, name);
        if (kind == A_CLIPPING) put_varint(c, end_slot);
        put_varint(c, count); cp_vertices(c, count, weighted);
        if (ne) cp(c, 4);                                 // colour
        break; }
    case A_MESH: {
        mesh_t m;
        if (!rd_mesh(c, &m)) fail(c, 2, "a mesh with %llu vertices has %llu triangle indices, which no hull count describes", (unsigned long long)m.count, (unsigned long long)m.ntri);
        c->meshes++; if (m.restated) c->restated++;
        if (m.path) flags |= 16;
        if (!is_white(m.color)) flags |= 32;
        if (m.has_seq) flags |= 64;
        if (m.weighted) flags |= 128;
        put_byte(c, flags);
        if (flags & 8) put_varint(c, name);
        if (flags & 16) put_varint(c, m.path);
        if (flags & 32) put(c, m.color, 4);
        if (flags & 64) put_sequence(c, m.seq);
        put_varint(c, m.hull); put_varint(c, m.count);    // 4.2: the hull count comes before the vertices
        put(c, c->src + m.body, m.body_end - m.body); put(c, m.uvs, (size_t)m.count * 8);
        put_shorts_as_varints(c, m.tri, m.ntri);          // and no triangle count
        if (ne) { put_varint(c, m.nedges); put_shorts_as_varints(c, m.edges, m.nedges); put(c, m.size, 8); }   // edges, then width and height
        break; }
    case A_LINKEDMESH: {
        uint64_t path = rd_varint(c); const unsigned char *color = take(c, 4);
        uint64_t skin = rd_varint(c), parent = rd_varint(c);   // skin: a string reference, 0 for the default skin
        bool inherit = rd_bool(c), has_seq = rd_sequence(c, seq);
        if (path) flags |= 16;
        if (!is_white(color)) flags |= 32;
        if (has_seq) flags |= 64;
        if (inherit) flags |= 128;
        put_byte(c, flags);
        if (flags & 8) put_varint(c, name);
        if (flags & 16) put_varint(c, path);
        if (flags & 32) put(c, color, 4);
        if (flags & 64) put_sequence(c, seq);
        put_varint(c, skin_index(c, skin)); put_varint(c, parent);
        if (ne) cp(c, 8);                                 // width, height
        break; }
    case A_PATH: {
        bool closed = rd_bool(c), constant_speed = rd_bool(c);
        count = rd_varint(c); bool weighted = rd_bool(c);
        if (closed) flags |= 16;
        if (constant_speed) flags |= 32;
        if (weighted) flags |= 64;
        put_byte(c, flags);
        if (flags & 8) put_varint(c, name);
        put_varint(c, count); cp_vertices(c, count, weighted);
        cp(c, count / 3 * 4);                             // lengths
        if (ne) cp(c, 4);
        break; }
    case A_POINT:
        put_byte(c, flags);
        if (flags & 8) put_varint(c, name);
        cp(c, 12);                                        // rotation, x, y
        if (ne) cp(c, 4);
        break;
    default: fail(c, 1, "an unknown attachment type %u", kind);
    }
}
static void to42_skin_slots(cx_t *c, uint64_t count) {
    for (; count; count--) {
        cp_varint(c);                                     // slot
        for (uint64_t a = cp_varint(c); a; a--) to42_attachment(c, cp_varint(c));
    }
}
static void to42_skins(cx_t *c) {
    scan_skins(c);
    to42_skin_slots(c, cp_varint(c));                     // the default skin
    for (uint64_t n = cp_varint(c); n; n--) {             // the named skins
        put_named(c, rd_varint(c), "a skin's name");
        if (c->nonessential) put(c, "\x99\xad\xff\xff", 4);   // editor-only colour
        for (int i = 0; i < 4; i++) cp_varints(c, cp_varint(c));   // bones, IK, transform and path constraints
        put_varint(c, 0);                                 // physics constraints: none
        to42_skin_slots(c, cp_varint(c));
    }
}
static void to42_events(cx_t *c) {
    for (uint64_t n = cp_varint(c); n; n--) {
        put_named(c, rd_varint(c), "an event's name");
        cp_varint(c); cp(c, 4); cp_string(c);             // int, float and string value
        bool audio = cp_string(c); buf_byte(c, &c->audio, audio);
        if (audio) cp(c, 8);                              // volume, balance
    }
}

// ---------------------------------------------------------------- 4.1 -> 4.2: animations ----
// A curve timeline's keys, the same bytes in both versions: the first key, then per key its time and values and the
// curve that leads to it. Most of a skeleton's bytes pass through here, so it walks on a local position.
static void skip_curve_frames(cx_t *c, uint64_t frames, unsigned value_bytes, unsigned beziers) {
    if (frames < 1) fail(c, 1, "a timeline without keys");
    const unsigned char *s = c->src; size_t p = c->pos, n = c->n, key = 4 + value_bytes, bezier = 16 * (size_t)beziers;
    if (n - p < key) cut(c);
    p += key;
    for (frames--; frames; frames--) {
        if (n - p < key + 1) { c->pos = p; cut(c); }
        unsigned curve = s[p + key]; p += key + 1;
        if (curve == CURVE_BEZIER) { if (n - p < bezier) { c->pos = p; cut(c); } p += bezier; }
        else if (curve > CURVE_BEZIER) { c->pos = p; fail(c, 1, "an unknown curve type %u", curve); }
    }
    c->pos = p;
}
static void to42_animation(cx_t *c) {
    static const unsigned char SLOT_VALUES[] = { 0, 4, 3, 7, 6, 1 };                   // by slot timeline type: bytes a key, and beziers a key
    static const unsigned char BONE_VALUES[] = { 1, 2, 1, 1, 2, 1, 1, 2, 1, 1 };       // by bone timeline type: floats a key
    static const unsigned char PATH_VALUES[] = { 1, 1, 3 };
    cp_varint(c);                                         // the number of timelines (a size hint)

    size_t start = c->pos;
    for (uint64_t n = rd_varint(c); n; n--) {             // slot timelines: the same bytes
        rd_varint(c);
        for (uint64_t t = rd_varint(c); t; t--) {
            unsigned kind = rd_u8(c); uint64_t frames = rd_varint(c);
            if (kind == SLOT_ATTACHMENT) for (; frames; frames--) { take(c, 4); rd_varint(c); }
            else if (kind <= SLOT_ALPHA) { rd_varint(c); skip_curve_frames(c, frames, SLOT_VALUES[kind], SLOT_VALUES[kind]); }
            else fail(c, 1, "an unknown slot timeline type %u", kind);
        }
    }
    for (uint64_t n = rd_varint(c); n; n--) {             // bone timelines: the same bytes
        rd_varint(c);
        for (uint64_t t = rd_varint(c); t; t--) {
            unsigned kind = rd_u8(c); uint64_t frames = rd_varint(c); rd_varint(c);
            if (kind > 9) fail(c, 1, "an unknown bone timeline type %u", kind);
            skip_curve_frames(c, frames, 4 * BONE_VALUES[kind], BONE_VALUES[kind]);
        }
    }
    cp_since(c, start);

    for (uint64_t n = cp_varint(c); n; n--) {             // IK timelines: a flags byte in front of every key
        cp_varint(c);                                     // the constraint
        uint64_t frames = cp_varint(c);
        cp_varint(c);                                     // the number of curves
        if (frames < 1) fail(c, 1, "an IK timeline without keys");
        for (uint64_t f = 0; f < frames; f++) {
            const unsigned char *v = take(c, 12), *bezier = NULL; unsigned curve = 0;   // time, mix, softness
            if (f) { curve = rd_u8(c); if (curve == CURVE_BEZIER) bezier = take(c, 32); }
            unsigned bend = rd_u8(c), flags = 0; bool compress = rd_bool(c), stretch = rd_bool(c);
            if (!f_zero(v + 4)) { flags |= 1; if (!f_one(v + 4)) flags |= 2; }
            if (!f_zero(v + 8)) flags |= 4;
            if (bend_positive(bend)) flags |= 8;
            if (compress) flags |= 16;
            if (stretch) flags |= 32;
            if (curve == CURVE_STEPPED) flags |= 64; else if (curve == CURVE_BEZIER) flags |= 128; else if (curve) fail(c, 1, "an unknown curve type %u", curve);
            put_byte(c, flags); put(c, v, 4);
            if (flags & 2) put(c, v + 4, 4);
            if (flags & 4) put(c, v + 8, 4);
            if (bezier) put(c, bezier, 32);
        }
    }

    start = c->pos;
    for (uint64_t n = rd_varint(c); n; n--) {             // transform constraint timelines: the same bytes
        rd_varint(c);
        uint64_t frames = rd_varint(c); rd_varint(c);
        skip_curve_frames(c, frames, 24, 6);
    }
    for (uint64_t n = rd_varint(c); n; n--) {             // path constraint timelines: the same bytes
        rd_varint(c);
        for (uint64_t t = rd_varint(c); t; t--) {
            unsigned kind = rd_u8(c); uint64_t frames = rd_varint(c); rd_varint(c);
            if (kind > 2) fail(c, 1, "an unknown path timeline type %u", kind);
            skip_curve_frames(c, frames, 4 * PATH_VALUES[kind], PATH_VALUES[kind]);
        }
    }
    cp_since(c, start);
    put_varint(c, 0);                                     // physics timelines: none

    start = c->pos;
    for (uint64_t n = rd_varint(c); n; n--) {             // attachment timelines by skin, slot and attachment: the same bytes
        rd_varint(c);
        for (uint64_t s = rd_varint(c); s; s--) {
            rd_varint(c);
            for (uint64_t a = rd_varint(c); a; a--) {
                rd_varint(c);
                unsigned kind = rd_u8(c); uint64_t frames = rd_varint(c);
                if (kind == ATTACHMENT_DEFORM) {
                    rd_varint(c);
                    if (frames < 1) fail(c, 1, "a deform timeline without keys");
                    take(c, 4);
                    for (;;) {
                        uint64_t count = rd_varint(c);
                        if (count) { rd_varint(c); take(c, count * 4); }
                        if (!--frames) break;
                        take(c, 4);
                        unsigned curve = rd_u8(c);
                        if (curve == CURVE_BEZIER) take(c, 16); else if (curve > CURVE_BEZIER) fail(c, 1, "an unknown curve type %u", curve);
                    }
                } else if (kind == ATTACHMENT_SEQUENCE) take(c, frames * 12);
                else fail(c, 1, "an unknown attachment timeline type %u", kind);
            }
        }
    }
    for (uint64_t n = rd_varint(c); n; n--) {             // draw order: the same bytes
        take(c, 4);
        for (uint64_t k = rd_varint(c); k; k--) { rd_varint(c); rd_varint(c); }
    }
    cp_since(c, start);
    // Event keys. A 4.1 key says with a byte whether it has its own string, and the string follows when it has. A 4.2
    // key writes that string, or none where the event's own applies. The rest of a key is the same bytes.
    uint64_t keys = rd_varint(c); put_varint(c, keys);
    for (; keys; keys--) {
        start = c->pos; take(c, 4);                       // time
        uint64_t index = rd_varint(c); rd_varint(c); take(c, 4);   // the event, its int and float values
        cp_since(c, start);
        if (rd_bool(c)) {
            uint64_t len = rd_varint(c);                  // 0 none (written as an empty string: the key has one), else the length + 1
            if (len > 1) { const unsigned char *s = take(c, len - 1); put_varint(c, len); put(c, s, (size_t)(len - 1)); }
            else put_byte(c, 1);
        } else put_byte(c, 0);
        if (index >= c->audio.n) fail(c, 1, "an event key names event %llu of %zu", (unsigned long long)index, c->audio.n);
        if (c->audio.p[index]) cp(c, 8);                  // volume, balance
    }
}

int bd2_skel_41to42(const unsigned char *skel, size_t n, unsigned char **out, size_t *outlen, char *err, size_t errcap, int *restated, size_t *peak) {
    *out = NULL; *outlen = 0; if (restated) *restated = 0; if (peak) *peak = 0;
    cx_t *c = calloc(1, sizeof *c); if (!c) { if (err && errcap) snprintf(err, errcap, "out of memory"); return 1; }
    c->src = skel; c->n = n; c->cur = &c->body;
    if (setjmp(c->jb) == 0) {
        if (n > IN41_MAX) fail(c, 1, "a skeleton of %zu bytes (2 GiB is the most this converts)", n);
        c->inplace_left = (uint64_t)n + 65536;
        c->body.cap = n + n / 16 + 4096; c->body.p = malloc(c->body.cap);
        if (!c->body.p) { c->body.cap = 0; fail(c, 1, "out of memory (%zu bytes)", n + n / 16 + 4096); }
        to42_head(c); to42_strings(c); to42_bones(c); to42_slots(c); to42_ik(c); to42_transform(c); to42_path(c);
        put_varint(c, 0);                                 // physics constraints: none
        to42_skins(c); to42_events(c);
        for (uint64_t k = cp_varint(c); k; k--) { cp_string(c); to42_animation(c); }
        if (c->pos != c->n) fail(c, 1, "%zu bytes are left after the last animation", c->n - c->pos);
        c->rc = 0;
    }
    int rc = c->rc;
    if (err && errcap) snprintf(err, errcap, "%s", rc ? c->err : "");
    if (peak) *peak = c->body.cap + c->stroff.cap + c->audio.cap + c->skinref.cap + c->skin_bytes;
    if (!rc) {                                            // the output buffer goes to the caller, cut to its size
        unsigned char *o = realloc(c->body.p, c->body.n); if (!o) o = c->body.p;
        *out = o; *outlen = c->body.n; c->body.p = NULL;
        if (restated) *restated = c->restated;
    }
    free(c->body.p); free(c->stroff.p); free(c->audio.p); free(c->skinref.p); free(c->skin_of); free(c->skin_work);
    free(c);
    return rc;
}

// ---------------------------------------------------------------- the Spine version a skeleton file names ----
static int version_of(const unsigned char *s, size_t n) {   // "digits.digits", then the end or ".anything": major * 100 + minor, else 0
    size_t i = 0; int major = 0, minor = 0;
    if (i >= n || !isdig(s[i])) return 0;
    for (; i < n && isdig(s[i]); i++) { major = major * 10 + (s[i] - '0'); if (major > 99) return 0; }
    if (i >= n || s[i] != '.') return 0;
    i++;
    if (i >= n || !isdig(s[i])) return 0;
    for (; i < n && isdig(s[i]); i++) { minor = minor * 10 + (s[i] - '0'); if (minor > 99) return 0; }
    if (i < n && s[i] != '.') return 0;
    return major * 100 + minor;
}
static inline bool is_ws(unsigned ch) { return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r'; }
// A binary skeleton: 8 bytes of hash, then the version as a string written in place.
static int version_binary(const unsigned char *d, size_t n) {
    size_t p = 8; uint64_t v = 0;
    for (int shift = 0; ; shift += 7) {
        if (p >= n) return 0;
        unsigned b = d[p++]; v |= (uint64_t)(b & 0x7F) << shift;
        if (!(b & 0x80)) break;
        if (shift == 28) return 0;
    }
    if (v < 2 || v - 1 > (uint64_t)(n - p)) return 0;   // null, empty, or longer than what is there
    return version_of(d + p, (size_t)(v - 1));
}
// A JSON skeleton: the first "spine" key whose value is a string that reads as a version. The editor writes it in the
// "skeleton" object at the top of the file, so the walk normally ends within the first few hundred bytes, but the key
// order is not relied on: the walk goes on to the end of what it was given. A bone, a slot or an animation called
// "spine" is not followed by a colon and a version string, and is passed over.
static int version_json(const unsigned char *s, size_t n) {
    for (size_t i = 0; i < n; ) {
        const unsigned char *q = memchr(s + i, '"', n - i); if (!q) return 0;
        i = (size_t)(q - s);
        if (n - i < 7 || memcmp(q, "\"spine\"", 7)) { i++; continue; }
        size_t j = i + 7; i += 6;                         // go on from the closing quote when this is not it
        while (j < n && is_ws(s[j])) j++;
        if (j >= n || s[j] != ':') continue;
        for (j++; j < n && is_ws(s[j]); j++) { }
        if (j >= n || s[j] != '"') continue;
        size_t e = ++j; while (e < n && e - j < 64 && s[e] != '"') e++;
        if (e < n && s[e] == '"') { int v = version_of(s + j, e - j); if (v) return v; }
    }
    return 0;
}
int bd2_skel_version(const unsigned char *data, size_t n, bool *is_json) {
    size_t i = (n >= 3 && data[0] == 0xEF && data[1] == 0xBB && data[2] == 0xBF) ? 3 : 0;
    while (i < n && is_ws(data[i])) i++;
    bool json = i < n && data[i] == '{'; int v = 0;
    // One binary skeleton in 256 has a hash that begins with '{': bytes that name a version where a binary skeleton
    // does are a binary skeleton, whatever their first byte is.
    if (json && (v = version_binary(data, n)) != 0) json = false;
    else v = json ? version_json(data + i, n - i) : version_binary(data, n);
    if (is_json) *is_json = json;
    return v;
}
