// FVC6 core tests: new codec, streaming, gap skip, editor operations,
// judgement state and save/load round trips.
#define CHART_FILE_TEST
#include "../src/underlying/data/chart/chart_file_core.cpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <new>
#include <random>
#include <string>
#include <vector>

static int gChecks = 0;
static int gFailures = 0;
#define CHECK(cond) do { ++gChecks; if (!(cond)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++gFailures; } } while (0)

// Test-only allocation counter. Tests enable it around read calls to assert
// that the in-RAM compressed read path allocates no heap memory after load.
struct alignas(16) TestAllocHeader { size_t size; };
static std::atomic<bool> gTestAllocTrack{ false };
static std::atomic<unsigned long long> gTestAllocCalls{ 0 };
static std::atomic<unsigned long long> gTestAllocBytes{ 0 };
static void testAllocReset() {
	gTestAllocCalls.store(0, std::memory_order_relaxed);
	gTestAllocBytes.store(0, std::memory_order_relaxed);
}
static void testAllocEnable(bool on) {
	gTestAllocTrack.store(on, std::memory_order_relaxed);
}
static void* testAllocRaw(size_t n) {
	if (n == 0) n = 1;
	TestAllocHeader* h = (TestAllocHeader*)std::malloc(sizeof(TestAllocHeader) + n);
	if (!h) throw std::bad_alloc();
	h->size = n;
	if (gTestAllocTrack.load(std::memory_order_relaxed)) {
		gTestAllocCalls.fetch_add(1, std::memory_order_relaxed);
		gTestAllocBytes.fetch_add(n, std::memory_order_relaxed);
	}
	return h + 1;
}
static void testAllocFree(void* p) noexcept {
	if (!p) return;
	TestAllocHeader* h = ((TestAllocHeader*)p) - 1;
	std::free(h);
}
void* operator new(size_t n) { return testAllocRaw(n); }
void* operator new[](size_t n) { return testAllocRaw(n); }
void* operator new(size_t n, const std::nothrow_t&) noexcept {
	try { return testAllocRaw(n); } catch (...) { return nullptr; }
}
void* operator new[](size_t n, const std::nothrow_t&) noexcept {
	try { return testAllocRaw(n); } catch (...) { return nullptr; }
}
void operator delete(void* p) noexcept { testAllocFree(p); }
void operator delete[](void* p) noexcept { testAllocFree(p); }
void operator delete(void* p, size_t) noexcept { testAllocFree(p); }
void operator delete[](void* p, size_t) noexcept { testAllocFree(p); }
void operator delete(void* p, const std::nothrow_t&) noexcept { testAllocFree(p); }
void operator delete[](void* p, const std::nothrow_t&) noexcept { testAllocFree(p); }

struct Rec {
	double pos = 0.0, dur = 0.0;
	uint32_t idx = 0, type = 0, lane = 0;
};

static Rec recFromNote(const ChartNote& n) {
	Rec r;
	r.pos = n.pos; r.dur = n.dur;
	r.idx = n.idx; r.type = chart_typeOf(n); r.lane = chart_laneOf(n);
	return r;
}
static bool recEq(const Rec& a, const Rec& b) {
	return a.pos == b.pos && a.dur == b.dur && a.idx == b.idx && a.type == b.type && a.lane == b.lane;
}
static bool recLess(const Rec& a, const Rec& b) {
	if (a.pos != b.pos) return a.pos < b.pos;
	if (a.dur != b.dur) return a.dur < b.dur;
	if (a.idx != b.idx) return a.idx < b.idx;
	if (a.type != b.type) return a.type < b.type;
	return a.lane < b.lane;
}
static bool readFields(int64_t id, Rec& out) {
	double p = 0.0, d = 0.0;
	uint64_t k = 0;
	if (!core_getNoteFields(id, p, d, k)) return false;
	out.pos = p; out.dur = d;
	out.idx = (uint32_t)(k >> 32);
	out.type = (uint32_t)((k >> 8) & 0xFFFFFFu);
	out.lane = (uint32_t)(k & 0xFFu);
	return true;
}

static std::vector<Rec> readAllFromCore() {
	std::vector<Rec> out;
	const int64_t n = core_getLength();
	out.reserve((size_t)n);
	for (int64_t i = 0; i < n; ++i) {
		Rec r;
		if (!readFields(i, r)) { CHECK(!"readFields failed"); break; }
		out.push_back(r);
	}
	return out;
}

static bool writeChartFile(const char* path, const std::vector<ChartNote>& notes) {
	const std::vector<uint8_t> bytes = fvc6::encodeFile(notes);
	if (bytes.empty()) return false;
	std::ofstream f(path, std::ios::binary | std::ios::trunc);
	if (!f) return false;
	f.write(reinterpret_cast<const char*>(bytes.data()), (std::streamsize)bytes.size());
	return f.good();
}

static bool multisetEq(std::vector<Rec> a, std::vector<Rec> b) {
	if (a.size() != b.size()) return false;
	std::sort(a.begin(), a.end(), recLess);
	std::sort(b.begin(), b.end(), recLess);
	for (size_t i = 0; i < a.size(); ++i) if (!recEq(a[i], b[i])) return false;
	return true;
}

static void testCodecShapes() {
	// Regular 1/16 grid with a lane cycle: tick delta + varint dictionary/RLE
	// must round-trip exactly, and the file must be per-second shards.
	std::vector<ChartNote> notes;
	for (int i = 0; i < 256; ++i) {
		const double p = (double)i * 0.0625;
		const double d = (i % 16 == 3) ? 0.5 : 0.0;
		notes.push_back(packNote(p, d, (uint32_t)(i % 4), (uint32_t)((i / 4) % 3), (uint32_t)(i % 2)));
	}
	std::vector<uint8_t> file = fvc6::encodeFile(notes);
	const std::vector<uint8_t> fileCopy = file;
	CHECK(file.size() >= 64);
	CHECK(std::memcmp(file.data(), "FVC6", 4) == 0);
	uint32_t sc = 0; uint64_t tn = 0;
	CHECK(fvc6::parseFile(file.data(), file.size(), sc, tn));
	CHECK(sc == 16); // 0..15.9375 seconds -> sixteen one-second shards
	CHECK(tn == notes.size());

	// Each shard carries its own SOA start values matching its first note.
	for (uint32_t s = 0; s < sc; ++s) {
		fvc6::DirEntry d;
		fvc6::dirEntryAt(file.data(), s, d);
		std::vector<fvc6::ShardBlockRef> blocks;
		double fp = 0.0, lp = 0.0;
		uint32_t sl = 0, st = 0, si = 0, cnt = 0;
		CHECK(fvc6::parseShardBlocks(file.data() + d.payloadOffset, d.payloadBytes, blocks, &fp, &lp, &sl, &st, &si, &cnt));
		CHECK(cnt == d.noteCount);
		CHECK(blocks.size() >= 1);
		// First note of this shard in the original list.
		bool found = false;
		for (const auto& n : notes) {
			if ((int64_t)std::floor(n.pos) == d.sec) {
				CHECK(sl == chart_laneOf(n) && st == chart_typeOf(n) && si == n.idx);
				found = true;
				break;
			}
		}
		CHECK(found);
	}

	// Round-trip through the store (cold raw shards, block cache reads).
	fvc6::ShardedNoteStore st;
	CHECK(st.adoptFvc6(std::move(file)));
	CHECK(st.size() == (int64_t)notes.size());
	bool allEq = true;
	for (size_t i = 0; i < notes.size(); ++i) {
		double p = 0.0, dd = 0.0; uint64_t k = 0;
		if (!st.getNoteFields((int64_t)i, p, dd, k)) { allEq = false; break; }
		if (p != notes[i].pos || dd != notes[i].dur || k != chart_kindOf(notes[i])) { allEq = false; break; }
	}
	CHECK(allEq);
	// Blocks stay cold (no shard was opened).
	CHECK(st.debugOpenUnitCount() == 0);
	// Bounds.
	CHECK(st.lowerBoundPos(0.0625) == 1);
	CHECK(st.upperBoundPos(0.0625) == 2);
	CHECK(st.lowerBoundPos(1.0) == 16);
	CHECK(st.upperBoundPos(1.0) == 17); // 1.0 is missing on the 1/16 grid
	CHECK(st.lowerBoundPos(-5.0) == 0);
	CHECK(st.lowerBoundPos(100.0) == (int64_t)notes.size());
	// Save snapshot of a cold store copies the raw shards.
	std::vector<uint8_t> snap;
	CHECK(st.snapshotTo(snap));
	CHECK(snap == fileCopy);

	// Negative positions, chords, wide lane/type/index fields, durations.
	std::vector<ChartNote> wide;
	const double pos[] = { -1.5, -1.5, -0.25, 0.0, 0.0, 0.125, 0.25, 0.5 };
	for (int i = 0; i < 8; ++i) {
		uint32_t idx = (i == 7) ? 0xFFFFFFFFu : (uint32_t)(3 - (i % 4));
		uint32_t type = (i == 6) ? 0xFFFFFFu : (uint32_t)(i * 7);
		uint32_t lane = (i == 5) ? 255u : (uint32_t)(i % 3);
		double dur = (i == 2) ? 0.75 : ((i == 4) ? 0.125 : 0.0);
		wide.push_back(packNote(pos[i], dur, idx, type, lane));
	}
	std::vector<uint8_t> wf = fvc6::encodeFile(wide);
	fvc6::ShardedNoteStore ws;
	CHECK(ws.adoptFvc6(std::move(wf)));
	bool wideOk = ws.size() == (int64_t)wide.size();
	for (size_t i = 0; i < wide.size() && wideOk; ++i) {
		double p = 0.0, d = 0.0; uint64_t k = 0;
		if (!ws.getNoteFields((int64_t)i, p, d, k)) { wideOk = false; break; }
		// bit-exact including -0.0
		if (std::memcmp(&p, &wide[i].pos, 8) != 0 || std::memcmp(&d, &wide[i].dur, 8) != 0 || k != chart_kindOf(wide[i])) wideOk = false;
	}
	CHECK(wideOk);

	// Small jittered gaps: residual is small, so the XOR+shuffle+zstd path
	// is allowed; it must round-trip exactly.
	std::vector<ChartNote> jitter;
	double t = 0.0;
	for (int i = 0; i < 512; ++i) {
		jitter.push_back(packNote(t, 0.0, (uint32_t)(i % 4), 1, 0));
		t += 0.01 + ((i % 2 == 0) ? 0.00002 : -0.00002);
	}
	std::vector<uint8_t> jf = fvc6::encodeFile(jitter);
	fvc6::ShardedNoteStore js;
	CHECK(js.adoptFvc6(std::move(jf)));
	bool jOk = js.size() == (int64_t)jitter.size();
	for (size_t i = 0; i < jitter.size() && jOk; ++i) {
		double p = 0.0, d = 0.0; uint64_t k = 0;
		if (!js.getNoteFields((int64_t)i, p, d, k)) { jOk = false; break; }
		if (std::memcmp(&p, &jitter[i].pos, 8) != 0 || d != 0.0 || k != chart_kindOf(jitter[i])) jOk = false;
	}
	CHECK(jOk);
	// The chosen position mode is recorded; the jittered block must contain
	// a zstd frame somewhere (mode 2) or a smaller valid mode.
	{
		fvc6::DirEntry d;
		fvc6::dirEntryAt(js.fileBytes.data(), 0, d);
		std::vector<fvc6::ShardBlockRef> blocks;
		CHECK(fvc6::parseShardBlocks(js.fileBytes.data() + d.payloadOffset, d.payloadBytes, blocks));
		bool sawZstdOrSmall = false;
		for (const auto& b : blocks) {
			const uint8_t* bp = js.fileBytes.data() + d.payloadOffset + b.offset;
			const uint8_t mode = bp[8];
			if (mode == 2) {
				const size_t posOff = 64 + (size_t)fvc6::u32At(bp + 32) + fvc6::u32At(bp + 36) + fvc6::u32At(bp + 40);
				const size_t posLen = fvc6::u32At(bp + 44);
				std::vector<uint8_t> raw;
				sawZstdOrSmall = fvc6::zstdUnwrap(bp + posOff, posLen, raw);
			} else sawZstdOrSmall = true;
		}
		CHECK(sawZstdOrSmall);
	}

	// Major gap change splits a shard into blocks with fresh field starts.
	std::vector<ChartNote> major;
	for (int i = 0; i < 5; ++i) major.push_back(packNote(0.01 * i, 0.0, 0, i % 2, 0));
	for (int i = 0; i < 5; ++i) major.push_back(packNote(0.5 + 0.01 * i, 0.0, 2, 3, 1));
	std::vector<uint8_t> mf = fvc6::encodeFile(major);
	{
		fvc6::DirEntry d;
		fvc6::dirEntryAt(mf.data(), 0, d);
		std::vector<fvc6::ShardBlockRef> blocks;
		uint32_t sl = 0, st = 0, si = 0;
		CHECK(fvc6::parseShardBlocks(mf.data() + d.payloadOffset, d.payloadBytes, blocks, nullptr, nullptr, &sl, &st, &si));
		CHECK(blocks.size() == 2);
		CHECK(sl == 0 && si == 0);
		// second block starts at index 2, type 3, lane 1
		const uint8_t* b1 = mf.data() + d.payloadOffset + blocks[1].offset;
		CHECK(fvc6::u32At(b1 + 12) == 1 && fvc6::u32At(b1 + 16) == 3 && fvc6::u32At(b1 + 20) == 2);
	}
	fvc6::ShardedNoteStore ms;
	CHECK(ms.adoptFvc6(std::move(mf)));
	CHECK(ms.size() == 10);
	for (int i = 0; i < 10; ++i) CHECK(ms.getNote_pos(i) == major[i].pos);

	// Empty chart encodes and loads.
	std::vector<uint8_t> ef = fvc6::encodeFile(std::vector<ChartNote>());
	fvc6::ShardedNoteStore es;
	CHECK(es.adoptFvc6(std::move(ef)));
	CHECK(es.size() == 0);
	CHECK(es.lowerBoundPos(0.0) == 0);
}

