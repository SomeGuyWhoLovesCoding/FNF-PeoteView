package underlying.data.chart;

/**
 * @since Development
**/
#if cpp
import cpp.ConstCharStar;

@:buildXml('<include name="../../../chartFileBuild.xml" />')
@:unreflective @:keep
@:include("./include/chart_file.h")
extern class File {
	@:runtime inline static function loadChart(inFile:String):Void {
		var str = ConstCharStar.fromString(inFile);
		_loadChart(str);
	}
	@:native("loadChart") static function _loadChart(inFile:ConstCharStar):Void;
	@:native("getNote_pos") static function getNote_pos(atIndex:Int64):Float;
	@:native("getNote_dur") static function getNote_dur(atIndex:Int64):Float;
	@:native("getNote_kind") static function getNote_kind(atIndex:Int64):Int64;
	// v4.1 fast read: ONE FFI crossing returns all three lanes (one
	// shared lock + one flat-array fetch on the C++ side) through two
	// reused module-scratch floats; the kind comes back as the return.
	@:native("getNoteFields3") static function _getNoteFields3(atIndex:Int64):Int64;
	@:native("getNoteFieldsPos") static function _getNoteFieldsPos():Float;
	@:native("getNoteFieldsDur") static function _getNoteFieldsDur():Float;
	@:runtime inline static function getNote(atIndex:Int64):MetaNote {
		// ONE FFI crossing: the kind word returns; pos/dur land in the
		// C++ static slots the two getters fetch. (Single-threaded
		// caller — the engine reads notes on the game thread.)
		final kind = _getNoteFields3(atIndex);
		return new MetaNote.MetaNoteImpl(_getNoteFieldsPos(), _getNoteFieldsDur(), kind);
	}
	/**
	 * Refills `out` (the spawner's one flat MetaNoteCmd) with the note at
	 * `atIndex` in place — no MetaNote object is built in the hot loop.
	 * The note pool copies the cmd into its stable per-slot MetaNote.
	 */
	@:runtime inline static function readCmd(atIndex:Int64, out:MetaNoteCmd):Void {
		final kind = _getNoteFields3(atIndex);
		out.setFields(_getNoteFieldsPos(), _getNoteFieldsDur(), kind);
	}
	/** Position-only read for search/scan probes — no MetaNote allocation. */
	@:native("getNotePosition") static function getNotePosition(atIndex:Int64):Float;

	// === Chart format note-field helpers (native; no Haxe format logic) ===
	/** Packs a note kind word: (idx << 32) | (type << 8) | lane. Lane < 0 applies the default route (type 0 -> 0, else 1). */
	@:native("packNoteKind") static function packNoteKind(index:Int, type:Int, lane:Int):Int64;
	@:native("kindIndex") static function kindIndex(kind:Int64):Int;
	@:native("kindType") static function kindType(kind:Int64):Int;
	@:native("kindLane") static function kindLane(kind:Int64):Int;
	/** Song time (ms) -> note position (seconds). */
	@:native("msToNotePosition") static function msToNotePosition(ms:Float):Float;
	/** Note position (seconds) -> song time (ms). */
	@:native("notePositionToMs") static function notePositionToMs(position:Float):Float;
	/** Sustain ms -> note duration (milliseconds; same value, kept for callers). */
	@:native("msToNoteDuration") static function msToNoteDuration(ms:Float):Float;
	/** Note duration (milliseconds) -> sustain ms (same value, kept for callers). */
	@:native("noteDurationToMs") static function noteDurationToMs(duration:Float):Float;

	// === Chart editor note tool (native) ===
	/** Snaps a song time (ms) to the step grid (step <= 0 leaves it unchanged). */
	@:native("editorSnapTimeMs") static function editorSnapTimeMs(timeMs:Float, stepMs:Float):Float;
	/** Snaps a hold duration (ms) to the step grid and clamps it to [0, 16777215]. */
	@:native("editorClampHoldDurationMs") static function editorClampHoldDurationMs(durMs:Float, stepMs:Float):Float;
	/** Hold-edit duration (ms): snap the cursor time, subtract the note head, snap and clamp. */
	@:native("editorHoldDurationFromCursorMs") static function editorHoldDurationFromCursorMs(cursorMs:Float, noteMs:Float, stepMs:Float):Float;
	/** Removes the note at oldId and re-inserts these fields at the SAME id (one lock). Returns the new id or -1. */
	@:native("editorReplaceNote") static function editorReplaceNote(oldId:Int64, position:Float, duration:Float, index:Int, type:Int, lane:Int):Int64;
	/** Note type of the note at id, or -1 when out of range. */
	@:native("editorNoteType") static function editorNoteType(id:Int64):Int;

	// === Chart editor note tool: native selection / history / commands ===
	// The edit state machine (selection ranges, undo/redo stacks and every
	// recorded note-tool command) lives in the C++ extern.
	@:native("editorClearSelection") static function editorClearSelection():Void;
	@:native("editorHasSelection") static function editorHasSelection():Bool;
	@:native("editorSelectionSize") static function editorSelectionSize():Int64;
	@:native("editorSelectAll") static function editorSelectAll():Void;
	@:native("editorToggleSelected") static function editorToggleSelected(id:Int64):Bool;
	@:native("editorIsSelected") static function editorIsSelected(id:Int64):Bool;
	@:native("editorStageSelectionRange") static function editorStageSelectionRange(lo:Int64, hi:Int64):Void;
	@:native("editorClearSelectionStage") static function editorClearSelectionStage():Void;
	@:native("editorSelectStaged") static function editorSelectStaged():Void;
	@:native("editorAddStagedToSelection") static function editorAddStagedToSelection():Void;
	@:native("editorSelectionRangeCount") static function editorSelectionRangeCount():Int;
	@:native("editorSelectionRangeLo") static function editorSelectionRangeLo(at:Int):Int64;
	@:native("editorSelectionRangeHi") static function editorSelectionRangeHi(at:Int):Int64;
	@:native("editorAdd") static function editorAdd(position:Float, duration:Float, index:Int, type:Int, lane:Int):Int64;
	@:native("editorRemove") static function editorRemove(id:Int64):Bool;
	@:native("editorRemoveStagedRanges") static function editorRemoveStagedRanges():Int64;
	@:native("editorReplace") static function editorReplace(oldId:Int64, position:Float, duration:Float, index:Int, type:Int, lane:Int):Int64;
	@:native("editorCopy") static function editorCopy():Bool;
	@:native("editorCut") static function editorCut():Bool;
	@:native("editorPaste") static function editorPaste(anchorPos:Float, originIndex:Int, originLane:Int, mania:Int, strumlineCount:Int):Bool;
	@:native("editorMirrorSelection") static function editorMirrorSelection():Bool;
	@:native("editorShiftSelection") static function editorShiftSelection(dIndex:Int, dLane:Int, mania:Int, strumlineCount:Int):Bool;
	@:native("editorDeleteSelection") static function editorDeleteSelection():Bool;
	@:native("editorUndo") static function editorUndo():Bool;
	@:native("editorRedo") static function editorRedo():Bool;
	@:native("editorCanUndo") static function editorCanUndo():Bool;
	@:native("editorCanRedo") static function editorCanRedo():Bool;
	@:native("editorSetHoldDurationMs") static function editorSetHoldDurationMs(id:Int64, durMs:Float, stepMs:Float):Int64;
	@:native("editorRetypeHeld") static function editorRetypeHeld(id:Int64, penType:Int):Int64;
	@:native("editorFindNoteByData") static function editorFindNoteByData(position:Float, duration:Float, index:Int, type:Int, lane:Int):Int64;
	/** Full note field equality (MetaNote.sameNote / sameFields). */
	@:native("noteFieldsEqual") static function noteFieldsEqual(posA:Float, durA:Float, kindA:Int64, posB:Float, durB:Float, kindB:Int64):Bool;
	@:native("insertNoteAtId") static function insertNoteAtId(id:Int64, position:Float, duration:Float, index:Int, type:Int, lane:Int):Int64;
	/**
	 * Adds a note from its raw fields — the editor-facing API.
	 *   position: seconds (float64 — the exact double is stored on the note)
	 *   duration: milliseconds (float64; 0 = no duration; negatives clamp to 0)
	 *   index:    column index within the strumline (full 32-bit field)
	 *   type:     notetype — a pure skin/behavior id (NoteSystem.typeToHandle);
	 *             it does NOT decide where the note draws (24-bit field)
	 *   lane:     strumline id STORED ON the note (full 8-bit field) —
	 *             the note draws/judges on this strumline; placement
	 *             passes the hovered strumline, the transpiler the source
	 *             chart's side
	 * The C++ side locates the note's 2.5-second shard and its sorted slot
	 * from the position. Returns the new note's global chart index — pass
	 * it to removeNote() later.
	 */
	@:native("addNote") static function addNote(position:Float, duration:Float, index:Int, type:Int, lane:Int):Int64;
	/** Removes the note with the given global chart index. */
	@:native("removeNote") static function removeNote(atIndex:Int64):Void;
	/** Writes the live sharded store back out as a .fvc snapshot. */
	@:native("saveChart") static function saveChart():Bool;
	@:native("getLength") static function getLength():Int64;
	@:native("destroyChart") static function destroyChart():Void;
	@:native("getJudgement") static function getJudgement(globalIndex:Int64):Bool;
	@:native("setJudgement") static function setJudgement(globalIndex:Int64, value:Bool):Void;
	@:native("getHitFlag") static function getHitFlag(globalIndex:Int64):Bool;
	@:native("setHitFlag") static function setHitFlag(globalIndex:Int64, value:Bool):Void;
	/** bit 0 = judged, bit 1 = hit flag (missed when set together with judged). */
	@:native("getJudgeState") static function getJudgeState(globalIndex:Int64):Int;
	/** Writes both judgement bits in one call: bit 0 = judged, bit 1 = hit flag. */
	@:native("setJudgeState") static function setJudgeState(globalIndex:Int64, state:Int):Void;
	/**
	 * Resolves the dense-run followers skipped after the head note
	 * `globalIndex`: marks them with `state` (1 = hit, 3 = missed) and
	 * returns how many were marked (0 when the note owns no skipped run).
	 */
	@:native("noteSystemResolveSkipFollowers") static function resolveSkipFollowers(globalIndex:Int64, skipGapSeconds:Float, state:Int):Int64;
	@:native("setEditorMode") static function setEditorMode(value:Bool):Void;

	// === Streaming time window for the note spawner ===
	// Positions are seconds. timePrepare selects notes in [fromSec, toSec)
	// and positions a lazy cursor on the first note in range by binary
	// search (over the chart shards, then the notes) — no window copy is
	// built. Each timeNext() call publishes the next note in the fields
	// below and returns true; after the last note it returns false.
	// A positive skipGap enables the dense-run skipper: when the next note
	// is closer than skipGap to the last emitted note (0.05 ms = 0.00005 s
	// in gameplay), the core binary searches for the first note whose gap
	// from the emitted note is >= skipGap and jumps to it, keeping
	// same-position chords. timeSkipLo()/timeSkipHi() then give the exact
	// skipped global-id range (inclusive, or -1/-1 when nothing was skipped)
	// right after the emitted head note: emittedId+1 .. landingId-1 (or the
	// chart end), independent of the window top. resolveSkipFollowers()
	// marks that same range when the head is hit or missed, and its return
	// value is the exact skipped note count added to combo.
	@:native("timePrepare") static function timePrepare(fromSec:Float, toSec:Float, skipGap:Float):Int64;
	@:native("timeNext") static function timeNext():Bool;
	@:native("timePos") static function timePos():Float;
	@:native("timeDur") static function timeDur():Float;
	@:native("timeKind") static function timeKind():Int64;
	@:native("timeId") static function timeId():Int64;
	@:native("timeSkipLo") static function timeSkipLo():Int64;
	@:native("timeSkipHi") static function timeSkipHi():Int64;

	// === Native note-system scans ===
	// The cpp natives are prefixed (noteSystem*) because Haxe emits extern
	// calls as unqualified C++ calls, and NoteSystem has methods with the
	// same names (findPlayerHitNote, resolveSkipFollowers); holdThreshold
	// follows the same prefix for consistency.
	/** Dynamic receptor hold threshold (native computeDynamicHoldThreshold). Times in ms. */
	@:native("noteSystemHoldThreshold") static function holdThreshold(id:Int64, baseThreshold:Float, sustainDuration:Float, minThreshold:Float, resetBuffer:Float, farFactor:Float):Float;
	/** Best hittable note on (lane, index) inside the hit window around posMs, clamped to the spawner window. -1 if none. */
	@:native("noteSystemFindPlayerHitNote") static function findPlayerHitNote(lane:Int, index:Int, posMs:Float, hitboxMs:Float, winLoMs:Float, winHiMs:Float, strumlineCount:Int):Int64;

	// === Judgement state (per-shard, in-RAM, flat) ===
	// Every chart shard owns its own flat judgement bit array inside the
	// chart file's C++ side: allocated freshly zeroed when the shard
	// opens, kept index-aligned across note inserts/removes, and destroyed
	// when the shard closes — a shard that leaves the LRU window and comes
	// back is automatically un-judged, so no manual index zero-out is ever
	// needed for that. getJudgement/setJudgement above read/write those
	// per-note bits; clearJudgements zeroes ONLY the active shards.
	/** Zeroes the judgement bits of the ACTIVE shards (closed shards reopen freshly zeroed). */
	@:native("clearJudgements") static function clearJudgements():Void;

	/**
	 * `getNotesFromRange` — collects the global indexes in
	 * [fromIndex .. toIndex] whose note belongs to (lane, index): the exact
	 * member list of an ambient-occluded visual note (its head plus every
	 * chart note that folds into its sprite). The results land in a
	 * PERSISTENT memory block on the C++ side — reused across calls, grown
	 * geometrically, never reallocated per call — that tracks its own
	 * custom length variable; the return value is that length, and
	 * getRangeNoteAt() reads entries back with zero allocation.
	 *   strumlineCount: strumline count used to clamp each note's stored
	 *                   lane (same rule as NoteSystem.clampLane)
	 *   lane:           the strumline the visual note is on
	 *   index:          the column (receptor index) of the visual note
	 */
	@:native("getNotesFromRange") static function getNotesFromRange(strumlineCount:Int, lane:Int, index:Int, fromIndex:Int64, toIndex:Int64):Int64;
	/** Reads entry `at` of the persistent block filled by the last getNotesFromRange call (-1 when out of range). */
	@:native("getRangeNoteAt") static function getRangeNoteAt(at:Int):Int64;

	// === Bulk edit API (v3.5) — stage, then commit ONE call ===
	// The batch gestures (paste, delete-selection, undo/redo of either)
	// stage every note/range first, then commit once: ONE lock, ONE FFI
	// crossing instead of one per note. The per-note fields and units are
	// exactly addNote()'s; the removal ranges are inclusive global id
	// ranges, normalized (sorted, touching/overlapping merged, clamped) on
	// the C++ side so no id can ever be removed twice.
	/**
	 * Stage one note to add (fields exactly as addNote's). The staging
	 * buffers live on the C++ side — no Haxe-side accumulation.
	 */
	@:native("stageNote") static function stageNote(position:Float, duration:Float, index:Int, type:Int, lane:Int):Void;
	/**
	 * Commits every staged note as ONE bulk insert, ascending by position
	 * (ties keep staging order). Returns the number added and fills the
	 * ADDED-RANGE BLOCK on the C++ side: the exact final global indexes
	 * of the newly added notes as inclusive coalesced [lo..hi] ranges —
	 * read with getAddedRangeCount/Lo/Hi. THE key point for undo: a
	 * per-note add() id goes stale the moment a later add lands at or
	 * below it; addNotes' group ranges are FINAL by construction (a
	 * group of m ties around the first member's id r occupies exactly
	 * [r .. r+m-1], later groups land strictly above it), so they are the
	 * 100%-correct removal input for undoing the paste.
	 */
	@:native("addNotes") static function addNotes():Int64;
	/**
	 * Stage one inclusive [lo..hi] global id range to remove. Overlapping/
	 * touching staged ranges are merged at commit — an id staged twice is
	 * removed once.
	 */
	@:native("stageRemovalRange") static function stageRemovalRange(lo:Int64, hi:Int64):Void;
	/**
	 * Commits every staged range as ONE bulk removal, highest id first so
	 * lower ids stay valid while the higher ones disappear. Returns the
	 * number of notes removed. THE undo-of-paste path: pass the paste's
	 * recorded added-ranges — removing exactly those indexes removes
	 * every note the paste added and nothing else.
	 */
	@:native("removeNotesFromRangeArray") static function removeNotesFromRangeArray():Int64;
	/** Drops everything staged (an aborted gesture — selection changed mid-stage, etc.). */
	@:native("clearStaged") static function clearStaged():Void;
	// === Mirror API (v3.7) — in-place column flip, undo = same call again ===
	/**
		Stage one inclusive [lo..hi] global id range to mirror (the
		selection's id ranges). Ranges are NOT normalized at commit — the
		flip is an involution per note, so an id staged twice lands back
		on its original column.
	**/
	@:native("stageMirrorRange") static function stageMirrorRange(lo:Int64, hi:Int64):Void;
	/**
		Commits every staged mirror range as ONE locked pass: every
		note's column index becomes indexLo + indexHi - index (the
		mirror axis pair read off the SELECTION's column bounds). In
		place — no note is added or removed, ids never move (the store
		orders by position only) — so the selection survives untouched
		and UNDO/REDO replay exactly this call on the same ranges:
		"mirror the notes back", no remove-and-readd. Returns the number
		of notes flipped.
	**/
	@:native("mirrorNotesFromSelectionRanges") static function mirrorNotesFromSelectionRanges(indexLo:Int, indexHi:Int):Int64;
	// === Shift API (v3.8) — in-place column/lane move (Alt+arrows) ===
	/**
		Stage one inclusive [lo..hi] global id range to shift (the
		selection's id ranges). Ranges are NOT normalized at commit —
		the shift is a pure field rewrite per note.
	**/
	@:native("stageShiftRange") static function stageShiftRange(lo:Int64, hi:Int64):Void;
	/**
		Commits every staged shift range as ONE locked pass: every
		note's column becomes wrapMod(column + dIndex, mania) and its
		lane wrapMod(lane + dLane, strumlineCount) — the exact landing
		discipline of the paste. In place — ids never move — so the
		selection survives untouched and UNDO/REDO replay the inverse
		delta on the same ranges. Returns the number of notes shifted.
	**/
	@:native("shiftNotesFromSelectionRanges") static function shiftNotesFromSelectionRanges(dIndex:Int, dLane:Int, mania:Int, strumlineCount:Int):Int64;
	/** Number of ranges in the persistent added-range block filled by the last addNotes call. */
	@:native("getAddedRangeCount") static function getAddedRangeCount():Int;
	/** Range `at`'s inclusive lower id (or -1 when out of range). */
	@:native("getAddedRangeLo") static function getAddedRangeLo(at:Int):Int64;
	/** Range `at`'s inclusive upper id (or -1 when out of range). */
	@:native("getAddedRangeHi") static function getAddedRangeHi(at:Int):Int64;

	// === Native editor clipboard (v4.4) ===
	// The clipboard lives in the core as a compact array of relative note
	// fields. copy and paste are ONE FFI crossing each; no per-note Haxe
	// object is ever built (a select-all copy on the 2.35M chart used to
	// allocate 2.35M EditNoteData objects).
	/** Stage one inclusive [lo..hi] global id range to copy. */
	@:native("stageClipboardRange") static function stageClipboardRange(lo:Int64, hi:Int64):Void;
	/** Consume the staged ranges into the clipboard (positions rebased to the earliest note). Returns the number copied. */
	@:native("clipboardCopy") static function clipboardCopy():Int64;
	/** Add the clipboard at anchorPos (seconds), wrapping index/lane from the anchor slot; occupied slots are skipped. Fills the added-range block. */
	@:native("clipboardPaste") static function clipboardPaste(anchorPos:Float, originIndex:Int, originLane:Int, mania:Int, strumlineCount:Int):Int64;
	@:native("clipboardCount") static function clipboardCount():Int64;
	@:native("clipboardHas") static function clipboardHas():Bool;
	@:native("clipboardClear") static function clipboardClear():Void;

	// === Native removal undo snapshot (v4.5) ===
	// The delete/cut undo record lives in the core: capture reads the
	// currently staged removal ranges into a compact native array (the
	// staged ranges stay staged — the removal commit consumes them),
	// replay re-adds them with ONE addNotes commit, and the Haxe command
	// keeps only the returned int id. A select-all delete therefore
	// allocates ONE native snapshot instead of millions of Haxe objects.
	/** Snapshot the currently staged removal ranges. Returns the id, or -1 when empty. */
	@:native("captureRemovalSnapshot") static function captureRemovalSnapshot():Int;
	/** Re-add a snapshot at its absolute positions. Returns the count; fills the added-range block. */
	@:native("replayRemovalSnapshot") static function replayRemovalSnapshot(id:Int):Int64;
	/** Free a snapshot (its command left the undo/redo history). */
	@:native("dropRemovalSnapshot") static function dropRemovalSnapshot(id:Int):Void;

	// === Native slot queries (v4.4) ===
	/** Exact (index, lane, position); strumlineCount clamps stored lanes like the engine (<= 0 = raw lane). */
	@:native("editorFindNoteAt") static function findNoteAt(index:Int, lane:Int, position:Float, strumlineCount:Int):Int64;
	/** Exact (index, lane, position) with the RAW stored lane (paste occupancy). */
	@:native("editorFindNoteAtSlot") static function findNoteAtSlot(index:Int, lane:Int, position:Float):Int64;
	/** Nearest (index, lane) inside position +/- tolerance. */
	@:native("editorFindNoteNear") static function findNoteNear(index:Int, lane:Int, position:Float, tolerance:Float, strumlineCount:Int):Int64;
	/** Every (index, lane) inside the tolerance window, ascending in the persistent range block. */
	@:native("editorFindNotesNear") static function findNotesNear(index:Int, lane:Int, position:Float, tolerance:Float, strumlineCount:Int):Int64;

	// === Position bound queries (v4.6) ===
	/**
	 * First global id whose note position is >= `position` (seconds), or
	 * getLength() when no note qualifies. Segment directed: at most ONE
	 * segment decodes, instead of one per global binary-search probe.
	 */
	@:native("lowerBoundPos") static function lowerBoundPos(position:Float):Int64;
	/** First global id whose note position is > `position` (seconds), or getLength(). */
	@:native("upperBoundPos") static function upperBoundPos(position:Float):Int64;
}
#elseif hl
class File {
	@:hlNative("chart_file", "loadChart")
	public static function loadChart(inFile:String):Void {}

