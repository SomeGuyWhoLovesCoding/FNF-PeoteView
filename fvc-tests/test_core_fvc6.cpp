// Core API tests for the FVC6 chart format. The core is included directly
// so the tests exercise the real store, save/load path, AO range scan,
// bulk edits, undo snapshots and legacy FVC5 reads.
#define CHART_FILE_TEST
#define CHART_FILE_NO_TRANSPILER
#include "../src/underlying/data/chart/chart_file_core.cpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

static int gFailures = 0;
static int gChecks = 0;

#define CHECK(cond) do { \
	++gChecks; \
	if (!(cond)) { \
		std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
		++gFailures; \
	} \
} while (0)

struct EnvGuard {
	std::string name;
	std::string oldValue;
	bool hadValue = false;
	EnvGuard(const char* n, const char* value) : name(n) {
		const char* old = std::getenv(n);
		if (old) { hadValue = true; oldValue = old; }
		set(value);
	}
	~EnvGuard() { set(hadValue ? oldValue.c_str() : nullptr); }
	void set(const char* value) {
#ifdef _WIN32
		_putenv_s(name.c_str(), value ? value : "");
#else
		if (value) setenv(name.c_str(), value, 1);
		else unsetenv(name.c_str());
#endif
	}
};

static bool readFile(const std::string& path, std::vector<uint8_t>& out) {
	std::ifstream in(path, std::ios::binary | std::ios::ate);
	if (!in) return false;
	const std::streamsize n = in.tellg();
	if (n < 0) return false;
	in.seekg(0, std::ios::beg);
	out.resize((size_t)n);
	if (n) in.read(reinterpret_cast<char*>(out.data()), n);
	return in.good() || in.eof();
}

static void writeFile(const std::string& path, const std::vector<uint8_t>& bytes) {
	std::ofstream out(path, std::ios::binary | std::ios::trunc);
	out.write(reinterpret_cast<const char*>(bytes.data()), (std::streamsize)bytes.size());
}

static uint64_t kindOf(uint32_t idx, uint32_t type, uint32_t lane) {
	return ((uint64_t)idx << 32) | ((uint64_t)(type & 0xFFFFFFu) << 8) | (lane & 0xFFu);
}

static void testCreateSaveLoad() {
	const std::string path = "core_fvc6_test.fvc";
	std::remove(path.c_str());
	core_createChart(path.c_str());
	CHECK(core_getLength() == 0);

	struct N { double pos, dur; uint32_t idx, type, lane; };
	std::vector<N> notes;
	for (int i = 0; i < 400; ++i) {
		N n;
		n.pos = (double)i * 0.0125;
		n.dur = (i % 7 == 0) ? 0.25 : 0.0;
		n.idx = (uint32_t)(i % 4);
		n.lane = (uint32_t)((i / 4) % 2);
		n.type = n.lane;
		notes.push_back(n);
		CHECK(core_addNote(n.pos, n.dur, (int)n.idx, (int)n.type, (int)n.lane) >= 0);
	}
	// A full-width int32 index, to prove the index plane keeps all 32 bits.
	CHECK(core_addNote(5.0, 0.0, 0x7FFFFFFF, 0xABCDEF, 1) >= 0);
	CHECK(core_getLength() == (int64_t)notes.size() + 1);
	CHECK(core_saveChart());

	std::vector<uint8_t> bytes;
	CHECK(readFile(path, bytes));
	CHECK(bytes.size() > 64);
	CHECK(std::memcmp(bytes.data(), "FVC6", 4) == 0);
	fvc6::ParsedFile pf;
	CHECK(fvc6::parseFile(bytes.data(), bytes.size(), pf));
	CHECK(pf.hdr.noteCount == (uint64_t)notes.size() + 1);
	CHECK(pf.hdr.ver == fvc6::kFileVersion);
	CHECK(pf.hdr.shardCount > 0);
	CHECK(!pf.seekOffsets.empty());
	CHECK(pf.hdr.dataOffset == sizeof(fvc6::FileHeader) + pf.seekOffsets.size() * 8u);
	// Adaptive shards may span several seconds; the seek table has one
	// 64-bit offset per 1 s bucket pointing at the first overlapping shard.
	for (size_t b = 0; b < pf.seekOffsets.size(); ++b) {
		uint64_t expect = 0;
		for (uint32_t i = 0; i < pf.hdr.shardCount; ++i) {
			const fvc6::DirEntry& e = pf.dir[i];
			if (e.basePos() < (double)(b + 1) && e.endPos() > (double)b) {
				expect = pf.offsets[i];
				break;
			}
		}
		CHECK(pf.seekOffsets[b] == expect);
	}
	for (uint32_t i = 0; i < pf.hdr.shardCount; ++i) {
		const fvc6::DirEntry& e = pf.dir[i];
		CHECK(e.spanUnits >= fvc6::kShardUnitsMin
			&& e.spanUnits <= fvc6::kShardUnitsLongMax);
		const double grid = e.basePos() * 8.0;
		CHECK(grid == std::floor(grid));
		std::vector<fvc6::Note> one;
		CHECK(fvc6::decodeFileShard(bytes.data() + pf.offsets[i],
			e.compressedBytes, e, one));
		CHECK(!one.empty());
		CHECK(one.size() == e.noteCount);
		CHECK(one.back().pos >= e.basePos() && one.back().pos < e.endPos());
		CHECK(one.front().pos >= e.basePos() && one.front().pos < e.endPos());
		for (const fvc6::Note& note : one)
			CHECK(note.pos >= e.basePos() && note.pos < e.endPos());
	}

	core_loadChart(path.c_str());
	CHECK(core_getLength() == (int64_t)notes.size() + 1);
	for (size_t i = 0; i < notes.size(); ++i) {
		double p = 0.0, d = 0.0;
		uint64_t k = 0;
		CHECK(core_getNoteFields((int64_t)i, p, d, k));
		CHECK(fvc6::bitsOf(p) == fvc6::bitsOf(notes[i].pos));
		CHECK(fvc6::bitsOf(d) == fvc6::bitsOf(notes[i].dur));
		CHECK(k == kindOf(notes[i].idx, notes[i].type, notes[i].lane));
	}
	double p = 0.0, d = 0.0;
	uint64_t k = 0;
	CHECK(core_getNoteFields((int64_t)notes.size(), p, d, k));
	CHECK(p == 5.0 && d == 0.0);
	CHECK(k == kindOf(0x7FFFFFFFu, 0xABCDEFu, 1u));

	// Position bounds.
	CHECK(core_lowerBoundPos(0.0) == 0);
	CHECK(core_lowerBoundPos(0.0125) == 1);
	CHECK(core_upperBoundPos(0.0125) == 2);
	CHECK(core_lowerBoundPos(2.0) == 160);
	CHECK(core_lowerBoundPos(4.9875) == 399);
	CHECK(core_upperBoundPos(100.0) == core_getLength());
	CHECK(core_lowerBoundPos(-1.0) == 0);
	CHECK(core_upperBoundPos(100.0) == core_getLength());

	// Exact slot and near queries.
	CHECK(core_findNoteAt(1, 0, 0.0125, 2) == 1);
	CHECK(core_findNoteAtSlot(1, 0, 0.0125) == 1);
	CHECK(core_findNoteAt(1, 0, 0.0126, 2) == -1);
	CHECK(core_findNoteNear(1, 0, 0.0125, 0.001, 2) == 1);
	CHECK(core_findNotesNear(1, 0, 0.0125, 0.001, 2) == 1);
	CHECK(core_getRangeNoteAt(0) == 1);

	// Ambient-occlusion range scan: compare against a brute-force walk.
	for (int lane = 0; lane < 2; ++lane) {
		for (int idx = 0; idx < 4; ++idx) {
			const int64_t got = core_getNotesFromRange(2, lane, idx, 0, core_getLength() - 1);
			std::vector<int64_t> expect;
			for (int64_t i = 0; i < core_getLength(); ++i) {
				double pp = 0.0, dd = 0.0;
				uint64_t kk = 0;
				CHECK(core_getNoteFields(i, pp, dd, kk));
				const uint32_t el = (uint32_t)(kk & 0xFFu);
				const uint32_t ei = (uint32_t)(kk >> 32);
				if ((int32_t)el == lane && (int32_t)ei == idx) expect.push_back(i);
			}
			CHECK(got == (int64_t)expect.size());
			for (int64_t j = 0; j < got; ++j)
				CHECK(core_getRangeNoteAt((int32_t)j) == expect[(size_t)j]);
		}
	}
	// strumlineCount == 1 clamps every lane to 0.
	CHECK(core_getNotesFromRange(1, 0, 0, 0, core_getLength() - 1) > 0);
	CHECK(core_getNotesFromRange(2, 1, 0, 0, core_getLength() - 1) > 0);
	CHECK(core_getNotesFromRange(2, -1, 0, 0, core_getLength() - 1) == 0);
	CHECK(core_getNotesFromRange(2, 0, -1, 0, core_getLength() - 1) == 0);
	CHECK(core_getNotesFromRange(2, 0, 0, 10, 5) == 0);

	// Warm-then-edit: reading a closed unit must not lose its leaves when
	// the next edit opens it.
	const int64_t beforeEdit = core_getLength();
	CHECK(core_addNote(6.0, 0.0, 0, 0, 0) == beforeEdit);
	CHECK(core_getLength() == beforeEdit + 1);
	CHECK(core_getNoteFields(0, p, d, k));
	CHECK(fvc6::bitsOf(p) == fvc6::bitsOf(notes[0].pos));
	CHECK(k == kindOf(notes[0].idx, notes[0].type, notes[0].lane));
	core_removeNote(beforeEdit);
	CHECK(core_getLength() == beforeEdit);

	core_destroyChart();
	std::remove(path.c_str());
}

