#define HL_NAME(n) chart_file_##n

#include "chart_file_core.cpp"
#include <hl.h>


HL_PRIM void HL_NAME(loadChart)(vstring* inFile) {
    const char* path = hl_to_utf8(inFile->bytes);
    core_loadChart(path);
}

HL_PRIM double HL_NAME(getNote_pos)(int64_t atIndex) {
    return core_getNote_pos(atIndex);
}

HL_PRIM double HL_NAME(getNote_dur)(int64_t atIndex) {
    return core_getNote_dur(atIndex);
}

HL_PRIM int64_t HL_NAME(getNote_kind)(int64_t atIndex) {
    return (int64_t)core_getNote_kind(atIndex);
}

HL_PRIM int64_t HL_NAME(getNoteFields3)(int64_t atIndex) {
    return core_getNoteFields3(atIndex);
}
HL_PRIM double HL_NAME(getNoteFieldsPos)(_NO_ARG) {
    return core_getNoteFieldsPos();
}
HL_PRIM double HL_NAME(getNoteFieldsDur)(_NO_ARG) {
    return core_getNoteFieldsDur();
}

HL_PRIM int64_t HL_NAME(addNote)(double position, double duration, int index, int type, int lane) {
    return core_addNote(position, duration, index, type, lane);
}

HL_PRIM int64_t HL_NAME(insertNoteAtId)(int64_t id, double position, double duration, int index, int type, int lane) {
    return core_insertNoteAtId(id, position, duration, index, type, lane);
}

HL_PRIM void HL_NAME(removeNote)(int64_t globalIndex) {
    core_removeNote(globalIndex);
}

HL_PRIM bool HL_NAME(saveChart)(_NO_ARG) {
    return core_saveChart();
}

HL_PRIM int64_t HL_NAME(getLength)(_NO_ARG) {
    return core_getLength();
}

HL_PRIM void HL_NAME(destroyChart)(_NO_ARG) {
    core_destroyChart();
}

HL_PRIM bool HL_NAME(getJudgement)(int64_t globalIndex) {
    return core_getJudgement(globalIndex);
}

HL_PRIM void HL_NAME(setJudgement)(int64_t globalIndex, bool value) {
    core_setJudgement(globalIndex, value);
}

HL_PRIM bool HL_NAME(getHitFlag)(int64_t globalIndex) {
    return core_getHitFlag(globalIndex);
}

HL_PRIM void HL_NAME(setHitFlag)(int64_t globalIndex, bool value) {
    core_setHitFlag(globalIndex, value);
}

HL_PRIM void HL_NAME(setJudgeState)(int64_t globalIndex, int state) {
    core_setJudgeState(globalIndex, state);
}

HL_PRIM void HL_NAME(setEditorMode)(bool value) {
    core_setEditorMode(value);
}


HL_PRIM void HL_NAME(clearJudgements)(_NO_ARG) {
    core_clearJudgements();
}


HL_PRIM int64_t HL_NAME(getNotesFromRange)(int strumlineCount, int lane, int index,
    int64_t fromIndex, int64_t toIndex) {
    return core_getNotesFromRange(strumlineCount, lane, index, fromIndex, toIndex);
}

HL_PRIM int64_t HL_NAME(getRangeNoteAt)(int at) {
    return core_getRangeNoteAt(at);
}


HL_PRIM void HL_NAME(stageNote)(double position, double duration, int index, int type, int lane) {
    core_stageNote(position, duration, index, type, lane);
}

HL_PRIM int64_t HL_NAME(addNotes)(_NO_ARG) {
    return core_addNotes();
}

HL_PRIM void HL_NAME(stageRemovalRange)(int64_t lo, int64_t hi) {
    core_stageRemovalRange(lo, hi);
}

HL_PRIM int64_t HL_NAME(removeNotesFromRangeArray)(_NO_ARG) {
    return core_removeNotesFromRangeArray();
}

HL_PRIM void HL_NAME(clearStaged)(_NO_ARG) {
    core_clearStaged();
}

HL_PRIM int HL_NAME(getAddedRangeCount)(_NO_ARG) {
    return core_getAddedRangeCount();
}

HL_PRIM int64_t HL_NAME(getAddedRangeLo)(int at) {
    return core_getAddedRangeLo(at);
}

