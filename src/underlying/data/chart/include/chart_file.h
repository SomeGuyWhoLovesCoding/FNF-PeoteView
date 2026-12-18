#ifndef CHART_FILE_H
#define CHART_FILE_H
#include <vector>
#include <cstdio>
#include <cstdint>
#include "note_soa.h"

void loadChart(const char* inFile);
// v4 note record: 24 bytes = pos:float64 seconds (exact source double) |
// dur:float64 seconds (exact double, 0 = tap) | idx:32 | type:24 | lane:8.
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
//   duration: seconds (float64; 0 = tap; negatives clamp to 0)
//   index:    column index within the strumline (full 32-bit field)
//   type:     note type (24-bit field, still routed through the skin table)
//   lane:     strumline id stored ON the note (full 8-bit field)
// Returns the new note's global chart index — pass it to removeNote().
int64_t addNote(double position, double duration, int index, int type, int lane);
// Legacy alias: the lane is derived from the type (0 → strumline 0, else 1).
void insertNote(double globalPosition, double duration, int index, int type);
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
// mirrorNotesFromSelectionRanges rewrites the 10-bit column index of
// every note whose global id sits in a staged mirror range: index :=
// indexLo + indexHi - index (an INVOLUTION — running it twice returns
// every note to its original column). In-place: no note is added or
// removed, ids never move (the store orders by position only), so the
// selection (a set of ids) survives untouched and UNDO/REDO simply
// replay the same call on the same ranges — "mirror the notes back".
//   stageMirrorRange: queue one inclusive [lo..hi] id range to mirror.
//   mirrorNotesFromSelectionRanges: commit every staged range as ONE
//                  locked pass (ranges are NOT normalized — mirror is
//                  an involution per note, so double-staging an id
//                  flips it twice = back to the original column; and
//                  ranges are clamped to the store bounds only).
//                  Returns the number of notes flipped.
//   indexLo/indexHi: the SELECTION's column-index bounds — the mirror
//                  axis pair (e.g. a 4K selection over columns 1..4
//                  flips 1<->4, 2<->3; pass the full mania for a
//                  whole-strumline mirror).
int64_t mirrorNotesFromSelectionRanges(int32_t indexLo, int32_t indexHi);
void stageMirrorRange(int64_t lo, int64_t hi);

// === Shift API (v3.8) — in-place column/lane move (Alt+arrows) ===
// shiftNotesFromSelectionRanges rewrites the 10-bit column index and the
// 6-bit lane of every note whose global id sits in a staged shift
// range: column := wrapMod(column + dIndex, mania), lane :=
// wrapMod(lane + dLane, strumlineCount) — the exact landing discipline
// of the paste (non-negative modulo wrap, "wrap it around the same way
// you'd bulk-add for paste"). In place: no note is added or removed,
// ids never move, so the selection survives untouched; UNDO/REDO
// replay the inverse delta (-dIndex, -dLane) on the same ranges.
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
// every slot query used to binary-search GLOBAL ids. On a cold FVC5
// chart that decoded one whole segment per probe — hundreds of ms per
// hover on a 2.36M-note chart. These search through the segment
// directory first (router keys, no decode), so at most the ONE segment
// that can hold the answer is decoded.
//   lowerBoundPos: first note id whose position >= position (seconds)
//   upperBoundPos: first note id whose position >  position (seconds)
// Both return getLength() when no note qualifies.
int64_t lowerBoundPos(double position);
int64_t upperBoundPos(double position);

// === Flat slab-command note window ===
// Builds one double array from the live chart store for [start, start+count).
// There is no header or directory. The block starts with lane=0, type=0,
// index=0. LANEINC/TYPEINC/INDEXINC command slots add signed deltas to the
// current lane/type/index. Normal blocks hold one slab per lane/type/index
// combination: the command run announces the slab, then its positions and
// optional durations follow. Slabs with 8 or more notes use RANGE blocks of
// up to 256 notes when the current slice has at least 1024 notes, and up to
// 128 notes otherwise: exact double-key or 1e-13 tick delta palettes coded
// with a byte-rANS range coder.
// Each RANGE block is independent of LANEINC/TYPEINC/INDEXINC overrides and
// holds only note positions and durations. Shorter slabs keep raw 64-bit
// position slots. Slabs are in first-appearance order, or sorted
// lane/type/index order when needed to match ties, and the reader merges them
// by position. Tie orders that cannot merge cleanly fall back to the inline
// command stream with an ORDER marker when needed. Command bits 32..47 hold a
// 16-bit duration mask for the next up to 16 raw notes; bit k means note k has
// a duration slot. DURMASK refreshes that mask when a duration is needed
// farther along a raw slab. Every raw note has one raw 64-bit position slot,
// followed by one raw 64-bit duration slot when its mask bit is set. Positions
// and durations are stored bit-exact with no sign-flip carriers. Returns the
// number of notes loaded (<= count, clamped at chart end), 0 when the range is
// empty/out of range, or -1 on failure. The array stays valid until the next
// chartSoaPrepare call. includeDuration=false emits no durations;
// includeDuration=true stores a duration only when duration > 0.
int64_t chartSoaPrepare(int64_t start, int64_t count, bool includeDuration);
double* chartSoaFlat(void);
uint64_t chartSoaElemCount(void);
uint64_t chartSoaBlockBytes(void);

// Cursor view over the block built by chartSoaPrepare, used by the Haxe
// component. chartSoaViewBegin parses the block and prepares ordered output.
// chartSoaViewPack writes three doubles per ordered note (position, duration,
// and kind bits); chartSoaViewPackedCount returns the note count.
bool chartSoaViewBegin(void);
bool chartSoaViewNext(void);
double chartSoaViewPos(void);
double chartSoaViewDur(void);
int64_t chartSoaViewKind(void);
double* chartSoaViewPack(void);
int64_t chartSoaViewPackedCount(void);
#endif /* CHART_FILE_H */
