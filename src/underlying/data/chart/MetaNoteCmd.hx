package underlying.data.chart;

@:publicFields
class MetaNoteCmd {
	var position:Float;
	var renderPosition:Float;
	var duration:Float;
	var kind:Int64;
	var index:Int;
	var type:Int;
	var lane:Int;

	inline function new() {
		position = 0;
		renderPosition = 0;
		duration = 0;
		kind = 0;
		index = 0;
		type = 0;
		lane = 0;
	}

	inline function setFields(pos:Float, dur:Float, k:Int64) {
		position = pos;
		renderPosition = pos;
		kind = k;
		index = File.kindIndex(k);
		type = File.kindType(k);
		lane = File.kindLane(k);
		duration = dur;
	}
}
