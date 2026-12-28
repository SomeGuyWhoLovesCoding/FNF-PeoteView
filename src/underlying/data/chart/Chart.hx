package underlying.data.chart;

import sys.FileSystem;

@:publicFields
class Chart {
	static var header(default, null):Header;

	private static var destroyed(default, null):Bool = false;

	static function load(path:String) {
		destroyed = false;
		Sys.println('  [ Chart System ]  Parsing chart(s) from folder...');

		var preferredPath = '$path/chart.json';
		if (FileSystem.exists('$path/chart.fvc'))
			preferredPath = '$path/chart.fvc';
		var stamp = haxe.Timer.stamp();
		File.loadChart(preferredPath);
		Sys.println('  [ Chart System ]  Done! Took ${Tools.formatTime((haxe.Timer.stamp() - stamp) * 1000.0, true)} to load.');

		header = Tools.parseHeader(path);
	}

	static function destroy() {
		Sys.println('  [ Chart System ]  Destroying chart...');

		header = null;

		var stamp = haxe.Timer.stamp();
		File.destroyChart();
		destroyed = true;
		Sys.println('  [ Chart System ]  Done! Took ${Tools.formatTime((haxe.Timer.stamp() - stamp) * 1000.0, true)} to destroy.');
	}
}
