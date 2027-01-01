// The game reads the local art and voice policy at the title screen, before choosing voice banks.
// Keep the two in step by applying a saved level at that read, never halfway through a session.
// Row callbacks may run on any thread. Installation, frame updates and skeleton aliases run on main.
static void chr_read_hash(char *out, size_t cap); // the core's reader of the catalog's hash file (defined further down)

static struct {
    bool resolved, alias_ok, alias_off;
    Il2CppClass *Row, *CM, *AM, *Anim;
    size_t off_res, off_voice, off_actor;
    const MethodInfo *CM_get_Res, *CM_get_Voice, *CM_get_Actor, *AM_Restart;
    FieldInfo *CM_inst_f, *AM_inst_f;
    const MethodInfo *SDA_GetData, *SD_get_Anims, *Anim_get_Name, *Anim_get_Timelines, *Anim_get_Duration, *Anim_ctor;
    int entries;                            // vtable entries redirected
    atomic_int want;                        // the saved level: 0 the game's own, 1, 2
    atomic_int content;                     // the highest level this game content has (0, 1, 2), -1 while not known
    atomic_int reads, restated, last_level; // rows the game read, rows restated, the level the last row was read with
    atomic_bool return_req, scanning;
    char cat_hash[48];
    uint64_t next_cat; // main thread: the catalog the content answer belongs to
    int alias_names;   // main thread: names added to mods' skeletons this session
    // the voice of the level, bank by bank
    struct level_voice *_Atomic voice; // the catalog's voice banks, published whole
    Il2CppClass *Sel;
    FieldInfo *Sel_rx_f, *Sel_set_f; // the game's bank selector: its pattern and its set of named banks (static fields)
    const MethodInfo *Rx_ctor, *AM_get_Lang;
    void (*set_static)(FieldInfo *, void *);
    void (*class_init)(Il2CppClass *);
    bool sel_read, sel_off,
        sel_done; // main thread: the game's own selector was read; the selector is left alone this session; it was set at least once
    char sel_orig[128], sel_now[1536], sel_names[8][64];
    int sel_opts, sel_n_names; // the game's own pattern, the one in place, the game's own named banks
    int sel_lang;
    uint32_t sel_gen; // what the selector was last set for: the sound language and the list
    Il2CppClass *VRow;
    size_t off_vr_type, off_vr_id, off_vr_jp, off_vr_kr;
    int vr_entries; // the voice row and its redirect
    atomic_int vr_reads, vr_cleared,
        read_thread; // voice rows read, flags cleared; where the level was last read (1 the main thread, 2 another)
    // the store's dubbing at the third level (main thread)
    size_t off_cm_voice; // the manager's voice version, found by its type
    bool dub_ok, dub_off,
        dub_checked; // the field is known; it is left alone this session; the first write was read back through the game's getter
    bool dub_held, dub_screen_hook,
        dub_screen_on; // lowered from the 1 the game set; the Secret Event screen's open and close are redirected; it is open
    int dub_lowered, dub_raised;
    // voice actor names at every level (main thread)
    size_t off_cm_actor; // the manager's "voice actor names hidden" flag, found by its type
    bool names_ok, names_off,
        names_checked; // the field is known; it is left alone this session; the first write was read back through the game's getter
    bool names_held;
    int names_reads, names_cleared; // cleared from the 1 the game set; the count of row reads that 1 belongs to; times cleared
} LV = {.content = -1};

static const char *level_name(int lv) {
    return lv >= 2 ? "V3" : lv == 1 ? "V2" : "the game's own";
}

static int level_effective(void) { // the level the rows are restated to: the saved one, when this content has it
    int w = atomic_load(&LV.want), c = atomic_load(&LV.content);
    return w > 0 && c >= w ? w : 0;
}

// ---- apply the saved level when the game reads its local policy (any thread) ----
static void (*dmo_LV_Merge)(Il2CppObject *, Il2CppObject *, const MethodInfo *);
static void (*dmo_LV_Internal)(Il2CppObject *, void *, const MethodInfo *);
static void level_at_read(void); // further down: the catalog's answer and the voice selector, in time for this read

static void level_restate(Il2CppObject *row) {
    if (!row) return;
    static _Thread_local Il2CppObject *last; // MergeFrom(CodedInputStream) reads through InternalMergeFrom: one row, counted once
    bool again = row == last;
    last = row;
    if (!again) level_at_read();
    int lv = level_effective();
    if (!again) {
        atomic_fetch_add(&LV.reads, 1);
        atomic_store(&LV.last_level, lv);
    }
    if (lv <= 0) return;
    *(int32_t *)((char *)row + LV.off_res) = lv;
    if (lv >= 2) {
        *(int32_t *)((char *)row + LV.off_voice) = 1;
        *(int32_t *)((char *)row + LV.off_actor) = 1;
    }
    if (!again) atomic_fetch_add(&LV.restated, 1);
}

static void dmv_LV_Merge(Il2CppObject *self, Il2CppObject *input, const MethodInfo *mi) {
    dmo_LV_Merge(self, input, mi);
    level_restate(self);
}

static void dmv_LV_Internal(Il2CppObject *self, void *ctx, const MethodInfo *mi) {
    dmo_LV_Internal(self, ctx, mi);
    level_restate(self);
}

// Use the store bank when the chosen language has no usable variant. Common voices are selected
// by a pattern and a set of names, individual scenes by flags in VoiceVariantTable. Both loads and
// unloads consult the selector, so change it only when loading a level at the title screen.
typedef struct level_voice {
    char hash[48];
    uint32_t gen;
    int n;
    int n_novel;

    struct {
        int32_t id;
        bool kr;
    } novel[96]; // Secret Event banks that fall back: the costume, and whether Korean's or Japanese's

    bd2_voice_bank_t v[];
} level_voice_t;

static const char *level_lang_code(int lang) {
    return lang == 1 ? "" : lang == 2 ? "en" : lang == 3 ? "jp" : lang == 4 ? "tw" : lang == 5 ? "cn" : NULL;
} // Define_LanguageType: what the game's own name builder appends, in lower case

static const char *level_lang_name(const char *code) {
    return !code                 ? "unknown"
           : !code[0]            ? "Korean"
           : !strcmp(code, "jp") ? "Japanese"
           : !strcmp(code, "en") ? "English"
           : !strcmp(code, "tw") ? "Taiwanese"
           : !strcmp(code, "cn") ? "Chinese"
                                 : code;
}

static void level_voice_count(const level_voice_t *a, const char *code, int *chars, int *chars_fall, int *other, int *other_fall,
                              int *novel, int *novel_fall) {
    *chars = *chars_fall = *other = *other_fall = *novel = *novel_fall = 0;
    for (int i = 0; a && i < a->n; i++) {
        const bd2_voice_bank_t *b = &a->v[i];
        if (strcmp(b->lang, code)) continue;
        bool f = bd2_voice_falls(b);
        if (!strcmp(b->dir, "localvisualnovel")) {
            (*novel)++;
            if (f) (*novel_fall)++;
        } else if (!strncmp(b->name, "local_common_", 13) && strlen(b->name) == 19 && b->name[13] >= '0' && b->name[13] <= '9') {
            (*chars)++;
            if (f) (*chars_fall)++;
        } else {
            (*other)++;
            if (f) (*other_fall)++;
        }
    }
}

