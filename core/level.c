// The two Game Tweaks preferences and the art and voice variants in the game's local catalog.
#include "internal.h"
#include <ctype.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

int bd2_level_from_db(void) {
    char v[32];
    if (!bd2_db_get("resource_level", v, sizeof v)) return BD2ML_LEVEL_STORE;
    if (!strcasecmp(v, "v3")) return BD2ML_LEVEL_V3;
    if (!strcasecmp(v, "v2")) return BD2ML_LEVEL_V2;
    return BD2ML_LEVEL_STORE;
}

bool bd2_level_to_db(int level) {
    return bd2_db_set("resource_level", level >= BD2ML_LEVEL_V3 ? "v3" : level == BD2ML_LEVEL_V2 ? "v2" : NULL);
}

bool bd2_actor_names_from_db(void) {
    char v[32];
    return bd2_db_get("voice_actor_names", v, sizeof v) && v[0] && strcmp(v, "0") && strcasecmp(v, "false") &&
           strcasecmp(v, "off") && strcasecmp(v, "no");
}

// How many keys of the Addressables catalog end in "_v2.prefab" and in "_v3.prefab": what this game content has of each
// level. The catalog is read as text, a megabyte at a time. False when the file cannot be read.
bool bd2_level_scan_catalog(const char *path, int *n2_out, int *n3_out) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;

    enum { CHUNK = 1 << 20, OVER = 16 };

    unsigned char *buf = malloc(CHUNK + OVER);
    if (!buf) {
        fclose(f);
        return false;
    }
    int n2 = 0, n3 = 0;
    size_t keep = 0;
    bool more = true;
    while (more) {
        size_t got = fread(buf + keep, 1, CHUNK, f), len = keep + got;
        more = got == CHUNK;
        if (len < 10) break;
        size_t lim = more ? len - OVER : len - 9; // a key cut by the chunk's end is seen whole in the next round
        for (const unsigned char *p = buf, *end = buf + lim; (p = memchr(p, '_', (size_t)(end - p))) != NULL; p++)
            if (p[1] == 'v' && (p[2] == '2' || p[2] == '3') && !memcmp(p + 3, ".prefab", 7)) {
                if (p[2] == '2')
                    n2++;
                else
                    n3++;
            }
        if (more) {
            keep = len - lim;
            memmove(buf, buf + lim, keep);
        }
    }
    bool ok = !ferror(f);
    free(buf);
    fclose(f);
    *n2_out = n2;
    *n3_out = n3;
    return ok;
}

// ---- the voice banks of a level: what the catalog says of their bundles ----
// A voice bank is one bundle, and its address in the Addressables catalog ends in
//     ..._assets_<dir>[_<lang>][_r18]/<name>[_<lang>][_r18].bytes.bundle
// dir "localvoice" holds the common banks, "localvisualnovel" the Secret Event ones. No <lang> is Korean. The catalog
// (ContentCatalogData as JSON) lists the addresses in m_InternalIds, has one 28-byte entry per address in
// m_EntryDataString (base64: a count, then seven int32 each, the first the address's index, the fifth where its record
// starts) and the records in m_ExtraDataString (base64: a 7, two names with a length byte each, an int32 length and that
// many bytes of UTF-16 JSON, which holds "m_BundleSize").
//
// The rule (bd2_voice_falls): a bank of the level falls back to the store bank when the level's bundle is missing or
// smaller than three fifths of the store one. Seen in 2.40.15: a bank without recordings is a 1.4 KB bundle, a bank
// with a part of them 0.34 of its twin, a bank recorded anew 0.85 to 1.09. A bank without a store twin stays as it is.
static bool voice_ends(const char *s, size_t n, const char *suf) {
    size_t l = strlen(suf);
    return n >= l && !memcmp(s + n - l, suf, l);
}

