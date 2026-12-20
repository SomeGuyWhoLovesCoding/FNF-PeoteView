// End-to-end undo/redo check on a chart loaded from disk:
//   build -> save -> load (cold shards) -> edit -> undo all -> redo all
//   -> save -> load again
// After every step the public reads must show the expected chart, and every
// position query (the router the note system uses to find the render
// window) must return the right id.
#include "../src/underlying/data/chart/chart_file_core.cpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <vector>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

struct Rec { double pos, dur; int idx, type, lane; };

static std::vector<Rec> dump(ChartFileReader& r) {
    std::vector<Rec> out;
    const int64_t n = r.getLength();
    for (int64_t i = 0; i < n; ++i) {
        double p = 0, d = 0; uint64_t k = 0;
        if (!r.getNoteFields(i, p, d, k)) { Rec bad = { -1, -1, -1, -1, -1 }; out.push_back(bad); continue; }
        Rec x;
        x.pos = p; x.dur = d;
        x.idx = (int)(k >> 32);
        x.type = (int)((k >> 8) & 0xFFFFFFu);
        x.lane = (int)(k & 0xFFu);
        out.push_back(x);
    }
    return out;
}

static bool sameQuiet(const std::vector<Rec>& a, const std::vector<Rec>& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (a[i].pos != b[i].pos || a[i].dur != b[i].dur || a[i].idx != b[i].idx
            || a[i].type != b[i].type || a[i].lane != b[i].lane) return false;
    }
    return true;
}

static bool same(const std::vector<Rec>& a, const std::vector<Rec>& b) {
    if (sameQuiet(a, b)) return true;
    printf("  sizes %zu vs %zu\n", a.size(), b.size());
    const size_t n = a.size() < b.size() ? a.size() : b.size();
    for (size_t i = 0; i < n; ++i) {
        if (a[i].pos != b[i].pos || a[i].dur != b[i].dur || a[i].idx != b[i].idx
            || a[i].type != b[i].type || a[i].lane != b[i].lane) {
            printf("  first diff at %zu: (%.17g,%.17g,%d,%d,%d) vs (%.17g,%.17g,%d,%d,%d)\n",
                i, a[i].pos, a[i].dur, a[i].idx, a[i].type, a[i].lane,
                b[i].pos, b[i].dur, b[i].idx, b[i].type, b[i].lane);
            break;
        }
    }
    return false;
}

// The render window is derived from lowerBoundPos/upperBoundPos, which route
// through each shard's start key. A stale start key (a save that changes the
// router scale) makes them return the wrong id without any read failing.
static bool routingOk(ChartFileReader& r, const char* tag) {
    const int64_t n = r.getLength();
    for (int64_t i = 0; i < n; ++i) {
        const double p = r.getNote_pos(i);
        int64_t first = i;
        while (first > 0 && r.getNote_pos(first - 1) == p) --first;
        if (r.lowerBoundPos(p) != first) {
            printf("  lowerBoundPos(%.17g) = %lld, expected %lld (%s)\n",
                p, (long long)r.lowerBoundPos(p), (long long)first, tag);
            return false;
        }
        int64_t last = i;
        while (last + 1 < n && r.getNote_pos(last + 1) == p) ++last;
        if (r.upperBoundPos(p) != last + 1) {
            printf("  upperBoundPos(%.17g) = %lld, expected %lld (%s)\n",
                p, (long long)r.upperBoundPos(p), (long long)last + 1, tag);
            return false;
        }
    }
    return true;
}

static std::string tempPath(const char* name) {
    const char* dir = getenv("TEMP");
    std::string p = dir ? dir : ".";
    p += "/";
    p += name;
    return p;
}

// Stages the SAME calls EditorEditSystem makes: the staged range array, the
// bulk add, the native snapshot, the clipboard.
static void stageRemoval(ChartFileReader& r, int64_t lo, int64_t hi) {
    r.clearStaged();
    r.stageRemovalRange(lo, hi);
}

static std::vector<std::pair<int64_t, int64_t>> addedRanges(ChartFileReader& r) {
    std::vector<std::pair<int64_t, int64_t>> out;
    const int32_t n = r.getAddedRangeCount();
    for (int32_t k = 0; k < n; ++k) out.push_back({ r.getAddedRangeLo(k), r.getAddedRangeHi(k) });
    return out;
}

struct Op { std::function<void()> undo; std::function<void()> redo; };

