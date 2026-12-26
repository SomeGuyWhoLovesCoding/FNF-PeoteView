#ifndef CHART_FORMAT_H
#define CHART_FORMAT_H

// ============================================================================
// FVC8 — the uncompressed 64-bit-float chart format.
//
// There is NO compression in this format. A chart file is a container of
// per-second shards; every shard payload is ONE flat, literally interleaved
// array of little-endian 64-bit float elements. Each element is either a
// varint ID or part of a note element:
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
//        already the next note's position (or a varint ID). A note element
//        without a duration is ONE float64 = 64 bits = 8 bytes; a note
//        element with a duration is TWO float64s = 128 bits = 16 bytes.
//        BUDGET: the note element is 8.000 bytes (16.000 bytes with a
//        duration). The varint IDs before each note are separate 8-byte
//        elements, so a whole shard is larger than 8 bytes per note.
//
//   2. THE VARINT STUFF (the shard's incremental structure-of-arrays field
//      ids). It sits in the same stream, inline before the note element it
//      belongs to, so the note element itself stays exactly the two float64s
//      above. The whole shard looks literally like this:
//
//          [INF][INF] [INF][0] [0][INF] [position] [position] [position]
//          [position] [duration] [0][INF] [position] [position] [0][INF]
//          [position] [duration] [position] [INF][INF] [INF][0] [0][INF]
//          [position] [position] [0][INF] ...
//
//      (Each ID is one 64-bit float written [high 32 bits][low 32 bits]:
//       lane increment = [INF][INF] = 0x7FF00000_7FF00000;
//       type increment = [INF][0]   = 0x7FF00000_00000000 (+INF);
//       index increment = [0][INF]  = 0x00000000_7FF00000.)
//
//      Every note loop resets its temporary lane, type and index to 0 (once
//      per shard). Each time one of the three varint IDs is hit, the
//      corresponding temporary value is incremented by one, wrapping modulo
//      that field's actual range in the shard (range = maximum value + 1,
//      counted from 0). So a field with range 1 never changes, a lane with
//      range 2 toggles on every hit, and an index with range 4 counts
//      0 -> 1 -> 2 -> 3 -> 0. The ID hits before a note element set that
//      note's lane/type/index.
//
// Shard payload (little-endian):
//   0  uint32 elemCount      (float64 elements after this 40-byte header)
//   4  uint32 noteCount      (number of note elements)
//   8  uint32 laneRange      (maxLane + 1, >= 1)
//   12 uint32 typeRange      (maxType + 1, >= 1)
//   16 uint32 indexRange     (maxIndex + 1, >= 1)
//   20 uint32 varintCount    (varint ID elements inside the stream)
//   24 double firstPos
//   32 double lastPos
//   40 uint8  elements[elemCount * 8]
//        Flat interleaved stream, in ascending position order, one group per
//        note:
//          [varint IDs: lane hits][varint IDs: type hits][varint IDs: index hits]
//          [note element: [float64 position (sign bit = duration follows)]
//                         [float64 duration if sign bit is 1]]
//        elemCount - varintCount float64s belong to note elements; every
//        other element is a varint ID.
//
// File container (little-endian):
//   0  char[4] "FVC8"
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

namespace fvc8 {

static constexpr char kMagic[4] = { 'F', 'V', 'C', '8' };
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
	double dur = 0.0;   // seconds, 0 = no duration
	uint32_t idx = 0;
	uint32_t type = 0;
	uint32_t lane = 0;
};

