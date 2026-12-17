// FVC6 — constant 1-second sharded, structure-of-arrays chart format.
//
// One shard is one literal 1-second bucket: shard b holds every note with
// floor(pos) == b. There is no adaptive sizing and no segment layer.
//
// Every shard stores the note fields in SEPARATE planes:
//   position | duration | index | type | lane
// The index plane keeps the full 32-bit column value, so splitting it
// out does not change the meaning of the index (ambient note occlusion
// can compare the index plane directly). Constant fields are folded into
// compact record metadata, and each plane picks palette / fixed-width /
// LZP match-run / verbatim encoding independently. A whole-shard raw
// fallback keeps the format from ever being larger than 24 bytes per note.
//
// File layout (little-endian):
//   [FileHeader 64][seek table][global duration dictionary][shard records...]
// The seek table has one uint32 per 1-second bucket from the first note's
// second: the LITERAL absolute file byte offset of that bucket's shard
// record (0 = empty second). Each shard record embeds its own metadata, so
// a reader can look up the literal offset and decode the record directly
// from the file bytes with no directory scan and no per-shard checkpoints.
// The tiny global duration dictionary ("FGD1" block) de-duplicates common
// sustain values across all 1-second shards.
//
// SPDX-License-Identifier: MIT
#ifndef FVC6_H
#define FVC6_H

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <string>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#if defined(_M_X64) || defined(_M_IX86) || defined(__SSE2__)
#include <emmintrin.h>
#define FVC6_HAVE_SSE2 1
#endif
#if defined(_MSC_VER)
#include <intrin.h>
#endif

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <io.h>
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace fvc6 {

// ============================================================
// Limits
// ============================================================
static constexpr uint32_t kMaxShardNotes = 65535;      // standalone uint16 count
static constexpr uint64_t kMaxNoteCount = 0x7FFFFFFFFFFFFFFFull; // 63-bit count limit
static constexpr double   kShardSeconds = 1.0;         // nominal legacy 1 s shard
static constexpr double   kShardUnitSeconds = 0.125;   // one 1/8 s shard grid unit
static constexpr uint32_t kShardUnitsPerSecond = 8;
static constexpr uint32_t kShardUnitsMin = 1;          // 0.125 s
static constexpr uint32_t kShardUnitsLongMin = 8;      // 1 s
static constexpr uint32_t kShardUnitsLongMax = 32;     // 4 s
static constexpr uint16_t kFileVersion = 10;           // v10: adaptive shards + 63-bit counts/offsets
static constexpr uint16_t kLegacyFileVersion = 9;      // v9: fixed 1 s shards
static constexpr double   kMaxSeekSecond = 9007199254740992.0; // 2^53
static constexpr uint32_t kShardNotes = 32768;         // Store runtime split
static constexpr uint32_t kShardMinNotes = 8192;       // Store merge floor
static constexpr uint32_t kBlockShards = 256;          // Store block size
static constexpr double   kSkipSeconds = 0.00003;      // 0.03 ms note skip
static constexpr size_t   kDefaultOpenBytes = 64ull * 1024ull * 1024ull;

// ============================================================
// The 24-byte note — the game's internal record, unchanged.
// ============================================================
#pragma pack(push, 1)
struct Note {
	double   pos;     // seconds, exact double
	double   dur;     // seconds, exact double, 0 = tap
	uint32_t idx;     // column, full 32 bits
	uint32_t kindLo;  // (type:24 << 8) | lane:8
};
#pragma pack(pop)
static_assert(sizeof(Note) == 24, "FVC6 note must stay 24 bytes");

static inline uint32_t typeOf(const Note& n) { return (n.kindLo >> 8) & 0xFFFFFFu; }
static inline uint32_t laneOf(const Note& n) { return n.kindLo & 0xFFu; }
static inline Note makeNote(double pos, double dur, uint32_t idx, uint32_t type, uint32_t lane) {
	Note n;
	n.pos = pos;
	n.dur = dur > 0.0 ? dur : 0.0;
	n.idx = idx;
	n.kindLo = ((type & 0xFFFFFFu) << 8) | (lane & 0xFFu);
	return n;
}
static inline uint64_t bitsOf(double d) { uint64_t b; std::memcpy(&b, &d, 8); return b; }
static inline double doubleOf(uint64_t b) { double d; std::memcpy(&d, &b, 8); return d; }
static inline bool secondOfPos(double pos, int64_t& second) {
	if (!std::isfinite(pos)) return false;
	const double f = std::floor(pos);
	if (f < -kMaxSeekSecond || f > kMaxSeekSecond) return false;
	second = (int64_t)f;
	return true;
}
static inline uint32_t clampLaneOf(uint32_t lane, uint32_t laneCount) {
	if (laneCount == 0) return lane;
	return lane >= laneCount ? laneCount - 1 : lane;
}
static inline bool validNote(const Note& n) {
	return std::isfinite(n.pos) && std::isfinite(n.dur) && n.dur >= 0.0;
}
static inline bool validSortedNotes(const Note* notes, size_t n) {
	for (size_t i = 0; i < n; ++i) {
		if (!validNote(notes[i])) return false;
		if (i && notes[i].pos < notes[i - 1].pos) return false;
	}
	return true;
}

// Field sink over a dense Note array. The file-shard decoder and the chart
// store's leaf builder use the same decoder templates; this target is the
// dense-array adapter (also used by the flat decodeFileStream/decodeFile).
struct FlatNoteTarget {
	Note* out = nullptr;
	bool configure(size_t n, uint8_t, uint32_t, uint32_t, uint32_t, double) {
		for (size_t i = 0; i < n; ++i) out[i].kindLo = 0;
		return true;
	}
	Note* flatNotePtr() { return out; }
	void setPos(size_t i, double v) { out[i].pos = v; }
	double getPos(size_t i) const { return out[i].pos; }
	void setDur(size_t i, double v) { out[i].dur = v; }
	void setIdx(size_t i, uint32_t v) { out[i].idx = v; }
	void setLane(size_t i, uint32_t v) {
		out[i].kindLo = (out[i].kindLo & 0xFFFFFF00u) | (v & 0xFFu);
	}
	void setType(size_t i, uint32_t v) {
		out[i].kindLo = (out[i].kindLo & 0xFFu) | ((v & 0xFFFFFFu) << 8);
	}
	void fillConstDur(size_t n, double v) { for (size_t i = 0; i < n; ++i) out[i].dur = v; }
	void fillConstIdx(size_t n, uint32_t v) { for (size_t i = 0; i < n; ++i) out[i].idx = v; }
	void fillConstLane(size_t n, uint32_t v) {
		for (size_t i = 0; i < n; ++i) setLane(i, v);
	}
	void fillConstType(size_t n, uint32_t v) {
		for (size_t i = 0; i < n; ++i) setType(i, v);
	}
};

static inline uint64_t fnv1a(const uint8_t* p, size_t n, uint64_t h = 0xcbf29ce484222325ull) {
	for (size_t i = 0; i < n; ++i) { h ^= p[i]; h *= 0x100000001b3ull; }
	return h;
}
static inline uint32_t fnv1a32(const uint8_t* p, size_t n) {
	const uint64_t h = fnv1a(p, n);
	return (uint32_t)(h ^ (h >> 32));
}

// CRC-16/CCITT-FALSE: detects every single-byte corruption burst (<=16 bits).
struct Crc16Table {
	uint16_t entries[256];
	constexpr Crc16Table() : entries{} {
		for (uint32_t i = 0; i < 256; ++i) {
			uint16_t c = (uint16_t)(i << 8);
			for (int b = 0; b < 8; ++b)
				c = (c & 0x8000u) ? (uint16_t)((c << 1) ^ 0x1021u) : (uint16_t)(c << 1);
			entries[i] = c;
		}
	}
};
inline constexpr Crc16Table kCrc16Table{};
static inline uint16_t crc16Update(uint16_t crc, const uint8_t* p, size_t n) {
	for (size_t i = 0; i < n; ++i)
		crc = (uint16_t)((crc << 8) ^ kCrc16Table.entries[((crc >> 8) ^ p[i]) & 0xFFu]);
	return crc;
}
static inline uint16_t crc16ccitt(const uint8_t* p, size_t n) {
	return crc16Update(0xFFFFu, p, n);
}

static inline int ceilLog2(uint32_t v);

// ============================================================
// Bit stream — LSB-first. Only load/store and 7-bit varints.
// ============================================================
class BitWriter {
public:
	std::vector<uint8_t> out;
	uint64_t acc = 0;
	int bits = 0;

	inline void put(uint32_t v, int n) {
		if (n <= 0) return;
		const uint64_t mask = n >= 32 ? 0xFFFFFFFFull : ((1ull << n) - 1ull);
		acc |= ((uint64_t)v & mask) << bits;
		bits += n;
		while (bits >= 8) {
			out.push_back((uint8_t)(acc & 0xFFu));
			acc >>= 8;
			bits -= 8;
		}
	}
	inline void put64(uint64_t v) {
		put((uint32_t)(v & 0xFFFFFFFFu), 32);
		put((uint32_t)(v >> 32), 32);
	}
	inline void putWide(uint64_t v, int n) {
		if (n <= 0) return;
		if (n <= 32) { put((uint32_t)v, n); return; }
		put((uint32_t)(v & 0xFFFFFFFFu), 32);
		put((uint32_t)(v >> 32), n - 32);
	}
	inline void putU(uint64_t v) {
		while (v >= 0x80) {
			put((uint32_t)((v & 0x7F) | 0x80), 8);
			v >>= 7;
		}
		put((uint32_t)v, 8);
	}
	inline void putI(int64_t v) { putU((uint64_t)((v << 1) ^ (v >> 63))); }
	void flush() {
		if (bits > 0) {
			out.push_back((uint8_t)(acc & 0xFFu));
			acc = 0;
			bits = 0;
		}
	}
};

class BitReader {
public:
	const uint8_t* p = nullptr;
	size_t n = 0;
	uint64_t bit = 0;
	bool ok = true;

	BitReader() = default;
	BitReader(const uint8_t* data, size_t bytes) : p(data), n(bytes) {}

	inline uint64_t wordAt(size_t byte) const {
		uint64_t w = 0;
		if (byte + 8 <= n) {
			std::memcpy(&w, p + byte, 8);
		} else {
			const size_t avail = n - byte;
			for (size_t i = 0; i < avail && i < 8; ++i) w |= (uint64_t)p[byte + i] << (8 * i);
		}
		return w;
	}
	inline uint32_t get(int nb) {
		if (nb <= 0) return 0;
		if (bit + (uint64_t)nb > (uint64_t)n * 8u) { ok = false; return 0; }
		const size_t byte = (size_t)(bit >> 3);
		const int off = (int)(bit & 7u);
		const uint64_t w = wordAt(byte) >> off;
		bit += (uint64_t)nb;
		const uint64_t mask = nb >= 32 ? 0xFFFFFFFFull : ((1ull << nb) - 1ull);
		return (uint32_t)(w & mask);
	}
	inline uint64_t get64() {
		const uint64_t lo = get(32);
		const uint64_t hi = get(32);
		return lo | (hi << 32);
	}
	inline uint64_t getWide(int nb) {
		if (nb <= 0) return 0;
		if (nb <= 32) return get(nb);
		const uint64_t lo = get(32);
		const uint64_t hi = get(nb - 32);
		return lo | (hi << 32);
	}
	inline uint64_t getU() {
		uint64_t v = 0;
		int shift = 0;
		for (;;) {
			if (bit + 8 > (uint64_t)n * 8u) { ok = false; return 0; }
			const uint32_t b = get(8);
			v |= (uint64_t)(b & 0x7F) << shift;
			if ((b & 0x80) == 0) return v;
			shift += 7;
			if (shift > 63) { ok = false; return 0; }
		}
	}
	inline int64_t getI() {
		const uint64_t u = getU();
		return (int64_t)((u >> 1) ^ (~(u & 1) + 1));
	}
	inline bool done() const { return bit <= (uint64_t)n * 8u; }
};

// ============================================================
// Adaptive binary range coder (12-bit probabilities, shift-5 adaptation)
// and an order-1 adaptive binary-tree symbol model.
// ============================================================
struct ArithCoder {
	std::vector<uint8_t>* out = nullptr;
	const uint8_t* in = nullptr;
	const uint8_t* inEnd = nullptr;
	uint64_t low = 0;
	uint32_t range = 0xFFFFFFFFu;
	uint8_t cache = 0;
	uint64_t cacheSize = 1;
	uint32_t code = 0;
	bool decBad = false;
	bool encodeMode = false;

	void encInit(std::vector<uint8_t>& o) {
		out = &o;
		low = 0;
		range = 0xFFFFFFFFu;
		cache = 0;
		cacheSize = 1;
		encodeMode = true;
	}
	void decInit(const uint8_t* p, const uint8_t* end) {
		in = p;
		inEnd = end;
		low = 0;
		range = 0xFFFFFFFFu;
		code = 0;
		decBad = false;
		encodeMode = false;
		for (int i = 0; i < 5 && p < end; ++i) code = (code << 8) | (*p++);
		if (p - in < 5) decBad = true;
		in = p;
	}
	void shiftLow() {
		if ((uint32_t)low < 0xFF000000u || (int)(low >> 32) != 0) {
			const uint8_t carry = (uint8_t)(low >> 32);
			out->push_back((uint8_t)(cache + carry));
			while (--cacheSize) out->push_back((uint8_t)(0xFF + carry));
			cache = (uint8_t)(low >> 24);
		}
		cacheSize++;
		low = (uint32_t)((uint32_t)low << 8);
	}
	void encFlush() { for (int i = 0; i < 5; ++i) shiftLow(); }
	uint8_t nextByte() {
		if (in >= inEnd) { decBad = true; return 0; }
		return (*in++);
	}
	void bit(uint16_t& p, uint32_t b) {
		const uint32_t bound = (range >> 11) * p;
		if (b == 0) { range = bound; p = (uint16_t)(p + ((2048 - p) >> 5)); }
		else { low += bound; range -= bound; p = (uint16_t)(p - (p >> 5)); }
		while ((range >> 24) == 0) {
			if (encodeMode) { shiftLow(); range <<= 8; }
			else { range <<= 8; code = (code << 8) | nextByte(); }
		}
	}
	uint32_t decBit(uint16_t& p) {
		if (decBad) return 0;
		const uint32_t bound = (range >> 11) * p;
		uint32_t b;
		if (code < bound) { range = bound; p = (uint16_t)(p + ((2048 - p) >> 5)); b = 0; }
		else { code -= bound; range -= bound; p = (uint16_t)(p - (p >> 5)); b = 1; }
		while ((range >> 24) == 0) { range <<= 8; code = (code << 8) | nextByte(); }
		return b;
	}
	// 16-bit probability range coder with fast shift-3 adaptation and
	// clamped endpoints. Used by the tick position plane so long runs of
	// one bit can converge far below the 12-bit coder's probability floor.
	static inline void upProb16(uint16_t& p, uint32_t b) {
		if (b == 0) {
			uint32_t d = ((uint32_t)(65535u - p) + 7u) >> 3;
			if (d == 0) d = 1;
			const uint32_t np = (uint32_t)p + d;
			p = (uint16_t)(np > 65534u ? 65534u : np);
		} else {
			uint32_t d = ((uint32_t)p + 7u) >> 3;
			if (d == 0) d = 1;
			p = (uint16_t)((uint32_t)p > d ? (uint32_t)p - d : 1u);
		}
	}
	void bit16(uint16_t& p, uint32_t b) {
		const uint32_t bound = (range >> 16) * (uint32_t)p;
		if (b == 0) { range = bound; upProb16(p, 0); }
		else { low += bound; range -= bound; upProb16(p, 1); }
		while ((range >> 24) == 0) {
			if (encodeMode) { shiftLow(); range <<= 8; }
			else { range <<= 8; code = (code << 8) | nextByte(); }
		}
	}
	uint32_t decBit16(uint16_t& p) {
		if (decBad) return 0;
		const uint32_t bound = (range >> 16) * (uint32_t)p;
		uint32_t b;
		if (code < bound) { range = bound; upProb16(p, 0); b = 0; }
		else { code -= bound; range -= bound; upProb16(p, 1); b = 1; }
		while ((range >> 24) == 0) { range <<= 8; code = (code << 8) | nextByte(); }
		return b;
	}
	bool bad() const { return decBad; }
};

static inline void arithRawPut(ArithCoder& ac, uint64_t v, int bits) {
	for (int i = bits - 1; i >= 0; --i) {
		uint16_t p = 1024;
		ac.bit(p, (uint32_t)((v >> i) & 1u));
	}
}
static inline uint64_t arithRawGet(ArithCoder& ac, int bits) {
	uint64_t v = 0;
	for (int i = 0; i < bits; ++i) {
		uint16_t p = 1024;
		v = (v << 1) | ac.decBit(p);
	}
	return v;
}

// Order-1 adaptive binary-tree symbol coder: context = previous symbol.
struct Order1Tree {
	int bits = 0;
	uint32_t contexts = 0;
	uint32_t stride = 1;
	std::vector<uint16_t> probs;

	void init(uint32_t alphabet) {
		contexts = alphabet ? alphabet : 1u;
		bits = 0;
		while ((1u << bits) < alphabet) ++bits;
		stride = 1u << bits;
		probs.assign((size_t)contexts * (size_t)stride, 1024u);
	}
	void put(ArithCoder& ac, uint32_t& prev, uint32_t sym) {
		uint16_t* ctx = probs.data() + (size_t)prev * stride;
		uint32_t m = 1;
		for (int b = bits - 1; b >= 0; --b) {
			const uint32_t bit = (sym >> b) & 1u;
			ac.bit(ctx[m], bit);
			m = (m << 1) | bit;
		}
		prev = sym;
	}
	bool get(ArithCoder& ac, uint32_t& prev, uint32_t& sym) {
		uint16_t* ctx = probs.data() + (size_t)prev * stride;
		uint32_t m = 1;
		for (int b = 0; b < bits; ++b) {
			const uint32_t bit = ac.decBit(ctx[m]);
			m = (m << 1) | bit;
		}
		sym = m - stride;
		if (sym >= contexts) return false;
		prev = sym;
		return true;
	}
};

// Adaptive binary-tree symbol coder with an explicit integer context.
struct ContextTree {
	int bits = 0;
	uint32_t alphabet = 0;
	uint32_t stride = 1;
	std::vector<uint16_t> probs;

	void init(uint32_t contextCount, uint32_t alphabet_) {
		alphabet = alphabet_ ? alphabet_ : 1u;
		bits = 0;
		while ((1u << bits) < alphabet) ++bits;
		stride = 1u << bits;
		probs.assign((size_t)contextCount * (size_t)stride, 1024u);
	}
	void put(ArithCoder& ac, uint32_t context, uint32_t sym) {
		uint16_t* ctx = probs.data() + (size_t)context * stride;
		uint32_t m = 1;
		for (int b = bits - 1; b >= 0; --b) {
			const uint32_t bit = (sym >> b) & 1u;
			ac.bit(ctx[m], bit);
			m = (m << 1) | bit;
		}
	}
	bool get(ArithCoder& ac, uint32_t context, uint32_t& sym) {
		uint16_t* ctx = probs.data() + (size_t)context * stride;
		uint32_t m = 1;
		for (int b = 0; b < bits; ++b) {
			const uint32_t bit = ac.decBit(ctx[m]);
			m = (m << 1) | bit;
		}
		sym = m - stride;
		return sym < alphabet;
	}
};

// Adaptive binary-tree symbol coder using 16-bit probabilities (a context
// count of 1 is an order-0 model).
struct Tree16 {
	int bits = 0;
	uint32_t alphabet = 0;
	uint32_t stride = 1;
	std::vector<uint16_t> probs;

	void init(uint32_t contextCount, uint32_t alphabet_) {
		alphabet = alphabet_ ? alphabet_ : 1u;
		bits = 0;
		while ((1u << bits) < alphabet) ++bits;
		stride = 1u << bits;
		probs.assign((size_t)contextCount * (size_t)stride, 32768u);
	}
	void put(ArithCoder& ac, uint32_t context, uint32_t sym) {
		uint16_t* ctx = probs.data() + (size_t)context * stride;
		uint32_t m = 1;
		for (int b = bits - 1; b >= 0; --b) {
			const uint32_t bit = (sym >> b) & 1u;
			ac.bit16(ctx[m], bit);
			m = (m << 1) | bit;
		}
	}
	bool get(ArithCoder& ac, uint32_t context, uint32_t& sym) {
		uint16_t* ctx = probs.data() + (size_t)context * stride;
		uint32_t m = 1;
		for (int b = 0; b < bits; ++b) {
			const uint32_t bit = ac.decBit16(ctx[m]);
			m = (m << 1) | bit;
		}
		sym = m - stride;
		return sym < alphabet;
	}
};

// ============================================================
// Header records
// ============================================================
#pragma pack(push, 1)
struct FileHeader {
	char     magic[4];        // "FVC6"
	uint16_t ver;             // 10: adaptive shards + 63-bit counts and 64-bit seek offsets
	uint16_t headerBytes;     // 64
	uint32_t shardCount;
	uint32_t flags;
	uint64_t noteCount;
	uint64_t dirOffset;       // 64 = offset of the literal seek table
	uint64_t dataOffset;      // end of seek table (start of metadata block)
	uint64_t fileBytes;
	uint64_t bodyHash;
	uint64_t reserved;        // v5: first seek-table second as signed int64 bits
};
static_assert(sizeof(FileHeader) == 64, "FVC6 file header is 64 bytes");

// In-memory view of one shard record. The record's compact metadata is
// embedded in the file at dataOffset; this struct is the parsed form used
// by the core and by tests. firstPosBits is the shard base (the position
// decoder's base) — not necessarily the first note's position.
struct DirEntry {
	uint64_t firstPosBits;    // f64 bits of the shard start/base (1/8 s grid)
	uint64_t dataOffset;      // absolute file offset of the shard record
	uint64_t compressedBytes; // total record bytes (header + body)
	uint64_t noteCount;
	int16_t  scaleExp;
	uint8_t  spanUnits;       // 1..32 units of 1/8 s (v9 legacy = 8)
	uint8_t  constMask;       // bit0 idx, bit1 type, bit2 lane, bit3 dur
	uint8_t  flags;           // kFlag*
	uint16_t recordVersion = kFileVersion; // RAM-only: record layout version
	uint64_t posBytes;
	uint64_t durBytes;
	uint64_t idxBytes;
	uint64_t laneBytes;
	uint64_t typeBytes;
	uint32_t payloadHash;
	// RAM-only view of the file-level duration dictionary (positive double bits).
	const uint64_t* globalDurBits = nullptr;
	uint64_t globalDurCount = 0;
	double basePos() const { return doubleOf(firstPosBits); }
	double spanSeconds() const { return (double)spanUnits * kShardUnitSeconds; }
	double endPos() const { return basePos() + spanSeconds(); }
};

struct ShardHeader {
	char     magic[4];        // "F6S6" ("F6S5"/"F6S4"/"F6S3" are still decoded)
	uint16_t ver;             // 6
	uint16_t flags;           // see kFlag*
	uint16_t noteCount;
	int16_t  scaleExp;
	uint8_t  reserved0;       // must be 0
	uint8_t  constMask;       // bit0 idx, bit1 type, bit2 lane, bit3 dur
	uint16_t reserved;
	uint32_t posBytes;
	uint32_t durBytes;
	uint32_t idxBytes;
	uint32_t laneBytes;
	uint32_t typeBytes;
	uint32_t payloadHash;
};
static_assert(sizeof(ShardHeader) == 40, "FVC6 shard header is 40 bytes");
#pragma pack(pop)

enum : uint16_t {
	kFlagPosEscapes = 1u << 0,
	kFlagPosRaw     = 1u << 1,
	kFlagDurRaw     = 1u << 2,
	kFlagShardRaw   = 1u << 3,
	// Internal-only RAM flag: row-coded position plane. On disk this bit
	// is carried in bit 7 of the record's scaleExp byte.
	kFlagPosRow     = 1u << 4,
	// Internal-only RAM flag: tick/LZP position plane. On disk this bit is
	// carried in bit 6 of the record's scaleExp byte.
	kFlagPosTick    = 1u << 5,
};

// ============================================================
// Whole-file validation
// ============================================================
struct ParsedFile {
	FileHeader hdr{};
	std::vector<DirEntry> dirOwned;
	const DirEntry* dir = nullptr;
	std::vector<uint64_t> offsets;    // absolute shard record offsets, same order as dir
	std::vector<uint64_t> seekOffsets; // literal absolute file offset per 1 s bucket (0 = empty)
	std::vector<uint64_t> globalDurBits; // file-level positive-duration dictionary
	int64_t seekBaseSecond = 0;       // bucket of seekOffsets[0]
	bool ok = false;
	uint64_t shardOffset(uint32_t i) const { return offsets[i]; }

	// Literal file byte offset of the shard record overlapping pos's 1-second bucket.
	uint64_t seekOffsetForPosition(double pos) const {
		if (seekOffsets.empty()) return 0;
		int64_t sec = 0;
		if (!secondOfPos(pos, sec)) return 0;
		if (sec < seekBaseSecond) return 0;
		const uint64_t b = (uint64_t)(sec - seekBaseSecond);
		if (b >= seekOffsets.size()) return 0;
		return seekOffsets[(size_t)b];
	}

	// Shard index for routing. The directory is ordered by shard start, so
	// binary search is authoritative for adaptive variable spans. A literal
	// seek entry is used when the directory is hot and the entry contains pos.
	uint32_t shardForPosition(double pos) const {
		if (hdr.shardCount == 0) return 0;
		uint32_t lo = 0, hi = hdr.shardCount;
		while (lo < hi) {
			const uint32_t mid = lo + (hi - lo) / 2;
			if (doubleOf(dir[mid].firstPosBits) <= pos) lo = mid + 1;
			else hi = mid;
		}
		const uint32_t last = lo == 0 ? 0 : lo - 1;
		const uint64_t literal = seekOffsetForPosition(pos);
		if (literal != 0) {
			auto it = std::lower_bound(offsets.begin(), offsets.end(), literal);
			if (it != offsets.end() && *it == literal) {
				const uint32_t idx = (uint32_t)(it - offsets.begin());
				if (idx <= last && pos >= dir[idx].basePos() && pos < dir[idx].endPos())
					return idx;
			}
		}
		return last;
	}
};

static inline void putVar(std::vector<uint8_t>& v, uint64_t x) {
	while (x >= 0x80) {
		v.push_back((uint8_t)((x & 0x7F) | 0x80));
		x >>= 7;
	}
	v.push_back((uint8_t)x);
}
static inline bool getVar(const uint8_t*& p, const uint8_t* end, uint64_t& x) {
	x = 0;
	int shift = 0;
	while (p < end) {
		const uint8_t b = *p++;
		x |= (uint64_t)(b & 0x7F) << shift;
		if ((b & 0x80) == 0) return true;
		shift += 7;
		if (shift > 63) return false;
	}
	return false;
}
static inline void putSVar(std::vector<uint8_t>& v, int64_t x) {
	const uint64_t u = (uint64_t)x;
	putVar(v, (u << 1) ^ (x < 0 ? ~0ull : 0ull));
}
static inline bool getSVar(const uint8_t*& p, const uint8_t* end, int64_t& x) {
	uint64_t z = 0;
	if (!getVar(p, end, z)) return false;
	const uint64_t mag = (z >> 1) ^ ((z & 1u) ? ~0ull : 0ull);
	x = (int64_t)mag;
	return true;
}
static inline size_t varBytes(uint64_t x) {
	size_t n = 1;
	while (x >= 0x80) { x >>= 7; ++n; }
	return n;
}

static inline size_t constMetaBytes(uint8_t mask) {
	return (mask & 1u ? 4u : 0u) + (mask & 2u ? 3u : 0u)
		+ (mask & 4u ? 1u : 0u) + (mask & 8u ? 8u : 0u);
}

static inline uint32_t readLE32(const uint8_t* p) {
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline uint16_t readLE16(const uint8_t* p) {
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}
static inline uint64_t readLE64(const uint8_t* p) {
	return (uint64_t)readLE32(p) | ((uint64_t)readLE32(p + 4) << 32);
}

struct FileShardMeta {
	uint64_t posBytes = 0, durBytes = 0, idxBytes = 0, laneBytes = 0, typeBytes = 0;
	uint64_t recordBytes = 0;
	uint32_t payloadHash = 0;
	int16_t scaleExp = 0;
	double basePos = 0.0;
	double endPos = 0.0;
	uint8_t flags = 0;
	uint8_t constMask = 0;
	uint8_t spanUnits = 0;
};

struct ParsedFileShardRecord {
	FileShardMeta meta;
	uint64_t noteCount = 0;
	const uint8_t* body = nullptr;
	uint64_t bodyBytes = 0;
};

// Self-contained shard record layout (file v8):
//   u8 kind = constMask | (flags << 4)
//   u8 scaleExp
//   varint noteCount
//   non-raw only: varint sizes for pos, and for each non-constant plane
//   u16 payloadCRC (CRC-16/CCITT over header prefix + body)
//   body: [const meta bytes][planes...]  (raw = noteCount * 24 bytes)
// Global duration dictionary block (after the seek table, before shard
// records): "FGD1" + varint count + count * 8-byte double bits (ascending)
// + u16 CRC-16 of all preceding block bytes.
static inline bool parseGlobalDurBlock(const uint8_t* data, size_t size, const FileHeader& h,
		std::vector<uint64_t>& out, uint64_t& blockBytes) {
	out.clear();
	blockBytes = 0;
	if (!data || h.dataOffset > size || (uint64_t)h.dataOffset + 6 > size) return false;
	const uint8_t* const base = data + (size_t)h.dataOffset;
	const uint8_t* p = base;
	const uint8_t* const end = data + size;
	if (std::memcmp(p, "FGD1", 4) != 0) return false;
	p += 4;
	uint64_t count = 0;
	if (!getVar(p, end, count) || count > kMaxNoteCount) return false;
	if (count > (uint64_t)(end - p) / sizeof(uint64_t)) return false;
	if (count > (uint64_t)(SIZE_MAX / sizeof(uint64_t))) return false;
	if ((uint64_t)(end - p) < count * sizeof(uint64_t) + 2u) return false;
	out.resize((size_t)count);
	for (size_t i = 0; i < (size_t)count; ++i) {
		uint64_t bits = 0;
		std::memcpy(&bits, p + i * 8u, 8);
		const double d = doubleOf(bits);
		if (!std::isfinite(d) || !(d > 0.0)) return false;
		if (i && bits <= out[i - 1]) return false;
		out[i] = bits;
	}
	const uint8_t* const crcAt = p + (size_t)count * 8u;
	const uint16_t stored = readLE16(crcAt);
	const uint16_t calc = crc16Update(0xFFFFu, base, (size_t)(crcAt - base));
	if (stored != calc) return false;
	blockBytes = (uint64_t)(crcAt - base) + 2u;
	return true;
}

// Legacy v9 record layout (fixed 1 s buckets; no embedded base/span).
static inline bool parseFileShardRecordV9(const uint8_t* rec, size_t avail, ParsedFileShardRecord& out) {
	out = ParsedFileShardRecord();
	if (!rec || avail < 2) return false;
	const uint8_t* p = rec;
	const uint8_t* const end = rec + avail;
	const uint8_t kind = *p++;
	const uint8_t scaleRaw = *p++;
	out.meta.constMask = (uint8_t)(kind & 0x0Fu);
	out.meta.flags = (uint8_t)((kind >> 4) & 0x0Fu);
	if (out.meta.flags & ~(uint8_t)(kFlagPosEscapes | kFlagPosRaw | kFlagDurRaw | kFlagShardRaw)) return false;
	const bool posRow = (scaleRaw & 0x80u) != 0;
	const bool posTick = (scaleRaw & 0x40u) != 0;
	if (posRow && posTick) return false;
	const uint8_t scale = (uint8_t)(scaleRaw & 0x3Fu);
	uint64_t nc = 0;
	if (!getVar(p, end, nc) || nc == 0 || nc > kMaxNoteCount) return false;
	out.noteCount = nc;
	uint64_t sizes[5] = { 0, 0, 0, 0, 0 };
	const bool raw = (out.meta.flags & kFlagShardRaw) != 0;
	if (raw) {
		if (out.meta.constMask != 0 || out.meta.flags != kFlagShardRaw || scaleRaw != 0) return false;
	}
	else {
		if (scale > 62) return false;
		if ((posRow || posTick) && (out.meta.flags & kFlagPosRaw)) return false;
		if (posTick) out.meta.flags = (uint8_t)(out.meta.flags | kFlagPosRow | kFlagPosTick);
		else if (posRow) out.meta.flags = (uint8_t)(out.meta.flags | kFlagPosRow);
		out.meta.scaleExp = (int16_t)scale;
		if (!getVar(p, end, sizes[0]) || sizes[0] == 0 || sizes[0] > 0xFFFFFFFFull) return false;
		const uint8_t constBits[5] = { 0, 8, 1, 4, 2 };
		for (int k = 1; k < 5; ++k) {
			if (out.meta.constMask & constBits[k]) { sizes[k] = 0; continue; }
			if (!getVar(p, end, sizes[k]) || sizes[k] == 0 || sizes[k] > 0xFFFFFFFFull) return false;
		}
	}
	if (p + 2 > end) return false;
	const size_t prefixLen = (size_t)(p - rec);
	out.meta.payloadHash = readLE16(p);
	p += 2;
	const uint64_t headerLen = (uint64_t)(p - rec);
	uint64_t bodyBytes = 0;
	if (raw) {
		if (out.noteCount > kMaxNoteCount / sizeof(Note)) return false;
		bodyBytes = out.noteCount * sizeof(Note);
	}
	else {
		uint64_t planeSum = 0;
		for (int k = 0; k < 5; ++k) {
			if (sizes[k] > kMaxNoteCount - planeSum) return false;
			planeSum += sizes[k];
		}
		bodyBytes = constMetaBytes(out.meta.constMask) + planeSum;
	}
	if (headerLen > kMaxNoteCount || bodyBytes > kMaxNoteCount) return false;
	if (headerLen > UINT64_MAX - bodyBytes) return false;
	if (bodyBytes > avail || headerLen > avail - bodyBytes) return false;
	out.meta.recordBytes = headerLen + bodyBytes;
	out.meta.posBytes = sizes[0];
	out.meta.durBytes = sizes[1];
	out.meta.idxBytes = sizes[2];
	out.meta.laneBytes = sizes[3];
	out.meta.typeBytes = sizes[4];
	out.meta.spanUnits = (uint8_t)kShardUnitsPerSecond;
	out.body = rec + (size_t)headerLen;
	out.bodyBytes = bodyBytes;
	uint16_t crc = crc16Update(0xFFFFu, rec, prefixLen);
	crc = crc16Update(crc, out.body, (size_t)out.bodyBytes);
	if (crc != (uint16_t)out.meta.payloadHash) return false;
	return true;
}

// v10 record layout (adaptive shards, 63-bit counts and sizes):
//   u8 kind | u8 scaleRaw | 8-byte basePos double bits | u8 spanUnits
//   varint noteCount | varint plane sizes | u16 payloadCRC | body
// spanUnits is in 1/8 s units (1..32 => 0.125..4 s).
static inline bool parseFileShardRecord(const uint8_t* rec, size_t avail, ParsedFileShardRecord& out) {
	out = ParsedFileShardRecord();
	if (!rec || avail < 13) return false;
	const uint8_t* p = rec;
	const uint8_t* const end = rec + avail;
	const uint8_t kind = *p++;
	const uint8_t scaleRaw = *p++;
	const uint64_t baseBits = readLE64(p);
	p += 8;
	const double basePos = doubleOf(baseBits);
	const uint8_t spanUnits = *p++;
	if (!std::isfinite(basePos)) return false;
	if (spanUnits < kShardUnitsMin || spanUnits > kShardUnitsLongMax) return false;
	const double endPos = basePos + (double)spanUnits * kShardUnitSeconds;
	if (!std::isfinite(endPos) || !(endPos > basePos)) return false;
	out.meta.basePos = basePos;
	out.meta.endPos = endPos;
	out.meta.spanUnits = spanUnits;
	out.meta.constMask = (uint8_t)(kind & 0x0Fu);
	out.meta.flags = (uint8_t)((kind >> 4) & 0x0Fu);
	if (out.meta.flags & ~(uint8_t)(kFlagPosEscapes | kFlagPosRaw | kFlagDurRaw | kFlagShardRaw)) return false;
	const bool posRow = (scaleRaw & 0x80u) != 0;
	const bool posTick = (scaleRaw & 0x40u) != 0;
	if (posRow && posTick) return false;
	const uint8_t scale = (uint8_t)(scaleRaw & 0x3Fu);
	uint64_t nc = 0;
	if (!getVar(p, end, nc) || nc == 0 || nc > kMaxNoteCount) return false;
	out.noteCount = nc;
	uint64_t sizes[5] = { 0, 0, 0, 0, 0 };
	const bool raw = (out.meta.flags & kFlagShardRaw) != 0;
	if (raw) {
		if (out.meta.constMask != 0 || out.meta.flags != kFlagShardRaw || scaleRaw != 0) return false;
	}
	else {
		if (scale > 62) return false;
		if ((posRow || posTick) && (out.meta.flags & kFlagPosRaw)) return false;
		if (posTick) out.meta.flags = (uint8_t)(out.meta.flags | kFlagPosRow | kFlagPosTick);
		else if (posRow) out.meta.flags = (uint8_t)(out.meta.flags | kFlagPosRow);
		out.meta.scaleExp = (int16_t)scale;
		if (!getVar(p, end, sizes[0]) || sizes[0] == 0 || sizes[0] > kMaxNoteCount) return false;
		const uint8_t constBits[5] = { 0, 8, 1, 4, 2 };
		for (int k = 1; k < 5; ++k) {
			if (out.meta.constMask & constBits[k]) { sizes[k] = 0; continue; }
			if (!getVar(p, end, sizes[k]) || sizes[k] == 0 || sizes[k] > kMaxNoteCount) return false;
		}
	}
	if (p + 2 > end) return false;
	const size_t prefixLen = (size_t)(p - rec);
	out.meta.payloadHash = readLE16(p);
	p += 2;
	const uint64_t headerLen = (uint64_t)(p - rec);
	uint64_t bodyBytes = 0;
	if (raw) {
		if (out.noteCount > kMaxNoteCount / sizeof(Note)) return false;
		bodyBytes = out.noteCount * sizeof(Note);
	}
	else {
		uint64_t planeSum = 0;
		for (int k = 0; k < 5; ++k) {
			if (sizes[k] > kMaxNoteCount - planeSum) return false;
			planeSum += sizes[k];
		}
		bodyBytes = constMetaBytes(out.meta.constMask) + planeSum;
	}
	if (bodyBytes > kMaxNoteCount || headerLen > kMaxNoteCount) return false;
	if (headerLen > UINT64_MAX - bodyBytes) return false;
	if (bodyBytes > avail || headerLen > avail - bodyBytes) return false;
	out.meta.recordBytes = headerLen + bodyBytes;
	out.meta.posBytes = sizes[0];
	out.meta.durBytes = sizes[1];
	out.meta.idxBytes = sizes[2];
	out.meta.laneBytes = sizes[3];
	out.meta.typeBytes = sizes[4];
	out.body = rec + (size_t)headerLen;
	out.bodyBytes = bodyBytes;
	uint16_t crc = crc16Update(0xFFFFu, rec, prefixLen);
	crc = crc16Update(crc, out.body, (size_t)out.bodyBytes);
	if (crc != (uint16_t)out.meta.payloadHash) return false;
	return true;
}

// Legacy v9 whole-file parser (fixed 1-second literal seek table, uint32
// offsets, no embedded base/span). Kept so existing v9 charts still decode.
static inline bool parseFileV9(const uint8_t* data, size_t size, ParsedFile& out) {
	out = ParsedFile();
	FileHeader h;
	std::memcpy(&h, data, sizeof(h));
	if (h.ver != kLegacyFileVersion || h.headerBytes != sizeof(FileHeader)) return false;
	if (h.flags != 0 || h.dirOffset != sizeof(FileHeader)) return false;
	if (h.dataOffset < sizeof(FileHeader) || h.dataOffset > h.fileBytes || h.fileBytes != size) return false;
	if (h.fileBytes > 0xFFFFFFFFull) return false;
	if (((h.dataOffset - sizeof(FileHeader)) % 4u) != 0) return false;
	const uint64_t seekCount = (h.dataOffset - sizeof(FileHeader)) / 4u;
	if (seekCount > 0xFFFFFFFFull) return false;
	int64_t baseSecond = 0;
	std::memcpy(&baseSecond, &h.reserved, 8);
	if (fnv1a(data + sizeof(FileHeader), size - sizeof(FileHeader)) != h.bodyHash) return false;
	if (h.shardCount == 0) {
		if (h.noteCount != 0 || seekCount != 0 || h.dataOffset != sizeof(FileHeader)
			|| h.fileBytes != sizeof(FileHeader) || baseSecond != 0) return false;
		out.hdr = h;
		out.ok = true;
		return true;
	}
	if (seekCount == 0 || (uint64_t)h.shardCount > seekCount) return false;
	if (h.noteCount > kMaxNoteCount) return false;
	const int64_t kMaxSecond = (int64_t)9007199254740992LL;
	if (baseSecond < -kMaxSecond || baseSecond > kMaxSecond) return false;
	if (seekCount - 1 > (uint64_t)(kMaxSecond - baseSecond)) return false;
	out.seekBaseSecond = baseSecond;
	out.seekOffsets.resize((size_t)seekCount);
	for (size_t b = 0; b < (size_t)seekCount; ++b)
		out.seekOffsets[b] = readLE32(data + sizeof(FileHeader) + b * 4u);
	if (out.seekOffsets.front() == 0 || out.seekOffsets.back() == 0) return false;
	uint64_t globalBytes = 0;
	if (!parseGlobalDurBlock(data, size, h, out.globalDurBits, globalBytes)) return false;
	if (globalBytes == 0 || h.dataOffset + globalBytes >= h.fileBytes) return false;

	out.dirOwned.reserve(h.shardCount);
	out.offsets.reserve(h.shardCount);
	uint64_t cursor = h.dataOffset + globalBytes;
	uint64_t sum = 0;
	uint32_t count = 0;
	for (size_t b = 0; b < (size_t)seekCount; ++b) {
		const uint64_t off = out.seekOffsets[b];
		if (off == 0) continue;
		if (off != cursor || off < h.dataOffset || off >= size) return false;
		const uint8_t* rec = data + (size_t)off;
		ParsedFileShardRecord parsed;
		if (!parseFileShardRecordV9(rec, size - (size_t)off, parsed)) return false;
		DirEntry e{};
		const int64_t sec = baseSecond + (int64_t)b;
		e.firstPosBits = bitsOf((double)sec);
		e.dataOffset = off;
		e.compressedBytes = parsed.meta.recordBytes;
		e.noteCount = parsed.noteCount;
		e.scaleExp = parsed.meta.scaleExp;
		e.constMask = parsed.meta.constMask;
		e.spanUnits = (uint8_t)kShardUnitsPerSecond;
		e.flags = parsed.meta.flags;
		e.recordVersion = kLegacyFileVersion;
		e.posBytes = parsed.meta.posBytes;
		e.durBytes = parsed.meta.durBytes;
		e.idxBytes = parsed.meta.idxBytes;
		e.laneBytes = parsed.meta.laneBytes;
		e.typeBytes = parsed.meta.typeBytes;
		e.payloadHash = parsed.meta.payloadHash;
		if (!out.globalDurBits.empty()) {
			e.globalDurBits = out.globalDurBits.data();
			e.globalDurCount = (uint64_t)out.globalDurBits.size();
		}
		out.dirOwned.push_back(e);
		out.offsets.push_back(off);
		if (parsed.meta.recordBytes > kMaxNoteCount - cursor) return false;
		cursor += parsed.meta.recordBytes;
		if (cursor > size) return false;
		if (parsed.noteCount > kMaxNoteCount - sum) return false;
		sum += parsed.noteCount;
		++count;
	}
	if (count != h.shardCount || sum != h.noteCount || cursor != h.fileBytes) return false;
	out.hdr = h;
	out.dir = out.dirOwned.data();
	out.ok = true;
	return true;
}

static inline bool parseFile(const uint8_t* data, size_t size, ParsedFile& out) {
	out = ParsedFile();
	if (!data || size < sizeof(FileHeader)) return false;
	FileHeader h;
	std::memcpy(&h, data, sizeof(h));
	if (std::memcmp(h.magic, "FVC6", 4) != 0) return false;
	if (h.ver == kLegacyFileVersion) return parseFileV9(data, size, out);
	if (h.ver != kFileVersion || h.headerBytes != sizeof(FileHeader)) return false;
	if (h.flags != 0 || h.dirOffset != sizeof(FileHeader)) return false;
	if (h.dataOffset < sizeof(FileHeader) || h.dataOffset > h.fileBytes || h.fileBytes != size) return false;
	if (h.fileBytes > kMaxNoteCount) return false;
	if (((h.dataOffset - sizeof(FileHeader)) % 8u) != 0) return false;
	const uint64_t seekCount = (h.dataOffset - sizeof(FileHeader)) / 8u;
	if (seekCount > (uint64_t)(SIZE_MAX / sizeof(uint64_t))) return false;
	int64_t baseSecond = 0;
	std::memcpy(&baseSecond, &h.reserved, 8);
	if (fnv1a(data + sizeof(FileHeader), size - sizeof(FileHeader)) != h.bodyHash) return false;
	if (h.shardCount == 0) {
		if (h.noteCount != 0 || seekCount != 0 || h.dataOffset != sizeof(FileHeader)
			|| h.fileBytes != sizeof(FileHeader) || baseSecond != 0) return false;
		out.hdr = h;
		out.ok = true;
		return true;
	}
	if (seekCount == 0) return false;
	if (h.noteCount == 0 || h.noteCount > kMaxNoteCount) return false;
	const int64_t kMaxSecond = (int64_t)9007199254740992LL;
	if (baseSecond < -kMaxSecond || baseSecond > kMaxSecond) return false;
	if (seekCount - 1 > (uint64_t)(kMaxSecond - baseSecond)) return false;
	out.seekBaseSecond = baseSecond;
	out.seekOffsets.resize((size_t)seekCount);
	for (size_t b = 0; b < (size_t)seekCount; ++b)
		out.seekOffsets[b] = readLE64(data + sizeof(FileHeader) + b * 8u);
	if (out.seekOffsets.front() == 0 || out.seekOffsets.back() == 0) return false;
	uint64_t globalBytes = 0;
	if (!parseGlobalDurBlock(data, size, h, out.globalDurBits, globalBytes)) return false;
	if (globalBytes == 0 || h.dataOffset + globalBytes >= h.fileBytes) return false;

	out.dirOwned.reserve(h.shardCount);
	out.offsets.reserve(h.shardCount);
	uint64_t cursor = h.dataOffset + globalBytes;
	uint64_t sum = 0;
	double prevEnd = -std::numeric_limits<double>::infinity();
	for (uint32_t s = 0; s < h.shardCount; ++s) {
		if (cursor >= size) return false;
		const uint8_t* rec = data + (size_t)cursor;
		ParsedFileShardRecord parsed;
		if (!parseFileShardRecord(rec, size - (size_t)cursor, parsed)) return false;
		if (s && parsed.meta.basePos < prevEnd) return false;
		DirEntry e{};
		e.firstPosBits = bitsOf(parsed.meta.basePos);
		e.dataOffset = cursor;
		e.compressedBytes = parsed.meta.recordBytes;
		e.noteCount = parsed.noteCount;
		e.scaleExp = parsed.meta.scaleExp;
		e.constMask = parsed.meta.constMask;
		e.spanUnits = parsed.meta.spanUnits;
		e.flags = parsed.meta.flags;
		e.recordVersion = kFileVersion;
		e.posBytes = parsed.meta.posBytes;
		e.durBytes = parsed.meta.durBytes;
		e.idxBytes = parsed.meta.idxBytes;
		e.laneBytes = parsed.meta.laneBytes;
		e.typeBytes = parsed.meta.typeBytes;
		e.payloadHash = parsed.meta.payloadHash;
		if (!out.globalDurBits.empty()) {
			e.globalDurBits = out.globalDurBits.data();
			e.globalDurCount = (uint64_t)out.globalDurBits.size();
		}
		out.dirOwned.push_back(e);
		out.offsets.push_back(cursor);
		if (parsed.meta.recordBytes > kMaxNoteCount - cursor) return false;
		cursor += parsed.meta.recordBytes;
		if (cursor > size) return false;
		if (parsed.noteCount > kMaxNoteCount - sum) return false;
		sum += parsed.noteCount;
		prevEnd = parsed.meta.endPos;
	}
	if (out.dirOwned.size() != h.shardCount || sum != h.noteCount || cursor != h.fileBytes) return false;
	// Validate the literal seek table: nonzero entries point at the first
	// shard that overlaps the 1-second bucket; empty seconds have no shard.
	size_t sCursor = 0;
	for (size_t b = 0; b < (size_t)seekCount; ++b) {
		const double sec = (double)(baseSecond + (int64_t)b);
		const double secEnd = sec + 1.0;
		while (sCursor < out.dirOwned.size() && out.dirOwned[sCursor].endPos() <= sec) ++sCursor;
		const bool overlaps = sCursor < out.dirOwned.size()
			&& out.dirOwned[sCursor].basePos() < secEnd && out.dirOwned[sCursor].endPos() > sec;
		const uint64_t off = out.seekOffsets[b];
		if (off == 0) {
			if (overlaps) return false;
			continue;
		}
		if (!overlaps || off != out.offsets[sCursor]) return false;
	}
	out.hdr = h;
	out.dir = out.dirOwned.data();
	out.ok = true;
	return true;
}

// ============================================================
// Position codec (per shard)
//
// pos = k * 2^-E, exact for every double on a dyadic grid. A per-shard
// GCD (G) folds the musical grid out of the gap values. Gaps then use:
//   bit 0        : gap == previous gap
//   else bit 1   : gap is one of <=8 dictionary values (id bits)
//   else         : zigzag(gap - previous gap) varint
// Non-dyadic doubles fall back to a per-note escape plane (or the whole
// position stream goes raw when that is smaller).
// ============================================================
struct PosPlan {
	int scaleExp = 0;
	bool rowForm = false;
	bool tickForm = false;
	uint64_t gridG = 1;
	uint64_t gridR = 0;
	std::vector<uint64_t> gapDict;
	std::vector<int64_t> k;
	std::vector<uint64_t> q;
};

static inline int64_t kOfPos(double pos, int E) {
	return (int64_t)std::llround(pos * std::ldexp(1.0, E));
}
static inline double posOfK(int64_t k, int E) {
	return (double)k * std::ldexp(1.0, -E);
}

static void chooseScale(const Note* notes, size_t n, double basePos, int& E, bool& anyEscape, PosPlan& plan) {
	// Positions are coded RELATIVE to the shard's 1 s bucket base. A shard
	// is at most 1 s long, so a high dyadic scale (which makes common ms
	// positions exact) still fits int64 even when the absolute chart time
	// is large. This is what keeps 0.075 s / 0.125 s grids from escaping
	// every note to a raw double.
	const double base = basePos;
	double maxOffset = 0.0;
	int need = 0;
	for (size_t i = 0; i < n; ++i) {
		const double d = notes[i].pos - base;
		if (d > maxOffset) maxOffset = d;
		if (d == 0.0) continue;
		int e = 0;
		const double frac = std::frexp(d, &e);
		uint64_t mant = (uint64_t)std::llround(std::ldexp(frac, 53));
		if (mant == 0) continue;
		int tz = 0;
		while ((mant & 1u) == 0) { mant >>= 1; ++tz; }
		int want = 53 - e - tz;
		if (want < 0) want = 0;
		if (want > need) need = want;
	}
	if (need < 0) need = 0;
	int cap = 62;
	if (maxOffset > 0.0) {
		int e = 0;
		std::frexp(maxOffset, &e);
		cap = 62 - e;
		if (cap > 62) cap = 62;
		if (cap < 0) cap = 0;
	}
	if (need > cap) need = cap;
	E = need;
	for (; E <= cap; ++E) {
		bool exact = true;
		for (size_t i = 0; i < n; ++i) {
			const int64_t k = kOfPos(notes[i].pos - base, E);
			if (base + posOfK(k, E) != notes[i].pos) { exact = false; break; }
		}
		if (exact) break;
	}
	if (E > cap) E = need;

	plan.k.resize(n);
	plan.q.resize(n);
	plan.scaleExp = E;
	anyEscape = false;
	for (size_t i = 0; i < n; ++i) {
		const int64_t k = kOfPos(notes[i].pos - base, E);
		plan.k[i] = k;
		if (base + posOfK(k, E) != notes[i].pos) anyEscape = true;
	}
	uint64_t G = 0;
	for (size_t i = 1; i < n; ++i) {
		uint64_t d = (uint64_t)(plan.k[i] >= plan.k[i - 1] ? plan.k[i] - plan.k[i - 1] : plan.k[i - 1] - plan.k[i]);
		while (d) {
			const uint64_t t = G % d;
			G = d;
			d = t;
		}
	}
	if (G == 0) G = 1;
	plan.gridG = G;
	plan.gridR = n ? (uint64_t)(plan.k[0] % (int64_t)G) : 0;
	for (size_t i = 0; i < n; ++i)
		plan.q[i] = ((uint64_t)plan.k[i] - plan.gridR) / G;
}

static void buildGapDict(const PosPlan& plan, std::vector<uint64_t>& dict) {
	dict.clear();
	if (plan.q.size() < 2) return;
	struct Ent { uint64_t v; uint32_t c; } top[8];
	size_t tc = 0;
	for (size_t i = 1; i < plan.q.size(); ++i) {
		const uint64_t g = plan.q[i] - plan.q[i - 1];
		size_t j = 0;
		for (; j < tc; ++j) if (top[j].v == g) { ++top[j].c; break; }
		if (j == tc && tc < 8) { top[tc].v = g; top[tc].c = 1; ++tc; }
	}
	std::sort(top, top + tc, [](const Ent& a, const Ent& b) {
		if (a.c != b.c) return a.c > b.c;
		return a.v < b.v;
	});
	for (size_t i = 0; i < tc; ++i) dict.push_back(top[i].v);
}

// Compact bitstream fallback (record scale-exp bits 7 and 6 = 0): the gap
// recurrence form is smaller for short sparse shards where the row coder
// header costs more than the data.
static inline void encodePosCompact(const Note* notes, size_t n, int E, PosPlan& plan,
									bool anyEscape, std::vector<uint8_t>& out) {
	buildGapDict(plan, plan.gapDict);
	BitWriter w;
	w.putU(plan.q.empty() ? 0 : plan.q[0]);
	w.putU(plan.gridG);
	w.putU(plan.gridR);
	const uint64_t firstGap = n > 1 ? plan.q[1] - plan.q[0] : 0;
	if (n > 1) w.putU(firstGap);
	w.put((uint32_t)plan.gapDict.size(), 4);
	for (uint64_t g : plan.gapDict)
		w.putI((int64_t)g - (int64_t)firstGap);
	const int gapBits = ceilLog2((uint32_t)plan.gapDict.size());
	uint64_t prev = firstGap;
	for (size_t i = 2; i < n; ++i) {
		const uint64_t g = plan.q[i] - plan.q[i - 1];
		if (g == prev) {
			w.put(1, 1);
		} else {
			w.put(0, 1);
			size_t di = 0;
			for (; di < plan.gapDict.size(); ++di) if (plan.gapDict[di] == g) break;
			if (di < plan.gapDict.size()) {
				w.put(1, 1);
				w.put((uint32_t)di, gapBits);
			} else {
				w.put(0, 1);
				w.putI((int64_t)g - (int64_t)prev);
			}
		}
		prev = g;
	}
	if (anyEscape) {
		for (size_t i = 0; i < n; ++i)
			w.put(posOfK(plan.k[i], E) == notes[i].pos ? 0 : 1, 1);
		for (size_t i = 0; i < n; ++i)
			if (posOfK(plan.k[i], E) != notes[i].pos) w.put64(bitsOf(notes[i].pos));
	}
	w.flush();
	out = std::move(w.out);
}

template <class Target>
static inline bool decodePosCompactIntoTarget(const uint8_t* data, size_t bytes, size_t n, int E,
									   uint16_t flags, double basePos, Target& out) {
	if (E < 0 || E > 62) return false;
	BitReader r(data, bytes);
	const uint64_t q0 = r.getU();
	const uint64_t G = r.getU();
	const uint64_t R = r.getU();
	uint64_t firstGap = 0;
	if (n > 1) firstGap = r.getU();
	if (firstGap > (uint64_t)INT64_MAX) return false;
	const uint32_t dictCount = r.get(4);
	if (dictCount > 8 || G == 0) return false;
	uint64_t dict[8];
	const int64_t fg = (int64_t)firstGap;
	for (uint32_t i = 0; i < dictCount; ++i) {
		const int64_t d = r.getI();
		if ((d > 0 && fg > INT64_MAX - d) || (d < 0 && fg < INT64_MIN - d)) return false;
		const int64_t v = fg + d;
		if (v < 0) return false;
		dict[i] = (uint64_t)v;
	}
	auto writeAt = [&](size_t i, uint64_t q) -> bool {
		if (q > (UINT64_MAX - R) / G) return false;
		const uint64_t uk = q * G + R;
		if (uk > (uint64_t)INT64_MAX) return false;
		out.setPos(i, basePos + posOfK((int64_t)uk, E));
		return true;
	};
	if (!writeAt(0, q0)) return false;
	if (n > 1) {
		if (q0 > UINT64_MAX - firstGap) return false;
		uint64_t q = q0 + firstGap;
		uint64_t prevGap = firstGap;
		if (!writeAt(1, q)) return false;
		const int gapBits = ceilLog2(dictCount);
		for (size_t i = 2; i < n; ++i) {
			uint64_t g;
			if (r.get(1)) g = prevGap;
			else if (r.get(1)) {
				const uint32_t id = r.get(gapBits);
				if (id >= dictCount) return false;
				g = dict[id];
			} else {
				const int64_t d = r.getI();
				g = (uint64_t)((int64_t)prevGap + d);
			}
			if (q > UINT64_MAX - g) return false;
			q += g;
			if (!writeAt(i, q)) return false;
			prevGap = g;
		}
	}
	if (flags & kFlagPosEscapes) {
		std::vector<uint8_t> esc(n);
		for (size_t i = 0; i < n; ++i) esc[i] = (uint8_t)r.get(1);
		for (size_t i = 0; i < n; ++i)
			if (esc[i]) out.setPos(i, doubleOf(r.get64()));
	}
	return r.ok && r.done();
}

// Tick position plane (record scale-exp bit 6 = 1):
//   svarint firstTick | varint rowCount | countMode byte + count header
//   | varint gapPaletteCount + delta-coded gap ticks | varint lag
//   | optional 16-bit range-coded count/gap stream
// countMode: 0 = palette order-1 counts in stream, 1 = raw 32-bit counts
// in stream, 2 = palette RLE runs in header, 3 = constant count in header.
// Rows are decoded from integer 1e-13 s ticks as ((double)t / 1e10) / 1000.0.
// With lag > 0, lag prefix gap symbols are coded order-1, then each gap is
// predicted from the symbol lag rows back. A match flag uses context
// (predicted symbol, previous two flags); a mismatch codes the zigzagged
// symbol index difference with a model selected by the predicted symbol.
// lag = 0 codes every gap symbol with an order-1 model.
// Cyclic BWT helpers for the compact tick gap stream. The input always ends
// with a unique 0 sentinel; symbols are 1..K. Decoding is O(n) via LF
// mapping, so a whole shard's gaps decode without per-row arithmetic work.
template <typename Idx>
static void saisNaive(const std::vector<Idx>& s, std::vector<Idx>& sa) {
	const Idx n = (Idx)s.size();
	sa.resize((size_t)n);
	for (Idx i = 0; i < n; ++i) sa[(size_t)i] = i;
	std::sort(sa.begin(), sa.end(), [&](Idx a, Idx b) {
		if (a == b) return false;
		while (a < n && b < n) {
			if (s[(size_t)a] != s[(size_t)b]) return s[(size_t)a] < s[(size_t)b];
			++a; ++b;
		}
		return a == n;
	});
}
template <typename Idx>
static void saisRec(const std::vector<Idx>& s, Idx upper, std::vector<Idx>& sa) {
	const Idx n = (Idx)s.size();
	if (n == 0) { sa.clear(); return; }
	if (n == 1) { sa.assign(1, 0); return; }
	if (n == 2) {
		sa.resize(2);
		if (s[0] < s[1]) { sa[0] = 0; sa[1] = 1; }
		else { sa[0] = 1; sa[1] = 0; }
		return;
	}
	if (n < 32) { saisNaive(s, sa); return; }
	std::vector<uint8_t> ls((size_t)n, 0);
	for (Idx i = n - 2; i >= 0; --i)
		ls[(size_t)i] = (uint8_t)(s[(size_t)i] == s[(size_t)(i + 1)] ? ls[(size_t)(i + 1)]
				: (s[(size_t)i] < s[(size_t)(i + 1)]));
	std::vector<Idx> sum_l((size_t)upper + 2u, 0), sum_s((size_t)upper + 2u, 0);
	for (Idx i = 0; i < n; ++i) {
		if (!ls[(size_t)i]) ++sum_s[(size_t)s[(size_t)i]];
		else ++sum_l[(size_t)s[(size_t)i] + 1u];
	}
	for (Idx i = 0; i <= upper; ++i) {
		sum_s[(size_t)i] += sum_l[(size_t)i];
		if (i < upper) sum_l[(size_t)i + 1u] += sum_s[(size_t)i];
	}
	auto induce = [&](const std::vector<Idx>& lms) {
		sa.assign((size_t)n, -1);
		std::vector<Idx> buf((size_t)upper + 2u);
		std::copy(sum_s.begin(), sum_s.end(), buf.begin());
		for (Idx d : lms) {
			if (d < 0 || d >= n) continue;
			sa[(size_t)buf[(size_t)s[(size_t)d]]++] = d;
		}
		std::copy(sum_l.begin(), sum_l.end(), buf.begin());
		sa[(size_t)buf[(size_t)s[(size_t)(n - 1)]]++] = n - 1;
		for (Idx i = 0; i < n; ++i) {
			const Idx v = sa[(size_t)i];
			if (v >= 1 && !ls[(size_t)(v - 1)]) {
				sa[(size_t)buf[(size_t)s[(size_t)(v - 1)]]++] = v - 1;
			}
		}
		std::copy(sum_l.begin(), sum_l.end(), buf.begin());
		for (Idx i = n - 1; i >= 0; --i) {
			const Idx v = sa[(size_t)i];
			if (v >= 1 && ls[(size_t)(v - 1)]) {
				sa[(size_t)--buf[(size_t)s[(size_t)(v - 1)] + 1u]] = v - 1;
			}
		}
	};
	std::vector<Idx> lms_map((size_t)n + 1u, -1);
	Idx m = 0;
	for (Idx i = 1; i < n; ++i) {
		if (!ls[(size_t)(i - 1)] && ls[(size_t)i]) lms_map[(size_t)i] = m++;
	}
	std::vector<Idx> lms;
	lms.reserve((size_t)m);
	for (Idx i = 1; i < n; ++i) {
		if (!ls[(size_t)(i - 1)] && ls[(size_t)i]) lms.push_back(i);
	}
	induce(lms);
	if (m > 0) {
		std::vector<Idx> sorted_lms;
		sorted_lms.reserve((size_t)m);
		for (Idx v : sa) {
			if (v >= 0 && lms_map[(size_t)v] != -1) sorted_lms.push_back(v);
		}
		if ((Idx)sorted_lms.size() != m) { sa.clear(); return; }
		std::vector<Idx> rec_s((size_t)m);
		Idx rec_upper = 0;
		rec_s[(size_t)lms_map[(size_t)sorted_lms[0]]] = 0;
		for (Idx i = 1; i < m; ++i) {
			Idx l = sorted_lms[(size_t)(i - 1)], r = sorted_lms[(size_t)i];
			const Idx end_l = (lms_map[(size_t)l] + 1 < m)
				? lms[(size_t)(lms_map[(size_t)l] + 1)] : n;
			const Idx end_r = (lms_map[(size_t)r] + 1 < m)
				? lms[(size_t)(lms_map[(size_t)r] + 1)] : n;
			bool same = true;
			if (end_l - l != end_r - r) same = false;
			else {
				while (l < end_l) {
					if (s[(size_t)l] != s[(size_t)r]) break;
					++l; ++r;
				}
				if (l == n || r == n || s[(size_t)l] != s[(size_t)r]) same = false;
			}
			if (!same) ++rec_upper;
			rec_s[(size_t)lms_map[(size_t)sorted_lms[(size_t)i]]] = rec_upper;
		}
		std::vector<Idx> rec_sa;
		saisRec(rec_s, rec_upper, rec_sa);
		if ((Idx)rec_sa.size() != m) { sa.clear(); return; }
		for (Idx i = 0; i < m; ++i) sorted_lms[(size_t)i] = lms[(size_t)rec_sa[(size_t)i]];
		induce(sorted_lms);
	}
}
static bool bwtEncodeCyclic(const std::vector<uint8_t>& x, std::vector<uint8_t>& L,
							uint64_t& primary) {
	const size_t m = x.size();
	if (m < 2 || (uint64_t)m > kMaxNoteCount - 1u) return false;
	std::vector<uint8_t> tmpL(m);
	uint64_t tmpPrimary = 0;
	if (m <= 0x7FFFFFFFull) {
		std::vector<int32_t> s(m);
		int32_t upper = 0;
		for (size_t i = 0; i < m; ++i) {
			s[i] = x[i];
			if (s[i] > upper) upper = s[i];
		}
		std::vector<int32_t> sa;
		saisRec(s, upper, sa);
		if (sa.size() != m) return false;
		for (size_t i = 0; i < m; ++i) {
			const int32_t v = sa[i];
			if (v < 0 || (size_t)v >= m) return false;
			tmpL[i] = x[v == 0 ? m - 1u : (size_t)v - 1u];
			if (v == 0) tmpPrimary = i;
		}
	} else {
		std::vector<int64_t> s(m);
		int64_t upper = 0;
		for (size_t i = 0; i < m; ++i) {
			s[i] = x[i];
			if (s[i] > upper) upper = s[i];
		}
		std::vector<int64_t> sa;
		saisRec(s, upper, sa);
		if (sa.size() != m) return false;
		for (size_t i = 0; i < m; ++i) {
			const int64_t v = sa[i];
			if (v < 0 || (uint64_t)v >= (uint64_t)m) return false;
			tmpL[i] = x[v == 0 ? m - 1u : (size_t)v - 1u];
			if (v == 0) tmpPrimary = i;
		}
	}
	L = std::move(tmpL);
	primary = tmpPrimary;
	return true;
}
static inline void bwtPutGamma(ArithCoder& ac, uint16_t* pUnary, uint16_t* pRem, uint64_t z) {
	const uint64_t v = z + 1u;
	int k = 0;
	while (k < 63 && ((uint64_t)1u << (k + 1)) <= v) ++k;
	for (int j = 0; j < k; ++j) ac.bit16(pUnary[j], 1);
	ac.bit16(pUnary[k], 0);
	const uint64_t rem = v - ((uint64_t)1u << k);
	for (int j = k - 1; j >= 0; --j) ac.bit16(pRem[j], (uint32_t)((rem >> j) & 1u));
}
static inline bool bwtGetGamma(ArithCoder& ac, uint16_t* pUnary, uint16_t* pRem, uint64_t& z) {
	int k = 0;
	while (k <= 63) {
		if (ac.decBit16(pUnary[k]) == 0) break;
		++k;
	}
	if (k > 63) return false;
	uint64_t rem = 0;
	for (int j = k - 1; j >= 0; --j) rem = (rem << 1) | ac.decBit16(pRem[j]);
	const uint64_t v = ((uint64_t)1u << k) + rem;
	if (v == 0 || v - 1u > kMaxNoteCount) return false;
	z = v - 1u;
	return true;
}
template <typename Sym>
static bool bwtBuildGapRanks(const std::vector<Sym>& syms, uint32_t K,
							 uint64_t& primary, std::vector<uint8_t>& ranks) {
	const size_t n = syms.size();
	if (n == 0 || K < 2 || K > 64 || (uint64_t)n > kMaxNoteCount - 1u) return false;
	std::vector<uint8_t> x(n + 1);
	for (size_t i = 0; i < n; ++i) {
		if (syms[i] >= K) return false;
		x[i] = (uint8_t)(syms[i] + 1u);
	}
	x[n] = 0;
	std::vector<uint8_t> L;
	if (!bwtEncodeCyclic(x, L, primary)) return false;
	uint8_t mtf[66];
	for (uint32_t i = 0; i <= K; ++i) mtf[i] = (uint8_t)i;
	ranks.resize(L.size());
	for (size_t i = 0; i < L.size(); ++i) {
		const uint8_t v = L[i];
		uint32_t j = 0;
		while (j <= K && mtf[j] != v) ++j;
		if (j > K) return false;
		ranks[i] = (uint8_t)j;
		if (j) {
			for (uint32_t q = j; q > 0; --q) mtf[q] = mtf[q - 1];
			mtf[0] = v;
		}
	}
	return true;
}
static void bwtWriteGapRanks(ArithCoder& ac, const std::vector<uint8_t>& ranks, uint32_t K) {
	uint16_t pUnary[64], pRem[64];
	for (int i = 0; i < 64; ++i) { pUnary[i] = 32768u; pRem[i] = 32768u; }
	Tree16 nz;
	nz.init(1, K);
	uint64_t run = 0;
	for (uint8_t r : ranks) {
		if (r == 0) ++run;
		else {
			bwtPutGamma(ac, pUnary, pRem, run);
			run = 0;
			nz.put(ac, 0, (uint32_t)r - 1u);
		}
	}
	bwtPutGamma(ac, pUnary, pRem, run);
}
static bool bwtReadGapRanks(ArithCoder& ac, size_t gapLen, uint32_t K, uint64_t primary,
							std::vector<uint32_t>& syms) {
	if (K < 2 || K > 64) return false;
	if ((uint64_t)gapLen > kMaxNoteCount - 1u) return false;
	const size_t m = gapLen + 1u;
	if (primary >= (uint64_t)m || m < 2) return false;
	uint16_t pUnary[64], pRem[64];
	for (int i = 0; i < 64; ++i) { pUnary[i] = 32768u; pRem[i] = 32768u; }
	Tree16 nz;
	nz.init(1, K);
	static thread_local std::vector<uint8_t> Lbuf;
	static thread_local std::vector<uint64_t> nextBuf;
	Lbuf.resize(m);
	uint8_t mtf[66];
	for (uint32_t i = 0; i <= K; ++i) mtf[i] = (uint8_t)i;
	size_t at = 0;
	while (at < m) {
		uint64_t run = 0;
		if (!bwtGetGamma(ac, pUnary, pRem, run)) return false;
		if (run > (uint64_t)(m - at)) return false;
		if (run) {
			std::memset(Lbuf.data() + at, mtf[0], (size_t)run);
			at += (size_t)run;
		}
		if (at == m) break;
		uint32_t nzSym = 0;
		if (!nz.get(ac, 0, nzSym) || nzSym >= K) return false;
		const uint32_t j = nzSym + 1u;
		if (j > K) return false;
		const uint8_t v = mtf[j];
		for (uint32_t q = j; q > 0; --q) mtf[q] = mtf[q - 1];
		mtf[0] = v;
		Lbuf[at++] = v;
	}
	if (ac.bad()) return false;
	uint64_t count[68] = {};
	for (size_t i = 0; i < m; ++i) {
		const uint8_t v = Lbuf[i];
		if (v > K) return false;
		++count[v];
	}
	uint64_t sum = 0;
	for (uint32_t c = 0; c <= K; ++c) {
		const uint64_t t = count[c];
		count[c] = sum;
		sum += t;
	}
	nextBuf.resize(m);
	for (size_t i = 0; i < m; ++i) nextBuf[i] = count[Lbuf[i]]++;
	syms.resize(gapLen);
	uint64_t row = primary;
	for (size_t k = m; k-- > 0;) {
		if (row >= (uint64_t)m) return false;
		const uint8_t v = Lbuf[(size_t)row];
		if (k == m - 1) {
			if (v != 0) return false;
		} else {
			if (v == 0 || v > K) return false;
			syms[k] = (uint32_t)v - 1u;
		}
		row = nextBuf[(size_t)row];
	}
	return true;
}
static inline bool tickOfPos(double pos, int64_t& t) {
	if (!std::isfinite(pos)) return false;
	const double scaled = pos * 1e13;
	if (!(scaled >= -9.0e18 && scaled <= 9.0e18)) return false;
	const int64_t tv = (int64_t)std::llround(scaled);
	const double back = ((double)tv / 1e10) / 1000.0;
	if (bitsOf(back) != bitsOf(pos)) return false;
	t = tv;
	return true;
}
static inline double posOfTick(int64_t t) {
	return ((double)t / 1e10) / 1000.0;
}
// Two independent tick positions in one SSE2 divide pair. Each lane gets
// the same two correctly-rounded divisions as posOfTick(), so the bits
// are identical.
static inline void posOfTickPair(int64_t t0, int64_t t1, double& p0, double& p1) {
#if defined(FVC6_HAVE_SSE2)
	const __m128d x = _mm_set_pd((double)t1, (double)t0);
	const __m128d y = _mm_div_pd(x, _mm_set1_pd(1e10));
	const __m128d z = _mm_div_pd(y, _mm_set1_pd(1000.0));
	double out[2];
	_mm_storeu_pd(out, z);
	p0 = out[0];
	p1 = out[1];
#else
	p0 = posOfTick(t0);
	p1 = posOfTick(t1);
#endif
}
// Same two positions, returned as raw IEEE bits (avoids the double round
// trip when the caller writes packed Note fields or streaming stores).
static inline void posBitsOfTickPair(int64_t t0, int64_t t1, uint64_t& b0, uint64_t& b1) {
#if defined(FVC6_HAVE_SSE2)
	const __m128d x = _mm_set_pd((double)t1, (double)t0);
	const __m128d y = _mm_div_pd(x, _mm_set1_pd(1e10));
	const __m128d z = _mm_div_pd(y, _mm_set1_pd(1000.0));
	const __m128i zi = _mm_castpd_si128(z);
	b0 = (uint64_t)_mm_cvtsi128_si64(zi);
	b1 = (uint64_t)_mm_cvtsi128_si64(_mm_unpackhi_epi64(zi, zi));
#else
	b0 = bitsOf(posOfTick(t0));
	b1 = bitsOf(posOfTick(t1));
#endif
}
// Worker counts for encode/decode. Encode uses every hardware thread by
// default. Decode also allows every hardware thread, but a shard only grows
// past one thread when it has at least 100,000 notes for each extra worker.
// FVC6_THREADS caps decode; FVC6_ENCODE_THREADS caps encode.
static inline int envThreadCap(const char* name) {
	if (const char* e = std::getenv(name)) {
		const int v = std::atoi(e);
		if (v > 0 && v <= 64) return v;
	}
	return 0;
}
static inline int hardwareThreadCap() {
	const unsigned hw = std::thread::hardware_concurrency();
	if (hw == 0) return 1;
	return (int)(hw > 64u ? 64u : hw);
}
static inline int encodeThreads() {
	const int v = envThreadCap("FVC6_ENCODE_THREADS");
	return v > 0 ? v : hardwareThreadCap();
}
static inline int decodeThreads() {
	const int v = envThreadCap("FVC6_THREADS");
	return v > 0 ? v : hardwareThreadCap();
}
static constexpr size_t kEncodeThreadNotes = 100000;
static constexpr size_t kDecodeThreadNotes = 100000;
// Shard intensity levels: one thread for under 100,000 notes, then one extra
// thread for each full 100,000-note level, capped by maxThreads. Ordinary
// charts stay single-threaded and do not pay for worker startup or extra
// wakeups; large shards use all available threads.
static inline int decodeThreadsForNotes(size_t notes, int maxThreads = 0) {
	if (notes < kDecodeThreadNotes) return 1;
	if (maxThreads <= 0) maxThreads = decodeThreads();
	if (maxThreads <= 1) return 1;
	const size_t levels = notes / kDecodeThreadNotes;
	if (levels <= 1) return 1;
	return (int)std::min<size_t>((size_t)maxThreads, levels);
}
// Maximum notes assigned to one worker for a shard split across `threads`.
static inline size_t decodeMaxNotesPerThread(size_t notes, int threads) {
	if (threads <= 1 || notes == 0) return notes;
	return notes / (size_t)threads + (notes % (size_t)threads != 0 ? 1u : 0u);
}
static inline size_t countEqualBytesSimd(const uint8_t* a, const uint8_t* b, size_t n) {
	size_t i = 0;
	uint64_t eq = 0;
#if defined(FVC6_HAVE_SSE2)
	const __m128i zero = _mm_setzero_si128();
	const __m128i ones = _mm_set1_epi8(1);
	__m128i acc = zero;
	for (; i + 16 <= n; i += 16) {
		const __m128i va = _mm_loadu_si128(reinterpret_cast<const __m128i*>(a + i));
		const __m128i vb = _mm_loadu_si128(reinterpret_cast<const __m128i*>(b + i));
		const __m128i cm = _mm_cmpeq_epi8(va, vb);
		const __m128i eqb = _mm_and_si128(cm, ones);
		acc = _mm_add_epi64(acc, _mm_sad_epu8(eqb, zero));
	}
	uint64_t tmp[2];
	_mm_storeu_si128(reinterpret_cast<__m128i*>(tmp), acc);
	eq = tmp[0] + tmp[1];
#endif
	for (; i < n; ++i) eq += (a[i] == b[i]);
	return (size_t)eq;
}
template <typename Sym>
static inline size_t countEqualRange(const Sym* a, const Sym* b, size_t n) {
	if constexpr (sizeof(Sym) == 1) {
		return countEqualBytesSimd(reinterpret_cast<const uint8_t*>(a),
			reinterpret_cast<const uint8_t*>(b), n);
	} else {
		size_t same = 0;
		for (size_t i = 0; i < n; ++i) same += (a[i] == b[i]);
		return same;
	}
}
static inline double lagEstimate(size_t mis, size_t tot, double lagCost) {
	const double p = (double)mis / (double)tot;
	const double H = (p <= 0.0 || p >= 1.0) ? 0.0
		: (-p * std::log2(p) - (1.0 - p) * std::log2(1.0 - p));
	return H * (double)tot + (double)mis * 2.0 + lagCost;
}
template <typename Sym>
static size_t findBestLag(const std::vector<Sym>& syms, uint32_t K, size_t maxLag, size_t minLen) {
	const size_t len = syms.size();
	if (len < minLen || K < 2) return 0;
	const size_t lim = std::min(maxLag, len / 2);
	if (lim == 0) return 0;
	const double logK = std::log2((double)K);
	double bestEst = 1e300;
	size_t bestLag = 0;
	const Sym* p = syms.data();
	constexpr size_t kBlock = 4096;
	for (size_t lag = 1; lag <= lim; ++lag) {
		const size_t tot = len - lag;
		const double lagCost = (double)lag * logK * 0.4;
		size_t same = 0;
		size_t done = 0;
		bool worse = false;
		while (done < tot) {
			const size_t chunk = std::min(kBlock, tot - done);
			same += countEqualRange(p + lag + done, p + done, chunk);
			done += chunk;
			if (bestLag != 0 && done < tot) {
				const size_t mis = done - same;
				const size_t maxMis = mis + (tot - done);
				const double lo = lagEstimate(mis, tot, lagCost);
				const double hi = lagEstimate(maxMis, tot, lagCost);
				const double eps = 1e-9 * (1.0 + std::fabs(bestEst));
				if (std::min(lo, hi) > bestEst + eps) { worse = true; break; }
			}
		}
		if (worse) continue;
		const size_t mis = tot - same;
		const double est = lagEstimate(mis, tot, lagCost);
		if (est < bestEst) { bestEst = est; bestLag = lag; }
	}
	return bestLag;
}
static size_t findBestTickLag(const std::vector<uint8_t>& syms, uint32_t K, size_t maxLag) {
	return findBestLag(syms, K, maxLag, 8);
}
static bool collectTickRows(const Note* notes, size_t n, std::vector<int64_t>& rowTick,
							std::vector<uint64_t>& rowCnt) {
	rowTick.clear();
	rowCnt.clear();
	rowTick.reserve(n);
	rowCnt.reserve(n);
	for (size_t i = 0; i < n;) {
		size_t j = i + 1;
		while (j < n && bitsOf(notes[j].pos) == bitsOf(notes[i].pos)) ++j;
		int64_t t = 0;
		if (!tickOfPos(notes[i].pos, t)) return false;
		if (!rowTick.empty() && t <= rowTick.back()) return false;
		rowTick.push_back(t);
		rowCnt.push_back((uint64_t)(j - i));
		i = j;
	}
	return true;
}
struct TickCountPlan {
	uint8_t mode = 3;
	std::vector<uint64_t> pal;
	std::vector<uint32_t> ids;
	std::vector<std::pair<uint64_t, uint32_t>> runs;
};
static bool buildTickCountPlan(const std::vector<uint64_t>& rowCnt, TickCountPlan& cp) {
	cp = TickCountPlan();
	const size_t r = rowCnt.size();
	// Gather the sorted distinct counts without copying and sorting the
	// whole row array. Most shards have one or very few distinct counts.
	uint64_t pal[64];
	size_t palK = 0;
	bool overflow = false;
	bool all32 = true;
	uint64_t lastC = 0;
	bool haveLast = false;
	for (size_t i = 0; i < r; ++i) {
		const uint64_t c = rowCnt[i];
		if (c > 0xFFFFFFFFull) all32 = false;
		if (overflow) continue;
		if (haveLast && c == lastC) continue;
		size_t lo = 0, hi = palK;
		while (lo < hi) {
			const size_t mid = lo + (hi - lo) / 2;
			if (pal[mid] < c) lo = mid + 1;
			else hi = mid;
		}
		if (lo == palK || pal[lo] != c) {
			if (palK >= 64) { overflow = true; continue; }
			for (size_t j = palK; j > lo; --j) pal[j] = pal[j - 1];
			pal[lo] = c;
			++palK;
		}
		lastC = c;
		haveLast = true;
	}
	if (!overflow && palK == 1) { cp.mode = 3; return true; }
	if (overflow) { cp.mode = all32 ? 1u : 4u; return true; }
	cp.pal.assign(pal, pal + palK);
	cp.ids.resize(r);
	for (size_t i = 0; i < r; ++i)
		cp.ids[i] = (uint32_t)(std::lower_bound(cp.pal.begin(), cp.pal.end(), rowCnt[i]) - cp.pal.begin());
	for (size_t i = 0; i < r;) {
		size_t j = i + 1;
		while (j < r && cp.ids[j] == cp.ids[i]) ++j;
		cp.runs.emplace_back((uint64_t)(j - i), cp.ids[i]);
		i = j;
	}
	uint64_t rleExtra = varBytes((uint64_t)cp.runs.size());
	for (const auto& run : cp.runs) rleExtra += varBytes(run.first) + varBytes(run.second);
	std::vector<uint8_t> tmp;
	ArithCoder tac;
	tac.encInit(tmp);
	Tree16 ct;
	ct.init((uint32_t)cp.pal.size(), (uint32_t)cp.pal.size());
	uint32_t prev = 0;
	for (uint32_t id : cp.ids) { ct.put(tac, prev, id); prev = id; }
	tac.encFlush();
	const uint64_t arithExtra = tmp.size() > 5u ? (uint64_t)tmp.size() - 5u : 0u;
	cp.mode = (rleExtra <= arithExtra) ? 2u : 0u;
	return true;
}
static bool buildTickGapPlan(const std::vector<int64_t>& rowTick, std::vector<uint64_t>& gapPal,
							 std::vector<uint8_t>& gapSyms) {
	gapPal.clear();
	gapSyms.clear();
	const size_t r = rowTick.size();
	if (r <= 1) return true;
	uint64_t palArr[64];
	size_t palK = 0;
	uint64_t lastG = UINT64_MAX;
	size_t lastIdx = 0;
	for (size_t k = 1; k < r; ++k) {
		const uint64_t g = (uint64_t)rowTick[k] - (uint64_t)rowTick[k - 1];
		if (g == 0 || g > (uint64_t)INT64_MAX) return false;
		size_t idx = 0;
		if (g == lastG) idx = lastIdx;
		else {
			while (idx < palK && palArr[idx] != g) ++idx;
			if (idx == palK) {
				if (palK >= 64) return false;
				palArr[palK++] = g;
			}
			lastG = g;
			lastIdx = idx;
		}
	}
	gapPal.assign(palArr, palArr + palK);
	std::sort(gapPal.begin(), gapPal.end());
	if (gapPal.empty() || gapPal.size() > 64) return false;
	gapSyms.resize(r - 1);
	lastG = UINT64_MAX;
	lastIdx = 0;
	for (size_t k = 1; k < r; ++k) {
		const uint64_t g = (uint64_t)rowTick[k] - (uint64_t)rowTick[k - 1];
		if (g != lastG) {
			lastIdx = (size_t)(std::lower_bound(gapPal.begin(), gapPal.end(), g) - gapPal.begin());
			if (lastIdx >= gapPal.size() || gapPal[lastIdx] != g) return false;
			lastG = g;
		}
		gapSyms[k - 1] = (uint8_t)lastIdx;
	}
	return true;
}
static bool encodePosTick(const Note* notes, size_t n, std::vector<uint8_t>& out) {
	out.clear();
	if (n == 0) return false;
	std::vector<int64_t> rowTick;
	std::vector<uint64_t> rowCnt;
	if (!collectTickRows(notes, n, rowTick, rowCnt)) return false;
	const size_t r = rowTick.size();
	if (r == 0 || r > n) return false;
	TickCountPlan countPlan;
	if (!buildTickCountPlan(rowCnt, countPlan)) return false;
	const uint8_t countMode = countPlan.mode;
	const std::vector<uint64_t>& cntPal = countPlan.pal;
	const std::vector<uint32_t>& cntIds = countPlan.ids;
	const std::vector<std::pair<uint64_t, uint32_t>>& cntRuns = countPlan.runs;
	std::vector<uint64_t> gapPal;
	std::vector<uint8_t> gapSyms;
	if (!buildTickGapPlan(rowTick, gapPal, gapSyms)) return false;
	const size_t gapLen = gapSyms.size();
	size_t bestLag = 0;
	if (gapLen >= 8 && gapPal.size() >= 2)
		bestLag = findBestTickLag(gapSyms, (uint32_t)gapPal.size(), 1024);
	auto build = [&](size_t useLag) -> std::vector<uint8_t> {
		std::vector<uint8_t> v;
		putSVar(v, rowTick[0]);
		putVar(v, (uint64_t)r);
		v.push_back(countMode);
		if (countMode == 3) {
			putVar(v, rowCnt[0]);
		} else if (countMode == 0 || countMode == 2) {
			putVar(v, cntPal.size());
			for (uint64_t c : cntPal) putVar(v, c);
			if (countMode == 2) {
				putVar(v, cntRuns.size());
				for (const auto& run : cntRuns) { putVar(v, run.first); putVar(v, run.second); }
			}
		}
		putVar(v, gapPal.size());
		for (size_t i = 0; i < gapPal.size(); ++i) {
			if (i == 0) putVar(v, gapPal[i]);
			else putVar(v, gapPal[i] - gapPal[i - 1]);
		}
		putVar(v, (uint64_t)useLag);
		const bool countArith = (countMode == 0 || countMode == 1 || countMode == 4);
		const bool gapArith = (gapLen > 0 && gapPal.size() > 1);
		if (countArith || gapArith) {
			std::vector<uint8_t> stream;
			ArithCoder ac;
			ac.encInit(stream);
			if (countMode == 0) {
				Tree16 ct;
				ct.init((uint32_t)cntPal.size(), (uint32_t)cntPal.size());
				uint32_t prev = 0;
				for (uint32_t id : cntIds) { ct.put(ac, prev, id); prev = id; }
			} else if (countMode == 1) {
				for (uint64_t c : rowCnt) arithRawPut(ac, c, 32);
			} else if (countMode == 4) {
				for (uint64_t c : rowCnt) arithRawPut(ac, c, 63);
			}
			if (gapArith) {
				const uint32_t K = (uint32_t)gapPal.size();
				if (useLag == 0) {
					Tree16 gt;
					gt.init(K, K);
					uint32_t prevSym = 0;
					for (uint32_t sym : gapSyms) { gt.put(ac, prevSym, sym); prevSym = sym; }
				} else {
					Tree16 initTree;
					initTree.init(K, K);
					uint32_t prevSym = 0;
					for (size_t i = 0; i < useLag; ++i) {
						initTree.put(ac, prevSym, gapSyms[i]);
						prevSym = gapSyms[i];
					}
					Tree16 deltaTree;
					deltaTree.init(K, 2 * K - 1);
					std::vector<uint16_t> flagP((size_t)K * 4u, 32768u);
					uint32_t fctx = 0;
					for (size_t i = useLag; i < gapLen; ++i) {
						const uint32_t pred = gapSyms[i - useLag];
						const bool mis = gapSyms[i] != pred;
						uint16_t& fp = flagP[(size_t)pred * 4u + fctx];
						ac.bit16(fp, mis ? 1u : 0u);
						fctx = ((fctx << 1) | (mis ? 1u : 0u)) & 3u;
						if (mis) {
							const int32_t d = (int32_t)gapSyms[i] - (int32_t)pred;
							const uint32_t ds = d > 0 ? (uint32_t)(2 * d - 1) : (uint32_t)(-2 * d);
							deltaTree.put(ac, pred, ds);
						}
					}
				}
			}
			ac.encFlush();
			v.insert(v.end(), stream.begin(), stream.end());
		}
		return v;
	};
	out = build(bestLag);
	if (bestLag != 0) {
		std::vector<uint8_t> ord = build(0);
		if (ord.size() < out.size()) out.swap(ord);
	}
	return true;
}

// BWT tick mode (countMode byte = 0x80 | countMode):
//   svarint firstTickOffset | varint rowCount | countMode byte + count header
//   | varint gapPaletteCount + delta-coded gap ticks
//   | [varint BWT primary if gap stream exists] | optional range-coded stream
// The gap sequence (plus sentinel) is BWT+MTF transformed; MTF zero runs use
// adaptive gamma-coded lengths and nonzero ranks use a 16-bit tree. Counts
// share the arithmetic stream. firstTickOffset is relative to basePos.
static bool encodePosTickBwt(const Note* notes, size_t n, double basePos, size_t minRows, std::vector<uint8_t>& out) {
	out.clear();
	if (n == 0) return false;
	int64_t baseTick = 0;
	if (!tickOfPos(basePos, baseTick)) return false;
	std::vector<int64_t> rowTick;
	std::vector<uint64_t> rowCnt;
	if (!collectTickRows(notes, n, rowTick, rowCnt)) return false;
	const size_t r = rowTick.size();
	if (r == 0 || r > n || r < minRows) return false;
	int64_t firstDelta = 0;
	if ((baseTick > 0 && rowTick[0] < INT64_MIN + baseTick)
			|| (baseTick < 0 && rowTick[0] > INT64_MAX + baseTick)) return false;
	firstDelta = rowTick[0] - baseTick;

	TickCountPlan countPlan;
	if (!buildTickCountPlan(rowCnt, countPlan)) return false;
	const uint8_t countMode = countPlan.mode;
	const std::vector<uint64_t>& cntPal = countPlan.pal;
	const std::vector<uint32_t>& cntIds = countPlan.ids;
	const std::vector<std::pair<uint64_t, uint32_t>>& cntRuns = countPlan.runs;
	std::vector<uint64_t> gapPal;
	std::vector<uint8_t> gapSyms;
	if (!buildTickGapPlan(rowTick, gapPal, gapSyms)) return false;
	const size_t K = gapPal.size();
	const size_t gapLen = gapSyms.size();
	const bool gapBwt = gapLen > 0 && K > 1;
	std::vector<uint8_t> ranks;
	uint64_t primary = 0;
	if (gapBwt && !bwtBuildGapRanks(gapSyms, (uint32_t)K, primary, ranks)) return false;

	putSVar(out, firstDelta);
	putVar(out, (uint64_t)r);
	out.push_back((uint8_t)(0x80u | countMode));
	if (countMode == 3) {
		putVar(out, rowCnt[0]);
	} else if (countMode == 0 || countMode == 2) {
		putVar(out, cntPal.size());
		for (uint64_t c : cntPal) putVar(out, c);
		if (countMode == 2) {
			putVar(out, cntRuns.size());
			for (const auto& run : cntRuns) { putVar(out, run.first); putVar(out, run.second); }
		}
	}
	putVar(out, gapPal.size());
	for (size_t i = 0; i < gapPal.size(); ++i) {
		if (i == 0) putVar(out, gapPal[i]);
		else putVar(out, gapPal[i] - gapPal[i - 1]);
	}
	if (gapBwt) putVar(out, primary);
	const bool countArith = (countMode == 0 || countMode == 1 || countMode == 4);
	if (countArith || gapBwt) {
		std::vector<uint8_t> stream;
		ArithCoder ac;
		ac.encInit(stream);
		if (countMode == 0) {
			Tree16 ct;
			ct.init((uint32_t)cntPal.size(), (uint32_t)cntPal.size());
			uint32_t prev = 0;
			for (uint32_t id : cntIds) { ct.put(ac, prev, id); prev = id; }
		} else if (countMode == 1) {
			for (uint64_t c : rowCnt) arithRawPut(ac, c, 32);
		} else if (countMode == 4) {
			for (uint64_t c : rowCnt) arithRawPut(ac, c, 63);
		}
		if (gapBwt) bwtWriteGapRanks(ac, ranks, (uint32_t)K);
		ac.encFlush();
		out.insert(out.end(), stream.begin(), stream.end());
	}
	return true;
}

template <class Target>
static bool decodePosTickBwtIntoTarget(const uint8_t* p, const uint8_t* end, int64_t firstDelta,
								 size_t r, size_t n, uint8_t countMode, double basePos, Target& out) {
	if (countMode > 4) return false;
	int64_t baseTick = 0;
	if (!tickOfPos(basePos, baseTick)) return false;
	if ((firstDelta > 0 && baseTick > INT64_MAX - firstDelta)
			|| (firstDelta < 0 && baseTick < INT64_MIN - firstDelta)) return false;
	const int64_t firstTick = baseTick + firstDelta;
	std::vector<uint64_t> cntPal;
	std::vector<uint64_t> counts(r, 0);
	if (countMode == 3) {
		uint64_t c = 0;
		if (!getVar(p, end, c) || c == 0 || c > (uint64_t)n) return false;
		for (size_t k = 0; k < r; ++k) counts[k] = c;
	} else if (countMode == 0 || countMode == 2) {
		uint64_t pc = 0;
		if (!getVar(p, end, pc) || pc == 0 || pc > 64) return false;
		cntPal.resize((size_t)pc);
		for (size_t i = 0; i < (size_t)pc; ++i) {
			uint64_t c = 0;
			if (!getVar(p, end, c) || c == 0 || c > (uint64_t)n) return false;
			if (i && c <= cntPal[i - 1]) return false;
			cntPal[i] = c;
		}
		if (countMode == 2) {
			uint64_t runs = 0;
			if (!getVar(p, end, runs) || runs == 0 || runs > (uint64_t)r) return false;
			size_t at = 0;
			for (uint64_t ri = 0; ri < runs; ++ri) {
				uint64_t len = 0, id = 0;
				if (!getVar(p, end, len) || !getVar(p, end, id)) return false;
				if (len == 0 || id >= cntPal.size() || len > (uint64_t)(r - at)) return false;
				for (uint64_t t = 0; t < len; ++t) counts[at++] = cntPal[(size_t)id];
			}
			if (at != r) return false;
		}
	}
	uint64_t kv = 0;
	if (!getVar(p, end, kv) || kv > 64) return false;
	const size_t K = (size_t)kv;
	if (r == 1) { if (K != 0) return false; }
	else if (K == 0) return false;
	std::vector<uint64_t> gapPal(K);
	uint64_t prevGap = 0;
	for (size_t i = 0; i < K; ++i) {
		uint64_t dv = 0;
		if (!getVar(p, end, dv)) return false;
		uint64_t val = 0;
		if (i == 0) val = dv;
		else {
			if (dv == 0 || prevGap > (uint64_t)INT64_MAX - dv) return false;
			val = prevGap + dv;
		}
		if (val == 0 || val > (uint64_t)INT64_MAX) return false;
		gapPal[i] = val;
		prevGap = val;
	}
	const size_t gapLen = r > 1 ? r - 1 : 0;
	const bool gapBwt = gapLen > 0 && K > 1;
	uint64_t primaryv = 0;
	if (gapBwt) {
		if (!getVar(p, end, primaryv) || primaryv > (uint64_t)gapLen) return false;
	}
	const bool countArith = (countMode == 0 || countMode == 1 || countMode == 4);
	const bool needArith = countArith || gapBwt;
	std::vector<uint32_t> gapSyms(gapLen, 0);
	if (!needArith) {
		if (p != end) return false;
	} else {
		ArithCoder ac;
		ac.decInit(p, end);
		if (countMode == 0) {
			Tree16 ct;
			ct.init((uint32_t)cntPal.size(), (uint32_t)cntPal.size());
			uint32_t prev = 0;
			for (size_t k = 0; k < r; ++k) {
				uint32_t id = 0;
				if (!ct.get(ac, prev, id) || id >= cntPal.size()) return false;
				counts[k] = cntPal[id];
				prev = id;
			}
		} else if (countMode == 1) {
			for (size_t k = 0; k < r; ++k) {
				const uint64_t c = arithRawGet(ac, 32);
				if (c == 0 || c > (uint64_t)n) return false;
				counts[k] = c;
			}
		} else if (countMode == 4) {
			for (size_t k = 0; k < r; ++k) {
				const uint64_t c = arithRawGet(ac, 63);
				if (c == 0 || c > (uint64_t)n) return false;
				counts[k] = c;
			}
		}
		if (gapBwt) {
			if (!bwtReadGapRanks(ac, gapLen, (uint32_t)K, primaryv, gapSyms)) return false;
		}
		if (ac.bad()) return false;
	}
	uint64_t total = 0;
	for (uint64_t c : counts) {
		if (c == 0) return false;
		total += c;
		if (total > n) return false;
	}
	if (total != n) return false;
	size_t ni = 0;
	int64_t tick = firstTick;
	for (size_t k = 0; k < r; ++k) {
		if (counts[k] > n - ni) return false;
		const double rowPos = posOfTick(tick);
		for (uint64_t t = 0; t < counts[k]; ++t) out.setPos(ni++, rowPos);
		if (k + 1 < r) {
			const uint64_t g = gapLen && !gapSyms.empty() ? gapPal[gapSyms[k]] : gapPal[0];
			if (tick > INT64_MAX - (int64_t)g) return false;
			tick += (int64_t)g;
		}
	}
	return ni == n;
}

template <class Target>
static bool decodePosTickIntoTarget(const uint8_t* data, size_t bytes, size_t n, double basePos, Target& out) {
	if (!data || n == 0 || bytes == 0) return false;
	const uint8_t* p = data;
	const uint8_t* const end = data + bytes;
	int64_t firstTick = 0;
	uint64_t rv = 0;
	if (!getSVar(p, end, firstTick) || !getVar(p, end, rv)) return false;
	if (rv == 0 || rv > (uint64_t)n) return false;
	const size_t r = (size_t)rv;
	if (p >= end) return false;
	const uint8_t modeByte = *p++;
	if (modeByte & 0x80u) {
		const uint8_t bwtCountMode = (uint8_t)(modeByte & 0x7Fu);
		return decodePosTickBwtIntoTarget(p, end, firstTick, r, n, bwtCountMode, basePos, out);
	}
	const uint8_t countMode = modeByte;
	if (countMode > 4) return false;
	std::vector<uint64_t> cntPal;
	std::vector<uint64_t> counts(r, 0);
	if (countMode == 3) {
		uint64_t c = 0;
		if (!getVar(p, end, c) || c == 0 || c > (uint64_t)n) return false;
		for (size_t k = 0; k < r; ++k) counts[k] = c;
	} else if (countMode == 0 || countMode == 2) {
		uint64_t pc = 0;
		if (!getVar(p, end, pc) || pc == 0 || pc > 64) return false;
		cntPal.resize((size_t)pc);
		for (size_t i = 0; i < (size_t)pc; ++i) {
			uint64_t c = 0;
			if (!getVar(p, end, c) || c == 0 || c > (uint64_t)n) return false;
			if (i && c <= cntPal[i - 1]) return false;
			cntPal[i] = c;
		}
		if (countMode == 2) {
			uint64_t runs = 0;
			if (!getVar(p, end, runs) || runs == 0 || runs > (uint64_t)r) return false;
			size_t at = 0;
			for (uint64_t ri = 0; ri < runs; ++ri) {
				uint64_t len = 0, id = 0;
				if (!getVar(p, end, len) || !getVar(p, end, id)) return false;
				if (len == 0 || id >= cntPal.size() || len > (uint64_t)(r - at)) return false;
				for (uint64_t t = 0; t < len; ++t) counts[at++] = cntPal[(size_t)id];
			}
			if (at != r) return false;
		}
	}
	uint64_t kv = 0;
	if (!getVar(p, end, kv) || kv > 64) return false;
	const size_t K = (size_t)kv;
	if (r == 1) { if (K != 0) return false; }
	else if (K == 0) return false;
	std::vector<uint64_t> gapPal(K);
	uint64_t prevGap = 0;
	for (size_t i = 0; i < K; ++i) {
		uint64_t dv = 0;
		if (!getVar(p, end, dv)) return false;
		uint64_t val = 0;
		if (i == 0) val = dv;
		else {
			if (dv == 0 || prevGap > (uint64_t)INT64_MAX - dv) return false;
			val = prevGap + dv;
		}
		if (val == 0 || val > (uint64_t)INT64_MAX) return false;
		gapPal[i] = val;
		prevGap = val;
	}
	uint64_t lagv = 0;
	if (!getVar(p, end, lagv)) return false;
	if (lagv > 1024) return false;
	const size_t lag = (size_t)lagv;
	const size_t gapLen = r > 1 ? r - 1 : 0;
	if (lag > 0 && (gapLen == 0 || K < 2 || lag > gapLen)) return false;
	if (gapLen > 0 && K == 1 && lag != 0) return false;
	const bool needArith = (countMode == 0 || countMode == 1 || countMode == 4) || (gapLen > 0 && K > 1);
	std::vector<uint32_t> gapSyms(gapLen, 0);
	if (!needArith) {
		if (p != end) return false;
	} else {
		ArithCoder ac;
		ac.decInit(p, end);
		if (countMode == 0) {
			Tree16 ct;
			ct.init((uint32_t)cntPal.size(), (uint32_t)cntPal.size());
			uint32_t prev = 0;
			for (size_t k = 0; k < r; ++k) {
				uint32_t id = 0;
				if (!ct.get(ac, prev, id) || id >= cntPal.size()) return false;
				counts[k] = cntPal[id];
				prev = id;
			}
		} else if (countMode == 1) {
			for (size_t k = 0; k < r; ++k) {
				const uint64_t c = arithRawGet(ac, 32);
				if (c == 0 || c > (uint64_t)n) return false;
				counts[k] = c;
			}
		} else if (countMode == 4) {
			for (size_t k = 0; k < r; ++k) {
				const uint64_t c = arithRawGet(ac, 63);
				if (c == 0 || c > (uint64_t)n) return false;
				counts[k] = c;
			}
		}
		if (gapLen > 0 && K > 1) {
			const uint32_t Ku = (uint32_t)K;
			if (lag == 0) {
				Tree16 gt;
				gt.init(Ku, Ku);
				uint32_t prevSym = 0;
				for (size_t i = 0; i < gapLen; ++i) {
					uint32_t sym = 0;
					if (!gt.get(ac, prevSym, sym) || sym >= Ku) return false;
					gapSyms[i] = sym;
					prevSym = sym;
				}
			} else {
				Tree16 initTree;
				initTree.init(Ku, Ku);
				uint32_t prevSym = 0;
				for (size_t i = 0; i < lag; ++i) {
					uint32_t sym = 0;
					if (!initTree.get(ac, prevSym, sym) || sym >= Ku) return false;
					gapSyms[i] = sym;
					prevSym = sym;
				}
				Tree16 deltaTree;
				deltaTree.init(Ku, 2 * Ku - 1);
				std::vector<uint16_t> flagP((size_t)Ku * 4u, 32768u);
				uint32_t fctx = 0;
				const uint32_t dAlpha = 2 * Ku - 1;
				for (size_t i = lag; i < gapLen; ++i) {
					const uint32_t pred = gapSyms[i - lag];
					uint16_t& fp = flagP[(size_t)pred * 4u + fctx];
					const uint32_t mis = ac.decBit16(fp);
					fctx = ((fctx << 1) | (mis ? 1u : 0u)) & 3u;
					uint32_t sym = pred;
					if (mis) {
						uint32_t ds = 0;
						if (!deltaTree.get(ac, pred, ds) || ds == 0 || ds >= dAlpha) return false;
						const int32_t d = (ds & 1u) ? (int32_t)((ds + 1u) / 2u) : -(int32_t)(ds / 2u);
						const int64_t sv = (int64_t)pred + d;
						if (sv < 0 || sv >= (int64_t)Ku) return false;
						sym = (uint32_t)sv;
					}
					gapSyms[i] = sym;
				}
			}
		}
		if (ac.bad()) return false;
	}
	uint64_t total = 0;
	for (uint64_t c : counts) {
		if (c == 0) return false;
		total += c;
		if (total > n) return false;
	}
	if (total != n) return false;
	size_t ni = 0;
	int64_t tick = firstTick;
	for (size_t k = 0; k < r; ++k) {
		if (counts[k] > n - ni) return false;
		const double rowPos = posOfTick(tick);
		for (uint64_t t = 0; t < counts[k]; ++t) out.setPos(ni++, rowPos);
		if (k + 1 < r) {
			const uint64_t g = gapLen && !gapSyms.empty() ? gapPal[gapSyms[k]] : gapPal[0];
			if (tick > INT64_MAX - (int64_t)g) return false;
			tick += (int64_t)g;
		}
	}
	return ni == n;
}

// Position plane, row-coded form (record scale-exp bit 7 = 1):
//   varint q0 | varint G | varint R | varint rowCount
//   countMode byte | row-count palette | gap dictionary
//   adaptive range-coded stream:
//     row-count symbols, gap-symbol stream, row escape mask/doubles
// Notes sharing one exact double position are a row. A 1-second shard is
// coded by its row positions only; the row counts expand back to notes.
static bool encodePos(const Note* notes, size_t n, double basePos, int& E, PosPlan& plan,
							  std::vector<uint8_t>& out, bool& anyEscape) {
	out.clear();
	E = 0;
	plan = PosPlan();
	anyEscape = false;
			if (n >= 256) {
			std::vector<uint8_t> bwt;
			if (encodePosTickBwt(notes, n, basePos, 256, bwt) && bwt.size() <= n * 8u) {
			out = std::move(bwt);
			plan.rowForm = true;
			plan.tickForm = true;
			return true;
		}
	}
	chooseScale(notes, n, basePos, E, anyEscape, plan);
	out.clear();
	if (n == 0) return true;

	std::vector<size_t> rowStart;
	std::vector<uint64_t> rowCnt;
	rowStart.reserve(n);
	rowCnt.reserve(n);
	for (size_t i = 0; i < n;) {
		size_t j = i + 1;
		while (j < n && bitsOf(notes[j].pos) == bitsOf(notes[i].pos)) ++j;
		rowStart.push_back(i);
		rowCnt.push_back((uint64_t)(j - i));
		i = j;
	}
	const size_t r = rowStart.size();
	std::vector<uint64_t> rowQ(r);
	for (size_t k = 0; k < r; ++k) rowQ[k] = plan.q[rowStart[k]];

	anyEscape = false;
	for (size_t k = 0; k < r; ++k)
		if (basePos + posOfK(plan.k[rowStart[k]], E) != notes[rowStart[k]].pos)
			anyEscape = true;

	// Gaps between consecutive row positions, then run-length groups.
	std::vector<uint64_t> gaps;
	gaps.reserve(r > 1 ? r - 1 : 0);
	for (size_t k = 1; k < r; ++k) {
		const uint64_t g = rowQ[k] >= rowQ[k - 1] ? rowQ[k] - rowQ[k - 1] : 0;
		gaps.push_back(g);
	}
	std::unordered_map<uint64_t, uint32_t> gfreq;
	for (uint64_t g : gaps) ++gfreq[g];
	std::vector<std::pair<uint64_t, uint32_t>> gv;
	gv.reserve(gfreq.size());
	for (const auto& kv : gfreq) gv.emplace_back(kv.first, kv.second);
	std::sort(gv.begin(), gv.end(), [](const auto& a, const auto& b) {
		if (a.second != b.second) return a.second > b.second;
		return a.first < b.first;
	});
	const size_t K = std::min<size_t>(gv.size(), 64);
	std::vector<uint64_t> gapPal;
	gapPal.reserve(K);
	std::unordered_map<uint64_t, uint32_t> gapId;
	gapId.reserve(K * 2 + 1);
	for (size_t i = 0; i < K; ++i) {
		gapPal.push_back(gv[i].first);
		gapId.emplace(gv[i].first, (uint32_t)i);
	}

	std::vector<uint64_t> cntPal(rowCnt.begin(), rowCnt.end());
	std::sort(cntPal.begin(), cntPal.end());
	cntPal.erase(std::unique(cntPal.begin(), cntPal.end()), cntPal.end());
	const bool countPal = cntPal.size() <= 64;

	putVar(out, rowQ[0]);
	putVar(out, plan.gridG);
	putVar(out, plan.gridR);
	putVar(out, (uint64_t)r);
	bool all32 = true;
	if (!countPal) for (uint64_t c : cntPal) if (c > 0xFFFFFFFFull) { all32 = false; break; }
	out.push_back(countPal ? 0u : (all32 ? 1u : 2u));
	if (countPal) {
		putVar(out, cntPal.size());
		for (uint64_t c : cntPal) putVar(out, c);
	}
	putVar(out, gapPal.size());
	for (uint64_t g : gapPal) putVar(out, g);

	std::vector<uint8_t> stream;
	ArithCoder ac;
	ac.encInit(stream);
	if (countPal) {
		Order1Tree tree;
		tree.init((uint32_t)cntPal.size());
		uint32_t prev = 0;
		for (size_t k = 0; k < r; ++k) {
			const uint32_t id = (uint32_t)(std::lower_bound(cntPal.begin(), cntPal.end(), rowCnt[k]) - cntPal.begin());
			if (tree.bits) tree.put(ac, prev, id);
			else prev = id;
		}
	} else {
		for (size_t k = 0; k < r; ++k) arithRawPut(ac, rowCnt[k], all32 ? 32 : 63);
	}

	if (r > 1) {
		const uint32_t alphabet = (uint32_t)gapPal.size() + 1u;
		const bool order2 = alphabet <= 16u;
		const uint32_t ctxCount = order2 ? alphabet * alphabet : alphabet;
		ContextTree gapTree;
		gapTree.init(ctxCount, alphabet);
		uint32_t prev1 = 0, prev2 = 0;
		for (uint64_t g : gaps) {
			const auto it = gapId.find(g);
			const uint32_t sym = (it != gapId.end()) ? it->second : (uint32_t)gapPal.size();
			const uint32_t context = order2 ? (prev2 * alphabet + prev1) : prev1;
			gapTree.put(ac, context, sym);
			if (sym == gapPal.size()) arithRawPut(ac, g, 64);
			prev2 = prev1;
			prev1 = sym;
		}
	}

	if (anyEscape) {
		uint16_t escP = 1024;
		for (size_t k = 0; k < r; ++k) {
			const bool esc = basePos + posOfK(plan.k[rowStart[k]], E) != notes[rowStart[k]].pos;
			ac.bit(escP, esc ? 1u : 0u);
			if (esc) arithRawPut(ac, bitsOf(notes[rowStart[k]].pos), 64);
		}
	}
	ac.encFlush();
	out.insert(out.end(), stream.begin(), stream.end());

	std::vector<uint8_t> compact;
	encodePosCompact(notes, n, E, plan, anyEscape, compact);
	plan.rowForm = true;
	plan.tickForm = false;
	if (compact.size() < out.size()) {
		out = std::move(compact);
		plan.rowForm = false;
	}
	std::vector<uint8_t> tick;
	const bool tickOk = encodePosTick(notes, n, tick);
	const size_t rawBytes = n * 8u;
	if (tickOk && tick.size() < out.size() && tick.size() <= rawBytes) {
		out = std::move(tick);
		plan.rowForm = true;
		plan.tickForm = true;
		anyEscape = false;
		return true;
	}
	if (out.size() <= rawBytes) return true;
	plan.rowForm = false;
	plan.tickForm = false;
	BitWriter rw;
	for (size_t i = 0; i < n; ++i) rw.put64(bitsOf(notes[i].pos));
	rw.flush();
	out = std::move(rw.out);
	return false;
}

template <class Target>
static bool decodePosIntoTarget(const uint8_t* data, size_t bytes, size_t n, int E,
						  uint16_t flags, double basePos, Target& out) {
	if (n == 0) return true;
	if ((flags & kFlagPosTick) && ((flags & kFlagPosRaw) || !(flags & kFlagPosRow))) return false;
	if (flags & kFlagPosRaw) {
		if (bytes != n * 8u) return false;
		BitReader r(data, bytes);
		for (size_t i = 0; i < n; ++i) out.setPos(i, doubleOf(r.get64()));
		if (!r.ok || !r.done()) return false;
	} else if (flags & kFlagPosTick) {
		if (!decodePosTickIntoTarget(data, bytes, n, basePos, out)) return false;
	} else if (!(flags & kFlagPosRow)) {
		if (!data || bytes == 0) return false;
		if (!decodePosCompactIntoTarget(data, bytes, n, E, flags, basePos, out)) return false;
	} else {
		if (E < 0 || E > 62 || !data || bytes < 2) return false;
		const uint8_t* p = data;
		const uint8_t* const end = data + bytes;
		uint64_t q0 = 0, G = 0, R = 0, rv = 0;
		if (!getVar(p, end, q0) || !getVar(p, end, G) || !getVar(p, end, R)
			|| !getVar(p, end, rv) || G == 0) return false;
		if (rv == 0 || rv > (uint64_t)n) return false;
		const size_t r = (size_t)rv;
		if (p >= end) return false;
		const uint8_t countMode = *p++;
		if (countMode > 2) return false;
		std::vector<uint64_t> cntPal;
		if (countMode == 0) {
			uint64_t pc = 0;
			if (!getVar(p, end, pc) || pc == 0 || pc > 64) return false;
			cntPal.resize((size_t)pc);
			for (size_t i = 0; i < (size_t)pc; ++i) {
				uint64_t c = 0;
				if (!getVar(p, end, c) || c == 0 || c > (uint64_t)n) return false;
				cntPal[i] = c;
			}
		}
		uint64_t kc = 0;
		if (!getVar(p, end, kc) || kc > 64) return false;
		std::vector<uint64_t> gapPal((size_t)kc);
		for (size_t i = 0; i < (size_t)kc; ++i)
			if (!getVar(p, end, gapPal[i])) return false;

		ArithCoder ac;
		ac.decInit(p, end);
		std::vector<uint64_t> counts(r);
		if (countMode == 0) {
			Order1Tree ct;
			ct.init((uint32_t)cntPal.size());
			uint32_t prev = 0;
			for (size_t k = 0; k < r; ++k) {
				uint32_t id = 0;
				if (ct.bits && !ct.get(ac, prev, id)) return false;
				if (id >= cntPal.size()) return false;
				counts[k] = cntPal[id];
			}
		} else {
			const int countBits = countMode == 1 ? 32 : (countMode == 2 ? 63 : 0);
			if (countBits == 0) return false;
			for (size_t k = 0; k < r; ++k) {
				const uint64_t c = arithRawGet(ac, countBits);
				if (c == 0 || c > (uint64_t)n) return false;
				counts[k] = c;
			}
		}
		uint64_t totalRows = 0;
		for (uint64_t c : counts) {
			if (c == 0) return false;
			totalRows += c;
			if (totalRows > n) return false;
		}
		if (totalRows != n) return false;

		std::vector<uint64_t> rowQ(r);
		rowQ[0] = q0;
		if (r > 1) {
			if (gapPal.empty()) return false;
			const uint32_t alphabet = (uint32_t)gapPal.size() + 1u;
			const bool order2 = alphabet <= 16u;
			const uint32_t ctxCount = order2 ? alphabet * alphabet : alphabet;
			ContextTree gapTree;
			gapTree.init(ctxCount, alphabet);
			uint32_t prev1 = 0, prev2 = 0;
			uint64_t q = q0;
			for (size_t i = 1; i < r; ++i) {
				const uint32_t context = order2 ? (prev2 * alphabet + prev1) : prev1;
				uint32_t sym = 0;
				if (!gapTree.get(ac, context, sym)) return false;
				if (sym > gapPal.size()) return false;
				const uint64_t g = (sym < gapPal.size()) ? gapPal[sym] : arithRawGet(ac, 64);
				if (q > UINT64_MAX - g) return false;
				q += g;
				rowQ[i] = q;
				prev2 = prev1;
				prev1 = sym;
			}
		}
		if (ac.bad()) return false;
		std::vector<double> rowPos(r);
		for (size_t k = 0; k < r; ++k) {
			if (rowQ[k] > (UINT64_MAX - R) / G) return false;
			const uint64_t uk = rowQ[k] * G + R;
			if (uk > (uint64_t)INT64_MAX) return false;
			rowPos[k] = basePos + posOfK((int64_t)uk, E);
		}
		if (flags & kFlagPosEscapes) {
			uint16_t escP = 1024;
			for (size_t k = 0; k < r; ++k) {
				if (ac.decBit(escP)) rowPos[k] = doubleOf(arithRawGet(ac, 64));
			}
		}
		if (ac.bad()) return false;
		size_t ni = 0;
		for (size_t k = 0; k < r; ++k) {
			if (counts[k] > (uint64_t)(n - ni)) return false;
			for (uint64_t t = 0; t < counts[k]; ++t) out.setPos(ni++, rowPos[k]);
		}
		if (ni != n) return false;
	}
	if (!(flags & kFlagPosTick)) {
		for (size_t i = 0; i < n; ++i)
			if (!std::isfinite(out.getPos(i))) return false;
		for (size_t i = 1; i < n; ++i)
			if (out.getPos(i) < out.getPos(i - 1)) return false;
	}
	return true;
}

static inline bool decodePosInto(const uint8_t* data, size_t bytes, size_t n, int E,
						  uint16_t flags, double basePos, Note* out) {
	if (!out) return false;
	FlatNoteTarget target{ out };
	return decodePosIntoTarget(data, bytes, n, E, flags, basePos, target);
}

// ============================================================
// Duration codec
// 0x60 -> run-length mode: exact-bit palette (<=63) plus (run length, id) runs
// 0x40 -> global-duration dictionary stream (when a file-wide table exists)
// 0x80|E -> dyadic grid plane for musical durations
// else -> per-shard dictionary bitstream (same-as-previous / known / raw)
// A raw duration plane is selected when the packed form is not smaller.
// ============================================================
static void buildDurDict(const std::unordered_map<uint64_t, uint32_t>& freq,
						 std::vector<uint64_t>& dict) {
	std::vector<std::pair<uint32_t, uint64_t>> v;
	v.reserve(freq.size());
	for (const auto& kv : freq) {
		if (!(doubleOf(kv.first) > 0.0)) continue;
		v.emplace_back(kv.second, kv.first);
	}
	auto less = [](const auto& a, const auto& b) {
		if (a.first != b.first) return a.first > b.first;
		return a.second < b.second;
	};
	const size_t keep = std::min<size_t>(v.size(), 63u);
	if (keep < v.size()) std::partial_sort(v.begin(), v.begin() + (ptrdiff_t)keep, v.end(), less);
	else std::sort(v.begin(), v.end(), less);
	dict.clear();
	dict.reserve(keep);
	for (size_t i = 0; i < keep; ++i) dict.push_back(v[i].second);
}

static inline bool decodePlaneInto(const uint8_t* data, size_t bytes, size_t n, char* base,
							size_t offset, size_t stride, int shift, uint32_t mask,
							int expectedFb);
template <int Field, class Target>
static bool decodePlaneIntoTarget(const uint8_t* data, size_t bytes, size_t n,
								 Target& out, int expectedFb);
static void encodePlane(const uint32_t* v, size_t n, int field, std::vector<uint8_t>& out);

// Compact dyadic duration plane: marker 0x80|E, varint G, then a 32-bit
// plane of q = dur / (G * 2^-E). Eligible only when every duration maps
// back exactly to a 32-bit integer grid; otherwise the dictionary path
// below is used. Common musical durations (0.125, 0.25, 0.375, 0.5...) fit.
static bool tryEncodeDurDyadic(const Note* notes, size_t n, std::vector<uint8_t>& out) {
	// Derive the smallest common dyadic scale in one pass. The old loop
	// retried every scale from 0 upward and re-scanned all notes each time.
	int needE = 0;
	for (size_t i = 0; i < n; ++i) {
		const double d = notes[i].dur;
		if (d == 0.0) continue;
		int e = 0;
		const double frac = std::frexp(d, &e);
		uint64_t mant = (uint64_t)std::llround(std::ldexp(frac, 53));
		if (mant == 0) return false;
		int tz = 0;
		while ((mant & 1u) == 0) { mant >>= 1; ++tz; }
		const int shift = e - 53 + tz;
		const int req = shift < 0 ? -shift : 0;
		if (req > needE) needE = req;
		if (needE > 62) return false;
	}
	int bestE = -1;
	uint32_t G = 0;
	for (int E = needE; E <= 62; ++E) {
		const double scale = std::ldexp(1.0, E);
		bool ok = true;
		uint32_t g = 0;
		for (size_t i = 0; i < n; ++i) {
			const double d = notes[i].dur;
			if (d == 0.0) continue;
			const double scaled = d * scale;
			if (!(scaled > 0.0) || scaled > 4294967295.0 || !std::isfinite(scaled)) { ok = false; break; }
			const int64_t k = std::llround(scaled);
			if (k <= 0 || k > (int64_t)UINT32_MAX || posOfK(k, E) != d) { ok = false; break; }
			uint32_t x = (uint32_t)k;
			while (x) { const uint32_t t = g % x; g = x; x = t; }
		}
		if (ok) { bestE = E; G = g; break; }
	}
	if (bestE < 0 || G == 0) return false;
	const double scale = std::ldexp(1.0, bestE);
	std::vector<uint32_t> q(n);
	for (size_t i = 0; i < n; ++i) {
		const double d = notes[i].dur;
		q[i] = d == 0.0 ? 0u : (uint32_t)std::llround(d * scale) / G;
	}
	std::vector<uint8_t> plane;
	encodePlane(q.data(), n, 0, plane);
	out.clear();
	out.push_back((uint8_t)(0x80u | (uint32_t)bestE));
	putVar(out, G);
	out.insert(out.end(), plane.begin(), plane.end());
	return true;
}

static bool tryEncodeDurRle(const Note* notes, size_t n,
							const std::unordered_map<uint64_t, uint32_t>& freq,
							std::vector<uint8_t>& out) {
	if (n == 0 || freq.size() > 63) return false;
	std::vector<std::pair<uint32_t, uint64_t>> vals;
	vals.reserve(freq.size());
	for (const auto& kv : freq) vals.emplace_back(kv.second, kv.first);
	std::sort(vals.begin(), vals.end(), [](const auto& a, const auto& b) {
		if (a.first != b.first) return a.first > b.first;
		return a.second < b.second;
	});
	std::vector<uint64_t> dict;
	dict.reserve(vals.size());
	for (const auto& kv : vals) dict.push_back(kv.second);
	std::vector<std::pair<uint64_t, uint8_t>> lookup;
	lookup.reserve(dict.size());
	for (size_t i = 0; i < dict.size(); ++i) lookup.emplace_back(dict[i], (uint8_t)i);
	std::sort(lookup.begin(), lookup.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
	std::vector<uint8_t> ids(n);
	uint64_t lastBits = 0;
	uint8_t lastId = 0;
	bool haveLast = false;
	for (size_t i = 0; i < n; ++i) {
		const uint64_t b = bitsOf(notes[i].dur);
		if (!haveLast || b != lastBits) {
			auto it = std::lower_bound(lookup.begin(), lookup.end(), b,
				[](const std::pair<uint64_t, uint8_t>& e, uint64_t v) { return e.first < v; });
			if (it == lookup.end() || it->first != b) return false;
			lastBits = b;
			lastId = it->second;
			haveLast = true;
		}
		ids[i] = lastId;
	}
	out.clear();
	out.push_back(0x60u);
	out.push_back((uint8_t)dict.size());
	for (uint64_t b : dict)
		for (int k = 0; k < 8; ++k) out.push_back((uint8_t)(b >> (8 * k)));
	size_t runs = 1;
	for (size_t i = 1; i < n; ++i) if (ids[i] != ids[i - 1]) ++runs;
	putVar(out, (uint64_t)runs);
	for (size_t i = 0; i < n; ) {
		size_t j = i + 1;
		while (j < n && ids[j] == ids[i]) ++j;
		putVar(out, (uint64_t)(j - i));
		out.push_back(ids[i]);
		i = j;
	}
	return true;
}

static void encodeDur(const Note* notes, size_t n, std::vector<uint8_t>& out, bool& raw, uint64_t& constBits,
		const uint64_t* globalDur, size_t globalDurCount) {
	constBits = n ? bitsOf(notes[0].dur) : 0;
	bool allSame = true;
	for (size_t i = 1; i < n; ++i)
		if (bitsOf(notes[i].dur) != constBits) { allSame = false; break; }
	if (allSame && n) { out.clear(); raw = false; return; }

	std::unordered_map<uint64_t, uint32_t> freq;
	freq.reserve(64);
	for (size_t i = 0; i < n; ++i) ++freq[bitsOf(notes[i].dur)];
	std::vector<uint8_t> dyadic;
	const bool haveDyadic = tryEncodeDurDyadic(notes, n, dyadic);
	std::vector<uint8_t> rle;
	const bool haveRle = tryEncodeDurRle(notes, n, freq, rle);
	std::vector<uint8_t> globalStream;
	bool haveGlobal = false;
	if (globalDur && globalDurCount > 0 && globalDurCount <= kMaxNoteCount) {
		const uint64_t gcount = (uint64_t)globalDurCount;
		int gidBits = 0;
		while (gidBits < 63 && ((uint64_t)1u << gidBits) < gcount) ++gidBits;
		BitWriter gw;
		gw.put(0x40u, 8);
		uint64_t prev = bitsOf(0.0);
		for (size_t i = 0; i < n; ++i) {
			const uint64_t b = bitsOf(notes[i].dur);
			if (b == prev) { gw.put(1, 1); continue; }
			gw.put(0, 1);
			if (notes[i].dur <= 0.0) {
				gw.put(1, 1);
			} else {
				gw.put(0, 1);
				const uint64_t* it = std::lower_bound(globalDur, globalDur + globalDurCount, b);
				if (it != globalDur + globalDurCount && *it == b) {
					gw.put(1, 1);
					gw.putWide((uint64_t)(it - globalDur), gidBits);
				} else {
					gw.put(0, 1);
					gw.put64(b);
				}
			}
			prev = b;
		}
		gw.flush();
		globalStream = std::move(gw.out);
		haveGlobal = true;
	}
	std::vector<uint64_t> dict;
	buildDurDict(freq, dict);
	std::vector<std::pair<uint64_t, uint8_t>> lookup;
	lookup.reserve(dict.size());
	for (size_t i = 0; i < dict.size(); ++i) lookup.emplace_back(dict[i], (uint8_t)i);
	std::sort(lookup.begin(), lookup.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
	BitWriter w;
	w.put((uint32_t)dict.size(), 8);
	for (uint64_t d : dict) w.put64(d);
	const int idBits = ceilLog2((uint32_t)dict.size());
	uint64_t prev = bitsOf(0.0);
	for (size_t i = 0; i < n; ++i) {
		const uint64_t b = bitsOf(notes[i].dur);
		if (b == prev) {
			w.put(1, 1);
			continue;
		}
		w.put(0, 1);
		if (notes[i].dur <= 0.0) {
			w.put(1, 1);
		} else {
			w.put(0, 1);
			auto it = std::lower_bound(lookup.begin(), lookup.end(), b,
				[](const std::pair<uint64_t, uint8_t>& e, uint64_t v) { return e.first < v; });
			if (it != lookup.end() && it->first == b) {
				w.put(1, 1);
				w.put((uint32_t)it->second, idBits);
			} else {
				w.put(0, 1);
				w.put64(b);
			}
		}
		prev = b;
	}
	w.flush();

	std::vector<uint8_t> best;
	if (haveDyadic) best = std::move(dyadic);
	if (haveRle && (best.empty() || rle.size() < best.size())) best = std::move(rle);
	if (best.empty() || w.out.size() < best.size()) best = std::move(w.out);
	if (haveGlobal && (best.empty() || globalStream.size() < best.size())) best = std::move(globalStream);
	if (!best.empty() && best.size() < n * 8) {
		out = std::move(best);
		raw = false;
		return;
	}
	BitWriter r;
	for (size_t i = 0; i < n; ++i) r.put64(bitsOf(notes[i].dur));
	r.flush();
	out = std::move(r.out);
	raw = true;
}

template <class Target>
static bool decodeDurIntoTarget(const uint8_t* data, size_t bytes, size_t n, uint64_t constBits,
						  bool isConst, bool raw, const uint64_t* globalDur, size_t globalDurCount,
						  Target& out) {
	if (isConst) {
		const double d = doubleOf(constBits);
		if (!std::isfinite(d) || d < 0.0) return false;
		out.fillConstDur(n, d);
		return true;
	}
	if (!raw && data && bytes > 0 && data[0] == 0x40u) {
		if (!globalDur || globalDurCount == 0 || globalDurCount > kMaxNoteCount) return false;
		BitReader r(data, bytes);
		if (r.get(8) != 0x40u) return false;
		const uint64_t gcount = (uint64_t)globalDurCount;
		int idBits = 0;
		while (idBits < 63 && ((uint64_t)1u << idBits) < gcount) ++idBits;
		uint64_t prev = bitsOf(0.0);
		for (size_t i = 0; i < n; ++i) {
			uint64_t b;
			if (r.get(1)) b = prev;
			else if (r.get(1)) b = bitsOf(0.0);
			else if (r.get(1)) {
				const uint64_t id = r.getWide(idBits);
				if (!r.ok || id >= gcount) return false;
				b = globalDur[(size_t)id];
			} else b = r.get64();
			const double d = doubleOf(b);
			if (!std::isfinite(d) || d < 0.0) return false;
			out.setDur(i, d);
			prev = b;
		}
		return r.ok && r.done();
	}
	if (!raw && data && bytes > 0 && data[0] == 0x60u) {
		if (bytes < 2) return false;
		const uint8_t dc = data[1];
		if (dc == 0 || dc > 63) return false;
		const uint8_t* p = data + 2;
		const uint8_t* const end = data + bytes;
		if ((size_t)(end - p) < (size_t)dc * 8u) return false;
		uint64_t dict[63];
		for (uint32_t i = 0; i < dc; ++i) {
			uint64_t b = 0;
			for (int k = 0; k < 8; ++k) b |= (uint64_t)(*p++) << (8 * k);
			dict[i] = b;
		}
		uint64_t runCount = 0;
		if (!getVar(p, end, runCount) || runCount == 0 || runCount > n) return false;
		size_t at = 0;
		for (uint64_t ri = 0; ri < runCount; ++ri) {
			uint64_t len = 0;
			if (!getVar(p, end, len) || len == 0 || len > (uint64_t)(n - at) || p >= end) return false;
			const uint8_t id = *p++;
			if (id >= dc) return false;
			const double d = doubleOf(dict[id]);
			if (!std::isfinite(d) || d < 0.0) return false;
			for (uint64_t k = 0; k < len; ++k) out.setDur(at + (size_t)k, d);
			at += (size_t)len;
		}
		return at == n && p == end;
	}
	if (!raw && data && bytes > 0 && (data[0] & 0x80u)) {
		const int E = (int)(data[0] & 0x7Fu);
		if (E > 62) return false;
		const uint8_t* p = data + 1;
		const uint8_t* const end = data + bytes;
		uint64_t G64 = 0;
		if (!getVar(p, end, G64) || G64 == 0 || G64 > 0xFFFFFFFFull) return false;
		const uint32_t G = (uint32_t)G64;
		const size_t planeBytes = (size_t)(end - p);
		if (planeBytes == 0) return false;
		struct DyadicDurTarget {
			Target* out = nullptr;
			uint32_t G = 0;
			int E = 0;
			bool ok = true;
			void setIdx(size_t i, uint32_t v) {
				if (!ok) return;
				if ((uint64_t)v > (uint64_t)INT64_MAX / G) { ok = false; return; }
				const uint64_t k = (uint64_t)v * G;
				const double d = posOfK((int64_t)k, E);
				if (!std::isfinite(d) || d < 0.0) { ok = false; return; }
				out->setDur(i, d);
			}
		};
		DyadicDurTarget dyadic{ &out, G, E, true };
		if (!decodePlaneIntoTarget<0>(p, planeBytes, n, dyadic, 4) || !dyadic.ok) return false;
		return true;
	}
	BitReader r(data, bytes);
	if (raw) {
		for (size_t i = 0; i < n; ++i) {
			const double d = doubleOf(r.get64());
			if (!std::isfinite(d) || d < 0.0) return false;
			out.setDur(i, d);
		}
	} else {
		const uint32_t dictCount = r.get(8);
		if (dictCount > 63) return false;
		uint64_t dict[63];
		for (uint32_t i = 0; i < dictCount; ++i) dict[i] = r.get64();
		const int idBits = ceilLog2(dictCount);
		uint64_t prev = bitsOf(0.0);
		for (size_t i = 0; i < n; ++i) {
			uint64_t b;
			if (r.get(1)) b = prev;
			else if (r.get(1)) b = bitsOf(0.0);
			else if (r.get(1)) {
				const uint32_t id = r.get(idBits);
				if (id >= dictCount) return false;
				b = dict[id];
			} else b = r.get64();
			const double d = doubleOf(b);
			if (!std::isfinite(d) || d < 0.0) return false;
			out.setDur(i, d);
			prev = b;
		}
	}
	return r.ok && r.done();
}

static inline bool decodeDurInto(const uint8_t* data, size_t bytes, size_t n, uint64_t constBits,
						  bool isConst, bool raw, const uint64_t* globalDur, size_t globalDurCount,
						  Note* out) {
	if (!out) return false;
	FlatNoteTarget target{ out };
	return decodeDurIntoTarget(data, bytes, n, constBits, isConst, raw, globalDur, globalDurCount, target);
}

// ============================================================
// Planar index / lane / type codec
// mode 0: palette + fixed-width id bitstream
// mode 1: fixed-width raw value bitstream
// mode 2: verbatim bytes (1 lane, 3 type, 4 index)
// The smallest of the three is chosen per field, so a plane is never
// larger than the plain value array.
// ============================================================
static inline int fieldBytes(int field) {
	return field == 2 ? 1 : (field == 1 ? 3 : 4);
}
static inline int ceilLog2(uint32_t v) {
	int b = 0;
	while ((1ull << b) < (uint64_t)v) ++b;
	return b;
}
static inline int bitsFor(uint32_t v) {
	int b = 0;
	while (v) { ++b; v >>= 1; }
	return b ? b : 1;
}

// Planar index / lane / type codec
// mode 4 (0x10): palette + periodic lag predictor + match-run bitstream
// mode 3 (0x60): palette + order-1 adaptive binary-tree range coding
// mode 0 (0x80|count): palette + fixed-width id bitstream
// mode 1 (0x40|bits): fixed-width raw value bitstream
// mode 2 (0x20): verbatim bytes (1 lane, 3 type, 4 index)
// The smallest of the modes is chosen per field, so a plane is never
// larger than the plain value array.
//
// LZP mode layout (0x10):
//   u8 meta = (palMode << 6) | (count - 1)   // count 2..64
//   palMode 0: implicit palette 0..count-1
//   palMode 1: count delta-coded varint palette values (strictly ascending)
//   varint lag (1..64) | varint mismatchCount
//   bitstream: ceilLog2(count)-bit prefix for the first lag notes, then for
//   each mismatch: varint(match run since previous mismatch) + palette id.
//   The trailing match run is implicit. Matching notes copy the symbol lag
//   notes back, which captures repeated column cycles across chart rows.
static constexpr uint8_t kPlaneLzpMode = 0x10u;

static void encodePlane(const uint32_t* v, size_t n, int field, std::vector<uint8_t>& out) {
	uint32_t maxV = 0;
	for (size_t i = 0; i < n; ++i) if (v[i] > maxV) maxV = v[i];
	std::vector<uint32_t> distinct;
	if (maxV <= 255u) {
		bool seen[256] = {};
		for (size_t i = 0; i < n; ++i) seen[v[i]] = true;
		distinct.reserve((size_t)maxV + 1u);
		for (uint32_t x = 0; x <= maxV; ++x) if (seen[x]) distinct.push_back(x);
	} else {
		distinct.assign(v, v + n);
		std::sort(distinct.begin(), distinct.end());
		distinct.erase(std::unique(distinct.begin(), distinct.end()), distinct.end());
	}
	const int rawBits = bitsFor(maxV);
	const int fb = fieldBytes(field);

	auto bitSize = [&](int bits) { return (size_t)((n * (uint64_t)bits + 7) / 8); };
	const size_t paletteBytes = 1 + distinct.size() * 4 + bitSize(ceilLog2((uint32_t)distinct.size()));
	const size_t fixedBytes = 1 + bitSize(rawBits);
	const size_t rawBytes = 1 + n * (size_t)fb;

	const bool paletted = distinct.size() > 1 && distinct.size() <= 64;
	std::vector<uint8_t> ids;
	if (paletted) {
		ids.resize(n);
		if (maxV <= 255u) {
			uint8_t lut[256];
			for (uint32_t x = 0; x <= maxV; ++x) lut[x] = 0xFFu;
			for (size_t i = 0; i < distinct.size(); ++i) lut[distinct[i]] = (uint8_t)i;
			for (size_t i = 0; i < n; ++i) ids[i] = lut[v[i]];
		} else {
			for (size_t i = 0; i < n; ++i)
				ids[i] = (uint8_t)(std::lower_bound(distinct.begin(), distinct.end(), v[i]) - distinct.begin());
		}
	}

	// LZP palette mode: predict each symbol from lag notes back and code only
	// the mismatches as match runs. This captures row-wise column cycles.
	std::vector<uint8_t> lzpOut;
	bool haveLzp = false;
	if (paletted && n >= 2) {
		const uint32_t K = (uint32_t)distinct.size();
		const size_t lag = findBestLag(ids, K, 64, 2);
		if (lag > 0) {
			bool implicit = true;
			for (size_t i = 0; i < distinct.size(); ++i)
				if (distinct[i] != (uint32_t)i) { implicit = false; break; }
			const uint8_t palMode = implicit ? 0u : 1u;
			uint64_t mis = 0;
			for (size_t i = lag; i < n; ++i) mis += (ids[i] != ids[i - lag]);
			lzpOut.push_back(kPlaneLzpMode);
			lzpOut.push_back((uint8_t)((palMode << 6) | (K - 1u)));
			if (!implicit) {
				putVar(lzpOut, distinct[0]);
				for (size_t i = 1; i < distinct.size(); ++i)
					putVar(lzpOut, distinct[i] - distinct[i - 1]);
			}
			putVar(lzpOut, (uint64_t)lag);
			putVar(lzpOut, mis);
			const int pbits = ceilLog2(K);
			BitWriter w;
			for (size_t i = 0; i < lag; ++i) w.put(ids[i], pbits);
			size_t run = 0;
			for (size_t i = lag; i < n; ++i) {
				if (ids[i] == ids[i - lag]) ++run;
				else {
					w.putU(run);
					w.put(ids[i], pbits);
					run = 0;
				}
			}
			w.flush();
			lzpOut.insert(lzpOut.end(), w.out.begin(), w.out.end());
			haveLzp = true;
		}
	}

	uint8_t mode;
	size_t bestBytes = rawBytes;
	if (paletted && paletteBytes <= fixedBytes && paletteBytes <= rawBytes) {
		mode = 0; bestBytes = paletteBytes;
	}
	else if (fixedBytes <= rawBytes) { mode = 1; bestBytes = fixedBytes; }
	else mode = 2;

	// A short LZP plane is already far below any range-coded or fixed palette
	// alternative; skip building the slower fallback stream in that case.
	if (haveLzp && lzpOut.size() <= bestBytes && lzpOut.size() <= 512u) {
		out = std::move(lzpOut);
		return;
	}

	// Adaptive range-coded palette: learns repeated transitions (for example
	// the 3,2,1,0 column cycle) instead of always paying the full id width.
	std::vector<uint8_t> rangeOut;
	if (paletted) {
		rangeOut.push_back(0x60u);
		putVar(rangeOut, distinct.size());
		for (uint32_t d : distinct) putVar(rangeOut, d);
		std::vector<uint8_t> stream;
		ArithCoder ac;
		ac.encInit(stream);
		Order1Tree tree;
		tree.init((uint32_t)distinct.size());
		uint32_t prev = 0;
		for (size_t i = 0; i < n; ++i) {
			tree.put(ac, prev, ids[i]);
			prev = ids[i];
		}
		ac.encFlush();
		rangeOut.insert(rangeOut.end(), stream.begin(), stream.end());
	}
	if (haveLzp && lzpOut.size() <= bestBytes
			&& (rangeOut.empty() || lzpOut.size() <= rangeOut.size())) {
		out = std::move(lzpOut);
		return;
	}
	if (!rangeOut.empty() && rangeOut.size() <= bestBytes) {
		out = std::move(rangeOut);
		return;
	}

	BitWriter w;
	if (mode == 0) {
		w.put((uint32_t)(0x80u | (distinct.size() - 1)), 8);
		for (uint32_t d : distinct) w.put(d, 32);
		const int bits = ceilLog2((uint32_t)distinct.size());
		for (size_t i = 0; i < n; ++i) w.put(ids[i], bits);
	} else if (mode == 1) {
		w.put((uint32_t)(0x40u | (rawBits - 1)), 8);
		for (size_t i = 0; i < n; ++i) w.put(v[i], rawBits);
	} else {
		w.put(0x20u, 8);
		for (size_t i = 0; i < n; ++i)
			for (int b = 0; b < fb; ++b) w.put((v[i] >> (8 * b)) & 0xFFu, 8);
	}
	w.flush();
	out = std::move(w.out);
}

template <class Setter>
static bool decodePlaneSink(const uint8_t* data, size_t bytes, size_t n, Setter& set, int expectedFb) {
	uint32_t pal[64];
	if (data && bytes >= 2 && data[0] == kPlaneLzpMode) {
		const uint8_t* p = data + 1;
		const uint8_t* const end = data + bytes;
		if (p >= end) return false;
		const uint8_t meta = *p++;
		const uint32_t palMode = (uint32_t)(meta >> 6);
		const uint32_t count = (uint32_t)(meta & 0x3Fu) + 1u;
		if (count < 2 || count > 64 || palMode > 1) return false;
		if (palMode == 0) {
			for (uint32_t i = 0; i < count; ++i) pal[i] = i;
		} else {
			uint64_t v = 0;
			if (!getVar(p, end, v) || v > 0xFFFFFFFFull) return false;
			pal[0] = (uint32_t)v;
			for (uint32_t i = 1; i < count; ++i) {
				uint64_t d = 0;
				if (!getVar(p, end, d) || d == 0 || (uint64_t)pal[i - 1] + d > 0xFFFFFFFFull) return false;
				pal[i] = (uint32_t)((uint64_t)pal[i - 1] + d);
			}
		}
		uint64_t lagv = 0, misv = 0;
		if (!getVar(p, end, lagv) || !getVar(p, end, misv)) return false;
		if (lagv < 1 || lagv > 64 || lagv > (uint64_t)n) return false;
		if (misv > (uint64_t)n - lagv) return false;
		const size_t lag = (size_t)lagv;
		const size_t misCount = (size_t)misv;
		const int pbits = ceilLog2(count);
		BitReader r(p, (size_t)(end - p));
		uint32_t window[64] = {};
		for (size_t i = 0; i < lag; ++i) {
			const uint32_t id = r.get(pbits);
			if (!r.ok || id >= count || !set(i, pal[id])) return false;
			window[i] = id;
		}
		size_t pos = lag;
		size_t wi = 0;
		for (size_t e = 0; e < misCount; ++e) {
			const uint64_t run = r.getU();
			if (!r.ok || pos >= n || run >= (uint64_t)(n - pos)) return false;
			for (uint64_t k = 0; k < run; ++k) {
				const uint32_t pred = window[wi];
				if (!set(pos, pal[pred])) return false;
				++pos;
				if (++wi == lag) wi = 0;
			}
			const uint32_t id = r.get(pbits);
			if (!r.ok || id >= count || !set(pos, pal[id])) return false;
			window[wi] = id;
			++pos;
			if (++wi == lag) wi = 0;
		}
		while (pos < n) {
			const uint32_t pred = window[wi];
			if (!set(pos, pal[pred])) return false;
			++pos;
			if (++wi == lag) wi = 0;
		}
		if (!r.ok) return false;
		return (r.bit + 7u) / 8u == (uint64_t)(end - p);
	}
	if (data && bytes >= 2 && data[0] == 0x60u) {
		const uint8_t* p = data + 1;
		const uint8_t* const end = data + bytes;
		uint64_t count = 0;
		if (!getVar(p, end, count) || count < 2 || count > 64) return false;
		for (uint32_t i = 0; i < (uint32_t)count; ++i) {
			uint64_t v = 0;
			if (!getVar(p, end, v) || v > 0xFFFFFFFFull) return false;
			pal[i] = (uint32_t)v;
		}
		ArithCoder ac;
		ac.decInit(p, end);
		Order1Tree tree;
		tree.init((uint32_t)count);
		uint32_t prev = 0;
		for (size_t i = 0; i < n; ++i) {
			uint32_t id = 0;
			if (!tree.get(ac, prev, id)) return false;
			if (id >= count) return false;
			if (!set(i, pal[id])) return false;
		}
		return !ac.bad();
	}
	BitReader r(data, bytes);
	const uint32_t mode = r.get(8);
	if (mode & 0x80u) {
		if (mode & 0x40u) return false;
		const uint32_t count = (mode & 0x3Fu) + 1u;
		if (count == 0 || count > 64) return false;
		for (uint32_t i = 0; i < count; ++i) pal[i] = r.get(32);
		const int bits = ceilLog2(count);
		for (size_t i = 0; i < n; ++i) {
			const uint32_t id = r.get(bits);
			if (id >= count) return false;
			if (!set(i, pal[id])) return false;
		}
	} else if (mode & 0x40u) {
		const uint32_t bits = (mode & 0x3Fu) + 1u;
		if (bits == 0 || bits > (uint32_t)expectedFb * 8u) return false;
		for (size_t i = 0; i < n; ++i)
			if (!set(i, r.get((int)bits))) return false;
	} else if (mode == 0x20u) {
		const uint32_t fb = (uint32_t)expectedFb;
		for (size_t i = 0; i < n; ++i) {
			uint32_t v = 0;
			for (uint32_t b = 0; b < fb; ++b) v |= (uint32_t)r.get(8) << (8 * b);
			if (!set(i, v)) return false;
		}
	} else return false;
	return r.ok && r.done();
}

static bool decodePlaneInto(const uint8_t* data, size_t bytes, size_t n, char* base,
							size_t offset, size_t stride, int shift, uint32_t mask,
							int expectedFb) {
	const bool fullWord = (shift == 0 && mask == 0xFFFFFFFFu);
	auto set = [&](size_t i, uint32_t v) -> bool {
		char* p = base + i * stride + offset;
		if (fullWord) {
			std::memcpy(p, &v, 4);
			return true;
		}
		if ((((uint64_t)v << shift) & 0xFFFFFFFFull & ~(uint64_t)mask) != 0) return false;
		uint32_t cur;
		std::memcpy(&cur, p, 4);
		cur = (cur & ~mask) | ((v << shift) & mask);
		std::memcpy(p, &cur, 4);
		return true;
	};
	return decodePlaneSink(data, bytes, n, set, expectedFb);
}

// Field codes: 0 = full 32-bit idx, 1 = lane (8-bit, rejects wider),
// 2 = type (24-bit, masked like the flat layout's shift-8 write).
template <int Field, class Target>
static bool decodePlaneIntoTarget(const uint8_t* data, size_t bytes, size_t n,
								 Target& out, int expectedFb) {
	auto set = [&](size_t i, uint32_t v) -> bool {
		if constexpr (Field == 0) {
			out.setIdx(i, v);
			return true;
		} else if constexpr (Field == 1) {
			if (v > 0xFFu) return false;
			out.setLane(i, v);
			return true;
		} else if constexpr (Field == 2) {
			out.setType(i, v & 0xFFFFFFu);
			return true;
		} else {
			return false;
		}
	};
	return decodePlaneSink(data, bytes, n, set, expectedFb);
}

// ============================================================
// Shard encode / decode
// ============================================================
static inline void appendLE32(std::vector<uint8_t>& v, uint32_t x) {
	for (int i = 0; i < 4; ++i) v.push_back((uint8_t)(x >> (8 * i)));
}
static inline void appendLE16(std::vector<uint8_t>& v, uint16_t x) {
	v.push_back((uint8_t)(x & 0xFFu));
	v.push_back((uint8_t)((x >> 8) & 0xFFu));
}
static inline void appendLE24(std::vector<uint8_t>& v, uint32_t x) {
	for (int i = 0; i < 3; ++i) v.push_back((uint8_t)(x >> (8 * i)));
}
static inline void appendLE64(std::vector<uint8_t>& v, uint64_t x) {
	for (int i = 0; i < 8; ++i) v.push_back((uint8_t)(x >> (8 * i)));
}

static inline bool encodeShard(const Note* notes, size_t n, std::vector<uint8_t>& out) {
	out.clear();
	if (n > kMaxShardNotes) return false;
	if (!validSortedNotes(notes, n)) return false;

	ShardHeader h{};
	std::memcpy(h.magic, "F6S6", 4);
	h.ver = 6;
	h.noteCount = (uint16_t)n;
	h.reserved0 = 0;
	h.scaleExp = 0;

	if (n == 0) {
		h.payloadHash = fnv1a32(nullptr, 0);
		out.resize(sizeof(ShardHeader));
		std::memcpy(out.data(), &h, sizeof(h));
		return true;
	}

	uint32_t cIdx = notes[0].idx, cType = typeOf(notes[0]), cLane = laneOf(notes[0]);
	bool idxConst = true, typeConst = true, laneConst = true;
	uint64_t constDur = bitsOf(notes[0].dur);
	bool durConst = true;
	for (size_t i = 1; i < n && (idxConst || typeConst || laneConst || durConst); ++i) {
		const Note& q = notes[i];
		if (idxConst && q.idx != cIdx) idxConst = false;
		if (typeConst && typeOf(q) != cType) typeConst = false;
		if (laneConst && laneOf(q) != cLane) laneConst = false;
		if (durConst && bitsOf(q.dur) != constDur) durConst = false;
	}

	std::vector<uint8_t> durStream;
	bool durRaw = false;
	if (!durConst) encodeDur(notes, n, durStream, durRaw, constDur, nullptr, 0);

	PosPlan plan;
	int E = 0;
	bool posEscapes = false;
	std::vector<uint8_t> posStream;
	const bool posPacked = encodePos(notes, n, notes[0].pos, E, plan, posStream, posEscapes);
	h.scaleExp = (int16_t)E;
	h.flags = (uint16_t)((posPacked ? 0 : kFlagPosRaw)
		| (posEscapes ? kFlagPosEscapes : 0)
		| (durRaw ? kFlagDurRaw : 0)
		| ((posPacked && plan.rowForm) ? kFlagPosRow : 0)
		| ((posPacked && plan.tickForm) ? kFlagPosTick : 0));

	std::vector<uint8_t> idxStream, laneStream, typeStream;
	static thread_local std::vector<uint32_t> planeScratch;
	if (!idxConst) {
		planeScratch.resize(n);
		for (size_t i = 0; i < n; ++i) planeScratch[i] = notes[i].idx;
		encodePlane(planeScratch.data(), n, 0, idxStream);
	}
	if (!laneConst) {
		planeScratch.resize(n);
		for (size_t i = 0; i < n; ++i) planeScratch[i] = laneOf(notes[i]);
		encodePlane(planeScratch.data(), n, 2, laneStream);
	}
	if (!typeConst) {
		planeScratch.resize(n);
		for (size_t i = 0; i < n; ++i) planeScratch[i] = typeOf(notes[i]);
		encodePlane(planeScratch.data(), n, 1, typeStream);
	}

	h.constMask = 0;
	if (idxConst) h.constMask |= 1u;
	if (typeConst) h.constMask |= 2u;
	if (laneConst) h.constMask |= 4u;
	if (durConst) h.constMask |= 8u;

	std::vector<uint8_t> meta;
	appendLE64(meta, bitsOf(notes[0].pos));   // shard base position
	if (idxConst) appendLE32(meta, cIdx);
	if (typeConst) appendLE24(meta, cType);
	if (laneConst) meta.push_back((uint8_t)cLane);
	if (durConst) appendLE64(meta, constDur);

	std::vector<uint8_t> payload;
	payload.reserve(meta.size() + posStream.size() + durStream.size()
		+ idxStream.size() + laneStream.size() + typeStream.size());
	payload.insert(payload.end(), meta.begin(), meta.end());
	payload.insert(payload.end(), posStream.begin(), posStream.end());
	payload.insert(payload.end(), durStream.begin(), durStream.end());
	payload.insert(payload.end(), idxStream.begin(), idxStream.end());
	payload.insert(payload.end(), laneStream.begin(), laneStream.end());
	payload.insert(payload.end(), typeStream.begin(), typeStream.end());

	if (payload.size() >= n * sizeof(Note)) {
		payload.resize(n * sizeof(Note));
		std::memcpy(payload.data(), notes, payload.size());
		h.flags = kFlagShardRaw;
		h.constMask = 0;
		h.posBytes = h.durBytes = h.idxBytes = h.laneBytes = h.typeBytes = 0;
	} else {
		h.posBytes = (uint32_t)posStream.size();
		h.durBytes = (uint32_t)durStream.size();
		h.idxBytes = (uint32_t)idxStream.size();
		h.laneBytes = (uint32_t)laneStream.size();
		h.typeBytes = (uint32_t)typeStream.size();
	}
	h.payloadHash = fnv1a32(payload.data(), payload.size());

	out.resize(sizeof(ShardHeader) + payload.size());
	std::memcpy(out.data(), &h, sizeof(h));
	if (!payload.empty()) std::memcpy(out.data() + sizeof(h), payload.data(), payload.size());
	return true;
}

static inline std::vector<uint8_t> encodeShard(const Note* notes, size_t n) {
	std::vector<uint8_t> out;
	encodeShard(notes, n, out);
	return out;
}

static inline bool decodeShard(const uint8_t* blob, size_t bytes, uint32_t expectCount,
							   std::vector<Note>& out) {
	out.clear();
	if (!blob || bytes < sizeof(ShardHeader)) return false;
	ShardHeader h;
	std::memcpy(&h, blob, sizeof(h));
	const bool magicV6 = std::memcmp(h.magic, "F6S6", 4) == 0 && h.ver == 6;
	const bool magicV5 = std::memcmp(h.magic, "F6S5", 4) == 0 && h.ver == 5;
	const bool magicV4 = std::memcmp(h.magic, "F6S4", 4) == 0 && h.ver == 4;
	const bool magicV3 = std::memcmp(h.magic, "F6S3", 4) == 0 && h.ver == 3;
	if (!magicV6 && !magicV5 && !magicV4 && !magicV3) return false;
	if (h.noteCount != expectCount || h.noteCount > kMaxShardNotes) return false;
	if (h.reserved0 != 0) return false;
	if (h.flags & ~(uint16_t)(kFlagPosEscapes | kFlagPosRaw | kFlagDurRaw | kFlagShardRaw | kFlagPosRow | kFlagPosTick)) return false;
	if ((h.flags & kFlagPosRaw) && (h.flags & (kFlagPosRow | kFlagPosTick))) return false;
	if ((h.flags & kFlagPosTick) && !(h.flags & kFlagPosRow)) return false;
	if ((h.flags & kFlagShardRaw) && h.flags != kFlagShardRaw) return false;
	if (h.constMask & ~(uint8_t)0x0F) return false;
	const uint8_t* p = blob + sizeof(h);
	const size_t payloadBytes = bytes - sizeof(h);
	if (fnv1a32(p, payloadBytes) != h.payloadHash) return false;
	const size_t n = h.noteCount;
	if (n == 0) return payloadBytes == 0;
	if (h.flags & kFlagShardRaw) {
		if (payloadBytes != n * sizeof(Note)) return false;
		out.resize(n);
		std::memcpy(out.data(), p, payloadBytes);
		for (size_t i = 0; i < n; ++i)
			if (!validNote(out[i])) return false;
		for (size_t i = 1; i < n; ++i)
			if (out[i].pos < out[i - 1].pos) return false;
		return true;
	}

	size_t metaBytes = 8;
	if (h.constMask & 1u) metaBytes += 4;
	if (h.constMask & 2u) metaBytes += 3;
	if (h.constMask & 4u) metaBytes += 1;
	if (h.constMask & 8u) metaBytes += 8;
	if (metaBytes > payloadBytes) return false;
	uint64_t baseBits = 0;
	std::memcpy(&baseBits, p, 8);
	const double basePos = doubleOf(baseBits);
	if (!std::isfinite(basePos)) return false;
	uint32_t cIdx = 0, cType = 0, cLane = 0;
	uint64_t cDur = 0;
	{
		size_t mo = 8;
		if (h.constMask & 1u) { std::memcpy(&cIdx, p + mo, 4); mo += 4; }
		if (h.constMask & 2u) {
			cType = (uint32_t)p[mo] | ((uint32_t)p[mo + 1] << 8) | ((uint32_t)p[mo + 2] << 16);
			mo += 3;
		}
		if (h.constMask & 4u) { cLane = p[mo]; mo += 1; }
		if (h.constMask & 8u) { std::memcpy(&cDur, p + mo, 8); mo += 8; }
	}

	const uint32_t sizes[5] = { h.posBytes, h.durBytes, h.idxBytes, h.laneBytes, h.typeBytes };
	const uint8_t constBits[5] = { 0, 8, 1, 4, 2 };
	uint64_t planeSum = 0;
	for (int i = 0; i < 5; ++i) {
		if (constBits[i] && (h.constMask & constBits[i])) {
			if (sizes[i] != 0) return false;
		} else if (sizes[i] == 0) {
			return false;
		}
		planeSum += sizes[i];
	}
	if (planeSum != payloadBytes - metaBytes) return false;

	const uint8_t* ps = p + metaBytes;
	const uint8_t* ds = ps + h.posBytes;
	const uint8_t* is = ds + h.durBytes;
	const uint8_t* ls = is + h.idxBytes;
	const uint8_t* ts = ls + h.laneBytes;

	out.resize(n);
	std::memset(out.data(), 0, n * sizeof(Note));
	if (!decodePosInto(ps, h.posBytes, n, h.scaleExp, h.flags, basePos, out.data())) return false;
		if (!decodeDurInto(ds, h.durBytes, n, cDur, (h.constMask & 8u) != 0,
						   (h.flags & kFlagDurRaw) != 0, nullptr, 0, out.data())) return false;
	if (h.constMask & 1u) {
		for (size_t i = 0; i < n; ++i) out[i].idx = cIdx;
	} else if (!decodePlaneInto(is, h.idxBytes, n, (char*)out.data(), offsetof(Note, idx),
								sizeof(Note), 0, 0xFFFFFFFFu, 4)) return false;
	if (h.constMask & 4u) {
		for (size_t i = 0; i < n; ++i) out[i].kindLo |= cLane & 0xFFu;
	} else if (!decodePlaneInto(ls, h.laneBytes, n, (char*)out.data(), offsetof(Note, kindLo),
								sizeof(Note), 0, 0xFFu, 1)) return false;
	if (h.constMask & 2u) {
		for (size_t i = 0; i < n; ++i) out[i].kindLo |= (cType & 0xFFFFFFu) << 8;
	} else if (!decodePlaneInto(ts, h.typeBytes, n, (char*)out.data(), offsetof(Note, kindLo),
								sizeof(Note), 8, 0xFFFFFF00u, 3)) return false;
	return true;
}

static inline bool decodeShard(const uint8_t* blob, size_t bytes, std::vector<Note>& out) {
	if (!blob || bytes < sizeof(ShardHeader)) return false;
	ShardHeader h;
	std::memcpy(&h, blob, sizeof(h));
	return decodeShard(blob, bytes, h.noteCount, out);
}

// ============================================================
// Self-contained file shard records (v9). The record carries its own
// metadata; the seek table carries the literal absolute file offset and
// the bucket base is the seek-table index in whole seconds. Standalone
// shard images use encodeShard() above (F6S6 with its own header).
// ============================================================

static inline bool encodeFileShard(const Note* notes, size_t n, double basePos,
								   const uint64_t* globalDur, size_t globalDurCount,
								   std::vector<uint8_t>& out, FileShardMeta& meta,
								   double endPos = 0.0, uint8_t spanUnits = (uint8_t)kShardUnitsPerSecond,
								   int threads = 0) {
	out.clear();
	meta = FileShardMeta();
	if (n == 0 || (uint64_t)n > kMaxNoteCount || n > SIZE_MAX / sizeof(Note)) return false;
	if (!std::isfinite(basePos)) return false;
	if (spanUnits < kShardUnitsMin || spanUnits > kShardUnitsLongMax) return false;
	endPos = basePos + (double)spanUnits * kShardUnitSeconds;
	if (!std::isfinite(endPos) || !(endPos > basePos)) return false;
	if (!(notes[0].pos >= basePos) || !(notes[n - 1].pos < endPos)) return false;
	meta.basePos = basePos;
	meta.endPos = endPos;
	meta.spanUnits = spanUnits;

	uint32_t cIdx = notes[0].idx, cType = typeOf(notes[0]), cLane = laneOf(notes[0]);
	bool idxConst = true, typeConst = true, laneConst = true;
	uint64_t constDur = bitsOf(notes[0].dur);
	bool durConst = true;
	for (size_t i = 1; i < n && (idxConst || typeConst || laneConst || durConst); ++i) {
		const Note& q = notes[i];
		if (idxConst && q.idx != cIdx) idxConst = false;
		if (typeConst && typeOf(q) != cType) typeConst = false;
		if (laneConst && laneOf(q) != cLane) laneConst = false;
		if (durConst && bitsOf(q.dur) != constDur) durConst = false;
	}

	std::vector<uint8_t> durStream, posStream, idxStream, laneStream, typeStream;
	bool durRaw = false;
	PosPlan plan;
	int E = 0;
	bool posEscapes = false;
	bool posPacked = false;
	static thread_local std::vector<uint32_t> planeScratch;
	int order[5];
	int taskCount = 0;
	order[taskCount++] = 0; // position (always)
	if (!durConst) order[taskCount++] = 1;
	if (!idxConst) order[taskCount++] = 2;
	if (!laneConst) order[taskCount++] = 3;
	if (!typeConst) order[taskCount++] = 4;
	auto runStage = [&](int task) {
		switch (task) {
		case 0:
			posPacked = encodePos(notes, n, basePos, E, plan, posStream, posEscapes);
			break;
		case 1:
			encodeDur(notes, n, durStream, durRaw, constDur, globalDur, globalDurCount);
			break;
		case 2:
			planeScratch.resize(n);
			for (size_t i = 0; i < n; ++i) planeScratch[i] = notes[i].idx;
			encodePlane(planeScratch.data(), n, 0, idxStream);
			break;
		case 3:
			planeScratch.resize(n);
			for (size_t i = 0; i < n; ++i) planeScratch[i] = laneOf(notes[i]);
			encodePlane(planeScratch.data(), n, 2, laneStream);
			break;
		default:
			planeScratch.resize(n);
			for (size_t i = 0; i < n; ++i) planeScratch[i] = typeOf(notes[i]);
			encodePlane(planeScratch.data(), n, 1, typeStream);
			break;
		}
	};
	const int T = threads > 0 ? threads : encodeThreads();
	int spawn = 0;
	if (T > 1 && n >= kEncodeThreadNotes && taskCount > 1)
		spawn = std::min(T - 1, taskCount - 1);
	if (spawn > 0) {
		std::atomic<int> nextTask{ 0 };
		std::atomic<bool> stageFailed{ false };
		auto stageWorker = [&]() {
			for (;;) {
				const int i = nextTask.fetch_add(1);
				if (i >= taskCount) break;
				try { runStage(order[i]); } catch (...) { stageFailed.store(true); break; }
			}
		};
		std::vector<std::thread> ts;
		try { ts.reserve((size_t)spawn); } catch (...) {}
		for (int t = 0; t < spawn; ++t) {
			try { ts.emplace_back(stageWorker); } catch (...) { break; }
		}
		stageWorker();
		for (std::thread& th : ts) th.join();
		if (stageFailed.load()) return false;
	} else {
		for (int i = 0; i < taskCount; ++i) runStage(order[i]);
	}
	meta.flags = (uint8_t)((posPacked ? 0 : kFlagPosRaw)
		| (posEscapes ? kFlagPosEscapes : 0)
		| (durRaw ? kFlagDurRaw : 0)
		| ((posPacked && plan.rowForm) ? kFlagPosRow : 0)
		| ((posPacked && plan.tickForm) ? kFlagPosTick : 0));

	meta.constMask = 0;
	if (idxConst) meta.constMask |= 1u;
	if (typeConst) meta.constMask |= 2u;
	if (laneConst) meta.constMask |= 4u;
	if (durConst) meta.constMask |= 8u;

	std::vector<uint8_t> metaBytes;
	if (idxConst) appendLE32(metaBytes, cIdx);
	if (typeConst) appendLE24(metaBytes, cType);
	if (laneConst) metaBytes.push_back((uint8_t)cLane);
	if (durConst) appendLE64(metaBytes, constDur);

	std::vector<uint8_t> body;
	body.reserve(metaBytes.size() + posStream.size() + durStream.size()
		+ idxStream.size() + laneStream.size() + typeStream.size());
	body.insert(body.end(), metaBytes.begin(), metaBytes.end());
	body.insert(body.end(), posStream.begin(), posStream.end());
	body.insert(body.end(), durStream.begin(), durStream.end());
	body.insert(body.end(), idxStream.begin(), idxStream.end());
	body.insert(body.end(), laneStream.begin(), laneStream.end());
	body.insert(body.end(), typeStream.begin(), typeStream.end());

	if ((uint64_t)posStream.size() > kMaxNoteCount || (uint64_t)durStream.size() > kMaxNoteCount
			|| (uint64_t)idxStream.size() > kMaxNoteCount || (uint64_t)laneStream.size() > kMaxNoteCount
			|| (uint64_t)typeStream.size() > kMaxNoteCount || (uint64_t)body.size() > kMaxNoteCount) return false;
	const bool raw = body.size() >= n * sizeof(Note);
	if (raw) {
		body.resize(n * sizeof(Note));
		std::memcpy(body.data(), notes, body.size());
		meta.flags = kFlagShardRaw;
		meta.constMask = 0;
		meta.scaleExp = 0;
		meta.posBytes = meta.durBytes = meta.idxBytes = meta.laneBytes = meta.typeBytes = 0;
	}
	else {
		meta.scaleExp = (int16_t)E;
		meta.posBytes = posStream.size();
		meta.durBytes = durStream.size();
		meta.idxBytes = idxStream.size();
		meta.laneBytes = laneStream.size();
		meta.typeBytes = typeStream.size();
	}
	const uint64_t baseBits = bitsOf(basePos);
	out.reserve(27 + body.size());
	out.push_back((uint8_t)((meta.constMask & 0x0Fu) | ((meta.flags & 0x0Fu) << 4)));
	uint8_t scaleByte = (uint8_t)(meta.scaleExp & 0x3Fu);
	if (meta.flags & kFlagPosTick) scaleByte |= 0x40u;
	else if (meta.flags & kFlagPosRow) scaleByte |= 0x80u;
	out.push_back(scaleByte);
	appendLE64(out, baseBits);
	out.push_back(meta.spanUnits);
	putVar(out, (uint64_t)n);
	if (!raw) {
		putVar(out, meta.posBytes);
		if (!(meta.constMask & 8u)) putVar(out, meta.durBytes);
		if (!(meta.constMask & 1u)) putVar(out, meta.idxBytes);
		if (!(meta.constMask & 4u)) putVar(out, meta.laneBytes);
		if (!(meta.constMask & 2u)) putVar(out, meta.typeBytes);
	}
	uint16_t recCrc = crc16Update(0xFFFFu, out.data(), out.size());
	recCrc = crc16Update(recCrc, body.data(), body.size());
	meta.payloadHash = recCrc;
	appendLE16(out, recCrc);
	if ((uint64_t)out.size() > kMaxNoteCount - (uint64_t)body.size()) return false;
	out.insert(out.end(), body.begin(), body.end());
	if ((uint64_t)out.size() > kMaxNoteCount) return false;
	meta.recordBytes = out.size();
	return true;
}

// ============================================================
// Fused one-pass file shard decode (v9 dense-chart profile)
//
// The dense profile is:
//   - constant-tick positions: 0x83 header, one note per row, one gap
//   - 0x60 duration RLE plane
//   - implicit-palette LZP index and lane planes (ids 0..count-1)
//   - constant type (kind high 24 bits)
// The compact index/lane ids decode into byte arrays, duration runs are
// streamed, and each 24-byte Note is written exactly once. dst does not
// need to be zero-initialized.
// ============================================================

// Reusable scratch space for the fused one-pass shard decoder. The two
// byte arrays hold compact index and lane ids, one byte per note. A caller
// that decodes many shards (decodeFileStream, decodeFile, chart store)
// keeps one scratch object; a single-shard decode uses a local one.
struct DecodeScratch {
	std::unique_ptr<uint8_t[]> idxIds;
	std::unique_ptr<uint8_t[]> laneIds;
	size_t capacity = 0;

	bool ensure(size_t n) {
		if (n <= capacity) return true;
		try {
			std::unique_ptr<uint8_t[]> a(new uint8_t[n]);
			std::unique_ptr<uint8_t[]> b(new uint8_t[n]);
			idxIds = std::move(a);
			laneIds = std::move(b);
			capacity = n;
		} catch (...) {
			return false;
		}
		return true;
	}
};

// Decode an implicit-palette (palMode 0) LZP plane into compact palette id
// bytes. The validation matches the LZP branch of decodePlaneInto().
static inline bool decodeLzpImplicitIds(const uint8_t* data, size_t bytes, size_t n,
										uint8_t* ids) {
	if (!data || bytes < 2 || data[0] != kPlaneLzpMode) return false;
	const uint8_t* p = data + 1;
	const uint8_t* const end = data + bytes;
	const uint8_t meta = *p++;
	const uint32_t palMode = (uint32_t)(meta >> 6);
	const uint32_t count = (uint32_t)(meta & 0x3Fu) + 1u;
	if (palMode != 0 || count < 2 || count > 64) return false;
	uint64_t lagv = 0, misv = 0;
	if (!getVar(p, end, lagv) || !getVar(p, end, misv)) return false;
	if (lagv < 1 || lagv > 64 || lagv > (uint64_t)n) return false;
	if (misv > (uint64_t)n - lagv) return false;
	const size_t lag = (size_t)lagv;
	const size_t misCount = (size_t)misv;
	const int pbits = ceilLog2(count);
	BitReader r(p, (size_t)(end - p));
	uint8_t window[64] = {};
	for (size_t i = 0; i < lag; ++i) {
		const uint32_t id = r.get(pbits);
		if (!r.ok || id >= count) return false;
		window[i] = (uint8_t)id;
		ids[i] = (uint8_t)id;
	}
	size_t pos = lag;
	size_t wi = 0;
	uint8_t seq[256];
	for (size_t e = 0; e < misCount; ++e) {
		const uint64_t run = r.getU();
		if (!r.ok || pos >= n || run >= (uint64_t)(n - pos)) return false;
		if (lag == 1 && run >= 16) {
			std::memset(ids + pos, window[0], (size_t)run);
			pos += (size_t)run;
		} else if (lag != 1 && run >= 256) {
			const size_t block = (sizeof(seq) / lag) * lag;
			size_t w = wi;
			for (size_t k = 0; k < block; ++k) {
				seq[k] = window[w];
				if (++w == lag) w = 0;
			}
			size_t left = (size_t)run;
			size_t off = 0;
			while (left >= block) {
				std::memcpy(ids + pos + off, seq, block);
				off += block;
				left -= block;
			}
			if (left) std::memcpy(ids + pos + off, seq, left);
			pos += (size_t)run;
			wi = (wi + (size_t)(run % lag)) % lag;
		} else {
			for (uint64_t k = 0; k < run; ++k) {
				ids[pos++] = window[wi];
				if (++wi == lag) wi = 0;
			}
		}
		const uint32_t id = r.get(pbits);
		if (!r.ok || id >= count || pos >= n) return false;
		ids[pos++] = (uint8_t)id;
		window[wi] = (uint8_t)id;
		if (++wi == lag) wi = 0;
	}
	while (pos < n) {
		ids[pos++] = window[wi];
		if (++wi == lag) wi = 0;
	}
	return r.ok && (r.bit + 7u) / 8u == (uint64_t)(end - p);
}

static inline bool isImplicitLzpPlane(const uint8_t* data, size_t bytes) {
	if (!data || bytes < 2 || data[0] != kPlaneLzpMode) return false;
	const uint8_t meta = data[1];
	const uint32_t palMode = (uint32_t)(meta >> 6);
	const uint32_t count = (uint32_t)(meta & 0x3Fu) + 1u;
	return palMode == 0 && count >= 2 && count <= 64;
}

// Parse the constant single-note-row tick header (0x83 BWT count mode with
// one constant gap). Returns false if the plane uses another tick shape.
static inline bool parseConstTickSingleRows(const uint8_t* data, size_t bytes, size_t n,
										int64_t& firstDelta, uint64_t& gap) {
	if (!data || bytes == 0 || n < 2) return false;
	const uint8_t* p = data;
	const uint8_t* const end = data + bytes;
	int64_t fd = 0;
	uint64_t rows = 0, cnt = 0, kc = 0, g = 0;
	if (!getSVar(p, end, fd) || !getVar(p, end, rows) || p >= end) return false;
	if (*p++ != 0x83u) return false;
	if (!getVar(p, end, cnt) || cnt != 1u) return false;
	if (!getVar(p, end, kc) || kc != 1u) return false;
	if (!getVar(p, end, g) || g == 0 || g > (uint64_t)INT64_MAX) return false;
	if (rows != (uint64_t)n || p != end) return false;
	firstDelta = fd;
	gap = g;
	return true;
}

template <class T, class = void>
struct Fvc6HasTargetThreadCap : std::false_type {};
template <class T>
struct Fvc6HasTargetThreadCap<T, std::void_t<decltype(std::declval<const T&>().decodeThreadCap())>>
		: std::true_type {};
template <class T, class = void>
struct Fvc6HasTargetWorkerReport : std::false_type {};
template <class T>
struct Fvc6HasTargetWorkerReport<T, std::void_t<decltype(std::declval<T&>().decodeTargetWorkers(1))>>
		: std::true_type {};

// Pull-based fused one-pass shard decoder. It decodes the implicit LZP
// id planes into reusable scratch arrays, then emits notes on demand.
// Call initProfile() first: it returns 1 when ready, 0 when the shard is
// not in the fused profile (the caller uses the general decoder), and -1
// when the profile matches but the data is invalid.
struct FusedShardDecoder {
	DecodeScratch ownedScratch;
	const uint8_t* idxIds = nullptr;
	const uint8_t* laneIds = nullptr;
	const uint8_t* dp = nullptr;
	const uint8_t* dend = nullptr;
	uint64_t dictBits[63] = {};
	uint32_t dc = 0;
	uint32_t typeKind = 0;
	size_t n = 0;
	size_t at = 0;
	uint64_t runCount = 0;
	uint64_t runsRead = 0;
	uint64_t runLeft = 0;
	double runDur = 0.0;
	int64_t tick = 0;
	int64_t gap = 0;
	double basePos = 0.0;
	double endPos = 0.0;
	double firstPos = 0.0;
	double lastPos = 0.0;
	bool ok = false;

	struct DecodeCursor {
		const uint8_t* dp = nullptr;
		uint64_t runsRead = 0;
		uint64_t runLeft = 0;
		double runDur = 0.0;
		size_t at = 0;
		int64_t tick = 0;
	};

	// Decode the two implicit-palette id planes. Large shards decode the
	// index and lane planes on two threads (separate destination arrays).
	static bool decodeIdPlanes(const uint8_t* is, size_t idxBytes, const uint8_t* ls,
			size_t laneBytes, size_t count, DecodeScratch* sc, int maxThreads = 0) {
		// There are two planes, so at most two workers can help here. The
		// same shard-intensity rule keeps small shards on one thread.
		const bool parallel = decodeThreadsForNotes(count, maxThreads) > 1;
		if (!parallel) {
			return decodeLzpImplicitIds(is, idxBytes, count, sc->idxIds.get())
				&& decodeLzpImplicitIds(ls, laneBytes, count, sc->laneIds.get());
		}
		bool laneOk = false;
		std::thread worker;
		bool spawned = false;
		try {
			worker = std::thread([&]() {
				laneOk = decodeLzpImplicitIds(ls, laneBytes, count, sc->laneIds.get());
			});
			spawned = true;
		} catch (...) {
			spawned = false;
		}
		const bool idxOk = decodeLzpImplicitIds(is, idxBytes, count, sc->idxIds.get());
		if (spawned) worker.join();
		else laneOk = decodeLzpImplicitIds(ls, laneBytes, count, sc->laneIds.get());
		return idxOk && laneOk;
	}

	bool positionsInBounds(double first, double last) const {
		return first >= basePos && last >= basePos && first < endPos && last < endPos;
	}

	int initProfile(const uint8_t* ps, size_t posBytes, const uint8_t* ds, size_t durBytes,
			const uint8_t* is, size_t idxBytes, const uint8_t* ls, size_t laneBytes,
			size_t count, uint32_t cType, double base, DecodeScratch* scratch = nullptr,
			double end = 0.0, int maxThreads = 0) {
		ok = false;
		if (count < 2) return 0;
		int64_t firstDelta = 0;
		uint64_t gapValue = 0;
		if (!parseConstTickSingleRows(ps, posBytes, count, firstDelta, gapValue)) return 0;
		if (!ds || durBytes < 2 || ds[0] != 0x60u) return 0;
		const uint32_t dcount = ds[1];
		if (dcount == 0 || dcount > 63) return 0;
		const uint8_t* durp = ds + 2;
		const uint8_t* const durend = ds + durBytes;
		if ((size_t)(durend - durp) < (size_t)dcount * 8u) return 0;
		for (uint32_t k = 0; k < dcount; ++k) {
			uint64_t b = 0;
			for (int q = 0; q < 8; ++q)
				b |= (uint64_t)durp[(size_t)k * 8u + (size_t)q] << (8 * q);
			dictBits[k] = b;
		}
		durp += (size_t)dcount * 8u;
		uint64_t rcount = 0;
		if (!getVar(durp, durend, rcount) || rcount == 0 || rcount > (uint64_t)count) return 0;
		if (!isImplicitLzpPlane(is, idxBytes) || !isImplicitLzpPlane(ls, laneBytes)) return 0;
		DecodeScratch* sc = scratch ? scratch : &ownedScratch;
		if (!sc->ensure(count)) return -1;
		if (!decodeIdPlanes(is, idxBytes, ls, laneBytes, count, sc, maxThreads)) return 0;
		// Profile matched. From here any data error fails the shard.
		int64_t baseTick = 0;
		if (!tickOfPos(base, baseTick)) return -1;
		if ((firstDelta > 0 && baseTick > INT64_MAX - firstDelta)
				|| (firstDelta < 0 && baseTick < INT64_MIN - firstDelta)) return -1;
		idxIds = sc->idxIds.get();
		laneIds = sc->laneIds.get();
		dp = durp;
		dend = durend;
		dc = dcount;
		typeKind = (cType & 0xFFFFFFu) << 8;
		n = count;
		at = 0;
		runCount = rcount;
		runsRead = 0;
		runLeft = 0;
		runDur = 0.0;
		if (gapValue == 0 || gapValue > (uint64_t)INT64_MAX) return -1;
		gap = (int64_t)gapValue;
		tick = baseTick + firstDelta;
		if (count > 1) {
			const uint64_t steps = (uint64_t)(count - 1);
			// Keep both (n-1)*gap and tick + (n-1)*gap inside int64_t,
			// even when tick is negative (unsigned "room" wrapped there).
			if (gapValue > (uint64_t)INT64_MAX / steps) return -1;
			const int64_t lastDelta = (int64_t)(gapValue * steps);
			if (tick > INT64_MAX - lastDelta) return -1;
		}
		basePos = base;
		endPos = (std::isfinite(end) && end > base) ? end
			: base + (double)kShardUnitsPerSecond * kShardUnitSeconds;
		firstPos = 0.0;
		lastPos = 0.0;
		ok = true;
		return 1;
	}

	// Visit every duration run in order, validating the RLE plane. The chart
	// store uses this to build its lazy run index with the decoder's own
	// validation rules.
	template <class Fn>
	bool forEachRun(Fn&& fn) const {
		if (!ok) return false;
		const uint8_t* p = dp;
		uint64_t runAt = 0;
		for (uint64_t ri = 0; ri < runCount; ++ri) {
			uint64_t len = 0;
			if (!getVar(p, dend, len) || len == 0
					|| len > (uint64_t)(n - runAt) || p >= dend) return false;
			const uint8_t id = *p++;
			if (id >= dc) return false;
			const double d = doubleOf(dictBits[id]);
			if (!std::isfinite(d) || d < 0.0) return false;
			if (!fn(runAt, len, d)) return false;
			runAt += len;
		}
		return runAt == n && p == dend;
	}

	// Stream all notes into a field target (the chart store's shared leaf
	// builder). No flat shard Note buffer is allocated. A target can opt in
	// to adaptive range threads with decodeThreadCap(); targets without that
	// method stay sequential.
	template <class Target>
	bool decodeTargetSequential(Target& out) {
		if (!ok || at != 0) return false;
		firstPos = posOfTick(tick);
		for (uint64_t ri = 0; ri < runCount; ++ri) {
			uint64_t len = 0;
			if (!getVar(dp, dend, len) || len == 0
					|| len > (uint64_t)(n - at) || dp >= dend) { ok = false; return false; }
			const uint8_t id = *dp++;
			if (id >= dc) { ok = false; return false; }
			const double d = doubleOf(dictBits[id]);
			if (!std::isfinite(d) || d < 0.0) { ok = false; return false; }
			++runsRead;
			for (uint64_t k = 0; k < len; ++k) {
				const double p = posOfTick(tick);
				out.setPos(at, p);
				out.setDur(at, d);
				out.setIdx(at, (uint32_t)idxIds[at]);
				out.setLane(at, (uint32_t)laneIds[at]);
				++at;
				if (at < n) tick += gap;
			}
		}
		if (at != n || dp != dend) { ok = false; return false; }
		lastPos = posOfTick(tick);
		runLeft = 0;
		return finish();
	}

	template <class Target>
	bool decodeTargetRange(Target& out, DecodeCursor& cur, size_t end) const {
		while (cur.at < end) {
			if (cur.runLeft == 0) {
				if (cur.runsRead >= runCount) return false;
				uint64_t len = 0;
				if (!getVar(cur.dp, dend, len) || len == 0
						|| len > (uint64_t)(n - cur.at) || cur.dp >= dend) return false;
				const uint8_t id = *cur.dp++;
				if (id >= dc) return false;
				const double d = doubleOf(dictBits[id]);
				if (!std::isfinite(d) || d < 0.0) return false;
				cur.runDur = d;
				cur.runLeft = len;
				++cur.runsRead;
			}
			uint64_t take = (uint64_t)(end - cur.at);
			if (take > cur.runLeft) take = cur.runLeft;
			const size_t stop = cur.at + (size_t)take;
			const double d = cur.runDur;
			size_t k = cur.at;
			for (; k + 1 < stop; k += 2) {
				double p0 = 0.0, p1 = 0.0;
				posOfTickPair(cur.tick, cur.tick + gap, p0, p1);
				out.setPos(k, p0);
				out.setDur(k, d);
				out.setIdx(k, (uint32_t)idxIds[k]);
				out.setLane(k, (uint32_t)laneIds[k]);
				out.setPos(k + 1, p1);
				out.setDur(k + 1, d);
				out.setIdx(k + 1, (uint32_t)idxIds[k + 1]);
				out.setLane(k + 1, (uint32_t)laneIds[k + 1]);
				if (k + 2 < n) { cur.tick += gap; cur.tick += gap; }
			}
			for (; k < stop; ++k) {
				out.setPos(k, posOfTick(cur.tick));
				out.setDur(k, d);
				out.setIdx(k, (uint32_t)idxIds[k]);
				out.setLane(k, (uint32_t)laneIds[k]);
				if (k + 1 < n) cur.tick += gap;
			}
			cur.at = stop;
			cur.runLeft -= take;
		}
		return true;
	}

	template <class Target>
	static void reportTargetWorkers(Target& out, int workers) {
		if constexpr (Fvc6HasTargetWorkerReport<Target>::value)
			out.decodeTargetWorkers(workers);
	}

	template <class Target>
	bool decodeTargetParallel(Target& out, int threads) {
		auto fallback = [&]() {
			const bool r = decodeTargetSequential(out);
			reportTargetWorkers(out, 1);
			return r;
		};
		if (threads <= 1) return fallback();
		const int T = decodeThreadsForNotes(n, threads);
		if (T <= 1) return fallback();
		const size_t maxNotes = decodeMaxNotesPerThread(n, T);
		std::vector<size_t> bounds((size_t)T + 1, 0);
		bounds[(size_t)T] = n;
		for (int t = 1; t < T; ++t)
			bounds[(size_t)t] = (size_t)t * maxNotes;
		for (int t = 1; t < T; ++t)
			if (bounds[(size_t)t] <= bounds[(size_t)t - 1]
					|| bounds[(size_t)t] >= n) return fallback();
		std::vector<DecodeCursor> cursors((size_t)T);
		cursors[0] = initialCursor();
		for (int t = 1; t < T; ++t) {
			cursors[(size_t)t] = cursors[(size_t)t - 1];
			if (!advanceCursorTo(cursors[(size_t)t], bounds[(size_t)t])) return fallback();
		}
		std::vector<char> okv((size_t)T, 1);
		auto runRange = [&](int t) {
			DecodeCursor c = cursors[(size_t)t];
			const size_t end = bounds[(size_t)t + 1];
			if (!decodeTargetRange(out, c, end) || c.at != end) {
				okv[(size_t)t] = 0;
				return;
			}
			if (t == T - 1
					&& (c.runsRead != runCount || c.runLeft != 0 || c.dp != dend))
				okv[(size_t)t] = 0;
		};
		std::vector<std::thread> ts;
		int spawned = 0;
		try { ts.reserve((size_t)(T - 1)); } catch (...) {}
		for (int t = 1; t < T; ++t) {
			try {
				ts.emplace_back([&, t]() { runRange(t); });
				++spawned;
			} catch (...) {
				break;
			}
		}
		runRange(0);
		for (std::thread& th : ts) th.join();
		for (int t = 1 + spawned; t < T; ++t) runRange(t);
		for (int t = 0; t < T; ++t) {
			if (!okv[(size_t)t]) { ok = false; return false; }
		}
		const uint64_t lastOff = (uint64_t)(n - 1) * (uint64_t)gap;
		firstPos = posOfTick(tick);
		lastPos = posOfTick(tick + (int64_t)lastOff);
		if (!positionsInBounds(firstPos, lastPos)) {
			ok = false;
			return false;
		}
		at = n;
		runsRead = runCount;
		runLeft = 0;
		dp = dend;
		this->tick = tick + (int64_t)lastOff;
		const bool finished = finish();
		reportTargetWorkers(out, 1 + spawned);
		return finished;
	}

	template <class Target>
	bool decodeTarget(Target& out) {
		if (!ok || at != 0) return false;
		int cap = 1;
		if constexpr (Fvc6HasTargetThreadCap<Target>::value) cap = out.decodeThreadCap();
		const int T = decodeThreadsForNotes(n, cap);
		if (T > 1) return decodeTargetParallel(out, T);
		const bool r = decodeTargetSequential(out);
		reportTargetWorkers(out, 1);
		return r;
	}

	// Fill up to `maxOut` notes into separate field arrays (compact leaf
	// layout), crossing duration-run boundaries as needed. Used by the
	// chart store to decode straight into leaves without a flat buffer.
	template <bool Stream>
	size_t decodeRangeImpl(double* posOut, double* durOut, uint32_t* idxOut, uint8_t* laneOut,
					 size_t maxOut) {
		if (!ok || maxOut == 0 || at >= n) return 0;
		const bool firstChunk = (at == 0);
		size_t out = 0;
		double firstP = 0.0, lastP = 0.0;
		bool haveP = false;
		while (out < maxOut && at < n) {
			if (runLeft == 0) {
				if (runsRead >= runCount) { ok = false; return out; }
				uint64_t len = 0;
				if (!getVar(dp, dend, len) || len == 0
						|| len > (uint64_t)(n - at) || dp >= dend) { ok = false; return out; }
				const uint8_t id = *dp++;
				if (id >= dc) { ok = false; return out; }
				const double d = doubleOf(dictBits[id]);
				if (!std::isfinite(d) || d < 0.0) { ok = false; return out; }
				runDur = d;
				runLeft = len;
				++runsRead;
			}
			uint64_t take = (uint64_t)(maxOut - out);
			if (take > runLeft) take = runLeft;
			const double d = runDur;
			const uint64_t dBits = bitsOf(d);
			size_t k = 0;
			if (at + take < n) {
				for (; k + 1 < (size_t)take; k += 2) {
					double p0 = 0.0, p1 = 0.0;
					posOfTickPair(tick, tick + gap, p0, p1);
					if (!haveP) { firstP = p0; haveP = true; }
					lastP = p1;
					const uint32_t i0 = idxIds[at + k];
					const uint32_t i1 = idxIds[at + k + 1];
					const uint8_t l0 = laneIds[at + k];
					const uint8_t l1 = laneIds[at + k + 1];
#if defined(FVC6_HAVE_SSE2)
					if constexpr (Stream) {
						_mm_stream_si64(reinterpret_cast<long long*>(posOut + out + k), (long long)bitsOf(p0));
						_mm_stream_si64(reinterpret_cast<long long*>(posOut + out + k + 1), (long long)bitsOf(p1));
						_mm_stream_si64(reinterpret_cast<long long*>(durOut + out + k), (long long)dBits);
						_mm_stream_si64(reinterpret_cast<long long*>(durOut + out + k + 1), (long long)dBits);
						_mm_stream_si32(reinterpret_cast<int*>(idxOut + out + k), (int)i0);
						_mm_stream_si32(reinterpret_cast<int*>(idxOut + out + k + 1), (int)i1);
					} else
#endif
					{
						posOut[out + k] = p0;
						posOut[out + k + 1] = p1;
						durOut[out + k] = d;
						durOut[out + k + 1] = d;
						idxOut[out + k] = i0;
						idxOut[out + k + 1] = i1;
					}
					laneOut[out + k] = l0;
					laneOut[out + k + 1] = l1;
					tick += gap;
					tick += gap;
				}
			}
			for (; k < (size_t)take; ++k) {
				const double p = posOfTick(tick);
				if (!haveP) { firstP = p; haveP = true; }
				lastP = p;
				const uint32_t iv = idxIds[at + k];
				const uint8_t lv = laneIds[at + k];
#if defined(FVC6_HAVE_SSE2)
				if constexpr (Stream) {
					_mm_stream_si64(reinterpret_cast<long long*>(posOut + out + k), (long long)bitsOf(p));
					_mm_stream_si64(reinterpret_cast<long long*>(durOut + out + k), (long long)dBits);
					_mm_stream_si32(reinterpret_cast<int*>(idxOut + out + k), (int)iv);
				} else
#endif
				{
					posOut[out + k] = p;
					durOut[out + k] = d;
					idxOut[out + k] = iv;
				}
				laneOut[out + k] = lv;
				if (at + k + 1 < n) tick += gap;
			}
			out += (size_t)take;
			at += take;
			runLeft -= take;
		}
		if (out > 0) {
			if (firstChunk) firstPos = firstP;
			lastPos = lastP;
		}
		return out;
	}

	size_t decodeRange(double* posOut, double* durOut, uint32_t* idxOut, uint8_t* laneOut,
					 size_t maxOut) {
		return decodeRangeImpl<false>(posOut, durOut, idxOut, laneOut, maxOut);
	}

	// Streaming-store variant for cold leaf materialization. The caller must
	// issue _mm_sfence() before reading the arrays.
	size_t decodeRangeStream(double* posOut, double* durOut, uint32_t* idxOut, uint8_t* laneOut,
					 size_t maxOut) {
		return decodeRangeImpl<true>(posOut, durOut, idxOut, laneOut, maxOut);
	}

	DecodeCursor initialCursor() const {
		DecodeCursor c;
		c.dp = dp;
		c.at = 0;
		c.tick = tick;
		return c;
	}

	// Advance a cursor from its current note to `split`, validating each run
	// header once. Several callers can chain this to build all worker
	// cursors in one pass over the duration runs.
	bool advanceCursorTo(DecodeCursor& c, size_t split) const {
		if (c.at > split) return false;
		while (c.at < split) {
			if (c.runLeft == 0) {
				if (c.runsRead >= runCount) return false;
				uint64_t len = 0;
				if (!getVar(c.dp, dend, len) || len == 0
						|| len > (uint64_t)(n - c.at) || c.dp >= dend) return false;
				const uint8_t id = *c.dp++;
				if (id >= dc) return false;
				const double d = doubleOf(dictBits[id]);
				if (!std::isfinite(d) || d < 0.0) return false;
				c.runDur = d;
				c.runLeft = len;
				++c.runsRead;
			}
			const uint64_t need = (uint64_t)(split - c.at);
			const uint64_t take = need < c.runLeft ? need : c.runLeft;
			c.at += (size_t)take;
			c.runLeft -= take;
			if (c.runLeft == 0) c.runDur = 0.0;
		}
		c.tick = tick + (int64_t)((uint64_t)split * (uint64_t)gap);
		return true;
	}

	template <bool Stream>
	inline void emitScalar(Note& q, size_t pos, uint64_t posBits, uint64_t durBits,
			double d) const {
#if defined(FVC6_HAVE_SSE2)
		if constexpr (Stream) {
			const uint64_t tail = (uint64_t)idxIds[pos]
				| ((uint64_t)(typeKind | laneIds[pos]) << 32);
			_mm_stream_si64(reinterpret_cast<long long*>(&q.pos), (long long)posBits);
			_mm_stream_si64(reinterpret_cast<long long*>(&q.dur), (long long)durBits);
			_mm_stream_si64(reinterpret_cast<long long*>(&q.idx), (long long)tail);
		} else
#endif
		{
			q.pos = doubleOf(posBits);
			q.dur = d;
			q.idx = idxIds[pos];
			q.kindLo = typeKind | laneIds[pos];
		}
	}

	// Emit notes [cur.at, end) into a dense Note array. One routine serves
	// both the single-thread and the split-range parallel path.
	template <bool Stream>
	bool decodeChunk(Note* dst, size_t end, DecodeCursor& cur) const {
		while (cur.at < end) {
			if (cur.runLeft == 0) {
				if (cur.runsRead >= runCount) return false;
				uint64_t len = 0;
				if (!getVar(cur.dp, dend, len) || len == 0
						|| len > (uint64_t)(n - cur.at) || cur.dp >= dend) return false;
				const uint8_t id = *cur.dp++;
				if (id >= dc) return false;
				const double d = doubleOf(dictBits[id]);
				if (!std::isfinite(d) || d < 0.0) return false;
				cur.runDur = d;
				cur.runLeft = len;
				++cur.runsRead;
			}
			uint64_t take = (uint64_t)(end - cur.at);
			if (take > cur.runLeft) take = cur.runLeft;
			const size_t stopAt = cur.at + (size_t)take;
			const double d = cur.runDur;
			const uint64_t dBits = bitsOf(d);
			size_t k = cur.at;
			for (; k + 1 < stopAt; k += 2) {
				uint64_t b0 = 0, b1 = 0;
				posBitsOfTickPair(cur.tick, cur.tick + gap, b0, b1);
#if defined(FVC6_HAVE_SSE2)
				if constexpr (Stream) {
					emitScalar<true>(dst[k], k, b0, dBits, d);
					emitScalar<true>(dst[k + 1], k + 1, b1, dBits, d);
				} else
#endif
				{
					Note& q0 = dst[k];
					Note& q1 = dst[k + 1];
					q0.pos = doubleOf(b0);
					q0.dur = d;
					q0.idx = idxIds[k];
					q0.kindLo = typeKind | laneIds[k];
					q1.pos = doubleOf(b1);
					q1.dur = d;
					q1.idx = idxIds[k + 1];
					q1.kindLo = typeKind | laneIds[k + 1];
				}
				// Never step past the shard's last tick (its position is the
				// packed-format bound check and could overflow int64).
				if (k + 2 < n) {
					cur.tick += gap;
					cur.tick += gap;
				}
			}
			for (; k < stopAt; ++k) {
				emitScalar<Stream>(dst[k], k, bitsOf(posOfTick(cur.tick)), dBits, d);
				if (k + 1 < n) cur.tick += gap;
			}
			cur.at = stopAt;
			cur.runLeft -= take;
		}
#if defined(FVC6_HAVE_SSE2)
		if constexpr (Stream) _mm_sfence();
#endif
		return true;
	}

	template <bool Stream>
	bool decodeAllImpl(Note* dst) {
		DecodeCursor c = initialCursor();
		if (!decodeChunk<Stream>(dst, n, c) || c.at != n || c.runsRead != runCount
				|| c.runLeft != 0 || c.dp != dend) {
			ok = false;
			return false;
		}
		const uint64_t lastOff = (uint64_t)(n - 1) * (uint64_t)gap;
		firstPos = posOfTick(tick);
		lastPos = posOfTick(tick + (int64_t)lastOff);
		if (!positionsInBounds(firstPos, lastPos)) {
			ok = false;
			return false;
		}
		at = n;
		runsRead = runCount;
		runLeft = 0;
		dp = dend;
		this->tick = tick + (int64_t)lastOff;
		return true;
	}

	// Split a large dense shard into contiguous note ranges decoded on
	// separate threads. Each worker gets at most maxNotesPerThread notes so
	// the current shard frame slice stays balanced. Output bytes are
	// identical to decodeAllImpl.
	bool decodeAllParallel(Note* dst, int threads) {
		const int T = decodeThreadsForNotes(n, threads);
		if (T <= 1) return decodeAllImpl<true>(dst);
		const size_t maxNotes = decodeMaxNotesPerThread(n, T);
		std::vector<size_t> bounds((size_t)T + 1, 0);
		bounds[(size_t)T] = n;
		for (int t = 1; t < T; ++t)
			bounds[(size_t)t] = (size_t)t * maxNotes;
		for (int t = 1; t < T; ++t)
			if (bounds[(size_t)t] <= bounds[(size_t)t - 1]
					|| bounds[(size_t)t] >= n) return decodeAllImpl<true>(dst);
		std::vector<DecodeCursor> cursors((size_t)T);
		cursors[0] = initialCursor();
		for (int t = 1; t < T; ++t) {
			cursors[(size_t)t] = cursors[(size_t)t - 1];
			if (!advanceCursorTo(cursors[(size_t)t], bounds[(size_t)t]))
				return decodeAllImpl<true>(dst);
		}
		std::vector<char> okv((size_t)T, 1);
		auto runRange = [&](int t) {
			const size_t end = bounds[(size_t)t + 1];
			DecodeCursor c = cursors[(size_t)t];
			if (!decodeChunk<true>(dst, end, c) || c.at != end) {
				okv[(size_t)t] = 0;
				return;
			}
			if (t == T - 1
					&& (c.runsRead != runCount || c.runLeft != 0 || c.dp != dend))
				okv[(size_t)t] = 0;
		};
		std::vector<std::thread> ts;
		int spawned = 0;
		try { ts.reserve((size_t)(T - 1)); } catch (...) {}
		for (int t = 1; t < T; ++t) {
			try {
				ts.emplace_back([&, t]() { runRange(t); });
				++spawned;
			} catch (...) {
				break;
			}
		}
		runRange(0);
		for (std::thread& th : ts) th.join();
		for (int t = 1 + spawned; t < T; ++t) runRange(t);
		for (int t = 0; t < T; ++t) {
			if (!okv[(size_t)t]) {
				ok = false;
				return false;
			}
		}
		const uint64_t lastOff = (uint64_t)(n - 1) * (uint64_t)gap;
		firstPos = posOfTick(tick);
		lastPos = posOfTick(tick + (int64_t)lastOff);
		if (!positionsInBounds(firstPos, lastPos)) {
			ok = false;
			return false;
		}
		at = n;
		runsRead = runCount;
		runLeft = 0;
		dp = dend;
		this->tick = tick + (int64_t)lastOff;
		return true;
	}

	bool decodeAll(Note* dst) {
		if (!ok || at != 0) return false;
		const int threads = decodeThreadsForNotes(n);
		if (threads > 1) return decodeAllParallel(dst, threads);
#if defined(FVC6_HAVE_SSE2)
		if (n >= (4u * 1024u * 1024u / sizeof(Note))) return decodeAllImpl<true>(dst);
#endif
		return decodeAllImpl<false>(dst);
	}

	bool finish() const {
		if (!ok || at != n || runsRead != runCount || runLeft != 0) return false;
		if (dp != dend) return false;
		return positionsInBounds(firstPos, lastPos);
	}
};

// Initialise FusedShardDecoder from a parsed shard record, applying the
// same layout checks as the general file-shard decoder.
static inline int initFusedFileShard(const ParsedFileShardRecord& r, double basePos,
									 FusedShardDecoder& dec, DecodeScratch* scratch = nullptr,
									 int maxThreads = 0) {
	const size_t n = r.noteCount;
	if (n < 2) return 0;
	const FileShardMeta& m = r.meta;
	if (m.flags != (uint8_t)(kFlagPosRow | kFlagPosTick) || m.constMask != 0x02u) return 0;
	if (!std::isfinite(basePos) || m.scaleExp < 0 || m.scaleExp > 62) return 0;
	const uint8_t* const body = r.body;
	const size_t bytes = r.bodyBytes;
	const size_t metaBytes = constMetaBytes(m.constMask);
	if (metaBytes > bytes) return 0;
	if (m.posBytes == 0 || m.durBytes == 0 || m.idxBytes == 0 || m.laneBytes == 0
			|| m.typeBytes != 0) return 0;
	if ((uint64_t)metaBytes + (uint64_t)m.posBytes + m.durBytes + m.idxBytes + m.laneBytes
			!= (uint64_t)bytes) return 0;
	const uint32_t cType = (uint32_t)body[0] | ((uint32_t)body[1] << 8)
		| ((uint32_t)body[2] << 16);
	const uint8_t* ps = body + metaBytes;
	const uint8_t* ds = ps + m.posBytes;
	const uint8_t* is = ds + m.durBytes;
	const uint8_t* ls = is + m.idxBytes;
	const double endPos = (m.endPos > basePos) ? m.endPos
		: basePos + (double)(m.spanUnits >= kShardUnitsMin ? m.spanUnits : kShardUnitsPerSecond)
			* kShardUnitSeconds;
	return dec.initProfile(ps, m.posBytes, ds, m.durBytes, is, m.idxBytes,
		ls, m.laneBytes, n, cType, basePos, scratch, endPos, maxThreads);
}

// Decode a file shard record into any field target (FlatNoteTarget for the
// public dense API, or the chart store's leaf builder for direct-to-leaf
// streaming without a full shard Note buffer).
template <class Target>
static inline bool decodeFileShardBodyIntoTarget(const ParsedFileShardRecord& r, double basePos,
									 const uint64_t* globalDur, size_t globalDurCount, Target& out,
									 DecodeScratch* scratch = nullptr) {
	if (r.noteCount == 0 || r.noteCount > (uint64_t)(SIZE_MAX / sizeof(Note))) return false;
	const size_t n = (size_t)r.noteCount;
	if (n == 0) return false;
	const FileShardMeta& m = r.meta;
	if (m.flags & ~(uint8_t)(kFlagPosEscapes | kFlagPosRaw | kFlagDurRaw | kFlagShardRaw | kFlagPosRow | kFlagPosTick)) return false;
	if ((m.flags & kFlagPosRaw) && (m.flags & (kFlagPosRow | kFlagPosTick))) return false;
	if ((m.flags & kFlagPosTick) && !(m.flags & kFlagPosRow)) return false;
	if (m.constMask & ~(uint8_t)0x0F) return false;
	if (!std::isfinite(basePos)) return false;
	const double endPos = (m.endPos > basePos) ? m.endPos
		: basePos + (double)(m.spanUnits >= kShardUnitsMin ? m.spanUnits : kShardUnitsPerSecond)
			* kShardUnitSeconds;
	if (!std::isfinite(endPos) || !(endPos > basePos)) return false;
	if (m.flags & kFlagShardRaw) {
		if (m.flags != kFlagShardRaw || m.constMask != 0 || !r.body) return false;
		if ((uint64_t)n * sizeof(Note) != (uint64_t)r.bodyBytes) return false;
		if (!out.configure(n, 0, 0, 0, 0, 0.0)) return false;
		Note prev{};
		for (size_t i = 0; i < n; ++i) {
			Note q;
			std::memcpy(&q, r.body + i * sizeof(Note), sizeof(Note));
			if (!validNote(q)) return false;
			if (i && q.pos < prev.pos) return false;
			if (!(q.pos >= basePos && q.pos < endPos)) return false;
			prev = q;
			out.setPos(i, q.pos);
			out.setDur(i, q.dur);
			out.setIdx(i, q.idx);
			out.setLane(i, laneOf(q));
			out.setType(i, typeOf(q));
		}
		return true;
	}
	if (m.scaleExp < 0 || m.scaleExp > 62) return false;
	const uint8_t* const body = r.body;
	const size_t bytes = r.bodyBytes;
	if (!body) return false;
	const size_t metaBytes = constMetaBytes(m.constMask);
	if (metaBytes > bytes) return false;
	uint32_t cIdx = 0, cType = 0, cLane = 0;
	uint64_t cDur = 0;
	{
		size_t mo = 0;
		if (m.constMask & 1u) { std::memcpy(&cIdx, body + mo, 4); mo += 4; }
		if (m.constMask & 2u) {
			cType = (uint32_t)body[mo] | ((uint32_t)body[mo + 1] << 8) | ((uint32_t)body[mo + 2] << 16);
			mo += 3;
		}
		if (m.constMask & 4u) { cLane = body[mo]; mo += 1; }
		if (m.constMask & 8u) { std::memcpy(&cDur, body + mo, 8); mo += 8; }
	}
	const uint64_t sizes[5] = { m.posBytes, m.durBytes, m.idxBytes, m.laneBytes, m.typeBytes };
	const uint8_t constBits[5] = { 0, 8, 1, 4, 2 };
	uint64_t planeSum = 0;
	for (int i = 0; i < 5; ++i) {
		if (constBits[i] && (m.constMask & constBits[i])) {
			if (sizes[i] != 0) return false;
		}
		else if (sizes[i] == 0) return false;
		planeSum += sizes[i];
	}
	if (planeSum != bytes - metaBytes) return false;
	const uint8_t* ps = body + metaBytes;
	const uint8_t* ds = ps + m.posBytes;
	const uint8_t* is = ds + m.durBytes;
	const uint8_t* ls = is + m.idxBytes;
	const uint8_t* ts = ls + m.laneBytes;
	if (m.flags == (uint8_t)(kFlagPosRow | kFlagPosTick) && m.constMask == 0x02u) {
		FusedShardDecoder fused;
		const int fs = fused.initProfile(ps, (size_t)m.posBytes, ds, (size_t)m.durBytes,
				is, (size_t)m.idxBytes, ls, (size_t)m.laneBytes, n, cType, basePos, scratch, endPos);
		if (fs < 0) return false;
		if (fs > 0) {
			if (Note* flat = out.flatNotePtr()) return fused.decodeAll(flat);
			if (!out.configure(n, m.constMask, cIdx, cType, cLane, doubleOf(cDur))) return false;
			return fused.decodeTarget(out);
		}
	}
	if (!out.configure(n, m.constMask, cIdx, cType, cLane, doubleOf(cDur))) return false;
	if (!decodePosIntoTarget(ps, (size_t)m.posBytes, n, m.scaleExp, m.flags, basePos, out)) return false;
	{
		const double firstPos = out.getPos(0);
		const double lastPos = out.getPos(n - 1);
		if (!std::isfinite(firstPos) || !std::isfinite(lastPos)) return false;
		if (firstPos < basePos || lastPos < basePos || firstPos >= endPos || lastPos >= endPos) return false;
	}
	if (!decodeDurIntoTarget(ds, m.durBytes, n, cDur, (m.constMask & 8u) != 0,
							 (m.flags & kFlagDurRaw) != 0, globalDur, globalDurCount, out)) return false;
	if (m.constMask & 1u) out.fillConstIdx(n, cIdx);
	else if (!decodePlaneIntoTarget<0>(is, m.idxBytes, n, out, 4)) return false;
	if (m.constMask & 4u) out.fillConstLane(n, cLane);
	else if (!decodePlaneIntoTarget<1>(ls, m.laneBytes, n, out, 1)) return false;
	if (m.constMask & 2u) out.fillConstType(n, cType);
	else if (!decodePlaneIntoTarget<2>(ts, m.typeBytes, n, out, 3)) return false;
	return true;
}

static inline bool decodeFileShardBodyTo(const ParsedFileShardRecord& r, double basePos,
									 const uint64_t* globalDur, size_t globalDurCount, Note* dst,
									 DecodeScratch* scratch = nullptr) {
	if (!dst) return false;
	FlatNoteTarget target{ dst };
	try {
		return decodeFileShardBodyIntoTarget(r, basePos, globalDur, globalDurCount, target, scratch);
	} catch (...) {
		return false;
	}
}

static inline bool decodeFileShardBody(const ParsedFileShardRecord& r, double basePos,
								   const uint64_t* globalDur, size_t globalDurCount,
								   std::vector<Note>& out) {
	out.clear();
	if (r.noteCount == 0 || r.noteCount > (uint64_t)(SIZE_MAX / sizeof(Note))) return false;
	try {
		out.resize((size_t)r.noteCount);
	} catch (...) {
		out.clear();
		return false;
	}
	if (!decodeFileShardBodyTo(r, basePos, globalDur, globalDurCount, out.data())) {
		out.clear();
		return false;
	}
	return true;
}

// Decode a validated shard record straight into `out` and keep only notes
// whose floor(pos) is secStart. Positions are sorted, so the matching notes
// are one contiguous range. The range moves to the end of the previous output
// in place; no temporary shard vector or per-note copy is made.
static inline bool decodeFileShardBodyFilterSecond(const ParsedFileShardRecord& r, double basePos,
										 const uint64_t* globalDur, size_t globalDurCount,
										 double secStart, std::vector<Note>& out,
										 DecodeScratch* scratch = nullptr) {
	if (r.noteCount == 0 || r.noteCount > (uint64_t)(SIZE_MAX / sizeof(Note))) return false;
	const size_t n = (size_t)r.noteCount;
	if (out.size() > SIZE_MAX - n) return false;
	const size_t oldSize = out.size();
	try {
		out.resize(oldSize + n);
	} catch (...) {
		return false;
	}
	if (!decodeFileShardBodyTo(r, basePos, globalDur, globalDurCount, out.data() + oldSize, scratch)) {
		out.resize(oldSize);
		return false;
	}
	const Note* notes = out.data() + oldSize;
	size_t lo = 0, hi = n;
	while (lo < hi) {
		const size_t mid = lo + (hi - lo) / 2;
		if (std::floor(notes[mid].pos) < secStart) lo = mid + 1;
		else hi = mid;
	}
	const size_t first = lo;
	hi = n;
	while (lo < hi) {
		const size_t mid = lo + (hi - lo) / 2;
		if (std::floor(notes[mid].pos) <= secStart) lo = mid + 1;
		else hi = mid;
	}
	const size_t last = lo;
	const size_t count = last - first;
	if (count == 0) {
		out.resize(oldSize);
		return true;
	}
	if (first != 0) std::memmove(out.data() + oldSize, notes + first, count * sizeof(Note));
	out.resize(oldSize + count);
	return true;
}

static inline bool decodeFileShard(const uint8_t* payload, size_t bytes, const DirEntry& e,
								   std::vector<Note>& out) {
	out.clear();
	if (!payload || (uint64_t)bytes != e.compressedBytes) return false;
	ParsedFileShardRecord rec;
	if (e.recordVersion == kLegacyFileVersion) {
		if (!parseFileShardRecordV9(payload, bytes, rec)) return false;
		rec.meta.basePos = e.basePos();
		rec.meta.endPos = e.endPos();
	} else {
		if (!parseFileShardRecord(payload, bytes, rec)) return false;
	}
	if (rec.meta.recordBytes != bytes) return false;
	if (rec.meta.basePos != e.basePos() || rec.meta.endPos != e.endPos()
		|| rec.meta.spanUnits != e.spanUnits) return false;
	if (rec.noteCount != e.noteCount || rec.meta.flags != e.flags
		|| rec.meta.constMask != e.constMask || rec.meta.scaleExp != e.scaleExp
		|| rec.meta.posBytes != e.posBytes || rec.meta.durBytes != e.durBytes
		|| rec.meta.idxBytes != e.idxBytes || rec.meta.laneBytes != e.laneBytes
		|| rec.meta.typeBytes != e.typeBytes || rec.meta.payloadHash != e.payloadHash
		|| rec.meta.spanUnits != e.spanUnits) return false;
	return decodeFileShardBody(rec, e.basePos(), e.globalDurBits, (size_t)e.globalDurCount, out);
}

// Decode a shard record directly at its literal absolute file offset. The
// caller supplies the shard base (v9 fixed 1 s bucket or v10 record base).
// The small global duration block is read from the header's dataOffset.
static inline bool decodeFileShardAt(const uint8_t* data, size_t size, uint64_t offset,
								 double basePos, std::vector<Note>& out, DirEntry* info = nullptr) {
	out.clear();
	if (!data || offset >= (uint64_t)size || size < sizeof(FileHeader)) return false;
	FileHeader fh;
	std::memcpy(&fh, data, sizeof(fh));
	if (std::memcmp(fh.magic, "FVC6", 4) != 0
		|| (fh.ver != kFileVersion && fh.ver != kLegacyFileVersion)
		|| fh.headerBytes != sizeof(FileHeader) || fh.flags != 0
		|| fh.dirOffset != sizeof(FileHeader) || fh.dataOffset < sizeof(FileHeader)
		|| fh.dataOffset > fh.fileBytes || fh.fileBytes != size) return false;
	std::vector<uint64_t> gdur;
	uint64_t gbytes = 0;
	if (!parseGlobalDurBlock(data, size, fh, gdur, gbytes)) return false;
	ParsedFileShardRecord rec;
	if (fh.ver == kLegacyFileVersion) {
		if (!parseFileShardRecordV9(data + (size_t)offset, size - (size_t)offset, rec)) return false;
		rec.meta.basePos = basePos;
		rec.meta.spanUnits = (uint8_t)kShardUnitsPerSecond;
		rec.meta.endPos = basePos + (double)rec.meta.spanUnits * kShardUnitSeconds;
	} else {
		if (!parseFileShardRecord(data + (size_t)offset, size - (size_t)offset, rec)) return false;
		if (rec.meta.basePos != basePos) return false;
	}
	if (doubleOf(bitsOf(basePos)) != basePos) return false;
	if (!decodeFileShardBody(rec, basePos, gdur.empty() ? nullptr : gdur.data(), gdur.size(), out)) return false;
	if (info) {
		DirEntry e{};
		e.firstPosBits = bitsOf(rec.meta.basePos);
		e.dataOffset = offset;
		e.spanUnits = rec.meta.spanUnits;
		e.recordVersion = fh.ver;
		e.compressedBytes = rec.meta.recordBytes;
		e.noteCount = rec.noteCount;
		e.scaleExp = rec.meta.scaleExp;
		e.constMask = rec.meta.constMask;
		e.flags = rec.meta.flags;
		e.posBytes = rec.meta.posBytes;
		e.durBytes = rec.meta.durBytes;
		e.idxBytes = rec.meta.idxBytes;
		e.laneBytes = rec.meta.laneBytes;
		e.typeBytes = rec.meta.typeBytes;
		e.payloadHash = rec.meta.payloadHash;
		*info = e;
	}
	return true;
}

// Fast seek: read the literal file offset from the binary seek table for
// pos's 1-second bucket. No directory parse is needed. Returns false only
// when the header is invalid or the second is outside the table; a valid
// empty second returns true with outOffset = 0.
static inline bool findSeekOffsetForTime(const uint8_t* data, size_t size, double pos, uint64_t& outOffset) {
	outOffset = 0;
	if (!data || size < sizeof(FileHeader)) return false;
	FileHeader h;
	std::memcpy(&h, data, sizeof(h));
	if (std::memcmp(h.magic, "FVC6", 4) != 0
		|| (h.ver != kFileVersion && h.ver != kLegacyFileVersion)
		|| h.headerBytes != sizeof(FileHeader) || h.flags != 0
		|| h.dirOffset != sizeof(FileHeader)) return false;
	if (h.dataOffset < sizeof(FileHeader) || h.dataOffset > h.fileBytes
		|| h.fileBytes != (uint64_t)size) return false;
	const uint32_t entrySize = h.ver == kLegacyFileVersion ? 4u : 8u;
	if (((h.dataOffset - sizeof(FileHeader)) % entrySize) != 0) return false;
	const uint64_t seekCount = (h.dataOffset - sizeof(FileHeader)) / entrySize;
	if (seekCount == 0) return false;
	int64_t baseSecond = 0;
	std::memcpy(&baseSecond, &h.reserved, 8);
	int64_t sec = 0;
	if (!secondOfPos(pos, sec) || sec < baseSecond) return false;
	const uint64_t b = (uint64_t)(sec - baseSecond);
	if (b >= seekCount) return false;
	const uint64_t off = entrySize == 4u
		? (uint64_t)readLE32(data + sizeof(FileHeader) + (size_t)b * 4u)
		: readLE64(data + sizeof(FileHeader) + (size_t)b * 8u);
	if (off != 0 && (off < h.dataOffset || off >= (uint64_t)size)) return false;
	outOffset = off;
	return true;
}

static inline bool decodeFileShardAtTime(const uint8_t* data, size_t size, double pos,
									 std::vector<Note>& out) {
	out.clear();
	uint64_t off = 0;
	if (!findSeekOffsetForTime(data, size, pos, off)) return false;
	if (off == 0) return true;
	int64_t sec = 0;
	if (!secondOfPos(pos, sec)) return false;
	FileHeader fh;
	std::memcpy(&fh, data, sizeof(fh));
	if (fh.ver != kFileVersion && fh.ver != kLegacyFileVersion) return false;
	std::vector<uint64_t> gdur;
	uint64_t gbytes = 0;
	if (!parseGlobalDurBlock(data, size, fh, gdur, gbytes)) return false;
	const uint64_t* gp = gdur.empty() ? nullptr : gdur.data();
	const double secStart = (double)sec;
	static thread_local DecodeScratch seekScratch;
	if (fh.ver == kLegacyFileVersion) {
		if (off >= (uint64_t)size) return false;
		ParsedFileShardRecord rec;
		if (!parseFileShardRecordV9(data + (size_t)off, size - (size_t)off, rec)) return false;
		rec.meta.basePos = secStart;
		rec.meta.spanUnits = (uint8_t)kShardUnitsPerSecond;
		rec.meta.endPos = secStart + (double)rec.meta.spanUnits * kShardUnitSeconds;
		if (doubleOf(bitsOf(secStart)) != secStart) return false;
		return decodeFileShardBodyFilterSecond(rec, secStart, gp, gdur.size(), secStart, out,
			&seekScratch);
	}
	const double secEnd = secStart + 1.0;
	uint64_t at = off;
	while (at < (uint64_t)size) {
		ParsedFileShardRecord rec;
		if (!parseFileShardRecord(data + (size_t)at, size - (size_t)at, rec)) return false;
		if (rec.meta.basePos >= secEnd) break;
		if (rec.meta.endPos > secStart) {
			if (!decodeFileShardBodyFilterSecond(rec, rec.meta.basePos, gp, gdur.size(),
					secStart, out, &seekScratch)) return false;
		}
		if (rec.meta.endPos >= secEnd) break;
		if (rec.meta.recordBytes == 0 || rec.meta.recordBytes > (uint64_t)size - at) return false;
		at += rec.meta.recordBytes;
	}
	return true;
}
// ============================================================
// Range decode compatibility (no per-shard checkpoint tables on disk)
// ============================================================
static inline bool decodeFileShardRange(const uint8_t* payload, size_t bytes, const DirEntry& e,
		uint64_t firstNote, uint64_t count, std::vector<Note>& out) {
	out.clear();
	std::vector<Note> all;
	if (!decodeFileShard(payload, bytes, e, all)) return false;
	const uint64_t n = all.size();
	if (firstNote > n || count > n - firstNote) return false;
	if (count == 0) return true;
	out.assign(all.begin() + (ptrdiff_t)firstNote, all.begin() + (ptrdiff_t)(firstNote + count));
	return true;
}

// ============================================================
// Adaptive shard planning
//
// Shards sit on a 1/8 s grid with spans of 1..32 units (0.125..4 s).
// Repetitive sections are measured on the grid. A shorter repeated span
// is kept when the section ends inside the 4 s window; when notes continue,
// longer spans measured smaller on ordinary and heterogeneous charts.
// Density caps shrink very dense sections to short spans where that pays.
// ============================================================
struct ShardSpan {
	size_t begin;
	size_t count;
	double basePos;
	uint8_t spanUnits;
};

static inline size_t lowerBoundPos(const Note* notes, size_t n, size_t begin, double pos) {
	size_t lo = begin, hi = n;
	while (lo < hi) {
		const size_t mid = lo + (hi - lo) / 2;
		if (notes[mid].pos < pos) lo = mid + 1;
		else hi = mid;
	}
	return lo;
}

static inline double shardGridFloor(double pos, double unit) {
	return std::floor(pos / unit) * unit;
}

static inline uint8_t repeatedSectionUnits(const Note* notes, size_t n, size_t i, double base) {
	// Look at up to 4 s of rows, measure how long a gap pattern repeats,
	// and return a 1-4 s span covering the repeated section. Sections with
	// no repeated gap pattern keep the 4 s maximum (longer shards measure
	// smaller on ordinary charts; encodeFile caps note density separately).
	const double unit = kShardUnitSeconds;
	const double end4 = base + (double)(kShardUnitsLongMax + 1) * unit;
	const size_t lim = lowerBoundPos(notes, n, i, end4);
	if (lim <= i + 2) return 0;
	std::vector<int64_t> rows;
	rows.reserve(lim - i);
	for (size_t k = i; k < lim;) {
		int64_t t = 0;
		if (!tickOfPos(notes[k].pos, t)) return 0;
		if (rows.empty() || rows.back() != t) rows.push_back(t);
		const size_t k0 = k++;
		while (k < lim && bitsOf(notes[k].pos) == bitsOf(notes[k0].pos)) ++k;
	}
	if (rows.size() < 3) return 0;
	std::vector<int64_t> gaps(rows.size() - 1);
	for (size_t k = 1; k < rows.size(); ++k) gaps[k - 1] = rows[k] - rows[k - 1];
	// Precompute the per-gap rounding tolerance once. The inner lag scan
	// otherwise divides every reference gap by 1000 on every comparison.
	std::vector<int64_t> gapTol(gaps.size());
	for (size_t k = 0; k < gaps.size(); ++k) {
		const int64_t t = gaps[k] / 1000;
		gapTol[k] = t > 2 ? t : 2;
	}
	uint8_t bestUnits = 0;
	uint64_t bestTicks = 0;
	const size_t maxLag = std::min<size_t>(gaps.size() / 2, 128);
	for (size_t lag = 1; lag <= maxLag; ++lag) {
		// Tolerate rare tick-rounding mismatches so a long repeating
		// pattern is not cut short by one off-by-one gap.
		size_t k = lag, matches = 0, lastEnd = lag;
		while (k < gaps.size()) {
			const int64_t ref = gaps[k - lag];
			const int64_t cur = gaps[k];
			if (cur == ref) { ++matches; lastEnd = k + 1; }
			else {
				const int64_t diff = cur > ref ? cur - ref : ref - cur;
				if (diff > gapTol[k - lag]) break;
			}
			++k;
		}
		if (matches < 3 || lastEnd < lag + 2) continue;
		const int64_t spanTicks = rows[lastEnd] - rows[0];
		if (spanTicks <= 0 || (uint64_t)spanTicks <= bestTicks) continue;
		bestTicks = (uint64_t)spanTicks;
		const double sec = (double)spanTicks * 1e-13;
		int units = (int)std::ceil(sec / unit);
		if (units < (int)kShardUnitsLongMin) units = (int)kShardUnitsLongMin;
		if (units > (int)kShardUnitsLongMax) units = (int)kShardUnitsLongMax;
		bestUnits = (uint8_t)units;
		// No later lag can extend past the full section, and the maximum
		// span is already final. Subtle tie order cannot change the result.
		if (bestUnits == (uint8_t)kShardUnitsLongMax
				|| (uint64_t)spanTicks == (uint64_t)(rows.back() - rows[0])) break;
	}
	return bestUnits;
}

static inline std::vector<ShardSpan> planShards(const Note* notes, size_t n) {
	// Maximum notes in one shard before splitting finer. Dense charts cut
	// entropy when a shard gets very large (200k notes over 2 s measured
	// smaller at 0.5 s than at 2 s); ordinary charts stay far below this.
	static constexpr uint64_t kPlanMaxShardNotes = 50000;
	std::vector<ShardSpan> spans;
	size_t i = 0;
	while (i < n) {
		const double unit = kShardUnitSeconds;
		const double base = shardGridFloor(notes[i].pos, unit);
		uint8_t units = repeatedSectionUnits(notes, n, i, base);
		// No repeated gap pattern: keep the 4 s maximum (longer shards
		// measured smaller on ordinary and irregular charts). The short-gap
		// rule was measured harmful: sections with gaps over 10 ms were
		// 2-8x larger at 0.125-0.5 s, so it was rolled back. Short shards
		// remain in use only where the density cap below proves they pay.
		if (units == 0) units = (uint8_t)kShardUnitsLongMax;
		// A shorter repeated span is kept only when the repeated section
		// ends inside the 4 s window (no notes follow before the window
		// end). When notes continue, the 4 s span measured smaller on
		// ordinary and heterogeneous charts, so the longer span wins.
		if (units < (uint8_t)kShardUnitsLongMax) {
			const double endCand = base + (double)units * unit;
			const double endLong = base + (double)kShardUnitsLongMax * unit;
			if (lowerBoundPos(notes, n, i, endLong) > lowerBoundPos(notes, n, i, endCand))
				units = (uint8_t)kShardUnitsLongMax;
		}
		// Shrink the span if the section is too dense. Dense charts cut
		// entropy when a shard gets very large (200k notes over 2 s measured
		// smaller at 0.5 s than at 2 s).
		{
			uint8_t lo = 1, hi = units, best = 1;
			while (lo <= hi) {
				const uint8_t mid = (uint8_t)(lo + (hi - lo) / 2);
				const double end = base + (double)mid * unit;
				const uint64_t cnt = (uint64_t)(lowerBoundPos(notes, n, i, end) - i);
				if (cnt <= kPlanMaxShardNotes) { best = mid; lo = (uint8_t)(mid + 1); }
				else { if (mid == 0) break; hi = (uint8_t)(mid - 1); }
			}
			units = best;
		}
		const double end = base + (double)units * unit;
		size_t endIdx = lowerBoundPos(notes, n, i, end);
		if (endIdx <= i) endIdx = i + 1;
		spans.push_back(ShardSpan{ i, endIdx - i, base, units });
		i = endIdx;
	}
	return spans;
}

// ============================================================
// Whole-file encode: sorted notes -> complete FVC6 file image.
// Shard records encode in parallel; the literal 64-bit seek table is
// patched with each record's final absolute file offset once sizes are known.
// ============================================================
static inline bool encodeFile(const Note* notes, size_t n, std::vector<uint8_t>& out, int threads = 0) {
	out.clear();
	std::vector<uint64_t> globalDur;
	if (n > 0) {
		if (!notes || (uint64_t)n > kMaxNoteCount) return false;
		globalDur.reserve(std::min<size_t>(n, 1024));
		double prevPos = 0.0;
		for (size_t i = 0; i < n; ++i) {
			uint64_t pb = 0, db = 0;
			std::memcpy(&pb, &notes[i].pos, 8);
			std::memcpy(&db, &notes[i].dur, 8);
			if ((pb & 0x7FF0000000000000ull) == 0x7FF0000000000000ull) return false;
			if ((db & 0x7FF0000000000000ull) == 0x7FF0000000000000ull) return false;
			if (!(notes[i].dur >= 0.0)) return false;
			if (i && notes[i].pos < prevPos) return false;
			prevPos = notes[i].pos;
			if (notes[i].dur > 0.0) globalDur.push_back(db);
		}
		std::sort(globalDur.begin(), globalDur.end());
		globalDur.erase(std::unique(globalDur.begin(), globalDur.end()), globalDur.end());
	}
	int64_t baseSecond = 0, lastSecond = 0;
	uint64_t seekCount = 0;
	if (n > 0) {
		if (!secondOfPos(notes[0].pos, baseSecond) || !secondOfPos(notes[n - 1].pos, lastSecond)) return false;
		if (lastSecond < baseSecond) return false;
		seekCount = (uint64_t)(lastSecond - baseSecond) + 1;
	}
	if (seekCount > (kMaxNoteCount - sizeof(FileHeader)) / 8ull) return false;
	if (seekCount > (uint64_t)(SIZE_MAX / sizeof(uint64_t))) return false;
	const uint64_t seekTableBytes = seekCount * 8ull;
	const uint64_t dataOffset = (uint64_t)sizeof(FileHeader) + seekTableBytes;
	if (dataOffset > kMaxNoteCount) return false;

	const std::vector<ShardSpan> spans = planShards(notes, n);
	if (spans.size() > 0xFFFFFFFFull) return false;
	if (globalDur.size() > kMaxNoteCount) return false;
	std::vector<uint8_t> globalBlock;
	if (n > 0) {
		globalBlock.insert(globalBlock.end(), { 'F', 'G', 'D', '1' });
		putVar(globalBlock, globalDur.size());
		for (uint64_t b : globalDur) appendLE64(globalBlock, b);
		appendLE16(globalBlock, crc16ccitt(globalBlock.data(), globalBlock.size()));
	}
	if ((uint64_t)globalBlock.size() > kMaxNoteCount - dataOffset) return false;
	std::vector<std::vector<uint8_t>> blobs(spans.size());
	std::vector<FileShardMeta> metas(spans.size());
	std::atomic<size_t> next{ 0 };
	std::atomic<bool> failed{ false };
	const int T = threads > 0 ? threads : encodeThreads();
	const int outerWorkers = (int)std::min<size_t>((size_t)(T > 0 ? T : 1),
		std::max<size_t>(spans.size(), 1u));
	const int shardThreads = (T > 1 && outerWorkers > 0) ? std::max(1, T / outerWorkers) : 1;
	auto work = [&]() {
		for (;;) {
			const size_t s = next.fetch_add(1);
			if (s >= spans.size()) break;
			const ShardSpan& sp = spans[s];
			const double endPos = sp.basePos + (double)sp.spanUnits * kShardUnitSeconds;
			if (!encodeFileShard(notes + sp.begin, sp.count, sp.basePos,
				globalDur.empty() ? nullptr : globalDur.data(), globalDur.size(),
				blobs[s], metas[s], endPos, sp.spanUnits, shardThreads)) {
				failed.store(true);
				break;
			}
		}
	};
	if (T <= 1 || spans.size() <= 1) {
		work();
	} else {
		std::vector<std::thread> ts;
		const int spawn = (int)std::min<size_t>((size_t)T - 1, spans.size() - 1);
		try { ts.reserve((size_t)spawn); } catch (...) {}
		for (int t = 0; t < spawn; ++t) {
			try { ts.emplace_back(work); } catch (...) { break; }
		}
		work();
		for (std::thread& th : ts) th.join();
	}
	if (failed.load()) return false;

	// Literal file-position seek table: one uint64 absolute record offset per
	// 1-second bucket; a shard that spans several seconds is visible in every
	// bucket it overlaps. 0 marks an empty second.
	std::vector<uint64_t> seekOffsets((size_t)seekCount, 0);
	uint64_t cursor = dataOffset + globalBlock.size();
	for (size_t s = 0; s < spans.size(); ++s) {
		const ShardSpan& sp = spans[s];
		if (blobs[s].empty() || (uint64_t)blobs[s].size() > kMaxNoteCount) return false;
		if (s && sp.basePos < spans[s - 1].basePos + (double)spans[s - 1].spanUnits * kShardUnitSeconds)
			return false;
		if (cursor > kMaxNoteCount - (uint64_t)blobs[s].size()) return false;
		const uint64_t off = cursor;
		int64_t sec = 0;
		if (!secondOfPos(sp.basePos, sec)) return false;
		const double endPos = sp.basePos + (double)sp.spanUnits * kShardUnitSeconds;
		int guard = 0;
		for (; guard < 16 && (double)sec < endPos; ++sec, ++guard) {
			if (sec < baseSecond) continue;
			if (sec > lastSecond) break;
			const uint64_t bucket = (uint64_t)(sec - baseSecond);
			if (bucket >= seekCount) return false;
			if (seekOffsets[(size_t)bucket] == 0) seekOffsets[(size_t)bucket] = off;
		}
		cursor += (uint64_t)blobs[s].size();
	}
	if (n > 0 && (seekOffsets.front() == 0 || seekOffsets.back() == 0)) return false;

	FileHeader fh{};
	std::memcpy(fh.magic, "FVC6", 4);
	fh.ver = kFileVersion;
	fh.headerBytes = sizeof(FileHeader);
	fh.shardCount = (uint32_t)spans.size();
	fh.flags = 0;
	fh.noteCount = n;
	fh.dirOffset = sizeof(FileHeader);
	fh.dataOffset = dataOffset;
	fh.fileBytes = cursor;
	fh.bodyHash = 0;
	std::memcpy(&fh.reserved, &baseSecond, 8);
	if (cursor > (uint64_t)SIZE_MAX) return false;
	out.resize((size_t)cursor);
	for (size_t b = 0; b < (size_t)seekCount; ++b) {
		uint8_t* q = out.data() + sizeof(FileHeader) + b * 8u;
		const uint64_t v = seekOffsets[b];
		for (int k = 0; k < 8; ++k) q[k] = (uint8_t)((v >> (8 * k)) & 0xFFu);
	}
	if (!globalBlock.empty())
		std::memcpy(out.data() + (size_t)dataOffset, globalBlock.data(), globalBlock.size());
	size_t at = (size_t)(dataOffset + globalBlock.size());
	for (size_t s = 0; s < spans.size(); ++s) {
		std::memcpy(out.data() + at, blobs[s].data(), blobs[s].size());
		at += blobs[s].size();
	}
	fh.bodyHash = fnv1a(out.data() + sizeof(FileHeader), (size_t)(cursor - sizeof(FileHeader)));
	std::memcpy(out.data(), &fh, sizeof(fh));
	return true;
}

// Build the in-memory shard record view for directory entry `index` from
// the file bytes. Shared by tools and by streaming decode.
static inline bool fileShardRecordFromDir(const ParsedFile& pf, const uint8_t* data,
										  uint32_t index, ParsedFileShardRecord& rec) {
	rec = ParsedFileShardRecord{};
	if (!data || index >= pf.hdr.shardCount || index >= pf.dirOwned.size()
			|| index >= pf.offsets.size()) return false;
	const DirEntry& e = pf.dirOwned[index];
	const uint64_t n = e.noteCount;
	if (n == 0) return false;
	const uint64_t offset = pf.offsets[index];
	if (offset >= pf.hdr.fileBytes || offset > (uint64_t)SIZE_MAX) return false;
	if ((e.flags & kFlagShardRaw) && n > kMaxNoteCount / sizeof(Note)) return false;
	const uint64_t bodyBytes = (e.flags & kFlagShardRaw)
		? n * sizeof(Note)
		: (uint64_t)constMetaBytes(e.constMask) + e.posBytes + e.durBytes
			+ e.idxBytes + e.laneBytes + e.typeBytes;
	if (bodyBytes > e.compressedBytes || bodyBytes > kMaxNoteCount) return false;
	if (e.compressedBytes > pf.hdr.fileBytes - offset) return false;
	if (e.compressedBytes > (uint64_t)SIZE_MAX) return false;
	rec.noteCount = n;
	rec.meta.basePos = e.basePos();
	rec.meta.endPos = e.endPos();
	rec.meta.spanUnits = e.spanUnits;
	rec.meta.posBytes = e.posBytes;
	rec.meta.durBytes = e.durBytes;
	rec.meta.idxBytes = e.idxBytes;
	rec.meta.laneBytes = e.laneBytes;
	rec.meta.typeBytes = e.typeBytes;
	rec.meta.recordBytes = e.compressedBytes;
	rec.meta.payloadHash = e.payloadHash;
	rec.meta.scaleExp = e.scaleExp;
	rec.meta.flags = e.flags;
	rec.meta.constMask = e.constMask;
	rec.bodyBytes = bodyBytes;
	rec.body = data + (size_t)offset + (size_t)(e.compressedBytes - bodyBytes);
	return true;
}

// Trusted fast path for a shard that parseFile() already validated. The
// caller must pass the same data/size that produced `pf`. This skips the
// record header re-parse and CRC re-check on every decode.
static inline bool decodeFileShardTrusted(const ParsedFile& pf, const uint8_t* data, size_t size,
										 uint32_t index, std::vector<Note>& out) {
	out.clear();
	if (!pf.ok || !data || pf.hdr.fileBytes != (uint64_t)size) return false;
	if (index >= pf.hdr.shardCount || index >= pf.dirOwned.size()) return false;
	ParsedFileShardRecord rec;
	if (!fileShardRecordFromDir(pf, data, index, rec)) return false;
	const DirEntry& e = pf.dirOwned[index];
	const uint64_t* gdur = pf.globalDurBits.empty() ? nullptr : pf.globalDurBits.data();
	return decodeFileShardBody(rec, e.basePos(), gdur, pf.globalDurBits.size(), out);
}

using FileNoteVisitor = bool (*)(const Note* notes, size_t count, uint32_t shardIndex, void* user);

// Streaming full-file decode: parse once, decode shards one at a time into
// one reusable buffer whose size is the largest shard (not the whole file),
// and call visit() for each shard. The note pointer is valid only during the
// call. If visit() returns false, decoding stops and this returns false.
// Optional outputs receive the total note and shard counts on success.
static inline bool decodeFileStream(const ParsedFile& pf, const uint8_t* data, size_t size,
		FileNoteVisitor visit, void* user, uint64_t* outNoteCount = nullptr,
		uint32_t* outShardCount = nullptr);

static inline bool decodeFileStream(const uint8_t* data, size_t size,
		FileNoteVisitor visit, void* user, uint64_t* outNoteCount = nullptr,
		uint32_t* outShardCount = nullptr) {
	if (!visit) return false;
	ParsedFile pf;
	if (!parseFile(data, size, pf)) return false;
	return decodeFileStream(pf, data, size, visit, user, outNoteCount, outShardCount);
}

// Target-streaming file decode: call sink.beginShard() for each shard, decode
// that shard straight into the sink's fields (no flat shard Note buffer), then
// call sink.endShard(). Used by the chart store's shared leaf builder.
template <class Sink>
static inline bool decodeFileStream(const ParsedFile& pf, const uint8_t* data, size_t size,
		Sink& sink, uint64_t* outNoteCount = nullptr, uint32_t* outShardCount = nullptr,
		DecodeScratch* scratch = nullptr) {
	if (!pf.ok || pf.dirOwned.size() != pf.hdr.shardCount
			|| pf.offsets.size() != pf.hdr.shardCount) return false;
	if (pf.hdr.fileBytes > (uint64_t)size) return false;
	if (pf.hdr.shardCount == 0) {
		if (pf.hdr.noteCount != 0) return false;
		if (outNoteCount) *outNoteCount = 0;
		if (outShardCount) *outShardCount = 0;
		return true;
	}
	if (!data) return false;
	uint64_t total = 0;
	for (uint32_t i = 0; i < pf.hdr.shardCount; ++i) {
		const uint64_t n = pf.dirOwned[i].noteCount;
		if (n == 0) return false;
		if (total > pf.hdr.noteCount || n > pf.hdr.noteCount - total) return false;
		total += n;
	}
	if (total != pf.hdr.noteCount) return false;
	const uint64_t* gdur = pf.globalDurBits.empty() ? nullptr : pf.globalDurBits.data();
	uint64_t done = 0;
	for (uint32_t i = 0; i < pf.hdr.shardCount; ++i) {
		const DirEntry& e = pf.dirOwned[i];
		if (!sink.beginShard(i, e.noteCount)) return false;
		ParsedFileShardRecord rec;
		if (!fileShardRecordFromDir(pf, data, i, rec)) return false;
		try {
			if (!decodeFileShardBodyIntoTarget(rec, e.basePos(), gdur,
					pf.globalDurBits.size(), sink, scratch)) return false;
		} catch (...) {
			return false;
		}
		if (!sink.endShard(i)) return false;
		done += e.noteCount;
	}
	if (done != total) return false;
	if (outNoteCount) *outNoteCount = done;
	if (outShardCount) *outShardCount = pf.hdr.shardCount;
	return true;
}

// Same streaming decode, reusing a ParsedFile that the caller already
// parsed/validated from the same `data` bytes (avoids a second full parse).
static inline bool decodeFileStream(const ParsedFile& pf, const uint8_t* data, size_t size,
		FileNoteVisitor visit, void* user, uint64_t* outNoteCount,
		uint32_t* outShardCount) {
	if (!visit || !pf.ok || pf.dirOwned.size() != pf.hdr.shardCount
			|| pf.offsets.size() != pf.hdr.shardCount) return false;
	if (pf.hdr.fileBytes > (uint64_t)size) return false;
	if (pf.hdr.shardCount == 0) {
		if (pf.hdr.noteCount != 0) return false;
		if (outNoteCount) *outNoteCount = 0;
		if (outShardCount) *outShardCount = 0;
		return true;
	}
	if (!data) return false;
	uint64_t total = 0;
	uint64_t maxNotes = 0;
	for (uint32_t i = 0; i < pf.hdr.shardCount; ++i) {
		const uint64_t n = pf.dirOwned[i].noteCount;
		if (n == 0) return false;
		if (total > pf.hdr.noteCount || n > pf.hdr.noteCount - total) return false;
		total += n;
		if (n > maxNotes) maxNotes = n;
	}
	if (total != pf.hdr.noteCount) return false;
	if (maxNotes > (uint64_t)(SIZE_MAX / sizeof(Note))) return false;
	std::unique_ptr<Note[]> buffer;
	try {
		buffer.reset(new Note[(size_t)maxNotes]);
	} catch (...) {
		return false;
	}
	DecodeScratch scratch;
	if (!scratch.ensure((size_t)maxNotes)) return false;
	const uint64_t* gdur = pf.globalDurBits.empty() ? nullptr : pf.globalDurBits.data();
	uint64_t done = 0;
	for (uint32_t i = 0; i < pf.hdr.shardCount; ++i) {
		const DirEntry& e = pf.dirOwned[i];
		ParsedFileShardRecord rec;
		if (!fileShardRecordFromDir(pf, data, i, rec)) return false;
		if (!decodeFileShardBodyTo(rec, e.basePos(), gdur,
				pf.globalDurBits.size(), buffer.get(), &scratch)) return false;
		if (!visit(buffer.get(), e.noteCount, i, user)) return false;
		done += e.noteCount;
	}
	if (done != total) return false;
	if (outNoteCount) *outNoteCount = done;
	if (outShardCount) *outShardCount = pf.hdr.shardCount;
	return true;
}

static inline bool decodeFile(const uint8_t* data, size_t size, std::vector<Note>& out) {
	out.clear();
	auto fail = [&out]() { out.clear(); return false; };
	ParsedFile pf;
	if (!parseFile(data, size, pf)) return fail();
	const size_t totalNotes = (size_t)pf.hdr.noteCount;
	if (pf.hdr.noteCount > (uint64_t)(SIZE_MAX / sizeof(Note))) return fail();
	try {
		out.reserve(totalNotes);
	} catch (...) {
		return fail();
	}
	const uint64_t* gdur = pf.globalDurBits.empty() ? nullptr : pf.globalDurBits.data();
	DecodeScratch scratch;
	size_t at = 0;
	for (uint32_t i = 0; i < pf.hdr.shardCount; ++i) {
		const DirEntry& e = pf.dir[i];
		if (e.noteCount == 0 || e.noteCount > totalNotes - at) return fail();
		const size_t n = (size_t)e.noteCount;
		try {
			out.resize(at + n);
		} catch (...) {
			return fail();
		}
		ParsedFileShardRecord rec;
		if (!fileShardRecordFromDir(pf, data, i, rec)) return fail();
		if (!decodeFileShardBodyTo(rec, e.basePos(), gdur,
				pf.globalDurBits.size(), out.data() + at, &scratch)) return fail();
		at += n;
	}
	if (at != totalNotes) return fail();
	return true;
}

// ============================================================
// Mapped file
// ============================================================
class MappedFile {
public:
	MappedFile() = default;
	~MappedFile() { close(); }
	MappedFile(const MappedFile&) = delete;
	MappedFile& operator=(const MappedFile&) = delete;

	bool open(const std::string& path) {
		close();
#ifdef _WIN32
		HANDLE f = CreateFileA(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
							   nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (f == INVALID_HANDLE_VALUE) return false;
		LARGE_INTEGER sz;
		if (!GetFileSizeEx(f, &sz) || sz.QuadPart < 0) { CloseHandle(f); return false; }
		size_ = (size_t)sz.QuadPart;
		if (size_ == 0) { CloseHandle(f); file_ = nullptr; data_ = nullptr; return true; }
		HANDLE m = CreateFileMappingA(f, nullptr, PAGE_READONLY, 0, 0, nullptr);
		if (!m) { CloseHandle(f); return false; }
		void* p = MapViewOfFile(m, FILE_MAP_READ, 0, 0, 0);
		file_ = f;
		map_ = m;
		data_ = (const uint8_t*)p;
		if (!data_) { CloseHandle(m); CloseHandle(f); file_ = map_ = nullptr; size_ = 0; return false; }
#else
		const int fd = ::open(path.c_str(), O_RDONLY);
		if (fd < 0) return false;
		struct stat st;
		if (fstat(fd, &st) != 0 || st.st_size < 0) { ::close(fd); return false; }
		size_ = (size_t)st.st_size;
		fd_ = fd;
		if (size_ == 0) { data_ = nullptr; return true; }
		void* p = mmap(nullptr, size_, PROT_READ, MAP_PRIVATE, fd, 0);
		if (p == MAP_FAILED) { ::close(fd); fd_ = -1; size_ = 0; return false; }
		data_ = (const uint8_t*)p;
#endif
		return true;
	}
	void close() {
#ifdef _WIN32
		if (data_) UnmapViewOfFile(data_);
		if (map_) CloseHandle(map_);
		if (file_) CloseHandle(file_);
		data_ = nullptr; map_ = nullptr; file_ = nullptr;
#else
		if (data_ && size_) munmap((void*)data_, size_);
		if (fd_ >= 0) ::close(fd_);
		data_ = nullptr; fd_ = -1;
#endif
		size_ = 0;
	}
	const uint8_t* data() const { return data_; }
	size_t size() const { return size_; }
	bool valid() const { return data_ != nullptr; }

private:
	const uint8_t* data_ = nullptr;
	size_t size_ = 0;
#ifdef _WIN32
	HANDLE file_ = nullptr;
	HANDLE map_ = nullptr;
#else
	int fd_ = -1;
#endif
};

static inline bool writeFileAtomic(const std::string& path, const std::vector<uint8_t>& bytes) {
	const std::string tmp = path + ".tmp";
	FILE* f = std::fopen(tmp.c_str(), "wb");
	if (!f) return false;
	bool ok = bytes.empty() || std::fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size();
	if (std::fflush(f) != 0) ok = false;
	std::fclose(f);
	if (!ok) { std::remove(tmp.c_str()); return false; }
#ifdef _WIN32
	if (!MoveFileExA(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
		std::remove(tmp.c_str());
		return false;
	}
#else
	if (std::rename(tmp.c_str(), path.c_str()) != 0) {
		std::remove(tmp.c_str());
		return false;
	}
#endif
	return true;
}

// ============================================================
// Reference store
//
// The game core has its own leaf store. This class is the small,
// dependency-free store used by tooling and tests; it keeps the same
// public surface (load/save/get/add/remove/bounds/readRun) over a flat
// sorted vector. It still writes the real FVC6 file format.
// ============================================================
class Store {
public:
	Store() = default;
	~Store() = default;

	void setOpenBudget(size_t bytes) { (void)bytes; }

	bool load(const std::string& path) {
		clear();
		MappedFile map;
		if (!map.open(path)) return false;
		ParsedFile pf;
		if (!parseFile(map.data(), map.size(), pf)) return false;
		std::vector<Note> notes;
		if (!decodeFile(map.data(), map.size(), notes)) return false;
		notes_ = std::move(notes);
		path_ = path;
		shardCount_ = pf.hdr.shardCount;
		return true;
	}

	bool create(const std::string& path) {
		clear();
		path_ = path;
		FILE* f = std::fopen(path.c_str(), "wb");
		if (!f) return false;
		std::fclose(f);
		return true;
	}

	bool createFromSorted(const Note* notes, size_t n, const std::string& path) {
		clear();
		if (!validSortedNotes(notes, n)) return false;
		notes_.assign(notes, notes + n);
		path_ = path;
		shardCount_ = planShards(notes_.data(), notes_.size()).size();
		if (!path.empty()) return saveAs(path);
		return true;
	}

	bool save() { return saveAs(path_); }

	bool saveAs(const std::string& path) {
		if (path.empty()) return false;
		std::vector<uint8_t> bytes;
		if (!encodeFile(notes_.data(), notes_.size(), bytes)) return false;
		if (!writeFileAtomic(path, bytes)) return false;
		path_ = path;
		shardCount_ = planShards(notes_.data(), notes_.size()).size();
		return true;
	}

	void clear() {
		notes_.clear();
		path_.clear();
		shardCount_ = 0;
	}

	int64_t length() const { return (int64_t)notes_.size(); }
	size_t shardCount() const { return shardCount_; }
	size_t openShardCount() const { return notes_.empty() ? 0 : 1; }
	size_t openBytes() const { return notes_.size() * sizeof(Note); }
	size_t openBudget() const { return kDefaultOpenBytes; }
	const std::string& path() const { return path_; }

	bool getNote(int64_t id, Note& out) const {
		if (id < 0 || (uint64_t)id >= notes_.size()) return false;
		out = notes_[(size_t)id];
		return true;
	}

	int64_t addNote(const Note& n) {
		if (!validNote(n)) return -1;
		auto it = std::upper_bound(notes_.begin(), notes_.end(), n.pos,
			[](double pos, const Note& m) { return pos < m.pos; });
		const int64_t id = (int64_t)(it - notes_.begin());
		notes_.insert(it, n);
		shardCount_ = planShards(notes_.data(), notes_.size()).size();
		return id;
	}

	bool removeNote(int64_t id) {
		if (id < 0 || (uint64_t)id >= notes_.size()) return false;
		notes_.erase(notes_.begin() + (long)id);
		shardCount_ = planShards(notes_.data(), notes_.size()).size();
		return true;
	}

	int64_t lowerBoundPos(double pos) const {
		auto it = std::lower_bound(notes_.begin(), notes_.end(), pos,
			[](const Note& n, double p) { return n.pos < p; });
		return (int64_t)(it - notes_.begin());
	}
	int64_t upperBoundPos(double pos) const {
		auto it = std::upper_bound(notes_.begin(), notes_.end(), pos,
			[](double p, const Note& n) { return p < n.pos; });
		return (int64_t)(it - notes_.begin());
	}

	size_t readRun(int64_t id, double window, Note& head, uint32_t laneCount = 0) const {
		if (id < 0 || (uint64_t)id >= notes_.size()) return 0;
		head = notes_[(size_t)id];
		const double headPos = head.pos;
		const uint32_t headLane = clampLaneOf(laneOf(head), laneCount);
		const uint32_t headType = typeOf(head);
		const uint64_t headDur = bitsOf(head.dur);
		size_t lo = (size_t)id, hi = notes_.size();
		while (lo < hi) {
			const size_t mid = lo + (hi - lo) / 2;
			if (notes_[mid].pos - headPos > window) hi = mid;
			else lo = mid + 1;
		}
		const size_t winEnd = lo;
		auto matches = [&](size_t i) {
			const Note& m = notes_[i];
			return bitsOf(m.dur) == headDur && typeOf(m) == headType
				&& clampLaneOf(laneOf(m), laneCount) == headLane;
		};
		size_t k = (size_t)id + 1;
		while (k < winEnd && matches(k)) ++k;
		return k - (size_t)id;
	}
	size_t readRun(int64_t id, Note& head) const { return readRun(id, kSkipSeconds, head, 0); }

	bool flushDirty() { return true; }
	void closeAll() {}
	size_t debugNoteBytes() const { return notes_.size() * sizeof(Note); }

private:
	std::vector<Note> notes_;
	std::string path_;
	size_t shardCount_ = 0;
};

} // namespace fvc6

#endif // FVC6_H
