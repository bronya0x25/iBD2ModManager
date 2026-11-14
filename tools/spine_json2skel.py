#!/usr/bin/env python3
"""Converts a Spine 4.1 JSON skeleton to Spine 4.1 binary (.skel).

    python3 -I spine_json2skel.py <in.json> <out.skel> [--strip-nonessential] [-q]

The game (spine-unity 4.1) parses a binary skeleton 5-10x faster than the JSON
and never holds the JSON's 2x managed string, so the loader's bake hands it the
binary instead of the author's JSON.  The loader does that with core/skelconv.c,
a C port of this tool; regtest/run.sh checks that both give the same bytes and
exit codes on regtest/skel/.

The writer implements the Spine 4.1 JSON format and the Spine 4.1 binary
format as Esoteric Software documents them (esotericsoftware.com/spine-json-format,
esotericsoftware.com/spine-binary-format), with every default the runtime
applies, so the binary loads into the same SkeletonData as the JSON does. It
contains no Spine Runtimes code. tools/spine_verify/ checks its output against
the official reader.

Numbers: the JSON reader parses every number straight to float32
(float.TryParse); here a number goes decimal -> double -> float32.  The two can
differ only when the double lands exactly on a float32 midpoint, which needs a
decimal of more than ~16 significant digits or an odd integer above 2^24; the
Spine editor writes neither.  Integers the reader takes as `(int)(float)x` go
through float32 here too.

Exit status: 0 converted, 2 the skeleton uses something the 4.1 binary format
cannot represent (keep the JSON), 1 any other error.  As a module:
convert(json_bytes, nonessential=True) -> bytes, raising Unsupported for the
exit-2 cases.
"""
import argparse
import base64
import json
import os
import struct
import sys
import time

# SkeletonBinary.cs constants.
BONE_TIMELINES = {"rotate": 0, "translate": 1, "translatex": 2, "translatey": 3, "scale": 4,
                  "scalex": 5, "scaley": 6, "shear": 7, "shearx": 8, "sheary": 9}
SLOT_ATTACHMENT, SLOT_RGBA, SLOT_RGB, SLOT_RGBA2, SLOT_RGB2, SLOT_ALPHA = range(6)
ATTACHMENT_DEFORM, ATTACHMENT_SEQUENCE = range(2)
PATH_POSITION, PATH_SPACING, PATH_MIX = range(3)
CURVE_LINEAR, CURVE_STEPPED, CURVE_BEZIER = range(3)

# Enum orders the binary reader indexes (lower-cased: SkeletonJson parses names ignoring case).
TRANSFORM_MODES = ["normal", "onlytranslation", "norotationorreflection", "noscale", "noscaleorreflection"]
BLEND_MODES = ["normal", "additive", "multiply", "screen"]
POSITION_MODES = ["fixed", "percent"]
SPACING_MODES = ["length", "fixed", "percent", "proportional"]
ROTATE_MODES = ["tangent", "chain", "chainscale"]
ATTACHMENT_TYPES = ["region", "boundingbox", "mesh", "linkedmesh", "path", "point", "clipping"]
SEQUENCE_MODES = ["hold", "once", "loop", "pingpong", "oncereverse", "loopreverse", "pingpongreverse"]

# Nonessential colors the editor writes when the JSON has none (the runtime never reads them).
DEFAULT_COLOR = {"bone": "989898ff", "boundingbox": "60f000ff", "path": "ff7f00ff",
                 "point": "f1f100ff", "clipping": "ce3a3aff"}

F32 = struct.Struct(">f")
I32 = struct.Struct(">i")
U32 = struct.Struct(">I")
F32_NATIVE = struct.Struct("f")


class Unsupported(Exception):
    """The skeleton uses something the 4.1 binary format cannot carry."""


def f32(v) -> float:
    return F32_NATIVE.unpack(F32_NATIVE.pack(v))[0]


def jint(v) -> int:
    """SkeletonJson.GetInt: (int)(float)value."""
    return int(f32(v))


def enum_index(names, value, what):
    try:
        return names.index(value.lower())
    except ValueError:
        raise Unsupported(f"unknown {what}: {value!r}") from None


