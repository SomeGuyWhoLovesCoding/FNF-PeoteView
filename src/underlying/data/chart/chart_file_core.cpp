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
#include <filesystem>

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

#include "./include/fvc_format.h"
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

class ShardedNoteStore {
public:
	struct Unit {
		int64_t sec = 0;
		uint64_t noteCount = 0;
		double firstPos = 0.0;
		double lastPos = 0.0;
		int64_t baseId = 0;
		std::vector<ChartNote> notes;
		std::vector<uint64_t> extras;
		bool bitsInit = false;
		FlagBits judge;
		FlagBits hit;
	};

	std::vector<Unit> units;
	int64_t totalNotes = 0;
	mutable size_t lastUnit = 0;

	struct TimeCursor {
		bool active = false;
		double to = 0.0, skipGap = 0.0;
		size_t ui = 0;
		size_t local = 0;
		ChartNote out{};
		int64_t outId = -1;
		uint64_t outExtra = 0;
		int64_t skipLo = -1;
		int64_t skipHi = -1;
		bool skipGroupsPending = false;
	};
	TimeCursor tc;

	struct SkipGroup {
		uint32_t lane = 0;
		uint32_t idx = 0;
		uint32_t type = 0;
		uint64_t count = 0;
	};
	std::vector<SkipGroup> skipGroups;
	uint64_t skipTotal = 0ull;

	struct JudgeCursor {
		bool active = false;
		size_t ui = 0;
		size_t local = 0;
		int64_t outId = -1;
		double outPos = 0.0;
		double outDur = 0.0;
		uint64_t outKind = 0;
	};
	JudgeCursor jc;

	static inline int64_t secondOf(double pos) {
		const double f = std::floor(pos);
		if (!(f == f)) return 0;
		if (f < -9000000000000000.0) return -9000000000000000LL;
		if (f > 9000000000000000.0) return 9000000000000000LL;
		return (int64_t)f;
	}

	static inline bool posLess(const ChartNote& n, double v) { return n.pos < v; }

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

	ShardedNoteStore() = default;
	~ShardedNoteStore() = default;
	ShardedNoteStore(const ShardedNoteStore&) = delete;
	ShardedNoteStore& operator=(const ShardedNoteStore&) = delete;

	int64_t size() const { return totalNotes; }
	bool empty() const { return totalNotes == 0; }
	size_t shardCount() const { return units.size(); }

	void clear() {
		units.clear();
		totalNotes = 0;
		lastUnit = 0;
		tc = TimeCursor();
	}

	bool adoptDecoded(std::vector<ChartNote>&& all, std::vector<uint64_t>&& extraIn = std::vector<uint64_t>()) {
		clear();
		struct Pair { ChartNote n; uint64_t e; };
		std::vector<Pair> pairs;
		pairs.reserve(all.size());
		const bool haveExtras = extraIn.size() == all.size();
		for (size_t i = 0; i < all.size(); ++i) {
			Pair p;
			p.n = all[i];
			p.e = haveExtras ? extraIn[i] : 0ull;
			pairs.push_back(p);
		}
		bool sorted = true;
		for (size_t i = 1; i < pairs.size(); ++i)
			if (pairs[i].n.pos < pairs[i - 1].n.pos) { sorted = false; break; }
		if (!sorted) {
			std::stable_sort(pairs.begin(), pairs.end(), [](const Pair& a, const Pair& b) { return a.n.pos < b.n.pos; });
		}
		size_t i = 0;
		while (i < pairs.size()) {
			const int64_t sec = secondOf(pairs[i].n.pos);
			size_t j = i + 1;
			while (j < pairs.size() && secondOf(pairs[j].n.pos) == sec) ++j;
			Unit u;
			u.sec = sec;
			u.notes.reserve(j - i);
			u.extras.reserve(j - i);
			for (size_t k = i; k < j; ++k) {
				u.notes.push_back(pairs[k].n);
				u.extras.push_back(pairs[k].e);
			}
			u.noteCount = u.notes.size();
			u.firstPos = u.notes.front().pos;
			u.lastPos = u.notes.back().pos;
			units.push_back(std::move(u));
			i = j;
		}
		rebuildTotals();
		return true;
	}

