#ifndef CHART_FORMAT_H
#define CHART_FORMAT_H

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <cmath>
#include <vector>
#include <algorithm>

namespace fvc8 {

static constexpr char kMagic[4] = { 'F', 'V', 'C', '8' };
static constexpr uint16_t kVersion = 9;
static constexpr size_t kShardNoteBudget = 4096;
static constexpr uint32_t kHeaderBytes = 48;
static constexpr uint32_t kDirEntryBytes = 48;
static constexpr uint32_t kShardHeaderBytes = 24;
static constexpr uint32_t kShardMarkerBytes = 8;
static constexpr uint32_t kNoteBytes = 24;
static constexpr uint32_t kShardPrefixBytes = kShardHeaderBytes + kShardMarkerBytes;

static constexpr uint64_t kInfBits = 0x7FF0000000000000ull;
static constexpr uint64_t kShardMarker = 0x7FF0000000000001ull;

static constexpr uint32_t kMaxLane = 0xFFu;
static constexpr uint32_t kMaxType = 0xFFFFFFu;

struct Note {
	double pos = 0.0;
	double dur = 0.0;
	uint32_t idx = 0;
	uint32_t kindLo = 0;

	uint32_t lane() const { return kindLo & 0xFFu; }
	uint32_t type() const { return kindLo >> 8; }
	void setKind(uint32_t t, uint32_t l) { kindLo = ((t & kMaxType) << 8) | (l & kMaxLane); }
};
static_assert(sizeof(Note) == kNoteBytes, "Note must stay 24 bytes");
static_assert(offsetof(Note, pos) == 0, "Note pos offset");
static_assert(offsetof(Note, dur) == 8, "Note dur offset");
static_assert(offsetof(Note, idx) == 16, "Note idx offset");
static_assert(offsetof(Note, kindLo) == 20, "Note kindLo offset");

struct ShardStats {
	uint32_t noteCount = 0;
	double firstPos = 0.0;
	double lastPos = 0.0;
};
static inline uint64_t shardPayloadBytes(uint64_t noteCount) {
	return (uint64_t)kShardPrefixBytes + noteCount * (uint64_t)kNoteBytes;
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
