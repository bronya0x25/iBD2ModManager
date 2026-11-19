// Cross-version test harness for a Spine 4.1 to 4.2 skeleton converter.  One source, two builds: each compiles the
// official spine-csharp runtime of one version into the tool (see spine_xver.csproj), so the same command line loads a
// skeleton with the 4.1 or with the 4.2 runtime.  xver_compare.py compares what the two builds wrote.
//   spine_xver dump <skeleton> <out.txt>                    every field of the SkeletonData as text, one leaf per line
//   spine_xver pose <skeleton> <out prefix> [--samples N]   world-space poses: the setup pose, then N (default 12) evenly
//                                                           spaced over each animation, applied with Animation.Apply
//   spine_xver mix  <skeleton> <out prefix>                 poses through AnimationState with a 0.2 s default mix: for each
//                                                           pair of consecutive animations (the first 20 pairs) 12 steps of
//                                                           1/30 s of the first, then 9 of the second (a single animation
//                                                           is mixed with itself)
// Options: --skin NAME (pose and mix: the skin to show, default none, which shows the default skin only),
// --force (load a skeleton whose version is not this build's).
// The skeleton is binary or JSON, decided by content.  No atlas is read: every region is synthetic and covers its whole
// attachment, so the numbers depend on the skeleton alone.
//
// dump writes "path<TAB>value" lines such as bones[12:name].rotation, skins[default].att[slot=5,key=head].vertices,
// anim[idle].tl[3].frames.  A float is the 8 hex digits of its bits; arrays are "f32[n] h h ...", "i32[n] v v ...",
// "str[n] "a" "b""; a string is a JSON literal; an enum is its member name; a reference is "bone:name", "slot:name",
// "att:skin/slot/key" and the like.  Lines whose path starts with # describe the dump itself.
// pose and mix write <prefix>.f32 (little-endian float32, all samples one after the other) and <prefix>.idx (TSV, one
// line per sample: animation, time, float offset, float count, sha1 of the floats, sha1 of the draw order, layout; lines
// starting with # give the bone and slot names and each layout).  A sample is, per bone in data order,
// a b c d worldX worldY active, then per slot in draw order r g b a r2 g2 b2 sequenceIndex and the world vertices of its
// attachment (region 8 floats, anything with vertices worldVerticesLength floats, point x y rotation, none nothing).
// Exit status: 0 done, 1 error, 2 usage.
using System;
using System.Buffers.Binary;
using System.Collections;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Security.Cryptography;
using System.Text;
using Spine;

static class Ver {
#if SPINE41
	public const string Runtime = "4.1";
#elif SPINE42
	public const string Runtime = "4.2";
#else
#error Build with -p:SpineVer=41 or -p:SpineVer=42 (see spine_xver.csproj).
#endif
}

/// AttachmentLoader without an atlas.  A region is made for every region path asked for; it has no trimming and no
/// rotation and spans the whole texture, so the attachment's quad or UVs come from the attachment alone.  It depends on
/// nothing but the path and the attachment's size, which is what makes the two runtimes get the same one.
sealed class SyntheticLoader : AttachmentLoader {
	readonly List<KeyValuePair<Attachment, AtlasRegion>> made = new List<KeyValuePair<Attachment, AtlasRegion>>();
	public int Regions { get { return made.Count; } }

	AtlasRegion Make (Attachment owner, string path) {
		var r = new AtlasRegion { name = path, width = 1, height = 1, originalWidth = 1, originalHeight = 1, u = 0, v = 0, u2 = 1, v2 = 1 };
		made.Add(new KeyValuePair<Attachment, AtlasRegion>(owner, r));
		return r;
	}

	void Fill (Attachment owner, string path, Sequence sequence) {
		TextureRegion[] regions = sequence.Regions;
		for (int i = 0; i < regions.Length; i++) regions[i] = Make(owner, sequence.GetPath(path, i));
	}

	public RegionAttachment NewRegionAttachment (Skin skin, string name, string path, Sequence sequence) {
		var a = new RegionAttachment(name);
		if (sequence != null) Fill(a, path, sequence); else a.Region = Make(a, path);
		return a;
	}

	public MeshAttachment NewMeshAttachment (Skin skin, string name, string path, Sequence sequence) {
		var a = new MeshAttachment(name);
		if (sequence != null) Fill(a, path, sequence); else a.Region = Make(a, path);
		return a;
	}

	public BoundingBoxAttachment NewBoundingBoxAttachment (Skin skin, string name) { return new BoundingBoxAttachment(name); }
	public PathAttachment NewPathAttachment (Skin skin, string name) { return new PathAttachment(name); }
	public PointAttachment NewPointAttachment (Skin skin, string name) { return new PointAttachment(name); }
	public ClippingAttachment NewClippingAttachment (Skin skin, string name) { return new ClippingAttachment(name); }

