#ifndef NOTE_SOA_H
#define NOTE_SOA_H

#include <cstdint>
#include <cstddef>

// Flat hybrid SoA note block. Every region lives in one contiguous byte array:
//   byte 0:    NoteSoaHeader (176 bytes, starts with the 512-bit magic)
//   idxStart:  bit-packed index array, idxCount elements of idxBits bits
//   typeStart: bit-packed type array, typeCount elements of typeBits bits
//   laneStart: bit-packed lane array, laneCount elements of laneBits bits
//   cmdStart:  position/duration command stream, at the end of the block
// The zero pad bytes between the last field array and cmdStart align
// cmdStart to 8 bytes. The command stream is the last region and holds
// only float64 position and duration values. There is no separate sign
// plane: the command values carry their own sign bits.
//
// packedTotals layout (highest value in the block):
//   bits  0..31: highest index value
//   bits 32..55: highest type value
//   bits 56..63: highest lane value
//
// Index, type, and lane arrays are bit-packed little-endian. Element k
// starts at bit k * width. Each width is the number of bits needed by the
// highest value in the block:
// index 0..32 bits, type 0..24 bits, lane 0..8 bits. Width 0 means every
// value is zero and the array has zero bytes.
//
// The command stream at cmdStart is a sequence of float64 values. Every
// note starts with its position magnitude. If that stored float64 has its
// sign bit set, a float64 duration follows immediately. A clear sign bit
// means a tap with duration 0.0. The sign of the following duration float
// carries the original position sign: positive duration = positive
// position, negative duration = negative position. A negative tap stores
// a following negative-zero duration (-0.0) as the sign carrier. This
// keeps negative positions exact without a separate element.
//
// All *Start values are byte offsets from the block base. idxCount,
// typeCount, and laneCount are the element counts of the index, type, and
// lane arrays. cmdLength and blockBytes are byte lengths.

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
	uint64_t cmdStart;
	uint64_t cmdLength;
	uint64_t blockBytes;
	uint32_t idxBits;
	uint32_t typeBits;
	uint32_t laneBits;
	uint32_t reserved;
};

static_assert(sizeof(NoteSoaHeader) == 176, "NoteSoaHeader must be 176 bytes");
static_assert(offsetof(NoteSoaHeader, startNote) == 64, "NoteSoaHeader layout");
static_assert(offsetof(NoteSoaHeader, packedTotals) == 80, "NoteSoaHeader layout");
static_assert(offsetof(NoteSoaHeader, idxStart) == 88, "NoteSoaHeader layout");
static_assert(offsetof(NoteSoaHeader, typeStart) == 104, "NoteSoaHeader layout");
static_assert(offsetof(NoteSoaHeader, laneStart) == 120, "NoteSoaHeader layout");
static_assert(offsetof(NoteSoaHeader, cmdStart) == 136, "NoteSoaHeader layout");
static_assert(offsetof(NoteSoaHeader, blockBytes) == 152, "NoteSoaHeader layout");
static_assert(offsetof(NoteSoaHeader, idxBits) == 160, "NoteSoaHeader layout");

static inline uint32_t noteSoaReadBits(const uint8_t* base, uint64_t element, uint32_t bits) {
	if (bits == 0 || !base) return 0;
	const uint64_t bitPos = element * (uint64_t)bits;
	const uint32_t shift = (uint32_t)(bitPos & 7u);
	const uint8_t* p = base + (bitPos >> 3);
	const uint32_t span = shift + bits;
	if (bits <= 8u) {
		uint32_t w = p[0];
		if (span > 8u) w |= (uint32_t)p[1] << 8;
		return (w >> shift) & ((1u << bits) - 1u);
	}
	if (bits <= 16u) {
		uint32_t w = (uint32_t)p[0] | ((uint32_t)p[1] << 8);
		if (span > 16u) w |= (uint32_t)p[2] << 16;
		return (w >> shift) & ((1u << bits) - 1u);
	}
	uint64_t w = (uint64_t)p[0] | ((uint64_t)p[1] << 8) | ((uint64_t)p[2] << 16);
	if (span > 24u) w |= (uint64_t)p[3] << 24;
	if (span > 32u) w |= (uint64_t)p[4] << 32;
	const uint64_t mask = bits >= 32u ? 0xFFFFFFFFull : ((1ull << bits) - 1ull);
	return (uint32_t)((w >> shift) & mask);
}

#endif