HL_PRIM int64_t HL_NAME(getAddedRangeHi)(int at) {
    return core_getAddedRangeHi(at);
}


HL_PRIM void HL_NAME(stageMirrorRange)(int64_t lo, int64_t hi) {
    core_stageMirrorRange(lo, hi);
}

HL_PRIM int64_t HL_NAME(mirrorNotesFromSelectionRanges)(int indexLo, int indexHi) {
    return core_mirrorNotesFromSelectionRanges(indexLo, indexHi);
}


HL_PRIM void HL_NAME(stageShiftRange)(int64_t lo, int64_t hi) {
    core_stageShiftRange(lo, hi);
}

HL_PRIM int64_t HL_NAME(shiftNotesFromSelectionRanges)(int dIndex, int dLane,
    int mania, int strumlineCount) {
    return core_shiftNotesFromSelectionRanges(dIndex, dLane, mania, strumlineCount);
}


HL_PRIM int64_t HL_NAME(lowerBoundPos)(double position) {
    return core_lowerBoundPos(position);
}

HL_PRIM int64_t HL_NAME(upperBoundPos)(double position) {
    return core_upperBoundPos(position);
}

HL_PRIM int HL_NAME(getJudgeState)(int64_t globalIndex) {
    return core_getJudgeState(globalIndex);
}

HL_PRIM int64_t HL_NAME(timePrepare)(double fromSec, double toSec, double skipGapSec) {
    return core_timePrepare(fromSec, toSec, skipGapSec);
}
HL_PRIM bool HL_NAME(timeNext)(_NO_ARG) {
    return core_timeNext();
}
HL_PRIM double HL_NAME(timePos)(_NO_ARG) {
    return core_timePos();
}
HL_PRIM double HL_NAME(timeDur)(_NO_ARG) {
    return core_timeDur();
}
HL_PRIM int64_t HL_NAME(timeKind)(_NO_ARG) {
    return core_timeKind();
}
HL_PRIM int64_t HL_NAME(timeId)(_NO_ARG) {
    return core_timeId();
}
HL_PRIM int64_t HL_NAME(timeSkipLo)(_NO_ARG) {
    return core_timeSkipLo();
}
HL_PRIM int HL_NAME(timeSkipGroupCount)(_NO_ARG) {
    return core_timeSkipGroupCount();
}
HL_PRIM int HL_NAME(timeSkipGroupLane)(int at) {
    return core_timeSkipGroupLane(at);
}
HL_PRIM int HL_NAME(timeSkipGroupIndex)(int at) {
    return core_timeSkipGroupIndex(at);
}
HL_PRIM int HL_NAME(timeSkipGroupType)(int at) {
    return core_timeSkipGroupType(at);
}
HL_PRIM int64_t HL_NAME(timeSkipGroupNotes)(int at) {
    return core_timeSkipGroupNotes(at);
}
HL_PRIM int64_t HL_NAME(timeSkipHi)(_NO_ARG) {
    return core_timeSkipHi();
}
HL_PRIM int64_t HL_NAME(timeGuidHi)(_NO_ARG) {
    return (int64_t)core_timeGuidHi();
}
HL_PRIM int64_t HL_NAME(timeGuidLo)(_NO_ARG) {
    return (int64_t)core_timeGuidLo();
}
HL_PRIM int HL_NAME(judgePrepare)(double fromSec, double skipGapSec) {
    return core_judgePrepare(fromSec, skipGapSec);
}
HL_PRIM bool HL_NAME(judgeNext)(_NO_ARG) {
    return core_judgeNext();
}
HL_PRIM double HL_NAME(judgePos)(_NO_ARG) {
    return core_judgePos();
}
HL_PRIM double HL_NAME(judgeDur)(_NO_ARG) {
    return core_judgeDur();
}
HL_PRIM int64_t HL_NAME(judgeKind)(_NO_ARG) {
    return (int64_t)core_judgeKind();
}
HL_PRIM int64_t HL_NAME(judgeId)(_NO_ARG) {
    return core_judgeId();
}
HL_PRIM int64_t HL_NAME(judgeFollowers)(_NO_ARG) {
    return (int64_t)core_judgeFollowers();
}
HL_PRIM int64_t HL_NAME(judgeGroupSize)(_NO_ARG) {
    return (int64_t)core_judgeGroupSize();
}
HL_PRIM int64_t HL_NAME(judgeGuidHi)(_NO_ARG) {
    return (int64_t)core_judgeGuidHi();
}
HL_PRIM int64_t HL_NAME(judgeGuidLo)(_NO_ARG) {
    return (int64_t)core_judgeGuidLo();
}
HL_PRIM int64_t HL_NAME(judgeResolveFollowers)(int64_t headId, double skipGapSec, int state) {
    return core_judgeResolveFollowers(headId, skipGapSec, state);
}
HL_PRIM int64_t HL_NAME(judgeFindPlayerHit)(int lane, int index, double posMs, double hitboxMs,
    int strumlineCount) {
    return core_judgeFindPlayerHit(lane, index, posMs, hitboxMs, strumlineCount);
}
HL_PRIM double HL_NAME(holdThreshold)(int64_t id, double baseThreshold, double sustainDuration,
    double minThreshold, double resetBuffer, double farFactor) {
    return core_holdThreshold(id, baseThreshold, sustainDuration, minThreshold, resetBuffer, farFactor);
}
HL_PRIM int64_t HL_NAME(findPlayerHitNote)(int lane, int index, double posMs, double hitboxMs,
    double winLoMs, double winHiMs, int strumlineCount) {
    return core_findPlayerHitNote(lane, index, posMs, hitboxMs, winLoMs, winHiMs, strumlineCount);
}
HL_PRIM int64_t HL_NAME(resolveSkipFollowers)(int64_t headIndex, double skipGapSec, int state) {
    return core_resolveSkipFollowers(headIndex, skipGapSec, state);
}
HL_PRIM int64_t HL_NAME(spamMarkerEndId)(int64_t id) {
    return core_spamMarkerEndId(id);
}
HL_PRIM int64_t HL_NAME(noteGuidHi)(int64_t id) {
    return (int64_t)core_noteGuidHi(id);
}
HL_PRIM int64_t HL_NAME(noteGuidLo)(int64_t id) {
    return (int64_t)core_noteGuidLo(id);
}