static void level_voice_publish(const bd2_voice_bank_t *v, int n, const char *hash, bool fresh) { // main thread
    if (n < 0) n = 0;
    level_voice_t *a = calloc(1, sizeof *a + (size_t)n * sizeof a->v[0]);
    if (!a) return;
    static uint32_t gen;
    a->gen = ++gen;
    a->n = n;
    snprintf(a->hash, sizeof a->hash, "%s", hash);
    if (n) memcpy(a->v, v, (size_t)n * sizeof a->v[0]);
    for (int i = 0; i < n; i++) {
        const bd2_voice_bank_t *b = &a->v[i];
        int id = 0;
        char tail;
        if (strcmp(b->dir, "localvisualnovel") || !bd2_voice_falls(b) || sscanf(b->name, "local_char%d%c", &id, &tail) != 1 ||
            id <= 0)
            continue;
        bool kr = !b->lang[0];
        if (!kr && strcmp(b->lang, "jp")) continue; // the voice row has a flag for these two languages
        if (a->n_novel < 96) {
            a->novel[a->n_novel].id = id;
            a->novel[a->n_novel].kr = kr;
            a->n_novel++;
        }
    }
    atomic_store(
        &LV.voice,
        a); // the list before stays allocated: a row read on another thread may still hold it (a few KB per content update)
    if (fresh) {
        static char memo[49152];
        size_t hl = (size_t)snprintf(memo, sizeof memo, "%s\n", hash);
        bd2_voice_format(a->v, a->n, memo + hl, sizeof memo - hl);
        bd2_db_meta_set("level_voice", memo);
    }
    if (!n) {
        LOG(HOOK, "level: voice: the catalog %.8s names no voice bank this build knows: the game's own choice of banks stays",
            hash);
        return;
    }
    static const char *const codes[] = {"", "jp", "en", "tw", "cn"};
    for (size_t l = 0; l < sizeof codes / sizeof codes[0]; l++) {
        int c, cf, o, of, nv, nf;
        level_voice_count(a, codes[l], &c, &cf, &o, &of, &nv, &nf);
        if (!c && !o && !nv) continue;
        if (!cf && !of && !nf)
            LOG(HOOK,
                "level: voice: %s sound: all %d bank(s) the catalog %.8s has are there at the level (%d character, %d other, %d Secret Event)%s",
                level_lang_name(codes[l]), c + o + nv, hash, c, o, nv, fresh ? "" : ", as checked before");
        else
            LOG(HOOK,
                "level: voice: %s sound: the level's bank is missing or mostly empty for %d of %d character bank(s), %d of %d other(s) and %d of %d Secret Event bank(s) (catalog %.8s%s): those fall back to the store's",
                level_lang_name(codes[l]), cf, c, of, o, nf, nv, hash, fresh ? "" : ", as checked before");
    }
}

// The game's own selector, read once (main thread): its pattern, the pattern's options and the named banks.
static bool level_sel_read(void) {
    if (LV.class_init) LV.class_init(LV.Sel); // the fields are set by the class's static constructor, which only makes objects
    Il2CppObject *rx = static_obj(LV.Sel_rx_f), *set = static_obj(LV.Sel_set_f);
    if (!rx || !set) {
        static bool said;
        if (!said) {
            said = true;
            LOGW(
                HOOK,
                "level: voice: the game's bank selector is not set up yet (pattern %p, named banks %p): asked again at the next read of the level",
                (void *)rx, (void *)set);
        }
        return false;
    }
    Il2CppClass *rk = il2cpp_object_get_class(rx);
    void *it = NULL;
    const MethodInfo *m;
    while ((m = il2cpp_class_get_methods(rk, &it)))
        if (m->name && !strcmp(m->name, ".ctor") && il2cpp_method_get_param_count(m) == 2 &&
            type_named(il2cpp_method_get_param(m, 0), "System.String") &&
            type_named(il2cpp_method_get_param(m, 1), "System.Text.RegularExpressions.RegexOptions"))
            LV.Rx_ctor = m;
    // this build of the game has neither Regex.ToString nor its Options getter: the pattern and the options are read from their fields
    FieldInfo *fp = il2cpp_class_get_field_from_name(rk, "pattern"), *fo = il2cpp_class_get_field_from_name(rk, "roptions");
    const MethodInfo *cnt = obj_method(set, "get_Count", 0), *cp = obj_method(set, "CopyTo", 1);
    if (!cp) cp = obj_method(set, "CopyTo", 2);
    const char *why = NULL;
    Il2CppString *ps = NULL;
    int32_t count = 0, opts = 0;
    if (!LV.Rx_ctor || !fp || !fo || !cnt || !cp || !obj_method(set, "Add", 1) || !obj_method(set, "Remove", 1))
        why = "a member of Regex or HashSet<string> is missing";
    else {
        il2cpp_field_get_value(rx, fp, &ps);
        il2cpp_field_get_value(rx, fo, &opts);
        if (!ps || il2cpp_string_length(ps) <= 0 || (size_t)il2cpp_string_length(ps) >= sizeof LV.sel_orig)
            why = "the pattern could not be read";
        else if ((count = unbox_i32(invoke(cnt, set, NULL, "HashSet.get_Count"))) < 0 || count > 8)
            why = "the set of named banks has an unexpected size";
    }
    if (!why) {
        il2str_to_utf8(ps, LV.sel_orig, sizeof LV.sel_orig);
        LV.sel_opts = opts;
        if (!strstr(LV.sel_orig, "\\d{6}") || strchr(LV.sel_orig, '?')) why = "the pattern has another shape than this build knows";
    }
    if (!why && count) {
        Il2CppString *e = il2cpp_string_new("");
        Il2CppArray *arr = e ? il2cpp_array_new(il2cpp_object_get_class((Il2CppObject *)e), (uintptr_t)count) : NULL;
        int32_t zero = 0;
        void *ca[2] = {arr, &zero};
        // CopyTo(array) and CopyTo(array, index) can share an argument list.
        if (!arr || !invoke_noexc(cp, set, ca, "HashSet.CopyTo")) why = "the named banks could not be read";
        for (int32_t i = 0; !why && i < count; i++) {
            Il2CppString *nm = (Il2CppString *)ARRAY_DATA(arr)[i];
            if (!nm || il2cpp_string_length(nm) <= 0 || (size_t)il2cpp_string_length(nm) >= sizeof LV.sel_names[0]) {
                why = "a named bank could not be read";
                break;
            }
            il2str_to_utf8(nm, LV.sel_names[LV.sel_n_names], sizeof LV.sel_names[0]);
            if (!strchr(LV.sel_names[LV.sel_n_names], '/') || strchr(LV.sel_names[LV.sel_n_names], '?')) {
                why = "a named bank has another shape than this build knows";
                break;
            }
            LV.sel_n_names++;
        }
    }
    if (why) {
        LV.sel_off = true;
        bd2_lock();
        bd2_state.level_voice_sel = false;
        bd2_unlock();
        LOGW(
            HOOK,
            "level: voice: the game's bank selector is left as it is this session (%s). A character whose bank of the level is empty is silent",
            why);
        return false;
    }
    snprintf(LV.sel_now, sizeof LV.sel_now, "%s", LV.sel_orig);
    LV.sel_read = true;
    char names[400];
    size_t k = 0;
    names[0] = 0;
    for (int i = 0; i < LV.sel_n_names && k + 70 < sizeof names; i++)
        k += (size_t)snprintf(names + k, sizeof names - k, i ? ", %s" : "%s", LV.sel_names[i]);
    LOG(HOOK, "level: voice: the game's bank selector as the game made it: pattern '%s' (options %d), %d named bank(s): %s",
        LV.sel_orig, LV.sel_opts, LV.sel_n_names, names);
    return true;
}

