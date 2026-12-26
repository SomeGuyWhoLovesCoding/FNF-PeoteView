#ifndef CHART_FORMAT_H
#define CHART_FORMAT_H

// ============================================================================
// FVC8 — the uncompressed 64-bit-float chart format.
//
// There is NO compression in this format. A chart file is a container of
// shards of many notes each (a shard can span many seconds, not just one);
// every shard payload is ONE flat, literally interleaved array of
// little-endian 64-bit float elements. Each element is either an increment
// marker or part of a note element:
//
//   1. THE NOTE ELEMENT (the chart note itself). It is pure float64s and
//      never contains field ids or other bookkeeping:
//
//          [float64 position][float64 duration]
//
//      - The position is a non-negative finite double. Its sign bit is the
//        "has duration" flag: sign bit 1 means the duration float64 comes
//        right after the position, and then the next note's position (whose
//        sign bit is again 0 or 1).
//      - Sign bit 0 means a note without a duration: the next float64 is
//        already the next note's position (or an increment marker). A note
//        element without a duration is ONE float64 = 64 bits = 8 bytes; a
//        note element with a duration is TWO float64s = 128 bits = 16 bytes.
//        BUDGET: a note element is exactly 8.000 bytes (16.000 bytes with
//        a duration: position + duration). The increment markers are
//        separate 8-byte elements, but they are counted per shard (lanes +
//        types + indexes), not per note: a shard holds about 4,096 notes
//        (plus any chord straddling its boundary), so the whole file is
//        exactly 8*(notes without duration) + 16*(notes with duration)
//        + 8*(shard increment markers) + the 48-byte file header, 48-byte
//        directory entry per shard and 40-byte shard header. The markers
//        and headers are a tiny per-shard cost on top of the 8/16 bytes
//        per note.
//
//   2. THE INCREMENT MARKERS (the shard's incremental structure-of-arrays
//      field ids). They sit in the same stream, inline before the note
//      element they belong to, so the note element itself stays exactly the
//      two float64s above. The whole shard looks literally like this:
//
//          [INF][INF] [INF][0] [0][INF] [position] [position] [position]
//          [position] [duration] [0][INF] [position] [position] [0][INF]
//          [position] [duration] [position] [INF][INF] [INF][0] [0][INF]
//          [position] [position] [0][INF] ...
//
//      (Each marker is one 64-bit float written [high 32 bits][low 32 bits]:
//       lane increment  = [INF][INF] = 0x7FF00000_7FF00000;
//       type increment  = [INF][0]   = 0x7FF00000_00000000 (+INF);
//       index increment = [0][INF]   = 0x00000000_7FF00000.)
//
//      Every note loop resets its temporary lane, type and index to 0 (once
//      per shard). Each time one of the three increment markers is hit, the
//      corresponding temporary value is incremented by one, wrapping modulo
//      that field's actual range in the shard (range = maximum value + 1,
//      counted from 0). So a field with range 1 never changes, a lane with
//      range 2 toggles on every hit, and an index with range 4 counts
//      0 -> 1 -> 2 -> 3 -> 0. The markers before a note element set that
//      note's lane/type/index.
//
//      The markers are only counted lanes times, types times, and indexes
//      times for each shard. encodeShard therefore orders the notes inside
//      each shard so the temporary counters SWEEP through the shard's lanes,
//      types and indexes instead of being chased note by note: notes that
//      share a lane/type/index sit together, so the shard spends roughly
//      laneRange + typeRange + indexRange markers in total, no matter how
//      many notes it holds. Notes at the same position (a chord) never
//      change their relative order (other notes may sit between them). The
//      decoder accepts the notes of a shard in ANY order (a shard may span
//      many seconds), and loading sorts them by position again, with that
//      stable sort restoring the input order inside chords.
//
// Shard payload (little-endian):
//   0  uint32 elemCount      (float64 elements after this 40-byte header)
//   4  uint32 noteCount      (number of notes)
//   8  uint32 laneRange      (maxLane + 1, >= 1)
//   12 uint32 typeRange      (maxType + 1, >= 1)
//   16 uint32 indexRange     (maxIndex + 1, >= 1)
//   20 uint32 incrementCount (increment marker elements inside the stream)
//   24 double firstPos       (minimum position in the shard; 0 if empty)
//   32 double lastPos        (maximum position in the shard; 0 if empty)
//   40 uint8  elements[elemCount * 8]
//        Flat interleaved stream, one group per note:
//          [increment markers: lane hits][increment markers: type hits]
//          [increment markers: index hits]
//          [note element: [float64 position (sign bit = duration follows)]
//                         [float64 duration if sign bit is 1]]
//        elemCount - incrementCount float64s belong to note elements; every
//        other element is an increment marker.
//
// File container (little-endian):
//   0  char[4] "FVC8"
//   4  uint16  version (3; 2 = legacy one-shard-per-second, 1 = legacy
//               position-ordered shards; both old versions are still read)
//   6  uint16  headerBytes (48)
//   8  uint32  flags (0)
//   12 uint32  shardCount
//   16 uint32  dirEntryBytes (48)
//   20 uint32  reserved (0)
//   24 uint64  totalNotes
//   32 uint64  dataOffset
//   40 uint64  totalBytes
//   48 directory entries (48 bytes each):
//        int64  sec           (second of the shard's firstPos)
//        uint64 noteCount
//        uint64 payloadOffset
//        uint64 payloadBytes
//        double firstPos      (minimum position in the shard)
//        double lastPos       (maximum position in the shard)
// ============================================================================

