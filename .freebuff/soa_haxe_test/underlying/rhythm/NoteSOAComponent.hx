package underlying.rhythm;

import haxe.Int64;
import haxe.io.FPHelper;
import underlying.data.chart.MetaNote;

/**
 * Flat slab-command note block. One array only, no header.
 *
 * Command slots are quiet NaNs tagged by their top 16 bits. Bits 32..47 hold a
 * 16-bit duration mask for the next notes and bits 0..31 hold a signed delta:
 * LANEINC, TYPEINC, INDEXINC, DURMASK, plus ORDER for an inline fallback.
 * Every block starts at lane=0, type=0, index=0.
 *
 * Normal blocks are field slabs in first-appearance order, or sorted
 * lane/type/index order when that is needed to match equal-position ties.
 * Each slab starts with its changed field commands and then holds its
 * positions and durations for that lane/type/index combination, using raw
 * slots for short slabs or RANGE blocks for slabs of 8 or more notes. The
 * reader merges slabs by position and breaks ties by slab order.
 *
 * Bit k of a command's duration mask says whether note k after that command
 * has a duration slot. A DURMASK command refreshes the mask before a duration
 * that lies past those 16 notes. A fallback inline-ordered block carries an
 * ORDER marker when its slab keys are unique; repeated slab keys also select
 * inline order.
 *
 * Slabs with fewer than 8 notes keep one raw 64-bit position slot per note
 * and one raw duration slot when the mask bit is set. Longer slabs use RANGE
 * blocks of up to 128 notes; this encoder writes RANGE blocks with exact
 * double-key delta palettes plus byte-rANS range-coded symbols (the C++
 * reader also accepts a 1e-13 tick-delta position mode), and carries
 * positions and durations independently of LANEINC/TYPEINC/INDEXINC
 * overrides. Positions and durations are never sign-flipped, so all bits
 * stay exact.
 */
@:publicFields
class NoteSOAComponent {
	static var TAG_LANE:Int64 = Int64.make(0x7FF90000, 0);
	static var TAG_TYPE:Int64 = Int64.make(0x7FFA0000, 0);
	static var TAG_INDEX:Int64 = Int64.make(0x7FFB0000, 0);
	static var TAG_DURMASK:Int64 = Int64.make(0x7FFC0000, 0);
	static var TAG_ORDER:Int64 = Int64.make(0x7FFD0000, 0);
	static var TAG_RANGE:Int64 = Int64.make(0x7FFE0000, 0);

#if cpp
	var basePtr:cpp.Pointer<Float> = null;
#end
	var elem:Int = 0;
	var elemLimit:Int = 0;
	var curLane:Int = 0;
	var curType:Int = 0;
	var curIndex:Int = 0;
	var durMask:Int = 0;
	var durLeft:Int = 0;

	var position:Float = 0.0;
	var duration:Float = 0.0;
	var index:Int = 0;
	var type:Int = 0;
	var lane:Int = 0;

	function new() {}

	static inline function bits(v:Float):Int64 {
		return FPHelper.doubleToI64(v);
	}

	static inline function fromBits(b:Int64):Float {
		return FPHelper.i64ToDouble(b.low, b.high);
	}

	static inline function appendInc(out:Array<Float>, tag:Int64, target:Int, current:Int):Int {
		if (target == current)
			return current;
		out.push(fromBits(tag | Int64.make(0, target - current)));
		return target;
	}

	static inline function setMaskBit(out:Array<Float>, slot:Int, bit:Int):Void {
		out[slot] = fromBits(bits(out[slot]) | Int64.make(1 << bit, 0));
	}

	static inline function appendNoteElements(out:Array<Float>, pos:Float, dur:Float, includeDuration:Bool = true):Void {
		out.push(pos);
		var storedDur = (includeDuration && dur > 0.0) ? dur : 0.0;
		if (storedDur > 0.0)
			out.push(storedDur);
	}

	static function sameNoteBits(a:MetaNote, b:MetaNote):Bool {
		return bits(a.position) == bits(b.position)
			&& bits(a.duration) == bits(b.duration)
			&& a.index == b.index
			&& (a.type & 0xFFFFFF) == (b.type & 0xFFFFFF)
			&& (a.lane & 0xFF) == (b.lane & 0xFF);
	}

	static inline function putVarU64(out:Array<Int>, v:Int64):Void {
		var x = v;
		while (true) {
			var low = x.low & 0x7F;
			x = Int64.ushr(x, 7);
			if (x.high == 0 && x.low == 0) {
				out.push(low);
				break;
			}
			out.push(low | 0x80);
		}
	}

