#!/usr/bin/env python3
"""Compares what the two builds of spine_xver wrote (see Program.cs): one build loads a skeleton with the official
spine-csharp 4.1 runtime, the other with 4.2.  Python 3 standard library only.

  xver_compare.py dump <a.txt> <b.txt> [--rules LIST] [--off LIST] [--match] [--max N]
      Two "spine_xver dump" files, line by line by path.  What the two runtimes merely name or store differently is
      taken out by the rules below, each of which can be switched off.  Everything else is a difference.
        r1  bones: 4.1 calls the field transformMode, 4.2 calls it inherit (same member names)
        r2  fields only 4.2 has (table V42_ONLY): dropped when they hold their default value, a difference when not
        r3  skeleton header (hash, version, x, y, width, height, fps, imagesPath, audioPath): shown apart, not counted
        r4  timelines: the private field ikConstraintIndex, transformConstraintIndex or pathConstraintIndex of 4.1 is
            constraintIndex in 4.2
      --rules r1,r3   exactly these rules (also: all, none).  --off r2   all but these.
      --match         pair bones, slots, constraints, events, attachments and timelines by name instead of by position,
                      for two files that are not the same revision of a skeleton.  Indices inside values are not
                      renumbered, so read the result as a survey, not as a verdict.
      Last line: DUMP SAME or DUMP DIFFERENT <n>.  Exit status 0 or 3.

  xver_compare.py pose <a prefix> <b prefix> [--tol 1e-4] [--worst N] [--parts N]
      Two "spine_xver pose" or "spine_xver mix" outputs (<prefix>.f32 and <prefix>.idx).  The sample lists must match
      (names, times, float counts, draw order).  Counts the samples that are bit for bit the same and measures the rest:
      the largest |a-b| per sample, the worst samples, and the bones and slots the differences sit in.  When the lists
      do not match, a sample is paired with the same animation's sample of the same number, and inside it a bone with
      the bone of the same index and name and a slot with the slot of the same name, so what the two sides share is
      still measured; the verdict is POSE DIFFERENT all the same.
      Last line: POSE SAME (all bit-exact), POSE WITHIN <tol> or POSE DIFFERENT.  Exit status 0, 0 or 3.

Exit status 2: usage, 1: a file is missing or not what it should be.
"""
import argparse
import math
import re
import struct
import sys
from array import array
from collections import OrderedDict

# ---------------------------------------------------------------------------------------------------------- dump

RULES = OrderedDict([
    ('r1', 'bones: transformMode (4.1) = inherit (4.2)'),
    ('r2', 'fields only 4.2 has, at their default value'),
    ('r3', 'skeleton header, shown apart'),
    ('r4', 'timelines: ik/transform/pathConstraintIndex (4.1) = constraintIndex (4.2)'),
])

# r2.  Fields the 4.2 data classes have and the 4.1 ones lack, found by diffing the two runtimes' sources
# (SkeletonData.cs is the only data class that gained instance fields; BoneData only renamed one, see r1).
# (path pattern, default value as the dump writes it, what it is)
V42_ONLY = [
    (r'skeleton\.referenceScale', '42c80000', 'SkeletonData.referenceScale = 100'),
    (r'physicsConstraints\.count', '0', 'SkeletonData.physicsConstraints is empty'),
]

HEADER = ['hash', 'version', 'x', 'y', 'width', 'height', 'fps', 'imagesPath', 'audioPath']

R1 = re.compile(r'^(bones\[[^\]]*\])\.transformMode$')
R4 = re.compile(r'^(anim\[[^\]]*\]\.tl\[[^\]]*\])\.(?:ik|transform|path)ConstraintIndex$')
HEX8 = re.compile(r'^[0-9a-f]{8}$')
BRACKET = re.compile(r'\[[^\]]*\]')


