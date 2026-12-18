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

// === Flat command-stream note window ===
int64_t chartSoaPrepare(int64_t start, int64_t count, bool includeDuration) {
    return core_soaPrepare(start, count, includeDuration);
}

double* chartSoaFlat(void) {
    return core_soaFlat();
}

uint64_t chartSoaElemCount(void) {
    return core_soaElemCount();
}

uint64_t chartSoaBlockBytes(void) {
    return core_soaBlockBytes();
}

static NoteSoaReader gSoaViewReader;
static NoteSoaNote gSoaViewNote;
static std::vector<double> gSoaViewPacked;

bool chartSoaViewBegin(void) {
    const double* flat = core_soaFlat();
    const uint64_t n = core_soaElemCount();
    if (!flat || n == 0) return false;
    gSoaViewReader.reset(flat, n);
    return gSoaViewReader.ok;
}

bool chartSoaViewNext(void) {
    return gSoaViewReader.next(gSoaViewNote);
}

double chartSoaViewPos(void) {
    return gSoaViewNote.pos;
}

double chartSoaViewDur(void) {
    return gSoaViewNote.dur;
}

int64_t chartSoaViewKind(void) {
    return (int64_t)(((uint64_t)gSoaViewNote.idx << 32)
        | ((uint64_t)(gSoaViewNote.type & 0xFFFFFFu) << 8)
        | (uint64_t)(gSoaViewNote.lane & 0xFFu));
}

double* chartSoaViewNext3(void) {
    static thread_local double packed[3];
    if (!gSoaViewReader.next(gSoaViewNote)) return nullptr;
    packed[0] = gSoaViewNote.pos;
    packed[1] = gSoaViewNote.dur;
    const uint64_t kind = ((uint64_t)gSoaViewNote.idx << 32)
        | ((uint64_t)(gSoaViewNote.type & 0xFFFFFFu) << 8)
        | (uint64_t)(gSoaViewNote.lane & 0xFFu);
    std::memcpy(&packed[2], &kind, 8);
    return packed;
}

double* chartSoaViewPack(void) {
    try {
        if (gSoaViewReader.streamMode_ && !gSoaViewReader.entries_.empty()) {
            if (gSoaViewPacked.capacity() != 0u) std::vector<double>().swap(gSoaViewPacked);
            if (!gSoaViewReader.ok || !gSoaViewReader.parsed_) return nullptr;
            return reinterpret_cast<double*>(gSoaViewReader.entries_.data());
        }
        if (gSoaViewReader.lazyStream_ || (gSoaViewReader.streamMode_ && gSoaViewReader.entries_.empty())) {
            if (!gSoaViewReader.elems) return nullptr;
            NoteSoaReader tmp;
            tmp.reset(gSoaViewReader.elems, gSoaViewReader.elemCount);
            if (!tmp.ok || tmp.streamNotes_ == 0u) return nullptr;
            const size_t expect = (size_t)tmp.streamNotes_;
            if (expect > SIZE_MAX / 3u) return nullptr;
            gSoaViewPacked.clear();
            gSoaViewPacked.reserve(expect * 3u);
            NoteSoaNote n;
            for (size_t i = 0; i < expect; ++i) {
                if (!tmp.next(n)) { gSoaViewPacked.clear(); return nullptr; }
                gSoaViewPacked.push_back(n.pos);
                gSoaViewPacked.push_back(n.dur);
                const uint64_t kind = ((uint64_t)n.idx << 32)
                    | ((uint64_t)(n.type & 0xFFFFFFu) << 8)
                    | (uint64_t)(n.lane & 0xFFu);
                double kd = 0.0;
                std::memcpy(&kd, &kind, 8);
                gSoaViewPacked.push_back(kd);
            }
            if (gSoaViewPacked.empty()) return nullptr;
            return gSoaViewPacked.data();
        }
        gSoaViewPacked.clear();
        const size_t expect = gSoaViewReader.entries_.size();
        if (expect > SIZE_MAX / 3u) return nullptr;
        gSoaViewPacked.reserve(expect * 3u);
        NoteSoaNote n;
        while (gSoaViewReader.next(n)) {
            gSoaViewPacked.push_back(n.pos);
            gSoaViewPacked.push_back(n.dur);
            const uint64_t kind = ((uint64_t)n.idx << 32)
                | ((uint64_t)(n.type & 0xFFFFFFu) << 8)
                | (uint64_t)(n.lane & 0xFFu);
            double kd = 0.0;
            std::memcpy(&kd, &kind, 8);
            gSoaViewPacked.push_back(kd);
        }
        if (gSoaViewReader.emitted_ != (uint64_t)expect || gSoaViewReader.at != gSoaViewReader.elemCount) {
            gSoaViewPacked.clear();
            return nullptr;
        }
        if (gSoaViewPacked.empty()) return nullptr;
        return gSoaViewPacked.data();
    } catch (...) {
        gSoaViewPacked.clear();
        return nullptr;
    }
}

int64_t chartSoaViewPackedCount(void) {
    if (gSoaViewReader.streamMode_ && gSoaViewReader.entries_.empty())
        return (int64_t)gSoaViewReader.streamNotes_;
    if (gSoaViewReader.streamMode_) return (int64_t)gSoaViewReader.entries_.size();
    return (int64_t)(gSoaViewPacked.size() / 3u);
}
