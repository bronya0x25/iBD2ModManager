// bd2modloader.c — runtime Spine mod loader for Brown Dust 2 (the iOS build: sideloaded on iPhone / iPad and under
// PlayCover on the Mac). Mods use the BrownDustX folder format, so PC mods load unchanged.
//   * loaded by the game through an LC_LOAD_DYLIB in its main executable (web/bd2ipa.mjs patches an IPA,
//     tools/bd2inject.py the PlayCover copy)
//   * waits for UnityFramework (dyld add-image callback), then polls on the main queue until the IL2CPP runtime is up
//   * resolves the Spine and UnityEngine classes, methods and fields by name through the IL2CPP reflection API (no
//     hardcoded addresses)
//   * data mode, no code patched: the Spine entry points (SkeletonRenderer / SkeletonAnimation / SkeletonMecanim
//     Initialize, SkeletonGraphic Rebuild / Update) are redirected through their class vtables and the frame tick
//     (Canvas.SendWillRenderCanvases) through its MethodInfo entry; a redirected call puts the mod's skeleton
//     (.skel / .json), atlas and pages on the asset's SkeletonDataAsset (skeletonJSON, atlasAssets, defaultMix)
//   * applies the .modfile's scene rules: `modify` swaps a RawImage's texture with a
//     PNG from the mod's textures/ folder, `disable`/`destroy` hide objects, `l2d`/`container`/`force` move or scale
//     the Spine object and its container. Spine mods get them right after SkeletonGraphic.Initialize (relative to the
//     nearest "cut"/"…anchors" ancestor); "special" mods (texture-only dating/story scenes) are keyed by the prefab
//     name: an instantiated prefab is recognised when one of its Spine components is first seen, and its rules run
//     five frames later. The frame tick is the redirected Canvas.SendWillRenderCanvases. Every change is recorded and
//     put back on restore.
//   * remembers the vanilla skeletonJSON/atlasAssets/defaultMix of every asset it replaced, and which registry entry
//     put which objects there, so they can be put back (bd2ml_restore, or automatically by a rescan when that entry is
//     no longer the active one for the name: removed, disabled, shadowed, renamed or reloaded).
//   * keeps every Unity object it builds rooted and protected while cached; sets that are no longer needed go to a
//     graveyard that bd2ml_release_unused() frees on the main thread (+ Resources.UnloadUnusedAssets).
//   * texture memory policy (0.6.4, "texture memory policy" section): pages are GPU-compressed and cached as raw
//     blocks, a cached set is evicted once the game dropped the asset it sat on or when a budget is exceeded, and a
//     memory warning evicts everything idle -- the footprint follows the game's instead of growing for the session.
//
// This file is the only one that talks to IL2CPP/Unity. Registry: registry.c; public API plumbing: api.c.
// Mods: <container>/Documents/mods/<any>/<name>.modfile + <name>.skel|.json + .atlas + .png
//       (every mod is on unless its folder is switched off in manager.db; see registry.c)
// Log:  <container>/Documents/bd2modloader.log
#include "internal.h"
#include "memlimit.h"
#include "skelconv.h"
#include "texcache.h"
#include <stdio.h>
#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdatomic.h>
#include <math.h>
#include <dlfcn.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include <sys/sysctl.h>
#include <fcntl.h>
#include <unistd.h>
#include <pthread.h>
#include <mach-o/dyld.h>
#include <TargetConditionals.h>
#include <dispatch/dispatch.h>
#include <time.h>
#include <objc/runtime.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <malloc/malloc.h>
#include <mach/mach.h>
#include <CommonCrypto/CommonDigest.h>
#include <CoreGraphics/CoreGraphics.h>
#include <ImageIO/ImageIO.h>
static double mem_footprint_mb(void);   // memory section (below the mod loader)
static void mem_trim_tick(double mb);   // memory section: synthetic low-memory warnings where the entitlement raised the limit (0.6.10)
static void mem_limit_tick(double fp);  // memory section: the adaptive memory limit's calm time and growth (API 21)
static void mem_history_tick(double fp);   // memory section: the timeline's samples (API 21)
static bool g_mem_entitled;             // set once by install_memory_watch: the increased-memory-limit entitlement is in this signature
static int icons_queued(void);          // character icons section
static uint64_t rc_now_ms(void);        // helpers defined further down, used by the texture policy (Il2Cpp-typed ones follow invoke())
static bool icon_write(const char *path, const unsigned char *data, size_t n);
static void tex_on_pressure(double footprint_mb);
static void tex_on_device_warn(void);   // 0.6.11: system pressure level WARN/CRITICAL (dispatch memory-pressure source): idle sets go, the budget stays
#include <CoreFoundation/CoreFoundation.h>

// ---------------------------------------------------------------- IL2CPP API (minimal) ----
typedef struct Il2CppDomain Il2CppDomain;
typedef struct Il2CppAssembly Il2CppAssembly;
typedef struct Il2CppImage Il2CppImage;
typedef struct Il2CppClass Il2CppClass;
typedef struct Il2CppObject { Il2CppClass *klass; void *monitor; } Il2CppObject;
typedef struct Il2CppArray { Il2CppObject obj; void *bounds; uintptr_t max_length; } Il2CppArray;
typedef struct Il2CppString { Il2CppObject obj; int32_t length; uint16_t chars[1]; } Il2CppString;
typedef struct FieldInfo FieldInfo;
typedef struct MethodInfo { void *methodPointer; void *virtualMethodPointer; void *invoker; const char *name; Il2CppClass *klass; } MethodInfo;
typedef Il2CppObject Il2CppException;
#define ARRAY_DATA(a) ((void **)((char *)(a) + 32))
#define BD2_PHONE (TARGET_OS_IOS && !TARGET_OS_MACCATALYST && !TARGET_OS_SIMULATOR)   // a real iPhone/iPad: memory is the constraint

#define API(ret, name, args) static ret (*name) args;
API(Il2CppDomain *, il2cpp_domain_get, (void))
API(const Il2CppAssembly **, il2cpp_domain_get_assemblies, (const Il2CppDomain *, size_t *))
API(const Il2CppImage *, il2cpp_assembly_get_image, (const Il2CppAssembly *))
API(const char *, il2cpp_image_get_name, (const Il2CppImage *))
API(Il2CppClass *, il2cpp_class_from_name, (const Il2CppImage *, const char *, const char *))
API(const MethodInfo *, il2cpp_class_get_method_from_name, (Il2CppClass *, const char *, int))
API(FieldInfo *, il2cpp_class_get_field_from_name, (Il2CppClass *, const char *))
API(size_t, il2cpp_field_get_offset, (FieldInfo *))
API(void, il2cpp_field_set_value, (Il2CppObject *, FieldInfo *, void *))
API(void, il2cpp_field_get_value, (Il2CppObject *, FieldInfo *, void *))
API(Il2CppObject *, il2cpp_runtime_invoke, (const MethodInfo *, void *, void **, Il2CppException **))
API(Il2CppObject *, il2cpp_object_new, (Il2CppClass *))
API(void *, il2cpp_object_unbox, (Il2CppObject *))
API(Il2CppString *, il2cpp_string_new, (const char *))
API(Il2CppString *, il2cpp_string_new_len, (const char *, uint32_t))
API(const uint16_t *, il2cpp_string_chars, (Il2CppString *))
API(int32_t, il2cpp_string_length, (Il2CppString *))
API(Il2CppArray *, il2cpp_array_new, (Il2CppClass *, uintptr_t))
API(uint32_t, il2cpp_gchandle_new, (Il2CppObject *, bool))
API(uint32_t, il2cpp_gchandle_new_weakref, (Il2CppObject *, bool))   // optional
API(Il2CppObject *, il2cpp_gchandle_get_target, (uint32_t))          // optional
API(void, il2cpp_gchandle_free, (uint32_t))                          // optional
API(void, il2cpp_format_exception, (const Il2CppException *, char *, int))
API(void, il2cpp_gc_wbarrier_set_field, (Il2CppObject *, void **, void *))
API(const char *, il2cpp_class_get_name, (Il2CppClass *))
API(const MethodInfo *, il2cpp_class_get_methods, (Il2CppClass *, void **))
API(uint32_t, il2cpp_method_get_param_count, (const MethodInfo *))
API(const void *, il2cpp_method_get_param, (const MethodInfo *, uint32_t))
API(char *, il2cpp_type_get_name, (const void *))
API(void, il2cpp_free, (void *))   // strings from il2cpp_type_get_name come from il2cpp's allocator, never free() them
// optional (dating overlay): class enumeration + signature inspection, singleton parent, runtime class of an object
API(Il2CppClass *, il2cpp_class_get_parent, (Il2CppClass *))
API(size_t, il2cpp_image_get_class_count, (const Il2CppImage *))
API(const Il2CppClass *, il2cpp_image_get_class, (const Il2CppImage *, size_t))
API(const void *, il2cpp_method_get_return_type, (const MethodInfo *))
API(uint32_t, il2cpp_method_get_flags, (const MethodInfo *, uint32_t *))
API(const char *, il2cpp_method_get_name, (const MethodInfo *))    // optional: the record check (engine_layout_ok)
API(Il2CppClass *, il2cpp_method_get_class, (const MethodInfo *))  // optional: same
API(int, il2cpp_class_num_fields, (const Il2CppClass *))             // optional: same (a class's field count sits three counters before its vtable count)
API(Il2CppClass *, il2cpp_object_get_class, (Il2CppObject *))
// optional (character icons): generic method instantiation through reflection
API(Il2CppObject *, il2cpp_method_get_object, (const MethodInfo *, Il2CppClass *))
API(const MethodInfo *, il2cpp_method_get_from_reflection, (const Il2CppObject *))
API(const void *, il2cpp_class_get_type, (Il2CppClass *))
API(Il2CppObject *, il2cpp_type_get_object, (const void *))
API(const char *, il2cpp_field_get_name, (FieldInfo *))   // optional (character data dump)
API(FieldInfo *, il2cpp_class_get_fields, (Il2CppClass *, void **))
API(const void *, il2cpp_field_get_type, (FieldInfo *))
API(Il2CppClass *, il2cpp_class_from_type, (const void *))   // optional (interaction list): class of a field's type
API(int, il2cpp_field_get_flags, (FieldInfo *))              // optional (interaction list): skip static fields
API(const Il2CppImage *, il2cpp_get_corlib, (void))          // optional (data mode): NULL until il2cpp_init ran
API(void, il2cpp_field_static_get_value, (FieldInfo *, void *))   // optional (data mode): read a static field
API(Il2CppClass *, il2cpp_class_get_nested_types, (Il2CppClass *, void **))   // optional (store look-ups): nested types

// ---------------------------------------------------------------- resolved runtime handles ----
static struct {
    Il2CppClass *Object, *TextAsset, *Texture2D, *Material, *Shader, *ImageConversion, *Byte;
    Il2CppClass *SkeletonGraphic, *SkeletonRenderer, *SkeletonAnimation, *SkeletonMecanim, *SkeletonDataAsset, *SpineAtlasAsset, *AtlasAssetBase;
    Il2CppClass *Resources;                                                    // optional
    const MethodInfo *Object_get_name, *Object_set_name;
    const MethodInfo *Object_set_hideFlags, *Resources_UnloadUnusedAssets;     // optional (object-set lifetime)
    const MethodInfo *Object_get_hideFlags, *Object_GetInstanceID, *Object_ForceLoad;   // optional (the game's own objects under a replaced asset: kept, and loaded again when the game destroyed them)
    const MethodInfo *Resources_UnloadAsset, *AB_GetAllLoaded, *AB_Contains, *AB_LoadAsset; Il2CppClass *AssetBundle;   // optional (vanilla pages under replaced assets)
    Il2CppClass *SystemInfo, *Behaviour;                                       // optional (texture memory policy)
    const MethodInfo *Texture2D_Compress, *Texture2D_GetRawTextureData, *Texture2D_LoadRawTextureDataPtr, *Texture2D_Apply2, *Texture2D_get_format;
    const MethodInfo *SystemInfo_SupportsTextureFormat, *Behaviour_get_isActiveAndEnabled, *Object_Destroy1;
    const MethodInfo *TextAsset_ctor, *TextAsset_GetDataPtr, *TextAsset_GetDataSize;
    const MethodInfo *Texture2D_ctor4, *ImageConversion_LoadImage3, *Material_ctor, *Material_set_mainTexture, *Shader_Find;
    const MethodInfo *SpineAtlasAsset_CreateRuntimeInstance, *SkeletonDataAsset_Clear, *SkeletonDataAsset_get_IsLoaded, *SkeletonGraphic_get_IsValid;
    const MethodInfo *SkeletonGraphic_Initialize, *SkeletonRenderer_Initialize, *SkeletonAnimation_Initialize, *SkeletonMecanim_Initialize;
    FieldInfo *SG_skeletonDataAsset, *SR_skeletonDataAsset, *SR_valid, *SDA_skeletonJSON, *SDA_atlasAssets, *SDA_defaultMix;
    size_t off_SG_sda, off_SR_sda, off_SR_valid;
    // scene tweaks (optional group: a miss turns tweaks off, Spine swaps keep working)
    Il2CppClass *Transform, *GameObject, *Component, *RawImage, *Canvas, *SelfCleanup;
    const MethodInfo *Transform_Find, *Transform_get_parent, *Transform_get_localPosition, *Transform_set_localPosition,
                     *Transform_get_localEulerAngles, *Transform_set_localEulerAngles, *Transform_get_localScale, *Transform_set_localScale,
                     *Transform_SetSiblingIndex, *Transform_get_childCount, *Transform_GetChild, *GameObject_SetActive, *GameObject_get_transform, *GameObject_GetComponentStr,
                     *GameObject_get_activeSelf, *Component_get_gameObject, *Component_get_transform,
                     *RawImage_get_texture, *RawImage_set_texture, *Canvas_SendWillRenderCanvases, *SelfCleanup_SetParent;
    size_t off_Object_cachedPtr, off_SC_type, off_SG_startingAnimation;
    bool tweaks_ok;   // resolved and both hooks installed
    Il2CppObject *spineShader; uint32_t spineShaderHandle;
} R;
static atomic_bool g_resolved;   // R is complete (set once, from the il2cpp_init hook)
// The live preview (section "live preview" at the end of this file) creates Spine components and a SkeletonDataAsset of
// its own. The swap must never touch them: every redirected entry point asks preview_owns() first and runs the original
// alone for them (no swap, no "seen" note, no prefab match, no scene rules). `busy` covers the calls made while the
// preview builds its objects (AddComponent runs Awake, which already reaches the redirects), then the component and
// asset pointers do. `pin_id`: the registry entry whose loaded set the preview borrowed (never evicted while shown).
// One per preview slot (PV_SLOTS live previews at once, 0.7.1); `busy` is shared. Main thread only.
// Object.Destroy only takes effect at the end of the frame, and a destroyed SkeletonGraphic may still get a Rebuild in
// that frame, so the pointers of a torn-down preview stay recognised for PV_OLD_TICKS more ticks (`old_*`).
#define PV_SLOTS 5   // live previews at once (owner, 2026-11-08: every target section of a costume's page shows its own; 2 for a while, then back to 5)
typedef struct { Il2CppObject *comp, *sda, *old_comp, *old_sda; int old_ticks; uint64_t pin_id; } pvx_t;
static pvx_t g_pvx[PV_SLOTS];
static pvx_t *g_pvx_cur = &g_pvx[0];   // the slot the preview code works on (main thread)
static bool g_pvx_busy;
#define PVX (*g_pvx_cur)
static inline bool preview_comp(Il2CppObject *comp) {   // a component of some preview (not the busy flag)
    for (int i = 0; i < PV_SLOTS; i++) if (comp && (comp == g_pvx[i].comp || comp == g_pvx[i].old_comp)) return true;
    return false;
}
static inline bool preview_owns(Il2CppObject *comp, Il2CppObject *sda) {
    if (g_pvx_busy || preview_comp(comp)) return true;
    for (int i = 0; i < PV_SLOTS; i++) if (sda && (sda == g_pvx[i].sda || sda == g_pvx[i].old_sda)) return true;
    return false;
}
static inline bool preview_pins(uint64_t id) {   // some preview shows this registry entry's loaded set
    for (int i = 0; id && i < PV_SLOTS; i++) if (g_pvx[i].pin_id == id) return true;
    return false;
}

static Il2CppObject *invoke(const MethodInfo *m, void *self, void **args, const char *what) {
    Il2CppException *exc = NULL;
    Il2CppObject *r = il2cpp_runtime_invoke(m, self, args, &exc);
    if (exc) {
        char buf[1024]; buf[0] = 0; il2cpp_format_exception(exc, buf, sizeof buf);
        LOGC(2, "%s threw: %s", what, buf);
        return NULL;
    }
    return r;
}
static bool invoke_noexc(const MethodInfo *m, void *self, void **args, const char *what) {   // true when no exception was thrown
    Il2CppException *exc = NULL; il2cpp_runtime_invoke(m, self, args, &exc);
    if (exc) { char buf[1024]; buf[0] = 0; il2cpp_format_exception(exc, buf, sizeof buf); LOGC(2, "%s threw: %s", what, buf); return false; }
    return true;
}
static int32_t call_i32(Il2CppObject *o, const char *getter);   // defined further down; used by the texture policy
static Il2CppObject *call_obj(Il2CppObject *o, const char *getter);
static int32_t unbox_i32(Il2CppObject *o);
static bool obj_alive(Il2CppObject *o);
static bool weak_handles_ok(void);
static const MethodInfo *find_method_sig(Il2CppClass *k, const char *name, int argc, const char **types);
static Il2CppObject *wtarget(bool weak, uint32_t h, Il2CppObject *raw);
static void il2str_to_utf8(Il2CppString *s, char *out, size_t cap) {
    size_t n = 0;
    if (s) { int32_t len = il2cpp_string_length(s); const uint16_t *c = il2cpp_string_chars(s);
        for (int32_t i = 0; i < len && n + 1 < cap; i++) out[n++] = (c[i] < 128) ? (char)c[i] : '?'; }
    out[n] = 0;
}
static void set_object_name(Il2CppObject *o, const char *name) {
    Il2CppString *s = il2cpp_string_new(name); void *a[1] = { s };
    invoke(R.Object_set_name, o, a, "Object.set_name");
}
static Il2CppObject *new_object(Il2CppClass *k, const MethodInfo *ctor, void **args, const char *what) {
    Il2CppObject *o = il2cpp_object_new(k);
    if (!o) { LOGC(2, "%s: il2cpp_object_new returned NULL", what); return NULL; }
    if (ctor) { Il2CppException *exc = NULL; il2cpp_runtime_invoke(ctor, o, args, &exc);
        if (exc) { char b[512]; b[0]=0; il2cpp_format_exception(exc, b, sizeof b); LOGC(2, "%s constructor threw: %s", what, b); return NULL; } }
    return o;
}
static void array_set(Il2CppArray *arr, size_t i, Il2CppObject *v) {
    void **slot = &ARRAY_DATA(arr)[i];
    if (il2cpp_gc_wbarrier_set_field) il2cpp_gc_wbarrier_set_field((Il2CppObject *)arr, slot, v); else *slot = v;
}
static void handle_free(uint32_t h) { if (h && il2cpp_gchandle_free) il2cpp_gchandle_free(h); }
static bool sda_is_loaded(Il2CppObject *sda) {
    Il2CppObject *v = invoke(R.SkeletonDataAsset_get_IsLoaded, sda, NULL, "get_IsLoaded");
    return v && *(bool *)il2cpp_object_unbox(v);
}


// ---------------------------------------------------------------- file helpers ----
static unsigned char *read_file(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb"); if (!f) return NULL;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    if (n < 0) { fclose(f); return NULL; }
    unsigned char *b = malloc((size_t)n + 1); if (!b) { fclose(f); return NULL; }
    if (fread(b, 1, (size_t)n, f) != (size_t)n) { free(b); fclose(f); return NULL; }
    fclose(f); b[n] = 0; *len = (size_t)n; return b;
}
static const char *strip_bom(const char *text) {   // File.ReadAllText drops a UTF-8 BOM; so do we
    return (text && (unsigned char)text[0] == 0xEF && (unsigned char)text[1] == 0xBB && (unsigned char)text[2] == 0xBF) ? text + 3 : text;
}
static bool has_suffix_ci(const char *s, const char *suf) {
    size_t a = strlen(s), b = strlen(suf); return a >= b && strcasecmp(s + a - b, suf) == 0;
}
static char *find_file_with_ext(const char *dir, const char *ext) {   // first match, like Directory.GetFiles(dir, "*.ext").FirstOrDefault()
    DIR *d = opendir(dir); if (!d) return NULL; struct dirent *e; char *best = NULL;
    while ((e = readdir(d))) { if (e->d_name[0] == '.') continue; if (has_suffix_ci(e->d_name, ext)) {
        if (!best || strcasecmp(e->d_name, best) < 0) { free(best); best = strdup(e->d_name); } } }
    closedir(d); if (!best) return NULL;
    size_t len = strlen(dir) + strlen(best) + 2;
    char *p = malloc(len); snprintf(p, len, "%s/%s", dir, best); free(best); return p;
}

// ---------------------------------------------------------------- object sets + graveyard ----
#define HF_NONE 0
#define HF_DONT_UNLOAD_UNUSED_ASSET 32   // UnityEngine.HideFlags.DontUnloadUnusedAsset
static void set_hide_flags(Il2CppObject *o, int32_t flags) {
    if (!o || !R.Object_set_hideFlags) return;
    void *a[1] = { &flags };
    invoke(R.Object_set_hideFlags, o, a, "Object.set_hideFlags");
}
// Roots one freshly created object of a set (strong gchandle) and protects it from UnloadUnusedAssets. Main thread.
static void objs_keep(bd2_objs_t *o, Il2CppObject *obj) {
    if (!obj) return;
    if (o->n >= BD2_OBJS_MAX) { LOGC(1, "object set full (%d objects); one object stays unrooted", BD2_OBJS_MAX); return; }
    o->h[o->n++] = il2cpp_gchandle_new(obj, false);
    set_hide_flags(obj, HF_DONT_UNLOAD_UNUSED_ASSET);
}

// Retired sets: no longer referenced by the registry, but on-screen components that were initialised with them may
// still draw them until they re-initialise, so nothing is destroyed here. bd2_graveyard_drain() (main thread, from
// bd2ml_release_unused) clears the protection, frees the handles and lets Resources.UnloadUnusedAssets() unload what
// nothing references any more. Guarded by bd2_lock().
static bd2_objs_t *g_grave; static int g_grave_n, g_grave_cap;
static void objs_free_handles(bd2_objs_t *o) { for (int i = 0; i < o->n; i++) handle_free(o->h[i]); }
void bd2_objs_retire(bd2_objs_t *o) {
    if (!o) return;
    if (BD2_OBJS_ANY(o)) {
        bd2_lock();
        if (g_grave_n == g_grave_cap) {
            int nc = g_grave_cap ? g_grave_cap * 2 : 8;
            bd2_objs_t *nv = realloc(g_grave, (size_t)nc * sizeof *nv);
            if (nv) { g_grave = nv; g_grave_cap = nc; }
        }
        bool kept = g_grave_n < g_grave_cap;
        if (kept) g_grave[g_grave_n++] = *o;
        bd2_unlock();
        if (!kept) { objs_free_handles(o); bd2_tweaks_free(o->tw); }   // out of memory: just drop the roots (objects then leak until a scene change)
    }
    memset(o, 0, sizeof *o);
}
int bd2_graveyard_count(void) { bd2_lock(); int n = g_grave_n; bd2_unlock(); return n; }
static atomic_bool g_engine_up;   // a Spine hook ran: the Unity engine is initialised and its APIs may be called

int bd2_graveyard_drain(void) {
    if (!atomic_load(&g_resolved) || !atomic_load(&g_engine_up)) return 0;
    bd2_restore_orphans();   // nothing retired may still sit on a SkeletonDataAsset
    bd2_lock();
    bd2_objs_t *sets = g_grave; int n = g_grave_n;
    g_grave = NULL; g_grave_n = g_grave_cap = 0;
    bd2_unlock();
    if (!n) { free(sets); return 0; }
    // Unprotect first, then drop our roots. Without set_hideFlags/get_target the objects were never protected (or
    // cannot be reached to unprotect them), so UnloadUnusedAssets is not requested: it could not free them and, if GC
    // handles are not roots for Unity's asset GC, it might unload the cached sets of active mods.
    bool can_unprotect = R.Object_set_hideFlags && il2cpp_gchandle_get_target;
    int objs = 0;
    for (int i = 0; i < n; i++) {
        for (int j = 0; j < sets[i].n; j++) {
            if (can_unprotect) set_hide_flags(il2cpp_gchandle_get_target(sets[i].h[j]), HF_NONE);
            handle_free(sets[i].h[j]); objs++;
        }
        bd2_tweaks_free(sets[i].tw);
    }
    free(sets);
    bool unload = can_unprotect && R.Resources_UnloadUnusedAssets;
    if (unload) invoke(R.Resources_UnloadUnusedAssets, NULL, NULL, "Resources.UnloadUnusedAssets");
    LOG(SPINE, "retired sets: released %d (%d objects)%s", n, objs,
        unload ? "; Resources.UnloadUnusedAssets() requested" : "; handles freed only (UnloadUnusedAssets not used)");
    return n;
}

// ---------------------------------------------------------------- building Unity objects ----
static Il2CppObject *make_text_asset_binary(const unsigned char *bytes, size_t n, const char *name, bd2_objs_t *keep) {
    // A binary TextAsset: TextAsset(string) with n spaces sizes the native buffer, which is then overwritten with the bytes.
    char *spaces = malloc(n + 1); if (!spaces) return NULL;
    memset(spaces, ' ', n); spaces[n] = 0;
    Il2CppString *s = il2cpp_string_new_len(spaces, (uint32_t)n); free(spaces);
    void *a[1] = { s };
    Il2CppObject *ta = new_object(R.TextAsset, R.TextAsset_ctor, a, "TextAsset(string)"); if (!ta) return NULL;
    objs_keep(keep, ta); keep->bytes += n;   // root it NOW: the registry is malloc'd, not GC-scanned
    Il2CppObject *bp = invoke(R.TextAsset_GetDataPtr, ta, NULL, "TextAsset.GetDataPtr");
    Il2CppObject *bs = invoke(R.TextAsset_GetDataSize, ta, NULL, "TextAsset.GetDataSize");
    if (!bp || !bs) return NULL;
    void *ptr = *(void **)il2cpp_object_unbox(bp); int64_t size = *(int64_t *)il2cpp_object_unbox(bs);
    if (!ptr || size != (int64_t)n) { LOGC(2, "TextAsset '%s': buffer mismatch (ptr %p, size %lld, want %zu)", name, ptr, (long long)size, n); return NULL; }
    memcpy(ptr, bytes, n);
    set_object_name(ta, name);
    return ta;
}
static Il2CppObject *make_text_asset_text(const char *text, const char *name, bd2_objs_t *keep) {
    Il2CppString *s = il2cpp_string_new(text); void *a[1] = { s };
    Il2CppObject *ta = new_object(R.TextAsset, R.TextAsset_ctor, a, "TextAsset(string)"); if (!ta) return NULL;
    objs_keep(keep, ta); keep->bytes += strlen(text);
    set_object_name(ta, name); return ta;
}
// ---------------------------------------------------------------- texture memory policy (0.6.4) ----
// Every modded character the player scrolled past used to add 16 MiB per 2048x2048 page of RGBA32, and cached sets
// stayed rooted for the whole session, so the footprint only ever grew until the memory limit. Three rules now:
//  1. pages are always GPU-compressed (ASTC through the system encoder, ETC2 through Texture2D.Compress where ASTC is
//     not available) and the raw blocks are cached under cache/tex/<sha256>.tex, so a later load is a 4 MiB upload
//     instead of a PNG decode plus 16 MiB. There is no "original" mode since 0.6.14 (a design choice: one path everywhere,
//     the compressed page costs little and a setting nobody needs is a setting to explain), and pages are never
//     downscaled (the point of a mod is its full-resolution art);
//  2. a cached set is a candidate for eviction once the game dropped every asset it sat on (orphan) or when no live
//     component is bound to those assets (idle); candidates go when the resident total exceeds the budget, least
//     recently used first, vanilla put back first, our objects destroyed outright (Object.Destroy; no
//     UnloadUnusedAssets scan). The next Initialize reloads from the cache. The budget is always automatic (0.6.14,
//     tex_budget_auto: on phones all the headroom under the memory limit beyond the game's margin, on PlayCover a
//     share of the memory the device can give back; recomputed every eviction pass, 2 s; no setting since API 21).
//     The cache also gives way to on-demand work (API 21, tex_make_room): when the live preview or the bake is short
//     of memory, idle sets go until there is room, since a cached set is cheap to load again;
//  3. a memory warning evicts every idle set at once (only actively drawn ones stay) and asks for one
//     Resources.UnloadUnusedAssets. On phones the budget then follows the lowered memory limit and grows back with it
//     (API 21); on PlayCover it is halved for the session.
// There is no reserve of memory for the mods (owner, 2026-11-07): the cache gives way to the game and to on-demand
// work, and the live preview, which the user asked for, opens and stays even when memory is short.
#define TEX_AUTO_MAX_PHONE_MB 1024    // stock limit (~3.4 GB)
#define TEX_AUTO_MAX_PHONE_ENT_MB 2048   // with the increased-memory-limit entitlement (~6 GB)
#define TEX_AUTO_MIN_DESKTOP_MB 1024
#define TEX_AUTO_MAX_DESKTOP_MB 4096
// trim_mb's automatic value (0.6.14): where the entitlement raised the limit, iOS no longer warns the game at the level
// it would under the stock limit, so the game's own low-memory housekeeping is run synthetically above 82 % of this
// device's stock limit. The stock limit is estimated from the RAM (hw.memsize), so the setting trim_mb replaces it
// ("off", or a level >= 1500 MiB). It cannot be read at run time: with the entitlement, os_proc_available_memory
// reports the raised limit.
#define MEM_TRIM_SHARE 0.82
static int g_stock_limit_mb; static char g_stock_basis[48];
static int mem_stock_limit_mb(void) {
    if (!g_stock_limit_mb) {
        uint64_t mem = 0; size_t n = sizeof mem; if (sysctlbyname("hw.memsize", &mem, &n, NULL, 0) != 0) mem = 0;
        double gib = (double)mem / 1073741824.0;   // what the OS reports: a little under the nominal size (a "6 GB" phone reports ~5.5)
        g_stock_limit_mb = gib < 3.5 ? 1400 : gib < 5.0 ? 2100 : gib < 7.0 ? 3000 : gib < 9.0 ? 3400 : (int)(0.42 * (double)mem / 1048576.0);
        snprintf(g_stock_basis, sizeof g_stock_basis, "estimated from %.1f GiB of RAM", gib);
    }
    return g_stock_limit_mb;
}
// Half of the device's memory at its nominal size (hw.memsize rounded up to a whole GiB: an "8 GB" iPhone reports
// ~7.5 GiB, so this is 4096 MiB there): the automatic memory limit's second bound (mem_limit_of, API 21).
static int mem_ram_half_mb(void) {
    static int v;
    if (!v) { uint64_t mem = 0; size_t n = sizeof mem; if (sysctlbyname("hw.memsize", &mem, &n, NULL, 0) != 0 || !mem) return 0;
              v = (int)(ceil((double)mem / 1073741824.0 - 0.05) * 512.0); }
    return v;
}
// What the housekeeping level is 82 % of: the stock limit estimate, or the memory limit where that is lower (half the
// RAM on a 4 GB device). `basis` names it for the log and Status.
static int mem_trim_base_mb(char *basis, size_t cap) {
    int b = mem_stock_limit_mb(), h = mem_ram_half_mb();
    const char *what = "stock";
    if (h > 0 && h < b) { b = h; what = "half"; }
    if (basis && cap) {
        if (what[0] == 's') snprintf(basis, cap, "this device's stock limit, %s", g_stock_basis);
        else snprintf(basis, cap, "the memory limit, half of the device's memory");
    }
    return b;
}
static int mem_trim_auto_mb(void) {
    int v = (int)((double)mem_trim_base_mb(NULL, 0) * MEM_TRIM_SHARE / 50.0 + 0.5) * 50;
    return v < 1200 ? 1200 : v > 6000 ? 6000 : v;
}
#define MEM_TRIM_PERIOD_MS 30000u
static struct {
    int budget_mb, budget_auto_mb, pressure_budget_mb; bool settings_loaded; uint64_t settings_ms;
    int hits, misses, compressed_pages, raw_pages, uncompressed_pages, padded_pages;
    int vanilla_pages; size_t vanilla_bytes;   // the game's own pages found under assets we replaced (first swap of each)
    bool vunload, bake; int vfreed_pages; size_t vfreed_bytes; int vreloaded, vreload_missing;   // vanilla_pages / bake_pages settings and their counters
    bool astc_probed, astc_ok; int astc_block, bake_parallel;   // astc_block (4 | 8) and whether the device samples it; decoders in flight for the bake
    int trim_mb; bool trim_override; uint64_t ms_read, ms_apply;   // trim_mb (0.6.10): footprint at which the game's own low-memory housekeeping is run; per-build timing of the cache path
    bool skelconv; int skel_binary, skel_json, skel_compat;   // convert_skel (0.6.12) and the skeleton loads this session: from the bake's binary / from the JSON
    long evicted; size_t evicted_bytes; int pressure_evictions; int refused_pages;
    atomic_bool pressure_pending; uint64_t last_unload_ms, last_pass_ms;
    // the bake's workers asking the cache to give way (tex_demand_serve): bytes asked for since the last serve, what the
    // last serve freed, and a count of serves (a worker waits for it to move)
    atomic_size_t demand_bytes, demand_freed; atomic_uint demand_seq;
    int budget_logged_mb; uint64_t budget_logged_ms;   // the last "budget:" line
} TM;
static int tex_budget_auto(void);   // after the memory sensors
// The budget in force: the automatic one (on PlayCover held under the session's lowered value after a memory warning).
// Every eviction pass (2 s) and with the settings. The log line comes at most once a minute, after a move of 128 MiB
// or more since the last one (the budget follows the game's own size, which moves with every scene).
static void tex_budget_update(bool first) {
    int autob = tex_budget_auto(), budget = autob;
    if (TM.pressure_budget_mb && budget > TM.pressure_budget_mb) budget = TM.pressure_budget_mb;   // PlayCover, after a memory warning
    uint64_t t = rc_now_ms();
    if (first) { TM.budget_logged_mb = budget; TM.budget_logged_ms = t; }   // the first value goes into "boot: settings"
    else if ((budget - TM.budget_logged_mb >= 128 || TM.budget_logged_mb - budget >= 128) && t - TM.budget_logged_ms >= 60000u) {
        LOG(TEX, "budget: %d MiB%s", budget, TM.pressure_budget_mb ? " (lowered after a memory warning)" : "");
        TM.budget_logged_mb = budget; TM.budget_logged_ms = t;
    }
    TM.budget_mb = budget; TM.budget_auto_mb = autob;
}
static void tex_settings_refresh(bool force) {   // manager.db settings, re-read once a minute
    uint64_t t = rc_now_ms();
    if (!force && TM.settings_loaded && t - TM.settings_ms < 60000u) return;
    bool first = !TM.settings_loaded; TM.settings_loaded = true; TM.settings_ms = t;
    char v[32] = "";
    if (first) {   // 0.6.14: the texture mode and the page size cap are gone; a value left by an older build is dropped
        bool stale_mode = bd2_db_get("texture_mode", v, sizeof v), stale_px = bd2_db_get("texture_max_px", v, sizeof v);
        if (stale_mode || stale_px) { bd2_db_set("texture_mode", NULL); bd2_db_set("texture_max_px", NULL); LOG(TEX, "settings: texture_mode / texture_max_px of an older build removed (pages are always compressed and never downscaled)"); }
        // API 21: the memory limit and the cache budget are always automatic; a value an older build stored goes
        bool stale_lim = bd2_db_get("memory_limit_mb", v, sizeof v), stale_budget = bd2_db_get("texture_budget_mb", v, sizeof v);
        if (stale_lim || stale_budget) { bd2_db_set("memory_limit_mb", NULL); bd2_db_set("texture_budget_mb", NULL); LOG(MEM, "settings: memory_limit_mb / texture_budget_mb of an older build removed (the memory limit and the cache budget are always automatic)"); }
    }
    tex_budget_update(first);
    bool vun = BD2_PHONE, bake = true;   // vanilla_pages: unload | keep (default unload on phones); bake_pages: on | off
    if (bd2_db_get("vanilla_pages", v, sizeof v)) { if (!strcasecmp(v, "unload")) vun = true; else if (!strcasecmp(v, "keep")) vun = false; }
    if (bd2_db_get("bake_pages", v, sizeof v)) bake = strcasecmp(v, "off") != 0;
    if (!first && (vun != TM.vunload || bake != TM.bake)) LOG(TEX, "settings: vanilla_pages=%s bake_pages=%s", vun ? "unload" : "keep", bake ? "on" : "off");
    TM.vunload = vun; TM.bake = bake;
    bool skc = true;   // convert_skel (0.6.12): on | off
    if (bd2_db_get("convert_skel", v, sizeof v)) skc = strcasecmp(v, "off") != 0;
    if (!first && skc != TM.skelconv) LOG(BAKE, "settings: convert_skel=%s (JSON skeletons %s)", skc ? "on" : "off", skc ? "are converted to Spine binary by the bake" : "load as JSON");
    TM.skelconv = skc;
    int block = 4; if (bd2_db_get("astc_block", v, sizeof v) && !strcmp(v, "8x8")) block = 8;   // the system encoder offers 4x4 and 8x8
    int ncpu = (int)sysconf(_SC_NPROCESSORS_ONLN); if (ncpu < 1) ncpu = 1;
    int par = ncpu < (BD2_PHONE ? 4 : 6) ? ncpu : (BD2_PHONE ? 4 : 6);
    if (bd2_db_get("bake_parallel", v, sizeof v) && atoi(v) >= 1) { par = atoi(v); if (par > 16) par = 16; }
    if (block != TM.astc_block) { TM.astc_block = block; TM.astc_probed = false; if (!first) LOG(TEX, "settings: astc_block=%dx%d (pages loaded from now on)", block, block); }
    TM.bake_parallel = par;
    int trim = g_mem_entitled ? mem_trim_auto_mb() : 0;   // trim_mb (0.6.10; automatic since 0.6.14): only where the entitlement raised the limit; "off" | MiB
    bool tov = false;
    if (bd2_db_get("trim_mb", v, sizeof v)) { if (!strcasecmp(v, "off")) { trim = 0; tov = true; } else if (atoi(v) >= 1500) { trim = atoi(v); tov = true; } }
    TM.trim_override = tov;
    if (first && g_mem_entitled) {
        char tb[96]; int base = mem_trim_base_mb(tb, sizeof tb);
        if (trim && !tov) LOG(MEM, "low-memory housekeeping: the game's own runs above %d MiB (automatic: %.0f %% of ~%d MiB, %s; setting trim_mb)", trim, MEM_TRIM_SHARE * 100, base, tb);
        else if (trim) LOG(MEM, "low-memory housekeeping: the game's own runs above %d MiB (setting trim_mb)", trim);
        else LOG(MEM, "low-memory housekeeping: only when iOS asks (setting trim_mb=off)");
    }
    if (first || trim != TM.trim_mb) {
        if (!first && g_mem_entitled) { if (trim) LOG(MEM, "settings: trim_mb=%d (the game's low-memory housekeeping runs above it)", trim); else LOG(MEM, "settings: trim_mb=off (the game's low-memory housekeeping runs only when iOS asks)"); }
        TM.trim_mb = trim;
    }
}
static bool tex_compress_wanted(void) {
    tex_settings_refresh(false);
    if (!TM.astc_block) TM.astc_block = 4;
    return R.Texture2D_Compress && R.Texture2D_get_format && R.Texture2D_GetRawTextureData && R.Texture2D_LoadRawTextureDataPtr && R.Texture2D_Apply2;
}
static bool tex_format_supported(int32_t fmt) {
    if (!R.SystemInfo_SupportsTextureFormat) return true;
    void *a[1] = { &fmt }; Il2CppObject *v = invoke(R.SystemInfo_SupportsTextureFormat, NULL, a, "SystemInfo.SupportsTextureFormat");
    return v && *(bool *)il2cpp_object_unbox(v);
}
static const char *tex_format_name(int32_t f) {
    switch (f) { case 1: return "Alpha8"; case 3: return "RGB24"; case 4: return "RGBA32"; case 5: return "ARGB32"; case 10: return "DXT1"; case 12: return "DXT5"; case 25: return "BC7"; case 34: return "ETC_RGB4"; case 45: return "ETC2_RGB"; case 46: return "ETC2_RGBA1"; case 47: return "ETC2_RGBA8"; case 48: return "ASTC_4x4"; case 49: return "ASTC_5x5"; case 50: return "ASTC_6x6"; case 51: return "ASTC_8x8"; case 52: return "ASTC_10x10"; case 53: return "ASTC_12x12"; default: { static char b[24]; snprintf(b, sizeof b, "format %d", f); return b; } }
}
// ---- PNG -> GPU pages on the CPU side (0.6.5). ImageIO decodes the PNG into straight-alpha RGBA8 without a GPU
// upload (ImageConversion.LoadImage uploads the uncompressed page first: 256 MiB of transient memory for an 8192²
// page), padded to a multiple of
// 4 (ETC2/ASTC blocks: Texture2D.Compress silently leaves other sizes uncompressed, which is what kept 0.6.4 at
// RGBA32 after its first odd-sized page) and handed to Unity as RGBA32 raw data for Compress. Region coordinates in
// the atlas stay in the page's original pixels; the atlas text gets the padded full-resolution size as the page
// `size:`, so UV = x / page.width stays exact whatever the texture's real resolution.
static bool png_dims(const unsigned char *png, size_t n, int *w, int *h) {
    if (n < 24 || memcmp(png, "\x89PNG\r\n\x1a\n", 8) || memcmp(png + 12, "IHDR", 4)) return false;
    uint32_t W = ((uint32_t)png[16] << 24) | ((uint32_t)png[17] << 16) | ((uint32_t)png[18] << 8) | png[19];
    uint32_t H = ((uint32_t)png[20] << 24) | ((uint32_t)png[21] << 16) | ((uint32_t)png[22] << 8) | png[23];
    if (!W || !H || W > 16384 || H > 16384) return false;
    *w = (int)W; *h = (int)H; return true;
}
// 2x2 box filter from a (stride, bpp)-addressed source into tightly packed RGBA8. Colour is averaged premultiplied so
// transparent texels do not darken edges; a fully transparent block keeps the plain average of its colours (Spine's
// bleed under transparent pixels survives). `opaque`: ignore the source alpha (RGB24, AlphaNoneSkipLast). Unused since
// 0.6.14 (pages are never downscaled); kept with the decoder's `halve` path for a future opt-in.
__attribute__((unused)) static void box_halve(const unsigned char *src, size_t stride, int bpp, bool opaque, int w, int h, unsigned char *out) {
    int W = (w + 1) / 2, H = (h + 1) / 2;
    for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
        unsigned sr = 0, sg = 0, sb = 0, sa = 0, pr = 0, pg = 0, pb = 0, n = 0;
        for (int dy = 0; dy < 2; dy++) { int yy = 2 * y + dy; if (yy >= h) continue;
            for (int dx = 0; dx < 2; dx++) { int xx = 2 * x + dx; if (xx >= w) continue;
                const unsigned char *p = src + (size_t)yy * stride + (size_t)xx * bpp; unsigned a = opaque ? 255 : p[3];
                sr += p[0] * a; sg += p[1] * a; sb += p[2] * a; sa += a; pr += p[0]; pg += p[1]; pb += p[2]; n++; } }
        unsigned char *o = out + ((size_t)y * W + x) * 4;
        if (sa) { o[0] = (unsigned char)((sr + sa / 2) / sa); o[1] = (unsigned char)((sg + sa / 2) / sa); o[2] = (unsigned char)((sb + sa / 2) / sa); }
        else { o[0] = (unsigned char)(pr / n); o[1] = (unsigned char)(pg / n); o[2] = (unsigned char)(pb / n); }
        o[3] = (unsigned char)((sa + n / 2) / n);
    }
}
// Straight-alpha RGBA8, rows top-down, tightly packed (malloc'd); NULL when ImageIO cannot decode it. With `halve`
// the first 2x halving happens while copying out of ImageIO's buffer, so a 256 MiB decode of an 8192² page is never
// held twice. `ow/oh` are the returned buffer's size, `pw/ph` the PNG's.
static unsigned char *png_decode_rgba(const unsigned char *png, size_t n, bool halve, int *pw, int *ph, int *ow, int *oh) {
    CFDataRef d = CFDataCreateWithBytesNoCopy(NULL, png, (CFIndex)n, kCFAllocatorNull); if (!d) return NULL;
    const void *k[1] = { kCGImageSourceShouldCache }; const void *v[1] = { kCFBooleanFalse };
    CFDictionaryRef opts = CFDictionaryCreate(NULL, k, v, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CGImageSourceRef src = CGImageSourceCreateWithData(d, opts);
    CGImageRef img = src ? CGImageSourceCreateImageAtIndex(src, 0, opts) : NULL;
    unsigned char *out = NULL;
    size_t w = img ? CGImageGetWidth(img) : 0, h = img ? CGImageGetHeight(img) : 0;
    size_t W = halve ? (w + 1) / 2 : w, H = halve ? (h + 1) / 2 : h;
    if (w && h && w <= 16384 && h <= 16384) {
        size_t bpc = CGImageGetBitsPerComponent(img), bpp = CGImageGetBitsPerPixel(img), stride = CGImageGetBytesPerRow(img);
        CGBitmapInfo bi = CGImageGetBitmapInfo(img); CGImageAlphaInfo ai = bi & kCGBitmapAlphaInfoMask; CGBitmapInfo order = bi & kCGBitmapByteOrderMask;
        CGColorSpaceRef cs = CGImageGetColorSpace(img);
        bool plainRGB = cs && CGColorSpaceGetModel(cs) == kCGColorSpaceModelRGB && bpc == 8 && !(bi & kCGBitmapFloatComponents)
                        && (order == kCGBitmapByteOrderDefault || order == kCGBitmapByteOrder32Big)
                        && ((bpp == 32 && (ai == kCGImageAlphaLast || ai == kCGImageAlphaNoneSkipLast)) || (bpp == 24 && ai == kCGImageAlphaNone));
        if (plainRGB) {   // the PNG's own samples, as ImageConversion.LoadImage sees them (no colour management)
            CFDataRef px = CGDataProviderCopyData(CGImageGetDataProvider(img));
            if (px && (size_t)CFDataGetLength(px) >= stride * (h - 1) + w * bpp / 8 && (out = malloc(W * H * 4))) {
                const unsigned char *p = CFDataGetBytePtr(px); bool opaque = ai != kCGImageAlphaLast;
                if (halve) box_halve(p, stride, (int)bpp / 8, opaque, (int)w, (int)h, out);
                else for (size_t y = 0; y < h; y++) {
                    const unsigned char *s = p + y * stride; unsigned char *o = out + y * w * 4;
                    if (bpp == 32) { memcpy(o, s, w * 4); if (opaque) for (size_t x = 0; x < w; x++) o[x * 4 + 3] = 255; }
                    else for (size_t x = 0; x < w; x++) { o[x * 4] = s[x * 3]; o[x * 4 + 1] = s[x * 3 + 1]; o[x * 4 + 2] = s[x * 3 + 2]; o[x * 4 + 3] = 255; }
                }
            }
            if (px) CFRelease(px);
        }
        if (!out && (out = malloc(W * H * 4))) {   // 16-bit, grey, indexed, premultiplied, other byte orders: CoreGraphics draws (and scales) it, then un-premultiply
            CGColorSpaceRef rgb = CGColorSpaceCreateDeviceRGB();
            CGContextRef ctx = rgb ? CGBitmapContextCreate(out, W, H, 8, W * 4, rgb, kCGImageAlphaPremultipliedLast | kCGBitmapByteOrder32Big) : NULL;
            if (ctx) {
                CGContextSetBlendMode(ctx, kCGBlendModeCopy);
                if (halve) CGContextSetInterpolationQuality(ctx, kCGInterpolationHigh);
                CGContextDrawImage(ctx, CGRectMake(0, 0, (CGFloat)W, (CGFloat)H), img);
                CGContextRelease(ctx);
                for (size_t i = 0; i < W * H; i++) { unsigned a = out[i * 4 + 3]; if (a && a < 255) for (int c = 0; c < 3; c++) { unsigned x = (out[i * 4 + c] * 255u + a / 2) / a; out[i * 4 + c] = x > 255 ? 255 : (unsigned char)x; } }
            } else { free(out); out = NULL; }
            if (rgb) CGColorSpaceRelease(rgb);
        }
    }
    if (out) { *pw = (int)w; *ph = (int)h; *ow = (int)W; *oh = (int)H; }
    if (img) CGImageRelease(img);
    if (src) CFRelease(src);
    if (opts) CFRelease(opts);
    CFRelease(d);
    return out;
}
// Unity's RGBA32 raw layout: rows bottom-up. The content sits at the top-left of the W x H page, transparent padding
// to the right and below (region coordinates count from the top-left, so they stay valid).
static unsigned char *rgba_to_unity(const unsigned char *in, int w, int h, int W, int H) {
    unsigned char *out = calloc((size_t)W * H, 4); if (!out) return NULL;
    int below = H - h;
    for (int y = 0; y < h; y++) memcpy(out + ((size_t)(below + h - 1 - y) * W) * 4, in + (size_t)y * w * 4, (size_t)w * 4);
    return out;
}
static bool rgba_flip_rows(unsigned char *buf, int w, int h) {   // the same, in place, for a page that needs no padding (no second 256 MiB buffer)
    size_t rb = (size_t)w * 4; unsigned char *tmp = malloc(rb); if (!tmp) return false;
    for (int y = 0; y < h / 2; y++) { unsigned char *a = buf + (size_t)y * rb, *b = buf + (size_t)(h - 1 - y) * rb; memcpy(tmp, a, rb); memcpy(a, b, rb); memcpy(b, tmp, rb); }
    free(tmp); return true;
}
typedef struct { char magic[8]; uint32_t w, h, format, size, decl_w, decl_h; } texhdr_t;   // cache file (BD2TEX02): header + raw GPU blocks
typedef struct { char magic[8]; uint32_t w, h, format, size, decl_w, decl_h, enc, reserved; } texhdr3_t;   // BD2TEX03 (0.6.8): + the encoder that made it
static void tex_cache_path(const unsigned char *png, size_t n, char *out, size_t cap) {   // keyed by the PNG bytes (core/texcache.c)
    char name[33]; bd2_tc_key(png, n, name); bd2_tc_file(bd2ml_base_dir(), name, out, cap);
}
static void tex_cache_mkdir(void) {   // also sweeps cache files of older layouts once per process
    static bool done; if (done) return; done = true;
    char p[1300]; snprintf(p, sizeof p, "%s/cache", bd2ml_base_dir()); mkdir(p, 0755); snprintf(p, sizeof p, "%s/cache/tex", bd2ml_base_dir()); mkdir(p, 0755);
    DIR *d = opendir(p); if (!d) return; struct dirent *e; int swept = 0;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.' || !has_suffix_ci(e->d_name, ".tex")) continue;
        char f[1400]; snprintf(f, sizeof f, "%s/%s", p, e->d_name);
        FILE *fp = fopen(f, "rb"); char magic[8] = ""; if (fp) { if (fread(magic, 1, 8, fp) != 8) magic[0] = 0; fclose(fp); }
        if (memcmp(magic, "BD2TEX02", 8) && memcmp(magic, "BD2TEX03", 8)) { unlink(f); swept++; }   // 0.6.9: TEX03 (ASTC bake) stays
    }
    closedir(d);
    if (swept) LOG(TEX, "cache: removed %d file(s) of an older layout", swept);
}
// ---- the game's Spine and a mod's (0.8.1). A game update can move the game to a newer Spine (2.39.10: 4.1 -> 4.2), whose
// reader takes neither the binary nor, faithfully, the JSON of the older one. The loader knows which Spine the game
// carries from the classes it has (resolve_all), reads the version a mod's skeleton file names, and converts an older
// skeleton to the game's format before the game's reader sees it (core/skelconv.c: 4.1 -> 4.2). The data is carried
// over exactly; how the game's runtime poses it is the runtime's business (see bd2ml_mod_t.compat).
static atomic_int g_game_spine;
int bd2_game_spine(void) { return atomic_load(&g_game_spine); }
static int skel_file_version(const char *path, bool *is_json) {   // reads the head of the file: 4 KiB, 64 KiB for a JSON that says nothing there
    bool isj = false; int v = 0; FILE *f = fopen(path, "rb"); if (!f) { if (is_json) *is_json = has_suffix_ci(path, ".json"); return 0; }
    unsigned char *b = malloc(65536);
    if (b) {
        size_t n = fread(b, 1, 4096, f); v = bd2_skel_version(b, n, &isj);
        if (!v && isj && n == 4096) { n += fread(b + n, 1, 65536 - 4096, f); v = bd2_skel_version(b, n, &isj); }
        free(b);
    }
    fclose(f); if (is_json) *is_json = isj; return v;
}
static char *find_file_with_ext(const char *dir, const char *ext);
static char *mod_skel_file(const char *folder) {   // the skeleton a mod folder loads: its JSON when it has one, else its .skel (build_mod_objects)
    char *p = find_file_with_ext(folder, ".json"); return p ? p : find_file_with_ext(folder, ".skel");
}
int bd2_mod_skel_version(const char *folder) { char *p = mod_skel_file(folder); int v = p ? skel_file_version(p, NULL) : 0; free(p); return v; }
// What a skeleton file needs before the game's reader takes it.
typedef enum { SK_ASIS,     // nothing: the game's own format, a file that names no version, or a game whose Spine is not known
               SK_OPT,      // a Spine 4.1 JSON on a game that runs 4.1: the bake may turn it into the binary, which loads faster (convert_skel)
               SK_MUST,     // made for an older Spine that this build converts: it must be converted
               SK_NOCONV,   // made for an older Spine that this build cannot convert
               SK_NEWER     // made for a newer Spine than the game runs
} skel_need_t;
static skel_need_t skel_need(int ver, bool is_json, int game) {
    if (!game || !ver) return SK_ASIS;
    if (ver > game) return SK_NEWER;
    if (ver < game) return (ver == 401 && game == 402) ? SK_MUST : SK_NOCONV;
    return is_json && ver == 401 ? SK_OPT : SK_ASIS;   // 4.1 is the only binary skelconv writes from a JSON
}
// The binary the game takes for a skeleton file: for SK_OPT the Spine 4.1 binary of a 4.1 JSON, for SK_MUST the Spine
// 4.2 binary of a 4.1 JSON or .skel. Returns the converters' codes: 0 with a malloc'd *out, 1 broken input, 2 the
// binary format cannot carry it. *restated gets the meshes whose hull count was restated for the 4.2 reader.
static int skel_convert(const unsigned char *src, size_t n, bool is_json, skel_need_t need, unsigned char **out, size_t *outn,
                        char *err, size_t errcap, size_t *peak, int *restated) {
    unsigned char *b41 = NULL; size_t n41 = 0, pk = 0, pk2 = 0; int rs = 0, rc;
    if (restated) *restated = 0; if (peak) *peak = 0;
    if (is_json) {
        rc = bd2_skel_convert(src, n, true, &b41, &n41, err, errcap, &pk);
        if (rc) return rc;
        if (need != SK_MUST) { *out = b41; *outn = n41; if (peak) *peak = pk; return 0; }
    }
    rc = bd2_skel_41to42(is_json ? b41 : src, is_json ? n41 : n, out, outn, err, errcap, &rs, &pk2);
    free(b41);
    if (restated) *restated = rs; if (peak) *peak = pk > n41 + pk2 ? pk : n41 + pk2;
    return rc;
}
// ---- the skeleton cache (0.6.12): cache/skel/<key>.skel holds the Spine binary made from a mod's skeleton file
// (core/skelconv.c): the binary of a JSON, and since 0.8.1 the game's Spine made from an older one's JSON or .skel. The
// key is the file's size, mtime and path inside Documents (0.7.1: before,
// the absolute path, which changes when a phone installs the app again, so every update converted everything again) and
// the Spine the binary is in (0.8.1); the header repeats them, so a stale entry is never used and the sweep can drop
// it. skel_size 0 = an entry that says the file cannot be converted (rc 1 broken, 2 unsupported): the bake does not
// parse it again.
typedef bd2_skelhdr_t skelhdr_t;   // core/texcache.h: "BD2SKEL3", the file's path inside Documents, then the binary
#define SKEL_MAGIC BD2_SKEL_MAGIC
static void skel_cache_path(const char *json, const struct stat *st, int target, char *out, size_t cap) {
    char rel[1300]; bd2_tc_rel(bd2ml_base_dir(), json, rel, sizeof rel);
    char key[1500]; int n = snprintf(key, sizeof key, "%lld %lld %s %d", (long long)st->st_size, (long long)st->st_mtime, rel, target);
    unsigned char md[CC_SHA256_DIGEST_LENGTH]; CC_SHA256(key, (CC_LONG)(n < (int)sizeof key ? n : (int)sizeof key - 1), md);
    char hex[33]; for (int i = 0; i < 16; i++) snprintf(hex + i * 2, 3, "%02x", md[i]);
    snprintf(out, cap, "%s/cache/skel/%s.skel", bd2ml_base_dir(), hex);
}
static void skel_cache_mkdir(void) {
    static bool done; if (done) return; done = true;
    char p[1300]; snprintf(p, sizeof p, "%s/cache", bd2ml_base_dir()); mkdir(p, 0755); snprintf(p, sizeof p, "%s/cache/skel", bd2ml_base_dir()); mkdir(p, 0755);
}
static int skel_cache_state(const char *json, const struct stat *st, int target) {   // 0 no entry, 1 a binary, -1 an entry that says the file cannot be converted
    char path[1400]; skel_cache_path(json, st, target, path, sizeof path);
    FILE *f = fopen(path, "rb"); if (!f) return 0;
    skelhdr_t hd; struct stat cs; bool ok = fread(&hd, sizeof hd, 1, f) == 1 && fstat(fileno(f), &cs) == 0; fclose(f);
    if (!ok || memcmp(hd.magic, SKEL_MAGIC, 8) || hd.target != (uint32_t)target || hd.json_size != (int64_t)st->st_size || hd.json_mtime != (int64_t)st->st_mtime || (off_t)hd.hdr_len + (off_t)hd.skel_size != cs.st_size) return 0;
    return hd.skel_size ? 1 : -1;
}
static int skel_cache_read(const char *json, const struct stat *st, int target, unsigned char **out, size_t *len) {   // like skel_cache_state; 1 = *out (malloc'd) holds the binary
    char path[1400]; skel_cache_path(json, st, target, path, sizeof path);
    size_t n; unsigned char *b = read_file(path, &n); if (!b) return 0;
    skelhdr_t hd; if (n < sizeof hd) { free(b); return 0; } memcpy(&hd, b, sizeof hd);
    if (memcmp(hd.magic, SKEL_MAGIC, 8) || hd.target != (uint32_t)target || hd.json_size != (int64_t)st->st_size || hd.json_mtime != (int64_t)st->st_mtime || (size_t)hd.hdr_len + hd.skel_size != n) { free(b); return 0; }
    if (!hd.skel_size) { free(b); return -1; }
    memmove(b, b + hd.hdr_len, hd.skel_size); *out = b; *len = hd.skel_size; return 1;
}
static bool skel_cache_write(const char *json, const struct stat *st, int target, const unsigned char *skel, size_t len, int rc, int restated) {   // rc 0 with the binary, 1 | 2 with none
    char path[1400], tmp[1420]; skel_cache_path(json, st, target, path, sizeof path); snprintf(tmp, sizeof tmp, "%s.tmp.%d", path, (int)(rc_now_ms() & 0xffff));   // the bake and a load may write the same entry
    char rel[1300]; bd2_tc_rel(bd2ml_base_dir(), json, rel, sizeof rel);
    skelhdr_t hd; memset(&hd, 0, sizeof hd); memcpy(hd.magic, SKEL_MAGIC, 8); hd.path_len = (uint32_t)strlen(rel); hd.hdr_len = (uint32_t)(sizeof hd + hd.path_len);
    hd.json_size = (int64_t)st->st_size; hd.json_mtime = (int64_t)st->st_mtime; hd.skel_size = (uint32_t)len; hd.rc = (uint32_t)rc; hd.target = (uint32_t)target; hd.restated = (uint32_t)restated;
    FILE *f = fopen(tmp, "wb"); if (!f) return false;
    bool ok = fwrite(&hd, sizeof hd, 1, f) == 1 && fwrite(rel, 1, hd.path_len, f) == hd.path_len && (!len || fwrite(skel, 1, len, f) == len);
    ok = fclose(f) == 0 && ok;
    if (!ok || rename(tmp, path) != 0) { unlink(tmp); return false; }
    return true;
}
static int skel_cache_sweep(void) {   // every pass (0.7.1; before, once per process): entries whose file is gone or changed, those made for another Spine than the game runs now (0.8.1), and leftovers
    char p[1300]; snprintf(p, sizeof p, "%s/cache/skel", bd2ml_base_dir()); DIR *d = opendir(p); if (!d) return 0; struct dirent *e; int swept = 0;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char f[1400]; snprintf(f, sizeof f, "%s/%s", p, e->d_name); bool keep = false;
        if (has_suffix_ci(e->d_name, ".skel")) {
            FILE *fp = fopen(f, "rb"); skelhdr_t hd; char json[1300];
            if (fp) {
                if (fread(&hd, sizeof hd, 1, fp) == 1 && !memcmp(hd.magic, SKEL_MAGIC, 8) && hd.path_len < sizeof json && fread(json, 1, hd.path_len, fp) == hd.path_len) {
                    json[hd.path_len] = 0; char abs[1600];
                    if (json[0] == '/') snprintf(abs, sizeof abs, "%s", json); else snprintf(abs, sizeof abs, "%s/%s", bd2ml_base_dir(), json);
                    struct stat st; int game = bd2_game_spine();
                    keep = stat(abs, &st) == 0 && (int64_t)st.st_size == hd.json_size && (int64_t)st.st_mtime == hd.json_mtime
                        && game && hd.target == (uint32_t)game;   // after a game update the binaries of the old Spine are of no use
                }
                fclose(fp);
            }
        }
        if (!keep) { unlink(f); swept++; }
    }
    closedir(d); return swept;
}
static void objs_drop_last(bd2_objs_t *o, Il2CppObject *obj) {   // undo objs_keep for a half-built object (and destroy it)
    if (o->n > 0) { handle_free(o->h[--o->n]); }
    if (obj && R.Object_Destroy1) { set_hide_flags(obj, HF_NONE); void *a[1] = { obj }; invoke(R.Object_Destroy1, NULL, a, "Object.Destroy"); }
}
static Il2CppObject *tex_from_cache(const char *path, const char *name, bd2_objs_t *keep, int *decl_w, int *decl_h) {   // NULL: no usable cache file
    // The file is mapped, not read into a buffer (0.6.9): its pages are clean file-backed memory, which iOS leaves
    // out of the footprint, and the engine copies the blocks out of the mapping once.
    int fd = open(path, O_RDONLY); if (fd < 0) return NULL;
    struct stat st; if (fstat(fd, &st) || st.st_size < (off_t)sizeof(texhdr_t) || st.st_size > (off_t)((256u << 20) + sizeof(texhdr3_t))) { close(fd); unlink(path); return NULL; }
    size_t len = (size_t)st.st_size;
    void *map = mmap(NULL, len, PROT_READ, MAP_PRIVATE | MAP_FILE, fd, 0); close(fd);
    if (map == MAP_FAILED) return NULL;
    const unsigned char *b = map; texhdr3_t hd; memset(&hd, 0, sizeof hd); size_t off = 0; bool ok = true;
    if (len >= sizeof(texhdr3_t) && !memcmp(b, "BD2TEX03", 8)) { memcpy(&hd, b, sizeof hd); off = sizeof hd; }
    else if (!memcmp(b, "BD2TEX02", 8)) { texhdr_t h2; memcpy(&h2, b, sizeof h2); hd.w = h2.w; hd.h = h2.h; hd.format = h2.format; hd.size = h2.size; hd.decl_w = h2.decl_w; hd.decl_h = h2.decl_h; off = sizeof h2; }
    else ok = false;
    ok = ok && hd.w && hd.h && hd.size && hd.size < (256u << 20) && off + hd.size <= len;
    if (!ok || !tex_format_supported((int32_t)hd.format)) { munmap(map, len); unlink(path); return NULL; }
    int32_t w = (int32_t)hd.w, h = (int32_t)hd.h, fmt = (int32_t)hd.format; bool mip = false; void *ca[4] = { &w, &h, &fmt, &mip };
    Il2CppObject *tex = new_object(R.Texture2D, R.Texture2D_ctor4, ca, "Texture2D(int,int,TextureFormat,bool)");
    if (!tex) { munmap(map, len); return NULL; }
    objs_keep(keep, tex);
    void *ptr = (unsigned char *)map + off; int32_t sz = (int32_t)hd.size; void *la[2] = { &ptr, &sz };
    uint64_t t0 = rc_now_ms();
    bool loaded = invoke_noexc(R.Texture2D_LoadRawTextureDataPtr, tex, la, "Texture2D.LoadRawTextureData");
    TM.ms_read += rc_now_ms() - t0;
    munmap(map, len);
    if (!loaded) { objs_drop_last(keep, tex); unlink(path); TM.refused_pages++; LOGC(1, "page '%s': the cached blocks were rejected by the engine; rebuilt from the PNG", name); return NULL; }
    t0 = rc_now_ms();
    bool upd = false, drop = true; void *aa[2] = { &upd, &drop }; invoke(R.Texture2D_Apply2, tex, aa, "Texture2D.Apply(false, true)");
    TM.ms_apply += rc_now_ms() - t0;
    keep->bytes += hd.size; TM.hits++;
    if (decl_w) *decl_w = (int)hd.decl_w;
    if (decl_h) *decl_h = (int)hd.decl_h;
    set_object_name(tex, name);
    return tex;
}
// Compress the RGBA32 texture in place (hq = the slow, better encoder) and, when the engine gave a compressed format,
// write the raw blocks to `path` (BD2TEX02; the declared page size travels with them). Returns the format, 0 when the
// page was left uncompressed; *bytes becomes the resident size of the blocks.
static int32_t tex_compress_cache(Il2CppObject *tex, int w, int h, int decl_w, int decl_h, const char *path, bool hq, size_t *bytes) {
    void *cq[1] = { &hq }; invoke(R.Texture2D_Compress, tex, cq, "Texture2D.Compress");
    int32_t f = unbox_i32(invoke(R.Texture2D_get_format, tex, NULL, "Texture2D.get_format"));
    if (f == 0 || f == 3 || f == 4 || f == 5) return 0;
    Il2CppArray *raw = (Il2CppArray *)invoke(R.Texture2D_GetRawTextureData, tex, NULL, "Texture2D.GetRawTextureData");
    if (raw && raw->max_length > 0) {
        *bytes = (size_t)raw->max_length;
        if (path && *path) {
            texhdr_t hd; memcpy(hd.magic, "BD2TEX02", 8); hd.w = (uint32_t)w; hd.h = (uint32_t)h; hd.format = (uint32_t)f; hd.size = (uint32_t)*bytes; hd.decl_w = (uint32_t)decl_w; hd.decl_h = (uint32_t)decl_h;
            unsigned char *blob = malloc(sizeof hd + *bytes);
            if (blob) { memcpy(blob, &hd, sizeof hd); memcpy(blob + sizeof hd, ARRAY_DATA(raw), *bytes); icon_write(path, blob, sizeof hd + *bytes); free(blob); }
        }
    }
    return f;
}
// ---- ASTC through the system encoder (0.6.8). ImageIO writes ".astc" (UTI org.khronos.astc) with Apple's own
// texture encoder: 10-35 ms for a 2048²-4096² page on the Mac, internally spread over every core, the same 8 bits
// per texel as ETC2 and visually on par with Arm's reference encoder at the pace that would take seconds (measured
// 2026-11-01 on three real pages: the extra error sits on sprite outlines and under transparent texels). Input: the
// page as top-down straight-alpha RGBA8, already padded to the block size on the right and below; the encoder writes
// the block rows bottom-up relative to that, which is exactly the layout Unity's LoadRawTextureData expects, so no
// flip is needed on this path. Output: the raw blocks (the 16-byte .astc header checked and dropped).
#define ASTC_MAGIC0 0x13
#define TEX_ENC_APPLE 1   // cache header `enc`: the system ASTC encoder
static bool tex_astc_encode(const unsigned char *topdown, int W, int H, int block, unsigned char **blocks, size_t *len) {
    *blocks = NULL; *len = 0;
    if (W % block || H % block) return false;
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB(); if (!cs) return false;
    CGDataProviderRef dp = CGDataProviderCreateWithData(NULL, topdown, (size_t)W * H * 4, NULL);
    CGImageRef img = dp ? CGImageCreate((size_t)W, (size_t)H, 8, 32, (size_t)W * 4, cs, kCGImageAlphaLast | kCGBitmapByteOrderDefault, dp, NULL, false, kCGRenderingIntentDefault) : NULL;
    CFMutableDataRef out = img ? CFDataCreateMutable(NULL, 0) : NULL;
    CGImageDestinationRef dst = out ? CGImageDestinationCreateWithData(out, CFSTR("org.khronos.astc"), 1, NULL) : NULL;
    bool ok = false;
    if (dst) {
        CFMutableDictionaryRef props = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        // the key and its values are plain strings equal to their own names (checked on macOS 26); 4x4 is also the encoder's default
        CFDictionarySetValue(props, CFSTR("kCGImagePropertyASTCBlockSize"), block == 8 ? CFSTR("kCGImagePropertyASTCBlockSize8x8") : CFSTR("kCGImagePropertyASTCBlockSize4x4"));
        CGImageDestinationAddImage(dst, img, props);
        ok = CGImageDestinationFinalize(dst);
        CFRelease(props); CFRelease(dst);
    }
    if (ok) {
        const uint8_t *p = CFDataGetBytePtr(out); size_t L = (size_t)CFDataGetLength(out);
        size_t want = (size_t)(W / block) * (size_t)(H / block) * 16;
        unsigned dx = L >= 16 ? (unsigned)(p[7] | p[8] << 8 | p[9] << 16) : 0, dy = L >= 16 ? (unsigned)(p[10] | p[11] << 8 | p[12] << 16) : 0;
        if (L == 16 + want && p[0] == ASTC_MAGIC0 && p[4] == block && p[5] == block && dx == (unsigned)W && dy == (unsigned)H) {
            *blocks = malloc(want); if (*blocks) { memcpy(*blocks, p + 16, want); *len = want; }
        }
        ok = *blocks != NULL;
    }
    if (out) CFRelease(out);
    if (img) CGImageRelease(img);
    if (dp) CGDataProviderRelease(dp);
    CGColorSpaceRelease(cs);
    return ok;
}
// Top-down RGBA8 padded to W x H (transparent on the right and below). In place when nothing needs padding.
static unsigned char *rgba_pad_topdown(unsigned char *in, int w, int h, int W, int H) {
    if (W == w && H == h) return in;
    unsigned char *out = calloc((size_t)W * H, 4); if (!out) { free(in); return NULL; }
    for (int y = 0; y < h; y++) memcpy(out + (size_t)y * W * 4, in + (size_t)y * w * 4, (size_t)w * 4);
    free(in); return out;
}
static int tex_astc_format(int block) { return block == 8 ? 51 : 48; }   // TextureFormat.ASTC_8x8 / ASTC_4x4
// Decoded page -> ASTC blocks + the cache file: the whole CPU side of a page, usable from any thread.
// `rgba` (top-down, tightly packed w x h) is consumed. Returns the blocks (W x H in *W/*H) or NULL.
static unsigned char *tex_page_to_astc(unsigned char *rgba, int w, int h, int block, int *W, int *H, size_t *len) {
    *W = (w + block - 1) / block * block; *H = (h + block - 1) / block * block;
    unsigned char *pad = rgba_pad_topdown(rgba, w, h, *W, *H); if (!pad) return NULL;
    unsigned char *blocks = NULL; bool ok = tex_astc_encode(pad, *W, *H, block, &blocks, len); free(pad);
    return ok ? blocks : NULL;
}
static void tex_cache_write(const char *path, int W, int H, int fmt, const unsigned char *blocks, size_t len, int decl_w, int decl_h, int enc) {
    if (!path || !*path) return;
    texhdr3_t hd; memset(&hd, 0, sizeof hd); memcpy(hd.magic, "BD2TEX03", 8); hd.w = (uint32_t)W; hd.h = (uint32_t)H; hd.format = (uint32_t)fmt; hd.size = (uint32_t)len; hd.decl_w = (uint32_t)decl_w; hd.decl_h = (uint32_t)decl_h; hd.enc = (uint32_t)enc;
    unsigned char *blob = malloc(sizeof hd + len); if (!blob) return;
    memcpy(blob, &hd, sizeof hd); memcpy(blob + sizeof hd, blocks, len); icon_write(path, blob, sizeof hd + len); free(blob);
}
// Texture2D from compressed blocks (main thread): new Texture2D(w, h, format, false) + LoadRawTextureData + Apply(false, true).
static Il2CppObject *tex_from_blocks(const unsigned char *blocks, size_t len, int W, int H, int fmt, const char *name, bd2_objs_t *keep) {
    int32_t w = W, h = H, f = fmt; bool mip = false; void *ca[4] = { &w, &h, &f, &mip };
    Il2CppObject *tex = new_object(R.Texture2D, R.Texture2D_ctor4, ca, "Texture2D(int,int,TextureFormat,bool)"); if (!tex) return NULL;
    objs_keep(keep, tex);
    void *ptr = (void *)blocks; int32_t sz = (int32_t)len; void *la[2] = { &ptr, &sz };
    if (!invoke_noexc(R.Texture2D_LoadRawTextureDataPtr, tex, la, "Texture2D.LoadRawTextureData")) { objs_drop_last(keep, tex); return NULL; }
    bool upd = false, drop = true; void *aa[2] = { &upd, &drop }; invoke(R.Texture2D_Apply2, tex, aa, "Texture2D.Apply(false, true)");
    keep->bytes += len; set_object_name(tex, name);
    return tex;
}
static void tex_astc_probe(void) {   // main thread, once the engine is up: can this device sample the ASTC block size in use?
    if (TM.astc_probed || !atomic_load(&g_resolved)) return;
    TM.astc_probed = true;
    TM.astc_ok = R.Texture2D_LoadRawTextureDataPtr && R.Texture2D_Apply2 && tex_format_supported(tex_astc_format(TM.astc_block));
    LOGL(TM.astc_ok ? 0 : 1, TEX, "ASTC %dx%d: %s on this device; compressed pages use %s", TM.astc_block, TM.astc_block, TM.astc_ok ? "supported" : "NOT supported", TM.astc_ok ? "the system encoder" : "Texture2D.Compress (ETC2)");
}
// `decl_w/decl_h` (atlas pages only; NULL for a texture that is not an atlas page) receive the page size to declare
// in the atlas when the texture was padded or downscaled, else 0. A texture that cannot be padded (no atlas) and is
// not a multiple of 4 stays RGBA32.
static Il2CppObject *make_texture_from_png(const unsigned char *png, size_t n, const char *name, bd2_objs_t *keep, int *decl_w, int *decl_h) {
    if (decl_w) *decl_w = 0;
    if (decl_h) *decl_h = 0;
    bool want = tex_compress_wanted(), canPad = decl_w && decl_h;
    int pw = 0, ph = 0; png_dims(png, n, &pw, &ph);   // the PNG's own size, for the atlas page size to declare
    tex_settings_refresh(false); tex_astc_probe();
    bool cpu = want && R.Texture2D_LoadRawTextureDataPtr && R.Texture2D_Apply2;
    char path[1400] = "";
    if (want) {
        tex_cache_mkdir(); tex_cache_path(png, n, path, sizeof path);
        Il2CppObject *cached = tex_from_cache(path, name, keep, decl_w, decl_h);
        if (cached) return cached;
        TM.misses++;
    }
    int32_t w = 1, h = 1, fmt = 4 /* RGBA32 */; bool mip = false;
    size_t bytes = 0; Il2CppObject *tex = NULL; bool rawLoaded = false, compressThis = want;
    int ow = 0, oh = 0;
    unsigned char *rgba = cpu ? png_decode_rgba(png, n, false, &pw, &ph, &ow, &oh) : NULL;
    if (rgba && want && TM.astc_ok && canPad) {   // the ASTC path: pad top-down, the system encoder, blocks straight into the texture and the cache
        int block = TM.astc_block, W = 0, H = 0; size_t len = 0;
        unsigned char *blocks = tex_page_to_astc(rgba, ow, oh, block, &W, &H, &len); rgba = NULL;   // consumed either way
        if (blocks) {
            if (W != ow || H != oh) TM.padded_pages++;
            int dW = (W != pw || H != ph) ? W : 0, dH = (W != pw || H != ph) ? H : 0;
            if (dW) { *decl_w = dW; *decl_h = dH; }
            tex = tex_from_blocks(blocks, len, W, H, tex_astc_format(block), name, keep);
            if (tex) { tex_cache_write(path, W, H, tex_astc_format(block), blocks, len, dW, dH, TEX_ENC_APPLE); if (++TM.compressed_pages == 1) LOG(TEX, "encoder: system ASTC %dx%d: a %dx%d page is %zu KiB instead of %zu (blocks cached under cache/tex)", block, block, W, H, len >> 10, ((size_t)W * (size_t)H * 4) >> 10); }
            else { TM.refused_pages++; LOGC(2, "page '%s' (%dx%d): the engine refused the ASTC blocks", name, W, H); }
            free(blocks);
            return tex;
        }
        if (++TM.uncompressed_pages <= 8) LOGC(1, "page '%s' (%dx%d): the system ASTC encoder failed; ImageConversion.LoadImage + Texture2D.Compress used", name, ow, oh);
    }
    if (rgba) {
        int W = ow, H = oh;
        if (want && canPad) { W = (ow + 3) & ~3; H = (oh + 3) & ~3; if (W != ow || H != oh) TM.padded_pages++; }
        if (want && (W % 4 || H % 4)) compressThis = false;
        unsigned char *uni;
        if (W == ow && H == oh) { if (!rgba_flip_rows(rgba, ow, oh)) { free(rgba); return NULL; } uni = rgba; }
        else { uni = rgba_to_unity(rgba, ow, oh, W, H); free(rgba); }
        if (!uni) return NULL;
        w = W; h = H; void *ca[4] = { &w, &h, &fmt, &mip };
        tex = new_object(R.Texture2D, R.Texture2D_ctor4, ca, "Texture2D(int,int,TextureFormat,bool)");
        if (!tex) { free(uni); return NULL; }
        objs_keep(keep, tex);   // also on failure below: a retired set takes the half-built texture with it
        void *ptr = uni; int32_t sz = (int32_t)((size_t)W * H * 4); void *la[2] = { &ptr, &sz };
        bool loaded = invoke_noexc(R.Texture2D_LoadRawTextureDataPtr, tex, la, "Texture2D.LoadRawTextureData");
        free(uni);
        if (!loaded) { TM.refused_pages++; LOGC(2, "page '%s' (%dx%d): Texture2D.LoadRawTextureData failed", name, W, H); return NULL; }
        bytes = (size_t)W * H * 4; rawLoaded = true;
        if (canPad && (W != pw || H != ph)) { *decl_w = W; *decl_h = H; }
    } else {
        if (cpu) { static int warned; if (warned++ < 4) LOGC(1, "page '%s': ImageIO could not decode it; ImageConversion.LoadImage used (no padding for this page)", name); }
        Il2CppArray *arr = il2cpp_array_new(R.Byte, n); memcpy(ARRAY_DATA(arr), png, n);
        void *ca[4] = { &w, &h, &fmt, &mip };
        tex = new_object(R.Texture2D, R.Texture2D_ctor4, ca, "Texture2D(int,int,TextureFormat,bool)"); if (!tex) return NULL;
        objs_keep(keep, tex);
        bool nonReadable = !want; void *la[3] = { tex, arr, &nonReadable };   // compression needs the CPU copy for a moment
        Il2CppObject *ok = invoke(R.ImageConversion_LoadImage3, NULL, la, "ImageConversion.LoadImage");
        if (!ok || !*(bool *)il2cpp_object_unbox(ok)) { TM.refused_pages++; LOGC(2, "page '%s': ImageConversion.LoadImage failed (not an image the engine reads)", name); return NULL; }
        w = call_i32(tex, "get_width"); h = call_i32(tex, "get_height");
        bytes = (size_t)w * (size_t)h * 4;
        if (want && (w % 4 || h % 4)) compressThis = false;
    }
    if (want && compressThis) {
        size_t cb = bytes; int32_t f = tex_compress_cache(tex, w, h, decl_w ? *decl_w : 0, decl_h ? *decl_h : 0, path, false, &cb);
        if (f) { bytes = cb; if (++TM.compressed_pages == 1) LOG(TEX, "encoder: Texture2D.Compress gives %s: a %dx%d page is %zu KiB instead of %zu (raw blocks cached under cache/tex)", tex_format_name(f), w, h, bytes >> 10, ((size_t)w * (size_t)h * 4) >> 10); }
        else if (++TM.uncompressed_pages <= 8) LOGC(1, "page '%s' (%dx%d): Texture2D.Compress left it RGBA32", name, w, h);
        bool upd = false, drop = true; void *aa[2] = { &upd, &drop }; invoke(R.Texture2D_Apply2, tex, aa, "Texture2D.Apply(false, true)");   // CPU copy dropped
    } else {
        TM.raw_pages++;
        if (want && ++TM.uncompressed_pages <= 8) LOGC(0, "texture '%s' (%dx%d): not a multiple of 4 and not an atlas page; stays uncompressed", name, w, h);
        if (rawLoaded) { bool upd = false, drop = true; void *aa[2] = { &upd, &drop }; invoke(R.Texture2D_Apply2, tex, aa, "Texture2D.Apply(false, true)"); }
    }
    keep->bytes += bytes;
    set_object_name(tex, name);
    return tex;
}
// Rewrites the page "size:" entries of an atlas for pages whose texture was padded or downscaled (dw/dh != 0): the
// regions keep their original pixel coordinates and the declared page size becomes the padded full-resolution size,
// so UV = x / page.width is exact whatever the texture's real resolution. Spine takes the declared size whenever the
// atlas has one (MaterialsTextureLoader only falls back to the texture's size when it is 0).
static bool atlas_header_has_size(const char *p) {   // p: the text right after a page line
    while (*p) {
        const char *nl = strchr(p, '\n'); size_t l = nl ? (size_t)(nl - p) : strlen(p);
        const char *s = p; while (l && (*s == ' ' || *s == '\t')) { s++; l--; }
        while (l && (s[l - 1] == ' ' || s[l - 1] == '\t' || s[l - 1] == '\r')) l--;
        const char *colon = memchr(s, ':', l);
        if (!l || !colon || (l > 4 && !strncasecmp(s + l - 4, ".png", 4))) return false;   // blank line, region name or next page
        size_t kl = (size_t)(colon - s); while (kl && (s[kl - 1] == ' ' || s[kl - 1] == '\t')) kl--;
        if (kl == 4 && !strncasecmp(s, "size", 4)) return true;
        if (!nl) return false;
        p = nl + 1;
    }
    return false;
}
static char *atlas_patch_sizes(const char *txt, int np, const int *dw, const int *dh) {
    size_t cap = strlen(txt) + (size_t)np * 48 + 16; char *out = malloc(cap); if (!out) return NULL;
    size_t o = 0; int page = -1; bool inHeader = false;
    const char *p = txt;
    while (*p) {
        const char *nl = strchr(p, '\n'); size_t len = nl ? (size_t)(nl - p) + 1 : strlen(p);   // the line with its newline
        const char *s = p; size_t l = nl ? (size_t)(nl - p) : len;
        while (l && (*s == ' ' || *s == '\t')) { s++; l--; }
        while (l && (s[l - 1] == ' ' || s[l - 1] == '\t' || s[l - 1] == '\r')) l--;
        const char *colon = memchr(s, ':', l);
        bool isPage = l > 4 && !strncasecmp(s + l - 4, ".png", 4);
        if (isPage) { page++; inHeader = page < np && dw[page] > 0 && dh[page] > 0; }
        else if (inHeader && (!l || !colon)) inHeader = false;   // blank line or a region name ends the page header
        if (inHeader && !isPage && colon) {
            size_t kl = (size_t)(colon - s); while (kl && (s[kl - 1] == ' ' || s[kl - 1] == '\t')) kl--;
            if (kl == 4 && !strncasecmp(s, "size", 4)) { o += (size_t)snprintf(out + o, cap - o, "size: %d,%d\n", dw[page], dh[page]); p += len; continue; }
        }
        if (o + len < cap) { memcpy(out + o, p, len); o += len; }
        if (isPage && inHeader && !atlas_header_has_size(p + len)) o += (size_t)snprintf(out + o, cap - o, "size: %d,%d\n", dw[page], dh[page]);
        p += len;
    }
    out[o < cap ? o : cap - 1] = 0;
    return out;
}
// Shader.Find touches the Unity engine, so it must run lazily from inside a hook (engine fully up),
// never from the il2cpp_init hook (engine not initialized yet -> crash).
static bool ensure_shader(void) {
    if (R.spineShader) return true;
    Il2CppString *sn = il2cpp_string_new("UI/Default"); void *a[1] = { sn };
    R.spineShader = invoke(R.Shader_Find, NULL, a, "Shader.Find");
    if (!R.spineShader) { static bool told; if (!told) { told = true; LOGE(LOAD, "Shader.Find(UI/Default) returned NULL: mod pages get no material, so no mod can load"); } return false; }
    R.spineShaderHandle = il2cpp_gchandle_new(R.spineShader, false);
    return true;
}
static Il2CppObject *make_material(Il2CppObject *tex, bd2_objs_t *keep) {
    if (!ensure_shader()) return NULL;
    void *a[1] = { R.spineShader };
    Il2CppObject *mat = new_object(R.Material, R.Material_ctor, a, "Material(Shader)"); if (!mat) return NULL;
    objs_keep(keep, mat);
    void *b[1] = { tex }; invoke(R.Material_set_mainTexture, mat, b, "Material.set_mainTexture");
    return mat;
}

// <folder>/<name>.modfile, matched without regard to case (the registry lower-cases the stem).
static char *find_modfile(const char *dir, const char *mname) {
    DIR *d = opendir(dir); if (!d) return NULL; struct dirent *e; char *found = NULL;
    size_t ml = strlen(mname);
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.' || !has_suffix_ci(e->d_name, ".modfile")) continue;
        if (strlen(e->d_name) == ml + 8 && strncasecmp(e->d_name, mname, ml) == 0) { found = strdup(e->d_name); break; }
    }
    closedir(d); if (!found) return NULL;
    size_t len = strlen(dir) + strlen(found) + 2; char *p = malloc(len); snprintf(p, len, "%s/%s", dir, found); free(found); return p;
}
// <folder>/textures/<asset>, matched without regard to case (mod packs do not keep the case of the names a rule uses).
static char *find_texture_file(const char *dir, const char *asset) {
    char tdir[1300]; snprintf(tdir, sizeof tdir, "%s/textures", dir);
    DIR *d = opendir(tdir); if (!d) return NULL; struct dirent *e; char *found = NULL;
    while ((e = readdir(d))) { if (e->d_name[0] != '.' && strcasecmp(e->d_name, asset) == 0) { found = strdup(e->d_name); break; } }
    closedir(d); if (!found) return NULL;
    size_t len = strlen(tdir) + strlen(found) + 2; char *p = malloc(len); snprintf(p, len, "%s/%s", tdir, found); free(found); return p;
}
// Builds the Texture2D of every rule that names a PNG in textures/.
static int g_rule_textures;   // counted for the load line
static void load_rules_textures(const char *mname, const char *folder, bd2_objrule_t *rules, int n, bd2_objs_t *keep) {
    for (int i = 0; i < n; i++) {
        bd2_objrule_t *r = &rules[i];
        if (!r->asset || !*r->asset || r->tex) continue;
        char *path = find_texture_file(folder, r->asset);
        if (!path) { LOGW(SCENE, "%s: rule '%s': textures/%s not found; the game's texture stays", mname, r->original ? r->original : "?", r->asset); continue; }
        size_t pn; unsigned char *pb = read_file(path, &pn);
        if (pb) { r->tex = make_texture_from_png(pb, pn, r->asset, keep, NULL, NULL); free(pb); }
        if (r->tex) g_rule_textures++; else LOGE(SCENE, "%s: rule '%s': textures/%s could not be loaded; the game's texture stays", mname, r->original ? r->original : "?", r->asset);
        free(path);
    }
}
static void load_rule_textures(const char *mname, const char *folder, bd2_tweaks_t *tw, bd2_objs_t *keep) {
    for (int i = 0; i < tw->n; i++) {
        load_rules_textures(mname, folder, tw->d[i].modify, tw->d[i].n_modify, keep);
        load_rules_textures(mname, folder, tw->d[i].create, tw->d[i].n_create, keep);
    }
}

// Page names of an atlas text: trimmed lines ending in ".png" (a last line without a newline after it does not count); strdup'd.
static int atlas_page_names(const char *txt, char **pages, int max) {
    char *copy = strdup(txt); if (!copy) return 0;
    int np = 0; char *line = copy, *nl;
    while (line && np < max) {
        nl = strchr(line, '\n'); if (nl) *nl = 0;
        char *s = line; while (*s == ' ' || *s == '\t' || *s == '\r') s++;
        char *e = s + strlen(s); while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r')) *--e = 0;
        if (nl && has_suffix_ci(s, ".png")) { s[strlen(s) - 4] = 0; pages[np++] = strdup(s); }
        line = nl ? nl + 1 : NULL;
    }
    free(copy);
    return np;
}
// Load a mod folder's files into Unity objects: the skeleton, the atlas and its pages, plus the
// .modfile's scene rules and the textures/ PNGs they name. A mod may have only rules (no Spine files).
// Runs on the main thread from inside a hook, without the registry lock held. On failure every object created so far
// is retired (graveyard), not leaked, and `why` says what failed (the registry keeps it for Status).
// Log: one line on success ("load: <mod> '<rel>': skeleton …; atlas …; rules …; size, time; footprint"), one E line on
// failure; page anomalies have their own lines (subject from the log context); a start line only for big builds.
#define LOAD_BIG_MB 64.0
static bool build_mod_objects(const char *mname, const char *folder, const char *rel, bd2_objs_t *out, char *why, size_t whycap) {
    memset(out, 0, sizeof *out); why[0] = 0;
    char subj[700]; snprintf(subj, sizeof subj, "%s '%s'", mname, rel);
    LOG_CTX(LOAD, subj);
    uint64_t t_build = rc_now_ms(); TM.ms_read = TM.ms_apply = 0; g_rule_textures = 0;
    char *atlas = NULL; char *pages[32]; int np = 0;
    int pagesFromCache = 0, pagesCompressed = 0, pagesPadded = 0;
    Il2CppObject *skelAsset = NULL, *atlasAsset = NULL; char skelKind[200] = "none";
    bd2_tweaks_t *tw = NULL;
    // --- skeleton
    // The JSON first, as the Spine binary the bake made from it when there is one (0.6.12; parses 5-10x faster than the
    // JSON and never holds its 2x managed string), the JSON itself until then, and a shipped .skel only when there is no
    // JSON: the three mods that ship both have a .skel that is an older export naming regions their atlas lacks.
    // A skeleton made for an older Spine than the game runs (0.8.1) never reaches the game's reader as it is: it loads as
    // the binary converted to the game's Spine, from the bake's cache or converted here when the bake has not come to it.
    char *json = find_file_with_ext(folder, ".json");
    char *skel = json ? NULL : find_file_with_ext(folder, ".skel");
    if (json || skel) {
        const char *src = json ? json : skel, *base = strrchr(src, '/') + 1; bool isj = json != NULL;
        struct stat st; bool have = stat(src, &st) == 0;
        int game = bd2_game_spine(), ver = skel_file_version(src, NULL);
        skel_need_t need = skel_need(ver, isj, game);
        if (need == SK_NEWER) { snprintf(why, whycap, "'%s' is a Spine %d.%d skeleton and the game runs Spine %d.%d: the mod was made for a newer version of the game", base, ver / 100, ver % 100, game / 100, game % 100); goto fail; }
        if (need == SK_NOCONV) { snprintf(why, whycap, "'%s' is a Spine %d.%d skeleton, which cannot be converted to the game's Spine %d.%d", base, ver / 100, ver % 100, game / 100, game % 100); goto fail; }
        unsigned char *bin = NULL; size_t bn = 0; char how[48] = "baked", cerr[240] = "";
        int cached = (have && (need == SK_MUST || (need == SK_OPT && TM.skelconv))) ? skel_cache_read(src, &st, game, &bin, &bn) : 0;
        if (need == SK_MUST && cached == 0) {   // the bake has not come to it: converted here, and kept for the next load
            size_t n; unsigned char *b = read_file(src, &n);
            if (!b) { snprintf(why, whycap, "cannot read '%s': %s", base, strerror(errno)); goto fail; }
            uint64_t t0 = rc_now_ms(); int restated = 0;
            int rc = skel_convert(b, n, isj, need, &bin, &bn, cerr, sizeof cerr, NULL, &restated); free(b);
            if (have) { skel_cache_mkdir(); skel_cache_write(src, &st, game, rc == 0 ? bin : NULL, rc == 0 ? bn : 0, rc, restated); }
            cached = rc == 0 ? 1 : -1;
            snprintf(how, sizeof how, "converted now in %llu ms", (unsigned long long)(rc_now_ms() - t0));
        }
        if (need == SK_MUST && cached != 1) {
            snprintf(why, whycap, "'%s' is a Spine %d.%d skeleton and could not be converted to the game's Spine %d.%d (%s)", base, ver / 100, ver % 100, game / 100, game % 100,
                     cerr[0] ? cerr : "the bake's line in the log says why");
            goto fail;
        }
        if (cached == 1) {
            char name[320];   // the name decides the reader: ".skel" = binary
            if (isj) snprintf(name, sizeof name, "%.*s.skel", (int)(strlen(base) - 5), base); else snprintf(name, sizeof name, "%s", base);
            skelAsset = make_text_asset_binary(bin, bn, name, out); free(bin);
            if (!skelAsset) { snprintf(why, whycap, "the skeleton TextAsset (the binary made from '%s') was not created", base); goto fail; }
            if (need == SK_MUST) {
                snprintf(skelKind, sizeof skelKind, "binary (%s, %.1f MiB from %.1f MiB of %s; made for Spine %d.%d, converted to %d.%d)", how, bn / 1048576.0, (double)st.st_size / 1048576.0,
                         isj ? "JSON" : "the shipped .skel", ver / 100, ver % 100, game / 100, game % 100);
                TM.skel_compat++;
            } else snprintf(skelKind, sizeof skelKind, "binary (baked, %.1f MiB from %.1f MiB of JSON)", bn / 1048576.0, (double)st.st_size / 1048576.0);
            TM.skel_binary++;
        } else if (isj) {
            size_t n; unsigned char *b = read_file(json, &n);
            if (!b) { snprintf(why, whycap, "cannot read '%s': %s", base, strerror(errno)); goto fail; }
            skelAsset = make_text_asset_text(strip_bom((char *)b), base, out); free(b);
            if (!skelAsset) { snprintf(why, whycap, "the skeleton TextAsset of '%s' was not created", base); goto fail; }
            snprintf(skelKind, sizeof skelKind, "%s", cached == -1 ? "json (not convertible)" : need == SK_OPT && TM.skelconv ? "json (not baked yet)" : "json"); TM.skel_json++;
        } else {
            size_t n; unsigned char *b = read_file(skel, &n);
            if (!b) { snprintf(why, whycap, "cannot read '%s': %s", base, strerror(errno)); goto fail; }
            skelAsset = make_text_asset_binary(b, n, base, out); free(b);
            if (!skelAsset) { snprintf(why, whycap, "the skeleton TextAsset of '%s' was not created", base); goto fail; }
            snprintf(skelKind, sizeof skelKind, "skel (shipped)");
        }
    }
    // --- atlas + textures
    char atlasKind[160] = "none";
    atlas = find_file_with_ext(folder, ".atlas");
    if (atlas) {
        const char *abase = strrchr(atlas, '/') + 1;
        size_t n; unsigned char *raw = read_file(atlas, &n);
        if (!raw) { snprintf(why, whycap, "cannot read '%s': %s", abase, strerror(errno)); goto fail; }
        unsigned char *txt = (unsigned char *)strip_bom((char *)raw);
        np = atlas_page_names((char *)txt, pages, 32);
        if (np == 0) { snprintf(why, whycap, "invalid '%s': no page line ends in .png", abase); free(raw); goto fail; }
        {   // a start line for big builds only: if the process dies while decoding, the log names what was in flight
            double dec = 0;
            for (int i = 0; i < np; i++) {
                char png[1400]; snprintf(png, sizeof png, "%s/%s.png", folder, pages[i]);
                unsigned char hdr[24]; FILE *f = fopen(png, "rb"); size_t hn = f ? fread(hdr, 1, 24, f) : 0; if (f) fclose(f);
                int w = 0, h = 0; if (hn == 24 && png_dims(hdr, 24, &w, &h)) dec += (double)w * h * 4 / 1048576.0;
            }
            if (dec > LOAD_BIG_MB) LOGC(0, "building %d page(s), up to %.0f MiB decoded; footprint %.0f MiB", np, dec, mem_footprint_mb());
        }
        Il2CppArray *mats = il2cpp_array_new(R.Material, np);
        int dw[32] = {0}, dh[32] = {0}; bool anyDecl = false;
        int hit0 = TM.hits, cmp0 = TM.compressed_pages, pad0 = TM.padded_pages;
        for (int i = 0; i < np; i++) {
            char png[1400]; snprintf(png, sizeof png, "%s/%s.png", folder, pages[i]);
            size_t pn; unsigned char *pb = read_file(png, &pn);
            if (!pb) {
                char list[200] = ""; size_t ll = 0;
                for (int k = 0; k < np && k < 4 && ll + 4 < sizeof list; k++) ll += (size_t)snprintf(list + ll, sizeof list - ll, "%s%s.png", k ? ", " : "", pages[k]);
                if (np > 4 && ll + 12 < sizeof list) snprintf(list + ll, sizeof list - ll, ", +%d", np - 4);
                snprintf(why, whycap, "missing page '%s.png' (%s; the atlas lists %d: %s)", pages[i], strerror(errno), np, list); free(raw); goto fail;
            }
            Il2CppObject *tex = make_texture_from_png(pb, pn, pages[i], out, &dw[i], &dh[i]); free(pb);
            if (!tex) { snprintf(why, whycap, "page '%s.png' did not become a texture (see the line above)", pages[i]); free(raw); goto fail; }
            if (dw[i]) anyDecl = true;
            Il2CppObject *mat = make_material(tex, out); if (!mat) { snprintf(why, whycap, "no material for page '%s.png'", pages[i]); free(raw); goto fail; }
            array_set(mats, i, mat);
        }
        pagesFromCache = TM.hits - hit0; pagesCompressed = TM.compressed_pages - cmp0; pagesPadded = TM.padded_pages - pad0;
        char *patched = anyDecl ? atlas_patch_sizes((char *)txt, np, dw, dh) : NULL;
        Il2CppObject *atlasText = make_text_asset_text(patched ? patched : (char *)txt, abase, out); free(raw); free(patched);
        if (!atlasText) { snprintf(why, whycap, "the atlas TextAsset of '%s' was not created", abase); goto fail; }
        bool init = false; void *nullFunc = NULL; void *a[4] = { atlasText, mats, &init, nullFunc };
        atlasAsset = invoke(R.SpineAtlasAsset_CreateRuntimeInstance, NULL, a, "SpineAtlasAsset.CreateRuntimeInstance");
        if (!atlasAsset) { snprintf(why, whycap, "SpineAtlasAsset.CreateRuntimeInstance failed (see the line above)"); goto fail; }
        objs_keep(out, atlasAsset);
        int cz = pagesFromCache + pagesCompressed;
        snprintf(atlasKind, sizeof atlasKind, "%d page(s): %d cached, %d compressed now, %d raw%s", np, pagesFromCache, pagesCompressed, np - cz, pagesPadded ? ", padded" : "");
    } else {
        // atlas missing but textures named after the mod exist -> the mod is reported as missing its .atlas
        char probe[1300]; snprintf(probe, sizeof probe, "%s/%s.png", folder, mname);
        if (access(probe, R_OK) == 0) LOGC(1, "has %s.png but no .atlas; the game's atlas stays", mname);
    }
    // --- .modfile scene rules + the textures/ PNGs they name
    char *mf = find_modfile(folder, mname);
    if (mf) { tw = bd2_modfile_load(mf, mname); free(mf); }
    if (tw) load_rule_textures(mname, folder, tw, out);
    if (!skelAsset && !atlasAsset && !bd2_tweaks_scene(tw)) { snprintf(why, whycap, "nothing to load: no .skel / .json / .atlas and no scene rules in the .modfile"); goto fail; }
    out->skel = skelAsset; out->atlas = atlasAsset; out->tw = tw;
    {
        char rules[80] = "none";
        if (bd2_tweaks_scene(tw)) snprintf(rules, sizeof rules, "%d entr%s", tw->n, tw->n == 1 ? "y" : "ies");
        if (g_rule_textures) { size_t l = strlen(rules); snprintf(rules + l, sizeof rules - l, ", %d texture(s)", g_rule_textures); }
        LOGC(0, "skeleton %s; atlas %s; rules %s; %zu KiB in %llu ms (read %llu, upload %llu); footprint %.0f MiB", skelKind, atlasKind, rules,
             out->bytes >> 10, (unsigned long long)(rc_now_ms() - t_build), (unsigned long long)TM.ms_read, (unsigned long long)TM.ms_apply, mem_footprint_mb());
    }
    for (int i = 0; i < np; i++) free(pages[i]);
    free(json); free(skel); free(atlas);
    LOG_CTX_END();
    return true;
fail:
    if (!why[0]) snprintf(why, whycap, "see the lines above");
    LOGC(2, "FAILED: %s", why);
    bd2_tweaks_free(tw);
    bd2_objs_retire(out);
    for (int i = 0; i < np; i++) free(pages[i]);
    free(json); free(skel); free(atlas);
    LOG_CTX_END();
    return false;
}

// ---------------------------------------------------------------- replacement records (for restore) ----
// On a phone the vanilla objects of a record are held WEAKLY: a strong root keeps every replaced AtlasAsset (its
// materials and texture pages) resident next to the mod's pages, which doubles texture memory per replaced asset.
// Weakly held, the game's own unloads free them; a later toggle-off then cannot restore them,
// but the game reloads the asset fresh (vanilla) the next time it needs it. PlayCover / Catalyst keeps strong roots
// (memory is not the constraint there and toggling in place is what gets tested).
// Neither kind of handle keeps the NATIVE asset from the game's unused-asset sweeps: a handle holds the managed object
// only. What does, and what a restore does when the sweep was faster, is under record_guard below.
#if TARGET_OS_IOS && !TARGET_OS_MACCATALYST && !TARGET_OS_SIMULATOR
#define BD2_WEAK_VANILLA 1
#else
#define BD2_WEAK_VANILLA 0
#endif
static uint32_t vanilla_handle(Il2CppObject *o, bool weak) {
    return (weak && BD2_WEAK_VANILLA && il2cpp_gchandle_new_weakref) ? il2cpp_gchandle_new_weakref(o, false) : il2cpp_gchandle_new(o, false);
}
static Il2CppObject *vanilla_target(uint32_t h, Il2CppObject *raw, bool weak) {   // NULL: collected meanwhile
    if (!(weak && BD2_WEAK_VANILLA) || !h) return raw;
    return il2cpp_gchandle_get_target ? il2cpp_gchandle_get_target(h) : raw;
}
// One per SkeletonDataAsset we replaced: its vanilla values (rooted by gchandles: strong on PlayCover, weak on a phone) and which registry entry put
// which objects on it. The asset itself is held by a weak handle when the runtime offers one, so a bundle unload can
// still collect it; such dead records only pin vanilla objects and are swept on the next replacement and on every
// restore (each rescan). Guarded by bd2_lock(); changed on the main thread only.
typedef struct {
    Il2CppObject *sda; uint32_t h_sda; bool weak;
    Il2CppObject *json; uint32_t h_json;     // vanilla skeletonJSON
    Il2CppArray *atlas; uint32_t h_atlas;    // vanilla atlasAssets
    float mix;                               // vanilla defaultMix
    char mod[128];                           // target name
    uint64_t owner_id;                       // registry entry (bd2_active_t.id) whose objects sit on the asset
    void *applied_skel, *applied_atlas;      // exactly those objects (NULL: the vanilla value was kept)
    uint32_t comp[6]; int ncomp; bool comp_overflow;   // weak handles of the Spine components initialised with the asset (texture policy: "still in use?")
    char (*vpages)[64]; int nvpages; bool vunloaded;    // names of the game's own pages per material slot, unloaded after the swap (reloaded on restore)
    int32_t id_json, id_atlas[8]; int n_atlas;          // instance ids of the vanilla skeleton and atlas assets (record_guard: loaded again by id when the game destroyed them)
    int32_t hf_json, hf_atlas[8]; bool guarded;         // their own hideFlags while the record keeps them from the unused-asset sweep
} record_t;
typedef char vpage_name_t[64];
#define REC_COMPS 6
#define REC_ATLAS 8
static record_t *g_rec; static int g_rec_n, g_rec_cap;

static Il2CppObject *record_target(const record_t *r) {
    if (!r->weak) return r->sda;
    return il2cpp_gchandle_get_target ? il2cpp_gchandle_get_target(r->h_sda) : r->sda;
}
// The asset behind a weak record was collected (its bundle was unloaded).
static bool record_dead(const record_t *r) { return r->weak && il2cpp_gchandle_get_target && !il2cpp_gchandle_get_target(r->h_sda); }
// The game's own objects under a replaced asset must outlive the game's sweeps. The game calls
// Resources.UnloadUnusedAssets often (for every background its character page loads, when pages close, around
// battles), and the sweep destroys every asset that nothing it can see refers to. The vanilla skeleton and atlas
// taken off a replaced asset are referenced by the record's GC handles alone: those keep the managed objects and mean
// nothing to the sweep. So it destroyed them, and a later restore put dead objects back on an asset the game still
// had loaded (the art of the first team member stays loaded for the whole session): after Pause Mods that art stayed
// modded where a component still drew it and was gone where a new one parsed it (owner, 2026-11-13).
// Two measures. The record remembers the instance ids of the vanilla skeleton and atlas assets, and a restore that
// finds one of them destroyed has the engine load it again from its bundle (Object.ForceLoadFromInstanceID). That is
// the measure in use, on every platform. The other one keeps the sweep away: the vanilla skeleton and atlas assets
// are marked DontUnloadUnusedAsset while the record lives and get their own flags back when it is released (the
// atlas asset keeps its materials and pages alive with it). It is built in and switched off (BD2_PROTECT_VANILLA 0):
// on a phone the mark would keep the skeleton bytes of every replaced asset resident, and the owner wanted the
// reload alone on PlayCover too, so the path a phone depends on is the one that gets tested (2026-11-13). A build
// with -DBD2_PROTECT_VANILLA=1 uses both.
#ifndef BD2_PROTECT_VANILLA
#define BD2_PROTECT_VANILLA 0
#endif
static int32_t obj_instance_id(Il2CppObject *o) { return o && R.Object_GetInstanceID && obj_alive(o) ? unbox_i32(invoke(R.Object_GetInstanceID, o, NULL, "Object.GetInstanceID")) : 0; }
static int32_t get_hide_flags(Il2CppObject *o) { return unbox_i32(invoke(R.Object_get_hideFlags, o, NULL, "Object.get_hideFlags")); }
static void record_guard(record_t *r) {   // main thread, when the record is made (the vanilla values are still on the asset)
    r->id_json = obj_instance_id(r->json); r->n_atlas = 0;
    for (uint32_t i = 0; r->atlas && i < r->atlas->max_length && r->n_atlas < REC_ATLAS; i++) r->id_atlas[r->n_atlas++] = obj_instance_id(((Il2CppObject **)ARRAY_DATA(r->atlas))[i]);
    if (!BD2_PROTECT_VANILLA || !R.Object_set_hideFlags || !R.Object_get_hideFlags) return;
    if (r->json && obj_alive(r->json)) { r->hf_json = get_hide_flags(r->json); set_hide_flags(r->json, r->hf_json | HF_DONT_UNLOAD_UNUSED_ASSET); }
    for (int i = 0; i < r->n_atlas; i++) {
        Il2CppObject *aa = ((Il2CppObject **)ARRAY_DATA(r->atlas))[i]; if (!aa || !obj_alive(aa)) continue;
        r->hf_atlas[i] = get_hide_flags(aa); set_hide_flags(aa, r->hf_atlas[i] | HF_DONT_UNLOAD_UNUSED_ASSET);
    }
    r->guarded = true;
}
static void record_unguard(record_t *r) {   // main thread, before the record's handles go: the game's objects get their own flags back
    if (!r->guarded) return;
    r->guarded = false;
    Il2CppObject *json = vanilla_target(r->h_json, r->json, r->weak);
    if (json && obj_alive(json)) set_hide_flags(json, r->hf_json);
    Il2CppArray *atlas = (Il2CppArray *)vanilla_target(r->h_atlas, (Il2CppObject *)r->atlas, r->weak);
    for (int i = 0; atlas && i < r->n_atlas && (uint32_t)i < atlas->max_length; i++) { Il2CppObject *aa = ((Il2CppObject **)ARRAY_DATA(atlas))[i]; if (aa && obj_alive(aa)) set_hide_flags(aa, r->hf_atlas[i]); }
}
static Il2CppObject *vanilla_reload(int32_t id) {   // an object the game's sweep destroyed, of a bundle the game still has loaded: the engine loads it again
    if (!id || !R.Object_ForceLoad) return NULL;
    void *a[1] = { &id }; Il2CppObject *o = invoke(R.Object_ForceLoad, NULL, a, "Object.ForceLoadFromInstanceID");
    return o && obj_alive(o) ? o : NULL;
}
static void record_release(record_t *r) { record_unguard(r); handle_free(r->h_sda); handle_free(r->h_json); handle_free(r->h_atlas); for (int i = 0; i < r->ncomp; i++) handle_free(r->comp[i]); r->ncomp = 0; free(r->vpages); r->vpages = NULL; r->nvpages = 0; r->vunloaded = false; }
static bool class_derives(Il2CppClass *k, Il2CppClass *base) {   // k is base or a subclass of it (the game subclasses the Spine components)
    if (!k || !base) return false;
    for (Il2CppClass *p = k; p; p = il2cpp_class_get_parent ? il2cpp_class_get_parent(p) : NULL) if (p == base) return true;
    return false;
}
static Il2CppObject *comp_sda(Il2CppObject *c) {   // the SkeletonDataAsset a Spine component is bound to right now
    Il2CppClass *k = il2cpp_object_get_class ? il2cpp_object_get_class(c) : NULL;
    return *(Il2CppObject **)((char *)c + (class_derives(k, R.SkeletonGraphic) ? R.off_SG_sda : R.off_SR_sda));   // 0.6.10: subclasses read the right slot
}
// After vanilla is back on `sda`, every live Spine component still bound to it parses the asset again (0.6.10). A
// component keeps the skeleton and the atlas it built at its last Initialize, so without this it would go on drawing
// the mod's pages, and draw black (Spine's default texture) once an eviction destroyed them.
static int restore_reinit_components(const record_t *r, Il2CppObject *sda) {
    int n = 0;
    for (int i = 0; i < r->ncomp; i++) {
        Il2CppObject *c = il2cpp_gchandle_get_target ? il2cpp_gchandle_get_target(r->comp[i]) : NULL;
        if (!c || !obj_alive(c) || comp_sda(c) != sda) continue;
        Il2CppClass *k = il2cpp_object_get_class ? il2cpp_object_get_class(c) : NULL;
        bool overwrite = true, quiet = false; void *a1[1] = { &overwrite }, *a2[2] = { &overwrite, &quiet };
        const MethodInfo *m = NULL; void **args = a2;
        if (class_derives(k, R.SkeletonGraphic)) { m = R.SkeletonGraphic_Initialize; args = a1; }
        else if (class_derives(k, R.SkeletonAnimation)) m = R.SkeletonAnimation_Initialize;
        else if (class_derives(k, R.SkeletonMecanim)) m = R.SkeletonMecanim_Initialize;
        else if (class_derives(k, R.SkeletonRenderer)) m = R.SkeletonRenderer_Initialize;
        if (m && invoke_noexc(m, c, args, "Initialize(true) after a restore")) n++;
    }
    return n;
}
static void record_note_component(Il2CppObject *sda, Il2CppObject *comp) {   // main thread: remember who was initialised with the asset
    if (!comp || !weak_handles_ok()) return;
    bd2_lock();
    for (int i = 0; i < g_rec_n; i++) {
        record_t *r = &g_rec[i]; if (r->sda != sda) continue;
        bool known = false;
        for (int j = 0; j < r->ncomp && !known; j++) known = il2cpp_gchandle_get_target(r->comp[j]) == comp;
        if (!known) {
            for (int j = 0; j < r->ncomp; ) { Il2CppObject *c = il2cpp_gchandle_get_target(r->comp[j]); if (!c || !obj_alive(c)) { handle_free(r->comp[j]); r->comp[j] = r->comp[--r->ncomp]; } else j++; }
            if (r->ncomp < REC_COMPS) r->comp[r->ncomp++] = il2cpp_gchandle_new_weakref(comp, false); else r->comp_overflow = true;
        }
        break;
    }
    bd2_unlock();
}
// Is a live component still bound to the record's asset? strict: any alive one counts (an inactive object may be
// re-enabled and draw with what it parsed); lenient (memory pressure): only active and enabled ones.
static bool record_in_use(const record_t *r, bool strict) {
    if (r->comp_overflow) return true;
    for (int i = 0; i < r->ncomp; i++) {
        Il2CppObject *c = il2cpp_gchandle_get_target ? il2cpp_gchandle_get_target(r->comp[i]) : NULL;
        if (!c || !obj_alive(c) || comp_sda(c) != r->sda) continue;
        if (strict || !R.Behaviour_get_isActiveAndEnabled) return true;
        Il2CppObject *v = invoke(R.Behaviour_get_isActiveAndEnabled, c, NULL, "Behaviour.get_isActiveAndEnabled");
        if (v && *(bool *)il2cpp_object_unbox(v)) return true;
    }
    return false;
}
static void record_set_owner_fields(record_t *r, const bd2_active_t *a) {
    snprintf(r->mod, sizeof r->mod, "%s", a->name);
    r->owner_id = a->id; r->applied_skel = a->objs.skel; r->applied_atlas = a->objs.atlas;
}
// Scene objects a rule changed: vanilla RawImage texture, activeSelf, or local position/rotation/scale. The target is
// held weakly (it is destroyed with its scene); dead records are swept on every restore.
typedef enum { TR_TEX, TR_ACTIVE, TR_RECT } trec_kind;
typedef struct {
    trec_kind kind;
    Il2CppObject *target; uint32_t h_target; bool weak;   // RawImage / GameObject / Transform
    Il2CppObject *tex; uint32_t h_tex;                     // TR_TEX: vanilla texture (strong on PlayCover, weak on a phone)
    bool active;                                           // TR_ACTIVE: vanilla activeSelf
    float pos[3], rot[3], scale[3];                        // TR_RECT: vanilla local values
    char mod[128]; uint64_t owner_id;
} trec_t;
static trec_t *g_trec; static int g_trec_n, g_trec_cap;
int bd2_record_count(void) { bd2_lock(); int n = g_rec_n + g_trec_n; bd2_unlock(); return n; }

// Main thread. Drops dead records (their handles are released under the lock), then copies the live record of `sda`.
// A dead record can share the address of a new asset (address reuse), so the sweep runs before the match.
static bool record_find_live(Il2CppObject *sda, record_t *out) {
    bool found = false; int dropped = 0;
    bd2_lock();
    for (int i = 0; i < g_rec_n; ) {
        if (record_dead(&g_rec[i])) { record_release(&g_rec[i]); g_rec[i] = g_rec[--g_rec_n]; dropped++; continue; }
        if (!found && g_rec[i].sda == sda) { *out = g_rec[i]; found = true; }
        i++;
    }
    bd2_unlock();
    if (dropped) LOG(SPINE, "records: dropped %d of assets the game unloaded", dropped);
    return found;
}
static void record_update_owner(Il2CppObject *sda, const bd2_active_t *a) {
    bd2_lock();
    for (int i = 0; i < g_rec_n; i++) if (g_rec[i].sda == sda) { record_set_owner_fields(&g_rec[i], a); break; }
    bd2_unlock();
}
static double tex_format_bpp(int32_t f) {   // bits per texel of a TextureFormat (estimate for the game's own pages)
    switch (f) { case 1: return 8; case 3: return 24; case 4: case 5: return 32; case 7: case 13: case 14: return 16; case 10: case 34: case 45: case 46: return 4; case 12: case 25: case 47: case 48: return 8;
                 case 49: return 5.12; case 50: return 3.56; case 51: return 2; case 52: return 1.28; case 53: return 0.89; default: return 32; }
}
// What the game's own pages under a replaced asset cost (atlasAssets -> materials -> mainTexture). They were loaded by
// the engine's bundle deserializer with the asset, before any code of ours could run, and stay until the game drops
// the asset; this measures that share so the question "unload the originals?" is answered with numbers.
static size_t vanilla_pages_bytes(Il2CppArray *atlasAssets, int *pages, char *desc, size_t cap) {   // desc: "4x 2048x2048 ASTC_4x4, 1x 1024x1024 RGBA32"
    size_t total = 0; int n = 0; if (desc && cap) desc[0] = 0;
    struct { int w, h, f, n; } kinds[6]; int nk = 0, other = 0;
    if (!atlasAssets || !il2cpp_object_get_class) return 0;
    for (uint32_t i = 0; i < atlasAssets->max_length; i++) {
        Il2CppObject *aa = ((Il2CppObject **)ARRAY_DATA(atlasAssets))[i]; if (!aa || !obj_alive(aa)) continue;
        FieldInfo *fm = il2cpp_class_get_field_from_name(il2cpp_object_get_class(aa), "materials"); if (!fm) continue;
        Il2CppArray *mats = NULL; il2cpp_field_get_value(aa, fm, &mats); if (!mats) continue;
        for (uint32_t j = 0; j < mats->max_length; j++) {
            Il2CppObject *m = ((Il2CppObject **)ARRAY_DATA(mats))[j]; if (!m || !obj_alive(m)) continue;
            Il2CppObject *t = call_obj(m, "get_mainTexture"); if (!t || !obj_alive(t)) continue;
            int32_t w = call_i32(t, "get_width"), h = call_i32(t, "get_height");
            Il2CppObject *fo = call_obj(t, "get_format"); int32_t f = fo ? unbox_i32(fo) : -1;
            size_t b = (size_t)((double)w * (double)h * tex_format_bpp(f) / 8.0); total += b; n++;
            int k = 0; while (k < nk && !(kinds[k].w == w && kinds[k].h == h && kinds[k].f == f)) k++;
            if (k < nk) kinds[k].n++; else if (nk < 6) { kinds[nk].w = w; kinds[nk].h = h; kinds[nk].f = f; kinds[nk].n = 1; nk++; } else other++;
        }
    }
    for (int k = 0; desc && cap && k < nk; k++) { size_t l = strlen(desc); snprintf(desc + l, cap - l, "%s%dx %dx%d %s", l ? ", " : "", kinds[k].n, kinds[k].w, kinds[k].h, tex_format_name(kinds[k].f)); }
    if (desc && cap && other) { size_t l = strlen(desc); snprintf(desc + l, cap - l, ", %d other", other); }
    if (pages) *pages = n;
    return total;
}
// Main thread. Remembers the vanilla values of `sda` (which has no record, so it IS vanilla now). False on OOM.
static bool record_add(Il2CppObject *sda, const bd2_active_t *a, record_t *out) {
    record_t r; memset(&r, 0, sizeof r);
    r.sda = sda;
    il2cpp_field_get_value(sda, R.SDA_skeletonJSON, &r.json);
    il2cpp_field_get_value(sda, R.SDA_atlasAssets, &r.atlas);
    il2cpp_field_get_value(sda, R.SDA_defaultMix, &r.mix);
    r.weak = il2cpp_gchandle_new_weakref && il2cpp_gchandle_get_target;
    if (!r.weak) {
        static atomic_bool warned;
        if (!atomic_exchange(&warned, true))
            LOGW(SPINE, "weak handles unavailable (il2cpp_gchandle_new_weakref / get_target): replaced assets stay referenced for the whole session");
    }
    r.h_sda = r.weak ? il2cpp_gchandle_new_weakref(sda, false) : il2cpp_gchandle_new(sda, false);
    if (r.json) r.h_json = vanilla_handle(r.json, r.weak);
    if (r.atlas) r.h_atlas = vanilla_handle((Il2CppObject *)r.atlas, r.weak);
    record_guard(&r);
    record_set_owner_fields(&r, a);
    bd2_lock();
    if (g_rec_n == g_rec_cap) {
        int nc = g_rec_cap ? g_rec_cap * 2 : 32;
        record_t *nv = realloc(g_rec, (size_t)nc * sizeof *nv);
        if (nv) { g_rec = nv; g_rec_cap = nc; }
    }
    bool ok = g_rec_n < g_rec_cap;
    if (ok) { g_rec[g_rec_n++] = r; bd2_state.assets_replaced++; }
    bd2_unlock();
    if (!ok) { record_release(&r); return false; }
    *out = r;
    return true;
}

typedef bool (*record_pred)(const record_t *r, const void *ctx);
static bool pred_name(const record_t *r, const void *ctx) { const char *n = ctx; return !n || !*n || !strcasecmp(r->mod, n); }
static bool pred_sda(const record_t *r, const void *ctx) { return r->sda == ctx; }
// Called under bd2_lock (recursive; the registry uses the same lock). The id check covers removal, disable,
// shadowing and renames; !loaded and the pointer checks cover a reload (changed files) and a main-thread hook that
// rebuilt the entry before this restore ran. An entry that stayed loaded keeps its id and objects: no restore.
static bool pred_orphan(const record_t *r, const void *ctx) {
    (void)ctx;
    bd2_active_t a;
    return !bd2_reg_find_active(r->mod, &a) || a.id != r->owner_id || !a.loaded
        || a.objs.skel != r->applied_skel || a.objs.atlas != r->applied_atlas;
}

// ---- the game's own pages under a replaced asset (0.6.7; setting vanilla_pages = unload | keep, default unload on
// phones). The engine loads them with the asset before anything of ours can run; right after the first swap of an
// asset they are released with Resources.UnloadAsset (1-4 MiB per character, 9-52 MiB per dating illust). The
// material keeps a dead reference, which nothing draws while our set sits on the asset. When vanilla is restored
// (pause, disable, eviction of an idle set) the pages are loaded again by name from the asset bundles still open
// (the game keeps a bundle open while it holds the asset), so the restored asset draws as before.
static void record_set_vpages(Il2CppObject *sda, vpage_name_t *names, int n, bool unloaded) {   // main thread; takes `names`
    bd2_lock();
    for (int i = 0; i < g_rec_n; i++) if (g_rec[i].sda == sda) { free(g_rec[i].vpages); g_rec[i].vpages = names; g_rec[i].nvpages = n; g_rec[i].vunloaded = unloaded; names = NULL; break; }
    bd2_unlock();
    free(names);
}
static int vanilla_pages_unload(Il2CppObject *sda, Il2CppArray *atlasAssets, double *mb) {   // main thread, right after a fresh swap
    *mb = 0;
    if (!atlasAssets || !R.Resources_UnloadAsset || !il2cpp_object_get_class) return 0;
    vpage_name_t *names = calloc(64, sizeof *names); if (!names) return 0;
    int k = 0, freed = 0; double bytes = 0;
    for (uint32_t i = 0; i < atlasAssets->max_length && k < 64; i++) {
        Il2CppObject *aa = ((Il2CppObject **)ARRAY_DATA(atlasAssets))[i]; if (!aa || !obj_alive(aa)) continue;
        FieldInfo *fm = il2cpp_class_get_field_from_name(il2cpp_object_get_class(aa), "materials"); if (!fm) continue;
        Il2CppArray *mats = NULL; il2cpp_field_get_value(aa, fm, &mats); if (!mats) continue;
        for (uint32_t j = 0; j < mats->max_length && k < 64; j++, k++) {
            names[k][0] = 0;
            Il2CppObject *m = ((Il2CppObject **)ARRAY_DATA(mats))[j]; if (!m || !obj_alive(m)) continue;
            Il2CppObject *t = call_obj(m, "get_mainTexture"); if (!t || !obj_alive(t)) continue;
            Il2CppObject *nso = invoke(R.Object_get_name, t, NULL, "Object.get_name"); if (nso) il2str_to_utf8((Il2CppString *)nso, names[k], sizeof names[k]);
            if (!names[k][0]) continue;   // nameless: could not be found again, so it stays
            int w = call_i32(t, "get_width"), h = call_i32(t, "get_height"); Il2CppObject *fo = call_obj(t, "get_format"); int32_t f = fo ? unbox_i32(fo) : -1;
            void *a[1] = { t };
            if (invoke_noexc(R.Resources_UnloadAsset, NULL, a, "Resources.UnloadAsset")) { freed++; bytes += (double)w * (double)h * tex_format_bpp(f) / 8.0; }
            else names[k][0] = 0;
        }
    }
    *mb = bytes / 1048576.0;
    record_set_vpages(sda, names, k, freed > 0);
    return freed;
}
static int vanilla_pages_reload(const record_t *r, Il2CppArray *atlasAssets, int *missing) {   // main thread, from restore_where
    *missing = 0;
    if (!r->vunloaded || !r->vpages || !atlasAssets) return 0;
    if (!R.AB_GetAllLoaded || !R.AB_Contains || !R.AB_LoadAsset || !R.Material_set_mainTexture || !il2cpp_type_get_object || !il2cpp_class_get_type || !il2cpp_object_get_class) { *missing = r->nvpages; return 0; }
    Il2CppArray *bundles = (Il2CppArray *)invoke(R.AB_GetAllLoaded, NULL, NULL, "AssetBundle.GetAllLoadedAssetBundles");
    Il2CppObject *texType = il2cpp_type_get_object(il2cpp_class_get_type(R.Texture2D));
    int k = 0, reloaded = 0;
    for (uint32_t i = 0; i < atlasAssets->max_length && k < r->nvpages; i++) {
        Il2CppObject *aa = ((Il2CppObject **)ARRAY_DATA(atlasAssets))[i]; if (!aa || !obj_alive(aa)) continue;
        FieldInfo *fm = il2cpp_class_get_field_from_name(il2cpp_object_get_class(aa), "materials"); if (!fm) continue;
        Il2CppArray *mats = NULL; il2cpp_field_get_value(aa, fm, &mats); if (!mats) continue;
        for (uint32_t j = 0; j < mats->max_length && k < r->nvpages; j++, k++) {
            const char *name = r->vpages[k]; if (!name[0]) continue;
            Il2CppObject *m = ((Il2CppObject **)ARRAY_DATA(mats))[j]; if (!m || !obj_alive(m)) continue;
            Il2CppObject *cur = call_obj(m, "get_mainTexture"); if (cur && obj_alive(cur)) continue;   // the game brought it back itself
            Il2CppObject *tex = NULL; Il2CppString *ns = il2cpp_string_new(name);
            for (uint32_t b = 0; bundles && b < bundles->max_length && !tex; b++) {
                Il2CppObject *ab = ((Il2CppObject **)ARRAY_DATA(bundles))[b]; if (!ab || !obj_alive(ab)) continue;
                void *ca[1] = { ns }; Il2CppObject *c = invoke(R.AB_Contains, ab, ca, "AssetBundle.Contains"); if (!c || !*(bool *)il2cpp_object_unbox(c)) continue;
                void *la[2] = { ns, texType }; tex = invoke(R.AB_LoadAsset, ab, la, "AssetBundle.LoadAsset");
            }
            if (tex) { void *sa[1] = { tex }; invoke(R.Material_set_mainTexture, m, sa, "Material.set_mainTexture"); reloaded++; }
            else (*missing)++;
        }
    }
    return reloaded;
}
// Takes matching (and dead) records out of the table under the lock, then restores the live ones with no lock held.
// Why an orphan record is restored (bd2_restore_orphans: `why` NULL), for its log line.
static const char *orphan_reason(const record_t *r) {
    bd2_active_t a;
    if (!bd2_reg_find_active(r->mod, &a)) return "no folder in use for it";
    if (a.id != r->owner_id) return "another folder is in use";
    if (!a.loaded) return "its set was evicted or its files changed";
    return "its set was rebuilt";
}
// One line per pass (names capped): "restored N asset(s) to vanilla (<why>): a, b; already unloaded by the game: c".
typedef struct { const char *why; char names[360]; size_t len; int n; } restore_group_t;
static void restore_group_add(restore_group_t *g, int *ng, int cap, const char *why, const char *name) {
    int i = 0; while (i < *ng && strcmp(g[i].why, why) != 0) i++;
    if (i == *ng) { if (*ng >= cap) i = cap - 1; else { memset(&g[i], 0, sizeof g[i]); g[i].why = why; (*ng)++; } }
    if (g[i].n < 20 && g[i].len + 4 < sizeof g[i].names) g[i].len += (size_t)snprintf(g[i].names + g[i].len, sizeof g[i].names - g[i].len, "%s%s", g[i].n ? ", " : "", name);
    g[i].n++;
}
static size_t restore_group_text(const restore_group_t *g, char *out, size_t cap) {
    size_t o = (size_t)snprintf(out, cap, "%s: %s", g->why, g->names);
    if (g->n > 20 && o < cap) o += (size_t)snprintf(out + o, cap - o, " (+%d)", g->n - 20);
    return o < cap ? o : cap - 1;
}
// Takes matching (and dead) records out of the table under the lock, then restores the live ones with no lock held.
// `why` NULL: orphans, each with its own reason. `quiet`: no line (an eviction pass reports its own).
static int restore_where(record_pred pred, const void *ctx, const char *why, bool quiet) {
    if (!atomic_load(&g_resolved)) return 0;
    bd2_lock();
    int n = 0; record_t *take = g_rec_n ? malloc((size_t)g_rec_n * sizeof *take) : NULL;
    if (take) for (int i = 0; i < g_rec_n; ) {
        if (pred(&g_rec[i], ctx) || record_dead(&g_rec[i])) { take[n++] = g_rec[i]; g_rec[i] = g_rec[--g_rec_n]; } else i++;
    }
    bd2_unlock();
    int restored = 0, gone = 0, reloaded = 0, missing = 0, reinit = 0, back = 0, stuck = 0;
    restore_group_t grp[4]; int ng = 0; char gone_names[360] = "", stuck_names[360] = ""; size_t gl = 0, sl = 0;
    for (int i = 0; i < n; i++) {
        record_t *r = &take[i];
        Il2CppObject *sda = record_target(r); bool keep = false;
        if (sda && !obj_alive(sda)) {   // the game unloaded the asset itself (its bundle went): it loads fresh, vanilla, the next time
            if (gone < 20 && gl + 4 < sizeof gone_names) gl += (size_t)snprintf(gone_names + gl, sizeof gone_names - gl, "%s%s", gone ? ", " : "", r->mod);
            gone++;
        } else if (sda) {
            Il2CppObject *json = vanilla_target(r->h_json, r->json, r->weak);
            Il2CppArray *atlas = (Il2CppArray *)vanilla_target(r->h_atlas, (Il2CppObject *)r->atlas, r->weak);
            // The asset is alive. Its own skeleton or atlas may not be: an unused-asset sweep of the game destroys
            // them where they are not kept (see record_guard). Each is loaded again by its instance id.
            bool lost = false; int got = 0;
            if (r->json && (!json || !obj_alive(json))) { json = vanilla_reload(r->id_json); if (json) got++; else lost = true; }
            if (r->atlas && !lost) {
                bool dead = !atlas;
                for (uint32_t k = 0; atlas && k < atlas->max_length && !dead; k++) { Il2CppObject *aa = ((Il2CppObject **)ARRAY_DATA(atlas))[k]; dead = aa && !obj_alive(aa); }
                if (dead) {
                    bool all = r->n_atlas > 0 && (!atlas || atlas->max_length <= (uint32_t)r->n_atlas);   // every element has its id
                    Il2CppArray *na = all ? il2cpp_array_new(R.AtlasAssetBase, (uint32_t)r->n_atlas) : NULL;
                    for (int k = 0; na && k < r->n_atlas; k++) {
                        Il2CppObject *aa = atlas && (uint32_t)k < atlas->max_length ? ((Il2CppObject **)ARRAY_DATA(atlas))[k] : NULL;
                        if (!aa || !obj_alive(aa)) { aa = vanilla_reload(r->id_atlas[k]); if (aa) got++; }
                        if (!aa) { na = NULL; break; }
                        array_set(na, (size_t)k, aa);
                    }
                    if (na) atlas = na; else lost = true;
                }
            }
            if (lost) {   // not loadable again (its bundle is gone, or the engine lacks the call): the mod's data stays on the asset, and so does the record
                if (stuck < 20 && sl + 4 < sizeof stuck_names) sl += (size_t)snprintf(stuck_names + sl, sizeof stuck_names - sl, "%s%s", stuck ? ", " : "", r->mod);
                stuck++; keep = true;
            } else {
                back += got;
                il2cpp_field_set_value(sda, R.SDA_skeletonJSON, json);
                il2cpp_field_set_value(sda, R.SDA_atlasAssets, atlas);
                il2cpp_field_set_value(sda, R.SDA_defaultMix, &r->mix);
                if (r->vunloaded) {
                    int miss = 0, rl = vanilla_pages_reload(r, atlas, &miss); TM.vreloaded += rl; TM.vreload_missing += miss;
                    reloaded += rl; missing += miss;
                }
                if (sda_is_loaded(sda)) invoke(R.SkeletonDataAsset_Clear, sda, NULL, "SkeletonDataAsset.Clear");
                restored++;
                reinit += restore_reinit_components(r, sda);
                restore_group_add(grp, &ng, 4, why ? why : orphan_reason(r), r->mod);
            }
        }
        if (keep) {   // back into the table: a later restore tries again, and a new swap never takes the mod's data for the game's own
            bd2_lock(); bool put = g_rec_n < g_rec_cap; if (put) g_rec[g_rec_n++] = *r; bd2_unlock();
            if (!put) record_release(r);
        } else record_release(r);
    }
    free(take);
    if (stuck) LOGW(SPINE, "%d asset(s) could not go back to vanilla: the game destroyed their own skeleton or atlas while the mod was on, and the engine did not load them again; the mod stays on them until the game loads the art afresh: %s%s", stuck, stuck_names, stuck > 20 ? " (+more)" : "");
    if (!quiet && (restored || gone)) {
        char line[1800]; size_t o = (size_t)snprintf(line, sizeof line, "restored %d asset(s) to vanilla", restored);
        for (int g = 0; g < ng && o + 8 < sizeof line; g++) { o += (size_t)snprintf(line + o, sizeof line - o, g ? "; " : " — "); o += restore_group_text(&grp[g], line + o, sizeof line - o); }
        if (gone && o + 8 < sizeof line) o += (size_t)snprintf(line + o, sizeof line - o, "; already unloaded by the game (it reloads them fresh): %s%s", gone_names, gone > 20 ? " (+more)" : "");
        if ((reloaded || missing) && o + 8 < sizeof line) o += (size_t)snprintf(line + o, sizeof line - o, "; the game's pages reloaded %d, %d not found (the game reloads those with the asset)", reloaded, missing);
        if (back && o + 8 < sizeof line) o += (size_t)snprintf(line + o, sizeof line - o, "; %d of the game's own skeleton / atlas object(s) had been destroyed by its unused-asset sweep and were loaded again", back);
        if (reinit && o + 8 < sizeof line) o += (size_t)snprintf(line + o, sizeof line - o, "; %d live component(s) parse vanilla again", reinit);
        LOG(SPINE, "%s", line);
    }
    return restored;
}
// (bd2_restore_records / bd2_restore_orphans follow the scene-tweak section: they cover both record tables)

// ---------------------------------------------------------------- texture memory: eviction ----
static bool pred_owner(const record_t *r, const void *ctx) { return r->owner_id == *(const uint64_t *)ctx; }
static int objs_destroy(bd2_objs_t *o) {   // main thread: our own objects; nothing of the game references them any more
    int n = 0;
    for (int i = 0; i < o->n; i++) {
        Il2CppObject *t = il2cpp_gchandle_get_target ? il2cpp_gchandle_get_target(o->h[i]) : NULL;
        if (t) { set_hide_flags(t, HF_NONE); void *a[1] = { t }; if (invoke_noexc(R.Object_Destroy1, NULL, a, "Object.Destroy")) n++; }
        handle_free(o->h[i]);
    }
    bd2_tweaks_free(o->tw); memset(o, 0, sizeof *o);
    return n;
}
// How the game relates to an entry's objects right now: records = assets/scene objects the set sits on, alive = of
// those still held by the game, bound = assets a live component is bound to (or live scene objects), restorable =
// every live asset still has its vanilla objects (otherwise it cannot be put back and the set must stay).
typedef struct { int records, alive, bound; bool restorable; } usage_t;
static usage_t entry_usage(uint64_t id, bool strict) {
    usage_t u = { 0, 0, 0, true };
    bd2_lock();
    record_t *copy = g_rec_n ? malloc((size_t)g_rec_n * sizeof *copy) : NULL; int n = 0;
    if (copy) for (int i = 0; i < g_rec_n; i++) if (g_rec[i].owner_id == id) copy[n++] = g_rec[i];
    for (int i = 0; i < g_trec_n; i++) if (g_trec[i].owner_id == id) {
        u.records++; Il2CppObject *t = wtarget(g_trec[i].weak, g_trec[i].h_target, g_trec[i].target);
        if (t && obj_alive(t)) { u.alive++; u.bound++; }
    }
    bd2_unlock();
    for (int i = 0; i < n; i++) {
        record_t *r = &copy[i]; u.records++;
        if (record_dead(r)) continue;
        u.alive++;
        if ((r->json && !vanilla_target(r->h_json, r->json, r->weak)) || (r->atlas && !vanilla_target(r->h_atlas, (Il2CppObject *)r->atlas, r->weak))) u.restorable = false;
        if (record_in_use(r, strict)) u.bound++;
    }
    free(copy);
    return u;
}
// An eviction pass writes one line: the reason, every set with its size (capped), what stays resident.
static int g_evict_restored; static char g_evict_names[700]; static size_t g_evict_len; static int g_evict_listed;
static bool evict_entry(const bd2_lru_t *e, const char *why) {
    g_evict_restored += restore_where(pred_owner, &e->id, why, true);   // vanilla back on every asset the set sits on; dead records dropped
    bd2_objs_t o;
    if (!bd2_reg_unload(e->id, &o)) return false;
    size_t bytes = o.bytes;
    int n = (il2cpp_gchandle_get_target && R.Object_Destroy1) ? objs_destroy(&o) : 0;
    if (BD2_OBJS_ANY(&o)) bd2_objs_retire(&o);   // could not destroy here: graveyard (bd2ml_release_unused)
    TM.evicted++; TM.evicted_bytes += bytes;
    (void)n;
    if (g_evict_listed < 20 && g_evict_len + 8 < sizeof g_evict_names) g_evict_len += (size_t)snprintf(g_evict_names + g_evict_len, sizeof g_evict_names - g_evict_len, "%s%s %.1f MiB", g_evict_listed ? ", " : "", e->name, bytes / 1048576.0);
    g_evict_listed++;
    return true;
}
static bool mem_room_for(size_t need, char *why, size_t cap);   // after the memory sensors: is there memory for `need` more bytes right now?
static double mem_room_short_mb(size_t need);                    // same place: how much mem_room_for(need) is short by, MiB (<= 0: nothing)
static void bake_cap_grow(size_t freed);                          // bake section: memory the cache gave up for the bake joins its in-flight cap
static size_t bake_inflight_cap(void);                            // same place: the bake's in-flight cap from the headroom
#define TEX_ORPHAN_ROOM_MB 256   // orphan sets are kept while this much more memory is available; once it is not, they go on every pass
#define TEX_GRACE_MS 10000u            // 0.6.10: a set used this recently is never idle for the budget pass (list cells rebind under us)
#define TEX_GRACE_PRESSURE_MS 3000u
typedef struct { bd2_lru_t e; int rank; } cand_t;   // rank 0 orphan (the game dropped its assets), 1 idle (no live component bound)
static int cand_cmp(const void *a, const void *b) {
    const cand_t *x = a, *y = b;
    if (x->rank != y->rank) return x->rank - y->rank;
    return x->e.last_used < y->e.last_used ? -1 : x->e.last_used > y->e.last_used;
}
static void tex_evict_pass(bool pressure) {   // main thread
    if (!atomic_load(&g_resolved) || !atomic_load(&g_engine_up)) return;
    tex_settings_refresh(false);
    tex_budget_update(false);
    static bd2_lru_t list[512]; static cand_t cand[512];
    int n = bd2_reg_loaded_list(list, 512); if (!n) return;
    size_t resident = 0; for (int i = 0; i < n; i++) resident += list[i].bytes;
    size_t budget = (size_t)TM.budget_mb << 20, target = pressure ? 0 : budget * 3 / 4;
    // Under budget, sets of assets the game dropped are kept for a quick return while the game is low; once it is
    // short of memory they go on every pass (0.6.9: a guest's 30-110 MiB set used to wait for the next warning; 0.6.14:
    // "short" is the headroom test of mem_room_for, not a fixed footprint).
    bool orphansOnly = !pressure && resident <= budget;
    if (orphansOnly && mem_room_for((size_t)TEX_ORPHAN_ROOM_MB << 20, NULL, 0)) return;
    int nc = 0; uint64_t now = rc_now_ms();
    for (int i = 0; i < n; i++) {
        if (preview_pins(list[i].id)) continue;   // shown by a live preview right now
        usage_t u = entry_usage(list[i].id, !pressure);
        bool orphan = u.records > 0 && u.alive == 0, idle = !orphansOnly && u.bound == 0 && u.restorable;
        if (!orphan && !idle) continue;
        if (!orphan && now - list[i].last_used < (pressure ? TEX_GRACE_PRESSURE_MS : TEX_GRACE_MS)) continue;
        cand[nc].e = list[i]; cand[nc].rank = orphan ? 0 : 1; nc++;
    }
    if (!nc && orphansOnly) return;
    qsort(cand, (size_t)nc, sizeof *cand, cand_cmp);
    int evicted = 0, orphans = 0; size_t freed = 0;
    g_evict_restored = 0; g_evict_len = 0; g_evict_listed = 0; g_evict_names[0] = 0;
    for (int i = 0; i < nc && (pressure || cand[i].rank == 0 || resident > target); i++)
        if (evict_entry(&cand[i].e, cand[i].rank == 0 ? "assets dropped by the game" : pressure ? "memory pressure" : "texture budget")) { evicted++; orphans += cand[i].rank == 0; freed += cand[i].e.bytes; resident -= cand[i].e.bytes; }
    bool unload = pressure && R.Resources_UnloadUnusedAssets && rc_now_ms() - TM.last_unload_ms > 30000u;
    if (unload) { TM.last_unload_ms = rc_now_ms(); invoke(R.Resources_UnloadUnusedAssets, NULL, NULL, "Resources.UnloadUnusedAssets"); }
    if (evicted || pressure) {
        const char *why = pressure ? "memory pressure" : orphans == evicted ? "assets dropped by the game" : orphans ? "assets dropped by the game, texture budget" : "texture budget";
        LOG(TEX, "evicted %d set(s), %.0f MiB (%s)%s%s%s; resident %zu MiB in %d set(s), budget %d MiB%s%s", evicted, freed / 1048576.0, why,
            evicted ? ": " : "", g_evict_names, g_evict_listed > 20 ? " (+more)" : "", resident >> 20, n - evicted, TM.budget_mb,
            g_evict_restored ? "; vanilla back on their assets" : "", unload ? "; Resources.UnloadUnusedAssets requested" : "");
    }
}
// The cache gives way to on-demand work (API 21, the owner's rule of 2026-11-07: "the cache should give way for more
// important stuff, the more on-demand stuff, such as live preview and the bake ... the cache is cheap to rebuild"):
// when the live preview or the bake is short of memory, cached sets go until mem_room_for(need) would pass: sets
// of assets the game dropped first, then idle ones, least recently used first; never one used in the last
// TEX_GRACE_MS, the one the live preview shows, or `keep` (the set a preview is about to show). Main thread. True when
// what was evicted covers what was missing (the engine releases the memory a frame later); *freed gets the bytes.
static bool tex_make_room(size_t need, const char *for_what, uint64_t keep, size_t *freed_out) {
    if (freed_out) *freed_out = 0;
    double short_mb = mem_room_short_mb(need);
    if (short_mb <= 0) return true;
    if (!atomic_load(&g_resolved) || !atomic_load(&g_engine_up)) return false;
    static bd2_lru_t list[512]; static cand_t cand[512];
    int n = bd2_reg_loaded_list(list, 512); if (!n) return false;
    size_t resident = 0; for (int i = 0; i < n; i++) resident += list[i].bytes;
    int nc = 0; uint64_t now = rc_now_ms();
    for (int i = 0; i < n; i++) {
        if (preview_pins(list[i].id) || (keep && list[i].id == keep)) continue;
        usage_t u = entry_usage(list[i].id, true);
        bool orphan = u.records > 0 && u.alive == 0, idle = u.bound == 0 && u.restorable;
        if (!orphan && !idle) continue;
        if (!orphan && now - list[i].last_used < TEX_GRACE_MS) continue;
        cand[nc].e = list[i]; cand[nc].rank = orphan ? 0 : 1; nc++;
    }
    if (!nc) return false;
    qsort(cand, (size_t)nc, sizeof *cand, cand_cmp);
    size_t want = (size_t)(short_mb * 1048576.0) + 1, freed = 0; int evicted = 0;
    char why[64]; snprintf(why, sizeof why, "room for %s", for_what);
    g_evict_restored = 0; g_evict_len = 0; g_evict_listed = 0; g_evict_names[0] = 0;
    for (int i = 0; i < nc && freed < want; i++)
        if (evict_entry(&cand[i].e, why)) { evicted++; freed += cand[i].e.bytes; }
    if (freed_out) *freed_out = freed;
    if (evicted)
        LOG(TEX, "evicted %d set(s), %.0f MiB for %s (%.0f MiB short): %s%s; resident %zu MiB in %d set(s), budget %d MiB%s", evicted, freed / 1048576.0, for_what, short_mb,
            g_evict_names, g_evict_listed > 20 ? " (+more)" : "", (resident - freed) >> 20, n - evicted, TM.budget_mb, g_evict_restored ? "; vanilla back on their assets" : "");
    return freed >= want;
}
// The bake's workers run off the main thread, where nothing may be evicted: they add what they need to
// TM.demand_bytes and wait; the next frame evicts for all of them at once and counts the serve (bake_item_room).
static void tex_demand_serve(void) {
    size_t want = atomic_exchange(&TM.demand_bytes, 0);
    if (!want) return;
    size_t freed = 0;
    tex_make_room(want, "the bake", 0, &freed);
    if (freed) bake_cap_grow(freed);
    atomic_store(&TM.demand_freed, freed);
    atomic_fetch_add(&TM.demand_seq, 1u);
}
static void tex_evict_tick(void) {   // every frame from the reconcile tick: the bake's requests for room, a pass every 2 s, at once after a memory warning
    tex_demand_serve();
    uint64_t t = rc_now_ms();
    bool pressure = atomic_exchange(&TM.pressure_pending, false);
    if (!pressure && t - TM.last_pass_ms < 2000u) return;
    TM.last_pass_ms = t;
    tex_evict_pass(pressure);
}
static void tex_on_device_warn(void) { atomic_store(&TM.pressure_pending, true); }
static void tex_on_pressure(double footprint_mb) {   // the memory warning: evict idle sets next frame, keep a lower budget
    size_t resident = 0; int sets = 0; bd2_reg_resident(&resident, &sets);
    if (BD2_PHONE) {   // API 21: the memory limit was just lowered (mem_limit_on_pressure); the budget follows it and grows back with it
        TM.pressure_evictions++;
        atomic_store(&TM.pressure_pending, true);
        LOG(TEX, "memory warning at %.0f MiB: idle sets go next frame (%zu MiB in %d set(s)); budget %d MiB under the memory limit", footprint_mb, resident >> 20, sets, TM.budget_mb);
        return;
    }
    int half = (int)((resident >> 20) / 2); if (half < 64) half = 64;
    if (!TM.pressure_budget_mb || half < TM.pressure_budget_mb) TM.pressure_budget_mb = half;
    if (TM.budget_mb > TM.pressure_budget_mb) TM.budget_mb = TM.pressure_budget_mb;
    TM.pressure_evictions++;
    atomic_store(&TM.pressure_pending, true);
    LOG(TEX, "memory warning at %.0f MiB: budget %d MiB for this session; idle sets go next frame (%zu MiB in %d set(s))", footprint_mb, TM.budget_mb, resident >> 20, sets);
}
void bd2_tex_vanilla(int *pages, double *mb) { if (pages) *pages = TM.vanilla_pages; if (mb) *mb = (double)TM.vanilla_bytes / 1048576.0; }
void bd2_tex_vanilla_freed(int *pages, double *mb, int *reloaded, int *missing) { if (pages) *pages = TM.vfreed_pages; if (mb) *mb = (double)TM.vfreed_bytes / 1048576.0; if (reloaded) *reloaded = TM.vreloaded; if (missing) *missing = TM.vreload_missing; }
int bd2_tex_refused(void) { return TM.refused_pages; }
void bd2_tex_pages(int *from_cache, int *compressed, int *uncompressed, int *padded) {
    if (from_cache) *from_cache = TM.hits; if (compressed) *compressed = TM.compressed_pages; if (uncompressed) *uncompressed = TM.raw_pages + TM.uncompressed_pages;
    if (padded) *padded = TM.padded_pages;
}
void bd2_tex_stats(double *mb, int *sets, int *budget_mb, int *budget_auto_mb, long *evicted) {
    size_t resident = 0; int n = 0; bd2_reg_resident(&resident, &n);
    tex_settings_refresh(false);
    if (mb) *mb = (double)resident / (1024.0 * 1024.0); if (sets) *sets = n; if (budget_mb) *budget_mb = TM.budget_mb;
    if (budget_auto_mb) *budget_auto_mb = TM.budget_auto_mb;
    if (evicted) *evicted = TM.evicted;
}

// Main thread, no lock held. Builds the entry's Unity objects on first use. False: failed, loading elsewhere, or gone.
static bool ensure_loaded(bd2_active_t *a) {
    if (a->loaded) return true;
    if (a->failed || a->loading || !bd2_reg_begin_load(a->id)) return false;
    bd2_objs_t o; char why[200];
    bool ok = build_mod_objects(a->name, a->folder, a->rel, &o, why, sizeof why);
    o.last_used = rc_now_ms();
    if (!bd2_reg_finish_load(a->id, ok, &o, why)) { bd2_objs_retire(&o); return false; }   // failed, or mod went away meanwhile
    a->objs = o; a->loaded = true;
    return true;
}

// ---------------------------------------------------------------- replacing a SkeletonDataAsset's data ----
// True when `sda` already holds exactly what the mod puts there (mod objects, vanilla values for what it lacks).
static bool sda_carries(Il2CppObject *sda, const bd2_objs_t *o, const record_t *van) {
    Il2CppObject *cur = NULL; il2cpp_field_get_value(sda, R.SDA_skeletonJSON, &cur);
    if (cur != (o->skel ? (Il2CppObject *)o->skel : van->json)) return false;
    Il2CppArray *arr = NULL; il2cpp_field_get_value(sda, R.SDA_atlasAssets, &arr);
    if (o->atlas) return arr && arr->max_length >= 1 && ARRAY_DATA(arr)[0] == o->atlas;
    return arr == van->atlas;
}
// First swap of an asset: what the game's own pages under it cost next to ours, and (vanilla_pages = unload) they go.
// `ours` is 0 when our set is not built yet (the 0.6.9 early unload); the "loaded:" line then carries our size.
// What a swap did, for the one "spine:" line its caller writes once the component is (re)initialised.
typedef struct { bool replaced, first; char name[128], rel[512]; int vp, freed; double vmb, fmb; char vd[200]; } swap_note_t;
static void vanilla_pages_first_swap(Il2CppObject *sda, const record_t *van, swap_note_t *note) {
    int vp = 0; size_t vb = vanilla_pages_bytes(van->atlas, &vp, note->vd, sizeof note->vd);
    if (!vp) return;
    TM.vanilla_pages += vp; TM.vanilla_bytes += vb;
    note->vp = vp; note->vmb = vb / 1048576.0;
    if (!TM.vunload) return;
    double fmb = 0; int fr = vanilla_pages_unload(sda, van->atlas, &fmb);
    if (fr) { TM.vfreed_pages += fr; TM.vfreed_bytes += (size_t)(fmb * 1048576.0); note->freed = fr; note->fmb = fmb; }
}
// The swap line: "<name>: replaced by '<rel>' via <entry>[ (first seen)]<extra>; the game's pages 2 = 8.0 MiB (…), kept".
static void swap_log(const swap_note_t *n, const char *who, int level, const char *extra) {
    char vp[320] = "";
    if (n->vp) snprintf(vp, sizeof vp, "; the game's pages %d = %.1f MiB (%s), %s", n->vp, n->vmb, n->vd,
                        n->freed ? "unloaded (loaded again from the bundles on restore)" : "kept");
    LOGL(level, SPINE, "%s: replaced by '%s' via %s%s%s%s", n->name, n->rel, who, n->first ? " (first seen)" : "", extra ? extra : "", vp);
}
static void replace_spine_data(Il2CppObject *sda, Il2CppObject *comp, const char *who, swap_note_t *note) {
    memset(note, 0, sizeof *note);
    if (!sda) return;
    atomic_store(&g_engine_up, true);
    Il2CppObject *ns = invoke(R.Object_get_name, sda, NULL, "Object.get_name");
    char name[256]; il2str_to_utf8((Il2CppString *)ns, name, sizeof name);
    char *us = strrchr(name, '_');
    if (us) *us = 0; else if (name[0]) name[strlen(name) - 1] = 0;
    for (char *c = name; *c; c++) *c = (char)tolower((unsigned char)*c);
    bd2_active_t a;
    bool has = bd2_reg_find_active(name, &a);
    // Each distinct SkeletonDataAsset name is logged once: which target names the game uses, and for a target without
    // a mod whether folders for it exist (all off). With a mod the swap line says "first seen".
    bool first = bd2_seen_note(name), paused = has && bd2_mods_held();
    if (first && (!has || paused)) {
        int total = 0, on = 0; bd2_reg_folders_for(name, &total, &on);
        if (paused) LOG(SPINE, "%s: seen via %s; %s", name, who, bd2ml_agreement_pending() ? "held until the user agreement is accepted" : "mods are paused");
        else if (total) LOG(SPINE, "%s: seen via %s (no mod in use; %d folder(s) for it, %s)", name, who, total, on ? "on but not loadable" : "all off");
        else LOG(SPINE, "%s: seen via %s (no mod)", name, who);
    }
    if (!has || paused) return;
    note->first = first; snprintf(note->name, sizeof note->name, "%s", name); snprintf(note->rel, sizeof note->rel, "%s", a.rel);
    record_t van; bool freshRecord = false, early = false;
    // 0.6.9: on the first swap of an asset whose mod set is still to be built, the game's own pages are unloaded
    // BEFORE ours are built and uploaded, so the two never sit in memory together (the peak of a 13-page guest was
    // theirs + ours + the upload copies). Should the build fail, the record is restored, which loads theirs again.
    if (!a.loaded && !a.failed && !a.loading && TM.vunload && R.Resources_UnloadAsset && !record_find_live(sda, &van)) {
        char *af = find_file_with_ext(a.folder, ".atlas");   // a mod without an atlas keeps the game's pages in use
        if (af) {
            free(af);
            if (record_add(sda, &a, &van)) { early = freshRecord = true; vanilla_pages_first_swap(sda, &van, note); }
        }
    }
    if (!ensure_loaded(&a) || (!a.objs.skel && !a.objs.atlas)) {   // failed, or a rules-only mod (nothing goes on the asset)
        if (early) restore_where(pred_sda, sda, "the mod did not load", false);
        return;
    }
    bd2_reg_touch(a.id, rc_now_ms());
    if (early) record_update_owner(sda, &a);   // 0.6.10: the record was made before the build and named no objects; without this the next orphan sweep restored vanilla under the user's eyes
    if (!early) {
        if (record_find_live(sda, &van)) {
            // shared asset already carries exactly our objects: never Clear() it again
            if (van.owner_id == a.id && sda_carries(sda, &a.objs, &van)) { record_note_component(sda, comp); return; }
            record_update_owner(sda, &a);
        } else if (!record_add(sda, &a, &van)) {
            LOGE(SPINE, "%s: cannot track it for restore (out of memory); left vanilla", name);
            return;
        } else freshRecord = true;
    }
    record_note_component(sda, comp);
    bool wasLoaded = sda_is_loaded(sda);
    // Overlay the mod on the VANILLA values, never on whatever the asset holds now: a skel-only or mix-less mod must
    // not inherit a previous owner's atlas or defaultMix, even if a restore was skipped.
    float mix = a.has_default_mix ? a.default_mix : van.mix;
    il2cpp_field_set_value(sda, R.SDA_defaultMix, &mix);
    il2cpp_field_set_value(sda, R.SDA_skeletonJSON, a.objs.skel ? a.objs.skel : van.json);
    if (a.objs.atlas) {
        Il2CppArray *arr = il2cpp_array_new(R.AtlasAssetBase, 1); array_set(arr, 0, a.objs.atlas);
        il2cpp_field_set_value(sda, R.SDA_atlasAssets, arr);
    } else {
        il2cpp_field_set_value(sda, R.SDA_atlasAssets, van.atlas);
    }
    if (wasLoaded) invoke(R.SkeletonDataAsset_Clear, sda, NULL, "SkeletonDataAsset.Clear");
    note->replaced = true;
    if (freshRecord && !early) vanilla_pages_first_swap(sda, &van, note);
}

// ---------------------------------------------------------------- scene tweaks (the .modfile's scene rules) ----
// Everything below runs on the main thread (hooks and the frame tick). Scene objects can be destroyed under us, so
// `obj_alive` checks the native side (UnityEngine.Object.m_CachedPtr) before anything is invoked on one.
static bool obj_alive(Il2CppObject *o) { return o && *(void **)((char *)o + R.off_Object_cachedPtr) != NULL; }
static void obj_name_utf8(Il2CppObject *o, char *out, size_t cap) {
    Il2CppObject *s = o ? invoke(R.Object_get_name, o, NULL, "Object.get_name") : NULL;
    il2str_to_utf8((Il2CppString *)s, out, cap);
}
static Il2CppObject *tf_find(Il2CppObject *tf, const char *path) {
    Il2CppString *s = il2cpp_string_new(path); void *a[1] = { s };
    return invoke(R.Transform_Find, tf, a, "Transform.Find");
}
static Il2CppObject *tf_find_rule(Il2CppObject *cut, const char *path) {   // cut.Find(path) ?? cut.Find("AnchorCollider/" + path)
    Il2CppObject *t = tf_find(cut, path);
    if (!t) { char p2[1400]; snprintf(p2, sizeof p2, "AnchorCollider/%s", path); t = tf_find(cut, p2); }
    return t;
}
static Il2CppObject *tf_parent(Il2CppObject *tf) { return invoke(R.Transform_get_parent, tf, NULL, "Transform.get_parent"); }
static Il2CppObject *comp_gameobject(Il2CppObject *c) { return invoke(R.Component_get_gameObject, c, NULL, "Component.get_gameObject"); }
static Il2CppObject *comp_transform(Il2CppObject *c) { return invoke(R.Component_get_transform, c, NULL, "Component.get_transform"); }
static Il2CppObject *go_component(Il2CppObject *go, const char *type) {
    Il2CppString *s = il2cpp_string_new(type); void *a[1] = { s };
    return invoke(R.GameObject_GetComponentStr, go, a, "GameObject.GetComponent(string)");
}
static bool go_active(Il2CppObject *go) { Il2CppObject *v = invoke(R.GameObject_get_activeSelf, go, NULL, "GameObject.get_activeSelf"); return v && *(bool *)il2cpp_object_unbox(v); }
static void go_set_active(Il2CppObject *go, bool on) { void *a[1] = { &on }; invoke(R.GameObject_SetActive, go, a, "GameObject.SetActive"); }
static bool tf_get3(const MethodInfo *getter, Il2CppObject *tf, float out[3]) {
    Il2CppObject *v = invoke(getter, tf, NULL, getter->name); if (!v) return false;
    memcpy(out, il2cpp_object_unbox(v), 3 * sizeof(float)); return true;
}
static void tf_set3(const MethodInfo *setter, Il2CppObject *tf, const float v[3]) {
    float vec[3] = { v[0], v[1], v[2] }; void *a[1] = { vec }; invoke(setter, tf, a, setter->name);
}
static bool weak_handles_ok(void) { return il2cpp_gchandle_new_weakref && il2cpp_gchandle_get_target; }
static uint32_t wnew(bool weak, Il2CppObject *o) { return o ? (weak ? il2cpp_gchandle_new_weakref(o, false) : il2cpp_gchandle_new(o, false)) : 0; }
static Il2CppObject *wtarget(bool weak, uint32_t h, Il2CppObject *raw) {
    Il2CppObject *t = weak ? (h ? il2cpp_gchandle_get_target(h) : NULL) : raw;
    return (t && obj_alive(t)) ? t : NULL;
}
static int g_scene_applied, g_scene_missing;   // jobs applied and objects not found this session (Status)
int bd2_scene_stats(int *missing) { if (missing) *missing = g_scene_missing; return g_scene_applied; }
static bool once(const char *kind, const char *mod, const char *what) {   // true the first time (kind, mod, what) is seen: one-off warnings
    static char seen[128][200]; static int n;
    char key[200]; snprintf(key, sizeof key, "%s|%s|%s", kind, mod, what ? what : "");
    for (int i = 0; i < n; i++) if (!strcmp(seen[i], key)) return false;
    if (n < 128) snprintf(seen[n++], sizeof seen[0], "%s", key);
    return true;
}

// --- records
static Il2CppObject *trec_target(const trec_t *r) { return r->weak ? il2cpp_gchandle_get_target(r->h_target) : r->target; }
static void trec_release(trec_t *r) { handle_free(r->h_target); handle_free(r->h_tex); }
static bool trec_dead(const trec_t *r) { Il2CppObject *t = trec_target(r); return !t || !obj_alive(t); }
// One record per (object, kind, owning entry): the first change remembers the vanilla value, later ones keep it.
static bool trec_exists(Il2CppObject *target, trec_kind kind, uint64_t owner) {
    bd2_lock(); bool r = false;
    for (int i = 0; i < g_trec_n && !r; i++) r = g_trec[i].kind == kind && g_trec[i].owner_id == owner && g_trec[i].target == target;
    bd2_unlock(); return r;
}
static void trec_init(trec_t *r, trec_kind kind, Il2CppObject *target, const char *mod, uint64_t owner) {
    memset(r, 0, sizeof *r);
    r->kind = kind; r->target = target; r->weak = weak_handles_ok();
    r->h_target = wnew(r->weak, target);
    snprintf(r->mod, sizeof r->mod, "%s", mod); r->owner_id = owner;
}
static bool trec_add(trec_t *r) {
    bd2_lock();
    if (g_trec_n == g_trec_cap) {
        int nc = g_trec_cap ? g_trec_cap * 2 : 32;
        trec_t *nv = realloc(g_trec, (size_t)nc * sizeof *nv);
        if (nv) { g_trec = nv; g_trec_cap = nc; }
    }
    bool ok = g_trec_n < g_trec_cap;
    if (ok) g_trec[g_trec_n++] = *r;
    bd2_unlock();
    if (!ok) trec_release(r);
    return ok;
}
typedef bool (*trec_pred)(const trec_t *r, const void *ctx);
static bool tpred_name(const trec_t *r, const void *ctx) { const char *n = ctx; return !n || !*n || !strcasecmp(r->mod, n); }
static bool tpred_orphan(const trec_t *r, const void *ctx) { (void)ctx; bd2_active_t a; return !bd2_reg_find_active(r->mod, &a) || a.id != r->owner_id; }
static int trec_restore_where(trec_pred pred, const void *ctx, const char *why) {
    if (!atomic_load(&g_resolved) || !R.tweaks_ok) return 0;
    bd2_lock();
    int n = 0; trec_t *take = g_trec_n ? malloc((size_t)g_trec_n * sizeof *take) : NULL;
    if (take) for (int i = 0; i < g_trec_n; ) {
        if (pred(&g_trec[i], ctx) || trec_dead(&g_trec[i])) { take[n++] = g_trec[i]; g_trec[i] = g_trec[--g_trec_n]; } else i++;
    }
    bd2_unlock();
    int restored = 0, lost = 0; char mods[300] = ""; size_t ml = 0; int nm = 0;
    for (int i = 0; i < n; i++) {
        trec_t *r = &take[i]; Il2CppObject *t = trec_target(r);
        if (t && obj_alive(t) && !strstr(mods, r->mod) && nm < 10 && ml + 4 < sizeof mods) { ml += (size_t)snprintf(mods + ml, sizeof mods - ml, "%s%s", nm ? ", " : "", r->mod); nm++; }
        if (t && obj_alive(t)) {
            switch (r->kind) {
                case TR_TEX: {
                    Il2CppObject *tex = vanilla_target(r->h_tex, r->tex, r->weak);
                    if (!tex && r->tex) { lost++; break; }   // the game unloaded the original meanwhile: left as is
                    void *a[1] = { tex }; invoke(R.RawImage_set_texture, t, a, "RawImage.set_texture"); break;
                }
                case TR_ACTIVE: go_set_active(t, r->active); break;
                case TR_RECT:
                    tf_set3(R.Transform_set_localPosition, t, r->pos); tf_set3(R.Transform_set_localEulerAngles, t, r->rot);
                    tf_set3(R.Transform_set_localScale, t, r->scale); break;
            }
            restored++;
        }
        trec_release(r);
    }
    if (restored) LOG(SCENE, "restore: put back %d object(s) of %s (%s)%s", restored, mods, why, lost ? "; some textures not restored: the game unloaded the originals" : "");
    free(take);
    return restored;
}
int bd2_restore_records(const char *name) {
    const char *why = name && *name ? "restore" : "restore all";
    return restore_where(pred_name, name, why, false) + trec_restore_where(tpred_name, name, why);
}
int bd2_restore_orphans(void) {
    return restore_where(pred_orphan, NULL, NULL, false) + trec_restore_where(tpred_orphan, NULL, "its mod is no longer the one in use");
}

// --- applying rules
// position/rotation/scale, only the components a rule names; the vanilla values are recorded once per (transform, entry).
static bool apply_rect(Il2CppObject *tf, const bd2_rect_t *r, const char *mod, uint64_t owner) {
    if (!r->has_pos && !r->has_rot && !r->has_scale) return false;
    float pos[3], rot[3], scale[3];
    if (!tf_get3(R.Transform_get_localPosition, tf, pos) || !tf_get3(R.Transform_get_localEulerAngles, tf, rot) || !tf_get3(R.Transform_get_localScale, tf, scale)) return false;
    if (!trec_exists(tf, TR_RECT, owner)) {
        trec_t rec; trec_init(&rec, TR_RECT, tf, mod, owner);
        memcpy(rec.pos, pos, sizeof pos); memcpy(rec.rot, rot, sizeof rot); memcpy(rec.scale, scale, sizeof scale);
        trec_add(&rec);
    }
    if (r->has_pos) { if (r->pos.hx) pos[0] = r->pos.x; if (r->pos.hy) pos[1] = r->pos.y; if (r->pos.hz) pos[2] = r->pos.z; tf_set3(R.Transform_set_localPosition, tf, pos); }
    if (r->has_rot) { if (r->rot.hx) rot[0] = r->rot.x; if (r->rot.hy) rot[1] = r->rot.y; if (r->rot.hz) rot[2] = r->rot.z; tf_set3(R.Transform_set_localEulerAngles, tf, rot); }
    if (r->has_scale) { if (r->scale.hx) scale[0] = r->scale.x; if (r->scale.hy) scale[1] = r->scale.y; if (r->scale.hz) scale[2] = r->scale.z; tf_set3(R.Transform_set_localScale, tf, scale); }
    return true;
}

// Pending applications and `force` rules re-applied every frame. All main thread.
typedef struct {
    bool prefab;                                  // keyed by prefab name ("special" mod) vs Spine mod after Initialize
    Il2CppObject *cut, *inst; uint32_t h_cut, h_inst; bool weak;
    uint64_t mod_id; char mod[128]; int di; int frames;
} tjob_t;
static tjob_t *g_jobs; static int g_jobs_n, g_jobs_cap;
typedef struct { Il2CppObject *cut, *inst; uint32_t h_cut, h_inst; bool weak; uint64_t mod_id; char mod[128]; int di; } tforce_t;
static tforce_t *g_force; static int g_force_n, g_force_cap;

static void queue_job(bool prefab, Il2CppObject *cut, Il2CppObject *inst, const bd2_active_t *a, int di, int frames) {
    for (int i = 0; i < g_jobs_n; i++) if (g_jobs[i].mod_id == a->id && g_jobs[i].cut == cut && g_jobs[i].di == di) return;   // already pending
    if (g_jobs_n == g_jobs_cap) {
        int nc = g_jobs_cap ? g_jobs_cap * 2 : 8; tjob_t *nv = realloc(g_jobs, (size_t)nc * sizeof *nv);
        if (!nv) return; g_jobs = nv; g_jobs_cap = nc;
    }
    tjob_t *j = &g_jobs[g_jobs_n++]; memset(j, 0, sizeof *j);
    j->prefab = prefab; j->cut = cut; j->inst = inst; j->weak = weak_handles_ok();
    j->h_cut = wnew(j->weak, cut); j->h_inst = wnew(j->weak, inst);
    j->mod_id = a->id; snprintf(j->mod, sizeof j->mod, "%s", a->name); j->di = di; j->frames = frames;
}
static void force_add(Il2CppObject *cut, Il2CppObject *inst, const bd2_active_t *a, int di) {
    for (int i = 0; i < g_force_n; i++) if (g_force[i].mod_id == a->id && g_force[i].cut == cut) return;
    if (g_force_n == g_force_cap) {
        int nc = g_force_cap ? g_force_cap * 2 : 8; tforce_t *nv = realloc(g_force, (size_t)nc * sizeof *nv);
        if (!nv) return; g_force = nv; g_force_cap = nc;
    }
    tforce_t *f = &g_force[g_force_n++]; memset(f, 0, sizeof *f);
    f->cut = cut; f->inst = inst; f->weak = weak_handles_ok();
    f->h_cut = wnew(f->weak, cut); f->h_inst = wnew(f->weak, inst);
    f->mod_id = a->id; snprintf(f->mod, sizeof f->mod, "%s", a->name); f->di = di;
}

// One rule entry: `cut` is the scene container the paths are relative to, `inst` the Spine object (may be NULL).
static void apply_job(const tjob_t *j) {
    Il2CppObject *cut = wtarget(j->weak, j->h_cut, j->cut), *inst = wtarget(j->weak, j->h_inst, j->inst);
    if (!cut) { LOG(SCENE, "%s: the scene went away before its rules ran", j->mod); return; }
    bd2_active_t a;
    if (!bd2_reg_find_active(j->mod, &a) || a.id != j->mod_id || !a.loaded || !a.objs.tw || j->di >= a.objs.tw->n || bd2_mods_held()) return;
    const bd2_tweakdata_t *d = &a.objs.tw->d[j->di];
    int textures = 0, hidden = 0, moved = 0, missing = 0;
    char cutname[128] = ""; obj_name_utf8(cut, cutname, sizeof cutname);
    if (d->has_container && apply_rect(cut, &d->container, a.name, a.id)) moved++;
    if (d->has_l2d) {
        if (inst) { if (apply_rect(inst, &d->l2d, a.name, a.id)) moved++; }
        else if (once("l2d", a.name, NULL)) LOGW(SCENE, "%s: rule l2d: this scene has no Spine object to move; skipped", a.name);
    }
    for (int i = 0; i < d->n_modify; i++) {
        const bd2_objrule_t *r = &d->modify[i];
        if (!r->original || !*r->original) continue;
        Il2CppObject *t = tf_find_rule(cut, r->original);
        if (!t) { missing++; if (once("nf", a.name, r->original)) LOGW(SCENE, "%s: rule modify '%s': not found under '%s'", a.name, r->original, cutname); continue; }
        if (r->tex) {
            if (!r->rawimage) { if (once("type", a.name, r->original)) LOGW(SCENE, "%s: rule modify '%s': type %s not supported (RawImage only)", a.name, r->original, r->type ? r->type : "?"); }
            else {
                Il2CppObject *go = comp_gameobject(t);
                Il2CppObject *img = go ? go_component(go, "RawImage") : NULL;
                if (!img) { if (once("raw", a.name, r->original)) LOGW(SCENE, "%s: rule modify '%s': no RawImage component; texture not applied", a.name, r->original); }
                else {
                    if (!trec_exists(img, TR_TEX, a.id)) {
                        trec_t rec; trec_init(&rec, TR_TEX, img, a.name, a.id);
                        rec.tex = invoke(R.RawImage_get_texture, img, NULL, "RawImage.get_texture");
                        if (rec.tex) rec.h_tex = vanilla_handle(rec.tex, rec.weak);
                        trec_add(&rec);
                    }
                    void *arg[1] = { r->tex }; invoke(R.RawImage_set_texture, img, arg, "RawImage.set_texture"); textures++;
                }
            }
        }
        if (r->index >= 0) { int32_t idx = r->index; void *arg[1] = { &idx }; invoke(R.Transform_SetSiblingIndex, t, arg, "Transform.SetSiblingIndex"); }
        if (apply_rect(t, &r->rect, a.name, a.id)) moved++;
    }
    if (d->n_create && once("create", a.name, NULL)) LOGW(SCENE, "%s: %d 'create' rule(s) not supported; skipped", a.name, d->n_create);
    for (int pass = 0; pass < 2; pass++) {
        char **list = pass ? d->destroy : d->disable; int n = pass ? d->n_destroy : d->n_disable;
        for (int i = 0; i < n; i++) {
            Il2CppObject *t = tf_find_rule(cut, list[i]);
            if (!t) { missing++; if (once("nf", a.name, list[i])) LOGW(SCENE, "%s: rule %s '%s': not found under '%s'", a.name, pass ? "destroy" : "disable", list[i], cutname); continue; }
            Il2CppObject *go = comp_gameobject(t); if (!go) continue;
            if (!trec_exists(go, TR_ACTIVE, a.id)) { trec_t rec; trec_init(&rec, TR_ACTIVE, go, a.name, a.id); rec.active = go_active(go); trec_add(&rec); }
            go_set_active(go, false); hidden++;   // 'destroy' hides too, so a restore can bring the object back
        }
    }
    if (d->has_force) force_add(cut, inst, &a, j->di);
    g_scene_applied++; g_scene_missing += missing;
    LOG(SCENE, "%s: rules applied%s (entry '%s', container '%s'): %d texture(s), %d object(s) hidden, %d moved/scaled, %d not found", a.name,
        j->prefab ? " to the prefab" : "", d->type[0] ? d->type : "cutscene", cutname, textures, hidden, moved, missing);
}
static void force_tick(void) {
    for (int i = 0; i < g_force_n; ) {
        tforce_t *f = &g_force[i];
        Il2CppObject *cut = wtarget(f->weak, f->h_cut, f->cut), *inst = wtarget(f->weak, f->h_inst, f->inst);
        bd2_active_t a;
        bool live = cut && bd2_reg_find_active(f->mod, &a) && a.id == f->mod_id && a.loaded && a.objs.tw && f->di < a.objs.tw->n && !bd2_mods_held();
        if (!live) { handle_free(f->h_cut); handle_free(f->h_inst); g_force[i] = g_force[--g_force_n]; continue; }
        const bd2_tweakdata_t *d = &a.objs.tw->d[f->di];
        if (inst) apply_rect(inst, &d->force_self, a.name, a.id);
        if (d->force_has_container) apply_rect(cut, &d->force_container, a.name, a.id);
        for (int k = 0; k < d->n_force_modify; k++) {
            Il2CppObject *t = d->force_modify[k].original ? tf_find(cut, d->force_modify[k].original) : NULL;
            if (t) apply_rect(t, &d->force_modify[k].rect, a.name, a.id);
        }
        i++;
    }
}
static void tweaks_tick(void) {   // one frame: run the jobs that are due, then the per-frame force rules
    for (int i = 0; i < g_jobs_n; ) {
        if (--g_jobs[i].frames > 0) { i++; continue; }
        tjob_t j = g_jobs[i]; g_jobs[i] = g_jobs[--g_jobs_n];
        apply_job(&j);
        handle_free(j.h_cut); handle_free(j.h_inst);
    }
    if (g_force_n) force_tick();
}

// After SkeletonGraphic.Initialize: the container is the nearest ancestor named "cut",
// else the nearest whose name ends in "anchors"; the entry is picked by type: "all", the loop variant named by the
// container's parent ("…_loop" -> "loop", "…_loop_2" -> "loop_2"), or the Spine object's starting animation.
static Il2CppObject *scene_container(Il2CppObject *tf) {
    for (int pass = 0; pass < 2; pass++) {
        Il2CppObject *t = tf; int guard = 0;
        while (t && guard++ < 64) {
            char n[128]; obj_name_utf8(t, n, sizeof n);
            if (pass == 0 ? !strcasecmp(n, "cut") : has_suffix_ci(n, "anchors")) return t;
            t = tf_parent(t);
        }
    }
    return NULL;
}
static void schedule_spine_tweaks(Il2CppObject *sg) {
    if (!R.tweaks_ok || bd2_mods_held()) return;
    Il2CppObject *sda = *(Il2CppObject **)((char *)sg + R.off_SG_sda); if (!sda) return;
    char name[256]; obj_name_utf8(sda, name, sizeof name);
    char *us = strrchr(name, '_'); if (us) *us = 0; else if (name[0]) name[strlen(name) - 1] = 0;
    for (char *c = name; *c; c++) *c = (char)tolower((unsigned char)*c);
    bd2_active_t a;
    if (!bd2_reg_find_active(name, &a) || a.special || !a.loaded || !bd2_tweaks_scene(a.objs.tw)) return;
    Il2CppObject *tf = comp_transform(sg); if (!tf) return;
    Il2CppObject *cut = scene_container(tf);
    if (!cut) { if (once("nocut", a.name, NULL)) LOGW(SCENE, "%s: no 'cut' or '…anchors' container above the Spine object; rules skipped", a.name); return; }
    Il2CppObject *parent = tf_parent(cut);
    char pname[128] = ""; if (parent) obj_name_utf8(parent, pname, sizeof pname);
    const char *lp = strcasestr(pname, "_loop"); bool loop = lp != NULL; char ltype[16] = "";
    if (loop) {
        size_t n3 = (size_t)(lp - pname) + 5;
        if (n3 + 1 >= strlen(pname) || pname[n3] != '_') snprintf(ltype, sizeof ltype, "loop");
        else snprintf(ltype, sizeof ltype, "loop_%c", pname[n3 + 1]);
    }
    char anim[64]; il2str_to_utf8(*(Il2CppString **)((char *)sg + R.off_SG_startingAnimation), anim, sizeof anim);
    const bd2_tweaks_t *tw = a.objs.tw;
    char types[160] = ""; size_t tl = 0;
    for (int i = 0; i < tw->n; i++) {
        const bd2_tweakdata_t *d = &tw->d[i];
        if (!d->scene) continue;
        if (!strcmp(d->type, "all") || (loop && !strcmp(d->type, ltype)) || (!loop && !strcmp(anim, d->type))) { queue_job(false, cut, tf, &a, i, 1); return; }
        if (tl + 4 < sizeof types) tl += (size_t)snprintf(types + tl, sizeof types - tl, "%s'%s'", tl ? ", " : "", d->type[0] ? d->type : "cutscene");
    }
    // no entry fits this scene: the rules never run here (the usual cause: an entry type that names another loop
    // variant or animation than the scene uses)
    char cutname[128] = ""; obj_name_utf8(cut, cutname, sizeof cutname);
    if (once("nomatch", a.name, pname)) LOGW(SCENE, "%s: no rule entry matches this scene (container '%s' under '%s' wants %s%s%s; entries: %s)", a.name, cutname, pname,
                                           loop ? "type '" : "the starting animation '", loop ? ltype : anim, "'", types[0] ? types : "none");
}

// ---------------------------------------------------------------- frame tick ----
static void reconcile_tick(void);   // texture, bake and memory housekeeping (~1 Hz), below
static double mem_log_growth(void);   // memory section below; returns the footprint read (-1 unknown)
static void icons_tick(void);       // character icons section below
static void preview_tick(void);     // live preview section at the end
static void characters_tick(void);  // character data section below
static const Il2CppImage *find_image(const char *name);   // bootstrap section below
static atomic_bool g_lobby_seen;      // MenuUI initialised: the game's tables are certainly loaded (the character data refresh and the lobby census wait for it)
static uint64_t g_lobby_fallback_ms;  // when MenuUI.Init could not be watched: the lobby counts as seen this long after the runtime came up
static int g_special_seen;   // "special" (prefab) mods recognised this session (Status), under bd2_lock
// The engine's version (Application.unityVersion: a constant string), read once at the first canvas tick: the IL2CPP
// structures this loader reads (MethodInfo.slot, the vtable layout) are version specific.
static char g_unity_version[48];
static void unity_version_probe(void) {
    const Il2CppImage *core = find_image("UnityEngine.CoreModule.dll");
    Il2CppClass *app = core ? il2cpp_class_from_name(core, "UnityEngine", "Application") : NULL;
    const MethodInfo *m = app ? il2cpp_class_get_method_from_name(app, "get_unityVersion", 0) : NULL;
    Il2CppObject *v = m ? invoke(m, NULL, NULL, "Application.get_unityVersion") : NULL;
    char buf[48] = ""; if (v) il2str_to_utf8((Il2CppString *)v, buf, sizeof buf);
    bd2_lock(); snprintf(g_unity_version, sizeof g_unity_version, "%s", buf[0] ? buf : "unknown"); bd2_unlock();
    if (buf[0]) LOG(BOOT, "Unity %s (Application.unityVersion)", buf); else LOGW(BOOT, "Unity version: Application.unityVersion not readable");
}
void bd2_unity_version(char *out, size_t cap) { bd2_lock(); snprintf(out, cap, "%s", g_unity_version); bd2_unlock(); }
int bd2_special_seen(void) { bd2_lock(); int n = g_special_seen; bd2_unlock(); return n; }
static void level_mod_skeleton(Il2CppObject *sda, const char *target);
static void level_frame(void);
static void level_tick(void);
static void level_install(const Il2CppImage *game);
#ifdef BD2_EXT
#include "private/ext_decl.h"
#endif

// ---------------------------------------------------------------- small IL2CPP helpers ----
static uint64_t rc_now_ms(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u; }
static int32_t unbox_i32(Il2CppObject *o) { return o ? *(int32_t *)il2cpp_object_unbox(o) : 0; }
static bool unbox_bool(Il2CppObject *o) { return o && *(bool *)il2cpp_object_unbox(o); }
static bool type_named(const void *t, const char *name) { if (!t) return false; char *n = il2cpp_type_get_name(t); bool ok = n && !strcmp(n, name); if (n && il2cpp_free) il2cpp_free(n); return ok; }
static int32_t call_i32(Il2CppObject *o, const char *getter) { return unbox_i32(call_obj(o, getter)); }
static Il2CppObject *call_obj(Il2CppObject *o, const char *getter) {   // o.getter(), NULL when missing
    const MethodInfo *m = o ? il2cpp_class_get_method_from_name(il2cpp_object_get_class(o), getter, 0) : NULL;
    return m ? invoke(m, o, NULL, getter) : NULL;
}
static size_t field_off(Il2CppClass *k, const char *name) { FieldInfo *f = k ? il2cpp_class_get_field_from_name(k, name) : NULL; return f ? il2cpp_field_get_offset(f) : 0; }
static Il2CppObject *static_obj(FieldInfo *f) { Il2CppObject *o = NULL; if (f && il2cpp_field_static_get_value) il2cpp_field_static_get_value(f, &o); return o; }
// calls through the object's own class (List<T>, Dictionary<K,V>, RepeatedField<T>); value arguments are passed by pointer
static const MethodInfo *obj_method(Il2CppObject *o, const char *name, int argc) { return o ? il2cpp_class_get_method_from_name(il2cpp_object_get_class(o), name, argc) : NULL; }
static int32_t col_count(Il2CppObject *o) { const MethodInfo *m = obj_method(o, "get_Count", 0); return m ? unbox_i32(invoke(m, o, NULL, "get_Count")) : 0; }
static Il2CppObject *col_get(Il2CppObject *o, int32_t i) { const MethodInfo *m = obj_method(o, "get_Item", 1); void *a[1] = { &i }; return m ? invoke(m, o, a, "get_Item") : NULL; }
// The one static method of an image with the signature `static <ret> f(<p0>)`; NULL unless exactly one matches.
static const MethodInfo *find_static_method_by_sig(const Il2CppImage *img, const char *ret, const char *p0, Il2CppClass **owner) {
    if (!il2cpp_image_get_class_count || !il2cpp_image_get_class || !il2cpp_method_get_return_type || !il2cpp_method_get_flags) return NULL;
    size_t n = il2cpp_image_get_class_count(img); const MethodInfo *found = NULL; int hits = 0;
    for (size_t i = 0; i < n; i++) {
        Il2CppClass *k = (Il2CppClass *)il2cpp_image_get_class(img, i); if (!k) continue;
        void *it = NULL; const MethodInfo *m;
        while ((m = il2cpp_class_get_methods(k, &it))) {
            uint32_t ifl = 0;
            if (il2cpp_method_get_param_count(m) != 1 || !(il2cpp_method_get_flags(m, &ifl) & 0x10)) continue;   // 0x10 = static
            char *pn = il2cpp_type_get_name(il2cpp_method_get_param(m, 0)); bool pok = pn && !strcmp(pn, p0); if (pn && il2cpp_free) il2cpp_free(pn);
            if (!pok) continue;
            char *rn = il2cpp_type_get_name(il2cpp_method_get_return_type(m)); bool rok = rn && !strcmp(rn, ret); if (rn && il2cpp_free) il2cpp_free(rn);
            if (!rok) continue;
            if (!found) { found = m; if (owner) *owner = k; }
            hits++;
        }
    }
    if (hits != 1) LOGW(CHARS, "resolve: %d method(s) match 'static %s f(%s)'; need exactly one", hits, ret, p0);
    return hits == 1 ? found : NULL;
}
// The game's table manager (RawDataManager): the Characters tab reads the costume, character, name and dating tables
// through it. Its instance is read from the singleton's static field, never created.
static struct { Il2CppClass *RDM, *DCT; const MethodInfo *RDM_GetDatingCostumeTableList; FieldInfo *inst_f; } D;
static Il2CppObject *rdm_instance(void) { return D.inst_f ? static_obj(D.inst_f) : NULL; }
static bool resolve_tables(void) {   // main thread, once the runtime is up
    const Il2CppImage *game = find_image("Assembly-CSharp.dll"); if (!game) return false;
    D.DCT = il2cpp_class_from_name(game, "Proto.Design.common", "DatingCostumeTable");
    D.RDM = il2cpp_class_from_name(game, "", "RawDataManager");
    Il2CppClass *single = D.RDM && il2cpp_class_get_parent ? il2cpp_class_get_parent(D.RDM) : NULL;   // gamfs.Singleton<RawDataManager>
    D.inst_f = single ? il2cpp_class_get_field_from_name(single, "m_Instance") : NULL;
    D.RDM_GetDatingCostumeTableList = D.RDM ? il2cpp_class_get_method_from_name(D.RDM, "GetDatingCostumeTableList", 0) : NULL;
    if (!D.RDM || !D.inst_f) LOGW(CHARS, "resolve: RawDataManager %s, its instance field %s (the Characters tab needs both)", D.RDM ? "found" : "missing", D.inst_f ? "found" : "missing");
    return D.RDM && D.inst_f;
}

// ---------------------------------------------------------------- the game's database: open or closed ----
// Every table query of the game first takes the connection of its database from the table manager. RawDataManager
// keeps its databases in a Dictionary<string, connection> (GetSQLite(name, out connection) reads it, so a connection's
// class is that method's out parameter), under the names "common", "ClientLocal", "block", "Intro", "Cache" and
// "pack<N>". When the game unloads its data -- it does whenever it goes back to its loading screen, for instance after
// the language is changed in its settings -- it closes the connections but leaves them in the dictionary. A query on a
// closed connection throws and makes the game show an error popup, and with no connection at all the popup says "db is
// not loaded". A connection carries its state as a System.Data.ConnectionState (0 closed, bit 0 open).
//
// Every table the loader reads lives in "common". So nothing in the loader asks the game for a table without asking
// tables_usable() first. It looks at that connection itself (gdb_open: plain collection calls and one field read, which
// cannot fail that way) and answers no while it is closed. Once the database had been open and closed again, the tables
// count as lost (tables_lost), and they are usable again when they are certainly back (tables_back): the lobby came up
// again, or "common" has been open for 4 s without a break, the time the character data waits for its own early sign.
// Where the dictionary or the state field cannot be identified (a game update), gdb_open answers "not known" and
// tables_usable only follows tables_lost / tables_back, which a reader calls when a table read of its own threw and
// when one answered again.
// Main thread. Seen 2026-11-12 (2.38.11): after a language switch, table reads threw for about nine seconds, each one
// with the game's popup.
static struct { FieldInfo *conn_f; size_t off_state; bool tried, seen_open, lost; uint32_t key_h; uint64_t open_since; } GDB;
static int gdb_open(void) {   // is the game's database "common" open? 1 yes, 0 no, -1 not known
    Il2CppObject *mgr = rdm_instance(); if (!mgr || !D.RDM) return GDB.tried && !GDB.conn_f ? -1 : 0;
    if (!GDB.tried) {
        GDB.tried = true;
        const MethodInfo *gs = il2cpp_class_get_method_from_name(D.RDM, "GetSQLite", 2);
        // the dictionary: the instance field whose indexer takes a string and returns the connection class (generic
        // names are not matched as text); the state: the connection's one field of type ConnectionState
        Il2CppClass *conn = gs && il2cpp_class_from_type && il2cpp_method_get_param_count(gs) == 2 ? il2cpp_class_from_type(il2cpp_method_get_param(gs, 1)) : NULL;
        void *it = NULL; FieldInfo *f;
        while (conn && il2cpp_method_get_return_type && il2cpp_class_get_fields && (f = il2cpp_class_get_fields(D.RDM, &it))) {
            if (il2cpp_field_get_flags && (il2cpp_field_get_flags(f) & 0x10)) continue;   // 0x10 = static
            Il2CppClass *fk = il2cpp_class_from_type(il2cpp_field_get_type(f)); const char *kn = fk ? il2cpp_class_get_name(fk) : NULL;
            if (!kn || strcmp(kn, "Dictionary`2")) continue;
            const MethodInfo *gi = il2cpp_class_get_method_from_name(fk, "get_Item", 1);
            if (!gi || !type_named(il2cpp_method_get_param(gi, 0), "System.String") || il2cpp_class_from_type(il2cpp_method_get_return_type(gi)) != conn) continue;
            GDB.conn_f = f; break;
        }
        it = NULL;
        while (GDB.conn_f && (f = il2cpp_class_get_fields(conn, &it))) {
            if (il2cpp_field_get_flags && (il2cpp_field_get_flags(f) & 0x10)) continue;
            if (type_named(il2cpp_field_get_type(f), "System.Data.ConnectionState")) { GDB.off_state = il2cpp_field_get_offset(f); break; }
        }
        Il2CppString *k = GDB.conn_f && GDB.off_state && il2cpp_gchandle_get_target ? il2cpp_string_new("common") : NULL;
        if (k) GDB.key_h = il2cpp_gchandle_new((Il2CppObject *)k, true);   // pinned: one key object for every look
        if (!GDB.key_h) GDB.conn_f = NULL;
        if (GDB.conn_f) LOG(CHARS, "tables: the game's databases are RawDataManager's dictionary at 0x%zx, a connection's state is at 0x%zx; table reads follow the state of 'common'", il2cpp_field_get_offset(GDB.conn_f), GDB.off_state);
        else LOGW(CHARS, "tables: the game's databases were not identified (GetSQLite %s, connection class %s, state field %s); table reads cannot tell when the game has unloaded its data", gs ? "found" : "missing", conn ? "found" : "missing", GDB.off_state ? "found" : "missing");
    }
    if (!GDB.conn_f) return -1;
    Il2CppObject *d = *(Il2CppObject **)((char *)mgr + il2cpp_field_get_offset(GDB.conn_f)); Il2CppObject *key = il2cpp_gchandle_get_target(GDB.key_h);
    if (!d || !key) return 0;
    const MethodInfo *has = obj_method(d, "ContainsKey", 1), *get = obj_method(d, "get_Item", 1); if (!has || !get) return -1;
    void *a[1] = { key };
    if (!unbox_bool(invoke(has, d, a, "Dictionary.ContainsKey"))) return 0;
    Il2CppObject *c = invoke(get, d, a, "Dictionary.get_Item");   // GetSQLite leaves a null entry behind for a name it did not find
    return c && (*(int32_t *)((char *)c + GDB.off_state) & 1) ? 1 : 0;
}
static void tables_lost(const char *why) {
    if (GDB.lost) return;
    GDB.lost = true;
    LOGW(CHARS, "tables: %s: the game has unloaded its data (it is loading again); table reads wait until the tables are back", why);
}
static void tables_back(const char *why) {
    if (!GDB.lost) return;
    GDB.lost = false;
    LOG(CHARS, "tables: back (%s); table reads go on", why);
}
static int gdb_watch(void) {   // keeps "lost" in step with the game's database; the answer of gdb_open
    int db = gdb_open(); uint64_t t = rc_now_ms();
    if (db == 0) { GDB.open_since = 0; if (GDB.seen_open) tables_lost("the game closed its database 'common'"); }
    else if (db == 1) { GDB.seen_open = true; if (!GDB.open_since) GDB.open_since = t; if (GDB.lost && t - GDB.open_since >= 4000) tables_back("the database 'common' has been open again for 4 s"); }
    return db;
}
// Ask before every table read. False while the game's database is closed, and after a loss until the tables are back.
static bool tables_usable(void) { return gdb_watch() != 0 && !GDB.lost; }

// ---------------------------------------------------------------- data mode (no code patches) ----
// The process may not run code it modified, so no code is patched. Two kinds of heap pointers that are read at call
// time are redirected instead: class vtable slots (every virtual and interface call of that method) and
// MethodInfo->methodPointer (calls through il2cpp_runtime_invoke).
// Entry points:
//   SkeletonRenderer/SkeletonAnimation/SkeletonMecanim.Initialize(bool,bool) -- through each class's vtable slot: the
//     asset swap before the component parses its data.
//   SkeletonGraphic.Rebuild(CanvasUpdate) and Update(float) -- vtable slots (its Initialize is not virtual): the
//     prefix swaps the asset when the component's skeletonDataAsset is new or changed and, if the component had
//     already parsed the vanilla data, invokes its Initialize(true) again, so the mesh built in the same call shows
//     the mod.
//   Canvas.SendWillRenderCanvases -- via its MethodInfo: the frame tick of the scene-rule jobs.
// Illust prefabs are recognised when a Spine component is first seen, by matching every ancestor's name against the
// "special" mods. Runtime readiness is polled on the main queue.
static bool resolve_tweaks(void);   // defined with the other resolvers below
static void char_page_tick(void);  // "the game's character page", below
// A failed redirect: E for the Spine entry points (mods cannot apply there), W for the optional ones; the reason goes
// to hook_rc (Status shows it).
#define HOOK_LEVEL(id) ((id) <= BD2_HOOK_SM ? 2 : 1)
static void hook_failed(bd2_hook_id id, int rc) { bd2_lock(); bd2_state.hook_rc[id] = rc; bd2_unlock(); }
// ---- the engine's records, checked before anything is redirected ----
// Three things are read from IL2CPP's own records at fixed places, because the engine exports no function for them: a
// method's code pointer, name and class (the MethodInfo struct at the top of this file), its vtable slot (MI_SLOT) and
// a class's vtable count (CLASS_VTABLE_COUNT). Their places belong to the ENGINE's version, not the game's: they are
// the ones of Unity 2021.2 and later (metadata 29 and up; checked against 2.38.11's binary, whose exported getters
// read the name at 0x18, the class at 0x20, the flags at 0x4C and the parameter count at 0x52). A game update that
// moves to an engine with other records would make every read below return something else: a wrong slot, a vtable
// probe far past the class, a redirect written into the wrong entry.
//
// So before the first redirect, the fields around the slot are compared with what the engine's own exported getters
// answer for a few methods of different shape (name and class by pointer, flags, implementation flags, parameter
// count; the slot sits between the last two). The vtable count is compared on System.Object, which has four virtual
// methods in every version of the runtime, has to cover the slot of a known virtual method, and the field count three
// counters before it has to be what the engine's getter answers for the Spine classes. A difference in a method record:
// nothing is redirected this session, with one error line that names the field and the engine's version. A difference
// in the vtable count only: the two redirects that walk a whole vtable are left out. A getter the engine does not
// export leaves its field unchecked and says so.
#define MI_FLAGS(m)  (*(const uint16_t *)((const char *)(m) + 76))
#define MI_IFLAGS(m) (*(const uint16_t *)((const char *)(m) + 78))
#define MI_SLOT(m)   (*(const uint16_t *)((const char *)(m) + 80))
#define MI_PARAMS(m) (*(const uint8_t *)((const char *)(m) + 82))
#define MI_SLOT_MAX 1024                                                            // no class of the engine or the game comes near
#define CLASS_VTABLE_COUNT(k) (*(const uint16_t *)((const char *)(k) + 0x12A))      // Il2CppClass.vtable_count
#define CLASS_FIELD_COUNT(k)  (*(const uint16_t *)((const char *)(k) + 0x12A - 6))  // Il2CppClass.field_count: field, event, nested type, vtable (2.38.11's il2cpp_class_num_fields reads 0x124)
static int g_layout;       // 0 not checked yet, 1 the records are the ones this build reads, -1 they are not: nothing is redirected
static int g_vtcount;      // the same for a class's vtable count: -1 leaves only the redirects that walk a whole vtable out
static char g_layout_why[200];
static bool layout_method_ok(const MethodInfo *m, const char *what, int *checked) {
    if (!m) return true;   // not in this game version: nothing to compare
    uint32_t aif = 0, af = il2cpp_method_get_flags ? il2cpp_method_get_flags(m, &aif) : 0;
    const char *bad = NULL;
    if (il2cpp_method_get_name && m->name != il2cpp_method_get_name(m)) bad = "name";
    else if (il2cpp_method_get_class && m->klass != il2cpp_method_get_class(m)) bad = "class";
    else if (il2cpp_method_get_flags && (MI_FLAGS(m) != (uint16_t)af || MI_IFLAGS(m) != (uint16_t)aif)) bad = "flags";
    else if (MI_PARAMS(m) != (uint8_t)il2cpp_method_get_param_count(m)) bad = "parameter count";
    else if (!m->methodPointer) bad = "code pointer";
    else if (il2cpp_method_get_flags && (af & 0x40) && MI_SLOT(m) >= MI_SLOT_MAX) bad = "vtable slot";   // 0x40 = virtual
    if (bad) snprintf(g_layout_why, sizeof g_layout_why, "the %s of %s is not where this build reads it", bad, what);
    else (*checked)++;
    return !bad;
}
static bool engine_layout_ok(void) {   // main thread, after resolve_all(); the answer is kept
    if (g_layout) return g_layout > 0;
    int n = 0;
    bool ok = layout_method_ok(R.SkeletonRenderer_Initialize, "SkeletonRenderer.Initialize", &n) && layout_method_ok(R.SkeletonGraphic_Initialize, "SkeletonGraphic.Initialize", &n) &&
              layout_method_ok(R.Object_get_name, "Object.get_name", &n) && layout_method_ok(R.TextAsset_ctor, "TextAsset..ctor", &n) && layout_method_ok(R.Texture2D_ctor4, "Texture2D..ctor", &n);
    if (ok && n < 3) { ok = false; snprintf(g_layout_why, sizeof g_layout_why, "only %d method(s) to compare", n); }
    g_layout = ok ? 1 : -1;
    if (!ok) return false;
    Il2CppClass *so = il2cpp_get_corlib && il2cpp_get_corlib() ? il2cpp_class_from_name(il2cpp_get_corlib(), "System", "Object") : NULL;
    uint16_t c0 = so ? CLASS_VTABLE_COUNT(so) : 0, c1 = CLASS_VTABLE_COUNT(R.SkeletonRenderer), slot = MI_SLOT(R.SkeletonRenderer_Initialize);
    Il2CppClass *fk[3] = { R.SkeletonRenderer, R.SkeletonGraphic, R.SkeletonDataAsset }; int fsame = 0, fdiff = 0;
    for (int i = 0; i < 3 && il2cpp_class_num_fields; i++) { if (CLASS_FIELD_COUNT(fk[i]) == (uint16_t)il2cpp_class_num_fields(fk[i])) fsame++; else fdiff++; }
    g_vtcount = so && c0 == 4 && c1 > slot && c1 <= 4096 && !fdiff ? 1 : -1;
    LOGL(g_vtcount > 0 ? 0 : 1, BOOT, "engine records: as this build reads them on %d method(s) (%s%s%sparameter count); a class's vtable count %s (System.Object %u, SkeletonRenderer %u with Initialize in slot %u, field count as the engine reports it on %d of %d class(es))",
         n, il2cpp_method_get_name ? "name, " : "", il2cpp_method_get_class ? "class, " : "", il2cpp_method_get_flags ? "flags, " : "",
         g_vtcount > 0 ? "too" : "NOT: the age and store compatibility redirects are left out", c0, c1, slot, fsame, fsame + fdiff);
    if (!il2cpp_method_get_name || !il2cpp_method_get_class || !il2cpp_method_get_flags)
        LOGW(BOOT, "engine records: not every field could be compared (the engine exports get_name %s, get_class %s, get_flags %s)", il2cpp_method_get_name ? "yes" : "no", il2cpp_method_get_class ? "yes" : "no", il2cpp_method_get_flags ? "yes" : "no");
    return true;
}
static bool layout_gate(const char *label, bd2_hook_id id) {   // every redirect asks first
    if (engine_layout_ok()) return true;
    LOGL(HOOK_LEVEL(id), HOOK, "%s: not redirected (the engine's records are not the ones this build reads)", label); hook_failed(id, BD2_RC_LAYOUT);
    return false;
}
static bool patch_method(const MethodInfo *m, void *replacement, void **orig, const char *label, bd2_hook_id id) {
    if (!layout_gate(label, id)) return false;
    if (!m || !m->methodPointer) { LOGL(HOOK_LEVEL(id), HOOK, "%s: method not found; not redirected", label); hook_failed(id, BD2_RC_NOT_FOUND); return false; }
    MethodInfo *w = (MethodInfo *)m;   // runtime metadata: allocated on the heap by il2cpp, writable
    *orig = w->methodPointer;
    w->methodPointer = replacement;
    LOG(HOOK, "%s: MethodInfo %p methodPointer %p -> %p", label, (void *)m, *orig, replacement);
    bd2_lock(); bd2_state.hook_rc[id] = BD2_RC_DATA; bd2_unlock();
    return true;
}
// The vtable's offset in Il2CppClass is found by probing for a known virtual method's {methodPtr, method} pair at
// vtable + 16 * slot.
static long g_vt_base = -1;
static bool vtable_locate(Il2CppClass *k, const MethodInfo *m) {
    if (!engine_layout_ok()) return false;
    uint16_t slot = MI_SLOT(m);
    if (slot >= MI_SLOT_MAX) { LOGE(HOOK, "vtable: not located (%s reports slot %u, which no class has); no vtable redirect is possible", m->name, slot); return false; }
    for (size_t off = 0x40; off + 16 <= 0x200 + 16u * slot; off += 8) {
        void **e = (void **)((char *)k + off);
        if (e[0] == m->methodPointer && e[1] == (void *)m && off >= 16u * slot) {
            g_vt_base = (long)(off - 16u * slot);
            LOG(HOOK, "vtable: at class offset 0x%lx (%s is slot %u)", g_vt_base, m->name, slot);
            return true;
        }
    }
    LOGE(HOOK, "vtable: not located (%s.%s is slot %u; class offsets 0x40..0x%x probed for {methodPointer, MethodInfo}); no vtable redirect is possible",
         il2cpp_class_get_name ? il2cpp_class_get_name(k) : "?", m->name, slot, 0x200 + 16u * slot);
    return false;
}
static bool patch_vslot(Il2CppClass *k, const MethodInfo *m, void *replacement, void **orig, const char *label, bd2_hook_id id) {
    if (!layout_gate(label, id)) return false;
    if (!k || !m || !m->methodPointer) { LOGL(HOOK_LEVEL(id), HOOK, "%s: method not found; not redirected", label); hook_failed(id, BD2_RC_NOT_FOUND); return false; }
    if (g_vt_base < 0 && !vtable_locate(k, m)) { LOGL(HOOK_LEVEL(id), HOOK, "%s: vtable not located; not redirected", label); hook_failed(id, BD2_RC_NO_VTABLE); return false; }
    uint16_t slot = MI_SLOT(m);
    void **e = (void **)((char *)k + g_vt_base + 16u * slot);
    if (e[1] != (void *)m || e[0] != m->methodPointer) {
        LOGL(HOOK_LEVEL(id), HOOK, "%s: vtable slot %u holds %p/%p, expected %p/%p; not redirected", label, slot, e[0], e[1], m->methodPointer, (void *)m);
        hook_failed(id, BD2_RC_SLOT_MISMATCH); return false;
    }
    *orig = e[0]; e[0] = replacement;
    LOG(HOOK, "%s: vtable slot %u %p -> %p", label, slot, *orig, replacement);
    bd2_lock(); bd2_state.hook_rc[id] = BD2_RC_DATA; bd2_unlock();
    return true;
}
static void (*dmo_SR_Init)(Il2CppObject *, bool, bool, const MethodInfo *);
static void (*dmo_SA_Init)(Il2CppObject *, bool, bool, const MethodInfo *);
static void (*dmo_SM_Init)(Il2CppObject *, bool, bool, const MethodInfo *);
static void (*dmo_SG_Rebuild)(Il2CppObject *, int32_t, const MethodInfo *);
static void (*dmo_SG_UpdateF)(Il2CppObject *, float, const MethodInfo *);
static void (*dmo_Canvas_Tick)(const MethodInfo *);
// Which asset each component was last seen with, and the mod epoch of that look (pointer keys; the GC does not move
// objects). The epoch moves with the registry generation (a rescan that changed the active set: a mod switched off or
// on, a variant chosen), a resume from Pause and the user agreement (bd2_mods_released): a component whose asset is
// unchanged but whose look is older than the epoch is checked again once, so a mod switched off and on again applies
// to a component the game keeps alive with the same asset (0.6.14: before, such a pair was never looked at again and
// the mod never came back). Reset when half full: a forgotten component costs one extra, idempotent check.
#define DM_SEEN_CAP 2048
typedef struct { Il2CppObject *comp, *sda; uint64_t epoch; } dm_seen_t;
static dm_seen_t g_dm_seen[DM_SEEN_CAP]; static int g_dm_seen_n;
static _Atomic uint64_t g_dm_epoch_local;   // bumped by bd2_mods_released (any thread)
static uint64_t g_dm_reg_gen;               // the registry generation as of the last canvas tick / new component (main thread)
static uint64_t dm_epoch(void) { return g_dm_reg_gen + atomic_load(&g_dm_epoch_local); }   // both parts only grow
static dm_seen_t *dm_seen_slot(Il2CppObject *comp, bool *fresh) {
    if (g_dm_seen_n * 2 >= DM_SEEN_CAP) { memset(g_dm_seen, 0, sizeof g_dm_seen); g_dm_seen_n = 0; }
    size_t i = (size_t)(((uintptr_t)comp >> 4) * 2654435761u) % DM_SEEN_CAP;
    for (;;) {
        if (g_dm_seen[i].comp == comp) { *fresh = false; return &g_dm_seen[i]; }
        if (!g_dm_seen[i].comp) { g_dm_seen[i].comp = comp; g_dm_seen_n++; *fresh = true; g_dm_reg_gen = bd2_reg_generation(); return &g_dm_seen[i]; }
        i = (i + 1) % DM_SEEN_CAP;
    }
}
// Mods changed outside a rescan (api.c: a resume from Pause, the user agreement accepted): every live SkeletonGraphic
// looks at its asset again on its next Update / Rebuild and parses its mod; SkeletonAnimations wait for their next
// Initialize, as always.
void bd2_mods_released(void) { atomic_fetch_add(&g_dm_epoch_local, 1); }
// Instantiated prefabs carrying a Spine component: match every ancestor's name (minus "(Clone)") against the
// "special" mods, which are keyed by prefab name, and queue their scene rules five frames out.
static void dm_note_prefab(Il2CppObject *comp) {
    if (!R.tweaks_ok || bd2_mods_held()) return;
    Il2CppObject *tf = comp_transform(comp);
    for (int depth = 0; tf && depth < 32; depth++, tf = tf_parent(tf)) {
        char name[256]; obj_name_utf8(tf, name, sizeof name);
        size_t L = strlen(name);
        if (L > 7 && !strcmp(name + L - 7, "(Clone)")) { name[L - 7] = 0; while ((L = strlen(name)) > 0 && name[L - 1] == ' ') name[L - 1] = 0; }
        char key[256]; snprintf(key, sizeof key, "%s", name);
        for (char *q = key; *q; q++) *q = (char)tolower((unsigned char)*q);
        bd2_active_t a;
        if (!key[0] || !bd2_reg_find_active(key, &a) || !a.special) continue;
        if (bd2_seen_note(key)) { LOG(SPINE, "%s: prefab '%s' instantiated (special mod '%s')", key, name, a.rel); bd2_lock(); g_special_seen++; bd2_unlock(); }
        if (!ensure_loaded(&a) || !a.objs.tw || !a.objs.tw->n || !a.objs.tw->d[0].scene) return;
        queue_job(true, tf, NULL, &a, 0, 5);   // queue_job drops duplicates (same mod, same container, same entry)
        return;
    }
}
// ---------------------------------------------------------------- a costume the game gave a skeleton later ----
// A game update can put a further costume into a skeleton that mods replace: since 2.42.10 char003303 also holds a
// wedding dress, shown by the poses _face23 to _face26. A mod made before has neither, and when the game asks a skeleton
// for a pose it does not have, nothing happens: the mod would stand there in the old costume. So the mod's skeleton gets
// an animation without timelines under each such name, and while a component plays one, the game's own skeleton is back
// on the asset.
//
// A mod that merely lacks a pose keeps its place: some leave the story poses out on purpose, and the game adds facial
// expressions to old costumes all the time. A pose counts when it is numbered on from the mod's own and shows at least
// half as many parts that none of the mod's poses has as those show at all. (Of 395 mods, 29 lack later poses. Their
// expressions change up to a sixth of the parts, the dress one and a half times as many.)
#define OBJ_AT(o, off) (*(Il2CppObject **)((char *)(o) + (off)))
static int32_t exposed_view(Il2CppObject *l, Il2CppObject ***items) {   // Spine's ExposedList<T>: its public fields Items and Count (it has no indexer)
    *items = NULL; if (!l) return 0;
    static Il2CppClass *lk; static size_t off_items, off_count;   // one-entry cache
    Il2CppClass *k = il2cpp_object_get_class(l);
    if (k != lk) { FieldInfo *fi = il2cpp_class_get_field_from_name(k, "Items"), *fc = il2cpp_class_get_field_from_name(k, "Count"); if (!fi || !fc) return 0; off_items = il2cpp_field_get_offset(fi); off_count = il2cpp_field_get_offset(fc); lk = k; }
    Il2CppArray *arr = *(Il2CppArray **)((char *)l + off_items); int32_t n = *(int32_t *)((char *)l + off_count);
    if (!arr || n <= 0 || (uintptr_t)n > arr->max_length) return 0;
    *items = (Il2CppObject **)ARRAY_DATA(arr); return n;
}
static struct {
    bool ok; Il2CppClass *Animation, *AttachmentTimeline, *Timelines; const MethodInfo *anim_ctor, *timelines_ctor, *find, *set, *clear;
    size_t sda_data, sd_slots, sd_anims, slot_att, an_name, an_timelines, at_slot, at_names, sg_state, as_tracks, te_anim, te_loop, te_time, te_complete;
} LC;
typedef struct { Il2CppObject *sda; char target[64]; int n; char (*name)[64]; Il2CppObject **anim; bool own; uint32_t by; } later_t;   // anim: the empty animations on the mod's skeleton, or (own) the game's; by: the component that asked, held weakly
static later_t *g_later; static int g_later_n;
static void resolve_later(void) {   // optional: without it a mod stands in for the new costume too
    const Il2CppImage *sc = find_image("spine-csharp.dll"); if (!sc) sc = find_image("spine-unity.dll"); if (!sc) return;
    #define SPINE_CLASS(name) il2cpp_class_from_name(sc, "Spine", name)
    Il2CppClass *data = SPINE_CLASS("SkeletonData"), *state = SPINE_CLASS("AnimationState"), *entry = SPINE_CLASS("TrackEntry");
    LC.Animation = SPINE_CLASS("Animation"); LC.AttachmentTimeline = SPINE_CLASS("AttachmentTimeline");
    LC.slot_att = field_off(SPINE_CLASS("SlotData"), "attachmentName");
    #undef SPINE_CLASS
    LC.sda_data = field_off(R.SkeletonDataAsset, "skeletonData"); LC.sg_state = field_off(R.SkeletonGraphic, "state");
    LC.sd_slots = field_off(data, "slots"); LC.sd_anims = field_off(data, "animations"); LC.as_tracks = field_off(state, "tracks");
    LC.an_name = field_off(LC.Animation, "name"); LC.an_timelines = field_off(LC.Animation, "timelines");
    LC.at_slot = field_off(LC.AttachmentTimeline, "slotIndex"); LC.at_names = field_off(LC.AttachmentTimeline, "attachmentNames");
    LC.te_anim = field_off(entry, "animation"); LC.te_loop = field_off(entry, "loop"); LC.te_time = field_off(entry, "trackTime"); LC.te_complete = field_off(entry, "Complete");
    FieldInfo *tl = LC.Animation ? il2cpp_class_get_field_from_name(LC.Animation, "timelines") : NULL;
    LC.Timelines = tl && il2cpp_class_from_type ? il2cpp_class_from_type(il2cpp_field_get_type(tl)) : NULL;
    LC.timelines_ctor = LC.Timelines ? il2cpp_class_get_method_from_name(LC.Timelines, ".ctor", 0) : NULL;
    LC.anim_ctor = LC.Animation ? il2cpp_class_get_method_from_name(LC.Animation, ".ctor", 3) : NULL;
    LC.find = data ? il2cpp_class_get_method_from_name(data, "FindAnimation", 1) : NULL;
    const char *t[] = { "System.Int32", "Spine.Animation", "System.Boolean" };
    LC.set = state ? find_method_sig(state, "SetAnimation", 3, t) : NULL; LC.clear = state ? il2cpp_class_get_method_from_name(state, "ClearTracks", 0) : NULL;
    LC.ok = weak_handles_ok() && LC.slot_att && LC.sda_data && LC.sg_state && LC.sd_slots && LC.sd_anims && LC.as_tracks && LC.an_name && LC.an_timelines && LC.at_slot && LC.at_names &&
            LC.te_anim && LC.te_loop && LC.te_time && LC.te_complete && LC.timelines_ctor && LC.anim_ctor && LC.find && LC.set && LC.clear;
    LOGL(LC.ok ? 0 : 1, BOOT, "capabilities: a costume the game gave a skeleton after its mod was made: %s", LC.ok ? "shown with the game's own art" : "not told apart (a Spine member is missing), the mod stands in for it");
}
static later_t *later_of(Il2CppObject *sda) { for (int i = 0; i < g_later_n; i++) if (g_later[i].sda == sda) return &g_later[i]; return NULL; }
static void later_forget(Il2CppObject *sda) {
    later_t *l = later_of(sda); if (!l) return;
    free(l->name); free(l->anim); handle_free(l->by); *l = g_later[--g_later_n];
}
static void later_shown(Il2CppObject **slots, int n_slots, Il2CppObject *anim, Il2CppObject **shown) {   // the part each slot shows as the pose starts (a binary skeleton has one string object per name)
    for (int i = 0; i < n_slots; i++) shown[i] = OBJ_AT(slots[i], LC.slot_att);
    Il2CppObject **t; int n = exposed_view(OBJ_AT(anim, LC.an_timelines), &t);
    for (int i = 0; i < n; i++) {
        if (il2cpp_object_get_class(t[i]) != LC.AttachmentTimeline) continue;
        int32_t slot = *(int32_t *)((char *)t[i] + LC.at_slot); Il2CppArray *names = (Il2CppArray *)OBJ_AT(t[i], LC.at_names);
        if (slot < n_slots && names->max_length) shown[slot] = ((Il2CppObject **)ARRAY_DATA(names))[0];
    }
}
// The mod's skeleton was just parsed in place of the game's (`own`): finds the poses of a later costume and gives the
// mod's skeleton an empty animation for each. True when there are any.
static bool later_learn(Il2CppObject *sda, Il2CppObject *own, const char *target) {
    later_forget(sda);
    Il2CppObject *data = OBJ_AT(sda, LC.sda_data), **theirs, **mods, **slots; if (!data || data == own) return false;
    int n = exposed_view(OBJ_AT(own, LC.sd_anims), &theirs), n_mod = exposed_view(OBJ_AT(data, LC.sd_anims), &mods), n_slots = exposed_view(OBJ_AT(own, LC.sd_slots), &slots), n_later = 0;
    if (!n || !n_mod || !n_slots) return false;
    enum { LACKS, HAS, LATER }; later_t l = { .sda = sda };
    char (*have)[64] = calloc((size_t)n_mod, 64), (*name)[64] = calloc((size_t)n, 64); uint8_t *kind = calloc((size_t)n, 1);
    for (int i = 0; i < n_mod; i++) il2str_to_utf8((Il2CppString *)OBJ_AT(mods[i], LC.an_name), have[i], 64);
    for (int i = 0; i < n; i++) {
        il2str_to_utf8((Il2CppString *)OBJ_AT(theirs[i], LC.an_name), name[i], 64);
        for (int k = 0; k < n_mod && !kind[i]; k++) if (!strcmp(name[i], have[k])) kind[i] = HAS;
        if (!kind[i] && bd2_pose_is_later(name[i], have, n_mod)) { kind[i] = LATER; n_later++; }
    }
    if (n_later) {
        Il2CppObject **shown = calloc((size_t)n * (size_t)n_slots, sizeof *shown); int usual = 0;
        for (int i = 0; i < n; i++) {
            if (kind[i] == LACKS) continue;
            Il2CppObject **s = shown + (size_t)i * (size_t)n_slots; int parts = 0; later_shown(slots, n_slots, theirs[i], s);
            for (int k = 0; k < n_slots; k++) parts += s[k] != NULL;
            if (kind[i] == HAS && parts > usual) usual = parts;
        }
        l.name = calloc((size_t)n_later, 64); l.anim = calloc((size_t)n_later, sizeof *l.anim);
        Il2CppObject *list = OBJ_AT(data, LC.sd_anims), *nothing = new_object(LC.Timelines, LC.timelines_ctor, NULL, "ExposedList<Timeline>");
        for (int i = 0; i < n; i++) {
            if (kind[i] != LATER) continue;
            int fresh = 0;
            for (int k = 0; k < n_slots; k++) {
                Il2CppObject *part = shown[(size_t)i * (size_t)n_slots + (size_t)k]; bool known = !part;
                for (int j = 0; j < n && !known; j++) known = kind[j] == HAS && shown[(size_t)j * (size_t)n_slots + (size_t)k] == part;
                fresh += !known;
            }
            if (!usual || fresh * 2 < usual) continue;
            float duration = 0; void *a[3] = { il2cpp_string_new(name[i]), nothing, &duration }; Il2CppObject *empty = new_object(LC.Animation, LC.anim_ctor, a, "Spine.Animation");
            a[0] = empty; if (!empty || !invoke_noexc(obj_method(list, "Add", 1), list, a, "ExposedList<Animation>.Add")) continue;
            memcpy(l.name[l.n], name[i], 64); l.anim[l.n++] = empty;
        }
        free(shown);
    }
    free(have); free(name); free(kind);
    later_t *grown = l.n ? realloc(g_later, (size_t)(g_later_n + 1) * sizeof *g_later) : NULL;
    if (!grown) { free(l.name); free(l.anim); return false; }
    snprintf(l.target, sizeof l.target, "%s", target); g_later = grown; g_later[g_later_n++] = l;
    static char said[64]; if (strcmp(said, target)) { snprintf(said, sizeof said, "%s", target); LOG(SPINE, "%s: the game gave this skeleton a costume after the mod was made (%d pose(s), %s to %s): its own art shows while one of them plays", target, l.n, l.name[0], l.name[l.n - 1]); }
    return true;
}
// What a component plays, by name: its AnimationState is a new one after each Initialize.
typedef struct { Il2CppObject *name, *complete; float time; bool loop; } track_t;
enum { TRACKS = 8 };
static int tracks_take(Il2CppObject *graphic, track_t *t) {
    Il2CppObject *state = OBJ_AT(graphic, LC.sg_state), **e; int n = state ? exposed_view(OBJ_AT(state, LC.as_tracks), &e) : 0; if (n > TRACKS) n = TRACKS;
    for (int i = 0; i < n; i++) {
        Il2CppObject *an = e[i] ? OBJ_AT(e[i], LC.te_anim) : NULL;
        t[i] = an ? (track_t){ OBJ_AT(an, LC.an_name), OBJ_AT(e[i], LC.te_complete), *(float *)((char *)e[i] + LC.te_time), *(bool *)((char *)e[i] + LC.te_loop) } : (track_t){ 0 };
    }
    return n;
}
static void tracks_put(Il2CppObject *graphic, Il2CppObject *sda, const track_t *t, int n) {
    Il2CppObject *state = OBJ_AT(graphic, LC.sg_state), *data = OBJ_AT(sda, LC.sda_data); if (!state || !data) return;
    invoke(LC.clear, state, NULL, "AnimationState.ClearTracks");
    for (int32_t i = 0; i < n; i++) {
        void *f[1] = { t[i].name }; Il2CppObject *an = t[i].name ? invoke(LC.find, data, f, "SkeletonData.FindAnimation") : NULL; if (!an) continue;
        bool loop = t[i].loop; void *a[3] = { &i, an, &loop }; Il2CppObject *e = invoke(LC.set, state, a, "AnimationState.SetAnimation"); if (!e) continue;
        *(float *)((char *)e + LC.te_time) = t[i].time;
        if (t[i].complete) { void **slot = (void **)((char *)e + LC.te_complete); if (il2cpp_gc_wbarrier_set_field) il2cpp_gc_wbarrier_set_field(e, slot, t[i].complete); else *slot = t[i].complete; }
    }
}
static void dm_swap_graphic(Il2CppObject *self, Il2CppObject *sda, const char *who);
static void later_frame(Il2CppObject *self, Il2CppObject *sda) {   // every frame, before the component's own update
    later_t *l = later_of(sda); if (!l) return;
    Il2CppObject *state = OBJ_AT(self, LC.sg_state), **e; int n = state ? exposed_view(OBJ_AT(state, LC.as_tracks), &e) : 0, asked = -1;
    for (int i = 0; i < n && asked < 0; i++) for (int k = 0; e[i] && k < l->n && asked < 0; k++) if (OBJ_AT(e[i], LC.te_anim) == l->anim[k]) asked = k;
    if (l->own == (asked >= 0)) return;
    track_t t[TRACKS]; int n_tracks = tracks_take(self, t);
    if (!l->own) {
        LOG(SPINE, "%s: the pose '%s' is of a costume the mod does not know: the game's own art while it plays", l->target, l->name[asked]);
        restore_where(pred_sda, sda, "a pose of a costume the mod does not know", true);
        Il2CppObject *data = OBJ_AT(sda, LC.sda_data);
        for (int k = 0; k < l->n; k++) { void *a[1] = { il2cpp_string_new(l->name[k]) }; l->anim[k] = data ? invoke(LC.find, data, a, "SkeletonData.FindAnimation") : NULL; }
        l->own = true; handle_free(l->by); l->by = il2cpp_gchandle_new_weakref(self, false);
    } else {
        Il2CppObject *by = il2cpp_gchandle_get_target(l->by);
        if (by != self && by && obj_alive(by)) return;   // another component on the same asset: the one that asked decides
        l->own = false; dm_swap_graphic(self, sda, "SkeletonGraphic.Update (the later costume's pose ended)");
    }
    tracks_put(self, sda, t, n_tracks);
}
// A SkeletonGraphic whose asset is new or changed since the last look: swap the asset; if it had been parsed vanilla
// already, make the component parse it again before the caller builds its mesh.
static void dm_check_swap_graphic(Il2CppObject *self, const char *who) {
    Il2CppObject *sda = *(Il2CppObject **)((char *)self + R.off_SG_sda);
    if (preview_owns(self, sda)) return;   // the manager's live preview: never swapped, never noted as seen
    bool fresh; dm_seen_t *e = dm_seen_slot(self, &fresh);
    uint64_t ep = dm_epoch();
    bool again = !fresh && e->sda == sda && e->epoch != ep;   // the same asset, but the mods changed since the last look
    if (!fresh && e->sda == sda && !again) { if (g_later_n) later_frame(self, sda); return; }
    e->sda = sda; e->epoch = ep;
    if (fresh) dm_note_prefab(self);
    if (!sda) return;
    char whob[64]; if (again) { snprintf(whob, sizeof whob, "%s (mods changed)", who); who = whob; }
    dm_swap_graphic(self, sda, who);
    later_frame(self, sda);
}
static void dm_swap_graphic(Il2CppObject *self, Il2CppObject *sda, const char *who) {
    record_t van; bool before = record_find_live(sda, &van);
    Il2CppObject *own = LC.ok && !before ? OBJ_AT(sda, LC.sda_data) : NULL; track_t t[TRACKS]; int n_tracks = own ? tracks_take(self, t) : 0;
    swap_note_t note; replace_spine_data(sda, self, who, &note);
    char extra[200] = ""; int level = 0;
    if (!before && record_find_live(sda, &van)) {
        Il2CppObject *v = invoke(R.SkeletonGraphic_get_IsValid, self, NULL, "SkeletonGraphic.get_IsValid");
        if (v && *(bool *)il2cpp_object_unbox(v)) {   // parsed vanilla already: parse the mod now
            bool overwrite = true; void *args[1] = { &overwrite }; uint64_t t0 = rc_now_ms();
            LOG_CTX(SPINE, note.name[0] ? note.name : NULL);
            invoke(R.SkeletonGraphic_Initialize, self, args, "SkeletonGraphic.Initialize(true) after the swap");
            LOG_CTX_END();
            Il2CppObject *v2 = invoke(R.SkeletonGraphic_get_IsValid, self, NULL, "SkeletonGraphic.get_IsValid");
            bool ok = v2 && *(bool *)il2cpp_object_unbox(v2);
            snprintf(extra, sizeof extra, "; re-initialised in %llu ms%s", (unsigned long long)(rc_now_ms() - t0),
                     ok ? "" : ", but the component is still invalid (Spine rejected the mod's skeleton or atlas; the game's log has the reason)");
            if (!ok) level = 1;
        }
    }
    if (note.replaced) swap_log(&note, who, level, extra);
    if (note.name[0]) level_mod_skeleton(sda, note.name);
    if (own && !note.replaced) later_forget(sda);   // the asset is the game's
    else if (own && later_learn(sda, own, note.name)) tracks_put(self, sda, t, n_tracks);
    schedule_spine_tweaks(self);
}
static void dmv_SG_Rebuild(Il2CppObject *self, int32_t update, const MethodInfo *mi) { dm_check_swap_graphic(self, "SkeletonGraphic.Rebuild"); dmo_SG_Rebuild(self, update, mi); }
static void dmv_SG_UpdateF(Il2CppObject *self, float dt, const MethodInfo *mi) { dm_check_swap_graphic(self, "SkeletonGraphic.Update"); dmo_SG_UpdateF(self, dt, mi); }
// SkeletonRenderer family: Initialize is virtual, so one prefix serves all three; the original is the one of
// the object's class (each class has its own override and its own patched slot).
static void dmv_SR_Initialize(Il2CppObject *self, bool overwrite, bool quiet, const MethodInfo *mi) {
    Il2CppClass *k = il2cpp_object_get_class ? il2cpp_object_get_class(self) : NULL;
    void (*orig)(Il2CppObject *, bool, bool, const MethodInfo *) = k == R.SkeletonAnimation && dmo_SA_Init ? dmo_SA_Init : k == R.SkeletonMecanim && dmo_SM_Init ? dmo_SM_Init : dmo_SR_Init;
    Il2CppObject *sda = *(Il2CppObject **)((char *)self + R.off_SR_sda);
    if (preview_owns(self, sda)) { orig(self, overwrite, quiet, mi); return; }   // the manager's live preview: the original alone
    bool fresh; dm_seen_t *e = dm_seen_slot(self, &fresh);
    e->sda = sda; e->epoch = dm_epoch();
    if (fresh) dm_note_prefab(self);
    bool valid = *(bool *)((char *)self + R.off_SR_valid);
    swap_note_t note; note.replaced = false; note.name[0] = 0;
    if (!valid && sda) replace_spine_data(sda, self, "SkeletonRenderer.Initialize", &note);
    orig(self, overwrite, quiet, mi);
    if (note.name[0]) level_mod_skeleton(sda, note.name);
    if (note.replaced) {   // the component parsed the mod's data in that call: did Spine accept it?
        bool ok = *(bool *)((char *)self + R.off_SR_valid);
        swap_log(&note, k == R.SkeletonAnimation ? "SkeletonAnimation.Initialize" : k == R.SkeletonMecanim ? "SkeletonMecanim.Initialize" : "SkeletonRenderer.Initialize", ok ? 0 : 1,
                 ok ? NULL : "; the component is not valid after Initialize (Spine rejected the mod's skeleton or atlas; the game's log has the reason)");
    }
}
static void dm_Canvas_Tick(const MethodInfo *mi) {
    static atomic_bool logged; if (!atomic_exchange(&logged, true)) { LOG(HOOK, "Canvas.SendWillRenderCanvases: first tick seen (%.1f s after start)", bd2_uptime_s()); unity_version_probe(); }
    g_dm_reg_gen = bd2_reg_generation();   // once a frame: the seen-slot epoch follows every rescan that changed the active set
    if (g_jobs_n || g_force_n) tweaks_tick();
    level_frame();
#ifdef BD2_EXT
    ext_frame();
#endif
    reconcile_tick();
    icons_tick();
    preview_tick();
    characters_tick();
    char_page_tick();
    dmo_Canvas_Tick(mi);
}
// ---- ahead-of-time bake of the texture cache (0.6.8; setting bake_pages = on | off, bake_parallel = decoders).
// Every enabled mod's atlas pages are decoded and compressed into cache/tex while the game is quiet, from the title
// screen on (the game sits near 1 GB there), so a page is built once in the lifetime of a mod and every later load,
// first sight in a scene included, is a 4-16 MiB upload with no decode and no RGBA32 transient. Nothing of it runs
// on the main thread: the PNG decode is the slow, single-threaded part (40-100 ms a page on the Mac, several times
// that on the phone), so `bake_parallel` pages decode at once on a concurrent queue, under a byte budget on the
// decoded pages in flight; the system ASTC encoder already spreads one page over every core, so encodes are
// serialized behind a mutex. A memo (cache/tex/pages.txt, core/texcache.c: each PNG's path inside Documents, size, mtime
// and cache name) spares the pages already baked from being read and hashed again; after a pass the sweep deletes the
// baked pages no mod in the folder uses any more (0.7.1). A pass starts when the engine is up and there is memory for one decode
// (mem_room_for, 0.6.14: measured against the process's headroom on phones and the device's free memory on the Mac, not
// a fixed footprint), again when the mods or the settings changed (0.6.13: a rescan that found nothing new starts none,
// and there is no timer; items deferred for memory are tried again after BAKE_RETRY_MS). Inside a pass every item is
// checked the same way against its own transient need (twice the page's RGBA size; the JSON's size for a skeleton),
// pages are skipped while a memory warning is less than BAKE_QUIET_MS old, and the decoded bytes in flight stay under
// a cap that the headroom lowers from BAKE_INFLIGHT_MB. Where the room is short, the cache gives way first (API 21:
// tex_make_room at the pass's start, tex_demand_serve for an item), and what it gave up joins the cap.
#define BAKE_PASS_NEED_MB 64   // what a pass needs to be worth starting: one large page decode
#define BAKE_QUIET_MS 20000
#define BAKE_RETRY_MS 60000   // items deferred for memory are tried again after this, once there is room again
#define BAKE_INFLIGHT_MB 640
typedef struct { char png[1400]; char name[96]; } bake_page_t;
static struct {
    pthread_mutex_t mu; pthread_cond_t cv; pthread_mutex_t enc_mu;
    atomic_int state;            // 0 idle, 1 a pass is running, 2 finished, 3 checking what the cache already holds (not "running": no ring)
    atomic_bool stop;
    atomic_int total, done, skipped, failed, deferred;
    size_t inflight;             // decoded bytes in flight (under mu)
    uint64_t started_ms, finished_ms, gen, last_warning_ms; int passes, parallel;
    bool pages, skels; atomic_int sk_total, sk_done, sk_skipped, sk_unsupported, sk_failed, sk_deferred;   // the skeleton phase (0.6.12)
    atomic_int phase;            // 0 listing / idle, 1 pages, 2 skeletons (the manager's progress ring, API 12)
    uint64_t cfg; int deferred_last;   // what the last pass depended on (settings), and how many items it deferred for memory
    atomic_int fail_logged;      // page failures named in the log this pass (the first 8)
    uint64_t held_since; char held_why[160], held_at[12];   // a due pass held back by the memory gate (main thread; Status reads held_why/held_at)
    size_t inflight_cap; char defer_why[160];   // this pass: the in-flight cap from the headroom, and why the first item was deferred
} BK = { .mu = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER, .enc_mu = PTHREAD_MUTEX_INITIALIZER };
static bool bake_cache_current(const char *path, int block) {   // a BD2TEX03 file in the wanted ASTC format already there?
    FILE *f = fopen(path, "rb"); if (!f) return false;
    texhdr3_t hd; bool ok = fread(&hd, sizeof hd, 1, f) == 1 && !memcmp(hd.magic, "BD2TEX03", 8) && hd.format == (uint32_t)tex_astc_format(block); fclose(f);
    return ok;
}
// Worker: room for this item now? If not, the cache gives way (API 21): the next frame evicts for it
// (tex_demand_serve), and it looks again for up to 3 s while the engine releases that memory; when nothing could be
// evicted it stops looking at once. The item is deferred otherwise, and the first refusal of a pass kept for the summary.
static bool bake_item_room(size_t need) {
    char why[160];
    if (mem_room_for(need, why, sizeof why)) return true;
    unsigned seq = atomic_load(&TM.demand_seq);
    atomic_fetch_add(&TM.demand_bytes, need);
    bool served = false;
    for (int i = 0; i < 30 && !atomic_load(&BK.stop); i++) {
        usleep(100000);
        if (mem_room_for(need, why, sizeof why)) return true;
        if (!served && atomic_load(&TM.demand_seq) != seq) { served = true; if (!atomic_load(&TM.demand_freed)) break; }
    }
    pthread_mutex_lock(&BK.mu); if (!BK.defer_why[0]) snprintf(BK.defer_why, sizeof BK.defer_why, "%s", why); pthread_mutex_unlock(&BK.mu);
    return false;
}
static void bake_cap_grow(size_t freed) {   // main thread: what the cache gave up for the bake may be in flight too
    pthread_mutex_lock(&BK.mu);
    size_t cap = BK.inflight_cap + freed, max = (size_t)BAKE_INFLIGHT_MB << 20;
    BK.inflight_cap = cap > max ? max : cap;
    pthread_cond_broadcast(&BK.cv);
    pthread_mutex_unlock(&BK.mu);
}
static void bake_budget_wait(size_t bytes) {   // worker: admit `bytes` of decoded pages, waiting while others are in flight
    pthread_mutex_lock(&BK.mu);
    size_t cap = BK.inflight_cap ? BK.inflight_cap : (size_t)BAKE_INFLIGHT_MB << 20;
    while (BK.inflight && BK.inflight + bytes > cap && !atomic_load(&BK.stop)) pthread_cond_wait(&BK.cv, &BK.mu);
    BK.inflight += bytes;
    pthread_mutex_unlock(&BK.mu);
}
static void bake_budget_release(size_t bytes) { pthread_mutex_lock(&BK.mu); BK.inflight -= bytes; pthread_cond_broadcast(&BK.cv); pthread_mutex_unlock(&BK.mu); }
typedef struct { bake_page_t page; int block; } bake_job_t;
static bool page_known_baked(const bake_page_t *p, int block) {   // the memo knows this PNG and its cache file is current (a stat and a header read)
    struct stat st; if (stat(p->png, &st) != 0) return false;
    char name[33], path[1400]; if (!bd2_tc_known(bd2ml_base_dir(), p->png, &st, name)) return false;
    bd2_tc_file(bd2ml_base_dir(), name, path, sizeof path);
    return bake_cache_current(path, block);
}
static void bake_page_failed(const bake_job_t *j, const char *why) {   // counted; the first 8 of a pass are named
    atomic_fetch_add(&BK.failed, 1);
    if (atomic_fetch_add(&BK.fail_logged, 1) >= 8) return;
    char rel[1400]; bd2_rel_of(j->page.png, rel, sizeof rel);
    LOGW(BAKE, "page '%s': %s; it is not cached (the mod still loads it from the PNG)", rel, why);
}
static void bake_job(void *arg) {   // concurrent queue: one page, start to finish, no engine calls
    bake_job_t *j = arg;
    do {
        if (atomic_load(&BK.stop)) break;
        struct stat st; if (stat(j->page.png, &st) != 0) { bake_page_failed(j, "missing"); break; }
        unsigned char hdr[24]; FILE *f = fopen(j->page.png, "rb"); size_t hn = f ? fread(hdr, 1, 24, f) : 0; if (f) fclose(f);
        int pw = 0, ph = 0; if (hn != 24 || !png_dims(hdr, 24, &pw, &ph)) { bake_page_failed(j, "not a PNG (no readable header)"); break; }
        if (page_known_baked(&j->page, j->block)) { atomic_fetch_add(&BK.skipped, 1); break; }
        size_t n; unsigned char *png = read_file(j->page.png, &n); if (!png) { bake_page_failed(j, "not readable"); break; }
        char name[33], path[1400]; bd2_tc_key(png, n, name); bd2_tc_file(bd2ml_base_dir(), name, path, sizeof path);
        bd2_tc_note(bd2ml_base_dir(), j->page.png, &st, name);   // remembered before any deferral, so the sweep keeps its file
        if (bake_cache_current(path, j->block)) { atomic_fetch_add(&BK.skipped, 1); free(png); break; }
        // memory: the decode holds ImageIO's buffer and ours (2x RGBA) for a moment; the whole pass stays under the budget and the footprint gate
        size_t need = (size_t)pw * (size_t)ph * 4 * 2;
        if (!bake_item_room(need) || rc_now_ms() - BK.last_warning_ms < BAKE_QUIET_MS) { atomic_fetch_add(&BK.deferred, 1); free(png); break; }
        bake_budget_wait(need);
        int ow = 0, oh = 0, dw = pw, dh = ph; unsigned char *rgba = png_decode_rgba(png, n, false, &dw, &dh, &ow, &oh); free(png);
        unsigned char *blocks = NULL; size_t len = 0; int W = 0, H = 0;
        if (rgba) { pthread_mutex_lock(&BK.enc_mu); blocks = tex_page_to_astc(rgba, ow, oh, j->block, &W, &H, &len); pthread_mutex_unlock(&BK.enc_mu); }   // tex_page_to_astc consumes rgba
        bake_budget_release(need);
        if (!blocks) { bake_page_failed(j, rgba ? "the ASTC encoder failed" : "ImageIO could not decode it"); break; }
        int decl_w = (W != pw || H != ph) ? W : 0, decl_h = (W != pw || H != ph) ? H : 0;
        tex_cache_write(path, W, H, tex_astc_format(j->block), blocks, len, decl_w, decl_h, TEX_ENC_APPLE); free(blocks);
        int d = atomic_fetch_add(&BK.done, 1) + 1;
        int tot = atomic_load(&BK.total);
        if (tot >= 20 && d * 10 / tot != (d - 1) * 10 / tot) LOG(BAKE, "pass %d: %d of %d page(s) baked (%d%%)", BK.passes, d, tot, d * 100 / tot);
    } while (0);
    free(j);
}
typedef struct { char json[1400]; char name[128]; bool is_json; int need, ver, target; } skel_job_t;   // json: the skeleton file, a JSON or (0.8.1) a .skel of an older Spine
static void skel_job(void *arg) {   // concurrent queue: one skeleton file -> cache/skel, no engine calls
    skel_job_t *j = arg;
    do {
        if (atomic_load(&BK.stop)) break;
        struct stat st; if (stat(j->json, &st) != 0) { atomic_fetch_add(&BK.sk_failed, 1); break; }
        if (skel_cache_state(j->json, &st, j->target) != 0) { atomic_fetch_add(&BK.sk_skipped, 1); break; }
        size_t need = j->is_json ? (size_t)st.st_size : (size_t)st.st_size * 2;   // a JSON: tokens + output stay under the input's size (33 MiB held for a 54 MiB JSON); a .skel: its output and a little more
        if (!bake_item_room(need) || rc_now_ms() - BK.last_warning_ms < BAKE_QUIET_MS) { atomic_fetch_add(&BK.sk_deferred, 1); break; }
        int fd = open(j->json, O_RDONLY); if (fd < 0) { atomic_fetch_add(&BK.sk_failed, 1); break; }
        size_t len = (size_t)st.st_size; void *map = len ? mmap(NULL, len, PROT_READ, MAP_PRIVATE | MAP_FILE, fd, 0) : NULL; close(fd);   // clean file-backed pages: not in the footprint
        if (len && map == MAP_FAILED) { atomic_fetch_add(&BK.sk_failed, 1); break; }
        bake_budget_wait(need);
        uint64_t t0 = rc_now_ms(); unsigned char *bin = NULL; size_t bn = 0, peak = 0; char err[240] = ""; int restated = 0;
        int rc = skel_convert(map ? (const unsigned char *)map : (const unsigned char *)"", len, j->is_json, (skel_need_t)j->need, &bin, &bn, err, sizeof err, &peak, &restated);
        uint64_t ms = rc_now_ms() - t0;
        if (map) munmap(map, len);
        bake_budget_release(need);
        if (rc == 0) {
            bool ok = skel_cache_write(j->json, &st, j->target, bin, bn, 0, restated); free(bin);
            if (!ok) { atomic_fetch_add(&BK.sk_failed, 1); LOGE(BAKE, "%s: cannot write its cache/skel entry (%s)", j->name, strerror(errno)); break; }
            atomic_fetch_add(&BK.sk_done, 1);
            if (j->need == SK_MUST) {
                char rs[64] = ""; if (restated) snprintf(rs, sizeof rs, "; %d mesh(es) with a restated hull count", restated);
                LOG(BAKE, "%s: Spine %d.%d %s %.1f MiB -> Spine %d.%d binary %.1f MiB in %llu ms (%.0f MiB held%s)", j->name, j->ver / 100, j->ver % 100, j->is_json ? "JSON" : ".skel",
                    (double)len / 1048576.0, j->target / 100, j->target % 100, (double)bn / 1048576.0, (unsigned long long)ms, (double)peak / 1048576.0, rs);
            } else LOG(BAKE, "%s: JSON %.1f MiB -> Spine binary %.1f MiB in %llu ms (%.0f MiB held)", j->name, (double)len / 1048576.0, (double)bn / 1048576.0, (unsigned long long)ms, (double)peak / 1048576.0);
        } else {
            skel_cache_write(j->json, &st, j->target, NULL, 0, rc, 0);   // remembered: the next pass does not parse it again
            atomic_fetch_add(rc == 2 ? &BK.sk_unsupported : &BK.sk_failed, 1);
            char rel[1400]; bd2_rel_of(j->json, rel, sizeof rel);
            LOGW(BAKE, "%s '%s': not converted: %s (%s); %s", j->name, rel, rc == 2 ? "the binary format cannot carry it" : "the converter cannot read it", err,
                 j->need == SK_MUST ? "it cannot load on this version of the game" : "it loads as JSON");
        }
    } while (0);
    free(j);
}
// After a pass whose page phase ran to the end: the baked pages no mod in the folder uses any more go, those of mods that
// are switched off stay (0.7.1, core/texcache.c). Files written since the pass started stay too.
static void bake_sweep(time_t pass_wall) {
    bd2_tc_sweep_t r;
    if (!bd2_tc_sweep(bd2ml_base_dir(), pass_wall, &r)) return;
    if (r.migrated) LOG(TEX, "cache: the list of baked pages moved to pages.txt (%d page(s) of the old index.txt hashed once)", r.migrated);
    if (r.removed) LOG(TEX, "cache: removed %d baked page(s), %.0f MiB, that no mod in the folder uses any more; %d kept", r.removed, (double)r.removed_bytes / 1048576.0, r.kept);
}
static void bake_coordinator(void *unused) {   // background queue: lists the pages and the skeletons, fans them out, reports
    (void)unused;
    time_t pass_wall = time(NULL);
    bd2_reg_brief_t *mods = calloc(1024, sizeof *mods); int nm = mods ? bd2_reg_active_list(mods, 1024) : 0;
    int par = BK.parallel > 0 ? BK.parallel : 1;
    dispatch_group_t grp = dispatch_group_create(); dispatch_semaphore_t slots = dispatch_semaphore_create(par);
    dispatch_queue_t q = dispatch_get_global_queue(QOS_CLASS_UTILITY, 0);
    // both lists first, so the pass has a known size for the manager's progress ring (bd2ml_background)
    bake_page_t *pages = NULL; int np = 0, cap = 0;
    if (BK.pages) for (int i = 0; i < nm; i++) {
        char *atlas = find_file_with_ext(mods[i].folder, ".atlas"); if (!atlas) continue;
        size_t n; unsigned char *raw = read_file(atlas, &n);
        if (raw) {
            char *names[32]; int k = atlas_page_names(strip_bom((char *)raw), names, 32);
            for (int j = 0; j < k; j++) {
                if (np == cap) { cap = cap ? cap * 2 : 256; pages = realloc(pages, (size_t)cap * sizeof *pages); }
                if (pages) { snprintf(pages[np].png, sizeof pages[np].png, "%s/%s.png", mods[i].folder, names[j]); snprintf(pages[np].name, sizeof pages[np].name, "%s", names[j]); np++; }
                free(names[j]);
            }
            free(raw);
        }
        free(atlas);
    }
    skel_job_t *jobs = NULL; int ns = 0, scap = 0;
    if (BK.skels) {   // 0.6.12: every JSON skeleton of an enabled mod becomes a Spine binary in cache/skel. 0.8.1: and every skeleton, JSON or .skel, made for an older Spine becomes the game's
        int game = bd2_game_spine();
        skel_cache_mkdir(); int swept = skel_cache_sweep(); if (swept) LOG(BAKE, "skeleton cache: removed %d entr%s whose skeleton file is gone or changed, or that another Spine made", swept, swept == 1 ? "y" : "ies");
        for (int i = 0; i < nm; i++) {
            char *src = mod_skel_file(mods[i].folder); if (!src) continue;
            bool isj = has_suffix_ci(src, ".json"); int ver = skel_file_version(src, NULL);
            skel_need_t need = skel_need(ver, isj, game);
            if (need == SK_MUST || (need == SK_OPT && TM.skelconv)) {
                if (ns == scap) { scap = scap ? scap * 2 : 64; jobs = realloc(jobs, (size_t)scap * sizeof *jobs); }
                if (jobs) {
                    snprintf(jobs[ns].json, sizeof jobs[ns].json, "%s", src); snprintf(jobs[ns].name, sizeof jobs[ns].name, "%s", mods[i].name);
                    jobs[ns].is_json = isj; jobs[ns].need = need; jobs[ns].ver = ver; jobs[ns].target = game; ns++;
                }
            }
            free(src);
        }
    }
    // The check: what the cache already holds costs a stat (and the index) per page and a header read per skeleton,
    // sequentially here, so a pass with nothing to do never counts as running and never shows on the ring (0.6.13; before,
    // every rescan started a full pass and every item was a job).
    int block = TM.astc_block, np_todo = 0, ns_todo = 0;
    uint64_t t_check = rc_now_ms();
    if (BK.pages) {
        for (int i = 0; i < np; i++) {
            if (page_known_baked(&pages[i], block)) atomic_fetch_add(&BK.skipped, 1);
            else pages[np_todo++] = pages[i];
        }
    }
    for (int i = 0; i < ns; i++) {
        struct stat st;
        if (stat(jobs[i].json, &st) == 0 && skel_cache_state(jobs[i].json, &st, jobs[i].target) != 0) atomic_fetch_add(&BK.sk_skipped, 1);
        else jobs[ns_todo++] = jobs[i];
    }
    atomic_store(&BK.total, np_todo); atomic_store(&BK.sk_total, ns_todo);
    if (np_todo == 0 && ns_todo == 0) {
        LOG(BAKE, "pass %d: nothing to do (%d page(s), %d skeleton(s) of %d mod(s) cached; checked in %llu ms)", BK.passes, np, ns, nm, (unsigned long long)(rc_now_ms() - t_check));
        free(pages); free(jobs); free(mods);
        if (BK.pages && !atomic_load(&BK.stop)) bake_sweep(pass_wall);
        BK.finished_ms = rc_now_ms(); BK.deferred_last = 0;
        atomic_store(&BK.phase, 0); atomic_store(&BK.state, 2);
        return;
    }
    atomic_store(&BK.state, 1);
    LOG(BAKE, "pass %d: %d of %d page(s) and %d of %d skeleton(s) of %d mod(s) to do, %d at once, ASTC %dx%d (checked in %llu ms)", BK.passes, np_todo, np, ns_todo, ns, nm, par, block, block, (unsigned long long)(rc_now_ms() - t_check));
    atomic_store(&BK.fail_logged, 0);
    if (BK.pages && np_todo) {
        atomic_store(&BK.phase, 1);
        for (int i = 0; i < np_todo && !atomic_load(&BK.stop); i++) {
            bake_job_t *j = calloc(1, sizeof *j); if (!j) break;
            j->page = pages[i]; j->block = block;
            dispatch_semaphore_wait(slots, DISPATCH_TIME_FOREVER);
            dispatch_group_async(grp, q, ^{ bake_job(j); dispatch_semaphore_signal(slots); });
        }
        dispatch_group_wait(grp, DISPATCH_TIME_FOREVER);
        int pf = atomic_load(&BK.failed), pdf = atomic_load(&BK.deferred);
        LOGL(pf ? 1 : 0, BAKE, "pass %d: pages done in %llu s: %d baked, %d cached, %d deferred (memory), %d failed%s%s", BK.passes,
             (unsigned long long)((rc_now_ms() - BK.started_ms) / 1000), atomic_load(&BK.done), atomic_load(&BK.skipped), pdf, pf, pdf ? "; deferred ones are tried again 60 s after the pass; first deferral: " : "", pdf ? BK.defer_why : "");
    }
    free(pages);
    if (BK.pages && !atomic_load(&BK.stop)) bake_sweep(pass_wall);
    if (BK.skels && ns_todo && !atomic_load(&BK.stop)) {
        atomic_store(&BK.phase, 2);
        uint64_t t0 = rc_now_ms();
        for (int i = 0; i < ns_todo && !atomic_load(&BK.stop); i++) {
            skel_job_t *j = malloc(sizeof *j); if (!j) break; *j = jobs[i];
            dispatch_semaphore_wait(slots, DISPATCH_TIME_FOREVER);
            dispatch_group_async(grp, q, ^{ skel_job(j); dispatch_semaphore_signal(slots); });
        }
        dispatch_group_wait(grp, DISPATCH_TIME_FOREVER);
        int sf = atomic_load(&BK.sk_failed);
        int sdf = atomic_load(&BK.sk_deferred);
        LOGL(sf ? 1 : 0, BAKE, "pass %d: skeletons done in %llu s: %d converted, %d cached, %d the binary cannot carry, %d failed, %d deferred (memory)%s%s", BK.passes,
             (unsigned long long)((rc_now_ms() - t0) / 1000), atomic_load(&BK.sk_done), atomic_load(&BK.sk_skipped), atomic_load(&BK.sk_unsupported), sf, sdf, sdf ? "; first deferral: " : "", sdf ? BK.defer_why : "");
    }
    BK.deferred_last = atomic_load(&BK.deferred) + atomic_load(&BK.sk_deferred);
    free(jobs); free(mods);
    BK.finished_ms = rc_now_ms();
    atomic_store(&BK.phase, 0);
    atomic_store(&BK.state, 2);
}
static void tex_bake_tick(void) {   // main thread, ~1 Hz from the reconcile tick: starts passes; the work itself never touches this thread
    tex_settings_refresh(false);
    if (!atomic_load(&g_resolved)) return;
    bool pages = TM.bake && tex_compress_wanted();   // the page phase: compressed pages wanted and ASTC available
    if (pages) { tex_astc_probe(); pages = TM.astc_ok; }
    int game = bd2_game_spine();
    bool skels = game && (TM.skelconv || game > 401);   // the skeleton phase (0.6.12): on PlayCover too, where pages stay original. 0.8.1: always on a game whose Spine is newer than 4.1 (older mods must be converted)
    if (!pages && !skels) return;
    int st = atomic_load(&BK.state);
    if (st == 1 || st == 3) return;
    uint64_t t = rc_now_ms(), gen = bd2_reg_generation();
    uint64_t cfg = (uint64_t)pages | (uint64_t)skels << 1 | (uint64_t)TM.astc_block << 8;   // what a pass depends on
    // A pass runs on a change (0.6.13): the first of the session, the registry (an import, a mod switched or changed on
    // disk; a rescan that found nothing new does not count), the settings; and again after BAKE_RETRY_MS when the last
    // pass had to defer items for memory. Not on a timer: a pass that finds everything cached is noise.
    bool due = BK.passes == 0 || gen != BK.gen || cfg != BK.cfg || (BK.deferred_last > 0 && t - BK.finished_ms > BAKE_RETRY_MS);
    if (!due) return;
    // not while memory is short (the cache gives way first, API 21) or right after a warning: held, said once per episode
    char room_why[160] = ""; size_t gave = 0;
    bool quiet = t - BK.last_warning_ms < BAKE_QUIET_MS;
    bool room = !quiet && (mem_room_for((size_t)BAKE_PASS_NEED_MB << 20, room_why, sizeof room_why)
                           || tex_make_room((size_t)BAKE_PASS_NEED_MB << 20, "the bake", 0, &gave));
    if (!room) {
        if (!BK.held_since) {
            BK.held_since = t; time_t now = time(NULL); struct tm tmv; localtime_r(&now, &tmv); strftime(BK.held_at, sizeof BK.held_at, "%H:%M:%S", &tmv);
            if (!quiet) snprintf(BK.held_why, sizeof BK.held_why, "%s", room_why);
            else snprintf(BK.held_why, sizeof BK.held_why, "a memory warning less than %d s ago", BAKE_QUIET_MS / 1000);
            LOG(BAKE, "pass due, held: %s (it starts once there is room)", BK.held_why);
        }
        return;
    }
    if (BK.held_since) { LOG(BAKE, "pass %d starts after %.0f s held", BK.passes + 1, (t - BK.held_since) / 1000.0); BK.held_since = 0; BK.held_why[0] = 0; }
    if (pages) tex_cache_mkdir();
    BK.gen = gen; BK.cfg = cfg; BK.passes++; BK.started_ms = t; BK.parallel = TM.bake_parallel; BK.pages = pages; BK.skels = skels;
    BK.inflight_cap = bake_inflight_cap() + gave; if (BK.inflight_cap > (size_t)BAKE_INFLIGHT_MB << 20) BK.inflight_cap = (size_t)BAKE_INFLIGHT_MB << 20;
    BK.defer_why[0] = 0;
    atomic_store(&BK.total, 0); atomic_store(&BK.done, 0); atomic_store(&BK.skipped, 0); atomic_store(&BK.failed, 0); atomic_store(&BK.deferred, 0); atomic_store(&BK.stop, false);
    atomic_store(&BK.sk_total, 0); atomic_store(&BK.sk_done, 0); atomic_store(&BK.sk_skipped, 0); atomic_store(&BK.sk_unsupported, 0); atomic_store(&BK.sk_failed, 0); atomic_store(&BK.sk_deferred, 0);
    atomic_store(&BK.state, 3);
    dispatch_async_f(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), NULL, bake_coordinator);
}
int bd2_tex_astc(void) { return TM.astc_ok ? TM.astc_block : 0; }
bool bd2_bake_held(char *out, size_t cap) { if (!BK.held_why[0]) return false; snprintf(out, cap, "held since %s (%s)", BK.held_at, BK.held_why); return true; }
void bd2_tex_bake(int *state, int *total, int *done, int *skipped, int *failed, int *deferred) {
    if (state) *state = atomic_load(&BK.state); if (total) *total = atomic_load(&BK.total); if (done) *done = atomic_load(&BK.done);
    if (skipped) *skipped = atomic_load(&BK.skipped); if (failed) *failed = atomic_load(&BK.failed); if (deferred) *deferred = atomic_load(&BK.deferred);
}
void bd2_skel_bake(int *total, int *done, int *skipped, int *unsupported, int *failed, int *deferred) {
    if (total) *total = atomic_load(&BK.sk_total); if (done) *done = atomic_load(&BK.sk_done); if (skipped) *skipped = atomic_load(&BK.sk_skipped);
    if (unsupported) *unsupported = atomic_load(&BK.sk_unsupported); if (failed) *failed = atomic_load(&BK.sk_failed); if (deferred) *deferred = atomic_load(&BK.sk_deferred);
}
void bd2_skel_loads(int *binary, int *json) { if (binary) *binary = TM.skel_binary; if (json) *json = TM.skel_json; }
int bd2_skel_compat_loads(void) { return TM.skel_compat; }
int bd2_bake_progress(int *done, int *total, char *what, size_t cap) {   // API 12: the whole pass, for the manager's progress ring
    int running = atomic_load(&BK.state) == 1;
    int pd = atomic_load(&BK.done) + atomic_load(&BK.skipped) + atomic_load(&BK.failed) + atomic_load(&BK.deferred);
    int sd = atomic_load(&BK.sk_done) + atomic_load(&BK.sk_skipped) + atomic_load(&BK.sk_unsupported) + atomic_load(&BK.sk_failed) + atomic_load(&BK.sk_deferred);
    if (done) *done = pd + sd;
    if (total) *total = atomic_load(&BK.total) + atomic_load(&BK.sk_total);
    if (what && cap) { int ph = atomic_load(&BK.phase); snprintf(what, cap, "%s", !running ? "" : ph == 1 ? "baking pages" : ph == 2 ? "converting skeletons" : "listing"); }
    return running;
}
static void reconcile_tick(void) {   // main thread, from the canvas tick (both modes); the items gate themselves (1-10 s)
    { double fp = mem_log_growth(); mem_limit_tick(fp); mem_trim_tick(fp); mem_history_tick(fp); }
    tex_evict_tick();
    tex_bake_tick();
    level_tick();
#ifdef BD2_EXT
    ext_tick();
#endif
}
// The lobby signal: MenuUI.Init (a virtual, patched like the Spine entry points) marks the moment the game's tables are
// certainly loaded. Nothing else of the menu is touched.
static void kc_summary(void);   // PlayCover keychain compat section below
static void (*dmo_Menu_Init)(Il2CppObject *, const MethodInfo *);
static void dmv_Menu_Init(Il2CppObject *self, const MethodInfo *mi) {
    dmo_Menu_Init(self, mi); atomic_store(&g_lobby_seen, true); tables_back("the lobby came up again"); kc_summary();   // the lobby cannot exist before the tables
#ifdef BD2_EXT
    ext_menu_init(self);
#endif
}
static const Il2CppImage *find_image(const char *name);   // bootstrap section below
static void install_lobby_watch(void) {   // main thread, after the Spine vtable patches (g_vt_base known)
    const Il2CppImage *game = find_image("Assembly-CSharp.dll");
    Il2CppClass *menu = game ? il2cpp_class_from_name(game, "", "MenuUI") : NULL;
    const MethodInfo *init = menu ? il2cpp_class_get_method_from_name(menu, "Init", 0) : NULL;
    if (init && patch_vslot(menu, init, (void *)dmv_Menu_Init, (void **)&dmo_Menu_Init, "MenuUI.Init", BD2_HOOK_LOBBY)) return;
    if (!init) hook_failed(BD2_HOOK_LOBBY, BD2_RC_NOT_FOUND);
    g_lobby_fallback_ms = rc_now_ms() + 30000;
    LOGW(HOOK, "MenuUI.Init: %s; the lobby counts as seen 30 s from now", init ? "not redirected" : menu ? "method not found" : "class MenuUI not found");
}

// ---------------------------------------------------------------- the game's character page (manager UI, API 23) ----
// The manager offers the mods of the costume the player is looking at (bd2ml_char_page_*). The game's character page
// is the UI class CharUI. While it shows a character it keeps the name of the standing art it asked for in its one
// string field ("illust_char000101_1"; emptied when the page is cleaned up), and that name carries the catalog id of
// the costume on screen, also when the game shows a skin.
// Data only, like the lobby signal: SetActive(bool) is a virtual of the game's UI base class, and the game's UI manager
// shows and hides every page through it. Its slot in CharUI's vtable is redirected and hands over the page object.
// From then on the canvas tick looks at that object four times a second: is it alive, is its GameObject active, which
// art does it name. Nothing of the page is changed, and without a character page nothing runs.
static void il2str_utf8(Il2CppString *s, char *out, size_t cap);   // the characters section, further down
static struct {
    pthread_mutex_t mu; bd2ml_char_page_fn fn; void *ctx; char id[8];   // mu: the callback and the published id ("" = no page on screen)
    size_t off_art; uint32_t h_page; uint64_t next_ms; bool seen;       // main thread from here on
    size_t off_info, off_info_id, off_info_costume; bool info_tried;    // the page's character (CharDBInfo), for the log line only
    void (*o_SetActive)(Il2CppObject *, bool, const MethodInfo *);
} CP = { .mu = PTHREAD_MUTEX_INITIALIZER };
bool bd2_char_page_costume(char *id, size_t cap) {
    pthread_mutex_lock(&CP.mu); bool on = CP.id[0] != 0; if (id && cap) snprintf(id, cap, "%s", CP.id); pthread_mutex_unlock(&CP.mu);
    return on;
}
void bd2_char_page_set_callback(bd2ml_char_page_fn fn, void *ctx) { pthread_mutex_lock(&CP.mu); CP.fn = fn; CP.ctx = ctx; pthread_mutex_unlock(&CP.mu); }
static bool art_costume_id(const char *art, char out[8]) {   // "illust_char000101_1" -> "000101": six digits, no more, after "char"
    for (const char *p = art; (p = strstr(p, "char")); p += 4) {
        int n = 0; while (n < 7 && p[4 + n] >= '0' && p[4 + n] <= '9') n++;
        if (n == 6) { memcpy(out, p + 4, 6); out[6] = 0; return true; }
    }
    out[0] = 0; return false;
}
static void char_page_publish(Il2CppObject *page, const char *id, const char *art, const char *why) {   // main thread; a line and a callback only when the answer changes
    pthread_mutex_lock(&CP.mu);
    bool same = !strcmp(CP.id, id); bd2ml_char_page_fn fn = CP.fn; void *ctx = CP.ctx;
    if (!same) snprintf(CP.id, sizeof CP.id, "%s", id);
    pthread_mutex_unlock(&CP.mu);
    if (same) return;
    if (id[0]) {
        // The line also says what the page itself holds: the character and the costume it wears. The id on screen is
        // the art's, and the game names some costumes' art by another id.
        char own[96] = ""; Il2CppObject *info = page && CP.off_info ? *(Il2CppObject **)((char *)page + CP.off_info) : NULL;
        if (info && !CP.info_tried) { CP.info_tried = true; Il2CppClass *k = il2cpp_object_get_class ? il2cpp_object_get_class(info) : NULL; CP.off_info_id = k ? field_off(k, "id_") : 0; CP.off_info_costume = k ? field_off(k, "costumeId_") : 0; }
        if (info && CP.off_info_id && CP.off_info_costume) snprintf(own, sizeof own, "; the page's character %d wears costume %d", *(int32_t *)((char *)info + CP.off_info_id), *(int32_t *)((char *)info + CP.off_info_costume));
        LOG(CHARS, "character page: costume %s on screen (art '%s'%s)", id, art, own);
    } else LOG(CHARS, "character page: %s", why);
    if (fn) fn(id[0] ? id : NULL, ctx);
}
static void char_page_tick(void) {   // canvas tick
    if (!CP.h_page) return;
    uint64_t t = rc_now_ms(); if (t < CP.next_ms) return;
    CP.next_ms = t + 250;
    Il2CppObject *p = il2cpp_gchandle_get_target(CP.h_page);
    if (!p || !obj_alive(p)) { handle_free(CP.h_page); CP.h_page = 0; char_page_publish(NULL, "", "", "gone (the game released the page)"); return; }
    Il2CppObject *go = comp_gameobject(p);
    if (!go || !obj_alive(go) || !go_active(go)) { char_page_publish(NULL, "", "", "closed or covered by another page"); return; }
    char art[96], id[8], why[160] = ""; il2str_utf8(*(Il2CppString **)((char *)p + CP.off_art), art, sizeof art);
    if (!art_costume_id(art, id)) snprintf(why, sizeof why, art[0] ? "open, but its art '%s' names no costume" : "open, no art asked for yet%s", art);
    char_page_publish(p, id, art, why);
}
static void dmv_CharUI_SetActive(Il2CppObject *self, bool on, const MethodInfo *mi) {
    CP.o_SetActive(self, on, mi);
    if (!self) return;
    if (!CP.h_page || il2cpp_gchandle_get_target(CP.h_page) != self) {   // a weak handle where the engine has them: the page's lifetime stays the game's
        handle_free(CP.h_page); CP.h_page = il2cpp_gchandle_new_weakref ? il2cpp_gchandle_new_weakref(self, false) : il2cpp_gchandle_new(self, false);
        if (!CP.seen) { CP.seen = true; LOG(CHARS, "character page: the game showed it for the first time this session (%.1f s after start)", bd2_uptime_s()); }
    }
    CP.next_ms = 0;   // looked at on the next frame
}
static void install_char_page_watch(void) {   // main thread, after the Spine vtable patches (g_vt_base known)
    const Il2CppImage *game = find_image("Assembly-CSharp.dll");
    Il2CppClass *k = game ? il2cpp_class_from_name(game, "", "CharUI") : NULL;
    const MethodInfo *m = k ? il2cpp_class_get_method_from_name(k, "SetActive", 1) : NULL;
    if (!m || !il2cpp_gchandle_get_target || !il2cpp_class_get_fields || !il2cpp_field_get_flags || !il2cpp_field_get_type) {
        LOGW(HOOK, "CharUI.SetActive: %s; the manager cannot tell which character page is open", !k ? "class CharUI not found" : !m ? "method not found" : "engine pieces missing");
        hook_failed(BD2_HOOK_CHARPAGE, BD2_RC_NOT_FOUND); return;
    }
    int strings = 0; size_t off = 0; void *it = NULL; FieldInfo *f;   // the art name is the page's one string field
    int infos = 0; size_t off_info = 0;
    while ((f = il2cpp_class_get_fields(k, &it))) {
        if (il2cpp_field_get_flags(f) & 0x10) continue;
        if (type_named(il2cpp_field_get_type(f), "System.String")) { strings++; off = il2cpp_field_get_offset(f); }
        else if (type_named(il2cpp_field_get_type(f), "Proto.Net.CharDBInfo")) { infos++; off_info = il2cpp_field_get_offset(f); }
    }
    CP.off_info = infos == 1 ? off_info : 0;
    if (strings != 1 || !off) {
        LOGW(HOOK, "CharUI.SetActive: CharUI has %d string field(s), expected the one that names its art; the manager cannot tell which character page is open", strings);
        hook_failed(BD2_HOOK_CHARPAGE, BD2_RC_NOT_FOUND); return;
    }
    CP.off_art = off;
    if (patch_vslot(k, m, (void *)dmv_CharUI_SetActive, (void **)&CP.o_SetActive, "CharUI.SetActive", BD2_HOOK_CHARPAGE)) LOG(CHARS, "character page: watched (CharUI keeps its art name at 0x%zx)", off);
}

static void install_age_gate_compat(void);   // defined with the compat sections below
static void install_iap_skip(void);         // same place
static bool install_data_mode(void) {
    bool ok = true;
    ok &= patch_vslot(R.SkeletonRenderer, R.SkeletonRenderer_Initialize, (void *)dmv_SR_Initialize, (void **)&dmo_SR_Init, "SkeletonRenderer.Initialize", BD2_HOOK_SR);
    ok &= patch_vslot(R.SkeletonAnimation, R.SkeletonAnimation_Initialize, (void *)dmv_SR_Initialize, (void **)&dmo_SA_Init, "SkeletonAnimation.Initialize", BD2_HOOK_SA);
    ok &= patch_vslot(R.SkeletonMecanim, R.SkeletonMecanim_Initialize, (void *)dmv_SR_Initialize, (void **)&dmo_SM_Init, "SkeletonMecanim.Initialize", BD2_HOOK_SM);
    const MethodInfo *sgRebuild = il2cpp_class_get_method_from_name(R.SkeletonGraphic, "Rebuild", 1), *sgUpdateF = il2cpp_class_get_method_from_name(R.SkeletonGraphic, "Update", 1);
    bool g = patch_vslot(R.SkeletonGraphic, sgRebuild, (void *)dmv_SG_Rebuild, (void **)&dmo_SG_Rebuild, "SkeletonGraphic.Rebuild", BD2_HOOK_SG);
    g &= patch_vslot(R.SkeletonGraphic, sgUpdateF, (void *)dmv_SG_UpdateF, (void **)&dmo_SG_UpdateF, "SkeletonGraphic.Update(float)", BD2_HOOK_SG);
    ok &= g;
    // The canvas tick is the loader's only frame tick: scene rules, texture eviction, the bake, the memory lines,
    // icons and character data all run from it.
    resolve_later();
    if (resolve_tweaks()) {
        R.tweaks_ok = patch_method(R.Canvas_SendWillRenderCanvases, (void *)dm_Canvas_Tick, (void **)&dmo_Canvas_Tick, "Canvas.SendWillRenderCanvases", BD2_HOOK_CANVAS);
        if (!R.tweaks_ok) LOGW(HOOK, "Canvas.SendWillRenderCanvases: not redirected: no frame tick, so scene rules, texture eviction, the bake, memory lines, icons and character data are off");
    } else LOGW(HOOK, "Canvas.SendWillRenderCanvases: not attempted (the scene-rule classes did not resolve): no frame tick, so scene rules, texture eviction, the bake, memory lines, icons and character data are off");
    resolve_tables();
    install_lobby_watch();
    install_char_page_watch();
    const Il2CppImage *game = find_image("Assembly-CSharp.dll");
    if (game) level_install(game);
#ifdef BD2_EXT
    ext_install();
#endif
    install_age_gate_compat();
    install_iap_skip();
    return ok;
}

static const char *type_class_name(const void *t) { Il2CppClass *k = t && il2cpp_class_from_type ? il2cpp_class_from_type(t) : NULL; return k ? il2cpp_class_get_name(k) : NULL; }
static bool col_add(Il2CppObject *o, void *arg) { const MethodInfo *m = obj_method(o, "Add", 1); if (!m) return false; void *a[1] = { arg }; invoke(m, o, a, "Add"); return true; }

static int patch_vslot_all(Il2CppClass *k, const MethodInfo *m, void *replacement, void **orig, const char *label, bd2_hook_id id);   // the core's redirect of every vtable entry that holds a method (defined further down)
// Redirects the read of a protobuf message (a table's row, a reply): its MergeFrom(CodedInputStream) and InternalMergeFrom.
// Returns the number of vtable entries redirected, 0 when there is none (the hook's state then says why).
static int patch_row_read(Il2CppClass *k, void *on_merge, void **merge, void *on_internal, void **internal, bd2_hook_id id) {
    void *it = NULL; const MethodInfo *m; int n = 0; char label[120]; bool found = false;
    while (k && (m = il2cpp_class_get_methods(k, &it))) {
        if (!m->name || il2cpp_method_get_param_count(m) != 1) continue;
        size_t nl = strlen(m->name); bool in = nl >= 17 && !strcmp(m->name + nl - 17, "InternalMergeFrom");
        if (!in && (strcmp(m->name, "MergeFrom") || !type_named(il2cpp_method_get_param(m, 0), "Google.Protobuf.CodedInputStream"))) continue;
        found = true; snprintf(label, sizeof label, "%s.%s", il2cpp_class_get_name(k), in ? "InternalMergeFrom" : "MergeFrom(CodedInputStream)");
        n += patch_vslot_all(k, m, in ? on_internal : on_merge, in ? internal : merge, label, id);
    }
    if (!found) hook_failed(id, BD2_RC_NOT_FOUND);
    return n;
}

#include "level.inc"
#ifdef BD2_EXT
#include "private/ext_core.inc"   // optional extension, not in this repository (after everything it uses)
#endif

// ---------------------------------------------------------------- bootstrap ----
static const Il2CppImage *find_image(const char *name) {
    size_t n = 0; const Il2CppAssembly **as = il2cpp_domain_get_assemblies(il2cpp_domain_get(), &n);
    for (size_t i = 0; i < n; i++) { const Il2CppImage *im = il2cpp_assembly_get_image(as[i]); if (!strcmp(il2cpp_image_get_name(im), name)) return im; }
    return NULL;
}
// "Name(T1, T2), Name(T1)": every overload of `name` with its parameter types, for a resolve line (cap bytes, cut).
static void method_overloads(Il2CppClass *k, const char *name, char *out, size_t cap) {
    size_t o = 0; out[0] = 0; int n = 0;
    void *it = NULL; const MethodInfo *m;
    while (k && (m = il2cpp_class_get_methods(k, &it)) && o + 8 < cap) {
        if (strcmp(m->name, name) != 0) continue;
        o += (size_t)snprintf(out + o, cap - o, "%s%s(", n++ ? ", " : "", name);
        int pc = (int)il2cpp_method_get_param_count(m);
        for (int i = 0; i < pc && o + 4 < cap; i++) {
            char *tn = il2cpp_type_get_name(il2cpp_method_get_param(m, i));
            o += (size_t)snprintf(out + o, cap - o, "%s%s", i ? ", " : "", tn ? tn : "?");
            if (tn && il2cpp_free) il2cpp_free(tn);
        }
        if (o + 1 < cap) { out[o++] = ')'; out[o] = 0; }
    }
    if (o >= cap) o = cap - 1;
    out[o] = 0;
    if (!n) snprintf(out, cap, "no method of that name");
}
// Overload-safe lookup: match method name, arg count and the full type names of every parameter. Without an exact
// match a single candidate of that name and arity is taken silently; with several the last one is used and all of
// them are logged (W), so a changed signature shows what the game has now.
static const MethodInfo *find_method_sig(Il2CppClass *k, const char *name, int argc, const char **types) {
    void *it = NULL; const MethodInfo *m; const MethodInfo *fallback = NULL; int candidates = 0;
    while ((m = il2cpp_class_get_methods(k, &it))) {
        if (strcmp(m->name, name) != 0 || (int)il2cpp_method_get_param_count(m) != argc) continue;
        bool match = true;
        for (int i = 0; i < argc && match; i++) {
            char *tn = il2cpp_type_get_name(il2cpp_method_get_param(m, i));
            if (!tn || strcmp(tn, types[i]) != 0) match = false;
            if (tn && il2cpp_free) il2cpp_free(tn);
        }
        if (match) return m;
        fallback = m; candidates++;
    }
    if (candidates > 1) {
        char ov[900]; method_overloads(k, name, ov, sizeof ov);
        LOGW(BOOT, "resolve: %s/%d: no exact signature match among %d overloads; using the last of: %s", name, argc, candidates, ov);
    }
    return fallback;
}
// The class, method and field lookups of the resolvers. A miss is E in resolve_all (mods off) and W in resolve_tweaks
// (scene rules off); it names what the game has instead, and the first miss of resolve_all goes to Status.
static int g_resolve_level = 2;   // set by the resolver running
static void resolve_note(const char *what) {
    if (g_resolve_level < 2) return;
    bd2_lock(); if (!bd2_state.resolve_miss[0]) snprintf(bd2_state.resolve_miss, sizeof bd2_state.resolve_miss, "%s", what); bd2_unlock();
}
static void resolve_class_miss(const Il2CppImage *img, const char *ns, const char *nm) {
    size_t nc = img && il2cpp_image_get_class_count ? il2cpp_image_get_class_count(img) : 0;
    LOGL(g_resolve_level, BOOT, "resolve: class missing: %s%s%s (%s has %zu classes)", ns, *ns ? "." : "", nm, img ? il2cpp_image_get_name(img) : "?", nc);
    char w[160]; snprintf(w, sizeof w, "class %s%s%s", ns, *ns ? "." : "", nm); resolve_note(w);
}
static void resolve_method_miss(Il2CppClass *k, const char *cls, const char *nm, int argc, const char *const *types, int ntypes) {
    char ov[900]; method_overloads(k, nm, ov, sizeof ov);
    char sig[300] = ""; size_t o = 0;
    for (int i = 0; i < ntypes && o + 4 < sizeof sig; i++) o += (size_t)snprintf(sig + o, sizeof sig - o, "%s%s", i ? ", " : "", types[i]);
    if (ntypes) LOGL(g_resolve_level, BOOT, "resolve: method missing: %s.%s(%s); present: %s", cls, nm, sig, ov);
    else LOGL(g_resolve_level, BOOT, "resolve: method missing: %s.%s/%d; present: %s", cls, nm, argc, ov);
    char w[160]; snprintf(w, sizeof w, "method %s.%s/%d (present: %.100s)", cls, nm, argc, ov); resolve_note(w);
}
static void resolve_field_miss(Il2CppClass *k, const char *cls, const char *nm) {
    char fl[600] = ""; size_t o = 0; int n = 0, more = 0;
    if (k && il2cpp_class_get_fields && il2cpp_field_get_name) {
        void *it = NULL; FieldInfo *f;
        while ((f = il2cpp_class_get_fields(k, &it))) { if (n < 16 && o + 4 < sizeof fl) { o += (size_t)snprintf(fl + o, sizeof fl - o, "%s%s", n ? ", " : "", il2cpp_field_get_name(f)); n++; } else more++; }
    }
    if (more) snprintf(fl + (o < sizeof fl ? o : sizeof fl - 1), sizeof fl - (o < sizeof fl ? o : sizeof fl - 1), " (+%d)", more);
    LOGL(g_resolve_level, BOOT, "resolve: field missing: %s.%s; fields present: %s", cls, nm, n ? fl : "none listed");
    char w[160]; snprintf(w, sizeof w, "field %s.%s", cls, nm); resolve_note(w);
}
#define MTHSIG(var, cls, nm, argc, ...) do { const char *t_[] = { __VA_ARGS__ }; R.var = find_method_sig(R.cls, nm, argc, t_); if (!R.var) { resolve_method_miss(R.cls, #cls, nm, argc, t_, (int)(sizeof t_ / sizeof *t_)); ok = false; } } while (0)
#define CLS(var, img, ns, nm) do { R.var = il2cpp_class_from_name(img, ns, nm); if (!R.var) { resolve_class_miss(img, ns, nm); ok = false; } } while (0)
#define MTH(var, cls, nm, argc) do { R.var = il2cpp_class_get_method_from_name(R.cls, nm, argc); if (!R.var) { resolve_method_miss(R.cls, #cls, nm, argc, NULL, 0); ok = false; } } while (0)
#define FLD(var, cls, nm) do { R.var = il2cpp_class_get_field_from_name(R.cls, nm); if (!R.var) { resolve_field_miss(R.cls, #cls, nm); ok = false; } } while (0)

static const MethodInfo *method_by_ret(Il2CppClass *k, const char *name, int argc, const char *ret) {   // the non-generic overload by return type
    if (!k || !il2cpp_method_get_return_type || !il2cpp_type_get_name) return NULL;
    void *it = NULL; const MethodInfo *m;
    while ((m = il2cpp_class_get_methods(k, &it))) {
        if (strcmp(m->name, name) != 0 || (int)il2cpp_method_get_param_count(m) != argc) continue;
        char *rn = il2cpp_type_get_name(il2cpp_method_get_return_type(m)); bool ok = rn && !strcmp(rn, ret); if (rn && il2cpp_free) il2cpp_free(rn);
        if (ok) return m;
    }
    return NULL;
}
static bool resolve_all(void) {
    bool ok = true; g_resolve_level = 2;
    const Il2CppImage *core = find_image("UnityEngine.CoreModule.dll"), *imgconv = find_image("UnityEngine.ImageConversionModule.dll"),
                      *spine = find_image("spine-unity.dll"), *mscorlib = find_image("mscorlib.dll");
    if (!core || !imgconv || !spine || !mscorlib) { LOGE(BOOT, "resolve: assemblies missing: UnityEngine.CoreModule %s, UnityEngine.ImageConversionModule %s, spine-unity %s, mscorlib %s", core ? "ok" : "MISSING", imgconv ? "ok" : "MISSING", spine ? "ok" : "MISSING", mscorlib ? "ok" : "MISSING"); bd2_lock(); if (!bd2_state.resolve_miss[0]) snprintf(bd2_state.resolve_miss, sizeof bd2_state.resolve_miss, "an assembly (UnityEngine.CoreModule, ImageConversionModule, spine-unity or mscorlib)"); bd2_unlock(); return false; }
    CLS(Object, core, "UnityEngine", "Object"); CLS(TextAsset, core, "UnityEngine", "TextAsset"); CLS(Texture2D, core, "UnityEngine", "Texture2D");
    CLS(Material, core, "UnityEngine", "Material"); CLS(Shader, core, "UnityEngine", "Shader"); CLS(ImageConversion, imgconv, "UnityEngine", "ImageConversion");
    CLS(Byte, mscorlib, "System", "Byte");
    CLS(SkeletonGraphic, spine, "Spine.Unity", "SkeletonGraphic"); CLS(SkeletonRenderer, spine, "Spine.Unity", "SkeletonRenderer");
    CLS(SkeletonAnimation, spine, "Spine.Unity", "SkeletonAnimation"); CLS(SkeletonMecanim, spine, "Spine.Unity", "SkeletonMecanim");
    CLS(SkeletonDataAsset, spine, "Spine.Unity", "SkeletonDataAsset"); CLS(SpineAtlasAsset, spine, "Spine.Unity", "SpineAtlasAsset");
    CLS(AtlasAssetBase, spine, "Spine.Unity", "AtlasAssetBase");
    if (!ok) return false;
    {   // which Spine the game carries (0.8.1), by the classes each version added: physics constraints in 4.2, bone poses and sliders in 4.3
        const Il2CppImage *sc = find_image("spine-csharp.dll"); if (!sc) sc = spine;
        int v = !il2cpp_class_from_name(sc, "Spine", "Bone") ? 0
              : (il2cpp_class_from_name(sc, "Spine", "BonePose") || il2cpp_class_from_name(sc, "Spine", "SliderData")) ? 403
              : il2cpp_class_from_name(sc, "Spine", "PhysicsConstraint") ? 402 : 401;
        atomic_store(&g_game_spine, v);
        if (v) LOG(BOOT, "spine: the game runs Spine %d.%d%s", v / 100, v % 100, v == 402 ? "; skeletons made for Spine 4.1 are converted when they load" : v > 402 ? "; older skeletons cannot be converted by this version" : "");
        else LOGW(BOOT, "spine: the game's Spine version is not known (no class Spine.Bone); skeletons load as they are");
    }
    MTH(Object_get_name, Object, "get_name", 0); MTH(Object_set_name, Object, "set_name", 1);
    MTHSIG(TextAsset_ctor, TextAsset, ".ctor", 1, "System.String");
    MTH(TextAsset_GetDataPtr, TextAsset, "GetDataPtr", 0); MTH(TextAsset_GetDataSize, TextAsset, "GetDataSize", 0);
    MTHSIG(Texture2D_ctor4, Texture2D, ".ctor", 4, "System.Int32", "System.Int32", "UnityEngine.TextureFormat", "System.Boolean");
    MTHSIG(ImageConversion_LoadImage3, ImageConversion, "LoadImage", 3, "UnityEngine.Texture2D", "System.Byte[]", "System.Boolean");
    MTHSIG(Material_ctor, Material, ".ctor", 1, "UnityEngine.Shader");
    MTH(Material_set_mainTexture, Material, "set_mainTexture", 1); MTH(Shader_Find, Shader, "Find", 1);
    MTHSIG(SpineAtlasAsset_CreateRuntimeInstance, SpineAtlasAsset, "CreateRuntimeInstance", 4, "UnityEngine.TextAsset", "UnityEngine.Material[]", "System.Boolean", "System.Func`2<Spine.Unity.SpineAtlasAsset,Spine.Unity.TextureLoader>");
    MTH(SkeletonDataAsset_Clear, SkeletonDataAsset, "Clear", 0); MTH(SkeletonDataAsset_get_IsLoaded, SkeletonDataAsset, "get_IsLoaded", 0);
    MTH(SkeletonGraphic_get_IsValid, SkeletonGraphic, "get_IsValid", 0);
    // optional: protect cached mod objects from UnloadUnusedAssets and unload retired ones (bd2ml_release_unused)
    R.Object_set_hideFlags = il2cpp_class_get_method_from_name(R.Object, "set_hideFlags", 1);
    R.Object_get_hideFlags = il2cpp_class_get_method_from_name(R.Object, "get_hideFlags", 0);
    R.Object_GetInstanceID = il2cpp_class_get_method_from_name(R.Object, "GetInstanceID", 0);
    R.Object_ForceLoad = il2cpp_class_get_method_from_name(R.Object, "ForceLoadFromInstanceID", 1);
    LOGL(R.Object_GetInstanceID && R.Object_ForceLoad ? 0 : 1, BOOT, "capabilities: the game's own data under a replaced asset: load again by instance id (GetInstanceID, ForceLoadFromInstanceID)=%s, keep from the unused-asset sweep (get/set_hideFlags)=%s; this build %s",
         R.Object_GetInstanceID && R.Object_ForceLoad ? "ok" : "MISSING", R.Object_set_hideFlags && R.Object_get_hideFlags ? "ok" : "MISSING",
         BD2_PROTECT_VANILLA ? "keeps them and loads again what is destroyed all the same" : "loads them again at a restore and does not keep them");
    R.Resources = il2cpp_class_from_name(core, "UnityEngine", "Resources");
    R.Resources_UnloadUnusedAssets = R.Resources ? il2cpp_class_get_method_from_name(R.Resources, "UnloadUnusedAssets", 0) : NULL;
    R.Resources_UnloadAsset = R.Resources ? il2cpp_class_get_method_from_name(R.Resources, "UnloadAsset", 1) : NULL;
    { const Il2CppImage *abm = find_image("UnityEngine.AssetBundleModule.dll"); R.AssetBundle = abm ? il2cpp_class_from_name(abm, "UnityEngine", "AssetBundle") : NULL;
      R.AB_GetAllLoaded = R.AssetBundle ? il2cpp_class_get_method_from_name(R.AssetBundle, "GetAllLoadedAssetBundles_Native", 0) : NULL;
      R.AB_Contains = R.AssetBundle ? il2cpp_class_get_method_from_name(R.AssetBundle, "Contains", 1) : NULL;
      const char *t_la[] = { "System.String", "System.Type" };
      R.AB_LoadAsset = R.AssetBundle ? find_method_sig(R.AssetBundle, "LoadAsset", 2, t_la) : NULL;
      if (!R.AB_LoadAsset && R.AssetBundle) R.AB_LoadAsset = find_method_sig(R.AssetBundle, "LoadAsset_Internal", 2, t_la);
      LOGL(R.Resources_UnloadAsset && R.AB_GetAllLoaded && R.AB_Contains && R.AB_LoadAsset ? 0 : 1, BOOT, "capabilities: vanilla pages: UnloadAsset=%s bundles=%s Contains=%s LoadAsset=%s", R.Resources_UnloadAsset ? "ok" : "MISSING", R.AB_GetAllLoaded ? "ok" : "MISSING", R.AB_Contains ? "ok" : "MISSING", R.AB_LoadAsset ? "ok" : "MISSING"); }
    // texture memory policy (all optional: a miss keeps RGBA32 pages / the graveyard path)
    R.Texture2D_Compress = il2cpp_class_get_method_from_name(R.Texture2D, "Compress", 1);
    R.Texture2D_get_format = il2cpp_class_get_method_from_name(R.Texture2D, "get_format", 0);
    R.Texture2D_GetRawTextureData = method_by_ret(R.Texture2D, "GetRawTextureData", 0, "System.Byte[]");
    { const char *t_lr[] = { "System.IntPtr", "System.Int32" }; R.Texture2D_LoadRawTextureDataPtr = find_method_sig(R.Texture2D, "LoadRawTextureData", 2, t_lr); }
    { const char *t_ap[] = { "System.Boolean", "System.Boolean" }; R.Texture2D_Apply2 = find_method_sig(R.Texture2D, "Apply", 2, t_ap); }
    R.SystemInfo = il2cpp_class_from_name(core, "UnityEngine", "SystemInfo");
    R.SystemInfo_SupportsTextureFormat = R.SystemInfo ? il2cpp_class_get_method_from_name(R.SystemInfo, "SupportsTextureFormat", 1) : NULL;
    R.Behaviour = il2cpp_class_from_name(core, "UnityEngine", "Behaviour");
    R.Behaviour_get_isActiveAndEnabled = R.Behaviour ? il2cpp_class_get_method_from_name(R.Behaviour, "get_isActiveAndEnabled", 0) : NULL;
    R.Object_Destroy1 = il2cpp_class_get_method_from_name(R.Object, "Destroy", 1);
    LOGL(R.Texture2D_Compress && R.Texture2D_GetRawTextureData && R.Texture2D_LoadRawTextureDataPtr && R.Texture2D_Apply2 && R.Texture2D_get_format && R.SystemInfo_SupportsTextureFormat && R.Object_Destroy1 && R.Behaviour_get_isActiveAndEnabled ? 0 : 1,
         BOOT, "capabilities: textures: Compress=%s GetRawTextureData=%s LoadRawTextureData=%s Apply=%s get_format=%s SupportsTextureFormat=%s Destroy=%s isActiveAndEnabled=%s",
        R.Texture2D_Compress ? "ok" : "MISSING", R.Texture2D_GetRawTextureData ? "ok" : "MISSING", R.Texture2D_LoadRawTextureDataPtr ? "ok" : "MISSING", R.Texture2D_Apply2 ? "ok" : "MISSING",
        R.Texture2D_get_format ? "ok" : "MISSING", R.SystemInfo_SupportsTextureFormat ? "ok" : "MISSING", R.Object_Destroy1 ? "ok" : "MISSING", R.Behaviour_get_isActiveAndEnabled ? "ok" : "MISSING");
    if (!R.Object_set_hideFlags || !R.Resources_UnloadUnusedAssets)
        LOGW(BOOT, "capabilities: Object.set_hideFlags=%s Resources.UnloadUnusedAssets=%s; retired mod textures are only unloaded by the game itself",
             R.Object_set_hideFlags ? "ok" : "MISSING", R.Resources_UnloadUnusedAssets ? "ok" : "MISSING");
    MTH(SkeletonGraphic_Initialize, SkeletonGraphic, "Initialize", 1); MTH(SkeletonRenderer_Initialize, SkeletonRenderer, "Initialize", 2);
    MTH(SkeletonAnimation_Initialize, SkeletonAnimation, "Initialize", 2); MTH(SkeletonMecanim_Initialize, SkeletonMecanim, "Initialize", 2);
    FLD(SG_skeletonDataAsset, SkeletonGraphic, "skeletonDataAsset"); FLD(SR_skeletonDataAsset, SkeletonRenderer, "skeletonDataAsset"); FLD(SR_valid, SkeletonRenderer, "valid");
    FLD(SDA_skeletonJSON, SkeletonDataAsset, "skeletonJSON"); FLD(SDA_atlasAssets, SkeletonDataAsset, "atlasAssets"); FLD(SDA_defaultMix, SkeletonDataAsset, "defaultMix");
    if (!ok) return false;
    R.off_SG_sda = il2cpp_field_get_offset(R.SG_skeletonDataAsset); R.off_SR_sda = il2cpp_field_get_offset(R.SR_skeletonDataAsset); R.off_SR_valid = il2cpp_field_get_offset(R.SR_valid);
    LOG(BOOT, "resolved: SkeletonGraphic.skeletonDataAsset@0x%zx SkeletonRenderer.skeletonDataAsset@0x%zx .valid@0x%zx; Initialize SG=%p SR=%p SA=%p SM=%p", R.off_SG_sda, R.off_SR_sda, R.off_SR_valid,
        R.SkeletonGraphic_Initialize->methodPointer, R.SkeletonRenderer_Initialize->methodPointer, R.SkeletonAnimation_Initialize->methodPointer, R.SkeletonMecanim_Initialize->methodPointer);
    return true;
}

// Classes and methods the scene rules need. Optional: a miss turns the rules off and leaves the Spine swaps alone.
static bool resolve_tweaks(void) {
    bool ok = true; g_resolve_level = 1;
    const Il2CppImage *core = find_image("UnityEngine.CoreModule.dll"), *ui = find_image("UnityEngine.UI.dll"),
                      *uimod = find_image("UnityEngine.UIModule.dll"), *game = find_image("Assembly-CSharp.dll");
    if (!core || !ui || !uimod || !game) { LOGW(BOOT, "resolve (scene rules): assemblies missing: UnityEngine.CoreModule %s, UnityEngine.UI %s, UnityEngine.UIModule %s, Assembly-CSharp %s; scene rules off", core ? "ok" : "MISSING", ui ? "ok" : "MISSING", uimod ? "ok" : "MISSING", game ? "ok" : "MISSING"); return false; }
    CLS(Transform, core, "UnityEngine", "Transform"); CLS(GameObject, core, "UnityEngine", "GameObject"); CLS(Component, core, "UnityEngine", "Component");
    CLS(RawImage, ui, "UnityEngine.UI", "RawImage"); CLS(Canvas, uimod, "UnityEngine", "Canvas"); CLS(SelfCleanup, game, "", "SelfCleanup");
    if (!ok) { LOGW(BOOT, "resolve (scene rules): a class is missing (above); scene rules off"); return false; }
    MTHSIG(Transform_Find, Transform, "Find", 1, "System.String");
    MTH(Transform_get_parent, Transform, "get_parent", 0);
    MTH(Transform_get_localPosition, Transform, "get_localPosition", 0); MTH(Transform_set_localPosition, Transform, "set_localPosition", 1);
    MTH(Transform_get_localEulerAngles, Transform, "get_localEulerAngles", 0); MTH(Transform_set_localEulerAngles, Transform, "set_localEulerAngles", 1);
    MTH(Transform_get_localScale, Transform, "get_localScale", 0); MTH(Transform_set_localScale, Transform, "set_localScale", 1);
    MTH(Transform_SetSiblingIndex, Transform, "SetSiblingIndex", 1);
    MTH(Transform_get_childCount, Transform, "get_childCount", 0); MTH(Transform_GetChild, Transform, "GetChild", 1);
    MTH(GameObject_SetActive, GameObject, "SetActive", 1); MTH(GameObject_get_transform, GameObject, "get_transform", 0);
    MTHSIG(GameObject_GetComponentStr, GameObject, "GetComponent", 1, "System.String"); MTH(GameObject_get_activeSelf, GameObject, "get_activeSelf", 0);
    MTH(Component_get_gameObject, Component, "get_gameObject", 0); MTH(Component_get_transform, Component, "get_transform", 0);
    MTH(RawImage_get_texture, RawImage, "get_texture", 0); MTH(RawImage_set_texture, RawImage, "set_texture", 1);
    MTH(Canvas_SendWillRenderCanvases, Canvas, "SendWillRenderCanvases", 0);
    MTHSIG(SelfCleanup_SetParent, SelfCleanup, "SetParent", 1, "UnityEngine.GameObject");
    FieldInfo *cached = il2cpp_class_get_field_from_name(R.Object, "m_CachedPtr");
    FieldInfo *sctype = il2cpp_class_get_field_from_name(R.SelfCleanup, "_type");
    FieldInfo *anim = il2cpp_class_get_field_from_name(R.SkeletonGraphic, "startingAnimation");
    if (!cached || !sctype || !anim) { LOGW(BOOT, "resolve (scene rules): fields missing: Object.m_CachedPtr %s, SelfCleanup._type %s, SkeletonGraphic.startingAnimation %s; scene rules off", cached ? "ok" : "MISSING", sctype ? "ok" : "MISSING", anim ? "ok" : "MISSING"); return false; }
    if (!ok) { LOGW(BOOT, "resolve (scene rules): a method is missing (above); scene rules off"); return false; }
    R.off_Object_cachedPtr = il2cpp_field_get_offset(cached); R.off_SC_type = il2cpp_field_get_offset(sctype); R.off_SG_startingAnimation = il2cpp_field_get_offset(anim);
    LOG(BOOT, "resolved (scene rules): SelfCleanup._type@0x%zx SkeletonGraphic.startingAnimation@0x%zx Object.m_CachedPtr@0x%zx", R.off_SC_type, R.off_SG_startingAnimation, R.off_Object_cachedPtr);
    return true;
}

// "boot: settings:": every core setting in force (manager.db keys, absent = automatic), the memory limit and the
// cache budget (always automatic), and the markers.
static void mem_sensors_resolve(void);   // with the memory sensors, below
static void log_boot_settings(void) {
    mem_sensors_resolve();   // the memory limit's sensors now, not at the next memory tick (it would read "none" on a phone)
    tex_settings_refresh(false);
    char trim[120];
    if (!g_mem_entitled) snprintf(trim, sizeof trim, "off (no raised memory limit)");
    else if (TM.trim_override) { if (TM.trim_mb) snprintf(trim, sizeof trim, "%d", TM.trim_mb); else snprintf(trim, sizeof trim, "off"); }
    else { char tb[96]; int base = mem_trim_base_mb(tb, sizeof tb); snprintf(trim, sizeof trim, "auto(%d; 82 %% of ~%d MiB, %s)", TM.trim_mb, base, tb); }
    char limit[96];
    { double lim, lceil, lios, hr; bool low; bd2_mem_limit(&lim, &lceil, &lios, &hr, &low); (void)lceil; (void)hr; (void)low;
      if (lim < 0) snprintf(limit, sizeof limit, "none (no per-app limit)");
      else snprintf(limit, sizeof limit, "%.0f MiB (iOS allows %.0f, half of the device's memory %d)", lim, lios, mem_ram_half_mb()); }
    char markers[120] = ""; size_t ml = 0;
    static const char *const names[] = { "no_age_fix", "no_iap_fix", "no_kc_fix" };
    for (int i = 0; i < 4; i++) { char mp[1300]; snprintf(mp, sizeof mp, "%s/%s", bd2ml_base_dir(), names[i]); if (access(mp, F_OK) == 0) ml += (size_t)snprintf(markers + ml, sizeof markers - ml, "%s%s", ml ? " " : "", names[i]); }
    const char *lang = bd2_game_language();
    LOG(BOOT, "settings: vanilla_pages=%s bake_pages=%s bake_parallel=%d astc_block=%dx%d convert_skel=%s trim_mb=%s; memory limit %s, cache budget %d MiB (both automatic); markers: %s; game language %s",
        TM.vunload ? "unload" : "keep", TM.bake ? "on" : "off", TM.bake_parallel, TM.astc_block, TM.astc_block, TM.skelconv ? "on" : "off", trim,
        limit, TM.budget_mb, markers[0] ? markers : "none", lang && *lang ? lang : "not known yet");
}
// "boot: ready in N s:": what this session runs with. E when a Spine entry point is not redirected (mods cannot apply).
static void log_ready(bool ok) {
    bd2_lock(); bd2_state_t st = bd2_state; bd2_unlock();
    int att = 0, red = 0; char failed[400] = ""; size_t fl = 0;
    for (int i = 0; i <= BD2_HOOK_LAST_PUBLIC; i++) {
        if (st.hook_rc[i] == BD2_RC_NOT_TRIED) continue;
        att++;
        if (st.hook_rc[i] == BD2_RC_DATA) red++;
        else if (fl + 8 < sizeof failed) fl += (size_t)snprintf(failed + fl, sizeof failed - fl, "%s%s", fl ? ", " : "", bd2_hook_name(i));
    }
    bd2_reg_summary_t rs; bd2_reg_summary(&rs);
    char ext[48] = "";
#ifdef BD2_EXT
    { int ea = 0, er = 0; for (int i = BD2_HOOK_LAST_PUBLIC + 1; i < BD2_HOOK_COUNT; i++) { if (st.hook_rc[i] == BD2_RC_NOT_TRIED) continue; ea++; if (st.hook_rc[i] == BD2_RC_DATA) er++; }
      snprintf(ext, sizeof ext, "; ext %d/%d", er, ea); }
#endif
    LOGL(ok ? 0 : 2, BOOT, "ready in %.1f s: hooks %d/%d%s%s, scene rules %s, mods %d in use (%d folder(s), %d off), budget %d MiB, skeletons %s%s",
         bd2_uptime_s(), red, att, failed[0] ? "; not redirected: " : "", failed, R.tweaks_ok ? "on" : "off", rs.active, rs.listed, rs.off,
         TM.budget_mb, TM.skelconv ? "converted to binary" : "as JSON", ext);
}
static void bootstrap_runtime(void) {   // main thread, once the IL2CPP runtime is up (from the readiness poll)
    if (!resolve_all()) {
        bd2_lock(); bd2_state.resolve_failed = true; char miss[160]; snprintf(miss, sizeof miss, "%s", bd2_state.resolve_miss[0] ? bd2_state.resolve_miss : "an assembly (see above)"); bd2_unlock();
        LOGE(BOOT, "resolve FAILED at %s; mods are off this session", miss);
        bd2_ui_ready_reached("IL2CPP resolve failed"); return;
    }
    if (!engine_layout_ok()) {   // another engine than this build was written for: nothing is redirected (see "the engine's records")
        unity_version_probe();
        bd2_lock(); bd2_state.resolve_failed = bd2_state.layout_failed = true; snprintf(bd2_state.resolve_miss, sizeof bd2_state.resolve_miss, "Unity %.40s: %.100s", g_unity_version, g_layout_why); bd2_unlock();
        LOGE(BOOT, "engine records: NOT the ones this build reads (%s; Unity %s). Nothing is redirected and mods are off this session: this build needs an update for the game's new engine", g_layout_why, g_unity_version);
        bd2_ui_ready_reached("engine records not known"); return;
    }
    atomic_store(&g_resolved, true);
    bd2_lock(); bd2_state.runtime_ready = true; bd2_unlock();
    bd2ml_rescan();   // the registry summary ("mods: scan: …")
    bool ok = install_data_mode();
    bd2_lock(); bd2_state.hooks_installed = ok; bd2_state.scene_hooks = R.tweaks_ok; bd2_unlock();
    log_boot_settings();
    log_ready(ok);
    bd2_ui_ready_reached(ok ? "hooks installed (data mode)" : "some hooks failed (data mode)");
}
// Data mode: nothing is hooked, so readiness is polled on the main queue (every 20 ms) until the game assembly is
// registered -- il2cpp_init runs synchronously on the main thread before the run loop gets to us, so the runtime is
// complete when the probe first succeeds.
static bool runtime_up(void) {
    if (il2cpp_get_corlib && !il2cpp_get_corlib()) return false;
    return find_image("Assembly-CSharp.dll") != NULL;
}
static void start_runtime_poll(void) {
    static dispatch_source_t timer;
    timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, dispatch_get_main_queue());
    if (!timer) { LOGE(BOOT, "cannot create the readiness timer; mods are off this session"); bd2_ui_ready_reached("data mode: no timer"); return; }
    dispatch_source_set_timer(timer, dispatch_time(DISPATCH_TIME_NOW, 20 * NSEC_PER_MSEC), 20 * NSEC_PER_MSEC, 5 * NSEC_PER_MSEC);
    dispatch_source_set_event_handler(timer, ^{
        static int ticks; ticks++;
        if (!runtime_up()) { if (ticks % 500 == 0) LOGL(ticks == 3000 ? 1 : 0, BOOT, "waiting for the IL2CPP runtime (%d s)", ticks / 50); return; }
        dispatch_source_cancel(timer);
        LOG(BOOT, "IL2CPP runtime up after %d poll(s), %.1f s after start", ticks, bd2_uptime_s());
        bootstrap_runtime();
    });
    dispatch_resume(timer);
}

// ---------------------------------------------------------------- image watch ----
#define LOADSYM(name) do { name = dlsym(RTLD_DEFAULT, #name); if (!name) { if (missing++ < 6 && ml + 4 < sizeof missing_names) ml += (size_t)snprintf(missing_names + ml, sizeof missing_names - ml, "%s%s", ml ? ", " : "", #name); } } while (0)
static atomic_int g_armed;
// UnityFramework is loaded lazily by the app (UnityFrameworkLoad -> [NSBundle load]), so wait for it.
static void on_image_added(const struct mach_header *mh, intptr_t slide) {
    (void)slide;
    if (atomic_load(&g_armed)) return;
    Dl_info di; if (!dladdr(mh, &di) || !di.dli_fname || !strstr(di.dli_fname, "UnityFramework.framework/UnityFramework")) return;
    if (atomic_exchange(&g_armed, 1)) return;
    LOG(BOOT, "UnityFramework loaded at %p (%.1f s after start)", mh, bd2_uptime_s());
    bd2_lock(); bd2_state.unity_seen = true; bd2_unlock();
    int missing = 0; char missing_names[300] = ""; size_t ml = 0;
    LOADSYM(il2cpp_domain_get); LOADSYM(il2cpp_domain_get_assemblies); LOADSYM(il2cpp_assembly_get_image); LOADSYM(il2cpp_image_get_name);
    LOADSYM(il2cpp_class_from_name); LOADSYM(il2cpp_class_get_method_from_name); LOADSYM(il2cpp_class_get_field_from_name); LOADSYM(il2cpp_field_get_offset);
    LOADSYM(il2cpp_field_set_value); LOADSYM(il2cpp_field_get_value); LOADSYM(il2cpp_runtime_invoke); LOADSYM(il2cpp_object_new); LOADSYM(il2cpp_object_unbox);
    LOADSYM(il2cpp_string_new); LOADSYM(il2cpp_string_new_len); LOADSYM(il2cpp_string_chars); LOADSYM(il2cpp_string_length); LOADSYM(il2cpp_array_new);
    LOADSYM(il2cpp_gchandle_new); LOADSYM(il2cpp_format_exception); LOADSYM(il2cpp_class_get_name);
    LOADSYM(il2cpp_class_get_methods); LOADSYM(il2cpp_method_get_param_count); LOADSYM(il2cpp_method_get_param); LOADSYM(il2cpp_type_get_name);
    il2cpp_free = dlsym(RTLD_DEFAULT, "il2cpp_free");   // optional
    il2cpp_gc_wbarrier_set_field = dlsym(RTLD_DEFAULT, "il2cpp_gc_wbarrier_set_field");   // optional
    il2cpp_gchandle_free = dlsym(RTLD_DEFAULT, "il2cpp_gchandle_free");                   // optional: without it handles leak
    il2cpp_gchandle_new_weakref = dlsym(RTLD_DEFAULT, "il2cpp_gchandle_new_weakref");     // optional: else strong
    il2cpp_gchandle_get_target = dlsym(RTLD_DEFAULT, "il2cpp_gchandle_get_target");       // optional
    il2cpp_class_get_parent = dlsym(RTLD_DEFAULT, "il2cpp_class_get_parent");             // optional: subclass checks of the Spine components
    il2cpp_method_get_object = dlsym(RTLD_DEFAULT, "il2cpp_method_get_object");           // optional group: character icons
    il2cpp_method_get_from_reflection = dlsym(RTLD_DEFAULT, "il2cpp_method_get_from_reflection");
    il2cpp_class_get_type = dlsym(RTLD_DEFAULT, "il2cpp_class_get_type");
    il2cpp_type_get_object = dlsym(RTLD_DEFAULT, "il2cpp_type_get_object");
    il2cpp_field_get_name = dlsym(RTLD_DEFAULT, "il2cpp_field_get_name");           // optional: character data
    il2cpp_image_get_class_count = dlsym(RTLD_DEFAULT, "il2cpp_image_get_class_count");
    il2cpp_image_get_class = dlsym(RTLD_DEFAULT, "il2cpp_image_get_class");
    il2cpp_method_get_return_type = dlsym(RTLD_DEFAULT, "il2cpp_method_get_return_type");
    il2cpp_method_get_flags = dlsym(RTLD_DEFAULT, "il2cpp_method_get_flags");
    il2cpp_method_get_name = dlsym(RTLD_DEFAULT, "il2cpp_method_get_name"); il2cpp_method_get_class = dlsym(RTLD_DEFAULT, "il2cpp_method_get_class");   // optional: the record check
    il2cpp_class_num_fields = dlsym(RTLD_DEFAULT, "il2cpp_class_num_fields");
    il2cpp_object_get_class = dlsym(RTLD_DEFAULT, "il2cpp_object_get_class");
    il2cpp_class_get_fields = dlsym(RTLD_DEFAULT, "il2cpp_class_get_fields");
    il2cpp_field_get_type = dlsym(RTLD_DEFAULT, "il2cpp_field_get_type");
    il2cpp_class_from_type = dlsym(RTLD_DEFAULT, "il2cpp_class_from_type");
    il2cpp_field_get_flags = dlsym(RTLD_DEFAULT, "il2cpp_field_get_flags");
    il2cpp_get_corlib = dlsym(RTLD_DEFAULT, "il2cpp_get_corlib");
    il2cpp_field_static_get_value = dlsym(RTLD_DEFAULT, "il2cpp_field_static_get_value");
    il2cpp_class_get_nested_types = dlsym(RTLD_DEFAULT, "il2cpp_class_get_nested_types");
    if (missing) { LOGE(BOOT, "IL2CPP API missing: %s%s (%d symbol(s)); mods are off this session", missing_names, missing > 6 ? ", …" : "", missing); bd2_ui_ready_reached("IL2CPP API missing"); return; }
    start_runtime_poll();
}

// ---------------------------------------------------------------------------------------------------------- memory ----
// phys_footprint is what the kernel's memory limit (jetsam) is judged on; it includes the Metal textures the loader
// creates from mod PNGs (RGBA32, no mipmaps: a 2048x2048 page is 16 MiB, a 4096x4096 one 64 MiB).
static double mem_footprint_mb(void) {
    task_vm_info_data_t vi; mach_msg_type_number_t cnt = TASK_VM_INFO_COUNT;
    if (task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&vi, &cnt) != KERN_SUCCESS) return -1.0;
    return (double)vi.phys_footprint / (1024.0 * 1024.0);
}
static atomic_int g_mem_warnings, g_mem_synthetic; static double g_mem_last_logged, g_mem_peak; static uint64_t g_mem_next_csv, g_mem_next_summary, g_mem_last_warning_ms;
static atomic_int g_mem_devlevel, g_mem_devpending, g_mem_devevents; static dispatch_source_t g_mem_devsrc;   // 0.6.11: the system's memory-pressure level (0 normal, 1 warn, 2 critical), consumed on the main thread
static pthread_mutex_t g_mem_mu = PTHREAD_MUTEX_INITIALIZER;
// ---- memory sensors (0.6.6): where the footprint goes. Darwin: the kernel's remaining headroom before the limit
// (os_proc_available_memory = limit - footprint; -1 where unsupported), compressed pages, malloc in use over every
// zone (ours, ImageIO, parts of Unity), Metal's allocation for this process (every texture and buffer: the game's
// pages, render targets, ours). Unity, main thread only: its native allocators (allocated / reserved), its
// graphics-driver estimate, the managed heap (used / size). Sampled into memory.csv; the census below lists the
// loaded objects by type into memory_census.txt (automatically in the lobby, at 2300 MiB, at the first warning, and
// on request through bd2ml_memory_census).
typedef struct { double avail, compressed, malloc_mb, metal, u_alloc, u_reserved, u_gfx, mono_used, mono_heap, c_tex, c_mesh, c_audio, c_gfx, c_gc, c_total; double dev_free, dev_inactive, dev_compressor, dev_wired; bool unity; } mem_sensors_t;   // dev_*: the whole device (host_statistics64), 0.6.11
static struct {
    bool tried, ready; Il2CppClass *Profiler; const MethodInfo *alloc, *reserved, *gfx, *monoUsed, *monoHeap, *runtimeSize, *FindAll, *GC_Total;
    size_t (*avail_fn)(void); void *device; SEL selSize; int entitled;   // entitled: -1 unknown, 0 no, 1 yes
    mem_sensors_t last; atomic_bool census_pending; atomic_uint census_done; uint64_t census_last_ms, lobby_census_at; bool census_lobby_done, census_2300_done, census_warn_done; int census_n;
} MS;
static bool cs_has_entitlement(const char *key, bool *ok);   // age-gate section below
static Il2CppClass *class_in_modules(const char *ns, const char *name) {
    static const char *mods[] = { "UnityEngine.CoreModule.dll", "UnityEngine.AudioModule.dll", "UnityEngine.TextRenderingModule.dll", "UnityEngine.AnimationModule.dll",
                                  "UnityEngine.UIModule.dll", "UnityEngine.ParticleSystemModule.dll", "UnityEngine.VideoModule.dll", "UnityEngine.dll" };
    for (size_t i = 0; i < sizeof mods / sizeof *mods; i++) { const Il2CppImage *img = find_image(mods[i]); Il2CppClass *k = img ? il2cpp_class_from_name(img, ns, name) : NULL; if (k) return k; }
    return NULL;
}
// Unity's own memory counters (Unity.Profiling.ProfilerRecorder on the Memory category: what the Profiler window's
// Memory module shows), available in release players for most entries. Each is a native recorder kept for the
// session; the boxed ProfilerRecorder struct stays pinned and its get_LastValue is called with the unboxed `this`.
static const char *PRC_NAMES[] = { "Total Used Memory", "Total Reserved Memory", "System Used Memory", "GC Used Memory", "GC Reserved Memory", "Gfx Used Memory", "Gfx Reserved Memory",
                                   "Texture Memory", "Texture Count", "Mesh Memory", "Mesh Count", "Material Memory", "Material Count", "AnimationClip Memory", "AnimationClip Count",
                                   "Audio Used Memory", "Audio Reserved Memory", "Video Used Memory", "Profiler Used Memory", "Asset Count", "GameObject Count", "Scene Object Count", "Object Count" };
#define PRC_N ((int)(sizeof PRC_NAMES / sizeof *PRC_NAMES))
static struct { bool tried, ok; const MethodInfo *LastValue, *Valid; uint32_t h[PRC_N]; bool valid[PRC_N]; int nvalid; } PRC;
static void prc_resolve(void) {   // main thread, once
    if (PRC.tried) return;
    PRC.tried = true;
    const Il2CppImage *core = find_image("UnityEngine.CoreModule.dll"); if (!core) return;
    Il2CppClass *PR = il2cpp_class_from_name(core, "Unity.Profiling", "ProfilerRecorder"), *cat = il2cpp_class_from_name(core, "Unity.Profiling", "ProfilerCategory");
    const MethodInfo *getMem = cat ? il2cpp_class_get_method_from_name(cat, "get_Memory", 0) : NULL;
    const char *t[] = { "Unity.Profiling.ProfilerCategory", "System.String", "System.Int32", "Unity.Profiling.ProfilerRecorderOptions" };
    const MethodInfo *StartNew = PR ? find_method_sig(PR, "StartNew", 4, t) : NULL;
    PRC.LastValue = PR ? il2cpp_class_get_method_from_name(PR, "get_LastValue", 0) : NULL;
    PRC.Valid = PR ? il2cpp_class_get_method_from_name(PR, "get_Valid", 0) : NULL;
    Il2CppObject *memBoxed = getMem ? invoke(getMem, NULL, NULL, "ProfilerCategory.get_Memory") : NULL;
    if (!StartNew || !PRC.LastValue || !memBoxed) { LOGW(MEM, "counters: ProfilerRecorder not usable (StartNew=%s LastValue=%s Memory=%s)", StartNew ? "ok" : "missing", PRC.LastValue ? "ok" : "missing", memBoxed ? "ok" : "missing"); return; }
    for (int i = 0; i < PRC_N; i++) {
        int32_t capacity = 1, options = 24; void *a[4] = { il2cpp_object_unbox(memBoxed), il2cpp_string_new(PRC_NAMES[i]), &capacity, &options };
        Il2CppObject *rec = invoke(StartNew, NULL, a, "ProfilerRecorder.StartNew"); if (!rec) continue;
        PRC.h[i] = il2cpp_gchandle_new(rec, true);
        bool valid = true;
        if (PRC.Valid) { typedef bool (*vfn)(void *, const MethodInfo *); valid = ((vfn)PRC.Valid->methodPointer)(il2cpp_object_unbox(rec), PRC.Valid); }
        PRC.valid[i] = valid; if (valid) PRC.nvalid++;
    }
    PRC.ok = PRC.nvalid > 0;
    char miss[400] = ""; for (int i = 0; i < PRC_N; i++) if (!PRC.valid[i]) { size_t l = strlen(miss); if (l < sizeof miss - 40) snprintf(miss + l, sizeof miss - l, "%s%s", l ? ", " : "", PRC_NAMES[i]); }
    LOG(MEM, "counters: %d of %d Unity memory counters available%s%s", PRC.nvalid, PRC_N, miss[0] ? "; not in this player: " : "", miss);
}
static double prc_mb(const char *name) {   // -1 when unavailable; counts come back as plain numbers (caller knows which)
    if (!PRC.ok) return -1;
    for (int i = 0; i < PRC_N; i++) if (!strcmp(PRC_NAMES[i], name)) {
        if (!PRC.valid[i] || !PRC.h[i]) return -1;
        Il2CppObject *rec = il2cpp_gchandle_get_target(PRC.h[i]); if (!rec) return -1;
        typedef int64_t (*lfn)(void *, const MethodInfo *); int64_t v = ((lfn)PRC.LastValue->methodPointer)(il2cpp_object_unbox(rec), PRC.LastValue);
        return strstr(name, "Count") ? (double)v : (double)v / 1048576.0;
    }
    return -1;
}
static void mem_sensors_resolve(void) {   // main thread, once the engine is up
    if (MS.tried) return;
    MS.tried = true;
    MS.avail_fn = (size_t (*)(void))dlsym(RTLD_DEFAULT, "os_proc_available_memory");
    void *(*mtl)(void) = (void *(*)(void))dlsym(RTLD_DEFAULT, "MTLCreateSystemDefaultDevice");
    if (mtl) { MS.device = mtl(); MS.selSize = sel_registerName("currentAllocatedSize"); }
    bool ok = false; bool e = cs_has_entitlement("com.apple.developer.kernel.increased-memory-limit", &ok); MS.entitled = ok ? (e ? 1 : 0) : -1;
    const Il2CppImage *core = find_image("UnityEngine.CoreModule.dll"), *mscorlib = find_image("mscorlib.dll");
    MS.Profiler = core ? il2cpp_class_from_name(core, "UnityEngine.Profiling", "Profiler") : NULL;
    if (MS.Profiler) {
        MS.alloc = il2cpp_class_get_method_from_name(MS.Profiler, "GetTotalAllocatedMemoryLong", 0);
        MS.reserved = il2cpp_class_get_method_from_name(MS.Profiler, "GetTotalReservedMemoryLong", 0);
        MS.gfx = il2cpp_class_get_method_from_name(MS.Profiler, "GetAllocatedMemoryForGraphicsDriver", 0);
        MS.monoUsed = il2cpp_class_get_method_from_name(MS.Profiler, "GetMonoUsedSizeLong", 0);
        MS.monoHeap = il2cpp_class_get_method_from_name(MS.Profiler, "GetMonoHeapSizeLong", 0);
        MS.runtimeSize = il2cpp_class_get_method_from_name(MS.Profiler, "GetRuntimeMemorySizeLong", 1);
    }
    { const char *t[] = { "System.Type" }; MS.FindAll = R.Resources ? find_method_sig(R.Resources, "FindObjectsOfTypeAll", 1, t) : NULL; }
    Il2CppClass *gc = mscorlib ? il2cpp_class_from_name(mscorlib, "System", "GC") : NULL;
    MS.GC_Total = gc ? il2cpp_class_get_method_from_name(gc, "GetTotalMemory", 1) : NULL;
    MS.ready = true;
    prc_resolve();
    LOG(MEM, "sensors: headroom=%s metal=%s unity alloc=%s reserved=%s gfx=%s mono=%s/%s objectsize=%s findall=%s; increased-memory-limit entitlement in this signature: %s",
        MS.avail_fn ? "ok" : "n/a", MS.device ? "ok" : "n/a", MS.alloc ? "ok" : "n/a", MS.reserved ? "ok" : "n/a", MS.gfx ? "ok" : "n/a", MS.monoUsed ? "ok" : "n/a",
        MS.monoHeap ? "ok" : "n/a", MS.runtimeSize ? "ok" : "n/a", MS.FindAll ? "ok" : "n/a", MS.entitled == 1 ? "YES" : MS.entitled == 0 ? "no" : "unknown");
}
static int64_t unbox_i64(Il2CppObject *o) { return o ? *(int64_t *)il2cpp_object_unbox(o) : 0; }
static double call_mb(const MethodInfo *m, const char *what) { Il2CppObject *o = m ? invoke(m, NULL, NULL, what) : NULL; return o ? (double)unbox_i64(o) / 1048576.0 : -1.0; }
static void mem_sensors_sample(mem_sensors_t *s) {   // any thread; the Unity figures are read on the main thread and reused elsewhere
    memset(s, 0, sizeof *s);
    s->avail = s->metal = s->u_alloc = s->u_reserved = s->u_gfx = s->mono_used = s->mono_heap = s->c_tex = s->c_mesh = s->c_audio = s->c_gfx = s->c_gc = s->c_total = -1;
    task_vm_info_data_t vi; mach_msg_type_number_t cnt = TASK_VM_INFO_COUNT;
    if (task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&vi, &cnt) == KERN_SUCCESS) s->compressed = (double)vi.compressed / 1048576.0;
    { vm_statistics64_data_t vs; mach_msg_type_number_t vc = HOST_VM_INFO64_COUNT; vm_size_t ps = 0; if (host_page_size(mach_host_self(), &ps) != KERN_SUCCESS || !ps) ps = 16384;
      if (host_statistics64(mach_host_self(), HOST_VM_INFO64, (host_info64_t)&vs, &vc) == KERN_SUCCESS) {
          double k = (double)ps / 1048576.0;
          s->dev_free = (double)vs.free_count * k; s->dev_inactive = (double)vs.inactive_count * k; s->dev_compressor = (double)vs.compressor_page_count * k; s->dev_wired = (double)vs.wire_count * k;
      } }
    malloc_statistics_t ms; memset(&ms, 0, sizeof ms); malloc_zone_statistics(NULL, &ms); s->malloc_mb = (double)ms.size_in_use / 1048576.0;
    if (MS.avail_fn) { size_t v = MS.avail_fn(); s->avail = v ? (double)v / 1048576.0 : -1.0; }   // 0 = no limit known (macOS)
    if (MS.device) s->metal = (double)((unsigned long (*)(void *, SEL))objc_msgSend)(MS.device, MS.selSize) / 1048576.0;
    if (MS.ready && pthread_main_np()) {
        s->u_alloc = call_mb(MS.alloc, "Profiler.GetTotalAllocatedMemoryLong"); s->u_reserved = call_mb(MS.reserved, "Profiler.GetTotalReservedMemoryLong");
        s->u_gfx = call_mb(MS.gfx, "Profiler.GetAllocatedMemoryForGraphicsDriver"); s->mono_used = call_mb(MS.monoUsed, "Profiler.GetMonoUsedSizeLong");
        s->mono_heap = call_mb(MS.monoHeap, "Profiler.GetMonoHeapSizeLong"); s->unity = true;
        s->c_tex = prc_mb("Texture Memory"); s->c_mesh = prc_mb("Mesh Memory"); s->c_audio = prc_mb("Audio Used Memory"); s->c_gfx = prc_mb("Gfx Used Memory"); s->c_gc = prc_mb("GC Used Memory"); s->c_total = prc_mb("Total Used Memory");
        MS.last = *s;
    } else {
        s->u_alloc = MS.last.u_alloc; s->u_reserved = MS.last.u_reserved; s->u_gfx = MS.last.u_gfx; s->mono_used = MS.last.mono_used; s->mono_heap = MS.last.mono_heap;
        s->c_tex = MS.last.c_tex; s->c_mesh = MS.last.c_mesh; s->c_audio = MS.last.c_audio; s->c_gfx = MS.last.c_gfx; s->c_gc = MS.last.c_gc; s->c_total = MS.last.c_total;
    }
}
typedef struct { char name[64]; double mb; int w, h; int32_t fmt; } census_big_t;
typedef struct { char key[20]; double mb; int n; } census_bucket_t;
static void mem_census_run(const char *why) {   // main thread; appends to <base>/memory_census.txt, one summary line in the log
    if (!MS.ready || !MS.FindAll || !MS.runtimeSize || !il2cpp_class_get_type || !il2cpp_type_get_object) { LOGW(MEM, "census: not available in this build (FindObjectsOfTypeAll / GetRuntimeMemorySizeLong missing)"); return; }
    uint64_t t0 = rc_now_ms(); MS.census_last_ms = t0;
    char path[1300]; snprintf(path, sizeof path, "%s/memory_census.txt", bd2ml_base_dir());
    FILE *f = fopen(path, "a"); if (!f) return;
    mem_sensors_t s; mem_sensors_sample(&s);
    time_t now = time(NULL); struct tm tm; localtime_r(&now, &tm); char ts[32]; strftime(ts, sizeof ts, "%Y-%m-%d %H:%M:%S", &tm);
    double fp = mem_footprint_mb(); size_t ours = 0; int sets = 0; bd2_reg_resident(&ours, &sets);
    fprintf(f, "\n=== %s  census #%d (%s): footprint %.0f MiB, headroom %.0f, unity allocated %.0f / reserved %.0f, graphics %.0f, managed %.0f / %.0f, metal %.0f, malloc %.0f, compressed %.0f; our resident sets %zu MiB in %d\n",
            ts, ++MS.census_n, why, fp, s.avail, s.u_alloc, s.u_reserved, s.u_gfx, s.mono_used, s.mono_heap, s.metal, s.malloc_mb, s.compressed, ours >> 20, sets);
    if (MS.GC_Total) { bool force = false; void *a[1] = { &force }; Il2CppObject *g = invoke(MS.GC_Total, NULL, a, "GC.GetTotalMemory"); if (g) fprintf(f, "GC.GetTotalMemory: %.0f MiB\n", (double)unbox_i64(g) / 1048576.0); }
    if (PRC.ok) { fprintf(f, "Unity memory counters:"); for (int i = 0; i < PRC_N; i++) { double v = prc_mb(PRC_NAMES[i]); if (v >= 0) fprintf(f, "  %s=%.0f%s", PRC_NAMES[i], v, strstr(PRC_NAMES[i], "Count") ? "" : " MiB"); } fprintf(f, "\n"); }
    static const struct { const char *ns, *name, *label; } kinds[] = {
        {"UnityEngine","Texture2D","textures"}, {"UnityEngine","RenderTexture","render targets"}, {"UnityEngine","Cubemap","cubemaps"}, {"UnityEngine","Texture2DArray","texture arrays"},
        {"UnityEngine","Mesh","meshes"}, {"UnityEngine","AudioClip","audio clips"}, {"UnityEngine","Material","materials"}, {"UnityEngine","Shader","shaders"},
        {"UnityEngine","ComputeShader","compute shaders"}, {"UnityEngine","AnimationClip","animation clips"}, {"UnityEngine","Sprite","sprites"}, {"UnityEngine","Font","fonts"},
        {"UnityEngine","TextAsset","text assets"}, {"UnityEngine","ScriptableObject","scriptable objects"}, {"UnityEngine","GameObject","game objects"}, {"UnityEngine","Component","components"},
        {"UnityEngine.Video","VideoClip","video clips"} };
    char summary[400] = ""; double total = 0;
    for (size_t k = 0; k < sizeof kinds / sizeof *kinds; k++) {
        Il2CppClass *klass = class_in_modules(kinds[k].ns, kinds[k].name); if (!klass) continue;
        Il2CppObject *typeObj = il2cpp_type_get_object(il2cpp_class_get_type(klass)); if (!typeObj) continue;
        void *a[1] = { typeObj }; Il2CppArray *arr = (Il2CppArray *)invoke(MS.FindAll, NULL, a, "Resources.FindObjectsOfTypeAll"); if (!arr) continue;
        uint32_t n = arr->max_length; double sum = 0, reported = 0; int counted = 0;
        bool tex = !strcmp(kinds[k].name, "Texture2D");
        census_big_t big[30]; int nbig = 0; census_bucket_t bk[64]; int nbk = 0;
        for (uint32_t i = 0; i < n; i++) {
            Il2CppObject *o = ((Il2CppObject **)ARRAY_DATA(arr))[i]; if (!o) continue;
            void *b[1] = { o }; Il2CppObject *szo = invoke(MS.runtimeSize, NULL, b, "Profiler.GetRuntimeMemorySizeLong");
            double mb = szo ? (double)unbox_i64(szo) / 1048576.0 : 0; counted++;
            int tw = 0, th = 0; int32_t tf = -1;
            if (tex) {   // GetRuntimeMemorySizeLong only counts CPU-resident texture data (0 for the GPU-only ones), so size textures from width x height x format
                reported += mb; tw = call_i32(o, "get_width"); th = call_i32(o, "get_height"); Il2CppObject *fo = call_obj(o, "get_format"); tf = fo ? unbox_i32(fo) : -1;
                int mips = call_i32(o, "get_mipmapCount"); double est = (double)tw * (double)th * tex_format_bpp(tf) / 8.0 / 1048576.0; if (mips > 1) est *= 4.0 / 3.0;
                mb = est;
            }
            sum += mb;
            if (!tex) continue;
            char nm[64] = "?"; Il2CppObject *nso = invoke(R.Object_get_name, o, NULL, "Object.get_name"); if (nso) il2str_to_utf8((Il2CppString *)nso, nm, sizeof nm);
            char key[20]; int kl = 0;   // bucket: the name's leading letters ("char", "illust", "icon", "ui", ...)
            for (const char *p = nm; *p && kl < 19 && ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z')); p++) key[kl++] = (char)tolower((unsigned char)*p);
            key[kl] = 0; if (!kl) snprintf(key, sizeof key, "(other)");
            int bi = -1; for (int j = 0; j < nbk; j++) if (!strcmp(bk[j].key, key)) { bi = j; break; }
            if (bi < 0 && nbk < 64) { bi = nbk++; snprintf(bk[bi].key, sizeof bk[bi].key, "%s", key); bk[bi].mb = 0; bk[bi].n = 0; }
            if (bi >= 0) { bk[bi].mb += mb; bk[bi].n++; }
            if (nbig < 30 || mb > big[nbig - 1].mb) {   // the 30 largest
                census_big_t e; snprintf(e.name, sizeof e.name, "%s", nm); e.mb = mb; e.w = tw; e.h = th; e.fmt = tf;
                int pos = nbig < 30 ? nbig++ : nbig - 1; while (pos > 0 && big[pos - 1].mb < e.mb) { big[pos] = big[pos - 1]; pos--; } big[pos] = e;
            }
        }
        total += sum;
        if (tex) fprintf(f, "%-20s %8.1f MiB in %6d object(s)  (width x height x format; Unity itself reports %.1f MiB, CPU-resident data only)\n", kinds[k].label, sum, counted, reported);
        else fprintf(f, "%-20s %8.1f MiB in %6d object(s)\n", kinds[k].label, sum, counted);
        if (tex) {
            for (int i = 1; i < nbk; i++) { census_bucket_t e = bk[i]; int j = i - 1; while (j >= 0 && bk[j].mb < e.mb) { bk[j + 1] = bk[j]; j--; } bk[j + 1] = e; }
            for (int i = 0; i < nbk && i < 24; i++) fprintf(f, "    by name  %-16s %8.1f MiB in %5d texture(s)\n", bk[i].key, bk[i].mb, bk[i].n);
            for (int i = 0; i < nbig; i++) fprintf(f, "    #%2d %7.1f MiB  %5dx%-5d %-11s %s\n", i + 1, big[i].mb, big[i].w, big[i].h, tex_format_name(big[i].fmt), big[i].name);
        }
        size_t l = strlen(summary); if (sum >= 8 && l < sizeof summary - 48) snprintf(summary + l, sizeof summary - l, "%s%s %.0f", l ? ", " : "", kinds[k].label, sum);
    }
    fprintf(f, "sum of the above: %.0f MiB (%llu ms)\n", total, (unsigned long long)(rc_now_ms() - t0));
    fclose(f);
    atomic_fetch_add(&MS.census_done, 1);   // bd2ml_memory_census_count: the export waits for this
    LOG(MEM, "census (%s): footprint %.0f MiB, headroom %.0f MiB; %s MiB; details in memory_census.txt", why, fp, s.avail, summary[0] ? summary : "nothing counted");
}
static void mem_census_tick(double mb) {   // main thread, ~1 Hz: the automatic passes and the requested ones
    uint64_t t = rc_now_ms(); const char *why = NULL;
    if (atomic_load(&MS.census_pending)) why = "requested";
    else if (!MS.census_lobby_done && atomic_load(&g_lobby_seen)) { if (!MS.lobby_census_at) MS.lobby_census_at = t + 3000; else if (t >= MS.lobby_census_at) why = "lobby"; }
    else if (!MS.census_2300_done && mb >= 2300) why = "footprint 2300 MiB";
    else if (!MS.census_warn_done && atomic_load(&g_mem_warnings) > 0) why = "first memory warning";
    if (!why || (MS.census_last_ms && t - MS.census_last_ms < 15000u)) return;   // passes stay 15 s apart
    if (!strcmp(why, "requested")) atomic_store(&MS.census_pending, false);
    else if (!strcmp(why, "lobby")) MS.census_lobby_done = true;
    else if (why[0] == 'f' && why[1] == 'o') MS.census_2300_done = true;
    else MS.census_warn_done = true;
    mem_census_run(why);
}
void bd2_mem_census_request(void) { atomic_store(&MS.census_pending, true); }
unsigned bd2_mem_census_count(void) { return atomic_load(&MS.census_done); }
// The automatic texture budget (0.6.14). Phones: what we hold now plus all of the headroom under the memory limit
// (mem_limit_of, API 21) beyond the game's margin TEX_AUTO_RESERVE_MB, that is the memory limit minus the game's own
// size minus the margin (API 21: no "half of the room" step and no floor, since on-demand work makes
// the cache give way, tex_make_room, and a cached set is cheap to load again), so it grows while the game is small,
// gives way as the game grows, and follows the memory limit down when memory pressure lowers it; 0..1024 MiB, 2048
// with the entitlement. PlayCover has no process limit that matters: what we hold plus a quarter of what the device can
// give back (free + inactive pages); there a memory warning halves the budget for the session.
// Room for `need` more bytes right now (0.6.14; the bake, the orphan eviction and the live preview ask this). Phones:
// the headroom under the memory limit minus the need must leave TEX_AUTO_RESERVE_MB for the game's own bursts (a flat
// 256 MiB by design, internal.h: the game's burst does not grow with the device's memory). That is the whole test: the low-memory level
// where the game's housekeeping is asked for (mem_trim_level) holds nothing back, since the game itself runs near that
// level and a bake held below it would wait all game long; the
// adaptive memory limit already shrinks the headroom when the phone is short. The live preview and the bake make the
// cache give way when it fails (tex_make_room). PlayCover: no process limit; the device's free + inactive memory
// minus the need must leave MEM_DESKTOP_FREE_MB. `why` gets the numbers for the log and Status.
#define MEM_DESKTOP_FREE_MB 1024
// The memory limit on phones (API 21): what the loader plans the game's memory against, and so what the headroom of
// the automatic budget, the bake, the preview and Settings is measured under. Automatic = the lower of the limit iOS
// reports for the process (footprint + os_proc_available_memory: the stock limit, or the raised one with the
// increased-memory-limit entitlement) and half of the device's memory. The raised limit is a ceiling the phone itself
// rarely reaches with other apps open, so half the RAM is the limit. It is always automatic (no setting since API 21). No limit
// on PlayCover (-1).
// On top of that fixed limit (the ceiling) the limit adapts to the phone's load (core/memlimit.c): a system pressure
// WARN or a memory warning from iOS lowers it to 90 % of the footprint, a CRITICAL to 70 %, and it grows back by
// 128 MiB a minute after 2 minutes of foreground time without pressure.
typedef struct { double limit, ceiling, ios, headroom; bool lowered; } mem_limit_t;
static bd2_mlim_t g_mlim; static bool g_mlim_ok; static pthread_mutex_t g_mlim_mu = PTHREAD_MUTEX_INITIALIZER;
static bool mem_limit_of(const mem_sensors_t *s, double fp, mem_limit_t *L) {
    L->limit = L->ceiling = L->ios = L->headroom = -1; L->lowered = false;
    if (!BD2_PHONE || s->avail < 0 || fp < 0) return false;
    L->ios = fp + s->avail;
    int half = mem_ram_half_mb();
    L->ceiling = half > 0 && half < L->ios ? half : L->ios;
    pthread_mutex_lock(&g_mlim_mu);
    L->limit = g_mlim_ok ? bd2_mlim_limit(&g_mlim, L->ceiling) : L->ceiling;
    pthread_mutex_unlock(&g_mlim_mu);
    L->lowered = L->limit < L->ceiling - 0.5;
    L->headroom = L->limit - fp;
    if (L->headroom > s->avail) L->headroom = s->avail;
    return true;
}
// The footprint above which the game's own low-memory housekeeping is run (mem_trim_tick, and the headroom test):
// trim_mb's level (82 % of the stock limit where the entitlement raised it, else none), or 82 % of the memory limit
// while that is lowered, whichever is lower, so the game is asked to free memory before the mods run short (API 21).
// trim_mb=off: never (only iOS asks the game).
static int mem_trim_level(const mem_limit_t *L) {
    if (TM.trim_override && TM.trim_mb == 0) return 0;
    int t = TM.trim_mb;
    if (L && L->lowered) { int d = (int)(L->limit * MEM_TRIM_SHARE / 50.0 + 0.5) * 50; if (!t || d < t) t = d; }
    return t;
}
static bool mem_room_for(size_t need, char *why, size_t cap) {
    double need_mb = (double)need / 1048576.0;
    mem_sensors_t s; mem_sensors_sample(&s);
    if (BD2_PHONE && s.avail >= 0) {
        double fp = mem_footprint_mb(); mem_limit_t L; mem_limit_of(&s, fp, &L);
        if (L.headroom - need_mb >= TEX_AUTO_RESERVE_MB) return true;
        if (why) snprintf(why, cap, "headroom %.0f MiB under the memory limit %.0f%s, %.0f needed and %d kept for the game", L.headroom, L.limit, L.lowered ? " (lowered after memory pressure)" : "", need_mb, TEX_AUTO_RESERVE_MB);
        return false;
    }
    if (s.dev_free > 0 && s.dev_free + s.dev_inactive - need_mb < MEM_DESKTOP_FREE_MB) {
        if (why) snprintf(why, cap, "the device has %.0f MiB free + inactive, %.0f needed and %d kept free", s.dev_free + s.dev_inactive, need_mb, MEM_DESKTOP_FREE_MB);
        return false;
    }
    return true;
}
static double mem_room_short_mb(size_t need) {   // how much mem_room_for(need) is short by right now, MiB (<= 0: it passes)
    double need_mb = (double)need / 1048576.0;
    mem_sensors_t s; mem_sensors_sample(&s);
    if (BD2_PHONE && s.avail >= 0) { mem_limit_t L; mem_limit_of(&s, mem_footprint_mb(), &L); return TEX_AUTO_RESERVE_MB + need_mb - L.headroom; }
    if (s.dev_free > 0) return MEM_DESKTOP_FREE_MB + need_mb - (s.dev_free + s.dev_inactive);
    return 0;
}
static size_t bake_inflight_cap(void) {   // decoded pages in flight: the headroom beyond the game's margin on phones, 64..640 MiB; the full cap on the Mac
    mem_sensors_t s; mem_sensors_sample(&s);
    double mb = BAKE_INFLIGHT_MB;
    mem_limit_t L;
    if (BD2_PHONE && mem_limit_of(&s, mem_footprint_mb(), &L)) { mb = L.headroom - TEX_AUTO_RESERVE_MB; if (mb < 64) mb = 64; if (mb > BAKE_INFLIGHT_MB) mb = BAKE_INFLIGHT_MB; }
    return (size_t)mb << 20;
}
static int tex_budget_auto(void) {
    mem_sensors_t s; mem_sensors_sample(&s);
    size_t ours = 0; int sets = 0; bd2_reg_resident(&ours, &sets);
    double mine = (double)(ours >> 20), mb;
    int lo, hi;
    mem_limit_t L;
    if (BD2_PHONE && mem_limit_of(&s, mem_footprint_mb(), &L)) {
        mb = mine + (L.headroom - TEX_AUTO_RESERVE_MB);   // = the memory limit minus the game's own size minus the margin
        lo = 0; hi = g_mem_entitled ? TEX_AUTO_MAX_PHONE_ENT_MB : TEX_AUTO_MAX_PHONE_MB;
    } else {
        mb = mine + (s.dev_free + s.dev_inactive) * 0.25;
        lo = TEX_AUTO_MIN_DESKTOP_MB; hi = TEX_AUTO_MAX_DESKTOP_MB;
    }
    if (mb < lo) mb = lo; if (mb > hi) mb = hi;
    return (int)mb;
}
void bd2_mem_limit(double *limit, double *ceiling, double *ios, double *headroom, bool *lowered) {
    mem_sensors_t s; mem_sensors_sample(&s); mem_limit_t L; mem_limit_of(&s, mem_footprint_mb(), &L);
    if (limit) *limit = L.limit; if (ceiling) *ceiling = L.ceiling; if (ios) *ios = L.ios;
    if (headroom) *headroom = L.headroom; if (lowered) *lowered = L.lowered;
}
int bd2_mem_trim_now(void) {   // the housekeeping level in force (lower than trim_mb's while the memory limit is lowered)
    if (!BD2_PHONE) return TM.trim_mb;
    mem_sensors_t s; mem_sensors_sample(&s); mem_limit_t L; bool ok = mem_limit_of(&s, mem_footprint_mb(), &L);
    return mem_trim_level(ok ? &L : NULL);
}
int bd2_mem_ram_half_mb(void) { return mem_ram_half_mb(); }
void bd2_mem_device(double *free_mb, double *inactive_mb) {
    mem_sensors_t s; mem_sensors_sample(&s);
    if (free_mb) *free_mb = s.dev_free > 0 ? s.dev_free : -1; if (inactive_mb) *inactive_mb = s.dev_free > 0 ? s.dev_inactive : -1;
}
void bd2_mem_sensors(double *avail, double *u_alloc, double *u_reserved, double *gfx, double *mono_used, double *mono_heap, double *metal, double *malloc_mb, int *entitled) {
    mem_sensors_t s; mem_sensors_sample(&s);
    if (avail) *avail = s.avail; if (u_alloc) *u_alloc = s.u_alloc; if (u_reserved) *u_reserved = s.u_reserved; if (gfx) *gfx = s.u_gfx;
    if (mono_used) *mono_used = s.mono_used; if (mono_heap) *mono_heap = s.mono_heap; if (metal) *metal = s.metal; if (malloc_mb) *malloc_mb = s.malloc_mb;
    if (entitled) *entitled = MS.tried ? MS.entitled : -1;
}
// Profiling that survives a kill by the memory limit (iOS writes no crash report for those): memory.csv next to the log
// gets a row every MEM_CSV_PERIOD_S seconds and one per event (start, +/-256 MiB step, memory warning) with the
// footprint, the session peak, the warning count, replaced assets and queued icon loads; it rotates to memory.csv.1 at
// MEM_CSV_MAX bytes. The log gets the start line, every 256 MiB step, each warning and a summary every 5 minutes;
// bd2ml_health / bd2ml_status_detail report footprint, peak and warnings to the manager.
#define MEM_CSV_PERIOD_S 10
#define MEM_CSV_MAX (1u << 20)
static atomic_int g_app_fg = 1;   // the app is in the foreground (UIApplication notifications; memory.csv column fg)
// The memory history for the manager's timeline (bd2ml_memory_history, API 21): a ring of samples (every 5 s, plus
// one on each side of a change of the memory limit; each with the mod objects resident and evicted since the one
// before) and one of events.
#define MH_SAMPLES 720          // an hour at one every 5 s
#define MH_EVENTS 64
#define MH_PERIOD_MS 5000u
static struct { pthread_mutex_t mu; bd2ml_mem_sample_t s[MH_SAMPLES]; int ns, hs; bd2ml_mem_event_t e[MH_EVENTS]; int ne, he; uint64_t t0, next; }
    MH = { .mu = PTHREAD_MUTEX_INITIALIZER };
static double mh_now(void) { uint64_t t = rc_now_ms(); if (!MH.t0) MH.t0 = t; return (double)(t - MH.t0) / 1000.0; }
static void mh_sample(double fp, double limit) {   // main thread (as every eviction): the mod objects now and evicted since the last sample
    if (fp <= 0) return;
    static size_t evicted_seen;
    size_t ours = 0; int sets = 0; bd2_reg_resident(&ours, &sets);
    size_t evicted = TM.evicted_bytes - evicted_seen; evicted_seen = TM.evicted_bytes;
    pthread_mutex_lock(&MH.mu);
    bd2ml_mem_sample_t *x = &MH.s[(MH.hs + MH.ns) % MH_SAMPLES];
    if (MH.ns == MH_SAMPLES) MH.hs = (MH.hs + 1) % MH_SAMPLES; else MH.ns++;
    x->t = mh_now(); x->footprint_mb = (float)fp; x->limit_mb = limit > 0 ? (float)limit : -1.0f;
    double mods = (double)ours / 1048576.0;
    x->mods_mb = (float)(mods < fp ? mods : fp); x->evicted_mb = (float)((double)evicted / 1048576.0);
    pthread_mutex_unlock(&MH.mu);
}
static void mh_event(int kind, double fp) {
    pthread_mutex_lock(&MH.mu);
    bd2ml_mem_event_t *x = &MH.e[(MH.he + MH.ne) % MH_EVENTS];
    if (MH.ne == MH_EVENTS) MH.he = (MH.he + 1) % MH_EVENTS; else MH.ne++;
    x->t = mh_now(); x->kind = kind; x->footprint_mb = (float)fp;
    pthread_mutex_unlock(&MH.mu);
}
int bd2ml_memory_history(bd2ml_mem_sample_t *samples, int max_samples, bd2ml_mem_event_t *events, int max_events, int *n_events, double *now) {
    pthread_mutex_lock(&MH.mu);
    int n = samples && max_samples > 0 ? (MH.ns < max_samples ? MH.ns : max_samples) : 0;
    for (int i = 0; i < n; i++) samples[i] = MH.s[(MH.hs + MH.ns - n + i) % MH_SAMPLES];
    int m = events && max_events > 0 ? (MH.ne < max_events ? MH.ne : max_events) : 0;
    for (int i = 0; i < m; i++) events[i] = MH.e[(MH.he + MH.ne - m + i) % MH_EVENTS];
    if (n_events) *n_events = m;
    if (now) *now = mh_now();
    pthread_mutex_unlock(&MH.mu);
    return n;
}
static void mem_history_tick(double fp) {   // ~1 Hz from the reconcile tick (main thread): a sample every 5 s
    uint64_t t = rc_now_ms();
    if (fp <= 0 || t < MH.next) return;
    MH.next = t + MH_PERIOD_MS;
    double limit = -1;
    if (BD2_PHONE) { mem_sensors_t s; mem_sensors_sample(&s); mem_limit_t L; if (mem_limit_of(&s, fp, &L)) limit = L.limit; }
    mh_sample(fp, limit);
}
// The adaptive memory limit (core/memlimit.c), main thread: a change of the system's pressure level (`level`) or a
// memory warning from iOS (`ios_warning`) at footprint `fp`. A cut is logged and the automatic budget follows at once.
static void mem_limit_on_pressure(int level, bool ios_warning, double fp) {
    if (!BD2_PHONE) return;
    mem_sensors_t s; mem_sensors_sample(&s); mem_limit_t L; if (!mem_limit_of(&s, fp, &L)) return;
    uint64_t t = rc_now_ms();
    pthread_mutex_lock(&g_mlim_mu);
    int ev = !g_mlim_ok ? BD2_ML_NONE : ios_warning ? bd2_mlim_warning(&g_mlim, fp, L.ceiling, t) : bd2_mlim_level(&g_mlim, level, fp, L.ceiling, t);
    double lim = g_mlim_ok ? bd2_mlim_limit(&g_mlim, L.ceiling) : L.ceiling;
    uint64_t since = t - g_mlim.spike_ms;
    pthread_mutex_unlock(&g_mlim_mu);
    if (ev == BD2_ML_SAME) {
        LOG(MEM, "memory limit: stays at %.0f MiB: %s at %.0f MiB is the same spike as the signal %llu ms before (one cut per spike)",
            lim, ios_warning ? "the memory warning from iOS" : "system pressure WARN", fp, (unsigned long long)since);
        return;
    }
    if (ev != BD2_ML_CUT) return;
    mh_sample(fp, L.limit); mh_sample(fp, lim);   // the timeline shows the cut as a step
    LOG(MEM, "memory limit: lowered to %.0f MiB (%d %% of the footprint %.0f MiB at %s; fixed limit %.0f): idle mod textures go, the bake waits, the game is asked to free memory above %d MiB, and the limit grows back after 2 min without memory pressure",
        lim, level == 2 && !ios_warning ? 70 : 90, fp, ios_warning ? "a memory warning from iOS" : level == 2 ? "system pressure CRITICAL" : "system pressure WARN", L.ceiling, (int)(lim * MEM_TRIM_SHARE / 50.0 + 0.5) * 50);
    tex_settings_refresh(true);
}
// ~1 Hz from the reconcile tick: the calm time and the growth back to the fixed limit.
static void mem_limit_tick(double fp) {
    static uint64_t last;
    uint64_t t = rc_now_ms();
    if (!BD2_PHONE || fp < 0 || t - last < 1000u) return;
    last = t;
    mem_sensors_t s; mem_sensors_sample(&s); mem_limit_t L; if (!mem_limit_of(&s, fp, &L)) return;
    pthread_mutex_lock(&g_mlim_mu);
    int ev = g_mlim_ok ? bd2_mlim_tick(&g_mlim, L.ceiling, atomic_load(&g_app_fg) != 0, t) : BD2_ML_NONE;
    double lim = g_mlim_ok ? bd2_mlim_limit(&g_mlim, L.ceiling) : L.ceiling;
    pthread_mutex_unlock(&g_mlim_mu);
    if (ev == BD2_ML_GROWING) LOG(MEM, "memory limit: growing back from %.0f MiB by %d MiB a minute (2 min without memory pressure)", lim, (int)BD2_ML_GROW_MB_PER_MIN);
    else if (ev == BD2_ML_RESTORED) { LOG(MEM, "memory limit: back at the fixed limit %.0f MiB", lim); mh_sample(fp, lim); tex_settings_refresh(true); }
}
static void mem_csv_row(double mb, const char *event) {
    static const char *HEADER = "time,footprint_mib,peak_mib,warnings,assets_replaced,icons_queued,mod_tex_mib,mod_sets,evicted,avail_mib,unity_alloc_mib,unity_reserved_mib,gfx_mib,mono_used_mib,mono_heap_mib,metal_mib,malloc_mib,compressed_mib,ctr_texture_mib,ctr_mesh_mib,ctr_audio_mib,ctr_gfx_mib,dev_free_mib,dev_inactive_mib,dev_compressor_mib,dev_wired_mib,event,fg\n";
    char path[1300]; snprintf(path, sizeof path, "%s/memory.csv", bd2ml_base_dir());
    pthread_mutex_lock(&g_mem_mu);
    struct stat st; bool fresh = stat(path, &st) != 0;
    static bool header_checked;
    if (!fresh && !header_checked) {   // an older column layout: start a new file (once per process)
        header_checked = true; char first[200] = ""; FILE *f0 = fopen(path, "r"); if (f0) { if (!fgets(first, sizeof first, f0)) first[0] = 0; fclose(f0); }
        if (strcmp(first, HEADER) != 0) { char old[1300]; snprintf(old, sizeof old, "%s.1", path); rename(path, old); fresh = true; }
    }
    if (!fresh && st.st_size > MEM_CSV_MAX) { char old[1300]; snprintf(old, sizeof old, "%s.1", path); rename(path, old); fresh = true; }
    FILE *f = fopen(path, "a");
    if (f) {
        if (fresh) fputs(HEADER, f);
        time_t now = time(NULL); struct tm tm; localtime_r(&now, &tm); char ts[32]; strftime(ts, sizeof ts, "%Y-%m-%dT%H:%M:%S", &tm);
        bd2_lock(); int rep = bd2_state.assets_replaced; bd2_unlock();
        size_t tex = 0; int sets = 0; bd2_reg_resident(&tex, &sets);
        mem_sensors_t sn; mem_sensors_sample(&sn);
        fprintf(f, "%s,%.0f,%.0f,%d,%d,%d,%zu,%d,%ld,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f,%s,%d\n", ts, mb, g_mem_peak, atomic_load(&g_mem_warnings), rep, icons_queued(), tex >> 20, sets, TM.evicted,
                sn.avail, sn.u_alloc, sn.u_reserved, sn.u_gfx, sn.mono_used, sn.mono_heap, sn.metal, sn.malloc_mb, sn.compressed, sn.c_tex, sn.c_mesh, sn.c_audio, sn.c_gfx, sn.dev_free, sn.dev_inactive, sn.dev_compressor, sn.dev_wired, event ? event : "", atomic_load(&g_app_fg));
        fclose(f);
    }
    pthread_mutex_unlock(&g_mem_mu);
}
static double mem_log_growth(void) {   // ~1 Hz from the reconcile tick (main thread)
    double mb = mem_footprint_mb(); if (mb < 0) return mb;
    if (mb > g_mem_peak) g_mem_peak = mb;
    if (atomic_exchange(&g_mem_devpending, 0)) {   // the system's pressure level changed (device-wide, not this process's limit)
        int lvl = atomic_load(&g_mem_devlevel); mem_sensors_t dn; mem_sensors_sample(&dn);
        LOGL(lvl ? 1 : 0, MEM, "system pressure %s: footprint %.0f MiB; device free %.0f, inactive %.0f, compressor %.0f, wired %.0f MiB%s", lvl == 2 ? "CRITICAL" : lvl == 1 ? "WARN" : "normal again", mb, dn.dev_free, dn.dev_inactive, dn.dev_compressor, dn.dev_wired, lvl ? "; idle mod sets go next frame" : "");
        mem_csv_row(mb, lvl == 2 ? "sys-critical" : lvl == 1 ? "sys-warn" : "sys-normal");
        if (lvl) tex_on_device_warn();
        mh_event(lvl == 2 ? BD2ML_MEM_EV_CRITICAL : lvl == 1 ? BD2ML_MEM_EV_WARN : BD2ML_MEM_EV_NORMAL, mb);
        mem_limit_on_pressure(lvl, false, mb);   // a cut, or (normal again) the start of the cooldown
    }
    if (atomic_load(&g_resolved)) { mem_sensors_resolve(); mem_census_tick(mb); }
    uint64_t t = rc_now_ms(); bool sample = t >= g_mem_next_csv;
    if (g_mem_last_logged <= 0 || mb - g_mem_last_logged >= 256.0 || g_mem_last_logged - mb >= 256.0) { LOG(MEM, "footprint %.0f MiB (peak %.0f)", mb, g_mem_peak); g_mem_last_logged = mb; mem_csv_row(mb, "step"); sample = true; }
    else if (sample) mem_csv_row(mb, "");
    if (sample) g_mem_next_csv = t + MEM_CSV_PERIOD_S * 1000u;
    if (!g_mem_next_summary) g_mem_next_summary = t + 300000u;
    else if (t >= g_mem_next_summary) { g_mem_next_summary = t + 300000u; LOG(MEM, "footprint %.0f MiB, peak %.0f MiB, %d warning(s), %d synthetic (5-minute summary)", mb, g_mem_peak, atomic_load(&g_mem_warnings), atomic_load(&g_mem_synthetic)); }
    return mb;
}
static void on_memory_warning(CFNotificationCenterRef c, void *o, CFStringRef n, const void *obj, CFDictionaryRef u) {
    (void)c; (void)o; (void)n; (void)obj; (void)u;
    int k = atomic_fetch_add(&g_mem_warnings, 1) + 1; double mb = mem_footprint_mb(); if (mb > g_mem_peak) g_mem_peak = mb;
    mem_sensors_t dn; mem_sensors_sample(&dn);
    LOGW(MEM, "warning #%d from iOS: footprint %.0f MiB, peak %.0f; device free %.0f, inactive %.0f, compressor %.0f, wired %.0f MiB", k, mb, g_mem_peak, dn.dev_free, dn.dev_inactive, dn.dev_compressor, dn.dev_wired);
    mem_csv_row(mb, "warning");
    mh_event(BD2ML_MEM_EV_IOS_WARNING, mb);
    mem_limit_on_pressure(1, true, mb);
    tex_on_pressure(mb);
    BK.last_warning_ms = g_mem_last_warning_ms = rc_now_ms();
}
// Where the entitlement raised the limit, iOS no longer sends memory warnings at the stock level, so the game's own
// low-memory housekeeping never runs, the managed heap and the compressor grow, and the device itself runs short
// before the process limit is near. This runs that
// housekeeping as iOS would at the stock limit: the app delegate's memory-warning method, at most once per 30 s,
// while the footprint is above trim_mb. Our own warning observer is not involved (it listens to the notification).
// While the memory limit is lowered after memory pressure (API 21), the level is 82 % of that limit when lower, so the
// game is asked earlier and the mods keep some room; each further ask then waits twice as long as the last (30 s,
// 1, 2, 4 min, at most 8), so a game with nothing left to free is not asked every 30 s. Back to 30 s once the
// footprint is under the level.
#define MEM_TRIM_MAX_PERIOD_MS 480000u
static void mem_trim_tick(double mb) {   // main thread, ~1 Hz
    static uint64_t period = MEM_TRIM_PERIOD_MS;
    if (!atomic_load(&g_resolved) || mb < 0) return;
    mem_limit_t L; bool have = false;
    if (BD2_PHONE) { mem_sensors_t sn; mem_sensors_sample(&sn); have = mem_limit_of(&sn, mb, &L); }
    int level = mem_trim_level(have ? &L : NULL);
    if (level <= 0 || mb < (double)level) { period = MEM_TRIM_PERIOD_MS; return; }
    uint64_t t = rc_now_ms(); if (g_mem_last_warning_ms && t - g_mem_last_warning_ms < period) return;
    g_mem_last_warning_ms = t;
    bool lowered = have && L.lowered;
    Class UIApp = objc_getClass("UIApplication"); if (!UIApp) return;
    id app = ((id (*)(Class, SEL))objc_msgSend)(UIApp, sel_registerName("sharedApplication")); if (!app) return;
    id del = ((id (*)(id, SEL))objc_msgSend)(app, sel_registerName("delegate")); if (!del) return;
    SEL sel = sel_registerName("applicationDidReceiveMemoryWarning:");
    if (!((bool (*)(id, SEL, SEL))objc_msgSend)(del, sel_registerName("respondsToSelector:"), sel)) return;
    int k = atomic_fetch_add(&g_mem_synthetic, 1) + 1;
    if (lowered) {
        LOG(MEM, "footprint %.0f MiB above %d MiB: the game's low-memory housekeeping is run early while the memory limit is lowered (now %.0f MiB, not cut again) (synthetic warning #%d; the next ask waits %u s)", mb, level, L.limit, k, (unsigned)((period * 2 > MEM_TRIM_MAX_PERIOD_MS ? MEM_TRIM_MAX_PERIOD_MS : period * 2) / 1000u));
        period = period * 2 > MEM_TRIM_MAX_PERIOD_MS ? MEM_TRIM_MAX_PERIOD_MS : period * 2;
    } else {
        LOG(MEM, "footprint %.0f MiB above trim_mb %d: the game's low-memory housekeeping is run as iOS would at the stock limit (synthetic warning #%d)", mb, level, k);
        period = MEM_TRIM_PERIOD_MS;
    }
    ((void (*)(id, SEL, id))objc_msgSend)(del, sel, app);
}
// The app's state, for memory.csv (column fg) and the next session's verdict on how this one ended: iOS suspends a
// background app and may kill it later (normal); an app that stops writing while in the foreground was killed for
// memory or crashed (iOS writes no report a sideloaded app can read for a memory kill).
static void on_app_state(CFNotificationCenterRef c, void *o, CFStringRef n, const void *obj, CFDictionaryRef u) {
    (void)c; (void)o; (void)obj; (void)u;
    const char *ev = CFStringCompare(n, CFSTR("UIApplicationDidEnterBackgroundNotification"), 0) == kCFCompareEqualTo ? "background"
                   : CFStringCompare(n, CFSTR("UIApplicationWillTerminateNotification"), 0) == kCFCompareEqualTo ? "terminate" : "foreground";
    atomic_store(&g_app_fg, ev[0] == 'f' ? 1 : 0);
    double mb = mem_footprint_mb();
    LOG(UI, "app: %s (footprint %.0f MiB)", ev[0] == 't' ? "terminating" : ev, mb);
    mem_csv_row(mb, ev);
}
// Before this session writes memory.csv: the previous session's last log line and last memory row, and whether it
// ended in the foreground (W: a memory kill or a crash) or in the background / by quitting (I).
static char g_prev_text[400];
static void log_previous_session(void) {
    char ts[32] = ""; int pid = 0; bd2_log_previous(ts, sizeof ts, &pid);
    char path[1300]; snprintf(path, sizeof path, "%s/memory.csv", bd2ml_base_dir());
    FILE *f = fopen(path, "rb");
    char head[600] = "", last[700] = "";
    if (f) {
        if (!fgets(head, sizeof head, f)) head[0] = 0;
        fseek(f, 0, SEEK_END); long size = ftell(f); long from = size > 4096 ? size - 4096 : 0; fseek(f, from, SEEK_SET);
        char buf[4097]; size_t got = fread(buf, 1, 4096, f); buf[got] = 0; fclose(f);
        char *p = buf, *ln = NULL;
        while (p && *p) { char *nl = strchr(p, '\n'); if (nl) *nl = 0; if (*p && strncmp(p, "time,", 5) != 0) ln = p; p = nl ? nl + 1 : NULL; }
        if (ln && from == 0 && ln == buf && !strncmp(head, ln, 5)) ln = NULL;
        if (ln) snprintf(last, sizeof last, "%s", ln);
    }
    if (!ts[0] && !last[0]) return;   // a first launch
    int ci_time = -1, ci_fp = -1, ci_peak = -1, ci_ev = -1, ci_fg = -1, col = 0;
    for (char *tok = strtok(head, ",\r\n"); tok; tok = strtok(NULL, ",\r\n"), col++) {
        if (!strcmp(tok, "time")) ci_time = col; else if (!strcmp(tok, "footprint_mib")) ci_fp = col; else if (!strcmp(tok, "peak_mib")) ci_peak = col;
        else if (!strcmp(tok, "event")) ci_ev = col; else if (!strcmp(tok, "fg")) ci_fg = col;
    }
    char vt[32] = "", vfp[16] = "", vpk[16] = "", vev[24] = ""; int fg = -1; col = 0;
    for (char *q = last, *tok; q; col++) {   // empty fields are kept (the event column is often empty)
        tok = q; char *cm = strchr(q, ','); if (cm) { *cm = 0; q = cm + 1; } else q = NULL;
        char *e = tok + strlen(tok); while (e > tok && (e[-1] == '\r' || e[-1] == ' ')) *--e = 0;
        if (col == ci_time) snprintf(vt, sizeof vt, "%s", tok); else if (col == ci_fp) snprintf(vfp, sizeof vfp, "%s", tok);
        else if (col == ci_peak) snprintf(vpk, sizeof vpk, "%s", tok); else if (col == ci_ev) snprintf(vev, sizeof vev, "%s", tok);
        else if (col == ci_fg && *tok) fg = atoi(tok);
    }
    const char *how; int level = 0;
    if (!strcmp(vev, "terminate")) how = "it quit";
    else if (fg == 0) how = "in the background (iOS ends suspended apps; normal)";
    else if (fg == 1) { how = "in the foreground without going to the background or quitting: a memory kill or a crash (memory.csv has its last rows)"; level = 1; }
    else how = "app state unknown (an older memory.csv)";
    char memp[160] = "";
    if (vt[0]) snprintf(memp, sizeof memp, "; last memory row %s: footprint %s MiB, peak %s MiB", vt, vfp[0] ? vfp : "?", vpk[0] ? vpk : "?");
    char pp[24] = ""; if (pid) snprintf(pp, sizeof pp, " (pid %d)", pid);
    snprintf(g_prev_text, sizeof g_prev_text, "%s%s%s, ended %s", ts[0] ? "last log line " : "", ts, memp, how);
    LOGL(level, BOOT, "previous session%s: %s", pp, g_prev_text);
}
void bd2_prev_session(char *out, size_t cap) { snprintf(out, cap, "%s", g_prev_text); }
static void install_memory_watch(void) {
    CFNotificationCenterAddObserver(CFNotificationCenterGetLocalCenter(), NULL, on_memory_warning, CFSTR("UIApplicationDidReceiveMemoryWarningNotification"), NULL, CFNotificationSuspensionBehaviorDeliverImmediately);
    double mb = mem_footprint_mb(); g_mem_peak = mb;
    pthread_mutex_lock(&g_mlim_mu); bd2_mlim_init(&g_mlim, rc_now_ms()); g_mlim_ok = true; pthread_mutex_unlock(&g_mlim_mu);
    pthread_mutex_lock(&MH.mu); (void)mh_now(); pthread_mutex_unlock(&MH.mu);   // the timeline's clock starts here
    size_t (*af)(void) = (size_t (*)(void))dlsym(RTLD_DEFAULT, "os_proc_available_memory"); bool eok = false; bool ent = cs_has_entitlement("com.apple.developer.kernel.increased-memory-limit", &eok);
    g_mem_entitled = eok && ent;
    double av = af && af() ? (double)af() / 1048576.0 : -1.0;
    mem_sensors_t d0; mem_sensors_sample(&d0);
    char hr[32]; if (av >= 0) snprintf(hr, sizeof hr, "%.0f MiB", av); else snprintf(hr, sizeof hr, "unknown");
    LOG(MEM, "start: footprint %.0f MiB, headroom %s, increased-memory-limit entitlement %s; device free %.0f, inactive %.0f, compressor %.0f, wired %.0f MiB; memory.csv every %d s",
        mb, hr, eok ? (ent ? "yes" : "no") : "unknown", d0.dev_free, d0.dev_inactive, d0.dev_compressor, d0.dev_wired, MEM_CSV_PERIOD_S);
    mem_csv_row(mb, "start");
    CFNotificationCenterRef lc = CFNotificationCenterGetLocalCenter();   // the app's state: the previous session's end is judged by it
    CFNotificationCenterAddObserver(lc, NULL, on_app_state, CFSTR("UIApplicationDidEnterBackgroundNotification"), NULL, CFNotificationSuspensionBehaviorDeliverImmediately);
    CFNotificationCenterAddObserver(lc, NULL, on_app_state, CFSTR("UIApplicationWillEnterForegroundNotification"), NULL, CFNotificationSuspensionBehaviorDeliverImmediately);
    CFNotificationCenterAddObserver(lc, NULL, on_app_state, CFSTR("UIApplicationWillTerminateNotification"), NULL, CFNotificationSuspensionBehaviorDeliverImmediately);
    g_mem_devsrc = dispatch_source_create(DISPATCH_SOURCE_TYPE_MEMORYPRESSURE, 0, DISPATCH_MEMORYPRESSURE_NORMAL | DISPATCH_MEMORYPRESSURE_WARN | DISPATCH_MEMORYPRESSURE_CRITICAL, dispatch_get_global_queue(QOS_CLASS_UTILITY, 0));
    if (g_mem_devsrc) {
        dispatch_source_set_event_handler(g_mem_devsrc, ^{
            unsigned long d = dispatch_source_get_data(g_mem_devsrc);
            atomic_store(&g_mem_devlevel, (d & DISPATCH_MEMORYPRESSURE_CRITICAL) ? 2 : (d & DISPATCH_MEMORYPRESSURE_WARN) ? 1 : 0);
            atomic_store(&g_mem_devpending, 1); atomic_fetch_add(&g_mem_devevents, 1);
        });
        dispatch_resume(g_mem_devsrc);
    }
}
double bd2_mem_footprint_mb(void) { double mb = mem_footprint_mb(); if (mb > g_mem_peak) g_mem_peak = mb; return mb; }   // a live read also raises the peak
double bd2_mem_peak_mb(void) { return g_mem_peak; }
int bd2_mem_warnings(void) { return atomic_load(&g_mem_warnings); }
int bd2_mem_synthetic(void) { return atomic_load(&g_mem_synthetic); }
int bd2_mem_trim_mb(void) { tex_settings_refresh(false); return TM.trim_mb; }
void bd2_mem_trim_info(bool *overridden, int *base_mb, char *basis, size_t cap) {   // Status: where trim_mb comes from
    tex_settings_refresh(false);
    if (overridden) *overridden = TM.trim_override;
    int b = mem_trim_base_mb(basis, cap);
    if (base_mb) *base_mb = b;
}

// =====================================================================================================================
// Age-gate compat (sideloaded iOS builds)
// ---------------------------------------------------------------------------------------------------------------------
// The game asks iOS for the player's declared age range after login. That needs the declared-age-range entitlement,
// which a re-signed (sideloaded) copy lacks, and the request then never answers. When the native check
// (NeoAgeService_IsAvailable) says available but the entitlement is absent from this process's signature, every
// vtable entry of NeoAgeServicePlatform_iOS that holds IsAvailable (its own slot and the interface slot) is pointed at
// a stub returning false, so the game takes its "not available" path. Data write only. Marker <base>/no_age_fix
// turns it off.

static bool (*dmo_Age_IsAvailable)(Il2CppObject *, const MethodInfo *);
static atomic_int g_age_gate_denied;
static bool dmv_Age_IsAvailable(Il2CppObject *self, const MethodInfo *mi) {
    (void)self; (void)mi;
    if (atomic_fetch_add(&g_age_gate_denied, 1) == 0) LOG(COMPAT, "age gate: the first IsAvailable call answered 'not available' (no declared-age-range entitlement in this signature)");
    return false;
}
#define BD2_CS_OPS_ENTITLEMENTS_BLOB 7
// Does this process's code signature carry the entitlement? (csops returns the entitlements blob of the running
// executable; the XML and the DER encodings both contain the key text.) *ok says whether the blob could be read.
static bool cs_has_entitlement(const char *key, bool *ok) {
    int (*csops_fn)(pid_t, unsigned int, void *, size_t) = (int (*)(pid_t, unsigned int, void *, size_t))dlsym(RTLD_DEFAULT, "csops");
    *ok = false; if (!csops_fn) return false;
    size_t cap = 256 * 1024; unsigned char *buf = calloc(1, cap); if (!buf) return false;
    bool found = false;
    if (csops_fn(getpid(), BD2_CS_OPS_ENTITLEMENTS_BLOB, buf, cap) == 0) {
        uint32_t len = ((uint32_t)buf[4] << 24) | ((uint32_t)buf[5] << 16) | ((uint32_t)buf[6] << 8) | buf[7];   // blob header: magic, length (big-endian)
        if (len > cap) len = (uint32_t)cap;
        *ok = len > 8;
        found = memmem(buf, len, key, strlen(key)) != NULL;
    }
    free(buf); return found;
}
// Like patch_vslot, but replaces every vtable entry that holds the method (a method implementing an interface also
// sits in the interface section of the vtable, which is where interface calls land).
static int patch_vslot_all(Il2CppClass *k, const MethodInfo *m, void *replacement, void **orig, const char *label, bd2_hook_id id) {
    if (!layout_gate(label, id)) return 0;
    if (g_vtcount <= 0) { LOGW(HOOK, "%s: not redirected (a class's vtable count is not where this build reads it)", label); hook_failed(id, BD2_RC_LAYOUT); return 0; }
    if (!k || !m || !m->methodPointer) { LOGW(HOOK, "%s: method not found; not redirected", label); hook_failed(id, BD2_RC_NOT_FOUND); return 0; }
    if (g_vt_base < 0 && !(R.SkeletonRenderer && R.SkeletonRenderer_Initialize && vtable_locate(R.SkeletonRenderer, R.SkeletonRenderer_Initialize))) { LOGW(HOOK, "%s: vtable base unknown; not redirected", label); hook_failed(id, BD2_RC_NO_VTABLE); return 0; }
    uint16_t count = CLASS_VTABLE_COUNT(k);   // checked by engine_layout_ok
    if (count == 0 || count > 4096) { LOGW(HOOK, "%s: implausible vtable count %u; not redirected", label, count); hook_failed(id, BD2_RC_NO_VTABLE); return 0; }
    int n = 0;
    for (uint16_t i = 0; i < count; i++) {
        void **e = (void **)((char *)k + g_vt_base + 16u * i);
        if (e[1] == (void *)m && e[0] == m->methodPointer) { if (!*orig) *orig = e[0]; e[0] = replacement; n++; LOG(HOOK, "%s: vtable entry %u %p -> %p", label, i, m->methodPointer, replacement); }
    }
    if (n) { bd2_lock(); bd2_state.hook_rc[id] = BD2_RC_DATA; bd2_unlock(); } else { LOGW(HOOK, "%s: no vtable entry holds the method; not redirected", label); hook_failed(id, BD2_RC_NO_ENTRY); }
    return n;
}
static void install_age_gate_compat(void) {   // main thread, after resolve_all(); both modes
    char marker[1200]; snprintf(marker, sizeof marker, "%s/no_age_fix", bd2ml_base_dir());
    if (access(marker, F_OK) == 0) { LOG(COMPAT, "age gate: left to the game ('no_age_fix' marker)"); return; }
    bool (*native_avail)(void) = (bool (*)(void))dlsym(RTLD_DEFAULT, "NeoAgeService_IsAvailable");
    bool avail = native_avail ? native_avail() : false, ok = false;
    bool ent = cs_has_entitlement("com.apple.developer.declared-age-range", &ok);
    if (!avail || ent) { LOG(COMPAT, "age gate: left to the game (native check %s; entitlement %s%s)", avail ? "available" : "unavailable, iOS < 26.2 or not iOS", ent ? "present" : "absent", ok ? "" : ", signature blob unreadable"); return; }
    Il2CppClass *k = NULL; size_t n = 0; const Il2CppAssembly **as = il2cpp_domain_get_assemblies(il2cpp_domain_get(), &n);
    for (size_t i = 0; i < n && !k; i++) k = il2cpp_class_from_name(il2cpp_assembly_get_image(as[i]), "Neo.Unity.AgeService", "NeoAgeServicePlatform_iOS");
    const MethodInfo *m = k ? il2cpp_class_get_method_from_name(k, "IsAvailable", 0) : NULL;
    if (!k || !m) { LOGW(COMPAT, "age gate: NeoAgeServicePlatform_iOS.IsAvailable not found; the post-login age check may hang in this signature"); return; }
    int c = patch_vslot_all(k, m, (void *)dmv_Age_IsAvailable, (void **)&dmo_Age_IsAvailable, "NeoAgeServicePlatform_iOS.IsAvailable", BD2_HOOK_AGEGATE);
    LOGL(c ? 0 : 1, COMPAT, "age gate: available natively but this signature has no declared-age-range entitlement -> %s", c ? "answered 'not available' (the game takes that path)" : "NOT redirected");
}

// =====================================================================================================================
// IAP module skip (sideloaded copy with a renamed bundle id)
// ---------------------------------------------------------------------------------------------------------------------
// Sideloaders rename the bundle id so the copy can sit next to the App Store game. The store then knows no products
// for it, the IAP module's init fails and the game shows a "Payment Failed" popup at the title screen on every
// launch. With a renamed bundle id the vtable entries of NeoIap.OnInitAsync (an interface method) are pointed at a
// stub that returns Task.CompletedTask: the module is never initialised (purchases cannot work in such a copy
// anyway). Nothing is done with the original bundle id (App Store signature, PlayCover) or with the marker
// <base>/no_iap_fix.
#define BD2_ORIGINAL_BUNDLE_ID "com.neowizgames.game.browndust2ios"
static Il2CppObject *(*dmo_NeoIap_OnInit)(Il2CppObject *, Il2CppObject *, const MethodInfo *);
static const MethodInfo *g_Task_CompletedTask;
static atomic_int g_iap_skipped;
static Il2CppObject *dmv_NeoIap_OnInit(Il2CppObject *self, Il2CppObject *env, const MethodInfo *mi) {
    Il2CppObject *done = g_Task_CompletedTask ? invoke(g_Task_CompletedTask, NULL, NULL, "Task.get_CompletedTask") : NULL;
    if (!done) return dmo_NeoIap_OnInit(self, env, mi);   // no completed Task to hand back: let the module run
    if (atomic_fetch_add(&g_iap_skipped, 1) == 0) LOG(COMPAT, "IAP: module init skipped at its first call (renamed bundle id: the store has no products for it)");
    return done;
}
static void install_iap_quiet(Il2CppClass *neoiap);   // below
static void install_iap_skip(void) {   // main thread, after resolve_all(); both modes
    char marker[1200]; snprintf(marker, sizeof marker, "%s/no_iap_fix", bd2ml_base_dir());
    if (access(marker, F_OK) == 0) { LOG(COMPAT, "IAP: left to the game ('no_iap_fix' marker)"); return; }
    char bid[256] = ""; CFStringRef cf = CFBundleGetIdentifier(CFBundleGetMainBundle());
    if (!cf || !CFStringGetCString(cf, bid, sizeof bid, kCFStringEncodingUTF8) || !*bid || strcmp(bid, BD2_ORIGINAL_BUNDLE_ID) == 0) return;
    Il2CppClass *k = NULL; size_t n = 0; const Il2CppAssembly **as = il2cpp_domain_get_assemblies(il2cpp_domain_get(), &n);
    for (size_t i = 0; i < n && !k; i++) k = il2cpp_class_from_name(il2cpp_assembly_get_image(as[i]), "Neo.Unity.Iap", "NeoIap");
    const MethodInfo *m = k ? il2cpp_class_get_method_from_name(k, "OnInitAsync", 1) : NULL;
    Il2CppClass *task = il2cpp_get_corlib ? il2cpp_class_from_name(il2cpp_get_corlib(), "System.Threading.Tasks", "Task") : NULL;
    g_Task_CompletedTask = task ? il2cpp_class_get_method_from_name(task, "get_CompletedTask", 0) : NULL;
    if (!k || !m || !g_Task_CompletedTask) { LOGW(COMPAT, "IAP: NeoIap.OnInitAsync or Task.CompletedTask not found; the 'Payment Failed' popup stays (bundle id %s)", bid); return; }
    int c = patch_vslot_all(k, m, (void *)dmv_NeoIap_OnInit, (void **)&dmo_NeoIap_OnInit, "NeoIap.OnInitAsync", BD2_HOOK_IAP);
    LOGL(c ? 0 : 1, COMPAT, "IAP: bundle id %s is not the App Store one -> %s", bid, c ? "the module's init is skipped (no 'Payment Failed' popup)" : "NOT redirected");
    if (c) install_iap_quiet(k);
}

// ---------------------------------------------------------------------------------------------------------------------
// Quiet store look-ups (same copies, only when the module's init was skipped above)
// ---------------------------------------------------------------------------------------------------------------------
// With the module never initialised, every store query fails and the game shows "Payment Failed" at login
// (NeoIap.GetPendingProductsAsync) and each time a shop opens (NeoIap.GetProductsAsync). Both are async methods whose
// state machine's MoveNext is reached through MethodInfo.methodPointer; those entries are pointed at a stub that
// completes the task with an EMPTY list, so the game takes its success path with no prices and no unfinished
// purchases. Purchase, restore and confirm are untouched and still fail. The stub falls back to the original MoveNext
// if anything is missing. Marker <base>/no_iap_fix turns this off too.
typedef struct {
    char label[64];                                   // "NeoIap.<GetProductsAsync>d__N"
    const MethodInfo *move_next;
    void (*orig)(void *, const MethodInfo *);
    size_t state_off, builder_off;                    // in the unboxed state machine
    const MethodInfo *set_result, *list_ctor;
    Il2CppClass *list_class;
    atomic_int calls;
} iap_query_t;
#define IAPQ_MAX 4
static iap_query_t g_iapq[IAPQ_MAX];
static int g_iapq_n;
static void iapq_run(int i, void *sm, const MethodInfo *mi) {
    iap_query_t *q = &g_iapq[i];
    Il2CppObject *list = new_object(q->list_class, q->list_ctor, NULL, "IAP: List..ctor");
    if (list) {
        int32_t *state = (int32_t *)((char *)sm + q->state_off);
        void *a[1] = { list };
        *state = -2;   // finished, as the compiler's own MoveNext leaves it
        if (invoke_noexc(q->set_result, (char *)sm + q->builder_off, a, "IAP: AsyncTaskMethodBuilder.SetResult")) {
            if (atomic_fetch_add(&q->calls, 1) == 0)
                LOG(COMPAT, "IAP: %s answered with an empty list (first call%s)", q->label, mi == q->move_next ? "" : "; another MethodInfo");
            return;
        }
        *state = -1;
    }
    LOGW(COMPAT, "IAP: %s: empty answer failed; the store's own error follows", q->label);
    q->orig(sm, mi);
}
static void iapq_stub0(void *sm, const MethodInfo *mi) { iapq_run(0, sm, mi); }
static void iapq_stub1(void *sm, const MethodInfo *mi) { iapq_run(1, sm, mi); }
static void iapq_stub2(void *sm, const MethodInfo *mi) { iapq_run(2, sm, mi); }
static void iapq_stub3(void *sm, const MethodInfo *mi) { iapq_run(3, sm, mi); }
static void (*const g_iapq_stubs[IAPQ_MAX])(void *, const MethodInfo *) = { iapq_stub0, iapq_stub1, iapq_stub2, iapq_stub3 };

// One state machine: MoveNext, the state and builder fields, the builder's SetResult(List<…>) and that list's class.
static bool iapq_prepare(Il2CppClass *sm, iap_query_t *q, char *why, size_t whycap) {
    const MethodInfo *mn = il2cpp_class_get_method_from_name(sm, "MoveNext", 0);
    FieldInfo *fs = il2cpp_class_get_field_from_name(sm, "<>1__state"), *fb = il2cpp_class_get_field_from_name(sm, "<>t__builder");
    if (!mn || !mn->methodPointer || !fs || !fb) { snprintf(why, whycap, "MoveNext or its fields not found"); return false; }
    size_t hdr = sizeof(Il2CppObject), so = il2cpp_field_get_offset(fs), bo = il2cpp_field_get_offset(fb);
    if (so < hdr || bo < hdr || so >= bo || bo - hdr > 64) { snprintf(why, whycap, "unexpected field offsets %zu/%zu", so, bo); return false; }
    Il2CppClass *bk = il2cpp_class_from_type(il2cpp_field_get_type(fb));
    const char *bn = bk ? il2cpp_class_get_name(bk) : NULL;
    if (!bn || strncmp(bn, "AsyncTaskMethodBuilder`1", 24) != 0) { snprintf(why, whycap, "builder is %s", bn ? bn : "?"); return false; }
    const MethodInfo *sr = il2cpp_class_get_method_from_name(bk, "SetResult", 1);
    Il2CppClass *lk = sr ? il2cpp_class_from_type(il2cpp_method_get_param(sr, 0)) : NULL;
    const char *ln = lk ? il2cpp_class_get_name(lk) : NULL;
    if (!ln || strcmp(ln, "List`1") != 0) { snprintf(why, whycap, "SetResult takes %s", ln ? ln : "?"); return false; }
    const MethodInfo *ctor = il2cpp_class_get_method_from_name(lk, ".ctor", 0);
    if (!ctor) { snprintf(why, whycap, "List`1..ctor() not found"); return false; }
    q->move_next = mn; q->state_off = so - hdr; q->builder_off = bo - hdr;
    q->set_result = sr; q->list_class = lk; q->list_ctor = ctor;
    return true;
}

static void install_iap_quiet(Il2CppClass *neoiap) {   // main thread, right after the module's init was skipped
    if (!il2cpp_class_get_nested_types || !il2cpp_class_from_type || !il2cpp_field_get_type || !il2cpp_method_get_param) {
        LOGW(COMPAT, "IAP: store look-ups left as they are (engine functions missing); shops may show 'Payment Failed'");
        return;
    }
    static const char *const wanted[] = { "<GetProductsAsync>d__", "<GetPendingProductsAsync>d__" };
    int found = 0, done = 0;
    void *it = NULL; Il2CppClass *n;
    while ((n = il2cpp_class_get_nested_types(neoiap, &it)) && g_iapq_n < IAPQ_MAX) {
        const char *name = il2cpp_class_get_name(n); if (!name) continue;
        bool match = false;
        for (size_t w = 0; w < sizeof wanted / sizeof *wanted; w++) if (strncmp(name, wanted[w], strlen(wanted[w])) == 0) match = true;
        if (!match) continue;
        found++;
        iap_query_t *q = &g_iapq[g_iapq_n];
        snprintf(q->label, sizeof q->label, "NeoIap.%s", name);
        char why[160] = "";
        if (!iapq_prepare(n, q, why, sizeof why)) { LOGW(COMPAT, "IAP: %s left as it is: %s", q->label, why); continue; }
        char label[96]; snprintf(label, sizeof label, "%s.MoveNext", q->label);
        if (!patch_method(q->move_next, (void *)g_iapq_stubs[g_iapq_n], (void **)&q->orig, label, BD2_HOOK_IAP)) continue;
        g_iapq_n++; done++;
    }
    LOGL(done ? 0 : 1, COMPAT, "IAP: %d of %d store look-up(s) answer 'nothing available' (no 'Payment Failed' at login or in shops; buying is unchanged)", done, found);
}

// =====================================================================================================================
// PlayCover keychain compat (PlayTools PlayChain)
// ---------------------------------------------------------------------------------------------------------------------
// Under PlayCover, PlayTools serves the SecItem* calls through its class PlayKeychain, which differs from Apple's
// keychain in two ways that make the game lose its sign-in at every launch:
//   1. kSecMatchLimit is only recognised as the strings kSecMatchLimitOne / kSecMatchLimitAll: a numeric limit gets
//      one dictionary back instead of an array.
//   2. SecItemAdd of an existing generic-password item (no access group) appends another row instead of failing
//      with errSecDuplicateItem.
// Both are corrected here by swizzling PlayKeychain's class methods (ObjC runtime only; no code page is touched, so
// this works in data mode): a numeric limit is mapped to the string constant (1 -> One, >1 -> All, and the array is
// cut to the requested count), and an add whose primary attributes already match a row returns errSecDuplicateItem.
// Nothing is installed when the class is absent (a real device) or the marker <base>/no_kc_fix exists. The first 64
// keychain calls of a run are traced to the log: class / service / account / limit / return flags / status / result
// type — never item data. Dictionary keys are the documented CFString values (kSecClass = "class", kSecAttrService =
// "svce", kSecAttrAccount = "acct", kSecAttrAccessGroup = "agrp", kSecMatchLimit = "m_Limit", kSecMatchLimitOne =
// "m_LimitOne", kSecMatchLimitAll = "m_LimitAll", kSecReturnAttributes/Data/Ref/PersistentRef = "r_*") so that
// Security.framework is not needed at link time.

typedef OSStatus (*kc_qr_t)(id, SEL, CFDictionaryRef, CFTypeRef *);
typedef OSStatus (*kc_up_t)(id, SEL, CFDictionaryRef, CFDictionaryRef);
typedef OSStatus (*kc_dl_t)(id, SEL, CFDictionaryRef);
static kc_qr_t orig_kc_copy, orig_kc_add; static kc_up_t orig_kc_update; static kc_dl_t orig_kc_delete;
static SEL g_sel_kc_copy;
static atomic_int g_kc_traced, g_kc_limit_fixed, g_kc_dup_rejected;
enum { KC_TRACE_MAX = 64 };
#define KC_errSecDuplicateItem (-25299)
#define KC_errSecItemNotFound  (-25300)

static bool kc_flag(CFDictionaryRef d, CFStringRef key) {
    CFTypeRef v = d ? CFDictionaryGetValue(d, key) : NULL; if (!v) return false;
    if (CFGetTypeID(v) == CFBooleanGetTypeID()) return CFBooleanGetValue(v);
    if (CFGetTypeID(v) == CFNumberGetTypeID()) { long x = 0; CFNumberGetValue(v, kCFNumberLongType, &x); return x != 0; }
    return false;
}
static void kc_str(CFDictionaryRef d, CFStringRef key, char *out, size_t n) {
    CFTypeRef v = d ? CFDictionaryGetValue(d, key) : NULL; out[0] = 0;
    if (!v) { snprintf(out, n, "-"); return; }
    CFTypeID t = CFGetTypeID(v);
    if (t == CFStringGetTypeID()) { if (!CFStringGetCString(v, out, (CFIndex)n, kCFStringEncodingUTF8)) snprintf(out, n, "?"); }
    else if (t == CFDataGetTypeID()) snprintf(out, n, "<%ld bytes>", (long)CFDataGetLength(v));
    else if (t == CFNumberGetTypeID()) { long x = 0; CFNumberGetValue(v, kCFNumberLongType, &x); snprintf(out, n, "%ld(number)", x); }
    else snprintf(out, n, "<type %lu>", (unsigned long)t);
    if (strlen(out) > 56) strcpy(out + 53, "...");
}
static const char *kc_type_name(CFTypeRef v) {
    if (!v) return "null"; CFTypeID t = CFGetTypeID(v);
    return t == CFDictionaryGetTypeID() ? "dictionary" : t == CFArrayGetTypeID() ? "array" : t == CFDataGetTypeID() ? "data"
         : t == CFStringGetTypeID() ? "string" : "other";
}
// The trace: the first 16 calls of a run, then only the calls the shim changed or whose result is not plain success
// or "not found" (at most 64 lines); a summary of every call at the lobby (kc_summary).
static atomic_int g_kc_calls;
static void kc_trace(const char *op, CFDictionaryRef q, OSStatus st, CFTypeRef res, const char *note) {
    int call = atomic_fetch_add(&g_kc_calls, 1);
    if (call >= 16 && !note && (st == 0 || st == KC_errSecItemNotFound)) return;
    if (atomic_fetch_add(&g_kc_traced, 1) >= KC_TRACE_MAX) return;
    char cls[24], svce[64], acct[64], lim[32];
    kc_str(q, CFSTR("class"), cls, sizeof cls); kc_str(q, CFSTR("svce"), svce, sizeof svce);
    kc_str(q, CFSTR("acct"), acct, sizeof acct); kc_str(q, CFSTR("m_Limit"), lim, sizeof lim);
    char cnt[24] = ""; if (res && CFGetTypeID(res) == CFArrayGetTypeID()) snprintf(cnt, sizeof cnt, "[%ld]", (long)CFArrayGetCount(res));
    LOG(COMPAT, "keychain: %-6s %s svce=%s acct=%s agrp=%s limit=%s ret=%s%s%s%s -> %d (%s%s)%s%s", op, cls, svce, acct,
        (q && CFDictionaryGetValue(q, CFSTR("agrp"))) ? "set" : "-", lim,
        kc_flag(q, CFSTR("r_Attributes")) ? "A" : "", kc_flag(q, CFSTR("r_Data")) ? "D" : "",
        kc_flag(q, CFSTR("r_Ref")) ? "R" : "", kc_flag(q, CFSTR("r_PersistentRef")) ? "P" : "",
        (int)st, kc_type_name(res), cnt, note ? " " : "", note ? note : "");
}
static void kc_summary(void) {   // once, at the lobby (PlayCover only: the shim is installed)
    static atomic_bool done; if (!orig_kc_copy || atomic_exchange(&done, true)) return;
    LOG(COMPAT, "keychain: %d call(s) so far, %d numeric limit(s) mapped, %d duplicate add(s) rejected, %d traced",
        atomic_load(&g_kc_calls), atomic_load(&g_kc_limit_fixed), atomic_load(&g_kc_dup_rejected), atomic_load(&g_kc_traced) < KC_TRACE_MAX ? atomic_load(&g_kc_traced) : KC_TRACE_MAX);
}
// kSecMatchLimit as the caller gave it: 0 = absent/unknown, 1 = One, LONG_MAX = All, n = a number; *numeric says which
static long kc_limit(CFDictionaryRef q, bool *numeric) {
    *numeric = false; CFTypeRef v = q ? CFDictionaryGetValue(q, CFSTR("m_Limit")) : NULL; if (!v) return 0;
    if (CFGetTypeID(v) == CFNumberGetTypeID()) { long n = 0; CFNumberGetValue(v, kCFNumberLongType, &n); *numeric = true; return n; }
    if (CFGetTypeID(v) == CFStringGetTypeID()) { if (CFEqual(v, CFSTR("m_LimitOne"))) return 1; if (CFEqual(v, CFSTR("m_LimitAll"))) return LONG_MAX; }
    return 0;
}
static OSStatus kc_copyMatching(id self, SEL _cmd, CFDictionaryRef query, CFTypeRef *result) {
    bool numeric = false; long n = kc_limit(query, &numeric);
    CFMutableDictionaryRef mq = NULL; CFDictionaryRef q = query; const char *note = NULL;
    if (numeric && n >= 1) {
        mq = CFDictionaryCreateMutableCopy(kCFAllocatorDefault, 0, query);
        if (mq) { CFDictionarySetValue(mq, CFSTR("m_Limit"), n == 1 ? CFSTR("m_LimitOne") : CFSTR("m_LimitAll")); q = mq; }
        atomic_fetch_add(&g_kc_limit_fixed, 1); note = n == 1 ? "limit 1 -> One" : "numeric limit -> All";
    }
    CFTypeRef tmp = NULL;
    OSStatus st = orig_kc_copy(self, _cmd, q, result ? &tmp : NULL);
    if (st == 0 && tmp && numeric && n > 1 && CFGetTypeID(tmp) == CFArrayGetTypeID() && CFArrayGetCount(tmp) > n) {
        CFMutableArrayRef cut = CFArrayCreateMutable(kCFAllocatorDefault, n, &kCFTypeArrayCallBacks);
        if (cut) { CFArrayAppendArray(cut, tmp, CFRangeMake(0, n)); CFRelease(tmp); tmp = cut; note = "numeric limit -> All, cut"; }
    }
    if (result) *result = tmp;
    kc_trace("copy", query, st, tmp, note);
    if (mq) CFRelease(mq);
    return st;
}
static OSStatus kc_add(id self, SEL _cmd, CFDictionaryRef attrs, CFTypeRef *result) {
    CFTypeRef cls = attrs ? CFDictionaryGetValue(attrs, CFSTR("class")) : NULL;
    if (cls && CFGetTypeID(cls) == CFStringGetTypeID() && CFEqual(cls, CFSTR("genp")) && orig_kc_copy) {
        // Apple: an item whose primary key exists is refused with errSecDuplicateItem. Probe with an existence check
        // (no r_* flag) on the primary attributes the caller supplied.
        CFMutableDictionaryRef probe = CFDictionaryCreateMutable(kCFAllocatorDefault, 4, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        int keys = 0;
        if (probe) {
            CFDictionarySetValue(probe, CFSTR("class"), cls);
            static const CFStringRef pk[] = { CFSTR("acct"), CFSTR("svce"), CFSTR("agrp") };
            for (size_t i = 0; i < sizeof pk / sizeof pk[0]; i++) { CFTypeRef v = CFDictionaryGetValue(attrs, pk[i]); if (v) { CFDictionarySetValue(probe, pk[i], v); keys++; } }
            OSStatus have = keys ? orig_kc_copy(self, g_sel_kc_copy, probe, NULL) : KC_errSecItemNotFound;
            CFRelease(probe);
            if (have == 0) { atomic_fetch_add(&g_kc_dup_rejected, 1); kc_trace("add", attrs, KC_errSecDuplicateItem, NULL, "exists -> errSecDuplicateItem"); return KC_errSecDuplicateItem; }
        }
    }
    OSStatus st = orig_kc_add(self, _cmd, attrs, result);
    kc_trace("add", attrs, st, NULL, NULL);
    return st;
}
static OSStatus kc_update(id self, SEL _cmd, CFDictionaryRef query, CFDictionaryRef upd) {
    OSStatus st = orig_kc_update(self, _cmd, query, upd); kc_trace("update", query, st, NULL, NULL); return st;
}
static OSStatus kc_delete(id self, SEL _cmd, CFDictionaryRef query) {
    OSStatus st = orig_kc_delete(self, _cmd, query); kc_trace("delete", query, st, NULL, NULL); return st;
}
static Class kc_class(void) {
    Class c = objc_getClass("_TtC9PlayTools12PlayKeychain"); if (c) return c;   // Swift's ObjC name for PlayTools.PlayKeychain
    // Fall back to a class-list scan only when PlayTools is actually loaded (the scan realizes every class in the
    // process; pointless on a real device, where there is no PlayTools).
    bool pt = false; for (uint32_t i = 0, n = _dyld_image_count(); i < n && !pt; i++) { const char *nm = _dyld_get_image_name(i); pt = nm && strstr(nm, "PlayTools.framework/") != NULL; }
    if (!pt) return NULL;
    int n = objc_getClassList(NULL, 0); if (n <= 0) return NULL;
    Class *list = (Class *)malloc(sizeof(Class) * (size_t)n); if (!list) return NULL;
    n = objc_getClassList(list, n);
    for (int i = 0; i < n && !c; i++) { const char *nm = class_getName(list[i]); size_t l = nm ? strlen(nm) : 0; if (l >= 12 && strcmp(nm + l - 12, "PlayKeychain") == 0) c = list[i]; }
    free(list); return c;
}
static bool kc_swizzle(Class c, const char *name, IMP repl, IMP *orig) {
    Method m = class_getClassMethod(c, sel_registerName(name)); if (!m) return false;
    *orig = method_setImplementation(m, repl); return *orig != NULL;
}
static void install_keychain_compat(void) {
    char marker[1200]; snprintf(marker, sizeof marker, "%s/no_kc_fix", bd2ml_base_dir());
    if (access(marker, F_OK) == 0) { LOG(COMPAT, "keychain: shim off ('no_kc_fix' marker)"); return; }
    Class c = kc_class(); if (!c) return;   // not running under PlayTools
    g_sel_kc_copy = sel_registerName("copyMatching:result:");
    bool ok = kc_swizzle(c, "copyMatching:result:", (IMP)kc_copyMatching, (IMP *)&orig_kc_copy)
           && kc_swizzle(c, "add:result:", (IMP)kc_add, (IMP *)&orig_kc_add);
    kc_swizzle(c, "update:attributesToUpdate:", (IMP)kc_update, (IMP *)&orig_kc_update);
    kc_swizzle(c, "delete:", (IMP)kc_delete, (IMP *)&orig_kc_delete);
    LOGL(ok ? 0 : 1, COMPAT, "keychain: shim %s on %s (numeric kSecMatchLimit -> One/All, duplicate SecItemAdd -> errSecDuplicateItem; the first 16 calls and every changed or failed one traced, at most %d)",
        ok ? "installed" : "NOT installed (methods missing)", class_getName(c), KC_TRACE_MAX);
}

// ---------------------------------------------------------------- window restoration stays off (PlayCover) ----
// After a crash, or when the game ended while it was in front, macOS arms its "quit unexpectedly while reopening
// windows" alert for the next launch. Under PlayCover the alert's window becomes the app's first scene, Unity makes
// its first screen surface on it with no size ("MTLTextureDescriptor has width of zero") and aborts, which arms the
// alert again: a crash at every launch. Two keys in the game's own preferences turn window restoration off for the
// game and end that. tools/bd2inject.py writes them at install, but they go with the file: PlayCover's "Clear
// Preferences" deletes it, and the loop is back at the next unclean end (2026-12-04). So the loader keeps them there
// itself. This runs from the constructor, before the application object exists, so AppKit already reads the new
// values at this very launch. Only when one is missing or wrong are they written, and that is said once.
#if TARGET_OS_MACCATALYST
static void keep_window_restoration_off(void) {
    bool playcover = false;   // only there: another host of this build keeps its own choice
    for (uint32_t i = 0, n = _dyld_image_count(); i < n && !playcover; i++) { const char *nm = _dyld_get_image_name(i); playcover = nm && strstr(nm, "PlayTools.framework/") != NULL; }
    if (!playcover) return;
    CFStringRef app = kCFPreferencesCurrentApplication;
    Boolean has_ignore = false, has_keeps = false;
    bool ignore = CFPreferencesGetAppBooleanValue(CFSTR("ApplePersistenceIgnoreState"), app, &has_ignore) && has_ignore;
    bool keeps = CFPreferencesGetAppBooleanValue(CFSTR("NSQuitAlwaysKeepsWindows"), app, &has_keeps) || !has_keeps;   // not set counts as not ours
    if (ignore && !keeps) return;
    CFPreferencesSetAppValue(CFSTR("ApplePersistenceIgnoreState"), kCFBooleanTrue, app);
    CFPreferencesSetAppValue(CFSTR("NSQuitAlwaysKeepsWindows"), kCFBooleanFalse, app);
    bool saved = CFPreferencesAppSynchronize(app);
    LOGL(saved ? 0 : 1, COMPAT, "window restoration: switched off for the game (its preferences did not say so: a new or cleared preferences file)%s",
         saved ? "" : "; not saved, so it holds for this launch only");
}
#endif

__attribute__((constructor)) static void bd2modloader_init(void) {
    bd2_log_rotate(2L << 20);   // keep one previous log (bd2modloader.log.1) once it passes 2 MiB
    bd2_log_session_header();
    log_previous_session();   // before this session writes memory.csv
#ifdef BD2_EXT
    ext_boot();
#endif
#if TARGET_OS_MACCATALYST
    keep_window_restoration_off();   // before AppKit decides whether to reopen windows
#endif
    // Start the Swift UI layer (ui/Sources/Entry.swift) when this build has one. It only registers the ui-ready
    // callback and scene observers here; windows are created later on the main thread. Looked up with dlsym so a
    // core-only build (./build.sh --core-only) links without it.
    void (*ui_boot)(void) = (void (*)(void))dlsym(RTLD_SELF, "bd2ui_bootstrap");
    if (ui_boot) ui_boot(); else LOG(BOOT, "no UI layer in this build (core only)");
    install_keychain_compat();   // PlayCover only
    install_memory_watch();
    {   // user agreement (API 20): until it is accepted the hooks hold every asset vanilla; the UI asks at its first chance
        char v[16] = ""; int ver = bd2_db_get("agreement", v, sizeof v) ? atoi(v) : 0;
        if (ver < BD2ML_AGREEMENT_VERSION) {
            bd2_lock(); bd2_state.agreement_pending = true; bd2_unlock();
            if (ver) LOG(BOOT, "user agreement: version %d accepted, version %d pending: mods are held until it is accepted", ver, BD2ML_AGREEMENT_VERSION);
            else LOG(BOOT, "user agreement: pending (first launch): mods are held until it is accepted");
        }
    }
    {   // Pause Mods (0.8.1): kept in manager.db until it is turned off; read here, before the first asset loads
        char v[8] = "";
        if (bd2_db_get("paused", v, sizeof v) && atoi(v) == 1) {
            bd2_lock(); bd2_state.paused = true; bd2_unlock();
            LOG(BOOT, "mods paused (Settings > Pause Mods): every asset stays vanilla until it is turned off");
        }
    }
    // 0.7.1: "Load Mods at Launch" is gone (owner: whoever wants the game without mods starts the original app). A
    // 'disabled' marker an earlier version left behind would otherwise keep mods off with no switch to undo it.
    if (unlink(bd2_disabled_path()) == 0) LOG(BOOT, "'disabled' marker of an earlier version removed: that setting no longer exists, mods load");
    _dyld_register_func_for_add_image(on_image_added);
}

// ---------------------------------------------------------------- character portraits / icons (manager UI) ----
// The Characters tab shows the game's own character art: the 256x256 upper-body portrait of the character cards
// (illust_inven_char<costume>_<n>.png, group IllustInventory_1, since 0.6.3) or the 128x128 round
// chibi head (icon_char<costume>_<n>.png, group CharIcon_1). Nothing is embedded in the loader: the UI asks for a
// texture by its Addressables file name (API 9, bd2ml_icon_request), and this section serves the queue from the canvas
// tick (main thread, both modes, plain il2cpp calls, no hooks): Addressables.LoadAssetAsync<Texture2D>(group + key)
// -- the generic instance made through reflection (MethodInfo.MakeGenericMethod) --
// then, once the operation reports Succeeded, the (ASTC, unreadable) texture is blitted into a temporary ARGB32 render
// texture, read back into an RGBA32 Texture2D, encoded with ImageConversion.EncodeToPNG and written to
// <Documents>/cache/icons/<key> (keyed by asset name: a new revision is a new file, portraits and heads never collide;
// the 0.6.0-0.6.2 files named <costume id>.png are deleted once); the UI's callback gets the key and the path (or
// NULL). One load is started and one readback done per frame; a throwing LoadAssetAsync (Addressables not ready) is
// retried a few times with a 2 s backoff. Keys that failed stay failed for the process (-1 to the UI). A full
// queue refuses the request (-1: the UI asks again when the row shows next) -- 0.6.1 dropped the oldest un-started one
// instead, and the UI then waited forever for a callback that never came (blank rows). A load that neither succeeds
// nor fails within ICON_TIMEOUT_S is given up (released, reported as failed).
// The operation is read through its fields (m_InternalOp, m_Status, <Result>k__BackingField), not the generic struct's
// getters: a fully shared `TObject get_Result()` cannot be invoked safely from here; the fields are plain references.
#define ICON_MAX 256
#define ICON_FAILED_MAX 512
#define ICON_TRIES 5
#define ICON_TIMEOUT_S 45.0
typedef struct { char key[96]; Il2CppObject *boxed; uint32_t h; uint8_t state; uint8_t tries; double next, started; } icon_req_t;   // state 0 queued, 1 loading
static struct {
    pthread_mutex_t mu;
    icon_req_t q[ICON_MAX]; int n;
    char failed[ICON_FAILED_MAX][96]; int nfailed;
    bd2ml_icon_fn fn; void *ctx;
    int resolved;   // 0 not yet, 1 ready, -1 unavailable in this process
    Il2CppClass *Addressables, *RenderTexture, *Graphics;
    const MethodInfo *Load, *GetTemporary4, *Blit2, *RT_get_active, *RT_set_active, *ReadPixels3, *EncodeToPNG, *ReleaseTemporary, *Destroy1;
    int done, fails;
} IC = { .mu = PTHREAD_MUTEX_INITIALIZER };
static atomic_bool g_tick_seen;   // the canvas tick runs in this process (the queue would never be served otherwise)

static double icon_now(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (double)ts.tv_sec + ts.tv_nsec / 1e9; }
static int icons_queued(void) { return IC.n; }   // unlocked peek for memory.csv
static bool icon_failed(const char *key) { for (int i = 0; i < IC.nfailed; i++) if (!strcmp(IC.failed[i], key)) return true; return false; }
static void icon_mark_failed(const char *key) { if (IC.nfailed < ICON_FAILED_MAX && !icon_failed(key)) { strlcpy(IC.failed[IC.nfailed], key, sizeof IC.failed[0]); IC.nfailed++; } }
// The Addressables address is "<group folder>/<file>". The UI passes the bare file name from the character row; the
// group comes from the name's shape. NULL = not a texture we serve.
static const char *icon_group(const char *key) {
    if (!strncmp(key, "illust_inven_char", 17)) return "IllustInventory_1/";
    if (!strncmp(key, "icon_char", 9)) return "CharIcon_1/";
    return NULL;
}

int bd2_icon_request(const char *key) {   // any thread
    if (!atomic_load(&g_resolved) || !atomic_load(&g_tick_seen)) return -1;
    if (!icon_group(key)) { static atomic_int warned; if (atomic_fetch_add(&warned, 1) < 4) LOGW(CHARS, "icons: refused key '%s' (not a portrait or head-icon file name)", key); return -1; }
    pthread_mutex_lock(&IC.mu);
    int rc = 0;
    if (IC.resolved < 0 || icon_failed(key)) rc = -1;
    else {
        int i; for (i = 0; i < IC.n; i++) if (!strcmp(IC.q[i].key, key)) break;
        if (i == IC.n) {
            if (IC.n >= ICON_MAX) rc = -1;   // full: refused, never dropped (a dropped key stays "pending" in the UI)
            if (rc == 0) { icon_req_t *r = &IC.q[IC.n++]; memset(r, 0, sizeof *r); strlcpy(r->key, key, sizeof r->key); }
        }
    }
    pthread_mutex_unlock(&IC.mu);
    return rc;
}
void bd2_icon_set_callback(bd2ml_icon_fn fn, void *ctx) { pthread_mutex_lock(&IC.mu); IC.fn = fn; IC.ctx = ctx; pthread_mutex_unlock(&IC.mu); }

// Exact-signature lookup that never falls back to another overload (find_method_sig would).
static const MethodInfo *icon_method_exact(Il2CppClass *k, const char *name, int argc, const char **types) {
    void *it = NULL; const MethodInfo *m;
    while ((m = il2cpp_class_get_methods(k, &it))) {
        if (strcmp(m->name, name) != 0 || (int)il2cpp_method_get_param_count(m) != argc) continue;
        bool ok = true;
        for (int i = 0; i < argc && ok; i++) { char *tn = il2cpp_type_get_name(il2cpp_method_get_param(m, i)); ok = tn && !strcmp(tn, types[i]); if (tn && il2cpp_free) il2cpp_free(tn); }
        if (ok) return m;
    }
    return NULL;
}
static bool icons_resolve(void) {   // main thread, once
    const Il2CppImage *addr = find_image("Unity.Addressables.dll"), *core = find_image("UnityEngine.CoreModule.dll"), *mscorlib = find_image("mscorlib.dll");
    if (!addr || !core || !mscorlib) { LOGW(CHARS, "icons: unavailable: assemblies missing (Unity.Addressables %s, UnityEngine.CoreModule %s, mscorlib %s)", addr ? "ok" : "MISSING", core ? "ok" : "MISSING", mscorlib ? "ok" : "MISSING"); return false; }
    if (!il2cpp_method_get_object || !il2cpp_method_get_from_reflection || !il2cpp_type_get_object || !il2cpp_class_get_type || !il2cpp_object_get_class || !il2cpp_free) {
        LOGW(CHARS, "icons: unavailable: the il2cpp reflection API is missing"); return false;
    }
    IC.Addressables = il2cpp_class_from_name(addr, "UnityEngine.AddressableAssets", "Addressables");
    IC.RenderTexture = il2cpp_class_from_name(core, "UnityEngine", "RenderTexture");
    IC.Graphics = il2cpp_class_from_name(core, "UnityEngine", "Graphics");
    Il2CppClass *TypeCls = il2cpp_class_from_name(mscorlib, "System", "Type");
    if (!IC.Addressables || !IC.RenderTexture || !IC.Graphics || !TypeCls) { LOGW(CHARS, "icons: unavailable: classes missing (Addressables=%p RenderTexture=%p Graphics=%p Type=%p)", IC.Addressables, IC.RenderTexture, IC.Graphics, TypeCls); return false; }
    // LoadAssetAsync<TObject>(object key) -> LoadAssetAsync<Texture2D>: reflection object of the definition, MakeGenericMethod(new[]{typeof(Texture2D)}), back to a MethodInfo
    const char *t_obj[] = { "System.Object" };
    const MethodInfo *def = icon_method_exact(IC.Addressables, "LoadAssetAsync", 1, t_obj);
    Il2CppObject *refl = def ? il2cpp_method_get_object(def, IC.Addressables) : NULL;
    Il2CppArray *targs = refl ? il2cpp_array_new(TypeCls, 1) : NULL;
    Il2CppObject *ttex = targs ? il2cpp_type_get_object(il2cpp_class_get_type(R.Texture2D)) : NULL;
    if (!ttex) { LOGW(CHARS, "icons: unavailable: Addressables.LoadAssetAsync(object) not found (definition %p, reflection %p)", def, refl); return false; }
    array_set(targs, 0, ttex);
    const MethodInfo *mk = obj_method(refl, "MakeGenericMethod", 1);
    void *ma[1] = { targs };
    Il2CppObject *inst = mk ? invoke(mk, refl, ma, "MethodInfo.MakeGenericMethod") : NULL;
    IC.Load = inst ? il2cpp_method_get_from_reflection(inst) : NULL;
    if (!IC.Load) { LOGW(CHARS, "icons: unavailable: MakeGenericMethod(LoadAssetAsync<Texture2D>) failed (%p, %p)", mk, inst); return false; }
    const char *t_gt[] = { "System.Int32", "System.Int32", "System.Int32", "UnityEngine.RenderTextureFormat" };
    IC.GetTemporary4 = icon_method_exact(IC.RenderTexture, "GetTemporary", 4, t_gt);
    const char *t_bl[] = { "UnityEngine.Texture", "UnityEngine.RenderTexture" };
    IC.Blit2 = icon_method_exact(IC.Graphics, "Blit", 2, t_bl);
    IC.RT_get_active = il2cpp_class_get_method_from_name(IC.RenderTexture, "get_active", 0);
    IC.RT_set_active = il2cpp_class_get_method_from_name(IC.RenderTexture, "set_active", 1);
    const char *t_rp[] = { "UnityEngine.Rect", "System.Int32", "System.Int32" };
    IC.ReadPixels3 = icon_method_exact(R.Texture2D, "ReadPixels", 3, t_rp);
    IC.EncodeToPNG = il2cpp_class_get_method_from_name(R.ImageConversion, "EncodeToPNG", 1);
    IC.ReleaseTemporary = il2cpp_class_get_method_from_name(IC.RenderTexture, "ReleaseTemporary", 1);
    IC.Destroy1 = il2cpp_class_get_method_from_name(R.Object, "Destroy", 1);
    if (!IC.GetTemporary4 || !IC.Blit2 || !IC.RT_get_active || !IC.RT_set_active || !IC.ReadPixels3 || !IC.EncodeToPNG || !IC.ReleaseTemporary || !IC.Destroy1) {
        LOGW(CHARS, "icons: unavailable: readback methods missing (GetTemporary=%p Blit=%p get_active=%p set_active=%p ReadPixels=%p EncodeToPNG=%p ReleaseTemporary=%p Destroy=%p)",
            IC.GetTemporary4, IC.Blit2, IC.RT_get_active, IC.RT_set_active, IC.ReadPixels3, IC.EncodeToPNG, IC.ReleaseTemporary, IC.Destroy1);
        return false;
    }
    LOG(CHARS, "icons: ready (Addressables.LoadAssetAsync<Texture2D> through reflection, render-texture readback)");
    // the 0.6.0-0.6.2 cache named files by costume id (<6 digits>.png, the round heads): gone, the cache is keyed by asset name now
    DIR *d = opendir(bd2_icon_cache_dir()); int removed = 0;
    if (d) {
        struct dirent *de;
        while ((de = readdir(d))) {
            const char *nm = de->d_name; size_t L = strlen(nm);
            if (L != 10 || strcmp(nm + 6, ".png")) continue;
            bool digits = true; for (int i = 0; i < 6; i++) if (!isdigit((unsigned char)nm[i])) digits = false;
            if (!digits) continue;
            char p[1400]; snprintf(p, sizeof p, "%s/%s", bd2_icon_cache_dir(), nm); if (unlink(p) == 0) removed++;
        }
        closedir(d);
    }
    if (removed) LOG(CHARS, "icons: %d file(s) of the old per-costume cache removed", removed);
    return true;
}
static Il2CppObject *icon_field_obj(Il2CppObject *o, const char *name) {   // reference-typed field of o (parents searched)
    FieldInfo *f = o ? il2cpp_class_get_field_from_name(il2cpp_object_get_class(o), name) : NULL;
    Il2CppObject *v = NULL; if (f) il2cpp_field_get_value(o, f, &v); return v;
}
static int32_t icon_field_i32(Il2CppObject *o, const char *name) {
    FieldInfo *f = o ? il2cpp_class_get_field_from_name(il2cpp_object_get_class(o), name) : NULL;
    int32_t v = 0; if (f) il2cpp_field_get_value(o, f, &v); return v;
}
static bool icon_start(icon_req_t *r) {   // false when LoadAssetAsync threw (not initialised yet): retried later
    char addr[160]; snprintf(addr, sizeof addr, "%s%s", icon_group(r->key), r->key);
    Il2CppString *key = il2cpp_string_new(addr); void *a[1] = { key };
    Il2CppObject *boxed = invoke(IC.Load, NULL, a, "Addressables.LoadAssetAsync<Texture2D>");   // boxed AsyncOperationHandle<Texture2D>
    if (!boxed) return false;
    r->boxed = boxed; r->h = il2cpp_gchandle_new(boxed, false); r->state = 1; r->started = icon_now();   // strong handle: the GC does not move objects, the raw pointer stays valid
    return true;
}
static void icon_release(Il2CppObject *op) {   // what Addressables.Release does with the handle's operation
    const MethodInfo *m = obj_method(op, "DecrementReferenceCount", 0);
    if (m) invoke(m, op, NULL, "AsyncOperationBase.DecrementReferenceCount");
}
static bool icon_write(const char *path, const unsigned char *data, size_t n) {
    char tmp[1200]; snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "wb"); if (!f) return false;
    bool ok = fwrite(data, 1, n, f) == n; ok = (fclose(f) == 0) && ok;
    if (ok && rename(tmp, path) != 0) ok = false;
    if (!ok) unlink(tmp);
    return ok;
}
static bool icon_readback(Il2CppObject *tex, const char *path) {   // GPU texture -> RGBA32 copy -> PNG file
    int32_t w = call_i32(tex, "get_width"), h = call_i32(tex, "get_height");
    if (w <= 0 || h <= 0 || w > 2048 || h > 2048) { LOGW(CHARS, "icons: a texture of %dx%d is not read back (outside 1..2048)", w, h); return false; }
    int32_t depth = 0, rtf = 0 /* RenderTextureFormat.ARGB32 */; void *ga[4] = { &w, &h, &depth, &rtf };
    Il2CppObject *rt = invoke(IC.GetTemporary4, NULL, ga, "RenderTexture.GetTemporary"); if (!rt) return false;
    Il2CppObject *prev = invoke(IC.RT_get_active, NULL, NULL, "RenderTexture.get_active");
    void *ba[2] = { tex, rt }; invoke(IC.Blit2, NULL, ba, "Graphics.Blit");
    void *sa[1] = { rt }; invoke(IC.RT_set_active, NULL, sa, "RenderTexture.set_active");
    int32_t fmt = 4 /* TextureFormat.RGBA32 */; bool mip = false; void *ca[4] = { &w, &h, &fmt, &mip };
    Il2CppObject *t2 = new_object(R.Texture2D, R.Texture2D_ctor4, ca, "Texture2D(int,int,RGBA32,false)");
    Il2CppArray *png = NULL;
    if (t2) {
        struct { float x, y, w, h; } rect = { 0, 0, (float)w, (float)h }; int32_t zero = 0; void *ra[3] = { &rect, &zero, &zero };
        invoke(IC.ReadPixels3, t2, ra, "Texture2D.ReadPixels");
        void *ea[1] = { t2 }; png = (Il2CppArray *)invoke(IC.EncodeToPNG, NULL, ea, "ImageConversion.EncodeToPNG");
    }
    void *pa[1] = { prev }; invoke(IC.RT_set_active, NULL, pa, "RenderTexture.set_active(previous)");
    void *la[1] = { rt }; invoke(IC.ReleaseTemporary, NULL, la, "RenderTexture.ReleaseTemporary");
    if (t2) { void *da[1] = { t2 }; invoke(IC.Destroy1, NULL, da, "Object.Destroy(Texture2D)"); }
    if (!png || !png->max_length) return false;
    return icon_write(path, (const unsigned char *)ARRAY_DATA(png), (size_t)png->max_length);
}
static void icons_tick(void) {   // main thread, every frame (both modes): start one load, finish one readback
    atomic_store(&g_tick_seen, true);
    if (!IC.n) return;   // unlocked peek: a request made right now is served next frame
    struct { char key[96]; char path[1200]; bool ok; } done[8]; int ndone = 0;
    pthread_mutex_lock(&IC.mu);
    if (IC.resolved == 0) IC.resolved = icons_resolve() ? 1 : -1;
    double now = icon_now(); int started = 0, read = 0;
    for (int i = 0; i < IC.n && ndone < 8;) {
        icon_req_t *r = &IC.q[i];
        bool remove = false, ok = false; char path[1200]; path[0] = 0;
        if (IC.resolved < 0) remove = true;
        else if (r->state == 0) {
            if (started >= 1 || now < r->next) { i++; continue; }
            started++;
            if (!icon_start(r)) { r->tries++; r->next = now + 2.0; if (r->tries >= ICON_TRIES) remove = true; }
        } else {
            Il2CppObject *op = icon_field_obj(r->boxed, "m_InternalOp");
            int32_t st = op ? icon_field_i32(op, "m_Status") : 2;   // AsyncOperationStatus: 0 none/running, 1 Succeeded, 2 Failed
            if (st == 1 && read >= 1) { i++; continue; }           // one readback per frame
            if (st == 1) {
                read++;
                bd2_icon_cache_path(r->key, path, sizeof path);
                Il2CppObject *tex = icon_field_obj(op, "<Result>k__BackingField");
                ok = tex && icon_readback(tex, path);
                if (!ok) LOGW(CHARS, "icons: %s: readback failed", r->key);
                icon_release(op); remove = true;
            } else if (st == 2 || !op) { if (op) icon_release(op); remove = true; }
            else if (now - r->started > ICON_TIMEOUT_S) { LOGW(CHARS, "icons: %s: still loading after %.0f s; given up", r->key, now - r->started); icon_release(op); remove = true; }
        }
        if (!remove) { i++; continue; }
        if (r->h) handle_free(r->h);
        if (!ok) { icon_mark_failed(r->key); IC.fails++; if (IC.fails <= 8) LOG(CHARS, "icons: %s: no texture", r->key); }
        else { IC.done++; if (IC.done == 1 || IC.done % 50 == 0) LOG(CHARS, "icons: %d cached, %d failed; footprint %.0f MiB", IC.done, IC.fails, mem_footprint_mb()); }
        strlcpy(done[ndone].key, r->key, sizeof done[ndone].key); strlcpy(done[ndone].path, path, sizeof done[ndone].path); done[ndone].ok = ok; ndone++;
        IC.q[i] = IC.q[--IC.n];   // swap-remove; the moved entry is looked at next
    }
    bd2ml_icon_fn fn = IC.fn; void *ctx = IC.ctx;
    pthread_mutex_unlock(&IC.mu);
    for (int k = 0; k < ndone; k++) if (fn) fn(done[k].key, done[k].ok ? done[k].path : NULL, ctx);   // outside the lock: the UI may request more
}

// ---------------------------------------------------------------- character data for the manager (API 7) ----
// Builds the Characters tab's data (manager.db tables characters + character_dating since 0.6.14; cache/characters.json
// before) from the running game (user decision: no shipped data when the game has it). Two sources:
//   1. the Addressables catalog on disk (Documents/com.unity.addressables/catalog_alpha.json, scanned on a
//      background thread without the engine): every costume id with a standing illust, a cutscene, a head-icon file
//      and a card portrait, by file name -- the costumes a mod can target;
//   2. the game's tables, read on the canvas tick once the table caches are up and stable (the lobby is the
//      fallback, see chr_probe_tick): costume and character rows, names in the five languages, the dating ids, and the
//      game's text getter (current language only) as a fallback.
// Field reads go by name through il2cpp field offsets; nothing assumes a layout. A raw-row file (cache/game_rows.json)
// is written for checking the mapping. A build is a few hundred table lookups spread
// over frames (CHR_PER_FRAME per frame); meta characters_source (game version, build, catalog hash, loader version)
// says which game the rows came from, so a game update or a new loader rebuilds once.
#define CHR_PER_FRAME 8
#define CHR_NAME 96
typedef struct { uint32_t id; bool standing, cutscene; char icon[40], portrait[48]; } catc_t;   // icon = round head file, portrait = card art file
typedef struct {
    uint32_t id; bool standing, cutscene; char icon[40], portrait[48];
    bool have_costume, have_char, name_from_table, chname_from_table, pack_row, prestige;   // pack_row: a story-chapter character (left out, see below); prestige: a prestige skin of `costume`
    int32_t prestige_name_tid;
    int32_t art_of;   // the costume whose design row names this art, when that is not the id itself (0: the id is the costume's own)
    int32_t name_tid, pack, unique_char, char_id, char_name_tid, element, grade, char_type, dating_id;
    char cname[5][CHR_NAME], chname[5][CHR_NAME];   // NameTextTable column order: text (kr), textEn, textJp, textTw, textCn
    char cname_cur[CHR_NAME], chname_cur[CHR_NAME]; int8_t cur_src;   // the game's own getter (current language), index of the candidate that answered
} chrow_t;
typedef struct { int32_t id; Il2CppObject *row; } tidx_t;
static const char *const CHR_LANG[5] = { "kr", "en", "jp", "tw", "cn" };
static const char *const CHR_ELEM[5] = { "water", "fire", "wind", "light", "dark" };   // CharTable element_ 0 .. 4
static struct {
    pthread_mutex_t mu;
    int state;            // 0 idle, 1 catalog scan running, 2 engine build pending/running, 3 done, -1 unavailable
    bool auto_tried, lang_tried, early; char lang_code[4];   // 0.6.14: the game's language ("kr"/"en"/...); early = the tables looked loaded before the lobby
    catc_t *cat; int ncat; char cat_hash[48];
    chrow_t *rows; int nrows, next;
    bool resolved, tables_loaded, lt_tried;
    const MethodInfo *CostumeById, *CharByUnique, *TableListDef, *Text2[4], *CurLang; int ntext2;
    Il2CppClass *CT, *ChT, *NT, *LT, *PST, *LST;   // PST: PrestigeSkinTable; LST: LobbySettingItemTable (lobby setting rows: illustration name + costume)
    Il2CppObject *pslist, *lslist; uint32_t h_pslist, h_lslist;
    size_t o_ps_id, o_ps_costume, o_ps_name, o_ps_design, o_ps_type, o_ls_id, o_ls_costume, o_ls_skin, o_ls_inter, o_ls_res, o_ls_type;
    const MethodInfo *LobbyItems;   // RawDataManager.GetLobbySettingItemTableList()
    struct { int32_t design, costume, name_tid, id, type; } prestige[32]; int nprestige;   // skins (PrestigeSkinTable): design id (the catalog's char<design>), base costume, skin name, skinType_ (0 a prestige skin, 1 a special skin; -1 unknown)
    struct { int32_t no, costume, item, skin; } dating2[64]; int ndating2;   // illust_dating<no> → costume (a prestige skin's design id for skins), from the lobby item
    struct { int32_t no, item, skin; } dating_orphan[64]; int ndating_orphan;   // lobby items naming an illustration with no costume to tie it to
    Il2CppObject *clist, *chlist, *nlist, *llist, *dlist; uint32_t h_clist, h_chlist, h_nlist, h_llist, h_dlist;
    tidx_t *nidx, *lidx, *cidx; int nn, nl, nc;   // cidx (0.6.14): CostumeTable by id_, the exact row (the helper answers another row for pack costumes)
    int other_rows, pack_rows; char other_ids[200], pack_ids[200];   // ids the helper answered with another id_; pack costumes left out
    // CostumeDesignTable: which costume an art id belongs to (the game names some costumes' art by another id)
    Il2CppClass *CDT; size_t o_cd_id, o_cd_costume, o_cd_art[4]; int n_cd_art; Il2CppObject *cdlist; uint32_t h_cdlist;
    struct chr_art { uint32_t art; int32_t costume, design; int field; Il2CppObject *row; } *arts; int narts, arts_cap, art_rows; char art_ids[500];
    size_t o_ct_id, o_ct_ntid, o_ct_unique, o_ct_pack, o_ch_id, o_ch_ntid, o_ch_elem, o_ch_grade, o_ch_type, o_ch_unique, o_nt_id, o_nt_text[5], o_lt_id, o_lt_text[5];
    struct { int32_t id, costume, group; } dating[96]; int ndating;   // DatingCostumeTable rows: id_, costumeId_, episodeGroupId_ (neither is the illustration number)
    int cur_lang;
    bd2ml_characters_fn fn; void *ctx;
} CH = { .mu = PTHREAD_MUTEX_INITIALIZER };

static void il2str_utf8(Il2CppString *s, char *out, size_t cap) {   // UTF-16 -> UTF-8 (surrogate pairs included), truncating
    size_t n = 0; if (!s || !cap) { if (cap) out[0] = 0; return; }
    int32_t len = il2cpp_string_length(s); const uint16_t *c = il2cpp_string_chars(s);
    for (int32_t i = 0; i < len; i++) {
        uint32_t cp = c[i];
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < len && c[i + 1] >= 0xDC00 && c[i + 1] <= 0xDFFF) { cp = 0x10000 + ((cp - 0xD800) << 10) + (c[i + 1] - 0xDC00); i++; }
        char u[4]; int k = 0;
        if (cp < 0x80) u[k++] = (char)cp;
        else if (cp < 0x800) { u[k++] = (char)(0xC0 | (cp >> 6)); u[k++] = (char)(0x80 | (cp & 0x3F)); }
        else if (cp < 0x10000) { u[k++] = (char)(0xE0 | (cp >> 12)); u[k++] = (char)(0x80 | ((cp >> 6) & 0x3F)); u[k++] = (char)(0x80 | (cp & 0x3F)); }
        else { u[k++] = (char)(0xF0 | (cp >> 18)); u[k++] = (char)(0x80 | ((cp >> 12) & 0x3F)); u[k++] = (char)(0x80 | ((cp >> 6) & 0x3F)); u[k++] = (char)(0x80 | (cp & 0x3F)); }
        if (n + (size_t)k + 1 > cap) break;
        memcpy(out + n, u, (size_t)k); n += (size_t)k;
    }
    out[n] = 0;
}
#define RD_I32(o, off) (*(int32_t *)((char *)(o) + (off)))
#define RD_OBJ(o, off) (*(Il2CppObject **)((char *)(o) + (off)))

// ---- small JSON writer ----
typedef struct { char *p; size_t n, cap; bool oom; } jb_t;
static void jb_put(jb_t *b, const char *s, size_t n) {
    if (b->oom) return;
    if (b->n + n + 1 > b->cap) { size_t c = b->cap ? b->cap * 2 : 65536; while (c < b->n + n + 1) c *= 2; char *q = realloc(b->p, c); if (!q) { b->oom = true; return; } b->p = q; b->cap = c; }
    memcpy(b->p + b->n, s, n); b->n += n; b->p[b->n] = 0;
}
static void jb_s(jb_t *b, const char *s) { jb_put(b, s, strlen(s)); }
static void jb_str(jb_t *b, const char *s) {   // quoted + escaped
    jb_put(b, "\"", 1);
    for (const unsigned char *c = (const unsigned char *)(s ? s : ""); *c; c++) {
        char e[8];
        switch (*c) {
            case '"': jb_put(b, "\\\"", 2); break; case '\\': jb_put(b, "\\\\", 2); break;
            case '\n': jb_put(b, "\\n", 2); break; case '\r': jb_put(b, "\\r", 2); break; case '\t': jb_put(b, "\\t", 2); break;
            default: if (*c < 0x20) { snprintf(e, sizeof e, "\\u%04x", *c); jb_s(b, e); } else jb_put(b, (const char *)c, 1);
        }
    }
    jb_put(b, "\"", 1);
}
static void jb_fmt(jb_t *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void jb_fmt(jb_t *b, const char *fmt, ...) { char t[512]; va_list ap; va_start(ap, fmt); int n = vsnprintf(t, sizeof t, fmt, ap); va_end(ap); if (n > 0) jb_put(b, t, (size_t)n < sizeof t ? (size_t)n : sizeof t - 1); }
static bool jb_write(jb_t *b, const char *path) {
    if (b->oom || !b->p) return false;
    char tmp[1300]; snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "wb"); if (!f) return false;
    bool ok = fwrite(b->p, 1, b->n, f) == b->n; ok = (fclose(f) == 0) && ok;
    if (ok && rename(tmp, path) != 0) ok = false;
    if (!ok) unlink(tmp);
    return ok;
}

// ---- catalog scan (background thread; file only) ----
static catc_t *chr_cat_entry(catc_t **arr, int *n, int *cap, uint32_t id) {
    for (int i = 0; i < *n; i++) if ((*arr)[i].id == id) return &(*arr)[i];
    if (*n >= *cap) { int c = *cap ? *cap * 2 : 512; catc_t *q = realloc(*arr, (size_t)c * sizeof **arr); if (!q) return NULL; *arr = q; *cap = c; }
    catc_t *e = &(*arr)[(*n)++]; memset(e, 0, sizeof *e); e->id = id; return e;
}
static bool chr_digits6(const unsigned char *p, const unsigned char *end, uint32_t *id) {
    if (end - p < 6) return false;
    uint32_t v = 0; for (int i = 0; i < 6; i++) { if (!isdigit(p[i])) return false; v = v * 10 + (uint32_t)(p[i] - '0'); }
    *id = v; return true;
}
static int chr_cat_scan(catc_t **out, int *n_out) {   // -1 when the catalog cannot be read
    char path[1300]; snprintf(path, sizeof path, "%s/com.unity.addressables/catalog_alpha.json", bd2ml_base_dir());
    FILE *f = fopen(path, "rb"); if (!f) return -1;
    enum { CHUNK = 1 << 20, OVER = 64 };
    unsigned char *buf = malloc(CHUNK + OVER); if (!buf) { fclose(f); return -1; }
    catc_t *arr = NULL; int n = 0, cap = 0; size_t keep = 0; bool more = true;
    while (more) {
        size_t got = fread(buf + keep, 1, CHUNK, f); size_t len = keep + got; more = got == CHUNK;
        if (!len) break;
        size_t lim = more && len > OVER ? len - OVER : len;   // a token can start up to OVER bytes before the end: next round sees it
        const unsigned char *end = buf + len;
        for (const unsigned char *p = buf; p < buf + lim; p++) {
            if (*p != 'i' && *p != 'c') continue;
            bool word_start = p == buf || !(isalnum(p[-1]) || p[-1] == '_');
            uint32_t id;
            if (*p == 'i' && word_start && end - p > 16 && !memcmp(p, "illust_char", 11) && chr_digits6(p + 11, end, &id) && p[17] == '_') {
                const unsigned char *q = p + 18; while (q < end && isdigit(*q)) q++;
                if (end - q >= 7 && !memcmp(q, ".prefab", 7)) { catc_t *e = chr_cat_entry(&arr, &n, &cap, id); if (e) e->standing = true; }
            } else if (*p == 'i' && word_start && end - p > 22 && !memcmp(p, "illust_inven_char", 17) && chr_digits6(p + 17, end, &id) && p[23] == '_') {
                const unsigned char *q = p + 24; while (q < end && isdigit(*q)) q++;
                if (end - q >= 4 && !memcmp(q, ".png", 4) && (size_t)(q + 4 - p) < sizeof ((catc_t *)0)->portrait) {
                    catc_t *e = chr_cat_entry(&arr, &n, &cap, id);
                    if (e && !e->portrait[0]) { memcpy(e->portrait, p, (size_t)(q + 4 - p)); e->portrait[q + 4 - p] = 0; }
                }
            } else if (*p == 'i' && word_start && end - p > 14 && !memcmp(p, "icon_char", 9) && chr_digits6(p + 9, end, &id) && p[15] == '_') {
                const unsigned char *q = p + 16; while (q < end && isdigit(*q)) q++;
                if (end - q >= 4 && !memcmp(q, ".png", 4) && (size_t)(q + 4 - p) < sizeof ((catc_t *)0)->icon) {
                    catc_t *e = chr_cat_entry(&arr, &n, &cap, id);
                    if (e && !e->icon[0]) { memcpy(e->icon, p, (size_t)(q + 4 - p)); e->icon[q + 4 - p] = 0; }
                }
            } else if (*p == 'c' && word_start && end - p > 19 && !memcmp(p, "cutscene_char", 13) && chr_digits6(p + 13, end, &id) && (p[19] == '/' || p[19] == '.' || p[19] == '_')) {
                catc_t *e = chr_cat_entry(&arr, &n, &cap, id); if (e) e->cutscene = true;
            }
        }
        if (more) { keep = len - lim; memmove(buf, buf + lim, keep); } else keep = 0;
    }
    fclose(f); free(buf);
    // keep only costumes with Spine art (an icon alone is an NPC / enemy portrait)
    int w = 0; for (int i = 0; i < n; i++) if (arr[i].standing || arr[i].cutscene) arr[w++] = arr[i];
    *out = arr; *n_out = w;
    return w;
}
static void chr_read_hash(char *out, size_t cap) {
    char path[1300]; snprintf(path, sizeof path, "%s/com.unity.addressables/catalog_alpha.hash", bd2ml_base_dir());
    out[0] = 0; FILE *f = fopen(path, "rb"); if (!f) return;
    size_t n = fread(out, 1, cap - 1, f); fclose(f); out[n] = 0;
    for (size_t i = 0; i < n; i++) if (!isalnum((unsigned char)out[i])) { out[i] = 0; break; }
}
static void chr_cache_path(char *out, size_t cap, const char *name) { snprintf(out, cap, "%s/cache/%s", bd2ml_base_dir(), name); }
#define CHR_DATA_REV "13"   // bumped when the rows' meaning changes (2: exact CostumeTable rows, pack costumes left out, dating by episode group; 10 / 11: a skin names its costume and its kind; 12: art under another id than its costume's is listed, by the design table; 13: so is an art whose only costume is a 1xxxxx row the common tables name), so the same loader version rebuilds once
static void chr_source_string(char *out, size_t cap, const char *hash) { snprintf(out, cap, "%s|%s|%s|%s.%s", bd2_game_version(), bd2_game_build(), hash, BD2ML_LOADER_VERSION, CHR_DATA_REV); }
static bool chr_cache_current(void) {   // manager.db holds rows built from this game version and this catalog (a new loader rebuilds once)
    char have[200] = ""; if (!bd2_db_meta_get("characters_source", have, sizeof have) || !have[0]) return false;
    char hash[48]; chr_read_hash(hash, sizeof hash); if (!hash[0]) return false;
    char want[200]; chr_source_string(want, sizeof want, hash);
    return strcmp(have, want) == 0;
}
static void chr_cat_done_main(void *unused) {   // main thread: the scan finished, the engine phase may start
    (void)unused;
    pthread_mutex_lock(&CH.mu);
    if (CH.state == 1) {
        free(CH.rows); CH.rows = NULL; CH.nrows = CH.next = 0;
        if (CH.ncat > 0) CH.rows = calloc((size_t)CH.ncat, sizeof *CH.rows);
        if (CH.rows) {
            for (int i = 0; i < CH.ncat; i++) { chrow_t *r = &CH.rows[i]; r->id = CH.cat[i].id; r->standing = CH.cat[i].standing; r->cutscene = CH.cat[i].cutscene; memcpy(r->icon, CH.cat[i].icon, sizeof r->icon); memcpy(r->portrait, CH.cat[i].portrait, sizeof r->portrait); r->cur_src = -1; }
            CH.nrows = CH.ncat; CH.state = 2; CH.resolved = CH.tables_loaded = false;
            LOG(CHARS, "catalog: %d costume(s) with Spine art (hash %.8s); the game's tables are read once their caches are up (the title screen)", CH.ncat, CH.cat_hash);
        } else CH.state = -1;
    }
    bd2ml_characters_fn fn = CH.state < 0 ? CH.fn : NULL; void *ctx = CH.ctx;
    pthread_mutex_unlock(&CH.mu);
    if (fn) fn(false, ctx);
}
static void chr_cat_worker(void *unused) {   // background queue
    (void)unused;
    catc_t *arr = NULL; int n = 0; char hash[48]; chr_read_hash(hash, sizeof hash);
    int rc = chr_cat_scan(&arr, &n);
    pthread_mutex_lock(&CH.mu);
    free(CH.cat); CH.cat = arr; CH.ncat = rc < 0 ? 0 : n; snprintf(CH.cat_hash, sizeof CH.cat_hash, "%s", hash);
    if (rc < 0) { LOGW(CHARS, "catalog: not readable (Documents/com.unity.addressables/catalog_alpha.json)"); CH.state = -1; }
    pthread_mutex_unlock(&CH.mu);
    dispatch_async_f(dispatch_get_main_queue(), NULL, chr_cat_done_main);
}
int bd2_characters_refresh(bool force) {   // any thread
    if (!atomic_load(&g_resolved) || !atomic_load(&g_tick_seen)) return -1;
    if (!force && chr_cache_current()) return 1;
    pthread_mutex_lock(&CH.mu);
    int rc = 0;
    if (CH.state == 1 || CH.state == 2) rc = 0;
    else { CH.state = 1; dispatch_async_f(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), NULL, chr_cat_worker); }
    pthread_mutex_unlock(&CH.mu);
    return rc;
}
void bd2_characters_set_callback(bd2ml_characters_fn fn, void *ctx) { pthread_mutex_lock(&CH.mu); CH.fn = fn; CH.ctx = ctx; pthread_mutex_unlock(&CH.mu); }

// ---- engine phase (main thread, canvas tick) ----
static const MethodInfo *inflate_generic(const MethodInfo *def, Il2CppClass *owner, Il2CppClass *targ, const char *what) {   // def<T> with T = targ, through reflection
    if (!def || !targ || !il2cpp_method_get_object || !il2cpp_method_get_from_reflection || !il2cpp_type_get_object || !il2cpp_class_get_type) return NULL;
    const Il2CppImage *mscorlib = find_image("mscorlib.dll"); Il2CppClass *TypeCls = mscorlib ? il2cpp_class_from_name(mscorlib, "System", "Type") : NULL;
    Il2CppObject *refl = TypeCls ? il2cpp_method_get_object(def, owner) : NULL;
    Il2CppArray *targs = refl ? il2cpp_array_new(TypeCls, 1) : NULL;
    Il2CppObject *t = targs ? il2cpp_type_get_object(il2cpp_class_get_type(targ)) : NULL;
    if (!t) { LOGW(CHARS, "%s: reflection objects unavailable", what); return NULL; }
    array_set(targs, 0, t);
    const MethodInfo *mk = obj_method(refl, "MakeGenericMethod", 1); void *a[1] = { targs };
    Il2CppObject *inst = mk ? invoke(mk, refl, a, "MethodInfo.MakeGenericMethod") : NULL;
    const MethodInfo *m = inst ? il2cpp_method_get_from_reflection(inst) : NULL;
    if (!m) LOGW(CHARS, "%s: MakeGenericMethod failed", what);
    return m;
}
static size_t chr_off(Il2CppClass *k, const char *name, const char *what) { size_t o = field_off(k, name); if (!o) LOGW(CHARS, "resolve: field %s.%s not found", what, name); return o; }
// The game's text helper: the static class with a `static Define_LanguageType f()` (the current game language) and
// several public `static string f(int pack, int id)` getters. Only the language getter is called: a text getter throws
// for an id its table lacks, and the game shows that exception in a popup -- names come from the tables.
static void chr_resolve_lang(const Il2CppImage *game) {
    if (CH.CurLang) return;
    CH.ntext2 = 0;
    if (!game || !il2cpp_image_get_class_count || !il2cpp_image_get_class || !il2cpp_method_get_return_type || !il2cpp_method_get_flags) return;
    size_t n = il2cpp_image_get_class_count(game);
    for (size_t i = 0; i < n && !CH.CurLang; i++) {
        Il2CppClass *k = (Il2CppClass *)il2cpp_image_get_class(game, i); if (!k) continue;
        void *it = NULL; const MethodInfo *m; const MethodInfo *lang = NULL; const MethodInfo *cand[4]; int nc = 0;
        while ((m = il2cpp_class_get_methods(k, &it))) {
            uint32_t ifl = 0, mfl = il2cpp_method_get_flags(m, &ifl); if (!(mfl & 0x10)) continue;
            uint32_t pc = il2cpp_method_get_param_count(m);
            char *rn = il2cpp_type_get_name(il2cpp_method_get_return_type(m)); if (!rn) continue;
            const char *rs = strrchr(rn, '.') ? strrchr(rn, '.') + 1 : rn;   // the enum is Proto.Net.Define_LanguageType
            if (pc == 0 && !strcmp(rs, "Define_LanguageType")) lang = m;
            else if ((mfl & 0x7) == 0x6 && pc == 2 && !strcmp(rn, "System.String") && nc < 4) {   // public (int pack, int id) getters
                char *p0 = il2cpp_type_get_name(il2cpp_method_get_param(m, 0)), *p1 = il2cpp_type_get_name(il2cpp_method_get_param(m, 1));
                if (p0 && p1 && !strcmp(p0, "System.Int32") && !strcmp(p1, "System.Int32")) cand[nc++] = m;
                if (p0 && il2cpp_free) il2cpp_free(p0); if (p1 && il2cpp_free) il2cpp_free(p1);
            }
            if (il2cpp_free) il2cpp_free(rn);
        }
        if (lang && nc >= 3) { CH.CurLang = lang; for (int c = 0; c < nc; c++) CH.Text2[c] = cand[c]; CH.ntext2 = nc; }
    }
}
// Main thread, once per launch at the lobby (0.6.14): the game's language code for the manager's automatic language,
// remembered in manager.db (meta game_language) so the next launch knows it before the lobby.
static void chr_lang_refresh(void) {
    chr_resolve_lang(find_image("Assembly-CSharp.dll"));
    if (!CH.CurLang) { LOGW(CHARS, "language: the game's language getter was not found; the manager keeps its own setting"); return; }
    int l = unbox_i32(invoke(CH.CurLang, NULL, NULL, "text helper: current language"));
    if (l < 1 || l > 5) { LOGW(CHARS, "language: the game reports %d, not one of the five known; left unknown", l); return; }
    char code[4]; snprintf(code, sizeof code, "%s", CHR_LANG[l - 1]);
    char old[8] = ""; bd2_db_meta_get("game_language", old, sizeof old);
    pthread_mutex_lock(&CH.mu); snprintf(CH.lang_code, sizeof CH.lang_code, "%s", code); pthread_mutex_unlock(&CH.mu);
    if (strcmp(old, code) != 0) { bd2_db_meta_set("game_language", code); LOG(CHARS, "language: the game's is %s (id %d)%s", code, l, old[0] ? " (changed)" : ""); }
}
const char *bd2_game_language(void) {   // [any thread] "" until known
    static char out[8];
    pthread_mutex_lock(&CH.mu); snprintf(out, sizeof out, "%s", CH.lang_code); pthread_mutex_unlock(&CH.mu);
    if (!out[0]) { if (!bd2_db_meta_get("game_language", out, sizeof out)) out[0] = 0; }
    return out;
}
static bool chr_resolve(void) {
    const Il2CppImage *game = find_image("Assembly-CSharp.dll");
    if (!game || !D.RDM || !il2cpp_field_get_name || !il2cpp_class_get_fields || !il2cpp_field_get_type || !il2cpp_field_get_flags || !il2cpp_object_get_class) { LOGW(CHARS, "resolve: engine pieces missing (game=%p RDM=%p)", game, D.RDM); return false; }
    CH.CT = il2cpp_class_from_name(game, "Proto.Design.common", "CostumeTable");
    CH.ChT = il2cpp_class_from_name(game, "Proto.Design.common", "CharTable");
    CH.NT = il2cpp_class_from_name(game, "Proto.Design.common", "NameTextTable");
    CH.LT = il2cpp_class_from_name(game, "Proto.Design.common", "LocalTextTable");
    if (!CH.CT || !CH.ChT || !CH.NT || !CH.LT) { LOGW(CHARS, "resolve: table classes missing (CostumeTable=%p CharTable=%p NameTextTable=%p LocalTextTable=%p)", CH.CT, CH.ChT, CH.NT, CH.LT); return false; }
    CH.LST = il2cpp_class_from_name(game, "Proto.Design.common", "LobbySettingItemTable");
    CH.o_ls_id = CH.LST ? field_off(CH.LST, "id_") : 0; CH.o_ls_costume = CH.LST ? field_off(CH.LST, "costumeId_") : 0; CH.o_ls_skin = CH.LST ? field_off(CH.LST, "prestigeSkinId_") : 0;
    CH.o_ls_inter = CH.LST ? field_off(CH.LST, "interactionId_") : 0; CH.o_ls_res = CH.LST ? field_off(CH.LST, "interactionResourceName_") : 0; CH.o_ls_type = CH.LST ? field_off(CH.LST, "type_") : 0;
    CH.LobbyItems = il2cpp_class_get_method_from_name(D.RDM, "GetLobbySettingItemTableList", 0);
    CH.PST = il2cpp_class_from_name(game, "Proto.Design.common", "PrestigeSkinTable");
    CH.o_ps_id = CH.PST ? field_off(CH.PST, "id_") : 0; CH.o_ps_costume = CH.PST ? field_off(CH.PST, "costumeId_") : 0;
    CH.o_ps_name = CH.PST ? field_off(CH.PST, "skinNameTextId_") : 0; CH.o_ps_design = CH.PST ? field_off(CH.PST, "transformationCostumeDesignId_") : 0; CH.o_ps_type = CH.PST ? field_off(CH.PST, "skinType_") : 0;
    // CostumeDesignTable (optional): a design row names its art and its costume. In field order of trust: the
    // standing art first.
    CH.CDT = il2cpp_class_from_name(game, "Proto.Design.common", "CostumeDesignTable"); CH.n_cd_art = 0;
    CH.o_cd_id = CH.CDT ? field_off(CH.CDT, "id_") : 0; CH.o_cd_costume = CH.CDT ? field_off(CH.CDT, "costumeId_") : 0;
    { static const char *const art_fields[4] = { "illustName_", "skillIllustName_", "skillTimelineName_", "lobbyCutscene_" };
      for (int i = 0; CH.CDT && i < 4; i++) { size_t o = field_off(CH.CDT, art_fields[i]); if (o) CH.o_cd_art[CH.n_cd_art++] = o; } }
    Il2CppClass *owner = NULL;
    CH.CostumeById = find_static_method_by_sig(game, "Proto.Design.common.CostumeTable", "System.Int32", &owner);
    CH.CharByUnique = il2cpp_class_get_method_from_name(D.RDM, "GetCharTableByBaseUniqueChar", 1);
    CH.TableListDef = il2cpp_class_get_method_from_name(D.RDM, "GetTableList", 1);
    if (!CH.CostumeById || !CH.CharByUnique || !CH.TableListDef) { LOGW(CHARS, "resolve: methods missing (CostumeTable by id=%p, GetCharTableByBaseUniqueChar=%p, GetTableList=%p)", CH.CostumeById, CH.CharByUnique, CH.TableListDef); return false; }
    CH.o_ct_id = chr_off(CH.CT, "id_", "CostumeTable"); CH.o_ct_ntid = chr_off(CH.CT, "costumeNameTextId_", "CostumeTable");
    CH.o_ct_unique = chr_off(CH.CT, "useUniqueCharId_", "CostumeTable"); CH.o_ct_pack = chr_off(CH.CT, "packId_", "CostumeTable");
    CH.o_ch_id = chr_off(CH.ChT, "id_", "CharTable"); CH.o_ch_ntid = chr_off(CH.ChT, "charNameTextId_", "CharTable"); CH.o_ch_elem = chr_off(CH.ChT, "element_", "CharTable");
    CH.o_ch_grade = chr_off(CH.ChT, "grade_", "CharTable"); CH.o_ch_type = chr_off(CH.ChT, "type_", "CharTable"); CH.o_ch_unique = chr_off(CH.ChT, "uniqueCharId_", "CharTable");
    static const char *const cols[5] = { "text_", "textEn_", "textJp_", "textTw_", "textCn_" };
    CH.o_nt_id = chr_off(CH.NT, "id_", "NameTextTable"); CH.o_lt_id = chr_off(CH.LT, "id_", "LocalTextTable");
    for (int i = 0; i < 5; i++) { CH.o_nt_text[i] = chr_off(CH.NT, cols[i], "NameTextTable"); CH.o_lt_text[i] = chr_off(CH.LT, cols[i], "LocalTextTable"); }
    if (!CH.o_ct_id || !CH.o_ct_ntid || !CH.o_ct_unique || !CH.o_ch_id || !CH.o_ch_ntid || !CH.o_nt_id || !CH.o_lt_id) return false;
    chr_resolve_lang(game);
    LOG(CHARS, "resolve: CostumeTable by id in %s, text getters %d, current-language getter %s", owner && il2cpp_class_get_name ? il2cpp_class_get_name(owner) : "?", CH.ntext2, CH.CurLang ? "yes" : "no");
    return true;
}
static Il2CppObject *chr_table_list(Il2CppClass *T, const char *name, uint32_t *h) {   // RawDataManager.GetTableList<T>(sql): every row of a table
    // The string is an SQL statement on the common database, not a table name: a bare table name is a syntax error,
    // and the game shows the SQLite error in a popup.
    char what[96]; snprintf(what, sizeof what, "characters: GetTableList<%s>", name);
    const MethodInfo *m = inflate_generic(CH.TableListDef, D.RDM, T, what); Il2CppObject *mgr = rdm_instance();
    if (!m || !mgr) return NULL;
    char sql[160]; snprintf(sql, sizeof sql, "SELECT * FROM %s", name);
    Il2CppString *s = il2cpp_string_new(sql); void *a[1] = { s };
    Il2CppObject *list = invoke(m, mgr, a, what);
    if (list && h) *h = il2cpp_gchandle_new(list, false);
    return list;
}
// LobbySettingItemTable: an item whose interactionResourceName_ names an illust_dating<N> asset gives that
// illustration's number N and its costume (costumeId_, or for a prestige skin prestigeSkinId_, whose design id is the
// catalog's costume id).
static void chr_scan_lobby_items(void) {
    CH.ndating2 = CH.ndating_orphan = 0; if (!CH.lslist || !CH.o_ls_res) return;
    int n = col_count(CH.lslist);
    for (int32_t i = 0; i < n; i++) {
        Il2CppObject *row = col_get(CH.lslist, i); if (!row) continue;
        char res[160]; il2str_utf8((Il2CppString *)RD_OBJ(row, CH.o_ls_res), res, sizeof res);
        const char *p = strcasestr(res, "illust_dating"); if (!p) continue;
        int32_t no = atoi(p + 13); if (no <= 0) continue;
        int32_t item = CH.o_ls_id ? RD_I32(row, CH.o_ls_id) : 0, costume = CH.o_ls_costume ? RD_I32(row, CH.o_ls_costume) : 0, skin = CH.o_ls_skin ? RD_I32(row, CH.o_ls_skin) : 0;
        if (costume <= 0 && skin > 0) { for (int j = 0; j < CH.nprestige; j++) if (CH.prestige[j].id == skin) { costume = CH.prestige[j].design > 0 ? CH.prestige[j].design : CH.prestige[j].id; break; } }
        bool dup = false; for (int j = 0; j < CH.ndating2; j++) if (CH.dating2[j].no == no) dup = true;
        if (dup) continue;
        if (costume > 0 && CH.ndating2 < 64) { CH.dating2[CH.ndating2].no = no; CH.dating2[CH.ndating2].costume = costume; CH.dating2[CH.ndating2].item = item; CH.dating2[CH.ndating2].skin = skin; CH.ndating2++; }
        else if (CH.ndating_orphan < 64) { CH.dating_orphan[CH.ndating_orphan].no = no; CH.dating_orphan[CH.ndating_orphan].item = item; CH.dating_orphan[CH.ndating_orphan].skin = skin; CH.ndating_orphan++; }
    }
}
// PrestigeSkinTable: a prestige skin is an alternate look of a costume with its own Spine art (char<design id>) and its
// own name (skinNameTextId_). The catalog lists the design id as a costume that has no CostumeTable row: these rows
// give it the base costume's character and the skin's name.
static void chr_scan_prestige(void) {
    CH.nprestige = 0; if (!CH.pslist || !CH.o_ps_costume) return;
    int n = col_count(CH.pslist);
    for (int32_t i = 0; i < n && CH.nprestige < 32; i++) {
        Il2CppObject *row = col_get(CH.pslist, i); if (!row) continue;
        CH.prestige[CH.nprestige].id = CH.o_ps_id ? RD_I32(row, CH.o_ps_id) : 0; CH.prestige[CH.nprestige].costume = RD_I32(row, CH.o_ps_costume);
        CH.prestige[CH.nprestige].name_tid = CH.o_ps_name ? RD_I32(row, CH.o_ps_name) : 0; CH.prestige[CH.nprestige].design = CH.o_ps_design ? RD_I32(row, CH.o_ps_design) : 0; CH.prestige[CH.nprestige].type = CH.o_ps_type ? RD_I32(row, CH.o_ps_type) : -1;
        CH.nprestige++;
    }
}
static int chr_prestige_of(uint32_t catalog_id) {   // the prestige row whose design (else id) is this catalog costume id
    for (int j = 0; j < CH.nprestige; j++) if (CH.prestige[j].design == (int32_t)catalog_id) return j;
    for (int j = 0; j < CH.nprestige; j++) if (CH.prestige[j].id == (int32_t)catalog_id) return j;
    return -1;
}
static int tidx_cmp(const void *a, const void *b) { int32_t x = ((const tidx_t *)a)->id, y = ((const tidx_t *)b)->id; return x < y ? -1 : x > y; }
static tidx_t *chr_index(Il2CppObject *list, size_t off_id, int *n_out) {   // id -> row, sorted for bsearch
    int n = list ? col_count(list) : 0; *n_out = 0; if (n <= 0) return NULL;
    tidx_t *idx = malloc((size_t)n * sizeof *idx); if (!idx) return NULL;
    int w = 0; for (int32_t i = 0; i < n; i++) { Il2CppObject *row = col_get(list, i); if (row) { idx[w].id = RD_I32(row, off_id); idx[w].row = row; w++; } }
    qsort(idx, (size_t)w, sizeof *idx, tidx_cmp); *n_out = w; return idx;
}
static Il2CppObject *chr_lookup(tidx_t *idx, int n, int32_t id) { tidx_t key = { id, NULL }; tidx_t *r = idx ? bsearch(&key, idx, (size_t)n, sizeof *idx, tidx_cmp) : NULL; return r ? r->row : NULL; }
// CostumeDesignTable: every design row names its art ("illust_char101601_65") and its costume (costumeId_). For most
// costumes the art carries the costume's own id. For most 3 and 4 star characters it carries an older id that is no
// costume's (or, by coincidence, the id of an unrelated row), so the catalog's id says nothing about the costume
// there. These rows give each art id its costume.
static void chr_scan_designs(void) {
    CH.narts = 0; if (!CH.cdlist || !CH.o_cd_costume || !CH.n_cd_art) return;
    int n = col_count(CH.cdlist);
    for (int32_t i = 0; i < n; i++) {
        Il2CppObject *row = col_get(CH.cdlist, i); if (!row) continue;
        int32_t costume = RD_I32(row, CH.o_cd_costume), design = CH.o_cd_id ? RD_I32(row, CH.o_cd_id) : 0; if (costume <= 0) continue;
        for (int f = 0; f < CH.n_cd_art; f++) {
            char name[96], id6[8]; il2str_utf8((Il2CppString *)RD_OBJ(row, CH.o_cd_art[f]), name, sizeof name);
            if (!name[0] || !art_costume_id(name, id6)) continue;
            if (CH.narts == CH.arts_cap) { int c2 = CH.arts_cap ? CH.arts_cap * 2 : 4096; struct chr_art *v = realloc(CH.arts, (size_t)c2 * sizeof *v); if (!v) return; CH.arts = v; CH.arts_cap = c2; }
            CH.arts[CH.narts++] = (struct chr_art){ .art = (uint32_t)atoi(id6), .costume = costume, .design = design, .field = f, .row = row };
        }
    }
}
// The costume an art id belongs to: 0 when a design row of the costume with that very id names it (the usual case) or
// when no design row names it. Else the costume of the design row that names it: the standing art counts before the
// cutscene names, a costume below 100000 before the 1xxxxx copies of costumes, then the lowest design id.
static int32_t chr_art_owner(uint32_t art) {
    const struct chr_art *best = NULL;
    for (int i = 0; i < CH.narts; i++) {
        const struct chr_art *a = &CH.arts[i]; if (a->art != art) continue;
        if (a->costume == (int32_t)art) return 0;
        bool copy = a->costume >= 100000 && a->costume < 200000, bcopy = best && best->costume >= 100000 && best->costume < 200000;
        if (!best || a->field < best->field || (a->field == best->field && (copy < bcopy || (copy == bcopy && a->design < best->design)))) best = a;
    }
    return best ? best->costume : 0;
}
static void chr_load_tables(void) {
    CH.clist = chr_table_list(CH.CT, "CostumeTable", &CH.h_clist);
    CH.cidx = chr_index(CH.clist, CH.o_ct_id, &CH.nc);
    CH.chlist = chr_table_list(CH.ChT, "CharTable", &CH.h_chlist);
    CH.other_rows = CH.pack_rows = CH.art_rows = 0; CH.other_ids[0] = CH.pack_ids[0] = CH.art_ids[0] = 0;
    CH.cdlist = NULL; CH.h_cdlist = 0; CH.narts = 0;
    if (CH.CDT && CH.o_cd_costume && CH.n_cd_art) { CH.cdlist = chr_table_list(CH.CDT, "CostumeDesignTable", &CH.h_cdlist); chr_scan_designs(); }
    CH.nlist = chr_table_list(CH.NT, "NameTextTable", &CH.h_nlist);
    CH.nidx = chr_index(CH.nlist, CH.o_nt_id, &CH.nn);
    CH.llist = NULL; CH.lidx = NULL; CH.nl = 0; CH.lt_tried = false;   // LocalTextTable only when a name id is not in NameTextTable (once, lazily)
    CH.ndating = 0;
    if (D.RDM_GetDatingCostumeTableList && D.DCT) {
        Il2CppObject *mgr = rdm_instance(); Il2CppObject *dl = mgr ? invoke(D.RDM_GetDatingCostumeTableList, mgr, NULL, "RawDataManager.GetDatingCostumeTableList") : NULL;
        CH.dlist = dl; CH.h_dlist = dl ? il2cpp_gchandle_new(dl, false) : 0;
        size_t oid = field_off(D.DCT, "id_"), oc = field_off(D.DCT, "costumeId_"), og = field_off(D.DCT, "episodeGroupId_");
        int n = dl ? col_count(dl) : 0;
        for (int32_t i = 0; i < n && CH.ndating < (int)(sizeof CH.dating / sizeof CH.dating[0]); i++) {
            Il2CppObject *row = col_get(dl, i); if (!row || !oid || !oc) continue;
            CH.dating[CH.ndating].id = RD_I32(row, oid); CH.dating[CH.ndating].costume = RD_I32(row, oc); CH.dating[CH.ndating].group = og ? RD_I32(row, og) : 0; CH.ndating++;
        }
    }
    CH.pslist = CH.lslist = NULL; CH.h_pslist = CH.h_lslist = 0;
    if (CH.PST) { CH.pslist = chr_table_list(CH.PST, "PrestigeSkinTable", &CH.h_pslist); chr_scan_prestige(); }
    if (CH.LST && CH.LobbyItems) {   // the game's own list getter (no SQL)
        Il2CppObject *mgr = rdm_instance(); CH.lslist = mgr ? invoke(CH.LobbyItems, mgr, NULL, "RawDataManager.GetLobbySettingItemTableList") : NULL;
        if (CH.lslist) CH.h_lslist = il2cpp_gchandle_new(CH.lslist, false);
        chr_scan_lobby_items();
    }
    CH.cur_lang = CH.CurLang ? unbox_i32(invoke(CH.CurLang, NULL, NULL, "text helper: current language")) : 0;
    LOG(CHARS, "tables: CostumeTable %d row(s), CostumeDesignTable %d (%d art name(s) with a costume id), CharTable %d, NameTextTable %d (LocalTextTable only if a name id is missing there), DatingCostumeTable %d, PrestigeSkinTable %d, LobbySettingItemTable %d (%d Secret Event illustration(s) tied to a costume, %d not); game language %d; footprint %.0f MiB",
        CH.clist ? col_count(CH.clist) : -1, CH.cdlist ? col_count(CH.cdlist) : -1, CH.narts, CH.chlist ? col_count(CH.chlist) : -1, CH.nn, CH.ndating, CH.pslist ? col_count(CH.pslist) : -1, CH.lslist ? col_count(CH.lslist) : -1, CH.ndating2, CH.ndating_orphan, CH.cur_lang, mem_footprint_mb());
}
static bool chr_text5(int32_t tid, char out[5][CHR_NAME]) {   // the five languages of a text id, from NameTextTable then LocalTextTable
    if (tid <= 0) return false;
    Il2CppObject *row = chr_lookup(CH.nidx, CH.nn, tid); const size_t *offs = CH.o_nt_text;
    if (!row && CH.nn > 0 && !CH.lt_tried) {   // NameTextTable answered, but not for this id: load LocalTextTable once (never when NameTextTable itself failed)
        CH.lt_tried = true;
        CH.llist = chr_table_list(CH.LT, "LocalTextTable", &CH.h_llist); CH.lidx = chr_index(CH.llist, CH.o_lt_id, &CH.nl);
        LOG(CHARS, "tables: text id %d is not in NameTextTable: LocalTextTable loaded (%d row(s))", tid, CH.nl);
    }
    if (!row) { row = chr_lookup(CH.lidx, CH.nl, tid); offs = CH.o_lt_text; }
    if (!row) return false;
    for (int i = 0; i < 5; i++) { if (offs[i]) il2str_utf8((Il2CppString *)RD_OBJ(row, offs[i]), out[i], CHR_NAME); else out[i][0] = 0; }
    return true;
}
static void chr_note_id(char *list, size_t cap, int *count, uint32_t id) {   // the first ids of a kind, for one summary line
    (*count)++; size_t L = strlen(list);
    if (L + 12 < cap) snprintf(list + L, cap - L, "%s%06u", L ? ", " : "", id);
    else if (L + 4 < cap && strcmp(list + L - 3, "...") != 0) snprintf(list + L, cap - L, "...");
}
// The number in `illust_dating<N>` comes from the lobby items (chr_scan_lobby_items); without them the dating row's
// episode group, then its id, stand in.
static int32_t chr_dating_no(int i) { int32_t g = CH.dating[i].group; return (g > 0 && g < 1000) ? g : CH.dating[i].id; }
static int32_t chr_dating_of_costume(uint32_t id) {
    for (int j = 0; j < CH.ndating2; j++) if (CH.dating2[j].costume == (int32_t)id) return CH.dating2[j].no;
    if (CH.ndating2) return 0;   // the lobby items name the illustrations: a costume none of them names has none
    for (int i = 0; i < CH.ndating; i++) if (CH.dating[i].costume == (int32_t)id) return chr_dating_no(i);
    return 0;
}
static void chr_build_one(chrow_t *r) {
    int32_t id = (int32_t)r->id; void *a[1] = { &id };
    // The whole CostumeTable is loaded (SELECT * on the common database): the row with this id_ is the costume, unless
    // the design table says the art of this id belongs to another costume (chr_art_owner): then a row that happens to
    // carry this id is another costume's and is not used. The game's by-id helper is only a fallback, used when it
    // returns the asked id.
    int32_t art_owner = chr_art_owner(r->id);
    Il2CppObject *ct = art_owner > 0 ? NULL : chr_lookup(CH.cidx, CH.nc, id);
    if (!ct) {
        int ps = chr_prestige_of(r->id);   // a prestige skin: the base costume's row, the skin's own name
        if (ps >= 0) { ct = chr_lookup(CH.cidx, CH.nc, CH.prestige[ps].costume); if (ct) { r->prestige = true; r->prestige_name_tid = CH.prestige[ps].name_tid; } }
    }
    if (!ct && art_owner > 0) {   // art named by another id than its costume's: that costume's row, name and character
        ct = chr_lookup(CH.cidx, CH.nc, art_owner);
        if (ct) { r->art_of = art_owner; char pair[24]; snprintf(pair, sizeof pair, "%06u of %06d", r->id, art_owner);
                  if (strlen(CH.art_ids) + strlen(pair) + 3 < sizeof CH.art_ids) { if (CH.art_ids[0]) strcat(CH.art_ids, ", "); strcat(CH.art_ids, pair); } CH.art_rows++; }
    }
    if (!ct && art_owner <= 0) {
        ct = invoke(CH.CostumeById, NULL, a, "CostumeTable by id");
        if (ct && RD_I32(ct, CH.o_ct_id) != id) { chr_note_id(CH.other_ids, sizeof CH.other_ids, &CH.other_rows, r->id); ct = NULL; }
    }
    if (ct) {
        r->have_costume = true; r->name_tid = RD_I32(ct, CH.o_ct_ntid); r->unique_char = RD_I32(ct, CH.o_ct_unique); r->pack = CH.o_ct_pack ? RD_I32(ct, CH.o_ct_pack) : 0;
        // A pack costume's name ids belong to its pack's text tables, not the common NameTextTable: no name from the
        // common tables, and the row is left out of the manager's list. The costume rows 1xxxxx count as pack rows
        // too: they are copies of other costumes (100301 is costume 000301 again) and never the art's own costume.
        // One kind of 1xxxxx row is listed: the costume of an art no other costume has (chr_art_owner prefers every
        // other costume, so r->art_of is such a row only then: 168001, a companion a story chapter lends, is the
        // costume of the art 068002), when it is no pack costume and the common name table has its name.
        int32_t cid = RD_I32(ct, CH.o_ct_id);
        bool lent = r->art_of == cid && r->pack == 0 && r->name_tid > 0 && chr_lookup(CH.nidx, CH.nn, r->name_tid) != NULL;
        if (r->pack != 0 || (cid >= 100000 && cid < 200000 && !lent)) { r->pack_row = true; chr_note_id(CH.pack_ids, sizeof CH.pack_ids, &CH.pack_rows, r->id); }
        int32_t u = r->unique_char; void *b[1] = { &u }; Il2CppObject *mgr = rdm_instance();
        Il2CppObject *ch = mgr ? invoke(CH.CharByUnique, mgr, b, "RawDataManager.GetCharTableByBaseUniqueChar") : NULL;
        if (ch) {
            r->have_char = true; r->char_id = RD_I32(ch, CH.o_ch_id); r->char_name_tid = RD_I32(ch, CH.o_ch_ntid);
            r->element = CH.o_ch_elem ? RD_I32(ch, CH.o_ch_elem) : 0; r->grade = CH.o_ch_grade ? RD_I32(ch, CH.o_ch_grade) : 0; r->char_type = CH.o_ch_type ? RD_I32(ch, CH.o_ch_type) : 0;
        }
    }
    r->name_from_table = !r->pack_row && chr_text5(r->prestige && r->prestige_name_tid > 0 ? r->prestige_name_tid : r->name_tid, r->cname);
    r->chname_from_table = !r->pack_row && chr_text5(r->char_name_tid, r->chname);
    r->cur_src = -1;   // the game's text getters are not asked: a miss in their table throws, and the game shows the exception in a popup
    r->dating_id = chr_dating_of_costume(r->id);
}
static void chr_dump_row(jb_t *b, Il2CppObject *o) {   // every int/bool/double/string instance field of a row, by name
    jb_s(b, "{"); bool first = true;
    Il2CppClass *k = o ? il2cpp_object_get_class(o) : NULL; void *it = NULL; FieldInfo *f;
    while (k && (f = il2cpp_class_get_fields(k, &it))) {
        if (il2cpp_field_get_flags(f) & 0x10) continue;
        const char *fname = il2cpp_field_get_name(f); char *tn = il2cpp_type_get_name(il2cpp_field_get_type(f)); size_t off = il2cpp_field_get_offset(f);
        if (!fname || !tn || !off) { if (tn && il2cpp_free) il2cpp_free(tn); continue; }
        char v[CHR_NAME * 2]; bool emit = true;
        if (!strcmp(tn, "System.Int32")) snprintf(v, sizeof v, "%d", RD_I32(o, off));
        else if (!strcmp(tn, "System.Int64")) snprintf(v, sizeof v, "%lld", *(long long *)((char *)o + off));
        else if (!strcmp(tn, "System.Boolean")) snprintf(v, sizeof v, "%s", *(bool *)((char *)o + off) ? "true" : "false");
        else if (!strcmp(tn, "System.Double")) snprintf(v, sizeof v, "%g", *(double *)((char *)o + off));
        else if (!strcmp(tn, "System.String")) { v[0] = 0; }
        else emit = false;
        if (emit) {
            jb_fmt(b, "%s", first ? "" : ","); first = false; jb_str(b, fname); jb_s(b, ":");
            if (!strcmp(tn, "System.String")) { char s[CHR_NAME * 2]; il2str_utf8((Il2CppString *)RD_OBJ(o, off), s, sizeof s); jb_str(b, s); } else jb_s(b, v);
        }
        if (il2cpp_free) il2cpp_free(tn);
    }
    jb_s(b, "}");
}
static void chr_dump_list(jb_t *b, const char *name, Il2CppObject *list, int max) {   // name NULL: the array alone
    if (name) { jb_str(b, name); jb_s(b, ":"); }
    jb_s(b, "[");
    int n = list ? col_count(list) : 0; if (n > max) n = max;
    for (int32_t i = 0; i < n; i++) { if (i) jb_s(b, ","); chr_dump_row(b, col_get(list, i)); }
    jb_s(b, "]");
}
// The story-chapter ("pack") characters (costume ids 1xxxxx) stay out of the list for now (0.6.14): their rows live
// with their pack's tables, and reading those while another pack's database is loaded makes the game show an error popup.
static void chr_finish(void) {
    char dpath[1300]; chr_cache_path(dpath, sizeof dpath, "game_rows.json");
    time_t now = time(NULL); struct tm tm; gmtime_r(&now, &tm); char stamp[40]; strftime(stamp, sizeof stamp, "%Y-%m-%dT%H:%M:%SZ", &tm);
    int with_costume = 0, with_names = 0;
    // the rows: only costumes the game has a CostumeTable row for (the others are catalog entries the tables do not
    // know; the count goes to meta characters_skipped); names per language from the text tables, else the current
    // language's getter answer in that one language
    for (int i = 0; i < CH.nrows; i++) with_costume += CH.rows[i].have_costume && !CH.rows[i].pack_row;
    bd2ml_costume_t *cs = calloc((size_t)(with_costume ? with_costume : 1), sizeof *cs); char (*ids)[8] = calloc((size_t)(with_costume ? with_costume : 1), 8);
    char (*bases)[8] = calloc((size_t)(with_costume ? with_costume : 1), 8);   // skin_of: the costume a prestige skin belongs to
    char (*owners)[8] = calloc((size_t)(with_costume ? with_costume : 1), 8);  // art_of: the costume an art under another id belongs to
    int nmap = CH.ndating2 ? CH.ndating2 : CH.ndating;
    bd2ml_dating_t *dt = calloc((size_t)(nmap ? nmap : 1), sizeof *dt); char (*dids)[8] = calloc((size_t)(nmap ? nmap : 1), 8);
    bool ok = cs && ids && bases && owners && dt && dids;
    int k = 0; int cur = (CH.cur_lang >= 1 && CH.cur_lang <= 5) ? CH.cur_lang - 1 : -1;
    for (int i = 0; ok && i < CH.nrows; i++) {
        chrow_t *r = &CH.rows[i]; if (!r->have_costume || r->pack_row) continue;
        bd2ml_costume_t *c = &cs[k]; snprintf(ids[k], 8, "%06u", r->id); c->id = ids[k]; c->skin_type = -1;
        c->standing = r->standing; c->cutscene = r->cutscene; c->icon = r->icon[0] ? r->icon : NULL; c->portrait = r->portrait[0] ? r->portrait : NULL;
        if (r->prestige) { int ps = chr_prestige_of(r->id); if (ps >= 0 && CH.prestige[ps].costume > 0) { snprintf(bases[k], 8, "%06d", CH.prestige[ps].costume); c->skin_of = bases[k]; c->skin_type = CH.prestige[ps].type; } }
        if (r->art_of > 0 && !r->prestige) { snprintf(owners[k], 8, "%06d", r->art_of); c->art_of = owners[k]; }
        if (r->have_char) { c->character_id = r->char_id; c->grade = r->grade; c->element = (r->element >= 0 && r->element < 5) ? CHR_ELEM[r->element] : NULL; }
        const char *cn[5] = { 0 }, *chn[5] = { 0 };   // CHR_LANG order: kr, en, jp, tw, cn
        if (r->name_from_table) { for (int l = 0; l < 5; l++) cn[l] = r->cname[l][0] ? r->cname[l] : NULL; } else if (cur >= 0 && r->cname_cur[0]) cn[cur] = r->cname_cur;
        if (r->chname_from_table) { for (int l = 0; l < 5; l++) chn[l] = r->chname[l][0] ? r->chname[l] : NULL; } else if (cur >= 0 && r->chname_cur[0]) chn[cur] = r->chname_cur;
        c->name = (bd2ml_text5_t){ .en = cn[1], .kr = cn[0], .jp = cn[2], .cn = cn[4], .tw = cn[3] };
        c->character = (bd2ml_text5_t){ .en = chn[1], .kr = chn[0], .jp = chn[2], .cn = chn[4], .tw = chn[3] };
        with_names += r->name_from_table; k++;
    }
    for (int i = 0; ok && i < nmap; i++) {
        int32_t costume = CH.ndating2 ? CH.dating2[i].costume : CH.dating[i].costume, no = CH.ndating2 ? CH.dating2[i].no : chr_dating_no(i);
        snprintf(dids[i], 8, "%06d", costume); dt[i].dating_id = no; dt[i].costume_id = dids[i];
    }
    if (CH.ndating2) {   // the mapping, checkable against mod folders (a Secret Event mod's target is illust_dating<N>)
        char line[900]; size_t L = 0; line[0] = 0;
        for (int i = 0; i < CH.ndating2 && L + 40 < sizeof line; i++) L += (size_t)snprintf(line + L, sizeof line - L, "%s%d:%06d%s", i ? ", " : "", CH.dating2[i].no, CH.dating2[i].costume, CH.dating2[i].skin ? " (prestige skin)" : "");
        LOG(CHARS, "Secret Event illustrations (LobbySettingItemTable): %s", line);
    }
    if (CH.ndating_orphan) {
        char line[600]; size_t L = 0; line[0] = 0;
        for (int i = 0; i < CH.ndating_orphan && L + 30 < sizeof line; i++) L += (size_t)snprintf(line + L, sizeof line - L, "%s%d (item %d, skin %d)", i ? ", " : "", CH.dating_orphan[i].no, CH.dating_orphan[i].item, CH.dating_orphan[i].skin);
        LOGW(CHARS, "Secret Event illustrations of no costume: %s", line);
    }
    if (CH.ndating) {
        char line[700]; size_t L = 0; line[0] = 0;
        for (int i = 0; i < CH.ndating && L + 40 < sizeof line; i++) L += (size_t)snprintf(line + L, sizeof line - L, "%s%d:%06d (row %d, group %d)", i ? ", " : "", chr_dating_no(i), CH.dating[i].costume, CH.dating[i].id, CH.dating[i].group);
        LOGL(CH.ndating2 ? 0 : 1, CHARS, "DatingCostumeTable rows%s: %s", CH.ndating2 ? "" : " (used as the illustration numbers: the LobbySettingItemTable gave nothing)", line);
    }
    if (CH.nprestige) {
        char line[700]; size_t L = 0; line[0] = 0; int shown = 0;
        for (int i = 0; i < CH.nrows && L + 60 < sizeof line; i++) if (CH.rows[i].prestige) { { int ps = chr_prestige_of(CH.rows[i].id); if (ps < 0) ps = 0; int ty = CH.prestige[ps].type;
            L += (size_t)snprintf(line + L, sizeof line - L, "%s%06u (%s, %s of %06d)", shown++ ? ", " : "", CH.rows[i].id, CH.rows[i].cname[1][0] ? CH.rows[i].cname[1] : "?", ty == 0 ? "prestige skin" : ty == 1 ? "special skin" : "skin", CH.prestige[ps].costume); } }
        LOG(CHARS, "skins: %d row(s) in the PrestigeSkinTable, %d with Spine art in the catalog: %s", CH.nprestige, shown, line);
    }
    if (CH.art_rows) LOG(CHARS, "%d art id(s) are not their costume's id, named and grouped by the costume the design table gives: %s", CH.art_rows, CH.art_ids);
    if (CH.pack_rows) LOG(CHARS, "%d catalog id(s) left out of the list (the costume row found for them is a pack row, or a 1xxxxx row that is a copy of another costume or has no name in the common table): %s", CH.pack_rows, CH.pack_ids);
    if (CH.other_rows) LOGW(CHARS, "%d costume(s) not in the CostumeTable list, and the game's by-id helper answered another row for them: %s", CH.other_rows, CH.other_ids);
    char label[96], source[200]; snprintf(label, sizeof label, "game %s · catalog %.8s", bd2_game_version(), CH.cat_hash); chr_source_string(source, sizeof source, CH.cat_hash);
    if (ok) ok = bd2_db_characters_replace(cs, k, dt, nmap, label, source, stamp, CH.cur_lang, CH.nrows - with_costume);
    free(cs); free(ids); free(bases); free(owners); free(dt); free(dids);
    { char legacy[1300]; chr_cache_path(legacy, sizeof legacy, "characters.json"); unlink(legacy); }   // the pre-0.6.14 file
    jb_t b = { 0 };
    (void)b;
    // raw rows for checking the mapping offline
    jb_t d = { 0 };
    jb_fmt(&d, "{\"counts\":{\"CostumeTable\":%d,\"CharTable\":%d,\"NameTextTable\":%d,\"LocalTextTable\":%d,\"DatingCostumeTable\":%d,\"catalog_costumes\":%d},\n\"samples\":{",
           CH.clist ? col_count(CH.clist) : -1, CH.chlist ? col_count(CH.chlist) : -1, CH.nn, CH.nl, CH.ndating, CH.nrows);
    chr_dump_list(&d, "CostumeTable", CH.clist, 6); jb_s(&d, ",\n"); chr_dump_list(&d, "CharTable", CH.chlist, 6); jb_s(&d, ",\n");
    chr_dump_list(&d, "NameTextTable", CH.nlist, 4); jb_s(&d, ",\n"); chr_dump_list(&d, "LocalTextTable", CH.llist, 4); jb_s(&d, ",\n");
    chr_dump_list(&d, "DatingCostumeTable", CH.dlist, 64); jb_s(&d, ",\n"); chr_dump_list(&d, "PrestigeSkinTable", CH.pslist, 64); jb_s(&d, ",\n");
    chr_dump_list(&d, "LobbySettingItemTable", CH.lslist, 200); jb_s(&d, "}");
    jb_s(&d, ",\n\"DatingEpisodeTable_by_group\":{");   // RawDataManager.GetDatingEpisodeTableList(group) for each DatingCostumeTable group
    { const MethodInfo *gl = D.RDM ? il2cpp_class_get_method_from_name(D.RDM, "GetDatingEpisodeTableList", 1) : NULL; Il2CppObject *mgr = rdm_instance(); int w = 0;
      for (int i = 0; gl && mgr && i < CH.ndating; i++) {
          int32_t g = CH.dating[i].group; if (g <= 0) continue;
          void *a[1] = { &g }; Il2CppObject *l = invoke(gl, mgr, a, "RawDataManager.GetDatingEpisodeTableList (dump)");
          if (w++) jb_s(&d, ","); jb_fmt(&d, "\"%d\":", g); chr_dump_list(&d, NULL, l, 12);
      }
    }
    jb_s(&d, "},\n\"per_costume\":[");
    // the first three costumes, every pack costume and every id the helper answered differently: the exact row from
    // the list, the helper's row, the character row, the common and local texts of the name ids (both languages tables)
    int dumped = 0;
    for (int i = 0; i < CH.nrows && dumped < 48; i++) {
        chrow_t *r = &CH.rows[i]; int32_t id = (int32_t)r->id; void *a[1] = { &id };
        bool want = i < 3 || r->pack_row || r->prestige || r->art_of || (r->id >= 100000 && r->id < 200000) || !r->have_costume;
        if (!want) continue;
        Il2CppObject *exact = chr_lookup(CH.cidx, CH.nc, id);
        Il2CppObject *ct = invoke(CH.CostumeById, NULL, a, "CostumeTable by id (dump)");
        if (dumped++) jb_s(&d, ",\n");
        jb_fmt(&d, "{\"id\":\"%06u\",\"pack_row\":%s,\"art_of\":%d,\"design_rows\":[", r->id, r->pack_row ? "true" : "false", r->art_of);
        { int w = 0; for (int j = 0; j < CH.narts && w < 4; j++) if (CH.arts[j].art == r->id) { if (w++) jb_s(&d, ","); chr_dump_row(&d, CH.arts[j].row); } }   // the design rows that name this art
        jb_s(&d, "],\"exact_row\":"); chr_dump_row(&d, exact);
        jb_s(&d, ",\"helper_row\":"); chr_dump_row(&d, ct);
        Il2CppObject *src = r->art_of > 0 ? chr_lookup(CH.cidx, CH.nc, r->art_of) : exact ? exact : ct;
        if (r->art_of > 0) { jb_s(&d, ",\"costume_row\":"); chr_dump_row(&d, src); }
        if (src) {
            int32_t u = RD_I32(src, CH.o_ct_unique), tid = RD_I32(src, CH.o_ct_ntid); void *bb[1] = { &u }; Il2CppObject *mgr = rdm_instance();
            Il2CppObject *ch = mgr ? invoke(CH.CharByUnique, mgr, bb, "GetCharTableByBaseUniqueChar (dump)") : NULL; jb_s(&d, ",\"char_row\":"); chr_dump_row(&d, ch);
            jb_s(&d, ",\"char_rows_same_unique\":["); int nch = CH.chlist ? col_count(CH.chlist) : 0, w = 0;
            for (int32_t j = 0; j < nch && w < 8; j++) { Il2CppObject *row = col_get(CH.chlist, j); if (row && CH.o_ch_unique && RD_I32(row, CH.o_ch_unique) == u) { if (w++) jb_s(&d, ","); chr_dump_row(&d, row); } }
            jb_s(&d, "]");
            jb_s(&d, ",\"name_text_common\":"); chr_dump_row(&d, chr_lookup(CH.nidx, CH.nn, tid));
            if (!CH.lt_tried) { CH.lt_tried = true; CH.llist = chr_table_list(CH.LT, "LocalTextTable", &CH.h_llist); CH.lidx = chr_index(CH.llist, CH.o_lt_id, &CH.nl); }
            jb_s(&d, ",\"name_text_local\":"); chr_dump_row(&d, chr_lookup(CH.lidx, CH.nl, tid));
            if (ch) { int32_t ctid = RD_I32(ch, CH.o_ch_ntid); jb_s(&d, ",\"char_text_common\":"); chr_dump_row(&d, chr_lookup(CH.nidx, CH.nn, ctid)); jb_s(&d, ",\"char_text_local\":"); chr_dump_row(&d, chr_lookup(CH.lidx, CH.nl, ctid)); }
        }
        jb_s(&d, "}");
    }
    jb_fmt(&d, "],\n\"game_language\":%d,\"text_getters\":%d}\n", CH.cur_lang, CH.ntext2);
    jb_write(&d, dpath); free(d.p);
    LOGL(ok ? 0 : 2, CHARS, "%s: %d costume(s) of %d catalog entries (%d named from the text tables, %d without a CostumeTable row left out) -> manager.db%s; footprint %.0f MiB",
        ok ? "written" : "NOT written", with_costume, CH.nrows, with_names, CH.nrows - with_costume, ok ? "" : " (manager.db not writable)", mem_footprint_mb());
    // release the game's lists and our indexes
    free(CH.nidx); free(CH.lidx); free(CH.cidx); CH.nidx = CH.lidx = CH.cidx = NULL; CH.nn = CH.nl = CH.nc = 0;
    handle_free(CH.h_clist); handle_free(CH.h_chlist); handle_free(CH.h_nlist); handle_free(CH.h_llist); handle_free(CH.h_dlist); handle_free(CH.h_pslist); handle_free(CH.h_lslist); handle_free(CH.h_cdlist);
    CH.h_clist = CH.h_chlist = CH.h_nlist = CH.h_llist = CH.h_dlist = CH.h_pslist = CH.h_lslist = CH.h_cdlist = 0;
    CH.clist = CH.chlist = CH.nlist = CH.llist = CH.dlist = CH.pslist = CH.lslist = CH.cdlist = NULL;
    free(CH.arts); CH.arts = NULL; CH.narts = CH.arts_cap = 0;
    free(CH.rows); CH.rows = NULL; CH.nrows = CH.next = 0;
    pthread_mutex_lock(&CH.mu); CH.state = ok ? 3 : -1; bd2ml_characters_fn fn = CH.fn; void *ctx = CH.ctx; pthread_mutex_unlock(&CH.mu);
    if (fn) fn(ok, ctx);
}
// Probe (0.6.14): every 2 s until the lobby, and once at it, the entry counts of RawDataManager's dictionary and list
// fields, read through reflection only (no table getter is called: before the game has loaded its database every
// getter throws "db is not loaded" and the game shows that in a popup). A change-only log line. Returns true once the
// caches are non-trivial (a dictionary with >= 8 entries) and unchanged for 4 s: characters_tick then reads the tables
// there instead of waiting for the lobby (still the fallback).
static bool chr_probe_tick(bool force) {
    static uint64_t next, changed_at; static char last[400]; static int maxcnt;
    uint64_t t = rc_now_ms(); if (!force && t < next) return maxcnt >= 8 && changed_at && t - changed_at >= 4000;
    next = t + 2000;
    if (!D.RDM || !il2cpp_class_get_fields || !il2cpp_field_get_type || !il2cpp_class_from_type || !il2cpp_class_get_name) return false;
    char line[400]; size_t L = 0; int n = 0, more = 0, mx = 0;
    Il2CppObject *mgr = rdm_instance();
    if (!mgr) snprintf(line, sizeof line, "RawDataManager instance absent");
    else {
        L = (size_t)snprintf(line, sizeof line, "RawDataManager present;");
        void *it = NULL; FieldInfo *f;
        while ((f = il2cpp_class_get_fields(D.RDM, &it))) {
            if (il2cpp_field_get_flags && (il2cpp_field_get_flags(f) & 0x10)) continue;   // static fields hold no per-instance cache
            Il2CppClass *k = il2cpp_class_from_type(il2cpp_field_get_type(f)); const char *kn = k ? il2cpp_class_get_name(k) : NULL; if (!kn) continue;
            bool dict = !strcmp(kn, "Dictionary`2"), list = !strcmp(kn, "List`1"); if (!dict && !list) continue;
            size_t off = il2cpp_field_get_offset(f); Il2CppObject *d = *(Il2CppObject **)((char *)mgr + off);
            int32_t cnt = d ? col_count(d) : -1; if (dict && cnt > mx) mx = cnt;
            if (n < 14 && L + 40 < sizeof line) L += (size_t)snprintf(line + L, sizeof line - L, " %s@0x%zx=%d", dict ? "dict" : "list", off, cnt); else more++;
            n++;
        }
        if (more && L + 24 < sizeof line) snprintf(line + L, sizeof line - L, " (+%d more)", more);
    }
    if (strcmp(line, last) != 0) { snprintf(last, sizeof last, "%s", line); changed_at = t; maxcnt = mx; LOG(CHARS, "tables probe (%s): %s", atomic_load(&g_lobby_seen) ? "at the lobby" : "before the lobby", line); }
    else if (force) LOG(CHARS, "tables probe (%s): %s", atomic_load(&g_lobby_seen) ? "at the lobby" : "before the lobby", line);
    return maxcnt >= 8 && changed_at && t - changed_at >= 4000;
}
static void characters_tick(void) {   // main thread, every frame
    if (!atomic_load(&g_resolved)) return;
    if (!atomic_load(&g_lobby_seen)) {
        bool early = chr_probe_tick(false);
        if (early && !CH.early) { CH.early = true; LOG(CHARS, "the game's tables look loaded before the lobby (caches stable for 4 s): reading them now"); }
        if (!CH.early) { if (g_lobby_fallback_ms && rc_now_ms() >= g_lobby_fallback_ms) atomic_store(&g_lobby_seen, true); else return; }
    }
    if (!tables_usable()) return;   // the game's database is closed, or its tables are not back yet: nothing below reads a table until they are
    if (!CH.lang_tried) { CH.lang_tried = true; if (!CH.early) chr_probe_tick(true); chr_lang_refresh(); }
    if (CH.state == 0 && !CH.auto_tried) { CH.auto_tried = true; if (!chr_cache_current()) bd2_characters_refresh(false); return; }
    if (CH.state != 2) return;
    if (!CH.resolved) {
        if (!chr_resolve()) { LOGW(CHARS, "unavailable in this process (the resolve above failed)"); pthread_mutex_lock(&CH.mu); CH.state = -1; bd2ml_characters_fn fn = CH.fn; void *ctx = CH.ctx; pthread_mutex_unlock(&CH.mu); if (fn) fn(false, ctx); return; }
        CH.resolved = true; return;
    }
    if (!CH.tables_loaded) { chr_load_tables(); CH.tables_loaded = true; return; }
    for (int k = 0; k < CHR_PER_FRAME && CH.next < CH.nrows; k++) chr_build_one(&CH.rows[CH.next++]);
    if (CH.next >= CH.nrows) chr_finish();
}

// ---------------------------------------------------------------- live preview (manager UI, API 18; playback 19) ----
// The mod detail page shows the mod's character animated by the game's own Spine runtime, with the mod's own files.
// All engine work runs here, on the Unity main thread, from the canvas tick; the bd2ml_preview_* calls (api.c ->
// bd2_preview_*) only queue requests and copy the published state under PV.mu. Up to PV_SLOTS previews exist at once
// (0.7.1; before, one): each has a slot of its own (g_pvs / g_pws / g_pvx, reached as PV / PW / PVX through the slot's
// pointers), the tick runs every slot in turn, and a start beyond PV_SLOTS (5) replaces the oldest preview. Each slot's
// root sits at its own origin, so a fallback camera never sees another slot's skeleton.
//
//   start  -> BUILD (next tick): the mod's objects -- the target's own loaded set when this folder is the one in use
//             (borrowed: kept with its registry entry, pinned against eviction while shown), else a separate set from
//             build_mod_objects (another folder may be in use for the target, or none) -- and a SkeletonDataAsset of
//             our own over them (SkeletonDataAsset.CreateRuntimeInstance, parsed once by GetSkeletonData); the
//             animation list (published for bd2ml_preview_animations) and the default animation (standing / NPC /
//             dating / scene: the first of idle, Idle, idle_1, wait, stand, else the first; cutscene: the longest).
//          -> SCENE (next tick): an inactive root GameObject "bd2ml preview" (DontDestroyOnLoad, far from the game's
//             scene), a w x h ARGB32 RenderTexture in the project's colour space and, for every target type, a
//             SkeletonAnimation in world space (the mod's atlas materials, as in the game). AnimationState
//             .SetAnimation(0, name, true); the animation's bounds (sampled at PV_SAMPLES times) give the fitted
//             window; the drawing: our own CommandBuffer every frame (pv_cb_draw; no camera, the MeshRenderer
//             forceRenderingOff), or a Camera of its own when that draws nothing (pv_make_camera, checked the same
//             way); the root is activated; Texture.GetNativeTexturePtr gives the UI the id<MTLTexture>.
//          -> LIVE: the command buffer (or Unity, for the camera) draws every frame; nothing appears on the game's
//             screen. The playhead (TrackEntry.AnimationTime) is published every frame.
//   resize -> a new RenderTexture, the old one released and destroyed; the generation tells the UI to fetch the pointer
//             again. view (full screen) -> zoom and centre: the drawn window shows part of the fitted frame.
//   animation / pause / seek (API 19) -> on our own AnimationState: SetAnimation + a new fit, TimeScale 0 / 1,
//             TrackEntry.TrackTime; asked before LIVE they are kept for the scene.
//   stop   -> the command buffer is released; the root GameObject (component, camera), the RenderTexture, the readback
//             texture and our SkeletonDataAsset are destroyed (Object.Destroy); a separate mod set is destroyed like
//             an evicted one (objs_destroy; the graveyard when that is not possible), a borrowed set stays with its
//             registry entry.
// The swap never sees the preview (PVX / preview_owns near the top of the file).
// Readback (the UI's fallback when it cannot draw the Metal texture): while the UI asked for pixels within the last
// second, every PV_READBACK_MS the render texture is read into a Texture2D (ReadPixels) and copied top-down into PV.pix.
// Every engine call goes through pv_inv: a failure names the method and the exception text, in the log
// (spine: "<target> '<rel>': preview: ...") and in the reason the page shows.
#define PV_MARGIN 0.92f
#define PV_MAX_PX (BD2_PHONE ? 2048 : 4096)
#define PV_MIN_PX 16
#define PV_READBACK_MS 50u
#define PV_PIX_IDLE_MS 1000u
#define PV_NEED_MB 64   // the room a preview asks the cache to make when it opens (a large page decode); it opens and stays even when short
#define PV_SAMPLES 8
#define PV_ANIMS_MAX 64
#define PV_KEEP_MAX 40
#define PV_DRAW_CB 1
#define PV_DRAW_CAM 2
#define PV_OLD_TICKS 8
static const float PV_ORIGIN[3] = { 7000.0f, -7000.0f, 0.0f };   // far from anything the game's cameras look at
enum { PV_PH_NONE, PV_PH_BUILD, PV_PH_SCENE, PV_PH_LIVE };

typedef struct {   // shared with the UI's threads: requests in, published state out (one per slot)
    pthread_mutex_t mu;
    int handle;                          // the preview the published state belongs to (0: none, stopped)
    bool start, stop, resize, view;      // requests for the next tick
    char rel[512]; int w, h; float zoom, cx, cy;
    bool anim_req, pause_req, seek_req;  // playback requests (API 19): the latest of each wins
    char anim_name[96]; bool paused; float seek_t;
    int nan; char an[PV_ANIMS_MAX][96]; float ad[PV_ANIMS_MAX];   // the skeleton's animations (published at build time)
    float time;                          // the playhead as of the last frame (LIVE)
    bd2ml_preview_status_t st;
    void *native;                        // the render texture's id<MTLTexture> (NULL: unknown or not Metal)
    unsigned char *pix; size_t pix_cap; int pix_w, pix_h; unsigned pix_frame; uint64_t pix_asked_ms;   // readback
} pv_req_t;
static pv_req_t g_pvs[PV_SLOTS] = { [0 ... PV_SLOTS - 1] = { .mu = PTHREAD_MUTEX_INITIALIZER } };
static _Thread_local pv_req_t *g_pv_cur = &g_pvs[0];   // this thread's slot (the API looks it up by handle, the tick walks them)
#define PV (*g_pv_cur)
static pthread_mutex_t g_pv_alloc_mu = PTHREAD_MUTEX_INITIALIZER;   // handing out handles and slots
static int g_pv_last_handle;                                       // handles count from 1 (under g_pv_alloc_mu)
static atomic_bool g_pv_pending;   // a request waits in some slot (the tick's cheap peek)

typedef struct {   // main thread: the preview being built or shown (one per slot)
    int phase, handle;
    char rel[512], name[128], subj[700], folder[1024];
    bool cutscene;                       // SkeletonAnimation in world space (else SkeletonGraphic under a canvas)
    bd2_objs_t objs; bool borrowed;      // the mod's objects; borrowed = the registry entry's own loaded set
    Il2CppObject *sda, *root, *roottf, *cam, *camtf, *canvas, *skgo, *skgotf, *comp, *rt, *state, *skel, *rbtex, *mat;
    uint32_t keep[PV_KEEP_MAX]; int nkeep; uint32_t h_rt, h_rbtex;
    int w, h, layer; bool layer_free;
    float bx, by, bw, bh;                // the animation's bounds in content units (canvas mesh units / world units)
    float zoom, cx, cy;
    char anim[128]; float anim_dur; int nanim; char anims[400];
    int nan; char an[PV_ANIMS_MAX][96]; float ad[PV_ANIMS_MAX];   // the listed animations (names, durations)
    bool paused;                         // AnimationState.TimeScale 0 (ours: the preview's own component and state)
    bool want_anim; char want_name[96]; float want_seek;   // requests before LIVE, applied when the scene exists (want_seek < 0: none)
    float time;                          // the playhead last published
    char matdesc[260], nativedesc[200], layerdesc[160], urpdesc[200];
    Il2CppObject *uacd, *borrow_mat, *borrow_add, *borrow_mul, *borrow_scr, *borrow_cam;   // the game's: material(s) and camera
    int borrow_layer; char borrow_name[96];
    void *native_raw;                    // the native pointer last read (validated or not)
    int census; float content, cleared; bool diag_done;
    Il2CppObject *cango, *ctrl, *ctrl_mat, *ctrl_mesh;   // the canvas's GameObject; the control quad (camera: an object; command buffer: a mesh) + material
    bool kind_cutscene;                  // a cutscene target (the animation choice); every target draws in world space (PW.cutscene)
    // drawing: 1 = our own command buffer every frame (no camera), 2 = a camera (the fallback); each gets two checks
    int draw; bool checking, cam_tried; int check_i; uint64_t check_t; float ctrl_pct; char checklog[700];
    Il2CppObject *cb, *rtid, *mf, *mr; int cb_submeshes, cb_frames; char cb_mat0[160], cbdesc[200];
    float view[4];                       // the window the command buffer draws: centre x, y and half width, height (content units)
    uint64_t t0, t_live, last_rb, last_check, last_census, last_requery;
    unsigned gen;
    char err[400];                       // the first engine call of this step that failed
    bool mem_short;                      // phones: memory was short while shown and that was logged (again only after the room came back)
} pv_main_t;
static pv_main_t g_pws[PV_SLOTS];
static pv_main_t *g_pw_cur = &g_pws[0];   // the slot the main thread works on
static int g_pv_slot;                      // its index
#define PW (*g_pw_cur)

static struct {   // resolved once, at the first start
    int state;                           // 0 not tried, 1 ready, -1 unavailable (miss says what)
    char miss[400];
    Il2CppClass *Camera, *RenderTexture, *RectTransform, *Texture, *Graphic, *AnimationState, *Skeleton, *SkeletonData, *Animation, *Vector3, *UACD;
    Il2CppObject *tCamera, *tCanvas, *tSG, *tSA, *tUACD; uint32_t h_types[5];
    const MethodInfo *Beh_set_enabled, *Cam_get_main, *Comp_get_gameObject, *GO_get_layer, *GO_CreatePrimitive;
    Il2CppClass *CommandBuffer;   // drawing without a camera (all optional: the camera path remains)
    const MethodInfo *CB_ctor, *CB_set_name, *CB_Clear, *CB_SetRT, *CB_ClearRT, *CB_SetVP, *CB_DrawMesh, *CB_Release, *RTI_from_texture,
        *M4_Ortho, *Gfx_ExecuteCB, *MF_get_sharedMesh, *Ren_get_sharedMaterials, *Ren_set_forceRenderingOff, *Mesh_get_subMeshCount, *Cam_set_layerCullSpherical;
    FieldInfo *SR_updateWhenInvisible, *SR_updateMode;
    Il2CppClass *TrackEntry;      // the timeline (all optional: without them the animation plays, with no pause / seek / playhead)
    const MethodInfo *AS_GetCurrent, *AS_set_TimeScale, *TE_set_TrackTime, *TE_get_AnimationTime;
    bool timeline; char timeline_miss[160];
    const MethodInfo *GO_ctor, *GO_AddComponent, *GO_set_layer, *GO_get_transform, *TF_SetParent2, *TF_set_localPosition, *TF_set_localScale,
        *Obj_DontDestroyOnLoad, *RT_set_anchorMin, *RT_set_anchorMax, *RT_set_pivot, *RT_set_sizeDelta, *RT_set_anchoredPosition,
        *Cam_set_orthographic, *Cam_set_orthographicSize, *Cam_set_clearFlags, *Cam_set_backgroundColor, *Cam_set_cullingMask,
        *Cam_get_cullingMask, *Cam_set_targetTexture, *Cam_set_nearClipPlane, *Cam_set_farClipPlane, *Cam_set_depth,
        *Cam_get_allCameras, *Cam_set_allowHDR, *Cam_set_allowMSAA, *Cam_set_useOcclusionCulling,
        *RTex_ctor5, *RTex_ctor4, *RTex_Create, *RTex_Release, *RTex_IsCreated, *RTex_set_antiAliasing, *RTex_get_active, *RTex_set_active,
        *Tex_GetNativeTexturePtr, *Canvas_set_renderMode, *Canvas_set_worldCamera, *Canvas_set_planeDistance, *Canvas_get_rppu,
        *SDA_Create, *SDA_GetSkeletonData, *SD_get_Animations, *Anim_get_Name, *Anim_get_Duration,
        *SG_Add, *SG_get_AnimationState, *SG_get_Skeleton, *SG_set_UnscaledTime, *SG_get_IsValid,
        *SA_Add, *SA_get_AnimationState, *SR_get_Skeleton, *SA_set_UnscaledTime,
        *AS_SetAnimation, *AS_Update, *AS_Apply, *AS_ClearTrack, *Sk_SetToSetupPose, *Sk_UpdateWorldTransform, *Sk_GetBounds,
        *Tex2D_ReadPixels3, *Tex2D_GetWritable, *Res_FindAll, *Graphic_get_material, *Mat_get_shader, *GO_SetActive;
    FieldInfo *SG_additive, *SG_multiply, *SG_screen;
    bool sk42;   // the game runs Spine 4.2 or newer: Skeleton.UpdateWorldTransform takes how physics is applied, Skeleton.GetBounds a clipper (0.8.1)
} PR;

// ---- engine calls: the first failure of a step names the method and the exception, then the step's other calls are skipped
static void pv_fail_note(const char *what, const char *why) {   // recorded for the step's one FAILED line (pv_failed)
    if (!PW.err[0]) snprintf(PW.err, sizeof PW.err, "%s %s", what, why);
}
static Il2CppObject *pv_inv(const MethodInfo *m, void *self, void **args, const char *what, bool *ok) {
    if (!*ok) return NULL;
    if (!m) { pv_fail_note(what, "is missing in this build of the game"); *ok = false; return NULL; }
    if (!m->methodPointer) { pv_fail_note(what, "has no code in this build of the game"); *ok = false; return NULL; }
    Il2CppException *exc = NULL; Il2CppObject *r = il2cpp_runtime_invoke(m, self, args, &exc);
    if (exc) {
        char buf[600]; buf[0] = 0; il2cpp_format_exception(exc, buf, sizeof buf);
        char w[700]; snprintf(w, sizeof w, "threw: %s", buf); pv_fail_note(what, w); *ok = false; return NULL;
    }
    return r;
}
static Il2CppObject *pv_get(const MethodInfo *m, void *self, void **args, const char *what, bool *ok) {   // a call that must answer
    Il2CppObject *r = pv_inv(m, self, args, what, ok);
    if (*ok && !r) { pv_fail_note(what, "returned null"); *ok = false; }
    return r;
}
static Il2CppObject *pv_try(const MethodInfo *m, void *self, void **args, const char *what, bool *ok) {   // the preview can do without it: W
    *ok = false;
    if (!m || !m->methodPointer) return NULL;
    Il2CppException *exc = NULL; Il2CppObject *r = il2cpp_runtime_invoke(m, self, args, &exc);
    if (exc) { char buf[600]; buf[0] = 0; il2cpp_format_exception(exc, buf, sizeof buf); LOGC(1, "preview: %s threw: %s (going on without it)", what, buf); return NULL; }
    *ok = true;
    return r;
}
static void pv_opt(const MethodInfo *m, void *self, void **args, const char *what) { bool ok; pv_try(m, self, args, what, &ok); }
static Il2CppObject *pv_new(Il2CppClass *k, const MethodInfo *ctor, void **args, const char *what, bool *ok) {
    if (!*ok) return NULL;
    Il2CppObject *o = k ? il2cpp_object_new(k) : NULL;
    if (!o) { pv_fail_note(what, "could not be allocated (il2cpp_object_new)"); *ok = false; return NULL; }
    pv_inv(ctor, o, args, what, ok);
    return *ok ? o : NULL;
}
static void pv_keep(Il2CppObject *o) { if (o && PW.nkeep < PV_KEEP_MAX) PW.keep[PW.nkeep++] = il2cpp_gchandle_new(o, false); }
static Il2CppObject *pv_type(Il2CppClass *k) { return (k && il2cpp_class_get_type && il2cpp_type_get_object) ? il2cpp_type_get_object(il2cpp_class_get_type(k)) : NULL; }

// ---- published state
static void pv_publish(int state, int error, const char *reason) {
    pthread_mutex_lock(&PV.mu);
    if (PV.handle && PV.handle == PW.handle) {
        bd2ml_preview_status_t *s = &PV.st;
        s->state = state; s->error = error;
        snprintf(s->reason, sizeof s->reason, "%s", reason ? reason : "");
        snprintf(s->target, sizeof s->target, "%s", PW.name);
        snprintf(s->animation, sizeof s->animation, "%s", PW.anim);
        s->animations = PW.nanim; s->component = PW.phase >= PV_PH_SCENE || state == BD2ML_PREVIEW_LIVE ? (PW.cutscene ? 2 : 1) : 0;
        s->width = PW.w; s->height = PW.h; s->generation = PW.gen; s->metal = PV.native != NULL;
        s->census = PW.census; s->content_pct = PW.census ? PW.content : -1.0f; s->cleared_pct = PW.census ? PW.cleared : -1.0f;
        s->duration = PW.anim[0] ? PW.anim_dur : 0.0f; s->paused = PW.paused; s->timeline = PR.timeline;
        PV.time = PW.time;
    }
    pthread_mutex_unlock(&PV.mu);
}
static void pv_publish_time(void) {   // every live frame when the playhead moved: one mutex write
    pthread_mutex_lock(&PV.mu);
    if (PV.handle && PV.handle == PW.handle) PV.time = PW.time;
    pthread_mutex_unlock(&PV.mu);
}
static void pv_set_native(void *p) {
    pthread_mutex_lock(&PV.mu);
    PV.native = p; PW.gen++;
    if (PV.handle && PV.handle == PW.handle) { PV.st.generation = PW.gen; PV.st.metal = p != NULL; PV.st.width = PW.w; PV.st.height = PW.h; }
    pthread_mutex_unlock(&PV.mu);
}

// ---- resolve
static void pv_miss(const char *what) {
    size_t l = strlen(PR.miss);
    if (l + 8 < sizeof PR.miss) snprintf(PR.miss + l, sizeof PR.miss - l, "%s%s", l ? ", " : "", what);
}
static const MethodInfo *pv_m(Il2CppClass *k, const char *label, const char *name, int argc, bool need) {
    const MethodInfo *m = k ? il2cpp_class_get_method_from_name(k, name, argc) : NULL;
    if (!m && need) { char w[160]; snprintf(w, sizeof w, "%s.%s/%d", label, name, argc); pv_miss(w); }
    return m;
}
static const MethodInfo *pv_ms(Il2CppClass *k, const char *label, const char *name, int argc, const char **types, bool need) {
    const MethodInfo *m = k ? icon_method_exact(k, name, argc, types) : NULL;
    if (!m && need) { char w[160]; snprintf(w, sizeof w, "%s.%s(%s%s)", label, name, argc ? types[0] : "", argc > 1 ? ", ..." : ""); pv_miss(w); }
    return m;
}
static bool pv_resolve(void) {   // main thread, once
    if (PR.state) return PR.state > 0;
    PR.state = -1;
    const Il2CppImage *core = find_image("UnityEngine.CoreModule.dll"), *ui = find_image("UnityEngine.UI.dll"), *sc = find_image("spine-csharp.dll");
    if (!core || !ui || !sc) { snprintf(PR.miss, sizeof PR.miss, "assemblies: UnityEngine.CoreModule %s, UnityEngine.UI %s, spine-csharp %s", core ? "ok" : "MISSING", ui ? "ok" : "MISSING", sc ? "ok" : "MISSING"); goto out; }
    if (!il2cpp_class_get_type || !il2cpp_type_get_object || !il2cpp_object_get_class || !il2cpp_gchandle_get_target) { snprintf(PR.miss, sizeof PR.miss, "the il2cpp reflection API (class_get_type, type_get_object, object_get_class, gchandle_get_target)"); goto out; }
    if (!R.tweaks_ok || !R.GameObject || !R.Transform || !R.Canvas || !R.Object_Destroy1) { snprintf(PR.miss, sizeof PR.miss, "the scene classes (GameObject, Transform, Canvas, Object.Destroy) or the frame tick"); goto out; }
    PR.Camera = il2cpp_class_from_name(core, "UnityEngine", "Camera"); PR.RenderTexture = il2cpp_class_from_name(core, "UnityEngine", "RenderTexture");
    PR.RectTransform = il2cpp_class_from_name(core, "UnityEngine", "RectTransform"); PR.Texture = il2cpp_class_from_name(core, "UnityEngine", "Texture");
    PR.Graphic = il2cpp_class_from_name(ui, "UnityEngine.UI", "Graphic");
    PR.AnimationState = il2cpp_class_from_name(sc, "Spine", "AnimationState"); PR.Skeleton = il2cpp_class_from_name(sc, "Spine", "Skeleton");
    PR.SkeletonData = il2cpp_class_from_name(sc, "Spine", "SkeletonData"); PR.Animation = il2cpp_class_from_name(sc, "Spine", "Animation");
    if (!PR.Camera) pv_miss("class UnityEngine.Camera");
    if (!PR.RenderTexture) pv_miss("class UnityEngine.RenderTexture");
    if (!PR.RectTransform) pv_miss("class UnityEngine.RectTransform");
    if (!PR.Texture) pv_miss("class UnityEngine.Texture");
    if (!PR.AnimationState || !PR.Skeleton || !PR.SkeletonData || !PR.Animation) pv_miss("classes Spine.AnimationState / Skeleton / SkeletonData / Animation");
    if (PR.miss[0]) goto out;
    { const char *t[] = { "System.String" }; PR.GO_ctor = pv_ms(R.GameObject, "GameObject", ".ctor", 1, t, true); }
    { const char *t[] = { "System.Type" }; PR.GO_AddComponent = pv_ms(R.GameObject, "GameObject", "AddComponent", 1, t, true); }
    PR.GO_set_layer = pv_m(R.GameObject, "GameObject", "set_layer", 1, true); PR.GO_get_transform = R.GameObject_get_transform; PR.GO_SetActive = R.GameObject_SetActive;
    { const char *t[] = { "UnityEngine.Transform", "System.Boolean" }; PR.TF_SetParent2 = pv_ms(R.Transform, "Transform", "SetParent", 2, t, true); }
    PR.TF_set_localPosition = R.Transform_set_localPosition; PR.TF_set_localScale = R.Transform_set_localScale;
    PR.Obj_DontDestroyOnLoad = pv_m(R.Object, "Object", "DontDestroyOnLoad", 1, false);
    PR.RT_set_anchorMin = pv_m(PR.RectTransform, "RectTransform", "set_anchorMin", 1, true); PR.RT_set_anchorMax = pv_m(PR.RectTransform, "RectTransform", "set_anchorMax", 1, true);
    PR.RT_set_pivot = pv_m(PR.RectTransform, "RectTransform", "set_pivot", 1, true); PR.RT_set_sizeDelta = pv_m(PR.RectTransform, "RectTransform", "set_sizeDelta", 1, true);
    PR.RT_set_anchoredPosition = pv_m(PR.RectTransform, "RectTransform", "set_anchoredPosition", 1, true);
    PR.Cam_set_orthographic = pv_m(PR.Camera, "Camera", "set_orthographic", 1, true); PR.Cam_set_orthographicSize = pv_m(PR.Camera, "Camera", "set_orthographicSize", 1, true);
    PR.Cam_set_clearFlags = pv_m(PR.Camera, "Camera", "set_clearFlags", 1, true); PR.Cam_set_backgroundColor = pv_m(PR.Camera, "Camera", "set_backgroundColor", 1, true);
    PR.Cam_set_cullingMask = pv_m(PR.Camera, "Camera", "set_cullingMask", 1, true); PR.Cam_get_cullingMask = pv_m(PR.Camera, "Camera", "get_cullingMask", 0, false);
    PR.Cam_set_targetTexture = pv_m(PR.Camera, "Camera", "set_targetTexture", 1, true); PR.Cam_set_nearClipPlane = pv_m(PR.Camera, "Camera", "set_nearClipPlane", 1, true);
    PR.Cam_set_farClipPlane = pv_m(PR.Camera, "Camera", "set_farClipPlane", 1, true); PR.Cam_set_depth = pv_m(PR.Camera, "Camera", "set_depth", 1, false);
    PR.Cam_get_allCameras = pv_m(PR.Camera, "Camera", "get_allCameras", 0, false); PR.Cam_set_allowHDR = pv_m(PR.Camera, "Camera", "set_allowHDR", 1, false);
    PR.Cam_set_allowMSAA = pv_m(PR.Camera, "Camera", "set_allowMSAA", 1, false); PR.Cam_set_useOcclusionCulling = pv_m(PR.Camera, "Camera", "set_useOcclusionCulling", 1, false);
    { const char *t5[] = { "System.Int32", "System.Int32", "System.Int32", "UnityEngine.RenderTextureFormat", "UnityEngine.RenderTextureReadWrite" };
      const char *t4[] = { "System.Int32", "System.Int32", "System.Int32", "UnityEngine.RenderTextureFormat" };
      PR.RTex_ctor5 = pv_ms(PR.RenderTexture, "RenderTexture", ".ctor", 5, t5, false); PR.RTex_ctor4 = pv_ms(PR.RenderTexture, "RenderTexture", ".ctor", 4, t4, false);
      if (!PR.RTex_ctor5 && !PR.RTex_ctor4) pv_miss("RenderTexture(int, int, int, RenderTextureFormat[, RenderTextureReadWrite])"); }
    PR.RTex_Create = pv_m(PR.RenderTexture, "RenderTexture", "Create", 0, true); PR.RTex_Release = pv_m(PR.RenderTexture, "RenderTexture", "Release", 0, false);
    PR.RTex_IsCreated = pv_m(PR.RenderTexture, "RenderTexture", "IsCreated", 0, false); PR.RTex_set_antiAliasing = pv_m(PR.RenderTexture, "RenderTexture", "set_antiAliasing", 1, false);
    PR.RTex_get_active = pv_m(PR.RenderTexture, "RenderTexture", "get_active", 0, false); PR.RTex_set_active = pv_m(PR.RenderTexture, "RenderTexture", "set_active", 1, false);
    PR.Tex_GetNativeTexturePtr = pv_m(PR.Texture, "Texture", "GetNativeTexturePtr", 0, false);
    PR.Canvas_set_renderMode = pv_m(R.Canvas, "Canvas", "set_renderMode", 1, true); PR.Canvas_set_worldCamera = pv_m(R.Canvas, "Canvas", "set_worldCamera", 1, true);
    PR.Canvas_set_planeDistance = pv_m(R.Canvas, "Canvas", "set_planeDistance", 1, true); PR.Canvas_get_rppu = pv_m(R.Canvas, "Canvas", "get_referencePixelsPerUnit", 0, false);
    { const char *t[] = { "UnityEngine.TextAsset", "Spine.Unity.AtlasAssetBase[]", "System.Boolean", "System.Single" }; PR.SDA_Create = pv_ms(R.SkeletonDataAsset, "SkeletonDataAsset", "CreateRuntimeInstance", 4, t, true); }
    PR.SDA_GetSkeletonData = pv_m(R.SkeletonDataAsset, "SkeletonDataAsset", "GetSkeletonData", 1, true);
    PR.SD_get_Animations = pv_m(PR.SkeletonData, "SkeletonData", "get_Animations", 0, true);
    PR.Anim_get_Name = pv_m(PR.Animation, "Animation", "get_Name", 0, true); PR.Anim_get_Duration = pv_m(PR.Animation, "Animation", "get_Duration", 0, true);
    { const char *t[] = { "UnityEngine.GameObject", "Spine.Unity.SkeletonDataAsset", "UnityEngine.Material" }; PR.SG_Add = pv_ms(R.SkeletonGraphic, "SkeletonGraphic", "AddSkeletonGraphicComponent", 3, t, true); }
    PR.SG_get_AnimationState = pv_m(R.SkeletonGraphic, "SkeletonGraphic", "get_AnimationState", 0, true); PR.SG_get_Skeleton = pv_m(R.SkeletonGraphic, "SkeletonGraphic", "get_Skeleton", 0, true);
    PR.SG_set_UnscaledTime = pv_m(R.SkeletonGraphic, "SkeletonGraphic", "set_UnscaledTime", 1, false); PR.SG_get_IsValid = R.SkeletonGraphic_get_IsValid;
    { const char *t[] = { "UnityEngine.GameObject", "Spine.Unity.SkeletonDataAsset", "System.Boolean" }; PR.SA_Add = pv_ms(R.SkeletonAnimation, "SkeletonAnimation", "AddToGameObject", 3, t, true); }
    PR.SA_get_AnimationState = pv_m(R.SkeletonAnimation, "SkeletonAnimation", "get_AnimationState", 0, true); PR.SR_get_Skeleton = pv_m(R.SkeletonRenderer, "SkeletonRenderer", "get_Skeleton", 0, true);
    PR.SA_set_UnscaledTime = pv_m(R.SkeletonAnimation, "SkeletonAnimation", "set_UnscaledTime", 1, false);
    { const char *t[] = { "System.Int32", "System.String", "System.Boolean" }; PR.AS_SetAnimation = pv_ms(PR.AnimationState, "AnimationState", "SetAnimation", 3, t, true); }
    PR.AS_Update = pv_m(PR.AnimationState, "AnimationState", "Update", 1, true); PR.AS_Apply = pv_m(PR.AnimationState, "AnimationState", "Apply", 1, true);
    PR.AS_ClearTrack = pv_m(PR.AnimationState, "AnimationState", "ClearTrack", 1, true);
    // Spine 4.2 changed two of the skeleton's methods (0.8.1): UpdateWorldTransform() became UpdateWorldTransform(Physics),
    // and GetBounds got a sixth parameter, a clipper that may be null. 4.1 has a one-parameter UpdateWorldTransform(Bone)
    // of its own, so which one is meant goes by the Spine the game runs, not by what happens to be found.
    PR.sk42 = bd2_game_spine() >= 402;
    PR.Sk_SetToSetupPose = pv_m(PR.Skeleton, "Skeleton", "SetToSetupPose", 0, true); PR.Sk_UpdateWorldTransform = pv_m(PR.Skeleton, "Skeleton", "UpdateWorldTransform", PR.sk42 ? 1 : 0, true);
    PR.Sk_GetBounds = pv_m(PR.Skeleton, "Skeleton", "GetBounds", PR.sk42 ? 6 : 5, true);
    PR.TrackEntry = il2cpp_class_from_name(sc, "Spine", "TrackEntry");
    PR.AS_GetCurrent = pv_m(PR.AnimationState, "AnimationState", "GetCurrent", 1, false); PR.AS_set_TimeScale = pv_m(PR.AnimationState, "AnimationState", "set_TimeScale", 1, false);
    PR.TE_set_TrackTime = pv_m(PR.TrackEntry, "TrackEntry", "set_TrackTime", 1, false); PR.TE_get_AnimationTime = pv_m(PR.TrackEntry, "TrackEntry", "get_AnimationTime", 0, false);
    { const char *nm[] = { "AnimationState.GetCurrent", "AnimationState.set_TimeScale", "TrackEntry.set_TrackTime", "TrackEntry.get_AnimationTime" };
      const MethodInfo *ms[] = { PR.AS_GetCurrent, PR.AS_set_TimeScale, PR.TE_set_TrackTime, PR.TE_get_AnimationTime };
      PR.timeline_miss[0] = 0;
      for (int i = 0; i < 4; i++) if (!ms[i] || !ms[i]->methodPointer) { size_t l = strlen(PR.timeline_miss); snprintf(PR.timeline_miss + l, sizeof PR.timeline_miss - l, "%s%s", l ? ", " : "", nm[i]); }
      PR.timeline = !PR.timeline_miss[0]; }
    { const char *t[] = { "UnityEngine.Rect", "System.Int32", "System.Int32" }; PR.Tex2D_ReadPixels3 = pv_ms(R.Texture2D, "Texture2D", "ReadPixels", 3, t, false); }
    PR.Tex2D_GetWritable = pv_m(R.Texture2D, "Texture2D", "GetWritableImageData", 1, false);
    { const char *t[] = { "System.Type" }; PR.Res_FindAll = R.Resources ? pv_ms(R.Resources, "Resources", "FindObjectsOfTypeAll", 1, t, false) : NULL; }
    PR.Graphic_get_material = pv_m(PR.Graphic, "Graphic", "get_material", 0, false); PR.Mat_get_shader = pv_m(R.Material, "Material", "get_shader", 0, false);
    PR.SG_additive = il2cpp_class_get_field_from_name(R.SkeletonGraphic, "additiveMaterial"); PR.SG_multiply = il2cpp_class_get_field_from_name(R.SkeletonGraphic, "multiplyMaterial");
    PR.SG_screen = il2cpp_class_get_field_from_name(R.SkeletonGraphic, "screenMaterial");
    PR.Beh_set_enabled = R.Behaviour ? pv_m(R.Behaviour, "Behaviour", "set_enabled", 1, false) : NULL;
    PR.Cam_get_main = pv_m(PR.Camera, "Camera", "get_main", 0, false);
    PR.Comp_get_gameObject = R.Component_get_gameObject; PR.GO_get_layer = pv_m(R.GameObject, "GameObject", "get_layer", 0, false);
    PR.GO_CreatePrimitive = pv_m(R.GameObject, "GameObject", "CreatePrimitive", 1, false);
    { PR.CommandBuffer = il2cpp_class_from_name(core, "UnityEngine.Rendering", "CommandBuffer");
      Il2CppClass *rti = il2cpp_class_from_name(core, "UnityEngine.Rendering", "RenderTargetIdentifier"), *m4 = il2cpp_class_from_name(core, "UnityEngine", "Matrix4x4"),
                  *gfx = il2cpp_class_from_name(core, "UnityEngine", "Graphics"), *mfk = il2cpp_class_from_name(core, "UnityEngine", "MeshFilter"),
                  *ren = il2cpp_class_from_name(core, "UnityEngine", "Renderer"), *mesh = il2cpp_class_from_name(core, "UnityEngine", "Mesh");
      Il2CppClass *cbk = PR.CommandBuffer;
      PR.CB_ctor = pv_m(cbk, "CommandBuffer", ".ctor", 0, false); PR.CB_set_name = pv_m(cbk, "CommandBuffer", "set_name", 1, false);
      PR.CB_Clear = pv_m(cbk, "CommandBuffer", "Clear", 0, false); PR.CB_Release = pv_m(cbk, "CommandBuffer", "Release", 0, false);
      { const char *t[] = { "UnityEngine.Rendering.RenderTargetIdentifier" }; PR.CB_SetRT = pv_ms(cbk, "CommandBuffer", "SetRenderTarget", 1, t, false); }
      { const char *t[] = { "System.Boolean", "System.Boolean", "UnityEngine.Color" }; PR.CB_ClearRT = pv_ms(cbk, "CommandBuffer", "ClearRenderTarget", 3, t, false); }
      { const char *t[] = { "UnityEngine.Matrix4x4", "UnityEngine.Matrix4x4" }; PR.CB_SetVP = pv_ms(cbk, "CommandBuffer", "SetViewProjectionMatrices", 2, t, false); }
      { const char *t[] = { "UnityEngine.Mesh", "UnityEngine.Matrix4x4", "UnityEngine.Material", "System.Int32", "System.Int32" }; PR.CB_DrawMesh = pv_ms(cbk, "CommandBuffer", "DrawMesh", 5, t, false); }
      { const char *t[] = { "UnityEngine.Texture" }; PR.RTI_from_texture = pv_ms(rti, "RenderTargetIdentifier", "op_Implicit", 1, t, false); }
      PR.M4_Ortho = pv_m(m4, "Matrix4x4", "Ortho", 6, false);
      { const char *t[] = { "UnityEngine.Rendering.CommandBuffer" }; PR.Gfx_ExecuteCB = pv_ms(gfx, "Graphics", "ExecuteCommandBuffer", 1, t, false); }
      PR.MF_get_sharedMesh = pv_m(mfk, "MeshFilter", "get_sharedMesh", 0, false); PR.Ren_get_sharedMaterials = pv_m(ren, "Renderer", "get_sharedMaterials", 0, false);
      PR.Ren_set_forceRenderingOff = pv_m(ren, "Renderer", "set_forceRenderingOff", 1, false); PR.Mesh_get_subMeshCount = pv_m(mesh, "Mesh", "get_subMeshCount", 0, false);
      PR.Cam_set_layerCullSpherical = pv_m(PR.Camera, "Camera", "set_layerCullSpherical", 1, false);
      PR.SR_updateWhenInvisible = il2cpp_class_get_field_from_name(R.SkeletonRenderer, "updateWhenInvisible"); PR.SR_updateMode = il2cpp_class_get_field_from_name(R.SkeletonRenderer, "updateMode"); }
    PR.Vector3 = il2cpp_class_from_name(core, "UnityEngine", "Vector3");
    { const Il2CppImage *urp = find_image("Unity.RenderPipelines.Universal.Runtime.dll");   // URP: the camera's additional data (optional)
      PR.UACD = urp ? il2cpp_class_from_name(urp, "UnityEngine.Rendering.Universal", "UniversalAdditionalCameraData") : NULL; }
    if (PR.miss[0]) goto out;
    PR.tCamera = pv_type(PR.Camera); PR.tCanvas = pv_type(R.Canvas); PR.tSG = pv_type(R.SkeletonGraphic); PR.tSA = pv_type(R.SkeletonAnimation); PR.tUACD = pv_type(PR.UACD);
    if (!PR.tCamera || !PR.tCanvas) { snprintf(PR.miss, sizeof PR.miss, "the System.Type objects of Camera / Canvas"); goto out; }
    Il2CppObject *types[5] = { PR.tCamera, PR.tCanvas, PR.tSG, PR.tSA, PR.tUACD };
    for (int i = 0; i < 5; i++) if (types[i]) PR.h_types[i] = il2cpp_gchandle_new(types[i], false);
    PR.state = 1;
out:
    if (PR.state > 0)
        LOG(SPINE, "preview: ready (%s; readback %s, native texture %s, game material lookup %s, URP camera data %s, timeline %s%s%s)",
            PR.CB_ctor && PR.CB_SetRT && PR.CB_ClearRT && PR.CB_SetVP && PR.CB_DrawMesh && PR.RTI_from_texture && PR.M4_Ortho && PR.Gfx_ExecuteCB && PR.MF_get_sharedMesh && PR.Ren_get_sharedMaterials
              ? (PR.Ren_set_forceRenderingOff ? "command buffer, camera as fallback" : "command buffer (no forceRenderingOff: kept apart by distance), camera as fallback") : "camera only: the command-buffer API is incomplete",
            PR.Tex2D_ReadPixels3 && PR.RTex_set_active ? (PR.Tex2D_GetWritable ? "ReadPixels + GetWritableImageData" : "ReadPixels + GetRawTextureData") : "unavailable",
            PR.Tex_GetNativeTexturePtr ? "Texture.GetNativeTexturePtr" : "unavailable", PR.Res_FindAll && PR.Graphic_get_material && PR.Mat_get_shader ? "on" : "off",
            PR.UACD ? "UniversalAdditionalCameraData" : "none (not URP?)",
            PR.timeline ? "on" : "off (missing: ", PR.timeline ? "" : PR.timeline_miss, PR.timeline ? "" : ")");
    else LOGE(SPINE, "preview: unavailable in this game build: %s", PR.miss);
    return PR.state > 0;
}

// ---- lookups through an object's class and its parents (diagnostics, game objects of unknown subclasses)
static const MethodInfo *pv_find(Il2CppClass *k, const char *name, int argc) {
    for (int d = 0; k && d < 16; d++, k = il2cpp_class_get_parent ? il2cpp_class_get_parent(k) : NULL) {
        const MethodInfo *m = il2cpp_class_get_method_from_name(k, name, argc); if (m) return m;
    }
    return NULL;
}
static Il2CppObject *pv_q(Il2CppObject *o, const char *name, int argc, void **args, bool *ok) {   // o.name(args); *ok false when missing or it threw (W)
    *ok = false; if (!o) return NULL;
    const MethodInfo *m = pv_find(il2cpp_object_get_class(o), name, argc); if (!m) return NULL;
    char what[128]; snprintf(what, sizeof what, "%s.%s", il2cpp_class_get_name ? il2cpp_class_get_name(il2cpp_object_get_class(o)) : "?", name);
    return pv_try(m, o, args, what, ok);
}
static int pv_qi(Il2CppObject *o, const char *name, int dflt) { bool ok; Il2CppObject *v = pv_q(o, name, 0, NULL, &ok); return ok && v ? unbox_i32(v) : dflt; }
static int pv_qb(Il2CppObject *o, const char *name) { bool ok; Il2CppObject *v = pv_q(o, name, 0, NULL, &ok); return ok && v ? (*(bool *)il2cpp_object_unbox(v) ? 1 : 0) : -1; }
static bool pv_qn(Il2CppObject *o, const char *name, float *out, int n) {   // a value-type getter: n floats (Vector2/3, Rect, Bounds, Color)
    bool ok; Il2CppObject *v = pv_q(o, name, 0, NULL, &ok); if (!ok || !v) return false;
    memcpy(out, il2cpp_object_unbox(v), (size_t)n * sizeof(float)); return true;
}
static Il2CppObject *pv_qo(Il2CppObject *o, const char *name) { bool ok; Il2CppObject *v = pv_q(o, name, 0, NULL, &ok); return ok ? v : NULL; }
static void pv_kv(char *b, size_t cap, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static void pv_kv(char *b, size_t cap, const char *fmt, ...) {
    size_t l = strlen(b); if (l + 4 >= cap) return;
    if (l) { b[l++] = ' '; b[l] = 0; }
    va_list ap; va_start(ap, fmt); vsnprintf(b + l, cap - l, fmt, ap); va_end(ap);
}
static void pv_name_of(Il2CppObject *o, char *out, size_t cap) { if (o && obj_alive(o)) obj_name_utf8(o, out, cap); else snprintf(out, cap, "null"); }

// ---- small helpers
static float pv_f32(Il2CppObject *boxed) { return boxed ? *(float *)il2cpp_object_unbox(boxed) : 0.0f; }
static bool pv_b(Il2CppObject *boxed) { return boxed && *(bool *)il2cpp_object_unbox(boxed); }
static Il2CppObject *pv_go(const char *name, Il2CppObject *parent_tf, Il2CppObject **tf_out, bool *ok) {   // new GameObject(name) on our layer, under parent_tf
    Il2CppString *s = il2cpp_string_new(name); void *a[1] = { s };
    Il2CppObject *go = pv_new(R.GameObject, PR.GO_ctor, a, "new GameObject(string)", ok); if (!go) return NULL;
    pv_keep(go);
    int32_t layer = PW.layer; void *la[1] = { &layer }; pv_inv(PR.GO_set_layer, go, la, "GameObject.set_layer", ok);
    Il2CppObject *tf = pv_get(PR.GO_get_transform, go, NULL, "GameObject.get_transform", ok); pv_keep(tf);
    if (parent_tf && tf) { bool stays = false; void *pa[2] = { parent_tf, &stays }; pv_inv(PR.TF_SetParent2, tf, pa, "Transform.SetParent(Transform, false)", ok); }
    if (tf_out) *tf_out = tf;
    return *ok ? go : NULL;
}
static void pv_set3(const MethodInfo *m, Il2CppObject *o, float x, float y, float z, const char *what, bool *ok) { float v[3] = { x, y, z }; void *a[1] = { v }; pv_inv(m, o, a, what, ok); }
static void pv_set2(const MethodInfo *m, Il2CppObject *o, float x, float y, const char *what, bool *ok) { float v[2] = { x, y }; void *a[1] = { v }; pv_inv(m, o, a, what, ok); }
static void pv_setf(const MethodInfo *m, Il2CppObject *o, float f, const char *what, bool *ok) { void *a[1] = { &f }; pv_inv(m, o, a, what, ok); }
static void pv_seti(const MethodInfo *m, Il2CppObject *o, int32_t i, const char *what, bool *ok) { void *a[1] = { &i }; pv_inv(m, o, a, what, ok); }
static void pv_setb(const MethodInfo *m, Il2CppObject *o, bool b, const char *what) { void *a[1] = { &b }; pv_opt(m, o, a, what); }
static void pv_destroy(Il2CppObject *o, const char *what) { if (o && obj_alive(o)) { void *a[1] = { o }; invoke_noexc(R.Object_Destroy1, NULL, a, what); } }

// The game's own part of a target for a mod that brings only its skeleton or only its atlas: a live replacement
// record of the target (the asset was swapped this session) still holds the vanilla objects.
static bool pv_vanilla_parts(const char *name, Il2CppObject **json, Il2CppArray **atlas) {
    bool found = false;
    bd2_lock();
    for (int i = 0; i < g_rec_n && !found; i++) {
        record_t *r = &g_rec[i];
        if (strcasecmp(r->mod, name) != 0 || record_dead(r)) continue;
        Il2CppObject *j = r->json ? vanilla_target(r->h_json, r->json, r->weak) : NULL;
        Il2CppArray *a = r->atlas ? (Il2CppArray *)vanilla_target(r->h_atlas, (Il2CppObject *)r->atlas, r->weak) : NULL;
        if (j || a) { *json = j; *atlas = a; found = true; }
    }
    bd2_unlock();
    return found;
}

// A layer no game camera draws (31 down to 8; layers 0-7 are Unity's own); 31 when every one is drawn somewhere (the
// preview then relies on its distance from the game's scene).
static int pv_pick_layer(bool *free_layer) {
    *free_layer = false;
    uint32_t used = 0; int ncam = 0;
    bool ok;
    Il2CppArray *cams = (Il2CppArray *)pv_try(PR.Cam_get_allCameras, NULL, NULL, "Camera.get_allCameras", &ok);
    if (!ok) return 31;
    for (uintptr_t i = 0; cams && i < cams->max_length; i++) {
        Il2CppObject *c = ((Il2CppObject **)ARRAY_DATA(cams))[i]; if (!c) continue;
        Il2CppObject *m = pv_try(PR.Cam_get_cullingMask, c, NULL, "Camera.get_cullingMask", &ok);
        if (!ok) { used = 0xFFFFFFFFu; break; }
        used |= (uint32_t)(m ? unbox_i32(m) : -1); ncam++;
    }
    (void)ncam;
    for (int l = 31; l >= 8; l--) if (!(used & (1u << l))) { *free_layer = true; return l; }
    return 31;
}

// The game's own Spine component of the same kind in a loaded scene (a SkeletonGraphic that has a canvas, a
// SkeletonAnimation that is active): the preview takes its layer (which the game's renderer certainly draws -- a URP
// renderer can filter layers), for a SkeletonGraphic its material (and blend-mode materials) and the camera that draws
// its canvas, whose URP renderer the preview camera then uses. A SkeletonGraphic whose material's shader is "Spine/..."
// is preferred. Nothing found: a material of Shader.Find("Spine/SkeletonGraphic" or "... Tint Black"), else the canvas
// default (UI/Default), and the layer from the camera survey.
static Il2CppObject *pv_scan_game(bool animation, Il2CppObject **mat_out, Il2CppObject **canvas_out, char *shader, size_t cap) {
    Il2CppObject *type = animation ? PR.tSA : PR.tSG;
    *mat_out = *canvas_out = NULL; shader[0] = 0;
    if (!PR.Res_FindAll || !type) return NULL;
    bool ok; void *a[1] = { type };
    Il2CppArray *all = (Il2CppArray *)pv_try(PR.Res_FindAll, NULL, a, animation ? "Resources.FindObjectsOfTypeAll(SkeletonAnimation)" : "Resources.FindObjectsOfTypeAll(SkeletonGraphic)", &ok);
    Il2CppObject *pick = NULL;
    for (uintptr_t i = 0; all && i < all->max_length && i < 600; i++) {
        Il2CppObject *g = ((Il2CppObject **)ARRAY_DATA(all))[i];
        if (!g || preview_comp(g) || !obj_alive(g)) continue;
        Il2CppObject *go = pv_qo(g, "get_gameObject"); if (!go || pv_qb(go, "get_activeInHierarchy") != 1) continue;   // prefabs and hidden objects say nothing
        if (animation) return g;
        Il2CppObject *canvas = pv_qo(g, "get_canvas"); if (!canvas) continue;
        bool k; Il2CppObject *m = pv_try(PR.Graphic_get_material, g, NULL, "Graphic.get_material", &k);
        Il2CppObject *sh = m && k && PR.Mat_get_shader ? pv_try(PR.Mat_get_shader, m, NULL, "Material.get_shader", &k) : NULL;
        char shn[96] = ""; if (sh) obj_name_utf8(sh, shn, sizeof shn);
        bool spine = strstr(shn, "Spine") != NULL;
        if (!pick || (spine && !strstr(shader, "Spine"))) { pick = g; *mat_out = m; *canvas_out = canvas; snprintf(shader, cap, "%s", shn); }
        if (spine) break;
    }
    return pick;
}
static void pv_borrow(void) {
    PW.borrow_layer = -1; PW.borrow_name[0] = 0; PW.borrow_mat = PW.borrow_add = PW.borrow_mul = PW.borrow_scr = PW.borrow_cam = NULL;
    PW.matdesc[0] = 0;
    Il2CppObject *mat, *canvas; char shader[96];
    Il2CppObject *sa = PW.cutscene ? pv_scan_game(true, &mat, &canvas, shader, sizeof shader) : NULL;
    Il2CppObject *sg = pv_scan_game(false, &mat, &canvas, shader, sizeof shader);   // a cutscene without a playing one: the layer of a SkeletonGraphic
    Il2CppObject *pick = sa ? sa : sg;
    if (!pick) return;
    Il2CppObject *go = pv_qo(pick, "get_gameObject");
    PW.borrow_layer = go ? pv_qi(go, "get_layer", -1) : -1;
    char gn[80]; pv_name_of(go, gn, sizeof gn);
    snprintf(PW.borrow_name, sizeof PW.borrow_name, "%s '%s'", sa ? "SkeletonAnimation" : "SkeletonGraphic", gn);
    if (!sg) return;
    Il2CppObject *root = pv_qo(canvas, "get_rootCanvas"); if (!root) root = canvas;
    int mode = pv_qi(root, "get_renderMode", -1);
    PW.borrow_cam = mode == 0 ? NULL : pv_qo(root, "get_worldCamera");   // ScreenSpaceOverlay canvases have no camera
    if (PW.cutscene) return;   // SkeletonAnimation draws with the mod's atlas materials, as in the game
    PW.borrow_mat = mat;
    if (PR.SG_additive) il2cpp_field_get_value(sg, PR.SG_additive, &PW.borrow_add);
    if (PR.SG_multiply) il2cpp_field_get_value(sg, PR.SG_multiply, &PW.borrow_mul);
    if (PR.SG_screen) il2cpp_field_get_value(sg, PR.SG_screen, &PW.borrow_scr);
    char mn[96]; pv_name_of(mat, mn, sizeof mn);
    snprintf(PW.matdesc, sizeof PW.matdesc, "material '%s' (%s) of the game's %s (canvas %s)", mn, shader[0] ? shader : "?", PW.borrow_name,
             mode == 0 ? "ScreenSpaceOverlay" : mode == 1 ? "ScreenSpaceCamera" : mode == 2 ? "WorldSpace" : "?");
}
// URP (camera fallback only). The preview camera gets a UniversalAdditionalCameraData explicitly (render type Base, no
// post-processing, no colour / depth textures, the pipeline's default renderer).
static void pv_urp_setup(Il2CppObject *camgo) {
    PW.urpdesc[0] = 0;
    if (!PR.tUACD) { snprintf(PW.urpdesc, sizeof PW.urpdesc, "no URP camera data class"); return; }
    bool ok; void *a[1] = { PR.tUACD };
    PW.uacd = pv_try(PR.GO_AddComponent, camgo, a, "GameObject.AddComponent(UniversalAdditionalCameraData)", &ok);
    if (!PW.uacd) { snprintf(PW.urpdesc, sizeof PW.urpdesc, "UniversalAdditionalCameraData not added"); return; }
    pv_keep(PW.uacd);
    int32_t base = 0; void *ra[1] = { &base }; bool k;
    pv_q(PW.uacd, "set_renderType", 1, ra, &k);
    bool off = false; void *oa[1] = { &off };
    pv_q(PW.uacd, "set_renderPostProcessing", 1, oa, &k); pv_q(PW.uacd, "set_requiresColorTexture", 1, oa, &k); pv_q(PW.uacd, "set_requiresDepthTexture", 1, oa, &k);
    int32_t def = -1; void *ia[1] = { &def }; pv_q(PW.uacd, "SetRenderer", 1, ia, &k);
    snprintf(PW.urpdesc, sizeof PW.urpdesc, "URP data added (Base, the pipeline's default renderer)");
}

// The control quad (renderer probe only): a CreatePrimitive(Quad) under the camera, on the preview's layer, a new
// UI/Default material in black at alpha 0.15 (barely visible, but alpha well above the clear colour's 1/255), over
// viewport x 0.05..0.25, y 0.1..0.9 -- away from the skeleton in the middle. A census counts it apart: drawn = this
// camera and renderer draw plain meshes; skeleton empty at the same time = the component's geometry is the problem.
static Il2CppObject *pv_control_material(void) {   // UI/Default in black at alpha 0.15
    if (PW.ctrl_mat) return PW.ctrl_mat;
    if (!ensure_shader()) return NULL;
    void *ma[1] = { R.spineShader }; bool ok; Il2CppObject *mat = il2cpp_object_new(R.Material);
    if (!mat) return NULL;
    pv_try(R.Material_ctor, mat, ma, "new Material(UI/Default)", &ok); if (!ok) return NULL;
    pv_keep(mat);
    float col[4] = { 0, 0, 0, 0.15f }; void *c1[1] = { col }; pv_q(mat, "set_color", 1, c1, &ok);
    PW.ctrl_mat = mat;
    return mat;
}
static void pv_control_add(void) {   // the camera path's control: an object under the camera
    if (PW.ctrl || !PR.GO_CreatePrimitive || !ensure_shader()) return;
    int32_t quad = 5 /* PrimitiveType.Quad */; void *a[1] = { &quad }; bool ok;
    Il2CppObject *go = pv_try(PR.GO_CreatePrimitive, NULL, a, "GameObject.CreatePrimitive(Quad)", &ok);
    if (!go) return;
    pv_keep(go); PW.ctrl = go;
    int32_t layer = PW.layer; void *la[1] = { &layer }; pv_q(go, "set_layer", 1, la, &ok);
    Il2CppObject *tf = pv_qo(go, "get_transform");
    if (tf) { bool stays = false; void *pa[2] = { PW.camtf, &stays }; pv_q(tf, "SetParent", 2, pa, &ok); }
    float osz = 5; pv_qn(PW.cam, "get_orthographicSize", &osz, 1);
    float vh = 2 * osz, vw = vh * (float)PW.w / (float)PW.h;
    if (tf) { float pos[3] = { -0.35f * vw, 0, 5 }, sc[3] = { 0.2f * vw, 0.8f * vh, 1 }; void *p1[1] = { pos }, *p2[1] = { sc }; pv_q(tf, "set_localPosition", 1, p1, &ok); pv_q(tf, "set_localScale", 1, p2, &ok); }
    Il2CppObject *mat = pv_control_material();
    if (mat) { Il2CppObject *mr = go_component(go, "MeshRenderer"); void *m1[1] = { mat }; if (mr) pv_q(mr, "set_sharedMaterial", 1, m1, &ok); }
}
static void pv_control_mesh(void) {   // the command buffer's control: Unity's built-in quad mesh, drawn in the strip
    if (PW.ctrl_mesh || !PR.GO_CreatePrimitive || !PR.MF_get_sharedMesh) return;
    int32_t quad = 5 /* PrimitiveType.Quad */; void *a[1] = { &quad }; bool ok;
    Il2CppObject *go = pv_try(PR.GO_CreatePrimitive, NULL, a, "GameObject.CreatePrimitive(Quad)", &ok);
    if (!go) return;
    Il2CppObject *mf = go_component(go, "MeshFilter");
    Il2CppObject *mesh = mf ? pv_try(PR.MF_get_sharedMesh, mf, NULL, "MeshFilter.get_sharedMesh", &ok) : NULL;
    bool off = false; void *oa[1] = { &off }; pv_try(PR.GO_SetActive, go, oa, "GameObject.SetActive(false)", &ok);
    pv_destroy(go, "Object.Destroy(quad GameObject)");
    if (mesh && pv_control_material()) { pv_keep(mesh); PW.ctrl_mesh = mesh; }
}
static void pv_control_remove(void) {
    if (PW.ctrl) pv_destroy(PW.ctrl, "Object.Destroy(control quad)");
    if (PW.ctrl_mat) pv_destroy(PW.ctrl_mat, "Object.Destroy(control material)");
    PW.ctrl = PW.ctrl_mat = PW.ctrl_mesh = NULL;   // the mesh is Unity's built-in quad: never destroyed
}
// The render texture: w x h ARGB32, depth 24, colour space as the project's (RenderTextureReadWrite.Default), created now.
static Il2CppObject *pv_make_rt(int w, int h, bool *ok) {
    int32_t W = w, H = h, depth = 24, fmt = 0 /* RenderTextureFormat.ARGB32 */, rw = 0 /* RenderTextureReadWrite.Default */;
    Il2CppObject *rt;
    if (PR.RTex_ctor5) { void *a[5] = { &W, &H, &depth, &fmt, &rw }; rt = pv_new(PR.RenderTexture, PR.RTex_ctor5, a, "new RenderTexture(w, h, 24, ARGB32, Default)", ok); }
    else { void *a[4] = { &W, &H, &depth, &fmt }; rt = pv_new(PR.RenderTexture, PR.RTex_ctor4, a, "new RenderTexture(w, h, 24, ARGB32)", ok); }
    if (!rt) return NULL;
    int32_t aa = 1; void *aaa[1] = { &aa }; pv_opt(PR.RTex_set_antiAliasing, rt, aaa, "RenderTexture.set_antiAliasing");
    set_object_name(rt, "bd2ml preview");
    if (!pv_b(pv_get(PR.RTex_Create, rt, NULL, "RenderTexture.Create", ok)) && *ok) { pv_fail_note("RenderTexture.Create", "returned false"); *ok = false; }
    if (!*ok) { pv_destroy(rt, "Object.Destroy(RenderTexture)"); return NULL; }
    return rt;
}
static void pv_free_rt(Il2CppObject *rt, uint32_t h) {
    if (rt && obj_alive(rt)) { bool ok = true; pv_inv(PR.RTex_Release, rt, NULL, "RenderTexture.Release", &ok); pv_destroy(rt, "Object.Destroy(RenderTexture)"); }
    handle_free(h);
}
// The render texture's native texture: an id<MTLTexture> under Metal (checked through the Objective-C runtime before
// anyone sends it a message), else NULL -- the UI then reads pixels back.
static void *pv_native_raw(Il2CppObject *rt, bool *ok) {   // Texture.GetNativeTexturePtr, nothing checked
    Il2CppObject *bp = pv_try(PR.Tex_GetNativeTexturePtr, rt, NULL, "Texture.GetNativeTexturePtr", ok);
    return *ok && bp ? *(void **)il2cpp_object_unbox(bp) : NULL;
}
static void *pv_native_check(void *p);
static void *pv_native(Il2CppObject *rt) {
    PW.nativedesc[0] = 0;
    if (!PR.Tex_GetNativeTexturePtr) { snprintf(PW.nativedesc, sizeof PW.nativedesc, "none (Texture.GetNativeTexturePtr missing)"); return NULL; }
    bool ok; void *p = pv_native_raw(rt, &ok);
    PW.native_raw = p;
    if (!ok) { snprintf(PW.nativedesc, sizeof PW.nativedesc, "none (GetNativeTexturePtr threw)"); return NULL; }
    return pv_native_check(p);
}
static void *pv_native_check(void *p) {   // an id<MTLTexture>? (the Objective-C runtime answers before anyone sends it a message)
    if (!p) { snprintf(PW.nativedesc, sizeof PW.nativedesc, "none (GetNativeTexturePtr returned 0)"); return NULL; }
    if (!malloc_zone_from_ptr(p)) { snprintf(PW.nativedesc, sizeof PW.nativedesc, "%p, not an Objective-C object (not Metal?)", p); return NULL; }
    Class c = object_getClass((id)p);
    if (!c || !class_respondsToSelector(c, sel_registerName("pixelFormat")) || !class_respondsToSelector(c, sel_registerName("device")) || !class_respondsToSelector(c, sel_registerName("width"))) {
        snprintf(PW.nativedesc, sizeof PW.nativedesc, "%p of class %s, not an MTLTexture", p, c ? class_getName(c) : "?"); return NULL;
    }
    unsigned long tw = ((unsigned long (*)(id, SEL))objc_msgSend)((id)p, sel_registerName("width"));
    unsigned long th = ((unsigned long (*)(id, SEL))objc_msgSend)((id)p, sel_registerName("height"));
    unsigned long pf = ((unsigned long (*)(id, SEL))objc_msgSend)((id)p, sel_registerName("pixelFormat"));
    const char *pfn = pf == 80 ? "BGRA8Unorm" : pf == 81 ? "BGRA8Unorm_sRGB" : pf == 70 ? "RGBA8Unorm" : pf == 71 ? "RGBA8Unorm_sRGB" : "other";
    unsigned long fbo = class_respondsToSelector(c, sel_registerName("isFramebufferOnly")) ? ((unsigned long (*)(id, SEL))objc_msgSend)((id)p, sel_registerName("isFramebufferOnly")) & 0xff : 0;
    snprintf(PW.nativedesc, sizeof PW.nativedesc, "MTLTexture %p %lux%lu, pixel format %lu (%s)%s", p, tw, th, pf, pfn, fbo ? ", framebuffer-only" : "");
    return p;
}
// LIVE, main thread: ask for the native pointer again (at most every 250 ms unless forced). A different pointer than
// the one handed out (Unity made the texture lazily, or again) is checked, published with a new generation and logged.
static void pv_requery_native(bool force) {
    if (PW.phase != PV_PH_LIVE || !PW.rt || !PR.Tex_GetNativeTexturePtr || !obj_alive(PW.rt)) return;
    uint64_t now = rc_now_ms();
    if (!force && now - PW.last_requery < 250u) return;
    PW.last_requery = now;
    LOG_CTX(SPINE, PW.subj);
    bool ok; void *p = pv_native_raw(PW.rt, &ok);
    if (ok && p != PW.native_raw) {
        char before[200]; snprintf(before, sizeof before, "%s", PW.nativedesc);
        PW.native_raw = p;
        void *nat = pv_native_check(p);
        LOGC(1, "preview: native texture changed: %s -> %s", before, PW.nativedesc);
        pv_set_native(nat);
    }
    LOG_CTX_END();
}

// ---- the animation's bounds: setup pose, or the animation sampled at PV_SAMPLES times (union), in skeleton units
enum { SK_PHYSICS_NONE = 0, SK_PHYSICS_RESET = 1 };   // Spine.Skeleton.Physics (4.2): not applied / reset to the current pose
static void pv_update_world(int32_t physics, bool *ok) {   // Skeleton.UpdateWorldTransform, with 4.2's argument where the game has it
    void *a[1] = { &physics };
    pv_inv(PR.Sk_UpdateWorldTransform, PW.skel, PR.sk42 ? a : NULL, "Skeleton.UpdateWorldTransform", ok);
}
static bool pv_bounds_now(float out[4], bool *ok) {
    float x = 0, y = 0, w = 0, h = 0; Il2CppArray *vb = NULL; void *a[6] = { &x, &y, &w, &h, &vb, NULL };   // the sixth is 4.2's clipper: none
    pv_inv(PR.Sk_GetBounds, PW.skel, a, "Skeleton.GetBounds", ok);
    if (!*ok || !(w > 0) || !(h > 0) || !isfinite(x) || !isfinite(y) || !isfinite(w) || !isfinite(h)) return false;
    if (out[2] <= 0) { out[0] = x; out[1] = y; out[2] = w; out[3] = h; return true; }
    float x1 = fminf(out[0], x), y1 = fminf(out[1], y), x2 = fmaxf(out[0] + out[2], x + w), y2 = fmaxf(out[1] + out[3], y + h);
    out[0] = x1; out[1] = y1; out[2] = x2 - x1; out[3] = y2 - y1;
    return true;
}
static bool pv_sample_bounds(bool *ok) {
    float b[4] = { 0, 0, 0, 0 };
    int32_t track = 0; bool loop = true;
    Il2CppString *an = PW.anim[0] ? il2cpp_string_new(PW.anim) : NULL;
    if (an && PW.anim_dur > 0) {
        void *sa[3] = { &track, an, &loop }; pv_inv(PR.AS_SetAnimation, PW.state, sa, "AnimationState.SetAnimation(0, name, true)", ok);
        for (int i = 0; i <= PV_SAMPLES && *ok; i++) {
            float dt = i ? PW.anim_dur / PV_SAMPLES : 0.0f; void *ua[1] = { &dt };
            pv_inv(PR.AS_Update, PW.state, ua, "AnimationState.Update", ok);
            void *aa[1] = { PW.skel }; pv_inv(PR.AS_Apply, PW.state, aa, "AnimationState.Apply", ok);
            pv_update_world(SK_PHYSICS_NONE, ok);   // sampling poses for their bounds: physics stays out of it
            pv_bounds_now(b, ok);
        }
        void *ca[1] = { &track }; pv_inv(PR.AS_ClearTrack, PW.state, ca, "AnimationState.ClearTrack(0)", ok);
    }
    pv_inv(PR.Sk_SetToSetupPose, PW.skel, NULL, "Skeleton.SetToSetupPose", ok);
    pv_update_world(SK_PHYSICS_RESET, ok);          // back in the setup pose: physics starts from there
    if (b[2] <= 0) pv_bounds_now(b, ok);
    if (an) { void *sa[3] = { &track, an, &loop }; pv_get(PR.AS_SetAnimation, PW.state, sa, "AnimationState.SetAnimation(0, name, true)", ok); }
    if (!*ok) return false;
    if (b[2] <= 0) { pv_fail_note("Skeleton.GetBounds", "found nothing visible (no attachment in the pose)"); *ok = false; return false; }
    float scale = 1.0f;   // world units for SkeletonAnimation; the canvas mesh is skeleton units x referencePixelsPerUnit
    if (!PW.cutscene) { bool k; Il2CppObject *v = pv_try(PR.Canvas_get_rppu, PW.canvas, NULL, "Canvas.get_referencePixelsPerUnit", &k); scale = v && k ? pv_f32(v) : 100.0f; if (!(scale > 0)) scale = 100.0f; }
    PW.bx = b[0] * scale; PW.by = b[1] * scale; PW.bw = b[2] * scale; PW.bh = b[3] * scale;
    return true;
}

// ---- fit + view: the fitted frame F has the texture's aspect and holds the bounds with a margin; zoom z shows F / z
// around (cx, cy) in F's normalized coordinates (top-left origin, clamped so the view stays inside F)
static void pv_apply_view(bool *ok) {
    float aspect = (float)PW.w / (float)PW.h;
    float Fh = fmaxf(PW.bh, PW.bw / aspect) / PV_MARGIN, Fw = Fh * aspect;
    float z = PW.zoom < 1 ? 1 : PW.zoom > 8 ? 8 : PW.zoom;
    float lo = 0.5f / z, hi = 1.0f - 0.5f / z;
    float cx = PW.cx < lo ? lo : PW.cx > hi ? hi : PW.cx, cy = PW.cy < lo ? lo : PW.cy > hi ? hi : PW.cy;
    float bcx = PW.bx + PW.bw / 2, bcy = PW.by + PW.bh / 2;
    float vcx = bcx - Fw / 2 + cx * Fw, vcy = bcy + Fh / 2 - cy * Fh;
    PW.view[0] = vcx; PW.view[1] = vcy; PW.view[2] = Fw / z / 2; PW.view[3] = Fh / z / 2;
    if (PW.cutscene && PW.draw == PV_DRAW_CB) return;   // pv_cb_draw uses PW.view
    if (PW.cutscene) {
        pv_set3(PR.TF_set_localPosition, PW.camtf, vcx, vcy, -10.0f, "Transform.set_localPosition(camera)", ok);
        pv_setf(PR.Cam_set_orthographicSize, PW.cam, Fh / z / 2, "Camera.set_orthographicSize", ok);
    } else {
        float s = (float)PW.h / Fh * z;   // canvas units (= texture pixels) per mesh unit
        pv_set3(PR.TF_set_localScale, PW.skgotf, s, s, 1.0f, "Transform.set_localScale(skeleton)", ok);
        pv_set2(PR.RT_set_anchoredPosition, PW.skgotf, -s * vcx, -s * vcy, "RectTransform.set_anchoredPosition", ok);
    }
}

// ---- teardown (main thread): everything of ours goes; a separate mod set is destroyed, a borrowed one stays
static void pv_teardown(const char *why) {
    if (!PW.phase) return;
    g_pvx_busy = true;
    int destroyed = 0;
    pv_control_remove();
    if (PW.cb) { bool k; pv_try(PR.CB_Release, PW.cb, NULL, "CommandBuffer.Release", &k); }
    if (PW.root && obj_alive(PW.root)) {   // inactive first: OnDisable takes the component off the canvas rebuild list at once
        bool off = false, k; void *a[1] = { &off }; pv_try(PR.GO_SetActive, PW.root, a, "GameObject.SetActive(false)", &k);
        pv_destroy(PW.root, "Object.Destroy(preview GameObject)"); destroyed++;
    }
    if (PW.rt) { pv_free_rt(PW.rt, PW.h_rt); destroyed++; }
    if (PW.rbtex) { pv_destroy(PW.rbtex, "Object.Destroy(readback Texture2D)"); handle_free(PW.h_rbtex); destroyed++; }
    if (PW.sda && obj_alive(PW.sda)) { pv_destroy(PW.sda, "Object.Destroy(preview SkeletonDataAsset)"); destroyed++; }
    if (PW.mat && obj_alive(PW.mat)) { pv_destroy(PW.mat, "Object.Destroy(preview Material)"); destroyed++; }
    for (int i = 0; i < PW.nkeep; i++) handle_free(PW.keep[i]);
    char set[96] = "no mod objects";
    if (PW.borrowed) snprintf(set, sizeof set, "the target's loaded set kept");
    else if (BD2_OBJS_ANY(&PW.objs)) {
        size_t bytes = PW.objs.bytes;
        int n = (il2cpp_gchandle_get_target && R.Object_Destroy1) ? objs_destroy(&PW.objs) : 0;
        if (BD2_OBJS_ANY(&PW.objs)) bd2_objs_retire(&PW.objs);   // could not destroy here: the graveyard (bd2ml_release_unused)
        snprintf(set, sizeof set, "its mod set destroyed (%d objects, %zu KiB)", n, bytes >> 10);
    }
    if (PW.phase == PV_PH_LIVE || PW.phase == PV_PH_SCENE)
        LOGC(0, "preview: stopped (%s) after %.1f s: %d engine object(s) destroyed, %s; footprint %.0f MiB", why, (double)(rc_now_ms() - PW.t0) / 1000.0, destroyed, set, mem_footprint_mb());
    PVX.old_comp = PVX.comp; PVX.old_sda = PVX.sda; PVX.old_ticks = PV_OLD_TICKS;
    PVX.comp = PVX.sda = NULL; PVX.pin_id = 0; g_pvx_busy = false;
    pthread_mutex_lock(&PV.mu); PV.native = NULL; pthread_mutex_unlock(&PV.mu);
    unsigned gen = PW.gen;
    memset(&PW, 0, sizeof PW);
    PW.gen = gen + 1;
}
static void pv_fail_with(int error, const char *step, bool show) {   // the step failed: log (and publish) the reason, tear down
    char reason[600];
    if (PW.err[0]) snprintf(reason, sizeof reason, "%s: %s", step, PW.err); else snprintf(reason, sizeof reason, "%s", step);
    LOGC(2, "preview: FAILED at %s", reason);
    PW.phase = PW.phase ? PW.phase : PV_PH_BUILD;
    pv_publish(BD2ML_PREVIEW_FAILED, error, show ? reason : NULL);
    pv_teardown("failed");
}
static void pv_failed(int error, const char *step) { pv_fail_with(error, step, true); }

// ---- the steps
static char g_pv_listed[48][512]; static int g_pv_listed_n;   // rels whose animation list was logged this session
static void pv_begin(int handle, const char *rel, int w, int h) {
    memset(&PW, 0, sizeof PW);
    PW.handle = handle; PW.t0 = rc_now_ms(); PW.zoom = 1; PW.cx = PW.cy = 0.5f; PW.want_seek = -1;
    snprintf(PW.rel, sizeof PW.rel, "%s", rel);
    snprintf(PW.subj, sizeof PW.subj, "'%s'", rel);
    PW.w = w; PW.h = h; PW.phase = PV_PH_BUILD;
    bd2_active_t a; bool active = false;
    if (!bd2_reg_find_rel(rel, &a, &active)) { pv_failed(BD2ML_PREVIEW_ERR_NOTHING, "the folder is not a registered mod (rescan?)"); return; }
    snprintf(PW.name, sizeof PW.name, "%s", a.name); snprintf(PW.folder, sizeof PW.folder, "%s", a.folder);
    snprintf(PW.subj, sizeof PW.subj, "%s '%s'", a.name, a.rel);
    PW.kind_cutscene = !strncasecmp(a.name, "cutscene_", 9);
    PW.cutscene = true;   // every target draws in world space (SkeletonAnimation); the kind decides the animation
    if (!a.spine) { pv_failed(BD2ML_PREVIEW_ERR_NOTHING, a.special ? "a texture-only mod: no Spine skeleton to animate" : "a rules-only mod: no Spine skeleton to animate"); return; }
    double fp = mem_footprint_mb();
    // phones: the cache gives way first (tex_make_room, keeping the set this preview is about to show); short or not,
    // the preview opens, since the user asked for it (owner, 2026-11-07)
    char pr[160]; if (BD2_PHONE && !mem_room_for((size_t)PV_NEED_MB << 20, pr, sizeof pr)
                      && !tex_make_room((size_t)PV_NEED_MB << 20, "the live preview", active ? a.id : 0, NULL)) { LOGC(1, "preview: memory is short: %s (footprint %.0f MiB); shown anyway, as asked", pr, fp); }
    if (!pv_resolve()) { char r[256]; snprintf(r, sizeof r, "this game build lacks %s", PR.miss); pv_failed(BD2ML_PREVIEW_ERR_ENGINE, r); return; }
    pv_publish(BD2ML_PREVIEW_BUILDING, 0, NULL);
}
static void pv_build(void) {   // the mod's objects, our SkeletonDataAsset, the animation list
    bool ok = true;
    bd2_active_t act; bool in_use = bd2_reg_find_active(PW.name, &act) && !strcmp(act.rel, PW.rel);
    char kind[96];
    bool have = false, load_failed = false;   // this folder is the one in use: its registry set (built now if need be)
    if (in_use) {
        if (act.loaded) have = true;
        else if (act.failed) load_failed = true;
        else if (!act.loading) { have = ensure_loaded(&act); load_failed = !have; }
    }
    if (have && BD2_OBJS_ANY(&act.objs)) {
        PW.objs = act.objs; PW.borrowed = true; PVX.pin_id = act.id; bd2_reg_touch(act.id, rc_now_ms());
        snprintf(kind, sizeof kind, "the target's loaded set (this folder is in use)");
    } else if (load_failed) {
        pv_failed(BD2ML_PREVIEW_ERR_ENGINE, "the mod did not load (see the load: line above)"); return;
    } else {
        char why[200];
        if (!build_mod_objects(PW.name, PW.folder, PW.rel, &PW.objs, why, sizeof why)) { char r[256]; snprintf(r, sizeof r, "the mod's files did not load: %s", why); pv_failed(BD2ML_PREVIEW_ERR_ENGINE, r); return; }
        snprintf(kind, sizeof kind, "a separate set (%s)", in_use ? "this folder is in use but its set is not loaded" : "another folder or none is in use for the target");
    }
    Il2CppObject *json = PW.objs.skel; Il2CppArray *atlas = NULL;
    if (PW.objs.atlas) { atlas = il2cpp_array_new(R.AtlasAssetBase, 1); array_set(atlas, 0, PW.objs.atlas); }
    if (!json || !atlas) {
        Il2CppObject *vj = NULL; Il2CppArray *va = NULL; pv_vanilla_parts(PW.name, &vj, &va);
        if (!json) json = vj;
        if (!atlas) atlas = va;
        if (!json || !atlas) { char r[200]; snprintf(r, sizeof r, "the mod brings only its %s; the game's own %s of %s is not loaded right now (show the character in the game once)", json ? "skeleton" : "atlas", json ? "atlas" : "skeleton", PW.name); pv_failed(BD2ML_PREVIEW_ERR_NOTHING, r); return; }
    }
    bool init = false; float scale = 0.01f; void *ca[4] = { json, atlas, &init, &scale };
    g_pvx_busy = true;
    PW.sda = pv_get(PR.SDA_Create, NULL, ca, "SkeletonDataAsset.CreateRuntimeInstance", &ok);
    if (PW.sda) { pv_keep(PW.sda); PVX.sda = PW.sda; set_object_name(PW.sda, "bd2ml preview SkeletonData"); }
    bool quiet = false; void *qa[1] = { &quiet };
    Il2CppObject *sd = pv_inv(PR.SDA_GetSkeletonData, PW.sda, qa, "SkeletonDataAsset.GetSkeletonData", &ok);
    g_pvx_busy = false;
    if (!ok) { pv_failed(BD2ML_PREVIEW_ERR_ENGINE, "the skeleton asset"); return; }
    if (!sd) { pv_failed(BD2ML_PREVIEW_ERR_ENGINE, "Spine could not read the mod's skeleton or atlas (SkeletonDataAsset.GetSkeletonData returned null; Unity's own log has Spine's message)"); return; }
    // the animation list
    Il2CppObject *list = pv_inv(PR.SD_get_Animations, sd, NULL, "SkeletonData.get_Animations", &ok);
    Il2CppArray *items = list ? (Il2CppArray *)icon_field_obj(list, "Items") : NULL; int32_t count = list ? icon_field_i32(list, "Count") : 0;
    if (!items || count < 0) count = 0;
    if (items && (uintptr_t)count > items->max_length) count = (int32_t)items->max_length;
    char (*names)[96] = PW.an; float *durs = PW.ad; int n = 0;
    for (int32_t i = 0; i < count && n < PV_ANIMS_MAX && ok; i++) {
        Il2CppObject *an = ((Il2CppObject **)ARRAY_DATA(items))[i]; if (!an) continue;
        Il2CppObject *nm = pv_inv(PR.Anim_get_Name, an, NULL, "Animation.get_Name", &ok);
        Il2CppObject *du = pv_inv(PR.Anim_get_Duration, an, NULL, "Animation.get_Duration", &ok);
        il2str_utf8((Il2CppString *)nm, names[n], sizeof names[n]); durs[n] = pv_f32(du);
        if (names[n][0]) n++;
    }
    if (!ok) { pv_failed(BD2ML_PREVIEW_ERR_ENGINE, "the animation list"); return; }
    PW.nanim = count; PW.nan = n;
    pthread_mutex_lock(&PV.mu);   // the list for bd2ml_preview_animations
    if (PV.handle && PV.handle == PW.handle) { PV.nan = n; memcpy(PV.an, PW.an, sizeof PV.an); memcpy(PV.ad, PW.ad, sizeof PV.ad); }
    pthread_mutex_unlock(&PV.mu);
    int pick = -1; const char *how = "no animation";
    if (n > 0) {
        if (PW.kind_cutscene) { pick = 0; for (int i = 1; i < n; i++) if (durs[i] > durs[pick]) pick = i; how = n > 1 ? "cutscene: the longest" : "cutscene: the only one"; }
        else {
            static const char *const pref[] = { "idle", "Idle", "idle_1", "wait", "stand" };
            for (size_t p = 0; p < sizeof pref / sizeof *pref && pick < 0; p++) for (int i = 0; i < n; i++) if (!strcmp(names[i], pref[p])) { pick = i; how = "the idle one"; break; }
            if (pick < 0) { pick = 0; how = "the first: no idle, wait or stand"; }
        }
        snprintf(PW.anim, sizeof PW.anim, "%s", names[pick]); PW.anim_dur = durs[pick];
    }
    if (PW.want_anim) {   // the page asked for one before the list was known (a restart of its session)
        PW.want_anim = false;
        int w = -1; for (int i = 0; i < n && PW.want_name[0]; i++) if (!strcmp(names[i], PW.want_name)) { w = i; break; }
        if (!PW.want_name[0]) { PW.anim[0] = 0; PW.anim_dur = 0; how = "the page's choice"; }
        else if (w >= 0) { snprintf(PW.anim, sizeof PW.anim, "%s", names[w]); PW.anim_dur = durs[w]; how = "the page's choice"; }
    }
    size_t L = 0; PW.anims[0] = 0;
    for (int i = 0; i < n && i < 20 && L + 40 < sizeof PW.anims; i++) L += (size_t)snprintf(PW.anims + L, sizeof PW.anims - L, "%s%s (%.2f s)", i ? ", " : "", names[i], durs[i]);
    if (count > 20 && L + 16 < sizeof PW.anims) snprintf(PW.anims + L, sizeof PW.anims - L, " (+%d)", count - 20);
    bool listed = false; for (int i = 0; i < g_pv_listed_n && !listed; i++) listed = !strcmp(g_pv_listed[i], PW.rel);
    if (!listed) {
        if (g_pv_listed_n < 48) snprintf(g_pv_listed[g_pv_listed_n++], sizeof g_pv_listed[0], "%s", PW.rel);
        LOGC(0, "preview: %d animation(s): %s; looping '%s' (%s)", count, n ? PW.anims : "none", PW.anim[0] ? PW.anim : "the setup pose", how);
    }
    LOGC(0, "preview: building with %s; SkeletonAnimation in world space", kind);
    PW.phase = PV_PH_SCENE;
}
static bool pv_cb_make(void);               // drawing section below
static bool pv_make_camera(void);
static void pv_check_begin(uint64_t now);
static bool g_pv_cam_works;
// ---- playback (API 19), main thread, on the preview's own AnimationState (its own SkeletonAnimation over its own
// SkeletonDataAsset: never the game's, also when the target's loaded set is borrowed). Pause = AnimationState.TimeScale
// 0 (the component's Update(0) + Apply still pose the skeleton every frame, so a seek while paused shows that frame);
// seek = TrackEntry.TrackTime of track 0; the playhead = TrackEntry.AnimationTime, published every live frame. Without
// the timeline's methods the animation plays and can be changed, with no pause, seek or playhead.
static void pv_timeline_off(const char *what) {   // a timeline call failed: no pause / seek / playhead from now on (W once)
    LOGC(1, "preview: the timeline is off: %s", PW.err[0] ? PW.err : what);
    PW.err[0] = 0; PR.timeline = false;
    pv_publish(BD2ML_PREVIEW_LIVE, 0, NULL);
}
static bool pv_timescale(float ts) {
    if (!PR.timeline) return false;
    bool ok = true; void *a[1] = { &ts };
    pv_inv(PR.AS_set_TimeScale, PW.state, a, ts > 0 ? "AnimationState.set_TimeScale(1)" : "AnimationState.set_TimeScale(0)", &ok);
    if (!ok) pv_timeline_off("AnimationState.set_TimeScale");
    return ok;
}
static Il2CppObject *pv_track0(bool *ok) {   // the current TrackEntry of track 0 (NULL: none, the setup pose)
    int32_t track = 0; void *a[1] = { &track };
    return pv_inv(PR.AS_GetCurrent, PW.state, a, "AnimationState.GetCurrent(0)", ok);
}
static void pv_time_tick(void) {   // every live frame: the playhead
    if (!PR.timeline || !PW.state) return;
    float t = 0;
    if (PW.anim[0]) {
        bool ok = true; Il2CppObject *te = pv_track0(&ok);
        Il2CppObject *v = ok && te ? pv_inv(PR.TE_get_AnimationTime, te, NULL, "TrackEntry.get_AnimationTime", &ok) : NULL;
        if (!ok) { pv_timeline_off("TrackEntry.get_AnimationTime"); return; }
        if (v) t = pv_f32(v);
        if (!isfinite(t) || t < 0) t = 0;
    }
    if (t != PW.time) { PW.time = t; pv_publish_time(); }
}
static void pv_seek(float t) {   // the playhead within the animation, clamped to [0, duration)
    if (!PR.timeline || !PW.anim[0] || !(PW.anim_dur > 0) || !isfinite(t)) return;
    float tt = t < 0 ? 0 : t >= PW.anim_dur ? nextafterf(PW.anim_dur, 0) : t;
    bool ok = true; Il2CppObject *te = pv_track0(&ok);
    if (ok && te) { void *a[1] = { &tt }; pv_inv(PR.TE_set_TrackTime, te, a, "TrackEntry.set_TrackTime", &ok); }
    if (!ok) { pv_timeline_off("TrackEntry.set_TrackTime"); return; }
    if (te) { PW.time = tt; pv_publish_time(); }
}
static void pv_set_paused(bool p) {
    if (p == PW.paused || !PR.timeline) return;
    if (!pv_timescale(p ? 0.0f : 1.0f)) return;
    PW.paused = p;
    pv_time_tick();
    pv_publish(BD2ML_PREVIEW_LIVE, 0, NULL);
    if (PW.anim[0]) LOGC(0, "preview: %s %.2f s", p ? "paused at" : "playing from", (double)PW.time);
}
// Loop `name` from its start ("" = the setup pose): the track cleared, the bounds sampled again for the new animation,
// the fit (and zoom) applied; the paused state stays.
static void pv_choose(const char *name) {
    int idx = -1;
    for (int i = 0; i < PW.nan && name[0]; i++) if (!strcmp(PW.an[i], name)) { idx = i; break; }
    if (name[0] && idx < 0) { LOGC(1, "preview: no animation '%s' in the skeleton; '%s' stays", name, PW.anim[0] ? PW.anim : "the setup pose"); return; }
    if (idx >= 0 ? !strcmp(PW.anim, name) : !PW.anim[0]) { pv_seek(0); return; }   // the same one: from its start
    bool ok = true;
    if (PW.paused) pv_timescale(1.0f);   // the bounds sampling advances the state
    int32_t track = 0; void *ca[1] = { &track }; pv_inv(PR.AS_ClearTrack, PW.state, ca, "AnimationState.ClearTrack(0)", &ok);
    snprintf(PW.anim, sizeof PW.anim, "%s", idx >= 0 ? PW.an[idx] : ""); PW.anim_dur = idx >= 0 ? PW.ad[idx] : 0.0f;
    if (ok) pv_sample_bounds(&ok);
    if (ok && PW.paused && !pv_timescale(0.0f)) PW.paused = false;
    if (ok) pv_apply_view(&ok);
    if (!ok) { pv_failed(BD2ML_PREVIEW_ERR_ENGINE, "changing the animation"); return; }
    PW.time = 0;
    pv_publish(BD2ML_PREVIEW_LIVE, 0, NULL);
    if (PW.anim[0]) LOGC(0, "preview: animation '%s' (%.2f s)%s; bounds %.0f,%.0f %.0fx%.0f", PW.anim, (double)PW.anim_dur, PW.paused ? ", paused" : "", PW.bx, PW.by, PW.bw, PW.bh);
    else LOGC(0, "preview: animation: the setup pose; bounds %.0f,%.0f %.0fx%.0f", PW.bx, PW.by, PW.bw, PW.bh);
}

static void pv_scene(void) {   // root, render texture, the world-space component, the drawing (command buffer or camera), fit, native texture
    bool ok = true;
    g_pvx_busy = true;
    pv_borrow();   // the layer (the camera fallback draws by layer)
    if (PW.borrow_layer >= 0) {
        PW.layer = PW.borrow_layer;
        snprintf(PW.layerdesc, sizeof PW.layerdesc, "the layer of the game's %s", PW.borrow_name);
    } else {
        PW.layer = pv_pick_layer(&PW.layer_free);
        snprintf(PW.layerdesc, sizeof PW.layerdesc, "%s", PW.layer_free ? "no game camera draws it" : "every layer is drawn by a game camera: kept apart by distance");
    }
    PW.root = pv_go("bd2ml preview", NULL, &PW.roottf, &ok);
    if (PW.root) { bool off = false; void *a[1] = { &off }; pv_inv(PR.GO_SetActive, PW.root, a, "GameObject.SetActive(false)", &ok); }
    if (PW.root && PR.Obj_DontDestroyOnLoad) { void *a[1] = { PW.root }; pv_opt(PR.Obj_DontDestroyOnLoad, NULL, a, "Object.DontDestroyOnLoad"); }
    if (PW.roottf) pv_set3(PR.TF_set_localPosition, PW.roottf, PV_ORIGIN[0] + 1000.0f * (float)g_pv_slot, PV_ORIGIN[1], PV_ORIGIN[2], "Transform.set_localPosition(root)", &ok);   // a slot's own origin
    if (ok) { PW.rt = pv_make_rt(PW.w, PW.h, &ok); if (PW.rt) PW.h_rt = il2cpp_gchandle_new(PW.rt, false); }
    // every target in world space: a SkeletonAnimation over our asset, drawn with the mod's atlas materials
    PW.skgo = ok ? pv_go("bd2ml preview skeleton", PW.roottf, NULL, &ok) : NULL;
    if (PW.skgo) { bool quiet = false; void *a[3] = { PW.skgo, PW.sda, &quiet }; PW.comp = pv_get(PR.SA_Add, NULL, a, "SkeletonAnimation.AddToGameObject", &ok); }
    snprintf(PW.matdesc, sizeof PW.matdesc, "the mod's atlas materials");
    if (PW.comp) { pv_keep(PW.comp); PVX.comp = PW.comp; }
    if (PW.skgo && ok) { PW.skgotf = pv_get(PR.GO_get_transform, PW.skgo, NULL, "GameObject.get_transform", &ok); pv_keep(PW.skgotf); }
    if (PW.comp && ok && !*(bool *)((char *)PW.comp + R.off_SR_valid)) { pv_fail_note("SkeletonAnimation.Initialize", "left the component invalid (Spine rejected the skeleton or the atlas)"); ok = false; }
    if (PW.comp && ok) {
        pv_setb(PR.SA_set_UnscaledTime, PW.comp, true, "set_UnscaledTime(true)");   // animates even when the game pauses time
        PW.state = pv_get(PR.SA_get_AnimationState, PW.comp, NULL, "get_AnimationState", &ok); pv_keep(PW.state);
        PW.skel = pv_get(PR.SR_get_Skeleton, PW.comp, NULL, "get_Skeleton", &ok); pv_keep(PW.skel);
    }
    if (ok) pv_sample_bounds(&ok);
    if (ok && PW.paused && !pv_timescale(0.0f)) PW.paused = false;   // the page's session was paused before this start
    bool cb = false;
    if (ok) {   // the command buffer first, unless a camera drew where it did not earlier this session
        if (!g_pv_cam_works) cb = pv_cb_make();
        if (!cb) { g_pvx_busy = false; ok = pv_make_camera(); g_pvx_busy = true; }
    }
    if (ok) pv_apply_view(&ok);
    if (ok) { bool on = true; void *a[1] = { &on }; pv_inv(PR.GO_SetActive, PW.root, a, "GameObject.SetActive(true)", &ok); }
    g_pvx_busy = false;
    if (!ok) { pv_failed(BD2ML_PREVIEW_ERR_ENGINE, "setting up the scene"); return; }
    void *native = pv_native(PW.rt);
    PW.phase = PV_PH_LIVE; PW.t_live = rc_now_ms();
    pv_check_begin(PW.t_live); PW.checklog[0] = 0;
    g_pvx_busy = true; if (cb) pv_control_mesh(); else pv_control_add(); g_pvx_busy = false;
    pv_set_native(native);
    if (PW.want_seek >= 0) { pv_seek(PW.want_seek); PW.want_seek = -1; }
    pv_time_tick();
    pv_publish(BD2ML_PREVIEW_LIVE, 0, NULL);
    char cbwhy[220]; snprintf(cbwhy, sizeof cbwhy, " (%s)", PW.cbdesc);
    LOGC(0, "preview: live in %llu ms: SkeletonAnimation in world space, animation '%s' (%d in the skeleton), %dx%d render texture, drawn by %s%s, layer %d (%s), %s; %s; native texture %s; bounds %.0f,%.0f %.0fx%.0f; footprint %.0f MiB",
         (unsigned long long)(PW.t_live - PW.t0), PW.anim[0] ? PW.anim : "(setup pose)", PW.nanim, PW.w, PW.h,
         cb ? PW.cbdesc : "a camera", cb ? "" : g_pv_cam_works ? " (it drew where the command buffer did not earlier this session)" : PW.cbdesc[0] ? cbwhy : "",
         PW.layer, PW.layerdesc, PW.matdesc, cb ? "no camera" : PW.urpdesc, PW.nativedesc, PW.bx, PW.by, PW.bw, PW.bh, mem_footprint_mb());
}
static void pv_resize(int w, int h) {
    PW.w = w; PW.h = h;
    if (PW.phase != PV_PH_LIVE) return;   // BUILD / SCENE pick the new size up themselves
    bool ok = true;
    Il2CppObject *rt = pv_make_rt(w, h, &ok);
    if (!rt) { pv_failed(BD2ML_PREVIEW_ERR_ENGINE, "a new render texture"); return; }
    uint32_t hrt = il2cpp_gchandle_new(rt, false);
    pv_set_native(NULL);   // the UI lets go of the old texture before it is released
    if (PW.cam) { void *ta[1] = { rt }; pv_inv(PR.Cam_set_targetTexture, PW.cam, ta, "Camera.set_targetTexture", &ok); }   // the command buffer has no camera
    if (!ok) { pv_free_rt(rt, hrt); pv_failed(BD2ML_PREVIEW_ERR_ENGINE, "resizing"); return; }
    pv_free_rt(PW.rt, PW.h_rt); PW.rt = rt; PW.h_rt = hrt;
    PW.rtid = NULL;   // the command buffer's RenderTargetIdentifier named the old texture
    if (PW.rbtex) { pv_destroy(PW.rbtex, "Object.Destroy(readback Texture2D)"); handle_free(PW.h_rbtex); PW.rbtex = NULL; PW.h_rbtex = 0; }
    pv_apply_view(&ok);
    if (!ok) { pv_failed(BD2ML_PREVIEW_ERR_ENGINE, "fitting after a resize"); return; }
    pv_set_native(pv_native(rt));
    PW.census = 0; PW.t_live = rc_now_ms();   // a census of the new texture a second from now
    pv_publish(BD2ML_PREVIEW_LIVE, 0, NULL);
    LOGC(0, "preview: render texture now %dx%d; native texture %s", w, h, PW.nativedesc);
}
// The render texture read back once: RenderTexture.active, Texture2D.ReadPixels into a reusable RGBA32 Texture2D,
// GetWritableImageData(0) (no managed copy; GetRawTextureData where it is missing). Rows bottom-up, PW.w x PW.h x 4,
// valid until the next call. NULL when it failed (said once: then off for the session).
static bool g_pv_rb_off;
static const unsigned char *pv_read_rt(void) {
    if (g_pv_rb_off) return NULL;
    if (!PR.Tex2D_ReadPixels3 || !PR.RTex_set_active || !PR.RTex_get_active) { g_pv_rb_off = true; LOGC(1, "preview: read-back unavailable (Texture2D.ReadPixels / RenderTexture.active missing)"); return NULL; }
    bool ok = true;
    if (!PW.rbtex) {
        int32_t w = PW.w, h = PW.h, fmt = 4 /* RGBA32 */; bool mip = false; void *a[4] = { &w, &h, &fmt, &mip };
        PW.rbtex = pv_new(R.Texture2D, R.Texture2D_ctor4, a, "new Texture2D(w, h, RGBA32, false)", &ok);
        if (!PW.rbtex) { g_pv_rb_off = true; LOGC(1, "preview: read-back off for this session: %s", PW.err); PW.err[0] = 0; return NULL; }
        PW.h_rbtex = il2cpp_gchandle_new(PW.rbtex, false);
    }
    Il2CppObject *prev = pv_inv(PR.RTex_get_active, NULL, NULL, "RenderTexture.get_active", &ok);
    void *sa[1] = { PW.rt }; pv_inv(PR.RTex_set_active, NULL, sa, "RenderTexture.set_active", &ok);
    struct { float x, y, w, h; } rect = { 0, 0, (float)PW.w, (float)PW.h }; int32_t zero = 0; void *ra[3] = { &rect, &zero, &zero };
    pv_inv(PR.Tex2D_ReadPixels3, PW.rbtex, ra, "Texture2D.ReadPixels", &ok);
    { bool k = true; void *pa[1] = { prev }; pv_inv(PR.RTex_set_active, NULL, pa, "RenderTexture.set_active(previous)", &k); }
    const unsigned char *src = NULL; Il2CppArray *raw = NULL;
    if (ok && PR.Tex2D_GetWritable) { int32_t frame = 0; void *ga[1] = { &frame }; Il2CppObject *p = pv_inv(PR.Tex2D_GetWritable, PW.rbtex, ga, "Texture2D.GetWritableImageData", &ok); src = p ? *(const unsigned char **)il2cpp_object_unbox(p) : NULL; }
    if (ok && !src && R.Texture2D_GetRawTextureData) { raw = (Il2CppArray *)pv_inv(R.Texture2D_GetRawTextureData, PW.rbtex, NULL, "Texture2D.GetRawTextureData", &ok); src = raw && raw->max_length >= (uintptr_t)PW.w * PW.h * 4 ? (const unsigned char *)ARRAY_DATA(raw) : NULL; }
    if (!ok || !src) { g_pv_rb_off = true; LOGC(1, "preview: read-back off for this session: %s", PW.err[0] ? PW.err : "no pixel data"); PW.err[0] = 0; return NULL; }
    return src;
}
static void pv_readback(uint64_t now) {   // for the UI's fallback, while it asks
    pthread_mutex_lock(&PV.mu); uint64_t asked = PV.pix_asked_ms; pthread_mutex_unlock(&PV.mu);
    if (!asked || now - asked > PV_PIX_IDLE_MS || now - PW.last_rb < PV_READBACK_MS) return;
    PW.last_rb = now;
    const unsigned char *src = pv_read_rt();
    if (!src) return;
    size_t row = (size_t)PW.w * 4, need = row * (size_t)PW.h;
    pthread_mutex_lock(&PV.mu);
    if (PV.pix_cap < need) { unsigned char *nb = realloc(PV.pix, need); if (nb) { PV.pix = nb; PV.pix_cap = need; } }
    if (PV.pix_cap >= need) {
        for (int y = 0; y < PW.h; y++) memcpy(PV.pix + (size_t)y * row, src + (size_t)(PW.h - 1 - y) * row, row);   // Unity's rows run bottom-up
        PV.pix_w = PW.w; PV.pix_h = PW.h; PV.pix_frame++;
    }
    pthread_mutex_unlock(&PV.mu);
}
// The setup as the engine sees it after the first frames, one key=value line: does the camera render, into what, what
// does the canvas / component report, and where the content sits in the camera's view (viewport 0..1 = inside).
static void pv_viewport_of(const float (*pts)[3], int n, char *b, size_t cap, const char *key) {
    if (!PW.cam || !PR.Vector3) return;
    float x0 = 1e9f, y0 = 1e9f, z0 = 1e9f, x1 = -1e9f, y1 = -1e9f, z1 = -1e9f; int got = 0;
    for (int i = 0; i < n; i++) {
        float v[3] = { pts[i][0], pts[i][1], pts[i][2] }; void *a[1] = { v }; bool ok;
        Il2CppObject *r = pv_q(PW.cam, "WorldToViewportPoint", 1, a, &ok); if (!ok || !r) continue;
        const float *o = il2cpp_object_unbox(r);
        x0 = fminf(x0, o[0]); x1 = fmaxf(x1, o[0]); y0 = fminf(y0, o[1]); y1 = fmaxf(y1, o[1]); z0 = fminf(z0, o[2]); z1 = fmaxf(z1, o[2]); got++;
    }
    if (got) pv_kv(b, cap, "%s=x%.2f..%.2f,y%.2f..%.2f,z%.2f..%.2f", key, x0, x1, y0, y1, z0, z1);
}
static void pv_diag(void) {
    char b[1800] = ""; float f[6];
    Il2CppObject *cam = PW.cam;
    if (PW.draw == PV_DRAW_CB) {   // no camera: what the command buffer drew
        pv_kv(b, sizeof b, "draw=commandbuffer cb.frames=%d cb.submeshes=%d cb.material0=%s cb.window=%.2f,%.2f %.2fx%.2f", PW.cb_frames, PW.cb_submeshes,
              PW.cb_mat0[0] ? PW.cb_mat0 : "none", PW.view[0], PW.view[1], 2 * PW.view[2], 2 * PW.view[3]);
        if (PW.rt) pv_kv(b, sizeof b, "rt.created=%d rt.size=%dx%d", pv_qb(PW.rt, "IsCreated"), pv_qi(PW.rt, "get_width", -1), pv_qi(PW.rt, "get_height", -1));
        Il2CppObject *mesh = PW.mf ? pv_qo(PW.mf, "get_sharedMesh") : NULL;
        pv_kv(b, sizeof b, "mesh.vertices=%d mesh.submeshes=%d", mesh ? pv_qi(mesh, "get_vertexCount", -1) : -1, mesh ? pv_qi(mesh, "get_subMeshCount", -1) : -1);
        if (mesh && pv_qn(mesh, "get_bounds", f, 6)) pv_kv(b, sizeof b, "mesh.bounds.center=%.2f,%.2f mesh.bounds.extents=%.2f,%.2f", f[0], f[1], f[3], f[4]);
        if (PW.mr) pv_kv(b, sizeof b, "mr.enabled=%d mr.forceRenderingOff=%d", pv_qb(PW.mr, "get_enabled"), pv_qb(PW.mr, "get_forceRenderingOff"));
        pv_kv(b, sizeof b, "sa.valid=%d", *(bool *)((char *)PW.comp + R.off_SR_valid));
        LOGC(0, "preview: setup: %s", b);
        return;
    }
    pv_kv(b, sizeof b, "draw=camera cam.occlusion=%d cam.layerCullSpherical=%d", pv_qb(cam, "get_useOcclusionCulling"), pv_qb(cam, "get_layerCullSpherical"));
    pv_kv(b, sizeof b, "cam.enabled=%d cam.activeAndEnabled=%d", pv_qb(cam, "get_enabled"), pv_qb(cam, "get_isActiveAndEnabled"));
    if (pv_qn(cam, "get_pixelRect", f, 4)) pv_kv(b, sizeof b, "cam.pixelRect=%.0f,%.0f,%.0fx%.0f", f[0], f[1], f[2], f[3]);
    pv_kv(b, sizeof b, "cam.mask=0x%08x cam.layer=%d", (unsigned)pv_qi(cam, "get_cullingMask", 0), PW.layer);
    Il2CppObject *tt = pv_qo(cam, "get_targetTexture");
    pv_kv(b, sizeof b, "cam.targetTexture=%s", !tt ? "null" : tt == PW.rt ? "ours" : "OTHER");
    if (pv_qn(cam, "get_orthographicSize", f, 1)) pv_kv(b, sizeof b, "cam.ortho=%.3g", f[0]);
    if (pv_qn(PW.camtf, "get_position", f, 3)) pv_kv(b, sizeof b, "cam.pos=%.1f,%.1f,%.1f", f[0], f[1], f[2]);
    Il2CppObject *camgo = pv_qo(cam, "get_gameObject");
    Il2CppObject *ud = camgo ? go_component(camgo, "UniversalAdditionalCameraData") : NULL;
    if (ud) pv_kv(b, sizeof b, "urp.data=%s urp.renderType=%d urp.renderer=%d", ud == PW.uacd ? "ours" : "auto", icon_field_i32(ud, "m_CameraType"), icon_field_i32(ud, "m_RendererIndex"));
    else pv_kv(b, sizeof b, "urp.data=none");
    if (PW.rt) pv_kv(b, sizeof b, "rt.created=%d rt.size=%dx%d", pv_qb(PW.rt, "IsCreated"), pv_qi(PW.rt, "get_width", -1), pv_qi(PW.rt, "get_height", -1));
    if (!PW.cutscene) {
        Il2CppObject *cv = PW.canvas;
        pv_kv(b, sizeof b, "canvas.renderMode=%d canvas.enabled=%d", pv_qi(cv, "get_renderMode", -1), pv_qb(cv, "get_isActiveAndEnabled"));
        if (pv_qn(cv, "get_pixelRect", f, 4)) pv_kv(b, sizeof b, "canvas.pixelRect=%.0f,%.0f,%.0fx%.0f", f[0], f[1], f[2], f[3]);
        if (pv_qn(cv, "get_scaleFactor", f, 1)) pv_kv(b, sizeof b, "canvas.scale=%.3g", f[0]);
        Il2CppObject *wc = pv_qo(cv, "get_worldCamera");
        pv_kv(b, sizeof b, "canvas.worldCamera=%s", !wc ? "null" : wc == cam ? "ours" : "OTHER");
        Il2CppObject *cgo = pv_qo(cv, "get_gameObject"); if (cgo) pv_kv(b, sizeof b, "canvas.layer=%d", pv_qi(cgo, "get_layer", -1));
        Il2CppObject *ctf = pv_qo(cv, "get_transform");
        if (ctf && pv_qn(ctf, "get_lossyScale", f, 3)) pv_kv(b, sizeof b, "canvas.worldScale=%.4g", f[0]);
        if (pv_qn(PW.skgotf, "get_rect", f, 4)) pv_kv(b, sizeof b, "sg.rect=%.0f,%.0f,%.0fx%.0f", f[0], f[1], f[2], f[3]);
        if (pv_qn(PW.skgotf, "get_anchoredPosition", f, 2)) pv_kv(b, sizeof b, "sg.anchoredPos=%.1f,%.1f", f[0], f[1]);
        if (pv_qn(PW.skgotf, "get_localScale", f, 3)) pv_kv(b, sizeof b, "sg.scale=%.4g", f[0]);
        Il2CppArray *corners = PR.Vector3 ? il2cpp_array_new(PR.Vector3, 4) : NULL;
        if (corners) {
            void *a[1] = { corners }; bool ok; pv_q(PW.skgotf, "GetWorldCorners", 1, a, &ok);
            if (ok) pv_viewport_of((const float (*)[3])ARRAY_DATA(corners), 4, b, sizeof b, "sg.rectViewport");
        }
        { float bc[2][3] = { { PW.bx, PW.by, 0 }, { PW.bx + PW.bw, PW.by + PW.bh, 0 } };   // the bounds, through the component's transform
          Il2CppObject *t = PW.skgotf; bool ok1, ok2; float w0[3], w1[3];
          void *a0[1] = { bc[0] }, *a1[1] = { bc[1] };
          Il2CppObject *r0 = pv_q(t, "TransformPoint", 1, a0, &ok1), *r1 = pv_q(t, "TransformPoint", 1, a1, &ok2);
          if (ok1 && ok2 && r0 && r1) { memcpy(w0, il2cpp_object_unbox(r0), sizeof w0); memcpy(w1, il2cpp_object_unbox(r1), sizeof w1);
              float pts[2][3] = { { w0[0], w0[1], w0[2] }, { w1[0], w1[1], w1[2] } }; pv_viewport_of((const float (*)[3])pts, 2, b, sizeof b, "sg.boundsViewport"); } }
        pv_kv(b, sizeof b, "sg.depth=%d sg.valid=%d", pv_qi(PW.comp, "get_depth", -99), pv_qb(PW.comp, "get_IsValid"));
        Il2CppObject *mt = pv_qo(PW.comp, "get_mainTexture");
        if (mt) pv_kv(b, sizeof b, "sg.mainTexture=%dx%d", pv_qi(mt, "get_width", -1), pv_qi(mt, "get_height", -1)); else pv_kv(b, sizeof b, "sg.mainTexture=null");
        Il2CppObject *cr = pv_qo(PW.comp, "get_canvasRenderer");
        if (cr) {
            pv_kv(b, sizeof b, "cr.materials=%d cr.cull=%d cr.absoluteDepth=%d", pv_qi(cr, "get_materialCount", -1), pv_qb(cr, "get_cull"), pv_qi(cr, "get_absoluteDepth", -99));
            int32_t zero = 0; void *za[1] = { &zero }; bool ok; Il2CppObject *m0 = pv_q(cr, "GetMaterial", 1, za, &ok);
            char mn[80], sn[80]; pv_name_of(m0, mn, sizeof mn); Il2CppObject *sh = m0 ? pv_qo(m0, "get_shader") : NULL; pv_name_of(sh, sn, sizeof sn);
            pv_kv(b, sizeof b, "cr.material0='%s' (%s)", mn, sn);
            if (pv_qn(cr, "GetColor", f, 4)) pv_kv(b, sizeof b, "cr.color=%.2f,%.2f,%.2f,%.2f", f[0], f[1], f[2], f[3]);
        } else pv_kv(b, sizeof b, "cr=null");
        Il2CppObject *mesh = pv_qo(PW.comp, "GetLastMesh");
        pv_kv(b, sizeof b, "mesh.vertices=%d", mesh ? pv_qi(mesh, "get_vertexCount", -1) : -1);
    } else {
        Il2CppObject *mr = go_component(PW.skgo, "MeshRenderer"), *mf = go_component(PW.skgo, "MeshFilter");
        if (mr) {
            pv_kv(b, sizeof b, "mr.enabled=%d mr.visible=%d", pv_qb(mr, "get_enabled"), pv_qb(mr, "get_isVisible"));
            if (pv_qn(mr, "get_bounds", f, 6)) {
                pv_kv(b, sizeof b, "mr.bounds.center=%.2f,%.2f,%.2f mr.bounds.extents=%.2f,%.2f,%.2f", f[0], f[1], f[2], f[3], f[4], f[5]);
                float pts[2][3] = { { f[0] - f[3], f[1] - f[4], f[2] }, { f[0] + f[3], f[1] + f[4], f[2] } };
                pv_viewport_of((const float (*)[3])pts, 2, b, sizeof b, "mr.boundsViewport");
            }
            Il2CppObject *m0 = pv_qo(mr, "get_sharedMaterial"); char mn[80], sn[80]; pv_name_of(m0, mn, sizeof mn);
            Il2CppObject *sh = m0 ? pv_qo(m0, "get_shader") : NULL; pv_name_of(sh, sn, sizeof sn);
            Il2CppObject *tx = m0 ? pv_qo(m0, "get_mainTexture") : NULL;
            pv_kv(b, sizeof b, "mr.material='%s' (%s) mr.mainTexture=%s", mn, sn, tx ? "set" : "null");
        } else pv_kv(b, sizeof b, "mr=null");
        Il2CppObject *mesh = mf ? pv_qo(mf, "get_sharedMesh") : NULL;
        pv_kv(b, sizeof b, "mesh.vertices=%d", mesh ? pv_qi(mesh, "get_vertexCount", -1) : -1);
        pv_kv(b, sizeof b, "sa.valid=%d", *(bool *)((char *)PW.comp + R.off_SR_valid));
        Il2CppObject *sgo = PW.skgo; if (sgo) pv_kv(b, sizeof b, "sa.layer=%d", pv_qi(sgo, "get_layer", -1));
    }
    LOGC(0, "preview: setup: %s", b);
}
// The frame census (independent of the UI's path): the render texture read back once and counted. content = alpha >=
// 2/255 (drawn), cleared = alpha exactly 1/255 (the camera's clear colour), the rest never written. While the control
// quad exists, its strip (viewport x 0.05..0.25, y 0.1..0.9) is counted apart: ctrl = how much of its inner part is
// drawn, content = the skeleton outside the strip. Returns false when the read-back failed.
static bool pv_census(uint64_t now, bool log) {
    PW.last_census = now;
    const unsigned char *src = pv_read_rt();
    if (!src) return false;
    int w = PW.w, h = PW.h, x0 = w, y0 = h, x1 = -1, y1 = -1, maxa = 0; size_t content = 0, cleared = 0, outside = 0, cin = 0, cdrawn = 0;
    bool ctrl = PW.ctrl != NULL || PW.ctrl_mesh != NULL;
    int sx0 = (int)(0.05f * w), sx1 = (int)(0.25f * w), sy0 = (int)(0.10f * h), sy1 = (int)(0.90f * h);   // the strip (excluded from content)
    int ix0 = (int)(0.08f * w), ix1 = (int)(0.22f * w), iy0 = (int)(0.15f * h), iy1 = (int)(0.85f * h);   // its inner part (the quad's coverage)
    for (int y = 0; y < h; y++) {
        const unsigned char *row = src + (size_t)y * (size_t)w * 4; int ty = h - 1 - y;   // rows bottom-up: report top-down
        bool sy = ty >= sy0 && ty <= sy1, iy = ty >= iy0 && ty <= iy1;
        for (int x = 0; x < w; x++) {
            int a = row[(size_t)x * 4 + 3];
            if (a > maxa) maxa = a;
            if (ctrl && iy && x >= ix0 && x <= ix1) { cin++; if (a >= 2) cdrawn++; }
            if (ctrl && sy && x >= sx0 && x <= sx1) continue;
            outside++;
            if (a >= 2) { content++; if (x < x0) x0 = x; if (x > x1) x1 = x; if (ty < y0) y0 = ty; if (ty > y1) y1 = ty; }
            else if (a == 1) cleared++;
        }
    }
    double n = outside ? (double)outside : 1.0, cp = 100.0 * (double)content / n, kp = 100.0 * (double)cleared / n;
    PW.census++; PW.content = (float)cp; PW.cleared = (float)kp; PW.ctrl_pct = ctrl && cin ? (float)(100.0 * (double)cdrawn / (double)cin) : -1.0f;
    if (log) {
        const char *by = PW.draw == PV_DRAW_CB ? "the command buffer" : "the camera";
        if (content) LOGC(0, "preview: frame census %d: %.1f%% of pixels non-transparent, bounding box %d,%d-%d,%d, max alpha %d; cleared by %s %.1f%%", PW.census, cp, x0, y0, x1, y1, maxa, by, kp);
        else LOGC(1, "preview: frame census %d: 0%% of pixels non-transparent, max alpha %d; cleared by %s %.1f%% (%s %s)", PW.census, maxa, by, kp, by,
                  kp > 50 ? "renders into the texture but nothing of the skeleton lands in it" : "never rendered into the texture");
    }
    pthread_mutex_lock(&PV.mu);
    if (PV.handle && PV.handle == PW.handle) { PV.st.census = PW.census; PV.st.content_pct = PW.content; PV.st.cleared_pct = PW.cleared; }
    pthread_mutex_unlock(&PV.mu);
    return true;
}
// ---- drawing without a camera: our own CommandBuffer, executed from the canvas tick every frame after the
// component's LateUpdate built its mesh: SetRenderTarget(the render texture), ClearRenderTarget(depth + colour, the clear
// colour with alpha 1/255), SetViewProjectionMatrices(a view looking along +z, Matrix4x4.Ortho of the fitted window),
// DrawMesh(the SkeletonAnimation's current mesh, identity, material i, submesh i, pass 0) for every material of its
// MeshRenderer (the mod's atlas materials), and the control quad in its strip while the preview is checked. No camera,
// canvas, layer or URP renderer is involved. The MeshRenderer stays enabled (SkeletonRenderer.LateUpdate builds the mesh
// only for an enabled renderer) but forceRenderingOff keeps every camera from drawing it; updateWhenInvisible = full.
static bool pv_cb_make(void) {
    PW.cbdesc[0] = 0;
    if (!PR.CB_ctor || !PR.CB_SetRT || !PR.CB_ClearRT || !PR.CB_SetVP || !PR.CB_DrawMesh || !PR.RTI_from_texture || !PR.M4_Ortho || !PR.Gfx_ExecuteCB || !PR.MF_get_sharedMesh || !PR.Ren_get_sharedMaterials) {
        snprintf(PW.cbdesc, sizeof PW.cbdesc, "no command buffer (an engine method is missing)"); return false;
    }
    bool ok = true;
    PW.cb = pv_new(PR.CommandBuffer, PR.CB_ctor, NULL, "new CommandBuffer()", &ok);
    if (!PW.cb) { snprintf(PW.cbdesc, sizeof PW.cbdesc, "no command buffer: %s", PW.err); PW.err[0] = 0; return false; }
    pv_keep(PW.cb);
    { Il2CppString *n = il2cpp_string_new("bd2ml preview"); void *a[1] = { n }; pv_opt(PR.CB_set_name, PW.cb, a, "CommandBuffer.set_name"); }
    PW.mf = go_component(PW.skgo, "MeshFilter"); PW.mr = go_component(PW.skgo, "MeshRenderer"); pv_keep(PW.mf); pv_keep(PW.mr);
    if (!PW.mf || !PW.mr) { snprintf(PW.cbdesc, sizeof PW.cbdesc, "no command buffer: the component has no MeshFilter / MeshRenderer"); return false; }
    if (PR.Ren_set_forceRenderingOff) pv_setb(PR.Ren_set_forceRenderingOff, PW.mr, true, "Renderer.set_forceRenderingOff(true)");
    int32_t full = 3 /* UpdateMode.FullUpdate */;
    if (PR.SR_updateWhenInvisible) il2cpp_field_set_value(PW.comp, PR.SR_updateWhenInvisible, &full);
    if (PR.SR_updateMode) il2cpp_field_set_value(PW.comp, PR.SR_updateMode, &full);
    PW.draw = PV_DRAW_CB;
    snprintf(PW.cbdesc, sizeof PW.cbdesc, "command buffer (no camera)%s", PR.Ren_set_forceRenderingOff ? ", MeshRenderer.forceRenderingOff" : ", no forceRenderingOff: kept apart by distance");
    return true;
}
static void pv_m4_view(float m[16], float cx, float cy) {   // column-major: looks along +z from (cx, cy, -10) (Unity's view space looks down -z)
    memset(m, 0, 16 * sizeof(float));
    m[0] = 1; m[5] = 1; m[10] = -1; m[15] = 1; m[12] = -cx; m[13] = -cy; m[14] = -10;
}
static void pv_cb_draw(void) {   // every frame while the command buffer draws
    if (PW.draw != PV_DRAW_CB || !PW.cb || !PW.rt) return;
    bool ok = true;
    if (!PW.rtid) { void *a[1] = { PW.rt }; PW.rtid = pv_get(PR.RTI_from_texture, NULL, a, "RenderTargetIdentifier(RenderTexture)", &ok); if (PW.rtid) pv_keep(PW.rtid); }
    Il2CppObject *mesh = ok ? pv_inv(PR.MF_get_sharedMesh, PW.mf, NULL, "MeshFilter.get_sharedMesh", &ok) : NULL;
    Il2CppArray *mats = ok ? (Il2CppArray *)pv_inv(PR.Ren_get_sharedMaterials, PW.mr, NULL, "Renderer.get_sharedMaterials", &ok) : NULL;
    int subs = mesh && PR.Mesh_get_subMeshCount ? unbox_i32(pv_inv(PR.Mesh_get_subMeshCount, mesh, NULL, "Mesh.get_subMeshCount", &ok)) : 0;
    int n = mats ? (int)mats->max_length : 0; if (subs > 0 && subs < n) n = subs;
    float l = -PW.view[2], r = PW.view[2], b = -PW.view[3], t = PW.view[3], zn = 0.01f, zf = 1000.0f; void *oa[6] = { &l, &r, &b, &t, &zn, &zf };
    Il2CppObject *proj = ok ? pv_get(PR.M4_Ortho, NULL, oa, "Matrix4x4.Ortho", &ok) : NULL;
    float view[16], ident[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 }; pv_m4_view(view, PW.view[0], PW.view[1]);
    if (ok) pv_inv(PR.CB_Clear, PW.cb, NULL, "CommandBuffer.Clear", &ok);
    if (ok) { void *a[1] = { il2cpp_object_unbox(PW.rtid) }; pv_inv(PR.CB_SetRT, PW.cb, a, "CommandBuffer.SetRenderTarget", &ok); }
    if (ok) { bool d = true, c = true; float col[4] = { 0, 0, 0, 1.0f / 255.0f }; void *a[3] = { &d, &c, col }; pv_inv(PR.CB_ClearRT, PW.cb, a, "CommandBuffer.ClearRenderTarget", &ok); }
    if (ok) { void *a[2] = { view, il2cpp_object_unbox(proj) }; pv_inv(PR.CB_SetVP, PW.cb, a, "CommandBuffer.SetViewProjectionMatrices", &ok); }
    int drawn = 0;
    for (int i = 0; ok && mesh && i < n; i++) {
        Il2CppObject *m = ((Il2CppObject **)ARRAY_DATA(mats))[i]; if (!m) continue;
        int32_t sub = i, pass = 0; void *a[5] = { mesh, ident, m, &sub, &pass };
        pv_inv(PR.CB_DrawMesh, PW.cb, a, "CommandBuffer.DrawMesh", &ok); drawn++;
        if (i == 0 && !PW.cb_mat0[0]) { char mn[80], sn[80]; pv_name_of(m, mn, sizeof mn); Il2CppObject *sh = pv_qo(m, "get_shader"); pv_name_of(sh, sn, sizeof sn);
            Il2CppObject *tx = pv_qo(m, "get_mainTexture"); snprintf(PW.cb_mat0, sizeof PW.cb_mat0, "'%s' (%s, mainTexture %s)", mn, sn, tx ? "set" : "null"); }
    }
    if (ok && PW.ctrl_mesh && PW.ctrl_mat && PW.checking) {   // the control quad over viewport x 0.05..0.25, y 0.1..0.9
        float W = 2 * PW.view[2], H = 2 * PW.view[3];
        float cm[16] = { 0.2f * W, 0, 0, 0, 0, 0.8f * H, 0, 0, 0, 0, 1, 0, PW.view[0] - 0.35f * W, PW.view[1], 0, 1 };
        int32_t sub = 0, pass = 0; void *a[5] = { PW.ctrl_mesh, cm, PW.ctrl_mat, &sub, &pass };
        pv_inv(PR.CB_DrawMesh, PW.cb, a, "CommandBuffer.DrawMesh(control quad)", &ok);
    }
    if (ok) { void *a[1] = { PW.cb }; pv_inv(PR.Gfx_ExecuteCB, NULL, a, "Graphics.ExecuteCommandBuffer", &ok); }
    if (!ok) {   // an engine call of the command buffer failed: the camera instead, now
        LOGC(1, "preview: the command buffer failed (%s): trying a camera", PW.err);
        size_t L = strlen(PW.checklog);
        if (L + 40 < sizeof PW.checklog) snprintf(PW.checklog + L, sizeof PW.checklog - L, "%scommand buffer: %.200s", L ? "; " : "", PW.err);
        PW.err[0] = 0; PW.draw = 0;
        return;
    }
    PW.cb_submeshes = drawn; PW.cb_frames++;
}
// The camera fallback: a camera (targetTexture the render texture, the preview's layer only, clear colour
// alpha 1/255, orthographic), with occlusion culling and spherical layer culling off and the pipeline's default
// URP renderer; the component's MeshRenderer is drawn normally again.
static bool pv_make_camera(void) {
    bool ok = true;
    g_pvx_busy = true;
    Il2CppObject *camgo = pv_go("bd2ml preview camera", PW.roottf, &PW.camtf, &ok);
    if (camgo) { void *a[1] = { PR.tCamera }; PW.cam = pv_get(PR.GO_AddComponent, camgo, a, "GameObject.AddComponent(Camera)", &ok); pv_keep(PW.cam); }
    if (PW.cam) {
        void *ta[1] = { PW.rt }; pv_inv(PR.Cam_set_targetTexture, PW.cam, ta, "Camera.set_targetTexture", &ok);
        pv_setb(PR.Beh_set_enabled, PW.cam, true, "Camera.set_enabled(true)");
        pv_seti(PR.Cam_set_cullingMask, PW.cam, (int32_t)(1u << PW.layer), "Camera.set_cullingMask", &ok);
        pv_seti(PR.Cam_set_clearFlags, PW.cam, 2 /* CameraClearFlags.SolidColor */, "Camera.set_clearFlags(SolidColor)", &ok);
        float bg[4] = { 0, 0, 0, 1.0f / 255.0f }; void *ba[1] = { bg }; pv_inv(PR.Cam_set_backgroundColor, PW.cam, ba, "Camera.set_backgroundColor", &ok);
        bool on = true; void *oa[1] = { &on }; pv_inv(PR.Cam_set_orthographic, PW.cam, oa, "Camera.set_orthographic", &ok);
        pv_setf(PR.Cam_set_nearClipPlane, PW.cam, 0.01f, "Camera.set_nearClipPlane", &ok);
        pv_setf(PR.Cam_set_farClipPlane, PW.cam, 1000.0f, "Camera.set_farClipPlane", &ok);
        float depth = -100.0f; void *da[1] = { &depth }; pv_opt(PR.Cam_set_depth, PW.cam, da, "Camera.set_depth");
        pv_setb(PR.Cam_set_allowHDR, PW.cam, false, "Camera.set_allowHDR"); pv_setb(PR.Cam_set_allowMSAA, PW.cam, false, "Camera.set_allowMSAA");
        pv_setb(PR.Cam_set_useOcclusionCulling, PW.cam, false, "Camera.set_useOcclusionCulling");   // outside a scene's baked occlusion area it can cull everything
        pv_setb(PR.Cam_set_layerCullSpherical, PW.cam, false, "Camera.set_layerCullSpherical");
        if (ok) pv_urp_setup(camgo);
    }
    if (PW.mr && PR.Ren_set_forceRenderingOff) pv_setb(PR.Ren_set_forceRenderingOff, PW.mr, false, "Renderer.set_forceRenderingOff(false)");
    PW.draw = PV_DRAW_CAM; PW.cam_tried = true;
    if (ok) pv_apply_view(&ok);
    g_pvx_busy = false;
    return ok;
}
// One check (LIVE: 1 s after the start of a drawing path, then 0.7 s later): census; the skeleton drawn -> this path
// stays; two empty checks -> the camera after the command buffer; the camera empty too -> FAILED with both results.
static bool g_pv_cam_works;   // the camera drew where the command buffer did not: later previews of the session start with it
static void pv_check_begin(uint64_t now) { PW.checking = true; PW.check_i = 0; PW.check_t = now; PW.diag_done = false; }
static void pv_check_step(uint64_t now) {
    if (!PW.diag_done) { PW.diag_done = true; pv_diag(); }
    if (!pv_census(now, false)) { PW.checking = false; pv_control_remove(); return; }
    const char *path = PW.draw == PV_DRAW_CB ? "command buffer" : "camera, the pipeline's default renderer";
    char ctrl[40]; if (PW.ctrl_pct >= 0) snprintf(ctrl, sizeof ctrl, "%.0f%% drawn", PW.ctrl_pct); else snprintf(ctrl, sizeof ctrl, "none");
    LOGC(PW.content > 0 ? 0 : 1, "preview: draw check %d/2 (%s): skeleton %.1f%%, control quad %s, cleared %.1f%%", PW.check_i + 1, path, PW.content, ctrl, PW.cleared);
    size_t L = strlen(PW.checklog);
    if (L + 64 < sizeof PW.checklog) snprintf(PW.checklog + L, sizeof PW.checklog - L, "%s%s: skeleton %.1f%%, quad %s, cleared %.0f%%", L ? "; " : "", PW.draw == PV_DRAW_CB ? "command buffer" : "camera", PW.content, ctrl, PW.cleared);
    if (PW.content > 0) {
        PW.checking = false; pv_control_remove();
        if (PW.draw == PV_DRAW_CAM && PW.checklog[0] && strstr(PW.checklog, "command buffer")) g_pv_cam_works = true;
        LOGC(0, "preview: drawn by the %s: %.1f%% of the texture", path, PW.content);
        return;
    }
    if (++PW.check_i < 2) { PW.check_t = now; return; }
    pv_control_remove();
    if (PW.draw == PV_DRAW_CB && !PW.cam_tried) {
        LOGC(1, "preview: the command buffer drew nothing (%s): trying a camera", PW.checklog);
        if (!pv_make_camera()) { pv_failed(BD2ML_PREVIEW_ERR_ENGINE, "setting up the fallback camera"); return; }
        pv_check_begin(now); g_pvx_busy = true; pv_control_add(); g_pvx_busy = false;
        return;
    }
    PW.checking = false;
    char why[600]; snprintf(why, sizeof why, "nothing of the skeleton reaches the render texture (%s)", PW.checklog);
    pv_failed(BD2ML_PREVIEW_ERR_ENGINE, why);
}
static void pv_live_tick(void) {
    uint64_t now = rc_now_ms();
    pv_cb_draw();
    pv_time_tick();
    if (PW.draw == 0 && !PW.cam_tried) {   // the command buffer failed outright: the camera, checked from now
        pv_control_remove();
        if (!pv_make_camera()) { pv_failed(BD2ML_PREVIEW_ERR_ENGINE, "setting up the fallback camera"); return; }
        pv_check_begin(now); g_pvx_busy = true; pv_control_add(); g_pvx_busy = false;
    }
    pv_readback(now);
    if (PW.checking) {
        if (now - PW.check_t >= (PW.check_i == 0 ? 1000u : 700u)) pv_check_step(now);
        if (PW.phase != PV_PH_LIVE) return;
    } else if ((PW.census == 0 && now - PW.t_live >= 1000u) || (PW.census > 0 && now - PW.last_census >= 5000u)) {
        if (!PW.diag_done) { PW.diag_done = true; pv_diag(); }
        pv_census(now, true);
    }
    if (now - PW.last_check < 1000u) return;
    PW.last_check = now;
    if (PW.borrowed && PVX.pin_id) bd2_reg_touch(PVX.pin_id, now);
    pv_requery_native(true);
    if (!obj_alive(PW.root) || !obj_alive(PW.comp) || !obj_alive(PW.rt)) {   // the reason goes to the log only: the page offers Try Again (owner, 2026-11-08)
        pv_fail_note("the preview's objects", "were destroyed by someone else (a scene unload?)"); pv_fail_with(BD2ML_PREVIEW_ERR_ENGINE, "while live", false); return;
    }
    if (BD2_PHONE) {   // short of memory while shown: the cache gives way; the preview stays (said once until the room comes back)
        double fp = mem_footprint_mb(); char pr[160];
        if (mem_room_for(0, pr, sizeof pr)) PW.mem_short = false;
        else if (!tex_make_room(0, "the live preview", 0, NULL) && !PW.mem_short) { PW.mem_short = true; LOGC(1, "preview: memory is short while shown: %s (footprint %.0f MiB); it stays, as asked", pr, fp); }
    }
    if (PR.RTex_IsCreated) {
        bool ok; Il2CppObject *v = pv_try(PR.RTex_IsCreated, PW.rt, NULL, "RenderTexture.IsCreated", &ok);
        if (ok && !pv_b(v)) {
            ok = true;   // the engine dropped the texture's GPU side (memory, background): make it again, new pointer
            pv_set_native(NULL);
            pv_get(PR.RTex_Create, PW.rt, NULL, "RenderTexture.Create", &ok);
            if (!ok) { pv_failed(BD2ML_PREVIEW_ERR_ENGINE, "recreating the render texture"); return; }
            pv_set_native(pv_native(PW.rt)); pv_publish(BD2ML_PREVIEW_LIVE, 0, NULL);
            LOGC(1, "preview: the render texture had been released by the engine; created again (native texture %s)", PW.nativedesc);
        }
        PW.err[0] = 0;
    }
}
// Makes slot `i` the one PV / PW / PVX name (main thread).
static void pv_select(int i) { g_pv_cur = &g_pvs[i]; g_pw_cur = &g_pws[i]; g_pvx_cur = &g_pvx[i]; g_pv_slot = i; }
static void pv_tick_slot(bool pending);
static void preview_tick(void) {   // main thread, every frame: each slot in turn
    bool pending = atomic_exchange(&g_pv_pending, false);
    for (int i = 0; i < PV_SLOTS; i++) {
        if (g_pvx[i].old_ticks && --g_pvx[i].old_ticks == 0) g_pvx[i].old_comp = g_pvx[i].old_sda = NULL;
        if (!pending && !g_pws[i].phase) continue;
        pv_select(i);
        pv_tick_slot(pending);
    }
}
static void pv_tick_slot(bool pending) {
    LOG_CTX(SPINE, PW.subj);
    if (pending) {
        pthread_mutex_lock(&PV.mu);
        bool start = PV.start, stop = PV.stop, resize = PV.resize, view = PV.view;
        bool anim = PV.anim_req, pause = PV.pause_req, seek = PV.seek_req, paused = PV.paused; float st = PV.seek_t;
        char an[96]; snprintf(an, sizeof an, "%s", PV.anim_name);
        int handle = PV.handle, w = PV.w, h = PV.h; float z = PV.zoom, cx = PV.cx, cy = PV.cy;
        char rel[512]; snprintf(rel, sizeof rel, "%s", PV.rel);
        PV.start = PV.stop = PV.resize = PV.view = PV.anim_req = PV.pause_req = PV.seek_req = false;
        pthread_mutex_unlock(&PV.mu);
        if (stop || start) pv_teardown(start ? "replaced by another preview" : "closed");
        if (start) pv_begin(handle, rel, w, h);
        if (PW.phase && handle == PW.handle) {
            if (view) { PW.zoom = z; PW.cx = cx; PW.cy = cy; if (PW.phase == PV_PH_LIVE) { bool ok = true; pv_apply_view(&ok); if (!ok) pv_failed(BD2ML_PREVIEW_ERR_ENGINE, "zoom"); } }
            if (!start && resize && PW.phase && (w != PW.w || h != PW.h)) pv_resize(w, h);
            // playback: applied at once when live, else kept for the scene (pv_build: the animation, pv_scene: pause, seek)
            if (anim && PW.phase == PV_PH_LIVE) pv_choose(an);
            else if (anim && PW.phase == PV_PH_SCENE) {   // the list is known, the scene not built yet
                int k = -1; for (int i = 0; i < PW.nan && an[0]; i++) if (!strcmp(PW.an[i], an)) { k = i; break; }
                if (!an[0]) { PW.anim[0] = 0; PW.anim_dur = 0; } else if (k >= 0) { snprintf(PW.anim, sizeof PW.anim, "%s", PW.an[k]); PW.anim_dur = PW.ad[k]; }
                pv_publish(BD2ML_PREVIEW_BUILDING, 0, NULL);
            } else if (anim) { PW.want_anim = true; snprintf(PW.want_name, sizeof PW.want_name, "%s", an); }
            if (pause && PW.phase == PV_PH_LIVE) pv_set_paused(paused);
            else if (pause) PW.paused = paused;
            if (seek && PW.phase == PV_PH_LIVE) pv_seek(st);
            else if (seek) PW.want_seek = st < 0 ? 0 : st;
        }
    }
    switch (PW.phase) {
    case PV_PH_BUILD: { uint64_t t = rc_now_ms(); if (t - PW.t0 >= 16) pv_build(); break; }   // a frame after the request: the page's push animation is not held up
    case PV_PH_SCENE: pv_scene(); break;
    case PV_PH_LIVE: pv_live_tick(); break;
    default: break;
    }
    LOG_CTX_END();
}

// ---- the C API side (any thread)
static int pv_clamp_px(int v) { return v < PV_MIN_PX ? PV_MIN_PX : v > PV_MAX_PX ? PV_MAX_PX : v; }
// The slot that holds `handle` becomes this thread's PV (on the main thread also PW / PVX); false: no slot holds it
// (stopped, replaced, or never handed out). Every caller checks `handle == PV.handle` again under PV.mu.
static bool pv_use(int handle) {
    if (handle <= 0) return false;
    for (int i = 0; i < PV_SLOTS; i++) {
        pthread_mutex_lock(&g_pvs[i].mu); bool m = g_pvs[i].handle == handle; pthread_mutex_unlock(&g_pvs[i].mu);
        if (!m) continue;
        if (bd2_on_main_thread()) pv_select(i); else g_pv_cur = &g_pvs[i];
        return true;
    }
    return false;
}
static bool pv_known(int handle) { pthread_mutex_lock(&g_pv_alloc_mu); bool k = handle > 0 && handle <= g_pv_last_handle; pthread_mutex_unlock(&g_pv_alloc_mu); return k; }
int bd2_preview_start(const char *rel, int width, int height) {
    int err = 0; char why[200] = "";
    if (!il2cpp_runtime_invoke || !il2cpp_domain_get) { err = BD2ML_PREVIEW_ERR_NO_ENGINE; snprintf(why, sizeof why, "no engine: the game's runtime is not in this process"); }
    else if (!atomic_load(&g_resolved)) { err = BD2ML_PREVIEW_ERR_NOT_READY; snprintf(why, sizeof why, "the game's runtime is not up yet"); }
    else if (!R.tweaks_ok) { err = BD2ML_PREVIEW_ERR_ENGINE; snprintf(why, sizeof why, "no frame tick (Canvas.SendWillRenderCanvases is not redirected; see the hook: lines)"); }
    else if (!atomic_load(&g_tick_seen)) { err = BD2ML_PREVIEW_ERR_NOT_READY; snprintf(why, sizeof why, "the game has not drawn a frame yet"); }
    else if (!rel || !*rel) { err = BD2ML_PREVIEW_ERR_NOTHING; snprintf(why, sizeof why, "no folder given"); }
    // a free slot, else the oldest preview's (it stops: its page reads STOPPED)
    pthread_mutex_lock(&g_pv_alloc_mu);
    int handle = ++g_pv_last_handle, slot = -1, oldest = -1, oldest_h = 0;
    for (int i = 0; i < PV_SLOTS && slot < 0; i++) {
        pthread_mutex_lock(&g_pvs[i].mu); int h = g_pvs[i].handle; pthread_mutex_unlock(&g_pvs[i].mu);
        if (!h) slot = i;
        else if (oldest < 0 || h < oldest_h) { oldest = i; oldest_h = h; }
    }
    if (slot < 0) slot = oldest;
    g_pv_cur = &g_pvs[slot];
    pthread_mutex_lock(&PV.mu);
    PV.handle = handle;
    memset(&PV.st, 0, sizeof PV.st);
    PV.st.state = err ? BD2ML_PREVIEW_FAILED : BD2ML_PREVIEW_BUILDING; PV.st.error = err;
    snprintf(PV.st.reason, sizeof PV.st.reason, "%s", why);
    snprintf(PV.rel, sizeof PV.rel, "%s", rel ? rel : "");
    PV.w = pv_clamp_px(width); PV.h = pv_clamp_px(height); PV.zoom = 1; PV.cx = PV.cy = 0.5f;
    PV.native = NULL; PV.pix_frame = 0; PV.pix_asked_ms = 0;
    PV.start = !err; PV.stop = true; PV.resize = PV.view = false;   // whatever the slot still shows stops either way
    PV.anim_req = PV.pause_req = PV.seek_req = false; PV.paused = false; PV.nan = 0; PV.time = 0;
    pthread_mutex_unlock(&PV.mu);
    pthread_mutex_unlock(&g_pv_alloc_mu);
    if (oldest_h && slot == oldest) LOG(SPINE, "preview: %d shown at once already; the oldest (handle %d) gives way to handle %d", PV_SLOTS, oldest_h, handle);
    atomic_store(&g_pv_pending, true);
    return handle;
}
void bd2_preview_resize(int handle, int width, int height) {
    if (!pv_use(handle)) return;
    pthread_mutex_lock(&PV.mu);
    bool mine = handle && handle == PV.handle;
    if (mine) { PV.w = pv_clamp_px(width); PV.h = pv_clamp_px(height); PV.resize = true; }
    pthread_mutex_unlock(&PV.mu);
    if (mine) atomic_store(&g_pv_pending, true);
}
void bd2_preview_view(int handle, float zoom, float center_x, float center_y) {
    if (!pv_use(handle)) return;
    pthread_mutex_lock(&PV.mu);
    bool mine = handle && handle == PV.handle;
    if (mine) { PV.zoom = isfinite(zoom) ? zoom : 1; PV.cx = isfinite(center_x) ? center_x : 0.5f; PV.cy = isfinite(center_y) ? center_y : 0.5f; PV.view = true; }
    pthread_mutex_unlock(&PV.mu);
    if (mine) atomic_store(&g_pv_pending, true);
}
void bd2_preview_stop(int handle) {
    if (!pv_use(handle)) return;
    pthread_mutex_lock(&PV.mu);
    bool mine = handle && handle == PV.handle;
    if (mine) { PV.handle = 0; PV.start = false; PV.stop = true; PV.native = NULL; PV.st.state = BD2ML_PREVIEW_STOPPED; }
    pthread_mutex_unlock(&PV.mu);
    if (mine) atomic_store(&g_pv_pending, true);
}
static void pv_api_requery(int handle) {   // the UI's status / texture calls, on the main thread: the pointer again (rate-limited)
    if (!bd2_on_main_thread() || !atomic_load(&g_resolved) || !pv_use(handle)) return;
    pthread_mutex_lock(&PV.mu); bool mine = handle && handle == PV.handle && PV.handle == PW.handle; pthread_mutex_unlock(&PV.mu);
    if (mine) pv_requery_native(false);
}
bool bd2_preview_status(int handle, bd2ml_preview_status_t *out) {
    if (!out || handle <= 0) return false;
    bool known = pv_known(handle);
    if (!pv_use(handle)) { if (known) { memset(out, 0, sizeof *out); out->state = BD2ML_PREVIEW_STOPPED; } return known; }
    pv_api_requery(handle);
    pthread_mutex_lock(&PV.mu);
    if (handle == PV.handle) *out = PV.st;
    else { memset(out, 0, sizeof *out); out->state = BD2ML_PREVIEW_STOPPED; }
    pthread_mutex_unlock(&PV.mu);
    return known;
}
int bd2_preview_animations(int handle, bd2ml_preview_anim_t *out, int cap) {
    if (!pv_use(handle)) return 0;
    pthread_mutex_lock(&PV.mu);
    int n = handle && handle == PV.handle ? PV.nan : 0;
    for (int i = 0; out && i < n && i < cap; i++) { snprintf(out[i].name, sizeof out[i].name, "%s", PV.an[i]); out[i].duration = PV.ad[i]; }
    pthread_mutex_unlock(&PV.mu);
    return n;
}
static void pv_request(int handle, void (*fill)(void *), void *arg) {   // a playback request for the next tick (the latest wins)
    if (!pv_use(handle)) return;
    pthread_mutex_lock(&PV.mu);
    bool mine = handle && handle == PV.handle;
    if (mine) fill(arg);
    pthread_mutex_unlock(&PV.mu);
    if (mine) atomic_store(&g_pv_pending, true);
}
static void pv_fill_anim(void *a) { snprintf(PV.anim_name, sizeof PV.anim_name, "%s", a ? (const char *)a : ""); PV.anim_req = true; }
static void pv_fill_pause(void *a) { PV.paused = *(bool *)a; PV.pause_req = true; }
static void pv_fill_seek(void *a) { PV.seek_t = *(float *)a; PV.seek_req = true; }
void bd2_preview_animation(int handle, const char *name) { pv_request(handle, pv_fill_anim, (void *)name); }
void bd2_preview_pause(int handle, bool paused) { pv_request(handle, pv_fill_pause, &paused); }
void bd2_preview_seek(int handle, float seconds) { if (isfinite(seconds)) pv_request(handle, pv_fill_seek, &seconds); }
bool bd2_preview_time(int handle, float *time, float *duration, bool *paused) {
    if (!pv_use(handle)) { if (time) *time = 0; if (duration) *duration = 0; if (paused) *paused = false; return false; }
    pthread_mutex_lock(&PV.mu);
    bool ok = handle && handle == PV.handle && PV.st.state == BD2ML_PREVIEW_LIVE && PV.st.timeline;
    if (time) *time = ok ? PV.time : 0.0f;
    if (duration) *duration = ok ? PV.st.duration : 0.0f;
    if (paused) *paused = ok && PV.st.paused;
    pthread_mutex_unlock(&PV.mu);
    return ok;
}
bool bd2_preview_texture(int handle, void **mtl_texture, int *width, int *height, unsigned *generation) {
    if (!pv_use(handle)) { if (mtl_texture) *mtl_texture = NULL; if (width) *width = 0; if (height) *height = 0; return false; }
    pv_api_requery(handle);
    pthread_mutex_lock(&PV.mu);
    bool ok = handle && handle == PV.handle && PV.st.state == BD2ML_PREVIEW_LIVE && PV.native;
    if (mtl_texture) *mtl_texture = ok ? PV.native : NULL;
    if (width) *width = ok ? PV.st.width : 0;
    if (height) *height = ok ? PV.st.height : 0;
    if (generation) *generation = PV.st.generation;
    pthread_mutex_unlock(&PV.mu);
    return ok;
}
int bd2_preview_pixels(int handle, void *rgba, size_t cap, int *width, int *height, unsigned *frame) {
    if (!pv_use(handle)) return -1;
    pthread_mutex_lock(&PV.mu);
    int rc;
    if (!handle || handle != PV.handle || PV.st.state != BD2ML_PREVIEW_LIVE) rc = -1;
    else {
        PV.pix_asked_ms = rc_now_ms();   // keeps the readback running for the next second
        size_t need = (size_t)PV.pix_w * PV.pix_h * 4;
        if (!PV.pix || !PV.pix_frame || !frame || *frame == PV.pix_frame) rc = 0;
        else if (!rgba || cap < need) { if (width) *width = PV.pix_w; if (height) *height = PV.pix_h; rc = -2; }
        else { memcpy(rgba, PV.pix, need); if (width) *width = PV.pix_w; if (height) *height = PV.pix_h; *frame = PV.pix_frame; rc = 1; }
    }
    pthread_mutex_unlock(&PV.mu);
    return rc;
}
