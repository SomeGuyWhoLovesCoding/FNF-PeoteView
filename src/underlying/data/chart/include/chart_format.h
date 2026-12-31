#ifndef CHART_FORMAT_H
#define CHART_FORMAT_H

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <cmath>
#include <vector>
#include <map>
#include <string>
#include <functional>
#include <limits>

namespace tfvc {

static constexpr char kDictMagic[4] = { 'T', 'F', 'V', 'C' };
static constexpr char kSegMagic[4] = { 'T', 'S', 'E', 'G' };
static constexpr uint16_t kVersion = 1;
static constexpr uint32_t kDictionaryHeaderBytes = 96;
static constexpr uint32_t kSegmentHeaderBytes = 96;
static constexpr uint8_t kInnerAlgo = 1;
static constexpr uint8_t kOuterAlgo = 1;
static constexpr uint8_t kVarintKind = 0;
static constexpr uint32_t kInnerRunMax = 1u << 20;
static constexpr uint32_t kDefaultSegmentRunMax = 4096;
static constexpr uint32_t kMaxLane = 0xFFu;
static constexpr uint32_t kMaxType = 0xFFFFFFu;
static constexpr uint64_t kMaterializeDefault = 50000000ull;
static constexpr uint64_t kCompactStackThreshold = 1024ull;
static constexpr uint64_t kCompactStackMaxDeltaUs = 50ull;

static constexpr uint32_t kDictOffVersion = 4;
static constexpr uint32_t kDictOffHeaderBytes = 6;
static constexpr uint32_t kDictOffFlags = 8;
static constexpr uint32_t kDictOffInnerAlgo = 12;
static constexpr uint32_t kDictOffOuterAlgo = 13;
static constexpr uint32_t kDictOffVarint = 14;
static constexpr uint32_t kDictOffReserved = 15;
static constexpr uint32_t kDictOffTotalNotes = 16;
static constexpr uint32_t kDictOffLogicalBytes = 32;
static constexpr uint32_t kDictOffSegmentCount = 48;
static constexpr uint32_t kDictOffPhysicalBytes = 56;
static constexpr uint32_t kDictOffLaneCount = 64;
static constexpr uint32_t kDictOffTypeCount = 68;
static constexpr uint32_t kDictOffIndexCount = 72;
static constexpr uint32_t kDictOffDictBytes = 76;
static constexpr uint32_t kDictOffInnerRunMax = 80;
static constexpr uint32_t kDictOffSegmentRunMax = 84;
static constexpr uint32_t kDictOffReserved2 = 88;
static constexpr uint32_t kDictOffReserved3 = 92;

static constexpr uint32_t kSegOffVersion = 4;
static constexpr uint32_t kSegOffHeaderBytes = 6;
static constexpr uint32_t kSegOffFlags = 8;
static constexpr uint32_t kSegOffInnerAlgo = 12;
static constexpr uint32_t kSegOffOuterAlgo = 13;
static constexpr uint32_t kSegOffVarint = 14;
static constexpr uint32_t kSegOffReserved = 15;
static constexpr uint32_t kSegOffStartUs = 16;
static constexpr uint32_t kSegOffNoteCount = 32;
static constexpr uint32_t kSegOffLogicalBytes = 48;
static constexpr uint32_t kSegOffInnerBytes = 64;
static constexpr uint32_t kSegOffPayloadBytes = 80;
static constexpr uint32_t kSegOffOuterRuns = 88;
static constexpr uint32_t kSegOffChecksum = 92;

struct U128 {
	uint64_t lo = 0;
	uint64_t hi = 0;
};

static inline U128 u128From(uint64_t v) {
	U128 r;
	r.lo = v;
	return r;
}

static inline bool u128Zero(const U128& a) {
	return a.lo == 0 && a.hi == 0;
}

static inline int u128Cmp(const U128& a, const U128& b) {
	if (a.hi != b.hi) return a.hi < b.hi ? -1 : 1;
	if (a.lo != b.lo) return a.lo < b.lo ? -1 : 1;
	return 0;
}

static inline bool u128Add(const U128& a, const U128& b, U128& out) {
	out.lo = a.lo + b.lo;
	const uint64_t carryLo = out.lo < a.lo ? 1ull : 0ull;
	out.hi = a.hi + b.hi;
	const uint64_t carryHi = out.hi < a.hi ? 1ull : 0ull;
	const uint64_t hi2 = out.hi + carryLo;
	const uint64_t carry2 = hi2 < out.hi ? 1ull : 0ull;
	out.hi = hi2;
	return carryHi == 0ull && carry2 == 0ull;
}

static inline bool u128Sub(const U128& a, const U128& b, U128& out) {
	if (u128Cmp(a, b) < 0) return false;
	const uint64_t borrow = a.lo < b.lo ? 1ull : 0ull;
	out.lo = a.lo - b.lo;
	out.hi = a.hi - b.hi - borrow;
	return true;
}

static inline bool u128FitsU64(const U128& a) {
	return a.hi == 0ull;
}

static inline U128 mul64(uint64_t a, uint64_t b) {
	const uint64_t a0 = (uint32_t)a;
	const uint64_t a1 = a >> 32;
	const uint64_t b0 = (uint32_t)b;
	const uint64_t b1 = b >> 32;
	const uint64_t p00 = a0 * b0;
	const uint64_t p01 = a0 * b1;
	const uint64_t p10 = a1 * b0;
	const uint64_t p11 = a1 * b1;
	const uint64_t mid = (p00 >> 32) + (uint32_t)p01 + (uint32_t)p10;
	U128 r;
	r.lo = (mid << 32) | (uint32_t)p00;
	r.hi = p11 + (p01 >> 32) + (p10 >> 32) + (mid >> 32);
	return r;
}

static inline bool u128Mul(const U128& a, uint64_t b, U128& out) {
	const U128 lo = mul64(a.lo, b);
	const U128 hi = mul64(a.hi, b);
	if (hi.hi != 0ull) return false;
	const uint64_t h = lo.hi + hi.lo;
	if (h < lo.hi) return false;
	out.lo = lo.lo;
	out.hi = h;
	return true;
}

static inline bool u128Mul16(const U128& a, U128& out) {
	if ((a.hi >> 60) != 0ull) return false;
	out.lo = a.lo << 4;
	out.hi = (a.hi << 4) | (a.lo >> 60);
	return true;
}

static inline uint32_t getU32(const uint8_t* p) {
	uint32_t v = 0;
	std::memcpy(&v, p, 4);
	return v;
}

static inline uint64_t getU64(const uint8_t* p) {
	uint64_t v = 0;
	std::memcpy(&v, p, 8);
	return v;
}

static inline void putU32(uint8_t* p, uint32_t v) {
	std::memcpy(p, &v, 4);
}

static inline void putU64(uint8_t* p, uint64_t v) {
	std::memcpy(p, &v, 8);
}

static inline void putVar(std::vector<uint8_t>& out, uint64_t v) {
	while (v >= 0x80u) {
		out.push_back((uint8_t)((v & 0x7Fu) | 0x80u));
		v >>= 7;
	}
	out.push_back((uint8_t)v);
}

static inline bool getVar(const uint8_t* data, size_t end, size_t& pos, uint64_t& out) {
	uint64_t v = 0;
	unsigned shift = 0;
	const size_t start = pos;
	while (pos < end && shift < 64u) {
		const uint8_t b = data[pos++];
		if (shift == 63u && (b & 0x7Eu) != 0u) return false;
		v |= (uint64_t)(b & 0x7Fu) << shift;
		if ((b & 0x80u) == 0u) {
			if (pos - start > 1u && b == 0u) return false;
			out = v;
			return true;
		}
		shift += 7u;
	}
	return false;
}

static inline uint32_t crc32(const uint8_t* data, size_t len) {
	uint32_t c = 0xFFFFFFFFu;
	for (size_t i = 0; i < len; ++i) {
		c ^= (uint32_t)data[i];
		for (int k = 0; k < 8; ++k)
			c = (c >> 1) ^ (0xEDB88320u & (uint32_t)(-(int32_t)(c & 1u)));
	}
	return ~c;
}

struct Note {
	double pos = 0.0;
	double dur = 0.0;
	uint32_t idx = 0;
	uint32_t kindLo = 0;

