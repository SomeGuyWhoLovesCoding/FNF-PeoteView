package underlying.rhythm;

import haxe.Int64;
import underlying.data.chart.File.ChartSoaExtern;

/**
 * Thin bridge to the native packed note window.
 * prepare() selects [start, start+count); pack() returns one flat native
 * buffer of [pos, dur, kindBits] triples for that range.
 */
@:publicFields
class NoteSOAComponent {
#if cpp
	function new() {}

	inline function prepare(start:Int64, count:Int64, includeDuration:Bool = true):Int64 {
		return ChartSoaExtern.prepare(start, count, includeDuration);
	}

	inline function pack():cpp.Pointer<Float> {
		return ChartSoaExtern.viewPack();
	}
#else
	function new() {}
#end
}
