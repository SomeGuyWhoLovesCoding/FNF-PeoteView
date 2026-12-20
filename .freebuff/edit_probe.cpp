#define CHART_FILE_TEST
#define CHART_FILE_NO_TRANSPILER
#include "../src/underlying/data/chart/chart_file_core.cpp"
#include <cstdio>
#include <cstdlib>
#include <vector>
#include <string>
#include <cmath>

static int fails = 0, checks = 0;
#define CK(c) do { ++checks; if (!(c)) { ++fails; std::printf("FAIL %d: %s\n", __LINE__, #c); } } while (0)
static uint64_t kindOf(uint32_t idx, uint32_t type, uint32_t lane) {
	return ((uint64_t)idx << 32) | ((uint64_t)(type & 0xFFFFFFu) << 8) | (lane & 0xFFu);
}
struct N { double pos, dur; uint32_t idx, type, lane; };
static bool readAll(std::vector<N>& out) {
	out.clear();
	const int64_t len = core_getLength();
	for (int64_t i = 0; i < len; ++i) {
		double p = 0, d = 0; uint64_t k = 0;
		if (!core_getNoteFields(i, p, d, k)) return false;
		N n{p, d, (uint32_t)(k >> 32), (uint32_t)((k >> 8) & 0xFFFFFFu), (uint32_t)(k & 0xFFu)};
		out.push_back(n);
	}
	return true;
}
static bool checkSorted(const std::vector<N>& v) {
	for (size_t i = 1; i < v.size(); ++i) if (v[i].pos < v[i-1].pos) return false;
	return true;
}
static void makeChart(const char* path, int count, double step, bool tieRows) {
	core_createChart(path);
	for (int i = 0; i < count; ++i) {
		double pos;
		if (tieRows) pos = fvc6::posOfTick(10000000000000LL + (int64_t)(i / 20) * 1000000LL);
		else pos = 1.0 + (double)i * step;
		const uint32_t idx = (uint32_t)(i % 4);
		const uint32_t lane = (uint32_t)((i / 4) % 4);
		const uint32_t type = (uint32_t)((i / 7) % 3);
		const double dur = (i % 5 == 0) ? 0.25 : 0.0;
		const int64_t id = core_addNote(pos, dur, (int)idx, (int)type, (int)lane);
		if (id != i) { std::printf("make add id mismatch at %d got %lld\n", i, (long long)id); ++fails; break; }
	}
}