	@:hlNative("chart_file", "getNote_pos")
	public static function getNote_pos(atIndex:hl.I64):Float {
		return 0.0;
	}

	@:hlNative("chart_file", "getNote_dur")
	public static function getNote_dur(atIndex:hl.I64):Float {
		return 0.0;
	}

	@:hlNative("chart_file", "getNote_kind")
	public static function getNote_kind(atIndex:hl.I64):hl.I64 {
		return 0;
	}

	//BOTTLENECK: low per-call heap allocation of MetaNoteImpl in the note-read path; GC churn if called per-frame in note loops | FIX: return the packed Int64 and decode in the caller, or fill a reusable scratch MetaNote via out-param
	@:runtime inline public static function getNote(atIndex:Int64):MetaNote {
		final kind = getNoteFields3(atIndex);
		return new MetaNote.MetaNoteImpl(getNoteFieldsPos(), getNoteFieldsDur(), kind);
	}

	/** Refills one flat MetaNoteCmd in place (the spawner's feed record). */
	public static function readCmd(atIndex:hl.I64, out:MetaNoteCmd):Void {
		// The index read MUST run first: it is what fills the shared pos/dur
		// slots. Reading them as call arguments left the order up to the
		// compiler, and a left-to-right build handed the cmd the PREVIOUS
		// note's position and duration (the hl target already does it this
		// way).
		final kind = getNoteFields3(atIndex);
		out.setFields(getNoteFieldsPos(), getNoteFieldsDur(), kind);
	}

