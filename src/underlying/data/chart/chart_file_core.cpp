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

// chart_file_core.cpp ships with no third-party ordered container: the
// shard store is fully self-contained (see the F18 quad-tree below).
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

// Current chart format: FVC8, uncompressed 64-bit-float note elements
// plus the shard's increment markers (see include/chart_format.h).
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

// The native editor's mirror/shift range kernels use SSE2 when the target has
// it (always on x86-64): four notes' (idx, kindLo) 32-bit pairs are loaded
// into two 4-lane vectors, transformed together and stored back as the 8-byte
// tail of each 24-byte ChartNote. Define FVC_EDIT_NO_SSE2 to force the exact
// scalar path; the send-off tests build and run both paths.
#if !defined(FVC_EDIT_NO_SSE2) && (defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2))
#define FVC_EDIT_SSE2 1
#include <emmintrin.h>
#else
#define FVC_EDIT_SSE2 0
#endif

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
	// Insert n zero bits at i, shifting [i, count) up by n. The bulk
	// editor path (insertPlanned) used to call insert() per note, which
	// shifted the whole array m times; this shifts it once. The set-bit
	// census is unchanged: every moved 1 gets one old copy cleared.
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
			// Clear the old copies left at [i, i+n); the destinations
			// start at i+n, so this never clears a moved bit.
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
	// Zeroes every bit in place, keeping the backing capacity.
	void zero() {
		std::fill(data.begin(), data.end(), 0);
		ones = 0;
	}
	size_t size() const { return count; }
	bool anySet() const { return ones != 0; }
};

// ============================================================
// THE IN-MEMORY NOTE RECORD — 24 bytes = 192 bits = three
// 64-bit lanes:
//   lane 0: position  float64 seconds — the EXACT source double
//   lane 1: duration  float64 seconds — the EXACT source double
//            (0 = no duration; negatives clamp to 0 on ingest)
//   lane 2: idx:32 | type:24 | lane:8  (kindLo word)
// Full 32-bit column index, 24-bit semantic type, full 8-bit
// strumline. The 24-byte aligned record is CPU-shaped: one note
// is three 64-bit words (pos | dur | kind), an AVX-256 load, and
// the codec encodes/decodes whole segments on 2/4 threads.
// ============================================================
#pragma pack(push, 1)
struct ChartNote {
	double   pos;      // seconds — exact source double
	double   dur;      // seconds — exact double, 0 = no duration
	uint32_t idx;      // column index, full 32 bits
	uint32_t kindLo;   // (type:24 << 8) | lane:8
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
	n.dur = duration > 0.0 ? duration : 0.0;   // negatives clamp to 0
	n.idx = index;
	n.kindLo = ((type & 0xFFFFFFu) << 8) | (lane & 0xFFu);
	return n;
}

// ChartNote -> FVC8 note adapter (the codec itself lives in chart_format.h).
static inline fvc8::Note fvc8FromChartNote(const ChartNote& cn) {
	fvc8::Note n;
	n.pos = cn.pos;
	n.dur = cn.dur;
	n.idx = cn.idx;
	n.type = chart_typeOf(cn);
	n.lane = chart_laneOf(cn);
	return n;
}
static bool encodeFvc7FromChartNotes(const std::vector<ChartNote>& notes, std::vector<uint8_t>& out) {
	std::vector<fvc8::Note> conv;
	conv.reserve(notes.size());
	for (const ChartNote& cn : notes) conv.push_back(fvc8FromChartNote(cn));
	return fvc8::encodeFile(conv, out);
}

// ---- the ROUTER scale: an integer key domain for ordering/sharding ----
// Live notes carry doubles; the store's sort/shard machinery wants an
// integer key. keyOf(pos) = round(pos * 2^E), then (k - r)/G when a
// file carries a dyadic grid — monotone in pos (a power-of-
// two multiply never rounds, llround never inverts order), so routing is
// exact and possible ties only merge insertion-adjacent notes. EXACTNESS
// is preserved structurally: saves and LRU closes re-encode from the live
// doubles with a freshly detected scale, never from router keys.
static int    CHART_E = 49;        // dyadic scale (file-global on load)
static int64_t CHART_GRID_R = 0;   // dyadic grid residue (0 = no grid)
static uint64_t CHART_GRID_G = 1;  // dyadic grid gcd (1 = none)
// Router key: round(pos * 2^E) - grid residue, clamped to int64. A
// position beyond the loaded file's dyadic scale (or a negative/NaN
// product) must not wrap: the high end clamps to INT64_MAX, so an
// appended far note still routes to the last shard and orders by its
// exact double in the tree.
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
// reset the router to the default scale (fresh charts / scale-lossy loads)
static inline void chart_router_reset() {
	CHART_E = 49;
	CHART_GRID_R = 0;
	CHART_GRID_G = 1;
}
static inline uint64_t chart_shardSpan() {
	// 2.5 s worth of router keys (the LRU shard span), clamped like the
	// note key so a high-E loaded file cannot overflow the span.
	const double scaled = 2.5 * std::ldexp(1.0, CHART_E);
	uint64_t s = scaled >= 9223372036854775807.0
		? (uint64_t)INT64_MAX
		: (uint64_t)std::llround(scaled);
	s /= CHART_GRID_G;
	return s ? s : 1;
}