struct ShardStats {
	uint32_t noteCount = 0;
	uint32_t elemCount = 0;
	uint32_t varintCount = 0;
	uint32_t laneRange = 1;
	uint32_t typeRange = 1;
	uint32_t indexRange = 1;
	double firstPos = 0.0;
	double lastPos = 0.0;
};
static inline uint32_t noteElemCount(const ShardStats& st) {
	return st.elemCount - st.varintCount;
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
		// A position whose 64-bit pattern equals the index varint ID would be
		// read back as a varint, not as a position: reject it.
		if ((dblBits(n.pos) & kPosBitsMask) == kVarintIndexId) return false;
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
	// The format is incremental: fields advance by +1 per ID hit with a wrap
	// at the shard's actual range, so the range must cover exactly the values
	// present in the shard.
	uint32_t curLane = 0, curType = 0, curIdx = 0;
	uint64_t elemCount = 0, varintCount = 0;
	for (size_t i = 0; i < sorted.size(); ++i) {
		const Note& n = sorted[i];
		const uint64_t hits = (uint64_t)incHits(curLane, n.lane, laneRange)
			+ (uint64_t)incHits(curType, n.type, typeRange)
			+ (uint64_t)incHits(curIdx, n.idx, indexRange);
		varintCount += hits;
		elemCount += hits;
		elemCount += 1u; // position float64 (note element)
		if (n.dur > 0.0) elemCount += 1u; // duration float64 (note element)
		curLane = laneRange > 1u ? n.lane % laneRange : 0u;
		curType = typeRange > 1u ? n.type % typeRange : 0u;
		curIdx = indexRange > 1u ? n.idx % indexRange : 0u;
		if (elemCount > kMaxShardElems) return false; // too big to encode safely
	}
	if (varintCount > 0xFFFFFFFFull || elemCount > 0xFFFFFFFFull) return false;
	out.reserve(kShardHeaderBytes + (size_t)elemCount * 8u);
	putU32(out, (uint32_t)elemCount);
	putU32(out, (uint32_t)sorted.size());
	putU32(out, laneRange);
	putU32(out, typeRange);
	putU32(out, indexRange);
	putU32(out, (uint32_t)varintCount);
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
	st.varintCount = getU32(data + 20);
	st.firstPos = getF64(data + 24);
	st.lastPos = getF64(data + 32);
	if (st.laneRange < 1u || st.laneRange > kMaxLane + 1u) return false;
	if (st.typeRange < 1u || st.typeRange > kMaxType + 1u) return false;
	if (st.indexRange < 1u) return false;
	if ((uint64_t)st.elemCount * 8u != (uint64_t)(size - kShardHeaderBytes)) return false;
	if (st.varintCount > st.elemCount) return false;
	if (st.noteCount > st.elemCount) return false;
	return true;
}

// Decodes one shard payload. The decoder's temporary lane/type/index values
// start at zero and increment on every varint ID hit, wrapping at the shard's
// range. A position element emits one note ([float64][float64][duration]).
static inline bool decodeShard(const uint8_t* data, size_t size, std::vector<Note>& out,
		ShardStats* statsOut = nullptr) {
	out.clear();
	ShardStats st;
	if (!parseShardHeader(data, size, st)) return false;
	const uint8_t* elems = data + kShardHeaderBytes;
	const uint32_t n = st.elemCount;
	uint32_t curLane = 0, curType = 0, curIdx = 0;
	uint32_t seenVarints = 0;
	out.reserve(st.noteCount);
	uint32_t i = 0;
	double prevPos = 0.0;
	bool havePos = false;
	while (i < n) {
		const uint64_t bits = getU64(elems + (size_t)i * 8u);
		if (bits == kVarintLaneId) {
			curLane = (curLane + 1u >= st.laneRange) ? 0u : curLane + 1u;
			++seenVarints;
			++i;
			continue;
		}
		if (bits == kVarintTypeId) {
			curType = (curType + 1u >= st.typeRange) ? 0u : curType + 1u;
			++seenVarints;
			++i;
			continue;
		}
		if (bits == kVarintIndexId) {
			curIdx = (curIdx + 1u >= st.indexRange) ? 0u : curIdx + 1u;
			++seenVarints;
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
	if (seenVarints != st.varintCount) return false;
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

// Builds a whole FVC8 file from notes: one shard per whole second, notes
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

} // namespace fvc8

#endif // CHART_FORMAT_H
