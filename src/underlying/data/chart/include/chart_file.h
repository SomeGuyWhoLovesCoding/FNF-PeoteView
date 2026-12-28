#ifndef CHART_FILE_H
#define CHART_FILE_H
#include <vector>
#include <cstdio>
#include <cstdint>

void loadChart(const char* inFile);
// Note fields: pos:float64 seconds (exact source double) | dur:float64 milliseconds
// (exact double, 0 = no duration) | idx:32 | type:24 | lane:8.
// getNote_kind returns the kind word packed as (idx << 32) | (type << 8) | lane.
double getNote_pos(int64_t atIndex);
double getNote_dur(int64_t atIndex);
int64_t getNote_kind(int64_t atIndex);
// v4.1 fast read: all three lanes through ONE call (one shared lock,
// one unit route, one flat-array fetch — the warm-cache read path).
bool getNoteFields(int64_t index, double* pos, double* dur, int64_t* kind);
// v4.1 FFI triplet for Haxe: ONE read call (kind returned; pos/dur in
// static slots fetched by the two getters). Single-threaded callers.
int64_t getNoteFields3(int64_t index);
double getNoteFieldsPos(void);
double getNoteFieldsDur(void);
int64_t getLength(void);
void destroyChart();
// Primary add API: addNote(position, duration, index, type, lane).
//   position: seconds (float64; the exact double becomes the note's lane 0)
//   duration: milliseconds (float64; 0 = no duration; negatives clamp to 0)
//   index:    column index within the strumline (full 32-bit field)
//   type:     note type (24-bit field, still routed through the skin table)
//   lane:     strumline id stored ON the note (full 8-bit field)
// Returns the new note's global chart index — pass it to removeNote().
int64_t addNote(double position, double duration, int index, int type, int lane);
// Undo/redo replace: insert at the id the note was removed from.
int64_t insertNoteAtId(int64_t id, double position, double duration, int index, int type, int lane);
// Remove by global chart index (the id addNote returned).
void removeNote(int64_t id);
bool saveChart(void);
int64_t getTimeCorrectionForIndex(int64_t index);
bool getJudgement(int64_t globalIndex);
void setJudgement(int64_t globalIndex, bool value);
bool getHitFlag(int64_t globalIndex);
void setHitFlag(int64_t globalIndex, bool value);
void setEditorMode(bool value);
//void destroyAllJudgements(void);

// === Judgement state (per-shard, in-RAM, flat) ===
// Every shard owns its own flat judgement bit array: allocated freshly
// zeroed when the shard opens, kept index-aligned across note
// inserts/removes, and destroyed when the shard closes — so a shard that
// leaves the LRU window and comes back is automatically un-judged.
//   getJudgement/setJudgement: the flat per-note bits (shard-relative)
// clearJudgements: zeroes the judgement bits of the ACTIVE shards only
// (closed shards have no state; they reopen freshly zeroed).
void clearJudgements(void);

// === getNotesFromRange (persistent result block + custom length) ===
// Collects the global indexes in [fromIndex .. toIndex] whose note belongs
// to (lane, index) — the exact member list of an ambient-occluded visual
// note. Results are written into a PERSISTENT memory block (reused across
// calls, grown geometrically) that tracks its own custom length variable;
// the return value is that length and getRangeNoteAt() reads entries back
// with zero allocation. strumlineCount clamps stored lanes like the engine.
int64_t getNotesFromRange(int32_t strumlineCount, int32_t lane, int32_t index,
    int64_t fromIndex, int64_t toIndex);
int64_t getRangeNoteAt(int32_t at);

// === Bulk edit API (v3.5) — stage, then commit ONE call ===
// The editor's batch gestures (paste, delete-selection, undo/redo of
// either) stage their notes/ranges first, then commit with ONE call that
// crosses the FFI once instead of once per note.
//   stageNote:      queue one note's raw fields (same units as addNote).
//   addNotes:       commit every staged note in ONE locked pass, ascending
//                   by position (ties keep staging order). Returns the
//                   number added and fills the ADDED-RANGE BLOCK: the
//                   exact final global indexes of the newly added notes as
//                   inclusive, coalesced [lo..hi] ranges (see below).
//   stageRemovalRange: queue one inclusive [lo..hi] id range to remove.
//   removeNotesFromRangeArray: commit every staged range as ONE call —
//                   the ranges are normalized (sorted, touching/overlapping
//                   merged, clamped) so an id can never be removed twice,
//                   then walked highest-first. Returns the count removed.
//   clearStaged:    drop everything staged (an aborted gesture).
//
// === The exact-index guarantee of addNotes ===
// A per-note add() return id goes stale the moment a later add lands at or
// below it. addNotes() instead records, per equal-position group, the
// FIRST member's returned id r and the group size m — the group occupies
// EXACTLY [r .. r+m-1], final and unshiftable: later groups insert above,
// never into, that range (greater positions land after it; smaller
// positions land before it, and the range's ids only ever get RELATIVELY
// shifted by baseId re-centers, not invalidated). THE EXACT FINAL IDS of
// the paste are therefore knowable in advance — this is what makes
// undoing a paste 100% correct by index, no field re-resolution needed.
int32_t getAddedRangeCount(void);
int64_t getAddedRangeLo(int32_t at);
int64_t getAddedRangeHi(int32_t at);
void stageNote(double position, double duration, int index, int type, int lane);
int64_t addNotes(void);
void stageRemovalRange(int64_t lo, int64_t hi);
int64_t removeNotesFromRangeArray(void);
void clearStaged(void);