static void testBlockLimit() {
	// Adaptive limit starts at 2^16, doubles for a stable run and caps at 2^28.
	CHECK(fvc6::kDeltaLimitStart == (1u << 16));
	CHECK(fvc6::kDeltaLimitMax == (1u << 28));
	CHECK(fvc6::kMaxBlockNotes == fvc6::kDeltaLimitMax);
	const size_t N = (size_t)fvc6::kDeltaLimitStart + 4464; // 70,000 notes
	std::vector<ChartNote> notes;
	notes.reserve(N);
	// Exact power-of-two spacing keeps every tick delta identical; total span
	// stays under one second, so this is one one-second shard with one block.
	const double step = std::ldexp(1.0, -17);
	for (size_t i = 0; i < N; ++i) {
		const double p = (double)i * step;
		const double dur = ((i % 97) == 5) ? 0.125 : 0.0;
		notes.push_back(packNote(p, dur, (uint32_t)(i % 4), (uint32_t)((i / 4) % 2), (uint32_t)(i % 2)));
	}
	std::vector<uint8_t> file = fvc6::encodeFile(notes);
	fvc6::DirEntry d;
	fvc6::dirEntryAt(file.data(), 0, d);
	CHECK(d.noteCount == N);
	std::vector<fvc6::ShardBlockRef> blocks;
	CHECK(fvc6::parseShardBlocks(file.data() + d.payloadOffset, d.payloadBytes, blocks));
	CHECK(blocks.size() == 1);
	CHECK(blocks[0].noteCount == N);
	std::vector<ChartNote> back;
	CHECK(fvc6::decodeShard(file.data() + d.payloadOffset, d.payloadBytes, back));
	CHECK(back.size() == N);
	bool ok = true;
	for (size_t i = 0; i < N && ok; ++i) {
		if (std::memcmp(&back[i].pos, &notes[i].pos, 8) != 0 || std::memcmp(&back[i].dur, &notes[i].dur, 8) != 0
			|| back[i].idx != notes[i].idx || back[i].kindLo != notes[i].kindLo) ok = false;
	}
	CHECK(ok);
	CHECK(file.size() < 4096);

	// Cold-store partial reads on the large block: point, bounds, window and
	// time cursor must not open the shard (compressed bytes stay in RAM).
	fvc6::ShardedNoteStore st;
	CHECK(st.adoptFvc6(std::vector<uint8_t>(file)));
	CHECK(st.size() == (int64_t)N);
	CHECK(st.debugOpenUnitCount() == 0);
	const size_t samples[] = { 0, 1, 12345, 65535, 65536, N - 1 };
	for (size_t r : samples) {
		double p = 0.0, dd = 0.0; uint64_t k = 0;
		CHECK(st.getNoteFields((int64_t)r, p, dd, k));
		CHECK(std::memcmp(&p, &notes[r].pos, 8) == 0 && std::memcmp(&dd, &notes[r].dur, 8) == 0
			&& k == chart_kindOf(notes[r]));
	}
	CHECK(st.debugOpenUnitCount() == 0);
	CHECK(st.lowerBoundPos(notes[12345].pos) == 12345);
	CHECK(st.lowerBoundPos(notes[12345].pos + step * 0.5) == 12346);
	CHECK(st.upperBoundPos(notes[12345].pos) == 12346);
	CHECK(st.lowerBoundPos(-1.0) == 0);
	CHECK(st.lowerBoundPos(10.0) == (int64_t)N);
	CHECK(st.upperBoundPos(-1.0) == 0);

	// External scratch vector grows in powers of two; ids match global ranks.
	std::vector<ChartNote> scratch;
	std::vector<int64_t> ids;
	CHECK(st.readTimeWindow(notes[1000].pos, notes[3000].pos, 0.0, scratch, &ids));
	CHECK(scratch.size() == 2000 && ids.size() == 2000);
	CHECK(fvc6::isPowerOfTwoSize(scratch.capacity()) && scratch.capacity() >= scratch.size());
	ok = scratch.size() == 2000 && ids.size() == 2000;
	for (size_t i = 0; i < scratch.size() && ok; ++i) {
		const ChartNote& a = scratch[i];
		const ChartNote& b = notes[1000 + i];
		if (ids[i] != (int64_t)(1000 + i) || std::memcmp(&a.pos, &b.pos, 8) != 0
			|| std::memcmp(&a.dur, &b.dur, 8) != 0 || a.idx != b.idx || a.kindLo != b.kindLo) ok = false;
	}
	CHECK(ok);
	CHECK(st.debugOpenUnitCount() == 0);
	// Window crossing the 2^16 boundary also uses a power-of-two scratch.
	std::vector<ChartNote> window;
	CHECK(st.readTimeWindow(notes[64000].pos, notes[66000].pos, 0.0, window));
	CHECK(window.size() == 2000);
	CHECK(fvc6::isPowerOfTwoSize(window.capacity()) && window.capacity() >= window.size());
	CHECK(st.debugOpenUnitCount() == 0);

	// Time cursor streams lazily without a decoded window buffer.
	CHECK(st.timePrepare(notes[65000].pos, notes[66000].pos, 0.0) == 1);
	CHECK(st.debugTimeScratchSize() == 0);
	CHECK(st.debugTimeScratchCapacity() == 0);
	const size_t capBefore = st.debugTimeScratchCapacity();
	int64_t walked = 0;
	while (st.timeNext()) {
		const int64_t expect = 65000 + walked;
		if (st.timeId() != expect) ok = false;
		const double tp = st.timePos();
		const double td = st.timeDur();
		if (std::memcmp(&tp, &notes[(size_t)expect].pos, 8) != 0) ok = false;
		if (std::memcmp(&td, &notes[(size_t)expect].dur, 8) != 0) ok = false;
		++walked;
	}
	CHECK(walked == 1000);
	CHECK(st.debugOpenUnitCount() == 0);
	CHECK(st.timePrepare(notes[65530].pos, notes[65560].pos, 0.0) == 1);
	CHECK(st.debugTimeScratchCapacity() == capBefore);
	while (st.timeNext()) {}
	CHECK(st.debugOpenUnitCount() == 0);

	// skipGap over a partial window matches the sequential rule.
	std::vector<ChartNote> skipWin;
	CHECK(st.readTimeWindow(notes[0].pos, notes[5000].pos, step * 2.5, skipWin));
	std::vector<size_t> expectIdx;
	for (size_t i = 0; i < 5000; ) {
		expectIdx.push_back(i);
		i += 3;
	}
	CHECK(skipWin.size() == expectIdx.size());
	ok = skipWin.size() == expectIdx.size();
	for (size_t i = 0; i < skipWin.size() && ok; ++i)
		if (std::memcmp(&skipWin[i].pos, &notes[expectIdx[i]].pos, 8) != 0) ok = false;
	CHECK(ok);

	// Snapshot of open units uses the parallel encoder and stays deterministic.
	{
		fvc6::ShardedNoteStore par;
		std::vector<ChartNote> decoded = notes;
		CHECK(par.adoptDecoded(std::move(decoded)));
		_putenv_s("FVC6_THREADS", "1");
		std::vector<uint8_t> snap1;
		CHECK(par.snapshotTo(snap1));
		_putenv_s("FVC6_THREADS", "8");
		std::vector<uint8_t> snap8;
		CHECK(par.snapshotTo(snap8));
		_putenv_s("FVC6_THREADS", "");
		CHECK(snap1 == snap8);
		CHECK(snap1 == file);
	}
}

