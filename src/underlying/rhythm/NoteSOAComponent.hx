package underlying.rhythm;

import haxe.Int64;
import haxe.io.FPHelper;
import underlying.data.chart.MetaNote;

/**
 * Flat command-stream note block. One array only, no header.
 *
 * Command slots are quiet NaNs tagged by their top 16 bits. Bits 32..47 hold a
 * 16-bit duration mask for the next notes and bits 0..31 hold a signed delta:
 * LANEINC, TYPEINC, INDEXINC, DURMASK. Every block starts at lane=0, type=0,
 * index=0. A field command applies to the whole run of following notes until
 * the next command changes that field.
 *
 * Bit k of a command's duration mask says whether note k after that command
 * has a duration slot. Notes without a field change keep consuming the active
 * mask. A DURMASK command refreshes the mask before a duration that lies past
 * those 16 notes.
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

	/**
	 * Adds one note's raw position slot and, when a duration exists, its raw
	 * duration slot. The caller sets the matching duration-mask bit in the
	 * nearest control slot before calling this.
	 */
	static inline function appendNoteElements(out:Array<Float>, pos:Float, dur:Float, includeDuration:Bool = true):Void {
		out.push(pos);
		var storedDur = (includeDuration && dur > 0.0) ? dur : 0.0;
		if (storedDur > 0.0)
			out.push(storedDur);
	}

	/**
	 * Haxe-side encoder for the flat command stream. Every block starts at
	 * lane=0, type=0, index=0 and emits only changed fields in lane, type,
	 * index order before each run's notes. A changed field's last command
	 * carries the duration mask for the next up to 16 notes; if a duration is
	 * needed past an unchanged run, DURMASK refreshes the mask in one slot.
	 */
	static function encodeNotes(notes:Array<MetaNote>, includeDuration:Bool = true):Array<Float> {
		var out:Array<Float> = [];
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
		elem = 0;
		elemLimit = Int64.toInt(ChartSoaExtern.elemCount());
		if (elemLimit <= 0)
			return false;
		curLane = 0;
		curType = 0;
		curIndex = 0;
		durMask = 0;
		durLeft = 0;
		return true;
	}

	inline function next():Void {
		var gotPos = false;
		while (!gotPos && elem < elemLimit) {
			var ck:Int = untyped __cpp__('(int)noteSoaCmdKindAt({0}, (uint64_t)({1}))', basePtr, elem);
			if (ck == 4) {
				durMask = untyped __cpp__('(int)noteSoaCmdMaskAt({0}, (uint64_t)({1}))', basePtr, elem);
				durLeft = 16;
				++elem;
			} else if (ck == 1 || ck == 2 || ck == 3) {
				var dv:Int = untyped __cpp__('(int)noteSoaCmdDeltaAt({0}, (uint64_t)({1}))', basePtr, elem);
				if (ck == 1)
					curLane = untyped __cpp__('noteSoaAdd32({0}, {1})', curLane, dv);
				else if (ck == 2)
					curType = untyped __cpp__('noteSoaAdd32({0}, {1})', curType, dv);
				else
					curIndex = untyped __cpp__('noteSoaAdd32({0}, {1})', curIndex, dv);
				durMask = untyped __cpp__('(int)noteSoaCmdMaskAt({0}, (uint64_t)({1}))', basePtr, elem);
				durLeft = 16;
				++elem;
			} else {
				position = untyped __cpp__('noteSoaElemDouble({0}, (uint64_t)({1}))', basePtr, elem);
				++elem;
				gotPos = true;
			}
		}
		duration = 0.0;
		var hasDur = false;
		if (durLeft > 0) {
			hasDur = (durMask & 1) != 0;
			durMask >>= 1;
			--durLeft;
		}
		if (gotPos && hasDur && elem < elemLimit) {
			duration = untyped __cpp__('noteSoaElemDouble({0}, (uint64_t)({1}))', basePtr, elem);
			++elem;
		}
		index = curIndex;
		type = curType;
		lane = curLane;
	}
#end
}

#if cpp
extern class ChartSoaExtern {
	@:native("chartSoaPrepare") static function prepare(start:Int64, count:Int64, includeDuration:Bool):Int64;
	@:native("chartSoaFlat") static function flatArr():cpp.Pointer<Float>;
	@:native("chartSoaElemCount") static function elemCount():Int64;
}
#end