// === Mirror API (v3.7) — in-place column flip, undo = same call again ===
// mirrorNotesFromSelectionRanges rewrites the full 32-bit column index of
// every note whose global id sits in a staged mirror range: index :=
// indexLo + indexHi - index (unsigned 32-bit wrap; an INVOLUTION — running
// it twice returns every note to its original column). In-place: no note is
// added or removed, ids never move (the store orders by position only), so
// the selection (a set of ids) survives untouched and UNDO/REDO simply
// replay the same call on the same ranges — "mirror the notes back".
// Blocks of 4 notes run in SSE2; the tail and out-of-range blocks use the
// exact scalar path.
//   stageMirrorRange: queue one inclusive [lo..hi] id range to mirror.
//   mirrorNotesFromSelectionRanges: commit every staged range as ONE
//                  locked pass (ranges are NOT normalized — mirror is
//                  an involution per note, so double-staging an id
//                  flips it twice = back to the original column; and
//                  ranges are clamped to the store bounds only).
//                  Returns the number of notes flipped.
//   indexLo/indexHi: the SELECTION's 32-bit column-index bounds — the
//                  mirror axis pair (e.g. a 4K selection over columns 1..4
//                  flips 1<->4, 2<->3; pass the full mania for a
//                  whole-strumline mirror).
int64_t mirrorNotesFromSelectionRanges(int32_t indexLo, int32_t indexHi);
void stageMirrorRange(int64_t lo, int64_t hi);

// === Shift API (v3.8) — in-place column/lane move (Alt+arrows) ===
// shiftNotesFromSelectionRanges rewrites the 32-bit column index and the
// 8-bit lane of every note whose global id sits in a staged shift range:
// column := wrapMod(column + dIndex, mania), lane :=
// wrapMod(lane + dLane, strumlineCount) — non-negative modulo wrap, run on
// blocks of 4 notes in SSE2 with an exact scalar tail. strumlineCount is
// capped at 256 (the lane field is 8 bits). In place: no note is added or
// removed, ids never move, so the selection survives untouched. The
// recorded deltas are canonicalized into [0, range), so UNDO/REDO replay
// the modular inverse (+(range - delta) mod range) on the same ranges.
//   stageShiftRange: queue one inclusive [lo..hi] id range to shift.
//   Returns the number of notes shifted.
int64_t shiftNotesFromSelectionRanges(int32_t dIndex, int32_t dLane,
    int32_t mania, int32_t strumlineCount);
void stageShiftRange(int64_t lo, int64_t hi);

// === Native editor clipboard (v4.4) ===
// The clipboard lives in the core as a compact array of relative note
// fields. copy and paste are ONE FFI crossing each; no per-note Haxe
// object is ever built.
//   stageClipboardRange: queue one inclusive [lo..hi] id range to copy.
//   clipboardCopy:       consume the staged ranges into the clipboard,
//                        positions rebased to the earliest note. Returns
//                        the number of notes copied.
//   clipboardPaste:      add the clipboard at anchorPos (seconds), with
//                        index/lane offsets wrapped from the anchor slot
//                        around mania/strumlineCount; occupied slots are
//                        skipped. Returns the number added and fills the
//                        added-range block (getAddedRange*).
//   clipboardCount/Has/Clear: inspect or drop the clipboard.
void stageClipboardRange(int64_t lo, int64_t hi);
int64_t clipboardCopy(void);
int64_t clipboardPaste(double anchorPos, int32_t originIndex, int32_t originLane,
    int32_t mania, int32_t strumlineCount);
int64_t clipboardCount(void);
bool clipboardHas(void);
void clipboardClear(void);