static void testCoreSaveLoadAndStream() {
	const char* path = "core_fvc6_roundtrip.fvc";
	std::remove(path);
	core_createChart(path);
	std::vector<Rec> ref;
	Rec r;
	r.pos = -1.25; r.dur = 0.0; r.idx = 1; r.type = 2; r.lane = 1; ref.push_back(r); core_addNote(r.pos, r.dur, r.idx, r.type, r.lane);
	r.pos = -1.25; r.dur = 0.5; r.idx = 3; r.type = 0; r.lane = 0; ref.push_back(r); core_addNote(r.pos, r.dur, r.idx, r.type, r.lane);
	for (int i = 0; i < 120; ++i) {
		r.pos = (double)i * 0.0075;
		r.dur = (i % 11 == 2) ? 0.375 : 0.0;
		r.idx = (uint32_t)(i % 4);
		r.type = (uint32_t)((i / 8) % 2);
		r.lane = (uint32_t)(i % 2);
		ref.push_back(r);
		core_addNote(r.pos, r.dur, r.idx, r.type, r.lane);
	}
	CHECK(core_getLength() == (int64_t)ref.size());
	CHECK(core_saveChart());
	core_destroyChart();
	core_loadChart(path);
	CHECK(core_getLength() == (int64_t)ref.size());
	auto got = readAllFromCore();
	CHECK(multisetEq(got, ref));
	// Verify sortedness and exact bit patterns.
	CHECK(core_testStore() != nullptr && core_testStore()->isSorted());
	for (int64_t i = 0; i < core_getLength(); ++i) {
		Rec a, b;
		CHECK(readFields(i, a));
		for (const auto& rr : ref) if (recEq(a, rr)) { b = rr; break; }
		if (!recEq(a, b)) { CHECK(false); break; }
	}

	// Bounds.
	CHECK(core_lowerBoundPos(-10.0) == 0);
	CHECK(core_upperBoundPos(-1.25) == 2);
	CHECK(core_lowerBoundPos(-1.25) == 0);
	CHECK(core_lowerBoundPos(0.015) == 4); // 0.015 = note index 2 (pos 0.015) -> ref id 4
	CHECK(core_upperBoundPos(0.015) == 5);
	CHECK(core_lowerBoundPos(100.0) == core_getLength());

	// Stream a time window (seconds) with no skip.
	int64_t expectStart = core_lowerBoundPos(0.01);
	int64_t expectEnd = core_upperBoundPos(0.2);
	CHECK(core_timePrepare(0.01, 0.2000001, 0.0) == 1);
	int64_t cnt = 0;
	int64_t lastId = -1;
	while (core_timeNext()) {
		const int64_t id = core_timeId();
		CHECK(id >= 0 && id < core_getLength());
		CHECK(id > lastId);
		CHECK(id >= expectStart && id < expectEnd);
		Rec a, b;
		CHECK(readFields(id, a));
		b.pos = (double)core_timePos();
		b.dur = core_timeDur();
		const uint64_t k = (uint64_t)core_timeKind();
		b.idx = (uint32_t)(k >> 32);
		b.type = (uint32_t)((k >> 8) & 0xFFFFFFu);
		b.lane = (uint32_t)(k & 0xFFu);
		CHECK(recEq(a, b));
		lastId = id;
		++cnt;
	}
	CHECK(cnt == expectEnd - expectStart);
	core_destroyChart();
	std::remove(path);
}

static void testGapSkipStream() {
	const char* path = "core_fvc6_skip.fvc";
	std::remove(path);
	core_createChart(path);
	std::vector<Rec> ref;
	auto add = [&](double pos, double dur, uint32_t idx, uint32_t type, uint32_t lane) {
		Rec r; r.pos = pos; r.dur = dur; r.idx = idx; r.type = type; r.lane = lane;
		ref.push_back(r);
		core_addNote(pos, dur, idx, type, lane);
	};
	for (int i = 0; i <= 20; ++i) add(i * 0.001, 0.0, 0, 0, 0); // 1 ms apart
	// Dense run: 1 microsecond = 0.001 ms gaps (below 0.005 ms).
	for (int k = 0; k < 10; ++k) add(0.1 + (double)k * 1e-6, 0.0, 1, 1, 1);
	// Chord at the same position: both must stay.
	add(0.2, 0.125, 0, 0, 0);
	add(0.2, 0.0, 2, 0, 0);
	const int64_t total = core_getLength();

	// No skip: every note in [0, 1) is emitted.
	CHECK(core_timePrepare(0.0, 1.0, 0.0) == 1);
	int64_t all = 0;
	while (core_timeNext()) ++all;
	CHECK(all == total);

	// Skip 0.005 ms (5e-6 s): from the 10-note dense run the first note and
	// the first note at >= +5e-6 survive; the second chord note survives.
	const double skip = 0.000005;
	CHECK(core_timePrepare(0.0, 1.0, skip) == 1);
	std::vector<double> gotPos;
	std::vector<int64_t> gotIds;
	while (core_timeNext()) { gotPos.push_back(core_timePos()); gotIds.push_back(core_timeId()); }
	bool denseOk = false;
	int denseCount = 0;
	int chordCount = 0;
	for (size_t i = 0; i < gotPos.size(); ++i) {
		const double p = gotPos[i];
		if (p >= 0.1 && p < 0.2) {
			denseOk = true;
			++denseCount;
			// the two kept dense notes are 0.1 and 0.100005
			if (!(p == 0.1 || p == 0.1 + 5e-6)) denseOk = false;
		}
		if (p == 0.2) ++chordCount;
		if (i > 0) CHECK(gotPos[i] >= gotPos[i - 1]);
	}
	CHECK(denseOk && denseCount == 2);
	CHECK(chordCount == 2);
	// Regular 1 ms notes all pass the 0.005 ms skip.
	for (int i = 0; i <= 20; ++i) {
		bool found = false;
		for (double p : gotPos) if (p == i * 0.001) { found = true; break; }
		CHECK(found);
	}
	// Window is [from, to): a note exactly at `to` is not emitted.
	CHECK(core_timePrepare(0.0, 0.001, skip) == 1);
	int64_t firstOnly = 0;
	while (core_timeNext()) { ++firstOnly; CHECK(core_timePos() == 0.0); }
	CHECK(firstOnly == 1);
	// Empty window.
	CHECK(core_timePrepare(0.5, 0.6, skip) == 0);
	CHECK(!core_timeNext());
	// Stream on a saved file (cold FVC6 shard path).
	CHECK(core_saveChart());
	core_destroyChart();
	core_loadChart(path);
	CHECK(core_timePrepare(0.0, 1.0, skip) == 1);
	std::vector<double> coldPos;
	while (core_timeNext()) coldPos.push_back(core_timePos());
	CHECK(coldPos == gotPos);
	// Window starting inside the dense run: compare with the reference rule.
	{
		std::vector<double> refPos;
		for (const auto& rr : ref) refPos.push_back(rr.pos);
		std::sort(refPos.begin(), refPos.end());
		const double from = 0.100002;
		const double to = 0.2;
		std::vector<double> expect;
		size_t idx = (size_t)(std::lower_bound(refPos.begin(), refPos.end(), from) - refPos.begin());
		if (idx < refPos.size() && refPos[idx] < to) {
			expect.push_back(refPos[idx]);
			double last = refPos[idx];
			++idx;
			while (idx < refPos.size()) {
				const double np = refPos[idx];
				if (np <= last) {
					if (!(np < to)) break;
					expect.push_back(np);
					++idx;
					continue;
				}
				if (np - last < skip) {
					const double target = last + skip;
					idx = (size_t)(std::lower_bound(refPos.begin() + (long)idx, refPos.end(), target) - refPos.begin());
					continue;
				}
				if (!(np < to)) break;
				expect.push_back(np);
				last = np;
				++idx;
			}
		}
		CHECK(core_timePrepare(from, to, skip) == (expect.empty() ? 0 : 1));
		std::vector<double> got;
		while (core_timeNext()) got.push_back(core_timePos());
		CHECK(got == expect);
	}
	core_destroyChart();
	std::remove(path);
}

static void testJudgeState() {
	const char* path = "core_fvc6_judge.fvc";
	std::remove(path);
	core_createChart(path);
	for (int i = 0; i < 20; ++i) core_addNote(0.01 * i, 0.0, (uint32_t)(i % 4), 0, 0);
	// untested states
	for (int i = 0; i < 20; ++i) CHECK(core_getJudgeState(i) == 0);
	core_setJudgement(5, true);
	CHECK(core_getJudgeState(5) == 1);
	core_setHitFlag(5, true);
	CHECK(core_getJudgeState(5) == 3);
	core_setHitFlag(5, false);
	CHECK(core_getJudgeState(5) == 1);
	CHECK(core_getHitFlag(5) == false);
	CHECK(core_getJudgement(5) == true);
	core_setJudgement(5, false);
	core_setHitFlag(5, true);
	CHECK(core_getJudgeState(5) == 2);
	CHECK(core_getJudgement(5) == false && core_getHitFlag(5) == true);
	// Out of range.
	CHECK(core_getJudgeState(-1) == 0);
	CHECK(core_getJudgeState(20) == 0);

	// Bits stay attached to their notes across an insert below them.
	core_setJudgement(10, true);
	core_setHitFlag(10, true);
	core_insertNoteAtId(3, 0.025, 0.0, 0, 0, 0);
	CHECK(core_getLength() == 21);
	CHECK(core_getJudgeState(11) == 3);
	CHECK(core_getJudgeState(10) == 0);
	core_removeNote(0);
	CHECK(core_getLength() == 20);
	CHECK(core_getJudgeState(10) == 3);

	// New inserted notes start unjudged; the judged note shifts up again.
	core_insertNoteAtId(4, 0.045, 0.0, 0, 0, 0);
	CHECK(core_getJudgeState(4) == 0);
	CHECK(core_getJudgeState(11) == 3);

	// Clear zeroes only active/open units.
	core_clearJudgements();
	CHECK(core_getJudgeState(11) == 0);
	CHECK(core_getJudgeState(4) == 0);

	// Persistence is not part of judgement state: reload starts clean.
	core_setJudgement(2, true);
	CHECK(core_saveChart());
	core_destroyChart();
	core_loadChart(path);
	CHECK(core_getLength() == 21);
	CHECK(core_getJudgeState(2) == 0);
	core_destroyChart();
	std::remove(path);
}