	/** Position-only read for search/scan probes — no MetaNote allocation. */
	@:hlNative("chart_file", "getNotePosition")
	public static function getNotePosition(atIndex:hl.I64):Float {
		return 0.0;
	}

	// === Chart format note-field helpers (native) ===
	@:hlNative("chart_file", "packNoteKind")
	public static function packNoteKind(index:Int, type:Int, lane:Int):hl.I64 {
		return 0;
	}

	@:hlNative("chart_file", "kindIndex")
	public static function kindIndex(kind:hl.I64):Int {
		return 0;
	}

	@:hlNative("chart_file", "kindType")
	public static function kindType(kind:hl.I64):Int {
		return 0;
	}

	@:hlNative("chart_file", "kindLane")
	public static function kindLane(kind:hl.I64):Int {
		return 0;
	}

	@:hlNative("chart_file", "msToNotePosition")
	public static function msToNotePosition(ms:Float):Float {
		return 0.0;
	}

	@:hlNative("chart_file", "notePositionToMs")
	public static function notePositionToMs(position:Float):Float {
		return 0.0;
	}

	/** Sustain ms -> note duration (milliseconds; same value, kept for callers). */
	@:hlNative("chart_file", "msToNoteDuration")
	public static function msToNoteDuration(ms:Float):Float {
		return 0.0;
	}