// === Native removal undo snapshot (v4.5) ===
// The delete/cut undo record lives in the core as a compact array of
// absolute note fields. A select-all delete on the 2.35M chart used to
// allocate one Haxe EditNoteData per removed note; it now allocates ONE
// native snapshot, and the Haxe command keeps only an int id.
//   captureRemovalSnapshot: snapshot every note in the CURRENT staged
//                           removal ranges (normalized like the removal
//                           commit, but the staging is NOT consumed).
//                           Returns the snapshot id, or -1 when empty.
//   replayRemovalSnapshot:  re-add the snapshot at its absolute
//                           positions with ONE addNotes commit; fills
//                           the added-range block. Returns the count.
//   dropRemovalSnapshot:    free a snapshot (the command left history).
int32_t captureRemovalSnapshot(void);
int64_t replayRemovalSnapshot(int32_t id);
void dropRemovalSnapshot(int32_t id);

// === Native slot queries (v4.4) ===
// The editor used to answer these by walking every note in the snap
// catchment through File.getNote() (one MetaNote allocation per note per
// hover frame). These do the walk in the core under one shared lock.
//   findNoteAt:     exact (index, lane, position); strumlineCount clamps
//                   stored lanes like the engine (<= 0 = raw lane).
//   findNoteAtSlot: exact (index, lane, position) with the RAW lane.
//   findNoteNear:   nearest (index, lane) inside position +/- tolerance.
//   findNotesNear:  every (index, lane) inside the window, ascending in
//                   the persistent range block (getRangeNoteAt).
int64_t editorFindNoteAt(int32_t index, int32_t lane, double position, int32_t strumlineCount);
int64_t editorFindNoteAtSlot(int32_t index, int32_t lane, double position);
int64_t editorFindNoteNear(int32_t index, int32_t lane, double position, double tolerance, int32_t strumlineCount);
int64_t editorFindNotesNear(int32_t index, int32_t lane, double position, double tolerance, int32_t strumlineCount);

// === Position bound queries (v4.6) ===
// The editor's visible-window searches (selection bounds, marquee) and
// every slot query used to binary-search GLOBAL ids. On a cold chart that
// decoded one whole segment per probe — hundreds of ms per
// hover on a 2.36M-note chart. These search through the segment
// directory first (router keys, no decode), so at most the ONE segment
// that can hold the answer is decoded.
//   lowerBoundPos: first note id whose position >= position (seconds)
//   upperBoundPos: first note id whose position >  position (seconds)
// Both return getLength() when no note qualifies.
int64_t lowerBoundPos(double position);
int64_t upperBoundPos(double position);

// === Judgement state word ===
// bit 0 = judged, bit 1 = hit flag (missed when set with judged).
// One FFI crossing instead of separate getJudgement/getHitFlag calls.
int getJudgeState(int64_t globalIndex);
// Sets both judgement bits in one call:
// state = (judged ? 1 : 0) | (hitFlag ? 2 : 0).
void setJudgeState(int64_t globalIndex, int state);

// === Streaming time window (for the Haxe spawner) ===
// All positions are seconds. timePrepare selects notes with
// fromSec <= position < toSec and positions a lazy cursor on the first note
// in range (binary search over the shards, then over the notes — no copy of
// the window is built). timeNext streams the notes straight from the shards.
//
// skipGapSec > 0 enables the dense-run skipper: when the next note is less
// than skipGapSec after the just-emitted note, the core binary searches for
// the first note whose gap from the emitted note is >= skipGapSec and jumps
// to it. Same-position chords are never skipped.
//
// After each timeNext() that returned true, timeSkipLo()/timeSkipHi() give
// the exact skipped global-id range (inclusive [lo..hi], or -1/-1 when
// nothing was skipped): every note the binary-search skipper jumped over
// right after the emitted head note, emittedId+1 .. landingId-1 (or
// .. getLength()-1 when the run reaches the end of the chart). The range
// depends only on the chart and skipGapSec (the whole run lies within
// skipGapSec of the head), so it does not change with the window top.
int64_t timePrepare(double fromSec, double toSec, double skipGapSec);
bool timeNext(void);
double timePos(void);
double timeDur(void);
int64_t timeKind(void);
int64_t timeId(void);
int64_t timeSkipLo(void);
int64_t timeSkipHi(void);

// Resolves the dense-run followers skipped after the head note `headIndex`:
// marks every note in the head's exact skip range with `state` (same
// encoding as setJudgeState: 1 = hit, 3 = missed) and returns how many
// followers were marked (0 when the note owns no skipped run). Call it with
// state 1 when the head is hit (add the returned count to combo) and with
// state 3 when the head is missed, so folded followers can never be hit,
// missed or counted a second time. noteSystemFindPlayerHitNote() ignores notes
// inside a currently skipped range, so a press can only hit the head.
int64_t noteSystemResolveSkipFollowers(int64_t headIndex, double skipGapSec, int state);

