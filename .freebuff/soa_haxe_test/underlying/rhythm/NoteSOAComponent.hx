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
 * blocks of up to 256 notes when the current slice has at least 1024 notes,
 * and up to 128 notes otherwise; this encoder writes RANGE blocks with exact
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

	static inline function rangeChunkForSlice(sliceNotes:Int):Int {
		return sliceNotes >= 1024 ? 256 : 128;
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

	static function encodeRangeChunk(list:Array<MetaNote>, base:Int, L:Int,
			includeDuration:Bool, out:Array<Float>):Bool {
		if (L == 0 || L > 256)
			return false;
		var key0 = Int64.make(0, 0);
		var palVal:Array<Int64> = [];
		var palCount:Array<Int> = [];
		var deltaIds:Array<Int> = [];
		if (L == 1) {
			key0 = sortableKey(list[base].position);
		} else {
			var prevKey = sortableKey(list[base].position);
			key0 = prevKey;
			var k1 = sortableKey(list[base + 1].position);
			var firstD = k1 - prevKey;
			prevKey = k1;
			palVal.push(firstD);
			palCount.push(1);
			deltaIds.push(0);
			var tab:Array<Int> = null;
			var tabMask = 255;
			var i = 2;
			while (i < L) {
				var k = sortableKey(list[base + i].position);
				var d = k - prevKey;
				prevKey = k;
				if (tab == null && d == firstD) {
					palCount[0] = palCount[0] + 1;
					deltaIds.push(0);
					++i;
					continue;
				}
				if (tab == null) {
					var tabCap = L > 128 ? 512 : 256;
					tabMask = tabCap - 1;
					tab = [for (_ in 0...tabCap) 0];
					var h0 = (firstD.low ^ firstD.high) & tabMask;
					tab[h0] = 1;
				}
				var h = (d.low ^ d.high) & tabMask;
				var id = -1;
				while (true) {
					var t = tab[h];
					if (t == 0) {
						id = palVal.length;
						palVal.push(d);
						palCount.push(1);
						tab[h] = id + 1;
						break;
					}
					if (palVal[t - 1] == d) {
						id = t - 1;
						palCount[id] = palCount[id] + 1;
						break;
					}
					h = (h + 1) & tabMask;
				}
				deltaIds.push(id);
				++i;
			}
		}
		var bytes:Array<Int> = [];
		var flags = 0;
		var hasDur = false;
		if (includeDuration) {
			for (i in 0...L) {
				if (list[base + i].duration > 0.0) {
					hasDur = true;
					break;
				}
			}
		}
		if (hasDur) {
			flags |= 1;
			var bmBytes = (L + 7) >> 3;
			for (i in 0...bmBytes)
				bytes.push(0);
			for (i in 0...L) {
				if (list[base + i].duration > 0.0)
					bytes[i >> 3] = bytes[i >> 3] | (1 << (i & 7));
			}
			for (i in 0...L) {
				var q = list[base + i];
				if (q.duration > 0.0)
					putLE64(bytes, bits(q.duration));
			}
		}
		putLE64(bytes, key0);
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
				var freq = [for (i in 0...K) 1];
				var cum = [for (i in 0...K) 0];
				var sum = L - 1;
				var rem = M - K;
				var invSum = 1.0 / sum;
				var used = 0;
				for (s in 0...K) {
					var num = palCount[s] * rem;
					var add = Std.int(num * invSum);
					if (add * sum > num)
						--add;
					else if ((add + 1) * sum <= num)
						++add;
					freq[s] = freq[s] + add;
					used += add;
				}
				var extra = rem - used;
				var s = 0;
				while (extra > 0 && s < K) {
					freq[s] = freq[s] + 1;
					--extra;
					++s;
				}
				var acc = 0;
				var invFreq = [for (i in 0...K) 0.0];
				for (s in 0...K) {
					cum[s] = acc;
					acc += freq[s];
					invFreq[s] = 1.0 / freq[s];
				}
				var x = 1 << 23;
				var rev:Array<Int> = [];
				var idx = L - 2;
				while (idx >= 0) {
					var id = deltaIds[idx];
					var f = freq[id];
					var xMax = ((((1 << 23) >>> scaleBits) << 8) * f);
					while (x >= xMax) {
						rev.push(x & 0xFF);
						x = x >>> 8;
					}
					var q = Std.int(x * invFreq[id]);
					var r = x - q * f;
					if (r < 0) {
						--q;
						r += f;
					} else if (r >= f) {
						++q;
						r -= f;
					}
					x = (q << scaleBits) + r + cum[id];
					--idx;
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
		if (slots == 0 || slots > 65535)
			return false;
		var padded = slots * 8;
		while (bytes.length < padded)
			bytes.push(0);
		var meta = (L - 1) | ((slots & 0xFF) << 8) | (flags << 16) | ((slots >>> 8) << 24);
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

	static function encodeRangeSlabRange(list:Array<MetaNote>, start:Int, end:Int,
			includeDuration:Bool, chunkLimit:Int = -1):Array<Float> {
		if (chunkLimit <= 0)
			chunkLimit = rangeChunkForSlice(list.length);
		var out:Array<Float> = [];
		var at = start;
		while (at < end) {
			var take = end - at;
			if (take > chunkLimit)
				take = chunkLimit;
			if (!encodeRangeChunk(list, at, take, includeDuration, out))
				return null;
			at += take;
		}
		return out;
	}

	static function encodeRangeSlab(list:Array<MetaNote>, includeDuration:Bool,
			chunkLimit:Int = -1):Array<Float> {
		if (chunkLimit <= 0)
			chunkLimit = rangeChunkForSlice(list.length);
		return encodeRangeSlabRange(list, 0, list.length, includeDuration, chunkLimit);
	}

	static function rawSlabElemsRange(list:Array<MetaNote>, start:Int, end:Int,
			fieldChanges:Int, includeDuration:Bool):Int {
		var elems = fieldChanges;
		var mu = fieldChanges > 0 ? 0 : 16;
		var mv = fieldChanges > 0;
		for (i in start...end) {
			var q = list[i];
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

	static function rawSlabElems(list:Array<MetaNote>, fieldChanges:Int, includeDuration:Bool):Int {
		return rawSlabElemsRange(list, 0, list.length, fieldChanges, includeDuration);
	}

	static function encodeInline(notes:Array<MetaNote>, includeDuration:Bool, marker:Bool):Array<Float> {
		var out:Array<Float> = [];
		var chunkLimit = rangeChunkForSlice(notes.length);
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
			var fieldChanges = (cl != la ? 1 : 0) + (ct != ty ? 1 : 0) + (ci != ix ? 1 : 0);
			var rawElems = rawSlabElemsRange(notes, i, j, fieldChanges, includeDuration);
			var rangeOut:Array<Float> = null;
			if (j - i >= 8) {
				rangeOut = encodeRangeSlabRange(notes, i, j, includeDuration, chunkLimit);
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
	 * Haxe-side encoder for the flat slab stream. Notes with the same
	 * lane/type/index form one slab in first-appearance order. If merging the
	 * sorted slabs cannot reproduce the original order, the exact inline
	 * order is emitted instead.
	 */
	static function verifyOrder(slabs:Array<Array<MetaNote>>, notes:Array<MetaNote>, order:Array<Int>,
			origSlab:Array<Int>):Bool {
		var n = notes.length;
		var sCount = order.length;
		if (sCount == 1) {
			var a = slabs[order[0]];
			if (a.length != n)
				return false;
			for (i in 0...n) {
				if (!sameNoteBits(a[i], notes[i]))
					return false;
			}
			return true;
		}
		var rank = [for (_ in 0...slabs.length) 0];
		for (slot in 0...sCount)
			rank[order[slot]] = slot;
		var mono = true;
		for (i in 1...n) {
			var p = notes[i].position;
			var pp = notes[i - 1].position;
			if (!(p >= pp)) {
				mono = false;
				break;
			}
			if (p == pp && rank[origSlab[i]] < rank[origSlab[i - 1]])
				return false;
		}
		if (mono)
			return true;
		if (sCount <= 16) {
			var cur = [for (_ in 0...sCount) 0];
			for (want in 0...n) {
				var best = -1;
				var bestPos = 0.0;
				for (slot in 0...sCount) {
					var k = cur[slot];
					var a = slabs[order[slot]];
					if (k >= a.length)
						continue;
					var p = a[k].position;
					if (best < 0 || p < bestPos) {
						best = slot;
						bestPos = p;
					}
				}
				if (best < 0)
					return false;
				var a = slabs[order[best]];
				var k = cur[best];
				if (!sameNoteBits(a[k], notes[want]))
					return false;
				cur[best] = k + 1;
			}
			return true;
		}
		var hs = [for (i in 0...sCount) i];
		var cur = [for (_ in 0...sCount) 0];
		var start = (sCount >> 1) - 1;
		while (start >= 0) {
			var i = start;
			while (true) {
				var l = i * 2 + 1;
				if (l >= sCount)
					break;
				var r = l + 1;
				var smallest = l;
				var sa = hs[l];
				var pa = slabs[order[sa]][cur[sa]].position;
				if (r < sCount) {
					var sb = hs[r];
					var pb = slabs[order[sb]][cur[sb]].position;
					if (pb < pa || (pb == pa && sb < sa))
						smallest = r;
				}
				var sm = hs[smallest];
				var psm = slabs[order[sm]][cur[sm]].position;
				var si = hs[i];
				var psi = slabs[order[si]][cur[si]].position;
				if (!(psm < psi || (psm == psi && sm < si)))
					break;
				hs[smallest] = si;
				hs[i] = sm;
				i = smallest;
			}
			--start;
		}
		var hlen = sCount;
		for (want in 0...n) {
			var top = hs[0];
			var a = slabs[order[top]];
			var k = cur[top];
			if (!sameNoteBits(a[k], notes[want]))
				return false;
			++k;
			cur[top] = k;
			if (k >= a.length) {
				--hlen;
				if (hlen == 0)
					return want == n - 1;
				hs[0] = hs[hlen];
			}
			var i = 0;
			while (true) {
				var l = i * 2 + 1;
				if (l >= hlen)
					break;
				var r = l + 1;
				var smallest = l;
				var sa = hs[l];
				var pa = slabs[order[sa]][cur[sa]].position;
				if (r < hlen) {
					var sb = hs[r];
					var pb = slabs[order[sb]][cur[sb]].position;
					if (pb < pa || (pb == pa && sb < sa))
						smallest = r;
				}
				var sm = hs[smallest];
				var psm = slabs[order[sm]][cur[sm]].position;
				var si = hs[i];
				var psi = slabs[order[si]][cur[si]].position;
				if (!(psm < psi || (psm == psi && sm < si)))
					break;
				hs[smallest] = si;
				hs[i] = sm;
				i = smallest;
			}
		}
		return true;
	}

	static function encodeNotes(notes:Array<MetaNote>, includeDuration:Bool = true):Array<Float> {
		var n = notes.length;
		if (n == 0)
			return [];
		var chunkLimit = rangeChunkForSlice(n);
		var slabs:Array<Array<MetaNote>> = [];
		var slabLane:Array<Int> = [];
		var slabType:Array<Int> = [];
		var slabIndex:Array<Int> = [];
		var origSlab:Array<Int> = [];
		var slabCap = 16;
		var mapLane:Array<Int> = [];
		var mapType:Array<Int> = [];
		var mapIdx:Array<Int> = [];
		var mapSlab:Array<Int> = [];
		for (_ in 0...slabCap) {
			mapLane.push(0);
			mapType.push(0);
			mapIdx.push(0);
			mapSlab.push(-1);
		}
		for (n0 in notes) {
			var la = n0.lane & 0xFF;
			var ty = n0.type & 0xFFFFFF;
			var ix = n0.index;
			var mask = slabCap - 1;
			var h = ((ix * 73856093) ^ (ty * 19349663) ^ (la * 83492791)) & mask;
			var s = -1;
			while (true) {
				var ms = mapSlab[h];
				if (ms < 0)
					break;
				if (mapLane[h] == la && mapType[h] == ty && mapIdx[h] == ix) {
					s = ms;
					break;
				}
				h = (h + 1) & mask;
			}
			if (s < 0) {
				if (slabs.length * 2 >= slabCap) {
					var oldCap = slabCap;
					slabCap <<= 1;
					var nLane:Array<Int> = [];
					var nType:Array<Int> = [];
					var nIdx:Array<Int> = [];
					var nSlab:Array<Int> = [];
					for (_ in 0...slabCap) {
						nLane.push(0);
						nType.push(0);
						nIdx.push(0);
						nSlab.push(-1);
					}
					var nmask = slabCap - 1;
					for (old in 0...oldCap) {
						var oldS = mapSlab[old];
						if (oldS >= 0) {
							var nla = mapLane[old];
							var nty = mapType[old];
							var nix = mapIdx[old];
							var nh = ((nix * 73856093) ^ (nty * 19349663) ^ (nla * 83492791)) & nmask;
							while (nSlab[nh] >= 0)
								nh = (nh + 1) & nmask;
							nLane[nh] = nla;
							nType[nh] = nty;
							nIdx[nh] = nix;
							nSlab[nh] = oldS;
						}
					}
					mapLane = nLane;
					mapType = nType;
					mapIdx = nIdx;
					mapSlab = nSlab;
					mask = nmask;
					h = ((ix * 73856093) ^ (ty * 19349663) ^ (la * 83492791)) & mask;
					while (mapSlab[h] >= 0)
						h = (h + 1) & mask;
				}
				s = slabs.length;
				slabs.push([]);
				slabLane.push(la);
				slabType.push(ty);
				slabIndex.push(ix);
				mapLane[h] = la;
				mapType[h] = ty;
				mapIdx[h] = ix;
				mapSlab[h] = s;
			}
			slabs[s].push(n0);
			origSlab.push(s);
		}
		var order:Array<Int> = [for (i in 0...slabs.length) i];
		var mergeOk = verifyOrder(slabs, notes, order, origSlab);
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
			mergeOk = verifyOrder(slabs, notes, order, origSlab);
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
					var rangeOut = encodeRangeSlab(slabs[s], includeDuration, chunkLimit);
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
		basePtr = ChartSoaExtern.viewPack();
		if (basePtr == null)
			return false;
		elemLimit = Int64.toInt(ChartSoaExtern.packedCount());
		if (elemLimit <= 0 || elemLimit != Int64.toInt(got))
			return false;
		elem = 0;
		return true;
	}

	inline function next():Void {
		if (basePtr == null || elem >= elemLimit) {
			position = 0.0;
			duration = 0.0;
			index = 0;
			type = 0;
			lane = 0;
			return;
		}
		var o = elem * 3;
		position = basePtr[o];
		duration = basePtr[o + 1];
		var kind:Int64 = FPHelper.doubleToI64(basePtr[o + 2]);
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
	@:native("chartSoaViewPack") static function viewPack():cpp.Pointer<Float>;
	@:native("chartSoaViewPackedCount") static function packedCount():Int64;
}
#end