DEFINE_PRIM(_VOID, loadChart, _STRING)
DEFINE_PRIM(_I64,  lowerBoundPos, _F64)
DEFINE_PRIM(_I64,  upperBoundPos, _F64)
DEFINE_PRIM(_F64,  getNote_pos, _I64)
DEFINE_PRIM(_F64,  getNote_dur, _I64)
DEFINE_PRIM(_I64,  getNote_kind, _I64)
DEFINE_PRIM(_I64,  getNoteFields3, _I64)
DEFINE_PRIM(_F64,  getNoteFieldsPos, _NO_ARG)
DEFINE_PRIM(_F64,  getNoteFieldsDur, _NO_ARG)
DEFINE_PRIM(_I64,  addNote, _F64 _F64 _I32 _I32 _I32)
DEFINE_PRIM(_I64,  insertNoteAtId, _I64 _F64 _F64 _I32 _I32 _I32)
DEFINE_PRIM(_VOID, removeNote, _I64)
HL_PRIM int64_t HL_NAME(packNoteKind)(int index, int type, int lane) {
    return core_packNoteKind(index, type, lane);
}
HL_PRIM int HL_NAME(kindIndex)(int64_t kind) { return core_kindIndex(kind); }
HL_PRIM int HL_NAME(kindType)(int64_t kind) { return core_kindType(kind); }
HL_PRIM int HL_NAME(kindLane)(int64_t kind) { return core_kindLane(kind); }
HL_PRIM double HL_NAME(msToNotePosition)(double ms) { return core_msToNotePosition(ms); }
HL_PRIM double HL_NAME(notePositionToMs)(double position) { return core_notePositionToMs(position); }
HL_PRIM double HL_NAME(msToNoteDuration)(double ms) { return core_msToNoteDuration(ms); }
HL_PRIM double HL_NAME(noteDurationToMs)(double duration) { return core_noteDurationToMs(duration); }
HL_PRIM double HL_NAME(getNotePosition)(int64_t atIndex) { return core_getNotePosition(atIndex); }

