// FVC6 codec tests: 4-element NaN/INF field commands, tick-delta + varint
// positions, XOR + byte shuffle + zstd position fallback, per-second shards,
// major-gap-change block finalization and corruption rejection.
#define CHART_FILE_TEST
#define CHART_FILE_NO_TRANSPILER
#include "../src/underlying/data/chart/chart_file_core.cpp"

// Test-only legacy decoder/encoder wrappers. The production core used to
// carry these unused functions and emitted unreferenced-function warnings in
// other builds; they now live only in this codec test translation unit.
namespace fvc6 {
static bool decodeBitPlane(const uint8_t* p, size_t len, size_t n, std::vector<uint8_t>& out) {
	out.assign(n, 0);
	if (n == 0) return len == 0;
	BitPlaneReader r;
	if (!r.init(p, len, n)) return false;
	for (size_t i = 0; i < n; ++i)
		if (!r.next(out[i])) return false;
	return r.finish();
}

static bool decodeFieldStream(const uint8_t* p, size_t len, size_t n, uint32_t startVal,
		uint64_t tag, std::vector<uint32_t>& out) {
	out.assign(n, 0);
	if (n == 0) return len == 0;
	FieldCursor c;
	if (!c.init(p, len, n, startVal, tag)) return false;
	for (size_t i = 0; i < n; ++i)
		if (!c.next(out[i])) return false;
	return c.finish();
}

static bool decodeGapDictRle(const uint8_t* p, size_t len, size_t count, std::vector<uint64_t>& out) {
	out.clear();
	ByteInput in;
	in.initMem(p, len);
	RleDictCursor c;
	if (!c.init(in, (uint64_t)count, true, (uint64_t)count)) return false;
	out.reserve(count);
	for (size_t i = 0; i < count; ++i) {
		uint64_t v = 0;
		if (!c.next(v)) return false;
		out.push_back(v);
	}
	return c.finish();
}

static bool decodeBlock(const uint8_t* p, size_t len, std::vector<ChartNote>& out) {
	out.clear();
	uint32_t bn = 0;
	if (!blockNoteCount(p, len, bn)) return false;
	if (!decodeBlockPartialImpl(p, len, true, 0, bn, nullptr, out, nullptr, 0)) {
		out.clear();
		return false;
	}
	if (out.size() != (size_t)bn) { out.clear(); return false; }
	return true;
}

static bool decodeShardWindow(const uint8_t* p, size_t len, double fromSec, double toSec,
		double skipGapSec, std::vector<ChartNote>& scratch, std::vector<int64_t>* ids = nullptr) {
	scratch.clear();
	if (ids) ids->clear();
	if (!(toSec > fromSec)) return true;
	WindowFilter wf(fromSec, toSec, skipGapSec);
	return appendShardWindow(p, len, wf, scratch, ids, 0);
}

static bool decodeBlockRank(const uint8_t* p, size_t len, uint32_t rank, ChartNote& out) {
	uint32_t bn = 0;
	if (!blockNoteCount(p, len, bn) || rank >= bn) return false;
	std::vector<ChartNote> tmp;
	if (!decodeBlockPartialImpl(p, len, true, rank, rank + 1, nullptr, tmp, nullptr, 0)) return false;
	if (tmp.size() != 1) return false;
	out = tmp[0];
	return true;
}

template <class View, class Table, class Stream, class LoadTable>
static bool groupedRankAtOrAfter(const uint8_t* p, size_t len, double target,
		bool strict, uint32_t& rankOut, bool& found, LoadTable loadTable) {
	found = false;
	View view;
	if (!view.parse(p, len)) return false;
	Table st;
	if (!loadTable(view, st)) return false;
	GroupedCheckpoint cp;
	if (!selectPosCheckpoint(st, view.n, target, strict, cp)) return false;
	Stream bs;
	if (!bs.init(view, st, cp.rank, cp.rec)) return false;
	for (uint32_t i = cp.rank; i < view.n; ++i) {
		double pos = 0.0;
		bool hasDur = false;
		uint32_t group = 0, localRank = 0, durOrd = 0;
		if (!bs.nextPosition(pos, hasDur, group, localRank, durOrd)) return false;
		if (strict ? (pos > target) : (pos >= target)) {
			rankOut = i; found = true; return true;
		}
	}
	return bs.finish(false, true);
}

static bool blockRankAtOrAfter(const uint8_t* p, size_t len, double target, bool strict,
		uint32_t& rankOut, bool& found) {
	found = false;
	if (p && len >= 4 && u32At(p) == kLaneBlockMagic)
		return groupedRankAtOrAfter<LaneBlockView, LaneSeekTable, LaneBlockStream>(
			p, len, target, strict, rankOut, found,
			[](const LaneBlockView& v, LaneSeekTable& st) { return loadLaneSeekTable(v, st); });
	if (p && len >= 4 && u32At(p) == kPartBlockMagic)
		return groupedRankAtOrAfter<PartBlockView, PartSeekTable, PartBlockStream>(
			p, len, target, strict, rankOut, found,
			[](const PartBlockView& v, PartSeekTable& st) { return loadPartSeekTable(v, st); });
	BlockView v;
	if (!v.parse(p, len)) return false;
	SeekTable st;
	if (!loadSeekTable(v, st)) return false;
	uint32_t startRank = 0;
	bool seekApplied = false;
	SeekRecord rec{};
	if (st.present) {
		size_t lo = 0, hi = st.count;
		while (lo < hi) {
			const size_t mid = lo + (hi - lo) / 2;
			const double p0 = seekPosBefore(v, st.record(mid));
			const bool pass = strict ? (p0 <= target) : (p0 < target);
			if (pass) lo = mid + 1; else hi = mid;
		}
		if (lo > 0) {
			const size_t ci = lo - 1;
			const uint64_t sr = (uint64_t)lo * st.stride;
			if (sr >= v.n) return false;
			readSeekRecord(st.record(ci), rec);
			startRank = (uint32_t)sr;
			seekApplied = true;
		}
	}
	PositionReader pr;
	if (!pr.init(v)) return false;
	if (seekApplied && !pr.seekToRank(startRank, rec)) return false;
	for (uint32_t i = startRank; i < v.n; ++i) {
		double pos = 0.0;
		bool hasDur = false;
		if (!pr.next(pos, hasDur)) return false;
		if (strict ? (pos > target) : (pos >= target)) {
			rankOut = i;
			found = true;
			return true;
		}
	}
	return pr.finish();
}

static std::vector<uint8_t> encodeShard(const ChartNote* notes, size_t n) {
	const std::vector<EncodeBlockRange> ranges = planShardBlocks(notes, n);
	std::vector<std::vector<uint8_t>> blocks(ranges.size());
	if (!ranges.empty()) {
		const int T = fvc6_all_threads();
		const int outer = (int)std::min<size_t>((size_t)T, ranges.size());
		const int inner = std::max(1, T / outer);
		if (outer <= 1) {
			blocks[0] = encodeBlock(notes + ranges[0].begin, ranges[0].count, inner);
		} else {
			fvc6_parallel_for(ranges.size(), outer, [&](size_t i) {
				blocks[i] = encodeBlock(notes + ranges[i].begin, ranges[i].count, inner);
			});
		}
	}
	return assembleShardPayload(notes, n, ranges, blocks);
}

struct FileBlockJob {
	uint32_t shardIndex = 0;
	const uint8_t* p = nullptr;
	uint32_t bytes = 0;
	uint32_t noteCount = 0;
	uint64_t globalRankBase = 0;
};

static bool collectFileBlockJobs(const uint8_t* data, size_t size,
		std::vector<FileBlockJob>& jobs, uint32_t& shardCount, uint64_t& totalNotes) {
	if (!parseFile(data, size, shardCount, totalNotes)) return false;
	jobs.clear();
	uint64_t global = 0;
	std::vector<ShardBlockRef> blocks;
	for (uint32_t s = 0; s < shardCount; ++s) {
		DirEntry d;
		dirEntryAt(data, s, d);
		const uint8_t* sp = data + d.payloadOffset;
		uint32_t sn = 0;
		if (!parseShardBlocks(sp, d.payloadBytes, blocks, nullptr, nullptr, nullptr,
				nullptr, nullptr, &sn) || sn != d.noteCount) return false;
		for (const ShardBlockRef& b : blocks) {
			if (b.noteCount > totalNotes - global) return false;
			FileBlockJob job;
			job.shardIndex = s;
			job.p = sp + b.offset;
			job.bytes = b.bytes;
			job.noteCount = b.noteCount;
			job.globalRankBase = global;
			jobs.push_back(job);
			global += b.noteCount;
		}
	}
	if (global != totalNotes) return false;
	std::stable_sort(jobs.begin(), jobs.end(), [](const FileBlockJob& a, const FileBlockJob& b) {
		return a.noteCount > b.noteCount;
	});
	return true;
}

using FileBlockVisitor = bool (*)(const ChartNote* notes, size_t count,
		uint32_t shardIndex, uint64_t globalRankBase, void* user);

static bool decodeFileStream(const uint8_t* data, size_t size,
		FileBlockVisitor visit, void* user,
		uint64_t* outNoteCount = nullptr, uint32_t* outShardCount = nullptr) {
	if (!visit) return false;
	std::vector<FileBlockJob> jobs;
	uint32_t sc = 0;
	uint64_t total = 0;
	try {
		if (!collectFileBlockJobs(data, size, jobs, sc, total)) return false;
	} catch (...) {
		return false;
	}
	if (jobs.empty()) {
		if (outNoteCount) *outNoteCount = 0;
		if (outShardCount) *outShardCount = 0;
		return true;
	}
	size_t maxBlock = 0;
	for (const FileBlockJob& job : jobs) if (job.noteCount > maxBlock) maxBlock = job.noteCount;
	const int T = fvc6_all_threads();
	const int use = (jobs.size() > 1 && total >= 4096)
		? (int)std::min<size_t>((size_t)T, jobs.size()) : 1;
	if (use <= 1) {
		try {
			std::unique_ptr<ChartNote[]> buf(new ChartNote[maxBlock]);
			for (const FileBlockJob& job : jobs) {
				if (!decodeBlockToPointer(job.p, job.bytes, buf.get(), job.noteCount,
						jobs.size() == 1)) return false;
				if (!visit(buf.get(), job.noteCount, job.shardIndex, job.globalRankBase, user)) return false;
			}
		} catch (...) {
			return false;
		}
	} else {
		std::atomic<size_t> next{ 0 };
		std::atomic<bool> failed{ false };
		auto worker = [&]() {
			try {
				std::unique_ptr<ChartNote[]> buf(new ChartNote[maxBlock]);
				for (;;) {
					if (failed.load(std::memory_order_relaxed)) break;
					const size_t i = next.fetch_add(1, std::memory_order_relaxed);
					if (i >= jobs.size()) break;
					const FileBlockJob& job = jobs[i];
					if (!decodeBlockToPointer(job.p, job.bytes, buf.get(), job.noteCount, false)
							|| !visit(buf.get(), job.noteCount, job.shardIndex, job.globalRankBase, user)) {
						failed.store(true, std::memory_order_relaxed);
						break;
					}
				}
			} catch (...) {
				failed.store(true, std::memory_order_relaxed);
			}
		};
		const int spawn = (int)std::min<size_t>((size_t)use - 1, jobs.size() - 1);
		std::vector<std::thread> threads;
		threads.reserve((size_t)spawn);
		for (int t = 0; t < spawn; ++t) {
			try { threads.emplace_back(worker); } catch (...) { break; }
		}
		worker();
		for (std::thread& th : threads) th.join();
		if (failed.load(std::memory_order_relaxed)) return false;
	}
	if (outNoteCount) *outNoteCount = total;
	if (outShardCount) *outShardCount = sc;
	return true;
}

static bool decodeFile(const uint8_t* data, size_t size, std::vector<ChartNote>& out) {
	out.clear();
	std::vector<FileBlockJob> jobs;
	uint32_t sc = 0;
	uint64_t total = 0;
	try {
		if (!collectFileBlockJobs(data, size, jobs, sc, total)) return false;
		if (total > (uint64_t)((size_t)-1 / sizeof(ChartNote))) return false;
		out.resize((size_t)total);
	} catch (...) {
		out.clear();
		return false;
	}
	if (jobs.empty()) return true;
	std::atomic<bool> failed{ false };
	auto runOne = [&](size_t i) {
		if (failed.load(std::memory_order_relaxed)) return;
		const FileBlockJob& job = jobs[i];
		if (!decodeBlockToPointer(job.p, job.bytes, out.data() + job.globalRankBase,
				job.noteCount, jobs.size() == 1)) failed.store(true, std::memory_order_relaxed);
	};
	const int T = fvc6_all_threads();
	const int use = (jobs.size() > 1 && total >= 4096)
		? (int)std::min<size_t>((size_t)T, jobs.size()) : 1;
	try {
		if (use > 1) fvc6_parallel_for(jobs.size(), use, runOne);
		else for (size_t i = 0; i < jobs.size(); ++i) runOne(i);
	} catch (...) {
		out.clear();
		return false;
	}
	if (failed.load(std::memory_order_relaxed)) { out.clear(); return false; }
	return true;
}
} // namespace fvc6

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <string>
#include <vector>
#include <algorithm>

static int gFailures = 0;
static int gChecks = 0;
#define CHECK(cond) do { \
	++gChecks; \
	if (!(cond)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++gFailures; } \
} while (0)

static bool bitsEq(double a, double b) { return fvc6::dbits(a) == fvc6::dbits(b); }
static bool noteBitsEq(const ChartNote& a, const ChartNote& b) {
	return bitsEq(a.pos, b.pos) && bitsEq(a.dur, b.dur) && a.idx == b.idx && a.kindLo == b.kindLo;
}

static bool decodeFileAll(const std::vector<uint8_t>& file, std::vector<ChartNote>& out) {
	return fvc6::decodeFile(file.data(), file.size(), out);
}

struct FileVisitProbe {
	const std::vector<ChartNote>* notes = nullptr;
	std::atomic<int> blocks{ 0 };
	std::atomic<bool> mismatch{ false };
	bool failImmediately = false;
};

static bool checkFileBlockVisit(const ChartNote* got, size_t count, uint32_t shardIndex,
		uint64_t globalRankBase, void* user) {
	(void)shardIndex;
	FileVisitProbe* probe = (FileVisitProbe*)user;
	if (probe->failImmediately) return false;
	if (!probe->notes || globalRankBase > probe->notes->size()
			|| count > probe->notes->size() - (size_t)globalRankBase) {
		probe->mismatch.store(true);
		return false;
	}
	const ChartNote* ref = probe->notes->data() + (size_t)globalRankBase;
	for (size_t i = 0; i < count; ++i) {
		if (!noteBitsEq(got[i], ref[i])) {
			probe->mismatch.store(true);
			return false;
		}
	}
	probe->blocks.fetch_add(1);
	return true;
}

static std::vector<ChartNote> makeRegularChart(size_t n, double t0, double dt, double durEvery) {
	std::vector<ChartNote> notes;
	notes.reserve(n);
	for (size_t i = 0; i < n; ++i) {
		const double pos = t0 + (double)i * dt;
		const double dur = (durEvery > 0.0 && (i % 4) == 1) ? durEvery : 0.0;
		notes.push_back(packNote(pos, dur, (uint32_t)(i % 2), (uint32_t)((i / 4) % 2), (uint32_t)(i % 4)));
	}
	return notes;
}

static void testVarint() {
	fvc6::ByteWriter w;
	const uint64_t vals[] = { 0, 1, 127, 128, 255, 300, 16383, 16384, 0xFFFFFFFFull, 0x123456789ABCull, 0x7FFFFFFFFFFFFFFFull, 0xFFFFFFFFFFFFFFFFull };
	for (uint64_t v : vals) w.putVarint(v);
	fvc6::ByteReader r(w.b.data(), w.b.size());
	for (uint64_t v : vals) CHECK(r.getVarint() == v);
	CHECK(r.ok && r.left() == 0);

	fvc6::ByteWriter z;
	const int64_t sv[] = { 0, -1, 1, -2, 2, 63, -64, 123456789, -987654321, INT64_MIN, INT64_MAX };
	for (int64_t v : sv) z.putSVarint(v);
	fvc6::ByteReader rz(z.b.data(), z.b.size());
	for (int64_t v : sv) CHECK(rz.getSVarint() == v);
	CHECK(rz.ok && rz.left() == 0);

	// One-byte varints for small tick gaps.
	fvc6::ByteWriter one;
	one.putVarint(1); one.putVarint(127);
	CHECK(one.b.size() == 2);
	// Truncated varint fails.
	const uint8_t trunc[] = { 0x80 };
	fvc6::ByteReader rt(trunc, 1);
	(void)rt.getVarint();
	CHECK(!rt.ok);
}

static void testFieldCommands() {
	// A single 4-note command: lane constant, type +1 +1 0 0, index constant.
	{
		const std::vector<uint32_t> lanes = { 1, 1, 1, 1 };
		const std::vector<uint8_t> ls = fvc6::encodeFieldStream(lanes, 1, fvc6::kLaneTag);
		CHECK(ls.size() == 33 && ls[0] == 0); // raw mode, one command
		for (int e = 0; e < 4; ++e) CHECK(fvc6::u64At(ls.data() + 1 + e * 8) == fvc6::kPosInf);
		std::vector<uint32_t> out;
		CHECK(fvc6::decodeFieldStream(ls.data(), ls.size(), 4, 1, fvc6::kLaneTag, out));
		CHECK(out == lanes);

		const std::vector<uint32_t> types = { 1, 2, 2, 2 };
		const std::vector<uint8_t> ts = fvc6::encodeFieldStream(types, 0, fvc6::kTypeTag);
		CHECK(ts.size() == 33 && ts[0] == 0);
		// [NAN][NAN][INF][INF]: NaN-tagged increments then zero deltas.
		CHECK(fvc6::u64At(ts.data() + 1 + 0 * 8) == (fvc6::kTypeTag | 1ull));
		CHECK(fvc6::u64At(ts.data() + 1 + 1 * 8) == (fvc6::kTypeTag | 1ull));
		CHECK(fvc6::u64At(ts.data() + 1 + 2 * 8) == fvc6::kPosInf);
		CHECK(fvc6::u64At(ts.data() + 1 + 3 * 8) == fvc6::kPosInf);
		out.clear();
		CHECK(fvc6::decodeFieldStream(ts.data(), ts.size(), 4, 0, fvc6::kTypeTag, out));
		CHECK(out == types);

		const std::vector<uint32_t> idxs = { 7, 7, 7, 7 };
		const std::vector<uint8_t> is = fvc6::encodeFieldStream(idxs, 7, fvc6::kIndexTag);
		CHECK(is.size() == 33 && is[0] == 0);
		// [INF][INF][INF][INF].
		for (int e = 0; e < 4; ++e) CHECK(fvc6::u64At(is.data() + 1 + e * 8) == fvc6::kPosInf);
		out.clear();
		CHECK(fvc6::decodeFieldStream(is.data(), is.size(), 4, 7, fvc6::kIndexTag, out));
		CHECK(out == idxs);

		// All four elements can increment: deltas +1 +2 +3 +4.
		const std::vector<uint32_t> all4 = { 1, 3, 6, 10 };
		const std::vector<uint8_t> as = fvc6::encodeFieldStream(all4, 0, fvc6::kLaneTag);
		CHECK(as.size() == 33 && as[0] == 0);
		CHECK(fvc6::u64At(as.data() + 1 + 0 * 8) == (fvc6::kLaneTag | 1ull));
		CHECK(fvc6::u64At(as.data() + 1 + 1 * 8) == (fvc6::kLaneTag | 2ull));
		CHECK(fvc6::u64At(as.data() + 1 + 2 * 8) == (fvc6::kLaneTag | 3ull));
		CHECK(fvc6::u64At(as.data() + 1 + 3 * 8) == (fvc6::kLaneTag | 4ull));
		out.clear();
		CHECK(fvc6::decodeFieldStream(as.data(), as.size(), 4, 0, fvc6::kLaneTag, out));
		CHECK(out == all4);
	}
	// Negative increments and 32-bit unsigned wrap.
	{
		const std::vector<uint32_t> vals = { 0xFFFFFFFFu, 0u, 1u, 2u };
		const std::vector<uint8_t> s = fvc6::encodeFieldStream(vals, 0, fvc6::kIndexTag);
		std::vector<uint32_t> out;
		CHECK(fvc6::decodeFieldStream(s.data(), s.size(), vals.size(), 0, fvc6::kIndexTag, out));
		CHECK(out == vals);
	}
	// Repeating command period (mode 2): lane cycle on a long run stays tiny.
	{
		std::vector<uint32_t> lanes(4096);
		for (size_t i = 0; i < lanes.size(); ++i) lanes[i] = (uint32_t)(i % 4);
		const std::vector<uint8_t> s = fvc6::encodeFieldStream(lanes, 0, fvc6::kLaneTag);
		CHECK(s.size() < 100);
		CHECK(s[0] == 2);
		std::vector<uint32_t> out;
		CHECK(fvc6::decodeFieldStream(s.data(), s.size(), lanes.size(), 0, fvc6::kLaneTag, out));
		CHECK(out == lanes);
	}
	// Period with a prefix: one opening command then an alternating run.
	{
		std::vector<uint32_t> types(1024, 0);
		for (size_t i = 0; i < types.size(); ++i) types[i] = (uint32_t)((i / 4) % 2);
		const std::vector<uint8_t> s = fvc6::encodeFieldStream(types, 0, fvc6::kTypeTag);
		CHECK(s.size() < 150);
		CHECK(s[0] == 2);
		std::vector<uint32_t> out;
		CHECK(fvc6::decodeFieldStream(s.data(), s.size(), types.size(), 0, fvc6::kTypeTag, out));
		CHECK(out == types);
	}
	// Counting run without a short period (mode 1 RLE).
	{
		std::vector<uint32_t> idxs(512);
		uint32_t v = 0;
		for (size_t i = 0; i < idxs.size(); ++i) {
			if (i % 128 == 0) v = (uint32_t)(i / 128) * 7u + 1u;
			idxs[i] = v;
		}
		const std::vector<uint8_t> s = fvc6::encodeFieldStream(idxs, 0, fvc6::kIndexTag);
		CHECK(s.size() < 140);
		CHECK(s[0] == 1);
		std::vector<uint32_t> out;
		CHECK(fvc6::decodeFieldStream(s.data(), s.size(), idxs.size(), 0, fvc6::kIndexTag, out));
		CHECK(out == idxs);
	}
	// Uncompressed raw multi-command stream (pseudo-random values).
	{
		std::vector<uint32_t> vals(64);
		uint32_t x = 0x12345u;
		for (auto& v : vals) { x ^= x << 13; x ^= x >> 17; x ^= x << 5; v = x; }
		const std::vector<uint8_t> s = fvc6::encodeFieldStream(vals, 0, fvc6::kLaneTag);
		CHECK(s[0] == 0);
		CHECK(s.size() == 1 + (vals.size() / 4) * 32);
		std::vector<uint32_t> out;
		CHECK(fvc6::decodeFieldStream(s.data(), s.size(), vals.size(), 0, fvc6::kLaneTag, out));
		CHECK(out == vals);
	}
	// Error handling: bad command word, wrong mode, truncated, trailing bytes.
	{
		std::vector<uint8_t> bad(33, 0);
		bad[0] = 0;
		fvc6::ByteWriter bw; bw.put64(1);
		std::memcpy(bad.data() + 1, bw.b.data(), 8);
		std::vector<uint32_t> out;
		CHECK(!fvc6::decodeFieldStream(bad.data(), bad.size(), 4, 0, fvc6::kLaneTag, out));
		std::vector<uint8_t> mode3(33, 0); mode3[0] = 3;
		CHECK(!fvc6::decodeFieldStream(mode3.data(), mode3.size(), 4, 0, fvc6::kLaneTag, out));
		std::vector<uint8_t> trunc(10, 0);
		CHECK(!fvc6::decodeFieldStream(trunc.data(), trunc.size(), 4, 0, fvc6::kLaneTag, out));
		std::vector<uint8_t> extra(50, 0);
		CHECK(!fvc6::decodeFieldStream(extra.data(), extra.size(), 4, 0, fvc6::kLaneTag, out));
		std::vector<uint8_t> empty;
		CHECK(fvc6::decodeFieldStream(empty.data(), 0, 0, 0, fvc6::kLaneTag, out) && out.empty());
	}
}

