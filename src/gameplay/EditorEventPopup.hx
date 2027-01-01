package gameplay;

import gameplay.StrumlineNoteInteraction.EditorEvent;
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
	static final ROW_CHAIN = 3;
	static final ROW_ADD = 4;
	static final ROW_CHAIN_ADD = 5;
	static final ROW_REMOVE_ONE = 6;
	static final ROW_REMOVE = 7;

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
	/** Event object being edited when the window was opened by clicking it, or -1. */
	var editingEventId:Int = -1;
	/** Event id to load on the next open (set by openForEvent). */
	var pendingEventId:Int = -1;
	/** True after the first open filled the default values. */
	var initialized:Bool = false;
	/** Every event chained on the selected event object (same timestamp). */
	var chain:Array<EditorEvent> = [];

	function new(parent:PlayFieldEditorMode) {
		super(parent, "CHART EVENTS", [
			"Event Type",
			"Value 1",
			"Value 2",
			"Chain",
			"Add Event at Playhead",
			"Add Chained Event",
			"Remove Chained Event",
			"Remove Events at Playhead"
		]);
		hintText = HINTS;
		// Floating: no dim backdrop, stays open when you click elsewhere.
		floating = true;
	}

	override function onOpen() {
		rowSelected = ROW_TYPE;
		if (pendingEventId >= 0) {
			var id = pendingEventId;
			pendingEventId = -1;
			loadEventIntoRows(id);
			return;
		}
		editingEventId = -1;
		refreshChain();
		setRowValue(ROW_TYPE, EVENT_TYPES[eventTypeIndex]);
		if (!initialized) {
			initialized = true;
			fillDefaultValues();
		}
	}

	override function onClose() {
		editingEventId = -1;
		pendingEventId = -1;
		chain = [];
	}

	/** Opens the window bound to the event object with this id. */
	function openForEvent(id:Int) {
		pendingEventId = id;
		if (opened) {
			var pending = pendingEventId;
			pendingEventId = -1;
			loadEventIntoRows(pending);
			rebuildBody();
			updateVisibleRows();
			flush();
			return;
		}
		open();
	}

	function loadEventIntoRows(id:Int) {
		var si = parent.strumlineInput;
		var ev = si != null ? si.getEventById(id) : null;
		if (ev == null) {
			editingEventId = -1;
			refreshChain();
			setRowValue(ROW_TYPE, EVENT_TYPES[eventTypeIndex]);
			return;
		}
		editingEventId = id;
		initialized = true;
		var idx = EVENT_TYPES.indexOf(ev.name);
		if (idx < 0) {
			EVENT_TYPES.push(ev.name);
			idx = EVENT_TYPES.length - 1;
		}
		eventTypeIndex = idx;
		setRowValue(ROW_TYPE, EVENT_TYPES[eventTypeIndex]);
		setRowValue(ROW_VALUE1, ev.value1 != null ? ev.value1 : "");
		setRowValue(ROW_VALUE2, ev.value2 != null ? ev.value2 : "");
		refreshChain();
	}

	/** Re-reads the chain of events that share the selected event's timestamp. */
	function refreshChain() {
		var si = parent.strumlineInput;
		var id = editingEventId;
		chain = (si != null && id >= 0) ? si.getEventChain(id) : [];
		updateChainRow();
	}

	function chainIndex():Int {
		for (i in 0...chain.length) {
			if (chain[i].id == editingEventId)
				return i;
		}
		return -1;
	}

	function updateChainRow() {
		var value = "-";
		if (chain.length > 0 && editingEventId >= 0) {
			var idx = chainIndex();
			if (idx >= 0)
				value = '${idx + 1}/${chain.length} ${chain[idx].name}';
		}
		setRowValue(ROW_CHAIN, value);
	}

	/** Writes the current row values back to the event object being edited. */
	function applySelectedEventChanges() {
		if (editingEventId < 0)
			return;
		var si = parent.strumlineInput;
		if (si == null)
			return;
		var name = EVENT_TYPES[eventTypeIndex];
		var v1 = getRowValue(ROW_VALUE1).trim();
		var v2 = getRowValue(ROW_VALUE2).trim();
		if (si.updateEventById(editingEventId, name, v1, v2))
			parent.field.reloadEventSystem();
	}

	override function onRowTextChanged(i:Int, text:String) {
		if (i == ROW_VALUE1 || i == ROW_VALUE2)
			applySelectedEventChanges();
	}

	override function isTextRow(i:Int):Bool {
		return i == ROW_VALUE1 || i == ROW_VALUE2;
	}

	override function isCycleRow(i:Int):Bool {
		return i == ROW_TYPE || i == ROW_CHAIN;
	}

	override function isActionRow(i:Int):Bool {
		return i == ROW_ADD || i == ROW_CHAIN_ADD || i == ROW_REMOVE_ONE || i == ROW_REMOVE;
	}

override function cycleRow(i:Int, dir:Int) {
		if (i == ROW_CHAIN) {
			refreshChain();
			if (chain.length <= 1)
				return;
			var idx = chainIndex();
			if (idx < 0)
				idx = 0;
			idx = (idx + dir + chain.length) % chain.length;
			loadEventIntoRows(chain[idx].id);
			Main.current.playScrollSound();
			return;
		}
		if (i != ROW_TYPE)
			return;
		var count = EVENT_TYPES.length;
		eventTypeIndex = (eventTypeIndex + dir + count) % count;
		setRowValue(ROW_TYPE, EVENT_TYPES[eventTypeIndex]);
		fillDefaultValues();
		applySelectedEventChanges();
		updateChainRow();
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
		else if (i == ROW_CHAIN_ADD)
			addChainedEvent();
		else if (i == ROW_REMOVE_ONE)
			removeSelectedEvent();
		else if (i == ROW_REMOVE)
			removeNearPlayhead();
		return false;
	}

	/** Duplicates the selected event into its chain and selects the copy. */
	function addChainedEvent() {
		var si = parent.strumlineInput;
		if (si == null)
			return;
		var ev = editingEventId >= 0 ? si.getEventById(editingEventId) : null;
		if (ev == null) {
			addEventAtTime(parent.smoothPosition);
			return;
		}
		var newId = si.addEventWith(ev.name, ev.value1, ev.value2, ev.time);
		loadEventIntoRows(newId);
		parent.field.reloadEventSystem();
	}

	/** Removes only the selected event from its chain. */
	function removeSelectedEvent() {
		if (editingEventId < 0)
			return;
		var si = parent.strumlineInput;
		if (si == null)
			return;
		var oldId = editingEventId;
		var oldChain = si.getEventChain(oldId);
		var oldIndex = -1;
		var remaining:Array<Int> = [];
		for (i in 0...oldChain.length) {
			if (oldChain[i].id == oldId)
				oldIndex = i;
			else
				remaining.push(oldChain[i].id);
		}
		if (!si.removeEventById(oldId))
			return;
		parent.field.reloadEventSystem();
		if (remaining.length == 0) {
			editingEventId = -1;
			refreshChain();
			return;
		}
		if (oldIndex < 0)
			oldIndex = 0;
		if (oldIndex >= remaining.length)
			oldIndex = remaining.length - 1;
		loadEventIntoRows(remaining[oldIndex]);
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
		// Keep the values as the template for the next added event, and stop
		// editing the previously selected event object.
		setRowValue(ROW_VALUE1, v1);
		setRowValue(ROW_VALUE2, v2);
		editingEventId = -1;
		refreshChain();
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
			if (editingEventId >= 0 && si.getEventById(editingEventId) == null)
				editingEventId = -1;
			refreshChain();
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
