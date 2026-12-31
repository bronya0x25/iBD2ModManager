// modfile.c — reads a mod's `.modfile` into tweak rules.
//
// Mods made for PC are written against a lenient JSON reader: property names are matched without
// regard to case, trailing commas, comments and single-quoted strings are accepted, and "0.3" is coerced to 0.3f.
// Mod packs rely on that (half the files in the wild end an object with a trailing comma), so this reader is just as
// lenient. An empty file means {"version":2}; a top-level array is the list of data entries, an object is one entry.
//
// Nothing here talks to IL2CPP: textures named by the rules are loaded by bd2modloader.c into `tex`.
#include "internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <math.h>
#include <errno.h>
#include <sys/stat.h>

// ---------------------------------------------------------------- lenient JSON DOM ----
typedef enum { JN_NULL, JN_BOOL, JN_NUM, JN_STR, JN_ARR, JN_OBJ } jkind;
typedef struct jnode {
    jkind k; double num; bool b; char *s;
    struct jnode **v; char **keys; int n, cap;   // array items / object members (keys only for objects)
} jnode;
typedef struct { const char *p, *e; int depth; } jp;

static void jfree(jnode *n) {
    if (!n) return;
    free(n->s);
    for (int i = 0; i < n->n; i++) { jfree(n->v[i]); if (n->keys) free(n->keys[i]); }
    free(n->v); free(n->keys); free(n);
}
static jnode *jnew(jkind k) { jnode *n = calloc(1, sizeof *n); if (n) n->k = k; return n; }
static bool jpush(jnode *n, char *key, jnode *v) {
    if (n->n == n->cap) {
        int nc = n->cap ? n->cap * 2 : 8;
        jnode **nv = realloc(n->v, (size_t)nc * sizeof *nv); if (!nv) return false; n->v = nv;
        if (n->k == JN_OBJ) { char **nk = realloc(n->keys, (size_t)nc * sizeof *nk); if (!nk) return false; n->keys = nk; }
        n->cap = nc;
    }
    if (n->k == JN_OBJ) n->keys[n->n] = key;
    n->v[n->n++] = v;
    return true;
}
static void jws(jp *c) {   // whitespace and // or /* */ comments
    for (;;) {
        while (c->p < c->e && (*c->p == ' ' || *c->p == '\t' || *c->p == '\n' || *c->p == '\r' || *c->p == '\f')) c->p++;
        if (c->e - c->p >= 2 && c->p[0] == '/' && c->p[1] == '/') { while (c->p < c->e && *c->p != '\n') c->p++; continue; }
        if (c->e - c->p >= 2 && c->p[0] == '/' && c->p[1] == '*') {
            c->p += 2; while (c->e - c->p >= 2 && !(c->p[0] == '*' && c->p[1] == '/')) c->p++;
            if (c->e - c->p >= 2) c->p += 2; else c->p = c->e;
            continue;
        }
        return;
    }
}
static bool jpeek(jp *c, char ch) { jws(c); return c->p < c->e && *c->p == ch; }
static bool jeat(jp *c, char ch) { if (jpeek(c, ch)) { c->p++; return true; } return false; }
static int hexv(int ch) {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return -1;
}
typedef struct { char *b; size_t n, cap; } sb;
static bool sbc(sb *s, char ch) {
    if (s->n + 1 >= s->cap) { size_t nc = s->cap ? s->cap * 2 : 32; char *nb = realloc(s->b, nc); if (!nb) return false; s->b = nb; s->cap = nc; }
    s->b[s->n++] = ch; s->b[s->n] = 0; return true;
}
static void sbu8(sb *s, uint32_t cp) {
    if (cp < 0x80) sbc(s, (char)cp);
    else if (cp < 0x800) { sbc(s, (char)(0xC0 | (cp >> 6))); sbc(s, (char)(0x80 | (cp & 0x3F))); }
    else if (cp < 0x10000) { sbc(s, (char)(0xE0 | (cp >> 12))); sbc(s, (char)(0x80 | ((cp >> 6) & 0x3F))); sbc(s, (char)(0x80 | (cp & 0x3F))); }
    else { sbc(s, (char)(0xF0 | (cp >> 18))); sbc(s, (char)(0x80 | ((cp >> 12) & 0x3F))); sbc(s, (char)(0x80 | ((cp >> 6) & 0x3F))); sbc(s, (char)(0x80 | (cp & 0x3F))); }
}
static bool jhex4(jp *c, uint32_t *out) {
    if (c->e - c->p < 4) return false;
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) { int h = hexv((unsigned char)c->p[i]); if (h < 0) return false; v = (v << 4) | (uint32_t)h; }
    c->p += 4; *out = v; return true;
}
// Quoted string ('"' or '\'' at the cursor) or, when bare is set, an unquoted identifier (JavaScript-style key).
static char *jstring(jp *c, bool bare) {
    jws(c);
    sb s = {0}; sbc(&s, 0); s.n = 0;
    if (c->p < c->e && (*c->p == '"' || *c->p == '\'')) {
        char q = *c->p++;
        while (c->p < c->e) {
            unsigned char ch = (unsigned char)*c->p++;
            if (ch == (unsigned char)q) return s.b;
            if (ch == '\n') break;
            if (ch != '\\') { sbc(&s, (char)ch); continue; }
            if (c->p >= c->e) break;
            char esc = *c->p++;
            switch (esc) {
                case 'b': sbc(&s, '\b'); break; case 'f': sbc(&s, '\f'); break; case 'n': sbc(&s, '\n'); break;
                case 'r': sbc(&s, '\r'); break; case 't': sbc(&s, '\t'); break;
                case 'u': {
                    uint32_t cp; if (!jhex4(c, &cp)) goto bad;
                    if (cp >= 0xD800 && cp < 0xDC00 && c->e - c->p >= 6 && c->p[0] == '\\' && c->p[1] == 'u') {
                        jp t = *c; t.p += 2; uint32_t lo;
                        if (jhex4(&t, &lo) && lo >= 0xDC00 && lo < 0xE000) { cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00); *c = t; }
                    }
                    sbu8(&s, cp); break;
                }
                default: sbc(&s, esc); break;   // \" \\ \/ and anything else: the character itself
            }
        }
        goto bad;
    }
    if (bare) {
        while (c->p < c->e && (isalnum((unsigned char)*c->p) || *c->p == '_' || *c->p == '$' || *c->p == '-' || *c->p == '.')) sbc(&s, *c->p++);
        if (s.n) return s.b;
    }
