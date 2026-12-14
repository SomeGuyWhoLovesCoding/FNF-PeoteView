// Brute-force note-system roundtrip on a REAL song chart.
//
//   chart.json -> FVC5 -> load (cold shards) -> edits / undo / redo / saves
//   -> save -> load again
//
// Two things are checked after every step:
//
//  1. ROUTING. The note system never walks the chart to find its window: it
//     calls File.lowerBoundPos / File.upperBoundPos, and those two calls route
//     through each shard's start key. A start key from an OLD router domain
//     makes them return the wrong id while every note read still succeeds, so
//     the window can silently miss notes (they never draw until the next
//     edit). Both calls are compared against a plain binary search over the
//     notes, at every note position of the last shards plus a spread of
//     positions over the whole chart.
//
//  2. THE DRAW PASS. The render path is modeled exactly: per-index bindings
//     (NotePool.peekNote reuse), recycled on every mutation over the same
//     strip the light reset recycles (old window + minBottom cursor). Every
//     note the spawner would draw must equal the note the store holds at that
//     index. A mismatch is a note stuck on its stale pixels.
#include "../src/underlying/data/chart/chart_file_core.cpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

static int failures = 0;
static std::chrono::steady_clock::time_point startTime;
static void mark(const char* tag) {
    const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - startTime).count();
    printf("[%7.2fs] %s\n", t, tag);
}
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

struct Rec { double pos, dur; int idx, type, lane; };

static bool readRec(ChartFileReader& r, int64_t i, Rec& out) {
    double p = 0, d = 0; uint64_t k = 0;
    if (!r.getNoteFields(i, p, d, k)) return false;
    out.pos = p; out.dur = d;
    out.idx = (int)(k >> 32);
    out.type = (int)((k >> 8) & 0xFFFFFFu);
    out.lane = (int)(k & 0xFFu);
    return true;
}

static bool sameRec(const Rec& a, const Rec& b) {
    return a.pos == b.pos && a.dur == b.dur && a.idx == b.idx && a.type == b.type && a.lane == b.lane;
}

// Whole-chart fingerprint (pos/dur/kind of every note).
static uint64_t chartHash(ChartFileReader& r) {
    uint64_t h = 1469598103934665603ull;
    const int64_t n = r.getLength();
    for (int64_t i = 0; i < n; ++i) {
        double p = 0, d = 0; uint64_t k = 0;
        if (!r.getNoteFields(i, p, d, k)) { h ^= 0xFFu; h *= 1099511628211ull; continue; }
        uint64_t w[3] = { (uint64_t)p, (uint64_t)d, k };
        for (int j = 0; j < 3; ++j) { h ^= w[j]; h *= 1099511628211ull; }
    }
    return h;
}

// Ground truth: the note positions, read ONCE in order (a random-id binary
// search per probe would re-decode a shard per step and make the test hours
// long), then plain binary search. No router, no shard keys.
static std::vector<double> gPos;
static void fillPositions(ChartFileReader& r) {
    const int64_t n = r.getLength();
    gPos.resize((size_t)n);
    for (int64_t i = 0; i < n; ++i) gPos[(size_t)i] = r.getNote_pos(i);
}
static int64_t trueLower(ChartFileReader&, double p) {
    return (int64_t)(std::lower_bound(gPos.begin(), gPos.end(), p) - gPos.begin());
}
static int64_t trueUpper(ChartFileReader&, double p) {
    return (int64_t)(std::upper_bound(gPos.begin(), gPos.end(), p) - gPos.begin());
}

static long routingProbe(ChartFileReader& r, const std::vector<double>& probes, const char* tag, bool verbose) {
    long bad = 0;
    long seen = 0;
    for (double p : probes) {
        ++seen;
        if ((seen % 100) == 0) printf("  probe %ld/%zu\n", seen, probes.size());
        const int64_t wantLo = trueLower(r, p);
        const int64_t wantHi = trueUpper(r, p);
        const int64_t gotLo = r.lowerBoundPos(p);
        const int64_t gotHi = r.upperBoundPos(p);
        if (gotLo != wantLo || gotHi != wantHi) {
            ++bad;
            if (bad <= 5 && verbose)
                printf("  %s: pos %.17g -> lower %lld (want %lld), upper %lld (want %lld)\n",
                    tag, p, (long long)gotLo, (long long)wantLo, (long long)gotHi, (long long)wantHi);
        }
    }
    if (bad && verbose) printf("  %s: %ld of %zu probes wrong\n", tag, bad, probes.size());
    return bad;
}