class Dump:
    def __init__(self, path):
        self.path = path
        self.meta = {}
        self.rows = OrderedDict()
        self.duplicates = 0
        with open(path, encoding='utf-8', newline='\n') as f:
            for line in f:
                line = line.rstrip('\n')
                if not line:
                    continue
                key, tab, value = line.partition('\t')
                if not tab:
                    raise ValueError('%s: not a "path<TAB>value" line: %.80s' % (path, line))
                if key.startswith('#'):
                    self.meta[key] = value
                elif key in self.rows:
                    self.duplicates += 1
                else:
                    self.rows[key] = value
        if not self.meta.get('#format', '').startswith('spine_xver dump'):
            raise ValueError('%s: not a spine_xver dump' % path)
        self.runtime = self.meta.get('#runtime', '?')

    def rename(self, pattern, replacement):
        """Renames the paths a pattern matches; returns how many."""
        touched = 0
        rows = OrderedDict()
        for key, value in self.rows.items():
            new = pattern.sub(replacement, key)
            if new != key:
                touched += 1
            rows[new] = value
        self.rows = rows
        return touched


def unhex(h):
    return struct.unpack('>f', bytes.fromhex(h))[0]


def number(x):
    return repr(x) if x == x and abs(x) != math.inf else str(x)


def show(value, limit=96):
    """A value for people: a float also as a number, a long array cut short."""
    if value is None:
        return '(no such line)'
    if HEX8.match(value):
        return '%s (%s)' % (value, number(unhex(value)))
    return value if len(value) <= limit else value[:limit] + ' ...'


def distance(x, y):
    if x != x or y != y:
        return 0.0 if x != x and y != y else math.inf
    return abs(x - y)


def float_arrays(va, vb):
    """(differing elements, compared elements, max abs difference, first differing index, lengths) for two f32[] values."""
    a, b = va.split(' ')[1:], vb.split(' ')[1:]
    n = min(len(a), len(b))
    differing, worst, first = 0, 0.0, -1
    for i in range(n):
        if a[i] != b[i]:
            differing += 1
            if first < 0:
                first = i
            d = distance(unhex(a[i]), unhex(b[i]))
            if d > worst:
                worst = d
    return differing, n, worst, first, (len(a), len(b))


def kind_of(path, types):
    """A path with its names taken out: bones[].x, anim[].tl[RotateTimeline].frames, skins[].att[MeshAttachment].uvs."""
    m = re.match(r'^(anim\[[^\]]*\]\.tl\[[^\]]*\])(.*)$', path) or re.match(r'^(skins\[[^\]]*\]\.att\[[^\]]*\])(.*)$', path)
    if m:
        cls = types.get(m.group(1), '?')
        head = 'anim[].tl[%s]' % cls if path.startswith('anim') else 'skins[].att[%s]' % cls
        return head + BRACKET.sub('[]', m.group(2))
    return BRACKET.sub('[]', path)


# --match.  What a timeline's "<target>=<index>" and a property id's "<Property>|<index>" count in.
TARGET_LIST = {'bone': 'bones', 'slot': 'slots', 'ikConstraint': 'ikConstraints', 'transformConstraint': 'transformConstraints',
               'pathConstraint': 'pathConstraints', 'physicsConstraint': 'physicsConstraints'}
PROPERTY_LIST = {'Rotate': 'bones', 'X': 'bones', 'Y': 'bones', 'ScaleX': 'bones', 'ScaleY': 'bones', 'ShearX': 'bones',
                 'ShearY': 'bones', 'Inherit': 'bones', 'RGB': 'slots', 'Alpha': 'slots', 'RGB2': 'slots', 'Attachment': 'slots',
                 'Deform': 'slots', 'Sequence': 'slots', 'IkConstraint': 'ikConstraints',
                 'TransformConstraint': 'transformConstraints', 'PathConstraintPosition': 'pathConstraints',
                 'PathConstraintSpacing': 'pathConstraints', 'PathConstraintMix': 'pathConstraints'}