static void level_voice_apply(void) { // main thread: the selector for the sound language and the list of banks
    if (!LV.Sel || LV.sel_off || level_effective() < 2) return;
    level_voice_t *a = atomic_load(&LV.voice);
    if (!a) return;
    Il2CppObject *am = LV.AM_inst_f ? static_obj(LV.AM_inst_f) : NULL;
    if (!am || !LV.AM_get_Lang) return;
    Il2CppObject *bl = invoke(LV.AM_get_Lang, am, NULL, "AppManager.get_LanguageSound");
    if (!bl) return;
    int lang = unbox_i32(bl);
    if (lang <= 0 || (LV.sel_done && lang == LV.sel_lang && a->gen == LV.sel_gen))
        return; // 0: the game has not read its options yet
    const char *code = level_lang_code(lang);
    if (!code) {
        static int said = -1;
        if (said != lang) {
            said = lang;
            LOGW(HOOK, "level: voice: sound language %d is not one this build knows: the game's bank selector is left as it is",
                 lang);
        }
        return;
    }
    if (!LV.sel_read && !level_sel_read()) return;
    char want[sizeof LV.sel_now];
    int kept = bd2_voice_pattern(LV.sel_orig, a->v, a->n, code, want, sizeof want);
    const char *pat = kept >= 0 ? want : LV.sel_orig;
    if (strcmp(pat, LV.sel_now)) {
        Il2CppObject *cur = static_obj(LV.Sel_rx_f);
        Il2CppString *ps = il2cpp_string_new(pat);
        Il2CppObject *nrx = cur && ps ? il2cpp_object_new(il2cpp_object_get_class(cur)) : NULL;
        int32_t opts = LV.sel_opts;
        void *ca[2] = {ps, &opts};
        bool ok = nrx && invoke_noexc(LV.Rx_ctor, nrx, ca, "Regex..ctor");
        if (ok) {
            LV.set_static(LV.Sel_rx_f, nrx);
            ok = static_obj(LV.Sel_rx_f) == nrx;
        }
        if (!ok) {
            LV.sel_off = true;
            bd2_lock();
            bd2_state.level_voice_sel = false;
            bd2_unlock();
            LOGW(HOOK,
                 "level: voice: the pattern '%s' could not be put in place: the game's bank selector is left as it is this session",
                 pat);
            return;
        }
        snprintf(LV.sel_now, sizeof LV.sel_now, "%s", pat);
    }
    Il2CppObject *set = static_obj(LV.Sel_set_f);
    int named_out = 0;
    char outs[300];
    size_t ok_ = 0;
    outs[0] = 0;
    for (int i = 0; set && i < LV.sel_n_names; i++) {
        char low[sizeof LV.sel_names[0]];
        size_t l = 0;
        for (; LV.sel_names[i][l]; l++) low[l] = (char)tolower((unsigned char)LV.sel_names[i][l]);
        low[l] = 0;
        char *sl = strchr(low, '/');
        if (!sl) continue;
        *sl = 0;
        const bd2_voice_bank_t *b = bd2_voice_find(a->v, a->n, code, low, sl + 1);
        bool out = b && bd2_voice_falls(b);
        const MethodInfo *m = obj_method(set, out ? "Remove" : "Add", 1);
        Il2CppString *ns = il2cpp_string_new(LV.sel_names[i]);
        void *sa[1] = {ns};
        if (m && ns) invoke(m, set, sa, out ? "HashSet.Remove" : "HashSet.Add");
        if (out) {
            named_out++;
            if (ok_ + 70 < sizeof outs)
                ok_ += (size_t)snprintf(outs + ok_, sizeof outs - ok_, ok_ ? ", %s" : "%s", LV.sel_names[i]);
        }
    }
    int c, cf, o, of, nv, nf;
    level_voice_count(a, code, &c, &cf, &o, &of, &nv, &nf);
    bool first = !LV.sel_done;
    LV.sel_done = true;
    LV.sel_lang = lang;
    LV.sel_gen = a->gen;
    bd2_lock();
    bd2_state.level_voice_lang = lang;
    bd2_state.level_voice_chars = c;
    bd2_state.level_voice_chars_fall = cf;
    bd2_state.level_voice_named = LV.sel_n_names;
    bd2_state.level_voice_named_fall = named_out;
    bd2_state.level_voice_novel = nv;
    bd2_state.level_voice_novel_fall = nf;
    bd2_unlock();
    if (kept < 0 && !named_out)
        LOG(HOOK,
            "level: voice: %s sound: every bank of the level is there, the game's bank selector %s (pattern '%s', %d named bank(s))",
            level_lang_name(code), first ? "stays as the game made it" : "is as the game made it again", LV.sel_now,
            LV.sel_n_names);
    else
        LOG(HOOK,
            "level: voice: %s sound: the game's bank selector takes the level's bank for %d of %d character(s) (pattern '%s') and %d of %d named bank(s)%s%s. Every other bank is the store's. It applies when the game next loads its voice banks, at the title screen",
            level_lang_name(code), kept < 0 ? c : kept, c, LV.sel_now, LV.sel_n_names - named_out, LV.sel_n_names,
            named_out ? "; taken out: " : "", outs);
}

// A voice row, right after the game read it (any thread): a costume whose Secret Event bank of the level is not there
// loses that sound language's flag, so the game builds the store bank's address.
static void (*dmo_LVV_Merge)(Il2CppObject *, Il2CppObject *, const MethodInfo *);
static void (*dmo_LVV_Internal)(Il2CppObject *, void *, const MethodInfo *);

static bool level_voice_first(int32_t id, bool kr) { // once per costume and language a session, for the log
    static _Atomic uint64_t seen[32];
    uint64_t key = ((uint64_t)(uint32_t)id << 1) | (kr ? 1u : 0u) | (1ull << 40);
    for (int i = 0; i < 32; i++) {
        uint64_t v = atomic_load(&seen[i]);
        if (v == key) return false;
        if (!v) {
            if (atomic_compare_exchange_strong(&seen[i], &v, key)) return true;
            if (v == key) return false;
        }
    }
    return false;
}

static void level_voice_row(Il2CppObject *row) {
    if (!row) return;
    static _Thread_local Il2CppObject *last;
    bool again = row == last;
    last = row;
    if (!again) atomic_fetch_add(&LV.vr_reads, 1);
    level_voice_t *a = atomic_load(&LV.voice);
    if (!a || !a->n_novel || *(int32_t *)((char *)row + LV.off_vr_type) != 1 /* a costume design */) return;
    int32_t id = *(int32_t *)((char *)row + LV.off_vr_id);
    for (int i = 0; i < a->n_novel; i++) {
        if (a->novel[i].id != id) continue;
        size_t off = a->novel[i].kr ? LV.off_vr_kr : LV.off_vr_jp;
        int32_t *flag = (int32_t *)((char *)row + off);
        if (*flag != 1) continue;
        *flag = 0;
        atomic_fetch_add(&LV.vr_cleared, 1);
        if (level_voice_first(id, a->novel[i].kr))
            LOG(HOOK,
                "level: voice: costume %06d: its Secret Event bank of the level is missing or mostly empty for %s sound: the voice row is read without that language's flag, the game takes the store bank (its title call too)",
                id, a->novel[i].kr ? "Korean" : "Japanese");
    }
}

static void dmv_LVV_Merge(Il2CppObject *self, Il2CppObject *input, const MethodInfo *mi) {
    dmo_LVV_Merge(self, input, mi);
    level_voice_row(self);
}

static void dmv_LVV_Internal(Il2CppObject *self, void *ctx, const MethodInfo *mi) {
    dmo_LVV_Internal(self, ctx, mi);
    level_voice_row(self);
}

// The selector, by shape: a small class with a static Regex field, a static HashSet<string> field and a static method
// `string f(string, string, out bool)`. NULL unless exactly one class has it. Runs no game code.
static Il2CppClass *level_find_selector(const Il2CppImage *game, FieldInfo **rx_out, FieldInfo **set_out, int *hits) {
    *hits = 0;
    *rx_out = *set_out = NULL;
    if (!il2cpp_image_get_class_count || !il2cpp_image_get_class || !il2cpp_method_get_return_type || !il2cpp_method_get_flags ||
        !il2cpp_class_get_fields || !il2cpp_field_get_type || !il2cpp_class_from_type)
        return NULL;
    size_t n = il2cpp_image_get_class_count(game);
    Il2CppClass *found = NULL;
    for (size_t i = 0; i < n; i++) {
        Il2CppClass *k = (Il2CppClass *)il2cpp_image_get_class(game, i);
        if (!k) continue;
        void *it = NULL;
        const MethodInfo *m, *cand[4];
        int nm = 0, nc = 0;
        while (nm <= 16 && (m = il2cpp_class_get_methods(k, &it))) {
            nm++;
            uint32_t ifl = 0;
            if (nc < 4 && il2cpp_method_get_param_count(m) == 3 && (il2cpp_method_get_flags(m, &ifl) & 0x10)) cand[nc++] = m;
        }
        if (nm > 16 || !nc) continue;
        bool shape = false;
        for (int c = 0; c < nc && !shape; c++) {
            if (!type_named(il2cpp_method_get_return_type(cand[c]), "System.String") ||
                !type_named(il2cpp_method_get_param(cand[c], 0), "System.String") ||
                !type_named(il2cpp_method_get_param(cand[c], 1), "System.String"))
                continue;
            char *tn = il2cpp_type_get_name(il2cpp_method_get_param(cand[c], 2));
            shape = tn && !strncmp(tn, "System.Boolean", 14);
            if (tn && il2cpp_free) il2cpp_free(tn);
        }
        if (!shape) continue;
        FieldInfo *f, *frx = NULL, *fset = NULL;
        void *fit = NULL;
        while ((f = il2cpp_class_get_fields(k, &fit))) {
            if (il2cpp_field_get_flags && !(il2cpp_field_get_flags(f) & 0x10)) continue; // the static ones
            const void *t = il2cpp_field_get_type(f);
            const char *cn = type_class_name(t);
            if (!cn) continue;
            if (!strcmp(cn, "Regex") && type_named(t, "System.Text.RegularExpressions.Regex"))
                frx = f;
            else if (!strcmp(cn, "HashSet`1")) {
                const MethodInfo *mc = il2cpp_class_get_method_from_name(il2cpp_class_from_type(t), "Contains", 1);
                if (mc && type_named(il2cpp_method_get_param(mc, 0), "System.String")) fset = f;
            }
        }
        if (!frx || !fset) continue;
        if (!found) {
            found = k;
            *rx_out = frx;
            *set_out = fset;
        }
        (*hits)++;
    }
    return *hits == 1 ? found : NULL;
}

