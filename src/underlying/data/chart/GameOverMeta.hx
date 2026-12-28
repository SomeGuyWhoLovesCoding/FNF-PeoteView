package underlying.data.chart;

@:publicFields
@:structInit
class GameOverMeta {
	var theme:String;

	var bpm:Float;

	function toString() {
		return '{ theme => $theme, bpm => $bpm }';
	}
}