INDEX_FIELD = {'boneIndex': 'bones', 'slotIndex': 'slots', 'ikConstraintIndex': 'ikConstraints',
               'transformConstraintIndex': 'transformConstraints', 'pathConstraintIndex': 'pathConstraints'}


def by_name(dump):
    """--match: positions become names, in paths and in the values that point at a bone, slot or constraint by index
    (a timeline's type, its ...Index field and its property ids, a reference to an attachment).  Indices inside arrays
    (mesh bones, draw orders) and the index field of a bone or slot stay.
    Returns notes on names that are not unique."""
    names, notes = {}, []
    for key in dump.rows:
        m = re.match(r'^(\w+)\[(\d+):([^\]]*)\]\.', key)
        if m:
            names[(m.group(1), m.group(2))] = m.group(3)

    def name(which, index):
        return names.get((which, index), '#' + index)

    def target(m):
        return '%s=%s' % (m.group(1), name(TARGET_LIST[m.group(1)], m.group(2))) if m.group(1) in TARGET_LIST else m.group(0)

    def property_id(m):
        which = PROPERTY_LIST.get(m.group(1))
        return '"%s|%s' % (m.group(1), name(which, m.group(2))) if which else m.group(0)

    seen, timeline, constraint = {}, {}, {}
    for key, value in dump.rows.items():
        m = re.match(r'^(anim\[[^\]]*\])\.tl\[(\d+)\]\.type$', key)
        if m:
            label = re.sub(r'\b(\w+)=(\d+)', target, value)
            count = seen.get((m.group(1), label), 0)
            seen[(m.group(1), label)] = count + 1
            timeline[(m.group(1), m.group(2))] = label + (' #%d' % (count + 1) if count else '')
            constraint[(m.group(1), m.group(2))] = next((TARGET_LIST[t] for t in re.findall(r'\b(\w+Constraint)=', value) if t in TARGET_LIST), None)
    rows = OrderedDict()
    for key, value in dump.rows.items():
        new = re.sub(r'^(\w+)\[\d+:', r'\1[', key)
        new = re.sub(r'\.att\[slot=(\d+),', lambda s: '.att[slot=' + name('slots', s.group(1)) + ',', new)
        m = re.match(r'^(anim\[[^\]]*\])\.tl\[(\d+)\](.*)$', new)
        if m:
            which, field = (m.group(1), m.group(2)), m.group(3)[1:]
            label = timeline.get(which, m.group(2))
            new = '%s.tl[%s]%s' % (m.group(1), label.replace('[', '(').replace(']', ')'), m.group(3))
            if field == 'type':
                value = label
            elif field in INDEX_FIELD or field == 'constraintIndex':
                value = name(INDEX_FIELD.get(field) or constraint.get(which), value)
            elif field == 'propertyIds':
                value = re.sub(r'"(\w+)\|(\d+)', property_id, value)
        if value.startswith('att:'):
            value = re.sub(r'^att:(.*?)/(\d+)/', lambda s: 'att:%s/%s/' % (s.group(1), name('slots', s.group(2))), value)
        if re.match(r'^anim\[[^\]]*\]\.timelineIds$', new):
            value = re.sub(r'"(\w+)\|(\d+)', property_id, value)
            value = value.split(' ')[0] + ''.join(' ' + v for v in sorted(re.findall(r'"(?:[^"\\]|\\.)*"', value)))
        if new in rows:
            notes.append('two lines become ' + new)
        rows[new] = value
    dump.rows = rows
    return notes


