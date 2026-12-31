package underlying.data.chart;

import sys.io.File;
using StringTools;

@:publicFields
class HeaderActorText {
	var name:String;
	var role:String;
	var copy:Bool;
	var posX:String;
	var posY:String;
	var camX:String;
	var camY:String;

	function new(name:String = "dad", role:String = "enemy", copy:Bool = false, posX:String = "-700", posY:String = "300", camX:String = "0", camY:String = "45") {
		this.name = name;
		this.role = role;
		this.copy = copy;
		this.posX = posX;
		this.posY = posY;
		this.camX = camX;
		this.camY = camY;
	}
}

@:publicFields
class HeaderFile {
	function new() {}

	var title:String = "Untitled";
	var artist:String = "Unknown";
	var genres:String = "N/A";
	var speed:String = "1.0";
	var bpm:String = "120";
	var timeSignature:String = "4/4";
	var stage:String = "stage";
	var instrumental:String = "";
	var voices:String = "";
	var mania:String = "4";
	var difficulty:String = "4";
	var gameOverTheme:String = "vanilla";
	var gameOverBpm:String = "100";
	var actors:Array<HeaderActorText> = [];

	static function afterColon(line:String):String {
		final at = line.indexOf(":");
		if (at < 0)
			return "";
		return line.substr(at + 1).trim();
	}

	static function lineValue(lines:Array<String>, index:Int):String {
		if (index < 0 || index >= lines.length)
			return "";
		return afterColon(lines[index]);
	}

	static function pair(value:String, fallbackA:String, fallbackB:String):Array<String> {
		final parts = value.trim().split(" ");
		final out:Array<String> = [];
		for (part in parts)
			if (part != "")
				out.push(part);
		if (out.length < 2)
			return [fallbackA, fallbackB];
		return [out[0], out[1]];
	}

	static function load(path:String):HeaderFile {
		final doc = new HeaderFile();
		var content = "";
		try {
			content = File.getContent(path);
		} catch (e:Dynamic) {
			return doc;
		}
		final rawLines = content.split("\n");
		final lines:Array<String> = [];
		for (line in rawLines)
			lines.push(line.split("\r").join(""));
		if (lines.length == 0)
			return doc;

		doc.title = lineValue(lines, 0);
		doc.artist = lineValue(lines, 1);
		doc.genres = lineValue(lines, 2);
		doc.speed = lineValue(lines, 3);
		doc.bpm = lineValue(lines, 4);
		doc.timeSignature = lineValue(lines, 5);
		doc.stage = lineValue(lines, 6);
		doc.instrumental = lineValue(lines, 7);
		doc.voices = lineValue(lines, 8);
		doc.mania = lineValue(lines, 9);
		var diff = lineValue(lines, 10);
		if (diff.indexOf("#") == 0)
			diff = diff.substr(1).trim();
		doc.difficulty = diff;
		doc.gameOverTheme = lineValue(lines, 12);
		doc.gameOverBpm = lineValue(lines, 13);

		var i = 15;
		while (i < lines.length) {
			final actorLine = lines[i].trim();
			if (actorLine == "")
				break;
			final parts = actorLine.split(",");
			final actor = new HeaderActorText();
			actor.name = parts[0].trim();
			actor.role = parts.length > 1 ? parts[1].trim() : "enemy";
			actor.copy = parts.length > 2 && parts[2].trim() == "true";
			var posValue = "";
			var camValue = "";
			if (i + 1 < lines.length) {
				final pl = lines[i + 1].trim();
				if (pl.indexOf("pos ") == 0)
					posValue = pl.substr(4);
			}
			if (i + 2 < lines.length) {
				final cl = lines[i + 2].trim();
				if (cl.indexOf("cam ") == 0)
					camValue = cl.substr(4);
			}
			final pos = pair(posValue, "-700", "300");
			final cam = pair(camValue, "0", "45");
			actor.posX = pos[0];
			actor.posY = pos[1];
			actor.camX = cam[0];
			actor.camY = cam[1];
			doc.actors.push(actor);
			i += 3;
		}
		return doc;
	}

	function serialize():String {
		final lines:Array<String> = [
			'Title: $title',
			'Artist: $artist',
			'Genre: $genres',
			'Speed: $speed',
			'BPM: $bpm',
			'Time Signature: $timeSignature',
			'Stage: $stage',
			'Instrumental: $instrumental',
			'Voices: $voices',
			'Mania: $mania',
			'Difficulty: #$difficulty',
			'Game Over:',
			'Theme: $gameOverTheme',
			'BPM: $gameOverBpm',
			'Characters:'
		];
		for (actor in actors) {
			var a = '${actor.name}, ${actor.role}';
			if (actor.copy)
				a += ', true';
			lines.push(a);
			lines.push('pos ${actor.posX} ${actor.posY}');
			lines.push('cam ${actor.camX} ${actor.camY}');
		}
		return lines.join("\n");
	}
}