	/** Note duration (milliseconds) -> sustain ms (same value, kept for callers). */
	@:hlNative("chart_file", "noteDurationToMs")
	public static function noteDurationToMs(duration:Float):Float {
		return 0.0;
	}

	// === Chart editor note tool (native) ===
	@:hlNative("chart_file", "editorSnapTimeMs")
	public static function editorSnapTimeMs(timeMs:Float, stepMs:Float):Float {
		return 0.0;
	}

	@:hlNative("chart_file", "editorClampHoldDurationMs")
	public static function editorClampHoldDurationMs(durMs:Float, stepMs:Float):Float {
		return 0.0;
	}

	@:hlNative("chart_file", "editorHoldDurationFromCursorMs")
	public static function editorHoldDurationFromCursorMs(cursorMs:Float, noteMs:Float, stepMs:Float):Float {
		return 0.0;
	}

	@:hlNative("chart_file", "editorReplaceNote")
	public static function editorReplaceNote(oldId:hl.I64, position:Float, duration:Float, index:Int, type:Int, lane:Int):hl.I64 {
		return -1;
	}

	@:hlNative("chart_file", "editorNoteType")
	public static function editorNoteType(id:hl.I64):Int {
		return -1;
	}

	// === Chart editor note tool: native selection / history / commands ===
	@:hlNative("chart_file", "editorClearSelection")
	public static function editorClearSelection():Void {}
	@:hlNative("chart_file", "editorHasSelection")
	public static function editorHasSelection():Bool { return false; }
	@:hlNative("chart_file", "editorSelectionSize")
	public static function editorSelectionSize():hl.I64 { return 0; }
	@:hlNative("chart_file", "editorSelectAll")
	public static function editorSelectAll():Void {}
	@:hlNative("chart_file", "editorToggleSelected")
	public static function editorToggleSelected(id:hl.I64):Bool { return false; }
	@:hlNative("chart_file", "editorIsSelected")
	public static function editorIsSelected(id:hl.I64):Bool { return false; }
	@:hlNative("chart_file", "editorStageSelectionRange")
	public static function editorStageSelectionRange(lo:hl.I64, hi:hl.I64):Void {}
	@:hlNative("chart_file", "editorClearSelectionStage")
	public static function editorClearSelectionStage():Void {}
	@:hlNative("chart_file", "editorSelectStaged")
	public static function editorSelectStaged():Void {}
	@:hlNative("chart_file", "editorAddStagedToSelection")
	public static function editorAddStagedToSelection():Void {}
	@:hlNative("chart_file", "editorSelectionRangeCount")
	public static function editorSelectionRangeCount():Int { return 0; }
	@:hlNative("chart_file", "editorSelectionRangeLo")
	public static function editorSelectionRangeLo(at:Int):hl.I64 { return -1; }
	@:hlNative("chart_file", "editorSelectionRangeHi")
	public static function editorSelectionRangeHi(at:Int):hl.I64 { return -1; }
	@:hlNative("chart_file", "editorAdd")
	public static function editorAdd(position:Float, duration:Float, index:Int, type:Int, lane:Int):hl.I64 { return -1; }
	@:hlNative("chart_file", "editorRemove")
	public static function editorRemove(id:hl.I64):Bool { return false; }
	@:hlNative("chart_file", "editorRemoveStagedRanges")
	public static function editorRemoveStagedRanges():hl.I64 { return 0; }
	@:hlNative("chart_file", "editorReplace")
	public static function editorReplace(oldId:hl.I64, position:Float, duration:Float, index:Int, type:Int, lane:Int):hl.I64 { return -1; }
	@:hlNative("chart_file", "editorCopy")
	public static function editorCopy():Bool { return false; }
	@:hlNative("chart_file", "editorCut")
	public static function editorCut():Bool { return false; }
	@:hlNative("chart_file", "editorPaste")
	public static function editorPaste(anchorPos:Float, originIndex:Int, originLane:Int, mania:Int, strumlineCount:Int):Bool { return false; }
	@:hlNative("chart_file", "editorMirrorSelection")
	public static function editorMirrorSelection():Bool { return false; }
	@:hlNative("chart_file", "editorShiftSelection")
	public static function editorShiftSelection(dIndex:Int, dLane:Int, mania:Int, strumlineCount:Int):Bool { return false; }
	@:hlNative("chart_file", "editorDeleteSelection")
	public static function editorDeleteSelection():Bool { return false; }
	@:hlNative("chart_file", "editorUndo")
	public static function editorUndo():Bool { return false; }
	@:hlNative("chart_file", "editorRedo")
	public static function editorRedo():Bool { return false; }
	@:hlNative("chart_file", "editorCanUndo")
	public static function editorCanUndo():Bool { return false; }
	@:hlNative("chart_file", "editorCanRedo")
	public static function editorCanRedo():Bool { return false; }
	@:hlNative("chart_file", "editorSetHoldDurationMs")
	public static function editorSetHoldDurationMs(id:hl.I64, durMs:Float, stepMs:Float):hl.I64 { return -1; }
	@:hlNative("chart_file", "editorRetypeHeld")
	public static function editorRetypeHeld(id:hl.I64, penType:Int):hl.I64 { return -1; }
	@:hlNative("chart_file", "editorFindNoteByData")
	public static function editorFindNoteByData(position:Float, duration:Float, index:Int, type:Int, lane:Int):hl.I64 { return -1; }
	@:hlNative("chart_file", "noteFieldsEqual")
	public static function noteFieldsEqual(posA:Float, durA:Float, kindA:hl.I64, posB:Float, durB:Float, kindB:hl.I64):Bool { return false; }