static void countBad(long bad) { if (bad) ++failures; }

// Every note position of ids [lo, hi) plus each one's midpoints.
static void addNoteProbes(ChartFileReader& r, int64_t lo, int64_t hi, std::vector<double>& out) {
    for (int64_t i = lo; i < hi; ++i) {
        const double p = r.getNote_pos(i);
        out.push_back(p);
        if (i + 1 < hi) out.push_back(0.5 * (p + r.getNote_pos(i + 1)));
        out.push_back(p - 1e-7);
    }
}

// Position spread over the whole chart (the editor's seek positions).
static void addSpreadProbes(ChartFileReader& r, int count, std::vector<double>& out) {
    const double end = r.getLength() > 0 ? r.getNote_pos(r.getLength() - 1) : 0.0;
    out.push_back(-1.0);
    out.push_back(0.0);
    for (int k = 0; k <= count; ++k) out.push_back(end * (double)k / (double)count);
    // every 2.5 s shard boundary, one tick either side
    for (double t = 0; t < end + 5.0; t += 2.5) { out.push_back(t); out.push_back(t - 1e-7); out.push_back(t + 1e-7); }
}

// =====================================================================
//  The note system's render path, modeled exactly.
//  NoteSpawner:  bottom = lowerBoundPos(pos - despawnDist)
//                top    = upperBoundPos(pos + spawnDist)
//                minBottom = lowerBoundPos(pos)
//  NoteSystem.onChartMutated (light reset): recycle [minBottom, top) of the
//  OLD window, then re-derive the edges. The next frame's draw pass re-binds.
//  processNotes: i = max(minBottom, bottom) .. top; a bound index reuses its
//  MetaNote (peekNote) instead of re-reading the chart.
// =====================================================================
struct Emu {
    static constexpr double SPAWN = 4.0;     // seconds (a small window: the model, not the real 296 s)
    static constexpr double DESPAWN = 0.5;   // seconds
    std::vector<Rec> bind;
    std::vector<unsigned char> have;
    int64_t bottom = 0, top = 0, minBottom = 0;
    double pos = 0;

    void init(int64_t n) {
        bind.assign((size_t)n, Rec{ 0, 0, 0, 0, 0 });
        have.assign((size_t)n, 0);
        bottom = top = minBottom = 0;
    }

    void rewindow(ChartFileReader& r) {
        minBottom = r.lowerBoundPos(pos);
        bottom = r.lowerBoundPos(pos - DESPAWN);
        top = r.upperBoundPos(pos + SPAWN);
    }

    // NoteSystem.onChartMutated: recycle the old strip, derive the new window.
    void mutate(ChartFileReader& r) {
        int64_t lo = bottom, hi = top;
        if (minBottom < lo) lo = minBottom;
        if (lo < 0) lo = 0;
        if (hi > (int64_t)have.size()) hi = (int64_t)have.size();
        for (int64_t i = lo; i < hi; ++i) have[(size_t)i] = 0;
        rewindow(r);
    }

    // One render frame. Returns the number of notes that would draw stale.
    long frame(ChartFileReader& r, long& drawn) {
        long bad = 0;
        drawn = 0;
        int64_t i = bottom < minBottom ? minBottom : bottom;
        if (i < 0) i = 0;
        const int64_t n = r.getLength();
        for (; i < top && i < n; ++i) {
            Rec s;
            if (!readRec(r, i, s)) { ++bad; continue; }
            if (have[(size_t)i]) {
                if (!sameRec(bind[(size_t)i], s)) {
                    if (bad < 5) printf("  stale binding at %lld: drawn (%.17g,%.17g,%d,%d,%d) store (%.17g,%.17g,%d,%d,%d)\n",
                        (long long)i, bind[(size_t)i].pos, bind[(size_t)i].dur, bind[(size_t)i].idx,
                        bind[(size_t)i].type, bind[(size_t)i].lane, s.pos, s.dur, s.idx, s.type, s.lane);
                    ++bad;
                }
            } else { bind[(size_t)i] = s; have[(size_t)i] = 1; }
            ++drawn;
        }
        return bad;
    }
};