#include <cstdint>
#include <cstring>
#include <cmath>
#include <vector>
#include <algorithm>

namespace fvc8 {

static constexpr char kMagic[4] = { 'F', 'V', 'C', '8' };
// Version 1 wrote one shard per second with its notes in position order;
// version 2 wrote one shard per second in increment-sweep order; version 3
// groups notes into balanced shards of up to kShardNoteBudget notes (which
// may span seconds) in increment-sweep order. All decode (note order inside
// a shard is free); new files are always written as kVersion.
static constexpr uint16_t kVersion = 3;
static constexpr uint16_t kLegacyPositionOrderVersion = 1;
static constexpr uint16_t kLegacyPerSecondShardVersion = 2;
// Target notes per shard in a written file (a chord that straddles a shard
// boundary stays whole, so a shard can hold a few notes more): makes the
// per-shard increment markers and shard header/directory cost negligible.
static constexpr size_t kShardNoteBudget = 4096;
static constexpr uint32_t kHeaderBytes = 48;
static constexpr uint32_t kDirEntryBytes = 48;
static constexpr uint32_t kShardHeaderBytes = 40;

// The free sign bit of a position element means "a duration element follows".
static constexpr uint64_t kPosSignBit = 0x8000000000000000ull;
// Increment marker values. The bracket notation is the high and low 32-bit
// halves: [INF][INF] (lane), [INF][0] (type), [0][INF] (index).
static constexpr uint64_t kLaneIncrementMarker  = 0x7FF000007FF00000ull; // [INF][INF]
static constexpr uint64_t kTypeIncrementMarker  = 0x7FF0000000000000ull; // [INF][0]
static constexpr uint64_t kIndexIncrementMarker = 0x000000007FF00000ull; // [0][INF]
static constexpr uint64_t kPosBitsMask = ~kPosSignBit;

static constexpr uint32_t kMaxLane = 0xFFu;
static constexpr uint32_t kMaxType = 0xFFFFFFu;
// Defensive per-shard bound: the unary increment stream would otherwise be
// enormous for an absurd field value (e.g. a 24-bit type of 0xFFFFFF).
static constexpr uint64_t kMaxShardElems = 16ull * 1024ull * 1024ull;

struct Note {
	double pos = 0.0;   // seconds, always >= 0 in the format
	double dur = 0.0;   // seconds, 0 = no duration
	uint32_t idx = 0;
	uint32_t type = 0;
	uint32_t lane = 0;
};

struct ShardStats {
	uint32_t noteCount = 0;
	uint32_t elemCount = 0;
	uint32_t incrementCount = 0;
	uint32_t laneRange = 1;
	uint32_t typeRange = 1;
	uint32_t indexRange = 1;
	double firstPos = 0.0;
	double lastPos = 0.0;
};
static inline uint32_t noteElemCount(const ShardStats& st) {
	return st.elemCount - st.incrementCount;
}

struct DirEntry {
	int64_t sec = 0;
	uint64_t noteCount = 0;
	uint64_t payloadOffset = 0;
	uint64_t payloadBytes = 0;
	double firstPos = 0.0;
	double lastPos = 0.0;
};

static inline uint64_t dblBits(double d) {
	uint64_t b = 0;
	std::memcpy(&b, &d, 8);
	return b;
}
static inline double bitsDbl(uint64_t b) {
	double d = 0.0;
	std::memcpy(&d, &b, 8);
	return d;
}
static inline void putU32(std::vector<uint8_t>& o, uint32_t v) {
	o.push_back((uint8_t)(v & 0xFFu));
	o.push_back((uint8_t)((v >> 8u) & 0xFFu));
	o.push_back((uint8_t)((v >> 16u) & 0xFFu));
	o.push_back((uint8_t)((v >> 24u) & 0xFFu));
}
static inline void putU64(std::vector<uint8_t>& o, uint64_t v) {
	for (int i = 0; i < 8; ++i) o.push_back((uint8_t)((v >> (8u * (unsigned)i)) & 0xFFu));
}
static inline void putF64(std::vector<uint8_t>& o, double d) { putU64(o, dblBits(d)); }
static inline uint32_t getU32(const uint8_t* p) {
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8u) | ((uint32_t)p[2] << 16u) | ((uint32_t)p[3] << 24u);
}
static inline uint64_t getU64(const uint8_t* p) {
	uint64_t v = 0;
	for (int i = 0; i < 8; ++i) v |= (uint64_t)p[i] << (8u * (unsigned)i);
	return v;
}
static inline double getF64(const uint8_t* p) { return bitsDbl(getU64(p)); }
static inline void writeU32At(std::vector<uint8_t>& o, size_t at, uint32_t v) {
	o[at] = (uint8_t)(v & 0xFFu);
	o[at + 1] = (uint8_t)((v >> 8u) & 0xFFu);
	o[at + 2] = (uint8_t)((v >> 16u) & 0xFFu);
	o[at + 3] = (uint8_t)((v >> 24u) & 0xFFu);
}

// Normalized position/duration values used by the format.
static inline double normPos(double pos) {
	if (!(pos > 0.0)) return 0.0; // negatives, -0.0 and NaN clamp to 0
	if (!std::isfinite(pos)) return 0.0;
	return pos;
}
static inline double normDur(double dur) {
	if (!(dur > 0.0) || !std::isfinite(dur)) return 0.0;
	return dur;
}

