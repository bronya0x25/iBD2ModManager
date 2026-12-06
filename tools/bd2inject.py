#!/usr/bin/env python3
"""Install or uninstall iBD2ModManager's loader in the PlayCover copy of Brown Dust 2 (macOS).

  bd2inject.py install   [--dylib PATH] [--resign]   copy the dylib into PlayCover's container, add LC_LOAD_DYLIB to
                                                     the game's executable, re-sign the app bundle
  bd2inject.py uninstall                             remove the load command and re-sign (the installed dylib, your
                                                     mods and settings are left in place)
  bd2inject.py status    [--dylib PATH]              show whether the loader is wired in and whether the installed
                                                     dylib matches PATH (exit status 1 when it is not wired in)
  every command: --app PATH   the game's .app (default: PlayCover's
                              Applications/com.neowizgames.game.browndust2ios.app)

--dylib defaults to libbd2modloader-macabi.dylib next to this script (the layout of the unpacked release) and, when
there is none, to a checkout's out/macabi/libbd2modloader.dylib (./build.sh macabi). It is installed as
~/Library/Containers/io.playcover.PlayCover/BD2ModLoader/libbd2modloader.dylib. install also creates the game's
Documents/mods folder and turns off window-state restoration for the game (after a crash, macOS's "reopen windows"
prompt would otherwise keep the game from starting).

Updating only the dylib (load command already present, app signature still valid) does NOT touch the app bundle:
the dylib lives outside the .app, so its replacement is an atomic rename that a running game survives (it keeps its
mapped copy; the new build loads at the next launch). Pass --resign to re-sign the bundle anyway.

Re-signing is done on the whole .app so the Info.plist stays bound to the executable's signature
(the App Sandbox refuses to start otherwise). Entitlements are read from the app's current signature on every
install/uninstall while it is valid (so changes PlayCover made are kept); BD2ModLoader/entitlements.plist is only the
last good copy, used when the current signature is invalid.

Safety: before the executable is touched, `codesign --dryrun` must succeed (it reports Finder/iCloud xattr detritus
without changing a file), and the dylib must depend on OS libraries only (a missing dependency of a strongly loaded
dylib makes dyld abort the game at launch). If re-signing still fails, the previous executable is put back
automatically and the result says whether the original signature is valid again. Pristine copies of every executable
that was patched stay in BD2ModLoader/backup/.
"""
import argparse, os, plistlib, shutil, subprocess, sys, hashlib, struct, time

HOME = os.path.expanduser("~")
PLAYCOVER = os.path.join(HOME, "Library/Containers/io.playcover.PlayCover")
APP = os.path.join(PLAYCOVER, "Applications/com.neowizgames.game.browndust2ios.app")
LOADER_DIR = os.path.join(PLAYCOVER, "BD2ModLoader")
DYLIB_NAME = "libbd2modloader.dylib"
HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
RELEASE_DYLIB = os.path.join(HERE, "libbd2modloader-macabi.dylib")    # a release set: the loader sits beside the script
BUILD_DYLIB = os.path.join(ROOT, "out", "macabi", DYLIB_NAME)         # a checkout: ./build.sh macabi
DEFAULT_DYLIB = RELEASE_DYLIB if os.path.exists(RELEASE_DYLIB) else BUILD_DYLIB
PLATFORM_MACCATALYST = 6
PLATFORM_NAMES = {1: "macOS", 2: "iOS", 6: "Mac Catalyst", 7: "iOS simulator"}
sys.path.insert(0, HERE)
import insert_dylib as ins

def run(cmd, check=True, capture=True):
    r = subprocess.run(cmd, capture_output=capture, text=True)
    if check and r.returncode != 0:
        raise SystemExit(f"command failed: {' '.join(cmd)}\n{r.stdout}\n{r.stderr}")
    return r

def app_paths(app):
    if not os.path.isfile(os.path.join(app, "Info.plist")):
        raise SystemExit(f"Brown Dust 2 not found at {app}\ninstall the game in PlayCover first, or pass --app")
    info = plistlib.load(open(os.path.join(app, "Info.plist"), "rb"))
    exe = os.path.join(app, info["CFBundleExecutable"])
    return info, exe

def load_dylibs(exe):
    out = run(["otool", "-L", exe]).stdout.splitlines()[1:]
    return [l.strip().split(" (")[0] for l in out]

