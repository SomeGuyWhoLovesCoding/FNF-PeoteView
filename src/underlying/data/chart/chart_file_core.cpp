#include <fstream>
#include <cmath>
#include <vector>
#include <string>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <mutex>
#include <shared_mutex>
#include <algorithm>
#include <unordered_map>
#include <thread>
#include <condition_variable>
#include <memory>

#include <atomic>
#include <exception>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#undef NOMINMAX
#else
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include <fcntl.h>
#include <unistd.h>
#endif
#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#endif

#include "./include/chart_format.h"

#ifndef CHART_FILE_NO_TRANSPILER
#include "./include/rapidjson/document.h"
#include "./include/rapidjson/istreamwrapper.h"
#include "./include/rapidjson/ostreamwrapper.h"
#include "./include/rapidjson/prettywriter.h"
#include "./include/rapidjson/error/en.h"
#endif

#if defined(_MSC_VER)
#define FVC_HOT_INLINE __forceinline
#else
#define FVC_HOT_INLINE inline
#endif

#if !defined(FVC_EDIT_NO_SSE2) && (defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2))
#define FVC_EDIT_SSE2 1
#include <emmintrin.h>
#else
#define FVC_EDIT_SSE2 0
#endif

static inline int fvc_ctz64(uint64_t x) {
#if defined(_MSC_VER) && !defined(__clang__)
	unsigned long bit = 0;
	_BitScanForward64(&bit, x);
	return (int)bit;
#else
	return __builtin_ctzll(x);
#endif
}

template <class MainFn, class WorkerFn>
static void chart_dual_run(MainFn&& mainFn, WorkerFn&& workerFn) {
	std::exception_ptr workerErr;
	std::thread worker;
	try {
		worker = std::thread([&workerFn, &workerErr]() {
			try { workerFn(); } catch (...) { workerErr = std::current_exception(); }
		});
	} catch (...) {
		workerFn();
		mainFn();
		return;
	}
	try { mainFn(); }
	catch (...) { worker.join(); throw; }
	worker.join();
	if (workerErr) std::rethrow_exception(workerErr);
}

class BitArray {
	std::vector<uint8_t> data;
	size_t count = 0;
	size_t ones = 0;
public:
	void init(size_t n) {
		count = n;
		ones = 0;
		data.assign((n + 7) / 8, 0);
	}
	bool get(size_t i) const {
		if (i >= count) return false;
		return (data[i >> 3] >> (i & 7)) & 1;
	}
	void set(size_t i, bool val) {
		if (i >= count) return;
		const uint8_t mask = (uint8_t)(1u << (i & 7));
		const bool was = (data[i >> 3] & mask) != 0;
		if (was == val) return;
		if (val) { data[i >> 3] |= mask; ++ones; }
		else { data[i >> 3] &= (uint8_t)~mask; --ones; }
	}
	void insert(size_t i, bool val) {
		if (i > count) i = count;
		const size_t newCount = count + 1;
		const size_t newBytes = (newCount + 7) / 8;
		if (data.size() < newBytes) data.push_back(0);
		if (ones == 0) {
			count = newCount;
			if (val) { data[i >> 3] |= (uint8_t)(1u << (i & 7)); ++ones; }
			return;
		}
		const size_t startByte = i >> 3;
		const size_t endByte = (count >> 3) + 1;
		for (size_t b = endByte; b-- > startByte + 1;) {
			data[b] = (uint8_t)((data[b] << 1) | ((data[b - 1] >> 7) & 1u));
		}
		const uint8_t shift = (uint8_t)(i & 7);
		const uint8_t lo = data[startByte] & (uint8_t)((1u << shift) - 1);
		const uint8_t hi = (uint8_t)(data[startByte] >> shift);
		data[startByte] = (uint8_t)(lo
			| ((uint8_t)(val ? 1u : 0u) << shift)
			| (uint8_t)(hi << 1));
		if (val) ++ones;
		count = newCount;
	}
	void insertRun(size_t i, size_t n) {
		if (n == 0) return;
		if (i > count) i = count;
		const size_t newCount = count + n;
		const size_t newBytes = (newCount + 7) / 8;
		if (data.size() < newBytes) data.resize(newBytes, 0);
		if (ones != 0) {
			for (size_t b = count; b-- > i;) {
				const bool was = (data[b >> 3] >> (b & 7)) & 1;
				const size_t d = b + n;
				const uint8_t mask = (uint8_t)(1u << (d & 7));
				if (was) data[d >> 3] |= mask;
				else data[d >> 3] &= (uint8_t)~mask;
			}
			for (size_t b = i; b < i + n; ++b)
				data[b >> 3] &= (uint8_t)~(1u << (b & 7));
		}
		count = newCount;
	}
	void erase(size_t i) {
		if (i >= count) return;
		if (ones == 0) {
			--count;
			if (count % 8 == 0 && !data.empty()) data.pop_back();
			return;
		}
		const bool removed = get(i);
		const size_t startByte = i >> 3;
		const size_t endByte = (count + 7) >> 3;
		const uint8_t shift = (uint8_t)(i & 7);
		const uint8_t nextBit0 = (startByte + 1 < endByte)
			? (uint8_t)(data[startByte + 1] << 7) : 0;
		for (size_t b = startByte + 1; b < endByte; ++b) {
			const uint8_t carry = (b + 1 < endByte) ? (uint8_t)(data[b + 1] << 7) : 0;
			data[b] = (uint8_t)((data[b] >> 1) | carry);
		}
		const uint8_t lo = data[startByte] & (uint8_t)((1u << shift) - 1);
		const uint8_t hi = (uint8_t)(data[startByte] >> (shift + 1));
		data[startByte] = (uint8_t)(lo | (uint8_t)(hi << shift) | nextBit0);
		--count;
		if (removed) --ones;
		if (count % 8 != 0) {
			set(count, false);
		}
		else if (!data.empty()) {
			data.pop_back();
		}
	}
	void zero() {
		std::fill(data.begin(), data.end(), 0);
		ones = 0;
	}
	size_t size() const { return count; }
	bool anySet() const { return ones != 0; }
};

#pragma pack(push, 1)
struct ChartNote {
	double   pos;
	double   dur;
	uint32_t idx;
	uint32_t kindLo;
};
#pragma pack(pop)
static_assert(sizeof(ChartNote) == 24, "ChartNote is three 64-bit lanes (pos|dur|kind)");
static_assert(sizeof(ChartNote) % 8 == 0, "ChartNote stays 8-byte aligned for SIMD loads");

static inline uint64_t chart_kindOf(const ChartNote& n) {
	return ((uint64_t)n.idx << 32) | (uint64_t)n.kindLo;
}
static inline uint32_t chart_typeOf(const ChartNote& n) { return (n.kindLo >> 8) & 0xFFFFFFu; }
static inline uint32_t chart_laneOf(const ChartNote& n) { return n.kindLo & 0xFFu; }
static inline ChartNote packNote(double position, double duration, uint32_t index,
	uint32_t type, uint32_t lane) {
	ChartNote n;
	n.pos = position;
	n.dur = duration > 0.0 ? duration : 0.0;
	n.idx = index;
	n.kindLo = ((type & 0xFFFFFFu) << 8) | (lane & 0xFFu);
	return n;
}


static int    CHART_E = 49;
static int64_t CHART_GRID_R = 0;
static uint64_t CHART_GRID_G = 1;
static inline int64_t chart_scaledKey(double p) {
	const double scaled = p * std::ldexp(1.0, CHART_E);
	if (!(scaled > 0.0)) return 0;
	if (scaled >= 9223372036854775807.0) return INT64_MAX;
	return (int64_t)std::llround(scaled);
}
static inline uint64_t chart_keyOfPos(double pos) {
	const double p = pos > 0.0 ? pos : 0.0;
	int64_t k = chart_scaledKey(p) - CHART_GRID_R;
	if (k < 0) k = 0;
	return (uint64_t)(k / (int64_t)CHART_GRID_G);
}
static inline uint64_t chart_keyOf(const ChartNote& n) {
	return chart_keyOfPos(n.pos);
}
static inline void chart_router_reset() {
	CHART_E = 49;
	CHART_GRID_R = 0;
	CHART_GRID_G = 1;
}
static inline uint64_t chart_shardSpan() {
	const double scaled = 2.5 * std::ldexp(1.0, CHART_E);
	uint64_t s = scaled >= 9223372036854775807.0
		? (uint64_t)INT64_MAX
		: (uint64_t)std::llround(scaled);
	s /= CHART_GRID_G;
	return s ? s : 1;
}

static inline uint64_t chart_sortKeyOf(double d) {
	uint64_t b = 0;
	std::memcpy(&b, &d, 8);
	if (b & 0x8000000000000000ull) return ~b;
	return b | 0x8000000000000000ull;
}
static void radix_sort_notes_inplace(ChartNote* notes, size_t n) {
	if (n <= 1) return;
	uint64_t maxVal = 0, prev = 0;
	bool sorted = true;
	for (size_t i = 0; i < n; ++i) {
		const uint64_t pos = chart_sortKeyOf(notes[i].pos);
		if (pos < prev) sorted = false;
		prev = pos;
		if (pos > maxVal) maxVal = pos;
	}
	if (sorted || maxVal == 0) return;
	std::vector<ChartNote> buffer(n);
	ChartNote* src = notes;
	ChartNote* dst = buffer.data();
	int passes = 0;
	while (maxVal > 0) { passes++; maxVal >>= 8; }
	if (passes > 8) passes = 8;

	for (int shift = 0; shift < passes * 8; shift += 8) {
		uint32_t counts[256] = { 0 };
		for (size_t i = 0; i < n; ++i) counts[(chart_sortKeyOf(src[i].pos) >> shift) & 0xFF]++;
		for (int j = 1; j < 256; ++j) counts[j] += counts[j - 1];
		for (int64_t j = (int64_t)n - 1; j >= 0; --j) {
			const uint8_t idx = (uint8_t)((chart_sortKeyOf(src[j].pos) >> shift) & 0xFF);
			dst[--counts[idx]] = src[j];
		}
		std::swap(src, dst);
	}
	if (src != notes) std::memcpy(notes, src, n * sizeof(ChartNote));
}

class FlagBits {
public:
	std::vector<uint64_t> w;
	uint64_t n = 0;
	void reset(uint64_t count) {
		n = count;
		w.assign((size_t)((count + 63) / 64), 0ull);
	}
	void clearAll() {
		for (auto& x : w) x = 0ull;
	}
	bool get(uint64_t i) const {
		if (i >= n) return false;
		return ((w[(size_t)(i >> 6)] >> (i & 63)) & 1ull) != 0;
	}
	void set(uint64_t i, bool v) {
		if (i >= n) return;
		uint64_t& x = w[(size_t)(i >> 6)];
		const uint64_t m = 1ull << (i & 63);
		if (v) x |= m; else x &= ~m;
	}
	void insertBlock(uint64_t at, uint64_t count) {
		if (count == 0) return;
		if (at > n) at = n;
		FlagBits nb;
		nb.reset(n + count);
		for (uint64_t i = 0; i < at; ++i) nb.set(i, get(i));
		for (uint64_t i = at; i < n; ++i) nb.set(i + count, get(i));
		*this = std::move(nb);
	}
	void eraseBlock(uint64_t at, uint64_t count) {
		if (count == 0 || at >= n) return;
		if (at + count > n) count = n - at;
		FlagBits nb;
		nb.reset(n - count);
		for (uint64_t i = 0; i < at; ++i) nb.set(i, get(i));
		for (uint64_t i = at + count; i < n; ++i) nb.set(i - count, get(i));
		*this = std::move(nb);
	}
};

static std::atomic<uint64_t> gSpamMapEpoch{1};

class ShardedNoteStore {
public:
	// A spam marker judges every note independently, keyed by its unique
	// 128-bit GUID (derived injectively from the note's global id; see
	// noteGuidHi/Lo). Only judged runs are stored, as a sorted list of
	// disjoint state blocks over local note indices. Sequential judgement
	// (gameplay streams in ascending id order) appends/extents at the tail
	// in O(1), so a whole missed marker stays one small block regardless of
	// how many notes it contains.
	struct SpamBlock {
		uint64_t lo = 0;
		uint64_t hi = 0;
		uint8_t state = 0;
	};
	struct Unit {
		int64_t sec = 0;
		uint64_t noteCount = 0;
		double firstPos = 0.0;
		double lastPos = 0.0;
		int64_t baseId = 0;
		std::vector<ChartNote> notes;
		// A spam track unit keeps only the marker descriptor. Its notes are
		// synthesized while streaming and are never materialized in RAM.
		// When regular notes on other columns sit inside the marker span,
		// they stay in `notes` as sparse events interleaved in time order
		// with the synthesized spam notes.
		bool spam = false;
		// Chord spam marker: all tracks share identical timing (basePos,
		// step, count) and differ by lane/index/type. A normal marker has
		// one track. Local ids are interleaved by note index, then track.
		std::vector<fvc8::SpamTrack> spamTracks;
		bool spamAligned = true;
		uint64_t spamMapSig = 0;
		std::vector<std::vector<SpamBlock>> spamBlocks;
		bool bitsInit = false;
		FlagBits judge;
		FlagBits hit;
		bool regBitsInit = false;
		FlagBits regJudge;
		FlagBits regHit;
	};

	std::vector<Unit> units;
	int64_t totalNotes = 0;

	struct TimeCursor {
		bool active = false;
		double to = 0.0, skipGap = 0.0;
		size_t ui = 0;
		uint64_t local = 0;
		bool haveHead = false;
		uint32_t headTrack = 0;
		uint64_t headIdx = 0;
		ChartNote out{};
		int64_t outId = -1;
		int64_t skipLo = -1;
		int64_t skipHi = -1;
	};
	struct SkipGroup {
		uint32_t lane = 0;
		uint32_t idx = 0;
		uint32_t type = 0;
		uint64_t count = 0;
	};
	// (lane, index, type) breakdown of the current render skip range.
	std::vector<SkipGroup> skipGroups;
	TimeCursor tc;
	// Deterministic judgement cursor. It walks canonical judgement groups:
	// one head per spam track group of G notes anchored at note index 0,
	// plus every regular note. It never depends on a render window.
	struct JudgeCursor {
		bool active = false;
		double skipGap = 0.0;
		size_t ui = 0;
		bool spamMode = false;
		uint64_t local = 0;
		uint64_t regIdx = 0;
		std::vector<uint64_t> headIdx;
		std::vector<uint64_t> groupSize;
		int64_t outId = -1;
		double outPos = 0.0;
		double outDur = 0.0;
		uint64_t outKind = 0;
		uint64_t outFollowers = 0;
		uint64_t outGroupSize = 1;
	};
	JudgeCursor jc;
	// Ids actually emitted by the current skip pass, in ascending order.
	// findPlayerHitNote walks this compact list instead of scanning raw ids
	// (a 1B notes/s marker has ~1B raw ids per second but only ~20k emitted
	// heads per second). The vector is reused across prepares so steady
	// gameplay allocates nothing for skip bookkeeping.
	std::vector<int64_t> emittedIds;
	bool passActive = false;
	int64_t skipPassFirstId = 0;
	int64_t skipPassEndId = 0;

	static inline int64_t secondOf(double pos) {
		const double f = std::floor(pos);
		if (!(f == f)) return 0;
		if (f < -9000000000000000.0) return -9000000000000000LL;
		if (f > 9000000000000000.0) return 9000000000000000LL;
		return (int64_t)f;
	}

	static inline bool posLess(const ChartNote& n, double v) { return n.pos < v; }

