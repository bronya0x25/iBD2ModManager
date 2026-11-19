#!/usr/bin/env python3
"""spine_skel41to42.py: convert a Spine 4.1 binary skeleton (.skel) into a Spine 4.2 binary skeleton.

    python3 -I tools/spine_skel41to42.py <in.skel> <out.skel> [-q]
    python3 -I tools/spine_skel41to42.py <in folder> <out folder> [-j N] [--copy] [-q]

Exit 0: converted. Exit 2: the skeleton holds something the 4.2 binary cannot carry (nothing is written).
Exit 1: the input is not a Spine 4.1 binary skeleton, or it is broken (nothing is written).

A folder: every Spine 4.1 skeleton under it is converted into the output folder, at the same place, on N workers at
once (-j, one per core when not given). A .skel keeps its name. A .json skeleton goes through spine_json2skel.py first,
which has to sit beside this script, and comes out as a .skel of the same name. Where a folder holds a JSON skeleton
x.json and an x.skel, the JSON is the one taken and x.skel is left out: the loader loads a mod's JSON before its .skel,
and the two are not always the same rig. A skeleton that is already Spine 4.2 is left alone. With --copy every other
file is copied too, so the output is the whole folder with its skeletons in Spine 4.2. The input folder is only read.
Exit 0: nothing failed. Exit 1: at least one skeleton was not converted (the summary names each with the reason).

The two layouts are the ones Esoteric Software documents for the Spine binary format. Every number is carried over
bit for bit: floats and colours are copied as bytes, never decoded. What changes between the two versions:

  header        a reference scale (100, the default) follows the skeleton's height
  bones         editor-only icon and visibility after the colour
  slots         an editor-only visibility
  constraints   the booleans and the numbers that are often zero move into flag bytes (IK, transform, path), and a
                count of physics constraints (none) follows the path constraints
  skins         a skin's name is written in place, an editor-only colour follows it, and it lists physics constraints
  attachments   a flags byte replaces the type byte and says which optional fields follow; a mesh stores its hull
                count before its vertices and no triangle count; a linked mesh names its skin by index
  events        an event's name is written in place
  animations    IK keys carry a flags byte, a count of physics timelines (none) follows the path timelines, and an event
                key writes its own string or none where 4.1 had a byte saying whether one follows. Every other
                timeline has the same bytes in both versions.

One thing the 4.2 binary cannot say: how many triangles a mesh has. Its reader takes (2 x vertices - hull - 2) x 3
indices, the size of a full triangulation. A mesh with another number of triangles gets its hull count restated so
that the reader takes exactly the triangles the mesh has (the hull count is not used to draw). When no hull count
gives that number, the skeleton is not converted (exit 2).

Original code for this project. It contains no Spine Runtimes code. Spine is a product of Esoteric Software.
"""
import os
import re
import shutil
import sys
import time

OUT_VERSION = b"4.2.43"
REFERENCE_SCALE = b"\x42\xc8\x00\x00"          # 100.0, the default
CURVE_STEPPED, CURVE_BEZIER = 1, 2
ZERO, ONE = b"\x00\x00\x00\x00", b"\x3f\x80\x00\x00"

# attachment types, the same numbers in both versions
REGION, BOUNDINGBOX, MESH, LINKEDMESH, PATH, POINT, CLIPPING = range(7)


class Unsupported(Exception):
    """The 4.2 binary cannot carry this skeleton."""


class Broken(Exception):
    """Not a Spine 4.1 binary skeleton, or cut short."""


class Reader:
    def __init__(self, data):
        self.b = data
        self.p = 0

    def take(self, n):
        if n < 0 or self.p + n > len(self.b):
            raise Broken("the file ends in the middle of a value (at byte %d)" % self.p)
        v = self.b[self.p:self.p + n]
        self.p += n
        return v

    def u8(self):
        if self.p >= len(self.b):
            raise Broken("the file ends in the middle of a value (at byte %d)" % self.p)
        v = self.b[self.p]
        self.p += 1
        return v

    def boolean(self):
        return self.u8() != 0

    def varint(self):
        v = shift = 0
        while True:
            c = self.u8()
            v |= (c & 0x7F) << shift
            if not c & 0x80:
                return v
            shift += 7
            if shift > 28:
                raise Broken("a number is longer than five bytes (at byte %d)" % self.p)

    def f32(self):
        return self.take(4)

    def string(self):
        """A string written in place: None, or its UTF-8 bytes."""
        n = self.varint()
        if n == 0:
            return None
        return bytes(self.take(n - 1))


class Writer:
    def __init__(self):
        self.b = bytearray()

    def raw(self, data):
        self.b += data

    def u8(self, v):
        self.b.append(v & 0xFF)

    def varint(self, v):
        if v < 0:
            raise Broken("a negative count")
        while v > 0x7F:
            self.b.append((v & 0x7F) | 0x80)
            v >>= 7
        self.b.append(v)

    def string(self, s):
        if s is None:
            self.b.append(0)
        else:
            self.varint(len(s) + 1)
            self.b += s


