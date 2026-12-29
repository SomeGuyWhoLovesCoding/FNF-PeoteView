#include "include/chart_format.h"

namespace fvc8 {

uint32_t getU32(const uint8_t* p) {
	uint32_t v = 0;
	std::memcpy(&v, p, 4);
	return v;
}
uint64_t getU64(const uint8_t* p) {
	uint64_t v = 0;
	std::memcpy(&v, p, 8);
	return v;
}
double getF64(const uint8_t* p) {
	double d = 0.0;
	std::memcpy(&d, p, 8);
	return d;
}

static inline bool markerSlotOk(const uint8_t* elems, uint32_t at, uint64_t markerBits) {
	const uint8_t* p = elems + (size_t)at * 8u;
	if (getU64(p) != markerBits) return false;
	for (uint32_t k = 1u; k < kMarkerSlotElems; ++k)
		if (getU64(p + (size_t)k * 8u) != 0ull) return false;
	return true;
}

bool parseShardHeader(const uint8_t* data, size_t size, ShardStats& st) {
	st = ShardStats();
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
	if (st.elemCount < kFixedMarkerElems) return false;
	if (st.noteCount == 0) {
		if (st.elemCount != kFixedMarkerElems || st.incrementCount != 0u) return false;
		if (st.firstPos != 0.0 || st.lastPos != 0.0) return false;
	}
	const uint32_t durStart = partStartElem(st, kDurationPart);
	if (durStart < kMarkerSlotElems) return false;
	if ((uint64_t)durStart + (uint64_t)kMarkerSlotElems + (uint64_t)st.noteCount != (uint64_t)st.elemCount) return false;
	const uint8_t* elems = data + kShardHeaderBytes;
	if (!markerSlotOk(elems, 0u, kNotePosMarker)) return false;
	if (!markerSlotOk(elems, durStart, kNoteDurMarker)) return false;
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
	if (dataOffset > (uint64_t)size) return false;
	if (totalBytes != (uint64_t)size) return false;
	return true;
}

static inline void readDirEntryAt(const uint8_t* data, uint32_t idx, DirEntry& out) {
	const uint8_t* p = data + kHeaderBytes + (size_t)idx * kDirEntryBytes;
	out.sec = (int64_t)getU64(p + 0);
	out.noteCount = getU64(p + 8);
	out.payloadOffset = getU64(p + 16);
	out.payloadBytes = getU64(p + 24);
	out.firstPos = getF64(p + 32);
	out.lastPos = getF64(p + 40);
}

static inline bool dirEntryInBounds(const DirEntry& e, size_t size) {
	if (e.payloadOffset > (uint64_t)size) return false;
	if (e.payloadBytes > (uint64_t)size - e.payloadOffset) return false;
	if (e.payloadBytes < kShardHeaderBytes) return false;
	return true;
}

bool dirEntryAt(const uint8_t* data, size_t size, uint32_t idx, DirEntry& out) {
	uint32_t shardCount = 0;
	uint64_t totalNotes = 0;
	if (!parseFile(data, size, shardCount, totalNotes)) return false;
	if (idx >= shardCount) return false;
	readDirEntryAt(data, idx, out);
	return dirEntryInBounds(out, size);
}

static bool decodeShardBody(const uint8_t* data, const ShardStats& st, Note* dst) {
	const uint8_t* elems = data + kShardHeaderBytes;
	const uint32_t n = st.elemCount;
	const uint32_t durStart = partStartElem(st, kDurationPart);
	if (n < kFixedMarkerElems || durStart < kMarkerSlotElems || durStart >= n) return false;
	if ((uint64_t)durStart + (uint64_t)kMarkerSlotElems + (uint64_t)st.noteCount != (uint64_t)n) return false;
	const uint8_t* durData = elems + (size_t)(durStart + kMarkerSlotElems) * 8u;
	uint32_t curLane = 0, curType = 0, curIdx = 0;
	uint32_t seenMarkers = 0;
	uint32_t k = 0;
	const uint8_t* p = elems + (size_t)kMarkerSlotElems * 8u;
	const uint8_t* end = elems + (size_t)durStart * 8u;
	bool havePos = false;
	double minPos = 0.0, maxPos = 0.0;
	while (p < end) {
		uint64_t bits = 0;
		std::memcpy(&bits, p, 8);
		if (bits == kLaneIncrementMarker || bits == kTypeIncrementMarker || bits == kIndexIncrementMarker) {
			if (p + (size_t)kMarkerSlotElems * 8u > end) return false;
			uint64_t pad = 0;
			std::memcpy(&pad, p + 8, 8);
			if (pad != 0ull) return false;
			if (bits == kLaneIncrementMarker)
				curLane = (curLane + 1u >= st.laneRange) ? 0u : curLane + 1u;
			else if (bits == kTypeIncrementMarker)
				curType = (curType + 1u >= st.typeRange) ? 0u : curType + 1u;
			else
				curIdx = (curIdx + 1u >= st.indexRange) ? 0u : curIdx + 1u;
			++seenMarkers;
			p += (size_t)kMarkerSlotElems * 8u;
			continue;
		}
		if (bits >= 0x7FF0000000000000ull) return false;
		if (k >= st.noteCount) return false;
		uint64_t dbits = 0;
		std::memcpy(&dbits, durData + (size_t)k * 8u, 8);
		if (dbits >= 0x7FF0000000000000ull) return false;
		double pos = 0.0, dur = 0.0;
		std::memcpy(&pos, &bits, 8);
		std::memcpy(&dur, &dbits, 8);
		if (!havePos) {
			havePos = true;
			minPos = maxPos = pos;
		} else {
			if (pos < minPos) minPos = pos;
			if (pos > maxPos) maxPos = pos;
		}
		Note& note = dst[k];
		note.pos = pos;
		note.dur = dur;
		note.idx = curIdx;
		note.kindLo = (curType << 8) | curLane;
		++k;
		p += 8;
	}
	if (k != st.noteCount) return false;
	if (seenMarkers != st.incrementCount) return false;
	if (havePos && (st.firstPos != minPos || st.lastPos != maxPos)) return false;
	return true;
}

bool decodeShard(const uint8_t* data, size_t size, std::vector<Note>& out,
		ShardStats* statsOut) {
	out.clear();
	ShardStats st;
	if (!parseShardHeader(data, size, st)) return false;
	out.resize(st.noteCount);
	if (!decodeShardBody(data, st, out.data())) {
		out.clear();
		return false;
	}
	if (statsOut) *statsOut = st;
	return true;
}

bool decodeFile(const uint8_t* data, size_t size, std::vector<Note>& out) {
	out.clear();
	uint32_t shardCount = 0;
	uint64_t totalNotes = 0;
	if (!parseFile(data, size, shardCount, totalNotes)) return false;
	if (totalNotes > 0xFFFFFFFFull) return false;
	std::vector<DirEntry> dir(shardCount);
	uint64_t dirNotes = 0;
	uint64_t expectedOffset = (uint64_t)kHeaderBytes + (uint64_t)shardCount * kDirEntryBytes;
	uint64_t prevLastBits = 0;
	bool havePrev = false;
	for (uint32_t s = 0; s < shardCount; ++s) {
		DirEntry& e = dir[s];
		readDirEntryAt(data, s, e);
		if (!dirEntryInBounds(e, size)) return false;
		if (e.payloadOffset != expectedOffset) return false;
		expectedOffset += e.payloadBytes;
		if (e.noteCount > e.payloadBytes / 8u) return false;
		if (e.noteCount > totalNotes || dirNotes > totalNotes - e.noteCount) return false;
		dirNotes += e.noteCount;
		const uint64_t fb = dblBits(e.firstPos);
		const uint64_t lb = dblBits(e.lastPos);
		if (fb >= 0x7FF0000000000000ull || lb >= 0x7FF0000000000000ull) return false;
		if (e.noteCount == 0) {
			if (fb != 0ull || lb != 0ull || e.sec != 0) return false;
		} else {
			if (e.firstPos > e.lastPos) return false;
			if (havePrev && fb < prevLastBits) return false;
			havePrev = true;
			prevLastBits = lb;
		}
	}
	if (expectedOffset != (uint64_t)size) return false;
	if (dirNotes != totalNotes) return false;
	const uint64_t reserveCap = std::min<uint64_t>(totalNotes, (uint64_t)size / 8u);
	out.reserve((size_t)reserveCap);
	for (uint32_t s = 0; s < shardCount; ++s) {
		const DirEntry& e = dir[s];
		const uint8_t* payload = data + e.payloadOffset;
		ShardStats st;
		if (!parseShardHeader(payload, (size_t)e.payloadBytes, st)) {
			out.clear();
			return false;
		}
		if (st.noteCount != e.noteCount) {
			out.clear();
			return false;
		}
		if (st.noteCount == 0) {
			if (e.firstPos != 0.0 || e.lastPos != 0.0) {
				out.clear();
				return false;
			}
		} else {
			if (st.firstPos != e.firstPos || st.lastPos != e.lastPos) {
				out.clear();
				return false;
			}
			if (secondOf(st.firstPos) != e.sec) {
				out.clear();
				return false;
			}
		}
		const size_t base = out.size();
		out.resize(base + st.noteCount);
		if (!decodeShardBody(payload, st, out.data() + base)) {
			out.clear();
			return false;
		}
	}
	if (out.size() != totalNotes) {
		out.clear();
		return false;
	}
	return true;
}

}