	@:hlNative("chart_file", "getNoteFields3")
	public static function getNoteFields3(atIndex:hl.I64):hl.I64 {
		return 0;
	}

	@:hlNative("chart_file", "getNoteFieldsPos")
	public static function getNoteFieldsPos():Float {
		return 0.0;
	}

	@:hlNative("chart_file", "getNoteFieldsDur")
	public static function getNoteFieldsDur():Float {
		return 0.0;
	}

	@:hlNative("chart_file", "insertNoteAtId")
	public static function insertNoteAtId(id:Int64, position:Float, duration:Float, index:Int, type:Int, lane:Int):hl.I64 {
		return 0;
	}

	/**
	 * Adds a note from its raw fields — the editor-facing API.
	 * See the cpp target's addNote docs for the field units.
	 * Returns the new note's global chart index.
	 */
	@:hlNative("chart_file", "addNote")
	public static function addNote(position:Float, duration:Float, index:Int, type:Int, lane:Int):hl.I64 {
		return 0;
	}

	/** Removes the note with the given global chart index. */
	@:hlNative("chart_file", "removeNote")
	public static function removeNote(atIndex:hl.I64):Void {}

	/** Writes the live sharded store back out as a .fvc snapshot. */
	@:hlNative("chart_file", "saveChart")
	public static function saveChart():Bool {
		return false;
	}