def copy_varints(r, w, n):
    for _ in range(n):
        w.varint(r.varint())


def copy_vertices_body(r, w, count, weighted):
    """The vertices themselves, the same bytes in both versions (the count and the weighted mark are not part of it)."""
    start = r.p
    if not weighted:
        r.take(count * 8)
    else:
        for _ in range(count):
            for _ in range(r.varint()):
                r.varint()
                r.take(12)
    w.raw(r.b[start:r.p])


def read_shorts(r):
    n = r.varint()
    raw = r.take(n * 2)
    return [(raw[i] << 8) | raw[i + 1] for i in range(0, n * 2, 2)]


def read_sequence(r):
    """4.1: a presence byte, then count, start, digits, setup index."""
    if not r.boolean():
        return None
    return [r.varint(), r.varint(), r.varint(), r.varint()]


def write_sequence(w, seq):
    for v in seq:
        w.varint(v)


def walk_curve_frames(r, frames, value_bytes, beziers):
    """A curve timeline's keys: the same bytes in both versions."""
    if frames < 1:
        raise Broken("a timeline without keys")
    r.take(4 + value_bytes)
    for _ in range(frames - 1):
        r.take(4 + value_bytes)
        curve = r.u8()
        if curve == CURVE_BEZIER:
            r.take(16 * beziers)
        elif curve > CURVE_BEZIER:
            raise Broken("an unknown curve type %d" % curve)


SLOT_TIMELINES = {1: (4, 4), 2: (3, 3), 3: (7, 7), 4: (6, 6), 5: (1, 1)}       # type: (value bytes, beziers per key)
BONE_TIMELINES = {0: 1, 1: 2, 2: 1, 3: 1, 4: 2, 5: 1, 6: 1, 7: 2, 8: 1, 9: 1}   # type: values per key
PATH_TIMELINES = {0: 1, 1: 1, 2: 3}