static void testEditorOps() {
	const char* path = "core_fvc6_editor.fvc";
	std::remove(path);
	core_createChart(path);
	std::vector<Rec> ref;
	auto add = [&](double pos, double dur, uint32_t idx, uint32_t type, uint32_t lane) {
		Rec r; r.pos = pos; r.dur = dur; r.idx = idx; r.type = type; r.lane = lane;
		ref.push_back(r);
		return core_addNote(pos, dur, idx, type, lane);
	};
	int64_t id0 = add(0.0, 0.0, 0, 0, 0);
	CHECK(id0 == 0);
	int64_t id1 = add(0.25, 0.125, 1, 1, 1);
	int64_t id2 = add(0.5, 0.0, 2, 0, 0);
	int64_t id3 = add(1.25, 0.5, 3, 2, 1);
	int64_t id4 = add(2.0, 0.0, 0, 1, 0);
	CHECK(core_getLength() == 5);
	CHECK(core_testStore()->shardCount() == 3); // seconds 0, 1, 2
	CHECK(core_testStore()->debugUnitSec(0) == 0 && core_testStore()->debugUnitSec(1) == 1 && core_testStore()->debugUnitSec(2) == 2);

	// Single remove / insertAtId replace (undo of a replace).
	core_removeNote(id1);
	CHECK(core_getLength() == 4);
	Rec r1; r1.pos = 0.25; r1.dur = 0.125; r1.idx = 1; r1.type = 1; r1.lane = 1;
	int64_t back = core_insertNoteAtId(id1, r1.pos, r1.dur, r1.idx, r1.type, r1.lane);
	CHECK(back == id1);
	CHECK(core_getLength() == 5);
	CHECK(core_getNote_pos(id1) == 0.25);
	CHECK(core_getNote_pos(id2) == 0.5);
	// insert at the end (id == length) appends on its second.
	int64_t endId = core_insertNoteAtId(core_getLength(), 7.5, 0.0, 1, 0, 0);
	CHECK(endId == 5);
	CHECK(core_getNote_pos(5) == 7.5);
	core_removeNote(5);
	CHECK(core_getLength() == 5);

	// ---- Bulk addNotes: exact final ids + ranges ----
	core_stageNote(5.25, 0.0, 2, 0, 1);
	core_stageNote(-2.5, 0.0, 1, 1, 0);
	core_stageNote(0.25, 0.0, 3, 2, 1); // duplicate position with id1, sorts after existing ties
	core_stageNote(5.25, 0.25, 0, 0, 0);
	int64_t added = core_addNotes();
	CHECK(added == 4);
	CHECK(core_getLength() == 9);
	int32_t rc = core_getAddedRangeCount();
	CHECK(rc >= 1);
	int64_t rangeTotal = 0;
	for (int32_t k = 0; k < rc; ++k) {
		const int64_t lo = core_getAddedRangeLo(k);
		const int64_t hi = core_getAddedRangeHi(k);
		CHECK(lo >= 0 && hi >= lo && hi < core_getLength());
		rangeTotal += hi - lo + 1;
	}
	CHECK(rangeTotal == 4);
	// Read back what landed at those ids and compare multiset with staged.
	std::vector<Rec> staged = {
		{5.25, 0.0, 2, 0, 1}, {-2.5, 0.0, 1, 1, 0}, {0.25, 0.0, 3, 2, 1}, {5.25, 0.25, 0, 0, 0}
	};
	std::vector<Rec> addedBack;
	for (int32_t k = 0; k < rc; ++k) {
		for (int64_t id = core_getAddedRangeLo(k); id <= core_getAddedRangeHi(k); ++id) {
			Rec r;
			CHECK(readFields(id, r));
			addedBack.push_back(r);
		}
	}
	CHECK(multisetEq(addedBack, staged));
	CHECK(core_testStore()->isSorted());
	// New seconds were inserted in sorted unit order.
	CHECK(core_testStore()->debugUnitSec(0) == -3); // floor(-2.5) = -3
	CHECK(core_testStore()->debugUnitSec(core_testStore()->shardCount() - 1) == 5);

	// ---- Removal snapshot + undo ----
	// Stage a normalized-looking messy range set around ids 1..3.
	core_stageRemovalRange(3, 3);
	core_stageRemovalRange(1, 2);
	int32_t snap = core_captureRemovalSnapshot();
	CHECK(snap >= 0);
	int64_t removed = core_removeNotesFromRangeArray();
	CHECK(removed == 3);
	CHECK(core_getLength() == 6);
	int64_t reAdded = core_replayRemovalSnapshot(snap);
	CHECK(reAdded == 3);
	CHECK(core_getLength() == 9);
	CHECK(core_testStore()->isSorted());
	core_dropRemovalSnapshot(snap);

	// ---- Mirror (in place, involution) ----
	std::vector<Rec> beforeMirror = readAllFromCore();
	core_stageMirrorRange(0, core_getLength() - 1);
	int64_t flipped = core_mirrorNotesFromSelectionRanges(0, 3);
	CHECK(flipped == core_getLength());
	for (int64_t i = 0; i < core_getLength(); ++i) {
		Rec a;
		CHECK(readFields(i, a));
		CHECK(a.pos == beforeMirror[(size_t)i].pos && a.dur == beforeMirror[(size_t)i].dur);
		CHECK(a.idx == (uint32_t)(3 - beforeMirror[(size_t)i].idx));
	}
	core_stageMirrorRange(0, core_getLength() - 1);
	CHECK(core_mirrorNotesFromSelectionRanges(0, 3) == core_getLength());
	CHECK(multisetEq(readAllFromCore(), beforeMirror));

	// ---- Shift (in place, wrap, inverse delta) ----
	std::vector<Rec> beforeShift = readAllFromCore();
	core_stageShiftRange(0, core_getLength() - 1);
	CHECK(core_shiftNotesFromSelectionRanges(1, 1, 4, 2) == core_getLength());
	for (int64_t i = 0; i < core_getLength(); ++i) {
		Rec a;
		CHECK(readFields(i, a));
		const Rec& b = beforeShift[(size_t)i];
		CHECK(a.pos == b.pos && a.dur == b.dur && a.type == b.type);
		CHECK(a.idx == (b.idx + 1) % 4);
		CHECK(a.lane == (b.lane + 1) % 2);
	}
	core_stageShiftRange(0, core_getLength() - 1);
	CHECK(core_shiftNotesFromSelectionRanges(3, 1, 4, 2) == core_getLength());
	CHECK(multisetEq(readAllFromCore(), beforeShift));

	// ---- Clipboard copy/paste ----
	Rec src0, src1;
	CHECK(readFields(0, src0));
	CHECK(readFields(1, src1));
	core_stageClipboardRange(0, 1);
	CHECK(core_clipboardCopy() == 2);
	CHECK(core_clipboardCount() == 2);
	CHECK(core_clipboardHas());
	const int64_t lenBeforePaste = core_getLength();
	const double anchor = 20.0;
	const double clipBase = src0.pos < src1.pos ? src0.pos : src1.pos;
	const Rec& clipAnchor = src0.pos < src1.pos ? src0 : src1;
	const Rec& clipOther = src0.pos < src1.pos ? src1 : src0;
	int64_t pasted = core_clipboardPaste(anchor, 1, 1, 4, 2);
	CHECK(pasted == 2);
	CHECK(core_getLength() == lenBeforePaste + 2);
	CHECK(core_getAddedRangeCount() >= 1);
	// The copied notes land at anchorPos + (copiedPos - earliestCopiedPos).
	{
		Rec a, b;
		CHECK(readFields(lenBeforePaste, a));
		CHECK(readFields(lenBeforePaste + 1, b));
		CHECK(a.pos == anchor); // earliest copied note lands on the anchor
		CHECK(b.pos == anchor + (clipOther.pos - clipBase));
		CHECK(a.dur == clipAnchor.dur && b.dur == clipOther.dur);
		// Index/lane wrap from the anchor slot (originIndex 1, originLane 1).
		const uint32_t expIdx = (uint32_t)(((1 + (int)clipAnchor.idx - (int)clipAnchor.idx) % 4 + 4) % 4);
		const uint32_t expLane = (uint32_t)(((1 + (int)clipAnchor.lane - (int)clipAnchor.lane) % 2 + 2) % 2);
		CHECK(a.idx == expIdx && a.lane == expLane);
		const uint32_t expIdx2 = (uint32_t)(((1 + (int)clipOther.idx - (int)clipAnchor.idx) % 4 + 4) % 4);
		const uint32_t expLane2 = (uint32_t)(((1 + (int)clipOther.lane - (int)clipAnchor.lane) % 2 + 2) % 2);
		CHECK(b.idx == expIdx2 && b.lane == expLane2);
	}
	// Pasting again at the same anchor skips occupied slots: no duplicates.
	int64_t pastedAgain = core_clipboardPaste(anchor, 1, 1, 4, 2);
	CHECK(pastedAgain == 0);
	core_clipboardClear();
	CHECK(!core_clipboardHas());
	CHECK(core_clipboardCount() == 0);

	// ---- Slot queries ----
	core_stageClipboardRange(0, 0);
	CHECK(core_clipboardCopy() == 1);
	core_clipboardClear();
	{
		Rec a;
		CHECK(readFields(2, a)); // note at pos 0.5
		CHECK(core_findNoteAt((int)a.idx, (int)a.lane, a.pos, 0) == 2);
		CHECK(core_findNoteAtSlot((int)a.idx, (int)a.lane, a.pos) == 2);
		CHECK(core_findNoteAt((int)a.idx, (int)(a.lane ^ 1), a.pos, 0) == -1);
		// findNoteNear around this note's position finds the note itself (distance 0).
		CHECK(core_findNoteNear((int)a.idx, (int)a.lane, a.pos, 0.2, 2) == 2);
		const int64_t nearCount = core_findNotesNear((int)a.idx, (int)a.lane, a.pos, 0.001, 0);
		CHECK(nearCount >= 1);
		bool foundSelf = false;
		for (int64_t k = 0; k < nearCount; ++k) if (core_getRangeNoteAt((int32_t)k) == 2) foundSelf = true;
		CHECK(foundSelf);
	}
	// getNotesFromRange: every note of (lane 0, index 0) in the full chart.
	{
		const int64_t cnt2 = core_getNotesFromRange(2, 0, 0, 0, core_getLength() - 1);
		std::vector<int64_t> ids;
		for (int64_t k = 0; k < cnt2; ++k) ids.push_back(core_getRangeNoteAt((int32_t)k));
		CHECK(cnt2 >= 2);
		for (int64_t id : ids) {
			Rec a;
			CHECK(readFields(id, a));
			CHECK(a.idx == 0 && a.lane == 0);
		}
		for (int64_t id : ids) {
			bool has = false;
			for (int64_t k = 0; k < cnt2; ++k) if (ids[(size_t)k] == id) has = true;
			CHECK(has);
		}
	}

	// ---- Save / load after edits ----
	std::vector<Rec> finalRef = readAllFromCore();
	CHECK(core_saveChart());
	core_destroyChart();
	core_loadChart(path);
	CHECK(core_getLength() == (int64_t)finalRef.size());
	CHECK(multisetEq(readAllFromCore(), finalRef));
	// Streaming works on the reloaded (raw, cold) chart too.
	CHECK(core_timePrepare(0.0, 1.0, 0.0) == 1);
	int64_t streamCount = 0;
	while (core_timeNext()) ++streamCount;
	int64_t expectedCount = 0;
	for (const auto& rr : finalRef) if (rr.pos >= 0.0 && rr.pos < 1.0) ++expectedCount;
	CHECK(streamCount == expectedCount);
	core_destroyChart();
	std::remove(path);
}

