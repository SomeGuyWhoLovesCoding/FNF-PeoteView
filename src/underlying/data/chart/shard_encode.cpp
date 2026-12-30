#include "formats/funkin-view-vibe/chart_format.h"

namespace fvc8 {

static thread_local std::vector<Note> g_workNotes;
static thread_local std::vector<Note> g_orderNotes;

void putU32(std::vector<uint8_t>& o, uint32_t v) {
	const size_t at = o.size();
	o.resize(at + 4);
	std::memcpy(o.data() + at, &v, 4);
}
void putU64(std::vector<uint8_t>& o, uint64_t v) {
	const size_t at = o.size();
	o.resize(at + 8);
	std::memcpy(o.data() + at, &v, 8);
}
void putF64(std::vector<uint8_t>& o, double d) { putU64(o, dblBits(d)); }
void writeU32At(std::vector<uint8_t>& o, size_t at, uint32_t v) {
	std::memcpy(o.data() + at, &v, 4);
}

static inline uint32_t incHitsBounded(uint32_t cur, uint32_t target, uint32_t range) {
	return target >= cur ? target - cur : (uint32_t)(range - (cur - target));
}
static inline uint64_t markerHits(uint32_t lane, uint32_t type, uint32_t idx, const Note& n,
		uint32_t laneRange, uint32_t typeRange, uint32_t indexRange) {
	const uint32_t kind = n.kindLo;
	return (uint64_t)incHitsBounded(lane, kind & 0xFFu, laneRange)
		+ (uint64_t)incHitsBounded(type, kind >> 8, typeRange)
		+ (uint64_t)incHitsBounded(idx, n.idx, indexRange);
}

static uint64_t markerCostPtr(const Note* seq, size_t count,
		uint32_t laneRange, uint32_t typeRange, uint32_t indexRange) {
	uint32_t lane = 0, type = 0, idx = 0;
	uint64_t cost = 0;
	for (size_t i = 0; i < count; ++i) {
		const Note& n = seq[i];
		cost += markerHits(lane, type, idx, n, laneRange, typeRange, indexRange);
		const uint32_t kind = n.kindLo;
		lane = kind & 0xFFu;
		type = kind >> 8;
		idx = n.idx;
	}
	return cost;
}

static inline uint32_t incHitsWrapped(uint32_t cur, uint32_t target, uint32_t range) {
	if (range <= 1u) return 0u;
	return target >= cur ? target - cur : (uint32_t)(range - (cur - target));
}
static inline uint32_t incCounter(uint32_t target, uint32_t range) {
	if (range <= 1u) return 0u;
	return target < range ? target : target % range;
}

uint64_t markerCost(const std::vector<Note>& seq,
		uint32_t laneRange, uint32_t typeRange, uint32_t indexRange) {
	uint32_t lane = 0, type = 0, idx = 0;
	uint64_t cost = 0;
	for (const Note& n : seq) {
		const uint32_t kind = n.kindLo;
		const uint32_t nl = kind & 0xFFu;
		const uint32_t nt = kind >> 8;
		cost += (uint64_t)incHitsWrapped(lane, nl, laneRange)
			+ (uint64_t)incHitsWrapped(type, nt, typeRange)
			+ (uint64_t)incHitsWrapped(idx, n.idx, indexRange);
		lane = incCounter(nl, laneRange);
		type = incCounter(nt, typeRange);
		idx = incCounter(n.idx, indexRange);
	}
	return cost;
}

static void orderShardForIncrements(Note* notes, size_t n,
		uint32_t laneRange, uint32_t typeRange, uint32_t indexRange) {
	if (n < 2) return;
	const uint64_t baseCost = markerCostPtr(notes, n, laneRange, typeRange, indexRange);
	if (baseCost == 0) return;
	if (notes[0].pos == notes[n - 1].pos) return;
	const uint32_t INF = 0xFFFFFFFFu;
	auto satAdd = [INF](uint32_t a, uint64_t b) -> uint32_t {
		const uint64_t s = (uint64_t)a + b;
		return s >= (uint64_t)INF ? INF : (uint32_t)s;
	};

	if (n <= 13) {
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
				const uint32_t ak = a.kindLo;
				for (size_t k = 0; k < n; ++k) {
					if ((mask >> k) & 1u) continue;
					const int8_t p = pred[k];
					if (p >= 0 && ((mask >> (unsigned)p) & 1u) == 0u) continue;
					const uint32_t nc = satAdd(cur, markerHits(ak & 0xFFu, ak >> 8, a.idx, notes[k], laneRange, typeRange, indexRange));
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
		if ((uint64_t)bestCost >= baseCost) return;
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
		std::memcpy(notes, ordered.data(), n * sizeof(Note));
		return;
	}

	bool allUnique = true;
	for (size_t i = 1; i < n; ++i) {
		if (notes[i].pos == notes[i - 1].pos) {
			allUnique = false;
			break;
		}
	}
	std::vector<size_t> runBegin, runEnd;
	size_t runs = n;
	if (!allUnique) {
		runBegin.reserve(n);
		runEnd.reserve(n);
		for (size_t i = 0; i < n; ) {
			size_t j = i + 1;
			while (j < n && notes[j].pos == notes[i].pos) ++j;
			runBegin.push_back(i);
			runEnd.push_back(j);
			i = j;
		}
		runs = runBegin.size();
	}
	if (runs <= 1) return;
	auto runStart = [&](size_t r) -> size_t { return allUnique ? r : runBegin[r]; };
	auto runStop = [&](size_t r) -> size_t { return allUnique ? r + 1 : runEnd[r]; };
	auto runCost = [&](uint32_t lane, uint32_t type, uint32_t idx, size_t r,
			uint32_t& endLane, uint32_t& endType, uint32_t& endIdx) -> uint64_t {
		uint64_t c = 0;
		for (size_t i = runStart(r); i < runStop(r); ++i) {
			c += markerHits(lane, type, idx, notes[i], laneRange, typeRange, indexRange);
			const uint32_t kind = notes[i].kindLo;
			lane = kind & 0xFFu;
			type = kind >> 8;
			idx = notes[i].idx;
		}
		endLane = lane;
		endType = type;
		endIdx = idx;
		return c;
	};

	static thread_local std::vector<size_t> bestOrder;
	bestOrder.resize(runs);
	for (size_t r = 0; r < runs; ++r) bestOrder[r] = r;
	uint64_t bestCost = baseCost;

	if (runs <= 12) {
		std::vector<uint32_t> startCost(runs, INF);
		std::vector<uint32_t> trans((size_t)runs * runs, INF);
		uint32_t el = 0, et = 0, ei = 0;
		for (size_t r = 0; r < runs; ++r)
			startCost[r] = satAdd(0u, runCost(0, 0, 0, r, el, et, ei));
		for (size_t a = 0; a < runs; ++a) {
			const Note& ln = notes[runStop(a) - 1];
			const uint32_t lk = ln.kindLo;
			const uint32_t cl = lk & 0xFFu;
			const uint32_t ct = lk >> 8;
			const uint32_t ci = ln.idx;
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
		static thread_local std::vector<size_t> ord, tmp;
		static thread_local std::vector<uint64_t> keys;
		ord.resize(runs);
		tmp.resize(runs);
		keys.resize(runs);
		auto consider = [&](const std::vector<size_t>& order) {
			uint32_t cl = 0, ct = 0, ci = 0;
			uint64_t c = 0;
			for (size_t r : order) {
				uint32_t el = 0, et = 0, ei = 0;
				c += runCost(cl, ct, ci, r, el, et, ei);
				if (c >= bestCost) return;
				cl = el;
				ct = et;
				ci = ei;
			}
			if (c < bestCost) {
				bestCost = c;
				std::memcpy(bestOrder.data(), order.data(), runs * sizeof(size_t));
			}
		};
		auto sortedRuns = [&]() {
			uint64_t used = 0;
			for (size_t r = 0; r < runs; ++r) {
				const Note& x = notes[runStart(r)];
				const uint32_t xk = x.kindLo;
				const uint64_t k = ((uint64_t)(xk & 0xFFu) << 56) | ((uint64_t)(xk >> 8) << 32) | (uint64_t)x.idx;
				keys[r] = k;
				used |= k;
				ord[r] = r;
			}
			for (unsigned shift = 0; shift < 64; shift += 8) {
				if (((used >> shift) & 0xFFu) == 0) continue;
				size_t count[256];
				std::memset(count, 0, sizeof(count));
				for (size_t r = 0; r < runs; ++r)
					++count[(keys[ord[r]] >> shift) & 0xFFu];
				size_t sum = 0;
				for (size_t b = 0; b < 256; ++b) {
					const size_t c = count[b];
					count[b] = sum;
					sum += c;
				}
				for (size_t r = 0; r < runs; ++r) {
					const size_t id = ord[r];
					tmp[count[(keys[id] >> shift) & 0xFFu]++] = id;
				}
				ord.swap(tmp);
			}
		};
		sortedRuns();
		consider(ord);
	}
	if (bestCost >= baseCost) return;
	g_orderNotes.resize(n);
	Note* dst = g_orderNotes.data();
	for (size_t r : bestOrder) {
		const size_t begin = runStart(r);
		const size_t len = runStop(r) - begin;
		std::memcpy(dst, notes + begin, len * sizeof(Note));
		dst += len;
	}
	std::memcpy(notes, g_orderNotes.data(), n * sizeof(Note));
}

static void sortByPos(std::vector<Note>& notes) {
	for (size_t i = 1; i < notes.size(); ++i) {
		if (notes[i].pos < notes[i - 1].pos) {
			std::stable_sort(notes.begin(), notes.end(), [](const Note& a, const Note& b) { return a.pos < b.pos; });
			return;
		}
	}
}

struct RegularPiece {
	uint32_t local = 0;
	uint32_t laneHits = 0;
	uint32_t typeHits = 0;
	uint32_t idxHits = 0;
};
static thread_local std::vector<RegularPiece> g_pieces;

static bool encodeShardSorted(Note* sorted, size_t count, std::vector<uint8_t>& out,
		size_t outBase, ShardStats* statsOut) {
	if (count > 0xFFFFFFFFull) return false;
	uint32_t laneRange = 1, typeRange = 1, indexRange = 1;
	for (size_t i = 0; i < count; ++i) {
		const Note& n = sorted[i];
		const uint32_t kind = n.kindLo;
		const uint32_t lane = kind & 0xFFu;
		const uint32_t type = kind >> 8;
		if (lane + 1u > laneRange) laneRange = lane + 1u;
		if (type + 1u > typeRange) typeRange = type + 1u;
		if (n.idx + 1u > indexRange) indexRange = n.idx + 1u;
	}
	const double firstPos = count ? sorted[0].pos : 0.0;
	const double lastPos = count ? sorted[count - 1].pos : 0.0;

	orderShardForIncrements(sorted, count, laneRange, typeRange, indexRange);

	g_pieces.clear();
	if (count) g_pieces.reserve(count);
	uint32_t curLane = 0, curType = 0, curIdx = 0;
	uint64_t incrementCount = 0;
	for (size_t i = 0; i < count; ++i) {
		const Note& n = sorted[i];
		const uint32_t kind = n.kindLo;
		const uint32_t lane = kind & 0xFFu;
		const uint32_t type = kind >> 8;
		RegularPiece piece;
		piece.local = (uint32_t)i;
		piece.laneHits = incHitsBounded(curLane, lane, laneRange);
		piece.typeHits = incHitsBounded(curType, type, typeRange);
		piece.idxHits = incHitsBounded(curIdx, n.idx, indexRange);
		incrementCount += (uint64_t)piece.laneHits + (uint64_t)piece.typeHits + (uint64_t)piece.idxHits;
		curLane = lane;
		curType = type;
		curIdx = n.idx;
		g_pieces.push_back(piece);
	}

	const uint64_t elemCount = shardElemCount(incrementCount, (uint64_t)count);
	if (incrementCount > 0xFFFFFFFFull || elemCount > kMaxShardElems || elemCount > 0xFFFFFFFFull) return false;
	const size_t totalBytes = (size_t)kShardHeaderBytes + (size_t)elemCount * 8u;
	out.resize(outBase + totalBytes);
	uint8_t* const base = out.data() + outBase;
	const uint32_t elem32 = (uint32_t)elemCount;
	const uint32_t count32 = (uint32_t)count;
	const uint32_t inc32 = (uint32_t)incrementCount;
	std::memcpy(base + 0, &elem32, 4);
	std::memcpy(base + 4, &count32, 4);
	std::memcpy(base + 8, &laneRange, 4);
	std::memcpy(base + 12, &typeRange, 4);
	std::memcpy(base + 16, &indexRange, 4);
	std::memcpy(base + 20, &inc32, 4);
	std::memcpy(base + 24, &firstPos, 8);
	std::memcpy(base + 32, &lastPos, 8);
	uint8_t* p = base + kShardHeaderBytes;
	auto storeU64 = [&p](uint64_t v) {
		std::memcpy(p, &v, 8);
		p += 8;
	};
	auto storeMarkerBits = [&](uint64_t m) {
		storeU64(m);
		storeU64(0ull);
	};
	auto storeMarkers = [&](uint64_t m, uint32_t hits) {
		for (uint32_t k = 0; k < hits; ++k) storeMarkerBits(m);
	};
	storeMarkerBits(kNotePosMarker);
	for (const RegularPiece& piece : g_pieces) {
		storeMarkers(kLaneIncrementMarker, piece.laneHits);
		storeMarkers(kTypeIncrementMarker, piece.typeHits);
		storeMarkers(kIndexIncrementMarker, piece.idxHits);
		storeU64(dblBits(sorted[piece.local].pos));
	}
	storeMarkerBits(kNoteDurMarker);
	for (size_t i = 0; i < count; ++i)
		storeU64(dblBits(sorted[i].dur));
	const bool ok = (size_t)(p - base) == totalBytes;
	if (ok && statsOut) {
		ShardStats st;
		st.noteCount = count32;
		st.elemCount = elem32;
		st.incrementCount = inc32;
		st.laneRange = laneRange;
		st.typeRange = typeRange;
		st.indexRange = indexRange;
		st.firstPos = firstPos;
		st.lastPos = lastPos;
		*statsOut = st;
	}
	return ok;
}

static inline bool spamTrackAligned(const SpamTrack& a, const SpamTrack& b) {
	return a.count == b.count && dblBits(a.basePos) == dblBits(b.basePos) && dblBits(a.step) == dblBits(b.step);
}
static inline bool spamTrackSameColumn(const SpamTrack& a, const SpamTrack& b) {
	return a.lane() == b.lane() && a.idx == b.idx;
}
static bool spamTrackArrayOrderOk(const SpamTrack* tracks, size_t count) {
	for (size_t i = 0; i < count; ++i) {
		if (!spamTrackValid(tracks[i], true)) return false;
		if (i == 0) continue;
		const SpamTrack& t = tracks[i];
		const SpamTrack& prev = tracks[i - 1];
		if (t.basePos < prev.basePos) return false;
		// Overlapping markers are allowed on different columns, aligned or
		// not. The same column still conflicts.
		for (size_t j = i; j-- > 0;) {
			if (!(t.basePos <= spamTrackLastPos(tracks[j]))) continue;
			if (spamTrackSameColumn(tracks[j], t)) return false;
		}
	}
	return true;
}
static bool buildSpamTrackGroups(const std::vector<SpamTrack>& tracks,
		std::vector<std::vector<SpamTrack>>& groups) {
	groups.clear();
	if (!tracks.empty() && !spamTrackArrayOrderOk(tracks.data(), tracks.size())) return false;
	double groupMaxLast = 0.0;
	for (const SpamTrack& t : tracks) {
		const double last = spamTrackLastPos(t);
		if (!groups.empty() && t.basePos <= groupMaxLast) {
			groups.back().push_back(t);
			if (last > groupMaxLast) groupMaxLast = last;
		} else {
			groups.push_back({t});
			groupMaxLast = last;
		}
	}
	return true;
}

static bool encodeSpamShardAt(const SpamTrack* tracks, size_t count, std::vector<uint8_t>& out,
		size_t outBase, ShardStats* statsOut) {
	if (count == 0 || count > 0xFFFFFFFFull || !tracks) return false;
	const uint64_t elemCount = spamShardElemCount((uint64_t)count);
	if (elemCount > kMaxShardElems || elemCount > 0xFFFFFFFFull) return false;
	if (!spamTrackArrayOrderOk(tracks, count)) return false;
	uint64_t totalNotes = 0;
	uint32_t laneRange = 1, typeRange = 1, indexRange = 1;
	double firstPos = 0.0, lastPos = 0.0;
	for (size_t i = 0; i < count; ++i) {
		const SpamTrack& t = tracks[i];
		if (i == 0) firstPos = t.basePos;
		const double tLast = spamTrackLastPos(t);
		if (i == 0 || tLast > lastPos) lastPos = tLast;
		totalNotes += t.count;
		if (totalNotes > (uint64_t)kSpamTrackMaxNotes32) return false;
		if (t.lane() + 1u > laneRange) laneRange = t.lane() + 1u;
		if (t.type() + 1u > typeRange) typeRange = t.type() + 1u;
		if (t.idx + 1u > indexRange) indexRange = t.idx + 1u;
	}
	const size_t totalBytes = (size_t)kShardHeaderBytes + (size_t)elemCount * 8u;
	out.resize(outBase + totalBytes);
	uint8_t* const base = out.data() + outBase;
	const uint32_t elem32 = (uint32_t)elemCount;
	const uint32_t notes32 = (uint32_t)totalNotes;
	const uint32_t zero = 0u;
	std::memcpy(base + 0, &elem32, 4);
	std::memcpy(base + 4, &notes32, 4);
	std::memcpy(base + 8, &laneRange, 4);
	std::memcpy(base + 12, &typeRange, 4);
	std::memcpy(base + 16, &indexRange, 4);
	std::memcpy(base + 20, &zero, 4);
	std::memcpy(base + 24, &firstPos, 8);
	std::memcpy(base + 32, &lastPos, 8);
	uint8_t* p = base + kShardHeaderBytes;
	auto storeU64 = [&p](uint64_t v) {
		std::memcpy(p, &v, 8);
		p += 8;
	};
	// Position part: the regular position marker, then the spam track marker
	// for the array of SpamTrack structs.
	storeU64(kNotePosMarker);
	storeU64(0ull);
	storeU64(kSpamTrackMarker);
	storeU64(0ull);
	storeU64((uint64_t)count);
	for (size_t i = 0; i < count; ++i) {
		const SpamTrack& t = tracks[i];
		storeU64(dblBits(t.basePos));
		storeU64(dblBits(t.step));
		storeU64(dblBits(t.dur));
		storeU64(t.count);
		storeU64(spamTrackKindWord(t));
	}
	const bool ok = (size_t)(p - base) == totalBytes;
	if (ok && statsOut) {
		ShardStats st;
		st.noteCount = notes32;
		st.elemCount = elem32;
		st.incrementCount = 0u;
		st.laneRange = laneRange;
		st.typeRange = typeRange;
		st.indexRange = indexRange;
		st.spamTrackCount = (uint32_t)count;
		st.spamTrackNotes = notes32;
		st.spamShard = true;
		st.firstPos = firstPos;
		st.lastPos = lastPos;
		*statsOut = st;
	}
	return ok;
}

static inline bool normalizeNote(Note& n) {
	n.pos = normPos(n.pos);
	if (dblBits(n.pos) == kIndexIncrementMarker) return false;
	n.dur = normDur(n.dur);
	return n.idx != 0xFFFFFFFFu;
}

bool encodeShard(const Note* notes, size_t count, std::vector<uint8_t>& out,
		ShardStats* statsOut) {
	out.clear();
	if (count > 0xFFFFFFFFull || (count && !notes)) return false;
	g_workNotes.resize(count);
	for (size_t i = 0; i < count; ++i) {
		Note n = notes[i];
		if (!normalizeNote(n)) return false;
		g_workNotes[i] = n;
	}
	sortByPos(g_workNotes);
	return encodeShardSorted(g_workNotes.data(), g_workNotes.size(), out, 0u, statsOut);
}

bool encodeSpamShard(const SpamTrack* tracks, size_t count, std::vector<uint8_t>& out,
		ShardStats* statsOut) {
	out.clear();
	return encodeSpamShardAt(tracks, count, out, 0u, statsOut);
}

struct DetectedRun {
	size_t begin = 0;
	size_t end = 0;
	SpamTrack track;
};

static inline bool sameTrackStyle(const Note& a, const Note& b) {
	return a.kindLo == b.kindLo && a.idx == b.idx && dblBits(a.dur) == dblBits(b.dur);
}

// Finds maximal runs of notes that form an exact spam track: same lane, type,
// index and duration; strictly increasing positions; step below the 0.05 ms
// skip gap; every position equals spamTrackPos(basePos, step, k) bit-for-bit.
static void detectSpamTracks(const std::vector<Note>& sorted, std::vector<DetectedRun>& out) {
	out.clear();
	const size_t n = sorted.size();
	size_t i = 0;
	while (i + 1 < n) {
		const Note& first = sorted[i];
		const Note& second = sorted[i + 1];
		const double step = second.pos - first.pos;
		if (!(step > 0.0) || !(step < kSpamAutoDetectMaxStep) || !sameTrackStyle(first, second)
				|| dblBits(second.pos) != dblBits(spamTrackPos(first.pos, step, 1))) {
			++i;
			continue;
		}
		size_t j = i + 2;
		while (j < n && (uint64_t)(j - i) < (uint64_t)kSpamTrackMaxNotes32
				&& sameTrackStyle(first, sorted[j])
				&& sorted[j].pos > sorted[j - 1].pos
				&& dblBits(sorted[j].pos) == dblBits(spamTrackPos(first.pos, step, (uint64_t)(j - i)))) {
			++j;
		}
		if (j - i >= (size_t)kSpamTrackMinNotes) {
			DetectedRun run;
			run.begin = i;
			run.end = j;
			run.track.basePos = first.pos;
			run.track.step = step;
			run.track.dur = first.dur;
			run.track.count = (uint64_t)(j - i);
			run.track.idx = first.idx;
			run.track.kindLo = first.kindLo;
			out.push_back(run);
			i = j;
			continue;
		}
		++i;
	}
}

static void writeFileHeader(uint8_t* p, uint32_t shardCount,
		U128 totalNotes, uint64_t dataOffset, uint64_t totalBytes) {
	std::memcpy(p, kMagic, 4);
	p[4] = (uint8_t)(kVersion & 0xFFu);
	p[5] = (uint8_t)((kVersion >> 8u) & 0xFFu);
	p[6] = (uint8_t)(kHeaderBytes & 0xFFu);
	p[7] = (uint8_t)((kHeaderBytes >> 8u) & 0xFFu);
	const uint32_t zero = 0u;
	const uint32_t dirBytes = kDirEntryBytes;
	std::memcpy(p + 8, &zero, 4);
	std::memcpy(p + 12, &shardCount, 4);
	std::memcpy(p + 16, &dirBytes, 4);
	std::memcpy(p + 20, &zero, 4);
	std::memcpy(p + 24, &totalNotes.lo, 8);
	std::memcpy(p + 32, &totalNotes.hi, 8);
	std::memcpy(p + 40, &dataOffset, 8);
	std::memcpy(p + 48, &totalBytes, 8);
}

static void writeDirEntry(uint8_t* de, int64_t sec, U128 noteCount,
		uint64_t payloadOffset, uint64_t payloadBytes, double firstPos, double lastPos) {
	std::memcpy(de + 0, &sec, 8);
	std::memcpy(de + 8, &noteCount.lo, 8);
	std::memcpy(de + 16, &noteCount.hi, 8);
	std::memcpy(de + 24, &payloadOffset, 8);
	std::memcpy(de + 32, &payloadBytes, 8);
	std::memcpy(de + 40, &firstPos, 8);
	std::memcpy(de + 48, &lastPos, 8);
}

bool encodeFileWithTracks(const std::vector<Note>& notes,
		const std::vector<SpamTrack>& tracks, std::vector<uint8_t>& out) {
	out.clear();
	std::vector<Note> regular;
	regular.reserve(notes.size());
	for (Note n : notes) {
		if (!normalizeNote(n)) return false;
		regular.push_back(n);
	}
	sortByPos(regular);
	std::vector<SpamTrack> tr = tracks;
	for (const SpamTrack& t : tr) {
		if (!spamTrackValid(t, true)) return false;
	}
	std::stable_sort(tr.begin(), tr.end(), [](const SpamTrack& a, const SpamTrack& b) {
		return a.basePos < b.basePos;
	});
	std::vector<std::vector<SpamTrack>> groups;
	if (!buildSpamTrackGroups(tr, groups)) return false;
	// Compress exact spam runs still present in regular notes (for example after
	// an editor materialized a track). Runs that collide with an explicit track
	// stay literal.
	{
		std::vector<DetectedRun> detected;
		detectSpamTracks(regular, detected);
		std::vector<DetectedRun> keep;
		for (const DetectedRun& run : detected) {
			const double runLast = spamTrackLastPos(run.track);
			bool overlaps = false;
			for (const SpamTrack& t : tr) {
				if (run.track.basePos <= spamTrackLastPos(t) && runLast >= t.basePos) { overlaps = true; break; }
			}
			if (!overlaps) keep.push_back(run);
		}
		if (!keep.empty()) {
			std::vector<Note> newRegular;
			newRegular.reserve(regular.size());
			size_t cursor = 0;
			for (const DetectedRun& run : keep) {
				for (size_t i = cursor; i < run.begin; ++i) newRegular.push_back(regular[i]);
				SpamTrack t = run.track;
				tr.push_back(t);
				cursor = run.end;
			}
			for (size_t i = cursor; i < regular.size(); ++i) newRegular.push_back(regular[i]);
			regular.swap(newRegular);
			std::stable_sort(tr.begin(), tr.end(), [](const SpamTrack& a, const SpamTrack& b) {
				return a.basePos < b.basePos;
			});
			if (!buildSpamTrackGroups(tr, groups)) return false;
		}
	}
	// A regular note strictly inside a spam track span must be on another
	// column. Notes at the exact first or last track position are allowed on
	// any column and ordered around the track.
	for (const Note& n : regular) {
		for (const SpamTrack& t : tr) {
			if (n.pos < t.basePos) break;
			const double last = spamTrackLastPos(t);
			if (n.pos > t.basePos && n.pos < last
					&& n.idx == t.idx && n.lane() == t.lane()) return false;
		}
	}

	struct PlanShard {
		bool spam = false;
		size_t begin = 0;
		size_t end = 0;
		std::vector<SpamTrack> tracks;
	};
	std::vector<PlanShard> plan;
	const size_t R = regular.size();
	const size_t plannedShards = R ? (R + kShardNoteBudget - 1) / kShardNoteBudget : 0;
	const size_t perShard = plannedShards ? (R + plannedShards - 1) / plannedShards : 1;
	size_t ri = 0, gi = 0;
	while (ri < R || gi < groups.size()) {
		if (gi < groups.size() && (ri >= R || regular[ri].pos > groups[gi][0].basePos)) {
			PlanShard ps;
			ps.spam = true;
			ps.tracks = groups[gi];
			plan.push_back(ps);
			++gi;
			continue;
		}
		const double nextTrackBase = gi < groups.size() ? groups[gi][0].basePos : 0.0;
		auto allowed = [&](size_t idx) {
			return gi >= groups.size() || regular[idx].pos <= nextTrackBase;
		};
		const size_t start = ri;
		const size_t limit = std::min(R, start + perShard);
		while (ri < limit && allowed(ri)) ++ri;
		if (ri > start) {
			while (ri < R && allowed(ri) && regular[ri].pos == regular[ri - 1].pos) ++ri;
			PlanShard ps;
			ps.spam = false;
			ps.begin = start;
			ps.end = ri;
			plan.push_back(ps);
		}
	}
	const size_t shardCount = plan.size();
	if (shardCount > 0xFFFFFFFFull) return false;
	const uint64_t dataOffset = (uint64_t)kHeaderBytes + (uint64_t)shardCount * kDirEntryBytes;
	out.resize((size_t)dataOffset);
	U128 totalNotes;
	for (size_t s = 0; s < shardCount; ++s) {
		const PlanShard& ps = plan[s];
		const size_t payloadOffset = out.size();
		ShardStats st;
		if (ps.spam) {
			if (!encodeSpamShardAt(ps.tracks.data(), ps.tracks.size(), out, payloadOffset, &st)) {
				out.clear();
				return false;
			}
		} else {
			if (!encodeShardSorted(regular.data() + ps.begin, ps.end - ps.begin, out, payloadOffset, &st)) {
				out.clear();
				return false;
			}
		}
		uint8_t* de = out.data() + kHeaderBytes + s * kDirEntryBytes;
		const int64_t sec = secondOf(st.firstPos);
		const U128 noteCount((uint64_t)st.noteCount);
		const uint64_t payloadOffset64 = (uint64_t)payloadOffset;
		const uint64_t payloadBytes = (uint64_t)out.size() - payloadOffset64;
		writeDirEntry(de, sec, noteCount, payloadOffset64, payloadBytes, st.firstPos, st.lastPos);
		totalNotes += noteCount;
	}
	const uint64_t totalBytes = (uint64_t)out.size();
	writeFileHeader(out.data(), (uint32_t)shardCount, totalNotes, dataOffset, totalBytes);
	return true;
}

bool encodeFile(const std::vector<Note>& in, std::vector<uint8_t>& out) {
	out.clear();
	std::vector<Note>& notes = g_workNotes;
	notes.assign(in.begin(), in.end());
	for (Note& n : notes)
		if (!normalizeNote(n)) return false;
	sortByPos(notes);
	std::vector<DetectedRun> runs;
	detectSpamTracks(notes, runs);
	std::vector<Note> regular;
	regular.reserve(notes.size());
	std::vector<SpamTrack> tracks;
	tracks.reserve(runs.size());
	size_t cursor = 0;
	for (const DetectedRun& run : runs) {
		for (size_t i = cursor; i < run.begin; ++i) regular.push_back(notes[i]);
		tracks.push_back(run.track);
		cursor = run.end;
	}
	for (size_t i = cursor; i < notes.size(); ++i) regular.push_back(notes[i]);
	return encodeFileWithTracks(regular, tracks, out);
}

}