static inline int64_t secondOf(double pos) {
	const double p = normPos(pos);
	if (p >= 9.0e15) return 9000000000000000LL;
	return (int64_t)p; // floor for non-negative
}

// Number of increments needed to go from `cur` to `target` modulo `range`.
static inline uint32_t incHits(uint32_t cur, uint32_t target, uint32_t range) {
	if (range <= 1u) return 0u;
	const uint64_t r = range;
	const uint64_t c = cur % r;
	const uint64_t t = target % r;
	return (uint32_t)((t + r - c) % r);
}

// Same, but `cur` and `target` are already inside [0, range): no division.
static inline uint32_t incHitsBounded(uint32_t cur, uint32_t target, uint32_t range) {
	if (range <= 1u) return 0u;
	return target >= cur ? target - cur : (uint32_t)(range - (cur - target));
}

// The temporary counter value after reaching `target` (a field with range 1
// stays at 0). Values already inside the range skip the division.
static inline uint32_t incCounter(uint32_t target, uint32_t range) {
	if (range <= 1u) return 0u;
	return target < range ? target : target % range;
}

// Increment marker hits needed to reach note `n` from the counters
// (lane, type, idx). Every call site keeps the counters and the note's
// fields inside their ranges (encodeShard sets each range to max + 1).
static inline uint64_t markerHits(uint32_t lane, uint32_t type, uint32_t idx, const Note& n,
		uint32_t laneRange, uint32_t typeRange, uint32_t indexRange) {
	return (uint64_t)incHitsBounded(lane, n.lane, laneRange)
		+ (uint64_t)incHitsBounded(type, n.type, typeRange)
		+ (uint64_t)incHitsBounded(idx, n.idx, indexRange);
}

// Total markers spent walking `seq` from the shard's zero counters.
static inline uint64_t markerCost(const std::vector<Note>& seq,
		uint32_t laneRange, uint32_t typeRange, uint32_t indexRange) {
	uint32_t lane = 0, type = 0, idx = 0;
	uint64_t cost = 0;
	for (const Note& n : seq) {
		cost += markerHits(lane, type, idx, n, laneRange, typeRange, indexRange);
		lane = incCounter(n.lane, laneRange);
		type = incCounter(n.type, typeRange);
		idx = incCounter(n.idx, indexRange);
	}
	return cost;
}

static inline void pushIncrementMarkers(std::vector<uint8_t>& out, uint64_t markerBits, uint32_t hits) {
	for (uint32_t k = 0; k < hits; ++k) putF64(out, bitsDbl(markerBits));
}