static void testGapDict() {
	// Constant run.
	{
		std::vector<uint64_t> gaps(1000, 1), out;
		std::vector<uint8_t> s;
		CHECK(fvc6::encodeGapDictRle(gaps, s));
		CHECK(s.size() < 12);
		CHECK(fvc6::decodeGapDictRle(s.data(), s.size(), gaps.size(), out));
		CHECK(out == gaps);
	}
	// Alternating gaps: a 2-value period, no runs.
	{
		std::vector<uint64_t> gaps;
		for (int i = 0; i < 100; ++i) { gaps.push_back(2); gaps.push_back(5); }
		std::vector<uint8_t> s;
		CHECK(fvc6::encodeGapDictRle(gaps, s));
		CHECK(s.size() < 16);
		std::vector<uint64_t> out;
		CHECK(fvc6::decodeGapDictRle(s.data(), s.size(), gaps.size(), out));
		CHECK(out == gaps);
	}
	// Prefix then period.
	{
		std::vector<uint64_t> gaps = { 9, 1 };
		for (int i = 0; i < 40; ++i) { gaps.push_back(2); gaps.push_back(5); }
		std::vector<uint8_t> s;
		CHECK(fvc6::encodeGapDictRle(gaps, s));
		CHECK(s.size() < 20);
		std::vector<uint64_t> out;
		CHECK(fvc6::decodeGapDictRle(s.data(), s.size(), gaps.size(), out));
		CHECK(out == gaps);
	}
	// Irregular gaps: runs of one.
	{
		std::vector<uint64_t> gaps;
		uint64_t x = 7;
		for (int i = 0; i < 64; ++i) { x = x * 6364136223846793005ull + 1442695040888963407ull; gaps.push_back((x >> 33) % 50 + 1); }
		std::vector<uint8_t> s;
		CHECK(fvc6::encodeGapDictRle(gaps, s));
		std::vector<uint64_t> out;
		CHECK(fvc6::decodeGapDictRle(s.data(), s.size(), gaps.size(), out));
		CHECK(out == gaps);
	}
	// Big varints.
	{
		std::vector<uint64_t> gaps = { 0, 1, 127, 128, 1000000000000ull, 0xFFFFFFFFFFFFFFFFull, 3 };
		std::vector<uint8_t> s;
		CHECK(fvc6::encodeGapDictRle(gaps, s));
		std::vector<uint64_t> out;
		CHECK(fvc6::decodeGapDictRle(s.data(), s.size(), gaps.size(), out));
		CHECK(out == gaps);
	}
	// Empty.
	{
		std::vector<uint64_t> gaps, out;
		std::vector<uint8_t> s;
		CHECK(fvc6::encodeGapDictRle(gaps, s));
		CHECK(fvc6::decodeGapDictRle(s.data(), s.size(), 0, out) && out.empty());
	}
	// Corrupt streams.
	{
		std::vector<uint64_t> gaps(10, 4), out;
		std::vector<uint8_t> s;
		CHECK(fvc6::encodeGapDictRle(gaps, s));
		CHECK(!fvc6::decodeGapDictRle(s.data(), s.size(), 9, out));   // count mismatch
		CHECK(!fvc6::decodeGapDictRle(s.data(), s.size(), 11, out));  // count mismatch
		CHECK(!fvc6::decodeGapDictRle(s.data(), s.size() - 1, 10, out)); // truncated
		std::vector<uint8_t> badSub = s;
		badSub[2] = 9;
		CHECK(!fvc6::decodeGapDictRle(badSub.data(), badSub.size(), 10, out));
	}
}

static void testZstdWrap() {
	auto roundtrip = [](const std::vector<uint8_t>& in) {
		const std::vector<uint8_t> f = fvc6::zstdWrap(in);
		CHECK(f.size() >= 8);
		CHECK(f[0] == 0x28 && f[1] == 0xB5 && f[2] == 0x2F && f[3] == 0xFD); // zstd magic
		std::vector<uint8_t> out;
		CHECK(fvc6::zstdUnwrap(f.data(), f.size(), out));
		CHECK(out == in);
		return f;
	};
	roundtrip({});
	roundtrip({ 1 });
	roundtrip(std::vector<uint8_t>(7, 0x5A));
	roundtrip(std::vector<uint8_t>(1000, 0xAB));           // RLE block path
	roundtrip(std::vector<uint8_t>(70000, 0x00));          // RLE across blocks
	std::vector<uint8_t> smallRaw(200);
	uint32_t x = 99;
	for (auto& b : smallRaw) { x = x * 1664525u + 1013904223u; b = (uint8_t)(x >> 24); }
	roundtrip(smallRaw);
	// > 128 KiB block limit: several raw blocks, 4-byte frame content size.
	std::vector<uint8_t> bigRaw(300000);
	x = 1234567;
	for (auto& b : bigRaw) { x = x * 1664525u + 1013904223u; b = (uint8_t)(x >> 24); }
	roundtrip(bigRaw);
	// Mixed runs and noise.
	std::vector<uint8_t> mixed;
	for (int i = 0; i < 40; ++i) mixed.insert(mixed.end(), 200, (uint8_t)i);
	x = 5;
	for (int i = 0; i < 500; ++i) { x = x * 1664525u + 1013904223u; mixed.push_back((uint8_t)(x >> 24)); }
	roundtrip(mixed);
	// Real zstd entropy coding: four-symbol pseudo-random bytes have no long
	// runs, so a Raw/RLE-only frame could not shrink them; real zstd does.
	{
		std::vector<uint8_t> symbols(200000);
		x = 7;
		for (auto& b : symbols) { x = x * 1664525u + 1013904223u; b = (uint8_t)((x >> 24) & 3u); }
		const std::vector<uint8_t> f = fvc6::zstdWrap(symbols);
		CHECK(f.size() < symbols.size() / 2);
		CHECK(f[0] == 0x28 && f[1] == 0xB5 && f[2] == 0x2F && f[3] == 0xFD);
		std::vector<uint8_t> out;
		CHECK(fvc6::zstdUnwrap(f.data(), f.size(), out));
		CHECK(out == symbols);
		std::vector<uint8_t> trailing = f;
		trailing.push_back(0);
		CHECK(!fvc6::zstdUnwrap(trailing.data(), trailing.size(), out));
	}

	// Corruption rejection.
	{
		std::vector<uint8_t> in(100, 7);
		const std::vector<uint8_t> f = fvc6::zstdWrap(in);
		std::vector<uint8_t> out;
		std::vector<uint8_t> bad = f; bad[0] = 0;
		CHECK(!fvc6::zstdUnwrap(bad.data(), bad.size(), out));
		CHECK(!fvc6::zstdUnwrap(f.data(), f.size() - 1, out));
		CHECK(!fvc6::zstdUnwrap(f.data(), 3, out));
		std::vector<uint8_t> badType = f; badType[5] = 3; // block type 3 reserved
		CHECK(!fvc6::zstdUnwrap(badType.data(), badType.size(), out));
		std::vector<uint8_t> truncFcs;
		for (int i = 0; i < 6; ++i) truncFcs.push_back(f[(size_t)i]);
		CHECK(!fvc6::zstdUnwrap(truncFcs.data(), truncFcs.size(), out));
		// Caller bound: exact limit passes, a smaller limit rejects before allocation.
		CHECK(fvc6::zstdUnwrap(f.data(), f.size(), out, in.size()));
		CHECK(!fvc6::zstdUnwrap(f.data(), f.size(), out, in.size() - 1));
		// Malformed header claiming 1,000,000 output bytes with a tiny payload.
		const std::vector<uint8_t> bomb = { 0x28, 0xB5, 0x2F, 0xFD, 0xA0, 0x40, 0x42, 0x0F, 0x00, 0x01, 0x00, 0x00 };
		CHECK(!fvc6::zstdUnwrap(bomb.data(), bomb.size(), out, 1024));
	}
}

static void testPositionXorZstd() {
	// Bit patterns with the duration-sign-bit protocol: many repeated top
	// bytes, small low-byte drift.
	std::vector<uint64_t> bits(4096);
	for (size_t i = 0; i < bits.size(); ++i) {
		const double pos = 1.0e-6 + (double)i * 1.0e-9;
		bits[i] = fvc6::dbits(pos) | ((i % 5 == 1) ? fvc6::kSignBit : 0ull);
	}
	const std::vector<uint8_t> enc = fvc6::encodePositionXorZstd(bits);
	CHECK(enc.size() >= 8);
	CHECK(enc[0] == 0x28 && enc[1] == 0xB5 && enc[2] == 0x2F && enc[3] == 0xFD);
	// 8-byte planes, byte-shuffled, real zstd level 1: smaller than raw 8*n
	// bytes and smaller than a raw-only frame without entropy coding.
	CHECK(enc.size() < bits.size() * 8);
	std::vector<uint64_t> dec;
	CHECK(fvc6::decodePositionXorZstd(enc.data(), enc.size(), bits.size(), dec));
	CHECK(dec == bits);

	// Corrupt frames.
	{
		std::vector<uint8_t> bad = enc; bad[0] = 0xAA;
		CHECK(!fvc6::decodePositionXorZstd(bad.data(), bad.size(), bits.size(), dec));
		CHECK(!fvc6::decodePositionXorZstd(enc.data(), enc.size() - 1, bits.size(), dec));
		CHECK(!fvc6::decodePositionXorZstd(enc.data(), enc.size(), bits.size() + 1, dec));
	}
	// Constant stored value: XOR zero stream, tiny RLE output.
	{
		std::vector<uint64_t> same(5000, 0x3FF0000000000000ull);
		const std::vector<uint8_t> e = fvc6::encodePositionXorZstd(same);
		CHECK(e.size() < 64);
		std::vector<uint64_t> d;
		CHECK(fvc6::decodePositionXorZstd(e.data(), e.size(), same.size(), d));
		CHECK(d == same);
	}
	// Single value.
	{
		std::vector<uint64_t> one = { 0x1122334455667788ull };
		const std::vector<uint8_t> e = fvc6::encodePositionXorZstd(one);
		std::vector<uint64_t> d;
		CHECK(fvc6::decodePositionXorZstd(e.data(), e.size(), 1, d));
		CHECK(d == one);
	}
}

static void testBitPlane() {
	// Compressed bit planes: period, runs, and raw fallback.
	{
		std::vector<uint8_t> bits(1024, 0);
		for (size_t i = 7; i < bits.size(); i += 8) bits[i] = 1;
		std::vector<uint8_t> s;
		CHECK(fvc6::encodeBitPlane(bits, s));
		CHECK(s.size() <= 8); // period 8: tag + period + 1 pattern byte
		CHECK(s.size() < (bits.size() + 7) / 8);
		std::vector<uint8_t> out;
		CHECK(fvc6::decodeBitPlane(s.data(), s.size(), bits.size(), out));
		CHECK(out == bits);
	}
	// Long runs with occasional flips.
	{
		std::vector<uint8_t> bits(2000, 0);
		bits[50] = 1; bits[1500] = 1; bits[1501] = 1;
		std::vector<uint8_t> s;
		CHECK(fvc6::encodeBitPlane(bits, s));
		CHECK(s.size() < 40);
		std::vector<uint8_t> out;
		CHECK(fvc6::decodeBitPlane(s.data(), s.size(), bits.size(), out));
		CHECK(out == bits);
	}
	// Constant planes.
	for (uint8_t v : { (uint8_t)0, (uint8_t)1 }) {
		std::vector<uint8_t> bits(500, v);
		std::vector<uint8_t> s;
		CHECK(fvc6::encodeBitPlane(bits, s));
		CHECK(s.size() <= 4);
		std::vector<uint8_t> out;
		CHECK(fvc6::decodeBitPlane(s.data(), s.size(), bits.size(), out));
		CHECK(out == bits);
	}
	// Incompressible pseudo-random bits stay raw.
	{
		std::vector<uint8_t> bits(2048);
		uint32_t x = 0xABCDEF01u;
		for (auto& b : bits) { x ^= x << 13; x ^= x >> 17; x ^= x << 5; b = (uint8_t)(x & 1u); }
		std::vector<uint8_t> s;
		CHECK(fvc6::encodeBitPlane(bits, s));
		CHECK(s.size() == (bits.size() + 7) / 8);
		std::vector<uint8_t> out;
		CHECK(fvc6::decodeBitPlane(s.data(), s.size(), bits.size(), out));
		CHECK(out == bits);
	}
	// Small and empty planes.
	{
		std::vector<uint8_t> bits = { 1, 0, 1 };
		std::vector<uint8_t> s;
		CHECK(fvc6::encodeBitPlane(bits, s));
		std::vector<uint8_t> out;
		CHECK(fvc6::decodeBitPlane(s.data(), s.size(), bits.size(), out));
		CHECK(out == bits);
		std::vector<uint8_t> empty, es;
		CHECK(fvc6::encodeBitPlane(empty, es));
		CHECK(es.empty());
		CHECK(fvc6::decodeBitPlane(es.data(), 0, 0, out) && out.empty());
	}
	// Corrupt planes.
	{
		std::vector<uint8_t> bits(512, 0);
		bits[100] = 1;
		std::vector<uint8_t> s;
		CHECK(fvc6::encodeBitPlane(bits, s));
		std::vector<uint8_t> out;
		CHECK(!fvc6::decodeBitPlane(s.data(), s.size() - 1, bits.size(), out));
		std::vector<uint8_t> badTag = s; badTag[0] = 7;
		CHECK(!fvc6::decodeBitPlane(badTag.data(), badTag.size(), bits.size(), out));
		CHECK(!fvc6::decodeBitPlane(s.data(), s.size(), bits.size() + 1, out));
		std::vector<uint8_t> tooLong(s.size() + (bits.size() + 7) / 8 + 1, 0);
		std::memcpy(tooLong.data(), s.data(), s.size());
		CHECK(!fvc6::decodeBitPlane(tooLong.data(), tooLong.size(), bits.size(), out));
	}
}

static void testRegularChart() {
	const size_t n = 400;
	const std::vector<ChartNote> notes = makeRegularChart(n, 0.0, 1.0 / 64.0, 0.0);
	const std::vector<uint8_t> file = fvc6::encodeFile(notes);
	CHECK(file.size() > 64);
	CHECK(std::memcmp(file.data(), "FVC6", 4) == 0);
	CHECK(fvc6::u16At(file.data() + 4) == fvc6::kFileVersion);
	CHECK(fvc6::u16At(file.data() + 6) == fvc6::kFileHeaderBytes);

	uint32_t sc = 0; uint64_t tn = 0;
	CHECK(fvc6::parseFile(file.data(), file.size(), sc, tn));
	CHECK(sc == 7); // 0..6 seconds: 64 notes per full second, last 16 notes at 6.0..6.234
	CHECK(tn == n);
	std::vector<ChartNote> dec;
	CHECK(decodeFileAll(file, dec));
	CHECK(dec.size() == notes.size());
	for (size_t i = 0; i < dec.size(); ++i) {
		CHECK(bitsEq(dec[i].pos, notes[i].pos));
		CHECK(bitsEq(dec[i].dur, notes[i].dur));
		CHECK(dec[i].idx == notes[i].idx);
		CHECK(dec[i].kindLo == notes[i].kindLo);
	}
	// Per-second shard layout.
	uint64_t seen = 0;
	for (uint32_t s = 0; s < sc; ++s) {
		fvc6::DirEntry d;
		fvc6::dirEntryAt(file.data(), s, d);
		CHECK(d.sec == (int64_t)s);
		CHECK(d.noteCount > 0 && d.noteCount <= 64);
		CHECK(std::floor(d.firstPos) == (double)d.sec);
		CHECK(std::floor(d.lastPos) == (double)d.sec);
		CHECK(d.firstPos == notes[seen].pos);
		CHECK(d.lastPos == notes[seen + d.noteCount - 1].pos);
		// Block header: exact-tick mode chosen for the regular dyadic grid.
		const uint8_t* sp = file.data() + d.payloadOffset;
		std::vector<fvc6::ShardBlockRef> blocks;
		CHECK(fvc6::parseShardBlocks(sp, d.payloadBytes, blocks));
		CHECK(blocks.size() == 1 && blocks[0].noteCount == d.noteCount);
		const uint8_t* bp = sp + blocks[0].offset;
		CHECK(fvc6::u32At(bp) == 0x32423646u); // "F6B2"
		CHECK(bp[8] == 0 || bp[8] == 1 || bp[8] == 4 || bp[8] == 5); // tick varint position modes
		// The position stream is tiny: constant tick gap.
		CHECK(fvc6::u32At(bp + 44) < 32);
		seen += d.noteCount;
	}
	CHECK(seen == n);
}