bad:
    free(s.b); return NULL;
}
static jnode *jvalue(jp *c);
static jnode *jarray(jp *c) {
    jnode *a = jnew(JN_ARR); if (!a) return NULL;
    c->p++;   // '['
    for (;;) {
        if (jeat(c, ']')) return a;
        if (jeat(c, ',')) continue;          // elision / trailing comma
        jnode *v = jvalue(c); if (!v || !jpush(a, NULL, v)) { jfree(v); jfree(a); return NULL; }
        jws(c);
        if (c->p < c->e && *c->p == ',') { c->p++; continue; }
        if (jeat(c, ']')) return a;
        jfree(a); return NULL;
    }
}
static jnode *jobject(jp *c) {
    jnode *o = jnew(JN_OBJ); if (!o) return NULL;
    c->p++;   // '{'
    for (;;) {
        if (jeat(c, '}')) return o;
        if (jeat(c, ',')) continue;          // trailing / doubled comma
        char *key = jstring(c, true); if (!key) { jfree(o); return NULL; }
        if (!jeat(c, ':')) { free(key); jfree(o); return NULL; }
        jnode *v = jvalue(c); if (!v || !jpush(o, key, v)) { free(key); jfree(v); jfree(o); return NULL; }
        jws(c);
        if (c->p < c->e && *c->p == ',') { c->p++; continue; }
        if (jeat(c, '}')) return o;
        jfree(o); return NULL;
    }
}
static bool jlit(jp *c, const char *lit) {
    size_t n = strlen(lit);
    if ((size_t)(c->e - c->p) >= n && strncasecmp(c->p, lit, n) == 0 && (c->p + n == c->e || !isalnum((unsigned char)c->p[n]))) { c->p += n; return true; }
    return false;
}
static jnode *jvalue(jp *c) {
    jws(c);
    if (c->p >= c->e || ++c->depth > 64) return NULL;
    jnode *r = NULL;
    char ch = *c->p;
    if (ch == '{') r = jobject(c);
    else if (ch == '[') r = jarray(c);
    else if (ch == '"' || ch == '\'') { char *s = jstring(c, false); if (s) { r = jnew(JN_STR); if (r) r->s = s; else free(s); } }
    else if (jlit(c, "true")) { r = jnew(JN_BOOL); if (r) r->b = true; }
    else if (jlit(c, "false")) { r = jnew(JN_BOOL); }
    else if (jlit(c, "null")) { r = jnew(JN_NULL); }
    else if (jlit(c, "NaN") || jlit(c, "Infinity") || jlit(c, "-Infinity")) { r = jnew(JN_NULL); }
    else {
        char *end = NULL; double v = strtod(c->p, &end);
        if (end && end > c->p && end <= c->e) { c->p = end; r = jnew(JN_NUM); if (r) r->num = v; }
    }
    c->depth--;
    return r;
}
static size_t g_jfail;   // where the last failed jparse stopped (byte offset in its input)
static jnode *jparse(const char *text, size_t len) {
    if (len >= 3 && (unsigned char)text[0] == 0xEF && (unsigned char)text[1] == 0xBB && (unsigned char)text[2] == 0xBF) { text += 3; len -= 3; }
    jp c = { text, text + len, 0 };
    jnode *r = jvalue(&c);
    if (!r) return NULL;
    jws(&c);
    if (c.p != c.e) { jfree(r); r = NULL; }   // trailing garbage
    if (!r) g_jfail = (size_t)(c.p - text);
    return r;
}
static const jnode *jget(const jnode *o, const char *key) {   // last member wins, as lenient readers do
    if (!o || o->k != JN_OBJ) return NULL;
    const jnode *r = NULL;
    for (int i = 0; i < o->n; i++) if (!strcasecmp(o->keys[i], key)) r = o->v[i];
    return r;
}
static bool jnumber(const jnode *n, float *out) {   // numbers, and numeric strings ("0.3")
    if (!n) return false;
    if (n->k == JN_NUM) { *out = (float)n->num; return true; }
    if (n->k == JN_STR) { char *e = NULL; double v = strtod(n->s, &e); if (e && e != n->s) { *out = (float)v; return true; } }
    if (n->k == JN_BOOL) { *out = n->b ? 1.f : 0.f; return true; }
    return false;
}
static const char *jstr(const jnode *n) { return n && n->k == JN_STR ? n->s : NULL; }

