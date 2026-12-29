#define _CRT_SECURE_NO_WARNINGS
#define CHART_FILE_TEST
#include "../src/underlying/data/chart/chart_file_core.cpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <process.h>
#include <string>
#include <vector>

static int gChecks = 0;
static int gFailures = 0;
#define CHECK(cond) do { ++gChecks; if (!(cond)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++gFailures; } } while (0)

static fvc8::Note mk(double pos, double dur, uint32_t idx, uint32_t type, uint32_t lane) {
	fvc8::Note n;
	n.pos = pos; n.dur = dur; n.idx = idx; n.setKind(type, lane);
	return n;
}
static bool noteBitsEq(const fvc8::Note& a, const fvc8::Note& b) {
	return fvc8::dblBits(a.pos) == fvc8::dblBits(b.pos)
		&& fvc8::dblBits(a.dur) == fvc8::dblBits(b.dur)
		&& a.idx == b.idx && a.kindLo == b.kindLo;
}
static std::vector<fvc8::Note> sortedByPos(const std::vector<fvc8::Note>& in) {
	std::vector<fvc8::Note> out = in;
	std::stable_sort(out.begin(), out.end(), [](const fvc8::Note& a, const fvc8::Note& b) { return a.pos < b.pos; });
	return out;
}
// Order-independent comparison key for non-jack shards, where the encoder may
// reorder notes that share the same position.
static std::vector<fvc8::Note> sortedForCompare(std::vector<fvc8::Note> in) {
	std::sort(in.begin(), in.end(), [](const fvc8::Note& a, const fvc8::Note& b) {
		if (fvc8::dblBits(a.pos) != fvc8::dblBits(b.pos)) return a.pos < b.pos;
		if (a.idx != b.idx) return a.idx < b.idx;
		if (a.kindLo != b.kindLo) return a.kindLo < b.kindLo;
		return fvc8::dblBits(a.dur) < fvc8::dblBits(b.dur);
	});
	return in;
}
static uint64_t kindOf(const fvc8::Note& n) {
	return ((uint64_t)n.idx << 32) | (uint64_t)n.kindLo;
}

struct RefStep { int64_t id = -1; int64_t skipLo = -1; int64_t skipHi = -1; };
struct CoreStep {
	int64_t id = -1;
	double pos = 0.0;
	double dur = 0.0;
	uint64_t kind = 0;
	int64_t skipLo = -1;
	int64_t skipHi = -1;
};

// Reference for the note read loop. After emitting note i at pos p, the loop
// skips to the first note with (pos - p) >= gap. The skipped range is exactly
// [i + 1, landing - 1]. The loop also stops when the next note has pos >= to.
static void refSkipRun(const std::vector<fvc8::Note>& sorted, double from, double to, double gap,
		std::vector<RefStep>& out) {
	out.clear();
	const int64_t n = (int64_t)sorted.size();
	int64_t i = (int64_t)(std::lower_bound(sorted.begin(), sorted.end(), from,
		[](const fvc8::Note& a, double v) { return a.pos < v; }) - sorted.begin());
	while (i < n && sorted[(size_t)i].pos < to) {
		const double p = sorted[(size_t)i].pos;
		RefStep s;
		s.id = i;
		int64_t next = i + 1;
		if (gap > 0.0 && next < n) {
			const double np = sorted[(size_t)next].pos;
			if (np > p && (np - p) < gap) {
				const int64_t firstSkip = i + 1;
				int64_t lo = firstSkip, hi = n;
				while (lo < hi) {
					const int64_t mid = lo + (hi - lo) / 2;
					if ((sorted[(size_t)mid].pos - p) < gap) lo = mid + 1; else hi = mid;
				}
				const int64_t land = lo;
				const int64_t skipHi = (land < n) ? land - 1 : n - 1;
				if (skipHi >= firstSkip) { s.skipLo = firstSkip; s.skipHi = skipHi; }
				next = land;
			}
		}
		out.push_back(s);
		i = next;
	}
}

static void corePass(double from, double to, double gap, std::vector<CoreStep>& out) {
	out.clear();
	core_timePrepare(from, to, gap);
	while (core_timeNext()) {
		CoreStep s;
		s.id = core_timeId();
		s.pos = core_timePos();
		s.dur = core_timeDur();
		s.kind = (uint64_t)core_timeKind();
		s.skipLo = core_timeSkipLo();
		s.skipHi = core_timeSkipHi();
		out.push_back(s);
	}
}