	/// The readers set an attachment's size after asking for its region, so the region takes it here, once loading is
	/// done: region size = the attachment's width and height, rounded, at least 1.  Untrimmed, so the size cancels out
	/// of every offset and UV the runtime derives from it.
	public void SizeRegions () {
		foreach (KeyValuePair<Attachment, AtlasRegion> m in made) {
			float w = 0, h = 0;
			if (m.Key is RegionAttachment ra) { w = ra.Width; h = ra.Height; }
			else if (m.Key is MeshAttachment ma) { w = ma.Width; h = ma.Height; }
			m.Value.width = m.Value.originalWidth = Pixels(w);
			m.Value.height = m.Value.originalHeight = Pixels(h);
		}
	}

	static int Pixels (float v) {
		v = Math.Abs(v);
		return v >= 1 && v < 1e9f ? (int)Math.Round(v) : 1;
	}
}

static class Text {
	public static readonly UTF8Encoding Utf8 = new UTF8Encoding(false);

	/// A JSON string literal, quotes included.
	public static string Quote (string s) {
		if (s == null) return "null";
		var b = new StringBuilder(s.Length + 2);
		b.Append('"');
		Escape(b, s, true, false);
		return b.Append('"').ToString();
	}

	/// A name inside a path, a reference or a TSV column: unquoted, on one line, no tab; brackets are escaped too so a
	/// path can be taken apart at its brackets.
	public static string Name (string s) {
		if (s == null) return "null";
		var b = new StringBuilder(s.Length);
		Escape(b, s, false, true);
		return b.ToString();
	}

	static void Escape (StringBuilder b, string s, bool quotes, bool brackets) {
		foreach (char c in s) {
			if (c == '\\') b.Append("\\\\");
			else if (c == '"' && quotes) b.Append("\\\"");
			else if (c == '\n') b.Append("\\n");
			else if (c == '\r') b.Append("\\r");
			else if (c == '\t') b.Append("\\t");
			else if (c < 0x20 || c == 0x7f || (brackets && (c == '[' || c == ']'))) b.Append("\\u").Append(((int)c).ToString("x4"));
			else b.Append(c);
		}
	}

	/// The 8 hex digits of a float's bits.
	public static string Hex (float f) { return BitConverter.SingleToInt32Bits(f).ToString("x8"); }

	/// Decimal.  A positive number of exactly 8 digits gets a plus sign, so it cannot be read as a float's hex digits.
	public static string Int (long v) {
		string s = v.ToString(CultureInfo.InvariantCulture);
		return v > 0 && s.Length == 8 ? "+" + s : s;
	}

	public static string Sha1 (byte[] bytes, int count) {
		return Convert.ToHexString(SHA1.HashData(new ReadOnlySpan<byte>(bytes, 0, count))).ToLowerInvariant();
	}

	public static string Sha1 (string s) { byte[] b = Utf8.GetBytes(s); return Sha1(b, b.Length); }
}

/// Writes a SkeletonData as "path<TAB>value" lines through reflection over every instance field, so a field one runtime
/// has and the other lacks shows up instead of being forgotten.  Nothing version specific is smoothed over here: a field
/// keeps the name its runtime gives it, and xver_compare.py holds the rules for what counts as the same.
sealed class Dumper {
	readonly TextWriter w;
	readonly SkeletonData data;
	// Where an attachment lives (skin, slot, key): how a reference to it is written.
	readonly Dictionary<object, string> attachmentRefs = new Dictionary<object, string>(ReferenceEqualityComparer.Instance);
	// VertexAttachment.Id and Sequence.Id are process-wide counters that end up inside deform and sequence timeline
	// property ids.  They are written as the attachment's name instead.
	readonly Dictionary<int, string> vertexIdNames = new Dictionary<int, string>(), sequenceIdNames = new Dictionary<int, string>();
	readonly HashSet<object> stack = new HashSet<object>(ReferenceEqualityComparer.Instance);
	readonly HashSet<string> paths = new HashSet<string>(StringComparer.Ordinal);
	public int Lines, Duplicates;
	public readonly SortedSet<string> Unsupported = new SortedSet<string>(StringComparer.Ordinal);

	// Fields that are not skeleton data: counters shared by everything loaded in the process.
	static readonly string[] Skipped = { "Sequence.id", "VertexAttachment.id" };

	public Dumper (TextWriter w, SkeletonData data) { this.w = w; this.data = data; }