static void testPositionModes() {
	// Adaptive delta limit: starts at 2^16, doubles for a stable run, caps at
	// 2^28. The same limits are used as hard decode bounds.
	CHECK(fvc6::kDeltaLimitStart == (1u << 16));
	CHECK(fvc6::kDeltaLimitMax == (1u << 28));
	CHECK(fvc6::kMaxBlockNotes == fvc6::kDeltaLimitMax);
	{
		// A stable run longer than 2^16 stays in one block.
		const size_t n = (size_t)fvc6::kDeltaLimitStart + 4464; // 70,000 notes
		const double step = std::ldexp(1.0, -17);
		std::vector<ChartNote> notes;
		notes.reserve(n);
		for (size_t i = 0; i < n; ++i)
			notes.push_back(packNote((double)i * step, 0.0, (uint32_t)(i % 2), (uint32_t)((i / 4) % 2), (uint32_t)(i % 4)));
		const std::vector<uint8_t> file = fvc6::encodeFile(notes);
		fvc6::DirEntry d; fvc6::dirEntryAt(file.data(), 0, d);
		CHECK(d.noteCount == n);
		std::vector<fvc6::ShardBlockRef> blocks;
		CHECK(fvc6::parseShardBlocks(file.data() + d.payloadOffset, d.payloadBytes, blocks));
		CHECK(blocks.size() == 1);
		CHECK(blocks[0].noteCount == n);
		CHECK(file.size() < 2048);
		std::vector<ChartNote> dec;
		CHECK(decodeFileAll(file, dec));
		CHECK(dec.size() == n);
		bool same = true;
		for (size_t i = 0; i < n; ++i) {
			if (!bitsEq(dec[i].pos, notes[i].pos) || dec[i].idx != notes[i].idx || dec[i].kindLo != notes[i].kindLo) { same = false; break; }
		}
		CHECK(same);
	}
	{
		// Small override limits exercise the doubling plan and the cap.
		std::vector<ChartNote> stable;
		for (int i = 0; i < 40; ++i) stable.push_back(packNote((double)i * 0.01, 0.0, 0, 0, 0));
		std::vector<fvc6::EncodeBlockRange> ranges;
		fvc6::planShardBlocksImpl(stable.data(), stable.size(), 4, 16, ranges);
		CHECK(ranges.size() == 3);
		CHECK(ranges[0].count == 16 && ranges[1].count == 16 && ranges[2].count == 8);
		std::vector<ChartNote> jump;
		double t = 0.0;
		for (int i = 0; i < 5; ++i) { jump.push_back(packNote(t, 0.0, 0, 0, 0)); t += 0.01; }
		t += 0.25;
		for (int i = 0; i < 5; ++i) { jump.push_back(packNote(t, 0.0, 0, 0, 0)); t += 0.01; }
		fvc6::planShardBlocksImpl(jump.data(), jump.size(), 4, 16, ranges);
		CHECK(ranges.size() == 2);
		CHECK(ranges[0].count == 5 && ranges[1].count == 5);
		// Noisy gaps cut at the start limit instead of doubling to the max.
		std::vector<ChartNote> noisy;
		for (int i = 0; i < 600; ++i) {
			const double p = (double)i * 0.001 + (double)i * (double)i * 1e-8;
			noisy.push_back(packNote(p, 0.0, 0, 0, 0));
		}
		fvc6::planShardBlocksImpl(noisy.data(), noisy.size(), 256, 1024, ranges);
		CHECK(ranges.size() == 3);
		CHECK(ranges[0].count == 256 && ranges[1].count == 256 && ranges[2].count == 88);
		std::vector<ChartNote> smooth;
		for (int i = 0; i < 600; ++i) smooth.push_back(packNote((double)i * 0.001, 0.0, 0, 0, 0));
		fvc6::planShardBlocksImpl(smooth.data(), smooth.size(), 256, 1024, ranges);
		CHECK(ranges.size() == 1 && ranges[0].count == 600);
	}

	// Repeated chord-gap pattern: zstd on the tick-delta stream beats RLE
	// (posMode 4/5), and corrupt zstd payloads are rejected.
	{
		std::vector<ChartNote> notes;
		const int64_t gapTicks = (int64_t)1 << 22; // in 2^-60 s units
		int64_t tick = 0;
		for (int g = 0; g < 100; ++g) {
			for (int j = 0; j < 768; ++j) {
				tick += gapTicks + ((j % 3) == 0 ? 1 : 0);
				const double pos = -2.0 + std::ldexp((double)tick, -60);
				for (int c = 0; c < 3; ++c) {
					const double dur = ((notes.size() % 11u) == 3u) ? 0.125 : 0.0;
					notes.push_back(packNote(pos, dur, (uint32_t)c, 0, (uint32_t)(j % 2)));
				}
			}
		}
		const std::vector<uint8_t> file = fvc6::encodeFile(notes);
		fvc6::DirEntry d; fvc6::dirEntryAt(file.data(), 0, d);
		std::vector<fvc6::ShardBlockRef> blocks;
		CHECK(fvc6::parseShardBlocks(file.data() + d.payloadOffset, d.payloadBytes, blocks));
		CHECK(blocks.size() == 1);
		const uint8_t* bp = file.data() + d.payloadOffset + blocks[0].offset;
		CHECK(bp[8] == 4 || bp[8] == 5);
		CHECK((fvc6::u16At(bp + 10) & 3u) == 3u); // has duration + any negative
		CHECK((int64_t)fvc6::u64At(bp + 24) < 0); // negative first tick
		CHECK(fvc6::u32At(bp + 44) < notes.size() / 20);
		CHECK(fvc6::u32At(bp + 52) > 0 && fvc6::u32At(bp + 52) <= 16); // hasDur plane
		CHECK(fvc6::u32At(bp + 56) == 0); // tick zstd mode has no neg plane
		const size_t posOff = 64 + fvc6::u32At(bp + 32) + fvc6::u32At(bp + 36) + fvc6::u32At(bp + 40);
		std::vector<uint8_t> blk(bp, bp + blocks[0].bytes);
		std::vector<ChartNote> dec;
		CHECK(fvc6::decodeBlock(blk.data(), blk.size(), dec));
		CHECK(dec.size() == notes.size());
		for (size_t i = 0; i < notes.size(); ++i) {
			CHECK(bitsEq(dec[i].pos, notes[i].pos));
			CHECK(bitsEq(dec[i].dur, notes[i].dur));
		}
		// Window decode inside the tick-zstd block, and corrupted payload rejection.
		{
			const uint8_t* sp = file.data() + d.payloadOffset;
			const double wFrom = notes[notes.size() / 4].pos;
			const double wTo = notes[(3 * notes.size()) / 4].pos;
			std::vector<ChartNote> win;
			CHECK(fvc6::decodeShardWindow(sp, d.payloadBytes, wFrom, wTo, 0.0, win));
			std::vector<ChartNote> wExpect;
			for (const auto& nn : notes) if (nn.pos >= wFrom && nn.pos < wTo) wExpect.push_back(nn);
			CHECK(win.size() == wExpect.size());
			bool wOk = win.size() == wExpect.size();
			for (size_t k = 0; k < win.size() && wOk; ++k) {
				if (!bitsEq(win[k].pos, wExpect[k].pos) || !bitsEq(win[k].dur, wExpect[k].dur)
					|| win[k].idx != wExpect[k].idx || win[k].kindLo != wExpect[k].kindLo) wOk = false;
			}
			CHECK(wOk);
			std::vector<uint8_t> badShard(sp, sp + d.payloadBytes);
			badShard[blocks[0].offset + posOff] = 0xAA;
			std::vector<ChartNote> badWin;
			CHECK(!fvc6::decodeShardWindow(badShard.data(), badShard.size(), wFrom, wTo, 0.0, badWin));
		}
		if (posOff < blk.size()) blk[posOff] = 0xAA; // break zstd magic
		CHECK(!fvc6::decodeBlock(blk.data(), blk.size(), dec));
	}
	// Small pseudo-random tick gaps: raw varints beat dictionary RLE, and zstd
	// on the raw varints selects posMode 5 with durations.
	{
		std::vector<ChartNote> notes;
		int64_t tick = (int64_t)1 << 20;
		uint32_t x = 123456789u;
		for (int i = 0; i < 60000; ++i) {
			x = x * 1664525u + 1013904223u;
			tick += 1 + (int64_t)((x >> 28) & 3u);
			const double pos = std::ldexp((double)tick, -60);
			const double dur = ((i % 13) == 4) ? 0.0625 : 0.0;
			notes.push_back(packNote(pos, dur, (uint32_t)(i % 4), 0, (uint32_t)(i % 2)));
		}
		const std::vector<uint8_t> file = fvc6::encodeFile(notes);
		fvc6::DirEntry d; fvc6::dirEntryAt(file.data(), 0, d);
		std::vector<fvc6::ShardBlockRef> blocks;
		CHECK(fvc6::parseShardBlocks(file.data() + d.payloadOffset, d.payloadBytes, blocks));
		CHECK(blocks.size() == 1);
		const uint8_t* bp = file.data() + d.payloadOffset + blocks[0].offset;
		CHECK(bp[8] == 5);
		CHECK((fvc6::u16At(bp + 10) & 1u) != 0);
		CHECK(fvc6::u32At(bp + 52) > 0 && fvc6::u32At(bp + 52) <= 16);
		std::vector<ChartNote> dec;
		CHECK(decodeFileAll(file, dec));
		CHECK(dec.size() == notes.size());
		for (size_t i = 0; i < notes.size(); ++i) {
			CHECK(bitsEq(dec[i].pos, notes[i].pos));
			CHECK(bitsEq(dec[i].dur, notes[i].dur));
		}
	}

	// Negative dyadic positions: tick mode carries the sign in the tick, no
	// negative-sign plane is stored.
	{
		std::vector<ChartNote> notes;
		for (int i = 0; i < 40; ++i) {
			const double pos = -3.5 + (double)i * 0.0625; // exact dyadic, ends -1.0625
			notes.push_back(packNote(pos, 0.0, (uint32_t)(i % 3), 0, (uint32_t)(i % 4)));
		}
		const std::vector<uint8_t> file = fvc6::encodeFile(notes);
		uint32_t sc = 0; uint64_t tn = 0;
		CHECK(fvc6::parseFile(file.data(), file.size(), sc, tn));
		CHECK(sc == 3); // seconds -4, -3, -2: floor(-3.5) = -4, floor(-1.0625) = -2
		fvc6::DirEntry d; fvc6::dirEntryAt(file.data(), 0, d);
		std::vector<fvc6::ShardBlockRef> blocks;
		CHECK(fvc6::parseShardBlocks(file.data() + d.payloadOffset, d.payloadBytes, blocks));
		CHECK(blocks.size() == 1);
		const uint8_t* bp = file.data() + d.payloadOffset + blocks[0].offset;
		CHECK(bp[8] < 2);
		CHECK((fvc6::u16At(bp + 10) & 2u) != 0);       // anyNeg flag set
		CHECK(fvc6::u32At(bp + 56) == 0);              // no negPlane in tick mode
		std::vector<ChartNote> dec;
		CHECK(decodeFileAll(file, dec));
		CHECK(dec.size() == notes.size());
		for (size_t i = 0; i < dec.size(); ++i) {
			CHECK(bitsEq(dec[i].pos, notes[i].pos));
			CHECK(dec[i].idx == notes[i].idx && dec[i].kindLo == notes[i].kindLo);
		}
	}

	// -0.0 forces the double path and preserves the negative zero sign bit.
	{
		std::vector<ChartNote> notes;
		notes.push_back(packNote(-0.0, 0.0, 0, 0, 0));
		notes.push_back(packNote(0.5, 0.0, 0, 0, 0));
		const std::vector<uint8_t> file = fvc6::encodeFile(notes);
		std::vector<ChartNote> dec;
		CHECK(decodeFileAll(file, dec));
		CHECK(dec.size() == 2);
		CHECK(std::signbit(dec[0].pos));
		CHECK(bitsEq(dec[1].pos, 0.5));
	}

	// Raw stored-double fallback: non-dyadic positions with large residual.
	{
		std::vector<ChartNote> notes;
		const double pos[] = { 1.0e-7, 4.0e-7, 9.0e-7, 2.0e-5, 5.0e-5 };
		for (int i = 0; i < 5; ++i) notes.push_back(packNote(pos[i], 0.0, 0, 0, 0));
		const std::vector<uint8_t> file = fvc6::encodeFile(notes);
		fvc6::DirEntry d; fvc6::dirEntryAt(file.data(), 0, d);
		std::vector<fvc6::ShardBlockRef> blocks;
		CHECK(fvc6::parseShardBlocks(file.data() + d.payloadOffset, d.payloadBytes, blocks));
		const uint8_t* bp = file.data() + d.payloadOffset + blocks[0].offset;
		CHECK(bp[8] == 3);
		CHECK(fvc6::u32At(bp + 44) == 5 * 8);
		std::vector<ChartNote> dec;
		CHECK(decodeFileAll(file, dec));
		CHECK(dec.size() == 5);
		for (int i = 0; i < 5; ++i) CHECK(bitsEq(dec[i].pos, pos[i]));
	}
}

static void testAdaptiveWindowAndThreads() {
	// ZstdByteStream must report EOF (not a buffer hit) at frame end.
	{
		const std::vector<uint8_t> empty;
		const std::vector<uint8_t> ef = fvc6::zstdWrap(empty);
		CHECK(!ef.empty());
		fvc6::ZstdByteStream zs;
		CHECK(zs.init(ef.data(), ef.size(), 1024));
		uint8_t b = 0;
		CHECK(!zs.getByte(b));
		CHECK(zs.atEnd());
	}
	// skipGap uses the legacy `pos - last < skip` rule (exact equal passes).
	{
		const double last = -0.05394512194919798;
		const double skip = 0.06648509232666701;
		const double pos = 0.012539970377469024;
		CHECK(!(pos - last < skip));
		fvc6::WindowFilter wf(-1e100, 1e100, skip);
		CHECK(wf.feed(last) == fvc6::WindowFilter::Accept);
		CHECK(wf.feed(pos) == fvc6::WindowFilter::Accept);
	}
	// Window decode of a tick-position shard (mode 0/1/4/5), including
	// skipGap, scratch power-of-two growth and empty windows.
	{
		std::vector<ChartNote> notes;
		double t = 0.0;
		for (int i = 0; i < 600; ++i) {
			t += ((i % 2) == 0) ? 0.001 : 0.0015;
			const double dur = ((i % 7) == 2) ? 0.125 : 0.0;
			notes.push_back(packNote(t, dur, (uint32_t)(i % 4), (uint32_t)(i % 3), (uint32_t)(i % 2)));
		}
		const std::vector<uint8_t> file = fvc6::encodeFile(notes);
		fvc6::DirEntry d; fvc6::dirEntryAt(file.data(), 0, d);
		const uint8_t* sp = file.data() + d.payloadOffset;
		std::vector<fvc6::ShardBlockRef> blocks;
		CHECK(fvc6::parseShardBlocks(sp, d.payloadBytes, blocks));
		const uint8_t* bp = sp + blocks[0].offset;
		CHECK(bp[8] == 0 || bp[8] == 1 || bp[8] == 4 || bp[8] == 5);
		std::vector<ChartNote> full;
		CHECK(fvc6::decodeShard(sp, d.payloadBytes, full));
		CHECK(full.size() == d.noteCount && full.size() > 64);
		const double from = full[full.size() / 4].pos;
		const double to = full[(3 * full.size()) / 4].pos;
		std::vector<ChartNote> win;
		win.reserve(3); // non-power capacity must be normalized on append
		CHECK(fvc6::decodeShardWindow(sp, d.payloadBytes, from, to, 0.0, win));
		CHECK(!win.empty() && win.size() < full.size());
		CHECK(fvc6::isPowerOfTwoSize(win.capacity()) && win.capacity() >= win.size());
		std::vector<ChartNote> expect;
		for (const auto& n : full) if (n.pos >= from && n.pos < to) expect.push_back(n);
		CHECK(win.size() == expect.size());
		bool ok = win.size() == expect.size();
		for (size_t i = 0; i < win.size() && ok; ++i) if (!noteBitsEq(win[i], expect[i])) ok = false;
		CHECK(ok);
		// Empty and reversed windows.
		CHECK(fvc6::decodeShardWindow(sp, d.payloadBytes, to, from, 0.0, win) && win.empty());
		CHECK(fvc6::decodeShardWindow(sp, d.payloadBytes, 100.0, 200.0, 0.0, win) && win.empty());
		// skipGap matches the sequential rule over the full note list.
		const double skip = 0.0025;
		CHECK(fvc6::decodeShardWindow(sp, d.payloadBytes, from, to, skip, win));
		std::vector<ChartNote> refSkip;
		bool have = false;
		double last = 0.0;
		for (const auto& n : full) {
			if (!(n.pos >= from)) continue;
			if (n.pos >= to) break;
			bool take = false;
			if (!have) { take = true; last = n.pos; have = true; }
			else if (!(n.pos > last)) take = true;
			else if (!(n.pos - last < skip)) { take = true; last = n.pos; }
			if (take) refSkip.push_back(n);
		}
		CHECK(win.size() == refSkip.size());
		bool skOk = win.size() == refSkip.size();
		for (size_t i = 0; i < win.size() && skOk; ++i) if (!noteBitsEq(win[i], refSkip[i])) skOk = false;
		CHECK(skOk);
		// Rank and bound helpers on the first block.
		ChartNote rn;
		CHECK(fvc6::decodeBlockRank(bp, blocks[0].bytes, 37, rn));
		CHECK(noteBitsEq(rn, full[37]));
		uint32_t rank = 0; bool found = false;
		CHECK(fvc6::blockRankAtOrAfter(bp, blocks[0].bytes, full[40].pos, false, rank, found));
		CHECK(found && rank == 40);
		CHECK(fvc6::blockRankAtOrAfter(bp, blocks[0].bytes, full[40].pos, true, rank, found));
		CHECK(found && rank == 41);
		// Window stop at exactly a note position keeps [from, to) semantics.
		CHECK(fvc6::decodeShardWindow(sp, d.payloadBytes, full[10].pos, full[12].pos, 0.0, win));
		CHECK(win.size() == 2 && noteBitsEq(win[0], full[10]) && noteBitsEq(win[1], full[11]));
	}

	// XOR mode 2 window decode.
	{
		std::vector<ChartNote> notes;
		for (int i = 0; i < 600; ++i) {
			const double pos = 1.0e-6 + (double)i * 1.0e-9 + (((i % 7) == 0) ? 1.0e-13 : 0.0);
			const double dur = ((i % 5) == 1) ? 0.125 : 0.0;
			notes.push_back(packNote(pos, dur, (uint32_t)(i % 4), 1, (uint32_t)(i % 2)));
		}
		const std::vector<uint8_t> file = fvc6::encodeFile(notes);
		fvc6::DirEntry d; fvc6::dirEntryAt(file.data(), 0, d);
		const uint8_t* sp = file.data() + d.payloadOffset;
		std::vector<fvc6::ShardBlockRef> blocks;
		CHECK(fvc6::parseShardBlocks(sp, d.payloadBytes, blocks));
		const uint8_t* bp = sp + blocks[0].offset;
		CHECK(bp[8] == 2);
		std::vector<ChartNote> full;
		CHECK(fvc6::decodeShard(sp, d.payloadBytes, full));
		std::vector<ChartNote> win;
		CHECK(fvc6::decodeShardWindow(sp, d.payloadBytes, notes[100].pos, notes[500].pos, 0.0, win));
		CHECK(win.size() == 400);
		bool ok = win.size() == 400;
		for (size_t i = 0; i < win.size() && ok; ++i) if (!noteBitsEq(win[i], notes[100 + i])) ok = false;
		CHECK(ok);
	}

	// Raw stored doubles (mode 3) window decode.
	{
		std::vector<ChartNote> notes;
		const double pos[] = { 1.0e-7, 4.0e-7, 9.0e-7, 2.0e-5, 5.0e-5 };
		for (int i = 0; i < 5; ++i) notes.push_back(packNote(pos[i], 0.0, 0, 0, (uint32_t)i));
		const std::vector<uint8_t> file = fvc6::encodeFile(notes);
		fvc6::DirEntry d; fvc6::dirEntryAt(file.data(), 0, d);
		const uint8_t* sp = file.data() + d.payloadOffset;
		std::vector<fvc6::ShardBlockRef> blocks;
		CHECK(fvc6::parseShardBlocks(sp, d.payloadBytes, blocks));
		CHECK(blocks.size() == 1 && sp[blocks[0].offset + 8] == 3);
		std::vector<ChartNote> win;
		CHECK(fvc6::decodeShardWindow(sp, d.payloadBytes, pos[1], pos[4], 0.0, win));
		CHECK(win.size() == 3);
		for (size_t i = 0; i < 3 && i < win.size(); ++i) CHECK(noteBitsEq(win[i], notes[1 + i]));
	}

	// Chunked XOR+zstd (mode 6): a block larger than 2^16 with near-uniform
	// non-dyadic gaps uses two 2^16 chunks; window decode and partial point
	// decode work inside the second chunk.
	{
		const size_t n = (size_t)fvc6::kXorDirectMax + 5000; // 70,536 notes
		std::vector<ChartNote> notes;
		notes.reserve(n);
		for (size_t i = 0; i < n; ++i) {
			const double pos = 1.0e-6 + (double)i * 1.0e-8 + (((i % 7) == 0) ? 1.0e-13 : 0.0);
			const double dur = ((i % 11) == 3) ? 0.125 : 0.0;
			notes.push_back(packNote(pos, dur, (uint32_t)(i % 4), (uint32_t)((i / 4) % 2), (uint32_t)(i % 3)));
		}
		const std::vector<uint8_t> file = fvc6::encodeFile(notes);
		fvc6::DirEntry d; fvc6::dirEntryAt(file.data(), 0, d);
		CHECK(d.noteCount == n);
		const uint8_t* sp = file.data() + d.payloadOffset;
		std::vector<fvc6::ShardBlockRef> blocks;
		CHECK(fvc6::parseShardBlocks(sp, d.payloadBytes, blocks));
		CHECK(blocks.size() == 1 && blocks[0].noteCount == n);
		const uint8_t* bp = sp + blocks[0].offset;
		CHECK(bp[8] == 6);
		const size_t posLocal = 64 + (size_t)fvc6::u32At(bp + 32) + (size_t)fvc6::u32At(bp + 36) + (size_t)fvc6::u32At(bp + 40);
		const uint8_t* posP = bp + posLocal;
		CHECK(fvc6::u32At(posP) == fvc6::kXorChunkNotes);
		CHECK(fvc6::u32At(posP + 4) == 2);
		std::vector<ChartNote> full;
		CHECK(fvc6::decodeShard(sp, d.payloadBytes, full));
		CHECK(full.size() == n);
		bool ok = full.size() == n;
		for (size_t i = 0; i < full.size() && ok; ++i) if (!noteBitsEq(full[i], notes[i])) ok = false;
		CHECK(ok);
		std::vector<ChartNote> win;
		CHECK(fvc6::decodeShardWindow(sp, d.payloadBytes, notes[66000].pos, notes[68000].pos, 0.0, win));
		CHECK(win.size() == 2000);
		ok = win.size() == 2000;
		for (size_t i = 0; i < win.size() && ok; ++i) if (!noteBitsEq(win[i], notes[66000 + i])) ok = false;
		CHECK(ok);
		CHECK(fvc6::isPowerOfTwoSize(win.capacity()) && win.capacity() >= win.size());
		ChartNote rn;
		CHECK(fvc6::decodeBlockRank(bp, blocks[0].bytes, 12345, rn));
		CHECK(noteBitsEq(rn, notes[12345]));
		uint32_t rank = 0; bool found = false;
		CHECK(fvc6::blockRankAtOrAfter(bp, blocks[0].bytes, notes[66000].pos, false, rank, found));
		CHECK(found && rank == 66000);
		CHECK(fvc6::blockRankAtOrAfter(bp, blocks[0].bytes, notes[66000].pos, true, rank, found));
		CHECK(found && rank == 66001);
		// Corrupt the first chunk frame / chunk table: full decode rejects.
		std::vector<uint8_t> blk(bp, bp + blocks[0].bytes);
		const size_t table = 8 + 2 * 4;
		if (posLocal + table < blk.size()) blk[posLocal + table] ^= 0xFF;
		std::vector<ChartNote> out;
		CHECK(!fvc6::decodeBlock(blk.data(), blk.size(), out));
		// The same corrupted block still serves a window after the first chunk
		// because checkpoints jump over chunk 0.
		{
			fvc6::WindowFilter wf(notes[66000].pos, notes[68000].pos, 0.0);
			std::vector<ChartNote> skipWin;
			CHECK(fvc6::decodeBlockPartialImpl(blk.data(), blk.size(), false, 0, 0,
				&wf, skipWin, nullptr, 0));
			CHECK(skipWin.size() == 2000);
			bool skipOk = skipWin.size() == 2000;
			for (size_t i = 0; i < skipWin.size() && skipOk; ++i)
				if (!noteBitsEq(skipWin[i], notes[66000 + i])) skipOk = false;
			CHECK(skipOk);
		}
		blk.assign(bp, bp + blocks[0].bytes);
		blk[posLocal + 4] = 3;
		CHECK(!fvc6::decodeBlock(blk.data(), blk.size(), out));
	}

	// Parallel encoding must produce exactly the same bytes as serial mode.
	{
		std::vector<ChartNote> notes;
		for (int s = 0; s < 4; ++s)
			for (int i = 0; i < 500; ++i) {
				const double pos = (double)s + (double)i * 0.0017 + (double)(i % 5) * 1.0e-7;
				notes.push_back(packNote(pos, ((i % 9) == 1) ? 0.25 : 0.0,
					(uint32_t)(i % 4), (uint32_t)(i % 3), (uint32_t)(i % 2)));
			}
		_putenv_s("FVC6_THREADS", "1");
		const std::vector<uint8_t> serial = fvc6::encodeFile(notes);
		_putenv_s("FVC6_THREADS", "8");
		const std::vector<uint8_t> parallel = fvc6::encodeFile(notes);
		_putenv_s("FVC6_THREADS", "");
		CHECK(serial == parallel);
		std::vector<ChartNote> dec;
		CHECK(decodeFileAll(parallel, dec));
		CHECK(dec.size() == notes.size());
		bool ok = dec.size() == notes.size();
		for (size_t i = 0; i < dec.size() && ok; ++i) if (!noteBitsEq(dec[i], notes[i])) ok = false;
		CHECK(ok);
	}
}

