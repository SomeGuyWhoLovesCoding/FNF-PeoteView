package gameplay;

using StringTools;

/**
	The chart editor's header window (F3).

	Shows the song header fields (title, artist, scroll speed, BPM, time
	signature, stage, instrumental, voices) and edits them live:
	  - Scroll Speed changes the editor's scroll speed at once.
	  - BPM and Time Signature change the conductor (and the editor grid) at once.
	  - Instrumental / Voices mark the audio as changed; closing the window
	    reloads the song audio inside the chart editor.
	Closing the window (ESC, ENTER, the close corner or a click outside) saves
	the header back to header.txt.
	@since Development
**/
@:publicFields
class EditorHeaderPopup extends EditorFormPopup {
	static final ROW_TITLE = 0;
	static final ROW_ARTIST = 1;
	static final ROW_SPEED = 2;
	static final ROW_BPM = 3;
	static final ROW_TS_NUM = 4;
	static final ROW_TS_DEN = 5;
	static final ROW_STAGE = 6;
	static final ROW_INST = 7;
	static final ROW_VOICES = 8;

	static final HINTS = "UP/DOWN select | LEFT/RIGHT or wheel adjust | type to edit | ENTER/ESC save & close";

	var dirty:Bool = false;
	var audioDirty:Bool = false;

	function new(parent:PlayFieldEditorMode) {
		super(parent, "CHART HEADER", [
			"Title",
			"Artist",
			"Scroll Speed",
			"BPM",
			"Time Signature (top)",
			"Time Signature (bottom)",
			"Stage",
			"Instrumental",
			"Voices"
		]);
		hintText = HINTS;
	}

	override function onOpen() {
		dirty = false;
		audioDirty = false;
		var h = Chart.header;
		if (h == null)
			return;
		setRowValue(ROW_TITLE, h.title != null ? h.title : "");
		setRowValue(ROW_ARTIST, h.artist != null ? h.artist : "");
		setRowValue(ROW_SPEED, formatFloat(h.speed));
		setRowValue(ROW_BPM, formatFloat(h.bpm));
		var ts = h.timeSig;
		setRowValue(ROW_TS_NUM, Std.string(ts != null && ts.length > 0 ? ts[0] : 4));
		setRowValue(ROW_TS_DEN, Std.string(ts != null && ts.length > 1 ? ts[1] : 4));
		setRowValue(ROW_STAGE, h.stage != null ? h.stage : "");
		setRowValue(ROW_INST, h.instDir != null ? h.instDir : "");
		var voicesDisplay:Array<String> = [];
		if (h.voicesDirs != null) {
			for (voice in h.voicesDirs) {
				if (voice == null || voice.trim() == "")
					continue;
				// Never show the instrumental as a voice track.
				if (h.instDir != null && voice.trim() == h.instDir.trim())
					continue;
				voicesDisplay.push(voice.trim());
			}
		}
		setRowValue(ROW_VOICES, voicesDisplay.join(", "));
		rowSelected = ROW_SPEED;
	}

	override function onClose() {
		if (!dirty)
			return;
		var h = Chart.header;
		if (h == null)
			return;
		if (h.dir != null && h.dir != "")
			Tools.saveHeader(h.dir, h);
		if (audioDirty)
			parent.reloadAudio();
		audioDirty = false;
		dirty = false;
		parent.updateReadout();
	}

	override function isTextRow(i:Int):Bool {
		return i == ROW_TITLE || i == ROW_ARTIST || i == ROW_STAGE || i == ROW_INST || i == ROW_VOICES;
	}

	override function isNumericRow(i:Int):Bool {
		return i == ROW_SPEED || i == ROW_BPM || i == ROW_TS_NUM || i == ROW_TS_DEN;
	}

	override function adjustRow(i:Int, dir:Int, big:Bool) {
		var h = Chart.header;
		if (h == null)
			return;
		switch (i) {
			case ROW_SPEED:
				var step = big ? 0.5 : 0.05;
				var v = roundTo(Math.max(0.05, Math.min(20.0, h.speed + dir * step)), 3);
				h.speed = v;
				setRowValue(ROW_SPEED, formatFloat(v));
				dirty = true;
				parent.applyEditorScrollSpeed();
			case ROW_BPM:
				var step = big ? 10.0 : 1.0;
				var v = roundTo(Math.max(1.0, Math.min(1000.0, h.bpm + dir * step)), 3);
				h.bpm = v;
				setRowValue(ROW_BPM, formatFloat(v));
				dirty = true;
				parent.refreshConductor();
			case ROW_TS_NUM:
				if (h.timeSig == null)
					h.timeSig = [4, 4];
				var n = Std.int(Math.max(1, Math.min(32, h.timeSig[0] + dir)));
				h.timeSig[0] = n;
				setRowValue(ROW_TS_NUM, Std.string(n));
				dirty = true;
				parent.refreshConductor();
			case ROW_TS_DEN:
				if (h.timeSig == null)
					h.timeSig = [4, 4];
				var d = Std.int(Math.max(1, Math.min(32, h.timeSig[1] + dir)));
				h.timeSig[1] = d;
				setRowValue(ROW_TS_DEN, Std.string(d));
				dirty = true;
				parent.refreshConductor();
			default:
		}
		Main.current.playScrollSound();
		parent.updateReadout();
	}

	override function onRowTextChanged(i:Int, text:String) {
		var h = Chart.header;
		if (h == null)
			return;
		switch (i) {
			case ROW_TITLE:
				h.title = text;
			case ROW_ARTIST:
				h.artist = text;
			case ROW_STAGE:
				h.stage = text;
			case ROW_INST:
				h.instDir = text;
				audioDirty = true;
			case ROW_VOICES:
				h.voicesDirs = parseVoices(text);
				audioDirty = true;
			default:
				return;
		}
		dirty = true;
	}

	static function parseVoices(text:String):Array<String> {
		var result:Array<String> = [];
		if (text == null)
			return result;
		var instDir = Chart.header != null && Chart.header.instDir != null ? Chart.header.instDir.trim() : "";
		for (part in text.split(",")) {
			var p = part.trim();
			if (p == "")
				continue;
			if (instDir != "" && p == instDir)
				continue;
			result.push(p);
		}
		return result;
	}

	static function roundTo(v:Float, places:Int):Float {
		var m = Math.pow(10, places);
		return Math.round(v * m) / m;
	}

	static function formatFloat(v:Float):String {
		if (v != v)
			return "0";
		var rounded = roundTo(v, 4);
		if (rounded == Math.floor(rounded))
			return Std.string(Std.int(rounded));
		return Std.string(rounded);
	}
}