// ---- radix sort on the sortable-double key (ascending exact pos: negative
// positions order before positive ones, unlike the clamped router key) ----
static inline uint64_t chart_sortKeyOf(double d) {
	uint64_t b = 0;
	std::memcpy(&b, &d, 8);
	if (b & 0x8000000000000000ull) return ~b;
	return b | 0x8000000000000000ull; // flip sign so IEEE order becomes unsigned order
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

// ---------------------------------------------------------------------------
// Per-unit judgement bits (1 bit each, grows/shrinks with edits).
// ---------------------------------------------------------------------------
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

// Simple sliding-window filter shared by the time cursor: accepts notes in
// [from, to), keeps same-position chords, and skips notes closer than
// skipGap to the previous emitted position.
struct TimeWindowFilter {
	enum Result { Reject, Accept, Stop };
	double from = 0.0, to = 0.0, skipGap = 0.0, last = 0.0;
	bool hasLast = false;
	bool stopped = false;
	TimeWindowFilter(double f, double t, double g) : from(f), to(t), skipGap(g > 0.0 ? g : 0.0) {}
	Result feed(double pos) {
		if (pos < from) return Reject;
		if (!(pos < to)) { stopped = true; return Stop; }
		if (skipGap > 0.0 && hasLast && pos > last && (pos - last) < skipGap) return Reject;
		last = pos;
		hasLast = true;
		return Accept;
	}
};

// ---------------------------------------------------------------------------
// ShardedNoteStore — one-second shards in memory, per-note judgement bits,
// streaming time cursor. The chart format (FVC8, include/chart_format.h)
// stores each file shard as pure float64 note elements [position (sign bit =
// duration follows)][duration] plus the shard's increment markers. Loading
// decodes the whole file and re-splits the notes into these per-second
// in-memory shards; saving encodes them back into note-budget file shards.
// ---------------------------------------------------------------------------
class ShardedNoteStore {
public:
	struct Unit {
		int64_t sec = 0;
		uint64_t noteCount = 0;
		double firstPos = 0.0;
		double lastPos = 0.0;
		int64_t baseId = 0;
		std::vector<ChartNote> notes;
		bool bitsInit = false;
		FlagBits judge;
		FlagBits hit;
	};

	std::vector<Unit> units;
	int64_t totalNotes = 0;
	mutable size_t lastUnit = 0;

	struct TimeCursor {
		bool active = false;
		bool hasCurrent = false;
		double from = 0.0, to = 0.0, skipGap = 0.0;
		size_t i = 0;
		ChartNote out{};
		int64_t outId = -1;
		std::vector<ChartNote> scratch;
		std::vector<int64_t> ids;
	};
	TimeCursor tc;

	static inline int64_t secondOf(double pos) {
		const double f = std::floor(pos);
		if (!(f == f)) return 0; // NaN guard
		if (f < -9000000000000000.0) return -9000000000000000LL;
		if (f > 9000000000000000.0) return 9000000000000000LL;
		return (int64_t)f;
	}

	static inline bool posLess(const ChartNote& n, double v) { return n.pos < v; }

	// ---- unit directory helpers ----
	void rebuildTotals() {
		int64_t base = 0;
		for (auto& u : units) {
			u.noteCount = u.notes.size();
			if (!u.notes.empty()) {
				u.firstPos = u.notes.front().pos;
				u.lastPos = u.notes.back().pos;
			}
			u.baseId = base;
			base += (int64_t)u.noteCount;
		}
		totalNotes = base;
		lastUnit = 0;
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
		size_t lo = 0, hi = units.size();
		while (lo < hi) {
			const size_t mid = lo + (hi - lo) / 2;
			const Unit& u = units[mid];
			if (id >= u.baseId + (int64_t)u.noteCount) lo = mid + 1;
			else if (id < u.baseId) hi = mid;
			else { lastUnit = mid; return mid; }
		}
		return units.size();
	}

	double unitFirstPos(size_t ui) const {
		const Unit& u = units[ui];
		return u.notes.empty() ? u.firstPos : u.notes.front().pos;
	}
	double unitLastPos(size_t ui) const {
		const Unit& u = units[ui];
		return u.notes.empty() ? u.lastPos : u.notes.back().pos;
	}

	bool ensureBits(Unit& u) {
		if (!u.bitsInit) {
			u.judge.reset(u.notes.size());
			u.hit.reset(u.notes.size());
			u.bitsInit = true;
		}
		return true;
	}

	// ---- construction / loading ----
	ShardedNoteStore() = default;
	~ShardedNoteStore() = default;
	ShardedNoteStore(const ShardedNoteStore&) = delete;
	ShardedNoteStore& operator=(const ShardedNoteStore&) = delete;

	void setEditorBudget(bool) {}
	int64_t size() const { return totalNotes; }
	bool empty() const { return totalNotes == 0; }
	size_t shardCount() const { return units.size(); }

	void clear() {
		units.clear();
		totalNotes = 0;
		lastUnit = 0;
		tc = TimeCursor();
	}

	bool adoptDecoded(std::vector<ChartNote>&& all) {
		clear();
		std::vector<ChartNote> notes = std::move(all);
		bool sorted = true;
		for (size_t i = 1; i < notes.size(); ++i)
			if (notes[i].pos < notes[i - 1].pos) { sorted = false; break; }
		if (!sorted) {
			std::stable_sort(notes.begin(), notes.end(), [](const ChartNote& a, const ChartNote& b) { return a.pos < b.pos; });
		}
		size_t i = 0;
		while (i < notes.size()) {
			const int64_t sec = secondOf(notes[i].pos);
			size_t j = i + 1;
			while (j < notes.size() && secondOf(notes[j].pos) == sec) ++j;
			Unit u;
			u.sec = sec;
			u.notes.assign(notes.begin() + (long)i, notes.begin() + (long)j);
			u.noteCount = u.notes.size();
			u.firstPos = u.notes.front().pos;
			u.lastPos = u.notes.back().pos;
			units.push_back(std::move(u));
			i = j;
		}
		rebuildTotals();
		return true;
	}

	// ---- reads ----
	bool getNoteFields(int64_t id, double& pos, double& dur, uint64_t& kind) {
		pos = 0.0; dur = 0.0; kind = 0;
		if (id < 0 || id >= totalNotes) return false;
		const size_t ui = unitById(id);
		if (ui >= units.size()) return false;
		const Unit& u = units[ui];
		const uint64_t local = (uint64_t)(id - u.baseId);
		if (local >= u.notes.size()) return false;
		const ChartNote& n = u.notes[(size_t)local];
		pos = n.pos; dur = n.dur; kind = chart_kindOf(n);
		return true;
	}

	double getNote_pos(int64_t id) { double p, d; uint64_t k; if (!getNoteFields(id, p, d, k)) return 0.0; return p; }
	double getNote_dur(int64_t id) { double p, d; uint64_t k; if (!getNoteFields(id, p, d, k)) return 0.0; return d; }
	uint64_t getNote_kind(int64_t id) { double p, d; uint64_t k; if (!getNoteFields(id, p, d, k)) return 0; return k; }
	double notePositionAt(int64_t id) { return getNote_pos(id); }

	// ---- bounds ----
	int64_t lowerBoundPos(double target) {
		if (units.empty()) return 0;
		size_t lo = 0, hi = units.size();
		while (lo < hi) {
			const size_t mid = lo + (hi - lo) / 2;
			if (unitLastPos(mid) < target) lo = mid + 1; else hi = mid;
		}
		for (size_t ui = lo; ui < units.size(); ++ui) {
			Unit& u = units[ui];
			const int64_t base = u.baseId;
			const auto it = std::lower_bound(u.notes.begin(), u.notes.end(), target, posLess);
			const int64_t idx = (int64_t)(it - u.notes.begin());
			if (idx < (int64_t)u.notes.size()) return base + idx;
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
			Unit& u = units[ui];
			const int64_t base = u.baseId;
			const auto it = std::upper_bound(u.notes.begin(), u.notes.end(), target, [](double v, const ChartNote& n) { return v < n.pos; });
			const int64_t idx = (int64_t)(it - u.notes.begin());
			if (idx < (int64_t)u.notes.size()) return base + idx;
		}
		return totalNotes;
	}

	// ---- editing ----
	size_t routeOf(double pos) const { return findUnitBySec(secondOf(pos)); }

	size_t shardLowerBound(size_t ui, double pos) {
		if (ui >= units.size()) return 0;
		const auto it = std::lower_bound(units[ui].notes.begin(), units[ui].notes.end(), pos, posLess);
		return (size_t)(it - units[ui].notes.begin());
	}

	int64_t shardBaseId(size_t ui) const { return ui < units.size() ? units[ui].baseId : totalNotes; }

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

	int64_t add(const ChartNote& cn) {
		const int64_t sec = secondOf(cn.pos);
		size_t ui = findUnitBySec(sec);
		if (ui == units.size()) ui = createUnit(sec);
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
		if (id < 0) id = 0;
		if (id >= totalNotes) return add(cn);
		const size_t ui = unitById(id);
		if (ui >= units.size()) return add(cn);
		// The id's unit can be gone (the last note of a single-note shard
		// was removed, e.g. undo/redo) or belong to another second; never
		// insert a note into a unit of the wrong second — route by position.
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
		if (slot > u.notes.size()) slot = u.notes.size();
		u.notes.insert(u.notes.begin() + (long)slot, cns, cns + m);
		if (u.bitsInit) { u.judge.insertBlock(slot, m); u.hit.insertBlock(slot, m); }
		u.noteCount = u.notes.size();
	}

	void rebuildAccounting(const std::vector<size_t>&) { rebuildTotals(); }

	// ---- column/lane range kernels (the editor's mirror and shift) ----
	// Mirror and shift act on whole id ranges. Walking the units once per
	// range and the unit's contiguous note array turns the old per-note
	// unitById() binary search + read/modify into one tight pass. Blocks of
	// four notes use SSE2 for the 32-bit column/lane math; the tail and any
	// block with out-of-range stored fields use the exact scalar wrap.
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
	// Loads the (idx, kindLo) pairs of 4 consecutive ChartNotes: each pair is
	// the 8-byte tail of a 24-byte record, so one 64-bit load per note.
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
		const __m128i p01 = _mm_unpacklo_epi32(idx, kind);   // [i0,k0,i1,k1]
		const __m128i p23 = _mm_unpackhi_epi32(idx, kind);   // [i2,k2,i3,k3]
		_mm_storel_epi64(reinterpret_cast<__m128i*>(&notes[0].idx), p01);
		_mm_storel_epi64(reinterpret_cast<__m128i*>(&notes[1].idx), _mm_srli_si128(p01, 8));
		_mm_storel_epi64(reinterpret_cast<__m128i*>(&notes[2].idx), p23);
		_mm_storel_epi64(reinterpret_cast<__m128i*>(&notes[3].idx), _mm_srli_si128(p23, 8));
	}
#endif

	// Min/max of the 32-bit column index over an id range (clamped). Returns
	// the number of notes scanned; minIdx = 0xFFFFFFFF and maxIdx = 0 when
	// the range holds no note.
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

	// Column mirror over an id range: idx := sum - idx (unsigned 32-bit wrap).
	int64_t mirrorIndexRange(int64_t lo, int64_t hi, uint32_t sum) {
		if (hi < lo || totalNotes <= 0) return 0;
		if (lo < 0) lo = 0;
		if (hi >= totalNotes) hi = totalNotes - 1;
		if (lo > hi) return 0;
		int64_t flipped = 0;
		for (size_t ui = unitById(lo); ui < units.size(); ++ui) {
			Unit& u = units[ui];
			if (u.baseId > hi) break;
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

	// Column/lane shift over an id range: idx := (idx + dIndex) mod mania,
	// lane := (lane + dLane) mod strumlineCount (floor-mod, unsigned wrap).
	int64_t shiftRange(int64_t lo, int64_t hi, int32_t dIndex, int32_t dLane,
			uint32_t mania, uint32_t strumlineCount) {
		if (hi < lo || totalNotes <= 0) return 0;
		if (mania < 1u) mania = 1u;
		if (strumlineCount < 1u) strumlineCount = 1u;
		// The lane field is 8 bits: a wider strumline range is capped at 256
		// so a wrapped lane can never spill into the type bits.
		if (strumlineCount > 256u) strumlineCount = 256u;
		if (lo < 0) lo = 0;
		if (hi >= totalNotes) hi = totalNotes - 1;
		if (lo > hi) return 0;
		const uint32_t m = mania, s = strumlineCount;
		const uint32_t di = edWrapMod(dIndex, m);
		const uint32_t dl = edWrapMod(dLane, s);
		int64_t shifted = 0;
		for (size_t ui = unitById(lo); ui < units.size(); ++ui) {
			Unit& u = units[ui];
			if (u.baseId > hi) break;
			size_t a = 0, n = 0;
			if (!edSegment(u, lo, hi, a, n)) continue;
			ChartNote* notes = u.notes.data() + a;
			size_t k = 0;
#if FVC_EDIT_SSE2
			// The vector wrap needs idx + di < 2^31 for a signed compare, so
			// the fast path only runs for ranges up to 2^30; bigger ranges use
			// the exact scalar modulo.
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
					// Fast path only when every stored idx < mania and lane < strumlines.
					const __m128i idxOk = _mm_cmpgt_epi32(vmx, _mm_xor_si128(idx, signBit));
					const __m128i laneOk = _mm_cmpgt_epi32(vsx, _mm_xor_si128(lanes, signBit));
					if (_mm_movemask_epi8(_mm_and_si128(idxOk, laneOk)) != 0xFFFF) {
						for (size_t t = k; t < k + 4; ++t) edShiftOneScalar(notes[t], di, dl, m, s);
						continue;
					}
					const __m128i isum = _mm_add_epi32(idx, vdi);
					const __m128i icmp = _mm_cmpgt_epi32(isum, vm1); // isum >= mania
					idx = _mm_or_si128(_mm_and_si128(icmp, _mm_sub_epi32(isum, vm)),
						_mm_andnot_si128(icmp, isum));
					const __m128i lsum = _mm_add_epi32(lanes, vdl);
					const __m128i lcmp = _mm_cmpgt_epi32(lsum, vs1); // lsum >= strumlines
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

	// Note-tool replace: swaps the note at `id` in its OWN unit. Same-position
	// replacements (hold duration, retype) keep the exact id; a position in
	// another second removes + re-adds by position.
	int64_t replaceAtId(int64_t id, const ChartNote& cn) {
		if (id < 0 || id >= totalNotes) return -1;
		const size_t ui = unitById(id);
		if (ui >= units.size()) return -1;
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

	// ---- judgement state ----
	bool getJudge(int64_t id) {
		if (id < 0 || id >= totalNotes) return false;
		const size_t ui = unitById(id);
		if (ui >= units.size()) return false;
		Unit& u = units[ui];
		ensureBits(u);
		return u.judge.get((uint64_t)(id - u.baseId));
	}
	void setJudge(int64_t id, bool value) {
		if (id < 0 || id >= totalNotes) return;
		const size_t ui = unitById(id);
		if (ui >= units.size()) return;
		Unit& u = units[ui];
		ensureBits(u);
		u.judge.set((uint64_t)(id - u.baseId), value);
	}
	bool getHit(int64_t id) {
		if (id < 0 || id >= totalNotes) return false;
		const size_t ui = unitById(id);
		if (ui >= units.size()) return false;
		Unit& u = units[ui];
		ensureBits(u);
		return u.hit.get((uint64_t)(id - u.baseId));
	}
	void setHit(int64_t id, bool value) {
		if (id < 0 || id >= totalNotes) return;
		const size_t ui = unitById(id);
		if (ui >= units.size()) return;
		Unit& u = units[ui];
		ensureBits(u);
		u.hit.set((uint64_t)(id - u.baseId), value);
	}
	int getJudgeState(int64_t id) {
		if (id < 0 || id >= totalNotes) return 0;
		const size_t ui = unitById(id);
		if (ui >= units.size()) return 0;
		Unit& u = units[ui];
		ensureBits(u);
		const uint64_t local = (uint64_t)(id - u.baseId);
		return (u.judge.get(local) ? 1 : 0) | (u.hit.get(local) ? 2 : 0);
	}
	void clearJudged() {
		for (auto& u : units) if (u.bitsInit) { u.judge.clearAll(); u.hit.clearAll(); }
	}

	// ---- snapshot / write ----
	// Writes the live store as an FVC8 file (exact doubles, pure float64 note
	// elements + the shard increment markers). fvc8::encodeFile owns the container.
	bool snapshotTo(std::vector<uint8_t>& out) {
		out.clear();
		std::vector<fvc8::Note> all;
		for (size_t ui = 0; ui < units.size(); ++ui) {
			for (const ChartNote& cn : units[ui].notes) all.push_back(fvc8FromChartNote(cn));
		}
		return fvc8::encodeFile(all, out);
	}

	bool writeTo(const char* path) {
		std::vector<uint8_t> bytes;
		if (!snapshotTo(bytes)) return false;
		std::ofstream f(path, std::ios::binary | std::ios::trunc);
		if (!f) return false;
		f.write(reinterpret_cast<const char*>(bytes.data()), (std::streamsize)bytes.size());
		return f.good();
	}

	// Collect the notes in [fromSec, toSec) into `scratch` (and optionally
	// their global ids into `ids`).
	bool readTimeWindow(double fromSec, double toSec, double skipGapSec,
			std::vector<ChartNote>& scratch, std::vector<int64_t>* ids = nullptr) {
		scratch.clear();
		if (ids) ids->clear();
		if (!(toSec > fromSec)) return true;
		TimeWindowFilter wf(fromSec, toSec, skipGapSec);
		for (size_t ui = 0; ui < units.size(); ++ui) {
			if (wf.stopped) break;
			const Unit& u = units[ui];
			if (unitLastPos(ui) < fromSec) continue;
			if (unitFirstPos(ui) >= toSec) { wf.stopped = true; break; }
			for (size_t k = 0; k < u.notes.size(); ++k) {
				const TimeWindowFilter::Result res = wf.feed(u.notes[k].pos);
				if (res == TimeWindowFilter::Stop) break;
				if (res != TimeWindowFilter::Accept) continue;
				scratch.push_back(u.notes[k]);
				if (ids) ids->push_back(u.baseId + (int64_t)k);
			}
		}
		return true;
	}

	// ---- streaming time cursor (for the Haxe spawner) ----
	int64_t timePrepare(double fromSec, double toSec, double skipGapSec) {
		std::vector<ChartNote> oldScratch = std::move(tc.scratch);
		std::vector<int64_t> oldIds = std::move(tc.ids);
		tc = TimeCursor();
		tc.scratch = std::move(oldScratch);
		tc.ids = std::move(oldIds);
		tc.scratch.clear();
		tc.ids.clear();
		if (units.empty() || !(toSec > fromSec)) return 0;
		tc.from = fromSec;
		tc.to = toSec;
		tc.skipGap = skipGapSec > 0.0 ? skipGapSec : 0.0;
		if (!readTimeWindow(fromSec, toSec, tc.skipGap, tc.scratch, &tc.ids)) return 0;
		if (tc.scratch.empty() || tc.ids.size() != tc.scratch.size()) return 0;
		tc.i = 0;
		tc.hasCurrent = true;
		tc.active = true;
		return 1;
	}

	bool timeNext() {
		if (!tc.active || !tc.hasCurrent || tc.i >= tc.scratch.size()) {
			tc.active = false;
			tc.hasCurrent = false;
			return false;
		}
		tc.out = tc.scratch[tc.i];
		tc.outId = tc.ids[tc.i];
		++tc.i;
		if (tc.i < tc.scratch.size()) {
			tc.hasCurrent = true;
		} else {
			tc.hasCurrent = false;
			tc.active = false;
		}
		return true;
	}

	double timePos() const { return tc.out.pos; }
	double timeDur() const { return tc.out.dur; }
	uint64_t timeKind() const { return chart_kindOf(tc.out); }
	int64_t timeId() const { return tc.outId; }

	// ---- test helpers ----
	size_t debugUnitCount() const { return units.size(); }
	size_t debugOpenUnitCount() const { return units.size(); }
	bool debugUnitIsOpen(size_t ui) const { return ui < units.size(); }
	bool debugUnitHasRaw(size_t) const { return false; }
	uint64_t debugRawShardBytes(size_t) const { return 0; }
	int debugUnitNotes(size_t ui) const { return ui < units.size() ? (int)units[ui].noteCount : 0; }
	int64_t debugUnitSec(size_t ui) const { return ui < units.size() ? units[ui].sec : 0; }
	size_t debugTimeScratchSize() const { return tc.scratch.size(); }
	size_t debugTimeScratchCapacity() const { return tc.scratch.capacity(); }

	bool isSorted() {
		double prev = 0.0; bool have = false;
		for (int64_t id = 0; id < totalNotes; ++id) {
			double p = getNote_pos(id);
			if (have && p < prev) return false;
			prev = p; have = true;
		}
		return true;
	}
};

static bool ends_with_fvc(const std::string& str) {
	static const std::string suffix = ".fvc";
	if (suffix.size() > str.size()) return false;
	return str.compare(str.size() - suffix.size(), suffix.size(), suffix) == 0;
}

// === v3.8.3: THE DEFERRED SAVER ==========================================
// Saves never run on the game thread: save() snapshots the store to a
// complete FVC8 byte image under the store lock (the only part that reads
// live shard state) and queues it here. A single writer thread then writes
// path+".tmp" and renames it over the target — an ATOMIC replace, so a
// crash mid-write leaves the previous chart intact. A queued write to the
// same path is replaced by the newer one; drain() blocks until everything
// queued is on disk; shutdown() stops the writer (process exit).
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
			// Atomic replace: the target is never missing between a remove
			// and a rename (the old code could lose the chart on a crash).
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

class ChartFileReader {
private:
	std::string filename;
	ShardedNoteStore store;
	bool loadedFromDisk = false;
	bool dirty = false;
	bool editorMode = false;
	bool applyingNotes = false;
	mutable std::shared_mutex dataMutex;   // v4.1: reads share, writes exclude


#ifndef CHART_FILE_NO_TRANSPILER
	void writeHeaderFile(const std::string& songDir, const rapidjson::Document& doc, int totalColumns) {
		std::string headerPath = songDir + "/header.txt";
		std::ifstream test(headerPath);
		if (test.good()) {
			test.close();
			return;
		}
		test.close();

		std::string title = "N/A";
		std::string artist = "N/A";
		std::string genre = "N/A";
		double speed = 1.0;
		double bpm = 100.0;
		std::string stage = "stage";
		std::string player1 = "dad";
		std::string player2 = "bf";
		std::string gf = "gf";

		if (doc.HasMember("song") && doc["song"].IsObject()) {
			const auto& song = doc["song"];
			if (song.HasMember("song") && song["song"].IsString()) title = song["song"].GetString();
			if (song.HasMember("bpm") && song["bpm"].IsNumber()) bpm = song["bpm"].GetDouble();
			if (song.HasMember("speed") && song["speed"].IsNumber()) speed = song["speed"].GetDouble();
			if (song.HasMember("player1") && song["player1"].IsString()) player1 = song["player1"].GetString();
			if (song.HasMember("player2") && song["player2"].IsString()) player2 = song["player2"].GetString();
			if (song.HasMember("gfVersion") && song["gfVersion"].IsString()) gf = song["gfVersion"].GetString();
			if (song.HasMember("stage") && song["stage"].IsString()) stage = song["stage"].GetString();
		}

		speed *= 0.45;

		std::ofstream out(headerPath);
		if (!out) return;
		out << "Title: " << title << "\n";
		out << "Artist: " << artist << "\n";
		out << "Genre: " << genre << "\n";
		out << "Speed: " << speed << "\n";
		out << "BPM: " << bpm << "\n";
		out << "Time Signature: 4/4\n";
		out << "Stage: " << stage << "\n";
		out << "Instrumental: " << songDir << "/Inst.ogg\n";
		std::ifstream voicesPlayer(songDir + "/Voices-Player.ogg");
		std::ifstream voicesOpponent(songDir + "/Voices-Opponent.ogg");
		bool useTwoVoiceFiles = false;
		if (voicesPlayer.good()) { voicesPlayer.close(); useTwoVoiceFiles = true; }
		if (voicesOpponent.good()) { voicesOpponent.close(); useTwoVoiceFiles = true; }
		if (useTwoVoiceFiles) {
			out << "Voices: " << songDir << "/Voices-Player.ogg, " << songDir << "/Voices-Opponent.ogg\n";
		}
		else {
			out << "Voices: " << songDir << "/Voices.ogg\n";
		}
		out << "Mania: " << totalColumns << "\n";
		out << "Difficulty: #8\n";
		out << "Game Over:\n";
		out << "Theme: vanilla\n";
		out << "BPM: " << bpm << "\n";
		out << "Characters:\n";
		out << player1 << ", enemy\n";
		out << "pos -700 300\n";
		out << "cam 0 45\n";
		out << gf << ", other\n";
		out << "pos -100 300\n";
		out << "cam 0 45\n";
		out << player2 << ", player\n";
		out << "pos 200 300\n";
		out << "cam 0 45";
		out.close();
	}

	void generateEventJson(const std::string& songDir, const rapidjson::Document& doc) {
		std::string eventsPath = songDir + "/eventList.json";
		std::ifstream test(eventsPath);
		if (test.good()) {
			test.close();
			return;
		}
		test.close();

		rapidjson::Document outDoc;
		outDoc.SetObject();
		rapidjson::Document::AllocatorType& allocator = outDoc.GetAllocator();
		rapidjson::Value eventsArray(rapidjson::kArrayType);

		if (doc.IsObject() && doc.HasMember("song") && doc["song"].IsObject()) {
			const auto& song = doc["song"];
			if (song.HasMember("events") && song["events"].IsArray()) {
				const auto& psychEvents = song["events"];
				for (auto& eventGroup : psychEvents.GetArray()) {
					if (!eventGroup.IsArray() || eventGroup.Size() < 2) continue;
					double time_ms = 0.0;
					if (eventGroup[0].IsNumber()) time_ms = eventGroup[0].GetDouble();
					if (!eventGroup[1].IsArray()) continue;
					for (auto& subEvent : eventGroup[1].GetArray()) {
						if (!subEvent.IsArray() || subEvent.Size() < 1) continue;
						std::string evName = subEvent[0].IsString() ? subEvent[0].GetString() : "";
						std::string val1 = "";
						std::string val2 = "";
						if (subEvent.Size() > 1 && subEvent[1].IsString()) val1 = subEvent[1].GetString();
						else if (subEvent.Size() > 1 && subEvent[1].IsNumber()) {
							val1 = subEvent[1].IsInt() ? std::to_string(subEvent[1].GetInt()) : std::to_string(subEvent[1].GetDouble());
						}
						if (subEvent.Size() > 2 && subEvent[2].IsString()) val2 = subEvent[2].GetString();
						else if (subEvent.Size() > 2 && subEvent[2].IsNumber()) {
							val2 = subEvent[2].IsInt() ? std::to_string(subEvent[2].GetInt()) : std::to_string(subEvent[2].GetDouble());
						}
						rapidjson::Value newEventObj(rapidjson::kObjectType);
						newEventObj.AddMember("evName", rapidjson::Value(evName.c_str(), allocator).Move(), allocator);
						newEventObj.AddMember("value1", rapidjson::Value(val1.c_str(), allocator).Move(), allocator);
						newEventObj.AddMember("value2", rapidjson::Value(val2.c_str(), allocator).Move(), allocator);
						newEventObj.AddMember("evTime", time_ms, allocator);
						eventsArray.PushBack(newEventObj, allocator);
					}
				}
			}

			if (song.HasMember("notes") && song["notes"].IsArray()) {
				for (auto& section : song["notes"].GetArray()) {
					if (!section.IsObject() || !section.HasMember("sectionNotes") || !section["sectionNotes"].IsArray()) continue;
					for (auto& note : section["sectionNotes"].GetArray()) {
						if (!note.IsArray() || note.Size() < 3) continue;
						if (note[1].IsNumber() && note[1].GetDouble() == -1.0) {
							double time_ms = note[0].IsNumber() ? note[0].GetDouble() : 0.0;
							std::string evName = note[2].IsString() ? note[2].GetString() : "";
							std::string val1 = (note.Size() > 3 && note[3].IsString()) ? note[3].GetString() : "";
							std::string val2 = (note.Size() > 4 && note[4].IsString()) ? note[4].GetString() : "";
							rapidjson::Value newEventObj(rapidjson::kObjectType);
							newEventObj.AddMember("evName", rapidjson::Value(evName.c_str(), allocator).Move(), allocator);
							newEventObj.AddMember("value1", rapidjson::Value(val1.c_str(), allocator).Move(), allocator);
							newEventObj.AddMember("value2", rapidjson::Value(val2.c_str(), allocator).Move(), allocator);
							newEventObj.AddMember("evTime", time_ms, allocator);
							eventsArray.PushBack(newEventObj, allocator);
						}
					}
				}
			}
		}

		size_t eventCount = eventsArray.Size();
		outDoc.AddMember("events", eventsArray, allocator);
		std::ofstream ofs(eventsPath);
		if (!ofs) return;
		rapidjson::OStreamWrapper osw(ofs);
		rapidjson::PrettyWriter<rapidjson::OStreamWrapper> writer(osw);
		outDoc.Accept(writer);
		ofs.close();
	}

	// v4 writeNote: positions and durations are EXACT source doubles — the
	// JSON's ms values divided by 1000.0 land bit-exact in the float64
	// lanes, and the FVC8 format preserves them losslessly.
	inline bool writeNote(ChartNote& outNote, double time_ms, int lane, double sustain_ms, bool mustHitSection, bool isPsychV1, bool isVSlice, int totalColumns) {
		if (lane < 0) return false;
		int strumline;
		if (isVSlice) {
			strumline = (lane >= totalColumns) ? 1 : 0;
		}
		else if (isPsychV1) {
			strumline = (lane < totalColumns) ? 1 : 0;
		}
		else {
			bool gottaHitNote = (lane < totalColumns) ? mustHitSection : !mustHitSection;
			strumline = gottaHitNote ? 1 : 0;
		}
		const int index = lane % totalColumns;
		const int type = strumline;
		const double pos = time_ms / 1000.0;             // exact seconds double
		const double dur = sustain_ms > 0.0 ? sustain_ms / 1000.0 : 0.0; // clamp rule
		outNote = packNote(pos, dur, (uint32_t)index, (uint32_t)type, (uint32_t)strumline);
		return true;
	}

	void transpileJsonToFvc(const char* jsonPath) {
		std::ifstream ifs(jsonPath);
		if (!ifs) {
			return;
		}
		rapidjson::IStreamWrapper isw(ifs);
		rapidjson::Document doc;
		doc.ParseStream(isw);
		ifs.close();
		if (doc.HasParseError()) {
			return;
		}

		std::string jsonStr(jsonPath);
		size_t lastSlash = jsonStr.find_last_of("/\\");
		std::string songDir = (lastSlash == std::string::npos) ? "." : jsonStr.substr(0, lastSlash);

		bool isVSlice = doc.HasMember("chart");
		bool isPsych = doc.HasMember("song");
		bool isPsychV1 = false;
		if (isPsych) {
			const auto& song = doc["song"];
			if (song.HasMember("format") && song["format"].IsString()) {
				std::string fmt = song["format"].GetString();
				if (fmt.find("psych_v1") != std::string::npos) isPsychV1 = true;
			}
		}

		int ammo[] = { 4, 6, 7, 9 };
		int totalColumns = 4;
		if (isPsych) {
			const auto& song = doc["song"];
			if (song.HasMember("mania") && song["mania"].IsInt()) totalColumns = song["mania"].GetInt();
		}
		else if (isVSlice) {
			if (doc.HasMember("mania") && doc["mania"].IsInt()) totalColumns = doc["mania"].GetInt();
		}
		if (totalColumns < 4) totalColumns = ammo[totalColumns];

		std::string fvcPath = std::string(jsonPath);
		size_t dot = fvcPath.find_last_of('.');
		if (dot != std::string::npos) fvcPath = fvcPath.substr(0, dot);
		fvcPath += ".fvc";

		std::ofstream out(fvcPath, std::ios::binary | std::ios::trunc);
		if (!out) {
			return;
		}

		std::vector<ChartNote> collected;
		size_t writeIndex = 0;
		ChartNote currentNote;

		if (isVSlice) {
			const auto& chart = doc["chart"];
			if (chart.HasMember("notes") && chart["notes"].IsObject()) {
				for (auto& diff : chart["notes"].GetObject()) {
					if (diff.value.IsArray()) {
						for (const auto& note : diff.value.GetArray()) {
							if (note.IsObject() && note.HasMember("t") && note.HasMember("d")) {
								double t = note["t"].GetDouble();
								int d = note["d"].GetInt();
								double l = note.HasMember("l") && note["l"].IsNumber() ? note["l"].GetDouble() : 0;
								if (writeNote(currentNote, t, d, l, true, false, true, totalColumns))
									collected.push_back(currentNote);
							}
						}
					}
				}
			}
		}
		else if (isPsych) {
			const auto& song = doc["song"];
			if (song.HasMember("notes") && song["notes"].IsArray()) {
				for (const auto& section : song["notes"].GetArray()) {
					if (section.IsObject() && section.HasMember("sectionNotes") && section["sectionNotes"].IsArray()) {
						bool mustHit = true;
						if (section.HasMember("mustHitSection") && section["mustHitSection"].IsBool())
							mustHit = section["mustHitSection"].GetBool();
						for (const auto& note : section["sectionNotes"].GetArray()) {
							if (note.IsArray() && note.Size() >= 3) {
								if (note[1].IsNumber() && note[1].GetInt() == -1) continue;
								double t = note[0].IsNumber() ? note[0].GetDouble() : 0.0;
								int lane = note[1].IsNumber() ? note[1].GetInt() : 0;
								double sustain = note[2].IsNumber() ? note[2].GetDouble() : 0.0;
								if (writeNote(currentNote, t, lane, sustain, mustHit, isPsychV1, false, totalColumns))
									collected.push_back(currentNote);
							}
						}
					}
				}
			}
		}

		radix_sort_notes_inplace(collected.data(), collected.size());
		writeIndex = collected.size();
		if (writeIndex == 0) {
			out.close();
			std::remove(fvcPath.c_str());
			return;
		}

		// FVC8 output: uncompressed incremental SoA, shards of up to 4096
		// notes (every note element is 8 bytes, 16 with a duration).
		{
			std::vector<uint8_t> file;
			if (!encodeFvc7FromChartNotes(collected, file)) return;
			out.write(reinterpret_cast<const char*>(file.data()), (std::streamsize)file.size());
		}
		out.close();

		writeHeaderFile(songDir, doc, totalColumns);

		std::string evtPath = songDir + "/events.json";
		std::ifstream ifs_(evtPath);
		if (!ifs_) {
			generateEventJson(songDir, doc);
		}
		else {
			rapidjson::IStreamWrapper jsw(ifs_);
			rapidjson::Document evtDoc;
			evtDoc.ParseStream(jsw);
			ifs_.close();
			if (evtDoc.HasParseError()) {
				return;
			}
			generateEventJson(songDir, evtDoc);
		}
		filename = fvcPath;
	}

#endif // CHART_FILE_NO_TRANSPILER

	bool loadFromFvc(const char* path) {
		std::ifstream in(path, std::ios::binary | std::ios::ate);
		if (!in) return false;
		const std::streamsize fileSize = in.tellg();
		if (fileSize < 4) return false;
		in.seekg(0, std::ios::beg);
		std::vector<uint8_t> bytes((size_t)fileSize);
		in.read(reinterpret_cast<char*>(bytes.data()), fileSize);
		if (in.gcount() != fileSize) return false;
		in.close();

		// FVC8 is the only chart format: uncompressed 64-bit-float note
		// elements plus the shard increment markers. Anything else is rejected
		// (a JSON source beside it is re-transpiled by open()).
		if (std::memcmp(bytes.data(), "FVC8", 4) != 0) return false;
		std::vector<fvc8::Note> decoded;
		if (!fvc8::decodeFile(bytes.data(), bytes.size(), decoded)) return false;
		std::vector<ChartNote> notes;
		notes.reserve(decoded.size());
		for (const fvc8::Note& n : decoded) {
			notes.push_back(packNote(n.pos, n.dur, n.idx, n.type, n.lane));
		}
		chart_router_reset();
		std::unique_lock<std::shared_mutex> lk(dataMutex);
		return store.adoptDecoded(std::move(notes));
	}

#ifndef CHART_FILE_NO_TRANSPILER
	void generateHeaderOnly(const char* jsonPath, const std::string& songDir) {
		std::ifstream ifs(jsonPath);
		if (!ifs) {
			return;
		}
		rapidjson::IStreamWrapper isw(ifs);
		rapidjson::Document doc;
		doc.ParseStream(isw);
		ifs.close();
		if (doc.HasParseError()) {
			return;
		}
		bool isPsych = doc.HasMember("song");
		bool isVSlice = doc.HasMember("chart");
		int ammo[] = { 4, 6, 7, 9 };
		int totalColumns = 4;
		if (isPsych) {
			const auto& song = doc["song"];
			if (song.HasMember("mania") && song["mania"].IsInt()) totalColumns = song["mania"].GetInt();
		}
		else if (isVSlice) {
			if (doc.HasMember("mania") && doc["mania"].IsInt()) totalColumns = doc["mania"].GetInt();
		}
		if (totalColumns < 4) totalColumns = ammo[0];
		writeHeaderFile(songDir, doc, totalColumns);
		generateEventJson(songDir, doc);
	}

	bool ends_with(const std::string& str, const std::string& suffix) {
		if (suffix.size() > str.size()) return false;
		return str.compare(str.size() - suffix.size(), suffix.size(), suffix) == 0;
	}
#endif // CHART_FILE_NO_TRANSPILER

public:
	bool open(const char* path) {
		std::string pathStr(path);
		size_t lastSlash = pathStr.find_last_of("/\\");
		std::string songDir = (lastSlash == std::string::npos) ? "." : pathStr.substr(0, lastSlash);

#ifdef CHART_FILE_NO_TRANSPILER
		if (!ends_with_fvc(pathStr)) {
			return false;
		}
		filename = pathStr;
#else
		std::string headerPath = songDir + "/header.txt";
		std::ifstream headerTest(headerPath);
		bool headerExists = headerTest.good();
		headerTest.close();

		if (ends_with(pathStr, ".fvc")) {
			filename = pathStr;
			if (!headerExists) {
				std::string jsonPath = pathStr.substr(0, pathStr.length() - 4) + ".json";
				std::ifstream jsonTest(jsonPath);
				bool jsonExists = jsonTest.good();
				jsonTest.close();
				if (jsonExists) {
					generateHeaderOnly(jsonPath.c_str(), songDir);
				}
				else {
				}
			}
		}
		else {
			std::string fvcPath = pathStr.substr(0, pathStr.length() - 5) + ".fvc";
			std::ifstream fvcTest(fvcPath);
			bool fvcExists = fvcTest.good();
			fvcTest.close();
			if (fvcExists) {
				bool fvcIsCurrent = false;
				{
					std::ifstream fvcHead(fvcPath, std::ios::binary);
					char magic[4] = { 0, 0, 0, 0 };
					if (fvcHead.read(magic, 4) && fvcHead.gcount() == 4) {
						if (std::memcmp(magic, "FVC8", 4) == 0) {
							unsigned char ver[2] = { 0, 0 };
							if (fvcHead.read(reinterpret_cast<char*>(ver), 2) && fvcHead.gcount() == 2)
								fvcIsCurrent = (ver[0] == (unsigned char)(fvc8::kVersion & 0xFF)
									&& ver[1] == (unsigned char)((fvc8::kVersion >> 8) & 0xFF));
						}
					}
					fvcHead.close();
				}
				if (fvcIsCurrent) {
					filename = fvcPath;
				}
				else {
					transpileJsonToFvc(pathStr.c_str());
				}
				if (!headerExists) generateHeaderOnly(pathStr.c_str(), songDir);
			}
			else {
				transpileJsonToFvc(pathStr.c_str());
			}
		}
#endif

		if (!loadFromFvc(filename.c_str())) {
#ifndef CHART_FILE_NO_TRANSPILER
			// A stale or damaged cache beside its JSON source is rebuilt.
			if (ends_with(filename, ".fvc")) {
				const std::string jsonPath = filename.substr(0, filename.length() - 4) + ".json";
				std::ifstream jsonTest(jsonPath);
				const bool jsonExists = jsonTest.good();
				jsonTest.close();
				if (jsonExists) {
					transpileJsonToFvc(jsonPath.c_str());
					if (!loadFromFvc(filename.c_str())) return false;
				}
				else return false;
			}
			else return false;
#else
			return false;
#endif
		}
		loadedFromDisk = true;
		return true;
	}

public:
	ChartFileReader() = default;
	~ChartFileReader() {
		// v3.8.3: the destructor NEVER encodes and never blocks:
		// unsaved edits are snapshot to bytes and queued; the writer
		// thread lands them on disk while the game thread is already
		// moving on (destroy and reload both drain as needed).
		if (dirty && loadedFromDisk && !filename.empty()) {
			std::unique_lock<std::shared_mutex> lk(dataMutex);   // writer: exclusive
			std::vector<uint8_t> bytes;
			if (store.snapshotTo(bytes)) {
				dirty = false;
				ChartSaver::queue(filename, std::move(bytes));
			}
		}
	}

	void setEditorMode(bool enabled) {
		editorMode = enabled;
		// The editor hovers notes constantly: keep more decoded segments
		// warm so a hover query does not re-decode a segment per frame.
		store.setEditorBudget(enabled);
	}
	void setApplyingNotes(bool enabled) { applyingNotes = enabled; }

	ShardedNoteStore* testStore() { return &store; }

	int64_t getLength() const { return store.size(); }

	double getNote_pos(int64_t index) {
		if (index < 0 || index >= store.size()) return 0.0;
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		return store.getNote_pos(index);
	}

	double getNote_dur(int64_t index) {
		if (index < 0 || index >= store.size()) return 0.0;
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		return store.getNote_dur(index);
	}

	uint64_t getNote_kind(int64_t index) {
		if (index < 0 || index >= store.size()) return 0;
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		return store.getNote_kind(index);
	}

	// v4.1: the FAST read — one shared lock, one unit route, one flat
	// fetch, ALL THREE lanes back through out-params. Haxe builds a
	// MetaNote from a single FFI crossing instead of three.
	bool getNoteFields(int64_t index, double& pos, double& dur, uint64_t& kind) {
		if (index < 0 || index >= store.size()) {
			pos = 0.0; dur = 0.0; kind = 0;
			return false;
		}
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		return store.getNoteFields(index, pos, dur, kind);
	}

	// v4 addNote: position AND duration are seconds (float64) — the exact
	// doubles become the note's lanes 0/1 verbatim (negatives clamp to 0).
	int64_t addNote(double position, double duration, uint32_t index, uint32_t type, uint32_t lane) {
		const ChartNote cn = packNote(position, duration, index, type, lane);
		std::unique_lock<std::shared_mutex> lk(dataMutex);   // writer: exclusive
		const int64_t id = store.add(cn);
		dirty = true;
		return id;
	}

	// Undo/redo replace helper: re-insert at the id a note was removed
	// from, so a replacement keeps the removed note's slot and no id after
	// it moves.
	int64_t insertNoteAtId(int64_t id, double position, double duration,
		uint32_t index, uint32_t type, uint32_t lane) {
		const ChartNote cn = packNote(position, duration, index, type, lane);
		std::unique_lock<std::shared_mutex> lk(dataMutex);   // writer: exclusive
		const int64_t got = store.insertAtId(id, cn);
		dirty = true;
		return got;
	}

	void insertNote(double pos, double dur, uint32_t idx, uint32_t type) {
		addNote(pos, dur, idx, type, type == 0 ? 0 : 1);
	}

	void removeNote(int64_t id) {
		if (id < 0 || id >= store.size()) return;
		std::unique_lock<std::shared_mutex> lk(dataMutex);   // writer: exclusive
		store.remove(id);
		dirty = true;
	}

	// Note-tool replace: removes the note and re-inserts its replacement at
	// the SAME global id under ONE lock, so a hold-duration or retype edit
	// never moves any later id. Returns the new id, or -1 on a bad id.
	int64_t replaceNoteAtId(int64_t id, double position, double duration,
		uint32_t index, uint32_t type, uint32_t lane) {
		if (id < 0 || id >= store.size()) return -1;
		const ChartNote cn = packNote(position, duration, index, type, lane);
		std::unique_lock<std::shared_mutex> lk(dataMutex);   // writer: exclusive
		if (id < 0 || id >= store.size()) return -1;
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
		std::unique_lock<std::shared_mutex> lk(dataMutex);   // writer: exclusive
		store.setJudge(index, value);
	}

	bool getHitFlag(int64_t index) {
		if (index < 0 || index >= store.size()) return false;
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		return store.getHit(index);
	}

	void setHitFlag(int64_t index, bool value) {
		if (index < 0 || index >= store.size()) return;
		std::unique_lock<std::shared_mutex> lk(dataMutex);   // writer: exclusive
		store.setHit(index, value);
	}

	int getJudgeState(int64_t index) {
		if (index < 0 || index >= store.size()) return 0;
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		return store.getJudgeState(index);
	}

	// Streaming time window for the Haxe spawner (positions in seconds).
	// skipGapSec: notes whose positive gap from the last emitted note is
	// below this value are skipped by binary search (0 disables). Notes at
	// the same position (chords) are always kept.
	int64_t timePrepare(double fromSec, double toSec, double skipGapSec) {
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		return store.timePrepare(fromSec, toSec, skipGapSec);
	}
	bool timeNext() {
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		return store.timeNext();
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

	// ================================================================
	// Judgement state — per-shard, in-RAM, flat.
	//
	// Every shard (Unit) of the sharded store owns its OWN flat judgement
	// bit array: allocated freshly zeroed when the shard opens, kept
	// index-aligned across note inserts/removes, and DESTROYED when the
	// shard closes — so a shard that scrolls out of the LRU window and
	// back in comes back with a clean slate automatically. No global
	// zero-out pass is ever needed for that; clearJudgements() below only
	// has to wipe the shards that are open RIGHT NOW.
	// ================================================================

	// Zeroes the judgement bits of every OPEN shard in place (capacity is
	// kept). Closed shards have no judgement state at all — their arrays
	// were destroyed on close and come back freshly zeroed on the next
	// open — so a fresh playthrough only ever pays for the active window.
	void clearJudgements() {
		std::unique_lock<std::shared_mutex> lk(dataMutex);   // writer: exclusive
		store.clearJudged();
	}

	// getNotesFromRange result block: persistent, reused across calls and
	// grown geometrically, tracking its own custom length variable below
	// (the number of valid entries from the LAST call). The host reads
	// entries back through getRangeNoteAt() — zero allocation per query.
	std::vector<int64_t> rangeBlock;
	int64_t rangeBlockLength = 0;

	// Collects the global indexes inside [fromIndex .. toIndex] whose note
	// belongs to (lane, index) — the exact member list of an ambient-
	// occluded visual note (its head plus every chart note that folds into
	// its sprite). `strumlineCount` clamps each note's stored lane the same
	// way the Haxe side does, so stale 6-bit lane values route correctly.
	// Results land in the persistent range block (see above); the return
	// value is the block's custom length.
	int64_t getNotesFromRange(int32_t strumlineCount, int32_t lane, int32_t index,
		int64_t fromIndex, int64_t toIndex) {
		rangeBlockLength = 0;
		const int64_t len = (int64_t)store.size();
		if (len <= 0 || lane < 0 || index < 0) return 0;
		std::shared_lock<std::shared_mutex> lk(dataMutex);   // reader: shared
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
					// Geometric growth of the persistent block — the common
					// dense-spam group reuses yesterday's capacity untouched.
					size_t newCap = rangeBlock.size() > 0 ? rangeBlock.size() * 2 : 16;
					rangeBlock.resize(newCap);
				}
				rangeBlock[(size_t)rangeBlockLength++] = i;
			}
		}
		return rangeBlockLength;
	}

	// Lane of a packed note kind, clamped exactly like NoteSystem.clampLane
	// (strumlineCount <= 0 means "raw lane, no clamp").
	static uint32_t effectiveLane(uint64_t kind, int32_t strumlineCount) {
		uint32_t lane = (uint32_t)(kind & 0xFFu);
		if (strumlineCount <= 0) return lane;
		if (strumlineCount <= 1) return 0;
		if ((int32_t)lane >= strumlineCount) lane = (uint32_t)(strumlineCount - 1);
		return lane;
	}

	// Exact (index, lane, position) lookup with the lock already held.
	// `strumlineCount` <= 0 compares the raw stored lane.
	int64_t findNoteAtLocked(uint32_t index, uint32_t lane, double position,
	    int64_t len, int32_t strumlineCount = 0) {
		if (len <= 0) return -1;
		// Segment-directed lower bound (see lowerBoundPos): the old global
		// binary search decoded ~log2(n) cold segments per call.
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

	// Reads entry `at` of the persistent range block filled by the last
	// getNotesFromRange call. Out-of-range reads return -1.
	int64_t getRangeNoteAt(int32_t at) {
		if (at < 0 || at >= rangeBlockLength) return -1;
		return rangeBlock[(size_t)at];
	}

	// ================================================================
	// Bulk edit API (v3.5) — stage, then commit ONE call.
	//
	// The editor's batch gestures (paste, delete-selection, undo/redo of
	// either) used to cross the FFI per note: one addNote()/removeNote()
	// call each, every one paying lock + lookup + index-shift. The bulk API
	// collapses a whole batch into a single commit while keeping the store
	// semantics byte-identical (each note still goes through the same
	// add()/remove() paths — under ONE lock instead of one per note).
	//
	// addNotes() also computes THE EXACT FINAL GLOBAL INDEXES of the newly
	// added notes, compressed into inclusive ranges in the persistent
	// added-range block below — the 100%-correct undo input. The ids a
	// per-note add() returns go stale the moment a later add lands at or
	// below them, so they are NOT used; see the proof comment in addNotes().
	// ================================================================

	// Staging buffers (editor-thread only — the commits take the lock).
	struct StagedNote {
		double position;    // seconds
		double duration;   // seconds
		uint32_t index, type, lane;
	};
	std::vector<StagedNote> stagedNotes;
	struct StagedRange { int64_t lo, hi; };
	std::vector<StagedRange> stagedRanges;

	// The added-range result block: pairs of [lo, hi] global indexes,
	// sorted ascending, merged-touching — read back through
	// getAddedRangeCount()/getAddedRangeLo()/getAddedRangeHi() with zero
	// allocation (the same persistent-block pattern as rangeBlock).
	std::vector<int64_t> addedRanges; // flattened [lo0, hi0, lo1, hi1, ...]
	int32_t addedRangeCount = 0;

	void stageNote(double position, double duration, uint32_t index,
	    uint32_t type, uint32_t lane) {
		StagedNote sn;
		sn.position = position;
		sn.duration = duration;
		sn.index = index;
		sn.type = type;
		sn.lane = lane;
		stagedNotes.push_back(sn);
	}

	void stageRemovalRange(int64_t lo, int64_t hi) {
		if (lo > hi) return;
		StagedRange sr;
		sr.lo = lo;
		sr.hi = hi;
		stagedRanges.push_back(sr);
	}

	// === Mirror staging (v3.7) ===
	// The selection's id ranges, staged for the in-place column flip.
	// Kept SEPARATE from stagedRanges: a gesture stages either a removal
	// or a mirror, never both, and the mirror's commit semantics differ
	// (involution — no normalization needed, see mirrorNotes).
	std::vector<StagedRange> stagedMirrorRanges;

	void clearStaged() {
		stagedNotes.clear();
		stagedRanges.clear();
		stagedMirrorRanges.clear();
		stagedShiftRanges.clear();
		stagedClipRanges.clear();
	}

	// Stages one inclusive [lo..hi] id range for the mirror commit.
	void stageMirrorRange(int64_t lo, int64_t hi) {
		if (lo > hi) return;
		StagedRange sr;
		sr.lo = lo;
		sr.hi = hi;
		stagedMirrorRanges.push_back(sr);
	}

	// === Shift staging (v3.8) ===
	// The selection's id ranges, staged for the in-place column/lane
	// move. Kept separate from the mirror ranges (same reasoning): a
	// gesture stages exactly one kind.
	std::vector<StagedRange> stagedShiftRanges;

	// Stages one inclusive [lo..hi] id range for the shift commit.
	void stageShiftRange(int64_t lo, int64_t hi) {
		if (lo > hi) return;
		StagedRange sr;
		sr.lo = lo;
		sr.hi = hi;
		stagedShiftRanges.push_back(sr);
	}

	// Appends one [lo, hi] pair to the added-range block, merging it with
	// the tail when it touches or overlaps (callers emit in ascending id
	// order, so the merge only ever looks at the last entry).
	void pushAddedRange(int64_t lo, int64_t hi) {
		if (lo > hi) return;
		if (addedRangeCount > 0) {
			const int64_t lastHi = addedRanges[(size_t)(2 * (addedRangeCount - 1) + 1)];
			if (lo <= lastHi + 1) { // touching or overlapping — fuse
				if (hi > lastHi)
					addedRanges[(size_t)(2 * (addedRangeCount - 1) + 1)] = hi;
				return;
			}
		}
		addedRanges.push_back(lo);
		addedRanges.push_back(hi);
		++addedRangeCount;
	}

	// === v3.8: THE TWO-THREAD BULK ADD (plan / commit / fixup) ===
	// === THE EXACT-INDEX PROOF (why the group ranges are final) ===
	// The staged batch is sorted ascending by position and inserted in
	// that order. Consider one equal-position group of m notes (ties
	// keep staging order). The FIRST member lands at the store's
	// lower-bound slot r for that position. Every LATER member of the
	// group has the SAME position, so its lower bound is that same slot
	// r (the previously inserted group members sit there): each lands
	// at r and pushes the earlier members up by one. After all m
	// inserts the group occupies EXACTLY [r .. r+m-1]. Notes with a
	// strictly greater position always insert after the group (never
	// shifting it), and notes with a strictly smaller position insert
	// below it — so the range is final once the group is done. Groups
	// emit ascending, disjoint, possibly touching ranges —
	// pushAddedRange coalesces those into the minimal range array.
	//
	// The exact-index proof is position-local: an equal-position group
	// of m notes, inserted as a contiguous in-order run at the store's
	// lower-bound slot r for that position, ends up occupying exactly
	// [r .. r+m-1]. The dual path therefore PLANS first (sequential,
	// under the lock, no tree writes): each group's shard and its r are
	// computed from the batch + live trees alone — r from ONE
	// lower-bound search, adjusted by the pending inserts already
	// planned into that shard (all of them sit at or below this group's
	// position by the ascending walk, so the arithmetic is exact).
	// COMMIT then writes groups on TWO THREADS (chart_dual_run) split
	// by parity — but ONLY when no shard receives groups from BOTH
	// halves (a shared shard would take interleaved writes; the check
	// is a sorted-intersection of the two halves' shard sets). Each
	// thread's writes are tree-only (insertPlanned) on shards no other
	// thread touches: zero shared state. FIXUP (after the join) does
	// the shared accounting once: rebuildTotals + one LRU touch per
	// written shard. New-shard creation (an insert beyond the current
	// range) can't be planned safely — the batch falls back to the
	// sequential store.add() loop, identical semantics, one thread.
	// The added-range block is emitted from the PLANNED ids (the
	// group's final id = shard baseId + r, final and unshiftable by
	// the proof), so undo stays 100% index-exact on either path.
	int64_t addNotes() {
		addedRangeCount = 0;
		addedRanges.clear(); // persistent capacity stays; contents reset
		if (stagedNotes.empty()) {
			return 0;
		}
		std::stable_sort(stagedNotes.begin(), stagedNotes.end(),
		    [](const StagedNote& a, const StagedNote& b) { return a.position < b.position; });
		std::unique_lock<std::shared_mutex> lk(dataMutex);   // writer: exclusive
		dirty = true;
		struct Group { size_t begin, count; double position; };
		std::vector<Group> groups;
		{
			size_t i = 0;
			while (i < stagedNotes.size()) {
				size_t j = i + 1;
				while (j < stagedNotes.size()
				    && stagedNotes[j].position == stagedNotes[i].position) ++j;
				Group g;
				g.begin = i; g.count = j - i; g.position = stagedNotes[i].position;
				groups.push_back(g);
				i = j;
			}
		}
		// --- PLAN (sequential, exact; may bail to the fallback) ---
		struct Plan { size_t groupIndex, shard, slot; };
		std::vector<Plan> plan;
		plan.reserve(groups.size());
		std::vector<size_t> pendingInShard;
		bool fallback = false;
		for (size_t gi = 0; gi < groups.size() && !fallback; ++gi) {
			const Group& g = groups[gi];
			const size_t ui = store.routeOf(g.position);
			if (ui == store.shardCount()) { fallback = true; break; }
			store.shardLowerBound(ui, g.position); // ensureOpen side effect
			if (pendingInShard.size() <= ui) pendingInShard.resize(ui + 1, 0);
			// r = the tree's lower bound (which already reflects every
			// LATER position below g's) + the pending inserts planned
			// into this shard (positions <= g.position by construction).
			const size_t r = store.shardLowerBound(ui, g.position) + pendingInShard[ui];
			Plan p;
			p.groupIndex = gi;
			p.shard = ui;
			p.slot = r;
			plan.push_back(p);
			pendingInShard[ui] += g.count;
		}
		if (fallback) {
			// The sequential path (new shard creation / any unplannable
			// batch): the original store.add() loop.
			size_t i = 0;
			int64_t added = 0;
			while (i < stagedNotes.size()) {
				size_t j = i + 1;
				while (j < stagedNotes.size()
				    && stagedNotes[j].position == stagedNotes[i].position) ++j;
				const size_t m = j - i;
				int64_t firstId = -1;
				for (size_t k = i; k < j; ++k) {
					const StagedNote& sn = stagedNotes[k];
					const int64_t id = store.add(packNote(sn.position, sn.duration,
					    sn.index, sn.type, sn.lane));
					if (k == i) firstId = id;
					++added;
				}
				if (firstId >= 0)
					pushAddedRange(firstId, firstId + (int64_t)m - 1);
				i = j;
			}
			stagedNotes.clear();
			return (int64_t)addedRangesTotal();
		}
		// --- COMMIT (two threads when provably safe) ---
		// Split the plan by parity; each half is ascending and writes
		// only its shards' trees. Safe iff the halves' shard sets are
		// disjoint (a shared shard would interleave tree writes).
		bool shardShared = false;
		{
			std::vector<size_t> evenShards, oddShards;
			for (const Plan& p : plan)
				(p.groupIndex % 2 ? oddShards : evenShards).push_back(p.shard);
			std::sort(evenShards.begin(), evenShards.end());
			std::sort(oddShards.begin(), oddShards.end());
			size_t a = 0, b = 0;
			while (a < evenShards.size() && b < oddShards.size()) {
				if (evenShards[a] == oddShards[b]) { shardShared = true; break; }
				if (evenShards[a] < oddShards[b]) ++a; else ++b;
			}
		}
		auto commitHalf = [&](const std::vector<size_t>& idxs) {
			for (size_t which : idxs) {
				const Plan& p = plan[which];
				const Group& g = groups[p.groupIndex];
				// The group's members, packed, in staging order — the
				// contiguous-run requirement of the proof.
				std::vector<ChartNote> cns;
				cns.reserve(g.count);
				for (size_t k = g.begin; k < g.begin + g.count; ++k) {
					const StagedNote& sn = stagedNotes[k];
					cns.push_back(packNote(sn.position, sn.duration, sn.index, sn.type, sn.lane));
				}
				store.insertPlanned(p.shard, p.slot, cns.data(), g.count);
			}
		};
		if (!shardShared && plan.size() >= 2) {
			std::vector<size_t> evenIdx, oddIdx;
			for (size_t pi = 0; pi < plan.size(); ++pi)
				(plan[pi].groupIndex % 2 ? oddIdx : evenIdx).push_back(pi);
			chart_dual_run([&] { commitHalf(evenIdx); }, [&] { commitHalf(oddIdx); });
		}
		else {
			std::vector<size_t> allIdx(plan.size());
			for (size_t pi = 0; pi < plan.size(); ++pi) allIdx[pi] = pi;
			commitHalf(allIdx);
		}
		// --- FIXUP (sequential, once): accounting + LRU. The planned
		// ids are final (the proof), so emit the added-range block now.
		std::vector<size_t> writtenShards;
		for (const Plan& p : plan)
			writtenShards.push_back(p.shard);
		std::sort(writtenShards.begin(), writtenShards.end());
		writtenShards.erase(std::unique(writtenShards.begin(), writtenShards.end()), writtenShards.end());
		store.rebuildAccounting(writtenShards);
		for (const Plan& p : plan) {
			const Group& g = groups[p.groupIndex];
			const int64_t firstId = store.shardBaseId(p.shard) + (int64_t)p.slot;
			pushAddedRange(firstId, firstId + (int64_t)g.count - 1);
		}
		stagedNotes.clear();
		return (int64_t)addedRangesTotal();
	}

	// Sum of the added-range block's widths — the note count it represents.
	int64_t addedRangesTotal() const {
		int64_t n = 0;
		for (int32_t k = 0; k < addedRangeCount; ++k)
			n += addedRanges[(size_t)(2 * k + 1)] - addedRanges[(size_t)(2 * k)] + 1;
		return n;
	}

	// v3.8: the per-shard AFTERWORK of a bulk removal — dense per-shard
	// rebuilds on TWO THREADS via the store's postRemoveShards (disjoint
	// shard state = race-free halves). The reader's pass stays thin: the
	// id walk collects touched shards, then hands them over.

	// Commits EVERY staged removal range as one removal. The ranges are
	// normalized first (sorted, overlapping/touching merged, clamped to the
	// store bounds) so double-staging an id can never remove it twice;
	// the pass then walks the ranges DESCENDING (highest id first), which
	// keeps every not-yet-removed lower id valid — the same discipline the
	// Haxe-side batch removal used, minus the per-note FFI boundary.
	// Returns the number of notes removed.
	int64_t removeNotesFromRangeArray() {
		if (stagedRanges.empty()) return 0;
		// Normalize: sort by lo, then merge touching/overlapping.
		std::sort(stagedRanges.begin(), stagedRanges.end(),
		    [](const StagedRange& a, const StagedRange& b) { return a.lo < b.lo; });
		std::vector<StagedRange> merged;
		for (const StagedRange& sr : stagedRanges) {
			if (!merged.empty() && sr.lo <= merged.back().hi + 1) {
				if (sr.hi > merged.back().hi) merged.back().hi = sr.hi;
			}
			else {
				merged.push_back(sr);
			}
		}
		stagedRanges.clear();
		std::unique_lock<std::shared_mutex> lk(dataMutex);   // writer: exclusive
		int64_t removed = 0;
		// v3.8: the id walk stays SEQUENTIAL (ids shift as notes leave;
		// exactness demands it). The per-shard afterwork (flat-cache
		// re-materialization) runs afterwards on TWO THREADS: a shard
		// that the walk EMPTIED is erased from the units vector, so
		// indexes collected DURING the walk would dangle — the safe set
		// is the store's CURRENT open shards (any shard the walk touched
		// is either still open now or was erased; unopened shards have
		// no cache at all).
		for (auto it = merged.rbegin(); it != merged.rend(); ++it) {
			int64_t hi = it->hi;
			int64_t lo = it->lo;
			// Clamps read the LIVE store size: an earlier (higher) range's
			// removals shrank the store, so a later range's clamps must not
			// use a snapshot. Ranges walk DESCENDING, so lower ranges stay
			// valid while the higher ones disappear.
			if (hi >= (int64_t)store.size()) hi = (int64_t)store.size() - 1;
			if (lo < 0) lo = 0;
			for (int64_t id = hi; id >= lo; --id) {
				if (id >= (int64_t)store.size() || id < 0) continue;
				store.remove(id);
				++removed;
			}
			if (store.size() <= 0) break;
		}
		if (removed > 0) {
			dirty = true;
			store.postRemoveOpenShards();
		}
		return (int64_t)removed;
	}

	// === Mirror commit (v3.7) — see chart_file.h for the contract ===
	// Rewrites the column index of every note in the staged mirror
	// ranges IN PLACE: index := indexLo + indexHi - index. An
	// involution per note — running the commit twice restores every
	// original column — so undo/redo literally replay this call on the
	// same ranges. No add/remove happens: the store orders notes by
	// position only, so ids stay put and the selection (a set of ids)
	// needs no remap. Ranges are only clamped to the live store size;
	// they are deliberately NOT normalized (an id staged twice flips
	// twice = lands back on its original column — harmless), and the
	// walk order does not matter for the same reason. Returns the number
	// of notes flipped.
	int64_t mirrorNotes(int32_t indexLo, int32_t indexHi) {
		if (stagedMirrorRanges.empty()) return 0;
		// Mirror over the full 32-bit column field: idx := lo + hi - idx
		// (unsigned wrap). The staged ranges stay as-is (an id staged twice
		// flips twice = lands back on its original column).
		uint32_t lo = (uint32_t)indexLo, hi = (uint32_t)indexHi;
		if (hi < lo) { const uint32_t t = lo; lo = hi; hi = t; }
		const uint32_t sum = lo + hi;
		std::vector<StagedRange> ranges;
		ranges.swap(stagedMirrorRanges);
		std::unique_lock<std::shared_mutex> lk(dataMutex);   // writer: exclusive
		int64_t flipped = 0;
		for (const StagedRange& sr : ranges)
			flipped += store.mirrorIndexRange(sr.lo, sr.hi, sum);
		if (flipped > 0) dirty = true;
		return flipped;
	}

	// === Shift commit (v3.8) — the Alt+arrow column/lane move ===
	// Rewrites every note in the staged shift ranges IN PLACE: column
	// := wrapMod(column + dIndex, mania), lane := wrapMod(lane + dLane,
	// strumlineCount) — the EXACT wrap discipline the v3.7.1 paste
	// lands notes with (non-negative modulo; Haxe's % keeps the
	// dividend's sign, so C++ % here needs the same guard — both
	// operands arrive non-negative from the editor, but the wrap is
	// written explicitly anyway). Positions, durations, types are
	// untouched and no note is added or removed: ids never move, so
	// the selection survives untouched and UNDO/REDO replay the
	// mirrored delta (-dIndex, -dLane) on the same ranges — a shift by
	// its own inverse. Returns the number of notes shifted.
	int64_t shiftNotes(int32_t dIndex, int32_t dLane, int32_t mania,
	    int32_t strumlineCount) {
		if (stagedShiftRanges.empty()) return 0;
		if (mania < 1) mania = 1;
		if (strumlineCount < 1) strumlineCount = 1;
		std::vector<StagedRange> ranges;
		ranges.swap(stagedShiftRanges);
		std::unique_lock<std::shared_mutex> lk(dataMutex);   // writer: exclusive
		int64_t shifted = 0;
		for (const StagedRange& sr : ranges)
			shifted += store.shiftRange(sr.lo, sr.hi, dIndex, dLane,
				(uint32_t)mania, (uint32_t)strumlineCount);
		if (shifted > 0) dirty = true;
		return shifted;
	}

	// ================================================================
	// Native editor clipboard + slot queries (v4.4)
	// ================================================================
	// The editor's copy/paste used to live in Haxe: copy() read every
	// selected note through the FFI and built one EditNoteData object per
	// note (a select-all on the 2.35M chart allocated 2.35M objects and
	// the GC scanned them forever). The clipboard now lives here as a
	// compact native array; copy and paste are ONE FFI crossing each.
	//
	// The same block holds the slot queries the editor used to answer by
	// walking every note in the snap catchment through File.getNote()
	// (one MetaNote allocation per note per hover frame).
	struct ClipNote {
		double position;   // seconds, relative to the earliest copied note
		double duration;   // seconds
		uint32_t index, type, lane;
	};
	std::vector<ClipNote> clipboard;
	std::vector<StagedRange> stagedClipRanges;

	// Stages one inclusive [lo..hi] id range for the clipboard copy.
	void stageClipboardRange(int64_t lo, int64_t hi) {
		if (lo > hi) return;
		StagedRange sr;
		sr.lo = lo;
		sr.hi = hi;
		stagedClipRanges.push_back(sr);
	}

	// Copies every staged range into the native clipboard, positions
	// rebased to the earliest copied note (the paste anchor). Returns the
	// number of notes copied. The staged ranges are consumed.
	int64_t clipboardCopy() {
		clipboard.clear();
		if (stagedClipRanges.empty()) return 0;
		std::sort(stagedClipRanges.begin(), stagedClipRanges.end(),
		    [](const StagedRange& a, const StagedRange& b) { return a.lo < b.lo; });
		std::vector<StagedRange> merged;
		for (const StagedRange& sr : stagedClipRanges) {
			if (!merged.empty() && sr.lo <= merged.back().hi + 1) {
				if (sr.hi > merged.back().hi) merged.back().hi = sr.hi;
			} else {
				merged.push_back(sr);
			}
		}
		stagedClipRanges.clear();
		std::shared_lock<std::shared_mutex> lk(dataMutex);   // reader: shared
		const int64_t len = (int64_t)store.size();
		double base = 0.0;
		bool haveBase = false;
		for (const StagedRange& r : merged) {
			int64_t lo = r.lo < 0 ? 0 : r.lo;
			int64_t hi = r.hi >= len ? len - 1 : r.hi;
			for (int64_t i = lo; i <= hi; ++i) {
				double p = 0.0, d = 0.0;
				uint64_t k = 0;
				if (!store.getNoteFields(i, p, d, k)) continue;
				if (!haveBase || p < base) { base = p; haveBase = true; }
				ClipNote cn;
				cn.position = p;
				cn.duration = d;
				cn.index = (uint32_t)(k >> 32);
				cn.type = (uint32_t)((k >> 8) & 0xFFFFFFu);
				cn.lane = (uint32_t)(k & 0xFFu);
				clipboard.push_back(cn);
			}
		}
		if (!haveBase) return 0;
		for (ClipNote& cn : clipboard) cn.position -= base;
		return (int64_t)clipboard.size();
	}

	int64_t clipboardCount() const { return (int64_t)clipboard.size(); }
	bool clipboardHas() const { return !clipboard.empty(); }
	void clipboardClear() { clipboard.clear(); }

	// === Native removal undo snapshot (v4.5) ===
	// A delete/cut used to capture one EditNoteData per removed note on
	// the Haxe side — a select-all delete on the 2.35M chart allocated
	// 2.35M objects and the GC scanned them all. The snapshot now lives
	// here as a compact native array: capture reads the staged removal
	// ranges once (before the removal), replay re-adds them with ONE
	// addNotes commit, and the Haxe command keeps only an int id.
	//
	// UndoNote is 24 bytes (kind packed), vs ~48 B per Haxe object.
	struct UndoNote {
		int64_t id;        // the id the note held BEFORE the removal
		double position;   // seconds, ABSOLUTE (the clipboard is relative)
		double duration;   // seconds
		uint64_t kind;     // (idx:32 << 32) | (type:24 << 8) | lane:8
	};
	std::unordered_map<int32_t, std::vector<UndoNote>> removalSnapshots;
	int32_t nextRemovalSnapshotId = 1;

	// Snapshot every note in the CURRENT staged removal ranges. The
	// ranges are normalized exactly like removeNotesFromRangeArray, but
	// NOT consumed — the removal that follows clears them. Returns -1
	// when nothing is staged or the ranges are empty.
	int32_t captureRemovalSnapshot() {
		if (stagedRanges.empty()) return -1;
		std::sort(stagedRanges.begin(), stagedRanges.end(),
		    [](const StagedRange& a, const StagedRange& b) { return a.lo < b.lo; });
		std::vector<StagedRange> merged;
		for (const StagedRange& sr : stagedRanges) {
			if (!merged.empty() && sr.lo <= merged.back().hi + 1) {
				if (sr.hi > merged.back().hi) merged.back().hi = sr.hi;
			} else {
				merged.push_back(sr);
			}
		}
		std::vector<UndoNote> snap;
		{
			std::shared_lock<std::shared_mutex> lk(dataMutex);   // reader: shared
			const int64_t len = (int64_t)store.size();
			for (const StagedRange& r : merged) {
				int64_t lo = r.lo < 0 ? 0 : r.lo;
				int64_t hi = r.hi >= len ? len - 1 : r.hi;
				for (int64_t i = lo; i <= hi; ++i) {
					double p = 0.0, d = 0.0;
					uint64_t k = 0;
					if (!store.getNoteFields(i, p, d, k)) continue;
					UndoNote un;
					un.id = i;
					un.position = p;
					un.duration = d;
					un.kind = k;
					snap.push_back(un);
				}
			}
		}
		if (snap.empty()) return -1;
		const int32_t id = nextRemovalSnapshotId++;
		removalSnapshots[id] = std::move(snap);
		return id;
	}

	void dropRemovalSnapshot(int32_t id) {
		removalSnapshots.erase(id);
	}

	// Re-adds a captured snapshot at the EXACT ids the notes were removed
	// from, ascending. Every surviving note keeps its id, so the id ranges
	// older history entries recorded stay valid. The old position-insert
	// form appended the restored notes AFTER the ties at their position,
	// which shifted ids and made later undo/redo touch the wrong notes.
	// Fills the added-range block. Returns the number re-added.
	int64_t replayRemovalSnapshot(int32_t id) {
		auto it = removalSnapshots.find(id);
		if (it == removalSnapshots.end() || it->second.empty()) return 0;
		const std::vector<UndoNote>& snap = it->second;
		addedRangeCount = 0;
		addedRanges.clear();
		std::unique_lock<std::shared_mutex> lk(dataMutex);   // writer: exclusive
		int64_t reAdded = 0;
		for (const UndoNote& un : snap) {
			const ChartNote cn = packNote(un.position, un.duration,
				(uint32_t)(un.kind >> 32), (uint32_t)((un.kind >> 8) & 0xFFFFFFu),
				(uint32_t)(un.kind & 0xFFu));
			const int64_t at = store.insertAtId(un.id, cn);
			pushAddedRange(at, at);
			++reAdded;
		}
		if (reAdded > 0) dirty = true;
		return reAdded;
	}

	// Pastes the native clipboard at `anchorPos` (seconds), wrapping the
	// copied index/lane offsets around `mania`/`strumlineCount` from the
	// anchor slot. Occupied slots are skipped exactly like the old Haxe
	// paste. Returns the number of notes added; the added-range block
	// holds their final ids.
	int64_t clipboardPaste(double anchorPos, int32_t originIndex, int32_t originLane,
	    int32_t mania, int32_t strumlineCount) {
		if (clipboard.empty()) return 0;
		if (mania < 1) mania = 1;
		if (strumlineCount < 1) strumlineCount = 1;
		const ClipNote& anchor = clipboard[0];
		auto wrapMod = [](int64_t v, int64_t m) -> int64_t {
			const int64_t r = v % m;
			return r < 0 ? r + m : r;
		};
		std::vector<StagedNote> toAdd;
		toAdd.reserve(clipboard.size());
		{
			std::shared_lock<std::shared_mutex> lk(dataMutex);   // reader: shared
			const int64_t len = (int64_t)store.size();
			for (const ClipNote& cn : clipboard) {
				const double abs = anchorPos + cn.position;
				const uint32_t landIndex = (uint32_t)wrapMod((int64_t)originIndex + ((int64_t)cn.index - (int64_t)anchor.index), mania);
				const uint32_t landLane = (uint32_t)wrapMod((int64_t)originLane + ((int64_t)cn.lane - (int64_t)anchor.lane), strumlineCount);
				if (findNoteAtLocked(landIndex, landLane, abs, len) >= 0) continue;
				StagedNote sn;
				sn.position = abs;
				sn.duration = cn.duration;
				sn.index = landIndex;
				sn.type = cn.type;
				sn.lane = landLane;
				toAdd.push_back(sn);
			}
		}
		if (toAdd.empty()) return 0;
		stagedNotes = std::move(toAdd);
		return addNotes();
	}

	// Exact (index, lane, position) lookup. `strumlineCount` clamps each
	// stored lane the same way the Haxe side does (stale 6-bit lanes).
	int64_t findNoteAt(int32_t index, int32_t lane, double position, int32_t strumlineCount) {
		std::shared_lock<std::shared_mutex> lk(dataMutex);   // reader: shared
		return findNoteAtLocked((uint32_t)index, (uint32_t)lane, position,
		    (int64_t)store.size(), strumlineCount);
	}

	// Exact (index, lane, position) lookup with the RAW stored lane — the
	// paste occupancy test (the landing lane is already wrapped).
	int64_t findNoteAtSlot(int32_t index, int32_t lane, double position) {
		std::shared_lock<std::shared_mutex> lk(dataMutex);   // reader: shared
		return findNoteAtLocked((uint32_t)index, (uint32_t)lane, position,
		    (int64_t)store.size(), 0);
	}

	// Nearest note of (index, lane) inside [position - tolerance, position + tolerance].
	int64_t findNoteNear(int32_t index, int32_t lane, double position, double tolerance, int32_t strumlineCount) {
		std::shared_lock<std::shared_mutex> lk(dataMutex);   // reader: shared
		const int64_t len = (int64_t)store.size();
		if (len <= 0) return -1;
		const double loPos = position - tolerance;
		const double hiPos = position + tolerance;
		// Segment-directed lower bound: one segment decode at most, not
		// one per binary-search probe (the hover stall on dense charts).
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

	// Every note of (index, lane) inside the tolerance window, ascending —
	// fills the persistent range block (read back with getRangeNoteAt).
	int64_t findNotesNear(int32_t index, int32_t lane, double position, double tolerance, int32_t strumlineCount) {
		rangeBlockLength = 0;
		std::shared_lock<std::shared_mutex> lk(dataMutex);   // reader: shared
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

	// === Position bound queries (segment directed) ===
	// First id whose note position is >= / > `position` (seconds).
	// One segment decode at most instead of one per binary-search probe.
	int64_t lowerBoundPos(double position) {
		std::shared_lock<std::shared_mutex> lk(dataMutex);   // reader: shared
		return store.lowerBoundPos(position);
	}

	int64_t upperBoundPos(double position) {
		std::shared_lock<std::shared_mutex> lk(dataMutex);   // reader: shared
		return store.upperBoundPos(position);
	}

	// ================================================================
	// Native chart-editor note tool: selection ranges, undo/redo history
	// and every recorded note-tool command (add, remove, replace, copy,
	// cut, paste, mirror, shift, delete, undo, redo). Haxe keeps only UI
	// state; the edit state machine lives here.
	// ================================================================
	struct EdRange { int64_t lo = 0; int64_t hi = 0; };
	struct EdNote {
		double pos = 0.0;   // seconds
		double dur = 0.0;   // seconds
		int64_t idx = 0;    // stored 32-bit column (unsigned bits)
		int64_t type = 0;   // stored 24-bit type
		int64_t lane = 0;   // stored 8-bit strumline
		bool operator==(const EdNote& o) const {
			return pos == o.pos && dur == o.dur && idx == o.idx && type == o.type && lane == o.lane;
		}
	};
	struct EdCmd {
		int kind = 0; // 0 add, 1 remove, 2 replace, 3 mirror, 4 shift, 5 paste
		std::vector<EdNote> befores;
		std::vector<EdNote> afters;
		std::vector<EdRange> addedRanges;
		int32_t snapshotId = -1;
		std::vector<int64_t> ids;
	};

	std::vector<EdRange> edSelection;
	std::vector<EdCmd> edUndoStack;
	std::vector<EdCmd> edRedoStack;
	std::vector<EdRange> edStageRanges;
	int32_t edLastRemoveSnapshotId = -1;
	static constexpr size_t kEdUndoLimit = 256;

	static int edLowerBoundRange(const std::vector<EdRange>& arr, int64_t v) {
		size_t lo = 0, hi = arr.size();
		while (lo < hi) {
			const size_t mid = lo + (hi - lo) / 2;
			if (arr[mid].lo <= v) lo = mid + 1; else hi = mid;
		}
		return (int)lo;
	}

	// Field-keyed note lookup (the replace undo/redo path): first note with
	// exactly these fields, using the native position-sorted store.
	int64_t edFindNoteByFields(double position, double duration, int32_t index, int32_t type, int32_t lane) {
		EdNote d;
		d.pos = position;
		d.dur = duration;
		d.idx = (int64_t)(uint32_t)index;
		d.type = (int64_t)(uint32_t)type & 0xFFFFFF;
		d.lane = (int64_t)(uint32_t)lane & 0xFF;
		return edFindNoteByData(d);
	}

	int64_t edSelectionSize() const {
		int64_t n = 0;
		for (const EdRange& r : edSelection) n += r.hi - r.lo + 1;
		return n;
	}
	bool edIsSelected(int64_t id) const {
		const int i = edLowerBoundRange(edSelection, id);
		return i > 0 && edSelection[(size_t)(i - 1)].hi >= id;
	}
	bool edHasSelection() const { return !edSelection.empty(); }

	// In-place coalesce: drops empty spans and merges touching/overlapping
	// ones while keeping the vector's capacity (no allocation per remap).
	void edCoalesce() {
		size_t w = 0;
		for (size_t r = 0; r < edSelection.size(); ++r) {
			const EdRange cur = edSelection[r];
			if (cur.lo > cur.hi) continue;
			if (w > 0 && edSelection[w - 1].hi + 1 >= cur.lo) {
				if (cur.hi > edSelection[w - 1].hi) edSelection[w - 1].hi = cur.hi;
			} else {
				if (w != r) edSelection[w] = cur;
				++w;
			}
		}
		edSelection.resize(w);
	}

	void edInsertId(int64_t id) {
		const int i = edLowerBoundRange(edSelection, id);
		const bool mergedBefore = i > 0 && edSelection[(size_t)(i - 1)].hi + 1 >= id;
		const bool mergedAfter = i < (int)edSelection.size() && edSelection[(size_t)i].lo <= id + 1;
		if (mergedBefore && mergedAfter) {
			edSelection[(size_t)(i - 1)].hi = edSelection[(size_t)i].hi;
			edSelection.erase(edSelection.begin() + (i));
		} else if (mergedBefore) {
			edSelection[(size_t)(i - 1)].hi = id;
		} else if (mergedAfter) {
			edSelection[(size_t)i].lo = id;
		} else {
			EdRange r; r.lo = id; r.hi = id;
			edSelection.insert(edSelection.begin() + i, r);
		}
	}

	bool edToggleSelected(int64_t id) {
		if (id < 0 || id >= (int64_t)store.size()) return false;
		const int i = edLowerBoundRange(edSelection, id);
		if (i > 0 && edSelection[(size_t)(i - 1)].hi >= id) {
			EdRange& r = edSelection[(size_t)(i - 1)];
			if (r.lo == id && r.hi == id) {
				edSelection.erase(edSelection.begin() + (i - 1));
			} else if (r.lo == id) {
				r.lo = id + 1;
			} else if (r.hi == id) {
				r.hi = id - 1;
			} else {
				// Split into [lo..id-1] and [id+1..hi]. The insert may reallocate,
				// so re-index the vector after it instead of using the reference.
				const int64_t oldHi = r.hi;
				edSelection[(size_t)(i - 1)].hi = id - 1;
				EdRange tail; tail.lo = id + 1; tail.hi = oldHi;
				edSelection.insert(edSelection.begin() + i, tail);
			}
			return false;
		}
		edInsertId(id);
		return true;
	}

	void edClearSelection() { edSelection.clear(); }

	void edSelectAll() {
		const int64_t len = (int64_t)store.size();
		if (len <= 0) { edSelection.clear(); return; }
		edSelection.clear();
		EdRange r; r.lo = 0; r.hi = len - 1;
		edSelection.push_back(r);
	}

	void edStageSelectionRange(int64_t lo, int64_t hi) {
		if (lo > hi) return;
		EdRange r; r.lo = lo; r.hi = hi;
		edStageRanges.push_back(r);
	}

	void edClearSelectionStage() { edStageRanges.clear(); }

	// Normalizes staged ranges: sorted, merged-touching, clamped to the store.
	std::vector<EdRange> edNormalizedStage() const {
		std::vector<EdRange> in = edStageRanges;
		std::sort(in.begin(), in.end(), [](const EdRange& a, const EdRange& b) {
			if (a.lo != b.lo) return a.lo < b.lo;
			return a.hi < b.hi;
		});
		const int64_t len = (int64_t)store.size();
		std::vector<EdRange> out;
		for (const EdRange& s : in) {
			int64_t lo = s.lo < 0 ? 0 : s.lo;
			int64_t hi = s.hi >= len ? len - 1 : s.hi;
			if (lo > hi) continue;
			if (!out.empty() && out.back().hi + 1 >= lo) {
				if (hi > out.back().hi) out.back().hi = hi;
			} else {
				EdRange r; r.lo = lo; r.hi = hi;
				out.push_back(r);
			}
		}
		return out;
	}

	// Replaces the selection with exactly the staged ranges (clamped/merged).
	void edSelectStaged() {
		edSelection = edNormalizedStage();
		edStageRanges.clear();
	}

	// Adds the staged ranges to the selection (union of normalized spans).
	void edAddStagedToSelection() {
		std::vector<EdRange> incoming = edNormalizedStage();
		edStageRanges.clear();
		if (incoming.empty()) return;
		std::sort(edSelection.begin(), edSelection.end(), [](const EdRange& a, const EdRange& b) { return a.lo < b.lo; });
		std::vector<EdRange> uni;
		size_t a = 0, b = 0;
		while (a < edSelection.size() || b < incoming.size()) {
			EdRange r;
			if (b >= incoming.size() || (a < edSelection.size() && edSelection[a].lo <= incoming[b].lo)) {
				r = edSelection[a++];
			} else {
				r = incoming[b++];
			}
			if (!uni.empty() && uni.back().hi + 1 >= r.lo) {
				if (r.hi > uni.back().hi) uni.back().hi = r.hi;
			} else {
				uni.push_back(r);
			}
		}
		edSelection = std::move(uni);
	}

	void edSelectRanges(const std::vector<EdRange>& ranges) {
		const int64_t len = (int64_t)store.size();
		std::vector<EdRange> out;
		for (const EdRange& r : ranges) {
			int64_t lo = r.lo < 0 ? 0 : r.lo;
			int64_t hi = r.hi >= len ? len - 1 : r.hi;
			if (lo > hi) continue;
			if (!out.empty() && out.back().hi + 1 >= lo) {
				if (hi > out.back().hi) out.back().hi = hi;
			} else {
				EdRange n; n.lo = lo; n.hi = hi;
				out.push_back(n);
			}
		}
		edSelection = std::move(out);
	}

	int32_t edSelectionRangeCount() const { return (int32_t)edSelection.size(); }
	int64_t edSelectionRangeLo(int32_t at) const {
		if (at < 0 || at >= (int32_t)edSelection.size()) return -1;
		return edSelection[(size_t)at].lo;
	}
	int64_t edSelectionRangeHi(int32_t at) const {
		if (at < 0 || at >= (int32_t)edSelection.size()) return -1;
		return edSelection[(size_t)at].hi;
	}

	// Selection remap for an insert: every selected endpoint at or after the
	// insert point moves up. (lo <= hi, so both endpoints test the same way.)
	void edRemapForInsert(int64_t at) {
		if (edSelection.empty()) return;
		for (EdRange& r : edSelection) {
			if (r.lo >= at) r.lo += 1;
			if (r.hi >= at) r.hi += 1;
		}
		edCoalesce();
	}

	void edRemapForInsertSpan(const std::vector<EdRange>& ranges) {
		if (edSelection.empty() || ranges.empty()) return;
		std::vector<EdRange> sorted = ranges;
		std::sort(sorted.begin(), sorted.end(), [](const EdRange& a, const EdRange& b) {
			if (a.lo != b.lo) return a.lo < b.lo;
			return a.hi < b.hi;
		});
		for (const EdRange& r : sorted) {
			const int64_t at = r.lo;
			const int64_t count = r.hi - r.lo + 1;
			for (EdRange& s : edSelection) {
				if (s.lo >= at) s.lo += count;
				if (s.hi >= at) s.hi += count;
			}
		}
		edCoalesce();
	}

	void edRemapForRemove(int64_t at) {
		if (edSelection.empty()) return;
		for (EdRange& r : edSelection) {
			if (r.hi < at) continue;
			if (r.lo > at) r.lo -= 1;
			r.hi -= 1;
		}
		edCoalesce();
	}

	// Selection remap for removing [lo..hi]: ids below stay, ids above shift
	// down by count, and a selected range that straddles the removed span
	// keeps BOTH surviving sides as one range [.. lo-1] + [lo .. hi-count]
	// = [lo' .. hi-count]. A range wholly inside the removed span disappears.
	void edRemapForRemoveSpan(int64_t lo, int64_t hi) {
		if (edSelection.empty() || lo > hi) return;
		const int64_t count = hi - lo + 1;
		for (EdRange& r : edSelection) {
			if (r.hi < lo) continue;
			if (r.lo > hi) { r.lo -= count; r.hi -= count; continue; }
			if (r.lo >= lo && r.hi <= hi) { r.lo = 1; r.hi = 0; continue; }
			if (r.lo >= lo) r.lo = lo;
			r.hi = r.hi > hi ? r.hi - count : lo - 1;
		}
		edCoalesce();
	}

	// ---- note field helpers ----
	bool edReadNote(int64_t id, EdNote& out) {
		double p = 0.0, d = 0.0;
		uint64_t k = 0;
		if (!getNoteFields(id, p, d, k)) return false;
		out.pos = p;
		out.dur = d;
		out.idx = (int64_t)(k >> 32);
		out.type = (int64_t)((k >> 8) & 0xFFFFFFu);
		out.lane = (int64_t)(k & 0xFFu);
		return true;
	}

	bool edNoteMatches(int64_t id, const EdNote& d) {
		EdNote n;
		if (id < 0 || id >= (int64_t)store.size()) return false;
		if (!edReadNote(id, n)) return false;
		return n == d;
	}

	std::vector<EdRange> edReadAddedRanges() const {
		std::vector<EdRange> out;
		for (int32_t k = 0; k < addedRangeCount; ++k) {
			const int64_t lo = addedRanges[(size_t)(2 * k)];
			const int64_t hi = addedRanges[(size_t)(2 * k + 1)];
			if (lo >= 0 && hi >= lo) {
				EdRange r; r.lo = lo; r.hi = hi;
				out.push_back(r);
			}
		}
		return out;
	}

	// ---- history ----
	void edDropCmd(EdCmd& cmd) {
		if (cmd.snapshotId >= 0) {
			dropRemovalSnapshot(cmd.snapshotId);
			cmd.snapshotId = -1;
		}
	}

	void edClearRedo() {
		for (EdCmd& cmd : edRedoStack) edDropCmd(cmd);
		edRedoStack.clear();
	}

	void edPushCmd(EdCmd&& cmd) {
		edUndoStack.push_back(std::move(cmd));
		if (edUndoStack.size() > kEdUndoLimit) {
			EdCmd dropped = std::move(edUndoStack.front());
			edUndoStack.erase(edUndoStack.begin());
			edDropCmd(dropped);
		}
		edClearRedo();
	}

	bool edCanUndo() const { return !edUndoStack.empty(); }
	bool edCanRedo() const { return !edRedoStack.empty(); }

	// ---- bulk primitives (selection remap included) ----
	std::vector<EdRange> edBulkAdd(const std::vector<EdNote>& datas) {
		std::vector<EdRange> out;
		if (datas.empty()) return out;
		clearStaged();
		for (const EdNote& d : datas)
			stageNote(d.pos, d.dur, (uint32_t)d.idx, (uint32_t)d.type, (uint32_t)d.lane);
		if (addNotes() <= 0) return out;
		return edReadAddedRanges();
	}

	int64_t edBulkRemoveRanges(const std::vector<EdRange>& ranges, bool captureUndo) {
		if (ranges.empty()) return 0;
		const int64_t len = (int64_t)store.size();
		std::vector<EdRange> spans;
		for (const EdRange& r : ranges) {
			const int64_t lo = r.lo < 0 ? 0 : r.lo;
			const int64_t hi = r.hi >= len ? len - 1 : r.hi;
			if (lo <= hi) {
				EdRange s; s.lo = lo; s.hi = hi;
				spans.push_back(s);
			}
		}
		if (spans.empty()) return 0;
		clearStaged();
		for (const EdRange& r : spans) stageRemovalRange(r.lo, r.hi);
		const int32_t snapshotId = captureUndo ? captureRemovalSnapshot() : -1;
		const int64_t removed = removeNotesFromRangeArray();
		if (captureUndo) {
			if (removed > 0) {
				edLastRemoveSnapshotId = snapshotId;
			} else {
				if (snapshotId >= 0) dropRemovalSnapshot(snapshotId);
				edLastRemoveSnapshotId = -1;
			}
		}
		std::sort(spans.begin(), spans.end(), [](const EdRange& a, const EdRange& b) {
			if (a.lo != b.lo) return a.lo > b.lo;
			return a.hi > b.hi;
		});
		for (const EdRange& r : spans) edRemapForRemoveSpan(r.lo, r.hi);
		return removed;
	}

	int64_t edSilentAdd(const EdNote& d) {
		const int64_t id = addNote(d.pos, d.dur, (uint32_t)d.idx, (uint32_t)d.type, (uint32_t)d.lane);
		if (id >= 0) edRemapForInsert(id);
		return id;
	}

	int64_t edSilentInsertAt(int64_t id, const EdNote& d) {
		const int64_t got = insertNoteAtId(id, d.pos, d.dur, (uint32_t)d.idx, (uint32_t)d.type, (uint32_t)d.lane);
		if (got >= 0) edRemapForInsert(got);
		return got;
	}

	void edSilentRemove(int64_t id) {
		if (id < 0 || id >= (int64_t)store.size()) return;
		removeNote(id);
		edRemapForRemove(id);
	}

	// Unrecorded replace at one id: replaces in place through the store's
	// position-sorted replace (same id when the position is unchanged, the
	// sorted slot otherwise) and remaps the selection with the move. Used by
	// edReplace and by the kind-2 undo/redo replay so the store order stays
	// exact either way.
	int64_t edSilentReplace(int64_t oldId, const EdNote& d) {
		const bool wasSelected = edIsSelected(oldId);
		const int64_t newId = replaceNoteAtId(oldId, d.pos, d.dur,
			(uint32_t)d.idx, (uint32_t)d.type, (uint32_t)d.lane);
		if (newId < 0) return -1;
		if (newId != oldId) {
			edRemapForRemove(oldId);
			edRemapForInsert(newId);
			if (wasSelected && !edIsSelected(newId)) edInsertId(newId);
		} else if (wasSelected && !edIsSelected(newId)) {
			edInsertId(newId);
		}
		return newId;
	}

	int64_t edMirrorCommit(const std::vector<EdRange>& ranges, uint32_t indexLo, uint32_t indexHi) {
		if (ranges.empty()) return 0;
		clearStaged();
		for (const EdRange& r : ranges) stageMirrorRange(r.lo, r.hi);
		return mirrorNotes((int32_t)indexLo, (int32_t)indexHi);
	}

	int64_t edShiftCommit(const std::vector<EdRange>& ranges, int32_t dIndex, int32_t dLane,
			int32_t mania, int32_t strumlineCount) {
		if (ranges.empty()) return 0;
		clearStaged();
		for (const EdRange& r : ranges) stageShiftRange(r.lo, r.hi);
		return shiftNotes(dIndex, dLane, mania, strumlineCount);
	}

	int64_t edFindNoteByData(const EdNote& d) {
		const int64_t len = (int64_t)store.size();
		if (len <= 0) return -1;
		int64_t i = store.lowerBoundPos(d.pos);
		for (; i < len; ++i) {
			EdNote n;
			if (!edReadNote(i, n)) break;
			if (n.pos != d.pos) break;
			if (n == d) return i;
		}
		return -1;
	}

	// ---- recorded editor commands ----
	int64_t edAdd(double position, double duration, int32_t index, int32_t type, int32_t lane) {
		EdNote d;
		d.pos = position; d.dur = duration;
		d.idx = (int64_t)(uint32_t)index; d.type = (int64_t)(uint32_t)type & 0xFFFFFF; d.lane = (int64_t)(uint32_t)lane & 0xFF;
		std::vector<EdNote> one; one.push_back(d);
		const std::vector<EdRange> ranges = edBulkAdd(one);
		if (ranges.empty()) return -1;
		edRemapForInsertSpan(ranges);
		EdCmd cmd;
		cmd.kind = 0;
		EdNote after;
		if (edReadNote(ranges[0].lo, after)) cmd.afters.push_back(after);
		cmd.addedRanges = ranges;
		cmd.ids.push_back(ranges[0].lo);
		edPushCmd(std::move(cmd));
		return ranges[0].lo;
	}

	bool edRemove(int64_t id) {
		if (id < 0 || id >= (int64_t)store.size()) return false;
		EdNote data;
		if (!edReadNote(id, data)) return false;
		EdRange r; r.lo = id; r.hi = id;
		std::vector<EdRange> one; one.push_back(r);
		edBulkRemoveRanges(one, false);
		EdCmd cmd;
		cmd.kind = 1;
		cmd.befores.push_back(data);
		cmd.ids.push_back(id);
		edPushCmd(std::move(cmd));
		return true;
	}

	int64_t edRemoveIds(const std::vector<int64_t>& ids) {
		const int64_t len = (int64_t)store.size();
		std::vector<int64_t> valid;
		for (int64_t id : ids) {
			if (id < 0 || id >= len) continue;
			valid.push_back(id);
		}
		if (valid.empty()) return 0;
		std::sort(valid.begin(), valid.end());
		valid.erase(std::unique(valid.begin(), valid.end()), valid.end());
		std::vector<EdRange> spans;
		size_t i = 0;
		while (i < valid.size()) {
			size_t j = i + 1;
			while (j < valid.size() && valid[j] == valid[j - 1] + 1) ++j;
			EdRange r; r.lo = valid[i]; r.hi = valid[j - 1];
			spans.push_back(r);
			i = j;
		}
		const int64_t removed = edBulkRemoveRanges(spans, true);
		if (removed > 0) {
			EdCmd cmd;
			cmd.kind = 1;
			cmd.snapshotId = edLastRemoveSnapshotId;
			edPushCmd(std::move(cmd));
		}
		return removed;
	}

	int64_t edReplace(int64_t oldId, double position, double duration, int32_t index, int32_t type, int32_t lane) {
		if (oldId < 0 || oldId >= (int64_t)store.size()) return -1;
		EdNote before;
		if (!edReadNote(oldId, before)) return -1;
		EdNote wanted;
		wanted.pos = position;
		wanted.dur = duration;
		wanted.idx = (int64_t)(uint32_t)index;
		wanted.type = (int64_t)(uint32_t)type & 0xFFFFFF;
		wanted.lane = (int64_t)(uint32_t)lane & 0xFF;
		const int64_t newId = edSilentReplace(oldId, wanted);
		if (newId < 0) return -1;
		EdNote after;
		if (!edReadNote(newId, after)) return -1;
		EdCmd cmd;
		cmd.kind = 2;
		cmd.befores.push_back(before);
		cmd.afters.push_back(after);
		cmd.ids.push_back(oldId);   // ids[0] = id before the replace
		cmd.ids.push_back(newId);   // ids[1] = id after the replace
		edPushCmd(std::move(cmd));
		return newId;
	}

	// Clipboard copy is not a chart edit: it never touches the undo history
	// and never clears the redo stack.
	bool edCopy() {
		if (edSelection.empty()) return false;
		clearStaged();
		for (const EdRange& r : edSelection) stageClipboardRange(r.lo, r.hi);
		return clipboardCopy() > 0;
	}

	bool edDeleteSelection() {
		if (edSelection.empty()) return false;
		const int64_t removed = edBulkRemoveRanges(edSelection, true);
		if (removed <= 0) return false;
		EdCmd cmd;
		cmd.kind = 1;
		cmd.snapshotId = edLastRemoveSnapshotId;
		edPushCmd(std::move(cmd));
		return true;
	}

	bool edCut() {
		if (edSelection.empty()) return false;
		if (!edCopy()) return false;
		return edDeleteSelection();
	}

	bool edPaste(double anchorPos, int32_t originIndex, int32_t originLane, int32_t mania, int32_t strumlineCount) {
		if (!clipboardHas()) return false;
		if (clipboardPaste(anchorPos, originIndex, originLane, mania, strumlineCount) <= 0) return false;
		const std::vector<EdRange> ranges = edReadAddedRanges();
		if (ranges.empty()) return false;
		// Capture the notes that actually landed so redo replays THIS paste
		// and never re-reads the live clipboard (a copy made after the paste
		// must not change what redo inserts).
		std::vector<EdNote> placed;
		for (const EdRange& r : ranges) {
			for (int64_t id = r.lo; id <= r.hi; ++id) {
				EdNote e;
				if (edReadNote(id, e)) placed.push_back(e);
			}
		}
		if (placed.empty()) return false;
		edRemapForInsertSpan(ranges);
		EdCmd cmd;
		cmd.kind = 5;
		cmd.afters = std::move(placed);
		cmd.addedRanges = ranges;
		edPushCmd(std::move(cmd));
		edSelectRanges(ranges);
		return true;
	}

	bool edMirrorSelection() {
		if (edSelection.empty()) return false;
		// Mirror axis = the min/max 32-bit column over the SELECTED notes.
		// Scans the selected id ranges through the store's contiguous range
		// walk (no per-note binary search; full 32-bit column values).
		uint32_t indexLo = 0xFFFFFFFFu, indexHi = 0u;
		int64_t seen = 0;
		const int64_t len = (int64_t)store.size();
		{
			std::shared_lock<std::shared_mutex> lk(dataMutex);
			for (const EdRange& r : edSelection) {
				const int64_t lo = r.lo < 0 ? 0 : r.lo;
				const int64_t hi = r.hi >= len ? len - 1 : r.hi;
				if (lo > hi) continue;
				uint32_t mn = 0xFFFFFFFFu, mx = 0u;
				const int64_t hit = store.indexBoundsRange(lo, hi, mn, mx);
				if (hit <= 0) continue;
				seen += hit;
				if (mn < indexLo) indexLo = mn;
				if (mx > indexHi) indexHi = mx;
			}
		}
		if (seen <= 0 || indexLo > indexHi) return false;
		const int64_t flipped = edMirrorCommit(edSelection, indexLo, indexHi);
		if (flipped <= 0) return false;
		EdCmd cmd;
		cmd.kind = 3;
		EdNote axis;
		axis.idx = (int64_t)indexLo;
		axis.lane = (int64_t)indexHi;
		cmd.befores.push_back(axis);
		cmd.addedRanges = edSelection;
		edPushCmd(std::move(cmd));
		return true;
	}

	bool edShiftSelection(int32_t dIndex, int32_t dLane, int32_t mania, int32_t strumlineCount) {
		if (edSelection.empty()) return false;
		if (dIndex == 0 && dLane == 0) return false;
		if (mania < 1) mania = 1;
		if (strumlineCount < 1) strumlineCount = 1;
		if (strumlineCount > 256) strumlineCount = 256; // 8-bit lane field
		// Record the deltas canonicalized into [0, range) so the stored
		// command can never hold a delta whose negation overflows (INT32_MIN)
		// and undo/redo replay the exact same modular move (undo = +inverse).
		const uint32_t normIndex = (uint32_t)((((int64_t)dIndex % mania) + mania) % mania);
		const uint32_t normLane = (uint32_t)((((int64_t)dLane % strumlineCount) + strumlineCount) % strumlineCount);
		// A delta that lands on the same index and lane changes nothing:
		// report it as a no-op and push no history entry.
		if (normIndex == 0u && normLane == 0u) return false;
		const int64_t shifted = edShiftCommit(edSelection, (int32_t)normIndex, (int32_t)normLane, mania, strumlineCount);
		if (shifted <= 0) return false;
		EdCmd cmd;
		cmd.kind = 4;
		EdNote d;
		d.dur = (double)normIndex;
		d.idx = (int64_t)normLane;
		d.type = (int64_t)mania;
		d.lane = (int64_t)strumlineCount;
		cmd.befores.push_back(d);
		cmd.addedRanges = edSelection;
		edPushCmd(std::move(cmd));
		return true;
	}

	bool edUndo() {
		if (edUndoStack.empty()) return false;
		EdCmd cmd = std::move(edUndoStack.back());
		edUndoStack.pop_back();
		switch (cmd.kind) {
			case 0: {
				if (cmd.addedRanges.empty() || edBulkRemoveRanges(cmd.addedRanges, false) <= 0) {
					edUndoStack.push_back(std::move(cmd));
					return false;
				}
				cmd.addedRanges.clear();
				break;
			}
			case 1: {
				std::vector<EdRange> ranges;
				if (cmd.snapshotId >= 0) {
					if (replayRemovalSnapshot(cmd.snapshotId) <= 0) {
						edUndoStack.push_back(std::move(cmd));
						return false;
					}
					ranges = edReadAddedRanges();
				} else if (!cmd.ids.empty()) {
					const int64_t backId = edSilentInsertAt(cmd.ids[0], cmd.befores[0]);
					if (backId < 0) {
						edUndoStack.push_back(std::move(cmd));
						return false;
					}
					EdRange r; r.lo = backId; r.hi = backId;
					ranges.push_back(r);
				} else {
					ranges = edBulkAdd(cmd.befores);
					if (ranges.empty()) {
						edUndoStack.push_back(std::move(cmd));
						return false;
					}
				}
				cmd.addedRanges = ranges;
				edRemapForInsertSpan(ranges);
				edSelectRanges(ranges);
				break;
			}
			case 2: {
				if (cmd.ids.size() < 2 || cmd.befores.empty() || cmd.afters.empty()) {
					edUndoStack.push_back(std::move(cmd));
					return false;
				}
				const int64_t curId = cmd.ids[1];
				if (!edNoteMatches(curId, cmd.afters[0])) {
					edUndoStack.push_back(std::move(cmd));
					return false;
				}
				// Replace in place through the position-sorted store, so a
				// position-changing replace undoes back to its sorted slot.
				const int64_t prevId = edSilentReplace(curId, cmd.befores[0]);
				if (prevId < 0) {
					edUndoStack.push_back(std::move(cmd));
					return false;
				}
				cmd.ids[0] = prevId;
				break;
			}
			case 3: {
				if (cmd.addedRanges.empty() || cmd.befores.empty()) {
					edUndoStack.push_back(std::move(cmd));
					return false;
				}
				const EdNote& axis = cmd.befores[0];
				if (edMirrorCommit(cmd.addedRanges, (uint32_t)axis.idx, (uint32_t)axis.lane) <= 0) {
					edUndoStack.push_back(std::move(cmd));
					return false;
				}
				break;
			}
			case 4: {
				if (cmd.addedRanges.empty() || cmd.befores.empty()) {
					edUndoStack.push_back(std::move(cmd));
					return false;
				}
				const EdNote& d = cmd.befores[0];
				const uint32_t m = (uint32_t)d.type == 0u ? 1u : (uint32_t)d.type;
				const uint32_t s = (uint32_t)d.lane == 0u ? 1u : (uint32_t)d.lane;
				const uint32_t di = (uint32_t)d.dur % m;
				const uint32_t dl = (uint32_t)d.idx % s;
				const uint32_t invIndex = di == 0u ? 0u : m - di;
				const uint32_t invLane = dl == 0u ? 0u : s - dl;
				if (edShiftCommit(cmd.addedRanges, (int32_t)invIndex, (int32_t)invLane,
						(int32_t)m, (int32_t)s) <= 0) {
					edUndoStack.push_back(std::move(cmd));
					return false;
				}
				break;
			}
			case 5: {
				if (cmd.addedRanges.empty() || edBulkRemoveRanges(cmd.addedRanges, false) <= 0) {
					edUndoStack.push_back(std::move(cmd));
					return false;
				}
				cmd.addedRanges.clear();
				break;
			}
			default: {
				edUndoStack.push_back(std::move(cmd));
				return false;
			}
		}
		edRedoStack.push_back(std::move(cmd));
		return true;
	}

	bool edRedo() {
		if (edRedoStack.empty()) return false;
		EdCmd cmd = std::move(edRedoStack.back());
		edRedoStack.pop_back();
		switch (cmd.kind) {
			case 0: {
				const int64_t id0 = !cmd.ids.empty()
					? edSilentInsertAt(cmd.ids[0], cmd.afters[0])
					: edSilentAdd(cmd.afters[0]);
				if (id0 < 0) {
					edRedoStack.push_back(std::move(cmd));
					return false;
				}
				EdRange r; r.lo = id0; r.hi = id0;
				std::vector<EdRange> ranges0; ranges0.push_back(r);
				cmd.addedRanges = ranges0;
				edSelectRanges(ranges0);
				break;
			}
			case 1: {
				if (cmd.addedRanges.empty() || edBulkRemoveRanges(cmd.addedRanges, false) <= 0) {
					edRedoStack.push_back(std::move(cmd));
					return false;
				}
				cmd.addedRanges.clear();
				break;
			}
			case 2: {
				if (cmd.ids.size() < 2 || cmd.befores.empty() || cmd.afters.empty()) {
					edRedoStack.push_back(std::move(cmd));
					return false;
				}
				const int64_t curId = cmd.ids[0];
				if (!edNoteMatches(curId, cmd.befores[0])) {
					edRedoStack.push_back(std::move(cmd));
					return false;
				}
				const int64_t nextId = edSilentReplace(curId, cmd.afters[0]);
				if (nextId < 0) {
					edRedoStack.push_back(std::move(cmd));
					return false;
				}
				cmd.ids[1] = nextId;
				break;
			}
			case 3: {
				if (cmd.addedRanges.empty() || cmd.befores.empty()) {
					edRedoStack.push_back(std::move(cmd));
					return false;
				}
				const EdNote& axis = cmd.befores[0];
				if (edMirrorCommit(cmd.addedRanges, (uint32_t)axis.idx, (uint32_t)axis.lane) <= 0) {
					edRedoStack.push_back(std::move(cmd));
					return false;
				}
				break;
			}
			case 4: {
				if (cmd.addedRanges.empty() || cmd.befores.empty()) {
					edRedoStack.push_back(std::move(cmd));
					return false;
				}
				const EdNote& d = cmd.befores[0];
				const uint32_t m = (uint32_t)d.type == 0u ? 1u : (uint32_t)d.type;
				const uint32_t s = (uint32_t)d.lane == 0u ? 1u : (uint32_t)d.lane;
				const uint32_t di = (uint32_t)d.dur % m;
				const uint32_t dl = (uint32_t)d.idx % s;
				if (edShiftCommit(cmd.addedRanges, (int32_t)di, (int32_t)dl,
						(int32_t)m, (int32_t)s) <= 0) {
					edRedoStack.push_back(std::move(cmd));
					return false;
				}
				break;
			}
			case 5: {
				// Re-insert the notes recorded at paste time: self-contained,
				// independent of the live clipboard and its occupied-slot scan.
				if (cmd.afters.empty()) {
					edRedoStack.push_back(std::move(cmd));
					return false;
				}
				const std::vector<EdRange> ranges5 = edBulkAdd(cmd.afters);
				if (ranges5.empty()) {
					edRedoStack.push_back(std::move(cmd));
					return false;
				}
				cmd.addedRanges = ranges5;
				edRemapForInsertSpan(ranges5);
				edSelectRanges(ranges5);
				break;
			}
			default: {
				edRedoStack.push_back(std::move(cmd));
				return false;
			}
		}
		edUndoStack.push_back(std::move(cmd));
		return true;
	}

	// Hold-duration note tool: clamp the ms duration, and when it changes the
	// note, replace it at the SAME id as one recorded undo entry.
	int64_t edSetHoldDurationMs(int64_t id, double durMs, double stepMs) {
		if (stepMs > 0.0) durMs = std::floor(durMs / stepMs + 0.5) * stepMs;
		if (!(durMs > 0.0)) durMs = 0.0;
		if (durMs > 16777215.0) durMs = 16777215.0;
		EdNote old;
		if (!edReadNote(id, old)) return -1;
		const double newDur = durMs / 1000.0;
		if (newDur == old.dur) return id;
		return edReplace(id, old.pos, newDur, (int32_t)(uint32_t)old.idx,
			(int32_t)(uint32_t)old.type, (int32_t)(uint32_t)old.lane);
	}

	// Retype note tool: change only the note type at the SAME id as one
	// recorded undo entry. Returns the (same) id, or -1 on a bad id.
	int64_t edRetypeHeld(int64_t id, int32_t penType) {
		EdNote old;
		if (!edReadNote(id, old)) return -1;
		if ((int32_t)(uint32_t)old.type == penType) return id;
		return edReplace(id, old.pos, old.dur, (int32_t)(uint32_t)old.idx, penType,
			(int32_t)(uint32_t)old.lane);
	}

	int32_t getAddedRangeCount() const { return addedRangeCount; }
	int64_t getAddedRangeLo(int32_t at) const {
		if (at < 0 || at >= addedRangeCount) return -1;
		return addedRanges[(size_t)(2 * at)];
	}
	int64_t getAddedRangeHi(int32_t at) const {
		if (at < 0 || at >= addedRangeCount) return -1;
		return addedRanges[(size_t)(2 * at + 1)];
	}

	bool save() {
		// v3.8.3 DEFERRED SAVE: snapshot the store to bytes under the
		// lock, hand them to the background writer, and DRAIN before
		// returning — an explicit save's contract is "the bytes are on
		// disk when true comes back" (the editor's CTRL+S plays its
		// confirmation sound on that true). The snapshot itself is the
		// cheap part; the encode+write runs on the writer thread while
		// THIS thread is free to drain without holding the store lock.
		// The automatic paths that nobody waits on (the destructor's
		// final save, LRU closes) queue and return immediately — that
		// is where the deferral pays.
		std::vector<uint8_t> bytes;
		{
			std::unique_lock<std::shared_mutex> lk(dataMutex);   // writer: exclusive
			if (filename.empty()) return false;
			if (!store.snapshotTo(bytes)) return false;
			// The snapshot covers everything up to now. An edit during the
			// drain sets dirty again and is NOT cleared on success.
			dirty = false;
			ChartSaver::queue(filename, std::move(bytes));
		}
		ChartSaver::drain();
		if (!ChartSaver::lastWriteOk()) {
			// A failed write keeps the chart dirty so the next save (or the
			// destructor) retries.
			std::unique_lock<std::shared_mutex> lk(dataMutex);   // writer: exclusive
			dirty = true;
			return false;
		}
		return true;
	}

	bool saveAs(const char* path) {
		std::vector<uint8_t> bytes;
		{
			std::unique_lock<std::shared_mutex> lk(dataMutex);   // writer: exclusive
			if (!store.snapshotTo(bytes)) return false;
			dirty = false;
			ChartSaver::queue(path, std::move(bytes));
		}
		ChartSaver::drain();
		if (!ChartSaver::lastWriteOk()) {
			std::unique_lock<std::shared_mutex> lk(dataMutex);   // writer: exclusive
			dirty = true;
			return false;
		}
		{
			std::unique_lock<std::shared_mutex> lk(dataMutex);   // writer: exclusive
			filename = path;
			loadedFromDisk = true;
		}
		return true;
	}

	void createNew(const char* path, int64_t initialCapacity = 4096) {
		(void)initialCapacity;
		std::unique_lock<std::shared_mutex> lk(dataMutex);   // writer: exclusive
		store.clear();
		filename = path;
		dirty = false;
		loadedFromDisk = true;
		std::ofstream file(path, std::ios::binary | std::ios::trunc);
	}
};

static ChartFileReader* gReader = nullptr;

void core_loadChart(const char* path) {
	ChartSaver::drain(); // same-path reload must see the newest bytes
	if (gReader) { delete gReader; gReader = nullptr; }
	gReader = new ChartFileReader();
	gReader->open(path);
}

void core_createChart(const char* path) {
	ChartSaver::drain(); // the new chart's file may have pending bytes
	if (gReader) { delete gReader; gReader = nullptr; }
	gReader = new ChartFileReader();
	gReader->createNew(path);
}

void core_destroyChart() {
	if (gReader) { delete gReader; gReader = nullptr; }
	ChartSaver::drain(); // queued edits of the destroyed chart land
}

bool core_saveChart() { if (!gReader) return false; return gReader->save(); }
void core_setEditorMode(bool enabled) { if (gReader) gReader->setEditorMode(enabled); }
void core_setApplyingNotes(bool enabled) { if (gReader) gReader->setApplyingNotes(enabled); }
double core_getNote_pos(int64_t index) { if (!gReader) return 0.0; return gReader->getNote_pos(index); }
double core_getNote_dur(int64_t index) { if (!gReader) return 0.0; return gReader->getNote_dur(index); }
uint64_t core_getNote_kind(int64_t index) { if (!gReader) return 0; return gReader->getNote_kind(index); }
bool core_getNoteFields(int64_t index, double& pos, double& dur, uint64_t& kind) {
	if (!gReader) { pos = 0.0; dur = 0.0; kind = 0; return false; }
	return gReader->getNoteFields(index, pos, dur, kind);
}
// v4.1 FFI form: one call returns the kind; pos/dur land in static
// slots the two field getters below fetch (single-threaded caller —
// the engine reads notes from the game thread).
static double gNoteScratchPos = 0.0;
static double gNoteScratchDur = 0.0;
static uint64_t gNoteScratchKind = 0;
int64_t core_getNoteFields3(int64_t index) {
	double p_ = 0.0, d_ = 0.0;
	uint64_t k_ = 0;
	if (!gReader) { gNoteScratchPos = 0.0; gNoteScratchDur = 0.0; gNoteScratchKind = 0; return 0; }
	gReader->getNoteFields(index, p_, d_, k_);
	gNoteScratchPos = p_;
	gNoteScratchDur = d_;
	gNoteScratchKind = k_;
	return (int64_t)k_;
}
double core_getNoteFieldsPos() { return gNoteScratchPos; }
double core_getNoteFieldsDur() { return gNoteScratchDur; }

// === Chart format note-field helpers (moved out of Haxe) ===
// The kind word is the chart format's note element: (idx:32 << 32) |
// (type:24 << 8) | lane:8. packNoteKind also applies the legacy lane
// default: lane < 0 routes type 0 to strumline 0 and every other type to 1.
int64_t core_packNoteKind(int32_t index, int32_t type, int32_t lane) {
	const uint32_t laneVal = lane < 0 ? (type == 0 ? 0u : 1u) : (uint32_t)lane;
	return (int64_t)(((uint64_t)(uint32_t)index << 32)
		| (((uint64_t)(uint32_t)type & 0xFFFFFFull) << 8)
		| (uint64_t)(laneVal & 0xFFu));
}
int32_t core_kindIndex(int64_t kind) { return (int32_t)((uint64_t)kind >> 32); }
int32_t core_kindType(int64_t kind) { return (int32_t)(((uint64_t)kind >> 8) & 0xFFFFFFu); }
int32_t core_kindLane(int64_t kind) { return (int32_t)((uint64_t)kind & 0xFFu); }

// Chart time conversions (song time is milliseconds, the chart stores seconds).
double core_msToNotePosition(double ms) { return ms / 1000.0; }
double core_notePositionToMs(double pos) { return pos * 1000.0; }
double core_msToNoteDuration(double ms) { return ms / 1000.0; }
double core_noteDurationToMs(double dur) { return dur * 1000.0; }

// Position-only note read for search/scan probes (no scratch round-trip).
double core_getNotePosition(int64_t index) {
	if (!gReader) return 0.0;
	double p = 0.0, d = 0.0;
	uint64_t k = 0;
	if (!gReader->getNoteFields(index, p, d, k)) return 0.0;
	return p;
}

// === Chart editor note tool (moved out of Haxe) ===
// Haxe Math.round semantics: halves round toward +infinity.
static inline double chart_round_like_haxe(double v) { return std::floor(v + 0.5); }
double core_editorSnapTimeMs(double timeMs, double stepMs) {
	if (!(stepMs > 0.0)) return timeMs;
	return chart_round_like_haxe(timeMs / stepMs) * stepMs;
}
double core_editorClampHoldDurationMs(double durMs, double stepMs) {
	if (stepMs > 0.0) durMs = chart_round_like_haxe(durMs / stepMs) * stepMs;
	if (!(durMs > 0.0)) durMs = 0.0;
	if (durMs > 16777215.0) durMs = 16777215.0; // 24-bit duration field ceiling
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

void core_insertNote(double globalPosition, double duration, int index, int type) {
	if (!gReader) return;
	gReader->insertNote(globalPosition, duration,
		static_cast<uint32_t>(index), static_cast<uint32_t>(type));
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

int64_t core_timePrepare(double fromSec, double toSec, double skipGapSec) {
	if (!gReader) return 0;
	return gReader->timePrepare(fromSec, toSec, skipGapSec);
}
bool core_timeNext() {
	if (!gReader) return false;
	return gReader->timeNext();
}
double core_timePos() { return gReader ? gReader->timePos() : 0.0; }
double core_timeDur() { return gReader ? gReader->timeDur() : 0.0; }
int64_t core_timeKind() { return gReader ? (int64_t)gReader->timeKind() : 0; }
int64_t core_timeId() { return gReader ? gReader->timeId() : -1; }

ShardedNoteStore* core_testStore() { return gReader ? gReader->testStore() : nullptr; }

void core_setHitFlag(int64_t globalIndex, bool value) {
	if (!gReader) return;
	gReader->setHitFlag(globalIndex, value);
}

// === Judgement state (per-shard, in-RAM, flat) ===

void core_clearJudgements() {
	if (!gReader) return;
	gReader->clearJudgements();
}

// === getNotesFromRange (persistent result block + custom length) ===

int64_t core_getNotesFromRange(int32_t strumlineCount, int32_t lane, int32_t index,
	int64_t fromIndex, int64_t toIndex) {
	if (!gReader) return 0;
	return gReader->getNotesFromRange(strumlineCount, lane, index, fromIndex, toIndex);
}

int64_t core_getRangeNoteAt(int32_t at) {
	if (!gReader) return -1;
	return gReader->getRangeNoteAt(at);
}

// === Bulk edit API (v3.5) — see the ChartFileReader bulk section ===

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

// === Mirror API (v3.7) — see chart_file.h ===

void core_stageMirrorRange(int64_t lo, int64_t hi) {
	if (!gReader) return;
	gReader->stageMirrorRange(lo, hi);
}

int64_t core_mirrorNotesFromSelectionRanges(int32_t indexLo, int32_t indexHi) {
	if (!gReader) return 0;
	return gReader->mirrorNotes(indexLo, indexHi);
}

// === Shift API (v3.8) — see chart_file.h for the contract ===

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

// === Native editor clipboard (v4.4) — see chart_file.h ===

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

// === Native removal undo snapshot (v4.5) — see chart_file.h ===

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

// === Native slot queries (v4.4) — see chart_file.h ===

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

// === Position bound queries — see chart_file.h ===

int64_t core_lowerBoundPos(double position) {
	if (!gReader) return 0;
	return gReader->lowerBoundPos(position);
}

int64_t core_upperBoundPos(double position) {
	if (!gReader) return 0;
	return gReader->upperBoundPos(position);
} // === Chart editor note tool (native selection / history / commands) ===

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
	const std::vector<ChartFileReader::EdRange> spans = gReader->edNormalizedStage();
	gReader->edClearSelectionStage();
	if (spans.empty()) return 0;
	const int64_t removed = gReader->edBulkRemoveRanges(spans, true);
	if (removed > 0) {
		ChartFileReader::EdCmd cmd;
		cmd.kind = 1;
		cmd.snapshotId = gReader->edLastRemoveSnapshotId;
		gReader->edPushCmd(std::move(cmd));
	}
	return removed;
}
int64_t core_editorReplace(int64_t oldId, double position, double duration,
		int32_t index, int32_t type, int32_t lane) {
	if (!gReader) return -1;
	return gReader->edReplace(oldId, position, duration, index, type, lane);
}
bool core_editorCopy() { return gReader && gReader->edCopy(); }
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

// Note field equality (MetaNote.sameNote / sameFields): both notes' full
// state compared natively — positions/durations exact, kind words by their
// index/type/lane fields.
bool core_noteFieldsEqual(double posA, double durA, int64_t kindA, double posB, double durB, int64_t kindB) {
	if (posA != posB || durA != durB) return false;
	const uint64_t a = (uint64_t)kindA, b = (uint64_t)kindB;
	if (((a >> 32) & 0xFFFFFFFFull) != ((b >> 32) & 0xFFFFFFFFull)) return false;
	if (((a >> 8) & 0xFFFFFFull) != ((b >> 8) & 0xFFFFFFull)) return false;
	if ((a & 0xFFull) != (b & 0xFFull)) return false;
	return true;
}

int64_t core_editorFindNoteByData(double position, double duration, int32_t index, int32_t type, int32_t lane) {
	if (!gReader) return -1;
	return gReader->edFindNoteByFields(position, duration, index, type, lane);
}
