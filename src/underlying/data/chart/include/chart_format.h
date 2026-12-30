#ifndef CHART_FORMAT_H
#define CHART_FORMAT_H

#include <cstdint>
#include <cstring>
#include <cmath>
#include <vector>
#include <algorithm>

namespace fvc8 {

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
static constexpr uint32_t kWideSpamTrackStructBytes = 48;
static constexpr uint32_t kFlagWideSpamCount = 0x80000000u;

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

static constexpr double kNoteSkipGapSec = 0.00005;
static constexpr double kSpamAutoDetectMaxStep = kNoteSkipGapSec;
static constexpr double kSpamTrackMaxStep = 0.25;
static constexpr uint32_t kSpamTrackMinNotes = 8u;
static constexpr uint32_t kSpamTrackMaxNotes32 = 0xFFFFFFFFu;

static constexpr uint32_t kMaxLane = 0xFFu;
static constexpr uint32_t kMaxType = 0xFFFFFFu;
static constexpr uint64_t kMaxExactIndex = 9007199254740992ull;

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
	uint64_t countHi = 0;
	uint32_t idx = 0;
	uint32_t kindLo = 0;

	uint32_t lane() const { return kindLo & 0xFFu; }
	uint32_t type() const { return kindLo >> 8; }
	void setKind(uint32_t t, uint32_t l) { kindLo = ((t & kMaxType) << 8) | (l & kMaxLane); }
};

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
static inline bool u128AddChecked(const U128& a, const U128& b, U128& out) {
	const uint64_t lo = a.lo + b.lo;
	const uint64_t carry = lo < a.lo ? 1ull : 0ull;
	const uint64_t hi = a.hi + b.hi;
	if (hi < a.hi) return false;
	if (carry != 0ull && hi == ~0ull) return false;
	out = U128(lo, hi + carry);
	return true;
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

static inline double normPos(double pos) {
	if (!(pos > 0.0)) return 0.0;
	if (!std::isfinite(pos)) return 0.0;
	return pos;
}
static inline double normDur(double dur) {
	if (!(dur > 0.0) || !std::isfinite(dur)) return 0.0;
	return dur;
}
static inline U128 spamTrackCount128(const SpamTrack& t) {
	return U128(t.count, t.countHi);
}
static inline double u128ToDouble(const U128& v) {
	return (double)v.hi * 18446744073709551616.0 + (double)v.lo;
}
static inline double spamTrackPos128(double basePos, double step, const U128& index) {
	return basePos + u128ToDouble(index) * step;
}
static inline double spamTrackPos(double basePos, double step, uint64_t index) {
	const double offset = (double)index * step;
	return basePos + offset;
}
static inline double spamTrackLastPos(const SpamTrack& t) {
	const U128 cnt = spamTrackCount128(t);
	return cnt.lo == 0ull && cnt.hi == 0ull ? t.basePos
		: spamTrackPos128(t.basePos, t.step, cnt - U128(1ull));
}
static inline bool spamTrackSameTiming(const SpamTrack& a, const SpamTrack& b) {
	return a.count == b.count && a.countHi == b.countHi
		&& std::memcmp(&a.basePos, &b.basePos, 8) == 0
		&& std::memcmp(&a.step, &b.step, 8) == 0;
}
static inline uint64_t spamTrackKindWord(const SpamTrack& t) {
	return ((uint64_t)t.idx << 32) | (uint64_t)t.kindLo;
}
static inline void spamTrackSetKindWord(SpamTrack& t, uint64_t word) {
	t.idx = (uint32_t)(word >> 32);
	t.kindLo = (uint32_t)(word & 0xFFFFFFFFull);
}
static inline bool spamTrackSameColumn(const SpamTrack& a, const SpamTrack& b) {
	return a.lane() == b.lane() && a.idx == b.idx;
}
static inline bool spamTrackInteriorSameColumn(const SpamTrack& t, double pos,
		uint32_t idx, uint32_t lane) {
	return pos > t.basePos && pos < spamTrackLastPos(t)
		&& t.idx == idx && t.lane() == lane;
}
static constexpr U128 kSpamTrackMaxNotes = U128(0ull, 0x8000000000000000ull);
static inline bool spamTrackValid(const SpamTrack& t, bool forEncode = false) {
	if (!(t.basePos >= 0.0) || !std::isfinite(t.basePos) || std::signbit(t.basePos)) return false;
	if (!(t.step > 0.0) || !(t.step <= kSpamTrackMaxStep)) return false;
	if (!(t.dur >= 0.0) || !std::isfinite(t.dur) || std::signbit(t.dur)) return false;
	const U128 cnt = spamTrackCount128(t);
	const U128 minNotes = forEncode ? U128((uint64_t)kSpamTrackMinNotes) : U128(2ull);
	if (cnt < minNotes) return false;
	if (cnt > kSpamTrackMaxNotes) return false;
	if (t.idx == 0xFFFFFFFFu) return false;
	if ((t.kindLo >> 8) > kMaxType) return false;
	if ((t.kindLo & 0xFFu) > kMaxLane) return false;
	const double last = spamTrackPos128(t.basePos, t.step, cnt - U128(1ull));
	if (!std::isfinite(last) || dblBits(last) >= 0x7FF0000000000000ull) return false;
	if (!(last > t.basePos)) return false;
	if (t.countHi == 0ull && t.count <= kSpamTrackMaxNotes32 && !(t.step > last * 0x1p-49)) return false;
	return true;
}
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
bool parseFileSpamTracks(const uint8_t* data, size_t size, std::vector<SpamTrack>& out);
bool encodeFile(const std::vector<Note>& in, std::vector<uint8_t>& out);
bool encodeFileWithTracks(const std::vector<Note>& notes,
		const std::vector<SpamTrack>& tracks, std::vector<uint8_t>& out);
bool decodeFile(const uint8_t* data, size_t size, std::vector<Note>& out);
bool decodeFileCompact(const uint8_t* data, size_t size, std::vector<Note>& notes,
		std::vector<SpamTrack>& tracks);

}

#endif