static void testRandomEditorStress() {
	const char* path = "core_fvc6_stress.fvc";
	std::remove(path);
	core_createChart(path);
	std::mt19937 rng(12345);
	std::vector<Rec> ref;
	auto pickPos = [&]() -> double {
		// Unique positions on a 0.002 s grid across seconds 0..3.
		for (int tries = 0; tries < 10000; ++tries) {
			const double p = (double)(rng() % 1500) * 0.002;
			bool clash = false;
			for (const auto& r : ref) if (r.pos == p) { clash = true; break; }
			if (!clash) return p;
		}
		return 0.0;
	};
	auto sortRef = [&]() { std::sort(ref.begin(), ref.end(), [](const Rec& a, const Rec& b) { return a.pos < b.pos; }); };
	auto addRec = [&](const Rec& r) -> int64_t {
		const int64_t id = core_addNote(r.pos, r.dur, r.idx, r.type, r.lane);
		ref.push_back(r);
		sortRef();
		return id;
	};
	// Initial 30 notes.
	for (int i = 0; i < 30; ++i) {
		Rec r;
		const int k = (int)ref.size();
		r.pos = (double)k * 0.01;
		r.dur = (i % 6 == 0) ? 0.2 : 0.0;
		r.idx = (uint32_t)(i % 4);
		r.type = (uint32_t)(i % 3);
		r.lane = (uint32_t)(i % 2);
		addRec(r);
	}
	auto verify = [&]() {
		CHECK(core_getLength() == (int64_t)ref.size());
		CHECK(core_testStore()->isSorted());
		// Compare exact order (unique positions).
		for (int64_t i = 0; i < core_getLength(); ++i) {
			Rec a;
			if (!readFields(i, a) || !recEq(a, ref[(size_t)i])) {
				std::printf("  mismatch at id %lld\n", (long long)i);
				CHECK(false);
				return;
			}
		}
	};
	verify();
	for (int step = 0; step < 4000; ++step) {
		const int op = rng() % 100;
		if (op < 30) { // addNote
			Rec r;
			r.pos = pickPos();
			r.dur = (rng() % 5 == 0) ? 0.125 : 0.0;
			r.idx = (uint32_t)(rng() % 8);
			r.type = (uint32_t)(rng() % 5);
			r.lane = (uint32_t)(rng() % 3);
			const int64_t got = addRec(r);
			// Expected id: lower_bound position.
			int64_t expect = 0;
			while (expect < (int64_t)ref.size() && ref[(size_t)expect].pos < r.pos) ++expect;
			CHECK(got == expect);
		} else if (op < 50 && !ref.empty()) { // removeNote
			const int64_t id = (int64_t)(rng() % (uint32_t)ref.size());
			core_removeNote(id);
			ref.erase(ref.begin() + (long)id);
		} else if (op < 62 && ref.size() < 140) { // bulk addNotes
			const int cnt = 1 + (int)(rng() % 4);
			std::vector<Rec> staged;
			for (int k = 0; k < cnt; ++k) {
				Rec r;
				bool used = false;
				for (int tries = 0; tries < 50 && !used; ++tries) {
					r.pos = pickPos();
					used = true;
					for (const auto& s : staged) if (s.pos == r.pos) { used = false; break; }
				}
				if (!used) continue;
				r.dur = (rng() % 4 == 0) ? 0.25 : 0.0;
				r.idx = (uint32_t)(rng() % 4);
				r.type = (uint32_t)(rng() % 4);
				r.lane = (uint32_t)(rng() % 2);
				staged.push_back(r);
				core_stageNote(r.pos, r.dur, r.idx, r.type, r.lane);
			}
			const int64_t gotAdded = core_addNotes();
			CHECK(gotAdded == (int64_t)staged.size());
			// Verify added ranges cover exactly staged notes.
			std::vector<Rec> back;
			for (int32_t k = 0; k < core_getAddedRangeCount(); ++k)
				for (int64_t id = core_getAddedRangeLo(k); id <= core_getAddedRangeHi(k); ++id) {
					Rec a;
					CHECK(readFields(id, a));
					back.push_back(a);
				}
			CHECK(multisetEq(back, staged));
			for (const auto& s : staged) ref.push_back(s);
			sortRef();
		} else if (op < 72 && ref.size() > 4) { // bulk remove range(s)
			const int64_t len = (int64_t)ref.size();
			int64_t a = (int64_t)(rng() % (uint32_t)len);
			int64_t b = a + (int64_t)(rng() % 3);
			if (b >= len) b = len - 1;
			int64_t c = (int64_t)(rng() % (uint32_t)len);
			int64_t d = c + (int64_t)(rng() % 3);
			if (d >= len) d = len - 1;
			core_stageRemovalRange(a, b);
			core_stageRemovalRange(c, d);
			std::vector<bool> kill((size_t)len, false);
			for (int64_t i = a; i <= b; ++i) kill[(size_t)i] = true;
			for (int64_t i = c; i <= d; ++i) kill[(size_t)i] = true;
			int64_t killCount = 0;
			for (bool k : kill) if (k) ++killCount;
			const int64_t got = core_removeNotesFromRangeArray();
			CHECK(got == killCount);
			std::vector<Rec> next;
			for (size_t i = 0; i < ref.size(); ++i) if (!kill[i]) next.push_back(ref[i]);
			ref.swap(next);
			CHECK(core_getLength() == (int64_t)ref.size());
		} else if (op < 82 && !ref.empty()) { // mirror
			const int64_t len = (int64_t)ref.size();
			const int64_t a = (int64_t)(rng() % (uint32_t)len);
			const int64_t b = a + (int64_t)(rng() % (uint32_t)(len - a));
			const int32_t lo = (int32_t)(rng() % 8);
			const int32_t hi = lo + (int32_t)(rng() % 8);
			core_stageMirrorRange(a, b);
			CHECK(core_mirrorNotesFromSelectionRanges(lo, hi) == b - a + 1);
			for (int64_t i = a; i <= b; ++i)
				ref[(size_t)i].idx = (uint32_t)((int64_t)lo + hi - (int64_t)ref[(size_t)i].idx);
		} else if (op < 90 && !ref.empty()) { // shift
			const int64_t len = (int64_t)ref.size();
			const int64_t a = (int64_t)(rng() % (uint32_t)len);
			const int64_t b = a + (int64_t)(rng() % (uint32_t)(len - a));
			const int32_t di = (int32_t)(rng() % 7) - 3;
			const int32_t dl = (int32_t)(rng() % 5) - 2;
			const int32_t mania = 1 + (int32_t)(rng() % 6);
			const int32_t lanes = 1 + (int32_t)(rng() % 4);
			core_stageShiftRange(a, b);
			CHECK(core_shiftNotesFromSelectionRanges(di, dl, mania, lanes) == b - a + 1);
			for (int64_t i = a; i <= b; ++i) {
				int64_t idx = ((int64_t)ref[(size_t)i].idx + di) % mania;
				if (idx < 0) idx += mania;
				int64_t lane = ((int64_t)ref[(size_t)i].lane + dl) % lanes;
				if (lane < 0) lane += lanes;
				ref[(size_t)i].idx = (uint32_t)idx;
				ref[(size_t)i].lane = (uint32_t)lane;
			}
		} else { // bounds query check
			if (!ref.empty()) {
				const double t = ((double)(rng() % 3000) * 0.001);
				int64_t lb = 0;
				while (lb < (int64_t)ref.size() && ref[(size_t)lb].pos < t) ++lb;
				int64_t ub = lb;
				while (ub < (int64_t)ref.size() && ref[(size_t)ub].pos == t) ++ub;
				CHECK(core_lowerBoundPos(t) == lb);
				CHECK(core_upperBoundPos(t) == ub);
			}
		}
		if ((step % 100) == 99) {
			verify();
			if (gFailures) break;
			// Save/reload at the halfway mark and continue on raw shards.
			if (step == 1999) {
				CHECK(core_saveChart());
				core_destroyChart();
				core_loadChart(path);
				verify();
			}
		}
	}
	verify();
	if (!gFailures) {
		CHECK(core_saveChart());
		core_destroyChart();
		core_loadChart(path);
		verify();
		// time streaming still agrees with the reference after all edits
		CHECK(core_timePrepare(0.0, 3.0, 0.0) == 1);
		int64_t n = 0;
		while (core_timeNext()) ++n;
		int64_t expected = 0;
		for (const auto& r : ref) if (r.pos >= 0.0 && r.pos < 3.0) ++expected;
		CHECK(n == expected);
	}
	core_destroyChart();
	std::remove(path);
}

