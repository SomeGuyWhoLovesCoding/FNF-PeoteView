#include "chart_file_core.cpp" 

void loadChart(const char* path) {
    core_loadChart(path);
}

void destroyChart() {
    core_destroyChart();
}

double getNote_pos(int64_t index) {
    return core_getNote_pos(index);
}

double getNote_dur(int64_t index) {
    return core_getNote_dur(index);
}

int64_t getNote_kind(int64_t index) {
    return (int64_t)core_getNote_kind(index);
}

bool getNoteFields(int64_t index, double* pos, double* dur, int64_t* kind) {
    double p_, d_;
    uint64_t k_;
    const bool ok = core_getNoteFields(index, p_, d_, k_);
    if (pos) *pos = p_;
    if (dur) *dur = d_;
    if (kind) *kind = (int64_t)k_;
    return ok;
}

int64_t getNoteFields3(int64_t index) { return core_getNoteFields3(index); }
double getNoteFieldsPos(void) { return core_getNoteFieldsPos(); }
double getNoteFieldsDur(void) { return core_getNoteFieldsDur(); }

int64_t addNote(double position, double duration, int index, int type, int lane) {
    return core_addNote(position, duration, index, type, lane);
}

int64_t insertNoteAtId(int64_t id, double position, double duration, int index, int type, int lane) {
    return core_insertNoteAtId(id, position, duration, index, type, lane);
}

void removeNote(int64_t globalIndex) {
    core_removeNote(globalIndex);
}

bool saveChart() {
    return core_saveChart();
}

int64_t getLength() {
    return core_getLength();
}


bool getJudgement(int64_t globalIndex) {
    return core_getJudgement(globalIndex);
}

void setJudgement(int64_t globalIndex, bool value) {
    core_setJudgement(globalIndex, value);
}

bool getHitFlag(int64_t globalIndex) {
    return core_getHitFlag(globalIndex);
}

void setHitFlag(int64_t globalIndex, bool value) {
    core_setHitFlag(globalIndex, value);
}

void setEditorMode(bool value) {
    core_setEditorMode(value);
}


void clearJudgements(void) {
    core_clearJudgements();
}


int64_t getNotesFromRange(int32_t strumlineCount, int32_t lane, int32_t index,
    int64_t fromIndex, int64_t toIndex) {
    return core_getNotesFromRange(strumlineCount, lane, index, fromIndex, toIndex);
}

int64_t getRangeNoteAt(int32_t at) {
    return core_getRangeNoteAt(at);
}


void stageNote(double position, double duration, int index, int type, int lane) {
    core_stageNote(position, duration, index, type, lane);
}

int64_t addNotes(void) {
    return core_addNotes();
}

void stageRemovalRange(int64_t lo, int64_t hi) {
    core_stageRemovalRange(lo, hi);
}

int64_t removeNotesFromRangeArray(void) {
    return core_removeNotesFromRangeArray();
}


void stageMirrorRange(int64_t lo, int64_t hi) {
    core_stageMirrorRange(lo, hi);
}

int64_t mirrorNotesFromSelectionRanges(int32_t indexLo, int32_t indexHi) {
    return core_mirrorNotesFromSelectionRanges(indexLo, indexHi);
}


void stageShiftRange(int64_t lo, int64_t hi) {
    core_stageShiftRange(lo, hi);
}

int64_t shiftNotesFromSelectionRanges(int32_t dIndex, int32_t dLane,
    int32_t mania, int32_t strumlineCount) {
    return core_shiftNotesFromSelectionRanges(dIndex, dLane, mania, strumlineCount);
}

void clearStaged(void) {
    core_clearStaged();
}

int32_t getAddedRangeCount(void) {
    return core_getAddedRangeCount();
}

int64_t getAddedRangeLo(int32_t at) {
    return core_getAddedRangeLo(at);
}

int64_t getAddedRangeHi(int32_t at) {
    return core_getAddedRangeHi(at);
}


