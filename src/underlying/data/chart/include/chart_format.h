#ifndef CHART_FORMAT_H
#define CHART_FORMAT_H

// ============================================================================
// FVC7 — the uncompressed incremental structure-of-arrays chart format.
//
// There is NO compression in this format. Every shard payload is a flat array
// of little-endian 64-bit floating point elements ("varints"):
//
//   Varint IDs (64-bit floats, written as [high 32 bits][low 32 bits]):
//     lane  increment = [INF][INF] = 0x7FF00000_7FF00000
//     type  increment = [INF][0]   = 0x7FF00000_00000000  (+INF)
//     index increment = [0][INF]   = 0x00000000_7FF00000
//
//   The decoder keeps three temporary values — lane, type and index — that
//   start at zero at the beginning of every shard's note loop. Each time one
//   of the three varint IDs is hit, the corresponding value is incremented by
//   one; the increment wraps modulo that field's actual range in the shard
//   (range = max value + 1, counted from 0). So a field with range 1 never
//   changes, a lane with range 2 toggles on every hit, an index with range 4
//   cycles 0 -> 1 -> 2 -> 3 -> 0.
//
//   A position element ends a field run and emits one note:
//     - the position is a non-negative finite double (always positive, so its
//       sign bit is free);
//     - the sign bit of the position is 1 when a duration value follows, and
//       0 for a tap note (duration 0);
//     - when set, the next element is the positive duration double.
//
//   The stream is therefore an incremental structure of arrays: the logical
//   arrays are lane[], type[], index[], position[] and duration[], encoded as
//   the field increment hits followed by the position (and duration) value.
//
// Shard payload (little-endian):
//   0  uint32 elemCount
//   4  uint32 noteCount
//   8  uint32 laneRange   (maxLane + 1, >= 1)
//   12 uint32 typeRange   (maxType + 1, >= 1)
//   16 uint32 indexRange  (maxIndex + 1, >= 1)
//   20 uint32 reserved (0)
//   24 double firstPos
//   32 double lastPos
//   40 uint8  elements[elemCount * 8]   (40-byte header)
//
// File container (little-endian):
//   0  char[4] "FVC7"
//   4  uint16  version (1)
//   6  uint16  headerBytes (48)
//   8  uint32  flags (0)
//   12 uint32  shardCount
//   16 uint32  dirEntryBytes (48)
//   20 uint32  reserved (0)
//   24 uint64  totalNotes
//   32 uint64  dataOffset
//   40 uint64  totalBytes
//   48 directory entries (48 bytes each):
//        int64  sec
//        uint64 noteCount
//        uint64 payloadOffset
//        uint64 payloadBytes
//        double firstPos
//        double lastPos
// ============================================================================

#include <cstdint>
#include <cstring>
#include <cmath>
#include <vector>
#include <algorithm>

namespace fvc7 {

static constexpr char kMagic[4] = { 'F', 'V', 'C', '7' };
static constexpr uint16_t kVersion = 1;
static constexpr uint32_t kHeaderBytes = 48;
static constexpr uint32_t kDirEntryBytes = 48;
static constexpr uint32_t kShardHeaderBytes = 40;

// The free sign bit of a position element means "a duration element follows".
static constexpr uint64_t kPosSignBit = 0x8000000000000000ull;
// Varint IDs. The bracket notation is the high and low 32-bit halves.
static constexpr uint64_t kVarintLaneId  = 0x7FF000007FF00000ull; // [INF][INF]
static constexpr uint64_t kVarintTypeId  = 0x7FF0000000000000ull; // [INF][0]
static constexpr uint64_t kVarintIndexId = 0x000000007FF00000ull; // [0][INF]
static constexpr uint64_t kPosBitsMask = ~kPosSignBit;

static constexpr uint32_t kMaxLane = 0xFFu;
static constexpr uint32_t kMaxType = 0xFFFFFFu;
// Defensive per-shard bound: the unary increment stream would otherwise be
// enormous for an absurd field value (e.g. a 24-bit type of 0xFFFFFF).
static constexpr uint64_t kMaxShardElems = 16ull * 1024ull * 1024ull;

struct Note {
	double pos = 0.0;   // seconds, always >= 0 in the format
	double dur = 0.0;   // seconds, 0 = tap
	uint32_t idx = 0;
	uint32_t type = 0;
	uint32_t lane = 0;
};

struct ShardStats {
	uint32_t noteCount = 0;
	uint32_t elemCount = 0;
	uint32_t laneRange = 1;
	uint32_t typeRange = 1;
	uint32_t indexRange = 1;
	double firstPos = 0.0;
	double lastPos = 0.0;
};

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
	const uint32_t r = range;
	const uint32_t c = cur % r;
	const uint32_t t = target % r;
	return (t + r - c) % r;
}