static void testTickDurationPlane() {
	// Tick mode with a periodic duration pattern: the duration bit plane is
	// compressed (not one raw bit per note).
	std::vector<ChartNote> notes;
	for (int i = 0; i < 512; ++i) {
		const double pos = (double)i * (1.0 / 256.0);
		const double dur = (i % 8 == 7) ? 0.125 : 0.0;
		notes.push_back(packNote(pos, dur, (uint32_t)(i % 4), 0, (uint32_t)(i % 2)));
	}
	const std::vector<uint8_t> file = fvc6::encodeFile(notes);
	fvc6::DirEntry d; fvc6::dirEntryAt(file.data(), 0, d);
	std::vector<fvc6::ShardBlockRef> blocks;
	CHECK(fvc6::parseShardBlocks(file.data() + d.payloadOffset, d.payloadBytes, blocks));
	CHECK(blocks.size() == 1);
	const uint8_t* bp = file.data() + d.payloadOffset + blocks[0].offset;
	CHECK(bp[8] < 2);
	CHECK((fvc6::u16At(bp + 10) & 1u) != 0);
	CHECK(fvc6::u32At(bp + 52) > 0 && fvc6::u32At(bp + 52) <= 8);
	CHECK(fvc6::u32At(bp + 56) == 0);
	std::vector<ChartNote> dec;
	CHECK(decodeFileAll(file, dec));
	CHECK(dec.size() == notes.size());
	for (size_t i = 0; i < dec.size(); ++i) {
		CHECK(bitsEq(dec[i].pos, notes[i].pos));
		CHECK(bitsEq(dec[i].dur, notes[i].dur));
	}
}

static void testXorZstdFallback() {
	// Tiny non-dyadic positions with near-uniform gaps trigger XOR + shuffle +
	// zstd, with durations stored through the position sign bit and negatives
	// through the negative-sign plane.
	std::vector<ChartNote> notes;
	for (int i = 0; i < 600; ++i) {
		const double pos = 1.0e-6 + (double)i * 1.0e-9 + ((i % 7) == 0 ? 1.0e-13 : 0.0);
		const double dur = (i % 5 == 1) ? 0.125 : 0.0;
		notes.push_back(packNote(pos, dur, (uint32_t)(i % 4), 1, (uint32_t)(i % 2)));
	}
	const std::vector<uint8_t> file = fvc6::encodeFile(notes);
	fvc6::DirEntry d; fvc6::dirEntryAt(file.data(), 0, d);
	std::vector<fvc6::ShardBlockRef> blocks;
	CHECK(fvc6::parseShardBlocks(file.data() + d.payloadOffset, d.payloadBytes, blocks));
	CHECK(blocks.size() == 1);
	const uint8_t* sp = file.data() + d.payloadOffset;
	const uint8_t* bp = sp + blocks[0].offset;
	CHECK(bp[8] == 2);                       // XOR + shuffle + zstd mode
	CHECK((fvc6::u16At(bp + 10) & 1u) != 0); // has duration
	CHECK(fvc6::u32At(bp + 52) == 0);        // duration flag is in the position sign bit
	{
		const uint32_t posLen = fvc6::u32At(bp + 44);
		const uint8_t* posP = bp + 64 + fvc6::u32At(bp + 36) + fvc6::u32At(bp + 40) + fvc6::u32At(bp + 32);
		CHECK(posLen >= 8);
		CHECK(posP[0] == 0x28 && posP[1] == 0xB5 && posP[2] == 0x2F && posP[3] == 0xFD);
		CHECK(posLen < notes.size() * 8); // smaller than raw stored doubles
	}
	std::vector<ChartNote> dec;
	CHECK(decodeFileAll(file, dec));
	CHECK(dec.size() == notes.size());
	for (size_t i = 0; i < dec.size(); ++i) {
		CHECK(bitsEq(dec[i].pos, notes[i].pos));
		CHECK(bitsEq(dec[i].dur, notes[i].dur));
		CHECK(dec[i].idx == notes[i].idx && dec[i].kindLo == notes[i].kindLo);
	}

	// Negative positions with tiny residuals: negPlane must be present.
	{
		std::vector<ChartNote> negNotes;
		for (int i = 0; i < 300; ++i) {
			const double pos = -5.0e-7 + (double)i * 1.0e-9;
			negNotes.push_back(packNote(pos, 0.0, 0, 0, (uint32_t)(i % 4)));
		}
		const std::vector<uint8_t> nf = fvc6::encodeFile(negNotes);
		fvc6::DirEntry nd; fvc6::dirEntryAt(nf.data(), 0, nd);
		std::vector<fvc6::ShardBlockRef> nb;
		CHECK(fvc6::parseShardBlocks(nf.data() + nd.payloadOffset, nd.payloadBytes, nb));
		CHECK(nb.size() == 1);
		const uint8_t* nbp = nf.data() + nd.payloadOffset + nb[0].offset;
		CHECK(nbp[8] == 2);
		CHECK((fvc6::u16At(nbp + 10) & 2u) != 0);
		CHECK(fvc6::u32At(nbp + 56) > 0);
		std::vector<ChartNote> ndec;
		CHECK(decodeFileAll(nf, ndec));
		CHECK(ndec.size() == negNotes.size());
		for (size_t i = 0; i < ndec.size(); ++i) CHECK(bitsEq(ndec[i].pos, negNotes[i].pos));
	}

	// Both duration and negative positions in the XOR path.
	{
		std::vector<ChartNote> both;
		for (int i = 0; i < 200; ++i) {
			const double pos = -2.0e-6 + (double)i * 1.0e-9;
			both.push_back(packNote(pos, (i % 3 == 0) ? 0.25 : 0.0, 0, 0, (uint32_t)(i % 2)));
		}
		const std::vector<uint8_t> bf = fvc6::encodeFile(both);
		fvc6::DirEntry bd; fvc6::dirEntryAt(bf.data(), 0, bd);
		std::vector<fvc6::ShardBlockRef> bb;
		CHECK(fvc6::parseShardBlocks(bf.data() + bd.payloadOffset, bd.payloadBytes, bb));
		const uint8_t* bbp = bf.data() + bd.payloadOffset + bb[0].offset;
		CHECK(bbp[8] == 2);
		CHECK((fvc6::u16At(bbp + 10) & 3u) == 3u);
		CHECK(fvc6::u32At(bbp + 52) == 0); // hasDur in stored sign bit
		CHECK(fvc6::u32At(bbp + 56) > 0);
		std::vector<ChartNote> bdec;
		CHECK(decodeFileAll(bf, bdec));
		CHECK(bdec.size() == both.size());
		for (size_t i = 0; i < bdec.size(); ++i) {
			CHECK(bitsEq(bdec[i].pos, both[i].pos));
			CHECK(bitsEq(bdec[i].dur, both[i].dur));
		}
	}
}

static void testMajorGapFinalize() {
	// Two major gap changes inside one shard split it into three blocks.
	std::vector<ChartNote> notes;
	double t = 0.0;
	for (int i = 0; i < 30; ++i) { notes.push_back(packNote(t, 0.0, 0, 0, (uint32_t)(i % 4))); t += 0.01; }
	// Shard 1: 0.01 s gaps, then a 0.51 s jump (ratio 51) to 1.8, then
	// 0.01 s gaps, then a 0.01 -> 0.001 change (ratio 10, diff 0.009).
	t = 1.0;
	for (int i = 0; i < 30; ++i) { notes.push_back(packNote(t, 0.0, 0, 0, (uint32_t)(i % 4))); t += 0.01; }
	t = 1.8;
	for (int i = 0; i < 10; ++i) { notes.push_back(packNote(t, 0.0, 0, 0, (uint32_t)(i % 4))); t += 0.01; }
	t = 1.891;
	for (int i = 0; i < 20; ++i) { notes.push_back(packNote(t, 0.0, 0, 0, (uint32_t)(i % 4))); t += 0.001; }

	const std::vector<uint8_t> file = fvc6::encodeFile(notes);
	uint32_t sc = 0; uint64_t tn = 0;
	CHECK(fvc6::parseFile(file.data(), file.size(), sc, tn));
	CHECK(tn == notes.size());
	CHECK(sc == 2); // seconds 0 and 1
	fvc6::DirEntry d0; fvc6::dirEntryAt(file.data(), 0, d0);
	CHECK(d0.sec == 0 && d0.noteCount == 30);
	std::vector<fvc6::ShardBlockRef> b0;
	CHECK(fvc6::parseShardBlocks(file.data() + d0.payloadOffset, d0.payloadBytes, b0));
	CHECK(b0.size() == 1);

	fvc6::DirEntry d1; fvc6::dirEntryAt(file.data(), 1, d1);
	CHECK(d1.sec == 1 && d1.noteCount == 60);
	std::vector<fvc6::ShardBlockRef> b1;
	CHECK(fvc6::parseShardBlocks(file.data() + d1.payloadOffset, d1.payloadBytes, b1));
	CHECK(b1.size() == 3);
	CHECK(b1[0].noteCount == 30);
	CHECK(b1[1].noteCount == 10);
	CHECK(b1[2].noteCount == 20);
	CHECK(b1[0].firstPos == notes[30].pos);
	CHECK(b1[1].firstPos == notes[60].pos);
	CHECK(b1[2].firstPos == notes[70].pos);
	std::vector<ChartNote> dec;
	CHECK(decodeFileAll(file, dec));
	CHECK(dec.size() == notes.size());
	for (size_t i = 0; i < dec.size(); ++i) {
		CHECK(bitsEq(dec[i].pos, notes[i].pos));
		CHECK(dec[i].idx == notes[i].idx && dec[i].kindLo == notes[i].kindLo);
	}

	// Smaller changes must not split:
	// ratio 1.5 (<2x).
	{
		std::vector<ChartNote> mild;
		double s = 0.0;
		const double gaps[] = { 0.01, 0.01, 0.015, 0.015, 0.01, 0.01 };
		for (int i = 0; i < 6; ++i) { mild.push_back(packNote(s, 0.0, 0, 0, 0)); s += gaps[i]; }
		const std::vector<uint8_t> sf = fvc6::encodeFile(mild);
		fvc6::DirEntry sd; fvc6::dirEntryAt(sf.data(), 0, sd);
		std::vector<fvc6::ShardBlockRef> sb;
		CHECK(fvc6::parseShardBlocks(sf.data() + sd.payloadOffset, sd.payloadBytes, sb));
		CHECK(sb.size() == 1);
	}
	// Ratio 4 but diff 2e-5 (<1e-4) does not split.
	{
		std::vector<ChartNote> tiny;
		double s = 0.0;
		const double gaps[] = { 0.00001, 0.00001, 0.00003, 0.00003, 0.00001, 0.00001 };
		for (int i = 0; i < 6; ++i) { tiny.push_back(packNote(s, 0.0, 0, 0, 0)); s += gaps[i]; }
		const std::vector<uint8_t> tf2 = fvc6::encodeFile(tiny);
		fvc6::DirEntry td2; fvc6::dirEntryAt(tf2.data(), 0, td2);
		std::vector<fvc6::ShardBlockRef> tb2;
		CHECK(fvc6::parseShardBlocks(tf2.data() + td2.payloadOffset, td2.payloadBytes, tb2));
		CHECK(tb2.size() == 1);
	}
	// Major change at a ratio of exactly 2 with diff >= 1e-4 splits.
	{
		std::vector<ChartNote> two;
		double s = 0.0;
		const double gaps[] = { 0.01, 0.01, 0.02, 0.02, 0.02, 0.02 };
		for (int i = 0; i < 6; ++i) { two.push_back(packNote(s, 0.0, 0, 0, 0)); s += gaps[i]; }
		const std::vector<uint8_t> tf = fvc6::encodeFile(two);
		fvc6::DirEntry td; fvc6::dirEntryAt(tf.data(), 0, td);
		std::vector<fvc6::ShardBlockRef> tb;
		CHECK(fvc6::parseShardBlocks(tf.data() + td.payloadOffset, td.payloadBytes, tb));
		CHECK(tb.size() == 2);
		CHECK(tb[0].noteCount == 3); // notes 0,1,2 then the 0.02 gap triggers the split
		CHECK(tb[1].noteCount == 3);
	}
	// Decreasing positions split blocks.
	{
		std::vector<ChartNote> unsorted;
		unsorted.push_back(packNote(3.0, 0.0, 0, 0, 0));
		unsorted.push_back(packNote(2.0, 0.0, 0, 0, 0));
		unsorted.push_back(packNote(2.5, 0.0, 0, 0, 0));
		std::vector<uint8_t> sh = fvc6::encodeShard(unsorted.data(), unsorted.size());
		std::vector<fvc6::ShardBlockRef> b;
		CHECK(fvc6::parseShardBlocks(sh.data(), sh.size(), b));
		CHECK(b.size() == 2);
		CHECK(b[0].noteCount == 1 && b[1].noteCount == 2);
	}
}