int main() {
    const std::string path = tempPath("fvc_roundtrip_a.fvc");
    const std::string path2 = tempPath("fvc_roundtrip_b.fvc");
    std::remove(path.c_str());
    std::remove(path2.c_str());

    ChartFileReader r;

    // 8 shards of 2.5 s, 6 notes each, positions on a 1.0 s grid, plus ONE
    // off-grid note: the save after that note leaves the router grid is
    // what changes the router domain under the open shards.
    const double offGrid = 6.3;
    for (int s = 0; s < 8; ++s)
        for (int k = 0; k < 5; ++k) {
            const double p = s * 2.5 + 0.5 * k;
            r.addNote(p, (k == 4 ? 0.4 : 0.0), (uint32_t)(k % 4), 1, (uint32_t)((s + k) % 2));
        }
    r.addNote(offGrid, 0.0, 2, 1, 0);   // the odd one: lowers the router grid
    r.addNote(6.5, 0.0, 1, 1, 0);       // tie with nothing: 6.5 is off the 0.5 grid
    const int64_t built = r.getLength();

    CHECK(r.saveAs(path.c_str()));
    CHECK(r.getLength() == built);
    CHECK(routingOk(r, "after the first save (units still open)"));
    CHECK(r.testStore()->isSorted());

    // ---- load from disk: cold shards, the editor's real start state ----
    CHECK(r.open(path.c_str()));
    CHECK(r.getLength() == built);
    CHECK(routingOk(r, "after the load"));
    std::vector<std::vector<Rec>> states;
    states.push_back(dump(r));

    std::vector<Op> ops;

    // 1. kind 0: add a note. Undo removes exactly its id; redo puts it back.
    {
        const double p = 8.5, d = 0.25;
        const int idx = 3, type = 2, lane = 1;
        const int64_t id = r.addNote(p, d, (uint32_t)idx, (uint32_t)type, (uint32_t)lane);
        CHECK(id >= 0);
        ops.push_back(Op{
            [&r, id] {
                stageRemoval(r, id, id);
                CHECK(r.removeNotesFromRangeArray() == 1);
            },
            [&r, id, p, d, idx, type, lane] {
                CHECK(r.insertNoteAtId(id, p, d, (uint32_t)idx, (uint32_t)type, (uint32_t)lane) == id);
            }
        });
        states.push_back(dump(r));
    }

    // 2. kind 1: delete ONE WHOLE SHARD through the native snapshot — the
    //    shard empties and is erased, so the undo has to rebuild it at the
    //    exact ids.
    {
        const int64_t lo = 10, hi = 15;   // every note of the 5.0-7.5 s shard
        CHECK(r.getNote_pos(lo) >= 5.0 && r.getNote_pos(hi) < 7.5);
        stageRemoval(r, lo, hi);
        const int32_t snap = r.captureRemovalSnapshot();
        CHECK(snap >= 0);
        CHECK(r.removeNotesFromRangeArray() == (hi - lo + 1));
        ops.push_back(Op{
            [&r, snap] { CHECK(r.replayRemovalSnapshot(snap) > 0); },
            [&r, lo, hi] {
                stageRemoval(r, lo, hi);
                CHECK(r.removeNotesFromRangeArray() == (hi - lo + 1));
            }
        });
        states.push_back(dump(r));
    }

    // 3. kind 2: replace (remove + exact-id re-insert, one history step).
    {
        const int64_t rid = 20;
        double p = 0, dp = 0, oldDur = 0; uint64_t k = 0;
        CHECK(r.getNoteFields(rid, dp, oldDur, k));
        p = dp;
        const int oIdx = (int)(k >> 32), oType = (int)((k >> 8) & 0xFFFFFFu), oLane = (int)(k & 0xFFu);
        ops.push_back(Op{
            [&r, rid, p, oldDur, oIdx, oType, oLane] {
                r.removeNote(rid);
                CHECK(r.insertNoteAtId(rid, p, oldDur, (uint32_t)oIdx, (uint32_t)oType, (uint32_t)oLane) == rid);
            },
            [&r, rid, p] {
                r.removeNote(rid);
                CHECK(r.insertNoteAtId(rid, p, 0.75, 3, 2, 1) == rid);
            }
        });
        r.removeNote(rid);
        CHECK(r.insertNoteAtId(rid, p, 0.75, 3, 2, 1) == rid);
        states.push_back(dump(r));
    }

    // 4. kind 3: mirror the columns of ids 18..24 (an involution).
    {
        const int64_t lo = 18, hi = 24;
        ops.push_back(Op{
            [&r, lo, hi] {
                r.clearStaged();
                r.stageMirrorRange(lo, hi);
                CHECK(r.mirrorNotes(2, 3) > 0);
            },
            [&r, lo, hi] {
                r.clearStaged();
                r.stageMirrorRange(lo, hi);
                CHECK(r.mirrorNotes(2, 3) > 0);
            }
        });
        ops.back().redo();   // the gesture itself
        states.push_back(dump(r));
    }

    // 5. kind 4: shift the columns/lanes of ids 30..34 (inverse on undo).
    {
        const int64_t lo = 30, hi = 34;
        ops.push_back(Op{
            [&r, lo, hi] {
                r.clearStaged();
                r.stageShiftRange(lo, hi);
                CHECK(r.shiftNotes(-1, -1, 4, 2) > 0);
            },
            [&r, lo, hi] {
                r.clearStaged();
                r.stageShiftRange(lo, hi);
                CHECK(r.shiftNotes(1, 1, 4, 2) > 0);
            }
        });
        ops.back().redo();
        states.push_back(dump(r));
    }

    // 6. kind 5: copy ids 0..5, paste at 10.0. Undo removes the pasted ids;
    //    redo replays the same clipboard at the same anchor.
    {
        const double anchor = 10.0;
        r.clearStaged();
        r.stageClipboardRange(0, 5);
        CHECK(r.clipboardCopy() > 0);
        CHECK(r.clipboardPaste(anchor, 0, 0, 4, 2) > 0);
        std::vector<std::pair<int64_t, int64_t>> pasted = addedRanges(r);
        CHECK(!pasted.empty());
        ops.push_back(Op{
            [&r, pasted] {
                r.clearStaged();
                for (auto& rg : pasted) r.stageRemovalRange(rg.first, rg.second);
                CHECK(r.removeNotesFromRangeArray() > 0);
            },
            [&r, anchor] {
                CHECK(r.clipboardPaste(anchor, 0, 0, 4, 2) > 0);
            }
        });
        states.push_back(dump(r));
    }

    // 7. kind 1 on the LAST shard: the delete empties the chart's tail, so
    //    the undo has to rebuild the last shard and land every note on its
    //    exact id (the restore's id may fall back to a plain add).
    {
        const int64_t len = r.getLength();
        const double lastPos = r.getNote_pos(len - 1);
        const double base = std::floor(lastPos / 2.5) * 2.5;
        int64_t lo = 0;
        while (lo < len && r.getNote_pos(lo) < base) ++lo;
        const int64_t hi = len - 1;
        CHECK(lo < hi);
        stageRemoval(r, lo, hi);
        const int32_t snap = r.captureRemovalSnapshot();
        CHECK(snap >= 0);
        CHECK(r.removeNotesFromRangeArray() == (hi - lo + 1));
        // The redo input is filled by the undo, so it outlives this block.
        auto tailRanges = std::make_shared<std::vector<std::pair<int64_t, int64_t>>>();
        ops.push_back(Op{
            [&r, snap, tailRanges] {
                CHECK(r.replayRemovalSnapshot(snap) > 0);
                *tailRanges = addedRanges(r);
            },
            [&r, tailRanges] {
                r.clearStaged();
                for (auto& rg : *tailRanges) r.stageRemovalRange(rg.first, rg.second);
                CHECK(r.removeNotesFromRangeArray() > 0);
            }
        });
        states.push_back(dump(r));
    }

    CHECK(ops.size() + 1 == states.size());

    // ---- undo every command, newest first: each step must reproduce the
    //      exact chart that existed before that command ----
    for (int k = (int)ops.size() - 1; k >= 0; --k) {
        printf("undo %d\n", k);
        ops[(size_t)k].undo();
        CHECK(same(dump(r), states[(size_t)k]));
        CHECK(routingOk(r, "after an undo"));
        CHECK(r.testStore()->isSorted());
    }
    CHECK(same(dump(r), states[0]));

    // ---- redo every command, oldest first ----
    for (size_t k = 0; k < ops.size(); ++k) {
        printf("redo %zu\n", k);
        ops[k].redo();
        CHECK(same(dump(r), states[k + 1]));
        CHECK(routingOk(r, "after a redo"));
        CHECK(r.testStore()->isSorted());
    }

    // ---- save the final state, load it again, and compare ----
    const std::vector<Rec> finalState = states.back();
    CHECK(r.saveAs(path2.c_str()));
    CHECK(routingOk(r, "after the second save (units still open)"));
    CHECK(r.open(path2.c_str()));
    CHECK(same(dump(r), finalState));
    CHECK(routingOk(r, "after the second load"));
    CHECK(r.testStore()->isSorted());

    std::remove(path.c_str());
    std::remove(path2.c_str());
    printf("%s\n", failures ? "FAILED" : "ok");
    return failures ? 1 : 0;
}
