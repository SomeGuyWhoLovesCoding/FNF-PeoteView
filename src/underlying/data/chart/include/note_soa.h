#ifndef NOTE_SOA_H
#define NOTE_SOA_H

#include <cstdint>
#include <cstddef>
#include <cstring>
#include <cmath>
#include <vector>
#include <unordered_map>
#if defined(_M_X64) || defined(_M_IX86) || defined(__SSE2__)
#define NOTE_SOA_HAVE_SSE2 1
#include <emmintrin.h>
#endif

// Flat slab-command note block. One array only; no header or directory.
//
// Every element is one 64-bit slot in a double array. Command slots are quiet
// NaNs tagged by their top 16 bits. Bits 32..47 hold a 16-bit duration mask for
// the next notes, and bits 0..31 hold a signed delta:
//   LANEINC  adds delta to the current lane
//   TYPEINC  adds delta to the current type
//   INDEXINC adds delta to the current index
//   DURMASK  adds no field delta; only supplies the next 16 duration bits
//   ORDER    marks an inline-ordered block (fallback for unsorted/tie-conflict input)
//   RANGE    holds a range-coded note value block of 8..256 notes
// Each prepared block starts with lane=0, type=0, index=0.
//
// Normal blocks are field slabs in first-appearance order (or sorted
// lane/type/index order when that is needed to match equal-position ties): one
// LANEINC/TYPEINC/INDEXINC run announces a slab's fields, then that slab's note
// values follow. The reader merges the sorted slabs by position, breaking
// equal-position ties by slab order, so the original chart order comes back. A
// tie order that cannot merge cleanly falls back to the inline command stream,
// where a field change starts the next note immediately; that stream always
// carries an ORDER marker when its slab keys are unique, otherwise repeated
// slab keys select inline order.
//
// A slab with fewer than 8 notes keeps the raw layout: one raw 64-bit position
// slot per note, plus one raw 64-bit duration slot when the mask bit is set.
// Bit k of a command's duration mask says whether note k after that command
// (k = 0..15) has a duration slot. Notes without a field change continue to
// consume the active mask. If a duration is needed after those 16 notes, a
// DURMASK command refreshes the mask before that note.
//
// Slabs with 8 or more notes can replace their raw values with RANGE blocks.
// The encoder uses 256-note blocks when the current slice has at least 1024
// notes, and 128-note blocks otherwise. RANGE commands are independent of
// LANEINC/TYPEINC/INDEXINC: they only carry note positions and durations.
// For a RANGE command, bits 0..7 of the low 32 bits hold noteCount-1 (8..256
// notes, or a short tail block), bits 8..15 and 24..31 hold the 16-bit count
// of following 64-bit payload slots (high byte zero in older files), and
// bits 16..23 hold flags (bit 0: payload starts with a duration bitmap and
// raw duration slots; bit 1: positions use exact 1e-13 tick deltas, otherwise
// they use 64-bit double-key deltas). The payload slots are opaque
// little-endian bytes.
//
// RANGE payload position values form a delta stream. In key mode the key is
// the IEEE-754 double bit pattern mapped monotonically to unsigned order;
// deltas are modulo-2^64 exact differences. In tick mode each position is an
// exact 1e-13 tick and deltas are nonnegative tick gaps. In both modes every
// bit pattern, including negative positions and -0.0, is restored
// bit-for-bit. Each block stores a static palette of its distinct deltas and
// range-codes the palette symbols with a fast byte-rANS range coder. Palette,
// count, and rANS state tables are rebuilt per block from its header bytes.

static constexpr uint64_t kNoteSoaTagMask = 0xFFFF000000000000ull;
static constexpr uint64_t kNoteSoaTagLaneInc = 0x7FF9000000000000ull;
static constexpr uint64_t kNoteSoaTagTypeInc = 0x7FFA000000000000ull;
static constexpr uint64_t kNoteSoaTagIndexInc = 0x7FFB000000000000ull;
static constexpr uint64_t kNoteSoaTagDurMask = 0x7FFC000000000000ull;
static constexpr uint64_t kNoteSoaTagOrder = 0x7FFD000000000000ull;
static constexpr uint64_t kNoteSoaTagRange = 0x7FFE000000000000ull;