static void testFileErrors() {
	std::vector<ChartNote> notes = makeRegularChart(50, 0.0, 0.015625, 0.0);
	const std::vector<uint8_t> file = fvc6::encodeFile(notes);
	uint32_t sc = 0; uint64_t tn = 0;
	CHECK(fvc6::parseFile(file.data(), file.size(), sc, tn));
	CHECK(sc == 1 && tn == 50);

	// Empty chart: zero shards, 64-byte file.
	{
		const std::vector<uint8_t> e = fvc6::encodeFile({});
		CHECK(e.size() == 64);
		uint32_t esc = 1; uint64_t etn = 1;
		CHECK(fvc6::parseFile(e.data(), e.size(), esc, etn));
		CHECK(esc == 0 && etn == 0);
	}
	// Bad magic, version, header size, truncation.
	{
		std::vector<uint8_t> b = file;
		b[0] = 'X';
		CHECK(!fvc6::parseFile(b.data(), b.size(), sc, tn));
		b = file; b[4] = 3;
		CHECK(!fvc6::parseFile(b.data(), b.size(), sc, tn));
		b = file; b[6] = 32;
		CHECK(!fvc6::parseFile(b.data(), b.size(), sc, tn));
		CHECK(!fvc6::parseFile(file.data(), 40, sc, tn));
		CHECK(!fvc6::parseFile(file.data(), file.size() - 1, sc, tn));
		// Huge shard count.
		b = file;
		b[12] = 0xFF; b[13] = 0xFF; b[14] = 0xFF; b[15] = 0x7F;
		CHECK(!fvc6::parseFile(b.data(), b.size(), sc, tn));
	}
	// Zero-note shards and blocks are rejected (no empty-vector indexing).
	{
		std::vector<uint64_t> none;
		std::vector<uint8_t> emptyGap;
		CHECK(fvc6::encodeGapDictRle(none, emptyGap));
		fvc6::ByteWriter w;
		w.put32(0x32423646u); // F6B2
		w.put32(0);           // n = 0
		w.put8(0); w.put8(0); // posMode 0, E 0
		w.put16(0);
		w.put32(0); w.put32(0); w.put32(0);
		w.put64(0);
		w.put32(0); w.put32(0); w.put32(0);
		w.put32((uint32_t)emptyGap.size());
		w.put32(0); w.put32(0); w.put32(0); w.put32(0);
		w.putBytes(emptyGap.data(), emptyGap.size());
		std::vector<ChartNote> out;
		CHECK(!fvc6::decodeBlock(w.b.data(), w.b.size(), out));

		// A valid shard edited to zero notes or a zero block count is rejected.
		fvc6::DirEntry d; fvc6::dirEntryAt(file.data(), 0, d);
		std::vector<uint8_t> sh(file.begin() + (long)d.payloadOffset, file.begin() + (long)(d.payloadOffset + d.payloadBytes));
		std::vector<uint8_t> z = sh;
		z[12] = z[13] = z[14] = z[15] = 0; // shard noteCount = 0
		CHECK(!fvc6::decodeShard(z.data(), z.size(), out));
		z = sh;
		z[8] = z[9] = z[10] = z[11] = 0; // blockCount = 0
		CHECK(!fvc6::decodeShard(z.data(), z.size(), out));
		z = sh;
		z[48] = z[49] = z[50] = z[51] = 0; // first block dir noteCount = 0
		CHECK(!fvc6::decodeShard(z.data(), z.size(), out));
	}
	// Shard and block corruption.
	{
		fvc6::DirEntry d; fvc6::dirEntryAt(file.data(), 0, d);
		std::vector<uint8_t> sh(file.begin() + (long)d.payloadOffset, file.begin() + (long)(d.payloadOffset + d.payloadBytes));
		std::vector<ChartNote> out;
		CHECK(fvc6::decodeShard(sh.data(), sh.size(), out));
		std::vector<uint8_t> b = sh;
		b[0] = 'X';
		CHECK(!fvc6::decodeShard(b.data(), b.size(), out));
		b = sh; b[5] = 9; // shard version
		CHECK(!fvc6::decodeShard(b.data(), b.size(), out));
		CHECK(!fvc6::decodeShard(sh.data(), sh.size() - 1, out));
		std::vector<fvc6::ShardBlockRef> blocks;
		CHECK(fvc6::parseShardBlocks(sh.data(), sh.size(), blocks));
		CHECK(blocks.size() == 1);
		std::vector<uint8_t> blk(sh.begin() + (long)blocks[0].offset, sh.begin() + (long)(blocks[0].offset + blocks[0].bytes));
		std::vector<ChartNote> bout;
		CHECK(fvc6::decodeBlock(blk.data(), blk.size(), bout));
		std::vector<uint8_t> c = blk;
		c[0] = 'X';
		CHECK(!fvc6::decodeBlock(c.data(), c.size(), bout));
		c = blk; c[8] = 6; // invalid posMode (4/5 are tick zstd modes)
		CHECK(!fvc6::decodeBlock(c.data(), c.size(), bout));
		c = blk; c[9] = 63; // scale exponent too large
		CHECK(!fvc6::decodeBlock(c.data(), c.size(), bout));
		c = blk; // noteCount > block limit
		const uint32_t huge = fvc6::kMaxBlockNotes + 1;
		c[4] = (uint8_t)(huge & 0xFF); c[5] = (uint8_t)((huge >> 8) & 0xFF);
		c[6] = (uint8_t)((huge >> 16) & 0xFF); c[7] = (uint8_t)((huge >> 24) & 0xFF);
		CHECK(!fvc6::decodeBlock(c.data(), c.size(), bout));
		CHECK(!fvc6::decodeBlock(blk.data(), blk.size() - 1, bout));
		// Missing negative-sign plane in a double mode with anyNeg.
		if (blk.size() > 64) {
			// Craft a 2-note raw-double block with anyNeg but no negPlane.
			fvc6::ByteWriter w;
			w.put32(0x32423646u);
			w.put32(2);
			w.put8(3); w.put8(0);
			w.put16(2); // anyNeg
			w.put32(0); w.put32(0); w.put32(0);
			w.put64(0);
			auto lane = fvc6::encodeFieldStream({ 0, 0 }, 0, fvc6::kLaneTag);
			auto type = fvc6::encodeFieldStream({ 0, 0 }, 0, fvc6::kTypeTag);
			auto idx = fvc6::encodeFieldStream({ 0, 0 }, 0, fvc6::kIndexTag);
			std::vector<uint8_t> pos(16, 0);
			w.put32((uint32_t)lane.size()); w.put32((uint32_t)type.size()); w.put32((uint32_t)idx.size());
			w.put32((uint32_t)pos.size()); w.put32(0); w.put32(0); w.put32(0); w.put32(0);
			w.putBytes(lane.data(), lane.size());
			w.putBytes(type.data(), type.size());
			w.putBytes(idx.data(), idx.size());
			w.putBytes(pos.data(), pos.size());
			CHECK(!fvc6::decodeBlock(w.b.data(), w.b.size(), bout));
		}
	}
}

static void testLargeDictionary() {
	// >65,536 distinct duration values in one adaptive block: both the legacy
	// gap-dict decoder and the streaming duration cursor must handle it.
	const size_t n = (size_t)fvc6::kDeltaLimitStart + 464; // 66,000 notes
	const double step = std::ldexp(1.0, -17);
	std::vector<ChartNote> notes;
	notes.reserve(n);
	for (size_t i = 0; i < n; ++i) {
		const double pos = (double)i * step;
		const double dur = (double)(i + 1) * 1.0e-6;
		// One lane keeps this a flat block so the flat duration stream holds
		// all >65,536 dictionary entries.
		notes.push_back(packNote(pos, dur, (uint32_t)(i % 4), (uint32_t)((i / 4) % 2), 0u));
	}
	const std::vector<uint8_t> file = fvc6::encodeFile(notes);
	fvc6::DirEntry d; fvc6::dirEntryAt(file.data(), 0, d);
	CHECK(d.noteCount == n);
	const uint8_t* sp = file.data() + d.payloadOffset;
	std::vector<fvc6::ShardBlockRef> blocks;
	CHECK(fvc6::parseShardBlocks(sp, d.payloadBytes, blocks));
	CHECK(blocks.size() == 1 && blocks[0].noteCount == n);
	const uint8_t* bp = sp + blocks[0].offset;
	const uint32_t l0 = fvc6::u32At(bp + 32), l1 = fvc6::u32At(bp + 36), l2 = fvc6::u32At(bp + 40);
	const uint32_t l3 = fvc6::u32At(bp + 44), l4 = fvc6::u32At(bp + 48);
	const uint8_t* durP = bp + 64 + l0 + l1 + l2 + l3;
	fvc6::ByteReader r(durP, l4);
	const uint64_t dictCount = r.getVarint();
	CHECK(r.ok && dictCount > 65536);
	std::vector<ChartNote> dec;
	CHECK(fvc6::decodeShard(sp, d.payloadBytes, dec));
	CHECK(dec.size() == n);
	bool ok = dec.size() == n;
	for (size_t i = 0; i < dec.size() && ok; ++i) if (!noteBitsEq(dec[i], notes[i])) ok = false;
	CHECK(ok);
	std::vector<ChartNote> win;
	const double wf = notes[65000].pos;
	const double wt = notes[n - 1].pos + step;
	CHECK(fvc6::decodeShardWindow(sp, d.payloadBytes, wf, wt, 0.0, win));
	CHECK(win.size() == 1000);
	CHECK(fvc6::isPowerOfTwoSize(win.capacity()) && win.capacity() >= win.size());
	ok = win.size() == 1000;
	for (size_t i = 0; i < win.size() && ok; ++i) if (!noteBitsEq(win[i], notes[65000 + i])) ok = false;
	CHECK(ok);
}

static bool sliceBlockWindow(const std::vector<uint8_t>& blk, double from, double to,
		std::vector<ChartNote>& out) {
	out.clear();
	fvc6::WindowFilter wf(from, to, 0.0);
	return fvc6::decodeBlockPartialImpl(blk.data(), blk.size(), false, 0, 0, &wf, out, nullptr, 0);
}

static bool notesEqualRange(const std::vector<ChartNote>& got, const std::vector<ChartNote>& all,
		size_t start, size_t count) {
	if (got.size() != count) return false;
	for (size_t i = 0; i < got.size(); ++i)
		if (!noteBitsEq(got[i], all[start + i])) return false;
	return true;
}

static void testSeekCheckpoints() {
	// Tick RLE gaps (sub-mode 0 runs), field RLE runs, duration RLE runs and a
	// duration bit plane with long runs: 786,432 notes (3 strides) gives two
	// checkpoints and an exact stride-multiple length.
	{
		const uint32_t n = 786432;
		std::vector<ChartNote> notes;
		notes.reserve(n);
		int64_t curTick = 0;
		uint32_t durSeq = 0;
		for (uint32_t i = 0; i < n; ++i) {
			if (i > 0) curTick += 1 + (int64_t)((i / 1000) % 20);
			const double pos = std::ldexp((double)curTick, -24);
			const bool hasD = (i >= 100000 && i < 101000)
				|| (i >= 350000 && i < 350400) || (i >= 600000 && i < 600700);
			const double dur = hasD ? (0.0625 + (double)(durSeq++ % 8192) * 1e-5) : 0.0;
			const uint32_t type = (i / 1000) % 500;
			const uint32_t idx = i % 5;
			const uint32_t lane = i % 3;
			notes.push_back(packNote(pos, dur, idx, type, lane));
		}
		const std::vector<uint8_t> blk = fvc6::encodeBlock(notes.data(), n, 4);
		CHECK(!blk.empty());
		fvc6::BlockView v;
		CHECK(v.parse(blk.data(), blk.size()));
		CHECK(fvc6::isTickPosMode(v.posMode));
		CHECK(v.typeP[0] == 1); // field RLE runs are checked by seeking
		CHECK(v.seekLen > 0);
		fvc6::SeekTable st;
		CHECK(fvc6::loadSeekTable(v, st));
		CHECK(st.present && st.stride == fvc6::kSeekStride && st.count == 2);

		std::vector<ChartNote> full;
		CHECK(fvc6::decodeBlock(blk.data(), blk.size(), full));
		CHECK((size_t)full.size() == n);
		bool allOk = full.size() == n;
		for (size_t i = 0; i < full.size() && allOk; ++i)
			if (!noteBitsEq(full[i], notes[i])) allOk = false;
		CHECK(allOk);
		std::vector<ChartNote> emptyRank;
		CHECK(fvc6::decodeBlockPartialImpl(blk.data(), blk.size(), true, n, n, nullptr, emptyRank, nullptr, 0));
		CHECK(emptyRank.empty());

		std::vector<ChartNote> win;
		CHECK(sliceBlockWindow(blk, notes[600200].pos, notes[600500].pos, win));
		CHECK(win.size() == 300);
		{ bool ok = true; for (size_t i = 0; i < win.size() && ok; ++i) if (!noteBitsEq(win[i], notes[600200 + i])) ok = false; CHECK(ok); }
		CHECK(sliceBlockWindow(blk, notes[n - 500].pos, notes[n - 1].pos + 1.0, win));
		CHECK(notesEqualRange(win, notes, n - 500, 500));
		ChartNote rn;
		CHECK(fvc6::decodeBlockRank(blk.data(), blk.size(), n - 123, rn));
		CHECK(noteBitsEq(rn, notes[n - 123]));
		uint32_t rank = 0; bool found = false;
		CHECK(fvc6::blockRankAtOrAfter(blk.data(), blk.size(), notes[600250].pos, false, rank, found));
		CHECK(found && rank == 600250);
		CHECK(fvc6::blockRankAtOrAfter(blk.data(), blk.size(), notes[600250].pos, true, rank, found));
		CHECK(found && rank == 600251);
		CHECK(fvc6::blockRankAtOrAfter(blk.data(), blk.size(), notes[n - 500].pos, false, rank, found));
		CHECK(found && rank == n - 500);

		// Corrupt checkpoint frame and header length are rejected.
		std::vector<uint8_t> bad = blk;
		bad[(size_t)(v.seekP - blk.data()) + 4] ^= 0xAA;
		CHECK(!fvc6::decodeBlockRank(bad.data(), bad.size(), 100, rn));
		CHECK(!fvc6::blockRankAtOrAfter(bad.data(), bad.size(), notes[600250].pos, false, rank, found));
		CHECK(sliceBlockWindow(bad, notes[600200].pos, notes[600500].pos, win) == false);
		std::vector<ChartNote> out;
		CHECK(!fvc6::decodeBlock(bad.data(), bad.size(), out));
		bad = blk;
		bad.back() ^= 0x01; // zstd content checksum
		CHECK(!fvc6::decodeBlock(bad.data(), bad.size(), out));
		CHECK(!fvc6::decodeBlockRank(bad.data(), bad.size(), 100, rn));
		bad = blk;
		bad.pop_back(); // truncate the seek frame
		CHECK(!fvc6::decodeBlock(bad.data(), bad.size(), out));
		bad = blk;
		fvc6::w32At(bad.data() + 60, v.seekLen + 1);
		CHECK(!fvc6::decodeBlock(bad.data(), bad.size(), out));
		// A record with a valid checksum but an out-of-range cursor offset is rejected.
		std::vector<uint8_t> modRaw = st.raw;
		fvc6::w32At(modRaw.data() + 1 * fvc6::kSeekRecordBytes + 104, 0xFFFFFFFFu); // hasDur.byteOffset
		const std::vector<uint8_t> modFrame = fvc6::zstdWrapChecksum(modRaw);
		CHECK(!modFrame.empty());
		std::vector<uint8_t> rebuilt(blk.begin(), blk.begin() + (v.seekP - blk.data()));
		fvc6::ByteWriter sw;
		sw.put32(st.stride);
		sw.putBytes(modFrame.data(), modFrame.size());
		fvc6::w32At(rebuilt.data() + 60, (uint32_t)sw.b.size());
		rebuilt.insert(rebuilt.end(), sw.b.begin(), sw.b.end());
		CHECK(sliceBlockWindow(rebuilt, notes[600200].pos, notes[600500].pos, win) == false);
		CHECK(!fvc6::decodeBlockRank(rebuilt.data(), rebuilt.size(), 600250, rn));
		CHECK(fvc6::decodeBlock(rebuilt.data(), rebuilt.size(), out));
	}

	// Chords spanning a checkpoint boundary: strict/non-strict bounds and a
	// window starting just after the chord still select the right ranks.
	{
		const uint32_t n = 300000;
		const uint32_t chordStart = 262140, chordEnd = 262150;
		std::vector<ChartNote> notes;
		notes.reserve(n);
		for (uint32_t i = 0; i < n; ++i) {
			const uint32_t ti = (i >= chordStart && i < chordEnd) ? chordStart : i;
			const double pos = std::ldexp((double)ti, -20);
			notes.push_back(packNote(pos, 0.0, i % 5, 0, 0));
		}
		const std::vector<uint8_t> blk = fvc6::encodeBlock(notes.data(), n, 4);
		CHECK(!blk.empty());
		fvc6::BlockView v;
		CHECK(v.parse(blk.data(), blk.size()));
		CHECK(fvc6::isTickPosMode(v.posMode));
		fvc6::SeekTable st;
		CHECK(fvc6::loadSeekTable(v, st));
		CHECK(st.present && st.count == 1 && st.stride == fvc6::kSeekStride);
		std::vector<ChartNote> full;
		CHECK(fvc6::decodeBlock(blk.data(), blk.size(), full));
		CHECK(full.size() == n);
		bool allOk = full.size() == n;
		for (size_t i = 0; i < full.size() && allOk; ++i)
			if (!noteBitsEq(full[i], notes[i])) allOk = false;
		CHECK(allOk);
		const double chordPos = notes[chordStart].pos;
		const double below = std::nextafter(chordPos, -1e300);
		const double above = std::nextafter(chordPos, 1e300);
		uint32_t rank = 0; bool found = false;
		CHECK(fvc6::blockRankAtOrAfter(blk.data(), blk.size(), chordPos, false, rank, found));
		CHECK(found && rank == chordStart);
		CHECK(fvc6::blockRankAtOrAfter(blk.data(), blk.size(), chordPos, true, rank, found));
		CHECK(found && rank == chordEnd);
		CHECK(fvc6::blockRankAtOrAfter(blk.data(), blk.size(), below, false, rank, found));
		CHECK(found && rank == chordStart);
		CHECK(fvc6::blockRankAtOrAfter(blk.data(), blk.size(), below, true, rank, found));
		CHECK(found && rank == chordStart);
		CHECK(fvc6::blockRankAtOrAfter(blk.data(), blk.size(), above, false, rank, found));
		CHECK(found && rank == chordEnd);
		CHECK(fvc6::blockRankAtOrAfter(blk.data(), blk.size(), above, true, rank, found));
		CHECK(found && rank == chordEnd);
		std::vector<ChartNote> win;
		CHECK(sliceBlockWindow(blk, chordPos, notes[chordEnd].pos, win));
		CHECK(win.size() == (size_t)(chordEnd - chordStart));
		bool chordOk = win.size() == (size_t)(chordEnd - chordStart);
		for (size_t i = 0; i < win.size() && chordOk; ++i)
			if (!noteBitsEq(win[i], notes[chordStart + i])) chordOk = false;
		CHECK(chordOk);
		CHECK(sliceBlockWindow(blk, above, notes[chordEnd + 10].pos, win));
		CHECK(notesEqualRange(win, notes, chordEnd, 10));
		ChartNote rn;
		CHECK(fvc6::decodeBlockRank(blk.data(), blk.size(), chordStart + 3, rn));
		CHECK(noteBitsEq(rn, notes[chordStart + 3]));
		CHECK(fvc6::decodeBlockRank(blk.data(), blk.size(), chordEnd, rn));
		CHECK(noteBitsEq(rn, notes[chordEnd]));
	}

	// Chunked tick zstd stream: sequential reads cross chunks, direct seeks
	// load only the target chunk, and old single-frame streams still work.
	{
		std::vector<uint8_t> payload(200000);
		for (size_t i = 0; i < payload.size(); ++i)
			payload[i] = (uint8_t)((i * 37u) ^ (i >> 8) ^ (i >> 16));
		const std::vector<uint8_t> ch = fvc6::zstdWrapChunked(payload);
		CHECK(!ch.empty());
		CHECK(fvc6::u32At(ch.data()) == fvc6::kTickZstdChunkMagic);
		{
			fvc6::ZstdByteStream z;
			CHECK(z.init(ch.data(), ch.size(), payload.size()));
			bool ok = true;
			for (size_t i = 0; i < payload.size(); ++i) {
				uint8_t b = 0;
				if (!z.getByte(b) || b != payload[i]) { ok = false; break; }
			}
			CHECK(ok);
			CHECK(z.atEnd());
		}
		{
			const uint64_t target = payload.size() - 1234;
			fvc6::ZstdByteStream z;
			CHECK(z.init(ch.data(), ch.size(), payload.size()));
			CHECK(z.seekOutput(target));
			bool ok = true;
			for (size_t i = (size_t)target; i < payload.size(); ++i) {
				uint8_t b = 0;
				if (!z.getByte(b) || b != payload[i]) { ok = false; break; }
			}
			CHECK(ok);
			CHECK(z.atEnd());
		}
		{
			// Read a prefix (like a dictionary) then seek near the end.
			fvc6::ZstdByteStream z;
			CHECK(z.init(ch.data(), ch.size(), payload.size()));
			bool pre = true;
			for (size_t i = 0; i < 1000; ++i) {
				uint8_t b = 0;
				if (!z.getByte(b) || b != payload[i]) { pre = false; break; }
			}
			CHECK(pre);
			const uint64_t target = payload.size() - 77;
			CHECK(z.seekOutput(target));
			bool ok = true;
			for (size_t i = (size_t)target; i < payload.size(); ++i) {
				uint8_t b = 0;
				if (!z.getByte(b) || b != payload[i]) { ok = false; break; }
			}
			CHECK(ok);
			CHECK(z.atEnd());
		}
		{
			std::vector<uint8_t> bad = ch;
			const uint32_t r0 = fvc6::u32At(bad.data() + 12);
			const uint32_t r1 = fvc6::u32At(bad.data() + 20);
			fvc6::w32At(bad.data() + 12, r0 + 1);
			fvc6::w32At(bad.data() + 20, r1 - 1);
			fvc6::ZstdByteStream z;
			CHECK(z.init(bad.data(), bad.size(), payload.size()));
			uint8_t b = 0;
			CHECK(!z.getByte(b));
		}
		{
			const std::vector<uint8_t> single = fvc6::zstdWrap(payload);
			const uint64_t target = payload.size() - 1234;
			fvc6::ZstdByteStream z;
			CHECK(z.init(single.data(), single.size(), payload.size()));
			CHECK(z.seekOutput(target));
			bool ok = true;
			for (size_t i = (size_t)target; i < payload.size(); ++i) {
				uint8_t b = 0;
				if (!z.getByte(b) || b != payload[i]) { ok = false; break; }
			}
			CHECK(ok);
			CHECK(z.atEnd());
		}
	}

	// Mode 6 with negative-position bit plane runs, distinct duration RLE
	// (sub-mode 0), and field runs. Checkpoints are chunk aligned.
	{
		const uint32_t n = 300000;
		std::vector<ChartNote> notes;
		notes.reserve(n);
		uint32_t durSeq = 0;
		for (uint32_t i = 0; i < n; ++i) {
			const double pos = -1.0e-4 + (double)i * 1.0e-9 + (double)(i % 7) * 1.0e-13;
			const bool hasD = (i % 13 == 4) || (i >= 200000 && ((i / 500) % 2) == 0);
			const double dur = hasD ? (0.0625 + (double)((durSeq++ % 40000)) * 1e-6) : 0.0;
			notes.push_back(packNote(pos, dur, i % 7, (i / 2000) % 1000, i % 4));
		}
		const std::vector<uint8_t> blk = fvc6::encodeBlock(notes.data(), n, 4);
		CHECK(!blk.empty());
		fvc6::BlockView v;
		CHECK(v.parse(blk.data(), blk.size()));
		CHECK(v.posMode == 6);
		CHECK(v.seekLen > 0);
		fvc6::SeekTable st;
		CHECK(fvc6::loadSeekTable(v, st));
		CHECK(st.present && st.stride == fvc6::kXorChunkNotes && st.count == 4);

		std::vector<ChartNote> full;
		CHECK(fvc6::decodeBlock(blk.data(), blk.size(), full));
		CHECK((size_t)full.size() == n);
		bool allOk = full.size() == n;
		for (size_t i = 0; i < full.size() && allOk; ++i)
			if (!noteBitsEq(full[i], notes[i])) allOk = false;
		CHECK(allOk);

		// The same block with the appended checkpoint table removed is a valid
		// old block and still decodes (sequentially loading mode-6 chunks).
		{
			std::vector<uint8_t> oldBlk(blk.begin(), blk.begin() + (v.seekP - blk.data()));
			fvc6::w32At(oldBlk.data() + 60, 0);
			fvc6::BlockView ov;
			CHECK(ov.parse(oldBlk.data(), oldBlk.size()));
			CHECK(ov.seekLen == 0);
			std::vector<ChartNote> oldFull;
			CHECK(fvc6::decodeBlock(oldBlk.data(), oldBlk.size(), oldFull));
			CHECK(oldFull.size() == n);
			bool oldAllOk = oldFull.size() == n;
			for (size_t i = 0; i < oldFull.size() && oldAllOk; ++i)
				if (!noteBitsEq(oldFull[i], notes[i])) oldAllOk = false;
			CHECK(oldAllOk);
			std::vector<ChartNote> oldWin;
			CHECK(sliceBlockWindow(oldBlk, notes[295000].pos, notes[297000].pos, oldWin));
			CHECK(notesEqualRange(oldWin, notes, 295000, 2000));
			ChartNote orn;
			CHECK(fvc6::decodeBlockRank(oldBlk.data(), oldBlk.size(), 295123, orn));
			CHECK(noteBitsEq(orn, notes[295123]));
		}

		std::vector<ChartNote> win;
		CHECK(sliceBlockWindow(blk, notes[295000].pos, notes[297000].pos, win));
		CHECK(notesEqualRange(win, notes, 295000, 2000));
		// Starts at the 65536 checkpoint inside the negative-prefix run and
		// crosses into positive notes.
		CHECK(sliceBlockWindow(blk, notes[80000].pos, notes[100500].pos, win));
		CHECK(notesEqualRange(win, notes, 80000, 20500));
		ChartNote rn;
		CHECK(fvc6::decodeBlockRank(blk.data(), blk.size(), 70001, rn));
		CHECK(noteBitsEq(rn, notes[70001]));
		CHECK(std::signbit(rn.pos));
		CHECK(fvc6::decodeBlockRank(blk.data(), blk.size(), 295123, rn));
		CHECK(noteBitsEq(rn, notes[295123]));
		uint32_t rank = 0; bool found = false;
		CHECK(fvc6::blockRankAtOrAfter(blk.data(), blk.size(), notes[70001].pos, false, rank, found));
		CHECK(found && rank == 70001);
		CHECK(fvc6::blockRankAtOrAfter(blk.data(), blk.size(), notes[70001].pos, true, rank, found));
		CHECK(found && rank == 70002);
		CHECK(fvc6::blockRankAtOrAfter(blk.data(), blk.size(), notes[295000].pos, false, rank, found));
		CHECK(found && rank == 295000);
	}

	// Raw field streams (mode 0) and tick varint/zstd position (inner mode 1)
	// with one checkpoint just above the general stride.
	{
		const uint32_t n = 262200;
		std::vector<ChartNote> notes;
		notes.reserve(n);
		int64_t curTick = 0;
		uint64_t rs = 0x123456789ABCDEF0ull;
		auto nextRand = [&]() {
			rs += 0x9E3779B97F4A7C15ull;
			uint64_t z = rs;
			z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
			z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
			z ^= z >> 31;
			return (uint32_t)(z >> 32);
		};
		for (uint32_t i = 0; i < n; ++i) {
			if (i > 0) curTick += 1 + (int64_t)(nextRand() & 0xFFFFFu);
			const double pos = std::ldexp((double)curTick, -50);
			notes.push_back(packNote(pos, 0.0, nextRand(), nextRand() & 0xFFFFFFu, nextRand() & 0xFFu));
		}
		const std::vector<uint8_t> blk = fvc6::encodeBlock(notes.data(), n, 4);
		CHECK(!blk.empty());
		fvc6::BlockView v;
		CHECK(v.parse(blk.data(), blk.size()));
		CHECK(v.posMode == 1 || v.posMode == 5);
		CHECK(v.lens[3] > 0);
		CHECK(v.laneP[0] == 0 && v.typeP[0] == 0 && v.indexP[0] == 0);
		CHECK(v.seekLen > 0);
		fvc6::SeekTable st;
		CHECK(fvc6::loadSeekTable(v, st));
		CHECK(st.present && st.stride == fvc6::kSeekStride && st.count == 1);

		std::vector<ChartNote> full;
		CHECK(fvc6::decodeBlock(blk.data(), blk.size(), full));
		CHECK((size_t)full.size() == n);
		bool allOk = full.size() == n;
		for (size_t i = 0; i < full.size() && allOk; ++i)
			if (!noteBitsEq(full[i], notes[i])) allOk = false;
		CHECK(allOk);
		{
			std::vector<uint8_t> oldBlk(blk.begin(), blk.begin() + (v.seekP - blk.data()));
			fvc6::w32At(oldBlk.data() + 60, 0);
			fvc6::BlockView ov;
			CHECK(ov.parse(oldBlk.data(), oldBlk.size()));
			CHECK(ov.seekLen == 0);
			std::vector<ChartNote> oldFull;
			CHECK(fvc6::decodeBlock(oldBlk.data(), oldBlk.size(), oldFull));
			CHECK(oldFull.size() == n);
			bool oldAllOk = oldFull.size() == n;
			for (size_t i = 0; i < oldFull.size() && oldAllOk; ++i)
				if (!noteBitsEq(oldFull[i], notes[i])) oldAllOk = false;
			CHECK(oldAllOk);
			std::vector<ChartNote> oldWin;
			CHECK(sliceBlockWindow(oldBlk, notes[262150].pos, notes[n - 1].pos + 1.0, oldWin));
			CHECK(notesEqualRange(oldWin, notes, 262150, n - 262150));
		}
		std::vector<ChartNote> win;
		CHECK(sliceBlockWindow(blk, notes[262150].pos, notes[n - 1].pos + 1.0, win));
		CHECK(notesEqualRange(win, notes, 262150, n - 262150));
		ChartNote rn;
		CHECK(fvc6::decodeBlockRank(blk.data(), blk.size(), n - 1, rn));
		CHECK(noteBitsEq(rn, notes[n - 1]));
		uint32_t rank = 0; bool found = false;
		CHECK(fvc6::blockRankAtOrAfter(blk.data(), blk.size(), notes[262150].pos, false, rank, found));
		CHECK(found && rank == 262150);
	}

	// Chunked tick zstd position streams (mode 4/5): large blocks use the
	// chunked frame format, while small blocks still use a single frame.
	{
		auto makeNotes = [](uint32_t n) {
			std::vector<ChartNote> notes;
			notes.reserve(n);
			int64_t curTick = 0;
			for (uint32_t i = 0; i < n; ++i) {
				if (i > 0) curTick += 1 + (int64_t)((i * 7u + (i / 97u) * 13u) % 97u);
				const double pos = std::ldexp((double)curTick, -20);
				notes.push_back(packNote(pos, 0.0, i % 7, i % 5, i % 3));
			}
			return notes;
		};
		{
			const uint32_t n = 300000;
			const std::vector<ChartNote> notes = makeNotes(n);
			const std::vector<uint8_t> blk = fvc6::encodeBlock(notes.data(), n, 4);
			CHECK(!blk.empty());
			fvc6::BlockView v;
			CHECK(v.parse(blk.data(), blk.size()));
			CHECK(v.posMode == 4 || v.posMode == 5);
			CHECK(v.lens[3] >= 8 && fvc6::u32At(v.posP) == fvc6::kTickZstdChunkMagic);
			fvc6::SeekTable st;
			CHECK(fvc6::loadSeekTable(v, st));
			CHECK(st.present && st.stride == fvc6::kSeekStride && st.count == 1);
			std::vector<ChartNote> full;
			CHECK(fvc6::decodeBlock(blk.data(), blk.size(), full));
			CHECK(notesEqualRange(full, notes, 0, n));
			std::vector<ChartNote> win;
			CHECK(sliceBlockWindow(blk, notes[n - 1500].pos, notes[n - 1].pos + 1e-12, win));
			CHECK(notesEqualRange(win, notes, n - 1500, 1500));
			ChartNote rn;
			CHECK(fvc6::decodeBlockRank(blk.data(), blk.size(), n - 1, rn));
			CHECK(noteBitsEq(rn, notes[n - 1]));
			uint32_t rank = 0; bool found = false;
			CHECK(fvc6::blockRankAtOrAfter(blk.data(), blk.size(), notes[n - 500].pos, false, rank, found));
			CHECK(found && rank == n - 500);
			CHECK(fvc6::blockRankAtOrAfter(blk.data(), blk.size(), notes[n - 500].pos, true, rank, found));
			CHECK(found && rank == n - 499);
		}
		{
			const uint32_t n = 5000;
			const std::vector<ChartNote> notes = makeNotes(n);
			const std::vector<uint8_t> blk = fvc6::encodeBlock(notes.data(), n, 4);
			CHECK(!blk.empty());
			fvc6::BlockView v;
			CHECK(v.parse(blk.data(), blk.size()));
			CHECK(v.posMode == 4 || v.posMode == 5);
			CHECK(v.lens[3] >= 4 && fvc6::u32At(v.posP) != fvc6::kTickZstdChunkMagic);
			std::vector<ChartNote> full;
			CHECK(fvc6::decodeBlock(blk.data(), blk.size(), full));
			CHECK(notesEqualRange(full, notes, 0, n));
			std::vector<ChartNote> win;
			CHECK(sliceBlockWindow(blk, notes[n - 500].pos, notes[n - 1].pos + 1e-12, win));
			CHECK(notesEqualRange(win, notes, n - 500, 500));
		}
	}
}