static void level_voice_install(const Il2CppImage *game) { // main thread, from level_install; the level works without it
    bd2_lock();
    bd2_state.level_voice_lang = -1;
    bd2_unlock();
    LV.AM_get_Lang = LV.AM ? il2cpp_class_get_method_from_name(LV.AM, "get_LanguageSound", 0) : NULL;
    LV.set_static = (void (*)(FieldInfo *, void *))dlsym(RTLD_DEFAULT, "il2cpp_field_static_set_value");
    LV.class_init = (void (*)(Il2CppClass *))dlsym(RTLD_DEFAULT, "il2cpp_runtime_class_init");
    int hits = 0;
    Il2CppClass *sel = level_find_selector(game, &LV.Sel_rx_f, &LV.Sel_set_f, &hits);
    if (!sel || !LV.AM_get_Lang || !LV.AM_inst_f || !LV.set_static || !il2cpp_field_static_get_value) {
        LOGW(
            HOOK,
            "level: voice: the game's bank selector was not identified (%s; %d candidate class(es)). The game's own choice of banks stays: a character whose bank of the level is empty is silent",
            !sel                               ? "no single class of its shape"
            : !LV.AM_get_Lang || !LV.AM_inst_f ? "the sound language cannot be asked"
                                               : "a static field cannot be written in this build",
            hits);
    } else {
        LV.Sel = sel;
        bd2_lock();
        bd2_state.level_voice_sel = true;
        bd2_unlock();
        LOG(HOOK, "level: voice: the game's bank selector is class %s (static fields: pattern at 0x%zx, named banks at 0x%zx)",
            il2cpp_class_get_name(sel), il2cpp_field_get_offset(LV.Sel_rx_f), il2cpp_field_get_offset(LV.Sel_set_f));
    }
    LV.VRow = il2cpp_class_from_name(game, "Proto.Design.common", "VoiceVariantTable");
    LV.off_vr_type = LV.VRow ? field_off(LV.VRow, "type_") : 0;
    LV.off_vr_id = LV.VRow ? field_off(LV.VRow, "typeId_") : 0;
    LV.off_vr_jp = LV.VRow ? field_off(LV.VRow, "voiceJp_") : 0;
    LV.off_vr_kr = LV.VRow ? field_off(LV.VRow, "voiceKr_") : 0;
    if (!LV.VRow || !LV.off_vr_type || !LV.off_vr_id || !LV.off_vr_jp || !LV.off_vr_kr) {
        LOGW(HOOK,
             "level: voice: the voice row was not identified (%s). A Secret Event whose bank of the level is empty stays silent",
             !LV.VRow ? "no VoiceVariantTable" : "a field is missing (type_, typeId_, voiceJp_, voiceKr_)");
        hook_failed(BD2_HOOK_LEVEL_VOICE, BD2_RC_NOT_FOUND);
        return;
    }
    LV.vr_entries = patch_row_read(LV.VRow, (void *)dmv_LVV_Merge, (void **)&dmo_LVV_Merge, (void *)dmv_LVV_Internal,
                                   (void **)&dmo_LVV_Internal, BD2_HOOK_LEVEL_VOICE);
    if (!LV.vr_entries) {
        LOGW(
            HOOK,
            "level: voice: the voice row's read could not be redirected. A Secret Event whose bank of the level is empty stays silent");
        return;
    }
    bd2_lock();
    bd2_state.level_voice_rows = true;
    bd2_unlock();
    LOG(HOOK,
        "level: voice: the voice row's read redirected in %d vtable entr%s (fields type 0x%zx, typeId 0x%zx, voiceJp 0x%zx, voiceKr 0x%zx)",
        LV.vr_entries, LV.vr_entries == 1 ? "y" : "ies", LV.off_vr_type, LV.off_vr_id, LV.off_vr_jp, LV.off_vr_kr);
}

// ---- what this game content has: "_v2.prefab" / "_v3.prefab" keys and the voice banks in the Addressables catalog ----
// A level whose prefabs the content lacks is never set: the game would ask for assets that do not exist. The answers
// are kept in manager.db beside the catalog's hash (`level_content`, `level_voice`), so the 60 MB catalog is read once
// per content update (about 0.1 s for both).
typedef struct {
    bool ok;
    int n2, n3, nv;
    bd2_voice_bank_t v[BD2_VOICE_BANKS_MAX];
} level_scan_t;

static void level_cat_done_main(void *ctx) { // main thread; frees the scan
    level_scan_t *sc = ctx;
    bool ok = sc && sc->ok;
    int n2 = ok ? sc->n2 : 0, n3 = ok ? sc->n3 : 0;
    int highest = !ok ? 0 : n3 > 0 ? 2 : n2 > 0 ? 1 : 0;
    atomic_store(&LV.content, highest);
    atomic_store(&LV.scanning, false);
    if (!ok) {
        LOGW(
            HOOK,
            "level: the catalog could not be read (Documents/com.unity.addressables/catalog_alpha.json): no level above the game's own is set");
        free(sc);
        return;
    }
    char memo[96];
    snprintf(memo, sizeof memo, "%s|%d|%d", LV.cat_hash, n2, n3);
    bd2_db_meta_set("level_content", memo);
    LOG(HOOK, "level: this game content has %d prefab key(s) of V2 and %d of V3 (catalog %.8s): highest level %s", n2, n3,
        LV.cat_hash, highest ? level_name(highest) : "none above the store versions'");
    if (sc->nv < 0)
        LOGW(HOOK, "level: voice: the catalog's voice banks could not be read (its format is not the one this build knows)");
    level_voice_publish(sc->v, sc->nv, LV.cat_hash,
                        true); // an unread catalog is kept as an empty list: not read again at every start
    free(sc);
}

static level_scan_t *level_cat_scan(void) { // any thread: the counts and the voice banks, for level_cat_done_main
    level_scan_t *sc = calloc(1, sizeof *sc);
    if (!sc) return NULL;
    char path[1300];
    snprintf(path, sizeof path, "%s/com.unity.addressables/catalog_alpha.json", bd2ml_base_dir());
    sc->ok = bd2_level_scan_catalog(path, &sc->n2, &sc->n3);
    sc->nv = sc->ok ? bd2_voice_scan_catalog(path, sc->v, BD2_VOICE_BANKS_MAX) : -1;
    return sc;
}

static void level_cat_worker(void *unused) {
    (void)unused;
    dispatch_async_f(dispatch_get_main_queue(), level_cat_scan(), level_cat_done_main);
}