// Re-entrant reads between timeNext() calls must not invalidate the cursor
// when the shared 4-entry block cache evicts the cursor's decoded block.
static void testCursorReentry() {
	const char* path = "core_reentry.fvc";
	std::remove(path);
	core_createChart(path);
	for (int s = 0; s < 6; ++s)
		for (int k = 0; k < 8; ++k)
			core_addNote((double)s + (double)k * 0.05, 0.0, (uint32_t)(k % 4), 0, (uint32_t)(s % 2));
	CHECK(core_getLength() == 48);
	CHECK(core_saveChart());
	core_destroyChart();
	core_loadChart(path);
	CHECK(core_getLength() == 48);
	CHECK(core_timePrepare(0.0, 6.0, 0.0) == 1);
	int64_t got = 0;
	bool ok = true;
	while (core_timeNext()) {
		const double p = core_timePos();
		const int64_t id = core_timeId();
		const double sec = std::floor(p);
		const int64_t expectId = (int64_t)sec * 8 + (int64_t)std::llround((p - sec) / 0.05);
		if (!(p >= 0.0 && p < 6.0) || id != expectId || id != got) ok = false;
		// Read notes from 5 other shards: the 4-entry cache evicts the
		// block the cursor is streaming.
		for (int s = 1; s <= 5; ++s) {
			double pp = 0.0, dd = 0.0; uint64_t kk = 0;
			const int64_t rid = (id + (int64_t)s * 8) % 48;
			if (!core_getNoteFields(rid, pp, dd, kk)) ok = false;
		}
		++got;
	}
	CHECK(ok);
	CHECK(got == 48);
	core_destroyChart();
	std::remove(path);
}

static void testZeroAllocReads() {
	const char* path = "core_fvc6_zeroalloc.fvc";
	std::remove(path);
	std::vector<ChartNote> notes;
	notes.reserve(300256);
	// First shard: a small block. Second shard: a single 300,000-note block
	// with a seek checkpoint, covering both cursor paths.
	for (int i = 0; i < 256; ++i) {
		notes.push_back(packNote((double)i / 512.0, (i % 8 == 3) ? 0.125 : 0.0,
			(uint32_t)(i % 4), (uint32_t)((i / 4) % 2), (uint32_t)(i % 2)));
	}
	const double step = std::ldexp(1.0, -19);
	for (int i = 0; i < 300000; ++i) {
		notes.push_back(packNote(1.0 + (double)i * step, (i % 8 == 3) ? 0.125 : 0.0,
			(uint32_t)(i % 4), (uint32_t)((i / 4) % 2), (uint32_t)(i % 2)));
	}
	// Self-check both trackers: encoding uses C++ new and zstd C malloc.
	testAllocReset();
	chartTestZstdAllocsReset();
	testAllocEnable(true);
	chartTestZstdAllocsEnable(true);
	const bool wrote = writeChartFile(path, notes);
	testAllocEnable(false);
	chartTestZstdAllocsEnable(false);
	CHECK(wrote);
	CHECK(gTestAllocCalls.load() > 0);
	CHECK(chartTestZstdAllocCalls() > 0);
	const int64_t total = (int64_t)notes.size();
	core_loadChart(path);
	CHECK(core_testStore() != nullptr && core_testStore()->debugFileBytesSize() > 0);
	CHECK(core_testStore()->shardCount() == 2);
	CHECK(core_testStore()->debugOpenUnitCount() == 0);
	CHECK(core_getLength() == total);

	// Point reads: sequential across both blocks plus random re-seeks.
	testAllocReset();
	chartTestZstdAllocsReset();
	testAllocEnable(true);
	chartTestZstdAllocsEnable(true);
	double posSum = 0.0;
	bool pointOk = true;
	for (int64_t i = 0; i < total; ++i) {
		const int64_t kind = core_getNoteFields3(i);
		const double p = core_getNoteFieldsPos();
		const double d = core_getNoteFieldsDur();
		posSum += p;
		if (std::memcmp(&p, &notes[(size_t)i].pos, 8) != 0
				|| std::memcmp(&d, &notes[(size_t)i].dur, 8) != 0
				|| (uint64_t)kind != chart_kindOf(notes[(size_t)i])) pointOk = false;
	}
	for (int i = 0; i < 32; ++i) {
		const int64_t id = (int64_t)((uint64_t)i * 7919u % (uint64_t)total);
		const int64_t kind = core_getNoteFields3(id);
		const double p = core_getNoteFieldsPos();
		const double d = core_getNoteFieldsDur();
		if (std::memcmp(&p, &notes[(size_t)id].pos, 8) != 0
				|| std::memcmp(&d, &notes[(size_t)id].dur, 8) != 0
				|| (uint64_t)kind != chart_kindOf(notes[(size_t)id])) pointOk = false;
	}
	testAllocEnable(false);
	chartTestZstdAllocsEnable(false);
	CHECK(gTestAllocCalls.load() == 0);
	CHECK(gTestAllocBytes.load() == 0);
	CHECK(chartTestZstdAllocCalls() == 0);
	CHECK(chartTestZstdAllocBytes() == 0);
	CHECK(pointOk);
	CHECK(posSum > 0.0);

	// Bounds queries.
	testAllocReset();
	chartTestZstdAllocsReset();
	testAllocEnable(true);
	chartTestZstdAllocsEnable(true);
	int64_t lb0 = 0, ub0 = 0, lb1 = 0, ub1 = 0;
	for (int i = 0; i < 32; ++i) {
		double target = (double)i * 0.05;
		lb0 = core_lowerBoundPos(target);
		ub0 = core_upperBoundPos(target);
	}
	lb1 = core_lowerBoundPos(1.0);
	ub1 = core_upperBoundPos(1.0);
	testAllocEnable(false);
	chartTestZstdAllocsEnable(false);
	CHECK(gTestAllocCalls.load() == 0);
	CHECK(gTestAllocBytes.load() == 0);
	CHECK(chartTestZstdAllocCalls() == 0);
	CHECK(chartTestZstdAllocBytes() == 0);
	CHECK(lb0 >= 0 && ub0 >= 0);
	CHECK(lb1 == 256);
	CHECK(ub1 == 257);

	// Time streaming across the small block, the large block, and the shard
	// boundary.
	testAllocReset();
	chartTestZstdAllocsReset();
	testAllocEnable(true);
	chartTestZstdAllocsEnable(true);
	const bool streamPrepared = core_timePrepare(0.0, 2.0, 0.0) == 1;
	int64_t streamed = 0;
	double lastPos = -1.0;
	bool sorted = true;
	bool streamOk = true;
	while (core_timeNext()) {
		const double p = core_timePos();
		const double d = core_timeDur();
		const int64_t id = core_timeId();
		const int64_t kind = core_timeKind();
		if (p < lastPos) sorted = false;
		lastPos = p;
		if (streamed >= total || id != streamed
				|| std::memcmp(&p, &notes[(size_t)streamed].pos, 8) != 0
				|| std::memcmp(&d, &notes[(size_t)streamed].dur, 8) != 0
				|| (uint64_t)kind != chart_kindOf(notes[(size_t)streamed])) streamOk = false;
		++streamed;
	}
	testAllocEnable(false);
	chartTestZstdAllocsEnable(false);
	CHECK(gTestAllocCalls.load() == 0);
	CHECK(gTestAllocBytes.load() == 0);
	CHECK(chartTestZstdAllocCalls() == 0);
	CHECK(chartTestZstdAllocBytes() == 0);
	CHECK(streamPrepared);
	CHECK(streamed == total);
	CHECK(sorted);
	CHECK(streamOk);

	// skipGap streaming must also stay allocation-free.
	testAllocReset();
	chartTestZstdAllocsReset();
	testAllocEnable(true);
	chartTestZstdAllocsEnable(true);
	CHECK(core_timePrepare(0.0, 2.0, 0.000005) == 1);
	int64_t skippedCount = 0;
	while (core_timeNext()) ++skippedCount;
	testAllocEnable(false);
	chartTestZstdAllocsEnable(false);
	CHECK(gTestAllocCalls.load() == 0);
	CHECK(gTestAllocBytes.load() == 0);
	CHECK(chartTestZstdAllocCalls() == 0);
	CHECK(chartTestZstdAllocBytes() == 0);
	CHECK(skippedCount > 0 && skippedCount < total);

	// Mid-block timePrepare seek (uses a checkpoint inside the large block).
	testAllocReset();
	chartTestZstdAllocsReset();
	testAllocEnable(true);
	chartTestZstdAllocsEnable(true);
	const double midStart = 1.0 + (double)150000 * step;
	CHECK(core_timePrepare(midStart, 2.0, 0.0) == 1);
	int64_t midCount = 0;
	bool midOk = true;
	double midLast = -1.0;
	while (core_timeNext()) {
		const double p = core_timePos();
		if (p < midStart || p < midLast) midOk = false;
		midLast = p;
		++midCount;
	}
	testAllocEnable(false);
	chartTestZstdAllocsEnable(false);
	CHECK(gTestAllocCalls.load() == 0);
	CHECK(gTestAllocBytes.load() == 0);
	CHECK(chartTestZstdAllocCalls() == 0);
	CHECK(chartTestZstdAllocBytes() == 0);
	CHECK(midCount == 150000);
	CHECK(midOk);

	// Judgement reads stay allocation-free and do not allocate dense bitsets.
	testAllocReset();
	chartTestZstdAllocsReset();
	testAllocEnable(true);
	chartTestZstdAllocsEnable(true);
	int st0 = core_getJudgeState(123);
	bool j0 = core_getJudgement(123);
	bool h0 = core_getHitFlag(123);
	testAllocEnable(false);
	chartTestZstdAllocsEnable(false);
	CHECK(gTestAllocCalls.load() == 0);
	CHECK(gTestAllocBytes.load() == 0);
	CHECK(chartTestZstdAllocCalls() == 0);
	CHECK(chartTestZstdAllocBytes() == 0);
	CHECK(st0 == 0 && !j0 && !h0);

	// Writing a flag allocates only sparse pages, not a whole-shard bitset.
	testAllocReset();
	testAllocEnable(true);
	core_setJudgement(123, true);
	core_setHitFlag(123, true);
	testAllocEnable(false);
	CHECK(gTestAllocBytes.load() < 16384);
	testAllocReset();
	chartTestZstdAllocsReset();
	testAllocEnable(true);
	chartTestZstdAllocsEnable(true);
	int st1 = core_getJudgeState(123);
	bool j1 = core_getJudgement(123);
	bool h1 = core_getHitFlag(123);
	testAllocEnable(false);
	chartTestZstdAllocsEnable(false);
	CHECK(gTestAllocCalls.load() == 0);
	CHECK(gTestAllocBytes.load() == 0);
	CHECK(chartTestZstdAllocCalls() == 0);
	CHECK(chartTestZstdAllocBytes() == 0);
	CHECK(st1 == 3 && j1 && h1);

	// Reads stream straight from the compressed RAM bytes; no unit was opened
	// and no raw note array was allocated.
	CHECK(core_testStore()->debugOpenUnitCount() == 0);
	CHECK(core_testStore()->debugFileBytesSize() > 0);

	core_destroyChart();
	std::remove(path);
}