	uint32_t lane() const { return kindLo & 0xFFu; }
	uint32_t type() const { return kindLo >> 8; }
	void setKind(uint32_t t, uint32_t l) { kindLo = ((t & kMaxType) << 8) | (l & kMaxLane); }
};

struct SegmentInfo {
	U128 startUs;
	U128 endUs;
	U128 noteCount;
	U128 logicalBytes;
	U128 innerBytes;
	uint64_t payloadBytes = 0;
	uint32_t outerRuns = 0;
	uint32_t checksum = 0;
};

struct ChartInfo {
	U128 totalNotes;
	U128 logicalBytes;
	uint64_t segmentCount = 0;
	uint64_t physicalBytes = 0;
	uint32_t laneCount = 0;
	uint32_t typeCount = 0;
	uint32_t indexCount = 0;
	uint32_t innerRunMax = kInnerRunMax;
	uint32_t segmentRunMax = kDefaultSegmentRunMax;
};

struct SegmentRun {
	uint64_t repeat = 0;
	uint32_t count = 0;
	uint64_t deltaUs = 0;
	uint64_t durUs = 0;
};

struct StreamRun {
	uint64_t repeat = 0;
	uint32_t count = 0;
	uint64_t deltaUs = 0;
	uint64_t durUs = 0;
	U128 notes;
	U128 startIndex;
	U128 firstPosUs;
	U128 lastPosUs;
};

struct NoteRunSpec {
	uint32_t lane = 0;
	uint32_t type = 0;
	uint32_t index = 0;
	U128 firstUs;
	uint64_t deltaUs = 0;
	uint64_t durUs = 0;
	uint64_t count = 0;
};

struct CountedNote {
	Note note;
	uint64_t extra = 0;
};

struct EncodeOptions {
	uint32_t segmentRunMax = kDefaultSegmentRunMax;
};

struct OuterRun {
	uint64_t repeat = 1;
	uint32_t count = 0;
	uint64_t deltaUs = 0;
	uint64_t durUs = 0;
};

class SegmentBuilder {
public:
	bool appendRun(const U128& firstUs, uint64_t deltaUs, uint64_t durUs, uint64_t count);
	bool appendNote(const U128& posUs, uint64_t durUs);
	bool finish(std::vector<uint8_t>& out) const;
	void reset();
	bool started() const { return started_; }
	size_t outerRunCount() const { return runs_.size(); }
	U128 startUs() const { return startUs_; }
	U128 lastPos() const { return lastPos_; }
	U128 noteCount() const { return noteCount_; }
	bool loadState(const SegmentInfo& info, const std::vector<SegmentRun>& runs, uint32_t innerRunMax);

private:
	bool appendChunks(uint64_t count, uint64_t deltaUs, uint64_t durUs);
	bool started_ = false;
	U128 startUs_;
	U128 lastPos_;
	U128 noteCount_;
	std::vector<OuterRun> runs_;
};

struct LeafKey {
	uint32_t lane = 0;
	uint32_t type = 0;
	uint32_t index = 0;