// Main thread. From the tick: every 5 s, the work only when the catalog changed. From the install and from a read of
// the level (`now`): at once, and without an answer kept for this catalog the scan runs here, so the read already has
// it (about 0.1 s, once per content update).
static void level_content_check(bool now) {
    uint64_t t = rc_now_ms();
    if ((!now && t < LV.next_cat) || atomic_load(&LV.scanning)) return;
    LV.next_cat = t + 5000;
    char hash[48];
    chr_read_hash(hash, sizeof hash);
    if (!hash[0]) { // no catalog yet (a first start, before the game's download)
        if (LV.cat_hash[0] || atomic_load(&LV.content) < 0) {
            LV.cat_hash[0] = 0;
            atomic_store(&LV.content, 0);
            LOG(HOOK, "level: the game has no catalog yet: no level above its own is set until its content is downloaded");
        }
        return;
    }
    if (!strcmp(hash, LV.cat_hash) && atomic_load(&LV.content) >= 0) return;
    snprintf(LV.cat_hash, sizeof LV.cat_hash, "%s", hash);
    char memo[96];
    int n2 = 0, n3 = 0;
    size_t hl = strlen(hash);
    bool have_level = false, have_voice = false;
    if (bd2_db_meta_get("level_content", memo, sizeof memo) && !strncmp(memo, hash, hl) &&
        sscanf(memo + hl, "|%d|%d", &n2, &n3) == 2) {
        int highest = n3 > 0 ? 2 : n2 > 0 ? 1 : 0;
        atomic_store(&LV.content, highest);
        have_level = true;
        LOG(HOOK,
            "level: this game content has %d prefab key(s) of V2 and %d of V3 (catalog %.8s, as checked before): highest level %s",
            n2, n3, hash, highest ? level_name(highest) : "none above the store versions'");
    }
    static char vm[49152];
    if (have_level && bd2_db_meta_get("level_voice", vm, sizeof vm) && !strncmp(vm, hash, hl) && vm[hl] == '\n') {
        bd2_voice_bank_t *v = calloc(BD2_VOICE_BANKS_MAX, sizeof *v);
        if (v) {
            level_voice_publish(v, bd2_voice_parse(vm + hl + 1, v, BD2_VOICE_BANKS_MAX), hash, false);
            free(v);
            have_voice = true;
        }
    }
    if (have_level && have_voice) return;
    atomic_store(&LV.scanning, true); // an earlier answer stays in force until the new one is in
    if (now) {
        level_cat_done_main(level_cat_scan());
        return;
    }
    dispatch_async_f(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), NULL, level_cat_worker);
}

// A read of the level (any thread, from the row redirect): once per read, whose rows come together. On the main thread
// the catalog's answer is brought up to date and the voice selector set before the game goes on to load its banks.
static void level_voice_main(void *unused) {
    (void)unused;
    LV.dub_screen_on = false; /* the title screen: no Secret Event is open */
    level_content_check(true);
    level_voice_apply();
}

static void level_at_read(void) {
    static _Atomic uint64_t next;
    uint64_t t = rc_now_ms(), nx = atomic_load(&next);
    if (t < nx || !atomic_compare_exchange_strong(&next, &nx, t + 2000)) return;
    if (pthread_main_np()) {
        atomic_store(&LV.read_thread, 1);
        level_voice_main(NULL);
    } else {
        atomic_store(&LV.read_thread, 2);
        dispatch_async_f(dispatch_get_main_queue(), NULL, level_voice_main);
    }
}

// ---- the saved level ----
// Pending: the game has read its level (a row was read) and runs with another one (`res`) than the saved level would give
// it. With the game's own level saved, that is the case while the last read was still a restated one. Any thread.
static bool level_pending_now(int res) {
    int eff = level_effective();
    return atomic_load(&LV.reads) > 0 && res >= 0 && (eff > 0 ? res != eff : atomic_load(&LV.last_level) > 0);
}

void bd2_level_reload(void) { // any thread
    bool show = bd2_actor_names_from_db();
    int lv = bd2_level_from_db(), was = atomic_exchange(&LV.want, lv);
    bd2_lock();
    bd2_state.actor_show = show;
    bd2_state.level_saved = lv;
    bd2_state.level_pending = level_pending_now(bd2_state.level_running);
    bd2_unlock();
    static atomic_bool first = true;
    if (atomic_exchange(&first, false))
        LOG(HOOK, "level: saved level %s", level_name(lv));
    else if (was != lv)
        LOG(HOOK,
            "level: saved level %s (was %s). It applies when the game next reads its level: the next start or return to the title screen",
            level_name(lv), level_name(was));
}

static Il2CppObject *level_manager(void) {
    return LV.CM_inst_f ? static_obj(LV.CM_inst_f) : NULL;
} // the game's instance, never created from here

static int level_running(Il2CppObject *cm) {
    return cm && LV.CM_get_Res ? unbox_i32(invoke(LV.CM_get_Res, cm, NULL, "CensorshipManager.get_ResourceVersion")) : -1;
}

bool bd2_level_return(void) { // any thread: done by the next frame, inside the game's own frame
    bool can;
    bd2_lock();
    can = bd2_state.level_can_return;
    bd2_unlock();
    if (!can) {
        LOGW(HOOK, "level: return to the title screen asked, but the game's restart is not available");
        return false;
    }
    atomic_store(&LV.return_req, true);
    return true;
}

// Voice version 1 chooses the variant banks but silences ordinary dialogue. Once the title screen
// has loaded the banks and saved their postfix, use version 0 for dialogue and restore 1 inside
// SpineInteractionUI. A scene bank requested outside that screen will use the store version.
static void (*dmo_LD_Enable)(Il2CppObject *, const MethodInfo *);
static void (*dmo_LD_Disable)(Il2CppObject *, const MethodInfo *);

static void level_dub_apply(int why) { // main thread. why: 0 a frame, 1 the Secret Event screen opens, 2 it closed
    if (!LV.dub_ok || LV.dub_off) return;
    if (atomic_load(&LV.last_level) < 2) {
        LV.dub_held = false;
        return;
    } // the game's own level or the second: the voice version is as the game set it
    Il2CppObject *cm = level_manager();
    if (!cm) return;
    int32_t *pv = (int32_t *)((char *)cm + LV.off_cm_voice), was = *pv;
    int to = bd2_voice_version_now(was, LV.dub_held, LV.dub_screen_on);
    if (to < 0) return; // `was` is 0 or 1 here: the write changes its lowest byte only
    if (!LV.dub_checked) {
        int g0 = unbox_i32(invoke(LV.CM_get_Voice, cm, NULL, "CensorshipManager.get_VoiceVersion")), g1 = -1;
        bool ok = g0 == was;
        if (ok) {
            *pv = to;
            g1 = unbox_i32(invoke(LV.CM_get_Voice, cm, NULL, "CensorshipManager.get_VoiceVersion"));
            ok = g1 == to;
            if (!ok) *pv = was;
        }
        if (!ok) {
            LV.dub_off = true;
            bd2_lock();
            bd2_state.level_dub_off = true;
            bd2_unlock();
            LOGW(
                HOOK,
                "level: voice: the manager's voice version is not the field at 0x%zx as this build reads it (the field held %d, the game's getter answered %d before a write and %d after one): it is left alone this session. The story's and dialogues's dubbing stays silent at the third level",
                LV.off_cm_voice, was, g0, g1);
            return;
        }
        LV.dub_checked = true;
    } else
        *pv = to;
    static int said; // the screen's lines: the first twelve of a session, the counts are in Status
    if (to == 1) {
        LV.dub_raised++;
        if (said < 12)
            LOG(HOOK,
                "level: voice: the Secret Event screen is open: the manager's voice version reads 1 while it is (its voice asks for it)%s",
                ++said == 12 ? ". Further opens and closes are counted in Status only" : "");
    } else if (why == 2) {
        LV.dub_lowered++;
        if (said < 12)
            LOG(HOOK, "level: voice: the Secret Event screen closed: the manager's voice version reads 0 again%s",
                ++said == 12 ? ". Further opens and closes are counted in Status only" : "");
    } else {
        LV.dub_held = true;
        LV.dub_lowered++;
        LOG(HOOK,
            "level: voice: the game chose its voice banks with voice version 1. The manager's voice version reads 0 from here on, the store's: story and dialogue audio plays. %s",
            LV.dub_screen_hook ? "It reads 1 while the Secret Event screen is open"
                               : "The Secret Event screen's open and close are not redirected: its Japanese voice is silent");
    }
}