	uint64_t getNoteExtra(int64_t id) const {
		if (id < 0 || id >= totalNotes) return 0ull;
		const size_t ui = unitById(id);
		if (ui >= units.size()) return 0ull;
		const Unit& u = units[ui];
		const size_t local = (size_t)(id - u.baseId);
		if (local >= u.extras.size()) return 0ull;
		return u.extras[local];
	}

	void setNoteExtra(int64_t id, uint64_t extra) {
		if (id < 0 || id >= totalNotes) return;
		const size_t ui = unitById(id);
		if (ui >= units.size()) return;
		Unit& u = units[ui];
		const size_t local = (size_t)(id - u.baseId);
		if (local >= u.extras.size()) return;
		u.extras[local] = extra;
	}

	void collectAll(std::vector<ChartNote>& notes, std::vector<uint64_t>& extras) const {
		notes.clear();
		extras.clear();
		size_t total = 0;
		for (const auto& u : units) total += u.notes.size();
		notes.reserve(total);
		extras.reserve(total);
		for (const auto& u : units) {
			for (size_t i = 0; i < u.notes.size(); ++i) {
				notes.push_back(u.notes[i]);
				extras.push_back(i < u.extras.size() ? u.extras[i] : 0ull);
			}
		}
	}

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

	bool noteAt(int64_t id, ChartNote& out) {
		if (id < 0 || id >= totalNotes) return false;
		const size_t ui = unitById(id);
		if (ui >= units.size()) return false;
		const Unit& u = units[ui];
		const size_t local = (size_t)(id - u.baseId);
		if (local >= u.notes.size()) return false;
		out = u.notes[local];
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
		if (u.extras.size() < u.notes.size() - 1) u.extras.resize(u.notes.size() - 1, 0ull);
		u.extras.insert(u.extras.begin() + (long)slot, 0ull);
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
		if (units[ui].sec != secondOf(cn.pos)) return add(cn);
		Unit& u = units[ui];
		size_t slot = (size_t)(id - u.baseId);
		if (slot > u.notes.size()) slot = u.notes.size();
		u.notes.insert(u.notes.begin() + (long)slot, cn);
		if (u.extras.size() < u.notes.size() - 1) u.extras.resize(u.notes.size() - 1, 0ull);
		u.extras.insert(u.extras.begin() + (long)slot, 0ull);
		if (u.bitsInit) { u.judge.insertBlock(slot, 1); u.hit.insertBlock(slot, 1); }
		u.noteCount = u.notes.size();
		rebuildTotals();
		return units[ui].baseId + (int64_t)slot;
	}

