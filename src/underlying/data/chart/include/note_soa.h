#ifndef NOTE_SOA_H
#define NOTE_SOA_H

#include <cstdint>
#include <cstddef>
#include <cstring>
#include <cmath>
#include <vector>
#include <memory>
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
//   RANGE    holds a range-coded note value block of 8..128 notes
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
// Slabs with 8..128 or more notes can replace their raw values with RANGE
// blocks. RANGE commands are independent of LANEINC/TYPEINC/INDEXINC: they
// only carry note positions and durations. For a RANGE command, bits 0..7 of
// the low 32 bits hold noteCount-1 (8..128 notes, or a short tail block),
// bits 8..15 hold the number of following 64-bit payload slots, and bits
// 16..23 hold flags (bit 0: payload starts with a duration bitmap and raw
// duration slots; bit 1: positions use exact 1e-13 tick deltas, otherwise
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
// STREAM blocks carry count, positions (raw, tick palette, or key palette),
// fields (three U32 channels or one combined U64 channel), and optional
// duration support and values. Symbol channels use byte-rANS or static
// order-1 rANS (mode 4 and position palette marker K + 256). Legacy adaptive
// order-1 arithmetic streams still decode: channel mode 3, and flag bit 5
// for adaptive position symbols. Flag bit 6 selects combined fields.
static constexpr uint64_t kNoteSoaTagStream = 0x7FFF000000000000ull;
// Self-describing runtime flat array header/directory tags. FlatMeta carries a
// 48-bit payload (note count, slab count/flags, version, directory offset).
// FlatDir carries a 48-bit payload (slab offset, or count<<1|hasDuration).
static constexpr uint64_t kNoteSoaTagFlatDir = 0x7FF6000000000000ull;
static constexpr uint64_t kNoteSoaTagFlatMeta = 0x7FF7000000000000ull;

static constexpr uint32_t kNoteSoaRangeMinNotes = 8;
static constexpr uint32_t kNoteSoaRangeMaxNotes = 128;
static constexpr uint32_t kNoteSoaRangeChunkNotes = 128;
static constexpr uint32_t kNoteSoaRangeRansL = 1u << 23;
static constexpr uint32_t kNoteSoaStreamMaxNotes = 65536;
static constexpr uint32_t kNoteSoaStreamMaxPalette = 255;

enum NoteSoaCmdKind : uint32_t {
	kNoteSoaCmdNone = 0,
	kNoteSoaCmdLaneInc = 1,
	kNoteSoaCmdTypeInc = 2,
	kNoteSoaCmdIndexInc = 3,
	kNoteSoaCmdDurMask = 4,
	kNoteSoaCmdOrder = 5,
	kNoteSoaCmdRange = 6,
	kNoteSoaCmdStream = 7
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
	if (tag == kNoteSoaTagStream) return kNoteSoaCmdStream;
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
	return (uint32_t)((bits >> 8) & 0xFFu);
}

static inline uint32_t noteSoaRangeFlagsBits(uint64_t bits) {
	return (uint32_t)((bits >> 16) & 0xFFu);
}

static inline uint64_t noteSoaRangeMeta(uint32_t count, uint32_t slots, uint32_t flags) {
	return (uint64_t)((count - 1u) & 0xFFu) | ((uint64_t)(slots & 0xFFu) << 8)
		| ((uint64_t)(flags & 0xFFu) << 16);
}

static inline uint32_t noteSoaRangeScaleBits(uint32_t paletteSize) {
	if (paletteSize <= 16u) return 6u;
	if (paletteSize <= 64u) return 7u;
	return 8u;
}