	static inline function putLE64(out:Array<Int>, v:Int64):Void {
		var x = v;
		for (i in 0...8) {
			out.push(x.low & 0xFF);
			x = Int64.ushr(x, 8);
		}
	}

	static inline function sortableKey(v:Float):Int64 {
		var b = bits(v);
		if (b.high < 0)
			return b ^ Int64.make(-1, -1);
		return b ^ Int64.make(-2147483648, 0);
	}

	static function encodeRangeChunk(pc:Array<Float>, dc:Array<Float>, out:Array<Float>):Bool {
		var L = pc.length;
		if (L == 0 || L > 128)
			return false;
		var keys:Array<Int64> = [];
		for (i in 0...L)
			keys.push(sortableKey(pc[i]));
		var deltas:Array<Int64> = [];
		var palVal:Array<Int64> = [];
		var palCount:Array<Int> = [];
		if (L >= 2) {
			for (i in 1...L) {
				var d = keys[i] - keys[i - 1];
				deltas.push(d);
				var found = -1;
				for (k in 0...palVal.length) {
					if (palVal[k] == d) {
						found = k;
						break;
					}
				}
				if (found < 0) {
					palVal.push(d);
					palCount.push(1);
				} else {
					palCount[found] = palCount[found] + 1;
				}
			}
			for (i in 1...palVal.length) {
				var v = palVal[i];
				var c = palCount[i];
				var j = i;
				while (j > 0 && palCount[j - 1] < c) {
					palVal[j] = palVal[j - 1];
					palCount[j] = palCount[j - 1];
					--j;
				}
				palVal[j] = v;
				palCount[j] = c;
			}
		}
		var bytes:Array<Int> = [];
		var flags = 0;
		var zero = Int64.make(0, 0);
		var hasDur = false;
		for (d in dc) {
			if (bits(d) != zero) {
				hasDur = true;
				break;
			}
		}
		if (hasDur) {
			flags |= 1;
			var bmBytes = (L + 7) >> 3;
			var bm = [for (i in 0...bmBytes) 0];
			for (i in 0...L)
				if (bits(dc[i]) != zero)
					bm[i >> 3] = bm[i >> 3] | (1 << (i & 7));
			for (b in bm)
				bytes.push(b & 0xFF);
			for (i in 0...L) {
				var db = bits(dc[i]);
				if (db != zero)
					putLE64(bytes, db);
			}
		}
		putLE64(bytes, keys[0]);
		if (L >= 2) {
			var K = palVal.length;
			bytes.push(K);
			for (v in palVal)
				putVarU64(bytes, v);
			if (K > 1) {
				for (c in palCount)
					bytes.push(c & 0xFF);
				var scaleBits = K <= 16 ? 6 : (K <= 64 ? 7 : 8);
				var M = 1 << scaleBits;
				var freq:Array<Int> = [];
				var cum:Array<Int> = [];
				var sum = 0;
				for (i in 0...K) {
					freq.push(1);
					cum.push(0);
					sum += palCount[i];
				}
				var rem = M - K;
				var used = 0;
				for (s in 0...K) {
					var add = Std.int((palCount[s] * rem) / sum);
					freq[s] += add;
					used += add;
				}
				var extra = rem - used;
				for (s in 0...K) {
					if (extra > 0) {
						freq[s]++;
						--extra;
					}
				}
				var acc = 0;
				for (s in 0...K) {
					cum[s] = acc;
					acc += freq[s];
				}
				var x = 1 << 23;
				var rev:Array<Int> = [];
				for (step in 0...(L - 1)) {
					var idx = L - 2 - step;
					var d = deltas[idx];
					var id = -1;
					for (s in 0...K) {
						if (palVal[s] == d) {
							id = s;
							break;
						}
					}
					var f = freq[id];
					var xMax = ((((1 << 23) >>> scaleBits) << 8) * f);
					while (x >= xMax) {
						rev.push(x & 0xFF);
						x = x >>> 8;
					}
					var q = Std.int(x / f);
					var r = x - q * f;
					x = (q << scaleBits) + r + cum[id];
				}
				bytes.push(x & 0xFF);
				bytes.push((x >>> 8) & 0xFF);
				bytes.push((x >>> 16) & 0xFF);
				bytes.push((x >>> 24) & 0xFF);
				var ri = rev.length;
				while (ri > 0) {
					--ri;
					bytes.push(rev[ri] & 0xFF);
				}
			}
		}
		var slots = (bytes.length + 7) >> 3;
		if (slots == 0 || slots > 255)
			return false;
		while (bytes.length < slots * 8)
			bytes.push(0);
		var meta = (L - 1) | (slots << 8) | (flags << 16);
		out.push(fromBits(TAG_RANGE | Int64.make(0, meta)));
		for (s in 0...slots) {
			var o = s * 8;
			var lo = (bytes[o] & 0xFF) | ((bytes[o + 1] & 0xFF) << 8)
				| ((bytes[o + 2] & 0xFF) << 16) | ((bytes[o + 3] & 0xFF) << 24);
			var hi = (bytes[o + 4] & 0xFF) | ((bytes[o + 5] & 0xFF) << 8)
				| ((bytes[o + 6] & 0xFF) << 16) | ((bytes[o + 7] & 0xFF) << 24);
			out.push(fromBits(Int64.make(hi, lo)));
		}
		return true;
	}

