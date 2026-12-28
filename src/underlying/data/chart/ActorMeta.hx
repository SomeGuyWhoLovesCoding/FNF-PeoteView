package underlying.data.chart;

@:publicFields
@:structInit
class ActorMeta {
	var name:String;

	var player:Bool;

	var copy:Bool;

	var position:Array<Int>;

	var camOffset:Array<Int>;

	function toString() {
		return '{ name => $name, player => $player, copy => $copy }';
	}
}
