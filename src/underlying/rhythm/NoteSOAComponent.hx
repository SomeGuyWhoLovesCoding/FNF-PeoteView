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
 * Each slab starts with its changed field commands and then holds every raw
 * position (and raw duration when its mask bit is set) for that
 * lane/type/index combination. The reader merges slabs by position and breaks
 * ties by slab order.
 *
 * Bit k of a command's duration mask says whether note k after that command
 * has a duration slot. A DURMASK command refreshes the mask before a duration
 * that lies past those 16 notes. A fallback inline-ordered block carries an
 * ORDER marker when its slab keys are unique; repeated slab keys also select
 * inline order.
 *
 * Every note has one raw 64-bit position slot. When its mask bit is set, one
 * raw 64-bit duration slot follows the position. Positions and durations are
 * never sign-flipped, so all bits stay exact.
 */
@:publicFields
class NoteSOAComponent {
	static var TAG_LANE:Int64 = Int64.make(0x7FF90000, 0);
	static var TAG_TYPE:Int64 = Int64.make(0x7FFA0000, 0);
	static var TAG_INDEX:Int64 = Int64.make(0x7FFB0000, 0);
	static var TAG_DURMASK:Int64 = Int64.make(0x7FFC0000, 0);
	static var TAG_ORDER:Int64 = Int64.make(0x7FFD0000, 0);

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

	static function encodeInline(notes:Array<MetaNote>, includeDuration:Bool, marker:Bool):Array<Float> {
		var out:Array<Float> = [];
		if (marker)
			out.push(fromBits(TAG_ORDER));
		var cl = 0, ct = 0, ci = 0;
		var maskSlot = -1;
		var maskUsed = 16;
		for (n in notes) {
			var before = out.length;
			cl = appendInc(out, TAG_LANE, n.lane & 0xFF, cl);
			ct = appendInc(out, TAG_TYPE, n.type & 0xFFFFFF, ct);
			ci = appendInc(out, TAG_INDEX, n.index, ci);
			if (out.length > before) {
				maskSlot = out.length - 1;
				maskUsed = 0;
			}
			var storedDur = (includeDuration && n.duration > 0.0) ? n.duration : 0.0;
			if (storedDur > 0.0 && (maskSlot < 0 || maskUsed >= 16)) {
				out.push(fromBits(TAG_DURMASK));
				maskSlot = out.length - 1;
				maskUsed = 0;
			}
			if (storedDur > 0.0)
				setMaskBit(out, maskSlot, maskUsed);
			appendNoteElements(out, n.position, n.duration, includeDuration);
			if (maskUsed < 16)
				++maskUsed;
		}
		return out;
	}

	/**
	 * Haxe-side encoder for the flat slab stream. Notes with the same
	 * lane/type/index form one slab in first-appearance order. If merging the
	 * sorted slabs cannot reproduce the original order, the exact inline
	 * order is emitted instead.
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
		basePtr = ChartSoaExtern.flatArr();
		if (basePtr == null)
			return false;
		elemLimit = Int64.toInt(ChartSoaExtern.elemCount());
		if (elemLimit <= 0)
			return false;
		return ChartSoaExtern.viewBegin();
	}

	inline function next():Void {
		if (!ChartSoaExtern.viewNext()) {
			position = 0.0;
			duration = 0.0;
			index = 0;
			type = 0;
			lane = 0;
			return;
		}
		position = ChartSoaExtern.viewPos();
		duration = ChartSoaExtern.viewDur();
		var kind:Int64 = ChartSoaExtern.viewKind();
		var low:Int = kind.low;
		index = kind.high;
		type = (low >>> 8) & 0xFFFFFF;
		lane = low & 0xFF;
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
}
#end