static void testParallelFullDecode() {
	// Two blocks in one second, 6000 notes: file decode, shard decode and the
	// streaming block visitor all take their parallel block paths here.
	std::vector<ChartNote> notes;
	double t = 0.0;
	for (int i = 0; i < 3000; ++i) {
		notes.push_back(packNote(t, (i % 17 == 3) ? 0.25 : 0.0,
			(uint32_t)(i % 4), (uint32_t)(i % 3), (uint32_t)(i % 2)));
		t += 0.00001;
	}
	t += 0.001;
	for (int i = 0; i < 3000; ++i) {
		notes.push_back(packNote(t, (i % 19 == 5) ? 0.125 : 0.0,
			(uint32_t)(i % 5), (uint32_t)(i % 4), (uint32_t)(i % 3)));
		t += 0.00001;
	}
	const std::vector<uint8_t> file = fvc6::encodeFile(notes);
	uint32_t sc = 0; uint64_t tn = 0;
	CHECK(fvc6::parseFile(file.data(), file.size(), sc, tn));
	CHECK(sc == 1 && tn == notes.size());
	fvc6::DirEntry d; fvc6::dirEntryAt(file.data(), 0, d);
	const uint8_t* sp = file.data() + d.payloadOffset;
	std::vector<fvc6::ShardBlockRef> blocks;
	CHECK(fvc6::parseShardBlocks(sp, d.payloadBytes, blocks));
	CHECK(blocks.size() == 2);

	// Serial and parallel full-file decode produce the same notes.
	for (const char* threads : { "1", "8" }) {
		_putenv_s("FVC6_THREADS", threads);
		std::vector<ChartNote> dec;
		CHECK(fvc6::decodeFile(file.data(), file.size(), dec));
		CHECK(notesEqualRange(dec, notes, 0, notes.size()));
		std::vector<ChartNote> shard;
		CHECK(fvc6::decodeShard(sp, d.payloadBytes, shard));
		CHECK(notesEqualRange(shard, notes, 0, notes.size()));
	}
	_putenv_s("FVC6_THREADS", "8");
	{
		FileVisitProbe probe;
		probe.notes = &notes;
		uint64_t outNotes = 0; uint32_t outShards = 0;
		CHECK(fvc6::decodeFileStream(file.data(), file.size(), checkFileBlockVisit, &probe,
			&outNotes, &outShards));
		CHECK(outNotes == notes.size() && outShards == 1);
		CHECK(probe.blocks.load() == (int)blocks.size() && !probe.mismatch.load());

		FileVisitProbe stopProbe;
		stopProbe.notes = &notes;
		stopProbe.failImmediately = true;
		CHECK(!fvc6::decodeFileStream(file.data(), file.size(), checkFileBlockVisit, &stopProbe));
	}
	// Multi-shard jobs are size-sorted for work stealing; verify both full-file
	// paths still place every block at its global rank.
	{
		std::vector<ChartNote> multi;
		double mt = 0.0;
		const int counts[3] = { 100, 5000, 300 };
		for (int s = 0; s < 3; ++s) {
			mt = (double)s + 0.125;
			for (int i = 0; i < counts[s]; ++i) {
				multi.push_back(packNote(mt, (i % 23 == 7) ? 0.125 : 0.0,
					(uint32_t)(i % 5), (uint32_t)(s + i % 3), (uint32_t)(i % 2)));
				mt += 0.00001;
			}
		}
		const std::vector<uint8_t> mfile = fvc6::encodeFile(multi);
		std::vector<ChartNote> mdec;
		CHECK(fvc6::decodeFile(mfile.data(), mfile.size(), mdec));
		CHECK(notesEqualRange(mdec, multi, 0, multi.size()));
		FileVisitProbe mprobe;
		mprobe.notes = &multi;
		uint64_t mnotes = 0; uint32_t mshards = 0;
		CHECK(fvc6::decodeFileStream(mfile.data(), mfile.size(), checkFileBlockVisit, &mprobe,
			&mnotes, &mshards));
		CHECK(mnotes == multi.size() && mshards == 3 && !mprobe.mismatch.load());
	}
	_putenv_s("FVC6_THREADS", "");

	// Full tick/RLE blocks larger than one cache tile, with a non-multiple-of-4
	// tail and durations, take the fused full-block path.
	{
		const uint32_t fn = 4096 * 2 + 3;
		std::vector<ChartNote> fnotes;
		fnotes.reserve(fn);
		for (uint32_t i = 0; i < fn; ++i) {
			const double dur = (i % 97 == 5) ? 0.25 : 0.0;
			fnotes.push_back(packNote(0.25, dur, (uint32_t)(i % 7),
				(uint32_t)((i / 3) % 5), (uint32_t)(i % 2)));
		}
		const std::vector<uint8_t> fblk = fvc6::encodeBlock(fnotes.data(), fn, 4);
		CHECK(!fblk.empty());
		fvc6::BlockView fv;
		CHECK(fv.parse(fblk.data(), fblk.size()));
		CHECK(fv.posMode == 4 || fv.posMode == 0);
		CHECK((fv.flags & 1u) != 0);
		std::vector<ChartNote> fdec;
		CHECK(fvc6::decodeBlock(fblk.data(), fblk.size(), fdec));
		CHECK(notesEqualRange(fdec, fnotes, 0, fn));
		std::vector<ChartNote> frank;
		CHECK(fvc6::decodeBlockPartialImpl(fblk.data(), fblk.size(), true, 0, fn,
			nullptr, frank, nullptr, 0));
		CHECK(notesEqualRange(frank, fnotes, 0, fn));
		std::vector<ChartNote> ffix(fn);
		CHECK(fvc6::decodeBlockToPointer(fblk.data(), fblk.size(), ffix.data(), fn, false));
		CHECK(notesEqualRange(ffix, fnotes, 0, fn));
	}
	_putenv_s("FVC6_THREADS", "8");
	{
		fvc6::RleDictCursor c;
		uint64_t v = 0;
		CHECK(!c.next(v));
	}

	// Rank range below the checkpoint stride uses the compact contiguous path
	// and skips durations before the range.
	{
		std::vector<ChartNote> range;
		const uint8_t* bp = sp + blocks[0].offset;
		CHECK(fvc6::decodeBlockPartialImpl(bp, blocks[0].bytes, true, 100, 2800,
			nullptr, range, nullptr, 0));
		CHECK(notesEqualRange(range, notes, 100, 2700));
	}

	// Block corruption rejects both full-file paths; the streaming visitor sees
	// a failure when any block cannot decode.
	{
		std::vector<uint8_t> bad = file;
		bad[d.payloadOffset + blocks[0].offset] = 'X';
		std::vector<ChartNote> dec;
		CHECK(!fvc6::decodeFile(bad.data(), bad.size(), dec));
		FileVisitProbe probe;
		probe.notes = &notes;
		CHECK(!fvc6::decodeFileStream(bad.data(), bad.size(), checkFileBlockVisit, &probe));
		std::vector<ChartNote> badShard;
		CHECK(!fvc6::decodeShard(bad.data() + d.payloadOffset, d.payloadBytes, badShard));
	}
	_putenv_s("FVC6_THREADS", "");
}