	static function encodeRangeSlab(list:Array<MetaNote>, includeDuration:Bool):Array<Float> {
		var out:Array<Float> = [];
		var at = 0;
		while (at < list.length) {
			var take = list.length - at;
			if (take > 128)
				take = 128;
			var pc:Array<Float> = [];
			var dc:Array<Float> = [];
			for (j in 0...take) {
				var q = list[at + j];
				pc.push(q.position);
				dc.push((includeDuration && q.duration > 0.0) ? q.duration : 0.0);
			}
			if (!encodeRangeChunk(pc, dc, out))
				return null;
			at += take;
		}
		return out;
	}

	static function rawSlabElems(list:Array<MetaNote>, fieldChanges:Int, includeDuration:Bool):Int {
		var elems = fieldChanges;
		var mu = fieldChanges > 0 ? 0 : 16;
		var mv = fieldChanges > 0;
		for (q in list) {
			var hd = includeDuration && q.duration > 0.0;
			if (hd && (!mv || mu >= 16)) {
				++elems;
				mv = true;
				mu = 0;
			}
			++elems;
			if (hd)
				++elems;
			if (mu < 16)
				++mu;
		}
		return elems;
	}

	static function encodeInline(notes:Array<MetaNote>, includeDuration:Bool, marker:Bool):Array<Float> {
		var out:Array<Float> = [];
		if (marker)
			out.push(fromBits(TAG_ORDER));
		var cl = 0, ct = 0, ci = 0;
		var maskSlot = -1;
		var maskUsed = 16;
		var i = 0;
		var n = notes.length;
		while (i < n) {
			var la = notes[i].lane & 0xFF;
			var ty = notes[i].type & 0xFFFFFF;
			var ix = notes[i].index;
			var j = i + 1;
			while (j < n && (notes[j].lane & 0xFF) == la
					&& (notes[j].type & 0xFFFFFF) == ty && notes[j].index == ix)
				++j;
			var run = notes.slice(i, j);
			var fieldChanges = (cl != la ? 1 : 0) + (ct != ty ? 1 : 0) + (ci != ix ? 1 : 0);
			var rawElems = rawSlabElems(run, fieldChanges, includeDuration);
			var rangeOut:Array<Float> = null;
			if (run.length >= 8) {
				rangeOut = encodeRangeSlab(run, includeDuration);
				if (rangeOut == null || fieldChanges + rangeOut.length >= rawElems)
					rangeOut = null;
			}
			if (rangeOut != null) {
				cl = appendInc(out, TAG_LANE, la, cl);
				ct = appendInc(out, TAG_TYPE, ty, ct);
				ci = appendInc(out, TAG_INDEX, ix, ci);
				for (v in rangeOut)
					out.push(v);
				maskSlot = -1;
				maskUsed = 16;
				i = j;
				continue;
			}
			var before = out.length;
			cl = appendInc(out, TAG_LANE, la, cl);
			ct = appendInc(out, TAG_TYPE, ty, ct);
			ci = appendInc(out, TAG_INDEX, ix, ci);
			if (out.length > before) {
				maskSlot = out.length - 1;
				maskUsed = 0;
			} else {
				maskSlot = -1;
				maskUsed = 16;
			}
			for (k in i...j) {
				var q = notes[k];
				var storedDur = (includeDuration && q.duration > 0.0) ? q.duration : 0.0;
				if (storedDur > 0.0 && (maskSlot < 0 || maskUsed >= 16)) {
					out.push(fromBits(TAG_DURMASK));
					maskSlot = out.length - 1;
					maskUsed = 0;
				}
				if (storedDur > 0.0)
					setMaskBit(out, maskSlot, maskUsed);
				appendNoteElements(out, q.position, q.duration, includeDuration);
				if (maskUsed < 16)
					++maskUsed;
			}
			i = j;
		}
		return out;
	}