	void Line (string path, string value) {
		if (path[0] != '#' && !paths.Add(path)) Duplicates++;
		w.Write(path); w.Write('\t'); w.Write(value); w.Write('\n');
		Lines++;
	}

	public void Run () {
		Line("#format", "spine_xver dump 1");
		Line("#runtime", Ver.Runtime);
		Line("#skipped", string.Join(" ", Skipped));
		foreach (Skin skin in data.Skins) {
			foreach (Skin.SkinEntry e in skin.Attachments) {
				Attachment a = e.Attachment;
				if (a == null) continue;
				if (!attachmentRefs.ContainsKey(a)) attachmentRefs[a] = "att:" + Text.Name(skin.Name) + "/" + e.SlotIndex + "/" + Text.Name(e.Name);
				if (a is VertexAttachment va && !vertexIdNames.ContainsKey(va.Id)) vertexIdNames[va.Id] = va.Name;
				if (a is IHasTextureRegion h && h.Sequence != null && !sequenceIdNames.ContainsKey(h.Sequence.Id)) sequenceIdNames[h.Sequence.Id] = a.Name;
			}
		}
		// Plain fields first (the header), then the lists in the order the class declares them.
		List<KeyValuePair<string, FieldInfo>> fields = FieldsOf(typeof(SkeletonData));
		foreach (KeyValuePair<string, FieldInfo> f in fields)
			if (!IsExposedList(f.Value.FieldType)) Value("skeleton." + f.Key, f.Value.GetValue(data));
		foreach (KeyValuePair<string, FieldInfo> f in fields.OrderBy(f => f.Value.MetadataToken))
			if (IsExposedList(f.Value.FieldType)) TopList(f.Key, f.Value.GetValue(data));
	}

	static bool IsExposedList (Type t) { return t.IsGenericType && t.GetGenericTypeDefinition() == typeof(ExposedList<>); }

	static void Unpack (object list, out int count, out Array items) {
		Type t = list.GetType();
		count = (int)t.GetField("Count").GetValue(list);
		items = (Array)t.GetField("Items").GetValue(list);
	}

	// A list SkeletonData owns: its elements are written out in full, under "<field>[<index>:<name>]".  Skins and
	// animations go by name alone, their order is on a ".names" line.
	void TopList (string field, object list) {
		if (list == null) { Line(field, "null"); return; }
		int count; Array items;
		Unpack(list, out count, out items);
		Type et = list.GetType().GetGenericArguments()[0];
		if (et == typeof(Skin) || et == typeof(Animation)) {
			string prefix = et == typeof(Skin) ? "skins" : "anim";
			var names = new List<string>();
			for (int i = 0; i < count; i++) names.Add(NameOf(items.GetValue(i)));
			Line(prefix + ".count", Text.Int(count));
			Line(prefix + ".names", Strings(names));
			var seen = new Dictionary<string, int>(StringComparer.Ordinal);
			for (int i = 0; i < count; i++) {
				int times;
				seen.TryGetValue(names[i], out times);
				seen[names[i]] = times + 1;
				// A second element of the same name (not something the editor exports) still gets a path of its own.
				Fields(prefix + "[" + Text.Name(names[i]) + (times > 0 ? "#" + (times + 1) : "") + "]", items.GetValue(i));
			}
			return;
		}
		Line(field + ".count", Text.Int(count));
		for (int i = 0; i < count; i++) {
			object item = items.GetValue(i);
			string p = field + "[" + i + ":" + Text.Name(NameOf(item)) + "]";
			if (item == null) Line(p, "null"); else Fields(p, item);
		}
	}

	static string NameOf (object o) {
		if (o == null) return null;
		PropertyInfo p = o.GetType().GetProperty("Name", BindingFlags.Instance | BindingFlags.Public);
		return p == null ? null : p.GetValue(o) as string;
	}

	static string Strings (IEnumerable<string> list) {
		var b = new StringBuilder();
		int n = 0;
		foreach (string s in list) { b.Append(' ').Append(Text.Quote(s)); n++; }
		return "str[" + n + "]" + b;
	}

	// How anything that has an identity of its own is written when a field merely points at it.
	string Ref (object o) {
		switch (o) {
		case BoneData b: return "bone:" + Text.Name(b.Name);
		case SlotData s: return "slot:" + Text.Name(s.Name);
		case ConstraintData c: return c.GetType().Name + ":" + Text.Name(c.Name);
		case EventData e: return "event:" + Text.Name(e.Name);
		case Skin k: return "skin:" + Text.Name(k.Name);
		case Animation n: return "animation:" + Text.Name(n.Name);
		case Attachment a:
			string r;
			return attachmentRefs.TryGetValue(a, out r) ? r : "att:?/" + Text.Name(a.Name);
		case AtlasRegion g: return "region:" + Text.Name(g.name);
		case TextureRegion t: return "region:?";
		case SkeletonData d: return "skeletonData";
		}
		return null;
	}