	static inline uint32_t spamTrackCount(const Unit& u) {
		return (uint32_t)u.spamTracks.size();
	}
	static inline uint64_t spamNoteCount(const Unit& u) {
		return u.spamTracks.empty() ? 0ull : u.spamTracks[0].count;
	}
	static inline bool spamAlignedTiming(const fvc8::SpamTrack& a, const fvc8::SpamTrack& b) {
		return fvc8::spamTrackSameTiming(a, b);
	}
	static inline bool spamSameColumn(const fvc8::SpamTrack& a, const fvc8::SpamTrack& b) {
		return fvc8::spamTrackSameColumn(a, b);
	}
	static inline bool spamTracksAligned(const std::vector<fvc8::SpamTrack>& tracks) {
		if (tracks.size() <= 1u) return true;
		for (size_t i = 1; i < tracks.size(); ++i)
			if (!spamAlignedTiming(tracks[0], tracks[i])) return false;
		return true;
	}
	static inline bool spamUnitAligned(const Unit& u) {
		if (!u.spam || u.spamTracks.size() <= 1u) return true;
		return u.spamAligned;
	}
	// Fixed 0.05 ms skip grouping: the smallest m with m * step >= gap.
	// Groups are anchored at track note index 0, so grouping never depends
	// on a render window or frame boundary.
	static inline uint64_t spamGroupSize(double step, double skipGap) {
		if (!(skipGap > 0.0) || !(step > 0.0) || !(step < skipGap)) return 1ull;
		const double q = skipGap / step;
		if (!(q < 4294967296.0)) return 0x100000000ull;
		uint64_t m = (uint64_t)std::ceil(q);
		if (m < 1ull) m = 1ull;
		while (m > 1ull && ((double)(m - 1ull) * step) >= skipGap) --m;
		while (((double)m * step) < skipGap) ++m;
		return m;
	}
	static inline uint64_t unitSpamLocalCount(const Unit& u) {
		if (!u.spam || u.spamTracks.empty()) return 0ull;
		if (spamUnitAligned(u))
			return u.spamTracks[0].count * (uint64_t)u.spamTracks.size();
		uint64_t total = 0;
		for (const auto& t : u.spamTracks) total += t.count;
		return total;
	}
	static inline bool unitMixed(const Unit& u) {
		return u.spam && !u.notes.empty();
	}
	static inline uint64_t unitLocalCount(const Unit& u) {
		if (!u.spam) return (uint64_t)u.notes.size();
		return unitSpamLocalCount(u) + (uint64_t)u.notes.size();
	}
	static inline uint64_t spamLowerBoundLocal(const fvc8::SpamTrack& t, double target, bool strictGreater) {
		const uint64_t count = t.count;
		if (count == 0ull) return 0ull;
		const double lastPos = fvc8::spamTrackLastPos(t);
		if (strictGreater) {
			if (target < t.basePos) return 0ull;
			if (target >= lastPos) return count;
		} else {
			if (target <= t.basePos) return 0ull;
			if (target > lastPos) return count;
		}
		auto atOrPast = [&](uint64_t idx) {
			const double p = fvc8::spamTrackPos(t.basePos, t.step, idx);
			return strictGreater ? (p > target) : (p >= target);
		};
		// Fast path: estimate the index from the linear position formula.
		// Double rounding moves the exact index by less than one in
		// practice, so a tiny exact walk settles it without a binary search.
		// Non-aligned overlapping markers query this for every track on
		// every note, so this is the hottest lookup in the chart reader.
		if (t.step > 0.0) {
			const double q = (target - t.basePos) / t.step;
			if (q > 4.0 && count > 8ull && q < (double)(count - 4ull)) {
				uint64_t idx = (uint64_t)q;
				bool good = true;
				if (atOrPast(idx - 1ull)) {
					int steps = 0;
					while (idx > 0ull && atOrPast(idx - 1ull)) {
						--idx;
						if (++steps > 8) { good = false; break; }
					}
				} else {
					int steps = 0;
					while (idx < count && !atOrPast(idx)) {
						++idx;
						if (++steps > 8) { good = false; break; }
					}
				}
				if (good) return idx;
			}
		}
		uint64_t lo = 0, hi = count;
		while (lo < hi) {
			const uint64_t mid = lo + (hi - lo) / 2;
			if (atOrPast(mid)) hi = mid; else lo = mid + 1;
		}
		return lo;
	}
	// Local id of one note in a spam unit, ordered by (position, track).
	// For aligned chord tracks this equals noteIdx * trackCount + track.
	static uint64_t spamLocalOfTrack(const std::vector<fvc8::SpamTrack>& tracks,
			uint32_t track, uint64_t noteIdx) {
		if (tracks.size() == 1u) return noteIdx;
		uint64_t local = noteIdx;
		const double p = fvc8::spamTrackPos(tracks[track].basePos, tracks[track].step, noteIdx);
		for (uint32_t j = 0; j < (uint32_t)tracks.size(); ++j) {
			if (j == track) continue;
			const auto& tj = tracks[j];
			local += spamLowerBoundLocal(tj, p, j < track);
		}
		return local;
	}
	// Fast inverse lookup for non-aligned units whose tracks share one step
	// (the usual case for overlapping markers). With a common step, each
	// track's notes fall on a fixed phase inside each step-sized tick, so the
	// merged order is periodic. Find the tick by binary search on integer
	// tick counts, pick the note inside the tick by exact position, then
	// verify against the exact local index. Returns false when the result
	// does not verify (rare floating-point edge cases) so the caller can use
	// the exact search.
	static bool spamTrackAtLocalSameStep(const std::vector<fvc8::SpamTrack>& tracks,
			uint64_t local, uint32_t& trackOut, uint64_t& noteIdxOut) {
		const size_t k = tracks.size();
		if (k == 0 || k > 16) return false;
		const double s = tracks[0].step;
		if (!(s > 0.0)) return false;
		for (size_t i = 1; i < k; ++i)
			if (tracks[i].step != s) return false;
		const double ref = tracks[0].basePos;
		int64_t start[16];
		uint64_t count[16];
		int64_t mMin = 0, mMax = 0;
		for (size_t i = 0; i < k; ++i) {
			if (tracks[i].count == 0ull) return false;
			const double q = (tracks[i].basePos - ref) / s;
			if (!(q > -1e15 && q < 1e15)) return false;
			start[i] = (int64_t)std::floor(q);
			count[i] = tracks[i].count;
			const int64_t end = start[i] + (int64_t)count[i] - 1;
			if (i == 0 || start[i] < mMin) mMin = start[i];
			if (i == 0 || end > mMax) mMax = end;
		}
		auto countUpToTick = [&](int64_t tick) -> uint64_t {
			uint64_t total = 0;
			for (size_t i = 0; i < k; ++i) {
				const int64_t n = tick - start[i];
				if (n < 0) continue;
				const uint64_t c = (uint64_t)n + 1ull;
				total += c < count[i] ? c : count[i];
			}
			return total;
		};
		int64_t lo = mMin, hi = mMax;
		while (lo < hi) {
			const int64_t mid = lo + (hi - lo) / 2;
			if (countUpToTick(mid) > local) hi = mid; else lo = mid + 1;
		}
		const int64_t tick = lo;
		uint64_t before = 0;
		for (size_t i = 0; i < k; ++i) {
			const int64_t n = tick - start[i];
			if (n <= 0) continue;
			const uint64_t un = (uint64_t)n;
			before += un < count[i] ? un : count[i];
		}
		if (before > local) return false;
		const uint64_t rank = local - before;
		struct Cand { double pos; uint32_t track; uint64_t noteIdx; };
		Cand cand[16];
		size_t active = 0;
		for (size_t i = 0; i < k; ++i) {
			const int64_t n = tick - start[i];
			if (n < 0 || (uint64_t)n >= count[i]) continue;
			cand[active].pos = fvc8::spamTrackPos(tracks[i].basePos, s, (uint64_t)n);
			cand[active].track = (uint32_t)i;
			cand[active].noteIdx = (uint64_t)n;
			++active;
		}
		if (rank >= active) return false;
		for (size_t i = 1; i < active; ++i) {
			const Cand c = cand[i];
			size_t j = i;
			while (j > 0 && (cand[j - 1].pos > c.pos
					|| (cand[j - 1].pos == c.pos && cand[j - 1].track > c.track))) {
				cand[j] = cand[j - 1];
				--j;
			}
			cand[j] = c;
		}
		const uint32_t t = cand[rank].track;
		const uint64_t n = cand[rank].noteIdx;
		if (spamLocalOfTrack(tracks, t, n) != local) return false;
		trackOut = t;
		noteIdxOut = n;
		return true;
	}
	// Fast inverse lookup for non-aligned units whose tracks use different
	// steps. The merged density of a marker is piecewise constant, so a few
	// Newton steps from a linear estimate land within a few notes of the
	// requested local index. Pick the exact note there and verify it with
	// spamLocalOfTrack; any failure falls back to the exact search below.
	// Without this, every lookup binary-searched the whole double bit range
	// (about 6 us), and gameplay looked up every head several times.
	static bool spamTrackAtLocalEstimated(const std::vector<fvc8::SpamTrack>& tracks,
			uint64_t local, uint32_t& trackOut, uint64_t& noteIdxOut) {
		const size_t k = tracks.size();
		if (k == 0 || k > 16) return false;
		double minPos = 0.0, maxPos = 0.0;
		double trackLast[16];
		uint64_t total = 0;
		bool havePos = false;
		for (size_t i = 0; i < k; ++i) {
			const auto& t = tracks[i];
			if (t.count == 0ull) return false;
			const double first = t.basePos;
			const double last = fvc8::spamTrackLastPos(t);
			trackLast[i] = last;
			if (!havePos) {
				minPos = first; maxPos = last; havePos = true;
			} else {
				if (first < minPos) minPos = first;
				if (last > maxPos) maxPos = last;
			}
			total += t.count;
		}
		if (!havePos || local >= total || !(maxPos > minPos)) return false;
		double p = minPos + (maxPos - minPos) * ((double)local / (double)total);
		for (int iter = 0; iter < 8; ++iter) {
			uint64_t before = 0;
			double dens = 0.0;
			for (size_t i = 0; i < k; ++i) {
				const auto& t = tracks[i];
				before += spamLowerBoundLocal(t, p, false);
				if (p >= t.basePos && p <= trackLast[i] && t.step > 0.0) {
					const double inv = 1.0 / t.step;
					if (inv > 0.0 && inv < 1e300) dens += inv;
				}
			}
			const double diff = (double)local - (double)before;
			if (diff > -2.0 && diff < 2.0) break;
			if (!(dens > 0.0)) break;
			const double delta = diff / dens;
			if (!(delta == delta)) return false;
			double np = p + delta;
			if (!(np > minPos)) np = minPos;
			if (np > maxPos) np = maxPos;
			if (np == p) break;
			p = np;
		}
		uint64_t before = 0;
		for (const auto& t : tracks) before += spamLowerBoundLocal(t, p, false);
		uint64_t idx[16];
		uint32_t chosenTrack = 0;
		uint64_t chosenIdx = 0;
		if (local >= before) {
			const uint64_t off = local - before;
			if (off > 64ull) return false;
			for (size_t i = 0; i < k; ++i) idx[i] = spamLowerBoundLocal(tracks[i], p, false);
			for (uint64_t step = 0; step <= off; ++step) {
				bool found = false;
				double bestPos = 0.0;
				uint32_t bestT = 0;
				uint64_t bestIdx = 0;
				for (size_t i = 0; i < k; ++i) {
					if (idx[i] >= tracks[i].count) continue;
					const double q = fvc8::spamTrackPos(tracks[i].basePos, tracks[i].step, idx[i]);
					if (!found || q < bestPos || (q == bestPos && (uint32_t)i < bestT)) {
						found = true; bestPos = q; bestT = (uint32_t)i; bestIdx = idx[i];
					}
				}
				if (!found) return false;
				chosenTrack = bestT;
				chosenIdx = bestIdx;
				++idx[bestT];
			}
		} else {
			const uint64_t off = before - local;
			if (off > 64ull) return false;
			for (size_t i = 0; i < k; ++i) idx[i] = spamLowerBoundLocal(tracks[i], p, false);
			for (uint64_t step = 0; step < off; ++step) {
				bool found = false;
				double bestPos = 0.0;
				uint32_t bestT = 0;
				uint64_t bestIdx = 0;
				for (size_t i = 0; i < k; ++i) {
					if (idx[i] == 0ull) continue;
					const uint64_t n = idx[i] - 1ull;
					const double q = fvc8::spamTrackPos(tracks[i].basePos, tracks[i].step, n);
					if (!found || q > bestPos || (q == bestPos && (uint32_t)i > bestT)) {
						found = true; bestPos = q; bestT = (uint32_t)i; bestIdx = n;
					}
				}
				if (!found) return false;
				chosenTrack = bestT;
				chosenIdx = bestIdx;
				idx[bestT] = bestIdx;
			}
		}
		if (spamLocalOfTrack(tracks, chosenTrack, chosenIdx) != local) return false;
		trackOut = chosenTrack;
		noteIdxOut = chosenIdx;
		return true;
	}
	static bool spamTrackAtLocal(const std::vector<fvc8::SpamTrack>& tracks,
			bool aligned, uint64_t local, uint32_t& trackOut, uint64_t& noteIdxOut) {
		if (tracks.empty()) return false;
		if (aligned) {
			if (tracks.size() == 1u) {
				trackOut = 0;
				noteIdxOut = local;
				return local < tracks[0].count;
			}
			const uint64_t k = (uint64_t)tracks.size();
			trackOut = (uint32_t)(local % k);
			noteIdxOut = local / k;
			return noteIdxOut < tracks[(size_t)trackOut].count;
		}
		if (spamTrackAtLocalSameStep(tracks, local, trackOut, noteIdxOut)) return true;
		if (spamTrackAtLocalEstimated(tracks, local, trackOut, noteIdxOut)) return true;
		bool havePos = false;
		double minPos = 0.0, maxPos = 0.0;
		for (const auto& t : tracks) {
			if (t.count == 0ull) continue;
			const double first = t.basePos;
			const double last = fvc8::spamTrackLastPos(t);
			if (!havePos) {
				minPos = first;
				maxPos = last;
				havePos = true;
			} else {
				if (first < minPos) minPos = first;
				if (last > maxPos) maxPos = last;
			}
		}
		if (havePos) {
			uint64_t loBits = fvc8::dblBits(minPos);
			uint64_t hiBits = fvc8::dblBits(maxPos);
			while (loBits < hiBits) {
				const uint64_t midBits = loBits + (hiBits - loBits) / 2ull;
				const double p = fvc8::bitsDbl(midBits);
				uint64_t countLE = 0;
				for (const auto& t : tracks)
					countLE += spamLowerBoundLocal(t, p, true);
				if (countLE > local) hiBits = midBits; else loBits = midBits + 1ull;
			}
			const double p = fvc8::bitsDbl(loBits);
			uint64_t before = 0, upto = 0;
			for (const auto& t : tracks) {
				before += spamLowerBoundLocal(t, p, false);
				upto += spamLowerBoundLocal(t, p, true);
			}
			if (before <= local && local < upto) {
				uint64_t rank = local - before;
				for (uint32_t t = 0; t < (uint32_t)tracks.size(); ++t) {
					const auto& tr = tracks[t];
					const uint64_t ni = spamLowerBoundLocal(tr, p, false);
					if (ni >= tr.count) continue;
					if (fvc8::dblBits(fvc8::spamTrackPos(tr.basePos, tr.step, ni)) != fvc8::dblBits(p)) continue;
					if (rank != 0ull) { --rank; continue; }
					if (spamLocalOfTrack(tracks, t, ni) == local) {
						trackOut = t;
						noteIdxOut = ni;
						return true;
					}
					break;
				}
			}
		}
		for (uint32_t t = 0; t < (uint32_t)tracks.size(); ++t) {
			const uint64_t count = tracks[t].count;
			uint64_t lo = 0, hi = count;
			while (lo < hi) {
				const uint64_t mid = lo + (hi - lo) / 2;
				if (spamLocalOfTrack(tracks, t, mid) <= local) lo = mid + 1; else hi = mid;
			}
			if (lo > 0) {
				const uint64_t n = lo - 1;
				if (spamLocalOfTrack(tracks, t, n) == local) {
					trackOut = t;
					noteIdxOut = n;
					return true;
				}
			}
		}
		return false;
	}
	// Per-thread decode cache for non-aligned overlapping markers. Gameplay
	// looks up the same head from judge, draw, hold-threshold and field paths,
	// and redraws every visible head for ~25 consecutive frames; without the
	// cache each lookup ran the multi-track inverse search again. Entries
	// carry the structural epoch and unit signature, so any chart edit
	// invalidates them without cross-thread locking.
	struct SpamMapCacheEntry {
		uint64_t epoch = 0;
		uint64_t id = ~0ull;
		uint64_t sig = 0;
		uint64_t packed = 0; // noteIdx << 4 | track
	};
	static constexpr size_t kSpamMapSets = 32768;
	static inline bool spamTrackInfo(const Unit& u, uint64_t local, uint32_t& trackOut, uint64_t& noteIdxOut) {
		if (!u.spam || u.spamTracks.empty()) return false;
		if (local >= unitSpamLocalCount(u)) return false;
		const bool aligned = spamUnitAligned(u);
		const size_t k = u.spamTracks.size();
		if (aligned || k <= 1u || k > 16u)
			return spamTrackAtLocal(u.spamTracks, aligned, local, trackOut, noteIdxOut);
		static thread_local std::unique_ptr<SpamMapCacheEntry[]> cache;
		static thread_local std::unique_ptr<uint8_t[]> fifo;
		if (!cache) {
			cache.reset(new SpamMapCacheEntry[kSpamMapSets * 4u]());
			fifo.reset(new uint8_t[kSpamMapSets]());
		}
		const uint64_t ep = gSpamMapEpoch.load(std::memory_order_relaxed);
		const uint64_t id = (uint64_t)(u.baseId + (int64_t)local);
		uint64_t h = id;
		h ^= h >> 33; h *= 0xff51afd7ed558ccdull; h ^= h >> 33;
		const size_t set = (size_t)(h & (kSpamMapSets - 1u)) * 4u;
		for (size_t i = 0; i < 4u; ++i) {
			const auto& e = cache[set + i];
			if (e.epoch == ep && e.id == id && e.sig == u.spamMapSig) {
				const uint32_t tr = (uint32_t)(e.packed & 15ull);
				const uint64_t ni = e.packed >> 4;
				if (tr < k && ni < u.spamTracks[tr].count) {
					trackOut = tr;
					noteIdxOut = ni;
					return true;
				}
			}
		}
		if (!spamTrackAtLocal(u.spamTracks, false, local, trackOut, noteIdxOut)) return false;
		if (trackOut < 16u && (noteIdxOut >> 40) == 0ull) {
			const size_t slot = set + (size_t)(fifo[set >> 2]++ & 3u);
			SpamMapCacheEntry& e = cache[slot];
			e.epoch = ep;
			e.id = id;
			e.sig = u.spamMapSig;
			e.packed = (noteIdxOut << 4) | (uint64_t)trackOut;
		}
		return true;
	}
	static uint64_t spamFirstLocalAtOrAfter(const Unit& u, double target, bool strictGreater) {
		uint64_t best = ~0ull;
		for (uint32_t t = 0; t < (uint32_t)u.spamTracks.size(); ++t) {
			const auto& tr = u.spamTracks[t];
			const uint64_t ni = spamLowerBoundLocal(tr, target, strictGreater);
			if (ni >= tr.count) continue;
			const uint64_t loc = spamLocalOfTrack(u.spamTracks, t, ni);
			if (loc < best) best = loc;
		}
		return best;
	}
	static bool spamTrackHasLocalInRange(const Unit& u, uint32_t track, uint64_t loL, uint64_t hiL) {
		if (track >= u.spamTracks.size()) return false;
		if (spamUnitAligned(u)) {
			const uint64_t k = (uint64_t)u.spamTracks.size();
			const uint64_t rem = loL % k;
			const uint64_t first = loL + ((track >= rem) ? (track - rem) : (k - rem + track));
			return first <= hiL;
		}
		const uint64_t count = u.spamTracks[track].count;
		uint64_t a = 0, b = count;
		while (a < b) {
			const uint64_t mid = a + (b - a) / 2;
			if (spamLocalOfTrack(u.spamTracks, track, mid) < loL) a = mid + 1; else b = mid;
		}
		return a < count && spamLocalOfTrack(u.spamTracks, track, a) <= hiL;
	}
	static inline double unitPosAtLocal(const Unit& u, uint64_t local) {
		if (u.spam) {
			if (unitMixed(u)) return mixedPosAtLocal(u, local);
			if (u.spamTracks.size() == 1u) {
				const auto& t = u.spamTracks[0];
				return local < t.count ? fvc8::spamTrackPos(t.basePos, t.step, local) : 0.0;
			}
			uint32_t track = 0;
			uint64_t noteIdx = 0;
			if (!spamTrackInfo(u, local, track, noteIdx)) return 0.0;
			const auto& t = u.spamTracks[track];
			return fvc8::spamTrackPos(t.basePos, t.step, noteIdx);
		}
		return u.notes[(size_t)local].pos;
	}
	static inline ChartNote unitNoteAtLocal(const Unit& u, uint64_t local) {
		if (!u.spam) return u.notes[(size_t)local];
		if (unitMixed(u)) {
			ChartNote cn{};
			bool isReg = false;
			uint32_t track = 0;
			uint64_t noteIdx = 0;
			mixedDecodeLocal(u, local, isReg, cn, track, noteIdx);
			return cn;
		}
		if (u.spamTracks.size() == 1u) {
			ChartNote cn{};
			const auto& t = u.spamTracks[0];
			if (local >= t.count) return cn;
			cn.pos = fvc8::spamTrackPos(t.basePos, t.step, local);
			cn.dur = t.dur;
			cn.idx = t.idx;
			cn.kindLo = t.kindLo;
			return cn;
		}
		uint32_t track = 0;
		uint64_t noteIdx = 0;
		ChartNote cn{};
		if (!spamTrackInfo(u, local, track, noteIdx)) return cn;
		const auto& t = u.spamTracks[track];
		cn.pos = fvc8::spamTrackPos(t.basePos, t.step, noteIdx);
		cn.dur = t.dur;
		cn.idx = t.idx;
		cn.kindLo = t.kindLo;
		return cn;
	}
	static inline double unitFirstPosOf(const Unit& u) {
		if (!u.spam) return u.notes.empty() ? u.firstPos : u.notes.front().pos;
		if (u.spamTracks.empty()) return u.firstPos;
		double p = u.spamTracks[0].basePos;
		for (size_t i = 1; i < u.spamTracks.size(); ++i)
			if (u.spamTracks[i].basePos < p) p = u.spamTracks[i].basePos;
		return p;
	}
	static inline double unitLastPosOf(const Unit& u) {
		if (!u.spam) return u.notes.empty() ? u.lastPos : u.notes.back().pos;
		if (u.spamTracks.empty()) return u.lastPos;
		double p = fvc8::spamTrackLastPos(u.spamTracks[0]);
		for (size_t i = 1; i < u.spamTracks.size(); ++i) {
			const double q = fvc8::spamTrackLastPos(u.spamTracks[i]);
			if (q > p) p = q;
		}
		return p;
	}
	// --- Mixed spam/regular unit helpers ---
	// A mixed unit merges sparse regular notes into a spam unit. Local ids
	// stay time-ordered: position first, regular notes before spam notes at
	// the same position, then the existing spam order (track order).
	static inline size_t regularCountLE(const Unit& u, double p) {
		size_t lo = 0, hi = u.notes.size();
		while (lo < hi) {
			const size_t mid = lo + (hi - lo) / 2;
			if (u.notes[mid].pos <= p) lo = mid + 1; else hi = mid;
		}
		return lo;
	}
	static inline size_t regularLowerBound(const Unit& u, double p, bool strictGreater) {
		size_t lo = 0, hi = u.notes.size();
		while (lo < hi) {
			const size_t mid = lo + (hi - lo) / 2;
			const double q = u.notes[mid].pos;
			const bool atOrPast = strictGreater ? (q > p) : (q >= p);
			if (atOrPast) hi = mid; else lo = mid + 1;
		}
		return lo;
	}
	static inline uint64_t spamEventsBeforePos(const Unit& u, double p, bool inclusive) {
		uint64_t total = 0;
		for (const auto& t : u.spamTracks) total += spamLowerBoundLocal(t, p, inclusive);
		return total;
	}
	static inline uint64_t mixedLocalOfRegular(const Unit& u, size_t r) {
		return (uint64_t)r + spamEventsBeforePos(u, u.notes[r].pos, false);
	}
	static inline uint64_t mixedLocalOfSpamLocal(const Unit& u, uint64_t spamLocal, double pos) {
		return (uint64_t)regularCountLE(u, pos) + spamLocal;
	}
	static inline uint64_t mixedSpamLocalOfEvent(const Unit& u, uint32_t track, uint64_t noteIdx) {
		if (track >= u.spamTracks.size()) return ~0ull;
		uint64_t sl;
		if (u.spamTracks.size() == 1u) sl = noteIdx;
		else if (spamUnitAligned(u)) sl = noteIdx * (uint64_t)u.spamTracks.size() + (uint64_t)track;
		else sl = spamLocalOfTrack(u.spamTracks, track, noteIdx);
		const double p = fvc8::spamTrackPos(u.spamTracks[track].basePos, u.spamTracks[track].step, noteIdx);
		return mixedLocalOfSpamLocal(u, sl, p);
	}
	static bool mixedSpamEventAtLocal(const Unit& u, uint64_t spamLocal, uint32_t& trackOut, uint64_t& noteIdxOut) {
		return spamTrackAtLocal(u.spamTracks, u.spamAligned, spamLocal, trackOut, noteIdxOut);
	}
	static bool mixedDecodeLocal(const Unit& u, uint64_t local, bool& isRegular,
			ChartNote& noteOut, uint32_t& trackOut, uint64_t& noteIdxOut) {
		if (!unitMixed(u) || local >= unitLocalCount(u)) return false;
		const size_t R = u.notes.size();
		size_t lo = 0, hi = R;
		while (lo < hi) {
			const size_t mid = lo + (hi - lo) / 2;
			if (mixedLocalOfRegular(u, mid) <= local) lo = mid + 1; else hi = mid;
		}
		const size_t cnt = lo;
		if (cnt > 0 && mixedLocalOfRegular(u, cnt - 1) == local) {
			isRegular = true;
			noteOut = u.notes[cnt - 1];
			trackOut = 0;
			noteIdxOut = (uint64_t)(cnt - 1);
			return true;
		}
		if (local < (uint64_t)cnt) return false;
		const uint64_t spamLocal = (uint64_t)local - (uint64_t)cnt;
		if (spamLocal >= unitSpamLocalCount(u)) return false;
		if (!mixedSpamEventAtLocal(u, spamLocal, trackOut, noteIdxOut)) return false;
		const auto& t = u.spamTracks[trackOut];
		noteOut.pos = fvc8::spamTrackPos(t.basePos, t.step, noteIdxOut);
		noteOut.dur = t.dur;
		noteOut.idx = t.idx;
		noteOut.kindLo = t.kindLo;
		isRegular = false;
		return true;
	}
	static inline double mixedPosAtLocal(const Unit& u, uint64_t local) {
		bool isReg = false;
		ChartNote n{};
		uint32_t track = 0;
		uint64_t noteIdx = 0;
		if (!mixedDecodeLocal(u, local, isReg, n, track, noteIdx)) return 0.0;
		return n.pos;
	}
	static uint64_t mixedSpamCompositeLocal(const Unit& u, uint64_t spamLocal) {
		if (spamLocal >= unitSpamLocalCount(u)) return ~0ull;
		uint32_t track = 0;
		uint64_t noteIdx = 0;
		if (!mixedSpamEventAtLocal(u, spamLocal, track, noteIdx)) return ~0ull;
		const auto& t = u.spamTracks[track];
		const double p = fvc8::spamTrackPos(t.basePos, t.step, noteIdx);
		return mixedLocalOfSpamLocal(u, spamLocal, p);
	}
	static uint64_t mixedSpamFirstCompositeAtOrAfter(const Unit& u, double target, bool strictGreater) {
		uint64_t best = ~0ull;
		for (uint32_t t = 0; t < (uint32_t)u.spamTracks.size(); ++t) {
			const auto& tr = u.spamTracks[t];
			const uint64_t ni = spamLowerBoundLocal(tr, target, strictGreater);
			if (ni >= tr.count) continue;
			const uint64_t sl = u.spamTracks.size() == 1u ? ni
				: (spamUnitAligned(u) ? ni * (uint64_t)u.spamTracks.size() + (uint64_t)t
					: spamLocalOfTrack(u.spamTracks, t, ni));
			const double p = fvc8::spamTrackPos(tr.basePos, tr.step, ni);
			const uint64_t loc = mixedLocalOfSpamLocal(u, sl, p);
			if (loc < best) best = loc;
		}
		return best;
	}
	static uint64_t mixedFirstLocalAtOrAfter(const Unit& u, double target, bool strictGreater) {
		uint64_t best = mixedSpamFirstCompositeAtOrAfter(u, target, strictGreater);
		const size_t r = regularLowerBound(u, target, strictGreater);
		if (r < u.notes.size()) {
			const uint64_t loc = mixedLocalOfRegular(u, r);
			if (loc < best) best = loc;
		}
		return best;
	}
	static uint64_t mixedNextRegularLocalAfter(const Unit& u, uint64_t local) {
		const size_t R = u.notes.size();
		size_t lo = 0, hi = R;
		while (lo < hi) {
			const size_t mid = lo + (hi - lo) / 2;
			if (mixedLocalOfRegular(u, mid) <= local) lo = mid + 1; else hi = mid;
		}
		return lo < R ? mixedLocalOfRegular(u, lo) : unitLocalCount(u);
	}
	// First local after a spam head where a contiguous same-unit skip range
	// must stop: the next regular note, or the first spam event at/after the
	// skip gap. Local order is time-ordered, so a binary search works.
	static uint64_t mixedSpamSkipStop(const Unit& u, uint64_t headLocal, double p, double skipGap) {
		const uint64_t limit = mixedNextRegularLocalAfter(u, headLocal);
		bool have = false;
		double bestPos = 0.0;
		uint32_t bestTrack = 0;
		uint64_t bestIdx = 0;
		for (uint32_t ti = 0; ti < (uint32_t)u.spamTracks.size(); ++ti) {
			const auto& tr = u.spamTracks[ti];
			uint64_t lo = 0, hi = tr.count;
			while (lo < hi) {
				const uint64_t mid = lo + (hi - lo) / 2ull;
				if ((fvc8::spamTrackPos(tr.basePos, tr.step, mid) - p) < skipGap) lo = mid + 1ull; else hi = mid;
			}
			if (lo >= tr.count) continue;
			const double pos = fvc8::spamTrackPos(tr.basePos, tr.step, lo);
			if (!have || pos < bestPos || (pos == bestPos && ti < bestTrack)) {
				have = true;
				bestPos = pos;
				bestTrack = ti;
				bestIdx = lo;
			}
		}
		if (!have) return limit;
		const uint64_t sl = spamLocalOfTrack(u.spamTracks, bestTrack, bestIdx);
		const uint64_t loc = mixedLocalOfSpamLocal(u, sl, bestPos);
		return loc < limit ? loc : limit;
	}
	// Unique 128-bit GUID for a note id. Both halves are bijective mixes of
	// the global id (odd multipliers), so distinct ids can never collide.
	static inline uint64_t guidHiOf(int64_t id) {
		uint64_t z = (uint64_t)id ^ 0x9F1C3A7D5E2B48F1ull;
		z += 0x9E3779B97F4A7C15ull;
		z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
		z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
		return z ^ (z >> 31);
	}
	static inline uint64_t guidLoOf(int64_t id) {
		return (uint64_t)id * 0x9E3779B97F4A7C15ull + 0xA5A5A5A55A5A5A5Aull;
	}
	static uint8_t spamBlocksGet(const std::vector<SpamBlock>& b, uint64_t idx) {
		size_t lo = 0, hi = b.size();
		while (lo < hi) {
			const size_t mid = lo + (hi - lo) / 2;
			if (b[mid].lo <= idx) lo = mid + 1; else hi = mid;
		}
		if (lo == 0) return 0;
		const SpamBlock& blk = b[lo - 1];
		return idx <= blk.hi ? blk.state : 0;
	}
	static inline uint8_t spamGetStateAt(const Unit& u, uint32_t track, uint64_t noteIdx) {
		if (track >= u.spamBlocks.size()) return 0;
		return spamBlocksGet(u.spamBlocks[track], noteIdx);
	}
	// Gameplay assigns states in ascending note order, so ranges land past
	// the last block. Handle that append/extend case without the general
	// split/coalesce path. Returns false when the range touches an old block.
	static inline bool spamAssignTail(Unit& u, uint32_t track, uint64_t lo, uint64_t hi, uint8_t st) {
		auto& b = u.spamBlocks[track];
		if (!b.empty() && lo <= b.back().hi) return false;
		if (st != 0) {
			if (!b.empty() && b.back().state == st && b.back().hi + 1 == lo) {
				b.back().hi = hi;
			} else {
				SpamBlock blk;
				blk.lo = lo; blk.hi = hi; blk.state = st;
				b.push_back(blk);
			}
		}
		return true;
	}
	static void spamAssignTrack(Unit& u, uint32_t track, int64_t localLo, int64_t localHi, int state) {
		if (!u.spam || track >= u.spamTracks.size() || track >= u.spamBlocks.size()) return;
		const uint64_t count = u.spamTracks[track].count;
		if (count == 0) return;
		if (localLo < 0) localLo = 0;
		if (localHi < 0 || (uint64_t)localHi >= count) localHi = (int64_t)count - 1;
		if (localLo > localHi) return;
		const uint64_t lo = (uint64_t)localLo, hi = (uint64_t)localHi;
		const uint8_t st = (uint8_t)(state & 3);
		if (spamAssignTail(u, track, lo, hi, st)) return;
		auto& b = u.spamBlocks[track];
		// General path: split/replace the overlapped region and coalesce.
		std::vector<SpamBlock> out;
		out.reserve(b.size() + 3);
		size_t first = 0;
		while (first < b.size() && b[first].hi < lo) ++first;
		for (size_t i = 0; i < first; ++i) out.push_back(b[i]);
		if (first < b.size() && b[first].lo < lo) {
			SpamBlock left = b[first];
			left.hi = lo - 1;
			out.push_back(left);
		}
		if (st != 0) {
			SpamBlock mid;
			mid.lo = lo; mid.hi = hi; mid.state = st;
			out.push_back(mid);
		}
		size_t i = first;
		for (; i < b.size() && b[i].lo <= hi; ++i) {
			if (b[i].hi > hi) {
				SpamBlock right = b[i];
				right.lo = hi + 1;
				out.push_back(right);
			}
		}
		for (; i < b.size(); ++i) out.push_back(b[i]);
		b.clear();
		for (const SpamBlock& blk : out) {
			if (blk.lo > blk.hi || blk.state == 0) continue;
			if (!b.empty() && b.back().state == blk.state && b.back().hi + 1 >= blk.lo) {
				if (blk.hi > b.back().hi) b.back().hi = blk.hi;
			} else b.push_back(blk);
		}
	}
	// Updates one (track, note index) without mapping a global id through
	// the whole unit again. Gameplay writes ascending single notes, which
	// land at the tail of the last block.
	static inline void spamSetStateAt(Unit& u, uint32_t track, uint64_t noteIdx, int state) {
		if (!u.spam || track >= u.spamTracks.size() || track >= u.spamBlocks.size()) return;
		if (noteIdx >= u.spamTracks[track].count) return;
		const uint8_t ns = (uint8_t)(state & 3);
		if (spamAssignTail(u, track, noteIdx, noteIdx, ns)) return;
		if (spamGetStateAt(u, track, noteIdx) == ns) return;
		spamAssignTrack(u, track, (int64_t)noteIdx, (int64_t)noteIdx, state);
	}
	static void spamAssign(Unit& u, int64_t localLo, int64_t localHi, int state) {
		if (!u.spam || u.spamTracks.empty()) return;
		const int64_t total = (int64_t)unitSpamLocalCount(u);
		if (localLo < 0) localLo = 0;
		if (localHi < 0 || localHi >= total) localHi = total - 1;
		if (localLo > localHi) return;
		if (spamUnitAligned(u)) {
			const int64_t k = (int64_t)u.spamTracks.size();
			if (k == 1) {
				spamAssignTrack(u, 0u, localLo, localHi, state);
				return;
			}
			for (int64_t track = 0; track < k; ++track) {
				const int64_t loN = localLo <= track ? 0 : (localLo - track + k - 1) / k;
				const int64_t hiN = localHi < track ? -1 : (localHi - track) / k;
				if (loN <= hiN)
					spamAssignTrack(u, (uint32_t)track, loN, hiN, state);
			}
			return;
		}
		for (uint32_t track = 0; track < (uint32_t)u.spamTracks.size(); ++track) {
			const uint64_t count = u.spamTracks[track].count;
			uint64_t lo = 0, hi = count;
			while (lo < hi) {
				const uint64_t mid = lo + (hi - lo) / 2;
				if (spamLocalOfTrack(u.spamTracks, track, mid) < (uint64_t)localLo) lo = mid + 1; else hi = mid;
			}
			const uint64_t loN = lo;
			lo = 0; hi = count;
			while (lo < hi) {
				const uint64_t mid = lo + (hi - lo) / 2;
				if (spamLocalOfTrack(u.spamTracks, track, mid) <= (uint64_t)localHi) lo = mid + 1; else hi = mid;
			}
			const uint64_t hiN = lo;
			if (loN < hiN)
				spamAssignTrack(u, track, (int64_t)loN, (int64_t)(hiN - 1ull), state);
		}
	}