HL_PRIM double HL_NAME(editorSnapTimeMs)(double timeMs, double stepMs) {
    return core_editorSnapTimeMs(timeMs, stepMs);
}
HL_PRIM double HL_NAME(editorClampHoldDurationMs)(double durMs, double stepMs) {
    return core_editorClampHoldDurationMs(durMs, stepMs);
}
HL_PRIM double HL_NAME(editorHoldDurationFromCursorMs)(double cursorMs, double noteMs, double stepMs) {
    return core_editorHoldDurationFromCursorMs(cursorMs, noteMs, stepMs);
}
HL_PRIM int64_t HL_NAME(editorReplaceNote)(int64_t oldId, double position, double duration,
    int index, int type, int lane) {
    return core_editorReplaceNote(oldId, position, duration, index, type, lane);
}
HL_PRIM int HL_NAME(editorNoteType)(int64_t id) { return core_editorNoteType(id); }
HL_PRIM int64_t HL_NAME(editorSpamAdd)(double basePos, double step, double dur, double count,
    int index, int type, int lane) {
    return core_editorSpamAdd(basePos, step, dur, count, index, type, lane);
}
HL_PRIM bool HL_NAME(editorSpamUpdate)(int64_t id, double basePos, double step, double dur,
    double count, int index, int type, int lane) {
    return core_editorSpamUpdate(id, basePos, step, dur, count, index, type, lane);
}
HL_PRIM bool HL_NAME(editorSpamRemove)(int64_t id) { return core_editorSpamRemove(id); }
HL_PRIM int HL_NAME(editorSpamCount)(_NO_ARG) { return core_editorSpamCount(); }
HL_PRIM int64_t HL_NAME(editorSpamIdAt)(int at) { return core_editorSpamIdAt(at); }
HL_PRIM double HL_NAME(editorSpamBasePosAt)(int at) { return core_editorSpamBasePosAt(at); }
HL_PRIM double HL_NAME(editorSpamStepAt)(int at) { return core_editorSpamStepAt(at); }
HL_PRIM double HL_NAME(editorSpamDurAt)(int at) { return core_editorSpamDurAt(at); }
HL_PRIM double HL_NAME(editorSpamCountAt)(int at) { return core_editorSpamCountAt(at); }
HL_PRIM int HL_NAME(editorSpamIndexAt)(int at) { return core_editorSpamIndexAt(at); }
HL_PRIM int HL_NAME(editorSpamTypeAt)(int at) { return core_editorSpamTypeAt(at); }
HL_PRIM int HL_NAME(editorSpamLaneAt)(int at) { return core_editorSpamLaneAt(at); }