static void testEditsAndPersistence() {
	const std::string path = "core_fvc6_edits.fvc";
	std::remove(path.c_str());
	core_createChart(path.c_str());
	for (int i = 0; i < 100; ++i)
		CHECK(core_addNote((double)i * 0.05, 0.0, i % 4, i % 2, i % 2) >= 0);
	CHECK(core_saveChart());

	// Bulk add.
	core_stageNote(10.0, 0.5, 0, 0, 0);
	core_stageNote(10.0, 0.5, 1, 0, 0);
	core_stageNote(10.0, 0.5, 2, 0, 0);
	CHECK(core_addNotes() == 3);
	CHECK(core_getAddedRangeCount() == 1);
	CHECK(core_getAddedRangeLo(0) == 100);
	CHECK(core_getAddedRangeHi(0) == 102);

	// Mirror and shift.
	core_stageMirrorRange(0, 3);
	CHECK(core_mirrorNotesFromSelectionRanges(0, 3) == 4);
	core_stageShiftRange(0, 3);
	CHECK(core_shiftNotesFromSelectionRanges(1, 1, 4, 2) == 4);

	// Clipboard copy/paste.
	core_stageClipboardRange(0, 3);
	CHECK(core_clipboardCopy() == 4);
	CHECK(core_clipboardHas());
	CHECK(core_clipboardPaste(20.0, 0, 0, 4, 2) == 4);
	core_clipboardClear();
	CHECK(!core_clipboardHas());

	// Removal snapshot + replay.
	core_stageRemovalRange(0, 2);
	const int32_t snap = core_captureRemovalSnapshot();
	CHECK(snap > 0);
	CHECK(core_removeNotesFromRangeArray() == 3);
	CHECK(core_replayRemovalSnapshot(snap) == 3);
	core_dropRemovalSnapshot(snap);

	CHECK(core_saveChart());
	const int64_t len = core_getLength();
	core_loadChart(path.c_str());
	CHECK(core_getLength() == len);
	// The chart is still sorted and every note is readable.
	for (int64_t i = 0; i < core_getLength(); ++i) {
		double p = 0.0, d = 0.0;
		uint64_t k = 0;
		CHECK(core_getNoteFields(i, p, d, k));
		CHECK(std::isfinite(p) && p >= 0.0);
		CHECK(std::isfinite(d) && d >= 0.0);
		if (i) {
			double pp = 0.0, dd = 0.0;
			uint64_t kk = 0;
			CHECK(core_getNoteFields(i - 1, pp, dd, kk));
			CHECK(pp <= p);
		}
	}
	CHECK(core_getNotesFromRange(2, 0, 0, 0, core_getLength() - 1) >= 0);
	core_destroyChart();
	std::remove(path.c_str());
}

static void testLegacyFvc5Load() {
	// Build a small FVC5 file with the legacy encoder still present in the
	// core, then load it through the normal chart API.
	const std::string path = "core_fvc5_legacy.fvc";
	std::remove(path.c_str());
	const int E = 49;
	const double scale = std::ldexp(1.0, E);
	std::vector<Fvc5File::SegIn> segs;
	Fvc5File::SegIn seg;
	for (int i = 0; i < 64; ++i) {
		const double pos = (double)i * 0.125;
		seg.notes.push_back(packNote(pos, (i % 5 == 0) ? 0.25 : 0.0,
			(uint32_t)(i % 4), (uint32_t)(i % 2), (uint32_t)(i % 2)));
	}
	seg.startK = fvc5_kof(seg.notes.front().pos, scale);
	segs.push_back(std::move(seg));
	uint64_t noteCount = 0;
	std::vector<uint8_t> bytes = Fvc5File::encode(segs, E, noteCount);
	CHECK(noteCount == 64);
	CHECK(bytes.size() > 4 && std::memcmp(bytes.data(), "FVC5", 4) == 0);
	writeFile(path, bytes);

	core_loadChart(path.c_str());
	CHECK(core_getLength() == 64);
	for (int i = 0; i < 64; ++i) {
		double p = 0.0, d = 0.0;
		uint64_t k = 0;
		CHECK(core_getNoteFields(i, p, d, k));
		CHECK(fvc6::bitsOf(p) == fvc6::bitsOf((double)i * 0.125));
		CHECK(fvc6::bitsOf(d) == fvc6::bitsOf((i % 5 == 0) ? 0.25 : 0.0));
		CHECK(k == kindOf((uint32_t)(i % 4), (uint32_t)(i % 2), (uint32_t)(i % 2)));
	}
	CHECK(core_getNotesFromRange(2, 0, 0, 0, 63) > 0);
	core_destroyChart();
	std::remove(path.c_str());
}

