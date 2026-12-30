#ifndef CHART_FORMAT_H
#define CHART_FORMAT_H

// Dummy API clone of formats/funkin-view-vibe/chart_format.h.
#include <cstdint>
#include <cstring>
#include <cmath>
#include <vector>
#include <algorithm>

namespace fvc8 {

// FVC8 v12 binary layout (little-endian):
//
//   File header (144 bytes)
//     [0]   16-byte magic "FVC8-SOA-500MS12"
//     [16]  uint16 version (12), uint16 header bytes (144), uint32 flags (0)
//     [24]  uint64 laneRange,  uint64 laneOffset   (absolute file position)
//     [40]  uint64 typeRange,  uint64 typeOffset   (absolute file position)
//     [56]  uint64 indexRange, uint64 indexOffset  (absolute file position)
//     [72]  uint64 positionsOffset (absolute file position)
//     [80]  uint64 regularNoteCount
//     [88]  U128 totalNotes (lo, hi)
//     [104] uint64 spamOffset, uint64 spamBytes, uint64 spamTrackCount
//     [128] uint64 totalBytes, uint64 dataOffset (144)
//
//   Structure-of-arrays data (four containers in fixed order):
//     positions, lane, type, index
//     Each container begins with:
//       uint64 shardCount, uint64 containerBytes, uint64 reserved0, uint64 reserved1
//     Then one 32-byte directory entry per 1-second mini shard:
//       int64 sec, uint64 payloadOffset, uint64 payloadBytes, uint64 valueCount
//     Then the shard payloads in directory order. Each payload has a 64-byte
//     shard header and then two 500 ms containers (half 0 and half 1):
//       double startSec (absolute), double spanSec (1.0),
//       uint64 noteCount, uint64 halfNoteCount[2], uint64 halfBytes[2],
//       uint64 reserved (0)
//     The positions plane is a stream of ordered float64 values:
//       sign bit 0: tap note position
//       sign bit 1: hold note position; the next float64 is the duration,
//                   then the next note position follows (sign bit 0 or 1)
//     The lane plane stores one uint8 per note; type and index planes store
//     one uint32 per note. Each plane has the same shard/half note counts.
//
//   Spam-track section (at spamOffset):
//     uint64 trackCount, uint64 reserved (0), then 40-byte track records:
//     basePos bits, step bits, dur bits, uint64 count, uint64 kindWord
//     (kindWord = (idx << 32) | kindLo).
//
// A mini shard covers [sec, sec + 1). Its two 500 ms containers cover
// [sec, sec + 0.5) and [sec + 0.5, sec + 1).
static constexpr char kMagic[16] = {
	'F', 'V', 'C', '8', '-', 'S', 'O', 'A', '-', '5', '0', '0', 'M', 'S', '1', '2'
};
static constexpr size_t kMagicBytes = 16;
static constexpr uint16_t kVersion = 12;
static constexpr uint32_t kHeaderBytes = 144;
static constexpr uint32_t kContainerHeaderBytes = 32;
static constexpr uint32_t kShardDirEntryBytes = 32;
static constexpr uint32_t kShardHeaderBytes = 64;
static constexpr uint32_t kSpamHeaderBytes = 16;
static constexpr uint32_t kSpamTrackBytes = 40;

// A mini shard has an absolute length of one second. Inside it, each SoA
// array is split into two 500 ms containers (shards).
static constexpr double kShardDurationSec = 1.0;
static constexpr double kContainerDurationSec = 0.5;
static constexpr uint32_t kContainersPerShard = 2;

// File header field offsets.
static constexpr uint32_t kOffMagic = 0;
static constexpr uint32_t kOffVersion = 16;
static constexpr uint32_t kOffHeaderBytes = 18;
static constexpr uint32_t kOffFlags = 20;
static constexpr uint32_t kOffLaneRange = 24;
static constexpr uint32_t kOffLaneOffset = 32;
static constexpr uint32_t kOffTypeRange = 40;
static constexpr uint32_t kOffTypeOffset = 48;
static constexpr uint32_t kOffIndexRange = 56;
static constexpr uint32_t kOffIndexOffset = 64;
static constexpr uint32_t kOffPositionsOffset = 72;
static constexpr uint32_t kOffRegularNoteCount = 80;
static constexpr uint32_t kOffTotalNotesLo = 88;
static constexpr uint32_t kOffTotalNotesHi = 96;
static constexpr uint32_t kOffSpamOffset = 104;
static constexpr uint32_t kOffSpamBytes = 112;
static constexpr uint32_t kOffSpamTrackCount = 120;
static constexpr uint32_t kOffTotalBytes = 128;
static constexpr uint32_t kOffDataOffset = 136;

// Container header field offsets.
static constexpr uint32_t kContainerOffShardCount = 0;
static constexpr uint32_t kContainerOffBytes = 8;
static constexpr uint32_t kContainerOffReserved0 = 16;
static constexpr uint32_t kContainerOffReserved1 = 24;

// Shard directory entry field offsets.
static constexpr uint32_t kShardDirOffSec = 0;
static constexpr uint32_t kShardDirOffPayloadOffset = 8;
static constexpr uint32_t kShardDirOffPayloadBytes = 16;
static constexpr uint32_t kShardDirOffValueCount = 24;

// Shard header field offsets.
static constexpr uint32_t kShardOffStartSec = 0;
static constexpr uint32_t kShardOffSpanSec = 8;
static constexpr uint32_t kShardOffNoteCount = 16;
static constexpr uint32_t kShardOffHalfCount0 = 24;
static constexpr uint32_t kShardOffHalfCount1 = 32;
static constexpr uint32_t kShardOffHalfBytes0 = 40;
static constexpr uint32_t kShardOffHalfBytes1 = 48;
static constexpr uint32_t kShardOffReserved = 56;

// Notes closer than this gap are skipped by the note stream.
static constexpr double kNoteSkipGapSec = 0.00005;
// Auto-detected spam tracks must be strictly denser than the skip gap.
static constexpr double kSpamAutoDetectMaxStep = kNoteSkipGapSec;

static constexpr uint64_t kSignBit = 0x8000000000000000ull;
static constexpr double kMaxShardStartSec = 9000000000000000.0;

static constexpr uint32_t kMaxLane = 0xFFu;
static constexpr uint32_t kMaxType = 0xFFFFFFu;
static constexpr uint64_t kMaxLaneRange = (uint64_t)kMaxLane + 1ull;
static constexpr uint64_t kMaxTypeRange = (uint64_t)kMaxType + 1ull;
static constexpr uint64_t kMaxIndexRange = 0xFFFFFFFFull;
static constexpr uint64_t kMaxExactIndex = 9007199254740992ull; // 2^53

// A spam track is a compact description of a whole array of notes. It is
// stored as one 40-byte record. Note j has position basePos + (double)j * step.
// The encoder only emits a track when every original position matches this
// formula bit-for-bit, so every position is preserved exactly.
static constexpr uint32_t kSpamTrackMinNotes = 8u;
// Explicit editor markers are allowed down to 2^2 notes/s (step 0.25 s).
static constexpr double kSpamTrackMaxStep = 0.25;
// Maximum notes carried by one spam track.
static constexpr uint32_t kSpamTrackMaxNotes32 = 0xFFFFFFFFu;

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

struct ShardStats {
	int64_t sec = 0;
	double startSec = 0.0;
	double spanSec = 0.0;
	uint64_t noteCount = 0;
	uint64_t holdCount = 0;
	uint64_t halfNoteCount[2] = { 0, 0 };
	uint64_t halfBytes[2] = { 0, 0 };
	double firstPos = 0.0;
	double lastPos = 0.0;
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

struct DirEntry {
	int64_t sec = 0;
	U128 noteCount;
	uint64_t payloadOffset = 0;
	uint64_t payloadBytes = 0;
	double firstPos = 0.0;
	double lastPos = 0.0;
};

struct FileHeaderInfo {
	uint16_t version = 0;
	uint16_t headerBytes = 0;
	uint32_t flags = 0;
	uint64_t laneRange = 0;
	uint64_t laneOffset = 0;
	uint64_t typeRange = 0;
	uint64_t typeOffset = 0;
	uint64_t indexRange = 0;
	uint64_t indexOffset = 0;
	uint64_t positionsOffset = 0;
	uint64_t regularNoteCount = 0;
	U128 totalNotes;
	uint64_t spamOffset = 0;
	uint64_t spamBytes = 0;
	uint64_t spamTrackCount = 0;
	uint64_t totalBytes = 0;
	uint64_t dataOffset = 0;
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
void writeU64At(std::vector<uint8_t>& o, size_t at, uint64_t v);

static inline double normPos(double pos) {
	if (!(pos > 0.0)) return 0.0;
	if (!std::isfinite(pos)) return 0.0;
	return pos;
}
static inline double normDur(double dur) {
	if (!(dur > 0.0) || !std::isfinite(dur)) return 0.0;
	return dur;
}

// Absolute 1-second mini shard index of a position.
static inline int64_t secondOf(double pos) {
	const double p = normPos(pos);
	if (p >= kMaxShardStartSec) return 9000000000000000LL;
	return (int64_t)p;
}

// 500 ms container index inside the mini shard: 0 for [sec, sec+0.5),
// 1 for [sec+0.5, sec+1).
static inline uint32_t containerOfPos(double pos) {
	const double p = normPos(pos);
	if (!(p < kMaxShardStartSec)) return 0u;
	const double twice = std::floor(p * 2.0);
	const double secD = std::floor(p);
	if (!(twice < 18000000000000000.0)) return 0u;
	const int64_t t = (int64_t)twice;
	const int64_t s = (int64_t)secD;
	return (t - 2 * s) >= 1 ? 1u : 0u;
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
		&& dblBits(a.basePos) == dblBits(b.basePos)
		&& dblBits(a.step) == dblBits(b.step);
}
static inline bool spamTrackSameColumn(const SpamTrack& a, const SpamTrack& b) {
	return a.lane() == b.lane() && a.idx == b.idx;
}

// Validates a spam track descriptor without expanding its notes. The step
// bound makes strict increase of every generated position provable in O(1):
// for count <= 2^32 and base >= 0, rounding error of base + i * step is below
// lastPos * 2^-52, so step > lastPos * 2^-49 guarantees every next position
// is strictly greater than the previous one.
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

// Sorted nondecreasing by basePos. Overlapping tracks on different columns
// are allowed; the same column (lane + index) still conflicts.
static inline bool spamTrackArrayOrderOk(const SpamTrack* tracks, size_t count, bool forEncode) {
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

bool parseFileHeader(const uint8_t* data, size_t size, FileHeaderInfo& out);
// Parses and validates one positions-plane shard payload.
bool parseShardHeader(const uint8_t* data, size_t size, ShardStats& st);
// Validates the whole file; shardCount is the number of 1-second mini shards.
bool parseFile(const uint8_t* data, size_t size, uint32_t& shardCount, U128& totalNotes);
bool dirEntryAt(const uint8_t* data, size_t size, uint32_t idx, DirEntry& out);

// Writes regular notes and explicit spam tracks; tracks stay compact records.
bool encodeFileWithTracks(const std::vector<Note>& notes,
		const std::vector<SpamTrack>& tracks, std::vector<uint8_t>& out);
// Detects spam runs in the notes and writes one track per run.
bool encodeFile(const std::vector<Note>& in, std::vector<uint8_t>& out);

// Full note expansion of a file (spam tracks expand every note).
bool decodeFile(const uint8_t* data, size_t size, std::vector<Note>& out);
// Compact file decode used by the core store and streaming reader.
bool decodeFileCompact(const uint8_t* data, size_t size, std::vector<Note>& notes,
		std::vector<SpamTrack>& tracks);

}

#endif