static void dmv_LD_Enable(Il2CppObject *self, const MethodInfo *mi) {
#ifdef BD2_EXT
    ext_level_screen(self);
#endif
    LV.dub_screen_on = true;
    level_dub_apply(1);
    if (dmo_LD_Enable) dmo_LD_Enable(self, mi);
}

static void dmv_LD_Disable(Il2CppObject *self, const MethodInfo *mi) {
    if (dmo_LD_Disable) dmo_LD_Disable(self, mi);
    LV.dub_screen_on = false;
    level_dub_apply(2);
#ifdef BD2_EXT
    ext_level_screen(NULL);
#endif
}

static void level_watch_screen(const Il2CppImage *game) {
    const char *label_e = "SpineInteractionUI.OnEnable", *label_d = "SpineInteractionUI.OnDisable";
    Il2CppClass *sk = il2cpp_class_from_name(game, "", "SpineInteractionUI");
    const MethodInfo *en = sk ? il2cpp_class_get_method_from_name(sk, "OnEnable", 0) : NULL,
                     *di = sk ? il2cpp_class_get_method_from_name(sk, "OnDisable", 0) : NULL;
    if (en && (en->klass != sk || !en->methodPointer)) en = NULL; // the screen's own, not a parent's
    if (di && (di->klass != sk || !di->methodPointer)) di = NULL;
    if (!en || !di) {
        hook_failed(BD2_HOOK_LEVEL_SCREEN, BD2_RC_NOT_FOUND);
        LOGW(HOOK,
             "Secret Event: the screen's open and close were not identified (%s). Its Japanese voice is silent at the third level",
             !sk   ? "no class SpineInteractionUI"
             : !en ? "it has no OnEnable of its own"
                   : "it has no OnDisable of its own");
    } else if (layout_gate(label_e, BD2_HOOK_LEVEL_SCREEN)) {
        int a = patch_vslot_all(sk, en, (void *)dmv_LD_Enable, (void **)&dmo_LD_Enable, label_e,
                                BD2_HOOK_LEVEL_SCREEN); // before the record: it compares with the record's pointer
        int b = patch_vslot_all(sk, di, (void *)dmv_LD_Disable, (void **)&dmo_LD_Disable, label_d, BD2_HOOK_LEVEL_SCREEN);
        bool e = patch_method(en, (void *)dmv_LD_Enable, (void **)&dmo_LD_Enable, label_e,
                              BD2_HOOK_LEVEL_SCREEN); // Unity calls a message through its record
        bool d = patch_method(di, (void *)dmv_LD_Disable, (void **)&dmo_LD_Disable, label_d, BD2_HOOK_LEVEL_SCREEN);
        LV.dub_screen_hook = e && d;
        LOG(HOOK,
            "Secret Event: the screen's open and close are redirected (the records of OnEnable and OnDisable, and %d + %d vtable entr%s)",
            a, b, a + b == 1 ? "y" : "ies");
    }
}

static void level_dub_install(const Il2CppImage *game) { // main thread, from level_install; the level works without it
    const void *vt = LV.CM_get_Voice && il2cpp_method_get_return_type ? il2cpp_method_get_return_type(LV.CM_get_Voice) : NULL;
    char *vn = vt ? il2cpp_type_get_name(vt) : NULL;
    int n = 0;
    size_t off = 0;
    if (vn && il2cpp_class_get_fields && il2cpp_field_get_type && il2cpp_field_get_flags) {
        void *it = NULL;
        FieldInfo *f;
        while ((f = il2cpp_class_get_fields(LV.CM, &it))) {
            if (il2cpp_field_get_flags(f) & 0x10) continue; // a static one
            char *tn = il2cpp_type_get_name(il2cpp_field_get_type(f));
            bool same = tn && !strcmp(tn, vn);
            if (tn && il2cpp_free) il2cpp_free(tn);
            if (same) {
                off = il2cpp_field_get_offset(f);
                n++;
            }
        }
    }
    bool plain = vn && strncmp(vn, "System.", 7); // an enum of the game's, not a number type other fields may share
    if (vn && il2cpp_free) il2cpp_free(vn);
    if (n != 1 || !plain || off < 0x10 || off > 0x400) {
        LOGW(
            HOOK,
            "level: voice: the manager's voice version field was not identified (%d field(s) of the voice getter's type%s). It is left alone: story and dialogue audio stays silent at the third level",
            n, !LV.CM_get_Voice ? ", no getter" : "");
        return;
    }
    LV.off_cm_voice = off;
    LV.dub_ok = true;
    bd2_lock();
    bd2_state.level_dub = true;
    bd2_state.level_dub_screen_hook = LV.dub_screen_hook;
    bd2_unlock();
    LOG(HOOK,
        "level: voice: the manager's voice version is the field at 0x%zx. At the third level it reads the store's once the banks are chosen, so story and dialogue audio plays",
        off);
}

// The flag hides credits on older clients and selects variant credits from 2.42 onwards.
// Each title-screen read replaces the flag. Restore it only if we cleared it since that read.
static void level_names_apply(void) { // ~1 Hz, from the level's tick, before it reads the flag
    if (!LV.names_ok || LV.names_off) return;
    bd2_lock();
    bool show = bd2_state.actor_show;
    bd2_unlock();
    int reads = atomic_load(&LV.reads);
    if (reads != LV.names_reads) {
        LV.names_reads = reads;
        LV.names_held = false;
    } // the game read its level again
    if (!show && !LV.names_held) return;
    Il2CppObject *cm = level_manager();
    if (!cm) return;
    uint8_t *pf = (uint8_t *)cm + LV.off_cm_actor;
    int was = *pf;
    int to = bd2_actor_names_now(was, LV.names_held, show);
    if (to < 0) return;
    if (!LV.names_checked) {
        int g0 = unbox_bool(invoke(LV.CM_get_Actor, cm, NULL, "CensorshipManager.get_IsVoiceActorNameTextDisable")) ? 1 : 0,
            g1 = -1;
        bool ok = g0 == was;
        if (ok) {
            *pf = (uint8_t)to;
            g1 = unbox_bool(invoke(LV.CM_get_Actor, cm, NULL, "CensorshipManager.get_IsVoiceActorNameTextDisable")) ? 1 : 0;
            ok = g1 == to;
            if (!ok) *pf = (uint8_t)was;
        }
        if (!ok) {
            LV.names_off = true;
            bd2_lock();
            bd2_state.actor_off = true;
            bd2_unlock();
            LOGW(
                HOOK,
                "level: voice actor names: the manager's flag is not the field at 0x%zx as this build reads it (the field held %d, the game's getter answered %d before a write and %d after one): it is left alone this session. The names stay as the game's level has them",
                LV.off_cm_actor, was, g0, g1);
            return;
        }
        LV.names_checked = true;
    } else
        *pf = (uint8_t)to;
    if (to == 0) {
        LV.names_held = true;
        LV.names_cleared++;
        LOG(HOOK, "level: showing the usual voice credits");
    } else {
        LV.names_held = false;
        LOG(HOOK, "level: restored the game's voice credits");
    }
}

static void level_names_install(void) { // main thread, from level_install; the level works without it
    const void *bt = LV.CM_get_Actor && il2cpp_method_get_return_type ? il2cpp_method_get_return_type(LV.CM_get_Actor) : NULL;
    char *bn = bt ? il2cpp_type_get_name(bt) : NULL;
    int n = 0;
    size_t off = 0;
    if (bn && il2cpp_class_get_fields && il2cpp_field_get_type && il2cpp_field_get_flags) {
        void *it = NULL;
        FieldInfo *f;
        while ((f = il2cpp_class_get_fields(LV.CM, &it))) {
            if (il2cpp_field_get_flags(f) & 0x10) continue; // a static one
            char *tn = il2cpp_type_get_name(il2cpp_field_get_type(f));
            bool same = tn && !strcmp(tn, bn);
            if (tn && il2cpp_free) il2cpp_free(tn);
            if (same) {
                off = il2cpp_field_get_offset(f);
                n++;
            }
        }
    }
    bool is_bool = bn && !strcmp(bn, "System.Boolean");
    if (bn && il2cpp_free) il2cpp_free(bn);
    if (n != 1 || !is_bool || off < 0x10 || off > 0x400) {
        LOGW(
            HOOK,
            "level: voice actor names: the manager's flag was not identified (%d field(s) of the getter's type%s). The override voice_actor_names does nothing in this game version",
            n,
            !LV.CM_get_Actor ? ", no getter"
            : !is_bool       ? ", which is not a bool"
                             : "");
        return;
    }
    LV.off_cm_actor = off;
    LV.names_ok = true;
    bd2_lock();
    bd2_state.actor_ok = true;
    bd2_unlock();
    LOG(HOOK, "level: voice actor names flag at 0x%zx", off);
}