	void insertPlanned(size_t ui, size_t slot, const ChartNote* cns, size_t m, const uint64_t* exts = nullptr) {
		if (ui >= units.size() || m == 0) return;
		Unit& u = units[ui];
		if (slot > u.notes.size()) slot = u.notes.size();
		u.notes.insert(u.notes.begin() + (long)slot, cns, cns + m);
		if (u.extras.size() < u.notes.size() - m) u.extras.resize(u.notes.size() - m, 0ull);
		if (exts) u.extras.insert(u.extras.begin() + (long)slot, exts, exts + m);
		else u.extras.insert(u.extras.begin() + (long)slot, m, 0ull);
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
		int64_t shifted = 0;
		for (size_t ui = unitById(lo); ui < units.size(); ++ui) {
			Unit& u = units[ui];
			if (u.baseId > hi) break;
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
		{
			Unit& u = units[ui];
			const size_t local = (size_t)(id - u.baseId);
			if (local >= u.notes.size()) return;
			u.notes.erase(u.notes.begin() + (long)local);
			if (local < u.extras.size()) u.extras.erase(u.extras.begin() + (long)local);
			if (u.bitsInit) { u.judge.eraseBlock(local, 1); u.hit.eraseBlock(local, 1); }
			u.noteCount = u.notes.size();
		}
		if (units[ui].notes.empty())
			units.erase(units.begin() + (long)ui);
		rebuildTotals();
	}

	int64_t replaceAtId(int64_t id, const ChartNote& cn) {
		if (id < 0 || id >= totalNotes) return -1;
		const size_t ui = unitById(id);
		if (ui >= units.size()) return -1;
		Unit& u = units[ui];
		const size_t local = (size_t)(id - u.baseId);
		if (local >= u.notes.size()) return -1;
		const uint64_t oldExtra = local < u.extras.size() ? u.extras[local] : 0ull;
		if (secondOf(cn.pos) != u.sec) {
			remove(id);
			const int64_t got = add(cn);
			if (got >= 0 && oldExtra > 0ull) setNoteExtra(got, oldExtra);
			return got;
		}
		size_t slot = local;
		if (cn.pos == u.notes[local].pos) {
			u.notes[local] = cn;
		} else {
			u.notes.erase(u.notes.begin() + (long)local);
			if (local < u.extras.size()) u.extras.erase(u.extras.begin() + (long)local);
			const auto it = std::upper_bound(u.notes.begin(), u.notes.end(), cn.pos,
				[](double v, const ChartNote& n) { return v < n.pos; });
			slot = (size_t)(it - u.notes.begin());
			u.notes.insert(it, cn);
			if (u.extras.size() < u.notes.size() - 1) u.extras.resize(u.notes.size() - 1, 0ull);
			u.extras.insert(u.extras.begin() + (long)slot, oldExtra);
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
	void setJudgeState(int64_t id, int state) {
		if (id < 0 || id >= totalNotes) return;
		const size_t ui = unitById(id);
		if (ui >= units.size()) return;
		Unit& u = units[ui];
		ensureBits(u);
		const uint64_t local = (uint64_t)(id - u.baseId);
		u.judge.set(local, (state & 1) != 0);
		u.hit.set(local, (state & 2) != 0);
	}
	void clearJudged() {
		for (auto& u : units) if (u.bitsInit) { u.judge.clearAll(); u.hit.clearAll(); }
	}

	bool seekFirstAtOrAfter(double target, size_t& outUi, size_t& outLocal) const {
		if (units.empty()) return false;
		size_t lo = 0, hi = units.size();
		while (lo < hi) {
			const size_t mid = lo + (hi - lo) / 2;
			if (unitLastPos(mid) < target) lo = mid + 1; else hi = mid;
		}
		while (lo < units.size()) {
			const Unit& u = units[lo];
			const auto it = std::lower_bound(u.notes.begin(), u.notes.end(), target, posLess);
			const size_t local = (size_t)(it - u.notes.begin());
			if (local < u.notes.size()) {
				outUi = lo;
				outLocal = local;
				return true;
			}
			++lo;
		}
		return false;
	}

	bool seekSkipLanding(size_t startUi, size_t startLocal, double last, double skipGap,
			size_t& outUi, size_t& outLocal) const {

		size_t scanUi = startUi;
		size_t scanLocal = startLocal;
		const size_t linearCap = 16;
		for (size_t scanned = 0; scanned < linearCap; ) {
			while (scanUi < units.size() && scanLocal >= units[scanUi].notes.size()) {
				++scanUi;
				scanLocal = 0;
			}
			if (scanUi >= units.size()) return false;
			if ((units[scanUi].notes[scanLocal].pos - last) >= skipGap) {
				outUi = scanUi;
				outLocal = scanLocal;
				return true;
			}
			++scanLocal;
			++scanned;
		}

		size_t lo = scanUi, hi = units.size();
		while (lo < hi) {
			const size_t mid = lo + (hi - lo) / 2;
			if ((unitLastPos(mid) - last) < skipGap) lo = mid + 1; else hi = mid;
		}
		if (lo >= units.size()) return false;
		const std::vector<ChartNote>& notes = units[lo].notes;
		size_t a = (lo == scanUi) ? scanLocal : 0;
		size_t b = notes.size();
		while (a < b) {
			const size_t mid = a + (b - a) / 2;
			if ((notes[mid].pos - last) < skipGap) a = mid + 1; else b = mid;
		}
		while (lo < units.size() && a >= units[lo].notes.size()) {
			++lo;
			a = 0;
		}
		if (lo >= units.size()) return false;
		outUi = lo;
		outLocal = a;
		return true;
	}

	int64_t timePrepare(double fromSec, double toSec, double skipGapSec) {
		skipGroups.clear();
		tc = TimeCursor();
		if (units.empty() || !(toSec > fromSec)) return 0;
		size_t ui = 0, local = 0;
		if (!seekFirstAtOrAfter(fromSec, ui, local)) return 0;
		if (!(units[ui].notes[local].pos < toSec)) return 0;
		tc.to = toSec;
		tc.skipGap = skipGapSec > 0.0 ? skipGapSec : 0.0;
		tc.ui = ui;
		tc.local = local;
		tc.active = true;
		return 1;
	}

	bool timeNext() {
		tc.skipLo = -1;
		tc.skipHi = -1;
		tc.skipGroupsPending = false;
		if (!tc.active) return false;
		while (tc.ui < units.size() && tc.local >= units[tc.ui].notes.size()) {
			++tc.ui;
			tc.local = 0;
		}
		if (tc.ui >= units.size()) {
			tc.active = false;
			return false;
		}
		const Unit& u = units[tc.ui];
		const ChartNote& n = u.notes[tc.local];
		const double p = n.pos;
		if (!(p < tc.to)) {
			tc.active = false;
			return false;
		}
		tc.out = n;
		tc.outId = u.baseId + (int64_t)tc.local;
		tc.outExtra = tc.local < u.extras.size() ? u.extras[tc.local] : 0ull;
		const int64_t emittedId = tc.outId;
		size_t nUi = tc.ui;
		size_t nLocal = tc.local + 1;
		while (nUi < units.size() && nLocal >= units[nUi].notes.size()) {
			++nUi;
			nLocal = 0;
		}
		if (tc.skipGap > 0.0 && nUi < units.size()) {
			const double np = units[nUi].notes[nLocal].pos;
			if (np > p && (np - p) < tc.skipGap) {
				const int64_t firstSkipped = emittedId + 1;
				size_t landUi = 0, landLocal = 0;
				const bool landed = seekSkipLanding(nUi, nLocal, p, tc.skipGap, landUi, landLocal);
				int64_t hi;
				if (landed) {
					tc.ui = landUi;
					tc.local = landLocal;
					hi = units[landUi].baseId + (int64_t)landLocal - 1;
				} else {
					tc.ui = units.size();
					tc.local = 0;
					hi = totalNotes - 1;
				}
				if (hi >= totalNotes) hi = totalNotes - 1;
				if (hi >= firstSkipped) {
					tc.skipLo = firstSkipped;
					tc.skipHi = hi;
					tc.skipGroupsPending = true;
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

	double timePos() const { return tc.out.pos; }
	double timeDur() const { return tc.out.dur; }
	uint64_t timeExtra() const { return tc.outExtra; }
	uint64_t timeKind() const { return chart_kindOf(tc.out); }
	int64_t timeId() const { return tc.outId; }
	int64_t timeSkipLo() const { return tc.skipLo; }
	int64_t timeSkipHi() const { return tc.skipHi; }

	void addSkipGroup(uint32_t lane, uint32_t idx, uint32_t type, uint64_t count) {
		if (count == 0ull) return;
		for (auto& g : skipGroups) {
			if (g.lane == lane && g.idx == idx && g.type == type) {
				const uint64_t room = (std::numeric_limits<uint64_t>::max)() - g.count;
				g.count += count < room ? count : room;
				return;
			}
		}
		SkipGroup g;
		g.lane = lane;
		g.idx = idx;
		g.type = type;
		g.count = count;
		skipGroups.push_back(g);
	}

	void collectSkipGroups(int64_t lo, int64_t hi) {
		skipGroups.clear();
		skipTotal = 0ull;
		if (lo < 0) lo = 0;
		if (hi >= totalNotes) hi = totalNotes - 1;
		for (int64_t id = lo; id <= hi; ++id) {
			const uint64_t k = getNote_kind(id);
			const uint64_t e = getNoteExtra(id);
			const uint64_t maxV = (std::numeric_limits<uint64_t>::max)();
			const uint64_t count = e >= maxV ? maxV : e + 1ull;
			addSkipGroup((uint32_t)(k & 0xFFu), (uint32_t)(k >> 32),
				(uint32_t)((k >> 8) & 0xFFFFFFu), count);
			const uint64_t room = maxV - skipTotal;
			skipTotal += count < room ? count : room;
		}
	}

	void ensureSkipGroups() {
		if (!tc.skipGroupsPending) return;
		tc.skipGroupsPending = false;
		if (tc.skipLo >= 0 && tc.skipHi >= tc.skipLo) collectSkipGroups(tc.skipLo, tc.skipHi);
		else { skipGroups.clear(); skipTotal = 0ull; }
	}

	uint64_t timeSkipTotal() const { return skipTotal; }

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

	int judgePrepare(double fromSec, double skipGapSec) {
		(void)skipGapSec;
		jc = JudgeCursor();
		if (units.empty()) return 0;
		size_t ui = 0, local = 0;
		if (!seekFirstAtOrAfter(fromSec, ui, local)) return 0;
		jc.ui = ui;
		jc.local = local;
		jc.active = true;
		return 1;
	}

	bool judgeNext() {
		if (!jc.active) return false;
		while (jc.ui < units.size() && jc.local >= units[jc.ui].notes.size()) {
			++jc.ui;
			jc.local = 0;
		}
		if (jc.ui >= units.size()) {
			jc.active = false;
			return false;
		}
		const Unit& u = units[jc.ui];
		const ChartNote& n = u.notes[jc.local];
		jc.outId = u.baseId + (int64_t)jc.local;
		jc.outPos = n.pos;
		jc.outDur = n.dur;
		jc.outKind = chart_kindOf(n);
		++jc.local;
		return true;
	}

	int64_t judgeId() const { return jc.outId; }
	double judgePos() const { return jc.outPos; }
	double judgeDur() const { return jc.outDur; }
	uint64_t judgeKind() const { return jc.outKind; }

	int64_t judgeFindPlayerHit(int32_t lane, int32_t index, double posMs, double hitboxMs,
			int32_t strumlineCount) {
		const double loMs = posMs - hitboxMs;
		const double hiMs = posMs + hitboxMs;
		if (!(hiMs >= loMs)) return -1;
		const int64_t lo = lowerBoundPos(loMs / 1000.0);
		const int64_t hi = upperBoundPos(hiMs / 1000.0);
		for (int64_t i = lo; i < hi; ++i) {
			const double p = getNote_pos(i) * 1000.0;
			if (p < loMs || p > hiMs) continue;
			const uint64_t k = getNote_kind(i);
			if ((int32_t)(k >> 32) != index) continue;
			const int32_t noteLane = (int32_t)(k & 0xFFu);
			int32_t clamped;
			if (noteLane < 0) clamped = 0;
			else if (strumlineCount <= 1) clamped = 0;
			else if (noteLane >= strumlineCount) clamped = strumlineCount - 1;
			else clamped = noteLane;
			if (clamped != lane) continue;
			if ((getJudgeState(i) & 1) == 0) return i;
		}
		return -1;
	}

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
		ChartNote sn;
		for (int64_t scanId = nextId; scanId < len; ++scanId) {
			if (!noteAt(scanId, sn)) break;
			const double gapMs = sn.pos * 1000.0 - curMs;
			if (gapMs >= maxScanGapMs) break;
			if (sn.idx == cur.idx) {
				foundSameLane = true;
				sameLaneTimeGap = gapMs;
				break;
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

class ChartFileReader {
private:
	std::string filename;
	int format = 0;
	ShardedNoteStore store;
	bool editorMode = false;
	bool loadedFromDisk = false;
	bool dirty = false;
	mutable std::shared_mutex dataMutex;

#include "./include/convert-og.h"
#include "./include/convert-dummy.h"
#include "./include/decode-contents.h"

public:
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

	int currentFormat() const { return format; }

	bool convertFormat(int target) {
		if (target != 0 && target != 1) return false;
		std::vector<ChartNote> notes;
		std::vector<uint64_t> extras;
		std::string oldPath;
		{
			std::unique_lock<std::shared_mutex> lk(dataMutex);
			if (filename.empty()) return false;
			oldPath = filename;
			store.collectAll(notes, extras);
		}
		std::filesystem::path src(oldPath);
		std::string stem = src.stem().string();
		if (stem.empty()) stem = "chart";
		std::filesystem::path targetPath = src.parent_path().empty()
			? std::filesystem::path(stem + (target == 1 ? ".tfvc" : ".fvc"))
			: (src.parent_path() / (stem + (target == 1 ? ".tfvc" : ".fvc")));
		std::vector<uint8_t> bytes;
		if (!encodeChartNotesCountedToBytes(notes, extras, target, bytes)) return false;
		ChartSaver::queue(targetPath.string(), std::move(bytes));
		ChartSaver::drain();
		if (!ChartSaver::lastWriteOk()) return false;
		{
			std::unique_lock<std::shared_mutex> lk(dataMutex);
			filename = targetPath.string();
			format = target;
			loadedFromDisk = true;
			dirty = false;
		}
		if (oldPath != targetPath.string() && (oldPath.size() > 5 && oldPath.compare(oldPath.size() - 4, 4, ".fvc") == 0)) {
			std::error_code ec;
			std::filesystem::remove(oldPath, ec);
		} else if (oldPath != targetPath.string() && (oldPath.size() > 6 && oldPath.compare(oldPath.size() - 5, 5, ".tfvc") == 0)) {
			std::error_code ec;
			std::filesystem::remove(oldPath, ec);
		}
		return true;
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
		const int64_t id = store.add(cn);
		dirty = true;
		return id;
	}

	int64_t insertNoteAtId(int64_t id, double position, double duration,
		uint32_t index, uint32_t type, uint32_t lane) {
		const ChartNote cn = packNote(position, duration, index, type, lane);
		std::unique_lock<std::shared_mutex> lk(dataMutex);
		const int64_t got = store.insertAtId(id, cn);
		dirty = true;
		return got;
	}

	int64_t replaceNoteAtId(int64_t id, double position, double duration,
		uint32_t index, uint32_t type, uint32_t lane) {
		if (id < 0 || id >= store.size()) return -1;
		const ChartNote cn = packNote(position, duration, index, type, lane);
		std::unique_lock<std::shared_mutex> lk(dataMutex);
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
	int64_t timeExtra() {
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		const uint64_t e = store.timeExtra();
		return e > (uint64_t)INT64_MAX ? INT64_MAX : (int64_t)e;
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
		std::unique_lock<std::shared_mutex> lk(dataMutex);
		store.ensureSkipGroups();
		return store.timeSkipGroupCount();
	}
	int timeSkipGroupLane(int at) {
		std::unique_lock<std::shared_mutex> lk(dataMutex);
		store.ensureSkipGroups();
		return (int)store.timeSkipGroupLane(at);
	}
	int timeSkipGroupIndex(int at) {
		std::unique_lock<std::shared_mutex> lk(dataMutex);
		store.ensureSkipGroups();
		return (int)store.timeSkipGroupIndex(at);
	}
	int timeSkipGroupType(int at) {
		std::unique_lock<std::shared_mutex> lk(dataMutex);
		store.ensureSkipGroups();
		return (int)store.timeSkipGroupType(at);
	}
	int64_t timeSkipGroupNotes(int at) {
		std::unique_lock<std::shared_mutex> lk(dataMutex);
		store.ensureSkipGroups();
		const uint64_t n = store.timeSkipGroupNotes(at);
		return n > (uint64_t)INT64_MAX ? INT64_MAX : (int64_t)n;
	}
	int64_t timeSkipTotal() {
		std::unique_lock<std::shared_mutex> lk(dataMutex);
		store.ensureSkipGroups();
		const uint64_t n = store.timeSkipTotal();
		return n > (uint64_t)INT64_MAX ? INT64_MAX : (int64_t)n;
	}
	int judgePrepare(double fromSec, double skipGapSec) {
		std::unique_lock<std::shared_mutex> lk(dataMutex);
		return store.judgePrepare(fromSec, skipGapSec);
	}
	bool judgeNext() {
		std::unique_lock<std::shared_mutex> lk(dataMutex);
		return store.judgeNext();
	}
	double judgePos() {
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		return store.judgePos();
	}
	double judgeDur() {
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		return store.judgeDur();
	}
	uint64_t judgeKind() {
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		return store.judgeKind();
	}
	int64_t judgeId() {
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		return store.judgeId();
	}
	int64_t judgeFindPlayerHit(int32_t lane, int32_t index, double posMs, double hitboxMs,
			int32_t strumlineCount) {
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		return store.judgeFindPlayerHit(lane, index, posMs, hitboxMs, strumlineCount);
	}
	double holdThreshold(int64_t id, double baseThreshold, double sustainDuration,
			double minThreshold, double resetBuffer, double farFactor) {
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		return store.computeHoldThreshold(id, baseThreshold, sustainDuration,
			minThreshold, resetBuffer, farFactor);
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

void core_loadChart(const char* path) {
	ChartSaver::drain();
	if (gReader) { delete gReader; gReader = nullptr; }
	gReader = new ChartFileReader();
	gReader->open(path);
}

void core_createChart(const char* path) {
	ChartSaver::drain();
	if (gReader) { delete gReader; gReader = nullptr; }
	gReader = new ChartFileReader();
	gReader->createNew(path);
}

void core_destroyChart() {
	if (gReader) { delete gReader; gReader = nullptr; }
	ChartSaver::drain();
}

bool core_saveChart() { if (!gReader) return false; return gReader->save(); }
int core_getChartFormat() { return gReader ? gReader->currentFormat() : 0; }
bool core_convertChartFormat(int target) { return gReader && gReader->convertFormat(target); }
void core_setEditorMode(bool enabled) { if (gReader) gReader->setEditorMode(enabled); }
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
int64_t core_timeExtra() { return gReader ? gReader->timeExtra() : 0; }
int64_t core_timeSkipLo() { return gReader ? gReader->timeSkipLo() : -1; }
int64_t core_timeSkipHi() { return gReader ? gReader->timeSkipHi() : -1; }
int64_t core_timeSkipTotal() { return gReader ? gReader->timeSkipTotal() : 0; }
int core_timeSkipGroupCount() { return gReader ? gReader->timeSkipGroupCount() : 0; }
int core_timeSkipGroupLane(int at) { return gReader ? gReader->timeSkipGroupLane(at) : 0; }
int core_timeSkipGroupIndex(int at) { return gReader ? gReader->timeSkipGroupIndex(at) : 0; }
int core_timeSkipGroupType(int at) { return gReader ? gReader->timeSkipGroupType(at) : 0; }
int64_t core_timeSkipGroupNotes(int at) { return gReader ? gReader->timeSkipGroupNotes(at) : 0; }
int core_judgePrepare(double fromSec, double skipGapSec) {
	return gReader ? gReader->judgePrepare(fromSec, skipGapSec) : 0;
}
bool core_judgeNext() { return gReader ? gReader->judgeNext() : false; }
double core_judgePos() { return gReader ? gReader->judgePos() : 0.0; }
double core_judgeDur() { return gReader ? gReader->judgeDur() : 0.0; }
uint64_t core_judgeKind() { return gReader ? gReader->judgeKind() : 0ull; }
int64_t core_judgeId() { return gReader ? gReader->judgeId() : -1; }
int64_t core_judgeFindPlayerHit(int32_t lane, int32_t index, double posMs, double hitboxMs,
		int32_t strumlineCount) {
	if (!gReader) return -1;
	return gReader->judgeFindPlayerHit(lane, index, posMs, hitboxMs, strumlineCount);
}
double core_holdThreshold(int64_t id, double baseThreshold, double sustainDuration,
		double minThreshold, double resetBuffer, double farFactor) {
	if (!gReader) return baseThreshold;
	return gReader->holdThreshold(id, baseThreshold, sustainDuration,
		minThreshold, resetBuffer, farFactor);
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
static bool parseU64Text(const char* text, uint64_t& out) {
	if (!text || !*text) return false;
	uint64_t v = 0ull;
	for (const char* p = text; *p; ++p) {
		if (*p < '0' || *p > '9') return false;
		const uint64_t digit = (uint64_t)(*p - '0');
		if (v > ((std::numeric_limits<uint64_t>::max)() - digit) / 10ull) return false;
		v = v * 10ull + digit;
	}
	out = v;
	return true;
}
int64_t core_editorAddJack(double firstPos, double lastPos, double duration, const char* countText, int32_t index, int32_t type, int32_t lane) {
	if (!gReader) return 0;
	uint64_t count = 0ull;
	if (!parseU64Text(countText, count)) return 0;
	return gReader->edAddJack(firstPos, lastPos, duration, count, index, type, lane);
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

bool core_noteFieldsEqual(double posA, double durA, int64_t kindA, double posB, double durB, int64_t kindB) {
	return posA == posB && durA == durB && (uint64_t)kindA == (uint64_t)kindB;
}

int64_t core_editorFindNoteByData(double position, double duration, int32_t index, int32_t type, int32_t lane) {
	if (!gReader) return -1;
	return gReader->edFindNoteByFields(position, duration, index, type, lane);
}

