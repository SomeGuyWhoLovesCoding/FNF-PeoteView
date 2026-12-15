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

#ifndef CHART_FILE_NO_TRANSPILER
#include "./include/rapidjson/document.h"
#include "./include/rapidjson/istreamwrapper.h"
#include "./include/rapidjson/ostreamwrapper.h"
#include "./include/rapidjson/prettywriter.h"
#include "./include/rapidjson/error/en.h"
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

// ---- radix sort on the router key (ascending chart_keyOf; double pos —
// monotone in the key, so this is the old tick radix sort rebased) ----
static void radix_sort_notes_inplace(ChartNote* notes, size_t n) {
	if (n <= 1) return;
	uint64_t maxVal = 0, prev = 0;
	bool sorted = true;
	for (size_t i = 0; i < n; ++i) {
		const uint64_t pos = chart_keyOf(notes[i]);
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
		for (size_t i = 0; i < n; ++i) counts[(chart_keyOf(src[i]) >> shift) & 0xFF]++;
		for (int j = 1; j < 256; ++j) counts[j] += counts[j - 1];
		for (int64_t j = (int64_t)n - 1; j >= 0; --j) {
			const uint8_t idx = (uint8_t)((chart_keyOf(src[j]) >> shift) & 0xFF);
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
// v6: NO training pass (stateBytes=0, cold adaptive models per segment
// — the v5 train pass cost 57% of encode time and ~22 B/note of save-RAM
// for +2.7% size), NO FNV hash trailer / running fold (another 30% of
// encode and 25% of decode for 0.15% of file bytes).
// v7: SHARDS ARE THE SEGMENTS. The directory carries each shard's
// startNote (the chart-note index of its first note) so id routing needs
// no decode; shards are packed adaptively (note budget / span cap / gap)
// instead of grouping 2.5s shards into up-to-32-shard segments — the
// editor's LRU now re-decodes ~4K notes on churn, not ~240K.
// v8: STRUCTURE-OF-ARRAYS. NoteColumns keeps pos/dur/idx/type/lane as
// SEPARATE arrays with a const mask; the RAM mirror is CU16 — columnar
// and const-folded (8 B/note when kind+dur are const, 16 B/note when
// only dur varies, ~17 for typical charts vs CU24's flat 24). Shard
// sizing is TIME-BASED and adaptive: target span = budget / local
// density clamped to [0.0625 s, 0.5 s]; the note budget stays a hard
// cap; a >0.5 s gap splits. The compressed stream already coded the
// field families through separate models — v8 makes the WHOLE chain
// (mirror, exchange, leaves, save pipeline) columnar end to end. Per-segment images encode/decode on a 2/4-thread pool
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
	uint16_t ver;           // 5 = 64-bit count, 6 = +no train/hash,
	                        // 7 = +dir startNote (shard=segment)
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
    fvc5_putu(o, ((uint64_t)v << 1) ^ (uint64_t)(v >> 63));   // UB-free zigzag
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
        const int exactNeed = 53 - e;   // mantissa + implicit bit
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
	const uint64_t zz = ((uint64_t)dg << 1) ^ (uint64_t)(dg >> 63);   // UB-free zigzag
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
		return segConstMask(notes.data(), notes.size(), cIdx, cType, cLane, cDur);
	}
	// array/len form (streaming encoder passes a raw segment buffer)
	static uint8_t segConstMask(const ChartNote* notes, size_t n,
		uint32_t& cIdx, uint32_t& cType, uint32_t& cLane, double& cDur) {
		if (n == 0) return 0;
		uint8_t mask = 0x0F;
		const ChartNote& f = notes[0];
		cIdx = f.idx; cType = chart_typeOf(f); cLane = chart_laneOf(f); cDur = f.dur;
		const uint64_t fDur = fvc5_dbits(f.dur);
		for (size_t i = 1; i < n && mask; ++i) {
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
		// 2/3) v6: NO train pass, NO hash trailer. Every segment encodes from
		// COLD adaptive models (they adapt DURING the segment — a 240K-note
		// segment trains itself as it goes) and carries no integrity trailer
		// (decode verifies by exact consumption: every AC bit must be consumed
		// and the note count must match the directory).
		std::vector<std::vector<uint8_t>> images(segs.size());
		const int T = chart_threads();
		fvc5_parallel_for(segs.size(), T, [&](size_t si) {
			Fvc5RowCoder c;
			c.beginEncode(kinds, durDict);   // cold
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
		});
		// 4) assemble — v6 state block is EMPTY (stateBytes = 0)
		std::vector<uint8_t> state;
		std::vector<uint8_t> dir;
		fvc5_putu(dir, (uint64_t)segs.size());
		{
			int64_t prevStart = 0;
			uint64_t total = 0;
			uint64_t startNote = 0;
			for (size_t si = 0; si < segs.size(); ++si) {
				const SegIn& s = segs[si];
				fvc5_puti(dir, s.startK - prevStart);
				prevStart = s.startK;
				fvc5_putu(dir, s.notes.size());
				fvc5_putu(dir, startNote);   // v7: shard's first chart-note index
				startNote += (uint64_t)s.notes.size();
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
		h.ver = 7;   // dir startNote, shard=segment   // 64-bit count + no train state + no hash trailer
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
		if (notes.empty()) return;
		encodeSegRows(c, notes.data(), notes.size(), scale, pos, gridG, gridR);
	}
	// pointer/len core (streaming encoder passes a raw segment buffer)
	static void encodeSegRows(Fvc5RowCoder& c, const ChartNote* notes, size_t n,
		double scale, int64_t& pos, uint64_t gridG, int64_t gridR) {
		if (n == 0) return;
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
			// encodeRow indexes notes[i..j) ABSOLUTELY: pass the base pointer
			fvc5_encodeRow(c, gap, (uint32_t)(j - i), notes, i, j, kid);
			i = j;
		}
	}

	// ---- v6 streaming encoder (JSON path): census passes run over SAX
	// events in the CALLER; this class encodes segment-by-segment with
	// only one segment's notes in RAM at a time. Models start cold per
	// segment (no train), images carry no trailer (no hash).
	struct StreamEncoder {
		std::vector<uint64_t> kinds;       // sorted distinct kind words
		std::unordered_map<uint64_t, uint32_t> kindId;
		std::vector<double> durDict;      // frequency-ordered (census pass)
		int scaleExp = 0;
		uint64_t gridG = 1;
		int64_t gridR = 0;
		// directory + compressed images accumulate here (~0.03 B/note).
		// Each segment's image is kept in its Entry (sorted at finish):
		// JSON notes can arrive in arbitrary FILE order, so window flushes
		// may produce out-of-order segments; the final sort restores the
		// directory's monotonic startK (the layout loadFromFvc expects).
		struct Entry { int64_t startK; uint64_t notes; uint32_t bytes;
			uint8_t constMask; uint32_t constIdx, constType, constLane; double constDur;
			std::vector<uint8_t> image; };
		std::vector<Entry> dir;
		uint64_t noteCount = 0;

		void init(std::vector<uint64_t>&& kinds_, std::vector<double>&& durDict_,
			int scaleExp_, uint64_t gridG_, int64_t gridR_) {
			kinds = std::move(kinds_);
			durDict = std::move(durDict_);
			scaleExp = scaleExp_;
			gridG = gridG_ ? gridG_ : 1;
			gridR = gridR_;
			kindId.clear();
			for (uint32_t i = 0; i < kinds.size(); ++i) kindId.emplace(kinds[i], i);
			dir.clear();
			noteCount = 0;
		}

		// notes must be ASCENDING and belong to this segment alone.
		bool encodeSegment(const ChartNote* notes, size_t n, int64_t startK) {
			if (n == 0) return true;
			const double scale = std::ldexp(1.0, scaleExp);
			Fvc5RowCoder c;
			c.beginEncode(kinds, durDict);   // cold models — adapt in-segment
			std::vector<uint8_t> img;
			img.reserve(64 + n / 8);
			c.rc.encInit(img);
			fvc5_puti(img, (startK - gridR) / (int64_t)gridG);
			int64_t pos = (startK - gridR) / (int64_t)gridG;
			encodeSegRows(c, notes, n, scale, pos, gridG, gridR);
			c.rc.encFlush();
			// directory constants (same rule as the store's leaves)
			uint32_t cIdx = 0, cType = 0, cLane = 0;
			double cDur = 0.0;
			const uint8_t cmask = Fvc5File::segConstMask(notes, n, cIdx, cType, cLane, cDur);
			Entry e;
			e.startK = startK; e.notes = (uint64_t)n; e.bytes = (uint32_t)img.size();
			e.constMask = cmask; e.constIdx = cIdx; e.constType = cType;
			e.constLane = cLane; e.constDur = cDur;
			e.image = std::move(img);
			dir.push_back(std::move(e));
			noteCount += (uint64_t)n;
			return true;
		}

		// finalize: sort segments by startK (JSON file order is arbitrary),
		// then header + kinds + dict + grid + (empty state) + dir + images
		std::vector<uint8_t> finish() {
			// v7: the finish sort re-orders segments by startK; startNote
			// is the prefix sum AFTER the sort, so it is written here
			// rather than at encodeSegment time.
			std::sort(dir.begin(), dir.end(), [](const Entry& a, const Entry& b) {
				return a.startK < b.startK;
			});
			std::vector<uint8_t> dirBlob;
			fvc5_putu(dirBlob, (uint64_t)dir.size());
			int64_t prevStart = 0;
			uint64_t startNote = 0;
			for (const Entry& e : dir) {
				fvc5_puti(dirBlob, e.startK - prevStart);
				prevStart = e.startK;
				fvc5_putu(dirBlob, e.notes);
				fvc5_putu(dirBlob, startNote);   // v7: routing list
				startNote += e.notes;
				fvc5_putu(dirBlob, e.bytes);
				fvc5_putu(dirBlob, e.constMask);
				if (e.constMask & 1u) fvc5_putu(dirBlob, e.constIdx);
				if (e.constMask & 2u) fvc5_putu(dirBlob, e.constType);
				if (e.constMask & 4u) fvc5_putu(dirBlob, e.constLane);
				if (e.constMask & 8u) {
					const uint64_t b = fvc5_dbits(e.constDur);
					for (int q = 0; q < 8; ++q) dirBlob.push_back((uint8_t)(b >> (8 * q)));
				}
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
			std::vector<uint8_t> gridBlob;
			fvc5_putu(gridBlob, gridG);
			fvc5_puti(gridBlob, gridR);
			Fvc5Header5 h{};
			std::memcpy(h.magic, "FVC5", 4);
			h.ver = 7;   // dir startNote, shard=segment
			h.noteCount = noteCount;
			h.segCount = (uint32_t)dir.size();
			h.scaleExp = scaleExp;
			h.dictBytes = (uint32_t)dictBlob.size();
			h.stateBytes = 0;   // v6: no train state
			h.dirBytes = (uint32_t)dirBlob.size();
			std::vector<uint8_t> out;
			{
				size_t imgTotal = 0;
				for (const Entry& e : dir) imgTotal += e.image.size();
				out.reserve(sizeof(h) + kindsBlob.size() + dictBlob.size()
					+ gridBlob.size() + dirBlob.size() + imgTotal);
			}
			auto app = [&](const std::vector<uint8_t>& b) { out.insert(out.end(), b.begin(), b.end()); };
			out.insert(out.end(), (const uint8_t*)&h, (const uint8_t*)&h + sizeof(h));
			app(kindsBlob); app(dictBlob); app(gridBlob); app(dirBlob);
			for (const Entry& e : dir) app(e.image);
			return out;
		}
	};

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
		const int exactNeed = 53 - e;   // mantissa + implicit bit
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
	uint64_t noteCount = 0, taken = 0;
	bool ok = false;
	std::vector<ChartNote> pend;
	size_t pendHead = 0;
	int64_t pos = 0;   // grid coords k'
	uint64_t gridG = 1;
	int64_t gridR = 0;

	// init from an image blob (after the shared header blobs were parsed).
	bool trailerBytes = 8;   // v6 images carry no hash trailer
	bool initImage(const uint8_t* p, const uint8_t* end, int scaleExp_,
		const std::vector<uint64_t>& kinds_, const std::vector<double>& durDict_,
		uint64_t noteCount_, uint64_t gridG_, int64_t gridR_, uint32_t trailer_ = 8) {
		gridG = gridG_; gridR = gridR_;
		trailerBytes = trailer_;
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
		// v5 files still carry an 8-byte hash trailer at the end; v6
		// images have none. The header's ver field says which (stateBytes
		// is 0 only in v6).
		if (trailerBytes) end -= trailerBytes;
		if (p >= end) return false;
		c.rc.decInit(p, end);
		ok = true;
		return true;
	}
	// restore warm models (from the file's state block; v6 files carry
	// no state — models start cold and adapt during the segment)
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
	bool consumedAll() { return ok && taken == noteCount; }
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
		uint64_t startNote = 0;   // v7: chart-note index of the first note
		                          // (v3-v6 files DERIVE it: prefix sum of
		                          // notes — the identical value)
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
	if (P.hdr.ver < 3 || P.hdr.ver > 7) return false;
	P.ver = P.hdr.ver;
	const uint8_t* p = nullptr;
	if (P.hdr.ver >= 5) {   // v5/v6: the total count is 64-bit. Same fields,
		                   // 4 bytes further on than the v3/v4 header.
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
	// state block (v6: absent — stateBytes == 0, cold models)
	if ((size_t)(end - p) < P.hdr.stateBytes) return false;
	if (P.hdr.stateBytes) P.state.assign(p, p + P.hdr.stateBytes);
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
		uint64_t prevNoteSum = 0;
		for (uint64_t i = 0; i < nseg; ++i) {
			int64_t dStart = 0;
			uint64_t notes = 0;
			dp = fvc5_geti(dp, dend, dStart);
			dp = fvc5_getu(dp, dend, notes);
			if (!dp) return false;
			uint64_t startNote = 0;
			if (P.ver >= 7) {
				// v7: the shard's first CHART-NOTE index — the router
				// list. Field order matches the writers: startK, notes,
				// startNote, bytes.
				dp = fvc5_getu(dp, dend, startNote);
				if (!dp) return false;
			}
			else {
				// v3-v6: writers packed segments in directory order, so the
				// prefix sum of notes IS the value v7 would have stored.
				startNote = prevNoteSum;
			}
			uint64_t bytes = 0;
			dp = fvc5_getu(dp, dend, bytes);
			if (!dp) return false;
			Fvc5Parsed::Dir d;
			d.startK = prevStart + dStart;
			prevStart = d.startK;
			d.notes = notes;
			if (startNote != prevNoteSum) return false;   // integrity
			d.startNote = startNote;
			prevNoteSum += notes;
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

// ---- segment decoder init (v6-aware: trailer only in v3-v5) ----
static bool fvc5_segDecoder(const Fvc5Parsed& P, size_t si, Fvc5Decoder& dec) {
	if (si >= P.dir.size()) return false;
	const auto& d = P.dir[si];
	const uint8_t* ip = P.images;
	const uint64_t off = P.imgOff[si];
	if ((size_t)(P.imagesEnd - ip) < off + d.bytes) return false;
	ip += off;
	// v6 images have no 8-byte hash trailer; v3-v5 do.
	const uint32_t trailer = (P.ver >= 6) ? 0u : 8u;
	if (!dec.initImage(ip, ip + d.bytes, P.hdr.scaleExp, P.kinds, P.durDict, d.notes, P.gridG, P.gridR, trailer))
		return false;
	// v6 carries no state block; restoreState from an empty range leaves
	// the cold models untouched (beginEncode already reset them).
	if (P.state.empty()) return true;
	const uint8_t* sp = P.state.data();
	return dec.restoreState(sp, P.state.data() + P.state.size());
}

// ---- pull ONE note, applying the directory's shard-header constants ----
static inline bool fvc5_pullConst(const Fvc5Parsed::Dir& d, Fvc5Decoder& dec, ChartNote& nn) {
	if (!dec.pull(nn)) return false;
	if (d.constMask & 1u) nn.idx = d.constIdx;
	if (d.constMask & 2u) nn.kindLo = (nn.kindLo & ~0xFFFFFF00u) | ((d.constType & 0xFFFFFFu) << 8);
	if (d.constMask & 4u) nn.kindLo = (nn.kindLo & ~0xFFu) | (d.constLane & 0xFFu);
	if (d.constMask & 8u) nn.dur = d.constDur;
	return true;
}

// ---- decode ONE segment flat (legacy callers, tests, exports) ----
static bool fvc5_decodeSeg(const Fvc5Parsed& P, size_t si, std::vector<ChartNote>& out) {
	Fvc5Decoder dec;
	if (!fvc5_segDecoder(P, si, dec)) return false;
	const Fvc5Parsed::Dir& d = P.dir[si];
	out.clear();
	out.reserve(d.notes);
	ChartNote nn;
	while (fvc5_pullConst(d, dec, nn)) out.push_back(nn);
	return dec.consumedAll() && out.size() == d.notes;
}

// ---- read ONE segment's FIRST note without decoding the segment ----
// Used at load to give every unit its exact first router key: the
// directory's startK is written in the encoder's router scale, which can
// be stale (a save after a load with a different dyadic scale), so it is
// not safe to compare against chart_keyOfPos without decoding. One init
// + one state restore + one pull per segment is microseconds.
static bool fvc5_firstNote(const Fvc5Parsed& P, size_t si, ChartNote& out) {
	Fvc5Decoder dec;
	if (!fvc5_segDecoder(P, si, dec)) return false;
	const Fvc5Parsed::Dir& d = P.dir[si];
	return fvc5_pullConst(d, dec, out) ? true : false;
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

// (v7: ChartSegShard/ChartSegRange and the two-level chart_plan_segments
// planner are GONE — shards are packed directly by the rules in
// ShardedNoteStore: note budget, span cap, gap split.)

// ---- v8 STRUCTURE-OF-ARRAYS note set ----
// index, type and lane live in SEPARATE arrays (the user-facing ask),
// with the same per-set constant folding the shards already had: a
// const column costs nothing per note. pos is always present.
struct NoteColumns {
	std::vector<double> pos;      // 8 B/note, always present
	std::vector<double> dur;      // 8 B/note, only when !durConst
	std::vector<uint32_t> idx;    // 4 B/note, only when !idxConst
	std::vector<uint32_t> type;   // 4 B/note, only when !typeConst
	std::vector<uint8_t> lane;   // 1 B/note, only when !laneConst
	// per-set constants (bit0 idx, bit1 type, bit2 lane, bit3 dur)
	uint8_t constMask = 0;
	uint32_t constIdx = 0;
	uint32_t constType = 0;
	uint32_t constLane = 0;
	double constDur = 0.0;

	bool idxConst() const { return (constMask & 1u) != 0; }
	bool typeConst() const { return (constMask & 2u) != 0; }
	bool laneConst() const { return (constMask & 4u) != 0; }
	bool durConst() const { return (constMask & 8u) != 0; }

	size_t size() const { return pos.size(); }
	void clear() {
		pos.clear(); dur.clear(); idx.clear(); type.clear(); lane.clear();
		constMask = 0; constIdx = constType = constLane = 0; constDur = 0.0;
	}
	void reserve(size_t n) {
		pos.reserve(n);
		if (!durConst()) dur.reserve(n);
		if (!idxConst()) idx.reserve(n);
		if (!typeConst()) type.reserve(n);
		if (!laneConst()) lane.reserve(n);
	}
	// materialize note i for the codec (the compressed stream's input)
	ChartNote note(size_t i) const {
		ChartNote cn;
		cn.pos = pos[i];
		cn.dur = durConst() ? constDur : dur[i];
		cn.idx = idxConst() ? constIdx : idx[i];
		const uint32_t ty = typeConst() ? constType : type[i];
		const uint32_t ln = laneConst() ? constLane : lane[i];
		cn.kindLo = ((ty & 0xFFFFFFu) << 8) | (ln & 0xFFu);
		return cn;
	}
	// adopt an interleaved run (FVC5 decode output) into columns,
	// computing the constants the same way quadLoadSorted did.
	void loadInterleaved(const ChartNote* data, size_t count) {
		clear();
		pos.resize(count);
		for (size_t i = 0; i < count; ++i) pos[i] = data[i].pos;
		// constants: same rule as Unit::computeConstants
		bool ic = true, tc = true, lc = true, dc = true;
		if (count) {
			constIdx = data[0].idx;
			constType = chart_typeOf(data[0]);
			constLane = chart_laneOf(data[0]);
			constDur = data[0].dur;
			for (size_t i = 1; i < count && (ic || tc || lc || dc); ++i) {
				if (ic && data[i].idx != constIdx) ic = false;
				if (tc && chart_typeOf(data[i]) != constType) tc = false;
				if (lc && chart_laneOf(data[i]) != constLane) lc = false;
				if (dc && fvc5_dbits(data[i].dur) != fvc5_dbits(constDur)) dc = false;
			}
		}
		constMask = (uint8_t)((ic ? 1u : 0u) | (tc ? 2u : 0u)
			| (lc ? 4u : 0u) | (dc ? 8u : 0u));
		if (!dc) { dur.resize(count); for (size_t i = 0; i < count; ++i) dur[i] = data[i].dur; }
		if (!ic) { idx.resize(count); for (size_t i = 0; i < count; ++i) idx[i] = data[i].idx; }
		if (!tc) { type.resize(count); for (size_t i = 0; i < count; ++i) type[i] = chart_typeOf(data[i]); }
		if (!lc) { lane.resize(count); for (size_t i = 0; i < count; ++i) lane[i] = chart_laneOf(data[i]); }
	}
};

// ---- unit image: COLUMNAR CU16 (v8) with the old CU24 kept decodable ----
// LRU evict/reopen is the hot path: a columnar mirror round-trips at
// memcpy speed with zero model math, and const-folded columns shrink
// the per-note core — 8 B (pos only), 16 B (pos+dur), ~17 B for a
// typical tap chart (pos+idx+type+lane), vs CU24's flat 24 B record.
// CU16 images live in RAM only (re-encoded at save), so a stale CU24
// image from the same process still decodes.
#pragma pack(push, 1)
struct ChartUnitImageHeader {   // legacy v4-v7 mirror
	char     magic[4];      // "CU24"
	uint64_t noteCount;
	uint64_t hash;          // FNV over the raw records
};
struct ChartColumnsHeader {     // v8 mirror
	char     magic[4];      // "CU16"
	uint64_t noteCount;
	uint64_t hash;          // FNV over the column bytes
	uint8_t  constMask;
	uint32_t constIdx;
	uint32_t constType;
	uint32_t constLane;
	double   constDur;
};
#pragma pack(pop)
static_assert(sizeof(ChartUnitImageHeader) == 20, "unit image header is 20 bytes (64-bit count)");
static_assert(sizeof(ChartColumnsHeader) == 41, "CU16 header is 41 bytes (packed)");

// FNV over the 24-byte records (CU24, kept for decode compat).
static inline uint64_t chart_records_hash(const ChartNote* n, size_t count) {
	uint64_t h = 0xcbf29ce484222325ull;
	for (size_t i = 0; i < count; ++i) {
		uint64_t w[3];
		std::memcpy(w, &n[i], sizeof(w));
		for (int k = 0; k < 3; ++k) { h ^= w[k]; h *= 0x100000001b3ull; }
	}
	return h;
}

// FNV over a byte range (CU16 columns).
static inline uint64_t chart_bytes_hash(const uint8_t* p, size_t n) {
	uint64_t h = 0xcbf29ce484222325ull;
	for (size_t i = 0; i < n; ++i) { h ^= p[i]; h *= 0x100000001b3ull; }
	return h;
}

// v8: encode a columnar mirror. Column order: pos, dur?, idx?, type?,
// lane? — presence implied by constMask, sizes implied by noteCount.
static std::vector<uint8_t> chart_encode_unit_columns(const NoteColumns& c) {
	std::vector<uint8_t> out;
	const size_t cn = c.size();
	size_t body = cn * 8;
	if (!c.durConst()) body += cn * 8;
	if (!c.idxConst()) body += cn * 4;
	if (!c.typeConst()) body += cn * 4;
	if (!c.laneConst()) body += cn * 1;
	out.reserve(sizeof(ChartColumnsHeader) + body);
	ChartColumnsHeader h{};
	std::memcpy(h.magic, "CU16", 4);
	h.noteCount = (uint64_t)cn;
	h.constMask = c.constMask;
	h.constIdx = c.constIdx;
	h.constType = c.constType;
	h.constLane = c.constLane;
	h.constDur = c.constDur;
	h.hash = 0xcbf29ce484222325ull;
	{
		// hash the header constants + every present column
		uint64_t hh = chart_bytes_hash(reinterpret_cast<const uint8_t*>(&h.constMask),
			sizeof(h.constMask) + sizeof(h.constIdx) + sizeof(h.constType)
			+ sizeof(h.constLane) + sizeof(h.constDur));
		h.hash = hh;
		const auto col = [&](const void* p, size_t bytes) {
			h.hash ^= chart_bytes_hash(reinterpret_cast<const uint8_t*>(p), bytes);
			h.hash *= 0x100000001b3ull;
		};
		if (cn) {
			col(c.pos.data(), cn * 8);
			if (!c.durConst()) col(c.dur.data(), cn * 8);
			if (!c.idxConst()) col(c.idx.data(), cn * 4);
			if (!c.typeConst()) col(c.type.data(), cn * 4);
			if (!c.laneConst()) col(c.lane.data(), cn * 1);
		}
	}
	out.insert(out.end(), reinterpret_cast<const uint8_t*>(&h),
		reinterpret_cast<const uint8_t*>(&h) + sizeof(h));
	const auto put = [&](const void* p, size_t bytes) {
		const uint8_t* b = reinterpret_cast<const uint8_t*>(p);
		out.insert(out.end(), b, b + bytes);
	};
	if (cn) {
		put(c.pos.data(), cn * 8);
		if (!c.durConst()) put(c.dur.data(), cn * 8);
		if (!c.idxConst()) put(c.idx.data(), cn * 4);
		if (!c.typeConst()) put(c.type.data(), cn * 4);
		if (!c.laneConst()) put(c.lane.data(), cn * 1);
	}
	return out;
}

// v8: decode a columnar mirror back into columns (false = corrupt).
static bool chart_decode_unit_columns(const uint8_t* data, size_t size, NoteColumns& out) {
	if (size < sizeof(ChartColumnsHeader)) return false;
	ChartColumnsHeader h;
	std::memcpy(&h, data, sizeof(h));
	if (std::memcmp(h.magic, "CU16", 4) != 0) return false;
	const size_t cn = (size_t)h.noteCount;
	size_t body = sizeof(h) + cn * 8;
	if (!(h.constMask & 8u)) body += cn * 8;
	if (!(h.constMask & 1u)) body += cn * 4;
	if (!(h.constMask & 2u)) body += cn * 4;
	if (!(h.constMask & 4u)) body += cn * 1;
	if (size != body) return false;
	uint64_t hh = chart_bytes_hash(reinterpret_cast<const uint8_t*>(&h.constMask),
		sizeof(h.constMask) + sizeof(h.constIdx) + sizeof(h.constType)
		+ sizeof(h.constLane) + sizeof(h.constDur));
	const uint8_t* p = data + sizeof(h);
	const auto col = [&](void* dst, size_t bytes) -> bool {
		hh ^= chart_bytes_hash(p, bytes);
		hh *= 0x100000001b3ull;
		std::memcpy(dst, p, bytes);
		p += bytes;
		return true;
	};
	out.clear();
	out.constMask = h.constMask;
	out.constIdx = h.constIdx;
	out.constType = h.constType;
	out.constLane = h.constLane;
	out.constDur = h.constDur;
	if (!cn) return hh == h.hash ? true : (out.clear(), false);
	out.pos.resize(cn);
	if (!col(out.pos.data(), cn * 8)) return false;
	if (!(h.constMask & 8u)) { out.dur.resize(cn); if (!col(out.dur.data(), cn * 8)) return false; }
	if (!(h.constMask & 1u)) { out.idx.resize(cn); if (!col(out.idx.data(), cn * 4)) return false; }
	if (!(h.constMask & 2u)) { out.type.resize(cn); if (!col(out.type.data(), cn * 4)) return false; }
	if (!(h.constMask & 4u)) { out.lane.resize(cn); if (!col(out.lane.data(), cn * 1)) return false; }
	return hh == h.hash;
}

// decode a legacy CU24 mirror back into v4 notes (false = corrupt)
static bool chart_decode_unit_image(const uint8_t* data, size_t size, std::vector<ChartNote>& out) {
	if (size < sizeof(ChartUnitImageHeader)) return false;
	ChartUnitImageHeader h;
	std::memcpy(&h, data, sizeof(h));
	if (std::memcmp(h.magic, "CU24", 4) != 0) return false;
	if ((size - sizeof(h)) % sizeof(ChartNote) != 0) return false;
	const size_t n = (size - sizeof(h)) / sizeof(ChartNote);
	if ((uint64_t)n != h.noteCount) return false;
	const uint8_t* raw = data + sizeof(h);
	if (chart_records_hash(reinterpret_cast<const ChartNote*>(raw), n) != h.hash) return false;
	out.resize(n);
	if (n) std::memcpy(out.data(), raw, n * sizeof(ChartNote));
	return true;
}

// v6 leaf-direct: decode ONE segment straight into a store unit's
// compact leaves (template on the unit type: ShardedNoteStore::Unit is
// private, so the free function DEDUCES it instead of naming it).
// Definition lives after the store (hunk Fb2).
template <typename UnitT>
static bool fvc5_decodeSegLeaf(const Fvc5Parsed& P, size_t si, UnitT& u);

class ShardedNoteStore {
public:
	// v8: shard sizing is TIME-based (see the v8 SHARD SIZING block);
	// SHARD_SPAN_SECONDS/SHARD_TICKS stay as the legacy router-key span
	// helpers for the pre-v8 load path (they only set startKey anchors).
	static constexpr double SHARD_SPAN_SECONDS = 2.5;
	static inline uint64_t SHARD_TICKS() { return chart_shardSpan(); }
	// v7 HOT-20: ONE LRU keeps the 20 most recently used shards decoded
	// (the editor's working set: playhead ± hover/scroll window). A shard
	// stays hot until 20 OTHER shards are used — the "next segments come
	// in" case the editor wants. Shards are the segments now (~4K notes),
	// so eviction re-decode cost is ~100 us, not the old multi-ms segment.
	static constexpr size_t HOT_SHARD_BUDGET = 20;
	// safety net for pre-v7 files whose shards are legacy fat segments
	// (up to ~261K notes): 512K hot notes ~= 6 MB of leaves worst case.
	static constexpr size_t OPEN_NOTE_BUDGET = 512 * 1024;
	static constexpr size_t LEGACY_OPEN_SHARD_BUDGET = 256;
	// F17: the LRU used to bound ONLY the number of open shards. Segment
	// packing is density-driven (the planner's note budget is an early-
	// close hint, not a cap), so a chart like the 2.36M-note/90s fvc —
	// 159 segments x ~14.8k notes each — never reaches 256 open shards:
	// nothing ever closed and the WHOLE chart materialized in RAM (147 MB
	// steady-state for a 1.96s render window). A note-count budget bounds
	// memory by notes regardless of how the on-disk segments were packed.
	// (v7: the old dual open/warm budgets are replaced by the HOT-20 LRU
	// above; OPEN_NOTE_BUDGET stays as the safety net for legacy fat
	// segments from pre-v7 files.)
	// ---- v8 SHARD SIZING: adaptive, TIME-based ----
	// Shards are compressed units now, so the sizing unit is TIME, not
	// key spans. A window closes when ANY rule fires:
	//   * BUDGET: 4096 notes (the hard cap — bounds decode-on-churn and
	//     hot-leaf RAM whatever the density does);
	//   * TARGET SPAN: the window covers more than targetSec seconds,
	//     where targetSec = clamp(SHARD_NOTE_BUDGET / localDensity,
	//     0.0625, 0.5). Dense charts (spam: 40 n/s) sit near the
	//     0.0625-0.1 s floor; sparse charts ride the 0.5 s ceiling;
	//     mid-density charts get ~4096 notes per shard either way.
	//   * GAP: the next note is > 0.5 s beyond the window top — empty
	//     timeline splits shards; big jumps never glue regions.
	static constexpr uint32_t SHARD_NOTE_BUDGET = 4096;
	static constexpr double   SHARD_SEC_MIN = 0.0625;
	static constexpr double   SHARD_SEC_MAX = 0.5;
	// localDensity is measured over a small probe of the stream (the
	// notes already in hand); this many notes/sec and above means the
	// window is "dense" (floor applies).
	static constexpr double   SHARD_DENSE_NPS = 4096.0 / SHARD_SEC_MAX;
	// legacy aliases (open-unit note budget; pre-v7 files may still carry
	// fat multi-shard segments until their next re-save)
	static constexpr size_t   SEGMENT_MIN_SHARDS = 2;
	static constexpr size_t   SEGMENT_MAX_SHARDS = 32;
	static constexpr uint32_t SEGMENT_NOTE_BUDGET = 4096;

	// The stage-level pipeline bench (scripts/bench_pipeline_stages.py)
	// replicates the per-op members on identical types to time them in
	// isolation — the bench's whole point is measuring the stages the
	// store's own profile cannot split apart.
	friend struct ChartPipelineBench;

	struct Segment {
		uint64_t startKey = 0;     // router key domain (2^-E units)
		uint64_t noteCount = 0;
		uint64_t startNote = 0;    // v7: chart-note index of the first note
		bool imageIsFvc5 = false;  // image is a raw FVC5 shard image (v7)
		uint32_t segIndex = 0;     // which shard of the loaded FVC5 file
		std::vector<uint8_t> image; // FVC5-shard / FVC3-legacy / raw-24B image
	};

private:
private:
	// === The F18 quad-tree shard (replaces the v3.8 btree + flat cache) ===
	// Every OPEN shard's live notes live in a shallow 4-ary position tree
	// whose LEAVES are flat sorted vectors of (position, tie, ChartNote)
	// — "the plain note list, quad-chunked". A leaf holds up to
	// QUAD_LEAF_CAP (16,384) entries; when it overflows it splits at the
	// median into TWO half-size leaves (the capacity rule), and the 4-ary
	// interior nodes bisect their child slots the same way when they
	// fill, so the tree grows by halving at every level. Depth stays
	// tiny: 4M notes in one shard is 256 leaves = depth 4.
	//
	// Why this beats the btree + flat-cache pair it replaces:
	//   - the old single-note insert/erase was an O(shard) double
	//     memmove in the CACHE (flatKeys + flatData insert/erase shifted
	//     up to the whole shard per note) — the quad-tree only ever
	//     moves entries inside ONE leaf (<= 16,384 x 28 B), plus one
	//     O(node pool) count/minKey recompute (a few hundred nodes at
	//     extreme sizes, ~1 at normal shard sizes).
	//   - the cache was a full SECOND copy of the shard rebuilt per
	//     structural sweep (postRemoveOpenShards materialized EVERY
	//     open shard after a bulk edit); the leaves ARE the storage now,
	//     so that afterwork disappears entirely.
	//   - per-open-note memory: 24 B per note (the ChartNote record)
	//     plus vector slack, vs the btree's path PLUS the old flat cache.
	//   - bulk runs (addNotes' insertPlanned) land in ONE leaf-vector
	//     insert per group instead of a tree insert + two cache
	//     memmoves per note.
	//   - sequential reads (the render/judge hot path) carry a cursor:
	//     thousands of consecutive ids never leave one leaf.
	//
	// Ordering: leaves ascend by exact position; equal positions keep
	// their insertion order (upper-bound inserts), so addNotes' added-
	// range exactness still holds (insertPlanned's planned-slot proof
	// needs no changes).
	// Id-based reads (id is the in-order RANK) walk subtree counts:
	// O(log4 leafCount) node hops + one in-leaf lookup.
	struct Unit {
		uint64_t startKey = 0;
		int64_t  baseId = 0;
		uint64_t noteCount = 0;
		uint64_t startNote = 0;   // v7: chart-note index at last encode
		bool open = false;    // quad tree built (structural edits territory)
		bool dirty = false;
		bool warm = false;    // v6: compact-LEAF cache materialized (read form)
		// judge/hit are sized for the current live order. Gameplay allocates
		// them WITHOUT building the tree (see ensureBits): a dense spam
		// segment is ~131K notes, and even the 24 B/note tree would cost
		// ~3 MB per shard just to read one judgement bit.
		bool judgeReady = false;
		bool imageIsFvc5 = false; // image is a raw FVC5 SEGMENT image
		uint32_t segIndex = 0;   // which segment of the loaded FVC5 file
		std::vector<uint8_t> image;
		// v6: a WARM closed unit keeps its notes in the SAME compact-leaf
		// form an open unit reads (12.13 B/note on the spam chart vs the
		// old 24 B/note flat warmCache). The leaves live in the shared tree
		// fields below; `warm` means "leaves built from the image". The
		// flat vector<ChartNote> warmCache is GONE.

		// The leaf capacity rule: a leaf holding more than this splits
		// into two halves (median cut), recursively up the tree.
		static constexpr uint32_t QUAD_LEAF_CAP = 16384;

		// ============================================================
		// HLQT — the Linear Leaf table (v4.2 tree).
		// Leaves are sorted note vectors held in ONE table ascending by
		// each leaf's first position; a binary search routes a position,
		// and a prefix-count array answers in-order ranks without walks.
		// An over-capacity leaf splits at the median into the next table
		// slot.
		// ============================================================
		static constexpr uint32_t HLQT_LEAF_CAP = 16384;

		// Leaves are plain sorted note vectors, ascending by exact position.
		// The leaf table is ascending by each leaf's FIRST position; equal
		// positions stay inside one leaf in insertion order, so no key/tie
		// copy is needed at all.
		//
		// CONSTANT-FIELD STORAGE (v4.4): a shard whose notes all share a
		// field stores that field ONCE in the shard header (constMask +
		// values) instead of per note. EVERY non-constant field has its
		// own leaf array, so the memory is exactly the bytes the shard
		// still needs:
		//   pos  8 B, always
		//   dur  8 B, only when durations vary
		//   idx  4 B, only when columns vary
		//   type 4 B, only when types vary (24 bits used)
		//   lane 1 B, only when strumlines vary
		// A shard of identical taps is 8 B/note. A normal chart that varies
		// every field is 25 B/note at worst (padded per vector, not per
		// note). This is the same mask the v4 FVC5 directory entry stores,
		// so the file and the decompressed shard agree.
		//
		// A structural edit that introduces a new value for a constant
		// field MATERIALIZES that one field: the const bit clears and the
		// old value is filled into that leaf array for every note. Only
		// that field grows; the others stay compact.
		struct Leaf {
			std::vector<double> pos;      // 8 B, always present
			std::vector<double> dur;      // 8 B, only when !durConst()
			std::vector<uint32_t> idx;    // 4 B, only when !idxConst()
			std::vector<uint32_t> type;   // 4 B, only when !typeConst()
			std::vector<uint8_t> lane;    // 1 B, only when !laneConst()
		};
		std::vector<Leaf> leaves;
		mutable std::vector<size_t> prefix;   // prefix[i] = notes in leaves[0..i)
		mutable bool prefixDirty = true;
		size_t liveCount = 0;

		// Per-shard constant fields (bit0 idx, bit1 type, bit2 lane, bit3 dur).
		uint8_t constMask = 0;
		uint32_t constIdx = 0;
		uint32_t constType = 0;
		uint32_t constLane = 0;
		double constDur = 0.0;

		bool idxConst() const { return (constMask & 1u) != 0; }
		bool typeConst() const { return (constMask & 2u) != 0; }
		bool laneConst() const { return (constMask & 4u) != 0; }
		bool durConst() const { return (constMask & 8u) != 0; }

		size_t leafCount(const Leaf& lf) const { return lf.pos.size(); }
		double leafPos(const Leaf& lf, size_t i) const { return lf.pos[i]; }
		ChartNote leafNote(const Leaf& lf, size_t i) const {
			ChartNote n;
			n.pos = lf.pos[i];
			n.dur = durConst() ? constDur : lf.dur[i];
			n.idx = idxConst() ? constIdx : lf.idx[i];
			const uint32_t ty = typeConst() ? constType : lf.type[i];
			const uint32_t la = laneConst() ? constLane : (uint32_t)lf.lane[i];
			n.kindLo = ((ty & 0xFFFFFFu) << 8) | (la & 0xFFu);
			return n;
		}
		void leafSet(Leaf& lf, size_t i, const ChartNote& n) {
			lf.pos[i] = n.pos;
			if (!durConst()) lf.dur[i] = n.dur;
			if (!idxConst()) lf.idx[i] = n.idx;
			if (!typeConst()) lf.type[i] = chart_typeOf(n);
			if (!laneConst()) lf.lane[i] = (uint8_t)chart_laneOf(n);
		}
		void leafPush(Leaf& lf, const ChartNote& n) {
			lf.pos.push_back(n.pos);
			if (!durConst()) lf.dur.push_back(n.dur);
			if (!idxConst()) lf.idx.push_back(n.idx);
			if (!typeConst()) lf.type.push_back(chart_typeOf(n));
			if (!laneConst()) lf.lane.push_back((uint8_t)chart_laneOf(n));
		}
		void leafReserve(Leaf& lf, size_t n) {
			lf.pos.reserve(n);
			if (!durConst()) lf.dur.reserve(n);
			if (!idxConst()) lf.idx.reserve(n);
			if (!typeConst()) lf.type.reserve(n);
			if (!laneConst()) lf.lane.reserve(n);
		}
		void leafResize(Leaf& lf, size_t n) {
			lf.pos.resize(n);
			if (!durConst()) lf.dur.resize(n);
			if (!idxConst()) lf.idx.resize(n);
			if (!typeConst()) lf.type.resize(n);
			if (!laneConst()) lf.lane.resize(n);
		}
		void leafShrink(Leaf& lf) {
			lf.pos.shrink_to_fit();
			lf.dur.shrink_to_fit();
			lf.idx.shrink_to_fit();
			lf.type.shrink_to_fit();
			lf.lane.shrink_to_fit();
		}
		void leafInsert(Leaf& lf, size_t off, const ChartNote* cns, size_t m) {
			if (m == 0) return;
			const long o = (long)off;
			if (m == 1) {
				// Append, then rotate the new tail element into `off`.
				leafPush(lf, cns[0]);
				std::rotate(lf.pos.begin() + o, lf.pos.end() - 1, lf.pos.end());
				if (!durConst()) std::rotate(lf.dur.begin() + o, lf.dur.end() - 1, lf.dur.end());
				if (!idxConst()) std::rotate(lf.idx.begin() + o, lf.idx.end() - 1, lf.idx.end());
				if (!typeConst()) std::rotate(lf.type.begin() + o, lf.type.end() - 1, lf.type.end());
				if (!laneConst()) std::rotate(lf.lane.begin() + o, lf.lane.end() - 1, lf.lane.end());
				return;
			}
			std::vector<double> p;
			p.reserve(m);
			for (size_t i = 0; i < m; ++i) p.push_back(cns[i].pos);
			lf.pos.insert(lf.pos.begin() + o, p.begin(), p.end());
			if (!durConst()) {
				std::vector<double> v;
				v.reserve(m);
				for (size_t i = 0; i < m; ++i) v.push_back(cns[i].dur);
				lf.dur.insert(lf.dur.begin() + o, v.begin(), v.end());
			}
			if (!idxConst()) {
				std::vector<uint32_t> v;
				v.reserve(m);
				for (size_t i = 0; i < m; ++i) v.push_back(cns[i].idx);
				lf.idx.insert(lf.idx.begin() + o, v.begin(), v.end());
			}
			if (!typeConst()) {
				std::vector<uint32_t> v;
				v.reserve(m);
				for (size_t i = 0; i < m; ++i) v.push_back(chart_typeOf(cns[i]));
				lf.type.insert(lf.type.begin() + o, v.begin(), v.end());
			}
			if (!laneConst()) {
				std::vector<uint8_t> v;
				v.reserve(m);
				for (size_t i = 0; i < m; ++i) v.push_back((uint8_t)chart_laneOf(cns[i]));
				lf.lane.insert(lf.lane.begin() + o, v.begin(), v.end());
			}
		}
		void leafErase(Leaf& lf, size_t off) {
			const long o = (long)off;
			lf.pos.erase(lf.pos.begin() + o);
			if (!durConst()) lf.dur.erase(lf.dur.begin() + o);
			if (!idxConst()) lf.idx.erase(lf.idx.begin() + o);
			if (!typeConst()) lf.type.erase(lf.type.begin() + o);
			if (!laneConst()) lf.lane.erase(lf.lane.begin() + o);
		}
		void leafClear(Leaf& lf) {
			std::vector<double>().swap(lf.pos);
			std::vector<double>().swap(lf.dur);
			std::vector<uint32_t>().swap(lf.idx);
			std::vector<uint32_t>().swap(lf.type);
			std::vector<uint8_t>().swap(lf.lane);
		}

		// Detect the shard's constant fields from an ascending run.
		void computeConstants(const ChartNote* data, size_t n) {
			constMask = 0;
			if (n == 0) return;
			uint8_t mask = 0x0F;
			const ChartNote& f = data[0];
			const uint32_t fType = chart_typeOf(f);
			const uint32_t fLane = chart_laneOf(f);
			const uint64_t fDur = fvc5_dbits(f.dur);
			for (size_t i = 1; i < n && mask; ++i) {
				if (data[i].idx != f.idx) mask &= (uint8_t)~1u;
				if (chart_typeOf(data[i]) != fType) mask &= (uint8_t)~2u;
				if (chart_laneOf(data[i]) != fLane) mask &= (uint8_t)~4u;
				if (fvc5_dbits(data[i].dur) != fDur) mask &= (uint8_t)~8u;
			}
			if (mask == 0) return;
			constMask = mask;
			constIdx = f.idx;
			constType = fType;
			constLane = fLane;
			constDur = f.dur;
		}

		// A structural edit introduced a value the header cannot represent:
		// clear that ONE field's const bit and fill the old constant into
		// its leaf array for every existing note. The other fields stay
		// compact. (The old full expand rebuilt 24 B records for all.)
		void materializeField(uint8_t bit) {
			if (!(constMask & bit)) return;
			constMask &= (uint8_t)~bit;
			for (Leaf& lf : leaves) {
				const size_t n = lf.pos.size();
				if (bit == 1u) lf.idx.assign(n, constIdx);
				else if (bit == 2u) lf.type.assign(n, constType);
				else if (bit == 4u) lf.lane.assign(n, (uint8_t)constLane);
				else if (bit == 8u) lf.dur.assign(n, constDur);
			}
		}

		void breakConstants(const ChartNote& n) {
			uint8_t broken = 0;
			if (idxConst() && n.idx != constIdx) broken |= 1u;
			if (typeConst() && chart_typeOf(n) != constType) broken |= 2u;
			if (laneConst() && chart_laneOf(n) != constLane) broken |= 4u;
			if (durConst() && fvc5_dbits(n.dur) != fvc5_dbits(constDur)) broken |= 8u;
			while (broken) {
				const uint8_t bit = (uint8_t)(broken & (uint8_t)(~broken + 1u));
				materializeField(bit);
				broken &= (uint8_t)~bit;
			}
		}

		// Leaf slot covering `pos`: the last leaf whose first note is at or
		// below pos. The leaf table is sorted by first position, so this
		// binary search is exact. (Routing by a coarse dyadic leaf base
		// could insert a split leaf before its equal-base left sibling and
		// invert the in-order rank once a shard crossed 16K notes.)
		size_t hlqtSlotFor(double pos) const {
			if (leaves.empty()) return SIZE_MAX;
			size_t lo = 0, hi = leaves.size();
			while (lo < hi) {
				const size_t mid = (lo + hi) / 2;
				if (leafCount(leaves[mid]) > 0 && leafPos(leaves[mid], 0) <= pos) lo = mid + 1;
				else hi = mid;
			}
			return lo == 0 ? 0 : lo - 1;
		}

		void hlqtRebuildPrefix() const {
			prefix.resize(leaves.size() + 1);
			prefix[0] = 0;
			for (size_t i = 0; i < leaves.size(); ++i)
				prefix[i + 1] = prefix[i] + leafCount(leaves[i]);
			prefixDirty = false;
		}

		void hlqtInit() {
			leaves.clear();
			prefix.clear();
			prefixDirty = true;
			liveCount = 0;
			constMask = 0;
		}

		size_t live() const { return liveCount; }
		size_t size() const { return open ? live() : (size_t)noteCount; }

		// rank -> (leaf slot, offset) via prefix binary search
		void hlqtLocate(size_t r, size_t& leafOut, size_t& offOut) const {
			if (prefixDirty) hlqtRebuildPrefix();
			size_t lo = 0, hi = leaves.size();
			while (lo + 1 < hi) {
				const size_t mid = (lo + hi) / 2;
				if (r < prefix[mid]) hi = mid; else lo = mid;
			}
			leafOut = lo;
			offOut = r - prefix[lo];
		}

		// note()/setNote() keep the store-facing surface. note() returns by
		// VALUE now: a compact leaf has no ChartNote to hand back by ref.
		ChartNote note(size_t r) const {
			if (liveCount == 0) return ChartNote{ 0, 0, 0, 0 };
			size_t li, off;
			hlqtLocate(r, li, off);
			return leafNote(leaves[li], off);
		}
		void setNote(size_t r, const ChartNote& cn) {
			if (liveCount == 0) return;
			size_t li, off;
			hlqtLocate(r, li, off);
			breakConstants(cn);
			leafSet(leaves[li], off, cn);
		}

		// Bulk-load an ascending run (adopt/open path). Equal positions
		// keep the run's order; the leaf order is the tie.
		void quadLoadSorted(const ChartNote* data, size_t n) {
			hlqtInit();
			computeConstants(data, n);
			if (n == 0) return;
			liveCount = n;
			for (size_t beg = 0; beg < n; ) {
				const size_t take = std::min<size_t>(HLQT_LEAF_CAP, n - beg);
				Leaf lf;
				leafReserve(lf, take);
				for (size_t k = 0; k < take; ++k)
					leafPush(lf, data[beg + k]);
				leaves.push_back(std::move(lf));
				beg += take;
			}
			hlqtRebuildPrefix();
		}

		// v8: load straight from COLUMNS — the constants travel with the
		// NoteColumns (CU16 mirror / export side), the leaves copy only
		// the non-const arrays. No interleaved transient at all.
		void quadLoadColumns(const NoteColumns& c) {
			hlqtInit();
			const size_t n = c.size();
			if (n == 0) return;
			constMask = c.constMask;
			constIdx = c.constIdx;
			constType = c.constType;
			constLane = c.constLane;
			constDur = c.constDur;
			liveCount = n;
			for (size_t beg = 0; beg < n; ) {
				const size_t take = std::min<size_t>(HLQT_LEAF_CAP, n - beg);
				Leaf lf;
				leafReserve(lf, take);
				for (size_t k = 0; k < take; ++k)
					leafPush(lf, c.note(beg + k));
				leaves.push_back(std::move(lf));
				beg += take;
			}
			hlqtRebuildPrefix();
		}

		// v8: columnar export — whole-leaf memcpy per present column,
		// carrying the unit's constant fields in the NoteColumns header.
		// This replaces the flat vector<ChartNote> export on evict/save.
		void quadExportColumns(NoteColumns& out) const {
			out.clear();
			const size_t n = liveCount;
			out.constMask = constMask;
			out.constIdx = constIdx;
			out.constType = constType;
			out.constLane = constLane;
			out.constDur = constDur;
			out.pos.resize(n);
			if (!durConst()) out.dur.resize(n);
			if (!idxConst()) out.idx.resize(n);
			if (!typeConst()) out.type.resize(n);
			if (!laneConst()) out.lane.resize(n);
			size_t off = 0;
			for (const Leaf& lf : leaves) {
				const size_t cnt = leafCount(lf);
				if (!cnt) continue;
				std::memcpy(&out.pos[off], lf.pos.data(), cnt * 8);
				if (!durConst()) std::memcpy(&out.dur[off], lf.dur.data(), cnt * 8);
				if (!idxConst()) std::memcpy(&out.idx[off], lf.idx.data(), cnt * 4);
				if (!typeConst()) std::memcpy(&out.type[off], lf.type.data(), cnt * 4);
				if (!laneConst()) std::memcpy(&out.lane[off], lf.lane.data(), cnt * 1);
				off += cnt;
			}
		}

		// v6 LEAF-DIRECT: build the same compact leaves from a PULL
		// source (the FVC5 decoder) without ever materializing a flat
		// vector<ChartNote>. Constancy uses the editor path's own
		// materialize-on-break rule (breakConstants -> materializeField):
		// a field that breaks mid-stream gets the old constant filled
		// into every already-built leaf, so the arrays stay exact. Peak
		// RAM = final leaves + ONE in-flight leaf (~400 KB at the 16,384
		// leaf cap), never a full flat decode (5.8 MB per 240K segment).
		template <typename PullFn>
		bool quadLoadPull(size_t n, PullFn&& pull) {
			hlqtInit();
			if (n == 0) return true;
			liveCount = n;
			ChartNote first;
			if (!pull(first)) { liveCount = 0; return false; }
			// start fully constant with the first note's values (same rule
			// as computeConstants / the 1-note insert path)
			constMask = 0x0F;
			constIdx = first.idx; constType = chart_typeOf(first);
			constLane = chart_laneOf(first); constDur = first.dur;
			Leaf lf;
			leafReserve(lf, std::min<size_t>(HLQT_LEAF_CAP, n));
			leafPush(lf, first);
			auto brokeBit = [&](uint8_t bit) {
				// flush the in-flight leaf so materializeField sees every
				// note pushed so far; those notes carried the old constant
				if (leafCount(lf) > 0) {
					leaves.push_back(std::move(lf));
					lf = Leaf();
				}
				materializeField(bit);
			};
			for (size_t taken = 1; taken < n; ++taken) {
				ChartNote cn;
				if (!pull(cn)) { liveCount = taken; hlqtRebuildPrefix(); return false; }
				uint8_t broken = 0;
				if (idxConst() && cn.idx != constIdx) broken |= 1u;
				if (typeConst() && chart_typeOf(cn) != constType) broken |= 2u;
				if (laneConst() && chart_laneOf(cn) != constLane) broken |= 4u;
				if (durConst() && fvc5_dbits(cn.dur) != fvc5_dbits(constDur)) broken |= 8u;
				while (broken) {
					const uint8_t bit = (uint8_t)(broken & (uint8_t)(~broken + 1u));
					brokeBit(bit);
					broken &= (uint8_t)~bit;
				}
				leafPush(lf, cn);
				if (leafCount(lf) >= HLQT_LEAF_CAP) {
					leaves.push_back(std::move(lf));
					lf = Leaf();
					if (taken + 1 < n) leafReserve(lf, std::min<size_t>(HLQT_LEAF_CAP, n - taken - 1));
				}
			}
			if (leafCount(lf) > 0) leaves.push_back(std::move(lf));
			hlqtRebuildPrefix();
			return true;
		}

		// Contiguous ascending export (encode / save / close).
		void quadExport(std::vector<ChartNote>& out) const {
			out.clear();
			out.reserve(liveCount);
			for (const Leaf& lf : leaves) {
				const size_t n = leafCount(lf);
				for (size_t i = 0; i < n; ++i) out.push_back(leafNote(lf, i));
			}
		}

		// Single insert; equal positions land AFTER existing equal
		// positions (upper bound), so insertion order is the tie.
		size_t quadInsert(const ChartNote& cn) {
			if (liveCount == 0) {
				leaves.clear();   // drop a stale empty leaf from the last erase
				// A one-note shard is fully constant: the header carries
				// all four fields until an edit introduces another value.
				constMask = 0x0F;
				constIdx = cn.idx;
				constType = chart_typeOf(cn);
				constLane = chart_laneOf(cn);
				constDur = cn.dur;
				Leaf lf;
				leafPush(lf, cn);
				leaves.push_back(std::move(lf));
				liveCount = 1;
				judge.insert(0, false);
				hit.insert(0, false);
				hlqtRebuildPrefix();
				return 0;
			}
			breakConstants(cn);
			size_t li = hlqtSlotFor(cn.pos);
			if (li == SIZE_MAX) li = 0;
			Leaf& lf = leaves[li];
			if (cn.pos < leafPos(lf, 0)) {
				// below every leaf: new leaf at the front
				Leaf nl;
				leafPush(nl, cn);
				leaves.insert(leaves.begin(), std::move(nl));
				++liveCount;
				prefixDirty = true;
				judge.insert(0, false);   // rank 0 insert
				hit.insert(0, false);
				return 0;  // rank 0: it sorts below everything present
			}
			size_t lo = 0, hi = leafCount(lf);
			while (lo < hi) {
				const size_t mid = (lo + hi) / 2;
				if (leafPos(lf, mid) <= cn.pos) lo = mid + 1;
				else hi = mid;
			}
			if (prefixDirty) hlqtRebuildPrefix();
			const size_t rank = prefix[li] + lo;
			judge.insert(rank, false);   // bits shift with the insert
			hit.insert(rank, false);
			leafInsert(lf, lo, &cn, 1);
			++liveCount;
			prefixDirty = true;
			if (leafCount(lf) > HLQT_LEAF_CAP) {
				// split: the right half becomes the next leaf
				const size_t n = leafCount(lf);
				const size_t mid = n / 2;
				Leaf rn;
				for (size_t i = mid; i < n; ++i) leafPush(rn, leafNote(lf, i));
				leafResize(lf, mid);
				leafShrink(lf);
				leaves.insert(leaves.begin() + (long)li + 1, std::move(rn));
			}
			return rank;
		}

		// Bulk run insert at the PLANNED in-order slot.
		void quadInsertRun(size_t slot, const ChartNote* cns, size_t m) {
			if (m == 0) return;
			if (liveCount == 0) {
				computeConstants(cns, m);
				leaves.clear();   // drop a stale empty leaf from the last erase
				Leaf lf;
				leafReserve(lf, m);
				for (size_t i = 0; i < m; ++i) leafPush(lf, cns[i]);
				leaves.push_back(std::move(lf));
				liveCount = m;
				hlqtRebuildPrefix();
				return;
			}
			for (size_t i = 0; i < m; ++i) breakConstants(cns[i]);
			size_t li, off;
			hlqtLocate(slot, li, off);
			Leaf& lf = leaves[li];
			leafInsert(lf, off, cns, m);
			liveCount += m;
			prefixDirty = true;
			if (leafCount(lf) > HLQT_LEAF_CAP) {
				const size_t n = leafCount(lf);
				const size_t mid = n / 2;
				Leaf rn;
				for (size_t i = mid; i < n; ++i) leafPush(rn, leafNote(lf, i));
				leafResize(lf, mid);
				leafShrink(lf);
				leaves.insert(leaves.begin() + (long)li + 1, std::move(rn));
			}
		}

		// Erase by rank (judge/hit bits shift with it).
		void quadErase(size_t r) {
			if (liveCount == 0) return;
			size_t li, off;
			hlqtLocate(r, li, off);
			leafErase(leaves[li], off);
			--liveCount;
			judge.erase(r);   // bits shift with the erase
			hit.erase(r);
			prefixDirty = true;
			if (leafCount(leaves[li]) == 0 && leaves.size() > 1) {
				leaves.erase(leaves.begin() + (long)li);
			}
		}

		// First in-order rank after every note at or below `pos` — the
		// planned slot for an equal-position group (shardLowerBound).
		size_t quadUpperBound(double pos) const {
			if (liveCount == 0) return 0;
			if (prefixDirty) hlqtRebuildPrefix();
			const size_t s = hlqtSlotFor(pos);
			const Leaf& lf = leaves[s];
			size_t lo = 0, hi = leafCount(lf);
			while (lo < hi) {
				const size_t mid = (lo + hi) / 2;
				if (leafPos(lf, mid) <= pos) lo = mid + 1;
				else hi = mid;
			}
			return prefix[s] + lo;
		}

		void freeBlock() {
			for (Leaf& lf : leaves) leafClear(lf);
			std::vector<Leaf>().swap(leaves);
			std::vector<size_t>().swap(prefix);
			liveCount = 0;
			prefixDirty = true;
			hlqtInit();
		}

		BitArray judge;
		BitArray hit;

		// v6: drop the warm LEAF cache (the unit keeps its compressed
		// image; reads re-warm on demand). A warm closed unit IS a
		// leaf-built unit, so this is the same free path as close.
		void freeWarm() {
			freeBlock();
			warm = false;
		}

		// Gameplay judgement state needs only two bit arrays — not the tree
		// and not a flat decode. This keeps a spam segment from materializing
		// notes just to read one judgement bit.
		void ensureBits() {
			if (judgeReady) return;
			const size_t n = size();   // v6: warm units are leaf-built
			judge.init(n);
			hit.init(n);
			judgeReady = true;
		}

		void freeBits() {
			judge = std::move(BitArray());
			hit = std::move(BitArray());
			judgeReady = false;
		}
	};


	std::vector<Unit> units;
	int64_t totalNotes = 0;
	mutable size_t lastUnit = 0;
	size_t hotCount = 0;   // units with leaves built (hot), open or warm
	std::vector<size_t> hotLru;   // MRU-first; size() <= HOT_SHARD_BUDGET
	BitArray modifiedBits;

	// v7: the loaded FVC5 file stays referenced so a COLD unit (only its
	// ~0.02 B/note shard image in RAM) can decode its notes on first read
	// without re-reading disk. ONE hot LRU tracks every unit with leaves
	// built — warm (read-only leaves) and open (editable + judge bits)
	// both count against the same HOT_SHARD_BUDGET.
	bool haveFile = false;
	std::vector<uint8_t> fileBytes;      // the whole FVC5 file (moved in)
	Fvc5Parsed fileParsed;               // parsed view over fileBytes

	// v7: the ONE hot touch. MRU-first; inserts at the front and evicts
	// from the back until both budgets hold. Eviction policy by state:
	//   open+dirty -> CU16-encode the leaves (columnar), then drop them
	//                 (the image becomes the CU16 mirror; a save
	//                 re-compresses it);
	//   open clean -> drop leaves + judge bits (image authoritative);
	//   warm       -> drop leaves + judge bits (image authoritative).
	// The caller's unit is never evicted (a fat legacy shard over budget
	// stays hot — safer than returning an emptied unit).
	void hotTouch(size_t ui) {
		if (!hotLru.empty() && hotLru.front() == ui) return;
		for (size_t k = 0; k < hotLru.size(); ++k) {
			if (hotLru[k] == ui) {
				if (k != 0)
					std::rotate(hotLru.begin(), hotLru.begin() + (long)k, hotLru.begin() + (long)k + 1);
				return;
			}
		}
		hotLru.insert(hotLru.begin(), ui);
		// HOT-20 (+ the legacy fat-shard note safety net)
		while (hotLru.size() > HOT_SHARD_BUDGET || hotNoteCount() > OPEN_NOTE_BUDGET) {
			if (hotLru.back() == ui) break;   // never evict the caller's unit
			Unit& u = units[hotLru.back()];
			coolUnit(u);   // dirty -> CU24; clean -> drop leaves
			hotLru.pop_back();
			--hotCount;
		}
	}

	// O(hotLru) — never O(units): the spam chart re-planned has ~244K
	// shards and this runs inside every eviction decision. Exact by the
	// invariant (open || warm) <=> present in hotLru.
	size_t hotNoteCount() const {
		size_t n = 0;
		for (size_t k = 0; k < hotLru.size(); ++k)
			n += units[hotLru[k]].live();
		return n;
	}

	// coolUnit: the ONE eviction path (replaces closeUnit for LRU
	// eviction). The unit leaves the hot set but KEEPS its identity:
	// startKey/noteCount/baseId/dirty survive so ids and routing are
	// unchanged; only the decoded leaves (and judge bits, re-derivable)
	// go. Returns true if the unit is now cold.
	bool coolUnit(Unit& u) {
		if (!u.open && !u.warm) return true;
		if (u.open && u.dirty) {
			// v8: columnar evict — leaves -> NoteColumns -> CU16 mirror.
			// 8 B/note when kind+dur are const, 16 B when only dur varies,
			// ~17 B for a typical tap chart (CU24 was a flat 24 B record).
			NoteColumns cols;
			u.quadExportColumns(cols);
			u.image = chart_encode_unit_columns(cols);
			u.imageIsFvc5 = false;
			u.noteCount = (uint64_t)u.live();
			u.dirty = false;
		}
		u.freeWarm();   // drops leaves (warm=false); freeBlock path
		u.freeBits();
		u.open = false;
		return true;
	}

	// CLOSED units materialize their flat decode cache here; OPEN units
	// read the tree directly (getNoteFields) and are never warm. Returns
	// nullptr only on a corrupt image (caller falls back).
	// v6: a warm CLOSED unit keeps compact LEAVES (the same form an open
	// unit reads): 12.13 B/note on the spam chart vs 24 B/note flat, and
	// the decode never materializes the flat vector either (peak = final
	// leaves + one in-flight leaf). Readers call u.note(slot).
	// v7: the ONE warm path — build this unit's leaves (from its shard
	// image or CU24 mirror) and put it in the hot LRU. Readers use
	// u.note() directly; editors then call ensureOpen for judge bits.
	bool ensureWarm(size_t ui) {
		Unit& u = units[ui];
		if (u.warm) {
			hotTouch(ui);
			return true;
		}
		if (u.open) {   // open implies leaves exist; just refresh recency
			hotTouch(ui);
			return true;
		}
		if (u.imageIsFvc5) {
			// COLD FVC5: decode this unit's own shard image straight
			// into its leaves.
			if (!fvc5_decodeSegLeaf(fileParsed, u.segIndex, u)) {
				u.freeBlock();   // partial build on a corrupt image
				return false;
			}
			u.warm = true;
			++hotCount;
			hotTouch(ui);
			return true;
		}
		// CU16 mirror (evicted-dirty form): columns straight to leaves —
		// no interleaved transient. A legacy CU24 mirror (pre-v8 image in
		// the same session) decodes to notes then folds into columns.
		if (!u.image.empty() && u.image.size() >= sizeof(ChartColumnsHeader)
			&& std::memcmp(u.image.data(), "CU16", 4) == 0) {
			NoteColumns cols;
			if (!chart_decode_unit_columns(u.image.data(), u.image.size(), cols)
				|| cols.size() != u.noteCount)
				return false;
			u.quadLoadColumns(cols);
		}
		else {
			std::vector<ChartNote> notes;
			if (!chart_decode_unit_image(u.image.data(), u.image.size(), notes)
				|| notes.size() != u.noteCount)
				return false;
			NoteColumns cols;
			cols.loadInterleaved(notes.data(), notes.size());
			u.quadLoadColumns(cols);
		}
		u.warm = true;
		++hotCount;
		hotTouch(ui);
		return true;
	}

	void touch(size_t ui) {
		// v7: touch IS hotTouch — one LRU, one budget set. The MRU fast
		// path stays: sequential reads (processNotes, judge loops) hit the
		// same shard hundreds of times in a row.
		hotTouch(ui);
	}

	// F17: total live notes across OPEN shards (the eviction metric).
	// Closed shards report noteCount (their encoded census) — only open
	// shards hold real memory, so only their live() counts.
	size_t openNoteCount() const {   // v7: hot census (open or warm)
		size_t n = 0;
		for (const Unit& u : units)
			if (u.open || u.warm) n += u.live();
		return n;
	}

public:
#ifdef CHART_FILE_TEST
	// Test-only probe: bytes the OPEN shards' compact leaves occupy.
	// Used by the core test to prove the constant-field savings.
	size_t debugLeafBytes() const {
		size_t b = 0;
		for (const Unit& u : units) {
			if (!u.open) continue;
			for (const Unit::Leaf& lf : u.leaves) {
				b += lf.pos.capacity() * sizeof(double);
				b += lf.dur.capacity() * sizeof(double);
				b += lf.idx.capacity() * sizeof(uint32_t);
				b += lf.type.capacity() * sizeof(uint32_t);
				b += lf.lane.capacity() * sizeof(uint8_t);
			}
		}
		return b;
	}
	// Test-only probe: the first OPEN shard's constant mask (0 when none).
	uint8_t debugConstMask() const {
		for (const Unit& u : units)
			if (u.open) return u.constMask;
		return 0;
	}
#endif
private:

	void ensureOpen(size_t ui) {
		Unit& u = units[ui];
		if (u.open) {
			// Already open: only bump the LRU when this shard is not already
			// the most-recently-used one (the common case after the MRU fast
			// path in touch()) — zero work for repeated sequential reads.
			if (hotLru.empty() || hotLru.front() != ui)
				touch(ui);
			return;
		}
		{
			// v7: the LEAVES are shared state between warm and open — a
			// warm unit opens with ZERO decode (its leaves are already
			// built; hlqtInit would DESTROY them, so it only runs cold).
			// Judge bits are the only open-only extra.
			if (!u.warm) u.hlqtInit();
			std::vector<ChartNote> notes;
			bool ok = false;
			if (u.warm) {
				// v6/v7: the warm unit IS leaf-built — tree ready, no copy.
				ok = u.live() == u.noteCount;
			}
			else if (u.imageIsFvc5 && haveFile) {
				ok = fvc5_decodeSegLeaf(fileParsed, u.segIndex, u)
					&& u.live() == u.noteCount;
				if (ok) ++hotCount;   // newly hot
			}
			else if (!u.image.empty() && u.image.size() >= sizeof(ChartColumnsHeader)
				&& std::memcmp(u.image.data(), "CU16", 4) == 0) {
				// v8 columnar mirror: columns straight to leaves
				NoteColumns cols;
				ok = chart_decode_unit_columns(u.image.data(), u.image.size(), cols)
					&& cols.size() == u.noteCount;
				if (ok) { u.quadLoadColumns(cols); ++hotCount; }
			}
			else {
				ok = !u.image.empty()
					&& chart_decode_unit_image(u.image.data(), u.image.size(), notes)
					&& notes.size() == u.noteCount;
				if (ok) {
					NoteColumns cols;
					cols.loadInterleaved(notes.data(), notes.size());
					u.quadLoadColumns(cols);
					++hotCount;
				}
			}
			if (!ok) {
				u.freeBlock();
				std::vector<uint8_t>().swap(u.image);
				u.noteCount = 0;
				u.open = true;
				u.dirty = false;
				u.judge.init(0);
				u.hit.init(0);
				u.judgeReady = true;
				++hotCount;
				u.warm = false;   // open with empty leaves counts as hot
				rebuildTotals();
				touch(ui);
				return;
			}
			// v7: opening a WARM unit keeps its leaves (no freeWarm, no
			// re-decode); open just adds judge bits + edit rights.
			u.open = true;
			u.warm = false;   // open supersedes warm in the hot census
			if (!u.imageIsFvc5 && !u.image.empty()) {
				// CU16/CU24 is a RAM mirror; the tree replaces it.
				// Free it and force a re-encode on close.
				std::vector<uint8_t>().swap(u.image);
				u.dirty = true;
			}
			if (!u.judgeReady || u.judge.size() != u.live()) {
				u.judge.init(u.live());
				u.hit.init(u.live());
				u.judgeReady = true;
			}
		}
		touch(ui);
	}

	// v7: closeUnit is the EXPLICIT close (forceClose/erase) — it must
	// also drop the unit from the hot LRU so the census stays exact.
	void closeUnit(Unit& u) {
		if (!u.open && !u.warm) return;
		// find the unit in the hot LRU (only hot units are in it)
		for (size_t k = 0; k < hotLru.size(); ++k) {
			if (&units[hotLru[k]] == &u) { hotLru.erase(hotLru.begin() + (long)k); break; }
		}
		if (u.open && u.dirty) {
			// v8: columnar close — leaves -> NoteColumns -> CU16 mirror.
			NoteColumns cols;
			u.quadExportColumns(cols);
			u.image = chart_encode_unit_columns(cols);
			u.imageIsFvc5 = false;
			u.noteCount = (uint64_t)u.live();
		}
		// F16: move-assign (not copy) so the destination's backing buffer
		// is actually freed — BitArray has no user-declared special members,
		// so `= BitArray()` binds the COPY-assignment operator, which
		// reuses the destination's vector storage and retains capacity.
		u.freeWarm();          // drops leaves (and warm flag)
		u.freeBlock();
		u.judge = std::move(BitArray());
		u.hit = std::move(BitArray());
		u.judgeReady = false;
		u.open = false;
		u.dirty = false;
		--hotCount;
	}

	void closeAll() {
		for (Unit& u : units) {
			if (u.open || u.warm) closeUnit(u);
			else u.freeBits();
		}
		hotLru.clear();
		hotCount = 0;
	}

	void rebuildTotals() {
		int64_t base = 0;
		for (Unit& u : units) { u.baseId = base; base += (int64_t)u.size(); }
		totalNotes = base;
	}

	size_t findUnitByPos(uint64_t pos) const {
		size_t lo = 0, hi = units.size();
		while (lo < hi) {
			const size_t mid = lo + (hi - lo) / 2;
			if (units[mid].startKey <= pos) lo = mid + 1;
			else hi = mid;
		}
		return lo == 0 ? units.size() : lo - 1;
	}

	size_t unitById(int64_t id) const {
		if (lastUnit < units.size()) {
			const Unit& c = units[lastUnit];
			if (id >= c.baseId && id < c.baseId + (int64_t)c.size()) return lastUnit;
		}
		size_t lo = 0, hi = units.size();
		while (lo < hi) {
			const size_t mid = lo + (hi - lo) / 2;
			if (units[mid].baseId <= id) lo = mid + 1;
			else hi = mid;
		}
		lastUnit = lo - 1;
		return lastUnit;
	}

public:
	ShardedNoteStore() = default;
	~ShardedNoteStore() = default;
	ShardedNoteStore(const ShardedNoteStore&) = delete;
	ShardedNoteStore& operator=(const ShardedNoteStore&) = delete;

	// v3.8: the public shard-of-id probe (used by the bulk removal's
	// touched-shard collection). Returns SIZE_MAX when out of range.
	size_t unitIdOf(int64_t id) const {
		if (id < 0 || units.empty()) return SIZE_MAX;
		const size_t ui = unitById(id);
		if (ui >= units.size()) return SIZE_MAX;
		if (id < units[ui].baseId || id >= units[ui].baseId + (int64_t)units[ui].size())
			return SIZE_MAX;
		return ui;
	}

	// v3.8: the per-shard AFTERWORK of a bulk removal — the dense
	// rebuilds that can run on TWO THREADS once the id walk is done:
	// BitArray compaction is per-shard (disjoint state), the flat
	// caches re-materialize per shard, and the tree stays authoritative
	// throughout. Called after the descending remove() walk. The walk
	// may have ERASED emptied shards from the units vector, so the
	// touched-shard set is re-derived safely: every CURRENTLY-OPEN
	// shard (a cache only exists for open shards; an emptied+erased
	// shard is gone entirely, and untouched closed shards have no
	// cache to rebuild).
	// F18: the quad-tree HAS no derived cache — the leaves are the
	// storage, and quadErase kept them exact during the walk. The old
	// dual-thread re-materialization afterwork is a no-op now; the
	// function stays (caller contract) and simply resets the read
	// cursors the sequential sweep may have left pointing at moved
	// entries.
	void postRemoveOpenShards() {
		// HLQT: no read cursors to reset (locate is a prefix binary
		// search); the surface stays for the caller contract.
	}

	int64_t size() const { return totalNotes; }
	bool empty() const { return totalNotes == 0; }
	size_t shardCount() const { return units.size(); }
	size_t openShardCount() const { return hotCount; }

	/** The editor keeps more decoded segments warm (hover-heavy reads). */
	void setEditorBudget(bool) {   // v7: the HOT-20 LRU serves both modes;
		                         // the old warm-budget toggle is retired.
	}

	// ================================================================
	// POSITION BOUND SEARCHES — segment directed
	//
	// A plain binary search over GLOBAL ids probes ~log2(n) notes in
	// ~log2(n) DIFFERENT shards. On a cold FVC5 chart each probe decodes
	// its whole segment (8-130 ms on the 2.36M-note chart), so one hover
	// query cost hundreds of ms. These direct the search through the
	// unit directory first (router keys, no decode), so at most the ONE
	// unit that can hold the answer is decoded.
	// ================================================================

	// Unit that can hold `pos` (by router key). Never decodes a segment.
	size_t unitForPos(double pos) const {
		if (units.empty()) return SIZE_MAX;
		const uint64_t key = chart_keyOfPos(pos);
		size_t ui = findUnitByPos(key);
		if (ui >= units.size()) ui = 0;
		return ui;
	}

	// First global id whose note position is >= `target` (or size()).
	int64_t lowerBoundPos(double target) {
		const int64_t len = (int64_t)size();
		if (len <= 0) return 0;
		const uint64_t targetKey = chart_keyOfPos(target);
		size_t ui = unitForPos(target);
		if (ui == SIZE_MAX) return 0;
		for (; ui < units.size(); ++ui) {
			Unit& u = units[ui];
			const int64_t base = u.baseId;
			const int64_t end = base + (int64_t)u.size();
			// Every note in this unit sits at or after its start key:
			// a target below that is answered by the unit's first note
			// without decoding anything.
			if (targetKey < u.startKey) return base;
			int64_t lo = base, hi = end;
			while (lo < hi) {
				const int64_t mid = lo + (hi - lo) / 2;
				if (getNote_pos(mid) < target) lo = mid + 1;
				else hi = mid;
			}
			if (lo < end) return lo;
			// The whole unit is below the target (a gap between shards):
			// the next unit continues the search.
		}
		return len;
	}

	// First global id whose note position is > `target` (or size()).
	int64_t upperBoundPos(double target) {
		const int64_t len = (int64_t)size();
		if (len <= 0) return 0;
		const uint64_t targetKey = chart_keyOfPos(target);
		size_t ui = unitForPos(target);
		if (ui == SIZE_MAX) return 0;
		for (; ui < units.size(); ++ui) {
			Unit& u = units[ui];
			const int64_t base = u.baseId;
			const int64_t end = base + (int64_t)u.size();
			// If the target sits below this unit's start key, every note
			// here is above it — the first id is the answer.
			if (targetKey < u.startKey) return base;
			int64_t lo = base, hi = end;
			while (lo < hi) {
				const int64_t mid = lo + (hi - lo) / 2;
				if (getNote_pos(mid) <= target) lo = mid + 1;
				else hi = mid;
			}
			if (lo < end) return lo;
		}
		return len;
	}

	// Zeroes the judgement bits of every shard that has them in place
	// (open trees and closed warmed/judged units alike). The hit flags
	// stay as they are — a cleared judgement bit already makes a note
	// fully un-judged, and every judge path rewrites both bits together.
	void clearJudged() {
		for (size_t ui = 0; ui < units.size(); ++ui) {
			Unit& u = units[ui];
			if (u.judgeReady)
				u.judge.zero();
		}
	}

	void clear() {
		units.clear();
		units.shrink_to_fit();
		totalNotes = 0;
		lastUnit = 0;
		hotCount = 0;
		hotLru.clear();
		haveFile = false;
		std::vector<uint8_t>().swap(fileBytes);
		fileParsed = Fvc5Parsed();
		modifiedBits = BitArray();
	}

	// READ path: open units read the HLQT leaves, closed units their flat
	// decode cache. (These run under the READER's shared lock; the caller
	// guarantees the store is not structurally mutated concurrently.)
	double getNote_pos(int64_t id) {
		const size_t ui = unitById(id);
		Unit& u = units[ui];
		const size_t slot = (size_t)(id - u.baseId);
		if (u.open || u.warm) return u.note(slot).pos;
		if (!ensureWarm(ui)) return 0.0;
		return u.note(slot).pos;
	}
	double getNote_dur(int64_t id) {
		const size_t ui = unitById(id);
		Unit& u = units[ui];
		const size_t slot = (size_t)(id - u.baseId);
		if (u.open || u.warm) return u.note(slot).dur;
		if (!ensureWarm(ui)) return 0.0;
		return u.note(slot).dur;
	}
	uint64_t getNote_kind(int64_t id) {
		const size_t ui = unitById(id);
		Unit& u = units[ui];
		const size_t slot = (size_t)(id - u.baseId);
		if (u.open || u.warm) return chart_kindOf(u.note(slot));
		if (!ensureWarm(ui)) return 0;
		return chart_kindOf(u.note(slot));
	}

	// One route + one read (tree when open, flat cache when closed), all
	// three lanes.
	bool getNoteFields(int64_t id, double& pos, double& dur, uint64_t& kind) {
		const size_t ui = unitById(id);
		Unit& u = units[ui];
		const size_t slot = (size_t)(id - u.baseId);
		if (u.open || u.warm) {
			const ChartNote n = u.note(slot);
			pos = n.pos;
			dur = n.dur;
			kind = chart_kindOf(n);
			return true;
		}
		if (!ensureWarm(ui)) { pos = 0.0; dur = 0.0; kind = 0; return false; }
		const ChartNote n = u.note(slot);
		pos = n.pos;
		dur = n.dur;
		kind = chart_kindOf(n);
		return true;
	}

	// Gameplay judgement: bits only. No note decode and no tree build —
	// a dense segment is judged with two bit arrays.
	bool getJudge(int64_t id) {
		const size_t ui = unitById(id);

		Unit& u = units[ui];
		u.ensureBits();
		return u.judge.get((size_t)(id - u.baseId));
	}

	void setJudge(int64_t id, bool value) {
		const size_t ui = unitById(id);

		Unit& u = units[ui];
		u.ensureBits();
		u.judge.set((size_t)(id - u.baseId), value);
	}

	void setHit(int64_t id, bool value) {
		const size_t ui = unitById(id);

		Unit& u = units[ui];
		u.ensureBits();
		u.hit.set((size_t)(id - u.baseId), value);
	}

	bool getHit(int64_t id) {
		const size_t ui = unitById(id);

		Unit& u = units[ui];
		u.ensureBits();
		return u.hit.get((size_t)(id - u.baseId));
	}

	// === v3.8 dual-thread bulk add support (see addNotes' plan/commit
	// split) — tree-only writes the two threads perform on DISJOINT
	// shards, plus the routing/slot probes the plan phase uses. ===

	// Routing probe: the shard a POSITION (seconds) would land in TODAY,
	// no shard creation, no LRU traffic (the plan phase calls this).
	size_t routeOf(double pos) const { return findUnitByPos(chart_keyOfPos(pos)); }

	// The slot after every note at or below `pos` in a shard's CURRENT
	// live store (no insert): the r of the exact-index proof, computed
	// before the group's members are written. An equal-position group
	// appends after the ties already present.
	size_t shardLowerBound(size_t ui, double pos) {
		ensureOpen(ui);
		return units[ui].quadUpperBound(pos);
	}

	// Tree-only group write: inserts one equal-position group's members
	// into their shard at the PLANNED slot run r..r+m-1, in staging
	// order (the proof's contiguous-run requirement), WITHOUT touching
	// any shared accounting (baseIds/totalNotes/LRU/units). The caller
	// runs the accounting fixup once, after both threads join.
	// F18: the whole run lands with ONE leaf-vector insert (plus the
	// judge/hit bit shifts, which the exact ranks below cover) instead
	// of a tree insert + two cache memmoves per note.
	void insertPlanned(size_t ui, size_t slot, const ChartNote* cns, size_t m) {
		Unit& u = units[ui];
		// One bit shift for the whole run (the old loop shifted judge/hit
		// once per note). The notes keep their staging order; equal
		// positions use the leaf order as the tie.
		u.judge.insertRun(slot, m);
		u.hit.insertRun(slot, m);
		u.quadInsertRun(slot, cns, m);
		u.dirty = true;
		modifiedBits.set(ui, true);
	}

	// Post-join accounting fixup: rebuild the shard baseIds/totalNotes
	// from the shard live counts (one ascending walk), and LRU-touch the
	// shards the batch wrote (so a bulk paste keeps its shards warm).
	void rebuildAccounting(const std::vector<size_t>& touchedShards) {
		rebuildTotals();
		for (size_t ui : touchedShards) touch(ui);
	}

	// A shard's current baseId (the planned-id emission in addNotes).
	int64_t shardBaseId(size_t ui) const { return units[ui].baseId; }

	int64_t add(const ChartNote& cn) {
		const uint64_t pos = chart_keyOf(cn);
		size_t ui = findUnitByPos(pos);
		if (ui == units.size()) {
			Unit u;
			u.startKey = pos - (pos % SHARD_TICKS());
			u.open = true;
			u.dirty = true;
			u.noteCount = 0;
			u.judge.init(0);
			u.hit.init(0);
			units.insert(units.begin(), std::move(u));
			for (size_t& idx : hotLru) ++idx;
			modifiedBits.insert(0, true);
			++hotCount;
			rebuildTotals();
			lastUnit = 0;
			ui = 0;
			touch(0);
		}
		else {
			ensureOpen(ui);
			if (ui + 1 == units.size() && units[ui].live() != 0) {
				const uint64_t maxPos = chart_keyOf(units[ui].note(units[ui].live() - 1));
				if (pos > maxPos && pos >= units[ui].startKey
					+ (uint64_t)std::llround(0.5 * std::ldexp(1.0, CHART_E))) {
					// v8: >0.5 s beyond the shard anchor — new shard (the
					// editor's bulk-append stream, still budget-capped by
					// the save-time re-plan)
					Unit nu;
					nu.startKey = pos - (pos % SHARD_TICKS());
					nu.baseId = units[ui].baseId + (int64_t)units[ui].size();
					nu.open = true;
					nu.dirty = true;
					nu.noteCount = 0;
					nu.judge.init(0);
					nu.hit.init(0);
					units.push_back(std::move(nu));
					modifiedBits.insert(units.size() - 1, true);
					++hotCount;
					ui = units.size() - 1;
					lastUnit = ui;
					touch(ui);
				}
			}
		}
		ensureOpen(ui);
		Unit& u = units[ui];
		// F18: one leaf-local insert; the slot is the in-order rank the
		// note lands at (the returned rank IS the id offset). Ties land
		// after every existing equal position — insertion order, the
		// store's contract.
		const size_t slot = u.quadInsert(cn);
		if (u.warm) u.freeWarm();   // flat cache is stale — rebuild on read
		u.dirty = true;
		modifiedBits.set(ui, true);
		++totalNotes;
		for (size_t k = ui + 1; k < units.size(); ++k) ++units[k].baseId;
		lastUnit = ui;
		return u.baseId + (int64_t)slot;
	}

	// Exact-rank insert: the note lands at the id the caller names instead
	// of after the equal-position ties. Undo uses it so an undone delete
	// restores every note on its ORIGINAL id — surviving ids never move,
	// which is what the recorded id ranges of older history entries need.
	// Callers insert ASCENDING, so each slot is the note's final rank.
	int64_t insertAtId(int64_t id, const ChartNote& cn) {
		if (id < 0 || id >= totalNotes) return add(cn);
		size_t ui = unitById(id);
		ensureOpen(ui);
		Unit& u = units[ui];
		const size_t slot = (size_t)(id - u.baseId);
		// The judge/hit bits stay index-aligned with the shard's notes on
		// an OPEN shard: a plain add() shifts them with its insert, so the
		// undo/redo insert must do the same. ensureOpen() has already
		// sized them to live(), so skipping the shift left an open shard
		// one bit out of step per undo/redo for as long as it stayed open
		// (a closed shard re-inits its bits on the next open). Bits that
		// are already out of step are re-inited instead of shifted.
		if (u.judgeReady) {
			if (u.judge.size() == u.live() && u.hit.size() == u.live()) {
				u.judge.insertRun(slot, 1);
				u.hit.insertRun(slot, 1);
			} else {
				u.judge.init(u.live());
				u.hit.init(u.live());
			}
		}
		u.quadInsertRun(slot, &cn, 1);
		if (u.warm) u.freeWarm();   // flat cache is stale — rebuild on read
		u.dirty = true;
		modifiedBits.set(ui, true);
		++totalNotes;
		for (size_t k = ui + 1; k < units.size(); ++k) ++units[k].baseId;
		lastUnit = ui;
		return id;
	}

	// (v3.7) In-place column flip for ONE note: index := sum - index
	// (the mirror axis pair's sum). Touches ONLY the 10-bit index field
	// of last4 — position, duration, type and lane are untouched, the
	// note stays exactly where it is in every ordering, and its shard's
	// image is invalidated for the next save.
	void mirrorIndex(int64_t id, int32_t sum) {
		const size_t ui = unitById(id);
		ensureOpen(ui);
		Unit& u = units[ui];
		const size_t slot = (size_t)(id - u.baseId);
		ChartNote n = u.note(slot); // a COPY: note() returns by value
		n.idx = (uint32_t)sum - n.idx;  // full 32-bit field, involution intact
		u.setNote(slot, n); // rewrite the leaf entry in place
		// v6: warm units store in their leaves directly (setNote above)
		u.dirty = true;
		modifiedBits.set(ui, true);
	}

	// (v3.8) In-place column/lane move for ONE note: the wrap-modulo
	// shift the editor's Alt+arrow gestures use. Column wraps modulo
	// the mania, lane modulo the strumline count — the exact landing
	// discipline of the v3.7.1 paste. Position, duration and type are
	// untouched, the note's orderings never change, ids never move.
	void shiftNote(int64_t id, int32_t dIndex, int32_t dLane, int32_t mania,
	    int32_t strumlineCount) {
		const size_t ui = unitById(id);
		ensureOpen(ui);
		Unit& u = units[ui];
		const size_t slot = (size_t)(id - u.baseId);
		ChartNote n = u.note(slot); // copy — note() returns by value
		// Non-negative modulo (C++ % keeps the dividend's sign; the
		// editor's deltas can be negative — Alt+Left is dIndex -1).
		auto wrapMod = [](int64_t v, int64_t m) -> int64_t {
			const int64_t r = v % m;
			return r < 0 ? r + m : r;
		};
		n.idx = (uint32_t)wrapMod((int64_t)n.idx + dIndex, mania);
		const uint32_t lane = n.kindLo & 0xFFu;
		const uint32_t newLane = (uint32_t)wrapMod((int64_t)lane + dLane, strumlineCount);
		n.kindLo = (n.kindLo & ~0xFFu) | newLane;
		u.setNote(slot, n);
		// v6: warm units store in their leaves directly (setNote above)
		u.dirty = true;
		modifiedBits.set(ui, true);
	}

	void remove(int64_t id) {
		const size_t ui = unitById(id);
		ensureOpen(ui);
		Unit& u = units[ui];
		const size_t slot = (size_t)(id - u.baseId);
		u.quadErase(slot);
		if (u.warm) u.freeWarm();
		u.dirty = true;
		modifiedBits.set(ui, true);
		--totalNotes;
		const bool gone = (u.live() == 0);
		if (gone) {
			for (size_t k = 0; k < hotLru.size(); ) {
				if (hotLru[k] == ui) { hotLru.erase(hotLru.begin() + (long)k); continue; }
				if (hotLru[k] > ui) --hotLru[k];
				++k;
			}
			if (u.warm || u.open) --hotCount;
			u.freeBlock();
			// F16: move-assign frees the buffers (see closeUnit).
			u.judge = std::move(BitArray());
			u.hit = std::move(BitArray());
			if (u.open) { u.open = false; --hotCount; }
			u.dirty = false;
			units.erase(units.begin() + ui);
			modifiedBits.erase(ui);
		}
		for (size_t k = (gone ? ui : ui + 1); k < units.size(); ++k) --units[k].baseId;
		lastUnit = 0;
	}

	void adoptSegments(std::vector<Segment>&& segs) {
		clear();
		units.reserve(segs.size());
		int64_t base = 0;
		for (Segment& s : segs) {
			Unit u;
			u.startKey = s.startKey;
			u.noteCount = s.noteCount;
			u.baseId = base;                 // == s.startNote for a fresh load
			base += (int64_t)s.noteCount;
			u.startNote = s.startNote;
			u.image = std::move(s.image);
			u.imageIsFvc5 = s.imageIsFvc5;
			u.segIndex = s.segIndex;
			units.push_back(std::move(u));
		}
		totalNotes = base;
		modifiedBits.init(units.size());
	}

	// v4.1: cold adoption — the FVC5 file stays referenced; the parsed
	// view is rebuilt over OUR buffer (the caller's P views the buffer
	// being moved, so it is stale by the time we store it).
	void adoptCold(std::vector<uint8_t>&& bytes, Fvc5Parsed& P, std::vector<Segment>&& segs) {
		adoptSegments(std::move(segs));
		fileBytes = std::move(bytes);
		Fvc5Parsed fresh;
		if (!fvc5_parse(fileBytes.data(), fileBytes.size(), fresh)) {
			haveFile = false;   // corrupt: units fall back to CU24 path
			return;
		}
		fileParsed = std::move(fresh);
		haveFile = true;
		// Normalize every unit's start key into the CURRENT router domain:
		// read each segment's first note (no full decode) and key it with
		// chart_keyOfPos. The directory's startK is written in the ENCODER's
		// router scale, which is not necessarily this file's scaleExp (a
		// save after a load with another scale wrote it off by a power of
		// two), so using it directly made unitForPos pick the WRONG unit
		// and the position searches returned garbage.
		for (size_t ui = 0; ui < units.size(); ++ui) {
			Unit& u = units[ui];
			if (!u.imageIsFvc5 || !haveFile) continue;
			ChartNote first;
			if (fvc5_firstNote(fileParsed, u.segIndex, first))
				u.startKey = chart_keyOfPos(first.pos);
		}
	}

	bool writeTo(const char* path) {
		std::vector<uint8_t> out;
		if (!snapshotTo(out)) return false;
		std::ofstream fout(path, std::ios::binary | std::ios::trunc);
		if (!fout) return false;
		fout.write(reinterpret_cast<const char*>(out.data()),
			(std::streamsize)out.size());
		return fout.good();
	}

	// v4: the pure half of writeTo — the whole chart to a fresh FVC5
	// byte image WITHOUT touching disk or live unit state. One serial
	// training pass warms the codec models; per-segment images then
	// encode on the thread pool. Cached (undirty, still-current) unit
	// images are irrelevant here — FVC5's file layout is global (one
	// trained state, one dictionary), so every note is re-encoded
	// whenever a save fires (the deferred writer does this off-thread).
	// v7: adoption is a clean, whole-store API — public for tests/tooling.
public:
	void adoptSegmentsPublic(std::vector<Segment>&& segs) { adoptSegments(std::move(segs)); }

	bool snapshotTo(std::vector<uint8_t>& out) {
		// v7 STREAMING SAVE: three passes over the units (census -> grid
		// gcd -> encode), ONE unit's notes in RAM at a time. The old save
		// materialized the whole chart flat (24 GB at 1e9 notes); this
		// holds a per-unit transient (~5.8 MB worst case), a ~4K-note
		// encode window (~96 KB), and the compressed images (~0.02
		// B/note). Units, ids and hot state are untouched by the save —
		// the new file becomes the store only at the next load, exactly
		// like v6. (The deferred writer runs this off the game thread.)
		// ONE unit's notes in RAM at a time, both census and encode pull
		// through this. Ascending per unit; units are in position order,
		// so the pulled stream is globally ascending (the old flat `all`
		// stream, never materialized).
		std::vector<ChartNote> pullBuf;
		auto pullUnit = [&](size_t ui, std::vector<ChartNote>& notes) -> bool {
			Unit& u = units[ui];
			notes.clear();
			if ((u.open || u.warm) && u.live() > 0) {
				u.quadExport(notes);   // the leaves ARE the export
				return true;
			}
			if (u.imageIsFvc5 && haveFile) {
				return fvc5_decodeSeg(fileParsed, u.segIndex, notes)
					&& notes.size() == u.noteCount;
			}
			if (!u.image.empty() && u.noteCount > 0) {
				// v8: columnar mirror first; CU24 legacy decodes flat
				if (u.image.size() >= sizeof(ChartColumnsHeader)
					&& std::memcmp(u.image.data(), "CU16", 4) == 0) {
					NoteColumns cols;
					if (!chart_decode_unit_columns(u.image.data(), u.image.size(), cols)
						|| cols.size() != u.noteCount)
						return false;
					notes.resize(cols.size());
					for (size_t i = 0; i < cols.size(); ++i)
						notes[i] = cols.note(i);
					return true;
				}
				return chart_decode_unit_image(u.image.data(), u.image.size(), notes)
					&& notes.size() == u.noteCount;
			}
			return true;   // empty unit contributes nothing
		};
		// PASS 1 — census: kinds table, duration dictionary frequencies,
		// maxAbs, per-note dyadic scale need, total count.
		std::unordered_map<uint64_t, uint32_t> kindFreq;
		std::unordered_map<uint64_t, uint32_t> durFreq;
		double maxAbs = 0.0;
		int scaleNeed = 0;
		uint64_t totalNotes = 0;
		ChartNote firstNote{};
		bool anyNote = false;
		for (size_t ui = 0; ui < units.size(); ++ui) {
			if (!pullUnit(ui, pullBuf)) return false;
			for (const ChartNote& n : pullBuf) {
				const double a = std::fabs(n.pos);
				if (a > maxAbs) maxAbs = a;
				if (n.pos != 0.0) {
					int e;
					std::frexp(n.pos, &e);
					const int need = 53 - e;   // mantissa + implicit bit
					if (need > scaleNeed) scaleNeed = need;
				}
				++kindFreq[chart_kindOf(n)];
				if (n.dur > 0.0) ++durFreq[fvc5_dbits(n.dur)];
				if (!anyNote) { firstNote = n; anyNote = true; }
				++totalNotes;
			}
		}
		if (!anyNote) { out.clear(); return true; }   // empty chart, empty file
		// E — same rule as fvc5_pick_scale (need capped by 62-log2 maxAbs)
		int E = scaleNeed;
		{
			double m = maxAbs > 0 ? maxAbs : 1.0;
			int c = 0;
			std::frexp(m, &c);
			const int safe = 62 - c;
			if (E > safe) E = safe;
			if (E < 0) E = 0;
		}
		const double scaleE = std::ldexp(1.0, E);
		// PASS 2 — grid gcd over consecutive k (carried ACROSS units, the
		// same contiguous stream the old `all` walk saw)
		uint64_t gridG = 0;
		{
			auto gcd = [](uint64_t a, uint64_t b) { while (b) { const uint64_t t = a % b; a = b; b = t; } return a; };
			int64_t prev = 0;
			bool first = true;
			for (size_t ui = 0; ui < units.size(); ++ui) {
				if (!pullUnit(ui, pullBuf)) return false;
				for (const ChartNote& n : pullBuf) {
					const int64_t k = fvc5_kof(n.pos, scaleE);
					if (first) { prev = k; first = false; continue; }
					const uint64_t d = (uint64_t)(k > prev ? k - prev : prev - k);
					if (d) gridG = gridG ? gcd(gridG, d) : d;
					prev = k;
				}
			}
			if (gridG == 0) gridG = 1;
		}
		const int64_t gridR = fvc5_kof(firstNote.pos, scaleE) % (int64_t)gridG;
		CHART_E = E;
		CHART_GRID_G = gridG;
		CHART_GRID_R = gridR;
		// kinds table + duration dictionary (frequency-ordered, same
		// rules as Fvc5File::buildDurDict)
		std::vector<uint64_t> kinds;
		kinds.reserve(kindFreq.size());
		for (auto& kv : kindFreq) kinds.push_back(kv.first);
		std::sort(kinds.begin(), kinds.end());
		std::vector<std::pair<uint32_t, uint64_t>> dv;
		dv.reserve(durFreq.size());
		for (auto& kv : durFreq) dv.emplace_back(kv.second, kv.first);
		std::sort(dv.begin(), dv.end(), [](const auto& a, const auto& b) {
			if (a.first != b.first) return a.first > b.first;
			return a.second < b.second;
		});
		std::vector<double> durDict;
		durDict.reserve(std::min(dv.size(), (size_t)FVC5_DICT_MAX));
		for (size_t i = 0; i < dv.size() && i < FVC5_DICT_MAX; ++i)
			durDict.push_back(fvc5_dbits(dv[i].second));
		Fvc5File::StreamEncoder enc;
		enc.init(std::move(kinds), std::move(durDict), E, gridG, gridR);
		// first router key of each unit in the NEW domain (UINT64_MAX:
		// the unit contributes nothing) — captured during PASS 3
		std::vector<uint64_t> unitFirst(units.size(), UINT64_MAX);
		{
			// PASS 3 — pull each unit's notes and pack SHARDS on the v8
			// TIME-BASED rules: target span = budget / localDensity
			// clamped to [0.0625, 0.5] s, hard 4096-note cap, >0.5 s
			// gap splits. Notes leave a unit already ascending; the
			// window absorbs cross-unit runs so shards may span unit
			// boundaries exactly like the old whole-chart packer. The
			// window is the ONLY note buffer; images accumulate
			// compressed. Positions are compared in SECONDS — the rules
			// hold at any router scale E.
			std::vector<ChartNote> win;
			bool winOpen = false;
			uint64_t winNotes = 0;
			double winMin = 0.0, winMax = 0.0;   // seconds
			double targetSec = SHARD_SEC_MAX;   // until measured
			auto flushWin = [&]() {
				if (win.empty()) return;
				radix_sort_notes_inplace(win.data(), win.size());
				enc.encodeSegment(win.data(), win.size(),
					fvc5_kof(win.front().pos, scaleE));
				win.clear();
				winOpen = false;
				winNotes = 0;
			};
			auto pushNote = [&](const ChartNote& cn) {
				if (!winOpen) {
					winOpen = true;
					winMin = winMax = cn.pos;
					winNotes = 0;
					targetSec = SHARD_SEC_MAX;
				}
				else {
					const double fwdGap = cn.pos > winMax ? cn.pos - winMax : 0.0;
					if (cn.pos < winMin) winMin = cn.pos;
					if (cn.pos > winMax) winMax = cn.pos;
					// adaptive target: the notes in hand estimate the
					// local density; the floor keeps dense shards small,
					// the ceiling keeps sparse shards from sprawling.
					const double spanSec = winMax - winMin;
					const double density = spanSec > 1e-9
						? (double)(winNotes + 1) / spanSec
						: (double)SHARD_DENSE_NPS * 4.0;
					double target = SHARD_NOTE_BUDGET / (density > 1e-9 ? density : 1.0);
					if (target < SHARD_SEC_MIN) target = SHARD_SEC_MIN;
					if (target > SHARD_SEC_MAX) target = SHARD_SEC_MAX;
					targetSec = target;
					const bool gapped = fwdGap > SHARD_SEC_MAX;
					const bool spanned = spanSec > targetSec;
					if (gapped || spanned || winNotes >= SHARD_NOTE_BUDGET)
						flushWin();
				}
				win.push_back(cn);
				++winNotes;
			};
			for (size_t ui = 0; ui < units.size(); ++ui) {
				if (!pullUnit(ui, pullBuf)) return false;
				// first note of the unit (new-domain key) for the re-key
				if (!pullBuf.empty() && unitFirst[ui] == UINT64_MAX)
					unitFirst[ui] = chart_keyOf(pullBuf.front());
				for (const ChartNote& n : pullBuf) pushNote(n);
			}
			flushWin();   // final shard
		}
		// Re-key the live units into the NEW domain (CHART_E/G/R describe
		// the file just written): a position query must land on the right
		// shard after the save, exactly as the next load's directory will.
		// Keys stay monotonic: chart_keyOf is monotone in position and the
		// units are in position order.
		for (size_t ui = 0; ui < units.size(); ++ui) {
			if (unitFirst[ui] == UINT64_MAX) continue;
			units[ui].startKey = unitFirst[ui];
		}
		lastUnit = 0;
		out = enc.finish();
		return true;
	}

	bool isSorted() const {
		uint64_t prev = 0;
		for (const Unit& u : units) {
			if (!u.open) continue;
			const size_t n = u.live();
			for (size_t i = 0; i < n; ++i) {
				const uint64_t p = chart_keyOf(u.note(i));
				if (p < prev) return false;
				prev = p;
			}
		}
		return true;
	}

	bool shardIsOpen(size_t si) const { return units.at(si).open; }
	size_t blobBytes(size_t si) const {
		const Unit& u = units.at(si);
		return u.dirty ? 0 : u.image.size();
	}
	uint64_t blobNoteCount(size_t si) const {
		const Unit& u = units.at(si);
		return (u.dirty || u.image.empty()) ? 0 : u.noteCount;
	}
	void forceCloseShard(size_t si) { closeUnit(units.at(si)); }
	void forceCloseAll() { closeAll(); }
	size_t openShardCountPublic() const { return hotCount; }
	bool modifiedBit(size_t si) const { return modifiedBits.get(si); }
	size_t segmentCount() const { return units.size(); }
	// v7 test hook: the id of shard si's first note (the startNote list).
	int64_t testShardBase(size_t si) const { return units.at(si).baseId; }
	void testMarkModified(size_t si) {
		ensureOpen(si);
		units[si].dirty = true;
		modifiedBits.set(si, true);
	}

	// debug/test introspection for the warm/cold state
	struct WarmInfo { bool haveFile; size_t units, warm, open; size_t u0Count; bool u0Warm, u0IsFvc5; size_t u0ImageBytes; };
	// v7: warm/open here report the single hot set — `warm` = hot units
	// that are NOT open, `open` = hot units that are. Total hot = both.
	// v4.2 benchmark probe: raw tree timings on the REAL Unit.
	bool testProbeTree(size_t ui, size_t& live, double& buildMs,
		double& exportMs, double& insMs, double& eraMs) {
		Unit& u = units[ui];
		auto t0 = std::chrono::steady_clock::now();
		// rebuild from warm cache if present (the store's own cold-open path)
		if (!u.open) ensureOpen(ui);
		auto t1 = std::chrono::steady_clock::now();
		std::vector<ChartNote> out;
		u.quadExport(out);
		auto t2 = std::chrono::steady_clock::now();
		ChartNote probe = out.size() > 2 ? out[out.size() / 2] : out[0];
		probe.pos += 1e-9;  // a distinct new position
		const int64_t before = (int64_t)u.live();
		const size_t r = u.quadInsert(probe);
		auto t3 = std::chrono::steady_clock::now();
		u.quadErase(r);
		auto t4 = std::chrono::steady_clock::now();
		live = u.live();
		buildMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
		exportMs = std::chrono::duration<double, std::milli>(t2 - t1).count();
		insMs = std::chrono::duration<double, std::milli>(t3 - t2).count();
		eraMs = std::chrono::duration<double, std::milli>(t4 - t3).count();
		return (int64_t)live == before;
	}

	WarmInfo testWarmInfo() const {
		WarmInfo w{};
		w.haveFile = haveFile;
		w.units = units.size();
		{   // v7: one hot set — warm = hot-but-not-open, open = hot+open
			size_t warm = 0, open = 0;
			for (const Unit& u : units) {
				if (u.open) ++open;
				else if (u.warm) ++warm;
			}
			w.warm = warm;
			w.open = open;
			(void)hotCount;
		}
		if (!units.empty()) {
			w.u0Count = units[0].noteCount;
			w.u0Warm = units[0].warm;
			w.u0IsFvc5 = units[0].imageIsFvc5;
			w.u0ImageBytes = units[0].image.size();
		}
		return w;
	}

	// TEST HOOK: every unit's start key must be the key of its FIRST note in
	// the CURRENT router domain, and the keys must never go backward. Note
	// reads do not use these keys, so a stale key is invisible to them — but
	// every position query routes through it, and the note system's whole
	// render window is two position queries.
	bool testRouterKeysOk() {
		uint64_t prev = 0;
		bool havePrev = false;
		for (size_t ui = 0; ui < units.size(); ++ui) {
			Unit& u = units[ui];
			if (u.size() == 0) continue;
			double p = 0.0;
			if (u.open) p = u.note(0).pos;
			else if (u.imageIsFvc5 && haveFile) {
				// Cheap first-note read: no full segment decode (the path
				// adoptCold uses to re-key after a load).
				ChartNote first;
				if (!fvc5_firstNote(fileParsed, u.segIndex, first)) return false;
				p = first.pos;
			}
			else {
				if (!ensureWarm(ui)) return false;
				p = u.note(0).pos;
			}
			const uint64_t k = chart_keyOfPos(p);
			if (k != u.startKey) return false;
			if (havePrev && k < prev) return false;
			prev = k;
			havePrev = true;
		}
		return true;
	}
};

// v6 leaf-direct decode: directory shard-header constants are applied on
// the pull (same as the flat path); no flat vector<ChartNote> is built.
template <typename UnitT>
static bool fvc5_decodeSegLeaf(const Fvc5Parsed& P, size_t si, UnitT& u) {
	Fvc5Decoder dec;
	if (!fvc5_segDecoder(P, si, dec)) return false;
	const Fvc5Parsed::Dir& d = P.dir[si];
	const bool ok = u.quadLoadPull((size_t)d.notes, [&](ChartNote& nn) -> bool {
		return fvc5_pullConst(d, dec, nn);
	});
	return ok && dec.consumedAll() && u.live() == d.notes;
}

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
	// lanes, and the FVC5 codec preserves them losslessly.
public:   // v6: pure helper — public so tooling/tests can pack notes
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

	// ---- v6 SAX note walk: one state machine for both JSON flavors ----
	// VSlice: chart.notes.<diff>[ {t, d, l} ... ]
	// Psych:  song.notes[ {sectionNotes: [[t, lane, sus] ...], ... } ]
	// Fires noteFn(t_ms, lane, sustain_ms, mustHit) per note in FILE
	// order; consumers sort what they keep. State = one frame per open
	// container (explicit stack, no path-string archaeology).
	struct JsonNoteWalk {
		using NoteFn = void(*)(void* ud, double t, int lane, double sus, bool mustHit);
		void* ud = nullptr;
		NoteFn noteFn = nullptr;
		bool psychSemantics = false;
		bool psychV1 = false;

		enum class FrameType { Obj, Arr };
		struct Frame {
			FrameType type = FrameType::Obj;
			bool inChartNotes = false;   // VSlice: array under chart.notes
			bool inChartNotesObj = false; // VSlice: the chart.notes OBJECT (diff map)
			bool inNoteObj = false;       // VSlice: object inside a diff array
			bool inSongNotes = false;     // Psych: array under song.notes
			bool inSectNotes = false;     // Psych: array that IS sectionNotes
			bool inNoteElems = false;     // Psych: array inside sectionNotes
			bool inSectObj = false;       // Psych: object inside song.notes
			bool keyIsT = false, keyIsD = false, keyIsL = false;
			bool keyIsMustHit = false;
			int noteElem = 0;
		};
		std::vector<Frame> st;
		bool pendSectNotes = false, pendSongNotes = false, pendChartNotes = false;
		double t = 0.0, l = 0.0;
		int d = 0;
		bool haveT = false, haveD = false;
		double p_t = 0.0, p_sus = 0.0;
		int p_lane = 0;
		bool mustHit = true;
		bool anyNote = false;

		void fire() {
			if (!noteFn) return;
			if (psychSemantics) {
				if (p_lane >= 0) { noteFn(ud, p_t, p_lane, p_sus, mustHit); anyNote = true; }
			}
			else if (haveT && haveD) { noteFn(ud, t, d, l, true); anyNote = true; }
		}
	};

	struct JsonSaxHandler {
		typedef rapidjson::SizeType SizeType;
		JsonNoteWalk* W = nullptr;
		bool Null() { return true; }
		bool Bool(bool v) {
			if (!W->st.empty() && W->st.back().keyIsMustHit) W->mustHit = v;
			return true;
		}
		bool Int(int v) { return num((double)v); }
		bool Uint(unsigned v) { return num((double)v); }
		bool Int64(int64_t v) { return num((double)v); }
		bool Uint64(uint64_t v) { return num((double)v); }
		bool Double(double v) { return num(v); }
		bool RawNumber(const char*, SizeType, bool) { return true; }
		bool String(const char*, SizeType, bool) { return true; }
		bool StartObject() {
			JsonNoteWalk::Frame f;
			f.type = JsonNoteWalk::FrameType::Obj;
			if (!W->psychSemantics && inDiffArr()) f.inNoteObj = true;
			if (W->psychSemantics && inSongNotesArr()) f.inSectObj = true;
			// chart.notes VALUE is an OBJECT: every array inside it is a
			// diff array (easy/hard/...), so the object frame inherits the
			// chart-notes flag the Key set
			if (W->pendChartNotes && !W->psychSemantics) {
				f.inChartNotesObj = true;
				W->pendChartNotes = false;
			}
			W->st.push_back(f);
			if (f.inNoteObj) { W->haveT = W->haveD = false; W->t = W->l = 0.0; W->d = 0; }
			return true;
		}
		bool Key(const char* s, SizeType len, bool) {
			if (W->st.empty()) return true;
			JsonNoteWalk::Frame& f = W->st.back();
			f.keyIsT = len == 1 && s[0] == 't';
			f.keyIsD = len == 1 && s[0] == 'd';
			f.keyIsL = len == 1 && s[0] == 'l';
			f.keyIsMustHit = len == 14 && std::memcmp(s, "mustHitSection", 14) == 0;
			if (len == 12 && std::memcmp(s, "sectionNotes", 12) == 0) W->pendSectNotes = true;
			if (len == 5 && std::memcmp(s, "notes", 5) == 0) {
				if (W->psychSemantics) W->pendSongNotes = true;
				else W->pendChartNotes = true;   // chart.notes OBJECT (diff map)
			}
			return true;
		}
		bool EndObject(SizeType) {
			if (!W->st.empty()) {
				if (W->st.back().inNoteObj) W->fire();   // VSlice note done
				if (W->st.back().inSectObj) W->mustHit = true;   // section default
				W->st.pop_back();
			}
			return true;
		}
		bool StartArray() {
			JsonNoteWalk::Frame f;
			f.type = JsonNoteWalk::FrameType::Arr;
			if (W->pendSectNotes) { f.inSectNotes = true; W->pendSectNotes = false; }
			if (W->pendSongNotes) { f.inSongNotes = true; W->pendSongNotes = false; }
			if (W->pendChartNotes) { f.inChartNotes = true; W->pendChartNotes = false; }
			// array directly inside the chart.notes object = a diff array
			if (!W->st.empty() && W->st.back().inChartNotesObj) f.inChartNotes = true;
			if (W->psychSemantics) {
				bool insideSect = false;
				for (const JsonNoteWalk::Frame& e : W->st)
					if (e.type == JsonNoteWalk::FrameType::Arr && e.inSectNotes) { insideSect = true; break; }
				if (insideSect) {
					f.inNoteElems = true;
					f.noteElem = 0;
					W->p_t = W->p_sus = 0.0;
					W->p_lane = 0;
				}
			}
			W->st.push_back(f);
			return true;
		}
		bool EndArray(SizeType) {
			if (!W->st.empty()) {
				if (W->st.back().inNoteElems && W->st.back().noteElem >= 2)
					W->fire();   // Psych note done
				W->st.pop_back();
			}
			return true;
		}
	private:
		bool inDiffArr() const {
			for (const JsonNoteWalk::Frame& e : W->st)
				if (e.type == JsonNoteWalk::FrameType::Arr && e.inChartNotes) return true;
			return false;
		}
		bool inSongNotesArr() const {
			for (const JsonNoteWalk::Frame& e : W->st)
				if (e.type == JsonNoteWalk::FrameType::Arr && e.inSongNotes) return true;
			return false;
		}
		bool num(double v) {
			if (W->st.empty()) return true;
			JsonNoteWalk::Frame& f = W->st.back();
			if (f.type == JsonNoteWalk::FrameType::Obj && f.inNoteObj) {
				if (f.keyIsT) { W->t = v; W->haveT = true; }
				else if (f.keyIsD) { W->d = (int)v; W->haveD = true; }
				else if (f.keyIsL) W->l = v;
			}
			else if (f.type == JsonNoteWalk::FrameType::Arr && f.inNoteElems) {
				switch (f.noteElem) {
				case 0: W->p_t = v; break;
				case 1: W->p_lane = (int)v; break;
				case 2: W->p_sus = v; break;
				}
				++f.noteElem;
			}
			return true;
		}
	};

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

		// v6: no collected[] vector — the notes stream through three SAX
		// passes (census, grid, encode) and only ONE planner segment is
		// ever resident (~240K notes worst case). The chart file is
		// created from the first decoded segment and grows from there.
		size_t writeIndex = 0;
		ChartNote currentNote;

		// ---- shared SAX machinery for the three passes ----
		struct PassCtx {
			ChartFileReader* self = nullptr;
			int totalColumns = 4;
			bool isVSlice = false, isPsychV1 = false;
		};
		auto makeWalk = [&](void* ud, JsonNoteWalk::NoteFn fn, bool psych) {
			JsonNoteWalk w;
			w.ud = ud;
			w.noteFn = fn;
			w.psychSemantics = psych;
			w.psychV1 = isPsychV1;
			return w;
		};
		auto runSax = [&](JsonNoteWalk& w) {
			JsonSaxHandler h;
			h.W = &w;
			std::ifstream s(jsonPath);
			rapidjson::IStreamWrapper sw(s);
			rapidjson::Reader reader;
			reader.Parse(sw, h);
		};

		// ---- PASS 1: census (kinds, durDict freq, maxAbs, scale need) ----
		struct Census {
			PassCtx ctx;
			std::unordered_map<uint64_t, uint32_t> kindFreq;
			std::unordered_map<uint64_t, uint32_t> durFreq;
			double maxAbs = 0.0;
			int scaleNeed = 0;
			uint64_t total = 0;
			static void note(void* ud, double t, int lane, double sus, bool mustHit) {
				Census* c = (Census*)ud;
				ChartNote cn;
				if (c->ctx.isVSlice) {
					if (!c->ctx.self->writeNote(cn, t, lane, sus, true, false, true, c->ctx.totalColumns)) return;
				}
				else {
					if (!c->ctx.self->writeNote(cn, t, lane, sus, mustHit, c->ctx.isPsychV1, false, c->ctx.totalColumns)) return;
				}
				++c->total;
				const double a = cn.pos < 0 ? -cn.pos : cn.pos;
				if (a > c->maxAbs) c->maxAbs = a;
				++c->kindFreq[chart_kindOf(cn)];
				if (cn.dur > 0.0) ++c->durFreq[fvc5_dbits(cn.dur)];
				if (cn.pos != 0.0) {
					int e;
					std::frexp(cn.pos, &e);
					const int exactNeed = 53 - e;   // mantissa + implicit bit
					if (exactNeed > c->scaleNeed) c->scaleNeed = exactNeed;
				}
			}
		};
		Census census;
		census.ctx.self = this;
		census.ctx.totalColumns = totalColumns;
		census.ctx.isVSlice = isVSlice;
		census.ctx.isPsychV1 = isPsychV1;
		{
			JsonNoteWalk w = makeWalk(&census, &Census::note, isPsych);
			runSax(w);
		}
		if (census.total == 0) {
			out.close();
			std::remove(fvcPath.c_str());
			return;
		}
		// E: same rule as fvc5_pick_scale (need capped by 62 - log2(maxAbs))
		int E = census.scaleNeed;
		{
			double m = census.maxAbs > 0 ? census.maxAbs : 1.0;
			int c = 0;
			std::frexp(m, &c);
			const int safe = 62 - c;
			if (E > safe) E = safe;
			if (E < 0) E = 0;
		}
		// kinds table: sorted distinct words
		std::vector<uint64_t> kinds;
		kinds.reserve(census.kindFreq.size());
		for (auto& kv : census.kindFreq) kinds.push_back(kv.first);
		std::sort(kinds.begin(), kinds.end());
		// durDict: frequency-ordered distinct sustain bit patterns
		std::vector<std::pair<uint32_t, uint64_t>> dv;
		dv.reserve(census.durFreq.size());
		for (auto& kv : census.durFreq) dv.emplace_back(kv.second, kv.first);
		std::sort(dv.begin(), dv.end(), [](const auto& a, const auto& b) {
			if (a.first != b.first) return a.first > b.first;
			return a.second < b.second;
		});
		std::vector<double> durDict;
		durDict.reserve(std::min(dv.size(), FVC5_DICT_MAX));
		for (size_t i = 0; i < dv.size() && i < FVC5_DICT_MAX; ++i)
			durDict.push_back(fvc5_dbits(dv[i].second));

		// ---- PASS 2: grid gcd + residue over every position ----
		struct GridPass {
			PassCtx ctx;
			int E = 0;
			double scale = 1.0;
			uint64_t G = 0;
			int64_t prevK = 0;
			bool first = true;
			double firstPos = 0.0;
			bool haveFirst = false;
			static void note(void* ud, double t, int lane, double sus, bool mustHit) {
				GridPass* g = (GridPass*)ud;
				ChartNote cn;
				if (g->ctx.isVSlice) {
					if (!g->ctx.self->writeNote(cn, t, lane, sus, true, false, true, g->ctx.totalColumns)) return;
				}
				else {
					if (!g->ctx.self->writeNote(cn, t, lane, sus, mustHit, g->ctx.isPsychV1, false, g->ctx.totalColumns)) return;
				}
				const int64_t k = fvc5_kof(cn.pos, g->scale);
				if (g->first) {
					g->first = false;
					g->firstPos = cn.pos;
					g->haveFirst = true;
					g->prevK = k;
					return;
				}
				const uint64_t d = (uint64_t)(k > g->prevK ? k - g->prevK : g->prevK - k);
				if (d) {
					uint64_t a = g->G, b = d;
					while (b) { const uint64_t x = a % b; a = b; b = x; }
					g->G = a;
				}
				g->prevK = k;
			}
		};
		uint64_t gridG = 1;
		int64_t gridR = 0;
		{
			GridPass gp;
			gp.ctx.self = this;
			gp.ctx.totalColumns = totalColumns;
			gp.ctx.isVSlice = isVSlice;
			gp.ctx.isPsychV1 = isPsychV1;
			gp.E = E;
			gp.scale = std::ldexp(1.0, E);
			JsonNoteWalk w = makeWalk(&gp, &GridPass::note, isPsych);
			runSax(w);
			gridG = gp.G ? gp.G : 1;
			if (gp.haveFirst)
				gridR = fvc5_kof(gp.firstPos, std::ldexp(1.0, E)) % (int64_t)gridG;
		}

		// ---- PASS 3: stream-encode SHARD by SHARD (v7) ----
		// The window buffers ONE shard (note budget / span cap / gap rules
		// — the same rules snapshotTo packs with), sorts it with the same
		// radix the whole-chart path used, hands it to the streaming
		// encoder, and drops it. Peak RAM = one ~4K-note shard (~96 KB
		// flat) + the compressed images (~0.02 B/note).
		struct StreamWindow {
			PassCtx ctx;
			Fvc5File::StreamEncoder* enc = nullptr;
			double scale = 1.0;
			std::vector<ChartNote> notes;      // the resident buffer
			uint64_t winNotes = 0;

			// flush: sort the absorbed notes, then emit them as 0.5s/
			// target-sized POSITION-DISJOINT pieces. Every piece is a
			// contiguous run of the sorted list, so no two pieces share
			// the timeline — routing (findUnitByPos) stays exact whatever
			// order the JSON arrived in.
			void flush() {
				if (notes.empty()) return;
				radix_sort_notes_inplace(notes.data(), notes.size());
				const size_t n = notes.size();
				// local density over the whole window picks the target
				// span (the same rule PASS 3 applies live)
				const double spanSec = n ? notes[n - 1].pos - notes[0].pos : 0.0;
				double target = ShardedNoteStore::SHARD_SEC_MAX;
				if (spanSec > 1e-9) {
					const double density = (double)n / spanSec;
					target = ShardedNoteStore::SHARD_NOTE_BUDGET / density;
					if (target < ShardedNoteStore::SHARD_SEC_MIN) target = ShardedNoteStore::SHARD_SEC_MIN;
					if (target > ShardedNoteStore::SHARD_SEC_MAX) target = ShardedNoteStore::SHARD_SEC_MAX;
				}
				size_t beg = 0;
				while (beg < n) {
					size_t end = beg + 1;
					while (end < n) {
						if (notes[end].pos - notes[beg].pos > target) break;
						if (end - beg >= ShardedNoteStore::SHARD_NOTE_BUDGET) break;
						++end;
					}
					enc->encodeSegment(notes.data() + beg, end - beg,
						fvc5_kof(notes[beg].pos, scale));
					beg = end;
				}
				notes.clear();
				winNotes = 0;
			}
			void add(const ChartNote& cn) {
				notes.push_back(cn);
				++winNotes;
				// ABSORB only: shuffled arrivals (overlapping Psych
				// sections, VSlice difficulties re-walking the timeline)
				// must never close a window mid-region — the flush split
				// applies the sizing rules on the sorted notes instead.
				// the absorb cap (64K notes) bounds RAM; the flush split
				// keeps shards position-disjoint (shuffle-safe)
				if (winNotes >= 64 * 1024) flush();
			}
			static void note(void* ud, double t, int lane, double sus, bool mustHit) {
				StreamWindow* w = (StreamWindow*)ud;
				ChartNote cn;
				if (w->ctx.isVSlice) {
					if (!w->ctx.self->writeNote(cn, t, lane, sus, true, false, true, w->ctx.totalColumns)) return;
				}
				else {
					if (!w->ctx.self->writeNote(cn, t, lane, sus, mustHit, w->ctx.isPsychV1, false, w->ctx.totalColumns)) return;
				}
				w->add(cn);
			}
		};
		Fvc5File::StreamEncoder enc;
		enc.init(std::move(kinds), std::move(durDict), E, gridG, gridR);
		{
			StreamWindow win;
			win.ctx.self = this;
			win.ctx.totalColumns = totalColumns;
			win.ctx.isVSlice = isVSlice;
			win.ctx.isPsychV1 = isPsychV1;
			win.enc = &enc;
			// v8: no key span — the window rules are seconds-based
			win.scale = std::ldexp(1.0, E);
			JsonNoteWalk w = makeWalk(&win, &StreamWindow::note, isPsych);
			runSax(w);
			win.flush();   // final segment
		}
		const std::vector<uint8_t> file = enc.finish();
		out.write(reinterpret_cast<const char*>(file.data()), (std::streamsize)file.size());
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
#endif // transpiler-only members end here; loadFromFvc always compiles
	// (open() calls it even in CHART_FILE_NO_TRANSPILER builds)

	bool loadFromFvc(const char* path) {
		std::ifstream in(path, std::ios::binary | std::ios::ate);
		if (!in) {
			return false;
		}
		const std::streamsize fileSize = in.tellg();
		if (fileSize < 0) return false;
		in.seekg(0, std::ios::beg);

		char magic[4] = { 0, 0, 0, 0 };
		if (fileSize >= 4) {
			in.read(reinterpret_cast<char*>(&magic), 4);
			in.seekg(0, std::ios::beg);
		}

		// ---- FVC5 (v4 era): 24-byte records, trained-state codec ----
		if (std::memcmp(magic, "FVC5", 4) == 0) {
			std::vector<uint8_t> fileBytes((size_t)fileSize);
			in.read(reinterpret_cast<char*>(fileBytes.data()), fileSize);
			if (in.gcount() != fileSize) return false;
			in.close();
			Fvc5Parsed P;
			if (!fvc5_parse(fileBytes.data(), fileBytes.size(), P)) {
				return false;
			}
			// adopt the file's dyadic grid as the router domain
			CHART_E = P.hdr.scaleExp;
			CHART_GRID_G = P.gridG;
			CHART_GRID_R = P.gridR;
			// v4.1 COLD LOAD: keep the file bytes + parsed view; each
			// unit carries its OWN segment image undecoded (the
			// recompressed RAM form, 0.107 B/note) and decodes flat on
			// first read (ensureWarm). No eager decode, no CU24 copies.
			std::vector<ShardedNoteStore::Segment> loadedSegments;
			loadedSegments.reserve(P.dir.size());
			{
				const uint8_t* ip = P.images;
				for (const auto& d : P.dir) {
					ShardedNoteStore::Segment seg;
					seg.startKey = (uint64_t)(d.startK * (int64_t)P.gridG + P.gridR);
					seg.noteCount = d.notes;
					seg.startNote = d.startNote;   // v7 routing list
					seg.image.assign(ip, ip + d.bytes);
					seg.imageIsFvc5 = true;   // raw shard image (v7: shard=segment)
					seg.segIndex = (uint32_t)(&d - P.dir.data());
					loadedSegments.push_back(std::move(seg));
					ip += d.bytes;
				}
			}
			std::unique_lock<std::shared_mutex> lk(dataMutex);   // writer: exclusive
			store.adoptCold(std::move(fileBytes), P, std::move(loadedSegments));
			return true;
		}

		// v4.2: legacy FVC3/FVC4 support removed — FVC5-only loader.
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
#endif // transpiler-only members end (generateHeaderOnly above)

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
					if (fvcHead.read(magic, 4) && fvcHead.gcount() == 4)
						fvcIsCurrent = (std::memcmp(magic, "FVC5", 4) == 0);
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

		if (!loadFromFvc(filename.c_str())) return false;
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