static void level_frame(void) { // every frame, main thread
    level_dub_apply(0);
    if (!atomic_load(&LV.return_req) || !atomic_exchange(&LV.return_req, false)) return;
    Il2CppObject *am = LV.AM_inst_f ? static_obj(LV.AM_inst_f) : NULL;
    if (!am || !LV.AM_Restart) {
        LOGW(HOOK, "level: return to the title screen not done (the game's app manager is not up)");
        return;
    }
    LOG(HOOK, "level: return to the title screen asked from the manager (AppManager.AppReStart, the game's own restart)");
    invoke(LV.AM_Restart, am, NULL, "AppManager.AppReStart");
}

static void level_tick(void) { // ~1 Hz, main thread: what the game runs with, for Status and the manager's page
    if (!LV.resolved) return;
    static uint64_t next;
    uint64_t now = rc_now_ms();
    if (now < next) return;
    next = now + 1000;
    level_content_check(false);
    if (!LV.sel_done) level_voice_apply(); // once before the game's first load of its banks; after that only at a read of the level
    Il2CppObject *cm = level_manager();
    int res = level_running(cm);
    int voice = cm && LV.CM_get_Voice ? unbox_i32(invoke(LV.CM_get_Voice, cm, NULL, "CensorshipManager.get_VoiceVersion")) : -1;
    int voice_now = voice;
    if (LV.dub_held && voice == 0) voice = 1; // lowered after the banks were chosen: the game set the 1, and the banks are the 1's
    level_names_apply();
    int actor = cm && LV.CM_get_Actor
                    ? (unbox_bool(invoke(LV.CM_get_Actor, cm, NULL, "CensorshipManager.get_IsVoiceActorNameTextDisable")) ? 1 : 0)
                    : -1;
    int actor_now = actor;
    if (LV.names_held && actor == 0) actor = 1; // cleared by the override: the game set the 1
    int want = atomic_load(&LV.want), content = atomic_load(&LV.content);
    int reads = atomic_load(&LV.reads), restated = atomic_load(&LV.restated), last = atomic_load(&LV.last_level);
    bool pending = level_pending_now(res);
    bool can_return = LV.AM_Restart && LV.AM_inst_f && static_obj(LV.AM_inst_f) != NULL;
    bd2_lock();
    bd2_state.level_running = res;
    bd2_state.level_voice = voice;
    bd2_state.level_actor = actor;
    bd2_state.level_highest = content;
    bd2_state.level_reads = reads;
    bd2_state.level_restated = restated;
    bd2_state.level_pending = pending;
    bd2_state.level_can_return = can_return;
    bd2_state.level_alias = LV.alias_names;
    bd2_state.level_voice_set = LV.sel_done;
    bd2_state.level_voice_reads = atomic_load(&LV.vr_reads);
    bd2_state.level_voice_cleared = atomic_load(&LV.vr_cleared);
    bd2_state.level_read_thread = atomic_load(&LV.read_thread);
    bd2_state.actor_now = actor_now;
    bd2_state.actor_held = LV.names_held;
    bd2_state.actor_cleared = LV.names_cleared;
    bd2_state.level_voice_now = voice_now;
    bd2_state.level_dub_held = LV.dub_held;
    bd2_state.level_dub_screen = LV.dub_screen_on;
    bd2_state.level_dub_lowered = LV.dub_lowered;
    bd2_state.level_dub_raised = LV.dub_raised;
    bd2_unlock();
    static int l_reads = 0, l_res = -2, l_voice = -2, l_actor = -2;
    static bool l_pending;
    if (reads != l_reads) {
        if (last > 0)
            LOG(HOOK, "level: the game read %d policy row(s) (%d so far), restated to %s%s", reads - l_reads, reads,
                level_name(last),
                last >= 2 ? " with the Original Client's voice version and voice actor column" : ", voice as the row has it");
        else if (want > 0)
            LOGW(HOOK, "level: the game read %d policy row(s) (%d so far) and they were left as they are: %s", reads - l_reads,
                 reads,
                 content < 0 ? "the check of the game's content had not finished, the saved level applies at the next start"
                             : "this game content does not have the saved level");
        else
            LOG(HOOK, "level: the game read %d policy row(s) (%d so far), left as they are", reads - l_reads, reads);
        l_reads = reads;
    }
    if (res != l_res || voice != l_voice || actor != l_actor) {
        if (res >= 0)
            LOG(HOOK, "level: art %d (%s), voice %d, voice actor names %s, saved level %s", res,
                res == 0   ? "the store versions'"
                : res == 1 ? "V2"
                : res == 2 ? "V3"
                           : "unknown to this build",
                voice, actor > 0 ? bd2_state.level_names_variant ? "the variant's" : "hidden" : "shown", level_name(want));
        l_res = res;
        l_voice = voice;
        l_actor = actor;
    }
    static int l_thread;
    int th = atomic_load(&LV.read_thread);
    if (th != l_thread) {
        l_thread = th;
        if (th == 2)
            LOGW(
                HOOK,
                "level: the game read its level on another thread than the main one: the voice selector is set from the main queue, which may be after the banks of this visit of the title screen were chosen");
    }
    if (pending != l_pending) {
        l_pending = pending;
        if (pending)
            LOG(HOOK,
                "level: saved level %s is not what the game runs with (%d): it applies at the next start or return to the title screen",
                level_name(want), res);
    }
}

// ---- mods: a mod's animations also answer to the level's names (main thread) ----
static bool str_ends(Il2CppString *s, const char *suf) {
    size_t sl = strlen(suf);
    int32_t n = s ? il2cpp_string_length(s) : 0;
    if ((size_t)n < sl) return false;
    const uint16_t *c = il2cpp_string_chars(s) + (n - (int32_t)sl);
    for (size_t i = 0; i < sl; i++)
        if (c[i] != (uint16_t)(unsigned char)suf[i]) return false;
    return true;
}

static bool str_is_plus(Il2CppString *s, Il2CppString *base, const char *suf) { // s == base + suf
    size_t sl = strlen(suf);
    int32_t n = s ? il2cpp_string_length(s) : 0, bn = base ? il2cpp_string_length(base) : 0;
    if (!s || !base || (size_t)n != (size_t)bn + sl) return false;
    return !memcmp(il2cpp_string_chars(s), il2cpp_string_chars(base), (size_t)bn * 2) && str_ends(s, suf);
}