	void rebuildTotals() {
		gSpamMapEpoch.fetch_add(1ull, std::memory_order_relaxed);
		emittedIds.clear();
		passActive = false;
		skipPassFirstId = 0;
		skipPassEndId = 0;
		int64_t base = 0;
		for (auto& u : units) {
			if (u.spam) {
				u.spamAligned = spamTracksAligned(u.spamTracks);
				u.noteCount = unitLocalCount(u);
				if (!u.spamTracks.empty()) {
					u.firstPos = unitFirstPosOf(u);
					u.lastPos = unitLastPosOf(u);
				}
				if (u.spamBlocks.size() < u.spamTracks.size())
					u.spamBlocks.resize(u.spamTracks.size());
			} else {
				u.noteCount = u.notes.size();
				if (!u.notes.empty()) {
					u.firstPos = u.notes.front().pos;
					u.lastPos = u.notes.back().pos;
				}
			}
			u.baseId = base;
			if (u.spam) {
				uint64_t h = 1469598103934665603ull;
				auto mix = [&](uint64_t v) { h ^= v; h *= 1099511628211ull; };
				mix((uint64_t)u.baseId);
				mix(u.noteCount);
				mix((uint64_t)u.spamTracks.size());
				for (const auto& t : u.spamTracks) {
					mix(fvc8::dblBits(t.basePos));
					mix(fvc8::dblBits(t.step));
					mix(fvc8::dblBits(t.dur));
					mix(t.count);
					mix(t.countHi);
					mix((uint64_t)t.idx);
					mix((uint64_t)t.kindLo);
				}
				u.spamMapSig = h ? h : 1ull;
			} else {
				u.spamMapSig = 0ull;
			}
			base += (int64_t)u.noteCount;
		}
		totalNotes = base;
	}

	void materializeSpam(Unit& u) {
		if (!u.spam) return;
		gSpamMapEpoch.fetch_add(1ull, std::memory_order_relaxed);
		const uint64_t n = unitLocalCount(u);
		const bool aligned = spamUnitAligned(u);
		const bool mixed = unitMixed(u);
		std::vector<ChartNote> expanded((size_t)n);
		if (mixed) {
			for (uint64_t i = 0; i < n; ++i) {
				bool isReg = false;
				ChartNote cn{};
				uint32_t track = 0;
				uint64_t noteIdx = 0;
				if (mixedDecodeLocal(u, i, isReg, cn, track, noteIdx)) expanded[(size_t)i] = cn;
			}
		} else {
			for (uint64_t i = 0; i < n; ++i) {
				uint32_t track = 0;
				uint64_t noteIdx = 0;
				if (!spamTrackAtLocal(u.spamTracks, aligned, i, track, noteIdx)) continue;
				const auto& t = u.spamTracks[track];
				ChartNote& cn = expanded[(size_t)i];
				cn.pos = fvc8::spamTrackPos(t.basePos, t.step, noteIdx);
				cn.dur = t.dur;
				cn.idx = t.idx;
				cn.kindLo = t.kindLo;
			}
		}
		std::vector<uint64_t> regLocals;
		if (mixed && u.regBitsInit) {
			regLocals.reserve(u.notes.size());
			for (size_t r = 0; r < u.notes.size(); ++r) regLocals.push_back(mixedLocalOfRegular(u, r));
		}
		std::vector<fvc8::SpamTrack> tracks = std::move(u.spamTracks);
		std::vector<std::vector<SpamBlock>> blocks = std::move(u.spamBlocks);
		const uint64_t regCount = (uint64_t)u.notes.size();
		bool anyBlocks = false;
		for (const auto& b : blocks) if (!b.empty()) { anyBlocks = true; break; }
		const bool anyRegBits = u.regBitsInit;
		FlagBits oldRegJudge = std::move(u.regJudge);
		FlagBits oldRegHit = std::move(u.regHit);
		FlagBits outJudge, outHit;
		const bool anyStates = anyBlocks || anyRegBits;
		if (anyStates) { outJudge.reset(n); outHit.reset(n); }
		if (anyBlocks) {
			for (uint32_t track = 0; track < (uint32_t)blocks.size() && track < (uint32_t)tracks.size(); ++track) {
				const uint64_t perTrack = tracks[track].count;
				for (const SpamBlock& blk : blocks[track]) {
					const uint64_t lo = blk.lo > perTrack ? perTrack : blk.lo;
					const uint64_t hi = blk.hi >= perTrack ? (perTrack == 0 ? 0 : perTrack - 1) : blk.hi;
					if (lo > hi) continue;
					for (uint64_t noteIdx = lo; noteIdx <= hi; ++noteIdx) {
						const uint64_t sl = tracks.size() == 1u ? noteIdx
							: (aligned ? noteIdx * (uint64_t)tracks.size() + (uint64_t)track
								: spamLocalOfTrack(tracks, track, noteIdx));
						const uint64_t local = mixed
							? mixedLocalOfSpamLocal(u, sl, fvc8::spamTrackPos(tracks[track].basePos, tracks[track].step, noteIdx))
							: sl;
						outJudge.set(local, (blk.state & 1u) != 0);
						outHit.set(local, (blk.state & 2u) != 0);
					}
				}
			}
		}
		if (anyRegBits) {
			for (uint64_t r = 0; r < regCount; ++r) {
				const uint64_t local = mixed ? regLocals[(size_t)r] : r;
				outJudge.set(local, oldRegJudge.get((size_t)r));
				outHit.set(local, oldRegHit.get((size_t)r));
			}
		}
		u.spamTracks.clear();
		u.spamAligned = true;
		u.spamBlocks.clear();
		u.regBitsInit = false;
		u.regJudge.clearAll();
		u.regHit.clearAll();
		u.notes = std::move(expanded);
		u.judge.clearAll();
		u.hit.clearAll();
		u.bitsInit = false;
		if (anyStates) {
			u.judge = std::move(outJudge);
			u.hit = std::move(outHit);
			u.bitsInit = true;
		}
		u.spam = false;
		u.noteCount = n;
		if (!u.notes.empty()) {
			u.firstPos = u.notes.front().pos;
			u.lastPos = u.notes.back().pos;
		}
	}

	size_t findUnitBySec(int64_t sec) const {
		size_t lo = 0, hi = units.size();
		while (lo < hi) {
			const size_t mid = lo + (hi - lo) / 2;
			if (units[mid].sec < sec) lo = mid + 1; else hi = mid;
		}
		if (lo < units.size() && units[lo].sec == sec) return lo;
		return units.size();
	}

	size_t unitById(int64_t id) const {
		if (id < 0 || id >= totalNotes) return units.size();
		const size_t n = units.size();
		if (n == 0) return n;
		// Per-thread cursor: gameplay looks up ids in ascending order, so the
		// same unit (or the next one) almost always answers the query.
		struct UnitCache { const Unit* data; size_t size; size_t ui; };
		static thread_local UnitCache cache{nullptr, 0, 0};
		if (cache.data != units.data() || cache.size != n) {
			cache.data = units.data();
			cache.size = n;
			cache.ui = 0;
		}
		if (cache.ui < n) {
			const Unit& u = units[cache.ui];
			if (id >= u.baseId && id < u.baseId + (int64_t)u.noteCount) return cache.ui;
			if (cache.ui + 1 < n) {
				const Unit& nx = units[cache.ui + 1];
				if (id >= nx.baseId && id < nx.baseId + (int64_t)nx.noteCount) {
					++cache.ui;
					return cache.ui;
				}
			}
			if (cache.ui > 0) {
				const Unit& prev = units[cache.ui - 1];
				if (id >= prev.baseId && id < prev.baseId + (int64_t)prev.noteCount) {
					--cache.ui;
					return cache.ui;
				}
			}
		}
		size_t lo = 0, hi = n;
		while (lo < hi) {
			const size_t mid = lo + (hi - lo) / 2;
			const Unit& u = units[mid];
			if (id >= u.baseId + (int64_t)u.noteCount) lo = mid + 1;
			else if (id < u.baseId) hi = mid;
			else { cache.ui = mid; return mid; }
		}
		return n;
	}

	double unitFirstPos(size_t ui) const {
		return unitFirstPosOf(units[ui]);
	}
	double unitLastPos(size_t ui) const {
		return unitLastPosOf(units[ui]);
	}

	bool ensureBits(Unit& u) {
		if (u.spam)
			return true;
		if (!u.bitsInit) {
			const uint64_t count = unitLocalCount(u);
			u.judge.reset(count);
			u.hit.reset(count);
			u.bitsInit = true;
		}
		return true;
	}
	void ensureRegBits(Unit& u) {
		if (!u.regBitsInit) {
			u.regJudge.reset(u.notes.size());
			u.regHit.reset(u.notes.size());
			u.regBitsInit = true;
		}
	}

	ShardedNoteStore() = default;
	~ShardedNoteStore() = default;
	ShardedNoteStore(const ShardedNoteStore&) = delete;
	ShardedNoteStore& operator=(const ShardedNoteStore&) = delete;

	int64_t size() const { return totalNotes; }
	bool empty() const { return totalNotes == 0; }
	size_t shardCount() const { return units.size(); }

	void clear() {
		gSpamMapEpoch.fetch_add(1ull, std::memory_order_relaxed);
		units.clear();
		totalNotes = 0;
		skipGroups.clear();
		tc = TimeCursor();
		jc = JudgeCursor();
		emittedIds.clear();
		passActive = false;
		skipPassFirstId = 0;
		skipPassEndId = 0;
	}

	bool adoptDecoded(std::vector<ChartNote>&& all) {
		std::vector<fvc8::SpamTrack> none;
		return adoptChart(std::move(all), none);
	}

	bool adoptChart(std::vector<ChartNote>&& all, const std::vector<fvc8::SpamTrack>& tracks) {
		clear();
		std::vector<ChartNote> notes = std::move(all);
		bool sorted = true;
		for (size_t i = 1; i < notes.size(); ++i)
			if (notes[i].pos < notes[i - 1].pos) { sorted = false; break; }
		if (!sorted) {
			std::stable_sort(notes.begin(), notes.end(), [](const ChartNote& a, const ChartNote& b) { return a.pos < b.pos; });
		}
		std::vector<fvc8::SpamTrack> tr = tracks;
		for (const fvc8::SpamTrack& t : tr) {
			if (t.countHi != 0ull) {
				clear();
				return false;
			}
		}
		std::stable_sort(tr.begin(), tr.end(), [](const fvc8::SpamTrack& a, const fvc8::SpamTrack& b) {
			return a.basePos < b.basePos;
		});
		std::vector<std::vector<fvc8::SpamTrack>> groups;
		double groupMaxLast = 0.0;
		for (const auto& t : tr) {
			const double tLast = fvc8::spamTrackLastPos(t);
			if (!groups.empty() && t.basePos <= groupMaxLast) {
				// Overlapping markers are allowed on different columns. They
				// share one unit whose local ids stay time-ordered by
				// (position, track). The same column still conflicts.
				for (const auto& prev : groups.back()) {
					if (spamSameColumn(prev, t) && t.basePos <= fvc8::spamTrackLastPos(prev)) {
						clear();
						return false;
					}
				}
				groups.back().push_back(t);
				if (tLast > groupMaxLast) groupMaxLast = tLast;
			} else {
				groups.push_back({t});
				groupMaxLast = tLast;
			}
		}
		size_t ni = 0, gi = 0;
		Unit cur;
		bool haveCur = false;
		auto flushCur = [&]() {
			if (!haveCur) return;
			cur.noteCount = cur.notes.size();
			if (!cur.notes.empty()) {
				cur.firstPos = cur.notes.front().pos;
				cur.lastPos = cur.notes.back().pos;
			}
			units.push_back(std::move(cur));
			cur = Unit();
			haveCur = false;
		};
		while (ni < notes.size() || gi < groups.size()) {
			if (gi < groups.size() && (ni >= notes.size() || notes[ni].pos > groups[gi][0].basePos)) {
				flushCur();
				Unit u;
				u.spam = true;
				u.spamTracks = groups[gi];
				u.spamAligned = spamTracksAligned(u.spamTracks);
				u.spamBlocks.resize(u.spamTracks.size());
				u.sec = secondOf(u.spamTracks[0].basePos);
				const double groupBase = u.spamTracks[0].basePos;
				double groupLast = fvc8::spamTrackLastPos(u.spamTracks[0]);
				for (const auto& t : u.spamTracks) {
					const double tl = fvc8::spamTrackLastPos(t);
					if (tl > groupLast) groupLast = tl;
				}
				// Absorb sparse regular notes strictly inside the marker span.
				// A regular note strictly inside a track may not share its column.
				while (ni < notes.size() && notes[ni].pos > groupBase && notes[ni].pos < groupLast) {
					const ChartNote& rn = notes[ni];
					for (const auto& t : u.spamTracks) {
						if (fvc8::spamTrackInteriorSameColumn(t, rn.pos, rn.idx, rn.kindLo & 0xFFu)) {
							clear();
							return false;
						}
					}
					u.notes.push_back(rn);
					++ni;
				}
				u.noteCount = unitLocalCount(u);
				u.firstPos = unitFirstPosOf(u);
				u.lastPos = unitLastPosOf(u);
				units.push_back(std::move(u));
				++gi;
				continue;
			}
			const ChartNote& n = notes[ni++];
			const int64_t sec = secondOf(n.pos);
			if (!haveCur || cur.sec != sec) {
				flushCur();
				haveCur = true;
				cur = Unit();
				cur.sec = sec;
			}
			cur.notes.push_back(n);
		}
		flushCur();
		rebuildTotals();
		return true;
	}

	bool getNoteFields(int64_t id, double& pos, double& dur, uint64_t& kind) {
		pos = 0.0; dur = 0.0; kind = 0;
		if (id < 0 || id >= totalNotes) return false;
		const size_t ui = unitById(id);
		if (ui >= units.size()) return false;
		const Unit& u = units[ui];
		const uint64_t local = (uint64_t)(id - u.baseId);
		if (local >= (uint64_t)u.noteCount) return false;
		const ChartNote n = unitNoteAtLocal(u, local);
		pos = n.pos; dur = n.dur; kind = chart_kindOf(n);
		return true;
	}

	bool noteAt(int64_t id, ChartNote& out) {
		if (id < 0 || id >= totalNotes) return false;
		const size_t ui = unitById(id);
		if (ui >= units.size()) return false;
		const Unit& u = units[ui];
		const uint64_t local = (uint64_t)(id - u.baseId);
		if (local >= (uint64_t)u.noteCount) return false;
		out = unitNoteAtLocal(u, local);
		return true;
	}

	double getNote_pos(int64_t id) { double p, d; uint64_t k; if (!getNoteFields(id, p, d, k)) return 0.0; return p; }
	double getNote_dur(int64_t id) { double p, d; uint64_t k; if (!getNoteFields(id, p, d, k)) return 0.0; return d; }
	uint64_t getNote_kind(int64_t id) { double p, d; uint64_t k; if (!getNoteFields(id, p, d, k)) return 0; return k; }
	double notePositionAt(int64_t id) { return getNote_pos(id); }

	int64_t lowerBoundPos(double target) {
		if (units.empty()) return 0;
		size_t lo = 0, hi = units.size();
		while (lo < hi) {
			const size_t mid = lo + (hi - lo) / 2;
			if (unitLastPos(mid) < target) lo = mid + 1; else hi = mid;
		}
		for (size_t ui = lo; ui < units.size(); ++ui) {
			const Unit& u = units[ui];
			const int64_t base = u.baseId;
			if (u.spam) {
				const uint64_t loc = unitMixed(u) ? mixedFirstLocalAtOrAfter(u, target, false)
					: spamFirstLocalAtOrAfter(u, target, false);
				if (loc != ~0ull && loc < u.noteCount) return base + (int64_t)loc;
			} else {
				const auto it = std::lower_bound(u.notes.begin(), u.notes.end(), target, posLess);
				const int64_t idx = (int64_t)(it - u.notes.begin());
				if (idx < (int64_t)u.notes.size()) return base + (int64_t)idx;
			}
		}
		return totalNotes;
	}

	int64_t upperBoundPos(double target) {
		if (units.empty()) return 0;
		size_t lo = 0, hi = units.size();
		while (lo < hi) {
			const size_t mid = lo + (hi - lo) / 2;
			if (unitLastPos(mid) <= target) lo = mid + 1; else hi = mid;
		}
		for (size_t ui = lo; ui < units.size(); ++ui) {
			const Unit& u = units[ui];
			const int64_t base = u.baseId;
			if (u.spam) {
				const uint64_t loc = unitMixed(u) ? mixedFirstLocalAtOrAfter(u, target, true)
					: spamFirstLocalAtOrAfter(u, target, true);
				if (loc != ~0ull && loc < u.noteCount) return base + (int64_t)loc;
			} else {
				const auto it = std::upper_bound(u.notes.begin(), u.notes.end(), target, [](double v, const ChartNote& n) { return v < n.pos; });
				const int64_t idx = (int64_t)(it - u.notes.begin());
				if (idx < (int64_t)u.notes.size()) return base + idx;
			}
		}
		return totalNotes;
	}

	size_t routeOf(double pos) const {
		const int64_t sec = secondOf(pos);
		size_t lo = 0, hi = units.size();
		while (lo < hi) {
			const size_t mid = lo + (hi - lo) / 2;
			if (units[mid].sec < sec) lo = mid + 1; else hi = mid;
		}
		for (size_t i = lo; i < units.size() && units[i].sec == sec; ++i)
			if (!units[i].spam) return i;
		return units.size();
	}

	size_t shardLowerBound(size_t ui, double pos) {
		if (ui >= units.size()) return 0;
		if (units[ui].spam) materializeSpam(units[ui]);
		const auto it = std::lower_bound(units[ui].notes.begin(), units[ui].notes.end(), pos, posLess);
		return (size_t)(it - units[ui].notes.begin());
	}

	int64_t shardBaseId(size_t ui) const { return ui < units.size() ? units[ui].baseId : totalNotes; }

#ifdef CHART_FILE_TEST
	size_t debugSkipBitBytes() const { return emittedIds.capacity() * sizeof(int64_t); }
	size_t debugSpamJudgementBytes() const {
		size_t n = 0;
		for (const Unit& u : units)
			if (u.spam) for (const auto& b : u.spamBlocks) n += b.capacity() * sizeof(SpamBlock);
		return n;
	}
#endif

	size_t createUnit(int64_t sec) {
		Unit u;
		u.sec = sec;
		size_t lo = 0, hi = units.size();
		while (lo < hi) {
			const size_t mid = lo + (hi - lo) / 2;
			if (units[mid].sec < sec) lo = mid + 1; else hi = mid;
		}
		units.insert(units.begin() + (long)lo, std::move(u));
		rebuildTotals();
		return lo;
	}

	bool hasSpamUnits() const {
		for (const Unit& u : units) if (u.spam) return true;
		return false;
	}

	bool spamColumnConflictAt(double pos, uint32_t idx, uint32_t lane) const {
		for (const Unit& u : units) {
			if (!u.spam) continue;
			for (const auto& t : u.spamTracks)
				if (fvc8::spamTrackInteriorSameColumn(t, pos, idx, lane)) return true;
		}
		return false;
	}

	size_t spamUnitContaining(double pos, bool inclusive) const {
		for (size_t i = 0; i < units.size(); ++i) {
			const Unit& u = units[i];
			if (!u.spam) continue;
			const double first = unitFirstPosOf(u);
			const double last = unitLastPosOf(u);
			if (inclusive ? (pos >= first && pos <= last) : (pos > first && pos < last)) return i;
		}
		return units.size();
	}

	int64_t insertIntoSpamUnit(size_t ui, const ChartNote& cn) {
		Unit& mu = units[ui];
		auto it = std::upper_bound(mu.notes.begin(), mu.notes.end(), cn.pos,
			[](double v, const ChartNote& n) { return v < n.pos; });
		const size_t slot = (size_t)(it - mu.notes.begin());
		mu.notes.insert(it, cn);
		if (mu.regBitsInit) {
			mu.regJudge.insertBlock(slot, 1);
			mu.regHit.insertBlock(slot, 1);
		}
		const uint64_t local = mixedLocalOfRegular(mu, slot);
		rebuildTotals();
		return units[ui].baseId + (int64_t)local;
	}

	int64_t add(const ChartNote& cn) {
		if (spamColumnConflictAt(cn.pos, cn.idx, cn.kindLo & 0xFFu)) return -1;
		const int64_t sec = secondOf(cn.pos);
		bool hasSpam = false;
		for (const Unit& u : units) if (u.spam) { hasSpam = true; break; }
		size_t ui = units.size();
		if (!hasSpam) {
			ui = findUnitBySec(sec);
			if (ui == units.size()) ui = createUnit(sec);
		} else {
			// A regular note inside a spam track materializes that track.
			// Otherwise place the note in the nearest same-second regular unit
			// without crossing a track.
			size_t lo = 0, hi = units.size();
			while (lo < hi) {
				const size_t mid = lo + (hi - lo) / 2;
				if (unitLastPos(mid) < cn.pos) lo = mid + 1; else hi = mid;
			}
			for (size_t i = lo; i < units.size(); ++i) {
				Unit& u = units[i];
				if (u.firstPos > cn.pos) break;
				if (u.spam) {
					const double first = unitFirstPosOf(u);
					const double last = unitLastPosOf(u);
					if (cn.pos > first && cn.pos < last)
						return insertIntoSpamUnit(i, cn);
					if (cn.pos == first) {
						Unit nu;
						nu.sec = sec;
						nu.notes.push_back(cn);
						nu.noteCount = 1;
						nu.firstPos = cn.pos;
						nu.lastPos = cn.pos;
						units.insert(units.begin() + (long)i, std::move(nu));
						rebuildTotals();
						return units[i].baseId;
					}
					if (cn.pos == last) {
						Unit nu;
						nu.sec = sec;
						nu.notes.push_back(cn);
						nu.noteCount = 1;
						nu.firstPos = cn.pos;
						nu.lastPos = cn.pos;
						size_t at = i + 1;
						while (at < units.size() && unitFirstPos(at) <= cn.pos) ++at;
						units.insert(units.begin() + (long)at, std::move(nu));
						rebuildTotals();
						return units[at].baseId;
					}
				}
			}
			if (ui == units.size()) {
				for (size_t i = 0; i < units.size(); ++i) {
					const Unit& u = units[i];
					if (u.spam || u.sec != sec) continue;
					const double loP = unitFirstPos(i), hiP = unitLastPos(i);
					if (cn.pos >= loP && cn.pos <= hiP) { ui = i; break; }
				}
			}
			if (ui == units.size()) {
				// Find the same-second regular unit with no spam track between.
				for (size_t i = 0; i < units.size(); ++i) {
					const Unit& u = units[i];
					if (u.spam || u.sec != sec) continue;
					bool blocked = false;
					const double loP = cn.pos < unitFirstPos(i) ? cn.pos : unitFirstPos(i);
					const double hiP = cn.pos > unitLastPos(i) ? cn.pos : unitLastPos(i);
					for (const Unit& s : units) {
						if (!s.spam) continue;
						if (unitLastPosOf(s) > loP && s.firstPos < hiP) { blocked = true; break; }
					}
					if (!blocked) { ui = i; break; }
				}
			}
			if (ui == units.size()) {
				Unit nu;
				nu.sec = sec;
				size_t at = 0;
				while (at < units.size() && unitFirstPos(at) <= cn.pos) ++at;
				units.insert(units.begin() + (long)at, std::move(nu));
				rebuildTotals();
				ui = at;
			}
		}
		Unit& u = units[ui];
		const auto it = std::upper_bound(u.notes.begin(), u.notes.end(), cn.pos, [](double v, const ChartNote& n) { return v < n.pos; });
		const size_t slot = (size_t)(it - u.notes.begin());
		u.notes.insert(it, cn);
		if (u.bitsInit) { u.judge.insertBlock(slot, 1); u.hit.insertBlock(slot, 1); }
		u.noteCount = u.notes.size();
		rebuildTotals();
		return units[ui].baseId + (int64_t)slot;
	}