	static readonly Dictionary<Type, List<KeyValuePair<string, FieldInfo>>> fieldCache = new Dictionary<Type, List<KeyValuePair<string, FieldInfo>>>();

	// Every instance field of a type, base classes included, sorted by name.  An auto-property's backing field goes by
	// the property's name.  A name declared at two levels of the hierarchy is qualified with its class.
	static List<KeyValuePair<string, FieldInfo>> FieldsOf (Type type) {
		List<KeyValuePair<string, FieldInfo>> list;
		if (fieldCache.TryGetValue(type, out list)) return list;
		var all = new List<FieldInfo>();
		for (Type t = type; t != null && t != typeof(object) && t != typeof(ValueType); t = t.BaseType)
			all.AddRange(t.GetFields(BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.DeclaredOnly));
		Func<FieldInfo, string> clean = f => f.Name.StartsWith("<", StringComparison.Ordinal) && f.Name.EndsWith(">k__BackingField", StringComparison.Ordinal)
			? f.Name.Substring(1, f.Name.Length - 17) : f.Name;
		HashSet<string> twice = new HashSet<string>(all.GroupBy(clean).Where(g => g.Count() > 1).Select(g => g.Key));
		list = all.Select(f => new KeyValuePair<string, FieldInfo>(twice.Contains(clean(f)) ? f.DeclaringType.Name + "." + clean(f) : clean(f), f))
			.OrderBy(f => f.Key, StringComparer.Ordinal).ToList();
		fieldCache[type] = list;
		return list;
	}

	// The fields of one object, written out in full.
	void Fields (string path, object o) {
		if (!o.GetType().IsValueType && !stack.Add(o)) { Line(path, "<cycle>"); return; }
		foreach (KeyValuePair<string, FieldInfo> kv in FieldsOf(o.GetType())) {
			FieldInfo f = kv.Value;
			if (Array.IndexOf(Skipped, f.DeclaringType.Name + "." + f.Name) >= 0) continue;
			object v = f.GetValue(o);
			string p = path + "." + kv.Key;
			if (o is Skin && f.Name == "attachments") SkinAttachments(path, (Skin)o);
			else if (o is Animation && f.Name == "timelines") Timelines(path, (Animation)o);
			else if (o is Animation && f.Name == "timelineIds" && v is HashSet<string>)
				Line(p, Strings(((HashSet<string>)v).Select(Symbolic).OrderBy(x => x, StringComparer.Ordinal)));
			else if (o is Timeline && f.Name == "propertyIds" && v is string[]) Line(p, Strings(((string[])v).Select(Symbolic)));
			else Value(p, v);
		}
		stack.Remove(o);
	}

	void Value (string path, object o) {
		if (o == null) { Line(path, "null"); return; }
		Type t = o.GetType();
		if (o is bool) { Line(path, (bool)o ? "true" : "false"); return; }
		if (o is float) { Line(path, Text.Hex((float)o)); return; }
		if (o is double) { Line(path, "f64:" + BitConverter.DoubleToInt64Bits((double)o).ToString("x16")); return; }
		if (o is string) { Line(path, Text.Quote((string)o)); return; }
		if (o is char) { Line(path, Text.Quote(o.ToString())); return; }
		if (t.IsEnum) { Line(path, Enum.GetName(t, o) ?? "?" + Convert.ToInt64(o).ToString(CultureInfo.InvariantCulture)); return; }
		if (t.IsPrimitive) { Line(path, Text.Int(Convert.ToInt64(o))); return; }
		string r = Ref(o);
		if (r != null) { Line(path, r); return; }
		if (o is float[]) { Line(path, Floats((float[])o, ((float[])o).Length)); return; }
		if (o is int[]) { Line(path, "i32[" + ((int[])o).Length + "]" + string.Concat(((int[])o).Select(x => " " + x.ToString(CultureInfo.InvariantCulture)))); return; }
		if (o is string[]) { Line(path, Strings((string[])o)); return; }
		if (o is Array) {
			Array a = (Array)o;
			Line(path + ".length", Text.Int(a.Length));
			for (int i = 0; i < a.Length; i++) Value(path + "[" + i + "]", a.GetValue(i));
			return;
		}
		if (IsExposedList(t)) {
			int count; Array items;
			Unpack(o, out count, out items);
			if (items is float[]) { Line(path, Floats((float[])items, count)); return; }
			Line(path + ".count", Text.Int(count));
			for (int i = 0; i < count; i++) Value(path + "[" + i + "]", items.GetValue(i));
			return;
		}
		if (o is HashSet<string>) { Line(path, Strings(((HashSet<string>)o).OrderBy(x => x, StringComparer.Ordinal))); return; }
		if (o is IEnumerable || o is Delegate || t.IsPointer) {
			// A kind of field this tool has no rule for: say so instead of leaving it out silently.
			Unsupported.Add(t.Name + " at " + path);
			Line(path, "<unsupported " + t.Name + ">");
			return;
		}
		Fields(path, o);
	}

