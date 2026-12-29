#include "include/chart_format.h"

namespace fvc8 {

uint32_t getU32(const uint8_t* p) {
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8u) | ((uint32_t)p[2] << 16u) | ((uint32_t)p[3] << 24u);
}
uint64_t getU64(const uint8_t* p) {
	uint64_t v = 0;
	for (int i = 0; i < 8; ++i) v |= (uint64_t)p[i] << (8u * (unsigned)i);
	return v;
}
double getF64(const uint8_t* p) { return bitsDbl(getU64(p)); }

static inline bool markerSlotOk(const uint8_t* elems, uint32_t at, uint64_t markerBits) {
	if (getU64(elems + (size_t)at * 8u) != markerBits) return false;
	for (uint32_t k = 1u; k < kMarkerSlotElems; ++k)
		if (getU64(elems + (size_t)(at + k) * 8u) != 0ull) return false;
	return true;
}

bool parseShardHeader(const uint8_t* data, size_t size, ShardStats& st) {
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
	const uint64_t expectedElems = shardElemCount(st.incrementCount, st.noteCount);
	if ((uint64_t)st.elemCount != expectedElems) return false;
	if (st.noteCount == 0) {
		if (st.elemCount != 2u * kMarkerSlotElems || st.incrementCount != 0u) return false;
		if (st.firstPos != 0.0 || st.lastPos != 0.0) return false;
	}
	return true;
}

bool parseFile(const uint8_t* data, size_t size, uint32_t& shardCount, uint64_t& totalNotes) {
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
	if (version != kVersion || headerBytes != kHeaderBytes || flags != 0u) return false;
	if (dirEntryBytes != kDirEntryBytes || reserved != 0u) return false;
	if (dataOffset != (uint64_t)kHeaderBytes + (uint64_t)shardCount * kDirEntryBytes) return false;
	if (totalBytes != (uint64_t)size) return false;
	return true;
}

bool dirEntryAt(const uint8_t* data, size_t size, uint32_t idx, DirEntry& out) {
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

bool decodeShard(const uint8_t* data, size_t size, std::vector<Note>& out,
		ShardStats* statsOut) {
	out.clear();
	ShardStats st;
	if (!parseShardHeader(data, size, st)) return false;
	const uint8_t* elems = data + kShardHeaderBytes;
	const uint32_t n = st.elemCount;
	const uint32_t durStart = partStartElem(st, kDurationPart);
	if (n < 2u * kMarkerSlotElems || durStart < kMarkerSlotElems || durStart >= n) return false;
	if ((uint64_t)durStart + (uint64_t)kMarkerSlotElems + (uint64_t)st.noteCount != (uint64_t)n) return false;
	if (!markerSlotOk(elems, 0u, kNotePosMarker)) return false;
	if (!markerSlotOk(elems, durStart, kNoteDurMarker)) return false;
	uint32_t curLane = 0, curType = 0, curIdx = 0;
	uint32_t seenMarkers = 0;
	out.reserve(st.noteCount);
	uint32_t i = kMarkerSlotElems;
	bool havePos = false;
	double minPos = 0.0, maxPos = 0.0;
	while (i < durStart) {
		const uint64_t bits = getU64(elems + (size_t)i * 8u);
		if (bits == kLaneIncrementMarker || bits == kTypeIncrementMarker || bits == kIndexIncrementMarker) {
			if ((uint64_t)i + (uint64_t)kMarkerSlotElems > (uint64_t)durStart) return false;
			if (!markerSlotOk(elems, i, bits)) return false;
			if (bits == kLaneIncrementMarker)
				curLane = (curLane + 1u >= st.laneRange) ? 0u : curLane + 1u;
			else if (bits == kTypeIncrementMarker)
				curType = (curType + 1u >= st.typeRange) ? 0u : curType + 1u;
			else
				curIdx = (curIdx + 1u >= st.indexRange) ? 0u : curIdx + 1u;
			++seenMarkers;
			i += kMarkerSlotElems;
			continue;
		}
		if ((bits & kSignBit) != 0ull) return false;
		const double pos = bitsDbl(bits);
		if (!std::isfinite(pos)) return false;
		if (!havePos) {
			havePos = true;
			minPos = maxPos = pos;
		} else {
			if (pos < minPos) minPos = pos;
			if (pos > maxPos) maxPos = pos;
		}
		if (out.size() >= st.noteCount) return false;
		Note note;
		note.pos = pos;
		note.idx = curIdx;
		note.type = curType;
		note.lane = curLane;
		out.push_back(note);
		++i;
	}
	if (out.size() != st.noteCount) return false;
	if (seenMarkers != st.incrementCount) return false;
	for (uint32_t k = 0; k < st.noteCount; ++k) {
		const uint64_t dbits = getU64(elems + (size_t)(durStart + kMarkerSlotElems + k) * 8u);
		if ((dbits & kSignBit) != 0ull) return false;
		const double dur = bitsDbl(dbits);
		if (!std::isfinite(dur)) return false;
		out[(size_t)k].dur = dur;
	}
	if (havePos && (st.firstPos != minPos || st.lastPos != maxPos)) return false;
	if (statsOut) *statsOut = st;
	return true;
}

bool decodeFile(const uint8_t* data, size_t size, std::vector<Note>& out) {
	out.clear();
	uint32_t shardCount = 0;
	uint64_t totalNotes = 0;
	if (!parseFile(data, size, shardCount, totalNotes)) return false;
	if (totalNotes > 0xFFFFFFFFull) return false;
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

}