static int scanFieldHeaderForTest(const uint8_t* p, size_t len, uint64_t& dc,
		uint64_t& pre, uint64_t& per) {
	dc = pre = per = 0;
	if (!p || len < 2) return -1;
	const int mode = p[0];
	if (mode != 1 && mode != 2) return mode;
	size_t pos = 1;
	auto getVarint = [&](uint64_t& v) -> bool {
		v = 0; int shift = 0;
		for (;;) {
			if (pos >= len) return false;
			const uint8_t c = p[pos++];
			if (shift < 64) v |= (uint64_t)(c & 0x7F) << shift;
			if ((c & 0x80) == 0) return true;
			shift += 7;
			if (shift > 70) return false;
		}
	};
	if (!getVarint(dc) || dc > (uint64_t)(len - pos) / 32u) return -1;
	pos += (size_t)dc * 32u;
	if (mode == 1) return 1;
	if (!getVarint(pre)) return -1;
	for (uint64_t i = 0; i < pre; ++i) { uint64_t idx = 0; if (!getVarint(idx)) return -1; }
	if (!getVarint(per)) return -1;
	for (uint64_t i = 0; i < per; ++i) { uint64_t idx = 0; if (!getVarint(idx)) return -1; }
	return 2;
}

static void testZeroAllocWideDictReads() {
	const char* path = "core_fvc6_wide_dict.fvc";
	std::remove(path);
	// 280 field commands (1120 notes) with over 64 distinct delta commands
	// so the encoder picks dictionary form with a large dictionary.
	uint32_t groups[81][4];
	for (uint32_t g = 0; g < 81; ++g) {
		uint32_t v = g;
		for (int e = 0; e < 4; ++e) { groups[g][e] = v % 3u; v /= 3u; }
	}
	std::vector<ChartNote> notes;
	notes.reserve(1120);
	uint32_t typeVal = 0, indexVal = 0;
	for (uint32_t cmd = 0; cmd < 280; ++cmd) {
		const uint32_t* tg = groups[cmd % 70u];
		const uint32_t* ig = cmd < 70u ? groups[cmd] : groups[70u + (cmd & 1u)];
		for (int e = 0; e < 4; ++e) {
			typeVal += tg[e];
			indexVal += ig[e];
			const uint32_t local = cmd * 4u + (uint32_t)e;
			const double pos = (double)local / 4096.0;
			notes.push_back(packNote(pos, 0.0, indexVal, typeVal, 0u));
		}
	}
	const std::vector<uint8_t> bytes = fvc6::encodeFile(notes);
	CHECK(!bytes.empty());
	{
		uint32_t sc = 0; uint64_t tn = 0;
		CHECK(fvc6::parseFile(bytes.data(), bytes.size(), sc, tn));
		CHECK(sc == 1 && tn == notes.size());
		bool sawBigDict = false;
		for (uint32_t s = 0; s < sc; ++s) {
			fvc6::DirEntry d;
			fvc6::dirEntryAt(bytes.data(), s, d);
			std::vector<fvc6::ShardBlockRef> blocks;
			CHECK(fvc6::parseShardBlocks(bytes.data() + d.payloadOffset, d.payloadBytes, blocks));
			for (const auto& br : blocks) {
				const uint8_t* bp = bytes.data() + d.payloadOffset + br.offset;
				const size_t hdr = fvc6::kBlockHeaderBytes;
				const uint32_t l0 = fvc6::u32At(bp + 32), l1 = fvc6::u32At(bp + 36), l2 = fvc6::u32At(bp + 40);
				const uint8_t* fieldP[3] = { bp + hdr, bp + hdr + l0, bp + hdr + l0 + l1 };
				const size_t fieldL[3] = { l0, l1, l2 };
				for (int f = 0; f < 3; ++f) {
					uint64_t dc = 0, pre = 0, per = 0;
					const int m = scanFieldHeaderForTest(fieldP[f], fieldL[f], dc, pre, per);
					if ((m == 1 || m == 2) && dc > 64) sawBigDict = true;
				}
			}
		}
		CHECK(sawBigDict);
	}
	CHECK(writeChartFile(path, notes));
	core_loadChart(path);
	CHECK(core_testStore() != nullptr && core_testStore()->debugFileBytesSize() > 0);
	CHECK(core_testStore()->debugOpenUnitCount() == 0);
	CHECK(core_getLength() == (int64_t)notes.size());

	// Tracked point reads, bounds and streaming over the wide-dictionary block.
	testAllocReset();
	chartTestZstdAllocsReset();
	testAllocEnable(true);
	chartTestZstdAllocsEnable(true);
	bool readOk = true;
	for (size_t i = 0; i < notes.size(); ++i) {
		Rec r;
		if (!readFields((int64_t)i, r) || !recEq(r, recFromNote(notes[i]))) { readOk = false; break; }
	}
	CHECK(core_lowerBoundPos(notes[500].pos) == 500);
	CHECK(core_upperBoundPos(notes[500].pos) == 501);
	CHECK(core_timePrepare(notes[600].pos, notes.back().pos + 1.0, 0.0) == 1);
	int64_t timed = 0;
	while (core_timeNext()) {
		const double p = core_timePos();
		if (timed < (int64_t)(notes.size() - 600) && p != notes[(size_t)(600 + timed)].pos) readOk = false;
		++timed;
	}
	CHECK(timed == (int64_t)(notes.size() - 600));
	testAllocEnable(false);
	chartTestZstdAllocsEnable(false);
	CHECK(gTestAllocCalls.load() == 0);
	CHECK(gTestAllocBytes.load() == 0);
	CHECK(chartTestZstdAllocCalls() == 0);
	CHECK(chartTestZstdAllocBytes() == 0);
	CHECK(readOk);
	CHECK(core_testStore()->debugOpenUnitCount() == 0);

	core_destroyChart();
	std::remove(path);
}

static void testZeroAllocLaneBlockReads() {
	const char* path = "core_fvc6_lane_blocks.fvc";
	std::remove(path);
	uint32_t groups[81][4];
	for (uint32_t g = 0; g < 81; ++g) {
		uint32_t v = g;
		for (int e = 0; e < 4; ++e) { groups[g][e] = v % 3u; v /= 3u; }
	}
	std::vector<ChartNote> notes;
	notes.reserve(1120);
	uint32_t typeVal = 0, indexVal = 0;
	for (uint32_t cmd = 0; cmd < 280; ++cmd) {
		const uint32_t* tg = groups[cmd % 70u];
		const uint32_t* ig = cmd < 70u ? groups[cmd] : groups[70u + (cmd & 1u)];
		for (int e = 0; e < 4; ++e) {
			typeVal += tg[e];
			indexVal += ig[e];
			const uint32_t local = cmd * 4u + (uint32_t)e;
			const double pos = (double)local / 4096.0;
			notes.push_back(packNote(pos, 0.0, indexVal, typeVal, local % 4u));
		}
	}
	const std::vector<uint8_t> bytes = fvc6::encodeFile(notes);
	CHECK(!bytes.empty());
	{
		uint32_t sc = 0; uint64_t tn = 0;
		CHECK(fvc6::parseFile(bytes.data(), bytes.size(), sc, tn));
		CHECK(sc == 1 && tn == notes.size());
		fvc6::DirEntry d;
		fvc6::dirEntryAt(bytes.data(), 0, d);
		std::vector<fvc6::ShardBlockRef> blocks;
		CHECK(fvc6::parseShardBlocks(bytes.data() + d.payloadOffset, d.payloadBytes, blocks));
		CHECK(blocks.size() == 1 && fvc6::u32At(bytes.data() + d.payloadOffset + blocks[0].offset) == fvc6::kLaneBlockMagic);
	}
	CHECK(writeChartFile(path, notes));
	core_loadChart(path);
	CHECK(core_testStore() != nullptr && core_testStore()->debugFileBytesSize() > 0);
	CHECK(core_testStore()->debugOpenUnitCount() == 0);
	CHECK(core_getLength() == (int64_t)notes.size());
	testAllocReset();
	chartTestZstdAllocsReset();
	testAllocEnable(true);
	chartTestZstdAllocsEnable(true);
	bool readOk = true;
	for (size_t i = 0; i < notes.size(); ++i) {
		Rec r;
		if (!readFields((int64_t)i, r) || !recEq(r, recFromNote(notes[i]))) { readOk = false; break; }
	}
	CHECK(core_lowerBoundPos(notes[500].pos) == 500);
	CHECK(core_upperBoundPos(notes[500].pos) == 501);
	CHECK(core_timePrepare(notes[600].pos, notes.back().pos + 1.0, 0.0) == 1);
	int64_t timed = 0;
	while (core_timeNext()) {
		const double p = core_timePos();
		if (timed < (int64_t)(notes.size() - 600) && p != notes[(size_t)(600 + timed)].pos) readOk = false;
		++timed;
	}
	CHECK(timed == (int64_t)(notes.size() - 600));
	testAllocEnable(false);
	chartTestZstdAllocsEnable(false);
	CHECK(gTestAllocCalls.load() == 0);
	CHECK(gTestAllocBytes.load() == 0);
	CHECK(chartTestZstdAllocCalls() == 0);
	CHECK(chartTestZstdAllocBytes() == 0);
	CHECK(readOk);
	CHECK(core_testStore()->debugOpenUnitCount() == 0);
	core_destroyChart();
	std::remove(path);
}