static inline void pushId(std::vector<uint8_t>& out, uint64_t idBits, uint32_t hits) {
	for (uint32_t k = 0; k < hits; ++k) putF64(out, bitsDbl(idBits));
}

// Encodes one shard payload. `notes` may be in any order; positions are
// sanitized (negative/NaN -> 0) and sorted stably by position.
static inline bool encodeShard(const Note* notes, size_t count, std::vector<uint8_t>& out) {
	out.clear();
	std::vector<Note> sorted;
	sorted.reserve(count);
	uint32_t laneRange = 1, typeRange = 1, indexRange = 1;
	for (size_t i = 0; i < count; ++i) {
		Note n = notes[i];
		n.pos = normPos(n.pos);
		n.dur = normDur(n.dur);
		n.lane &= kMaxLane;
		n.type &= kMaxType;
		if (!std::isfinite(n.pos)) n.pos = 0.0;
		// The range is a 32-bit count from 0: index 0xFFFFFFFF cannot be
		// expressed as max+1 and is rejected instead of silently changed.
		if (n.idx == 0xFFFFFFFFu) return false;
		if (n.lane + 1u > laneRange) laneRange = n.lane + 1u;
		if (n.type + 1u > typeRange) typeRange = n.type + 1u;
		if (n.idx + 1u > indexRange) indexRange = n.idx + 1u;
		sorted.push_back(n);
	}
	std::stable_sort(sorted.begin(), sorted.end(), [](const Note& a, const Note& b) { return a.pos < b.pos; });
	// The format is incremental: fields advance by +1 per ID hit with a wrap
	// at the shard's actual range, so the range must cover exactly the values
	// present in the shard.
	uint32_t curLane = 0, curType = 0, curIdx = 0;
	uint64_t elemCount = 0;
	for (size_t i = 0; i < sorted.size(); ++i) {
		const Note& n = sorted[i];
		elemCount += incHits(curLane, n.lane, laneRange);
		elemCount += incHits(curType, n.type, typeRange);
		elemCount += incHits(curIdx, n.idx, indexRange);
		elemCount += 1u; // position
		if (n.dur > 0.0) elemCount += 1u; // duration
		curLane = laneRange > 1u ? n.lane % laneRange : 0u;
		curType = typeRange > 1u ? n.type % typeRange : 0u;
		curIdx = indexRange > 1u ? n.idx % indexRange : 0u;
		if (elemCount > kMaxShardElems) return false; // too big to encode safely
	}
	out.reserve(kShardHeaderBytes + (size_t)elemCount * 8u);
	putU32(out, (uint32_t)elemCount);
	putU32(out, (uint32_t)sorted.size());
	putU32(out, laneRange);
	putU32(out, typeRange);
	putU32(out, indexRange);
	putU32(out, 0u);
	putF64(out, sorted.empty() ? 0.0 : sorted.front().pos);
	putF64(out, sorted.empty() ? 0.0 : sorted.back().pos);
	curLane = curType = curIdx = 0;
	for (size_t i = 0; i < sorted.size(); ++i) {
		const Note& n = sorted[i];
		const uint32_t laneHits = incHits(curLane, n.lane, laneRange);
		pushId(out, kVarintLaneId, laneHits);
		if (laneRange > 1u) curLane = n.lane % laneRange;
		const uint32_t typeHits = incHits(curType, n.type, typeRange);
		pushId(out, kVarintTypeId, typeHits);
		if (typeRange > 1u) curType = n.type % typeRange;
		const uint32_t idxHits = incHits(curIdx, n.idx, indexRange);
		pushId(out, kVarintIndexId, idxHits);
		if (indexRange > 1u) curIdx = n.idx % indexRange;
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
	const uint32_t reserved = getU32(data + 20);
	st.firstPos = getF64(data + 24);
	st.lastPos = getF64(data + 32);
	if (reserved != 0u) return false;
	if (st.laneRange < 1u || st.laneRange > kMaxLane + 1u) return false;
	if (st.typeRange < 1u || st.typeRange > kMaxType + 1u) return false;
	if (st.indexRange < 1u) return false;
	if ((uint64_t)st.elemCount * 8u != (uint64_t)(size - kShardHeaderBytes)) return false;
	if (st.noteCount > st.elemCount) return false;
	return true;
}

// Decodes one shard payload. The decoder's temporary lane/type/index values
// start at zero and increment on every varint ID hit, wrapping at the shard's
// range. A position element emits one note.
static inline bool decodeShard(const uint8_t* data, size_t size, std::vector<Note>& out,
		ShardStats* statsOut = nullptr) {
	out.clear();
	ShardStats st;
	if (!parseShardHeader(data, size, st)) return false;
	const uint8_t* elems = data + kShardHeaderBytes;
	const uint32_t n = st.elemCount;
	uint32_t curLane = 0, curType = 0, curIdx = 0;
	out.reserve(st.noteCount);
	uint32_t i = 0;
	double prevPos = 0.0;
	bool havePos = false;
	while (i < n) {
		const uint64_t bits = getU64(elems + (size_t)i * 8u);
		if (bits == kVarintLaneId) {
			curLane = (curLane + 1u >= st.laneRange) ? 0u : curLane + 1u;
			++i;
			continue;
		}
		if (bits == kVarintTypeId) {
			curType = (curType + 1u >= st.typeRange) ? 0u : curType + 1u;
			++i;
			continue;
		}
		if (bits == kVarintIndexId) {
			curIdx = (curIdx + 1u >= st.indexRange) ? 0u : curIdx + 1u;
			++i;
			continue;
		}
		const bool hasDur = (bits & kPosSignBit) != 0ull;
		const double pos = bitsDbl(bits & kPosBitsMask);
		if (!std::isfinite(pos) || pos < 0.0) return false;
		if (havePos && pos < prevPos) return false;
		prevPos = pos;
		havePos = true;
		++i;
		double dur = 0.0;
		if (hasDur) {
			if (i >= n) return false;
			dur = getF64(elems + (size_t)i * 8u);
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
	if (!out.empty()) {
		if (st.firstPos != out.front().pos || st.lastPos != out.back().pos) return false;
	}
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

// Builds a whole FVC7 file from notes: one shard per whole second, notes
// sorted by position. Empty input yields a valid empty chart.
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
	size_t i = 0;
	while (i < notes.size()) {
		const int64_t sec = secondOf(notes[i].pos);
		size_t j = i + 1;
		while (j < notes.size() && secondOf(notes[j].pos) == sec) ++j;
		BuiltShard bs;
		if (!encodeShard(notes.data() + i, j - i, bs.payload)) return false;
		ShardStats st;
		if (!parseShardHeader(bs.payload.data(), bs.payload.size(), st)) return false;
		bs.e.sec = sec;
		bs.e.noteCount = st.noteCount;
		bs.e.payloadBytes = bs.payload.size();
		bs.e.firstPos = st.firstPos;
		bs.e.lastPos = st.lastPos;
		shards.push_back(std::move(bs));
		i = j;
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
	if (version != kVersion || headerBytes != kHeaderBytes || flags != 0u) return false;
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
		if (!tmp.empty() && (tmp.front().pos != e.firstPos || tmp.back().pos != e.lastPos)) return false;
		if (!tmp.empty() && secondOf(tmp.front().pos) != e.sec) return false;
		out.insert(out.end(), tmp.begin(), tmp.end());
	}
	if (out.size() != totalNotes) return false;
	return true;
}

} // namespace fvc7

#endif // CHART_FORMAT_H