def _read_entitlements(exe):
    """Entitlements dict from exe's signature (also from an invalid one: codesign -d still prints it), or None."""
    r = run(["codesign", "-d", "--entitlements", "-", "--xml", exe], check=False)
    if r.returncode != 0 or not r.stdout.strip():
        return None
    try:
        ent = plistlib.loads(r.stdout.encode())
    except Exception:
        return None
    return ent if isinstance(ent, dict) and ent else None

def _saved_entitlements(dest):
    try:
        with open(dest, "rb") as f:
            ent = plistlib.load(f)
        return ent if isinstance(ent, dict) and ent else None
    except Exception:
        return None

def _write_entitlements(dest, ent):
    tmp = dest + ".new"
    with open(tmp, "wb") as f:
        plistlib.dump(ent, f)
    os.replace(tmp, dest)

def entitlements(app, exe, dest):
    """Refresh `dest` from the app's current signature when that signature is valid (keeps whatever PlayCover set
    last); otherwise fall back to the saved copy, and only as a last resort to the blob of the invalid signature."""
    if app_signature_ok(app):
        ent = _read_entitlements(exe)
        if ent:
            _write_entitlements(dest, ent)
            print("entitlements: read from current signature")
            return
    if _saved_entitlements(dest):
        print("entitlements: current signature invalid or without entitlements; using saved copy", dest)
        return
    ent = _read_entitlements(exe)
    if ent:
        _write_entitlements(dest, ent)
        print("entitlements: no saved copy; using the ones in the (invalid) current signature")
        return
    raise SystemExit("cannot read entitlements from " + exe + " and no saved copy at " + dest)

def preflight_sign(app, ent):
    """codesign --dryrun: catches detritus (Finder/iCloud xattrs), locked files etc. without modifying anything."""
    r = run(["codesign", "--dryrun", "-f", "-s", "-", "--deep", "--entitlements", ent, app], check=False)
    if r.returncode != 0:
        raise SystemExit("codesign pre-flight failed; app bundle NOT modified.\n" + r.stderr +
                         ("\nhint: clear Finder/iCloud detritus with: xattr -cr '" + app + "'" if "detritus" in r.stderr else ""))

def swap_exe_and_resign(app, exe, new_tmp, ent):
    """Replace exe with new_tmp and re-sign; on a codesign failure put the previous exe back."""
    prev = os.path.join(LOADER_DIR, "backup", f"{os.path.basename(exe)}.{sha(exe)}.prev")
    try:
        shutil.copy2(exe, prev)                      # outside the .app, same volume
        preflight_sign(app, ent)                     # catches xattr detritus with zero changes
        os.replace(new_tmp, exe)
        try:
            resign(app, ent)
        except SystemExit as e:
            if app_signature_ok(app):                # codesign succeeded, a later check failed: do not roll back
                raise
            r = exe + ".bd2restore"; shutil.copy2(prev, r); os.replace(r, exe)
            ok = app_signature_ok(app)
            raise SystemExit(f"{e}\nre-sign failed; restored previous executable -> " +
                             ("original signature valid again, game launches as before" if ok else
                              f"signature STILL invalid; fix the cause above and re-run, or copy {prev} back manually"))
    finally:
        if os.path.exists(new_tmp): os.unlink(new_tmp)

def non_os_dependencies(dylib):
    """Install names in `otool -L` that are not OS paths (skips the file line and the dylib's own LC_ID_DYLIB)."""
    r = run(["otool", "-L", dylib], check=False)
    if r.returncode != 0:
        raise SystemExit("otool -L failed on " + dylib + "\n" + r.stderr)
    deps = [l.strip().split(" (")[0] for l in r.stdout.splitlines()[2:] if l.strip()]
    return [d for d in deps if not (d.startswith("/usr/lib/") or d.startswith("/System/"))]

def resign(app, ent):
    # Same shape as PlayCover's own signing (codesign -fs- <app> --deep --entitlements <ents>): binds Info.plist + resources.
    run(["codesign", "-f", "-s", "-", "--deep", "--entitlements", ent, app])
    r = run(["codesign", "-dvvv", app], check=False)
    if "Info.plist entries" not in r.stderr:
        raise SystemExit("re-sign did not bind Info.plist:\n" + r.stderr)
    sync_alias(app)

