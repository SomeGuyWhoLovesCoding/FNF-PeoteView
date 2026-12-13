// Temporary verification for the v4 chart core: single inserts with equal
// positions, tree reads, judge bits, bulk planned runs, CU24 close/open,
// leaf splits, save/reload and bulk append/remove. Not part of the build.
#include "src/underlying/data/chart/chart_file_core.cpp"
#include <cstdio>
#include <cmath>
#include <vector>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %d: %s\n", __LINE__, #c); ++failures; } } while (0)

static bool posEq(double a, double b) { return std::fabs(a - b) < 1e-9; }
static uint32_t idxOf(uint64_t kind) { return (uint32_t)(kind >> 32); }
static uint32_t typeOf(uint64_t kind) { return (uint32_t)((kind >> 8) & 0xFFFFFFu); }
static uint32_t laneOf(uint64_t kind) { return (uint32_t)(kind & 0xFFu); }

int main() {
    const char* smallPath = "core_edit_test.fvc";
    core_destroyChart();
    core_createChart(smallPath);

    // --- single inserts, including five equal positions ---
    for (int i = 0; i < 5; ++i)
        core_addNote(1.0, 0.0, i, 1, 0);
    core_addNote(0.5, 0.0, 9, 2, 0);
    core_addNote(2.0, 0.0, 7, 3, 1);
    CHECK(core_getLength() == 7);
    CHECK(core_getOpenNoteCount() == 7);
    CHECK(core_getWarmNoteCount() == 0);

    double p = 0, d = 0; uint64_t k = 0;
    CHECK(core_getNoteFields(0, p, d, k));
    CHECK(posEq(p, 0.5));
    CHECK(idxOf(k) == 9 && typeOf(k) == 2 && laneOf(k) == 0);
    for (int i = 0; i < 5; ++i) {
        CHECK(core_getNoteFields(1 + i, p, d, k));
        CHECK(posEq(p, 1.0));
        CHECK(idxOf(k) == (uint32_t)i);
        CHECK(typeOf(k) == 1 && laneOf(k) == 0);
    }
    CHECK(core_getNoteFields(6, p, d, k));
    CHECK(posEq(p, 2.0));
    CHECK(idxOf(k) == 7 && typeOf(k) == 3 && laneOf(k) == 1);

    for (int i = 0; i < 7; ++i) core_setJudgement(i, true);
    for (int i = 0; i < 7; ++i) CHECK(core_getJudgement(i));
    core_clearJudgements();
    for (int i = 0; i < 7; ++i) CHECK(!core_getJudgement(i));

    // --- erase front and a middle tie; ids leave in order ---
    core_removeNote(0);
    CHECK(core_getLength() == 6);
    CHECK(core_getNoteFields(0, p, d, k) && posEq(p, 1.0));
    core_removeNote(2);
    CHECK(core_getLength() == 5);
    {
        const uint32_t want[5] = { 0, 1, 3, 4, 7 };
        for (int i = 0; i < 5; ++i) {
            CHECK(core_getNoteFields(i, p, d, k));
            CHECK(posEq(p, i < 4 ? 1.0 : 2.0));
            CHECK(idxOf(k) == want[i]);
        }
    }

    // Judge/hit bits on the last note must move with the bulk insert.
    core_setJudgement(4, true);
    core_setHitFlag(4, true);

    // --- bulk planned runs: two tie groups at 1.5 / 1.75 and a 3.0 ---
    for (int i = 0; i < 4; ++i) core_stageNote(1.5, 0.0, 20 + i, 1, 0);
    for (int i = 0; i < 3; ++i) core_stageNote(1.75, 0.0, 30 + i, 1, 0);
    core_stageNote(3.0, 0.25, 40, 4, 1);
    CHECK(core_addNotes() == 8);
    CHECK(core_getLength() == 13);

    // The run ids are 4..7, 8..10, 12; the touching 4..7/8..10 merge.
    CHECK(core_getAddedRangeCount() == 2);
    CHECK(core_getAddedRangeLo(0) == 4 && core_getAddedRangeHi(0) == 10);
    CHECK(core_getAddedRangeLo(1) == 12 && core_getAddedRangeHi(1) == 12);

    {
        const double wantPos[13] = { 1.0, 1.0, 1.0, 1.0, 1.5, 1.5, 1.5, 1.5,
                                     1.75, 1.75, 1.75, 2.0, 3.0 };
        const uint32_t wantIdx[13] = { 0, 1, 3, 4, 20, 21, 22, 23,
                                       30, 31, 32, 7, 40 };
        for (int i = 0; i < 13; ++i) {
            CHECK(core_getNoteFields(i, p, d, k));
            CHECK(posEq(p, wantPos[i]));
            CHECK(idxOf(k) == wantIdx[i]);
        }
        CHECK(core_getNoteFields(12, p, d, k));
        CHECK(typeOf(k) == 4 && laneOf(k) == 1 && posEq(d, 0.25));
    }
    CHECK(core_getJudgement(11));
    CHECK(core_getHitFlag(11));
    CHECK(!core_getJudgement(4));
    core_clearJudgements();
    CHECK(!core_getJudgement(11));

    // --- close all to CU24, read one shard warm, then edit it open ---
    ShardedNoteStore* store = core_testStore();
    CHECK(store != nullptr);
    store->forceCloseAll();
    CHECK(core_getOpenNoteCount() == 0);
    CHECK(core_getWarmNoteCount() == 0);
    CHECK(core_getNoteFields(0, p, d, k));
    CHECK(posEq(p, 1.0));
    CHECK(core_getWarmNoteCount() == 13); // every note is in the one shard
    CHECK(core_getOpenNoteCount() == 0);

    core_addNote(1.25, 0.0, 50, 1, 0);
    CHECK(core_getLength() == 14);
    CHECK(core_getOpenNoteCount() == 14); // the one shard reopened
    CHECK(core_getWarmNoteCount() == 0);  // the CU24 copy was dropped
    CHECK(core_getNoteFields(4, p, d, k) && posEq(p, 1.25));
    CHECK(idxOf(k) == 50);

    CHECK(core_saveChart());
    core_loadChart(smallPath);
    CHECK(core_getLength() == 14);
    {
        double prev = -1.0;
        for (int i = 0; i < 14; ++i) {
            CHECK(core_getNoteFields(i, p, d, k));
            CHECK(p >= prev - 1e-12);
            prev = p;
        }
    }

    // --- 40k notes in one shard: leaf splits, sequential tree reads ---
    const char* bigPath = "core_edit_bigPath.fvc";
    core_destroyChart();
    core_createChart(bigPath);
    for (int i = 0; i < 40000; ++i)
        core_addNote(i * 0.00005, 0.0, i % 4, 1, 0);
    CHECK(core_getLength() == 40000);
    CHECK(core_getOpenNoteCount() == 40000);
    {
        double prev = -1.0;
        for (int i = 0; i < 40000; ++i) {
            CHECK(core_getNoteFields(i, p, d, k));
            if (!(p >= prev - 1e-12)) { CHECK(false); break; }
            prev = p;
        }
    }
    CHECK(core_getNoteFields(0, p, d, k) && posEq(p, 0.0));
    CHECK(core_getNoteFields(39999, p, d, k) && posEq(p, 39999 * 0.00005));
    CHECK(core_saveChart());
    core_loadChart(bigPath);
    CHECK(core_getLength() == 40000);

    // --- bulk append at the far end, then bulk remove those ids ---
    for (int i = 0; i < 500; ++i)
        core_stageNote(100.0 + i * 0.001, 0.0, i % 4, 1, 0);
    CHECK(core_addNotes() == 500);
    CHECK(core_getLength() == 40500);
    CHECK(core_getAddedRangeCount() == 1);
    CHECK(core_getAddedRangeLo(0) == 40000 && core_getAddedRangeHi(0) == 40499);
    {
        double prev = 0.0;
        for (int i = 0; i < 40500; ++i) {
            CHECK(core_getNoteFields(i, p, d, k));
            if (!(p >= prev - 1e-12)) { CHECK(false); break; }
            prev = p;
        }
        CHECK(core_getNoteFields(40499, p, d, k) && posEq(p, 100.0 + 499 * 0.001));
    }
    core_stageRemovalRange(40000, 40499);
    CHECK(core_removeNotesFromRangeArray() == 500);
    CHECK(core_getLength() == 40000);

    core_destroyChart();
    if (failures == 0) std::printf("CORE EDIT TEST: all checks passed\n");
    else std::printf("CORE EDIT TEST: %d FAILURES\n", failures);
    return failures ? 1 : 0;
}
