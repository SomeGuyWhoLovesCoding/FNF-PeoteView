#ifndef CHART_FILE_H
#define CHART_FILE_H
#include <vector>
#include <cstdio>
#include <cstdint>

void loadChart(const char* inFile);
double getNote_pos(int64_t atIndex);
double getNote_dur(int64_t atIndex);
int64_t getNote_kind(int64_t atIndex);
bool getNoteFields(int64_t index, double* pos, double* dur, int64_t* kind);
int64_t getNoteFields3(int64_t index);
double getNoteFieldsPos(void);
double getNoteFieldsDur(void);
int64_t getLength(void);
void destroyChart();
int64_t addNote(double position, double duration, int index, int type, int lane);
int64_t insertNoteAtId(int64_t id, double position, double duration, int index, int type, int lane);
void removeNote(int64_t id);
bool saveChart(void);
int64_t getTimeCorrectionForIndex(int64_t index);
bool getJudgement(int64_t globalIndex);
void setJudgement(int64_t globalIndex, bool value);
bool getHitFlag(int64_t globalIndex);
void setHitFlag(int64_t globalIndex, bool value);
void setEditorMode(bool value);

void clearJudgements(void);

int64_t getNotesFromRange(int32_t strumlineCount, int32_t lane, int32_t index,
    int64_t fromIndex, int64_t toIndex);
int64_t getRangeNoteAt(int32_t at);

int32_t getAddedRangeCount(void);
int64_t getAddedRangeLo(int32_t at);
int64_t getAddedRangeHi(int32_t at);
void stageNote(double position, double duration, int index, int type, int lane);
int64_t addNotes(void);
void stageRemovalRange(int64_t lo, int64_t hi);
int64_t removeNotesFromRangeArray(void);
void clearStaged(void);

int64_t mirrorNotesFromSelectionRanges(int32_t indexLo, int32_t indexHi);
void stageMirrorRange(int64_t lo, int64_t hi);

int64_t shiftNotesFromSelectionRanges(int32_t dIndex, int32_t dLane,
    int32_t mania, int32_t strumlineCount);
void stageShiftRange(int64_t lo, int64_t hi);

void stageClipboardRange(int64_t lo, int64_t hi);
int64_t clipboardCopy(void);
int64_t clipboardPaste(double anchorPos, int32_t originIndex, int32_t originLane,
    int32_t mania, int32_t strumlineCount);
int64_t clipboardCount(void);
bool clipboardHas(void);
void clipboardClear(void);

int32_t captureRemovalSnapshot(void);
int64_t replayRemovalSnapshot(int32_t id);
void dropRemovalSnapshot(int32_t id);

int64_t editorFindNoteAt(int32_t index, int32_t lane, double position, int32_t strumlineCount);
int64_t editorFindNoteAtSlot(int32_t index, int32_t lane, double position);
int64_t editorFindNoteNear(int32_t index, int32_t lane, double position, double tolerance, int32_t strumlineCount);
int64_t editorFindNotesNear(int32_t index, int32_t lane, double position, double tolerance, int32_t strumlineCount);

int64_t lowerBoundPos(double position);
int64_t upperBoundPos(double position);

int getJudgeState(int64_t globalIndex);
void setJudgeState(int64_t globalIndex, int state);

int64_t timePrepare(double fromSec, double toSec, double skipGapSec);
bool timeNext(void);
double timePos(void);
double timeDur(void);
int64_t timeKind(void);
int64_t timeId(void);
int64_t timeSkipLo(void);
int64_t timeSkipHi(void);
int timeSkipGroupCount(void);
int timeSkipGroupLane(int at);
int timeSkipGroupIndex(int at);
int timeSkipGroupType(int at);
int64_t timeSkipGroupNotes(int at);
uint64_t timeGuidHi(void);
uint64_t timeGuidLo(void);

int judgePrepare(double fromSec, double skipGapSec);
bool judgeNext(void);
double judgePos(void);
double judgeDur(void);
int64_t judgeKind(void);
int64_t judgeId(void);
int64_t judgeFollowers(void);
int64_t judgeGroupSize(void);
uint64_t judgeGuidHi(void);
uint64_t judgeGuidLo(void);
int64_t judgeResolveFollowers(int64_t headId, double skipGapSec, int state);
int64_t judgeFindPlayerHit(int32_t lane, int32_t index, double posMs, double hitboxMs,
    int32_t strumlineCount);