def sync_alias(app):
    """PlayCover launches the game through ~/Applications/PlayCover/<Name>.app, a symlink farm that keeps its own
    COPY of Info.plist. After re-signing, that copy must match the sealed one or LaunchServices refuses (-54)."""
    info = plistlib.load(open(os.path.join(app, "Info.plist"), "rb"))
    alias_dir = os.path.join(HOME, "Applications", "PlayCover")
    if not os.path.isdir(alias_dir): return
    for name in os.listdir(alias_dir):
        alias = os.path.join(alias_dir, name)
        exe_link = os.path.join(alias, info["CFBundleExecutable"])
        if os.path.islink(exe_link) and os.path.realpath(exe_link) == os.path.realpath(os.path.join(app, info["CFBundleExecutable"])):
            shutil.copy2(os.path.join(app, "Info.plist"), os.path.join(alias, "Info.plist"))
            subprocess.run(["/System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister", "-f", alias], capture_output=True)
            print("synced alias", alias)

def sha(path):
    h = hashlib.sha256(); h.update(open(path, "rb").read()); return h.hexdigest()[:16]

def macho_platform(path):
    """LC_BUILD_VERSION platform of a thin arm64 Mach-O (None if absent/unreadable)."""
    try:
        data = open(path, "rb").read(65536)
        magic, _, _, _, ncmds, sizeofcmds = struct.unpack_from("<IiiIII", data, 0)
        if magic != 0xFEEDFACF: return None
        off = 32
        for _ in range(ncmds):
            cmd, size = struct.unpack_from("<II", data, off)
            if cmd == 0x32: return struct.unpack_from("<I", data, off + 8)[0]   # LC_BUILD_VERSION
            off += size
    except (OSError, struct.error):
        pass
    return None

def insert_lc(path, dylib, remove=False):
    try:
        st = ins.patch(path, dylib, remove)
    except ins.PatchError as e:
        os.unlink(path)
        raise SystemExit(f"insert_dylib failed on {path}: {e}")
    print("insert_dylib:", st, dylib)

def app_signature_ok(app):
    return run(["codesign", "--verify", app], check=False).returncode == 0

def status(args):
    info, exe = app_paths(args.app)
    dylib = os.path.join(LOADER_DIR, DYLIB_NAME)
    wired = dylib in load_dylibs(exe)
    print(f"app:       {args.app}\nexecutable: {exe}\nloader:    {dylib} ({'present' if os.path.exists(dylib) else 'MISSING'})")
    if os.path.exists(dylib):
        built = args.dylib or DEFAULT_DYLIB
        cur = sha(dylib)
        if os.path.exists(built):
            print(f"installed: {cur}  build {built}: {sha(built)}  ->", "up to date" if sha(built) == cur else "DIFFERS (run install)")
        else:
            print(f"installed: {cur}  (no build at {built})")
    print(f"LC_LOAD_DYLIB: {'yes' if wired else 'no'}")
    r = run(["codesign", "-dvvv", exe], check=False).stderr
    ident = [l for l in r.splitlines() if l.startswith("Identifier=")]
    plist = [l for l in r.splitlines() if "Info.plist" in l]
    print("signature:", (ident + plist) or r[:200])
    log = os.path.join(HOME, "Library/Containers", info["CFBundleIdentifier"], "Data/Documents/bd2modloader.log")
    print("log:       ", log, "(exists)" if os.path.exists(log) else "(none yet)")
    return 0 if wired else 1

def install(args):
    info, exe = app_paths(args.app)
    os.makedirs(LOADER_DIR, exist_ok=True)
    os.makedirs(os.path.join(LOADER_DIR, "backup"), exist_ok=True)
    src = args.dylib or DEFAULT_DYLIB
    if not os.path.exists(src):
        raise SystemExit("dylib not found: " + src + ("\nput the release's libbd2modloader-macabi.dylib next to this "
                         "script, build it (./build.sh macabi), or pass --dylib" if not args.dylib else ""))
    plat = macho_platform(src)
    if plat != PLATFORM_MACCATALYST:
        raise SystemExit(f"{src} is built for {PLATFORM_NAMES.get(plat, plat)}, but PlayCover needs the Mac Catalyst "
                         "build (libbd2modloader-macabi.dylib from the release, or ./build.sh macabi -> out/macabi/). "
                         "The iOS build is for bd2ipa.py.")
    bad = non_os_dependencies(src)
    if bad:   # strong LC_LOAD_DYLIB: dyld would abort the whole game at launch
        raise SystemExit(f"{src} depends on non-OS libraries that will not be found at runtime: {', '.join(bad)}\n"
                         "refusing to install (rebuild with ./build.sh macabi, which checks this)")
    dst = os.path.join(LOADER_DIR, DYLIB_NAME)
    tmp_dylib = dst + ".new"
    shutil.copy2(src, tmp_dylib)
    run(["codesign", "-f", "-s", "-", "-i", "libbd2modloader", tmp_dylib])   # same identifier as build.sh -> same bytes
    os.replace(tmp_dylib, dst)   # atomic: a running game keeps its mapped copy
    print("dylib:", src, "->", dst, f"({sha(dst)})")
    ent = os.path.join(LOADER_DIR, "entitlements.plist")
    entitlements(args.app, exe, ent)   # before the executable is touched
    if dst not in load_dylibs(exe):
        backup = os.path.join(LOADER_DIR, "backup", f"{os.path.basename(exe)}.{sha(exe)}.orig")
        if not os.path.exists(backup): shutil.copy2(exe, backup)
        tmp = exe + ".bd2tmp"
        shutil.copy2(exe, tmp)
        insert_lc(tmp, dst)
        swap_exe_and_resign(args.app, exe, tmp, ent)
        print("installed; load commands now include", dst)
    elif args.resign or not app_signature_ok(args.app):
        preflight_sign(args.app, ent)
        resign(args.app, ent)
        print("re-signed; load commands include", dst)
    else:
        print("load command already present and app signature valid: app bundle left untouched (dylib updated only)")
    # mods dir inside the game's own sandbox container
    mods = os.path.join(HOME, "Library/Containers", info["CFBundleIdentifier"], "Data/Documents/mods")
    os.makedirs(mods, exist_ok=True)
    print("mods folder:", mods)
    disable_window_restoration(info["CFBundleIdentifier"])
    return 0

