package gameplay;

import haxe.Int64;
import gameplay.StrumlineNoteInteraction.EditorEventSnapshot;

typedef EditorHistoryEntry = {
	var isEvent:Bool;
	var before:EditorEventSnapshot;
	var after:EditorEventSnapshot;
	var coalesceKey:String;
}

/**
	The editor's edit state, fronted by the native chart-editor note tool
	in the C++ extern (File.editor*).

	Everything that is note-tool state or note-tool logic lives in the
	extern: the selection ranges, the undo/redo history with its native
	removal snapshots, the clipboard, and every recorded command (add,
	remove, replace, copy, cut, paste, mirror, shift, delete, undo, redo,
	hold-duration, retype). The selection remapping after structural edits
	runs natively with the commands, so the two can never drift apart.

	This Haxe class only supplies the UI-facing guards and inputs the
	extern cannot know: an in-flight mouse hold-edit (history must not
	move its note), the paste anchor (cursor slot or snapped playhead),
	the mania / strumline counts, and the scroll-sound / chart-edited
	notifications.
**/
@:publicFields
class EditorEditSystem {
	var parent(default, null):PlayFieldEditorMode;

	// One shared chronological history for note edits (native stack) and event edits.
	var history:Array<EditorHistoryEntry> = [];
	var historyIndex:Int = 0;
	static inline var HISTORY_LIMIT:Int = 256;

	function new(parent:PlayFieldEditorMode) {
		this.parent = parent;
	}

	function truncateHistoryRedo() {
		if (historyIndex < history.length)
			history.resize(historyIndex);
	}

	function pushNoteHistory() {
		truncateHistoryRedo();
		history.push({isEvent: false, before: null, after: null, coalesceKey: ""});
		if (history.length > HISTORY_LIMIT)
			history.shift();
		historyIndex = history.length;
	}

	public static function eventSnapshotsEqual(a:EditorEventSnapshot, b:EditorEventSnapshot):Bool {
		if (a == null || b == null)
			return a == b;
		if (a.events.length != b.events.length || a.nextId != b.nextId)
			return false;
		for (ea in a.events) {
			var matched = false;
			for (eb in b.events) {
				if (ea.id != eb.id)
					continue;
				if (ea.name != eb.name || ea.value1 != eb.value1 || ea.value2 != eb.value2
					|| Math.abs(ea.time - eb.time) > 0.000001)
					return false;
				matched = true;
				break;
			}
			if (!matched)
				return false;
		}
		return true;
	}

	/** Records one event edit; matching consecutive text edits merge into one undo step. */
	function pushEventHistory(before:EditorEventSnapshot, after:EditorEventSnapshot, coalesceKey:String = "") {
		if (before == null || after == null || eventSnapshotsEqual(before, after))
			return;
		if (coalesceKey != "" && historyIndex > 0 && historyIndex == history.length) {
			var last = history[historyIndex - 1];
			if (last.isEvent && last.coalesceKey == coalesceKey) {
				last.after = after;
				return;
			}
		}
		truncateHistoryRedo();
		history.push({isEvent: true, before: before, after: after, coalesceKey: coalesceKey});
		if (history.length > HISTORY_LIMIT)
			history.shift();
		historyIndex = history.length;
	}

	// ===================================================================
	// Selection (native state; these are thin forwards)
	// ===================================================================

	function selectionSize():Int128
		return File.editorSelectionSize();

	inline function isSelected(id:Int64):Bool
		return File.editorIsSelected(id);

	inline function hasSelection():Bool
		return File.editorHasSelection();

	function clearSelection()
		File.editorClearSelection();

	function toggleSelected(id:Int64):Bool
		return File.editorToggleSelected(id);

	function selectAll()
		File.editorSelectAll();

	/** Drops the staged selection ranges (a new selection gesture starts here). */
	function clearSelectionStage()
		File.editorClearSelectionStage();