static bool comparePass(const char* label, const std::vector<CoreStep>& got,
		const std::vector<RefStep>& ref, const std::vector<fvc8::Note>& sorted, bool quiet) {
	if (got.size() != ref.size()) {
		if (!quiet) std::printf("FAIL %s: emitted %zu, reference %zu\n", label, got.size(), ref.size());
		++gFailures;
		return false;
	}
	for (size_t i = 0; i < got.size(); ++i) {
		const CoreStep& g = got[i];
		const RefStep& r = ref[i];
		if (g.id < 0 || g.id >= (int64_t)sorted.size()) {
			if (!quiet) std::printf("FAIL %s: step %zu has bad id %lld\n", label, i, (long long)g.id);
			++gFailures;
			return false;
		}
		const fvc8::Note& e = sorted[(size_t)g.id];
		if (g.id != r.id || g.skipLo != r.skipLo || g.skipHi != r.skipHi
				|| fvc8::dblBits(g.pos) != fvc8::dblBits(e.pos)
				|| fvc8::dblBits(g.dur) != fvc8::dblBits(e.dur)
				|| g.kind != kindOf(e)) {
			if (!quiet) {
				std::printf("FAIL %s: step %zu got id=%lld skip=[%lld..%lld] posBits=%llx; expected id=%lld skip=[%lld..%lld] posBits=%llx\n",
					label, i, (long long)g.id, (long long)g.skipLo, (long long)g.skipHi,
					(unsigned long long)fvc8::dblBits(g.pos),
					(long long)r.id, (long long)r.skipLo, (long long)r.skipHi,
					(unsigned long long)fvc8::dblBits(e.pos));
			}
			++gFailures;
			return false;
		}
	}
	++gChecks;
	return true;
}

// Checks the exact skipped range reported by every emitted note:
//   - the range starts at emitted id + 1 and ends at (landing id - 1)
//   - every note in the range is within 0.05 ms after the emitted note
//   - the landing note is the first note at or after 0.05 ms after the emitted note
//   - emitted notes plus skipped ranges cover [firstId, endId) without gaps or overlaps
static bool verifyLoopSteps(const std::vector<CoreStep>& got, const std::vector<fvc8::Note>& sorted,
		double gap, double from, double to, int64_t& outFirstId, int64_t& outEndId,
		int64_t& outSkipped) {
	outFirstId = (int64_t)(std::lower_bound(sorted.begin(), sorted.end(), from,
		[](const fvc8::Note& a, double v) { return a.pos < v; }) - sorted.begin());
	outEndId = (int64_t)(std::lower_bound(sorted.begin(), sorted.end(), to,
		[](const fvc8::Note& a, double v) { return a.pos < v; }) - sorted.begin());
	outSkipped = 0;
	const int64_t n = (int64_t)sorted.size();
	int64_t cursor = outFirstId;
	for (const CoreStep& s : got) {
		if (s.id != cursor || s.id >= outEndId) return false;
		const double p = sorted[(size_t)s.id].pos;
		bool expectSkip = false;
		if (gap > 0.0 && s.id + 1 < n) {
			const double np = sorted[(size_t)s.id + 1].pos;
			expectSkip = (np > p) && ((np - p) < gap);
		}
		if (!expectSkip) {
			if (s.skipLo != -1 || s.skipHi != -1) return false;
			cursor = s.id + 1;
			continue;
		}
		int64_t lo = s.id + 1, hi = n;
		while (lo < hi) {
			const int64_t mid = lo + (hi - lo) / 2;
			if ((sorted[(size_t)mid].pos - p) < gap) lo = mid + 1; else hi = mid;
		}
		const int64_t land = lo;
		const int64_t expHi = (land < n) ? land - 1 : n - 1;
		if (s.skipLo != s.id + 1 || s.skipHi != expHi) return false;
		for (int64_t q = s.skipLo; q <= s.skipHi; ++q) {
			const double qp = sorted[(size_t)q].pos;
			if (!(qp > p) || !((qp - p) < gap)) return false;
		}
		if (land < n) {
			const double lp = sorted[(size_t)land].pos;
			if (!((lp - p) >= gap)) return false;
		}
		outSkipped += s.skipHi - s.skipLo + 1;
		cursor = land;
	}
	// A landing note can be past the window end; the skipped range then still
	// covers every remaining window note.
	return cursor >= outEndId;
}