def disable_window_restoration(bundle_id):
    """After a crash, the "reopen windows" alert at the next launch keeps the game from starting, and every failed
    start brings it back. Turning off window-state restoration for the game (harmless for a PlayCover game) breaks the loop."""
    prefs = os.path.join(HOME, "Library/Containers", bundle_id, "Data/Library/Preferences", bundle_id)
    # Before the game's first start it has no container yet: nothing to write into (the install after that start does it).
    if not os.path.isdir(os.path.dirname(prefs)): return
    # The game keeps its own preferences in that plist too: the keys are written once, and only while the game is
    # closed, so nothing the game has not flushed yet is lost. A missing plist gets them as well: PlayCover's "Clear
    # Preferences" deletes the file and the two keys with it, and the loop is back at the next crash (2026-12-04).
    r = subprocess.run(["defaults", "read", prefs, "ApplePersistenceIgnoreState"], capture_output=True, text=True)
    if r.returncode == 0 and r.stdout.strip() == "1":
        return
    if subprocess.run(["pgrep", "-f", bundle_id + ".app/"], capture_output=True).returncode == 0:
        print("window-state restoration: left as is (the game is running; set at the next install while it is closed)")
        return
    subprocess.run(["defaults", "write", prefs, "ApplePersistenceIgnoreState", "-bool", "YES"], capture_output=True)
    subprocess.run(["defaults", "write", prefs, "NSQuitAlwaysKeepsWindows", "-bool", "NO"], capture_output=True)
    print("window-state restoration disabled for", bundle_id)

def uninstall(args):
    info, exe = app_paths(args.app)
    dst = os.path.join(LOADER_DIR, DYLIB_NAME)
    ent = os.path.join(LOADER_DIR, "entitlements.plist")
    os.makedirs(os.path.join(LOADER_DIR, "backup"), exist_ok=True)
    entitlements(args.app, exe, ent)
    if dst in load_dylibs(exe):
        tmp = exe + ".bd2tmp"; shutil.copy2(exe, tmp)
        insert_lc(tmp, dst, remove=True)
        swap_exe_and_resign(args.app, exe, tmp, ent)
        print("uninstalled; loader load command removed and app re-signed")
    else:
        preflight_sign(args.app, ent)
        resign(args.app, ent)
        print("no loader load command found; app re-signed")
    return 0

if __name__ == "__main__":
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0], epilog=__doc__.split("\n\n", 1)[1],
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("cmd", choices=["install", "uninstall", "status"], help="what to do (see below)")
    ap.add_argument("--app", default=APP, help=f"the game's .app in PlayCover (default: {APP})")
    ap.add_argument("--dylib", help="the Mac Catalyst loader to install, or to compare with for status (default: "
                                    "libbd2modloader-macabi.dylib next to this script, else out/macabi/"
                                    f"libbd2modloader.dylib; here: {DEFAULT_DYLIB})")
    ap.add_argument("--resign", action="store_true", help="install: re-sign the app bundle even if nothing in it changed")
    a = ap.parse_args()
    sys.exit({"install": install, "uninstall": uninstall, "status": status}[a.cmd](a))
