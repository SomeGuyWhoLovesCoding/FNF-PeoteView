package underlying.data.chart;

import sys.io.File;
import haxe.Json;
import sys.FileSystem;
import sys.io.FileOutput;
import sys.io.FileInput;

using StringTools;

@:publicFields
@:access(underlying.data.chart.MetaNote)
class ChartConverter {
	private static var multichartMode(default, null):Bool = false;
	private static var alreadywroteheader(default, null):Bool = false;
	private static var chart(default, null):FileOutput;
	private static var header(default, null):FileOutput;
	private static var fileContents(default, null):String = "";
	private static var multichartPath(default, null):String = "";
	private static var multichartCBINPath(default, null):String = "";
	private static var metaNotes(default, null):Array<MetaNote> = [];

	static function baseGame(path:String) {













	}

	private static function processChart(content:String, path:String) {










	}

	private static function writeHeaderString(path:String, song:Dynamic, stage:String, gfVersion:String, mania:Int) {

	}
}

@:publicFields
abstract VanillaChartNote(Array<Float>) from Array<Float> {
	var position(get, never):Float;
	var index(get, never):Int;
	var duration(get, never):Float;

	inline function get_position():Float {
		return this[0];
	}

	inline function get_index():Int {
		return Math.floor(this[1]);
	}

	inline function get_duration():Float {
		return this[2];
	}
}