// ---------------------------------------------------------------------------
// Increment-marker sweep ordering
// ---------------------------------------------------------------------------
// Reorders one shard's notes so the temporary lane/type/index counters sweep
// through the shard's ranges (see the format notes above). `notes` must be
// stably sorted by position on entry. Notes at equal positions (a chord) are
// never reordered relative to each other: a chord's notes may be split by
// other notes only if their own order is kept (the exact DP and the
// note-level greedy enforce that with a predecessor constraint; the
// run-based paths move whole chords).
// Returns without changing `notes` when the position order is already best.
static inline void orderShardForIncrements(std::vector<Note>& notes,
		uint32_t laneRange, uint32_t typeRange, uint32_t indexRange) {
	const size_t n = notes.size();
	if (n < 2) return;
	std::vector<size_t> runBegin, runEnd;
	for (size_t i = 0; i < n; ) {
		size_t j = i + 1;
		while (j < n && notes[j].pos == notes[i].pos) ++j;
		runBegin.push_back(i);
		runEnd.push_back(j);
		i = j;
	}
	const size_t runs = runBegin.size();
	if (runs <= 1) return;
	const uint32_t INF = 0xFFFFFFFFu;
	const uint64_t baseCost = markerCost(notes, laneRange, typeRange, indexRange);
	if (baseCost == 0) return; // no marker can be spent at all
	auto satAdd = [INF](uint32_t a, uint64_t b) -> uint32_t {
		const uint64_t s = (uint64_t)a + b;
		return s >= (uint64_t)INF ? INF : (uint32_t)s;
	};

	if (n <= 13) {
		// Exact Held-Karp over the notes with the chord-order constraint:
		// pred[k] is the previous note of the same chord (or -1), and a note
		// can only be appended after its predecessor.
		int8_t pred[13];
		for (size_t i = 0; i < n; ++i)
			pred[i] = (i > 0 && notes[i].pos == notes[i - 1].pos) ? (int8_t)(i - 1) : (int8_t)-1;
		const uint32_t states = 1u << n;
		std::vector<uint32_t> dp((size_t)states * n, INF);
		std::vector<int8_t> from((size_t)states * n, (int8_t)-1);
		for (size_t j = 0; j < n; ++j) {
			if (pred[j] >= 0) continue;
			dp[((size_t)1u << j) * n + j] = satAdd(0u, markerHits(0, 0, 0, notes[j], laneRange, typeRange, indexRange));
		}
		for (uint32_t mask = 1; mask < states; ++mask) {
			for (size_t last = 0; last < n; ++last) {
				const uint32_t cur = dp[(size_t)mask * n + last];
				if (cur == INF || ((mask >> last) & 1u) == 0u) continue;
				const Note& a = notes[last];
				for (size_t k = 0; k < n; ++k) {
					if ((mask >> k) & 1u) continue;
					const int8_t p = pred[k];
					if (p >= 0 && ((mask >> (unsigned)p) & 1u) == 0u) continue;
					const uint32_t nc = satAdd(cur, markerHits(a.lane, a.type, a.idx, notes[k], laneRange, typeRange, indexRange));
					const size_t at = (size_t)(mask | (1u << k)) * n + k;
					if (nc < dp[at]) {
						dp[at] = nc;
						from[at] = (int8_t)last;
					}
				}
			}
		}
		const uint32_t full = states - 1u;
		size_t bestLast = 0;
		uint32_t bestCost = INF;
		for (size_t k = 0; k < n; ++k) {
			const uint32_t c = dp[(size_t)full * n + k];
			if (c < bestCost) {
				bestCost = c;
				bestLast = k;
			}
		}
		if ((uint64_t)bestCost >= baseCost) return; // position order is already optimal
		std::vector<Note> ordered;
		ordered.reserve(n);
		uint32_t mask = full;
		int8_t cur = (int8_t)bestLast;
		while (cur >= 0) {
			ordered.push_back(notes[(size_t)cur]);
			const int8_t p = from[(size_t)mask * n + (size_t)cur];
			mask &= ~(1u << (unsigned)cur);
			cur = p;
		}
		std::reverse(ordered.begin(), ordered.end());
		notes.swap(ordered);
		return;
	}

	// Marker cost of walking run r from the counters (lane, type, idx), and
	// the counters after the run's last note.
	auto runCost = [&](uint32_t lane, uint32_t type, uint32_t idx, size_t r,
			uint32_t& endLane, uint32_t& endType, uint32_t& endIdx) -> uint64_t {
		uint64_t c = 0;
		for (size_t i = runBegin[r]; i < runEnd[r]; ++i) {
			c += markerHits(lane, type, idx, notes[i], laneRange, typeRange, indexRange);
			lane = incCounter(notes[i].lane, laneRange);
			type = incCounter(notes[i].type, typeRange);
			idx = incCounter(notes[i].idx, indexRange);
		}
		endLane = lane;
		endType = type;
		endIdx = idx;
		return c;
	};

	std::vector<size_t> bestOrder(runs);
	for (size_t r = 0; r < runs; ++r) bestOrder[r] = r;
	uint64_t bestCost = baseCost;
	std::vector<Note> sweepOrder;
	bool usedSweep = false;

	if (runs <= 12) {
		// Exact Held-Karp over the position runs. The counters after a run
		// depend only on that run's last note, so every run-to-run
		// transition cost is computed once instead of inside the DP loop.
		std::vector<uint32_t> startCost(runs, INF);
		std::vector<uint32_t> trans((size_t)runs * runs, INF);
		uint32_t el = 0, et = 0, ei = 0;
		for (size_t r = 0; r < runs; ++r)
			startCost[r] = satAdd(0u, runCost(0, 0, 0, r, el, et, ei));
		for (size_t a = 0; a < runs; ++a) {
			const Note& ln = notes[runEnd[a] - 1];
			const uint32_t cl = incCounter(ln.lane, laneRange);
			const uint32_t ct = incCounter(ln.type, typeRange);
			const uint32_t ci = incCounter(ln.idx, indexRange);
			for (size_t b = 0; b < runs; ++b)
				trans[a * runs + b] = satAdd(0u, runCost(cl, ct, ci, b, el, et, ei));
		}
		const uint32_t states = 1u << runs;
		std::vector<uint32_t> dp((size_t)states * runs, INF);
		std::vector<int8_t> from((size_t)states * runs, (int8_t)-1);
		for (size_t r = 0; r < runs; ++r)
			dp[((size_t)1u << r) * runs + r] = startCost[r];
		for (uint32_t mask = 1; mask < states; ++mask) {
			for (size_t last = 0; last < runs; ++last) {
				const uint32_t cur = dp[(size_t)mask * runs + last];
				if (cur == INF || ((mask >> last) & 1u) == 0u) continue;
				for (size_t k = 0; k < runs; ++k) {
					if ((mask >> k) & 1u) continue;
					const uint32_t nc = satAdd(cur, trans[last * runs + k]);
					const size_t at = (size_t)(mask | (1u << k)) * runs + k;
					if (nc < dp[at]) {
						dp[at] = nc;
						from[at] = (int8_t)last;
					}
				}
			}
		}
		const uint32_t full = states - 1u;
		size_t bestLast = 0;
		uint32_t opt = INF;
		for (size_t k = 0; k < runs; ++k) {
			const uint32_t c = dp[(size_t)full * runs + k];
			if (c < opt) {
				opt = c;
				bestLast = k;
			}
		}
		if ((uint64_t)opt < bestCost) {
			bestCost = opt;
			std::vector<size_t> ord;
			ord.reserve(runs);
			uint32_t mask = full;
			int8_t cur = (int8_t)bestLast;
			while (cur >= 0) {
				ord.push_back((size_t)cur);
				const int8_t p = from[(size_t)mask * runs + (size_t)cur];
				mask &= ~(1u << (unsigned)cur);
				cur = p;
			}
			std::reverse(ord.begin(), ord.end());
			bestOrder.swap(ord);
		}
	} else {
		// Larger shards: try the useful field-sorted run orders and a greedy
		// note sweep, keeping whichever spends the fewest markers.
		auto consider = [&](std::vector<size_t>&& ord) {
			uint32_t cl = 0, ct = 0, ci = 0;
			uint64_t c = 0;
			for (size_t r : ord) {
				uint32_t el = 0, et = 0, ei = 0;
				c += runCost(cl, ct, ci, r, el, et, ei);
				if (c >= bestCost) return;
				cl = el;
				ct = et;
				ci = ei;
			}
			if (c < bestCost) {
				bestCost = c;
				bestOrder = std::move(ord);
			}
		};
		auto sortedRuns = [&](int key) {
			std::vector<size_t> ord(runs);
			for (size_t r = 0; r < runs; ++r) ord[r] = r;
			std::stable_sort(ord.begin(), ord.end(), [&](size_t a, size_t b) {
				const Note& x = notes[runBegin[a]];
				const Note& y = notes[runBegin[b]];
				if (key == 0) {
					if (x.lane != y.lane) return x.lane < y.lane;
					if (x.type != y.type) return x.type < y.type;
					return x.idx < y.idx;
				}
				if (key == 1) {
					if (x.idx != y.idx) return x.idx < y.idx;
					if (x.type != y.type) return x.type < y.type;
					return x.lane < y.lane;
				}
				if (x.idx != y.idx) return x.idx < y.idx;
				if (x.lane != y.lane) return x.lane < y.lane;
				return x.type < y.type;
			});
			return ord;
		};
		for (int key = 0; key < 3; ++key) consider(sortedRuns(key));

		// Greedy note sweep: ready notes are each chord's next unplaced note.
		// From the current counters pick the ready note with the fewest marker
		// hits (the earliest note in position order wins a tie). A chord's
		// notes may be split by other notes, never reordered. Work is bounded:
		// if the budget runs out, the run orders above are kept.
		std::vector<size_t> nextOf(n, (size_t)-1);
		std::vector<uint8_t> ready(n, 0);
		for (size_t i = 0; i + 1 < n; ++i)
			if (notes[i + 1].pos == notes[i].pos) nextOf[i] = i + 1;
		for (size_t i = 0; i < n; ++i)
			if (i == 0 || notes[i].pos != notes[i - 1].pos) ready[i] = 1;
		std::vector<Note> sweep;
		sweep.reserve(n);
		uint32_t gLane = 0, gType = 0, gIdx = 0;
		uint64_t gCost = 0, gWork = 0;
		const uint64_t gWorkCap = 1ull << 20;
		bool gAborted = false;
		for (size_t step = 0; step < n; ++step) {
			size_t pick = 0;
			uint64_t pickCost = ~(uint64_t)0;
			for (size_t i = 0; i < n; ++i) {
				if (!ready[i]) continue;
				const uint64_t c = markerHits(gLane, gType, gIdx, notes[i], laneRange, typeRange, indexRange);
				++gWork;
				if (c < pickCost) {
					pickCost = c;
					pick = i;
					if (c == 0) break; // exact match: earliest ready note wins
				}
			}
			if (gWork > gWorkCap) { gAborted = true; break; }
			ready[pick] = 0;
			if (nextOf[pick] != (size_t)-1) ready[nextOf[pick]] = 1;
			gCost += pickCost;
			if (gCost >= bestCost) { gAborted = true; break; }
			gLane = incCounter(notes[pick].lane, laneRange);
			gType = incCounter(notes[pick].type, typeRange);
			gIdx = incCounter(notes[pick].idx, indexRange);
			sweep.push_back(notes[pick]);
		}
		if (!gAborted && sweep.size() == n && gCost < bestCost) {
			bestCost = gCost;
			usedSweep = true;
			sweepOrder.swap(sweep);
		}
	}
	if (bestCost >= baseCost) return;
	std::vector<Note> ordered;
	if (usedSweep) {
		ordered.swap(sweepOrder);
	} else {
		ordered.reserve(n);
		for (size_t r : bestOrder)
			ordered.insert(ordered.end(), notes.begin() + (long)runBegin[r], notes.begin() + (long)runEnd[r]);
	}
	notes.swap(ordered);
}