static void testInnerThreadsAndDurationHints() {
	// Raw, varying fields plus durations and negative positions exercise the
	// fused inner=1 field stream. It must match the inner=4 array path byte
	// for byte.
	{
		std::vector<ChartNote> notes;
		notes.reserve(5000);
		uint64_t x = 1234567;
		int64_t tick = -1000;
		for (int i = 0; i < 5000; ++i) {
			x = x * 6364136223846793005ull + 1442695040888963407ull;
			tick += 1 + (int64_t)((x >> 40) % 100);
			const double pos = std::ldexp((double)tick, -20);
			const double dur = ((x >> 33) & 7ull) == 3 ? 0.125 : 0.0;
			notes.push_back(packNote(pos, dur, (uint32_t)(x >> 32),
				(uint32_t)(x >> 16) & 0xFFFFu, (uint32_t)x & 7u));
		}
		const std::vector<uint8_t> fused = fvc6::encodeBlock(notes.data(), notes.size(), 1);
		CHECK(!fused.empty());
		fvc6::BlockView v;
		CHECK(v.parse(fused.data(), fused.size()));
		CHECK(v.typeP[0] == 0 && v.indexP[0] == 0); // raw fused field mode
		for (int rep = 0; rep < 4; ++rep)
			CHECK(fvc6::encodeBlock(notes.data(), notes.size(), 4) == fused);
		std::vector<ChartNote> dec;
		CHECK(fvc6::decodeBlock(fused.data(), fused.size(), dec));
		CHECK(notesEqualRange(dec, notes, 0, notes.size()));
	}

	// Non-tick positions with random fields also use the fused field path.
	{
		std::vector<ChartNote> notes;
		notes.reserve(5000);
		uint64_t x = 42;
		for (int i = 0; i < 5000; ++i) {
			x = x * 2862933555777941757ull + 3037000493ull;
			const double pos = 1e-20 * (double)(i + 1) + 1e-24 * (double)((x >> 8) & 255);
			const double dur = (i % 7 == 2) ? 0.5 : 0.0;
			notes.push_back(packNote(pos, dur, (uint32_t)x, (uint32_t)(x >> 24), (uint32_t)(x >> 40) & 15u));
		}
		const std::vector<uint8_t> fused = fvc6::encodeBlock(notes.data(), notes.size(), 1);
		const std::vector<uint8_t> arrays = fvc6::encodeBlock(notes.data(), notes.size(), 4);
		CHECK(!fused.empty());
		CHECK(fused == arrays);
		std::vector<ChartNote> dec;
		CHECK(fvc6::decodeBlock(fused.data(), fused.size(), dec));
		CHECK(notesEqualRange(dec, notes, 0, notes.size()));
	}

	// A block with two duration checkpoints: inner=1 and inner=4 must give the
	// same bytes, checkpoints must seek across duration runs, and the duration
	// hint fast path must run and match the generic fallback seek table.
	{
		const uint32_t n = 2u * fvc6::kSeekStride + 137u;
		const uint32_t cp1 = fvc6::kSeekStride;
		const uint32_t cp2 = 2u * fvc6::kSeekStride;
		std::vector<ChartNote> notes;
		notes.reserve(n);
		int64_t tick = 0;
		for (uint32_t i = 0; i < n; ++i) {
			if (i > 0) tick += 1 + (int64_t)((i * 7u + (i / 97u) * 13u) % 97u);
			const double pos = std::ldexp((double)tick, -20);
			const bool hasD = (i % 1000u) < 5u
				|| (i + 30u >= cp1 && i < cp1 + 30u)
				|| (i + 20u >= cp2 && i < cp2 + 20u) || (i % 50000u) == 49999u;
			const double dur = hasD ? (0.0625 + (double)(i % 17u) * 0.03) : 0.0;
			// One lane keeps this a flat block so the flat checkpoint and
			// duration-hint assertions below stay covered.
			notes.push_back(packNote(pos, dur, i % 7u, (i / 3u) % 5u, 0u));
		}
		const uint64_t hintBefore = fvc6::g_testDurHintFastCount.load();
		const std::vector<uint8_t> fused = fvc6::encodeBlock(notes.data(), n, 1);
		const uint64_t hintAfterFused = fvc6::g_testDurHintFastCount.load();
		const std::vector<uint8_t> arrays = fvc6::encodeBlock(notes.data(), n, 4);
		const uint64_t hintAfterArrays = fvc6::g_testDurHintFastCount.load();
		CHECK(!fused.empty());
		CHECK(fused == arrays);
		CHECK(hintAfterFused == hintBefore + 1);
		CHECK(hintAfterArrays == hintAfterFused + 1);
		fvc6::BlockView v;
		CHECK(v.parse(fused.data(), fused.size()));
		CHECK(v.posMode == 0 || v.posMode == 4);
		CHECK((v.flags & 1u) != 0 && v.seekLen > 0);
		fvc6::SeekTable st;
		CHECK(fvc6::loadSeekTable(v, st));
		CHECK(st.present && st.stride == fvc6::kSeekStride && st.count == 2);

		std::vector<ChartNote> dec;
		CHECK(fvc6::decodeBlock(fused.data(), fused.size(), dec));
		CHECK(notesEqualRange(dec, notes, 0, n));
		std::vector<ChartNote> win;
		CHECK(sliceBlockWindow(fused, notes[cp2 - 50].pos, notes[cp2 + 50].pos, win));
		CHECK(notesEqualRange(win, notes, cp2 - 50, 100));
		ChartNote rn;
		CHECK(fvc6::decodeBlockRank(fused.data(), fused.size(), cp2 + 1, rn));
		CHECK(noteBitsEq(rn, notes[cp2 + 1]));

		// Remove the hint-built seek table and rebuild it through the generic
		// duration decode path. The result must be identical.
		std::vector<uint8_t> fallback(fused.begin(), fused.begin() + (v.seekP - fused.data()));
		fvc6::w32At(fallback.data() + 60, 0);
		fvc6::BlockView fv;
		CHECK(fv.parse(fallback.data(), fallback.size()));
		CHECK(fv.seekLen == 0);
		const uint64_t hintBeforeFallback = fvc6::g_testDurHintFastCount.load();
		CHECK(fvc6::appendSeekCheckpoints(fallback, nullptr));
		CHECK(fvc6::g_testDurHintFastCount.load() == hintBeforeFallback);
		CHECK(fallback == fused);
	}
}

static void testLaneBlockMode() {
	// Dense lane-0 spam pattern plus one sparse lane-1 real note. The flat
	// encoding loses its field period after the insert; the lane block must
	// isolate lane 0 so its nested block matches the spam-only block exactly.
	const uint32_t spamCount = 4096;
	static const uint32_t spamCols[16] = {
		0, 1, 2, 3, 2, 1, 0, 3, 1, 0, 3, 2, 2, 3, 0, 1 };
	static const uint32_t spamTypes[16] = {
		0, 0, 1, 0, 2, 0, 1, 0, 0, 1, 0, 2, 1, 0, 0, 1 };
	std::vector<ChartNote> spamOnly;
	spamOnly.reserve(spamCount);
	for (uint32_t i = 0; i < spamCount; ++i) {
		const double pos = std::ldexp((double)((int64_t)i * 16), -24);
		spamOnly.push_back(packNote(pos, 0.0, spamCols[i % 16], spamTypes[i % 16], 0));
	}
	std::vector<ChartNote> mixed;
	mixed.reserve(spamCount + 1);
	for (uint32_t i = 0; i < spamCount; ++i) {
		mixed.push_back(spamOnly[i]);
		if (i == 3000) {
			const double rp = std::ldexp((double)((int64_t)i * 16 + 7), -24);
			mixed.push_back(packNote(rp, 0.25, 2, 3, 1));
		}
	}

	const std::vector<uint8_t> spamFile = fvc6::encodeFile(spamOnly);
	fvc6::DirEntry sd;
	fvc6::dirEntryAt(spamFile.data(), 0, sd);
	std::vector<fvc6::ShardBlockRef> sblocks;
	CHECK(fvc6::parseShardBlocks(spamFile.data() + sd.payloadOffset, sd.payloadBytes, sblocks));
	CHECK(sblocks.size() == 1);
	const uint8_t* sbp = spamFile.data() + sd.payloadOffset + sblocks[0].offset;
	CHECK(fvc6::u32At(sbp) == 0x32423646u); // F6B2: spam-only stays flat

	const std::vector<uint8_t> mixedFile = fvc6::encodeFile(mixed);
	fvc6::DirEntry md;
	fvc6::dirEntryAt(mixedFile.data(), 0, md);
	std::vector<fvc6::ShardBlockRef> blocks;
	CHECK(fvc6::parseShardBlocks(mixedFile.data() + md.payloadOffset, md.payloadBytes, blocks));
	CHECK(blocks.size() == 1);
	const uint8_t* bp = mixedFile.data() + md.payloadOffset + blocks[0].offset;
	CHECK(fvc6::u32At(bp) == fvc6::kPartBlockMagic);
	fvc6::PartBlockView pb;
	CHECK(pb.parse(bp, blocks[0].bytes));
	CHECK(pb.n == mixed.size() && pb.part1N == 1 && pb.part2N == spamCount);
	CHECK(pb.tieBits == 0 && pb.tieBytes == 0 && pb.seekLen == 0);
	CHECK(pb.part2Bytes == sblocks[0].bytes);
	CHECK(std::memcmp(pb.part2P, sbp, sblocks[0].bytes) == 0);
	fvc6::BlockView p1v;
	CHECK(p1v.parse(pb.part1P, pb.part1Bytes) && p1v.n == 1);

	std::vector<ChartNote> dec;
	CHECK(decodeFileAll(mixedFile, dec));
	CHECK(notesEqualRange(dec, mixed, 0, mixed.size()));
	CHECK(fvc6::decodeBlock(bp, blocks[0].bytes, dec));
	CHECK(notesEqualRange(dec, mixed, 0, mixed.size()));
	std::vector<ChartNote> dst(mixed.size());
	CHECK(fvc6::decodeBlockToPointer(bp, blocks[0].bytes, dst.data(), (uint32_t)mixed.size(), false));
	CHECK(notesEqualRange(dst, mixed, 0, mixed.size()));

	ChartNote rn;
	CHECK(fvc6::decodeBlockRank(bp, blocks[0].bytes, 0, rn));
	CHECK(noteBitsEq(rn, mixed[0]));
	CHECK(fvc6::decodeBlockRank(bp, blocks[0].bytes, 3001, rn));
	CHECK(noteBitsEq(rn, mixed[3001]));
	std::vector<ChartNote> range;
	CHECK(fvc6::decodeBlockPartialImpl(bp, blocks[0].bytes, true, 3000, 3003,
		nullptr, range, nullptr, 0));
	CHECK(notesEqualRange(range, mixed, 3000, 3));
	std::vector<ChartNote> win;
	const double wf = mixed[3000].pos;
	const double wt = mixed[3002].pos + 1.0e-12;
	CHECK(fvc6::decodeShardWindow(mixedFile.data() + md.payloadOffset, md.payloadBytes, wf, wt, 0.0, win));
	CHECK(notesEqualRange(win, mixed, 3000, 3));
	uint32_t rank = 0;
	bool found = false;
	CHECK(fvc6::blockRankAtOrAfter(bp, blocks[0].bytes, mixed[3001].pos, false, rank, found));
	CHECK(found && rank == 3001);
	CHECK(fvc6::blockRankAtOrAfter(bp, blocks[0].bytes, mixed[3001].pos, true, rank, found));
	CHECK(found && rank == 3002);

	// Lane partial reads keep caller scratch contents and append ids at idBase+rank.
	{
		std::vector<ChartNote> prefill(2);
		prefill[0] = mixed[0];
		prefill[1] = mixed[3005];
		std::vector<int64_t> wids;
		fvc6::WindowFilter wf2(wf, wt, 0.0);
		CHECK(fvc6::decodeBlockPartialImpl(bp, blocks[0].bytes, false, 0, 0, &wf2,
			prefill, &wids, 100));
		CHECK(prefill.size() == 5);
		CHECK(noteBitsEq(prefill[0], mixed[0]) && noteBitsEq(prefill[1], mixed[3005]));
		bool preOk = true;
		for (size_t k = 0; k < 3; ++k)
			if (!noteBitsEq(prefill[2 + k], mixed[3000 + k])) preOk = false;
		CHECK(preOk);
		CHECK(wids.size() == 3 && wids[0] == 3100 && wids[1] == 3101 && wids[2] == 3102);

		std::vector<ChartNote> fixed(3);
		std::vector<ChartNote> dummyScratch;
		std::vector<int64_t> rids;
		CHECK(fvc6::decodeBlockPartialImpl(bp, blocks[0].bytes, true, 3000, 3003,
			nullptr, dummyScratch, &rids, 7, true, fixed.data()));
		CHECK(notesEqualRange(fixed, mixed, 3000, 3));
		CHECK(rids.size() == 3 && rids[0] == 3007 && rids[1] == 3008 && rids[2] == 3009);
	}

	const std::vector<uint8_t> b1 = fvc6::encodeBlock(mixed.data(), mixed.size(), 1);
	const std::vector<uint8_t> b4 = fvc6::encodeBlock(mixed.data(), mixed.size(), 4);
	CHECK(fvc6::u32At(b1.data()) == fvc6::kPartBlockMagic);
	CHECK(b1 == b4);

	// Outer header/table errors and corrupt nested part blocks reject.
	std::vector<uint8_t> bad(bp, bp + blocks[0].bytes);
	CHECK(fvc6::decodeBlock(bad.data(), bad.size() - 1, dec) == false);
	bad = std::vector<uint8_t>(bp, bp + blocks[0].bytes);
	bad[0] = 'X';
	CHECK(!fvc6::decodeBlock(bad.data(), bad.size(), dec));
	bad = std::vector<uint8_t>(bp, bp + blocks[0].bytes);
	fvc6::w32At(bad.data() + 4, (uint32_t)mixed.size() + 1);
	CHECK(!fvc6::decodeBlock(bad.data(), bad.size(), dec));
	bad = std::vector<uint8_t>(bp, bp + blocks[0].bytes);
	bad[28] = 1; // outer header reserved must be zero
	CHECK(!fvc6::decodeBlock(bad.data(), bad.size(), dec));
	bad = std::vector<uint8_t>(bp, bp + blocks[0].bytes);
	fvc6::w32At(bad.data() + 8, 4); // part1Bytes below header size
	CHECK(!fvc6::decodeBlock(bad.data(), bad.size(), dec));
	bad = std::vector<uint8_t>(bp, bp + blocks[0].bytes);
	fvc6::w32At(bad.data() + 24, 1); // tieBits without matching tieBytes
	CHECK(!fvc6::decodeBlock(bad.data(), bad.size(), dec));
	bad = std::vector<uint8_t>(bp, bp + blocks[0].bytes);
	bad[(size_t)(pb.part2P - bp) + 4] ^= 1;
	CHECK(!fvc6::decodeBlock(bad.data(), bad.size(), dec));
	bad = std::vector<uint8_t>(bp, bp + blocks[0].bytes);
	bad[(size_t)(pb.part1P - bp)] = 'X';
	CHECK(!fvc6::decodeBlock(bad.data(), bad.size(), dec));
}

static void testLaneBlockBalanced() {
	// A balanced 50/50 two-lane block: lane mode must still be picked by size
	// when neither lane dominates the block.
	const uint32_t pairs = 4096;
	static const uint32_t cols0[16] = {
		0, 1, 2, 3, 2, 1, 0, 3, 1, 0, 3, 2, 2, 3, 0, 1 };
	static const uint32_t types0[16] = {
		0, 0, 1, 0, 2, 0, 1, 0, 0, 1, 0, 2, 1, 0, 0, 1 };
	static const uint32_t cols1[11] = { 3, 0, 2, 1, 3, 2, 0, 1, 2, 3, 0 };
	static const uint32_t types1[11] = { 2, 1, 0, 2, 1, 0, 1, 2, 0, 1, 2 };
	std::vector<ChartNote> notes;
	notes.reserve((size_t)pairs * 2u);
	uint64_t state = 0x9E3779B97F4A7C15ull;
	uint32_t local[2] = { 0, 0 };
	for (uint32_t p = 0; p < pairs; ++p) {
		state = state * 6364136223846793005ull + 1442695040888963407ull;
		const uint32_t first = (uint32_t)(state >> 63);
		for (uint32_t j = 0; j < 2u; ++j) {
			const uint32_t lane = j == 0 ? first : (first ^ 1u);
			const uint32_t i = p * 2u + j;
			const double pos = std::ldexp((double)((int64_t)i * 16 + (lane ? 7 : 0)), -24);
			const uint32_t li = local[lane]++;
			const uint32_t idx = lane == 0 ? cols0[li % 16] : cols1[li % 11];
			const uint32_t type = lane == 0 ? types0[li % 16] : types1[li % 11];
			notes.push_back(packNote(pos, 0.0, idx, type, lane));
		}
	}
	CHECK(local[0] == pairs && local[1] == pairs);
	const std::vector<uint8_t> flat = fvc6::encodeBlockFlat(notes.data(), notes.size(), 1);
	const std::vector<uint8_t> enc = fvc6::encodeBlock(notes.data(), notes.size(), 1);
	CHECK(!flat.empty() && !enc.empty());
	CHECK(fvc6::u32At(enc.data()) == fvc6::kLaneBlockMagic);
	CHECK(enc.size() < flat.size());
	fvc6::LaneBlockView lb;
	CHECK(lb.parse(enc.data(), enc.size()));
	CHECK(lb.laneCount == 2 && lb.lanes[0].noteCount == pairs
		&& lb.lanes[1].noteCount == pairs);
	std::vector<ChartNote> dec;
	CHECK(fvc6::decodeBlock(enc.data(), enc.size(), dec));
	CHECK(notesEqualRange(dec, notes, 0, notes.size()));
	ChartNote rn;
	CHECK(fvc6::decodeBlockRank(enc.data(), enc.size(), pairs + 3u, rn));
	CHECK(noteBitsEq(rn, notes[pairs + 3u]));
}

static void testLaneBlockSeek() {
	// A lane block larger than two outer seek strides: rank and window reads
	// must restore the outer order cursor and lazily open only touched lanes.
	const uint32_t stride = fvc6::kSeekStride;
	const uint32_t spamCount = 2u * stride + 8000u;
	static const uint32_t spamCols[16] = {
		0, 1, 2, 3, 2, 1, 0, 3, 1, 0, 3, 2, 2, 3, 0, 1 };
	static const uint32_t spamTypes[16] = {
		0, 0, 1, 0, 2, 0, 1, 0, 0, 1, 0, 2, 1, 0, 0, 1 };
	std::vector<ChartNote> mixed;
	mixed.reserve((size_t)spamCount + spamCount / 7919u + 514u);
	for (uint32_t i = 0; i < spamCount; ++i) {
		const double pos = std::ldexp((double)((int64_t)i * 16), -24);
		mixed.push_back(packNote(pos, 0.0, spamCols[i % 16], spamTypes[i % 16], 0));
		if (i > 0 && (i % 7919u) == 0u) {
			const double rp = std::ldexp((double)((int64_t)i * 16 + 7), -24);
			mixed.push_back(packNote(rp, 0.25, 2, 3, 1));
		}
		if (i >= 200u && i < 712u) {
			const double sp2 = std::ldexp((double)((int64_t)i * 16 + 3), -24);
			mixed.push_back(packNote(sp2, 0.0, (i - 200u) % 5u, 4u, 2));
		}
	}
	const uint32_t n = (uint32_t)mixed.size();
	const std::vector<uint8_t> file = fvc6::encodeFile(mixed);
	fvc6::DirEntry d;
	fvc6::dirEntryAt(file.data(), 0, d);
	const uint8_t* sp = file.data() + d.payloadOffset;
	std::vector<fvc6::ShardBlockRef> blocks;
	CHECK(fvc6::parseShardBlocks(sp, d.payloadBytes, blocks));
	CHECK(blocks.size() == 1);
	const uint8_t* bp = sp + blocks[0].offset;
	CHECK(fvc6::u32At(bp) == fvc6::kLaneBlockMagic);
	fvc6::LaneBlockView lb;
	CHECK(lb.parse(bp, blocks[0].bytes));
	CHECK(lb.n == n && lb.laneCount == 3 && lb.seekLen > 0);
	CHECK(lb.lanes[0].laneId == 0 && lb.lanes[1].laneId == 1
		&& lb.lanes[2].laneId == 2 && lb.lanes[2].noteCount == 512u);
	fvc6::LaneSeekTable st;
	CHECK(fvc6::loadLaneSeekTable(lb, st));
	CHECK(st.present && st.stride == stride && st.count == (n - 1u) / stride);

	std::vector<ChartNote> dec;
	CHECK(fvc6::decodeBlock(bp, blocks[0].bytes, dec));
	CHECK(notesEqualRange(dec, mixed, 0, n));

	const uint32_t ranks[] = { 0u, 1u, stride - 2u, stride - 1u, stride, stride + 1u,
		2u * stride - 1u, 2u * stride, 2u * stride + 1u, n - 1u };
	for (uint32_t rank : ranks) {
		ChartNote rn;
		CHECK(fvc6::decodeBlockRank(bp, blocks[0].bytes, rank, rn));
		CHECK(noteBitsEq(rn, mixed[rank]));
	}
	const uint32_t r0 = stride - 3u, r1 = stride + 4u;
	std::vector<ChartNote> range;
	CHECK(fvc6::decodeBlockPartialImpl(bp, blocks[0].bytes, true, r0, r1,
		nullptr, range, nullptr, 0));
	CHECK(notesEqualRange(range, mixed, r0, r1 - r0));

	const uint32_t w0 = 2u * stride - 4u, w1 = 2u * stride + 5u;
	std::vector<ChartNote> win;
	CHECK(fvc6::decodeShardWindow(sp, d.payloadBytes, mixed[w0].pos, mixed[w1 + 1u].pos,
		0.0, win));
	CHECK(notesEqualRange(win, mixed, w0, w1 - w0 + 1u));
	std::vector<ChartNote> scratch;
	std::vector<int64_t> ids;
	fvc6::WindowFilter wf2(mixed[w0].pos, mixed[w1 + 1u].pos, 0.0);
	CHECK(fvc6::decodeBlockPartialImpl(bp, blocks[0].bytes, false, 0, 0, &wf2,
		scratch, &ids, 50));
	CHECK(notesEqualRange(scratch, mixed, w0, w1 - w0 + 1u));
	bool idsOk = ids.size() == (w1 - w0 + 1u);
	for (size_t k = 0; idsOk && k < ids.size(); ++k)
		if (ids[k] != 50 + (int64_t)w0 + (int64_t)k) idsOk = false;
	CHECK(idsOk);

	uint32_t rank = 0;
	bool found = false;
	const uint32_t tr = 2u * stride + 10u;
	CHECK(fvc6::blockRankAtOrAfter(bp, blocks[0].bytes, mixed[tr].pos, false, rank, found));
	CHECK(found && rank == tr);
	CHECK(fvc6::blockRankAtOrAfter(bp, blocks[0].bytes, mixed[tr].pos, true, rank, found));
	CHECK(found && rank == tr + 1u);

	// Partial reads after the second checkpoint must include the sparse lane.
	uint32_t lane1Rank = 2u * stride;
	while (lane1Rank < n && (mixed[lane1Rank].kindLo & 0xFFu) != 1u) ++lane1Rank;
	CHECK(lane1Rank >= 2u * stride && lane1Rank + 2u < n);
	const uint32_t lw0 = lane1Rank - 2u, lw1 = lane1Rank + 2u;
	std::vector<ChartNote> lwin;
	CHECK(fvc6::decodeShardWindow(sp, d.payloadBytes, mixed[lw0].pos, mixed[lw1 + 1u].pos,
		0.0, lwin));
	CHECK(notesEqualRange(lwin, mixed, lw0, lw1 - lw0 + 1u));
	std::vector<ChartNote> lrange;
	const uint32_t lr0 = lane1Rank - 1u, lr1 = lane1Rank + 2u;
	CHECK(fvc6::decodeBlockPartialImpl(bp, blocks[0].bytes, true, lr0, lr1,
		nullptr, lrange, nullptr, 0));
	CHECK(notesEqualRange(lrange, mixed, lr0, lr1 - lr0));

	// Lane 2 is present only before the first checkpoint. A corrupt nested
	// lane-2 header must fail full decode, but a suffix window that starts at
	// checkpoint 1 must not open lane 2 and must still succeed.
	std::vector<uint8_t> badLane(bp, bp + blocks[0].bytes);
	const size_t lane2Off = (size_t)(lb.lanes[2].block - bp);
	CHECK(lane2Off + 8u < blocks[0].bytes);
	badLane[lane2Off + 8u] = 0xFF;
	CHECK(!fvc6::decodeBlock(badLane.data(), badLane.size(), dec));
	std::vector<ChartNote> suffix;
	fvc6::WindowFilter wfSuffix(mixed[stride + 50u].pos, mixed[n - 1u].pos + 1.0, 0.0);
	CHECK(fvc6::decodeBlockPartialImpl(badLane.data(), badLane.size(), false, 0, 0,
		&wfSuffix, suffix, nullptr, 0));
	const uint32_t suffixStart = stride + 50u;
	CHECK(notesEqualRange(suffix, mixed, suffixStart, n - suffixStart));

	// A corrupt outer seek frame and a wrong seek length reject.
	std::vector<uint8_t> bad(bp, bp + blocks[0].bytes);
	bad[(size_t)(lb.seekP - bp)] ^= 1u;
	CHECK(!fvc6::decodeBlock(bad.data(), bad.size(), dec));
	bad = std::vector<uint8_t>(bp, bp + blocks[0].bytes);
	fvc6::w32At(bad.data() + 20, lb.seekLen + 1u);
	CHECK(!fvc6::decodeBlock(bad.data(), bad.size(), dec));
}