void stageClipboardRange(int64_t lo, int64_t hi) {
    core_stageClipboardRange(lo, hi);
}

int64_t clipboardCopy(void) {
    return core_clipboardCopy();
}

int64_t clipboardPaste(double anchorPos, int32_t originIndex, int32_t originLane,
    int32_t mania, int32_t strumlineCount) {
    return core_clipboardPaste(anchorPos, originIndex, originLane, mania, strumlineCount);
}

int64_t clipboardCount(void) {
    return core_clipboardCount();
}

bool clipboardHas(void) {
    return core_clipboardHas();
}

void clipboardClear(void) {
    core_clipboardClear();
}


int32_t captureRemovalSnapshot(void) {
    return core_captureRemovalSnapshot();
}

int64_t replayRemovalSnapshot(int32_t id) {
    return core_replayRemovalSnapshot(id);
}

void dropRemovalSnapshot(int32_t id) {
    core_dropRemovalSnapshot(id);
}


int64_t editorFindNoteAt(int32_t index, int32_t lane, double position, int32_t strumlineCount) {
    return core_findNoteAt(index, lane, position, strumlineCount);
}

int64_t editorFindNoteAtSlot(int32_t index, int32_t lane, double position) {
    return core_findNoteAtSlot(index, lane, position);
}

int64_t editorFindNoteNear(int32_t index, int32_t lane, double position, double tolerance, int32_t strumlineCount) {
    return core_findNoteNear(index, lane, position, tolerance, strumlineCount);
}

int64_t editorFindNotesNear(int32_t index, int32_t lane, double position, double tolerance, int32_t strumlineCount) {
    return core_findNotesNear(index, lane, position, tolerance, strumlineCount);
}

int64_t lowerBoundPos(double position) {
    return core_lowerBoundPos(position);
}

int64_t upperBoundPos(double position) {
    return core_upperBoundPos(position);
}

int getJudgeState(int64_t globalIndex) {
    return core_getJudgeState(globalIndex);
}

void setJudgeState(int64_t globalIndex, int state) {
    core_setJudgeState(globalIndex, state);
}

int64_t timePrepare(double fromSec, double toSec, double skipGapSec) {
    return core_timePrepare(fromSec, toSec, skipGapSec);
}

bool timeNext(void) {
    return core_timeNext();
}

double timePos(void) {
    return core_timePos();
}

double timeDur(void) {
    return core_timeDur();
}

int64_t timeKind(void) {
    return core_timeKind();
}

int64_t packNoteKind(int index, int type, int lane) {
    return core_packNoteKind(index, type, lane);
}

int kindIndex(int64_t kind) {
    return core_kindIndex(kind);
}

int kindType(int64_t kind) {
    return core_kindType(kind);
}

int kindLane(int64_t kind) {
    return core_kindLane(kind);
}

double msToNotePosition(double ms) {
    return core_msToNotePosition(ms);
}

double notePositionToMs(double position) {
    return core_notePositionToMs(position);
}

double msToNoteDuration(double ms) {
    return core_msToNoteDuration(ms);
}

double noteDurationToMs(double duration) {
    return core_noteDurationToMs(duration);
}

double getNotePosition(int64_t atIndex) {
    return core_getNotePosition(atIndex);
}

double editorSnapTimeMs(double timeMs, double stepMs) {
    return core_editorSnapTimeMs(timeMs, stepMs);
}

double editorClampHoldDurationMs(double durMs, double stepMs) {
    return core_editorClampHoldDurationMs(durMs, stepMs);
}

double editorHoldDurationFromCursorMs(double cursorMs, double noteMs, double stepMs) {
    return core_editorHoldDurationFromCursorMs(cursorMs, noteMs, stepMs);
}

int64_t editorReplaceNote(int64_t oldId, double position, double duration,
    int index, int type, int lane) {
    return core_editorReplaceNote(oldId, position, duration, index, type, lane);
}

int editorNoteType(int64_t id) {
    return core_editorNoteType(id);
}

int64_t timeId(void) {
    return core_timeId();
}