// ---------------------------------------------------------------- modfile schema ----
static void read_vec(const jnode *o, bd2_vec3_t *v) {
    if (!o || o->k != JN_OBJ) return;
    v->hx = jnumber(jget(o, "x"), &v->x); v->hy = jnumber(jget(o, "y"), &v->y); v->hz = jnumber(jget(o, "z"), &v->z);
}
static bool read_rect(const jnode *o, bd2_rect_t *r) {
    if (!o || o->k != JN_OBJ) return false;
    read_vec(jget(o, "position"), &r->pos); read_vec(jget(o, "rotation"), &r->rot); read_vec(jget(o, "scale"), &r->scale);
    r->has_pos = r->pos.hx || r->pos.hy || r->pos.hz;
    r->has_rot = r->rot.hx || r->rot.hy || r->rot.hz;
    r->has_scale = r->scale.hx || r->scale.hy || r->scale.hz;
    return r->has_pos || r->has_rot || r->has_scale;
}
static char *dupstr(const char *s) { return s ? strdup(s) : NULL; }
static void read_objrule(const jnode *o, bd2_objrule_t *r) {
    memset(r, 0, sizeof *r);
    r->index = -1; r->rawimage = true;
    if (!o || o->k != JN_OBJ) return;
    r->name = dupstr(jstr(jget(o, "name")));
    r->original = dupstr(jstr(jget(o, "original")));
    r->asset = dupstr(jstr(jget(o, "assetName")));
    const char *t = jstr(jget(o, "type"));
    if (t && *t) { r->rawimage = strcasecmp(t, "rawimage") == 0; r->type = strdup(t); }
    float idx; if (jnumber(jget(o, "index"), &idx)) r->index = (int)idx;
    read_rect(o, &r->rect);
}
static int read_objrules(const jnode *arr, bd2_objrule_t **out) {
    if (!arr || arr->k != JN_ARR || arr->n == 0) return 0;
    *out = calloc((size_t)arr->n, sizeof **out); if (!*out) return 0;
    int n = 0;
    for (int i = 0; i < arr->n; i++) if (arr->v[i]->k == JN_OBJ) read_objrule(arr->v[i], &(*out)[n++]);
    return n;
}
static int read_strings(const jnode *arr, char ***out) {
    if (!arr || arr->k != JN_ARR || arr->n == 0) return 0;
    *out = calloc((size_t)arr->n, sizeof **out); if (!*out) return 0;
    int n = 0;
    for (int i = 0; i < arr->n; i++) { const char *s = jstr(arr->v[i]); if (s && *s) (*out)[n++] = strdup(s); }
    return n;
}
// force.modify: an object of rules keyed by object path.
static int read_objmap(const jnode *obj, bd2_objrule_t **out) {
    if (!obj || obj->k != JN_OBJ || obj->n == 0) return 0;
    *out = calloc((size_t)obj->n, sizeof **out); if (!*out) return 0;
    int n = 0;
    for (int i = 0; i < obj->n; i++) if (obj->v[i]->k == JN_OBJ) {
        bd2_objrule_t *r = &(*out)[n]; read_objrule(obj->v[i], r);
        free(r->original); r->original = strdup(obj->keys[i]);
        n++;
    }
    return n;
}
static void read_data(const jnode *o, bd2_tweakdata_t *d) {
    memset(d, 0, sizeof *d);
    d->version = 2; snprintf(d->type, sizeof d->type, "loop");
    float v;
    if (jnumber(jget(o, "version"), &v)) d->version = (int)v;
    const char *t = jstr(jget(o, "type"));
    if (t) snprintf(d->type, sizeof d->type, "%s", strcmp(t, "cutscene") == 0 ? "" : t);
    d->has_container = read_rect(jget(o, "container"), &d->container);
    d->has_l2d = read_rect(jget(o, "l2d"), &d->l2d);
    d->n_modify = read_objrules(jget(o, "modify"), &d->modify);
    d->n_create = read_objrules(jget(o, "create"), &d->create);
    d->n_disable = read_strings(jget(o, "disable"), &d->disable);
    d->n_destroy = read_strings(jget(o, "destroy"), &d->destroy);
    const jnode *f = jget(o, "force");
    if (f && f->k == JN_OBJ) {
        d->has_force = true;
        read_rect(f, &d->force_self);
        d->force_has_container = read_rect(jget(f, "container"), &d->force_container);
        d->n_force_modify = read_objmap(jget(f, "modify"), &d->force_modify);
    }
    d->has_defaultmix = jnumber(jget(o, "defaultmix"), &d->defaultmix);
    d->scene = d->has_container || d->has_l2d || d->n_modify || d->n_create || d->n_disable || d->n_destroy || d->has_force;
}
static void free_rules(bd2_objrule_t *r, int n) {
    for (int i = 0; i < n; i++) { free(r[i].name); free(r[i].original); free(r[i].asset); free(r[i].type); }
    free(r);
}
void bd2_tweaks_free(bd2_tweaks_t *t) {
    if (!t) return;
    for (int i = 0; i < t->n; i++) {
        bd2_tweakdata_t *d = &t->d[i];
        free_rules(d->modify, d->n_modify); free_rules(d->create, d->n_create); free_rules(d->force_modify, d->n_force_modify);
        for (int j = 0; j < d->n_disable; j++) free(d->disable[j]); free(d->disable);
        for (int j = 0; j < d->n_destroy; j++) free(d->destroy[j]); free(d->destroy);
    }
    free(t->d); free(t);
}
static int pose_number(const char *s, size_t *before, const char **after) {   // the last number in a pose's name, -1 without one
    size_t e = strlen(s); while (e && !isdigit((unsigned char)s[e - 1])) e--;
    size_t b = e; while (b && isdigit((unsigned char)s[b - 1])) b--;
    *before = b; *after = s + e; return e ? atoi(s + b) : -1;
}
bool bd2_pose_is_later(const char *name, char (*have)[64], int n) {
    size_t before, b; const char *after, *a; int number = pose_number(name, &before, &after), top = -1;
    for (int i = 0; i < n; i++) { int v = pose_number(have[i], &b, &a); if (v > top && b == before && !strncmp(have[i], name, b) && !strcmp(a, after)) top = v; }
    return top >= 0 && number > top;
}
bool bd2_tweaks_scene(const bd2_tweaks_t *t) {
    if (!t) return false;
    for (int i = 0; i < t->n; i++) if (t->d[i].scene) return true;
    return false;
}