def compare_dump(args):
    rules = list(RULES)
    if args.rules is not None:
        rules = [] if args.rules == 'none' else list(RULES) if args.rules == 'all' else args.rules.split(',')
    if args.off:
        rules = [r for r in rules if r not in args.off.split(',')]
    for r in rules + (args.off.split(',') if args.off else []):
        if r not in RULES:
            print('no rule named %s (rules: %s)' % (r, ', '.join(RULES)), file=sys.stderr)
            return 2

    a, b = Dump(args.a), Dump(args.b)
    print('A %s  runtime %s, %d lines' % (a.path, a.runtime, len(a.rows)))
    print('B %s  runtime %s, %d lines' % (b.path, b.runtime, len(b.rows)))
    for d in (a, b):
        if d.duplicates:
            print('warning: %s has %d paths more than once, the later ones are ignored' % (d.path, d.duplicates))

    touched = OrderedDict((r, 0) for r in RULES)
    if 'r1' in rules:
        touched['r1'] = a.rename(R1, r'\1.inherit') + b.rename(R1, r'\1.inherit')
    if 'r4' in rules:
        touched['r4'] = a.rename(R4, r'\1.constraintIndex') + b.rename(R4, r'\1.constraintIndex')
    if args.match:
        for note in by_name(a)[:5] + by_name(b)[:5]:
            print('warning: --match: ' + note)

    # The class of every attachment and timeline, for grouping.
    types = {}
    for d in (b, a):
        for key, value in d.rows.items():
            if key.endswith('.type'):
                types[key[:-5]] = value.split(' ')[0]

    header = []        # (field, a value, b value)
    r2_failed = []
    differences = []   # (path, a value or None, b value or None, note)
    keys = list(a.rows) + [k for k in b.rows if k not in a.rows]
    for key in keys:
        va, vb = a.rows.get(key), b.rows.get(key)
        if 'r3' in rules and key.startswith('skeleton.') and key[9:] in HEADER:
            touched['r3'] += 1
            header.append((key, va, vb))
            continue
        if 'r2' in rules and (va is None) != (vb is None):
            only = b if va is None else a
            other = a if va is None else b
            entry = next((e for e in V42_ONLY if re.fullmatch(e[0], key)), None)
            if entry and only.runtime == '4.2' and other.runtime != '4.2':
                touched['r2'] += 1
                value = vb if va is None else va
                if value == entry[1]:
                    continue
                r2_failed.append(key)
                differences.append((key, va, vb, 'a field only 4.2 has is not at its default %s (%s)' % (entry[1], entry[2])))
                continue
        if va == vb:
            continue
        differences.append((key, va, vb, None))

    print('rules:')
    for r in RULES:
        state = 'on ' if r in rules else 'off'
        extra = ''
        if r == 'r2' and r in rules:
            extra = ', %d not at the default: RULE FAILED' % len(r2_failed) if r2_failed else ', all at their default'
        if r == 'r3' and r in rules:
            extra = ', %d of them differ' % sum(1 for h in header if h[1] != h[2])
        print('  %s %s %-76s %d lines%s' % (r, state, RULES[r], touched[r], extra))
    if header:
        print('header (not counted):')
        for key, va, vb in header:
            print('  %-22s %s  %s  |  %s' % (key, 'same   ' if va == vb else 'DIFFERS', show(va, 40), show(vb, 40)))

    # Differences by kind of field.
    groups = OrderedDict()
    for key, va, vb, note in differences:
        if va is None or vb is None:
            what = 'only in B' if va is None else 'only in A'
        elif va.startswith('f32[') and vb.startswith('f32['):
            what = 'float array'
        elif HEX8.match(va) and HEX8.match(vb):
            what = 'float'
        else:
            what = 'value'
        g = groups.setdefault((kind_of(key, types), what), {'lines': 0, 'elements': 0, 'of': 0, 'worst': 0.0, 'length': 0, 'zero': 0})
        g['lines'] += 1
        if what == 'float array':
            differing, n, worst, first, lengths = float_arrays(va, vb)
            g['elements'] += differing
            g['of'] += n
            g['worst'] = max(g['worst'], worst)
            if lengths[0] != lengths[1]:
                g['length'] += 1
        elif what == 'float':
            d = distance(unhex(va), unhex(vb))
            g['worst'] = max(g['worst'], d)
            if d == 0:
                g['zero'] += 1
    if groups:
        print('differences by kind of field (%d kinds):' % len(groups))
        print('  %6s  %-11s %-58s %s' % ('lines', 'what', 'field', 'detail'))
        for (kind, what), g in sorted(groups.items()):
            detail = ''
            if what == 'float array':
                detail = '%d of %d elements differ, max |a-b| %s' % (g['elements'], g['of'], number(g['worst']))
                if g['length']:
                    detail += ', %d with another length' % g['length']
            elif what == 'float':
                detail = 'max |a-b| %s' % number(g['worst'])
                if g['zero']:
                    detail += ', %d differ in the sign of zero only' % g['zero']
            print('  %6d  %-11s %-58s %s' % (g['lines'], what, kind, detail))

    limit = args.max
    if differences:
        print('first %d of %d differences:' % (min(limit, len(differences)), len(differences)))
    for key, va, vb, note in differences[:limit]:
        print('  ' + key + ('   [%s]' % note if note else ''))
        if va is not None and vb is not None and va.startswith('f32[') and vb.startswith('f32['):
            differing, n, worst, first, lengths = float_arrays(va, vb)
            print('    f32[%d] | f32[%d]: %d of %d elements differ, max |a-b| %s' % (lengths[0], lengths[1], differing, n, number(worst))
                  + (', first at [%d]: %s | %s' % (first, show(va.split(' ')[first + 1]), show(vb.split(' ')[first + 1])) if first >= 0 else ''))
        else:
            print('    a: ' + show(va))
            print('    b: ' + show(vb))
    if differences:
        print('DUMP DIFFERENT %d' % len(differences))
        return 3
    print('DUMP SAME')
    return 0


