#define _CRT_SECURE_NO_WARNINGS
#define CHART_FILE_TEST
#define CHART_FILE_NO_TRANSPILER
#include "../src/underlying/data/chart/chart_file_core.cpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <utility>
#include <vector>

static int gChecks = 0;
static int gFailures = 0;
#define CHECK(cond) do { ++gChecks; if (!(cond)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++gFailures; } } while (0)

static fvc8::Note mk(double pos, double dur, uint32_t idx, uint32_t type, uint32_t lane) {
	fvc8::Note n;
	n.pos = pos; n.dur = dur; n.idx = idx; n.setKind(type, lane);
	return n;
}
static uint64_t kindOf(const fvc8::Note& n) {
	return ((uint64_t)n.idx << 32) | (uint64_t)n.kindLo;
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

struct PassStats {
	uint64_t emitted = 0;
	uint64_t skippedInWindow = 0;
	uint64_t skipRanges = 0;
	uint64_t trackEmitted = 0;
	uint64_t trackSkippedInWindow = 0;
	uint64_t windowNotes = 0;
};

int main() {
	const uint64_t N = 10000000ull;
	const double step = std::ldexp(1.0, -16); // 0.0000152587890625 s
	const double gap = 0.00005;               // 0.05 ms
	const double basePos = 4.0;
	const double trackDur = 0.25;
	const uint32_t trackIdx = 3, trackType = 2, trackLane = 1;
	const uint32_t trackKindLo = (trackType << 8) | trackLane;
	const double lastPos = fvc8::spamTrackPos(basePos, step, N - 1);

	std::vector<fvc8::Note> regular;
	regular.push_back(mk(0.25, 0.0, 0, 0, 0));
	regular.push_back(mk(0.75, 0.5, 1, 1, 2));
	regular.push_back(mk(1.25, 0.0, 2, 0, 1));
	regular.push_back(mk(1.75, 0.25, 0, 2, 0));
	regular.push_back(mk(lastPos + 0.5, 0.0, 1, 0, 0));
	regular.push_back(mk(lastPos + 1.0, 0.5, 2, 1, 2));
	regular.push_back(mk(lastPos + 1.5, 0.0, 0, 2, 1));
	regular.push_back(mk(lastPos + 2.0, 0.25, 1, 0, 2));
	const size_t Rpre = 4;
	const size_t Rpost = 4;
	const int64_t totalNotes = (int64_t)(Rpre + N + Rpost);
	const int64_t trackFirstId = (int64_t)Rpre;
	const int64_t trackEndId = trackFirstId + (int64_t)N;

	fvc8::SpamTrack track;
	track.basePos = basePos; track.step = step; track.dur = trackDur;
	track.count = N; track.idx = trackIdx; track.kindLo = trackKindLo;
	CHECK(fvc8::spamTrackValid(track, true));
	CHECK(fvc8::spamTrackLastPos(track) == lastPos);

	// ---------------------------------------------------------------
	// 1. Encode 10,000,000 notes as exactly one marker in a tiny file.
	// ---------------------------------------------------------------
	std::vector<uint8_t> file;
	CHECK(fvc8::encodeFileWithTracks(regular, std::vector<fvc8::SpamTrack>{ track }, file));
	CHECK(file.size() < 2048u);
	uint32_t sc = 0;
	fvc8::U128 tn;
	CHECK(fvc8::parseFile(file.data(), file.size(), sc, tn));
	CHECK(sc == 3u); // regular before, one spam shard, regular after
	CHECK(tn == fvc8::U128((uint64_t)totalNotes));
	uint32_t spamShards = 0, spamTracks = 0, spamMarkers = 0;
	uint64_t spamNotes = 0, dirNotes = 0, spamPayloadBytes = 0;
	bool containerOk = true;
	double prevLast = -1.0;
	bool havePrev = false;
	for (uint32_t s = 0; s < sc; ++s) {
		fvc8::DirEntry e;
		fvc8::ShardStats st;
		CHECK(fvc8::dirEntryAt(file.data(), file.size(), s, e));
		CHECK(fvc8::parseShardHeader(file.data() + e.payloadOffset, (size_t)e.payloadBytes, st));
		CHECK(e.noteCount == fvc8::U128((uint64_t)st.noteCount));
		if (havePrev && e.firstPos < prevLast) containerOk = false;
		prevLast = e.lastPos; havePrev = true;
		dirNotes += e.noteCount.lo;
		if (st.spamShard) {
			++spamShards;
			spamTracks += st.spamTrackCount;
			spamNotes += st.spamTrackNotes;
			spamPayloadBytes += e.payloadBytes;
			if (e.payloadBytes != 120ull) containerOk = false;
			if (st.spamTrackCount != 1u || st.elemCount != 10u || st.incrementCount != 0u) containerOk = false;
			const uint8_t* p = file.data() + e.payloadOffset;
			for (uint32_t i = 0; i < st.elemCount; ++i)
				if (fvc8::getU64(p + fvc8::kShardHeaderBytes + (size_t)i * 8u) == fvc8::kSpamTrackMarker) ++spamMarkers;
		}
	}
	CHECK(containerOk);
	CHECK(dirNotes == (uint64_t)totalNotes);
	CHECK(spamShards == 1u);
	CHECK(spamTracks == 1u);
	CHECK(spamMarkers == 1u);
	CHECK(spamNotes == N);
	CHECK(spamPayloadBytes == 120ull);
	std::vector<fvc8::Note> compactNotes;
	std::vector<fvc8::SpamTrack> compactTracks;
	CHECK(fvc8::decodeFileCompact(file.data(), file.size(), compactNotes, compactTracks));
	CHECK(compactNotes.size() == regular.size());
	CHECK(compactTracks.size() == 1u);
	if (compactTracks.size() == 1u) CHECK(compactTracks[0].count == N);
	std::printf("[encode] 10,000,000-note track: shards=%u spamShards=%u spamMarkers=%u spamPayload=%llu bytes totalFile=%zu bytes (expanded note structs would be %llu bytes)\n",
		sc, spamShards, spamMarkers, (unsigned long long)spamPayloadBytes, file.size(),
		(unsigned long long)(N * sizeof(fvc8::Note)));

	// ---------------------------------------------------------------
	// 2. Auto-detect + full decode exactness on a 200,000-note run.
	// ---------------------------------------------------------------
	{
		const uint64_t M = 200000ull;
		std::vector<fvc8::Note> all = regular;
		for (uint64_t i = 0; i < M; ++i)
			all.push_back(mk(fvc8::spamTrackPos(basePos, step, i), trackDur, trackIdx, trackType, trackLane));
		std::vector<uint8_t> f;
		CHECK(fvc8::encodeFile(all, f));
		uint32_t scc = 0; fvc8::U128 tnn;
		CHECK(fvc8::parseFile(f.data(), f.size(), scc, tnn));
		CHECK(tnn == fvc8::U128((uint64_t)all.size()));
		uint32_t autoMarkers = 0, autoSpamShards = 0;
		for (uint32_t s = 0; s < scc; ++s) {
			fvc8::DirEntry e; fvc8::ShardStats st;
			CHECK(fvc8::dirEntryAt(f.data(), f.size(), s, e));
			CHECK(fvc8::parseShardHeader(f.data() + e.payloadOffset, (size_t)e.payloadBytes, st));
			if (st.spamShard) {
				++autoSpamShards;
				const uint8_t* p = f.data() + e.payloadOffset;
				for (uint32_t i = 0; i < st.elemCount; ++i)
					if (fvc8::getU64(p + fvc8::kShardHeaderBytes + (size_t)i * 8u) == fvc8::kSpamTrackMarker) ++autoMarkers;
			}
		}
		CHECK(autoSpamShards == 1u && autoMarkers == 1u);
		std::vector<fvc8::Note> full;
		CHECK(fvc8::decodeFile(f.data(), f.size(), full));
		CHECK(full.size() == all.size());
		std::vector<fvc8::Note> got = sortedForCompare(full);
		std::vector<fvc8::Note> want = sortedForCompare(all);
		bool exact = got.size() == want.size();
		for (size_t i = 0; exact && i < got.size(); ++i)
			if (!noteBitsEq(got[i], want[i])) exact = false;
		CHECK(exact);
		std::printf("[codec] auto-detect 200,000-note run: one spam marker, full decode exact=%s notes=%zu file=%zu bytes\n",
			exact ? "yes" : "no", full.size(), f.size());
	}

	// ---------------------------------------------------------------
	// 3. Load the 10M marker file through the real core store.
	// ---------------------------------------------------------------
	std::error_code ec;
	const std::filesystem::path tempDir = std::filesystem::temp_directory_path(ec);
	const std::filesystem::path fvcPath = tempDir / "fvc_spam_sim_10m.fvc";
	const std::filesystem::path editPath = tempDir / "fvc_spam_sim_edit.fvc";
	auto cleanup = [&]() {
		core_destroyChart();
		std::error_code rmec;
		std::filesystem::remove(fvcPath, rmec);
		std::filesystem::remove(editPath, rmec);
	};
	{
		std::ofstream out(fvcPath, std::ios::binary | std::ios::trunc);
		out.write(reinterpret_cast<const char*>(file.data()), (std::streamsize)file.size());
		if (!out) {
			std::printf("FAIL: cannot write %s\n", fvcPath.string().c_str());
			return 1;
		}
	}
	core_loadChart(fvcPath.string().c_str());
	CHECK(core_getLength() == totalNotes);
	ShardedNoteStore* store = core_testStore();
	CHECK(store != nullptr);
	if (store) {
		uint32_t spamUnits = 0;
		uint64_t storedRegularNotes = 0, storedSpamNotes = 0;
		std::vector<size_t> unitSizes;
		for (const auto& u : store->units) {
			if (u.spam) {
				++spamUnits;
				CHECK(u.notes.empty());
				CHECK(u.notes.capacity() == 0u);
				storedSpamNotes += u.noteCount;
				CHECK(u.noteCount == N);
				CHECK(u.spamTracks[0].count == N);
			} else {
				storedRegularNotes += u.notes.size();
				unitSizes.push_back(u.notes.size());
			}
		}
		CHECK(spamUnits == 1u);
		CHECK(storedSpamNotes == N);
		CHECK(storedRegularNotes == regular.size());
		CHECK(!unitSizes.empty());
		std::printf("[core] loaded notes=%lld units=%zu spamUnits=%u spamUnitNotesVectorSize=0 spamUnitNotesCapacity=0 storedRegularNoteStructs=%llu\n",
			(long long)core_getLength(), store->shardCount(), spamUnits,
			(unsigned long long)storedRegularNotes);
	}

	// Spot check synthesized fields and bounds without materializing the track.
	{
		auto checkFields = [&](int64_t id, const fvc8::Note& want) {
			double p = 0.0, d = 0.0; uint64_t k = 0;
			CHECK(core_getNoteFields(id, p, d, k));
			CHECK(fvc8::dblBits(p) == fvc8::dblBits(want.pos));
			CHECK(fvc8::dblBits(d) == fvc8::dblBits(want.dur));
			CHECK(k == kindOf(want));
		};
		for (size_t i = 0; i < Rpre; ++i)
			checkFields((int64_t)i, regular[i]);
		for (uint64_t local : { 0ull, 1ull, N / 2, N - 1 }) {
			fvc8::Note w = mk(fvc8::spamTrackPos(basePos, step, local), trackDur, trackIdx, trackType, trackLane);
			checkFields(trackFirstId + (int64_t)local, w);
		}
		for (size_t i = 0; i < Rpost; ++i)
			checkFields(trackEndId + (int64_t)i, regular[Rpre + i]);
		const double midPos = fvc8::spamTrackPos(basePos, step, N / 2);
		CHECK(core_lowerBoundPos(midPos) == trackFirstId + (int64_t)(N / 2));
		CHECK(core_upperBoundPos(basePos) == trackFirstId + 1);
		CHECK(core_upperBoundPos(lastPos) == trackEndId);
		CHECK(core_lowerBoundPos(lastPos + 0.25) == trackEndId);
	}

	// Helpers for reference positions over the logical 10,000,008-note chart.
	fvc8::Note regularAll[8];
	for (size_t i = 0; i < Rpre; ++i) regularAll[i] = regular[i];
	for (size_t i = 0; i < Rpost; ++i) regularAll[Rpre + i] = regular[Rpre + i];
	auto noteAtLogicalId = [&](int64_t id) -> fvc8::Note {
		if (id < trackFirstId) return regularAll[(size_t)id];
		if (id < trackEndId) {
			const uint64_t local = (uint64_t)(id - trackFirstId);
			return mk(fvc8::spamTrackPos(basePos, step, local), trackDur, trackIdx, trackType, trackLane);
		}
		return regularAll[Rpre + (size_t)(id - trackEndId)];
	};
	auto posAtLogicalId = [&](int64_t id) -> double {
		if (id < trackFirstId) return regularAll[(size_t)id].pos;
		if (id < trackEndId) return fvc8::spamTrackPos(basePos, step, (uint64_t)(id - trackFirstId));
		return regularAll[Rpre + (size_t)(id - trackEndId)].pos;
	};
	auto lowerBoundLogicalId = [&](double target) -> int64_t {
		int64_t lo = 0, hi = totalNotes;
		while (lo < hi) {
			const int64_t mid = lo + (hi - lo) / 2;
			if (posAtLogicalId(mid) < target) lo = mid + 1; else hi = mid;
		}
		return lo;
	};

	// Runs one core stream window and compares every emitted step with the
	// reference skip rule on the logical chart. No 10M note vector exists.
	auto runWindow = [&](double from, double to, double skipGap, const char* label, PassStats& stats) -> bool {
		stats = PassStats();
		const int64_t firstId = lowerBoundLogicalId(from);
		const int64_t endId = lowerBoundLogicalId(to);
		stats.windowNotes = (uint64_t)(endId - firstId);
		int64_t refId = firstId;
		int64_t refNext = firstId;
		int64_t refSkipLo = -1, refSkipHi = -1;
		auto advanceRef = [&]() -> bool {
			if (refId >= endId) return false;
			const double p = posAtLogicalId(refId);
			refSkipLo = -1; refSkipHi = -1;
			int64_t next = refId + 1;
			if (skipGap > 0.0 && next < totalNotes) {
				const double np = posAtLogicalId(next);
				if (np > p && (np - p) < skipGap) {
					int64_t lo = next, hi = totalNotes;
					while (lo < hi) {
						const int64_t mid = lo + (hi - lo) / 2;
						if ((posAtLogicalId(mid) - p) < skipGap) lo = mid + 1; else hi = mid;
					}
					const int64_t land = lo;
					const int64_t hiSkip = (land < totalNotes) ? land - 1 : totalNotes - 1;
					if (hiSkip >= next) { refSkipLo = next; refSkipHi = hiSkip; }
					next = land;
				}
			}
			refNext = next;
			return true;
		};
		bool haveRef = advanceRef();
		bool ok = true;
		if (core_timePrepare(from, to, skipGap) == 0) {
			if (haveRef) {
				std::printf("FAIL %s: reference has %lld notes but core emitted none\n", label, (long long)(endId - firstId));
				return false;
			}
			return true;
		}
		while (core_timeNext()) {
			const int64_t id = core_timeId();
			const double pos = core_timePos();
			const double dur = core_timeDur();
			const uint64_t kind = (uint64_t)core_timeKind();
			const int64_t slo = core_timeSkipLo();
			const int64_t shi = core_timeSkipHi();
			if (!haveRef) {
				std::printf("FAIL %s: core emitted extra id=%lld\n", label, (long long)id);
				ok = false;
				break;
			}
			const fvc8::Note want = noteAtLogicalId(refId);
			if (id != refId || slo != refSkipLo || shi != refSkipHi
					|| fvc8::dblBits(pos) != fvc8::dblBits(want.pos)
					|| fvc8::dblBits(dur) != fvc8::dblBits(want.dur)
					|| kind != kindOf(want)) {
				if (ok) {
					std::printf("FAIL %s: refId=%lld got id=%lld skip=[%lld..%lld] posBits=%llx want posBits=%llx skip=[%lld..%lld]\n",
						label, (long long)refId, (long long)id, (long long)slo, (long long)shi,
						(unsigned long long)fvc8::dblBits(pos), (unsigned long long)fvc8::dblBits(want.pos),
						(long long)refSkipLo, (long long)refSkipHi);
				}
				ok = false;
				break;
			}
			++stats.emitted;
			if (id >= trackFirstId && id < trackEndId) ++stats.trackEmitted;
			if (slo >= 0) {
				++stats.skipRanges;
				int64_t lo = slo > firstId ? slo : firstId;
				int64_t hi = shi < endId - 1 ? shi : endId - 1;
				if (hi >= lo) {
					stats.skippedInWindow += (uint64_t)(hi - lo + 1);
					const int64_t tlo = lo > trackFirstId ? lo : trackFirstId;
					const int64_t thi = hi < trackEndId - 1 ? hi : trackEndId - 1;
					if (thi >= tlo) stats.trackSkippedInWindow += (uint64_t)(thi - tlo + 1);
				}
			}
			refId = refNext;
			haveRef = advanceRef();
		}
		if (haveRef) {
			std::printf("FAIL %s: core stopped early at refId=%lld (endId=%lld)\n", label, (long long)refId, (long long)endId);
			ok = false;
		}
		if (ok && stats.emitted + stats.skippedInWindow != stats.windowNotes) {
			std::printf("FAIL %s: coverage emitted=%llu skipped=%llu windowNotes=%llu\n", label,
				(unsigned long long)stats.emitted, (unsigned long long)stats.skippedInWindow,
				(unsigned long long)stats.windowNotes);
			ok = false;
		}
		return ok;
	};

	// ---------------------------------------------------------------
	// 4. No-skip pass: every position of all 10M notes is preserved.
	// ---------------------------------------------------------------
	{
		const auto t0 = std::chrono::steady_clock::now();
		CHECK(core_timePrepare(0.0, lastPos + 5.0, 0.0) == 1);
		int64_t expectedId = 0;
		bool ok = true;
		uint64_t emitted = 0;
		while (core_timeNext()) {
			const int64_t id = core_timeId();
			const fvc8::Note want = noteAtLogicalId(expectedId);
			if (id != expectedId || core_timeSkipLo() != -1 || core_timeSkipHi() != -1
					|| fvc8::dblBits(core_timePos()) != fvc8::dblBits(want.pos)
					|| fvc8::dblBits(core_timeDur()) != fvc8::dblBits(want.dur)
					|| (uint64_t)core_timeKind() != kindOf(want)) {
				if (ok) std::printf("FAIL no-skip: expectedId=%lld got id=%lld\n", (long long)expectedId, (long long)id);
				ok = false;
				break;
			}
			++emitted;
			++expectedId;
		}
		const auto t1 = std::chrono::steady_clock::now();
		CHECK(ok);
		CHECK(emitted == (uint64_t)totalNotes);
		CHECK(expectedId == totalNotes);
		const double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
		std::printf("[stream] no-skip pass: emitted=%llu/%lld every position bit-exact=%s (%.1f ms)\n",
			(unsigned long long)emitted, (long long)totalNotes, ok ? "yes" : "no", ms);
	}

	// ---------------------------------------------------------------
	// 5. Whole-song skip stream in 1-second windows (0.05 ms gap).
	//    This matches real windowed streaming and keeps skip-range
	//    bookkeeping small while covering all 10,000,008 notes.
	// ---------------------------------------------------------------
	{
		const auto t0 = std::chrono::steady_clock::now();
		PassStats total;
		bool ok = true;
		const int maxWin = (int)std::floor(lastPos + 3.0);
		uint64_t framesWithTrack = 0;
		for (int w = 0; w <= maxWin; ++w) {
			PassStats ws;
			if (!runWindow((double)w, (double)(w + 1), gap, "skip-window", ws)) {
				ok = false;
				break;
			}
			if (ws.trackEmitted > 0) ++framesWithTrack;
			total.emitted += ws.emitted;
			total.skippedInWindow += ws.skippedInWindow;
			total.skipRanges += ws.skipRanges;
			total.trackEmitted += ws.trackEmitted;
			total.trackSkippedInWindow += ws.trackSkippedInWindow;
			total.windowNotes += ws.windowNotes;
		}
		const auto t1 = std::chrono::steady_clock::now();
		const double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
		CHECK(ok);
		CHECK(total.windowNotes == (uint64_t)totalNotes);
		CHECK(total.emitted + total.skippedInWindow == (uint64_t)totalNotes);
		CHECK(total.trackEmitted == 2500000ull);
		CHECK(total.trackSkippedInWindow == 7500000ull);
		CHECK(total.trackEmitted + total.trackSkippedInWindow == N);
		CHECK(total.emitted == 2500000ull + 8ull);
		CHECK(total.skippedInWindow == 7500000ull);
		std::printf("[stream] skip pass (%.6f s gap, 1-second windows): emitted=%llu skipped=%llu total=%llu (match=%s) skipRanges=%llu trackEmitted=%llu trackSkipped=%llu windowsWithTrack=%llu (%.1f ms)\n",
			gap, (unsigned long long)total.emitted, (unsigned long long)total.skippedInWindow,
			(unsigned long long)(total.emitted + total.skippedInWindow),
			(total.emitted + total.skippedInWindow == (uint64_t)totalNotes) ? "yes" : "no",
			(unsigned long long)total.skipRanges, (unsigned long long)total.trackEmitted,
			(unsigned long long)total.trackSkippedInWindow, (unsigned long long)framesWithTrack, ms);
	}

	// ---------------------------------------------------------------
	// 5b. Whole-span skip pass: one timePrepare over the entire 10M
	//     track uses a ~1.25 MB skipped-follower bitset, not 60 MB of
	//     range records and not 240 MB of note structs.
	// ---------------------------------------------------------------
	{
		const auto t0 = std::chrono::steady_clock::now();
		CHECK(core_timePrepare(0.0, lastPos + 5.0, gap) == 1);
		uint64_t emitted = 0, skipped = 0, trackEmitted = 0, trackSkipped = 0;
		bool ok = true;
		while (core_timeNext()) {
			const int64_t id = core_timeId();
			if (id >= trackFirstId && id < trackEndId) ++trackEmitted;
			++emitted;
			if (core_timeSkipLo() >= 0) {
				const int64_t lo = core_timeSkipLo(), hi = core_timeSkipHi();
				if (hi < lo) ok = false;
				else {
					skipped += (uint64_t)(hi - lo + 1);
					const int64_t tlo = lo > trackFirstId ? lo : trackFirstId;
					const int64_t thi = hi < trackEndId - 1 ? hi : trackEndId - 1;
					if (thi >= tlo) trackSkipped += (uint64_t)(thi - tlo + 1);
				}
			}
		}
		const auto t1 = std::chrono::steady_clock::now();
		const double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
		const size_t skipBytes = core_testStore() ? core_testStore()->debugSkipBitBytes() : (size_t)-1;
		CHECK(ok);
		CHECK(emitted == 2500000ull + 8ull);
		CHECK(trackEmitted == 2500000ull);
		CHECK(skipped == 7500000ull);
		CHECK(trackSkipped == 7500000ull);
		CHECK(skipBytes > 0u);
		if (auto* st = core_testStore()) {
			CHECK(st->emittedIds.size() == (size_t)(2500000ull + 8ull));
		}
		std::printf("[stream] whole-span skip pass: emitted=%llu trackEmitted=%llu skipped=%llu trackSkipped=%llu memory=emittedIds %zu bytes (%.2f MB) (%.1f ms)\n",
			(unsigned long long)emitted, (unsigned long long)trackEmitted,
			(unsigned long long)skipped, (unsigned long long)trackSkipped,
			skipBytes, (double)skipBytes / (1024.0 * 1024.0), ms);
	}

	// ---------------------------------------------------------------
	// 6. 60 fps note simulation: window [t - 0.3, t + 1.3] seconds.
	//    Dense frames span the song->track transition, the middle of
	//    the 10M track and its end into the following regular notes.
	// ---------------------------------------------------------------
	{
		uint64_t frames = 0, emittedEvents = 0, skippedEvents = 0, windowNotes = 0;
		uint64_t trackEmitted = 0, trackSkipped = 0, skipRanges = 0;
		bool ok = true;
		auto frame = [&](double t) {
			const double from = t - 0.3;
			const double to = t + 1.3;
			PassStats ws;
			if (!runWindow(from, to, gap, "60fps", ws)) { ok = false; return false; }
			++frames;
			emittedEvents += ws.emitted;
			skippedEvents += ws.skippedInWindow;
			windowNotes += ws.windowNotes;
			trackEmitted += ws.trackEmitted;
			trackSkipped += ws.trackSkippedInWindow;
			skipRanges += ws.skipRanges;
			return true;
		};
		for (int f = 0; ok && f <= 90; ++f) frame(3.5 + (double)f / 60.0);
		const double midPos = fvc8::spamTrackPos(basePos, step, N / 2);
		for (int f = 0; ok && f <= 15; ++f) frame(midPos - 0.25 + (double)f / 60.0);
		for (int f = 0; ok && f <= 30; ++f) frame(lastPos - 0.5 + (double)f / 60.0);
		CHECK(ok);
		CHECK(frames > 0);
		CHECK(trackEmitted > 0 && trackSkipped > 0);
		CHECK(emittedEvents + skippedEvents == windowNotes);
		std::printf("[60fps] frames=%llu window=[t-0.3,t+1.3]s emittedEvents=%llu skippedEventsInWindow=%llu windowNoteVisits=%llu (coverage match=%s) skipRanges=%llu trackEmitted=%llu trackSkipped=%llu\n",
			(unsigned long long)frames, (unsigned long long)emittedEvents,
			(unsigned long long)skippedEvents, (unsigned long long)windowNotes,
			(emittedEvents + skippedEvents == windowNotes) ? "yes" : "no",
			(unsigned long long)skipRanges, (unsigned long long)trackEmitted,
			(unsigned long long)trackSkipped);
	}

	// ---------------------------------------------------------------
	// 7. Skip range bookkeeping and skip followers.
	// ---------------------------------------------------------------
	{
		CHECK(core_timePrepare(basePos, basePos + 1.0, gap) == 1);
		int64_t firstHead = -1;
		int64_t firstSkipLo = -1, firstSkipHi = -1;
		int64_t emittedInFirstSecond = 0;
		int firstSkipGroups = -1;
		int firstGroupLane = -1, firstGroupIndex = -1, firstGroupType = -1;
		int64_t firstGroupNotes = -1;
		while (core_timeNext()) {
			if (firstHead < 0) {
				firstHead = core_timeId();
				firstSkipLo = core_timeSkipLo();
				firstSkipHi = core_timeSkipHi();
				firstSkipGroups = core_timeSkipGroupCount();
				if (firstSkipGroups > 0) {
					firstGroupLane = core_timeSkipGroupLane(0);
					firstGroupIndex = core_timeSkipGroupIndex(0);
					firstGroupType = core_timeSkipGroupType(0);
					firstGroupNotes = core_timeSkipGroupNotes(0);
				}
			}
			++emittedInFirstSecond;
		}
		CHECK(firstHead == trackFirstId);
		CHECK(firstSkipLo == trackFirstId + 1);
		CHECK(firstSkipHi == trackFirstId + 3);
		CHECK(emittedInFirstSecond == 16384);
		CHECK(firstSkipGroups == 1);
		CHECK(firstGroupLane == (int)trackLane);
		CHECK(firstGroupIndex == (int)trackIdx);
		CHECK(firstGroupType == (int)trackType);
		CHECK(firstGroupNotes == 3);
		core_clearJudgements();
		auto spamUnit = [&]() -> const ShardedNoteStore::Unit* {
			auto* st = core_testStore();
			if (!st) return nullptr;
			for (const auto& u : st->units)
				if (u.spam) return &u;
			return nullptr;
		};
		const int64_t sampleHeads[] = {
			trackFirstId,
			trackFirstId + 4,
			trackFirstId + 4 * 12345,
			trackFirstId + (int64_t)N - 4
		};
		for (int64_t head : sampleHeads) {
			core_clearJudgements();
			core_setJudgeState(head, 3);
			// Each spam note has its own judgement state; judging one note
			// does not resolve the rest of the marker.
			CHECK(core_getJudgeState(head) == 3);
			if (head > trackFirstId) CHECK(core_getJudgeState(head - 1) == 0);
			if (head + 1 < trackEndId) CHECK(core_getJudgeState(head + 1) == 0);
			CHECK(core_getJudgeState(trackFirstId) == (head == trackFirstId ? 3 : 0));
			CHECK(core_getJudgeState(trackEndId - 1) == (head == trackEndId - 1 ? 3 : 0));
			CHECK(core_getJudgeState(trackEndId) == 0);
			const auto* su = spamUnit();
			CHECK(su != nullptr);
			if (su) {
				CHECK(su->spamBlocks.size() == 1u);
				CHECK(!su->spamBlocks[0].empty());
				CHECK(su->spamBlocks[0][0].lo == (uint64_t)(head - trackFirstId));
				CHECK(su->spamBlocks[0][0].hi == (uint64_t)(head - trackFirstId));
				CHECK(su->spamBlocks[0][0].state == 3);
				CHECK(!su->bitsInit);
				CHECK(su->judge.w.empty());
				CHECK(su->hit.w.empty());
			}
			// Only the 0.05 ms skipped followers of this head resolve with it.
			// The track step is 2^-16 s (15.26 us): followers = 3 notes.
			CHECK(core_resolveSkipFollowers(head, gap, 3) == 3);
			CHECK(core_getJudgeState(head + 1) == 3);
			CHECK(core_getJudgeState(head + 2) == 3);
			CHECK(core_getJudgeState(head + 3) == 3);
			CHECK(core_getJudgeState(head + 4) == 0);
			if (su) {
				CHECK(su->spamBlocks.size() == 1u);
				CHECK(su->spamBlocks[0].size() == 1u);
				CHECK(su->spamBlocks[0][0].lo == (uint64_t)(head - trackFirstId));
				CHECK(su->spamBlocks[0][0].hi == (uint64_t)(head - trackFirstId) + 3ull);
				CHECK(su->spamBlocks[0][0].state == 3);
			}
		}
		CHECK(core_resolveSkipFollowers(0, gap, 1) == 0); // regular notes are 0.5 s apart
		core_clearJudgements();
		CHECK(core_getJudgeState(trackFirstId) == 0);
		CHECK(core_getJudgeState(trackEndId - 1) == 0);
		{
			const auto* su = spamUnit();
			CHECK(su != nullptr);
			if (su) {
				CHECK(su->spamBlocks.size() == 1u && su->spamBlocks[0].empty());
				CHECK(!su->bitsInit);
				CHECK(su->judge.w.empty() && su->hit.w.empty());
			}
		}
		// Only spam markers have a marker tail id; regular notes return -1.
		CHECK(core_spamMarkerEndId(0) == -1);
		CHECK(core_spamMarkerEndId(trackFirstId) == trackEndId - 1);
		CHECK(core_spamMarkerEndId(trackEndId - 1) == trackEndId - 1);
		CHECK(core_spamMarkerEndId(trackEndId) == -1);
		CHECK(core_spamMarkerEndId(-1) == -1);
		// Regular notes keep independent per-note judgements.
		core_setJudgeState(0, 1);
		CHECK(core_getJudgeState(0) == 1);
		CHECK(core_getJudgeState(1) == 0);
		CHECK(core_getJudgeState(trackFirstId) == 0);
		core_setJudgeState(0, 3);
		CHECK(core_getJudgeState(0) == 3);
		CHECK(core_getJudgeState(1) == 0);
		core_clearJudgements();
		CHECK(core_getJudgeState(0) == 0);
		// Per-note ranges over spam stay sparse and do not resolve the marker.
		if (auto* st = core_testStore()) {
			st->setJudgeStateRange(trackFirstId, trackFirstId + 9, 2);
			CHECK(core_getJudgeState(trackFirstId + 5) == 2);
			CHECK(core_getJudgeState(trackFirstId + 9) == 2);
			CHECK(core_getJudgeState(trackFirstId + 10) == 0);
			CHECK(core_getJudgeState(trackFirstId + 777) == 0);
			st->setJudgeStateRange(trackFirstId, trackFirstId + 1, 0);
			CHECK(core_getJudgeState(trackFirstId) == 0);
			CHECK(core_getJudgeState(trackFirstId + 1) == 0);
			CHECK(core_getJudgeState(trackFirstId + 2) == 2);
			CHECK(core_getJudgeState(trackFirstId + 9) == 2);
			st->setJudgeStateRange(trackFirstId + 5, trackFirstId + 7, 3);
			CHECK(core_getJudgeState(trackFirstId + 4) == 2);
			CHECK(core_getJudgeState(trackFirstId + 5) == 3);
			CHECK(core_getJudgeState(trackFirstId + 7) == 3);
			CHECK(core_getJudgeState(trackFirstId + 8) == 2);
			core_clearJudgements();
			CHECK(core_getJudgeState(trackFirstId + 5) == 0);
			CHECK(core_getJudgeState(trackFirstId + 777) == 0);
		}
		// Each emitted 0.05 ms skip-group judgement has a unique 128-bit GUID.
		{
			core_clearJudgements();
			CHECK(core_timePrepare(basePos, basePos + 0.05, gap) == 1);
			std::vector<std::pair<uint64_t, uint64_t>> guids;
			int64_t firstEmittedId = -1;
			while (core_timeNext()) {
				const int64_t id = core_timeId();
				const uint64_t hi = core_timeGuidHi();
				const uint64_t lo = core_timeGuidLo();
				if (firstEmittedId < 0) firstEmittedId = id;
				CHECK(hi == core_noteGuidHi(id));
				CHECK(lo == core_noteGuidLo(id));
				const auto hit = std::find(guids.begin(), guids.end(), std::make_pair(hi, lo));
				CHECK(hit == guids.end());
				if (guids.size() < 64) guids.push_back(std::make_pair(hi, lo));
			}
			CHECK(firstEmittedId == trackFirstId);
			CHECK(guids.size() >= 2u);
			if (guids.size() >= 2u) {
				CHECK(guids[0].first != guids[1].first || guids[0].second != guids[1].second);
			}
			CHECK(core_noteGuidHi(0) != core_noteGuidHi(trackFirstId) || core_noteGuidLo(0) != core_noteGuidLo(trackFirstId));
			core_clearJudgements();
		}
		std::printf("[skip] first window emitted=%lld headId=%lld skipRange=[%lld..%lld] (3 notes); per-note spam judgement is sparse, resolveSkipFollowers returns only the 3 notes in the 50 us gap; each emitted skip-group judgement has a unique 128-bit GUID\n",
			(long long)emittedInFirstSecond, (long long)firstHead, (long long)firstSkipLo, (long long)firstSkipHi);
	}

	// ---------------------------------------------------------------
	// 8. Hit testing ignores skipped followers (findPlayerHitNote).
	// ---------------------------------------------------------------
	{
		const int64_t headA = trackFirstId;
		const double from = posAtLogicalId(headA) - 0.000001;
		const double to = posAtLogicalId(headA + 12) + 0.000001;
		CHECK(core_timePrepare(from, to, gap) == 1);
		// This window emits local 0, 4, 8 and 12; skipped followers are
		// local 1..3, 5..7 and 9..11 in the pass bitset.
		uint64_t emitted = 0;
		while (core_timeNext()) ++emitted;
		CHECK(emitted == 4);
		core_clearJudgements();
		// Repopulate the pass bitset; the whole marker is still unjudged.
		CHECK(core_timePrepare(from, to, gap) == 1);
		while (core_timeNext()) {}
		const int64_t local7 = trackFirstId + 7;
		const double centerMs = posAtLogicalId(local7) * 1000.0;
		int64_t hit = core_findPlayerHitNote((int32_t)trackLane, (int32_t)trackIdx,
			centerMs, 0.02, centerMs - 1.0, centerMs + 1.0, 4);
		CHECK(hit == trackFirstId + 8);
		if (hit != trackFirstId + 8) {
			std::printf("FAIL hit test: got id=%lld expected=%lld\n", (long long)hit, (long long)(trackFirstId + 8));
			++gFailures;
		}
		// Judging that one emitted note only resolves its own 0.05 ms group;
		// the rest of the marker stays unjudged.
		core_setJudgeState(trackFirstId + 8, 1);
		CHECK(core_getJudgeState(trackFirstId + 8) == 1);
		CHECK(core_getJudgeState(trackFirstId) == 0);
		CHECK(core_getJudgeState(trackEndId - 1) == 0);
		CHECK(core_resolveSkipFollowers(trackFirstId + 8, gap, 1) == 3);
		CHECK(core_getJudgeState(trackFirstId + 9) == 1);
		CHECK(core_getJudgeState(trackFirstId + 12) == 0);
		hit = core_findPlayerHitNote((int32_t)trackLane, (int32_t)trackIdx,
			centerMs, 0.02, centerMs - 1.0, centerMs + 1.0, 4);
		CHECK(hit == -1);
		core_clearJudgements();
		CHECK(core_timePrepare(from, to, gap) == 1);
		while (core_timeNext()) {}
		CHECK(core_findPlayerHitNote((int32_t)trackLane, (int32_t)trackIdx,
			centerMs, 0.02, centerMs - 1.0, centerMs + 1.0, 4) == trackFirstId + 8);
		core_clearJudgements();
		std::printf("[hit] findPlayerHitNote skipped followers 5..7 and returned emitted id=%lld; judging that one skip group only resolved ids +8..+11 and the same search returned -1\n",
			(long long)(trackFirstId + 8));
	}

	// ---------------------------------------------------------------
	// 9. Save keeps the single marker; reload; add a regular note and
	//    save again without materializing the spam track.
	// ---------------------------------------------------------------
	{
		CHECK(core_saveChart());
		std::vector<uint8_t> saved;
		{
			std::ifstream in(fvcPath, std::ios::binary | std::ios::ate);
			const std::streamsize sz = in.tellg();
			in.seekg(0, std::ios::beg);
			saved.resize((size_t)sz);
			in.read(reinterpret_cast<char*>(saved.data()), sz);
		}
		auto inspect = [&](const std::vector<uint8_t>& bytes, uint64_t wantTotal) -> bool {
			uint32_t scc = 0; fvc8::U128 tnn;
			if (!fvc8::parseFile(bytes.data(), bytes.size(), scc, tnn)) return false;
			if (tnn != fvc8::U128(wantTotal)) return false;
			uint32_t spam = 0, tracks = 0, markers = 0;
			uint64_t notes = 0, payload = 0;
			for (uint32_t s = 0; s < scc; ++s) {
				fvc8::DirEntry e; fvc8::ShardStats st;
				if (!fvc8::dirEntryAt(bytes.data(), bytes.size(), s, e)) return false;
				if (!fvc8::parseShardHeader(bytes.data() + e.payloadOffset, (size_t)e.payloadBytes, st)) return false;
				if (!st.spamShard) continue;
				++spam;
				tracks += st.spamTrackCount;
				notes += st.spamTrackNotes;
				payload += e.payloadBytes;
				const uint8_t* p = bytes.data() + e.payloadOffset;
				for (uint32_t i = 0; i < st.elemCount; ++i)
					if (fvc8::getU64(p + fvc8::kShardHeaderBytes + (size_t)i * 8u) == fvc8::kSpamTrackMarker) ++markers;
			}
			return spam == 1u && tracks == 1u && markers == 1u && notes == N && payload == 120ull;
		};
		CHECK(inspect(saved, (uint64_t)totalNotes));
		CHECK(saved.size() < 2048u);
		std::printf("[save] saved file=%zu bytes, spamShards=1 spamMarkers=1 spamTrackNotes=%llu payload=120 bytes\n",
			saved.size(), (unsigned long long)N);

		core_destroyChart();
		core_loadChart(fvcPath.string().c_str());
		CHECK(core_getLength() == totalNotes);
		store = core_testStore();
		CHECK(store != nullptr);
		bool stillMarker = false;
		if (store) {
			for (const auto& u : store->units) {
				if (u.spam && u.notes.empty() && u.notes.capacity() == 0u && u.spamTracks[0].count == N) {
					stillMarker = true;
					break;
				}
			}
		}
		CHECK(stillMarker);

		// Adding a regular note after the track must not touch the marker.
		const double newPos = lastPos + 3.0;
		const int64_t added = core_addNote(newPos, 0.125, 2, 1, 0);
		CHECK(added == totalNotes);
		CHECK(core_getLength() == totalNotes + 1);
		store = core_testStore();
		stillMarker = false;
		if (store) {
			for (const auto& u : store->units) {
				if (u.spam) {
					if (u.notes.empty() && u.notes.capacity() == 0u && u.spamTracks[0].count == N) stillMarker = true;
				}
			}
		}
		CHECK(stillMarker);
		CHECK(core_saveChart());
		saved.clear();
		{
			std::ifstream in(fvcPath, std::ios::binary | std::ios::ate);
			const std::streamsize sz = in.tellg();
			in.seekg(0, std::ios::beg);
			saved.resize((size_t)sz);
			in.read(reinterpret_cast<char*>(saved.data()), sz);
		}
		CHECK(inspect(saved, (uint64_t)totalNotes + 1u));
		core_destroyChart();
		core_loadChart(fvcPath.string().c_str());
		CHECK(core_getLength() == totalNotes + 1);
		double p = 0, d = 0; uint64_t k = 0;
		CHECK(core_getNoteFields(totalNotes, p, d, k));
		CHECK(fvc8::dblBits(p) == fvc8::dblBits(newPos));
		CHECK(fvc8::dblBits(d) == fvc8::dblBits(0.125));
		CHECK(k == kindOf(mk(newPos, 0.125, 2, 1, 0)));
		store = core_testStore();
		bool finalMarker = false;
		if (store) {
			for (const auto& u : store->units)
				if (u.spam && u.notes.empty() && u.notes.capacity() == 0u && u.spamTracks[0].count == N) finalMarker = true;
		}
		CHECK(finalMarker);
		std::printf("[save] after reload + add after track + save: notes=%lld still one spam marker (120 bytes)\n",
			(long long)core_getLength());
	}

	// ---------------------------------------------------------------
	// 10. Small spam-track editing paths: materialize on explicit edit,
	//     then save recompresses the unchanged run back into one marker.
	// ---------------------------------------------------------------
	{
		const uint64_t M = 64;
		fvc8::SpamTrack smallTrack;
		smallTrack.basePos = 2.0; smallTrack.step = step; smallTrack.dur = 0.0;
		smallTrack.count = M; smallTrack.idx = 5; smallTrack.setKind(0, 1);
		const double smallLast = fvc8::spamTrackLastPos(smallTrack);
		std::vector<fvc8::Note> editRegular = {
			mk(1.5, 0.0, 0, 0, 0),
			mk(smallLast + 0.5, 0.0, 0, 0, 0)
		};
		std::vector<uint8_t> editBytes;
		CHECK(fvc8::encodeFileWithTracks(editRegular, std::vector<fvc8::SpamTrack>{ smallTrack }, editBytes));
		{
			std::ofstream out(editPath, std::ios::binary | std::ios::trunc);
			out.write(reinterpret_cast<const char*>(editBytes.data()), (std::streamsize)editBytes.size());
		}
		core_destroyChart();
		core_loadChart(editPath.string().c_str());
		CHECK(core_getLength() == (int64_t)(M + 2));
		store = core_testStore();
		CHECK(store != nullptr);
		bool marker = false;
		if (store) {
			for (const auto& u : store->units)
				if (u.spam && u.notes.empty() && u.spamTracks[0].count == M) marker = true;
		}
		CHECK(marker);
		if (store) {
			uint32_t mn = 0, mx = 0;
			CHECK(store->indexBoundsRange(0, (int64_t)M + 1, mn, mx) == (int64_t)(M + 2));
			CHECK(mn == 0u && mx == 5u);
			// Per-note spam judgements carry into per-note bits when an explicit
			// edit materializes the marker.
			core_setJudgeState(1, 3);
			core_setJudgeState(1 + (int64_t)M - 1, 1);
			core_resolveSkipFollowers(1, gap, 3);
			CHECK(core_getJudgeState(1) == 3);
			CHECK(core_getJudgeState(1 + 3) == 3);
			CHECK(core_getJudgeState(1 + (int64_t)M - 1) == 1);
			CHECK(core_getJudgeState(1 + 10) == 0);
			CHECK(store->units[1].spam && !store->units[1].spamBlocks[0].empty());
			CHECK(store->mirrorIndexRange(1, (int64_t)M, 12) == (int64_t)M);
			CHECK(!store->units[1].spam && store->units[1].notes.size() == (size_t)M);
			CHECK(core_getJudgeState(1) == 3);
			CHECK(core_getJudgeState(1 + 3) == 3);
			CHECK(core_getJudgeState(1 + 4) == 0);
			CHECK(core_getJudgeState(1 + 10) == 0);
			CHECK(core_getJudgeState(1 + (int64_t)M - 1) == 1);
			core_clearJudgements();
			CHECK(store->indexBoundsRange(1, (int64_t)M, mn, mx) == (int64_t)M);
			CHECK(mn == 7u && mx == 7u);
			double p = 0.0, d = 0.0; uint64_t k = 0;
			CHECK(core_getNoteFields(1 + 10, p, d, k));
			CHECK(fvc8::dblBits(p) == fvc8::dblBits(fvc8::spamTrackPos(2.0, step, 10)));
			CHECK(k == kindOf(mk(0.0, 0.0, 7, 0, 1)));
			CHECK(store->shiftRange(1, (int64_t)M, 1, 1, 4, 4) == (int64_t)M);
			CHECK(core_getNoteFields(1 + 10, p, d, k));
			CHECK(fvc8::dblBits(p) == fvc8::dblBits(fvc8::spamTrackPos(2.0, step, 10)));
			CHECK(k == kindOf(mk(0.0, 0.0, 0, 0, 2)));
			CHECK(store->routeOf(2.5009) < store->shardCount());
			CHECK(store->shardLowerBound(1, 2.0005) > 0u);
		}
		auto inspectSaved = [&](const std::filesystem::path& path, uint64_t wantTotal,
				uint64_t wantTrackNotes, uint64_t wantKindWord) -> bool {
			std::vector<uint8_t> bytes;
			{
				std::ifstream in(path, std::ios::binary | std::ios::ate);
				if (!in) return false;
				const std::streamsize sz = in.tellg();
				in.seekg(0, std::ios::beg);
				bytes.resize((size_t)sz);
				in.read(reinterpret_cast<char*>(bytes.data()), sz);
			}
			uint32_t scc = 0; fvc8::U128 tnn;
			if (!fvc8::parseFile(bytes.data(), bytes.size(), scc, tnn)) return false;
			if (tnn != fvc8::U128(wantTotal)) return false;
			uint32_t spam = 0, markers = 0;
			uint64_t notes = 0;
			bool descOk = false;
			for (uint32_t s = 0; s < scc; ++s) {
				fvc8::DirEntry e; fvc8::ShardStats st;
				if (!fvc8::dirEntryAt(bytes.data(), bytes.size(), s, e)) return false;
				if (!fvc8::parseShardHeader(bytes.data() + e.payloadOffset, (size_t)e.payloadBytes, st)) return false;
				if (!st.spamShard) continue;
				++spam;
				notes += st.spamTrackNotes;
				const uint8_t* q = bytes.data() + e.payloadOffset + fvc8::kShardHeaderBytes;
				for (uint32_t i = 0; i < st.elemCount; ++i)
					if (fvc8::getU64(q + (size_t)i * 8u) == fvc8::kSpamTrackMarker) ++markers;
				if (st.spamTrackCount == 1u) {
					fvc8::SpamTrack rt;
					rt.basePos = fvc8::getF64(q + 5u * 8u);
					rt.step = fvc8::getF64(q + 6u * 8u);
					rt.dur = fvc8::getF64(q + 7u * 8u);
					rt.count = fvc8::getU64(q + 8u * 8u);
					fvc8::spamTrackSetKindWord(rt, fvc8::getU64(q + 9u * 8u));
					descOk = rt.count == wantTrackNotes && fvc8::spamTrackKindWord(rt) == wantKindWord;
				}
			}
			return spam == 1u && markers == 1u && notes == wantTrackNotes && descOk;
		};
		CHECK(core_saveChart());
		const uint64_t kindAfterShift = ((uint64_t)0 << 32) | ((0u << 8) | 2u);
		CHECK(inspectSaved(editPath, M + 2, M, kindAfterShift));
		core_destroyChart();
		core_loadChart(editPath.string().c_str());
		CHECK(core_getLength() == (int64_t)(M + 2));
		store = core_testStore();
		marker = false;
		if (store) {
			for (const auto& u : store->units) {
				if (u.spam && u.notes.empty() && u.spamTracks[0].count == M
						&& u.spamTracks[0].idx == 0u && u.spamTracks[0].lane() == 2u) marker = true;
			}
		}
		CHECK(marker);
		// Remove the first track note, insert a regular note before it, then save.
		core_removeNote(1);
		CHECK(core_getLength() == (int64_t)(M + 1));
		double p = 0.0, d = 0.0; uint64_t k = 0;
		CHECK(core_getNoteFields(1, p, d, k));
		CHECK(fvc8::dblBits(p) == fvc8::dblBits(fvc8::spamTrackPos(2.0, step, 1)));
		CHECK(k == kindAfterShift);
		CHECK(core_insertNoteAtId(0, 1.25, 0.0, 0, 0, 0) == 0);
		CHECK(core_getLength() == (int64_t)(M + 2));
		CHECK(core_getNoteFields(0, p, d, k));
		CHECK(fvc8::dblBits(p) == fvc8::dblBits(1.25));
		CHECK(core_getNoteFields(1, p, d, k));
		CHECK(fvc8::dblBits(p) == fvc8::dblBits(1.5));
		CHECK(core_saveChart());
		CHECK(inspectSaved(editPath, M + 2, M - 1, kindAfterShift));
		core_destroyChart();
		core_loadChart(editPath.string().c_str());
		CHECK(core_getLength() == (int64_t)(M + 2));
		store = core_testStore();
		bool remMarker = false;
		if (store) {
			for (const auto& u : store->units) {
				if (u.spam && u.notes.empty() && u.spamTracks[0].count == M - 1
						&& u.spamTracks[0].basePos == fvc8::spamTrackPos(2.0, step, 1)) remMarker = true;
			}
		}
		CHECK(remMarker);
		std::printf("[edit] small 64-note track: mirror+shift edits materialized then saved back as one %llu-note marker; remove+insert saved back as one %llu-note marker\n",
			(unsigned long long)M, (unsigned long long)(M - 1));
	}

	// ---------------------------------------------------------------
	// 11. Editor marker mode: markers stay separate from the editor note
	//     list, update by density/duration, validate overlap, save one
	//     marker, and stream as spam notes in gameplay mode.
	// ---------------------------------------------------------------
	{
		core_setEditorMode(false);
		core_destroyChart();
		std::vector<fvc8::Note> edRegular = {
			mk(1.0, 0.0, 0, 0, 0),
			mk(4.0, 0.0, 1, 1, 3)
		};
		std::vector<uint8_t> edBytes;
		CHECK(fvc8::encodeFile(edRegular, edBytes));
		{
			std::ofstream out(editPath, std::ios::binary | std::ios::trunc);
			out.write(reinterpret_cast<const char*>(edBytes.data()), (std::streamsize)edBytes.size());
		}
		core_setEditorMode(true);
		core_loadChart(editPath.string().c_str());
		CHECK(core_getLength() == 2);
		CHECK(core_editorSpamCount() == 0);
		const double edDurSec = 0.6;
		const double edDensity = 1048576.0;
		const double edStep = 1.0 / edDensity;
		const double edCount = std::round(edDurSec * edDensity);
		const int64_t mid = core_editorSpamAdd(2.0, edStep, 0.0, edCount, 1, 2, 3);
		CHECK(mid > 0);
		CHECK(core_editorSpamCount() == 1);
		// Marker add is part of the native undo/redo stack.
		CHECK(core_editorUndo());
		CHECK(core_editorSpamCount() == 0);
		CHECK(core_getLength() == 2);
		CHECK(core_editorRedo());
		CHECK(core_editorSpamCount() == 1);
		CHECK(core_editorSpamIdAt(0) == mid);
		CHECK(core_getLength() == 2);
		CHECK(core_editorSpamIdAt(0) == mid);
		CHECK(fvc8::dblBits(core_editorSpamBasePosAt(0)) == fvc8::dblBits(2.0));
		CHECK(fvc8::dblBits(core_editorSpamStepAt(0)) == fvc8::dblBits(edStep));
		CHECK(core_editorSpamDurAt(0) == 0.0);
		CHECK(core_editorSpamCountAt(0) == edCount);
		CHECK(core_editorSpamIndexAt(0) == 1);
		CHECK(core_editorSpamTypeAt(0) == 2);
		CHECK(core_editorSpamLaneAt(0) == 3);
		// A marker may not cover regular notes or overlap the same column.
		CHECK(core_editorSpamAdd(0.5, edStep, 0.0, edCount, 0, 0, 0) < 0);
		CHECK(core_editorSpamAdd(1.5, edStep, 0.0, edCount, 1, 2, 3) < 0);
		CHECK(core_editorSpamCount() == 1);
		// Wheel density up one level, same duration.
		const double newDensity = 2097152.0;
		const double newStep = 1.0 / newDensity;
		const double newCount = std::round(edDurSec * newDensity);
		CHECK(core_editorSpamUpdate(mid, 2.0, newStep, 0.0, newCount, 1, 2, 3));
		CHECK(fvc8::dblBits(core_editorSpamStepAt(0)) == fvc8::dblBits(newStep));
		CHECK(core_editorSpamCountAt(0) == newCount);
		// Marker update is undoable/redoable.
		CHECK(core_editorUndo());
		CHECK(fvc8::dblBits(core_editorSpamStepAt(0)) == fvc8::dblBits(edStep));
		CHECK(core_editorSpamCountAt(0) == edCount);
		CHECK(core_editorRedo());
		CHECK(fvc8::dblBits(core_editorSpamStepAt(0)) == fvc8::dblBits(newStep));
		CHECK(core_editorSpamCountAt(0) == newCount);
		// Dragging the duration over the note at 4.0 s is rejected; the
		// marker keeps its previous state.
		CHECK(!core_editorSpamUpdate(mid, 2.0, newStep, 0.0, std::round(3.0 * newDensity), 1, 2, 3));
		CHECK(core_editorSpamCountAt(0) == newCount);
		// A regular note strictly inside the marker span on the same column is
		// rejected; a note on another column is allowed.
		CHECK(core_addNote(2.5, 0.0, 1, 1, 3) < 0);
		CHECK(core_addNote(2.5, 0.0, 0, 0, 0) >= 0);
		CHECK(core_getLength() == 3);
		core_removeNote(1);
		CHECK(core_getLength() == 2);
		CHECK(core_saveChart());
		{
			std::vector<uint8_t> savedBytes;
			std::ifstream in(editPath, std::ios::binary | std::ios::ate);
			const std::streamsize sz = in.tellg();
			in.seekg(0, std::ios::beg);
			savedBytes.resize((size_t)sz);
			in.read(reinterpret_cast<char*>(savedBytes.data()), sz);
			std::vector<fvc8::Note> decRegular;
			std::vector<fvc8::SpamTrack> decTracks;
			CHECK(fvc8::decodeFileCompact(savedBytes.data(), savedBytes.size(), decRegular, decTracks));
			CHECK(decRegular.size() == 2u);
			CHECK(decTracks.size() == 1u);
			if (decTracks.size() == 1u) {
				const fvc8::SpamTrack& t = decTracks[0];
				CHECK(fvc8::dblBits(t.basePos) == fvc8::dblBits(2.0));
				CHECK(fvc8::dblBits(t.step) == fvc8::dblBits(newStep));
				CHECK(t.dur == 0.0);
				CHECK(t.count == (uint64_t)newCount);
				CHECK(t.idx == 1u && t.type() == 2u && t.lane() == 3u);
			}
		}
		// Gameplay mode loads the same marker into the note stream.
		core_setEditorMode(false);
		core_destroyChart();
		core_loadChart(editPath.string().c_str());
		CHECK(core_getLength() == (int64_t)(2 + (uint64_t)newCount));
		CHECK(core_timePrepare(2.0, 2.0002, 0.00005) > 0);
		int edEmitted = 0;
		int64_t edSkipped = 0;
		while (core_timeNext()) {
			if (edEmitted == 0)
				CHECK(fvc8::dblBits(core_timePos()) == fvc8::dblBits(2.0));
			++edEmitted;
			const int64_t lo = core_timeSkipLo();
			const int64_t hi = core_timeSkipHi();
			if (hi >= lo) edSkipped += hi - lo + 1;
		}
		CHECK(edEmitted == 4);
		CHECK(edSkipped == 416);
		// Editor reload shows the marker as an editor object again.
		core_setEditorMode(true);
		core_destroyChart();
		core_loadChart(editPath.string().c_str());
		CHECK(core_getLength() == 2);
		CHECK(core_editorSpamCount() == 1);
		const int64_t reloadedId = core_editorSpamIdAt(0);
		CHECK(reloadedId > 0);
		CHECK(fvc8::dblBits(core_editorSpamStepAt(0)) == fvc8::dblBits(newStep));
		CHECK(core_editorSpamCountAt(0) == newCount);
		CHECK(core_editorSpamIndexAt(0) == 1 && core_editorSpamTypeAt(0) == 2 && core_editorSpamLaneAt(0) == 3);
		CHECK(core_editorSpamRemove(reloadedId));
		CHECK(core_editorSpamCount() == 0);
		// Marker remove is undoable/redoable.
		CHECK(core_editorUndo());
		CHECK(core_editorSpamCount() == 1);
		CHECK(core_editorSpamIdAt(0) == reloadedId);
		CHECK(core_editorRedo());
		CHECK(core_editorSpamCount() == 0);
		CHECK(core_saveChart());
		{
			std::vector<uint8_t> savedBytes;
			std::ifstream in(editPath, std::ios::binary | std::ios::ate);
			const std::streamsize sz = in.tellg();
			in.seekg(0, std::ios::beg);
			savedBytes.resize((size_t)sz);
			in.read(reinterpret_cast<char*>(savedBytes.data()), sz);
			std::vector<fvc8::Note> decRegular;
			std::vector<fvc8::SpamTrack> decTracks;
			CHECK(fvc8::decodeFileCompact(savedBytes.data(), savedBytes.size(), decRegular, decTracks));
			CHECK(decRegular.size() == 2u);
			CHECK(decTracks.empty());
		}
		// Undoing a range delete must not reinsert a note inside a marker
		// created after the delete; the save has to stay valid.
		core_setEditorMode(true);
		core_destroyChart();
		core_loadChart(editPath.string().c_str());
		CHECK(core_getLength() == 2);
		core_stageRemovalRange(0, 0);
		const int32_t guardSnap = core_captureRemovalSnapshot();
		CHECK(guardSnap >= 0);
		CHECK(core_removeNotesFromRangeArray() == 1);
		CHECK(core_getLength() == 1);
		CHECK(core_editorSpamAdd(0.7, edStep, 0.0, edCount, 0, 0, 0) > 0);
		CHECK(core_replayRemovalSnapshot(guardSnap) == 0);
		CHECK(core_getLength() == 1);
		CHECK(core_saveChart());
		{
			std::vector<uint8_t> savedBytes;
			std::ifstream in(editPath, std::ios::binary | std::ios::ate);
			const std::streamsize sz = in.tellg();
			in.seekg(0, std::ios::beg);
			savedBytes.resize((size_t)sz);
			in.read(reinterpret_cast<char*>(savedBytes.data()), sz);
			std::vector<fvc8::Note> decRegular;
			std::vector<fvc8::SpamTrack> decTracks;
			CHECK(fvc8::decodeFileCompact(savedBytes.data(), savedBytes.size(), decRegular, decTracks));
			CHECK(decRegular.size() == 1u);
			CHECK(decTracks.size() == 1u);
		}
		core_setEditorMode(false);
		core_destroyChart();
		std::printf("[editor] marker mode: separate editor marker, undo/redo, wheel density update, collision guard, one-marker save, 4 emitted + 416 skipped in 0.2 ms window, remove + save, snapshot guard\n");
	}

	// ---------------------------------------------------------------
	// 11b. Chord spam markers: two aligned markers on different columns.
	// ---------------------------------------------------------------
	{
		core_setEditorMode(false);
		core_destroyChart();
		std::vector<fvc8::Note> chordRegular = {
			mk(1.0, 0.0, 0, 0, 0),
			mk(4.0, 0.0, 2, 1, 3)
		};
		std::vector<uint8_t> chordBytes;
		CHECK(fvc8::encodeFile(chordRegular, chordBytes));
		{
			std::ofstream out(editPath, std::ios::binary | std::ios::trunc);
			out.write(reinterpret_cast<const char*>(chordBytes.data()), (std::streamsize)chordBytes.size());
		}
		core_setEditorMode(true);
		core_loadChart(editPath.string().c_str());
		CHECK(core_getLength() == 2);
		CHECK(core_editorSpamCount() == 0);
		const double chDensity = 1048576.0;
		const double chStep = 1.0 / chDensity;
		const double chDurSec = 0.6;
		const double chCount = std::round(chDurSec * chDensity);
		const int64_t midA = core_editorSpamAdd(2.0, chStep, 0.0, chCount, 1, 2, 3);
		CHECK(midA > 0);
		// Same location, different column and strumline: chord is allowed.
		const int64_t midB = core_editorSpamAdd(2.0, chStep, 0.0, chCount, 2, 0, 0);
		CHECK(midB > 0);
		CHECK(core_editorSpamCount() == 2);
		// Duplicate column (same lane + index) is rejected even with another type.
		CHECK(core_editorSpamAdd(2.0, chStep, 0.0, chCount, 1, 2, 3) < 0);
		CHECK(core_editorSpamAdd(2.0, chStep, 0.0, chCount, 1, 0, 3) < 0);
		// Same-column overlap is rejected even when unaligned.
		CHECK(core_editorSpamAdd(2.0, chStep * 2.0, 0.0, chCount, 1, 2, 3) < 0);
		CHECK(core_editorSpamAdd(2.0, chStep, 0.0, chCount * 2.0, 2, 0, 0) < 0);
		CHECK(core_editorSpamAdd(2.5, chStep, 0.0, chCount, 1, 2, 3) < 0);
		CHECK(core_editorSpamCount() == 2);
		// Add/remove of the chord partner is undoable/redoable.
		CHECK(core_editorUndo());
		CHECK(core_editorSpamCount() == 1);
		CHECK(core_editorRedo());
		CHECK(core_editorSpamCount() == 2);
		// Update stays aligned or fails on duplicate column.
		CHECK(core_editorSpamUpdate(midB, 2.0, chStep, 0.0, chCount, 0, 1, 1));
		CHECK(core_editorSpamUpdate(midB, 2.0, chStep, 0.0, chCount, 1, 2, 3) == false);
		CHECK(core_editorSpamCount() == 2);
		// Chord timing edits propagate to every aligned partner and undo as one.
		auto markerStep = [&](int64_t mid) -> double {
			for (int32_t i = 0; i < core_editorSpamCount(); ++i)
				if (core_editorSpamIdAt(i) == mid) return core_editorSpamStepAt(i);
			return 0.0;
		};
		auto markerCount = [&](int64_t mid) -> double {
			for (int32_t i = 0; i < core_editorSpamCount(); ++i)
				if (core_editorSpamIdAt(i) == mid) return core_editorSpamCountAt(i);
			return 0.0;
		};
		auto markerBase = [&](int64_t mid) -> double {
			for (int32_t i = 0; i < core_editorSpamCount(); ++i)
				if (core_editorSpamIdAt(i) == mid) return core_editorSpamBasePosAt(i);
			return 0.0;
		};
		const double upStep = chStep * 0.5;
		const double upCount = chCount * 2.0;
		CHECK(core_editorSpamUpdate(midA, 2.0, upStep, 0.0, upCount, 1, 2, 3));
		CHECK(fvc8::dblBits(markerStep(midA)) == fvc8::dblBits(upStep));
		CHECK(fvc8::dblBits(markerStep(midB)) == fvc8::dblBits(upStep));
		CHECK(markerCount(midA) == upCount && markerCount(midB) == upCount);
		// Changing the held track to the partner's own column is rejected.
		CHECK(!core_editorSpamUpdate(midA, 2.0, upStep, 0.0, upCount, 0, 1, 1));
		CHECK(fvc8::dblBits(markerStep(midA)) == fvc8::dblBits(upStep));
		CHECK(fvc8::dblBits(markerStep(midB)) == fvc8::dblBits(upStep));
		CHECK(core_editorUndo());
		CHECK(fvc8::dblBits(markerStep(midA)) == fvc8::dblBits(chStep));
		CHECK(fvc8::dblBits(markerStep(midB)) == fvc8::dblBits(chStep));
		CHECK(markerCount(midA) == chCount && markerCount(midB) == chCount);
		CHECK(core_editorRedo());
		CHECK(fvc8::dblBits(markerStep(midA)) == fvc8::dblBits(upStep));
		CHECK(markerCount(midB) == upCount);
		CHECK(core_editorUndo());
		CHECK(fvc8::dblBits(markerStep(midA)) == fvc8::dblBits(chStep));
		CHECK(markerCount(midB) == chCount);
		// Moving the chord base position propagates to both tracks too.
		CHECK(core_editorSpamUpdate(midB, 2.01, chStep, 0.0, chCount, 0, 1, 1));
		CHECK(fvc8::dblBits(markerBase(midA)) == fvc8::dblBits(2.01));
		CHECK(fvc8::dblBits(markerBase(midB)) == fvc8::dblBits(2.01));
		CHECK(core_editorUndo());
		CHECK(fvc8::dblBits(markerBase(midA)) == fvc8::dblBits(2.0));
		CHECK(fvc8::dblBits(markerBase(midB)) == fvc8::dblBits(2.0));
		CHECK(core_saveChart());
		{
			std::vector<uint8_t> savedBytes;
			std::ifstream in(editPath, std::ios::binary | std::ios::ate);
			const std::streamsize sz = in.tellg();
			in.seekg(0, std::ios::beg);
			savedBytes.resize((size_t)sz);
			in.read(reinterpret_cast<char*>(savedBytes.data()), sz);
			uint32_t fsc = 0;
			fvc8::U128 ftn;
			CHECK(fvc8::parseFile(savedBytes.data(), savedBytes.size(), fsc, ftn));
			CHECK(fsc == 3u);
			CHECK(ftn == fvc8::U128((uint64_t)(2 + 2 * chCount)));
			uint32_t chSpamShards = 0, chTracks = 0;
			for (uint32_t s = 0; s < fsc; ++s) {
				fvc8::DirEntry e;
				fvc8::ShardStats st;
				CHECK(fvc8::dirEntryAt(savedBytes.data(), savedBytes.size(), s, e));
				CHECK(fvc8::parseShardHeader(savedBytes.data() + e.payloadOffset, (size_t)e.payloadBytes, st));
				if (st.spamShard) {
					++chSpamShards;
					chTracks = st.spamTrackCount;
					CHECK(st.noteCount == (uint32_t)(2 * chCount));
				}
			}
			CHECK(chSpamShards == 1u && chTracks == 2u);
			std::vector<fvc8::Note> decRegular;
			std::vector<fvc8::SpamTrack> decTracks;
			CHECK(fvc8::decodeFileCompact(savedBytes.data(), savedBytes.size(), decRegular, decTracks));
			CHECK(decRegular.size() == 2u && decTracks.size() == 2u);
			if (decTracks.size() == 2u) {
				CHECK(decTracks[0].count == decTracks[1].count);
				CHECK(fvc8::dblBits(decTracks[0].basePos) == fvc8::dblBits(decTracks[1].basePos));
				CHECK(fvc8::dblBits(decTracks[0].step) == fvc8::dblBits(decTracks[1].step));
				CHECK(!(decTracks[0].lane() == decTracks[1].lane() && decTracks[0].idx == decTracks[1].idx));
			}
		}
		// Full in-memory decode keeps chord notes time-ordered.
		{
			fvc8::SpamTrack chA;
			chA.basePos = 2.0; chA.step = 0.00001; chA.dur = 0.0; chA.count = 8; chA.idx = 1; chA.setKind(2, 3);
			fvc8::SpamTrack chB;
			chB.basePos = 2.0; chB.step = 0.00001; chB.dur = 0.0; chB.count = 8; chB.idx = 0; chB.setKind(1, 1);
			std::vector<fvc8::Note> noRegular;
			std::vector<uint8_t> sf;
			CHECK(fvc8::encodeFileWithTracks(noRegular, std::vector<fvc8::SpamTrack>{ chA, chB }, sf));
			std::vector<fvc8::Note> full;
			CHECK(fvc8::decodeFile(sf.data(), sf.size(), full));
			CHECK(full.size() == 16u);
			bool chordOrdered = true, chordAlternates = true;
			for (size_t i = 0; i < full.size(); ++i) {
				if (i > 0 && full[i].pos < full[i - 1].pos) chordOrdered = false;
				if (full[i].idx != ((i % 2u == 0u) ? 1u : 0u)) chordAlternates = false;
			}
			CHECK(chordOrdered && chordAlternates);
		}
		// Gameplay streaming interleaves both tracks and judges them independently.
		core_setEditorMode(false);
		core_destroyChart();
		core_loadChart(editPath.string().c_str());
		const int64_t chTotal = 2 + (int64_t)(2 * chCount);
		CHECK(core_getLength() == chTotal);
		ShardedNoteStore* chStore = core_testStore();
		CHECK(chStore != nullptr);
		if (chStore) {
			const auto* cu = chStore->units.size() > 1 ? &chStore->units[1] : nullptr;
			CHECK(cu != nullptr && cu->spam && cu->notes.empty());
			if (cu) {
				CHECK(cu->spamTracks.size() == 2u);
				CHECK(cu->spamBlocks.size() == 2u);
				CHECK(cu->spamTracks[0].idx == 1u && cu->spamTracks[0].lane() == 3u && cu->spamTracks[0].type() == 2u);
				CHECK(cu->spamTracks[1].idx == 0u && cu->spamTracks[1].lane() == 1u && cu->spamTracks[1].type() == 1u);
			}
		}
		const int64_t chFirstId = 1; // one regular note sits before the marker
		if (chStore) {
			uint32_t mn = 0, mx = 0;
			CHECK(chStore->indexBoundsRange(chFirstId, chFirstId, mn, mx) == 1 && mn == 1u && mx == 1u);
			CHECK(chStore->indexBoundsRange(chFirstId + 1, chFirstId + 1, mn, mx) == 1 && mn == 0u && mx == 0u);
			CHECK(chStore->indexBoundsRange(chFirstId, chFirstId + 1, mn, mx) == 2 && mn == 0u && mx == 1u);
		}
		CHECK(fvc8::dblBits(core_getNote_pos(chFirstId)) == fvc8::dblBits(2.0));
		CHECK(fvc8::dblBits(core_getNote_pos(chFirstId + 1)) == fvc8::dblBits(2.0));
		CHECK(core_getNote_kind(chFirstId) != core_getNote_kind(chFirstId + 1));
		CHECK(!(core_noteGuidHi(chFirstId) == core_noteGuidHi(chFirstId + 1)
			&& core_noteGuidLo(chFirstId) == core_noteGuidLo(chFirstId + 1)));
		CHECK(core_resolveSkipFollowers(chFirstId, gap, 3) == 52);
		CHECK(core_getJudgeState(chFirstId) == 0);
		CHECK(core_getJudgeState(chFirstId + 1) == 0);
		CHECK(core_getJudgeState(chFirstId + 2) == 3);
		CHECK(core_getJudgeState(chFirstId + 3) == 0);
		CHECK(core_getJudgeState(chFirstId + 2 * 52) == 3);
		CHECK(core_getJudgeState(chFirstId + 2 * 53) == 0);
		CHECK(core_resolveSkipFollowers(chFirstId + 1, gap, 3) == 52);
		CHECK(core_getJudgeState(chFirstId + 3) == 3);
		CHECK(core_getJudgeState(chFirstId + 1 + 2 * 52) == 3);
		CHECK(core_getJudgeState(chFirstId + 1 + 2 * 53) == 0);
		core_clearJudgements();
		CHECK(core_getJudgeState(chFirstId + 2) == 0 && core_getJudgeState(chFirstId + 3) == 0);
		// Full marker pass: emitted heads cover every raw chord note once and
		// all emitted heads have unique 128-bit GUIDs.
		const double chEnd = 2.0 + chDurSec;
		CHECK(core_timePrepare(2.0, chEnd + 0.0001, gap) == 1);
		std::vector<int64_t> chordHeads;
		std::set<std::pair<uint64_t, uint64_t>> chordGuids;
		bool chordPosOk = true;
		while (core_timeNext()) {
			const int64_t eid = core_timeId();
			chordHeads.push_back(eid);
			const double p = core_timePos();
			if (!(p >= 2.0 && p < chEnd)) chordPosOk = false;
			chordGuids.insert({ core_timeGuidHi(), core_timeGuidLo() });
		}
		CHECK(chordPosOk);
		CHECK(chordHeads.size() > 2u);
		CHECK(chordHeads.size() % 2u == 0u);
		if (chordHeads.size() >= 2u) {
			CHECK(fvc8::dblBits(core_getNote_pos(chordHeads[0])) == fvc8::dblBits(2.0));
			CHECK(fvc8::dblBits(core_getNote_pos(chordHeads[1])) == fvc8::dblBits(2.0));
		}
		CHECK(chordGuids.size() == chordHeads.size());
		core_clearJudgements();
		int64_t chordCovered = 0;
		for (int64_t h : chordHeads) {
			core_setJudgeState(h, 3);
			const int64_t f = core_resolveSkipFollowers(h, gap, 3);
			chordCovered += 1 + f;
		}
		CHECK(chordCovered == (int64_t)(2 * chCount));
		CHECK(core_getJudgeState(chFirstId) == 3);
		CHECK(core_getJudgeState(chFirstId + 1) == 3);
		CHECK(core_getJudgeState(chTotal - 2) == 3);
		CHECK(core_getJudgeState(chTotal - 1) == 0); // regular note after the marker
		CHECK(core_getJudgeState(0) == 0);
		if (chStore && chStore->units.size() > 1) {
			CHECK(chStore->units[1].spamBlocks.size() == 2u);
			CHECK(chStore->units[1].spamBlocks[0].size() <= 2u);
			CHECK(chStore->units[1].spamBlocks[1].size() <= 2u);
			CHECK(chStore->debugSpamJudgementBytes() <= 4096u);
		}
		// Editor reload still shows both markers and removing one saves one track.
		core_setEditorMode(true);
		core_destroyChart();
		core_loadChart(editPath.string().c_str());
		CHECK(core_editorSpamCount() == 2);
		const int64_t chId0 = core_editorSpamIdAt(0);
		const int64_t chId1 = core_editorSpamIdAt(1);
		CHECK(core_editorSpamRemove(chId1));
		CHECK(core_editorSpamCount() == 1);
		CHECK(core_editorSpamIdAt(0) == chId0);
		CHECK(core_saveChart());
		core_setEditorMode(false);
		core_destroyChart();
		core_loadChart(editPath.string().c_str());
		CHECK(core_getLength() == (int64_t)(2 + chCount));
		core_setEditorMode(false);
		core_destroyChart();
		std::printf("[chord] spam marker chords: editor add/update/reject duplicate, one spam shard with 2 tracks, gameplay emits %zu interleaved heads with unique GUIDs covering %lld raw notes, reload/remove saves 1 track\n",
			chordHeads.size(), (long long)chordCovered);
	}

	// ---------------------------------------------------------------
	// 12. Spam marker tail metadata and skip followers after the marker.
	// ---------------------------------------------------------------

	{
		core_setEditorMode(false);
		core_destroyChart();
		fvc8::SpamTrack tailTrack;
		tailTrack.basePos = 2.0; tailTrack.step = step; tailTrack.dur = 0.0;
		tailTrack.count = 64; tailTrack.idx = 4; tailTrack.setKind(0, 1);
		const double tailLast = fvc8::spamTrackLastPos(tailTrack);
		std::vector<fvc8::Note> tailRegular = {
			mk(tailLast + 0.00002, 0.0, 0, 0, 0),
			mk(tailLast + 0.5, 0.0, 0, 0, 0)
		};
		std::vector<uint8_t> tailBytes;
		CHECK(fvc8::encodeFileWithTracks(tailRegular, std::vector<fvc8::SpamTrack>{ tailTrack }, tailBytes));
		{
			std::ofstream out(editPath, std::ios::binary | std::ios::trunc);
			out.write(reinterpret_cast<const char*>(tailBytes.data()), (std::streamsize)tailBytes.size());
		}
		core_loadChart(editPath.string().c_str());
		CHECK(core_getLength() == 66);
		CHECK(core_spamMarkerEndId(0) == 63);
		CHECK(core_spamMarkerEndId(63) == 63);
		CHECK(core_spamMarkerEndId(64) == -1);
		CHECK(core_spamMarkerEndId(65) == -1);
		core_setJudgeState(0, 1);
		CHECK(core_resolveSkipFollowers(0, gap, 1) == 3);
		CHECK(core_getJudgeState(1) == 1);
		CHECK(core_getJudgeState(3) == 1);
		CHECK(core_getJudgeState(4) == 0);
		CHECK(core_getJudgeState(63) == 0);
		CHECK(core_getJudgeState(64) == 0);
		// A regular note right after the marker is never a spam skip follower,
		// even when it is inside the 50 us skip gap. It still emits normally.
		core_setJudgeState(63, 1);
		CHECK(core_resolveSkipFollowers(63, gap, 1) == 0);
		CHECK(core_getJudgeState(64) == 0);
		CHECK(core_getJudgeState(65) == 0);
		core_clearJudgements();
		CHECK(core_getJudgeState(3) == 0);
		CHECK(core_getJudgeState(63) == 0);
		CHECK(core_getJudgeState(64) == 0);
		CHECK(core_timePrepare(2.0, tailLast + 0.1, gap) == 1);
		bool sawTailFollower = false;
		bool tailSkipClean = true;
		while (core_timeNext()) {
			const int64_t tid = core_timeId();
			if (tid == 64) sawTailFollower = true;
			if (core_timeSkipLo() >= 0 && core_timeSkipHi() >= 64) tailSkipClean = false;
		}
		CHECK(sawTailFollower);
		CHECK(tailSkipClean);
		std::printf("[tail] spam marker end id=63; each head resolves only its 50 us spam followers; the regular note right after the marker still emits\n");
	}

	// ---------------------------------------------------------------
	// 15. Player holds beside an opponent spam marker: regular notes at
	//     the marker base and immediately after the marker span must
	//     stay visible instead of becoming skipped followers.
	// ---------------------------------------------------------------
	{
		core_setEditorMode(false);
		core_destroyChart();
		const double mixStep = std::ldexp(1.0, -18);
		const double mixBase = 2.0;
		fvc8::SpamTrack mixTrack;
		mixTrack.basePos = mixBase;
		mixTrack.step = mixStep;
		mixTrack.dur = 0.0;
		mixTrack.count = 131072; // span ends one step before 2.5 s
		mixTrack.idx = 0;
		mixTrack.setKind(0, 0); // opponent lane
		const double mixLast = fvc8::spamTrackLastPos(mixTrack);
		CHECK(2.5 - mixLast < gap);
		std::vector<fvc8::Note> mixRegular = {
			mk(2.0, 500.0, 0, 0, 1),
			mk(2.5, 500.0, 0, 0, 1),
			mk(3.0, 500.0, 0, 0, 1)
		};
		std::vector<uint8_t> mixBytes;
		CHECK(fvc8::encodeFileWithTracks(mixRegular, std::vector<fvc8::SpamTrack>{ mixTrack }, mixBytes));
		{
			std::ofstream out(editPath, std::ios::binary | std::ios::trunc);
			out.write(reinterpret_cast<const char*>(mixBytes.data()), (std::streamsize)mixBytes.size());
		}
		core_loadChart(editPath.string().c_str());
		CHECK(core_getLength() == 3 + 131072);
		core_timePrepare(1.9, 3.5, gap);
		int mixHolds = 0;
		bool mixSkipClean = true;
		while (core_timeNext()) {
			if (core_timeDur() > 0.0) ++mixHolds;
			const int64_t slo = core_timeSkipLo();
			const int64_t shi = core_timeSkipHi();
			if (slo >= 0) {
				// Hold ids are 0, 131073 and 131074? No: 0 is before the spam
				// unit and the other two follow the 131072 spam ids.
				for (int64_t holdId : { (int64_t)0, (int64_t)131073, (int64_t)131074 })
					if (holdId >= slo && holdId <= shi) mixSkipClean = false;
			}
		}
		CHECK(mixHolds == 3);
		CHECK(mixSkipClean);
		core_clearJudgements();
		CHECK(core_resolveSkipFollowers(1 + 131072 - 1, gap, 3) == 0);
		core_destroyChart();
		std::printf("[mixed] opponent spam marker with player holds at base and marker end: all 3 holds emitted, skip ranges stay inside the spam unit\n");
	}

	// ---------------------------------------------------------------
	// 16. Spam marker clipboard: copy/cut/paste selected markers,
	//     relative group timing, conflicts, undo/redo, and mixed copy.
	// ---------------------------------------------------------------
	{
		core_setEditorMode(false);
		core_destroyChart();
		std::vector<fvc8::Note> cpRegular = {
			mk(1.0, 0.0, 0, 0, 0),
			mk(6.0, 0.0, 2, 1, 3)
		};
		std::vector<uint8_t> cpBytes;
		CHECK(fvc8::encodeFile(cpRegular, cpBytes));
		{
			std::ofstream out(editPath, std::ios::binary | std::ios::trunc);
			out.write(reinterpret_cast<const char*>(cpBytes.data()), (std::streamsize)cpBytes.size());
		}
		core_setEditorMode(true);
		core_loadChart(editPath.string().c_str());
		const double cpStep = std::ldexp(1.0, -16);
		const int64_t cpA = core_editorSpamAdd(2.0, cpStep, 0.25, 1000.0, 1, 2, 0);
		const int64_t cpB = core_editorSpamAdd(2.5, cpStep, 0.0, 120.0, 2, 1, 1);
		CHECK(cpA > 0 && cpB > 0);
		CHECK(core_editorSpamCount() == 2);
		// Copy one marker and paste it at a new time.
		core_editorCopyBegin();
		CHECK(core_editorCopyAddMarker(cpA));
		CHECK(!core_editorCopyAddMarker(999999));
		CHECK(core_editorCopyFinish());
		CHECK(core_clipboardHas());
		CHECK(core_editorSpamCount() == 2);
		CHECK(core_editorPaste(3.0, 1, 0, 4, 2));
		CHECK(core_editorSpamCount() == 3);
		auto findMarkerAt = [](double basePos, int32_t idx, int32_t lane) -> int32_t {
			for (int32_t i = 0; i < core_editorSpamCount(); ++i)
				if (fvc8::dblBits(core_editorSpamBasePosAt(i)) == fvc8::dblBits(basePos)
						&& core_editorSpamIndexAt(i) == idx && core_editorSpamLaneAt(i) == lane) return i;
			return -1;
		};
		int32_t pastedAt = findMarkerAt(3.0, 1, 0);
		CHECK(pastedAt >= 0);
		if (pastedAt >= 0) {
			const int64_t pastedId = core_editorSpamIdAt(pastedAt);
			CHECK(pastedId != cpA && pastedId != cpB);
			CHECK(core_editorSpamCountAt(pastedAt) == 1000.0);
			CHECK(core_editorSpamDurAt(pastedAt) == 0.25);
			CHECK(fvc8::dblBits(core_editorSpamStepAt(pastedAt)) == fvc8::dblBits(cpStep));
			CHECK(core_editorSpamTypeAt(pastedAt) == 2);
			CHECK(core_editorUndo());
			CHECK(core_editorSpamCount() == 2);
			CHECK(core_editorRedo());
			CHECK(core_editorSpamCount() == 3);
			CHECK(findMarkerAt(3.0, 1, 0) >= 0);
			CHECK(core_editorSpamIdAt(findMarkerAt(3.0, 1, 0)) == pastedId);
		}
		// Copy two markers: relative time offsets and columns stay intact.
		core_editorCopyBegin();
		CHECK(core_editorCopyAddMarker(cpA));
		CHECK(core_editorCopyAddMarker(cpB));
		CHECK(core_editorCopyFinish());
		CHECK(core_editorPaste(4.5, 1, 0, 4, 2));
		CHECK(core_editorSpamCount() == 5);
		CHECK(findMarkerAt(4.5, 1, 0) >= 0);
		int32_t pastedB = findMarkerAt(5.0, 2, 1);
		CHECK(pastedB >= 0);
		if (pastedB >= 0) {
			CHECK(core_editorSpamCountAt(pastedB) == 120.0);
			CHECK(core_editorSpamDurAt(pastedB) == 0.0);
		}
		// A paste over a different-column regular note inside the marker span
		// is accepted; a same-column note is rejected.
		core_editorCopyBegin();
		CHECK(core_editorCopyAddMarker(cpA));
		CHECK(core_editorCopyFinish());
		CHECK(core_editorPaste(5.995, 1, 0, 4, 2));
		CHECK(core_editorSpamCount() == 6);
		CHECK(findMarkerAt(5.995, 1, 0) >= 0);
		CHECK(core_editorAdd(6.0, 0.0, 1, 2, 0) < 0);
		// Copy a regular note and a marker together; their relative offset stays.
		core_editorClearSelectionStage();
		core_editorStageSelectionRange(0, 0);
		core_editorSelectStaged();
		core_editorCopyBegin();
		CHECK(core_editorCopyAddMarker(cpA));
		CHECK(core_editorCopyFinish());
		CHECK(core_editorPaste(7.0, 1, 0, 4, 2));
		CHECK(core_getLength() == 3);
		CHECK(core_editorSpamCount() == 7);
		// The note was at 1.0 s and the marker at 2.0 s, so the pasted
		// note lands at 7.0 s and the pasted marker at 8.0 s.
		CHECK(findMarkerAt(8.0, 1, 0) >= 0);
		CHECK(fvc8::dblBits(core_getNote_pos(2)) == fvc8::dblBits(7.0));
		core_clipboardClear();
		CHECK(!core_clipboardHas());
		CHECK(!core_editorPaste(10.0, 0, 0, 4, 2));
		core_editorClearSelection();
		core_editorCopyBegin();
		CHECK(!core_editorCopyFinish());
		CHECK(!core_clipboardHas());
		core_destroyChart();
		std::printf("[clipboard] spam markers copy/paste: single + group offsets, validation, undo/redo, mixed note+marker copy, clear\n");
	}


	// ---------------------------------------------------------------
	// 13. 1 billion notes/s marker: sparse pool/skip memory, unique
	//     128-bit GUID per 0.05 ms skip-group judgement, and full raw
	//     note coverage through skip-follower counts. Also checks a
	//     marker with ids above 2^31 (Haxe Int overflow boundary).
	// ---------------------------------------------------------------
	{
		core_setEditorMode(false);
		core_destroyChart();
		const uint64_t BIG_N = 200000000ull;   // 1e9 notes/s * 0.2 s
		const double BIG_STEP = 1e-9;          // 1 billion notes/s
		fvc8::SpamTrack bigTrack;
		bigTrack.basePos = 2.0; bigTrack.step = BIG_STEP; bigTrack.dur = 0.0;
		bigTrack.count = BIG_N; bigTrack.idx = 2; bigTrack.setKind(1, 1);
		const uint64_t OVF_N = 2200000000ull;  // > 2^31 notes in the marker
		fvc8::SpamTrack ovfTrack;
		ovfTrack.basePos = 10.0; ovfTrack.step = BIG_STEP; ovfTrack.dur = 0.0;
		ovfTrack.count = OVF_N; ovfTrack.idx = 1; ovfTrack.setKind(1, 0);
		CHECK(fvc8::spamTrackValid(bigTrack, true));
		CHECK(fvc8::spamTrackValid(ovfTrack, true));
		std::vector<fvc8::Note> bigRegular = {
			mk(0.5, 0.0, 0, 0, 0),
			mk(13.0, 0.0, 0, 0, 0)
		};
		std::vector<uint8_t> bigBytes;
		CHECK(fvc8::encodeFileWithTracks(bigRegular, std::vector<fvc8::SpamTrack>{ bigTrack, ovfTrack }, bigBytes));
		CHECK(bigBytes.size() < 4096u);
		{
			std::ofstream out(editPath, std::ios::binary | std::ios::trunc);
			out.write(reinterpret_cast<const char*>(bigBytes.data()), (std::streamsize)bigBytes.size());
		}
		core_loadChart(editPath.string().c_str());
		const int64_t bigTotal = (int64_t)(2ull + BIG_N + OVF_N);
		CHECK(core_getLength() == bigTotal);
		store = core_testStore();
		CHECK(store != nullptr);
		if (store) {
			uint32_t spamUnits = 0;
			bool emptyMarkers = true;
			for (const auto& u : store->units) {
				if (!u.spam) continue;
				++spamUnits;
				if (!u.notes.empty() || u.notes.capacity() != 0u) emptyMarkers = false;
			}
			CHECK(spamUnits == 2u);
			CHECK(emptyMarkers);
		}
		const int64_t bigFirstId = 1;
		const int64_t bigEndId = bigFirstId + (int64_t)BIG_N; // exclusive
		const int64_t ovfFirstId = bigEndId;
		const int64_t ovfLastId = ovfFirstId + (int64_t)OVF_N - 1;
		CHECK(ovfLastId == bigTotal - 2);
		CHECK(ovfLastId > 2147483647ll); // note ids above 2^31
		{
			double p = 0.0, d = 0.0; uint64_t k = 0;
			CHECK(core_getNoteFields(ovfLastId, p, d, k));
			CHECK(fvc8::dblBits(p) == fvc8::dblBits(fvc8::spamTrackPos(10.0, BIG_STEP, OVF_N - 1)));
			CHECK(k == kindOf(mk(0.0, 0.0, 1, 1, 0)));
			CHECK(core_getNoteFields(bigEndId - 1, p, d, k));
			CHECK(fvc8::dblBits(p) == fvc8::dblBits(fvc8::spamTrackPos(2.0, BIG_STEP, BIG_N - 1)));
		}
		// Gameplay window [2.0, 4.65] s over the 1B notes/s marker.
		const auto t0 = std::chrono::steady_clock::now();
		CHECK(core_timePrepare(2.0, 4.65, gap) == 1);
		std::vector<int64_t> emitted;
		std::set<std::pair<uint64_t, uint64_t>> guids;
		bool guidMatchesNote = true;
		while (core_timeNext()) {
			const int64_t id = core_timeId();
			emitted.push_back(id);
			const uint64_t hi = core_timeGuidHi();
			const uint64_t lo = core_timeGuidLo();
			if (hi != core_noteGuidHi(id) || lo != core_noteGuidLo(id)) guidMatchesNote = false;
			guids.insert(std::make_pair(hi, lo));
		}
		const auto t1 = std::chrono::steady_clock::now();
		CHECK(emitted.size() == 4000u);
		CHECK(emitted.front() == bigFirstId);
		// Double rounding makes the 50 us stride alternate between 50000 and
		// 50001 notes: 4000 heads, last head local 199,953,625.
		CHECK(emitted.back() == bigFirstId + 199953625ll);
		CHECK(guidMatchesNote);
		CHECK(guids.size() == emitted.size());
		CHECK(store != nullptr);
		if (store) {
			// Only the emitted head ids are tracked for the skip pass.
			CHECK(store->debugSkipBitBytes() <= 1024u * 1024u);
		}
		// Judging every emitted head resolves its 0.05 ms follower group.
		// 1 + followers must cover all 200,000,000 raw marker notes once.
		int64_t covered = 0;
		bool followerRangesOk = true;
		for (size_t ei = 0; ei < emitted.size(); ++ei) {
			const int64_t id = emitted[ei];
			core_setJudgeState(id, 3);
			const int64_t followers = core_resolveSkipFollowers(id, gap, 3);
			if (ei == 0) { if (followers != 50000) followerRangesOk = false; }
			else if (ei + 1 < emitted.size()) { if (followers < 49999 || followers > 50000) followerRangesOk = false; }
			covered += 1 + followers;
		}
		CHECK(followerRangesOk);
		CHECK(covered == (int64_t)BIG_N);
		CHECK(core_getJudgeState(bigFirstId) == 3);
		CHECK(core_getJudgeState(bigFirstId + 49999) == 3);
		CHECK(core_getJudgeState(bigFirstId + 50000) == 3);
		CHECK(core_getJudgeState(bigFirstId + 50001) == 3);
		CHECK(core_getJudgeState(bigEndId - 1) == 3);
		CHECK(core_getJudgeState(bigEndId) == 0); // second marker starts unjudged
		if (store) {
			CHECK(store->units[1].spamBlocks.size() == 1u && store->units[1].spamBlocks[0].size() == 1u);
			CHECK(store->debugSpamJudgementBytes() <= 4096u);
		}
		const auto t2 = std::chrono::steady_clock::now();
		// All groups judged: a hit search in the middle returns quickly with -1.
		const double midMs = (2.0 + 0.1) * 1000.0;
		CHECK(core_findPlayerHitNote(1, 2, midMs, 10.0, midMs - 1000.0, midMs + 1000.0, 4) == -1);
		core_clearJudgements();
		CHECK(core_getJudgeState(bigFirstId) == 0);
		// Unjudged marker: hit search skips raw followers and lands on an emitted head.
		CHECK(core_timePrepare(2.0, 4.65, gap) == 1);
		while (core_timeNext()) {}
		const int64_t hitNote = core_findPlayerHitNote(1, 2, midMs, 10.0, midMs - 1000.0, midMs + 1000.0, 4);
		CHECK(hitNote >= bigFirstId && hitNote < bigEndId);
		CHECK(std::binary_search(emitted.begin(), emitted.end(), hitNote));
		// Streaming a window inside the >2^31-id marker stays bounded as well.
		CHECK(core_timePrepare(10.0, 12.65, gap) == 1);
		uint64_t ovfEmitted = 0, ovfGuids = 0;
		std::set<std::pair<uint64_t, uint64_t>> ovfGuidSet;
		while (core_timeNext()) {
			++ovfEmitted;
			ovfGuidSet.insert(std::make_pair(core_timeGuidHi(), core_timeGuidLo()));
		}
		ovfGuids = (uint64_t)ovfGuidSet.size();
		CHECK(ovfEmitted == 44000u);
		CHECK(ovfGuids == ovfEmitted);
		if (store) {
			CHECK(store->debugSkipBitBytes() <= 1024u * 1024u);
		}
		const auto t3 = std::chrono::steady_clock::now();
		const double streamMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
		const double judgeMs = std::chrono::duration<double, std::milli>(t2 - t1).count();
		const double findMs = std::chrono::duration<double, std::milli>(t3 - t2).count();
		CHECK(streamMs < 500.0);
		CHECK(judgeMs < 500.0);
		std::printf("[density] 1e9 notes/s marker (200,000,000 raw notes): window emitted=%zu uniqueGUIDs=%zu skipMem=%zu bytes; judged groups cover=%lld/%llu raw notes, spamJudgementMem=%zu bytes; stream=%.2f ms judge=%.2f ms find=%.2f ms (100ns step, 0.05 ms skip = 50,000 notes/group)\n",
			emitted.size(), guids.size(),
			store ? store->debugSkipBitBytes() : (size_t)0,
			(long long)covered, (unsigned long long)BIG_N,
			store ? store->debugSpamJudgementBytes() : (size_t)0,
			streamMs, judgeMs, findMs);
		core_clearJudgements();
		core_destroyChart();
	}

	// ---------------------------------------------------------------
	// 12. Deterministic judgement cursor: fixed groups anchored at track
	//     index 0, independent of the render window phase.
	// ---------------------------------------------------------------
	{
		core_setEditorMode(false);
		core_destroyChart();
		const double dStep = std::ldexp(1.0, -16);
		const double dBase = 2.0;
		fvc8::SpamTrack dt;
		dt.basePos = dBase; dt.step = dStep; dt.dur = 0.0; dt.count = 10; dt.idx = 2; dt.setKind(3, 1);
		std::vector<fvc8::Note> dReg = { mk(0.5, 0.0, 0, 0, 0), mk(5.0, 0.0, 0, 0, 0) };
		std::vector<uint8_t> dBytes;
		CHECK(fvc8::encodeFileWithTracks(dReg, std::vector<fvc8::SpamTrack>{ dt }, dBytes));
		{
			std::ofstream out(editPath, std::ios::binary | std::ios::trunc);
			out.write(reinterpret_cast<const char*>(dBytes.data()), (std::streamsize)dBytes.size());
		}
		core_loadChart(editPath.string().c_str());
		CHECK(core_getLength() == 12);
		const int64_t dbFirst = 1; // one regular note before the marker
		CHECK(core_judgePrepare(dBase, gap) == 1);
		std::vector<int64_t> dHeads;
		std::vector<int64_t> dFollowers;
		std::set<std::pair<uint64_t, uint64_t>> dGuids;
		double dPrev = -1.0, dLastSpamPos = -1.0;
		bool dOrderOk = true, dGuidOk = true;
		while (core_judgeNext()) {
			const double p = core_judgePos();
			if (p > 4.0) break;
			const int64_t id = core_judgeId();
			dHeads.push_back(id);
			dFollowers.push_back(core_judgeFollowers());
			if (p < dPrev) dOrderOk = false;
			dPrev = p;
			dLastSpamPos = p;
			if (core_judgeGuidHi() != core_noteGuidHi(id) || core_judgeGuidLo() != core_noteGuidLo(id)) dGuidOk = false;
			dGuids.insert({ core_judgeGuidHi(), core_judgeGuidLo() });
			if ((uint64_t)core_judgeKind() != kindOf(mk(0.0, 0.0, 2, 3, 1))) dOrderOk = false;
		}
		CHECK(dOrderOk);
		CHECK(dGuidOk);
		CHECK(dHeads.size() == 3u);
		CHECK(dGuids.size() == dHeads.size());
		if (dHeads.size() == 3u) {
			CHECK(dHeads[0] == dbFirst && dHeads[1] == dbFirst + 4 && dHeads[2] == dbFirst + 8);
			CHECK(dFollowers[0] == 3 && dFollowers[1] == 3 && dFollowers[2] == 1);
			CHECK(fvc8::dblBits(dLastSpamPos) == fvc8::dblBits(fvc8::spamTrackPos(dBase, dStep, 8)));
		}
		// Starting inside a follower group always lands on the next fixed head.
		CHECK(core_judgePrepare(dBase + 0.5 * dStep, gap) == 1);
		CHECK(core_judgeNext() && core_judgeId() == dbFirst + 4);
		CHECK(core_judgePrepare(dBase + 4.0 * dStep, gap) == 1);
		CHECK(core_judgeNext() && core_judgeId() == dbFirst + 4);
		CHECK(core_judgePrepare(dBase + 4.5 * dStep, gap) == 1);
		CHECK(core_judgeNext() && core_judgeId() == dbFirst + 8);
		// Followers resolve only within their own fixed group.
		core_clearJudgements();
		CHECK(core_judgePrepare(dBase, gap) == 1);
		int64_t dCovered = 0;
		int64_t dHeadCount = 0;
		while (core_judgeNext()) {
			if (core_judgePos() > 4.0) break;
			const int64_t id = core_judgeId();
			core_setJudgeState(id, 1);
			const int64_t f = core_judgeResolveFollowers(id, gap, 1);
			CHECK(f == core_judgeFollowers());
			dCovered += 1 + f;
			++dHeadCount;
		}
		CHECK(dHeadCount == 3);
		CHECK(dCovered == 10);
		for (int64_t i = 0; i < 10; ++i) CHECK(core_getJudgeState(dbFirst + i) == 1);
		CHECK(core_getJudgeState(0) == 0 && core_getJudgeState(11) == 0);
		// Hit test never returns a skipped follower; it lands on a fixed head.
		core_clearJudgements();
		const double hitMs = (dBase + 5.0 * dStep) * 1000.0;
		const int64_t noFollowerHit = core_findPlayerHitNote(1, 2, hitMs, 0.02, 0.0, 100000.0, 4);
		const int64_t judgeHit = core_judgeFindPlayerHit(1, 2, hitMs, 0.02, 4);
		CHECK(noFollowerHit == dbFirst + 4);
		CHECK(judgeHit == noFollowerHit);
		CHECK(core_judgeFindPlayerHit(1, 2, (dBase + 1.0 * dStep) * 1000.0, 0.02, 4) == dbFirst);
		core_clearJudgements();
	}
	// ---------------------------------------------------------------
	// 13. Overlapping non-aligned spam markers on different columns:
	//     new marker starts at the clicked position, not the old chord base.
	// ---------------------------------------------------------------
	{
		core_setEditorMode(false);
		core_destroyChart();
		std::vector<fvc8::Note> oReg = { mk(0.5, 0.0, 0, 0, 0), mk(5.0, 0.0, 0, 0, 0) };
		std::vector<uint8_t> oBytes;
		CHECK(fvc8::encodeFile(oReg, oBytes));
		{
			std::ofstream out(editPath, std::ios::binary | std::ios::trunc);
			out.write(reinterpret_cast<const char*>(oBytes.data()), (std::streamsize)oBytes.size());
		}
		const double oStep = std::ldexp(1.0, -16);
		const double oABase = 2.0;
		const double oCBase = 2.02;
		const double oACount = 4000.0;
		const double oCCount = 2000.0;
		core_setEditorMode(true);
		core_loadChart(editPath.string().c_str());
		CHECK(core_getLength() == 2);
		const int64_t oA = core_editorSpamAdd(oABase, oStep, 0.0, oACount, 0, 0, 0);
		const int64_t oB = core_editorSpamAdd(oABase, oStep, 0.0, oACount, 1, 1, 1);
		const int64_t oC = core_editorSpamAdd(oCBase, oStep, 0.0, oCCount, 2, 2, 2);
		CHECK(oA > 0 && oB > 0 && oC > 0);
		CHECK(core_editorSpamCount() == 3);
		// New marker base is the clicked time, not the chord base below it.
		auto markerBaseById = [&](int64_t mid) -> double {
			for (int32_t i = 0; i < core_editorSpamCount(); ++i)
				if (core_editorSpamIdAt(i) == mid) return core_editorSpamBasePosAt(i);
			return 0.0;
		};
		CHECK(fvc8::dblBits(markerBaseById(oC)) == fvc8::dblBits(oCBase));
		CHECK(fvc8::dblBits(markerBaseById(oA)) == fvc8::dblBits(oABase));
		// Same-column overlap is still rejected.
		CHECK(core_editorSpamAdd(oCBase, oStep, 0.0, oCCount, 0, 0, 0) < 0);
		CHECK(core_editorSpamAdd(oCBase, oStep, 0.0, oCCount, 1, 1, 1) < 0);
		CHECK(core_editorSpamCount() == 3);
		CHECK(core_saveChart());
		core_destroyChart();
		// Reopen in gameplay: one connected spam unit with 3 time-ordered tracks.
		core_setEditorMode(false);
		core_loadChart(editPath.string().c_str());
		const int64_t oTotal = 2 + (int64_t)oACount + (int64_t)oACount + (int64_t)oCCount;
		CHECK(core_getLength() == oTotal);
		ShardedNoteStore* oStore = core_testStore();
		CHECK(oStore != nullptr && oStore->units.size() == 3u);
		if (oStore && oStore->units.size() == 3u) {
			const auto& oUnit = oStore->units[1];
			CHECK(oUnit.spam && oUnit.spamTracks.size() == 3u);
			CHECK(oUnit.spamTracks[0].idx == 0u && oUnit.spamTracks[0].lane() == 0u);
			CHECK(oUnit.spamTracks[1].idx == 1u && oUnit.spamTracks[1].lane() == 1u);
			CHECK(oUnit.spamTracks[2].idx == 2u && oUnit.spamTracks[2].lane() == 2u);
			CHECK(fvc8::dblBits(oUnit.spamTracks[2].basePos) == fvc8::dblBits(oCBase));
			double prevP = -1.0;
			bool orderOk = true;
			for (int64_t local = 0; local < (int64_t)oUnit.noteCount; ++local) {
				const double p = ShardedNoteStore::unitPosAtLocal(oUnit, (uint64_t)local);
				if (p < prevP) orderOk = false;
				prevP = p;
			}
			CHECK(orderOk);
			CHECK(fvc8::dblBits(ShardedNoteStore::unitLastPosOf(oUnit)) == fvc8::dblBits(fvc8::spamTrackLastPos(oUnit.spamTracks[0])));
		}
		// Judge cursor walks every track's fixed groups in time order.
		core_clearJudgements();
		CHECK(core_judgePrepare(2.0, gap) == 1);
		std::vector<std::pair<uint64_t, int64_t>> oHeads;
		double oPrev = -1.0;
		bool oOrder = true;
		while (core_judgeNext()) {
			const double p = core_judgePos();
			if (p > 3.0) break;
			oHeads.push_back({ fvc8::dblBits(p), core_judgeId() });
			if (p < oPrev) oOrder = false;
			oPrev = p;
		}
		CHECK(oOrder);
		const size_t oExpectHeads = 2u * (size_t)((4000u + 3u) / 4u) + (size_t)((2000u + 3u) / 4u);
		CHECK(oHeads.size() == oExpectHeads);
		int64_t oCovered = 0;
		CHECK(core_judgePrepare(2.0, gap) == 1);
		while (core_judgeNext()) {
			if (core_judgePos() > 3.0) break;
			const int64_t id = core_judgeId();
			core_setJudgeState(id, 1);
			oCovered += 1 + core_judgeResolveFollowers(id, gap, 1);
		}
		CHECK(oCovered == (int64_t)oACount + (int64_t)oACount + (int64_t)oCCount);
		// Starting mid-overlap matches the canonical stream suffix.
		const double oMid = 2.005;
		std::vector<int64_t> oSuffix;
		for (const auto& h : oHeads)
			if (fvc8::bitsDbl(h.first) >= oMid) oSuffix.push_back(h.second);
		CHECK(core_judgePrepare(oMid, gap) == 1);
		std::vector<int64_t> oMidHeads;
		while (core_judgeNext()) {
			if (core_judgePos() > 3.0) break;
			oMidHeads.push_back(core_judgeId());
		}
		CHECK(oMidHeads == oSuffix);
		// Hit search returns a canonical head of the overlapping track.
		core_clearJudgements();
		const double oHitMs = (oCBase + 1.0 * oStep) * 1000.0;
		const int64_t oHit = core_judgeFindPlayerHit(2, 2, oHitMs, 0.02, 4);
		CHECK(oHit >= 0);
		bool hitIsHead = false;
		for (const auto& h : oHeads) if (h.second == oHit) { hitIsHead = true; break; }
		CHECK(hitIsHead);
		CHECK(fvc8::dblBits(core_getNote_pos(oHit)) == fvc8::dblBits(oCBase));
		core_clearJudgements();
		core_destroyChart();
		std::printf("[overlap] non-aligned markers on distinct columns: clicked base preserved, one 3-track unit, %zu canonical heads covering %lld raw notes, canonical mid-start stream match\n",
			oHeads.size(), (long long)oCovered);
	}

	// ---------------------------------------------------------------
	// 13b. Non-aligned same-step overlap with two counts above 2^31.
	// ---------------------------------------------------------------
	{
		core_setEditorMode(false);
		core_destroyChart();
		std::vector<fvc8::Note> bReg = { mk(0.5, 0.0, 0, 0, 0), mk(5.0, 0.0, 0, 0, 0) };
		std::vector<uint8_t> bBytes;
		CHECK(fvc8::encodeFile(bReg, bBytes));
		{
			std::ofstream out(editPath, std::ios::binary | std::ios::trunc);
			out.write(reinterpret_cast<const char*>(bBytes.data()), (std::streamsize)bBytes.size());
		}
		core_loadChart(editPath.string().c_str());
		const double bStep = 1.0e-6;
		const double bBase = 2.0;
		const uint64_t bACount = 2200000000ull; // > 2^31
		const uint64_t bBCount = 2300000000ull; // > 2^31; different count => non-aligned
		const int64_t bTotal = (int64_t)(bACount + bBCount);
		fvc8::SpamTrack bA, bB;
		bA.basePos = bBase; bA.step = bStep; bA.dur = 0.0; bA.count = bACount; bA.idx = 0; bA.setKind(0, 0);
		bB.basePos = bBase; bB.step = bStep; bB.dur = 0.0; bB.count = bBCount; bB.idx = 1; bB.setKind(2, 1);
		CHECK(fvc8::spamTrackValid(bA, false) && fvc8::spamTrackValid(bB, false));
		ShardedNoteStore* bStore = core_testStore();
		CHECK(bStore != nullptr);
		if (bStore != nullptr) {
			CHECK(bStore->adoptChart(std::vector<ChartNote>(), std::vector<fvc8::SpamTrack>{ bA, bB }));
			CHECK(core_getLength() == bTotal);
			CHECK(bStore->units.size() == 1u);
			if (bStore->units.size() == 1u) {
				const auto& u = bStore->units[0];
				CHECK(u.spam && u.spamTracks.size() == 2u && !u.spamAligned);
				CHECK((int64_t)u.noteCount == bTotal);
			}
			auto checkNote = [&](int64_t id, bool wantB, uint64_t noteIdx) {
				double p = 0.0, d = 0.0; uint64_t k = 0;
				CHECK(core_getNoteFields(id, p, d, k));
				const uint32_t lane = wantB ? 1u : 0u;
				const uint32_t type = wantB ? 2u : 0u;
				const uint32_t idx = wantB ? 1u : 0u;
				CHECK(k == kindOf(mk(0.0, 0.0, idx, type, lane)));
				CHECK(fvc8::dblBits(p) == fvc8::dblBits(fvc8::spamTrackPos(bBase, bStep, noteIdx)));
				CHECK(d == 0.0);
			};
			// Both tracks pass INT32_MAX; local ids cross 2^32.
			const uint64_t bHalf = 1ull << 31;
			checkNote((int64_t)(2ull * bHalf), false, bHalf);
			checkNote((int64_t)(2ull * bHalf + 1ull), true, bHalf);
			CHECK(2ull * bHalf >= 4294967296ull);
			// Last pair at the shorter track's end, then B alone past it.
			const int64_t bPairLast = (int64_t)(2ull * (bACount - 1ull));
			checkNote(bPairLast, false, bACount - 1ull);
			checkNote(bPairLast + 1, true, bACount - 1ull);
			checkNote(bPairLast + 2, true, bACount);
			checkNote(bTotal - 1, true, bBCount - 1ull);
			// Judge/hit state updates use the non-aligned fast path past 2^31.
			core_clearJudgements();
			core_setJudgeState(bPairLast + 2, 1);
			core_setHitFlag(bPairLast + 2, true);
			CHECK(core_getJudgeState(bPairLast + 2) == 3);
			CHECK(core_getHitFlag(bPairLast + 2));
			CHECK(core_getJudgeState(bPairLast + 1) == 0);
			CHECK(core_getJudgeState(bTotal - 1) == 0);
			// Judge heads past 2^32 on both tracks resolve followers in-track.
			core_clearJudgements();
			const double bGap = 0.00005;
			const uint64_t bG = ShardedNoteStore::spamGroupSize(bStep, bGap);
			const uint64_t bHeadN = (bHalf / bG + 1ull) * bG;
			CHECK(bHeadN > bHalf && bHeadN < bACount);
			const double bHeadPos = fvc8::spamTrackPos(bBase, bStep, bHeadN);
			CHECK(core_judgePrepare(bHeadPos, bGap) == 1);
			const int64_t bHeadA = (int64_t)(2ull * bHeadN);
			const int64_t bHeadB = bHeadA + 1;
			CHECK(bHeadA > 4294967295ll && bHeadB > 4294967295ll);
			CHECK(core_judgeNext());
			CHECK(core_judgeId() == bHeadA);
			CHECK(fvc8::dblBits(core_judgePos()) == fvc8::dblBits(bHeadPos));
			CHECK(core_judgeFollowers() == bG - 1ull);
			core_setJudgeState(bHeadA, 1);
			CHECK(core_judgeResolveFollowers(bHeadA, bGap, 1) == (int64_t)(bG - 1ull));
			CHECK(core_getJudgeState(bHeadA + 2) == 1); // A follower n+1
			CHECK(core_getJudgeState(bHeadA + 3) == 0); // B follower n+1 not yet resolved
			CHECK(core_judgeNext());
			CHECK(core_judgeId() == bHeadB);
			CHECK(fvc8::dblBits(core_judgePos()) == fvc8::dblBits(bHeadPos));
			core_setJudgeState(bHeadB, 1);
			CHECK(core_judgeResolveFollowers(bHeadB, bGap, 1) == (int64_t)(bG - 1ull));
			CHECK(core_getJudgeState(bHeadB + 2) == 1); // B follower n+1
			// Time window past 2^32 emits the same head.
			CHECK(core_timePrepare(bHeadPos, bHeadPos + bG * bStep * 0.5, bGap) == 1);
			bool bSawHeadA = false;
			while (core_timeNext()) {
				if (core_timeId() == bHeadA) bSawHeadA = true;
			}
			CHECK(bSawHeadA);
			std::printf("[overlap>2^31] same-step non-aligned tracks counts=%llu,%llu total=%lld, heads past 2^32 ok\n",
				(unsigned long long)bACount, (unsigned long long)bBCount, (long long)bTotal);
		}
		core_clearJudgements();
		core_destroyChart();
	}

	// ---------------------------------------------------------------
	// 13c. Lowest editor density 2^2 notes/s (step 0.25 s) round-trips.
	// ---------------------------------------------------------------
	{
		core_setEditorMode(false);
		core_destroyChart();
		std::vector<fvc8::Note> lReg = { mk(0.5, 0.0, 0, 0, 0), mk(5.0, 0.0, 0, 0, 0) };
		std::vector<uint8_t> lBytes;
		CHECK(fvc8::encodeFile(lReg, lBytes));
		{
			std::ofstream out(editPath, std::ios::binary | std::ios::trunc);
			out.write(reinterpret_cast<const char*>(lBytes.data()), (std::streamsize)lBytes.size());
		}
		core_setEditorMode(true);
		core_loadChart(editPath.string().c_str());
		const int64_t lId = core_editorSpamAdd(1.0, 0.25, 0.0, 8.0, 0, 0, 1);
		CHECK(lId > 0);
		CHECK(core_saveChart());
		core_destroyChart();
		core_setEditorMode(false);
		core_loadChart(editPath.string().c_str());
		CHECK(core_getLength() == 10);
		ShardedNoteStore* lStore = core_testStore();
		CHECK(lStore != nullptr && lStore->units.size() == 3u);
		core_clearJudgements();
		CHECK(core_timePrepare(1.0, 3.0, gap) == 1);
		int lEmitted = 0;
		double lPrev = -1.0;
		bool lOrder = true;
		while (core_timeNext()) {
			const int64_t lid = core_timeId();
			if (lid >= 1 && lid < 9) {
				++lEmitted;
				if (core_timePos() <= lPrev) lOrder = false;
				lPrev = core_timePos();
			}
		}
		CHECK(lEmitted == 8 && lOrder);
		CHECK(core_judgePrepare(1.0, gap) == 1);
		int lHeads = 0;
		bool lJudgeOk = true;
		while (core_judgeNext()) {
			if (core_judgePos() > 3.0) break;
			const int64_t lid = core_judgeId();
			if (lid >= 1 && lid < 9) {
				++lHeads;
				if (core_judgeFollowers() != 0) lJudgeOk = false;
			}
		}
		CHECK(lHeads == 8 && lJudgeOk);
		core_clearJudgements();
		core_destroyChart();
		std::printf("[density-low] 2^2 notes/s marker (step 0.25 s, 8 notes) round-trips and streams 8 notes/heads\n");
	}

	// ---------------------------------------------------------------
	// 14. Skipped-note alpha counts split across aligned chord lanes.
	// ---------------------------------------------------------------
	{
		core_setEditorMode(false);
		core_destroyChart();
		const double cStep = std::ldexp(1.0, -16);
		const double cBase = 2.0;
		fvc8::SpamTrack c0, c1;
		c0.basePos = cBase; c0.step = cStep; c0.dur = 0.0; c0.count = 64; c0.idx = 0; c0.setKind(0, 0);
		c1.basePos = cBase; c1.step = cStep; c1.dur = 0.0; c1.count = 64; c1.idx = 3; c1.setKind(2, 1);
		std::vector<fvc8::Note> cReg = { mk(0.5, 0.0, 0, 0, 0), mk(5.0, 0.0, 0, 0, 0) };
		std::vector<uint8_t> cBytes;
		CHECK(fvc8::encodeFileWithTracks(cReg, std::vector<fvc8::SpamTrack>{ c0, c1 }, cBytes));
		{
			std::ofstream out(editPath, std::ios::binary | std::ios::trunc);
			out.write(reinterpret_cast<const char*>(cBytes.data()), (std::streamsize)cBytes.size());
		}
		core_loadChart(editPath.string().c_str());
		CHECK(core_getLength() == 2 + 64 + 64);
		CHECK(core_timePrepare(cBase, cBase + 64.0 * cStep + 0.001, gap) == 1);
		int64_t splitHeadId = -1, splitLane0 = -1, splitLane1 = -1;
		int splitGroups = -1;
		bool splitOk = true;
		while (core_timeNext()) {
			if (core_timeSkipLo() >= 0 && splitHeadId < 0) {
				splitHeadId = core_timeId();
				splitGroups = core_timeSkipGroupCount();
				for (int g = 0; g < splitGroups; ++g) {
					const int lane = core_timeSkipGroupLane(g);
					const int idx = core_timeSkipGroupIndex(g);
					const int type = core_timeSkipGroupType(g);
					const int64_t notes = core_timeSkipGroupNotes(g);
					if (lane == 0 && idx == 0 && type == 0 && splitLane0 < 0) splitLane0 = notes;
					else if (lane == 1 && idx == 3 && type == 2 && splitLane1 < 0) splitLane1 = notes;
					else splitOk = false;
				}
			}
		}
		CHECK(splitHeadId == 2);
		CHECK(splitGroups == 2);
		CHECK(splitLane0 == 3);
		CHECK(splitLane1 == 3);
		CHECK(splitOk);
		std::printf("[chord-alpha] aligned 2-track chord: skip range head=%lld groups=%d lane0=%lld lane1=%lld (each lane gets its 3 skipped notes)\n",
			(long long)splitHeadId, splitGroups, (long long)splitLane0, (long long)splitLane1);
		core_clearJudgements();
		core_destroyChart();
	}

	// ---------------------------------------------------------------
	// 17. Opponent-lane spam marker overlapping player notes on other
	//     columns: encode/decode, time stream, judge stream, skip ranges,
	//     bounds, save/load, and editor marker paste over player holds.
	// ---------------------------------------------------------------
	{
		core_setEditorMode(false);
		core_destroyChart();
		const double mxStep = std::ldexp(1.0, -16);
		fvc8::SpamTrack mxTrack;
		mxTrack.basePos = 2.0;
		mxTrack.step = mxStep;
		mxTrack.dur = 0.0;
		mxTrack.count = 65536; // span 2.0 .. 2.9999847
		mxTrack.idx = 4;
		mxTrack.setKind(0, 0); // opponent lane column 4
		const double mxLast = fvc8::spamTrackLastPos(mxTrack);
		std::vector<fvc8::Note> mxReg = {
			mk(1.5, 0.0, 0, 1, 1),
			mk(2.0, 0.25, 0, 1, 1),
			mk(2.1, 0.30, 0, 1, 1),
			mk(2.3, 0.30, 1, 1, 1),
			mk(2.6, 0.30, 0, 1, 1),
			mk(2.9, 0.30, 0, 1, 1),
			mk(3.0, 0.25, 0, 1, 1)
		};
		std::vector<uint8_t> mxBytes;
		CHECK(fvc8::encodeFileWithTracks(mxReg, std::vector<fvc8::SpamTrack>{ mxTrack }, mxBytes));
		{
			std::vector<fvc8::Note> decNotes;
			std::vector<fvc8::SpamTrack> decTracks;
			CHECK(fvc8::decodeFileCompact(mxBytes.data(), mxBytes.size(), decNotes, decTracks));
			CHECK(decNotes.size() == mxReg.size());
			CHECK(decTracks.size() == 1u);
			if (decTracks.size() == 1u) CHECK(decTracks[0].count == mxTrack.count);
			std::vector<fvc8::Note> full;
			CHECK(fvc8::decodeFile(mxBytes.data(), mxBytes.size(), full));
			CHECK(full.size() == mxTrack.count + mxReg.size());
			bool sorted = true;
			for (size_t i = 1; i < full.size(); ++i)
				if (full[i].pos < full[i - 1].pos) { sorted = false; break; }
			CHECK(sorted);
		}
		{
			std::ofstream out(editPath, std::ios::binary | std::ios::trunc);
			out.write(reinterpret_cast<const char*>(mxBytes.data()), (std::streamsize)mxBytes.size());
		}
		core_loadChart(editPath.string().c_str());
		const int64_t mxTotal = (int64_t)(mxTrack.count + mxReg.size());
		CHECK(core_getLength() == mxTotal);
		std::vector<uint8_t> holdId(3, 0);
		std::vector<int64_t> holdIds;
		for (int64_t id = 0; id < mxTotal; ++id) {
			double p = 0.0, d = 0.0; uint64_t k = 0;
			CHECK(core_getNoteFields(id, p, d, k));
			if ((k & 0xFFu) == 1u) { holdIds.push_back(id); holdId[0] = 1; }
		}
		CHECK(holdIds.size() == mxReg.size());
		auto containsHoldId = [&](int64_t lo, int64_t hi) -> bool {
			for (int64_t id : holdIds) if (id >= lo && id <= hi) return true;
			return false;
		};
		CHECK(core_timePrepare(1.0, 3.5, gap) == 1);
		double prevPos = -1.0;
		bool monoTime = true;
		bool allHoldsEmitted = true;
		bool skipClean = true;
		bool skipGroupsMatch = true;
		for (const fvc8::Note& rn : mxReg) {
			(void)rn;
		}
		std::vector<uint8_t> holdSeen(mxReg.size(), 0);
		while (core_timeNext()) {
			const double tp = core_timePos();
			if (tp < prevPos) monoTime = false;
			prevPos = tp;
			const uint64_t tk = core_timeKind();
			if ((tk & 0xFFu) == 1u) {
				for (size_t r = 0; r < mxReg.size(); ++r) {
					if (fvc8::dblBits(tp) == fvc8::dblBits(mxReg[r].pos)
							&& tk == (uint64_t)(((uint64_t)mxReg[r].idx << 32) | mxReg[r].kindLo)) {
						holdSeen[r] = 1;
					}
				}
			}
			const int64_t slo = core_timeSkipLo();
			const int64_t shi = core_timeSkipHi();
			if (slo >= 0 && shi >= slo) {
				if (containsHoldId(slo, shi)) skipClean = false;
				int64_t sum = 0;
				for (int g = 0; g < core_timeSkipGroupCount(); ++g)
					sum += core_timeSkipGroupNotes(g);
				if (sum != shi - slo + 1) skipGroupsMatch = false;
			}
		}
		for (uint8_t seen : holdSeen) if (!seen) allHoldsEmitted = false;
		CHECK(monoTime);
		CHECK(allHoldsEmitted);
		CHECK(skipClean);
		CHECK(skipGroupsMatch);
		// Bounds land on the correct time-ordered ids inside the mixed span.
		const int64_t lb23 = core_lowerBoundPos(2.3);
		CHECK(lb23 >= 0 && lb23 < mxTotal);
		CHECK(fvc8::dblBits(core_getNote_pos(lb23)) == fvc8::dblBits(2.3));
		CHECK(core_kindLane(core_getNote_kind(lb23)) == 1);
		const int64_t ub23 = core_upperBoundPos(2.3);
		CHECK(ub23 > lb23 && ub23 < mxTotal);
		CHECK(core_getNote_pos(ub23) > 2.3);
		const int64_t lb30 = core_lowerBoundPos(3.0);
		CHECK(lb30 >= 0 && lb30 < mxTotal);
		CHECK(fvc8::dblBits(core_getNote_pos(lb30)) == fvc8::dblBits(3.0));
		CHECK(core_kindLane(core_getNote_kind(lb30)) == 1);
		// Judge stream emits every regular hold between the spam heads in order.
		CHECK(core_judgePrepare(1.0, gap) == 1);
		double prevJudgePos = -1.0;
		bool monoJudge = true;
		int judgeHolds = 0;
		int64_t lastHoldJudgeId = -1;
		for (int i = 0; i < (int)(mxTrack.count + mxReg.size()) && core_judgeNext(); ++i) {
			const double jp = core_judgePos();
			if (jp < prevJudgePos) monoJudge = false;
			prevJudgePos = jp;
			const uint64_t jk = core_judgeKind();
			if (core_kindLane(jk) == 1) { ++judgeHolds; lastHoldJudgeId = core_judgeId(); }
		}
		CHECK(monoJudge);
		CHECK(judgeHolds == (int)mxReg.size());
		CHECK(lastHoldJudgeId >= 0);
		const int64_t hit23 = core_judgeFindPlayerHit(1, 1, 2300.0, 50.0, 4);
		CHECK(hit23 == lb23);
		// A player hold inside the mixed span sees the next same-index regular
		// hold, not only the spam track descriptor.
		const int64_t hold21 = core_lowerBoundPos(2.1);
		CHECK(fvc8::dblBits(core_getNote_pos(hold21)) == fvc8::dblBits(2.1));
		CHECK(core_kindLane(core_getNote_kind(hold21)) == 1);
		const double holdThr = core_holdThreshold(hold21, 1000.0, 0.0, 50.0, 10.0, 100.0);
		CHECK(std::fabs(holdThr - 490.0) < 1e-6);
		// Save keeps one compact marker + all regular notes; reload order matches.
		std::vector<std::pair<double, uint64_t>> beforeEvents;
		core_timePrepare(1.0, 3.5, gap);
		while (core_timeNext()) beforeEvents.push_back({ core_timePos(), core_timeKind() });
		CHECK(core_saveChart());
		{
			std::vector<uint8_t> savedBytes;
			std::ifstream in(editPath, std::ios::binary | std::ios::ate);
			const std::streamsize sz = in.tellg();
			in.seekg(0, std::ios::beg);
			savedBytes.resize((size_t)sz);
			in.read(reinterpret_cast<char*>(savedBytes.data()), sz);
			std::vector<fvc8::Note> dn;
			std::vector<fvc8::SpamTrack> dt;
			CHECK(fvc8::decodeFileCompact(savedBytes.data(), savedBytes.size(), dn, dt));
			CHECK(dn.size() == mxReg.size());
			CHECK(dt.size() == 1u);
		}
		core_destroyChart();
		core_loadChart(editPath.string().c_str());
		CHECK(core_getLength() == mxTotal);
		std::vector<std::pair<double, uint64_t>> afterEvents;
		core_timePrepare(1.0, 3.5, gap);
		while (core_timeNext()) afterEvents.push_back({ core_timePos(), core_timeKind() });
		CHECK(beforeEvents.size() == afterEvents.size());
		bool sameOrder = beforeEvents.size() == afterEvents.size();
		for (size_t i = 0; sameOrder && i < beforeEvents.size(); ++i) {
			if (fvc8::dblBits(beforeEvents[i].first) != fvc8::dblBits(afterEvents[i].first)
					|| beforeEvents[i].second != afterEvents[i].second) sameOrder = false;
		}
		CHECK(sameOrder);
		// Editor: marker stays separate; other-column note add/paste allowed,
		// same-column interior note rejected.
		core_setEditorMode(true);
		core_destroyChart();
		core_loadChart(editPath.string().c_str());
		CHECK(core_getLength() == (int64_t)mxReg.size());
		CHECK(core_editorSpamCount() == 1);
		CHECK(core_editorAdd(2.3, 0.0, 4, 0, 0) < 0);
		CHECK(core_editorAdd(4.1, 0.2, 0, 1, 1) >= 0);
		CHECK(core_editorAdd(4.5, 0.2, 1, 1, 1) >= 0);
		CHECK(core_editorAdd(4.9, 0.2, 0, 1, 1) >= 0);
		const int64_t mxMarkerId = core_editorSpamIdAt(0);
		core_editorCopyBegin();
		CHECK(core_editorCopyAddMarker(mxMarkerId));
		CHECK(core_editorCopyFinish());
		CHECK(core_editorPaste(4.0, 0, 0, 4, 2));
		CHECK(core_editorSpamCount() == 2);
		CHECK(core_saveChart());
		core_setEditorMode(false);
		core_destroyChart();
		core_loadChart(editPath.string().c_str());
		CHECK(core_getLength() == (int64_t)(mxReg.size() + 3 + mxTrack.count * 2));
		CHECK(core_timePrepare(4.0, 5.0, gap) == 1);
		int pastedHolds = 0;
		bool pastedTimeOk = true;
		double prevPasted = -1.0;
		while (core_timeNext()) {
			const double tp = core_timePos();
			if (tp < prevPasted) pastedTimeOk = false;
			prevPasted = tp;
			if (core_kindLane(core_timeKind()) == 1 && tp >= 4.099 && tp <= 4.101) ++pastedHolds;
			if (core_kindLane(core_timeKind()) == 1 && tp >= 4.499 && tp <= 4.501) ++pastedHolds;
			if (core_kindLane(core_timeKind()) == 1 && tp >= 4.899 && tp <= 4.901) ++pastedHolds;
		}
		CHECK(pastedTimeOk);
		CHECK(pastedHolds == 3);
		// insertNoteAtId inside a marker span keeps the marker compact.
		const int64_t insAnchor = core_lowerBoundPos(2.4);
		CHECK(insAnchor >= 0 && insAnchor < core_getLength());
		const int64_t insId = core_insertNoteAtId(insAnchor, 2.45, 0.1, 2, 1, 1);
		CHECK(insId >= 0);
		CHECK(fvc8::dblBits(core_getNote_pos(insId)) == fvc8::dblBits(2.45));
		CHECK(core_kindLane(core_getNote_kind(insId)) == 1);
		CHECK(core_getLength() == (int64_t)(mxReg.size() + 3 + mxTrack.count * 2 + 1));
		CHECK(core_saveChart());
		{
			std::vector<uint8_t> savedBytes;
			std::ifstream in(editPath, std::ios::binary | std::ios::ate);
			const std::streamsize sz = in.tellg();
			in.seekg(0, std::ios::beg);
			savedBytes.resize((size_t)sz);
			in.read(reinterpret_cast<char*>(savedBytes.data()), sz);
			std::vector<fvc8::Note> dn;
			std::vector<fvc8::SpamTrack> dt;
			CHECK(fvc8::decodeFileCompact(savedBytes.data(), savedBytes.size(), dn, dt));
			CHECK(dt.size() == 2u);
			CHECK(dn.size() == mxReg.size() + 4);
			if (dt.size() == 2u) CHECK(dt[0].count == mxTrack.count && dt[1].count == mxTrack.count);
		}
		std::printf("[mixed] opponent marker overlapping player holds on other columns: encode/decode, 7 holds emitted, skip ranges stay spam-only, judge holds=%d, bounds/order/save/load, editor add+paste\n", judgeHolds);
		core_destroyChart();
	}

	cleanup();
	std::printf("simulate_spam_jack: %d checks, %d failures\n", gChecks, gFailures);
	return gFailures == 0 ? 0 : 1;
}
