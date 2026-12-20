package underlying.rhythm;

import haxe.Int64;
import haxe.io.FPHelper;

@:publicFields
class NoteSOAComponent {
	var position:Float = 0.0;
	var duration:Float = 0.0;
	var index:Int = 0;
	var type:Int = 0;
	var lane:Int = 0;

	#if cpp
	var elem:Int = 0;
	var elemLimit:Int = 0;

	function new() {}

	inline function prepare(start:Int64, count:Int64, includeDuration:Bool = true):Int64 {
		return ChartSoaExtern.prepare(start, count, includeDuration);
	}

	function begin(got:Int64):Bool {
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

	function next():Void {
		if (elemLimit <= 0 || elem >= elemLimit) {
			position = 0.0;
			duration = 0.0;
			index = 0;
			type = 0;
			lane = 0;
			return;
		}
		var basePtr = ChartSoaExtern.viewNext3();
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
	#else
	function new() {}
	#end
}

#if cpp
@:include(".././/data/chart/include/chart_file.h")
@:unreflective @:keep
extern class ChartSoaExtern {
	@:native("chartSoaPrepare") static function prepare(start:Int64, count:Int64, includeDuration:Bool):Int64;
	@:native("chartSoaViewBegin") static function viewBegin():Bool;
	@:native("chartSoaViewNext3") static function viewNext3():cpp.Pointer<Float>;
}
#end