// Encodes one shard payload. `notes` may be in any order; positions are
// sanitized (negative/NaN -> 0) and sorted stably by position, then ordered
// for the fewest increment markers (chords keep their relative order).
static inline bool encodeShard(const Note* notes, size_t count, std::vector<uint8_t>& out) {
	out.clear();
	std::vector<Note> sorted;
	sorted.reserve(count);
	uint32_t laneRange = 1, typeRange = 1, indexRange = 1;
	for (size_t i = 0; i < count; ++i) {
		Note n = notes[i];
		n.pos = normPos(n.pos);
		// A position whose 64-bit pattern equals the index increment marker
		// would be read back as a marker, not as a position: reject it.
		if ((dblBits(n.pos) & kPosBitsMask) == kIndexIncrementMarker) return false;
		n.dur = normDur(n.dur);
		n.lane &= kMaxLane;
		n.type &= kMaxType;
		// The range is a 32-bit count from 0: index 0xFFFFFFFF cannot be
		// expressed as max+1 and is rejected instead of silently changed.
		if (n.idx == 0xFFFFFFFFu) return false;
		if (n.lane + 1u > laneRange) laneRange = n.lane + 1u;
		if (n.type + 1u > typeRange) typeRange = n.type + 1u;
		if (n.idx + 1u > indexRange) indexRange = n.idx + 1u;
		sorted.push_back(n);
	}
	std::stable_sort(sorted.begin(), sorted.end(), [](const Note& a, const Note& b) { return a.pos < b.pos; });
	const double firstPos = sorted.empty() ? 0.0 : sorted.front().pos;
	const double lastPos = sorted.empty() ? 0.0 : sorted.back().pos;
	// Sweep the increment counters through the shard's lanes/types/indexes.
	orderShardForIncrements(sorted, laneRange, typeRange, indexRange);
	// The format is incremental: fields advance by +1 per marker hit with a
	// wrap at the shard's actual range, so the range must cover exactly the
	// values present in the shard.
	uint32_t curLane = 0, curType = 0, curIdx = 0;
	uint64_t elemCount = 0, incrementCount = 0;
	for (size_t i = 0; i < sorted.size(); ++i) {
		const Note& n = sorted[i];
		const uint64_t hits = markerHits(curLane, curType, curIdx, n, laneRange, typeRange, indexRange);
		incrementCount += hits;
		elemCount += hits;
		elemCount += 1u; // position float64 (note element)
		if (n.dur > 0.0) elemCount += 1u; // duration float64 (note element)
		curLane = incCounter(n.lane, laneRange);
		curType = incCounter(n.type, typeRange);
		curIdx = incCounter(n.idx, indexRange);
		if (elemCount > kMaxShardElems) return false; // too big to encode safely
	}
	if (incrementCount > 0xFFFFFFFFull || elemCount > 0xFFFFFFFFull) return false;
	out.reserve(kShardHeaderBytes + (size_t)elemCount * 8u);
	putU32(out, (uint32_t)elemCount);
	putU32(out, (uint32_t)sorted.size());
	putU32(out, laneRange);
	putU32(out, typeRange);
	putU32(out, indexRange);
	putU32(out, (uint32_t)incrementCount);
	putF64(out, firstPos);
	putF64(out, lastPos);
	curLane = curType = curIdx = 0;
	for (size_t i = 0; i < sorted.size(); ++i) {
		const Note& n = sorted[i];
		const uint32_t laneHits = incHits(curLane, n.lane, laneRange);
		pushIncrementMarkers(out, kLaneIncrementMarker, laneHits);
		curLane = incCounter(n.lane, laneRange);
		const uint32_t typeHits = incHits(curType, n.type, typeRange);
		pushIncrementMarkers(out, kTypeIncrementMarker, typeHits);
		curType = incCounter(n.type, typeRange);
		const uint32_t idxHits = incHits(curIdx, n.idx, indexRange);
		pushIncrementMarkers(out, kIndexIncrementMarker, idxHits);
		curIdx = incCounter(n.idx, indexRange);
		// The note element: [float64 position][float64 duration if sign bit].
		uint64_t pbits = dblBits(n.pos);
		if (n.dur > 0.0) pbits |= kPosSignBit;
		putU64(out, pbits);
		if (n.dur > 0.0) putF64(out, n.dur);
	}
	return out.size() == (size_t)kShardHeaderBytes + (size_t)elemCount * 8u;
}