	/** Stages one inclusive [lo..hi] id range for the next selection commit. */
	function stageSelectionRange(lo:Int64, hi:Int64)
		File.editorStageSelectionRange(lo, hi);

	/** Replaces the selection with the staged ranges (normalized natively). */
	function selectStaged()
		File.editorSelectStaged();

	/** Adds the staged ranges to the current selection (native union). */
	function addStagedToSelection()
		File.editorAddStagedToSelection();

	/** Replaces the selection with exactly these ids (a marquee band). */
	function selectIds(ids:Array<Int64>) {
		File.editorClearSelectionStage();
		for (id in ids)
			File.editorStageSelectionRange(id, id);
		File.editorSelectStaged();
	}

	/** Adds these ids to the existing selection (SHIFT-additive marquee band). */
	function addIdsToSelection(ids:Array<Int64>) {
		File.editorClearSelectionStage();
		for (id in ids)
			File.editorStageSelectionRange(id, id);
		File.editorAddStagedToSelection();
	}

	// ===================================================================
	// Recorded note-tool commands (native: one call = one undo entry)
	// ===================================================================

	// NOTE: named recordAddNote / recordRemoveNote, not editorAdd / editorRemove
	// (same name as the File.editor* extern makes the hxcpp output call itself:
	// MSVC C4717, stack overflow at runtime) and not addNote / removeNote
	// (those are different File externs: the plain, unrecorded note ops).
	function recordAddNote(position:Float, duration:Float, index:Int, type:Int, lane:Int):Int64 {
		var id = File.editorAdd(position, duration, index, type, lane);
		if (id >= 0)
			pushNoteHistory();
		return id;
	}

	function recordRemoveNote(id:Int64):Bool {
		var ok = File.editorRemove(id);
		if (ok)
			pushNoteHistory();
		return ok;
	}

	/** Removes every id in the set as ONE recorded command; returns the count removed. */
	function removeNotesByIds(ids:Array<Int64>):Int128 {
		if (ids.length == 0)
			return Int128.ofInt(0);
		File.editorClearSelectionStage();
		for (id in ids)
			File.editorStageSelectionRange(id, id);
		var removed = File.editorRemoveStagedRanges();
		if (removed > 0)
			pushNoteHistory();
		return removed;
	}

	/** Hold-duration / retype replace: one recorded undo entry, same id. */
	function replaceNote(oldId:Int64, position:Float, duration:Float, index:Int, type:Int, lane:Int):Int64 {
		var id = File.editorReplace(oldId, position, duration, index, type, lane);
		if (id >= 0)
			pushNoteHistory();
		return id;
	}

	/** Hold-duration note tool in ms: clamps and replaces at the same id natively. */
	function setHoldDurationMs(id:Int64, durMs:Float, stepMs:Float):Int64 {
		var newId = File.editorSetHoldDurationMs(id, durMs, stepMs);
		if (newId >= 0)
			pushNoteHistory();
		return newId;
	}

	/** Retype note tool: changes only the type at the same id natively. */
	function retypeHeld(id:Int64, penType:Int):Int64 {
		var newId = File.editorRetypeHeld(id, penType);
		if (newId >= 0)
			pushNoteHistory();
		return newId;
	}

	// ===================================================================
	// Clipboard / bulk gestures (native state + clipboard)
	// ===================================================================

	/** CTRL+C: captures the selected notes into the native clipboard. */
	function copy():Bool {
		if (!File.editorHasSelection())
			return false;
		File.editorCopyBegin();
		return File.editorCopyFinish();
	}

	/** CTRL+X: copy + delete the selected notes. */
	function cut():Bool {
		if (editingActive())
			return false;
		if (!File.editorHasSelection())
			return false;
		if (!copy())
			return false;
		if (!File.editorDeleteSelection())
			return false;
		pushNoteHistory();
		Main.current.playScrollSound();
		parent.onChartEdited();
		return true;
	}

