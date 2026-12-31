package underlying.data.chart;

import sys.FileSystem;

@:publicFields
class Chart {
	static var header(default, null):Header;

	private static var destroyed(default, null):Bool = false;

	static function load(path:String) {
		destroyed = false;
		Sys.println('  [ Chart System ]  Parsing chart(s) from folder...');

		var tfvcPath = '$path/chart.tfvc';
		var fvcPath = '$path/chart.fvc';
		var chartPath = FileSystem.exists(tfvcPath) ? tfvcPath : (FileSystem.exists(fvcPath) ? fvcPath : '$path/chart.json');
		var stamp = haxe.Timer.stamp();
		File.loadChart(chartPath);
		Sys.println('  [ Chart System ]  Done! Took ${Tools.formatTime((haxe.Timer.stamp() - stamp) * 1000.0, true)} to load.');

		header = Tools.parseHeader(path);
	}

	static function reloadHeader() {
		if (header == null)
			return;
		final dir = header.dir;
		if (dir == null || dir == "")
			return;
		try {
			header = Tools.parseHeader(dir);
		} catch (e:Dynamic) {}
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
