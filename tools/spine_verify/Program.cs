// Verifies Spine 4.1 skeletons with the official spine-csharp 4.1 runtime (the code spine-unity 4.1 runs); used to check
// tools/spine_json2skel.py (build: see spine_verify.csproj).
//   spine_verify compare <atlas> <a.json|a.skel> <b.json|b.skel> [maxDiffs]   every field of the two SkeletonData, bit for
//                                                                             bit (alpha keys within 0.5/255 are counted as
//                                                                             tolerated); maxDiffs rows shown, default 20
//   spine_verify compare-loose <atlas> <a> <b> [maxDiffs]                     same, timelines in property order, curve-buffer
//                                                                             slack and editor-only fields ignored
//   spine_verify time <atlas> <file> <runs>                                   parse time and managed allocation (as
//                                                                             spine-unity reads a TextAsset), 2 warm-up runs
// Exit status: 0 match (or timing done), 3 the two differ, 1 error, 2 usage.
using System;
using System.Collections;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Text;
using Spine;

class NullTextures : TextureLoader {
	public void Load (AtlasPage page, string path) { page.width = page.width == 0 ? 1 : page.width; page.height = page.height == 0 ? 1 : page.height; }
	public void Unload (object texture) { }
}

/// AtlasAttachmentLoader that never fails: a region missing from the atlas gets a synthetic one (counted).
class LenientLoader : AttachmentLoader {
	readonly Atlas atlas; public int Missing;
	readonly Dictionary<string, AtlasRegion> fake = new Dictionary<string, AtlasRegion>();
	public LenientLoader (Atlas atlas) { this.atlas = atlas; }
	AtlasRegion Find (string path) {
		AtlasRegion r = atlas.FindRegion(path);
		if (r != null) return r;
		Missing++;
		if (!fake.TryGetValue(path, out r)) {
			r = new AtlasRegion { name = path, page = atlas.Pages[0], width = 1, height = 1, originalWidth = 1, originalHeight = 1, u2 = 1, v2 = 1 };
			fake[path] = r;
		}
		return r;
	}
	void LoadSequence (string path, Sequence sequence) {
		TextureRegion[] regions = sequence.Regions;
		for (int i = 0; i < regions.Length; i++) regions[i] = Find(sequence.GetPath(path, i));
	}
	public RegionAttachment NewRegionAttachment (Skin skin, string name, string path, Sequence sequence) {
		var a = new RegionAttachment(name);
		if (sequence != null) LoadSequence(path, sequence); else a.Region = Find(path);
		return a;
	}
	public MeshAttachment NewMeshAttachment (Skin skin, string name, string path, Sequence sequence) {
		var a = new MeshAttachment(name);
		if (sequence != null) LoadSequence(path, sequence); else a.Region = Find(path);
		return a;
	}
	public BoundingBoxAttachment NewBoundingBoxAttachment (Skin skin, string name) { return new BoundingBoxAttachment(name); }
	public PathAttachment NewPathAttachment (Skin skin, string name) { return new PathAttachment(name); }
	public PointAttachment NewPointAttachment (Skin skin, string name) { return new PointAttachment(name); }
	public ClippingAttachment NewClippingAttachment (Skin skin, string name) { return new ClippingAttachment(name); }
}

/// Flattens a SkeletonData into (path, value) rows through reflection over every instance field.
class Dumper {
	public readonly List<KeyValuePair<string, object>> Rows = new List<KeyValuePair<string, object>>();
	// Loose: timelines compared in property order, curve-array slack (trailing unused bezier slots) trimmed,
	// editor-only (nonessential) fields skipped.  For comparing writers that order or size things differently.
	public static bool Loose;
	static readonly HashSet<string> Nonessential = new HashSet<string> {
		"SkeletonData.fps", "SkeletonData.imagesPath", "SkeletonData.audioPath",
		"MeshAttachment.<Edges>k__BackingField", "MeshAttachment.<Width>k__BackingField", "MeshAttachment.<Height>k__BackingField",
	};
	readonly HashSet<object> stack = new HashSet<object>(ReferenceEqualityComparer.Instance);
	static readonly HashSet<string> Ignored = new HashSet<string> {
		"VertexAttachment.id", "Sequence.id", "SkeletonData.name", "SkeletonData.hash",
	};

