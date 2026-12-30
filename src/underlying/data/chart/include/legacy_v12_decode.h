#ifndef FVC8_LEGACY_V12_DECODE_H
#define FVC8_LEGACY_V12_DECODE_H
#include <cstdint>
#include <cstring>
#include <cmath>
#include <vector>
#include <algorithm>
#include <cstddef>

namespace fvc8 {
namespace legacy12 {



// New structure-of-arrays chart layout (version 12).
//
// A note is identified by lane -> type -> index. The file stores a lane
// structure of arrays; each lane entry points (literal 64-bit file position)
// to its type array structure; each type entry points to its index array
// structure; each index entry points to its shard table. The leaf shards hold
// float64 positions in milliseconds, packed into one-second shards.
//
// Each shard payload is:
//   [0]  uint64 second                    (1-second shard number)
//   [8]  uint64 noteCount
//   [16] uint64 hasDurations              (8-byte boolean, 0 or 1)
//   [24] float64 positions[noteCount]     (milliseconds, sorted ascending)
//        if hasDurations:
//          float64 durations[ones]         (one per set bit, in note order)
//          uint8 bitArray[ceil(noteCount/8)] (directly at the end of shard;
//                                             bit i = 1 -> duration for note i)
// If hasDurations is 0, no bit-array and no duration values are stored.
static constexpr char kMagic[16] = {
	'F', 'V', 'C', '8', '-', 'S', 'O', 'A', '-', 'S', 'H', 'A', 'R', 'D', '1', '2'
};
static constexpr uint16_t kVersion = 12;
static constexpr uint32_t kHeaderBytes = 96;
static constexpr uint32_t kTableHeaderBytes = 8;
static constexpr uint32_t kLaneEntryBytes = 16;
static constexpr uint32_t kTypeEntryBytes = 16;
static constexpr uint32_t kIndexEntryBytes = 16;
static constexpr uint32_t kShardEntryBytes = 16;
static constexpr uint32_t kShardHeaderBytes = 24;
static constexpr uint32_t kSpamTrackStructBytes = 40;

// Header offsets (all little-endian; file positions are 64-bit).
static constexpr uint32_t kHeaderVersionOffset = 16;
static constexpr uint32_t kHeaderHeaderBytesOffset = 18;
static constexpr uint32_t kHeaderFlagsOffset = 20;
static constexpr uint32_t kHeaderTotalBytesOffset = 24;
static constexpr uint32_t kHeaderTotalNotesLoOffset = 32;
static constexpr uint32_t kHeaderTotalNotesHiOffset = 40;
static constexpr uint32_t kHeaderRegularNotesOffset = 48;
static constexpr uint32_t kHeaderShardCountOffset = 56;
static constexpr uint32_t kHeaderLaneRootOffset = 64;
static constexpr uint32_t kHeaderSpamOffset = 72;
static constexpr uint32_t kHeaderSpamCountOffset = 80;
static constexpr uint32_t kHeaderReservedOffset = 88;

// Notes closer than this gap are skipped by the note stream.
static constexpr double kNoteSkipGapSec = 0.00005;
// Auto-detected spam tracks must be strictly denser than the skip gap.
static constexpr double kSpamAutoDetectMaxStep = kNoteSkipGapSec;
static constexpr double kSpamTrackMaxStep = 0.25;
static constexpr uint32_t kSpamTrackMinNotes = 8u;
static constexpr uint32_t kSpamTrackMaxNotes32 = 0xFFFFFFFFu;

static constexpr uint32_t kMaxLane = 0xFFu;
static constexpr uint32_t kMaxType = 0xFFFFFFu;
static constexpr uint64_t kMaxExactIndex = 9007199254740992ull; // 2^53

struct Note {
	double pos = 0.0;
	double dur = 0.0;
	uint32_t idx = 0;
	uint32_t kindLo = 0;