DEFINE_PRIM(_BOOL, saveChart, _NO_ARG)
DEFINE_PRIM(_I64,  getLength, _NO_ARG)
DEFINE_PRIM(_VOID, destroyChart, _NO_ARG)
DEFINE_PRIM(_BOOL, getJudgement, _I64)
DEFINE_PRIM(_VOID, setJudgement, _I64 _BOOL)
DEFINE_PRIM(_BOOL, getHitFlag, _I64)
DEFINE_PRIM(_VOID, setHitFlag, _I64 _BOOL)
DEFINE_PRIM(_VOID, setJudgeState, _I64 _I32)
DEFINE_PRIM(_VOID, setEditorMode, _BOOL)
DEFINE_PRIM(_VOID, clearJudgements, _NO_ARG)
DEFINE_PRIM(_I64,  getNotesFromRange, _I32 _I32 _I32 _I64 _I64)
DEFINE_PRIM(_I64,  getRangeNoteAt, _I32)
DEFINE_PRIM(_VOID, stageNote, _F64 _F64 _I32 _I32 _I32)
DEFINE_PRIM(_I64,  addNotes, _NO_ARG)
DEFINE_PRIM(_VOID, stageRemovalRange, _I64 _I64)
DEFINE_PRIM(_I64,  removeNotesFromRangeArray, _NO_ARG)
DEFINE_PRIM(_VOID, clearStaged, _NO_ARG)
DEFINE_PRIM(_I32,  getAddedRangeCount, _NO_ARG)
DEFINE_PRIM(_I64,  getAddedRangeLo, _I32)
DEFINE_PRIM(_I64,  getAddedRangeHi, _I32)
DEFINE_PRIM(_VOID, stageMirrorRange, _I64 _I64)
DEFINE_PRIM(_I64,  mirrorNotesFromSelectionRanges, _I32 _I32)
DEFINE_PRIM(_VOID, stageShiftRange, _I64 _I64)
DEFINE_PRIM(_I64,  shiftNotesFromSelectionRanges, _I32 _I32 _I32 _I32)
DEFINE_PRIM(_I32,  getJudgeState, _I64)
DEFINE_PRIM(_I64,  timePrepare, _F64 _F64 _F64)
DEFINE_PRIM(_BOOL, timeNext, _NO_ARG)
DEFINE_PRIM(_F64,  timePos, _NO_ARG)
DEFINE_PRIM(_F64,  timeDur, _NO_ARG)
DEFINE_PRIM(_I64,  timeKind, _NO_ARG)
DEFINE_PRIM(_I64,  timeId, _NO_ARG)
DEFINE_PRIM(_I64,  timeSkipLo, _NO_ARG)
DEFINE_PRIM(_I32,  timeSkipGroupCount, _NO_ARG)
DEFINE_PRIM(_I32,  timeSkipGroupLane, _I32)
DEFINE_PRIM(_I32,  timeSkipGroupIndex, _I32)
DEFINE_PRIM(_I32,  timeSkipGroupType, _I32)
DEFINE_PRIM(_I64,  timeSkipGroupNotes, _I32)
DEFINE_PRIM(_I64,  timeSkipHi, _NO_ARG)
DEFINE_PRIM(_I64,  timeGuidHi, _NO_ARG)
DEFINE_PRIM(_I64,  timeGuidLo, _NO_ARG)
DEFINE_PRIM(_I32,  judgePrepare, _F64 _F64)
DEFINE_PRIM(_BOOL, judgeNext, _NO_ARG)
DEFINE_PRIM(_F64,  judgePos, _NO_ARG)
DEFINE_PRIM(_F64,  judgeDur, _NO_ARG)
DEFINE_PRIM(_I64,  judgeKind, _NO_ARG)
DEFINE_PRIM(_I64,  judgeId, _NO_ARG)
DEFINE_PRIM(_I64,  judgeFollowers, _NO_ARG)
DEFINE_PRIM(_I64,  judgeGroupSize, _NO_ARG)
DEFINE_PRIM(_I64,  judgeGuidHi, _NO_ARG)
DEFINE_PRIM(_I64,  judgeGuidLo, _NO_ARG)
DEFINE_PRIM(_I64,  judgeResolveFollowers, _I64 _F64 _I32)
DEFINE_PRIM(_I64,  judgeFindPlayerHit, _I32 _I32 _F64 _F64 _I32)
DEFINE_PRIM(_F64,  holdThreshold, _I64 _F64 _F64 _F64 _F64 _F64)
DEFINE_PRIM(_I64,  findPlayerHitNote, _I32 _I32 _F64 _F64 _F64 _F64 _I32)
DEFINE_PRIM(_I64,  spamMarkerEndId, _I64)
DEFINE_PRIM(_I64,  noteGuidHi, _I64)
DEFINE_PRIM(_I64,  noteGuidLo, _I64)
DEFINE_PRIM(_I64,  resolveSkipFollowers, _I64 _F64 _I32)
DEFINE_PRIM(_I64,  packNoteKind, _I32 _I32 _I32)
DEFINE_PRIM(_I32,  kindIndex, _I64)
DEFINE_PRIM(_I32,  kindType, _I64)
DEFINE_PRIM(_I32,  kindLane, _I64)
DEFINE_PRIM(_F64,  msToNotePosition, _F64)
DEFINE_PRIM(_F64,  notePositionToMs, _F64)
DEFINE_PRIM(_F64,  msToNoteDuration, _F64)
DEFINE_PRIM(_F64,  noteDurationToMs, _F64)
DEFINE_PRIM(_F64,  getNotePosition, _I64)
DEFINE_PRIM(_F64,  editorSnapTimeMs, _F64 _F64)
DEFINE_PRIM(_F64,  editorClampHoldDurationMs, _F64 _F64)
DEFINE_PRIM(_F64,  editorHoldDurationFromCursorMs, _F64 _F64 _F64)
DEFINE_PRIM(_I64,  editorReplaceNote, _I64 _F64 _F64 _I32 _I32 _I32)
DEFINE_PRIM(_I32,  editorNoteType, _I64)
DEFINE_PRIM(_I64,  editorSpamAdd, _F64 _F64 _F64 _F64 _I32 _I32 _I32)
DEFINE_PRIM(_BOOL, editorSpamUpdate, _I64 _F64 _F64 _F64 _F64 _I32 _I32 _I32)
DEFINE_PRIM(_BOOL, editorSpamRemove, _I64)
DEFINE_PRIM(_I32,  editorSpamCount, _NO_ARG)
DEFINE_PRIM(_I64,  editorSpamIdAt, _I32)
DEFINE_PRIM(_F64,  editorSpamBasePosAt, _I32)
DEFINE_PRIM(_F64,  editorSpamStepAt, _I32)
DEFINE_PRIM(_F64,  editorSpamDurAt, _I32)
DEFINE_PRIM(_F64,  editorSpamCountAt, _I32)
DEFINE_PRIM(_I32,  editorSpamIndexAt, _I32)
DEFINE_PRIM(_I32,  editorSpamTypeAt, _I32)
DEFINE_PRIM(_I32,  editorSpamLaneAt, _I32)
HL_PRIM void HL_NAME(editorClearSelection)(_NO_ARG) { core_editorClearSelection(); }
HL_PRIM bool HL_NAME(editorHasSelection)(_NO_ARG) { return core_editorHasSelection(); }
HL_PRIM int64_t HL_NAME(editorSelectionSize)(_NO_ARG) { return core_editorSelectionSize(); }
HL_PRIM void HL_NAME(editorSelectAll)(_NO_ARG) { core_editorSelectAll(); }
HL_PRIM bool HL_NAME(editorToggleSelected)(int64_t id) { return core_editorToggleSelected(id); }
HL_PRIM bool HL_NAME(editorIsSelected)(int64_t id) { return core_editorIsSelected(id); }
HL_PRIM void HL_NAME(editorStageSelectionRange)(int64_t lo, int64_t hi) { core_editorStageSelectionRange(lo, hi); }
HL_PRIM void HL_NAME(editorClearSelectionStage)(_NO_ARG) { core_editorClearSelectionStage(); }
HL_PRIM void HL_NAME(editorSelectStaged)(_NO_ARG) { core_editorSelectStaged(); }
HL_PRIM void HL_NAME(editorAddStagedToSelection)(_NO_ARG) { core_editorAddStagedToSelection(); }
HL_PRIM int HL_NAME(editorSelectionRangeCount)(_NO_ARG) { return core_editorSelectionRangeCount(); }
HL_PRIM int64_t HL_NAME(editorSelectionRangeLo)(int at) { return core_editorSelectionRangeLo(at); }
HL_PRIM int64_t HL_NAME(editorSelectionRangeHi)(int at) { return core_editorSelectionRangeHi(at); }
HL_PRIM int64_t HL_NAME(editorAdd)(double position, double duration, int index, int type, int lane) {
    return core_editorAdd(position, duration, index, type, lane);
}
HL_PRIM bool HL_NAME(editorRemove)(int64_t id) { return core_editorRemove(id); }
HL_PRIM int64_t HL_NAME(editorRemoveStagedRanges)(_NO_ARG) { return core_editorRemoveStagedRanges(); }
HL_PRIM int64_t HL_NAME(editorReplace)(int64_t oldId, double position, double duration, int index, int type, int lane) {
    return core_editorReplace(oldId, position, duration, index, type, lane);
}
HL_PRIM bool HL_NAME(editorCopy)(_NO_ARG) { return core_editorCopy(); }
HL_PRIM void HL_NAME(editorCopyBegin)(_NO_ARG) { core_editorCopyBegin(); }
HL_PRIM bool HL_NAME(editorCopyAddMarker)(int64_t id) { return core_editorCopyAddMarker(id); }
HL_PRIM bool HL_NAME(editorCopyFinish)(_NO_ARG) { return core_editorCopyFinish(); }
HL_PRIM bool HL_NAME(editorCut)(_NO_ARG) { return core_editorCut(); }
HL_PRIM bool HL_NAME(editorPaste)(double anchorPos, int originIndex, int originLane, int mania, int strumlineCount) {
    return core_editorPaste(anchorPos, originIndex, originLane, mania, strumlineCount);
}
HL_PRIM bool HL_NAME(editorMirrorSelection)(_NO_ARG) { return core_editorMirrorSelection(); }
HL_PRIM bool HL_NAME(editorShiftSelection)(int dIndex, int dLane, int mania, int strumlineCount) {
    return core_editorShiftSelection(dIndex, dLane, mania, strumlineCount);
}
HL_PRIM bool HL_NAME(editorDeleteSelection)(_NO_ARG) { return core_editorDeleteSelection(); }
HL_PRIM bool HL_NAME(editorUndo)(_NO_ARG) { return core_editorUndo(); }
HL_PRIM bool HL_NAME(editorRedo)(_NO_ARG) { return core_editorRedo(); }
HL_PRIM bool HL_NAME(editorCanUndo)(_NO_ARG) { return core_editorCanUndo(); }
HL_PRIM bool HL_NAME(editorCanRedo)(_NO_ARG) { return core_editorCanRedo(); }
HL_PRIM int64_t HL_NAME(editorSetHoldDurationMs)(int64_t id, double durMs, double stepMs) {
    return core_editorSetHoldDurationMs(id, durMs, stepMs);
}
HL_PRIM int64_t HL_NAME(editorRetypeHeld)(int64_t id, int penType) { return core_editorRetypeHeld(id, penType); }