bool bd2_voice_parse_id(const char *s, size_t n, bd2_voice_bank_t *b, bool *r18) {
    static const char tail[] = ".bytes.bundle";
    const size_t tl = sizeof tail - 1;
    if (n <= tl || memcmp(s + n - tl, tail, tl)) return false;
    n -= tl;
    const char *leaf = s + n;
    while (leaf > s && leaf[-1] != '/') leaf--;
    if (leaf == s) return false;
    const char *fe = leaf - 1, *fs = fe;
    while (fs > s && fs[-1] != '/') fs--; // the folder: [fs, fe)
    const char *a = NULL;
    for (const char *p = fs; p + 8 <= fe && !a; p++)
        if (!memcmp(p, "_assets_", 8)) a = p + 8;
    if (!a) return false;
    char d[40], l[64];
    size_t dl = (size_t)(fe - a), ll = (size_t)(s + n - leaf);
    if (!dl || dl >= sizeof d || !ll || ll >= sizeof l) return false;
    for (size_t i = 0; i < dl; i++) d[i] = (char)tolower((unsigned char)a[i]);
    for (size_t i = 0; i < ll; i++) l[i] = (char)tolower((unsigned char)leaf[i]);
    d[dl] = l[ll] = 0;
    bool dr = voice_ends(d, dl, "_r18"), lr = voice_ends(l, ll, "_r18");
    if (dr != lr) return false;
    if (dr) {
        d[dl -= 4] = 0;
        l[ll -= 4] = 0;
    }
    char *us = strchr(d, '_');
    const char *lang = "";
    if (us) {
        *us = 0;
        lang = us + 1;
    }
    if (strcmp(d, "localvoice") && strcmp(d, "localvisualnovel")) return false;
    size_t gl = strlen(lang);
    if (gl >= sizeof b->lang || (us && !gl)) return false;
    if (gl) {
        if (ll <= gl + 1 || l[ll - gl - 1] != '_' || strcmp(l + ll - gl, lang)) return false;
        l[ll -= gl + 1] = 0;
    }
    if (!ll || ll >= sizeof b->name) return false;
    memset(b, 0, sizeof *b);
    b->r18 = b->store = -1;
    snprintf(b->dir, sizeof b->dir, "%s", d);
    snprintf(b->lang, sizeof b->lang, "%s", lang);
    snprintf(b->name, sizeof b->name, "%s", l);
    *r18 = dr;
    return true;
}

bool bd2_voice_falls(const bd2_voice_bank_t *b) {
    return b->store >= 0 && (b->r18 < 0 || b->r18 * 5 < b->store * 3);
}

// Values below zero mean leave the game setting untouched. Use the store dubbing outside the scene.
int bd2_voice_version_now(int voice, bool held, bool screen) {
    if (voice == 1 && !screen) return 0;
    if (voice == 0 && held && screen) return 1;
    return -1;
}

// Restore a hidden flag only if we previously cleared it.
int bd2_actor_names_now(int hidden, bool held, bool show) {
    if (show) return hidden == 1 ? 0 : -1;
    return held && hidden == 0 ? 1 : -1;
}

const bd2_voice_bank_t *bd2_voice_find(const bd2_voice_bank_t *v, int n, const char *lang, const char *dir, const char *name) {
    for (int i = 0; i < n; i++)
        if (!strcasecmp(v[i].lang, lang) && !strcasecmp(v[i].dir, dir) && !strcasecmp(v[i].name, name)) return &v[i];
    return NULL;
}

// A common bank of one character: "local_common_" and six digits. The digits, or NULL.
static const char *voice_char_id(const bd2_voice_bank_t *b) {
    if (strcmp(b->dir, "localvoice") || strncmp(b->name, "local_common_", 13) || strlen(b->name) != 19) return NULL;
    for (int i = 13; i < 19; i++)
        if (b->name[i] < '0' || b->name[i] > '9') return NULL;
    return b->name + 13;
}

// The pattern the game's bank selector takes for a sound language. `orig` is the game's own ("Local_Common_(\d{6})$":
// every common bank of a character is the level's). The answer names the characters whose bank of the level is kept
// ("Local_Common_(000201|003501)$"), with "(?!)", which nothing matches, when none is. Returns how many are kept, and
// -1 with nothing written when no character's bank falls back for this language or the game's pattern has another
// shape: the game's own pattern is to stay.
int bd2_voice_pattern(const char *orig, const bd2_voice_bank_t *v, int n, const char *lang, char *out, size_t cap) {
    static const char any[] = "\\d{6}";
    const char *at = orig ? strstr(orig, any) : NULL;
    if (!at || strstr(at + 1, any)) return -1;
    int falls = 0, kept = 0;
    for (int i = 0; i < n; i++)
        if (!strcasecmp(v[i].lang, lang) && voice_char_id(&v[i])) {
            if (bd2_voice_falls(&v[i]))
                falls++;
            else if (v[i].r18 >= 0)
                kept++;
        }
    if (!falls) return -1;
    size_t k = (size_t)snprintf(out, cap, "%.*s", (int)(at - orig), orig);
    if (k >= cap) return -1;
    if (!kept)
        k += (size_t)snprintf(out + k, cap - k, "(?!)");
    else {
        bool first = true;
        for (int i = 0; i < n && k < cap; i++) {
            const char *id;
            if (strcasecmp(v[i].lang, lang) || !(id = voice_char_id(&v[i])) || v[i].r18 < 0 || bd2_voice_falls(&v[i])) continue;
            k += (size_t)snprintf(out + k, cap - k, first ? "%s" : "|%s", id);
            first = false;
        }
    }
    if (k < cap) k += (size_t)snprintf(out + k, cap - k, "%s", at + sizeof any - 1);
    return k < cap ? kept : -1;
}