	@:hlNative("chart_file", "getLength")
	public static function getLength():hl.I64 {
		return 0;
	}

	@:hlNative("chart_file", "destroyChart")
	public static function destroyChart():Void {}

	@:hlNative("chart_file", "getJudgement")
	public static function getJudgement(globalIndex:hl.I64):Bool {
		return false;
	}

	@:hlNative("chart_file", "setJudgement")
	public static function setJudgement(globalIndex:hl.I64, value:Bool):Void {}

	@:hlNative("chart_file", "getHitFlag")
	public static function getHitFlag(globalIndex:hl.I64):Bool {
		return false;
	}

	@:hlNative("chart_file", "setHitFlag")
	public static function setHitFlag(globalIndex:hl.I64, value:Bool):Void {}

	@:hlNative("chart_file", "setEditorMode")
	public static function setEditorMode(value:Bool):Void {};

	@:hlNative("chart_file", "getJudgeState")
	public static function getJudgeState(globalIndex:hl.I64):Int {
		return 0;
	}

	@:hlNative("chart_file", "setJudgeState")
	public static function setJudgeState(globalIndex:hl.I64, state:Int):Void {}

	@:hlNative("chart_file", "resolveSkipFollowers")
	public static function resolveSkipFollowers(globalIndex:hl.I64, skipGapSeconds:Float, state:Int):hl.I64 {
		return 0;
	}