static inline bool parseShardHeader(const uint8_t* data, size_t size, ShardStats& st) {
	if (!data || size < kShardHeaderBytes) return false;
	st.elemCount = getU32(data + 0);
	st.noteCount = getU32(data + 4);
	st.laneRange = getU32(data + 8);
	st.typeRange = getU32(data + 12);
	st.indexRange = getU32(data + 16);
	st.incrementCount = getU32(data + 20);
	st.firstPos = getF64(data + 24);
	st.lastPos = getF64(data + 32);
	if (st.laneRange < 1u || st.laneRange > kMaxLane + 1u) return false;
	if (st.typeRange < 1u || st.typeRange > kMaxType + 1u) return false;
	if (st.indexRange < 1u) return false;
	if ((uint64_t)st.elemCount * 8u != (uint64_t)(size - kShardHeaderBytes)) return false;
	if (st.incrementCount > st.elemCount) return false;
	if (st.noteCount > st.elemCount) return false;
	if (st.noteCount == 0) {
		// An empty shard is exactly the zeroed header: no markers, no elements.
		if (st.elemCount != 0 || st.incrementCount != 0) return false;
		if (st.firstPos != 0.0 || st.lastPos != 0.0) return false;
	} else {
		// Every note element holds one position plus at most one duration.
		const uint64_t noteElems = (uint64_t)st.elemCount - st.incrementCount;
		if (noteElems < st.noteCount || noteElems > 2ull * st.noteCount) return false;
	}
	return true;
}