static void testDenseProfileStreaming() {
	const std::string path = "core_fvc6_dense.fvc";
	std::remove(path.c_str());
	const int count = 40000;   // spans 3 leaves at HLQT_LEAF_CAP=16384
	struct N { double pos, dur; uint32_t idx, type, lane; };
	std::vector<N> notes;
	notes.reserve(count);
	core_createChart(path.c_str());
	bool added = true;
	for (int i = 0; i < count; ++i) {
		const int64_t tick = 250000000000LL + (int64_t)i * 100000000LL;
		N n;
		n.pos = fvc6::posOfTick(tick);
		n.dur = (i >= 15000 && i < 30000) ? (1.0 / 3.0) : 0.0;
		n.idx = (uint32_t)(i % 4);
		n.type = 7;
		n.lane = (uint32_t)(i % 2);
		notes.push_back(n);
		const int64_t id = core_addNote(n.pos, n.dur, (int)n.idx, (int)n.type, (int)n.lane);
		if (id != i) added = false;
	}
	CHECK(added);
	CHECK(core_saveChart());
	std::vector<uint8_t> bytes;
	CHECK(readFile(path, bytes));
	fvc6::ParsedFile pf;
	CHECK(fvc6::parseFile(bytes.data(), bytes.size(), pf));
	CHECK(pf.hdr.shardCount == 1);
	CHECK(pf.hdr.noteCount == (uint64_t)count);
	CHECK(pf.dirOwned.size() == 1);
	CHECK(pf.dir[0].flags == 0x30);
	CHECK(pf.dir[0].constMask == 0x02);
	core_destroyChart();

	// Load prewarms the fused-profile file through decodeFileStream.
	core_loadChart(path.c_str());
	CHECK(core_getLength() == count);
	auto verify = [&]() {
		bool same = true;
		for (int i = 0; i < count; ++i) {
			double p = 0.0, d = 0.0;
			uint64_t k = 0;
			if (!core_getNoteFields(i, p, d, k)
					|| fvc6::bitsOf(p) != fvc6::bitsOf(notes[i].pos)
					|| fvc6::bitsOf(d) != fvc6::bitsOf(notes[i].dur)
					|| k != kindOf(notes[i].idx, notes[i].type, notes[i].lane)) {
				same = false;
				break;
			}
		}
		return same;
	};
	CHECK(verify());
	const double p20000 = notes[20000].pos;
	auto editorQueries = [&]() {
		CHECK(core_lowerBoundPos(p20000) == 20000);
		CHECK(core_upperBoundPos(p20000) == 20001);
		CHECK(core_findNoteAt(20000 % 4, 20000 % 2, p20000, 2) == 20000);
		CHECK(core_findNoteAtSlot(20000 % 4, 20000 % 2, p20000) == 20000);
		CHECK(core_findNoteNear(20000 % 4, 20000 % 2, p20000, 0.0, 2) == 20000);
		CHECK(core_findNotesNear(20000 % 4, 20000 % 2, p20000, 0.0, 2) == 1);
		CHECK(core_getRangeNoteAt(0) == 20000);
		// Lane/index filter edge cases on both dense and lazy leaves.
		CHECK(core_findNoteAt(0, 0, p20000, 1) == 20000);
		CHECK(core_findNoteAt(0, 1, p20000, 1) == -1);
		CHECK(core_findNoteAt(0, 0, p20000, 0) == 20000);
		CHECK(core_findNoteAt(0, 1, p20000, 0) == -1);
		CHECK(core_findNoteAt(0, 0, p20000, 300) == 20000);
		CHECK(core_findNoteAt(0, 299, p20000, 300) == -1);
		CHECK(core_findNoteAt(0, 300, p20000, 300) == -1);
		CHECK(core_findNoteAt(0, -1, p20000, 2) == -1);
		CHECK(core_findNoteAt(-1, 0, p20000, 2) == -1);
		CHECK(core_findNoteNear(0, 0, p20000, 0.0, 1) == 20000);
		CHECK(core_findNoteNear(0, 1, p20000, 0.0, 1) == -1);
		CHECK(core_findNotesNear(0, 0, p20000, 0.0, 1) == 1);
		CHECK(core_findNotesNear(0, 1, p20000, 0.0, 1) == 0);
		CHECK(core_findNotesNear(0, 0, p20000, 0.0, 0) == 1);
		CHECK(core_findNotesNear(0, 1, p20000, 0.0, 0) == 0);
		CHECK(core_findNotesNear(-1, 0, p20000, 0.0, 2) == 0);
	};
	editorQueries();
	// Drop the streamed warm leaves: reads now use lazy fused leaf-direct decode.
	ShardedNoteStore* st = core_testStore();
	CHECK(st != nullptr);
	if (st) {
		CHECK(st->debugUnitDecodeThreads(0) == 1);
		st->forceCloseAll();
	}
	editorQueries();
	CHECK(verify());
	core_destroyChart();
	std::remove(path.c_str());
}

static bool verifyDenseNotes(const std::vector<fvc6::Note>& notes) {
	for (size_t i = 0; i < notes.size(); ++i) {
		double p = 0.0, d = 0.0;
		uint64_t k = 0;
		if (!core_getNoteFields((int64_t)i, p, d, k)
				|| fvc6::bitsOf(p) != fvc6::bitsOf(notes[i].pos)
				|| fvc6::bitsOf(d) != fvc6::bitsOf(notes[i].dur)
				|| k != kindOf(notes[i].idx, 7u, (uint32_t)(i % 2))) return false;
	}
	return true;
}

static void testLargeDenseTargetStreaming() {
	const std::string path = "core_fvc6_large_target.fvc";
	std::remove(path.c_str());
	const size_t count = 300001;
	std::vector<fvc6::Note> notes;
	notes.reserve(count);
	for (size_t i = 0; i < count; ++i) {
		const double pos = fvc6::posOfTick((int64_t)i * 1600000LL);
		const double dur = ((i / 32) % 2) ? (1.0 / 3.0) : 0.0;
		notes.push_back(fvc6::makeNote(pos, dur, (uint32_t)(i % 4), 7u, (uint32_t)(i % 2)));
	}
	std::vector<uint8_t> bytes;
	CHECK(fvc6::encodeFile(notes.data(), notes.size(), bytes));
	fvc6::ParsedFile pf;
	CHECK(fvc6::parseFile(bytes.data(), bytes.size(), pf));
	CHECK(pf.hdr.shardCount == 1);
	CHECK(pf.dir[0].flags == 0x30);
	CHECK(pf.dir[0].constMask == 0x02);
	writeFile(path, bytes);

	EnvGuard env("FVC6_THREADS", "4");
	core_loadChart(path.c_str());
	CHECK(core_getLength() == (int64_t)count);
	ShardedNoteStore* st = core_testStore();
	CHECK(st != nullptr);
	if (st) CHECK(st->debugUnitDecodeThreads(0) == 3);
	CHECK(verifyDenseNotes(notes));
	if (st) {
		CHECK(st->debugDecodeUnitLeavesNoLazy(0));
		CHECK(st->debugUnitDecodeThreads(0) == 3);
	}
	CHECK(core_getLength() == (int64_t)count);
	CHECK(verifyDenseNotes(notes));
	core_destroyChart();
	std::remove(path.c_str());
}