// One chart mutation at `pos` followed by one draw pass, plus the exactness of
// the window edges against the binary-search ground truth.
static void windowStep(ChartFileReader& r, Emu& e, double pos, const char* tag) {
    e.pos = pos;
    e.mutate(r);
    const int64_t wantBottom = trueLower(r, pos - Emu::DESPAWN);
    const int64_t wantTop = trueUpper(r, pos + Emu::SPAWN);
    if (e.bottom != wantBottom || e.top != wantTop) {
        printf("  %s: window [%lld,%lld) want [%lld,%lld)\n", tag,
            (long long)e.bottom, (long long)e.top, (long long)wantBottom, (long long)wantTop);
        ++failures;
    }
    long drawn = 0;
    const long bad = e.frame(r, drawn);
    if (bad) {
        printf("  %s: %ld of %ld drawn notes stale\n", tag, bad, drawn);
        ++failures;
    }
}

static std::string replaceExt(const std::string& p, const char* ext) {
    const size_t dot = p.find_last_of('.');
    return p.substr(0, dot) + ext;
}

static std::string dirOf(const std::string& p) {
    const size_t slash = p.find_last_of("/\\");
    return slash == std::string::npos ? std::string(".") : p.substr(0, slash);
}

// A save re-defines the router domain (E/G/R). Direct check: each shard's
// start key must be the key of its first note in the CURRENT domain.
static void checkKeys(ChartFileReader& r, const char* tag) {
    if (!r.testStore()->testRouterKeysOk()) {
        printf("  %s: a shard start key is stale (old router domain)\n", tag);
        ++failures;
    }
}

static std::string tempPath(const char* name) {
    const char* dir = getenv("TEMP");
    std::string p = dir ? dir : ".";
    p += "/";
    p += name;
    return p;
}

// The router domain really does move: a chart on a coarse grid has a large
// gcd, and one off-grid note drops it to 1 on the next save, which multiplies
// every key. The live shards must be re-keyed with it, or every position
// query (the note system's whole window) lands on the wrong shard.
static void gridDomainCheck() {
    const std::string p = tempPath("fvc_grid_domain.fvc");
    std::remove(p.c_str());
    ChartFileReader g;
    // 100 s of a 0.5 s grid: more than SEGMENT_MAX_SHARDS (32) shards, so the
    // file really has several segments and the start keys matter.
    for (int i = 0; i < 200; ++i)
        g.addNote(0.5 * i, 0.0, (uint32_t)(i % 4), 1, (uint32_t)(i % 2));
    CHECK(g.saveAs(p.c_str()));
    const uint64_t gBefore = CHART_GRID_G;
    CHECK(gBefore > 1);
    CHECK(g.open(p.c_str()));
    CHECK(g.testStore()->segmentCount() >= 2);
    CHECK(g.testStore()->testRouterKeysOk());
    const int64_t id = g.addNote(3.0001234, 0.0, 1, 1, 0);
    CHECK(id >= 0);
    CHECK(g.save());
    printf("grid domain: G %llu -> %llu\n", (unsigned long long)gBefore, (unsigned long long)CHART_GRID_G);
    CHECK(CHART_GRID_G < gBefore);
    checkKeys(g, "after the grid-changing save");
    for (int64_t i = 0; i < g.getLength(); ++i) {
        const double pos = g.getNote_pos(i);
        int64_t first = i;
        while (first > 0 && g.getNote_pos(first - 1) == pos) --first;
        int64_t last = i;
        while (last + 1 < g.getLength() && g.getNote_pos(last + 1) == pos) ++last;
        CHECK(g.lowerBoundPos(pos) == first);
        CHECK(g.upperBoundPos(pos) == last + 1);
    }
    std::remove(p.c_str());
}