static void level_mod_skeleton(Il2CppObject *sda, const char *target) {
    if (!LV.alias_ok || LV.alias_off || !sda) return;
    int lv = level_running(level_manager());
    if (lv != 1 && lv != 2) return;
    const char *suf = lv == 2 ? "_v3" : "_v2";
    bool quiet = true;
    void *qa[1] = {&quiet};
    Il2CppObject *sd = invoke(LV.SDA_GetData, sda, qa, "SkeletonDataAsset.GetSkeletonData");
    if (!sd) return;
    Il2CppObject *list = invoke(LV.SD_get_Anims, sd, NULL, "SkeletonData.get_Animations");
    if (!list) return;

    enum { MAXA = 384 };

    Il2CppObject *an[MAXA], **items;
    Il2CppString *nm[MAXA];
    int32_t n = exposed_view(list, &items);
    if (n <= 0) return;
    if (n > MAXA) n = MAXA;
    memcpy(an, items, (size_t)n * sizeof an[0]); // a copy: adding to the list may replace its array
    for (int32_t i = 0; i < n; i++)
        nm[i] = an[i] ? (Il2CppString *)invoke(LV.Anim_get_Name, an[i], NULL, "Animation.get_Name") : NULL;
    int added = 0;
    for (int32_t i = 0; i < n; i++) {
        if (!nm[i] || str_ends(nm[i], "_v2") || str_ends(nm[i], "_v3")) continue;
        bool has = false;
        for (int32_t j = 0; j < n && !has; j++) has = j != i && str_is_plus(nm[j], nm[i], suf);
        if (has) continue;
        Il2CppObject *tl = invoke(LV.Anim_get_Timelines, an[i], NULL, "Animation.get_Timelines"),
                     *du = invoke(LV.Anim_get_Duration, an[i], NULL, "Animation.get_Duration");
        if (!tl || !du) continue;
        char u8[300];
        il2str_to_utf8(nm[i], u8, sizeof u8 - 4);
        strcat(u8, suf);
        float dur = *(float *)il2cpp_object_unbox(du);
        Il2CppString *name = il2cpp_string_new(u8);
        Il2CppObject *al = il2cpp_object_new(LV.Anim);
        if (!al || !name) continue;
        void *a[3] = {name, tl, &dur};
        if (!invoke_noexc(LV.Anim_ctor, al, a, "Spine.Animation..ctor") || !col_add(list, al)) {
            LV.alias_off = true;
            LOGW(
                HOOK,
                "level: %s: a further animation name could not be added to the mod's skeleton. Mods keep their own names only this session",
                target ? target : "?");
            return;
        }
        added++;
    }
    if (!added) return;
    LV.alias_names += added;
    static uint32_t seen[64];
    static int seen_n;
    uint32_t h = 2166136261u; // one line per target and level a session
    for (const char *c = target ? target : ""; *c; c++) h = (h ^ (uint8_t)*c) * 16777619u;
    h = (h ^ (uint32_t)lv) * 16777619u;
    for (int i = 0; i < seen_n; i++)
        if (seen[i] == h) return;
    if (seen_n < 64) seen[seen_n++] = h;
    LOG(HOOK, "level: %s: %d animation(s) of the mod also answer to their '%s' names (the game runs level %s)",
        target ? target : "?", added, suf, level_name(lv));
}

// ---- install (main thread, once, from install_data_mode) ----
static void level_unavailable(const char *why) {
    LOGW(HOOK, "level: unavailable in this game version (%s)", why);
}

static FieldInfo *singleton_instance_field(Il2CppClass *k) { // gamfs.Singleton<T>.m_Instance, on T's parent
    Il2CppClass *p = k && il2cpp_class_get_parent ? il2cpp_class_get_parent(k) : NULL;
    return p ? il2cpp_class_get_field_from_name(p, "m_Instance") : NULL;
}

static void level_install(const Il2CppImage *game) {
    level_watch_screen(game);
    bd2_level_reload();
    LV.Row = il2cpp_class_from_name(game, "Proto.Design.common", "ResourceVersionPolicyTable");
    LV.CM = il2cpp_class_from_name(game, "", "CensorshipManager");
    LV.AM = il2cpp_class_from_name(game, "", "AppManager");
    if (!LV.Row) {
        level_unavailable("the game has no ResourceVersionPolicyTable: it has one level");
        return;
    }
    if (!LV.CM) {
        level_unavailable("class CensorshipManager missing");
        return;
    }
    FieldInfo *fr = il2cpp_class_get_field_from_name(LV.Row, "resourceVersion_"),
              *fv = il2cpp_class_get_field_from_name(LV.Row, "voiceVersion_"),
              *fa = il2cpp_class_get_field_from_name(LV.Row, "useVariantVoiceActorName_");
    bool variant_names = fa != NULL;
    if (!fa) fa = il2cpp_class_get_field_from_name(LV.Row, "isVoiceActorNameTextDisable_");
    if (!fr || !fv || !fa) {
        level_unavailable(
            "a field of the policy row is missing (resourceVersion_, voiceVersion_, useVariantVoiceActorName_ or isVoiceActorNameTextDisable_)");
        return;
    }
    bd2_lock();
    bd2_state.level_names_variant = variant_names;
    bd2_unlock();
    LV.off_res = il2cpp_field_get_offset(fr);
    LV.off_voice = il2cpp_field_get_offset(fv);
    LV.off_actor = il2cpp_field_get_offset(fa);
    LV.CM_get_Res = il2cpp_class_get_method_from_name(LV.CM, "get_ResourceVersion", 0);
    LV.CM_get_Voice = il2cpp_class_get_method_from_name(LV.CM, "get_VoiceVersion", 0);
    LV.CM_get_Actor = il2cpp_class_get_method_from_name(LV.CM, "get_IsVoiceActorNameTextDisable", 0);
    LV.CM_inst_f = singleton_instance_field(LV.CM);
    if (!LV.CM_get_Res || !LV.CM_inst_f) {
        level_unavailable("CensorshipManager has no ResourceVersion or no instance field");
        return;
    }
    if (!il2cpp_class_get_method_from_name(LV.CM, "LoadVersion", 0)) {
        level_unavailable("CensorshipManager.LoadVersion missing: the level is not read the way this build expects");
        return;
    }
    LV.entries = patch_row_read(LV.Row, (void *)dmv_LV_Merge, (void **)&dmo_LV_Merge, (void *)dmv_LV_Internal,
                                (void **)&dmo_LV_Internal, BD2_HOOK_LEVEL_ROW);
    if (!LV.entries) {
        level_unavailable("the policy row's read could not be redirected");
        return;
    }
    bd2_lock();
    bd2_state.hook_rc[BD2_HOOK_LEVEL_ROW] = BD2_RC_DATA;
    bd2_state.level_hooks = true;
    bd2_unlock();
    LV.AM_Restart = LV.AM ? il2cpp_class_get_method_from_name(LV.AM, "AppReStart", 0) : NULL;
    LV.AM_inst_f = singleton_instance_field(LV.AM);
    // the mods' further animation names: Spine by name, each piece optional
    const Il2CppImage *sc = find_image("spine-csharp.dll");
    if (!sc) sc = find_image("spine-unity.dll");
    LV.Anim = sc ? il2cpp_class_from_name(sc, "Spine", "Animation") : NULL;
    Il2CppClass *sdk = sc ? il2cpp_class_from_name(sc, "Spine", "SkeletonData") : NULL;
    LV.SDA_GetData = R.SkeletonDataAsset ? il2cpp_class_get_method_from_name(R.SkeletonDataAsset, "GetSkeletonData", 1) : NULL;
    LV.SD_get_Anims = sdk ? il2cpp_class_get_method_from_name(sdk, "get_Animations", 0) : NULL;
    if (LV.Anim) {
        LV.Anim_get_Name = il2cpp_class_get_method_from_name(LV.Anim, "get_Name", 0);
        LV.Anim_get_Timelines = il2cpp_class_get_method_from_name(LV.Anim, "get_Timelines", 0);
        LV.Anim_get_Duration = il2cpp_class_get_method_from_name(LV.Anim, "get_Duration", 0);
        LV.Anim_ctor = il2cpp_class_get_method_from_name(LV.Anim, ".ctor", 3);
    }
    LV.alias_ok =
        LV.SDA_GetData && LV.SD_get_Anims && LV.Anim_get_Name && LV.Anim_get_Timelines && LV.Anim_get_Duration && LV.Anim_ctor;
    LV.resolved = true;
    LOG(HOOK,
        "level: ready (the policy row's read redirected in %d vtable entr%s; row fields resourceVersion 0x%zx, voiceVersion 0x%zx, voice actor names 0x%zx; return to the title %s; mods' further animation names %s)",
        LV.entries, LV.entries == 1 ? "y" : "ies", LV.off_res, LV.off_voice, LV.off_actor,
        LV.AM_Restart && LV.AM_inst_f ? "available" : "NOT available (AppManager.AppReStart or its instance field missing)",
        LV.alias_ok ? "available" : "NOT available (a Spine method is missing)");
    level_voice_install(game); // before the content check: its answer is used by the voice row's read
    level_dub_install(game);
    level_names_install();
    level_content_check(true); // before the game's first read of its level, not at the first tick
}