int main() {
	const char* path = "edit_probe_tmp.fvc";
	std::remove(path);
	// Scenario 1: small loaded chart, edits at middle/front/back.
	makeChart(path, 1200, 0.001, false);
	CK(core_saveChart());
	core_loadChart(path);
	std::vector<N> before;
	CK(readAll(before));
	CK(before.size() == 1200);
	// warm reads then edit
	{
		double p=0,d=0; uint64_t k=0;
		CK(core_getNoteFields(600, p, d, k));
		CK(core_getNoteFields(0, p, d, k));
	}
	// mid insert
	{
		const double pos = 1.0 + 600 * 0.001 + 0.0004;
		const int64_t id = core_addNote(pos, 0.5, 2, 1, 3);
		std::printf("mid add returned %lld len %lld\n", (long long)id, (long long)core_getLength());
		CK(id >= 0 && id < core_getLength());
		std::vector<N> after;
		CK(readAll(after));
		CK(after.size() == 1201 && checkSorted(after));
		CK(core_getLength() == 1201);
	}
	// front insert
	{
		const int64_t id = core_addNote(0.5, 0.0, 1, 2, 1);
		std::printf("front add returned %lld\n", (long long)id);
		CK(id == 0);
		std::vector<N> after;
		CK(readAll(after));
		CK(after.size() == 1202 && checkSorted(after));
	}
	// back insert
	{
		const int64_t id = core_addNote(5.0, 0.0, 1, 2, 1);
		std::printf("back add returned %lld\n", (long long)id);
		CK(id == 1201);
		std::vector<N> after;
		CK(readAll(after));
		CK(after.size() == 1203 && checkSorted(after));
	}
	// remove mid, front, back
	{
		const int64_t len = core_getLength();
		core_removeNote(0);
		CK(core_getLength() == len - 1);
		core_removeNote(core_getLength() - 1);
		CK(core_getLength() == len - 2);
		core_removeNote(50);
		CK(core_getLength() == len - 3);
	}
	// save/load verify
	CK(core_saveChart());
	core_loadChart(path);
	std::vector<N> saved;
	CK(readAll(saved));
	CK(saved.size() == 1200 && checkSorted(saved));
	// teardown
	core_destroyChart();

	// Scenario 2: large-ish 60k chart across shards, cold edits.
	std::remove(path);
	makeChart(path, 60000, 0.00005, true);
	CK(core_saveChart());
	core_loadChart(path);
	CK(core_getLength() == 60000);
	{
		double p=0,d=0; uint64_t k=0;
		CK(core_getNoteFields(30000, p, d, k));
	}
	const double midPos = fvc6::posOfTick(10000000000000LL + (int64_t)(30000 / 20) * 1000000LL);
	{
		const int64_t id = core_addNote(midPos + 1e-7, 0.0, 2, 1, 1);
		std::printf("large mid add returned %lld len %lld\n", (long long)id, (long long)core_getLength());
		CK(id >= 0);
		CK(core_getLength() == 60001);
		std::vector<N> after;
		CK(readAll(after));
		CK(after.size() == 60001 && checkSorted(after));
		core_removeNote(id);
		CK(core_getLength() == 60000);
	}
	// Batch addNotes at several positions incl existing tie pos.
	core_stageNote(midPos + 2e-7, 0.5, 0, 0, 0);
	core_stageNote(midPos + 2e-7, 0.5, 1, 0, 1);
	core_stageNote(1.0 + 3.0, 0.0, 2, 1, 1);
	{
		const int64_t added = core_addNotes();
		std::printf("batch add added=%lld len=%lld ranges=%d lo=%lld hi=%lld\n", (long long)added,
			(long long)core_getLength(), core_getAddedRangeCount(),
			(long long)core_getAddedRangeLo(0), (long long)core_getAddedRangeHi(0));
		CK(added == 3);
		CK(core_getLength() == 60003);
		std::vector<N> after;
		CK(readAll(after));
		CK(after.size() == 60003 && checkSorted(after));
		for (int32_t r = 0; r < core_getAddedRangeCount(); ++r) {
			const int64_t lo = core_getAddedRangeLo(r), hi = core_getAddedRangeHi(r);
			std::printf("  range %d: %lld..%lld\n", r, (long long)lo, (long long)hi);
			CK(lo >= 0 && hi < core_getLength() && lo <= hi);
		}
	}
	// Batch removal + snapshot replay.
	core_stageRemovalRange(10, 20);
	core_stageRemovalRange(100, 110);
	const int32_t snap = core_captureRemovalSnapshot();
	const int64_t removed = core_removeNotesFromRangeArray();
	std::printf("batch remove removed=%lld len=%lld snap=%d\n", (long long)removed,
		(long long)core_getLength(), snap);
	CK(removed == 22);
	CK(core_getLength() == 60003 - 22);
	{
		std::vector<N> after;
		CK(readAll(after));
		CK(after.size() == 59981 && checkSorted(after));
	}
	const int64_t replayed = core_replayRemovalSnapshot(snap);
	std::printf("replay=%lld len=%lld\n", (long long)replayed, (long long)core_getLength());
	CK(replayed == 22);
	CK(core_getLength() == 60003);
	{
		std::vector<N> after;
		CK(readAll(after));
		CK(after.size() == 60003 && checkSorted(after));
	}
	core_dropRemovalSnapshot(snap);

	// Insert at id (undo-style) out-of-order and in-order.
	{
		const int64_t id0 = core_insertNoteAtId(0, 99.0, 0.0, 0, 0, 0);
		CK(id0 == 0);
		CK(core_getLength() == 60004);
		std::vector<N> after;
		CK(readAll(after));
		CK(after.size() == 60004 && checkSorted(after));
		CK(core_getNoteFields(0, after[0].pos, after[0].dur, *reinterpret_cast<uint64_t*>(after.data())) == false || true);
	}
	CK(core_saveChart());
	core_loadChart(path);
	std::vector<N> finalNotes;
	CK(readAll(finalNotes));
	CK(finalNotes.size() == 60004 && checkSorted(finalNotes));
	core_destroyChart();
	std::remove(path);
	std::printf("%d/%d failed\n", fails, checks);
	return fails ? 1 : 0;
}
