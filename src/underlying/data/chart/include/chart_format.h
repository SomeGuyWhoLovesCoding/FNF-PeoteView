#ifndef CHART_FORMAT_H
#define CHART_FORMAT_H

#include <cstdint>
#include <cstring>
#include <cmath>
#include <vector>
#include <algorithm>

namespace fvc8 {

static constexpr char kMagic[4] = { 'F', 'V', 'C', '8' };
static constexpr uint16_t kVersion = 11;
static constexpr size_t kShardNoteBudget = 4096;
static constexpr uint32_t kHeaderBytes = 56;
static constexpr uint32_t kDirEntryBytes = 56;
static constexpr uint32_t kShardHeaderBytes = 40;
static constexpr uint32_t kMarkerPadElems = 1u;
static constexpr uint32_t kMarkerSlotElems = 1u + kMarkerPadElems;
static constexpr uint32_t kFixedMarkerElems = 2u * kMarkerSlotElems;

// In-memory shards hold one second of notes. A spam track is stored in its
// own shard and may span any number of seconds.
static constexpr double kShardDurationSec = 1.0;

// Notes closer than this gap are skipped by the note stream.
static constexpr double kNoteSkipGapSec = 0.00005;
// Auto-detected spam tracks must be strictly denser than the skip gap.
static constexpr double kSpamAutoDetectMaxStep = kNoteSkipGapSec;

static constexpr uint64_t kSignBit = 0x8000000000000000ull;
static constexpr uint64_t kNotePosMarker = 0x7FF0000000000001ull;
static constexpr uint64_t kNoteDurMarker = 0xFFF0000000000000ull;
static constexpr uint64_t kLaneIncrementMarker  = 0x7FF000007FF00000ull;
static constexpr uint64_t kTypeIncrementMarker  = 0x7FF0000000000000ull;
static constexpr uint64_t kIndexIncrementMarker = 0x000000007FF00000ull;
static constexpr uint64_t kSpamTrackMarker = 0x7FF0000000000002ull;
static constexpr uint32_t kPositionPart = 0;
static constexpr uint32_t kDurationPart = 1;

static constexpr uint32_t kMaxLane = 0xFFu;
static constexpr uint32_t kMaxType = 0xFFFFFFu;
static constexpr uint64_t kMaxShardElems = 16ull * 1024ull * 1024ull;
static constexpr uint64_t kMaxExactIndex = 9007199254740992ull; // 2^53

// A spam track is a compact description of a whole array of notes. It lives
// in a spam-track shard whose position part is:
//   [0] kNotePosMarker      [1] pad (0)
//   [2] kSpamTrackMarker    [3] pad (0)
//   [4] trackCount          (number of SpamTrack structs in the array)
//   [5 + i * kSpamTrackStructElems ...] SpamTrack i
// Each SpamTrack struct is an array of five 64-bit words:
//   [0] basePos bits (float64, first note position)
//   [1] step bits    (float64, seconds between notes, <= 0.25 s)
//   [2] dur bits     (float64, constant sustain duration)
//   [3] count        (uint64, number of notes in the track)
//   [4] kind word    ((uint64_t)idx << 32) | kindLo
// Note j of the track has position basePos + (double)j * step. The encoder
// only emits a track when every original position matches this formula
// bit-for-bit, so every position is preserved exactly.
static constexpr uint32_t kSpamTrackStructElems = 5u;
static constexpr uint32_t kSpamTrackMinNotes = 8u;
// Explicit editor markers are allowed down to 2^2 notes/s (step 0.25 s).
// Version 11 stays compatible; only the accepted step range is wider.
static constexpr double kSpamTrackMaxStep = 0.25;
// A spam shard carries the position marker slot, the spam track marker slot,
// the track array length word and the track structs. It has no duration part.
static constexpr uint32_t kSpamShardBaseElems = kFixedMarkerElems + 1u;
// Maximum notes carried by one spam track and by one shard header count.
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
	uint32_t noteCount = 0;
	uint32_t elemCount = 0;
	uint32_t incrementCount = 0;
	uint32_t laneRange = 1;
	uint32_t typeRange = 1;
	uint32_t indexRange = 1;
	uint32_t spamTrackCount = 0;
	uint32_t spamTrackNotes = 0;
	bool spamShard = false;
	double firstPos = 0.0;
	double lastPos = 0.0;
};
// Regular shard element count. Spam track shards have no increment markers
// and no duration part; use spamShardElemCount for them.
static inline uint64_t shardElemCount(uint64_t incrementCount, uint64_t noteCount) {
	return (uint64_t)kFixedMarkerElems
		+ incrementCount * (uint64_t)kMarkerSlotElems
		+ 2ull * noteCount;
}
static inline uint64_t spamShardElemCount(uint64_t trackCount) {
	return (uint64_t)kSpamShardBaseElems
		+ trackCount * (uint64_t)kSpamTrackStructElems;
}
static inline uint32_t noteElemCount(const ShardStats& st) {
	return (uint32_t)(2ull * st.noteCount);
}
static inline uint32_t partElemCount(const ShardStats& st, uint32_t part) {
	if (st.spamShard)
		return part == kPositionPart ? st.elemCount : 0u;
	if (part == kPositionPart) {
		return (uint32_t)((uint64_t)kMarkerSlotElems
			+ (uint64_t)st.incrementCount * (uint64_t)kMarkerSlotElems
			+ (uint64_t)st.noteCount);
	}
	return (uint32_t)((uint64_t)kMarkerSlotElems + (uint64_t)st.noteCount);
}
static inline uint32_t partStartElem(const ShardStats& st, uint32_t part) {
	return part == kPositionPart ? 0u : partElemCount(st, kPositionPart);
}
static inline const uint8_t* partData(const uint8_t* shard, const ShardStats& st, uint32_t part) {
	return shard + kShardHeaderBytes + (size_t)partStartElem(st, part) * 8u;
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

uint64_t markerCost(const std::vector<Note>& seq,
		uint32_t laneRange, uint32_t typeRange, uint32_t indexRange);

bool parseShardHeader(const uint8_t* data, size_t size, ShardStats& st);
bool parseFile(const uint8_t* data, size_t size, uint32_t& shardCount, U128& totalNotes);
bool dirEntryAt(const uint8_t* data, size_t size, uint32_t idx, DirEntry& out);

// Regular shard (literal positions, no spam tracks).
bool encodeShard(const Note* notes, size_t count, std::vector<uint8_t>& out,
		ShardStats* statsOut = nullptr);
// Spam track shard: an array of SpamTrack structs behind one marker.
bool encodeSpamShard(const SpamTrack* tracks, size_t count, std::vector<uint8_t>& out,
		ShardStats* statsOut = nullptr);
// Detects spam runs in the notes and writes one spam-track shard per run.
bool encodeFile(const std::vector<Note>& in, std::vector<uint8_t>& out);
// Writes regular notes and explicit spam tracks; tracks are stored as markers
// only, never as expanded notes.
bool encodeFileWithTracks(const std::vector<Note>& notes,
		const std::vector<SpamTrack>& tracks, std::vector<uint8_t>& out);

// Full note expansion of one shard (spam shards expand every note).
bool decodeShard(const uint8_t* data, size_t size, std::vector<Note>& out,
		ShardStats* statsOut = nullptr);
// Compact decode: regular notes go to `notes`, spam tracks stay descriptors in
// `tracks`. Spam notes are never materialized here.
bool decodeShardCompact(const uint8_t* data, size_t size, std::vector<Note>& notes,
		std::vector<SpamTrack>& tracks, ShardStats* statsOut = nullptr);
// Full note expansion of a file (spam tracks expand every note).
bool decodeFile(const uint8_t* data, size_t size, std::vector<Note>& out);
// Compact file decode used by the core store and streaming reader.
bool decodeFileCompact(const uint8_t* data, size_t size, std::vector<Note>& notes,
		std::vector<SpamTrack>& tracks);

}

#endif
