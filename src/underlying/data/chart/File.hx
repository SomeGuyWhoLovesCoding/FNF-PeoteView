package underlying.data.chart;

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
	@:native("getNoteFields3") static function _getNoteFields3(atIndex:Int64):Int64;
	@:native("getNoteFieldsPos") static function _getNoteFieldsPos():Float;
	@:native("getNoteFieldsDur") static function _getNoteFieldsDur():Float;
	@:runtime inline static function getNote(atIndex:Int64):MetaNote {
		final kind = _getNoteFields3(atIndex);
		return new MetaNote.MetaNoteImpl(_getNoteFieldsPos(), _getNoteFieldsDur(), kind);
	}
	@:runtime inline static function readCmd(atIndex:Int64, out:MetaNoteCmd):Void {
		final kind = _getNoteFields3(atIndex);
		out.setFields(_getNoteFieldsPos(), _getNoteFieldsDur(), kind);
	}
	@:native("getNotePosition") static function getNotePosition(atIndex:Int64):Float;

	@:native("packNoteKind") static function packNoteKind(index:Int, type:Int, lane:Int):Int64;
	@:native("kindIndex") static function kindIndex(kind:Int64):Int;
	@:native("kindType") static function kindType(kind:Int64):Int;
	@:native("kindLane") static function kindLane(kind:Int64):Int;
	@:native("msToNotePosition") static function msToNotePosition(ms:Float):Float;
	@:native("notePositionToMs") static function notePositionToMs(position:Float):Float;
	@:native("msToNoteDuration") static function msToNoteDuration(ms:Float):Float;
	@:native("noteDurationToMs") static function noteDurationToMs(duration:Float):Float;

	@:native("editorSnapTimeMs") static function editorSnapTimeMs(timeMs:Float, stepMs:Float):Float;
	@:native("editorClampHoldDurationMs") static function editorClampHoldDurationMs(durMs:Float, stepMs:Float):Float;
	@:native("editorHoldDurationFromCursorMs") static function editorHoldDurationFromCursorMs(cursorMs:Float, noteMs:Float, stepMs:Float):Float;
	@:native("editorReplaceNote") static function editorReplaceNote(oldId:Int64, position:Float, duration:Float, index:Int, type:Int, lane:Int):Int64;
	@:native("editorNoteType") static function editorNoteType(id:Int64):Int;

	@:native("editorClearSelection") static function editorClearSelection():Void;
	@:native("editorHasSelection") static function editorHasSelection():Bool;
	@:native("editorSelectionSize") static function _editorSelectionSize():Int64;
	@:runtime inline static function editorSelectionSize():Int128 {
		return Int128.ofInt64(_editorSelectionSize());
	}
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
	@:native("editorRemoveStagedRanges") static function _editorRemoveStagedRanges():Int64;
	@:runtime inline static function editorRemoveStagedRanges():Int128 {
		return Int128.ofInt64(_editorRemoveStagedRanges());
	}
	@:native("editorReplace") static function editorReplace(oldId:Int64, position:Float, duration:Float, index:Int, type:Int, lane:Int):Int64;
	@:native("editorCopy") static function editorCopy():Bool;
	@:native("editorCopyBegin") static function editorCopyBegin():Void;
	@:native("editorCopyAddMarker") static function editorCopyAddMarker(markerId:Int64):Bool;
	@:native("editorCopyFinish") static function editorCopyFinish():Bool;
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
	@:native("editorSpamAdd") static function editorSpamAdd(basePos:Float, step:Float, dur:Float, count:Float, index:Int, type:Int, lane:Int):Int64;
	@:native("editorSpamUpdate") static function editorSpamUpdate(id:Int64, basePos:Float, step:Float, dur:Float, count:Float, index:Int, type:Int, lane:Int):Bool;
	@:native("editorSpamRemove") static function editorSpamRemove(id:Int64):Bool;
	@:native("editorSpamCount") static function editorSpamCount():Int;
	@:native("editorSpamIdAt") static function editorSpamIdAt(at:Int):Int64;
	@:native("editorSpamBasePosAt") static function editorSpamBasePosAt(at:Int):Float;
	@:native("editorSpamStepAt") static function editorSpamStepAt(at:Int):Float;
	@:native("editorSpamDurAt") static function editorSpamDurAt(at:Int):Float;
	@:native("editorSpamCountAt") static function editorSpamCountAt(at:Int):Float;
	@:native("editorSpamIndexAt") static function editorSpamIndexAt(at:Int):Int;
	@:native("editorSpamTypeAt") static function editorSpamTypeAt(at:Int):Int;
	@:native("editorSpamLaneAt") static function editorSpamLaneAt(at:Int):Int;
	@:native("editorFindNoteByData") static function editorFindNoteByData(position:Float, duration:Float, index:Int, type:Int, lane:Int):Int64;
	@:native("noteFieldsEqual") static function noteFieldsEqual(posA:Float, durA:Float, kindA:Int64, posB:Float, durB:Float, kindB:Int64):Bool;
	@:native("insertNoteAtId") static function insertNoteAtId(id:Int64, position:Float, duration:Float, index:Int, type:Int, lane:Int):Int64;
	@:native("addNote") static function addNote(position:Float, duration:Float, index:Int, type:Int, lane:Int):Int64;
	@:native("removeNote") static function removeNote(atIndex:Int64):Void;
	@:native("saveChart") static function saveChart():Bool;
	@:native("getLength") static function _getLength():Int64;
	@:runtime inline static function getLength():Int128 {
		return Int128.ofInt64(_getLength());
	}
	@:native("destroyChart") static function destroyChart():Void;
	@:native("getJudgement") static function getJudgement(globalIndex:Int64):Bool;
	@:native("setJudgement") static function setJudgement(globalIndex:Int64, value:Bool):Void;
	@:native("getHitFlag") static function getHitFlag(globalIndex:Int64):Bool;
	@:native("setHitFlag") static function setHitFlag(globalIndex:Int64, value:Bool):Void;
	@:native("getJudgeState") static function getJudgeState(globalIndex:Int64):Int;
	@:native("setJudgeState") static function setJudgeState(globalIndex:Int64, state:Int):Void;
	@:native("noteSystemResolveSkipFollowers") static function resolveSkipFollowersInt64(globalIndex:Int64, skipGapSeconds:Float, state:Int):Int64;
	@:runtime inline static function resolveSkipFollowers(globalIndex:Int64, skipGapSeconds:Float, state:Int):Int128 {
		return Int128.ofInt64(resolveSkipFollowersInt64(globalIndex, skipGapSeconds, state));
	}
	@:native("setEditorMode") static function setEditorMode(value:Bool):Void;

	@:native("timePrepare") static function timePrepare(fromSec:Float, toSec:Float, skipGap:Float):Int64;
	@:native("timeNext") static function timeNext():Bool;
	@:native("timePos") static function timePos():Float;
	@:native("timeDur") static function timeDur():Float;
	@:native("timeKind") static function timeKind():Int64;
	@:native("timeId") static function timeId():Int64;
	@:native("timeSkipLo") static function timeSkipLo():Int64;
	@:native("timeSkipHi") static function timeSkipHi():Int64;
	@:native("timeSkipGroupCount") static function timeSkipGroupCount():Int;
	@:native("timeSkipGroupLane") static function timeSkipGroupLane(at:Int):Int;
	@:native("timeSkipGroupIndex") static function timeSkipGroupIndex(at:Int):Int;
	@:native("timeSkipGroupType") static function timeSkipGroupType(at:Int):Int;
	@:native("timeSkipGroupNotes") static function timeSkipGroupNotes(at:Int):Int64;
	@:native("timeGuidHi") static function timeGuidHi():Int64;
	@:native("timeGuidLo") static function timeGuidLo():Int64;
	@:native("judgePrepare") static function judgePrepare(fromSec:Float, skipGapSec:Float):Int;
	@:native("judgeNext") static function judgeNext():Bool;
	@:native("judgePos") static function judgePos():Float;
	@:native("judgeDur") static function judgeDur():Float;
	@:native("judgeKind") static function judgeKind():Int64;
	@:native("judgeId") static function judgeId():Int64;
	@:native("judgeFollowers") static function judgeFollowers():Int64;
	@:native("judgeGroupSize") static function judgeGroupSize():Int64;
	@:native("judgeGuidHi") static function judgeGuidHi():Int64;
	@:native("judgeGuidLo") static function judgeGuidLo():Int64;
	@:native("judgeResolveFollowers") static function judgeResolveFollowers(headId:Int64, skipGapSec:Float, state:Int):Int64;
	@:native("judgeFindPlayerHit") static function judgeFindPlayerHit(lane:Int, index:Int, posMs:Float, hitboxMs:Float, strumlineCount:Int):Int64;

	@:native("noteSystemHoldThreshold") static function holdThreshold(id:Int64, baseThreshold:Float, sustainDuration:Float, minThreshold:Float, resetBuffer:Float, farFactor:Float):Float;
	@:native("noteSystemFindPlayerHitNote") static function findPlayerHitNote(lane:Int, index:Int, posMs:Float, hitboxMs:Float, winLoMs:Float, winHiMs:Float, strumlineCount:Int):Int64;
	@:native("noteSystemSpamMarkerEndId") static function spamMarkerEndId(id:Int64):Int64;
	@:native("noteGuidHi") static function noteGuidHi(id:Int64):Int64;
	@:native("noteGuidLo") static function noteGuidLo(id:Int64):Int64;

	@:native("clearJudgements") static function clearJudgements():Void;

	@:native("getNotesFromRange") static function _getNotesFromRange(strumlineCount:Int, lane:Int, index:Int, fromIndex:Int64, toIndex:Int64):Int64;
	@:runtime inline static function getNotesFromRange(strumlineCount:Int, lane:Int, index:Int, fromIndex:Int64, toIndex:Int64):Int128 {
		return Int128.ofInt64(_getNotesFromRange(strumlineCount, lane, index, fromIndex, toIndex));
	}
	@:native("getRangeNoteAt") static function getRangeNoteAt(at:Int):Int64;

	@:native("stageNote") static function stageNote(position:Float, duration:Float, index:Int, type:Int, lane:Int):Void;
	@:native("addNotes") static function _addNotes():Int64;
	@:runtime inline static function addNotes():Int128 {
		return Int128.ofInt64(_addNotes());
	}
	@:native("stageRemovalRange") static function stageRemovalRange(lo:Int64, hi:Int64):Void;
	@:native("removeNotesFromRangeArray") static function _removeNotesFromRangeArray():Int64;
	@:runtime inline static function removeNotesFromRangeArray():Int128 {
		return Int128.ofInt64(_removeNotesFromRangeArray());
	}
	@:native("clearStaged") static function clearStaged():Void;
	@:native("stageMirrorRange") static function stageMirrorRange(lo:Int64, hi:Int64):Void;
	@:native("mirrorNotesFromSelectionRanges") static function _mirrorNotesFromSelectionRanges(indexLo:Int, indexHi:Int):Int64;
	@:runtime inline static function mirrorNotesFromSelectionRanges(indexLo:Int, indexHi:Int):Int128 {
		return Int128.ofInt64(_mirrorNotesFromSelectionRanges(indexLo, indexHi));
	}
	@:native("stageShiftRange") static function stageShiftRange(lo:Int64, hi:Int64):Void;
	@:native("shiftNotesFromSelectionRanges") static function _shiftNotesFromSelectionRanges(dIndex:Int, dLane:Int, mania:Int, strumlineCount:Int):Int64;
	@:runtime inline static function shiftNotesFromSelectionRanges(dIndex:Int, dLane:Int, mania:Int, strumlineCount:Int):Int128 {
		return Int128.ofInt64(_shiftNotesFromSelectionRanges(dIndex, dLane, mania, strumlineCount));
	}
	@:native("getAddedRangeCount") static function getAddedRangeCount():Int;
	@:native("getAddedRangeLo") static function getAddedRangeLo(at:Int):Int64;
	@:native("getAddedRangeHi") static function getAddedRangeHi(at:Int):Int64;

	@:native("stageClipboardRange") static function stageClipboardRange(lo:Int64, hi:Int64):Void;
	@:native("clipboardCopy") static function _clipboardCopy():Int64;
	@:runtime inline static function clipboardCopy():Int128 {
		return Int128.ofInt64(_clipboardCopy());
	}
	@:native("clipboardPaste") static function _clipboardPaste(anchorPos:Float, originIndex:Int, originLane:Int, mania:Int, strumlineCount:Int):Int64;
	@:runtime inline static function clipboardPaste(anchorPos:Float, originIndex:Int, originLane:Int, mania:Int, strumlineCount:Int):Int128 {
		return Int128.ofInt64(_clipboardPaste(anchorPos, originIndex, originLane, mania, strumlineCount));
	}
	@:native("clipboardCount") static function _clipboardCount():Int64;
	@:runtime inline static function clipboardCount():Int128 {
		return Int128.ofInt64(_clipboardCount());
	}
	@:native("clipboardHas") static function clipboardHas():Bool;
	@:native("clipboardClear") static function clipboardClear():Void;

	@:native("captureRemovalSnapshot") static function captureRemovalSnapshot():Int;
	@:native("replayRemovalSnapshot") static function _replayRemovalSnapshot(id:Int):Int64;
	@:runtime inline static function replayRemovalSnapshot(id:Int):Int128 {
		return Int128.ofInt64(_replayRemovalSnapshot(id));
	}
	@:native("dropRemovalSnapshot") static function dropRemovalSnapshot(id:Int):Void;

	@:native("editorFindNoteAt") static function findNoteAt(index:Int, lane:Int, position:Float, strumlineCount:Int):Int64;
	@:native("editorFindNoteAtSlot") static function findNoteAtSlot(index:Int, lane:Int, position:Float):Int64;
	@:native("editorFindNoteNear") static function findNoteNear(index:Int, lane:Int, position:Float, tolerance:Float, strumlineCount:Int):Int64;
	@:native("editorFindNotesNear") static function _findNotesNear(index:Int, lane:Int, position:Float, tolerance:Float, strumlineCount:Int):Int64;
	@:runtime inline static function findNotesNear(index:Int, lane:Int, position:Float, tolerance:Float, strumlineCount:Int):Int128 {
		return Int128.ofInt64(_findNotesNear(index, lane, position, tolerance, strumlineCount));
	}

	@:native("lowerBoundPos") static function lowerBoundPos(position:Float):Int64;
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

	@:runtime inline public static function getNote(atIndex:Int64):MetaNote {
		final kind = getNoteFields3(atIndex);
		return new MetaNote.MetaNoteImpl(getNoteFieldsPos(), getNoteFieldsDur(), kind);
	}

	public static function readCmd(atIndex:hl.I64, out:MetaNoteCmd):Void {
		final kind = getNoteFields3(atIndex);
		out.setFields(getNoteFieldsPos(), getNoteFieldsDur(), kind);
	}

	@:hlNative("chart_file", "getNotePosition")
	public static function getNotePosition(atIndex:hl.I64):Float {
		return 0.0;
	}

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

	@:hlNative("chart_file", "msToNoteDuration")
	public static function msToNoteDuration(ms:Float):Float {
		return 0.0;
	}

	@:hlNative("chart_file", "noteDurationToMs")
	public static function noteDurationToMs(duration:Float):Float {
		return 0.0;
	}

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

	@:hlNative("chart_file", "editorClearSelection")
	public static function editorClearSelection():Void {}
	@:hlNative("chart_file", "editorHasSelection")
	public static function editorHasSelection():Bool { return false; }
	@:hlNative("chart_file", "editorSelectionSize")
	static function _editorSelectionSize():hl.I64 { return 0; }
	public static function editorSelectionSize():Int128 { return Int128.ofInt64(cast _editorSelectionSize()); }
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
	static function _editorRemoveStagedRanges():hl.I64 { return 0; }
	public static function editorRemoveStagedRanges():Int128 { return Int128.ofInt64(cast _editorRemoveStagedRanges()); }
	@:hlNative("chart_file", "editorReplace")
	public static function editorReplace(oldId:hl.I64, position:Float, duration:Float, index:Int, type:Int, lane:Int):hl.I64 { return -1; }
	@:hlNative("chart_file", "editorCopy")
	public static function editorCopy():Bool { return false; }
	@:hlNative("chart_file", "editorCopyBegin")
	public static function editorCopyBegin():Void {}
	@:hlNative("chart_file", "editorCopyAddMarker")
	public static function editorCopyAddMarker(markerId:hl.I64):Bool { return false; }
	@:hlNative("chart_file", "editorCopyFinish")
	public static function editorCopyFinish():Bool { return false; }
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
	@:hlNative("chart_file", "editorSpamAdd")
	public static function editorSpamAdd(basePos:Float, step:Float, dur:Float, count:Float, index:Int, type:Int, lane:Int):hl.I64 { return -1; }
	@:hlNative("chart_file", "editorSpamUpdate")
	public static function editorSpamUpdate(id:hl.I64, basePos:Float, step:Float, dur:Float, count:Float, index:Int, type:Int, lane:Int):Bool { return false; }
	@:hlNative("chart_file", "editorSpamRemove")
	public static function editorSpamRemove(id:hl.I64):Bool { return false; }
	@:hlNative("chart_file", "editorSpamCount")
	public static function editorSpamCount():Int { return 0; }
	@:hlNative("chart_file", "editorSpamIdAt")
	public static function editorSpamIdAt(at:Int):hl.I64 { return -1; }
	@:hlNative("chart_file", "editorSpamBasePosAt")
	public static function editorSpamBasePosAt(at:Int):Float { return 0.0; }
	@:hlNative("chart_file", "editorSpamStepAt")
	public static function editorSpamStepAt(at:Int):Float { return 0.0; }
	@:hlNative("chart_file", "editorSpamDurAt")
	public static function editorSpamDurAt(at:Int):Float { return 0.0; }
	@:hlNative("chart_file", "editorSpamCountAt")
	public static function editorSpamCountAt(at:Int):Float { return 0.0; }
	@:hlNative("chart_file", "editorSpamIndexAt")
	public static function editorSpamIndexAt(at:Int):Int { return -1; }
	@:hlNative("chart_file", "editorSpamTypeAt")
	public static function editorSpamTypeAt(at:Int):Int { return -1; }
	@:hlNative("chart_file", "editorSpamLaneAt")
	public static function editorSpamLaneAt(at:Int):Int { return -1; }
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

	@:hlNative("chart_file", "addNote")
	public static function addNote(position:Float, duration:Float, index:Int, type:Int, lane:Int):hl.I64 {
		return 0;
	}

	@:hlNative("chart_file", "removeNote")
	public static function removeNote(atIndex:hl.I64):Void {}

	@:hlNative("chart_file", "saveChart")
	public static function saveChart():Bool {
		return false;
	}

	@:hlNative("chart_file", "getLength")
	static function _getLength():hl.I64 {
		return 0;
	}
	public static function getLength():Int128 {
		return Int128.ofInt64(cast _getLength());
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
	static function _resolveSkipFollowers(globalIndex:hl.I64, skipGapSeconds:Float, state:Int):hl.I64 {
		return 0;
	}
	public static function resolveSkipFollowersInt64(globalIndex:Int64, skipGapSeconds:Float, state:Int):Int64 {
		return cast _resolveSkipFollowers(cast globalIndex, skipGapSeconds, state);
	}
	public static function resolveSkipFollowers(globalIndex:hl.I64, skipGapSeconds:Float, state:Int):Int128 {
		return Int128.ofInt64(cast _resolveSkipFollowers(globalIndex, skipGapSeconds, state));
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

	@:hlNative("chart_file", "timeSkipGroupCount")
	public static function timeSkipGroupCount():Int {
		return 0;
	}

	@:hlNative("chart_file", "timeSkipGroupLane")
	public static function timeSkipGroupLane(at:Int):Int {
		return 0;
	}

	@:hlNative("chart_file", "timeSkipGroupIndex")
	public static function timeSkipGroupIndex(at:Int):Int {
		return 0;
	}

	@:hlNative("chart_file", "timeSkipGroupType")
	public static function timeSkipGroupType(at:Int):Int {
		return 0;
	}

	@:hlNative("chart_file", "timeSkipGroupNotes")
	public static function timeSkipGroupNotes(at:Int):hl.I64 {
		return 0;
	}

	@:hlNative("chart_file", "timeSkipHi")
	public static function timeSkipHi():hl.I64 {
		return -1;
	}

	@:hlNative("chart_file", "timeGuidHi")
	public static function timeGuidHi():hl.I64 {
		return 0;
	}

	@:hlNative("chart_file", "timeGuidLo")
	public static function timeGuidLo():hl.I64 {
		return 0;
	}

	@:hlNative("chart_file", "judgePrepare")
	public static function judgePrepare(fromSec:Float, skipGapSec:Float):Int {
		return 0;
	}

	@:hlNative("chart_file", "judgeNext")
	public static function judgeNext():Bool {
		return false;
	}

	@:hlNative("chart_file", "judgePos")
	public static function judgePos():Float {
		return 0.0;
	}

	@:hlNative("chart_file", "judgeDur")
	public static function judgeDur():Float {
		return 0.0;
	}

	@:hlNative("chart_file", "judgeKind")
	public static function judgeKind():hl.I64 {
		return 0;
	}

	@:hlNative("chart_file", "judgeId")
	public static function judgeId():hl.I64 {
		return -1;
	}

	@:hlNative("chart_file", "judgeFollowers")
	public static function judgeFollowers():hl.I64 {
		return 0;
	}

	@:hlNative("chart_file", "judgeGroupSize")
	public static function judgeGroupSize():hl.I64 {
		return 1;
	}

	@:hlNative("chart_file", "judgeGuidHi")
	public static function judgeGuidHi():hl.I64 {
		return 0;
	}

	@:hlNative("chart_file", "judgeGuidLo")
	public static function judgeGuidLo():hl.I64 {
		return 0;
	}

	@:hlNative("chart_file", "judgeResolveFollowers")
	public static function judgeResolveFollowers(headId:hl.I64, skipGapSec:Float, state:Int):hl.I64 {
		return 0;
	}

	@:hlNative("chart_file", "judgeFindPlayerHit")
	public static function judgeFindPlayerHit(lane:Int, index:Int, posMs:Float, hitboxMs:Float, strumlineCount:Int):hl.I64 {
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

	@:hlNative("chart_file", "spamMarkerEndId")
	public static function spamMarkerEndId(id:hl.I64):hl.I64 {
		return -1;
	}

	@:hlNative("chart_file", "noteGuidHi")
	public static function noteGuidHi(id:hl.I64):hl.I64 {
		return 0;
	}

	@:hlNative("chart_file", "noteGuidLo")
	public static function noteGuidLo(id:hl.I64):hl.I64 {
		return 0;
	}


	@:hlNative("chart_file", "clearJudgements")
	public static function clearJudgements():Void {}

	@:hlNative("chart_file", "getNotesFromRange")
	static function _getNotesFromRange(strumlineCount:Int, lane:Int, index:Int, fromIndex:hl.I64, toIndex:hl.I64):hl.I64 {
		return 0;
	}
	public static function getNotesFromRange(strumlineCount:Int, lane:Int, index:Int, fromIndex:hl.I64, toIndex:hl.I64):Int128 {
		return Int128.ofInt64(cast _getNotesFromRange(strumlineCount, lane, index, fromIndex, toIndex));
	}

	@:hlNative("chart_file", "getRangeNoteAt")
	public static function getRangeNoteAt(at:Int):hl.I64 {
		return -1;
	}


	@:hlNative("chart_file", "stageNote")
	public static function stageNote(position:Float, duration:Float, index:Int, type:Int, lane:Int):Void {}

	@:hlNative("chart_file", "addNotes")
	static function _addNotes():hl.I64 {
		return 0;
	}
	public static function addNotes():Int128 {
		return Int128.ofInt64(cast _addNotes());
	}

	@:hlNative("chart_file", "stageRemovalRange")
	public static function stageRemovalRange(lo:hl.I64, hi:hl.I64):Void {}

	@:hlNative("chart_file", "removeNotesFromRangeArray")
	static function _removeNotesFromRangeArray():hl.I64 {
		return 0;
	}
	public static function removeNotesFromRangeArray():Int128 {
		return Int128.ofInt64(cast _removeNotesFromRangeArray());
	}

	@:hlNative("chart_file", "clearStaged")
	public static function clearStaged():Void {}


	@:hlNative("chart_file", "stageMirrorRange")
	public static function stageMirrorRange(lo:hl.I64, hi:hl.I64):Void {}

	@:hlNative("chart_file", "mirrorNotesFromSelectionRanges")
	static function _mirrorNotesFromSelectionRanges(indexLo:Int, indexHi:Int):hl.I64 {
		return 0;
	}
	public static function mirrorNotesFromSelectionRanges(indexLo:Int, indexHi:Int):Int128 {
		return Int128.ofInt64(cast _mirrorNotesFromSelectionRanges(indexLo, indexHi));
	}


	@:hlNative("chart_file", "stageShiftRange")
	public static function stageShiftRange(lo:hl.I64, hi:hl.I64):Void {}

	@:hlNative("chart_file", "shiftNotesFromSelectionRanges")
	static function _shiftNotesFromSelectionRanges(dIndex:Int, dLane:Int, mania:Int, strumlineCount:Int):hl.I64 {
		return 0;
	}
	public static function shiftNotesFromSelectionRanges(dIndex:Int, dLane:Int, mania:Int, strumlineCount:Int):Int128 {
		return Int128.ofInt64(cast _shiftNotesFromSelectionRanges(dIndex, dLane, mania, strumlineCount));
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


	@:hlNative("chart_file", "stageClipboardRange")
	public static function stageClipboardRange(lo:hl.I64, hi:hl.I64):Void {}

	@:hlNative("chart_file", "clipboardCopy")
	static function _clipboardCopy():hl.I64 {
		return 0;
	}
	public static function clipboardCopy():Int128 {
		return Int128.ofInt64(cast _clipboardCopy());
	}

	@:hlNative("chart_file", "clipboardPaste")
	static function _clipboardPaste(anchorPos:Float, originIndex:Int, originLane:Int, mania:Int, strumlineCount:Int):hl.I64 {
		return 0;
	}
	public static function clipboardPaste(anchorPos:Float, originIndex:Int, originLane:Int, mania:Int, strumlineCount:Int):Int128 {
		return Int128.ofInt64(cast _clipboardPaste(anchorPos, originIndex, originLane, mania, strumlineCount));
	}

	@:hlNative("chart_file", "clipboardCount")
	static function _clipboardCount():hl.I64 {
		return 0;
	}
	public static function clipboardCount():Int128 {
		return Int128.ofInt64(cast _clipboardCount());
	}

	@:hlNative("chart_file", "clipboardHas")
	public static function clipboardHas():Bool {
		return false;
	}

	@:hlNative("chart_file", "clipboardClear")
	public static function clipboardClear():Void {}


	@:hlNative("chart_file", "captureRemovalSnapshot")
	public static function captureRemovalSnapshot():Int {
		return -1;
	}

	@:hlNative("chart_file", "replayRemovalSnapshot")
	static function _replayRemovalSnapshot(id:Int):hl.I64 {
		return 0;
	}
	public static function replayRemovalSnapshot(id:Int):Int128 {
		return Int128.ofInt64(cast _replayRemovalSnapshot(id));
	}

	@:hlNative("chart_file", "dropRemovalSnapshot")
	public static function dropRemovalSnapshot(id:Int):Void {}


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
	static function _findNotesNear(index:Int, lane:Int, position:Float, tolerance:Float, strumlineCount:Int):hl.I64 {
		return 0;
	}
	public static function findNotesNear(index:Int, lane:Int, position:Float, tolerance:Float, strumlineCount:Int):Int128 {
		return Int128.ofInt64(cast _findNotesNear(index, lane, position, tolerance, strumlineCount));
	}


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