static constexpr uint32_t kNoteSoaRangeMinNotes = 8;
static constexpr uint32_t kNoteSoaRangeMaxNotes = 256;
static constexpr uint32_t kNoteSoaRangeChunkNotes = 256;
static constexpr uint32_t kNoteSoaRangeSmallChunkNotes = 128;
static constexpr uint64_t kNoteSoaRangeWideChunkMinSlice = 1024;

static inline uint32_t noteSoaRangeChunkForSlice(uint64_t sliceNotes) {
	return sliceNotes >= kNoteSoaRangeWideChunkMinSlice
		? kNoteSoaRangeChunkNotes : kNoteSoaRangeSmallChunkNotes;
}
static constexpr uint32_t kNoteSoaRangeRansL = 1u << 23;

enum NoteSoaCmdKind : uint32_t {
	kNoteSoaCmdNone = 0,
	kNoteSoaCmdLaneInc = 1,
	kNoteSoaCmdTypeInc = 2,
	kNoteSoaCmdIndexInc = 3,
	kNoteSoaCmdDurMask = 4,
	kNoteSoaCmdOrder = 5,
	kNoteSoaCmdRange = 6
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

static inline uint64_t noteSoaKeyFromBits(uint64_t b) {
	return (b >> 63) ? ~b : (b ^ 0x8000000000000000ull);
}

static inline uint64_t noteSoaBitsFromKey(uint64_t k) {
	return (k >> 63) ? (k ^ 0x8000000000000000ull) : ~k;
}

static inline bool noteSoaTickOfPos(double pos, int64_t& t) {
	if (!std::isfinite(pos)) return false;
	const double scaled = pos * 1e13;
	if (!(scaled >= -9.0e18 && scaled <= 9.0e18)) return false;
	const int64_t tv = (int64_t)std::llround(scaled);
	const double back = ((double)tv / 1e10) / 1000.0;
	if (noteSoaBits(back) != noteSoaBits(pos)) return false;
	t = tv;
	return true;
}

static inline double noteSoaPosOfTick(int64_t t) {
	return ((double)t / 1e10) / 1000.0;
}

static inline void noteSoaPosOfTickPair(int64_t t0, int64_t t1, double& p0, double& p1) {
#if defined(NOTE_SOA_HAVE_SSE2)
	const __m128d x = _mm_set_pd((double)t1, (double)t0);
	const __m128d y = _mm_div_pd(x, _mm_set1_pd(1e10));
	const __m128d z = _mm_div_pd(y, _mm_set1_pd(1000.0));
	double out[2];
	_mm_storeu_pd(out, z);
	p0 = out[0];
	p1 = out[1];
#else
	p0 = noteSoaPosOfTick(t0);
	p1 = noteSoaPosOfTick(t1);
#endif
}

static inline uint64_t noteSoaZigZag(int64_t v) {
	const uint64_t u = (uint64_t)v;
	return (u << 1u) ^ (0ull - (u >> 63u));
}

static inline int64_t noteSoaUnZigZag(uint64_t z) {
	const uint64_t u = (z >> 1u) ^ (0ull - (z & 1ull));
	int64_t v = 0;
	std::memcpy(&v, &u, 8);
	return v;
}

static inline uint32_t noteSoaCmdKindBits(uint64_t bits) {
	const uint64_t tag = bits & kNoteSoaTagMask;
	if (tag == kNoteSoaTagLaneInc) return kNoteSoaCmdLaneInc;
	if (tag == kNoteSoaTagTypeInc) return kNoteSoaCmdTypeInc;
	if (tag == kNoteSoaTagIndexInc) return kNoteSoaCmdIndexInc;
	if (tag == kNoteSoaTagDurMask) return kNoteSoaCmdDurMask;
	if (tag == kNoteSoaTagOrder) return kNoteSoaCmdOrder;
	if (tag == kNoteSoaTagRange) return kNoteSoaCmdRange;
	return kNoteSoaCmdNone;
}

static inline uint32_t noteSoaCmdKind(double v) {
	return noteSoaCmdKindBits(noteSoaBits(v));
}

static inline uint32_t noteSoaCmdMaskBits(uint64_t bits) {
	return (uint32_t)((bits >> 32) & 0xFFFFu);
}

static inline uint32_t noteSoaCmdMask(double v) {
	return noteSoaCmdMaskBits(noteSoaBits(v));
}

static inline uint32_t noteSoaRangeCountBits(uint64_t bits) {
	return (uint32_t)(bits & 0xFFu) + 1u;
}

static inline uint32_t noteSoaRangeSlotsBits(uint64_t bits) {
	return (uint32_t)(((bits >> 8) & 0xFFu) | (((bits >> 24) & 0xFFu) << 8u));
}

static inline uint32_t noteSoaRangeFlagsBits(uint64_t bits) {
	return (uint32_t)((bits >> 16) & 0xFFu);
}

static inline uint64_t noteSoaRangeMeta(uint32_t count, uint32_t slots, uint32_t flags) {
	return (uint64_t)((count - 1u) & 0xFFu) | ((uint64_t)(slots & 0xFFu) << 8)
		| ((uint64_t)(flags & 0xFFu) << 16) | ((uint64_t)((slots >> 8) & 0xFFu) << 24);
}

static inline uint32_t noteSoaRangeScaleBits(uint32_t paletteSize) {
	if (paletteSize <= 16u) return 6u;
	if (paletteSize <= 64u) return 7u;
	return 8u;
}

static inline bool noteSoaBuildFreqs(const uint8_t* counts, uint32_t K, uint32_t totalCount,
		uint32_t scaleBits, uint16_t* freq, uint16_t* cum) {
	if (K == 0 || K > 255u || scaleBits < 5u || scaleBits > 8u) return false;
	const uint32_t M = 1u << scaleBits;
	if (M < K) return false;
	if (K == 1u) {
		if (totalCount == 0) return false;
		freq[0] = (uint16_t)M;
		cum[0] = 0;
		return true;
	}
	uint32_t sum = 0;
	for (uint32_t s = 0; s < K; ++s) {
		if (!counts || counts[s] == 0) return false;
		sum += counts[s];
		freq[s] = 1;
	}
	if (sum != totalCount) return false;
	const uint32_t rem = M - K;
	uint32_t used = 0;
	for (uint32_t s = 0; s < K; ++s) {
		const uint32_t add = (uint32_t)(((uint64_t)counts[s] * (uint64_t)rem) / (uint64_t)sum);
		freq[s] = (uint16_t)(freq[s] + add);
		used += add;
	}
	uint32_t extra = rem - used;
	for (uint32_t s = 0; s < K && extra > 0; ++s) {
		++freq[s];
		--extra;
	}
	if (extra != 0) return false;
	uint32_t acc = 0;
	for (uint32_t s = 0; s < K; ++s) {
		cum[s] = (uint16_t)acc;
		acc += freq[s];
	}
	return acc == M;
}

static inline bool noteSoaReadVarU64(const uint8_t*& p, const uint8_t* end, uint64_t& v) {
	v = 0;
	uint32_t shift = 0;
	for (int i = 0; i < 10; ++i) {
		if (p >= end) return false;
		const uint8_t b = *p++;
		if (shift == 63u && (b & 0x7Fu) > 1u) return false;
		v |= (uint64_t)(b & 0x7Fu) << shift;
		if ((b & 0x80u) == 0) return true;
		shift += 7u;
	}
	return false;
}

static inline uint32_t noteSoaReadLE32(const uint8_t* p) {
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8u)
		| ((uint32_t)p[2] << 16u) | ((uint32_t)p[3] << 24u);
}

