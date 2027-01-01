package gameplay;

import gameplay.StrumlineNoteInteraction.EditorEvent;
import underlying.rhythm.BPMChangeArray;
using StringTools;

/**
	The chart editor's event window (F4).

	Lets you place BPM Change / Time Signature / Change Scroll Speed events at
	the snapped playhead and remove events near it. Events are written to
	eventList.json and the EventSystem is reloaded so the new tempo applies to
	the conductor (and the editor grid) right away.

	"Add Chained Event" stages a NEW event at the selected event object's
	timestamp. You pick its Event Type and values, then "Chain Current Event"
	adds it to the chain and keeps the window open with the updated chain.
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
	static final ROW_CHAIN_NOW = 6;
	static final ROW_REMOVE_ONE = 7;
	static final ROW_REMOVE = 8;

	static var EVENT_TYPES:Array<String> = [
		"BPM Change",
		"Time Signature",
		"Change Scroll Speed",
		"Camera Zoom",
		"Add Camera Zoom",
		"Screen Shake"
	];

	static final HINTS = "UP/DOWN select | LEFT/RIGHT cycle/adjust | ENTER/click row to use | ESC close";

	var eventTypeIndex:Int = 0;
	/** Event object being edited when the window was opened by clicking it, or -1. */
	var editingEventId:Int = -1;
	/** Event id to load on the next open (set by openForEvent). */
	var pendingEventId:Int = -1;
	/** True after the first open filled the default values. */
	var initialized:Bool = false;
	/** Every event chained on the selected event object (same timestamp). */
	var chain:Array<EditorEvent> = [];
	/** True while choosing type/values for a NEW event on a chained timestamp. */
	var hasDraft:Bool = false;
	/** Timestamp of the staged chained event. */
	var draftTimeMs:Float = 0;
	/** Event object whose chain the staged event joins, or -1. */
	var draftAnchorId:Int = -1;
	/** Short message shown in the hint line after an action. */
	var statusText:String = "";

	function new(parent:PlayFieldEditorMode) {
		super(parent, "CHART EVENTS", [
			"Event Type",
			"Value 1",
			"Value 2",
			"Chain",
			"Add Event",
			"Add Chained Event",
			"Chain Current Event",
			"Remove Chained Event",
			"Remove Events"
		]);
		hintText = HINTS;
		// Floating: no dim backdrop, stays open when you click elsewhere.
		floating = true;
	}

	override function onOpen() {
		rowSelected = ROW_TYPE;
		hasDraft = false;
		draftAnchorId = -1;
		draftTimeMs = 0;
		statusText = "";
		if (pendingEventId >= 0) {
			var id = pendingEventId;
			pendingEventId = -1;
			loadEventIntoRows(id);
			refreshHint();
			return;
		}
		editingEventId = -1;
		refreshChain();
		setRowValue(ROW_TYPE, EVENT_TYPES[eventTypeIndex]);
		if (!initialized) {
			initialized = true;
			fillDefaultValues();
		}
		refreshHint();
	}

	override function onClose() {
		editingEventId = -1;
		pendingEventId = -1;
		chain = [];
		hasDraft = false;
		draftAnchorId = -1;
		draftTimeMs = 0;
		statusText = "";
		hintText = HINTS;
	}

	override function rowLabelPad(i:Int):Int {
		// The Chain row holds a list of events, so give it the full row width.
		return i == ROW_CHAIN ? 8 : 24;
	}

	override function descriptionText():String {
		if (rowSelected == ROW_CHAIN)
			return "Chain: every event at this time. LEFT/RIGHT selects an event.";
		if (rowSelected == ROW_ADD)
			return "Add Event: adds an event with the current Event Type and values.";
		if (rowSelected == ROW_CHAIN_ADD)
			return "Add Chained Event: stages a new event at the selected event's time.";
		if (rowSelected == ROW_CHAIN_NOW)
			return "Chain Current Event: adds the current or staged event to the chain.";
		if (rowSelected == ROW_REMOVE_ONE)
			return "Remove Chained Event: removes only the selected event.";
		if (rowSelected == ROW_REMOVE)
			return "Remove Events: removes nearby events.";
		switch (EVENT_TYPES[eventTypeIndex]) {
			case "BPM Change":
				return "BPM Change: Value 1 = new BPM. Value 2 = ms until transition (0 = at once).";
			case "Time Signature":
				return "Time Signature: Value 1 = first half of slash (top). Value 2 = second half (bottom).";
			case "Change Scroll Speed":
				return "Scroll Speed: Value 1 = new scroll speed.";
			case "Camera Zoom" | "Add Camera Zoom":
				return "Camera Zoom: Value 1 = game zoom. Value 2 = HUD zoom.";
			case "Screen Shake":
				return "Screen Shake: Value 1 = game shake. Value 2 = seconds, HUD shake.";
			default:
				return "Value 1 and Value 2 are event parameters.";
		}
	}

	/** Opens the window bound to the event object with this id. */
	function openForEvent(id:Int) {
		pendingEventId = id;
		if (opened) {
			var pending = pendingEventId;
			pendingEventId = -1;
			hasDraft = false;
			draftAnchorId = -1;
			statusText = "";
			loadEventIntoRows(pending);
			refreshHint();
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
		editingTextRow = -1;
		var idx = EVENT_TYPES.indexOf(ev.name);
		if (idx < 0) {
			EVENT_TYPES.push(ev.name);
			idx = EVENT_TYPES.length - 1;
		}
		eventTypeIndex = idx;
		setRowValue(ROW_TYPE, EVENT_TYPES[eventTypeIndex]);
		var v1 = ev.value1 != null ? ev.value1.trim() : "";
		var v2 = ev.value2 != null ? ev.value2.trim() : "";
		var lower = ev.name != null ? ev.name.toLowerCase() : "";
		if (BPMChangeArray.isTimeSigEventName(lower)) {
			var sig = parseTimeSig(v1, v2);
			if (sig != null) {
				v1 = Std.string(sig[0]);
				v2 = Std.string(sig[1]);
			}
		} else if (BPMChangeArray.isBpmEventName(lower)) {
			if (v2 == "")
				v2 = "0";
		}
		setRowValue(ROW_VALUE1, v1);
		setRowValue(ROW_VALUE2, v2);
		refreshChain();
	}

	/** Re-reads the chain of events that share the selected event's timestamp. */
	function refreshChain() {
		var si = parent.strumlineInput;
		var id = editingEventId;
		if (id < 0 && hasDraft)
			id = draftAnchorId;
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
		var parts:Array<String> = [];
		for (i in 0...chain.length) {
			var ev = chain[i];
			var mark = ev.id == editingEventId ? "> " : "";
			parts.push('$mark${i + 1}. ${eventSummary(ev.name, ev.value1, ev.value2)}');
		}
		if (hasDraft) {
			var draft = eventSummary(EVENT_TYPES[eventTypeIndex], getRowValue(ROW_VALUE1), getRowValue(ROW_VALUE2));
			parts.push('+ NEW: $draft');
		}
		setRowValue(ROW_CHAIN, parts.length == 0 ? "-" : parts.join(" | "));
	}

	/** Updates the hint line: draft instructions, action status, or defaults. */
	function refreshHint() {
		var h = HINTS;
		if (hasDraft)
			h = 'NEW CHAIN EVENT at ${formatFloat(draftTimeMs)} ms: pick Event Type and values, then Chain Current Event | ESC cancel';
		else if (statusText != "")
			h = statusText + " | ESC close";
		if (hintText != h)
			hintText = h;
		rebuildBody();
	}

	/** Writes the current row values back to the event object being edited. */
	function applySelectedEventChanges() {
		if (editingEventId < 0)
			return;
		var si = parent.strumlineInput;
		if (si == null)
			return;
		var resolved = resolveRowEvent();
		if (resolved == null)
			return;
		if (si.updateEventById(editingEventId, resolved.name, resolved.v1, resolved.v2))
			parent.field.reloadEventSystem();
		refreshChain();
	}

	override function onRowTextChanged(i:Int, text:String) {
		if (i != ROW_VALUE1 && i != ROW_VALUE2)
			return;
		if (statusText != "") {
			statusText = "";
			refreshHint();
		}
		if (hasDraft) {
			updateChainRow();
			return;
		}
		applySelectedEventChanges();
	}

	override function isTextRow(i:Int):Bool {
		return i == ROW_VALUE1 || i == ROW_VALUE2;
	}

	override function isCycleRow(i:Int):Bool {
		return i == ROW_TYPE || i == ROW_CHAIN;
	}

	override function isActionRow(i:Int):Bool {
		return i == ROW_ADD || i == ROW_CHAIN_ADD || i == ROW_CHAIN_NOW || i == ROW_REMOVE_ONE || i == ROW_REMOVE;
	}

	/** ENTER acts like a mouse click on the selected row and keeps the window open. */
	override function onConfirm():Bool {
		if (isTextRow(rowSelected)) {
			editingTextRow = rowSelected;
			rebuildBody();
			setSelectedColors();
			flush();
		} else if (isActionRow(rowSelected)) {
			onRowActivated(rowSelected);
		} else if (isCycleRow(rowSelected)) {
			cycleRow(rowSelected, 1);
		} else if (isNumericRow(rowSelected)) {
			adjustRow(rowSelected, 1, false);
		}
		return false;
	}

	override function cycleRow(i:Int, dir:Int) {
		if (i == ROW_CHAIN) {
			// While staging a new chained event the Chain row is a preview only.
			if (hasDraft)
				return;
			refreshChain();
			if (chain.length <= 1)
				return;
			var idx = chainIndex();
			if (idx < 0)
				idx = 0;
			idx = (idx + dir + chain.length) % chain.length;
			statusText = "";
			loadEventIntoRows(chain[idx].id);
			refreshHint();
			Main.current.playScrollSound();
			return;
		}
		if (i != ROW_TYPE)
			return;
		statusText = "";
		var count = EVENT_TYPES.length;
		eventTypeIndex = (eventTypeIndex + dir + count) % count;
		setRowValue(ROW_TYPE, EVENT_TYPES[eventTypeIndex]);
		fillDefaultValues();
		applySelectedEventChanges();
		refreshChain();
		refreshHint();
		Main.current.playScrollSound();
	}

	function fillDefaultValues() {
		switch (EVENT_TYPES[eventTypeIndex]) {
			case "BPM Change":
				setRowValue(ROW_VALUE1, formatFloat(Chart.header != null ? Chart.header.bpm : 100));
				setRowValue(ROW_VALUE2, "0");
			case "Time Signature":
				var ts = Chart.header != null && Chart.header.timeSig != null ? Chart.header.timeSig : [4, 4];
				setRowValue(ROW_VALUE1, Std.string(ts[0]));
				setRowValue(ROW_VALUE2, Std.string(ts[1]));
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
			startChainDraft();
		else if (i == ROW_CHAIN_NOW)
			chainCurrentEvent();
		else if (i == ROW_REMOVE_ONE)
			removeSelectedEvent();
		else if (i == ROW_REMOVE)
			removeNearPlayhead();
		return false;
	}

	/**
	 * Starts a new chained event at the selected event object's timestamp.
	 * The row values become the draft: they no longer change the selected
	 * event, so you can pick the new event's type and values freely.
	 */
	function startChainDraft() {
		var si = parent.strumlineInput;
		if (si == null || hasDraft)
			return;
		var anchor = editingEventId >= 0 ? si.getEventById(editingEventId) : null;
		draftAnchorId = anchor != null ? anchor.id : -1;
		draftTimeMs = anchor != null ? anchor.time : si.snapTime(parent.smoothPosition);
		hasDraft = true;
		editingEventId = -1;
		statusText = "";
		if (getRowValue(ROW_VALUE1).trim() == "")
			fillDefaultValues();
		refreshChain();
		refreshHint();
		Main.current.playScrollSound();
	}

	/**
	 * Adds the staged (or selected) event to the chain at its timestamp.
	 * The window stays open and shows the new event and the updated chain.
	 */
	function chainCurrentEvent() {
		var si = parent.strumlineInput;
		if (si == null)
			return;
		var timeMs:Float;
		if (hasDraft)
			timeMs = draftTimeMs;
		else {
			// Nothing staged: chain the current rows at the selected event's time.
			var anchor = editingEventId >= 0 ? si.getEventById(editingEventId) : null;
			timeMs = anchor != null ? anchor.time : si.snapTime(parent.smoothPosition);
		}
		if (getRowValue(ROW_VALUE1).trim() == "")
			fillDefaultValues();
		var resolved = resolveRowEvent();
		if (resolved == null) {
			statusText = "Invalid value for " + EVENT_TYPES[eventTypeIndex];
			refreshHint();
			return;
		}
		var newId = si.addEventWith(resolved.name, resolved.v1, resolved.v2, timeMs);
		hasDraft = false;
		draftAnchorId = -1;
		draftTimeMs = 0;
		setRowValue(ROW_VALUE1, resolved.v1);
		setRowValue(ROW_VALUE2, resolved.v2);
		parent.field.reloadEventSystem();
		loadEventIntoRows(newId);
		statusText = 'Chained ${eventSummary(resolved.name, resolved.v1, resolved.v2)} at ${formatFloat(timeMs)} ms';
		refreshHint();
		Main.current.playScrollSound();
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
		statusText = "";
		if (remaining.length == 0) {
			editingEventId = -1;
			refreshChain();
			refreshHint();
			return;
		}
		if (oldIndex < 0)
			oldIndex = 0;
		if (oldIndex >= remaining.length)
			oldIndex = remaining.length - 1;
		loadEventIntoRows(remaining[oldIndex]);
		refreshHint();
	}

	function addEvent() {
		addEventAtTime(parent.smoothPosition);
	}

	/** Validates the current rows into an event definition, or null when invalid. */
	function resolveRowEvent():Null<{name:String, v1:String, v2:String}> {
		var name = EVENT_TYPES[eventTypeIndex];
		var v1 = getRowValue(ROW_VALUE1).trim();
		var v2 = getRowValue(ROW_VALUE2).trim();
		if (name == "BPM Change") {
			var bpm = Std.parseFloat(v1);
			if (Math.isNaN(bpm) || bpm <= 0)
				return null;
			var delay = v2 == "" ? 0 : Std.parseFloat(v2);
			if (Math.isNaN(delay) || delay < 0)
				return null;
			v1 = formatFloat(bpm);
			v2 = formatFloat(delay);
		} else if (name == "Time Signature") {
			var parsed = parseTimeSig(v1, v2);
			if (parsed == null)
				return null;
			v1 = Std.string(parsed[0]);
			v2 = Std.string(parsed[1]);
		} else if (name == "Change Scroll Speed") {
			var sp = Std.parseFloat(v1);
			if (Math.isNaN(sp) || sp <= 0)
				return null;
			v1 = formatFloat(sp);
		} else if (name == "Camera Zoom" || name == "Add Camera Zoom") {
			if (Math.isNaN(Std.parseFloat(v1)))
				return null;
		} else if (name == "Screen Shake") {
			if (v1.split(",").length < 2 || v2.split(",").length < 2)
				return null;
		}
		return {name: name, v1: v1, v2: v2};
	}

	/** Adds the event set in this window at `rawTimeMs`. Returns true on success. */
	function addEventAtTime(rawTimeMs:Float):Bool {
		var si = parent.strumlineInput;
		if (si == null)
			return false;
		if (getRowValue(ROW_VALUE1).trim() == "")
			fillDefaultValues();
		var resolved = resolveRowEvent();
		if (resolved == null)
			return false;
		var timeMs = si.snapTime(rawTimeMs);
		si.addEventWith(resolved.name, resolved.v1, resolved.v2, timeMs);
		// Keep the values as the template for the next added event, and stop
		// editing the previously selected event object.
		setRowValue(ROW_VALUE1, resolved.v1);
		setRowValue(ROW_VALUE2, resolved.v2);
		hasDraft = false;
		draftAnchorId = -1;
		editingEventId = -1;
		statusText = "";
		refreshChain();
		refreshHint();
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
			statusText = "";
			refreshChain();
			refreshHint();
			parent.field.reloadEventSystem();
			Main.current.playScrollSound();
		}
	}

	/** Name plus properties, e.g. "Time Signature 6/4". */
	static function eventSummary(name:String, value1:String, value2:String):String {
		var n = name != null && name != "" ? name : "Event";
		var v1 = value1 != null ? value1.trim() : "";
		var v2 = value2 != null ? value2.trim() : "";
		var lower = n.toLowerCase();
		if (BPMChangeArray.isTimeSigEventName(lower) && v1 != "" && v2 != "")
			return '$n $v1/$v2';
		if (BPMChangeArray.isBpmEventName(lower) && v1 != "" && v2 != "" && v2 != "0")
			return '$n $v1 (in $v2 ms)';
		if (v1 != "" && v2 != "")
			return '$n ($v1, $v2)';
		if (v1 != "")
			return '$n $v1';
		if (v2 != "")
			return '$n $v2';
		return n;
	}

	/** Reads Value 1 (top) and Value 2 (bottom), or an old single "6/4" value. */
	static function parseTimeSig(text1:String, text2:String):Array<Int> {
		var a = text1 != null ? text1.trim() : "";
		var b = text2 != null ? text2.trim() : "";
		if (b == "" && a.indexOf("/") >= 0) {
			var parts = a.split("/");
			if (parts.length != 2)
				return null;
			a = parts[0].trim();
			b = parts[1].trim();
		}
		var n = parsePositiveInt(a);
		var d = parsePositiveInt(b);
		if (n == null || d == null)
			return null;
		return [n, d];
	}

	static function parsePositiveInt(text:String):Null<Int> {
		if (text == null || text.trim() == "")
			return null;
		var v = Std.parseFloat(text.trim());
		if (Math.isNaN(v) || v <= 0 || v != Math.floor(v))
			return null;
		return Std.int(v);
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