static inline bool noteSoaBuildFreqs(const uint8_t* counts, uint32_t K, uint32_t totalCount,
		uint32_t scaleBits, uint16_t* freq, uint16_t* cum) {
	if (K == 0 || K > 127u || scaleBits < 5u || scaleBits > 8u) return false;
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

static inline bool noteSoaReadVarU64(const uint8_t*& p, const uint8_t* end, uint64_t& v);
static inline uint32_t noteSoaReadLE32(const uint8_t* p);
static inline uint64_t noteSoaReadLE64(const uint8_t* p);

static inline uint32_t noteSoaFreqScaleBits(uint32_t K) {
	if (K <= 16u) return 6u;
	if (K <= 64u) return 7u;
	return 8u;
}

static inline bool noteSoaBuildFreqsCounts(const uint32_t* counts, uint32_t K,
		uint32_t totalCount, uint32_t scaleBits, uint16_t* freq, uint16_t* cum) {
	if (K == 0u || K > 255u || scaleBits < 6u || scaleBits > 8u || totalCount == 0u) return false;
	const uint32_t M = 1u << scaleBits;
	if (M < K) return false;
	uint32_t sum = 0;
	for (uint32_t s = 0; s < K; ++s) {
		if (!counts || counts[s] == 0u) return false;
		if (counts[s] > totalCount - sum) return false;
		sum += counts[s];
		freq[s] = 1;
	}
	if (sum != totalCount) return false;
	const uint32_t rem = M - K;
	uint32_t used = 0;
	for (uint32_t s = 0; s < K; ++s) {
		const uint32_t add = (uint32_t)(((uint64_t)counts[s] * (uint64_t)rem) / (uint64_t)totalCount);
		freq[s] = (uint16_t)(freq[s] + add);
		used += add;
	}
	uint32_t extra = rem - used;
	for (uint32_t s = 0; s < K && extra > 0u; ++s) {
		++freq[s];
		--extra;
	}
	if (extra != 0u) return false;
	uint32_t acc = 0;
	for (uint32_t s = 0; s < K; ++s) {
		cum[s] = (uint16_t)acc;
		acc += freq[s];
	}
	return acc == M;
}

struct NoteSoaRansDecoder {
	uint32_t x = 0;
	uint32_t scaleBits = 0;
	uint32_t M = 0;
	const uint8_t* rp = nullptr;
	const uint8_t* rend = nullptr;
	uint16_t freq[256];
	uint16_t cum[256];
	uint8_t lut[256];
	bool bad = false;

	bool begin(const uint8_t*& p, const uint8_t* end, uint32_t K,
			const uint16_t* f, const uint16_t* c) {
		uint64_t len = 0;
		if (!noteSoaReadVarU64(p, end, len)) return false;
		if (len < 4u || len > (uint64_t)(end - p)) return false;
		rp = p;
		p += (size_t)len;
		rend = p;
		x = noteSoaReadLE32(rp);
		rp += 4;
		if (x < kNoteSoaRangeRansL || x >= (kNoteSoaRangeRansL << 8u)) return false;
		scaleBits = noteSoaFreqScaleBits(K);
		M = 1u << scaleBits;
		if (K == 0u || K > 255u) return false;
		for (uint32_t j = 0; j < M; ++j) lut[j] = 0xFFu;
		for (uint32_t s = 0; s < K; ++s) {
			freq[s] = f[s];
			cum[s] = c[s];
			const uint32_t off = c[s];
			const uint32_t fn = f[s];
			if (off + fn > M) return false;
			for (uint32_t j = 0; j < fn; ++j) lut[off + j] = (uint8_t)s;
		}
		bad = false;
		return true;
	}

	inline uint32_t next() {
		if (bad) return 0u;
		const uint32_t slot = x & (M - 1u);
		const uint32_t sym = lut[slot];
		x = (uint32_t)freq[sym] * (x >> scaleBits) + slot - (uint32_t)cum[sym];
		while (x < kNoteSoaRangeRansL) {
			if (rp >= rend) {
				bad = true;
				return sym;
			}
			x = (x << 8u) | (uint32_t)(*rp++);
		}
		return sym;
	}

	bool done() const {
		return !bad && x == kNoteSoaRangeRansL && rp == rend;
	}
};

// Static order-1 byte-rANS decoder. The payload starts with the first symbol,
// then one sparse frequency table per previous-symbol context, then a varint
// stream length and the rANS stream. Context c uses the transition counts of
// symbol c -> next symbol.
struct NoteSoaOrder1RansDecoder {
	uint32_t K = 0;
	uint32_t scaleBits = 0;
	uint32_t M = 0;
	uint32_t x = 0;
	uint32_t first = 0;
	uint32_t prev = 0;
	uint32_t remaining = 0;
	const uint8_t* rp = nullptr;
	const uint8_t* rend = nullptr;
	std::vector<uint16_t> freq;
	std::vector<uint16_t> cum;
	std::vector<uint8_t> lut;
	bool firstPending = false;
	bool active = false;
	bool bad = false;

	void clear() {
		K = 0;
		scaleBits = 0;
		M = 0;
		x = 0;
		first = 0;
		prev = 0;
		remaining = 0;
		rp = nullptr;
		rend = nullptr;
		firstPending = false;
		active = false;
		bad = false;
	}

	bool begin(const uint8_t*& p, const uint8_t* end, uint32_t k, uint32_t count) {
		active = false;
		bad = false;
		if (!p || p >= end || k < 2u || k > 255u || count < 2u) return false;
		const uint32_t firstSym = *p++;
		if (firstSym >= k) return false;
		const uint32_t sb = noteSoaFreqScaleBits(k);
		const uint32_t m = 1u << sb;
		try {
			freq.assign((size_t)k * (size_t)k, 0u);
			cum.assign((size_t)k * (size_t)k, 0u);
			lut.assign((size_t)k * (size_t)m, 0xFFu);
		} catch (...) {
			bad = true;
			return false;
		}
		for (uint32_t c = 0; c < k; ++c) {
			uint64_t dv = 0;
			if (!noteSoaReadVarU64(p, end, dv) || dv > (uint64_t)k) return false;
			const uint32_t d = (uint32_t)dv;
			if (d == 0u) continue;
			if (d > m) return false;
			uint32_t prevSym = 0;
			uint32_t acc = 0;
			for (uint32_t j = 0; j < d; ++j) {
				uint64_t delta = 0, fv = 0;
				if (!noteSoaReadVarU64(p, end, delta) || !noteSoaReadVarU64(p, end, fv)) return false;
				uint32_t sym = 0;
				if (j == 0u) {
					if (delta >= (uint64_t)k) return false;
					sym = (uint32_t)delta;
				} else {
					if (delta == 0u || delta > (uint64_t)(k - 1u - prevSym)) return false;
					sym = prevSym + (uint32_t)delta;
				}
				if (fv == 0u || fv > (uint64_t)m || (uint64_t)acc + fv > (uint64_t)m) return false;
				const uint32_t fn = (uint32_t)fv;
				freq[(size_t)c * k + sym] = (uint16_t)fn;
				cum[(size_t)c * k + sym] = (uint16_t)acc;
				for (uint32_t q = 0; q < fn; ++q)
					lut[(size_t)c * m + (size_t)acc + q] = (uint8_t)sym;
				acc += fn;
				prevSym = sym;
			}
			if (acc != m) return false;
		}
		uint64_t len = 0;
		if (!noteSoaReadVarU64(p, end, len) || len < 4u || len > (uint64_t)(end - p)) return false;
		rp = p;
		p += (size_t)len;
		rend = p;
		x = noteSoaReadLE32(rp);
		rp += 4;
		if (x < kNoteSoaRangeRansL || x >= (kNoteSoaRangeRansL << 8u)) return false;
		K = k;
		scaleBits = sb;
		M = m;
		first = firstSym;
		prev = firstSym;
		remaining = count;
		firstPending = true;
		active = true;
		bad = false;
		return true;
	}

	inline bool next(uint32_t& symOut) {
		if (!active || bad || remaining == 0u) {
			bad = true;
			return false;
		}
		--remaining;
		if (firstPending) {
			firstPending = false;
			symOut = first;
			return true;
		}
		const size_t base = (size_t)prev * K;
		const uint32_t slot = x & (M - 1u);
		const uint32_t sym = (uint32_t)lut[(size_t)prev * M + slot];
		if (sym >= K) {
			bad = true;
			return false;
		}
		const uint32_t f = (uint32_t)freq[base + sym];
		const uint32_t c = (uint32_t)cum[base + sym];
		if (f == 0u) {
			bad = true;
			return false;
		}
		x = f * (x >> scaleBits) + slot - c;
		while (x < kNoteSoaRangeRansL) {
			if (rp >= rend) {
				bad = true;
				return false;
			}
			x = (x << 8u) | (uint32_t)(*rp++);
		}
		prev = sym;
		symOut = sym;
		if (remaining == 0u && !(x == kNoteSoaRangeRansL && rp == rend)) {
			bad = true;
			return false;
		}
		return true;
	}

	bool done() const {
		return active && !bad && remaining == 0u && x == kNoteSoaRangeRansL && rp == rend;
	}
};

static inline bool noteSoaAdaptiveNodeLayout(uint32_t k, uint32_t* nodeStart,
		uint16_t* nodeCount, uint32_t& total) {
	if (k < 2u || k > 256u) return false;
	uint32_t sum = 0u;
	for (uint32_t depth = 0u; depth < 8u; ++depth) {
		const uint32_t count = ((k - 1u) >> (8u - depth)) + 1u;
		if (nodeStart) nodeStart[depth] = sum;
		if (nodeCount) nodeCount[depth] = (uint16_t)count;
		sum += count;
	}
	if (sum == 0u || sum > 256u) return false;
	total = sum;
	return true;
}

struct NoteSoaStreamAdaptive {
	std::vector<uint16_t> probs;
	const uint8_t* data = nullptr;
	size_t totalBits = 0;
	size_t bitPos = 0;
	uint32_t low = 0;
	uint32_t high = 0xFFFFFFFFu;
	uint32_t code = 0;
	uint32_t K = 0;
	uint32_t prev1 = 0;
	uint32_t nodes = 0;
	uint32_t nodeStart[8] = {};
	uint16_t nodeCount[8] = {};
	bool active = false;
	bool bad = false;

	void clear() {
		data = nullptr;
		totalBits = 0;
		bitPos = 0;
		low = 0;
		high = 0xFFFFFFFFu;
		code = 0;
		K = 0;
		prev1 = 0;
		nodes = 0;
		active = false;
		bad = false;
	}

	bool begin(const uint8_t* d, size_t len, uint32_t k) {
		if (!d || len == 0u) return false;
		uint32_t total = 0;
		if (!noteSoaAdaptiveNodeLayout(k, nodeStart, nodeCount, total)) return false;
		try {
			probs.assign((size_t)(k + 1u) * (size_t)total, 2048u);
		} catch (...) {
			active = false;
			bad = true;
			return false;
		}
		nodes = total;
		data = d;
		totalBits = len * 8u;
		bitPos = 0;
		low = 0;
		high = 0xFFFFFFFFu;
		code = 0;
		K = k;
		prev1 = k;
		active = true;
		bad = false;
		for (int i = 0; i < 32; ++i) {
			code <<= 1u;
			if (bitPos < totalBits) {
				const uint8_t byte = data[bitPos >> 3u];
				code |= (uint32_t)((byte >> (7u - (bitPos & 7u))) & 1u);
			}
			++bitPos;
		}
		return true;
	}

	inline bool next(uint32_t& symOut) {
		if (!active || bad || nodes == 0u) {
			bad = true;
			return false;
		}
		const uint32_t ctx = prev1 == K ? 0u : prev1 + 1u;
		uint32_t sym = 0u;
		uint32_t node = 1u;
		for (int b = 7; b >= 0; --b) {
			const uint32_t depth = (uint32_t)(7 - b);
			const uint32_t off = node - (1u << depth);
			if (off >= (uint32_t)nodeCount[depth]) {
				bad = true;
				return false;
			}
			uint16_t& p0 = probs[(size_t)ctx * (size_t)nodes + (size_t)nodeStart[depth] + (size_t)off];
			const uint64_t range = (uint64_t)high - (uint64_t)low + 1u;
			uint64_t split = (uint64_t)low + ((range * (uint64_t)p0) >> 12u) - 1u;
			if (split >= high) split = (uint64_t)high - 1u;
			const uint32_t bit = code > split ? 1u : 0u;
			if (bit == 0u) high = (uint32_t)split;
			else low = (uint32_t)(split + 1u);
			for (;;) {
				if (high < 0x80000000u) {
				} else if (low >= 0x80000000u) {
					low -= 0x80000000u;
					high -= 0x80000000u;
					code -= 0x80000000u;
				} else if (low >= 0x40000000u && high < 0xC0000000u) {
					low -= 0x40000000u;
					high -= 0x40000000u;
					code -= 0x40000000u;
				} else {
					break;
				}
				low <<= 1u;
				high = (high << 1u) | 1u;
				code <<= 1u;
				if (bitPos < totalBits) {
					const uint8_t byte = data[bitPos >> 3u];
					code |= (uint32_t)((byte >> (7u - (bitPos & 7u))) & 1u);
				}
				++bitPos;
			}
			if (bit == 0u) {
				uint32_t np = (uint32_t)p0 + ((4096u - (uint32_t)p0) >> 4u);
				if (np > 4095u) np = 4095u;
				p0 = (uint16_t)np;
			} else {
				uint32_t np = (uint32_t)p0 - ((uint32_t)p0 >> 4u);
				if (np < 1u) np = 1u;
				p0 = (uint16_t)np;
			}
			sym = (sym << 1u) | bit;
			node = (node << 1u) | bit;
		}
		if (sym >= K) {
			bad = true;
			return false;
		}
		prev1 = sym;
		symOut = sym;
		return true;
	}
};

static inline bool noteSoaStreamInitRans(NoteSoaRansDecoder& dec, const uint8_t*& p,
		const uint8_t* end, uint32_t K, uint32_t count) {
	if (K < 2u || K > kNoteSoaStreamMaxPalette || K > count) return false;
	uint32_t counts[256];
	uint32_t sum = 0;
	for (uint32_t s = 0; s < K; ++s) {
		uint64_t c = 0;
		if (!noteSoaReadVarU64(p, end, c) || c == 0u || c > count) return false;
		if ((uint32_t)c > count - sum) return false;
		counts[s] = (uint32_t)c;
		sum += (uint32_t)c;
	}
	if (sum != count) return false;
	uint16_t freq[256];
	uint16_t cum[256];
	if (!noteSoaBuildFreqsCounts(counts, K, count, noteSoaFreqScaleBits(K), freq, cum)) return false;
	return dec.begin(p, end, K, freq, cum);
}

struct NoteSoaStreamU32Decoder {
	uint8_t mode = 0;
	uint32_t constant = 0;
	uint32_t K = 0;
	uint32_t remaining = 0;
	std::vector<uint32_t> pal;
	NoteSoaRansDecoder rans;
	NoteSoaStreamAdaptive adaptive;
	NoteSoaOrder1RansDecoder order1;
	const uint8_t* rawPtr = nullptr;
	const uint8_t* rawEnd = nullptr;
	bool bad = false;

	bool init(const uint8_t*& p, const uint8_t* end, uint32_t count) {
		if (!p || p >= end || count == 0u) return false;
		bad = false;
		mode = *p++;
		constant = 0;
		K = 0;
		remaining = count;
		pal.clear();
		rans = NoteSoaRansDecoder();
		adaptive.clear();
		order1.clear();
		rawPtr = nullptr;
		rawEnd = nullptr;
		if (mode == 0u) {
			uint64_t v = 0;
			if (!noteSoaReadVarU64(p, end, v) || v > 0xFFFFFFFFull) return false;
			constant = (uint32_t)v;
			return true;
		}
		if (mode == 1u) {
			uint64_t kv = 0;
			if (!noteSoaReadVarU64(p, end, kv) || kv < 2u || kv > kNoteSoaStreamMaxPalette || kv > count)
				return false;
			K = (uint32_t)kv;
			pal.resize(K);
			for (uint32_t s = 0; s < K; ++s) {
				uint64_t v = 0;
				if (!noteSoaReadVarU64(p, end, v) || v > 0xFFFFFFFFull) return false;
				pal[s] = (uint32_t)v;
				if (s > 0u && pal[s] <= pal[s - 1u]) return false;
			}
			return noteSoaStreamInitRans(rans, p, end, K, count);
		}
		if (mode == 2u) {
			rawPtr = p;
			for (uint32_t k = 0; k < count; ++k) {
				uint64_t v = 0;
				if (!noteSoaReadVarU64(p, end, v) || v > 0xFFFFFFFFull) return false;
			}
			rawEnd = p;
			return true;
		}
		if (mode == 3u) {
			uint64_t kv = 0;
			if (!noteSoaReadVarU64(p, end, kv) || kv < 2u || kv > kNoteSoaStreamMaxPalette || kv > count)
				return false;
			K = (uint32_t)kv;
			pal.resize(K);
			uint64_t prev = 0;
			for (uint32_t s = 0; s < K; ++s) {
				uint64_t v = 0;
				if (!noteSoaReadVarU64(p, end, v)) return false;
				if (s > 0u) {
					if (v == 0u || v > UINT64_MAX - prev) return false;
					prev += v;
				} else {
					prev = v;
				}
				if (prev > 0xFFFFFFFFull) return false;
				pal[s] = (uint32_t)prev;
			}
			uint64_t lv = 0;
			if (!noteSoaReadVarU64(p, end, lv) || lv == 0u || lv > (uint64_t)(end - p)) return false;
			if (!adaptive.begin(p, (size_t)lv, K)) return false;
			p += (size_t)lv;
			return true;
		}
		if (mode == 4u) {
			uint64_t kv = 0;
			if (!noteSoaReadVarU64(p, end, kv) || kv < 2u || kv > kNoteSoaStreamMaxPalette || kv > count)
				return false;
			K = (uint32_t)kv;
			pal.resize(K);
			uint64_t prev = 0;
			for (uint32_t s = 0; s < K; ++s) {
				uint64_t v = 0;
				if (!noteSoaReadVarU64(p, end, v)) return false;
				if (s > 0u) {
					if (v == 0u || v > UINT64_MAX - prev) return false;
					prev += v;
				} else {
					prev = v;
				}
				if (prev > 0xFFFFFFFFull) return false;
				pal[s] = (uint32_t)prev;
			}
			return order1.begin(p, end, K, count);
		}
		return false;
	}

	inline bool next(uint32_t& out) {
		if (bad || remaining == 0u) {
			bad = true;
			return false;
		}
		if (mode == 0u) {
			--remaining;
			out = constant;
			return true;
		}
		if (mode == 1u) {
			if (rans.bad) {
				bad = true;
				return false;
			}
			const uint32_t sym = rans.next();
			if (rans.bad || sym >= K) {
				bad = true;
				return false;
			}
			--remaining;
			if (remaining == 0u && !rans.done()) {
				bad = true;
				return false;
			}
			out = pal[sym];
			return true;
		}
		if (mode == 2u) {
			const uint8_t* q = rawPtr;
			uint64_t v = 0;
			if (!noteSoaReadVarU64(q, rawEnd, v) || v > 0xFFFFFFFFull) {
				bad = true;
				return false;
			}
			rawPtr = q;
			--remaining;
			if (remaining == 0u && rawPtr != rawEnd) {
				bad = true;
				return false;
			}
			out = (uint32_t)v;
			return true;
		}
		if (mode == 3u) {
			uint32_t sym = 0;
			if (!adaptive.next(sym) || sym >= K) {
				bad = true;
				return false;
			}
			--remaining;
			out = pal[sym];
			return true;
		}
		if (mode == 4u) {
			uint32_t sym = 0;
			if (!order1.next(sym) || sym >= K) {
				bad = true;
				return false;
			}
			--remaining;
			out = pal[sym];
			return true;
		}
		bad = true;
		return false;
	}
};

struct NoteSoaStreamU64Decoder {
	uint8_t mode = 0;
	uint64_t constant = 0;
	uint32_t K = 0;
	uint32_t remaining = 0;
	std::vector<uint64_t> pal;
	NoteSoaRansDecoder rans;
	NoteSoaStreamAdaptive adaptive;
	NoteSoaOrder1RansDecoder order1;
	const uint8_t* rawPtr = nullptr;
	const uint8_t* rawEnd = nullptr;
	bool bad = false;

	bool init(const uint8_t*& p, const uint8_t* end, uint32_t count) {
		if (!p || p >= end || count == 0u) return false;
		bad = false;
		mode = *p++;
		constant = 0;
		K = 0;
		remaining = count;
		pal.clear();
		rans = NoteSoaRansDecoder();
		adaptive.clear();
		order1.clear();
		rawPtr = nullptr;
		rawEnd = nullptr;
		if (mode == 0u) {
			if (!noteSoaReadVarU64(p, end, constant)) return false;
			return true;
		}
		if (mode == 1u || mode == 3u || mode == 4u) {
			uint64_t kv = 0;
			if (!noteSoaReadVarU64(p, end, kv) || kv < 2u || kv > kNoteSoaStreamMaxPalette || kv > count)
				return false;
			K = (uint32_t)kv;
			pal.resize(K);
			uint64_t prev = 0;
			for (uint32_t s = 0; s < K; ++s) {
				uint64_t v = 0;
				if (!noteSoaReadVarU64(p, end, v)) return false;
				if (s > 0u) {
					if (v == 0u || v > UINT64_MAX - prev) return false;
					prev += v;
				} else {
					prev = v;
				}
				pal[s] = prev;
			}
			if (mode == 1u) return noteSoaStreamInitRans(rans, p, end, K, count);
			if (mode == 4u) return order1.begin(p, end, K, count);
			uint64_t lv = 0;
			if (!noteSoaReadVarU64(p, end, lv) || lv == 0u || lv > (uint64_t)(end - p)) return false;
			if (!adaptive.begin(p, (size_t)lv, K)) return false;
			p += (size_t)lv;
			return true;
		}
		if (mode == 2u) {
			rawPtr = p;
			for (uint32_t k = 0; k < count; ++k) {
				uint64_t v = 0;
				if (!noteSoaReadVarU64(p, end, v)) return false;
			}
			rawEnd = p;
			return true;
		}
		return false;
	}

	inline bool next(uint64_t& out) {
		if (bad || remaining == 0u) {
			bad = true;
			return false;
		}
		if (mode == 0u) {
			--remaining;
			out = constant;
			return true;
		}
		if (mode == 1u) {
			if (rans.bad) {
				bad = true;
				return false;
			}
			const uint32_t sym = rans.next();
			if (rans.bad || sym >= K) {
				bad = true;
				return false;
			}
			--remaining;
			if (remaining == 0u && !rans.done()) {
				bad = true;
				return false;
			}
			out = pal[sym];
			return true;
		}
		if (mode == 2u) {
			const uint8_t* q = rawPtr;
			uint64_t v = 0;
			if (!noteSoaReadVarU64(q, rawEnd, v)) {
				bad = true;
				return false;
			}
			rawPtr = q;
			--remaining;
			if (remaining == 0u && rawPtr != rawEnd) {
				bad = true;
				return false;
			}
			out = v;
			return true;
		}
		if (mode == 3u) {
			uint32_t sym = 0;
			if (!adaptive.next(sym) || sym >= K) {
				bad = true;
				return false;
			}
			--remaining;
			out = pal[sym];
			return true;
		}
		if (mode == 4u) {
			uint32_t sym = 0;
			if (!order1.next(sym) || sym >= K) {
				bad = true;
				return false;
			}
			--remaining;
			out = pal[sym];
			return true;
		}
		bad = true;
		return false;
	}
};

struct NoteSoaStreamDurDecoder {
	uint8_t mode = 0;
	uint64_t constant = 0;
	uint32_t K = 0;
	uint32_t remaining = 0;
	std::vector<uint64_t> pal;
	NoteSoaRansDecoder rans;
	const uint8_t* rawPtr = nullptr;
	const uint8_t* rawEnd = nullptr;
	bool bad = false;

	bool init(const uint8_t*& p, const uint8_t* end, uint32_t count) {
		if (!p || p >= end || count == 0u) return false;
		bad = false;
		mode = *p++;
		constant = 0;
		K = 0;
		remaining = count;
		pal.clear();
		rans = NoteSoaRansDecoder();
		rawPtr = nullptr;
		rawEnd = nullptr;
		if (mode == 0u) {
			if ((size_t)(end - p) < 8u) return false;
			constant = noteSoaReadLE64(p);
			p += 8;
			return true;
		}
		if (mode == 1u) {
			uint64_t tv = 0;
			if (!noteSoaReadVarU64(p, end, tv) || tv == 0u || tv > (uint64_t)INT64_MAX) return false;
			const double d = noteSoaPosOfTick((int64_t)tv);
			if (!std::isfinite(d) || !(d > 0.0)) return false;
			constant = noteSoaBits(d);
			return true;
		}
		if (mode == 2u || mode == 3u) {
			uint64_t kv = 0;
			if (!noteSoaReadVarU64(p, end, kv) || kv < 2u || kv > kNoteSoaStreamMaxPalette || kv > count)
				return false;
			K = (uint32_t)kv;
			pal.resize(K);
			if (mode == 2u) {
				for (uint32_t s = 0; s < K; ++s) {
					if ((size_t)(end - p) < 8u) return false;
					pal[s] = noteSoaReadLE64(p);
					p += 8;
					if (s > 0u && pal[s] <= pal[s - 1u]) return false;
				}
			} else {
				uint64_t unit = 0;
				if (!noteSoaReadVarU64(p, end, unit) || unit == 0u) return false;
				uint64_t prevTick = 0;
				uint64_t prevScaled = 0;
				for (uint32_t s = 0; s < K; ++s) {
					uint64_t v = 0;
					if (!noteSoaReadVarU64(p, end, v)) return false;
					if (s > 0u) {
						if (v == 0u || v > UINT64_MAX - prevScaled) return false;
						prevScaled += v;
					} else {
						prevScaled = v;
					}
					if (prevScaled == 0u || prevScaled > (uint64_t)INT64_MAX / unit) return false;
					const uint64_t tick = prevScaled * unit;
					if (s > 0u && tick <= prevTick) return false;
					prevTick = tick;
					const double d = noteSoaPosOfTick((int64_t)tick);
					if (!std::isfinite(d) || !(d > 0.0)) return false;
					pal[s] = noteSoaBits(d);
				}
			}
			return noteSoaStreamInitRans(rans, p, end, K, count);
		}
		if (mode == 4u) {
			if ((uint64_t)count * 8u > (uint64_t)(end - p)) return false;
			rawPtr = p;
			const uint8_t* q = p;
			for (uint32_t k = 0; k < count; ++k) {
				const double d = noteSoaDouble(noteSoaReadLE64(q));
				if (!std::isfinite(d) || !(d > 0.0)) return false;
				q += 8;
			}
			rawEnd = q;
			p = q;
			return true;
		}
		if (mode == 5u) {
			rawPtr = p;
			const uint8_t* q = p;
			for (uint32_t k = 0; k < count; ++k) {
				uint64_t tv = 0;
				if (!noteSoaReadVarU64(q, end, tv) || tv == 0u || tv > (uint64_t)INT64_MAX) return false;
				const double d = noteSoaPosOfTick((int64_t)tv);
				if (!std::isfinite(d) || !(d > 0.0)) return false;
			}
			rawEnd = q;
			p = q;
			return true;
		}
		return false;
	}

	inline bool next(uint64_t& out) {
		if (bad || remaining == 0u) {
			bad = true;
			return false;
		}
		if (mode == 0u || mode == 1u) {
			--remaining;
			out = constant;
			return true;
		}
		if (mode == 2u || mode == 3u) {
			if (rans.bad) {
				bad = true;
				return false;
			}
			const uint32_t sym = rans.next();
			if (rans.bad || sym >= K) {
				bad = true;
				return false;
			}
			--remaining;
			if (remaining == 0u && !rans.done()) {
				bad = true;
				return false;
			}
			out = pal[sym];
			return true;
		}
		if (mode == 4u) {
			if ((size_t)(rawEnd - rawPtr) < 8u) {
				bad = true;
				return false;
			}
			out = noteSoaReadLE64(rawPtr);
			rawPtr += 8;
			--remaining;
			if (remaining == 0u && rawPtr != rawEnd) {
				bad = true;
				return false;
			}
			return true;
		}
		if (mode == 5u) {
			const uint8_t* q = rawPtr;
			uint64_t tv = 0;
			if (!noteSoaReadVarU64(q, rawEnd, tv) || tv == 0u || tv > (uint64_t)INT64_MAX) {
				bad = true;
				return false;
			}
			const double d = noteSoaPosOfTick((int64_t)tv);
			if (!std::isfinite(d) || !(d > 0.0)) {
				bad = true;
				return false;
			}
			rawPtr = q;
			--remaining;
			if (remaining == 0u && rawPtr != rawEnd) {
				bad = true;
				return false;
			}
			out = noteSoaBits(d);
			return true;
		}
		bad = true;
		return false;
	}
};

static inline bool noteSoaDecodeAdaptiveSymbols(const uint8_t* data, size_t len,
		uint32_t count, uint32_t K, uint8_t* out) {
	if (!data || !out || len == 0u || count == 0u || K < 2u || K > 256u) return false;
	NoteSoaStreamAdaptive dec;
	if (!dec.begin(data, len, K)) return false;
	for (uint32_t k = 0; k < count; ++k) {
		uint32_t sym = 0u;
		if (!dec.next(sym) || sym >= K) return false;
		out[k] = (uint8_t)sym;
	}
	return true;
}

static inline bool noteSoaDecodeU32Channel(const uint8_t*& p, const uint8_t* end,
		uint32_t count, uint32_t* out) {
	if (p >= end || !out) return false;
	const uint8_t mode = *p++;
	if (mode == 0u) {
		uint64_t v = 0;
		if (!noteSoaReadVarU64(p, end, v) || v > 0xFFFFFFFFull) return false;
		for (uint32_t k = 0; k < count; ++k) out[k] = (uint32_t)v;
		return true;
	}
	if (mode == 1u) {
		uint64_t kv = 0;
		if (!noteSoaReadVarU64(p, end, kv) || kv < 2u || kv > kNoteSoaStreamMaxPalette
				|| kv > count) return false;
		const uint32_t K = (uint32_t)kv;
		uint32_t pal[256];
		for (uint32_t s = 0; s < K; ++s) {
			uint64_t v = 0;
			if (!noteSoaReadVarU64(p, end, v) || v > 0xFFFFFFFFull) return false;
			pal[s] = (uint32_t)v;
			if (s > 0u && pal[s] <= pal[s - 1u]) return false;
		}
		uint32_t counts[256];
		uint32_t sum = 0;
		for (uint32_t s = 0; s < K; ++s) {
			uint64_t c = 0;
			if (!noteSoaReadVarU64(p, end, c) || c == 0u || c > count) return false;
			if ((uint32_t)c > count - sum) return false;
			counts[s] = (uint32_t)c;
			sum += (uint32_t)c;
		}
		if (sum != count) return false;
		const uint32_t scaleBits = noteSoaFreqScaleBits(K);
		uint16_t freq[256];
		uint16_t cum[256];
		if (!noteSoaBuildFreqsCounts(counts, K, count, scaleBits, freq, cum)) return false;
		NoteSoaRansDecoder dec;
		if (!dec.begin(p, end, K, freq, cum)) return false;
		for (uint32_t k = 0; k < count; ++k) {
			const uint32_t sym = dec.next();
			if (sym >= K) return false;
			out[k] = pal[sym];
		}
		return dec.done();
	}
	if (mode == 2u) {
		for (uint32_t k = 0; k < count; ++k) {
			uint64_t v = 0;
			if (!noteSoaReadVarU64(p, end, v) || v > 0xFFFFFFFFull) return false;
			out[k] = (uint32_t)v;
		}
		return true;
	}
	if (mode == 3u) {
		uint64_t kv = 0;
		if (!noteSoaReadVarU64(p, end, kv) || kv < 2u || kv > kNoteSoaStreamMaxPalette
				|| kv > count) return false;
		const uint32_t K = (uint32_t)kv;
		uint32_t pal[256];
		uint64_t prev = 0;
		for (uint32_t s = 0; s < K; ++s) {
			uint64_t v = 0;
			if (!noteSoaReadVarU64(p, end, v)) return false;
			if (s > 0u) {
				if (v == 0u || v > UINT64_MAX - prev) return false;
				prev += v;
			} else {
				prev = v;
			}
			if (prev > 0xFFFFFFFFull) return false;
			pal[s] = (uint32_t)prev;
		}
		uint64_t lv = 0;
		if (!noteSoaReadVarU64(p, end, lv) || lv == 0u || lv > (uint64_t)(end - p)) return false;
		static thread_local std::vector<uint8_t> ids;
		ids.resize(count);
		if (!noteSoaDecodeAdaptiveSymbols(p, (size_t)lv, count, K, ids.data())) return false;
		p += (size_t)lv;
		for (uint32_t k = 0; k < count; ++k) {
			if (ids[k] >= K) return false;
			out[k] = pal[ids[k]];
		}
		return true;
	}
	if (mode == 4u) {
		uint64_t kv = 0;
		if (!noteSoaReadVarU64(p, end, kv) || kv < 2u || kv > kNoteSoaStreamMaxPalette
				|| kv > count) return false;
		const uint32_t K = (uint32_t)kv;
		uint32_t pal[256];
		uint64_t prev = 0;
		for (uint32_t s = 0; s < K; ++s) {
			uint64_t v = 0;
			if (!noteSoaReadVarU64(p, end, v)) return false;
			if (s > 0u) {
				if (v == 0u || v > UINT64_MAX - prev) return false;
				prev += v;
			} else {
				prev = v;
			}
			if (prev > 0xFFFFFFFFull) return false;
			pal[s] = (uint32_t)prev;
		}
		NoteSoaOrder1RansDecoder dec;
		if (!dec.begin(p, end, K, count)) return false;
		for (uint32_t k = 0; k < count; ++k) {
			uint32_t sym = 0;
			if (!dec.next(sym) || sym >= K) return false;
			out[k] = pal[sym];
		}
		return true;
	}
	return false;
}

static inline bool noteSoaDecodeU64Channel(const uint8_t*& p, const uint8_t* end,
		uint32_t count, uint64_t* out) {
	if (p >= end || !out) return false;
	const uint8_t mode = *p++;
	if (mode == 0u) {
		uint64_t v = 0;
		if (!noteSoaReadVarU64(p, end, v)) return false;
		for (uint32_t k = 0; k < count; ++k) out[k] = v;
		return true;
	}
	if (mode == 1u || mode == 3u || mode == 4u) {
		uint64_t kv = 0;
		if (!noteSoaReadVarU64(p, end, kv) || kv < 2u || kv > kNoteSoaStreamMaxPalette
				|| kv > count) return false;
		const uint32_t K = (uint32_t)kv;
		uint64_t pal[256];
		uint64_t prev = 0;
		for (uint32_t s = 0; s < K; ++s) {
			uint64_t v = 0;
			if (!noteSoaReadVarU64(p, end, v)) return false;
			if (s > 0u) {
				if (v == 0u || v > UINT64_MAX - prev) return false;
				prev += v;
			} else {
				prev = v;
			}
			pal[s] = prev;
		}
		if (mode == 1u) {
			uint32_t counts[256];
			uint32_t sum = 0;
			for (uint32_t s = 0; s < K; ++s) {
				uint64_t c = 0;
				if (!noteSoaReadVarU64(p, end, c) || c == 0u || c > count) return false;
				if ((uint32_t)c > count - sum) return false;
				counts[s] = (uint32_t)c;
				sum += (uint32_t)c;
			}
			if (sum != count) return false;
			const uint32_t scaleBits = noteSoaFreqScaleBits(K);
			uint16_t freq[256];
			uint16_t cum[256];
			if (!noteSoaBuildFreqsCounts(counts, K, count, scaleBits, freq, cum)) return false;
			NoteSoaRansDecoder dec;
			if (!dec.begin(p, end, K, freq, cum)) return false;
			for (uint32_t k = 0; k < count; ++k) {
				const uint32_t sym = dec.next();
				if (sym >= K) return false;
				out[k] = pal[sym];
			}
			return dec.done();
		}
		if (mode == 4u) {
			NoteSoaOrder1RansDecoder dec;
			if (!dec.begin(p, end, K, count)) return false;
			for (uint32_t k = 0; k < count; ++k) {
				uint32_t sym = 0;
				if (!dec.next(sym) || sym >= K) return false;
				out[k] = pal[sym];
			}
			return true;
		}
		uint64_t lv = 0;
		if (!noteSoaReadVarU64(p, end, lv) || lv == 0u || lv > (uint64_t)(end - p)) return false;
		static thread_local std::vector<uint8_t> ids;
		ids.resize(count);
		if (!noteSoaDecodeAdaptiveSymbols(p, (size_t)lv, count, K, ids.data())) return false;
		p += (size_t)lv;
		for (uint32_t k = 0; k < count; ++k) {
			if (ids[k] >= K) return false;
			out[k] = pal[ids[k]];
		}
		return true;
	}
	if (mode == 2u) {
		for (uint32_t k = 0; k < count; ++k) {
			if (!noteSoaReadVarU64(p, end, out[k])) return false;
		}
		return true;
	}
	return false;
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
		double kind = 0.0;
	};
	struct HeapNode {
		double pos = 0.0;
		uint32_t slab = 0;
		uint32_t entry = 0;
	};
	struct StreamState {
		bool active = false;
		uint32_t count = 0;
		uint32_t emitted = 0;
		uint64_t after = 0;
		bool tickMode = false;
		bool hasDur = false;
		bool posRaw = false;
		bool tickSorted = false;
		bool tickResidual = false;
		bool posAdaptive = false;
		bool fieldsCombined = false;
		const uint8_t* posRawPtr = nullptr;
		uint32_t posK = 0;
		std::vector<uint64_t> posPal;
		uint32_t posSymbolsLeft = 0;
		std::unique_ptr<NoteSoaRansDecoder> posRans;
		std::unique_ptr<NoteSoaStreamAdaptive> posAdapt;
		std::unique_ptr<NoteSoaOrder1RansDecoder> posOrder1;
		int64_t posFirstTick = 0;
		int64_t posCurTick = 0;
		uint64_t posFirstKey = 0;
		uint64_t posCurKey = 0;
		std::unique_ptr<NoteSoaStreamU64Decoder> posResidual;
		std::unique_ptr<NoteSoaStreamU64Decoder> fieldCombined;
		std::unique_ptr<NoteSoaStreamU32Decoder> fieldLane;
		std::unique_ptr<NoteSoaStreamU32Decoder> fieldType;
		std::unique_ptr<NoteSoaStreamU32Decoder> fieldIdx;
		std::unique_ptr<NoteSoaStreamU32Decoder> durSupport;
		std::unique_ptr<NoteSoaStreamDurDecoder> durValues;

		void reset() {
			active = false;
			count = 0;
			emitted = 0;
			after = 0;
			tickMode = false;
			hasDur = false;
			posRaw = false;
			tickSorted = false;
			tickResidual = false;
			posAdaptive = false;
			fieldsCombined = false;
			posRawPtr = nullptr;
			posK = 0;
			posPal.clear();
			posSymbolsLeft = 0;
			posRans.reset();
			posAdapt.reset();
			posOrder1.reset();
			posFirstTick = 0;
			posCurTick = 0;
			posFirstKey = 0;
			posCurKey = 0;
			posResidual.reset();
			fieldCombined.reset();
			fieldLane.reset();
			fieldType.reset();
			fieldIdx.reset();
			durSupport.reset();
			durValues.reset();
		}
	};

	const double* elems = nullptr;
	uint64_t elemCount = 0;
	uint64_t at = 0;
	uint64_t commands = 0;
	uint64_t masks = 0;
	uint64_t ranges = 0;
	uint64_t streams = 0;
	bool ok = true;

	std::vector<Slab> slabs_;
	std::vector<Entry> entries_;
	std::vector<HeapNode> heap_;
	bool parsed_ = false;
	bool inlineMode_ = false;
	bool streamMode_ = false;
	bool lazyStream_ = false;
	uint64_t streamNotes_ = 0;
	uint64_t emitted_ = 0;
	uint64_t inlineEntry_ = 0;
	uint32_t inlineSlab_ = 0;
	std::vector<uint32_t> u32Scratch_;
	std::vector<uint64_t> u64Scratch_;
	std::vector<uint32_t> durIdx_;
	std::vector<uint8_t> posAdaptiveSyms_;
	std::vector<StreamState> streamState_;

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

	void releaseData() {
		std::vector<Slab>().swap(slabs_);
		std::vector<Entry>().swap(entries_);
		std::vector<HeapNode>().swap(heap_);
		std::vector<StreamState>().swap(streamState_);
		std::vector<uint32_t>().swap(u32Scratch_);
		std::vector<uint64_t>().swap(u64Scratch_);
		std::vector<uint32_t>().swap(durIdx_);
		std::vector<uint8_t>().swap(posAdaptiveSyms_);
	}

	void clearScan() {
		releaseData();
		parsed_ = false;
		inlineMode_ = false;
		streamMode_ = false;
		lazyStream_ = false;
		streamNotes_ = 0;
		emitted_ = 0;
		inlineEntry_ = 0;
		inlineSlab_ = 0;
	}

	bool parseStreamChunk(uint64_t tagAt) {
		if (!elems || tagAt >= elemCount) return false;
		const uint64_t bits = noteSoaElemU64(elems, tagAt);
		if (noteSoaCmdKindBits(bits) != kNoteSoaCmdStream) return false;
		if (((bits >> 32u) & 0xFFFFull) != 0u) return false;
		const uint32_t slots = (uint32_t)(bits & 0xFFFFFFFFull);
		if (slots == 0u || (uint64_t)slots > elemCount - tagAt - 1u) return false;
		const uint8_t* p = reinterpret_cast<const uint8_t*>(elems + tagAt + 1u);
		const uint8_t* end = p + (size_t)slots * 8u;
		if (p >= end) return false;
		if (streamState_.empty()) streamState_.resize(1u);
		StreamState& st = streamState_[0];
		st.reset();
		const uint8_t flags = *p++;
		if ((flags & ~0x7Fu) != 0u) return false;
		st.tickMode = (flags & 1u) != 0u;
		st.hasDur = (flags & 2u) != 0u;
		st.posRaw = (flags & 4u) != 0u;
		st.tickSorted = (flags & 8u) != 0u;
		st.tickResidual = (flags & 16u) != 0u;
		st.posAdaptive = (flags & 32u) != 0u;
		st.fieldsCombined = (flags & 64u) != 0u;
		if (st.posRaw && st.tickMode) return false;
		if (st.tickSorted && (!st.tickMode || st.posRaw)) return false;
		if (st.tickResidual && (!st.tickMode || st.posRaw)) return false;
		if (st.posAdaptive && st.posRaw) return false;
		uint64_t lv = 0;
		if (!noteSoaReadVarU64(p, end, lv) || lv == 0u || lv > (uint64_t)kNoteSoaStreamMaxNotes) return false;
		const uint32_t count = (uint32_t)lv;
		if (st.posAdaptive && count < 3u) return false;
		st.count = count;
		if (st.posRaw) {
			if ((uint64_t)count * 8u > (uint64_t)(end - p)) return false;
			const uint8_t* rawStart = p;
			for (uint32_t k = 0; k < count; ++k) {
				const double pos = noteSoaDouble(noteSoaReadLE64(p));
				if (!std::isfinite(pos)) return false;
				p += 8;
			}
			st.posRawPtr = rawStart;
		} else if (st.tickMode) {
			uint64_t zz = 0;
			if (!noteSoaReadVarU64(p, end, zz)) return false;
			st.posFirstTick = noteSoaUnZigZag(zz);
			st.posCurTick = st.posFirstTick;
			if (count >= 2u) {
				uint64_t kv = 0;
				if (!noteSoaReadVarU64(p, end, kv)) return false;
				bool order1 = false;
				if (kv > kNoteSoaStreamMaxPalette) {
					if (st.posAdaptive || kv < 256u + 2u || kv > 256u + kNoteSoaStreamMaxPalette) return false;
					kv -= 256u;
					order1 = true;
				}
				if (kv == 0u || kv > kNoteSoaStreamMaxPalette || kv > (uint64_t)(count - 1u)) return false;
				const uint32_t K = (uint32_t)kv;
				if (st.posAdaptive && K == 1u) return false;
				st.posK = K;
				st.posPal.resize(K);
				if (st.tickSorted) {
					if (K == 1u) {
						if (!noteSoaReadVarU64(p, end, st.posPal[0])) return false;
					} else {
						uint64_t unit = 0;
						if (!noteSoaReadVarU64(p, end, unit) || unit == 0u) return false;
						uint64_t prevScaled = 0;
						for (uint32_t s = 0; s < K; ++s) {
							uint64_t v = 0;
							if (!noteSoaReadVarU64(p, end, v)) return false;
							if (s > 0u) {
								if (v == 0u || v > UINT64_MAX - prevScaled) return false;
								prevScaled += v;
							} else {
								prevScaled = v;
							}
							if (prevScaled > UINT64_MAX / unit) return false;
							st.posPal[s] = prevScaled * unit;
							if (s > 0u && st.posPal[s] <= st.posPal[s - 1u]) return false;
						}
					}
				} else {
					uint64_t prev = 0;
					for (uint32_t s = 0; s < K; ++s) {
						uint64_t v = 0;
						if (!noteSoaReadVarU64(p, end, v)) return false;
						if (s > 0u) {
							if (v == 0u || v > UINT64_MAX - prev) return false;
							prev += v;
						} else {
							prev = v;
						}
						st.posPal[s] = prev;
					}
				}
				if (K > 1u) {
					st.posSymbolsLeft = count - 1u;
					if (st.posAdaptive) {
						uint64_t lvAdapt = 0;
						if (!noteSoaReadVarU64(p, end, lvAdapt) || lvAdapt == 0u
								|| lvAdapt > (uint64_t)(end - p)) return false;
						st.posAdapt = std::make_unique<NoteSoaStreamAdaptive>();
						if (!st.posAdapt->begin(p, (size_t)lvAdapt, K)) return false;
						p += (size_t)lvAdapt;
					} else if (order1) {
						st.posOrder1 = std::make_unique<NoteSoaOrder1RansDecoder>();
						if (!st.posOrder1->begin(p, end, K, count - 1u)) return false;
					} else {
						st.posRans = std::make_unique<NoteSoaRansDecoder>();
						if (!noteSoaStreamInitRans(*st.posRans, p, end, K, count - 1u)) return false;
					}
				}
			}
			if (st.tickResidual) {
				st.posResidual = std::make_unique<NoteSoaStreamU64Decoder>();
				if (!st.posResidual->init(p, end, count)) return false;
			}
		} else {
			if ((size_t)(end - p) < 8u) return false;
			st.posFirstKey = noteSoaReadLE64(p);
			p += 8;
			st.posCurKey = st.posFirstKey;
			if (count >= 2u) {
				uint64_t kv = 0;
				if (!noteSoaReadVarU64(p, end, kv)) return false;
				bool order1 = false;
				if (kv > kNoteSoaStreamMaxPalette) {
					if (st.posAdaptive || kv < 256u + 2u || kv > 256u + kNoteSoaStreamMaxPalette) return false;
					kv -= 256u;
					order1 = true;
				}
				if (kv == 0u || kv > kNoteSoaStreamMaxPalette || kv > (uint64_t)(count - 1u)) return false;
				const uint32_t K = (uint32_t)kv;
				if (st.posAdaptive && K == 1u) return false;
				st.posK = K;
				st.posPal.resize(K);
				uint64_t prev = 0;
				for (uint32_t s = 0; s < K; ++s) {
					uint64_t v = 0;
					if (!noteSoaReadVarU64(p, end, v)) return false;
					if (s > 0u) {
						if (v == 0u || v > UINT64_MAX - prev) return false;
						prev += v;
					} else {
						prev = v;
					}
					st.posPal[s] = prev;
				}
				if (K > 1u) {
					st.posSymbolsLeft = count - 1u;
					if (st.posAdaptive) {
						uint64_t lvAdapt = 0;
						if (!noteSoaReadVarU64(p, end, lvAdapt) || lvAdapt == 0u
								|| lvAdapt > (uint64_t)(end - p)) return false;
						st.posAdapt = std::make_unique<NoteSoaStreamAdaptive>();
						if (!st.posAdapt->begin(p, (size_t)lvAdapt, K)) return false;
						p += (size_t)lvAdapt;
					} else if (order1) {
						st.posOrder1 = std::make_unique<NoteSoaOrder1RansDecoder>();
						if (!st.posOrder1->begin(p, end, K, count - 1u)) return false;
					} else {
						st.posRans = std::make_unique<NoteSoaRansDecoder>();
						if (!noteSoaStreamInitRans(*st.posRans, p, end, K, count - 1u)) return false;
					}
				}
			}
		}
		if (st.fieldsCombined) {
			st.fieldCombined = std::make_unique<NoteSoaStreamU64Decoder>();
			if (!st.fieldCombined->init(p, end, count)) return false;
		} else {
			st.fieldLane = std::make_unique<NoteSoaStreamU32Decoder>();
			st.fieldType = std::make_unique<NoteSoaStreamU32Decoder>();
			st.fieldIdx = std::make_unique<NoteSoaStreamU32Decoder>();
			if (!st.fieldLane->init(p, end, count)) return false;
			if (!st.fieldType->init(p, end, count)) return false;
			if (!st.fieldIdx->init(p, end, count)) return false;
		}
		if (st.hasDur) {
			const uint8_t* supportStart = p;
			st.durSupport = std::make_unique<NoteSoaStreamU32Decoder>();
			if (!st.durSupport->init(p, end, count)) return false;
			const uint8_t* afterSupport = p;
			uint32_t ones = 0;
			for (uint32_t k = 0; k < count; ++k) {
				uint32_t v = 0;
				if (!st.durSupport->next(v)) return false;
				if (v > 1u) return false;
				if (v == 1u) ++ones;
			}
			if (ones == 0u) return false;
			const uint8_t* q = supportStart;
			if (!st.durSupport->init(q, end, count)) return false;
			if (q != afterSupport) return false;
			p = afterSupport;
			st.durValues = std::make_unique<NoteSoaStreamDurDecoder>();
			if (!st.durValues->init(p, end, ones)) return false;
		}
		for (const uint8_t* q = p; q < end; ++q)
			if (*q != 0u) return false;
		st.active = true;
		st.after = tagAt + 1u + (uint64_t)slots;
		return true;
	}

	bool decodeLazyNote(NoteSoaNote& out) {
		StreamState& st = streamState_[0];
		const uint32_t k = st.emitted;
		double pos = 0.0;
		if (st.posRaw) {
			pos = noteSoaDouble(noteSoaReadLE64(st.posRawPtr + (size_t)k * 8u));
			if (!std::isfinite(pos)) return false;
		} else if (st.tickMode) {
			if (k == 0u) {
				st.posCurTick = st.posFirstTick;
				pos = noteSoaPosOfTick(st.posCurTick);
			} else {
				uint64_t code = 0;
				if (st.posK == 1u) {
					code = st.posPal[0];
				} else {
					uint32_t sym = 0;
					if (st.posAdaptive) {
						if (!st.posAdapt || !st.posAdapt->next(sym)) return false;
					} else if (st.posOrder1) {
						if (!st.posOrder1->next(sym)) return false;
					} else {
						if (!st.posRans || st.posRans->bad) return false;
						sym = st.posRans->next();
						if (st.posRans->bad) return false;
					}
					if (sym >= st.posK) return false;
					code = st.posPal[sym];
					if (st.posSymbolsLeft > 0u) --st.posSymbolsLeft;
					if (st.posSymbolsLeft == 0u && !st.posAdaptive && !st.posOrder1
							&& (!st.posRans || !st.posRans->done())) return false;
				}
				if (st.tickSorted) {
					const uint64_t room = (uint64_t)INT64_MAX - (uint64_t)st.posCurTick;
					if (code > room) return false;
					st.posCurTick = (int64_t)((uint64_t)st.posCurTick + code);
				} else {
					const int64_t d = noteSoaUnZigZag(code);
					if ((d > 0 && st.posCurTick > INT64_MAX - d)
							|| (d < 0 && st.posCurTick < INT64_MIN - d)) return false;
					st.posCurTick += d;
				}
				pos = noteSoaPosOfTick(st.posCurTick);
			}
			if (!std::isfinite(pos)) return false;
			if (st.tickResidual) {
				uint64_t rv = 0;
				if (!st.posResidual || !st.posResidual->next(rv)) return false;
				uint64_t key = noteSoaKeyFromBits(noteSoaBits(pos));
				const int64_t d = noteSoaUnZigZag(rv);
				key += (uint64_t)d;
				const double ex = noteSoaDouble(noteSoaBitsFromKey(key));
				if (!std::isfinite(ex)) return false;
				pos = ex;
			}
		} else {
			if (k == 0u) {
				st.posCurKey = st.posFirstKey;
			} else {
				uint64_t code = 0;
				if (st.posK == 1u) {
					code = st.posPal[0];
				} else {
					uint32_t sym = 0;
					if (st.posAdaptive) {
						if (!st.posAdapt || !st.posAdapt->next(sym)) return false;
					} else if (st.posOrder1) {
						if (!st.posOrder1->next(sym)) return false;
					} else {
						if (!st.posRans || st.posRans->bad) return false;
						sym = st.posRans->next();
						if (st.posRans->bad) return false;
					}
					if (sym >= st.posK) return false;
					code = st.posPal[sym];
					if (st.posSymbolsLeft > 0u) --st.posSymbolsLeft;
					if (st.posSymbolsLeft == 0u && !st.posAdaptive && !st.posOrder1
							&& (!st.posRans || !st.posRans->done())) return false;
				}
				st.posCurKey += code;
			}
			pos = noteSoaDouble(noteSoaBitsFromKey(st.posCurKey));
			if (!std::isfinite(pos)) return false;
		}
		uint64_t kind = 0;
		if (st.fieldsCombined) {
			if (!st.fieldCombined || !st.fieldCombined->next(kind)) return false;
		} else {
			uint32_t lane = 0, type = 0, idx = 0;
			if (!st.fieldLane || !st.fieldLane->next(lane) || lane > 0xFFu) return false;
			if (!st.fieldType || !st.fieldType->next(type) || type > 0xFFFFFFu) return false;
			if (!st.fieldIdx || !st.fieldIdx->next(idx)) return false;
			kind = ((uint64_t)idx << 32u) | ((uint64_t)type << 8u) | (uint64_t)lane;
		}
		double dur = 0.0;
		if (st.hasDur) {
			uint32_t sv = 0;
			if (!st.durSupport || !st.durSupport->next(sv) || sv > 1u) return false;
			if (sv == 1u) {
				uint64_t bits = 0;
				if (!st.durValues || !st.durValues->next(bits)) return false;
				const double d = noteSoaDouble(bits);
				if (!std::isfinite(d) || !(d > 0.0)) return false;
				dur = d;
			}
		}
		out.pos = pos;
		out.dur = dur;
		out.idx = (uint32_t)(kind >> 32u);
		out.type = (uint32_t)((kind >> 8u) & 0xFFFFFFu);
		out.lane = (uint32_t)(kind & 0xFFu);
		++st.emitted;
		++emitted_;
		return true;
	}

	bool decodeDurChannel(const uint8_t*& p, const uint8_t* end, uint32_t count, uint64_t* out) {
		if (p >= end || !out || count == 0u) return false;
		const uint8_t mode = *p++;
		if (mode == 0u) {
			if ((size_t)(end - p) < 8u) return false;
			const uint64_t bits = noteSoaReadLE64(p);
			p += 8;
			for (uint32_t k = 0; k < count; ++k) out[k] = bits;
			return true;
		}
		if (mode == 1u) {
			uint64_t tv = 0;
			if (!noteSoaReadVarU64(p, end, tv) || tv == 0u || tv > (uint64_t)INT64_MAX) return false;
			const double d = noteSoaPosOfTick((int64_t)tv);
			if (!std::isfinite(d) || !(d > 0.0)) return false;
			const uint64_t bits = noteSoaBits(d);
			for (uint32_t k = 0; k < count; ++k) out[k] = bits;
			return true;
		}
		if (mode == 2u || mode == 3u) {
			uint64_t kv = 0;
			if (!noteSoaReadVarU64(p, end, kv) || kv < 2u || kv > kNoteSoaStreamMaxPalette || kv > count)
				return false;
			const uint32_t K = (uint32_t)kv;
			uint64_t pal[256];
			if (mode == 2u) {
				for (uint32_t s = 0; s < K; ++s) {
					if ((size_t)(end - p) < 8u) return false;
					pal[s] = noteSoaReadLE64(p);
					p += 8;
					if (s > 0u && pal[s] <= pal[s - 1u]) return false;
				}
			} else {
				uint64_t unit = 0;
				if (!noteSoaReadVarU64(p, end, unit) || unit == 0u) return false;
				uint64_t prevTick = 0;
				uint64_t prevScaled = 0;
				for (uint32_t s = 0; s < K; ++s) {
					uint64_t v = 0;
					if (!noteSoaReadVarU64(p, end, v)) return false;
					if (s > 0u) {
						if (v == 0u || v > UINT64_MAX - prevScaled) return false;
						prevScaled += v;
					} else {
						prevScaled = v;
					}
					if (prevScaled == 0u || prevScaled > (uint64_t)INT64_MAX / unit) return false;
					const uint64_t tick = prevScaled * unit;
					if (s > 0u && tick <= prevTick) return false;
					prevTick = tick;
					const double d = noteSoaPosOfTick((int64_t)tick);
					if (!std::isfinite(d) || !(d > 0.0)) return false;
					pal[s] = noteSoaBits(d);
				}
			}
			uint32_t counts[256];
			uint32_t sum = 0;
			for (uint32_t s = 0; s < K; ++s) {
				uint64_t c = 0;
				if (!noteSoaReadVarU64(p, end, c) || c == 0u || c > count) return false;
				if ((uint32_t)c > count - sum) return false;
				counts[s] = (uint32_t)c;
				sum += (uint32_t)c;
			}
			if (sum != count) return false;
			const uint32_t scaleBits = noteSoaFreqScaleBits(K);
			uint16_t freq[256];
			uint16_t cum[256];
			if (!noteSoaBuildFreqsCounts(counts, K, count, scaleBits, freq, cum)) return false;
			NoteSoaRansDecoder dec;
			if (!dec.begin(p, end, K, freq, cum)) return false;
			for (uint32_t k = 0; k < count; ++k) {
				const uint32_t sym = dec.next();
				if (sym >= K) return false;
				out[k] = pal[sym];
			}
			return dec.done();
		}
		if (mode == 4u) {
			if ((uint64_t)count * 8u > (uint64_t)(end - p)) return false;
			for (uint32_t k = 0; k < count; ++k) {
				out[k] = noteSoaReadLE64(p);
				p += 8;
			}
			return true;
		}
		if (mode == 5u) {
			for (uint32_t k = 0; k < count; ++k) {
				uint64_t tv = 0;
				if (!noteSoaReadVarU64(p, end, tv) || tv == 0u || tv > (uint64_t)INT64_MAX) return false;
				const double d = noteSoaPosOfTick((int64_t)tv);
				if (!std::isfinite(d) || !(d > 0.0)) return false;
				out[k] = noteSoaBits(d);
			}
			return true;
		}
		return false;
	}

	bool decodeStream(uint64_t bits, uint64_t& next) {
		if (((bits >> 32u) & 0xFFFFull) != 0u) return false;
		const uint32_t slots = (uint32_t)(bits & 0xFFFFFFFFull);
		if (slots == 0u) return false;
		if (next > elemCount || (uint64_t)slots > elemCount - next - 1u) return false;
		const uint8_t* p = reinterpret_cast<const uint8_t*>(elems + next + 1u);
		const uint8_t* end = p + (size_t)slots * 8u;
		if (p >= end) return false;
				const uint8_t flags = *p++;
		if ((flags & ~0x7Fu) != 0u) return false;
		const bool tickMode = (flags & 1u) != 0u;
		const bool hasDur = (flags & 2u) != 0u;
		const bool posRaw = (flags & 4u) != 0u;
		const bool tickSorted = (flags & 8u) != 0u;
		const bool tickResidual = (flags & 16u) != 0u;
		const bool posAdaptive = (flags & 32u) != 0u;
		const bool fieldsCombined = (flags & 64u) != 0u;
		if (posRaw && tickMode) return false;
		if (tickSorted && (!tickMode || posRaw)) return false;
		if (tickResidual && (!tickMode || posRaw)) return false;
		if (posAdaptive && posRaw) return false;
		uint64_t lv = 0;
		if (!noteSoaReadVarU64(p, end, lv)) return false;
		if (lv == 0u || lv > (uint64_t)kNoteSoaStreamMaxNotes) return false;
		const uint32_t count = (uint32_t)lv;
		if (posAdaptive && count < 3u) return false;
		if (entries_.size() + count > 0xFFFFFFFFu) return false;
		const size_t oldSize = entries_.size();
		entries_.resize(oldSize + count);
		Entry* const outE = entries_.data() + oldSize;
		for (uint32_t k = 0; k < count; ++k) {
			outE[k].dur = 0.0;
			outE[k].kind = 0.0;
		}
		if (posRaw) {
			if ((uint64_t)count * 8u > (uint64_t)(end - p)) return false;
			for (uint32_t k = 0; k < count; ++k) {
				const double pos = noteSoaDouble(noteSoaReadLE64(p));
				p += 8;
				if (!std::isfinite(pos)) return false;
				outE[k].pos = pos;
			}
		} else if (tickMode) {
			uint64_t zz = 0;
			if (!noteSoaReadVarU64(p, end, zz)) return false;
			const int64_t firstTick = noteSoaUnZigZag(zz);
			uint64_t pal[256];
			uint32_t K = 0;
			NoteSoaRansDecoder dec;
			NoteSoaOrder1RansDecoder o1;
			bool posOrder1 = false;
			if (count >= 2u) {
				uint64_t kv = 0;
				if (!noteSoaReadVarU64(p, end, kv)) return false;
				if (kv > kNoteSoaStreamMaxPalette) {
					if (posAdaptive || kv < 256u + 2u || kv > 256u + kNoteSoaStreamMaxPalette) return false;
					kv -= 256u;
					posOrder1 = true;
				}
				if (kv == 0u || kv > kNoteSoaStreamMaxPalette || kv > count - 1u) return false;
				K = (uint32_t)kv;
				if (posAdaptive && K == 1u) return false;
				if (tickSorted) {
					if (K == 1u) {
						if (!noteSoaReadVarU64(p, end, pal[0])) return false;
					} else {
						uint64_t unit = 0;
						if (!noteSoaReadVarU64(p, end, unit) || unit == 0u) return false;
						uint64_t prevScaled = 0;
						for (uint32_t s = 0; s < K; ++s) {
							uint64_t v = 0;
							if (!noteSoaReadVarU64(p, end, v)) return false;
							if (s > 0u) {
								if (v == 0u || v > UINT64_MAX - prevScaled) return false;
								prevScaled += v;
							} else {
								prevScaled = v;
							}
							if (prevScaled > UINT64_MAX / unit) return false;
							pal[s] = prevScaled * unit;
							if (s > 0u && pal[s] <= pal[s - 1u]) return false;
						}
					}
				} else {
					uint64_t prev = 0;
					for (uint32_t s = 0; s < K; ++s) {
						uint64_t v = 0;
						if (!noteSoaReadVarU64(p, end, v)) return false;
						if (s > 0u) {
							if (v == 0u || v > UINT64_MAX - prev) return false;
							prev += v;
						} else {
							prev = v;
						}
						pal[s] = prev;
					}
				}
				if (K > 1u) {
					if (posAdaptive) {
						uint64_t lvAdapt = 0;
						if (!noteSoaReadVarU64(p, end, lvAdapt) || lvAdapt == 0u || lvAdapt > (uint64_t)(end - p)) return false;
						posAdaptiveSyms_.resize(count - 1u);
						if (!noteSoaDecodeAdaptiveSymbols(p, (size_t)lvAdapt, count - 1u, K, posAdaptiveSyms_.data())) return false;
						p += (size_t)lvAdapt;
					} else if (posOrder1) {
						if (!o1.begin(p, end, K, count - 1u)) return false;
					} else {
						uint32_t counts[256];
						uint32_t sum = 0;
						for (uint32_t s = 0; s < K; ++s) {
							uint64_t c = 0;
							if (!noteSoaReadVarU64(p, end, c) || c == 0u || c > count - 1u) return false;
							if ((uint32_t)c > (count - 1u) - sum) return false;
							counts[s] = (uint32_t)c;
							sum += (uint32_t)c;
						}
						if (sum != count - 1u) return false;
						const uint32_t scaleBits = noteSoaFreqScaleBits(K);
						uint16_t freq[256];
						uint16_t cum[256];
						if (!noteSoaBuildFreqsCounts(counts, K, count - 1u, scaleBits, freq, cum)) return false;
						if (!dec.begin(p, end, K, freq, cum)) return false;
					}
				}
			}
			int64_t cur = firstTick;
			int64_t pendingTick = 0;
			uint32_t pendingIndex = 0;
			bool havePending = false;
			for (uint32_t k = 0; k < count; ++k) {
				if (k > 0u) {
					uint64_t code;
					if (K == 1u) code = pal[0];
					else {
						uint32_t sym = 0;
						if (posAdaptive) sym = (uint32_t)posAdaptiveSyms_[k - 1u];
						else if (posOrder1) { if (!o1.next(sym)) return false; }
						else sym = dec.next();
						if (sym >= K) return false;
						code = pal[sym];
					}
					if (tickSorted) {
						const uint64_t room = (uint64_t)INT64_MAX - (uint64_t)cur;
						if (code > room) return false;
						cur = (int64_t)((uint64_t)cur + code);
					} else {
						const int64_t d = noteSoaUnZigZag(code);
						if ((d > 0 && cur > INT64_MAX - d) || (d < 0 && cur < INT64_MIN - d)) return false;
						cur += d;
					}
				}
				if (havePending) {
					double p0 = 0.0, p1 = 0.0;
					noteSoaPosOfTickPair(pendingTick, cur, p0, p1);
					if (!std::isfinite(p0) || !std::isfinite(p1)) return false;
					outE[pendingIndex].pos = p0;
					outE[k].pos = p1;
					havePending = false;
				} else if (k + 1u == count) {
					const double p0 = noteSoaPosOfTick(cur);
					if (!std::isfinite(p0)) return false;
					outE[k].pos = p0;
				} else {
					pendingTick = cur;
					pendingIndex = k;
					havePending = true;
				}
			}
			if (K > 1u && posOrder1 && !o1.done()) return false;
			if (K > 1u && !posAdaptive && !posOrder1 && !dec.done()) return false;
			if (tickResidual) {
				u64Scratch_.resize(count);
				if (!noteSoaDecodeU64Channel(p, end, count, u64Scratch_.data())) return false;
				for (uint32_t k = 0; k < count; ++k) {
					uint64_t key = noteSoaKeyFromBits(noteSoaBits(outE[k].pos));
					const int64_t d = noteSoaUnZigZag(u64Scratch_[k]);
					key += (uint64_t)d;
					const double ex = noteSoaDouble(noteSoaBitsFromKey(key));
					if (!std::isfinite(ex)) return false;
					outE[k].pos = ex;
				}
			}
		} else {
			if ((size_t)(end - p) < 8u) return false;
			const uint64_t firstKey = noteSoaReadLE64(p);
			p += 8;
			uint64_t pal[256];
			uint32_t K = 0;
			NoteSoaRansDecoder dec;
			NoteSoaOrder1RansDecoder o1;
			bool posOrder1 = false;
			if (count >= 2u) {
				uint64_t kv = 0;
				if (!noteSoaReadVarU64(p, end, kv)) return false;
				if (kv > kNoteSoaStreamMaxPalette) {
					if (posAdaptive || kv < 256u + 2u || kv > 256u + kNoteSoaStreamMaxPalette) return false;
					kv -= 256u;
					posOrder1 = true;
				}
				if (kv == 0u || kv > kNoteSoaStreamMaxPalette || kv > count - 1u) return false;
				K = (uint32_t)kv;
				if (posAdaptive && K == 1u) return false;
				uint64_t prev = 0;
				for (uint32_t s = 0; s < K; ++s) {
					uint64_t v = 0;
					if (!noteSoaReadVarU64(p, end, v)) return false;
					if (s > 0u) {
						if (v == 0u || v > UINT64_MAX - prev) return false;
						prev += v;
					} else {
						prev = v;
					}
					pal[s] = prev;
				}
				if (K > 1u) {
					if (posAdaptive) {
						uint64_t lvAdapt = 0;
						if (!noteSoaReadVarU64(p, end, lvAdapt) || lvAdapt == 0u || lvAdapt > (uint64_t)(end - p)) return false;
						posAdaptiveSyms_.resize(count - 1u);
						if (!noteSoaDecodeAdaptiveSymbols(p, (size_t)lvAdapt, count - 1u, K, posAdaptiveSyms_.data())) return false;
						p += (size_t)lvAdapt;
					} else if (posOrder1) {
						if (!o1.begin(p, end, K, count - 1u)) return false;
					} else {
						uint32_t counts[256];
						uint32_t sum = 0;
						for (uint32_t s = 0; s < K; ++s) {
							uint64_t c = 0;
							if (!noteSoaReadVarU64(p, end, c) || c == 0u || c > count - 1u) return false;
							if ((uint32_t)c > (count - 1u) - sum) return false;
							counts[s] = (uint32_t)c;
							sum += (uint32_t)c;
						}
						if (sum != count - 1u) return false;
						const uint32_t scaleBits = noteSoaFreqScaleBits(K);
						uint16_t freq[256];
						uint16_t cum[256];
						if (!noteSoaBuildFreqsCounts(counts, K, count - 1u, scaleBits, freq, cum)) return false;
						if (!dec.begin(p, end, K, freq, cum)) return false;
					}
				}
			}
			uint64_t key = firstKey;
			for (uint32_t k = 0; k < count; ++k) {
				if (k > 0u) {
					if (K == 1u) key += pal[0];
					else {
						uint32_t sym = 0;
						if (posAdaptive) sym = (uint32_t)posAdaptiveSyms_[k - 1u];
						else if (posOrder1) { if (!o1.next(sym)) return false; }
						else sym = dec.next();
						if (sym >= K) return false;
						key += pal[sym];
					}
				}
				const double pos = noteSoaDouble(noteSoaBitsFromKey(key));
				if (!std::isfinite(pos)) return false;
				outE[k].pos = pos;
			}
			if (K > 1u && posOrder1 && !o1.done()) return false;
			if (K > 1u && !posAdaptive && !posOrder1 && !dec.done()) return false;
		}
		if (fieldsCombined) {
			u64Scratch_.resize(count);
			if (!noteSoaDecodeU64Channel(p, end, count, u64Scratch_.data())) return false;
			for (uint32_t k = 0; k < count; ++k)
				outE[k].kind = noteSoaDouble(u64Scratch_[k]);
		} else {
			u32Scratch_.resize(count);
			if (!noteSoaDecodeU32Channel(p, end, count, u32Scratch_.data())) return false;
			for (uint32_t k = 0; k < count; ++k) {
				if (u32Scratch_[k] > 0xFFu) return false;
				outE[k].kind = noteSoaDouble((uint64_t)u32Scratch_[k]);
			}
			u32Scratch_.resize(count);
			if (!noteSoaDecodeU32Channel(p, end, count, u32Scratch_.data())) return false;
			for (uint32_t k = 0; k < count; ++k) {
				if (u32Scratch_[k] > 0xFFFFFFu) return false;
				const uint64_t kv = noteSoaBits(outE[k].kind) | ((uint64_t)u32Scratch_[k] << 8u);
				outE[k].kind = noteSoaDouble(kv);
			}
			u32Scratch_.resize(count);
			if (!noteSoaDecodeU32Channel(p, end, count, u32Scratch_.data())) return false;
			for (uint32_t k = 0; k < count; ++k) {
				const uint64_t kv = noteSoaBits(outE[k].kind) | ((uint64_t)u32Scratch_[k] << 32u);
				outE[k].kind = noteSoaDouble(kv);
			}
		}
		if (hasDur) {
			u32Scratch_.resize(count);
			if (!noteSoaDecodeU32Channel(p, end, count, u32Scratch_.data())) return false;
			durIdx_.clear();
			for (uint32_t k = 0; k < count; ++k) {
				const uint32_t v = u32Scratch_[k];
				if (v > 1u) return false;
				if (v == 1u) durIdx_.push_back(k);
			}
			if (durIdx_.empty()) return false;
			u64Scratch_.resize(durIdx_.size());
			if (!decodeDurChannel(p, end, (uint32_t)durIdx_.size(), u64Scratch_.data())) return false;
			for (size_t j = 0; j < durIdx_.size(); ++j) {
				const double d = noteSoaDouble(u64Scratch_[j]);
				if (!std::isfinite(d) || !(d > 0.0)) return false;
				outE[durIdx_[j]].dur = d;
			}
		}
		for (const uint8_t* q = p; q < end; ++q)
			if (*q != 0u) return false;
		++streams;
		next += 1u + (uint64_t)slots;
		return true;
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
		const uint8_t* p = reinterpret_cast<const uint8_t*>(elems + next + 1u);
		const uint8_t* end = p + (size_t)slots * 8u;
		double durVals[kNoteSoaRangeMaxNotes];
		double posVals[kNoteSoaRangeMaxNotes];
		for (uint32_t k = 0; k < count; ++k) durVals[k] = 0.0;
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
				durVals[k] = d;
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
			posVals[0] = tickMode ? noteSoaPosOfTick(firstTick)
				: noteSoaDouble(noteSoaBitsFromKey(key));
			if (!std::isfinite(posVals[0])) return false;
		}
		if (count >= 2u) {
			if (p >= end) return false;
			const uint32_t K = (uint32_t)*p++;
			if (K == 0u || K > count - 1u || K > 127u) return false;
			uint64_t pal[128];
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
							noteSoaPosOfTickPair(tickVals[j], tickVals[j + 1u], posVals[j], posVals[j + 1u]);
						if (j < count) posVals[j] = noteSoaPosOfTick(tickVals[j]);
					} else {
						uint64_t k = key;
						posVals[0] = noteSoaDouble(noteSoaBitsFromKey(k));
						if (!std::isfinite(posVals[0])) return false;
						for (uint32_t j = 0; j < count - 1u; ++j) {
							k += d;
							posVals[j + 1u] = noteSoaDouble(noteSoaBitsFromKey(k));
							if (!std::isfinite(posVals[j + 1u])) return false;
						}
					}
				} else {
					uint64_t deltaVals[kNoteSoaRangeMaxNotes - 1u];
					const uint32_t scaleBits = noteSoaRangeScaleBits(K);
					const uint32_t M = 1u << scaleBits;
					if ((size_t)(end - p) < K) return false;
					uint8_t countsBuf[128];
					for (uint32_t s = 0; s < K; ++s) {
						countsBuf[s] = *p++;
						if (countsBuf[s] == 0u) return false;
					}
					uint16_t freq[128];
					uint16_t cum[128];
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
					for (uint32_t j = 0; j < count - 1u; ++j) {
						const uint32_t slot = x & (M - 1u);
						const uint32_t sym = lut[slot];
						if (sym >= K) return false;
						x = (uint32_t)freq[sym] * (x >> scaleBits) + slot - (uint32_t)cum[sym];
						while (x < kNoteSoaRangeRansL) {
							if (p >= end) return false;
							x = (x << 8u) | (uint32_t)(*p++);
						}
						deltaVals[j] = pal[sym];
					}
					if (x != kNoteSoaRangeRansL) return false;
					if (tickMode) {
						int64_t tickVals[kNoteSoaRangeMaxNotes];
						tickVals[0] = firstTick;
						int64_t cur = firstTick;
						for (uint32_t j = 0; j < count - 1u; ++j) {
							const uint64_t d = deltaVals[j];
							if (d > (uint64_t)INT64_MAX - (uint64_t)cur) return false;
							cur = (int64_t)((uint64_t)cur + d);
							tickVals[j + 1u] = cur;
						}
						uint32_t j = 0;
						for (; j + 1u < count; j += 2u)
							noteSoaPosOfTickPair(tickVals[j], tickVals[j + 1u], posVals[j], posVals[j + 1u]);
						if (j < count) posVals[j] = noteSoaPosOfTick(tickVals[j]);
					} else {
						uint64_t k = key;
						posVals[0] = noteSoaDouble(noteSoaBitsFromKey(k));
						if (!std::isfinite(posVals[0])) return false;
						for (uint32_t j = 0; j < count - 1u; ++j) {
							k += deltaVals[j];
							posVals[j + 1u] = noteSoaDouble(noteSoaBitsFromKey(k));
							if (!std::isfinite(posVals[j + 1u])) return false;
						}
					}
				}
			}
		const size_t oldSize = entries_.size();
		entries_.resize(oldSize + count);
		for (uint32_t k = 0; k < count; ++k) {
			entries_[oldSize + k].pos = posVals[k];
			entries_[oldSize + k].dur = durVals[k];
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
		streams = 0;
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
			if (noteSoaCmdKindBits(noteSoaElemU64(elems, 0)) == kNoteSoaCmdStream) {
				uint64_t scan = 0;
				uint64_t streamCount = 0;
				uint64_t noteTotal = 0;
				while (scan < elemCount) {
					const uint64_t sb = noteSoaElemU64(elems, scan);
					if (noteSoaCmdKindBits(sb) != kNoteSoaCmdStream) { ok = false; return; }
					if (((sb >> 32u) & 0xFFFFull) != 0u) { ok = false; return; }
					const uint32_t slots = (uint32_t)(sb & 0xFFFFFFFFull);
					if (slots == 0u || (uint64_t)slots > elemCount - scan - 1u) { ok = false; return; }
					const uint8_t* sp = reinterpret_cast<const uint8_t*>(elems + scan + 1u);
					const uint8_t* se = sp + (size_t)slots * 8u;
					if (sp >= se) { ok = false; return; }
					++sp;
					uint64_t cnt = 0;
					if (!noteSoaReadVarU64(sp, se, cnt) || cnt == 0u
							|| cnt > (uint64_t)kNoteSoaStreamMaxNotes) { ok = false; return; }
					if (noteTotal > UINT64_MAX - cnt) { ok = false; return; }
					noteTotal += cnt;
					++streamCount;
					scan += 1u + (uint64_t)slots;
				}
				if (scan != elemCount || streamCount == 0u) { ok = false; return; }
				lazyStream_ = true;
				streamMode_ = true;
				streams = streamCount;
				streamNotes_ = noteTotal;
				at = elemCount;
				if (!parseStreamChunk(0)) { ok = false; return; }
				parsed_ = true;
				return;
			}
			uint32_t curLane = 0, curType = 0, curIdx = 0;
			uint32_t durMask = 0, durLeft = 0;
			uint64_t i = 0;
			while (i < elemCount) {
				const uint64_t bits = noteSoaElemU64(elems, i);
				const uint32_t kind = noteSoaCmdKindBits(bits);
				if (kind == kNoteSoaCmdStream) {
					if (!streamMode_) {
						if (!slabs_.empty() || !entries_.empty()) {
							ok = false;
							return;
						}
						streamMode_ = true;
					}
					uint64_t next = i;
					if (!decodeStream(bits, next)) {
						ok = false;
						return;
					}
					i = next;
					continue;
				}
				if (streamMode_) {
					ok = false;
					return;
				}
				if (kind == kNoteSoaCmdOrder) {
					inlineMode_ = true;
					++i;
					continue;
				}
				if (kind == kNoteSoaCmdRange) {
					uint64_t next = i;
					if (!decodeRange(bits, next, durMask, durLeft, curLane, curType, curIdx)) {
						ok = false;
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
			if (streamMode_) {
				if (entries_.empty()) {
					ok = false;
					return;
				}
				streamNotes_ = entries_.size();
				at = elemCount;
				emitted_ = 0;
				parsed_ = true;
				return;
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
			streamNotes_ = entries_.size();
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
		if (lazyStream_) {
			if (streamState_.empty()) {
				ok = false;
				return false;
			}
			StreamState& st = streamState_[0];
			if (st.emitted >= st.count) {
				if (!st.active || st.after >= elemCount) {
					ok = false;
					return false;
				}
				try {
					if (!parseStreamChunk(st.after)) {
						ok = false;
						return false;
					}
				} catch (...) {
					ok = false;
					return false;
				}
			}
			if (!decodeLazyNote(out)) {
				ok = false;
				return false;
			}
			if (streamState_[0].after >= elemCount && streamState_[0].emitted >= streamState_[0].count)
				releaseData();
			return true;
		}
		if (streamMode_) {
			if (inlineEntry_ >= entries_.size()) {
				ok = false;
				return false;
			}
			const Entry& e = entries_[(size_t)inlineEntry_];
			out.pos = e.pos;
			out.dur = e.dur;
			const uint64_t kv = noteSoaBits(e.kind);
			out.idx = (uint32_t)(kv >> 32u);
			out.type = (uint32_t)((kv >> 8u) & 0xFFFFFFu);
			out.lane = (uint32_t)(kv & 0xFFu);
			++inlineEntry_;
			++emitted_;
			if (inlineEntry_ >= entries_.size()) releaseData();
			return true;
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
			if (inlineEntry_ >= entries_.size()) releaseData();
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
			else releaseData();
		}
		return true;
	}
};

static_assert(sizeof(NoteSoaReader::Entry) == 3u * sizeof(double),
	"packed stream entries must stay three doubles");

#endif
