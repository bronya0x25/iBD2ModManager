#!/usr/bin/env python3
"""Add or remove an LC_LOAD_DYLIB load command in a thin arm64 Mach-O executable (bd2ipa.py and bd2inject.py use it).

CLI:          insert_dylib.py <macho> <dylib-path> [--remove]     patches <macho> in place and prints the status
Library use:  patch(path, dylib, remove=False) -> "inserted" | "removed" | "already present" | "not present"
              patch_bytes(data, dylib, remove=False) -> (new bytes, status); never writes a file

The command goes into the zero-filled space after the existing load commands (the same kind of load command PlayCover
adds for PlayTools); nothing outside the load-command area changes. The code signature is invalid afterwards: re-sign
the .app with codesign. Exit status: 0 done (also "already present" / "not present"), 1 cannot be patched, 2 usage.
"""
import struct, sys, os

LC_LOAD_DYLIB = 0xC
LC_SEGMENT_64 = 0x19
MH_MAGIC_64 = 0xFEEDFACF
FAT_MAGICS = (0xCAFEBABE, 0xBEBAFECA, 0xCAFEBABF, 0xBFBAFECA)

class PatchError(Exception):
    pass

def _parse(data):
    if len(data) < 32:
        raise PatchError("file too small to be a Mach-O")
    magic, cputype, cpusub, ftype, ncmds, sizeofcmds, flags, _ = struct.unpack_from("<IiiIIIII", data, 0)
    if magic in FAT_MAGICS:
        raise PatchError("fat binary unsupported; thin it first (lipo -thin arm64)")
    if magic != MH_MAGIC_64:
        raise PatchError(f"not a 64-bit little-endian Mach-O (magic {magic:#x})")
    hdr = 32
    end = hdr + sizeofcmds
    if end > len(data):
        raise PatchError("sizeofcmds exceeds file size")
    off = hdr; cmds = []; min_sect_off = None
    for _ in range(ncmds):
        if off + 8 > end:
            raise PatchError("load command runs past sizeofcmds")
        cmd, size = struct.unpack_from("<II", data, off)
        if size < 8 or off + size > end:
            raise PatchError(f"bad load command size at {off:#x}")
        cmds.append((off, cmd, size))
        if cmd == LC_SEGMENT_64:
            nsects = struct.unpack_from("<I", data, off + 64)[0]
            for i in range(nsects):
                so = off + 72 + i * 80
                sect_off = struct.unpack_from("<I", data, so + 48)[0]
                sect_size = struct.unpack_from("<Q", data, so + 40)[0]
                if sect_size and sect_off and (min_sect_off is None or sect_off < min_sect_off):
                    min_sect_off = sect_off
        off += size
    if min_sect_off is None:
        raise PatchError("no file-backed section found; cannot compute header slack")
    return ncmds, sizeofcmds, cmds, end, min_sect_off

def _find(data, cmds, dylib):
    for (o, cmd, size) in cmds:
        if cmd == LC_LOAD_DYLIB:
            name_off = struct.unpack_from("<I", data, o + 8)[0]
            name = data[o + name_off:o + size].split(b"\0", 1)[0].decode(errors="replace")
            if name == dylib:
                return (o, size)
    return None

def patch_bytes(data, dylib, remove=False):
    """Return (new_bytes, status). Never writes files."""
    data = bytearray(data)
    ncmds, sizeofcmds, cmds, end, min_sect_off = _parse(data)
    existing = _find(data, cmds, dylib)
    if remove:
        if not existing:
            return bytes(data), "not present"
        o, size = existing
        # shift the remaining load commands up within the header area only (never touch file content)
        data[o:end - size] = data[o + size:end]
        data[end - size:end] = b"\0" * size
        struct.pack_into("<II", data, 16, ncmds - 1, sizeofcmds - size)
        return bytes(data), "removed"
    if existing:
        return bytes(data), "already present"
    name_b = dylib.encode() + b"\0"
    cmdsize = (24 + len(name_b) + 7) & ~7
    if end + cmdsize > min_sect_off:
        raise PatchError(f"no header slack: need {cmdsize} bytes, have {min_sect_off - end}")
    if any(b != 0 for b in data[end:end + cmdsize]):
        raise PatchError("header slack is not zero-filled; refusing to overwrite")
    lc = struct.pack("<IIIIII", LC_LOAD_DYLIB, cmdsize, 24, 2, 0, 0) + name_b
    lc += b"\0" * (cmdsize - len(lc))
    data[end:end + cmdsize] = lc
    struct.pack_into("<II", data, 16, ncmds + 1, sizeofcmds + cmdsize)
    return bytes(data), "inserted"

def patch(path, dylib, remove=False):
    """Patch a file in place atomically (write to a temp file next to it, then rename)."""
    with open(path, "rb") as f:
        data = f.read()
    new, status = patch_bytes(data, dylib, remove)
    if status in ("inserted", "removed"):
        tmp = path + ".insert_dylib.tmp"
        with open(tmp, "wb") as f:
            f.write(new)
        os.chmod(tmp, os.stat(path).st_mode & 0o7777)
        os.replace(tmp, path)
    return status

def main(argv=None):
    argv = sys.argv[1:] if argv is None else argv
    args = [a for a in argv if a != "--remove"]
    if len(args) != 2:
        print(__doc__); return 2
    try:
        status = patch(args[0], args[1], "--remove" in argv)
    except (PatchError, OSError) as e:
        print("insert_dylib:", e, file=sys.stderr); return 1
    print(status, args[1]); return 0

if __name__ == "__main__":
    sys.exit(main())