// The list as text and back, for manager.db: "lang/dir/name:level size:store size" a line (-1: no such bundle).
size_t bd2_voice_format(const bd2_voice_bank_t *v, int n, char *out, size_t cap) {
    size_t k = 0;
    if (cap) out[0] = 0;
    for (int i = 0; i < n && k + 120 < cap; i++)
        k += (size_t)snprintf(out + k, cap - k, "%s/%s/%s:%lld:%lld\n", v[i].lang, v[i].dir, v[i].name, (long long)v[i].r18,
                              (long long)v[i].store);
    return k;
}

int bd2_voice_parse(const char *text, bd2_voice_bank_t *out, int cap) {
    int n = 0;
    for (const char *p = text; p && *p && n < cap;) {
        const char *e = strchr(p, '\n');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        char line[160];
        bd2_voice_bank_t b;
        memset(&b, 0, sizeof b);
        long long r = 0, s = 0;
        if (len && len < sizeof line) {
            memcpy(line, p, len);
            line[len] = 0;
            char *s1 = strchr(line, '/'), *s2 = s1 ? strchr(s1 + 1, '/') : NULL, *c1 = s2 ? strchr(s2 + 1, ':') : NULL;
            if (c1 && (size_t)(s1 - line) < sizeof b.lang && (size_t)(s2 - s1 - 1) < sizeof b.dir && s2 - s1 > 1 &&
                (size_t)(c1 - s2 - 1) < sizeof b.name && c1 - s2 > 1 && sscanf(c1, ":%lld:%lld", &r, &s) == 2) {
                memcpy(b.lang, line, (size_t)(s1 - line));
                memcpy(b.dir, s1 + 1, (size_t)(s2 - s1 - 1));
                memcpy(b.name, s2 + 1, (size_t)(c1 - s2 - 1));
                b.r18 = r;
                b.store = s;
                out[n++] = b;
            }
        }
        if (!e) break;
        p = e + 1;
    }
    return n;
}

static int32_t voice_i32(const uint8_t *p) {
    return (int32_t)((uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24);
}

// The value of a JSON string member (`key` is the member's name with its quotes, colon and the opening quote), base64,
// decoded. Looked for from `from` on, then from the start. NULL when the member is missing or is not base64.
static uint8_t *voice_b64_member(const char *buf, size_t len, size_t from, const char *key, size_t *n_out, size_t *end_out) {
    size_t kl = strlen(key);
    const char *at = from < len ? memmem(buf + from, len - from, key, kl) : NULL;
    if (!at) at = memmem(buf, len, key, kl);
    if (!at) return NULL;
    const char *p = at + kl, *q = memchr(p, '"', (size_t)(buf + len - p));
    if (!q) return NULL;
    signed char t[256];
    memset(t, -1, sizeof t);
    for (int i = 0; i < 26; i++) {
        t['A' + i] = (signed char)i;
        t['a' + i] = (signed char)(26 + i);
    }
    for (int i = 0; i < 10; i++) t['0' + i] = (signed char)(52 + i);
    t['+'] = 62;
    t['/'] = 63;
    uint8_t *out = malloc((size_t)(q - p) / 4 * 3 + 3);
    if (!out) return NULL;
    size_t n = 0;
    uint32_t acc = 0;
    int bits = 0;
    for (const char *c = p; c < q && *c != '='; c++) {
        int v = t[(unsigned char)*c];
        if (v < 0) {
            free(out);
            return NULL;
        }
        acc = acc << 6 | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out[n++] = (uint8_t)(acc >> bits);
        }
    }
    *n_out = n;
    *end_out = (size_t)(q - buf);
    return out;
}