static void testZeroAllocRleZstdReads() {
	const char* path = "core_fvc6_rle_zstd.fvc";
	std::remove(path);
	std::vector<ChartNote> notes;
	notes.reserve(1121);
	const double unit = 1.0 / 65536.0;
	double pos = 0.0;
	notes.push_back(packNote(0.0, 0.0, 0, 0, 0));
	for (int k = 0; k < 70; ++k) {
		for (int r = 0; r < 16; ++r) {
			pos += (double)(k + 1) * unit;
			notes.push_back(packNote(pos, 0.0, 0, 0, 0));
		}
	}
	const std::vector<uint8_t> bytes = fvc6::encodeFile(notes);
	CHECK(!bytes.empty());
	{
		uint32_t sc = 0; uint64_t tn = 0;
		CHECK(fvc6::parseFile(bytes.data(), bytes.size(), sc, tn));
		CHECK(sc == 1 && tn == notes.size());
		fvc6::DirEntry d;
		fvc6::dirEntryAt(bytes.data(), 0, d);
		std::vector<fvc6::ShardBlockRef> blocks;
		CHECK(fvc6::parseShardBlocks(bytes.data() + d.payloadOffset, d.payloadBytes, blocks));
		CHECK(blocks.size() == 1);
		const uint8_t* bp = bytes.data() + d.payloadOffset + blocks[0].offset;
		fvc6::BlockView v;
		CHECK(v.parse(bp, blocks[0].bytes));
		CHECK(v.posMode == 4);
		fvc6::ZstdByteStream zs;
		zs.reserveWorkspace();
		CHECK(zs.init(v.posP, v.lens[3], (uint64_t)v.n * 12ull + (1ull << 20)));
		fvc6::ByteInput in;
		in.initZstd(&zs);
		uint64_t dc = 0;
		CHECK(in.getVarint(dc) && dc > 64);
	}
	CHECK(writeChartFile(path, notes));
	core_loadChart(path);
	CHECK(core_testStore() != nullptr && core_testStore()->debugFileBytesSize() > 0);
	CHECK(core_testStore()->debugOpenUnitCount() == 0);
	CHECK(core_getLength() == (int64_t)notes.size());
	testAllocReset();
	chartTestZstdAllocsReset();
	testAllocEnable(true);
	chartTestZstdAllocsEnable(true);
	bool readOk = true;
	for (size_t i = 0; i < notes.size(); ++i) {
		Rec r;
		if (!readFields((int64_t)i, r) || !recEq(r, recFromNote(notes[i]))) { readOk = false; break; }
	}
	CHECK(core_lowerBoundPos(notes[700].pos) == 700);
	CHECK(core_upperBoundPos(notes[700].pos) == 701);
	CHECK(core_timePrepare(notes[300].pos, notes.back().pos + 1.0, 0.0) == 1);
	int64_t timed = 0;
	while (core_timeNext()) {
		const double p = core_timePos();
		if (timed < (int64_t)(notes.size() - 300) && p != notes[(size_t)(300 + timed)].pos) readOk = false;
		++timed;
	}
	CHECK(timed == (int64_t)(notes.size() - 300));
	testAllocEnable(false);
	chartTestZstdAllocsEnable(false);
	CHECK(gTestAllocCalls.load() == 0);
	CHECK(gTestAllocBytes.load() == 0);
	CHECK(chartTestZstdAllocCalls() == 0);
	CHECK(chartTestZstdAllocBytes() == 0);
	CHECK(readOk);
	CHECK(core_testStore()->debugOpenUnitCount() == 0);
	core_destroyChart();
	std::remove(path);
}

// Load on the main thread, then do every read kind on a fresh worker thread.
// The reader thread must not allocate any workspace, zstd context or scratch
// vector on its first read after load.
static void testCrossThreadZeroAllocReads() {
	const char* path = "core_fvc6_cross_thread.fvc";
	std::remove(path);
	std::vector<ChartNote> notes;
	notes.reserve(70256);
	for (int i = 0; i < 256; ++i) {
		notes.push_back(packNote((double)i / 512.0, (i % 8 == 3) ? 0.125 : 0.0,
			(uint32_t)(i % 4), (uint32_t)((i / 4) % 2), (uint32_t)(i % 2)));
	}
	const double step = std::ldexp(1.0, -19);
	for (int i = 0; i < 70000; ++i) {
		notes.push_back(packNote(1.0 + (double)i * step, (i % 8 == 3) ? 0.125 : 0.0,
			(uint32_t)(i % 4), (uint32_t)((i / 4) % 2), (uint32_t)(i % 2)));
	}
	CHECK(writeChartFile(path, notes));
	const int64_t total = (int64_t)notes.size();
	core_loadChart(path);
	CHECK(core_testStore() != nullptr && core_testStore()->debugFileBytesSize() > 0);
	CHECK(core_testStore()->debugOpenUnitCount() == 0);
	CHECK(core_getLength() == total);

	struct ReaderResult {
		bool ok = true;
		int64_t streamed = 0;
		int64_t lb = -1, ub = -1;
		int judge = -1;
		unsigned long long calls = 0, bytes = 0, zcalls = 0, zbytes = 0;
	};
	ReaderResult res;
	std::thread reader([&]() {
		testAllocReset();
		chartTestZstdAllocsReset();
		testAllocEnable(true);
		chartTestZstdAllocsEnable(true);
		bool ok = true;
		for (int64_t i = 0; i < total && ok; ++i) {
			Rec r;
			if (!readFields(i, r) || !recEq(r, recFromNote(notes[(size_t)i]))) ok = false;
		}
		res.lb = core_lowerBoundPos(notes[3000].pos);
		res.ub = core_upperBoundPos(notes[3000].pos);
		res.judge = core_getJudgeState(100);
		const bool prep = core_timePrepare(0.0, 2.0, 0.0) == 1;
		int64_t streamed = 0;
		bool sorted = true;
		double lastPos = -1.0;
		while (core_timeNext()) {
			const double p = core_timePos();
			const double d = core_timeDur();
			const int64_t id = core_timeId();
			const int64_t kind = core_timeKind();
			if (streamed >= total || id != streamed
					|| std::memcmp(&p, &notes[(size_t)streamed].pos, 8) != 0
					|| std::memcmp(&d, &notes[(size_t)streamed].dur, 8) != 0
					|| (uint64_t)kind != chart_kindOf(notes[(size_t)streamed])) ok = false;
			if (p < lastPos) sorted = false;
			lastPos = p;
			++streamed;
		}
		res.streamed = streamed;
		if (!prep || streamed != total || !sorted) ok = false;
		testAllocEnable(false);
		chartTestZstdAllocsEnable(false);
		res.ok = ok;
		res.calls = gTestAllocCalls.load();
		res.bytes = gTestAllocBytes.load();
		res.zcalls = chartTestZstdAllocCalls();
		res.zbytes = chartTestZstdAllocBytes();
	});
	reader.join();
	CHECK(res.ok);
	CHECK(res.calls == 0);
	CHECK(res.bytes == 0);
	CHECK(res.zcalls == 0);
	CHECK(res.zbytes == 0);
	CHECK(res.lb == 3000);
	CHECK(res.ub == 3001);
	CHECK(res.judge == 0);
	CHECK(res.streamed == total);
	CHECK(core_testStore()->debugOpenUnitCount() == 0);

	core_destroyChart();
	std::remove(path);
}

static void testSaveCursorSafety() {
	const char* p1 = "core_fvc6_save_cursor.fvc";
	const char* p2 = "core_fvc6_save_cursor_as.fvc";
	std::remove(p1);
	std::remove(p2);
	std::vector<ChartNote> notes;
	for (int i = 0; i < 30; ++i) {
		notes.push_back(packNote((double)i * 0.07, (i % 5 == 0) ? 0.25 : 0.0,
			(uint32_t)(i % 4), (uint32_t)(i % 2), (uint32_t)(i % 2)));
	}
	CHECK(writeChartFile(p1, notes));
	core_loadChart(p1);
	CHECK(core_getLength() == 30);
	CHECK(core_testStore() != nullptr && core_testStore()->debugFileBytesSize() > 0);

	// An active stream cursor and an active sequential point cursor stay valid
	// across a save: the compressed bytes stay in RAM unchanged.
	Rec rr;
	CHECK(readFields(5, rr));
	CHECK(std::fabs(rr.pos - 0.35) < 1e-9);
	CHECK(core_timePrepare(0.0, 3.0, 0.0) == 1);
	CHECK(core_timeNext());
	CHECK(core_saveChart());
	CHECK(core_timeNext());
	CHECK(std::fabs(core_timePos() - 0.07) < 1e-9);
	CHECK(readFields(6, rr));
	CHECK(std::fabs(rr.pos - 0.42) < 1e-9);
	CHECK(core_timePrepare(0.0, 3.0, 0.0) == 1);
	int64_t cnt = 0;
	while (core_timeNext()) ++cnt;
	CHECK(cnt == 30);

	// Save-as to another path with active cursors: the store keeps its RAM
	// bytes and both cursors stay valid.
	CHECK(readFields(7, rr));
	CHECK(core_timePrepare(0.0, 3.0, 0.0) == 1);
	CHECK(core_timeNext());
	CHECK(gReader != nullptr && gReader->saveAs(p2));
	CHECK(core_timeNext());
	CHECK(std::fabs(core_timePos() - 0.07) < 1e-9);
	CHECK(readFields(8, rr));
	CHECK(std::fabs(rr.pos - 0.56) < 1e-9);
	core_addNote(0.05, 0.0, 0, 0, 0);
	CHECK(core_getLength() == 31);
	CHECK(core_saveChart());
	CHECK(core_timePrepare(0.0, 3.0, 0.0) == 1);
	cnt = 0;
	while (core_timeNext()) ++cnt;
	CHECK(cnt == 31);
	core_destroyChart();

	core_loadChart(p1);
	CHECK(core_getLength() == 30);
	core_destroyChart();
	core_loadChart(p2);
	CHECK(core_getLength() == 31);
	CHECK(readFields(1, rr));
	CHECK(std::fabs(rr.pos - 0.05) < 1e-9);
	core_destroyChart();
	std::remove(p1);
	std::remove(p2);
}

static void testDestructorSave() {
	const char* path = "core_fvc6_destructor.fvc";
	std::remove(path);
	std::vector<ChartNote> notes;
	for (int i = 0; i < 20; ++i) {
		notes.push_back(packNote((double)i * 0.1, 0.0,
			(uint32_t)(i % 4), (uint32_t)(i % 2), (uint32_t)(i % 2)));
	}
	CHECK(writeChartFile(path, notes));
	core_loadChart(path);
	CHECK(core_testStore() != nullptr && core_testStore()->debugFileBytesSize() > 0);
	CHECK(core_getLength() == 20);
	core_addNote(5.0, 0.25, 2, 1, 0);
	CHECK(core_getLength() == 21);
	core_destroyChart(); // destructor snapshots, queues; drain writes
	CHECK(ChartSaver::lastWriteOk());
	core_loadChart(path);
	CHECK(core_getLength() == 21);
	CHECK(core_getNote_pos(20) == 5.0);
	CHECK(core_testStore() != nullptr && core_testStore()->debugFileBytesSize() > 0);
	core_destroyChart();
	std::remove(path);
}

int main() {
	testCodecShapes();
	testBlockLimit();
	testCoreSaveLoadAndStream();
	testGapSkipStream();
	testJudgeState();
	testEditorOps();
	testRandomEditorStress();
	testCursorReentry();
	testZeroAllocReads();
	testZeroAllocWideDictReads();
	testZeroAllocLaneBlockReads();
	testZeroAllocRleZstdReads();
	testCrossThreadZeroAllocReads();
	testSaveCursorSafety();
	testDestructorSave();
	std::printf("core_fvc6 tests: %d checks, %d failures\n", gChecks, gFailures);
	return gFailures ? 1 : 0;
}
