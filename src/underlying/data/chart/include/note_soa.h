#ifndef NOTE_SOA_H
#define NOTE_SOA_H

#include <cstdint>
#include <cstddef>
#include <cstring>

// Flat command-stream note block. One array only; no header or directory.
//
// Every element is one 64-bit slot in a double array. Command slots are quiet
// NaNs tagged by their top 16 bits and carry a signed 32-bit delta in their
// low 32 bits:
//   LANEINC  adds delta to the current lane
//   TYPEINC  adds delta to the current type
//   INDEXINC adds delta to the current index
// Each prepared block starts with lane=0, type=0, index=0.
//
// A non-command slot is a position. A positive sign means a tap (duration 0).
// A negative sign means the next slot is a duration, and that duration's sign
// carries the original position sign. A negative tap stores a -0.0 duration
// carrier. Taps therefore take one slot (8 bytes) and sustains take two slots
// (16 bytes); command slots appear only when a field changes.

static constexpr uint64_t kNoteSoaTagMask = 0xFFFF000000000000ull;
static constexpr uint64_t kNoteSoaTagLaneInc = 0x7FF9000000000000ull;
static constexpr uint64_t kNoteSoaTagTypeInc = 0x7FFA000000000000ull;
static constexpr uint64_t kNoteSoaTagIndexInc = 0x7FFB000000000000ull;

enum NoteSoaCmdKind : uint32_t {
	kNoteSoaCmdNone = 0,
	kNoteSoaCmdLaneInc = 1,
	kNoteSoaCmdTypeInc = 2,
	kNoteSoaCmdIndexInc = 3
};

static inline uint64_t noteSoaBits(double v) {
	uint64_t b = 0;
	std::memcpy(&b, &v, 8);
	return b;
}

static inline double noteSoaDouble(uint64_t b) {
	double v = 0.0;
	std::memcpy(&v, &b, 8);
	return v;
}

static inline bool noteSoaIsNeg(double v) {
	return (noteSoaBits(v) >> 63) != 0;
}

static inline uint32_t noteSoaCmdKindBits(uint64_t bits) {
	const uint64_t tag = bits & kNoteSoaTagMask;
	if (tag == kNoteSoaTagLaneInc) return kNoteSoaCmdLaneInc;
	if (tag == kNoteSoaTagTypeInc) return kNoteSoaCmdTypeInc;
	if (tag == kNoteSoaTagIndexInc) return kNoteSoaCmdIndexInc;
	return kNoteSoaCmdNone;
}

static inline uint32_t noteSoaCmdKind(double v) {
	return noteSoaCmdKindBits(noteSoaBits(v));
}

static inline int32_t noteSoaSigned32(uint32_t u) {
	return u <= 0x7FFFFFFFu ? (int32_t)u : (int32_t)((int64_t)u - 0x100000000LL);
}

static inline int32_t noteSoaAdd32(int32_t a, int32_t b) {
	return noteSoaSigned32((uint32_t)a + (uint32_t)b);
}

static inline int32_t noteSoaDelta32(uint32_t to, uint32_t from) {
	return noteSoaSigned32(to - from);
}

static inline uint64_t noteSoaIncBits(uint64_t tag, int32_t delta) {
	return tag | (uint64_t)(uint32_t)delta;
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

static inline int32_t noteSoaCmdKindAt(const void* base, uint64_t elem) {
	return (int32_t)noteSoaCmdKindBits(noteSoaElemU64(base, elem));
}

static inline int32_t noteSoaCmdDeltaAt(const void* base, uint64_t elem) {
	return noteSoaSigned32((uint32_t)noteSoaElemU64(base, elem));
}

struct NoteSoaNote {
	double pos = 0.0;
	double dur = 0.0;
	uint32_t idx = 0;
	uint32_t type = 0;
	uint32_t lane = 0;
};

struct NoteSoaReader {
	const double* elems = nullptr;
	uint64_t elemCount = 0;
	uint64_t at = 0;
	uint64_t commands = 0;
	uint32_t lane = 0;
	uint32_t type = 0;
	uint32_t idx = 0;
	bool ok = true;

	void reset(const double* data, uint64_t count) {
		elems = data;
		elemCount = count;
		at = 0;
		commands = 0;
		lane = 0;
		type = 0;
		idx = 0;
		ok = true;
	}

	bool next(NoteSoaNote& out) {
		if (!ok || !elems) {
			ok = false;
			return false;
		}
		for (;;) {
			if (at >= elemCount) {
				ok = false;
				return false;
			}
			const uint64_t bits = noteSoaBits(elems[at]);
			const uint32_t kind = noteSoaCmdKindBits(bits);
			if (kind == kNoteSoaCmdNone) break;
			const int32_t delta = noteSoaSigned32((uint32_t)bits);
			if (kind == kNoteSoaCmdLaneInc) {
				lane = (uint32_t)noteSoaAdd32((int32_t)lane, delta);
				if (lane > 0xFFu) {
					ok = false;
					return false;
				}
			} else if (kind == kNoteSoaCmdTypeInc) {
				type = (uint32_t)noteSoaAdd32((int32_t)type, delta);
				if (type > 0xFFFFFFu) {
					ok = false;
					return false;
				}
			} else {
				idx = (uint32_t)noteSoaAdd32((int32_t)idx, delta);
			}
			++commands;
			++at;
		}
		const uint64_t rawBits = noteSoaBits(elems[at++]);
		const bool neg = (rawBits >> 63) != 0;
		const double mag = noteSoaDouble(rawBits & 0x7FFFFFFFFFFFFFFFull);
		double pos = mag;
		double dur = 0.0;
		if (neg) {
			if (at >= elemCount) {
				ok = false;
				return false;
			}
			const uint64_t durBits = noteSoaBits(elems[at++]);
			const bool durNeg = (durBits >> 63) != 0;
			const double durMag = noteSoaDouble(durBits & 0x7FFFFFFFFFFFFFFFull);
			if (durNeg) {
				pos = -mag;
				dur = durMag;
			} else {
				dur = durMag;
			}
		}
		out.pos = pos;
		out.dur = dur;
		out.idx = idx;
		out.type = type;
		out.lane = lane;
		return true;
	}
};

#endif
