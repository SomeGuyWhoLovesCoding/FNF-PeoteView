package underlying.rhythm;

import underlying.data.chart.MetaNote;

@:publicFields
class VirtualNote {
	var notesInOne:Int64;
	var initialAlpha:Float;
	var addedAlpha:Float;
	var ref:MetaNote;
	var renderPos:Float;
	var globalIndex:Int64;
	var onFreeStack:Bool = false;

	public function new(diff:Int, Sx:Int, Sy:Int) {}
}

@:publicFields
class VirtualSustain {
	var alpha:Float;
	var scale:Float;
	var speed:Float;
	var length:Int;
	var ref:VirtualNote;
	var w:Int;
	var r:Float;
	var onFreeStack:Bool = false;

	public function new(Sx:Int, Sy:Int, w:Int, h:Int) {}
}
