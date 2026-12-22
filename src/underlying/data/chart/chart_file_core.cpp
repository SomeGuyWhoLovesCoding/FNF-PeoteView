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
#include <limits>
#include <cstdlib>
#include <atomic>

// chart_file_core.cpp ships with no third-party ordered container: the
// shard store is fully self-contained (see the F18 quad-tree below).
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

// Single-file zstd 1.5.7 library (BSD/GPLv2, see zstd/LICENSE). It is
// compiled inside this translation unit so every target gets real zstd
// blocks without a separate build dependency.
#ifdef CHART_FILE_TEST
// Route zstd's C allocator through test counters so the zero-allocation
// tests see malloc/calloc calls as well as C++ operator new.
static std::atomic<unsigned long long> g_testZstdAllocCalls{ 0 };
static std::atomic<unsigned long long> g_testZstdAllocBytes{ 0 };
static std::atomic<bool> g_testZstdAllocTrack{ false };
static void* fvcTestZstdMalloc(size_t n) {
	void* p = std::malloc(n ? n : 1);
	if (p && g_testZstdAllocTrack.load(std::memory_order_relaxed)) {
		g_testZstdAllocCalls.fetch_add(1, std::memory_order_relaxed);
		g_testZstdAllocBytes.fetch_add(n, std::memory_order_relaxed);
	}
	return p;
}
static void* fvcTestZstdCalloc(size_t n, size_t s) {
	void* p = std::calloc(n ? n : 1, s ? s : 1);
	if (p && g_testZstdAllocTrack.load(std::memory_order_relaxed)) {
		g_testZstdAllocCalls.fetch_add(1, std::memory_order_relaxed);
		g_testZstdAllocBytes.fetch_add(n * s, std::memory_order_relaxed);
	}
	return p;
}
static void fvcTestZstdFree(void* p) { std::free(p); }
static void chartTestZstdAllocsReset() {
	g_testZstdAllocCalls.store(0, std::memory_order_relaxed);
	g_testZstdAllocBytes.store(0, std::memory_order_relaxed);
}
static void chartTestZstdAllocsEnable(bool on) {
	g_testZstdAllocTrack.store(on, std::memory_order_relaxed);
}
static unsigned long long chartTestZstdAllocCalls() {
	return g_testZstdAllocCalls.load(std::memory_order_relaxed);
}
static unsigned long long chartTestZstdAllocBytes() {
	return g_testZstdAllocBytes.load(std::memory_order_relaxed);
}
#endif
#if defined(_MSC_VER)
#pragma warning(push, 0)
#endif
extern "C" {
#ifdef CHART_FILE_TEST
#define ZSTD_DEPS_MALLOC
#define ZSTD_malloc(s) fvcTestZstdMalloc((size_t)(s))
#define ZSTD_calloc(n, s) fvcTestZstdCalloc((size_t)(n), (size_t)(s))
#define ZSTD_free(p) fvcTestZstdFree((p))
#endif
#include "zstd/zstd.c"
#ifdef CHART_FILE_TEST
#undef ZSTD_malloc
#undef ZSTD_calloc
#undef ZSTD_free
#undef ZSTD_DEPS_MALLOC
#endif
}
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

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
// THE NOTE RECORD (v4 / FVC5 era) — 24 bytes = 192 bits = three
// 64-bit lanes:
//   lane 0: position  float64 seconds — the EXACT source double
//   lane 1: duration  float64 seconds — the EXACT source double
//            (0 = tap; negatives clamp to 0 on ingest)
//   lane 2: idx:32 | type:24 | lane:8  (kindLo word)
// Full 32-bit column index, 24-bit semantic type, full 8-bit
// strumline. The 24-byte aligned record is CPU-shaped: one note
// is three 64-bit words (pos | dur | kind), an AVX-256 load, and
// the codec encodes/decodes whole segments on 2/4 threads.
// ============================================================
#pragma pack(push, 1)
struct ChartNote {
	double   pos;      // seconds — exact source double
	double   dur;      // seconds — exact double, 0 = tap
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

// ---- the ROUTER scale: an integer key domain for ordering/sharding ----
// Live notes carry doubles; the store's sort/shard machinery wants an
// integer key. keyOf(pos) = round(pos * 2^E), then (k - r)/G when a
// loaded FVC5 file carries a dyadic grid — monotone in pos (a power-of-
// two multiply never rounds, llround never inverts order), so routing is
// exact and possible ties only merge insertion-adjacent notes. EXACTNESS
// is preserved structurally: saves and LRU closes re-encode from the live
// doubles with a freshly detected scale, never from router keys.
static int    CHART_E = 49;        // dyadic scale (file-global on load)
static int64_t CHART_GRID_R = 0;   // grid residue of the loaded FVC5
static uint64_t CHART_GRID_G = 1;  // grid gcd of the loaded FVC5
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

// ============================================================
// FVC5 — the v4-era chart codec (24-byte notes: pos/dur doubles +
// idx:32|type:24|lane:8 kind word). Whole-chart file layout:
//   [Fvc5Header][kind table][dur dict][trained state][directory][images]
// ONE serial training pass warms the models (stored in the file); every
// segment image continues from that warm state — arithmetic coding never
// restarts. Per-segment images encode/decode on a 2/4-thread pool
// (chart_threads(): 2 on mobile, 4 elsewhere) — the 24-byte record is
// three 64-bit lanes, so a segment of notes is SIMD-friendly bulk work.
// Positions are dyadic ints (pos = k*2^-E) — bit-exact doubles both
// directions; durations ride a frequency-ordered value dictionary with
// 8-plane escape (lossless for arbitrary doubles).
// ============================================================
#pragma pack(push, 1)
struct Fvc5Header {
	char     magic[4];      // "FVC5"
	uint16_t ver;           // 3 = 24-byte notes, 4 = + shard-header constants,
	                        // 5 = 64-bit count (see Fvc5Header5)
	uint16_t pad;
	// ON-DISK width: the count field of the fixed 32-byte file header.
	// Every IN-MEMORY count is 64-bit; encode() refuses a save whose
	// count would not fit this field instead of truncating it.
	uint32_t noteCount;
	uint32_t segCount;
	int32_t  scaleExp;      // E: pos = k * 2^-E, k integer per note
	uint32_t dictBytes;     // duration dictionary blob size
	uint32_t stateBytes;    // trained model state block size
	uint32_t dirBytes;      // packed segment directory size
};
#pragma pack(pop)
static_assert(sizeof(Fvc5Header) == 32, "Fvc5Header must be exactly 32 bytes!");

// v5 header: identical fields, but the TOTAL note count is 64-bit so a
// chart may hold more than 4.29G notes. 36 bytes on disk. The reader
// still accepts v3/v4 (32-byte, 32-bit count) files unchanged.
#pragma pack(push, 1)
struct Fvc5Header5 {
	char     magic[4];      // "FVC5"
	uint16_t ver;           // 5 = 64-bit note count in the header
	uint16_t pad;
	uint64_t noteCount;
	uint32_t segCount;
	int32_t  scaleExp;      // E: pos = k * 2^-E, k integer per note
	uint32_t dictBytes;     // duration dictionary blob size
	uint32_t stateBytes;    // trained model state block size
	uint32_t dirBytes;      // packed segment directory size
};
#pragma pack(pop)
static_assert(sizeof(Fvc5Header5) == 36, "Fvc5Header5 must be exactly 36 bytes!");

// ---- varint helpers (shared blob format) ----
static inline void fvc5_putu(std::vector<uint8_t>& o, uint64_t v) {
    while (v >= 0x80) { o.push_back((uint8_t)(v | 0x80)); v >>= 7; }
    o.push_back((uint8_t)v);
}
static inline const uint8_t* fvc5_getu(const uint8_t* p, const uint8_t* end, uint64_t& v) {
    v = 0; int shift = 0;
    while (p < end) {
        const uint64_t b = (uint64_t)(*p++);
        v |= (b & 0x7F) << shift;
        if ((b & 0x80) == 0) return p;
        shift += 7;
        if (shift > 63) return nullptr;
    }
    return nullptr;
}
static inline void fvc5_puti(std::vector<uint8_t>& o, int64_t v) {
    fvc5_putu(o, (uint64_t)((v << 1) ^ (v >> 63)));
}
static inline const uint8_t* fvc5_geti(const uint8_t* p, const uint8_t* end, int64_t& v) {
    uint64_t u;
    p = fvc5_getu(p, end, u);
    if (!p) return nullptr;
    v = (int64_t)((u >> 1) ^ (~(u & 1) + 1));
    return p;
}

// ---- dyadic scale detection ----
// pos = M * 2^(e-52) with 53-bit M, so pos*2^E is an integer for E >= 52-e,
// and scaling a double by a power of two never rounds (up to int64 range).
// E is therefore exact for every note as long as |pos|*2^E fits int64;
// pick_scale walks E upward verifying the bit-exact round-trip as it goes.
static inline int fvc5_scale_exp(const std::vector<ChartNote>& notes, double maxAbsPos) {
    int need = 0;
    for (const ChartNote& n : notes) {
        const double d = n.pos;
        if (d == 0.0) continue;
        int e;
        std::frexp(d, &e);
        const int exactNeed = 52 - e;
        if (exactNeed > need) need = exactNeed;
    }
    double m = maxAbsPos > 0 ? maxAbsPos : 1.0;
    int cap = 0;
    std::frexp(m, &cap);
    const int safe = 62 - cap;
    if (need > safe) need = safe;
    if (need < 0) need = 0;
    return need;
}
static inline int64_t fvc5_pos_to_k(double pos, int E) {
    return (int64_t)std::llround(pos * std::ldexp(1.0, E));
}
static inline double fvc5_k_to_pos(int64_t k, int E) {
    return (double)k * std::ldexp(1.0, -E);
}
// Hot loops hoist the power of two: pos * 2^E is one multiply and the
// result is bit-identical to the per-call ldexp form.
static inline int64_t fvc5_kof(double pos, double scale) {
    return (int64_t)std::llround(pos * scale);
}
static inline double fvc5_posOf(int64_t k, double invScale) {
    return (double)k * invScale;
}
// Reused by every segment encode on this thread (no per-segment alloc).
static thread_local std::vector<uint32_t> fvc5_kidScratch;
static inline bool fvc5_scale_exact(const std::vector<ChartNote>& notes, int E) {
    for (const ChartNote& n : notes)
        if (fvc5_k_to_pos(fvc5_pos_to_k(n.pos, E), E) != n.pos) return false;
    return true;
}
static inline int fvc5_pick_scale(const std::vector<ChartNote>& notes, double maxAbsPos) {
    int E = fvc5_scale_exp(notes, maxAbsPos);
    int cap = E;
    {
        double m = maxAbsPos > 0 ? maxAbsPos : 1.0;
        int c = 0;
        std::frexp(m, &c);
        cap = 62 - c;
        if (cap < E) cap = E;
    }
    for (; E <= cap; ++E)
        if (fvc5_scale_exact(notes, E)) return E;
    return E;   // no fully exact grid — position escapes cover the remainder
}
// ---- threads: 2 on mobile, 4 on anything else (FVC5_THREADS overrides) ----
static inline int chart_threads() {
    if (const char* e = std::getenv("FVC5_THREADS")) {
        const int v = std::atoi(e);
        if (v > 0 && v <= 64) return v;
    }
#if defined(__ANDROID__) || defined(__EMSCRIPTEN__)
    return 2;
#elif defined(__APPLE__)
#include <TargetConditionals.h>
#if TARGET_OS_IPHONE
    return 2;
#else
    return 4;
#endif
#else
    return 4;
#endif
}
// ---- tiny pull-based job pool: f(i) for i in [0,n), on T threads ----
// The main thread participates; if spawning extra threads fails mid-way the
// remaining jobs still run (serially on the caller's thread).
template<class F>
static void fvc5_parallel_for(size_t n, int T, F&& f) {
    if (n == 0) return;
    if (T <= 1 || n == 1) { for (size_t i = 0; i < n; ++i) f(i); return; }
    std::atomic<size_t> next{ 0 };
    auto worker = [&]() {
        for (;;) {
            const size_t i = next.fetch_add(1);
            if (i >= n) break;
            f(i);
        }
    };
    const int spawn = (int)std::min<size_t>((size_t)T - 1, n - 1);
    std::vector<std::thread> ts;
    ts.reserve((size_t)spawn);
    for (int t = 0; t < spawn; ++t) {
        try { ts.emplace_back(worker); } catch (...) { break; }
    }
    worker();
    for (auto& th : ts) th.join();
}

// duration dictionary ids: 0..dictCount-1 real; FVC5_DUR_ESC = escape
static const uint32_t FVC5_DUR_ESC = 0xFFFFFFFFu;
static const size_t FVC5_DICT_MAX = 65535;

static inline uint64_t fvc5_dbits(double d) { uint64_t b; std::memcpy(&b, &d, 8); return b; }
static inline double fvc5_dbits(uint64_t b) { double d; std::memcpy(&d, &b, 8); return d; }

#include <cstdio>
#include <cstdlib>
#include <unordered_map>

// fvc5_ac.h — FVC5 arithmetic coder + models (warm-state, match+correction).
// Appended by include after fvc5_codec.h. Include order:
//   fvc5_codec.h -> fvc5_ac.h -> fvc5_full.h -> fvc5_dec.h
//
// v3 notes (24-byte record: pos/dur doubles + 64-bit kind word):
//   - kinds are full 64-bit words (idx:32 | type:24 | lane:8)
//   - durations are exact doubles, dictionary-coded: the dict lives in the
//     file header; a sustain codes a small id (adaptive tree / varint);
//     values outside the dict escape through 8 mantissa planes
//   - match rows carry exact duration BITS, so hits replay bit-identical rows
//   - the coder is the same carryless binary AC as FVC3 (range/low, 12-bit
//     probs, shift-5 adaptation), models snapshot/restorable for warm start

#ifdef FVC5_BITLOG
#include <vector>
static std::vector<int> fvc5_bitLogEnc, fvc5_bitLogDec;
#endif
struct Fvc5Ac {
	// ---- coder core (identical math to Fvc3AcEnc/Dec) ----
	std::vector<uint8_t>* out = nullptr;
	const uint8_t* in = nullptr; const uint8_t* inEnd = nullptr;
	uint64_t low = 0;
	uint32_t range = 0xFFFFFFFFu;
	uint8_t cache = 0;
	uint64_t cacheSize = 1;
	uint32_t code = 0;
	bool decBad = false;
	bool encodeMode = false;

	void encInit(std::vector<uint8_t>& o) { out = &o; low = 0; range = 0xFFFFFFFFu; cache = 0; cacheSize = 1; encodeMode = true; }
	void decInit(const uint8_t* p, const uint8_t* end) {
		in = p; inEnd = end; low = 0; range = 0xFFFFFFFFu; code = 0; decBad = false; encodeMode = false;
		for (int i = 0; i < 5 && p < end; ++i) code = (code << 8) | (*p++);
		in = p;
	}
	void shiftLow() {
		if ((uint32_t)low < 0xFF000000u || (int)(low >> 32) != 0) {
			const uint8_t carry = (uint8_t)(low >> 32);
			out->push_back((uint8_t)(cache + carry));
			while (--cacheSize) out->push_back((uint8_t)(0xFF + carry));
			cache = (uint8_t)(low >> 24);
		}
		cacheSize++;
		low = (uint32_t)((uint32_t)low << 8);
	}
	void encFlush() { for (int i = 0; i < 5; ++i) shiftLow(); }
	uint8_t nextByte() { if (in >= inEnd) { decBad = true; return 0; } return (*in++); }
	void bit(uint16_t& p, uint32_t b) {
#ifdef FVC5_BITLOG
		if (encodeMode) fvc5_bitLogEnc.push_back(b ? 1 : 0);
#endif
		const uint32_t bound = (range >> 11) * p;
		if (b == 0) { range = bound; p = (uint16_t)(p + ((2048 - p) >> 5)); }
		else { low += bound; range -= bound; p = (uint16_t)(p - (p >> 5)); }
		while ((range >> 24) == 0) {
			if (encodeMode) { shiftLow(); range <<= 8; }
			else { range <<= 8; code = (code << 8) | nextByte(); }
		}
	}
	uint32_t decBit(uint16_t& p) {
		if (decBad) return 0;
		const uint32_t bound = (range >> 11) * p;
		uint32_t b;
		if (code < bound) { range = bound; p = (uint16_t)(p + ((2048 - p) >> 5)); b = 0; }
		else { code -= bound; range -= bound; p = (uint16_t)(p - (p >> 5)); b = 1; }
		while ((range >> 24) == 0) { range <<= 8; code = (code << 8) | nextByte(); }
#ifdef FVC5_BITLOG
		fvc5_bitLogDec.push_back((int)b);
#endif
		return b;
	}
	bool bad() const { return decBad; }
};

// ---- varint-over-AC (same group scheme as FVC3) ----
static const int FVC5_VG = 10; // groups (70 bits — covers every 64-bit value)
static void fvc5_acPutU(Fvc5Ac& rc, uint16_t* probs, uint64_t v) {
	int gi = 0;
	for (;;) {
		const uint32_t g = (uint32_t)(v & 0x7F);
		v >>= 7;
		const uint32_t cont = v != 0 ? 1u : 0u;
		for (int b = 0; b < 7; ++b) rc.bit(probs[gi * 8 + b], (g >> b) & 1u);
		rc.bit(probs[gi * 8 + 7], cont);
		if (!cont) break;
		if (++gi >= FVC5_VG) break;
	}
}
static uint64_t fvc5_acGetU(Fvc5Ac& rc, uint16_t* probs) {
	uint64_t v = 0; int shift = 0;
	for (int gi = 0; gi < FVC5_VG; ++gi) {
		uint32_t g = 0;
		for (int b = 0; b < 7; ++b) g |= rc.decBit(probs[gi * 8 + b]) << b;
		v |= (uint64_t)g << shift;
		if (!rc.decBit(probs[gi * 8 + 7])) break;
		shift += 7;
	}
	return v;
}

// ---- 8-plane byte coder for 64-bit patterns (duration escapes) ----
// plane j (low byte first): 'byte is zero' bit + 8-bit adaptive tree.
// Sustain escapes are rare, so the planes only ever adapt on stragglers.
static inline void fvc5_putPlane64(Fvc5Ac& rc, uint16_t* planeZero, uint16_t (*planeTree)[256], uint64_t v) {
	for (int j = 0; j < 8; ++j) {
		const uint32_t b = (uint32_t)((v >> (8 * j)) & 0xFF);
		if (b == 0) rc.bit(planeZero[j], 0);
		else {
			rc.bit(planeZero[j], 1);
			uint32_t m = 1;
			for (int bit = 7; bit >= 0; --bit) {
				const uint32_t bv = (b >> bit) & 1;
				rc.bit(planeTree[j][m], bv);
				m = (m << 1) | bv;
			}
		}
	}
}
static inline uint64_t fvc5_getPlane64(Fvc5Ac& rc, uint16_t* planeZero, uint16_t (*planeTree)[256]) {
	uint64_t v = 0;
	for (int j = 0; j < 8; ++j) {
		if (!rc.decBit(planeZero[j])) continue;
		uint32_t m = 1;
		for (int bit = 0; bit < 8; ++bit) m = (m << 1) | rc.decBit(planeTree[j][m]);
		v |= (uint64_t)(m - 256u) << (8 * j);
	}
	return v;
}

// ---- the model set (all probabilities; snapshot/restore-able) ----
struct Fvc5Models {
	static const int GCTX = 12;
	uint16_t gapSame[GCTX], gapIs1[GCTX], gapIs0[GCTX];
	// gap-delta escape planes (position block's own compression)
	uint16_t planeZero[8];
	uint16_t planeTree[8][256];
	uint16_t cntSame[4], cntIs1[4], cntIs2[4], cntIs3[4];
	uint16_t cntVar[FVC5_VG * 8];
	std::vector<uint16_t> kind;        // tree(s), sized kindCount*2^kindBits
	uint64_t kindCount = 1;
	int kindBits = 1;
	bool kindCtx = false;
	uint16_t flag[8];
	// duration dictionary coding
	uint32_t dictCount = 0;             // distinct sustain values in the dict
	int dictBits = 0;                   // id bits when tree path is used
	bool dictTree = false;              // dictCount<=256 -> adaptive tree
	uint16_t durSame;                   // id equals previous sustain's id
	uint16_t durInDict;                 // escape flag
	std::vector<uint16_t> durTree;      // tree over id (dictTree path)
	uint16_t durVar[FVC5_VG * 8];       // varint path (dictCount>256)
	uint16_t durPlaneZero[8];           // escape planes
	uint16_t durPlaneTree[8][256];
	uint16_t tableVar[FVC5_VG * 8];
	uint16_t matchBit[8];
	// correction coder — per prev-corr CLASS context (order-1 conditioning
	// cuts correction cost from ~2.5 to ~1.3 bits/hit)
	uint16_t corrIs0[8];
	uint16_t corrSign[8];
	uint16_t corrMag[8][8];
	uint16_t corrVar[FVC5_VG * 8];     // escape varint

	void init(uint64_t kindCount_, uint32_t dictCount_) {
		for (int i = 0; i < GCTX; ++i)
			gapSame[i] = gapIs0[i] = gapIs1[i] = 1024;
		for (auto& x : planeZero) x = 1024;
		for (auto& t : planeTree) for (auto& x : t) x = 1024;
		for (int i = 0; i < 4; ++i)
			cntSame[i] = cntIs1[i] = cntIs2[i] = cntIs3[i] = 1024;
		for (auto& x : cntVar) x = 1024;
		kindCount = kindCount_ ? kindCount_ : 1;
		kindBits = 1;
		while ((1ULL << kindBits) < kindCount) ++kindBits;
		kindCtx = kindCount > 1 && kindCount <= 64;
		const size_t trees = kindCtx ? (size_t)kindCount : 1;
		kind.assign(trees * ((size_t)1 << kindBits), 1024);
		for (auto& x : flag) x = 1024;
		// duration dict
		dictCount = dictCount_;
		dictTree = dictCount > 1 && dictCount <= 256;
		dictBits = 0;
		while ((1u << dictBits) < (dictCount ? dictCount : 1)) ++dictBits;
		durTree.assign(dictTree ? ((size_t)1 << (dictBits + 1)) : 0, 1024);
		durSame = 1024;
		durInDict = 1024;
		for (auto& x : durVar) x = 1024;
		for (auto& x : durPlaneZero) x = 1024;
		for (auto& t : durPlaneTree) for (auto& x : t) x = 1024;
		for (auto& x : tableVar) x = 1024;
		for (auto& x : matchBit) x = 1024;
		for (int i = 0; i < 8; ++i) corrIs0[i] = corrSign[i] = 1024;
		for (auto& t : corrMag) for (auto& x : t) x = 1024;
		for (auto& x : corrVar) x = 1024;
	}
	// snapshot/restore (the "warm state" stored in the file)
#pragma pack(push, 1)
	struct Snap {
		uint32_t stateVer;      // 3
		uint32_t kindCount;
		uint16_t kindCtx, kindBits;
		uint32_t kindSlots;
		uint32_t dictCount;
		uint32_t dictTree;
		uint32_t durSlots;
		uint32_t pad;
		// followed by: kind tree array, dur tree array, then fixed arrays
	};
#pragma pack(pop)
	size_t stateBytes() const {
		return sizeof(Snap) + (kind.size() + durTree.size()) * 2
			+ (GCTX * 3 + 8 + 8 * 256          // gap planes
			+ 8 * 4 + 4 * 4 + FVC5_VG * 8      // counts
			+ 8 + 8 + 8                        // flag, durSame, durInDict
			+ FVC5_VG * 8                      // dur varint path
			+ 8 + 8 * 256                      // dur escape planes
			+ FVC5_VG * 8                      // table varint
			+ 8 + 8 * 8 + FVC5_VG * 8          // corr models
			+ 8 + 1) * 2;
	}
	void store(std::vector<uint8_t>& o) const {
		Snap s{};
		s.stateVer = 3;
		s.kindCount = (uint32_t)kindCount;
		s.kindCtx = kindCtx ? 1 : 0;
		s.kindBits = (uint16_t)kindBits;
		s.kindSlots = (uint32_t)kind.size();
		s.dictCount = dictCount;
		s.dictTree = dictTree ? 1 : 0;
		s.durSlots = (uint32_t)durTree.size();
		s.pad = 0;
		o.insert(o.end(), (const uint8_t*)&s, (const uint8_t*)&s + sizeof(s));
		auto putArr = [&](const uint16_t* a, size_t n) {
			for (size_t i = 0; i < n; ++i) {
				o.push_back((uint8_t)(a[i] & 0xFF));
				o.push_back((uint8_t)(a[i] >> 8));
			}
		};
		putArr(kind.data(), kind.size());
		putArr(durTree.data(), durTree.size());
		putArr(gapSame, GCTX); putArr(gapIs0, GCTX); putArr(gapIs1, GCTX);
		for (int j = 0; j < 8; ++j) putArr(planeZero + j, 1);
		for (int j = 0; j < 8; ++j) putArr(planeTree[j], 256);
		putArr(cntSame, 4); putArr(cntIs1, 4); putArr(cntIs2, 4); putArr(cntIs3, 4);
		putArr(cntVar, FVC5_VG * 8);
		putArr(flag, 8);
		putArr(&durSame, 1); putArr(&durInDict, 1);
		putArr(durVar, FVC5_VG * 8);
		for (int j = 0; j < 8; ++j) putArr(durPlaneZero + j, 1);
		for (int j = 0; j < 8; ++j) putArr(durPlaneTree[j], 256);
		putArr(tableVar, FVC5_VG * 8);
		putArr(matchBit, 8);
		putArr(corrIs0, 8); putArr(corrSign, 8);
		for (int j = 0; j < 8; ++j) putArr(corrMag[j], 8);
		putArr(corrVar, FVC5_VG * 8);
	}
	bool restore(const uint8_t*& p, const uint8_t* end, uint64_t kindCountHint, uint32_t dictCountHint) {
		if ((size_t)(end - p) < sizeof(Snap)) return false;
		Snap s;
		std::memcpy(&s, p, sizeof(s)); p += sizeof(Snap);
		if (s.stateVer != 3) return false;
		init(s.kindCount ? s.kindCount : 1, s.dictCount);
		if (kindCountHint && s.kindCount != kindCountHint) return false;
		if (dictCountHint && s.dictCount != dictCountHint) return false;
		auto getArr = [&](uint16_t* a, size_t n) -> bool {
			if ((size_t)(end - p) < n * 2) return false;
			for (size_t i = 0; i < n; ++i) {
				a[i] = (uint16_t)(p[0] | (p[1] << 8)); p += 2;
			}
			return true;
		};
		if (s.kindSlots != kind.size()) return false;
		if (s.durSlots != durTree.size()) return false;
		if (!getArr(kind.data(), kind.size())) return false;
		if (!getArr(durTree.data(), durTree.size())) return false;
		if (!getArr(gapSame, GCTX) || !getArr(gapIs0, GCTX) || !getArr(gapIs1, GCTX)
			|| !getArr(planeZero, 8)
			|| !( [&]{ for (int j = 0; j < 8; ++j) if (!getArr(planeTree[j], 256)) return false; return true; }() )
			|| !getArr(cntSame, 4) || !getArr(cntIs1, 4) || !getArr(cntIs2, 4) || !getArr(cntIs3, 4)
			|| !getArr(cntVar, FVC5_VG * 8)
			|| !getArr(flag, 8)
			|| !getArr(&durSame, 1) || !getArr(&durInDict, 1)
			|| !getArr(durVar, FVC5_VG * 8)
			|| !getArr(durPlaneZero, 8)
			|| !( [&]{ for (int j = 0; j < 8; ++j) if (!getArr(durPlaneTree[j], 256)) return false; return true; }() )
			|| !getArr(tableVar, FVC5_VG * 8)
			|| !getArr(matchBit, 8)
			|| !getArr(corrIs0, 8) || !getArr(corrSign, 8)
			|| !( [&]{ for (int j = 0; j < 8; ++j) if (!getArr(corrMag[j], 8)) return false; return true; }() )
			|| !getArr(corrVar, FVC5_VG * 8)) return false;
		return true;
	}
};

// ---- the FVC5 row coder ----
// A row = notes sharing one position. Walks the same row stream as FVC3-AC
// but: gap is in k units (dyadic int64), a hit replays a stored row with a
// tiny gap correction, durations come from the dictionary (or escape), and
// the model state persists across segments (warm start).
struct Fvc5RowCoder {
	Fvc5Ac rc;
	Fvc5Models M;
	// kinds (64-bit words) + duration dict (exact doubles, frequency-ordered)
	std::vector<uint64_t> kinds;
	std::vector<double> durDict;
	std::unordered_map<uint64_t, uint32_t> durId;   // dur bits -> dict id
	// match table (dynamic; rows owned by this coder instance)
	static const size_t MATCH_ROWS = 4096;
	std::vector<uint64_t> rowGap, rowCnt, rowOff;
	std::vector<uint64_t> rowKinds;                 // kind ids
	std::vector<uint64_t> rowDurs;                  // exact duration BITS
	std::vector<int32_t> matchTable;
	// coder state (dynamic)
	uint64_t prevGap = 0, prevCount = 1, pos = 0;
	uint32_t prevKind = 0, prevKind2 = 0;
	int sinceSustain = 7;
	uint32_t prevDurId = 0;                          // dict id of last sustain
	uint64_t prevDurBits = 0;                        // exact bits of last sustain
	int32_t prevSrc = -1;
	bool prevWasHit = false;
	uint64_t taken = 0, noteCount = 0;
	uint64_t runningHash = 0xcbf29ce484222325ull;
	bool ok = true;
	int corrCtx = 7;   // starts in the 'other/miss' class

	// dict id of an exact duration bit pattern (or FVC5_DUR_ESC)
	uint32_t durIdOfBits(uint64_t db) const {
		const auto it = durId.find(db);
		return it != durId.end() ? it->second : FVC5_DUR_ESC;
	}

	void beginEncode(const std::vector<uint64_t>& kinds_, const std::vector<double>& durDict_) {
		kinds = kinds_;
		durDict = durDict_;
		durId.clear();
		for (uint32_t i = 0; i < durDict.size(); ++i)
			durId.emplace(fvc5_dbits(durDict[i]), i);
		M.init(kinds.size(), (uint32_t)durDict.size());
		rowGap.clear(); rowCnt.clear(); rowOff.clear(); rowKinds.clear(); rowDurs.clear();
		rowOff.push_back(0);
		matchTable.assign(MATCH_ROWS, -1);
		prevGap = 0; prevCount = 1; pos = 0; corrCtx = 7;
		prevKind = prevKind2 = 0;
		sinceSustain = 7; prevDurId = 0; prevDurBits = 0; prevSrc = -1; prevWasHit = false;
		taken = 0; noteCount = 0;
		runningHash = 0xcbf29ce484222325ull;
		ok = true;
	}
	// duration coding: dictionary id (adaptive) or 8-plane escape.
	// Mirrored exactly by getDur — when dictCount<=1 no id is coded at all.
	void putDur(double d) {
		const uint64_t db = fvc5_dbits(d);
		prevDurBits = db;
		const auto it = durId.find(db);
		if (it != durId.end()) {
			rc.bit(M.durInDict, 0);
			const uint32_t id = it->second;
			if (M.dictCount > 1) {
				if (id == prevDurId) rc.bit(M.durSame, 0);
				else {
					rc.bit(M.durSame, 1);
					if (M.dictTree) {
						uint32_t m = 1;
						for (int b = M.dictBits - 1; b >= 0; --b) {
							const uint32_t v = (id >> b) & 1u;
							rc.bit(M.durTree[m], v);
							m = (m << 1) | v;
						}
					}
					else fvc5_acPutU(rc, M.durVar, id);
				}
			}
			prevDurId = id;
		}
		else {
			rc.bit(M.durInDict, 1);
			fvc5_putPlane64(rc, M.durPlaneZero, M.durPlaneTree, db);
			prevDurId = FVC5_DUR_ESC;
		}
	}
	double getDur() {
		uint32_t id = 0;
		if (!rc.decBit(M.durInDict)) {
			if (M.dictCount > 1) {
				if (!rc.decBit(M.durSame)) id = prevDurId;
				else {
					if (M.dictTree) {
						uint32_t m = 1;
						for (int b = 0; b < M.dictBits; ++b) m = (m << 1) | rc.decBit(M.durTree[m]);
						id = m - (1u << M.dictBits);
					}
					else id = (uint32_t)fvc5_acGetU(rc, M.durVar);
				}
			}
			if (id >= durDict.size()) { ok = false; return 0.0; }
			prevDurId = id;
			prevDurBits = fvc5_dbits(durDict[id]);
			return durDict[id];
		}
		const uint64_t db = fvc5_getPlane64(rc, M.durPlaneZero, M.durPlaneTree);
		prevDurId = FVC5_DUR_ESC;
		prevDurBits = db;
		return fvc5_dbits(db);
	}
	// correction coding: corr in small alphabet {0,+-1,+-2,+-4...}, conditioned
	// on the PREVIOUS correction's class (order-1 — ~1.2 bit saving).
	static int corrCtxOf(int64_t c) {
		if (c == 0) return 0;
		const int64_t a = c < 0 ? -c : c;
		const int s = c > 0 ? 1 : 2;
		if (a == 1) return s;
		if (a <= 3) return 2 + s;
		if (a <= 15) return 4 + s;
		return 7;
	}
	int putCorr(int64_t c, int ctx) {
		if (c == 0) { rc.bit(M.corrIs0[ctx], 0); return 0; }
		rc.bit(M.corrIs0[ctx], 1);
		rc.bit(M.corrSign[ctx], c > 0 ? 0 : 1);
		uint64_t a = (uint64_t)(c < 0 ? -c : c);
		uint32_t cls;
		if (a == 1) cls = 0; else if (a == 2) cls = 1; else if (a == 3) cls = 2;
		else if (a <= 7) cls = 3; else if (a <= 15) cls = 4; else if (a <= 31) cls = 5;
		else if (a <= 63) cls = 6; else cls = 7;
		uint32_t m = 1;
		for (int b = 2; b >= 0; --b) {
			const uint32_t v = (cls >> b) & 1;
			rc.bit(M.corrMag[ctx][m], v);
			m = (m << 1) | v;
		}
		if (cls == 7) fvc5_acPutU(rc, M.corrVar, a);
		else if (cls >= 3) {
			const uint64_t base = cls == 3 ? 4 : cls == 4 ? 8 : cls == 5 ? 16 : 32;
			fvc5_acPutU(rc, M.corrVar, a - base);
		}
		return corrCtxOf(c);
	}
	int64_t getCorr(int& ctx) {
		if (!rc.decBit(M.corrIs0[ctx])) { ctx = 0; return 0; }
		const int neg = rc.decBit(M.corrSign[ctx]);
		uint32_t m = 1;
		for (int b = 0; b < 3; ++b) m = (m << 1) | rc.decBit(M.corrMag[ctx][m]);
		const uint32_t cls = m - 8;
		uint64_t a;
		switch (cls) {
		case 0: a = 1; break;
		case 1: a = 2; break;
		case 2: a = 3; break;
		case 3: case 4: case 5: case 6: {
			const uint64_t base = cls == 3 ? 4 : cls == 4 ? 8 : cls == 5 ? 16 : 32;
			a = base + fvc5_acGetU(rc, M.corrVar);
			break;
		}
		default: a = fvc5_acGetU(rc, M.corrVar); break;
		}
		const int64_t c = neg ? -(int64_t)a : (int64_t)a;
		ctx = corrCtxOf(c);
		return c;
	}
};

// ---- gap-delta plane codec (the position block's own compression) ----
// The gap delta's zigzag value, 8 byte planes low-first; each plane has its
// own zero-bit + 8-bit tree. Low planes see the rhythm jitter; high planes
// are near-always zero.
static inline void fvc5_putPlanes(Fvc5Ac& rc, Fvc5Models& M, int64_t dg) {
	const uint64_t zz = (uint64_t)((dg << 1) ^ (dg >> 63));
	for (int j = 0; j < 8; ++j) {
		const uint32_t b = (uint32_t)((zz >> (8 * j)) & 0xFF);
		if (b == 0) rc.bit(M.planeZero[j], 0);
		else {
			rc.bit(M.planeZero[j], 1);
			uint32_t m = 1;
			for (int bit = 7; bit >= 0; --bit) {
				const uint32_t v = (b >> bit) & 1;
				rc.bit(M.planeTree[j][m], v);
				m = (m << 1) | v;
			}
		}
	}
}
static inline uint64_t fvc5_getPlanes(Fvc5Ac& rc, Fvc5Models& M) {
	uint64_t zz = 0;
	for (int j = 0; j < 8; ++j) {
		if (!rc.decBit(M.planeZero[j])) continue;
		uint32_t m = 1;
		for (int bit = 0; bit < 8; ++bit) m = (m << 1) | rc.decBit(M.planeTree[j][m]);
		zz |= (uint64_t)(m - 256u) << (8 * j);
	}
	return zz;
}

// ---- warm-state cloning ----
static inline void fvc5_cloneModels(Fvc5Models& dst, const Fvc5Models& src) {
	dst.init(src.kindCount, src.dictCount);
	dst.kind = src.kind;
	dst.durTree = src.durTree;
	std::memcpy(dst.gapSame, src.gapSame, sizeof(dst.gapSame));
	std::memcpy(dst.gapIs0, src.gapIs0, sizeof(dst.gapIs0));
	std::memcpy(dst.gapIs1, src.gapIs1, sizeof(dst.gapIs1));
	std::memcpy(dst.planeZero, src.planeZero, sizeof(dst.planeZero));
	std::memcpy(dst.planeTree, src.planeTree, sizeof(dst.planeTree));
	std::memcpy(dst.cntSame, src.cntSame, sizeof(dst.cntSame));
	std::memcpy(dst.cntIs1, src.cntIs1, sizeof(dst.cntIs1));
	std::memcpy(dst.cntIs2, src.cntIs2, sizeof(dst.cntIs2));
	std::memcpy(dst.cntIs3, src.cntIs3, sizeof(dst.cntIs3));
	std::memcpy(dst.cntVar, src.cntVar, sizeof(dst.cntVar));
	std::memcpy(dst.flag, src.flag, sizeof(dst.flag));
	dst.durSame = src.durSame;
	dst.durInDict = src.durInDict;
	std::memcpy(dst.durVar, src.durVar, sizeof(dst.durVar));
	std::memcpy(dst.durPlaneZero, src.durPlaneZero, sizeof(dst.durPlaneZero));
	std::memcpy(dst.durPlaneTree, src.durPlaneTree, sizeof(dst.durPlaneTree));
	std::memcpy(dst.tableVar, src.tableVar, sizeof(dst.tableVar));
	std::memcpy(dst.matchBit, src.matchBit, sizeof(dst.matchBit));
	std::memcpy(dst.corrIs0, src.corrIs0, sizeof(dst.corrIs0));
	std::memcpy(dst.corrSign, src.corrSign, sizeof(dst.corrSign));
	std::memcpy(dst.corrMag, src.corrMag, sizeof(dst.corrMag));
	std::memcpy(dst.corrVar, src.corrVar, sizeof(dst.corrVar));
}

// Encode one row (gap in k units, count members at notes[i..j)).
// kid: note kind id lookup (built by the caller).
// The MATCH model: predicts this row from (prevSrc+1 cascade or hash slot);
// a hit allows gap = prGap + corr (correction coded); a miss codes the gap
// through the gap models + planes.
static void fvc5_encodeRow(Fvc5RowCoder& c, int64_t gap, uint32_t count,
	const ChartNote* notes, size_t i, size_t j,
	const std::vector<uint32_t>& kid) {
	const uint32_t h = (uint32_t)((c.prevGap * 0x9E3779B97F4A7C15ull
		+ c.prevCount * 0xC2B2AE3D27D4EB4Full
		+ (uint64_t)c.prevKind * 0x165667B19E3779F9ull
		+ (uint64_t)c.prevKind2 * 0x27D4EB2F165667C5ull
		+ (uint64_t)(c.sinceSustain < 7 ? c.sinceSustain : 7)) & (Fvc5RowCoder::MATCH_ROWS - 1));
	int32_t predRow = -1;
	if (c.prevSrc >= 0 && c.prevSrc + 1 < (int32_t)c.rowGap.size())
		predRow = c.prevSrc + 1;
	if (predRow < 0) predRow = c.matchTable[h];
	bool hit = false;
	int64_t corr = 0;
	size_t prLen = 0;
	if (predRow >= 0) {
		const size_t prBeg = (size_t)c.rowOff[(size_t)predRow];
		prLen = (size_t)c.rowCnt[(size_t)predRow];
		const int64_t prGap = (int64_t)c.rowGap[(size_t)predRow];
		corr = gap - prGap;
		if (corr >= -64 && corr <= 64 && prLen == count) {
			hit = true;
			for (size_t m = i; m < j; ++m) {
				if (m - i >= prLen
					|| c.rowKinds[prBeg + (m - i)] != kid[m]
					|| c.rowDurs[prBeg + (m - i)] != fvc5_dbits(notes[m].dur)) {
					hit = false; break;
				}
			}
		}
	}
	if (predRow >= 0)
		c.rc.bit(c.M.matchBit[prLen < 8 ? (uint32_t)prLen : 7], hit ? 0 : 1);
	if (hit) {
		c.corrCtx = c.putCorr(corr, c.corrCtx);
		for (size_t m = i; m < j; ++m) {
			c.rowKinds.push_back(kid[m]);
			c.rowDurs.push_back(fvc5_dbits(notes[m].dur));
		}
		c.rowGap.push_back((uint64_t)gap); c.rowCnt.push_back(count);
		c.rowOff.push_back(c.rowKinds.size());
		c.matchTable[h] = (int32_t)c.rowGap.size() - 1;
		c.prevSrc = predRow;
		c.prevWasHit = true;
		c.prevGap = (uint64_t)gap; c.prevCount = count;
		for (size_t m = i; m < j; ++m) {
			if (c.M.kindCount > 1) { c.prevKind2 = c.prevKind; c.prevKind = kid[m]; }
			if (notes[m].dur > 0.0) {
				c.sinceSustain = 0;
				c.prevDurId = c.durIdOfBits(fvc5_dbits(notes[m].dur));
				c.prevDurBits = fvc5_dbits(notes[m].dur);
			}
			else ++c.sinceSustain;
		}
		return;
	}
	// miss: gap chain (zigzag DELTA from prevGap — rhythm jitter is small
	// while the absolute gap can be billions)
	{
		const uint32_t gctx = (uint32_t)((c.prevGap == 0 ? 0u : c.prevGap <= 4 ? (uint32_t)c.prevGap : 5u)
			+ (c.prevWasHit ? 6u : 0u));
		const int64_t dg = gap - (int64_t)c.prevGap;
		if (dg == 0) c.rc.bit(c.M.gapSame[gctx], 0);
		else {
			c.rc.bit(c.M.gapSame[gctx], 1);
			if (dg == 1) c.rc.bit(c.M.gapIs1[gctx], 0);
			else {
				c.rc.bit(c.M.gapIs1[gctx], 1);
				if (dg == -1) c.rc.bit(c.M.gapIs0[gctx], 0);
				else {
					c.rc.bit(c.M.gapIs0[gctx], 1);
					fvc5_putPlanes(c.rc, c.M, dg);
				}
			}
		}
	}
	// count chain
	{
		const uint64_t cnt = (uint64_t)count;
		const uint32_t cctx = c.prevCount <= 3 ? (uint32_t)(c.prevCount - 1) : 3u;
		if (cnt == c.prevCount) c.rc.bit(c.M.cntSame[cctx], 0);
		else {
			c.rc.bit(c.M.cntSame[cctx], 1);
			if (cnt == 1) c.rc.bit(c.M.cntIs1[cctx], 0);
			else {
				c.rc.bit(c.M.cntIs1[cctx], 1);
				if (cnt == 2) c.rc.bit(c.M.cntIs2[cctx], 0);
				else {
					c.rc.bit(c.M.cntIs2[cctx], 1);
					if (cnt == 3) c.rc.bit(c.M.cntIs3[cctx], 0);
					else { c.rc.bit(c.M.cntIs3[cctx], 1); fvc5_acPutU(c.rc, c.M.cntVar, cnt - 1); }
				}
			}
		}
	}
	// kinds + durations
	for (size_t m = i; m < j; ++m) {
		if (c.M.kindCount > 1) {
			uint16_t* tree = c.M.kindCtx ? &c.M.kind[(size_t)c.prevKind << c.M.kindBits] : &c.M.kind[0];
			const uint32_t sym = kid[m];
			uint32_t mm = 1;
			for (int b = c.M.kindBits - 1; b >= 0; --b) {
				c.rc.bit(tree[mm], (sym >> b) & 1u);
				mm = (mm << 1) | ((sym >> b) & 1u);
			}
			c.prevKind2 = c.prevKind; c.prevKind = kid[m];
		}
		if (notes[m].dur > 0.0) {
			c.rc.bit(c.M.flag[c.sinceSustain < 7 ? c.sinceSustain : 7], 1);
			c.sinceSustain = 0;
			c.putDur(notes[m].dur);
		}
		else {
			c.rc.bit(c.M.flag[c.sinceSustain < 7 ? c.sinceSustain : 7], 0);
			++c.sinceSustain;
		}
	}
	// row bookkeeping
	for (size_t m = i; m < j; ++m) {
		c.rowKinds.push_back(kid[m]);
		c.rowDurs.push_back(fvc5_dbits(notes[m].dur));
	}
	c.rowGap.push_back((uint64_t)gap); c.rowCnt.push_back(count);
	c.rowOff.push_back(c.rowKinds.size());
	c.matchTable[h] = (int32_t)c.rowGap.size() - 1;
	c.prevSrc = (int32_t)c.rowGap.size() - 1;
	c.prevWasHit = false;
	c.corrCtx = 7;   // a miss breaks the correction-run context
	c.prevGap = (uint64_t)gap; c.prevCount = count;
}
// fvc5_full.h — FVC5 file format: whole-chart encode with the row coder
// from fvc5_ac.h. Include AFTER fvc5_codec.h and fvc5_ac.h.
//
// File layout:
//   Fvc5Header
//   kind table          (varints: count + delta-sorted 64-bit kinds, high part then low)
//   dur dict            (varints: count + per-entry 8 raw bytes, frequency-ordered)
//   trained state       (M.store() bytes; stateBytes)
//   segment directory   (varints: segCount entries of (startK-delta, notes, imageBytes))
//   images              (AC streams: firstK varint + rows..., hash8)
//
// Encode pipeline (v3):
//   collect kinds + duration dict over the whole chart (serial, fast)
//   -> TRAIN pass: one coder walks every segment, models adapt, output discarded
//   -> IMAGE pass: per-segment coders clone the warm state and encode in
//      parallel (2 threads mobile / 4 elsewhere; the 24-byte record is one
//      AVX load, segments are independent)
//
// Each segment image is independently decodable AFTER the shared warm state
// (its first-K anchor restarts position; models continue warm).

struct Fvc5File {
	// ---- encode ----
	struct SegIn { int64_t startK; std::vector<ChartNote> notes; };

	// duration dictionary: distinct sustain values, frequency-ordered.
	// Cap at FVC5_DICT_MAX; anything past the cap (or while collecting,
	// nonpositive/zero never enters — taps carry no duration) escapes
	// through the 8-plane coder at coding time.
	static void buildDurDict(const std::vector<SegIn>& segs, std::vector<double>& dict) {
		std::unordered_map<uint64_t, uint32_t> freq;   // bits -> count
		for (const SegIn& s : segs) for (const ChartNote& n : s.notes) {
			if (!(n.dur > 0.0)) continue;               // tap or clamped
			const uint64_t db = fvc5_dbits(n.dur);
			++freq[db];
		}
		std::vector<std::pair<uint32_t, uint64_t>> v;   // (count, bits)
		v.reserve(freq.size());
		for (auto& kv : freq) v.emplace_back(kv.second, kv.first);
		std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) {
			if (a.first != b.first) return a.first > b.first;   // frequency desc
			return a.second < b.second;                          // stable tie-break
		});
		dict.clear();
		dict.reserve(v.size() < FVC5_DICT_MAX ? v.size() : FVC5_DICT_MAX);
		for (size_t i = 0; i < v.size() && i < FVC5_DICT_MAX; ++i)
			dict.push_back(fvc5_dbits(v[i].second));
	}

	// Per-segment constant fields: bit0 idx, bit1 type, bit2 lane, bit3 dur.
	static uint8_t segConstMask(const std::vector<ChartNote>& notes,
		uint32_t& cIdx, uint32_t& cType, uint32_t& cLane, double& cDur) {
		if (notes.empty()) return 0;
		uint8_t mask = 0x0F;
		const ChartNote& f = notes[0];
		cIdx = f.idx; cType = chart_typeOf(f); cLane = chart_laneOf(f); cDur = f.dur;
		const uint64_t fDur = fvc5_dbits(f.dur);
		for (size_t i = 1; i < notes.size() && mask; ++i) {
			if (notes[i].idx != cIdx) mask &= (uint8_t)~1u;
			if (chart_typeOf(notes[i]) != cType) mask &= (uint8_t)~2u;
			if (chart_laneOf(notes[i]) != cLane) mask &= (uint8_t)~4u;
			if (fvc5_dbits(notes[i].dur) != fDur) mask &= (uint8_t)~8u;
		}
		return mask;
	}

	static std::vector<uint8_t> encode(const std::vector<SegIn>& segs,
		int scaleExp, uint64_t& outNoteCount) {
		const double scale = std::ldexp(1.0, scaleExp);
		// 1) kind table (full 64-bit words) over the whole chart
		std::vector<uint64_t> kinds;
		std::unordered_map<uint64_t, uint32_t> kid;
		{
			for (const SegIn& s : segs) for (const ChartNote& n : s.notes) {
				const uint64_t k = chart_kindOf(n);
				if (kid.emplace(k, (uint32_t)kinds.size()).second) kinds.push_back(k);
			}
		}
		std::sort(kinds.begin(), kinds.end());
		for (size_t i = 0; i < kinds.size(); ++i) kid[kinds[i]] = (uint32_t)i;

		// 1b) duration dictionary (frequency-ordered)
		std::vector<double> durDict;
		buildDurDict(segs, durDict);

		// 1c) dyadic grid: G = gcd of all k-gaps; every k = k'*G + r.
		// Coding k' keeps the gap stream compact; the reconstruction
		// k'*G + r is the same integer, so float fidelity is untouched.
		uint64_t gridG = 0;
		int64_t gridR = 0;
		{
			auto gcd = [](uint64_t a, uint64_t b) { while (b) { const uint64_t t = a % b; a = b; b = t; } return a; };
			int64_t prevK = 0;
			bool first = true;
			for (const SegIn& s : segs) for (const ChartNote& n : s.notes) {
				const int64_t k = fvc5_kof(n.pos, scale);
				if (first) { prevK = k; first = false; continue; }
				const uint64_t d = (uint64_t)(k > prevK ? k - prevK : prevK - k);
				if (d) gridG = gridG ? gcd(gridG, d) : d;
				prevK = k;
			}
			if (gridG == 0) gridG = 1;
			// residue of the FIRST note's k (all k share it when G | every gap)
			gridR = 0;
			for (const SegIn& s : segs) {
				if (!s.notes.empty()) {
					gridR = fvc5_kof(s.notes.front().pos, scale) % (int64_t)gridG;
					break;
				}
			}
		}
		// 2) TRAIN pass: run the coder over everything, discard the output,
		//    keep the model state (the warm start every segment decodes from).
		Fvc5RowCoder tr;
		std::vector<uint8_t> trash;
		tr.beginEncode(kinds, durDict);
		tr.rc.encInit(trash);
		{
			int64_t pos = 0;
			for (const SegIn& s : segs) {
				pos = s.notes.empty() ? s.startK : fvc5_kof(s.notes.front().pos, scale);
				pos = (pos - gridR) / (int64_t)gridG;   // grid coords
				encodeSegRows(tr, s.notes, scale, pos, gridG, gridR);
			}
		}
		// 3) per-segment images with the trained state, encoded in parallel
		std::vector<std::vector<uint8_t>> images(segs.size());
		const int T = chart_threads();
		fvc5_parallel_for(segs.size(), T, [&](size_t si) {
			Fvc5RowCoder c;
			c.beginEncode(kinds, durDict);
			fvc5_cloneModels(c.M, tr.M);   // warm
			std::vector<uint8_t>& img = images[si];
			img.reserve(4096);
			c.rc.encInit(img);
			// first K anchor (grid coords): (k - r) / G
			const int64_t firstK = segs[si].notes.empty() ? segs[si].startK
				: fvc5_kof(segs[si].notes.front().pos, scale);
			fvc5_puti(img, (firstK - gridR) / (int64_t)gridG);
			int64_t pos = (firstK - gridR) / (int64_t)gridG;
			encodeSegRows(c, segs[si].notes, scale, pos, gridG, gridR);
			c.rc.encFlush();
			// 8-byte hash of the segment's notes (pos as k, dur as exact bits)
			uint64_t h = 0xcbf29ce484222325ull;
			for (const ChartNote& n : segs[si].notes) {
				h ^= fvc5_noteHash(n, scale);
				h *= 0x100000001b3ull;
			}
			for (int i = 0; i < 8; ++i) img.push_back((uint8_t)(h >> (8 * i)));
		});
		// 4) assemble
		std::vector<uint8_t> state;
		tr.M.store(state);
		std::vector<uint8_t> dir;
		fvc5_putu(dir, (uint64_t)segs.size());
		{
			int64_t prevStart = 0;
			uint64_t total = 0;
			for (size_t si = 0; si < segs.size(); ++si) {
				const SegIn& s = segs[si];
				fvc5_puti(dir, s.startK - prevStart);
				prevStart = s.startK;
				fvc5_putu(dir, s.notes.size());
				total += (uint64_t)s.notes.size();
				fvc5_putu(dir, images[si].size());
				// v4 shard-header constants: store each field that never
				// changes across this segment ONCE, in the directory entry.
				uint32_t cIdx = 0, cType = 0, cLane = 0;
				double cDur = 0.0;
				const uint8_t cmask = segConstMask(s.notes, cIdx, cType, cLane, cDur);
				fvc5_putu(dir, cmask);
				if (cmask & 1u) fvc5_putu(dir, cIdx);
				if (cmask & 2u) fvc5_putu(dir, cType);
				if (cmask & 4u) fvc5_putu(dir, cLane);
				if (cmask & 8u) {
					const uint64_t b = fvc5_dbits(cDur);
					for (int q = 0; q < 8; ++q) dir.push_back((uint8_t)(b >> (8 * q)));
				}
			}
			outNoteCount = total;
		}
		std::vector<uint8_t> kindsBlob;
		fvc5_putu(kindsBlob, kinds.size());
		{
			uint64_t prev = 0;
			for (uint64_t k : kinds) { fvc5_putu(kindsBlob, k - prev); prev = k; }
		}
		std::vector<uint8_t> dictBlob;
		fvc5_putu(dictBlob, durDict.size());
		for (double d : durDict) {
			const uint64_t b = fvc5_dbits(d);
			for (int i = 0; i < 8; ++i) dictBlob.push_back((uint8_t)(b >> (8 * i)));
		}
		// grid (G, R) rides in the state snap header? No — keep it explicit:
		std::vector<uint8_t> gridBlob;
		fvc5_putu(gridBlob, gridG);
		fvc5_puti(gridBlob, gridR);

		Fvc5Header5 h{};
		std::memcpy(h.magic, "FVC5", 4);
		h.ver = 5;   // 64-bit total count (charts above 4.29G notes)
		h.noteCount = outNoteCount;
		h.segCount = (uint32_t)segs.size();
		h.scaleExp = scaleExp;
		h.dictBytes = (uint32_t)dictBlob.size();
		h.stateBytes = (uint32_t)state.size();
		h.dirBytes = (uint32_t)dir.size();
		std::vector<uint8_t> out;
		out.reserve(sizeof(h) + kindsBlob.size() + dictBlob.size() + gridBlob.size()
			+ state.size() + dir.size() + images.size() * 64);
		auto app = [&](const std::vector<uint8_t>& b) { out.insert(out.end(), b.begin(), b.end()); };
		out.insert(out.end(), (const uint8_t*)&h, (const uint8_t*)&h + sizeof(h));
		app(kindsBlob); app(dictBlob); app(gridBlob); app(state); app(dir);
		for (auto& im : images) app(im);
		return out;
	}

	// ---- row encoding of one segment (shared by train & final) ----
	// pos is in GRID coordinates: k' = (k - gridR) / gridG.
	static void encodeSegRows(Fvc5RowCoder& c, const std::vector<ChartNote>& notes,
		double scale, int64_t& pos, uint64_t gridG, int64_t gridR) {
		const size_t n = notes.size();
		// kid lookup for this note range: c.kinds is sorted, so the id IS the
		// index. One binary search per kind CHANGE (a one-entry cache; charts
		// run long stretches of one kind) replaces the per-segment hash map.
		std::vector<uint32_t>& kid = fvc5_kidScratch;
		kid.resize(n);
		{
			const std::vector<uint64_t>& ks = c.kinds;
			uint64_t lastKw = ~0ull;
			uint32_t lastId = 0;
			for (size_t q = 0; q < n; ++q) {
				const uint64_t kw = chart_kindOf(notes[q]);
				if (kw != lastKw) {
					lastKw = kw;
					lastId = (uint32_t)(std::lower_bound(ks.begin(), ks.end(), kw) - ks.begin());
				}
				kid[q] = lastId;
			}
		}
		const int64_t g = (int64_t)gridG;
		size_t i = 0;
		while (i < n) {
			// One position conversion per note: the raw k decides the row, so
			// the grid divide happens once per row instead of once per note.
			const int64_t kRaw = fvc5_kof(notes[i].pos, scale);
			const int64_t k = (kRaw - gridR) / g;
			size_t j = i + 1;
			while (j < n && (j - i) < 255 && fvc5_kof(notes[j].pos, scale) == kRaw) ++j;
			const int64_t gap = k - pos;
			pos = k;
			fvc5_encodeRow(c, gap, (uint32_t)(j - i), notes.data(), i, j, kid);
			i = j;
		}
	}

	// hash of one note (position as k; duration as exact bits; kind word)
	static uint64_t fvc5_noteHash(const ChartNote& n, double scale) {
		uint64_t h = 0xcbf29ce484222325ull;
		const int64_t k = fvc5_kof(n.pos, scale);
		const uint64_t db = fvc5_dbits(n.dur);
		const uint64_t kw = chart_kindOf(n);
		uint8_t b[24];
		std::memcpy(b, &k, 8);
		std::memcpy(b + 8, &db, 8);
		std::memcpy(b + 16, &kw, 8);
		for (int q = 0; q < 24; ++q) { h ^= b[q]; h *= 0x100000001b3ull; }
		return h;
	}
};

// segments-flavored wrapper (whole-store save path). Walks the segments
// directly: the old form copied every note into one flat vector first
// (24 B/note of RAM plus a full memcpy per save) only to scan positions.
static inline int fvc5_pick_scale_collected(const std::vector<Fvc5File::SegIn>& segs, double maxAbsPos) {
	int need = 0;
	for (const Fvc5File::SegIn& s : segs) for (const ChartNote& n : s.notes) {
		const double d = n.pos;
		if (d == 0.0) continue;
		int e;
		std::frexp(d, &e);
		const int exactNeed = 52 - e;
		if (exactNeed > need) need = exactNeed;
	}
	double m = maxAbsPos > 0 ? maxAbsPos : 1.0;
	int cap = 0;
	std::frexp(m, &cap);
	const int safe = 62 - cap;
	if (need > safe) need = safe;
	if (need < 0) need = 0;
	int E = need;
	int capMax = 62 - cap;
	if (capMax < E) capMax = E;
	for (; E <= capMax; ++E) {
		const double sc = std::ldexp(1.0, E), inv = std::ldexp(1.0, -E);
		bool exact = true;
		for (const Fvc5File::SegIn& s : segs) {
			for (const ChartNote& n : s.notes) {
				if (fvc5_posOf(fvc5_kof(n.pos, sc), inv) != n.pos) { exact = false; break; }
			}
			if (!exact) break;
		}
		if (exact) return E;
	}
	return E;
}
// fvc5_dec.h — FVC5 decode: per-segment streaming + parallel whole-file decode.
// Include AFTER fvc5_codec.h + fvc5_ac.h + fvc5_full.h.

// ---- decode one row stream into notes ----
struct Fvc5Decoder {
	Fvc5RowCoder c;
	std::vector<uint64_t> kinds;
	std::vector<double> durDict;
	int scaleExp = 0;
	double scale = 1.0, invScale = 1.0;
	uint64_t wantHash = 0;
	uint64_t runningHash = 0xcbf29ce484222325ull;
	uint64_t noteCount = 0, taken = 0;
	bool ok = false;
	std::vector<ChartNote> pend;
	size_t pendHead = 0;
	int64_t pos = 0;   // grid coords k'
	uint64_t gridG = 1;
	int64_t gridR = 0;

	// init from an image blob (after the shared header blobs were parsed).
	bool initImage(const uint8_t* p, const uint8_t* end, int scaleExp_,
		const std::vector<uint64_t>& kinds_, const std::vector<double>& durDict_,
		uint64_t noteCount_, uint64_t gridG_, int64_t gridR_) {
		gridG = gridG_; gridR = gridR_;
		scaleExp = scaleExp_;
		scale = std::ldexp(1.0, scaleExp_);
		invScale = std::ldexp(1.0, -scaleExp_);
		kinds = kinds_;
		durDict = durDict_;
		noteCount = noteCount_;
		taken = 0;
		pend.clear(); pendHead = 0;
		c.beginEncode(kinds_, durDict_);   // resets dynamic state + M (cold probs replaced by restore)
		int64_t firstK = 0;
		p = fvc5_geti(p, end, firstK);
		if (!p) return false;
		pos = firstK;
		// 8-byte hash trailer lives at the END of the image
		if ((size_t)(end - p) < 8) return false;
		wantHash = 0;
		for (int i = 0; i < 8; ++i) wantHash |= (uint64_t)(end[-8 + i]) << (8 * i);
		end -= 8;
		c.rc.decInit(p, end);
		ok = true;
		return true;
	}
	// restore warm models (from the file's state block)
	bool restoreState(const uint8_t*& p, const uint8_t* end) {
		return c.M.restore(p, end, kinds.size(), (uint32_t)durDict.size());
	}

	// pull one note
	bool pull(ChartNote& out) {
		if (!ok) return false;
		if (pendHead < pend.size()) { out = pend[pendHead++]; ++taken; return true; }
		if (taken >= noteCount) return false;
		// decode next row fully
		// match predictor state identical to encode
		const uint32_t h = (uint32_t)((c.prevGap * 0x9E3779B97F4A7C15ull
			+ c.prevCount * 0xC2B2AE3D27D4EB4Full
			+ (uint64_t)c.prevKind * 0x165667B19E3779F9ull
			+ (uint64_t)c.prevKind2 * 0x27D4EB2F165667C5ull
			+ (uint64_t)(c.sinceSustain < 7 ? c.sinceSustain : 7)) & (Fvc5RowCoder::MATCH_ROWS - 1));
		int32_t predRow = -1;
		if (c.prevSrc >= 0 && c.prevSrc + 1 < (int32_t)c.rowGap.size())
			predRow = c.prevSrc + 1;
		if (predRow < 0) predRow = c.matchTable[h];
		uint32_t prLen = 0;
		if (predRow >= 0) {
			prLen = (uint32_t)c.rowCnt[(size_t)predRow];
			if (!c.rc.decBit(c.M.matchBit[prLen < 8 ? prLen : 7])) {
				// HIT: gap = prGap + corr; members replayed from the stored row
				const int64_t prGap = (int64_t)c.rowGap[(size_t)predRow];
				const int64_t corr = c.getCorr(c.corrCtx);
				if (corr < -64 || corr > 64) { ok = false; return false; }
				const int64_t gap = prGap + corr;
				pos += gap;
				if (prLen < 1 || prLen > 255 || taken + prLen > noteCount) { ok = false; return false; }
				const size_t prBeg = (size_t)c.rowOff[(size_t)predRow];
				pend.clear(); pendHead = 0;
				for (uint32_t m = 0; m < prLen; ++m) {
					const uint32_t id = (uint32_t)c.rowKinds[prBeg + m];
					if (id >= kinds.size()) { ok = false; return false; }
					const uint64_t du = c.rowDurs[prBeg + m];   // exact duration bits
					ChartNote nn;
					nn.pos = fvc5_posOf((int64_t)pos * (int64_t)gridG + gridR, invScale);
					nn.dur = fvc5_dbits(du);
					const uint64_t kw = kinds[id];
					nn.idx = (uint32_t)(kw >> 32);
					nn.kindLo = (uint32_t)(kw & 0xFFFFFFFFull);
					pend.push_back(nn);
					// hash
					runningHash ^= Fvc5File::fvc5_noteHash(nn, scale);
					runningHash *= 0x100000001b3ull;
					// dynamic state
					if (c.M.kindCount > 1) { c.prevKind2 = c.prevKind; c.prevKind = id; }
					if (du != 0) {
						c.sinceSustain = 0;
						c.prevDurId = c.durIdOfBits(du);
						c.prevDurBits = du;
					}
					else ++c.sinceSustain;
					c.rowKinds.push_back(id);
					c.rowDurs.push_back(du);
				}
				c.rowGap.push_back((uint64_t)(prGap + corr)); c.rowCnt.push_back(prLen);
				c.rowOff.push_back(c.rowKinds.size());
				c.matchTable[h] = (int32_t)c.rowGap.size() - 1;
				c.prevGap = (uint64_t)(prGap + corr); c.prevCount = prLen;
				c.prevSrc = predRow;
				c.prevWasHit = true;
				out = pend[pendHead++]; ++taken;
				return true;
			}
		}
		// MISS: gap chain — zigzag delta from prevGap (see encoder comment)
		int64_t gap = 0;
		{
			const uint32_t gctx = (uint32_t)((c.prevGap == 0 ? 0u : c.prevGap <= 4 ? (uint32_t)c.prevGap : 5u)
				+ (c.prevWasHit ? 6u : 0u));
			if (!c.rc.decBit(c.M.gapSame[gctx])) gap = (int64_t)c.prevGap;
			else {
				if (!c.rc.decBit(c.M.gapIs1[gctx])) gap = (int64_t)c.prevGap + 1;
				else if (!c.rc.decBit(c.M.gapIs0[gctx])) gap = (int64_t)c.prevGap - 1;
				else {
					const uint64_t zz = fvc5_getPlanes(c.rc, c.M);
					const int64_t dv = (int64_t)((zz >> 1) ^ -(int64_t)(zz & 1));
					gap = (int64_t)c.prevGap + dv;
				}
			}
		}
		pos += gap;
		uint32_t count = 0;
		{
			const uint32_t cctx = c.prevCount <= 3 ? (uint32_t)(c.prevCount - 1) : 3u;
			uint64_t cnt;
			if (!c.rc.decBit(c.M.cntSame[cctx])) cnt = c.prevCount;
			else {
				if (!c.rc.decBit(c.M.cntIs1[cctx])) cnt = 1;
				else if (!c.rc.decBit(c.M.cntIs2[cctx])) cnt = 2;
				else if (!c.rc.decBit(c.M.cntIs3[cctx])) cnt = 3;
				else {
					cnt = fvc5_acGetU(c.rc, c.M.cntVar) + 1;
					if (cnt < 4) { ok = false; return false; }
				}
			}
			if (cnt < 1 || cnt > 255) { ok = false; return false; }
			if (taken + cnt > noteCount) { ok = false; return false; }
			count = (uint32_t)cnt;
		}
		pend.clear(); pendHead = 0;
		std::vector<uint32_t> decIds(count);
		std::vector<uint64_t> decDurBits(count);
		for (uint32_t m = 0; m < count; ++m) {
			uint32_t id = 0;
			if (c.M.kindCount > 1) {
				uint16_t* tree = c.M.kindCtx ? &c.M.kind[(size_t)c.prevKind << c.M.kindBits] : &c.M.kind[0];
				uint32_t mm = 1;
				for (int b = c.M.kindBits - 1; b >= 0; --b) {
					const uint32_t bitv = c.rc.decBit(tree[mm]);
					mm = (mm << 1) | bitv;
				}
				id = mm - (1u << c.M.kindBits);
				if (id >= kinds.size()) { ok = false; return false; }
				c.prevKind2 = c.prevKind; c.prevKind = id;
			}
			double dur = 0.0;
			if (c.rc.decBit(c.M.flag[c.sinceSustain < 7 ? c.sinceSustain : 7])) {
				c.sinceSustain = 0;
				dur = c.getDur();
				if (!c.ok) { ok = false; return false; }
			}
			else ++c.sinceSustain;
			decIds[m] = id;
			decDurBits[m] = fvc5_dbits(dur);
		}
		for (uint32_t m = 0; m < count; ++m) {
			ChartNote nn;
			nn.pos = fvc5_posOf((int64_t)pos * (int64_t)gridG + gridR, invScale);
			nn.dur = fvc5_dbits(decDurBits[m]);
			const uint64_t kw = kinds[decIds[m]];
			nn.idx = (uint32_t)(kw >> 32);
			nn.kindLo = (uint32_t)(kw & 0xFFFFFFFFull);
			pend.push_back(nn);
			runningHash ^= Fvc5File::fvc5_noteHash(nn, scale);
			runningHash *= 0x100000001b3ull;
		}
		for (uint32_t m = 0; m < count; ++m) {
			c.rowKinds.push_back(decIds[m]);
			c.rowDurs.push_back(decDurBits[m]);
		}
		c.rowGap.push_back((uint64_t)gap); c.rowCnt.push_back(count);
		c.rowOff.push_back(c.rowKinds.size());
		c.matchTable[h] = (int32_t)c.rowGap.size() - 1;
		c.prevSrc = (int32_t)c.rowGap.size() - 1;
		c.prevWasHit = false;
		c.corrCtx = 7;   // a miss breaks the correction-run context
		c.prevGap = (uint64_t)gap; c.prevCount = count;
		out = pend[pendHead++];
		++taken;
		return true;
	}
	bool consumedAll() { return ok && taken == noteCount && runningHash == wantHash; }
};

// ---- parsed file ----
struct Fvc5Parsed {
	Fvc5Header hdr;          // shared header fields (v3/v4 view)
	uint64_t noteCount = 0;  // the file's total count (64-bit since v5)
	uint16_t ver = 0;        // the file's version (3, 4 or 5)
	std::vector<uint64_t> kinds;
	std::vector<double> durDict;
	uint64_t gridG = 1;
	int64_t gridR = 0;
	std::vector<uint8_t> state;
	struct Dir {
		int64_t startK; uint64_t notes; uint32_t bytes;
		// v4 shard-header constants: bit0 idx, bit1 type, bit2 lane, bit3 dur.
		uint8_t constMask = 0;
		uint32_t constIdx = 0;
		uint32_t constType = 0;
		uint32_t constLane = 0;
		double constDur = 0.0;
	};
	std::vector<Dir> dir;
	const uint8_t* images = nullptr;
	const uint8_t* imagesEnd = nullptr;
	std::vector<uint64_t> imgOff;   // prefix sums of Dir::bytes (one scan at load)
	bool ok = false;
};

static bool fvc5_parse(const uint8_t* data, size_t size, Fvc5Parsed& P) {
	if (size < sizeof(Fvc5Header)) return false;
	std::memcpy(&P.hdr, data, sizeof(P.hdr));
	if (std::memcmp(P.hdr.magic, "FVC5", 4) != 0) return false;
	if (P.hdr.ver != 3 && P.hdr.ver != 4 && P.hdr.ver != 5) return false;
	P.ver = P.hdr.ver;
	const uint8_t* p = nullptr;
	if (P.hdr.ver == 5) {
		// v5: the total count is 64-bit. Same fields, 4 bytes further on.
		if (size < sizeof(Fvc5Header5)) return false;
		Fvc5Header5 h5;
		std::memcpy(&h5, data, sizeof(h5));
		P.hdr.segCount = h5.segCount;
		P.hdr.scaleExp = h5.scaleExp;
		P.hdr.dictBytes = h5.dictBytes;
		P.hdr.stateBytes = h5.stateBytes;
		P.hdr.dirBytes = h5.dirBytes;
		P.noteCount = h5.noteCount;
		P.hdr.noteCount = (uint32_t)h5.noteCount;   // low half, legacy view
		p = data + sizeof(Fvc5Header5);
	}
	else {
		P.noteCount = P.hdr.noteCount;
		p = data + sizeof(Fvc5Header);
	}
	const uint8_t* end = data + size;
	uint64_t kc = 0;
	p = fvc5_getu(p, end, kc);
	if (!p || kc == 0 || kc > 65536 || kc > P.noteCount) return false;
	P.kinds.resize((size_t)kc);
	{
		uint64_t prev = 0;
		for (uint64_t i = 0; i < kc; ++i) {
			uint64_t d = 0;
			p = fvc5_getu(p, end, d);
			if (!p) return false;
			const uint64_t k = prev + d;
			P.kinds[(size_t)i] = k;
			prev = k;
		}
	}
	// duration dictionary
	if ((size_t)(end - p) < P.hdr.dictBytes) return false;
	{
		const uint8_t* dp = p;
		const uint8_t* dend = p + P.hdr.dictBytes;
		uint64_t dc = 0;
		dp = fvc5_getu(dp, dend, dc);
		if (!dp || dc > FVC5_DICT_MAX) return false;
		P.durDict.resize((size_t)dc);
		for (uint64_t i = 0; i < dc; ++i) {
			if ((size_t)(dend - dp) < 8) return false;
			uint64_t b = 0;
			for (int q = 0; q < 8; ++q) b |= (uint64_t)(*dp++) << (8 * q);
			P.durDict[(size_t)i] = fvc5_dbits(b);
		}
		if (dp != dend) return false;
		p = dend;
	}
	uint64_t gG = 0;
	int64_t gR = 0;
	p = fvc5_getu(p, end, gG);
	p = fvc5_geti(p, end, gR);
	if (!p || gG == 0) return false;
	P.gridG = gG;
	P.gridR = gR;
	// state block
	if ((size_t)(end - p) < P.hdr.stateBytes) return false;
	P.state.assign(p, p + P.hdr.stateBytes);
	p += P.hdr.stateBytes;
	// directory
	if ((size_t)(end - p) < P.hdr.dirBytes) return false;
	{
		const uint8_t* dp = p;
		const uint8_t* dend = p + P.hdr.dirBytes;
		uint64_t nseg = 0;
		dp = fvc5_getu(dp, dend, nseg);
		if (!dp || nseg != P.hdr.segCount) return false;
		P.dir.reserve((size_t)nseg);
		int64_t prevStart = 0;
		for (uint64_t i = 0; i < nseg; ++i) {
			int64_t dStart = 0;
			uint64_t notes = 0, bytes = 0;
			dp = fvc5_geti(dp, dend, dStart);
			dp = fvc5_getu(dp, dend, notes);
			dp = fvc5_getu(dp, dend, bytes);
			if (!dp) return false;
			Fvc5Parsed::Dir d;
			d.startK = prevStart + dStart;
			prevStart = d.startK;
			d.notes = notes;
			d.bytes = (uint32_t)bytes;
			if (P.ver >= 4) {
				if (dp >= dend) return false;
				d.constMask = *dp++;
				if (d.constMask & 1u) {
					uint64_t v = 0;
					dp = fvc5_getu(dp, dend, v);
					if (!dp) return false;
					d.constIdx = (uint32_t)v;
				}
				if (d.constMask & 2u) {
					uint64_t v = 0;
					dp = fvc5_getu(dp, dend, v);
					if (!dp) return false;
					d.constType = (uint32_t)v;
				}
				if (d.constMask & 4u) {
					uint64_t v = 0;
					dp = fvc5_getu(dp, dend, v);
					if (!dp) return false;
					d.constLane = (uint32_t)v;
				}
				if (d.constMask & 8u) {
					if ((size_t)(dend - dp) < 8) return false;
					uint64_t b = 0;
					for (int q = 0; q < 8; ++q) b |= (uint64_t)(*dp++) << (8 * q);
					d.constDur = fvc5_dbits(b);
				}
			}
			P.dir.push_back(d);
		}
	}
	p += P.hdr.dirBytes;
	P.images = p;
	P.imagesEnd = end;
	P.imgOff.resize(P.dir.size() + 1);
	P.imgOff[0] = 0;
	for (size_t i = 0; i < P.dir.size(); ++i) P.imgOff[i + 1] = P.imgOff[i] + P.dir[i].bytes;
	uint64_t sum = 0;
	for (auto& d : P.dir) sum += d.notes;
	P.ok = (sum == P.noteCount);
	return P.ok;
}

// ---- decode ONE segment (streaming API for the repo's LRU open/close) ----
static bool fvc5_decodeSeg(const Fvc5Parsed& P, size_t si, std::vector<ChartNote>& out) {
	if (si >= P.dir.size()) return false;
	const auto& d = P.dir[si];
	const uint8_t* ip = P.images;
	const uint64_t off = P.imgOff[si];
	if ((size_t)(P.imagesEnd - ip) < off + d.bytes) return false;
	ip += off;
	Fvc5Decoder dec;
	if (!dec.initImage(ip, ip + d.bytes, P.hdr.scaleExp, P.kinds, P.durDict, d.notes, P.gridG, P.gridR))
		return false;
	{
		const uint8_t* sp = P.state.data();
		if (!dec.restoreState(sp, P.state.data() + P.state.size())) return false;
	}
	out.clear();
	out.reserve(d.notes);
	ChartNote nn;
	while (dec.pull(nn)) {
		// v4 shard-header constants: fields that never change across
		// this segment are restored from the directory entry.
		if (d.constMask & 1u) nn.idx = d.constIdx;
		if (d.constMask & 2u) nn.kindLo = (nn.kindLo & ~0xFFFFFF00u) | ((d.constType & 0xFFFFFFu) << 8);
		if (d.constMask & 4u) nn.kindLo = (nn.kindLo & ~0xFFu) | (d.constLane & 0xFFu);
		if (d.constMask & 8u) nn.dur = d.constDur;
		out.push_back(nn);
	}
	return dec.consumedAll() && out.size() == d.notes;
}

// ---- read ONE segment's FIRST note without decoding the segment ----
// Used at load to give every unit its exact first router key: the
// directory's startK is written in the encoder's router scale, which can
// be stale (a save after a load with a different dyadic scale), so it is
// not safe to compare against chart_keyOfPos without decoding. One init
// + one state restore + one pull per segment is microseconds.
static bool fvc5_firstNote(const Fvc5Parsed& P, size_t si, ChartNote& out) {
	if (si >= P.dir.size()) return false;
	const auto& d = P.dir[si];
	const uint8_t* ip = P.images;
	const uint64_t off = P.imgOff[si];
	if ((size_t)(P.imagesEnd - ip) < off + d.bytes) return false;
	ip += off;
	Fvc5Decoder dec;
	if (!dec.initImage(ip, ip + d.bytes, P.hdr.scaleExp, P.kinds, P.durDict, d.notes, P.gridG, P.gridR))
		return false;
	{
		const uint8_t* sp = P.state.data();
		if (!dec.restoreState(sp, P.state.data() + P.state.size())) return false;
	}
	return dec.pull(out);
}

// ---- whole-file decode: segments are independent -> decode in parallel ----
static bool fvc5_decodeAll(const uint8_t* data, size_t size, std::vector<ChartNote>& out) {
	Fvc5Parsed P;
	if (!fvc5_parse(data, size, P)) return false;
	out.clear();
	out.reserve(P.noteCount);
	if (P.dir.size() == 0) return P.noteCount == 0;
	std::vector<std::vector<ChartNote>> outs(P.dir.size());
	bool allOk = true;
	const int T = chart_threads();
	fvc5_parallel_for(P.dir.size(), T, [&](size_t si) {
		if (!fvc5_decodeSeg(P, si, outs[si])) allOk = false;
	});
	if (!allOk) return false;
	for (auto& v : outs) out.insert(out.end(), v.begin(), v.end());
	return out.size() == P.noteCount;
}

// ============================================================================
// FVC6 — per-second sharded chart container (the revamped format)
// ============================================================================
//
// Layout:
//   file header (64 bytes) | directory (48 bytes per one-second shard) |
//   shard payloads
//
// Shard (one per second, shard key = floor(note.position)):
//   shard header (48 bytes) | block directory (24 bytes per block) |
//   block payloads
//   The shard header carries its own startLane / startType / startIndex: each
//   shard's structure-of-arrays field streams start from their own value.
//
// Block (up to kMaxBlockNotes = 1,047,576 notes; a block also ends when the
// note gap changes strongly — a "major gap change" finalizes the current
// varint compression run and starts a new one with fresh field starts):
//   block header (64 bytes) + SOA streams:
//     lane stream, type stream, index stream, position stream,
//     duration stream, has-duration bit plane, negative-sign bit plane.
//
// Field streams (lane / type / index):
//   A 4-element command holds four per-note increments. Each element is one
//   64-bit word in a double array:
//     +INF (0x7FF0000000000000)          -> increment 0
//     NaN tag | (uint32_t)delta          -> signed 32-bit increment
//   Tags: lane 0x7FF9, type 0x7FFA, index 0x7FFB.
//   So a lane command looks like [NAN][NAN][NAN][NAN], a type command looks
//   like [NAN][NAN][INF][INF], and an index command looks like
//   [INF][INF][INF][INF] when nothing changes. A stream is either raw
//   commands or a command dictionary + varint run-length runs (whichever is
//   smaller). Because commands are deltas from the previous note's value, a
//   repeating lane cycle becomes one dictionary command repeated many times.
//
// Position stream (tick delta + varint):
//   Positions are converted to exact signed integer ticks with a per-block
//   dyadic scale exponent E: tick = llround(pos * 2^E), exact when
//   ldexp((double)tick, -E) == pos. Then tick deltas are non-negative
//   integers. The smallest of these modes is kept:
//     posMode 0: tick-delta dictionary + varint runs (RLE)
//     posMode 1: tick-delta raw varints
//     posMode 2: XOR delta of the stored position doubles + byte-plane
//                shuffle + zstd level-1 frame (used only when the gap
//                residual is small)
//     posMode 3: raw 64-bit stored position doubles
//     posMode 4: zstd level-1 frame of the posMode-0 payload
//     posMode 5: zstd level-1 frame of the posMode-1 payload
//   In the double modes (2/3) the stored position double has its sign bit
//   set to 1 when a duration follows (the duration value is the next entry
//   of the duration stream); a clear sign bit means a tap. The original
//   position sign lives in the negative-sign bit plane. In tick modes the
//   signed tick already carries the sign and the has-duration bit plane
//   marks sustains.
//
// Zstd frames use the vendored real zstd 1.5.7 library at level 1
// (src/underlying/data/chart/zstd).
// ============================================================================

#include <array>
#include <cmath>
#include <map>
#include <unordered_map>

namespace fvc6 {

static constexpr uint16_t kFileVersion = 2;
// A block is one delta-compression run. Its note limit adapts: it starts at
// 2^16 notes, doubles each time a stable delta run reaches the current limit,
// and stops at 2^28 notes. A major gap change closes the run and resets the
// limit. These are the same hard bounds on decode.
static constexpr uint32_t kDeltaLimitStart = 1u << 16; // 65,536 notes
static constexpr uint32_t kDeltaLimitMax = 1u << 28;   // 268,435,456 notes
static constexpr uint32_t kMaxBlockNotes = kDeltaLimitMax;
// Direct XOR+zstd position mode (mode 2) is capped so a window decode never
// has to unwrap a massive plane image. Larger blocks use chunked mode 6.
static constexpr uint32_t kXorDirectMax = 1u << 16;
static constexpr uint32_t kXorChunkNotes = 1u << 16;
static constexpr uint32_t kXorLegacyMax = 1047576u; // pre-adaptive blocks
// Seek checkpoints: fixed-rank snapshots of every stream cursor. The first
// stride keeps mode-6 chunks aligned; the general stride is four chunks.
// Checkpoints are zstd-compressed and appended after the seven streams; the
// reserved header word at offset 60 stores their byte length (0 = old block).
static constexpr uint32_t kSeekStride = kXorChunkNotes * 4u;
static constexpr uint32_t kSeekRecordBytes = 136;
static constexpr size_t kBlockHeaderBytes = 64;
// Lane-mode block (F6L2): one global lane-order stream plus one normal F6B2
// stream set per present lane. The order stream restores the exact note order.
static constexpr uint32_t kLaneBlockMagic = ((uint32_t)'F' | ((uint32_t)'6' << 8)
	| ((uint32_t)'L' << 16) | ((uint32_t)'2' << 24));
static constexpr size_t kLaneBlockHeaderBytes = 64;
static constexpr size_t kLaneBlockEntryBytes = 16;
// Two-part block (F6P2): part 1 holds lanes with gaps over 10 ms; part 2 holds
// spam-only lanes (at least two notes, all lane gaps at most 10 ms). Each part
// is a normal F6B2 block; a small tie-bit stream keeps the exact order of
// equal-position notes from different parts.
static constexpr uint32_t kPartBlockMagic = ((uint32_t)'F' | ((uint32_t)'6' << 8)
	| ((uint32_t)'P' << 16) | ((uint32_t)'2' << 24));
static constexpr size_t kPartBlockHeaderBytes = 32;
static constexpr size_t kPartSeekRecordBytes = 16;
static constexpr double kPartSpamGapSec = 0.010;
// Small tolerance keeps decimal-grid gaps at exactly 10 ms in the spam part.
static constexpr double kPartSpamGapEps = 1e-12;
static constexpr size_t kShardHeaderBytes = 48;
static constexpr size_t kShardDirEntryBytes = 24;
static constexpr size_t kFileHeaderBytes = 64;
static constexpr size_t kFileDirEntryBytes = 48;
static constexpr size_t kMaxSeekRawBytes =
	(((size_t)kMaxBlockNotes - 1) / (size_t)kSeekStride) * (size_t)kSeekRecordBytes;
static constexpr size_t kMaxPartSeekRawBytes =
	(((size_t)kMaxBlockNotes - 1) / (size_t)kSeekStride) * (size_t)kPartSeekRecordBytes;
static constexpr size_t kMaxLaneSeekRecordBytes = 28u + 256u * 4u;
static constexpr size_t kMaxLaneSeekRawBytes =
	(((size_t)kMaxBlockNotes - 1) / (size_t)kSeekStride) * kMaxLaneSeekRecordBytes;

// Cursor scratch capacities sized from the blocks present in a file during
// load, so reads after load do not grow any scratch vector.
struct CursorReserveShape {
	size_t planesBytes = 4096;
	size_t storedChunkNotes = 256;
	size_t zstdChunks = 16;
	size_t laneCount = 2;
	size_t laneSeekBytes = 65536;
	size_t xorChunkEntries = 64;
	size_t fieldDict = 64;
	size_t fieldPre = 64;
	size_t fieldPat = 64;
	size_t rleDict = 64;
	size_t rlePrefix = 64;
	size_t rlePeriod = 64;
};

// Read-only memory mapping helper for standalone tools. The reader itself
// keeps the compressed file bytes in RAM and decodes from that buffer.
class MappedFile {
public:
	MappedFile() = default;
	~MappedFile() { close(); }
	MappedFile(const MappedFile&) = delete;
	MappedFile& operator=(const MappedFile&) = delete;

	bool open(const char* path) {
		close();
		if (!path) return false;
#ifdef _WIN32
		HANDLE f = CreateFileA(path, GENERIC_READ,
			FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
			nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (f == INVALID_HANDLE_VALUE) return false;
		LARGE_INTEGER sz;
		if (!GetFileSizeEx(f, &sz) || sz.QuadPart < 0) { CloseHandle(f); return false; }
		size_ = (size_t)sz.QuadPart;
		if (size_ == 0) { CloseHandle(f); return true; }
		HANDLE m = CreateFileMappingA(f, nullptr, PAGE_READONLY, 0, 0, nullptr);
		if (!m) { CloseHandle(f); size_ = 0; return false; }
		void* p = MapViewOfFile(m, FILE_MAP_READ, 0, 0, 0);
		if (!p) { CloseHandle(m); CloseHandle(f); size_ = 0; return false; }
		file_ = f; map_ = m; data_ = (const uint8_t*)p;
#else
		const int fd = ::open(path, O_RDONLY);
		if (fd < 0) return false;
		struct stat st;
		if (fstat(fd, &st) != 0 || st.st_size < 0) { ::close(fd); return false; }
		size_ = (size_t)st.st_size;
		if (size_ == 0) { ::close(fd); return true; }
		void* p = mmap(nullptr, size_, PROT_READ, MAP_PRIVATE, fd, 0);
		if (p == MAP_FAILED) { ::close(fd); size_ = 0; return false; }
		fd_ = fd; data_ = (const uint8_t*)p;
#endif
		return true;
	}

	void close() {
#ifdef _WIN32
		if (data_) UnmapViewOfFile(data_);
		if (map_) CloseHandle(map_);
		if (file_) CloseHandle(file_);
		data_ = nullptr; map_ = nullptr; file_ = nullptr;
#else
		if (data_ && size_) munmap((void*)data_, size_);
		if (fd_ >= 0) ::close(fd_);
		data_ = nullptr; fd_ = -1;
#endif
		size_ = 0;
	}

	const uint8_t* data() const { return data_; }
	size_t size() const { return size_; }

private:
	const uint8_t* data_ = nullptr;
	size_t size_ = 0;
#ifdef _WIN32
	HANDLE file_ = nullptr;
	HANDLE map_ = nullptr;
#else
	int fd_ = -1;
#endif
};

static constexpr uint64_t kPosInf = 0x7FF0000000000000ull;
static constexpr uint64_t kLaneTag = 0x7FF9000000000000ull;
static constexpr uint64_t kTypeTag = 0x7FFA000000000000ull;
static constexpr uint64_t kIndexTag = 0x7FFB000000000000ull;
static constexpr uint64_t kTagMask = 0xFFFF000000000000ull;
static constexpr uint64_t kSignBit = 0x8000000000000000ull;

static inline uint64_t dbits(double d) {
	uint64_t b = 0;
	std::memcpy(&b, &d, 8);
	return b;
}
static inline double bitsToDouble(uint64_t b) {
	double d = 0.0;
	std::memcpy(&d, &b, 8);
	return d;
}
static inline uint32_t u32At(const uint8_t* p) {
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline uint16_t u16At(const uint8_t* p) {
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}
static inline uint64_t u64At(const uint8_t* p) {
	uint64_t v = 0;
	std::memcpy(&v, p, 8);
	return v;
}
static inline double f64At(const uint8_t* p) {
	return bitsToDouble(u64At(p));
}
static inline void w32At(uint8_t* p, uint32_t v) {
	p[0] = (uint8_t)(v & 0xFF); p[1] = (uint8_t)((v >> 8) & 0xFF);
	p[2] = (uint8_t)((v >> 16) & 0xFF); p[3] = (uint8_t)(v >> 24);
}
static inline void w64At(uint8_t* p, uint64_t v) {
	std::memcpy(p, &v, 8);
}

static inline uint32_t seekStrideForMode(uint8_t posMode) {
	return posMode == 6 ? kXorChunkNotes : kSeekStride;
}

// One compact fixed-size seek checkpoint. Offsets are relative to the start of
// the stream that owns the cursor. Fields unused by a mode stay zero.
struct RleSeekState {
	uint32_t byteOffset = 0, runsLoaded = 0, runRemaining = 0, runId = 0;
};
struct BitSeekState {
	uint32_t byteOffset = 0, runsLoaded = 0, runRemaining = 0;
	uint8_t runBit = 0;
};
struct FieldSeekState {
	uint32_t prev = 0, byteOffset = 0, runsLoaded = 0, runRemaining = 0, runId = 0;
};
struct SeekRecord {
	uint64_t posOrTick = 0; // tick[R-1] for tick modes, double bits of pos[R-1] otherwise
	RleSeekState gap;
	uint32_t durBefore = 0;
	RleSeekState dur;
	FieldSeekState field[3];
	BitSeekState hasDur;
	BitSeekState neg;
};

static void writeSeekRecord(uint8_t* d, const SeekRecord& r) {
	std::memset(d, 0, kSeekRecordBytes);
	w64At(d, r.posOrTick);
	w32At(d + 8, r.gap.byteOffset); w32At(d + 12, r.gap.runsLoaded);
	w32At(d + 16, r.gap.runRemaining); w32At(d + 20, r.gap.runId);
	w32At(d + 24, r.durBefore);
	w32At(d + 28, r.dur.byteOffset); w32At(d + 32, r.dur.runsLoaded);
	w32At(d + 36, r.dur.runRemaining); w32At(d + 40, r.dur.runId);
	for (int i = 0; i < 3; ++i) {
		const FieldSeekState& f = r.field[i];
		uint8_t* fp = d + 44 + (size_t)i * 20;
		w32At(fp, f.prev); w32At(fp + 4, f.byteOffset);
		w32At(fp + 8, f.runsLoaded); w32At(fp + 12, f.runRemaining); w32At(fp + 16, f.runId);
	}
	w32At(d + 104, r.hasDur.byteOffset); w32At(d + 108, r.hasDur.runsLoaded);
	w32At(d + 112, r.hasDur.runRemaining); d[116] = r.hasDur.runBit;
	w32At(d + 120, r.neg.byteOffset); w32At(d + 124, r.neg.runsLoaded);
	w32At(d + 128, r.neg.runRemaining); d[132] = r.neg.runBit;
}

static void readSeekRecord(const uint8_t* d, SeekRecord& r) {
	r.posOrTick = u64At(d);
	r.gap.byteOffset = u32At(d + 8); r.gap.runsLoaded = u32At(d + 12);
	r.gap.runRemaining = u32At(d + 16); r.gap.runId = u32At(d + 20);
	r.durBefore = u32At(d + 24);
	r.dur.byteOffset = u32At(d + 28); r.dur.runsLoaded = u32At(d + 32);
	r.dur.runRemaining = u32At(d + 36); r.dur.runId = u32At(d + 40);
	for (int i = 0; i < 3; ++i) {
		const uint8_t* fp = d + 44 + (size_t)i * 20;
		FieldSeekState& f = r.field[i];
		f.prev = u32At(fp); f.byteOffset = u32At(fp + 4);
		f.runsLoaded = u32At(fp + 8); f.runRemaining = u32At(fp + 12); f.runId = u32At(fp + 16);
	}
	r.hasDur.byteOffset = u32At(d + 104); r.hasDur.runsLoaded = u32At(d + 108);
	r.hasDur.runRemaining = u32At(d + 112); r.hasDur.runBit = d[116];
	r.neg.byteOffset = u32At(d + 120); r.neg.runsLoaded = u32At(d + 124);
	r.neg.runRemaining = u32At(d + 128); r.neg.runBit = d[132];
}

// ---------------------------------------------------------------------------
// Encoding threads: use every hardware thread by default. FVC6_THREADS
// overrides the count for tests or for controlled runs.
// ---------------------------------------------------------------------------
static int fvc6_all_threads() {
	if (const char* e = std::getenv("FVC6_THREADS")) {
		const int v = std::atoi(e);
		if (v > 0 && v <= 256) return v;
	}
	unsigned hc = std::thread::hardware_concurrency();
	if (hc == 0) hc = 4;
	if (hc > 256) hc = 256;
	return (int)hc;
}

// Work-stealing parallel loop with exception propagation. The caller's
// thread participates, so N jobs run on at most `threads` threads total.
template <class F>
static void fvc6_parallel_for(size_t n, int threads, F&& f) {
	if (n == 0) return;
	if (threads <= 1 || n == 1) {
		for (size_t i = 0; i < n; ++i) f(i);
		return;
	}
	std::atomic<size_t> next{ 0 };
	std::atomic<bool> stop{ false };
	std::mutex errMutex;
	std::exception_ptr firstErr;
	auto worker = [&]() {
		try {
			for (;;) {
				if (stop.load(std::memory_order_relaxed)) break;
				const size_t i = next.fetch_add(1, std::memory_order_relaxed);
				if (i >= n) break;
				f(i);
			}
		} catch (...) {
			std::lock_guard<std::mutex> lk(errMutex);
			if (!firstErr) firstErr = std::current_exception();
			stop.store(true, std::memory_order_relaxed);
		}
	};
	const int spawn = (int)std::min<size_t>((size_t)threads - 1, n - 1);
	std::vector<std::thread> ts;
	ts.reserve((size_t)spawn);
	for (int t = 0; t < spawn; ++t) {
		try { ts.emplace_back(worker); } catch (...) { break; }
	}
	worker();
	for (auto& th : ts) th.join();
	if (firstErr) std::rethrow_exception(firstErr);
}

struct ByteWriter {
	std::vector<uint8_t> b;
	void put8(uint8_t v) { b.push_back(v); }
	void put16(uint16_t v) { b.push_back((uint8_t)(v & 0xFF)); b.push_back((uint8_t)(v >> 8)); }
	void put32(uint32_t v) {
		b.push_back((uint8_t)(v & 0xFF)); b.push_back((uint8_t)((v >> 8) & 0xFF));
		b.push_back((uint8_t)((v >> 16) & 0xFF)); b.push_back((uint8_t)(v >> 24));
	}
	void put64(uint64_t v) {
		for (int i = 0; i < 8; ++i) b.push_back((uint8_t)((v >> (8 * i)) & 0xFF));
	}
	void putF64(double d) { put64(dbits(d)); }
	void putVarint(uint64_t v) {
		while (v >= 0x80) { b.push_back((uint8_t)(v | 0x80)); v >>= 7; }
		b.push_back((uint8_t)v);
	}
	void putSVarint(int64_t v) {
		uint64_t z = ((uint64_t)v << 1) ^ (uint64_t)(v >> 63);
		putVarint(z);
	}
	void putBytes(const uint8_t* p, size_t n) { b.insert(b.end(), p, p + n); }
};

struct ByteReader {
	const uint8_t* p = nullptr;
	const uint8_t* end = nullptr;
	bool ok = true;
	ByteReader(const uint8_t* d, size_t n) : p(d), end(d + n) {}
	size_t left() const { return (size_t)(end - p); }
	bool need(size_t n) { if (!ok || left() < n) { ok = false; return false; } return true; }
	uint8_t get8() { if (!need(1)) return 0; return *p++; }
	uint16_t get16() { if (!need(2)) return 0; uint16_t v = u16At(p); p += 2; return v; }
	uint32_t get32() { if (!need(4)) return 0; uint32_t v = u32At(p); p += 4; return v; }
	uint64_t get64() { if (!need(8)) return 0; uint64_t v = u64At(p); p += 8; return v; }
	double getF64() { return bitsToDouble(get64()); }
	uint64_t getVarint() {
		uint64_t v = 0; int shift = 0;
		for (;;) {
			if (!need(1)) return 0;
			uint8_t c = *p++;
			if (shift < 64) v |= (uint64_t)(c & 0x7F) << shift;
			if ((c & 0x80) == 0) return v;
			shift += 7;
			if (shift > 70) { ok = false; return 0; }
		}
	}
	int64_t getSVarint() {
		uint64_t z = getVarint();
		return (int64_t)((z >> 1) ^ (uint64_t)(-(int64_t)(z & 1)));
	}
};

// ---------------------------------------------------------------------------
// Real zstd level-1 frame (vendored zstd 1.5.7).
// ---------------------------------------------------------------------------
static std::vector<uint8_t> zstdWrap(const std::vector<uint8_t>& in) {
	std::vector<uint8_t> out(ZSTD_compressBound(in.size()));
	const size_t n = ZSTD_compress(out.data(), out.size(),
		in.empty() ? (const void*)"" : (const void*)in.data(), in.size(), 1);
	if (ZSTD_isError(n)) {
		out.clear();
		return out;
	}
	out.resize(n);
	return out;
}

// Tick zstd streams in large (checkpointed) blocks are split into independent
// zstd frames over fixed decompressed chunks. Checkpoints store a decompressed
// byte offset; seeking jumps straight to the frame that contains it instead
// of decompressing the whole prefix. Old single-frame tick blocks still decode.
static constexpr uint32_t kTickZstdChunkMagic = 0x435A3646u; // "F6ZC"
static constexpr uint32_t kTickZstdChunkBytes = 1u << 17;
static constexpr int kTickZstdLevel = 7;

static std::vector<uint8_t> zstdWrapChunked(const std::vector<uint8_t>& in) {
	if (in.empty() || kTickZstdChunkBytes == 0) return {};
	const size_t chunks = (in.size() + kTickZstdChunkBytes - 1) / kTickZstdChunkBytes;
	if (chunks == 0 || chunks > UINT32_MAX) return {};
	ZSTD_CCtx* cctx = ZSTD_createCCtx();
	if (!cctx) return {};
	struct Part { std::vector<uint8_t> frame; uint32_t raw = 0; };
	std::vector<Part> parts;
	parts.reserve(chunks);
	std::vector<uint8_t> buf;
	bool ok = true;
	for (size_t off = 0; off < in.size(); off += kTickZstdChunkBytes) {
		const size_t len = std::min<size_t>(kTickZstdChunkBytes, in.size() - off);
		const size_t cap = ZSTD_compressBound(len);
		if (buf.size() < cap) buf.resize(cap);
		const size_t n = ZSTD_compressCCtx(cctx, buf.data(), buf.size(), in.data() + off, len, kTickZstdLevel);
		if (ZSTD_isError(n) || n > UINT32_MAX || len > UINT32_MAX) { ok = false; break; }
		Part p; p.raw = (uint32_t)len; p.frame.assign(buf.data(), buf.data() + n);
		parts.push_back(std::move(p));
	}
	ZSTD_freeCCtx(cctx);
	if (!ok) return {};
	uint64_t total = 8ull + (uint64_t)chunks * 8ull;
	for (const auto& p : parts) total += p.frame.size();
	if (total > UINT32_MAX) return {};
	ByteWriter w;
	w.put32(kTickZstdChunkMagic);
	w.put32((uint32_t)chunks);
	for (const auto& p : parts) {
		w.put32((uint32_t)p.frame.size());
		w.put32(p.raw);
	}
	for (const auto& p : parts) w.putBytes(p.frame.data(), p.frame.size());
	return w.b;
}

// Checkpoint tables get a zstd content checksum so damaged records are
// rejected before any cursor state is restored.
static std::vector<uint8_t> zstdWrapChecksum(const std::vector<uint8_t>& in) {
	ZSTD_CCtx* c = ZSTD_createCCtx();
	if (!c) return {};
	std::vector<uint8_t> out(ZSTD_compressBound(in.size()));
	bool ok = true;
	if (ZSTD_isError(ZSTD_CCtx_setParameter(c, ZSTD_c_compressionLevel, 1))) ok = false;
	if (ok && ZSTD_isError(ZSTD_CCtx_setParameter(c, ZSTD_c_checksumFlag, 1))) ok = false;
	size_t n = 0;
	if (ok) {
		n = ZSTD_compress2(c, out.data(), out.size(),
			in.empty() ? (const void*)"" : (const void*)in.data(), in.size());
		if (ZSTD_isError(n)) ok = false;
	}
	ZSTD_freeCCtx(c);
	if (!ok) { out.clear(); return out; }
	out.resize(n);
	return out;
}

// One decode context per thread, created during load and reused for every
// seek-table frame. ZSTD_decompress() would allocate and free a context on
// each call (bounds, random point reads, and time-source opens).
static ZSTD_DCtx* zstdDecodeCtx() {
	struct Holder {
		ZSTD_DCtx* ctx = nullptr;
		~Holder() { if (ctx) ZSTD_freeDCtx(ctx); }
	};
	static thread_local Holder h;
	if (!h.ctx) h.ctx = ZSTD_createDCtx();
	return h.ctx;
}
static void zstdWarmDecodeCtx() { (void)zstdDecodeCtx(); }

static bool zstdUnwrap(const uint8_t* data, size_t n, std::vector<uint8_t>& out,
	size_t maxOut = ((size_t)1 << 30)) {
	out.clear();
	if (!data || n < 4) return false;
	const size_t frameSize = ZSTD_findFrameCompressedSize(data, n);
	if (ZSTD_isError(frameSize) || frameSize != n) return false;
	const unsigned long long fcs = ZSTD_getFrameContentSize(data, n);
	if (fcs == ZSTD_CONTENTSIZE_ERROR || fcs == ZSTD_CONTENTSIZE_UNKNOWN) return false;
	// Check the caller's bound before allocating, so a small malformed frame
	// that claims a huge output cannot force a large allocation.
	if (fcs > (unsigned long long)maxOut) return false;
	if (fcs > (1ull << 31)) return false;
	ZSTD_DCtx* dctx = zstdDecodeCtx();
	if (!dctx) { out.clear(); return false; }
	out.resize((size_t)fcs);
	uint8_t dummy = 0;
	const size_t r = ZSTD_decompressDCtx(dctx, out.empty() ? &dummy : out.data(),
		out.size(), data, n);
	if (ZSTD_isError(r) || r != fcs) {
		out.clear();
		return false;
	}
	return true;
}

// ---------------------------------------------------------------------------
// Bit planes (LSB first).
// ---------------------------------------------------------------------------
static std::vector<uint8_t> packBits(const std::vector<uint8_t>& bits) {
	std::vector<uint8_t> out;
	out.assign((bits.size() + 7) / 8, 0);
	for (size_t i = 0; i < bits.size(); ++i)
		if (bits[i]) out[i >> 3] |= (uint8_t)(1u << (i & 7));
	return out;
}

// Bit planes are stored raw (ceil(n/8) bytes) or compressed when that is
// strictly smaller: tag 0 = a repeating bit period (<= 64 bits), tag 1 =
// alternating run lengths. The raw length is unambiguous because a
// compressed plane is only used when it is shorter than ceil(n/8).
static inline uint64_t loadBitWord64(const uint8_t* raw, size_t rawBytes, size_t bitPos) {
	const size_t byte = bitPos >> 3;
	const unsigned shift = (unsigned)(bitPos & 7u);
	uint64_t v = 0;
	if (byte < rawBytes) {
		const size_t avail = rawBytes - byte;
		if (avail >= 8) std::memcpy(&v, raw + byte, 8);
		else for (size_t k = 0; k < avail; ++k) v |= (uint64_t)raw[byte + k] << (8 * k);
	}
	if (shift != 0) {
		const uint64_t hi = (byte + 8 < rawBytes) ? (uint64_t)raw[byte + 8] : 0ull;
		v = (v >> shift) | (hi << (64 - shift));
	}
	return v;
}

static bool bitPeriodMatches(const std::vector<uint8_t>& raw, size_t n, size_t p) {
	if (p == 0 || p > n) return false;
	const uint8_t* rp = raw.data();
	const size_t rb = raw.size();
	const size_t total = n - p;
	size_t done = 0;
	while (done < total) {
		size_t take = total - done;
		if (take > 64) take = 64;
		uint64_t a = loadBitWord64(rp, rb, done);
		uint64_t b = loadBitWord64(rp, rb, done + p);
		if (take < 64) {
			const uint64_t mask = (1ull << take) - 1ull;
			a &= mask; b &= mask;
		}
		if (a != b) return false;
		done += take;
	}
	return true;
}

static bool encodeBitPlane(const std::vector<uint8_t>& bits, std::vector<uint8_t>& out) {
	const size_t n = bits.size();
	const std::vector<uint8_t> raw = packBits(bits);
	const size_t rawBytes = raw.size();
	if (n == 0) { out.clear(); return true; }
	std::vector<uint8_t> best = raw;
	// Periodic bits (e.g. a duration every 8th note, or all zeros/ones).
	{
		int bestP = 0;
		const size_t maxP = n < 64 ? n : 64;
		for (size_t p = 1; p <= maxP; ++p) {
			if (bitPeriodMatches(raw, n, p)) { bestP = (int)p; break; }
		}
		if (bestP > 0) {
			std::vector<uint8_t> pat((size_t)(bestP + 7) / 8, 0);
			for (int i = 0; i < bestP; ++i)
				if (bits[(size_t)i]) pat[(size_t)i >> 3] |= (uint8_t)(1u << (i & 7));
			std::vector<uint8_t> cand;
			cand.reserve(2 + pat.size());
			cand.push_back(0);
			cand.push_back((uint8_t)bestP);
			cand.insert(cand.end(), pat.begin(), pat.end());
			if (cand.size() < best.size()) best.swap(cand);
		}
	}
	// Alternating run lengths.
	{
		ByteWriter w;
		w.put8(1);
		w.put8(bits[0] ? 1 : 0);
		std::vector<uint64_t> runs;
		for (size_t i = 0; i < n; ) {
			size_t j = i + 1;
			while (j < n && (bits[j] != 0) == (bits[i] != 0)) ++j;
			runs.push_back((uint64_t)(j - i));
			i = j;
		}
		w.putVarint(runs.size());
		for (uint64_t r : runs) w.putVarint(r);
		if (w.b.size() < best.size()) best.swap(w.b);
	}
	if (best.size() >= rawBytes) out = raw;
	else out.swap(best);
	return true;
}

static bool decodeBitPlane(const uint8_t* p, size_t len, size_t n, std::vector<uint8_t>& out);

// ---------------------------------------------------------------------------
// 4-element field command streams (lane / type / index increments).
// ---------------------------------------------------------------------------
static inline uint64_t fieldElem(uint64_t tag, int32_t delta) {
	if (delta == 0) return kPosInf;
	return tag | (uint64_t)(uint32_t)delta;
}
static inline bool fieldDelta(uint64_t w, uint64_t tag, int32_t& out) {
	if (w == kPosInf) { out = 0; return true; }
	if ((w & kTagMask) == tag) { out = (int32_t)(uint32_t)(w & 0xFFFFFFFFu); return true; }
	return false;
}

// Find the smallest (prefix, period) pair such that ids[] is periodic with
// period p after the prefix. A period p works from prefix sOff iff every
// ids[i] == ids[i-p] for i >= sOff+p, so only the last mismatch matters.
template <class T>
static bool findBestPeriod(const std::vector<T>& ids, int& bestP, size_t& bestS) {
	const size_t n = ids.size();
	bestP = 0; bestS = 0;
	if (n == 0) return false;
	const size_t maxP = n < 16 ? n : 16;
	const size_t maxS = n < 33 ? n : 32;
	size_t bestCost = (size_t)-1;
	for (size_t p = 1; p <= maxP; ++p) {
		if (p >= bestCost) break;
		size_t lastMis = p - 1;
		for (size_t i = n; i > p; ) {
			--i;
			if (ids[i] != ids[i - p]) { lastMis = i; break; }
		}
		const size_t sOff = lastMis >= p ? lastMis - p + 1 : 0;
		if (sOff > maxS || sOff + p > n) continue;
		const size_t cost = sOff + p;
		if (cost < bestCost) { bestCost = cost; bestP = (int)p; bestS = sOff; }
	}
	return bestP > 0;
}

struct FieldStreamBuilder {
	std::vector<std::array<uint64_t, 4>> dict;
	std::unordered_map<uint64_t, std::vector<uint32_t>> buckets;
	bool useBuckets = false;
	std::vector<uint32_t> ids;
	uint64_t lastC[4] = { 0, 0, 0, 0 };
	uint32_t lastFound = UINT32_MAX;

	void init(size_t cc) { ids.resize(cc); dict.clear(); buckets.clear(); useBuckets = false; lastFound = UINT32_MAX; }

	void addCommand(size_t i, const uint64_t c[4]) {
		uint32_t found = UINT32_MAX;
		if (lastFound != UINT32_MAX && c[0] == lastC[0] && c[1] == lastC[1]
				&& c[2] == lastC[2] && c[3] == lastC[3]) {
			found = lastFound;
		} else {
			if (!useBuckets) {
				for (uint32_t cand = 0; cand < (uint32_t)dict.size(); ++cand) {
					const auto& de = dict[cand];
					if (de[0] == c[0] && de[1] == c[1] && de[2] == c[2] && de[3] == c[3]) {
						found = cand; break;
					}
				}
				if (found == UINT32_MAX) {
					found = (uint32_t)dict.size();
					dict.push_back({ c[0], c[1], c[2], c[3] });
					if (dict.size() > 16) {
						useBuckets = true;
						buckets.reserve(dict.size() * 2);
						for (uint32_t k = 0; k < (uint32_t)dict.size(); ++k) {
							uint64_t hh = 1469598103934665603ull;
							for (int e = 0; e < 4; ++e) { hh ^= dict[k][(size_t)e]; hh *= 1099511628211ull; }
							buckets[hh].push_back(k);
						}
					}
				}
			} else {
				uint64_t h = 1469598103934665603ull;
				for (int e = 0; e < 4; ++e) { h ^= c[e]; h *= 1099511628211ull; }
				auto& bucket = buckets[h];
				for (uint32_t cand : bucket) {
					const auto& de = dict[cand];
					if (de[0] == c[0] && de[1] == c[1] && de[2] == c[2] && de[3] == c[3]) { found = cand; break; }
				}
				if (found == UINT32_MAX) {
					found = (uint32_t)dict.size();
					dict.push_back({ c[0], c[1], c[2], c[3] });
					bucket.push_back(found);
				}
			}
			lastFound = found;
			lastC[0] = c[0]; lastC[1] = c[1]; lastC[2] = c[2]; lastC[3] = c[3];
		}
		ids[i] = found;
	}

	std::vector<uint8_t> finish() {
		const size_t cc = ids.size();
		std::vector<std::pair<uint32_t, uint32_t>> runs;
		for (size_t i = 0; i < cc; ) {
			size_t j = i + 1;
			while (j < cc && ids[j] == ids[i]) ++j;
			runs.push_back({ ids[i], (uint32_t)(j - i) });
			i = j;
		}
		ByteWriter dw;
		dw.put8(1);
		dw.putVarint(dict.size());
		for (const auto& d : dict) { dw.put64(d[0]); dw.put64(d[1]); dw.put64(d[2]); dw.put64(d[3]); }
		dw.putVarint(runs.size());
		for (const auto& r : runs) { dw.putVarint(r.first); dw.putVarint((uint64_t)r.second - 1); }
		// Mode 2: dictionary + a repeating command period with a short prefix
		// (e.g. a lane cycle, or one opening command followed by a 2-command cycle).
		ByteWriter pw;
		int bestP = 0; size_t bestS = 0;
		if (findBestPeriod(ids, bestP, bestS)) {
			pw.put8(2);
			pw.putVarint(dict.size());
			for (const auto& d : dict) { pw.put64(d[0]); pw.put64(d[1]); pw.put64(d[2]); pw.put64(d[3]); }
			pw.putVarint((uint64_t)bestS);
			for (size_t k = 0; k < bestS; ++k) pw.putVarint(ids[k]);
			pw.putVarint((uint64_t)bestP);
			for (int k = 0; k < bestP; ++k) pw.putVarint(ids[bestS + (size_t)k]);
		}
		const size_t rawSize = 1 + cc * 32;
		const std::vector<uint8_t>* best = nullptr;
		if (dw.b.size() < rawSize) best = &dw.b;
		if (!pw.b.empty() && pw.b.size() < (best ? best->size() : rawSize)) best = &pw.b;
		if (best) return *best;
		// Raw form: 4 little-endian 64-bit command words per command.
		std::vector<uint8_t> rawOut(rawSize, 0);
		uint8_t* dst = rawOut.data() + 1;
		for (size_t i = 0; i < cc; ++i) {
			const auto& d = dict[ids[i]];
			for (int e = 0; e < 4; ++e) {
				const uint64_t word = d[(size_t)e];
				uint8_t* p = dst + (i * 4 + (size_t)e) * 8;
				for (int b = 0; b < 8; ++b) p[b] = (uint8_t)(word >> (8 * b));
			}
		}
		return rawOut;
	}
};

static std::vector<uint8_t> encodeFieldStream(const std::vector<uint32_t>& vals, uint32_t startVal, uint64_t tag) {
	const size_t n = vals.size();
	const size_t cc = (n + 3) / 4;
	FieldStreamBuilder b;
	b.init(cc);
	uint32_t prev = startVal;
	for (size_t i = 0; i < cc; ++i) {
		uint64_t c[4] = { kPosInf, kPosInf, kPosInf, kPosInf };
		const size_t base = i * 4;
		for (int e = 0; e < 4; ++e) {
			const size_t j = base + (size_t)e;
			if (j >= n) break;
			const uint32_t cur = vals[j];
			const int32_t d = (int32_t)(cur - prev);
			prev = cur;
			c[e] = fieldElem(tag, d);
		}
		b.addCommand(i, c);
	}
	return b.finish();
}

static void encodeFieldStreamsDirect(const ChartNote* notes, size_t n,
		uint32_t startLane, uint32_t startType, uint32_t startIndex,
		std::vector<uint8_t>& laneOut, std::vector<uint8_t>& typeOut, std::vector<uint8_t>& indexOut) {
	const size_t cc = (n + 3) / 4;
	FieldStreamBuilder L, T, I;
	L.init(cc); T.init(cc); I.init(cc);
	uint32_t prevL = startLane, prevT = startType, prevI = startIndex;
	for (size_t i = 0; i < cc; ++i) {
		uint64_t cl[4] = { kPosInf, kPosInf, kPosInf, kPosInf };
		uint64_t ct[4] = { kPosInf, kPosInf, kPosInf, kPosInf };
		uint64_t ci[4] = { kPosInf, kPosInf, kPosInf, kPosInf };
		const size_t base = i * 4;
		for (int e = 0; e < 4; ++e) {
			const size_t j = base + (size_t)e;
			if (j >= n) break;
			const ChartNote& nt = notes[j];
			const uint32_t lv = chart_laneOf(nt);
			cl[e] = fieldElem(kLaneTag, (int32_t)(lv - prevL)); prevL = lv;
			const uint32_t tv = chart_typeOf(nt);
			ct[e] = fieldElem(kTypeTag, (int32_t)(tv - prevT)); prevT = tv;
			const uint32_t iv = nt.idx;
			ci[e] = fieldElem(kIndexTag, (int32_t)(iv - prevI)); prevI = iv;
		}
		L.addCommand(i, cl); T.addCommand(i, ct); I.addCommand(i, ci);
	}
	laneOut = L.finish();
	typeOut = T.finish();
	indexOut = I.finish();
}

static bool decodeFieldStream(const uint8_t* p, size_t len, size_t n, uint32_t startVal,
	uint64_t tag, std::vector<uint32_t>& out);

// ---------------------------------------------------------------------------
// Block encoding.
// ---------------------------------------------------------------------------
static inline bool isTickPosMode(uint8_t m) {
	return m == 0 || m == 1 || m == 4 || m == 5;
}

static bool calcTickGaps(const ChartNote* notes, size_t n, double maxAbs, int& outE,
		int64_t& firstTick, std::vector<uint64_t>& gaps) {
	gaps.clear();
	if (n > 1) gaps.resize(n - 1);
	int e = 0;
	if (maxAbs > 0.0) std::frexp(maxAbs, &e);
	int E = 61 - e;
	if (E < 0) E = 0;
	if (E > 62) E = 62;
	for (; E <= 62; ++E) {
		const double scale = std::ldexp(1.0, E);
		const double invScale = std::ldexp(1.0, -E);
		bool ok = true;
		int64_t prev = 0;
		size_t gi = 0;
		for (size_t i = 0; i < n; ++i) {
			const double pos = notes[i].pos;
			if (pos == 0.0 && std::signbit(pos)) { ok = false; break; }
			const double scaled = pos * scale;
			if (!(std::fabs(scaled) < 9.0e18)) { ok = false; break; }
			// A valid scaling makes scaled an exact integer; truncation is then
			// exact and the check below rejects any fractional value.
			const int64_t k = (int64_t)scaled;
			if ((double)k * invScale != pos) { ok = false; break; }
			if (i == 0) {
				firstTick = k;
				prev = k;
			} else {
				if (k < prev) { ok = false; break; }
				gaps[gi++] = (uint64_t)k - (uint64_t)prev;
				prev = k;
			}
		}
		if (ok) { outE = E; return true; }
	}
	gaps.clear();
	return false;
}

static bool encodeGapDictRle(const std::vector<uint64_t>& gaps, std::vector<uint8_t>& out,
		std::vector<RleSeekState>* cpStates = nullptr, size_t cpStride = 0) {
	const size_t n = gaps.size();
	// Small dictionaries (the common case) use a linear lookup and avoid
	// hashing millions of gaps. Larger ones switch to a hash map. The period
	// search works directly on the gap values, so no full ids array is needed.
	std::vector<uint64_t> dict;
	std::unordered_map<uint64_t, uint32_t> map;
	bool useMap = false;
	uint32_t firstIds[64];
	ByteWriter runData;
	runData.b.reserve(n + 64);
	size_t runCount = 0;
	uint32_t runId = 0;
	size_t runStart = 0;
	uint32_t lastId = UINT32_MAX;
	uint64_t lastGap = 0;
	size_t cpCount = 0;
	if (cpStates) {
		if (cpStride == 0) return false;
		cpCount = (n + 1 > 0 ? n / cpStride : 0);
		cpStates->assign(cpCount, RleSeekState());
	}
	std::vector<RleSeekState> cpTmp(cpCount);
	size_t cpNext = 0;
	bool cpOk = true;
	auto closeRun = [&](size_t runEnd) {
		runData.putVarint(runId);
		runData.putVarint((uint64_t)(runEnd - runStart - 1));
		++runCount;
		if (cpCount > 0) {
			const uint64_t offAfter = (uint64_t)runData.b.size();
			while (cpNext < cpCount) {
				const uint64_t target = (uint64_t)(cpNext + 1) * (uint64_t)cpStride - 1;
				if (target > runEnd) break;
				if (target <= runStart) { cpOk = false; return; }
				const uint64_t rem = (uint64_t)runEnd - target;
				if (offAfter > UINT32_MAX || runCount > UINT32_MAX
						|| rem > UINT32_MAX || runId > UINT32_MAX) { cpOk = false; return; }
				cpTmp[cpNext].byteOffset = (uint32_t)offAfter;
				cpTmp[cpNext].runsLoaded = (uint32_t)runCount;
				cpTmp[cpNext].runRemaining = (uint32_t)rem;
				cpTmp[cpNext].runId = runId;
				++cpNext;
			}
		}
	};
	for (size_t i = 0; i < n; ++i) {
		const uint64_t g = gaps[i];
		uint32_t found = UINT32_MAX;
		if (lastId != UINT32_MAX && g == lastGap) {
			found = lastId;
		} else if (!useMap) {
			for (uint32_t k = 0; k < (uint32_t)dict.size(); ++k) {
				if (dict[k] == g) { found = k; break; }
			}
			if (found == UINT32_MAX) {
				found = (uint32_t)dict.size();
				dict.push_back(g);
				if (dict.size() > 8) {
					useMap = true;
					map.reserve(dict.size() * 2);
					for (uint32_t k = 0; k < (uint32_t)dict.size(); ++k) map.emplace(dict[k], k);
				}
			}
		} else {
			auto it = map.find(g);
			if (it == map.end()) {
				found = (uint32_t)dict.size();
				dict.push_back(g);
				map.emplace(g, found);
			} else found = it->second;
		}
		if (i < 64) firstIds[i] = found;
		lastId = found; lastGap = g;
		if (i == 0) {
			runId = found;
			runStart = 0;
		} else if (found != runId) {
			closeRun(i);
			runId = found;
			runStart = i;
		}
	}
	if (n > 0) {
		closeRun(n);
	}
	if (!cpOk || cpNext != cpCount) return false;
	// Common dictionary prefix.
	ByteWriter prefix;
	prefix.putVarint(dict.size());
	for (uint64_t d : dict) prefix.putVarint(d);
	// Sub-mode 0: runs of a dictionary index.
	ByteWriter w0;
	w0.b.reserve(prefix.b.size() + 16 + runData.b.size());
	w0.putBytes(prefix.b.data(), prefix.b.size());
	w0.putVarint(0);
	w0.putVarint(runCount);
	w0.putBytes(runData.b.data(), runData.b.size());
	// Sub-mode 1: a repeating dictionary-index period with an optional prefix.
	ByteWriter w1;
	int bestP = 0; size_t bestS = 0;
	const bool have1 = findBestPeriod(gaps, bestP, bestS);
	if (have1) {
		w1.putBytes(prefix.b.data(), prefix.b.size());
		w1.putVarint(1);
		w1.putVarint((uint64_t)bestS);
		for (size_t k = 0; k < bestS; ++k) w1.putVarint(firstIds[k]);
		w1.putVarint((uint64_t)bestP);
		for (int k = 0; k < bestP; ++k) w1.putVarint(firstIds[bestS + (size_t)k]);
	}
	const bool useW1 = have1 && w1.b.size() < w0.b.size();
	if (cpStates && !useW1) {
		const uint64_t runBase = (uint64_t)w0.b.size() - (uint64_t)runData.b.size();
		for (size_t k = 0; k < cpCount; ++k) {
			const uint64_t off = (uint64_t)cpTmp[k].byteOffset + runBase;
			if (off > UINT32_MAX) return false;
			RleSeekState st = cpTmp[k];
			st.byteOffset = (uint32_t)off;
			(*cpStates)[k] = st;
		}
	}
	if (useW1) out.swap(w1.b);
	else out.swap(w0.b);
	return true;
}

static bool decodeGapDictRle(const uint8_t* p, size_t len, size_t count, std::vector<uint64_t>& out);

static bool encodeDurStream(const std::vector<double>& durs, std::vector<uint8_t>& out) {
	// durs contains only notes that have a duration (> 0).
	if (durs.empty()) { out.clear(); return true; }
	std::vector<uint64_t> bits(durs.size());
	for (size_t i = 0; i < durs.size(); ++i) bits[i] = dbits(durs[i]);
	return encodeGapDictRle(bits, out);
}


static std::vector<uint8_t> encodePositionXorZstdRange(const uint64_t* storedBits, size_t n) {
	std::vector<uint8_t> planes(n * 8, 0);
	uint64_t prev = 0;
	for (size_t i = 0; i < n; ++i) {
		const uint64_t x = storedBits[i] ^ prev;
		prev = storedBits[i];
		for (int b = 0; b < 8; ++b) planes[(size_t)b * n + i] = (uint8_t)((x >> (8 * b)) & 0xFF);
	}
	return zstdWrap(planes);
}

static std::vector<uint8_t> encodePositionXorZstd(const std::vector<uint64_t>& storedBits) {
	return encodePositionXorZstdRange(storedBits.data(), storedBits.size());
}

static bool decodePositionXorZstd(const uint8_t* p, size_t len, size_t n,
		std::vector<uint64_t>& storedBits, std::vector<uint8_t>* scratch = nullptr) {
	if (n > ((size_t)-1) / 8) return false;
	const size_t expected = n * 8;
	std::vector<uint8_t> localPlanes;
	std::vector<uint8_t>& planes = scratch ? *scratch : localPlanes;
	if (!zstdUnwrap(p, len, planes, expected)) return false;
	if (planes.size() != expected) return false;
	storedBits.resize(n);
	uint64_t prev = 0;
	for (size_t i = 0; i < n; ++i) {
		uint64_t x = 0;
		for (int b = 0; b < 8; ++b) x |= (uint64_t)planes[(size_t)b * n + i] << (8 * b);
		prev ^= x;
		storedBits[i] = prev;
	}
	return true;
}

// Chunked XOR+zstd (mode 6). Large non-tick blocks split the byte-plane
// stream into fixed note chunks, each with its own zstd frame. A window
// decode then unwraps only the chunks that overlap the window.
// Layout: uint32 chunkNotes, uint32 chunkCount, uint32 frameSize[chunkCount],
// then the zstd frames. XOR resets at each chunk boundary.
static std::vector<uint8_t> encodePositionXorZstdChunked(const std::vector<uint64_t>& storedBits, int threads = 1) {
	const size_t n = storedBits.size();
	if (n == 0) return zstdWrap({});
	const size_t chunkCount = (n + kXorChunkNotes - 1) / kXorChunkNotes;
	if (chunkCount == 0 || chunkCount > 0xFFFFFFFFull) return {};
	std::vector<std::vector<uint8_t>> frames(chunkCount);
	std::atomic<bool> failed{ false };
	auto compressChunk = [&](size_t c) {
		const size_t off = c * (size_t)kXorChunkNotes;
		const size_t len = std::min<size_t>((size_t)kXorChunkNotes, n - off);
		std::vector<uint8_t> f = encodePositionXorZstdRange(storedBits.data() + off, len);
		if (f.empty() || f.size() > 0xFFFFFFFFull) { failed.store(true, std::memory_order_relaxed); return; }
		frames[c] = std::move(f);
	};
	if (threads <= 1 || chunkCount <= 1) {
		for (size_t c = 0; c < chunkCount; ++c) compressChunk(c);
	} else {
		const int use = std::min<int>(threads, (int)std::min<size_t>(chunkCount, 1024));
		fvc6_parallel_for(chunkCount, use, compressChunk);
	}
	if (failed.load(std::memory_order_relaxed)) return {};
	ByteWriter w;
	w.put32(kXorChunkNotes);
	w.put32((uint32_t)chunkCount);
	for (const auto& f : frames) w.put32((uint32_t)f.size());
	for (const auto& f : frames) w.putBytes(f.data(), f.size());
	return w.b;
}

struct SeekCheckpointHints {
	std::vector<RleSeekState> gap;
	std::vector<int64_t> tick;
	std::vector<uint32_t> durBefore;
	uint32_t durTotal = 0;
};
static bool appendSeekCheckpoints(std::vector<uint8_t>& block, const SeekCheckpointHints* hints = nullptr);
#ifdef CHART_FILE_TEST
static std::atomic<uint64_t> g_testDurHintFastCount{ 0 };
#endif

static std::vector<uint8_t> encodeBlockFlat(const ChartNote* notes, size_t n, int innerThreads) {
	const uint32_t startLane = chart_laneOf(notes[0]);
	const uint32_t startType = chart_typeOf(notes[0]);
	const uint32_t startIndex = notes[0].idx;
	const bool fuseFields = innerThreads <= 1;
	std::vector<uint32_t> lanes, types, idxs;
	if (!fuseFields) { lanes.resize(n); types.resize(n); idxs.resize(n); }
	std::vector<double> durs;
	bool anyDur = false, anyNeg = false;
	double maxAbs = 0.0, sumGap = 0.0, minGap = 0.0, maxGap = 0.0;
	double prevPos = 0.0;
	for (size_t i = 0; i < n; ++i) {
		if (!fuseFields) {
			lanes[i] = chart_laneOf(notes[i]);
			types[i] = chart_typeOf(notes[i]);
			idxs[i] = notes[i].idx;
		}
		const double pos = notes[i].pos;
		const double a = std::fabs(pos);
		if (a > maxAbs) maxAbs = a;
		if (notes[i].dur > 0.0) { durs.push_back(notes[i].dur); anyDur = true; }
		if (std::signbit(pos)) anyNeg = true;
		if (i > 0) {
			const double gap = pos - prevPos;
			sumGap += gap;
			if (i == 1) { minGap = gap; maxGap = gap; }
			else { if (gap < minGap) minGap = gap; if (gap > maxGap) maxGap = gap; }
		}
		prevPos = pos;
	}

	int E = 0;
	int64_t firstTick = 0;
	std::vector<uint64_t> gaps;
	std::vector<RleSeekState> gapCpStates;
	const bool exactTicks = calcTickGaps(notes, n, maxAbs, E, firstTick, gaps);

	// Position stream candidates.
	uint8_t posMode = 3;
	std::vector<uint8_t> posStream;

	// Tick candidates are built before the parallel stream jobs so the zstd
	// frames can be compressed on separate threads from the field streams.
	bool haveTickCand = false;
	std::vector<uint8_t> tickA0, tickRaw;
	if (exactTicks) {
		if (gaps.empty()) {
			posStream.clear(); posMode = 1;
		} else {
			const size_t cpCount = n > kSeekStride ? ((uint64_t)n - 1) / kSeekStride : 0;
			encodeGapDictRle(gaps, tickA0, cpCount ? &gapCpStates : nullptr, kSeekStride);
			haveTickCand = true;
		}
	}
	// XOR + byte shuffle + zstd: only when the gap residual is small.
	bool xorAllowed = false;
	if (n >= 2) {
		const double mean = sumGap / (double)(n - 1);
		const double residual = std::max(0.0, std::max(maxGap - mean, mean - minGap));
		xorAllowed = mean > 0.0 && residual <= mean * 0.05 + 1e-12;
	} else if (n == 1) {
		xorAllowed = true;
	}

	std::vector<uint8_t> laneStream, typeStream, indexStream, durStream, zdict, zraw, xorCand;
	auto streamJob = [&](size_t job) {
		switch (job) {
		case 0:
			if (fuseFields) encodeFieldStreamsDirect(notes, n, startLane, startType, startIndex,
				laneStream, typeStream, indexStream);
			else laneStream = encodeFieldStream(lanes, startLane, kLaneTag);
			break;
		case 1:
			if (!fuseFields) typeStream = encodeFieldStream(types, startType, kTypeTag);
			break;
		case 2:
			if (!fuseFields) indexStream = encodeFieldStream(idxs, startIndex, kIndexTag);
			break;
		case 3: encodeDurStream(durs, durStream); break;
		case 4:
			// Keep the dictionary stream and raw-tick decision in one job so
			// innerThreads > 1 never reads zdict while another job writes it.
			if (haveTickCand) {
				if (tickA0.size() >= 64)
					zdict = n > kSeekStride ? zstdWrapChunked(tickA0) : zstdWrap(tickA0);
				bool skipRaw = false;
				// Each gap needs at least one varint byte, so the raw tick
				// candidate is at least n-1 bytes. Use the same policy for every
				// thread count so output bytes do not depend on innerThreads.
				if (!zdict.empty() && n > 1 && zdict.size() * 64 < n - 1) skipRaw = true;
				if (!skipRaw) {
					ByteWriter raw1;
					raw1.b.reserve(n > 0 ? n * 2 : 0);
					for (uint64_t g : gaps) raw1.putVarint(g);
					tickRaw.swap(raw1.b);
					if (tickRaw.size() >= 64)
						zraw = n > kSeekStride ? zstdWrapChunked(tickRaw) : zstdWrap(tickRaw);
				}
			}
			break;
		case 5:
			break;
		case 6:
			if (xorAllowed) {
				std::vector<uint64_t> storedBits(n);
				for (size_t i = 0; i < n; ++i)
					storedBits[i] = dbits(std::fabs(notes[i].pos)) | (notes[i].dur > 0.0 ? kSignBit : 0ull);
				if (n > kXorDirectMax) {
					// Remaining threads (after the other six stream jobs) split
					// the chunk frames; the caller thread is one of those threads.
					const int chunkThreads = innerThreads > 6 ? innerThreads - 6 : 1;
					xorCand = encodePositionXorZstdChunked(storedBits, chunkThreads);
				} else {
					xorCand = encodePositionXorZstd(storedBits);
				}
			}
			break;
		default: break;
		}
	};
	// Encoding a block is a set of independent streams. When this block has
	// spare threads (single-block shards, or few blocks on many cores), run
	// them side by side; when many blocks encode in parallel, stay serial
	// inside each block so the total thread count stays bounded.
	if (innerThreads > 1 && n >= 1024) {
		fvc6_parallel_for(7, std::min(innerThreads, 7), streamJob);
	} else {
		for (size_t j = 0; j < 7; ++j) streamJob(j);
	}

	if (haveTickCand) {
		// zstd on the two tick-delta encodings (chunked streams use
		// kTickZstdLevel). Tiny streams cannot beat their zstd frame
		// overhead, so they have no frame.
		std::vector<uint8_t> bestTick;
		uint8_t bestMode = 1;
		auto consider = [&](std::vector<uint8_t>&& cand, uint8_t mode) {
			if (cand.empty()) return;
			if (bestTick.empty() || cand.size() < bestTick.size()) {
				bestTick = std::move(cand);
				bestMode = mode;
			}
		};
		consider(std::move(tickRaw), 1);
		consider(std::move(tickA0), 0);
		consider(std::move(zdict), 4);
		consider(std::move(zraw), 5);
		if (bestTick.size() < 8 * n) {
			posStream = std::move(bestTick); posMode = bestMode;
		}
	}
	if (!xorCand.empty() && (posStream.empty() || xorCand.size() < posStream.size())) {
		// Keep tick varint mode when the gap stream is smaller; otherwise take
		// the smaller encoding. An empty result means zstd failed.
		posStream = std::move(xorCand);
		posMode = n > kXorDirectMax ? 6 : 2;
	}
	if (posStream.empty()) {
		// Raw stored doubles (mode 3).
		ByteWriter w;
		w.b.reserve(n * 8 + 8);
		for (size_t i = 0; i < n; ++i)
			w.put64(dbits(std::fabs(notes[i].pos)) | (notes[i].dur > 0.0 ? kSignBit : 0ull));
		posStream = std::move(w.b);
		posMode = 3;
	}

	std::vector<uint8_t> hasDurPlane, negPlane;
	uint32_t durTotal = 0;
	std::vector<uint32_t> cpDurBefore;
	// Double position modes carry the duration flag in the stored position
	// sign bit (the decoder reads it back); tick modes carry the position
	// sign in the tick, so the duration flag rides a compressed bit plane.
	if (anyDur && isTickPosMode(posMode)) {
		std::vector<uint8_t> hasDur(n, 0);
		const size_t hc = n > kSeekStride ? ((uint64_t)n - 1) / kSeekStride : 0;
		cpDurBefore.assign(hc, 0);
		size_t cpi = 0;
		uint32_t dc = 0;
		for (size_t i = 0; i < n; ++i) {
			if (cpi < hc && i == (cpi + 1) * (size_t)kSeekStride) {
				cpDurBefore[cpi] = dc;
				++cpi;
			}
			if (notes[i].dur > 0.0) { hasDur[i] = 1; ++dc; }
		}
		durTotal = dc;
		encodeBitPlane(hasDur, hasDurPlane);
	}
	if (anyNeg && !isTickPosMode(posMode)) {
		std::vector<uint8_t> neg(n, 0);
		for (size_t i = 0; i < n; ++i) if (std::signbit(notes[i].pos)) neg[i] = 1;
		encodeBitPlane(neg, negPlane);
	}

	ByteWriter w;
	w.put32((uint32_t)'F' | ((uint32_t)'6' << 8) | ((uint32_t)'B' << 16) | ((uint32_t)'2' << 24));
	w.put32((uint32_t)n);
	w.put8(posMode);
	w.put8((uint8_t)E);
	w.put16((uint16_t)((anyDur ? 1u : 0u) | (anyNeg ? 2u : 0u)));
	w.put32(startLane);
	w.put32(startType);
	w.put32(startIndex);
	w.put64(exactTicks && isTickPosMode(posMode) ? (uint64_t)firstTick : 0ull);
	w.put32((uint32_t)laneStream.size());
	w.put32((uint32_t)typeStream.size());
	w.put32((uint32_t)indexStream.size());
	w.put32((uint32_t)posStream.size());
	w.put32((uint32_t)durStream.size());
	w.put32((uint32_t)hasDurPlane.size());
	w.put32((uint32_t)negPlane.size());
	w.put32(0);
	w.putBytes(laneStream.data(), laneStream.size());
	w.putBytes(typeStream.data(), typeStream.size());
	w.putBytes(indexStream.data(), indexStream.size());
	w.putBytes(posStream.data(), posStream.size());
	w.putBytes(durStream.data(), durStream.size());
	w.putBytes(hasDurPlane.data(), hasDurPlane.size());
	w.putBytes(negPlane.data(), negPlane.size());
	SeekCheckpointHints hint;
	const size_t hintCount = n > kSeekStride ? ((uint64_t)n - 1) / kSeekStride : 0;
	if (exactTicks && haveTickCand && (posMode == 0 || posMode == 4) && !anyNeg
			&& hintCount > 0 && gapCpStates.size() == hintCount) {
		hint.gap.swap(gapCpStates);
		hint.tick.resize(hintCount);
		const double scale = std::ldexp(1.0, E);
		for (size_t k = 1; k <= hintCount; ++k) {
			const size_t idx = k * (size_t)kSeekStride - 1;
			hint.tick[k - 1] = (int64_t)std::llrint(notes[idx].pos * scale);
		}
		if (anyDur && cpDurBefore.size() == hintCount) {
			hint.durBefore.swap(cpDurBefore);
			hint.durTotal = durTotal;
		}
	}
	const bool passHint = hintCount > 0 && hint.tick.size() == hintCount
		&& (!anyDur || hint.durBefore.size() == hintCount);
	if (!appendSeekCheckpoints(w.b, passHint ? &hint : nullptr))
		return {};
	return w.b;
}

static std::vector<uint8_t> encodeLaneBlockCandidate(const ChartNote* notes, size_t n,
		int innerThreads, const uint32_t* laneCounts, uint32_t present);

// Two-part lane candidate. Lanes whose consecutive notes include a gap over
// 10 ms go to part 1 (real notes); spam-only lanes go to part 2. Each part is
// one normal F6B2 block, so the per-lane subblocks stay identical to the flat
// encoding. Part 1 is stored first and part 2 second. Decode merges the two
// sorted parts by position; only equal-position notes need tie bits.
static std::vector<uint8_t> encodePartBlockCandidate(const ChartNote* notes, size_t n,
		int innerThreads) {
	if (n < 2) return {};
	for (size_t i = 1; i < n; ++i)
		if (!(notes[i].pos >= notes[i - 1].pos)) return {}; // sorted input only
	uint32_t laneCount[256] = { 0 };
	double laneLast[256] = { 0.0 };
	bool laneBigGap[256] = { false };
	for (size_t i = 0; i < n; ++i) {
		const uint32_t lane = chart_laneOf(notes[i]);
		if (laneCount[lane] > 0) {
			const double gap = notes[i].pos - laneLast[lane];
			if (gap > kPartSpamGapSec + kPartSpamGapEps) laneBigGap[lane] = true;
		}
		laneLast[lane] = notes[i].pos;
		++laneCount[lane];
	}
	bool laneSpam[256] = { false };
	uint32_t total1 = 0, total2 = 0;
	for (int l = 0; l < 256; ++l) {
		if (laneCount[l] == 0) continue;
		laneSpam[l] = laneCount[l] >= 2 && !laneBigGap[l];
		if (laneSpam[l]) total2 += laneCount[l]; else total1 += laneCount[l];
	}
	if (total1 == 0 || total2 == 0) return {};
	std::vector<ChartNote> part1, part2;
	std::vector<uint32_t> orig1, orig2;
	try {
		part1.reserve(total1); part2.reserve(total2);
		orig1.reserve(total1); orig2.reserve(total2);
		for (size_t i = 0; i < n; ++i) {
			const uint32_t lane = chart_laneOf(notes[i]);
			if (laneSpam[lane]) {
				part2.push_back(notes[i]); orig2.push_back((uint32_t)i);
			} else {
				part1.push_back(notes[i]); orig1.push_back((uint32_t)i);
			}
		}
	} catch (...) {
		return {};
	}
	std::vector<uint8_t> part1Block = encodeBlockFlat(part1.data(), part1.size(), innerThreads);
	std::vector<uint8_t> part2Block = encodeBlockFlat(part2.data(), part2.size(), innerThreads);
	if (part1Block.empty() || part2Block.empty()) return {};
	if (part1Block.size() > UINT32_MAX || part2Block.size() > UINT32_MAX) return {};

	const uint32_t stride = kSeekStride;
	const uint64_t cpCount = n > stride ? ((uint64_t)n - 1) / stride : 0;
	if (cpCount > UINT32_MAX || (cpCount && cpCount > (1ull << 30) / kPartSeekRecordBytes)) return {};
	std::vector<uint8_t> raw;
	if (cpCount) {
		try { raw.assign((size_t)(cpCount * kPartSeekRecordBytes), 0); } catch (...) { return {}; }
	}
	std::vector<uint8_t> tieBytes;
	uint32_t tieBits = 0;
	try {
		size_t i = 0, j = 0;
		uint32_t rank = 0, count1 = 0;
		uint64_t nextCpRank = cpCount ? stride : 0;
		size_t cpIdx = 0;
		while (i < part1.size() || j < part2.size()) {
			bool take1 = false;
			if (i >= part1.size()) take1 = false;
			else if (j >= part2.size()) take1 = true;
			else {
				const double a = part1[i].pos, b = part2[j].pos;
				if (a < b) take1 = true;
				else if (b < a) take1 = false;
				else {
					take1 = orig1[i] < orig2[j];
					if ((tieBits & 7u) == 0u) tieBytes.push_back(0);
					if (!take1) tieBytes.back() |= (uint8_t)(1u << (tieBits & 7u));
					++tieBits;
				}
			}
			double pos = 0.0;
			if (take1) { pos = part1[i].pos; ++i; ++count1; }
			else { pos = part2[j].pos; ++j; }
			++rank;
			if (cpIdx < cpCount && (uint64_t)rank == nextCpRank) {
				uint8_t* rec = raw.data() + cpIdx * kPartSeekRecordBytes;
				w64At(rec, dbits(pos));
				w32At(rec + 8, count1);
				w32At(rec + 12, tieBits);
				++cpIdx;
				nextCpRank += stride;
			}
		}
		if (rank != n || i != part1.size() || j != part2.size() || cpIdx != cpCount) return {};
	} catch (...) {
		return {};
	}
	if (tieBytes.size() > UINT32_MAX) return {};
	ByteWriter w;
	w.put32(kPartBlockMagic);
	w.put32((uint32_t)n);
	w.put32((uint32_t)part1Block.size());
	w.put32((uint32_t)part2Block.size());
	w.put32(0); // seek length, patched below
	w.put32((uint32_t)tieBytes.size());
	w.put32(tieBits);
	w.put32(0);
	w.putBytes(part1Block.data(), part1Block.size());
	w.putBytes(part2Block.data(), part2Block.size());
	if (!tieBytes.empty()) w.putBytes(tieBytes.data(), tieBytes.size());
	if (cpCount) {
		const std::vector<uint8_t> frame = zstdWrapChecksum(raw);
		if (frame.empty() || 4ull + frame.size() > UINT32_MAX) return {};
		w32At(w.b.data() + 16, (uint32_t)(4 + frame.size()));
		w.put32(stride);
		w.putBytes(frame.data(), frame.size());
	}
	return w.b;
}

static std::vector<uint8_t> encodeBlock(const ChartNote* notes, size_t n, int innerThreads = 1) {
	std::vector<uint8_t> best = encodeBlockFlat(notes, n, innerThreads);
	if (best.empty() || n < 2) return best;
	uint32_t laneCounts[256] = { 0 };
	uint32_t present = 0;
	for (size_t i = 0; i < n; ++i) ++laneCounts[chart_laneOf(notes[i])];
	for (int l = 0; l < 256; ++l) if (laneCounts[l] != 0) ++present;
	if (present < 2) return best;
	std::vector<uint8_t> laneBlock = encodeLaneBlockCandidate(notes, n, innerThreads, laneCounts, present);
	if (!laneBlock.empty() && laneBlock.size() < best.size()) best.swap(laneBlock);
	std::vector<uint8_t> partBlock = encodePartBlockCandidate(notes, n, innerThreads);
	if (!partBlock.empty() && partBlock.size() < best.size()) best.swap(partBlock);
	return best;
}

static inline bool addTickGap(int64_t cur, uint64_t gap, int64_t& out) {
	if (gap > (uint64_t)INT64_MAX) return false;
	const int64_t g = (int64_t)gap;
	if (g > 0 && cur > INT64_MAX - g) return false;
	out = cur + g;
	return true;
}

static bool decodeBlock(const uint8_t* p, size_t len, std::vector<ChartNote>& out);

// ---------------------------------------------------------------------------
// Streaming block decode (F6B2 block views).
//
// Full decodeBlock() and window/rank reads use the same streaming cursors
// below. An adaptive block can hold up to 2^28 notes; checkpoints let the
// readers skip whole prefixes, and matching notes are written into an
// external scratch vector. Scratch capacity grows by powers of two. Field
// streams and duration streams decode on two threads.
// ---------------------------------------------------------------------------
struct LaneBlockView {
	struct Lane {
		uint32_t laneId = 0, noteCount = 0, blockBytes = 0;
		const uint8_t* block = nullptr;
	};
	uint32_t n = 0, laneCount = 0, orderLen = 0, startLane = 0, seekLen = 0;
	const uint8_t* orderP = nullptr;
	const uint8_t* seekP = nullptr;
	std::array<Lane, 256> lanes{};

	bool parse(const uint8_t* data, size_t size) {
		if (!data || size < kLaneBlockHeaderBytes) return false;
		if (u32At(data) != kLaneBlockMagic) return false;
		const uint32_t nn = u32At(data + 4);
		const uint32_t lc = u32At(data + 8);
		const uint32_t ol = u32At(data + 12);
		const uint32_t sl = u32At(data + 16);
		const uint32_t seekBytes = u32At(data + 20);
		if (nn == 0 || nn > kMaxBlockNotes || lc == 0 || lc > 256 || ol == 0 || sl > 255) return false;
		for (size_t i = 24; i < kLaneBlockHeaderBytes; ++i)
			if (data[i] != 0) return false;
		const uint64_t tableEnd = (uint64_t)kLaneBlockHeaderBytes + (uint64_t)lc * kLaneBlockEntryBytes;
		if (tableEnd > (uint64_t)size) return false;
		if ((uint64_t)ol > (uint64_t)size - tableEnd) return false;
		uint64_t off = tableEnd + (uint64_t)ol;
		uint64_t sumNotes = 0;
		uint32_t prevLane = 0;
		bool haveStart = false;
		for (uint32_t i = 0; i < lc; ++i) {
			const uint8_t* e = data + kLaneBlockHeaderBytes + (size_t)i * kLaneBlockEntryBytes;
			const uint32_t id = u32At(e);
			const uint32_t cnt = u32At(e + 4);
			const uint32_t bytes = u32At(e + 8);
			if (u32At(e + 12) != 0) return false;
			if (id > 255 || cnt == 0 || cnt > nn || bytes < kBlockHeaderBytes) return false;
			if (i > 0 && id <= prevLane) return false;
			prevLane = id;
			if (id == sl) haveStart = true;
			if (sumNotes > (uint64_t)nn - cnt) return false;
			sumNotes += cnt;
			if (off > (uint64_t)size || bytes > (uint64_t)size - off) return false;
			if (u32At(data + off) != ((uint32_t)'F' | ((uint32_t)'6' << 8)
					| ((uint32_t)'B' << 16) | ((uint32_t)'2' << 24))) return false;
			Lane& l = lanes[i];
			l.laneId = id; l.noteCount = cnt; l.blockBytes = bytes; l.block = data + off;
			off += bytes;
		}
		if (!haveStart || sumNotes != nn) return false;
		if (off > (uint64_t)size || (uint64_t)seekBytes != (uint64_t)size - off) return false;
		n = nn; laneCount = lc; orderLen = ol; startLane = sl; seekLen = seekBytes;
		orderP = data + tableEnd;
		seekP = seekBytes ? data + off : nullptr;
		return true;
	}
};

struct PartBlockView {
	uint32_t n = 0, part1Bytes = 0, part2Bytes = 0, seekLen = 0;
	uint32_t tieBytes = 0, tieBits = 0, part1N = 0, part2N = 0;
	const uint8_t* part1P = nullptr;
	const uint8_t* part2P = nullptr;
	const uint8_t* tieP = nullptr;
	const uint8_t* seekP = nullptr;

	bool parse(const uint8_t* data, size_t size) {
		if (!data || size < kPartBlockHeaderBytes) return false;
		if (u32At(data) != kPartBlockMagic) return false;
		const uint32_t nn = u32At(data + 4);
		const uint32_t b1 = u32At(data + 8);
		const uint32_t b2 = u32At(data + 12);
		const uint32_t sl = u32At(data + 16);
		const uint32_t tb = u32At(data + 20);
		const uint32_t bits = u32At(data + 24);
		if (nn == 0 || nn > kMaxBlockNotes || b1 < kBlockHeaderBytes
				|| b2 < kBlockHeaderBytes || u32At(data + 28) != 0) return false;
		const uint32_t flatMagic = (uint32_t)'F' | ((uint32_t)'6' << 8)
			| ((uint32_t)'B' << 16) | ((uint32_t)'2' << 24);
		uint64_t off = kPartBlockHeaderBytes;
		if ((uint64_t)b1 > (uint64_t)size - off) return false;
		const uint8_t* p1 = data + off;
		if (u32At(p1) != flatMagic) return false;
		const uint32_t n1 = u32At(p1 + 4);
		if (n1 == 0 || n1 > nn) return false;
		off += b1;
		if ((uint64_t)b2 > (uint64_t)size - off) return false;
		const uint8_t* p2 = data + off;
		if (u32At(p2) != flatMagic) return false;
		const uint32_t n2 = u32At(p2 + 4);
		if (n2 == 0 || n2 > nn || (uint64_t)n1 + (uint64_t)n2 != (uint64_t)nn) return false;
		off += b2;
		if (bits > nn || tb != (bits + 7u) / 8u) return false;
		if ((uint64_t)tb > (uint64_t)size - off) return false;
		const uint8_t* tp = tb ? data + off : nullptr;
		if (tb && (bits & 7u) != 0u) {
			const uint8_t last = tp[tb - 1];
			if ((last & (uint8_t)~(uint8_t)((1u << (bits & 7u)) - 1u)) != 0) return false;
		}
		off += tb;
		if ((uint64_t)sl != (uint64_t)size - off) return false;
		n = nn; part1Bytes = b1; part2Bytes = b2; seekLen = sl;
		tieBytes = tb; tieBits = bits; part1N = n1; part2N = n2;
		part1P = p1; part2P = p2; tieP = tp;
		seekP = sl ? data + off : nullptr;
		return true;
	}
};

struct BlockView {
	const uint8_t* p = nullptr;
	size_t len = 0;
	uint32_t n = 0;
	uint8_t posMode = 0;
	uint8_t E = 0;
	uint16_t flags = 0;
	uint32_t startLane = 0, startType = 0, startIndex = 0;
	int64_t firstTick = 0;
	const uint8_t* laneP = nullptr;
	const uint8_t* typeP = nullptr;
	const uint8_t* indexP = nullptr;
	const uint8_t* posP = nullptr;
	const uint8_t* durP = nullptr;
	const uint8_t* hasDurP = nullptr;
	const uint8_t* negP = nullptr;
	const uint8_t* seekP = nullptr;
	uint32_t lens[7] = { 0, 0, 0, 0, 0, 0, 0 };
	uint32_t seekLen = 0;

	bool parse(const uint8_t* data, size_t size) {
		if (!data || size < kBlockHeaderBytes) return false;
		if (u32At(data) != ((uint32_t)'F' | ((uint32_t)'6' << 8) | ((uint32_t)'B' << 16) | ((uint32_t)'2' << 24))) return false;
		const uint32_t nn = u32At(data + 4);
		const uint8_t pm = data[8];
		const uint8_t ee = data[9];
		if (nn == 0 || nn > kMaxBlockNotes || pm > 6 || ee > 62) return false;
		uint32_t ls[7];
		for (int i = 0; i < 7; ++i) ls[i] = u32At(data + 32 + (size_t)i * 4);
		size_t total = kBlockHeaderBytes;
		for (int i = 0; i < 7; ++i) {
			if ((size_t)ls[i] > size - total) return false;
			total += (size_t)ls[i];
		}
		const uint32_t sl = u32At(data + 60);
		if ((size_t)sl > size - total) return false;
		if (total + (size_t)sl != size) return false;
		p = data; len = size; n = nn; posMode = pm; E = ee;
		flags = u16At(data + 10);
		startLane = u32At(data + 12);
		startType = u32At(data + 16);
		startIndex = u32At(data + 20);
		firstTick = (int64_t)u64At(data + 24);
		for (int i = 0; i < 7; ++i) lens[i] = ls[i];
		size_t off = kBlockHeaderBytes;
		laneP = data + off; off += ls[0];
		typeP = data + off; off += ls[1];
		indexP = data + off; off += ls[2];
		posP = data + off; off += ls[3];
		durP = data + off; off += ls[4];
		hasDurP = data + off; off += ls[5];
		negP = data + off; off += ls[6];
		seekP = data + off;
		seekLen = sl;
		return true;
	}
};

class ZstdByteStream {
public:
	ZSTD_DStream* ds = nullptr;
	ZSTD_inBuffer in{};
	std::vector<uint8_t> buf;
	size_t bufLen = 0;
	size_t bufPos = 0;
	bool frameEnded = false;
	bool done = false;
	bool bad = false;
	bool initialized = false;
	uint64_t contentSize = 0;
	uint64_t outPos = 0; // decompressed bytes consumed by the caller
	// Chunked tick stream (large checkpointed blocks): independent zstd
	// frames over fixed decompressed chunks. Seeks jump to the target chunk.
	bool chunked = false;
	const uint8_t* chunkSrc = nullptr;
	uint32_t chunkCount = 0, curChunk = 0;
	std::vector<size_t> chunkSrcOff;
	std::vector<uint32_t> chunkCompSize, chunkRawSize;
	std::vector<uint64_t> chunkRawBase;
	uint64_t chunkOutBase = 0;
	bool chunkLoaded = false;
	~ZstdByteStream() { if (ds) ZSTD_freeDStream(ds); }

	void reserveWorkspace(size_t chunkCap = 16) {
		if (chunkCap < 16) chunkCap = 16;
		buf.reserve(65536);
		chunkSrcOff.reserve(chunkCap); chunkCompSize.reserve(chunkCap);
		chunkRawSize.reserve(chunkCap); chunkRawBase.reserve(chunkCap);
		if (!ds) ds = ZSTD_createDStream();
	}

	bool prepareStream() {
		if (!ds) ds = ZSTD_createDStream();
		if (!ds) return false;
		if (ZSTD_isError(ZSTD_initDStream(ds))) return false;
		return true;
	}

	bool init(const uint8_t* data, size_t n, uint64_t maxOut) {
		initialized = false; bad = false; done = false; frameEnded = false;
		chunked = false; chunkSrc = nullptr; chunkCount = curChunk = 0;
		chunkSrcOff.clear(); chunkCompSize.clear(); chunkRawSize.clear(); chunkRawBase.clear();
		chunkOutBase = 0; chunkLoaded = false;
		bufLen = bufPos = 0;
		outPos = 0;
		if (!data || n < 4) return false;
		if (u32At(data) == kTickZstdChunkMagic) {
			if (n < 8) return false;
			const uint32_t cc = u32At(data + 4);
			if (cc == 0) return false;
			const uint64_t table = 8ull + (uint64_t)cc * 8ull;
			if (table > n) return false;
			chunkSrcOff.resize(cc); chunkCompSize.resize(cc); chunkRawSize.resize(cc); chunkRawBase.resize(cc);
			uint64_t dataOff = table, rawOff = 0;
			for (uint32_t c = 0; c < cc; ++c) {
				const uint32_t cs = u32At(data + 8 + (size_t)c * 8);
				const uint32_t rs = u32At(data + 12 + (size_t)c * 8);
				if (cs == 0 || rs == 0) return false;
				if (cs > n - dataOff) return false;
				if (rs > maxOut - rawOff) return false;
				chunkSrcOff[c] = (size_t)dataOff; chunkCompSize[c] = cs; chunkRawSize[c] = rs;
				chunkRawBase[c] = rawOff;
				dataOff += cs; rawOff += rs;
			}
			if (dataOff != n || rawOff == 0 || rawOff > maxOut) return false;
			chunked = true; chunkSrc = data; chunkCount = cc; curChunk = 0;
			contentSize = rawOff; chunkLoaded = false; chunkOutBase = 0;
			buf.resize(65536);
			initialized = true;
			return true;
		}
		const size_t frameSize = ZSTD_findFrameCompressedSize(data, n);
		if (ZSTD_isError(frameSize) || frameSize != n) return false;
		const unsigned long long fcs = ZSTD_getFrameContentSize(data, n);
		if (fcs == ZSTD_CONTENTSIZE_ERROR || fcs == ZSTD_CONTENTSIZE_UNKNOWN) return false;
		if ((uint64_t)fcs > maxOut) return false;
		contentSize = (uint64_t)fcs;
		if (!prepareStream()) return false;
		in.src = data; in.size = n; in.pos = 0;
		buf.resize(65536);
		initialized = true;
		return true;
	}

	bool loadChunk(uint32_t c) {
		if (c >= chunkCount) { bad = true; return false; }
		const uint8_t* p = chunkSrc + chunkSrcOff[c];
		const size_t cn = chunkCompSize[c];
		const size_t fs = ZSTD_findFrameCompressedSize(p, cn);
		if (ZSTD_isError(fs) || fs != cn) { bad = true; return false; }
		const unsigned long long fcs = ZSTD_getFrameContentSize(p, cn);
		if (fcs == ZSTD_CONTENTSIZE_ERROR || fcs == ZSTD_CONTENTSIZE_UNKNOWN
				|| (uint64_t)fcs != chunkRawSize[c]) { bad = true; return false; }
		if (!prepareStream()) { bad = true; return false; }
		in.src = p; in.size = cn; in.pos = 0;
		buf.resize(65536); bufPos = bufLen = 0;
		frameEnded = false; done = false;
		curChunk = c; chunkOutBase = chunkRawBase[c]; chunkLoaded = true;
		return true;
	}

	// Returns true only when new decompressed bytes were placed in `buf`.
	// Returns false at end of frame (or on error); callers must not read
	// `buf` after a false return.
	bool fill() {
		if (!initialized || bad) return false;
		if (chunked) {
			for (;;) {
				if (done) return false;
				if (!chunkLoaded) {
					if (!loadChunk(curChunk)) return false;
				}
				if (frameEnded && bufPos >= bufLen) {
					if (in.pos != in.size || outPos != chunkOutBase + (uint64_t)chunkRawSize[curChunk]) {
						bad = true; return false;
					}
					if ((uint64_t)curChunk + 1 >= chunkCount) { done = true; return false; }
					if (!loadChunk(curChunk + 1)) return false;
				}
				ZSTD_outBuffer out{ buf.data(), buf.size(), 0 };
				const size_t r = ZSTD_decompressStream(ds, &out, &in);
				if (ZSTD_isError(r)) { bad = true; return false; }
				if (r == 0) frameEnded = true;
				if (out.pos > 0) {
					bufPos = 0; bufLen = out.pos;
					return true;
				}
				if (frameEnded) {
					if (in.pos != in.size) { bad = true; return false; }
					continue;
				}
				if (in.pos == in.size) { bad = true; return false; }
			}
		}
		if (frameEnded || done) { done = true; return false; }
		for (;;) {
			ZSTD_outBuffer out{ buf.data(), buf.size(), 0 };
			const size_t r = ZSTD_decompressStream(ds, &out, &in);
			if (ZSTD_isError(r)) { bad = true; return false; }
			if (r == 0) frameEnded = true;
			if (out.pos > 0) {
				bufPos = 0; bufLen = out.pos;
				return true;
			}
			if (frameEnded || r == 0) {
				if (in.pos != in.size) bad = true;
				done = true;
				return false;
			}
			if (in.pos == in.size) { bad = true; return false; }
		}
	}

	FVC_HOT_INLINE bool getByte(uint8_t& b) {
		if (bufPos >= bufLen) {
			if (!fill()) return false;
		}
		b = buf[bufPos++];
		++outPos;
		return true;
	}

	bool seekOutput(uint64_t target) {
		if (!initialized || bad || target < outPos || target > contentSize) return false;
		if (chunked) {
			if (target == outPos) return true;
			if (target == contentSize) {
				outPos = contentSize; bufPos = bufLen = 0;
				frameEnded = true; done = true; chunkLoaded = true; curChunk = chunkCount;
				return true;
			}
			auto it = std::upper_bound(chunkRawBase.begin(), chunkRawBase.end(), target);
			if (it == chunkRawBase.begin()) return false;
			const size_t ci = (size_t)(it - chunkRawBase.begin() - 1);
			if (ci >= chunkCount) return false;
			if (!chunkLoaded || curChunk != (uint32_t)ci || outPos < chunkOutBase
					|| outPos > chunkOutBase + (uint64_t)chunkRawSize[ci]) {
				if (!loadChunk((uint32_t)ci)) return false;
				outPos = chunkOutBase;
			}
			while (outPos < target) {
				if (bufPos < bufLen) {
					const uint64_t take = std::min<uint64_t>(target - outPos, (uint64_t)(bufLen - bufPos));
					bufPos += (size_t)take;
					outPos += take;
				} else if (!fill()) {
					bad = true;
					return false;
				}
			}
			return true;
		}
		while (outPos < target) {
			if (bufPos < bufLen) {
				const uint64_t take = std::min<uint64_t>(target - outPos, (uint64_t)(bufLen - bufPos));
				bufPos += (size_t)take;
				outPos += take;
			} else if (!fill()) {
				bad = true;
				return false;
			}
		}
		return true;
	}

	FVC_HOT_INLINE bool getVarint(uint64_t& v) {
		if (bufPos >= bufLen && !fill()) return false;
		uint8_t c = buf[bufPos++];
		++outPos;
		if ((c & 0x80) == 0) { v = c; return true; }
		v = (uint64_t)(c & 0x7F);
		int shift = 7;
		for (;;) {
			if (bufPos >= bufLen && !fill()) return false;
			c = buf[bufPos++];
			++outPos;
			if (shift < 64) v |= (uint64_t)(c & 0x7F) << shift;
			if ((c & 0x80) == 0) return true;
			shift += 7;
			if (shift > 70) { bad = true; return false; }
		}
	}

	FVC_HOT_INLINE bool getVarint2(uint64_t& a, uint64_t& b) {
		if (bufLen - bufPos >= 2) {
			const uint8_t c0 = buf[bufPos];
			const uint8_t c1 = buf[bufPos + 1];
			if ((c0 & 0x80) == 0 && (c1 & 0x80) == 0) {
				a = c0; b = c1; bufPos += 2; outPos += 2;
				return true;
			}
		}
		return getVarint(a) && getVarint(b);
	}

	bool atEnd() {
		if (!initialized || bad) return false;
		if (chunked) {
			if (bufPos < bufLen) return false;
			if (outPos != contentSize) return false;
			if (done) return true;
			if (fill()) return false;
			if (bad || !done) return false;
			return outPos == contentSize;
		}
		if (bufPos < bufLen) return false;
		if (done) return in.pos == in.size;
		if (frameEnded) { done = true; return in.pos == in.size; }
		for (;;) {
			ZSTD_outBuffer out{ buf.data(), buf.size(), 0 };
			const size_t r = ZSTD_decompressStream(ds, &out, &in);
			if (ZSTD_isError(r)) { bad = true; return false; }
			if (r == 0) frameEnded = true;
			if (out.pos > 0) return false; // extra decompressed bytes
			if (frameEnded || r == 0) {
				if (in.pos != in.size) bad = true;
				done = true;
				return in.pos == in.size && !bad;
			}
			if (in.pos == in.size) { bad = true; return false; }
		}
	}
};

struct ByteInput {
	const uint8_t* memStart = nullptr;
	const uint8_t* memP = nullptr;
	const uint8_t* memEnd = nullptr;
	ZstdByteStream* zs = nullptr;

	void initMem(const uint8_t* p, size_t n) {
		memStart = memP = p; memEnd = p + n; zs = nullptr;
	}
	void initZstd(ZstdByteStream* z) {
		memStart = memP = nullptr; memEnd = nullptr; zs = z;
	}
	uint64_t consumed() const {
		if (zs) return zs->outPos;
		return (uint64_t)(memP - memStart);
	}
	bool seekTo(uint64_t target) {
		if (zs) return zs->seekOutput(target);
		const uint64_t size = (uint64_t)(memEnd - memStart);
		if (target > size) return false;
		memP = memStart + (size_t)target;
		return true;
	}
	uint64_t remainingBound() const {
		if (zs) return zs->contentSize;
		return (uint64_t)(memEnd - memP);
	}
	FVC_HOT_INLINE bool getVarint2(uint64_t& a, uint64_t& b) {
		if (zs) return zs->getVarint2(a, b);
		if ((size_t)(memEnd - memP) >= 2) {
			const uint8_t c0 = memP[0];
			const uint8_t c1 = memP[1];
			if ((c0 & 0x80) == 0 && (c1 & 0x80) == 0) {
				a = c0; b = c1; memP += 2;
				return true;
			}
		}
		return getVarint(a) && getVarint(b);
	}

	FVC_HOT_INLINE bool getVarint(uint64_t& v) {
		if (zs) return zs->getVarint(v);
		if (memP >= memEnd) return false;
		uint8_t c = *memP++;
		if ((c & 0x80) == 0) { v = c; return true; }
		v = (uint64_t)(c & 0x7F);
		int shift = 7;
		for (;;) {
			if (memP >= memEnd) return false;
			c = *memP++;
			if (shift < 64) v |= (uint64_t)(c & 0x7F) << shift;
			if ((c & 0x80) == 0) return true;
			shift += 7;
			if (shift > 70) return false;
		}
	}
	bool atEnd() {
		return zs ? zs->atEnd() : (memP == memEnd);
	}
};

// Streaming reader for the dictionary + RLE/period gap value format.
// Used by tick-gap mode 0/4 and by the duration stream. In exact mode it
// validates the full stream; in window mode it can stop after the values
// needed by the window.
struct RleDictCursor {
	ByteInput in;
	std::vector<uint64_t> dict;
	uint64_t limit = 0;
	uint64_t produced = 0;
	uint64_t sub = 0;
	bool exactCount = false;
	// sub 0: runs
	uint64_t runCount = 0, runsLoaded = 0, runRemaining = 0, runValue = 0, runId = 0;
	// sub 1: prefix + repeating period
	std::vector<uint64_t> prefixVals, periodVals;
	uint64_t prefixCount = 0, period = 0;
	bool initialized = false, bad = false;

	bool init(ByteInput input, uint64_t expected, bool exact, uint64_t upper) {
		in = input; dict.clear(); limit = exact ? expected : upper; produced = 0;
		runCount = runsLoaded = runRemaining = runValue = 0;
		prefixVals.clear(); periodVals.clear(); prefixCount = period = 0;
		exactCount = exact; initialized = false; bad = false;
		uint64_t dc = 0;
		if (!in.getVarint(dc)) return false;
		if (exact) { if (dc > expected) return false; }
		else if (dc > upper) return false;
		if (dc > in.remainingBound()) return false; // each entry needs >= 1 byte
		dict.resize((size_t)dc);
		for (size_t i = 0; i < dict.size(); ++i) {
			if (!in.getVarint(dict[i])) return false;
		}
		if (!in.getVarint(sub)) return false;
		if (sub == 0) {
			if (!in.getVarint(runCount)) return false;
			if (exact) { if (runCount > expected) return false; }
			else if (runCount > upper) return false;
		} else if (sub == 1) {
			if (!in.getVarint(prefixCount)) return false;
			if (prefixCount > limit || prefixCount > (1ull << 20)) return false;
			prefixVals.resize((size_t)prefixCount);
			for (size_t i = 0; i < prefixVals.size(); ++i) {
				uint64_t idx = 0;
				if (!in.getVarint(idx) || idx >= dict.size()) return false;
				prefixVals[i] = dict[(size_t)idx];
			}
			if (!in.getVarint(period)) return false;
			if (period == 0 || period > limit - prefixCount) return false;
			periodVals.resize((size_t)period);
			for (size_t i = 0; i < periodVals.size(); ++i) {
				uint64_t idx = 0;
				if (!in.getVarint(idx) || idx >= dict.size()) return false;
				periodVals[i] = dict[(size_t)idx];
			}
			if (!in.atEnd()) return false;
		} else {
			return false;
		}
		initialized = true;
		return true;
	}

	FVC_HOT_INLINE bool loadRun() {
		if (runsLoaded >= runCount) return false;
		uint64_t idx = 0, lenMinus = 0;
		if (!in.getVarint2(idx, lenMinus)) { bad = true; return false; }
		if (idx >= dict.size()) { bad = true; return false; }
		if (lenMinus >= (uint64_t)INT64_MAX) { bad = true; return false; }
		const uint64_t len = lenMinus + 1;
		if (produced > limit || len > limit - produced) { bad = true; return false; }
		runId = idx;
		runValue = dict[(size_t)idx];
		runRemaining = len;
		++runsLoaded;
		return true;
	}

	FVC_HOT_INLINE bool next(uint64_t& v) {
		if (!initialized || bad || produced >= limit) return false;
		if (sub == 0) {
			if (runRemaining == 0) {
				if (!loadRun()) return false;
			}
			v = runValue;
			--runRemaining;
			++produced;
			return true;
		}
		v = produced < prefixCount
			? prefixVals[(size_t)produced]
			: periodVals[(size_t)((produced - prefixCount) % period)];
		++produced;
		return true;
	}

	bool skip(uint64_t k) {
		if (!initialized || bad || k > limit - produced) return false;
		if (sub == 1) {
			produced += k;
			return true;
		}
		while (k > 0) {
			if (runRemaining == 0) {
				if (!loadRun()) return false;
			}
			const uint64_t take = k < runRemaining ? k : runRemaining;
			runRemaining -= take;
			produced += take;
			k -= take;
		}
		return true;
	}

	// Consume gap values while their cumulative sum stays below `need`. The
	// first value that reaches `need` is left for the next next() call.
	// maxSteps bounds the number of values inspected. reached is false when
	// all maxSteps values were consumed without reaching need.
	bool skipToReachSum(uint64_t need, uint64_t maxSteps, uint64_t& consumed,
			uint64_t& sum, bool& reached) {
		consumed = 0; sum = 0; reached = false;
		if (!initialized || bad) return false;
		if (maxSteps > limit - produced) maxSteps = limit - produced;
		if (maxSteps == 0) return true;
		if (need == 0) { reached = true; return true; }
		uint64_t rem = need;
		if (sub == 1) {
			uint64_t stepsLeft = maxSteps;
			while (stepsLeft > 0 && produced < prefixCount) {
				const uint64_t v = prefixVals[(size_t)produced];
				if (v >= rem) { reached = true; break; }
				if (v > UINT64_MAX - sum) return false;
				sum += v; rem -= v; ++produced; ++consumed; --stepsLeft;
			}
			if (!reached && stepsLeft > 0 && period > 0) {
				uint64_t perSum = 0;
				for (uint64_t v : periodVals) {
					if (v > UINT64_MAX - perSum) return false;
					perSum += v;
				}
				uint64_t off = produced >= prefixCount
					? (produced - prefixCount) % period : 0;
				while (off != 0 && stepsLeft > 0) {
					const uint64_t v = periodVals[(size_t)off];
					if (v >= rem) { reached = true; break; }
					if (v > UINT64_MAX - sum) return false;
					sum += v; rem -= v; ++produced; ++consumed; --stepsLeft;
					if (++off >= period) off = 0;
				}
				if (!reached && stepsLeft > 0) {
					if (perSum == 0) {
						produced += stepsLeft; consumed += stepsLeft; stepsLeft = 0;
					} else {
						if (perSum < rem) {
							const uint64_t byRem = (rem - 1) / perSum;
							const uint64_t bySteps = stepsLeft / period;
							const uint64_t full = std::min(byRem, bySteps);
							if (full > 0) {
								const uint64_t add = perSum * full;
								sum += add; rem -= add;
								const uint64_t cnt = full * period;
								produced += cnt; consumed += cnt; stepsLeft -= cnt;
							}
						}
						uint64_t idx = (produced >= prefixCount)
							? (produced - prefixCount) % period : 0;
						while (stepsLeft > 0) {
							const uint64_t v = periodVals[(size_t)idx];
							if (v >= rem) { reached = true; break; }
							if (v > UINT64_MAX - sum) return false;
							sum += v; rem -= v; ++produced; ++consumed; --stepsLeft;
							if (++idx >= period) idx = 0;
						}
					}
				}
			}
			return true;
		}
		uint64_t stepsLeft = maxSteps;
		while (stepsLeft > 0) {
			if (runRemaining == 0) {
				if (!loadRun()) return false;
			}
			const uint64_t v = runValue;
			if (v == 0) {
				const uint64_t take = std::min(runRemaining, stepsLeft);
				runRemaining -= take; produced += take; consumed += take; stepsLeft -= take;
				continue;
			}
			if (v >= rem) { reached = true; break; }
			const uint64_t affordable = (rem - 1) / v;
			const uint64_t take = std::min(affordable, std::min(runRemaining, stepsLeft));
			if (take > 0) {
				const uint64_t add = v * take;
				sum += add; rem -= add;
				runRemaining -= take; produced += take; consumed += take; stepsLeft -= take;
			}
		}
		return true;
	}

	bool skipSum(uint64_t k, uint64_t& sum) {
		sum = 0;
		if (!initialized || bad || k > limit - produced) return false;
		auto add = [&](uint64_t v) -> bool {
			if (v > UINT64_MAX - sum) return false;
			sum += v;
			return true;
		};
		auto addN = [&](uint64_t v, uint64_t n) -> bool {
			if (n != 0 && v > (UINT64_MAX - sum) / n) return false;
			sum += v * n;
			return true;
		};
		if (sub == 1) {
			if (produced < prefixCount) {
				const uint64_t take = std::min<uint64_t>(k, prefixCount - produced);
				for (uint64_t i = 0; i < take; ++i)
					if (!add(prefixVals[(size_t)(produced + i)])) return false;
				produced += take;
				k -= take;
			}
			const uint64_t cycOff = produced >= prefixCount ? (produced - prefixCount) % period : 0;
			if (cycOff != 0 && k > 0) {
				const uint64_t take = std::min<uint64_t>(k, period - cycOff);
				for (uint64_t i = 0; i < take; ++i)
					if (!add(periodVals[(size_t)(cycOff + i)])) return false;
				produced += take;
				k -= take;
			}
			if (k >= period && period > 0) {
				uint64_t periodSum = 0;
				for (uint64_t v : periodVals) {
					if (v > UINT64_MAX - periodSum) return false;
					periodSum += v;
				}
				const uint64_t full = k / period;
				if (!addN(periodSum, full)) return false;
				produced += full * period;
				k -= full * period;
			}
			for (uint64_t i = 0; i < k; ++i)
				if (!add(periodVals[(size_t)((produced + i - prefixCount) % period)])) return false;
			produced += k;
			return true;
		}
		while (k > 0) {
			if (runRemaining == 0) {
				if (!loadRun()) return false;
			}
			const uint64_t take = k < runRemaining ? k : runRemaining;
			if (!addN(runValue, take)) return false;
			runRemaining -= take;
			produced += take;
			k -= take;
		}
		return true;
	}

	bool seekState(RleSeekState& st) const {
		st = RleSeekState();
		if (!initialized || bad) return false;
		if (sub == 1) return true;
		if (runsLoaded > UINT32_MAX || runRemaining > UINT32_MAX || runId > UINT32_MAX) return false;
		const uint64_t off = in.consumed();
		if (off > UINT32_MAX) return false;
		st.byteOffset = (uint32_t)off;
		st.runsLoaded = (uint32_t)runsLoaded;
		st.runRemaining = (uint32_t)runRemaining;
		st.runId = (uint32_t)runId;
		return true;
	}

	bool restore(uint64_t producedTarget, const RleSeekState& st) {
		if (!initialized || bad || producedTarget > limit) return false;
		if (sub == 1) {
			produced = producedTarget;
			return true;
		}
		if (st.runsLoaded > runCount) return false;
		if (st.runRemaining > limit - producedTarget) return false;
		if (st.runRemaining > 0 && (st.runsLoaded == 0 || (uint64_t)st.runId >= dict.size())) return false;
		if (!in.seekTo(st.byteOffset)) return false;
		runsLoaded = st.runsLoaded;
		runRemaining = st.runRemaining;
		runId = st.runId;
		runValue = runRemaining > 0 ? dict[(size_t)runId] : 0;
		produced = producedTarget;
		return true;
	}

	bool finish() {
		if (!initialized || bad || !exactCount) return false;
		if (produced != limit) return false;
		if (sub == 0) {
			if (runsLoaded != runCount || runRemaining != 0) return false;
		}
		return in.atEnd();
	}
};

// Sequential reader for the encoded bit planes (raw, bit period, or runs).
// A plane can be walked one bit at a time, or seeked forward to a note rank.
struct BitPlaneReader {
	enum Kind { kNone, kRaw, kPeriod, kRuns } kind = kNone;
	size_t n = 0;
	const uint8_t* raw = nullptr;
	uint64_t pattern = 0;
	size_t period = 0;
	ByteInput in;
	uint64_t runCount = 0, runsLoaded = 0, runRemaining = 0;
	uint8_t runBit = 0;
	size_t pos = 0;
	bool initialized = false, bad = false;

	bool initNone(size_t n_) {
		n = n_; kind = kNone; raw = nullptr; pattern = 0; period = 0;
		pos = 0; runCount = runsLoaded = runRemaining = 0;
		initialized = true; bad = false;
		return true;
	}

	bool init(const uint8_t* p, size_t len, size_t n_) {
		n = n_; pos = 0; bad = false; initialized = false;
		if (n == 0) return false;
		const size_t rawBytes = (n + 7) / 8;
		if (len == rawBytes) {
			kind = kRaw; raw = p;
			initialized = true;
			return true;
		}
		if (len > rawBytes || len < 2) return false;
		const uint8_t tag = p[0];
		if (tag == 0) {
			const size_t per = p[1];
			if (per == 0 || per > 64 || per > n) return false;
			if ((size_t)(2 + (per + 7) / 8) != len) return false;
			kind = kPeriod; period = per; pattern = 0;
			for (size_t i = 0; i < per; ++i)
				if ((p[2 + (i >> 3)] >> (i & 7)) & 1u) pattern |= 1ull << i;
			initialized = true;
			return true;
		}
		if (tag == 1) {
			const uint8_t first = p[1];
			if (first > 1) return false;
			ByteInput bi; bi.initMem(p + 2, len - 2);
			if (!bi.getVarint(runCount)) return false;
			if (runCount == 0 || runCount > n) return false;
			kind = kRuns; in = bi; runBit = first;
			runRemaining = 0; runsLoaded = 0;
			initialized = true;
			return true;
		}
		return false;
	}

	bool loadRun() {
		if (runsLoaded >= runCount) { bad = true; return false; }
		uint64_t len = 0;
		if (!in.getVarint(len) || len == 0 || len > n - pos) { bad = true; return false; }
		runRemaining = len;
		++runsLoaded;
		return true;
	}

	bool next(uint8_t& bit) {
		if (!initialized || bad || pos >= n) return false;
		if (kind == kNone) { bit = 0; ++pos; return true; }
		if (kind == kRaw) {
			bit = (uint8_t)((raw[pos >> 3] >> (pos & 7)) & 1u);
		}
		else if (kind == kPeriod) {
			bit = (uint8_t)((pattern >> (pos % period)) & 1ull);
		}
		else {
			if (runRemaining == 0) {
				if (!loadRun()) return false;
			}
			bit = runBit;
			--runRemaining;
			if (runRemaining == 0) runBit ^= 1;
		}
		++pos;
		return true;
	}

	bool skipTo(size_t target) {
		if (!initialized || bad || target < pos || target > n) return false;
		if (kind != kRuns) { pos = target; return true; }
		while (pos < target) {
			if (runRemaining == 0) {
				if (!loadRun()) return false;
			}
			size_t take = target - pos;
			if ((uint64_t)take > runRemaining) take = (size_t)runRemaining;
			runRemaining -= take;
			pos += take;
			if (runRemaining == 0) runBit ^= 1;
		}
		return true;
	}

	// Advance k bits and count the ones skipped.
	bool skipAndCount(size_t k, uint64_t& ones) {
		ones = 0;
		if (!initialized || bad || k > n - pos) return false;
		if (k == 0) return true;
		if (kind == kNone) { pos += k; return true; }
		if (kind == kRaw) {
			size_t p = pos;
			const size_t end = pos + k;
			while (p < end) {
				const uint8_t b = raw[p >> 3];
				if ((p & 7u) == 0 && p + 8 <= end) {
					uint64_t v = b;
					v = v - ((v >> 1) & 0x55u);
					v = (v & 0x33u) + ((v >> 2) & 0x33u);
					ones += (v + (v >> 4)) & 0x0Fu;
					p += 8;
				} else {
					if ((b >> (p & 7u)) & 1u) ++ones;
					++p;
				}
			}
			pos = end;
			return true;
		}
		if (kind == kPeriod) {
			size_t rem = k;
			size_t off = pos % period;
			if (off != 0 && rem > 0) {
				size_t take = period - off;
				if (take > rem) take = rem;
				for (size_t i = 0; i < take; ++i)
					if ((pattern >> ((off + i) % period)) & 1ull) ++ones;
				pos += take; rem -= take;
			}
			const uint64_t mask = period >= 64 ? ~0ull : ((1ull << period) - 1ull);
			uint64_t perOnes = 0;
			for (uint64_t bits = pattern & mask; bits; bits &= bits - 1) ++perOnes;
			if (rem >= period) {
				const size_t cycles = rem / period;
				ones += (uint64_t)cycles * perOnes;
				pos += cycles * period; rem %= period;
			}
			for (size_t i = 0; i < rem; ++i)
				if ((pattern >> i) & 1ull) ++ones;
			pos += rem;
			return true;
		}
		if (kind == kRuns) {
			size_t rem = k;
			while (rem > 0) {
				if (runRemaining == 0) {
					if (!loadRun()) return false;
				}
				size_t take = (size_t)std::min<uint64_t>(runRemaining, (uint64_t)rem);
				if (runBit) ones += take;
				runRemaining -= take; pos += take; rem -= take;
				if (runRemaining == 0) runBit ^= 1;
			}
			return true;
		}
		bad = true;
		return false;
	}

	bool seekState(BitSeekState& st) const {
		st = BitSeekState();
		if (!initialized || bad) return false;
		if (kind != kRuns) return true;
		if (runsLoaded > UINT32_MAX || runRemaining > UINT32_MAX) return false;
		const uint64_t off = in.consumed();
		if (off > UINT32_MAX) return false;
		st.byteOffset = (uint32_t)off;
		st.runsLoaded = (uint32_t)runsLoaded;
		st.runRemaining = (uint32_t)runRemaining;
		st.runBit = runBit;
		return true;
	}

	bool restore(size_t targetPos, const BitSeekState& st) {
		if (!initialized || bad || targetPos > n) return false;
		if (kind == kRuns) {
			if (st.runsLoaded > runCount) return false;
			if (st.runRemaining > n - targetPos) return false;
			if (st.runBit > 1) return false;
			if (st.runRemaining > 0 && st.runsLoaded == 0) return false;
			if (!in.seekTo(st.byteOffset)) return false;
			runsLoaded = st.runsLoaded;
			runRemaining = st.runRemaining;
			runBit = st.runBit;
		}
		pos = targetPos;
		return true;
	}

	bool finish() {
		if (!initialized || bad || pos != n) return false;
		if (kind == kRuns) {
			if (runsLoaded != runCount || runRemaining != 0) return false;
			return in.atEnd();
		}
		return true;
	}
};

// Sequential reader for one field stream (lane / type / index deltas).
struct FieldCursor {
	const uint8_t* start = nullptr;
	const uint8_t* p = nullptr;
	const uint8_t* end = nullptr;
	uint64_t tag = 0;
	size_t n = 0, cc = 0, commandsLoaded = 0, notesEmitted = 0;
	uint32_t prev = 0;
	uint8_t mode = 0;
	std::vector<std::array<int32_t, 4>> dict;
	uint64_t runCount = 0, runsLoaded = 0, runRemaining = 0;
	uint32_t runId = 0;
	uint64_t prefixCount = 0, period = 0;
	size_t cyclePos = 0;
	std::vector<uint32_t> pre, pat;
	int32_t pending[4] = { 0, 0, 0, 0 };
	int pendingElem = 0;
	bool haveCmd = false, bad = false;

	bool getByte(uint8_t& b) {
		if (p >= end) { bad = true; return false; }
		b = *p++;
		return true;
	}
	bool getVarint(uint64_t& v) {
		v = 0; int shift = 0;
		for (;;) {
			if (p >= end) { bad = true; return false; }
			const uint8_t c = *p++;
			if (shift < 64) v |= (uint64_t)(c & 0x7F) << shift;
			if ((c & 0x80) == 0) return true;
			shift += 7;
			if (shift > 70) { bad = true; return false; }
		}
	}
	bool getWord(uint64_t& w) {
		if ((size_t)(end - p) < 8) { bad = true; return false; }
		w = u64At(p); p += 8;
		return true;
	}

	bool init(const uint8_t* data, size_t len, size_t noteCount, uint32_t startVal, uint64_t tag_) {
		start = p = data; end = data + len; tag = tag_; n = noteCount; prev = startVal;
		cc = (n + 3) / 4;
		dict.clear(); pre.clear(); pat.clear();
		commandsLoaded = notesEmitted = 0; pendingElem = 0; haveCmd = false; bad = false;
		runCount = runsLoaded = runRemaining = 0; runId = 0; prefixCount = period = 0; cyclePos = 0;
		uint8_t m = 0;
		if (!getByte(m)) return false;
		mode = m;
		if (mode == 0) {
			if ((size_t)(end - p) != cc * 32) return false;
			return true;
		}
		if (mode != 1 && mode != 2) return false;
		uint64_t dc = 0;
		if (!getVarint(dc) || dc > cc) return false;
		if (dc > (uint64_t)(end - p) / 32) return false; // 32 bytes per entry
		dict.resize((size_t)dc);
		for (size_t i = 0; i < dict.size(); ++i)
			for (int e = 0; e < 4; ++e) {
				uint64_t w = 0;
				if (!getWord(w)) return false;
				if (!fieldDelta(w, tag, dict[i][e])) return false;
			}
		if (mode == 1) {
			if (!getVarint(runCount) || runCount > cc) return false;
			return true;
		}
		if (!getVarint(prefixCount) || prefixCount > cc) return false;
		pre.resize((size_t)prefixCount);
		for (size_t i = 0; i < pre.size(); ++i) {
			uint64_t idx = 0;
			if (!getVarint(idx) || idx >= dc) return false;
			pre[i] = (uint32_t)idx;
		}
		if (!getVarint(period) || period == 0 || period > cc - prefixCount) return false;
		pat.resize((size_t)period);
		for (size_t i = 0; i < pat.size(); ++i) {
			uint64_t idx = 0;
			if (!getVarint(idx) || idx >= dc) return false;
			pat[i] = (uint32_t)idx;
		}
		return p == end;
	}

	bool loadCommand() {
		if (commandsLoaded >= cc) { bad = true; return false; }
		if (mode == 0) {
			if ((size_t)(end - p) < 32) { bad = true; return false; }
			for (int e = 0; e < 4; ++e) {
				const uint64_t w = u64At(p); p += 8;
				if (!fieldDelta(w, tag, pending[e])) { bad = true; return false; }
			}
		} else {
			size_t sel = 0;
			if (mode == 1) {
				if (runRemaining == 0) {
					if (runsLoaded >= runCount) { bad = true; return false; }
					uint64_t idx = 0, lenMinus = 0;
					if (!getVarint(idx) || !getVarint(lenMinus) || idx >= dict.size()) return false;
					if (lenMinus >= (uint64_t)INT64_MAX) { bad = true; return false; }
					const uint64_t len = lenMinus + 1;
					if (len > cc - commandsLoaded) { bad = true; return false; }
					runId = (uint32_t)idx;
					runRemaining = len;
					++runsLoaded;
				}
				sel = runId;
				--runRemaining;
			} else {
				if (commandsLoaded < prefixCount) {
					sel = pre[(size_t)commandsLoaded];
				} else {
					sel = pat[cyclePos];
					if (++cyclePos >= period) cyclePos = 0;
				}
			}
			const std::array<int32_t, 4>& cmd = dict[sel];
			pending[0] = cmd[0]; pending[1] = cmd[1]; pending[2] = cmd[2]; pending[3] = cmd[3];
		}
		++commandsLoaded;
		pendingElem = 0;
		haveCmd = true;
		return true;
	}

	bool next(uint32_t& val) {
		if (bad || notesEmitted >= n) return false;
		if (!haveCmd || pendingElem >= 4) {
			if (!loadCommand()) return false;
		}
		prev = (uint32_t)(prev + (uint32_t)pending[pendingElem++]);
		val = prev;
		++notesEmitted;
		return true;
	}

	// Fast path for four notes when the cursor is at a command boundary.
	bool next4(uint32_t* vals) {
		if (bad || notesEmitted > n || n - notesEmitted < 4) return false;
		if (!haveCmd || pendingElem >= 4) {
			if (!loadCommand()) return false;
		}
		if (pendingElem != 0) return false;
		uint32_t v = prev;
		v = (uint32_t)(v + (uint32_t)pending[0]); vals[0] = v;
		v = (uint32_t)(v + (uint32_t)pending[1]); vals[1] = v;
		v = (uint32_t)(v + (uint32_t)pending[2]); vals[2] = v;
		v = (uint32_t)(v + (uint32_t)pending[3]); vals[3] = v;
		prev = v;
		pendingElem = 4;
		notesEmitted += 4;
		return true;
	}

	static inline uint32_t cmdDeltaSum(const std::array<int32_t, 4>& cmd) {
		return (uint32_t)cmd[0] + (uint32_t)cmd[1] + (uint32_t)cmd[2] + (uint32_t)cmd[3];
	}

	// Advance to a command boundary without decoding each note. Used by the
	// encoder's seek checkpoint writer; state after this matches next() calls.
	bool skipToCheckpoint(size_t targetRank) {
		if (bad || targetRank > n || (targetRank & 3u) != 0 || targetRank < notesEmitted
				|| (notesEmitted & 3u) != 0) return false;
		const size_t targetCmd = targetRank / 4;
		if (targetCmd < commandsLoaded) return false;
		if (mode == 0) {
			while (commandsLoaded < targetCmd) {
				if ((size_t)(end - p) < 32) { bad = true; return false; }
				for (int e = 0; e < 4; ++e) {
					const uint64_t w = u64At(p); p += 8;
					int32_t d = 0;
					if (!fieldDelta(w, tag, d)) { bad = true; return false; }
					prev = (uint32_t)(prev + (uint32_t)d);
				}
				++commandsLoaded;
			}
		} else if (mode == 1) {
			while (commandsLoaded < targetCmd) {
				if (runRemaining == 0) {
					if (runsLoaded >= runCount) { bad = true; return false; }
					uint64_t idx = 0, lenMinus = 0;
					if (!getVarint(idx) || !getVarint(lenMinus) || idx >= dict.size()) return false;
					if (lenMinus >= (uint64_t)INT64_MAX) { bad = true; return false; }
					const uint64_t len = lenMinus + 1;
					if (len > cc - commandsLoaded) { bad = true; return false; }
					runId = (uint32_t)idx;
					runRemaining = len;
					++runsLoaded;
				}
				uint64_t take = (uint64_t)(targetCmd - commandsLoaded);
				if (take > runRemaining) take = runRemaining;
				prev = (uint32_t)(prev + cmdDeltaSum(dict[runId]) * (uint32_t)take);
				runRemaining -= take;
				commandsLoaded += (size_t)take;
			}
		} else if (mode == 2) {
			while (commandsLoaded < targetCmd) {
				if ((uint64_t)commandsLoaded < prefixCount) {
					const uint32_t sel = pre[commandsLoaded];
					prev = (uint32_t)(prev + cmdDeltaSum(dict[sel]));
					++commandsLoaded;
					continue;
				}
				const uint64_t rem = (uint64_t)(targetCmd - commandsLoaded);
				const size_t cyc = (size_t)(((uint64_t)commandsLoaded - prefixCount) % period);
				if (cyc == 0 && rem >= period) {
					uint32_t psum = 0;
					for (uint64_t k = 0; k < period; ++k) psum += cmdDeltaSum(dict[pat[(size_t)k]]);
					const uint64_t full = rem / period;
					prev = (uint32_t)(prev + psum * (uint32_t)full);
					commandsLoaded += (size_t)(full * period);
					continue;
				}
				prev = (uint32_t)(prev + cmdDeltaSum(dict[pat[cyc]]));
				++commandsLoaded;
			}
		} else {
			return false;
		}
		notesEmitted = targetRank;
		if (mode == 2)
			cyclePos = targetCmd >= prefixCount ? (size_t)(((uint64_t)targetCmd - prefixCount) % period) : 0;
		pendingElem = 4;
		haveCmd = true;
		return true;
	}

	// Advance k notes without producing values. The next next() call returns
	// the value at rank notesEmitted + k. Command dictionaries and repeating
	// periods are skipped as whole commands.
	bool skipNotes(size_t k) {
		if (bad || k > n - notesEmitted) return false;
		if (k == 0) return true;
		if (haveCmd && pendingElem < 4) {
			const size_t avail = 4 - (size_t)pendingElem;
			const size_t take = std::min(k, avail);
			for (size_t i = 0; i < take; ++i)
				prev = (uint32_t)(prev + (uint32_t)pending[pendingElem++]);
			notesEmitted += take;
			k -= take;
			if (pendingElem >= 4) { pendingElem = 0; haveCmd = false; }
			if (k == 0) return true;
		}
		if (haveCmd && pendingElem < 4) return false;
		haveCmd = false; pendingElem = 0;
		const size_t full = k / 4;
		const size_t extra = k % 4;
		if (full > 0) {
			if (mode == 0) {
				size_t left = full;
				while (left > 0) {
					if ((size_t)(end - p) < 32) { bad = true; return false; }
					for (int e = 0; e < 4; ++e) {
						const uint64_t w = u64At(p); p += 8;
						int32_t d = 0;
						if (!fieldDelta(w, tag, d)) { bad = true; return false; }
						prev = (uint32_t)(prev + (uint32_t)d);
					}
					++commandsLoaded; --left;
				}
			} else if (mode == 1) {
				size_t left = full;
				while (left > 0) {
					if (runRemaining == 0) {
						if (runsLoaded >= runCount) { bad = true; return false; }
						uint64_t idx = 0, lenMinus = 0;
						if (!getVarint(idx) || !getVarint(lenMinus) || idx >= dict.size()) return false;
						if (lenMinus >= (uint64_t)INT64_MAX) { bad = true; return false; }
						const uint64_t len = lenMinus + 1;
						if (len > cc - commandsLoaded) { bad = true; return false; }
						runId = (uint32_t)idx; runRemaining = len; ++runsLoaded;
					}
					const size_t take = (size_t)std::min<uint64_t>((uint64_t)left, runRemaining);
					prev = (uint32_t)(prev + cmdDeltaSum(dict[runId]) * (uint32_t)take);
					runRemaining -= take; commandsLoaded += take; left -= take;
				}
			} else if (mode == 2) {
				size_t left = full;
				while (left > 0) {
					if ((uint64_t)commandsLoaded < prefixCount) {
						const uint32_t sel = pre[commandsLoaded];
						prev = (uint32_t)(prev + cmdDeltaSum(dict[sel]));
						++commandsLoaded; --left; continue;
					}
					const size_t cyc = (size_t)(((uint64_t)commandsLoaded - prefixCount) % period);
					if (cyc == 0 && (uint64_t)left >= period) {
						uint32_t psum = 0;
						for (uint64_t i = 0; i < period; ++i)
							psum += cmdDeltaSum(dict[pat[(size_t)i]]);
						const uint64_t cnt = (uint64_t)left / period;
						prev = (uint32_t)(prev + psum * (uint32_t)cnt);
						commandsLoaded += (size_t)(cnt * period);
						left -= (size_t)(cnt * period);
						continue;
					}
					prev = (uint32_t)(prev + cmdDeltaSum(dict[pat[cyc]]));
					++commandsLoaded; --left;
				}
				cyclePos = (uint64_t)commandsLoaded >= prefixCount
					? (size_t)(((uint64_t)commandsLoaded - prefixCount) % period) : 0;
			} else {
				return false;
			}
			notesEmitted += full * 4;
		}
		if (extra > 0) {
			if (!loadCommand()) return false;
			for (size_t i = 0; i < extra; ++i)
				prev = (uint32_t)(prev + (uint32_t)pending[pendingElem++]);
			notesEmitted += extra;
		}
		return true;
	}

	bool seekState(FieldSeekState& st) const {
		st = FieldSeekState();
		if (bad) return false;
		st.prev = prev;
		if (mode != 1) return true;
		if (runsLoaded > UINT32_MAX || runRemaining > UINT32_MAX || runId > UINT32_MAX) return false;
		const uint64_t off = (uint64_t)(p - start);
		if (off > UINT32_MAX) return false;
		st.byteOffset = (uint32_t)off;
		st.runsLoaded = (uint32_t)runsLoaded;
		st.runRemaining = (uint32_t)runRemaining;
		st.runId = runId;
		return true;
	}

	bool seekToRank(size_t rank, const FieldSeekState& st) {
		if (bad || rank > n || (rank & 3u) != 0) return false;
		const size_t cd = rank / 4;
		switch (mode) {
		case 0: {
			const size_t len = (size_t)(end - start);
			const uint64_t off = 1ull + (uint64_t)cd * 32ull;
			if (off > len) return false;
			p = start + (size_t)off;
			runsLoaded = runRemaining = 0; runId = 0;
			break;
		}
		case 1: {
			if (st.runsLoaded > runCount) return false;
			if ((uint64_t)st.runRemaining > cc - cd) return false;
			if (st.runRemaining > 0 && (st.runsLoaded == 0 || (size_t)st.runId >= dict.size())) return false;
			if ((size_t)st.byteOffset > (size_t)(end - start)) return false;
			p = start + st.byteOffset;
			runsLoaded = st.runsLoaded;
			runRemaining = st.runRemaining;
			runId = st.runId;
			break;
		}
		case 2:
			p = end;
			runsLoaded = runRemaining = 0; runId = 0;
			break;
		default:
			return false;
		}
		prev = st.prev;
		if (mode == 2 && (uint64_t)cd >= prefixCount)
			cyclePos = (size_t)(((uint64_t)cd - prefixCount) % period);
		else
			cyclePos = 0;
		commandsLoaded = cd;
		notesEmitted = rank;
		pendingElem = 0;
		haveCmd = false;
		bad = false;
		return true;
	}

	bool finish() {
		if (bad || notesEmitted != n || commandsLoaded != cc) return false;
		if (mode == 1 && (runsLoaded != runCount || runRemaining != 0)) return false;
		return p == end;
	}
};

// Lane-based block candidate: global lane order stays in one stream, and each
// present lane gets its own F6B2 stream set with its own seek checkpoints.
// The outer block also has seek checkpoints (lane-order state plus per-lane
// local counts), so partial reads start from a nearby checkpoint and stream
// only the lanes they touch. The smaller encoding wins for every multi-lane
// block.
static std::vector<uint8_t> encodeLaneBlockCandidate(const ChartNote* notes, size_t n,
		int innerThreads, const uint32_t* laneCounts, uint32_t present) {
	if (present < 2) return {};
	std::vector<uint32_t> laneIds;
	int laneIndex[256];
	for (int l = 0; l < 256; ++l) laneIndex[l] = -1;
	for (int l = 0; l < 256; ++l) {
		if (laneCounts[l] != 0) {
			laneIndex[l] = (int)laneIds.size();
			laneIds.push_back((uint32_t)l);
		}
	}
	std::vector<std::vector<ChartNote>> laneNotes(laneIds.size());
	std::vector<uint32_t> laneSeq(n);
	try {
		for (size_t k = 0; k < laneIds.size(); ++k)
			laneNotes[k].reserve(laneCounts[laneIds[k]]);
		for (size_t i = 0; i < n; ++i) {
			const uint32_t l = chart_laneOf(notes[i]);
			laneSeq[i] = l;
			laneNotes[(size_t)laneIndex[l]].push_back(notes[i]);
		}
	} catch (...) {
		return {};
	}
	const uint8_t startLane = (uint8_t)chart_laneOf(notes[0]);
	std::vector<uint8_t> order = encodeFieldStream(laneSeq, startLane, kLaneTag);
	if (order.empty() || order.size() > UINT32_MAX) return {};
	std::vector<std::vector<uint8_t>> laneBlocks(laneIds.size());
	for (size_t k = 0; k < laneIds.size(); ++k) {
		laneBlocks[k] = encodeBlockFlat(laneNotes[k].data(), laneNotes[k].size(), innerThreads);
		if (laneBlocks[k].empty() || laneBlocks[k].size() > UINT32_MAX) return {};
	}
	ByteWriter w;
	w.put32(kLaneBlockMagic);
	w.put32((uint32_t)n);
	w.put32((uint32_t)laneIds.size());
	w.put32((uint32_t)order.size());
	w.put32((uint32_t)startLane);
	w.put32(0);
	for (int i = 0; i < 10; ++i) w.put32(0); // pad header to 64 bytes
	for (size_t k = 0; k < laneIds.size(); ++k) {
		w.put32(laneIds[k]);
		w.put32((uint32_t)laneNotes[k].size());
		w.put32((uint32_t)laneBlocks[k].size());
		w.put32(0);
	}
	w.putBytes(order.data(), order.size());
	for (size_t k = 0; k < laneBlocks.size(); ++k)
		w.putBytes(laneBlocks[k].data(), laneBlocks[k].size());
	const uint32_t stride = kSeekStride;
	if (n > stride) {
		const uint64_t cpCount = ((uint64_t)n - 1) / stride;
		const size_t recBytes = 28ull + laneIds.size() * 4ull;
		if (cpCount == 0 || cpCount > UINT32_MAX || cpCount > (1ull << 30) / recBytes) return {};
		const size_t rawBytes = (size_t)(cpCount * recBytes);
		std::vector<uint8_t> raw;
		try { raw.assign(rawBytes, 0); } catch (...) { return {}; }
		FieldCursor oc;
		if (!oc.init(order.data(), order.size(), n, startLane, kLaneTag)) return {};
		std::vector<uint32_t> counts(laneIds.size(), 0);
		size_t noteCursor = 0;
		for (uint64_t k = 1; k <= cpCount; ++k) {
			const uint32_t R = (uint32_t)(k * (uint64_t)stride);
			while (noteCursor < R) {
				++counts[(size_t)laneIndex[laneSeq[noteCursor]]];
				++noteCursor;
			}
			if (!oc.skipToCheckpoint(R)) return {};
			FieldSeekState os;
			if (!oc.seekState(os)) return {};
			uint8_t* rec = raw.data() + (size_t)(k - 1) * recBytes;
			w64At(rec, dbits(notes[R - 1].pos));
			w32At(rec + 8, os.prev);
			w32At(rec + 12, os.byteOffset);
			w32At(rec + 16, os.runsLoaded);
			w32At(rec + 20, os.runRemaining);
			w32At(rec + 24, os.runId);
			for (size_t li = 0; li < laneIds.size(); ++li)
				w32At(rec + 28 + li * 4, counts[li]);
		}
		const std::vector<uint8_t> frame = zstdWrapChecksum(raw);
		if (frame.empty() || 4ull + frame.size() > UINT32_MAX) return {};
		w32At(w.b.data() + 20, (uint32_t)(4 + frame.size()));
		w.put32(stride);
		w.putBytes(frame.data(), frame.size());
	}
	return w.b;
}

// Sequential position reader for all six position modes. It returns the
// exact position and whether a duration follows for every note from rank 0.
struct PositionReader {
	BlockView v;
	bool tickMode = false;
	bool anyDur = false, anyNeg = false;
	// tick modes
	int innerMode = 1;
	int64_t tick = 0;
	double tickScale = 1.0;
	size_t tickIndex = 0;
	bool haveGapCursor = false;
	RleDictCursor gapCur;
	ByteInput tickIn;
	ZstdByteStream zs;
	BitPlaneReader durR;
	// double modes
	size_t dblIndex = 0;
	std::vector<uint8_t> planes;
	uint64_t xorPrev = 0;
	std::vector<uint64_t> storedChunk;
	size_t currentChunk = (size_t)-1;
	std::vector<uint32_t> chunkSizes;
	std::vector<uint64_t> chunkOffsets;
	uint32_t chunkCount = 0;
	BitPlaneReader negR;
	bool initialized = false, bad = false;
	// One pushed-back position lets the sequential skip fallback inspect the
	// next position without consuming it.
	bool hasPending = false;
	double pendingPos = 0.0;
	bool pendingHasDur = false;

	bool loadChunk(size_t c) {
		if (c >= chunkCount) { bad = true; return false; }
		const size_t base = c * (size_t)kXorChunkNotes;
		const size_t len = std::min<size_t>((size_t)kXorChunkNotes, (size_t)v.n - base);
		if (!decodePositionXorZstd(v.posP + chunkOffsets[c], chunkSizes[c], len, storedChunk, &planes)) {
			bad = true; return false;
		}
		currentChunk = c;
		return true;
	}

	bool init(const BlockView& view) {
		v = view;
		tickMode = isTickPosMode(v.posMode);
		anyDur = (v.flags & 1u) != 0;
		anyNeg = (v.flags & 2u) != 0;
		initialized = false; bad = false;
		hasPending = false; pendingPos = 0.0; pendingHasDur = false;
		if (tickMode) {
			if (v.lens[6] != 0) return false;
			if (anyDur) {
				if (v.lens[5] == 0 || !durR.init(v.hasDurP, v.lens[5], v.n)) return false;
			} else {
				if (v.lens[5] != 0) return false;
				durR.initNone(v.n);
			}
			innerMode = (v.posMode == 0 || v.posMode == 4) ? 0 : 1;
			if (v.posMode == 4 || v.posMode == 5) {
				const uint64_t maxOut = (uint64_t)v.n * 12ull + (1ull << 20);
				if (maxOut > (uint64_t)(size_t)-1) return false;
				if (!zs.init(v.posP, v.lens[3], maxOut)) return false;
				tickIn.initZstd(&zs);
			} else {
				tickIn.initMem(v.posP, v.lens[3]);
			}
			if (innerMode == 0) {
				haveGapCursor = true;
				if (!gapCur.init(tickIn, v.n > 0 ? (uint64_t)v.n - 1 : 0, true, v.n)) return false;
				// Every gap value must fit in int64 before per-note tick adds.
				for (uint64_t g : gapCur.dict) if (g > (uint64_t)INT64_MAX) return false;
			} else {
				haveGapCursor = false;
			}
			tick = v.firstTick; tickIndex = 0;
			tickScale = std::ldexp(1.0, -(int)v.E);
		} else {
			if (v.lens[5] != 0) return false;
			if (anyNeg) {
				if (v.lens[6] == 0 || !negR.init(v.negP, v.lens[6], v.n)) return false;
			} else {
				if (v.lens[6] != 0) return false;
				negR.initNone(v.n);
			}
			dblIndex = 0; xorPrev = 0; currentChunk = (size_t)-1;
			if (v.posMode == 2) {
				if (v.n > kXorLegacyMax) return false;
				const size_t expected = (size_t)v.n * 8;
				if (!zstdUnwrap(v.posP, v.lens[3], planes, expected)) return false;
				if (planes.size() != expected) return false;
			} else if (v.posMode == 3) {
				if (v.lens[3] != (uint64_t)v.n * 8) return false;
			} else if (v.posMode == 6) {
				if (v.lens[3] < 8 || u32At(v.posP) != kXorChunkNotes) return false;
				chunkCount = u32At(v.posP + 4);
				const uint64_t expected = ((uint64_t)v.n + kXorChunkNotes - 1) / kXorChunkNotes;
				if (chunkCount == 0 || (uint64_t)chunkCount != expected) return false;
				const uint64_t table = 8ull + (uint64_t)chunkCount * 4ull;
				if (table > v.lens[3]) return false;
				chunkSizes.resize(chunkCount);
				chunkOffsets.resize(chunkCount);
				uint64_t off = table;
				for (uint32_t c = 0; c < chunkCount; ++c) {
					const uint32_t sz = u32At(v.posP + 8 + (size_t)c * 4);
					if (sz == 0 || sz > v.lens[3] - off) return false;
					chunkSizes[c] = sz;
					chunkOffsets[c] = off;
					off += sz;
				}
				if (off != v.lens[3]) return false;
				storedChunk.clear();
			} else {
				return false;
			}
		}
		initialized = true;
		return true;
	}

	bool seekToRank(uint32_t rank, const SeekRecord& rec) {
		if (!initialized || bad || rank >= v.n) return false;
		hasPending = false;
		if (rank == 0) return true;
		if (tickMode) {
			tick = (int64_t)rec.posOrTick;
			tickIndex = rank;
			if (innerMode == 1) {
				if (!tickIn.seekTo(rec.gap.byteOffset)) { bad = true; return false; }
			} else {
				if (!gapCur.restore((uint64_t)rank - 1, rec.gap)) { bad = true; return false; }
			}
			if (anyDur && !durR.restore(rank, rec.hasDur)) { bad = true; return false; }
		} else {
			if (v.posMode == 2) return false; // legacy single-frame XOR cannot jump
			dblIndex = rank;
			if (v.posMode == 6) currentChunk = (size_t)-1;
			if (anyNeg && !negR.restore(rank, rec.neg)) { bad = true; return false; }
		}
		return true;
	}

	FVC_HOT_INLINE bool nextTick(double& pos, bool& hasDur) {
		if (tickIndex >= v.n) return false;
		if (tickIndex > 0) {
			uint64_t gap = 0;
			if (innerMode == 1) {
				if (!tickIn.getVarint(gap)) { bad = true; return false; }
				if (gap > (uint64_t)INT64_MAX) { bad = true; return false; }
			} else {
				if (!gapCur.next(gap)) { bad = true; return false; }
			}
			const int64_t g = (int64_t)gap;
			if (tick > 0 && g > INT64_MAX - tick) { bad = true; return false; }
			tick += g;
		}
		pos = (double)tick * tickScale;
		++tickIndex;
		if (anyDur) {
			uint8_t b = 0;
			if (!durR.next(b)) { bad = true; return false; }
			hasDur = b != 0;
		} else {
			hasDur = false;
		}
		return true;
	}

	FVC_HOT_INLINE bool next(double& pos, bool& hasDur) {
		if (!initialized || bad) return false;
		if (hasPending) {
			pos = pendingPos; hasDur = pendingHasDur; hasPending = false;
			return true;
		}
		if (tickMode) return nextTick(pos, hasDur);
		if (dblIndex >= v.n) return false;
		uint64_t sb = 0;
		if (v.posMode == 3) {
			sb = u64At(v.posP + dblIndex * 8);
		} else if (v.posMode == 2) {
			uint64_t x = 0;
			for (int b = 0; b < 8; ++b) x |= (uint64_t)planes[(size_t)b * v.n + dblIndex] << (8 * b);
			xorPrev ^= x;
			sb = xorPrev;
		} else if (v.posMode == 6) {
			const size_t c = dblIndex / (size_t)kXorChunkNotes;
			if (c != currentChunk) {
				if (!loadChunk(c)) return false;
			}
			const size_t off = dblIndex - c * (size_t)kXorChunkNotes;
			if (off >= storedChunk.size()) { bad = true; return false; }
			sb = storedChunk[off];
		} else {
			bad = true; return false;
		}
		hasDur = (sb & kSignBit) != 0;
		double mag = bitsToDouble(sb & ~kSignBit);
		bool neg = false;
		if (anyNeg) {
			uint8_t b = 0;
			if (!negR.next(b)) { bad = true; return false; }
			neg = b != 0;
		}
		pos = neg ? -mag : mag;
		++dblIndex;
		return true;
	}

	static bool addTickChecked(int64_t cur, uint64_t add, int64_t& out) {
		if (cur >= 0) {
			if (add > (uint64_t)(INT64_MAX - cur)) return false;
			out = cur + (int64_t)add;
			return true;
		}
		const uint64_t mag = (uint64_t)(-(cur + 1)) + 1ull;
		if (add < mag) {
			out = -(int64_t)(mag - add);
			return true;
		}
		const uint64_t positive = add - mag;
		if (positive > (uint64_t)INT64_MAX) return false;
		out = (int64_t)positive;
		return true;
	}

	// Advance the position stream until the next position is >= target (or the
	// stream ends). skipped counts positions below target; skippedDur counts
	// the ones that had a duration. Tick-RLE mode jumps with arithmetic on the
	// gap dictionary/period; other modes walk sequentially without allocating.
	bool skipToAtLeast(double target, uint32_t& skipped, uint64_t& skippedDur) {
		skipped = 0; skippedDur = 0;
		if (!initialized || bad) return false;
		if (!(target == target)) return false;
		if (!tickMode || innerMode != 0) {
			for (;;) {
				double p = 0.0; bool hd = false;
				if (hasPending) { p = pendingPos; hd = pendingHasDur; }
				else if (!next(p, hd)) break;
				if (p >= target) {
					if (!hasPending) {
						hasPending = true; pendingPos = p; pendingHasDur = hd;
					}
					break;
				}
				if (hasPending) hasPending = false;
				++skipped;
				if (hd) ++skippedDur;
			}
			return !bad;
		}
		if (hasPending) {
			if (pendingPos >= target) return true;
			++skipped;
			if (pendingHasDur) ++skippedDur;
			hasPending = false;
			for (;;) {
				double p = 0.0; bool hd = false;
				if (!next(p, hd)) break;
				if (p >= target) {
					hasPending = true; pendingPos = p; pendingHasDur = hd;
					break;
				}
				++skipped;
				if (hd) ++skippedDur;
			}
			return !bad;
		}
		if (tickIndex >= v.n) return true;
		if (tickIndex == 0) {
			const double p0 = (double)tick * tickScale;
			if (p0 >= target) return true;
			++skipped;
			if (anyDur) {
				uint8_t b = 0;
				if (!durR.next(b)) { bad = true; return false; }
				if (b) ++skippedDur;
			}
			tickIndex = 1; // tick stays firstTick; gapCur.produced stays 0
		}
		if (tickIndex >= v.n) return true;
		const double scaled = target * std::ldexp(1.0, (int)v.E);
		int64_t targetTick = INT64_MIN;
		if (scaled >= (double)INT64_MAX) {
			targetTick = INT64_MAX;
		} else if (scaled > (double)INT64_MIN) {
			const double c = std::ceil(scaled);
			if (c <= (double)INT64_MIN) targetTick = INT64_MIN;
			else if (c >= (double)INT64_MAX) targetTick = INT64_MAX;
			else targetTick = (int64_t)c;
		}
		for (int it = 0; it < 4; ++it) {
			const double pp = (double)targetTick * tickScale;
			if (pp < target) {
				if (targetTick == INT64_MAX) break;
				++targetTick;
			} else if (targetTick > INT64_MIN
					&& (double)(targetTick - 1) * tickScale >= target) {
				--targetTick;
			} else {
				break;
			}
		}
		if (targetTick <= tick) return true;
		const uint64_t need = (uint64_t)targetTick - (uint64_t)tick;
		const uint64_t maxSteps = (uint64_t)v.n - tickIndex;
		if (maxSteps == 0) return true;
		uint64_t consumed = 0, sum = 0;
		bool reached = false;
		if (!gapCur.skipToReachSum(need, maxSteps, consumed, sum, reached)) {
			bad = true; return false;
		}
		(void)reached;
		if (consumed > 0) {
			int64_t newTick = 0;
			if (!addTickChecked(tick, sum, newTick)) { bad = true; return false; }
			tick = newTick;
			tickIndex += (size_t)consumed;
			skipped += (uint32_t)consumed;
			if (anyDur) {
				uint64_t ones = 0;
				if (!durR.skipAndCount((size_t)consumed, ones)) { bad = true; return false; }
				skippedDur += ones;
			}
		}
		return true;
	}

	// Fast fill for one rank chunk [start, end) of a contiguous RLE tick
	// block (modes 0/4). Writes positions and zero durations; fields are
	// filled by the caller while the chunk is cache-hot. Cursor state stays
	// exactly the same as repeated next() calls; caller calls finish().
	bool fillTickRleChunk(ChartNote* dst, uint32_t start, uint32_t end,
			std::vector<uint8_t>* hasDurBits, uint64_t& durCount) {
		if (!initialized || bad || !tickMode || innerMode != 0 || !haveGapCursor
				|| gapCur.sub != 0 || gapCur.bad || start != tickIndex
				|| start >= end || end > v.n || !dst) return false;
		int64_t t = tick;
		const double scale = tickScale;
		RleDictCursor& gc = gapCur;
		const bool trackBits = hasDurBits && !hasDurBits->empty();
		durCount = 0;
		uint32_t i = start;
		if (i == 0) {
			dst[0].pos = (double)t * scale;
			dst[0].dur = 0.0;
			if (anyDur) {
				uint8_t b = 0;
				if (!durR.next(b)) { bad = true; return false; }
				if (b) {
					++durCount;
					if (trackBits) (*hasDurBits)[0] |= 1u;
				}
			}
			i = 1;
		}
		if (!anyDur) {
			uint64_t rLoaded = gc.runsLoaded, rCount = gc.runCount;
			uint64_t rRem = gc.runRemaining, rVal = gc.runValue;
			uint64_t produced = gc.produced;
			const uint64_t limit = gc.limit;
			const uint64_t* dictP = gc.dict.data();
			const size_t dictN = gc.dict.size();
			ByteInput in = gc.in;
			bool failed = false;
			while (i < end) {
				if (rRem == 0) {
					if (rLoaded >= rCount) { failed = true; break; }
					uint64_t idx = 0, lenMinus = 0;
					if (!in.getVarint2(idx, lenMinus) || idx >= dictN
							|| lenMinus >= (uint64_t)INT64_MAX) { failed = true; break; }
					const uint64_t runLen = lenMinus + 1;
					if (produced > limit || runLen > limit - produced) { failed = true; break; }
					rVal = dictP[idx];
					rRem = runLen;
					++rLoaded;
				}
				uint64_t len = rRem;
				if (len > (uint64_t)(end - i)) len = (uint64_t)(end - i);
				const int64_t g = (int64_t)rVal;
				if (g == 0) {
					const double pos = (double)t * scale;
					for (uint64_t k = 0; k < len; ++k) {
						dst[i].pos = pos;
						dst[i].dur = 0.0;
						++i;
					}
				} else {
					for (uint64_t k = 0; k < len; ++k) {
						if (t > 0 && g > INT64_MAX - t) { failed = true; break; }
						t += g;
						dst[i].pos = (double)t * scale;
						dst[i].dur = 0.0;
						++i;
					}
					if (failed) break;
				}
				rRem -= len;
				produced += len;
			}
			gc.in = in;
			gc.runsLoaded = rLoaded;
			gc.runRemaining = rRem;
			gc.runValue = rVal;
			gc.produced = produced;
			if (failed) { gc.bad = true; bad = true; return false; }
		} else {
			while (i < end) {
				if (gc.runRemaining == 0) {
					if (gc.produced >= gc.limit || !gc.loadRun()) { bad = true; return false; }
				}
				uint64_t len = gc.runRemaining;
				if (len > (uint64_t)(end - i)) len = (uint64_t)(end - i);
				const int64_t g = (int64_t)gc.runValue;
				for (uint64_t k = 0; k < len; ++k) {
					if (t > 0 && g > INT64_MAX - t) { bad = true; return false; }
					t += g;
					dst[i].pos = (double)t * scale;
					dst[i].dur = 0.0;
					uint8_t b = 0;
					if (!durR.next(b)) { bad = true; return false; }
					if (b) {
						++durCount;
						if (trackBits) (*hasDurBits)[i >> 3] |= (uint8_t)(1u << (i & 7u));
					}
					++i;
				}
				gc.runRemaining -= len;
				gc.produced += len;
			}
		}
		tick = t;
		tickIndex = end;
		return true;
	}

	bool finish() {
		if (!initialized || bad) return false;
		if (tickMode) {
			if (tickIndex != v.n) return false;
			// Mode 0/4 gaps are read through gapCur, which owns its copy of the
			// input cursor; finish that cursor and check the stream once there.
			if (haveGapCursor) {
				if (!gapCur.finish()) return false;
			} else if (!tickIn.atEnd()) {
				return false;
			}
			if (anyDur && !durR.finish()) return false;
			return true;
		}
		if (dblIndex != v.n) return false;
		if (anyNeg && !negR.finish()) return false;
		return true;
	}
};

// Seek checkpoint table loader. The table is a zstd frame of fixed-size
// records; record 0 is rank stride, record k is rank (k+1)*stride. The first
// 8 bytes of each record hold the position at rank R-1, so rank and bound
// reads can binary-search checkpoints before restoring any cursor.
struct SeekTable {
	bool present = false;
	uint32_t stride = 0;
	uint32_t count = 0;
	std::vector<uint8_t> raw;

	const uint8_t* record(size_t i) const {
		return raw.data() + i * (size_t)kSeekRecordBytes;
	}
};

static bool loadSeekTable(const BlockView& v, SeekTable& out) {
	out.present = false; out.stride = 0; out.count = 0; out.raw.clear();
	if (v.seekLen == 0) return true; // pre-checkpoint block: scan from rank 0
	out.present = true;
	if (v.seekLen < 8 || !v.seekP) return false;
	out.stride = u32At(v.seekP);
	if (out.stride != seekStrideForMode(v.posMode)) return false;
	if (v.posMode == 2) return false; // legacy full-frame XOR has no jump state
	if (v.n <= out.stride) return false;
	const uint64_t cnt = ((uint64_t)v.n - 1) / out.stride;
	if (cnt == 0 || cnt > UINT32_MAX) return false;
	const uint64_t rawBytes = cnt * (uint64_t)kSeekRecordBytes;
	if (rawBytes > (uint64_t)((size_t)-1) || rawBytes > (1ull << 30)) return false;
	if (!zstdUnwrap(v.seekP + 4, (size_t)v.seekLen - 4, out.raw, (size_t)rawBytes)) return false;
	if (out.raw.size() != (size_t)rawBytes) return false;
	out.count = (uint32_t)cnt;
	return true;
}

static double seekPosBefore(const BlockView& v, const uint8_t* rec) {
	if (isTickPosMode(v.posMode))
		return std::ldexp((double)(int64_t)u64At(rec), -(int)v.E);
	return bitsToDouble(u64At(rec));
}

// Build and append the seek checkpoint table to a freshly encoded block.
static bool appendSeekCheckpoints(std::vector<uint8_t>& block, const SeekCheckpointHints* hints) {
	BlockView v;
	if (!v.parse(block.data(), block.size())) return false;
	const uint32_t stride = seekStrideForMode(v.posMode);
	if (v.n <= stride) return true;
	if (v.posMode == 2) return false;
	const uint64_t cpCount = ((uint64_t)v.n - 1) / stride;
	if (cpCount == 0 || cpCount > UINT32_MAX) return false;
	const uint64_t rawBytes = cpCount * (uint64_t)kSeekRecordBytes;
	if (rawBytes > (uint64_t)((size_t)-1)) return false;
	std::vector<uint8_t> raw((size_t)rawBytes, 0);

	const bool tickMode = isTickPosMode(v.posMode);
	const bool anyDur = (v.flags & 1u) != 0;
	const bool anyNeg = (v.flags & 2u) != 0;
	if (anyDur && v.lens[4] == 0) return false;

	FieldCursor lc, tc, ic;
	if (!lc.init(v.laneP, v.lens[0], v.n, v.startLane, kLaneTag)) return false;
	if (!tc.init(v.typeP, v.lens[1], v.n, v.startType, kTypeTag)) return false;
	if (!ic.init(v.indexP, v.lens[2], v.n, v.startIndex, kIndexTag)) return false;
	const bool haveHint = hints && hints->gap.size() == cpCount && hints->tick.size() == cpCount;
	const bool haveDurHint = hints && hints->durBefore.size() == cpCount;
	const bool fastMode = (v.posMode == 0 || v.posMode == 4) && !anyNeg
		&& (!anyDur || (haveHint && haveDurHint));
	if (fastMode) {
		size_t cpi = 0;
		if (haveHint && (!anyDur || haveDurHint)) {
#ifdef CHART_FILE_TEST
			if (anyDur) g_testDurHintFastCount.fetch_add(1, std::memory_order_relaxed);
#endif
			RleDictCursor durCur;
			BitPlaneReader durR;
			if (anyDur) {
				if (v.lens[4] == 0 || v.lens[5] == 0 || v.lens[6] != 0) return false;
				ByteInput din;
				din.initMem(v.durP, v.lens[4]);
				if (!durCur.init(din, (uint64_t)v.n, false, (uint64_t)v.n)) return false;
				if (!durR.init(v.hasDurP, v.lens[5], v.n)) return false;
			}
			uint64_t durProduced = 0;
			for (uint64_t k = 1; k <= cpCount; ++k) {
				const uint32_t rank = (uint32_t)(k * (uint64_t)stride);
				SeekRecord rec{};
				rec.posOrTick = (uint64_t)hints->tick[(size_t)(k - 1)];
				rec.gap = hints->gap[(size_t)(k - 1)];
				if (anyDur) {
					if (!durR.skipTo(rank) || !durR.seekState(rec.hasDur)) return false;
					const uint32_t db = hints->durBefore[(size_t)(k - 1)];
					if ((uint64_t)db < durProduced) return false;
					if ((uint64_t)db > durProduced) {
						if (!durCur.skip((uint64_t)db - durProduced)) return false;
						durProduced = db;
					}
					rec.durBefore = db;
					if (!durCur.seekState(rec.dur)) return false;
				}
				if (!lc.skipToCheckpoint(rank) || !tc.skipToCheckpoint(rank)
						|| !ic.skipToCheckpoint(rank)) return false;
				if (!lc.seekState(rec.field[0]) || !tc.seekState(rec.field[1])
						|| !ic.seekState(rec.field[2])) return false;
				writeSeekRecord(raw.data() + cpi * (size_t)kSeekRecordBytes, rec);
				++cpi;
			}
			if (anyDur) {
				if (!durR.skipTo(v.n) || !durR.finish()) return false;
				const uint32_t totalDur = hints->durTotal;
				if ((uint64_t)totalDur < durProduced) return false;
				if (!durCur.skip((uint64_t)totalDur - durProduced)) return false;
				if (durCur.produced != totalDur) return false;
				if (durCur.sub == 0 && (durCur.runsLoaded != durCur.runCount || durCur.runRemaining != 0))
					return false;
				if (!durCur.in.atEnd()) return false;
			} else if (v.lens[4] != 0 || v.lens[5] != 0 || v.lens[6] != 0) {
				return false;
			}
		} else {
			PositionReader pr;
			if (!pr.init(v)) return false;
			uint64_t consumedGaps = 0;
			for (uint64_t k = 1; k <= cpCount; ++k) {
				const uint32_t rank = (uint32_t)(k * (uint64_t)stride);
				const uint64_t targetGaps = (uint64_t)rank - 1;
				const uint64_t addGaps = targetGaps - consumedGaps;
				uint64_t sum = 0;
				if (addGaps != 0 && !pr.gapCur.skipSum(addGaps, sum)) return false;
				consumedGaps = targetGaps;
				if (sum > (uint64_t)INT64_MAX) return false;
				const int64_t addTick = (int64_t)sum;
				if (addTick > 0 && pr.tick > INT64_MAX - addTick) return false;
				pr.tick += addTick;
				SeekRecord rec{};
				rec.posOrTick = (uint64_t)pr.tick;
				if (!pr.gapCur.seekState(rec.gap)) return false;
				if (!lc.skipToCheckpoint(rank) || !tc.skipToCheckpoint(rank)
						|| !ic.skipToCheckpoint(rank)) return false;
				if (!lc.seekState(rec.field[0]) || !tc.seekState(rec.field[1])
						|| !ic.seekState(rec.field[2])) return false;
				writeSeekRecord(raw.data() + cpi * (size_t)kSeekRecordBytes, rec);
				++cpi;
			}
			const uint64_t totalGaps = (uint64_t)v.n - 1;
			const uint64_t remGaps = totalGaps - consumedGaps;
			uint64_t tailSum = 0;
			if (remGaps != 0 && !pr.gapCur.skipSum(remGaps, tailSum)) return false;
			if (tailSum > (uint64_t)INT64_MAX) return false;
			const int64_t tailTick = (int64_t)tailSum;
			if (tailTick > 0 && pr.tick > INT64_MAX - tailTick) return false;
			pr.tick += tailTick;
			pr.tickIndex = v.n;
			if (!pr.finish()) return false;
			if (v.lens[4] != 0) return false;
		}
		const uint32_t tailStart = (uint32_t)((uint64_t)cpCount * stride);
		for (uint32_t i = tailStart; i < v.n; ++i) {
			uint32_t a = 0, b = 0, c = 0;
			if (!lc.next(a) || !tc.next(b) || !ic.next(c)) return false;
		}
		if (!lc.finish() || !tc.finish() || !ic.finish()) return false;
		if (cpi != cpCount) return false;
		const std::vector<uint8_t> frame = zstdWrapChecksum(raw);
		if (frame.empty()) return false;
		if (4ull + frame.size() > UINT32_MAX) return false;
		ByteWriter sw;
		sw.put32(stride);
		sw.putBytes(frame.data(), frame.size());
		if (sw.b.size() > UINT32_MAX) return false;
		w32At(block.data() + 60, (uint32_t)sw.b.size());
		block.insert(block.end(), sw.b.begin(), sw.b.end());
		return true;
	}
	PositionReader pr;
	if (!pr.init(v)) return false;
	RleDictCursor durCur;
	if (anyDur) {
		ByteInput din;
		din.initMem(v.durP, v.lens[4]);
		if (!durCur.init(din, (uint64_t)v.n, false, (uint64_t)v.n)) return false;
	}

	size_t cpIdx = 0;
	uint64_t durCount = 0;
	double lastPos = 0.0;
	for (uint32_t i = 0; i < v.n; ++i) {
		if (i > 0 && (uint64_t)i % stride == 0) {
			if (cpIdx >= cpCount) return false;
			SeekRecord rec{};
			if (tickMode) {
				rec.posOrTick = (uint64_t)pr.tick;
				if (pr.innerMode == 1) {
					const uint64_t off = pr.tickIn.consumed();
					if (off > UINT32_MAX) return false;
					rec.gap.byteOffset = (uint32_t)off;
				} else if (!pr.gapCur.seekState(rec.gap)) {
					return false;
				}
			} else {
				rec.posOrTick = dbits(lastPos);
			}
			if (!lc.seekState(rec.field[0]) || !tc.seekState(rec.field[1])
				|| !ic.seekState(rec.field[2])) return false;
			if (durCount > UINT32_MAX) return false;
			rec.durBefore = (uint32_t)durCount;
			if (anyDur && !durCur.seekState(rec.dur)) return false;
			if (tickMode) {
				if (anyDur && !pr.durR.seekState(rec.hasDur)) return false;
			} else if (anyNeg) {
				if (!pr.negR.seekState(rec.neg)) return false;
			}
			writeSeekRecord(raw.data() + cpIdx * (size_t)kSeekRecordBytes, rec);
			++cpIdx;
		}
		double pos = 0.0;
		bool hasDur = false;
		if (!pr.next(pos, hasDur)) return false;
		lastPos = pos;
		uint32_t f0 = 0, f1 = 0, f2 = 0;
		if (!lc.next(f0) || !tc.next(f1) || !ic.next(f2)) return false;
		if (anyDur && hasDur) {
			if (!durCur.skip(1)) return false;
			++durCount;
		}
	}
	if (cpIdx != cpCount) return false;
	if (!pr.finish() || !lc.finish() || !tc.finish() || !ic.finish()) return false;
	if (anyDur) {
		if (durCur.produced != durCount) return false;
		if (durCur.sub == 0 && (durCur.runsLoaded != durCur.runCount || durCur.runRemaining != 0)) return false;
		if (!durCur.in.atEnd()) return false;
	} else if (v.lens[4] != 0) {
		return false;
	}

	const std::vector<uint8_t> frame = zstdWrapChecksum(raw);
	if (frame.empty()) return false;
	if (4ull + frame.size() > UINT32_MAX) return false;
	ByteWriter sw;
	sw.put32(stride);
	sw.putBytes(frame.data(), frame.size());
	if (sw.b.size() > UINT32_MAX) return false;
	w32At(block.data() + 60, (uint32_t)sw.b.size());
	block.insert(block.end(), sw.b.begin(), sw.b.end());
	return true;
}

// Compatibility wrappers used by tests and small callers. All decoding goes
// through the streaming cursors above so there is only one decoder per stream.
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

// Window + scratch helpers. The scratch vector is owned by the caller; its
// capacity always grows in powers of two (starting at 64 notes).
struct WindowFilter {
	double from = -1e300;
	double to = 1e300;
	double skipGap = 0.0;
	double lastPos = 0.0;
	bool haveLast = false;
	bool stopped = false;

	WindowFilter() = default;
	WindowFilter(double f, double t, double s) : from(f), to(t), skipGap(s > 0.0 ? s : 0.0) {}

	enum Result { Reject, Accept, Stop };
	Result feed(double pos) {
		if (stopped) return Stop;
		if (!(pos >= from)) return Reject; // below from or NaN
		if (pos >= to) { stopped = true; return Stop; }
		if (haveLast) {
			if (!(pos > lastPos)) return Accept; // same-position chord
			if (skipGap > 0.0 && pos - lastPos < skipGap) return Reject;
		}
		haveLast = true;
		lastPos = pos;
		return Accept;
	}
};

static inline bool isPowerOfTwoSize(size_t x) {
	return x != 0 && (x & (x - 1)) == 0;
}

static bool growScratchPowerOfTwo(std::vector<ChartNote>& v, size_t need) {
	if (need <= v.capacity() && isPowerOfTwoSize(v.capacity())) return true;
	size_t needCap = v.capacity() > need ? v.capacity() : need;
	if (needCap < 64) needCap = 64;
	size_t cap = 64;
	while (cap < needCap) {
		if (cap > ((size_t)-1) / 2) return false;
		cap <<= 1;
	}
	try { v.reserve(cap); } catch (...) { return false; }
	return true;
}

static bool appendScratchNote(std::vector<ChartNote>& v, const ChartNote& note) {
	if (v.size() >= v.capacity() || !isPowerOfTwoSize(v.capacity())) {
		if (!growScratchPowerOfTwo(v, v.size() + 1)) return false;
	}
	v.push_back(note);
	return true;
}

static bool appendScratchId(std::vector<int64_t>& v, int64_t id) {
	if (v.size() >= v.capacity() || !isPowerOfTwoSize(v.capacity())) {
		size_t needCap = v.capacity() > v.size() + 1 ? v.capacity() : v.size() + 1;
		if (needCap < 64) needCap = 64;
		size_t cap = 64;
		while (cap < needCap) {
			if (cap > ((size_t)-1) / 2) return false;
			cap <<= 1;
		}
		try { v.reserve(cap); } catch (...) { return false; }
	}
	v.push_back(id);
	return true;
}

// Outer lane-block seek table: u32 stride followed by a zstd frame of fixed
// records. Each record holds the double bits of pos[R-1], the five-word
// FieldSeekState of the global lane-order cursor, and one u32 local count per
// lane at rank R.
struct LaneSeekTable {
	bool present = false;
	uint32_t stride = 0, count = 0, laneCount = 0;
	std::vector<uint8_t> raw;

	size_t recordBytes() const { return 28u + (size_t)laneCount * 4u; }
	const uint8_t* record(size_t i) const {
		return raw.data() + i * recordBytes();
	}
};

static void laneOrderSeekState(const uint8_t* rec, FieldSeekState& fs);

static bool loadLaneSeekTable(const LaneBlockView& lb, LaneSeekTable& out) {
	out.present = false; out.stride = 0; out.count = 0; out.laneCount = lb.laneCount; out.raw.clear();
	if (lb.seekLen == 0) return true; // small lane block: scan from rank 0
	out.present = true;
	if (lb.seekLen < 8 || !lb.seekP) return false;
	out.stride = u32At(lb.seekP);
	if (out.stride != kSeekStride) return false;
	if (lb.n <= out.stride) return false;
	const uint64_t cnt = ((uint64_t)lb.n - 1) / out.stride;
	if (cnt == 0 || cnt > UINT32_MAX) return false;
	const uint64_t recBytes = 28ull + (uint64_t)lb.laneCount * 4ull;
	const uint64_t rawBytes = cnt * recBytes;
	if (rawBytes > (uint64_t)((size_t)-1) || rawBytes > (1ull << 30)) return false;
	if (!zstdUnwrap(lb.seekP + 4, (size_t)lb.seekLen - 4, out.raw, (size_t)rawBytes)) return false;
	if (out.raw.size() != (size_t)rawBytes) return false;
	out.count = (uint32_t)cnt;
	const uint8_t orderMode = (lb.orderLen > 0 && lb.orderP) ? lb.orderP[0] : 0xFF;
	if (orderMode > 2) return false;
	uint32_t prevCounts[256] = { 0 };
	if (lb.laneCount > 256) return false;
	double prevPos = 0.0;
	bool havePrevPos = false;
	for (size_t i = 0; i < (size_t)out.count; ++i) {
		const uint8_t* rec = out.record(i);
		uint64_t sum = 0;
		for (uint32_t li = 0; li < lb.laneCount; ++li) {
			const uint32_t c = u32At(rec + 28 + (size_t)li * 4);
			if (c < prevCounts[li] || c > lb.lanes[li].noteCount) return false;
			prevCounts[li] = c;
			sum += c;
		}
		const uint64_t rank = (uint64_t)(i + 1) * (uint64_t)out.stride;
		if (sum != rank) return false;
		const double recPos = bitsToDouble(u64At(rec));
		if (!std::isfinite(recPos) || (havePrevPos && recPos < prevPos)) return false;
		prevPos = recPos;
		havePrevPos = true;
		FieldSeekState fs;
		laneOrderSeekState(rec, fs);
		if (fs.prev > 255u) return false;
		bool foundPrev = false;
		uint32_t prevCount = 0;
		for (uint32_t li = 0; li < lb.laneCount; ++li) {
			if (lb.lanes[li].laneId == fs.prev) {
				foundPrev = true;
				prevCount = u32At(rec + 28 + (size_t)li * 4);
				break;
			}
		}
		if (!foundPrev || prevCount == 0) return false;
		if (orderMode != 1) {
			if (fs.byteOffset != 0 || fs.runsLoaded != 0 || fs.runRemaining != 0
					|| fs.runId != 0) return false;
		} else {
			if ((size_t)fs.byteOffset > lb.orderLen) return false;
			if (fs.runRemaining > 0 && fs.runsLoaded == 0) return false;
		}
	}
	return true;
}

static void laneOrderSeekState(const uint8_t* rec, FieldSeekState& fs) {
	fs = FieldSeekState();
	fs.prev = u32At(rec + 8);
	fs.byteOffset = u32At(rec + 12);
	fs.runsLoaded = u32At(rec + 16);
	fs.runRemaining = u32At(rec + 20);
	fs.runId = u32At(rec + 24);
}

// Outer seek table for a two-part block. Record layout is the double bits of
// pos[R-1], the part-1 prefix count, and the number of tie bits consumed by
// rank R. The part-2 count is R minus the part-1 count.
struct PartSeekTable {
	bool present = false;
	uint32_t stride = 0, count = 0;
	std::vector<uint8_t> raw;

	const uint8_t* record(size_t i) const {
		return raw.data() + i * kPartSeekRecordBytes;
	}
};

static bool loadPartSeekTable(const PartBlockView& pb, PartSeekTable& out) {
	out.present = false; out.stride = 0; out.count = 0; out.raw.clear();
	if (pb.seekLen == 0) return true;
	out.present = true;
	if (pb.seekLen < 8 || !pb.seekP) return false;
	out.stride = u32At(pb.seekP);
	if (out.stride != kSeekStride) return false;
	if (pb.n <= out.stride) return false;
	const uint64_t cnt = ((uint64_t)pb.n - 1) / out.stride;
	if (cnt == 0 || cnt > UINT32_MAX) return false;
	const uint64_t rawBytes = cnt * kPartSeekRecordBytes;
	if (rawBytes > (uint64_t)((size_t)-1) || rawBytes > (1ull << 30)) return false;
	if (!zstdUnwrap(pb.seekP + 4, (size_t)pb.seekLen - 4, out.raw, (size_t)rawBytes)) return false;
	if (out.raw.size() != (size_t)rawBytes) return false;
	out.count = (uint32_t)cnt;
	uint32_t prevC1 = 0, prevC2 = 0, prevTie = 0;
	double prevPos = 0.0;
	bool havePrev = false;
	for (size_t i = 0; i < (size_t)out.count; ++i) {
		const uint8_t* rec = out.record(i);
		const uint64_t rank = (uint64_t)(i + 1) * (uint64_t)out.stride;
		const double recPos = bitsToDouble(u64At(rec));
		if (!std::isfinite(recPos) || (havePrev && recPos < prevPos)) return false;
		prevPos = recPos;
		havePrev = true;
		const uint32_t c1 = u32At(rec + 8);
		const uint32_t tie = u32At(rec + 12);
		if ((uint64_t)c1 > rank || c1 > pb.part1N) return false;
		const uint64_t c2 = rank - (uint64_t)c1;
		if (c2 > (uint64_t)pb.part2N) return false;
		if (tie > pb.tieBits || (uint64_t)tie > rank) return false;
		if (i > 0) {
			if (c1 < prevC1 || c1 - prevC1 > out.stride) return false;
			if (c2 < (uint64_t)prevC2 || c2 - (uint64_t)prevC2 > (uint64_t)out.stride) return false;
			if (tie < prevTie || tie - prevTie > out.stride) return false;
		}
		prevC1 = c1;
		prevC2 = (uint32_t)c2;
		prevTie = tie;
	}
	return true;
}

// One lazy cursor over a nested flat F6B2 lane subblock. Positions have their
// own checkpointed cursor; fields and durations decode only when a note is
// actually accepted, and only up to the accepted local rank.
struct LaneStreamCursor {
	BlockView v;
	SeekTable st;
	PositionReader pr;
	FieldCursor lc, tc, ic;
	RleDictCursor dc;
	uint32_t laneId = 0, n = 0;
	bool checkLane = false;
	uint32_t openRank = 0;   // next local position rank
	uint32_t fieldRank = 0;  // next local field rank
	uint32_t durBeforePos = 0;
	uint32_t durProduced = 0;
	bool seekApplied = false;
	bool durReady = false;
	SeekRecord seekRec{};

	bool initBlock(const uint8_t* block, uint32_t blockBytes, uint32_t expectedNotes,
			uint32_t targetLocalRank, bool requireLane, uint32_t requiredLane) {
		if (!v.parse(block, blockBytes) || v.n != expectedNotes) return false;
		if (targetLocalRank >= v.n) return false;
		if (!loadSeekTable(v, st)) return false;
		if (!pr.init(v)) return false;
		if (!lc.init(v.laneP, v.lens[0], v.n, v.startLane, kLaneTag)) return false;
		if (!tc.init(v.typeP, v.lens[1], v.n, v.startType, kTypeTag)) return false;
		if (!ic.init(v.indexP, v.lens[2], v.n, v.startIndex, kIndexTag)) return false;
		laneId = requiredLane; checkLane = requireLane; n = v.n;
		openRank = 0; fieldRank = 0; durBeforePos = 0; durProduced = 0;
		seekApplied = false; durReady = false; seekRec = SeekRecord();
		uint32_t cpRank = 0;
		if (st.present && targetLocalRank >= st.stride) {
			cpRank = (targetLocalRank / st.stride) * st.stride;
			if (cpRank >= v.n || (cpRank & 3u) != 0) return false;
			const size_t ci = (size_t)(cpRank / st.stride - 1);
			if (ci >= st.count) return false;
			readSeekRecord(st.record(ci), seekRec);
			seekApplied = true;
			if (!pr.seekToRank(cpRank, seekRec)) return false;
			if (!lc.seekToRank(cpRank, seekRec.field[0])
					|| !tc.seekToRank(cpRank, seekRec.field[1])
					|| !ic.seekToRank(cpRank, seekRec.field[2])) return false;
			durBeforePos = seekRec.durBefore;
		}
		openRank = cpRank;
		fieldRank = cpRank;
		for (uint32_t r = cpRank; r < targetLocalRank; ++r) {
			double pos = 0.0;
			bool hasDur = false;
			if (!pr.next(pos, hasDur)) return false;
			if (hasDur) ++durBeforePos;
		}
		openRank = targetLocalRank;
		return true;
	}

	bool init(const LaneBlockView::Lane& le, uint32_t targetLocalRank) {
		return initBlock(le.block, le.blockBytes, le.noteCount, targetLocalRank,
			true, le.laneId);
	}

	bool nextPos(double& pos, bool& hasDur, uint32_t& localRank, uint32_t& durOrd) {
		if (openRank >= n) return false;
		if (!pr.next(pos, hasDur)) return false;
		localRank = openRank++;
		durOrd = durBeforePos;
		if (hasDur) {
			if (durBeforePos == UINT32_MAX) return false;
			++durBeforePos;
		}
		return true;
	}

	bool ensureDur(uint32_t durOrd, uint64_t& bits) {
		if (v.lens[4] == 0) return false;
		if (!durReady) {
			ByteInput din;
			din.initMem(v.durP, v.lens[4]);
			if (!dc.init(din, (uint64_t)v.n, false, (uint64_t)v.n)) return false;
			durProduced = 0;
			if (seekApplied && seekRec.durBefore > 0) {
				if (!dc.restore(seekRec.durBefore, seekRec.dur)) return false;
				durProduced = seekRec.durBefore;
			}
			durReady = true;
		}
		if ((uint64_t)durOrd < (uint64_t)durProduced) return false;
		if (!dc.skip((uint64_t)durOrd - (uint64_t)durProduced)) return false;
		if (!dc.next(bits)) return false;
		durProduced = durOrd + 1;
		return true;
	}

	bool fillNote(uint32_t localRank, double pos, bool hasDur, uint32_t durOrd, ChartNote& cn) {
		if (localRank >= n || fieldRank > localRank) return false;
		while (fieldRank <= localRank) {
			uint32_t lane = 0, type = 0, idx = 0;
			if (!lc.next(lane) || !tc.next(type) || !ic.next(idx)) return false;
			if (checkLane && lane != laneId) return false;
			if (fieldRank == localRank) {
				cn.pos = pos; cn.dur = 0.0; cn.idx = idx;
				cn.kindLo = ((type & 0xFFFFFFu) << 8) | (lane & 0xFFu);
			}
			++fieldRank;
		}
		if (hasDur) {
			uint64_t bits = 0;
			if (!ensureDur(durOrd, bits)) return false;
			cn.dur = bitsToDouble(bits);
		}
		return true;
	}

	bool isAtRank(uint32_t rank) const { return openRank == rank; }

	bool finish(bool allAccepted, bool positionsOnly) {
		if (!pr.finish() || openRank != n) return false;
		if (positionsOnly || !allAccepted) return true;
		if (fieldRank != n) return false;
		if (!lc.finish() || !tc.finish() || !ic.finish()) return false;
		if (durBeforePos == 0) return v.lens[4] == 0;
		if (v.lens[4] == 0 || !durReady || durProduced != durBeforePos) return false;
		if (dc.bad) return false;
		// Match the flat decoder's exact-duration checks against the observed
		// has-duration count.
		const uint64_t totalDur = (uint64_t)durBeforePos;
		if ((uint64_t)dc.dict.size() > totalDur) return false;
		if (dc.sub == 0) {
			if (dc.runCount > totalDur) return false;
			if (dc.runsLoaded != dc.runCount || dc.runRemaining != 0) return false;
		} else if (dc.sub == 1) {
			if (dc.prefixCount > totalDur) return false;
			if (dc.period == 0 || dc.period > totalDur - dc.prefixCount) return false;
		} else {
			return false;
		}
		return dc.in.atEnd();
	}
};

// Streaming view over a lane block. The order cursor advances for every outer
// rank, while lane cursors open only when that lane is needed and start at a
// checkpointed local rank. Prefix ranks skipped by a rank range advance the
// order cursor only; their lane positions, fields, and durations stay unread.
struct LaneBlockStream {
	LaneBlockView lb;
	int laneMap[256];
	std::vector<uint32_t> counts;
	std::vector<std::unique_ptr<LaneStreamCursor>> cur;
	FieldCursor oc;
	uint32_t nextRank = 0;
	bool seekApplied = false;

	bool init(const LaneBlockView& view, const LaneSeekTable& st, uint32_t startRank,
			const uint8_t* checkpointRec) {
		lb = view;
		for (int i = 0; i < 256; ++i) laneMap[i] = -1;
		for (uint32_t i = 0; i < lb.laneCount; ++i) laneMap[lb.lanes[i].laneId] = (int)i;
		try {
			counts.assign((size_t)lb.laneCount, 0);
			cur.resize((size_t)lb.laneCount);
		} catch (...) { return false; }
		if (!oc.init(lb.orderP, lb.orderLen, lb.n, lb.startLane, kLaneTag)) return false;
		nextRank = 0;
		seekApplied = false;
		if (startRank > 0) {
			if (!st.present || !checkpointRec || startRank >= lb.n || st.stride == 0
					|| (startRank % st.stride) != 0) return false;
			FieldSeekState fs;
			laneOrderSeekState(checkpointRec, fs);
			uint64_t sum = 0;
			for (uint32_t li = 0; li < lb.laneCount; ++li) {
				const uint32_t c = u32At(checkpointRec + 28 + (size_t)li * 4);
				if (c > lb.lanes[li].noteCount) return false;
				counts[li] = c;
				sum += c;
			}
			if (sum != startRank || fs.prev > 255u) return false;
			const int pl = laneMap[fs.prev];
			if (pl < 0 || counts[(size_t)pl] == 0) return false;
			if (!oc.seekToRank(startRank, fs)) return false;
			seekApplied = true;
			nextRank = startRank;
		}
		return true;
	}

	bool skipToRank(uint32_t targetRank) {
		if (targetRank < nextRank || targetRank > lb.n) return false;
		while (nextRank < targetRank) {
			uint32_t laneVal = 0;
			if (!oc.next(laneVal)) return false;
			if (laneVal > 255u) return false;
			if (nextRank == 0 && laneVal != lb.startLane) return false;
			const int liSide = laneMap[laneVal];
			if (liSide < 0) return false;
			const uint32_t li = (uint32_t)liSide;
			if (counts[li] >= lb.lanes[li].noteCount) return false;
			++counts[li];
			++nextRank;
		}
		return true;
	}

	bool nextPosition(double& pos, bool& hasDur, uint32_t& li, uint32_t& localRank,
			uint32_t& durOrd) {
		if (nextRank >= lb.n) return false;
		uint32_t laneVal = 0;
		if (!oc.next(laneVal)) return false;
		if (laneVal > 255u) return false;
		if (nextRank == 0 && laneVal != lb.startLane) return false;
		const int liSide = laneMap[laneVal];
		if (liSide < 0) return false;
		li = (uint32_t)liSide;
		const uint32_t c = counts[li];
		if (c >= lb.lanes[li].noteCount) return false;
		if (!cur[li]) {
			try { cur[li].reset(new LaneStreamCursor()); } catch (...) { return false; }
			if (!cur[li]->init(lb.lanes[li], c)) { cur[li].reset(); return false; }
		}
		if (!cur[li]->isAtRank(c)) return false;
		if (!cur[li]->nextPos(pos, hasDur, localRank, durOrd)) return false;
		if (localRank != c) return false;
		counts[li] = c + 1;
		++nextRank;
		return true;
	}

	bool fillNote(uint32_t li, uint32_t localRank, double pos, bool hasDur,
			uint32_t durOrd, ChartNote& cn) {
		if (li >= cur.size() || !cur[li]) return false;
		return cur[li]->fillNote(localRank, pos, hasDur, durOrd, cn);
	}

	bool finish(bool allAccepted, bool positionsOnly) {
		if (!oc.finish() || nextRank != lb.n) return false;
		for (uint32_t li = 0; li < lb.laneCount; ++li) {
			if (counts[li] != lb.lanes[li].noteCount) return false;
			if (!cur[li]) {
				if (allAccepted) return false;
				continue;
			}
			if (!cur[li]->finish(allAccepted, positionsOnly)) return false;
		}
		return true;
	}
};

// Streaming view over a two-part block. Two nested F6B2 cursors are opened
// lazily at the checkpoint prefix counts; positions merge by time, and tie
// bits choose the order for equal positions from different parts.
struct PartBlockStream {
	PartBlockView pb;
	std::unique_ptr<LaneStreamCursor> cur[2];
	uint32_t consumed[2] = { 0, 0 };
	bool have[2] = { false, false };
	double pos[2] = { 0.0, 0.0 };
	bool hasDur[2] = { false, false };
	uint32_t localRank[2] = { 0, 0 };
	uint32_t durOrd[2] = { 0, 0 };
	uint32_t tiePos = 0;
	uint32_t nextRank = 0;
	bool seekApplied = false;

	bool init(const PartBlockView& view, const PartSeekTable& st, uint32_t startRank,
			const uint8_t* checkpointRec) {
		pb = view;
		consumed[0] = consumed[1] = 0;
		have[0] = have[1] = false;
		tiePos = 0; nextRank = 0; seekApplied = false;
		if (startRank > 0) {
			if (!st.present || !checkpointRec || startRank >= pb.n || st.stride == 0
					|| (startRank % st.stride) != 0) return false;
			const uint32_t c1 = u32At(checkpointRec + 8);
			const uint32_t tieBefore = u32At(checkpointRec + 12);
			if (c1 > startRank || c1 > pb.part1N) return false;
			const uint32_t c2 = startRank - c1;
			if (c2 > pb.part2N || tieBefore > pb.tieBits || tieBefore > startRank) return false;
			consumed[0] = c1; consumed[1] = c2;
			tiePos = tieBefore;
			seekApplied = true;
			nextRank = startRank;
		}
		return true;
	}

	bool readTie(bool& bit) {
		if (tiePos >= pb.tieBits || !pb.tieP) return false;
		bit = ((pb.tieP[tiePos >> 3] >> (tiePos & 7u)) & 1u) != 0;
		++tiePos;
		return true;
	}

	bool fetch(uint32_t p) {
		const uint32_t total = p == 0 ? pb.part1N : pb.part2N;
		const uint32_t c = consumed[p];
		if (c >= total) return false;
		if (!cur[p]) {
			try { cur[p].reset(new LaneStreamCursor()); } catch (...) { return false; }
			const uint8_t* blk = p == 0 ? pb.part1P : pb.part2P;
			const uint32_t bytes = p == 0 ? pb.part1Bytes : pb.part2Bytes;
			if (!cur[p]->initBlock(blk, bytes, total, c, false, 0)) {
				cur[p].reset();
				return false;
			}
		}
		if (!cur[p]->isAtRank(c)) return false;
		if (!cur[p]->nextPos(pos[p], hasDur[p], localRank[p], durOrd[p])) return false;
		if (localRank[p] != c) return false;
		have[p] = true;
		return true;
	}

	bool nextPosition(double& outPos, bool& outHasDur, uint32_t& partOut,
			uint32_t& localOut, uint32_t& durOut) {
		if (nextRank >= pb.n) return false;
		const bool has0 = consumed[0] < pb.part1N;
		const bool has1 = consumed[1] < pb.part2N;
		if (!has0 && !has1) return false;
		if (has0 && !have[0] && !fetch(0)) return false;
		if (has1 && !have[1] && !fetch(1)) return false;
		uint32_t take = 0;
		if (!has0) take = 1;
		else if (!has1) take = 0;
		else if (pos[0] < pos[1]) take = 0;
		else if (pos[1] < pos[0]) take = 1;
		else {
			bool bit = false;
			if (!readTie(bit)) return false;
			take = bit ? 1u : 0u;
		}
		outPos = pos[take]; outHasDur = hasDur[take];
		partOut = take; localOut = localRank[take]; durOut = durOrd[take];
		have[take] = false;
		++consumed[take];
		++nextRank;
		return true;
	}

	bool skipToRank(uint32_t targetRank) {
		if (targetRank < nextRank || targetRank > pb.n) return false;
		while (nextRank < targetRank) {
			double p = 0.0;
			bool hd = false;
			uint32_t part = 0, lr = 0, dord = 0;
			if (!nextPosition(p, hd, part, lr, dord)) return false;
		}
		return true;
	}

	bool fillNote(uint32_t part, uint32_t lr, double p, bool hd, uint32_t dord, ChartNote& cn) {
		if (part > 1 || !cur[part]) return false;
		return cur[part]->fillNote(lr, p, hd, dord, cn);
	}

	bool finish(bool allAccepted, bool positionsOnly) {
		if (nextRank != pb.n || tiePos != pb.tieBits) return false;
		const uint32_t totals[2] = { pb.part1N, pb.part2N };
		for (uint32_t p = 0; p < 2; ++p) {
			if (consumed[p] != totals[p]) return false;
			if (!cur[p]) {
				if (allAccepted) return false;
				continue;
			}
			if (!cur[p]->finish(allAccepted, positionsOnly)) return false;
		}
		return true;
	}
};

static bool decodeLaneBlockPartialImpl(const uint8_t* p, size_t len,
		bool rankMode, uint32_t r0, uint32_t r1, WindowFilter* wf,
		std::vector<ChartNote>& scratch, std::vector<int64_t>* ids, int64_t idBase,
		bool allowDual, ChartNote* fixedOut);
static bool decodePartBlockPartialImpl(const uint8_t* p, size_t len,
		bool rankMode, uint32_t r0, uint32_t r1, WindowFilter* wf,
		std::vector<ChartNote>& scratch, std::vector<int64_t>* ids, int64_t idBase,
		bool allowDual, ChartNote* fixedOut);

// Core partial block decode. rankMode selects [r0, r1); otherwise the
// shared WindowFilter selects every note in [from, to) with skip-gap rules.
// Matching notes go to `scratch` (and ids when requested) or, for a rank
// range, to fixedOut. Rank ranges are contiguous: they need no rank array,
// and unit duration flags use one bit per note when durations exist.
// Field streams decode on one thread and duration streams on the other when
// allowDual is true; whole-file decode runs blocks in parallel and leaves
// each block single-threaded.
static bool decodeBlockPartialImpl(const uint8_t* p, size_t len,
		bool rankMode, uint32_t r0, uint32_t r1, WindowFilter* wf,
		std::vector<ChartNote>& scratch, std::vector<int64_t>* ids, int64_t idBase,
		bool allowDual = true, ChartNote* fixedOut = nullptr) {
	if (p && len >= 4 && u32At(p) == kLaneBlockMagic)
		return decodeLaneBlockPartialImpl(p, len, rankMode, r0, r1, wf,
			scratch, ids, idBase, allowDual, fixedOut);
	if (p && len >= 4 && u32At(p) == kPartBlockMagic)
		return decodePartBlockPartialImpl(p, len, rankMode, r0, r1, wf,
			scratch, ids, idBase, allowDual, fixedOut);
	BlockView v;
	if (!v.parse(p, len)) return false;
	if (rankMode && (r0 > r1 || r1 > v.n)) return false;
	if (fixedOut && !rankMode) return false;
	SeekTable st;
	if (!loadSeekTable(v, st)) return false;
	if (rankMode && r0 == r1) return true;

	uint32_t startRank = 0;
	bool seekApplied = false;
	SeekRecord seekRec{};
	if (st.present) {
		size_t seekIndex = 0;
		if (rankMode) {
			if (r0 >= st.stride) {
				const uint64_t cpRank = ((uint64_t)r0 / st.stride) * (uint64_t)st.stride;
				if (cpRank >= v.n) return false;
				seekIndex = (size_t)(cpRank / st.stride - 1);
				startRank = (uint32_t)cpRank;
				seekApplied = true;
			}
		} else if (wf && wf->from == wf->from) {
			// Last checkpoint whose note before the boundary is < from.
			size_t lo = 0, hi = st.count;
			while (lo < hi) {
				const size_t mid = lo + (hi - lo) / 2;
				if (seekPosBefore(v, st.record(mid)) < wf->from) lo = mid + 1;
				else hi = mid;
			}
			if (lo > 0) {
				seekIndex = lo - 1;
				const uint64_t sr = (uint64_t)lo * st.stride;
				if (sr >= v.n) return false;
				startRank = (uint32_t)sr;
				seekApplied = true;
			}
		}
		if (seekApplied) {
			if (seekIndex >= st.count) return false;
			readSeekRecord(st.record(seekIndex), seekRec);
		}
	}

	PositionReader pr;
	if (!pr.init(v)) return false;
	if (seekApplied && !pr.seekToRank(startRank, seekRec)) return false;
	const bool contiguous = rankMode;
	const uint32_t outCount = contiguous ? (r1 - r0) : 0;
	const size_t outBase = scratch.size();
	if (contiguous && !fixedOut && outCount > 0) {
		if (outBase > (size_t)-1 - (size_t)outCount) return false;
		try { scratch.reserve(outBase + (size_t)outCount); } catch (...) { return false; }
	}
	// Contiguous rank ranges store the duration flag as bits; dense windows do
	// not allocate a per-note duration ordinal unless a note has a duration.
	std::vector<uint8_t> hasDurBits;
	if (contiguous && (v.flags & 1u) && outCount > 0) {
		try { hasDurBits.assign((outCount + 7u) / 8u, 0); } catch (...) { return false; }
	}
	std::vector<uint32_t> ranks;
	std::vector<uint32_t> durOrds;
	if (!contiguous) { ranks.reserve(64); durOrds.reserve(64); }
	const uint32_t kSelHasDur = 0x80000000u;
	const uint32_t kSelRankMask = 0x7FFFFFFFu;
	uint64_t durSeen = seekApplied ? (uint64_t)seekRec.durBefore : 0;
	uint64_t durBase = 0;
	uint64_t selectedHasDur = 0;
	uint32_t written = 0;
	bool stopped = false;
	bool fusedFilled = false;
	// Full contiguous tick/RLE blocks decode positions and all three field
	// streams in cache-sized tiles, so each ChartNote is written once.
	auto decodeFusedFullRle = [&](ChartNote* dst, uint64_t& fusedDurCount) -> bool {
		FieldCursor lc, tc, ic;
		if (!lc.init(v.laneP, v.lens[0], v.n, v.startLane, kLaneTag)) return false;
		if (!tc.init(v.typeP, v.lens[1], v.n, v.startType, kTypeTag)) return false;
		if (!ic.init(v.indexP, v.lens[2], v.n, v.startIndex, kIndexTag)) return false;
		const uint32_t n = v.n;
		const uint32_t kTile = 4096; // multiple of 4 keeps field commands aligned
		uint64_t durCount = 0;
		uint32_t lane4[4], type4[4], idx4[4];
		for (uint32_t ts = 0; ts < n; ts += kTile) {
			const uint32_t te = std::min<uint32_t>(n, ts + kTile);
			uint64_t chunkDur = 0;
			if (!pr.fillTickRleChunk(dst, ts, te, hasDurBits.empty() ? nullptr : &hasDurBits, chunkDur))
				return false;
			durCount += chunkDur;
			uint32_t i = ts;
			for (; i + 4 <= te; i += 4) {
				if (!lc.next4(lane4) || !tc.next4(type4) || !ic.next4(idx4)) return false;
				for (int e = 0; e < 4; ++e) {
					ChartNote& cn = dst[i + (uint32_t)e];
					cn.idx = idx4[e];
					cn.kindLo = ((type4[e] & 0xFFFFFFu) << 8) | (lane4[e] & 0xFFu);
				}
			}
			for (; i < te; ++i) {
				uint32_t lane = 0, type = 0, idx = 0;
				if (!lc.next(lane) || !tc.next(type) || !ic.next(idx)) return false;
				ChartNote& cn = dst[i];
				cn.idx = idx;
				cn.kindLo = ((type & 0xFFFFFFu) << 8) | (lane & 0xFFu);
			}
		}
		if (!lc.finish() || !tc.finish() || !ic.finish()) return false;
		fusedDurCount = durCount;
		return true;
	};
	if (rankMode && !seekApplied && r0 == 0 && r1 == v.n && v.n > 0 && !ids
			&& pr.tickMode && pr.innerMode == 0 && pr.haveGapCursor && pr.gapCur.sub == 0
			&& !pr.gapCur.bad && pr.gapCur.produced == 0 && pr.tickIndex == 0 && !pr.bad) {
		if (!fixedOut) {
			try { scratch.resize(outBase + (size_t)outCount); } catch (...) { return false; }
		}
		ChartNote* dst = fixedOut ? fixedOut : scratch.data() + outBase;
		uint64_t fusedDurCount = 0;
		if (!decodeFusedFullRle(dst, fusedDurCount)) return false;
		fusedFilled = true;
		written = outCount;
		durSeen = fusedDurCount;
		selectedHasDur = fusedDurCount;
		durBase = 0;
	}
	if (!fusedFilled) {
	for (uint32_t i = startRank; i < v.n; ++i) {
		double pos = 0.0;
		bool hasDur = false;
		if (!pr.next(pos, hasDur)) return false;
		const uint32_t curDur = (uint32_t)durSeen;
		if (hasDur) ++durSeen;
		bool accept = false;
		if (rankMode) {
			if (i < r0) accept = false;
			else if (i >= r1) { stopped = true; break; }
			else accept = true;
		} else {
			const WindowFilter::Result res = wf->feed(pos);
			if (res == WindowFilter::Stop) { stopped = true; break; }
			accept = res == WindowFilter::Accept;
		}
		if (!accept) continue;
		ChartNote cn;
		cn.pos = pos; cn.dur = 0.0; cn.idx = 0; cn.kindLo = 0;
		if (contiguous) {
			const uint32_t k = i - r0;
			if (k == 0) durBase = curDur;
			if (hasDur) {
				++selectedHasDur;
				if (!hasDurBits.empty()) hasDurBits[k >> 3] |= (uint8_t)(1u << (k & 7u));
			}
			if (fixedOut) fixedOut[k] = cn;
			else scratch.push_back(cn);
		} else {
			if (!appendScratchNote(scratch, cn)) return false;
			ranks.push_back(i | (hasDur ? kSelHasDur : 0u));
			if (hasDur) { durOrds.push_back(curDur); ++selectedHasDur; }
		}
		if (ids) {
			if (!appendScratchId(*ids, idBase + (int64_t)i)) return false;
		}
		++written;
	}
	}
	if (!stopped && !pr.finish()) return false;
	if (!contiguous && ranks.empty()) return true;
	if (contiguous && written != outCount) return false;
	const size_t selectedCount = contiguous ? (size_t)outCount : ranks.size();
	const bool allAccepted = !seekApplied && !stopped && (contiguous
		? (r0 == 0 && r1 == v.n && selectedCount == (size_t)v.n)
		: (ranks.size() == (size_t)v.n && (ranks.back() & kSelRankMask) == v.n - 1));

	auto decodeFields = [&]() -> bool {
		FieldCursor lc, tc, ic;
		if (!lc.init(v.laneP, v.lens[0], v.n, v.startLane, kLaneTag)) return false;
		if (!tc.init(v.typeP, v.lens[1], v.n, v.startType, kTypeTag)) return false;
		if (!ic.init(v.indexP, v.lens[2], v.n, v.startIndex, kIndexTag)) return false;
		if (contiguous) {
			if (seekApplied && (!lc.seekToRank(startRank, seekRec.field[0])
				|| !tc.seekToRank(startRank, seekRec.field[1])
				|| !ic.seekToRank(startRank, seekRec.field[2]))) return false;
			uint32_t i = startRank;
			if (startRank == 0 && r0 == 0) {
				uint32_t lane4[4], type4[4], idx4[4];
				for (; i + 4 <= r1; i += 4) {
					if (!lc.next4(lane4) || !tc.next4(type4) || !ic.next4(idx4)) return false;
					ChartNote* dst = fixedOut ? fixedOut : scratch.data() + outBase;
					for (int e = 0; e < 4; ++e) {
						ChartNote& cn = dst[(size_t)i + (size_t)e];
						cn.idx = idx4[e];
						cn.kindLo = ((type4[e] & 0xFFFFFFu) << 8) | (lane4[e] & 0xFFu);
					}
				}
			}
			for (; i < r1; ++i) {
				uint32_t lane = 0, type = 0, idx = 0;
				if (!lc.next(lane) || !tc.next(type) || !ic.next(idx)) return false;
				if (i < r0) continue;
				const size_t k = (size_t)(i - r0);
				ChartNote& cn = fixedOut ? fixedOut[k] : scratch[outBase + k];
				cn.idx = idx;
				cn.kindLo = ((type & 0xFFFFFFu) << 8) | (lane & 0xFFu);
			}
			if (allAccepted && (!lc.finish() || !tc.finish() || !ic.finish())) return false;
			return true;
		}
		uint32_t rankPos = 0;
		if (seekApplied) {
			if (!lc.seekToRank(startRank, seekRec.field[0])
				|| !tc.seekToRank(startRank, seekRec.field[1])
				|| !ic.seekToRank(startRank, seekRec.field[2])) return false;
			rankPos = startRank;
		}
		for (size_t k = 0; k < ranks.size(); ++k) {
			const uint32_t target = ranks[k] & kSelRankMask;
			if (target < rankPos) return false;
			while (rankPos < target) {
				uint32_t t0, t1, t2;
				if (!lc.next(t0) || !tc.next(t1) || !ic.next(t2)) return false;
				++rankPos;
			}
			uint32_t lane = 0, type = 0, idx = 0;
			if (!lc.next(lane) || !tc.next(type) || !ic.next(idx)) return false;
			++rankPos;
			ChartNote& cn = scratch[outBase + k];
			cn.idx = idx;
			cn.kindLo = ((type & 0xFFFFFFu) << 8) | (lane & 0xFFu);
		}
		if (allAccepted) {
			if (!lc.finish() || !tc.finish() || !ic.finish()) return false;
		}
		return true;
	};

	auto decodeDurations = [&]() -> bool {
		if (selectedHasDur == 0) {
			if (!stopped && durSeen == 0 && v.lens[4] != 0) return false;
			return true;
		}
		if (v.lens[4] == 0) return false;
		const uint64_t upper = stopped ? (uint64_t)v.n : durSeen;
		RleDictCursor dc;
		ByteInput in;
		in.initMem(v.durP, v.lens[4]);
		if (!dc.init(in, durSeen, allAccepted, upper)) return false;
		uint64_t produced = 0;
		if (seekApplied && seekRec.durBefore > 0) {
			if (!dc.restore(seekRec.durBefore, seekRec.dur)) return false;
			produced = seekRec.durBefore;
		}
		if (contiguous) {
			if (durBase < produced) return false;
			if (!dc.skip(durBase - produced)) return false;
			for (uint32_t k = 0; k < outCount; ++k) {
				if (!hasDurBits.empty() && !(hasDurBits[k >> 3] & (uint8_t)(1u << (k & 7u)))) continue;
				uint64_t bits = 0;
				if (!dc.next(bits)) return false;
				ChartNote& cn = fixedOut ? fixedOut[k] : scratch[outBase + k];
				cn.dur = bitsToDouble(bits);
			}
		} else {
			size_t di = 0;
			for (size_t k = 0; k < ranks.size(); ++k) {
				if (!(ranks[k] & kSelHasDur)) continue;
				const uint64_t target = durOrds[di++];
				if (target < produced) return false;
				if (!dc.skip(target - produced)) return false;
				uint64_t bits = 0;
				if (!dc.next(bits)) return false;
				scratch[outBase + k].dur = bitsToDouble(bits);
				produced = target + 1;
			}
		}
		if (allAccepted && !dc.finish()) return false;
		return true;
	};

	bool fieldsOk = true, dursOk = true;
	if (fusedFilled) {
		dursOk = decodeDurations();
	} else if (allowDual && selectedCount >= 256 && selectedHasDur > 0) {
		chart_dual_run([&] { dursOk = decodeDurations(); }, [&] { fieldsOk = decodeFields(); });
	} else {
		fieldsOk = decodeFields();
		dursOk = decodeDurations();
	}
	return fieldsOk && dursOk;
}

// Checkpoint selected from an outer seek table for a grouped block.
struct GroupedCheckpoint {
	uint32_t rank = 0;
	const uint8_t* rec = nullptr;
};

// Checkpoint at or before r0 for a rank-range decode.
template <class Table>
static bool selectRankCheckpoint(const Table& st, uint32_t n, uint32_t r0,
		GroupedCheckpoint& out) {
	out = GroupedCheckpoint();
	if (!st.present || r0 < st.stride) return true;
	const uint64_t cpRank = ((uint64_t)r0 / st.stride) * (uint64_t)st.stride;
	if (cpRank >= n) return false;
	const size_t ci = (size_t)(cpRank / st.stride - 1);
	if (ci >= st.count) return false;
	out.rank = (uint32_t)cpRank;
	out.rec = st.record(ci);
	return true;
}

// Last checkpoint whose stored position is before target (or before/at it
// when strict is true). Shared by window decode and rank scans.
template <class Table>
static bool selectPosCheckpoint(const Table& st, uint32_t n, double target,
		bool strict, GroupedCheckpoint& out) {
	out = GroupedCheckpoint();
	if (!st.present) return true;
	size_t lo = 0, hi = st.count;
	while (lo < hi) {
		const size_t mid = lo + (hi - lo) / 2;
		const double p0 = bitsToDouble(u64At(st.record(mid)));
		const bool pass = strict ? (p0 <= target) : (p0 < target);
		if (pass) lo = mid + 1; else hi = mid;
	}
	if (lo > 0) {
		const uint64_t sr = (uint64_t)lo * st.stride;
		if (sr >= n) return false;
		out.rank = (uint32_t)sr;
		out.rec = st.record(lo - 1);
	}
	return true;
}

// Shared partial decode for lane (F6L2) and two-part (F6P2) blocks. Both
// streams expose init/skipToRank/nextPosition/fillNote/finish with the same
// shape, so checkpoint selection and the selection loop stay in one place.
template <class View, class Table, class Stream, class LoadTable>
static bool decodeGroupedBlockPartialImpl(const uint8_t* p, size_t len,
		bool rankMode, uint32_t r0, uint32_t r1, WindowFilter* wf,
		std::vector<ChartNote>& scratch, std::vector<int64_t>* ids, int64_t idBase,
		ChartNote* fixedOut, LoadTable loadTable) {
	View view;
	if (!view.parse(p, len)) return false;
	if (rankMode && (r0 > r1 || r1 > view.n)) return false;
	if (fixedOut && !rankMode) return false;
	if (!rankMode && !wf) return false;
	Table st;
	if (!loadTable(view, st)) return false;
	if (rankMode && r0 == r1) return true;

	GroupedCheckpoint cp;
	if (rankMode) {
		if (!selectRankCheckpoint(st, view.n, r0, cp)) return false;
	} else if (wf && wf->from == wf->from) {
		if (!selectPosCheckpoint(st, view.n, wf->from, false, cp)) return false;
	}
	Stream bs;
	if (!bs.init(view, st, cp.rank, cp.rec)) return false;
	if (rankMode && !bs.skipToRank(r0)) return false;

	const size_t outBase = scratch.size();
	if (rankMode && !fixedOut) {
		const size_t outCount = (size_t)(r1 - r0);
		if (outBase > (size_t)-1 - outCount) return false;
		try { scratch.reserve(outBase + outCount); } catch (...) { return false; }
	}
	const uint32_t loopStart = rankMode ? r0 : cp.rank;
	uint32_t written = 0;
	bool stopped = false;
	bool anyReject = false;
	for (uint32_t i = loopStart; i < view.n; ++i) {
		if (rankMode && i >= r1) { stopped = true; break; }
		double pos = 0.0;
		bool hasDur = false;
		uint32_t group = 0, localRank = 0, durOrd = 0;
		if (!bs.nextPosition(pos, hasDur, group, localRank, durOrd)) return false;
		bool accept = false;
		if (rankMode) {
			accept = true;
		} else {
			const WindowFilter::Result res = wf->feed(pos);
			if (res == WindowFilter::Stop) { stopped = true; break; }
			accept = res == WindowFilter::Accept;
		}
		if (!accept) { anyReject = true; continue; }
		ChartNote cn;
		if (!bs.fillNote(group, localRank, pos, hasDur, durOrd, cn)) return false;
		if (rankMode) {
			if (fixedOut) fixedOut[(size_t)(i - r0)] = cn;
			else {
				try { scratch.push_back(cn); } catch (...) { return false; }
			}
		} else {
			if (!appendScratchNote(scratch, cn)) return false;
		}
		if (ids && !appendScratchId(*ids, idBase + (int64_t)i)) return false;
		++written;
	}
	if (rankMode && written != r1 - r0) return false;
	if (stopped) return true;
	const bool allAccepted = !bs.seekApplied && !anyReject && cp.rank == 0
		&& written == view.n
		&& (rankMode ? (r0 == 0 && r1 == view.n) : true);
	return bs.finish(allAccepted, false);
}

static bool decodeLaneBlockPartialImpl(const uint8_t* p, size_t len,
		bool rankMode, uint32_t r0, uint32_t r1, WindowFilter* wf,
		std::vector<ChartNote>& scratch, std::vector<int64_t>* ids, int64_t idBase,
		bool allowDual, ChartNote* fixedOut) {
	(void)allowDual;
	return decodeGroupedBlockPartialImpl<LaneBlockView, LaneSeekTable, LaneBlockStream>(
		p, len, rankMode, r0, r1, wf, scratch, ids, idBase, fixedOut,
		[](const LaneBlockView& v, LaneSeekTable& st) { return loadLaneSeekTable(v, st); });
}

static bool decodePartBlockPartialImpl(const uint8_t* p, size_t len,
		bool rankMode, uint32_t r0, uint32_t r1, WindowFilter* wf,
		std::vector<ChartNote>& scratch, std::vector<int64_t>* ids, int64_t idBase,
		bool allowDual, ChartNote* fixedOut) {
	(void)allowDual;
	return decodeGroupedBlockPartialImpl<PartBlockView, PartSeekTable, PartBlockStream>(
		p, len, rankMode, r0, r1, wf, scratch, ids, idBase, fixedOut,
		[](const PartBlockView& v, PartSeekTable& st) { return loadPartSeekTable(v, st); });
}

static bool blockNoteCount(const uint8_t* p, size_t len, uint32_t& n) {
	if (!p || len < kBlockHeaderBytes) return false;
	if (u32At(p) == kLaneBlockMagic) {
		n = u32At(p + 4);
		return n > 0 && n <= kMaxBlockNotes;
	}
	if (u32At(p) == kPartBlockMagic) {
		if (len < kPartBlockHeaderBytes) return false;
		n = u32At(p + 4);
		return n > 0 && n <= kMaxBlockNotes;
	}
	BlockView v;
	if (!v.parse(p, len)) return false;
	n = v.n;
	return true;
}

// One full-block decoder: it is the same streaming path as window/rank reads,
// with the full block range selected and every stream validated to its end.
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

// Full block into a caller-owned slice (no temporary output vector).
static bool decodeBlockToPointer(const uint8_t* p, size_t len, ChartNote* dst,
		uint32_t expectedCount, bool allowDual) {
	uint32_t bn = 0;
	if (!blockNoteCount(p, len, bn) || bn != expectedCount || !dst) return false;
	std::vector<ChartNote> dummy;
	return decodeBlockPartialImpl(p, len, true, 0, bn, nullptr, dummy, nullptr, 0,
		allowDual, dst);
}

struct ShardBlockRef {
	uint32_t noteCount = 0;
	uint32_t bytes = 0;
	double firstPos = 0.0;
	double lastPos = 0.0;
	uint64_t rankBase = 0;
	uint64_t offset = 0; // absolute offset in file bytes when parsed from file, or within shard blob
};

static bool parseShardBlocks(const uint8_t* p, size_t len, std::vector<ShardBlockRef>& out,
	double* firstPos = nullptr, double* lastPos = nullptr, uint32_t* startLane = nullptr,
	uint32_t* startType = nullptr, uint32_t* startIndex = nullptr, uint32_t* noteCount = nullptr) {
	out.clear();
	if (len < kShardHeaderBytes) return false;
	if (u32At(p) != ((uint32_t)'F' | ((uint32_t)'6' << 8) | ((uint32_t)'S' << 16) | ((uint32_t)'2' << 24))) return false;
	if (u16At(p + 4) != 2) return false;
	const uint32_t blockCount = u32At(p + 8);
	const uint32_t n = u32At(p + 12);
	if (n == 0 || blockCount == 0) return false;
	if ((uint64_t)kShardHeaderBytes + (uint64_t)blockCount * kShardDirEntryBytes > len) return false;
	if (firstPos) *firstPos = f64At(p + 32);
	if (lastPos) *lastPos = f64At(p + 40);
	if (startLane) *startLane = u32At(p + 16);
	if (startType) *startType = u32At(p + 20);
	if (startIndex) *startIndex = u32At(p + 24);
	if (noteCount) *noteCount = n;
	uint64_t off = kShardHeaderBytes + (uint64_t)blockCount * kShardDirEntryBytes;
	uint64_t rank = 0;
	for (uint32_t i = 0; i < blockCount; ++i) {
		const uint8_t* e = p + kShardHeaderBytes + (size_t)i * kShardDirEntryBytes;
		ShardBlockRef b;
		b.noteCount = u32At(e);
		b.bytes = u32At(e + 4);
		b.firstPos = f64At(e + 8);
		b.lastPos = f64At(e + 16);
		b.rankBase = rank;
		if (b.noteCount == 0 || b.noteCount > n) return false;
		if (b.bytes < kBlockHeaderBytes || b.bytes > len - off) return false;
		if (!(b.firstPos <= b.lastPos)) return false;
		if (off + b.bytes > len) return false;
		b.offset = off;
		rank += b.noteCount;
		off += b.bytes;
		out.push_back(b);
	}
	return rank == n && off == len;
}

// Append the notes of one shard that fall inside a shared window filter.
static bool appendShardWindow(const uint8_t* p, size_t len, WindowFilter& filter,
		std::vector<ChartNote>& scratch, std::vector<int64_t>* ids, int64_t shardBaseId) {
	std::vector<ShardBlockRef> blocks;
	uint32_t n = 0;
	if (!parseShardBlocks(p, len, blocks, nullptr, nullptr, nullptr, nullptr, nullptr, &n)) return false;
	for (const auto& b : blocks) {
		if (filter.stopped) break;
		if (b.lastPos < filter.from) continue;
		if (b.firstPos >= filter.to) { filter.stopped = true; break; }
		if (!decodeBlockPartialImpl(p + b.offset, b.bytes, false, 0, 0, &filter,
				scratch, ids, shardBaseId + (int64_t)b.rankBase)) return false;
	}
	return true;
}

// Decode only the notes in [fromSec, toSec) of one shard into an external
// scratch vector. `ids` (optional) receives global ids starting at 0.
static bool decodeShardWindow(const uint8_t* p, size_t len, double fromSec, double toSec,
		double skipGapSec, std::vector<ChartNote>& scratch, std::vector<int64_t>* ids = nullptr) {
	scratch.clear();
	if (ids) ids->clear();
	if (!(toSec > fromSec)) return true;
	WindowFilter wf(fromSec, toSec, skipGapSec);
	return appendShardWindow(p, len, wf, scratch, ids, 0);
}

// Decode one note by its rank inside a block (used for cold point reads).
static bool decodeBlockRank(const uint8_t* p, size_t len, uint32_t rank, ChartNote& out) {
	uint32_t bn = 0;
	if (!blockNoteCount(p, len, bn) || rank >= bn) return false;
	std::vector<ChartNote> tmp;
	if (!decodeBlockPartialImpl(p, len, true, rank, rank + 1, nullptr, tmp, nullptr, 0)) return false;
	if (tmp.size() != 1) return false;
	out = tmp[0];
	return true;
}

// Rank of the first note >= target (or > target when strict) without
// materializing the block's notes.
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

// ---------------------------------------------------------------------------
// Lazy pull cursors over the block formats. Each cursor exposes one next
// candidate note position; fields and durations are decoded only when a note
// is actually emitted. Skip-gap advances use PositionReader's RLE jump, so
// dense spam runs do not need a per-note loop. All scratch vectors belong to
// the cursor and are reused across blocks and timePrepare() calls.
// ---------------------------------------------------------------------------
struct FlatBlockCursor {
	BlockView v;
	SeekTable st;
	PositionReader pr;
	FieldCursor lc, tc, ic;
	RleDictCursor dc;
	bool durReady = false;
	uint64_t durProduced = 0;
	uint64_t durBeforeCur = 0;
	uint32_t fieldRank = 0;
	uint32_t nextRank = 0;
	uint32_t curRank = 0;
	bool haveCur = false;
	double curPos = 0.0;
	bool curHasDur = false;
	bool seekApplied = false;
	SeekRecord seekRec{};
	bool bad = false;

	FlatBlockCursor() = default;
	FlatBlockCursor(const FlatBlockCursor&) = delete;
	FlatBlockCursor& operator=(const FlatBlockCursor&) = delete;

	void reserveWorkspace(const CursorReserveShape& sh = CursorReserveShape()) {
		st.raw.reserve(kMaxSeekRawBytes);
		auto reserveRle = [&sh](RleDictCursor& c) {
			c.dict.reserve(sh.rleDict); c.prefixVals.reserve(sh.rlePrefix); c.periodVals.reserve(sh.rlePeriod);
		};
		auto reserveField = [&sh](FieldCursor& c) {
			c.dict.reserve(sh.fieldDict); c.pre.reserve(sh.fieldPre); c.pat.reserve(sh.fieldPat);
		};
		reserveRle(pr.gapCur);
		reserveRle(dc);
		reserveField(lc); reserveField(tc); reserveField(ic);
		pr.planes.reserve(sh.planesBytes);
		pr.storedChunk.reserve(sh.storedChunkNotes);
		pr.chunkSizes.reserve(sh.xorChunkEntries);
		pr.chunkOffsets.reserve(sh.xorChunkEntries);
		pr.zs.reserveWorkspace(sh.zstdChunks);
	}

	bool initBase(const uint8_t* p, size_t len) {
		bad = false; haveCur = false; curPos = 0.0; curHasDur = false;
		curRank = 0; fieldRank = 0; nextRank = 0; durBeforeCur = 0;
		durReady = false; durProduced = 0; seekApplied = false; seekRec = SeekRecord();
		if (!v.parse(p, len)) return false;
		if (!loadSeekTable(v, st)) return false;
		if (!pr.init(v)) return false;
		if (!lc.init(v.laneP, v.lens[0], v.n, v.startLane, kLaneTag)) return false;
		if (!tc.init(v.typeP, v.lens[1], v.n, v.startType, kTypeTag)) return false;
		if (!ic.init(v.indexP, v.lens[2], v.n, v.startIndex, kIndexTag)) return false;
		if ((v.flags & 1u) && v.lens[4] != 0) {
			ByteInput din;
			din.initMem(v.durP, v.lens[4]);
			if (!dc.init(din, (uint64_t)v.n, false, (uint64_t)v.n)) return false;
			durReady = true; durProduced = 0;
		}
		return true;
	}

	bool applySeek(uint32_t rank, const SeekRecord& rec) {
		if (rank >= v.n || (rank & 3u) != 0) return false;
		if (!pr.seekToRank(rank, rec)) return false;
		if (!lc.seekToRank(rank, rec.field[0])
				|| !tc.seekToRank(rank, rec.field[1])
				|| !ic.seekToRank(rank, rec.field[2])) return false;
		if (durReady) {
			if (!dc.restore(rec.durBefore, rec.dur)) return false;
			durProduced = rec.durBefore;
		}
		fieldRank = rank; nextRank = rank; durBeforeCur = rec.durBefore;
		seekApplied = true; seekRec = rec;
		return true;
	}

	bool initAtRank(const uint8_t* p, size_t len, uint32_t targetRank) {
		if (!initBase(p, len)) return false;
		if (targetRank >= v.n) return false;
		if (st.present && targetRank >= st.stride) {
			const uint32_t cp = (targetRank / st.stride) * st.stride;
			if (cp >= v.n || (cp & 3u) != 0) return false;
			const size_t ci = (size_t)(cp / st.stride - 1);
			if (ci >= st.count) return false;
			SeekRecord rec{};
			readSeekRecord(st.record(ci), rec);
			if (!applySeek(cp, rec)) return false;
		}
		while (nextRank < targetRank) {
			double pos = 0.0; bool hd = false;
			if (!pr.next(pos, hd)) return false;
			if (hd) ++durBeforeCur;
			++nextRank;
		}
		return true;
	}

	bool initFromPos(const uint8_t* p, size_t len, double from, bool useFrom) {
		if (!initBase(p, len)) return false;
		if (!useFrom || !st.present) return true;
		size_t lo = 0, hi = st.count;
		while (lo < hi) {
			const size_t mid = lo + (hi - lo) / 2;
			if (seekPosBefore(v, st.record(mid)) < from) lo = mid + 1; else hi = mid;
		}
		if (lo > 0) {
			const size_t ci = lo - 1;
			const uint64_t sr = (uint64_t)lo * st.stride;
			if (sr >= v.n) return false;
			SeekRecord rec{};
			readSeekRecord(st.record(ci), rec);
			if (!applySeek((uint32_t)sr, rec)) return false;
		}
		return true;
	}

	bool ensureCandidate() {
		if (bad) return false;
		if (haveCur) return true;
		if (nextRank >= v.n) return false;
		double pos = 0.0; bool hd = false;
		if (!pr.next(pos, hd)) {
			if (pr.bad) bad = true;
			return false;
		}
		curRank = nextRank++;
		curPos = pos; curHasDur = hd; haveCur = true;
		return true;
	}

	bool fillCurrent(ChartNote& out) {
		if (bad || !haveCur) return false;
		if (curRank < fieldRank) return false;
		if (curRank > fieldRank) {
			const size_t skip = (size_t)(curRank - fieldRank);
			if (!lc.skipNotes(skip) || !tc.skipNotes(skip) || !ic.skipNotes(skip)) {
				bad = true; return false;
			}
			fieldRank = curRank;
		}
		uint32_t lane = 0, type = 0, idx = 0;
		if (!lc.next(lane) || !tc.next(type) || !ic.next(idx)) { bad = true; return false; }
		++fieldRank;
		out.pos = curPos; out.dur = 0.0; out.idx = idx;
		out.kindLo = ((type & 0xFFFFFFu) << 8) | (lane & 0xFFu);
		if (curHasDur) {
			if (!durReady || durBeforeCur < durProduced) { bad = true; return false; }
			if (!dc.skip(durBeforeCur - durProduced)) { bad = true; return false; }
			uint64_t bits = 0;
			if (!dc.next(bits)) { bad = true; return false; }
			durProduced = durBeforeCur + 1;
			out.dur = bitsToDouble(bits);
		}
		return true;
	}

	bool advanceCurrent() {
		if (!haveCur) return false;
		if (curHasDur) ++durBeforeCur;
		haveCur = false;
		return true;
	}

	// Skip all candidates with pos < target using PositionReader's fast jump.
	// Returns false only on a malformed stream; after success haveCur tells
	// whether a candidate >= target exists.
	bool skipBelow(double target, uint32_t& skipped, uint64_t& skippedDurs) {
		skipped = 0; skippedDurs = 0;
		if (bad) return false;
		if (!ensureCandidate()) return !bad;
		while (haveCur && curPos < target) {
			++skipped;
			if (curHasDur) { ++skippedDurs; ++durBeforeCur; }
			haveCur = false;
			uint32_t k = 0; uint64_t kd = 0;
			if (!pr.skipToAtLeast(target, k, kd)) { bad = true; return false; }
			if ((uint64_t)k > (uint64_t)v.n - nextRank) { bad = true; return false; }
			nextRank += k;
			skipped += k; skippedDurs += kd; durBeforeCur += kd;
			if (!ensureCandidate()) break;
		}
		return !bad;
	}
};

struct PartPullCursor {
	PartBlockView pb;
	PartSeekTable st;
	FlatBlockCursor part[2];
	bool active[2] = { false, false };
	bool haveCur = false;
	double curPos = 0.0;
	bool chosenValid = false;
	uint32_t chosenPart = 0;
	uint32_t passed = 0;
	uint32_t tiePos = 0;
	bool seekApplied = false;
	bool bad = false;

	PartPullCursor() = default;
	PartPullCursor(const PartPullCursor&) = delete;
	PartPullCursor& operator=(const PartPullCursor&) = delete;

	void reserveWorkspace(const CursorReserveShape& sh = CursorReserveShape()) {
		st.raw.reserve(kMaxPartSeekRawBytes);
		part[0].reserveWorkspace(sh);
		part[1].reserveWorkspace(sh);
	}

	bool startAt(uint32_t startRank, const uint8_t* recP) {
		uint32_t c1 = 0, c2 = 0, tie = 0;
		if (startRank > 0) {
			if (!recP || startRank >= pb.n || st.stride == 0
					|| (startRank % st.stride) != 0) return false;
			c1 = u32At(recP + 8);
			tie = u32At(recP + 12);
			if (c1 > startRank || c1 > pb.part1N) return false;
			c2 = startRank - c1;
			if (c2 > pb.part2N || tie > pb.tieBits || tie > startRank) return false;
			tiePos = tie;
			seekApplied = true;
		}
		passed = startRank;
		active[0] = c1 < pb.part1N;
		active[1] = c2 < pb.part2N;
		if (active[0]) {
			if (!part[0].initAtRank(pb.part1P, pb.part1Bytes, c1)) return false;
		} else {
			part[0].haveCur = false;
		}
		if (active[1]) {
			if (!part[1].initAtRank(pb.part2P, pb.part2Bytes, c2)) return false;
		} else {
			part[1].haveCur = false;
		}
		return true;
	}

	bool init(const uint8_t* p, size_t len, double from, bool useFrom) {
		bad = false; haveCur = false; chosenValid = false; passed = 0; tiePos = 0;
		seekApplied = false; active[0] = active[1] = false;
		if (!pb.parse(p, len)) return false;
		if (!loadPartSeekTable(pb, st)) return false;
		uint32_t startRank = 0;
		const uint8_t* recP = nullptr;
		if (useFrom && st.present) {
			size_t lo = 0, hi = st.count;
			while (lo < hi) {
				const size_t mid = lo + (hi - lo) / 2;
				if (bitsToDouble(u64At(st.record(mid))) < from) lo = mid + 1; else hi = mid;
			}
			if (lo > 0) {
				const uint64_t sr = (uint64_t)lo * st.stride;
				if (sr >= pb.n) return false;
				startRank = (uint32_t)sr;
				recP = st.record(lo - 1);
			}
		}
		return startAt(startRank, recP);
	}

	bool initRank(const uint8_t* p, size_t len, uint32_t targetRank) {
		bad = false; haveCur = false; chosenValid = false; passed = 0; tiePos = 0;
		seekApplied = false; active[0] = active[1] = false;
		if (!pb.parse(p, len)) return false;
		if (targetRank >= pb.n) return false;
		if (!loadPartSeekTable(pb, st)) return false;
		uint32_t startRank = 0;
		const uint8_t* recP = nullptr;
		if (st.present && targetRank >= st.stride) {
			const uint32_t cp = (targetRank / st.stride) * st.stride;
			if (cp >= pb.n) return false;
			const size_t ci = (size_t)(cp / st.stride - 1);
			if (ci >= st.count) return false;
			startRank = cp;
			recP = st.record(ci);
		}
		if (!startAt(startRank, recP)) return false;
		while (passed < targetRank) {
			if (!resolveChoice()) return false;
			const uint32_t take = chosenPart;
			if (!part[take].advanceCurrent()) { bad = true; return false; }
			if (part[take].bad) { bad = true; return false; }
			chosenValid = false; haveCur = false; ++passed;
		}
		return true;
	}

	bool ensure() {
		if (bad) return false;
		if (chosenValid) return true;
		for (int p = 0; p < 2; ++p) {
			if (!active[p]) continue;
			if (!part[p].haveCur) {
				if (!part[p].ensureCandidate()) {
					if (part[p].bad) { bad = true; return false; }
					active[p] = false;
				}
			}
		}
		const bool h0 = active[0] && part[0].haveCur;
		const bool h1 = active[1] && part[1].haveCur;
		if (!h0 && !h1) { haveCur = false; return false; }
		curPos = !h0 ? part[1].curPos : (!h1 ? part[0].curPos
			: std::min(part[0].curPos, part[1].curPos));
		haveCur = true;
		return true;
	}

	bool resolveChoice() {
		if (bad) return false;
		if (chosenValid) return true;
		if (!ensure()) return false;
		const bool h0 = active[0] && part[0].haveCur;
		const bool h1 = active[1] && part[1].haveCur;
		if (h0 && (!h1 || part[0].curPos < part[1].curPos)) chosenPart = 0;
		else if (h1 && (!h0 || part[1].curPos < part[0].curPos)) chosenPart = 1;
		else {
			if (tiePos >= pb.tieBits || !pb.tieP) { bad = true; return false; }
			const bool bit = ((pb.tieP[tiePos >> 3] >> (tiePos & 7u)) & 1u) != 0;
			++tiePos;
			chosenPart = bit ? 1u : 0u;
		}
		curPos = part[chosenPart].curPos;
		chosenValid = true; haveCur = true;
		return true;
	}

	bool ensureCandidate() { return ensure(); }

	bool fillCurrent(ChartNote& out) {
		if (!resolveChoice()) return false;
		if (!part[chosenPart].fillCurrent(out)) { bad = true; return false; }
		return true;
	}

	bool advanceCurrent() {
		if (!resolveChoice()) return false;
		const uint32_t p = chosenPart;
		if (!part[p].advanceCurrent()) { bad = true; return false; }
		if (part[p].bad) { bad = true; return false; }
		chosenValid = false; haveCur = false; ++passed;
		return true;
	}

	bool skipBelow(double target, uint32_t& skipped) {
		skipped = 0;
		if (bad) return false;
		for (;;) {
			if (!ensure()) { if (bad) return false; break; }
			if (!haveCur) break;
			if (!(curPos < target)) break;
			const bool h0 = active[0] && part[0].haveCur;
			const bool h1 = active[1] && part[1].haveCur;
			const double p0 = h0 ? part[0].curPos : 0.0;
			const double p1 = h1 ? part[1].curPos : 0.0;
			if (h0 && h1 && p0 == p1) {
				if (!resolveChoice()) return false;
				const uint32_t p = chosenPart;
				if (!part[p].advanceCurrent()) { bad = true; return false; }
				if (part[p].bad) { bad = true; return false; }
				chosenValid = false; haveCur = false;
				++passed; ++skipped;
				continue;
			}
			if (h0 && (!h1 || p0 < p1)) {
				const double stop = (h1 && p1 < target) ? p1 : target;
				uint32_t k = 0; uint64_t kd = 0;
				if (!part[0].skipBelow(stop, k, kd)) { bad = true; return false; }
				if (k == 0) {
					if (!part[0].advanceCurrent()) { bad = true; return false; }
					if (part[0].bad) { bad = true; return false; }
					k = 1;
				}
				passed += k; skipped += k;
				continue;
			}
			if (h1 && (!h0 || p1 < p0)) {
				const double stop = (h0 && p0 < target) ? p0 : target;
				uint32_t k = 0; uint64_t kd = 0;
				if (!part[1].skipBelow(stop, k, kd)) { bad = true; return false; }
				if (k == 0) {
					if (!part[1].advanceCurrent()) { bad = true; return false; }
					if (part[1].bad) { bad = true; return false; }
					k = 1;
				}
				passed += k; skipped += k;
				continue;
			}
			bad = true; return false;
		}
		return !bad;
	}
};

struct LanePullCursor {
	LaneBlockView lb;
	LaneSeekTable st;
	FieldCursor oc;
	int laneMap[256];
	uint32_t counts[256];
	uint8_t started[256];
	std::vector<std::unique_ptr<FlatBlockCursor>> laneCur;
	uint32_t passed = 0;
	uint32_t curLi = 0;
	uint32_t curLocalRank = 0;
	double curPos = 0.0;
	bool haveCur = false;
	bool seekApplied = false;
	bool bad = false;

	LanePullCursor() = default;
	LanePullCursor(const LanePullCursor&) = delete;
	LanePullCursor& operator=(const LanePullCursor&) = delete;

	void reserveWorkspace(const CursorReserveShape& sh = CursorReserveShape()) {
		st.raw.reserve(sh.laneSeekBytes > 65536 ? sh.laneSeekBytes : 65536);
		oc.dict.reserve(sh.fieldDict); oc.pre.reserve(sh.fieldPre); oc.pat.reserve(sh.fieldPat);
		size_t laneNeed = sh.laneCount < 2 ? 2 : sh.laneCount;
		if (laneNeed > 256) laneNeed = 256;
		laneCur.reserve(laneNeed > 4 ? laneNeed : 4);
		while (laneCur.size() < laneNeed) {
			std::unique_ptr<FlatBlockCursor> c(new FlatBlockCursor());
			c->reserveWorkspace(sh);
			laneCur.push_back(std::move(c));
		}
	}

	bool startAt(uint32_t startRank, const uint8_t* recP) {
		if (startRank > 0) {
			if (!recP || !st.present || startRank >= lb.n || st.stride == 0
					|| (startRank % st.stride) != 0) return false;
			FieldSeekState fs;
			laneOrderSeekState(recP, fs);
			uint64_t sum = 0;
			for (uint32_t li = 0; li < lb.laneCount; ++li) {
				const uint32_t c = u32At(recP + 28 + (size_t)li * 4);
				if (c > lb.lanes[li].noteCount) return false;
				counts[li] = c; sum += c;
			}
			if (sum != startRank || fs.prev > 255u) return false;
			const int pl = laneMap[fs.prev];
			if (pl < 0 || counts[(size_t)pl] == 0) return false;
			if (!oc.seekToRank(startRank, fs)) return false;
			seekApplied = true;
		}
		passed = startRank;
		return true;
	}

	bool initBase(const uint8_t* p, size_t len) {
		bad = false; haveCur = false; passed = 0; curLi = 0; curLocalRank = 0;
		curPos = 0.0; seekApplied = false;
		if (!lb.parse(p, len)) return false;
		if (!loadLaneSeekTable(lb, st)) return false;
		for (int i = 0; i < 256; ++i) {
			laneMap[i] = -1; counts[i] = 0; started[i] = 0;
		}
		for (uint32_t i = 0; i < lb.laneCount; ++i) laneMap[lb.lanes[i].laneId] = (int)i;
		try {
			if (laneCur.size() < (size_t)lb.laneCount) laneCur.resize((size_t)lb.laneCount);
		} catch (...) { return false; }
		if (!oc.init(lb.orderP, lb.orderLen, lb.n, lb.startLane, kLaneTag)) return false;
		return true;
	}

	bool init(const uint8_t* p, size_t len, double from, bool useFrom) {
		if (!initBase(p, len)) return false;
		if (!useFrom || !st.present) return true;
		size_t lo = 0, hi = st.count;
		while (lo < hi) {
			const size_t mid = lo + (hi - lo) / 2;
			if (bitsToDouble(u64At(st.record(mid))) < from) lo = mid + 1; else hi = mid;
		}
		if (lo > 0) {
			const uint64_t sr = (uint64_t)lo * st.stride;
			if (sr >= lb.n) return false;
			return startAt((uint32_t)sr, st.record(lo - 1));
		}
		return true;
	}

	bool initRank(const uint8_t* p, size_t len, uint32_t targetRank) {
		if (!initBase(p, len)) return false;
		if (targetRank >= lb.n) return false;
		uint32_t startRank = 0;
		const uint8_t* recP = nullptr;
		if (st.present && targetRank >= st.stride) {
			const uint32_t cp = (targetRank / st.stride) * st.stride;
			if (cp >= lb.n) return false;
			const size_t ci = (size_t)(cp / st.stride - 1);
			if (ci >= st.count) return false;
			startRank = cp;
			recP = st.record(ci);
		}
		if (!startAt(startRank, recP)) return false;
		while (passed < targetRank) {
			if (!ensure()) return false;
			if (!advanceCurrent()) return false;
		}
		return true;
	}

	bool ensure() {
		if (bad) return false;
		if (haveCur) return true;
		if (passed >= lb.n) return false;
		uint32_t laneVal = 0;
		if (!oc.next(laneVal)) { bad = true; return false; }
		if (laneVal > 255u) { bad = true; return false; }
		if (!seekApplied && passed == 0 && laneVal != lb.startLane) { bad = true; return false; }
		const int liSide = laneMap[laneVal];
		if (liSide < 0) { bad = true; return false; }
		const uint32_t li = (uint32_t)liSide;
		const uint32_t c = counts[li];
		if (c >= lb.lanes[li].noteCount) { bad = true; return false; }
		if (!laneCur[li]) {
			try {
				laneCur[li].reset(new FlatBlockCursor());
				laneCur[li]->reserveWorkspace();
			} catch (...) { laneCur[li].reset(); bad = true; return false; }
		}
		FlatBlockCursor& child = *laneCur[li];
		if (!started[li]) {
			if (!child.initAtRank(lb.lanes[li].block, lb.lanes[li].blockBytes, c)) {
				bad = true; return false;
			}
			started[li] = 1;
		}
		if (!child.ensureCandidate()) {
			if (child.bad) bad = true;
			else bad = true;
			return false;
		}
		if (child.curRank != c) { bad = true; return false; }
		curLi = li; curLocalRank = c; curPos = child.curPos; haveCur = true;
		return true;
	}

	bool ensureCandidate() { return ensure(); }

	bool fillCurrent(ChartNote& out) {
		if (!ensure()) return false;
		FlatBlockCursor& child = *laneCur[curLi];
		if (!child.fillCurrent(out)) { bad = true; return false; }
		return true;
	}

	bool advanceCurrent() {
		if (!ensure()) return false;
		FlatBlockCursor& child = *laneCur[curLi];
		if (!child.advanceCurrent()) { bad = true; return false; }
		if (child.bad) { bad = true; return false; }
		counts[curLi] = curLocalRank + 1;
		++passed;
		haveCur = false;
		return true;
	}

	bool skipBelow(double target, uint32_t& skipped) {
		skipped = 0;
		if (bad) return false;
		while (ensure()) {
			if (!(curPos < target)) break;
			FlatBlockCursor& child = *laneCur[curLi];
			if (!child.advanceCurrent()) { bad = true; return false; }
			if (child.bad) { bad = true; return false; }
			counts[curLi] = curLocalRank + 1;
			++passed; ++skipped;
			haveCur = false;
		}
		return !bad;
	}
};

struct BlockPullCursor {
	enum Kind { None, Flat, Part, Lane } kind = None;
	FlatBlockCursor flat;
	PartPullCursor part;
	LanePullCursor lane;
	bool bad = false;

	BlockPullCursor() = default;
	BlockPullCursor(const BlockPullCursor&) = delete;
	BlockPullCursor& operator=(const BlockPullCursor&) = delete;

	void reserveWorkspace(const CursorReserveShape& sh = CursorReserveShape()) {
		flat.reserveWorkspace(sh);
		part.reserveWorkspace(sh);
		lane.reserveWorkspace(sh);
	}

	bool initFromPos(const uint8_t* p, size_t len, double from, bool useFrom) {
		bad = false; kind = None;
		if (!p || len < 4) return false;
		const uint32_t magic = u32At(p);
		if (magic == kPartBlockMagic) {
			if (!part.init(p, len, from, useFrom)) return false;
			kind = Part; return true;
		}
		if (magic == kLaneBlockMagic) {
			if (!lane.init(p, len, from, useFrom)) return false;
			kind = Lane; return true;
		}
		if (!flat.initFromPos(p, len, from, useFrom)) return false;
		kind = Flat; return true;
	}

	bool initFromRank(const uint8_t* p, size_t len, uint32_t rank) {
		bad = false; kind = None;
		if (!p || len < 4) return false;
		const uint32_t magic = u32At(p);
		if (magic == kPartBlockMagic) {
			if (!part.initRank(p, len, rank)) return false;
			kind = Part; return true;
		}
		if (magic == kLaneBlockMagic) {
			if (!lane.initRank(p, len, rank)) return false;
			kind = Lane; return true;
		}
		if (!flat.initAtRank(p, len, rank)) return false;
		kind = Flat; return true;
	}

	bool ensureCandidate() {
		switch (kind) {
		case Flat: return flat.ensureCandidate();
		case Part: return part.ensureCandidate();
		case Lane: return lane.ensureCandidate();
		default: return false;
		}
	}

	bool peekPos(double& pos) {
		if (!ensureCandidate()) return false;
		switch (kind) {
		case Flat: pos = flat.curPos; return true;
		case Part: pos = part.curPos; return true;
		case Lane: pos = lane.curPos; return true;
		default: return false;
		}
	}

	bool fillCurrent(ChartNote& out) {
		if (!ensureCandidate()) return false;
		switch (kind) {
		case Flat: return flat.fillCurrent(out);
		case Part: return part.fillCurrent(out);
		case Lane: return lane.fillCurrent(out);
		default: return false;
		}
	}

	bool advanceCurrent() {
		switch (kind) {
		case Flat: return flat.advanceCurrent();
		case Part: return part.advanceCurrent();
		case Lane: return lane.advanceCurrent();
		default: return false;
		}
	}

	bool skipBelow(double target, uint32_t& skipped) {
		skipped = 0;
		switch (kind) {
		case Flat: {
			uint64_t kd = 0;
			return flat.skipBelow(target, skipped, kd);
		}
		case Part: return part.skipBelow(target, skipped);
		case Lane: return lane.skipBelow(target, skipped);
		default: return false;
		}
	}

	uint32_t currentLocalRank() const {
		switch (kind) {
		case Flat: return flat.curRank;
		case Part: return part.passed;
		case Lane: return lane.passed;
		default: return 0;
		}
	}

	bool hasError() const {
		switch (kind) {
		case Flat: return flat.bad;
		case Part: return part.bad;
		case Lane: return lane.bad;
		default: return bad;
		}
	}
};

// Reusable point-read state. Sequential getNoteFields() calls continue from
// the cursor's current position instead of restoring the block from rank 0 on
// every note. Bounds queries reuse the same cursor after invalidating it.
struct PointReadWorkspace {
	BlockPullCursor cur;
	const uint8_t* blockP = nullptr;
	size_t blockLen = 0;
	uint32_t nextRank = 0;
	bool sequentialValid = false;
	uint64_t ownerToken = 0;
	uint64_t ownerGen = 0;

	void invalidate() {
		sequentialValid = false;
		blockP = nullptr;
		blockLen = 0;
		nextRank = 0;
	}
	void touchOwner(uint64_t token, uint64_t gen) {
		if (ownerToken != token || ownerGen != gen) {
			ownerToken = token;
			ownerGen = gen;
			invalidate();
		}
	}
	void reserveWorkspace(const CursorReserveShape& sh = CursorReserveShape()) {
		cur.reserveWorkspace(sh);
	}
	BlockPullCursor& forQuery(uint64_t token, uint64_t gen) {
		touchOwner(token, gen);
		invalidate();
		return cur;
	}
	bool readAt(const uint8_t* p, size_t len, uint32_t rank, ChartNote& out,
			uint64_t token, uint64_t gen) {
		touchOwner(token, gen);
		if (sequentialValid && blockP == p && blockLen == len && rank == nextRank) {
			if (cur.fillCurrent(out)) {
				if (cur.advanceCurrent()) {
					nextRank = rank + 1;
					return true;
				}
				invalidate();
				return true;
			}
			invalidate();
		}
		sequentialValid = false;
		if (!cur.initFromRank(p, len, rank)) return false;
		if (!cur.fillCurrent(out)) return false;
		if (cur.advanceCurrent()) {
			blockP = p; blockLen = len; nextRank = rank + 1;
			sequentialValid = true;
		} else {
			invalidate();
		}
		return true;
	}
};

static PointReadWorkspace& pointReadWorkspace() {
	static thread_local PointReadWorkspace ws;
	return ws;
}

// Rank of the first note >= target (or > target when strict) using the
// reusable pull cursor workspace, so repeated Haxe point/bound queries do
// not allocate seek tables or decoded block note vectors.
static bool blockRankAtOrAfterReuse(const uint8_t* p, size_t len, double target,
		bool strict, uint32_t& rankOut, bool& found,
		uint64_t ownerToken, uint64_t ownerGen) {
	found = false;
	BlockPullCursor& ws = pointReadWorkspace().forQuery(ownerToken, ownerGen);
	if (!ws.initFromPos(p, len, target, true)) return false;
	uint32_t skipped = 0;
	if (!ws.skipBelow(target, skipped)) return false;
	if (!ws.ensureCandidate()) return !ws.hasError();
	if (strict) {
		double pos = 0.0;
		if (!ws.peekPos(pos)) return !ws.hasError();
		if (pos == target) {
			const double bound = std::nextafter(target,
				std::numeric_limits<double>::infinity());
			if (!ws.skipBelow(bound, skipped)) return false;
			if (!ws.ensureCandidate()) return !ws.hasError();
		}
	}
	rankOut = ws.currentLocalRank();
	found = true;
	return true;
}

// ---------------------------------------------------------------------------
// Shard encoding / directory parsing.
// ---------------------------------------------------------------------------
static inline bool majorGapChange(double g, double pg) {
	if (!(g > 0.0) || !(pg > 0.0)) return false;
	const double diff = std::fabs(g - pg);
	if (diff < 0.0001) return false;
	const double hi = g > pg ? g : pg;
	const double lo = g > pg ? pg : g;
	return hi >= lo * 2.0;
}

struct EncodeBlockRange {
	size_t begin = 0;
	size_t count = 0;
};

// Adaptive delta-compression plan: each run starts with a 2^16 note limit.
// When a run reaches its current limit, its positive gaps are checked for
// delta-compression diversity; a repetitive run doubles its limit (up to
// 2^28), while a noisy run closes the block at the current limit. A major
// gap change or a position decrease also closes the run and resets the limit
// to 2^16 for the next block.
static void planShardBlocksImpl(const ChartNote* notes, size_t n,
		uint32_t startLimit, uint32_t maxLimit, std::vector<EncodeBlockRange>& out) {
	out.clear();
	if (n == 0) return;
	if (startLimit == 0) startLimit = 1;
	if (maxLimit < startLimit) maxLimit = startLimit;
	const size_t kDistinctCap = 65536;
	size_t begin = 0;
	while (begin < n) {
		size_t end = begin + 1;
		uint64_t limit = startLimit;
		std::unordered_map<uint64_t, uint8_t> gapSeen;
		gapSeen.reserve(256);
		double prevPos = notes[begin].pos;
		double prevGap = 0.0;
		bool distinctOpen = true;
		while (end < n) {
			const double curPos = notes[end].pos;
			if (curPos < prevPos) break;
			const double gap = curPos - prevPos;
			if (end - begin >= 2 && majorGapChange(gap, prevGap)) break;
			const size_t len = end - begin;
			if ((uint64_t)len >= limit) {
				if (limit >= maxLimit) break;
				uint64_t threshold = (uint64_t)len / 16;
				if (threshold < 64) threshold = 64;
				if (threshold > kDistinctCap) threshold = kDistinctCap;
				if (gapSeen.size() > threshold) break; // too noisy to extend
				limit = std::min<uint64_t>(maxLimit, limit * 2ull);
			}
			if (distinctOpen && gap > 0.0) {
				if (gapSeen.size() < kDistinctCap) {
					gapSeen.emplace(dbits(gap), (uint8_t)1);
					if (gapSeen.size() >= kDistinctCap) distinctOpen = false;
				} else {
					distinctOpen = false;
				}
			}
			prevPos = curPos;
			prevGap = gap;
			++end;
		}
		out.push_back({ begin, end - begin });
		begin = end;
	}
}

static std::vector<EncodeBlockRange> planShardBlocks(const ChartNote* notes, size_t n) {
	std::vector<EncodeBlockRange> out;
	planShardBlocksImpl(notes, n, kDeltaLimitStart, kDeltaLimitMax, out);
	return out;
}

static std::vector<uint8_t> assembleShardPayload(const ChartNote* notes, size_t n,
		const std::vector<EncodeBlockRange>& ranges, const std::vector<std::vector<uint8_t>>& blocks) {
	uint32_t startLane = 0, startType = 0, startIndex = 0;
	if (n > 0) { startLane = chart_laneOf(notes[0]); startType = chart_typeOf(notes[0]); startIndex = notes[0].idx; }
	ByteWriter w;
	w.put32((uint32_t)'F' | ((uint32_t)'6' << 8) | ((uint32_t)'S' << 16) | ((uint32_t)'2' << 24));
	w.put16(2);
	w.put16(0);
	w.put32((uint32_t)blocks.size());
	w.put32((uint32_t)n);
	w.put32(startLane);
	w.put32(startType);
	w.put32(startIndex);
	w.put32(0);
	w.putF64(n > 0 ? notes[0].pos : 0.0);
	w.putF64(n > 0 ? notes[n - 1].pos : 0.0);
	for (size_t i = 0; i < blocks.size(); ++i) {
		const EncodeBlockRange& rg = ranges[i];
		w.put32((uint32_t)rg.count);
		w.put32((uint32_t)blocks[i].size());
		w.putF64(notes[rg.begin].pos);
		w.putF64(notes[rg.begin + rg.count - 1].pos);
	}
	for (const auto& b : blocks) w.putBytes(b.data(), b.size());
	return w.b;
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

static bool decodeShard(const uint8_t* p, size_t len, std::vector<ChartNote>& out) {
	out.clear();
	std::vector<ShardBlockRef> blocks;
	uint32_t n = 0;
	if (!parseShardBlocks(p, len, blocks, nullptr, nullptr, nullptr, nullptr, nullptr, &n)) return false;
	try { out.resize(n); } catch (...) { return false; }
	std::atomic<bool> failed{ false };
	auto runOne = [&](size_t i) {
		if (failed.load(std::memory_order_relaxed)) return;
		const ShardBlockRef& b = blocks[i];
		const bool allowDual = blocks.size() == 1;
		if (!decodeBlockToPointer(p + b.offset, b.bytes, out.data() + b.rankBase,
				b.noteCount, allowDual)) failed.store(true, std::memory_order_relaxed);
	};
	const int T = fvc6_all_threads();
	const int use = (blocks.size() > 1 && n >= 4096)
		? (int)std::min<size_t>((size_t)T, blocks.size()) : 1;
	try {
		if (use > 1) fvc6_parallel_for(blocks.size(), use, runOne);
		else for (size_t i = 0; i < blocks.size(); ++i) runOne(i);
	} catch (...) {
		out.clear();
		return false;
	}
	if (failed.load(std::memory_order_relaxed)) { out.clear(); return false; }
	return true;
}

// ---------------------------------------------------------------------------
// File encoding / directory parsing.
// ---------------------------------------------------------------------------
static std::vector<uint8_t> encodeFile(const std::vector<ChartNote>& notes) {
	// Group consecutive notes into one-second shards (shard = floor(pos)).
	struct ShardRange { size_t begin, count; };
	std::vector<ShardRange> shards;
	size_t i = 0;
	while (i < notes.size()) {
		const int64_t sec = (int64_t)std::floor(notes[i].pos);
		size_t j = i + 1;
		while (j < notes.size() && (int64_t)std::floor(notes[j].pos) == sec) ++j;
		shards.push_back({ i, j - i });
		i = j;
	}
	// Flatten every block of every shard into one job list so all hardware
	// threads work on blocks across the whole file, not only inside one shard.
	struct Job { size_t s; size_t b; };
	std::vector<std::vector<EncodeBlockRange>> plans(shards.size());
	std::vector<std::vector<std::vector<uint8_t>>> blockData(shards.size());
	std::vector<Job> jobs;
	for (size_t s = 0; s < shards.size(); ++s) {
		plans[s] = planShardBlocks(notes.data() + shards[s].begin, shards[s].count);
		blockData[s].resize(plans[s].size());
		for (size_t b = 0; b < plans[s].size(); ++b) jobs.push_back({ s, b });
	}
	if (!jobs.empty()) {
		const int T = fvc6_all_threads();
		const int outer = (int)std::min<size_t>((size_t)T, jobs.size());
		const int inner = std::max(1, T / outer);
		fvc6_parallel_for(jobs.size(), outer, [&](size_t j) {
			const Job job = jobs[j];
			const EncodeBlockRange& rg = plans[job.s][job.b];
			blockData[job.s][job.b] = encodeBlock(notes.data() + shards[job.s].begin + rg.begin,
				rg.count, inner);
		});
	}
	std::vector<std::vector<uint8_t>> payloads(shards.size());
	for (size_t s = 0; s < shards.size(); ++s) {
		payloads[s] = assembleShardPayload(notes.data() + shards[s].begin,
			shards[s].count, plans[s], blockData[s]);
	}

	ByteWriter w;
	w.put32((uint32_t)'F' | ((uint32_t)'V' << 8) | ((uint32_t)'C' << 16) | ((uint32_t)'6' << 24));
	w.put16(2);
	w.put16((uint16_t)kFileHeaderBytes);
	w.put32(0);
	w.put32((uint32_t)shards.size());
	w.put64((uint64_t)notes.size());
	w.put64(kFileHeaderBytes);
	const uint64_t dataOffset = kFileHeaderBytes + (uint64_t)shards.size() * kFileDirEntryBytes;
	w.put64(dataOffset);
	uint64_t totalBytes = dataOffset;
	for (const auto& pl : payloads) totalBytes += pl.size();
	w.put64(totalBytes);
	w.put32(kMaxBlockNotes);
	w.put32(0);
	w.put64(0);
	uint64_t off = dataOffset;
	for (size_t s = 0; s < shards.size(); ++s) {
		const size_t b = shards[s].begin, c = shards[s].count;
		const int64_t sec = (int64_t)std::floor(notes[b].pos);
		w.put64((uint64_t)sec);
		w.put64((uint64_t)c);
		w.put64(off);
		w.putF64(notes[b].pos);
		w.putF64(notes[b + c - 1].pos);
		w.put32((uint32_t)payloads[s].size());
		w.put32(0);
		off += payloads[s].size();
	}
	for (const auto& pl : payloads) w.putBytes(pl.data(), pl.size());
	return w.b;
}

struct DirEntry {
	int64_t sec = 0;
	uint64_t noteCount = 0;
	uint64_t payloadOffset = 0;
	double firstPos = 0.0;
	double lastPos = 0.0;
	uint32_t payloadBytes = 0;
};

static bool parseFile(const uint8_t* data, size_t size, uint32_t& shardCount, uint64_t& totalNotes) {
	if (size < kFileHeaderBytes) return false;
	if (u32At(data) != ((uint32_t)'F' | ((uint32_t)'V' << 8) | ((uint32_t)'C' << 16) | ((uint32_t)'6' << 24))) return false;
	if (u16At(data + 4) != 2) return false;
	const uint16_t headerBytes = u16At(data + 6);
	if (headerBytes != kFileHeaderBytes) return false;
	shardCount = u32At(data + 12);
	totalNotes = u64At(data + 16);
	const uint64_t dirOffset = u64At(data + 24);
	if (dirOffset != kFileHeaderBytes) return false;
	const uint64_t dataOffset = u64At(data + 32);
	const uint64_t dirBytes = (uint64_t)kFileHeaderBytes + (uint64_t)shardCount * kFileDirEntryBytes;
	if (dataOffset != dirBytes) return false;
	if (u64At(data + 40) != (uint64_t)size) return false;
	if (dirBytes > size) return false;
	uint64_t sum = 0;
	int64_t prevSec = INT64_MIN;
	for (uint32_t s = 0; s < shardCount; ++s) {
		const uint8_t* e = data + kFileHeaderBytes + (size_t)s * kFileDirEntryBytes;
		DirEntry d;
		d.sec = (int64_t)u64At(e);
		d.noteCount = u64At(e + 8);
		d.payloadOffset = u64At(e + 16);
		d.firstPos = f64At(e + 24);
		d.lastPos = f64At(e + 32);
		d.payloadBytes = u32At(e + 40);
		if (d.noteCount == 0) return false;
		if (s > 0 && d.sec <= prevSec) return false;
		prevSec = d.sec;
		if (!(d.firstPos <= d.lastPos)) return false;
		if (d.payloadOffset < dirBytes || d.payloadOffset > size || d.payloadBytes < kShardHeaderBytes) return false;
		if (d.payloadBytes > size - d.payloadOffset) return false;
		sum += d.noteCount;
	}
	if (sum != totalNotes) return false;
	return true;
}

static inline bool dirEntryAt(const uint8_t* data, uint32_t idx, DirEntry& d) {
	const uint8_t* e = data + kFileHeaderBytes + (size_t)idx * kFileDirEntryBytes;
	d.sec = (int64_t)u64At(e);
	d.noteCount = u64At(e + 8);
	d.payloadOffset = u64At(e + 16);
	d.firstPos = f64At(e + 24);
	d.lastPos = f64At(e + 32);
	d.payloadBytes = u32At(e + 40);
	return true;
}

struct FileBlockJob {
	uint32_t shardIndex = 0;
	const uint8_t* p = nullptr;
	uint32_t bytes = 0;
	uint32_t noteCount = 0;
	uint64_t globalRankBase = 0;
};

// Parse the directory and every shard directory into one flat block job list.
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
	// Longest blocks first keeps worker tails short under work stealing.
	std::stable_sort(jobs.begin(), jobs.end(), [](const FileBlockJob& a, const FileBlockJob& b) {
		return a.noteCount > b.noteCount;
	});
	return true;
}

using FileBlockVisitor = bool (*)(const ChartNote* notes, size_t count,
		uint32_t shardIndex, uint64_t globalRankBase, void* user);

// Parallel full-file decode across blocks. Each worker owns one reusable
// block buffer and calls visit() immediately, so the whole chart does not
// need to fit in RAM. Calls arrive in block-completion order, not file order;
// globalRankBase gives each block's exact note offset in the file.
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

// Parallel full-file decode into one flat vector (small callers/tests).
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

// ---------------------------------------------------------------------------
// Per-unit judgement bits (1 bit each, grows/shrinks with edits).
// ---------------------------------------------------------------------------
namespace fvc6 {

// Sparse paged bit set: pages are created only when a true bit is written, so
// reading or judging a few notes in a huge shard never allocates a dense
// per-shard bit array.
class FlagBits {
public:
	static constexpr uint32_t kPageShift = 12; // 4096 bits = 64 words per page
	static constexpr uint32_t kPageWords = (1u << kPageShift) / 64u;
	static constexpr uint32_t kPageMask = (1u << kPageShift) - 1u;
	struct Page { uint64_t w[kPageWords] = {}; };
	std::unordered_map<uint32_t, Page> pages;
	uint64_t n = 0;
	void reset(uint64_t count) {
		n = count;
		pages.clear();
	}
	void clearAll() {
		pages.clear();
	}
	size_t pageCount() const { return pages.size(); }
	bool get(uint64_t i) const {
		if (i >= n) return false;
		auto it = pages.find((uint32_t)(i >> kPageShift));
		if (it == pages.end()) return false;
		const uint32_t word = (uint32_t)((i >> 6) & (kPageWords - 1u));
		return ((it->second.w[word] >> (i & 63)) & 1ull) != 0;
	}
	void set(uint64_t i, bool v) {
		if (i >= n) return;
		const uint32_t pi = (uint32_t)(i >> kPageShift);
		const uint32_t word = (uint32_t)((i >> 6) & (kPageWords - 1u));
		const uint64_t m = 1ull << (i & 63);
		if (!v) {
			auto it = pages.find(pi);
			if (it != pages.end()) it->second.w[word] &= ~m;
			return;
		}
		pages[pi].w[word] |= m;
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

static void scanFieldCursorShape(const uint8_t* p, size_t len, size_t maxCommands,
		CursorReserveShape& sh) {
	if (!p || len < 2) return;
	const uint8_t mode = p[0];
	if (mode != 1 && mode != 2) return;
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
	uint64_t dc = 0;
	if (!getVarint(dc) || dc > maxCommands || dc > (uint64_t)(len - pos) / 32u) return;
	if ((size_t)dc > sh.fieldDict) sh.fieldDict = (size_t)dc;
	pos += (size_t)dc * 32u;
	if (mode == 1) return;
	uint64_t pre = 0;
	if (!getVarint(pre) || pre > maxCommands) return;
	if ((size_t)pre > sh.fieldPre) sh.fieldPre = (size_t)pre;
	for (uint64_t i = 0; i < pre; ++i) {
		uint64_t idx = 0;
		if (!getVarint(idx) || idx >= dc) return;
	}
	uint64_t per = 0;
	if (!getVarint(per) || per == 0 || per > maxCommands - pre) return;
	if ((size_t)per > sh.fieldPat) sh.fieldPat = (size_t)per;
	for (uint64_t i = 0; i < per; ++i) {
		uint64_t idx = 0;
		if (!getVarint(idx) || idx >= dc) return;
	}
}

static void scanRleDictShape(ByteInput& in, uint64_t limit, CursorReserveShape& sh) {
	uint64_t dc = 0;
	if (!in.getVarint(dc) || dc > limit) return;
	if ((size_t)dc > sh.rleDict) sh.rleDict = (size_t)dc;
	for (uint64_t i = 0; i < dc; ++i) {
		uint64_t v = 0;
		if (!in.getVarint(v)) return;
	}
	uint64_t sub = 0;
	if (!in.getVarint(sub)) return;
	if (sub == 0) {
		uint64_t runCount = 0;
		in.getVarint(runCount);
		return;
	}
	if (sub != 1) return;
	uint64_t pre = 0;
	if (!in.getVarint(pre) || pre > limit || pre > (1ull << 20)) return;
	if ((size_t)pre > sh.rlePrefix) sh.rlePrefix = (size_t)pre;
	for (uint64_t i = 0; i < pre; ++i) {
		uint64_t idx = 0;
		if (!in.getVarint(idx) || idx >= dc) return;
	}
	uint64_t per = 0;
	if (!in.getVarint(per) || per == 0 || per > limit - pre) return;
	if ((size_t)per > sh.rlePeriod) sh.rlePeriod = (size_t)per;
	for (uint64_t i = 0; i < per; ++i) {
		uint64_t idx = 0;
		if (!in.getVarint(idx) || idx >= dc) return;
	}
}

static void scanZstdRleShape(const uint8_t* data, size_t len, size_t noteCount,
		CursorReserveShape& sh) {
	if (!data || len < 4 || noteCount == 0) return;
	const uint64_t maxOut = (uint64_t)noteCount * 12ull + (1ull << 20);
	if (maxOut > (uint64_t)(size_t)-1) return;
	struct ScanZstd {
		ZstdByteStream zs;
	};
	static thread_local ScanZstd scratch;
	try {
		scratch.zs.reserveWorkspace();
		if (!scratch.zs.init(data, len, maxOut)) return;
		ByteInput in;
		in.initZstd(&scratch.zs);
		scanRleDictShape(in, (uint64_t)noteCount - 1u, sh);
	} catch (...) {
	}
}

static void scanFlatCursorShape(const BlockView& v, CursorReserveShape& sh) {
	if (v.n == 0) return;
	const size_t maxCmds = ((size_t)v.n + 3u) / 4u;
	scanFieldCursorShape(v.laneP, v.lens[0], maxCmds, sh);
	scanFieldCursorShape(v.typeP, v.lens[1], maxCmds, sh);
	scanFieldCursorShape(v.indexP, v.lens[2], maxCmds, sh);
	if ((v.flags & 1u) && v.lens[4] != 0) {
		ByteInput din;
		din.initMem(v.durP, v.lens[4]);
		scanRleDictShape(din, v.n, sh);
	}
	if (v.posMode == 0 && v.lens[3] != 0) {
		ByteInput gin;
		gin.initMem(v.posP, v.lens[3]);
		scanRleDictShape(gin, v.n > 0 ? (uint64_t)v.n - 1 : 0, sh);
	} else if (v.posMode == 4 && v.lens[3] != 0) {
		scanZstdRleShape(v.posP, v.lens[3], v.n, sh);
	}
	size_t chunkLen = v.n < (size_t)kXorChunkNotes ? (size_t)v.n : (size_t)kXorChunkNotes;
	if (v.posMode == 2 && v.n <= kXorLegacyMax) {
		size_t need = (size_t)v.n * 8u;
		if (need > sh.planesBytes) sh.planesBytes = need;
	} else if (v.posMode == 6 && v.lens[3] >= 8 && v.posP
			&& u32At(v.posP) == kXorChunkNotes) {
		const uint32_t cc = u32At(v.posP + 4);
		if (cc > 0) {
			size_t bytes = chunkLen * 8u;
			if (bytes > sh.planesBytes) sh.planesBytes = bytes;
			if (chunkLen > sh.storedChunkNotes) sh.storedChunkNotes = chunkLen;
			if ((size_t)cc > sh.xorChunkEntries) sh.xorChunkEntries = cc;
		}
	} else if ((v.posMode == 4 || v.posMode == 5) && v.lens[3] >= 8 && v.posP
			&& u32At(v.posP) == kTickZstdChunkMagic) {
		const uint32_t cc = u32At(v.posP + 4);
		if (cc > 0 && cc <= (size_t)(v.lens[3] / 8u) + 1u) {
			if ((size_t)cc > sh.zstdChunks) sh.zstdChunks = cc;
		}
	}
}

static void scanBlockCursorShape(const uint8_t* p, size_t len, CursorReserveShape& sh, int depth) {
	if (!p || len < 4 || depth > 4) return;
	const uint32_t magic = u32At(p);
	if (magic == kLaneBlockMagic) {
		LaneBlockView lb;
		if (!lb.parse(p, len)) return;
		scanFieldCursorShape(lb.orderP, lb.orderLen, ((size_t)lb.n + 3u) / 4u, sh);
		if ((size_t)lb.laneCount > sh.laneCount) sh.laneCount = lb.laneCount;
		if (lb.seekLen >= 8 && lb.seekP && lb.n > kSeekStride) {
			const uint32_t stride = u32At(lb.seekP);
			if (stride == kSeekStride) {
				const uint64_t cnt = ((uint64_t)lb.n - 1u) / stride;
				const uint64_t rawBytes = cnt * (28ull + (uint64_t)lb.laneCount * 4ull);
				if (rawBytes <= kMaxLaneSeekRawBytes && rawBytes > sh.laneSeekBytes)
					sh.laneSeekBytes = (size_t)rawBytes;
			}
		}
		for (uint32_t i = 0; i < lb.laneCount; ++i)
			scanBlockCursorShape(lb.lanes[i].block, lb.lanes[i].blockBytes, sh, depth + 1);
		return;
	}
	if (magic == kPartBlockMagic) {
		PartBlockView pb;
		if (!pb.parse(p, len)) return;
		scanBlockCursorShape(pb.part1P, pb.part1Bytes, sh, depth + 1);
		scanBlockCursorShape(pb.part2P, pb.part2Bytes, sh, depth + 1);
		return;
	}
	BlockView v;
	if (v.parse(p, len)) scanFlatCursorShape(v, sh);
}

// ---------------------------------------------------------------------------
// ShardedNoteStore — one-second shards, cold FVC6 shard blobs, warm decoded
// units for edits, per-note judgement bits, streaming time cursor.
// ---------------------------------------------------------------------------
class ShardedNoteStore {
public:
	static constexpr size_t SEGMENT_MIN_SHARDS = 2;
	static constexpr size_t SEGMENT_MAX_SHARDS = 32;
	static constexpr uint32_t SEGMENT_NOTE_BUDGET = 4096;

	struct Unit {
		int64_t sec = 0;
		bool open = false;
		bool dirty = false;
		bool hasRaw = false;
		uint64_t rawOffset = 0;
		uint32_t rawBytes = 0;
		uint64_t noteCount = 0;
		double firstPos = 0.0;
		double lastPos = 0.0;
		int64_t baseId = 0;
		std::vector<ChartNote> notes;
		std::vector<ShardBlockRef> blocks;
		bool blocksParsed = false;
		bool bitsInit = false;
		FlagBits judge;
		FlagBits hit;
	};

	std::vector<Unit> units;
	std::vector<uint8_t> fileBytes; // compressed FVC6 file bytes kept in RAM
	const uint8_t* rawData = nullptr;
	size_t rawSize = 0;
	uint64_t fileGen = 1;
	uint64_t storeToken = 0;
	static uint64_t nextStoreToken() {
		static std::atomic<uint64_t> counter{ 1 };
		return counter.fetch_add(1, std::memory_order_relaxed);
	}
	int64_t totalNotes = 0;
	mutable size_t lastUnit = 0;
	bool editorBudget = false;
	std::vector<size_t> lru;

	struct TimeCursor {
		enum Source { SrcNone, SrcOpen, SrcBlock };
		Source src = SrcNone;
		bool active = false;
		bool prepared = false;
		double from = 0.0, to = 0.0, skipGap = 0.0;
		size_t unitIndex = 0;
		size_t blockIndex = 0;
		size_t openIndex = 0;
		int64_t blockBaseId = 0;
		int64_t pendingId = -1;
		double pendingPos = 0.0;
		double lastPos = 0.0;
		bool haveLast = false;
		ChartNote out{};
		int64_t outId = -1;
		BlockPullCursor cur;

		void reset() {
			src = SrcNone; active = false; prepared = false;
			from = to = skipGap = 0.0;
			unitIndex = blockIndex = openIndex = 0;
			blockBaseId = 0; pendingId = -1; pendingPos = 0.0;
			lastPos = 0.0; haveLast = false;
			out = ChartNote(); outId = -1;
			cur.kind = BlockPullCursor::None;
			cur.bad = false;
		}
	};
	TimeCursor tc;

	static inline int64_t secondOf(double pos) {
		const double f = std::floor(pos);
		if (!(f == f)) return 0; // NaN guard
		if (f < -9000000000000000.0) return -9000000000000000LL;
		if (f > 9000000000000000.0) return 9000000000000000LL;
		return (int64_t)f;
	}

	static const std::vector<ChartNote>* cmpNone() { return nullptr; }
	static inline bool posLess(const ChartNote& n, double v) { return n.pos < v; }

	// ---- unit directory helpers ----
	void rebuildTotals() {
		int64_t base = 0;
		for (auto& u : units) {
			if (u.open) {
				u.noteCount = u.notes.size();
				if (!u.notes.empty()) {
					u.firstPos = u.notes.front().pos;
					u.lastPos = u.notes.back().pos;
				}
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
		if (u.open) return u.notes.empty() ? u.firstPos : u.notes.front().pos;
		return u.firstPos;
	}
	double unitLastPos(size_t ui) const {
		const Unit& u = units[ui];
		if (u.open) return u.notes.empty() ? u.lastPos : u.notes.back().pos;
		return u.lastPos;
	}

	bool parseBlocks(Unit& u) {
		if (u.blocksParsed) return true;
		if (!u.hasRaw || !rawData || u.rawOffset + u.rawBytes > rawSize) return false;
		if (!parseShardBlocks(rawData + u.rawOffset, u.rawBytes, u.blocks,
			&u.firstPos, &u.lastPos, nullptr, nullptr, nullptr, nullptr)) return false;
		u.blocksParsed = true;
		return true;
	}

	const uint8_t* rawShardData(const Unit& u) const {
		if (!u.hasRaw || !rawData || u.rawOffset + u.rawBytes > rawSize) return nullptr;
		return rawData + u.rawOffset;
	}

	// ---- LRU closing of clean units (drops decoded notes and judgement bits) ----
	void touchLru(size_t ui) {
		for (size_t k = 0; k < lru.size(); ++k) {
			if (lru[k] == ui) { lru.erase(lru.begin() + (long)k); break; }
		}
		lru.push_back(ui);
	}

	size_t openNoteCount() const {
		size_t c = 0;
		for (const auto& u : units) {
			if (u.open) c += (size_t)u.noteCount;
			// Sparse judgement pages are charged by allocated pages, not by the
			// full shard note count.
			if (u.bitsInit) c += (u.judge.pageCount() + u.hit.pageCount()) * 24u;
		}
		return c;
	}

	void closeCleanUnit(size_t ui) {
		Unit& u = units[ui];
		if (u.dirty) return;
		if (u.open) {
			if (!u.hasRaw) return; // edited/decoded units without a shard blob stay open
			u.notes.clear();
			u.notes.shrink_to_fit();
			u.open = false;
		}
		if (u.bitsInit) {
			u.bitsInit = false;
			u.judge = FlagBits();
			u.hit = FlagBits();
		}
	}

	void evictIfNeeded(size_t keepUi) {
		const size_t budget = editorBudget ? (4u * 1024u * 1024u) : (2u * 1024u * 1024u);
		if (openNoteCount() <= budget) return;
		for (size_t k = 0; k < lru.size() && openNoteCount() > budget; ) {
			const size_t ui = lru[k];
			if (ui == keepUi || ui >= units.size()) { ++k; continue; }
			closeCleanUnit(ui);
			lru.erase(lru.begin() + (long)k);
		}
	}

	bool ensureOpen(size_t ui) {
		if (ui >= units.size()) return false;
		if (units[ui].open) { touchLru(ui); return true; }
		Unit& u = units[ui];
		if (!u.hasRaw) return false;
		const uint8_t* p = rawShardData(u);
		if (!p) return false;
		std::vector<ChartNote> notes;
		if (!decodeShard(p, u.rawBytes, notes)) return false;
		u.notes = std::move(notes);
		u.open = true;
		u.noteCount = u.notes.size();
		if (!u.notes.empty()) {
			u.firstPos = u.notes.front().pos;
			u.lastPos = u.notes.back().pos;
		}
		touchLru(ui);
		evictIfNeeded(ui);
		return true;
	}

	void closeAll() {
		for (size_t ui = 0; ui < units.size(); ++ui) closeCleanUnit(ui);
		lru.clear();
	}

	bool ensureBits(Unit& u) {
		if (!u.bitsInit) {
			u.judge.reset(u.noteCount);
			u.hit.reset(u.noteCount);
			u.bitsInit = true;
		}
		return true;
	}

	// ---- construction / loading ----
	ShardedNoteStore() : storeToken(nextStoreToken()) {}
	~ShardedNoteStore() = default;
	ShardedNoteStore(const ShardedNoteStore&) = delete;
	ShardedNoteStore& operator=(const ShardedNoteStore&) = delete;

	void setEditorBudget(bool on) { editorBudget = on; }
	int64_t size() const { return totalNotes; }
	bool empty() const { return totalNotes == 0; }
	size_t shardCount() const { return units.size(); }

	void clear() {
		units.clear();
		fileBytes.clear();
		rawData = nullptr;
		rawSize = 0;
		totalNotes = 0;
		lru.clear();
		lastUnit = 0;
		++fileGen;
		tc.reset();
		pointReadWorkspace().invalidate();
	}

	bool finishAdopt() {
		++fileGen;
		uint32_t sc = 0;
		uint64_t tn = 0;
		if (!rawData || !parseFile(rawData, rawSize, sc, tn)) {
			clear();
			return false;
		}
		units.reserve(sc);
		for (uint32_t s = 0; s < sc; ++s) {
			DirEntry d;
			dirEntryAt(rawData, s, d);
			Unit u;
			u.sec = d.sec;
			u.noteCount = d.noteCount;
			u.firstPos = d.firstPos;
			u.lastPos = d.lastPos;
			u.hasRaw = true;
			u.rawOffset = d.payloadOffset;
			u.rawBytes = d.payloadBytes;
			units.push_back(std::move(u));
		}
		rebuildTotals();
		if (totalNotes != (int64_t)tn) { clear(); return false; }
		try {
			CursorReserveShape shape;
			for (auto& u : units) u.blocks.reserve(16);
			for (uint32_t s = 0; s < sc; ++s) {
				Unit& u = units[s];
				if (!u.hasRaw || u.rawOffset > rawSize || u.rawBytes > rawSize - u.rawOffset) continue;
				const uint8_t* sp = rawData + u.rawOffset;
				if (!parseShardBlocks(sp, u.rawBytes, u.blocks, nullptr, nullptr, nullptr,
						nullptr, nullptr, nullptr)) { u.blocks.clear(); continue; }
				u.blocksParsed = true;
				for (const ShardBlockRef& br : u.blocks)
					scanBlockCursorShape(sp + br.offset, br.bytes, shape, 0);
			}
			zstdWarmDecodeCtx();
			tc.cur.reserveWorkspace(shape);
			pointReadWorkspace().reserveWorkspace(shape);
		} catch (...) {
		}
		return true;
	}

	bool adoptFvc6(std::vector<uint8_t>&& bytes) {
		clear();
		fileBytes = std::move(bytes);
		rawData = fileBytes.data();
		rawSize = fileBytes.size();
		return finishAdopt();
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
			u.open = true;
			u.dirty = false;
			u.hasRaw = false;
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

	// Legacy alias used by the old loader paths/tests.
	bool adoptCold(std::vector<uint8_t>&& bytes, Fvc5Parsed&, std::vector<struct Segment>&&);

	// ---- reads ----
	bool getNoteFields(int64_t id, double& pos, double& dur, uint64_t& kind) {
		pos = 0.0; dur = 0.0; kind = 0;
		if (id < 0 || id >= totalNotes) return false;
		const size_t ui = unitById(id);
		if (ui >= units.size()) return false;
		Unit& u = units[ui];
		const uint64_t local = (uint64_t)(id - u.baseId);
		if (u.open) {
			if (local >= u.notes.size()) return false;
			const ChartNote& n = u.notes[(size_t)local];
			pos = n.pos; dur = n.dur; kind = chart_kindOf(n);
			return true;
		}
		if (!parseBlocks(u)) return false;
		size_t lo = 0, hi = u.blocks.size();
		while (lo < hi) {
			const size_t mid = lo + (hi - lo) / 2;
			if (u.blocks[mid].rankBase + u.blocks[mid].noteCount <= local) lo = mid + 1; else hi = mid;
		}
		if (lo >= u.blocks.size()) return false;
		const ShardBlockRef& br = u.blocks[lo];
		const uint8_t* p = rawShardData(u);
		if (!p) return false;
		const uint64_t inBlock = local - br.rankBase;
		ChartNote n;
		if (!pointReadWorkspace().readAt(p + br.offset, br.bytes, (uint32_t)inBlock, n,
				storeToken, fileGen)) return false;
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
		// First unit with lastPos >= target (unit last positions are ordered).
		size_t lo = 0, hi = units.size();
		while (lo < hi) {
			const size_t mid = lo + (hi - lo) / 2;
			if (unitLastPos(mid) < target) lo = mid + 1; else hi = mid;
		}
		for (size_t ui = lo; ui < units.size(); ++ui) {
			Unit& u = units[ui];
			const int64_t base = u.baseId;
			if (u.open) {
				const auto it = std::lower_bound(u.notes.begin(), u.notes.end(), target, posLess);
				const int64_t idx = (int64_t)(it - u.notes.begin());
				if (idx < (int64_t)u.notes.size()) return base + idx;
				continue;
			}
			if (!parseBlocks(u)) continue;
			size_t b = 0, bh = u.blocks.size();
			while (b < bh) {
				const size_t mid = b + (bh - b) / 2;
				if (u.blocks[mid].lastPos < target) b = mid + 1; else bh = mid;
			}
			if (b >= u.blocks.size()) continue;
			const ShardBlockRef& br = u.blocks[b];
			const uint8_t* p = rawShardData(u);
			if (!p) continue;
			uint32_t rank = 0; bool found = false;
			if (!blockRankAtOrAfterReuse(p + br.offset, br.bytes, target, false, rank, found,
					storeToken, fileGen)) continue;
			if (found) return base + (int64_t)br.rankBase + (int64_t)rank;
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
			for (int attempt = 0; attempt < 2; ++attempt) {
				if (attempt == 0 && u.open) {
					const auto it = std::upper_bound(u.notes.begin(), u.notes.end(), target, [](double v, const ChartNote& n) { return v < n.pos; });
					const int64_t idx = (int64_t)(it - u.notes.begin());
					if (idx < (int64_t)u.notes.size()) return base + idx;
					break;
				}
				if (attempt == 1 && !u.open) {
					if (!parseBlocks(u)) break;
					size_t b = 0, bh = u.blocks.size();
					while (b < bh) {
						const size_t mid = b + (bh - b) / 2;
						if (u.blocks[mid].lastPos <= target) b = mid + 1; else bh = mid;
					}
					if (b >= u.blocks.size()) break;
					const ShardBlockRef& br = u.blocks[b];
					const uint8_t* p = rawShardData(u);
					if (!p) break;
					uint32_t rank = 0; bool found = false;
					if (!blockRankAtOrAfterReuse(p + br.offset, br.bytes, target, true, rank, found,
							storeToken, fileGen)) break;
					if (found) return base + (int64_t)br.rankBase + (int64_t)rank;
					break;
				}
			}
		}
		return totalNotes;
	}

	// ---- editing ----
	size_t routeOf(double pos) const { return findUnitBySec(secondOf(pos)); }

	size_t shardLowerBound(size_t ui, double pos) {
		if (ui >= units.size()) return 0;
		if (!ensureOpen(ui)) return 0;
		units[ui]; // (ui revalidation)
		const auto it = std::lower_bound(units[ui].notes.begin(), units[ui].notes.end(), pos, posLess);
		return (size_t)(it - units[ui].notes.begin());
	}

	int64_t shardBaseId(size_t ui) const { return ui < units.size() ? units[ui].baseId : totalNotes; }

	size_t createUnit(int64_t sec) {
		Unit u;
		u.sec = sec;
		u.open = true;
		u.dirty = true;
		u.hasRaw = false;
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
		if (!ensureOpen(ui)) return -1;
		Unit& u = units[ui];
		const auto it = std::upper_bound(u.notes.begin(), u.notes.end(), cn.pos, [](double v, const ChartNote& n) { return v < n.pos; });
		const size_t slot = (size_t)(it - u.notes.begin());
		u.notes.insert(it, cn);
		if (u.bitsInit) { u.judge.insertBlock(slot, 1); u.hit.insertBlock(slot, 1); }
		u.dirty = true;
		u.noteCount = u.notes.size();
		rebuildTotals();
		return units[ui].baseId + (int64_t)slot;
	}

	int64_t insertAtId(int64_t id, const ChartNote& cn) {
		if (id < 0) id = 0;
		if (id >= totalNotes) return add(cn);
		const size_t ui = unitById(id);
		if (ui >= units.size()) return add(cn);
		if (!ensureOpen(ui)) return add(cn);
		Unit& u = units[ui];
		size_t slot = (size_t)(id - u.baseId);
		if (slot > u.notes.size()) slot = u.notes.size();
		u.notes.insert(u.notes.begin() + (long)slot, cn);
		if (u.bitsInit) { u.judge.insertBlock(slot, 1); u.hit.insertBlock(slot, 1); }
		u.dirty = true;
		u.noteCount = u.notes.size();
		rebuildTotals();
		return units[ui].baseId + (int64_t)slot;
	}

	void insertPlanned(size_t ui, size_t slot, const ChartNote* cns, size_t m) {
		if (ui >= units.size() || m == 0) return;
		if (!ensureOpen(ui)) return;
		Unit& u = units[ui];
		if (slot > u.notes.size()) slot = u.notes.size();
		u.notes.insert(u.notes.begin() + (long)slot, cns, cns + m);
		if (u.bitsInit) { u.judge.insertBlock(slot, m); u.hit.insertBlock(slot, m); }
		u.dirty = true;
		u.noteCount = u.notes.size();
	}

	void rebuildAccounting(const std::vector<size_t>&) { rebuildTotals(); }

	void mirrorIndex(int64_t id, int32_t sum) {
		if (id < 0 || id >= totalNotes) return;
		const size_t ui = unitById(id);
		if (ui >= units.size() || !ensureOpen(ui)) return;
		Unit& u = units[ui];
		const size_t local = (size_t)(id - u.baseId);
		if (local >= u.notes.size()) return;
		ChartNote& n = u.notes[local];
		const int64_t v = (int64_t)sum - (int64_t)n.idx;
		n.idx = (uint32_t)v;
		u.dirty = true;
	}

	void shiftNote(int64_t id, int32_t dIndex, int32_t dLane, int32_t mania, int32_t strumlineCount) {
		if (id < 0 || id >= totalNotes) return;
		const size_t ui = unitById(id);
		if (ui >= units.size() || !ensureOpen(ui)) return;
		Unit& u = units[ui];
		const size_t local = (size_t)(id - u.baseId);
		if (local >= u.notes.size()) return;
		ChartNote& n = u.notes[local];
		if (mania > 0) {
			int64_t idx = ((int64_t)n.idx + dIndex) % mania;
			if (idx < 0) idx += mania;
			n.idx = (uint32_t)idx;
		}
		if (strumlineCount > 0) {
			int64_t lane = ((int64_t)chart_laneOf(n) + dLane) % strumlineCount;
			if (lane < 0) lane += strumlineCount;
			n.kindLo = ((chart_typeOf(n) & 0xFFFFFFu) << 8) | ((uint32_t)lane & 0xFFu);
		}
		u.dirty = true;
	}

	void remove(int64_t id) {
		if (id < 0 || id >= totalNotes) return;
		const size_t ui = unitById(id);
		if (ui >= units.size() || !ensureOpen(ui)) return;
		{
			Unit& u = units[ui];
			const size_t local = (size_t)(id - u.baseId);
			if (local >= u.notes.size()) return;
			u.notes.erase(u.notes.begin() + (long)local);
			if (u.bitsInit) { u.judge.eraseBlock(local, 1); u.hit.eraseBlock(local, 1); }
			u.dirty = true;
			u.noteCount = u.notes.size();
			u.firstPos = u.notes.empty() ? u.firstPos : u.notes.front().pos;
			u.lastPos = u.notes.empty() ? u.lastPos : u.notes.back().pos;
		}
		if (units[ui].notes.empty())
			units.erase(units.begin() + (long)ui);
		rebuildTotals();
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
		touchLru(ui);
		evictIfNeeded(ui);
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
		touchLru(ui);
		evictIfNeeded(ui);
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
	bool snapshotTo(std::vector<uint8_t>& out) {
		out.clear();
		struct OutShard {
			int64_t sec = 0;
			uint64_t count = 0;
			double firstPos = 0.0, lastPos = 0.0;
			std::vector<uint8_t> bytes;
		};
		struct SnapJob { size_t ui = 0; size_t b = 0; const ChartNote* notes = nullptr; size_t count = 0; };
		std::vector<OutShard> rawShards(units.size());
		std::vector<std::vector<EncodeBlockRange>> plans(units.size());
		std::vector<std::vector<std::vector<uint8_t>>> blockData(units.size());
		std::vector<uint8_t> mode(units.size(), 0); // 1 raw copy, 2 parallel encode
		std::vector<SnapJob> jobs;
		for (size_t ui = 0; ui < units.size(); ++ui) {
			Unit& u = units[ui];
			OutShard& s = rawShards[ui];
			s.sec = u.sec;
			const bool useRaw = !u.dirty && u.hasRaw && rawShardData(u) != nullptr;
			if (useRaw) {
				const uint8_t* p = rawShardData(u);
				s.count = u.noteCount;
				s.firstPos = u.firstPos;
				s.lastPos = u.lastPos;
				s.bytes.assign(p, p + u.rawBytes);
				mode[ui] = 1;
				continue;
			}
			if (!u.open && !ensureOpen(ui)) return false;
			Unit& uo = units[ui];
			if (uo.notes.empty()) continue;
			s.count = uo.notes.size();
			s.firstPos = uo.notes.front().pos;
			s.lastPos = uo.notes.back().pos;
			plans[ui] = planShardBlocks(uo.notes.data(), uo.notes.size());
			blockData[ui].resize(plans[ui].size());
			mode[ui] = 2;
			for (size_t b = 0; b < plans[ui].size(); ++b)
				jobs.push_back({ ui, b, uo.notes.data(), uo.notes.size() });
		}
		if (!jobs.empty()) {
			const int T = fvc6_all_threads();
			const int outer = (int)std::min<size_t>((size_t)T, jobs.size());
			const int inner = std::max(1, T / outer);
			fvc6_parallel_for(jobs.size(), outer, [&](size_t j) {
				const SnapJob job = jobs[j];
				const EncodeBlockRange& rg = plans[job.ui][job.b];
				blockData[job.ui][job.b] = encodeBlock(job.notes + rg.begin, rg.count, inner);
			});
		}
		std::vector<OutShard> shards;
		shards.reserve(units.size());
		uint64_t total = 0;
		for (size_t ui = 0; ui < units.size(); ++ui) {
			if (mode[ui] == 2) {
				Unit& uo = units[ui];
				rawShards[ui].bytes = assembleShardPayload(uo.notes.data(), uo.notes.size(),
					plans[ui], blockData[ui]);
			}
			if (mode[ui] == 0 || rawShards[ui].count == 0 || rawShards[ui].bytes.empty()) continue;
			total += rawShards[ui].count;
			shards.push_back(std::move(rawShards[ui]));
		}
		ByteWriter w;
		w.put32((uint32_t)'F' | ((uint32_t)'V' << 8) | ((uint32_t)'C' << 16) | ((uint32_t)'6' << 24));
		w.put16(2);
		w.put16((uint16_t)kFileHeaderBytes);
		w.put32(0);
		w.put32((uint32_t)shards.size());
		w.put64(total);
		w.put64(kFileHeaderBytes);
		const uint64_t dataOffset = kFileHeaderBytes + (uint64_t)shards.size() * kFileDirEntryBytes;
		w.put64(dataOffset);
		uint64_t totalBytes = dataOffset;
		for (const auto& s : shards) totalBytes += s.bytes.size();
		w.put64(totalBytes);
		w.put32(kMaxBlockNotes);
		w.put32(0);
		w.put64(0);
		uint64_t off = dataOffset;
		for (const auto& s : shards) {
			w.put64((uint64_t)s.sec);
			w.put64(s.count);
			w.put64(off);
			w.putF64(s.firstPos);
			w.putF64(s.lastPos);
			w.put32((uint32_t)s.bytes.size());
			w.put32(0);
			off += s.bytes.size();
		}
		for (const auto& s : shards) w.putBytes(s.bytes.data(), s.bytes.size());
		out.swap(w.b);
		return true;
	}

	bool writeTo(const char* path) {
		std::vector<uint8_t> bytes;
		if (!snapshotTo(bytes)) return false;
		std::ofstream f(path, std::ios::binary | std::ios::trunc);
		if (!f) return false;
		f.write(reinterpret_cast<const char*>(bytes.data()), (std::streamsize)bytes.size());
		return f.good();
	}

	// Decode only the notes in [fromSec, toSec) into an external scratch
	// vector. Cold shards stay compressed in the in-RAM file bytes;
	// their blocks are scanned partially with a shared skip-gap window.
	// `ids` (optional) receives the global note ids matching `scratch`.
	bool readTimeWindow(double fromSec, double toSec, double skipGapSec,
			std::vector<ChartNote>& scratch, std::vector<int64_t>* ids = nullptr) {
		scratch.clear();
		if (ids) ids->clear();
		if (!(toSec > fromSec)) return true;
		WindowFilter wf(fromSec, toSec, skipGapSec);
		for (size_t ui = 0; ui < units.size(); ++ui) {
			if (wf.stopped) break;
			Unit& u = units[ui];
			if (unitLastPos(ui) < fromSec) continue;
			if (unitFirstPos(ui) >= toSec) { wf.stopped = true; break; }
			if (u.open) {
				for (size_t k = 0; k < u.notes.size(); ++k) {
					const WindowFilter::Result res = wf.feed(u.notes[k].pos);
					if (res == WindowFilter::Stop) break;
					if (res != WindowFilter::Accept) continue;
					if (!appendScratchNote(scratch, u.notes[k])) return false;
					if (ids && !appendScratchId(*ids, u.baseId + (int64_t)k)) return false;
				}
				continue;
			}
			if (!u.hasRaw || !parseBlocks(u)) return false;
			const uint8_t* p = rawShardData(u);
			if (!p) return false;
			if (!appendShardWindow(p, u.rawBytes, wf, scratch, ids, u.baseId)) return false;
		}
		return true;
	}

	// ---- streaming time cursor (for the Haxe spawner) ----
	bool timeOpenNextSource() {
		tc.src = TimeCursor::SrcNone;
		while (tc.unitIndex < units.size()) {
			Unit& u = units[tc.unitIndex];
			if (unitLastPos(tc.unitIndex) < tc.from) { ++tc.unitIndex; continue; }
			if (unitFirstPos(tc.unitIndex) >= tc.to) return false;
			if (u.open) {
				const auto it = std::lower_bound(u.notes.begin(), u.notes.end(), tc.from, posLess);
				tc.openIndex = (size_t)(it - u.notes.begin());
				if (tc.openIndex < u.notes.size()) {
					tc.src = TimeCursor::SrcOpen;
					return true;
				}
				++tc.unitIndex;
				continue;
			}
			if (!u.hasRaw || !parseBlocks(u)) return false;
			const uint8_t* p = rawShardData(u);
			if (!p) return false;
			while (tc.blockIndex < u.blocks.size()) {
				const ShardBlockRef& br = u.blocks[tc.blockIndex++];
				if (br.lastPos < tc.from) continue;
				if (br.firstPos >= tc.to) return false;
				if (!tc.cur.initFromPos(p + br.offset, br.bytes, tc.from, true)) return false;
				tc.blockBaseId = u.baseId + (int64_t)br.rankBase;
				uint32_t skipped = 0;
				if (!tc.cur.skipBelow(tc.from, skipped)) return false;
				if (!tc.cur.ensureCandidate()) {
					if (tc.cur.hasError()) return false;
					continue;
				}
				tc.src = TimeCursor::SrcBlock;
				return true;
			}
			++tc.unitIndex;
			tc.blockIndex = 0;
		}
		return false;
	}

	bool timePrepareNextAccepted() {
		for (;;) {
			if (tc.src == TimeCursor::SrcNone) {
				if (!timeOpenNextSource()) return false;
			}
			double pos = 0.0;
			int64_t id = -1;
			if (tc.src == TimeCursor::SrcOpen) {
				const Unit& u = units[tc.unitIndex];
				if (tc.openIndex >= u.notes.size()) {
					++tc.unitIndex;
					tc.src = TimeCursor::SrcNone;
					continue;
				}
				pos = u.notes[tc.openIndex].pos;
				id = u.baseId + (int64_t)tc.openIndex;
			} else if (tc.src == TimeCursor::SrcBlock) {
				if (!tc.cur.peekPos(pos)) {
					if (tc.cur.hasError()) return false;
					tc.src = TimeCursor::SrcNone;
					continue;
				}
				id = tc.blockBaseId + (int64_t)tc.cur.currentLocalRank();
			} else {
				return false;
			}
			if (!(pos >= tc.from)) {
				if (tc.src == TimeCursor::SrcOpen) { ++tc.openIndex; continue; }
				uint32_t sk = 0;
				if (!tc.cur.skipBelow(tc.from, sk)) return false;
				continue;
			}
			if (pos >= tc.to) {
				tc.src = TimeCursor::SrcNone;
				tc.unitIndex = units.size();
				tc.blockIndex = 0;
				return false;
			}
			if (tc.haveLast && pos > tc.lastPos && tc.skipGap > 0.0
					&& pos - tc.lastPos < tc.skipGap) {
				const double target = tc.lastPos + tc.skipGap;
				if (tc.src == TimeCursor::SrcOpen) {
					const Unit& u = units[tc.unitIndex];
					auto it = std::lower_bound(u.notes.begin() + (long)tc.openIndex,
						u.notes.end(), target, posLess);
					tc.openIndex = (size_t)(it - u.notes.begin());
				} else {
					uint32_t sk = 0;
					if (!tc.cur.skipBelow(target, sk)) return false;
				}
				continue;
			}
			tc.pendingId = id;
			tc.pendingPos = pos;
			tc.prepared = true;
			return true;
		}
	}

	int64_t timePrepare(double fromSec, double toSec, double skipGapSec) {
		tc.reset();
		if (units.empty() || !(toSec > fromSec)) return 0;
		tc.from = fromSec;
		tc.to = toSec;
		tc.skipGap = skipGapSec > 0.0 ? skipGapSec : 0.0;
		tc.active = true;
		tc.prepared = false;
		if (!timePrepareNextAccepted()) {
			tc.active = false;
			return 0;
		}
		return 1;
	}

	bool timeNext() {
		if (!tc.active || !tc.prepared) {
			tc.active = false;
			tc.prepared = false;
			return false;
		}
		ChartNote out;
		if (tc.src == TimeCursor::SrcOpen) {
			const Unit& u = units[tc.unitIndex];
			if (tc.openIndex >= u.notes.size()) {
				tc.active = false; tc.prepared = false;
				return false;
			}
			out = u.notes[tc.openIndex];
		} else if (tc.src == TimeCursor::SrcBlock) {
			if (!tc.cur.fillCurrent(out)) {
				tc.active = false; tc.prepared = false;
				return false;
			}
		} else {
			tc.active = false; tc.prepared = false;
			return false;
		}
		tc.out = out;
		tc.outId = tc.pendingId;
		const double emittedPos = out.pos;
		if (tc.src == TimeCursor::SrcOpen) {
			++tc.openIndex;
		} else {
			if (!tc.cur.advanceCurrent()) {
				tc.active = false; tc.prepared = false;
				return false;
			}
		}
		tc.haveLast = true;
		tc.lastPos = emittedPos;
		tc.prepared = false;
		tc.prepared = timePrepareNextAccepted();
		if (!tc.prepared) tc.active = false;
		return true;
	}

	double timePos() const { return tc.out.pos; }
	double timeDur() const { return tc.out.dur; }
	uint64_t timeKind() const { return chart_kindOf(tc.out); }
	int64_t timeId() const { return tc.outId; }

	// ---- test helpers ----
	size_t debugUnitCount() const { return units.size(); }
	size_t debugOpenUnitCount() const {
		size_t c = 0;
		for (const auto& u : units) if (u.open) ++c;
		return c;
	}
	bool debugUnitIsOpen(size_t ui) const { return ui < units.size() && units[ui].open; }
	bool debugUnitHasRaw(size_t ui) const { return ui < units.size() && units[ui].hasRaw; }
	uint64_t debugRawShardBytes(size_t ui) const { return ui < units.size() && units[ui].hasRaw ? units[ui].rawBytes : 0; }
	int debugUnitNotes(size_t ui) const { return ui < units.size() ? (int)units[ui].noteCount : 0; }
	int64_t debugUnitSec(size_t ui) const { return ui < units.size() ? units[ui].sec : 0; }
	size_t debugTimeScratchSize() const { return 0; }
	size_t debugTimeScratchCapacity() const { return 0; }
	size_t debugFileBytesSize() const { return fileBytes.size(); }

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

// Old loader compatibility (unused by the FVC6 paths).
struct Segment {
	uint64_t startKey = 0;
	uint64_t noteCount = 0;
	std::vector<uint8_t> image;
	bool imageIsFvc5 = false;
	uint32_t segIndex = 0;
};
inline bool ShardedNoteStore::adoptCold(std::vector<uint8_t>&&, Fvc5Parsed&, std::vector<struct Segment>&&) {
	return false;
}

} // namespace fvc6

using ShardedNoteStore = fvc6::ShardedNoteStore;

static bool ends_with_fvc(const std::string& str) {
	static const std::string suffix = ".fvc";
	if (suffix.size() > str.size()) return false;
	return str.compare(str.size() - suffix.size(), suffix.size(), suffix) == 0;
}

// === v3.8.3: THE DEFERRED SAVER ==========================================
// Saves never run on the game thread: save() snapshots the store to a
// complete FVC5 byte image under the store lock (the only part that reads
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
	static bool writeRawAtomic(const std::string& path, const uint8_t* data, size_t size) {
		const std::string tmp = path + ".tmp";
		bool ok = false;
		{
			std::ofstream fout(tmp, std::ios::binary | std::ios::trunc);
			if (fout) {
				if (size != 0) fout.write(reinterpret_cast<const char*>(data), (std::streamsize)size);
				ok = fout.good();
				fout.close();
			}
		}
		if (ok) {
#ifdef _WIN32
			ok = MoveFileExA(tmp.c_str(), path.c_str(),
				MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
			ok = std::rename(tmp.c_str(), path.c_str()) == 0;
#endif
		}
		if (!ok) std::remove(tmp.c_str());
		return ok;
	}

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
		const bool ok = writeRawAtomic(j.path, j.bytes.data(), j.bytes.size());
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
	// lanes, and the FVC5 codec preserves them losslessly.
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

		// FVC6 output: per-second shards, varint tick-delta positions and
		// NaN-tagged 4-element SOA field commands.
		{
			const std::vector<uint8_t> file = fvc6::encodeFile(collected);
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
		if (fileSize < 4 || (uint64_t)fileSize > (uint64_t)((size_t)-1)) return false;
		in.seekg(0, std::ios::beg);
		std::vector<uint8_t> bytes((size_t)fileSize);
		in.read(reinterpret_cast<char*>(bytes.data()), fileSize);
		if (in.gcount() != fileSize) return false;
		in.close();

		// FVC6 (current format): keep the compressed file bytes in RAM and
		// decode blocks directly from them.
		if (std::memcmp(bytes.data(), "FVC6", 4) == 0) {
			std::unique_lock<std::shared_mutex> lk(dataMutex);
			return store.adoptFvc6(std::move(bytes));
		}

		// Legacy FVC5 files: decode to memory and adopt as FVC6 in-RAM units
		// (the next save writes the current format).
		if (std::memcmp(bytes.data(), "FVC5", 4) == 0) {
			Fvc5Parsed P;
			if (!fvc5_parse(bytes.data(), bytes.size(), P)) return false;
			std::vector<ChartNote> notes;
			if (!fvc5_decodeAll(bytes.data(), bytes.size(), notes)) return false;
			CHART_E = P.hdr.scaleExp;
			CHART_GRID_G = P.gridG;
			CHART_GRID_R = P.gridR;
			std::unique_lock<std::shared_mutex> lk(dataMutex);
			return store.adoptDecoded(std::move(notes));
		}
		return false;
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
						if (std::memcmp(magic, "FVC5", 4) == 0) fvcIsCurrent = true;
						else if (std::memcmp(magic, "FVC6", 4) == 0) {
							unsigned char ver[2] = { 0, 0 };
							if (fvcHead.read(reinterpret_cast<char*>(ver), 2) && fvcHead.gcount() == 2)
								fvcIsCurrent = (ver[0] == (unsigned char)(fvc6::kFileVersion & 0xFF)
									&& ver[1] == (unsigned char)((fvc6::kFileVersion >> 8) & 0xFF));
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
		if (indexLo < 0) indexLo = 0;
		if (indexHi < indexLo) { const int32_t t = indexLo; indexLo = indexHi; indexHi = t; }
		if (indexHi < 0) indexHi = 0;  // full 32-bit column field (no cap)
		std::vector<StagedRange> ranges;
		ranges.swap(stagedMirrorRanges);
		std::unique_lock<std::shared_mutex> lk(dataMutex);   // writer: exclusive
		int64_t flipped = 0;
		const int32_t sum = indexLo + indexHi;
		for (const StagedRange& sr : ranges) {
			int64_t lo = sr.lo < 0 ? 0 : sr.lo;
			int64_t hi = sr.hi;
			if (hi >= store.size()) hi = (int64_t)store.size() - 1;
			for (int64_t id = lo; id <= hi; ++id) {
				if (id >= (int64_t)store.size() || id < 0) continue;
				store.mirrorIndex(id, sum);
				++flipped;
			}
		}
		if (flipped > 0) dirty = true;
		return (int64_t)flipped;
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
		for (const StagedRange& sr : ranges) {
			int64_t lo = sr.lo < 0 ? 0 : sr.lo;
			int64_t hi = sr.hi;
			if (hi >= store.size()) hi = (int64_t)store.size() - 1;
			for (int64_t id = lo; id <= hi; ++id) {
				if (id >= (int64_t)store.size() || id < 0) continue;
				store.shiftNote(id, dIndex, dLane, mania, strumlineCount);
				++shifted;
			}
		}
		if (shifted > 0) dirty = true;
		return (int64_t)shifted;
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
}