	/**
	 * Haxe-side encoder for the legacy flat slab/RANGE format. Notes with the
	 * same lane/type/index form one slab in first-appearance order. If merging
	 * the sorted slabs cannot reproduce the original order, the exact inline
	 * order is emitted instead. Runtime prepare() uses the C++ STREAM encoder.
	 */
	static function encodeNotes(notes:Array<MetaNote>, includeDuration:Bool = true):Array<Float> {
		var n = notes.length;
		if (n == 0)
			return [];
		var slabs:Array<Array<MetaNote>> = [];
		var slabLane:Array<Int> = [];
		var slabType:Array<Int> = [];
		var slabIndex:Array<Int> = [];
		var origSlab:Array<Int> = [];
		var map = new Map<String, Int>();
		for (n0 in notes) {
			var la = n0.lane & 0xFF;
			var ty = n0.type & 0xFFFFFF;
			var ix = n0.index;
			var key = la + ":" + ty + ":" + ix;
			var s:Int;
			if (map.exists(key)) {
				s = map.get(key);
			} else {
				s = slabs.length;
				map.set(key, s);
				slabs.push([]);
				slabLane.push(la);
				slabType.push(ty);
				slabIndex.push(ix);
			}
			slabs[s].push(n0);
			origSlab.push(s);
		}
		var heapS:Array<Int> = [];
		var heapK:Array<Int> = [];
		function heapLess(a:Int, b:Int):Bool {
			var pa = slabs[heapS[a]][heapK[a]].position;
			var pb = slabs[heapS[b]][heapK[b]].position;
			if (pa < pb)
				return true;
			if (pb < pa)
				return false;
			return heapS[a] < heapS[b];
		}
		function heapSwap(a:Int, b:Int):Void {
			var ts = heapS[a];
			heapS[a] = heapS[b];
			heapS[b] = ts;
			var tk = heapK[a];
			heapK[a] = heapK[b];
			heapK[b] = tk;
		}
		function heapPush(s:Int, k:Int):Void {
			heapS.push(s);
			heapK.push(k);
			var i = heapS.length - 1;
			while (i > 0) {
				var p = (i - 1) >> 1;
				if (!heapLess(i, p))
					break;
				heapSwap(i, p);
				i = p;
			}
		}
		function heapDown(i:Int):Void {
			var len = heapS.length;
			while (true) {
				var l = i * 2 + 1;
				if (l >= len)
					break;
				var smallest = l;
				var r = l + 1;
				if (r < len && heapLess(r, l))
					smallest = r;
				if (!heapLess(smallest, i))
					break;
				heapSwap(i, smallest);
				i = smallest;
			}
		}
		var popS = 0;
		var popK = 0;
		function heapPop():Void {
			popS = heapS[0];
			popK = heapK[0];
			var lastS = heapS.pop();
			var lastK = heapK.pop();
			if (heapS.length > 0) {
				heapS[0] = lastS;
				heapK[0] = lastK;
				heapDown(0);
			}
		}
		function verifyOrder(order:Array<Int>):Bool {
			heapS = [];
			heapK = [];
			for (slot in 0...order.length)
				heapPush(slot, 0);
			for (want in 0...n) {
				if (heapS.length == 0)
					return false;
				heapPop();
				var slab = order[popS];
				if (!sameNoteBits(slabs[slab][popK], notes[want]))
					return false;
				var nk = popK + 1;
				if (nk < slabs[slab].length)
					heapPush(popS, nk);
			}
			return true;
		}
		var order:Array<Int> = [for (i in 0...slabs.length) i];
		var mergeOk = verifyOrder(order);
		if (!mergeOk && slabs.length > 1) {
			order.sort(function(a:Int, b:Int):Int {
				if (slabLane[a] != slabLane[b])
					return slabLane[a] < slabLane[b] ? -1 : 1;
				if (slabType[a] != slabType[b])
					return slabType[a] < slabType[b] ? -1 : 1;
				if (slabIndex[a] != slabIndex[b])
					return slabIndex[a] < slabIndex[b] ? -1 : 1;
				return 0;
			});
			mergeOk = verifyOrder(order);
		}
		if (mergeOk) {
			var out:Array<Float> = [];
			var cl = 0, ct = 0, ci = 0;
			for (slot in 0...order.length) {
				var s = order[slot];
				var fieldChanges = (cl != slabLane[s] ? 1 : 0) + (ct != slabType[s] ? 1 : 0)
					+ (ci != slabIndex[s] ? 1 : 0);
				var rawElems = rawSlabElems(slabs[s], fieldChanges, includeDuration);
				if (slabs[s].length >= 8) {
					var rangeOut = encodeRangeSlab(slabs[s], includeDuration);
					if (rangeOut != null && fieldChanges + rangeOut.length < rawElems) {
						cl = appendInc(out, TAG_LANE, slabLane[s], cl);
						ct = appendInc(out, TAG_TYPE, slabType[s], ct);
						ci = appendInc(out, TAG_INDEX, slabIndex[s], ci);
						for (v in rangeOut)
							out.push(v);
						continue;
					}
				}
				var before = out.length;
				cl = appendInc(out, TAG_LANE, slabLane[s], cl);
				ct = appendInc(out, TAG_TYPE, slabType[s], ct);
				ci = appendInc(out, TAG_INDEX, slabIndex[s], ci);
				var maskSlot = out.length > before ? out.length - 1 : -1;
				var maskUsed = out.length > before ? 0 : 16;
				for (n0 in slabs[s]) {
					var storedDur = (includeDuration && n0.duration > 0.0) ? n0.duration : 0.0;
					if (storedDur > 0.0 && (maskSlot < 0 || maskUsed >= 16)) {
						out.push(fromBits(TAG_DURMASK));
						maskSlot = out.length - 1;
						maskUsed = 0;
					}
					if (storedDur > 0.0)
						setMaskBit(out, maskSlot, maskUsed);
					appendNoteElements(out, n0.position, n0.duration, includeDuration);
					if (maskUsed < 16)
						++maskUsed;
				}
			}
			return out;
		}
		var repeatedRun = false;
		var seen:Array<Bool> = [for (i in 0...slabs.length) false];
		var last = -1;
		for (s in origSlab) {
			if (s != last) {
				if (seen[s]) {
					repeatedRun = true;
					break;
				}
				seen[s] = true;
				last = s;
			}
		}
		return encodeInline(notes, includeDuration, !repeatedRun);
	}

#if cpp
	inline function prepare(start:Int64, count:Int64, includeDuration:Bool = true):Int64 {
		return ChartSoaExtern.prepare(start, count, includeDuration);
	}