	@:hlNative("chart_file", "timePrepare")
	public static function timePrepare(fromSec:Float, toSec:Float, skipGap:Float):hl.I64 {
		return 0;
	}

	@:hlNative("chart_file", "timeNext")
	public static function timeNext():Bool {
		return false;
	}

	@:hlNative("chart_file", "timePos")
	public static function timePos():Float {
		return 0.0;
	}

	@:hlNative("chart_file", "timeDur")
	public static function timeDur():Float {
		return 0.0;
	}

	@:hlNative("chart_file", "timeKind")
	public static function timeKind():hl.I64 {
		return 0;
	}

	@:hlNative("chart_file", "timeId")
	public static function timeId():hl.I64 {
		return -1;
	}

	@:hlNative("chart_file", "timeSkipLo")
	public static function timeSkipLo():hl.I64 {
		return -1;
	}

	@:hlNative("chart_file", "timeSkipHi")
	public static function timeSkipHi():hl.I64 {
		return -1;
	}

	@:hlNative("chart_file", "holdThreshold")
	public static function holdThreshold(id:hl.I64, baseThreshold:Float, sustainDuration:Float, minThreshold:Float, resetBuffer:Float, farFactor:Float):Float {
		return baseThreshold;
	}

	@:hlNative("chart_file", "findPlayerHitNote")
	public static function findPlayerHitNote(lane:Int, index:Int, posMs:Float, hitboxMs:Float, winLoMs:Float, winHiMs:Float, strumlineCount:Int):hl.I64 {
		return -1;
	}

	// === Judgement state (per-shard, in-RAM, flat) +
	// getNotesFromRange (persistent block, custom length).
	// See the cpp target's docs for the semantics. ===

	@:hlNative("chart_file", "clearJudgements")
	public static function clearJudgements():Void {}

