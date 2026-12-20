// Undo exactness test: a removed note must come back on its ORIGINAL id,
// with the whole store order unchanged (equal positions included).
#include "../src/underlying/data/chart/chart_file_core.cpp"

#include <cstdio>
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

static bool same(const std::vector<Rec>& a, const std::vector<Rec>& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (a[i].pos != b[i].pos || a[i].dur != b[i].dur || a[i].idx != b[i].idx
            || a[i].type != b[i].type || a[i].lane != b[i].lane) return false;
    }
    return true;
}

int main() {
    ChartFileReader r;
    // A tie group at 1.0 s plus neighbours: the old position-insert replay
    // appended restored notes AFTER the remaining ties, shifting ids.
    const double pos[6] = { 0.5, 1.0, 1.0, 1.0, 1.0, 2.0 };
    for (int i = 0; i < 6; ++i)
        r.addNote(pos[i], i == 5 ? 0.5 : 0.0, (uint32_t)(i % 4), 1, (uint32_t)(i % 4));
    const std::vector<Rec> before = dump(r);
    CHECK(before.size() == 6);

    // Deleting inside the tie group: snapshot + commit.
    r.clearStaged();
    r.stageRemovalRange(2, 2);
    r.stageRemovalRange(4, 4);
    const int32_t snap = r.captureRemovalSnapshot();
    CHECK(snap >= 0);
    CHECK(r.removeNotesFromRangeArray() == 2);
    CHECK(dump(r).size() == 4);

    // Undo: every note must return to its own id.
    CHECK(r.replayRemovalSnapshot(snap) == 2);
    const std::vector<Rec> after = dump(r);
    CHECK(same(before, after));
    CHECK(r.getAddedRangeCount() == 2);
    CHECK(r.getAddedRangeLo(0) == 2 && r.getAddedRangeHi(0) == 2);
    CHECK(r.getAddedRangeLo(1) == 4 && r.getAddedRangeHi(1) == 4);

    // Single-note exact re-insert (the replace / single delete path).
    r.removeNote(3);
    CHECK(r.getLength() == 5);
    CHECK(r.insertNoteAtId(3, before[3].pos, before[3].dur,
        (uint32_t)before[3].idx, (uint32_t)before[3].type, (uint32_t)before[3].lane) == 3);
    CHECK(same(before, dump(r)));

    // Replacing a note in place keeps the id of the note it replaced.
    r.removeNote(1);
    CHECK(r.insertNoteAtId(1, before[1].pos, 0.25, 2, 3, 1) == 1);
    std::vector<Rec> rep = dump(r);
    CHECK(rep.size() == 6);
    CHECK(rep[1].dur == 0.25 && rep[1].idx == 2 && rep[1].type == 3 && rep[1].lane == 1);

    // Undo of the replace: same slot, original fields.
    r.removeNote(1);
    CHECK(r.insertNoteAtId(1, before[1].pos, before[1].dur,
        (uint32_t)before[1].idx, (uint32_t)before[1].type, (uint32_t)before[1].lane) == 1);
    CHECK(same(before, dump(r)));

    // Proof that the test can fail: the OLD replay (stage the same notes and
    // commit a position-insert addNotes) appends them after the ties.
    {
        ChartFileReader o;
        for (int i = 0; i < 6; ++i)
            o.addNote(pos[i], i == 5 ? 0.5 : 0.0, (uint32_t)(i % 4), 1, (uint32_t)(i % 4));
        o.clearStaged();
        o.stageRemovalRange(2, 2);
        o.stageRemovalRange(4, 4);
        o.removeNotesFromRangeArray();
        o.clearStaged();
        for (int i : { 2, 4 })
            o.stageNote(before[i].pos, before[i].dur, (uint32_t)before[i].idx, (uint32_t)before[i].type, (uint32_t)before[i].lane);
        o.addNotes();
        CHECK(!same(before, dump(o)));   // the old path really shifts the order
    }

    // An undo/redo insert must keep an OPEN shard's judge/hit bits aligned
    // with its notes: a plain add() shifts them, so the exact-id insert has
    // to shift them too (a closed shard re-inits them on the next open).
    {
        ChartFileReader j;
        j.addNote(1.0, 0.0, 0, 1, 0);   // id 0
        j.addNote(1.5, 0.0, 0, 1, 0);   // id 1
        j.addNote(2.0, 0.0, 0, 1, 0);   // id 2
        j.setJudgement(1, true);
        CHECK(j.getJudgement(1));

        // Undo of a delete of id 0: remove it, then put it back on id 0.
        j.removeNote(0);
        CHECK(j.getLength() == 2);
        CHECK(j.getJudgement(0));   // the judged note slid down with the id
        CHECK(j.insertNoteAtId(0, 1.0, 0.0, 0, 1, 0) == 0);
        CHECK(j.getLength() == 3);
        // The judged note is on id 1 again, and id 2 is a fresh un-judged bit.
        CHECK(!j.getJudgement(0) && j.getJudgement(1) && !j.getJudgement(2));
    }

    printf("%s\n", failures ? "FAILED" : "ok");
    return failures ? 1 : 0;
}