def convert_attachment(r, w, key, nonessential, skin_index, stats):
    name = r.varint()                                  # a string reference, 0 when the name is the key
    kind = r.u8()
    flags = kind
    if name and name != key:
        flags |= 8
    if kind == REGION:
        path = r.varint()
        rotation = r.f32()
        rest = r.take(24)                              # x, y, scaleX, scaleY, width, height
        color = r.take(4)
        seq = read_sequence(r)
        if path:
            flags |= 16
        if color != b"\xff\xff\xff\xff":
            flags |= 32
        if seq:
            flags |= 64
        if rotation != ZERO:
            flags |= 128
        w.u8(flags)
        if flags & 8:
            w.varint(name)
        if flags & 16:
            w.varint(path)
        if flags & 32:
            w.raw(color)
        if flags & 64:
            write_sequence(w, seq)
        if flags & 128:
            w.raw(rotation)
        w.raw(rest)
    elif kind in (BOUNDINGBOX, CLIPPING):
        end_slot = r.varint() if kind == CLIPPING else None
        count = r.varint()
        weighted = r.boolean()
        if weighted:
            flags |= 16
        w.u8(flags)
        if flags & 8:
            w.varint(name)
        if kind == CLIPPING:
            w.varint(end_slot)
        w.varint(count)
        copy_vertices_body(r, w, count, weighted)
        if nonessential:
            w.raw(r.take(4))
    elif kind == MESH:
        path = r.varint()
        color = r.take(4)
        count = r.varint()
        uvs = r.take(count * 8)
        triangles = read_shorts(r)
        weighted = r.boolean()
        body = Writer()
        copy_vertices_body(r, body, count, weighted)
        hull = r.varint()
        seq = read_sequence(r)
        edges = size = None
        if nonessential:                               # read before the mesh is judged: the walk stays in step either way
            edges = read_shorts(r)
            size = r.take(8)                           # width, height
        if path:
            flags |= 16
        if color != b"\xff\xff\xff\xff":
            flags |= 32
        if seq:
            flags |= 64
        if weighted:
            flags |= 128
        stats["meshes"] += 1
        if len(triangles) != (2 * count - hull - 2) * 3:
            # the 4.2 reader derives the triangle count: restate the hull count so that it derives this mesh's
            restated = 2 * count - 2 - len(triangles) // 3
            if len(triangles) % 3 or restated < 0:
                raise Unsupported("a mesh with %d vertices has %d triangle indices, which no hull count describes"
                                  % (count, len(triangles)))
            stats["hull restated"] += 1
            hull = restated
        w.u8(flags)
        if flags & 8:
            w.varint(name)
        if flags & 16:
            w.varint(path)
        if flags & 32:
            w.raw(color)
        if flags & 64:
            write_sequence(w, seq)
        w.varint(hull)
        w.varint(count)
        w.raw(body.b)
        w.raw(uvs)
        for t in triangles:
            w.varint(t)
        if nonessential:
            w.varint(len(edges))
            for e in edges:
                w.varint(e)
            w.raw(size)
    elif kind == LINKEDMESH:
        path = r.varint()
        color = r.take(4)
        skin = r.varint()                              # a string reference, 0 for the default skin
        parent = r.varint()
        inherit = r.boolean()
        seq = read_sequence(r)
        if path:
            flags |= 16
        if color != b"\xff\xff\xff\xff":
            flags |= 32
        if seq:
            flags |= 64
        if inherit:
            flags |= 128
        w.u8(flags)
        if flags & 8:
            w.varint(name)
        if flags & 16:
            w.varint(path)
        if flags & 32:
            w.raw(color)
        if flags & 64:
            write_sequence(w, seq)
        w.varint(skin_index(skin))
        w.varint(parent)
        if nonessential:
            w.raw(r.take(8))                           # width, height
    elif kind == PATH:
        closed = r.boolean()
        constant_speed = r.boolean()
        count = r.varint()
        weighted = r.boolean()
        if closed:
            flags |= 16
        if constant_speed:
            flags |= 32
        if weighted:
            flags |= 64
        w.u8(flags)
        if flags & 8:
            w.varint(name)
        w.varint(count)
        copy_vertices_body(r, w, count, weighted)
        w.raw(r.take((count // 3) * 4))                # lengths
        if nonessential:
            w.raw(r.take(4))
    elif kind == POINT:
        w.u8(flags)
        if flags & 8:
            w.varint(name)
        w.raw(r.take(12))                              # rotation, x, y
        if nonessential:
            w.raw(r.take(4))
    else:
        raise Broken("an unknown attachment type %d" % kind)


def scan_skin_names(data, pos, nonessential, strings):
    """The names of the named skins, in order, before any of them is written: a linked mesh names its skin by index
    in 4.2, and that skin may come later in the file. This walks the skins without writing anything."""
    r = Reader(data)
    r.p = pos
    sink = Writer()
    stats = {"meshes": 0, "hull restated": 0}
    names = []

    def slots(count):
        for _ in range(count):
            r.varint()
            for _ in range(r.varint()):
                key = r.varint()
                try:
                    convert_attachment(r, sink, key, nonessential, lambda ref: 0, stats)
                except Unsupported:
                    pass                               # reported by the real pass
                sink.b.clear()

    default_slots = r.varint()
    slots(default_slots)
    for _ in range(r.varint()):
        ref = r.varint()
        names.append(strings[ref - 1] if 0 < ref <= len(strings) else None)
        for _ in range(4):                             # bones, IK, transform and path constraints
            for _ in range(r.varint()):
                r.varint()
        slots(r.varint())
    return default_slots > 0, names


def convert_animation(r, w, event_has_audio):
    w.varint(r.varint())                               # the number of timelines (a size hint)

    start = r.p                                        # slot timelines: the same bytes
    for _ in range(r.varint()):
        r.varint()
        for _ in range(r.varint()):
            kind = r.u8()
            frames = r.varint()
            if kind == 0:
                for _ in range(frames):
                    r.take(4)
                    r.varint()
            elif kind in SLOT_TIMELINES:
                r.varint()
                walk_curve_frames(r, frames, *SLOT_TIMELINES[kind])
            else:
                raise Broken("an unknown slot timeline type %d" % kind)
    for _ in range(r.varint()):                        # bone timelines: the same bytes
        r.varint()
        for _ in range(r.varint()):
            kind = r.u8()
            frames = r.varint()
            r.varint()
            if kind not in BONE_TIMELINES:
                raise Broken("an unknown bone timeline type %d" % kind)
            walk_curve_frames(r, frames, 4 * BONE_TIMELINES[kind], BONE_TIMELINES[kind])
    w.raw(r.b[start:r.p])

    n = r.varint()                                     # IK timelines: a flags byte in front of every key
    w.varint(n)
    for _ in range(n):
        w.varint(r.varint())                           # the constraint
        frames = r.varint()
        w.varint(frames)
        w.varint(r.varint())                           # the number of curves
        if frames < 1:
            raise Broken("an IK timeline without keys")
        curve = 0
        beziers = b""
        for frame in range(frames):
            time, mix, softness = r.f32(), r.f32(), r.f32()
            if frame:
                curve = r.u8()
                beziers = r.take(32) if curve == CURVE_BEZIER else b""
            bend = r.u8()
            bend = bend - 256 if bend > 127 else bend
            compress, stretch = r.boolean(), r.boolean()
            flags = 0
            if mix != ZERO:
                flags |= 1
                if mix != ONE:
                    flags |= 2
            if softness != ZERO:
                flags |= 4
            if bend > 0:
                flags |= 8
            if compress:
                flags |= 16
            if stretch:
                flags |= 32
            if curve == CURVE_STEPPED:
                flags |= 64
            elif curve == CURVE_BEZIER:
                flags |= 128
            elif curve:
                raise Broken("an unknown curve type %d" % curve)
            w.u8(flags)
            w.raw(time)
            if flags & 2:
                w.raw(mix)
            if flags & 4:
                w.raw(softness)
            w.raw(beziers)

    start = r.p
    for _ in range(r.varint()):                        # transform constraint timelines: the same bytes
        r.varint()
        frames = r.varint()
        r.varint()
        walk_curve_frames(r, frames, 24, 6)
    for _ in range(r.varint()):                        # path constraint timelines: the same bytes
        r.varint()
        for _ in range(r.varint()):
            kind = r.u8()
            frames = r.varint()
            r.varint()
            if kind not in PATH_TIMELINES:
                raise Broken("an unknown path timeline type %d" % kind)
            walk_curve_frames(r, frames, 4 * PATH_TIMELINES[kind], PATH_TIMELINES[kind])
    w.raw(r.b[start:r.p])
    w.varint(0)                                        # physics timelines: none

    start = r.p
    for _ in range(r.varint()):                        # attachment timelines: the same bytes
        r.varint()
        for _ in range(r.varint()):
            r.varint()
            for _ in range(r.varint()):
                r.varint()
                kind = r.u8()
                frames = r.varint()
                if kind == 0:                          # deform
                    r.varint()
                    if frames < 1:
                        raise Broken("a deform timeline without keys")
                    r.take(4)
                    for frame in range(frames):
                        count = r.varint()
                        if count:
                            r.varint()
                            r.take(count * 4)
                        if frame == frames - 1:
                            break
                        r.take(4)
                        curve = r.u8()
                        if curve == CURVE_BEZIER:
                            r.take(16)
                        elif curve > CURVE_BEZIER:
                            raise Broken("an unknown curve type %d" % curve)
                elif kind == 1:                        # sequence
                    r.take(frames * 12)
                else:
                    raise Broken("an unknown attachment timeline type %d" % kind)
    for _ in range(r.varint()):                        # draw order: the same bytes
        r.take(4)
        for _ in range(r.varint()):
            r.varint()
            r.varint()
    w.raw(r.b[start:r.p])

    n = r.varint()                                     # event keys: 4.1 says with a byte whether a key has its own
    w.varint(n)                                        # string, 4.2 writes the string, or none for the event's own
    for _ in range(n):
        start = r.p
        r.take(4)                                      # time
        index = r.varint()
        r.varint()                                     # int value
        r.take(4)                                      # float value
        w.raw(r.b[start:r.p])
        if r.boolean():
            text = r.string()
            w.string(text if text is not None else b"")
        else:
            w.string(None)
        if index >= len(event_has_audio):
            raise Broken("an event key names event %d of %d" % (index, len(event_has_audio)))
        if event_has_audio[index]:
            w.raw(r.take(8))                           # volume, balance


def convert(data, stats=None):
    """Spine 4.1 binary skeleton bytes -> Spine 4.2 binary skeleton bytes. Raises Unsupported or Broken."""
    if stats is None:
        stats = {}
    stats.update({"meshes": 0, "hull restated": 0})
    r = Reader(data)
    w = Writer()

    w.raw(r.take(8))                                   # hash
    version = r.string()
    if version is None or not version.startswith(b"4.1"):
        raise Broken("not a Spine 4.1 binary skeleton (version %r)" % (version,))
    stats["version"] = version.decode("ascii", "replace")
    w.string(OUT_VERSION)
    w.raw(r.take(16))                                  # x, y, width, height
    w.raw(REFERENCE_SCALE)
    nonessential = r.boolean()
    w.u8(1 if nonessential else 0)
    if nonessential:
        w.raw(r.take(4))                               # fps
        w.string(r.string())                           # images path
        w.string(r.string())                           # audio path

    strings = []
    n = r.varint()
    w.varint(n)
    for _ in range(n):
        s = r.string()
        strings.append(s)
        w.string(s)

    def string_at(ref, what):
        if ref == 0:
            return None
        if ref > len(strings):
            raise Broken("%s refers to string %d of %d" % (what, ref, len(strings)))
        return strings[ref - 1]

    n = r.varint()                                     # bones
    w.varint(n)
    for i in range(n):
        w.string(r.string())
        if i:
            w.varint(r.varint())
        w.raw(r.take(32))                              # rotation, x, y, scaleX, scaleY, shearX, shearY, length
        w.varint(r.varint())                           # how it inherits: the same five values in the same order
        w.u8(r.u8())                                   # needs a skin
        if nonessential:
            w.raw(r.take(4))                           # colour
            w.string(None)                             # icon
            w.u8(1)                                    # visible
    stats["bones"] = n

    n = r.varint()                                     # slots
    w.varint(n)
    for _ in range(n):
        w.string(r.string())
        w.varint(r.varint())
        w.raw(r.take(8))                               # colour, dark colour
        w.varint(r.varint())                           # attachment
        w.varint(r.varint())                           # blend mode
        if nonessential:
            w.u8(1)                                    # visible
    stats["slots"] = n

    n = r.varint()                                     # IK constraints
    w.varint(n)
    for _ in range(n):
        w.string(r.string())
        w.varint(r.varint())                           # order
        skin_required = r.boolean()
        bones = r.varint()
        w.varint(bones)
        copy_varints(r, w, bones)
        w.varint(r.varint())                           # target
        mix, softness = r.f32(), r.f32()
        bend = r.u8()
        bend = bend - 256 if bend > 127 else bend
        compress, stretch, uniform = r.boolean(), r.boolean(), r.boolean()
        flags = (1 if skin_required else 0) | (2 if bend > 0 else 0) | (4 if compress else 0) \
            | (8 if stretch else 0) | (16 if uniform else 0)
        if mix != ZERO:
            flags |= 32
            if mix != ONE:
                flags |= 64
        if softness != ZERO:
            flags |= 128
        w.u8(flags)
        if flags & 64:
            w.raw(mix)
        if flags & 128:
            w.raw(softness)

    n = r.varint()                                     # transform constraints
    w.varint(n)
    for _ in range(n):
        w.string(r.string())
        w.varint(r.varint())
        skin_required = r.boolean()
        bones = r.varint()
        w.varint(bones)
        copy_varints(r, w, bones)
        w.varint(r.varint())
        local, relative = r.boolean(), r.boolean()
        v = [r.f32() for _ in range(12)]               # 6 offsets (rotation, x, y, scaleX, scaleY, shearY), 6 mixes
        flags = (1 if skin_required else 0) | (2 if local else 0) | (4 if relative else 0)
        for i in range(5):
            if v[i] != ZERO:
                flags |= 8 << i
        w.u8(flags)
        for i in range(5):
            if v[i] != ZERO:
                w.raw(v[i])
        flags = 0
        for i in range(5, 12):
            if v[i] != ZERO:
                flags |= 1 << (i - 5)
        w.u8(flags)
        for i in range(5, 12):
            if v[i] != ZERO:
                w.raw(v[i])

    n = r.varint()                                     # path constraints
    w.varint(n)
    for _ in range(n):
        w.string(r.string())
        w.varint(r.varint())
        w.u8(r.u8())                                   # needs a skin
        bones = r.varint()
        w.varint(bones)
        copy_varints(r, w, bones)
        w.varint(r.varint())                           # target slot
        position_mode, spacing_mode, rotate_mode = r.varint(), r.varint(), r.varint()
        if position_mode > 1 or spacing_mode > 3 or rotate_mode > 2:
            raise Broken("a path constraint with an unknown mode")
        offset_rotation = r.f32()
        flags = position_mode | (spacing_mode << 1) | (rotate_mode << 3)
        if offset_rotation != ZERO:
            flags |= 128
        w.u8(flags)
        if flags & 128:
            w.raw(offset_rotation)
        w.raw(r.take(20))                              # position, spacing, mixRotate, mixX, mixY

    w.varint(0)                                        # physics constraints: none

    has_default, skin_names = scan_skin_names(data, r.p, nonessential, strings)

    def skin_index(ref):
        if ref == 0:
            if not has_default:
                raise Broken("a linked mesh names the default skin, and there is none")
            return 0
        name = string_at(ref, "a linked mesh's skin")
        if name not in skin_names:
            raise Broken("a linked mesh names a skin that does not exist")
        return skin_names.index(name) + (1 if has_default else 0)

    def convert_slots(count):
        for _ in range(count):
            w.varint(r.varint())                       # slot
            attachments = r.varint()
            w.varint(attachments)
            for _ in range(attachments):
                key = r.varint()
                w.varint(key)
                convert_attachment(r, w, key, nonessential, skin_index, stats)

    count = r.varint()                                 # the default skin
    w.varint(count)
    convert_slots(count)
    n = r.varint()                                     # the named skins
    w.varint(n)
    for _ in range(n):
        w.string(string_at(r.varint(), "a skin's name"))
        if nonessential:
            w.raw(b"\x99\xad\xff\xff")                 # editor-only colour
        for _ in range(4):                             # bones, IK, transform and path constraints
            k = r.varint()
            w.varint(k)
            copy_varints(r, w, k)
        w.varint(0)                                    # physics constraints: none
        count = r.varint()
        w.varint(count)
        convert_slots(count)
    stats["skins"] = n + (1 if has_default else 0)

    event_has_audio = []
    n = r.varint()                                     # events
    w.varint(n)
    for _ in range(n):
        w.string(string_at(r.varint(), "an event's name"))
        w.varint(r.varint())                           # int value
        w.raw(r.take(4))                               # float value
        w.string(r.string())                           # string value
        audio = r.string()
        w.string(audio)
        event_has_audio.append(audio is not None)
        if audio is not None:
            w.raw(r.take(8))                           # volume, balance

    n = r.varint()                                     # animations
    w.varint(n)
    for _ in range(n):
        w.string(r.string())
        convert_animation(r, w, event_has_audio)
    stats["animations"] = n

    if r.p != len(data):
        raise Broken("%d bytes are left after the last animation" % (len(data) - r.p))
    return bytes(w.b)


# ---------------------------------------------------------------- a folder of skeletons ----
SKEL_NAMES = (".skel", ".skel.bytes")
VERSION_KEY = re.compile(rb'"spine"[ \t\r\n]*:[ \t\r\n]*"([^"]{0,64})"')
MIB = 1048576.0
_json_writer = None


def version_of(text):
    """b"4.1" or b"4.1.24" -> 401 (major x 100 + minor). 0 when the bytes are not a version."""
    m = re.fullmatch(rb"(\d+)\.(\d+)(\..*)?", text, re.S)
    if not m or int(m.group(1)) > 99 or int(m.group(2)) > 99:
        return 0
    return int(m.group(1)) * 100 + int(m.group(2))


def version_binary(data):
    """A binary skeleton: 8 bytes of hash, then the version as a string written in place."""
    p, v, shift = 8, 0, 0
    while True:
        if p >= len(data):
            return 0
        c = data[p]
        p += 1
        v |= (c & 0x7F) << shift
        if not c & 0x80:
            break
        if shift == 28:
            return 0
        shift += 7
    if v < 2 or v - 1 > len(data) - p:
        return 0
    return version_of(data[p:p + v - 1])


def skeleton_version(data):
    """(version, is_json) of a skeleton file: 401 for Spine 4.1, 0 when it names no version. A JSON skeleton names it
    in the first "spine" key whose value reads as a version. The same rule as bd2_skel_version in core/skelconv.c."""
    i = 3 if data[:3] == b"\xef\xbb\xbf" else 0
    while i < len(data) and data[i] in b" \t\r\n":
        i += 1
    v = version_binary(data)                           # one binary in 256 has a hash that begins with "{"
    if v or data[i:i + 1] != b"{":
        return v, False
    for m in VERSION_KEY.finditer(data, i):
        v = version_of(m.group(1))
        if v:
            return v, True
    return 0, True


def json_writer():
    """tools/spine_json2skel.py, loaded from beside this script (python3 -I leaves the script's folder off the path)."""
    global _json_writer
    if _json_writer is None:
        import importlib.util
        path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "spine_json2skel.py")
        if not os.path.isfile(path):
            raise Broken("a JSON skeleton needs spine_json2skel.py beside this script")
        spec = importlib.util.spec_from_file_location("spine_json2skel", path)
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        _json_writer = module
    return _json_writer


def write_file(dst, data):
    os.makedirs(os.path.dirname(dst) or ".", exist_ok=True)
    tmp = dst + ".tmp"
    with open(tmp, "wb") as f:
        f.write(data)
    os.replace(tmp, dst)


def copy_file(src, dst):
    os.makedirs(os.path.dirname(dst) or ".", exist_ok=True)
    tmp = dst + ".tmp"
    shutil.copy2(src, tmp)
    os.replace(tmp, dst)


def is_json_skeleton(path):
    try:
        with open(path, "rb") as f:
            version, is_json = skeleton_version(f.read())
    except OSError:
        return False
    return is_json and version != 0


def folder_tasks(src, dst, copy):
    """Every file of a folder run: (kind, source, output, name inside the folder, copy). Kinds: "skel" a file with a
    skeleton's name, "json" a .json that may be a skeleton, "twin" a .skel whose output name a JSON skeleton beside
    it takes, "copy" any other file (only with --copy). Files and folders whose name begins with a dot are passed
    over."""
    tasks = []
    for folder, dirs, files in os.walk(src):
        dirs[:] = sorted(d for d in dirs if not d.startswith(".") and d != "__MACOSX")
        files = sorted(f for f in files if not f.startswith("."))
        binaries = set(f.lower() for f in files if f.lower().endswith(SKEL_NAMES))
        taken = set()                                  # the .skel names a JSON skeleton of the folder comes out under
        for f in files:
            name = f.lower()[:-5] + ".skel"
            if f.lower().endswith(".json") and name in binaries and is_json_skeleton(os.path.join(folder, f)):
                taken.add(name)
        rel_folder = os.path.relpath(folder, src)
        out_folder = dst if rel_folder == "." else os.path.join(dst, rel_folder)
        for f in files:
            path = os.path.join(folder, f)
            rel = f if rel_folder == "." else os.path.join(rel_folder, f)
            low = f.lower()
            if low.endswith(SKEL_NAMES):
                tasks.append(("twin" if low in taken else "skel", path, os.path.join(out_folder, f), rel, copy))
            elif low.endswith(".json"):
                tasks.append(("json", path, os.path.join(out_folder, f[:-5] + ".skel"), rel, copy))
            elif copy:
                tasks.append(("copy", path, os.path.join(out_folder, f), rel, copy))

    def size(task):
        try:
            return os.path.getsize(task[1])
        except OSError:
            return 0
    tasks.sort(key=size, reverse=True)                 # the large ones first, so the workers end together
    return tasks


def folder_skeleton(src, dst, kind, res):
    """Converts one file that may be a skeleton and fills in the answer. Raises what convert raises."""
    with open(src, "rb") as f:
        data = f.read()
    version, is_json = skeleton_version(data)
    if version > 401:
        res["status"] = "newer"
    elif version == 0 and kind != "skel":
        res["status"] = "other"                        # a .json that is not a skeleton
    elif version == 0:
        res["why"] = "not a Spine skeleton, or one that names no version"
    elif version < 401:
        res["why"] = "made for Spine %d.%d, and only Spine 4.1 is converted" % (version // 100, version % 100)
    else:
        t0 = time.perf_counter()
        binary = data
        if is_json:
            writer = json_writer()
            try:
                binary = writer.convert(data)
            except writer.Unsupported as e:
                res["why"] = "the Spine 4.1 binary cannot carry it: %s" % e
                return
            except Exception as e:                     # the writer's own errors for a broken JSON
                res["why"] = "broken JSON skeleton: %s: %s" % (type(e).__name__, e)
                return
        stats = {}
        out = convert(binary, stats)
        write_file(dst, out)
        res.update(status="converted", json=is_json, version=stats["version"], size_in=len(binary), size_out=len(out),
                   size_json=len(data) if is_json else 0, meshes=stats["meshes"], restated=stats["hull restated"],
                   seconds=time.perf_counter() - t0)


def folder_file(task):
    """One file of a folder run, in a worker. It never raises: what went wrong is part of the answer."""
    kind, src, dst, rel, copy = task
    res = {"rel": rel, "kind": kind, "status": "failed", "why": "", "copied": False}
    try:
        if kind == "copy":
            copy_file(src, dst)
            res.update(status="copied", copied=True)
        elif kind == "twin":
            res["status"] = "twin"                     # the JSON skeleton beside it is the one taken
        else:
            folder_skeleton(src, dst, kind, res)
    except Unsupported as e:
        res["why"] = "the Spine 4.2 binary cannot carry it: %s" % e
    except Broken as e:
        res["why"] = "broken: %s" % e
    except Exception as e:                             # an unreadable file, a full disk, no memory
        res["why"] = "%s: %s" % (type(e).__name__, e)
    if copy and kind != "copy" and res["status"] in ("failed", "newer", "other"):
        try:                                           # what is not converted goes over as it is
            copy_file(src, os.path.join(os.path.dirname(dst), os.path.basename(src)))
            res["copied"] = True
        except Exception as e:
            why = "Not copied: %s: %s" % (type(e).__name__, e)
            res.update(status="failed", why=res["why"] + ". " + why if res["why"] else why)
    return res


def ignore_interrupt():
    import signal
    signal.signal(signal.SIGINT, signal.SIG_IGN)       # Ctrl-C is the parent's to handle


def run_folder(src, dst, jobs, copy, quiet):
    a, b = os.path.realpath(src), os.path.realpath(dst)
    if a == b or (b + os.sep).startswith(a + os.sep) or (a + os.sep).startswith(b + os.sep):
        sys.stderr.write("the output folder has to be outside the input folder, and the input outside the output\n")
        return 1
    if os.path.exists(dst) and not os.path.isdir(dst):
        sys.stderr.write("%s is not a folder\n" % dst)
        return 1
    tasks = folder_tasks(src, dst, copy)
    if not any(t[0] != "copy" for t in tasks):
        sys.stderr.write("no .skel or .json file under %s\n" % src)
        return 1
    jobs = max(1, min(jobs or os.cpu_count() or 1, len(tasks)))
    t0 = time.perf_counter()
    results = []

    def took(res):
        results.append(res)
        if res["status"] == "converted" and not quiet:
            print("%s: Spine %s %s, %d -> %d bytes" % (res["rel"], res["version"], "JSON" if res["json"] else "binary",
                                                        res["size_json"] or res["size_in"], res["size_out"]))

    executor, futures = None, []
    if jobs > 1:
        try:
            from concurrent.futures import ProcessPoolExecutor, as_completed
            executor = ProcessPoolExecutor(max_workers=jobs, initializer=ignore_interrupt)
            futures = [executor.submit(folder_file, t) for t in tasks]
        except (ImportError, OSError, NotImplementedError) as e:   # a system without what multiprocessing needs
            sys.stderr.write("no workers here (%s), converting one file at a time\n" % e)
            executor, jobs = None, 1
    try:
        if executor:
            for future in as_completed(futures):
                took(future.result())
        else:
            for t in tasks:
                took(folder_file(t))
    except (KeyboardInterrupt, Exception) as e:        # Ctrl-C, or a worker that the system ended
        done = len(results)
        if executor:
            for future in futures:
                future.cancel()
            executor.shutdown(wait=True)               # the files being written are finished first
            done = sum(1 for f in futures if f.done() and not f.cancelled() and not f.exception())
        for t in tasks:                                # what a run on one worker left half written
            for half in (t[2], os.path.join(os.path.dirname(t[2]), os.path.basename(t[1]))):
                try:
                    os.remove(half + ".tmp")
                except OSError:
                    pass
        if isinstance(e, KeyboardInterrupt):
            sys.stderr.write("stopped: %d of %d files were done\n" % (done, len(tasks)))
            return 130
        sys.stderr.write("a worker ended early (%s: %s), %d of %d files were done. Running out of memory is the usual "
                         "reason: run again with a smaller -j\n" % (type(e).__name__, e, done, len(tasks)))
        return 1
    if executor:
        executor.shutdown()

    by = {}
    for res in sorted(results, key=lambda r: r["rel"]):
        by.setdefault(res["status"], []).append(res)
    done, failed, twins = by.get("converted", []), by.get("failed", []), by.get("twin", [])
    from_json = sum(1 for r in done if r["json"])
    print("Converted %s to Spine %s in %.1f s on %s (%d binary, %d JSON, %.1f MiB of Spine 4.1 binary in, "
          "%.1f MiB out)."
          % (counted(len(done), "skeleton"), OUT_VERSION.decode(), time.perf_counter() - t0, counted(jobs, "worker"),
             len(done) - from_json, from_json, sum(r["size_in"] for r in done) / MIB,
             sum(r["size_out"] for r in done) / MIB))
    restated = [r for r in done if r["restated"]]
    if restated:
        print("Hull count restated: %s in %s." % (counted(sum(r["restated"] for r in restated), "mesh", "meshes"),
                                                  counted(len(restated), "skeleton")))
    if by.get("newer"):
        print("Already Spine 4.2 or newer, left alone: %d" % len(by["newer"]))
    if twins:
        print("Left out, the JSON skeleton of the same name beside it is the one taken: %d" % len(twins))
        for res in twins:
            print("  %s" % res["rel"])
    if copy:
        print("Copied as they are: %s" % counted(sum(1 for r in results if r["copied"]), "file"))
    if failed:
        print("Not converted: %d" % len(failed))
        for res in failed:
            print("  %s: %s" % (res["rel"], res["why"]))
    return 1 if failed else 0


def counted(n, one, many=None):
    return "%d %s" % (n, one if n == 1 else many or one + "s")


def parse_args(argv):
    """(paths, quiet, copy, jobs), or None when the arguments make no sense."""
    paths, quiet, copy, jobs = [], False, False, None
    i = 0
    while i < len(argv):
        a = argv[i]
        i += 1
        if a == "-q":
            quiet = True
        elif a == "--copy":
            copy = True
        elif a in ("-j", "--jobs") or (a.startswith("-j") and a[2:].isdigit()):
            value = a[2:] if a not in ("-j", "--jobs") else argv[i] if i < len(argv) else ""
            i += a in ("-j", "--jobs")
            if not value.isdigit() or int(value) < 1:
                return None
            jobs = int(value)
        else:
            paths.append(a)
    return (paths, quiet, copy, jobs) if len(paths) == 2 else None


def main(argv):
    for stream in (sys.stdout, sys.stderr):            # a console that cannot show a file's name prints it escaped
        try:
            stream.reconfigure(errors="backslashreplace")
        except (AttributeError, ValueError):
            pass
    parsed = parse_args(argv)
    if parsed is None:
        sys.stderr.write(__doc__.split("\n\n")[1] + "\n")
        return 1
    (src, dst), quiet, copy, jobs = parsed
    if os.path.isdir(src):
        return run_folder(src, dst, jobs, copy, quiet)
    stats = {}
    try:
        with open(src, "rb") as f:
            data = f.read()
        out = convert(data, stats)
    except Unsupported as e:
        sys.stderr.write("not converted: %s\n" % e)
        return 2
    except (Broken, OSError) as e:
        sys.stderr.write("cannot convert: %s\n" % e)
        return 1
    tmp = dst + ".tmp"
    with open(tmp, "wb") as f:
        f.write(out)
    os.replace(tmp, dst)
    if not quiet:
        print("%s: Spine %s, %d bytes -> Spine %s, %d bytes (%d bones, %d slots, %d skins, %d animations, "
              "%d meshes, %d with a restated hull count)"
              % (os.path.basename(src), stats["version"], len(data), OUT_VERSION.decode(), len(out), stats["bones"],
                 stats["slots"], stats["skins"], stats["animations"], stats["meshes"], stats["hull restated"]))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