	inline function begin(got:Int64):Bool {
		if (got <= 0)
			return false;
		if (!ChartSoaExtern.viewBegin())
			return false;
		elemLimit = Int64.toInt(got);
		if (elemLimit <= 0)
			return false;
		elem = 0;
		return true;
	}

	inline function next():Void {
		if (elemLimit <= 0 || elem >= elemLimit) {
			position = 0.0;
			duration = 0.0;
			index = 0;
			type = 0;
			lane = 0;
			return;
		}
		basePtr = ChartSoaExtern.viewNext3();
		if (basePtr == null) {
			position = 0.0;
			duration = 0.0;
			index = 0;
			type = 0;
			lane = 0;
			return;
		}
		position = basePtr[0];
		duration = basePtr[1];
		var kind:Int64 = FPHelper.doubleToI64(basePtr[2]);
		var low:Int = kind.low;
		index = kind.high;
		type = (low >>> 8) & 0xFFFFFF;
		lane = low & 0xFF;
		++elem;
	}
#end
}

#if cpp
extern class ChartSoaExtern {
	@:native("chartSoaPrepare") static function prepare(start:Int64, count:Int64, includeDuration:Bool):Int64;
	@:native("chartSoaFlat") static function flatArr():cpp.Pointer<Float>;
	@:native("chartSoaElemCount") static function elemCount():Int64;
	@:native("chartSoaViewBegin") static function viewBegin():Bool;
	@:native("chartSoaViewNext") static function viewNext():Bool;
	@:native("chartSoaViewPos") static function viewPos():Float;
	@:native("chartSoaViewDur") static function viewDur():Float;
	@:native("chartSoaViewKind") static function viewKind():Int64;
	@:native("chartSoaViewNext3") static function viewNext3():cpp.Pointer<Float>;
	@:native("chartSoaViewPack") static function viewPack():cpp.Pointer<Float>;
	@:native("chartSoaViewPackedCount") static function packedCount():Int64;
}
#end