// === Native note-system scans (moved out of Haxe hot paths) ===
// The noteSystem* prefix avoids a C++ name collision: these are global
// native functions, and NoteSystem has methods with the same short names
// (findPlayerHitNote, resolveSkipFollowers) — an unqualified generated call
// would bind to the member instead of the native function.
// noteSystemHoldThreshold: dynamic receptor hold threshold for the note at
// `id` (the native form of NoteSystem.computeDynamicHoldThreshold). Times in ms.
double noteSystemHoldThreshold(int64_t id, double baseThreshold, double sustainDuration,
    double minThreshold, double resetBuffer, double farFactor);
// noteSystemFindPlayerHitNote: best hittable note on (lane, index) inside the
// hit window [posMs - hitboxMs, posMs + hitboxMs], clamped to the spawner
// window [winLoMs, winHiMs]. Lane is clamped like NoteSystem.clampLane. Notes
// that the stream's skipper skipped after a head (folded followers) and notes
// already judged are ignored. Returns the global id, or -1 when no note
// qualifies.
int64_t noteSystemFindPlayerHitNote(int32_t lane, int32_t index, double posMs, double hitboxMs,
    double winLoMs, double winHiMs, int32_t strumlineCount);
// === Chart format note-field helpers (moved out of Haxe) ===
// The kind word is (idx:32 << 32) | (type:24 << 8) | lane:8. packNoteKind
// applies the default lane routing when lane < 0 (type 0 -> 0, else 1).
int64_t packNoteKind(int index, int type, int lane);
int kindIndex(int64_t kind);
int kindType(int64_t kind);
int kindLane(int64_t kind);
// Song time is milliseconds; the chart stores positions in seconds and
// durations in milliseconds.
double msToNotePosition(double ms);
double notePositionToMs(double position);
double msToNoteDuration(double ms);
double noteDurationToMs(double duration);
double getNotePosition(int64_t atIndex);

// === Chart editor note tool (moved out of Haxe) ===
double editorSnapTimeMs(double timeMs, double stepMs);
double editorClampHoldDurationMs(double durMs, double stepMs);
double editorHoldDurationFromCursorMs(double cursorMs, double noteMs, double stepMs);
int64_t editorReplaceNote(int64_t oldId, double position, double duration,
    int index, int type, int lane);
int editorNoteType(int64_t id);
// === Chart editor note tool: native selection, history and commands ===
// The edit state machine lives in the extern: selection ranges, the
// undo/redo stacks and every recorded note-tool command. Selection ranges
// are inclusive [lo..hi] global note-id spans.
void editorClearSelection(void);
bool editorHasSelection(void);
int64_t editorSelectionSize(void);
void editorSelectAll(void);
bool editorToggleSelected(int64_t id);
bool editorIsSelected(int64_t id);
// Stage selection ranges (the marquee / selection box), then replace the
// selection with them or add them to it.
void editorStageSelectionRange(int64_t lo, int64_t hi);
void editorClearSelectionStage(void);
void editorSelectStaged(void);
void editorAddStagedToSelection(void);
int32_t editorSelectionRangeCount(void);
int64_t editorSelectionRangeLo(int32_t at);
int64_t editorSelectionRangeHi(int32_t at);
// Recorded commands: each returns the new note id (add/replace), the count
// removed (remove ids), or true when the chart changed. Every command is
// one undo entry and keeps the selection coherent.
int64_t editorAdd(double position, double duration, int32_t index, int32_t type, int32_t lane);
bool editorRemove(int64_t id);
int64_t editorRemoveStagedRanges(void);
int64_t editorReplace(int64_t oldId, double position, double duration, int32_t index, int32_t type, int32_t lane);
bool editorCopy(void);
bool editorCut(void);
bool editorPaste(double anchorPos, int32_t originIndex, int32_t originLane, int32_t mania, int32_t strumlineCount);
bool editorMirrorSelection(void);
bool editorShiftSelection(int32_t dIndex, int32_t dLane, int32_t mania, int32_t strumlineCount);
bool editorDeleteSelection(void);
bool editorUndo(void);
bool editorRedo(void);
bool editorCanUndo(void);
bool editorCanRedo(void);
// Hold-duration and retype note tools: clamp/replace at the same id as one
// recorded undo entry. Return the note's (same) id, or -1 on a bad id.
int64_t editorSetHoldDurationMs(int64_t id, double durMs, double stepMs);
int64_t editorRetypeHeld(int64_t id, int32_t penType);
int64_t editorFindNoteByData(double position, double duration, int32_t index, int32_t type, int32_t lane);
// Full note field equality (positions/durations exact, kind words by field).
bool noteFieldsEqual(double posA, double durA, int64_t kindA, double posB, double durB, int64_t kindB);
#endif /* CHART_FILE_H */