	// Deform and sequence timeline ids embed VertexAttachment.Id / Sequence.Id, process-wide counters that differ
	// between two loads in one process; the attachment itself is compared by name through the timeline's fields.
	static readonly System.Text.RegularExpressions.Regex RuntimeId = new System.Text.RegularExpressions.Regex(@"^(11|19)\|(\d+)\|\d+$");

	void Add (string path, object v) {
		if (v is string s) v = string.Join(",", s.Split(',').Select(x => RuntimeId.Replace(x, "$1|$2|<id>")));
		Rows.Add(new KeyValuePair<string, object>(path, v));
	}

	static string Ref (object o) {
		switch (o) {
		case BoneData b: return "bone:" + b.Name;
		case SlotData s: return "slot:" + s.Name;
		case ConstraintData c: return c.GetType().Name + ":" + c.Name;
		case EventData e: return "event:" + e.Name;
		case Skin k: return "skin:" + k.Name;
		case Attachment a: return "attachment:" + a.Name;
		case AtlasRegion r: return "region:" + r.name;
		case AtlasPage p: return "page:" + p.name;
		case TextureRegion t: return "textureRegion";
		}
		return null;
	}

	int slotCount;

	public void DumpSkeleton (SkeletonData d) {
		slotCount = d.Slots.Count;
		Value("skeleton", d, true);
		for (int i = 0; i < d.Bones.Count; i++) Value("bones[" + d.Bones.Items[i].Name + "]", d.Bones.Items[i], true);
		for (int i = 0; i < d.Slots.Count; i++) Value("slots[" + d.Slots.Items[i].Name + "]", d.Slots.Items[i], true);
		foreach (var c in d.IkConstraints) Value("ik[" + c.Name + "]", c, true);
		foreach (var c in d.TransformConstraints) Value("transform[" + c.Name + "]", c, true);
		foreach (var c in d.PathConstraints) Value("path[" + c.Name + "]", c, true);
		foreach (var e in d.Events) Value("events[" + e.Name + "]", e, true);
		foreach (Skin s in d.Skins) {
			string sp = "skins[" + s.Name + "]";
			Add(sp + ".bones", string.Join(",", s.Bones.Select(b => b.Name)));
			Add(sp + ".constraints", string.Join(",", s.Constraints.Select(c => c.Name)));
			foreach (var e in s.Attachments.OrderBy(e => e.SlotIndex).ThenBy(e => e.Name, StringComparer.Ordinal))
				Value(sp + "[" + d.Slots.Items[e.SlotIndex].Name + "/" + e.Name + "]", e.Attachment, true);
		}
		foreach (Animation a in d.Animations) {
			string ap = "animations[" + a.Name + "]";
			Add(ap + ".duration", a.Duration);
			var tls = a.Timelines.Take(a.Timelines.Count).ToList();
			if (Loose) tls = tls.OrderBy(t => t.GetType().Name + ":" + string.Join(",", t.PropertyIds), StringComparer.Ordinal).ToList();
			for (int i = 0; i < tls.Count; i++) Value(ap + ".timelines[" + i + "]", tls[i], true);
		}
	}