	uint32_t lane() const { return kindLo & 0xFFu; }
	uint32_t type() const { return kindLo >> 8; }
	void setKind(uint32_t t, uint32_t l) { kindLo = ((t & kMaxType) << 8) | (l & kMaxLane); }
};
static_assert(sizeof(Note) == 24, "Note must stay 24 bytes");

struct SpamTrack {
	double basePos = 0.0;
	double step = 0.0;
	double dur = 0.0;
	uint64_t count = 0;
	uint32_t idx = 0;
	uint32_t kindLo = 0;

	uint32_t lane() const { return kindLo & 0xFFu; }
	uint32_t type() const { return kindLo >> 8; }
	void setKind(uint32_t t, uint32_t l) { kindLo = ((t & kMaxType) << 8) | (l & kMaxLane); }
};

// Unsigned 128-bit note count, split into two 64-bit words.
struct U128 {
	uint64_t lo = 0;
	uint64_t hi = 0;
	constexpr U128() = default;
	constexpr U128(uint64_t value) : lo(value), hi(0) {}
	constexpr U128(uint64_t lo_, uint64_t hi_) : lo(lo_), hi(hi_) {}
};
static inline constexpr bool operator==(const U128& a, const U128& b) {
	return a.lo == b.lo && a.hi == b.hi;
}
static inline constexpr bool operator!=(const U128& a, const U128& b) {
	return !(a == b);
}
static inline constexpr bool operator<(const U128& a, const U128& b) {
	return a.hi < b.hi || (a.hi == b.hi && a.lo < b.lo);
}
static inline constexpr bool operator<=(const U128& a, const U128& b) {
	return !(b < a);
}
static inline constexpr bool operator>(const U128& a, const U128& b) {
	return b < a;
}
static inline constexpr bool operator>=(const U128& a, const U128& b) {
	return !(a < b);
}
static inline constexpr U128 operator+(const U128& a, const U128& b) {
	const uint64_t lo = a.lo + b.lo;
	const uint64_t carry = lo < a.lo ? 1ull : 0ull;
	return U128(lo, a.hi + b.hi + carry);
}
static inline constexpr U128 operator-(const U128& a, const U128& b) {
	const uint64_t borrow = a.lo < b.lo ? 1ull : 0ull;
	return U128(a.lo - b.lo, a.hi - b.hi - borrow);
}
static inline U128& operator+=(U128& a, const U128& b) {
	a = a + b;
	return a;
}
static inline U128& operator-=(U128& a, const U128& b) {
	a = a - b;
	return a;
}

struct ShardStats {
	int64_t sec = 0;
	uint64_t noteCount = 0;
	uint64_t durationCount = 0;
	bool hasDurations = false;
	double firstPosMs = 0.0;
	double lastPosMs = 0.0;
};

struct DirEntry {
	int64_t sec = 0;
	U128 noteCount;
	uint64_t payloadOffset = 0;
	uint64_t payloadBytes = 0;
	double firstPosMs = 0.0;
	double lastPosMs = 0.0;
	uint32_t lane = 0;
	uint32_t type = 0;
	uint32_t index = 0;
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
uint32_t getU32(const uint8_t* p);
uint64_t getU64(const uint8_t* p);
double getF64(const uint8_t* p);
void putU32(std::vector<uint8_t>& o, uint32_t v);
void putU64(std::vector<uint8_t>& o, uint64_t v);
void putF64(std::vector<uint8_t>& o, double d);
void writeU32At(std::vector<uint8_t>& o, size_t at, uint32_t v);

static inline double normPos(double pos) {
	if (!(pos > 0.0)) return 0.0;
	if (!std::isfinite(pos)) return 0.0;
	return pos;
}
static inline double normDur(double dur) {
	if (!(dur > 0.0) || !std::isfinite(dur)) return 0.0;
	return dur;
}
static inline double spamTrackPos(double basePos, double step, uint64_t index) {
	const double offset = (double)index * step;
	return basePos + offset;
}
static inline double spamTrackLastPos(const SpamTrack& t) {
	return t.count ? spamTrackPos(t.basePos, t.step, t.count - 1) : t.basePos;
}
static inline uint64_t spamTrackKindWord(const SpamTrack& t) {
	return ((uint64_t)t.idx << 32) | (uint64_t)t.kindLo;
}
static inline void spamTrackSetKindWord(SpamTrack& t, uint64_t word) {
	t.idx = (uint32_t)(word >> 32);
	t.kindLo = (uint32_t)(word & 0xFFFFFFFFull);
}
static inline bool spamTrackSameTiming(const SpamTrack& a, const SpamTrack& b) {
	return a.count == b.count
		&& std::memcmp(&a.basePos, &b.basePos, 8) == 0
		&& std::memcmp(&a.step, &b.step, 8) == 0;
}
static inline bool spamTrackSameColumn(const SpamTrack& a, const SpamTrack& b) {
	return a.lane() == b.lane() && a.idx == b.idx;
}
// A regular note conflicts only when it sits strictly inside the track span
// on the track's own column. Other columns and exact endpoints are allowed.
static inline bool spamTrackInteriorSameColumn(const SpamTrack& t, double pos,
		uint32_t idx, uint32_t lane) {
	return pos > t.basePos && pos < spamTrackLastPos(t)
		&& t.idx == idx && t.lane() == lane;
}

// Validates a spam track descriptor without expanding its notes.
static inline bool spamTrackValid(const SpamTrack& t, bool forEncode = false) {
	if (!(t.basePos >= 0.0) || !std::isfinite(t.basePos) || std::signbit(t.basePos)) return false;
	if (!(t.step > 0.0) || !(t.step <= kSpamTrackMaxStep)) return false;
	if (!(t.dur >= 0.0) || !std::isfinite(t.dur) || std::signbit(t.dur)) return false;
	if (t.count < (forEncode ? (uint64_t)kSpamTrackMinNotes : 2ull)) return false;
	if (t.count > (uint64_t)kSpamTrackMaxNotes32) return false;
	if (t.idx == 0xFFFFFFFFu) return false;
	if ((t.kindLo >> 8) > kMaxType) return false;
	if ((t.kindLo & 0xFFu) > kMaxLane) return false;
	const double last = spamTrackPos(t.basePos, t.step, t.count - 1);
	if (!std::isfinite(last) || dblBits(last) >= 0x7FF0000000000000ull) return false;
	if (!(last > t.basePos)) return false;
	if (!(t.step > last * 0x1p-49)) return false;
	return true;
}

// Tracks are sorted by basePos. Overlapping tracks on different columns are
// allowed; overlapping or touching tracks on the same column conflict.
static inline bool spamTrackArrayOrderOk(const SpamTrack* tracks, size_t count,
		bool forEncode) {
	for (size_t i = 0; i < count; ++i) {
		if (!spamTrackValid(tracks[i], forEncode)) return false;
		if (i == 0) continue;
		const SpamTrack& t = tracks[i];
		if (t.basePos < tracks[i - 1].basePos) return false;
		for (size_t j = i; j-- > 0;) {
			if (!(t.basePos <= spamTrackLastPos(tracks[j]))) continue;
			if (spamTrackSameColumn(tracks[j], t)) return false;
		}
	}
	return true;
}

static inline uint64_t shardPayloadBytes(uint64_t noteCount, uint64_t durationCount,
		bool hasDurations) {
	if (!hasDurations) return (uint64_t)kShardHeaderBytes + noteCount * 8u;
	const uint64_t bitBytes = (noteCount + 7u) / 8u;
	return (uint64_t)kShardHeaderBytes + noteCount * 8u + durationCount * 8u + bitBytes;
}

bool parseShardHeader(const uint8_t* data, size_t size, ShardStats& st);
bool parseFile(const uint8_t* data, size_t size, uint32_t& shardCount, U128& totalNotes);
bool dirEntryAt(const uint8_t* data, size_t size, uint32_t idx, DirEntry& out);
// Reads and validates the compact spam-track descriptor section (if present).
bool parseFileSpamTracks(const uint8_t* data, size_t size, std::vector<SpamTrack>& out);

// Detects spam runs in the notes and writes one compact descriptor per run.
bool encodeFile(const std::vector<Note>& in, std::vector<uint8_t>& out);
// Writes regular notes through the lane/type/index shard hierarchy and explicit
// spam tracks as compact descriptors only.
bool encodeFileWithTracks(const std::vector<Note>& notes,
		const std::vector<SpamTrack>& tracks, std::vector<uint8_t>& out);

// Full note expansion of a file (spam tracks expand every note), time sorted.
bool decodeFile(const uint8_t* data, size_t size, std::vector<Note>& out);
// Compact file decode used by the core store and streaming reader.
bool decodeFileCompact(const uint8_t* data, size_t size, std::vector<Note>& notes,
		std::vector<SpamTrack>& tracks);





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

static bool parseShardPayload(const uint8_t* p, uint64_t bytes, ShardStats& st,
		double& firstMs, double& lastMs) {
	st = ShardStats();
	if (!p || bytes < kShardHeaderBytes) return false;
	const uint64_t sec = getU64(p + 0);
	if (sec > (uint64_t)kMaxExactIndex) return false;
	const uint64_t noteCount = getU64(p + 8);
	if (noteCount == 0 || noteCount > 0xFFFFFFFFull) return false;
	const uint64_t hasRaw = getU64(p + 16);
	if (hasRaw > 1ull) return false;
	const bool hasDur = hasRaw == 1ull;
	const uint64_t posBytes = noteCount * 8ull;
	if (bytes < (uint64_t)kShardHeaderBytes + posBytes) return false;
	const uint64_t dataEnd = (uint64_t)kShardHeaderBytes + posBytes;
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
		for (uint64_t i = 0; i < noteCount; ++i) {
			if ((bits[i >> 3] >> (i & 7u)) & 1u) ++ones;
		}
		for (uint64_t i = noteCount; i < bitBytes * 8ull; ++i) {
			if ((bits[i >> 3] >> (i & 7u)) & 1u) return false;
		}
		if (ones != durCount) return false;
		const uint8_t* durPtr = p + dataEnd;
		for (uint64_t i = 0; i < durCount; ++i) {
			const uint64_t db = getU64(durPtr + i * 8ull);
			if (db == 0ull || db >= 0x7FF0000000000000ull) return false;
		}
	}
	const uint8_t* posPtr = p + kShardHeaderBytes;
	double prev = 0.0;
	bool havePrev = false;
	double first = 0.0, last = 0.0;
	for (uint64_t i = 0; i < noteCount; ++i) {
		const uint64_t pb = getU64(posPtr + i * 8ull);
		if (pb >= 0x7FF0000000000000ull) return false;
		const double ms = bitsDbl(pb);
		if (!(ms >= 0.0) || !std::isfinite(ms)) return false;
		const double sd = std::floor(ms / 1000.0);
		if (!(sd >= 0.0) || !(sd <= (double)kMaxExactIndex)) return false;
		if ((uint64_t)sd != sec) return false;
		if (havePrev && ms < prev) return false;
		if (i == 0) first = ms;
		last = ms;
		prev = ms;
		havePrev = true;
	}
	st.sec = (int64_t)sec;
	st.noteCount = noteCount;
	st.durationCount = hasDur ? durCount : 0ull;
	st.hasDurations = hasDur;
	st.firstPosMs = first;
	st.lastPosMs = last;
	firstMs = first;
	lastMs = last;
	return true;
}

bool parseShardHeader(const uint8_t* data, size_t size, ShardStats& st) {
	double first = 0.0, last = 0.0;
	return parseShardPayload(data, (uint64_t)size, st, first, last);
}

struct ParsedShard {
	uint64_t offset = 0;
	uint64_t bytes = 0;
	uint32_t lane = 0;
	uint32_t type = 0;
	uint32_t index = 0;
	ShardStats st;
	double firstPosMs = 0.0;
	double lastPosMs = 0.0;
};

struct ParsedFile {
	U128 totalNotes;
	uint64_t regularNotes = 0;
	uint64_t laneRootOffset = 0;
	uint64_t spamOffset = 0;
	uint64_t spamCount = 0;
	std::vector<ParsedShard> shards;
	std::vector<SpamTrack> spam;
};

static bool parseFileInternal(const uint8_t* data, size_t size, ParsedFile& pf) {
	pf = ParsedFile();
	if (!data || size < kHeaderBytes) return false;
	if (std::memcmp(data, kMagic, 16) != 0) return false;
	uint16_t ver = 0, hb = 0;
	std::memcpy(&ver, data + kHeaderVersionOffset, 2);
	std::memcpy(&hb, data + kHeaderHeaderBytesOffset, 2);
	if (ver != kVersion || hb != (uint16_t)kHeaderBytes) return false;
	if (getU32(data + kHeaderFlagsOffset) != 0u) return false;
	const uint64_t totalBytes = getU64(data + kHeaderTotalBytesOffset);
	if (totalBytes != (uint64_t)size) return false;
	const U128 totalNotes(getU64(data + kHeaderTotalNotesLoOffset),
		getU64(data + kHeaderTotalNotesHiOffset));
	const uint64_t regularNotes = getU64(data + kHeaderRegularNotesOffset);
	const uint64_t headerShardCount = getU64(data + kHeaderShardCountOffset);
	const uint64_t laneRoot = getU64(data + kHeaderLaneRootOffset);
	const uint64_t spamOff = getU64(data + kHeaderSpamOffset);
	const uint64_t spamCount = getU64(data + kHeaderSpamCountOffset);
	if (getU64(data + kHeaderReservedOffset) != 0ull) return false;

	std::vector<std::pair<uint64_t, uint64_t>> ranges;
	ranges.reserve(32);
	ranges.push_back({ 0ull, (uint64_t)kHeaderBytes });
	auto addRange = [&](uint64_t off, uint64_t len) -> bool {
		if (off < (uint64_t)kHeaderBytes || off > (uint64_t)size) return false;
		if (len > (uint64_t)size - off) return false;
		ranges.push_back({ off, off + len });
		return true;
	};
	auto readTableCount = [&](uint64_t off, uint64_t& count, uint64_t& tableBytes,
			uint32_t entryBytes) -> bool {
		if (off < (uint64_t)kHeaderBytes || off > (uint64_t)size) return false;
		if ((uint64_t)size - off < (uint64_t)kTableHeaderBytes) return false;
		count = getU64(data + off);
		if (count == 0) return false;
		const uint64_t avail = (uint64_t)size - off - (uint64_t)kTableHeaderBytes;
		if (count > avail / (uint64_t)entryBytes) return false;
		tableBytes = (uint64_t)kTableHeaderBytes + count * (uint64_t)entryBytes;
		return addRange(off, tableBytes);
	};

	uint64_t regularTotal = 0;
	uint64_t regularShardCount = 0;
	if (regularNotes == 0) {
		if (laneRoot != 0 || headerShardCount != 0) return false;
	} else {
		if (laneRoot == 0) return false;
		uint64_t laneCount = 0, laneBytes = 0;
		if (!readTableCount(laneRoot, laneCount, laneBytes, kLaneEntryBytes)) return false;
		if (laneCount > (uint64_t)kMaxLane + 1ull) return false;
		uint32_t prevLane = 0;
		for (uint64_t li = 0; li < laneCount; ++li) {
			const size_t p = (size_t)laneRoot + kTableHeaderBytes + (size_t)li * kLaneEntryBytes;
			const uint32_t laneVal = getU32(data + p);
			if (getU32(data + p + 4) != 0u) return false;
			const uint64_t typeOff = getU64(data + p + 8);
			if (laneVal > kMaxLane) return false;
			if (li > 0 && laneVal <= prevLane) return false;
			prevLane = laneVal;
			uint64_t typeCount = 0, typeBytes = 0;
			if (!readTableCount(typeOff, typeCount, typeBytes, kTypeEntryBytes)) return false;
			if (typeCount > (uint64_t)kMaxType + 1ull) return false;
			uint32_t prevType = 0;
			for (uint64_t ti = 0; ti < typeCount; ++ti) {
				const size_t tp = (size_t)typeOff + kTableHeaderBytes + (size_t)ti * kTypeEntryBytes;
				const uint32_t typeVal = getU32(data + tp);
				if (getU32(data + tp + 4) != 0u) return false;
				const uint64_t indexOff = getU64(data + tp + 8);
				if (typeVal > kMaxType) return false;
				if (ti > 0 && typeVal <= prevType) return false;
				prevType = typeVal;
				uint64_t indexCount = 0, indexBytes = 0;
				if (!readTableCount(indexOff, indexCount, indexBytes, kIndexEntryBytes)) return false;
				uint32_t prevIdx = 0;
				for (uint64_t ii = 0; ii < indexCount; ++ii) {
					const size_t ip = (size_t)indexOff + kTableHeaderBytes + (size_t)ii * kIndexEntryBytes;
					const uint32_t idxVal = getU32(data + ip);
					const uint32_t shardCount = getU32(data + ip + 4);
					const uint64_t shardTableOff = getU64(data + ip + 8);
					if (idxVal == 0xFFFFFFFFu) return false;
					if (ii > 0 && idxVal <= prevIdx) return false;
					prevIdx = idxVal;
					if (shardCount == 0) return false;
					const uint64_t stBytes = (uint64_t)shardCount * (uint64_t)kShardEntryBytes;
					if (!addRange(shardTableOff, stBytes)) return false;
					for (uint32_t si = 0; si < shardCount; ++si) {
						const size_t sp = (size_t)shardTableOff + (size_t)si * kShardEntryBytes;
						const uint64_t shOff = getU64(data + sp);
						const uint64_t shBytes = getU64(data + sp + 8);
						if (shBytes < (uint64_t)kShardHeaderBytes) return false;
						if (!addRange(shOff, shBytes)) return false;
						ParsedShard ps;
						ps.offset = shOff;
						ps.bytes = shBytes;
						ps.lane = laneVal;
						ps.type = typeVal;
						ps.index = idxVal;
						if (!parseShardPayload(data + shOff, shBytes, ps.st, ps.firstPosMs, ps.lastPosMs))
							return false;
						if (ps.st.noteCount > regularNotes - regularTotal) return false;
						regularTotal += ps.st.noteCount;
						if (regularShardCount == 0xFFFFFFFFull) return false;
						++regularShardCount;
						pf.shards.push_back(ps);
					}
				}
			}
		}
		if (regularTotal != regularNotes) return false;
		if (regularShardCount != headerShardCount) return false;
	}

	U128 spamNotes;
	if (spamCount == 0) {
		if (spamOff != 0) return false;
	} else {
		if (spamOff < (uint64_t)kHeaderBytes || spamOff > (uint64_t)size) return false;
		const uint64_t avail = (uint64_t)size - spamOff;
		if (spamCount > avail / (uint64_t)kSpamTrackStructBytes) return false;
		const uint64_t spamBytes = spamCount * (uint64_t)kSpamTrackStructBytes;
		if (!addRange(spamOff, spamBytes)) return false;
		if (spamCount > (uint64_t)SIZE_MAX / sizeof(SpamTrack)) return false;
		pf.spam.reserve((size_t)spamCount);
		for (uint64_t i = 0; i < spamCount; ++i) {
			const uint8_t* p = data + (size_t)spamOff + (size_t)i * kSpamTrackStructBytes;
			SpamTrack t;
			t.basePos = bitsDbl(getU64(p + 0));
			t.step = bitsDbl(getU64(p + 8));
			t.dur = bitsDbl(getU64(p + 16));
			t.count = getU64(p + 24);
			spamTrackSetKindWord(t, getU64(p + 32));
			if (!spamTrackValid(t, false)) return false;
			spamNotes += U128(t.count);
			pf.spam.push_back(t);
		}
		if (!spamTrackArrayOrderOk(pf.spam.data(), pf.spam.size(), false)) return false;
	}
	if (U128(regularNotes) + spamNotes != totalNotes) return false;

	std::sort(ranges.begin(), ranges.end(), [](const std::pair<uint64_t, uint64_t>& a,
			const std::pair<uint64_t, uint64_t>& b) { return a.first < b.first; });
	uint64_t expect = 0;
	for (const auto& r : ranges) {
		if (r.first != expect) return false;
		expect = r.second;
	}
	if (expect != (uint64_t)size) return false;

	pf.totalNotes = totalNotes;
	pf.regularNotes = regularNotes;
	pf.laneRootOffset = laneRoot;
	pf.spamOffset = spamOff;
	pf.spamCount = spamCount;
	return true;
}

bool parseFile(const uint8_t* data, size_t size, uint32_t& shardCount, U128& totalNotes) {
	ParsedFile pf;
	if (!parseFileInternal(data, size, pf)) return false;
	if (pf.shards.size() > 0xFFFFFFFFull) return false;
	shardCount = (uint32_t)pf.shards.size();
	totalNotes = pf.totalNotes;
	return true;
}

bool dirEntryAt(const uint8_t* data, size_t size, uint32_t idx, DirEntry& out) {
	ParsedFile pf;
	if (!parseFileInternal(data, size, pf)) return false;
	if ((size_t)idx >= pf.shards.size()) return false;
	const ParsedShard& ps = pf.shards[(size_t)idx];
	out.sec = ps.st.sec;
	out.noteCount = U128(ps.st.noteCount);
	out.payloadOffset = ps.offset;
	out.payloadBytes = ps.bytes;
	out.firstPosMs = ps.firstPosMs;
	out.lastPosMs = ps.lastPosMs;
	out.lane = ps.lane;
	out.type = ps.type;
	out.index = ps.index;
	return true;
}

bool parseFileSpamTracks(const uint8_t* data, size_t size, std::vector<SpamTrack>& out) {
	ParsedFile pf;
	if (!parseFileInternal(data, size, pf)) return false;
	out = std::move(pf.spam);
	return true;
}

static bool hasSameColumnInterior(const std::vector<Note>& notes, const std::vector<SpamTrack>& tracks) {
	for (const SpamTrack& t : tracks) {
		for (const Note& n : notes) {
			if (spamTrackInteriorSameColumn(t, n.pos, n.idx, n.lane())) return true;
		}
	}
	return false;
}

static bool decodeShardNotes(const uint8_t* data, const ParsedShard& ps, std::vector<Note>& out) {
	const uint8_t* const p = data + ps.offset;
	const uint64_t bytes = ps.bytes;
	const uint64_t n = getU64(p + 8);
	if (n == 0 || n > 0xFFFFFFFFull) return false;
	const bool hasDur = getU64(p + 16) == 1ull;
	const uint64_t bitBytes = (n + 7ull) / 8ull;
	const uint8_t* const bits = hasDur ? p + bytes - bitBytes : nullptr;
	const uint8_t* const posPtr = p + kShardHeaderBytes;
	const uint8_t* const durPtr = posPtr + (size_t)n * 8u;
	const size_t base = out.size();
	if (n > (uint64_t)(SIZE_MAX - base) / sizeof(Note)) return false;
	out.resize(base + (size_t)n);
	uint64_t durAt = 0;
	uint32_t kindLo = ((ps.type & kMaxType) << 8) | (ps.lane & kMaxLane);
	for (uint64_t i = 0; i < n; ++i) {
		Note& note = out[base + (size_t)i];
		note.pos = getF64(posPtr + i * 8ull) / 1000.0;
		if (hasDur && ((bits[i >> 3] >> (i & 7u)) & 1u)) {
			note.dur = getF64(durPtr + durAt * 8ull);
			++durAt;
		} else {
			note.dur = 0.0;
		}
		note.idx = ps.index;
		note.kindLo = kindLo;
	}
	return durAt == ps.st.durationCount;
}

bool decodeFileCompact(const uint8_t* data, size_t size, std::vector<Note>& notes,
		std::vector<SpamTrack>& tracks) {
	notes.clear();
	tracks.clear();
	ParsedFile pf;
	if (!parseFileInternal(data, size, pf)) return false;
	if (pf.regularNotes > (uint64_t)(SIZE_MAX / sizeof(Note))) return false;
	notes.reserve((size_t)pf.regularNotes);
	// Reverse group order gives a deterministic compact order for equal
	// positions; callers sort by time, and stable sorting keeps this order.
	for (size_t s = pf.shards.size(); s-- > 0;) {
		if (!decodeShardNotes(data, pf.shards[s], notes)) {
			notes.clear();
			return false;
		}
	}
	if ((uint64_t)notes.size() != pf.regularNotes) {
		notes.clear();
		return false;
	}
	std::stable_sort(notes.begin(), notes.end(), [](const Note& a, const Note& b) { return a.pos < b.pos; });
	if (!pf.spam.empty() && hasSameColumnInterior(notes, pf.spam)) {
		notes.clear();
		return false;
	}
	tracks = std::move(pf.spam);
	return true;
}

bool decodeFile(const uint8_t* data, size_t size, std::vector<Note>& out) {
	out.clear();
	ParsedFile pf;
	if (!parseFileInternal(data, size, pf)) return false;
	const U128 total = pf.totalNotes;
	if (total.hi != 0 || total.lo > 0xFFFFFFFFull) return false;
	if (total.lo > (uint64_t)(SIZE_MAX / sizeof(Note))) return false;
	std::vector<Note> regular;
	if (pf.regularNotes > (uint64_t)(SIZE_MAX / sizeof(Note))) return false;
	regular.reserve((size_t)pf.regularNotes);
	for (size_t s = pf.shards.size(); s-- > 0;) {
		if (!decodeShardNotes(data, pf.shards[s], regular)) return false;
	}
	if ((uint64_t)regular.size() != pf.regularNotes) return false;
	if (!pf.spam.empty() && hasSameColumnInterior(regular, pf.spam)) return false;

	std::vector<Note> expanded;
	if (!pf.spam.empty()) {
		if (pf.spam.size() == 1u) {
			const SpamTrack& t = pf.spam[0];
			if (t.count > (uint64_t)(SIZE_MAX / sizeof(Note))) return false;
			expanded.reserve((size_t)t.count);
			for (uint64_t j = 0; j < t.count; ++j) {
				Note n;
				n.pos = spamTrackPos(t.basePos, t.step, j);
				n.dur = t.dur;
				n.idx = t.idx;
				n.kindLo = t.kindLo;
				expanded.push_back(n);
			}
		} else {
			std::vector<uint64_t> cur(pf.spam.size(), 0ull);
			for (;;) {
				size_t best = pf.spam.size();
				double bestPos = 0.0;
				for (size_t ti = 0; ti < pf.spam.size(); ++ti) {
					if (cur[ti] >= pf.spam[ti].count) continue;
					const double p = spamTrackPos(pf.spam[ti].basePos, pf.spam[ti].step, cur[ti]);
					if (best == pf.spam.size() || p < bestPos) { best = ti; bestPos = p; }
				}
				if (best == pf.spam.size()) break;
				const SpamTrack& t = pf.spam[best];
				if (expanded.size() >= total.lo) return false;
				Note n;
				n.pos = bestPos;
				n.dur = t.dur;
				n.idx = t.idx;
				n.kindLo = t.kindLo;
				expanded.push_back(n);
				++cur[best];
			}
		}
	}
	if ((uint64_t)regular.size() + (uint64_t)expanded.size() != total.lo) return false;
	out.reserve((size_t)total.lo);
	out.insert(out.end(), regular.begin(), regular.end());
	out.insert(out.end(), expanded.begin(), expanded.end());
	std::stable_sort(out.begin(), out.end(), [](const Note& a, const Note& b) { return a.pos < b.pos; });
	return true;
}



}
}

#endif