def rgba8888(hex_string, length=8) -> int:
    """SkeletonJson.ToColor packed the way the binary stores it: 0xRRGGBBAA."""
    if len(hex_string) < length:
        raise ValueError(f"color must have {length} hex digits: {hex_string!r}")
    return int(hex_string[:8], 16) if length == 8 else int(hex_string[:6], 16)


def color_bytes(hex_string, length):
    if len(hex_string) < length:
        raise ValueError(f"color must have {length} hex digits: {hex_string!r}")
    return bytes(int(hex_string[i:i + 2], 16) for i in range(0, length, 2))


class Output:
    """SkeletonInput in reverse: big-endian fixed ints and floats, varints, UTF-8 strings."""

    def __init__(self, strings: dict):
        self.b = bytearray()
        self.strings = strings  # shared string table: str -> index (StringRef = index + 1)

    def byte(self, v):
        self.b.append(v & 0xFF)

    def boolean(self, v):
        self.b.append(1 if v else 0)

    def int32(self, v):
        self.b += I32.pack(v) if v < 0x80000000 else U32.pack(v)

    def varint(self, v, optimize_positive=True):
        if not optimize_positive:
            v = (v << 1) ^ (v >> 31)
        v &= 0xFFFFFFFF
        while v > 0x7F:
            self.b.append((v & 0x7F) | 0x80)
            v >>= 7
        self.b.append(v)

    def float(self, v):
        self.b += F32.pack(v)

    def floats(self, values):
        self.b += struct.pack(f">{len(values)}f", *values)

    def string(self, s):
        if s is None:
            self.varint(0)
            return
        raw = s.encode("utf-8")
        self.varint(len(raw) + 1)
        self.b += raw

    def ref(self, s):
        if s is None:
            self.varint(0)
            return
        i = self.strings.get(s)
        if i is None:
            i = self.strings[s] = len(self.strings)
        self.varint(i + 1)

    def shorts(self, values):
        self.varint(len(values))
        try:
            self.b += struct.pack(f">{len(values)}H", *(jint(v) for v in values))
        except struct.error:
            raise Unsupported("mesh index above 65535 (the binary stores triangles and edges as shorts)") from None


