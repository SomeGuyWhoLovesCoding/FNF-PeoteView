// 250,000,000-note spam jack test.
// Keeps the same 2^-16 s jack step and 0.05 ms skip gap as simulate_spam_jack.
// Format mode builds the v10 container in the termination song folder by
// streaming real fvc8 shards (no 250M full note vector for encoding), then
// verifies it through parseFile/dirEntryAt/decodeShard and decodeFile.
// Core mode builds the same sorted note store directly, verifies exact skipped
// ranges/totals, samples 60 fps windows and times skip vs no-skip loops.
#define CHART_FILE_TEST
#include "../src/underlying/data/chart/chart_file_core.cpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <new>
#include <string>
#include <vector>

static int gChecks = 0;
static int gFailures = 0;
#define CHECK(cond) do { ++gChecks; if (!(cond)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++gFailures; } } while (0)

static const uint64_t JACK_N = 250000000ull;
static const double JACK_STEP = std::ldexp(1.0, -16); // 0.0000152587890625 s
static const double SKIP_GAP = 0.00005; // 0.05 ms
static const uint32_t JACK_IDX = 2, JACK_TYPE = 0, JACK_LANE = 0;
static const uint32_t JACK_KIND_LO = ((JACK_TYPE & 0xFFFFFFu) << 8) | (JACK_LANE & 0xFFu);
static const size_t SHARD_BUDGET = 4096;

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

static std::vector<fvc8::Note> sortedForCompare(std::vector<fvc8::Note> in) {
	std::sort(in.begin(), in.end(), [](const fvc8::Note& a, const fvc8::Note& b) {
		if (fvc8::dblBits(a.pos) != fvc8::dblBits(b.pos)) return a.pos < b.pos;
		if (a.idx != b.idx) return a.idx < b.idx;
		if (a.kindLo != b.kindLo) return a.kindLo < b.kindLo;
		return fvc8::dblBits(a.dur) < fvc8::dblBits(b.dur);
	});
	return in;
}

static uint64_t firstJackAtOrAfter(double target, double jackBase) {
	uint64_t lo = 0, hi = JACK_N;
	while (lo < hi) {
		const uint64_t mid = lo + (hi - lo) / 2;
		if (fvc8::spamJackPos(jackBase, JACK_STEP, mid) < target) lo = mid + 1;
		else hi = mid;
	}
	return lo;
}

static bool loadBaseNotes(const std::filesystem::path& chartPath, std::vector<fvc8::Note>& out) {
	std::error_code ec;
	const std::filesystem::path fvcPath = chartPath.parent_path() / "chart.fvc";
	// Remove the previous decoded chart so the base always comes from chart.json.
	std::filesystem::remove(fvcPath, ec);
	if (ec) {
		std::printf("FAIL: cannot reset %s: %s\n", fvcPath.string().c_str(), ec.message().c_str());
		return false;
	}
	core_loadChart(chartPath.string().c_str());
	const int64_t n = core_getLength();
	if (n <= 0) {
		std::printf("FAIL: core_loadChart read no notes from %s\n", chartPath.string().c_str());
		core_destroyChart();
		return false;
	}
	out.clear();
	out.reserve((size_t)n);
	for (int64_t i = 0; i < n; ++i) {
		double pos = 0.0, dur = 0.0;
		uint64_t kind = 0;
		if (!core_getNoteFields(i, pos, dur, kind)) {
			std::printf("FAIL: core_getNoteFields(%lld) failed\n", (long long)i);
			core_destroyChart();
			return false;
		}
		fvc8::Note note;
		note.pos = pos;
		note.dur = dur;
		note.idx = (uint32_t)(kind >> 32);
		note.kindLo = (uint32_t)(kind & 0xFFFFFFFFull);
		out.push_back(note);
	}
	core_destroyChart();
	std::stable_sort(out.begin(), out.end(), [](const fvc8::Note& a, const fvc8::Note& b) { return a.pos < b.pos; });
	std::printf("[base] loaded notes=%zu from %s (base v10 chart.fvc decoded in song folder)\n",
		out.size(), chartPath.string().c_str());
	return true;
}

// ---------------------------------------------------------------------------
// Format mode: stream 61,037 real fvc8 shards into termination/chart.fvc.
// ---------------------------------------------------------------------------
struct DirRec {
	int64_t sec = 0;
	uint64_t count = 0;
	uint64_t off = 0;
	uint64_t bytes = 0;
	double firstPos = 0.0;
	double lastPos = 0.0;
};