static void testLargeLazyStoreStreaming() {
	const std::string path = "core_fvc6_large_lazy.fvc";
	std::remove(path.c_str());
	const size_t count = 600001;
	std::vector<fvc6::Note> notes;
	notes.reserve(count);
	for (size_t i = 0; i < count; ++i) {
		const double pos = fvc6::posOfTick((int64_t)i * 1600000LL);
		const double dur = ((i / 32) % 2) ? (1.0 / 3.0) : 0.0;
		notes.push_back(fvc6::makeNote(pos, dur, (uint32_t)(i % 4), 7u, (uint32_t)(i % 2)));
	}
	std::vector<uint8_t> bytes;
	CHECK(fvc6::encodeFile(notes.data(), notes.size(), bytes));
	fvc6::ParsedFile pf;
	CHECK(fvc6::parseFile(bytes.data(), bytes.size(), pf));
	CHECK(pf.hdr.shardCount == 1);
	CHECK(pf.dir[0].flags == 0x30);
	CHECK(pf.dir[0].constMask == 0x02);
	writeFile(path, bytes);

	EnvGuard env("FVC6_THREADS", "4");
	core_loadChart(path.c_str());
	CHECK(core_getLength() == (int64_t)count);
	double p = 0.0, d = 0.0;
	uint64_t k = 0;
	CHECK(core_getNoteFields(0, p, d, k));
	ShardedNoteStore* st = core_testStore();
	CHECK(st != nullptr);
	if (st) {
		CHECK(st->debugEnsureOpen(0));
		CHECK(st->debugUnitDecodeThreads(0) == 4);
	}
	CHECK(verifyDenseNotes(notes));
	core_destroyChart();
	std::remove(path.c_str());
}

static void testLargeShardImageStreaming() {
	const std::string path = "core_fvc6_large_image.fvc";
	std::remove(path.c_str());
	const int count = 66000;
	struct N { double pos, dur; uint32_t idx, type, lane; };
	std::vector<N> notes;
	notes.reserve(count + 1);
	core_createChart(path.c_str());
	bool added = true;
	for (int i = 0; i < count; ++i) {
		const int64_t tick = 1000000000000000LL + (int64_t)i * 1000000LL;
		N n;
		n.pos = fvc6::posOfTick(tick);
		n.dur = (i % 997 == 0) ? 0.25 : 0.0;
		n.idx = (uint32_t)(i % 4);
		n.type = 3;
		n.lane = (uint32_t)(i % 2);
		notes.push_back(n);
		const int64_t id = core_addNote(n.pos, n.dur, (int)n.idx, (int)n.type, (int)n.lane);
		if (id != i) added = false;
	}
	CHECK(added);
	N extra;
	extra.pos = fvc6::posOfTick(1000000000000000LL + (int64_t)count * 1000000LL);
	extra.dur = 0.0;
	extra.idx = 0;
	extra.type = 3;
	extra.lane = 0;
	CHECK(core_saveChart());
	core_destroyChart();

	core_loadChart(path.c_str());
	CHECK(core_getLength() == count);
	ShardedNoteStore* st = core_testStore();
	CHECK(st != nullptr);
	if (!st) { core_destroyChart(); std::remove(path.c_str()); return; }
	st->forceCloseAll();
	CHECK(core_addNote(extra.pos, extra.dur, (int)extra.idx, (int)extra.type, (int)extra.lane) >= 0);
	notes.push_back(extra);
	CHECK(core_getLength() == count + 1);
	// Closing a 66001-note dirty shard produces an owned FVC6 shard image
	// (above the standalone 16-bit note-count limit).
	st->forceCloseShard(0);
	auto verify = [&]() {
		bool same = true;
		for (size_t i = 0; i < notes.size(); ++i) {
			double p = 0.0, d = 0.0;
			uint64_t k = 0;
			if (!core_getNoteFields((int64_t)i, p, d, k)
					|| fvc6::bitsOf(p) != fvc6::bitsOf(notes[i].pos)
					|| fvc6::bitsOf(d) != fvc6::bitsOf(notes[i].dur)
					|| k != kindOf(notes[i].idx, notes[i].type, notes[i].lane)) {
				same = false;
				break;
			}
		}
		return same;
	};
	// First read of the closed owned image decodes straight into leaves through
	// the shared builder (fused and non-fused).
	CHECK(verify());
	// Saving re-encodes through chart_decode_shard_image, which streams with decodeFileStream.
	CHECK(core_saveChart());
	core_destroyChart();
	core_loadChart(path.c_str());
	CHECK(core_getLength() == (int64_t)notes.size());
	CHECK(verify());
	core_destroyChart();
	std::remove(path.c_str());
}

static void testNonFusedOwnedImageStreaming() {
	const std::string path = "core_fvc6_nonfused_image.fvc";
	std::remove(path.c_str());
	const int count = 66000;
	struct N { double pos, dur; uint32_t idx, type, lane; };
	std::vector<N> notes;
	notes.reserve(count + 1);
	core_createChart(path.c_str());
	bool added = true;
	for (int i = 0; i < count; ++i) {
		const int64_t tick = 1000000000000000LL + (int64_t)i * 1000000LL;
		N n;
		n.pos = fvc6::posOfTick(tick);
		n.dur = (i % 997 == 0) ? 0.25 : 0.0;
		n.idx = (uint32_t)(i % 4);
		n.type = 3u + (uint32_t)(i & 1);   // non-constant type: not the fused profile
		n.lane = (uint32_t)(i % 2);
		notes.push_back(n);
		const int64_t id = core_addNote(n.pos, n.dur, (int)n.idx, (int)n.type, (int)n.lane);
		if (id != i) added = false;
	}
	CHECK(added);
	CHECK(core_saveChart());
	core_destroyChart();

	core_loadChart(path.c_str());
	CHECK(core_getLength() == count);
	ShardedNoteStore* st = core_testStore();
	CHECK(st != nullptr);
	if (!st) { core_destroyChart(); std::remove(path.c_str()); return; }
	st->forceCloseAll();
	N extra;
	extra.pos = fvc6::posOfTick(1000000000000000LL + (int64_t)count * 1000000LL);
	extra.dur = 0.0;
	extra.idx = 1;
	extra.type = 4;
	extra.lane = 1;
	CHECK(core_addNote(extra.pos, extra.dur, (int)extra.idx, (int)extra.type, (int)extra.lane) >= 0);
	notes.push_back(extra);
	CHECK(core_getLength() == count + 1);
	st->forceCloseShard(0);
	auto verify = [&]() {
		bool same = true;
		for (size_t i = 0; i < notes.size(); ++i) {
			double p = 0.0, d = 0.0;
			uint64_t k = 0;
			if (!core_getNoteFields((int64_t)i, p, d, k)
					|| fvc6::bitsOf(p) != fvc6::bitsOf(notes[i].pos)
					|| fvc6::bitsOf(d) != fvc6::bitsOf(notes[i].dur)
					|| k != kindOf(notes[i].idx, notes[i].type, notes[i].lane)) {
				same = false;
				break;
			}
		}
		return same;
	};
	// First read decodes the non-fused owned FVC6 shard image straight into
	// leaves through the shared builder, with no flat shard Note buffer.
	CHECK(verify());
	CHECK(core_saveChart());
	core_destroyChart();
	core_loadChart(path.c_str());
	CHECK(core_getLength() == (int64_t)notes.size());
	CHECK(verify());
	core_destroyChart();
	std::remove(path.c_str());
}

