#ifndef CHART_FORMAT_H
#define CHART_FORMAT_H

#include <cstdint>
#include <cstring>
#include <cmath>
#include <vector>
#include <algorithm>

namespace fvc8 {

// Structure-of-arrays chart layout (version 13).
//
// The chart has ONE shard per occupied second of chart time. The lane -> type
// -> index hierarchy is kept as a global dictionary: a lane entry points
// (literal 64-bit file position) to its type array, each type entry points to
// its index array, and each index entry stores a leaf id. A chart-wide shard
// table holds one entry per occupied second, sorted by second. Inside each
// shard, every note stores its leaf id (which resolves lane/type/index through
// the hierarchy), then float64 positions in milliseconds, then optional
// duration values, with the duration bit-array directly at the end of shard.
//
// File layout:
//   [0] header (96 bytes)
//   lane table -> type tables -> index tables (global hierarchy dictionary)
//   shard table: shardCount entries of {u64 shardOffset, u64 shardBytes}
//   shard payloads (one per occupied second, sorted by second)
//   optional compact spam track descriptors (40 bytes each)
//
// Each shard payload is:
//   [0]  uint64 second                    (one-second section number)
//   [8]  uint64 noteCount
//   [16] uint64 hasDurations              (8-byte boolean, 0 or 1)
//   [24] uint64 leafIdBytes               (1, 2 or 4)
//   [32] leafIds[noteCount]               (little-endian leaf id per note)
//        float64 positions[noteCount]     (milliseconds, sorted stable by time;
//                                          equal timestamps keep input order)
//        if hasDurations:
//          float64 durations[ones]         (one per set bit, in note order)
//          uint8 bitArray[ceil(noteCount/8)] (directly at the end of shard;
//                                             bit i = 1 -> duration for note i)
// If hasDurations is 0, no bit-array and no duration values are stored.
static constexpr char kMagic[16] = {
	'F', 'V', 'C', '8', '-', 'S', 'O', 'A', '-', 'S', 'H', 'A', 'R', 'D', '1', '3'
};
static constexpr uint16_t kVersion = 13;
static constexpr uint32_t kHeaderBytes = 96;
static constexpr uint32_t kTableHeaderBytes = 8;
static constexpr uint32_t kLaneEntryBytes = 16;
static constexpr uint32_t kTypeEntryBytes = 16;
static constexpr uint32_t kIndexEntryBytes = 16;
static constexpr uint32_t kShardEntryBytes = 16;
static constexpr uint32_t kShardHeaderBytes = 32;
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
static constexpr uint32_t kHeaderShardTableOffset = 88;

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
	uint32_t leafIdBytes = 1;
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

static inline uint32_t leafIdBytesForCount(uint64_t leafCount) {
	if (leafCount <= 256ull) return 1u;
	if (leafCount <= 65536ull) return 2u;
	return 4u;
}

static inline uint64_t shardPayloadBytes(uint64_t noteCount, uint64_t durationCount,
		bool hasDurations, uint32_t leafIdBytes) {
	uint64_t total = (uint64_t)kShardHeaderBytes
		+ noteCount * (uint64_t)leafIdBytes + noteCount * 8u;
	if (hasDurations) {
		const uint64_t bitBytes = (noteCount + 7u) / 8u;
		total += durationCount * 8u + bitBytes;
	}
	return total;
}

bool parseShardHeader(const uint8_t* data, size_t size, ShardStats& st);
bool parseFile(const uint8_t* data, size_t size, uint32_t& shardCount, U128& totalNotes);
bool dirEntryAt(const uint8_t* data, size_t size, uint32_t idx, DirEntry& out);
// Reads and validates the compact spam-track descriptor section (if present).
bool parseFileSpamTracks(const uint8_t* data, size_t size, std::vector<SpamTrack>& out);

// Detects spam runs in the notes and writes one compact descriptor per run.
bool encodeFile(const std::vector<Note>& in, std::vector<uint8_t>& out);
// Writes regular notes through the global one-second shard table (with leaf
// references into the lane/type/index hierarchy) and explicit spam tracks as
// compact descriptors only.
bool encodeFileWithTracks(const std::vector<Note>& notes,
		const std::vector<SpamTrack>& tracks, std::vector<uint8_t>& out);

// Full note expansion of a file (spam tracks expand every note), time sorted.
bool decodeFile(const uint8_t* data, size_t size, std::vector<Note>& out);
// Compact file decode used by the core store and streaming reader.
bool decodeFileCompact(const uint8_t* data, size_t size, std::vector<Note>& notes,
		std::vector<SpamTrack>& tracks);

}

#endif