	int64_t insertAtId(int64_t id, const ChartNote& cn) {
		if (spamColumnConflictAt(cn.pos, cn.idx, cn.kindLo & 0xFFu)) return -1;
		if (hasSpamUnits() && spamUnitContaining(cn.pos, true) < units.size()) {
			const size_t su = spamUnitContaining(cn.pos, false);
			if (su < units.size()) return insertIntoSpamUnit(su, cn);
			return add(cn);
		}
		if (id < 0) id = 0;
		if (id >= totalNotes) return add(cn);
		const size_t ui = unitById(id);
		if (ui >= units.size()) return add(cn);
		if (units[ui].spam) return add(cn);
		if (units[ui].sec != secondOf(cn.pos)) return add(cn);
		Unit& u = units[ui];
		size_t slot = (size_t)(id - u.baseId);
		if (slot > u.notes.size()) slot = u.notes.size();
		u.notes.insert(u.notes.begin() + (long)slot, cn);
		if (u.bitsInit) { u.judge.insertBlock(slot, 1); u.hit.insertBlock(slot, 1); }
		u.noteCount = u.notes.size();
		rebuildTotals();
		return units[ui].baseId + (int64_t)slot;
	}

	void insertPlanned(size_t ui, size_t slot, const ChartNote* cns, size_t m) {
		if (ui >= units.size() || m == 0) return;
		Unit& u = units[ui];
		if (u.spam) materializeSpam(u);
		if (slot > u.notes.size()) slot = u.notes.size();
		u.notes.insert(u.notes.begin() + (long)slot, cns, cns + m);
		if (u.bitsInit) { u.judge.insertBlock(slot, m); u.hit.insertBlock(slot, m); }
		u.noteCount = u.notes.size();
	}

	void rebuildAccounting(const std::vector<size_t>&) { rebuildTotals(); }

	static inline uint32_t edWrapMod(int64_t v, uint32_t m) {
		if (m <= 1u) return 0u;
		const int64_t r = v % (int64_t)m;
		return (uint32_t)(r < 0 ? r + m : r);
	}

	static inline bool edSegment(const Unit& u, int64_t lo, int64_t hi, size_t& a, size_t& n) {
		const int64_t uLo = u.baseId;
		const int64_t uHi = u.baseId + (int64_t)u.notes.size() - 1;
		if (uHi < lo || uLo > hi) return false;
		const int64_t sLo = lo > uLo ? lo : uLo;
		const int64_t sHi = hi < uHi ? hi : uHi;
		if (sLo > sHi) return false;
		a = (size_t)(sLo - uLo);
		n = (size_t)(sHi - sLo + 1);
		return true;
	}

	static inline void edShiftOneScalar(ChartNote& n, uint32_t di, uint32_t dl,
			uint32_t m, uint32_t s) {
		n.idx = (uint32_t)(((uint64_t)n.idx + di) % m);
		const uint32_t lane = (uint32_t)(((uint64_t)(n.kindLo & 0xFFu) + dl) % s);
		n.kindLo = (n.kindLo & 0xFFFFFF00u) | lane;
	}

#if FVC_EDIT_SSE2
	static inline void edLoadPairs4(const ChartNote* notes, __m128i& idx, __m128i& kind) {
		const __m128i a = _mm_unpacklo_epi64(
			_mm_loadl_epi64(reinterpret_cast<const __m128i*>(&notes[0].idx)),
			_mm_loadl_epi64(reinterpret_cast<const __m128i*>(&notes[1].idx)));
		const __m128i b = _mm_unpacklo_epi64(
			_mm_loadl_epi64(reinterpret_cast<const __m128i*>(&notes[2].idx)),
			_mm_loadl_epi64(reinterpret_cast<const __m128i*>(&notes[3].idx)));
		idx = _mm_unpacklo_epi64(_mm_shuffle_epi32(a, _MM_SHUFFLE(2, 2, 2, 0)),
			_mm_shuffle_epi32(b, _MM_SHUFFLE(2, 2, 2, 0)));
		kind = _mm_unpacklo_epi64(_mm_shuffle_epi32(a, _MM_SHUFFLE(3, 3, 3, 1)),
			_mm_shuffle_epi32(b, _MM_SHUFFLE(3, 3, 3, 1)));
	}
	static inline void edStorePairs4(ChartNote* notes, __m128i idx, __m128i kind) {
		const __m128i p01 = _mm_unpacklo_epi32(idx, kind);
		const __m128i p23 = _mm_unpackhi_epi32(idx, kind);
		_mm_storel_epi64(reinterpret_cast<__m128i*>(&notes[0].idx), p01);
		_mm_storel_epi64(reinterpret_cast<__m128i*>(&notes[1].idx), _mm_srli_si128(p01, 8));
		_mm_storel_epi64(reinterpret_cast<__m128i*>(&notes[2].idx), p23);
		_mm_storel_epi64(reinterpret_cast<__m128i*>(&notes[3].idx), _mm_srli_si128(p23, 8));
	}
#endif

	int64_t indexBoundsRange(int64_t lo, int64_t hi, uint32_t& minIdx, uint32_t& maxIdx) {
		minIdx = 0xFFFFFFFFu;
		maxIdx = 0u;
		if (hi < lo || totalNotes <= 0) return 0;
		if (lo < 0) lo = 0;
		if (hi >= totalNotes) hi = totalNotes - 1;
		if (lo > hi) return 0;
		int64_t seen = 0;
		for (size_t ui = unitById(lo); ui < units.size(); ++ui) {
			Unit& u = units[ui];
			if (u.baseId > hi) break;
			if (u.spam) {
				const int64_t uLo = u.baseId;
				const int64_t uHi = u.baseId + u.noteCount - 1;
				const int64_t sLo = lo > uLo ? lo : uLo;
				const int64_t sHi = hi < uHi ? hi : uHi;
				if (sLo > sHi) continue;
				const uint64_t k = (uint64_t)spamTrackCount(u);
				const uint64_t loL = (uint64_t)(sLo - uLo);
				const uint64_t hiL = (uint64_t)(sHi - uLo);
				if (unitMixed(u)) {
					auto regComp = [&](size_t r) { return mixedLocalOfRegular(u, r); };
					size_t ra = 0, rb = u.notes.size();
					while (ra < rb) {
						const size_t mid = ra + (rb - ra) / 2;
						if (regComp(mid) < loL) ra = mid + 1; else rb = mid;
					}
					const size_t rFirst = ra;
					rb = u.notes.size();
					while (ra < rb) {
						const size_t mid = ra + (rb - ra) / 2;
						if (regComp(mid) <= hiL) ra = mid + 1; else rb = mid;
					}
					for (size_t r = rFirst; r < ra; ++r) {
						const uint32_t v = u.notes[r].idx;
						if (v < minIdx) minIdx = v;
						if (v > maxIdx) maxIdx = v;
					}
					const bool aligned = spamUnitAligned(u);
					for (uint32_t track = 0; track < (uint32_t)u.spamTracks.size(); ++track) {
						const auto& tr = u.spamTracks[track];
						auto compOf = [&](uint64_t ni) -> uint64_t {
							const uint64_t sl = k == 1u ? ni
								: (aligned ? ni * k + (uint64_t)track : spamLocalOfTrack(u.spamTracks, track, ni));
							return mixedLocalOfSpamLocal(u, sl, fvc8::spamTrackPos(tr.basePos, tr.step, ni));
						};
						uint64_t a2 = 0, b2 = tr.count;
						while (a2 < b2) {
							const uint64_t mid = a2 + (b2 - a2) / 2ull;
							if (compOf(mid) < loL) a2 = mid + 1ull; else b2 = mid;
						}
						const uint64_t first = a2;
						b2 = tr.count;
						while (a2 < b2) {
							const uint64_t mid = a2 + (b2 - a2) / 2ull;
							if (compOf(mid) <= hiL) a2 = mid + 1ull; else b2 = mid;
						}
						if (a2 <= first) continue;
						const uint32_t v = tr.idx;
						if (v < minIdx) minIdx = v;
						if (v > maxIdx) maxIdx = v;
					}
				} else {
				for (uint64_t track = 0; track < k; ++track) {
					if (!spamTrackHasLocalInRange(u, (uint32_t)track, loL, hiL)) continue;
					const uint32_t v = u.spamTracks[(size_t)track].idx;
					if (v < minIdx) minIdx = v;
					if (v > maxIdx) maxIdx = v;
				}
				}
				seen += sHi - sLo + 1;
				continue;
			}
			size_t a = 0, n = 0;
			if (!edSegment(u, lo, hi, a, n)) continue;
			const ChartNote* notes = u.notes.data() + a;
			for (size_t k = 0; k < n; ++k) {
				const uint32_t v = notes[k].idx;
				if (v < minIdx) minIdx = v;
				if (v > maxIdx) maxIdx = v;
			}
			seen += (int64_t)n;
		}
		return seen;
	}

	bool transformRangeHitsSpam(int64_t lo, int64_t hi, bool mirror, uint32_t sum,
			uint32_t di, uint32_t dl, uint32_t m, uint32_t s) const {
		std::vector<const Unit*> untouched;
		for (const Unit& u : units) {
			if (!u.spam) continue;
			const int64_t uLo = u.baseId;
			const int64_t uHi = u.baseId + (int64_t)u.noteCount - 1;
			if (uHi < lo || uLo > hi) untouched.push_back(&u);
		}
		if (untouched.empty()) return false;
		for (size_t ui = unitById(lo); ui < units.size(); ++ui) {
			const Unit& u = units[ui];
			if (u.baseId > hi) break;
			const int64_t uLo = u.baseId;
			const int64_t uHi = u.baseId + (int64_t)u.noteCount - 1;
			const int64_t sLo = lo > uLo ? lo : uLo;
			const int64_t sHi = hi < uHi ? hi : uHi;
			if (sLo > sHi) continue;
			for (int64_t id = sLo; id <= sHi; ++id) {
				const ChartNote cn = unitNoteAtLocal(u, (uint64_t)(id - uLo));
				const uint32_t newIdx = mirror ? (uint32_t)(sum - cn.idx)
					: (uint32_t)(((uint64_t)cn.idx + di) % m);
				const uint32_t newLane = mirror ? (cn.kindLo & 0xFFu)
					: (uint32_t)(((uint64_t)(cn.kindLo & 0xFFu) + dl) % s);
				for (const Unit* su : untouched) {
					for (const auto& t : su->spamTracks) {
						if (fvc8::spamTrackInteriorSameColumn(t, cn.pos, newIdx, newLane))
							return true;
					}
				}
			}
		}
		return false;
	}

	int64_t mirrorIndexRange(int64_t lo, int64_t hi, uint32_t sum) {
		if (hi < lo || totalNotes <= 0) return 0;
		if (lo < 0) lo = 0;
		if (hi >= totalNotes) hi = totalNotes - 1;
		if (lo > hi) return 0;
		if (transformRangeHitsSpam(lo, hi, true, sum, 0, 0, 1, 1)) return 0;
		int64_t flipped = 0;
		for (size_t ui = unitById(lo); ui < units.size(); ++ui) {
			Unit& u = units[ui];
			if (u.baseId > hi) break;
			if (u.spam) materializeSpam(u);
			size_t a = 0, n = 0;
			if (!edSegment(u, lo, hi, a, n)) continue;
			ChartNote* notes = u.notes.data() + a;
			size_t k = 0;
#if FVC_EDIT_SSE2
			const __m128i vsum = _mm_set1_epi32((int)sum);
			for (; k + 4 <= n; k += 4) {
				__m128i idx, kind;
				edLoadPairs4(notes + k, idx, kind);
				idx = _mm_sub_epi32(vsum, idx);
				edStorePairs4(notes + k, idx, kind);
			}
#endif
			for (; k < n; ++k) notes[k].idx = sum - notes[k].idx;
			flipped += (int64_t)n;
		}
		return flipped;
	}

	int64_t shiftRange(int64_t lo, int64_t hi, int32_t dIndex, int32_t dLane,
			uint32_t mania, uint32_t strumlineCount) {
		if (hi < lo || totalNotes <= 0) return 0;
		if (mania < 1u) mania = 1u;
		if (strumlineCount < 1u) strumlineCount = 1u;
		if (strumlineCount > 256u) strumlineCount = 256u;
		if (lo < 0) lo = 0;
		if (hi >= totalNotes) hi = totalNotes - 1;
		if (lo > hi) return 0;
		const uint32_t m = mania, s = strumlineCount;
		const uint32_t di = edWrapMod(dIndex, m);
		const uint32_t dl = edWrapMod(dLane, s);
		if (transformRangeHitsSpam(lo, hi, false, 0, di, dl, m, s)) return 0;
		int64_t shifted = 0;
		for (size_t ui = unitById(lo); ui < units.size(); ++ui) {
			Unit& u = units[ui];
			if (u.baseId > hi) break;
			if (u.spam) materializeSpam(u);
			size_t a = 0, n = 0;
			if (!edSegment(u, lo, hi, a, n)) continue;
			ChartNote* notes = u.notes.data() + a;
			size_t k = 0;
#if FVC_EDIT_SSE2
			if (m <= 0x40000000u && s <= 0x100u) {
				const __m128i signBit = _mm_set1_epi32((int)0x80000000u);
				const __m128i vm = _mm_set1_epi32((int)m);
				const __m128i vmx = _mm_xor_si128(vm, signBit);
				const __m128i vm1 = _mm_set1_epi32((int)m - 1);
				const __m128i vs = _mm_set1_epi32((int)s);
				const __m128i vsx = _mm_xor_si128(vs, signBit);
				const __m128i vs1 = _mm_set1_epi32((int)s - 1);
				const __m128i vdi = _mm_set1_epi32((int)di);
				const __m128i vdl = _mm_set1_epi32((int)dl);
				const __m128i laneMask = _mm_set1_epi32(0xFF);
				const __m128i kindKeep = _mm_set1_epi32((int)0xFFFFFF00u);
				for (; k + 4 <= n; k += 4) {
					__m128i idx, kind;
					edLoadPairs4(notes + k, idx, kind);
					const __m128i lanes = _mm_and_si128(kind, laneMask);
					const __m128i idxOk = _mm_cmpgt_epi32(vmx, _mm_xor_si128(idx, signBit));
					const __m128i laneOk = _mm_cmpgt_epi32(vsx, _mm_xor_si128(lanes, signBit));
					if (_mm_movemask_epi8(_mm_and_si128(idxOk, laneOk)) != 0xFFFF) {
						for (size_t t = k; t < k + 4; ++t) edShiftOneScalar(notes[t], di, dl, m, s);
						continue;
					}
					const __m128i isum = _mm_add_epi32(idx, vdi);
					const __m128i icmp = _mm_cmpgt_epi32(isum, vm1);
					idx = _mm_or_si128(_mm_and_si128(icmp, _mm_sub_epi32(isum, vm)),
						_mm_andnot_si128(icmp, isum));
					const __m128i lsum = _mm_add_epi32(lanes, vdl);
					const __m128i lcmp = _mm_cmpgt_epi32(lsum, vs1);
					const __m128i laneNew = _mm_or_si128(_mm_and_si128(lcmp, _mm_sub_epi32(lsum, vs)),
						_mm_andnot_si128(lcmp, lsum));
					kind = _mm_or_si128(_mm_and_si128(kind, kindKeep), laneNew);
					edStorePairs4(notes + k, idx, kind);
				}
			}
#endif
			for (; k < n; ++k) edShiftOneScalar(notes[k], di, dl, m, s);
			shifted += (int64_t)n;
		}
		return shifted;
	}

	void remove(int64_t id) {
		if (id < 0 || id >= totalNotes) return;
		const size_t ui = unitById(id);
		if (ui >= units.size()) return;
		if (units[ui].spam) materializeSpam(units[ui]);
		{
			Unit& u = units[ui];
			const size_t local = (size_t)(id - u.baseId);
			if (local >= u.notes.size()) return;
			u.notes.erase(u.notes.begin() + (long)local);
			if (u.bitsInit) { u.judge.eraseBlock(local, 1); u.hit.eraseBlock(local, 1); }
			u.noteCount = u.notes.size();
		}
		if (units[ui].notes.empty())
			units.erase(units.begin() + (long)ui);
		rebuildTotals();
	}

	int64_t replaceAtId(int64_t id, const ChartNote& cn) {
		if (id < 0 || id >= totalNotes) return -1;
		if (spamColumnConflictAt(cn.pos, cn.idx, cn.kindLo & 0xFFu)) return -1;
		const size_t ui = unitById(id);
		if (ui >= units.size()) return -1;
		if (!units[ui].spam && spamUnitContaining(cn.pos, true) < units.size()) {
			const bool strict = spamUnitContaining(cn.pos, false) < units.size();
			remove(id);
			if (strict) {
				const size_t su = spamUnitContaining(cn.pos, false);
				if (su < units.size()) return insertIntoSpamUnit(su, cn);
			}
			return add(cn);
		}
		if (units[ui].spam) materializeSpam(units[ui]);
		Unit& u = units[ui];
		const size_t local = (size_t)(id - u.baseId);
		if (local >= u.notes.size()) return -1;
		if (secondOf(cn.pos) != u.sec) {
			remove(id);
			return add(cn);
		}
		size_t slot = local;
		if (cn.pos == u.notes[local].pos) {
			u.notes[local] = cn;
		} else {
			u.notes.erase(u.notes.begin() + (long)local);
			const auto it = std::upper_bound(u.notes.begin(), u.notes.end(), cn.pos,
				[](double v, const ChartNote& n) { return v < n.pos; });
			slot = (size_t)(it - u.notes.begin());
			u.notes.insert(it, cn);
			if (u.bitsInit) {
				u.judge.eraseBlock(local, 1); u.hit.eraseBlock(local, 1);
				u.judge.insertBlock(slot, 1); u.hit.insertBlock(slot, 1);
			}
		}
		u.noteCount = u.notes.size();
		rebuildTotals();
		return units[ui].baseId + (int64_t)slot;
	}

	void postRemoveOpenShards() { rebuildTotals(); }

	void setMixedJudgeStateRange(Unit& u, uint64_t loLocal, uint64_t hiLocal, int state) {
		if (loLocal > hiLocal || !unitMixed(u)) return;
		const bool judged = (state & 1) != 0;
		const bool hit = (state & 2) != 0;
		const size_t R = u.notes.size();
		auto regComp = [&](size_t r) { return mixedLocalOfRegular(u, r); };
		size_t lo = 0, hi = R;
		while (lo < hi) {
			const size_t mid = lo + (hi - lo) / 2;
			if (regComp(mid) < loLocal) lo = mid + 1; else hi = mid;
		}
		const size_t rLo = lo;
		lo = rLo; hi = R;
		while (lo < hi) {
			const size_t mid = lo + (hi - lo) / 2;
			if (regComp(mid) <= hiLocal) lo = mid + 1; else hi = mid;
		}
		const size_t rHi = lo;
		if (rLo < rHi) {
			ensureRegBits(u);
			for (size_t r = rLo; r < rHi; ++r) {
				u.regJudge.set(r, judged);
				u.regHit.set(r, hit);
			}
		}
		const uint64_t SP = unitSpamLocalCount(u);
		auto spamComp = [&](uint64_t s) { return mixedSpamCompositeLocal(u, s); };
		uint64_t a = 0, b = SP;
		while (a < b) {
			const uint64_t mid = a + (b - a) / 2;
			if (spamComp(mid) < loLocal) a = mid + 1; else b = mid;
		}
		const uint64_t sLo = a;
		a = sLo; b = SP;
		while (a < b) {
			const uint64_t mid = a + (b - a) / 2;
			if (spamComp(mid) <= hiLocal) a = mid + 1; else b = mid;
		}
		const uint64_t sHi = a;
		if (sLo < sHi) spamAssign(u, (int64_t)sLo, (int64_t)(sHi - 1ull), state);
	}

	bool getJudge(int64_t id) {
		if (id < 0 || id >= totalNotes) return false;
		const size_t ui = unitById(id);
		if (ui >= units.size()) return false;
		Unit& u = units[ui];
		const uint64_t local = (uint64_t)(id - u.baseId);
		if (u.spam) {
			if (unitMixed(u)) {
				bool isReg = false; ChartNote tmp{}; uint32_t tr = 0; uint64_t ni = 0;
				if (!mixedDecodeLocal(u, local, isReg, tmp, tr, ni)) return false;
				if (isReg) { ensureRegBits(u); return u.regJudge.get((size_t)ni); }
				return (spamGetStateAt(u, tr, ni) & 1u) != 0;
			}
			uint32_t track = 0;
			uint64_t noteIdx = 0;
			if (!spamTrackInfo(u, local, track, noteIdx)) return false;
			return (spamGetStateAt(u, track, noteIdx) & 1u) != 0;
		}
		ensureBits(u);
		return u.judge.get(local);
	}
	void setJudge(int64_t id, bool value) {
		if (id < 0 || id >= totalNotes) return;
		const size_t ui = unitById(id);
		if (ui >= units.size()) return;
		Unit& u = units[ui];
		const uint64_t local = (uint64_t)(id - u.baseId);
		if (u.spam) {
			if (unitMixed(u)) {
				bool isReg = false; ChartNote tmp{}; uint32_t tr = 0; uint64_t ni = 0;
				if (!mixedDecodeLocal(u, local, isReg, tmp, tr, ni)) return;
				if (isReg) { ensureRegBits(u); u.regJudge.set((size_t)ni, value); return; }
				const int old = (int)spamGetStateAt(u, tr, ni);
				spamSetStateAt(u, tr, ni, value ? (old | 1) : (old & ~1));
				return;
			}
			uint32_t track = 0;
			uint64_t noteIdx = 0;
			if (!spamTrackInfo(u, local, track, noteIdx)) return;
			const int old = (int)spamGetStateAt(u, track, noteIdx);
			spamSetStateAt(u, track, noteIdx, value ? (old | 1) : (old & ~1));
			return;
		}
		ensureBits(u);
		u.judge.set(local, value);
	}
	bool getHit(int64_t id) {
		if (id < 0 || id >= totalNotes) return false;
		const size_t ui = unitById(id);
		if (ui >= units.size()) return false;
		Unit& u = units[ui];
		const uint64_t local = (uint64_t)(id - u.baseId);
		if (u.spam) {
			if (unitMixed(u)) {
				bool isReg = false; ChartNote tmp{}; uint32_t tr = 0; uint64_t ni = 0;
				if (!mixedDecodeLocal(u, local, isReg, tmp, tr, ni)) return false;
				if (isReg) { ensureRegBits(u); return u.regHit.get((size_t)ni); }
				return (spamGetStateAt(u, tr, ni) & 2u) != 0;
			}
			uint32_t track = 0;
			uint64_t noteIdx = 0;
			if (!spamTrackInfo(u, local, track, noteIdx)) return false;
			return (spamGetStateAt(u, track, noteIdx) & 2u) != 0;
		}
		ensureBits(u);
		return u.hit.get(local);
	}
	void setHit(int64_t id, bool value) {
		if (id < 0 || id >= totalNotes) return;
		const size_t ui = unitById(id);
		if (ui >= units.size()) return;
		Unit& u = units[ui];
		const uint64_t local = (uint64_t)(id - u.baseId);
		if (u.spam) {
			if (unitMixed(u)) {
				bool isReg = false; ChartNote tmp{}; uint32_t tr = 0; uint64_t ni = 0;
				if (!mixedDecodeLocal(u, local, isReg, tmp, tr, ni)) return;
				if (isReg) { ensureRegBits(u); u.regHit.set((size_t)ni, value); return; }
				const int old = (int)spamGetStateAt(u, tr, ni);
				spamSetStateAt(u, tr, ni, value ? (old | 2) : (old & ~2));
				return;
			}
			uint32_t track = 0;
			uint64_t noteIdx = 0;
			if (!spamTrackInfo(u, local, track, noteIdx)) return;
			const int old = (int)spamGetStateAt(u, track, noteIdx);
			spamSetStateAt(u, track, noteIdx, value ? (old | 2) : (old & ~2));
			return;
		}
		ensureBits(u);
		u.hit.set(local, value);
	}
	int getJudgeState(int64_t id) {
		if (id < 0 || id >= totalNotes) return 0;
		const size_t ui = unitById(id);
		if (ui >= units.size()) return 0;
		Unit& u = units[ui];
		const uint64_t local = (uint64_t)(id - u.baseId);
		if (u.spam) {
			if (unitMixed(u)) {
				bool isReg = false; ChartNote tmp{}; uint32_t tr = 0; uint64_t ni = 0;
				if (!mixedDecodeLocal(u, local, isReg, tmp, tr, ni)) return 0;
				if (isReg) { ensureRegBits(u); return (u.regJudge.get((size_t)ni) ? 1 : 0) | (u.regHit.get((size_t)ni) ? 2 : 0); }
				return (int)spamGetStateAt(u, tr, ni);
			}
			uint32_t track = 0;
			uint64_t noteIdx = 0;
			if (!spamTrackInfo(u, local, track, noteIdx)) return 0;
			return (int)spamGetStateAt(u, track, noteIdx);
		}
		ensureBits(u);
		return (u.judge.get(local) ? 1 : 0) | (u.hit.get(local) ? 2 : 0);
	}
	void setJudgeState(int64_t id, int state) {
		if (id < 0 || id >= totalNotes) return;
		const size_t ui = unitById(id);
		if (ui >= units.size()) return;
		Unit& u = units[ui];
		const uint64_t local = (uint64_t)(id - u.baseId);
		if (u.spam) {
			if (unitMixed(u)) {
				bool isReg = false; ChartNote tmp{}; uint32_t tr = 0; uint64_t ni = 0;
				if (!mixedDecodeLocal(u, local, isReg, tmp, tr, ni)) return;
				if (isReg) {
					ensureRegBits(u);
					u.regJudge.set((size_t)ni, (state & 1) != 0);
					u.regHit.set((size_t)ni, (state & 2) != 0);
					return;
				}
				spamSetStateAt(u, tr, ni, state);
				return;
			}
			uint32_t track = 0;
			uint64_t noteIdx = 0;
			if (!spamTrackInfo(u, local, track, noteIdx)) return;
			spamSetStateAt(u, track, noteIdx, state);
			return;
		}
		ensureBits(u);
		u.judge.set(local, (state & 1) != 0);
		u.hit.set(local, (state & 2) != 0);
	}
	void clearJudged() {
		for (auto& u : units) {
			if (u.spam) {
				for (auto& b : u.spamBlocks) b.clear();
				if (u.regBitsInit) { u.regJudge.clearAll(); u.regHit.clearAll(); }
			} else if (u.bitsInit) { u.judge.clearAll(); u.hit.clearAll(); }
		}
	}
	void setJudgeStateRange(int64_t lo, int64_t hi, int state) {
		if (totalNotes <= 0) return;
		if (lo < 0) lo = 0;
		if (hi >= totalNotes) hi = totalNotes - 1;
		if (lo > hi) return;
		const bool judged = (state & 1) != 0;
		const bool hit = (state & 2) != 0;
		size_t ui = unitById(lo);
		int64_t id = lo;
		while (id <= hi && ui < units.size()) {
			Unit& u = units[ui];
			const int64_t uStart = u.baseId;
			const int64_t uEnd = u.baseId + u.noteCount - 1;
			if (uEnd < id) { ++ui; continue; }
			const int64_t a = id > uStart ? id : uStart;
			const int64_t b = hi < uEnd ? hi : uEnd;
			if (a <= b) {
				if (u.spam) {
					if (unitMixed(u)) setMixedJudgeStateRange(u, (uint64_t)(a - uStart), (uint64_t)(b - uStart), state);
					else spamAssign(u, a - uStart, b - uStart, state);
				} else {
					ensureBits(u);
					for (int64_t k = a; k <= b; ++k) {
						const uint64_t local = (uint64_t)(k - uStart);
						u.judge.set(local, judged);
						u.hit.set(local, hit);
					}
				}
			}
			id = b + 1;
			++ui;
		}
	}
	int64_t spamMarkerEndId(int64_t id) const {
		if (id < 0 || id >= totalNotes) return -1;
		const size_t ui = unitById(id);
		if (ui >= units.size()) return -1;
		const Unit& u = units[ui];
		if (!u.spam || u.spamTracks.empty()) return -1;
		return u.baseId + u.noteCount - 1;
	}
	void noteGuid(int64_t id, uint64_t& hi, uint64_t& lo) const {
		if (id < 0 || id >= totalNotes) { hi = 0; lo = 0; return; }
		hi = guidHiOf(id);
		lo = guidLoOf(id);
	}