static int64_t voice_bundle_size(const uint8_t *x, size_t n,
                                 int32_t at) { // "m_BundleSize" of the record at `at`, -1 when it has none
    if (at < 0 || (size_t)at + 2 >= n || x[at] != 7) return -1;
    size_t p = (size_t)at + 1;
    p += 1 + (size_t)x[p];
    if (p >= n) return -1; // the assembly's name
    p += 1 + (size_t)x[p];
    if (p + 4 > n) return -1; // the class's name
    int32_t len = voice_i32(x + p);
    p += 4;
    if (len <= 0 || (size_t)len > n - p) return -1;
    static const char key[] = "\"m_BundleSize\":";
    const size_t kl = sizeof key - 1;
    for (size_t i = 0; i + 2 * kl + 2 <= (size_t)len; i += 2) {
        size_t k = 0;
        while (k < kl && x[p + i + 2 * k] == (uint8_t)key[k] && !x[p + i + 2 * k + 1]) k++;
        if (k < kl) continue;
        int64_t v = 0;
        int digits = 0;
        for (size_t j = i + 2 * kl; j + 1 < (size_t)len && x[p + j] >= '0' && x[p + j] <= '9' && !x[p + j + 1] && digits < 18;
             j += 2) {
            v = v * 10 + (x[p + j] - '0');
            digits++;
        }
        return digits ? v : -1;
    }
    return -1;
}

// Every voice bank the catalog has a bundle of, with the sizes of its two bundles. Returns how many (0: a catalog
// without such bundles), -1 when the file cannot be read or is not the catalog this reader knows.
int bd2_voice_scan_catalog(const char *path, bd2_voice_bank_t *out, int cap) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st) || st.st_size < 64) {
        close(fd);
        return -1;
    }
    size_t len = (size_t)st.st_size;
    char *buf = mmap(NULL, len, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (buf == MAP_FAILED) return -1;

    enum { MAXB = 2048 };

    int n = 0, nb = 0, result = -1;
    uint8_t *ent = NULL, *ext = NULL;
    size_t ne = 0, nx = 0, pos = 0;
    int32_t *idx = malloc(MAXB * sizeof *idx);
    int16_t *slot = malloc(MAXB * sizeof *slot);
    uint8_t *lev = malloc(MAXB);
    static const char k_ids[] = "\"m_InternalIds\":[";
    const char *p = idx && slot && lev ? memmem(buf, len, k_ids, sizeof k_ids - 1) : NULL, *end = buf + len;
    if (!p) goto done;
    p += sizeof k_ids - 1;
    for (int32_t i = 0; p < end && *p == '"'; i++) { // the addresses, in order: the entries name them by index
        const char *s = ++p;
        while (p < end && *p != '"') p += *p == '\\' && p + 1 < end ? 2 : 1;
        if (p >= end) goto done;
        size_t sl = (size_t)(p - s);
        bd2_voice_bank_t b;
        bool r18;
        if (sl > 24 && s[sl - 1] == 'e' && bd2_voice_parse_id(s, sl, &b, &r18) && nb < MAXB) {
            int at = 0;
            while (at < n && (strcmp(out[at].lang, b.lang) || strcmp(out[at].dir, b.dir) || strcmp(out[at].name, b.name))) at++;
            if (at == n) {
                if (n >= cap) goto done;
                out[n++] = b;
            }
            idx[nb] = i;
            slot[nb] = (int16_t)at;
            lev[nb] = r18;
            nb++;
        }
        p++;
        if (p < end && *p == ',')
            p++;
        else
            break;
    }
    if (p >= end || *p != ']') goto done;
    pos = (size_t)(p - buf);
    if (!nb) {
        result = 0;
        goto done;
    }
    if (!(ent = voice_b64_member(buf, len, pos, "\"m_EntryDataString\":\"", &ne, &pos)) ||
        !(ext = voice_b64_member(buf, len, pos, "\"m_ExtraDataString\":\"", &nx, &pos)))
        goto done;
    if (ne < 4) goto done;
    int32_t count = voice_i32(ent);
    if (count < 0 || (size_t)count > (ne - 4) / 28) goto done;
    for (int32_t e = 0; e < count; e++) {
        const uint8_t *r = ent + 4 + (size_t)e * 28;
        int32_t internal = voice_i32(r);
        int lo = 0, hi = nb - 1, hit = -1;
        while (lo <= hi) {
            int mid = (lo + hi) / 2;
            if (idx[mid] == internal) {
                hit = mid;
                break;
            }
            if (idx[mid] < internal)
                lo = mid + 1;
            else
                hi = mid - 1;
        }
        if (hit < 0) continue;
        int64_t size = voice_bundle_size(ext, nx, voice_i32(r + 16));
        if (size < 0) continue;
        if (lev[hit])
            out[slot[hit]].r18 = size;
        else
            out[slot[hit]].store = size;
    }
    result = n;
done:
    free(ent);
    free(ext);
    free(idx);
    free(slot);
    free(lev);
    munmap(buf, len);
    return result;
}
