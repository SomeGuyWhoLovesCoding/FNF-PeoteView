#ifndef NOTE_SOA_H
#define NOTE_SOA_H

#include <cstdint>
#include <cstddef>
#include <cstring>

// Structure SoA note block in one flat array.
//
// Header (128 bytes):
//   0:   NoteSoaHeader (magic at 0, packedCounts at 64, then metadata)
//   128: directory pairs: index structures, type structures, lane structures
//        each pair is { startElem, lenNotes }; startElem is a uint64 element
//        index from the block base; lenNotes is the number of notes in the
//        structure range.
//   order: bit-packed original relative note index for each note in
//          leaf-structure order; width = orderBits (0..18 bits).
//   data:  leaf structures in ascending (lane, type, index) order. Each leaf
//          starts with one packed kind word (index<<32 | type<<8 | lane), then
//          its float64 command stream: position magnitude, followed by a
//          float64 duration when the position sign bit is 1. The duration
//          sign carries the original position sign; a negative tap stores a
//          following -0.0 carrier.
//
// packedCounts packs the structure counts like a kind word:
//   bits 32..63: index structure count (leaf count)
//   bits  8..31: type structure count ((lane,type) node count)
//   bits  0..7:  lane structure count
//
// Index/type/lane values use their full 32/24/8 bit fields inside kind words.
// The original relative note index array keeps exact note order for the
// NoteSpawner and bound-note lookup after grouping notes into structures.

static constexpr size_t kNoteSoaMagicBytes = 64;

static constexpr uint8_t kNoteSoaMagic[64] = {
	'F', 'V', 'C', '6', 'S', 'O', 'A', 'C', 'M', 'D', 'v', '2', 0, 0, 0, 0,
	0x9E, 0x37, 0x79, 0xB9, 0x7F, 0x4A, 0x7C, 0x15, 0xF3, 0x9C, 0xC0, 0xB8, 0x1F, 0x2A, 0xA7, 0x5C,
	0x8D, 0x1B, 0xE4, 0x5F, 0x6A, 0xC2, 0x90, 0x3D, 0x4E, 0x77, 0xA8, 0x02, 0xB6, 0x5D, 0x13, 0xF9,
	0x21, 0x6C, 0xD4, 0x88, 0x0B, 0xE3, 0x51, 0xA0, 0x7E, 0xC9, 0x34, 0xDF, 0x96, 0x42, 0x6B, 0x08
};

struct NoteSoaHeader {
	uint8_t magic[kNoteSoaMagicBytes];
	uint64_t packedCounts;
	uint64_t startNote;
	uint64_t noteCount;
	uint64_t dirStart;
	uint64_t orderStart;
	uint32_t orderBits;
	uint32_t reserved;
	uint64_t dataStart;
	uint64_t blockBytes;
};

static_assert(sizeof(NoteSoaHeader) == 128, "NoteSoaHeader must be 128 bytes");
static_assert(offsetof(NoteSoaHeader, packedCounts) == 64, "NoteSoaHeader layout");
static_assert(offsetof(NoteSoaHeader, startNote) == 72, "NoteSoaHeader layout");
static_assert(offsetof(NoteSoaHeader, noteCount) == 80, "NoteSoaHeader layout");
static_assert(offsetof(NoteSoaHeader, dirStart) == 88, "NoteSoaHeader layout");
static_assert(offsetof(NoteSoaHeader, orderStart) == 96, "NoteSoaHeader layout");
static_assert(offsetof(NoteSoaHeader, orderBits) == 104, "NoteSoaHeader layout");
static_assert(offsetof(NoteSoaHeader, dataStart) == 112, "NoteSoaHeader layout");
static_assert(offsetof(NoteSoaHeader, blockBytes) == 120, "NoteSoaHeader layout");

static inline uint64_t noteSoaPackCounts(uint64_t indexCount, uint64_t typeCount, uint64_t laneCount) {
	return ((indexCount & 0xFFFFFFFFull) << 32)
		| ((typeCount & 0xFFFFFFull) << 8)
		| (laneCount & 0xFFull);
}

static inline uint64_t noteSoaElemU64(const void* base, uint64_t elem) {
	uint64_t v = 0;
	std::memcpy(&v, reinterpret_cast<const uint8_t*>(base) + elem * 8u, 8);
	return v;
}

static inline double noteSoaElemDouble(const void* base, uint64_t elem) {
	double v = 0.0;
	std::memcpy(&v, reinterpret_cast<const uint8_t*>(base) + elem * 8u, 8);
	return v;
}

static inline uint32_t noteSoaKindIdx(const void* base, uint64_t elem) {
	return (uint32_t)(noteSoaElemU64(base, elem) >> 32);
}

static inline uint32_t noteSoaKindType(const void* base, uint64_t elem) {
	return (uint32_t)((noteSoaElemU64(base, elem) >> 8) & 0xFFFFFFu);
}

static inline uint32_t noteSoaKindLane(const void* base, uint64_t elem) {
	return (uint32_t)(noteSoaElemU64(base, elem) & 0xFFu);
}

static inline uint64_t noteSoaDirStartElem(const void* base, uint64_t pair) {
	uint64_t v = 0;
	std::memcpy(&v, reinterpret_cast<const uint8_t*>(base) + sizeof(NoteSoaHeader) + pair * 16u, 8);
	return v;
}

static inline uint64_t noteSoaDirLen(const void* base, uint64_t pair) {
	uint64_t v = 0;
	std::memcpy(&v, reinterpret_cast<const uint8_t*>(base) + sizeof(NoteSoaHeader) + pair * 16u + 8u, 8);
	return v;
}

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