class Writer:
    def __init__(self, root: dict, nonessential: bool):
        self.root = root
        self.nonessential = nonessential
        self.strings = {}
        self.out = Output(self.strings)
        self.bones = {b["name"]: i for i, b in enumerate(root.get("bones", []))}
        self.slots = {s["name"]: i for i, s in enumerate(root.get("slots", []))}
        self.ik = {c["name"]: i for i, c in enumerate(root.get("ik", []))}
        self.transform = {c["name"]: i for i, c in enumerate(root.get("transform", []))}
        self.path = {c["name"]: c for c in root.get("path", [])}
        self.path_index = {c["name"]: i for i, c in enumerate(root.get("path", []))}
        self.events = {name: i for i, name in enumerate(root.get("events", {}))}
        skins = root.get("skins", [])
        if isinstance(skins, dict):
            raise Unsupported("skins as an object (pre-3.8 JSON)")
        # The binary stores the default skin first and the rest in order.
        default = [s for s in skins if s["name"] == "default"]
        self.skins = default + [s for s in skins if s["name"] != "default"]
        self.skin_index = {s["name"]: i for i, s in enumerate(self.skins)}

    def find(self, table, name, what):
        try:
            return table[name]
        except KeyError:
            raise ValueError(f"{what} not found: {name}") from None

    # --- ReadSkeletonData -------------------------------------------------------------------------

    def write(self) -> bytes:
        root, o = self.root, self.out
        skeleton = root.get("skeleton", {})
        version = skeleton.get("spine") or ""
        if not version.startswith("4.1."):
            raise Unsupported(f"skeleton version {version!r} (this writer is 4.1 only)")

        head = Output(self.strings)
        head.b += struct.pack(">q", skeleton_hash(skeleton.get("hash")))
        head.string(version)
        for k in ("x", "y", "width", "height"):
            head.float(skeleton.get(k, 0))
        head.boolean(self.nonessential)
        if self.nonessential:
            head.float(skeleton.get("fps", 30))
            head.string(skeleton.get("images"))
            head.string(skeleton.get("audio"))

        self.write_bones()
        self.write_slots()
        self.write_ik()
        self.write_transform()
        self.write_path()
        self.write_skins()
        self.write_events()
        animations = root.get("animations", {})
        o.varint(len(animations))
        for name, anim in animations.items():
            o.string(name)
            self.write_animation(anim, name)

        table = Output({})
        table.varint(len(self.strings))
        for s in self.strings:  # dicts keep insertion order = index order
            table.string(s)
        return bytes(head.b + table.b + o.b)

    def write_bones(self):
        o = self.out
        bones = self.root.get("bones", [])
        o.varint(len(bones))
        for i, b in enumerate(bones):
            o.string(b["name"])
            if i == 0:
                if "parent" in b:
                    raise ValueError(f"first bone {b['name']} has a parent")
            else:
                if "parent" not in b:
                    raise Unsupported(f"second root bone {b['name']} (the binary gives every bone after the first a parent)")
                parent = self.find(self.bones, b["parent"], "parent bone")
                if parent >= i:
                    raise ValueError(f"bone {b['name']} comes before its parent")
                o.varint(parent)
            o.float(b.get("rotation", 0))
            o.float(b.get("x", 0))
            o.float(b.get("y", 0))
            o.float(b.get("scaleX", 1))
            o.float(b.get("scaleY", 1))
            o.float(b.get("shearX", 0))
            o.float(b.get("shearY", 0))
            o.float(b.get("length", 0))
            o.varint(enum_index(TRANSFORM_MODES, b.get("transform", "normal"), "bone transform"))
            o.boolean(b.get("skin", False))
            if self.nonessential:
                o.int32(rgba8888(b.get("color", DEFAULT_COLOR["bone"])))

    def write_slots(self):
        o = self.out
        slots = self.root.get("slots", [])
        o.varint(len(slots))
        for s in slots:
            o.string(s["name"])
            o.varint(self.find(self.bones, s["bone"], "slot bone"))
            o.int32(rgba8888(s.get("color", "ffffffff")))
            o.int32(rgba8888(s["dark"], 6) if "dark" in s else -1)
            o.ref(s.get("attachment"))
            o.varint(enum_index(BLEND_MODES, s.get("blend", "normal"), "blend mode"))

    def constraint_head(self, c):
        o = self.out
        o.string(c["name"])
        o.varint(jint(c.get("order", 0)))
        o.boolean(c.get("skin", False))
        bones = c.get("bones", [])
        o.varint(len(bones))
        for name in bones:
            o.varint(self.find(self.bones, name, "constraint bone"))

    def write_ik(self):
        o = self.out
        constraints = self.root.get("ik", [])
        o.varint(len(constraints))
        for c in constraints:
            self.constraint_head(c)
            o.varint(self.find(self.bones, c["target"], "IK target bone"))
            o.float(c.get("mix", 1))
            o.float(c.get("softness", 0))
            o.byte(1 if c.get("bendPositive", True) else -1)
            o.boolean(c.get("compress", False))
            o.boolean(c.get("stretch", False))
            o.boolean(c.get("uniform", False))

    def write_transform(self):
        o = self.out
        constraints = self.root.get("transform", [])
        o.varint(len(constraints))
        for c in constraints:
            self.constraint_head(c)
            o.varint(self.find(self.bones, c["target"], "transform constraint target bone"))
            o.boolean(c.get("local", False))
            o.boolean(c.get("relative", False))
            for k in ("rotation", "x", "y", "scaleX", "scaleY", "shearY"):
                o.float(c.get(k, 0))
            mix_x, mix_scale_x = c.get("mixX", 1), c.get("mixScaleX", 1)
            o.float(c.get("mixRotate", 1))
            o.float(mix_x)
            o.float(c.get("mixY", mix_x))
            o.float(mix_scale_x)
            o.float(c.get("mixScaleY", mix_scale_x))
            o.float(c.get("mixShearY", 1))

    def write_path(self):
        o = self.out
        constraints = self.root.get("path", [])
        o.varint(len(constraints))
        for c in constraints:
            self.constraint_head(c)
            o.varint(self.find(self.slots, c["target"], "path target slot"))
            o.varint(enum_index(POSITION_MODES, c.get("positionMode", "percent"), "position mode"))
            o.varint(enum_index(SPACING_MODES, c.get("spacingMode", "length"), "spacing mode"))
            o.varint(enum_index(ROTATE_MODES, c.get("rotateMode", "tangent"), "rotate mode"))
            o.float(c.get("rotation", 0))
            o.float(c.get("position", 0))
            o.float(c.get("spacing", 0))
            mix_x = c.get("mixX", 1)
            o.float(c.get("mixRotate", 1))
            o.float(mix_x)
            o.float(c.get("mixY", mix_x))

    # --- ReadSkin / ReadAttachment ----------------------------------------------------------------

    def write_skins(self):
        o = self.out
        has_default = bool(self.skins) and self.skins[0]["name"] == "default"
        if has_default:
            skin = self.skins[0]
            for k in ("bones", "ik", "transform", "path"):
                if skin.get(k):
                    raise Unsupported(f"default skin with {k} (the binary default skin has none)")
            self.write_skin_attachments(skin)
        else:
            o.varint(0)
        others = self.skins[1:] if has_default else self.skins
        o.varint(len(others))
        for skin in others:
            o.ref(skin["name"])
            for k, table, what in (("bones", self.bones, "skin bone"), ("ik", self.ik, "skin IK constraint"),
                                   ("transform", self.transform, "skin transform constraint"),
                                   ("path", self.path_index, "skin path constraint")):
                names = skin.get(k, [])
                o.varint(len(names))
                for name in names:
                    o.varint(self.find(table, name, what))
            self.write_skin_attachments(skin)

    def write_skin_attachments(self, skin):
        o = self.out
        slots = skin.get("attachments", {})
        o.varint(len(slots))
        for slot_name, attachments in slots.items():
            o.varint(self.find(self.slots, slot_name, "skin slot"))
            o.varint(len(attachments))
            for key, a in attachments.items():
                o.ref(key)
                try:
                    self.write_attachment(a, key)
                except (KeyError, ValueError) as e:
                    raise ValueError(f"attachment {key} (skin {skin['name']}): {e}") from e

    def write_attachment(self, a, key):
        o = self.out
        name = a.get("name", key)
        o.ref(None if name == key else name)
        kind = enum_index(ATTACHMENT_TYPES, a.get("type", "region"), "attachment type")
        if kind in (2, 3):  # SkeletonJson decides mesh vs linked mesh by "parent", not by the type name
            kind = 3 if a.get("parent") is not None else 2
        o.byte(kind)
        path = a.get("path", name)
        path_ref = None if path == name else path
        if kind == 0:  # region
            o.ref(path_ref)
            o.float(a.get("rotation", 0))
            o.float(a.get("x", 0))
            o.float(a.get("y", 0))
            o.float(a.get("scaleX", 1))
            o.float(a.get("scaleY", 1))
            o.float(a.get("width", 32))
            o.float(a.get("height", 32))
            o.int32(rgba8888(a.get("color", "ffffffff")))
            self.write_sequence(a.get("sequence"))
        elif kind == 1:  # bounding box
            n = jint(a.get("vertexCount", 0))
            o.varint(n)
            self.write_vertices(a, n)
            if self.nonessential:
                o.int32(rgba8888(a.get("color", DEFAULT_COLOR["boundingbox"])))
        elif kind == 2:  # mesh
            o.ref(path_ref)
            o.int32(rgba8888(a.get("color", "ffffffff")))
            uvs = a["uvs"]
            if len(uvs) & 1:
                raise ValueError("odd uvs length")
            n = len(uvs) >> 1
            o.varint(n)
            o.floats(uvs)
            o.shorts(a["triangles"])
            self.write_vertices(a, n)
            o.varint(jint(a.get("hull", 0)))
            self.write_sequence(a.get("sequence"))
            if self.nonessential:
                o.shorts(a.get("edges", []))
                o.float(a.get("width", 0))
                o.float(a.get("height", 0))
        elif kind == 3:  # linked mesh
            o.ref(path_ref)
            o.int32(rgba8888(a.get("color", "ffffffff")))
            o.ref(a.get("skin"))
            o.ref(a["parent"])
            o.boolean(a.get("timelines", True))
            self.write_sequence(a.get("sequence"))
            if self.nonessential:
                o.float(a.get("width", 0))
                o.float(a.get("height", 0))
        elif kind == 4:  # path
            o.boolean(a.get("closed", False))
            o.boolean(a.get("constantSpeed", True))
            n = jint(a.get("vertexCount", 0))
            o.varint(n)
            self.write_vertices(a, n)
            lengths = a["lengths"]
            if len(lengths) != n // 3:
                raise ValueError(f"path has {len(lengths)} lengths for {n} vertices")
            o.floats(lengths)
            if self.nonessential:
                o.int32(rgba8888(a.get("color", DEFAULT_COLOR["path"])))
        elif kind == 5:  # point
            o.float(a.get("rotation", 0))
            o.float(a.get("x", 0))
            o.float(a.get("y", 0))
            if self.nonessential:
                o.int32(rgba8888(a.get("color", DEFAULT_COLOR["point"])))
        else:  # clipping
            end = a.get("end")
            if end is None:
                raise Unsupported("clipping attachment without an end slot (the binary always names one)")
            o.varint(self.find(self.slots, end, "clipping end slot"))
            n = jint(a.get("vertexCount", 0))
            o.varint(n)
            self.write_vertices(a, n)
            if self.nonessential:
                o.int32(rgba8888(a.get("color", DEFAULT_COLOR["clipping"])))

    def write_sequence(self, seq):
        o = self.out
        o.boolean(seq is not None)
        if seq is None:
            return
        o.varint(jint(seq["count"]))
        o.varint(jint(seq.get("start", 1)))
        o.varint(jint(seq.get("digits", 0)))
        o.varint(jint(seq.get("setup", 0)))

    def write_vertices(self, a, vertex_count):
        """ReadVertices: unweighted when the JSON holds exactly 2 floats per vertex."""
        o = self.out
        vertices = a["vertices"]
        if len(vertices) == vertex_count << 1:
            o.boolean(False)
            o.floats(vertices)
            return
        o.boolean(True)
        i, n, written = 0, len(vertices), 0
        while i < n:
            bone_count = jint(vertices[i])
            i += 1
            o.varint(bone_count)
            for _ in range(bone_count):
                o.varint(jint(vertices[i]))
                o.floats(vertices[i + 1:i + 4])
                i += 4
            written += 1
        if i != n or written != vertex_count:
            raise ValueError(f"weighted vertices hold {written} vertices, expected {vertex_count}")

    # --- ReadEvents -------------------------------------------------------------------------------

    def write_events(self):
        o = self.out
        events = self.root.get("events", {})
        o.varint(len(events))
        for name, e in events.items():
            o.ref(name)
            o.varint(jint(e.get("int", 0)), False)
            o.float(e.get("float", 0))
            o.string(e.get("string", ""))
            audio = e.get("audio")
            o.string(audio)
            if audio is not None:
                o.float(e.get("volume", 1))
                o.float(e.get("balance", 0))

    # --- ReadAnimation ----------------------------------------------------------------------------

    def write_animation(self, anim, anim_name):
        # Sections are built first: the reader wants the total timeline count up front.
        body = Output(self.strings)
        main, self.out = self.out, body
        count = 0
        try:
            count += self.anim_slots(anim.get("slots", {}))
            count += self.anim_bones(anim.get("bones", {}))
            count += self.anim_ik(anim.get("ik", {}))
            count += self.anim_transform(anim.get("transform", {}))
            count += self.anim_path(anim.get("path", {}))
            count += self.anim_attachments(anim.get("attachments", {}))
            count += self.anim_draw_order(anim.get("drawOrder"))
            count += self.anim_events(anim.get("events"))
        except (KeyError, ValueError) as e:
            raise ValueError(f"animation {anim_name}: {e}") from e
        finally:
            self.out = main
        main.varint(count)
        main.b += body.b

    def curve(self, key, n_values):
        """Writes the curve between `key` and the next frame; returns the bezier count it adds."""
        o = self.out
        c = key.get("curve")
        if isinstance(c, list):
            if len(c) < n_values * 4:
                raise ValueError(f"curve has {len(c)} values, needs {n_values * 4}")
            o.byte(CURVE_BEZIER)
            o.floats(c[:n_values * 4])
            return n_values
        o.byte(CURVE_STEPPED if c == "stepped" else CURVE_LINEAR)
        return 0

    def curve_timeline(self, frames, values_of, n_values, extra=None):
        """Generic CurveTimeline body: frame 0's values, then per later frame its values and the
        previous frame's curve (plus `extra(frame)` after each frame, the IK booleans).
        Returns (body bytes, bezier count)."""
        o = self.out
        body = Output(self.strings)
        main, self.out = o, body
        bezier = 0
        try:
            body.float(frames[0].get("time", 0))
            body.floats(values_of(frames[0]))
            if extra:
                extra(frames[0])
            for prev, key in zip(frames, frames[1:]):
                body.float(key.get("time", 0))
                body.floats(values_of(key))
                bezier += self.curve(prev, n_values)
                if extra:
                    extra(key)
        finally:
            self.out = main
        return body.b, bezier

    def anim_slots(self, slots):
        o = self.out
        entries = [(name, [(k, v) for k, v in tl.items() if v]) for name, tl in slots.items()]
        entries = [(name, tls) for name, tls in entries if tls]
        o.varint(len(entries))
        count = 0
        for slot_name, timelines in entries:
            o.varint(self.find(self.slots, slot_name, "slot"))
            o.varint(len(timelines))
            for kind, frames in timelines:
                count += 1
                if kind == "attachment":
                    o.byte(SLOT_ATTACHMENT)
                    o.varint(len(frames))
                    for f in frames:
                        o.float(f.get("time", 0))
                        o.ref(f.get("name"))
                    continue
                if kind == "rgba":
                    t, n, colors = SLOT_RGBA, 4, lambda f: color_bytes(f["color"], 8)
                elif kind == "rgb":
                    t, n, colors = SLOT_RGB, 3, lambda f: color_bytes(f["color"], 6)
                elif kind == "rgba2":
                    t, n, colors = SLOT_RGBA2, 7, lambda f: color_bytes(f["light"], 8) + color_bytes(f["dark"], 6)
                elif kind == "rgb2":
                    t, n, colors = SLOT_RGB2, 6, lambda f: color_bytes(f["light"], 6) + color_bytes(f["dark"], 6)
                elif kind == "alpha":
                    # The JSON keeps alpha as a float, the binary as one byte like the other color
                    # timelines: nearest of 256 steps, off by at most 0.5/255 (spine-unity draws
                    # vertex colors as Color32, so the final pixel is 8-bit either way).
                    t, n, colors = SLOT_ALPHA, 1, lambda f: bytes((min(255, max(0, round(f.get("value", 0) * 255))),))
                else:
                    raise ValueError(f"invalid timeline type for a slot: {kind} ({slot_name})")
                o.byte(t)
                o.varint(len(frames))
                body, bezier = self.color_timeline(frames, colors, n)
                o.varint(bezier)
                o.b += body
        return count

    def color_timeline(self, frames, colors, n_values):
        """Color timelines store each channel as one byte (Read() / 255f) instead of a float."""
        body = Output(self.strings)
        main, self.out = self.out, body
        bezier = 0
        try:
            body.float(frames[0].get("time", 0))
            body.b += colors(frames[0])
            for prev, key in zip(frames, frames[1:]):
                body.float(key.get("time", 0))
                body.b += colors(key)
                bezier += self.curve(prev, n_values)
        finally:
            self.out = main
        return body.b, bezier

    def anim_bones(self, bones):
        o = self.out
        entries = [(name, [(k, v) for k, v in tl.items() if v]) for name, tl in bones.items()]
        entries = [(name, tls) for name, tls in entries if tls]
        o.varint(len(entries))
        count = 0
        for bone_name, timelines in entries:
            o.varint(self.find(self.bones, bone_name, "bone"))
            o.varint(len(timelines))
            for kind, frames in timelines:
                t = BONE_TIMELINES.get(kind)
                if t is None:
                    raise ValueError(f"invalid timeline type for a bone: {kind} ({bone_name})")
                default = 1 if kind.startswith("scale") else 0
                if kind in ("translate", "scale", "shear"):
                    body, bezier = self.curve_timeline(
                        frames, lambda f: (f.get("x", default), f.get("y", default)), 2)
                else:
                    body, bezier = self.curve_timeline(frames, lambda f: (f.get("value", default),), 1)
                o.byte(t)
                o.varint(len(frames))
                o.varint(bezier)
                o.b += body
                count += 1
        return count

    def anim_ik(self, ik):
        o = self.out
        entries = [(name, frames) for name, frames in ik.items() if frames]
        o.varint(len(entries))
        for name, frames in entries:
            o.varint(self.find(self.ik, name, "IK constraint"))
            o.varint(len(frames))

            def extra(f):
                self.out.byte(1 if f.get("bendPositive", True) else -1)
                self.out.boolean(f.get("compress", False))
                self.out.boolean(f.get("stretch", False))

            body, bezier = self.curve_timeline(
                frames, lambda f: (f.get("mix", 1), f.get("softness", 0)), 2, extra)
            o.varint(bezier)
            o.b += body
        return len(entries)

    def anim_transform(self, transform):
        o = self.out
        entries = [(name, frames) for name, frames in transform.items() if frames]
        o.varint(len(entries))

        def values(f):
            mix_x, mix_scale_x = f.get("mixX", 1), f.get("mixScaleX", 1)
            return (f.get("mixRotate", 1), mix_x, f.get("mixY", mix_x),
                    mix_scale_x, f.get("mixScaleY", mix_scale_x), f.get("mixShearY", 1))

        for name, frames in entries:
            o.varint(self.find(self.transform, name, "transform constraint"))
            o.varint(len(frames))
            body, bezier = self.curve_timeline(frames, values, 6)
            o.varint(bezier)
            o.b += body
        return len(entries)

    def anim_path(self, path):
        o = self.out
        o.varint(len(path))
        count = 0
        for name, timelines in path.items():
            self.find(self.path, name, "path constraint")
            o.varint(self.path_index[name])
            # SkeletonJson skips empty and unknown path timelines without an error.
            kept = [(k, v) for k, v in timelines.items() if v and k in ("position", "spacing", "mix")]
            o.varint(len(kept))
            for kind, frames in kept:
                if kind == "mix":
                    def values(f):
                        mix_x = f.get("mixX", 1)
                        return f.get("mixRotate", 1), mix_x, f.get("mixY", mix_x)
                    body, bezier = self.curve_timeline(frames, values, 3)
                    o.byte(PATH_MIX)
                else:
                    body, bezier = self.curve_timeline(frames, lambda f: (f.get("value", 0),), 1)
                    o.byte(PATH_POSITION if kind == "position" else PATH_SPACING)
                o.varint(len(frames))
                o.varint(bezier)
                o.b += body
                count += 1
        return count

    def anim_attachments(self, attachments):
        o = self.out
        o.varint(len(attachments))
        count = 0
        for skin_name, slots in attachments.items():
            o.varint(self.find(self.skin_index, skin_name, "skin"))
            o.varint(len(slots))
            for slot_name, per_attachment in slots.items():
                o.varint(self.find(self.slots, slot_name, "slot"))
                entries = [(att, kind, frames) for att, tls in per_attachment.items()
                           for kind, frames in tls.items() if frames and kind in ("deform", "sequence")]
                o.varint(len(entries))
                for att, kind, frames in entries:
                    o.ref(att)
                    count += 1
                    if kind == "deform":
                        o.byte(ATTACHMENT_DEFORM)
                        o.varint(len(frames))
                        body, bezier = self.deform_timeline(frames)
                        o.varint(bezier)
                        o.b += body
                    else:
                        o.byte(ATTACHMENT_SEQUENCE)
                        o.varint(len(frames))
                        last_delay = 0
                        for f in frames:
                            delay = f.get("delay", last_delay)
                            mode = enum_index(SEQUENCE_MODES, f.get("mode", "hold"), "sequence mode")
                            o.float(f.get("time", 0))
                            o.int32((jint(f.get("index", 0)) << 4 | mode) & 0xFFFFFFFF)
                            o.float(delay)
                            last_delay = delay
        return count

    def deform_timeline(self, frames):
        body = Output(self.strings)
        main, self.out = self.out, body
        bezier = 0
        try:
            body.float(frames[0].get("time", 0))
            for i, key in enumerate(frames):
                vertices = key.get("vertices")
                if vertices is None or not vertices:
                    body.varint(0)
                else:
                    body.varint(len(vertices))
                    body.varint(jint(key.get("offset", 0)))
                    body.floats(vertices)
                if i == len(frames) - 1:
                    break
                body.float(frames[i + 1].get("time", 0))
                bezier += self.curve(key, 1)
        finally:
            self.out = main
        return body.b, bezier

    def anim_draw_order(self, frames):
        o = self.out
        if not frames:
            o.varint(0)
            return 0
        o.varint(len(frames))
        for f in frames:
            o.float(f.get("time", 0))
            offsets = f.get("offsets", [])
            o.varint(len(offsets))
            for off in offsets:
                o.varint(self.find(self.slots, off["slot"], "draw order slot"))
                o.varint(jint(off["offset"]))
        return 1

    def anim_events(self, frames):
        o = self.out
        if not frames:
            o.varint(0)
            return 0
        o.varint(len(frames))
        events = self.root["events"]
        for f in frames:
            name = f["name"]
            data = events.get(name)
            if data is None:
                raise ValueError(f"event not found: {name}")
            o.float(f.get("time", 0))
            o.varint(self.events[name])
            o.varint(jint(f.get("int", data.get("int", 0))), False)
            o.float(f.get("float", data.get("float", 0)))
            o.boolean("string" in f)
            if "string" in f:
                o.string(f["string"])
            if data.get("audio") is not None:
                o.float(f.get("volume", data.get("volume", 1)))
                o.float(f.get("balance", data.get("balance", 0)))
        return 1