int64_t timeSkipLo(void) {
    return core_timeSkipLo();
}

int timeSkipGroupCount(void) {
    return core_timeSkipGroupCount();
}

int timeSkipGroupLane(int at) {
    return core_timeSkipGroupLane(at);
}

int timeSkipGroupIndex(int at) {
    return core_timeSkipGroupIndex(at);
}

int timeSkipGroupType(int at) {
    return core_timeSkipGroupType(at);
}

int64_t timeSkipGroupNotes(int at) {
    return core_timeSkipGroupNotes(at);
}

int64_t timeSkipHi(void) {
    return core_timeSkipHi();
}

uint64_t timeGuidHi(void) {
    return core_timeGuidHi();
}

uint64_t timeGuidLo(void) {
    return core_timeGuidLo();
}

int judgePrepare(double fromSec, double skipGapSec) {
    return core_judgePrepare(fromSec, skipGapSec);
}
bool judgeNext(void) {
    return core_judgeNext();
}
double judgePos(void) {
    return core_judgePos();
}
double judgeDur(void) {
    return core_judgeDur();
}
int64_t judgeKind(void) {
    return (int64_t)core_judgeKind();
}
int64_t judgeId(void) {
    return core_judgeId();
}
int64_t judgeFollowers(void) {
    return (int64_t)core_judgeFollowers();
}
int64_t judgeGroupSize(void) {
    return (int64_t)core_judgeGroupSize();
}
uint64_t judgeGuidHi(void) {
    return core_judgeGuidHi();
}
uint64_t judgeGuidLo(void) {
    return core_judgeGuidLo();
}
int64_t judgeResolveFollowers(int64_t headId, double skipGapSec, int state) {
    return core_judgeResolveFollowers(headId, skipGapSec, state);
}
int64_t judgeFindPlayerHit(int32_t lane, int32_t index, double posMs, double hitboxMs,
    int32_t strumlineCount) {
    return core_judgeFindPlayerHit(lane, index, posMs, hitboxMs, strumlineCount);
}

int64_t noteSystemResolveSkipFollowers(int64_t headIndex, double skipGapSec, int state) {
    return core_resolveSkipFollowers(headIndex, skipGapSec, state);
}

int64_t noteSystemSpamMarkerEndId(int64_t id) {
    return core_spamMarkerEndId(id);
}

uint64_t noteGuidHi(int64_t id) {
    return core_noteGuidHi(id);
}

uint64_t noteGuidLo(int64_t id) {
    return core_noteGuidLo(id);
}

double noteSystemHoldThreshold(int64_t id, double baseThreshold, double sustainDuration,
    double minThreshold, double resetBuffer, double farFactor) {
    return core_holdThreshold(id, baseThreshold, sustainDuration, minThreshold, resetBuffer, farFactor);
}

