package gameplay;

using StringTools;

/**
	The chart editor's event window (F4).

	Lets you place BPM Change / Time Signature / Change Scroll Speed events at
	the snapped playhead and remove events near it. Events are written to
	eventList.json and the EventSystem is reloaded so the new tempo applies to
	the conductor (and the editor grid) right away.
	@since Development
**/
@:publicFields
class EditorEventPopup extends EditorFormPopup {
	static final ROW_TYPE = 0;
	static final ROW_VALUE1 = 1;
	static final ROW_VALUE2 = 2;
	static final ROW_ADD = 3;
	static final ROW_REMOVE = 4;

	static var EVENT_TYPES:Array<String> = [
		"BPM Change",
		"Time Signature",
		"Change Scroll Speed",
		"Camera Zoom",
		"Add Camera Zoom",
		"Screen Shake"
	];

	static final HINTS = "UP/DOWN select | LEFT/RIGHT cycle/adjust | click row to add/remove | ESC close";

	var eventTypeIndex:Int = 0;

	function new(parent:PlayFieldEditorMode) {
		super(parent, "CHART EVENTS", [
			"Event Type",
			"Value 1",
			"Value 2",
			"Add Event at Playhead",
			"Remove Events at Playhead"
		]);
		hintText = HINTS;
		// Floating: no dim backdrop, stays open when you click elsewhere.
		floating = true;
	}

	override function onOpen() {
		rowSelected = ROW_TYPE;
		setRowValue(ROW_TYPE, EVENT_TYPES[eventTypeIndex]);
		fillDefaultValues();
	}

	override function isTextRow(i:Int):Bool {
		return i == ROW_VALUE1 || i == ROW_VALUE2;
	}

	override function isCycleRow(i:Int):Bool {
		return i == ROW_TYPE;
	}

	override function isActionRow(i:Int):Bool {
		return i == ROW_ADD || i == ROW_REMOVE;
	}

	override function cycleRow(i:Int, dir:Int) {
		if (i != ROW_TYPE)
			return;
		var count = EVENT_TYPES.length;
		eventTypeIndex = (eventTypeIndex + dir + count) % count;
		setRowValue(ROW_TYPE, EVENT_TYPES[eventTypeIndex]);
		fillDefaultValues();
		Main.current.playScrollSound();
	}

	function fillDefaultValues() {
		switch (EVENT_TYPES[eventTypeIndex]) {
			case "BPM Change":
				setRowValue(ROW_VALUE1, formatFloat(Chart.header != null ? Chart.header.bpm : 100));
				setRowValue(ROW_VALUE2, "");
			case "Time Signature":
				var ts = Chart.header != null && Chart.header.timeSig != null ? Chart.header.timeSig : [4, 4];
				setRowValue(ROW_VALUE1, '${ts[0]}/${ts[1]}');
				setRowValue(ROW_VALUE2, "");
			case "Change Scroll Speed":
				setRowValue(ROW_VALUE1, formatFloat(parent.field.scrollSpeed));
				setRowValue(ROW_VALUE2, "");
			case "Camera Zoom" | "Add Camera Zoom":
				setRowValue(ROW_VALUE1, "0.015");
				setRowValue(ROW_VALUE2, "0.003");
			case "Screen Shake":
				setRowValue(ROW_VALUE1, "0, 0.05");
				setRowValue(ROW_VALUE2, "0.5, 0.03");
			default:
				setRowValue(ROW_VALUE1, "");
				setRowValue(ROW_VALUE2, "");
		}
	}

	override function onRowActivated(i:Int):Bool {
		if (i == ROW_ADD)
			addEvent();
		else if (i == ROW_REMOVE)
			removeNearPlayhead();
		return false;
	}

	function addEvent() {
		addEventAtTime(parent.smoothPosition);
	}

	/** Adds the event set in this window at `rawTimeMs`. Returns true on success. */
	function addEventAtTime(rawTimeMs:Float):Bool {
		var si = parent.strumlineInput;
		if (si == null)
			return false;
		if (getRowValue(ROW_VALUE1).trim() == "")
			fillDefaultValues();
		var name = EVENT_TYPES[eventTypeIndex];
		var v1 = getRowValue(ROW_VALUE1).trim();
		var v2 = getRowValue(ROW_VALUE2).trim();
		if (name == "BPM Change") {
			var bpm = Std.parseFloat(v1);
			if (Math.isNaN(bpm) || bpm <= 0)
				return false;
			v1 = formatFloat(bpm);
		} else if (name == "Time Signature") {
			var parsed = parseTimeSig(v1);
			if (parsed == null)
				return false;
			v1 = '${parsed[0]}/${parsed[1]}';
		} else if (name == "Change Scroll Speed") {
			var sp = Std.parseFloat(v1);
			if (Math.isNaN(sp) || sp <= 0)
				return false;
			v1 = formatFloat(sp);
		} else if (name == "Camera Zoom" || name == "Add Camera Zoom") {
			if (Math.isNaN(Std.parseFloat(v1)))
				return false;
		} else if (name == "Screen Shake") {
			if (v1.split(",").length < 2 || v2.split(",").length < 2)
				return false;
		}
		var timeMs = si.snapTime(rawTimeMs);
		si.addEventWith(name, v1, v2, timeMs);
		parent.field.reloadEventSystem();
		Main.current.playScrollSound();
		return true;
	}

	function removeNearPlayhead() {
		var si = parent.strumlineInput;
		if (si == null)
			return;
		var timeMs = si.snapTime(parent.smoothPosition);
		if (si.removeEventNear(timeMs)) {
			parent.field.reloadEventSystem();
			Main.current.playScrollSound();
		}
	}

	static function parseTimeSig(text:String):Array<Int> {
		if (text == null)
			return null;
		var parts = text.trim().split("/");
		if (parts.length != 2)
			return null;
		var n = Std.parseInt(parts[0].trim());
		var d = Std.parseInt(parts[1].trim());
		if (n == null || d == null || n <= 0 || d <= 0)
			return null;
		return [n, d];
	}

	static function formatFloat(v:Float):String {
		if (v != v)
			return "0";
		var rounded = Math.round(v * 10000) / 10000;
		if (rounded == Math.floor(rounded))
			return Std.string(Std.int(rounded));
		return Std.string(rounded);
	}
}