def skeleton_hash(h) -> int:
    """The binary stores the hash as a long (0 = none) that the reader turns back into a decimal
    string.  The editor's JSON hash is the base64 of 8 bytes (11 characters): those bytes.  Some
    authors replace it with a number ("1", "123"): that number, which reads back as the same string."""
    if not h:
        return 0
    if len(h) != 11 and h.lstrip("-").isdigit() and -(1 << 63) <= int(h) < (1 << 63) and str(int(h)) == h:
        return int(h)
    try:
        raw = base64.b64decode(h + "=" * (-len(h) % 4), validate=True)
    except ValueError:
        return 0
    return struct.unpack(">q", raw)[0] if len(raw) == 8 else 0


def convert(json_bytes: bytes, nonessential: bool = True) -> bytes:
    root = json.loads(json_bytes.decode("utf-8-sig"))
    if not isinstance(root, dict):
        raise ValueError("not a Spine skeleton (top level is not an object)")
    return Writer(root, nonessential).write()


def main():
    ap = argparse.ArgumentParser(description="Converts a Spine 4.1 JSON skeleton to Spine 4.1 binary (.skel).")
    ap.add_argument("input", help="Spine 4.1 .json skeleton")
    ap.add_argument("output", help=".skel to write (written through a temp file, replaced atomically)")
    ap.add_argument("--strip-nonessential", action="store_true",
                    help="drop editor-only data (bone/attachment colors, mesh edges and size, fps, images and audio paths)")
    ap.add_argument("-q", "--quiet", action="store_true", help="print nothing when the conversion succeeds")
    ap.epilog = "exit status: 0 converted, 2 not representable in the 4.1 binary format (keep the JSON), 1 other error"
    args = ap.parse_args()

    t0 = time.perf_counter()
    try:
        with open(args.input, "rb") as f:
            data = f.read()
    except OSError as e:
        print(f"{args.input}: error: {e}", file=sys.stderr)
        sys.exit(1)
    try:
        out = convert(data, nonessential=not args.strip_nonessential)
    except Unsupported as e:
        print(f"{args.input}: unsupported: {e}", file=sys.stderr)
        sys.exit(2)
    except (KeyError, ValueError, TypeError, struct.error) as e:
        print(f"{args.input}: error: {type(e).__name__}: {e}", file=sys.stderr)
        sys.exit(1)
    tmp = args.output + ".tmp"
    with open(tmp, "wb") as f:
        f.write(out)
    os.replace(tmp, args.output)
    if not args.quiet:
        ms = (time.perf_counter() - t0) * 1000
        print(f"{args.output}: {len(data):,} -> {len(out):,} bytes ({len(out) / len(data):.1%}) in {ms:.0f} ms")


if __name__ == "__main__":
    main()