# ---------------------------------------------------------------------------------------------------------- pose

BONE_FIELDS = ['a', 'b', 'c', 'd', 'worldX', 'worldY', 'active']
SLOT_FIELDS = ['r', 'g', 'b', 'a', 'r2', 'g2', 'b2', 'sequenceIndex']


class Pose:
    def __init__(self, prefix):
        self.prefix = prefix
        self.samples = []      # (name, time, offset, count, sha1 floats, sha1 draw order, layout id)
        self.layouts = {}      # id -> (bone count, [(slot index, float count)])
        self.bones, self.slots = [], []
        self.runtime = '?'
        fmt = None
        with open(prefix + '.idx', encoding='utf-8', newline='\n') as f:
            for line in f:
                p = line.rstrip('\n').split('\t')
                if p[0] == '#format':
                    fmt = p[1]
                elif p[0] == '#runtime':
                    self.runtime = p[1]
                elif p[0] == '#bones':
                    self.bones = p[1:]
                elif p[0] == '#slots':
                    self.slots = p[1:]
                elif p[0] == '#layout':
                    slots = [tuple(int(x) for x in s.split(':')) for s in p[3].split(',')] if len(p) > 3 and p[3] else []
                    self.layouts[p[1]] = (int(p[2]), slots)
                elif p[0].startswith('#'):
                    continue
                elif len(p) >= 7:
                    self.samples.append((p[0], p[1], int(p[2]), int(p[3]), p[4], p[5], p[6]))
        if not fmt or not fmt.startswith('spine_xver pose'):
            raise ValueError('%s.idx: not a spine_xver pose index' % prefix)
        self.file = open(prefix + '.f32', 'rb')

    def floats(self, sample):
        self.file.seek(sample[2] * 4)
        data = self.file.read(sample[3] * 4)
        if len(data) != sample[3] * 4:
            raise ValueError('%s.f32 is shorter than its index says' % self.prefix)
        return data

    def sections(self, sample):
        """(key, label, first float, float count, field names) for every bone and every slot of a sample.  The key is
        what pairs a section with the other side's: a bone's index and name, a slot's name."""
        bones, slots = self.layouts[sample[6]]
        out, at = [], 0
        for i in range(bones):
            name = self.bones[i] if i < len(self.bones) else '?'
            out.append((('bone', i, name), 'bone %d %s' % (i, name), at, 7, BONE_FIELDS))
            at += 7
        for index, count in slots:
            name = self.slots[index] if index < len(self.slots) else '?%d' % index
            out.append((('slot', name), 'slot %d %s' % (index, name), at, count, SLOT_FIELDS))
            at += count
        return out


