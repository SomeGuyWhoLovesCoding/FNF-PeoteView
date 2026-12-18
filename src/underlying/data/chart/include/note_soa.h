#ifndef NOTE_SOA_H
#define NOTE_SOA_H

#include <cstdint>
#include <cstddef>

// Flat structure-of-arrays note block header. The block starts at offset 0
// with this header, followed by aligned contiguous arrays:
//   pos:  float64[noteCount]
//   dur:  float64[noteCount] when flag kNoteSoaFlagDuration is set
//   idx:  uint32[noteCount]
//   type: uint32[noteCount]
//   lane: uint8[noteCount]
// start offsets are byte offsets from the block base; startNote is the first
// global chart note index covered by the block.
// firstValue is a float64 whose sign bit reserves duration inclusion:
//   sign bit 1 (-1.0): duration array is present
//   sign bit 0 (+1.0): duration array is absent
// The remaining header fields list all array start indexes so a caller can
// form typed flat-array views without extra lookups.
struct NoteSoaHeader {
	double firstValue;
	uint32_t noteCount;
	uint32_t flags;
	uint64_t startNote;
	uint32_t posStart;
	uint32_t durStart;
	uint32_t idxStart;
	uint32_t typeStart;
	uint32_t laneStart;
	uint32_t blockBytes;
};

static_assert(sizeof(NoteSoaHeader) == 48, "NoteSoaHeader must be tightly packed");
static_assert(offsetof(NoteSoaHeader, posStart) == 24, "NoteSoaHeader layout");
static_assert(offsetof(NoteSoaHeader, blockBytes) == 44, "NoteSoaHeader layout");

static constexpr uint32_t kNoteSoaFlagDuration = 1u;

#endif