	void Value (string path, object o, bool owned) {
		if (o == null) { Add(path, null); return; }
		Type t = o.GetType();
		if (t.IsPrimitive || t.IsEnum || o is string || o is decimal) { Add(path, o); return; }
		if (!owned) { string r = Ref(o); if (r != null) { Add(path, r); return; } }
		if (o is SkeletonData && path != "skeleton") { Add(path, "skeletonData"); return; }
		if (o is Array arr) {
			if (t.GetElementType() == typeof(float)) { Add(path, (float[])o); return; }
			if (t.GetElementType() == typeof(int)) { Add(path, ((int[])o).Select(x => (float)x).ToArray()); return; }
			Add(path + ".length", arr.Length);
			for (int i = 0; i < arr.Length; i++) Value(path + "[" + i + "]", arr.GetValue(i), false);
			return;
		}
		if (t.IsGenericType && t.GetGenericTypeDefinition() == typeof(ExposedList<>)) {
			int count = (int)t.GetField("Count").GetValue(o);
			Array items = (Array)t.GetField("Items").GetValue(o);
			Add(path + ".count", count);
			for (int i = 0; i < count; i++) Value(path + "[" + i + "]", items.GetValue(i), false);
			return;
		}
		if (o is HashSet<string> hs) { Add(path, string.Join(",", hs.OrderBy(x => x, StringComparer.Ordinal))); return; }
		if (o is IEnumerable && !(o is string)) { Add(path, "<" + t.Name + ">"); return; }
		if (!stack.Add(o)) { Add(path, "<cycle>"); return; }
		Add(path + ".type", t.Name);
		for (Type bt = t; bt != null && bt != typeof(object); bt = bt.BaseType) {
			foreach (FieldInfo f in bt.GetFields(BindingFlags.Instance | BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.DeclaredOnly)
				.OrderBy(f => f.Name, StringComparer.Ordinal)) {
				string key = bt.Name + "." + f.Name;
				if (Ignored.Contains(key)) continue;
				if (Loose && Nonessential.Contains(key)) continue;
				// Owned collections of SkeletonData are dumped by DumpSkeleton; here only their references.
				if (o is SkeletonData && f.FieldType.IsGenericType) continue;
				if (o is Animation && f.Name == "timelines") continue;
				object v = f.GetValue(o);
				if (o is DrawOrderTimeline && f.Name == "drawOrders") v = NormalizeDrawOrders((int[][])v, slotCount);
				// The binary reader turns an empty images/audio path into null; the JSON reader keeps "".
				if (o is SkeletonData && (f.Name == "imagesPath" || f.Name == "audioPath") && (string)v == "") v = null;
				if (Loose && o is CurveTimeline && f.Name == "curves") {
					float[] c = (float[])v; int n = c.Length;
					while (n > ((Timeline)o).FrameCount && c[n - 1] == 0) n--;
					v = c.Take(n).ToArray();
				}
				// Nonessential mesh edges: JSON without "edges" loads null, the binary always stores an array.
				if (o is MeshAttachment && f.Name.Contains("Edges") && v == null) v = new int[0];
				Value(path + "." + f.Name, v, false);
			}
		}
		stack.Remove(o);
	}

	// A JSON frame without "offsets" loads as null (= setup order); the binary always stores the order.
	static int[][] NormalizeDrawOrders (int[][] orders, int slots) {
		if (orders == null) return null;
		return orders.Select(x => x ?? Enumerable.Range(0, slots).ToArray()).ToArray();
	}
}

static class Program {
	static SkeletonData Load (string path, Atlas atlas, out LenientLoader loader) {
		loader = new LenientLoader(atlas);
		if (path.EndsWith(".json", StringComparison.OrdinalIgnoreCase))
			return new SkeletonJson(loader).ReadSkeletonData(path);
		return new SkeletonBinary(loader).ReadSkeletonData(path);
	}

	static string HashOf (SkeletonData d, string path) {
		if (d.Hash == null) return "0";
		if (!path.EndsWith(".json")) return d.Hash;
		long n;
		if (d.Hash.Length != 11 && long.TryParse(d.Hash, NumberStyles.AllowLeadingSign, CultureInfo.InvariantCulture, out n) && n.ToString() == d.Hash)
			return d.Hash;
		string h = d.Hash; h += new string('=', (4 - h.Length % 4) % 4);
		byte[] raw;
		try { raw = Convert.FromBase64String(h); } catch (FormatException) { return "0"; }
		if (raw.Length != 8) return "0";
		if (BitConverter.IsLittleEndian) Array.Reverse(raw);
		return BitConverter.ToInt64(raw, 0).ToString();
	}