	bool operator<(const LeafKey& o) const {
		if (lane != o.lane) return lane < o.lane;
		if (type != o.type) return type < o.type;
		return index < o.index;
	}
};

struct LeafState {
	U128 lastPos;
	U128 noteCount;
	uint32_t lane = 0;
	uint32_t type = 0;
	uint32_t index = 0;
	SegmentBuilder current;
	std::vector<std::vector<uint8_t>> finished;
};

class ChartBuilder {
public:
	explicit ChartBuilder(const EncodeOptions& options = EncodeOptions());
	bool appendRun(const NoteRunSpec& spec);
	bool appendNote(uint32_t lane, uint32_t type, uint32_t index, const U128& posUs, uint64_t durUs);
	bool writeDir(const std::string& root) const;
	bool buildEntries(std::map<std::string, std::vector<uint8_t>>& entries) const;
	U128 totalNotes() const;
	uint64_t segmentCount() const;

private:
	uint32_t segmentRunMax_;
	std::map<LeafKey, LeafState> leaves_;
};

bool decodeSegmentRuns(const uint8_t* data, size_t size, std::vector<SegmentRun>& runs, SegmentInfo* info = nullptr);
bool summarizeSegment(const uint8_t* data, size_t size, SegmentInfo& info);
bool streamSegmentRuns(const uint8_t* data, size_t size, const std::function<bool(const StreamRun&)>& cb, SegmentInfo* info = nullptr);
bool decodeSegment(const uint8_t* data, size_t size, std::vector<Note>& out, uint64_t maxNotes = (std::numeric_limits<uint64_t>::max)(), SegmentInfo* info = nullptr);
bool appendRunToSegment(std::vector<uint8_t>& segmentBytes, const U128& firstUs, uint64_t deltaUs, uint64_t durUs, uint64_t count);
bool encodeChartDir(const std::string& root, const std::vector<Note>& notes, const EncodeOptions& options = EncodeOptions());
bool encodeRunsToDir(const std::string& root, const std::vector<NoteRunSpec>& runs, const EncodeOptions& options = EncodeOptions());
bool inspectChartDir(const std::string& root, ChartInfo& info);
bool decodeChartDir(const std::string& root, std::vector<Note>& out, uint64_t maxNotes = kMaterializeDefault, ChartInfo* infoOut = nullptr);
bool encodeChartBytes(const std::vector<Note>& notes, const EncodeOptions& options, std::vector<uint8_t>& out);
bool encodeChartBytesCounted(const std::vector<CountedNote>& notes, const EncodeOptions& options, std::vector<uint8_t>& out);
bool encodeChartFile(const std::string& path, const std::vector<Note>& notes, const EncodeOptions& options = EncodeOptions());
bool encodeRunsToFile(const std::string& path, const std::vector<NoteRunSpec>& runs, const EncodeOptions& options = EncodeOptions());
bool inspectChartFile(const std::string& path, ChartInfo& info);
bool decodeChartFile(const std::string& path, std::vector<Note>& out, uint64_t maxNotes = kMaterializeDefault, ChartInfo* infoOut = nullptr);
bool decodeChartFileCounted(const std::string& path, std::vector<Note>& out, std::vector<uint64_t>& extras, uint64_t compactThreshold = kCompactStackThreshold, uint64_t maxMaterialize = kMaterializeDefault, ChartInfo* infoOut = nullptr);
bool appendRunToChartDir(const std::string& root, const NoteRunSpec& spec);
bool appendRunToChartFile(const std::string& path, const NoteRunSpec& spec);
bool readZipEntries(const uint8_t* data, size_t size, std::map<std::string, std::vector<uint8_t>>& entries);
bool writeZipEntries(const std::map<std::string, std::vector<uint8_t>>& entries, std::vector<uint8_t>& out);

}

#endif