	int64_t resolveSkipFollowers(int64_t headId, double skipGapSec, int state) {
		if (headId < 0 || headId >= totalNotes) return 0;
		if (!(skipGapSec > 0.0) || headId + 1 >= totalNotes) return 0;
		size_t hUi = unitById(headId);
		if (hUi >= units.size()) return 0;
		Unit& hu = units[hUi];
		const uint64_t hLocal = (uint64_t)(headId - hu.baseId);
		if (hLocal >= hu.noteCount) return 0;
		if (unitMixed(hu)) {
			bool isReg = false;
			ChartNote hcn{};
			uint32_t tr = 0;
			uint64_t ni = 0;
			if (!mixedDecodeLocal(hu, hLocal, isReg, hcn, tr, ni) || isReg) return 0;
			const uint64_t stop = mixedSpamSkipStop(hu, hLocal, hcn.pos, skipGapSec);
			if (stop <= hLocal + 1ull) return 0;
			setMixedJudgeStateRange(hu, hLocal + 1ull, stop - 1ull, state);
			return (int64_t)(stop - hLocal - 1ull);
		}
		if (hu.spam && spamTrackCount(hu) > 1 && spamUnitAligned(hu)) {
			const uint64_t k = (uint64_t)spamTrackCount(hu);
			const uint32_t trackIdx = (uint32_t)(hLocal % k);
			const uint64_t noteIdx = hLocal / k;
			const auto& t = hu.spamTracks[trackIdx];
			if (noteIdx >= t.count) return 0;
			const double p = fvc8::spamTrackPos(t.basePos, t.step, noteIdx);
			const uint64_t lb = spamSkipLowerBound(t, noteIdx + 1, p, skipGapSec);
			int64_t total = 0;
			if (lb > noteIdx + 1) {
				spamAssignTrack(hu, trackIdx, (int64_t)(noteIdx + 1), (int64_t)(lb - 1), state);
				total += (int64_t)(lb - noteIdx - 1);
			}
			return total;
		}
		const double p = unitPosAtLocal(hu, hLocal);
		size_t nUi = hUi;
		uint64_t nLocal = hLocal + 1;
		while (nUi < units.size() && nLocal >= units[nUi].noteCount) { ++nUi; nLocal = 0; }
		if (nUi >= units.size()) return 0;
		if (hu.spam) {
			if (nUi != hUi) return 0;
		} else if (units[nUi].spam) {
			return 0;
		}
		const double np = unitPosAtLocal(units[nUi], nLocal);
		if (!(np > p) || !((np - p) < skipGapSec)) return 0;
		size_t endUi = nUi;
		if (hu.spam) {
			endUi = hUi + 1;
		} else {
			while (endUi < units.size() && !units[endUi].spam) ++endUi;
		}
		size_t lUi = 0;
		uint64_t lLocal = 0;
		const int64_t lo = headId + 1;
		int64_t hi;
		if (seekSkipLandingRange(nUi, nLocal, endUi, p, skipGapSec, lUi, lLocal))
			hi = units[lUi].baseId + (int64_t)lLocal - 1;
		else
			hi = units[endUi - 1].baseId + (int64_t)units[endUi - 1].noteCount - 1;
		if (hi >= totalNotes) hi = totalNotes - 1;
		if (hi < lo) return 0;
		setJudgeStateRange(lo, hi, state);
		return hi - lo + 1;
	}



	void judgeInitUnit(size_t ui, double fromSec, bool useFrom) {
		Unit& u = units[ui];
		jc.ui = ui;
		jc.local = 0;
		jc.headIdx.clear();
		jc.groupSize.clear();
		if (!u.spam) {
			jc.spamMode = false;
			if (useFrom) {
				const auto it = std::lower_bound(u.notes.begin(), u.notes.end(), fromSec, posLess);
				jc.local = (uint64_t)(it - u.notes.begin());
			}
			return;
		}
		jc.spamMode = true;
		jc.regIdx = 0;
		if (!u.notes.empty()) {
			if (useFrom) jc.regIdx = (uint64_t)regularLowerBound(u, fromSec, false);
		}
		const size_t k = u.spamTracks.size();
		jc.headIdx.resize(k);
		jc.groupSize.resize(k);
		for (size_t t = 0; t < k; ++t) {
			const auto& tr = u.spamTracks[t];
			const uint64_t g = spamGroupSize(tr.step, jc.skipGap);
			jc.groupSize[t] = g;
			uint64_t first = 0;
			if (useFrom) {
				const uint64_t lb = spamLowerBoundLocal(tr, fromSec, false);
				if (g > 1ull) {
					const uint64_t rem = lb % g;
					if (rem != 0ull) {
						const uint64_t add = g - rem;
						first = (lb > ~0ull - add) ? tr.count : lb + add;
					} else first = lb;
				} else first = lb;
				if (first > tr.count) first = tr.count;
			}
			jc.headIdx[t] = first;
		}
	}

	int judgePrepare(double fromSec, double skipGapSec) {
		jc = JudgeCursor();
		jc.skipGap = skipGapSec > 0.0 ? skipGapSec : 0.0;
		if (units.empty()) return 0;
		size_t lo = 0, hi = units.size();
		while (lo < hi) {
			const size_t mid = lo + (hi - lo) / 2;
			if (unitLastPos(mid) < fromSec) lo = mid + 1; else hi = mid;
		}
		if (lo >= units.size()) return 0;
		jc.active = true;
		judgeInitUnit(lo, fromSec, true);
		return 1;
	}

	bool judgeNext() {
		if (!jc.active) return false;
		while (jc.ui < units.size()) {
			Unit& u = units[jc.ui];
			if (u.spam && jc.spamMode) {
				uint64_t bestIdx = ~0ull;
				uint32_t bestTrack = 0;
				double bestPos = 0.0;
				for (uint32_t t = 0; t < (uint32_t)u.spamTracks.size(); ++t) {
					const auto& tr = u.spamTracks[t];
					const uint64_t h = jc.headIdx[t];
					if (h >= tr.count) continue;
					const double p = fvc8::spamTrackPos(tr.basePos, tr.step, h);
					if (bestIdx == ~0ull || p < bestPos || (p == bestPos && t < bestTrack)) {
						bestIdx = h;
						bestTrack = t;
						bestPos = p;
					}
				}
				const bool hasReg = jc.regIdx < (uint64_t)u.notes.size();
				const double regPos = hasReg ? u.notes[(size_t)jc.regIdx].pos : 0.0;
				if (hasReg && (bestIdx == ~0ull || regPos < bestPos || regPos == bestPos)) {
					const ChartNote& rn = u.notes[(size_t)jc.regIdx];
					const uint64_t local = mixedLocalOfRegular(u, (size_t)jc.regIdx);
					jc.outId = u.baseId + (int64_t)local;
					jc.outPos = rn.pos;
					jc.outDur = rn.dur;
					jc.outKind = chart_kindOf(rn);
					jc.outFollowers = 0;
					jc.outGroupSize = 1;
					++jc.regIdx;
					return true;
				}
				if (bestIdx != ~0ull) {
					const auto& tr = u.spamTracks[bestTrack];
					uint64_t g = jc.groupSize[bestTrack];
					if (g == 0ull) g = 1ull;
					uint64_t followers = tr.count - 1ull - bestIdx;
					if (followers > g - 1ull) followers = g - 1ull;
					const uint64_t local = unitMixed(u)
						? mixedSpamLocalOfEvent(u, bestTrack, bestIdx)
						: (spamUnitAligned(u)
							? bestIdx * (uint64_t)u.spamTracks.size() + (uint64_t)bestTrack
							: spamLocalOfTrack(u.spamTracks, bestTrack, bestIdx));
					jc.outId = u.baseId + (int64_t)local;
					jc.outPos = bestPos;
					jc.outDur = tr.dur;
					ChartNote cn;
					cn.idx = tr.idx;
					cn.kindLo = tr.kindLo;
					jc.outKind = chart_kindOf(cn);
					jc.outFollowers = followers;
					jc.outGroupSize = g;
					if (tr.count - bestIdx <= g) jc.headIdx[bestTrack] = tr.count;
					else jc.headIdx[bestTrack] = bestIdx + g;
					return true;
				}
				++jc.ui;
				if (jc.ui >= units.size()) break;
				judgeInitUnit(jc.ui, 0.0, false);
				continue;
			}
			if (!u.spam && !jc.spamMode) {
				if (jc.local < (uint64_t)u.notes.size()) {
					const ChartNote& n = u.notes[(size_t)jc.local];
					jc.outId = u.baseId + (int64_t)jc.local;
					jc.outPos = n.pos;
					jc.outDur = n.dur;
					jc.outKind = chart_kindOf(n);
					jc.outFollowers = 0;
					jc.outGroupSize = 1;
					++jc.local;
					return true;
				}
				++jc.ui;
				if (jc.ui >= units.size()) break;
				judgeInitUnit(jc.ui, 0.0, false);
				continue;
			}
			// Mode mismatch (should not happen): reinitialize the unit.
			judgeInitUnit(jc.ui, 0.0, false);
		}
		jc.active = false;
		return false;
	}

	int64_t judgeId() const { return jc.outId; }
	double judgePos() const { return jc.outPos; }
	double judgeDur() const { return jc.outDur; }
	uint64_t judgeKind() const { return jc.outKind; }
	uint64_t judgeFollowers() const { return jc.outFollowers; }
	uint64_t judgeGroupSize() const { return jc.outGroupSize; }
	uint64_t judgeGuidHi() const { return jc.outId >= 0 ? guidHiOf(jc.outId) : 0ull; }
	uint64_t judgeGuidLo() const { return jc.outId >= 0 ? guidLoOf(jc.outId) : 0ull; }

	int64_t judgeResolveFollowers(int64_t headId, double skipGapSec, int state) {
		if (headId < 0 || headId >= totalNotes) return 0;
		const size_t ui = unitById(headId);
		if (ui >= units.size()) return 0;
		Unit& u = units[ui];
		if (!u.spam) return 0;
		const uint64_t local = (uint64_t)(headId - u.baseId);
		uint32_t track = 0;
		uint64_t noteIdx = 0;
		if (unitMixed(u)) {
			bool isReg = false; ChartNote tmp{};
			if (!mixedDecodeLocal(u, local, isReg, tmp, track, noteIdx)) return 0;
			if (isReg) return 0;
		} else if (!spamTrackInfo(u, local, track, noteIdx)) return 0;
		const auto& tr = u.spamTracks[track];
		const uint64_t g = spamGroupSize(tr.step, skipGapSec > 0.0 ? skipGapSec : 0.0);
		if (g <= 1ull || (noteIdx % g) != 0ull) return 0;
		const uint64_t remaining = tr.count - 1ull - noteIdx;
		uint64_t followers = remaining < (g - 1ull) ? remaining : (g - 1ull);
		if (followers == 0ull) return 0;
		const uint64_t lo = noteIdx + 1ull;
		const uint64_t hi = noteIdx + followers;
		if (!spamAssignTail(u, track, lo, hi, (uint8_t)(state & 3)))
			spamAssignTrack(u, track, (int64_t)lo, (int64_t)hi, state);
		return (int64_t)followers;
	}

	int64_t judgeFindPlayerHit(int32_t lane, int32_t index, double posMs, double hitboxMs,
			int32_t strumlineCount) {
		if (totalNotes <= 0 || units.empty()) return -1;
		const double loSec = (posMs - hitboxMs) / 1000.0;
		const double hiSec = (posMs + hitboxMs) / 1000.0;
		if (!(hiSec >= loSec)) return -1;
		size_t ui = 0, hi = units.size();
		while (ui < hi) {
			const size_t mid = ui + (hi - ui) / 2;
			if (unitLastPos(mid) < loSec) ui = mid + 1; else hi = mid;
		}
		const uint32_t wantIndex = (uint32_t)index;
		const double skipGap = fvc8::kNoteSkipGapSec;
		auto laneMatches = [&](uint32_t noteLane) -> bool {
			int32_t clamped;
			if ((int32_t)noteLane < 0) clamped = 0;
			else if (strumlineCount <= 1) clamped = 0;
			else if ((int32_t)noteLane >= strumlineCount) clamped = strumlineCount - 1;
			else clamped = (int32_t)noteLane;
			return clamped == lane;
		};
		for (; ui < units.size(); ++ui) {
			const Unit& u = units[ui];
			if (unitFirstPos(ui) > hiSec) break;
			if (!u.spam) {
				const auto it = std::lower_bound(u.notes.begin(), u.notes.end(), loSec, posLess);
				for (auto cur = it; cur != u.notes.end(); ++cur) {
					if (cur->pos > hiSec) break;
					if (cur->idx != wantIndex) continue;
					if (!laneMatches(cur->kindLo & 0xFFu)) continue;
					const int64_t id = u.baseId + (int64_t)(cur - u.notes.begin());
					if ((getJudgeState(id) & 1) == 0) return id;
				}
				continue;
			}
			int64_t bestId = -1;
			const bool mixed = unitMixed(u);
			if (mixed) {
				for (size_t r = 0; r < u.notes.size(); ++r) {
					const ChartNote& rn = u.notes[r];
					if (rn.pos < loSec) continue;
					if (rn.pos > hiSec) break;
					if (rn.idx != wantIndex) continue;
					if (!laneMatches(rn.kindLo & 0xFFu)) continue;
					const int64_t id = u.baseId + (int64_t)mixedLocalOfRegular(u, r);
					if ((getJudgeState(id) & 1) == 0) { bestId = id; break; }
				}
			}
			for (uint32_t t = 0; t < (uint32_t)u.spamTracks.size(); ++t) {
				const auto& tr = u.spamTracks[t];
				if (tr.idx != wantIndex) continue;
				if (!laneMatches(tr.lane())) continue;
				const uint64_t g = spamGroupSize(tr.step, skipGap);
				const uint64_t lb = spamLowerBoundLocal(tr, loSec, false);
				uint64_t head = 0;
				if (g > 1ull) {
					const uint64_t rem = lb % g;
					head = rem == 0ull ? lb : lb + (g - rem);
				} else head = lb;
				while (head < tr.count) {
					const double p = fvc8::spamTrackPos(tr.basePos, tr.step, head);
					if (p > hiSec) break;
					const int64_t id = u.baseId + (int64_t)(mixed
						? mixedSpamLocalOfEvent(u, t, head)
						: spamLocalOfTrack(u.spamTracks, t, head));
					if ((getJudgeState(id) & 1) == 0) {
						if (bestId < 0 || id < bestId) bestId = id;
						break;
					}
					if (tr.count - head <= g) break;
					head += g;
				}
			}
			if (bestId >= 0) return bestId;
		}
		return -1;
	}

	bool seekFirstAtOrAfter(double target, size_t& outUi, uint64_t& outLocal) const {
		if (units.empty()) return false;
		size_t lo = 0, hi = units.size();
		while (lo < hi) {
			const size_t mid = lo + (hi - lo) / 2;
			if (unitLastPos(mid) < target) lo = mid + 1; else hi = mid;
		}
		while (lo < units.size()) {
			const Unit& u = units[lo];
			if (u.spam) {
				const uint64_t loc = unitMixed(u) ? mixedFirstLocalAtOrAfter(u, target, false)
					: spamFirstLocalAtOrAfter(u, target, false);
				if (loc != ~0ull && loc < u.noteCount) {
					outUi = lo;
					outLocal = loc;
					return true;
				}
			} else {
				const auto it = std::lower_bound(u.notes.begin(), u.notes.end(), target, posLess);
				const uint64_t local = (uint64_t)(it - u.notes.begin());
				if (local < u.notes.size()) {
					outUi = lo;
					outLocal = local;
					return true;
				}
			}
			++lo;
		}
		return false;
	}

	static uint64_t spamSkipLowerBound(const fvc8::SpamTrack& t, uint64_t begin,
			double last, double skipGap) {
		if (begin >= t.count) return t.count;
		auto past = [&](uint64_t idx) -> bool {
			const double p = fvc8::spamTrackPos(t.basePos, t.step, idx);
			return !((p - last) < skipGap);
		};
		// Tracks that have not started yet or already ended (or whose
		// begin note is already past the gap) answer without a search.
		if (past(begin)) return begin;
		if (!past(t.count - 1ull)) return t.count;
		// Estimate the landing index from the linear position formula and walk
		// the last few indices with exact comparisons. A full binary search
		// over a marker of billions of notes ran on every emitted head of
		// non-aligned multi-track markers, which made those markers cost
		// 10x-15x more than aligned ones. Fall back to the exact range when
		// the estimate does not settle in a few steps.
		if (t.step > 0.0 && t.count > 8ull) {
			const double q = ((last + skipGap) - t.basePos) / t.step;
			if (q > (double)begin + 4.0 && q < (double)(t.count - 4ull)) {
				uint64_t idx = (uint64_t)q;
				if (idx <= begin) idx = begin + 1ull;
				bool good = true;
				if (past(idx)) {
					int steps = 0;
					while (idx > begin && past(idx - 1ull)) {
						--idx;
						if (++steps > 8) { good = false; break; }
					}
					if (idx > begin && past(idx - 1ull)) good = false;
				} else {
					int steps = 0;
					while (idx < t.count && !past(idx)) {
						++idx;
						if (++steps > 9) { good = false; break; }
					}
				}
				if (good) return idx < t.count ? idx : t.count;
			}
		}
		uint64_t lo = begin, hi = t.count;
		while (lo < hi) {
			const uint64_t mid = lo + (hi - lo) / 2;
			if (past(mid)) hi = mid; else lo = mid + 1;
		}
		return lo;
	}

	static bool spamNonAlignedNextAfter(const Unit& u, uint32_t curTrack, double p,
			uint32_t& outTrack, uint64_t& outIdx, double& outPos) {
		bool have = false;
		for (uint32_t ti = 0; ti < (uint32_t)u.spamTracks.size(); ++ti) {
			const auto& tr = u.spamTracks[ti];
			uint64_t ni = spamLowerBoundLocal(tr, p, false);
			if (ni < tr.count && ti <= curTrack) {
				const double pos = fvc8::spamTrackPos(tr.basePos, tr.step, ni);
				if (pos == p) ++ni;
			}
			if (ni >= tr.count) continue;
			const double pos = fvc8::spamTrackPos(tr.basePos, tr.step, ni);
			if (!have || pos < outPos || (pos == outPos && ti < outTrack)) {
				have = true;
				outPos = pos;
				outTrack = ti;
				outIdx = ni;
			}
		}
		return have;
	}
	void addFlatSpamSkipGroups(const Unit& u, double p, double skipGap) {
		for (uint32_t ti = 0; ti < (uint32_t)u.spamTracks.size(); ++ti) {
			const auto& tr = u.spamTracks[ti];
			const uint64_t first = spamLowerBoundLocal(tr, p, true);
			if (first >= tr.count) continue;
			const uint64_t end = spamSkipLowerBound(tr, first, p, skipGap);
			if (end <= first) continue;
			addSkipGroup((uint32_t)(tr.kindLo & 0xFFu), tr.idx,
				(uint32_t)((tr.kindLo >> 8) & 0xFFFFFFu), end - first);
		}
	}
	static bool spamNonAlignedLanding(const Unit& u, double p, double skipGap,
			uint32_t& outTrack, uint64_t& outIdx, double& outPos) {
		bool have = false;
		for (uint32_t ti = 0; ti < (uint32_t)u.spamTracks.size(); ++ti) {
			const auto& tr = u.spamTracks[ti];
			const uint64_t ni = spamSkipLowerBound(tr, 0ull, p, skipGap);
			if (ni >= tr.count) continue;
			const double pos = fvc8::spamTrackPos(tr.basePos, tr.step, ni);
			if (!have || pos < outPos || (pos == outPos && ti < outTrack)) {
				have = true;
				outPos = pos;
				outTrack = ti;
				outIdx = ni;
			}
		}
		return have;
	}

	bool seekSkipLandingRange(size_t startUi, uint64_t startLocal, size_t endUi,
			double last, double skipGap, size_t& outUi, uint64_t& outLocal) const {
		if (endUi > units.size()) endUi = units.size();
		size_t ui = startUi;
		uint64_t local = startLocal;
		for (;;) {
			while (ui < endUi && local >= units[ui].noteCount) {
				++ui;
				local = 0;
			}
			if (ui >= endUi) return false;
			const Unit& u = units[ui];
			if (u.spam && spamUnitAligned(u)) {
				const auto& t = u.spamTracks[0];
				const uint64_t k = (uint64_t)spamTrackCount(u);
				const uint64_t startNote = local / k;
				if (startNote >= t.count) { ++ui; local = 0; continue; }
				const uint64_t lb = spamSkipLowerBound(t, startNote, last, skipGap);
				if (lb < t.count) {
					outUi = ui;
					outLocal = lb * k;
					return true;
				}
				++ui;
				local = 0;
				continue;
			}
			if (u.spam) {
				const uint64_t total = u.noteCount;
				if (local >= total || !((unitLastPosOf(u) - last) >= skipGap)) {
					++ui;
					local = 0;
					continue;
				}
				if (!unitMixed(u)) {
					bool have = false;
					double bestPos = 0.0;
					uint32_t bestTrack = 0;
					uint64_t bestIdx = 0;
					for (uint32_t ti = 0; ti < (uint32_t)u.spamTracks.size(); ++ti) {
						const auto& tr = u.spamTracks[ti];
						const uint64_t ni = spamSkipLowerBound(tr, 0ull, last, skipGap);
						if (ni >= tr.count) continue;
						const double pos = fvc8::spamTrackPos(tr.basePos, tr.step, ni);
						if (!have || pos < bestPos || (pos == bestPos && ti < bestTrack)) {
							have = true;
							bestPos = pos;
							bestTrack = ti;
							bestIdx = ni;
						}
					}
					if (have) {
						const uint64_t loc = spamLocalOfTrack(u.spamTracks, bestTrack, bestIdx);
						if (loc >= local) {
							outUi = ui;
							outLocal = loc;
							return true;
						}
					}
					++ui;
					local = 0;
					continue;
				}
				uint64_t a = local, b = total;
				while (a < b) {
					const uint64_t mid = a + (b - a) / 2;
					if ((unitPosAtLocal(u, mid) - last) < skipGap) a = mid + 1; else b = mid;
				}
				if (a < total) {
					outUi = ui;
					outLocal = a;
					return true;
				}
				++ui;
				local = 0;
				continue;
			}
			if (!((unitLastPosOf(u) - last) >= skipGap)) {
				++ui;
				local = 0;
				continue;
			}
			size_t a = (size_t)local;
			size_t b = u.notes.size();
			while (a < b) {
				const size_t mid = a + (b - a) / 2;
				if ((u.notes[mid].pos - last) < skipGap) a = mid + 1; else b = mid;
			}
			if (a < u.notes.size()) {
				outUi = ui;
				outLocal = (uint64_t)a;
				return true;
			}
			++ui;
			local = 0;
		}
	}