	static string Summary (SkeletonData d) {
		int attachments = d.Skins.Sum(s => s.Attachments.Count);
		int timelines = d.Animations.Sum(a => a.Timelines.Count);
		long frames = d.Animations.Sum(a => a.Timelines.Sum(t => (long)t.FrameCount));
		var byType = d.Animations.SelectMany(a => a.Timelines).GroupBy(t => t.GetType().Name)
			.OrderBy(g => g.Key, StringComparer.Ordinal).Select(g => g.Key.Replace("Timeline", "") + "=" + g.Count());
		var attTypes = d.Skins.SelectMany(s => s.Attachments).GroupBy(e => e.Attachment.GetType().Name)
			.OrderBy(g => g.Key, StringComparer.Ordinal).Select(g => g.Key.Replace("Attachment", "") + "=" + g.Count());
		return $"version={d.Version} bones={d.Bones.Count} slots={d.Slots.Count} ik={d.IkConstraints.Count} transform={d.TransformConstraints.Count} " +
			$"path={d.PathConstraints.Count} skins={d.Skins.Count} attachments={attachments} ({string.Join(" ", attTypes)}) events={d.Events.Count} " +
			$"animations={d.Animations.Count} timelines={timelines} frames={frames}\n    timelines by type: {string.Join(" ", byType)}";
	}

	static string Show (object v) {
		if (v is float[] fa) return "float[" + fa.Length + "]";
		if (v is float f) return f.ToString("R", CultureInfo.InvariantCulture);
		return v == null ? "null" : v.ToString();
	}

	static int Compare (string atlasPath, string a, string b, int maxDiffs) {
		var atlas = new Atlas(atlasPath, new NullTextures());
		LenientLoader la, lb;
		SkeletonData da = Load(a, atlas, out la), db = Load(b, atlas, out lb);
		Console.WriteLine($"A {Path.GetFileName(a)}: {Summary(da)}");
		Console.WriteLine($"B {Path.GetFileName(b)}: {Summary(db)}");
		if (la.Missing + lb.Missing > 0) Console.WriteLine($"  regions missing from the atlas (synthetic): A {la.Missing}, B {lb.Missing}");
		string ha = HashOf(da, a), hb = HashOf(db, b);
		Console.WriteLine($"  hash A {ha} B {hb} {(ha == hb ? "same" : "DIFFERENT")}");

		var x = new Dumper(); x.DumpSkeleton(da);
		var y = new Dumper(); y.DumpSkeleton(db);
		var ya = y.Rows.ToDictionary(r => r.Key, r => r.Value);
		var xa = x.Rows.ToDictionary(r => r.Key, r => r.Value);
		long values = 0, exact = 0, tolerated = 0; int diffs = 0; double worstAlpha = 0;
		var shown = new List<string>();
		foreach (var r in x.Rows) {
			object w;
			if (!ya.TryGetValue(r.Key, out w)) { diffs++; if (shown.Count < maxDiffs) shown.Add($"only in A: {r.Key} = {Show(r.Value)}"); continue; }
			bool alpha = r.Key.Contains("timelines[") && (w is float[]) && IsAlphaTimeline(r.Key, x.Rows, xa);
			if (r.Value is float[] fa && w is float[] fb) {
				values += fa.Length;
				if (fa.Length != fb.Length) { diffs++; if (shown.Count < maxDiffs) shown.Add($"{r.Key}: length {fa.Length} vs {fb.Length}"); continue; }
				int bad = 0; int firstBad = -1;
				for (int i = 0; i < fa.Length; i++) {
					if (BitConverter.SingleToInt32Bits(fa[i]) == BitConverter.SingleToInt32Bits(fb[i]) || fa[i] == fb[i]) { exact++; continue; }
					double d = Math.Abs((double)fa[i] - fb[i]);
					if (alpha && d <= 0.5 / 255 + 1e-6) { tolerated++; worstAlpha = Math.Max(worstAlpha, d); continue; }
					bad++; if (firstBad < 0) firstBad = i;
				}
				if (bad > 0) { diffs++; if (shown.Count < maxDiffs) shown.Add($"{r.Key}: {bad} of {fa.Length} floats differ, first [{firstBad}] {Show(fa[firstBad])} vs {Show(fb[firstBad])}"); }
				continue;
			}
			values++;
			if (r.Value is float f1 && w is float f2) {
				if (BitConverter.SingleToInt32Bits(f1) == BitConverter.SingleToInt32Bits(f2) || f1 == f2) { exact++; continue; }
			} else if (Equals(r.Value, w)) { exact++; continue; }
			diffs++; if (shown.Count < maxDiffs) shown.Add($"{r.Key}: {Show(r.Value)} vs {Show(w)}");
		}
		foreach (var r in y.Rows) if (!xa.ContainsKey(r.Key)) { diffs++; if (shown.Count < maxDiffs) shown.Add($"only in B: {r.Key} = {Show(r.Value)}"); }
		Console.WriteLine($"  fields compared: {x.Rows.Count} rows, {values} values: {exact} identical, {tolerated} within alpha quantization (worst {worstAlpha * 255:0.###}/255), {diffs} rows differ");
		foreach (string s in shown) Console.WriteLine("    " + s);
		Console.WriteLine(diffs == 0 ? "  RESULT: MATCH" : "  RESULT: DIFFERENT");
		return diffs == 0 ? 0 : 3;
	}