int64_t noteSystemResolveSkipFollowers(int64_t headIndex, double skipGapSec, int state);
int64_t noteSystemSpamMarkerEndId(int64_t id);
uint64_t noteGuidHi(int64_t id);
uint64_t noteGuidLo(int64_t id);

double noteSystemHoldThreshold(int64_t id, double baseThreshold, double sustainDuration,
    double minThreshold, double resetBuffer, double farFactor);
int64_t noteSystemFindPlayerHitNote(int32_t lane, int32_t index, double posMs, double hitboxMs,
    double winLoMs, double winHiMs, int32_t strumlineCount);
int64_t packNoteKind(int index, int type, int lane);
int kindIndex(int64_t kind);
int kindType(int64_t kind);
int kindLane(int64_t kind);
double msToNotePosition(double ms);
double notePositionToMs(double position);
double msToNoteDuration(double ms);
double noteDurationToMs(double duration);
double getNotePosition(int64_t atIndex);

double editorSnapTimeMs(double timeMs, double stepMs);
double editorClampHoldDurationMs(double durMs, double stepMs);
double editorHoldDurationFromCursorMs(double cursorMs, double noteMs, double stepMs);
int64_t editorReplaceNote(int64_t oldId, double position, double duration,
    int index, int type, int lane);
int editorNoteType(int64_t id);
void editorClearSelection(void);
bool editorHasSelection(void);
int64_t editorSelectionSize(void);
void editorSelectAll(void);
bool editorToggleSelected(int64_t id);
bool editorIsSelected(int64_t id);
void editorStageSelectionRange(int64_t lo, int64_t hi);
void editorClearSelectionStage(void);
void editorSelectStaged(void);
void editorAddStagedToSelection(void);
int32_t editorSelectionRangeCount(void);
int64_t editorSelectionRangeLo(int32_t at);
int64_t editorSelectionRangeHi(int32_t at);
int64_t editorAdd(double position, double duration, int32_t index, int32_t type, int32_t lane);
bool editorRemove(int64_t id);
int64_t editorRemoveStagedRanges(void);
int64_t editorReplace(int64_t oldId, double position, double duration, int32_t index, int32_t type, int32_t lane);
bool editorCopy(void);
void editorCopyBegin(void);
bool editorCopyAddMarker(int64_t id);
bool editorCopyFinish(void);
bool editorCut(void);
bool editorPaste(double anchorPos, int32_t originIndex, int32_t originLane, int32_t mania, int32_t strumlineCount);
bool editorMirrorSelection(void);
bool editorShiftSelection(int32_t dIndex, int32_t dLane, int32_t mania, int32_t strumlineCount);
bool editorDeleteSelection(void);
bool editorUndo(void);
bool editorRedo(void);
bool editorCanUndo(void);
bool editorCanRedo(void);
int64_t editorSetHoldDurationMs(int64_t id, double durMs, double stepMs);
int64_t editorRetypeHeld(int64_t id, int32_t penType);
int64_t editorSpamAdd(double basePos, double step, double dur, double count,
    int32_t index, int32_t type, int32_t lane);
bool editorSpamUpdate(int64_t id, double basePos, double step, double dur, double count,
    int32_t index, int32_t type, int32_t lane);
bool editorSpamRemove(int64_t id);
int32_t editorSpamCount(void);
int64_t editorSpamIdAt(int32_t at);
double editorSpamBasePosAt(int32_t at);
double editorSpamStepAt(int32_t at);
double editorSpamDurAt(int32_t at);
double editorSpamCountAt(int32_t at);
int32_t editorSpamIndexAt(int32_t at);
int32_t editorSpamTypeAt(int32_t at);
int32_t editorSpamLaneAt(int32_t at);
int64_t editorFindNoteByData(double position, double duration, int32_t index, int32_t type, int32_t lane);
bool noteFieldsEqual(double posA, double durA, int64_t kindA, double posB, double durB, int64_t kindB);
#endif