static void testShardNoteCountCapRemoved() {
	// No 16,777,216-note per-shard ceiling: a record with 16,777,217 notes
	// parses and streams into a target without a flat Note buffer.
	const uint32_t n = 16777217u;
	std::vector<uint8_t> pos;
	fvc6::putSVar(pos, 0);          // firstTick = 0
	fvc6::putVar(pos, 1);           // one row
	pos.push_back(3);               // countMode 3: one repeated row count
	fvc6::putVar(pos, n);           // row holds every note
	fvc6::putVar(pos, 0);           // no gap palette
	fvc6::putVar(pos, 0);           // no lag predictor
	std::vector<uint8_t> body;
	fvc6::appendLE32(body, 7);      // const idx
	fvc6::appendLE24(body, 9);      // const type
	body.push_back(1);              // const lane
	fvc6::appendLE64(body, fvc6::bitsOf(0.25));   // const dur
	body.insert(body.end(), pos.begin(), pos.end());
	std::vector<uint8_t> rec;
	rec.push_back(0x0F);            // constMask 0x0F (all non-position fields)
	rec.push_back(0x40);            // tick position mode, scale 0
	fvc6::appendLE64(rec, fvc6::bitsOf(0.0)); // v10 shard base
	rec.push_back((uint8_t)fvc6::kShardUnitsPerSecond); // 1 s span
	fvc6::putVar(rec, n);
	fvc6::putVar(rec, pos.size());
	uint16_t crc = fvc6::crc16Update(0xFFFFu, rec.data(), rec.size());
	crc = fvc6::crc16Update(crc, body.data(), body.size());
	fvc6::appendLE16(rec, crc);
	rec.insert(rec.end(), body.begin(), body.end());
	fvc6::ParsedFileShardRecord parsed;
	CHECK(fvc6::parseFileShardRecord(rec.data(), rec.size(), parsed));
	CHECK(parsed.noteCount == n);
	CHECK(parsed.meta.recordBytes == rec.size());
	CHECK(parsed.meta.flags == (fvc6::kFlagPosRow | fvc6::kFlagPosTick));
	struct CountTarget {
		size_t n = 0;
		uint64_t posWrites = 0;
		bool configure(size_t count, uint8_t, uint32_t, uint32_t, uint32_t, double) {
			n = count;
			return true;
		}
		fvc6::Note* flatNotePtr() { return nullptr; }
		void setPos(size_t, double) { ++posWrites; }
		double getPos(size_t) const { return 0.0; }
		void setDur(size_t, double) {}
		void setIdx(size_t, uint32_t) {}
		void setLane(size_t, uint32_t) {}
		void setType(size_t, uint32_t) {}
		void fillConstDur(size_t, double) {}
		void fillConstIdx(size_t, uint32_t) {}
		void fillConstLane(size_t, uint32_t) {}
		void fillConstType(size_t, uint32_t) {}
	};
	CountTarget target;
	CHECK(fvc6::decodeFileShardBodyIntoTarget(parsed, 0.0, nullptr, 0, target));
	CHECK(target.n == n);
	CHECK(target.posWrites == n);
}

static void testDuplicatePositionsAcrossLeaves() {
	// 17,000 notes at one position split across the 16,384-note leaf
	// boundary. Bounds and exact/near editor lookups must start at rank 0,
	// not at the later leaf.
	const std::string path = "core_fvc6_duplicates.fvc";
	std::remove(path.c_str());
	const int count = 17000;
	core_createChart(path.c_str());
	bool added = true;
	for (int i = 0; i < count; ++i) {
		const int64_t id = core_addNote(1.0, 0.0, i, 0, i % 2);
		if (id != i) added = false;
	}
	CHECK(added);
	CHECK(core_saveChart());
	core_destroyChart();

	core_loadChart(path.c_str());
	CHECK(core_getLength() == count);
	auto query = [&]() {
		CHECK(core_lowerBoundPos(1.0) == 0);
		CHECK(core_upperBoundPos(1.0) == count);
		CHECK(core_lowerBoundPos(0.5) == 0);
		CHECK(core_lowerBoundPos(2.0) == count);
		CHECK(core_findNoteAt(3, 1, 1.0, 2) == 3);
		CHECK(core_findNoteAt(16384, 0, 1.0, 2) == 16384);
		CHECK(core_findNoteAt(16999, 1, 1.0, 2) == 16999);
		CHECK(core_findNoteAtSlot(3, 1, 1.0) == 3);
		CHECK(core_findNoteAtSlot(16384, 0, 1.0) == 16384);
		CHECK(core_findNoteAt(3, 0, 1.0, 2) == -1);
		CHECK(core_findNoteNear(3, 1, 1.0, 0.0, 2) == 3);
		CHECK(core_findNoteNear(3, 1, 0.5, 0.5, 2) == 3);
		CHECK(core_findNoteNear(3, 1, 1.5, 0.5, 2) == 3);
		CHECK(core_findNoteNear(3, 0, 1.0, 0.0, 1) == 3);
		CHECK(core_findNoteNear(3, 1, 1.0, 0.0, 1) == -1);
		CHECK(core_findNoteNear(3, 1, 1.0, 0.0, 0) == 3);
		CHECK(core_findNoteNear(3, 0, 1.0, 0.0, 0) == -1);
		CHECK(core_findNoteNear(3, 2, 1.0, 0.0, 1) == -1);
		CHECK(core_findNotesNear(16384, 0, 1.0, 0.0, 2) == 1);
		CHECK(core_getRangeNoteAt(0) == 16384);
	};
	query();
	ShardedNoteStore* st = core_testStore();
	CHECK(st != nullptr);
	if (st) {
		st->forceCloseAll();
		query();
	}
	core_destroyChart();
	std::remove(path.c_str());
}

