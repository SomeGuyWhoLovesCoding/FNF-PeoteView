#ifndef CHART_FORMAT_H
#define CHART_FORMAT_H

#include <cstddef>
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

bool parseFile(const uint8_t* data, size_t size, uint32_t& shardCount, uint64_t& noteCount);
bool encodeFile(const std::vector<Note>& in, std::vector<uint8_t>& out);
bool decodeFile(const uint8_t* data, size_t size, std::vector<Note>& out);

}

#endif
