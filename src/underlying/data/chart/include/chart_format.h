#ifndef CHART_FORMAT_H
#define CHART_FORMAT_H

#include <cstdint>
#include <cstring>
#include <cmath>
#include <vector>
#include <algorithm>

namespace fvc8 {

static constexpr char kMagic[4] = { 'F', 'V', 'C', '8' };
static constexpr uint16_t kVersion = 8;
static constexpr size_t kShardNoteBudget = 4096;
static constexpr uint32_t kHeaderBytes = 48;
static constexpr uint32_t kDirEntryBytes = 48;
static constexpr uint32_t kShardHeaderBytes = 40;
static constexpr uint32_t kMarkerPadElems = 1u;
static constexpr uint32_t kMarkerSlotElems = 1u + kMarkerPadElems;
static constexpr uint32_t kFixedMarkerElems = 2u * kMarkerSlotElems;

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
	double firstPos = 0.0;
	double lastPos = 0.0;
};
static inline uint32_t noteElemCount(const ShardStats& st) {
	return st.noteCount * 2u;
}
static inline uint64_t shardElemCount(uint64_t incrementCount, uint64_t noteCount) {
	return (uint64_t)kFixedMarkerElems + (uint64_t)incrementCount * (uint64_t)kMarkerSlotElems + 2ull * noteCount;
}
static inline uint32_t partElemCount(const ShardStats& st, uint32_t part) {
	return part == kPositionPart
		? (uint32_t)(shardElemCount(st.incrementCount, st.noteCount) - (uint64_t)st.noteCount - (uint64_t)kMarkerSlotElems)
		: (uint32_t)((uint64_t)kMarkerSlotElems + (uint64_t)st.noteCount);
}
static inline uint32_t partStartElem(const ShardStats& st, uint32_t part) {
	return part == kPositionPart ? 0u : partElemCount(st, kPositionPart);
}
static inline const uint8_t* partData(const uint8_t* shard, const ShardStats& st, uint32_t part) {
	return shard + kShardHeaderBytes + (size_t)partStartElem(st, part) * 8u;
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
bool parseFile(const uint8_t* data, size_t size, uint32_t& shardCount, uint64_t& totalNotes);
bool dirEntryAt(const uint8_t* data, size_t size, uint32_t idx, DirEntry& out);

bool encodeShard(const Note* notes, size_t count, std::vector<uint8_t>& out,
		ShardStats* statsOut = nullptr);
bool encodeFile(const std::vector<Note>& in, std::vector<uint8_t>& out);
bool decodeShard(const uint8_t* data, size_t size, std::vector<Note>& out,
		ShardStats* statsOut = nullptr);
bool decodeFile(const uint8_t* data, size_t size, std::vector<Note>& out);

}

#endif