	int64_t timePrepare(double fromSec, double toSec, double skipGapSec) {
		// Each pass keeps only the compact list of emitted ids, never notes.
		emittedIds.clear();
		passActive = false;
		skipPassFirstId = 0;
		skipPassEndId = 0;
		tc = TimeCursor();
		skipGroups.clear();
		if (units.empty() || !(toSec > fromSec)) return 0;
		size_t ui = 0;
		uint64_t local = 0;
		if (!seekFirstAtOrAfter(fromSec, ui, local)) return 0;
		if (!(unitPosAtLocal(units[ui], local) < toSec)) return 0;
		tc.to = toSec;
		tc.skipGap = skipGapSec > 0.0 ? skipGapSec : 0.0;
		tc.ui = ui;
		tc.local = local;
		tc.active = true;
		skipPassFirstId = units[ui].baseId + (int64_t)local;
		const int64_t endId = lowerBoundPos(toSec);
		skipPassEndId = endId > skipPassFirstId ? endId : skipPassFirstId;
		passActive = tc.skipGap > 0.0 && skipPassEndId > skipPassFirstId;
		return 1;
	}

	bool timeNext() {
		tc.skipLo = -1;
		skipGroups.clear();
		tc.skipHi = -1;
		if (!tc.active) return false;
		while (tc.ui < units.size() && tc.local >= units[tc.ui].noteCount) {
			++tc.ui;
			tc.local = 0;
		}
		if (tc.ui >= units.size()) {
			tc.active = false;
			return false;
		}
		const Unit& u = units[tc.ui];
		const bool fastSpam = u.spam && !unitMixed(u) && u.spamTracks.size() > 1u && !spamUnitAligned(u);
		ChartNote n{};
		if (fastSpam) {
			if (!tc.haveHead) {
				uint32_t tr = 0;
				uint64_t ni = 0;
				if (spamTrackAtLocal(u.spamTracks, false, tc.local, tr, ni)) {
					tc.headTrack = tr;
					tc.headIdx = ni;
					tc.haveHead = true;
				}
			}
			if (tc.haveHead && tc.headTrack < (uint32_t)u.spamTracks.size()
					&& tc.headIdx < u.spamTracks[tc.headTrack].count) {
				const auto& tr = u.spamTracks[tc.headTrack];
				n.pos = fvc8::spamTrackPos(tr.basePos, tr.step, tc.headIdx);
				n.dur = tr.dur;
				n.idx = tr.idx;
				n.kindLo = tr.kindLo;
			} else {
				n = unitNoteAtLocal(u, tc.local);
			}
		} else {
			tc.haveHead = false;
			n = unitNoteAtLocal(u, tc.local);
		}
		const double p = n.pos;
		if (!(p < tc.to)) {
			tc.active = false;
			return false;
		}
		tc.out = n;
		tc.outId = u.baseId + (int64_t)tc.local;
		const int64_t emittedId = tc.outId;
		if (passActive) emittedIds.push_back(emittedId);
		size_t nUi = tc.ui;
		uint64_t nLocal = tc.local + 1;
		while (nUi < units.size() && nLocal >= units[nUi].noteCount) {
			++nUi;
			nLocal = 0;
		}
		if (fastSpam) {
			if (nUi == tc.ui) {
				const size_t k = u.spamTracks.size();
				if (k <= 16u) {
					// One pass per track finds the first event after the current
					// head and the first event past the skip gap (the landing).
					// This replaces the old next/landing/local/groups passes,
					// which repeated the same per-track searches four times.
					uint64_t lbArr[16];
					uint64_t landArr[16];
					bool haveNext = false;
					bool haveLand = false;
					bool samePos = false;
					bool anySkip = false;
					uint32_t nextT = 0, landT = 0;
					uint64_t nextI = 0, landI = 0;
					double nextPos = 0.0, landPos = 0.0;
					for (uint32_t ti = 0; ti < (uint32_t)k; ++ti) {
						const auto& tr = u.spamTracks[ti];
						uint64_t lb = spamLowerBoundLocal(tr, p, false);
						if (lb < tr.count) {
							double lp = fvc8::spamTrackPos(tr.basePos, tr.step, lb);
							if (lp == p && ti <= tc.headTrack) {
								++lb;
								if (lb < tr.count) lp = fvc8::spamTrackPos(tr.basePos, tr.step, lb);
							}
							if (lb < tr.count) {
								if (lp == p) samePos = true;
								if (!haveNext || lp < nextPos || (lp == nextPos && ti < nextT)) {
									haveNext = true;
									nextPos = lp;
									nextT = ti;
									nextI = lb;
								}
							}
						}
						lbArr[ti] = lb;
						uint64_t land = lb;
						if (tc.skipGap > 0.0 && lb < tr.count) {
							land = spamSkipLowerBound(tr, lb, p, tc.skipGap);
							if (land > lb) anySkip = true;
						}
						landArr[ti] = land;
						if (land < tr.count) {
							const double q = fvc8::spamTrackPos(tr.basePos, tr.step, land);
							if (!haveLand || q < landPos || (q == landPos && ti < landT)) {
								haveLand = true;
								landPos = q;
								landT = ti;
								landI = land;
							}
						}
					}
					if (samePos || tc.skipGap <= 0.0 || !anySkip) {
						if (haveNext) {
							tc.local = tc.local + 1ull;
							tc.headTrack = nextT;
							tc.headIdx = nextI;
							tc.haveHead = true;
							return true;
						}
					} else if (haveLand) {
						const uint64_t nl = spamLocalOfTrack(u.spamTracks, landT, landI);
						const int64_t firstSkipped = emittedId + 1;
						const int64_t hi = u.baseId + (int64_t)nl - 1;
						if (hi >= firstSkipped) {
							tc.skipLo = firstSkipped;
							tc.skipHi = hi;
							for (uint32_t ti = 0; ti < (uint32_t)k; ++ti) {
								const uint64_t cnt = landArr[ti] - lbArr[ti];
								if (cnt == 0ull) continue;
								const auto& tr = u.spamTracks[ti];
								addSkipGroup((uint32_t)(tr.kindLo & 0xFFu), tr.idx,
									(uint32_t)((tr.kindLo >> 8) & 0xFFFFFFu), cnt);
							}
						}
						tc.local = nl;
						tc.headTrack = landT;
						tc.headIdx = landI;
						tc.haveHead = true;
						return true;
					} else {
						const int64_t firstSkipped = emittedId + 1;
						const int64_t hi = u.baseId + (int64_t)u.noteCount - 1;
						if (hi >= firstSkipped) {
							tc.skipLo = firstSkipped;
							tc.skipHi = hi;
							for (uint32_t ti = 0; ti < (uint32_t)k; ++ti) {
								const uint64_t cnt = landArr[ti] - lbArr[ti];
								if (cnt == 0ull) continue;
								const auto& tr = u.spamTracks[ti];
								addSkipGroup((uint32_t)(tr.kindLo & 0xFFu), tr.idx,
									(uint32_t)((tr.kindLo >> 8) & 0xFFFFFFu), cnt);
							}
						}
						tc.ui = tc.ui + 1;
						tc.local = 0;
						tc.haveHead = false;
						return true;
					}
				} else {
					uint32_t nt = 0;
					uint64_t ni = 0;
					double np = 0.0;
					if (spamNonAlignedNextAfter(u, tc.headTrack, p, nt, ni, np)) {
						if (tc.skipGap > 0.0 && np > p && (np - p) < tc.skipGap) {
							uint32_t lt = 0;
							uint64_t li = 0;
							double lp = 0.0;
							if (spamNonAlignedLanding(u, p, tc.skipGap, lt, li, lp)) {
								const uint64_t nl = spamLocalOfTrack(u.spamTracks, lt, li);
								const int64_t firstSkipped = emittedId + 1;
								const int64_t hi = u.baseId + (int64_t)nl - 1;
								if (hi >= firstSkipped) {
									tc.skipLo = firstSkipped;
									tc.skipHi = hi;
									addFlatSpamSkipGroups(u, p, tc.skipGap);
								}
								tc.local = nl;
								tc.headTrack = lt;
								tc.headIdx = li;
								tc.haveHead = true;
								return true;
							}
							const int64_t firstSkipped = emittedId + 1;
							const int64_t hi = u.baseId + (int64_t)u.noteCount - 1;
							if (hi >= firstSkipped) {
								tc.skipLo = firstSkipped;
								tc.skipHi = hi;
								addFlatSpamSkipGroups(u, p, tc.skipGap);
							}
							tc.ui = tc.ui + 1;
							tc.local = 0;
							tc.haveHead = false;
							return true;
						}
						const uint64_t nl = spamLocalOfTrack(u.spamTracks, nt, ni);
						tc.local = nl;
						tc.headTrack = nt;
						tc.headIdx = ni;
						tc.haveHead = true;
						return true;
					}
				}
			}
			tc.ui = nUi;
			tc.local = nLocal;
			tc.haveHead = false;
			return true;
		}
		if (unitMixed(u)) {
			// In a mixed unit only spam heads skip, and only over a
			// contiguous run of following spam notes. A regular note in
			// the span always breaks the skip range and emits itself.
			if (tc.skipGap > 0.0 && nUi == tc.ui) {
				bool curIsReg = false;
				ChartNote tmp{};
				uint32_t tr = 0;
				uint64_t ni = 0;
				if (mixedDecodeLocal(u, tc.local, curIsReg, tmp, tr, ni) && !curIsReg) {
					const uint64_t stop = mixedSpamSkipStop(u, tc.local, p, tc.skipGap);
					if (stop > tc.local + 1ull) {
						const int64_t firstSkipped = emittedId + 1;
						const int64_t hi = u.baseId + (int64_t)stop - 1;
						tc.local = stop;
						if (tc.local >= u.noteCount) { tc.ui = tc.ui + 1; tc.local = 0; }
						if (hi >= firstSkipped) {
							tc.skipLo = firstSkipped;
							tc.skipHi = hi;
							collectSkipGroups(firstSkipped, hi);
						}
						return true;
					}
				}
			}
			tc.ui = nUi;
			tc.local = nLocal;
			return true;
		}
		if (tc.skipGap > 0.0 && nUi < units.size()) {
			// Skip ranges only compress notes of the same kind: a spam head
			// may skip following notes in its own spam unit, and a regular
			// note may skip following regular notes. A spam skip never
			// reaches into a regular note (for example the next player hold
			// right after the marker span) and a regular note never swallows
			// the first spam head.
			bool canSkip = false;
			size_t endUi = nUi;
			if (u.spam) {
				canSkip = nUi == tc.ui;
				endUi = tc.ui + 1;
			} else if (!units[nUi].spam) {
				canSkip = true;
				endUi = nUi;
				while (endUi < units.size() && !units[endUi].spam) ++endUi;
			}
			const double np = unitPosAtLocal(units[nUi], nLocal);
			if (canSkip && np > p && (np - p) < tc.skipGap) {
				const int64_t firstSkipped = emittedId + 1;
				size_t landUi = 0;
				uint64_t landLocal = 0;
				const bool landed = seekSkipLandingRange(nUi, nLocal, endUi, p, tc.skipGap, landUi, landLocal);
				int64_t hi;
				if (landed) {
					tc.ui = landUi;
					tc.local = landLocal;
					hi = units[landUi].baseId + (int64_t)landLocal - 1;
				} else {
					tc.ui = endUi;
					tc.local = 0;
					hi = units[endUi - 1].baseId + (int64_t)units[endUi - 1].noteCount - 1;
				}
				if (hi >= totalNotes) hi = totalNotes - 1;
				if (hi >= firstSkipped) {
					tc.skipLo = firstSkipped;
					tc.skipHi = hi;
					collectSkipGroups(firstSkipped, hi);
				}
			} else {
				tc.ui = nUi;
				tc.local = nLocal;
			}
		} else {
			tc.ui = nUi;
			tc.local = nLocal;
		}
		return true;
	}

	void addSkipGroup(uint32_t lane, uint32_t idx, uint32_t type, uint64_t count) {
		if (count == 0ull) return;
		for (auto& g : skipGroups) {
			if (g.lane == lane && g.idx == idx && g.type == type) {
				g.count += count;
				return;
			}
		}
		SkipGroup g;
		g.lane = lane; g.idx = idx; g.type = type; g.count = count;
		skipGroups.push_back(g);
	}
	// Break a raw skipped-id range down by (lane, index, type) so the render
	// loop can add skipped-note alpha to the right lane's note.
	void collectSkipGroups(int64_t lo, int64_t hi) {
		skipGroups.clear();
		if (lo < 0) lo = 0;
		if (hi >= totalNotes) hi = totalNotes - 1;
		if (lo > hi) return;
		size_t ui = unitById(lo);
		int64_t id = lo;
		while (id <= hi && ui < units.size()) {
			const Unit& u = units[ui];
			const int64_t uStart = u.baseId;
			const uint64_t uCount = u.noteCount;
			if (uCount == 0ull) { ++ui; continue; }
			const int64_t uEnd = uStart + (int64_t)uCount - 1;
			if (uEnd < id) { ++ui; continue; }
			const int64_t a = id > uStart ? id : uStart;
			const int64_t b = hi < uEnd ? hi : uEnd;
			const uint64_t la = (uint64_t)(a - uStart);
			const uint64_t lb = (uint64_t)(b - uStart);
			if (u.spam) {
				const bool aligned = spamUnitAligned(u);
				const uint64_t k = (uint64_t)u.spamTracks.size();
				if (unitMixed(u)) {
					for (uint32_t t = 0; t < (uint32_t)u.spamTracks.size(); ++t) {
						const auto& tr = u.spamTracks[t];
						auto compOf = [&](uint64_t ni) -> uint64_t {
							const uint64_t sl = k == 1u ? ni
								: (aligned ? ni * k + (uint64_t)t : spamLocalOfTrack(u.spamTracks, t, ni));
							const double p = fvc8::spamTrackPos(tr.basePos, tr.step, ni);
							return mixedLocalOfSpamLocal(u, sl, p);
						};
						uint64_t a2 = 0, b2 = tr.count;
						while (a2 < b2) {
							const uint64_t mid = a2 + (b2 - a2) / 2ull;
							if (compOf(mid) < la) a2 = mid + 1ull; else b2 = mid;
						}
						const uint64_t first = a2;
						b2 = tr.count;
						while (a2 < b2) {
							const uint64_t mid = a2 + (b2 - a2) / 2ull;
							if (compOf(mid) <= lb) a2 = mid + 1ull; else b2 = mid;
						}
						if (a2 <= first) continue;
						const uint64_t cn = a2 - first;
						addSkipGroup((uint32_t)(tr.kindLo & 0xFFu), tr.idx,
							(uint32_t)((tr.kindLo >> 8) & 0xFFFFFFu), cn);
					}
				} else {
				for (uint32_t t = 0; t < (uint32_t)u.spamTracks.size(); ++t) {
					const auto& tr = u.spamTracks[t];
					uint64_t cn = 0;
					if (aligned && k > 0ull) {
						uint64_t nLo = 0;
						if (la > (uint64_t)t) nLo = (la - (uint64_t)t + k - 1ull) / k;
						uint64_t nHi = 0;
						if (lb >= (uint64_t)t) nHi = (lb - (uint64_t)t) / k + 1ull;
						if (nHi > tr.count) nHi = tr.count;
						if (nLo < nHi) cn = nHi - nLo;
					} else {
						uint64_t loN = 0, hiN = tr.count;
						while (loN < hiN) {
							const uint64_t mid = loN + (hiN - loN) / 2ull;
							if (spamLocalOfTrack(u.spamTracks, t, mid) < la) loN = mid + 1ull; else hiN = mid;
						}
						const uint64_t first = loN;
						loN = first; hiN = tr.count;
						while (loN < hiN) {
							const uint64_t mid = loN + (hiN - loN) / 2ull;
							if (spamLocalOfTrack(u.spamTracks, t, mid) <= lb) loN = mid + 1ull; else hiN = mid;
						}
						if (loN > first) cn = loN - first;
					}
					if (cn == 0ull) continue;
					addSkipGroup((uint32_t)(tr.kindLo & 0xFFu), tr.idx,
						(uint32_t)((tr.kindLo >> 8) & 0xFFFFFFu), cn);
				}
				}
			} else {
				for (int64_t lid = a; lid <= b; ++lid) {
					const ChartNote& n = u.notes[(size_t)(lid - uStart)];
					addSkipGroup((uint32_t)(n.kindLo & 0xFFu), n.idx,
						(uint32_t)((n.kindLo >> 8) & 0xFFFFFFu), 1ull);
				}
			}
			id = b + 1;
			++ui;
		}
	}
	int timeSkipGroupCount() const { return (int)skipGroups.size(); }
	uint32_t timeSkipGroupLane(int at) const {
		return (at >= 0 && at < (int)skipGroups.size()) ? skipGroups[(size_t)at].lane : 0u;
	}
	uint32_t timeSkipGroupIndex(int at) const {
		return (at >= 0 && at < (int)skipGroups.size()) ? skipGroups[(size_t)at].idx : 0u;
	}
	uint32_t timeSkipGroupType(int at) const {
		return (at >= 0 && at < (int)skipGroups.size()) ? skipGroups[(size_t)at].type : 0u;
	}
	uint64_t timeSkipGroupNotes(int at) const {
		return (at >= 0 && at < (int)skipGroups.size()) ? skipGroups[(size_t)at].count : 0ull;
	}

	double timePos() const { return tc.out.pos; }
	double timeDur() const { return tc.out.dur; }
	uint64_t timeKind() const { return chart_kindOf(tc.out); }
	int64_t timeId() const { return tc.outId; }
	int64_t timeSkipLo() const { return tc.skipLo; }
	int64_t timeSkipHi() const { return tc.skipHi; }
	// Unique 128-bit GUID of the current emitted 0.05 ms skip-group
	// judgement. Every emitted head gets a distinct GUID.
	uint64_t timeGuidHi() const { return tc.outId >= 0 ? guidHiOf(tc.outId) : 0; }
	uint64_t timeGuidLo() const { return tc.outId >= 0 ? guidLoOf(tc.outId) : 0; }

	double computeHoldThreshold(int64_t id, double baseThreshold, double sustainDuration,
			double minThreshold, double resetBuffer, double farFactor) {
		const int64_t len = totalNotes;
		const int64_t nextId = id + 1;
		if (id < 0 || id >= len || nextId >= len) return baseThreshold;
		ChartNote cur;
		if (!noteAt(id, cur)) return baseThreshold;
		ChartNote n1;
		if (!noteAt(nextId, n1)) return baseThreshold;
		const double curMs = cur.pos * 1000.0;
		const double timeGapMs = n1.pos * 1000.0 - curMs;
		const double availableTime = timeGapMs - sustainDuration;
		if (availableTime <= 0.0) return minThreshold;
		const double farRef = baseThreshold * farFactor;
		const double timeProximity = std::max(0.0, 1.0 - (availableTime / farRef));
		const int64_t dIdx = (int64_t)n1.idx - (int64_t)cur.idx;
		const double indexGap = (double)(dIdx < 0 ? -dIdx : dIdx);
		const double indexProximity = 1.0 / (1.0 + indexGap);
		const double proximity = indexProximity * timeProximity;
		double dynamicThreshold = baseThreshold - (baseThreshold - minThreshold) * proximity;
		const double maxScanGapMs = baseThreshold + sustainDuration + resetBuffer + 1.0;
		bool foundSameLane = false;
		double sameLaneTimeGap = 0.0;
		// Unit-aware scan: a spam marker can have billions of notes inside
		// the scan window, but all of them share one idx, so inspect the
		// marker descriptor instead of walking raw note ids. Regular units
		// still scan their few notes one by one.
		{
			int64_t from = nextId;
			size_t scanUi = unitById(from);
			while (from < len && scanUi < units.size()) {
				const Unit& su = units[scanUi];
				const int64_t suCount = (int64_t)su.noteCount;
				const int64_t suStart = su.baseId;
				const int64_t suEnd = suStart + suCount;
				if (from < suStart) from = suStart;
				if (from >= suEnd) { ++scanUi; continue; }
				const uint64_t local0 = (uint64_t)(from - suStart);
				const double firstP = unitPosAtLocal(su, local0);
				if (firstP * 1000.0 - curMs >= maxScanGapMs) break;
				if (su.spam) {
					bool sameLane = false;
					double bestGapMs = 0.0;
					if (unitMixed(su)) {
						const size_t rStart = regularLowerBound(su, firstP, false);
						for (size_t ri = rStart; ri < su.notes.size(); ++ri) {
							const ChartNote& sn = su.notes[ri];
							if (mixedLocalOfRegular(su, ri) < local0) continue;
							const double gapMs = sn.pos * 1000.0 - curMs;
							if (gapMs >= maxScanGapMs) break;
							if (sn.idx == cur.idx && (!sameLane || gapMs < bestGapMs)) {
								sameLane = true;
								bestGapMs = gapMs;
							}
						}
						for (uint32_t ti = 0; ti < (uint32_t)su.spamTracks.size(); ++ti) {
							const auto& st = su.spamTracks[ti];
							if (st.idx != cur.idx || st.count == 0ull) continue;
							uint64_t lo = 0, hi = st.count;
							while (lo < hi) {
								const uint64_t mid = lo + (hi - lo) / 2ull;
								if (mixedSpamLocalOfEvent(su, ti, mid) < local0) lo = mid + 1ull;
								else hi = mid;
							}
							if (lo >= st.count) continue;
							const double sp = fvc8::spamTrackPos(st.basePos, st.step, lo);
							const double gapMs = sp * 1000.0 - curMs;
							if (gapMs < 0.0 || gapMs >= maxScanGapMs) continue;
							if (!sameLane || gapMs < bestGapMs) {
								sameLane = true;
								bestGapMs = gapMs;
							}
						}
					} else {
						for (const auto& st : su.spamTracks)
							if (st.idx == cur.idx) { sameLane = true; break; }
						if (sameLane) bestGapMs = firstP * 1000.0 - curMs;
					}
					if (sameLane) {
						foundSameLane = true;
						sameLaneTimeGap = bestGapMs;
						break;
					}
					from = suEnd;
					++scanUi;
					continue;
				}
				bool stop = false;
				for (uint64_t k = local0; k < (uint64_t)su.notes.size(); ++k) {
					const ChartNote& sn = su.notes[(size_t)k];
					const double gapMs = sn.pos * 1000.0 - curMs;
					if (gapMs >= maxScanGapMs) { stop = true; break; }
					if (sn.idx == cur.idx) {
						foundSameLane = true;
						sameLaneTimeGap = gapMs;
						stop = true;
						break;
					}
				}
				if (stop) break;
				from = suEnd;
				++scanUi;
			}
		}
		if (foundSameLane) {
			const double sameLaneAvailableTime = sameLaneTimeGap - sustainDuration;
			if (sameLaneAvailableTime > 0.0) {
				const double maxThreshold = std::max(minThreshold, sameLaneAvailableTime - resetBuffer);
				if (dynamicThreshold > maxThreshold) dynamicThreshold = maxThreshold;
			} else {
				dynamicThreshold = minThreshold;
			}
		}
		return dynamicThreshold;
	}

