#include "include/chart_format.h"

#include <cstddef>
#include <utility>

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

static inline uint16_t getU16(const uint8_t* p) {
	uint16_t v = 0;
	std::memcpy(&v, p, 2);
	return v;
}

static inline uint32_t readLeafId(const uint8_t* p, uint32_t bytes) {
	if (bytes == 1u) return (uint32_t)p[0];
	if (bytes == 2u) return (uint32_t)p[0] | ((uint32_t)p[1] << 8);
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

struct ParsedLeaf {
	uint32_t lane = 0;
	uint32_t type = 0;
	uint32_t idx = 0;
};

struct ParsedShard {
	uint64_t offset = 0;
	uint64_t bytes = 0;
	int64_t sec = 0;
	uint64_t noteCount = 0;
	uint64_t durationCount = 0;
	bool hasDurations = false;
	uint32_t leafBytes = 0;
};

struct ParsedFile {
	uint64_t noteCount = 0;
	std::vector<ParsedLeaf> leaves;
	std::vector<ParsedShard> shards;
};

static bool parseTable(const uint8_t* data, size_t size, uint64_t off,
		uint64_t entryBytes, uint64_t& count) {
	if (off < (uint64_t)kHeaderBytes || off > (uint64_t)size) return false;
	if ((uint64_t)size - off < (uint64_t)kTableHeaderBytes) return false;
	count = getU64(data + off);
	if (count == 0) return false;
	const uint64_t avail = (uint64_t)size - off - (uint64_t)kTableHeaderBytes;
	if (count > avail / entryBytes) return false;
	return true;
}

static bool parseShard(const uint8_t* data, size_t size, const ParsedFile& pf,
		const uint8_t* entry, ParsedShard& ps) {
	const uint64_t off = getU64(entry);
	const uint64_t bytes = getU64(entry + 8);
	if (off < (uint64_t)kHeaderBytes || off > (uint64_t)size) return false;
	if (bytes < (uint64_t)kShardHeaderBytes || bytes > (uint64_t)size - off) return false;
	const uint8_t* const p = data + off;
	const uint64_t secRaw = getU64(p + 0);
	if (secRaw > kMaxExactIndex) return false;
	const uint64_t noteCount = getU64(p + 8);
	if (noteCount == 0 || noteCount > 0xFFFFFFFFull) return false;
	const uint64_t hasRaw = getU64(p + 16);
	if (hasRaw > 1ull) return false;
	const bool hasDur = hasRaw == 1ull;
	const uint64_t leafRaw = getU64(p + 24);
	if (leafRaw != 1ull && leafRaw != 2ull && leafRaw != 4ull) return false;
	const uint32_t leafBytes = (uint32_t)leafRaw;
	if (leafBytes != leafIdBytesForCount((uint64_t)pf.leaves.size())) return false;
	const uint64_t leafRegion = noteCount * (uint64_t)leafBytes;
	if (leafRegion > (uint64_t)SIZE_MAX || leafRegion > bytes - (uint64_t)kShardHeaderBytes) return false;
	const uint64_t posStart = (uint64_t)kShardHeaderBytes + leafRegion;
	const uint64_t posBytes = noteCount * 8ull;
	if (posBytes > bytes - posStart) return false;
	const uint64_t dataEnd = posStart + posBytes;
	uint64_t durCount = 0;
	const uint8_t* bits = nullptr;
	if (!hasDur) {
		if (bytes != dataEnd) return false;
	} else {
		const uint64_t bitBytes = (noteCount + 7ull) / 8ull;
		if (bytes < dataEnd + bitBytes) return false;
		const uint64_t durBytes = bytes - dataEnd - bitBytes;
		if ((durBytes % 8ull) != 0ull) return false;
		durCount = durBytes / 8ull;
		if (durCount == 0 || durCount > noteCount) return false;
		bits = p + bytes - bitBytes;
		uint64_t ones = 0;
		for (uint64_t i = 0; i < noteCount; ++i)
			if ((bits[i >> 3] >> (i & 7u)) & 1u) ++ones;
		for (uint64_t i = noteCount; i < bitBytes * 8ull; ++i)
			if ((bits[i >> 3] >> (i & 7u)) & 1u) return false;
		if (ones != durCount) return false;
		const uint8_t* durPtr = p + dataEnd;
		for (uint64_t i = 0; i < durCount; ++i) {
			const uint64_t db = getU64(durPtr + i * 8ull);
			if (db == 0ull || db >= 0x7FF0000000000000ull) return false;
		}
	}
	const uint8_t* const leafPtr = p + kShardHeaderBytes;
	for (uint64_t i = 0; i < noteCount; ++i) {
		const uint32_t leafId = readLeafId(leafPtr + i * leafBytes, leafBytes);
		if ((uint64_t)leafId >= (uint64_t)pf.leaves.size()) return false;
	}
	const uint8_t* const posPtr = p + posStart;
	double prev = 0.0;
	bool havePrev = false;
	for (uint64_t i = 0; i < noteCount; ++i) {
		const uint64_t pb = getU64(posPtr + i * 8ull);
		if (pb >= 0x7FF0000000000000ull) return false;
		const double ms = bitsDbl(pb);
		if (!(ms >= 0.0) || !std::isfinite(ms)) return false;
		const double sd = std::floor(ms / 1000.0);
		if (!(sd >= 0.0) || !(sd <= (double)kMaxExactIndex)) return false;
		if ((uint64_t)sd != secRaw) return false;
		if (havePrev && ms < prev) return false;
		prev = ms;
		havePrev = true;
	}
	ps.offset = off;
	ps.bytes = bytes;
	ps.sec = (int64_t)secRaw;
	ps.noteCount = noteCount;
	ps.durationCount = durCount;
	ps.hasDurations = hasDur;
	ps.leafBytes = leafBytes;
	return true;
}

static bool parseFileInternal(const uint8_t* data, size_t size, ParsedFile& pf) {
	pf = ParsedFile();
	if (!data || size < (size_t)kHeaderBytes) return false;
	if (std::memcmp(data, kMagic, 16) != 0) return false;
	if (getU16(data + kHeaderVersionOffset) != kVersion) return false;
	if (getU16(data + kHeaderHeaderBytesOffset) != (uint16_t)kHeaderBytes) return false;
	if (getU32(data + kHeaderFlagsOffset) != 0u) return false;
	if (getU64(data + kHeaderTotalBytesOffset) != (uint64_t)size) return false;
	const uint64_t totalLo = getU64(data + kHeaderTotalNotesLoOffset);
	const uint64_t totalHi = getU64(data + kHeaderTotalNotesHiOffset);
	const uint64_t regularNotes = getU64(data + kHeaderRegularNotesOffset);
	const uint64_t shardCount = getU64(data + kHeaderShardCountOffset);
	const uint64_t laneRoot = getU64(data + kHeaderLaneRootOffset);
	const uint64_t spamOff = getU64(data + kHeaderSpamOffset);
	const uint64_t spamCount = getU64(data + kHeaderSpamCountOffset);
	const uint64_t shardTableOff = getU64(data + kHeaderShardTableOffset);
	if (totalHi != 0ull || totalLo != regularNotes) return false;
	if (spamOff != 0ull || spamCount != 0ull) return false;
	if (regularNotes == 0ull) {
		if (shardCount != 0ull || laneRoot != 0ull || shardTableOff != 0ull) return false;
		if (size != (size_t)kHeaderBytes) return false;
		return true;
	}
	if (shardCount == 0ull || shardCount > 0xFFFFFFFFull) return false;
	if (laneRoot == 0ull || shardTableOff == 0ull) return false;

	std::vector<std::pair<uint64_t, uint64_t>> ranges;
	ranges.reserve(64);
	ranges.push_back({ 0ull, (uint64_t)kHeaderBytes });
	auto addRange = [&](uint64_t off, uint64_t len) -> bool {
		if (off < (uint64_t)kHeaderBytes || off > (uint64_t)size) return false;
		if (len > (uint64_t)size - off) return false;
		ranges.push_back({ off, off + len });
		return true;
	};

	uint64_t laneCount = 0;
	if (!parseTable(data, size, laneRoot, kLaneEntryBytes, laneCount)) return false;
	if (!addRange(laneRoot, (uint64_t)kTableHeaderBytes + laneCount * (uint64_t)kLaneEntryBytes)) return false;
	if (laneCount > (uint64_t)kMaxLane + 1ull) return false;
	uint32_t prevLane = 0;
	uint64_t expectedLeaf = 0;
	for (uint64_t li = 0; li < laneCount; ++li) {
		const size_t at = (size_t)laneRoot + kTableHeaderBytes + (size_t)li * kLaneEntryBytes;
		const uint32_t lane = getU32(data + at);
		if (getU32(data + at + 4) != 0u) return false;
		const uint64_t typeOff = getU64(data + at + 8);
		if (lane > kMaxLane) return false;
		if (li > 0 && lane <= prevLane) return false;
		prevLane = lane;
		uint64_t typeCount = 0;
		if (!parseTable(data, size, typeOff, kTypeEntryBytes, typeCount)) return false;
		if (!addRange(typeOff, (uint64_t)kTableHeaderBytes + typeCount * (uint64_t)kTypeEntryBytes)) return false;
		if (typeCount > (uint64_t)kMaxType + 1ull) return false;
		uint32_t prevType = 0;
		for (uint64_t ti = 0; ti < typeCount; ++ti) {
			const size_t tat = (size_t)typeOff + kTableHeaderBytes + (size_t)ti * kTypeEntryBytes;
			const uint32_t type = getU32(data + tat);
			if (getU32(data + tat + 4) != 0u) return false;
			const uint64_t indexOff = getU64(data + tat + 8);
			if (type > kMaxType) return false;
			if (ti > 0 && type <= prevType) return false;
			prevType = type;
			uint64_t indexCount = 0;
			if (!parseTable(data, size, indexOff, kIndexEntryBytes, indexCount)) return false;
			if (!addRange(indexOff, (uint64_t)kTableHeaderBytes + indexCount * (uint64_t)kIndexEntryBytes)) return false;
			uint32_t prevIdx = 0;
			for (uint64_t ii = 0; ii < indexCount; ++ii) {
				const size_t iat = (size_t)indexOff + kTableHeaderBytes + (size_t)ii * kIndexEntryBytes;
				const uint32_t idx = getU32(data + iat);
				const uint32_t leafId = getU32(data + iat + 4);
				if (getU64(data + iat + 8) != 0ull) return false;
				if (idx == 0xFFFFFFFFu) return false;
				if (ii > 0 && idx <= prevIdx) return false;
				prevIdx = idx;
				if ((uint64_t)leafId != expectedLeaf) return false;
				if (expectedLeaf > 0xFFFFFFFFull) return false;
				ParsedLeaf leaf;
				leaf.lane = lane;
				leaf.type = type;
				leaf.idx = idx;
				pf.leaves.push_back(leaf);
				++expectedLeaf;
			}
		}
	}
	if (pf.leaves.empty()) return false;
	if (shardCount > 0xFFFFFFFFull) return false;
	if (shardTableOff < (uint64_t)kHeaderBytes || shardTableOff > (uint64_t)size) return false;
	const uint64_t tableBytes = shardCount * (uint64_t)kShardEntryBytes;
	if (tableBytes / kShardEntryBytes != shardCount) return false;
	if (tableBytes > (uint64_t)size - shardTableOff) return false;
	if (!addRange(shardTableOff, tableBytes)) return false;
	uint64_t sum = 0;
	int64_t prevSec = 0;
	bool havePrev = false;
	for (uint64_t si = 0; si < shardCount; ++si) {
		const size_t at = (size_t)shardTableOff + (size_t)si * kShardEntryBytes;
		ParsedShard ps;
		if (!parseShard(data, size, pf, data + at, ps)) return false;
		if (!addRange(ps.offset, ps.bytes)) return false;
		if (havePrev && ps.sec <= prevSec) return false;
		prevSec = ps.sec;
		havePrev = true;
		if (ps.noteCount > regularNotes - sum) return false;
		sum += ps.noteCount;
		pf.shards.push_back(ps);
	}
	if (sum != regularNotes) return false;
	std::sort(ranges.begin(), ranges.end());
	uint64_t expect = 0;
	for (const auto& r : ranges) {
		if (r.first != expect) return false;
		expect = r.second;
	}
	if (expect != (uint64_t)size) return false;
	pf.noteCount = regularNotes;
	return true;
}

bool decodeFile(const uint8_t* data, size_t size, std::vector<Note>& out) {
	out.clear();
	ParsedFile pf;
	if (!parseFileInternal(data, size, pf)) return false;
	if (pf.noteCount > (uint64_t)(SIZE_MAX / sizeof(Note))) return false;
	out.reserve((size_t)pf.noteCount);
	for (const ParsedShard& ps : pf.shards) {
		const uint8_t* const p = data + ps.offset;
		const uint64_t n = ps.noteCount;
		const uint32_t leafBytes = ps.leafBytes;
		const uint8_t* const leafPtr = p + kShardHeaderBytes;
		const uint8_t* const posPtr = leafPtr + (size_t)n * leafBytes;
		const uint8_t* const durPtr = posPtr + (size_t)n * 8u;
		const uint64_t bitBytes = (n + 7ull) / 8ull;
		const uint8_t* const bits = ps.hasDurations ? p + ps.bytes - bitBytes : nullptr;
		uint64_t durAt = 0;
		for (uint64_t i = 0; i < n; ++i) {
			const uint32_t leafId = readLeafId(leafPtr + i * leafBytes, leafBytes);
			const ParsedLeaf& leaf = pf.leaves[leafId];
			Note note;
			note.pos = getF64(posPtr + i * 8ull) / 1000.0;
			if (ps.hasDurations && ((bits[i >> 3] >> (i & 7u)) & 1u)) {
				note.dur = getF64(durPtr + durAt * 8ull);
				++durAt;
			} else {
				note.dur = 0.0;
			}
			note.idx = leaf.idx;
			note.kindLo = ((leaf.type & kMaxType) << 8) | (leaf.lane & kMaxLane);
			out.push_back(note);
		}
	}
	return (uint64_t)out.size() == pf.noteCount;
}

bool parseFile(const uint8_t* data, size_t size, uint32_t& shardCount, uint64_t& noteCount) {
	ParsedFile pf;
	if (!parseFileInternal(data, size, pf)) return false;
	if (pf.shards.size() > 0xFFFFFFFFull) return false;
	shardCount = (uint32_t)pf.shards.size();
	noteCount = pf.noteCount;
	return true;
}

}