static bool runFormatMode(const std::filesystem::path& chartPath, bool fullDecode) {
	std::vector<fvc8::Note> base;
	if (!loadBaseNotes(chartPath, base)) return false;
	const std::filesystem::path songDir = chartPath.parent_path();
	const std::filesystem::path fvcPath = songDir / "chart.fvc";
	const std::filesystem::path tmpPath = songDir / "chart.fvc.tmp";
	const double jackBase = std::floor(base.back().pos) + 1.0;
	const double jackLast = fvc8::spamJackPos(jackBase, JACK_STEP, JACK_N - 1);
	const uint64_t jackShards = (JACK_N + SHARD_BUDGET - 1) / SHARD_BUDGET;
	const uint32_t shardCount = (uint32_t)(1 + jackShards);
	const uint64_t dataOffset = (uint64_t)fvc8::kHeaderBytes + (uint64_t)shardCount * fvc8::kDirEntryBytes;
	std::printf("[format] baseNotes=%zu jackNotes=%llu total=%llu shards=%u (base=1 jack=%llu)\n",
		base.size(), (unsigned long long)JACK_N, (unsigned long long)(base.size() + JACK_N),
		shardCount, (unsigned long long)jackShards);
	std::printf("[format] jack base=%.12f last=%.12f step=%.15f (2^-16)\n",
		jackBase, jackLast, JACK_STEP);
	std::printf("[format] writing %s (+ .tmp staging in same folder)\n", fvcPath.string().c_str());

	const auto t0 = std::chrono::steady_clock::now();
	std::ofstream out(tmpPath.string().c_str(), std::ios::binary | std::ios::trunc);
	if (!out) {
		std::printf("FAIL: cannot open %s\n", tmpPath.string().c_str());
		return false;
	}
	std::vector<uint8_t> zeros((size_t)dataOffset, 0);
	out.write(reinterpret_cast<const char*>(zeros.data()), (std::streamsize)zeros.size());
	zeros.clear();
	zeros.shrink_to_fit();
	if (!out) {
		std::printf("FAIL: cannot prewrite header/dir area\n");
		return false;
	}

	std::vector<DirRec> dirs;
	dirs.reserve(shardCount);
	std::vector<uint8_t> payload;
	payload.reserve(40000);
	std::vector<fvc8::Note> slice(SHARD_BUDGET);
	uint64_t currentOff = dataOffset;
	uint64_t totalJackPosted = 0;
	bool ok = true;

	auto appendShard = [&](const fvc8::Note* notes, size_t count, bool baseShard) -> bool {
		if (!fvc8::encodeShard(notes, count, payload)) return false;
		fvc8::ShardStats st;
		if (!fvc8::parseShardHeader(payload.data(), payload.size(), st)) return false;
		if (st.noteCount != count) return false;
		if (!baseShard && (st.spamJackCount != 1u || st.spamJackNotes != count)) return false;
		DirRec r;
		r.sec = fvc8::secondOf(st.firstPos);
		r.count = st.noteCount;
		r.off = currentOff;
		r.bytes = payload.size();
		r.firstPos = st.firstPos;
		r.lastPos = st.lastPos;
		out.write(reinterpret_cast<const char*>(payload.data()), (std::streamsize)payload.size());
		if (!out) return false;
		currentOff += payload.size();
		dirs.push_back(r);
		return true;
	};

	if (!appendShard(base.data(), base.size(), true)) {
		std::printf("FAIL: base shard encode failed\n");
		ok = false;
	}
	for (uint64_t s = 0; ok && s < jackShards; ++s) {
		const uint64_t start = s * SHARD_BUDGET;
		const size_t count = (size_t)std::min<uint64_t>(SHARD_BUDGET, JACK_N - start);
		for (size_t j = 0; j < count; ++j)
			slice[j] = mk(fvc8::spamJackPos(jackBase, JACK_STEP, start + j), 0.0, JACK_IDX, JACK_TYPE, JACK_LANE);
		if (!appendShard(slice.data(), count, false)) {
			std::printf("FAIL: jack shard %llu encode failed\n", (unsigned long long)s);
			ok = false;
			break;
		}
		totalJackPosted += count;
		if ((s + 1) % 16384 == 0)
			std::printf("[format] encoded %llu / %llu jack notes (%.1f s)\n",
				(unsigned long long)totalJackPosted, (unsigned long long)JACK_N,
				std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
	}
	if (ok && (dirs.size() != shardCount || totalJackPosted != JACK_N)) {
		std::printf("FAIL: shard tally mismatch dirs=%zu shards=%u jack=%llu\n",
			dirs.size(), shardCount, (unsigned long long)totalJackPosted);
		ok = false;
	}
	const uint64_t fileSize = currentOff;
	std::vector<uint8_t> head;
	if (ok) {
		head.assign((size_t)dataOffset, 0);
		fvc8::writeFileHeader(head.data(), shardCount,
			fvc8::U128((uint64_t)base.size() + JACK_N), dataOffset, fileSize);
		for (size_t i = 0; i < dirs.size(); ++i) {
			const DirRec& r = dirs[i];
			fvc8::writeDirEntry(head.data() + fvc8::kHeaderBytes + i * fvc8::kDirEntryBytes,
				r.sec, fvc8::U128(r.count), r.off, r.bytes, r.firstPos, r.lastPos);
		}
	}
	if (ok) {
		out.seekp(0);
		out.write(reinterpret_cast<const char*>(head.data()), (std::streamsize)head.size());
		out.flush();
		if (!out) {
			std::printf("FAIL: cannot write header/dir\n");
			ok = false;
		}
	}
	out.close();
	if (!ok) {
		std::error_code rec;
		std::filesystem::remove(tmpPath, rec);
		return false;
	}
	std::error_code ec;
#ifdef _WIN32
	ec.clear();
	const BOOL moved = MoveFileExA(tmpPath.string().c_str(), fvcPath.string().c_str(),
		MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
	if (!moved) {
		std::printf("FAIL: cannot replace %s (GetLastError=%lu)\n",
			fvcPath.string().c_str(), (unsigned long)GetLastError());
		std::filesystem::remove(tmpPath, ec);
		return false;
	}
#else
	std::filesystem::rename(tmpPath, fvcPath, ec);
	if (ec) {
		std::printf("FAIL: cannot replace %s: %s\n", fvcPath.string().c_str(), ec.message().c_str());
		return false;
	}
#endif
	const double writeSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
	std::printf("[format] wrote chart.fvc: %llu bytes (%.3f bytes/note, %.3f notes/byte) in %.1f s\n",
		(unsigned long long)fileSize, (double)fileSize / (double)(base.size() + JACK_N),
		(double)(base.size() + JACK_N) / (double)fileSize, writeSec);
	std::printf("[format] position-part jack records=%llu bytes vs literal positions=%llu bytes (saved %llu bytes)\n",
		(unsigned long long)(jackShards * (uint64_t)fvc8::kSpamJackElems * 8ull),
		(unsigned long long)(JACK_N * 8ull),
		(unsigned long long)(JACK_N * 8ull - jackShards * (uint64_t)fvc8::kSpamJackElems * 8ull));
	std::printf("[format] shard layout: base=1 + jack=%llu => %u shards, dir entries=%llu bytes\n",
		(unsigned long long)jackShards, shardCount,
		(unsigned long long)((uint64_t)shardCount * fvc8::kDirEntryBytes));

	// Verify the written file with the real codec: mmap it.
	if (gFailures != 0) return false;
	HANDLE hFile = CreateFileA(fvcPath.string().c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
		OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (hFile == INVALID_HANDLE_VALUE) {
		std::printf("FAIL: cannot open written chart.fvc for verification\n");
		return false;
	}
	LARGE_INTEGER fsz;
	if (!GetFileSizeEx(hFile, &fsz) || fsz.QuadPart <= 0) {
		std::printf("FAIL: GetFileSizeEx failed\n");
		CloseHandle(hFile);
		return false;
	}
	HANDLE hMap = CreateFileMappingA(hFile, nullptr, PAGE_READONLY, 0, 0, nullptr);
	if (!hMap) {
		std::printf("FAIL: CreateFileMapping failed\n");
		CloseHandle(hFile);
		return false;
	}
	const uint8_t* data = (const uint8_t*)MapViewOfFile(hMap, FILE_MAP_READ, 0, 0, 0);
	if (!data) {
		std::printf("FAIL: MapViewOfFile failed\n");
		CloseHandle(hMap);
		CloseHandle(hFile);
		return false;
	}
	const size_t size = (size_t)fsz.QuadPart;
	uint32_t sc = 0;
	fvc8::U128 tn;
	CHECK(fvc8::parseFile(data, size, sc, tn));
	CHECK(sc == shardCount);
	CHECK(tn == fvc8::U128((uint64_t)base.size() + JACK_N));

	const auto tv0 = std::chrono::steady_clock::now();
	uint64_t expectedOffset = dataOffset;
	uint64_t countedNotes = 0, countedJack = 0;
	bool allOk = true;
	std::vector<fvc8::Note> shardOut;
	shardOut.reserve(SHARD_BUDGET);
	const uint64_t expectStepBits = fvc8::dblBits(JACK_STEP);
#define VCHK(cond, msg) do { if (!(cond)) { \
		std::printf("[verify] FAIL shard %u: %s\n", s, msg); allOk = false; goto verify_done; } } while (0)
	for (uint32_t s = 0; s < sc; ++s) {
		fvc8::DirEntry e;
		VCHK(fvc8::dirEntryAt(data, size, s, e), "dirEntryAt");
		VCHK(e.payloadOffset == expectedOffset, "payloadOffset != expectedOffset");
		VCHK(e.noteCount.hi == 0 && e.payloadBytes >= fvc8::kShardHeaderBytes, "noteCount.hi or payloadBytes");
		expectedOffset += e.payloadBytes;
		fvc8::ShardStats st;
		VCHK(fvc8::parseShardHeader(data + e.payloadOffset, (size_t)e.payloadBytes, st), "parseShardHeader");
		VCHK(e.noteCount.lo == st.noteCount && e.firstPos == st.firstPos && e.lastPos == st.lastPos,
			"dir entry does not match shard stats");
		VCHK(e.sec == fvc8::secondOf(st.firstPos), "dir sec != secondOf(firstPos)");
		if (s == 0) {
			VCHK(e.noteCount.lo == base.size(), "base shard noteCount");
			VCHK(fvc8::decodeShard(data + e.payloadOffset, (size_t)e.payloadBytes, shardOut), "decodeShard base");
			VCHK(shardOut.size() == base.size(), "base decoded size");
			std::vector<fvc8::Note> got = sortedForCompare(shardOut);
			std::vector<fvc8::Note> want = sortedForCompare(base);
			VCHK(got.size() == want.size(), "base compare size");
			for (size_t i = 0; i < got.size(); ++i)
				VCHK(noteBitsEq(got[i], want[i]), "base note bits");
			countedNotes += st.noteCount;
			continue;
		}
		const uint64_t shardIdx = (uint64_t)(s - 1);
		const uint64_t start = shardIdx * SHARD_BUDGET;
		const size_t cnt = (size_t)std::min<uint64_t>(SHARD_BUDGET, JACK_N - start);
		VCHK(e.noteCount.lo == cnt && st.noteCount == cnt, "jack shard noteCount");
		VCHK(st.spamJackCount == 1u && st.spamJackNotes == cnt, "jack shard stats");
		const double firstExp = fvc8::spamJackPos(jackBase, JACK_STEP, start);
		const double lastExp = fvc8::spamJackPos(jackBase, JACK_STEP, start + cnt - 1);
		VCHK(fvc8::dblBits(e.firstPos) == fvc8::dblBits(firstExp), "jack firstPos bits");
		VCHK(fvc8::dblBits(e.lastPos) == fvc8::dblBits(lastExp), "jack lastPos bits");
		const uint8_t* shardPayload = data + e.payloadOffset;
		// Position part: note-pos marker, increment marker slots, then the record.
		const uint8_t* rec = shardPayload + fvc8::kShardHeaderBytes
			+ (size_t)(1u + st.incrementCount) * fvc8::kMarkerSlotElems * 8u;
		VCHK(fvc8::getU64(rec) == fvc8::kSpamJackMarker, "jack record marker");
		VCHK(fvc8::getU64(rec + 8) == 0ull, "jack startIndex");
		VCHK(fvc8::getU64(rec + 16) == fvc8::dblBits(firstExp), "jack record basePos bits");
		VCHK(fvc8::getU64(rec + 24) == expectStepBits, "jack record step bits");
		VCHK(fvc8::getU64(rec + 32) == (uint64_t)cnt, "jack record multiplier");
		VCHK(fvc8::decodeShard(shardPayload, (size_t)e.payloadBytes, shardOut), "decodeShard jack");
		VCHK(shardOut.size() == cnt, "jack decoded size");
		for (size_t j = 0; j < cnt; ++j) {
			const fvc8::Note& d = shardOut[j];
			const double p = fvc8::spamJackPos(jackBase, JACK_STEP, start + j);
			VCHK(fvc8::dblBits(d.pos) == fvc8::dblBits(p) && d.dur == 0.0
				&& d.idx == JACK_IDX && d.kindLo == JACK_KIND_LO, "jack decoded note bits");
		}
		countedNotes += cnt;
		countedJack += cnt;
	}
verify_done:
#undef VCHK
	CHECK(allOk);
	CHECK(expectedOffset == (uint64_t)size);
	CHECK(countedNotes == (uint64_t)base.size() + JACK_N);
	CHECK(countedJack == JACK_N);
	const double verifySec = std::chrono::duration<double>(std::chrono::steady_clock::now() - tv0).count();
	std::printf("[format] verified all %u shards, %llu notes bit-exact (jack=%llu) via parseFile/dirEntryAt/decodeShard in %.1f s\n",
		sc, (unsigned long long)countedNotes, (unsigned long long)countedJack, verifySec);

	if (fullDecode && gFailures == 0) {
		try {
			const auto td0 = std::chrono::steady_clock::now();
			std::vector<fvc8::Note> decoded;
			const bool decOk = fvc8::decodeFile(data, size, decoded);
			const double decSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - td0).count();
			CHECK(decOk);
			CHECK(decoded.size() == (size_t)(base.size() + JACK_N));
			bool sampleOk = decOk && decoded.size() == (size_t)(base.size() + JACK_N);
			const uint64_t samples[] = { 0ull, 1ull, 3ull, 4ull, JACK_N - 1ull, JACK_N - 2ull, 4095ull, 4096ull, 65535ull, 65536ull };
			for (uint64_t k : samples) {
				if (!sampleOk || k >= JACK_N) continue;
				const fvc8::Note& d = decoded[(size_t)base.size() + (size_t)k];
				const double p = fvc8::spamJackPos(jackBase, JACK_STEP, k);
				if (fvc8::dblBits(d.pos) != fvc8::dblBits(p) || d.dur != 0.0
					|| d.idx != JACK_IDX || d.kindLo != JACK_KIND_LO) sampleOk = false;
			}
			for (uint64_t k = 0; k < JACK_N && sampleOk; k += 1000003ull) {
				const fvc8::Note& d = decoded[(size_t)base.size() + (size_t)k];
				const double p = fvc8::spamJackPos(jackBase, JACK_STEP, k);
				if (fvc8::dblBits(d.pos) != fvc8::dblBits(p) || d.dur != 0.0
					|| d.idx != JACK_IDX || d.kindLo != JACK_KIND_LO) sampleOk = false;
			}
			CHECK(sampleOk);
			std::printf("[format] decodeFile decoded %zu notes in %.1f s (samples bit-exact=%s)\n",
				decoded.size(), decSec, sampleOk ? "yes" : "no");
		} catch (const std::exception& ex) {
			std::printf("FAIL: decodeFile threw: %s\n", ex.what());
			++gFailures;
		}
		CHECK(gFailures == 0);
	}
	UnmapViewOfFile(data);
	CloseHandle(hMap);
	CloseHandle(hFile);
	return gFailures == 0;
}