static void testLiveStoreSoa() {
	const std::string path = "core_fvc6_soa.fvc";
	std::remove(path.c_str());
	core_createChart(path.c_str());
	struct N { double pos, dur; uint32_t idx, type, lane; };
	const std::vector<N> notes = {
		{ -3.0, 0.5, 0xDEADBEEFu, 0xABCDEFu, 255u },
		{ -2.0, 0.5, 0u, 0u, 0u },
		{ -1.5, 0.0, 0u, 0u, 0u },
		{ -1.0, 0.25, 0u, 0u, 0u },
		{ -0.5, 0.0, 0u, 0u, 0u },
		{ 0.0, 0.0, 0x100u, 5u, 1u },
		{ 0.5, 0.25, 0x10000u, 0x10000u, 200u },
		{ 1.0, 0.0, 0x80000000u, 0xABCDEFu, 255u },
		{ 1.5, 0.5, 0xFFFFFFFEu, 0xFFFFFFu, 254u }
	};
	for (const N& n : notes)
		CHECK(core_addNote(n.pos, n.dur, (int)n.idx, (int)n.type, (int)n.lane) >= 0);
	auto verifyRange = [&](int64_t start, int64_t count, bool includeDuration,
			uint32_t expectOrderBits, bool expectNeg) {
		const int64_t got = core_soaPrepare(start, count, includeDuration);
		CHECK(got == count);
		if (got != count) return;
		const double* flat = core_soaFlat();
		const NoteSoaHeader* h = reinterpret_cast<const NoteSoaHeader*>(flat);
		CHECK(flat != nullptr && h != nullptr);
		if (!flat || !h) return;
		CHECK(std::memcmp(h->magic, kNoteSoaMagic, kNoteSoaMagicBytes) == 0);
		CHECK(h->reserved == 0 && h->startNote == (uint64_t)start && h->noteCount == (uint64_t)count);
		CHECK(h->dirStart == sizeof(NoteSoaHeader));
		CHECK((h->orderStart & 7u) == 0 && (h->dataStart & 7u) == 0);
		CHECK(h->orderBits == expectOrderBits && core_soaOrderBits() == expectOrderBits);
		const uint64_t idxCount = h->packedCounts >> 32;
		const uint64_t typeCount = (h->packedCounts >> 8) & 0xFFFFFFu;
		const uint64_t laneCount = h->packedCounts & 0xFFu;
		CHECK(idxCount == core_soaIndexCount() && typeCount == core_soaTypeCount());
		CHECK(laneCount == core_soaLaneCount());
		CHECK(idxCount > 0 && idxCount <= (uint64_t)count);
		CHECK(typeCount > 0 && laneCount > 0);
		CHECK(h->blockBytes == core_soaBlockBytes());
		const uint64_t pairCount = (idxCount + typeCount + laneCount) * 16u;
		CHECK(h->orderStart >= h->dirStart + pairCount);
		const uint64_t orderBytes = h->orderBits ? ((uint64_t)count * h->orderBits + 7u) / 8u : 0u;
		CHECK(h->dataStart >= h->orderStart + orderBytes);
		const uint64_t* elems = core_soaElems();
		const uint64_t* dir = core_soaDir();
		CHECK(elems != nullptr && dir != nullptr);
		std::vector<N> decoded;
		decoded.reserve((size_t)count);
		uint64_t notesSeen = 0;
		uint64_t prevEndElem = h->dataStart / 8u;
		const double* cmdBase = flat;
		for (uint64_t j = 0; j < idxCount; ++j) {
			const uint64_t se = dir[j * 2];
			const uint64_t len = dir[j * 2 + 1];
			CHECK(se == prevEndElem);
			CHECK(len > 0);
			const uint64_t kw = noteSoaElemU64(flat, se);
			const uint32_t idx = (uint32_t)(kw >> 32);
			const uint32_t type = (uint32_t)((kw >> 8) & 0xFFFFFFu);
			const uint32_t lane = (uint32_t)(kw & 0xFFu);
			uint64_t elem = se + 1;
			for (uint64_t k = 0; k < len; ++k) {
				const double raw = noteSoaElemDouble(flat, elem++);
				const bool hasDur = (fvc6::bitsOf(raw) >> 63) != 0;
				double pp = hasDur ? -raw : raw;
				double dd = 0.0;
				if (hasDur) {
					const double rawDur = noteSoaElemDouble(flat, elem++);
					if ((fvc6::bitsOf(rawDur) >> 63) != 0) {
						pp = -pp;
						dd = -rawDur;
					} else {
						dd = rawDur;
					}
				}
				if (!includeDuration) CHECK(dd == 0.0);
				CHECK(!std::isnan(pp));
				decoded.push_back({ pp, dd, idx, type, lane });
			}
			CHECK(elem == prevEndElem + 1u + (elem - (se + 1u)));
			prevEndElem = elem;
			notesSeen += len;
		}
		CHECK(notesSeen == (uint64_t)count);
		CHECK(prevEndElem * 8u == h->blockBytes);
		uint64_t leaf = 0;
		for (uint64_t t = 0; t < typeCount; ++t) {
			const uint64_t se = dir[(idxCount + t) * 2];
			const uint64_t len = dir[(idxCount + t) * 2 + 1];
			CHECK(leaf < idxCount);
			if (leaf >= idxCount) break;
			const uint64_t kw = noteSoaElemU64(flat, dir[leaf * 2]);
			const uint32_t ty = (uint32_t)((kw >> 8) & 0xFFFFFFu);
			const uint32_t la = (uint32_t)(kw & 0xFFu);
			CHECK(se == dir[leaf * 2]);
			uint64_t sum = 0;
			while (leaf < idxCount) {
				const uint64_t kw2 = noteSoaElemU64(flat, dir[leaf * 2]);
				if ((uint32_t)((kw2 >> 8) & 0xFFFFFFu) != ty || (uint32_t)(kw2 & 0xFFu) != la) break;
				sum += dir[leaf * 2 + 1];
				++leaf;
			}
			CHECK(sum == len);
		}
		CHECK(leaf == idxCount);
		leaf = 0;
		for (uint64_t l = 0; l < laneCount; ++l) {
			const uint64_t se = dir[(idxCount + typeCount + l) * 2];
			const uint64_t len = dir[(idxCount + typeCount + l) * 2 + 1];
			CHECK(leaf < idxCount);
			if (leaf >= idxCount) break;
			const uint64_t kw = noteSoaElemU64(flat, dir[leaf * 2]);
			const uint32_t la = (uint32_t)(kw & 0xFFu);
			CHECK(se == dir[leaf * 2]);
			uint64_t sum = 0;
			while (leaf < idxCount) {
				const uint64_t kw2 = noteSoaElemU64(flat, dir[leaf * 2]);
				if ((uint32_t)(kw2 & 0xFFu) != la) break;
				sum += dir[leaf * 2 + 1];
				++leaf;
			}
			CHECK(sum == len);
		}
		CHECK(leaf == idxCount);
		std::vector<N> ordered((size_t)count);
		if (h->orderBits != 0) {
			const uint8_t* ob = core_soaOrderBytes();
			CHECK(ob != nullptr);
			uint64_t oi = 0;
			uint64_t prevEnd = h->dataStart / 8u;
			for (uint64_t j = 0; j < idxCount; ++j) {
				const uint64_t se = dir[j * 2];
				const uint64_t len = dir[j * 2 + 1];
				const uint64_t kw = noteSoaElemU64(flat, se);
				const uint32_t idx = (uint32_t)(kw >> 32);
				const uint32_t type = (uint32_t)((kw >> 8) & 0xFFFFFFu);
				const uint32_t lane = (uint32_t)(kw & 0xFFu);
				uint64_t elem = se + 1;
				for (uint64_t k = 0; k < len; ++k) {
					const double raw = cmdBase[elem++];
					const bool hasDur = (fvc6::bitsOf(raw) >> 63) != 0;
					double pp = hasDur ? -raw : raw;
					double dd = 0.0;
					if (hasDur) {
						const double rawDur = cmdBase[elem++];
						if ((fvc6::bitsOf(rawDur) >> 63) != 0) { pp = -pp; dd = -rawDur; }
						else dd = rawDur;
					}
					const uint64_t rel = noteSoaReadBits(ob, oi++, h->orderBits);
					CHECK(rel < (uint64_t)count);
					ordered[(size_t)rel] = { pp, dd, idx, type, lane };
				}
				prevEnd = elem;
			}
			CHECK(oi == (uint64_t)count && prevEnd * 8u == h->blockBytes);
		} else {
			std::sort(decoded.begin(), decoded.end(), [](const N& a, const N& b) {
				return a.pos < b.pos;
			});
			ordered = decoded;
		}
		bool anyNeg = false;
		for (int64_t k = 0; k < count; ++k) {
			double rp = 0.0, rd = 0.0;
			uint64_t rk = 0;
			CHECK(core_getNoteFields(start + k, rp, rd, rk));
			const N& q = ordered[(size_t)k];
			CHECK(fvc6::bitsOf(q.pos) == fvc6::bitsOf(rp));
			CHECK(fvc6::bitsOf(q.dur) == fvc6::bitsOf(includeDuration ? rd : 0.0));
			CHECK(rk == ((uint64_t)q.idx << 32) | ((uint64_t)q.type << 8) | q.lane);
			if ((fvc6::bitsOf(q.pos) >> 63) != 0) anyNeg = true;
		}
		CHECK(anyNeg == expectNeg);
	};
	verifyRange(0, 9, true, 0u, true);
	verifyRange(1, 4, true, 0u, true);
	verifyRange(5, 4, true, 0u, false);
	verifyRange(0, 9, false, 0u, true);
	verifyRange(1, 4, false, 0u, true);
	CHECK(core_soaPrepare(7, 100, true) == 2);
	CHECK(core_soaPrepare(9, 1, true) == 0);
	CHECK(core_soaPrepare(-1, 1, true) == 0);
	CHECK(core_soaPrepare(0, 0, true) == 0);
	core_destroyChart();
	core_createChart(path.c_str());
	CHECK(core_addNote(-0.0, 0.5, 7, 2, 1) >= 0);
	CHECK(core_soaPrepare(0, 1, true) == 1);
	{
		const double* flat = core_soaFlat();
		const NoteSoaHeader* h = reinterpret_cast<const NoteSoaHeader*>(flat);
		CHECK(flat != nullptr && h != nullptr);
		if (flat && h) {
			CHECK(h->noteCount == 1u && h->packedCounts == ((1ull << 32) | (1ull << 8) | 1ull));
			CHECK(h->orderBits == 0u);
			const uint64_t* dir = core_soaDir();
			CHECK(dir != nullptr);
			const uint64_t se = dir[0];
			CHECK(se == h->dataStart / 8u && dir[1] == 1u);
			CHECK(noteSoaKindIdx(flat, se) == 7u && noteSoaKindType(flat, se) == 2u && noteSoaKindLane(flat, se) == 1u);
			const double raw = noteSoaElemDouble(flat, se + 1);
			CHECK((fvc6::bitsOf(raw) >> 63) != 0);
			const double rawDur = noteSoaElemDouble(flat, se + 2);
			CHECK((fvc6::bitsOf(rawDur) >> 63) != 0);
			double pp = -raw;
			pp = -pp;
			CHECK(fvc6::bitsOf(pp) == fvc6::bitsOf(-0.0));
			CHECK(fvc6::bitsOf(-rawDur) == fvc6::bitsOf(0.5));
			CHECK(h->blockBytes == (h->dataStart / 8u + 3u) * 8u);
		}
	}
	core_destroyChart();
	core_createChart(path.c_str());
	{
		const int tieSizes[] = { 2, 3, 5, 9 };
		for (int ts = 0; ts < 4; ++ts) {
			core_destroyChart();
			core_createChart(path.c_str());
			const int n = tieSizes[ts];
			for (int i = 0; i < n; ++i) {
				const double pos = (i & 1) ? 0.0 : -0.0;
				CHECK(core_addNote(pos, (i % 3 == 0) ? 0.25 : 0.0,
					(uint32_t)(i % 4), (uint32_t)(i % 2), (uint32_t)(i % 3)) >= 0);
			}
			CHECK(core_soaPrepare(0, n, true) == n);
			const double* flat = core_soaFlat();
			const NoteSoaHeader* h = reinterpret_cast<const NoteSoaHeader*>(flat);
			CHECK(flat != nullptr && h != nullptr);
			if (!flat || !h) continue;
			uint32_t expectBits = 0;
			for (int v = n - 1; v != 0; v >>= 1) ++expectBits;
			CHECK(h->orderBits == expectBits);
			const uint64_t idxCount = h->packedCounts >> 32;
			const uint64_t* dir = core_soaDir();
			const uint8_t* ob = core_soaOrderBytes();
			CHECK(dir != nullptr && ob != nullptr);
			std::vector<int> seen(n, 0);
			uint64_t oi = 0;
			for (uint64_t j = 0; j < idxCount; ++j) {
				const uint64_t se = dir[j * 2];
				const uint64_t len = dir[j * 2 + 1];
				const uint64_t kw = noteSoaElemU64(flat, se);
				const uint32_t idx = (uint32_t)(kw >> 32);
				const uint32_t type = (uint32_t)((kw >> 8) & 0xFFFFFFu);
				const uint32_t lane = (uint32_t)(kw & 0xFFu);
				uint64_t elem = se + 1;
				for (uint64_t k = 0; k < len; ++k) {
					const double raw = noteSoaElemDouble(flat, elem++);
					const bool hasDur = (fvc6::bitsOf(raw) >> 63) != 0;
					double pp = hasDur ? -raw : raw;
					double dd = 0.0;
					if (hasDur) {
						const double rawDur = noteSoaElemDouble(flat, elem++);
						if ((fvc6::bitsOf(rawDur) >> 63) != 0) { pp = -pp; dd = -rawDur; }
						else dd = rawDur;
					}
					const uint64_t rel = noteSoaReadBits(ob, oi++, h->orderBits);
					CHECK(rel < (uint64_t)n && seen[(size_t)rel] == 0);
					seen[(size_t)rel] = 1;
					double rp = 0.0, rd = 0.0;
					uint64_t rk = 0;
					CHECK(core_getNoteFields((int64_t)rel, rp, rd, rk));
					CHECK(fvc6::bitsOf(pp) == fvc6::bitsOf(rp));
					CHECK(fvc6::bitsOf(dd) == fvc6::bitsOf(rd));
					CHECK(rk == ((uint64_t)idx << 32) | ((uint64_t)type << 8) | lane);
				}
			}
			CHECK(oi == (uint64_t)n);
			for (int i = 0; i < n; ++i) CHECK(seen[i] == 1);
		}
	}
	core_destroyChart();
	std::remove(path.c_str());
}