static void printStep(const char* tag, const std::vector<CoreStep>& got, size_t idx,
		const std::vector<fvc8::Note>& sorted) {
	if (idx >= got.size()) return;
	const CoreStep& s = got[idx];
	const int64_t nextId = (idx + 1 < got.size()) ? got[idx + 1].id : -1;
	const double headPos = sorted[(size_t)s.id].pos;
	if (s.skipLo >= 0) {
		const double firstSkipPos = sorted[(size_t)s.skipLo].pos;
		const double lastSkipPos = sorted[(size_t)s.skipHi].pos;
		const int64_t landId = (nextId >= 0) ? nextId
			: ((s.skipHi + 1 < (int64_t)sorted.size()) ? s.skipHi + 1 : -1);
		if (landId >= 0) {
			const double landPos = sorted[(size_t)landId].pos;
			std::printf("  [%s] step %zu: emitted id=%lld pos=%.12f | skipped range [%lld..%lld] (%lld notes) pos [%.12f..%.12f] | landing id=%lld pos=%.12f gap=%.9f s\n",
				tag, idx, (long long)s.id, headPos,
				(long long)s.skipLo, (long long)s.skipHi, (long long)(s.skipHi - s.skipLo + 1),
				firstSkipPos, lastSkipPos, (long long)landId, landPos, landPos - headPos);
		} else {
			std::printf("  [%s] step %zu: emitted id=%lld pos=%.12f | skipped range [%lld..%lld] (%lld notes) pos [%.12f..%.12f] | landing=none\n",
				tag, idx, (long long)s.id, headPos,
				(long long)s.skipLo, (long long)s.skipHi, (long long)(s.skipHi - s.skipLo + 1),
				firstSkipPos, lastSkipPos);
		}
	} else if (nextId >= 0) {
		const double nextPos = sorted[(size_t)nextId].pos;
		std::printf("  [%s] step %zu: emitted id=%lld pos=%.12f | skipped range none | next id=%lld pos=%.12f gap=%.9f s\n",
			tag, idx, (long long)s.id, headPos, (long long)nextId, nextPos, nextPos - headPos);
	} else {
		std::printf("  [%s] step %zu: emitted id=%lld pos=%.12f | skipped range none | next id=none\n",
			tag, idx, (long long)s.id, headPos);
	}
}