// ---------------------------------------------------------------------------
// Core mode: build the full 250M-note store directly, verify, then time.
// ---------------------------------------------------------------------------
struct RefStep { int64_t id = -1; int64_t skipLo = -1; int64_t skipHi = -1; };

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

static bool runCoreMode(const std::filesystem::path& chartPath, int iterPairs, int fullPairs) {
	const std::filesystem::path fvcPath = chartPath.parent_path() / "chart.fvc";
	std::error_code existsEc;
	if (!std::filesystem::exists(fvcPath, existsEc)) {
		std::printf("FAIL: %s not found; run --format first to write the 250M chart with spam-jack markers\n",
			fvcPath.string().c_str());
		return false;
	}
	HANDLE hFile = CreateFileA(fvcPath.string().c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
		OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (hFile == INVALID_HANDLE_VALUE) {
		std::printf("FAIL: cannot open %s\n", fvcPath.string().c_str());
		return false;
	}
	LARGE_INTEGER fsz;
	if (!GetFileSizeEx(hFile, &fsz) || fsz.QuadPart <= 0) {
		std::printf("FAIL: GetFileSizeEx failed\n");
		CloseHandle(hFile);
		return false;
	}
	HANDLE hMap = CreateFileMappingA(hFile, nullptr, PAGE_READONLY, 0, 0, nullptr);
	if (!hMap) {
		std::printf("FAIL: CreateFileMapping failed\n");
		CloseHandle(hFile);
		return false;
	}
	const uint8_t* data = (const uint8_t*)MapViewOfFile(hMap, FILE_MAP_READ, 0, 0, 0);
	if (!data) {
		std::printf("FAIL: MapViewOfFile failed\n");
		CloseHandle(hMap);
		CloseHandle(hFile);
		return false;
	}
	const size_t size = (size_t)fsz.QuadPart;
	auto closeMap = [&]() {
		if (data) UnmapViewOfFile(data);
		if (hMap) CloseHandle(hMap);
		if (hFile != INVALID_HANDLE_VALUE) CloseHandle(hFile);
		data = nullptr;
		hMap = nullptr;
		hFile = INVALID_HANDLE_VALUE;
	};

	ChartFileReader reader;
	ShardedNoteStore& store = reader.testStore();
	std::vector<fvc8::Note> base;
	std::vector<fvc8::Note> shardOut;
	shardOut.reserve(SHARD_BUDGET);
	uint32_t sc = 0;
	fvc8::U128 headerTotal;
	const bool fileOk = fvc8::parseFile(data, size, sc, headerTotal);
	const uint64_t expectedShards = 1u + (JACK_N + SHARD_BUDGET - 1) / SHARD_BUDGET;
	CHECK(fileOk);
	CHECK(sc == expectedShards);
	uint64_t expectedOffset = (uint64_t)fvc8::kHeaderBytes + (uint64_t)sc * fvc8::kDirEntryBytes;
	uint64_t baseNotesDecoded = 0, jackMarkers = 0, jackNotesRestored = 0;
	double jackBase = 0.0, jackLast = 0.0;
	bool decodeOk = fileOk;
	const auto tb0 = std::chrono::steady_clock::now();
	try {
		store.units.reserve(4096);
		for (uint32_t s = 0; decodeOk && s < sc; ++s) {
			fvc8::DirEntry e;
			if (!fvc8::dirEntryAt(data, size, s, e)) { decodeOk = false; break; }
			if (e.payloadOffset != expectedOffset || e.noteCount.hi != 0
					|| e.payloadBytes < fvc8::kShardHeaderBytes) { decodeOk = false; break; }
			expectedOffset += e.payloadBytes;
			fvc8::ShardStats st;
			if (!fvc8::parseShardHeader(data + e.payloadOffset, (size_t)e.payloadBytes, st)) { decodeOk = false; break; }
			if (e.noteCount.lo != st.noteCount || e.firstPos != st.firstPos || e.lastPos != st.lastPos
					|| e.sec != fvc8::secondOf(st.firstPos)) { decodeOk = false; break; }
			// decodeShard restores positions from kSpamJackMarker records.
			if (!fvc8::decodeShard(data + e.payloadOffset, (size_t)e.payloadBytes, shardOut)
					|| shardOut.size() != st.noteCount) { decodeOk = false; break; }
			if (s == 0) {
				base = shardOut;
				baseNotesDecoded = base.size();
				if (base.empty()) { decodeOk = false; break; }
				// Non-jack shards may reorder notes for marker compression;
				// adoptDecoded sorts them back into position order.
				std::stable_sort(base.begin(), base.end(),
					[](const fvc8::Note& a, const fvc8::Note& b) { return a.pos < b.pos; });
				jackBase = std::floor(base.back().pos) + 1.0;
				jackLast = fvc8::spamJackPos(jackBase, JACK_STEP, JACK_N - 1);
			} else {
				if (st.spamJackCount != 1u || st.spamJackNotes != st.noteCount) { decodeOk = false; break; }
				const uint64_t shardIdx = (uint64_t)(s - 1);
				const uint64_t startIdx = shardIdx * SHARD_BUDGET;
				const size_t cnt = (size_t)std::min<uint64_t>(SHARD_BUDGET, JACK_N - startIdx);
				if (st.noteCount != cnt) { decodeOk = false; break; }
				const double firstExp = fvc8::spamJackPos(jackBase, JACK_STEP, startIdx);
				const double lastExp = fvc8::spamJackPos(jackBase, JACK_STEP, startIdx + cnt - 1);
				if (fvc8::dblBits(e.firstPos) != fvc8::dblBits(firstExp)
						|| fvc8::dblBits(e.lastPos) != fvc8::dblBits(lastExp)) { decodeOk = false; break; }
				const uint8_t* payload = data + e.payloadOffset;
				const uint8_t* rec = payload + fvc8::kShardHeaderBytes
					+ (size_t)(1u + st.incrementCount) * fvc8::kMarkerSlotElems * 8u;
				if (fvc8::getU64(rec) != fvc8::kSpamJackMarker
						|| fvc8::getU64(rec + 8) != 0ull
						|| fvc8::getU64(rec + 16) != fvc8::dblBits(firstExp)
						|| fvc8::getU64(rec + 24) != fvc8::dblBits(JACK_STEP)
						|| fvc8::getU64(rec + 32) != (uint64_t)cnt) { decodeOk = false; break; }
				++jackMarkers;
				for (size_t j = 0; j < cnt; ++j) {
					const fvc8::Note& d = shardOut[j];
					const double p = fvc8::spamJackPos(jackBase, JACK_STEP, startIdx + j);
					if (fvc8::dblBits(d.pos) != fvc8::dblBits(p) || d.dur != 0.0
							|| d.idx != JACK_IDX || d.kindLo != JACK_KIND_LO) { decodeOk = false; break; }
				}
				if (!decodeOk) break;
				jackNotesRestored += cnt;
			}
			const std::vector<fvc8::Note>& decodedForStore = (s == 0) ? base : shardOut;
			for (const fvc8::Note& src : decodedForStore) {
				const int64_t sec = fvc8::secondOf(src.pos);
				if (store.units.empty() || store.units.back().sec != sec) {
					ShardedNoteStore::Unit u;
					u.sec = sec;
					store.units.push_back(std::move(u));
				}
				ChartNote cn;
				cn.pos = src.pos;
				cn.dur = src.dur;
				cn.idx = src.idx;
				cn.kindLo = src.kindLo;
				store.units.back().notes.push_back(cn);
			}
		}
	} catch (const std::exception& ex) {
		std::printf("FAIL: could not build 250M note store from chart.fvc: %s\n", ex.what());
		closeMap();
		return false;
	}
	closeMap();
	CHECK(decodeOk);
	CHECK(expectedOffset == (uint64_t)size);
	CHECK(baseNotesDecoded > 0);
	CHECK(jackMarkers == (JACK_N + SHARD_BUDGET - 1) / SHARD_BUDGET);
	CHECK(jackNotesRestored == JACK_N);
	CHECK(!base.empty() && jackBase > base.back().pos);
	CHECK(headerTotal == fvc8::U128((uint64_t)base.size() + JACK_N));
	if (!decodeOk || base.empty()) return false;
	const int64_t baseN = (int64_t)base.size();
	const int64_t totalN = baseN + (int64_t)JACK_N;
	const uint64_t JACK_EMITTED = JACK_N / 4;
	const double toSec = jackLast + 10.0;
	if (!(fvc8::spamJackPos(jackBase, JACK_STEP, 1) - fvc8::spamJackPos(jackBase, JACK_STEP, 0) == JACK_STEP)) {
		std::printf("FAIL: bad jack step\n");
		return false;
	}
	store.rebuildTotals();
	CHECK(store.size() == totalN);
	const double buildSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - tb0).count();
	std::printf("[core] decoded chart.fvc: %llu bytes, %u shards, %llu spam-jack markers, %llu jack notes restored from markers, %llu base notes in %.1f s\n",
		(unsigned long long)size, sc, (unsigned long long)jackMarkers,
		(unsigned long long)jackNotesRestored, (unsigned long long)baseNotesDecoded, buildSec);
	std::printf("[core] base=%lld notes, jack=%llu notes (base=%.12f last=%.12f), total=%lld\n",
		(long long)baseN, (unsigned long long)JACK_N, jackBase, jackLast, (long long)totalN);
	std::printf("[core] built store: %zu units, %lld notes\n",
		store.units.size(), (long long)store.size());

	gReader = &reader;

	// Exact whole-song skip verification.
	std::vector<RefStep> ref;
	refSkipRun(base, 0.0, jackBase, SKIP_GAP, ref);
	uint64_t origSkipped = 0, origRangeCount = 0;
	for (const RefStep& r : ref) {
		if (r.skipLo >= 0) {
			origSkipped += (uint64_t)(r.skipHi - r.skipLo + 1);
			++origRangeCount;
		}
	}
	core_timePrepare(0.0, toSec, SKIP_GAP);
	bool passOk = true;
	uint64_t emittedTotal = 0, skippedTotal = 0, emittedOrig = 0, skippedOrig = 0;
	uint64_t emittedJack = 0, skippedJack = 0, checkedRanges = 0;
	for (size_t ri = 0; ri < ref.size(); ++ri) {
		if (!core_timeNext()) { passOk = false; break; }
		const RefStep& r = ref[ri];
		const ChartNote& out = store.tc.out;
		if (store.tc.outId != r.id || store.tc.skipLo != r.skipLo || store.tc.skipHi != r.skipHi) { passOk = false; break; }
		if (fvc8::dblBits(out.pos) != fvc8::dblBits(base[(size_t)r.id].pos)
			|| fvc8::dblBits(out.dur) != fvc8::dblBits(base[(size_t)r.id].dur)
			|| out.idx != base[(size_t)r.id].idx || out.kindLo != base[(size_t)r.id].kindLo) {
			passOk = false; break;
		}
		++emittedOrig;
		if (r.skipLo >= 0) {
			if (store.skipRanges.size() != checkedRanges + 1 || store.skipRanges.back().head != r.id
					|| store.skipRanges.back().lo != r.skipLo || store.skipRanges.back().hi != r.skipHi) {
				passOk = false; break;
			}
			++checkedRanges;
			skippedOrig += (uint64_t)(r.skipHi - r.skipLo + 1);
		}
	}
	if (passOk) {
		for (uint64_t e = 0; e < JACK_EMITTED; ++e) {
			if (!core_timeNext()) { passOk = false; break; }
			const uint64_t idx = e * 4;
			const int64_t expId = baseN + (int64_t)idx;
			const ChartNote& out = store.tc.out;
			const double p = fvc8::spamJackPos(jackBase, JACK_STEP, idx);
			if (store.tc.outId != expId) { passOk = false; break; }
			if (fvc8::dblBits(out.pos) != fvc8::dblBits(p)) { passOk = false; break; }
			if (out.dur != 0.0 || out.idx != JACK_IDX || out.kindLo != JACK_KIND_LO) { passOk = false; break; }
			if (store.tc.skipLo != expId + 1 || store.tc.skipHi != expId + 3) { passOk = false; break; }
			if (store.skipRanges.size() != checkedRanges + 1 || store.skipRanges.back().head != expId
					|| store.skipRanges.back().lo != expId + 1 || store.skipRanges.back().hi != expId + 3) {
				passOk = false; break;
			}
			++checkedRanges;
			++emittedJack;
			skippedJack += 3;
		}
	}
	if (passOk && core_timeNext()) passOk = false;
	CHECK(passOk);
	emittedTotal = emittedOrig + emittedJack;
	skippedTotal = skippedOrig + skippedJack;
	CHECK(emittedOrig == (uint64_t)ref.size());
	CHECK(emittedJack == JACK_EMITTED);
	CHECK(skippedJack == JACK_N - JACK_EMITTED);
	CHECK(emittedOrig + skippedOrig == (uint64_t)baseN);
	CHECK(emittedTotal + skippedTotal == (uint64_t)totalN);
	CHECK(store.skipRanges.size() == origRangeCount + JACK_EMITTED);
	CHECK(checkedRanges == store.skipRanges.size());
	std::printf("[core] whole song: emitted=%llu skipped=%llu total=%lld (match=%s) skipRanges=%zu\n",
		(unsigned long long)emittedTotal, (unsigned long long)skippedTotal, (long long)totalN,
		(emittedTotal + skippedTotal == (uint64_t)totalN) ? "yes" : "no", store.skipRanges.size());
	std::printf("[core] base notes: emitted=%llu skipped=%llu total=%lld (match=%s)\n",
		(unsigned long long)emittedOrig, (unsigned long long)skippedOrig, (long long)baseN,
		(emittedOrig + skippedOrig == (uint64_t)baseN) ? "yes" : "no");
	std::printf("[core] jack notes: emitted=%llu skipped=%llu total=%llu (match=%s)\n",
		(unsigned long long)emittedJack, (unsigned long long)skippedJack, (unsigned long long)JACK_N,
		(emittedJack + skippedJack == JACK_N) ? "yes" : "no");

	// Sampled 60 fps windows over the jack (window [t - 0.3, t + 1.3] s).
	uint64_t winFrames = 0, winEmitted = 0, winSkipped = 0, winNotes = 0, winMismatch = 0, winCoverageBad = 0;
	std::vector<double> sampleTs;
	const double tMin = jackBase + 0.3;
	const double tEnd = jackLast + 0.2;
	const int sampleCount = 32;
	for (int i = 0; i < sampleCount; ++i)
		sampleTs.push_back(tMin + (tEnd - tMin) * (double)i / (double)(sampleCount - 1));
	sampleTs.push_back(jackLast + 1.0); // empty window past the end
	for (double t : sampleTs) {
		const double from = t - 0.3;
		const double to = t + 1.3;
		const uint64_t firstK = firstJackAtOrAfter(from, jackBase);
		const uint64_t endK = firstJackAtOrAfter(to, jackBase);
		const int64_t fId = baseN + (int64_t)firstK;
		const int64_t eId = baseN + (int64_t)endK;
		const uint64_t windowNotes = endK - firstK;
		const int64_t prep = core_timePrepare(from, to, SKIP_GAP);
		const int expectedPrep = (windowNotes > 0) ? 1 : 0;
		if (prep != expectedPrep) ++winMismatch;
		uint64_t emittedWin = 0, skippedWin = 0;
		bool ok = true;
		for (uint64_t kk = firstK; kk < JACK_N && fvc8::spamJackPos(jackBase, JACK_STEP, kk) < to; kk += 4) {
			if (!core_timeNext()) { ok = false; break; }
			const int64_t gotId = core_timeId();
			const double gotPos = core_timePos();
			const int64_t gotLo = core_timeSkipLo();
			const int64_t gotHi = core_timeSkipHi();
			const double expPos = fvc8::spamJackPos(jackBase, JACK_STEP, kk);
			if (gotId != baseN + (int64_t)kk || fvc8::dblBits(gotPos) != fvc8::dblBits(expPos)) ok = false;
			int64_t expLo = -1, expHi = -1;
			if (kk + 1 < JACK_N) {
				expLo = baseN + (int64_t)kk + 1;
				expHi = (kk + 4 < JACK_N) ? (baseN + (int64_t)kk + 3) : (baseN + (int64_t)JACK_N - 1);
			}
			if (gotLo != expLo || gotHi != expHi) ok = false;
			if (ok && gotLo >= 0) {
				const int64_t lo = std::max<int64_t>(gotLo, fId);
				const int64_t hi = std::min<int64_t>(gotHi, eId - 1);
				if (hi >= lo) skippedWin += (uint64_t)(hi - lo + 1);
			}
			++emittedWin;
		}
		if (ok && core_timeNext()) ok = false;
		if (!ok) ++winMismatch;
		if (emittedWin + skippedWin != windowNotes) ++winCoverageBad;
		winEmitted += emittedWin;
		winSkipped += skippedWin;
		winNotes += windowNotes;
		++winFrames;
	}
	// Base-only and base-to-jack join windows, verified against a small
	// materialized reference that includes 10 ms of lookahead for landings.
	uint64_t matFrames = 0, matMismatch = 0, matCoverageBad = 0;
	const double matTs[] = { 200.0, 308.8, 309.3 };
	for (double t : matTs) {
		const double from = t - 0.3;
		const double to = t + 1.3;
		const double lookTo = to + 0.01;
		std::vector<fvc8::Note> matNotes;
		std::vector<int64_t> matIds;
		const size_t bStart = (size_t)(std::lower_bound(base.begin(), base.end(), from,
			[](const fvc8::Note& a, double v) { return a.pos < v; }) - base.begin());
		for (size_t bi = bStart; bi < base.size() && base[bi].pos < lookTo; ++bi) {
			matNotes.push_back(base[bi]);
			matIds.push_back((int64_t)bi);
		}
		const uint64_t kStart = firstJackAtOrAfter(from, jackBase);
		const uint64_t kEnd = firstJackAtOrAfter(lookTo, jackBase);
		for (uint64_t kk = kStart; kk < kEnd; ++kk) {
			matNotes.push_back(mk(fvc8::spamJackPos(jackBase, JACK_STEP, kk), 0.0, JACK_IDX, JACK_TYPE, JACK_LANE));
			matIds.push_back(baseN + (int64_t)kk);
		}
		bool ok = true;
		for (size_t i = 1; i < matNotes.size(); ++i)
			if (matNotes[i].pos < matNotes[i - 1].pos) ok = false;
		const uint64_t windowNotesMat = (uint64_t)(std::lower_bound(matNotes.begin(), matNotes.end(), to,
			[](const fvc8::Note& a, double v) { return a.pos < v; }) - matNotes.begin());
		std::vector<RefStep> refWin;
		refSkipRun(matNotes, from, to, SKIP_GAP, refWin);
		const int64_t prep = core_timePrepare(from, to, SKIP_GAP);
		if (prep != ((windowNotesMat > 0) ? 1 : 0)) ok = false;
		uint64_t emittedWin = 0, skippedWin = 0;
		for (const RefStep& r : refWin) {
			if (!core_timeNext()) { ok = false; break; }
			const int64_t gotId = core_timeId();
			const double gotPos = core_timePos();
			const int64_t gotLo = core_timeSkipLo();
			const int64_t gotHi = core_timeSkipHi();
			const int64_t expId = matIds[(size_t)r.id];
			int64_t expLo = -1, expHi = -1;
			if (r.skipLo >= 0) {
				expLo = matIds[(size_t)r.skipLo];
				if ((size_t)r.skipHi + 1 >= matNotes.size()) { ok = false; break; }
				expHi = matIds[(size_t)r.skipHi];
			}
			if (gotId != expId || fvc8::dblBits(gotPos) != fvc8::dblBits(matNotes[(size_t)r.id].pos)
					|| gotLo != expLo || gotHi != expHi) ok = false;
			if (ok && gotLo >= 0) {
				const int64_t fId = matIds.front();
				const int64_t eId = matIds[(size_t)windowNotesMat - 1] + 1;
				const int64_t lo = std::max<int64_t>(gotLo, fId);
				const int64_t hi = std::min<int64_t>(gotHi, eId - 1);
				if (hi >= lo) skippedWin += (uint64_t)(hi - lo + 1);
			}
			++emittedWin;
		}
		if (ok && core_timeNext()) ok = false;
		if (!ok) { ++matMismatch; ++winMismatch; }
		if (emittedWin + skippedWin != windowNotesMat) { ++matCoverageBad; ++winCoverageBad; }
		winEmitted += emittedWin;
		winSkipped += skippedWin;
		winNotes += windowNotesMat;
		++winFrames;
		++matFrames;
	}
	CHECK(winMismatch == 0);
	CHECK(winCoverageBad == 0);
	CHECK(matMismatch == 0);
	CHECK(matCoverageBad == 0);
	CHECK(winEmitted + winSkipped == winNotes);
	std::printf("[60fps] sampled frames=%llu window=[t-0.3,t+1.3]s emittedEvents=%llu skippedEventsInWindow=%llu windowNoteVisits=%llu (match=%s) mismatches=%llu coverageBad=%llu\n",
		(unsigned long long)winFrames, (unsigned long long)winEmitted,
		(unsigned long long)winSkipped, (unsigned long long)winNotes,
		(winEmitted + winSkipped == winNotes) ? "yes" : "no",
		(unsigned long long)winMismatch, (unsigned long long)winCoverageBad);
	std::printf("[60fps] base/join materialized windows=%llu mismatches=%llu coverageBad=%llu\n",
		(unsigned long long)matFrames, (unsigned long long)matMismatch, (unsigned long long)matCoverageBad);

	// Timings with the core wrappers (same loop shape as simulate_spam_jack).
	uint64_t sink = 0;
	auto timeOne = [&](double gap, bool readAllFields, uint64_t expectedEmits) -> double {
		const auto t0 = std::chrono::steady_clock::now();
		core_timePrepare(0.0, toSec, gap);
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
		CHECK(n == expectedEmits);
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
				skipTimes.push_back(timeOne(SKIP_GAP, readAllFields, emittedTotal));
				noSkipTimes.push_back(timeOne(0.0, readAllFields, (uint64_t)totalN));
			} else {
				noSkipTimes.push_back(timeOne(0.0, readAllFields, (uint64_t)totalN));
				skipTimes.push_back(timeOne(SKIP_GAP, readAllFields, emittedTotal));
			}
		}
		skipMed = medianOf(skipTimes);
		noSkipMed = medianOf(noSkipTimes);
	};
	double skipIterUs = 0.0, noSkipIterUs = 0.0, skipFullUs = 0.0, noSkipFullUs = 0.0;
	std::printf("[time] measuring iterator only (%d interleaved pairs)...\n", iterPairs);
	measurePair(false, iterPairs, skipIterUs, noSkipIterUs);
	std::printf("[time] measuring full field-read (%d interleaved pairs)...\n", fullPairs);
	measurePair(true, fullPairs, skipFullUs, noSkipFullUs);
	std::printf("[time] iterator only (median of %d interleaved pairs): with 0.05 ms skip %.1f us/pass (%llu emits); without skip %.1f us/pass (%llu emits); %.2fx\n",
		iterPairs, skipIterUs, (unsigned long long)emittedTotal, noSkipIterUs,
		(unsigned long long)totalN, skipIterUs > 0.0 ? noSkipIterUs / skipIterUs : 0.0);
	std::printf("[time] full field-read note loop (median of %d interleaved pairs): with 0.05 ms skip %.1f us/pass; without skip %.1f us/pass; %.2fx\n",
		fullPairs, skipFullUs, noSkipFullUs, skipFullUs > 0.0 ? noSkipFullUs / skipFullUs : 0.0);
	std::printf("[time] emitted iterations: skip=%llu, no-skip=%llu (%.2fx fewer with skip); checksum=%llu\n",
		(unsigned long long)emittedTotal, (unsigned long long)totalN,
		(double)totalN / (double)emittedTotal, (unsigned long long)sink);
	CHECK(skipIterUs > 0.0 && noSkipIterUs > 0.0 && skipFullUs > 0.0 && noSkipFullUs > 0.0);
	CHECK(skipIterUs < noSkipIterUs);
	CHECK(skipFullUs < noSkipFullUs);

	gReader = nullptr;
	return gFailures == 0;
}