static void testNoteSpawnerSoaLoop() {
	const std::string path = "core_fvc6_spawner_soa.fvc";
	std::remove(path.c_str());
	core_createChart(path.c_str());
	struct N { double pos, dur; uint32_t idx, type, lane; };
	const N arr[] = {
		{ -2.0, 0.0, 0u, 0u, 0u },
		{ -0.5, 0.0, 1u, 0u, 0u },
		{ -0.0, 0.5, 7u, 2u, 1u },
		{ -0.0, 0.0, 0xDEADBEEFu, 0xABCDEFu, 255u },
		{ 0.0, 0.0, 2u, 0u, 0u },
		{ 0.0, 0.25, 3u, 1u, 1u },
		{ 0.5, 0.0, 0u, 0u, 0u },
		{ 0.5, 0.5, 1u, 1u, 0u },
		{ 1.0, 0.5, 2u, 0u, 0u },
		{ 1.0, 0.0, 3u, 2u, 1u },
		{ 1.5, 0.0, 0u, 0u, 0u },
		{ 1.5, 0.0, 1u, 0u, 0u },
		{ 2.0, 0.0, 2u, 0u, 0u },
		{ 2.5, 0.0, 3u, 0u, 1u },
		{ 3.0, 0.0, 3u, 0u, 0u }
	};
	for (const N& n : arr)
		CHECK(core_addNote(n.pos, n.dur, (int)n.idx, (int)n.type, (int)n.lane) >= 0);
	const int64_t total = core_getLength();
	CHECK(total == (int64_t)(sizeof(arr) / sizeof(arr[0])));
	std::vector<N> expected((size_t)total);
	for (int64_t k = 0; k < total; ++k) {
		double p = 0.0, d = 0.0;
		uint64_t kind = 0;
		CHECK(core_getNoteFields(k, p, d, kind));
		expected[(size_t)k] = { p, d, (uint32_t)(kind >> 32), (uint32_t)((kind >> 8) & 0xFFFFFFu), (uint32_t)(kind & 0xFFu) };
	}
	std::vector<bool> bound((size_t)total, false);
	for (int64_t k = 0; k < total; ++k)
		bound[(size_t)k] = (k == 1 || k == 3 || k == 4 || k == 7 || k == 9 || k == 13);
	const int chunkPlan[] = { 4, 2, 3, 5, 4 };
	int chunkPlanIdx = 0;
	int64_t i = 0;
	int boundHits = 0, unboundHits = 0;
	bool sawOrderWidth[4] = { false, false, false, false };
	bool sawWideIdx = false, sawWideType = false, sawWideLane = false;
	bool sawNegPos = false, sawNegZero = false, sawSustain = false;
	while (i < total) {
		int64_t req = chunkPlan[chunkPlanIdx % 5];
		++chunkPlanIdx;
		if (req > total - i) req = total - i;
		const int64_t got = core_soaPrepare(i, req, true);
		CHECK(got == req);
		if (got != req) break;
		const double* flat = core_soaFlat();
		const NoteSoaHeader* h = reinterpret_cast<const NoteSoaHeader*>(flat);
		CHECK(flat != nullptr && h != nullptr);
		if (!flat || !h) break;
		CHECK(h->orderBits <= 3u);
		if (h->orderBits <= 3u) sawOrderWidth[h->orderBits] = true;
		const uint64_t idxCount = h->packedCounts >> 32;
		const uint64_t* dir = core_soaDir();
		const uint8_t* ob = core_soaOrderBytes();
		const uint32_t orderBits = h->orderBits;
		struct Cur { uint64_t elem, remain, done, orderBase; double pos, dur; uint32_t rel, idx, type, lane; };
		std::vector<Cur> cs((size_t)idxCount);
		auto decodeCommand = [&](Cur& c) -> bool {
			const uint64_t raw = noteSoaElemU64(flat, c.elem);
			const double rawPos = fvc6::doubleOf(raw);
			const bool hasDur = (fvc6::bitsOf(rawPos) >> 63) != 0;
			double p = hasDur ? -rawPos : rawPos;
			double d = 0.0;
			++c.elem;
			if (hasDur) {
				const double rawDur = noteSoaElemDouble(flat, c.elem++);
				if ((fvc6::bitsOf(rawDur) >> 63) != 0) { p = -p; d = -rawDur; }
				else d = rawDur;
			}
			c.pos = p;
			c.dur = d;
			return true;
		};
		uint64_t obBase = 0;
		for (uint64_t j = 0; j < idxCount; ++j) {
			Cur& c = cs[(size_t)j];
			const uint64_t se = dir[j * 2];
			const uint64_t kw = noteSoaElemU64(flat, se);
			c.elem = se + 1u;
			c.remain = dir[j * 2 + 1];
			c.done = 0;
			c.orderBase = obBase;
			c.idx = (uint32_t)(kw >> 32);
			c.type = (uint32_t)((kw >> 8) & 0xFFFFFFu);
			c.lane = (uint32_t)(kw & 0xFFu);
			if (c.idx >= 0x80000000u) sawWideIdx = true;
			if (c.type >= 0x100000u) sawWideType = true;
			if (c.lane >= 200u) sawWideLane = true;
			CHECK(decodeCommand(c));
			c.rel = orderBits ? noteSoaReadBits(ob, obBase, orderBits) : 0u;
			obBase += c.remain;
		}
		CHECK(obBase == (uint64_t)got);
		for (int64_t k = 0; k < got; ++k) {
			int best = -1;
			double bestPos = 0.0;
			uint32_t bestRel = 0;
			for (uint64_t j = 0; j < idxCount; ++j) {
				const Cur& c = cs[(size_t)j];
				if (c.remain == 0) continue;
				if (best < 0 || c.pos < bestPos
						|| (c.pos == bestPos && orderBits > 0 && c.rel < bestRel)) {
					best = (int)j;
					bestPos = c.pos;
					bestRel = c.rel;
				}
			}
			CHECK(best >= 0);
			if (best < 0) break;
			Cur& c = cs[(size_t)best];
			const uint32_t rel = orderBits > 0 ? c.rel : (uint32_t)k;
			const int64_t gi = i + (int64_t)rel;
			CHECK(gi == i + k);
			N gotNote = { c.pos, c.dur, c.idx, c.type, c.lane };
			if (bound[(size_t)gi]) {
				double bp = 0.0, bd = 0.0;
				uint64_t bkind = 0;
				CHECK(core_getNoteFields(gi, bp, bd, bkind));
				gotNote = { bp, bd, (uint32_t)(bkind >> 32), (uint32_t)((bkind >> 8) & 0xFFFFFFu), (uint32_t)(bkind & 0xFFu) };
				++boundHits;
			} else {
				++unboundHits;
			}
			const N& want = expected[(size_t)gi];
			CHECK(fvc6::bitsOf(gotNote.pos) == fvc6::bitsOf(want.pos));
			CHECK(fvc6::bitsOf(gotNote.dur) == fvc6::bitsOf(want.dur));
			CHECK(gotNote.idx == want.idx && gotNote.type == want.type && gotNote.lane == want.lane);
			if ((fvc6::bitsOf(want.pos) >> 63) != 0) sawNegPos = true;
			if (want.pos == 0.0 && (fvc6::bitsOf(want.pos) >> 63) != 0) sawNegZero = true;
			if (want.dur > 0.0) sawSustain = true;
			c.remain--;
			if (c.remain > 0) {
				c.done++;
				CHECK(decodeCommand(c));
				if (orderBits > 0) c.rel = noteSoaReadBits(ob, c.orderBase + c.done, orderBits);
			} else {
				c.pos = 1e300;
			}
		}
		i += got;
	}
	CHECK(i == total);
	CHECK(boundHits == 6 && unboundHits == (int)total - 6);
	CHECK(sawOrderWidth[0] && sawOrderWidth[1] && sawOrderWidth[2] && sawOrderWidth[3]);
	CHECK(sawWideIdx && sawWideType && sawWideLane);
	CHECK(sawNegPos && sawNegZero && sawSustain);
	core_destroyChart();
	std::remove(path.c_str());
}