int main(int argc, char** argv) {
	bool verboseLog = false;
	std::filesystem::path chartPath = "bin/windows/bin/assets/songs/termination/chart.json";
	for (int a = 1; a < argc; ++a) {
		const std::string arg(argv[a]);
		if (arg == "--log") verboseLog = true;
		else chartPath = std::filesystem::path(arg);
	}
	std::error_code ec;
	if (!std::filesystem::exists(chartPath, ec)) {
		std::printf("FAIL: chart not found: %s\n", chartPath.string().c_str());
		return 1;
	}
	const std::filesystem::path tempRoot = std::filesystem::temp_directory_path(ec)
		/ ("fvc8_spam_jack_sim_" + std::to_string((long long)_getpid()));
	std::filesystem::remove_all(tempRoot, ec);
	const std::filesystem::path songDir = tempRoot / "termination";
	std::filesystem::create_directories(songDir, ec);
	if (ec) {
		std::printf("FAIL: cannot create temp dir: %s\n", ec.message().c_str());
		return 1;
	}
	std::filesystem::copy_file(chartPath, songDir / "chart.json",
		std::filesystem::copy_options::overwrite_existing, ec);
	if (ec) {
		std::printf("FAIL: cannot copy chart: %s\n", ec.message().c_str());
		return 1;
	}
	auto cleanup = [&]() {
		core_destroyChart();
		std::error_code rec;
		std::filesystem::remove_all(tempRoot, rec);
	};
	auto failExit = [&](const char* msg) {
		std::printf("FAIL: %s\n", msg);
		cleanup();
		return 1;
	};

	// 1. Load termination from JSON through the real core reader (transpiles to FVC).
	core_loadChart((songDir / "chart.json").string().c_str());
	const int64_t baseN = core_getLength();
	if (baseN <= 0) return failExit("core_loadChart read no notes from chart.json");
	std::vector<fvc8::Note> base;
	base.reserve((size_t)baseN);
	for (int64_t i = 0; i < baseN; ++i) {
		double pos = 0.0, dur = 0.0;
		uint64_t kind = 0;
		if (!core_getNoteFields(i, pos, dur, kind)) return failExit("core_getNoteFields failed");
		fvc8::Note n;
		n.pos = pos;
		n.dur = dur;
		n.idx = (uint32_t)(kind >> 32);
		n.kindLo = (uint32_t)(kind & 0xFFFFFFFFull);
		base.push_back(n);
	}
	std::printf("[load] %s\n", chartPath.string().c_str());
	std::printf("[load] notes=%lld firstPos=%.12f lastPos=%.12f\n",
		(long long)baseN, base.front().pos, base.back().pos);
	core_destroyChart();

	std::vector<fvc8::Note> baseSorted = sortedByPos(base);
	std::vector<uint8_t> baseBytes;
	if (!fvc8::encodeFile(base, baseBytes)) return failExit("encodeFile failed on termination notes");
	{
		std::vector<fvc8::Note> out;
		CHECK(fvc8::decodeFile(baseBytes.data(), baseBytes.size(), out));
		std::vector<fvc8::Note> outSorted = sortedForCompare(out);
		std::vector<fvc8::Note> expectSorted = sortedForCompare(base);
		CHECK(outSorted.size() == expectSorted.size());
		bool ok = outSorted.size() == expectSorted.size();
		for (size_t i = 0; ok && i < outSorted.size(); ++i)
			if (!noteBitsEq(outSorted[i], expectSorted[i])) ok = false;
		CHECK(ok);
		std::printf("[encode] termination only: notes=%zu bytes=%zu (%.3f bytes/note)\n",
			base.size(), baseBytes.size(), (double)baseBytes.size() / (double)base.size());
	}

	// 2. Add one spam jack before the first original note.
	const size_t JACK_N = 200000;
	const double jackBase = 4.0;
	const double jackStep = std::ldexp(1.0, -16);
	const uint32_t jackIdx = 2, jackType = 0, jackLane = 0;
	const double jackLast = fvc8::spamJackPos(jackBase, jackStep, (uint64_t)(JACK_N - 1));
	if (baseSorted.front().pos <= jackLast)
		return failExit("termination has notes inside the jack time range");
	std::vector<fvc8::Note> all = base;
	all.reserve(base.size() + JACK_N);
	for (size_t k = 0; k < JACK_N; ++k) {
		all.push_back(mk(fvc8::spamJackPos(jackBase, jackStep, (uint64_t)k), 0.0,
			jackIdx, jackType, jackLane));
	}
	std::vector<fvc8::Note> sortedAll = sortedByPos(all);
	for (size_t k = 0; k < JACK_N; ++k) {
		if (fvc8::dblBits(sortedAll[k].pos) != fvc8::dblBits(fvc8::spamJackPos(jackBase, jackStep, (uint64_t)k)))
			return failExit("sorted jack notes are not in order");
	}
	CHECK(sortedAll.size() == (size_t)baseN + JACK_N);
	CHECK(sortedAll[JACK_N - 1].pos < sortedAll[JACK_N].pos);
	std::printf("[jack] added notes=%zu base=%.12f (bits %llx) step=%.15f (bits %llx) count=%llu idx=%u type=%u lane=%u range=[%.12f..%.12f]\n",
		JACK_N, jackBase, (unsigned long long)fvc8::dblBits(jackBase), jackStep,
		(unsigned long long)fvc8::dblBits(jackStep), (unsigned long long)JACK_N,
		jackIdx, jackType, jackLane, jackBase, jackLast);

	// 3. Encode, validate the container and decode every note bit-exactly.
	std::vector<uint8_t> jackBytes;
	if (!fvc8::encodeFile(all, jackBytes)) return failExit("encodeFile failed with spam jack");
	uint32_t sc = 0;
	uint64_t tn = 0;
	CHECK(fvc8::parseFile(jackBytes.data(), jackBytes.size(), sc, tn));
	CHECK(tn == (uint64_t)sortedAll.size());
	CHECK(sc == 53u); // 50 budget shards + 3 splits at the 1-second jack boundaries
	uint64_t nextStart = 0, jackNotes = 0, jackRecords = 0;
	uint32_t seenSeconds = 0;
	bool statsOk = true;
	for (uint32_t s = 0; s < sc; ++s) {
		fvc8::DirEntry e;
		fvc8::ShardStats st;
		CHECK(fvc8::dirEntryAt(jackBytes.data(), jackBytes.size(), s, e));
		const uint8_t* payload = jackBytes.data() + e.payloadOffset;
		if (!fvc8::parseShardHeader(payload, (size_t)e.payloadBytes, st)) { statsOk = false; continue; }
		if (st.noteCount != e.noteCount) statsOk = false;
		if (st.firstPos != e.firstPos || st.lastPos != e.lastPos) statsOk = false;
		if (e.sec != fvc8::secondOf(st.firstPos)) statsOk = false;
		if (st.elemCount != fvc8::shardElemCount(st.incrementCount, st.noteCount, st.spamJackNotes, st.spamJackCount)) statsOk = false;
		const uint32_t durStart = fvc8::partStartElem(st, fvc8::kDurationPart);
		uint32_t at = fvc8::kMarkerSlotElems;
		while (at < durStart) {
			const uint8_t* q = payload + fvc8::kShardHeaderBytes + (size_t)at * 8u;
			const uint64_t word = fvc8::getU64(q);
			if (word == fvc8::kLaneIncrementMarker || word == fvc8::kTypeIncrementMarker || word == fvc8::kIndexIncrementMarker) {
				at += fvc8::kMarkerSlotElems;
				continue;
			}
			if (word == fvc8::kSpamJackMarker) {
				const uint64_t startIndex = fvc8::getU64(q + 8);
				const double recBase = fvc8::getF64(q + 16);
				const double recStep = fvc8::getF64(q + 24);
				const uint64_t mult = fvc8::getU64(q + 32);
				if (startIndex != nextStart) statsOk = false;
				if (fvc8::dblBits(recBase) != fvc8::dblBits(jackBase)) statsOk = false;
				if (fvc8::dblBits(recStep) != fvc8::dblBits(jackStep)) statsOk = false;
				if (mult < 2 || mult > (uint64_t)JACK_N - startIndex) statsOk = false;
				const int64_t firstSec = fvc8::secondOf(fvc8::spamJackPos(recBase, recStep, startIndex));
				const int64_t lastSec = fvc8::secondOf(fvc8::spamJackPos(recBase, recStep, startIndex + mult - 1));
				if (firstSec != lastSec) statsOk = false; // every piece stays inside one shard second
				if (firstSec >= 4 && firstSec <= 7) seenSeconds |= (1u << (unsigned)(firstSec - 4));
				nextStart += mult;
				jackNotes += mult;
				++jackRecords;
				at += fvc8::kSpamJackElems;
				continue;
			}
			++at; // literal position
		}
		if (at != durStart) statsOk = false;
	}
	CHECK(statsOk);
	CHECK(nextStart == (uint64_t)JACK_N);
	CHECK(jackNotes == (uint64_t)JACK_N);
	CHECK(jackRecords == (uint64_t)sc);
	CHECK(seenSeconds == 0xFu);
	CHECK(jackBytes.size() > baseBytes.size());
	std::printf("[encode] with jack: notes=%zu bytes=%zu (%.3f bytes/note)\n",
		all.size(), jackBytes.size(), (double)jackBytes.size() / (double)all.size());
	std::printf("[shards] count=%u jackRecords=%llu jackNotes=%llu jackStarts=[0..%llu] secondsSplit=[4,5,6,7]\n",
		sc, (unsigned long long)jackRecords, (unsigned long long)jackNotes,
		(unsigned long long)nextStart);
	std::printf("[size] position-part jack records=%llu bytes vs literal positions=%llu bytes (position-part reduction=%llu bytes); total file=%zu bytes including %u shard headers and %u dir entries\n",
		(unsigned long long)(jackRecords * (uint64_t)fvc8::kSpamJackElems * 8ull),
		(unsigned long long)(jackNotes * 8ull),
		(unsigned long long)(jackNotes * 8ull - jackRecords * (uint64_t)fvc8::kSpamJackElems * 8ull),
		jackBytes.size(), sc, sc);

	std::vector<fvc8::Note> decoded;
	CHECK(fvc8::decodeFile(jackBytes.data(), jackBytes.size(), decoded));
	CHECK(decoded.size() == sortedAll.size());
	bool decodeOk = decoded.size() == sortedAll.size();
	for (size_t i = 0; decodeOk && i < decoded.size(); ++i)
		if (!noteBitsEq(decoded[i], sortedAll[i])) decodeOk = false;
	CHECK(decodeOk);
	bool jackDecodeOk = decoded.size() >= JACK_N;
	for (size_t k = 0; jackDecodeOk && k < JACK_N; ++k) {
		const fvc8::Note& d = decoded[k];
		const double p = fvc8::spamJackPos(jackBase, jackStep, (uint64_t)k);
		if (fvc8::dblBits(d.pos) != fvc8::dblBits(p) || d.dur != 0.0
				|| d.idx != jackIdx || d.kindLo != ((jackType << 8) | jackLane)) jackDecodeOk = false;
	}
	CHECK(jackDecodeOk);
	std::printf("[decode] all notes bit-exact=%s jack notes bit-exact=%s notes=%zu\n",
		decodeOk ? "yes" : "no", jackDecodeOk ? "yes" : "no", decoded.size());

	// 4. Reload the jack file through the core note reader.
	{
		std::ofstream outF((songDir / "chart.fvc").string(), std::ios::binary | std::ios::trunc);
		outF.write(reinterpret_cast<const char*>(jackBytes.data()), (std::streamsize)jackBytes.size());
		if (!outF) return failExit("cannot write temp chart.fvc");
	}
	core_loadChart((songDir / "chart.fvc").string().c_str());
	const int64_t coreN = core_getLength();
	CHECK(coreN == (int64_t)sortedAll.size());
	bool coreReloadOk = (coreN == (int64_t)sortedAll.size());
	for (int64_t i = 0; coreReloadOk && i < coreN; ++i) {
		double pos = 0.0, dur = 0.0;
		uint64_t kind = 0;
		if (!core_getNoteFields(i, pos, dur, kind)) { coreReloadOk = false; break; }
		const fvc8::Note& e = sortedAll[(size_t)i];
		if (fvc8::dblBits(pos) != fvc8::dblBits(e.pos) || fvc8::dblBits(dur) != fvc8::dblBits(e.dur)
				|| kind != kindOf(e)) coreReloadOk = false;
	}
	CHECK(coreReloadOk);
	std::printf("[core] reloaded fvc notes=%lld fieldsBitExact=%s\n",
		(long long)coreN, coreReloadOk ? "yes" : "no");
	if (gFailures != 0) return failExit("container checks failed");

	// 5. Whole-song note loop with the constant 0.05 ms skip.
	const double skipGap = 0.00005;
	std::vector<RefStep> ref;
	std::vector<CoreStep> got;
	refSkipRun(sortedAll, 0.0, 400.0, skipGap, ref);
	corePass(0.0, 400.0, skipGap, got);
	CHECK(comparePass("whole-song skip loop", got, ref, sortedAll, false));
	int64_t firstId = 0, endId = 0, skippedTotal = 0;
	const bool stepsOk = verifyLoopSteps(got, sortedAll, skipGap, 0.0, 400.0, firstId, endId, skippedTotal);
	CHECK(stepsOk);
	CHECK(firstId == 0 && endId == (int64_t)sortedAll.size());
	uint64_t emittedJack = 0, emittedOrig = 0, skippedJack = 0, skippedOrig = 0, skipRanges = 0;
	bool rangeSplitOk = true;
	for (size_t i = 0; i < got.size(); ++i) {
		const CoreStep& s = got[i];
		if (s.id < (int64_t)JACK_N) ++emittedJack; else ++emittedOrig;
		if (s.skipLo >= 0) {
			++skipRanges;
			const int64_t jlo = s.skipLo;
			const int64_t jhi = std::min<int64_t>(s.skipHi, (int64_t)JACK_N - 1);
			if (jhi >= jlo) skippedJack += (uint64_t)(jhi - jlo + 1);
			const int64_t olo = std::max<int64_t>(s.skipLo, (int64_t)JACK_N);
			const int64_t ohi = s.skipHi;
			if (ohi >= olo) skippedOrig += (uint64_t)(ohi - olo + 1);
			const int64_t nextId = (i + 1 < got.size()) ? got[i + 1].id : -1;
			const int64_t land = s.skipHi + 1;
			if (nextId >= 0 && nextId != land) rangeSplitOk = false;
			if (nextId < 0 && s.skipHi != (int64_t)sortedAll.size() - 1) rangeSplitOk = false;
		} else if (i + 1 < got.size()) {
			if (got[i + 1].id != s.id + 1) rangeSplitOk = false;
		}
	}
	CHECK(rangeSplitOk);
	CHECK(emittedJack == 50000ull);
	CHECK(skippedJack == 150000ull);
	CHECK(emittedJack + skippedJack == (uint64_t)JACK_N);
	CHECK(emittedOrig + skippedOrig == (uint64_t)baseN);
	CHECK((uint64_t)got.size() + (uint64_t)skippedTotal == (uint64_t)sortedAll.size());
	CHECK(emittedJack + skippedJack + emittedOrig + skippedOrig == (uint64_t)sortedAll.size());
	std::printf("[loop] constant skip gap is 0.05 ms (%.6f s). Skipped range per emitted note is [emittedId+1 .. landingId-1];\n", skipGap);
	std::printf("[loop] landing id is the first note with (pos - emittedPos) >= 0.05 ms.\n");
	std::printf("[loop] pass --log to print every emitted step with its exact skipped range (%zu lines).\n", got.size());
	std::printf("[loop] whole song: emitted=%llu skipped=%llu total=%llu (match=%s) skipRanges=%llu\n",
		(unsigned long long)got.size(), (unsigned long long)skippedTotal,
		(unsigned long long)sortedAll.size(),
		((uint64_t)got.size() + (uint64_t)skippedTotal == (uint64_t)sortedAll.size()) ? "yes" : "no",
		(unsigned long long)skipRanges);
	std::printf("[loop] jack notes: emitted=%llu skipped=%llu total=%llu (match=%s)\n",
		(unsigned long long)emittedJack, (unsigned long long)skippedJack,
		(unsigned long long)JACK_N,
		(emittedJack + skippedJack == (uint64_t)JACK_N) ? "yes" : "no");
	std::printf("[loop] original notes: emitted=%llu skipped=%llu total=%lld (match=%s)\n",
		(unsigned long long)emittedOrig, (unsigned long long)skippedOrig, (long long)baseN,
		(emittedOrig + skippedOrig == (uint64_t)baseN) ? "yes" : "no");
	std::printf("[loop] sample steps (exact skipped ranges):\n");
	for (size_t i = 0; i < got.size() && i < 6; ++i) printStep("start", got, i, sortedAll);
	size_t transition = 0;
	while (transition < got.size() && got[transition].id < (int64_t)JACK_N) ++transition;
	for (size_t i = (transition > 2 ? transition - 2 : 0); i < got.size() && i <= transition + 1; ++i)
		printStep("jack->song", got, i, sortedAll);
	{
		size_t origSkips = 0, lastOrigSkip = 0;
		for (size_t i = 0; i < got.size(); ++i) {
			if (got[i].skipLo < (int64_t)JACK_N) continue;
			lastOrigSkip = i;
			if (origSkips < 3) printStep("song-skip", got, i, sortedAll);
			++origSkips;
		}
		if (origSkips > 0) printStep("song-skip-last", got, lastOrigSkip, sortedAll);
	}
	if (got.size() > 2) printStep("end", got, got.size() - 2, sortedAll);
	if (got.size() > 1) printStep("end", got, got.size() - 1, sortedAll);
	if (verboseLog) {
		std::printf("[loop] full whole-song step log (%zu steps):\n", got.size());
		for (size_t i = 0; i < got.size(); ++i) printStep("all", got, i, sortedAll);
	}

	// 6. Skip pass vs no-skip pass timing. Two measured loops:
	//    (a) iterator only, (b) the real note loop that reads all fields per emitted note.
	// Runs are interleaved in pairs and the median is reported.
	uint64_t sink = 0;
	auto timeOne = [&](double gap, bool readAllFields) {
		const auto t0 = std::chrono::steady_clock::now();
		core_timePrepare(0.0, 400.0, gap);
		uint64_t local = 0;
		size_t n = 0;
		while (core_timeNext()) {
			local += (uint64_t)core_timeId();
			if (readAllFields) {
				local += (uint64_t)(core_timePos() * 1000.0);
				local += (uint64_t)(core_timeDur() * 1000.0);
				local += (uint64_t)core_timeKind();
				local += (uint64_t)core_timeSkipLo();
				local += (uint64_t)core_timeSkipHi();
			}
			++n;
		}
		const auto t1 = std::chrono::steady_clock::now();
		sink += local + n;
		return std::chrono::duration<double, std::micro>(t1 - t0).count();
	};
	auto medianOf = [](std::vector<double> v) {
		std::sort(v.begin(), v.end());
		return v[v.size() / 2];
	};
	auto measurePair = [&](bool readAllFields, int pairs, double& skipMed, double& noSkipMed) {
		std::vector<double> skipTimes, noSkipTimes;
		skipTimes.reserve((size_t)pairs);
		noSkipTimes.reserve((size_t)pairs);
		for (int p = 0; p < pairs; ++p) {
			if ((p & 1) == 0) {
				skipTimes.push_back(timeOne(skipGap, readAllFields));
				noSkipTimes.push_back(timeOne(0.0, readAllFields));
			} else {
				noSkipTimes.push_back(timeOne(0.0, readAllFields));
				skipTimes.push_back(timeOne(skipGap, readAllFields));
			}
		}
		skipMed = medianOf(skipTimes);
		noSkipMed = medianOf(noSkipTimes);
	};
	double skipIterUs = 0.0, noSkipIterUs = 0.0, skipFullUs = 0.0, noSkipFullUs = 0.0;
	measurePair(false, 21, skipIterUs, noSkipIterUs);
	measurePair(true, 15, skipFullUs, noSkipFullUs);
	std::printf("[time] iterator only (median of 21 interleaved pairs): with 0.05 ms skip %.1f us/pass (%zu emits); without skip %.1f us/pass (%zu emits); %.2fx\n",
		skipIterUs, got.size(), noSkipIterUs, sortedAll.size(),
		skipIterUs > 0.0 ? noSkipIterUs / skipIterUs : 0.0);
	std::printf("[time] full field-read note loop (median of 15 interleaved pairs): with 0.05 ms skip %.1f us/pass; without skip %.1f us/pass; %.2fx\n",
		skipFullUs, noSkipFullUs, skipFullUs > 0.0 ? noSkipFullUs / skipFullUs : 0.0);
	std::printf("[time] emitted iterations: skip=%zu, no-skip=%zu (%.2fx fewer with skip); checksum=%llu\n",
		got.size(), sortedAll.size(), (double)sortedAll.size() / (double)got.size(),
		(unsigned long long)sink);
	CHECK(skipIterUs > 0.0 && noSkipIterUs > 0.0 && skipFullUs > 0.0 && noSkipFullUs > 0.0);

	// 7. No-skip whole-song pass must emit every note and match the reference.
	refSkipRun(sortedAll, 0.0, 400.0, 0.0, ref);
	corePass(0.0, 400.0, 0.0, got);
	CHECK(comparePass("whole-song no-skip loop", got, ref, sortedAll, false));
	CHECK(got.size() == sortedAll.size());
	{
		int64_t f = 0, e = 0, s = 0;
		CHECK(verifyLoopSteps(got, sortedAll, 0.0, 0.0, 400.0, f, e, s));
		CHECK(f == 0 && e == (int64_t)sortedAll.size() && s == 0);
	}

	// 8. 60 fps window pass like NoteSpawner: window [t - 0.3, t + 1.3] seconds.
	// Each frame emits notes in the window with the same 0.05 ms skip. For every
	// frame, emitted notes plus skipped ranges inside the window must equal the
	// exact number of notes in the window.
	const double lastPos = sortedAll.back().pos;
	const int maxFrame = (int)std::ceil((lastPos + 1.0) * 60.0);
	uint64_t frames = 0, windowMismatches = 0, coverageBad = 0;
	uint64_t winEmittedEvents = 0, winSkippedInWindow = 0;
	uint64_t winJackEmittedEvents = 0, winJackSkippedInWindow = 0, winJackRanges = 0;
	uint64_t windowNotesTotal = 0;
	for (int f = 0; f <= maxFrame; ++f) {
		const double t = (double)f / 60.0;
		const double from = t - 0.3;
		const double to = t + 1.3;
		refSkipRun(sortedAll, from, to, skipGap, ref);
		corePass(from, to, skipGap, got);
		if (!comparePass("60fps window", got, ref, sortedAll, windowMismatches < 3)) {
			++windowMismatches;
			continue;
		}
		int64_t fId = 0, eId = 0, sAll = 0;
		if (!verifyLoopSteps(got, sortedAll, skipGap, from, to, fId, eId, sAll)) ++coverageBad;
		int64_t skippedInWindow = 0;
		for (const CoreStep& s : got) {
			if (s.id < (int64_t)JACK_N) ++winJackEmittedEvents;
			if (s.skipLo < 0) continue;
			const int64_t lo = std::max<int64_t>(s.skipLo, fId);
			const int64_t hi = std::min<int64_t>(s.skipHi, eId - 1);
			if (hi < lo) continue;
			const int64_t cnt = hi - lo + 1;
			skippedInWindow += cnt;
			const int64_t jlo = std::max<int64_t>(lo, 0);
			const int64_t jhi = std::min<int64_t>(hi, (int64_t)JACK_N - 1);
			if (jhi >= jlo) {
				winJackSkippedInWindow += (uint64_t)(jhi - jlo + 1);
				++winJackRanges;
			}
		}
		const int64_t windowNotes = eId - fId;
		windowNotesTotal += (uint64_t)windowNotes;
		winEmittedEvents += got.size();
		winSkippedInWindow += (uint64_t)skippedInWindow;
		if ((int64_t)got.size() + skippedInWindow != windowNotes) ++coverageBad;
		++frames;
	}
	CHECK(windowMismatches == 0);
	CHECK(coverageBad == 0);
	CHECK(frames > 0);
	CHECK(winJackEmittedEvents > 0 && winJackSkippedInWindow > 0);
	CHECK(winEmittedEvents + winSkippedInWindow == windowNotesTotal);
	std::printf("[60fps] frames=%llu window=[t-0.3,t+1.3]s emittedEvents=%llu skippedEventsInWindow=%llu windowNoteVisits=%llu (match=%s) mismatches=%llu coverageBad=%llu\n",
		(unsigned long long)frames, (unsigned long long)winEmittedEvents,
		(unsigned long long)winSkippedInWindow, (unsigned long long)windowNotesTotal,
		(winEmittedEvents + winSkippedInWindow == windowNotesTotal) ? "yes" : "no",
		(unsigned long long)windowMismatches, (unsigned long long)coverageBad);
	std::printf("[60fps] jack events: emitted=%llu skippedInWindow=%llu skipRanges=%llu\n",
		(unsigned long long)winJackEmittedEvents, (unsigned long long)winJackSkippedInWindow,
		(unsigned long long)winJackRanges);

	cleanup();
	std::printf("simulate_spam_jack: %d checks, %d failures\n", gChecks, gFailures);
	return gFailures == 0 ? 0 : 1;
}