	/**
		CTRL+V: re-adds the native clipboard at the cursor's slot (or the
		snapped playhead when the cursor is off the grid). The extern computes
		the wrapped landing slots, skips occupied ones, commits the bulk add,
		records one undo entry and selects the pasted notes.
	**/
	function paste():Bool {
		if (editingActive() || !File.clipboardHas())
			return false;
		final si = parent.strumlineInput;
		var mania = Chart.header.mania;
		if (mania < 1)
			mania = 1;
		final strumlineCount = Main.STRUMLINE_COUNT;

		var targetMs = parent.field.songPosition;
		var originIndex = 0;
		var originLane = 0;
		if (si != null) {
			final cursorIndex = si.pasteCursorSlot();
			if (cursorIndex != null) {
				targetMs = cursorIndex.timeMs;
				originIndex = cursorIndex.index;
				originLane = cursorIndex.lane;
			} else {
				targetMs = si.snapTime(parent.field.songPosition);
			}
		}
		final target = MetaNote.floatToMetaNotePosition(targetMs);
		if (!File.editorPaste(target, originIndex, originLane, mania, strumlineCount))
			return false;
		pushNoteHistory();
		Main.current.playScrollSound();
		parent.onChartEdited();
		return true;
	}

	/** True when the clipboard holds something (the navy square signal). */
	function hasClipboard():Bool
		return File.clipboardHas();

	/** ALT+M: mirrors the selection's columns in place (undo replays it). */
	function mirrorSelection():Bool {
		if (editingActive())
			return false;
		if (!File.editorMirrorSelection())
			return false;
		pushNoteHistory();
		Main.current.playScrollSound();
		parent.onChartEdited();
		return true;
	}

	/** ALT+arrows: shifts the selection's columns/lanes in place (wrapping). */
	function shiftSelection(dIndex:Int, dLane:Int):Bool {
		if (editingActive() || (dIndex == 0 && dLane == 0))
			return false;
		var mania = Chart.header.mania;
		if (mania < 1)
			mania = 1;
		if (!File.editorShiftSelection(dIndex, dLane, mania, Main.STRUMLINE_COUNT))
			return false;
		pushNoteHistory();
		Main.current.playScrollSound();
		parent.onChartEdited();
		return true;
	}

	/** DELETE / BACKSPACE: removes every selected note as ONE recorded command. */
	function deleteSelection():Bool {
		if (editingActive())
			return false;
		if (!File.editorDeleteSelection())
			return false;
		pushNoteHistory();
		Main.current.playScrollSound();
		parent.onChartEdited();
		return true;
	}

	// ===================================================================
	// Undo / redo (shared note + event history)
	// ===================================================================

	/** CTRL+Z — inverse-applies the newest recorded note or event edit. */
	function undo() {
		if (editingActive() || historyIndex <= 0)
			return;
		var entry = history[historyIndex - 1];
		if (entry.isEvent) {
			var si = parent.strumlineInput;
			if (si == null)
				return;
			si.restoreEventSnapshot(entry.before);
			parent.field.reloadEventSystem();
		} else if (!File.editorUndo()) {
			return;
		} else {
			parent.onChartEdited();
		}
		historyIndex--;
		Main.current.playScrollSound();
	}

	/** CTRL+Y — re-applies the newest undone note or event edit. */
	function redo() {
		if (editingActive() || historyIndex >= history.length)
			return;
		var entry = history[historyIndex];
		if (entry.isEvent) {
			var si = parent.strumlineInput;
			if (si == null)
				return;
			si.restoreEventSnapshot(entry.after);
			parent.field.reloadEventSystem();
		} else if (!File.editorRedo()) {
			return;
		} else {
			parent.onChartEdited();
		}
		historyIndex++;
		Main.current.playScrollSound();
	}

	// ===================================================================
	// Queries
	// ===================================================================

	/** True while a mouse hold-edit is in flight — history must not move its note. */
	function editingActive():Bool {
		final si = parent.strumlineInput;
		return si != null && (si.isDown || si.holdEditing || si.eventPressActive || si.eventDragging);
	}
}