static void testEmptyChart() {
	const std::string path = "core_fvc6_empty.fvc";
	std::remove(path.c_str());
	core_createChart(path.c_str());
	CHECK(core_saveChart());
	std::vector<uint8_t> bytes;
	CHECK(readFile(path, bytes));
	fvc6::ParsedFile pf;
	CHECK(fvc6::parseFile(bytes.data(), bytes.size(), pf));
	CHECK(pf.hdr.noteCount == 0 && pf.hdr.shardCount == 0);
	core_loadChart(path.c_str());
	CHECK(core_getLength() == 0);
	CHECK(core_getNotesFromRange(2, 0, 0, 0, 0) == 0);
	core_destroyChart();
	std::remove(path.c_str());
}

int main() {
	testCreateSaveLoad();
	testEditsAndPersistence();
	testLegacyFvc5Load();
	testDenseProfileStreaming();
	testLargeDenseTargetStreaming();
	testLargeLazyStoreStreaming();
	testLargeShardImageStreaming();
	testNonFusedOwnedImageStreaming();
	testShardNoteCountCapRemoved();
	testDuplicatePositionsAcrossLeaves();
	testLiveStoreSoa();
	testNoteSpawnerSoaLoop();
	testEmptyChart();
	if (gFailures) {
		std::printf("%d/%d checks failed\n", gFailures, gChecks);
		return 1;
	}
	std::printf("all %d checks passed\n", gChecks);
	return 0;
}