	static string Floats (float[] a, int n) {
		var b = new StringBuilder(8 + n * 9);
		b.Append("f32[").Append(n).Append(']');
		for (int i = 0; i < n; i++) b.Append(' ').Append(Text.Hex(a[i]));
		return b.ToString();
	}

	// Entries are written sorted by slot and key; the order the reader added them in is kept as one hash line.
	void SkinAttachments (string path, Skin skin) {
		List<Skin.SkinEntry> entries = skin.Attachments.ToList();
		Line(path + ".att.count", Text.Int(entries.Count));
		Line(path + ".att.order", Text.Sha1(string.Join("\n", entries.Select(e => e.SlotIndex + "/" + e.Name))));
		foreach (Skin.SkinEntry e in entries.OrderBy(e => e.SlotIndex).ThenBy(e => e.Name, StringComparer.Ordinal)) {
			string p = path + ".att[slot=" + e.SlotIndex + ",key=" + Text.Name(e.Name) + "]";
			if (e.Attachment == null) { Line(p, "null"); continue; }
			Line(p + ".type", e.Attachment.GetType().Name);
			Fields(p, e.Attachment);
		}
	}

	// Timelines stay in the order the reader produced them.
	void Timelines (string path, Animation a) {
		Timeline[] items = a.Timelines.Items;
		int count = a.Timelines.Count;
		Line(path + ".tl.count", Text.Int(count));
		for (int i = 0; i < count; i++) {
			string p = path + ".tl[" + i + "]";
			if (items[i] == null) { Line(p, "null"); continue; }
			Line(p + ".type", TimelineType(items[i]));
			Fields(p, items[i]);
		}
	}

	// "RotateTimeline bone=12", "DeformTimeline slot=5 attachment="head"": the class and what it drives, read from the
	// timeline's public "...Index" and "Attachment" properties, which both runtimes name alike.
	static string TimelineType (Timeline t) {
		var b = new StringBuilder(t.GetType().Name);
		foreach (PropertyInfo p in t.GetType().GetProperties(BindingFlags.Instance | BindingFlags.Public)
			.Where(p => p.PropertyType == typeof(int) && p.Name.Length > 5 && p.Name.EndsWith("Index", StringComparison.Ordinal) && p.GetIndexParameters().Length == 0)
			.OrderBy(p => p.Name, StringComparer.Ordinal))
			b.Append(' ').Append(char.ToLowerInvariant(p.Name[0])).Append(p.Name, 1, p.Name.Length - 6).Append('=').Append(p.GetValue(t));
		PropertyInfo ap = t.GetType().GetProperty("Attachment", BindingFlags.Instance | BindingFlags.Public);
		if (ap != null) {
			Attachment a = ap.GetValue(t) as Attachment;
			b.Append(" attachment=").Append(Text.Quote(a == null ? null : a.Name));
		}
		return b.ToString();
	}

	// "<Property number>|<index>|..." as "<Property name>|<index>|...": the numbers differ between the runtimes.  The
	// third part of a deform or sequence id is a process-wide counter, written as the attachment's name.
	string Symbolic (string id) {
		string[] p = id.Split('|');
		int n;
		if (!int.TryParse(p[0], NumberStyles.None, CultureInfo.InvariantCulture, out n) || !Enum.IsDefined(typeof(Property), n)) return "?" + id;
		Property property = (Property)n;
		p[0] = property.ToString();
		if (p.Length == 3 && (property == Property.Deform || property == Property.Sequence)) {
			int counter; string name;
			p[2] = int.TryParse(p[2], NumberStyles.None, CultureInfo.InvariantCulture, out counter)
				&& (property == Property.Deform ? vertexIdNames : sequenceIdNames).TryGetValue(counter, out name) ? name : "<attachment in no skin>";
		}
		return string.Join("|", p);
	}
}

/// Writes poses: "<prefix>.f32" (little-endian float32, all samples one after the other) and "<prefix>.idx" (one TSV
/// line per sample; lines starting with # carry names and layouts for whoever reads the numbers).
sealed class PoseWriter : IDisposable {
	readonly FileStream f32;
	readonly StreamWriter idx;
	readonly Dictionary<string, int> layouts = new Dictionary<string, int>(StringComparer.Ordinal);
	float[] sample = new float[8192], vertices = new float[2048];
	byte[] bytes = new byte[32768];
	int n;
	long written;
	public int Samples;
	public long Floats { get { return written; } }