DEFINE_PRIM(_VOID, editorClearSelection, _NO_ARG)
DEFINE_PRIM(_BOOL, editorHasSelection, _NO_ARG)
DEFINE_PRIM(_I64,  editorSelectionSize, _NO_ARG)
DEFINE_PRIM(_VOID, editorSelectAll, _NO_ARG)
DEFINE_PRIM(_BOOL, editorToggleSelected, _I64)
DEFINE_PRIM(_BOOL, editorIsSelected, _I64)
DEFINE_PRIM(_VOID, editorStageSelectionRange, _I64 _I64)
DEFINE_PRIM(_VOID, editorClearSelectionStage, _NO_ARG)
DEFINE_PRIM(_VOID, editorSelectStaged, _NO_ARG)
DEFINE_PRIM(_VOID, editorAddStagedToSelection, _NO_ARG)
DEFINE_PRIM(_I32,  editorSelectionRangeCount, _NO_ARG)
DEFINE_PRIM(_I64,  editorSelectionRangeLo, _I32)
DEFINE_PRIM(_I64,  editorSelectionRangeHi, _I32)
DEFINE_PRIM(_I64,  editorAdd, _F64 _F64 _I32 _I32 _I32)
DEFINE_PRIM(_BOOL, editorRemove, _I64)
DEFINE_PRIM(_I64,  editorRemoveStagedRanges, _NO_ARG)
DEFINE_PRIM(_I64,  editorReplace, _I64 _F64 _F64 _I32 _I32 _I32)
DEFINE_PRIM(_BOOL, editorCopy, _NO_ARG)
DEFINE_PRIM(_VOID, editorCopyBegin, _NO_ARG)
DEFINE_PRIM(_BOOL, editorCopyAddMarker, _I64)
DEFINE_PRIM(_BOOL, editorCopyFinish, _NO_ARG)
DEFINE_PRIM(_BOOL, editorCut, _NO_ARG)
DEFINE_PRIM(_BOOL, editorPaste, _F64 _I32 _I32 _I32 _I32)
DEFINE_PRIM(_BOOL, editorMirrorSelection, _NO_ARG)
DEFINE_PRIM(_BOOL, editorShiftSelection, _I32 _I32 _I32 _I32)
DEFINE_PRIM(_BOOL, editorDeleteSelection, _NO_ARG)
DEFINE_PRIM(_BOOL, editorUndo, _NO_ARG)
DEFINE_PRIM(_BOOL, editorRedo, _NO_ARG)
DEFINE_PRIM(_BOOL, editorCanUndo, _NO_ARG)
DEFINE_PRIM(_BOOL, editorCanRedo, _NO_ARG)
DEFINE_PRIM(_I64,  editorSetHoldDurationMs, _I64 _F64 _F64)
DEFINE_PRIM(_I64,  editorRetypeHeld, _I64 _I32)

