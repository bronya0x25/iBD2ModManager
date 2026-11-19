#!/usr/bin/env python3
"""spine_skel41to42.py: convert a Spine 4.1 binary skeleton (.skel) into a Spine 4.2 binary skeleton.

    python3 -I tools/spine_skel41to42.py <in.skel> <out.skel> [-q]

Exit 0: converted. Exit 2: the skeleton holds something the 4.2 binary cannot carry (nothing is written).
Exit 1: the input is not a Spine 4.1 binary skeleton, or it is broken (nothing is written).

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
import sys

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


def main(argv):
    quiet = "-q" in argv
    args = [a for a in argv if a != "-q"]
    if len(args) != 2:
        sys.stderr.write(__doc__.split("\n\n")[1] + "\n")
        return 1
    src, dst = args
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
