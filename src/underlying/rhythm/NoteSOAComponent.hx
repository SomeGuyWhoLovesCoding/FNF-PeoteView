package underlying.rhythm;

import haxe.Int64;
import haxe.io.FPHelper;
import underlying.data.chart.MetaNote;

/**
 * Flat command-stream note block. One array only, no header.
 *
 * Command slots are quiet NaNs tagged by their top 16 bits and carry a signed
 * 32-bit delta in their low 32 bits: LANEINC, TYPEINC, INDEXINC. Every block
 * starts at lane=0, type=0, index=0.
 *
 * A note position without a duration is one 64-bit floating point slot. With a
 * duration, the position slot has its first bit flipped to mark the duration and
 * the next slot is the 64-bit floating point duration. The duration slot's
 * first bit carries the original position sign when the position is negative.
 * Negative taps use a -0.0 duration carrier. Taps take one slot (8 bytes);
 * sustains take two (16 bytes).
 *
 * The native chart store builds the flat block in one vector; this component
 * reads it sequentially for NoteSpawner. The Haxe-side encoder builds the same
 * stream using raw sign-bit flips.
 */
@:publicFields
class NoteSOAComponent {
	static var SIGN_BIT:Int64 = Int64.make(0x80000000, 0);
	static var TAG_LANE:Int64 = Int64.make(0x7FF90000, 0);
	static var TAG_TYPE:Int64 = Int64.make(0x7FFA0000, 0);
	static var TAG_INDEX:Int64 = Int64.make(0x7FFB0000, 0);

#if cpp
	var basePtr:cpp.Pointer<Float> = null;
#end
	var elem:Int = 0;
	var curLane:Int = 0;
	var curType:Int = 0;
	var curIndex:Int = 0;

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

	static inline function isNegative(v:Float):Bool {
		return bits(v).high < 0;
	}

	static inline function flipFirstBit(v:Float):Float {
		return fromBits(bits(v) ^ SIGN_BIT);
	}

	/**
	 * Adds one note's position slot, and its duration slot when a duration
	 * exists. If there is a duration, the position slot's first bit is flipped
	 * and the duration is added as a second 64-bit float. If there is no
	 * duration, only the position slot is added.
	 */
	static inline function appendNoteElements(out:Array<Float>, pos:Float, dur:Float, includeDuration:Bool = true):Void {
		var storedDur = (includeDuration && dur > 0.0) ? dur : 0.0;
		var neg = isNegative(pos);
		if (neg || storedDur > 0.0) {
			out.push(neg ? pos : flipFirstBit(pos));
			out.push(neg ? flipFirstBit(storedDur) : storedDur);
		} else {
			out.push(pos);
		}
	}

	static inline function appendInc(out:Array<Float>, tag:Int64, target:Int, current:Int):Int {
		if (target == current)
			return current;
		out.push(fromBits(tag | Int64.make(0, target - current)));
		return target;
	}

	/**
	 * Haxe-side encoder for the flat command stream. Every block starts at
	 * lane=0, type=0, index=0 and emits only changed fields in lane, type,
	 * index order before each note's position/duration slots.
	 */
	static function encodeNotes(notes:Array<MetaNote>, includeDuration:Bool = true):Array<Float> {
		var out:Array<Float> = [];
		var cl = 0, ct = 0, ci = 0;
		for (n in notes) {
			cl = appendInc(out, TAG_LANE, n.lane & 0xFF, cl);
			ct = appendInc(out, TAG_TYPE, n.type & 0xFFFFFF, ct);
			ci = appendInc(out, TAG_INDEX, n.index, ci);
			appendNoteElements(out, n.position, n.duration, includeDuration);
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
		curLane = 0;
		curType = 0;
		curIndex = 0;
		return true;
	}

	inline function next():Void {
		while (true) {
			var ck:Int = untyped __cpp__('(int)noteSoaCmdKindAt({0}, (uint64_t)({1}))', basePtr, elem);
			if (ck == 0)
				break;
			var dv:Int = untyped __cpp__('(int)noteSoaCmdDeltaAt({0}, (uint64_t)({1}))', basePtr, elem);
			if (ck == 1)
				curLane = untyped __cpp__('noteSoaAdd32({0}, {1})', curLane, dv);
			else if (ck == 2)
				curType = untyped __cpp__('noteSoaAdd32({0}, {1})', curType, dv);
			else
				curIndex = untyped __cpp__('noteSoaAdd32({0}, {1})', curIndex, dv);
			++elem;
		}
		var rawPos:Float = untyped __cpp__('noteSoaElemDouble({0}, (uint64_t)({1}))', basePtr, elem);
		++elem;
		var hasDur = untyped __cpp__('noteSoaIsNeg({0})', rawPos);
		position = hasDur ? -rawPos : rawPos;
		duration = 0.0;
		if (hasDur) {
			var rawDur:Float = untyped __cpp__('noteSoaElemDouble({0}, (uint64_t)({1}))', basePtr, elem);
			++elem;
			var durNeg = untyped __cpp__('noteSoaIsNeg({0})', rawDur);
			if (durNeg) {
				position = -position;
				duration = -rawDur;
			} else {
				duration = rawDur;
			}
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
}
#end