HL_PRIM int64_t HL_NAME(editorFindNoteByData)(double position, double duration, int index, int type, int lane) {
    return core_editorFindNoteByData(position, duration, index, type, lane);
}
DEFINE_PRIM(_I64, editorFindNoteByData, _F64 _F64 _I32 _I32 _I32)

HL_PRIM bool HL_NAME(noteFieldsEqual)(double posA, double durA, int64_t kindA, double posB, double durB, int64_t kindB) {
    return core_noteFieldsEqual(posA, durA, kindA, posB, durB, kindB);
}
DEFINE_PRIM(_BOOL, noteFieldsEqual, _F64 _F64 _I64 _F64 _F64 _I64)

HL_PRIM void HL_NAME(stageClipboardRange)(int64_t lo, int64_t hi) { core_stageClipboardRange(lo, hi); }
HL_PRIM int64_t HL_NAME(clipboardCopy)(_NO_ARG) { return core_clipboardCopy(); }
HL_PRIM int64_t HL_NAME(clipboardPaste)(double anchorPos, int index, int lane, int mania, int strumlineCount) {
    return core_clipboardPaste(anchorPos, index, lane, mania, strumlineCount);
}
HL_PRIM int64_t HL_NAME(clipboardCount)(_NO_ARG) { return core_clipboardCount(); }
HL_PRIM bool HL_NAME(clipboardHas)(_NO_ARG) { return core_clipboardHas(); }
HL_PRIM void HL_NAME(clipboardClear)(_NO_ARG) { core_clipboardClear(); }
HL_PRIM int HL_NAME(captureRemovalSnapshot)(_NO_ARG) { return core_captureRemovalSnapshot(); }
HL_PRIM int64_t HL_NAME(replayRemovalSnapshot)(int id) { return core_replayRemovalSnapshot(id); }
HL_PRIM void HL_NAME(dropRemovalSnapshot)(int id) { core_dropRemovalSnapshot(id); }
HL_PRIM int64_t HL_NAME(editorFindNoteAt)(int index, int lane, double position, int strumlineCount) {
    return core_findNoteAt(index, lane, position, strumlineCount);
}
HL_PRIM int64_t HL_NAME(editorFindNoteAtSlot)(int index, int lane, double position) {
    return core_findNoteAtSlot(index, lane, position);
}
HL_PRIM int64_t HL_NAME(editorFindNoteNear)(int index, int lane, double position, double tolerance, int strumlineCount) {
    return core_findNoteNear(index, lane, position, tolerance, strumlineCount);
}
HL_PRIM int64_t HL_NAME(editorFindNotesNear)(int index, int lane, double position, double tolerance, int strumlineCount) {
    return core_findNotesNear(index, lane, position, tolerance, strumlineCount);
}
DEFINE_PRIM(_VOID, stageClipboardRange, _I64 _I64)
DEFINE_PRIM(_I64,  clipboardCopy, _NO_ARG)
DEFINE_PRIM(_I64,  clipboardPaste, _F64 _I32 _I32 _I32 _I32)
DEFINE_PRIM(_I64,  clipboardCount, _NO_ARG)
DEFINE_PRIM(_BOOL, clipboardHas, _NO_ARG)
DEFINE_PRIM(_VOID, clipboardClear, _NO_ARG)
DEFINE_PRIM(_I32,  captureRemovalSnapshot, _NO_ARG)
DEFINE_PRIM(_I64,  replayRemovalSnapshot, _I32)
DEFINE_PRIM(_VOID, dropRemovalSnapshot, _I32)
DEFINE_PRIM(_I64,  editorFindNoteAt, _I32 _I32 _F64 _I32)
DEFINE_PRIM(_I64,  editorFindNoteAtSlot, _I32 _I32 _F64)
DEFINE_PRIM(_I64,  editorFindNoteNear, _I32 _I32 _F64 _F64 _I32)
DEFINE_PRIM(_I64,  editorFindNotesNear, _I32 _I32 _F64 _F64 _I32)