static void testPartBlockSeek() {
	// A two-part block larger than two outer seek strides: lane 1 has gaps
	// over 10 ms and goes to part 1; dense lane 0 is spam and goes to part 2.
	// Real notes share positions with spam notes so tie bits cross outer
	// checkpoints; rank and window reads restore both parts and tie counts.
	const uint32_t stride = fvc6::kSeekStride;
	const uint32_t spamCount = 2u * stride + 8000u;
	static const uint32_t spamCols[16] = {
		0, 1, 2, 3, 2, 1, 0, 3, 1, 0, 3, 2, 2, 3, 0, 1 };
	static const uint32_t spamTypes[16] = {
		0, 0, 1, 0, 2, 0, 1, 0, 0, 1, 0, 2, 1, 0, 0, 1 };
	std::vector<ChartNote> mixed;
	mixed.reserve((size_t)spamCount + 1024u);
	uint32_t realCount = 0;
	for (uint32_t i = 0; i < spamCount; ++i) {
		const double pos = std::ldexp((double)((int64_t)i * 16), -24);
		mixed.push_back(packNote(pos, 0.0, spamCols[i % 16], spamTypes[i % 16], 0));
		if (i > 0 && i < 2u * stride && (i % 16384u) == 0u) {
			mixed.push_back(packNote(pos, 0.25, 2, 3, 1));
			++realCount;
		}
	}
	const uint32_t n = (uint32_t)mixed.size();
	CHECK(realCount == 31u);
	const std::vector<uint8_t> file = fvc6::encodeFile(mixed);
	fvc6::DirEntry d;
	fvc6::dirEntryAt(file.data(), 0, d);
	const uint8_t* sp = file.data() + d.payloadOffset;
	std::vector<fvc6::ShardBlockRef> blocks;
	CHECK(fvc6::parseShardBlocks(sp, d.payloadBytes, blocks));
	CHECK(blocks.size() == 1);
	const uint8_t* bp = sp + blocks[0].offset;
	CHECK(fvc6::u32At(bp) == fvc6::kPartBlockMagic);
	if (fvc6::u32At(bp) != fvc6::kPartBlockMagic) return;
	fvc6::PartBlockView pb;
	CHECK(pb.parse(bp, blocks[0].bytes));
	if (!pb.part1P || !pb.part2P || !pb.seekP) return;
	CHECK(pb.n == n && pb.part1N == realCount && pb.part2N == spamCount);
	CHECK(pb.tieBits == realCount && pb.tieBytes == (realCount + 7u) / 8u
		&& pb.seekLen > 0);
	fvc6::PartSeekTable st;
	CHECK(fvc6::loadPartSeekTable(pb, st));
	CHECK(st.present && st.stride == stride && st.count == (n - 1u) / stride);
	if (st.count != 2u) return;
	const uint32_t cp1c1 = fvc6::u32At(st.record(0) + 8);
	const uint32_t cp1tie = fvc6::u32At(st.record(0) + 12);
	const uint32_t cp2c1 = fvc6::u32At(st.record(1) + 8);
	const uint32_t cp2tie = fvc6::u32At(st.record(1) + 12);
	CHECK(cp1c1 > 0u && cp1c1 < realCount && cp1tie == cp1c1);
	CHECK(cp2c1 == realCount && cp2tie == realCount);

	std::vector<ChartNote> dec;
	CHECK(fvc6::decodeBlock(bp, blocks[0].bytes, dec));
	CHECK(notesEqualRange(dec, mixed, 0, n));

	const uint32_t ranks[] = { 0u, 1u, stride - 2u, stride - 1u, stride, stride + 1u,
		2u * stride - 1u, 2u * stride, 2u * stride + 1u, n - 1u };
	for (uint32_t rank : ranks) {
		ChartNote rn;
		CHECK(fvc6::decodeBlockRank(bp, blocks[0].bytes, rank, rn));
		CHECK(noteBitsEq(rn, mixed[rank]));
	}
	const uint32_t r0 = stride - 3u, r1 = stride + 4u;
	std::vector<ChartNote> range;
	CHECK(fvc6::decodeBlockPartialImpl(bp, blocks[0].bytes, true, r0, r1,
		nullptr, range, nullptr, 0));
	CHECK(notesEqualRange(range, mixed, r0, r1 - r0));

	const uint32_t w0 = 2u * stride - 4u, w1 = 2u * stride + 5u;
	std::vector<ChartNote> win;
	CHECK(fvc6::decodeShardWindow(sp, d.payloadBytes, mixed[w0].pos, mixed[w1 + 1u].pos,
		0.0, win));
	CHECK(notesEqualRange(win, mixed, w0, w1 - w0 + 1u));
	std::vector<ChartNote> scratch;
	std::vector<int64_t> ids;
	fvc6::WindowFilter wf2(mixed[w0].pos, mixed[w1 + 1u].pos, 0.0);
	CHECK(fvc6::decodeBlockPartialImpl(bp, blocks[0].bytes, false, 0, 0, &wf2,
		scratch, &ids, 50));
	CHECK(notesEqualRange(scratch, mixed, w0, w1 - w0 + 1u));
	bool idsOk = ids.size() == (w1 - w0 + 1u);
	for (size_t k = 0; idsOk && k < ids.size(); ++k)
		if (ids[k] != 50 + (int64_t)w0 + (int64_t)k) idsOk = false;
	CHECK(idsOk);

	uint32_t rank = 0;
	bool found = false;
	const uint32_t tr = 2u * stride + 10u;
	CHECK(fvc6::blockRankAtOrAfter(bp, blocks[0].bytes, mixed[tr].pos, false, rank, found));
	CHECK(found && rank == tr);
	CHECK(fvc6::blockRankAtOrAfter(bp, blocks[0].bytes, mixed[tr].pos, true, rank, found));
	CHECK(found && rank == tr + 1u);

	// All part-1 notes are before checkpoint 2. A corrupt part-1 block must
	// fail full decode, but a suffix window that starts at checkpoint 2 must
	// not open part 1 and must still succeed.
	std::vector<uint8_t> badPart(bp, bp + blocks[0].bytes);
	const size_t part1Off = (size_t)(pb.part1P - bp);
	CHECK(part1Off + 8u < blocks[0].bytes);
	badPart[part1Off + 8u] = 0xFF;
	CHECK(!fvc6::decodeBlock(badPart.data(), badPart.size(), dec));
	std::vector<ChartNote> suffix;
	const uint32_t suffixStart = 2u * stride + 50u;
	CHECK(suffixStart < n);
	fvc6::WindowFilter wfSuffix(mixed[suffixStart].pos, mixed[n - 1u].pos + 1.0, 0.0);
	CHECK(fvc6::decodeBlockPartialImpl(badPart.data(), badPart.size(), false, 0, 0,
		&wfSuffix, suffix, nullptr, 0));
	CHECK(notesEqualRange(suffix, mixed, suffixStart, n - suffixStart));

	std::vector<uint8_t> bad(bp, bp + blocks[0].bytes);
	bad[(size_t)(pb.seekP - bp)] ^= 1u;
	CHECK(!fvc6::decodeBlock(bad.data(), bad.size(), dec));
	bad = std::vector<uint8_t>(bp, bp + blocks[0].bytes);
	fvc6::w32At(bad.data() + 16, pb.seekLen + 1u);
	CHECK(!fvc6::decodeBlock(bad.data(), bad.size(), dec));
	// A valid-checksum seek frame with out-of-range prefix counts rejects.
	std::vector<uint8_t> modRaw = st.raw;
	fvc6::w32At(modRaw.data() + 8, 0xFFFFFFFFu);
	const std::vector<uint8_t> modFrame = fvc6::zstdWrapChecksum(modRaw);
	CHECK(!modFrame.empty());
	if (!modFrame.empty()) {
		const size_t seekOff = (size_t)(pb.seekP - bp);
		bad.assign(bp, bp + seekOff);
		fvc6::w32At(bad.data() + 16, (uint32_t)(4u + modFrame.size()));
		for (int j = 0; j < 4; ++j) bad.push_back((uint8_t)((stride >> (j * 8)) & 0xFFu));
		bad.insert(bad.end(), modFrame.begin(), modFrame.end());
		CHECK(!fvc6::decodeBlock(bad.data(), bad.size(), dec));
	}
}

static void testPartBlockTiesAndThreshold() {
	// Equal positions across parts use a tie-bit stream to keep input order.
	const uint32_t spamCount = 4096u;
	static const uint32_t spamCols[16] = {
		0, 1, 2, 3, 2, 1, 0, 3, 1, 0, 3, 2, 2, 3, 0, 1 };
	static const uint32_t spamTypes[16] = {
		0, 0, 1, 0, 2, 0, 1, 0, 1, 0, 2, 1, 0, 0, 1, 0 };
	std::vector<ChartNote> tied;
	tied.reserve(spamCount + 2u);
	for (uint32_t k = 0; k <= spamCount; ++k) {
		const double pos = (double)k * 0.0002;
		if (k == 1000u) tied.push_back(packNote(pos, 0.25, 2, 3, 1));
		tied.push_back(packNote(pos, 0.0, spamCols[k % 16], spamTypes[k % 16], 0));
		if (k == 4000u) tied.push_back(packNote(pos, 0.25, 2, 3, 1));
	}
	CHECK(tied.size() == spamCount + 3u);
	const std::vector<uint8_t> tiedFile = fvc6::encodeFile(tied);
	fvc6::DirEntry td;
	fvc6::dirEntryAt(tiedFile.data(), 0, td);
	std::vector<fvc6::ShardBlockRef> tblocks;
	CHECK(fvc6::parseShardBlocks(tiedFile.data() + td.payloadOffset, td.payloadBytes, tblocks));
	CHECK(tblocks.size() == 1);
	const uint8_t* tbp = tiedFile.data() + td.payloadOffset + tblocks[0].offset;
	CHECK(fvc6::u32At(tbp) == fvc6::kPartBlockMagic);
	fvc6::PartBlockView tpb;
	if (fvc6::u32At(tbp) != fvc6::kPartBlockMagic || !tpb.parse(tbp, tblocks[0].bytes)) {
		CHECK(false);
		return;
	}
	CHECK(tpb.n == tied.size() && tpb.part1N == 2u && tpb.part2N == spamCount + 1u);
	CHECK(tpb.tieBits == 2u && tpb.tieBytes == 1u && tpb.tieP && tpb.tieP[0] == 2u);
	std::vector<ChartNote> tdec;
	CHECK(fvc6::decodeBlock(tbp, tblocks[0].bytes, tdec));
	CHECK(notesEqualRange(tdec, tied, 0, tied.size()));
	ChartNote rn;
	CHECK(fvc6::decodeBlockRank(tbp, tblocks[0].bytes, 1000u, rn) && noteBitsEq(rn, tied[1000]));
	CHECK(fvc6::decodeBlockRank(tbp, tblocks[0].bytes, 1001u, rn) && noteBitsEq(rn, tied[1001]));
	CHECK(fvc6::decodeBlockRank(tbp, tblocks[0].bytes, 4001u, rn) && noteBitsEq(rn, tied[4001]));
	CHECK(fvc6::decodeBlockRank(tbp, tblocks[0].bytes, 4002u, rn) && noteBitsEq(rn, tied[4002]));
	std::vector<ChartNote> tw;
	CHECK(fvc6::decodeShardWindow(tiedFile.data() + td.payloadOffset, td.payloadBytes,
		tied[1000].pos, tied[1002].pos + 1.0e-12, 0.0, tw));
	CHECK(notesEqualRange(tw, tied, 1000, 3));
	uint32_t rank = 0;
	bool found = false;
	CHECK(fvc6::blockRankAtOrAfter(tbp, tblocks[0].bytes, tied[1000].pos, false, rank, found));
	CHECK(found && rank == 1000u);
	CHECK(fvc6::blockRankAtOrAfter(tbp, tblocks[0].bytes, tied[1000].pos, true, rank, found));
	CHECK(found && rank == 1002u);
	std::vector<uint8_t> badTie(tbp, tbp + tblocks[0].bytes);
	badTie[(size_t)(tpb.tieP - tbp)] |= 0x80u;
	CHECK(!fvc6::decodeBlock(badTie.data(), badTie.size(), tdec));
	badTie = std::vector<uint8_t>(tbp, tbp + tblocks[0].bytes);
	fvc6::w32At(badTie.data() + 24, 3u); // one tie bit too many
	CHECK(!fvc6::decodeBlock(badTie.data(), badTie.size(), tdec));

	// Per-lane classification through the public encoder: gaps over 10 ms go
	// to part 1; gaps at or below 10 ms (including the 1e-12 tolerance band)
	// stay in part 2; single-note lanes go to part 1.
	std::vector<ChartNote> mix;
	mix.reserve(1030u);
	// Lane 0: regular 10 ms gaps stay in the spam part, with one gap inside
	// the tolerance band above 10 ms.
	for (uint32_t k = 0; k < 1024u; ++k) {
		double pos = 0.010 + (double)k * 0.010;
		if (k >= 500u) pos += 5.0e-13;
		mix.push_back(packNote(pos, 0.0, spamCols[k % 16], spamTypes[k % 16], 0));
	}
	// Lane 1: a real lane with a 21 ms gap; lane 2: single note goes to part 1;
	// lane 3: a gap just over 10 ms plus tolerance goes to part 1.
	mix.push_back(packNote(0.004, 0.0, 0, 0, 1));
	mix.push_back(packNote(0.025, 0.125, 1, 1, 1));
	mix.push_back(packNote(0.006, 0.0, 0, 0, 2));
	mix.push_back(packNote(0.007, 0.0, 0, 0, 3));
	mix.push_back(packNote(0.01700000001, 0.0, 1, 1, 3));
	std::stable_sort(mix.begin(), mix.end(), [](const ChartNote& a, const ChartNote& b) {
		return a.pos < b.pos;
	});
	const std::vector<uint8_t> mixBlock = fvc6::encodeBlock(mix.data(), mix.size(), 1);
	CHECK(!mixBlock.empty());
	if (mixBlock.empty()) return;
	const uint8_t* mbp = mixBlock.data();
	CHECK(fvc6::u32At(mbp) == fvc6::kPartBlockMagic);
	if (fvc6::u32At(mbp) != fvc6::kPartBlockMagic) return;
	fvc6::PartBlockView mpb;
	CHECK(mpb.parse(mbp, mixBlock.size()));
	if (!mpb.part1P || !mpb.part2P) return;
	CHECK(mpb.n == mix.size() && mpb.part1N == 5u && mpb.part2N == 1024u
		&& mpb.tieBits == 0u);
	std::vector<ChartNote> p1, p2;
	CHECK(fvc6::decodeBlock(mpb.part1P, mpb.part1Bytes, p1));
	CHECK(fvc6::decodeBlock(mpb.part2P, mpb.part2Bytes, p2));
	uint32_t p1Lanes[6] = { 0, 0, 0, 0, 0, 0 }, p2Lanes[6] = { 0, 0, 0, 0, 0, 0 };
	for (const ChartNote& cn : p1) { const uint32_t l = cn.kindLo & 0xFFu; if (l < 6u) ++p1Lanes[l]; }
	for (const ChartNote& cn : p2) { const uint32_t l = cn.kindLo & 0xFFu; if (l < 6u) ++p2Lanes[l]; }
	CHECK(p1Lanes[0] == 0u && p1Lanes[1] == 2u && p1Lanes[2] == 1u
		&& p1Lanes[3] == 2u && p1Lanes[4] == 0u && p1Lanes[5] == 0u);
	CHECK(p2Lanes[0] == 1024u && p2Lanes[1] == 0u && p2Lanes[2] == 0u
		&& p2Lanes[3] == 0u && p2Lanes[4] == 0u && p2Lanes[5] == 0u);
	std::vector<ChartNote> mdec;
	CHECK(fvc6::decodeBlock(mbp, mixBlock.size(), mdec));
	CHECK(notesEqualRange(mdec, mix, 0, mix.size()));

	// A zero-gap spam lane stays in part 2 while the real lane is in part 1.
	std::vector<ChartNote> zeroGap = {
		packNote(0.001, 0.0, 0, 0, 0), packNote(0.001, 0.0, 1, 1, 0),
		packNote(0.002, 0.0, 0, 0, 2), packNote(0.020, 0.0, 1, 1, 2) };
	const std::vector<uint8_t> zeroBlock = fvc6::encodePartBlockCandidate(
		zeroGap.data(), zeroGap.size(), 1);
	CHECK(!zeroBlock.empty());
	if (!zeroBlock.empty()) {
		fvc6::PartBlockView zpb;
		CHECK(zpb.parse(zeroBlock.data(), zeroBlock.size()));
		CHECK(zpb.n == zeroGap.size() && zpb.part1N == 2u && zpb.part2N == 2u
			&& zpb.tieBits == 0u);
		std::vector<ChartNote> zdec;
		CHECK(fvc6::decodeBlock(zeroBlock.data(), zeroBlock.size(), zdec));
		CHECK(notesEqualRange(zdec, zeroGap, 0, zeroGap.size()));
	}

	// Empty-part inputs fall back to the older encoders.
	std::vector<ChartNote> allSpam = {
		packNote(0.001, 0.0, 0, 0, 0), packNote(0.002, 0.0, 1, 1, 0),
		packNote(0.003, 0.0, 0, 0, 1), packNote(0.004, 0.0, 1, 1, 1) };
	std::vector<ChartNote> allReal = {
		packNote(0.010, 0.0, 0, 0, 0), packNote(0.020, 0.0, 1, 1, 1),
		packNote(0.030, 0.0, 0, 0, 0), packNote(0.040, 0.0, 1, 1, 1) };
	CHECK(fvc6::encodePartBlockCandidate(allSpam.data(), allSpam.size(), 1).empty());
	CHECK(fvc6::encodePartBlockCandidate(allReal.data(), allReal.size(), 1).empty());
}

int main() {
	testVarint();
	testFieldCommands();
	testGapDict();
	testZstdWrap();
	testPositionXorZstd();
	testBitPlane();
	testRegularChart();
	testPositionModes();
	testAdaptiveWindowAndThreads();
	testParallelFullDecode();
	testSeekCheckpoints();
	testLargeDictionary();
	testTickDurationPlane();
	testXorZstdFallback();
	testMajorGapFinalize();
	testFileErrors();
	testInnerThreadsAndDurationHints();
	testLaneBlockMode();
	testLaneBlockBalanced();
	testLaneBlockSeek();
	testPartBlockSeek();
	testPartBlockTiesAndThreshold();
	if (gFailures) {
		std::printf("test_fvc6_codec: %d/%d checks failed\n", gFailures, gChecks);
		return 1;
	}
	std::printf("test_fvc6_codec: all %d checks passed\n", gChecks);
	return 0;
}