	int64_t findPlayerHitNote(int32_t lane, int32_t index, double posMs, double hitboxMs,
			double winLoMs, double winHiMs, int32_t strumlineCount) {
		const int64_t winLo = lowerBoundPos(winLoMs / 1000.0);
		const int64_t winHi = upperBoundPos(winHiMs / 1000.0);
		const double late = posMs - hitboxMs;
		const double early = posMs + hitboxMs;
		int64_t lo = lowerBoundPos(late / 1000.0);
		int64_t hi = upperBoundPos(early / 1000.0);
		if (lo < winLo) lo = winLo;
		if (hi > winHi) hi = winHi;
		if (lo >= hi) return -1;
		const uint32_t wantIndex = (uint32_t)index;
		auto considerId = [&](int64_t i) -> bool {
			ChartNote n;
			if (!noteAt(i, n)) return false;
			const int32_t noteLane = (int32_t)chart_laneOf(n);
			int32_t clamped;
			if (noteLane < 0) clamped = 0;
			else if (strumlineCount <= 1) clamped = 0;
			else if (noteLane >= strumlineCount) clamped = strumlineCount - 1;
			else clamped = noteLane;
			if (n.idx != wantIndex || clamped != lane) return false;
			return (getJudgeState(i) & 1) == 0;
		};
		auto scanRaw = [&](int64_t a, int64_t b) -> int64_t {
			for (int64_t cur = a; cur < b; ++cur)
				if (considerId(cur)) return cur;
			return -1;
		};
		if (!passActive || emittedIds.empty() || hi <= skipPassFirstId || lo >= skipPassEndId) {
			if (passActive && emittedIds.empty() && lo < skipPassEndId && hi > skipPassFirstId) {
				// No streamed notes recorded yet for this pass; fall back to
				// emitted-id math is not needed because gameplay always runs
				// timeNext to completion before a press is resolved.
				return -1;
			}
			return scanRaw(lo, hi);
		}
		// Regular notes before the skip pass range are never skipped.
		if (lo < skipPassFirstId) {
			const int64_t end = hi < skipPassFirstId ? hi : skipPassFirstId;
			const int64_t hit = scanRaw(lo, end);
			if (hit >= 0) return hit;
		}
		// Inside the pass range only emitted heads are candidates. Skipped
		// followers are absent from emittedIds, so a key press costs
		// O(log emitted + candidates) instead of walking billions of ids.
		const int64_t passA = lo > skipPassFirstId ? lo : skipPassFirstId;
		const int64_t passB = hi < skipPassEndId ? hi : skipPassEndId;
		if (passA < passB) {
			auto it = std::lower_bound(emittedIds.begin(), emittedIds.end(), passA);
			for (; it != emittedIds.end() && *it < passB; ++it) {
				if (considerId(*it)) return *it;
			}
		}
		// Regular notes after the skip pass range are never skipped.
		if (hi > skipPassEndId) {
			const int64_t start = lo > skipPassEndId ? lo : skipPassEndId;
			const int64_t hit = scanRaw(start, hi);
			if (hit >= 0) return hit;
		}
		return -1;
	}

};

class ChartSaver {
public:
	struct Job {
		std::string path;
		std::vector<uint8_t> bytes;
	};
	static void queue(std::string path, std::vector<uint8_t>&& bytes) {
		instance().enqueue(Job{ std::move(path), std::move(bytes) });
	}
	static void drain() { instance().flush(); }
	static bool lastWriteOk() { return instance().lastWriteSucceeded.load(); }
	static void shutdown() { instance().stop(); }

private:
	ChartSaver() : stopFlag(false) {
		writer = std::thread([this] { run(); });
	}
	~ChartSaver() { stop(); }

	static ChartSaver& instance() {
		static ChartSaver s;
		return s;
	}

	void enqueue(Job&& j) {
		{
			std::lock_guard<std::mutex> lk(qMutex);
			for (Job& p : pending)
				if (p.path == j.path) { p.bytes = std::move(j.bytes); notify(); return; }
			pending.push_back(std::move(j));
		}
		notify();
	}
	void notify() { cv.notify_all(); }
	void flush() {
		std::unique_lock<std::mutex> lk(qMutex);
		done.wait(lk, [this] { return pending.empty() && !writing; });
	}
	void stop() {
		{
			std::lock_guard<std::mutex> lk(qMutex);
			stopFlag = true;
		}
		cv.notify_all();
		if (writer.joinable()) writer.join();
	}
	void run() {
		for (;;) {
			Job j;
			{
				std::unique_lock<std::mutex> lk(qMutex);
				cv.wait(lk, [this] { return stopFlag || !pending.empty(); });
				if (stopFlag && pending.empty()) return;
				if (pending.empty()) continue;
				j = std::move(pending.front());
				pending.erase(pending.begin());
				writing = true;
			}
			writeJob(j);
			{
				std::lock_guard<std::mutex> lk(qMutex);
				writing = false;
				done.notify_all();
			}
		}
	}
	static void writeJob(const Job& j) {
		const std::string tmp = j.path + ".tmp";
		bool ok = false;
		{
			std::ofstream fout(tmp, std::ios::binary | std::ios::trunc);
			if (fout) {
				fout.write(reinterpret_cast<const char*>(j.bytes.data()),
					(std::streamsize)j.bytes.size());
				ok = fout.good();
				fout.close();
			}
		}
		if (ok) {
#ifdef _WIN32
			ok = MoveFileExA(tmp.c_str(), j.path.c_str(),
				MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
			ok = std::rename(tmp.c_str(), j.path.c_str()) == 0;
#endif
		}
		if (!ok) std::remove(tmp.c_str());
		instance().lastWriteSucceeded.store(ok);
	}
	std::mutex qMutex;
	std::condition_variable cv;
	std::condition_variable done;
	std::vector<Job> pending;
	std::thread writer;
	bool writing = false;
	bool stopFlag = false;
	std::atomic<bool> lastWriteSucceeded{ true };
};

struct TimeSnapshot {
	double pos = 0.0;
	double dur = 0.0;
	uint64_t kind = 0;
	int64_t id = -1;
	int64_t skipLo = -1;
	int64_t skipHi = -1;
};
static thread_local TimeSnapshot gTimeSnap;

class ChartFileReader {
private:
	struct EditorMarker {
		int64_t id = 0;
		fvc8::SpamTrack track;
	};
	std::string filename;
	ShardedNoteStore store;
	std::vector<EditorMarker> editorMarkers;
	int64_t nextEditorMarkerId = 1;
	bool editorMode = false;
	bool loadedFromDisk = false;
	bool dirty = false;
	mutable std::shared_mutex dataMutex;

#include "./include/convert-og.h"
#include "./include/convert-dummy.h"
#include "./include/decode-contents.h"

public:
#ifdef CHART_FILE_TEST
	ShardedNoteStore* testStore() { return &store; }
#endif
	ChartFileReader() = default;
	~ChartFileReader() {
		if (dirty && loadedFromDisk && !filename.empty()) {
			std::unique_lock<std::shared_mutex> lk(dataMutex);
			std::vector<uint8_t> bytes;
			if (encodeStoreContents(bytes)) {
				dirty = false;
				ChartSaver::queue(filename, std::move(bytes));
			}
		}
	}

	void setEditorMode(bool enabled) { editorMode = enabled; }

	int64_t getLength() const { return store.size(); }

	double getNote_pos(int64_t index) {
		double pos = 0.0, dur = 0.0;
		uint64_t kind = 0;
		getNoteFields(index, pos, dur, kind);
		return pos;
	}

	double getNote_dur(int64_t index) {
		double pos = 0.0, dur = 0.0;
		uint64_t kind = 0;
		getNoteFields(index, pos, dur, kind);
		return dur;
	}

	uint64_t getNote_kind(int64_t index) {
		double pos = 0.0, dur = 0.0;
		uint64_t kind = 0;
		getNoteFields(index, pos, dur, kind);
		return kind;
	}

	bool getNoteFields(int64_t index, double& pos, double& dur, uint64_t& kind) {
		if (index < 0 || index >= store.size()) {
			pos = 0.0; dur = 0.0; kind = 0;
			return false;
		}
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		return store.getNoteFields(index, pos, dur, kind);
	}

	int64_t addNote(double position, double duration, uint32_t index, uint32_t type, uint32_t lane) {
		const ChartNote cn = packNote(position, duration, index, type, lane);
		std::unique_lock<std::shared_mutex> lk(dataMutex);
		if (editorMode && edNoteInsideMarker(cn.pos, cn.idx, chart_laneOf(cn))) return -1;
		const int64_t id = store.add(cn);
		if (id >= 0) dirty = true;
		return id;
	}

	int64_t insertNoteAtId(int64_t id, double position, double duration,
			uint32_t index, uint32_t type, uint32_t lane) {
		const ChartNote cn = packNote(position, duration, index, type, lane);
		std::unique_lock<std::shared_mutex> lk(dataMutex);
		if (editorMode && edNoteInsideMarker(cn.pos, cn.idx, chart_laneOf(cn))) return -1;
		const int64_t got = store.insertAtId(id, cn);
		if (got >= 0) dirty = true;
		return got;
	}


	int64_t replaceNoteAtId(int64_t id, double position, double duration,
		uint32_t index, uint32_t type, uint32_t lane) {
		if (id < 0 || id >= store.size()) return -1;
		const ChartNote cn = packNote(position, duration, index, type, lane);
		std::unique_lock<std::shared_mutex> lk(dataMutex);
		if (id < 0 || id >= store.size()) return -1;
		if (editorMode && edNoteInsideMarker(cn.pos, cn.idx, chart_laneOf(cn))) {
			ChartNote oldNote;
			if (!store.noteAt(id, oldNote) || fvc8::dblBits(oldNote.pos) != fvc8::dblBits(cn.pos)
					|| oldNote.idx != cn.idx || chart_laneOf(oldNote) != chart_laneOf(cn)) return -1;
		}
		const int64_t got = store.replaceAtId(id, cn);
		if (got >= 0) dirty = true;
		return got;
	}

	bool getJudgement(int64_t index) {
		if (index < 0 || index >= store.size()) return false;
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		return store.getJudge(index);
	}

	void setJudgement(int64_t index, bool value) {
		if (index < 0 || index >= store.size()) return;
		std::unique_lock<std::shared_mutex> lk(dataMutex);
		store.setJudge(index, value);
	}

	bool getHitFlag(int64_t index) {
		if (index < 0 || index >= store.size()) return false;
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		return store.getHit(index);
	}

	void setHitFlag(int64_t index, bool value) {
		if (index < 0 || index >= store.size()) return;
		std::unique_lock<std::shared_mutex> lk(dataMutex);
		store.setHit(index, value);
	}

	void setJudgeState(int64_t index, int state) {
		if (index < 0 || index >= store.size()) return;
		std::unique_lock<std::shared_mutex> lk(dataMutex);
		store.setJudgeState(index, state);
	}

	int getJudgeState(int64_t index) {
		if (index < 0 || index >= store.size()) return 0;
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		return store.getJudgeState(index);
	}

	int64_t timePrepare(double fromSec, double toSec, double skipGapSec) {
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		return store.timePrepare(fromSec, toSec, skipGapSec);
	}
	bool timeNext() {
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		const bool ok = store.timeNext();
		// Snapshot the emitted item under the same lock so the hot Haxe loop
		// can read its fields without taking six more shared locks per note.
		gTimeSnap.pos = store.timePos();
		gTimeSnap.dur = store.timeDur();
		gTimeSnap.kind = store.timeKind();
		gTimeSnap.id = store.timeId();
		gTimeSnap.skipLo = store.timeSkipLo();
		gTimeSnap.skipHi = store.timeSkipHi();
		return ok;
	}
	double timePos() {
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		return store.timePos();
	}
	double timeDur() {
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		return store.timeDur();
	}
	uint64_t timeKind() {
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		return store.timeKind();
	}
	int64_t timeId() {
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		return store.timeId();
	}
	int64_t timeSkipLo() {
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		return store.timeSkipLo();
	}
	int64_t timeSkipHi() {
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		return store.timeSkipHi();
	}
	int timeSkipGroupCount() {
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		return store.timeSkipGroupCount();
	}
	int timeSkipGroupLane(int at) {
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		return (int)store.timeSkipGroupLane(at);
	}
	int timeSkipGroupIndex(int at) {
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		return (int)store.timeSkipGroupIndex(at);
	}
	int timeSkipGroupType(int at) {
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		return (int)store.timeSkipGroupType(at);
	}
	int64_t timeSkipGroupNotes(int at) {
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		return (int64_t)store.timeSkipGroupNotes(at);
	}
	uint64_t timeGuidHi() {
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		return store.timeGuidHi();
	}
	uint64_t timeGuidLo() {
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		return store.timeGuidLo();
	}
	double holdThreshold(int64_t id, double baseThreshold, double sustainDuration,
			double minThreshold, double resetBuffer, double farFactor) {
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		return store.computeHoldThreshold(id, baseThreshold, sustainDuration,
			minThreshold, resetBuffer, farFactor);
	}
	int64_t findPlayerHitNote(int32_t lane, int32_t index, double posMs, double hitboxMs,
			double winLoMs, double winHiMs, int32_t strumlineCount) {
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		return store.findPlayerHitNote(lane, index, posMs, hitboxMs, winLoMs, winHiMs, strumlineCount);
	}
	int64_t resolveSkipFollowers(int64_t headIndex, double skipGapSec, int state) {
		std::unique_lock<std::shared_mutex> lk(dataMutex);
		return store.resolveSkipFollowers(headIndex, skipGapSec, state);
	}
	int judgePrepare(double fromSec, double skipGapSec) {
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		return store.judgePrepare(fromSec, skipGapSec);
	}
	bool judgeNext() {
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		return store.judgeNext();
	}
	double judgePos() { std::shared_lock<std::shared_mutex> lk(dataMutex); return store.judgePos(); }
	double judgeDur() { std::shared_lock<std::shared_mutex> lk(dataMutex); return store.judgeDur(); }
	uint64_t judgeKind() { std::shared_lock<std::shared_mutex> lk(dataMutex); return store.judgeKind(); }
	int64_t judgeId() { std::shared_lock<std::shared_mutex> lk(dataMutex); return store.judgeId(); }
	uint64_t judgeFollowers() { std::shared_lock<std::shared_mutex> lk(dataMutex); return store.judgeFollowers(); }
	uint64_t judgeGroupSize() { std::shared_lock<std::shared_mutex> lk(dataMutex); return store.judgeGroupSize(); }
	uint64_t judgeGuidHi() { std::shared_lock<std::shared_mutex> lk(dataMutex); return store.judgeGuidHi(); }
	uint64_t judgeGuidLo() { std::shared_lock<std::shared_mutex> lk(dataMutex); return store.judgeGuidLo(); }
	int64_t judgeResolveFollowers(int64_t headId, double skipGapSec, int state) {
		std::unique_lock<std::shared_mutex> lk(dataMutex);
		return store.judgeResolveFollowers(headId, skipGapSec, state);
	}
	int64_t judgeFindPlayerHit(int32_t lane, int32_t index, double posMs, double hitboxMs,
			int32_t strumlineCount) {
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		return store.judgeFindPlayerHit(lane, index, posMs, hitboxMs, strumlineCount);
	}
	int64_t spamMarkerEndId(int64_t index) {
		if (index < 0 || index >= store.size()) return -1;
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		return store.spamMarkerEndId(index);
	}
	uint64_t noteGuidHi(int64_t index) {
		if (index < 0 || index >= store.size()) return 0;
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		uint64_t hi = 0, lo = 0;
		store.noteGuid(index, hi, lo);
		return hi;
	}
	uint64_t noteGuidLo(int64_t index) {
		if (index < 0 || index >= store.size()) return 0;
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		uint64_t hi = 0, lo = 0;
		store.noteGuid(index, hi, lo);
		return lo;
	}


	void clearJudgements() {
		std::unique_lock<std::shared_mutex> lk(dataMutex);
		store.clearJudged();
	}

	std::vector<int64_t> rangeBlock;
	int64_t rangeBlockLength = 0;

	int64_t getNotesFromRange(int32_t strumlineCount, int32_t lane, int32_t index,
		int64_t fromIndex, int64_t toIndex) {
		rangeBlockLength = 0;
		const int64_t len = (int64_t)store.size();
		if (len <= 0 || lane < 0 || index < 0) return 0;
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		if (fromIndex < 0) fromIndex = 0;
		if (toIndex >= len) toIndex = len - 1;
		for (int64_t i = fromIndex; i <= toIndex; ++i) {
			const uint64_t kind = store.getNote_kind(i);
			uint32_t effLane = (uint32_t)(kind & 0xFFu);
			if (strumlineCount <= 1) {
				effLane = 0;
			} else if ((int32_t)effLane >= strumlineCount) {
				effLane = (uint32_t)(strumlineCount - 1);
			}
			if ((int32_t)effLane == lane && (int32_t)(kind >> 32) == index) {
				if ((size_t)rangeBlockLength >= rangeBlock.size()) {
					size_t newCap = rangeBlock.size() > 0 ? rangeBlock.size() * 2 : 16;
					rangeBlock.resize(newCap);
				}
				rangeBlock[(size_t)rangeBlockLength++] = i;
			}
		}
		return rangeBlockLength;
	}

	static uint32_t effectiveLane(uint64_t kind, int32_t strumlineCount) {
		uint32_t lane = (uint32_t)(kind & 0xFFu);
		if (strumlineCount <= 0) return lane;
		if (strumlineCount <= 1) return 0;
		if ((int32_t)lane >= strumlineCount) lane = (uint32_t)(strumlineCount - 1);
		return lane;
	}

	int64_t findNoteAtLocked(uint32_t index, uint32_t lane, double position,
	    int64_t len, int32_t strumlineCount = 0) {
		if (len <= 0) return -1;
		int64_t lo = store.lowerBoundPos(position);
		if (lo > len) lo = len;
		for (int64_t i = lo; i < len; ++i) {
			const double p = store.getNote_pos(i);
			if (p != position) break;
			const uint64_t k = store.getNote_kind(i);
			if ((uint32_t)(k >> 32) != index) continue;
			if (effectiveLane(k, strumlineCount) != lane) continue;
			return i;
		}
		return -1;
	}

	int64_t getRangeNoteAt(int32_t at) {
		if (at < 0 || at >= rangeBlockLength) return -1;
		return rangeBlock[(size_t)at];
	}

#include "./include/encode-contents.h"
#include "./include/editor-select-contents.h"
#include "./include/editor-contents.h"
#include "./include/editor-copypaste.h"
#include "./include/delete-contents.h"
#include "./include/editor-undoredo.h"
#include "./include/editor-delete.h"

	static void edMarkerSort(std::vector<EditorMarker>& v) {
		std::stable_sort(v.begin(), v.end(), [](const EditorMarker& a, const EditorMarker& b) {
			return a.track.basePos < b.track.basePos;
		});
	}

	EditorMarker* edMarkerById(int64_t id) {
		for (EditorMarker& m : editorMarkers)
			if (m.id == id) return &m;
		return nullptr;
	}

	static bool edCountFromDouble(double countD, uint64_t& lo, uint64_t& hi) {
		if (!(countD >= 0.0) || !std::isfinite(countD) || std::floor(countD) != countD) return false;
		const double limit = 1.7014118346046923e38;
		if (countD > limit) return false;
		const double two64 = 18446744073709551616.0;
		if (countD < two64) {
			lo = (uint64_t)countD;
			hi = 0ull;
			return true;
		}
		const double h = std::floor(countD / two64);
		if (!(h < two64)) return false;
		lo = (uint64_t)(countD - h * two64);
		hi = (uint64_t)h;
		return true;
	}
	bool edMarkerTrackFromArgs(fvc8::SpamTrack& t, double basePos, double step,
			double dur, double countD, int32_t index, int32_t type, int32_t lane) {
		uint64_t lo = 0ull, hi = 0ull;
		if (!edCountFromDouble(countD, lo, hi)) return false;
		if (index < 0 || type < 0 || lane < 0) return false;
		t = fvc8::SpamTrack();
		t.basePos = basePos;
		t.step = step;
		t.dur = dur;
		t.count = lo;
		t.countHi = hi;
		t.idx = (uint32_t)index;
		t.setKind((uint32_t)type, (uint32_t)lane);
		return true;
	}

	bool edNoteInsideMarker(double pos, uint32_t idx, uint32_t lane) const {
		for (const EditorMarker& m : editorMarkers) {
			const double last = fvc8::spamTrackLastPos(m.track);
			if (pos > m.track.basePos && pos < last
					&& m.track.idx == idx && m.track.lane() == lane) return true;
		}
		return false;
	}

	static bool edMarkerAligned(const fvc8::SpamTrack& a, const fvc8::SpamTrack& b) {
		return a.count == b.count && a.countHi == b.countHi
			&& fvc8::dblBits(a.basePos) == fvc8::dblBits(b.basePos)
			&& fvc8::dblBits(a.step) == fvc8::dblBits(b.step);
	}
	static bool edMarkerSameColumn(const fvc8::SpamTrack& a, const fvc8::SpamTrack& b) {
		return a.lane() == b.lane() && a.idx == b.idx;
	}

	// Spam track spans may not overlap on the same column. Overlapping
	// markers or regular notes on other columns are allowed; a regular note
	// may not sit strictly inside a marker span on the marker's own column.
	bool edMarkerConflicts(const fvc8::SpamTrack& t, int64_t ignoreId) {
		if (!fvc8::spamTrackValid(t, true)) return true;
		const double last = fvc8::spamTrackLastPos(t);
		for (const EditorMarker& m : editorMarkers) {
			if (m.id == ignoreId) continue;
			const double ml = fvc8::spamTrackLastPos(m.track);
			if (t.basePos <= ml && last >= m.track.basePos) {
				// Overlapping markers on different columns are allowed (a new
				// marker may start inside the span of an existing chord).
				if (edMarkerSameColumn(t, m.track)) return true;
			}
		}
		const int64_t lo = store.lowerBoundPos(t.basePos);
		const int64_t hi = store.upperBoundPos(last);
		for (int64_t id = lo; id < hi; ++id) {
			const double p = store.getNote_pos(id);
			if (!(p > t.basePos && p < last)) continue;
			const uint64_t k = store.getNote_kind(id);
			if ((uint32_t)(k & 0xFFu) == t.lane() && (uint32_t)(k >> 32) == t.idx) return true;
		}
		return false;
	}

	int64_t edSpamAdd(double basePos, double step, double dur, double countD,
			int32_t index, int32_t type, int32_t lane) {
		std::unique_lock<std::shared_mutex> lk(dataMutex);
		if (!editorMode) return -1;
		fvc8::SpamTrack t;
		if (!edMarkerTrackFromArgs(t, basePos, step, dur, countD, index, type, lane)) return -1;
		if (edMarkerConflicts(t, -1)) return -1;
		EditorMarker m;
		m.id = nextEditorMarkerId++;
		m.track = t;
		editorMarkers.push_back(m);
		edMarkerSort(editorMarkers);
		dirty = true;
		EdCmd cmd;
		cmd.markerOp = 1;
		cmd.markerId = m.id;
		cmd.markerAfter = t;
		edPushCmd(std::move(cmd));
		return m.id;
	}

	bool edSpamUpdate(int64_t id, double basePos, double step, double dur, double countD,
			int32_t index, int32_t type, int32_t lane) {
		std::unique_lock<std::shared_mutex> lk(dataMutex);
		if (!editorMode) return false;
		const int at = edSpamIndexRaw(id);
		if (at < 0) return false;
		fvc8::SpamTrack t;
		if (!edMarkerTrackFromArgs(t, basePos, step, dur, countD, index, type, lane)) return false;
		const fvc8::SpamTrack old = editorMarkers[(size_t)at].track;
		// Keep aligned chord partners in sync so drag/resize/density edits
		// update the whole chord as one undoable edit.
		std::vector<int64_t> groupIds;
		std::vector<fvc8::SpamTrack> beforeTracks;
		for (const EditorMarker& em : editorMarkers) {
			if (!edMarkerAligned(old, em.track)) continue;
			groupIds.push_back(em.id);
			beforeTracks.push_back(em.track);
		}
		if (groupIds.size() > 1u) {
			std::vector<fvc8::SpamTrack> afterTracks;
			afterTracks.reserve(groupIds.size());
			for (size_t i = 0; i < groupIds.size(); ++i) {
				if (groupIds[i] == id) {
					afterTracks.push_back(t);
				} else {
					fvc8::SpamTrack p = beforeTracks[i];
					p.basePos = t.basePos;
					p.step = t.step;
					p.count = t.count;
					p.countHi = t.countHi;
					afterTracks.push_back(p);
				}
			}
			for (const fvc8::SpamTrack& nt : afterTracks)
				if (!fvc8::spamTrackValid(nt, true)) return false;
			for (size_t i = 0; i < afterTracks.size(); ++i)
				for (size_t j = i + 1; j < afterTracks.size(); ++j)
					if (!edMarkerAligned(afterTracks[i], afterTracks[j])
						|| edMarkerSameColumn(afterTracks[i], afterTracks[j])) return false;
			std::vector<EditorMarker> removed;
			std::vector<EditorMarker> kept;
			kept.reserve(editorMarkers.size());
			for (const EditorMarker& em : editorMarkers) {
				bool inGroup = false;
				for (int64_t gid : groupIds) if (gid == em.id) { inGroup = true; break; }
				if (inGroup) removed.push_back(em); else kept.push_back(em);
			}
			editorMarkers.swap(kept);
			bool ok = true;
			for (const fvc8::SpamTrack& nt : afterTracks) {
				if (edMarkerConflicts(nt, -1)) { ok = false; break; }
			}
			if (!ok) {
				for (const EditorMarker& rm : removed) editorMarkers.push_back(rm);
				edMarkerSort(editorMarkers);
				return false;
			}
			for (size_t gi = 0; gi < groupIds.size(); ++gi) {
				for (EditorMarker& rm : removed)
					if (rm.id == groupIds[gi]) { rm.track = afterTracks[gi]; break; }
			}
			for (const EditorMarker& rm : removed) editorMarkers.push_back(rm);
			edMarkerSort(editorMarkers);
			dirty = true;
			EdCmd cmd;
			cmd.markerOp = 4;
			cmd.markerIds = groupIds;
			cmd.markerBefores = beforeTracks;
			cmd.markerAfters = afterTracks;
			edPushCmd(std::move(cmd));
			return true;
		}
		if (edMarkerConflicts(t, id)) return false;
		editorMarkers[(size_t)at].track = t;
		edMarkerSort(editorMarkers);
		dirty = true;
		EdCmd cmd;
		cmd.markerOp = 2;
		cmd.markerId = id;
		cmd.markerBefore = old;
		cmd.markerAfter = t;
		edPushCmd(std::move(cmd));
		return true;
	}