def field_name(names, i):
    if i < len(names):
        return names[i]
    i -= len(names)
    return 'vertex %d %s' % (i // 2, 'xy'[i % 2])


def as_floats(data):
    f = array('f')
    f.frombytes(data)
    if sys.byteorder != 'little':
        f.byteswap()
    return f


def a_keys(pose):
    """(animation, k) for every sample: the k-th sample of that animation."""
    seen, keys = {}, []
    for sample in pose.samples:
        k = seen.get(sample[0], 0)
        seen[sample[0]] = k + 1
        keys.append((sample[0], k))
    return keys


def compare_pose(args):
    a, b = Pose(args.a), Pose(args.b)
    print('A %s  runtime %s, %d samples' % (a.prefix, a.runtime, len(a.samples)))
    print('B %s  runtime %s, %d samples' % (b.prefix, b.runtime, len(b.samples)))
    mismatches = OrderedDict()   # how the two sample lists do not line up -> [samples, the first of them]

    def mismatch(what, where):
        mismatches.setdefault(what, [0, where])[0] += 1

    if len(a.samples) != len(b.samples):
        mismatch('A has %d samples, B has %d' % (len(a.samples), len(b.samples)), None)
    # A sample is the k-th of its animation: an animation only one side has does not shift the others.
    in_b = {}
    for key, sample in zip(a_keys(b), b.samples):
        in_b[key] = sample
    names_a, names_b = [s[0] for s in a.samples], [s[0] for s in b.samples]
    for name in OrderedDict.fromkeys(names_a + names_b):
        if names_a.count(name) != names_b.count(name):
            mismatch('%s: %d samples in A, %d in B' % (name, names_a.count(name), names_b.count(name)), None)
    exact, measured, partial, shared_same, overall = 0, [], 0, 0, 0.0
    parts = {}         # section label -> [max difference, samples it differs in, where its worst float is]
    unpaired = {}      # section label -> samples in which only one side has it, or with another float count
    for i, key in enumerate(a_keys(a)):
        sa, sb = a.samples[i], in_b.get(key)
        if sb is None:
            continue
        where = 'sample %d, %s at %s' % (i, sa[0], sa[1])
        if sa[1] != sb[1]:
            mismatch('another time', where + ', in B at ' + sb[1])
        if sa[5] != sb[5]:
            mismatch('another draw order or other attachments', where)
        if sa[3] != sb[3]:
            mismatch('another number of floats', where + ': %d in A, %d in B' % (sa[3], sb[3]))
        if sa[3] == sb[3] and sa[4] == sb[4]:
            exact += 1
            continue
        # Bone by bone and slot by slot, so that a slot only one side has, or a slot drawn at another place, still
        # leaves the rest measured.
        da, db = a.floats(sa), b.floats(sb)
        other = dict((s[0], s) for s in b.sections(sb))
        worst, worst_at, lone, differing = 0.0, 'nothing in common differs', 0, 0
        for pairing, label, at, count, names in a.sections(sa):
            twin = other.pop(pairing, None)
            if twin is None or twin[3] != count:
                unpaired[label] = unpaired.get(label, 0) + 1
                lone += 1
                continue
            ra, rb = da[at * 4:(at + count) * 4], db[twin[2] * 4:(twin[2] + count) * 4]
            if ra == rb:
                continue
            differing += 1
            fa, fb = as_floats(ra), as_floats(rb)
            top, top_at = 0.0, 0
            for k in range(count):
                if fa[k] != fb[k]:
                    d = distance(fa[k], fb[k])
                    if d > top:
                        top, top_at = d, k
            part = parts.setdefault(label, [-1.0, 0, ''])
            if top > part[0]:
                part[0], part[2] = top, '%s: %s | %s in %s at %s' % (field_name(names, top_at), number(fa[top_at]), number(fb[top_at]), sa[0], sa[1])
            part[1] += 1
            if top > worst:
                worst, worst_at = top, '%s %s: %s | %s' % (label, field_name(names, top_at), number(fa[top_at]), number(fb[top_at]))
        for twin in other.values():
            unpaired[twin[1] + ' (B)'] = unpaired.get(twin[1] + ' (B)', 0) + 1
            lone += 1
        if lone:
            partial += 1
        if not differing:
            shared_same += 1
        measured.append((worst, i, sa[0], sa[1], worst_at))
        overall = max(overall, worst)

    print('samples compared: %d, bit-exact: %d, not bit-exact: %d' % (exact + len(measured), exact, len(measured)))
    if partial:
        print('  %d of the samples have bones or slots only one side has: measured in what both sides have, where %d are bit-exact'
              % (partial, shared_same))
    print('max |a-b| over all samples: %s' % number(overall))
    if measured:
        over = sum(1 for m in measured if m[0] > args.tol)
        print('samples over the tolerance %s: %d' % (number(args.tol), over))
        print('worst %d samples (max |a-b|, animation, time, where the worst float is: a | b):' % min(args.worst, len(measured)))
        for worst, i, name, time, at in sorted(measured, key=lambda m: (-m[0], m[1]))[:args.worst]:
            print('  %-22s %s at %s  %s' % (number(worst), name, time, at))
        if args.parts and parts:
            print('bones and slots that differ, worst first (max |a-b|, samples it differs in, its worst float: a | b), %d of %d:'
                  % (min(args.parts, len(parts)), len(parts)))
            for label, (top, count, at) in sorted(parts.items(), key=lambda p: (-p[1][0], p[0]))[:args.parts]:
                print('  %-22s %5d  %s %s' % (number(top), count, label, at))
    if unpaired:
        print('bones and slots without a counterpart of the same size (samples), %d of %d:' % (min(max(args.parts, 12), len(unpaired)), len(unpaired)))
        for label, count in sorted(unpaired.items(), key=lambda p: (-p[1], p[0]))[:max(args.parts, 12)]:
            print('  %5d  %s' % (count, label))
    if mismatches:
        print('the sample lists do not match:')
        for what, (count, where) in mismatches.items():
            print('  ' + what + (': %d samples, first %s' % (count, where) if where else ''))
    if mismatches or unpaired or overall > args.tol:
        print('POSE DIFFERENT')
        return 3
    if measured:
        print('POSE WITHIN %s' % number(args.tol))
        return 0
    print('POSE SAME')
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest='command')
    d = sub.add_parser('dump', help='compare two spine_xver dump files')
    d.add_argument('a')
    d.add_argument('b')
    d.add_argument('--rules', help='the rules to apply: all (default), none, or a list like r1,r3')
    d.add_argument('--off', help='rules to switch off, a list like r2,r4')
    d.add_argument('--match', action='store_true', help='pair things by name instead of by position')
    d.add_argument('--max', type=int, default=40, help='differences to print (default 40)')
    p = sub.add_parser('pose', help='compare two spine_xver pose or mix outputs')
    p.add_argument('a')
    p.add_argument('b')
    p.add_argument('--tol', type=float, default=1e-4, help='largest difference that still counts as the same (default 1e-4)')
    p.add_argument('--worst', type=int, default=10, help='worst samples to print (default 10)')
    p.add_argument('--parts', type=int, default=12, help='bones and slots to print (default 12, 0 for none)')
    args = parser.parse_args()
    if args.command is None:
        parser.print_usage(sys.stderr)
        return 2
    try:
        return compare_dump(args) if args.command == 'dump' else compare_pose(args)
    except (OSError, ValueError) as e:
        print('ERROR: %s' % e, file=sys.stderr)
        return 1


if __name__ == '__main__':
    sys.exit(main())