int main(int argc, char** argv) {
	std::string chartArg = "../bin/windows/bin/assets/songs/termination/chart.json";
	bool doFormat = false, doCore = false, fullDecode = true;
	int iterPairs = 3, fullPairs = 2;
	for (int a = 1; a < argc; ++a) {
		const std::string arg(argv[a]);
		if (arg == "--format") doFormat = true;
		else if (arg == "--core") doCore = true;
		else if (arg == "--no-full-decode") fullDecode = false;
		else if (arg == "--iter-pairs" && a + 1 < argc) iterPairs = std::atoi(argv[++a]);
		else if (arg == "--full-pairs" && a + 1 < argc) fullPairs = std::atoi(argv[++a]);
		else chartArg = arg;
	}
	if (!doFormat && !doCore) { doCore = true; doFormat = true; }
	const std::filesystem::path chartPath(chartArg);
	std::error_code ec;
	if (!std::filesystem::exists(chartPath, ec)) {
		std::printf("FAIL: chart not found: %s\n", chartPath.string().c_str());
		return 1;
	}
	bool ok = true;
	try {
		if (doFormat) {
			if (!runFormatMode(chartPath, fullDecode)) ok = false;
		}
		if (doCore && ok) {
			if (!runCoreMode(chartPath, iterPairs, fullPairs)) ok = false;
		}
	} catch (const std::exception& ex) {
		std::printf("FAIL: exception: %s\n", ex.what());
		ok = false;
	}
	std::printf("simulate_spam_jack_250m: %d checks, %d failures\n", gChecks, gFailures);
	return (ok && gFailures == 0) ? 0 : 1;
}