// A problem with one .modfile is reported once per file version (path, size, mtime) and session: the scan reads every
// .modfile at every rescan, and the load reads it again. The subject comes from the log context (the scan or the load
// sets "<target> '<rel>'"); without one the target name is used.
static bool mf_report_once(const char *path) {
    static uint64_t seen[256]; static int n;
    struct stat st; uint64_t h = 1469598103934665603ull;
    for (const char *c = path; *c; c++) { h ^= (unsigned char)*c; h *= 1099511628211ull; }
    if (stat(path, &st) == 0) { h ^= (uint64_t)st.st_size * 0x9e3779b97f4a7c15ull; h ^= (uint64_t)st.st_mtime; }
    for (int i = 0; i < n; i++) if (seen[i] == h) return false;
    if (n < 256) seen[n++] = h;
    return true;
}
#define MF_WARN(fmt, ...) do { if (!mf_report_once(path)) break; if (bd2_log_ctx.subject) LOGC(1, fmt, __VA_ARGS__); else LOGW(MODS, "%s: " fmt, mname, __VA_ARGS__); } while (0)
bd2_tweaks_t *bd2_modfile_load(const char *path, const char *mname) {
    FILE *f = fopen(path, "rb"); if (!f) { MF_WARN(".modfile not readable (%s); rules ignored", strerror(errno)); return NULL; }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    if (n < 0 || n > (8 << 20)) { fclose(f); MF_WARN(".modfile larger than 8 MiB (%ld bytes); rules ignored", n); return NULL; }
    char *txt = malloc((size_t)n + 1); if (!txt) { fclose(f); return NULL; }
    size_t got = fread(txt, 1, (size_t)n, f); fclose(f); txt[got] = 0;
    // empty -> {"version":2}; then "[...]" is the entry list as is, anything else is wrapped in [ ]
    // (so several objects separated by commas, without brackets, are a valid multi-entry file).
    size_t i = 0; while (i < got && (isspace((unsigned char)txt[i]) || (unsigned char)txt[i] == 0xEF || (unsigned char)txt[i] == 0xBB || (unsigned char)txt[i] == 0xBF)) i++;
    jnode *root; size_t fail_at = 0;
    if (i >= got) root = jparse("[{\"version\":2}]", 15);
    else if (txt[i] == '[') { root = jparse(txt + i, got - i); fail_at = i + g_jfail; }
    else {
        char *w = malloc(got - i + 3);
        if (!w) { free(txt); return NULL; }
        w[0] = '['; memcpy(w + 1, txt + i, got - i); w[got - i + 1] = ']'; w[got - i + 2] = 0;
        root = jparse(w, got - i + 2); free(w);
        fail_at = i + (g_jfail ? g_jfail - 1 : 0);   // the added '[' is not in the file
    }
    if (!root) {
        if (fail_at > got) fail_at = got;
        int line = 1, col = 1; for (size_t k = 0; k < fail_at; k++) { if (txt[k] == '\n') { line++; col = 1; } else if (((unsigned char)txt[k] & 0xC0) != 0x80) col++; }
        char near[40]; size_t nl = 0; for (size_t k = fail_at; k < got && nl < 24 && txt[k] != '\n' && txt[k] != '\r'; k++) near[nl++] = txt[k];
        while (nl && ((unsigned char)near[nl - 1] & 0xC0) == 0x80) nl--;
        if (nl && ((unsigned char)near[nl - 1] & 0xC0) == 0xC0) nl--;
        near[nl] = 0;
        free(txt);
        MF_WARN(".modfile is not JSON (parsing stopped at line %d, column %d, byte %zu: \"%s\"); rules ignored", line, col, fail_at, near);
        return NULL;
    }
    free(txt);
    bd2_tweaks_t *t = calloc(1, sizeof *t);
    if (!t) { jfree(root); return NULL; }
    if (root->k == JN_ARR) {
        t->d = root->n ? calloc((size_t)root->n, sizeof *t->d) : NULL;
        for (int k = 0; t->d && k < root->n; k++) if (root->v[k]->k == JN_OBJ) read_data(root->v[k], &t->d[t->n++]);
    } else if (root->k == JN_OBJ) {
        t->d = calloc(1, sizeof *t->d);
        if (t->d) { read_data(root, &t->d[0]); t->n = 1; }
    }
    jfree(root);
    // rejected: no entries, "all" next to others, two entries of one type
    bool invalid = t->n == 0;
    for (int a = 0; a < t->n && !invalid; a++) {
        if (t->n > 1 && !strcmp(t->d[a].type, "all")) invalid = true;
        for (int b = a + 1; b < t->n && !invalid; b++) if (!strcmp(t->d[a].type, t->d[b].type)) invalid = true;
    }
    if (invalid) {
        char why[120] = "no data entry";
        for (int a = 0; t->n && a < t->n; a++) {
            if (t->n > 1 && !strcmp(t->d[a].type, "all")) { snprintf(why, sizeof why, "type \"all\" next to %d other entr%s", t->n - 1, t->n == 2 ? "y" : "ies"); break; }
            for (int b = a + 1; b < t->n; b++) if (!strcmp(t->d[a].type, t->d[b].type)) { snprintf(why, sizeof why, "two entries of type \"%s\"", t->d[a].type[0] ? t->d[a].type : "cutscene"); a = t->n; break; }
        }
        MF_WARN(".modfile invalid (%s); rules ignored", why);
        bd2_tweaks_free(t); return NULL;
    }
    return t;
}

#ifdef BD2_EXT
#include "private/ext_modfile.inc"
#endif