	public PoseWriter (string prefix, SkeletonData data) {
		f32 = new FileStream(prefix + ".f32", FileMode.Create, FileAccess.Write);
		idx = new StreamWriter(prefix + ".idx", false, Text.Utf8) { NewLine = "\n" };
		idx.WriteLine("#format\tspine_xver pose 1");
		idx.WriteLine("#runtime\t" + Ver.Runtime);
		idx.WriteLine("#columns\tanimation\ttime\tfloat offset\tfloat count\tsha1 of the floats\tsha1 of the draw order\tlayout");
		idx.WriteLine("#sample\tper bone: a b c d worldX worldY active; per slot in draw order: r g b a r2 g2 b2 sequenceIndex, then world vertices");
		idx.WriteLine("#bones\t" + string.Join("\t", data.Bones.Select(b => Text.Name(b.Name))));
		idx.WriteLine("#slots\t" + string.Join("\t", data.Slots.Select(s => Text.Name(s.Name))));
	}

	void Push (float v) {
		if (n == sample.Length) Array.Resize(ref sample, n * 2);
		sample[n++] = v;
	}

	public void Record (string name, float time, Skeleton skeleton) {
		n = 0;
		var order = new StringBuilder();
		var layout = new StringBuilder();
		Bone[] bones = skeleton.Bones.Items;
		int boneCount = skeleton.Bones.Count;
		for (int i = 0; i < boneCount; i++) {
			Bone b = bones[i];
			Push(b.A); Push(b.B); Push(b.C); Push(b.D); Push(b.WorldX); Push(b.WorldY); Push(b.Active ? 1 : 0);
		}
		layout.Append(boneCount).Append('\t');
		Slot[] draw = skeleton.DrawOrder.Items;
		for (int i = 0, slotCount = skeleton.DrawOrder.Count; i < slotCount; i++) {
			Slot slot = draw[i];
			int start = n;
			Push(slot.R); Push(slot.G); Push(slot.B); Push(slot.A);
			bool dark = slot.HasSecondColor;
			Push(dark ? slot.R2 : 0); Push(dark ? slot.G2 : 0); Push(dark ? slot.B2 : 0);
			Push(slot.SequenceIndex);
			Attachment a = slot.Attachment;
			if (a is RegionAttachment) {
				((RegionAttachment)a).ComputeWorldVertices(slot, vertices, 0, 2);
				for (int k = 0; k < 8; k++) Push(vertices[k]);
			} else if (a is VertexAttachment) {
				var va = (VertexAttachment)a;
				int length = va.WorldVerticesLength;
				if (vertices.Length < length) vertices = new float[length * 2];
				va.ComputeWorldVertices(slot, 0, length, vertices, 0, 2);
				for (int k = 0; k < length; k++) Push(vertices[k]);
			} else if (a is PointAttachment) {
				var pa = (PointAttachment)a;
				float x, y;
				pa.ComputeWorldPosition(slot.Bone, out x, out y);
				Push(x); Push(y); Push(pa.ComputeWorldRotation(slot.Bone));
			}
			order.Append(slot.Data.Index).Append(':').Append(a == null ? "null" : a.Name).Append('|');
			if (i > 0) layout.Append(',');
			layout.Append(slot.Data.Index).Append(':').Append(n - start);
		}

		string key = layout.ToString();
		int id;
		if (!layouts.TryGetValue(key, out id)) {
			id = layouts.Count;
			layouts[key] = id;
			// bone count, then "slot index:float count" for every slot in draw order
			idx.WriteLine("#layout\t" + id + "\t" + key);
		}
		if (bytes.Length < n * 4) bytes = new byte[n * 8];
		for (int i = 0; i < n; i++) BinaryPrimitives.WriteSingleLittleEndian(new Span<byte>(bytes, i * 4, 4), sample[i]);
		f32.Write(bytes, 0, n * 4);
		// A line that starts with # is not a sample, so a name may not start with one.
		string label = Text.Name(name);
		if (label.StartsWith("#", StringComparison.Ordinal)) label = "\\u0023" + label.Substring(1);
		idx.WriteLine(label + "\t" + time.ToString("R", CultureInfo.InvariantCulture) + "\t" + written + "\t" + n + "\t" +
			Text.Sha1(bytes, n * 4) + "\t" + Text.Sha1(order.ToString()) + "\t" + id);
		written += n;
		Samples++;
	}

	public void Dispose () { idx.Dispose(); f32.Dispose(); }
}