	// The rows of an AlphaTimeline: its ".type" row says so.
	static bool IsAlphaTimeline (string key, List<KeyValuePair<string, object>> rows, Dictionary<string, object> map) {
		int i = key.IndexOf(".timelines[", StringComparison.Ordinal);
		int j = key.IndexOf(']', i);
		object type;
		return map.TryGetValue(key.Substring(0, j + 1) + ".type", out type) && (string)type == "AlphaTimeline";
	}

	static int Time (string atlasPath, string file, int runs) {
		var atlas = new Atlas(atlasPath, new NullTextures());
		bool json = file.EndsWith(".json", StringComparison.OrdinalIgnoreCase);
		byte[] bytes = File.ReadAllBytes(file);
		var times = new List<double>(); var decodes = new List<double>(); long alloc = 0;
		for (int i = 0; i < runs + 2; i++) {
			GC.Collect(); GC.WaitForPendingFinalizers(); GC.Collect();
			long a0 = GC.GetAllocatedBytesForCurrentThread();
			var sw = Stopwatch.StartNew();
			SkeletonData d;
			if (json) {
				// spine-unity: TextAsset.text (UTF-8 -> string), then SkeletonJson.ReadSkeletonData(new StringReader(text)).
				string text = Encoding.UTF8.GetString(bytes);
				double dec = sw.Elapsed.TotalMilliseconds;
				d = new SkeletonJson(new LenientLoader(atlas)).ReadSkeletonData(new StringReader(text));
				if (i >= 2) decodes.Add(dec);
			} else {
				// spine-unity: SkeletonBinary.ReadSkeletonData(new MemoryStream(TextAsset.bytes)).
				d = new SkeletonBinary(new LenientLoader(atlas)).ReadSkeletonData(new MemoryStream(bytes));
			}
			sw.Stop();
			if (i >= 2) { times.Add(sw.Elapsed.TotalMilliseconds); alloc = GC.GetAllocatedBytesForCurrentThread() - a0; }
			GC.KeepAlive(d);
		}
		times.Sort();
		string extra = json ? $" (of which UTF-8 decode median {decodes.OrderBy(v => v).ElementAt(decodes.Count / 2):0.0} ms)" : "";
		Console.WriteLine($"{Path.GetFileName(file)}\t{bytes.Length}\tmin {times[0]:0.0} ms\tmedian {times[times.Count / 2]:0.0} ms\talloc {alloc / 1048576.0:0.0} MiB{extra}");
		return 0;
	}

	static int Main (string[] args) {
		try {
			if (args.Length >= 4 && args[0] == "compare-loose") { Dumper.Loose = true; args[0] = "compare"; }
			if (args.Length >= 4 && args[0] == "compare") return Compare(args[1], args[2], args[3], args.Length > 4 ? int.Parse(args[4]) : 20);
			if (args.Length >= 4 && args[0] == "time") return Time(args[1], args[2], int.Parse(args[3]));
		} catch (Exception e) {
			Console.WriteLine("ERROR: " + e);
			return 1;
		}
		Console.Error.WriteLine("usage: spine_verify compare|compare-loose <atlas> <a.json|a.skel> <b.json|b.skel> [maxDiffs=20]\n" +
			"       spine_verify time <atlas> <file.json|file.skel> <runs>\n" +
			"exit status: 0 match (or timing done), 3 the two differ, 1 error, 2 usage");
		return 2;
	}
}
