#ifndef FVC8_LEGACY_V11_DECODE_H
#define FVC8_LEGACY_V11_DECODE_H
#include <cstdint>
#include <cstring>
#include <cmath>
#include <vector>
#include <algorithm>
#include <cstddef>

namespace fvc8 {
namespace legacy11 {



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

static inline bool markerSlotOk(const uint8_t* elems, uint32_t at, uint64_t markerBits) {
	const uint8_t* p = elems + (size_t)at * 8u;
	if (getU64(p) != markerBits) return false;
	for (uint32_t k = 1u; k < kMarkerSlotElems; ++k)
		if (getU64(p + (size_t)k * 8u) != 0ull) return false;
	return true;
}

static inline SpamTrack readSpamTrack(const uint8_t* p) {
	SpamTrack t;
	t.basePos = bitsDbl(getU64(p + 0));
	t.step = bitsDbl(getU64(p + 8));
	t.dur = bitsDbl(getU64(p + 16));
	t.count = getU64(p + 24);
	spamTrackSetKindWord(t, getU64(p + 32));
	return t;
}

static bool hasSameColumnInterior(const std::vector<Note>& notes, const std::vector<SpamTrack>& tracks) {
	for (const SpamTrack& t : tracks) {
		for (const Note& n : notes) {
			if (spamTrackInteriorSameColumn(t, n.pos, n.idx, n.lane())) return true;
		}
	}
	return false;
}

static inline bool isSpamShardHeaderWords(const uint8_t* elems, uint32_t elemCount) {
	if (elemCount < kSpamShardBaseElems) return false;
	return getU64(elems + (size_t)kMarkerSlotElems * 8u) == kSpamTrackMarker;
}

static bool readSpamShardTracks(const uint8_t* elems, const ShardStats& st,
		std::vector<SpamTrack>& out) {
	if (!st.spamShard || st.spamTrackCount == 0u) return false;
	out.clear();
	out.reserve(st.spamTrackCount);
	uint64_t totalNotes = 0;
	for (uint32_t i = 0; i < st.spamTrackCount; ++i) {
		const size_t at = (size_t)kSpamShardBaseElems + (size_t)i * kSpamTrackStructElems;
		const SpamTrack t = readSpamTrack(elems + at * 8u);
		if (!spamTrackValid(t, false)) return false;
		totalNotes += t.count;
		if (totalNotes > (uint64_t)kSpamTrackMaxNotes32) return false;
		out.push_back(t);
	}
	if (!spamTrackArrayOrderOk(out.data(), out.size(), false)) return false;
	return totalNotes == (uint64_t)st.noteCount;
}

bool parseShardHeader(const uint8_t* data, size_t size, ShardStats& st) {
	st = ShardStats();
	if (!data || size < kShardHeaderBytes) return false;
	st.elemCount = getU32(data + 0);
	st.noteCount = getU32(data + 4);
	st.laneRange = getU32(data + 8);
	st.typeRange = getU32(data + 12);
	st.indexRange = getU32(data + 16);
	st.incrementCount = getU32(data + 20);
	st.firstPos = getF64(data + 24);
	st.lastPos = getF64(data + 32);
	if (st.laneRange < 1u || st.laneRange > kMaxLane + 1u) return false;
	if (st.typeRange < 1u || st.typeRange > kMaxType + 1u) return false;
	if (st.indexRange < 1u) return false;
	if ((uint64_t)st.elemCount * 8u != (uint64_t)(size - kShardHeaderBytes)) return false;
	if (st.elemCount < kFixedMarkerElems) return false;
	const uint8_t* elems = data + kShardHeaderBytes;
	if (!markerSlotOk(elems, 0u, kNotePosMarker)) return false;

	if (isSpamShardHeaderWords(elems, st.elemCount)) {
		// Spam track shard: the marker opens an array of SpamTrack structs.
		if (st.elemCount < kSpamShardBaseElems) return false;
		if (!markerSlotOk(elems, kMarkerSlotElems, kSpamTrackMarker)) return false;
		if (st.incrementCount != 0u) return false;
		const uint64_t trackCount = getU64(elems + (size_t)kFixedMarkerElems * 8u);
		if (trackCount == 0ull || trackCount > 0xFFFFFFFFull) return false;
		if (spamShardElemCount(trackCount) != (uint64_t)st.elemCount) return false;
		if (dblBits(st.firstPos) >= 0x7FF0000000000000ull) return false;
		if (dblBits(st.lastPos) >= 0x7FF0000000000000ull) return false;
		if (!(st.firstPos >= 0.0) || !(st.lastPos >= st.firstPos)) return false;
		if ((dblBits(st.firstPos) & kSignBit) != 0ull) return false;
		if ((dblBits(st.lastPos) & kSignBit) != 0ull) return false;
		st.spamShard = true;
		st.spamTrackCount = (uint32_t)trackCount;
		st.spamTrackNotes = st.noteCount;
		std::vector<SpamTrack> tracks;
		if (!readSpamShardTracks(elems, st, tracks)) return false;
		if (dblBits(tracks.front().basePos) != dblBits(st.firstPos)) return false;
		double maxLast = spamTrackLastPos(tracks[0]);
		for (const SpamTrack& t : tracks) {
			const double l = spamTrackLastPos(t);
			if (l > maxLast) maxLast = l;
		}
		if (dblBits(maxLast) != dblBits(st.lastPos)) return false;
		uint32_t laneRange = 1, typeRange = 1, indexRange = 1;
		for (const SpamTrack& t : tracks) {
			if (t.lane() + 1u > laneRange) laneRange = t.lane() + 1u;
			if (t.type() + 1u > typeRange) typeRange = t.type() + 1u;
			if (t.idx + 1u > indexRange) indexRange = t.idx + 1u;
		}
		if (laneRange != st.laneRange || typeRange != st.typeRange || indexRange != st.indexRange)
			return false;
		return true;
	}

	if ((uint64_t)st.noteCount + (uint64_t)kFixedMarkerElems > (uint64_t)st.elemCount) return false;
	if (dblBits(st.firstPos) >= 0x7FF0000000000000ull) return false;
	if (dblBits(st.lastPos) >= 0x7FF0000000000000ull) return false;
	if ((dblBits(st.firstPos) & kSignBit) != 0ull) return false;
	if ((dblBits(st.lastPos) & kSignBit) != 0ull) return false;

	uint64_t cursor = kMarkerSlotElems;
	uint64_t produced = 0, seenMarkers = 0;
	bool foundDur = false;
	while (cursor + (uint64_t)kMarkerSlotElems <= (uint64_t)st.elemCount) {
		const uint8_t* q = elems + (size_t)cursor * 8u;
		const uint64_t word = getU64(q);
		if (word == kLaneIncrementMarker || word == kTypeIncrementMarker || word == kIndexIncrementMarker) {
			if (getU64(q + 8) != 0ull) return false;
			++seenMarkers;
			cursor += kMarkerSlotElems;
			continue;
		}
		if (word == kNoteDurMarker) {
			if (getU64(q + 8) != 0ull) return false;
			foundDur = true;
			cursor += kMarkerSlotElems;
			break;
		}
		if (word >= 0x7FF0000000000000ull) return false;
		if (produced >= (uint64_t)st.noteCount) return false;
		++produced;
		++cursor;
	}
	if (!foundDur) return false;
	if (produced != (uint64_t)st.noteCount) return false;
	if (seenMarkers != (uint64_t)st.incrementCount) return false;
	if (cursor + (uint64_t)st.noteCount != (uint64_t)st.elemCount) return false;
	if ((uint64_t)st.elemCount != shardElemCount(st.incrementCount, st.noteCount)) return false;
	if (st.noteCount == 0) {
		if (st.elemCount != kFixedMarkerElems || st.incrementCount != 0u) return false;
		if (st.firstPos != 0.0 || st.lastPos != 0.0) return false;
	}
	const uint32_t durStart = partStartElem(st, kDurationPart);
	if (durStart < kMarkerSlotElems) return false;
	if ((uint64_t)durStart + (uint64_t)kMarkerSlotElems + (uint64_t)st.noteCount != (uint64_t)st.elemCount) return false;
	if (!markerSlotOk(elems, durStart, kNoteDurMarker)) return false;
	return true;
}

bool parseFile(const uint8_t* data, size_t size, uint32_t& shardCount, U128& totalNotes) {
	if (!data || size < kHeaderBytes) return false;
	if (std::memcmp(data, kMagic, 4) != 0) return false;
	const uint16_t version = (uint16_t)(data[4] | ((uint16_t)data[5] << 8u));
	const uint16_t headerBytes = (uint16_t)(data[6] | ((uint16_t)data[7] << 8u));
	const uint32_t flags = getU32(data + 8);
	shardCount = getU32(data + 12);
	const uint32_t dirEntryBytes = getU32(data + 16);
	const uint32_t reserved = getU32(data + 20);
	totalNotes.lo = getU64(data + 24);
	totalNotes.hi = getU64(data + 32);
	const uint64_t dataOffset = getU64(data + 40);
	const uint64_t totalBytes = getU64(data + 48);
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
	out.noteCount = U128(getU64(p + 8), getU64(p + 16));
	out.payloadOffset = getU64(p + 24);
	out.payloadBytes = getU64(p + 32);
	out.firstPos = getF64(p + 40);
	out.lastPos = getF64(p + 48);
}

static inline bool dirEntryInBounds(const DirEntry& e, size_t size) {
	if (e.payloadOffset > (uint64_t)size) return false;
	if (e.payloadBytes > (uint64_t)size - e.payloadOffset) return false;
	if (e.payloadBytes < kShardHeaderBytes) return false;
	return true;
}

bool dirEntryAt(const uint8_t* data, size_t size, uint32_t idx, DirEntry& out) {
	uint32_t shardCount = 0;
	U128 totalNotes;
	if (!parseFile(data, size, shardCount, totalNotes)) return false;
	if (idx >= shardCount) return false;
	readDirEntryAt(data, idx, out);
	return dirEntryInBounds(out, size);
}

static bool decodeRegularShardBody(const uint8_t* data, const ShardStats& st, Note* dst) {
	const uint8_t* elems = data + kShardHeaderBytes;
	const uint32_t n = st.elemCount;
	const uint32_t durStart = partStartElem(st, kDurationPart);
	if (n < kFixedMarkerElems || durStart < kMarkerSlotElems || durStart >= n) return false;
	if ((uint64_t)durStart + (uint64_t)kMarkerSlotElems + (uint64_t)st.noteCount != (uint64_t)n) return false;
	const uint8_t* durData = elems + (size_t)(durStart + kMarkerSlotElems) * 8u;
	uint32_t curLane = 0, curType = 0, curIdx = 0;
	uint32_t seenMarkers = 0;
	uint32_t k = 0;
	const uint8_t* p = elems + (size_t)kMarkerSlotElems * 8u;
	const uint8_t* end = elems + (size_t)durStart * 8u;
	bool havePos = false;
	double minPos = 0.0, maxPos = 0.0;
	auto emitNote = [&](double pos) -> bool {
		if (k >= st.noteCount) return false;
		const uint64_t dbits = getU64(durData + (size_t)k * 8u);
		if (dbits >= 0x7FF0000000000000ull) return false;
		const double dur = bitsDbl(dbits);
		if (!havePos) {
			havePos = true;
			minPos = maxPos = pos;
		} else {
			if (pos < minPos) minPos = pos;
			if (pos > maxPos) maxPos = pos;
		}
		Note& note = dst[k];
		note.pos = pos;
		note.dur = dur;
		note.idx = curIdx;
		note.kindLo = (curType << 8) | curLane;
		++k;
		return true;
	};
	while (p < end) {
		const uint64_t bits = getU64(p);
		if (bits == kLaneIncrementMarker || bits == kTypeIncrementMarker || bits == kIndexIncrementMarker) {
			if (p + (size_t)kMarkerSlotElems * 8u > end) return false;
			if (getU64(p + 8) != 0ull) return false;
			if (bits == kLaneIncrementMarker)
				curLane = (curLane + 1u >= st.laneRange) ? 0u : curLane + 1u;
			else if (bits == kTypeIncrementMarker)
				curType = (curType + 1u >= st.typeRange) ? 0u : curType + 1u;
			else
				curIdx = (curIdx + 1u >= st.indexRange) ? 0u : curIdx + 1u;
			++seenMarkers;
			p += (size_t)kMarkerSlotElems * 8u;
			continue;
		}
		if (bits >= 0x7FF0000000000000ull) return false;
		if (!emitNote(bitsDbl(bits))) return false;
		p += 8;
	}
	if (p != end) return false;
	if (k != st.noteCount) return false;
	if (seenMarkers != st.incrementCount) return false;
	if (havePos && (st.firstPos != minPos || st.lastPos != maxPos)) return false;
	return true;
}

bool decodeShardCompact(const uint8_t* data, size_t size, std::vector<Note>& notes,
		std::vector<SpamTrack>& tracks, ShardStats* statsOut) {
	notes.clear();
	tracks.clear();
	ShardStats st;
	if (!parseShardHeader(data, size, st)) return false;
	const uint8_t* elems = data + kShardHeaderBytes;
	if (st.spamShard) {
		if (!readSpamShardTracks(elems, st, tracks)) {
			tracks.clear();
			return false;
		}
	} else {
		notes.resize(st.noteCount);
		if (!decodeRegularShardBody(data, st, notes.data())) {
			notes.clear();
			return false;
		}
	}
	if (statsOut) *statsOut = st;
	return true;
}

bool decodeShard(const uint8_t* data, size_t size, std::vector<Note>& out,
		ShardStats* statsOut) {
	out.clear();
	std::vector<Note> notes;
	std::vector<SpamTrack> tracks;
	ShardStats st;
	if (!decodeShardCompact(data, size, notes, tracks, &st)) return false;
	if (st.spamShard) {
		if ((uint64_t)st.noteCount > (uint64_t)SIZE_MAX / sizeof(Note)) return false;
		out.reserve(st.noteCount);
		for (const SpamTrack& t : tracks) {
			for (uint64_t j = 0; j < t.count; ++j) {
				Note n;
				n.pos = spamTrackPos(t.basePos, t.step, j);
				n.dur = t.dur;
				n.idx = t.idx;
				n.kindLo = t.kindLo;
				out.push_back(n);
			}
		}
		if (out.size() != (size_t)st.noteCount) {
			out.clear();
			return false;
		}
	} else {
		out.swap(notes);
	}
	if (statsOut) *statsOut = st;
	return true;
}

// Shared directory validation for compact and full file decode.
static bool decodePrepass(const uint8_t* data, size_t size, uint32_t& shardCount,
		U128& totalNotes, std::vector<DirEntry>& dir, std::vector<ShardStats>& stats) {
	dir.clear();
	stats.clear();
	if (!parseFile(data, size, shardCount, totalNotes)) return false;
	dir.resize(shardCount);
	stats.resize(shardCount);
	U128 dirNotes;
	uint64_t expectedOffset = (uint64_t)kHeaderBytes + (uint64_t)shardCount * kDirEntryBytes;
	uint64_t prevFirstBits = 0;
	bool havePrev = false;
	for (uint32_t s = 0; s < shardCount; ++s) {
		DirEntry& e = dir[s];
		readDirEntryAt(data, s, e);
		if (!dirEntryInBounds(e, size)) return false;
		if (e.payloadOffset != expectedOffset) return false;
		expectedOffset += e.payloadBytes;
		ShardStats& st = stats[s];
		if (!parseShardHeader(data + e.payloadOffset, (size_t)e.payloadBytes, st)) return false;
		if (e.noteCount != U128((uint64_t)st.noteCount)) return false;
		if (e.noteCount > totalNotes || dirNotes > totalNotes - e.noteCount) return false;
		dirNotes += e.noteCount;
		const uint64_t fb = dblBits(e.firstPos);
		const uint64_t lb = dblBits(e.lastPos);
		if (fb >= 0x7FF0000000000000ull || lb >= 0x7FF0000000000000ull) return false;
		if (e.noteCount.lo == 0ull && e.noteCount.hi == 0ull) {
			if (fb != 0ull || lb != 0ull || e.sec != 0) return false;
			if (st.noteCount != 0u || st.spamShard) return false;
		} else {
			if (fb != dblBits(st.firstPos) || lb != dblBits(st.lastPos)) return false;
			if (e.firstPos > e.lastPos) return false;
			if (secondOf(st.firstPos) != e.sec) return false;
			// Shards are ordered by start position. A regular shard may start
			// inside an earlier marker span when its notes sit on another
			// column, so the previous shard's end is not an ordering bound.
			if (havePrev && fb < prevFirstBits) return false;
			havePrev = true;
			prevFirstBits = fb;
		}
	}
	if (expectedOffset != (uint64_t)size) return false;
	if (dirNotes != totalNotes) return false;
	return true;
}

bool decodeFileCompact(const uint8_t* data, size_t size, std::vector<Note>& notes,
		std::vector<SpamTrack>& tracks) {
	notes.clear();
	tracks.clear();
	uint32_t shardCount = 0;
	U128 totalNotes;
	std::vector<DirEntry> dir;
	std::vector<ShardStats> stats;
	if (!decodePrepass(data, size, shardCount, totalNotes, dir, stats)) return false;
	uint64_t regularTotal = 0;
	for (const ShardStats& st : stats) {
		if (!st.spamShard) regularTotal += st.noteCount;
	}
	if (regularTotal > (uint64_t)SIZE_MAX) return false;
	notes.reserve((size_t)regularTotal);
	for (uint32_t s = 0; s < shardCount; ++s) {
		const DirEntry& e = dir[s];
		const ShardStats& st = stats[s];
		const uint8_t* payload = data + e.payloadOffset;
		const uint8_t* elems = payload + kShardHeaderBytes;
		if (st.spamShard) {
			std::vector<SpamTrack> local;
			if (!readSpamShardTracks(elems, st, local)) {
				notes.clear();
				tracks.clear();
				return false;
			}
			tracks.insert(tracks.end(), local.begin(), local.end());
		} else {
			const size_t base = notes.size();
			notes.resize(base + st.noteCount);
			if (!decodeRegularShardBody(payload, st, notes.data() + base)) {
				notes.clear();
				tracks.clear();
				return false;
			}
		}
	}
	U128 got((uint64_t)notes.size());
	for (const SpamTrack& t : tracks) got += U128(t.count);
	if (got != totalNotes) {
		notes.clear();
		tracks.clear();
		return false;
	}
	if (!tracks.empty() && !spamTrackArrayOrderOk(tracks.data(), tracks.size(), false)) {
		notes.clear();
		tracks.clear();
		return false;
	}
	if (hasSameColumnInterior(notes, tracks)) {
		notes.clear();
		tracks.clear();
		return false;
	}
	return true;
}

bool decodeFile(const uint8_t* data, size_t size, std::vector<Note>& out) {
	out.clear();
	uint32_t shardCount = 0;
	U128 totalNotes;
	std::vector<DirEntry> dir;
	std::vector<ShardStats> stats;
	if (!decodePrepass(data, size, shardCount, totalNotes, dir, stats)) return false;
	// A full in-memory note vector is bounded to 32-bit sizes.
	if (totalNotes.hi != 0 || totalNotes.lo > 0xFFFFFFFFull) return false;
	if (totalNotes.lo > (uint64_t)SIZE_MAX / sizeof(Note)) return false;
	out.reserve((size_t)totalNotes.lo);
	std::vector<SpamTrack> allTracks;
	std::vector<Note> regularForCheck;
	for (uint32_t s = 0; s < shardCount; ++s) {
		const DirEntry& e = dir[s];
		const ShardStats& st = stats[s];
		const uint8_t* payload = data + e.payloadOffset;
		if (st.spamShard) {
			const uint8_t* elems = payload + kShardHeaderBytes;
			std::vector<SpamTrack> tracks;
			if (!readSpamShardTracks(elems, st, tracks)) {
				out.clear();
				return false;
			}
			allTracks.insert(allTracks.end(), tracks.begin(), tracks.end());
			if (tracks.size() <= 1u) {
				for (const SpamTrack& t : tracks) {
					for (uint64_t j = 0; j < t.count; ++j) {
						Note n;
						n.pos = spamTrackPos(t.basePos, t.step, j);
						n.dur = t.dur;
						n.idx = t.idx;
						n.kindLo = t.kindLo;
						out.push_back(n);
					}
				}
			} else {
				// Full decode keeps notes time-ordered for chord tracks too.
				std::vector<uint64_t> cur(tracks.size(), 0ull);
				for (;;) {
					size_t best = tracks.size();
					double bestPos = 0.0;
					for (size_t ti = 0; ti < tracks.size(); ++ti) {
						if (cur[ti] >= tracks[ti].count) continue;
						const double p = spamTrackPos(tracks[ti].basePos, tracks[ti].step, cur[ti]);
						if (best == tracks.size() || p < bestPos) { best = ti; bestPos = p; }
					}
					if (best == tracks.size()) break;
					const SpamTrack& t = tracks[best];
					Note n;
					n.pos = bestPos;
					n.dur = t.dur;
					n.idx = t.idx;
					n.kindLo = t.kindLo;
					out.push_back(n);
					++cur[best];
				}
			}
		} else {
			const size_t base = out.size();
			out.resize(base + st.noteCount);
			if (!decodeRegularShardBody(payload, st, out.data() + base)) {
				out.clear();
				return false;
			}
			regularForCheck.insert(regularForCheck.end(), out.begin() + (long)base, out.end());
		}
	}
	if (U128((uint64_t)out.size()) != totalNotes) {
		out.clear();
		return false;
	}
	if (!allTracks.empty() && !spamTrackArrayOrderOk(allTracks.data(), allTracks.size(), false)) {
		out.clear();
		return false;
	}
	if (hasSameColumnInterior(regularForCheck, allTracks)) {
		out.clear();
		return false;
	}
	// A regular shard that starts inside an earlier marker span is stored
	// after the marker shard, so shard order alone is not time order.
	if (!std::is_sorted(out.begin(), out.end(), [](const Note& a, const Note& b) { return a.pos < b.pos; }))
		std::stable_sort(out.begin(), out.end(), [](const Note& a, const Note& b) { return a.pos < b.pos; });
	return true;
}



}
}

#endif