static class Program {
	// Binary or JSON by content: JSON when the first byte that is not whitespace, after an optional UTF-8 byte order
	// mark, is '{'.  A binary skeleton starts with 8 hash bytes that could happen to look like that, so JSON must also
	// have no zero byte in its first kilobyte.
	static bool IsJson (byte[] b, out int start) {
		start = b.Length >= 3 && b[0] == 0xEF && b[1] == 0xBB && b[2] == 0xBF ? 3 : 0;
		int i = start;
		while (i < b.Length && (b[i] == ' ' || b[i] == '\t' || b[i] == '\r' || b[i] == '\n')) i++;
		if (i >= b.Length || b[i] != '{') return false;
		for (int k = 0; k < b.Length && k < 1024; k++) if (b[k] == 0) return false;
		return true;
	}

	// The version string of a binary skeleton: 8 hash bytes, then a string (length + 1 as a varint, UTF-8).
	static string BinaryVersion (byte[] b) {
		int i = 8, length = 0, shift = 0;
		while (true) {
			if (i >= b.Length || shift > 28) return null;
			byte x = b[i++];
			length |= (x & 0x7f) << shift;
			shift += 7;
			if ((x & 0x80) == 0) break;
		}
		length--;
		if (length <= 0 || length > 32 || i + length > b.Length) return null;
		return Text.Utf8.GetString(b, i, length);
	}

	static void CheckVersion (string version, bool force) {
		if (version != null && version.StartsWith(Ver.Runtime + ".", StringComparison.Ordinal)) return;
		string message = "the skeleton says version " + (version ?? "(none)") + ", this build reads " + Ver.Runtime;
		if (!force) throw new InvalidDataException(message + " (use the other build, or --force)");
		Console.Error.WriteLine("warning: " + message);
	}

	static SkeletonData Load (string path, bool force) {
		byte[] bytes = File.ReadAllBytes(path);
		var loader = new SyntheticLoader();
		int start;
		SkeletonData data;
		bool json = IsJson(bytes, out start);
		if (json) {
			data = new SkeletonJson(loader).ReadSkeletonData(new StringReader(Text.Utf8.GetString(bytes, start, bytes.Length - start)));
			if (data != null) CheckVersion(data.Version, force);
		} else {
			CheckVersion(BinaryVersion(bytes), force);
			data = new SkeletonBinary(loader).ReadSkeletonData(new MemoryStream(bytes, false));
		}
		if (data == null) throw new InvalidDataException("the runtime returned no skeleton data");
		loader.SizeRegions();
		int attachments = data.Skins.Sum(s => s.Attachments.Count);
		int timelines = data.Animations.Sum(a => a.Timelines.Count);
		int physics = 0;
#if SPINE42
		physics = data.PhysicsConstraints.Count;
#endif
		Console.WriteLine("spine-csharp " + Ver.Runtime + " " + (json ? "json" : "binary") + ": version=" + data.Version + " hash=" + (data.Hash ?? "null") +
			" bones=" + data.Bones.Count + " slots=" + data.Slots.Count + " skins=" + data.Skins.Count + " attachments=" + attachments +
			" regions=" + loader.Regions + " ik=" + data.IkConstraints.Count + " transform=" + data.TransformConstraints.Count +
			" path=" + data.PathConstraints.Count + " physics=" + physics + " events=" + data.Events.Count +
			" animations=" + data.Animations.Count + " timelines=" + timelines);
		return data;
	}

	static void UpdateWorld (Skeleton skeleton) {
#if SPINE42
		skeleton.UpdateWorldTransform(Skeleton.Physics.Update);
#else
		skeleton.UpdateWorldTransform();
#endif
	}

	static void CheckSkin (SkeletonData data, string skin) {
		if (skin != null && data.FindSkin(skin) == null) throw new ArgumentException("no skin named " + skin);
	}

	static Skeleton NewSkeleton (SkeletonData data, string skin) {
		var skeleton = new Skeleton(data);
		if (skin != null) skeleton.SetSkin(skin);
		skeleton.SetToSetupPose();
		return skeleton;
	}

	static int Dump (string file, string output, bool force) {
		SkeletonData data = Load(file, force);
		Dumper d;
		using (var w = new StreamWriter(output, false, Text.Utf8, 1 << 16)) {
			d = new Dumper(w, data);
			d.Run();
		}
		Console.WriteLine("dump: " + d.Lines + " lines -> " + output);
		foreach (string u in d.Unsupported) Console.Error.WriteLine("warning: no rule for a field of type " + u);
		if (d.Duplicates > 0) Console.Error.WriteLine("warning: " + d.Duplicates + " paths are written more than once");
		return 0;
	}