	@:hlNative("chart_file", "getNotesFromRange")
	public static function getNotesFromRange(strumlineCount:Int, lane:Int, index:Int, fromIndex:hl.I64, toIndex:hl.I64):hl.I64 {
		return 0;
	}

	@:hlNative("chart_file", "getRangeNoteAt")
	public static function getRangeNoteAt(at:Int):hl.I64 {
		return -1;
	}

	// === Bulk edit API (v3.5) — stage, then commit ONE call ===
	// See the cpp target's docs for the full contract, including the
	// exact-index guarantee of addNotes (its added-range block is the
	// 100%-correct removal input for undoing a paste). ===

	@:hlNative("chart_file", "stageNote")
	public static function stageNote(position:Float, duration:Float, index:Int, type:Int, lane:Int):Void {}

	@:hlNative("chart_file", "addNotes")
	public static function addNotes():hl.I64 {
		return 0;
	}

	@:hlNative("chart_file", "stageRemovalRange")
	public static function stageRemovalRange(lo:hl.I64, hi:hl.I64):Void {}

	@:hlNative("chart_file", "removeNotesFromRangeArray")
	public static function removeNotesFromRangeArray():hl.I64 {
		return 0;
	}

	@:hlNative("chart_file", "clearStaged")
	public static function clearStaged():Void {}

	// === Mirror API (v3.7) — see the cpp target's docs for the contract ===

	@:hlNative("chart_file", "stageMirrorRange")
	public static function stageMirrorRange(lo:hl.I64, hi:hl.I64):Void {}

	@:hlNative("chart_file", "mirrorNotesFromSelectionRanges")
	public static function mirrorNotesFromSelectionRanges(indexLo:Int, indexHi:Int):hl.I64 {
		return 0;
	}

	// === Shift API (v3.8) — see the cpp target's docs for the contract ===

	@:hlNative("chart_file", "stageShiftRange")
	public static function stageShiftRange(lo:hl.I64, hi:hl.I64):Void {}

	@:hlNative("chart_file", "shiftNotesFromSelectionRanges")
	public static function shiftNotesFromSelectionRanges(dIndex:Int, dLane:Int, mania:Int, strumlineCount:Int):hl.I64 {
		return 0;
	}

	@:hlNative("chart_file", "getAddedRangeCount")
	public static function getAddedRangeCount():Int {
		return 0;
	}

	@:hlNative("chart_file", "getAddedRangeLo")
	public static function getAddedRangeLo(at:Int):hl.I64 {
		return -1;
	}

	@:hlNative("chart_file", "getAddedRangeHi")
	public static function getAddedRangeHi(at:Int):hl.I64 {
		return -1;
	}

	// === Native editor clipboard (v4.4) ===

	@:hlNative("chart_file", "stageClipboardRange")
	public static function stageClipboardRange(lo:hl.I64, hi:hl.I64):Void {}

	@:hlNative("chart_file", "clipboardCopy")
	public static function clipboardCopy():hl.I64 {
		return 0;
	}

	@:hlNative("chart_file", "clipboardPaste")
	public static function clipboardPaste(anchorPos:Float, originIndex:Int, originLane:Int, mania:Int, strumlineCount:Int):hl.I64 {
		return 0;
	}

	@:hlNative("chart_file", "clipboardCount")
	public static function clipboardCount():hl.I64 {
		return 0;
	}

	@:hlNative("chart_file", "clipboardHas")
	public static function clipboardHas():Bool {
		return false;
	}

	@:hlNative("chart_file", "clipboardClear")
	public static function clipboardClear():Void {}

	// === Native removal undo snapshot (v4.5) ===

	@:hlNative("chart_file", "captureRemovalSnapshot")
	public static function captureRemovalSnapshot():Int {
		return -1;
	}

	@:hlNative("chart_file", "replayRemovalSnapshot")
	public static function replayRemovalSnapshot(id:Int):hl.I64 {
		return 0;
	}

	@:hlNative("chart_file", "dropRemovalSnapshot")
	public static function dropRemovalSnapshot(id:Int):Void {}

	// === Native slot queries (v4.4) ===

	@:hlNative("chart_file", "editorFindNoteAt")
	public static function findNoteAt(index:Int, lane:Int, position:Float, strumlineCount:Int):hl.I64 {
		return -1;
	}

	@:hlNative("chart_file", "editorFindNoteAtSlot")
	public static function findNoteAtSlot(index:Int, lane:Int, position:Float):hl.I64 {
		return -1;
	}

	@:hlNative("chart_file", "editorFindNoteNear")
	public static function findNoteNear(index:Int, lane:Int, position:Float, tolerance:Float, strumlineCount:Int):hl.I64 {
		return -1;
	}

	@:hlNative("chart_file", "editorFindNotesNear")
	public static function findNotesNear(index:Int, lane:Int, position:Float, tolerance:Float, strumlineCount:Int):hl.I64 {
		return 0;
	}

	// === Position bound queries (v4.6) ===

	@:hlNative("chart_file", "lowerBoundPos")
	public static function lowerBoundPos(position:Float):hl.I64 {
		return 0;
	}

	@:hlNative("chart_file", "upperBoundPos")
	public static function upperBoundPos(position:Float):hl.I64 {
		return 0;
	}
}
#end
