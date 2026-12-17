#include <fstream>
#include <cmath>
#include <new>
#include <utility>
#include <vector>
#include <string>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <mutex>
#include <shared_mutex>
#include <algorithm>
#include <iterator>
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
#include "./include/rapidjson/memorystream.h"
#include "./include/rapidjson/ostreamwrapper.h"
#include "./include/rapidjson/prettywriter.h"
#include "./include/rapidjson/error/en.h"
#endif

// FVC6: time-sharded, structure-of-arrays chart format. The core keeps
// the same 24-byte ChartNote record and public API; only the on-disk
// codec and the closed-shard image change.
#include "./fvc6/fvc6.h"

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
using ChartNote = fvc6::Note;
static_assert(sizeof(ChartNote) == 24, "ChartNote is three 64-bit lanes (pos|dur|kind)");
static_assert(sizeof(ChartNote) % 8 == 0, "ChartNote stays 8-byte aligned for SIMD loads");

static inline uint64_t chart_kindOf(const ChartNote& n) {
	return ((uint64_t)n.idx << 32) | (uint64_t)n.kindLo;
}
static inline uint32_t chart_typeOf(const ChartNote& n) { return fvc6::typeOf(n); }
static inline uint32_t chart_laneOf(const ChartNote& n) { return fvc6::laneOf(n); }
static inline ChartNote packNote(double position, double duration, uint32_t index,
	uint32_t type, uint32_t lane) {
	return fvc6::makeNote(position, duration, index, type, lane);
}
// Stored lane clamped the same way the Haxe editor does. strumlineCount <= 0
// means "raw lane"; <= 1 folds every lane to 0.
static inline uint32_t chart_effective_lane(uint32_t lane, int32_t strumlineCount) {
	if (strumlineCount <= 0) return lane;
	if (strumlineCount <= 1) return 0;
	if ((int32_t)lane >= strumlineCount) lane = (uint32_t)(strumlineCount - 1);
	return lane;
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
	// Literally 1 s worth of router keys. FVC6 shards are constant
	// 1-second buckets (floor(pos)) in both the file codec and the store.
	const double scaled = fvc6::kShardSeconds * std::ldexp(1.0, CHART_E);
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
// encode and 25% of decode for 0.15% of file bytes). Per-segment images encode/decode on a 2/4-thread pool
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
		h.ver = 6;   // 64-bit count + no train state + no hash trailer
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
			std::sort(dir.begin(), dir.end(), [](const Entry& a, const Entry& b) {
				return a.startK < b.startK;
			});
			std::vector<uint8_t> dirBlob;
			fvc5_putu(dirBlob, (uint64_t)dir.size());
			int64_t prevStart = 0;
			for (const Entry& e : dir) {
				fvc5_puti(dirBlob, e.startK - prevStart);
				prevStart = e.startK;
				fvc5_putu(dirBlob, e.notes);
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
			h.ver = 6;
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
	if (P.hdr.ver < 3 || P.hdr.ver > 6) return false;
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

struct ChartSegShard { uint64_t startKey; uint64_t noteCount; bool modified; };
struct ChartSegRange {
	size_t firstShard = 0, lastShard = 0;
	uint64_t startKey = 0;
	uint64_t noteCount = 0;
	bool dirty = false;
};

static std::vector<ChartSegRange> chart_plan_segments(const std::vector<ChartSegShard>& sh,
	uint64_t shardTicks, size_t minShards, size_t maxShards, uint32_t noteBudget) {
	std::vector<ChartSegRange> plan;
	for (size_t si = 0; si < sh.size(); ++si) {
		bool startNew = plan.empty();
		if (!startNew) {
			const ChartSegRange& b = plan.back();
			const size_t cnt = b.lastShard - b.firstShard + 1;
			const uint64_t gapTicks = sh[si].startKey - sh[si - 1].startKey;
			const bool gapped = gapTicks > shardTicks * (uint64_t)maxShards;
			startNew = (cnt >= maxShards)
				|| (cnt >= minShards && b.noteCount >= noteBudget)
				|| gapped;
			if (startNew && !gapped && si + 1 == sh.size() && cnt < maxShards)
				startNew = false;
		}
		if (startNew) {
			ChartSegRange r;
			r.firstShard = si;
			r.lastShard = si;
			r.startKey = sh[si].startKey;
			plan.push_back(r);
		}
		else {
			plan.back().lastShard = si;
		}
		plan.back().noteCount += sh[si].noteCount;
		if (sh[si].modified) plan.back().dirty = true;
	}
	return plan;
}

// ---- shard image: the 24-byte records verbatim + 8-byte count/hash ----
// LRU close/reopen is the hot path (a shard scrolls out of the render
// window and back): a raw mirror round-trips at memcpy speed with zero
// model math, and the whole-file FVC5/FVC6 compression happens at save time.
#pragma pack(push, 1)
struct ChartShardImageHeader {
	char     magic[4];      // "CU24"
	uint64_t noteCount;
	uint64_t hash;          // FNV over the raw records
};
#pragma pack(pop)
static_assert(sizeof(ChartShardImageHeader) == 20, "shard image header is 20 bytes (64-bit count)");

// FNV over the 24-byte records, one 64-bit word per mix. CU24 images live in
// RAM only (they are re-encoded on close), so the formula is free to change;
// encode and decode share it.
static inline uint64_t chart_records_hash(const ChartNote* n, size_t count) {
	uint64_t h = 0xcbf29ce484222325ull;
	for (size_t i = 0; i < count; ++i) {
		uint64_t w[3];
		std::memcpy(w, &n[i], sizeof(w));
		for (int k = 0; k < 3; ++k) { h ^= w[k]; h *= 0x100000001b3ull; }
	}
	return h;
}

static std::vector<uint8_t> chart_encode_shard_image(const std::vector<ChartNote>& notes) {
	std::vector<uint8_t> out;
	if (notes.size() <= fvc6::kMaxShardNotes) {
		fvc6::encodeShard(notes.data(), notes.size(), out);
	}
	else {
		fvc6::encodeFile(notes.data(), notes.size(), out, fvc6::encodeThreads());
	}
	return out;
}

// decode a shard image back into notes (false = corrupt). New images are
// one FVC6 shard (or a small FVC6 file when a shard grew past 65,535
// notes); the old CU24 raw mirror is still accepted for in-RAM images
// written by an older build.
static bool chart_decode_shard_image(const uint8_t* data, size_t size, std::vector<ChartNote>& out) {
	if (!data || size < 4) return false;
	if (std::memcmp(data, "FVC6", 4) == 0) {
		struct CollectCtx { std::vector<ChartNote>* out; };
		auto visit = [](const fvc6::Note* notes, size_t count, uint32_t, void* user) -> bool {
			CollectCtx* c = (CollectCtx*)user;
			c->out->insert(c->out->end(), notes, notes + count);
			return true;
		};
		fvc6::ParsedFile pf;
		if (!fvc6::parseFile(data, size, pf)) {
			out.clear();
			return false;
		}
		out.clear();
		if (pf.hdr.noteCount > (uint64_t)(SIZE_MAX / sizeof(ChartNote))) return false;
		out.reserve((size_t)pf.hdr.noteCount);
		CollectCtx ctx{ &out };
		if (fvc6::decodeFileStream(pf, data, size, visit, &ctx)) return true;
		out.clear();
		return false;
	}
	if (std::memcmp(data, "F6S6", 4) == 0 || std::memcmp(data, "F6S5", 4) == 0
			|| std::memcmp(data, "F6S4", 4) == 0 || std::memcmp(data, "F6S3", 4) == 0)
		return fvc6::decodeShard(data, size, out);
	if (std::memcmp(data, "CU24", 4) == 0) {
		if (size < sizeof(ChartShardImageHeader)) return false;
		ChartShardImageHeader h;
		std::memcpy(&h, data, sizeof(h));
		if ((size - sizeof(h)) % sizeof(ChartNote) != 0) return false;
		const size_t n = (size - sizeof(h)) / sizeof(ChartNote);
		if ((uint64_t)n != h.noteCount) return false;
		const uint8_t* raw = data + sizeof(h);
		if (chart_records_hash(reinterpret_cast<const ChartNote*>(raw), n) != h.hash) return false;
		out.resize(n);
		if (n) std::memcpy(out.data(), raw, n * sizeof(ChartNote));
		return true;
	}
	return false;
}

// v6 leaf-direct: decode ONE segment straight into a store unit's
// compact leaves (template on the unit type: ShardedNoteStore::Unit is
// private, so the free function DEDUCES it instead of naming it).
// Definition lives after the store (hunk Fb2).
template <typename UnitT>
static bool fvc5_decodeSegLeaf(const Fvc5Parsed& P, size_t si, UnitT& u);

// Allocator for leaf field arrays. resize() default-inserts elements without
// zeroing them: every leaf array is fully written by the decoder (or by a
// push/assign path) before any reader can see it. This removes a full
// zero-fill pass over the leaf arrays on cold shard decode.
template <class T>
struct ChartNoInitAlloc {
	using value_type = T;
	using propagate_on_container_move_assignment = std::true_type;
	using is_always_equal = std::true_type;
	template <class U> struct rebind { using other = ChartNoInitAlloc<U>; };
	ChartNoInitAlloc() noexcept = default;
	template <class U> ChartNoInitAlloc(const ChartNoInitAlloc<U>&) noexcept {}
	T* allocate(size_t n) {
		if (n > (size_t)-1 / sizeof(T)) throw std::bad_alloc();
		return static_cast<T*>(::operator new(n * sizeof(T)));
	}
	void deallocate(T* p, size_t) noexcept { ::operator delete(p); }
	template <class U, class... Args>
	void construct(U* p, Args&&... args) {
		if constexpr (sizeof...(Args) == 0) ::new((void*)p) U;
		else ::new((void*)p) U(std::forward<Args>(args)...);
	}
	template <class U> void destroy(U* p) noexcept { p->~U(); }
	template <class U> bool operator==(const ChartNoInitAlloc<U>&) const noexcept { return true; }
	template <class U> bool operator!=(const ChartNoInitAlloc<U>&) const noexcept { return false; }
};
template <class T> using ChartRawVec = std::vector<T, ChartNoInitAlloc<T>>;

class ShardedNoteStore {
public:
	// Constant FVC6 shard width: 1 second, aligned to floor(pos).
	static constexpr double SHARD_SPAN_SECONDS = fvc6::kShardSeconds;
	static inline uint64_t SHARD_TICKS() { return chart_shardSpan(); }
	static constexpr size_t OPEN_SHARD_BUDGET = 256;
	// F17: the LRU used to bound ONLY the number of open shards. Segment
	// packing is density-driven (the planner's note budget is an early-
	// close hint, not a cap), so a chart like the 2.36M-note/90s fvc —
	// 159 segments x ~14.8k notes each — never reaches 256 open shards:
	// nothing ever closed and the WHOLE chart materialized in RAM (147 MB
	// steady-state for a 1.96s render window). A note-count budget bounds
	// memory by notes regardless of how the on-disk segments were packed.
	// The v4 record is 24 B and the HLQT leaf stores exactly that record:
	// no 16 B key/tie copy and no second 24 B flat cache for open units.
	// 512K notes ~= 12 MB worst case (the old keyed+flat form was ~64 B).
	// It must hold MORE THAN ONE unit of a dense chart: the 2.36M-note
	// spam chart packs ~131K notes per segment, and the ~1.6 s render
	// window can span a segment boundary. A 256K cap held only one such
	// segment, so every judgement read alternated units and re-decoded
	// a 131K-note segment — the notes stalled and jumped. 512K holds
	// 3-4 of those segments while still halving the old worst case.
	static constexpr size_t OPEN_NOTE_BUDGET = 512 * 1024;
	// Editor budget: the editor HOVERS notes constantly, so the segments
	// around the playhead must stay decoded while the cursor moves. A
	// segment of a dense chart is up to ~261K notes; 2M notes ~= 48 MB at
	// 24 B/note and holds the whole visible window of even a spam chart.
	static constexpr size_t EDITOR_WARM_NOTE_BUDGET = 2 * 1024 * 1024;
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
		bool imageIsFvc5 = false;  // v4.1: image is a raw FVC5 segment image
		bool fromFile = false;     // FVC6: shard lives in the loaded file
		uint32_t segIndex = 0;     // which segment/shard of the loaded file
		std::vector<uint8_t> image; // FVC5-segment / FVC6-shard / raw-24B image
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
		bool open = false;    // quad tree built (structural edits territory)
		bool dirty = false;
		bool warm = false;    // v6: compact-LEAF cache materialized (read form)
		// judge/hit are sized for the current live order. Gameplay allocates
		// them WITHOUT building the tree (see ensureBits): a dense spam
		// segment is ~131K notes, and even the 24 B/note tree would cost
		// ~3 MB per shard just to read one judgement bit.
		bool judgeReady = false;
		bool imageIsFvc5 = false; // image is a raw FVC5 SEGMENT image
		bool fromFile = false;    // FVC6: shard lives in the loaded file
		uint32_t segIndex = 0;   // which segment/shard of the loaded file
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
			ChartRawVec<double> pos;      // 8 B, always present
			ChartRawVec<double> dur;      // 8 B, only when !durConst()
			ChartRawVec<uint32_t> idx;    // 4 B, only when !idxConst()
			ChartRawVec<uint32_t> type;   // 4 B, only when !typeConst()
			ChartRawVec<uint8_t> lane;    // 1 B, only when !laneConst()
			size_t lazyCount = 0;         // >0: fused leaf not materialized yet
			double lazyFirstPos = 0.0;
			double lazyLastPos = 0.0;
		};
		struct LazyRun { uint64_t start; uint64_t len; double dur; };
		bool lazyFused = false;
		size_t lazyN = 0;
		int64_t lazyTick0 = 0;
		int64_t lazyGap = 0;
		uint32_t lazyTypeKind = 0;
		double lazyBasePos = 0.0;
		double lazyEndPos = 0.0;
		std::vector<uint8_t> lazyIdx;
		std::vector<uint8_t> lazyLane;
		std::vector<LazyRun> lazyRuns;
		std::vector<Leaf> leaves;
		mutable std::vector<size_t> prefix;   // prefix[i] = notes in leaves[0..i)
		mutable bool prefixDirty = true;
		size_t liveCount = 0;
		// In-flight leaf for push/pull bulk loading (one leaf, not a flat copy).
		Leaf qbLeaf;
		size_t qbTotal = 0;
		size_t qbTaken = 0;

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

		size_t leafCount(const Leaf& lf) const { return lf.lazyCount ? lf.lazyCount : lf.pos.size(); }
		double leafPos(const Leaf& lf, size_t i) const { return (i == 0 && lf.lazyCount) ? lf.lazyFirstPos : lf.pos[i]; }
		double leafLastPos(const Leaf& lf) const { return lf.lazyCount ? lf.lazyLastPos : lf.pos[lf.pos.size() - 1]; }
		int64_t lazyTickAt(size_t at) const {
			return lazyTick0 + (int64_t)((uint64_t)at * (uint64_t)lazyGap);
		}
		double lazyPosAt(size_t li, size_t i) const {
			return fvc6::posOfTick(lazyTickAt(li * HLQT_LEAF_CAP + i));
		}
		double leafPosAt(size_t li, size_t i) const {
			const Leaf& lf = leaves[li];
			return lf.lazyCount ? lazyPosAt(li, i) : lf.pos[i];
		}
		size_t lazyRunIndex(size_t at) const {
			size_t lo = 0, hi = lazyRuns.size();
			while (lo < hi) {
				const size_t mid = lo + (hi - lo) / 2;
				const LazyRun& r = lazyRuns[mid];
				if (r.start + r.len <= at) lo = mid + 1;
				else hi = mid;
			}
			return lo;
		}
		double lazyDurAt(size_t at) const {
			const size_t ri = lazyRunIndex(at);
			return ri < lazyRuns.size() ? lazyRuns[ri].dur : 0.0;
		}
		ChartNote lazyNoteAt(size_t li, size_t i) const {
			const size_t at = li * HLQT_LEAF_CAP + i;
			ChartNote n;
			n.pos = fvc6::posOfTick(lazyTickAt(at));
			n.dur = lazyDurAt(at);
			n.idx = idxConst() ? constIdx : (uint32_t)lazyIdx[at];
			const uint32_t la = laneConst() ? constLane : (uint32_t)lazyLane[at];
			n.kindLo = lazyTypeKind | (la & 0xFFu);
			return n;
		}
		// Compact index/lane plane access for one leaf. Lazy leaves read the
		// shard's byte planes directly; constant fields read from the header.
		struct LeafPlanes {
			const uint8_t* lanes = nullptr;
			const uint32_t* idx32 = nullptr;
			const uint8_t* idx8 = nullptr;
			size_t base = 0;
			uint32_t idxAt(size_t i) const {
				return idx32 ? idx32[i] : (uint32_t)idx8[i];
			}
		};
		void leafPlanes(size_t li, LeafPlanes& p) const {
			const Leaf& lf = leaves[li];
			if (lf.lazyCount) {
				p.base = li * HLQT_LEAF_CAP;
				p.lanes = laneConst() ? nullptr : lazyLane.data() + p.base;
				p.idx32 = nullptr;
				p.idx8 = idxConst() ? nullptr : lazyIdx.data() + p.base;
			} else {
				p.base = 0;
				p.lanes = laneConst() ? nullptr : lf.lane.data();
				p.idx32 = idxConst() ? nullptr : lf.idx.data();
				p.idx8 = nullptr;
			}
		}
		// Lane/index filtering kernels for one leaf slice. The target lane is
		// already reduced to an exact byte or a >= threshold (the only forms
		// chart_effective_lane() can produce); a nullptr plane means that
		// field is constant and already matched. Lazy leaves pass uint8_t
		// id planes; dense leaves pass uint32_t index arrays.
		static constexpr uint32_t PLANE_LANE_EQ = 0;
		static constexpr uint32_t PLANE_LANE_GE = 1;
		template <typename IdxT, class Emit>
		static bool scanPlaneForward(const uint8_t* lanes, const IdxT* idxs,
				size_t a, size_t b, size_t rankBase, uint32_t laneMode, uint8_t laneVal,
				uint32_t idxVal, Emit& emit) {
			if (!lanes && !idxs) {
				for (size_t i = a; i < b; ++i)
					if (!emit(rankBase + i)) return false;
				return true;
			}
			if (!lanes) {
				for (size_t i = a; i < b; ++i) {
					if constexpr (sizeof(IdxT) == 1) {
						if ((uint32_t)idxs[i] != idxVal) continue;
					} else {
						if (idxs[i] != idxVal) continue;
					}
					if (!emit(rankBase + i)) return false;
				}
				return true;
			}
			if (!idxs) {
				for (size_t i = a; i < b; ++i) {
					const uint8_t ln = lanes[i];
					if (laneMode == PLANE_LANE_EQ ? ln != laneVal : ln < laneVal) continue;
					if (!emit(rankBase + i)) return false;
				}
				return true;
			}
			size_t i = a;
#if defined(FVC6_HAVE_SSE2)
			if (b - a >= 16) {
				const __m128i laneVec = _mm_set1_epi8((char)laneVal);
				if constexpr (sizeof(IdxT) == 1) {
					const __m128i idxVec = _mm_set1_epi8((char)(uint8_t)idxVal);
					for (; i + 16 <= b; i += 16) {
						const __m128i lv = _mm_loadu_si128(
							reinterpret_cast<const __m128i*>(lanes + i));
						__m128i lm;
						if (laneMode == PLANE_LANE_EQ) lm = _mm_cmpeq_epi8(lv, laneVec);
						else lm = _mm_cmpeq_epi8(_mm_max_epu8(lv, laneVec), lv);
						const __m128i iv = _mm_loadu_si128(
							reinterpret_cast<const __m128i*>(idxs + i));
						const __m128i both = _mm_and_si128(lm, _mm_cmpeq_epi8(iv, idxVec));
						uint32_t mask = (uint32_t)(uint16_t)_mm_movemask_epi8(both);
						while (mask) {
							unsigned bit = 0;
#if defined(_MSC_VER)
							unsigned long bf = 0;
							_BitScanForward(&bf, (unsigned long)mask);
							bit = (unsigned)bf;
#else
							bit = (unsigned)__builtin_ctz(mask);
#endif
							if (!emit(rankBase + i + bit)) return false;
							mask &= mask - 1u;
						}
					}
				} else {
					const __m128i idxVec = _mm_set1_epi32((int)idxVal);
					for (; i + 16 <= b; i += 16) {
						const __m128i lv = _mm_loadu_si128(
							reinterpret_cast<const __m128i*>(lanes + i));
						__m128i lm;
						if (laneMode == PLANE_LANE_EQ) lm = _mm_cmpeq_epi8(lv, laneVec);
						else lm = _mm_cmpeq_epi8(_mm_max_epu8(lv, laneVec), lv);
						const uint32_t laneMask =
							(uint32_t)(uint16_t)_mm_movemask_epi8(lm);
						const uint8_t* ip = reinterpret_cast<const uint8_t*>(idxs + i);
						const __m128i c0 = _mm_cmpeq_epi32(
							_mm_loadu_si128(reinterpret_cast<const __m128i*>(ip)), idxVec);
						const __m128i c1 = _mm_cmpeq_epi32(
							_mm_loadu_si128(reinterpret_cast<const __m128i*>(ip + 16)), idxVec);
						const __m128i c2 = _mm_cmpeq_epi32(
							_mm_loadu_si128(reinterpret_cast<const __m128i*>(ip + 32)), idxVec);
						const __m128i c3 = _mm_cmpeq_epi32(
							_mm_loadu_si128(reinterpret_cast<const __m128i*>(ip + 48)), idxVec);
						uint32_t idxMask =
							(uint32_t)_mm_movemask_ps(_mm_castsi128_ps(c0))
							| ((uint32_t)_mm_movemask_ps(_mm_castsi128_ps(c1)) << 4)
							| ((uint32_t)_mm_movemask_ps(_mm_castsi128_ps(c2)) << 8)
							| ((uint32_t)_mm_movemask_ps(_mm_castsi128_ps(c3)) << 12);
						uint32_t mask = laneMask & idxMask;
						while (mask) {
							unsigned bit = 0;
#if defined(_MSC_VER)
							unsigned long bf = 0;
							_BitScanForward(&bf, (unsigned long)mask);
							bit = (unsigned)bf;
#else
							bit = (unsigned)__builtin_ctz(mask);
#endif
							if (!emit(rankBase + i + bit)) return false;
							mask &= mask - 1u;
						}
					}
				}
			}
#endif
			for (; i < b; ++i) {
				if constexpr (sizeof(IdxT) == 1) {
					if ((uint32_t)idxs[i] != idxVal) continue;
				} else {
					if (idxs[i] != idxVal) continue;
				}
				const uint8_t ln = lanes[i];
				if (laneMode == PLANE_LANE_EQ ? ln != laneVal : ln < laneVal) continue;
				if (!emit(rankBase + i)) return false;
			}
			return true;
		}
		template <typename IdxT, class Emit>
		static bool scanPlaneReverse(const uint8_t* lanes, const IdxT* idxs,
				size_t a, size_t b, size_t rankBase, uint32_t laneMode, uint8_t laneVal,
				uint32_t idxVal, Emit& emit) {
			for (size_t i = b; i-- > a; ) {
				if (idxs) {
					if constexpr (sizeof(IdxT) == 1) {
						if ((uint32_t)idxs[i] != idxVal) continue;
					} else {
						if (idxs[i] != idxVal) continue;
					}
				}
				if (lanes) {
					const uint8_t ln = lanes[i];
					if (laneMode == PLANE_LANE_EQ ? ln != laneVal : ln < laneVal) continue;
				}
				if (!emit(rankBase + i)) return false;
			}
			return true;
		}
		// First/last match on the index/lane planes in a unit rank range
		// [loRank, hiRank]. Lazy leaves stay lazy. emit(rank) returns false
		// to stop the scan early.
		template <bool Reverse, class Emit>
		bool scanPlaneMatches(size_t loRank, size_t hiRank, int32_t strumlineCount,
				int32_t lane, int32_t index, Emit&& emit) const {
			if (loRank > hiRank || leaves.empty()) return true;
			if (prefixDirty) hlqtRebuildPrefix();
			if (hiRank >= liveCount) hiRank = liveCount - 1;
			if (lazyFused && !idxConst() && (index < 0 || index > 255)) return true;
			bool laneAll = false, idxAll = false;
			uint32_t laneMode = PLANE_LANE_EQ;
			uint8_t laneVal = 0;
			if (laneConst()) {
				if ((int32_t)chart_effective_lane(constLane, strumlineCount) != lane)
					return true;
				laneAll = true;
			} else if (strumlineCount == 1) {
				if (lane != 0) return true;
				laneAll = true;
			} else if (strumlineCount <= 0) {
				if (lane < 0 || lane > 255) return true;
				laneVal = (uint8_t)lane;
			} else {
				if (lane < 0 || lane >= strumlineCount) return true;
				if (lane == strumlineCount - 1) {
					if (lane > 255) return true;
					laneMode = PLANE_LANE_GE;
					laneVal = (uint8_t)lane;
				} else {
					if (lane > 255) return true;
					laneVal = (uint8_t)lane;
				}
			}
			const uint32_t idxTarget = (uint32_t)index;
			if (idxConst()) {
				if ((int32_t)constIdx != index) return true;
				idxAll = true;
			}
			const bool lazyIdxOk = index >= 0 && index <= 255;
			auto scanLeaf = [&](size_t li, size_t a, size_t b, size_t start) -> bool {
				const Leaf& lf = leaves[li];
				if (lf.lazyCount) {
					if (!idxAll && !lazyIdxOk) return true;
					const size_t base = li * HLQT_LEAF_CAP;
					const uint8_t* lanes = laneAll ? nullptr : lazyLane.data() + base;
					const uint8_t* idx8 = idxAll ? nullptr : lazyIdx.data() + base;
					if constexpr (Reverse)
						return scanPlaneReverse<uint8_t>(lanes, idx8, a, b, start,
							laneMode, laneVal, idxTarget, emit);
					else
						return scanPlaneForward<uint8_t>(lanes, idx8, a, b, start,
							laneMode, laneVal, idxTarget, emit);
				}
				const uint8_t* lanes = laneAll ? nullptr : lf.lane.data();
				const uint32_t* idx32 = idxAll ? nullptr : lf.idx.data();
				if constexpr (Reverse)
					return scanPlaneReverse<uint32_t>(lanes, idx32, a, b, start,
						laneMode, laneVal, idxTarget, emit);
				else
					return scanPlaneForward<uint32_t>(lanes, idx32, a, b, start,
						laneMode, laneVal, idxTarget, emit);
			};
			if (!Reverse) {
				size_t lo = 0, hi = leaves.size();
				while (lo < hi) {
					const size_t mid = lo + (hi - lo) / 2;
					if (prefix[mid + 1] <= loRank) lo = mid + 1;
					else hi = mid;
				}
				for (size_t li = lo; li < leaves.size(); ++li) {
					const size_t start = prefix[li];
					if (start > hiRank) break;
					const size_t end = prefix[li + 1];
					if (end <= loRank) continue;
					const size_t a = loRank > start ? loRank - start : 0;
					const size_t b = (hiRank + 1 < end ? hiRank + 1 : end) - start;
					if (a >= b) continue;
					if (!scanLeaf(li, a, b, start)) return false;
				}
			} else {
				size_t lo = 0, hi = leaves.size();
				while (lo < hi) {
					const size_t mid = lo + (hi - lo) / 2;
					if (prefix[mid] <= hiRank) lo = mid + 1;
					else hi = mid;
				}
				for (size_t k = lo; k-- > 0; ) {
					const size_t li = k;
					const size_t start = prefix[li];
					const size_t end = prefix[li + 1];
					if (end <= loRank) break;
					if (start > hiRank) continue;
					const size_t a = loRank > start ? loRank - start : 0;
					const size_t b = (hiRank + 1 < end ? hiRank + 1 : end) - start;
					if (a >= b) continue;
					if (!scanLeaf(li, a, b, start)) return false;
				}
			}
			return true;
		}
		double positionAtRank(size_t r) const {
			size_t li = 0, off = 0;
			hlqtLocate(r, li, off);
			return leafPosAt(li, off);
		}
		double lastPos() const {
			return leaves.empty() ? 0.0 : leafLastPos(leaves.back());
		}
		int64_t findNoteAt(uint32_t index, uint32_t lane, double position,
				int32_t strumlineCount) const {
			if (liveCount == 0 || leaves.empty()) return -1;
			size_t li = 0, off = 0;
			const size_t slot = lowerBoundInUnit(position, li, off);
			if (slot >= liveCount || li >= leaves.size()) return -1;
			const bool idxC = idxConst();
			const uint32_t cIdx = constIdx;
			const bool laneC = laneConst();
			const uint32_t cLane = constLane;
			size_t id = slot;
			LeafPlanes p;
			for (; li < leaves.size(); ++li, off = 0) {
				const Leaf& lf = leaves[li];
				if (lf.lazyCount) {
					const size_t cnt = lf.lazyCount;
					leafPlanes(li, p);
					for (size_t i = off; i < cnt; ++i, ++id) {
						if (lazyPosAt(li, i) != position) return -1;
						const uint32_t ln = laneC ? cLane : (uint32_t)p.lanes[i];
						if (chart_effective_lane(ln, strumlineCount) != lane) continue;
						const uint32_t idx = idxC ? cIdx : p.idxAt(i);
						if (idx != index) continue;
						return (int64_t)id;
					}
					continue;
				}
				const size_t cnt = lf.pos.size();
				leafPlanes(li, p);
				for (size_t i = off; i < cnt; ++i, ++id) {
					if (lf.pos[i] != position) return -1;
					const uint32_t ln = laneC ? cLane : (uint32_t)p.lanes[i];
					if (chart_effective_lane(ln, strumlineCount) != lane) continue;
					const uint32_t idx = idxC ? cIdx : p.idxAt(i);
					if (idx != index) continue;
					return (int64_t)id;
				}
			}
			return -1;
		}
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
			ChartRawVec<double>().swap(lf.pos);
			ChartRawVec<double>().swap(lf.dur);
			ChartRawVec<uint32_t>().swap(lf.idx);
			ChartRawVec<uint32_t>().swap(lf.type);
			ChartRawVec<uint8_t>().swap(lf.lane);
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
			leafClear(qbLeaf);
			qbLeaf = Leaf();
			qbTotal = 0;
			qbTaken = 0;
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

		template <bool Upper>
		size_t leafBoundInLeaf(size_t li, double target) const {
			size_t a = 0, b = leafCount(leaves[li]);
			while (a < b) {
				const size_t mid = a + (b - a) / 2;
				const double p = leafPosAt(li, mid);
				if (Upper ? (p <= target) : (p < target)) a = mid + 1;
				else b = mid;
			}
			return a;
		}
		// First in-unit rank whose position is >= target, plus the leaf and
		// offset of that rank so callers can scan straight from it. Routes to
		// one leaf once instead of rebuilding a ChartNote per probe.
		size_t lowerBoundInUnit(double target, size_t& liOut, size_t& offOut) const {
			if (liveCount == 0 || leaves.empty()) {
				liOut = leaves.size();
				offOut = 0;
				return 0;
			}
			if (prefixDirty) hlqtRebuildPrefix();
			// First leaf whose LAST note is at or above target. Equal
			// positions can span a leaf boundary, so routing by first
			// position would start in the later leaf and skip the ties
			// that end the earlier one.
			size_t lo = 0, hi = leaves.size();
			while (lo < hi) {
				const size_t mid = lo + (hi - lo) / 2;
				if (leafLastPos(leaves[mid]) < target) lo = mid + 1;
				else hi = mid;
			}
			if (lo >= leaves.size()) {
				liOut = leaves.size();
				offOut = 0;
				return liveCount;
			}
			const size_t a = leafBoundInLeaf<false>(lo, target);
			liOut = lo;
			offOut = a;
			return prefix[lo] + a;
		}
		size_t lowerBoundInUnit(double target) const {
			size_t li = 0, off = 0;
			return lowerBoundInUnit(target, li, off);
		}
		size_t upperBoundInUnit(double target) const {
			if (liveCount == 0 || leaves.empty()) return 0;
			if (prefixDirty) hlqtRebuildPrefix();
			const size_t li = hlqtSlotFor(target);
			if (li == SIZE_MAX) return 0;
			return prefix[li] + leafBoundInLeaf<true>(li, target);
		}

		// note()/setNote() keep the store-facing surface. note() returns by
		// VALUE now: a compact leaf has no ChartNote to hand back by ref.
		ChartNote note(size_t r) {
			if (liveCount == 0) return ChartNote{ 0, 0, 0, 0 };
			size_t li, off;
			hlqtLocate(r, li, off);
			if (leaves[li].lazyCount && !ensureLeaf(li)) return ChartNote{ 0, 0, 0, 0 };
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

		// v6 LEAF-DIRECT: build compact leaves from a PUSH or PULL source
		// without ever materializing a flat vector<ChartNote>. Constancy
		// uses the editor path's own materialize-on-break rule: a field
		// that breaks mid-stream gets the old constant filled into every
		// already-built leaf. Peak RAM = final leaves + ONE in-flight leaf
		// (~400 KB at the 16,384 leaf cap).
		void quadLoadStart(size_t n) {
			hlqtInit();
			qbTotal = n;
			qbTaken = 0;
			if (n > 0) liveCount = n;
		}

		bool quadLoadPush(const ChartNote& cn) {
			if (qbTaken >= qbTotal) return false;
			if (qbTaken == 0) {
				// Start fully constant with the first note's values (same rule
				// as computeConstants / the 1-note insert path).
				constMask = 0x0F;
				constIdx = cn.idx;
				constType = chart_typeOf(cn);
				constLane = chart_laneOf(cn);
				constDur = cn.dur;
				leafReserve(qbLeaf, std::min<size_t>(HLQT_LEAF_CAP, qbTotal));
				leafPush(qbLeaf, cn);
				++qbTaken;
				return true;
			}
			uint8_t broken = 0;
			if (idxConst() && cn.idx != constIdx) broken |= 1u;
			if (typeConst() && chart_typeOf(cn) != constType) broken |= 2u;
			if (laneConst() && chart_laneOf(cn) != constLane) broken |= 4u;
			if (durConst() && fvc5_dbits(cn.dur) != fvc5_dbits(constDur)) broken |= 8u;
			while (broken) {
				const uint8_t bit = (uint8_t)(broken & (uint8_t)(~broken + 1u));
				if (leafCount(qbLeaf) > 0) {
					leaves.push_back(std::move(qbLeaf));
					qbLeaf = Leaf();
				}
				materializeField(bit);
				broken &= (uint8_t)~bit;
			}
			if (leafCount(qbLeaf) == 0)
				leafReserve(qbLeaf, std::min<size_t>(HLQT_LEAF_CAP, qbTotal - qbTaken));
			leafPush(qbLeaf, cn);
			++qbTaken;
			if (leafCount(qbLeaf) >= HLQT_LEAF_CAP && qbTaken < qbTotal) {
				leaves.push_back(std::move(qbLeaf));
				qbLeaf = Leaf();
			}
			return true;
		}

		bool quadLoadFinish() {
			if (qbTaken != qbTotal) return false;
			if (leafCount(qbLeaf) > 0) leaves.push_back(std::move(qbLeaf));
			qbLeaf = Leaf();
			qbTotal = 0;
			qbTaken = 0;
			hlqtRebuildPrefix();
			return true;
		}

		void quadLoadAbort() {
			leafClear(qbLeaf);
			qbLeaf = Leaf();
			qbTotal = 0;
			qbTaken = 0;
			liveCount = 0;
		}

		template <typename PullFn>
		bool quadLoadPull(size_t n, PullFn&& pull) {
			quadLoadStart(n);
			if (n == 0) return true;
			for (size_t taken = 0; taken < n; ++taken) {
				ChartNote cn;
				if (!pull(cn) || !quadLoadPush(cn)) {
					quadLoadAbort();
					return false;
				}
			}
			return quadLoadFinish();
		}

		// === Shared leaf builder ===
		// One builder for every bulk load path (prewarm, owned shard images,
		// lazy file shards). Allocates the final compact leaf arrays up front:
		// constant fields stay folded in constMask/const values and only
		// non-constant fields get vectors. Decoders route field writes into
		// these arrays directly, so no flat shard Note buffer is needed.
		bool prepareLeaves(size_t n, uint8_t mask, uint32_t cIdx, uint32_t cType,
				uint32_t cLane, double cDur) {
			hlqtInit();
			constMask = (uint8_t)(mask & 0x0Fu);
			constIdx = cIdx;
			constType = cType & 0xFFFFFFu;
			constLane = cLane & 0xFFu;
			constDur = cDur;
			if (n == 0) return true;
			liveCount = n;
			try {
				leaves.reserve((n + HLQT_LEAF_CAP - 1) / HLQT_LEAF_CAP);
				for (size_t beg = 0; beg < n; ) {
					const size_t take = std::min<size_t>(HLQT_LEAF_CAP, n - beg);
					Leaf lf;
					lf.pos.resize(take);
					if (!durConst()) lf.dur.resize(take);
					if (!idxConst()) lf.idx.resize(take);
					if (!typeConst()) lf.type.resize(take);
					if (!laneConst()) lf.lane.resize(take);
					leaves.push_back(std::move(lf));
					beg += take;
				}
			} catch (...) {
				return false;
			}
			hlqtRebuildPrefix();
			return true;
		}

		// Field sink backed by the shared leaf builder. The file-shard
		// decoder templates write directly to the leaf arrays by flat note
		// index; no intermediate Note array exists.
		struct LeafTarget {
			Unit* u = nullptr;
			bool configure(size_t n, uint8_t mask, uint32_t cIdx, uint32_t cType,
					uint32_t cLane, double cDur) {
				return u && u->prepareLeaves(n, mask, cIdx, cType, cLane, cDur);
			}
			fvc6::Note* flatNotePtr() { return nullptr; }
			size_t leafIndex(size_t i) const { return i / HLQT_LEAF_CAP; }
			size_t leafOffset(size_t i) const { return i % HLQT_LEAF_CAP; }
			void setPos(size_t i, double v) { u->leaves[leafIndex(i)].pos[leafOffset(i)] = v; }
			double getPos(size_t i) const { return u->leaves[leafIndex(i)].pos[leafOffset(i)]; }
			void setDur(size_t i, double v) {
				if (!u->durConst()) u->leaves[leafIndex(i)].dur[leafOffset(i)] = v;
			}
			void setIdx(size_t i, uint32_t v) {
				if (!u->idxConst()) u->leaves[leafIndex(i)].idx[leafOffset(i)] = v;
			}
			void setLane(size_t i, uint32_t v) {
				if (!u->laneConst()) u->leaves[leafIndex(i)].lane[leafOffset(i)] = (uint8_t)v;
			}
			void setType(size_t i, uint32_t v) {
				if (!u->typeConst()) u->leaves[leafIndex(i)].type[leafOffset(i)] = v & 0xFFFFFFu;
			}
			void fillConstDur(size_t, double) {}
			void fillConstIdx(size_t, uint32_t) {}
			void fillConstLane(size_t, uint32_t) {}
			void fillConstType(size_t, uint32_t) {}
		};

		// Bulk fused-profile load: type is the only constant field (the
		// profile requires constMask 0x02), so every leaf gets dense field
		// arrays from the shared builder filled by the decoder.
		bool quadLoadFused(fvc6::FusedShardDecoder& dec) {
			if (!dec.ok || dec.n < 2) return false;
			const size_t n = (size_t)dec.n;
			if (!prepareLeaves(n, 0x02u, 0, dec.typeKind >> 8, 0, 0.0)) return false;
			// Bypass the cache only for shards large enough to pay for
			// streaming stores (same 4 MiB gate as decodeAll). Small
			// shards keep regular stores so their leaves stay in cache.
			const size_t streamMin = (4u * 1024u * 1024u)
				/ (sizeof(double) * 2u + sizeof(uint32_t) + sizeof(uint8_t));
			const bool stream = n >= streamMin;
			for (size_t li = 0; li < leaves.size(); ++li) {
				Leaf& lf = leaves[li];
				const size_t take = lf.pos.size();
				const size_t got = stream
					? dec.decodeRangeStream(lf.pos.data(), lf.dur.data(),
						lf.idx.data(), lf.lane.data(), take)
					: dec.decodeRange(lf.pos.data(), lf.dur.data(),
						lf.idx.data(), lf.lane.data(), take);
				if (got != take) return false;
			}
#if defined(FVC6_HAVE_SSE2)
			if (stream) _mm_sfence();
#endif
			return dec.finish();
		}

		// Materialize one lazy fused leaf from the compact id arrays and run
		// index. The leaf arrays are allocated uninitialized and fully written.
		bool ensureLeaf(size_t li) {
			if (li >= leaves.size()) return false;
			Leaf& lf = leaves[li];
			if (lf.lazyCount == 0) return true;
			if (!lazyFused) return false;
			const size_t take = lf.lazyCount;
			const size_t start = li * HLQT_LEAF_CAP;
			if (start + take > lazyN) return false;
			try {
				lf.pos.resize(take);
				lf.dur.resize(take);
				lf.idx.resize(take);
				lf.lane.resize(take);
			} catch (...) {
				leafClear(lf);
				return false;
			}
			int64_t tick = lazyTickAt(start);
			size_t k = 0;
			if (start + take < lazyN) {
				for (; k + 1 < take; k += 2) {
					double p0 = 0.0, p1 = 0.0;
					fvc6::posOfTickPair(tick, tick + lazyGap, p0, p1);
					lf.pos[k] = p0;
					lf.pos[k + 1] = p1;
					tick += lazyGap;
					tick += lazyGap;
				}
			}
			for (; k < take; ++k) {
				lf.pos[k] = fvc6::posOfTick(tick);
				if (start + k + 1 < lazyN) tick += lazyGap;
			}
			size_t lo = lazyRunIndex(start);
			size_t done = 0;
			for (size_t ri = lo; ri < lazyRuns.size() && done < take; ++ri) {
				const LazyRun& r = lazyRuns[ri];
				const uint64_t rEnd = r.start + r.len;
				if (r.start >= start + take) break;
				if (rEnd <= start) continue;
				const size_t a = (size_t)((r.start > start ? r.start : start) - start);
				const size_t b = (size_t)((rEnd < start + take ? rEnd : start + take) - start);
				if (b > a) {
					std::fill(lf.dur.begin() + (ptrdiff_t)a, lf.dur.begin() + (ptrdiff_t)b, r.dur);
					done = b;
				}
			}
			if (done < take) return false;
			const uint8_t* srcIdx = lazyIdx.data() + start;
			for (size_t i = 0; i < take; ++i) lf.idx[i] = srcIdx[i];
			std::memcpy(lf.lane.data(), lazyLane.data() + start, take);
			lf.lazyCount = 0;
			lf.lazyFirstPos = 0.0;
			return true;
		}

		bool materializeAllLeaves() {
			for (size_t li = 0; li < leaves.size(); ++li) {
				if (leaves[li].lazyCount && !ensureLeaf(li)) return false;
			}
			lazyFused = false;
			std::vector<uint8_t>().swap(lazyIdx);
			std::vector<uint8_t>().swap(lazyLane);
			std::vector<LazyRun>().swap(lazyRuns);
			return true;
		}

		// Contiguous ascending export (encode / save / close).
		void quadExport(std::vector<ChartNote>& out) {
			out.clear();
			out.reserve(liveCount);
			for (size_t li = 0; li < leaves.size(); ++li) {
				if (leaves[li].lazyCount && !ensureLeaf(li)) {
					// Allocation failed: emit straight from the compact lazy
					// data so no notes are lost.
					const size_t take = leaves[li].lazyCount;
					for (size_t i = 0; i < take; ++i) out.push_back(lazyNoteAt(li, i));
					continue;
				}
				const Leaf& lf = leaves[li];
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

		// Ambient-note occlusion scan: walk ONLY the lane/index planes of
		// the requested rank range. Position and duration arrays are never
		// touched, and constant fields are read once from the header.
		void collectLaneIndex(int32_t strumlineCount, int32_t lane, int32_t index,
				size_t loRank, size_t hiRank, int64_t idBase,
				std::vector<int64_t>& out) const {
			scanPlaneMatches<false>(loRank, hiRank, strumlineCount, lane, index,
				[&](size_t rank) {
					out.push_back(idBase + (int64_t)rank);
					return true;
				});
		}

		void freeBlock() {
			for (Leaf& lf : leaves) leafClear(lf);
			std::vector<Leaf>().swap(leaves);
			std::vector<size_t>().swap(prefix);
			lazyFused = false;
			lazyN = 0;
			lazyTick0 = 0;
			lazyGap = 0;
			lazyTypeKind = 0;
			lazyBasePos = 0.0;
			lazyEndPos = 0.0;
			std::vector<uint8_t>().swap(lazyIdx);
			std::vector<uint8_t>().swap(lazyLane);
			std::vector<LazyRun>().swap(lazyRuns);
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
	size_t openCount = 0;
	std::vector<size_t> lru;
	BitArray modifiedBits;

	// v4.1 WARM/COLD: the loaded FVC5 file stays referenced so a COLD
	// unit (only its 0.107 B/note segment image in RAM) can decode its
	// notes on first read WITHOUT re-reading disk. warmCount tracks the
	// warm-budget LRU (independent of the open/tree LRU above).
	bool haveFile = false;
	std::vector<uint8_t> fileBytes;      // the whole FVC5/FVC6 file (moved in)
	Fvc5Parsed fileParsed;               // parsed view over fileBytes (FVC5)
	bool haveFile6 = false;
	fvc6::ParsedFile fileParsed6;        // parsed view over fileBytes (FVC6)
	// True while units still map 1:1 to the loaded FVC6 shard order, so the
	// file's 1 s seek table can route position queries in O(1).
	bool fileSeekValid = false;
	fvc6::DecodeScratch decodeScratch;   // reused fused-decode id buffers
	size_t warmCount = 0;
	std::vector<size_t> warmLru;

	// Set by the editor entry (ChartFileReader::setEditorMode): hover
	// queries then keep more decoded segments warm (see the budget above).
	bool editorBudget = false;
	size_t warmBudgetNotes() const {
		return editorBudget ? EDITOR_WARM_NOTE_BUDGET : OPEN_NOTE_BUDGET;
	}

	void warmTouch(size_t ui) {
		if (!warmLru.empty() && warmLru.front() == ui) return;
		for (size_t k = 0; k < warmLru.size(); ++k) {
			if (warmLru[k] == ui) {
				if (k != 0)
					std::rotate(warmLru.begin(), warmLru.begin() + (long)k, warmLru.begin() + (long)k + 1);
				return;
			}
		}
		warmLru.insert(warmLru.begin(), ui);
		while (warmLru.size() > OPEN_SHARD_BUDGET || warmNoteCount() > warmBudgetNotes()) {
			// Never free the unit the caller is about to read. A single
			// shard larger than the budget must stay warm — over-budget
			// is safer than returning an emptied vector.
			if (warmLru.back() == ui) break;
			Unit& u = units[warmLru.back()];
			if (u.open) break;   // never evict a shard under live edit state
			u.freeWarm();
			u.freeBits();   // cold again = un-judged, same as a closed shard
			--warmCount;
			warmLru.pop_back();
		}
	}

	size_t warmNoteCount() const {
		size_t n = 0;
		for (const Unit& u : units)
			if (u.warm) n += u.live();   // v6: leaf counts
		return n;
	}

	// Drop a unit's warm-LRU entry when the unit stops being warm (opened
	// for edit). Without this a later warm eviction would decrement the
	// warm census for an already-open unit and break the eviction loop.
	void warmForget(size_t ui) {
		for (size_t k = 0; k < warmLru.size(); ++k) {
			if (warmLru[k] == ui) {
				warmLru.erase(warmLru.begin() + (long)k);
				return;
			}
		}
	}

	// Decode a closed shard's image. FVC6 shards either reference their
	// record in the loaded file (zero-copy) or own a single-shard image
	// (a shard that grew past 65,535 notes owns a small FVC6 file). The
	// legacy FVC5 path is handled by the caller.
	bool decodeUnitImage(size_t ui, std::vector<ChartNote>& notes) {
		Unit& u = units[ui];
		if (u.fromFile && haveFile6) {
			if (u.segIndex >= fileParsed6.hdr.shardCount) return false;
			return fvc6::decodeFileShardTrusted(fileParsed6, fileBytes.data(), fileBytes.size(),
				u.segIndex, notes)
				&& notes.size() == u.noteCount;
		}
		if (u.image.empty()) return false;
		return chart_decode_shard_image(u.image.data(), u.image.size(), notes)
			&& notes.size() == u.noteCount;
	}

	// Prewarm sink: maps each file shard to its cold unit, streams the shard's
	// fields directly into that unit's leaves, then marks the unit warm.
	struct StoreLeafSink : Unit::LeafTarget {
		ShardedNoteStore* store = nullptr;
		bool beginShard(uint32_t idx, size_t count) {
			if (!store || idx >= store->units.size()) return false;
			Unit& x = store->units[idx];
			if (!x.fromFile || x.segIndex != idx || x.noteCount != (uint64_t)count
					|| x.warm) return false;
			u = &x;
			return true;
		}
		bool endShard(uint32_t) {
			if (u) u->warm = true;
			return true;
		}
	};

	// Large fused shards keep only the compact id arrays and a run index;
	// leaves are materialized on demand. This makes the first editor query
	// on a huge shard decode one leaf instead of the whole shard.
	bool initLazyFused(Unit& u, fvc6::FusedShardDecoder& dec) {
		if (!dec.ok || dec.n < 2) return false;
		const size_t n = dec.n;
		try {
			u.lazyFused = true;
			u.lazyN = n;
			u.lazyTick0 = dec.tick;
			u.lazyGap = dec.gap;
			u.lazyTypeKind = dec.typeKind;
			u.lazyBasePos = dec.basePos;
			u.lazyEndPos = dec.endPos;
			u.lazyIdx.assign(dec.idxIds, dec.idxIds + n);
			u.lazyLane.assign(dec.laneIds, dec.laneIds + n);
			u.lazyRuns.clear();
			u.lazyRuns.reserve((size_t)dec.runCount);
			if (!dec.forEachRun([&](uint64_t start, uint64_t len, double d) {
					u.lazyRuns.push_back(Unit::LazyRun{ start, len, d });
					return true;
				})) return false;
			if (!dec.positionsInBounds(fvc6::posOfTick(u.lazyTickAt(0)),
					fvc6::posOfTick(u.lazyTickAt(n - 1)))) return false;
			u.hlqtInit();
			u.constMask = 0x02u;
			u.constIdx = 0;
			u.constType = dec.typeKind >> 8;
			u.constLane = 0;
			u.constDur = 0.0;
			u.liveCount = n;
			const size_t cap = Unit::HLQT_LEAF_CAP;
			u.leaves.reserve((n + cap - 1) / cap);
			for (size_t beg = 0; beg < n; ) {
				const size_t take = std::min<size_t>(cap, n - beg);
				Unit::Leaf lf;
				lf.lazyCount = take;
				lf.lazyFirstPos = fvc6::posOfTick(u.lazyTickAt(beg));
				lf.lazyLastPos = fvc6::posOfTick(u.lazyTickAt(beg + take - 1));
				u.leaves.push_back(std::move(lf));
				beg += take;
			}
			u.hlqtRebuildPrefix();
			return true;
		} catch (...) {
			return false;
		}
	}

	// Shared direct-to-leaf shard decode for loaded FVC6 file shards and
	// non-fused owned FVC6 shard images. Fused shards use the dense pull path;
	// every other shard decodes field arrays straight into Unit::prepareLeaves.
	bool streamShardIntoUnit(Unit& u, const fvc6::ParsedFileShardRecord& rec,
			double basePos, const uint64_t* gdur, size_t gcount, bool allowLazy = true) {
		fvc6::FusedShardDecoder fused;
		const int fs = fvc6::initFusedFileShard(rec, basePos, fused, &decodeScratch);
		if (fs < 0) { u.freeBlock(); return false; }
		if (fs > 0) {
			if (allowLazy && u.noteCount >= 32768u) {
				if (!initLazyFused(u, fused)) { u.freeBlock(); return false; }
				return true;
			}
			if (!u.quadLoadFused(fused)) { u.freeBlock(); return false; }
			return true;
		}
		Unit::LeafTarget target;
		target.u = &u;
		try {
			if (!fvc6::decodeFileShardBodyIntoTarget(rec, basePos, gdur, gcount,
					target, &decodeScratch)) {
				u.freeBlock();
				return false;
			}
		} catch (...) {
			u.freeBlock();
			return false;
		}
		return true;
	}

	// Decode a unit straight into its compact leaf arrays. Loaded FVC6 shards
	// and non-fused owned FVC6 shard images stream through the shared leaf
	// builder, so no full-shard Note buffer is allocated. Other images keep
	// the vector fallback.
	bool decodeUnitLeaves(size_t ui, bool allowLazy = true) {
		Unit& u = units[ui];
		if (u.fromFile && haveFile6) {
			if (u.segIndex >= fileParsed6.hdr.shardCount
					|| u.segIndex >= fileParsed6.dirOwned.size()) return false;
			const fvc6::DirEntry& d = fileParsed6.dir[u.segIndex];
			if (d.noteCount == 0 || (uint64_t)d.noteCount != u.noteCount) return false;
			fvc6::ParsedFileShardRecord rec;
			if (!fvc6::fileShardRecordFromDir(fileParsed6, fileBytes.data(), u.segIndex, rec))
				return false;
			const uint64_t* gdur = fileParsed6.globalDurBits.empty()
				? nullptr : fileParsed6.globalDurBits.data();
			return streamShardIntoUnit(u, rec, d.basePos(), gdur,
				fileParsed6.globalDurBits.size(), allowLazy);
		}
		if (!u.fromFile && !u.image.empty() && u.image.size() >= 4
				&& std::memcmp(u.image.data(), "FVC6", 4) == 0) {
			if (u.noteCount > (uint64_t)SIZE_MAX) return false;
			fvc6::ParsedFile ipf;
			if (!fvc6::parseFile(u.image.data(), u.image.size(), ipf)) {
				u.freeBlock();
				return false;
			}
			// Owned shard images are single-shard FVC6 files. Decode that
			// shard straight into leaves with the shared builder (fused and
			// non-fused), with no flat shard Note buffer.
			if (ipf.hdr.shardCount == 1 && ipf.dirOwned.size() == 1
					&& ipf.hdr.noteCount == u.noteCount) {
				fvc6::ParsedFileShardRecord rec;
				if (!fvc6::fileShardRecordFromDir(ipf, u.image.data(), 0, rec)) {
					u.freeBlock();
					return false;
				}
				const uint64_t* gdur = ipf.globalDurBits.empty()
					? nullptr : ipf.globalDurBits.data();
				return streamShardIntoUnit(u, rec,
					ipf.dirOwned[0].basePos(), gdur,
					ipf.globalDurBits.size(), allowLazy);
			}
			// Defensive fallback for a multi-shard owned image: stream
			// through the shared leaf push builder.
			struct StreamCtx { Unit* unit; uint64_t expected; uint64_t got; bool ok; };
			StreamCtx ctx{ &u, u.noteCount, 0, true };
			auto visit = [](const fvc6::Note* notes, size_t count, uint32_t, void* user) -> bool {
				StreamCtx* c = (StreamCtx*)user;
				if (!c->ok || c->got > c->expected || count > c->expected - c->got) {
					c->ok = false;
					return false;
				}
				for (size_t i = 0; i < count; ++i) {
					if (!c->unit->quadLoadPush(notes[i])) { c->ok = false; return false; }
				}
				c->got += count;
				return true;
			};
			u.quadLoadStart((size_t)u.noteCount);
			const bool ok = fvc6::decodeFileStream(ipf, u.image.data(), u.image.size(), visit, &ctx);
			if (!ok || !ctx.ok || ctx.got != u.noteCount || !u.quadLoadFinish()) {
				u.freeBlock();
				return false;
			}
			return true;
		}
		std::vector<ChartNote> notes;
		if (!decodeUnitImage(ui, notes)) return false;
		if (notes.size() != u.noteCount) return false;
		u.quadLoadSorted(notes.data(), notes.size());
		return true;
	}

	// Streaming prewarm for a loaded FVC6 file that fits inside the warm
	// note budget: decode the whole file once through the target-streaming
	// decodeFileStream directly into each unit's compact leaves (no flat shard
	// Note buffer), then keep the cold file bytes for LRU re-decode. Larger
	// files stay cold-lazy (each shard streams straight into leaves on first
	// read).
	void prewarmLoadedFvc6() {
		if (!haveFile6 || totalNotes <= 0
				|| totalNotes > (int64_t)OPEN_NOTE_BUDGET
				|| units.size() > OPEN_SHARD_BUDGET
				|| units.size() != fileParsed6.hdr.shardCount) return;
		for (const Unit& u : units) if (u.warm) return;
		auto cleanup = [this]() {
			for (Unit& u : units) { u.freeBlock(); u.warm = false; }
			warmCount = 0;
			warmLru.clear();
		};
		StoreLeafSink sink;
		sink.store = this;
		uint64_t noteCount = 0;
		uint32_t shardCount = 0;
		const bool ok = fvc6::decodeFileStream(fileParsed6, fileBytes.data(), fileBytes.size(),
			sink, &noteCount, &shardCount, &decodeScratch);
		if (!ok || noteCount != (uint64_t)totalNotes || shardCount != units.size()
				|| units.empty()) { cleanup(); return; }
		warmCount = 0;
		warmLru.clear();
		warmLru.reserve(units.size());
		for (size_t ui = units.size(); ui-- > 0;) {
			if (!units[ui].warm) { cleanup(); return; }
			warmLru.push_back(ui);
			++warmCount;
		}
	}

	// CLOSED units materialize their flat decode cache here; OPEN units
	// read the tree directly (getNoteFields) and are never warm. Returns
	// nullptr only on a corrupt image (caller falls back).
	// v6: a warm CLOSED unit keeps compact LEAVES (the same form an open
	// unit reads): 12.13 B/note on the spam chart vs 24 B/note flat, and
	// the decode never materializes the flat vector either (peak = final
	// leaves + one in-flight leaf). Readers call u.note(slot).
	bool ensureWarm(size_t ui) {
		Unit& u = units[ui];
		if (u.warm) {
			warmTouch(ui);
			return true;
		}
		if (u.imageIsFvc5) {
			// COLD FVC5: decode this unit's own segment image straight
			// into its leaves.
			if (!fvc5_decodeSegLeaf(fileParsed, u.segIndex, u)) {
				u.freeBlock();   // partial build on a corrupt image
				return false;
			}
			u.warm = true;
			++warmCount;
			warmTouch(ui);
			return true;
		}
		// FVC6 shard (loaded file or post-edit close form): decode straight
		// into compact leaves, with no flat note vector.
		if (!decodeUnitLeaves(ui)) { u.freeBlock(); return false; }
		u.warm = true;
		++warmCount;
		warmTouch(ui);
		return true;
	}

	void touch(size_t ui) {
		// MRU fast path: the sequential read pattern (processNotes, render
		// walks, judge/getNote loops) hits the SAME shard hundreds of times
		// in a row — it is already the most-recently-used entry, so the old
		// linear LRU scan + rotate per single note read was pure waste.
		if (!lru.empty() && lru.front() == ui)
			return;
		for (size_t k = 0; k < lru.size(); ++k) {
			if (lru[k] == ui) {
				if (k != 0)
					std::rotate(lru.begin(), lru.begin() + (long)k, lru.begin() + (long)k + 1);
				return;
			}
		}
		lru.insert(lru.begin(), ui);
		// F17: evict to BOTH budgets — shard count AND live note count
		// (dense charts never hit the shard budget; see OPEN_NOTE_BUDGET).
		// Always evict from the LRU tail (least recently used), never the
		// shard just touched. Re-scan the tail after every close: closing
		// one shard may not be enough, and the LRU entry must be popped
		// before its unit index is considered again.
		while (lru.size() > OPEN_SHARD_BUDGET || openNoteCount() > OPEN_NOTE_BUDGET) {
			// Never close the unit being opened/used: a single shard over
			// the note budget stays open until another unit is touched.
			if (lru.back() == ui) break;
			closeUnit(units[lru.back()]);
			lru.pop_back();
		}
	}

	// F17: total live notes across OPEN shards (the eviction metric).
	// Closed shards report noteCount (their encoded census) — only open
	// shards hold real memory, so only their live() counts.
	size_t openNoteCount() const {
		size_t n = 0;
		for (const Unit& u : units)
			if (u.open) n += u.live();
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
			if (lru.empty() || lru.front() != ui)
				touch(ui);
			return;
		}
		if (u.warm) {
			// A warm unit already holds the compact leaves. Do NOT call
			// hlqtInit() here: that would clear the tree we are adopting.
			if (u.lazyFused && !u.materializeAllLeaves()) {
				// Materialization failed: decode the shard again in full
				// from its source image instead of losing its notes.
				u.freeBlock();
				if (!decodeUnitLeaves(ui, false) || u.live() != u.noteCount) {
					u.freeBlock();
					u.noteCount = 0;
					rebuildTotals();
				}
			}
			u.open = true;
			u.dirty = false;
			u.warm = false;
			--warmCount;
			warmForget(ui);
			if (!u.fromFile && !u.imageIsFvc5 && !u.image.empty()) {
				// The owned FVC6 image is replaced by the tree; free it and
				// force a re-encode on close.
				std::vector<uint8_t>().swap(u.image);
				u.dirty = true;
			}
			if (!u.judgeReady || u.judge.size() != u.live()) {
				u.judge.init(u.live());
				u.hit.init(u.live());
				u.judgeReady = true;
			}
			++openCount;
			touch(ui);
			return;
		}
		{
			u.hlqtInit();
			// F20: STREAMING open — the shard image is decoded into v4
			// notes and loaded straight into the compact leaves. v4.1
			// knows TWO cold forms: the CU24 raw mirror (post-edit
			// close) and the FVC5 SEGMENT image (a loaded, untouched
			// file — decoded through the file context). Validation
			// (payload bounds, hash, exact consumption) still refuses
			// a corrupt image.
			bool ok = false;
			if (u.imageIsFvc5 && haveFile) {
				ok = fvc5_decodeSegLeaf(fileParsed, u.segIndex, u)
					&& u.live() == u.noteCount;
			}
			else {
				// Open units must hold fully materialized leaves: no lazy
				// leaves while edits can touch the tree.
				ok = decodeUnitLeaves(ui, false);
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
				++openCount;
				rebuildTotals();
				touch(ui);
				return;
			}
			u.open = true;
			u.dirty = false;
			if (!u.fromFile && !u.imageIsFvc5 && !u.image.empty()) {
				// The owned FVC6 image is replaced by the tree; free it and
				// force a re-encode on close.
				std::vector<uint8_t>().swap(u.image);
				u.dirty = true;
			}
			if (!u.judgeReady || u.judge.size() != u.live()) {
				u.judge.init(u.live());
				u.hit.init(u.live());
				u.judgeReady = true;
			}
			++openCount;
		}
		touch(ui);
	}

	void closeUnit(Unit& u) {
		if (!u.open) return;
		if (u.dirty) {
			// F18: the leaves export ascending in one pass — the codec
			// gets the same contiguous array the old flat cache handed it.
			std::vector<ChartNote> flat;
			u.quadExport(flat);
			u.image = chart_encode_shard_image(flat);
			u.imageIsFvc5 = false;
			u.fromFile = false;
			u.segIndex = 0;
			u.noteCount = (uint64_t)u.live();
			if (!flat.empty()) u.startKey = chart_keyOf(flat.front());
		}
		else if (u.warm && u.imageIsFvc5) {
			// v4.1: closing a CLEAN FVC5 unit — the flat cache is already
			// materialized; the segment image stays authoritative and the
			// warm cache drops below with the tree.
		}
		if (u.warm) { u.freeWarm(); --warmCount; }
		u.freeBlock();
		// F16: move-assign (not copy) so the destination's backing buffer
		// is actually freed — BitArray has no user-declared special members,
		// so `= BitArray()` binds the COPY-assignment operator, which
		// reuses the destination's vector storage and retains capacity.
		u.judge = std::move(BitArray());
		u.hit = std::move(BitArray());
		u.judgeReady = false;
		u.open = false;
		u.dirty = false;
		--openCount;
	}

	void closeAll() {
		for (Unit& u : units) {
			if (u.open) closeUnit(u);
			else {
				// Judge-only warm units are not open; drop their flat cache
				// and bits too so closeAll really closes everything.
				if (u.warm) { u.freeWarm(); --warmCount; }
				u.freeBits();
			}
		}
		lru.clear();
		warmLru.clear();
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

	// Seek-table route for a pristine loaded FVC6 file. Returns SIZE_MAX
	// when the seek map is stale or unavailable (caller binary-searches).
	size_t findUnitByDoublePos(double pos, bool forInsert) const {
		if (!fileSeekValid || !haveFile6 || units.empty()
			|| units.size() != fileParsed6.hdr.shardCount
			|| fileParsed6.seekOffsets.empty()) return SIZE_MAX;
		const uint64_t key = chart_keyOfPos(pos);
		if (key < units[0].startKey) return forInsert ? units.size() : 0;
		const uint32_t s = fileParsed6.shardForPosition(pos);
		if (s >= units.size()) return forInsert ? units.size() : 0;
		return (size_t)s;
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

	// Legacy corrupt-unit fallback: a closed unit that cannot warm yields
	// zeroed getNote_pos()/getNote_kind() values. Keep the pre-refactor
	// editor behavior by matching the same global id range the same way.
	static inline bool corruptKindMatches(uint64_t k, uint32_t index, uint32_t lane,
			int32_t strumlineCount) {
		return (uint32_t)(k >> 32) == index
			&& chart_effective_lane((uint32_t)(k & 0xFFu), strumlineCount) == lane;
	}
	template <bool Reverse>
	int64_t findRangeMatchFallback(int64_t fromId, int64_t toId, uint32_t index,
			uint32_t lane, int32_t strumlineCount) {
		if (!Reverse) {
			for (int64_t i = fromId; i <= toId; ++i)
				if (corruptKindMatches(getNote_kind(i), index, lane, strumlineCount)) return i;
		} else {
			for (int64_t i = toId + 1; i-- > fromId; )
				if (corruptKindMatches(getNote_kind(i), index, lane, strumlineCount)) return i;
		}
		return -1;
	}
	void appendLaneIndexFallback(int64_t fromId, int64_t toId, int32_t strumlineCount,
			int32_t lane, int32_t index, std::vector<int64_t>& out) {
		for (int64_t i = fromId; i <= toId; ++i)
			if (corruptKindMatches(getNote_kind(i), (uint32_t)index, (uint32_t)lane,
				strumlineCount)) out.push_back(i);
	}

	// One unit's slice of a range query. Lazy leaves stay lazy; a unit that
	// cannot warm uses the legacy fallback path when requested.
	template <bool Reverse>
	int64_t findUnitRangeMatch(size_t ui, int64_t fromId, int64_t toId,
			uint32_t index, uint32_t lane, int32_t strumlineCount) {
		Unit& u = units[ui];
		const int64_t base = u.baseId;
		const int64_t end = base + (int64_t)u.size();
		if (end <= fromId || base > toId || end <= base) return -1;
		const int64_t loId = std::max(fromId, base);
		const int64_t hiId = std::min(toId, end - 1);
		if (loId > hiId) return -1;
		if (!u.open && !u.warm) {
			if (!ensureWarm(ui))
				return findRangeMatchFallback<Reverse>(loId, hiId, index, lane, strumlineCount);
		}
		const size_t lo = (size_t)(loId - base);
		const size_t hi = (size_t)(hiId - base);
		int64_t found = -1;
		u.scanPlaneMatches<Reverse>(lo, hi, strumlineCount, (int32_t)lane, (int32_t)index,
			[&](size_t rank) { found = base + (int64_t)rank; return false; });
		return found;
	}

	void appendUnitLaneIndexMatches(size_t ui, int64_t fromId, int64_t toId,
			int32_t strumlineCount, int32_t lane, int32_t index,
			std::vector<int64_t>& out, bool corruptFallback) {
		Unit& u = units[ui];
		const int64_t base = u.baseId;
		const int64_t end = base + (int64_t)u.size();
		if (end <= fromId || base > toId || end <= base) return;
		const int64_t lo = std::max(fromId, base);
		const int64_t hi = std::min(toId, end - 1);
		if (lo > hi) return;
		if (!u.open && !u.warm) {
			if (!ensureWarm(ui)) {
				if (corruptFallback)
					appendLaneIndexFallback(lo, hi, strumlineCount, lane, index, out);
				return;
			}
		}
		u.collectLaneIndex(strumlineCount, lane, index,
			(size_t)(lo - base), (size_t)(hi - base), base, out);
	}

	// First (or last) matching note in [fromId, toId] by index/lane planes.
	// Lazy leaves stay lazy, so editor lookups never materialize them.
	template <bool Reverse>
	int64_t findRangeMatch(int64_t fromId, int64_t toId, uint32_t index, uint32_t lane,
			int32_t strumlineCount) {
		const int64_t len = (int64_t)size();
		if (fromId < 0) fromId = 0;
		if (toId >= len) toId = len - 1;
		if (fromId > toId) return -1;
		if (!Reverse) {
			size_t ui = unitById(fromId);
			for (; ui < units.size(); ++ui) {
				Unit& u = units[ui];
				const int64_t base = u.baseId;
				const int64_t end = base + (int64_t)u.size();
				if (end <= fromId) continue;
				if (base > toId) break;
				if (end <= base) continue;
				const int64_t found = findUnitRangeMatch<false>(ui, fromId, toId, index, lane,
					strumlineCount);
				if (found >= 0) return found;
			}
			return -1;
		}
		size_t ui = unitById(toId);
		for (;;) {
			Unit& u = units[ui];
			const int64_t base = u.baseId;
			const int64_t end = base + (int64_t)u.size();
			if (end > fromId && base <= toId && end > base) {
				const int64_t found = findUnitRangeMatch<true>(ui, fromId, toId, index, lane,
					strumlineCount);
				if (found >= 0) return found;
			}
			if (ui == 0 || base <= fromId) break;
			--ui;
		}
		return -1;
	}

	double positionAtId(int64_t id) {
		const size_t ui = unitById(id);
		Unit& u = units[ui];
		if (!u.open && !u.warm) {
			if (!ensureWarm(ui)) return 0.0;
		}
		return u.positionAtRank((size_t)(id - u.baseId));
	}

	void appendLaneIndexMatches(int64_t fromId, int64_t toId, int32_t strumlineCount,
			int32_t lane, int32_t index, std::vector<int64_t>& out,
			bool corruptFallback = true) {
		if (fromId < 0) fromId = 0;
		if (toId >= totalNotes) toId = totalNotes - 1;
		if (fromId > toId) return;
		size_t ui = unitById(fromId);
		for (; ui < units.size(); ++ui) {
			Unit& u = units[ui];
			const int64_t base = u.baseId;
			const int64_t end = base + (int64_t)u.size();
			if (end <= fromId) continue;
			if (base > toId) break;
			if (end <= base) continue;
			appendUnitLaneIndexMatches(ui, fromId, toId, strumlineCount, lane, index, out,
				corruptFallback);
		}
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
	size_t openShardCount() const { return openCount; }

	/** The editor keeps more decoded segments warm (hover-heavy reads). */
	void setEditorBudget(bool on) { editorBudget = on; }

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
		const size_t fast = findUnitByDoublePos(pos, false);
		if (fast != SIZE_MAX) return fast;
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
			// Every note in this unit sits at or after its start key:
			// a target below that is answered by the unit's first note
			// without decoding anything.
			if (targetKey < u.startKey) return base;
			if (!u.open && !u.warm) {
				if (!ensureWarm(ui)) {
					// Match getNote_pos()'s 0.0 fallback on a corrupt unit.
					if (0.0 < target) continue;
					return base;
				}
			}
			const size_t slot = u.lowerBoundInUnit(target);
			if (slot < u.size()) return base + (int64_t)slot;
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
			// If the target sits below this unit's start key, every note
			// here is above it — the first id is the answer.
			if (targetKey < u.startKey) return base;
			if (!u.open && !u.warm) {
				if (!ensureWarm(ui)) {
					if (0.0 <= target) continue;
					return base;
				}
			}
			const size_t slot = u.upperBoundInUnit(target);
			if (slot < u.size()) return base + (int64_t)slot;
		}
		return len;
	}

	struct NearWindow {
		int64_t firstId = 0;
		int64_t midId = 0;
		int64_t endId = 0;
		size_t ui = SIZE_MAX;
		int64_t base = 0;
		bool singleUnit() const { return ui != SIZE_MAX; }
	};

	// Resolve the id window [firstId, endId) for [loPos, hiPos] and the split
	// midId for position. If the whole window is in the first note's unit,
	// use local leaf bounds instead of two extra global bound searches.
	bool nearWindow(double loPos, double position, double hiPos,
			bool needMid, NearWindow& w) {
		const int64_t len = (int64_t)size();
		if (len <= 0) return false;
		w = NearWindow();
		w.firstId = lowerBoundPos(loPos);
		if (w.firstId >= len) return false;
		w.midId = w.firstId;
		w.endId = w.firstId;
		const size_t firstUi = unitById(w.firstId);
		if (firstUi < units.size()) {
			const Unit& u = units[firstUi];
			const int64_t base = u.baseId;
			if ((u.open || u.warm) && w.firstId >= base
					&& w.firstId < base + (int64_t)u.size()) {
				const uint64_t hiKey = chart_keyOfPos(hiPos);
				if (firstUi + 1 >= units.size() || hiKey < units[firstUi + 1].startKey) {
					const int64_t endId = base + (int64_t)u.upperBoundInUnit(hiPos);
					if (endId <= w.firstId) return false;
					w.endId = endId;
					if (needMid) {
						int64_t midId = base + (int64_t)u.lowerBoundInUnit(position);
						if (midId < w.firstId) midId = w.firstId;
						if (midId > endId) midId = endId;
						w.midId = midId;
					}
					w.ui = firstUi;
					w.base = base;
					return true;
				}
			}
		}
		w.endId = upperBoundPos(hiPos);
		if (w.endId <= w.firstId) return false;
		if (needMid) {
			w.midId = lowerBoundPos(position);
			if (w.midId < w.firstId) w.midId = w.firstId;
			if (w.midId > w.endId) w.midId = w.endId;
		}
		return true;
	}

	// Direct leaf/plane scans for the editor slot queries. Lazy leaves are
	// read in place so a hover query never materializes a full leaf.
	int64_t findNoteAt(uint32_t index, uint32_t lane, double position, int32_t strumlineCount) {
		const int64_t len = (int64_t)size();
		if (len <= 0) return -1;
		const uint64_t targetKey = chart_keyOfPos(position);
		size_t ui = unitForPos(position);
		if (ui == SIZE_MAX) return -1;
		for (; ui < units.size(); ++ui) {
			Unit& u = units[ui];
			const int64_t base = u.baseId;
			if (targetKey < u.startKey) return -1;
			if (u.size() == 0) continue;
			if (!u.open && !u.warm) {
				if (!ensureWarm(ui)) {
					if (position > 0.0) continue;
					for (int64_t i = base; i < len; ++i) {
						const double p = getNote_pos(i);
						if (p != position) break;
						const uint64_t k = getNote_kind(i);
						if ((uint32_t)(k >> 32) != index) continue;
						if (chart_effective_lane((uint32_t)(k & 0xFFu), strumlineCount) != lane)
							continue;
						return i;
					}
					return -1;
				}
			}
			const int64_t r = u.findNoteAt(index, lane, position, strumlineCount);
			if (r >= 0) return base + r;
			if (u.lastPos() > position) return -1;
		}
		return -1;
	}

	int64_t findNoteNear(int32_t index, int32_t lane, double position, double tolerance,
			int32_t strumlineCount) {
		const int64_t len = (int64_t)size();
		if (len <= 0) return -1;
		const double loPos = position - tolerance;
		const double hiPos = position + tolerance;
		NearWindow w;
		if (!nearWindow(loPos, position, hiPos, true, w)) return -1;
		int64_t right = -1;
		int64_t left = -1;
		if (w.singleUnit()) {
			if (w.midId < w.endId)
				right = findUnitRangeMatch<false>(w.ui, w.midId, w.endId - 1,
					(uint32_t)index, (uint32_t)lane, strumlineCount);
			if (right >= 0 && positionAtId(right) == position) return right;
			if (w.midId > w.firstId)
				left = findUnitRangeMatch<true>(w.ui, w.firstId, w.midId - 1,
					(uint32_t)index, (uint32_t)lane, strumlineCount);
		} else {
			if (w.midId < w.endId)
				right = findRangeMatch<false>(w.midId, w.endId - 1, (uint32_t)index,
					(uint32_t)lane, strumlineCount);
			if (right >= 0 && positionAtId(right) == position) return right;
			if (w.midId > w.firstId)
				left = findRangeMatch<true>(w.firstId, w.midId - 1, (uint32_t)index,
					(uint32_t)lane, strumlineCount);
		}
		// Ties keep the earlier id, matching the old ascending scan. A
		// reverse scan finds the last id of a duplicate-position run, so
		// move it back to the first matching id of that run.
		if (left >= 0 && left > w.firstId) {
			const double pLeft = positionAtId(left);
			if (positionAtId(left - 1) == pLeft) {
				const int64_t runStart = lowerBoundPos(pLeft);
				const int64_t earliest = findRangeMatch<false>(
					std::max(runStart, w.firstId), left, (uint32_t)index, (uint32_t)lane,
					strumlineCount);
				if (earliest >= 0) left = earliest;
			}
		}
		int64_t best = -1;
		double bestDist = 0.0;
		if (left >= 0) {
			const double p = positionAtId(left);
			best = left;
			bestDist = p > position ? p - position : position - p;
		}
		if (right >= 0) {
			const double p = positionAtId(right);
			const double d = p > position ? p - position : position - p;
			if (best < 0 || d < bestDist) {
				best = right;
				bestDist = d;
			}
		}
		return best;
	}

	int64_t findNotesNear(int32_t index, int32_t lane, double position, double tolerance,
			int32_t strumlineCount, std::vector<int64_t>& out) {
		out.clear();
		const int64_t len = (int64_t)size();
		if (len <= 0) return 0;
		const double loPos = position - tolerance;
		const double hiPos = position + tolerance;
		NearWindow w;
		if (!nearWindow(loPos, position, hiPos, false, w)) return 0;
		if (w.singleUnit()) {
			appendUnitLaneIndexMatches(w.ui, w.firstId, w.endId - 1, strumlineCount, lane, index,
				out, true);
			return (int64_t)out.size();
		}
		appendLaneIndexMatches(w.firstId, w.endId - 1, strumlineCount, lane, index, out, true);
		return (int64_t)out.size();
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
		openCount = 0;
		lru.clear();
		warmCount = 0;
		warmLru.clear();
		haveFile = false;
		haveFile6 = false;
		fileSeekValid = false;
		std::vector<uint8_t>().swap(fileBytes);
		fileParsed = Fvc5Parsed();
		fileParsed6 = fvc6::ParsedFile();
		decodeScratch = fvc6::DecodeScratch();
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

	// Ambient-note occlusion: every global id in [fromId, toId] whose
	// (clamped lane, index) matches. The scan uses the SOA lane/index
	// planes directly; no ChartNote is built and no position/duration
	// plane is read. The index stays the full 32-bit column value.
	void collectRangeMatches(int32_t strumlineCount, int32_t lane, int32_t index,
			int64_t fromId, int64_t toId, std::vector<int64_t>& out, int64_t& outLen) {
		out.clear();
		outLen = 0;
		if (totalNotes <= 0 || lane < 0 || index < 0) return;
		if (fromId < 0) fromId = 0;
		if (toId >= totalNotes) toId = totalNotes - 1;
		if (fromId > toId) return;
		appendLaneIndexMatches(fromId, toId, strumlineCount, lane, index, out, false);
		outLen = (int64_t)out.size();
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
	size_t routeOf(double pos) const {
		const size_t fast = findUnitByDoublePos(pos, true);
		if (fast != SIZE_MAX) return fast;
		return findUnitByPos(chart_keyOfPos(pos));
	}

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
		fileSeekValid = false;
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
		size_t ui = findUnitByDoublePos(cn.pos, true);
		if (ui == SIZE_MAX) ui = findUnitByPos(pos);
		fileSeekValid = false;
		if (ui == units.size()) {
			Unit u;
			u.startKey = pos - (pos % SHARD_TICKS());
			u.open = true;
			u.dirty = true;
			u.noteCount = 0;
			u.judge.init(0);
			u.hit.init(0);
			units.insert(units.begin(), std::move(u));
			for (size_t& idx : lru) ++idx;
			for (size_t& idx : warmLru) ++idx;
			modifiedBits.insert(0, true);
			++openCount;
			rebuildTotals();
			lastUnit = 0;
			ui = 0;
			touch(0);
		}
		else {
			ensureOpen(ui);
			if (ui + 1 == units.size() && units[ui].live() != 0) {
				const uint64_t maxPos = chart_keyOf(units[ui].note(units[ui].live() - 1));
				if (pos > maxPos && pos - units[ui].startKey >= SHARD_TICKS()) {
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
					++openCount;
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
		fileSeekValid = false;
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
		fileSeekValid = false;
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
		fileSeekValid = false;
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
		fileSeekValid = false;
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
			for (size_t k = 0; k < lru.size(); ) {
				if (lru[k] == ui) { lru.erase(lru.begin() + (long)k); continue; }
				if (lru[k] > ui) --lru[k];
				++k;
			}
			for (size_t k = 0; k < warmLru.size(); ) {
				if (warmLru[k] == ui) { warmLru.erase(warmLru.begin() + (long)k); continue; }
				if (warmLru[k] > ui) --warmLru[k];
				++k;
			}
			if (u.warm) { u.freeWarm(); --warmCount; }
			u.freeBlock();
			// F16: move-assign frees the buffers (see closeUnit).
			u.judge = std::move(BitArray());
			u.hit = std::move(BitArray());
			if (u.open) { u.open = false; --openCount; }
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
			u.baseId = base;
			base += (int64_t)s.noteCount;
			u.image = std::move(s.image);
			u.imageIsFvc5 = s.imageIsFvc5;
			u.fromFile = s.fromFile;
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

	// FVC6 cold adoption: every unit references one independently
	// compressed time shard in the loaded file. The parsed view is rebuilt
	// over OUR buffer (the caller's P views the buffer being moved).
	void adoptColdFvc6(std::vector<uint8_t>&& bytes, fvc6::ParsedFile& P, std::vector<Segment>&& segs) {
		adoptSegments(std::move(segs));
		fileBytes = std::move(bytes);
		// ParsedFile holds its own owned directory vectors (no pointers into
		// the file bytes), so the parsed view moves with the buffer without
		// a second full-file parse.
		fileParsed6 = std::move(P);
		fileParsed6.dir = fileParsed6.dirOwned.empty() ? nullptr : fileParsed6.dirOwned.data();
		if (!fileParsed6.ok || fileParsed6.dirOwned.size() != fileParsed6.hdr.shardCount
				|| fileParsed6.offsets.size() != fileParsed6.hdr.shardCount) {
			haveFile6 = false;
			fileParsed6 = fvc6::ParsedFile();
			return;
		}
		haveFile6 = true;
		fileSeekValid = !fileParsed6.seekOffsets.empty()
			&& fileParsed6.hdr.shardCount == units.size();
		for (size_t ui = 0; ui < units.size(); ++ui) {
			Unit& u = units[ui];
			if (!u.fromFile || u.segIndex >= fileParsed6.hdr.shardCount) continue;
			u.startKey = chart_keyOfPos(fileParsed6.dir[u.segIndex].basePos());
		}
		prewarmLoadedFvc6();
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
	bool snapshotTo(std::vector<uint8_t>& out) {
		// v4: the whole chart to a fresh FVC5 byte image. One serial
		// training pass warms the codec models; per-segment images then
		// encode on the thread pool. (The deferred writer runs this off
		// the game thread; writeTo/save() just hand it the bytes.)
		std::vector<ChartNote> exportBuf;
		std::vector<ChartNote> all;
		// First note of each unit inside `all` (SIZE_MAX: the unit
		// contributes nothing). Used to re-key the units below.
		std::vector<size_t> unitFirst(units.size(), SIZE_MAX);
		{
			for (size_t ui = 0; ui < units.size(); ++ui) {
				Unit& u = units[ui];
				const size_t before = all.size();
				if (u.open && u.live() > 0) {
					// v6: open AND warm units both read the leaves
					u.quadExport(exportBuf);
					all.insert(all.end(), exportBuf.begin(), exportBuf.end());
				}
				else if (u.warm) {
					u.quadExport(exportBuf);
					all.insert(all.end(), exportBuf.begin(), exportBuf.end());
				}
				else if (u.imageIsFvc5 && haveFile) {
					// v4.1: cold FVC5 unit — decode its segment on demand
					std::vector<ChartNote> notes;
					if (!fvc5_decodeSeg(fileParsed, u.segIndex, notes)
						|| notes.size() != u.noteCount) return false;
					all.insert(all.end(), notes.begin(), notes.end());
				}
				else if (u.noteCount > 0) {
					// closed FVC6 shard: decode its own image (loaded-file
					// reference or owned post-edit image).
					std::vector<ChartNote> notes;
					if (!decodeUnitImage(ui, notes)) return false;
					all.insert(all.end(), notes.begin(), notes.end());
				}
				if (all.size() != before) unitFirst[ui] = before;
			}
		}
		// FVC6: reset the router to its default domain, re-key every unit
		// from its first note, and encode the whole chart as adaptive time
		// shards. There is no global scale/dictionary/segment pass.
		chart_router_reset();
		for (size_t ui = 0; ui < units.size(); ++ui) {
			if (unitFirst[ui] == SIZE_MAX) continue;
			units[ui].startKey = chart_keyOf(all[unitFirst[ui]]);
		}
		lastUnit = 0;
		if (!std::is_sorted(all.begin(), all.end(),
			[](const ChartNote& a, const ChartNote& b) { return a.pos < b.pos; })) {
			std::stable_sort(all.begin(), all.end(),
				[](const ChartNote& a, const ChartNote& b) { return a.pos < b.pos; });
		}
		return fvc6::encodeFile(all.data(), all.size(), out, fvc6::encodeThreads());
	}

	bool isSorted() {
		uint64_t prev = 0;
		for (Unit& u : units) {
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
		if (u.fromFile && haveFile6 && u.segIndex < fileParsed6.hdr.shardCount)
			return fileParsed6.dir[u.segIndex].compressedBytes;
		return u.dirty ? 0 : u.image.size();
	}
	uint64_t blobNoteCount(size_t si) const {
		const Unit& u = units.at(si);
		if (u.fromFile && haveFile6) return u.noteCount;
		return (u.dirty || u.image.empty()) ? 0 : u.noteCount;
	}
	void forceCloseShard(size_t si) { closeUnit(units.at(si)); }
	void forceCloseAll() { closeAll(); }
	size_t openShardCountPublic() const { return openCount; }
	bool modifiedBit(size_t si) const { return modifiedBits.get(si); }
	size_t segmentCount() const { return units.size(); }
	void testMarkModified(size_t si) {
		ensureOpen(si);
		fileSeekValid = false;
		units[si].dirty = true;
		modifiedBits.set(si, true);
	}

	// debug/test introspection for the warm/cold state
	struct WarmInfo { bool haveFile; size_t units, warm, open; size_t u0Count; bool u0Warm, u0IsFvc5; size_t u0ImageBytes; };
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
		w.warm = warmCount;
		w.open = openCount;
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
			else if (u.fromFile && haveFile6 && u.segIndex < fileParsed6.hdr.shardCount) {
				p = fileParsed6.dir[u.segIndex].basePos();
			}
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
	inline bool writeNote(ChartNote& outNote, double time_ms, int lane, double sustain_ms, bool mustHitSection, bool isPsychV1, bool isVSlice, int totalColumns, int noteType = 0) {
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
		// The fourth Psych note field is the notetype id (0 = normal note).
		const int type = (noteType >= 0 && noteType <= 0xFFFFFF) ? noteType : 0;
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
		using NoteFn = void(*)(void* ud, double t, int lane, double sus, int type, bool mustHit);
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
		int p_type = 0;
		struct PendingPsych { double t; int lane; double sus; int type; };
		std::vector<PendingPsych> pending;
		bool mustHit = true;
		bool anyNote = false;

		void fire() {
			if (!noteFn) return;
			// VSlice notes have no section state and fire immediately.
			if (!psychSemantics && haveT && haveD) { noteFn(ud, t, d, l, 0, true); anyNote = true; }
		}
		void queuePsychNote() {
			if (p_lane < 0) return;
			pending.push_back(PendingPsych{ p_t, p_lane, p_sus, p_type });
		}
		// Psych sections can put mustHitSection after sectionNotes, so notes
		// wait for the section object to close before their side is resolved.
		void flushSection() {
			if (noteFn) {
				for (const PendingPsych& p : pending) {
					noteFn(ud, p.t, p.lane, p.sus, p.type, mustHit);
					anyNote = true;
				}
			}
			pending.clear();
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
				if (W->st.back().inSectObj) {
					W->flushSection();                // emit with the section's final side
					W->mustHit = true;                // section default
				}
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
					W->p_type = 0;
				}
			}
			W->st.push_back(f);
			return true;
		}
		bool EndArray(SizeType) {
			if (!W->st.empty()) {
				if (W->st.back().inNoteElems && W->st.back().noteElem >= 2)
					W->queuePsychNote();   // Psych note waits for its section's side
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
				case 3: W->p_type = (v >= 0.0 && v <= 16777215.0) ? (int)v : 0; break;
				}
				++f.noteElem;
			}
			return true;
		}
	};

	void transpileJsonToFvc(const char* jsonPath) {
		// Read the JSON once into memory: the DOM parse and the SAX note
		// pass reuse the same buffer with rapidjson::MemoryStream.
		std::ifstream ifs(jsonPath, std::ios::binary);
		if (!ifs) {
			return;
		}
		std::string jsonData((std::istreambuf_iterator<char>(ifs)),
			std::istreambuf_iterator<char>());
		ifs.close();
		if (jsonData.empty()) {
			return;
		}
		rapidjson::Document doc;
		{
			rapidjson::MemoryStream ms(jsonData.data(), jsonData.size());
			doc.ParseStream(ms);
		}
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

		// Single SAX note pass: the old census/grid passes only fed the
		// unused FVC5 stream encoder. Notes are collected, sorted once, and
		// encoded straight to FVC6.
		struct Collector {
			ChartFileReader* self = nullptr;
			int totalColumns = 4;
			bool isVSlice = false, isPsychV1 = false;
			std::vector<ChartNote>* notes = nullptr;
			static void note(void* ud, double t, int lane, double sus, int type, bool mustHit) {
				Collector* c = (Collector*)ud;
				ChartNote cn;
				if (!c->self->writeNote(cn, t, lane, sus, mustHit, c->isPsychV1, c->isVSlice,
					c->totalColumns, type)) return;
				c->notes->push_back(cn);
			}
		};
		std::vector<ChartNote> collected;
		{
			Collector col;
			col.self = this;
			col.totalColumns = totalColumns;
			col.isVSlice = isVSlice;
			col.isPsychV1 = isPsychV1;
			col.notes = &collected;
			JsonNoteWalk walk;
			walk.ud = &col;
			walk.noteFn = &Collector::note;
			walk.psychSemantics = isPsych;
			walk.psychV1 = isPsychV1;
			JsonSaxHandler h;
			h.W = &walk;
			rapidjson::MemoryStream ms(jsonData.data(), jsonData.size());
			rapidjson::Reader reader;
			reader.Parse(ms, h);
		}
		if (collected.empty()) {
			out.close();
			std::remove(fvcPath.c_str());
			return;
		}
		std::stable_sort(collected.begin(), collected.end(),
			[](const ChartNote& a, const ChartNote& b) { return a.pos < b.pos; });
		chart_router_reset();
		std::vector<uint8_t> file;
		if (!fvc6::encodeFile(collected.data(), collected.size(), file, fvc6::encodeThreads())) {
			out.close();
			std::remove(fvcPath.c_str());
			return;
		}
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

		// ---- FVC6: adaptive time shards, SOA planes ----
		if (std::memcmp(magic, "FVC6", 4) == 0) {
			std::vector<uint8_t> fileBytes((size_t)fileSize);
			in.read(reinterpret_cast<char*>(fileBytes.data()), fileSize);
			if (in.gcount() != fileSize) return false;
			in.close();
			fvc6::ParsedFile P;
			if (!fvc6::parseFile(fileBytes.data(), fileBytes.size(), P)) return false;
			chart_router_reset();
			std::vector<ShardedNoteStore::Segment> loadedSegments;
			loadedSegments.reserve(P.hdr.shardCount);
			for (uint32_t i = 0; i < P.hdr.shardCount; ++i) {
				ShardedNoteStore::Segment seg;
				seg.startKey = chart_keyOfPos(P.dir[i].basePos());
				seg.noteCount = P.dir[i].noteCount;
				seg.fromFile = true;
				seg.segIndex = i;
				loadedSegments.push_back(std::move(seg));
			}
			std::unique_lock<std::shared_mutex> lk(dataMutex);   // writer: exclusive
			store.adoptColdFvc6(std::move(fileBytes), P, std::move(loadedSegments));
			return true;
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
					seg.image.assign(ip, ip + d.bytes);
					seg.imageIsFvc5 = true;   // v4.1: raw segment image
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
			bool fvcCurrent = true;
			{
				std::ifstream fvcHead(pathStr, std::ios::binary);
				char head[6] = { 0, 0, 0, 0, 0, 0 };
				if (!fvcHead.read(head, 6) || fvcHead.gcount() != 6) {
					fvcCurrent = false;
				}
				else if (std::memcmp(head, "FVC5", 4) == 0) {
					// Legacy FVC5 is stale when a sibling JSON exists; only a
					// standalone FVC5 (no JSON) is still loaded directly.
					fvcCurrent = false;
				}
				else if (std::memcmp(head, "FVC6", 4) == 0) {
					const uint16_t ver = (uint16_t)((uint8_t)head[4]
						| ((uint16_t)(uint8_t)head[5] << 8));
					fvcCurrent = (ver == fvc6::kFileVersion);
				}
				else fvcCurrent = false;
				fvcHead.close();
			}
			if (!fvcCurrent) {
				const std::string jsonPath = pathStr.substr(0, pathStr.length() - 4) + ".json";
				std::ifstream jsonTest(jsonPath);
				const bool jsonExists = jsonTest.good();
				jsonTest.close();
				if (jsonExists) transpileJsonToFvc(jsonPath.c_str());
			}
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
					char head[6] = { 0, 0, 0, 0, 0, 0 };
					if (fvcHead.read(head, 6) && fvcHead.gcount() == 6) {
						if (std::memcmp(head, "FVC5", 4) == 0) {
							// Opening a .json path: an old FVC5 cache beside it must
							// be replaced by fresh FVC6.
							fvcIsCurrent = false;
						}
						else if (std::memcmp(head, "FVC6", 4) == 0) {
							const uint16_t ver = (uint16_t)((uint8_t)head[4]
								| ((uint16_t)(uint8_t)head[5] << 8));
							fvcIsCurrent = (ver == fvc6::kFileVersion);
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
		store.collectRangeMatches(strumlineCount, lane, index, fromIndex, toIndex,
			rangeBlock, rangeBlockLength);
		return rangeBlockLength;
	}

	// Exact (index, lane, position) lookup with the lock already held.
	// `strumlineCount` <= 0 compares the raw stored lane.
	int64_t findNoteAtLocked(uint32_t index, uint32_t lane, double position,
	    int32_t strumlineCount = 0) {
		return store.findNoteAt(index, lane, position, strumlineCount);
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
			for (const ClipNote& cn : clipboard) {
				const double abs = anchorPos + cn.position;
				const uint32_t landIndex = (uint32_t)wrapMod((int64_t)originIndex + ((int64_t)cn.index - (int64_t)anchor.index), mania);
				const uint32_t landLane = (uint32_t)wrapMod((int64_t)originLane + ((int64_t)cn.lane - (int64_t)anchor.lane), strumlineCount);
				if (findNoteAtLocked(landIndex, landLane, abs) >= 0) continue;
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
		    strumlineCount);
	}

	// Exact (index, lane, position) lookup with the RAW stored lane — the
	// paste occupancy test (the landing lane is already wrapped).
	int64_t findNoteAtSlot(int32_t index, int32_t lane, double position) {
		std::shared_lock<std::shared_mutex> lk(dataMutex);   // reader: shared
		return findNoteAtLocked((uint32_t)index, (uint32_t)lane, position, 0);
	}

	// Nearest note of (index, lane) inside [position - tolerance, position + tolerance].
	int64_t findNoteNear(int32_t index, int32_t lane, double position, double tolerance, int32_t strumlineCount) {
		std::shared_lock<std::shared_mutex> lk(dataMutex);   // reader: shared
		return store.findNoteNear(index, lane, position, tolerance, strumlineCount);
	}

	// Every note of (index, lane) inside the tolerance window, ascending —
	// fills the persistent range block (read back with getRangeNoteAt).
	int64_t findNotesNear(int32_t index, int32_t lane, double position, double tolerance, int32_t strumlineCount) {
		rangeBlockLength = 0;
		std::shared_lock<std::shared_mutex> lk(dataMutex);   // reader: shared
		rangeBlockLength = store.findNotesNear(index, lane, position, tolerance,
			strumlineCount, rangeBlock);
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