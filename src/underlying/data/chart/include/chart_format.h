#ifndef CHART_FORMAT_H
#define CHART_FORMAT_H

#include <cstdint>
#include <cstring>
#include <cmath>
#include <vector>
#include <algorithm>

namespace fvc8 {

static constexpr char kMagic[4] = { 'F', 'V', 'C', '8' };
static constexpr uint16_t kVersion = 10;
static constexpr size_t kShardNoteBudget = 4096;
// v10 widens the header totalNotes and directory noteCount to unsigned
// 128-bit counts (two 64-bit words: low word first, then high word).
// parseFile/dirEntryAt read the full 128-bit fields. A decoded in-memory
// note vector, shard element array and per-shard header count stay bounded
// to 32-bit sizes, so decodeFile rejects counts larger than it can materialize
// while still validating directory sums in 128-bit arithmetic.
static constexpr uint32_t kHeaderBytes = 56;
static constexpr uint32_t kDirEntryBytes = 56;
static constexpr uint32_t kShardHeaderBytes = 40;
static constexpr uint32_t kMarkerPadElems = 1u;
static constexpr uint32_t kMarkerSlotElems = 1u + kMarkerPadElems;
static constexpr uint32_t kFixedMarkerElems = 2u * kMarkerSlotElems;

// In-memory shards hold one second of notes. A spam jack never spans more
// than one of these cells in a file shard: the encoder splits it at the
// second boundary (and at every shard boundary).
static constexpr double kShardDurationSec = 1.0;

// Spam jack record in the position part. Only the position array is
// compressed; every expanded note still owns one entry in the duration part.
// Record layout (kSpamJackElems 64-bit elements):
//   [0] kSpamJackMarker  (jack header word)
//   [1] startIndex       (index of the first note inside the original jack)
//   [2] basePos          (exact float64 position of original jack note 0)
//   [3] stepDuration     (exact float64 time between two consecutive hits)
//   [4] multiplier       (number of notes expanded by this record)
// Note j of the record has position:
//   basePos + (double)(startIndex + j) * stepDuration
// The encoder only emits a record when every restored float64 position is
// bit-identical to the original note. Splitting keeps basePos/stepDuration
// and advances startIndex, so split pieces restore the same exact bits.
static constexpr uint64_t kSpamJackMarker = 0x7FF0000000000002ull;
static constexpr uint32_t kSpamJackElems = 5u;
static constexpr uint32_t kSpamJackMinNotes = 8u;
// Spam jacks are faster than the 0.05 ms note skip gap.
static constexpr double kSpamJackMaxStep = 0.00005;
static constexpr uint64_t kMaxExactIndex = 9007199254740992ull; // 2^53

static constexpr uint64_t kSignBit = 0x8000000000000000ull;
static constexpr uint64_t kNotePosMarker = 0x7FF0000000000001ull;
static constexpr uint64_t kNoteDurMarker = 0xFFF0000000000000ull;
static constexpr uint64_t kLaneIncrementMarker  = 0x7FF000007FF00000ull;
static constexpr uint64_t kTypeIncrementMarker  = 0x7FF0000000000000ull;
static constexpr uint64_t kIndexIncrementMarker = 0x000000007FF00000ull;
static constexpr uint32_t kPositionPart = 0;
static constexpr uint32_t kDurationPart = 1;

static constexpr uint32_t kMaxLane = 0xFFu;
static constexpr uint32_t kMaxType = 0xFFFFFFu;
static constexpr uint64_t kMaxShardElems = 16ull * 1024ull * 1024ull;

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

struct ShardStats {
	uint32_t noteCount = 0;
	uint32_t elemCount = 0;
	uint32_t incrementCount = 0;
	uint32_t laneRange = 1;
	uint32_t typeRange = 1;
	uint32_t indexRange = 1;
	uint32_t spamJackCount = 0;
	uint32_t spamJackNotes = 0;
	double firstPos = 0.0;
	double lastPos = 0.0;
};
static inline uint32_t noteElemCount(const ShardStats& st) {
	return (uint32_t)(2ull * st.noteCount
		+ (uint64_t)st.spamJackCount * (uint64_t)kSpamJackElems - st.spamJackNotes);
}
static inline uint64_t shardElemCount(uint64_t incrementCount, uint64_t noteCount,
		uint64_t spamJackNotes = 0, uint64_t spamJackRecords = 0) {
	return (uint64_t)kFixedMarkerElems
		+ incrementCount * (uint64_t)kMarkerSlotElems
		+ 2ull * noteCount
		+ spamJackRecords * (uint64_t)kSpamJackElems
		- spamJackNotes;
}
static inline uint32_t partElemCount(const ShardStats& st, uint32_t part) {
	if (part == kPositionPart) {
		return (uint32_t)((uint64_t)kMarkerSlotElems
			+ (uint64_t)st.incrementCount * (uint64_t)kMarkerSlotElems
			+ (uint64_t)st.noteCount - (uint64_t)st.spamJackNotes
			+ (uint64_t)st.spamJackCount * (uint64_t)kSpamJackElems);
	}
	return (uint32_t)((uint64_t)kMarkerSlotElems + (uint64_t)st.noteCount);
}
static inline uint32_t partStartElem(const ShardStats& st, uint32_t part) {
	return part == kPositionPart ? 0u : partElemCount(st, kPositionPart);
}
static inline const uint8_t* partData(const uint8_t* shard, const ShardStats& st, uint32_t part) {
	return shard + kShardHeaderBytes + (size_t)partStartElem(st, part) * 8u;
}
static inline double spamJackPos(double basePos, double stepDuration, uint64_t index) {
	const double offset = (double)index * stepDuration;
	return basePos + offset;
}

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
// Header and directory entry serialization is shared by encodeFile and the
// streaming 250M-note test harness so the v10 layout has one owner.
static inline void writeFileHeader(uint8_t* p, uint32_t shardCount,
		U128 totalNotes, uint64_t dataOffset, uint64_t totalBytes) {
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
	std::memcpy(p + 24, &totalNotes.lo, 8);
	std::memcpy(p + 32, &totalNotes.hi, 8);
	std::memcpy(p + 40, &dataOffset, 8);
	std::memcpy(p + 48, &totalBytes, 8);
}
static inline void writeDirEntry(uint8_t* p, int64_t sec, U128 noteCount,
		uint64_t payloadOffset, uint64_t payloadBytes, double firstPos, double lastPos) {
	std::memcpy(p + 0, &sec, 8);
	std::memcpy(p + 8, &noteCount.lo, 8);
	std::memcpy(p + 16, &noteCount.hi, 8);
	std::memcpy(p + 24, &payloadOffset, 8);
	std::memcpy(p + 32, &payloadBytes, 8);
	std::memcpy(p + 40, &firstPos, 8);
	std::memcpy(p + 48, &lastPos, 8);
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

static inline int64_t secondOf(double pos) {
	const double p = normPos(pos);
	if (p >= 9.0e15) return 9000000000000000LL;
	return (int64_t)p;
}

uint64_t markerCost(const std::vector<Note>& seq,
		uint32_t laneRange, uint32_t typeRange, uint32_t indexRange);

bool parseShardHeader(const uint8_t* data, size_t size, ShardStats& st);
bool parseFile(const uint8_t* data, size_t size, uint32_t& shardCount, U128& totalNotes);
bool dirEntryAt(const uint8_t* data, size_t size, uint32_t idx, DirEntry& out);

bool encodeShard(const Note* notes, size_t count, std::vector<uint8_t>& out,
		ShardStats* statsOut = nullptr);
bool encodeFile(const std::vector<Note>& in, std::vector<uint8_t>& out);
bool decodeShard(const uint8_t* data, size_t size, std::vector<Note>& out,
		ShardStats* statsOut = nullptr);
bool decodeFile(const uint8_t* data, size_t size, std::vector<Note>& out);

}

#endif
