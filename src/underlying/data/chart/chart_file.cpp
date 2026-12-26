// Include the core implementation. 
#include "chart_file_core.cpp"

// ============================================================================
// Global API (C++ interface)
// ============================================================================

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

// v4.1: the fast read — all three lanes in ONE call (one lock, one route,
// one flat fetch). Returns false for out-of-range (fields zeroed).
bool getNoteFields(int64_t index, double* pos, double* dur, int64_t* kind) {
    double p_, d_;
    uint64_t k_;
    const bool ok = core_getNoteFields(index, p_, d_, k_);
    if (pos) *pos = p_;
    if (dur) *dur = d_;
    if (kind) *kind = (int64_t)k_;
    return ok;
}

// v4.1 FFI triplet for Haxe: one read call + two field getters.
// (Single-threaded caller: the engine reads notes on the game thread.)
int64_t getNoteFields3(int64_t index) { return core_getNoteFields3(index); }
double getNoteFieldsPos(void) { return core_getNoteFieldsPos(); }
double getNoteFieldsDur(void) { return core_getNoteFieldsDur(); }

// v4: position and duration are SECONDS (float64) — stored bit-exact.
int64_t addNote(double position, double duration, int index, int type, int lane) {
    return core_addNote(position, duration, index, type, lane);
}

void insertNote(double globalPosition, double duration, int index, int type) {
    core_insertNote(globalPosition, duration, index, type);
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

// === Judgement state (per-shard, in-RAM, flat) — see chart_file.h ===

void clearJudgements(void) {
    core_clearJudgements();
}

// === getNotesFromRange (persistent result block + custom length) ===

int64_t getNotesFromRange(int32_t strumlineCount, int32_t lane, int32_t index,
    int64_t fromIndex, int64_t toIndex) {
    return core_getNotesFromRange(strumlineCount, lane, index, fromIndex, toIndex);
}

int64_t getRangeNoteAt(int32_t at) {
    return core_getRangeNoteAt(at);
}

// === Bulk edit API (v3.5) — stage notes/ranges, then commit once ===
// See chart_file.h for the contract (the exact-index guarantee of addNotes).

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

// === Mirror API (v3.7) — in-place column flip, undo = same call again ===

void stageMirrorRange(int64_t lo, int64_t hi) {
    core_stageMirrorRange(lo, hi);
}

int64_t mirrorNotesFromSelectionRanges(int32_t indexLo, int32_t indexHi) {
    return core_mirrorNotesFromSelectionRanges(indexLo, indexHi);
}

// === Shift API (v3.8) — in-place column/lane move (Alt+arrows) ===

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

// === Native editor clipboard (v4.4) ===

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

// === Native removal undo snapshot (v4.5) ===

int32_t captureRemovalSnapshot(void) {
    return core_captureRemovalSnapshot();
}

int64_t replayRemovalSnapshot(int32_t id) {
    return core_replayRemovalSnapshot(id);
}

void dropRemovalSnapshot(int32_t id) {
    core_dropRemovalSnapshot(id);
}

// === Native slot queries (v4.4) ===

// The editorFind* names avoid a C++ name collision: these are global
// native functions, and the Haxe classes that call them have methods
// with the same short names (findNoteAt, findNoteNear, findNotesNear,
// findNoteAtSlot) — an unqualified generated call would bind to the
// member instead of the native function.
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

// === Position bound queries (v4.6) — see chart_file.h ===
int64_t lowerBoundPos(double position) {
    return core_lowerBoundPos(position);
}

int64_t upperBoundPos(double position) {
    return core_upperBoundPos(position);
}

// === Judgement state word ===
int getJudgeState(int64_t globalIndex) {
    return core_getJudgeState(globalIndex);
}

// === Streaming time window ===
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

// === Chart format note-field helpers (moved out of Haxe) ===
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

// === Chart editor note tool (moved out of Haxe) ===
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