	static int Pose (string file, string prefix, int samples, string skin, bool force) {
		SkeletonData data = Load(file, force);
		CheckSkin(data, skin);
		using (var w = new PoseWriter(prefix, data)) {
			Skeleton skeleton = NewSkeleton(data, skin);
			UpdateWorld(skeleton);
			w.Record("<setup>", 0, skeleton);
			foreach (Animation animation in data.Animations) {
				float duration = animation.Duration;
				int count = duration > 0 ? samples : 1;
				for (int i = 0; i < count; i++) {
					float time = count == 1 ? 0 : (float)((double)duration * i / (count - 1));
					skeleton.SetToSetupPose();
					animation.Apply(skeleton, 0, time, false, null, 1, MixBlend.Setup, MixDirection.In);
					UpdateWorld(skeleton);
					w.Record(animation.Name, time, skeleton);
				}
			}
			Console.WriteLine("pose: " + w.Samples + " samples, " + w.Floats + " floats -> " + prefix + ".f32 .idx");
		}
		return 0;
	}

	const int MixPairs = 20, StepsBefore = 12, StepsAfter = 9;
	const float MixDuration = 0.2f, Step = 1f / 30f;

	static int Mix (string file, string prefix, string skin, bool force) {
		SkeletonData data = Load(file, force);
		CheckSkin(data, skin);
		var stateData = new AnimationStateData(data);
		stateData.DefaultMix = MixDuration;
		Animation[] animations = data.Animations.Items;
		int animationCount = data.Animations.Count;
		// Consecutive animations; a skeleton with a single animation mixes it with itself.
		int pairs = animationCount == 1 ? 1 : Math.Min(animationCount - 1, MixPairs);
		using (var w = new PoseWriter(prefix, data)) {
			for (int i = 0; i < pairs; i++) {
				Animation from = animations[i], to = animations[animationCount == 1 ? i : i + 1];
				string name = from.Name + ">" + to.Name;
				Skeleton skeleton = NewSkeleton(data, skin);
				var state = new AnimationState(stateData);
				int steps = 0;
				state.SetAnimation(0, from, true);
				for (int k = 1; k <= StepsBefore; k++) {
					Advance(state, skeleton, ref steps);
					if (k == StepsBefore / 2 || k == StepsBefore) w.Record(name, (float)(steps / 30.0), skeleton);
				}
				state.SetAnimation(0, to, true);
				for (int k = 1; k <= StepsAfter; k++) {
					Advance(state, skeleton, ref steps);
					w.Record(name, (float)(steps / 30.0), skeleton);
				}
			}
			Console.WriteLine("mix: " + pairs + " pairs, " + w.Samples + " samples, " + w.Floats + " floats -> " + prefix + ".f32 .idx");
		}
		return 0;
	}

	static void Advance (AnimationState state, Skeleton skeleton, ref int steps) {
		state.Update(Step);
		state.Apply(skeleton);
#if SPINE42
		skeleton.Update(Step);
#endif
		UpdateWorld(skeleton);
		steps++;
	}

	static int Usage () {
		Console.Error.WriteLine("spine_xver (spine-csharp " + Ver.Runtime + ")\n" +
			"usage: spine_xver dump <skeleton> <out.txt> [--force]\n" +
			"       spine_xver pose <skeleton> <out prefix> [--samples N=12] [--skin NAME] [--force]\n" +
			"       spine_xver mix  <skeleton> <out prefix> [--skin NAME] [--force]\n" +
			"exit status: 0 done, 1 error, 2 usage");
		return 2;
	}

	static int Main (string[] args) {
		var plain = new List<string>();
		int samples = 12;
		string skin = null;
		bool force = false;
		for (int i = 0; i < args.Length; i++) {
			if (args[i] == "--force") force = true;
			else if (args[i] == "--samples" && i + 1 < args.Length) {
				if (!int.TryParse(args[++i], NumberStyles.None, CultureInfo.InvariantCulture, out samples) || samples < 1) return Usage();
			} else if (args[i] == "--skin" && i + 1 < args.Length) skin = args[++i];
			else if (args[i].StartsWith("--", StringComparison.Ordinal)) return Usage();
			else plain.Add(args[i]);
		}
		if (plain.Count != 3) return Usage();
		try {
			switch (plain[0]) {
			case "dump": return Dump(plain[1], plain[2], force);
			case "pose": return Pose(plain[1], plain[2], samples, skin, force);
			case "mix": return Mix(plain[1], plain[2], skin, force);
			}
		} catch (Exception e) {
			Console.Error.WriteLine("ERROR: " + e);
			return 1;
		}
		return Usage();
	}
}
