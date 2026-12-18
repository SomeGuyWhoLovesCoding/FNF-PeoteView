#ifndef NOTE_SOA_H
#define NOTE_SOA_H

#include <cstdint>
#include <cstddef>

// Flat note block. Every region lives in one contiguous byte array:
//   byte 0:    NoteSoaHeader (192 bytes, starts with the 512-bit magic)
//   idxStart:  compact index array, idxCount elements of idxWidth bytes
//   typeStart: compact type array, typeCount elements of typeWidth bytes
//   laneStart: compact lane array, laneCount elements of laneWidth bytes
//   negStart:  optional 1-bit negative-position plane, negLength bytes
//   cmdStart:  position/duration command stream, at the end of the block
// The zero pad bytes between the last field region and cmdStart align
// cmdStart to 8 bytes. The command stream is the last region and holds
// only float64 position and duration values.
//
// packedTotals layout (highest value in the block):
//   bits  0..31: highest index value
//   bits 32..55: highest type value
//   bits 56..63: highest lane value
//
// Index, type, and lane arrays are byte-packed little-endian. Each element
// uses the smallest byte width that holds the highest value in the block:
// index 0..4 bytes, type 0..3 bytes, lane 0..1 bytes. Width 0 means every
// value is zero and the array has zero bytes.
//
// The command stream at cmdStart is a sequence of float64 values. Every
// note starts with its position magnitude. If that stored float64 has its
// sign bit set, a float64 duration follows. A clear sign bit means a tap
// with duration 0.0. The sign of the original position is kept in the
// optional 1-bit-per-note negBits plane when the block contains negative
// positions (or -0.0).
//
// All *Start values are byte offsets from the block base. idxCount,
// typeCount, and laneCount are the element counts of the index, type, and
// lane arrays. All *Length values are byte lengths. negStart is 0 when
// negLength is 0.

static constexpr size_t kNoteSoaMagicBytes = 64;

static constexpr uint8_t kNoteSoaMagic[64] = {
	'F', 'V', 'C', '6', 'S', 'O', 'A', 'C', 'M', 'D', 'v', '1', 0, 0, 0, 0,
	0x9E, 0x37, 0x79, 0xB9, 0x7F, 0x4A, 0x7C, 0x15, 0xF3, 0x9C, 0xC0, 0xB8, 0x1F, 0x2A, 0xA7, 0x5C,
	0x8D, 0x1B, 0xE4, 0x5F, 0x6A, 0xC2, 0x90, 0x3D, 0x4E, 0x77, 0xA8, 0x02, 0xB6, 0x5D, 0x13, 0xF9,
	0x21, 0x6C, 0xD4, 0x88, 0x0B, 0xE3, 0x51, 0xA0, 0x7E, 0xC9, 0x34, 0xDF, 0x96, 0x42, 0x6B, 0x08
};

struct NoteSoaHeader {
	uint8_t magic[kNoteSoaMagicBytes];
	uint64_t startNote;
	uint64_t noteCount;
	uint64_t packedTotals;
	uint64_t idxStart;
	uint64_t idxCount;
	uint64_t typeStart;
	uint64_t typeCount;
	uint64_t laneStart;
	uint64_t laneCount;
	uint64_t negStart;
	uint64_t negLength;
	uint64_t cmdStart;
	uint64_t cmdLength;
	uint64_t blockBytes;
	uint32_t idxWidth;
	uint32_t typeWidth;
	uint32_t laneWidth;
	uint32_t reserved;
};

static_assert(sizeof(NoteSoaHeader) == 192, "NoteSoaHeader must be 192 bytes");
static_assert(offsetof(NoteSoaHeader, startNote) == 64, "NoteSoaHeader layout");
static_assert(offsetof(NoteSoaHeader, packedTotals) == 80, "NoteSoaHeader layout");
static_assert(offsetof(NoteSoaHeader, idxStart) == 88, "NoteSoaHeader layout");
static_assert(offsetof(NoteSoaHeader, typeStart) == 104, "NoteSoaHeader layout");
static_assert(offsetof(NoteSoaHeader, laneStart) == 120, "NoteSoaHeader layout");
static_assert(offsetof(NoteSoaHeader, negStart) == 136, "NoteSoaHeader layout");
static_assert(offsetof(NoteSoaHeader, cmdStart) == 152, "NoteSoaHeader layout");
static_assert(offsetof(NoteSoaHeader, blockBytes) == 168, "NoteSoaHeader layout");
static_assert(offsetof(NoteSoaHeader, idxWidth) == 176, "NoteSoaHeader layout");

#endif