static inline uint64_t noteSoaReadLE64(const uint8_t* p) {
	return (uint64_t)p[0] | ((uint64_t)p[1] << 8u)
		| ((uint64_t)p[2] << 16u) | ((uint64_t)p[3] << 24u)
		| ((uint64_t)p[4] << 32u) | ((uint64_t)p[5] << 40u)
		| ((uint64_t)p[6] << 48u) | ((uint64_t)p[7] << 56u);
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

static inline uint64_t noteSoaCmdBits(uint64_t tag, uint32_t mask, int32_t delta) {
	return tag | ((uint64_t)(mask & 0xFFFFu) << 32) | (uint64_t)(uint32_t)delta;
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

static inline uint32_t noteSoaCmdMaskAt(const void* base, uint64_t elem) {
	return noteSoaCmdMaskBits(noteSoaElemU64(base, elem));
}

struct NoteSoaNote {
	double pos = 0.0;
	double dur = 0.0;
	uint32_t idx = 0;
	uint32_t type = 0;
	uint32_t lane = 0;
};

struct NoteSoaReader {
	struct Slab {
		uint32_t lane = 0;
		uint32_t type = 0;
		uint32_t idx = 0;
		uint32_t begin = 0;
		uint32_t end = 0;
	};
	struct Entry {
		double pos = 0.0;
		double dur = 0.0;
	};
	struct HeapNode {
		double pos = 0.0;
		uint32_t slab = 0;
		uint32_t entry = 0;
	};

	const double* elems = nullptr;
	uint64_t elemCount = 0;
	uint64_t at = 0;
	uint64_t commands = 0;
	uint64_t masks = 0;
	uint64_t ranges = 0;
	bool ok = true;

	std::vector<Slab> slabs_;
	std::vector<Entry> entries_;
	std::vector<HeapNode> heap_;
	bool parsed_ = false;
	bool inlineMode_ = false;
	bool singleSlab_ = false;
	uint64_t emitted_ = 0;
	uint64_t inlineEntry_ = 0;
	uint64_t singleEntry_ = 0;
	uint32_t inlineSlab_ = 0;

	static bool heapLess(const HeapNode& a, const HeapNode& b) {
		if (a.pos < b.pos) return true;
		if (b.pos < a.pos) return false;
		return a.slab < b.slab;
	}

	void heapSiftDown(size_t i) {
		const size_t n = heap_.size();
		while (true) {
			const size_t l = i * 2u + 1u;
			if (l >= n) break;
			size_t smallest = l;
			const size_t r = l + 1u;
			if (r < n && heapLess(heap_[r], heap_[l])) smallest = r;
			if (!heapLess(heap_[smallest], heap_[i])) break;
			const HeapNode t = heap_[i];
			heap_[i] = heap_[smallest];
			heap_[smallest] = t;
			i = smallest;
		}
	}

	void clearScan() {
		slabs_.clear();
		entries_.clear();
		heap_.clear();
		parsed_ = false;
		inlineMode_ = false;
		singleSlab_ = false;
		emitted_ = 0;
		inlineEntry_ = 0;
		singleEntry_ = 0;
		inlineSlab_ = 0;
	}

	bool decodeRange(uint64_t bits, uint64_t& next, uint32_t& durMask, uint32_t& durLeft,
			uint32_t curLane, uint32_t curType, uint32_t curIdx) {
		const uint32_t count = noteSoaRangeCountBits(bits);
		const uint32_t slots = noteSoaRangeSlotsBits(bits);
		const uint32_t flags = noteSoaRangeFlagsBits(bits);
		if (count == 0 || count > kNoteSoaRangeMaxNotes || slots == 0u || (flags & ~3u) != 0)
			return false;
		if (next > elemCount || (uint64_t)slots > elemCount - next - 1u) return false;
		if (slabs_.empty()) {
			Slab s;
			s.lane = curLane;
			s.type = curType;
			s.idx = curIdx;
			s.begin = (uint32_t)entries_.size();
			s.end = s.begin;
			slabs_.push_back(s);
		}
		if (entries_.size() + count > 0xFFFFFFFFu) return false;
		const size_t oldSize = entries_.size();
		entries_.resize(oldSize + count);
		Entry* const outE = entries_.data() + oldSize;
		const uint8_t* p = reinterpret_cast<const uint8_t*>(elems + next + 1u);
		const uint8_t* end = p + (size_t)slots * 8u;
		if (flags & 1u) {
			const uint32_t bmBytes = (count + 7u) / 8u;
			if ((size_t)(end - p) < bmBytes) return false;
			uint8_t bm[(kNoteSoaRangeMaxNotes + 7u) / 8u];
			std::memcpy(bm, p, bmBytes);
			p += bmBytes;
			for (uint32_t k = 0; k < count; ++k) {
				if (((bm[k >> 3] >> (k & 7u)) & 1u) == 0) continue;
				if ((size_t)(end - p) < 8u) return false;
				const double d = noteSoaDouble(noteSoaReadLE64(p));
				if (!std::isfinite(d) || !(d > 0.0)) return false;
				outE[k].dur = d;
				p += 8;
			}
		}
		const bool tickMode = (flags & 2u) != 0;
		int64_t firstTick = 0;
		uint64_t key = 0;
		if (tickMode) {
			uint64_t zz = 0;
			if (!noteSoaReadVarU64(p, end, zz)) return false;
			firstTick = noteSoaUnZigZag(zz);
		} else {
			if ((size_t)(end - p) < 8u) return false;
			key = noteSoaReadLE64(p);
			p += 8;
		}
		if (count == 1u) {
			const double pos = tickMode ? noteSoaPosOfTick(firstTick)
				: noteSoaDouble(noteSoaBitsFromKey(key));
			if (!std::isfinite(pos)) return false;
			outE[0].pos = pos;
		}
		if (count >= 2u) {
			if (p >= end) return false;
			const uint32_t K = (uint32_t)*p++;
			if (K == 0u || K > count - 1u || K > 255u) return false;
			uint64_t pal[256];
			for (uint32_t s = 0; s < K; ++s) {
				if (!noteSoaReadVarU64(p, end, pal[s])) return false;
			}
			if (K == 1u) {
				const uint64_t d = pal[0];
				if (tickMode) {
					int64_t tickVals[kNoteSoaRangeMaxNotes];
					tickVals[0] = firstTick;
					int64_t cur = firstTick;
					for (uint32_t j = 0; j < count - 1u; ++j) {
						if (d > (uint64_t)INT64_MAX - (uint64_t)cur) return false;
						cur = (int64_t)((uint64_t)cur + d);
						tickVals[j + 1u] = cur;
					}
					uint32_t j = 0;
					for (; j + 1u < count; j += 2u)
						noteSoaPosOfTickPair(tickVals[j], tickVals[j + 1u], outE[j].pos, outE[j + 1u].pos);
					if (j < count) outE[j].pos = noteSoaPosOfTick(tickVals[j]);
				} else {
					uint64_t k = key;
					const double p0 = noteSoaDouble(noteSoaBitsFromKey(k));
					if (!std::isfinite(p0)) return false;
					outE[0].pos = p0;
					for (uint32_t j = 0; j < count - 1u; ++j) {
						k += d;
						const double pos = noteSoaDouble(noteSoaBitsFromKey(k));
						if (!std::isfinite(pos)) return false;
						outE[j + 1u].pos = pos;
					}
				}
			} else {
				const uint32_t scaleBits = noteSoaRangeScaleBits(K);
				const uint32_t M = 1u << scaleBits;
				if ((size_t)(end - p) < K) return false;
				uint8_t countsBuf[256];
				for (uint32_t s = 0; s < K; ++s) {
					countsBuf[s] = *p++;
					if (countsBuf[s] == 0u) return false;
				}
				uint16_t freq[256];
				uint16_t cum[256];
				if (!noteSoaBuildFreqs(countsBuf, K, count - 1u, scaleBits, freq, cum))
					return false;
				if ((size_t)(end - p) < 4u) return false;
				uint32_t x = noteSoaReadLE32(p);
				p += 4;
				if (x < kNoteSoaRangeRansL || x >= (kNoteSoaRangeRansL << 8u)) return false;
				uint8_t lut[256];
				for (uint32_t s = 0; s < K; ++s) {
					const uint32_t c = cum[s];
					const uint32_t f = freq[s];
					for (uint32_t j = 0; j < f; ++j) lut[c + j] = (uint8_t)s;
				}
				if (tickMode) {
					int64_t tickVals[kNoteSoaRangeMaxNotes];
					tickVals[0] = firstTick;
					int64_t cur = firstTick;
					for (uint32_t j = 0; j < count - 1u; ++j) {
						const uint32_t slot = x & (M - 1u);
						const uint32_t sym = lut[slot];
						if (sym >= K) return false;
						x = (uint32_t)freq[sym] * (x >> scaleBits) + slot - (uint32_t)cum[sym];
						while (x < kNoteSoaRangeRansL) {
							if (p >= end) return false;
							x = (x << 8u) | (uint32_t)(*p++);
						}
						const uint64_t d = pal[sym];
						if (d > (uint64_t)INT64_MAX - (uint64_t)cur) return false;
						cur = (int64_t)((uint64_t)cur + d);
						tickVals[j + 1u] = cur;
					}
					if (x != kNoteSoaRangeRansL) return false;
					uint32_t j = 0;
					for (; j + 1u < count; j += 2u)
						noteSoaPosOfTickPair(tickVals[j], tickVals[j + 1u], outE[j].pos, outE[j + 1u].pos);
					if (j < count) outE[j].pos = noteSoaPosOfTick(tickVals[j]);
				} else {
					uint64_t k = key;
					const double p0 = noteSoaDouble(noteSoaBitsFromKey(k));
					if (!std::isfinite(p0)) return false;
					outE[0].pos = p0;
					for (uint32_t j = 0; j < count - 1u; ++j) {
						const uint32_t slot = x & (M - 1u);
						const uint32_t sym = lut[slot];
						if (sym >= K) return false;
						x = (uint32_t)freq[sym] * (x >> scaleBits) + slot - (uint32_t)cum[sym];
						while (x < kNoteSoaRangeRansL) {
							if (p >= end) return false;
							x = (x << 8u) | (uint32_t)(*p++);
						}
						k += pal[sym];
						const double pos = noteSoaDouble(noteSoaBitsFromKey(k));
						if (!std::isfinite(pos)) return false;
						outE[j + 1u].pos = pos;
					}
					if (x != kNoteSoaRangeRansL) return false;
				}
			}
		}
		slabs_.back().end = (uint32_t)entries_.size();
		if (durLeft > 0u) {
			const uint32_t consume = count < durLeft ? count : durLeft;
			if (consume >= 16u) {
				durMask = 0;
				durLeft = 0;
			} else {
				durMask >>= consume;
				durLeft -= consume;
			}
		}
		++ranges;
		next += 1u + (uint64_t)slots;
		return true;
	}

	void reset(const double* data, uint64_t count) {
		elems = data;
		elemCount = count;
		at = 0;
		commands = 0;
		masks = 0;
		ranges = 0;
		ok = true;
		clearScan();
		if (count == 0) {
			parsed_ = true;
			return;
		}
		if (!data || count > 0xFFFFFFFFull) {
			ok = false;
			return;
		}
		try {
			uint32_t curLane = 0, curType = 0, curIdx = 0;
			uint32_t durMask = 0, durLeft = 0;
			uint64_t i = 0;
			while (i < elemCount) {
				const uint64_t bits = noteSoaElemU64(elems, i);
				const uint32_t kind = noteSoaCmdKindBits(bits);
				if (kind == kNoteSoaCmdOrder) {
					inlineMode_ = true;
					++i;
					continue;
				}
				if (kind == kNoteSoaCmdRange) {
					uint64_t next = i;
					if (!decodeRange(bits, next, durMask, durLeft, curLane, curType, curIdx)) {
						ok = false;
						clearScan();
						return;
					}
					i = next;
					continue;
				}
				if (kind == kNoteSoaCmdDurMask) {
					if (slabs_.empty()) {
						Slab s;
						s.lane = curLane;
						s.type = curType;
						s.idx = curIdx;
						s.begin = (uint32_t)entries_.size();
						s.end = s.begin;
						slabs_.push_back(s);
					}
					durMask = noteSoaCmdMaskBits(bits);
					durLeft = 16;
					++masks;
					++i;
					continue;
				}
				if (kind == kNoteSoaCmdLaneInc || kind == kNoteSoaCmdTypeInc || kind == kNoteSoaCmdIndexInc) {
					const int32_t delta = noteSoaSigned32((uint32_t)bits);
					uint32_t nLane = curLane, nType = curType, nIdx = curIdx;
					if (kind == kNoteSoaCmdLaneInc) {
						nLane = (uint32_t)noteSoaAdd32((int32_t)curLane, delta);
						if (nLane > 0xFFu) {
							ok = false;
							return;
						}
					} else if (kind == kNoteSoaCmdTypeInc) {
						nType = (uint32_t)noteSoaAdd32((int32_t)curType, delta);
						if (nType > 0xFFFFFFu) {
							ok = false;
							return;
						}
					} else {
						nIdx = (uint32_t)noteSoaAdd32((int32_t)curIdx, delta);
					}
					const bool needNew = slabs_.empty()
						|| slabs_.back().end > slabs_.back().begin;
					curLane = nLane;
					curType = nType;
					curIdx = nIdx;
					if (needNew) {
						Slab s;
						s.lane = curLane;
						s.type = curType;
						s.idx = curIdx;
						s.begin = (uint32_t)entries_.size();
						s.end = s.begin;
						slabs_.push_back(s);
					} else {
						slabs_.back().lane = curLane;
						slabs_.back().type = curType;
						slabs_.back().idx = curIdx;
					}
					durMask = noteSoaCmdMaskBits(bits);
					durLeft = 16;
					++commands;
					++i;
					continue;
				}
				const double pos = noteSoaDouble(bits);
				if (!std::isfinite(pos)) {
					ok = false;
					return;
				}
				if (slabs_.empty()) {
					Slab s;
					s.lane = curLane;
					s.type = curType;
					s.idx = curIdx;
					s.begin = (uint32_t)entries_.size();
					s.end = s.begin;
					slabs_.push_back(s);
				}
				if (entries_.size() >= 0xFFFFFFFFu) {
					ok = false;
					return;
				}
				Entry e;
				e.pos = pos;
				e.dur = 0.0;
				++i;
				bool hasDur = false;
				if (durLeft > 0) {
					hasDur = (durMask & 1u) != 0;
					durMask >>= 1;
					--durLeft;
				}
				if (hasDur) {
					if (i >= elemCount) {
						ok = false;
						return;
					}
					const double d = noteSoaElemDouble(elems, i);
					if (!std::isfinite(d) || !(d > 0.0)) {
						ok = false;
						return;
					}
					e.dur = d;
					++i;
				}
				entries_.push_back(e);
				slabs_.back().end = (uint32_t)entries_.size();
			}
			for (size_t si = 0; si < slabs_.size(); ++si) {
				if (slabs_[si].end <= slabs_[si].begin || slabs_[si].end > entries_.size()) {
					ok = false;
					return;
				}
			}
			if (!slabs_.empty() && entries_.empty()) {
				ok = false;
				return;
			}
			if (!inlineMode_ && slabs_.size() > 1) {
				std::unordered_map<uint64_t, uint32_t> seenKeys;
				for (size_t si = 0; si < slabs_.size(); ++si) {
					const Slab& s = slabs_[si];
					const uint64_t key = ((uint64_t)s.idx << 32)
						| ((uint64_t)s.type << 8) | (uint64_t)s.lane;
					if (!seenKeys.emplace(key, (uint32_t)si).second) {
						inlineMode_ = true;
						break;
					}
				}
			}
			if (!inlineMode_) {
				if (slabs_.size() == 1u) {
					singleSlab_ = true;
					singleEntry_ = 0;
				} else {
					heap_.resize(slabs_.size());
					for (size_t si = 0; si < slabs_.size(); ++si) {
						const Slab& s = slabs_[si];
						const Entry& e = entries_[s.begin];
						heap_[si].pos = e.pos;
						heap_[si].slab = (uint32_t)si;
						heap_[si].entry = s.begin;
					}
					for (size_t k = heap_.size() / 2u; k-- > 0;) heapSiftDown(k);
				}
			}
			at = elemCount;
			parsed_ = true;
		} catch (...) {
			ok = false;
			clearScan();
		}
	}

	bool next(NoteSoaNote& out) {
		if (!ok || !parsed_ || !elems) {
			ok = false;
			return false;
		}
		if (inlineMode_) {
			if (inlineEntry_ >= entries_.size()) {
				ok = false;
				return false;
			}
			while (inlineSlab_ < slabs_.size() && inlineEntry_ >= slabs_[inlineSlab_].end)
				++inlineSlab_;
			if (inlineSlab_ >= slabs_.size() || inlineEntry_ < slabs_[inlineSlab_].begin) {
				ok = false;
				return false;
			}
			const Slab& s = slabs_[inlineSlab_];
			const Entry& e = entries_[(size_t)inlineEntry_];
			out.pos = e.pos;
			out.dur = e.dur;
			out.idx = s.idx;
			out.type = s.type;
			out.lane = s.lane;
			++inlineEntry_;
			++emitted_;
			return true;
		}
		if (singleSlab_) {
			if (singleEntry_ >= entries_.size()) {
				ok = false;
				return false;
			}
			const Slab& s = slabs_[0];
			const Entry& e = entries_[(size_t)singleEntry_];
			out.pos = e.pos;
			out.dur = e.dur;
			out.idx = s.idx;
			out.type = s.type;
			out.lane = s.lane;
			++singleEntry_;
			++emitted_;
			return true;
		}
		if (heap_.empty()) {
			ok = false;
			return false;
		}
		const HeapNode top = heap_[0];
		const Slab& s = slabs_[top.slab];
		const Entry& e = entries_[top.entry];
		out.pos = top.pos;
		out.dur = e.dur;
		out.idx = s.idx;
		out.type = s.type;
		out.lane = s.lane;
		++emitted_;
		const uint32_t nextEntry = top.entry + 1u;
		if (nextEntry < s.end) {
			heap_[0].entry = nextEntry;
			heap_[0].pos = entries_[nextEntry].pos;
			heapSiftDown(0);
		} else {
			heap_[0] = heap_.back();
			heap_.pop_back();
			if (!heap_.empty()) heapSiftDown(0);
		}
		return true;
	}
};

#endif
