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
static constexpr uint32_t kVersion = 14;
static constexpr uint32_t kHeaderBytes = 40;
static constexpr uint32_t kShardHeaderBytes = 16;
static constexpr uint32_t kNoteBytes = 24;
static constexpr uint32_t kShardEntryBytes = 16;

static constexpr uint32_t kHeaderMagicOffset = 0;
static constexpr uint32_t kHeaderVersionOffset = 4;
static constexpr uint32_t kHeaderTotalBytesOffset = 8;
static constexpr uint32_t kHeaderNoteCountOffset = 16;
static constexpr uint32_t kHeaderShardCountOffset = 24;
static constexpr uint32_t kHeaderShardTableOffset = 32;

static constexpr uint32_t kMaxLane = 0xFFu;
static constexpr uint32_t kMaxType = 0xFFFFFFu;
static constexpr uint64_t kMaxExactSecond = 9007199254740992ull;

struct Note {
	double pos = 0.0;
	double dur = 0.0;
	uint32_t idx = 0;
	uint32_t kindLo = 0;

	uint32_t lane() const { return kindLo & 0xFFu; }
	uint32_t type() const { return kindLo >> 8; }
	void setKind(uint32_t t, uint32_t l) { kindLo = ((t & kMaxType) << 8) | (l & kMaxLane); }
};
static_assert(sizeof(Note) == 24, "Note size");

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

bool parseFile(const uint8_t* data, size_t size, uint32_t& shardCount, uint64_t& noteCount);
bool encodeFile(const std::vector<Note>& in, std::vector<uint8_t>& out);
bool decodeFile(const uint8_t* data, size_t size, std::vector<Note>& out);

}

#endif
