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

bool parseShardHeader(const uint8_t* data, size_t size, ShardStats& st) {
	st = ShardStats();
	if (!data || size < kShardPrefixBytes) return false;
	st.noteCount = getU32(data + 0);
	const uint32_t reserved = getU32(data + 4);
	if (reserved != 0u) return false;
	st.firstPos = getF64(data + 8);
	st.lastPos = getF64(data + 16);
	if (getU64(data + kShardHeaderBytes) != kShardMarker) return false;
	if (shardPayloadBytes((uint64_t)st.noteCount) != (uint64_t)size) return false;
	if (dblBits(st.firstPos) >= kInfBits || dblBits(st.lastPos) >= kInfBits) return false;
	if (st.noteCount == 0) {
		if (dblBits(st.firstPos) != 0ull || dblBits(st.lastPos) != 0ull) return false;
	} else if (st.firstPos > st.lastPos) {
		return false;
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
	if (e.payloadBytes < kShardPrefixBytes) return false;
	if (e.noteCount > (e.payloadBytes - kShardPrefixBytes) / kNoteBytes) return false;
	if (e.payloadBytes != shardPayloadBytes(e.noteCount)) return false;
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
	const uint32_t n = st.noteCount;
	if (n == 0) return true;
	const uint8_t* const p = data + kShardPrefixBytes;
	std::memcpy(dst, p, (size_t)n * kNoteBytes);
	const uint64_t firstBits = dblBits(st.firstPos);
	const uint64_t lastBits = dblBits(st.lastPos);
	uint64_t prev = dblBits(dst[0].pos);
	if (prev != firstBits) return false;
	for (uint32_t k = 0; k < n; ++k) {
		const Note& note = dst[k];
		const uint64_t pb = dblBits(note.pos);
		const uint64_t db = dblBits(note.dur);
		if (pb >= kInfBits || db >= kInfBits) return false;
		if (k && pb < prev) return false;
		prev = pb;
	}
	return prev == lastBits;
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
		if (e.noteCount > totalNotes || dirNotes > totalNotes - e.noteCount) return false;
		dirNotes += e.noteCount;
		const uint64_t fb = dblBits(e.firstPos);
		const uint64_t lb = dblBits(e.lastPos);
		if (fb >= kInfBits || lb >= kInfBits) return false;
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
	const uint64_t reserveCap = std::min<uint64_t>(totalNotes, (uint64_t)size / kNoteBytes);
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
			if (dblBits(e.firstPos) != 0ull || dblBits(e.lastPos) != 0ull) {
				out.clear();
				return false;
			}
		} else {
			if (dblBits(st.firstPos) != dblBits(e.firstPos) || dblBits(st.lastPos) != dblBits(e.lastPos)) {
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