// Decodes one shard payload. The decoder's temporary lane/type/index values
// start at zero and increment on every increment marker hit, wrapping at the
// shard's range. A position element emits one note ([float64][float64]
// [duration]). Notes may appear in any order inside the shard (encodeShard
// stores them in increment-sweep order), and a shard may span several
// seconds; the header's firstPos/lastPos must be the shard's minimum and
// maximum position.
static inline bool decodeShard(const uint8_t* data, size_t size, std::vector<Note>& out,
		ShardStats* statsOut = nullptr) {
	out.clear();
	ShardStats st;
	if (!parseShardHeader(data, size, st)) return false;
	const uint8_t* elems = data + kShardHeaderBytes;
	const uint32_t n = st.elemCount;
	uint32_t curLane = 0, curType = 0, curIdx = 0;
	uint32_t seenMarkers = 0;
	out.reserve(st.noteCount);
	uint32_t i = 0;
	bool havePos = false;
	double minPos = 0.0, maxPos = 0.0;
	while (i < n) {
		const uint64_t bits = getU64(elems + (size_t)i * 8u);
		if (bits == kLaneIncrementMarker) {
			curLane = (curLane + 1u >= st.laneRange) ? 0u : curLane + 1u;
			++seenMarkers;
			++i;
			continue;
		}
		if (bits == kTypeIncrementMarker) {
			curType = (curType + 1u >= st.typeRange) ? 0u : curType + 1u;
			++seenMarkers;
			++i;
			continue;
		}
		if (bits == kIndexIncrementMarker) {
			curIdx = (curIdx + 1u >= st.indexRange) ? 0u : curIdx + 1u;
			++seenMarkers;
			++i;
			continue;
		}
		const bool hasDur = (bits & kPosSignBit) != 0ull;
		const double pos = bitsDbl(bits & kPosBitsMask);
		if (!std::isfinite(pos) || pos < 0.0) return false;
		if (!havePos) {
			havePos = true;
			minPos = maxPos = pos;
		} else {
			if (pos < minPos) minPos = pos;
			if (pos > maxPos) maxPos = pos;
		}
		++i;
		double dur = 0.0;
		if (hasDur) {
			if (i >= n) return false;
			const uint64_t dbits = getU64(elems + (size_t)i * 8u);
			if ((dbits & kPosSignBit) != 0ull) return false; // duration is positive
			dur = bitsDbl(dbits);
			if (!std::isfinite(dur) || !(dur > 0.0)) return false;
			++i;
		}
		if (out.size() >= st.noteCount) return false;
		Note note;
		note.pos = pos;
		note.dur = dur;
		note.idx = curIdx;
		note.type = curType;
		note.lane = curLane;
		out.push_back(note);
	}
	if (out.size() != st.noteCount) return false;
	if (seenMarkers != st.incrementCount) return false;
	if (havePos && (st.firstPos != minPos || st.lastPos != maxPos)) return false;
	if (statsOut) *statsOut = st;
	return true;
}

static inline void putFileHeader(std::vector<uint8_t>& out, uint32_t shardCount,
		uint64_t totalNotes, uint64_t dataOffset, uint64_t totalBytes) {
	for (int i = 0; i < 4; ++i) out.push_back((uint8_t)kMagic[i]);
	out.push_back((uint8_t)(kVersion & 0xFFu));
	out.push_back((uint8_t)((kVersion >> 8u) & 0xFFu));
	out.push_back((uint8_t)(kHeaderBytes & 0xFFu));
	out.push_back((uint8_t)((kHeaderBytes >> 8u) & 0xFFu));
	putU32(out, 0u); // flags
	putU32(out, shardCount);
	putU32(out, kDirEntryBytes);
	putU32(out, 0u); // reserved
	putU64(out, totalNotes);
	putU64(out, dataOffset);
	putU64(out, totalBytes);
}

// Builds a whole FVC8 file from notes. Notes are sorted by position (the
// stable sort establishes the chord order), then split into balanced shards
// of about kShardNoteBudget notes; a chord is never split across shards, so
// a shard can carry a few notes more. Shards may span many seconds, so each
// shard pays its increment markers (lanes + types + indexes) once, whatever
// its note count: note elements stay exactly 8.000 bytes per note (16.000
// with a duration). encodeShard orders each shard for the fewest increment
// markers. Empty input yields a valid empty chart.
static inline bool encodeFile(const std::vector<Note>& in, std::vector<uint8_t>& out) {
	out.clear();
	std::vector<Note> notes = in;
	for (Note& n : notes) {
		n.pos = normPos(n.pos);
		n.dur = normDur(n.dur);
		n.lane &= kMaxLane;
		n.type &= kMaxType;
	}
	std::stable_sort(notes.begin(), notes.end(), [](const Note& a, const Note& b) { return a.pos < b.pos; });
	struct BuiltShard {
		DirEntry e;
		std::vector<uint8_t> payload;
	};
	std::vector<BuiltShard> shards;
	if (!notes.empty()) {
		const size_t shardCount = (notes.size() + kShardNoteBudget - 1) / kShardNoteBudget;
		const size_t perShard = (notes.size() + shardCount - 1) / shardCount;
		size_t i = 0;
		while (i < notes.size()) {
			size_t j = std::min(notes.size(), i + perShard);
			// Keep every chord (equal position) together in one shard.
			while (j < notes.size() && notes[j].pos == notes[j - 1].pos) ++j;
			BuiltShard bs;
			if (!encodeShard(notes.data() + i, j - i, bs.payload)) return false;
			ShardStats st;
			if (!parseShardHeader(bs.payload.data(), bs.payload.size(), st)) return false;
			bs.e.sec = secondOf(st.firstPos);
			bs.e.noteCount = st.noteCount;
			bs.e.payloadBytes = bs.payload.size();
			bs.e.firstPos = st.firstPos;
			bs.e.lastPos = st.lastPos;
			shards.push_back(std::move(bs));
			i = j;
		}
	}
	const uint64_t dataOffset = (uint64_t)kHeaderBytes + (uint64_t)shards.size() * kDirEntryBytes;
	uint64_t totalBytes = dataOffset;
	uint64_t totalNotes = 0;
	for (const BuiltShard& bs : shards) {
		totalBytes += bs.payload.size();
		totalNotes += bs.e.noteCount;
	}
	out.reserve((size_t)totalBytes);
	putFileHeader(out, (uint32_t)shards.size(), totalNotes, dataOffset, totalBytes);
	uint64_t off = dataOffset;
	for (BuiltShard& bs : shards) {
		bs.e.payloadOffset = off;
		off += bs.e.payloadBytes;
		putU64(out, (uint64_t)bs.e.sec);
		putU64(out, bs.e.noteCount);
		putU64(out, bs.e.payloadOffset);
		putU64(out, bs.e.payloadBytes);
		putF64(out, bs.e.firstPos);
		putF64(out, bs.e.lastPos);
	}
	for (const BuiltShard& bs : shards) out.insert(out.end(), bs.payload.begin(), bs.payload.end());
	return out.size() == totalBytes;
}