int main(int argc, char** argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    startTime = std::chrono::steady_clock::now();
    gridDomainCheck();
    mark("grid domain checked");
    std::string jsonPath = argc > 1 ? argv[1] : "";
    if (jsonPath.empty()) { printf("usage: test_notesystem_roundtrip <chart.json>\n"); return 2; }
    const std::string fvcPath = replaceExt(jsonPath, ".fvc");
    const std::string workPath = replaceExt(jsonPath, "_work.fvc");
    std::remove(workPath.c_str());

    // ---- build the FVC5 image once (the game's JSON -> FVC conversion) ----
    {
        std::ifstream have(fvcPath, std::ios::binary);
        const bool exists = have.good() && have.peek() != std::ifstream::traits_type::eof();
        have.close();
        if (!exists) {
            printf("converting %s\n", jsonPath.c_str());
            // The game's own load path: opening the song directory finds
            // chart.json, transpiles it to chart.fvc and loads that.
            ChartFileReader conv;
            if (!conv.open(jsonPath.c_str())) { printf("FAIL: conversion\n"); return 1; }
            printf("converted: %lld notes, E %d G %llu R %lld\n", (long long)conv.getLength(), CHART_E,
                (unsigned long long)CHART_GRID_G, (long long)CHART_GRID_R);
        }
    }
    {
        std::ifstream in(fvcPath, std::ios::binary);
        if (!in) { printf("FAIL: no %s\n", fvcPath.c_str()); return 1; }
        std::ofstream out(workPath, std::ios::binary | std::ios::trunc);
        out << in.rdbuf();
        out.close();
    }

    ChartFileReader r;
    CHECK(r.open(workPath.c_str()));
    const int64_t n0 = r.getLength();
    printf("notes %lld, E %d G %llu R %lld\n", (long long)n0, CHART_E,
        (unsigned long long)CHART_GRID_G, (long long)CHART_GRID_R);
    CHECK(n0 > 1000000);
    CHECK(r.testStore()->isSorted());
    checkKeys(r, "after the load");
    std::vector<uint64_t> hashes;
    hashes.push_back(chartHash(r));

    mark("loaded");
    fillPositions(r);
    mark("positions read");
    std::vector<double> probes;
    addSpreadProbes(r, 4000, probes);
    // a sample of note positions inside the last 5 s: the tail the editor redraws
    {
        const double last = r.getNote_pos(n0 - 1);
        int64_t lo = n0 - 1;
        while (lo > 0 && r.getNote_pos(lo - 1) >= last - 5.0) --lo;
        for (int64_t i = lo; i < n0; i += 64) addNoteProbes(r, i, i + 1, probes);
    }
    printf("routing probes %zu\n", probes.size());
    CHECK(routingProbe(r, probes, "after the load", true) == 0);
    mark("load routing checked");

    // draw positions: a spread over the chart plus the tail
    const double endPos = r.getNote_pos(n0 - 1);
    std::vector<double> frames;
    for (int k = 0; k <= 8; ++k) frames.push_back(endPos * (double)k / 8.0);
    frames.push_back(endPos - 1.0);
    frames.push_back(endPos - 0.25);
    // A handful of frames: enough for the intermediate checks, cheap even
    // while the router is still wrong.
    std::vector<double> few;
    for (int k = 0; k <= 4; ++k) few.push_back(endPos * (double)k / 4.0);
    few.push_back(endPos - 1.0);

    Emu e;
    e.init(n0);
    for (double p : frames) windowStep(r, e, p, "load");
    mark("load frames checked");

    // ==================================================================
    //  Edits: an off-grid add (the router grid changes on the next save),
    //  then a whole-shard delete with undo/redo, saving in between — the
    //  exact load -> edit -> autosave -> undo/redo order.
    // ==================================================================
    const double addPos = 0.4 * endPos + 0.0001234;   // off every grid
    const double addDur = 0.123;
    const int addIdx = 2, addType = 1, addLane = 0;
    const int64_t addId = r.addNote(addPos, addDur, (uint32_t)addIdx, (uint32_t)addType, (uint32_t)addLane);
    CHECK(addId >= 0);
    CHECK(r.getLength() == n0 + 1);
    hashes.push_back(chartHash(r));
    fillPositions(r);
    checkKeys(r, "after the add");
    for (double p : few) windowStep(r, e, p, "after the add");
    mark("add checked");

    CHECK(r.save());   // the editor's autosave: snapshotTo sets a new router domain
    printf("after save: E %d G %llu R %lld\n", CHART_E,
        (unsigned long long)CHART_GRID_G, (long long)CHART_GRID_R);
    fillPositions(r);
    checkKeys(r, "after the save");
    for (double p : few) windowStep(r, e, p, "after the save");
    mark("save checked");

    // undo the add: exactly its id
    r.clearStaged();
    r.stageRemovalRange(addId, addId);
    CHECK(r.removeNotesFromRangeArray() == 1);
    CHECK(r.getLength() == n0);
    CHECK(chartHash(r) == hashes[0]);   // the undo restored the exact chart
    fillPositions(r);
    checkKeys(r, "after the undo");
    for (double p : few) windowStep(r, e, p, "after the undo");

    // redo the add: the exact id again
    CHECK(r.insertNoteAtId(addId, addPos, addDur, (uint32_t)addIdx, (uint32_t)addType, (uint32_t)addLane) == addId);
    CHECK(chartHash(r) == hashes[1]);   // the redo restored the exact chart
    fillPositions(r);
    checkKeys(r, "after the redo");
    for (double p : few) windowStep(r, e, p, "after the redo");
    CHECK(r.save());
    checkKeys(r, "after the second save");
    mark("undo/redo checked");

    // ==================================================================
    //  The LAST shard: delete every note of the final 2.5 s bucket through
    //  the native snapshot, undo it, redo it. The note system sits on the
    //  last note during all three.
    // ==================================================================
    {
        const int64_t len = r.getLength();
        const double lastPos = r.getNote_pos(len - 1);
        const double base = std::floor(lastPos / 2.5) * 2.5;
        int64_t lo = len - 1;
        while (lo > 0 && r.getNote_pos(lo - 1) >= base) --lo;
        const int64_t hi = len - 1;
        CHECK(lo <= hi);
        printf("last shard: ids %lld..%lld\n", (long long)lo, (long long)hi);
        const double watch = base;   // playhead on the deleted shard

        r.clearStaged();
        r.stageRemovalRange(lo, hi);
        const int32_t snap = r.captureRemovalSnapshot();
        CHECK(snap >= 0);
        CHECK(r.removeNotesFromRangeArray() == (hi - lo + 1));
        fillPositions(r);
        checkKeys(r, "after the tail delete");
        windowStep(r, e, watch, "after the tail delete");

        CHECK(r.replayRemovalSnapshot(snap) > 0);
        fillPositions(r);
        checkKeys(r, "after the tail undo");
        windowStep(r, e, watch, "after the tail undo");
        for (double p : few) windowStep(r, e, p, "after the tail undo (spread)");

        // redo = remove exactly the ranges the undo recorded
        r.clearStaged();
        const int32_t rangeCount = r.getAddedRangeCount();
        for (int32_t k = 0; k < rangeCount; ++k) r.stageRemovalRange(r.getAddedRangeLo(k), r.getAddedRangeHi(k));
        CHECK(r.removeNotesFromRangeArray() > 0);
        fillPositions(r);
        checkKeys(r, "after the tail redo");
        windowStep(r, e, watch, "after the tail redo");

        // and back once more (the undo has to rebuild the tail again)
        CHECK(r.replayRemovalSnapshot(snap) > 0);
        fillPositions(r);
        checkKeys(r, "after the tail undo again");
        CHECK(chartHash(r) == hashes[1]);   // the second undo is exact again
        windowStep(r, e, watch, "after the tail undo again");
        for (double p : frames) windowStep(r, e, p, "after the tail undo again (spread)");
        mark("tail checked");
    }

    // ---- save, load again: byte-stable chart and correct routing ----
    const uint64_t finalHash = chartHash(r);
    CHECK(r.saveAs(workPath.c_str()));
    CHECK(chartHash(r) == finalHash);
    fillPositions(r);
    checkKeys(r, "after the final save");
    {
        const long bad = routingProbe(r, probes, "after the final save", true);
        printf("  routing: %ld wrong of %zu\n", bad, probes.size());
        countBad(bad);
    }
    mark("final save routing checked");
    Emu e2;
    e2.init(r.getLength());
    for (double p : frames) windowStep(r, e2, p, "after the final save");
    mark("final save frames checked");

    // reload from disk
    CHECK(r.open(workPath.c_str()));
    printf("after reload: notes %lld, E %d G %llu R %lld\n", (long long)r.getLength(), CHART_E,
        (unsigned long long)CHART_GRID_G, (long long)CHART_GRID_R);
    CHECK(chartHash(r) == finalHash);
    CHECK(r.testStore()->isSorted());
    fillPositions(r);
    checkKeys(r, "after the reload");
    {
        const long bad = routingProbe(r, probes, "after the reload", true);
        printf("  routing: %ld wrong of %zu\n", bad, probes.size());
        countBad(bad);
    }
    Emu e3;
    e3.init(r.getLength());
    for (double p : frames) windowStep(r, e3, p, "after the reload");
    mark("reload frames checked");

    std::remove(workPath.c_str());
    printf("%s\n", failures ? "FAILED" : "ok");
    return failures ? 1 : 0;
}
