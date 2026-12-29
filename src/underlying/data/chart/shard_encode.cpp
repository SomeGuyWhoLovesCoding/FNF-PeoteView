#include "include/chart_format.h"
#include <limits>

namespace fvc8 {

static thread_local std::vector<Note> g_workNotes;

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

static void sortByPos(std::vector<Note>& notes) {
	for (size_t i = 1; i < notes.size(); ++i) {
		if (notes[i].pos < notes[i - 1].pos) {
			std::stable_sort(notes.begin(), notes.end(), [](const Note& a, const Note& b) { return a.pos < b.pos; });
			return;
		}
	}
}

static inline bool normalizeNote(Note& n) {
	n.pos = normPos(n.pos);
	if (dblBits(n.pos) == kIndexIncrementMarker) return false;
	n.dur = normDur(n.dur);
	return n.idx != 0xFFFFFFFFu;
}

static bool encodeShardSorted(const Note* sorted, size_t count, std::vector<uint8_t>& out,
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
	uint32_t curLane = 0, curType = 0, curIdx = 0;
	uint64_t incrementCount = 0;
	for (size_t i = 0; i < count; ++i) {
		const Note& n = sorted[i];
		const uint32_t kind = n.kindLo;
		const uint32_t lane = kind & 0xFFu;
		const uint32_t type = kind >> 8;
		incrementCount += (uint64_t)incHitsBounded(curLane, lane, laneRange)
			+ (uint64_t)incHitsBounded(curType, type, typeRange)
			+ (uint64_t)incHitsBounded(curIdx, n.idx, indexRange);
		curLane = lane;
		curType = type;
		curIdx = n.idx;
	}
	const uint64_t elemCount = shardElemCount(incrementCount, (uint64_t)count);
	if (incrementCount > 0xFFFFFFFFull || elemCount > kMaxShardElems || elemCount > 0xFFFFFFFFull) return false;
	const uint64_t totalBytes64 = (uint64_t)kShardHeaderBytes + elemCount * 8ull;
	if (totalBytes64 > (uint64_t)(std::numeric_limits<size_t>::max)() - (uint64_t)outBase) return false;
	const size_t totalBytes = (size_t)totalBytes64;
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
	curLane = curType = curIdx = 0;
	for (size_t i = 0; i < count; ++i) {
		const Note& n = sorted[i];
		const uint32_t kind = n.kindLo;
		const uint32_t lane = kind & 0xFFu;
		const uint32_t type = kind >> 8;
		const uint32_t laneHits = incHitsBounded(curLane, lane, laneRange);
		storeMarkers(kLaneIncrementMarker, laneHits);
		curLane = lane;
		const uint32_t typeHits = incHitsBounded(curType, type, typeRange);
		storeMarkers(kTypeIncrementMarker, typeHits);
		curType = type;
		const uint32_t idxHits = incHitsBounded(curIdx, n.idx, indexRange);
		storeMarkers(kIndexIncrementMarker, idxHits);
		curIdx = n.idx;
		storeU64(dblBits(n.pos));
	}
	for (size_t i = 0; i < count; ++i) storeU64(dblBits(sorted[i].dur));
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

static void putFileHeader(uint8_t* p, uint32_t shardCount,
		uint64_t totalNotes, uint64_t dataOffset, uint64_t totalBytes) {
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
	std::memcpy(p + 24, &totalNotes, 8);
	std::memcpy(p + 32, &dataOffset, 8);
	std::memcpy(p + 40, &totalBytes, 8);
}

bool encodeFile(const std::vector<Note>& in, std::vector<uint8_t>& out) {
	out.clear();
	std::vector<Note>& notes = g_workNotes;
	notes.assign(in.begin(), in.end());
	for (Note& n : notes)
		if (!normalizeNote(n)) return false;
	sortByPos(notes);
	static thread_local std::vector<size_t> shardEnds;
	shardEnds.clear();
	if (!notes.empty()) {
		const size_t plannedShards = (notes.size() + kShardNoteBudget - 1) / kShardNoteBudget;
		const size_t perShard = (notes.size() + plannedShards - 1) / plannedShards;
		size_t i = 0;
		while (i < notes.size()) {
			size_t j = std::min(notes.size(), i + perShard);
			while (j < notes.size() && notes[j].pos == notes[j - 1].pos) ++j;
			shardEnds.push_back(j);
			i = j;
		}
	}
	const size_t shardCount = shardEnds.size();
	if (shardCount > 0xFFFFFFFFull) return false;
	const uint64_t dataOffset = (uint64_t)kHeaderBytes + (uint64_t)shardCount * kDirEntryBytes;
	out.resize((size_t)dataOffset);
	uint64_t totalNotes = 0;
	size_t begin = 0;
	for (size_t s = 0; s < shardCount; ++s) {
		const size_t end = shardEnds[s];
		const size_t payloadOffset = out.size();
		ShardStats st;
		if (!encodeShardSorted(notes.data() + begin, end - begin, out, payloadOffset, &st)) {
			out.clear();
			return false;
		}
		uint8_t* de = out.data() + kHeaderBytes + s * kDirEntryBytes;
		const int64_t sec = secondOf(st.firstPos);
		const uint64_t noteCount = st.noteCount;
		const uint64_t payloadOffset64 = (uint64_t)payloadOffset;
		const uint64_t payloadBytes = (uint64_t)out.size() - payloadOffset64;
		const double firstPos = st.firstPos;
		const double lastPos = st.lastPos;
		std::memcpy(de + 0, &sec, 8);
		std::memcpy(de + 8, &noteCount, 8);
		std::memcpy(de + 16, &payloadOffset64, 8);
		std::memcpy(de + 24, &payloadBytes, 8);
		std::memcpy(de + 32, &firstPos, 8);
		std::memcpy(de + 40, &lastPos, 8);
		totalNotes += st.noteCount;
		begin = end;
	}
	const uint64_t totalBytes = (uint64_t)out.size();
	putFileHeader(out.data(), (uint32_t)shardCount, totalNotes, dataOffset, totalBytes);
	return true;
}

}