	bool edSpamRemove(int64_t id) {
		std::unique_lock<std::shared_mutex> lk(dataMutex);
		if (!editorMode) return false;
		for (size_t i = 0; i < editorMarkers.size(); ++i) {
			if (editorMarkers[i].id != id) continue;
			const fvc8::SpamTrack before = editorMarkers[i].track;
			editorMarkers.erase(editorMarkers.begin() + (long)i);
			dirty = true;
			EdCmd cmd;
			cmd.markerOp = 3;
			cmd.markerId = id;
			cmd.markerBefore = before;
			edPushCmd(std::move(cmd));
			return true;
		}
		return false;
	}

	int32_t edSpamCount() const {
		return editorMode ? (int32_t)editorMarkers.size() : 0;
	}

	const EditorMarker* edSpamAt(int32_t at) const {
		if (at < 0 || at >= (int32_t)editorMarkers.size()) return nullptr;
		return &editorMarkers[(size_t)at];
	}

	int64_t findNoteAt(int32_t index, int32_t lane, double position, int32_t strumlineCount) {
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		return findNoteAtLocked((uint32_t)index, (uint32_t)lane, position,
		    (int64_t)store.size(), strumlineCount);
	}

	int64_t findNoteAtSlot(int32_t index, int32_t lane, double position) {
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		return findNoteAtLocked((uint32_t)index, (uint32_t)lane, position,
		    (int64_t)store.size(), 0);
	}

	int64_t findNoteNear(int32_t index, int32_t lane, double position, double tolerance, int32_t strumlineCount) {
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		const int64_t len = (int64_t)store.size();
		if (len <= 0) return -1;
		const double loPos = position - tolerance;
		const double hiPos = position + tolerance;
		const int64_t lo = store.lowerBoundPos(loPos);
		int64_t best = -1;
		double bestDist = 0.0;
		for (int64_t i = lo; i < len; ++i) {
			const double p = store.getNote_pos(i);
			if (p > hiPos) break;
			const uint64_t k = store.getNote_kind(i);
			if ((int32_t)(k >> 32) != index) continue;
			if ((int32_t)effectiveLane(k, strumlineCount) != lane) continue;
			const double d = p > position ? p - position : position - p;
			if (d == 0.0) return i;
			if (best < 0 || d < bestDist) { best = i; bestDist = d; }
		}
		return best;
	}

	int64_t findNotesNear(int32_t index, int32_t lane, double position, double tolerance, int32_t strumlineCount) {
		rangeBlockLength = 0;
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		const int64_t len = (int64_t)store.size();
		if (len <= 0) return 0;
		const double loPos = position - tolerance;
		const double hiPos = position + tolerance;
		const int64_t lo = store.lowerBoundPos(loPos);
		for (int64_t i = lo; i < len; ++i) {
			const double p = store.getNote_pos(i);
			if (p > hiPos) break;
			const uint64_t k = store.getNote_kind(i);
			if ((int32_t)(k >> 32) != index) continue;
			if ((int32_t)effectiveLane(k, strumlineCount) != lane) continue;
			if ((size_t)rangeBlockLength >= rangeBlock.size())
				rangeBlock.resize(rangeBlock.size() > 0 ? rangeBlock.size() * 2 : 16);
			rangeBlock[(size_t)rangeBlockLength++] = i;
		}
		return rangeBlockLength;
	}

	int64_t lowerBoundPos(double position) {
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		return store.lowerBoundPos(position);
	}

	int64_t upperBoundPos(double position) {
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		return store.upperBoundPos(position);
	}


};

static ChartFileReader* gReader = nullptr;
static bool gEditorMode = false;

void core_loadChart(const char* path) {
	ChartSaver::drain();
	if (gReader) { delete gReader; gReader = nullptr; }
	gReader = new ChartFileReader();
	gReader->setEditorMode(gEditorMode);
	gReader->open(path);
}

void core_createChart(const char* path) {
	ChartSaver::drain();
	if (gReader) { delete gReader; gReader = nullptr; }
	gReader = new ChartFileReader();
	gReader->setEditorMode(gEditorMode);
	gReader->createNew(path);
}

void core_destroyChart() {
	if (gReader) { delete gReader; gReader = nullptr; }
	ChartSaver::drain();
}

bool core_saveChart() { if (!gReader) return false; return gReader->save(); }
void core_setEditorMode(bool enabled) { gEditorMode = enabled; }
double core_getNote_pos(int64_t index) { if (!gReader) return 0.0; return gReader->getNote_pos(index); }
double core_getNote_dur(int64_t index) { if (!gReader) return 0.0; return gReader->getNote_dur(index); }
uint64_t core_getNote_kind(int64_t index) { if (!gReader) return 0; return gReader->getNote_kind(index); }
bool core_getNoteFields(int64_t index, double& pos, double& dur, uint64_t& kind) {
	if (!gReader) { pos = 0.0; dur = 0.0; kind = 0; return false; }
	return gReader->getNoteFields(index, pos, dur, kind);
}
static double gNoteScratchPos = 0.0;
static double gNoteScratchDur = 0.0;
int64_t core_getNoteFields3(int64_t index) {
	double p_ = 0.0, d_ = 0.0;
	uint64_t k_ = 0;
	if (!gReader) { gNoteScratchPos = 0.0; gNoteScratchDur = 0.0; return 0; }
	gReader->getNoteFields(index, p_, d_, k_);
	gNoteScratchPos = p_;
	gNoteScratchDur = d_;
	return (int64_t)k_;
}
double core_getNoteFieldsPos() { return gNoteScratchPos; }
double core_getNoteFieldsDur() { return gNoteScratchDur; }

int64_t core_packNoteKind(int32_t index, int32_t type, int32_t lane) {
	const uint32_t laneVal = lane < 0 ? (type == 0 ? 0u : 1u) : (uint32_t)lane;
	return (int64_t)(((uint64_t)(uint32_t)index << 32)
		| (((uint64_t)(uint32_t)type & 0xFFFFFFull) << 8)
		| (uint64_t)(laneVal & 0xFFu));
}
int32_t core_kindIndex(int64_t kind) { return (int32_t)((uint64_t)kind >> 32); }
int32_t core_kindType(int64_t kind) { return (int32_t)(((uint64_t)kind >> 8) & 0xFFFFFFu); }
int32_t core_kindLane(int64_t kind) { return (int32_t)((uint64_t)kind & 0xFFu); }

double core_msToNotePosition(double ms) { return ms / 1000.0; }
double core_notePositionToMs(double pos) { return pos * 1000.0; }
double core_msToNoteDuration(double ms) { return ms; }
double core_noteDurationToMs(double dur) { return dur; }

double core_getNotePosition(int64_t index) {
	if (!gReader) return 0.0;
	double p = 0.0, d = 0.0;
	uint64_t k = 0;
	if (!gReader->getNoteFields(index, p, d, k)) return 0.0;
	return p;
}

static inline double chart_round_like_haxe(double v) { return std::floor(v + 0.5); }
double core_editorSnapTimeMs(double timeMs, double stepMs) {
	if (!(stepMs > 0.0)) return timeMs;
	return chart_round_like_haxe(timeMs / stepMs) * stepMs;
}
double core_editorClampHoldDurationMs(double durMs, double stepMs) {
	if (stepMs > 0.0) durMs = chart_round_like_haxe(durMs / stepMs) * stepMs;
	if (!(durMs > 0.0)) durMs = 0.0;
	if (durMs > 16777215.0) durMs = 16777215.0;
	return durMs;
}
double core_editorHoldDurationFromCursorMs(double cursorMs, double noteMs, double stepMs) {
	const double endMs = core_editorSnapTimeMs(cursorMs, stepMs);
	double dur = endMs - noteMs;
	if (!(dur > 0.0)) dur = 0.0;
	return core_editorClampHoldDurationMs(dur, stepMs);
}
int64_t core_editorReplaceNote(int64_t oldId, double position, double duration,
	int32_t index, int32_t type, int32_t lane) {
	if (!gReader) return -1;
	return gReader->replaceNoteAtId(oldId, position, duration,
		(uint32_t)index, (uint32_t)type, (uint32_t)lane);
}
int32_t core_editorNoteType(int64_t id) {
	if (!gReader) return -1;
	double p = 0.0, d = 0.0;
	uint64_t k = 0;
	if (!gReader->getNoteFields(id, p, d, k)) return -1;
	return core_kindType((int64_t)k);
}

int64_t core_addNote(double position, double duration, int index, int type, int lane) {
	if (!gReader) {
		return -1;
	}
	return gReader->addNote(position, duration,
		static_cast<uint32_t>(index), static_cast<uint32_t>(type),
		static_cast<uint32_t>(lane));
}

int64_t core_insertNoteAtId(int64_t id, double position, double duration,
	int index, int type, int lane) {
	if (!gReader) return -1;
	return gReader->insertNoteAtId(id, position, duration,
		static_cast<uint32_t>(index), static_cast<uint32_t>(type),
		static_cast<uint32_t>(lane));
}

void core_removeNote(int64_t globalIndex) {
	if (!gReader) {
		return;
	}
	gReader->removeNote(globalIndex);
}
int64_t core_getLength() { if (!gReader) return 0; return gReader->getLength(); }

bool core_getJudgement(int64_t globalIndex) {
	if (!gReader) return false;
	return gReader->getJudgement(globalIndex);
}

void core_setJudgement(int64_t globalIndex, bool value) {
	if (!gReader) return;
	gReader->setJudgement(globalIndex, value);
}

bool core_getHitFlag(int64_t globalIndex) {
	if (!gReader) return false;
	return gReader->getHitFlag(globalIndex);
}

int core_getJudgeState(int64_t globalIndex) {
	if (!gReader) return 0;
	return gReader->getJudgeState(globalIndex);
}

void core_setJudgeState(int64_t globalIndex, int state) {
	if (!gReader) return;
	gReader->setJudgeState(globalIndex, state);
}

int64_t core_timePrepare(double fromSec, double toSec, double skipGapSec) {
	gTimeSnap = TimeSnapshot();
	if (!gReader) return 0;
	return gReader->timePrepare(fromSec, toSec, skipGapSec);
}
bool core_timeNext() {
	if (!gReader) return false;
	return gReader->timeNext();
}
double core_timePos() { return gTimeSnap.pos; }
double core_timeDur() { return gTimeSnap.dur; }
int64_t core_timeKind() { return (int64_t)gTimeSnap.kind; }
int64_t core_timeId() { return gTimeSnap.id; }
int64_t core_timeSkipLo() { return gTimeSnap.skipLo; }
int64_t core_timeSkipHi() { return gTimeSnap.skipHi; }
int core_timeSkipGroupCount() { return gReader ? gReader->timeSkipGroupCount() : 0; }
int core_timeSkipGroupLane(int at) { return gReader ? gReader->timeSkipGroupLane(at) : 0; }
int core_timeSkipGroupIndex(int at) { return gReader ? gReader->timeSkipGroupIndex(at) : 0; }
int core_timeSkipGroupType(int at) { return gReader ? gReader->timeSkipGroupType(at) : 0; }
int64_t core_timeSkipGroupNotes(int at) { return gReader ? gReader->timeSkipGroupNotes(at) : 0; }
uint64_t core_timeGuidHi() { return gReader ? gReader->timeGuidHi() : 0; }
uint64_t core_timeGuidLo() { return gReader ? gReader->timeGuidLo() : 0; }
double core_holdThreshold(int64_t id, double baseThreshold, double sustainDuration,
		double minThreshold, double resetBuffer, double farFactor) {
	if (!gReader) return baseThreshold;
	return gReader->holdThreshold(id, baseThreshold, sustainDuration,
		minThreshold, resetBuffer, farFactor);
}
int64_t core_findPlayerHitNote(int32_t lane, int32_t index, double posMs, double hitboxMs,
		double winLoMs, double winHiMs, int32_t strumlineCount) {
	if (!gReader) return -1;
	return gReader->findPlayerHitNote(lane, index, posMs, hitboxMs, winLoMs, winHiMs, strumlineCount);
}
int64_t core_resolveSkipFollowers(int64_t headIndex, double skipGapSec, int state) {
	if (!gReader) return 0;
	return gReader->resolveSkipFollowers(headIndex, skipGapSec, state);
}
int core_judgePrepare(double fromSec, double skipGapSec) {
	return gReader ? gReader->judgePrepare(fromSec, skipGapSec) : 0;
}
bool core_judgeNext() { return gReader ? gReader->judgeNext() : false; }
double core_judgePos() { return gReader ? gReader->judgePos() : 0.0; }
double core_judgeDur() { return gReader ? gReader->judgeDur() : 0.0; }
uint64_t core_judgeKind() { return gReader ? gReader->judgeKind() : 0ull; }
int64_t core_judgeId() { return gReader ? gReader->judgeId() : -1; }
uint64_t core_judgeFollowers() { return gReader ? gReader->judgeFollowers() : 0ull; }
uint64_t core_judgeGroupSize() { return gReader ? gReader->judgeGroupSize() : 1ull; }
uint64_t core_judgeGuidHi() { return gReader ? gReader->judgeGuidHi() : 0ull; }
uint64_t core_judgeGuidLo() { return gReader ? gReader->judgeGuidLo() : 0ull; }
int64_t core_judgeResolveFollowers(int64_t headId, double skipGapSec, int state) {
	return gReader ? gReader->judgeResolveFollowers(headId, skipGapSec, state) : 0;
}
int64_t core_judgeFindPlayerHit(int32_t lane, int32_t index, double posMs, double hitboxMs,
		int32_t strumlineCount) {
	if (!gReader) return -1;
	return gReader->judgeFindPlayerHit(lane, index, posMs, hitboxMs, strumlineCount);
}
int64_t core_spamMarkerEndId(int64_t globalIndex) {
	if (!gReader) return -1;
	return gReader->spamMarkerEndId(globalIndex);
}
uint64_t core_noteGuidHi(int64_t globalIndex) {
	if (!gReader) return 0;
	return gReader->noteGuidHi(globalIndex);
}
uint64_t core_noteGuidLo(int64_t globalIndex) {
	if (!gReader) return 0;
	return gReader->noteGuidLo(globalIndex);
}

void core_setHitFlag(int64_t globalIndex, bool value) {
	if (!gReader) return;
	gReader->setHitFlag(globalIndex, value);
}


void core_clearJudgements() {
	if (!gReader) return;
	gReader->clearJudgements();
}


int64_t core_getNotesFromRange(int32_t strumlineCount, int32_t lane, int32_t index,
	int64_t fromIndex, int64_t toIndex) {
	if (!gReader) return 0;
	return gReader->getNotesFromRange(strumlineCount, lane, index, fromIndex, toIndex);
}

int64_t core_getRangeNoteAt(int32_t at) {
	if (!gReader) return -1;
	return gReader->getRangeNoteAt(at);
}


void core_stageNote(double position, double duration, int32_t index, int32_t type, int32_t lane) {
	if (!gReader) return;
	gReader->stageNote(position, duration,
		static_cast<uint32_t>(index), static_cast<uint32_t>(type), static_cast<uint32_t>(lane));
}

int64_t core_addNotes() {
	if (!gReader) {
		return 0;
	}
	return gReader->addNotes();
}

void core_stageRemovalRange(int64_t lo, int64_t hi) {
	if (!gReader) return;
	gReader->stageRemovalRange(lo, hi);
}

int64_t core_removeNotesFromRangeArray() {
	if (!gReader) {
		return 0;
	}
	return gReader->removeNotesFromRangeArray();
}

void core_clearStaged() {
	if (!gReader) return;
	gReader->clearStaged();
}


void core_stageMirrorRange(int64_t lo, int64_t hi) {
	if (!gReader) return;
	gReader->stageMirrorRange(lo, hi);
}

int64_t core_mirrorNotesFromSelectionRanges(int32_t indexLo, int32_t indexHi) {
	if (!gReader) return 0;
	return gReader->mirrorNotes(indexLo, indexHi);
}


void core_stageShiftRange(int64_t lo, int64_t hi) {
	if (!gReader) return;
	gReader->stageShiftRange(lo, hi);
}

int64_t core_shiftNotesFromSelectionRanges(int32_t dIndex, int32_t dLane,
    int32_t mania, int32_t strumlineCount) {
	if (!gReader) return 0;
	return gReader->shiftNotes(dIndex, dLane, mania, strumlineCount);
}

int32_t core_getAddedRangeCount() {
	if (!gReader) return 0;
	return gReader->getAddedRangeCount();
}

int64_t core_getAddedRangeLo(int32_t at) {
	if (!gReader) return -1;
	return gReader->getAddedRangeLo(at);
}

int64_t core_getAddedRangeHi(int32_t at) {
	if (!gReader) return -1;
	return gReader->getAddedRangeHi(at);
}


void core_stageClipboardRange(int64_t lo, int64_t hi) {
	if (!gReader) return;
	gReader->stageClipboardRange(lo, hi);
}

int64_t core_clipboardCopy() {
	if (!gReader) return 0;
	return gReader->clipboardCopy();
}

int64_t core_clipboardPaste(double anchorPos, int32_t originIndex, int32_t originLane,
    int32_t mania, int32_t strumlineCount) {
	if (!gReader) return 0;
	return gReader->clipboardPaste(anchorPos, originIndex, originLane, mania, strumlineCount);
}

int64_t core_clipboardCount() {
	if (!gReader) return 0;
	return gReader->clipboardCount();
}

bool core_clipboardHas() {
	if (!gReader) return false;
	return gReader->clipboardHas();
}

void core_clipboardClear() {
	if (!gReader) return;
	gReader->clipboardClear();
}


int32_t core_captureRemovalSnapshot() {
	if (!gReader) return -1;
	return gReader->captureRemovalSnapshot();
}

int64_t core_replayRemovalSnapshot(int32_t id) {
	if (!gReader) return 0;
	return gReader->replayRemovalSnapshot(id);
}

void core_dropRemovalSnapshot(int32_t id) {
	if (!gReader) return;
	gReader->dropRemovalSnapshot(id);
}


int64_t core_findNoteAt(int32_t index, int32_t lane, double position, int32_t strumlineCount) {
	if (!gReader) return -1;
	return gReader->findNoteAt(index, lane, position, strumlineCount);
}

int64_t core_findNoteAtSlot(int32_t index, int32_t lane, double position) {
	if (!gReader) return -1;
	return gReader->findNoteAtSlot(index, lane, position);
}

int64_t core_findNoteNear(int32_t index, int32_t lane, double position, double tolerance, int32_t strumlineCount) {
	if (!gReader) return -1;
	return gReader->findNoteNear(index, lane, position, tolerance, strumlineCount);
}

int64_t core_findNotesNear(int32_t index, int32_t lane, double position, double tolerance, int32_t strumlineCount) {
	if (!gReader) return 0;
	return gReader->findNotesNear(index, lane, position, tolerance, strumlineCount);
}


int64_t core_lowerBoundPos(double position) {
	if (!gReader) return 0;
	return gReader->lowerBoundPos(position);
}

int64_t core_upperBoundPos(double position) {
	if (!gReader) return 0;
	return gReader->upperBoundPos(position);
}


void core_editorClearSelection() { if (gReader) gReader->edClearSelection(); }
bool core_editorHasSelection() { return gReader && gReader->edHasSelection(); }
int64_t core_editorSelectionSize() { return gReader ? gReader->edSelectionSize() : 0; }
void core_editorSelectAll() { if (gReader) gReader->edSelectAll(); }
bool core_editorToggleSelected(int64_t id) { return gReader && gReader->edToggleSelected(id); }
bool core_editorIsSelected(int64_t id) { return gReader && gReader->edIsSelected(id); }
void core_editorStageSelectionRange(int64_t lo, int64_t hi) { if (gReader) gReader->edStageSelectionRange(lo, hi); }
void core_editorClearSelectionStage() { if (gReader) gReader->edClearSelectionStage(); }
void core_editorSelectStaged() { if (gReader) gReader->edSelectStaged(); }
void core_editorAddStagedToSelection() { if (gReader) gReader->edAddStagedToSelection(); }
int32_t core_editorSelectionRangeCount() { return gReader ? gReader->edSelectionRangeCount() : 0; }
int64_t core_editorSelectionRangeLo(int32_t at) { return gReader ? gReader->edSelectionRangeLo(at) : -1; }
int64_t core_editorSelectionRangeHi(int32_t at) { return gReader ? gReader->edSelectionRangeHi(at) : -1; }

int64_t core_editorAdd(double position, double duration, int32_t index, int32_t type, int32_t lane) {
	if (!gReader) return -1;
	return gReader->edAdd(position, duration, index, type, lane);
}
bool core_editorRemove(int64_t id) { return gReader && gReader->edRemove(id); }
int64_t core_editorRemoveStagedRanges() {
	if (!gReader) return 0;
	return gReader->edRemoveStagedRanges();
}
int64_t core_editorReplace(int64_t oldId, double position, double duration,
		int32_t index, int32_t type, int32_t lane) {
	if (!gReader) return -1;
	return gReader->edReplace(oldId, position, duration, index, type, lane);
}
bool core_editorCopy() { return gReader && gReader->edCopy(); }
void core_editorCopyBegin() { if (gReader) gReader->edCopyBegin(); }
bool core_editorCopyAddMarker(int64_t id) { return gReader && gReader->edCopyAddMarker(id); }
bool core_editorCopyFinish() { return gReader && gReader->edCopyFinish(); }
bool core_editorCut() { return gReader && gReader->edCut(); }
bool core_editorPaste(double anchorPos, int32_t originIndex, int32_t originLane,
		int32_t mania, int32_t strumlineCount) {
	return gReader && gReader->edPaste(anchorPos, originIndex, originLane, mania, strumlineCount);
}
bool core_editorMirrorSelection() { return gReader && gReader->edMirrorSelection(); }
bool core_editorShiftSelection(int32_t dIndex, int32_t dLane, int32_t mania, int32_t strumlineCount) {
	return gReader && gReader->edShiftSelection(dIndex, dLane, mania, strumlineCount);
}
bool core_editorDeleteSelection() { return gReader && gReader->edDeleteSelection(); }
bool core_editorUndo() { return gReader && gReader->edUndo(); }
bool core_editorRedo() { return gReader && gReader->edRedo(); }
bool core_editorCanUndo() { return gReader && gReader->edCanUndo(); }
bool core_editorCanRedo() { return gReader && gReader->edCanRedo(); }
int64_t core_editorSetHoldDurationMs(int64_t id, double durMs, double stepMs) {
	if (!gReader) return -1;
	return gReader->edSetHoldDurationMs(id, durMs, stepMs);
}
int64_t core_editorRetypeHeld(int64_t id, int32_t penType) {
	if (!gReader) return -1;
	return gReader->edRetypeHeld(id, penType);
}

int64_t core_editorSpamAdd(double basePos, double step, double dur, double count,
		int32_t index, int32_t type, int32_t lane) {
	if (!gReader) return -1;
	return gReader->edSpamAdd(basePos, step, dur, count, index, type, lane);
}
bool core_editorSpamUpdate(int64_t id, double basePos, double step, double dur, double count,
		int32_t index, int32_t type, int32_t lane) {
	return gReader && gReader->edSpamUpdate(id, basePos, step, dur, count, index, type, lane);
}
bool core_editorSpamRemove(int64_t id) {
	return gReader && gReader->edSpamRemove(id);
}
int32_t core_editorSpamCount() { return gReader ? gReader->edSpamCount() : 0; }
int64_t core_editorSpamIdAt(int32_t at) {
	const auto* m = gReader ? gReader->edSpamAt(at) : nullptr;
	return m ? m->id : -1;
}
double core_editorSpamBasePosAt(int32_t at) {
	const auto* m = gReader ? gReader->edSpamAt(at) : nullptr;
	return m ? m->track.basePos : 0.0;
}
double core_editorSpamStepAt(int32_t at) {
	const auto* m = gReader ? gReader->edSpamAt(at) : nullptr;
	return m ? m->track.step : 0.0;
}
double core_editorSpamDurAt(int32_t at) {
	const auto* m = gReader ? gReader->edSpamAt(at) : nullptr;
	return m ? m->track.dur : 0.0;
}
double core_editorSpamCountAt(int32_t at) {
	const auto* m = gReader ? gReader->edSpamAt(at) : nullptr;
	return m ? fvc8::u128ToDouble(fvc8::spamTrackCount128(m->track)) : 0.0;
}
int32_t core_editorSpamIndexAt(int32_t at) {
	const auto* m = gReader ? gReader->edSpamAt(at) : nullptr;
	return m ? (int32_t)m->track.idx : -1;
}
int32_t core_editorSpamTypeAt(int32_t at) {
	const auto* m = gReader ? gReader->edSpamAt(at) : nullptr;
	return m ? (int32_t)m->track.type() : -1;
}
int32_t core_editorSpamLaneAt(int32_t at) {
	const auto* m = gReader ? gReader->edSpamAt(at) : nullptr;
	return m ? (int32_t)m->track.lane() : -1;
}

bool core_noteFieldsEqual(double posA, double durA, int64_t kindA, double posB, double durB, int64_t kindB) {
	return posA == posB && durA == durB && (uint64_t)kindA == (uint64_t)kindB;
}

int64_t core_editorFindNoteByData(double position, double duration, int32_t index, int32_t type, int32_t lane) {
	if (!gReader) return -1;
	return gReader->edFindNoteByFields(position, duration, index, type, lane);
}

#ifdef CHART_FILE_TEST
ShardedNoteStore* core_testStore() { return gReader ? gReader->testStore() : nullptr; }
#endif