int64_t noteSystemFindPlayerHitNote(int32_t lane, int32_t index, double posMs, double hitboxMs,
    double winLoMs, double winHiMs, int32_t strumlineCount) {
    return core_findPlayerHitNote(lane, index, posMs, hitboxMs, winLoMs, winHiMs, strumlineCount);
}
void editorClearSelection(void) { core_editorClearSelection(); }
bool editorHasSelection(void) { return core_editorHasSelection(); }
int64_t editorSelectionSize(void) { return core_editorSelectionSize(); }
void editorSelectAll(void) { core_editorSelectAll(); }
bool editorToggleSelected(int64_t id) { return core_editorToggleSelected(id); }
bool editorIsSelected(int64_t id) { return core_editorIsSelected(id); }
void editorStageSelectionRange(int64_t lo, int64_t hi) { core_editorStageSelectionRange(lo, hi); }
void editorClearSelectionStage(void) { core_editorClearSelectionStage(); }
void editorSelectStaged(void) { core_editorSelectStaged(); }
void editorAddStagedToSelection(void) { core_editorAddStagedToSelection(); }
int32_t editorSelectionRangeCount(void) { return core_editorSelectionRangeCount(); }
int64_t editorSelectionRangeLo(int32_t at) { return core_editorSelectionRangeLo(at); }
int64_t editorSelectionRangeHi(int32_t at) { return core_editorSelectionRangeHi(at); }
int64_t editorAdd(double position, double duration, int32_t index, int32_t type, int32_t lane) {
    return core_editorAdd(position, duration, index, type, lane);
}
bool editorRemove(int64_t id) { return core_editorRemove(id); }
int64_t editorRemoveStagedRanges(void) { return core_editorRemoveStagedRanges(); }
int64_t editorReplace(int64_t oldId, double position, double duration, int32_t index, int32_t type, int32_t lane) {
    return core_editorReplace(oldId, position, duration, index, type, lane);
}
bool editorCopy(void) { return core_editorCopy(); }
void editorCopyBegin(void) { core_editorCopyBegin(); }
bool editorCopyAddMarker(int64_t id) { return core_editorCopyAddMarker(id); }
bool editorCopyFinish(void) { return core_editorCopyFinish(); }
bool editorCut(void) { return core_editorCut(); }
bool editorPaste(double anchorPos, int32_t originIndex, int32_t originLane, int32_t mania, int32_t strumlineCount) {
    return core_editorPaste(anchorPos, originIndex, originLane, mania, strumlineCount);
}
bool editorMirrorSelection(void) { return core_editorMirrorSelection(); }
bool editorShiftSelection(int32_t dIndex, int32_t dLane, int32_t mania, int32_t strumlineCount) {
    return core_editorShiftSelection(dIndex, dLane, mania, strumlineCount);
}
bool editorDeleteSelection(void) { return core_editorDeleteSelection(); }
bool editorUndo(void) { return core_editorUndo(); }
bool editorRedo(void) { return core_editorRedo(); }
bool editorCanUndo(void) { return core_editorCanUndo(); }
bool editorCanRedo(void) { return core_editorCanRedo(); }
int64_t editorSetHoldDurationMs(int64_t id, double durMs, double stepMs) {
    return core_editorSetHoldDurationMs(id, durMs, stepMs);
}
int64_t editorRetypeHeld(int64_t id, int32_t penType) {
    return core_editorRetypeHeld(id, penType);
}

int64_t editorSpamAdd(double basePos, double step, double dur, double count,
        int32_t index, int32_t type, int32_t lane) {
    return core_editorSpamAdd(basePos, step, dur, count, index, type, lane);
}
bool editorSpamUpdate(int64_t id, double basePos, double step, double dur, double count,
        int32_t index, int32_t type, int32_t lane) {
    return core_editorSpamUpdate(id, basePos, step, dur, count, index, type, lane);
}
bool editorSpamRemove(int64_t id) { return core_editorSpamRemove(id); }
int32_t editorSpamCount(void) { return core_editorSpamCount(); }
int64_t editorSpamIdAt(int32_t at) { return core_editorSpamIdAt(at); }
double editorSpamBasePosAt(int32_t at) { return core_editorSpamBasePosAt(at); }
double editorSpamStepAt(int32_t at) { return core_editorSpamStepAt(at); }
double editorSpamDurAt(int32_t at) { return core_editorSpamDurAt(at); }
double editorSpamCountAt(int32_t at) { return core_editorSpamCountAt(at); }
int32_t editorSpamIndexAt(int32_t at) { return core_editorSpamIndexAt(at); }
int32_t editorSpamTypeAt(int32_t at) { return core_editorSpamTypeAt(at); }
int32_t editorSpamLaneAt(int32_t at) { return core_editorSpamLaneAt(at); }

int64_t editorFindNoteByData(double position, double duration, int32_t index, int32_t type, int32_t lane) {
    return core_editorFindNoteByData(position, duration, index, type, lane);
}

bool noteFieldsEqual(double posA, double durA, int64_t kindA, double posB, double durB, int64_t kindB) {
    return core_noteFieldsEqual(posA, durA, kindA, posB, durB, kindB);
}