static inline bool parseFile(const uint8_t* data, size_t size, uint32_t& shardCount, uint64_t& totalNotes) {
	if (!data || size < kHeaderBytes) return false;
	if (std::memcmp(data, kMagic, 4) != 0) return false;
	const uint16_t version = (uint16_t)(data[4] | ((uint16_t)data[5] << 8u));
	const uint16_t headerBytes = (uint16_t)(data[6] | ((uint16_t)data[7] << 8u));
	const uint32_t flags = getU32(data + 8);
	shardCount = getU32(data + 12);
	const uint32_t dirEntryBytes = getU32(data + 16);
	const uint32_t reserved = getU32(data + 20);
	totalNotes = getU64(data + 24);
	const uint64_t dataOffset = getU64(data + 32);
	const uint64_t totalBytes = getU64(data + 40);
	if ((version != kVersion && version != kLegacyPerSecondShardVersion
			&& version != kLegacyPositionOrderVersion)
			|| headerBytes != kHeaderBytes || flags != 0u) return false;
	if (dirEntryBytes != kDirEntryBytes || reserved != 0u) return false;
	if (dataOffset != (uint64_t)kHeaderBytes + (uint64_t)shardCount * kDirEntryBytes) return false;
	if (totalBytes != (uint64_t)size) return false;
	return true;
}

static inline bool dirEntryAt(const uint8_t* data, size_t size, uint32_t idx, DirEntry& out) {
	uint32_t shardCount = 0;
	uint64_t totalNotes = 0;
	if (!parseFile(data, size, shardCount, totalNotes)) return false;
	if (idx >= shardCount) return false;
	const uint8_t* p = data + kHeaderBytes + (size_t)idx * kDirEntryBytes;
	out.sec = (int64_t)getU64(p + 0);
	out.noteCount = getU64(p + 8);
	out.payloadOffset = getU64(p + 16);
	out.payloadBytes = getU64(p + 24);
	out.firstPos = getF64(p + 32);
	out.lastPos = getF64(p + 40);
	if (out.payloadOffset > (uint64_t)size) return false;
	if (out.payloadBytes > (uint64_t)size - out.payloadOffset) return false;
	return true;
}

static inline bool decodeFile(const uint8_t* data, size_t size, std::vector<Note>& out) {
	out.clear();
	uint32_t shardCount = 0;
	uint64_t totalNotes = 0;
	if (!parseFile(data, size, shardCount, totalNotes)) return false;
	if (totalNotes > 0xFFFFFFFFull) return false;
	// Validate the directory counts BEFORE reserving anything, so a corrupt
	// header cannot trigger a giant allocation.
	uint64_t dirNotes = 0;
	for (uint32_t s = 0; s < shardCount; ++s) {
		DirEntry e;
		if (!dirEntryAt(data, size, s, e)) return false;
		if (e.noteCount > e.payloadBytes / 8u) return false;
		if (e.noteCount > totalNotes || dirNotes > totalNotes - e.noteCount) return false;
		dirNotes += e.noteCount;
	}
	if (dirNotes != totalNotes) return false;
	const uint64_t reserveCap = std::min<uint64_t>(totalNotes, (uint64_t)size / 8u);
	out.reserve((size_t)reserveCap);
	std::vector<Note> tmp;
	for (uint32_t s = 0; s < shardCount; ++s) {
		DirEntry e;
		if (!dirEntryAt(data, size, s, e)) return false;
		if (!decodeShard(data + e.payloadOffset, (size_t)e.payloadBytes, tmp)) return false;
		if (tmp.size() != e.noteCount) return false;
		if (tmp.empty()) {
			if (e.firstPos != 0.0 || e.lastPos != 0.0) return false;
		} else {
			double mn = tmp[0].pos, mx = tmp[0].pos;
			for (const Note& n : tmp) {
				if (n.pos < mn) mn = n.pos;
				if (n.pos > mx) mx = n.pos;
			}
			if (mn != e.firstPos || mx != e.lastPos) return false;
			if (secondOf(mn) != e.sec) return false;
		}
		out.insert(out.end(), tmp.begin(), tmp.end());
	}
	if (out.size() != totalNotes) return false;
	return true;
}

} // namespace fvc8

#endif // CHART_FORMAT_H
