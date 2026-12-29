#include "include/chart_format.h"

namespace fvc8 {

void putU32(std::vector<uint8_t>& o, uint32_t v) {
	o.push_back((uint8_t)(v & 0xFFu));
	o.push_back((uint8_t)((v >> 8u) & 0xFFu));
	o.push_back((uint8_t)((v >> 16u) & 0xFFu));
	o.push_back((uint8_t)((v >> 24u) & 0xFFu));
}
void putU64(std::vector<uint8_t>& o, uint64_t v) {
	for (int i = 0; i < 8; ++i) o.push_back((uint8_t)((v >> (8u * (unsigned)i)) & 0xFFu));
}
void putF64(std::vector<uint8_t>& o, double d) { putU64(o, dblBits(d)); }
void writeU32At(std::vector<uint8_t>& o, size_t at, uint32_t v) {
	o[at] = (uint8_t)(v & 0xFFu);
	o[at + 1] = (uint8_t)((v >> 8u) & 0xFFu);
	o[at + 2] = (uint8_t)((v >> 16u) & 0xFFu);
	o[at + 3] = (uint8_t)((v >> 24u) & 0xFFu);
}

static inline uint32_t incHits(uint32_t cur, uint32_t target, uint32_t range) {
	if (range <= 1u) return 0u;
	const uint64_t r = range;
	const uint64_t c = cur % r;
	const uint64_t t = target % r;
	return (uint32_t)((t + r - c) % r);
}
static inline uint32_t incHitsBounded(uint32_t cur, uint32_t target, uint32_t range) {
	if (range <= 1u) return 0u;
	return target >= cur ? target - cur : (uint32_t)(range - (cur - target));
}
static inline uint32_t incCounter(uint32_t target, uint32_t range) {
	if (range <= 1u) return 0u;
	return target < range ? target : target % range;
}
static inline uint64_t markerHits(uint32_t lane, uint32_t type, uint32_t idx, const Note& n,
		uint32_t laneRange, uint32_t typeRange, uint32_t indexRange) {
	return (uint64_t)incHitsBounded(lane, n.lane, laneRange)
		+ (uint64_t)incHitsBounded(type, n.type, typeRange)
		+ (uint64_t)incHitsBounded(idx, n.idx, indexRange);
}

uint64_t markerCost(const std::vector<Note>& seq,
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

static inline void pushMarker(std::vector<uint8_t>& out, uint64_t markerBits) {
	putU64(out, markerBits);
	for (uint32_t k = 0; k < kMarkerPadElems; ++k) putU64(out, 0ull);
}
static inline void pushIncrementMarkers(std::vector<uint8_t>& out, uint64_t markerBits, uint32_t hits) {
	for (uint32_t k = 0; k < hits; ++k) pushMarker(out, markerBits);
}

static void orderShardForIncrements(std::vector<Note>& notes,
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
	if (baseCost == 0) return;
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
		notes.swap(ordered);
		return;
	}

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
					if (c == 0) break;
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

bool encodeShard(const Note* notes, size_t count, std::vector<uint8_t>& out,
		ShardStats* statsOut) {
	out.clear();
	std::vector<Note> sorted;
	sorted.reserve(count);
	uint32_t laneRange = 1, typeRange = 1, indexRange = 1;
	for (size_t i = 0; i < count; ++i) {
		Note n = notes[i];
		n.pos = normPos(n.pos);
		if (dblBits(n.pos) == kIndexIncrementMarker) return false;
		n.dur = normDur(n.dur);
		n.lane &= kMaxLane;
		n.type &= kMaxType;
		if (n.idx == 0xFFFFFFFFu) return false;
		if (n.lane + 1u > laneRange) laneRange = n.lane + 1u;
		if (n.type + 1u > typeRange) typeRange = n.type + 1u;
		if (n.idx + 1u > indexRange) indexRange = n.idx + 1u;
		sorted.push_back(n);
	}
	std::stable_sort(sorted.begin(), sorted.end(), [](const Note& a, const Note& b) { return a.pos < b.pos; });
	const double firstPos = sorted.empty() ? 0.0 : sorted.front().pos;
	const double lastPos = sorted.empty() ? 0.0 : sorted.back().pos;
	orderShardForIncrements(sorted, laneRange, typeRange, indexRange);
	uint32_t curLane = 0, curType = 0, curIdx = 0;
	uint64_t incrementCount = 0;
	for (size_t i = 0; i < sorted.size(); ++i) {
		const Note& n = sorted[i];
		incrementCount += markerHits(curLane, curType, curIdx, n, laneRange, typeRange, indexRange);
		curLane = incCounter(n.lane, laneRange);
		curType = incCounter(n.type, typeRange);
		curIdx = incCounter(n.idx, indexRange);
	}
	const uint64_t elemCount = shardElemCount(incrementCount, (uint64_t)sorted.size());
	if (incrementCount > 0xFFFFFFFFull || elemCount > kMaxShardElems || elemCount > 0xFFFFFFFFull) return false;
	out.reserve(kShardHeaderBytes + (size_t)elemCount * 8u);
	putU32(out, (uint32_t)elemCount);
	putU32(out, (uint32_t)sorted.size());
	putU32(out, laneRange);
	putU32(out, typeRange);
	putU32(out, indexRange);
	putU32(out, (uint32_t)incrementCount);
	putF64(out, firstPos);
	putF64(out, lastPos);
	pushMarker(out, kNotePosMarker);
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
		putF64(out, n.pos);
	}
	pushMarker(out, kNoteDurMarker);
	for (size_t i = 0; i < sorted.size(); ++i) putF64(out, sorted[i].dur);
	const bool ok = out.size() == (size_t)kShardHeaderBytes + (size_t)elemCount * 8u;
	if (ok && statsOut) {
		ShardStats st;
		st.noteCount = (uint32_t)sorted.size();
		st.elemCount = (uint32_t)elemCount;
		st.incrementCount = (uint32_t)incrementCount;
		st.laneRange = laneRange;
		st.typeRange = typeRange;
		st.indexRange = indexRange;
		st.firstPos = firstPos;
		st.lastPos = lastPos;
		*statsOut = st;
	}
	return ok;
}

static void putFileHeader(std::vector<uint8_t>& out, uint32_t shardCount,
		uint64_t totalNotes, uint64_t dataOffset, uint64_t totalBytes) {
	for (int i = 0; i < 4; ++i) out.push_back((uint8_t)kMagic[i]);
	out.push_back((uint8_t)(kVersion & 0xFFu));
	out.push_back((uint8_t)((kVersion >> 8u) & 0xFFu));
	out.push_back((uint8_t)(kHeaderBytes & 0xFFu));
	out.push_back((uint8_t)((kHeaderBytes >> 8u) & 0xFFu));
	putU32(out, 0u);
	putU32(out, shardCount);
	putU32(out, kDirEntryBytes);
	putU32(out, 0u);
	putU64(out, totalNotes);
	putU64(out, dataOffset);
	putU64(out, totalBytes);
}

bool encodeFile(const std::vector<Note>& in, std::vector<uint8_t>& out) {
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
			while (j < notes.size() && notes[j].pos == notes[j - 1].pos) ++j;
			BuiltShard bs;
			ShardStats st;
			if (!encodeShard(notes.data() + i, j - i, bs.payload, &st)) return false;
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

}
