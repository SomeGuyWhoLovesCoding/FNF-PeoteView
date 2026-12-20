#include <fstream>
#include <cmath>
#include <new>
#include <utility>
#include <vector>
#include <queue>
#include <string>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <mutex>
#include <shared_mutex>
#include <algorithm>
#include <iterator>
#include <unordered_map>
#include <unordered_set>
#include <thread>
#include <condition_variable>



#include <atomic>
#include <exception>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#undef NOMINMAX
#else
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include <fcntl.h>
#include <unistd.h>
#endif

#ifndef CHART_FILE_NO_TRANSPILER
#include "./include/rapidjson/document.h"
#include "./include/rapidjson/istreamwrapper.h"
#include "./include/rapidjson/memorystream.h"
#include "./include/rapidjson/ostreamwrapper.h"
#include "./include/rapidjson/prettywriter.h"
#include "./include/rapidjson/error/en.h"
#endif
#include "./include/note_soa.h"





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




static constexpr uint32_t kMaxShardNotes = 65535;
static constexpr uint64_t kMaxNoteCount = 0x7FFFFFFFFFFFFFFFull;
static constexpr double   kShardSeconds = 1.0;
static constexpr double   kShardUnitSeconds = 0.125;
static constexpr uint32_t kShardUnitsPerSecond = 8;
static constexpr uint32_t kShardUnitsMin = 1;
static constexpr uint32_t kShardUnitsLongMin = 8;
static constexpr uint32_t kShardUnitsLongMax = 32;
static constexpr uint16_t kFileVersion = 11;
static constexpr uint16_t kPlaneFileVersion = 10;
static constexpr uint16_t kLegacyFileVersion = 9;
// v11 hybrid chart: per-shard two parts on a 0.5 s grid.
// Part 1 holds sustained notes and notes with a gap over 32 ms, encoded as
// flat SOA command slots. Part 2 holds dense tap notes, encoded with the
// plane compressor. A chord (equal-position run) stays in one part: any
// duration sends the whole chord to part 1.
static constexpr double  kHybridGapSeconds = 0.032;
static constexpr uint8_t kHybridShardUnits = 4; // 4 * 0.125 s = 0.5 s
static constexpr uint8_t kHybridRecordMagic = 0x48u; // 'H'
static constexpr uint8_t kHybridRecordVersion = 2;
static constexpr uint8_t kHybridRecordVersionLegacy = 1; // 0.125 s shards, decode only
static constexpr double   kMaxSeekSecond = 9007199254740992.0;
static constexpr uint32_t kShardNotes = 32768;
static constexpr uint32_t kShardMinNotes = 8192;
static constexpr uint32_t kBlockShards = 256;
static constexpr double   kSkipSeconds = 0.00003;
static constexpr size_t   kDefaultOpenBytes = 64ull * 1024ull * 1024ull;




#pragma pack(push, 1)
struct Note {
	double   pos;
	double   dur;
	uint32_t idx;
	uint32_t kindLo;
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




#pragma pack(push, 1)
struct FileHeader {
	char     magic[4];
	uint16_t ver;
	uint16_t headerBytes;
	uint32_t shardCount;
	uint32_t flags;
	uint64_t noteCount;
	uint64_t dirOffset;
	uint64_t dataOffset;
	uint64_t fileBytes;
	uint64_t bodyHash;
	uint64_t reserved;
};
static_assert(sizeof(FileHeader) == 64, "FVC6 file header is 64 bytes");





struct DirEntry {
	uint64_t firstPosBits;
	uint64_t dataOffset;
	uint64_t compressedBytes;
	uint64_t noteCount;
	int16_t  scaleExp;
	uint8_t  spanUnits;
	uint8_t  constMask;
	uint8_t  flags;
	uint16_t recordVersion = kFileVersion;
	uint64_t posBytes;
	uint64_t durBytes;
	uint64_t idxBytes;
	uint64_t laneBytes;
	uint64_t typeBytes;
	uint32_t payloadHash;
	uint64_t normalCount = 0;
	uint64_t denseCount = 0;
	uint64_t normalSlots = 0;
	uint64_t denseBytes = 0;

	const uint64_t* globalDurBits = nullptr;
	uint64_t globalDurCount = 0;
	double basePos() const { return doubleOf(firstPosBits); }
	double spanSeconds() const { return (double)spanUnits * kShardUnitSeconds; }
	double endPos() const { return basePos() + spanSeconds(); }
};

struct ShardHeader {
	char     magic[4];
	uint16_t ver;
	uint16_t flags;
	uint16_t noteCount;
	int16_t  scaleExp;
	uint8_t  reserved0;
	uint8_t  constMask;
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


	kFlagPosRow     = 1u << 4,


	kFlagPosTick    = 1u << 5,
};




struct ParsedFile {
	FileHeader hdr{};
	std::vector<DirEntry> dirOwned;
	const DirEntry* dir = nullptr;
	std::vector<uint64_t> offsets;
	std::vector<uint64_t> seekOffsets;
	std::vector<uint64_t> globalDurBits;
	int64_t seekBaseSecond = 0;
	bool ok = false;
	uint64_t shardOffset(uint32_t i) const { return offsets[i]; }


	uint64_t seekOffsetForPosition(double pos) const {
		if (seekOffsets.empty()) return 0;
		int64_t sec = 0;
		if (!secondOfPos(pos, sec)) return 0;
		if (sec < seekBaseSecond) return 0;
		const uint64_t b = (uint64_t)(sec - seekBaseSecond);
		if (b >= seekOffsets.size()) return 0;
		return seekOffsets[(size_t)b];
	}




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
	uint64_t normalCount = 0;
	uint64_t denseCount = 0;
	uint64_t normalSlots = 0;
	uint64_t denseBytes = 0;
};

struct ParsedFileShardRecord {
	FileShardMeta meta;
	uint64_t noteCount = 0;
	const uint8_t* body = nullptr;
	uint64_t bodyBytes = 0;
	bool hybrid = false;
	const uint8_t* normalBody = nullptr;
	uint64_t normalBodyBytes = 0;
	const uint8_t* denseBody = nullptr;
	uint64_t denseBodyBytes = 0;
	uint64_t normalCount = 0;
	uint64_t denseCount = 0;
	uint64_t normalSlots = 0;
	uint64_t denseBytes = 0;
};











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

// v11 hybrid shard record:
//   [0]     kHybridRecordMagic ('H')
//   [1]     kHybridRecordVersion (2 = 0.5 s), or 1 = legacy 0.125 s
//   [2]     spanUnits (4 for version 2, 1 for version 1)
//   [3]     reserved (0)
//   [4..11] basePos bits (LE)
//   varint  normalCount, denseCount, normalSlots, denseBytes
//   u16     CRC16-CCITT over the prefix and the whole body
//   body    normalSlots little-endian SOA double slots (part 1)
//           denseBytes v10 plane record bytes (part 2)
static inline bool parseHybridShardRecord(const uint8_t* rec, size_t avail, ParsedFileShardRecord& out) {
	out = ParsedFileShardRecord();
	if (!rec || avail < 15) return false;
	if (rec[0] != kHybridRecordMagic) return false;
	uint8_t spanUnits = 0;
	if (rec[1] == kHybridRecordVersion) {
		if (rec[2] != kHybridShardUnits) return false;
		spanUnits = kHybridShardUnits;
	} else if (rec[1] == kHybridRecordVersionLegacy) {
		if (rec[2] != 1) return false;
		spanUnits = 1;
	} else {
		return false;
	}
	if (rec[3] != 0) return false;
	const uint64_t baseBits = readLE64(rec + 4);
	const double basePos = doubleOf(baseBits);
	if (!std::isfinite(basePos)) return false;
	const double endPos = basePos + (double)spanUnits * kShardUnitSeconds;
	if (!std::isfinite(endPos) || !(endPos > basePos)) return false;
	const uint8_t* p = rec + 12;
	const uint8_t* const end = rec + avail;
	uint64_t normalCount = 0, denseCount = 0, normalSlots = 0, denseBytes = 0;
	if (!getVar(p, end, normalCount) || !getVar(p, end, denseCount)
		|| !getVar(p, end, normalSlots) || !getVar(p, end, denseBytes)) return false;
	if (normalCount > kMaxNoteCount || denseCount > kMaxNoteCount) return false;
	if (denseBytes > kMaxNoteCount) return false;
	if (normalSlots > kMaxNoteCount / 8u) return false;
	if ((normalCount == 0) != (normalSlots == 0)) return false;
	if ((denseCount == 0) != (denseBytes == 0)) return false;
	if (denseCount == 0 && normalCount == 0) return false;
	if (normalCount > kMaxNoteCount - denseCount) return false;
	const uint64_t noteCount = normalCount + denseCount;
	const uint64_t normalBodyBytes = normalSlots * 8u;
	if (normalBodyBytes > kMaxNoteCount - denseBytes) return false;
	const uint64_t bodyBytes = normalBodyBytes + denseBytes;
	if (p + 2 > end) return false;
	const size_t prefixLen = (size_t)(p - rec);
	const uint16_t stored = readLE16(p);
	p += 2;
	const uint64_t headerLen = (uint64_t)(p - rec);
	if (headerLen > kMaxNoteCount || bodyBytes > avail || headerLen > avail - bodyBytes) return false;
	out.meta.basePos = basePos;
	out.meta.endPos = endPos;
	out.meta.spanUnits = spanUnits;
	out.meta.payloadHash = stored;
	out.meta.recordBytes = headerLen + bodyBytes;
	out.noteCount = noteCount;
	out.hybrid = true;
	out.normalCount = normalCount;
	out.denseCount = denseCount;
	out.normalSlots = normalSlots;
	out.denseBytes = denseBytes;
	out.normalBody = p;
	out.normalBodyBytes = normalBodyBytes;
	out.denseBody = p + (size_t)normalBodyBytes;
	out.denseBodyBytes = denseBytes;
	out.body = p;
	out.bodyBytes = bodyBytes;
	out.meta.normalCount = normalCount;
	out.meta.denseCount = denseCount;
	out.meta.normalSlots = normalSlots;
	out.meta.denseBytes = denseBytes;
	uint16_t crc = crc16Update(0xFFFFu, rec, prefixLen);
	crc = crc16Update(crc, p, (size_t)bodyBytes);
	if (crc != stored) return false;
	if (denseCount > 0) {
		ParsedFileShardRecord denseRec;
		if (!parseFileShardRecord(out.denseBody, (size_t)denseBytes, denseRec)) return false;
		if (denseRec.hybrid || denseRec.noteCount != denseCount) return false;
		if (denseRec.meta.basePos != basePos || denseRec.meta.endPos != endPos
			|| denseRec.meta.spanUnits != spanUnits) return false;
		out.meta.constMask = denseRec.meta.constMask;
		out.meta.flags = denseRec.meta.flags;
		out.meta.scaleExp = denseRec.meta.scaleExp;
		out.meta.posBytes = denseRec.meta.posBytes;
		out.meta.durBytes = denseRec.meta.durBytes;
		out.meta.idxBytes = denseRec.meta.idxBytes;
		out.meta.laneBytes = denseRec.meta.laneBytes;
		out.meta.typeBytes = denseRec.meta.typeBytes;
	}
	return true;
}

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
	if (h.ver != kFileVersion && h.ver != kPlaneFileVersion) return false;
	const bool hybrid = (h.ver == kFileVersion);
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
		if (hybrid) {
			if (!parseHybridShardRecord(rec, size - (size_t)cursor, parsed)) return false;
		} else {
			if (!parseFileShardRecord(rec, size - (size_t)cursor, parsed)) return false;
		}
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
		e.recordVersion = hybrid ? kFileVersion : kPlaneFileVersion;
		e.posBytes = parsed.meta.posBytes;
		e.durBytes = parsed.meta.durBytes;
		e.idxBytes = parsed.meta.idxBytes;
		e.laneBytes = parsed.meta.laneBytes;
		e.typeBytes = parsed.meta.typeBytes;
		e.payloadHash = parsed.meta.payloadHash;
		e.normalCount = parsed.normalCount;
		e.denseCount = parsed.denseCount;
		e.normalSlots = parsed.normalSlots;
		e.denseBytes = parsed.denseBytes;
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

static inline double pow2Scale(int e) {
	return doubleOf((uint64_t)(1023 + e) << 52);
}
static inline int64_t kOfPos(double pos, int E) {
	return (int64_t)std::llround(pos * pow2Scale(E));
}
static inline double posOfK(int64_t k, int E) {
	return (double)k * pow2Scale(-E);
}

static void chooseScale(const Note* notes, size_t n, double basePos, int& E, bool& anyEscape, PosPlan& plan) {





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
							std::vector<uint8_t>& syms) {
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
	struct LRun { size_t start; size_t len; uint8_t v; };
	std::vector<LRun> runs;
	runs.reserve(64);
	auto addRun = [&](size_t start, size_t len, uint8_t v) {
		if (len == 0) return;
		if (!runs.empty() && runs.back().v == v
				&& runs.back().start + runs.back().len == start) {
			runs.back().len += len;
		} else {
			runs.push_back(LRun{ start, len, v });
		}
	};
	size_t at = 0;
	while (at < m) {
		uint64_t run = 0;
		if (!bwtGetGamma(ac, pUnary, pRem, run)) return false;
		if (run > (uint64_t)(m - at)) return false;
		if (run) {
			std::memset(Lbuf.data() + at, mtf[0], (size_t)run);
			addRun(at, (size_t)run, mtf[0]);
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
		Lbuf[at] = v;
		addRun(at, 1, v);
		++at;
	}
	if (ac.bad()) return false;
	uint64_t count[68] = {};
	for (const LRun& r : runs) {
		if (r.v > K) return false;
		if (r.len > m - count[r.v]) return false;
		count[r.v] += r.len;
	}
	uint64_t sum = 0;
	for (uint32_t c = 0; c <= K; ++c) {
		const uint64_t t = count[c];
		count[c] = sum;
		sum += t;
	}
	if (sum != (uint64_t)m) return false;
	syms.resize(gapLen);
	// The MTF rank stream is mostly zero for periodic gap data. In that case
	// Lbuf has few runs, and LF inside a run is row + delta. Batch the inverse
	// walk per run and use a coarse block table for O(1) run lookup.
	if (runs.size() <= 4096u && m <= (size_t)0x7FFFFFFFu) {
		struct FastRun { uint32_t start, end; int32_t delta; uint8_t sym; };
		static thread_local std::vector<FastRun> fastRuns;
		fastRuns.resize(runs.size());
		uint64_t occ[68] = {};
		for (size_t i = 0; i < runs.size(); ++i) {
			const LRun& r = runs[i];
			if (r.v > K) return false;
			const int64_t d = (int64_t)count[r.v] + (int64_t)occ[r.v] - (int64_t)r.start;
			if (d < INT32_MIN || d > INT32_MAX) return false;
			occ[r.v] += r.len;
			fastRuns[i] = FastRun{ (uint32_t)r.start, (uint32_t)(r.start + r.len), (int32_t)d,
				r.v == 0 ? (uint8_t)0xFFu : (uint8_t)(r.v - 1u) };
		}
		static constexpr size_t kBlockShift = 12u;
		const size_t blocks = (m + ((size_t)1u << kBlockShift) - 1u) >> kBlockShift;
		struct BlockInfo { uint32_t start, end; int32_t delta; uint8_t sym; uint8_t pad[3]; };
		static_assert(sizeof(BlockInfo) == 16, "BlockInfo size");
		static thread_local std::vector<uint16_t> blockRun;
		static thread_local std::vector<BlockInfo> blockInfo;
		blockRun.resize(blocks);
		blockInfo.resize(blocks);
		size_t br = 0;
		for (size_t b = 0; b < blocks; ++b) {
			const size_t pos = b << kBlockShift;
			while (br + 1u < runs.size() && fastRuns[br].end <= pos) ++br;
			blockRun[b] = (uint16_t)br;
			blockInfo[b] = BlockInfo{ fastRuns[br].start, fastRuns[br].end,
				fastRuns[br].delta, fastRuns[br].sym, { 0, 0, 0 } };
		}
		auto findRun = [&](size_t pos) -> size_t {
			size_t ri = blockRun[pos >> kBlockShift];
			while (pos >= fastRuns[ri].end) {
				if (++ri >= fastRuns.size()) return SIZE_MAX;
			}
			return pos >= fastRuns[ri].start ? ri : SIZE_MAX;
		};
		const size_t startRun = findRun((size_t)primary);
		if (startRun == SIZE_MAX || fastRuns[startRun].sym != 0xFFu) return false;
		const FastRun* const fr = fastRuns.data();
		uint8_t* const symOut = syms.data();
		const uint16_t* const brp = blockRun.data();
		const BlockInfo* const bip = blockInfo.data();
		const size_t frn = fastRuns.size();
		const int64_t firstNext = (int64_t)primary + fr[startRun].delta;
		if (firstNext < 0 || (uint64_t)firstNext >= (uint64_t)m) return false;
		uint64_t row = (uint64_t)firstNext;
		size_t left = gapLen;
		while (left > 0) {
			const size_t block = (size_t)(row >> kBlockShift);
			const BlockInfo& bi = bip[block];
			uint32_t rstart, rend;
			int64_t d;
			uint8_t sym;
			if (row < bi.end) {
				rstart = bi.start;
				rend = bi.end;
				d = (int64_t)bi.delta;
				sym = bi.sym;
			} else {
				size_t ri = brp[block];
				while (row >= fr[ri].end) {
					if (++ri >= frn) return false;
				}
				const FastRun& r = fr[ri];
				rstart = r.start;
				rend = r.end;
				d = (int64_t)r.delta;
				sym = r.sym;
			}
			if (sym == 0xFFu) return false;
			const uint32_t runLen = rend - rstart;
			const int64_t rs = (int64_t)rstart;
			uint8_t* wp = symOut + left;
			for (;;) {
				*(--wp) = sym;
				--left;
				if (left == 0) break;
				const int64_t nn = (int64_t)row + d;
				if ((uint64_t)(nn - rs) >= runLen) {
					if (nn < 0 || (uint64_t)nn >= (uint64_t)m) return false;
					row = (uint64_t)nn;
					break;
				}
				row = (uint64_t)nn;
			}
		}
		return true;
	}
	nextBuf.resize(m);
	for (size_t i = 0; i < m; ++i) nextBuf[i] = count[Lbuf[i]]++;
	uint64_t row = primary;
	for (size_t k = m; k-- > 0;) {
		if (row >= (uint64_t)m) return false;
		const uint8_t v = Lbuf[(size_t)row];
		if (k == m - 1) {
			if (v != 0) return false;
		} else {
			if (v == 0 || v > K) return false;
			syms[k] = (uint8_t)(v - 1u);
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




static inline int decodeThreadsForNotes(size_t notes, int maxThreads = 0) {
	if (notes < kDecodeThreadNotes) return 1;
	if (maxThreads <= 0) maxThreads = decodeThreads();
	if (maxThreads <= 1) return 1;
	const size_t levels = notes / kDecodeThreadNotes;
	if (levels <= 1) return 1;
	return (int)std::min<size_t>((size_t)maxThreads, levels);
}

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
static size_t findBestLag(const std::vector<Sym>& syms, uint32_t K, size_t maxLag, size_t minLen,
						  size_t* outMis = nullptr) {
	const size_t len = syms.size();
	if (outMis) *outMis = 0;
	if (len < minLen || K < 2) return 0;
	const size_t lim = std::min(maxLag, len / 2);
	if (lim == 0) return 0;
	const double logK = std::log2((double)K);
	const Sym* p = syms.data();
	constexpr size_t kBlock = 4096;
	auto exactScan = [&](size_t lag, bool haveBest, double bestEst,
			size_t& misOut, double& estOut) -> bool {
		const size_t tot = len - lag;
		const double lagCost = (double)lag * logK * 0.4;
		size_t same = 0;
		size_t done = 0;
		while (done < tot) {
			const size_t chunk = std::min(kBlock, tot - done);
			same += countEqualRange(p + lag + done, p + done, chunk);
			done += chunk;
			if (haveBest && done < tot) {
				const size_t mis = done - same;
				const size_t maxMis = mis + (tot - done);
				const double lo = lagEstimate(mis, tot, lagCost);
				const double hi = lagEstimate(maxMis, tot, lagCost);
				const double eps = 1e-9 * (1.0 + std::fabs(bestEst));
				if (std::min(lo, hi) > bestEst + eps) return false;
			}
		}
		misOut = tot - same;
		estOut = lagEstimate(misOut, tot, lagCost);
		return true;
	};
	size_t bestLag = 0;
	size_t bestMis = 0;
	double bestEst = 1e300;
	// Small inputs scan every lag exactly, as before.
	if (lim <= 8 || len <= 2048) {
		for (size_t lag = 1; lag <= lim; ++lag) {
			size_t mis = 0;
			double est = 0.0;
			if (exactScan(lag, bestLag != 0, bestEst, mis, est) && est < bestEst) {
				bestEst = est; bestLag = lag; bestMis = mis;
			}
		}
		if (outMis) *outMis = bestMis;
		return bestLag;
	}
	// Large inputs score every lag on an evenly spaced sample first, then run
	// the exact block scan only on the best few candidates. This cuts the
	// worst case from O(lags * len) to about O(lags * samples + len).
	constexpr size_t kSampleTarget = 512;
	constexpr size_t kCandidates = 6;
	const size_t stride = std::max<size_t>(1, len / kSampleTarget);
	struct LagCand { double est; size_t lag; };
	std::vector<LagCand> cands;
	cands.reserve(lim);
	for (size_t lag = 1; lag <= lim; ++lag) {
		const size_t tot = len - lag;
		size_t same = 0;
		size_t n = 0;
		for (size_t i = 0; i < tot; i += stride) {
			same += (p[i] == p[i + lag]) ? 1u : 0u;
			++n;
		}
		const double pr = n ? (double)(n - same) / (double)n : 0.0;
		const double H = (pr <= 0.0 || pr >= 1.0) ? 0.0
			: (-pr * std::log2(pr) - (1.0 - pr) * std::log2(1.0 - pr));
		const double est = (double)tot * (H + pr * 2.0) + (double)lag * logK * 0.4;
		cands.push_back(LagCand{ est, lag });
	}
	const size_t top = std::min(kCandidates, cands.size());
	std::partial_sort(cands.begin(), cands.begin() + (ptrdiff_t)top, cands.end(),
		[](const LagCand& a, const LagCand& b) {
			if (a.est != b.est) return a.est < b.est;
			return a.lag < b.lag;
		});
	for (size_t i = 0; i < top; ++i) {
		const size_t lag = cands[i].lag;
		size_t mis = 0;
		double est = 0.0;
		if (exactScan(lag, bestLag != 0, bestEst, mis, est) && est < bestEst) {
			bestEst = est; bestLag = lag; bestMis = mis;
		}
	}
	if (outMis) *outMis = bestMis;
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








static inline void putUniformTickBwtHeader(std::vector<uint8_t>& out, int64_t firstDelta,
										   uint64_t rows, uint64_t rowCount, uint64_t gap) {
	putSVar(out, firstDelta);
	putVar(out, rows);
	out.push_back(0x83u);
	putVar(out, rowCount);
	putVar(out, 1u);
	putVar(out, gap);
}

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

	if (countMode == 3 && gapPal.size() == 1) {
		putUniformTickBwtHeader(out, firstDelta, (uint64_t)r, rowCnt[0], gapPal[0]);
	} else {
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
static bool fillUniformTicks(int64_t firstTick, uint64_t gap, size_t r, uint64_t count,
							 size_t n, Target& out) {
	if (r == 0 || count == 0 || (uint64_t)r > (uint64_t)n || count > (uint64_t)n / (uint64_t)r)
		return false;
	if ((uint64_t)r * count != (uint64_t)n) return false;
	if (r > 1) {
		const uint64_t steps = (uint64_t)(r - 1);
		if (gap == 0 || steps > ((uint64_t)INT64_MAX - (uint64_t)firstTick) / gap) return false;
	}
	size_t at = 0;
	if (count == 1) {
		size_t i = 0;
		int64_t tick = firstTick;
		const int64_t step = (int64_t)gap;
		for (; i + 3 < n; i += 4) {
			const int64_t t0 = tick;
			const int64_t t1 = t0 + step;
			const int64_t t2 = t1 + step;
			const int64_t t3 = t2 + step;
			uint64_t b0 = 0, b1 = 0, b2 = 0, b3 = 0;
			posBitsOfTickPair(t0, t1, b0, b1);
			posBitsOfTickPair(t2, t3, b2, b3);
			out.setPos(i, doubleOf(b0));
			out.setPos(i + 1, doubleOf(b1));
			out.setPos(i + 2, doubleOf(b2));
			out.setPos(i + 3, doubleOf(b3));
			if (i + 4 < n) tick = t3 + step;
		}
		for (; i + 1 < n; i += 2) {
			uint64_t b0 = 0, b1 = 0;
			posBitsOfTickPair(tick, tick + step, b0, b1);
			out.setPos(i, doubleOf(b0));
			out.setPos(i + 1, doubleOf(b1));
			if (i + 2 < n) { tick += step; tick += step; }
		}
		if (i < n) out.setPos(i, posOfTick(tick));
		return true;
	}
	size_t k = 0;
	int64_t tick = firstTick;
	for (; k + 1 < r; k += 2) {
		uint64_t b0 = 0, b1 = 0;
		posBitsOfTickPair(tick, tick + (int64_t)gap, b0, b1);
		const double p0 = doubleOf(b0);
		const double p1 = doubleOf(b1);
		for (uint64_t t = 0; t < count; ++t) out.setPos(at++, p0);
		for (uint64_t t = 0; t < count; ++t) out.setPos(at++, p1);
		if (k + 2 < r) { tick += (int64_t)gap; tick += (int64_t)gap; }
	}
	if (k < r) {
		const double p = posOfTick(tick);
		for (uint64_t t = 0; t < count; ++t) out.setPos(at++, p);
	}
	return at == n;
}

template <class Target>
static bool fillSingleRowTicks(int64_t firstTick, size_t r, const std::vector<uint8_t>& gapSyms,
							   bool useGapSyms, const std::vector<uint64_t>& gapPal, Target& out) {
	size_t i = 0;
	int64_t tick = firstTick;
	while (i + 1 < r) {
		const uint64_t g0 = useGapSyms ? gapPal[gapSyms[i]] : gapPal[0];
		if (tick > INT64_MAX - (int64_t)g0) return false;
		const int64_t t1 = tick + (int64_t)g0;
		uint64_t b0 = 0, b1 = 0;
		posBitsOfTickPair(tick, t1, b0, b1);
		out.setPos(i, doubleOf(b0));
		out.setPos(i + 1, doubleOf(b1));
		tick = t1;
		if (i + 2 < r) {
			const uint64_t g1 = useGapSyms ? gapPal[gapSyms[i + 1]] : gapPal[0];
			if (tick > INT64_MAX - (int64_t)g1) return false;
			tick += (int64_t)g1;
		}
		i += 2;
	}
	if (i < r) out.setPos(i, posOfTick(tick));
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
	std::vector<uint64_t> counts;
	uint64_t constCount = 0;
	const bool constCountMode = (countMode == 3);
	if (constCountMode) {
		if (!getVar(p, end, constCount) || constCount == 0 || constCount > (uint64_t)n) return false;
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
			counts.assign(r, 0);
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
			if (dv == 0 || dv > (uint64_t)INT64_MAX
					|| prevGap > (uint64_t)INT64_MAX - dv) return false;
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
	if (!gapBwt && constCountMode) {
		if (p != end) return false;
		return fillUniformTicks(firstTick, gapLen ? gapPal[0] : 0, r, constCount, n, out);
	}
	const bool countArith = (countMode == 0 || countMode == 1 || countMode == 4);
	const bool needArith = countArith || gapBwt;
	std::vector<uint8_t> gapSyms;
	if (gapBwt) gapSyms.assign(gapLen, 0);
	if (!needArith) {
		if (p != end) return false;
	} else {
		if (countArith) counts.assign(r, 0);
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
	if (constCountMode) {
		if (constCount > (uint64_t)n / (uint64_t)r) return false;
		total = constCount * (uint64_t)r;
		if (total != n) return false;
	} else {
		for (uint64_t c : counts) {
			if (c == 0) return false;
			total += c;
			if (total > n) return false;
		}
		if (total != n) return false;
	}
	if (constCountMode && constCount == 1) {
		if (r != n) return false;
		return fillSingleRowTicks(firstTick, r, gapSyms, gapBwt, gapPal, out);
	}
	size_t ni = 0;
	int64_t tick = firstTick;
	for (size_t k = 0; k < r; ++k) {
		const uint64_t c = constCountMode ? constCount : counts[k];
		if (c > n - ni) return false;
		const double rowPos = posOfTick(tick);
		for (uint64_t t = 0; t < c; ++t) out.setPos(ni++, rowPos);
		if (k + 1 < r) {
			const uint64_t g = gapBwt ? gapPal[gapSyms[k]] : gapPal[0];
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
	std::vector<uint64_t> counts;
	uint64_t constCount = 0;
	const bool constCountMode = (countMode == 3);
	if (constCountMode) {
		if (!getVar(p, end, constCount) || constCount == 0 || constCount > (uint64_t)n) return false;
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
			counts.assign(r, 0);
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
			if (dv == 0 || dv > (uint64_t)INT64_MAX
					|| prevGap > (uint64_t)INT64_MAX - dv) return false;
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
	const bool gapArith = gapLen > 0 && K > 1;
	const bool countArith = (countMode == 0 || countMode == 1 || countMode == 4);
	const bool needArith = countArith || gapArith;
	if (constCountMode && !gapArith) {
		if (p != end) return false;
		return fillUniformTicks(firstTick, gapLen ? gapPal[0] : 0, r, constCount, n, out);
	}
	std::vector<uint8_t> gapSyms;
	if (gapArith) gapSyms.assign(gapLen, 0);
	if (!needArith) {
		if (p != end) return false;
	} else {
		if (countArith) counts.assign(r, 0);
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
		if (gapArith) {
			const uint32_t Ku = (uint32_t)K;
			if (lag == 0) {
				Tree16 gt;
				gt.init(Ku, Ku);
				uint32_t prevSym = 0;
				for (size_t i = 0; i < gapLen; ++i) {
					uint32_t sym = 0;
					if (!gt.get(ac, prevSym, sym) || sym >= Ku) return false;
					gapSyms[i] = (uint8_t)sym;
					prevSym = sym;
				}
			} else {
				Tree16 initTree;
				initTree.init(Ku, Ku);
				uint32_t prevSym = 0;
				for (size_t i = 0; i < lag; ++i) {
					uint32_t sym = 0;
					if (!initTree.get(ac, prevSym, sym) || sym >= Ku) return false;
					gapSyms[i] = (uint8_t)sym;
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
					gapSyms[i] = (uint8_t)sym;
				}
			}
		}
		if (ac.bad()) return false;
	}
	uint64_t total = 0;
	if (constCountMode) {
		if (constCount > (uint64_t)n / (uint64_t)r) return false;
		total = constCount * (uint64_t)r;
		if (total != n) return false;
	} else {
		for (uint64_t c : counts) {
			if (c == 0) return false;
			total += c;
			if (total > n) return false;
		}
		if (total != n) return false;
	}
	if (constCountMode && constCount == 1) {
		if (r != n) return false;
		return fillSingleRowTicks(firstTick, r, gapSyms, gapArith, gapPal, out);
	}
	size_t ni = 0;
	int64_t tick = firstTick;
	for (size_t k = 0; k < r; ++k) {
		const uint64_t c = constCountMode ? constCount : counts[k];
		if (c > n - ni) return false;
		const double rowPos = posOfTick(tick);
		for (uint64_t t = 0; t < c; ++t) out.setPos(ni++, rowPos);
		if (k + 1 < r) {
			const uint64_t g = gapArith ? gapPal[gapSyms[k]] : gapPal[0];
			if (tick > INT64_MAX - (int64_t)g) return false;
			tick += (int64_t)g;
		}
	}
	return ni == n;
}








static bool soaOrder1RansEncode(const uint8_t* syms, uint32_t count, uint32_t K,
		std::vector<uint8_t>& out);

// New row-position form (countMode 3): counts and gaps use static order-1
// rANS streams instead of adaptive arithmetic. Legacy row forms stay
// decodable in decodePosRowRansIntoTarget/decodePosIntoTarget.
static bool encodePosRowRans(const Note* notes, size_t n, double basePos, int E, const PosPlan& plan,
		size_t r, uint64_t q0, uint64_t G, uint64_t R,
		const std::vector<size_t>& rowStart, const std::vector<uint64_t>& rowCnt,
		const std::vector<uint64_t>& gaps, bool anyEscape, std::vector<uint8_t>& out) {
	out.clear();
	if (!notes || r == 0u || r > n || r > 0xFFFFFFFFull) return false;
	std::vector<uint64_t> gapPal;
	if (r > 1u) {
		if (gaps.size() != r - 1u) return false;
		gapPal = gaps;
		std::sort(gapPal.begin(), gapPal.end());
		gapPal.erase(std::unique(gapPal.begin(), gapPal.end()), gapPal.end());
		if (gapPal.empty() || gapPal.size() > 64u) return false;
		if (gapPal.back() > (uint64_t)INT64_MAX) return false;
	}
	bool constCount = true;
	for (size_t k = 1u; k < r; ++k)
		if (rowCnt[k] != rowCnt[0]) { constCount = false; break; }
	std::vector<uint64_t> cntPal;
	bool cntRans = false;
	if (!constCount) {
		cntPal.assign(rowCnt.begin(), rowCnt.begin() + (ptrdiff_t)r);
		std::sort(cntPal.begin(), cntPal.end());
		cntPal.erase(std::unique(cntPal.begin(), cntPal.end()), cntPal.end());
		cntRans = cntPal.size() >= 2u && cntPal.size() <= 64u;
	}
	std::vector<uint8_t> escFlags;
	if (anyEscape) {
		escFlags.resize(r, 0u);
		for (size_t k = 0; k < r; ++k)
			escFlags[k] = (basePos + posOfK(plan.k[rowStart[k]], E) != notes[rowStart[k]].pos) ? 1u : 0u;
	}
	putVar(out, q0);
	putVar(out, G);
	putVar(out, R);
	putVar(out, (uint64_t)r);
	out.push_back(3u);
	if (constCount) {
		out.push_back(0u);
		putVar(out, rowCnt[0]);
	} else if (cntRans) {
		const uint32_t Kc = (uint32_t)cntPal.size();
		out.push_back(1u);
		putVar(out, (uint64_t)Kc);
		putVar(out, cntPal[0]);
		for (size_t i = 1u; i < cntPal.size(); ++i) putVar(out, cntPal[i] - cntPal[i - 1u]);
		std::vector<uint8_t> ids(r);
		for (size_t k = 0; k < r; ++k)
			ids[k] = (uint8_t)(std::lower_bound(cntPal.begin(), cntPal.end(), rowCnt[k]) - cntPal.begin());
		std::vector<uint8_t> payload;
		if (!soaOrder1RansEncode(ids.data(), (uint32_t)r, Kc, payload)) return false;
		out.insert(out.end(), payload.begin(), payload.end());
	} else {
		out.push_back(2u);
		for (size_t k = 0; k < r; ++k) putVar(out, rowCnt[k]);
	}
	if (r > 1u) {
		putVar(out, (uint64_t)gapPal.size());
		for (uint64_t g : gapPal) putVar(out, g);
		if (gapPal.size() > 1u) {
			std::vector<uint8_t> ids(r - 1u);
			for (size_t i = 0; i + 1u < r; ++i)
				ids[i] = (uint8_t)(std::lower_bound(gapPal.begin(), gapPal.end(), gaps[i]) - gapPal.begin());
			std::vector<uint8_t> payload;
			if (!soaOrder1RansEncode(ids.data(), (uint32_t)(r - 1u), (uint32_t)gapPal.size(), payload))
				return false;
			out.insert(out.end(), payload.begin(), payload.end());
		}
	}
	if (anyEscape) {
		if (r >= 2u) {
			std::vector<uint8_t> payload;
			if (!soaOrder1RansEncode(escFlags.data(), (uint32_t)r, 2u, payload)) return false;
			out.insert(out.end(), payload.begin(), payload.end());
		}
		for (size_t k = 0; k < r; ++k) {
			if (!escFlags[k]) continue;
			const uint64_t bits = bitsOf(notes[rowStart[k]].pos);
			for (int b = 0; b < 8; ++b) out.push_back((uint8_t)((bits >> (8 * b)) & 0xFFu));
		}
	}
	return true;
}

static bool encodePos(const Note* notes, size_t n, double basePos, int& E, PosPlan& plan,
							  std::vector<uint8_t>& out, bool& anyEscape) {
	out.clear();
	E = 0;
	plan = PosPlan();
	anyEscape = false;
	if (n == 0) return true;
	auto rawFallback = [&]() -> bool {
		plan.rowForm = false;
		plan.tickForm = false;
		BitWriter rw;
		for (size_t i = 0; i < n; ++i) rw.put64(bitsOf(notes[i].pos));
		rw.flush();
		out = std::move(rw.out);
		return false;
	};
	if (n >= 256) {
		bool uniformTick = false;
		int64_t tickFirst = 0, tickSecond = 0;
		if (tickOfPos(notes[0].pos, tickFirst) && tickOfPos(notes[1].pos, tickSecond)
				&& tickSecond > tickFirst) {
			const uint64_t gapU = (uint64_t)tickSecond - (uint64_t)tickFirst;
			if (gapU <= (uint64_t)INT64_MAX) {
				const int64_t gap = (int64_t)gapU;
				const int64_t limit = 1200000000000000LL;
				const uint64_t tail = (uint64_t)(n - 1);
				uniformTick = true;
				if (tickFirst < -limit || tickFirst > limit
						|| tail > (uint64_t)(2 * limit) / (uint64_t)gap) uniformTick = false;
				int64_t lastTick = 0;
				if (uniformTick) {
					lastTick = tickFirst + (int64_t)(tail * (uint64_t)gap);
					if (lastTick < -limit || lastTick > limit) uniformTick = false;
				}
				if (uniformTick) {
					uint64_t prevBits = 0;
					size_t i = 0;
					int64_t tickIter = tickFirst;
					const int64_t step = gap;
					for (; i + 3 < n; i += 4) {
						uint64_t b0 = 0, b1 = 0, b2 = 0, b3 = 0;
						posBitsOfTickPair(tickIter, tickIter + step, b0, b1);
						posBitsOfTickPair(tickIter + step * 2, tickIter + step * 3, b2, b3);
						if (b0 != bitsOf(notes[i].pos) || b1 != bitsOf(notes[i + 1].pos)
								|| b2 != bitsOf(notes[i + 2].pos) || b3 != bitsOf(notes[i + 3].pos)
								|| b1 == b0 || b2 == b1 || b3 == b2
								|| (i > 0 && b0 == prevBits)) {
							uniformTick = false;
							break;
						}
						prevBits = b3;
						tickIter += step * 4;
					}
					for (; uniformTick && i + 1 < n; i += 2) {
						uint64_t b0 = 0, b1 = 0;
						posBitsOfTickPair(tickIter, tickIter + step, b0, b1);
						if (b0 != bitsOf(notes[i].pos) || b1 != bitsOf(notes[i + 1].pos)
								|| b1 == b0 || (i > 0 && b0 == prevBits)) {
							uniformTick = false;
							break;
						}
						prevBits = b1;
						tickIter += step * 2;
					}
					if (uniformTick && i < n) {
						const uint64_t b = bitsOf(posOfTick(tickIter));
						if (b != bitsOf(notes[i].pos) || b == prevBits) uniformTick = false;
					}
				}
				if (uniformTick) {
					int64_t baseTick = 0;
					uniformTick = tickOfPos(basePos, baseTick)
						&& !((baseTick > 0 && tickFirst < INT64_MIN + baseTick)
							|| (baseTick < 0 && tickFirst > INT64_MAX + baseTick));
					if (uniformTick) {
						putUniformTickBwtHeader(out, tickFirst - baseTick, (uint64_t)n, 1u,
							(uint64_t)gap);
						plan.rowForm = true;
						plan.tickForm = true;
						return true;
					}
				}
			}
		}
		std::vector<uint8_t> bwt;
		if (encodePosTickBwt(notes, n, basePos, 256, bwt) && bwt.size() <= n * 8u) {
			out = std::move(bwt);
			plan.rowForm = true;
			plan.tickForm = true;
			return true;
		}
	}
	// Choose the position form from one capability check, then build only that
	// form. Tick rows use the tick coder; other rows use the rANS row coder.
	{
		std::vector<int64_t> tickRows;
		std::vector<uint64_t> tickCounts;
		if (collectTickRows(notes, n, tickRows, tickCounts)) {
			std::vector<uint8_t> tick;
			if (encodePosTick(notes, n, tick) && tick.size() <= n * 8u) {
				out = std::move(tick);
				plan.rowForm = true;
				plan.tickForm = true;
				anyEscape = false;
				return true;
			}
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


	std::vector<uint64_t> gaps;
	gaps.reserve(r > 1 ? r - 1 : 0);
	for (size_t k = 1; k < r; ++k) {
		const uint64_t g = rowQ[k] >= rowQ[k - 1] ? rowQ[k] - rowQ[k - 1] : 0;
		gaps.push_back(g);
	}
	std::vector<uint8_t> rowRans;
	if (encodePosRowRans(notes, n, basePos, E, plan, r, rowQ[0], plan.gridG, plan.gridR,
			rowStart, rowCnt, gaps, anyEscape, rowRans) && rowRans.size() <= n * 8u) {
		out = std::move(rowRans);
		plan.rowForm = true;
		plan.tickForm = false;
		return true;
	}
	std::vector<uint8_t> compact;
	encodePosCompact(notes, n, E, plan, anyEscape, compact);
	if (compact.size() <= n * 8u) {
		out = std::move(compact);
		plan.rowForm = false;
		plan.tickForm = false;
		return true;
	}
	return rawFallback();
}

template <class Target>
static bool decodePosRowRansIntoTarget(const uint8_t* p, const uint8_t* end, size_t n, int E,
		uint16_t flags, double basePos, uint64_t q0, uint64_t G, uint64_t R,
		size_t r, Target& out) {
	if (E < 0 || E > 62 || r == 0u || r > n || G == 0) return false;
	if (p >= end) return false;
	const uint8_t countTag = *p++;
	std::vector<uint64_t> counts(r, 0u);
	if (countTag == 0u) {
		uint64_t c = 0;
		if (!getVar(p, end, c) || c == 0u || c > n) return false;
		for (size_t k = 0; k < r; ++k) counts[k] = c;
	} else if (countTag == 1u) {
		uint64_t kc = 0;
		if (!getVar(p, end, kc) || kc < 2u || kc > 64u || r < 2u) return false;
		const uint32_t Kc = (uint32_t)kc;
		std::vector<uint64_t> cpal(Kc);
		uint64_t prev = 0;
		for (uint32_t s = 0; s < Kc; ++s) {
			uint64_t v = 0;
			if (!getVar(p, end, v)) return false;
			if (s == 0u) {
				if (v == 0u) return false;
				prev = v;
			} else {
				if (v == 0u || v > UINT64_MAX - prev) return false;
				prev += v;
			}
			if (prev > n) return false;
			cpal[s] = prev;
		}
		NoteSoaOrder1RansDecoder dec;
		if (!dec.begin(p, end, Kc, (uint32_t)r)) return false;
		for (size_t k = 0; k < r; ++k) {
			uint32_t sym = 0;
			if (!dec.next(sym) || sym >= Kc) return false;
			counts[k] = cpal[sym];
		}
		if (!dec.done()) return false;
	} else if (countTag == 2u) {
		for (size_t k = 0; k < r; ++k) {
			uint64_t c = 0;
			if (!getVar(p, end, c) || c == 0u || c > n) return false;
			counts[k] = c;
		}
	} else {
		return false;
	}
	std::vector<uint64_t> gapPal;
	std::vector<uint8_t> gapSyms;
	if (r > 1u) {
		uint64_t kv = 0;
		if (!getVar(p, end, kv) || kv == 0u || kv > 64u) return false;
		const uint32_t K = (uint32_t)kv;
		gapPal.resize(K);
		uint64_t prev = 0;
		for (uint32_t s = 0; s < K; ++s) {
			uint64_t g = 0;
			if (!getVar(p, end, g)) return false;
			if (s > 0u && g <= prev) return false;
			if (g > (uint64_t)INT64_MAX) return false;
			prev = g;
			gapPal[s] = g;
		}
		if (K > 1u) {
			if (r < 3u) return false;
			NoteSoaOrder1RansDecoder gdec;
			if (!gdec.begin(p, end, K, (uint32_t)(r - 1u))) return false;
			gapSyms.resize(r - 1u);
			for (size_t i = 0; i + 1u < r; ++i) {
				uint32_t sym = 0;
				if (!gdec.next(sym) || sym >= K) return false;
				gapSyms[i] = (uint8_t)sym;
			}
			if (!gdec.done()) return false;
		}
	}
	uint64_t total = 0;
	for (uint64_t c : counts) {
		if (c == 0u || c > (uint64_t)n || total > (uint64_t)n - c) return false;
		total += c;
	}
	if (total != (uint64_t)n) return false;
	std::vector<uint8_t> escFlags;
	if (flags & kFlagPosEscapes) {
		escFlags.assign(r, 0u);
		if (r == 1u) {
			escFlags[0] = 1u;
		} else {
			NoteSoaOrder1RansDecoder edec;
			if (!edec.begin(p, end, 2u, (uint32_t)r)) return false;
			for (size_t k = 0; k < r; ++k) {
				uint32_t sym = 0;
				if (!edec.next(sym) || sym > 1u) return false;
				escFlags[k] = (uint8_t)sym;
			}
			if (!edec.done()) return false;
		}
	}
	std::vector<uint64_t> rowBits(r, 0u);
	uint64_t q = q0;
	for (size_t k = 0; k < r; ++k) {
		if (k > 0u) {
			const uint64_t g = gapPal.size() == 1u ? gapPal[0] : gapPal[gapSyms[k - 1u]];
			if (q > UINT64_MAX - g) return false;
			q += g;
		}
		if (q > (UINT64_MAX - R) / G) return false;
		const uint64_t uk = q * G + R;
		if (uk > (uint64_t)INT64_MAX) return false;
		rowBits[k] = bitsOf(basePos + posOfK((int64_t)uk, E));
	}
	if (flags & kFlagPosEscapes) {
		for (size_t k = 0; k < r; ++k) {
			if (!escFlags[k]) continue;
			if ((size_t)(end - p) < 8u) return false;
			rowBits[k] = readLE64(p);
			p += 8;
		}
	}
	if (p != end) return false;
	size_t ni = 0;
	for (size_t k = 0; k < r; ++k) {
		if (counts[k] > (uint64_t)(n - ni)) return false;
		const double dpos = doubleOf(rowBits[k]);
		for (uint64_t t = 0; t < counts[k]; ++t) out.setPos(ni++, dpos);
	}
	return ni == n;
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
		if (countMode == 3u) {
			if (!decodePosRowRansIntoTarget(p, end, n, E, flags, basePos, q0, G, R, r, out))
				return false;
			for (size_t i = 0; i < n; ++i)
				if (!std::isfinite(out.getPos(i))) return false;
			for (size_t i = 1; i < n; ++i)
				if (out.getPos(i) < out.getPos(i - 1)) return false;
			return true;
		}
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
		for (size_t k = 0; k < r; ++k) {
			if (rowQ[k] > (UINT64_MAX - R) / G) return false;
			const uint64_t uk = rowQ[k] * G + R;
			if (uk > (uint64_t)INT64_MAX) return false;
			rowQ[k] = bitsOf(basePos + posOfK((int64_t)uk, E));
		}
		if (flags & kFlagPosEscapes) {
			uint16_t escP = 1024;
			for (size_t k = 0; k < r; ++k) {
				if (ac.decBit(escP)) rowQ[k] = arithRawGet(ac, 64);
			}
		}
		if (ac.bad()) return false;
		size_t ni = 0;
		for (size_t k = 0; k < r; ++k) {
			if (counts[k] > (uint64_t)(n - ni)) return false;
			const double p = doubleOf(rowQ[k]);
			for (uint64_t t = 0; t < counts[k]; ++t) out.setPos(ni++, p);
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









struct DurRun {
	uint64_t len;
	uint64_t bits;
};

struct DurFreq {
	std::vector<std::pair<uint64_t, uint32_t>> items;
	std::unordered_map<uint64_t, uint32_t> big;
	size_t last = SIZE_MAX;
	bool useBig = false;
	size_t size() const { return useBig ? big.size() : items.size(); }
	void add(uint64_t b) {
		if (!useBig) {
			if (last < items.size() && items[last].first == b) {
				++items[last].second;
				return;
			}
			for (size_t i = 0; i < items.size(); ++i) {
				if (items[i].first == b) {
					++items[i].second;
					last = i;
					return;
				}
			}
			items.emplace_back(b, 1u);
			last = items.size() - 1;
			if (items.size() > 64) {
				big.reserve(items.size() * 2 + 1);
				for (const auto& kv : items) big.emplace(kv.first, kv.second);
				items.clear();
				useBig = true;
			}
			return;
		}
		++big[b];
	}
	template <class Fn>
	void each(Fn&& fn) const {
		if (useBig) {
			for (const auto& kv : big) fn(kv.first, kv.second);
		} else {
			for (const auto& kv : items) fn(kv.first, kv.second);
		}
	}
};

static void buildDurDict(const DurFreq& freq, std::vector<uint64_t>& dict) {
	std::vector<std::pair<uint32_t, uint64_t>> v;
	v.reserve(freq.size());
	freq.each([&](uint64_t b, uint32_t c) {
		if (doubleOf(b) > 0.0) v.emplace_back(c, b);
	});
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





static bool tryEncodeDurDyadic(const Note* notes, size_t n, const DurFreq& freq,
							   std::vector<uint8_t>& out) {
	int needE = 0;
	bool needOk = true;
	freq.each([&](uint64_t bits, uint32_t) {
		if (!needOk) return;
		const double d = doubleOf(bits);
		if (d == 0.0) return;
		int e = 0;
		const double frac = std::frexp(d, &e);
		uint64_t mant = (uint64_t)std::llround(std::ldexp(frac, 53));
		if (mant == 0) { needOk = false; return; }
		int tz = 0;
		while ((mant & 1u) == 0) { mant >>= 1; ++tz; }
		const int shift = e - 53 + tz;
		const int req = shift < 0 ? -shift : 0;
		if (req > needE) needE = req;
		if (needE > 62) needOk = false;
	});
	if (!needOk) return false;
	int bestE = -1;
	uint32_t G = 0;
	for (int E = needE; E <= 62; ++E) {
		const double scale = std::ldexp(1.0, E);
		bool ok = true;
		uint32_t g = 0;
		freq.each([&](uint64_t bits, uint32_t) {
			if (!ok) return;
			const double d = doubleOf(bits);
			if (d == 0.0) return;
			const double scaled = d * scale;
			if (!(scaled > 0.0) || scaled > 4294967295.0 || !std::isfinite(scaled)) { ok = false; return; }
			const int64_t k = std::llround(scaled);
			if (k <= 0 || k > (int64_t)UINT32_MAX || posOfK(k, E) != d) { ok = false; return; }
			uint32_t x = (uint32_t)k;
			while (x) { const uint32_t t = g % x; g = x; x = t; }
		});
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

static bool tryEncodeDurRle(const Note* notes, size_t n, const DurFreq& freq,
							const std::vector<DurRun>& knownRuns, bool runsValid,
							std::vector<uint8_t>& out) {
	if (n == 0 || freq.size() > 63) return false;
	std::vector<std::pair<uint32_t, uint64_t>> vals;
	vals.reserve(freq.size());
	freq.each([&](uint64_t b, uint32_t c) { vals.emplace_back(c, b); });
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
	if (runsValid) {
		if (knownRuns.empty()) return false;
		out.clear();
		out.push_back(0x60u);
		out.push_back((uint8_t)dict.size());
		for (uint64_t b : dict)
			for (int k = 0; k < 8; ++k) out.push_back((uint8_t)(b >> (8 * k)));
		putVar(out, (uint64_t)knownRuns.size());
		uint64_t lastBits = 0;
		uint8_t lastId = 0;
		bool haveLast = false;
		for (const DurRun& r : knownRuns) {
			if (!haveLast || r.bits != lastBits) {
				auto it = std::lower_bound(lookup.begin(), lookup.end(), r.bits,
					[](const std::pair<uint64_t, uint8_t>& e, uint64_t v) { return e.first < v; });
				if (it == lookup.end() || it->first != r.bits) return false;
				lastBits = r.bits;
				lastId = it->second;
				haveLast = true;
			}
			putVar(out, r.len);
			out.push_back(lastId);
		}
		return true;
	}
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

static inline size_t minDenseDurStreamBytes(size_t n) {
	return 1u + (n + 7u) / 8u;
}

static void encodeDur(const Note* notes, size_t n, std::vector<uint8_t>& out, bool& raw, uint64_t& constBits,
		const uint64_t* globalDur, size_t globalDurCount) {
	constBits = n ? bitsOf(notes[0].dur) : 0;
	bool allSame = true;
	for (size_t i = 1; i < n; ++i)
		if (bitsOf(notes[i].dur) != constBits) { allSame = false; break; }
	if (allSame && n) { out.clear(); raw = false; return; }

	DurFreq freq;
	freq.items.reserve(64);
	std::vector<DurRun> runs;
	runs.reserve(64);
	bool runsValid = true;
	uint64_t runBits = 0, runLen = 0;
	for (size_t i = 0; i < n; ++i) {
		const uint64_t b = bitsOf(notes[i].dur);
		freq.add(b);
		if (i == 0) {
			runBits = b;
			runLen = 1;
		} else if (b == runBits) {
			++runLen;
		} else {
			if (runsValid) {
				if (runs.size() < 65536u) runs.push_back(DurRun{ runLen, runBits });
				else {
					runsValid = false;
					std::vector<DurRun>().swap(runs);
				}
			}
			runBits = b;
			runLen = 1;
		}
	}
	if (n && runsValid) runs.push_back(DurRun{ runLen, runBits });
	std::vector<uint8_t> dyadic;
	const bool haveDyadic = tryEncodeDurDyadic(notes, n, freq, dyadic);
	std::vector<uint8_t> rle;
	const bool haveRle = tryEncodeDurRle(notes, n, freq, runs, runsValid, rle);
	std::vector<uint8_t> best;
	if (haveDyadic) best = std::move(dyadic);
	if (haveRle && (best.empty() || rle.size() < best.size())) best = std::move(rle);
	const size_t streamFloor = minDenseDurStreamBytes(n);
	if (!best.empty() && best.size() <= streamFloor && best.size() < n * 8u) {
		out = std::move(best);
		raw = false;
		return;
	}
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



















static constexpr uint8_t kPlaneLzpMode = 0x10u;
static constexpr uint8_t kPlaneMatchMode = 0x18u;
static constexpr uint8_t kPlaneRansMode = 0x68u;

static inline size_t order1VarSize(uint64_t v) {
	size_t n = 1u;
	while (v >= 0x80u) {
		v >>= 7u;
		++n;
	}
	return n;
}

// Build static order-1 frequency tables and their sparse header. The header
// stores the first symbol byte, then for each context c: the number of present
// next symbols, and for each one an ascending symbol delta plus its normalized
// frequency. Frequencies are normalized to M = 1 << scaleBits with at least 1
// for each present symbol.
static bool soaOrder1Prepare(const uint8_t* syms, uint32_t count, uint32_t K,
		std::vector<uint16_t>& freq, std::vector<uint16_t>& cum, std::vector<uint8_t>& header) {
	header.clear();
	freq.clear();
	cum.clear();
	if (!syms || count < 2u || K < 2u || K > 255u) return false;
	const uint32_t first = syms[0];
	if (first >= K) return false;
	const uint32_t scaleBits = noteSoaFreqScaleBits(K);
	const uint32_t M = 1u << scaleBits;
	std::vector<uint32_t> cnt((size_t)K * (size_t)K, 0u);
	for (uint32_t i = 1u; i < count; ++i) {
		const uint32_t a = syms[i - 1u], b = syms[i];
		if (a >= K || b >= K) return false;
		++cnt[(size_t)a * K + b];
	}
	try {
		freq.assign((size_t)K * (size_t)K, 0u);
		cum.assign((size_t)K * (size_t)K, 0u);
	} catch (...) {
		return false;
	}
	header.reserve((size_t)K * 4u + 16u);
	header.push_back((uint8_t)first);
	for (uint32_t c = 0; c < K; ++c) {
		uint32_t d = 0u, total = 0u;
		for (uint32_t s = 0; s < K; ++s) {
			const uint32_t v = cnt[(size_t)c * K + s];
			if (v) {
				++d;
				total += v;
			}
		}
		putVar(header, d);
		if (d == 0u) continue;
		if (d > M) return false;
		const uint32_t rem = M - d;
		uint32_t used = 0u;
		for (uint32_t s = 0; s < K; ++s) {
			const uint32_t v = cnt[(size_t)c * K + s];
			if (!v) continue;
			const uint32_t add = (uint32_t)(((uint64_t)v * (uint64_t)rem) / (uint64_t)total);
			freq[(size_t)c * K + s] = (uint16_t)(1u + add);
			used += add;
		}
		uint32_t extra = rem - used;
		for (uint32_t s = 0; s < K && extra > 0u; ++s) {
			if (cnt[(size_t)c * K + s]) {
				++freq[(size_t)c * K + s];
				--extra;
			}
		}
		if (extra != 0u) return false;
		uint32_t acc = 0u, prevSym = 0u;
		bool firstSym = true;
		for (uint32_t s = 0; s < K; ++s) {
			if (!cnt[(size_t)c * K + s]) continue;
			cum[(size_t)c * K + s] = (uint16_t)acc;
			acc += freq[(size_t)c * K + s];
			const uint32_t delta = firstSym ? s : (s - prevSym);
			putVar(header, delta);
			putVar(header, freq[(size_t)c * K + s]);
			firstSym = false;
			prevSym = s;
		}
		if (acc != M) return false;
	}
	return true;
}

// Static order-1 byte-rANS encoder. It writes the sparse table header, then a
// varint stream length, then the 4-byte final state and renormalization bytes.
static bool soaOrder1RansEncode(const uint8_t* syms, uint32_t count, uint32_t K,
		std::vector<uint8_t>& out) {
	out.clear();
	std::vector<uint16_t> freq, cum;
	std::vector<uint8_t> header;
	if (!soaOrder1Prepare(syms, count, K, freq, cum, header)) return false;
	const uint32_t scaleBits = noteSoaFreqScaleBits(K);
	std::vector<uint8_t> rev;
	rev.reserve((size_t)count / 2u + 8u);
	uint32_t x = kNoteSoaRangeRansL;
	for (uint32_t i = count; i > 1u;) {
		--i;
		const uint32_t ctx = syms[i - 1u];
		const uint32_t id = syms[i];
		const size_t idx = (size_t)ctx * K + id;
		const uint32_t f = freq[idx];
		const uint32_t c = cum[idx];
		if (f == 0u) return false;
		const uint32_t xMax = ((((1u << 23u) >> scaleBits) << 8u) * f);
		while (x >= xMax) {
			rev.push_back((uint8_t)(x & 0xFFu));
			x >>= 8u;
		}
		uint32_t q = 0u, r = 0u;
		if (f == 1u) {
			q = x;
		} else {
			const uint32_t rcp = (uint32_t)(0x100000000ull / (uint64_t)f);
			q = (uint32_t)(((uint64_t)x * (uint64_t)rcp) >> 32u);
			r = x - q * f;
			if (r >= f) {
				++q;
				r -= f;
			}
		}
		x = (q << scaleBits) + r + c;
	}
	const size_t used = rev.size();
	out.reserve(header.size() + 4u + used + 8u);
	out.insert(out.end(), header.begin(), header.end());
	putVar(out, 4u + (uint64_t)used);
	const size_t base = out.size();
	out.resize(base + 4u + used);
	out[base] = (uint8_t)(x & 0xFFu);
	out[base + 1u] = (uint8_t)((x >> 8u) & 0xFFu);
	out[base + 2u] = (uint8_t)((x >> 16u) & 0xFFu);
	out[base + 3u] = (uint8_t)((x >> 24u) & 0xFFu);
	for (size_t i = 0; i < used; ++i)
		out[base + 4u + i] = rev[used - 1u - i];
	return true;
}

// Estimate the encoded payload size without producing the bitstream. Used by
// the plane selector to compare plans from cheap statistics.
static bool soaOrder1EstimateBytes(const uint8_t* syms, uint32_t count, uint32_t K,
		size_t& outBytes) {
	std::vector<uint16_t> freq, cum;
	std::vector<uint8_t> header;
	if (!soaOrder1Prepare(syms, count, K, freq, cum, header)) return false;
	const double logM = (double)noteSoaFreqScaleBits(K);
	double bits = 0.0;
	for (uint32_t i = 1u; i < count; ++i) {
		const uint32_t f = freq[(size_t)syms[i - 1u] * K + syms[i]];
		if (f == 0u) return false;
		bits += logM - std::log2((double)f);
	}
	const size_t streamBytes = 4u + (size_t)std::ceil(bits / 8.0) + 1u;
	outBytes = header.size() + order1VarSize(streamBytes) + streamBytes;
	return true;
}

// Hash-based match coder for paletted planes: copies from an earlier offset
// (window 4095 ids, length 3..258) instead of using one fixed lag. Format:
//   [0] 0x18, [1] (palMode << 6) | (K - 1), optional delta palette,
//   varint tokenCount, then bit-packed tokens: flag 0 + id, or flag 1 +
//   12-bit offset + 8-bit (len - 3).
static void planeMatchTokens(const std::vector<uint8_t>& ids, uint32_t K,
		std::vector<uint32_t>& tokens) {
	tokens.clear();
	const size_t n = ids.size();
	if (n < 32u || K < 2u || K > 64u) return;
	const int pbits = ceilLog2(K);
	constexpr size_t kWindow = 4095u;
	constexpr int kOffsetBits = 12;
	constexpr size_t kMaxLen = 258u;
	constexpr size_t kHashSize = 1u << 14;
	std::vector<uint32_t> head(kHashSize, 0);
	auto hashAt = [&](size_t i) -> uint32_t {
		const uint32_t ctx = ((uint32_t)ids[i] << 6u) | (uint32_t)ids[i + 1u];
		return (ctx * 2654435761u) & (uint32_t)(kHashSize - 1u);
	};
	const size_t matchBits = 1u + (size_t)kOffsetBits + 8u;
	const size_t litBits = 1u + (size_t)pbits;
	size_t i = 0;
	while (i < n) {
		size_t bestLen = 0;
		size_t bestOff = 0;
		if (i + 1u < n) {
			const uint32_t h = hashAt(i);
			const uint32_t candPlus = head[h];
			head[h] = (uint32_t)(i + 1u);
			if (candPlus != 0u) {
				const size_t cand = (size_t)(candPlus - 1u);
				if (cand < i && i - cand <= kWindow) {
					const size_t limit = std::min(kMaxLen, n - i);
					size_t len = 0;
					while (len < limit && ids[cand + len] == ids[i + len]) ++len;
					if (len >= 3u && len * litBits > matchBits) {
						bestLen = len;
						bestOff = i - cand;
					}
				}
			}
		}
		if (bestLen > 0) {
			tokens.push_back(0x80000000u | ((uint32_t)(bestLen - 3u) << 12u)
				| (uint32_t)bestOff);
			for (size_t k = 1; k < bestLen; ++k)
				if (i + k + 1u < n) head[hashAt(i + k)] = (uint32_t)(i + k + 1u);
			i += bestLen;
		} else {
			tokens.push_back(ids[i]);
			++i;
		}
	}
}

static bool encodePlaneMatchesWithTokens(const std::vector<uint8_t>& ids,
		const std::vector<uint32_t>& distinct, const std::vector<uint32_t>& tokens,
		std::vector<uint8_t>& out) {
	const size_t n = ids.size();
	if (n < 32u || n > 0xFFFFFFF0u || distinct.size() < 2u || distinct.size() > 64u) return false;
	const uint32_t K = (uint32_t)distinct.size();
	const int pbits = ceilLog2(K);
	BitWriter w;
	for (uint32_t tok : tokens) {
		if (tok & 0x80000000u) {
			w.put(1u, 1);
			w.put(tok & 0xFFFu, 12);
			w.put((tok >> 12u) & 0xFFu, 8);
		} else {
			w.put(0u, 1);
			w.put(tok, pbits);
		}
	}
	w.flush();
	out.clear();
	bool implicit = true;
	for (size_t s = 0; s < distinct.size(); ++s)
		if (distinct[s] != (uint32_t)s) { implicit = false; break; }
	const uint8_t palMode = implicit ? 0u : 1u;
	out.push_back(kPlaneMatchMode);
	out.push_back((uint8_t)((palMode << 6) | (K - 1u)));
	if (!implicit) {
		putVar(out, distinct[0]);
		for (size_t s = 1u; s < distinct.size(); ++s)
			putVar(out, distinct[s] - distinct[s - 1u]);
	}
	putVar(out, (uint64_t)tokens.size());
	out.insert(out.end(), w.out.begin(), w.out.end());
	return true;
}

#if defined(CHART_FILE_TEST)
[[maybe_unused]] static bool encodePlaneMatches(const std::vector<uint8_t>& ids,
		const std::vector<uint32_t>& distinct, std::vector<uint8_t>& out) {
	const size_t n = ids.size();
	if (n < 32u || n > 0xFFFFFFF0u || distinct.size() < 2u || distinct.size() > 64u) return false;
	std::vector<uint32_t> tokens;
	planeMatchTokens(ids, (uint32_t)distinct.size(), tokens);
	return encodePlaneMatchesWithTokens(ids, distinct, tokens, out);
}
#endif

static void encodePlane(const uint32_t* v, size_t n, int field, std::vector<uint8_t>& out) {
	uint32_t maxV = 0;
	bool seen[256] = {};
	for (size_t i = 0; i < n; ++i) {
		const uint32_t x = v[i];
		if (x > maxV) maxV = x;
		if (x <= 255u) seen[x] = true;
	}
	std::vector<uint32_t> distinct;
	if (maxV <= 255u) {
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



	uint8_t mode;
	size_t bestBytes = rawBytes;
	if (paletted && paletteBytes <= fixedBytes && paletteBytes <= rawBytes) {
		mode = 0; bestBytes = paletteBytes;
	}
	else if (fixedBytes <= rawBytes) { mode = 1; bestBytes = fixedBytes; }
	else mode = 2;
	const size_t bitpackBytes = bestBytes;

	// Part 2 plane selector: compare cheap size probes (fixed-lag predictor,
	// order-1 rANS entropy, hash match tokens) and build only the best plan.
	if (paletted && n >= 2) {
		const uint32_t K = (uint32_t)distinct.size();
		bool implicit = true;
		for (size_t i = 0; i < distinct.size(); ++i)
			if (distinct[i] != (uint32_t)i) { implicit = false; break; }
		const uint8_t palMode = implicit ? 0u : 1u;
		const int pbits = ceilLog2(K);
		size_t palVarBytes = 0u;
		if (!implicit) {
			palVarBytes += order1VarSize(distinct[0]);
			for (size_t i = 1u; i < distinct.size(); ++i)
				palVarBytes += order1VarSize(distinct[i] - distinct[i - 1u]);
		}
		auto buildLzp = [&](size_t lag, size_t misCount, std::vector<uint8_t>& o) {
			o.clear();
			o.push_back(kPlaneLzpMode);
			o.push_back((uint8_t)((palMode << 6) | (K - 1u)));
			if (!implicit) {
				putVar(o, distinct[0]);
				for (size_t i = 1u; i < distinct.size(); ++i)
					putVar(o, distinct[i] - distinct[i - 1u]);
			}
			putVar(o, (uint64_t)lag);
			putVar(o, (uint64_t)misCount);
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
			o.insert(o.end(), w.out.begin(), w.out.end());
		};

		enum PlanePlan { kPlanBitpack, kPlanLzp, kPlanMatch, kPlanRans };
		PlanePlan plan = kPlanBitpack;
		size_t bestEst = bitpackBytes;
		size_t bestLag = 0, bestMis = 0;

		// Probe 1: fixed-lag predictor size from the best lag.
		{
			bestLag = findBestLag(ids, K, 64, 2, &bestMis);
			if (bestLag > 0) {
				uint64_t bits = (uint64_t)bestLag * (uint64_t)pbits;
				size_t run = 0, actualMis = 0;
				for (size_t i = bestLag; i < n; ++i) {
					if (ids[i] == ids[i - bestLag]) ++run;
					else {
						bits += (uint64_t)order1VarSize(run) * 8u + (uint64_t)pbits;
						++actualMis;
						run = 0;
					}
				}
				bestMis = actualMis;
				const size_t lzpEst = 2u + palVarBytes + order1VarSize(bestLag)
					+ order1VarSize(actualMis) + (size_t)((bits + 7u) / 8u);
				if (lzpEst < bestEst) {
					plan = kPlanLzp;
					bestEst = lzpEst;
				}
			}
		}
		// A tiny LZP stream cannot lose much to the other plans; skip the
		// match and entropy probes for periodic planes.
		if (plan == kPlanLzp && bestEst <= 24u) {
			std::vector<uint8_t> cand;
			buildLzp(bestLag, bestMis, cand);
			if (cand.size() <= bitpackBytes) {
				out = std::move(cand);
				return;
			}
			plan = kPlanBitpack;
			bestEst = bitpackBytes;
		}

		// Probe 2: order-1 rANS payload estimate.
		{
			size_t payloadEst = 0u;
			if (n <= 0xFFFFFFFFu
					&& soaOrder1EstimateBytes(ids.data(), (uint32_t)n, K, payloadEst)) {
				size_t hdr = 1u + order1VarSize(K);
				for (uint32_t d : distinct) hdr += order1VarSize(d);
				const size_t ransEst = hdr + payloadEst;
				if (ransEst < bestEst) {
					plan = kPlanRans;
					bestEst = ransEst;
				}
			}
		}
		if (plan == kPlanRans && bestEst <= 24u) {
			std::vector<uint8_t> payload, cand;
			if (soaOrder1RansEncode(ids.data(), (uint32_t)n, K, payload)) {
				cand.reserve(1u + 8u + payload.size());
				cand.push_back(kPlaneRansMode);
				putVar(cand, K);
				for (uint32_t d : distinct) putVar(cand, d);
				cand.insert(cand.end(), payload.begin(), payload.end());
				if (cand.size() <= bitpackBytes) {
					out = std::move(cand);
					return;
				}
			}
			plan = kPlanBitpack;
			bestEst = bitpackBytes;
		}

		// Probe 3: hash match tokens (exact size without writing bits). When
		// rANS is already under 75% of bitpack, skip the match probe and build
		// the rANS stream directly.
		std::vector<uint32_t> matchTokens;
		const bool skipMatchProbe = (plan == kPlanRans
			&& bestEst <= bitpackBytes - bitpackBytes / 4u);
		if (!skipMatchProbe && n >= 32u && n <= 0xFFFFFFF0u) {
			planeMatchTokens(ids, K, matchTokens);
			size_t mbits = 0u;
			for (uint32_t tok : matchTokens)
				mbits += (tok & 0x80000000u) ? 21u : (size_t)(1 + pbits);
			const size_t matchEst = 2u + palVarBytes + order1VarSize(matchTokens.size())
				+ (size_t)((mbits + 7u) / 8u);
			if (matchEst < bestEst) {
				plan = kPlanMatch;
				bestEst = matchEst;
			}
		}

		if (plan == kPlanLzp) {
			std::vector<uint8_t> cand;
			buildLzp(bestLag, bestMis, cand);
			if (cand.size() <= bitpackBytes) {
				out = std::move(cand);
				return;
			}
		} else if (plan == kPlanMatch) {
			std::vector<uint8_t> cand;
			if (encodePlaneMatchesWithTokens(ids, distinct, matchTokens, cand)
					&& cand.size() <= bitpackBytes) {
				out = std::move(cand);
				return;
			}
		} else if (plan == kPlanRans) {
			std::vector<uint8_t> payload, cand;
			if (soaOrder1RansEncode(ids.data(), (uint32_t)n, K, payload)) {
				cand.reserve(1u + 8u + payload.size());
				cand.push_back(kPlaneRansMode);
				putVar(cand, K);
				for (uint32_t d : distinct) putVar(cand, d);
				cand.insert(cand.end(), payload.begin(), payload.end());
				if (cand.size() <= bitpackBytes) {
					out = std::move(cand);
					return;
				}
			}
		}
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
	if (data && bytes >= 2 && data[0] == kPlaneMatchMode) {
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
		uint64_t tokenCount = 0;
		if (!getVar(p, end, tokenCount) || tokenCount == 0 || tokenCount > (uint64_t)n) return false;
		const int pbits = ceilLog2(count);
		BitReader r(p, (size_t)(end - p));
		std::vector<uint8_t> outIds;
		outIds.reserve(n);
		for (uint64_t t = 0; t < tokenCount; ++t) {
			if (outIds.size() >= n) return false;
			if (r.get(1)) {
				const uint32_t off = r.get(12);
				const uint32_t len = r.get(8) + 3u;
				if (!r.ok || off == 0 || off > outIds.size()
						|| len > (uint32_t)(n - outIds.size())) return false;
				for (uint32_t k = 0; k < len; ++k)
					outIds.push_back(outIds[outIds.size() - off]);
			} else {
				const uint32_t id = r.get(pbits);
				if (!r.ok || id >= count) return false;
				outIds.push_back((uint8_t)id);
			}
		}
		if (!r.ok || outIds.size() != n) return false;
		if ((r.bit + 7u) / 8u != (uint64_t)(end - p)) return false;
		for (size_t i = 0; i < n; ++i)
			if (!set(i, pal[outIds[i]])) return false;
		return true;
	}
	if (data && bytes >= 2 && data[0] == kPlaneRansMode) {
		const uint8_t* p = data + 1;
		const uint8_t* const end = data + bytes;
		uint64_t count = 0;
		if (!getVar(p, end, count) || count < 2 || count > 64) return false;
		for (uint32_t i = 0; i < (uint32_t)count; ++i) {
			uint64_t v = 0;
			if (!getVar(p, end, v) || v > 0xFFFFFFFFull) return false;
			pal[i] = (uint32_t)v;
		}
		if (n > 0xFFFFFFFFu) return false;
		NoteSoaOrder1RansDecoder dec;
		if (!dec.begin(p, end, (uint32_t)count, (uint32_t)n)) return false;
		for (size_t i = 0; i < n; ++i) {
			uint32_t id = 0;
			if (!dec.next(id) || id >= count) return false;
			if (!set(i, pal[id])) return false;
		}
		return p == end && dec.done();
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
	appendLE64(meta, bitsOf(notes[0].pos));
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
	order[taskCount++] = 0;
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


















struct DecodeScratch {
	std::unique_ptr<uint8_t[]> idxIds;
	std::unique_ptr<uint8_t[]> laneIds;
	size_t capacity = 0;
	size_t idxCapacity = 0;
	size_t laneCapacity = 0;

	bool ensure(size_t n, bool needIdx = true, bool needLane = true) {
		try {
			if (needIdx && n > idxCapacity) {
				idxIds.reset();
				idxCapacity = 0;
				std::unique_ptr<uint8_t[]> a(new uint8_t[n]);
				idxIds = std::move(a);
				idxCapacity = n;
			}
			if (needLane && n > laneCapacity) {
				laneIds.reset();
				laneCapacity = 0;
				std::unique_ptr<uint8_t[]> b(new uint8_t[n]);
				laneIds = std::move(b);
				laneCapacity = n;
			}
		} catch (...) {
			return false;
		}
		capacity = std::max(idxCapacity, laneCapacity);
		return true;
	}
};



template <bool MapPal>
static inline bool decodeLzpPayload(const uint8_t* p, const uint8_t* end, size_t n,
		size_t lag, size_t misCount, uint32_t count, const uint8_t* pal, uint8_t* ids) {
	auto outId = [&](uint32_t id) -> uint8_t {
		if constexpr (MapPal) return pal[id];
		else return (uint8_t)id;
	};
	const int pbits = ceilLog2(count);
	BitReader r(p, (size_t)(end - p));
	uint8_t window[64] = {};
	for (size_t i = 0; i < lag; ++i) {
		const uint32_t id = r.get(pbits);
		if (!r.ok || id >= count) return false;
		window[i] = (uint8_t)id;
		ids[i] = outId(id);
	}
	size_t pos = lag;
	size_t wi = 0;
	uint8_t seq[256];
	for (size_t e = 0; e < misCount; ++e) {
		const uint64_t run = r.getU();
		if (!r.ok || pos >= n || run >= (uint64_t)(n - pos)) return false;
		if (lag == 1 && run >= 16) {
			std::memset(ids + pos, outId(window[0]), (size_t)run);
			pos += (size_t)run;
		} else if (lag != 1 && run >= 256) {
			const size_t block = (sizeof(seq) / lag) * lag;
			size_t w = wi;
			for (size_t k = 0; k < block; ++k) {
				seq[k] = outId(window[w]);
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
				ids[pos++] = outId(window[wi]);
				if (++wi == lag) wi = 0;
			}
		}
		const uint32_t id = r.get(pbits);
		if (!r.ok || id >= count || pos >= n) return false;
		ids[pos++] = outId(id);
		window[wi] = (uint8_t)id;
		if (++wi == lag) wi = 0;
	}
	if (pos < n) {
		const size_t need = n - pos;
		if (lag == 1) {
			std::memset(ids + pos, outId(window[0]), need);
		} else {
			uint8_t cycle[64];
			for (size_t i = 0; i < lag; ++i) cycle[i] = outId(window[i]);
			size_t off = 0;
			if (wi != 0) {
				const size_t head = std::min<size_t>(need, lag - wi);
				std::memcpy(ids + pos, cycle + wi, head);
				off = head;
			}
			if (off < need) {
				uint8_t pat[256];
				const size_t block = (sizeof(pat) / lag) * lag;
				for (size_t b = 0; b < block; b += lag)
					std::memcpy(pat + b, cycle, lag);
				size_t left = need - off;
				size_t o = off;
				while (left >= block) {
					std::memcpy(ids + pos + o, pat, block);
					o += block;
					left -= block;
				}
				if (left) std::memcpy(ids + pos + o, pat, left);
			}
		}
		pos = n;
	}
	return r.ok && (r.bit + 7u) / 8u == (uint64_t)(end - p);
}

static inline bool decodeLzpImplicitIds(const uint8_t* data, size_t bytes, size_t n,
										uint8_t* ids) {
	if (!data || bytes < 2 || data[0] != kPlaneLzpMode) return false;
	const uint8_t* p = data + 1;
	const uint8_t* const end = data + bytes;
	const uint8_t meta = *p++;
	const uint32_t palMode = (uint32_t)(meta >> 6);
	const uint32_t count = (uint32_t)(meta & 0x3Fu) + 1u;
	if (palMode > 1 || count < 2 || count > 64) return false;
	uint8_t pal[64] = {};
	if (palMode == 0) {
		for (uint32_t i = 0; i < count; ++i) pal[i] = (uint8_t)i;
	} else {
		uint64_t v = 0;
		if (!getVar(p, end, v) || v > 255u) return false;
		pal[0] = (uint8_t)v;
		for (uint32_t i = 1; i < count; ++i) {
			uint64_t d = 0;
			if (!getVar(p, end, d) || d == 0 || d > 255u
					|| (uint64_t)pal[i - 1] + d > 255u) return false;
			pal[i] = (uint8_t)((uint64_t)pal[i - 1] + d);
		}
	}
	uint64_t lagv = 0, misv = 0;
	if (!getVar(p, end, lagv) || !getVar(p, end, misv)) return false;
	if (lagv < 1 || lagv > 64 || lagv > (uint64_t)n) return false;
	if (misv > (uint64_t)n - lagv) return false;
	if (palMode == 0)
		return decodeLzpPayload<false>(p, end, n, (size_t)lagv, (size_t)misv, count, pal, ids);
	return decodeLzpPayload<true>(p, end, n, (size_t)lagv, (size_t)misv, count, pal, ids);
}

static inline bool decodeMatchImplicitIds(const uint8_t* data, size_t bytes, size_t n,
										 uint8_t* ids) {
	if (!data || bytes < 2 || data[0] != kPlaneMatchMode) return false;
	const uint8_t* p = data + 1;
	const uint8_t* const end = data + bytes;
	const uint8_t meta = *p++;
	const uint32_t palMode = (uint32_t)(meta >> 6);
	const uint32_t count = (uint32_t)(meta & 0x3Fu) + 1u;
	if (palMode != 0 || count < 2 || count > 64) return false;
	uint64_t tokenCount = 0;
	if (!getVar(p, end, tokenCount) || tokenCount == 0 || tokenCount > (uint64_t)n) return false;
	const int pbits = ceilLog2(count);
	BitReader r(p, (size_t)(end - p));
	size_t pos = 0;
	for (uint64_t t = 0; t < tokenCount; ++t) {
		if (pos >= n) return false;
		if (r.get(1)) {
			const uint32_t off = r.get(12);
			const uint32_t len = r.get(8) + 3u;
			if (!r.ok || off == 0 || off > pos || len > n - pos) return false;
			for (uint32_t k = 0; k < len; ++k) {
				ids[pos] = ids[pos - off];
				++pos;
			}
		} else {
			const uint32_t id = r.get(pbits);
			if (!r.ok || id >= count) return false;
			ids[pos++] = (uint8_t)id;
		}
	}
	if (!r.ok || pos != n) return false;
	return (r.bit + 7u) / 8u == (uint64_t)(end - p);
}

static inline bool parseRansImplicitHeader(const uint8_t* data, size_t bytes,
		const uint8_t*& payload, uint32_t& count) {
	if (!data || bytes < 2 || data[0] != kPlaneRansMode) return false;
	const uint8_t* p = data + 1;
	const uint8_t* const end = data + bytes;
	uint64_t k = 0;
	if (!getVar(p, end, k) || k < 2 || k > 64) return false;
	for (uint64_t i = 0; i < k; ++i) {
		uint64_t v = 0;
		if (!getVar(p, end, v) || v != i) return false;
	}
	if (p >= end) return false;
	payload = p;
	count = (uint32_t)k;
	return true;
}

static inline bool isImplicitIdPlane(const uint8_t* data, size_t bytes) {
	if (!data || bytes < 2) return false;
	if (data[0] == kPlaneRansMode) {
		const uint8_t* payload = nullptr;
		uint32_t count = 0;
		return parseRansImplicitHeader(data, bytes, payload, count);
	}
	if (data[0] != kPlaneLzpMode && data[0] != kPlaneMatchMode) return false;
	const uint8_t meta = data[1];
	const uint32_t palMode = (uint32_t)(meta >> 6);
	const uint32_t count = (uint32_t)(meta & 0x3Fu) + 1u;
	if (count < 2 || count > 64) return false;
	if (data[0] == kPlaneLzpMode) return palMode <= 1;
	return palMode == 0;
}

static inline bool decodeRansImplicitIds(const uint8_t* data, size_t bytes, size_t n,
		uint8_t* ids) {
	if (!ids || n > 0xFFFFFFFFu) return false;
	const uint8_t* p = nullptr;
	uint32_t count = 0;
	if (!parseRansImplicitHeader(data, bytes, p, count)) return false;
	const uint8_t* const end = data + bytes;
	NoteSoaOrder1RansDecoder dec;
	if (!dec.begin(p, end, count, (uint32_t)n)) return false;
	for (size_t i = 0; i < n; ++i) {
		uint32_t id = 0;
		if (!dec.next(id) || id >= count) return false;
		ids[i] = (uint8_t)id;
	}
	return p == end && dec.done();
}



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

struct FusedRowTicks {
	bool constCount = true;
	uint64_t rowCount = 1;
	std::vector<int64_t> ticks;
	std::vector<uint32_t> starts;
};

// Parses the BWT tick position mode with per-row ticks. Constant-count rows
// (mode 0x83) keep a fixed count; the other BWT count modes store row starts.
static inline bool parseBwtRowTicks(const uint8_t* data, size_t bytes, size_t n,
		int64_t baseTick, FusedRowTicks& out) {
	out.constCount = false;
	out.rowCount = 0;
	out.ticks.clear();
	out.starts.clear();
	if (!data || bytes == 0 || n < 2 || (uint64_t)n > 0xFFFFFFFFu) return false;
	const uint8_t* p = data;
	const uint8_t* const end = data + bytes;
	int64_t fd = 0;
	uint64_t rv = 0;
	if (!getSVar(p, end, fd) || !getVar(p, end, rv)) return false;
	if (rv == 0 || rv > (uint64_t)n || p >= end) return false;
	const size_t r = (size_t)rv;
	const uint8_t modeByte = *p++;
	if ((modeByte & 0x80u) == 0) return false;
	const uint8_t countMode = (uint8_t)(modeByte & 0x7Fu);
	if (countMode > 4) return false;
	const bool constCountMode = (countMode == 3);
	uint64_t constCount = 0;
	uint64_t cntPal[64] = {};
	size_t palCount = 0;
	uint64_t noteSum = 0;
	if (constCountMode) {
		if (!getVar(p, end, constCount) || constCount == 0 || constCount > (uint64_t)n) return false;
		if (r > (uint64_t)n / constCount || (uint64_t)r * constCount != (uint64_t)n) return false;
	} else if (countMode == 0 || countMode == 2) {
		uint64_t pc = 0;
		if (!getVar(p, end, pc) || pc == 0 || pc > 64) return false;
		palCount = (size_t)pc;
		for (size_t i = 0; i < palCount; ++i) {
			uint64_t c = 0;
			if (!getVar(p, end, c) || c == 0 || c > (uint64_t)n) return false;
			if (i && c <= cntPal[i - 1]) return false;
			cntPal[i] = c;
		}
		if (countMode == 2) {
			uint64_t runCount = 0;
			if (!getVar(p, end, runCount) || runCount == 0 || runCount > (uint64_t)r) return false;
			out.starts.resize(r + 1u);
			out.starts[0] = 0;
			size_t at = 0;
			for (uint64_t ri = 0; ri < runCount; ++ri) {
				uint64_t len = 0, id = 0;
				if (!getVar(p, end, len) || !getVar(p, end, id)) return false;
				if (len == 0 || id >= palCount || len > (uint64_t)(r - at)) return false;
				const uint64_t c = cntPal[(size_t)id];
				for (uint64_t t = 0; t < len; ++t) {
					if (c > (uint64_t)n - noteSum) return false;
					noteSum += c;
					out.starts[at + 1u] = (uint32_t)noteSum;
					++at;
				}
			}
			if (at != r || noteSum != (uint64_t)n) return false;
		}
	}
	uint64_t kv = 0;
	if (!getVar(p, end, kv) || kv > 64) return false;
	const size_t K = (size_t)kv;
	if (r == 1) {
		if (K != 0) return false;
	} else if (K == 0) {
		return false;
	}
	uint64_t gapPal[64] = {};
	uint64_t prevGap = 0;
	for (size_t i = 0; i < K; ++i) {
		uint64_t dv = 0;
		if (!getVar(p, end, dv)) return false;
		uint64_t val = 0;
		if (i == 0) val = dv;
		else {
			if (dv == 0 || dv > (uint64_t)INT64_MAX
					|| prevGap > (uint64_t)INT64_MAX - dv) return false;
			val = prevGap + dv;
		}
		if (val == 0 || val > (uint64_t)INT64_MAX) return false;
		gapPal[i] = val;
		prevGap = val;
	}
	const size_t gapLen = r > 1 ? r - 1u : 0u;
	const bool gapBwt = gapLen > 0 && K > 1;
	uint64_t primaryv = 0;
	if (gapBwt && (!getVar(p, end, primaryv) || primaryv > (uint64_t)gapLen)) return false;
	const bool countArith = (countMode == 0 || countMode == 1 || countMode == 4);
	const bool needArith = countArith || gapBwt;
	if (!gapBwt && constCountMode && p != end) return false;
	if (!needArith && p != end) return false;
	static thread_local std::vector<uint8_t> gapSyms;
	gapSyms.clear();
	if (gapBwt) gapSyms.assign(gapLen, 0);
	if (needArith) {
		if (!constCountMode && countMode != 2) {
			out.starts.resize(r + 1u);
			out.starts[0] = 0;
		}
		ArithCoder ac;
		ac.decInit(p, end);
		if (countMode == 0) {
			Tree16 ct;
			ct.init((uint32_t)palCount, (uint32_t)palCount);
			uint32_t prev = 0;
			for (size_t k = 0; k < r; ++k) {
				uint32_t id = 0;
				if (!ct.get(ac, prev, id) || id >= palCount) return false;
				const uint64_t c = cntPal[id];
				if (c > (uint64_t)n - noteSum) return false;
				noteSum += c;
				out.starts[k + 1u] = (uint32_t)noteSum;
				prev = id;
			}
		} else if (countMode == 1 || countMode == 4) {
			for (size_t k = 0; k < r; ++k) {
				const uint64_t c = arithRawGet(ac, countMode == 1 ? 32 : 63);
				if (c == 0 || c > (uint64_t)n || c > (uint64_t)n - noteSum) return false;
				noteSum += c;
				out.starts[k + 1u] = (uint32_t)noteSum;
			}
		}
		if (gapBwt) {
			if (!bwtReadGapRanks(ac, gapLen, (uint32_t)K, primaryv, gapSyms)) return false;
		}
		if (ac.bad()) return false;
	}
	if (!constCountMode && countMode != 2 && noteSum != (uint64_t)n) return false;
	int64_t firstTick = 0;
	if ((fd > 0 && baseTick > INT64_MAX - fd) || (fd < 0 && baseTick < INT64_MIN - fd)) return false;
	firstTick = baseTick + fd;
	if (out.ticks.capacity() < r) {
		std::vector<int64_t>().swap(out.ticks);
		out.ticks.reserve(r);
	}
	const uint64_t steps = (uint64_t)(r - 1u);
	if (steps > 0) {
		const uint64_t maxGap = gapBwt ? gapPal[K - 1u] : gapPal[0];
		const uint64_t limit = (uint64_t)INT64_MAX - (uint64_t)firstTick;
		if (maxGap == 0 || steps > limit / maxGap) return false;
	}
	int64_t tick = firstTick;
	out.ticks.resize(r);
	int64_t* const tp = out.ticks.data();
	tp[0] = tick;
	if (gapBwt) {
		const uint8_t* const gs = gapSyms.data();
		const size_t nsteps = r - 1u;
		size_t k = 0;
		for (; k + 7u < nsteps; k += 8u) {
			const int64_t g0 = (int64_t)gapPal[gs[k]];
			const int64_t g1 = (int64_t)gapPal[gs[k + 1u]];
			const int64_t g2 = (int64_t)gapPal[gs[k + 2u]];
			const int64_t g3 = (int64_t)gapPal[gs[k + 3u]];
			const int64_t g4 = (int64_t)gapPal[gs[k + 4u]];
			const int64_t g5 = (int64_t)gapPal[gs[k + 5u]];
			const int64_t g6 = (int64_t)gapPal[gs[k + 6u]];
			const int64_t g7 = (int64_t)gapPal[gs[k + 7u]];
			const int64_t s01 = g0 + g1;
			const int64_t s23 = g2 + g3;
			const int64_t s45 = g4 + g5;
			const int64_t s67 = g6 + g7;
			const int64_t s0123 = s01 + s23;
			const int64_t s4567 = s45 + s67;
			const int64_t p0 = tick + g0;
			const int64_t p1 = tick + s01;
			const int64_t t1 = tick + s0123;
			tp[k + 1u] = p0;
			tp[k + 2u] = p1;
			tp[k + 3u] = p1 + g2;
			tp[k + 4u] = t1;
			tp[k + 5u] = t1 + g4;
			tp[k + 6u] = t1 + s45;
			tp[k + 7u] = t1 + s45 + g6;
			tp[k + 8u] = t1 + s4567;
			tick = t1 + s4567;
		}
		for (; k < nsteps; ++k) {
			tick += (int64_t)gapPal[gs[k]];
			tp[k + 1u] = tick;
		}
	} else {
		const int64_t gapStep = (int64_t)gapPal[0];
		for (size_t k = 0; k + 1u < r; ++k) {
			tick += gapStep;
			tp[k + 1u] = tick;
		}
	}
	out.constCount = constCountMode;
	out.rowCount = constCountMode ? constCount : 0u;
	if (!constCountMode) {
		if (out.starts.size() != r + 1u || out.starts[r] != (uint32_t)n) return false;
	}
	return true;
}

struct InlineLzpCursor {
	BitReader r;
	size_t bitBytes = 0;
	uint8_t window[64] = {};
	uint32_t lag = 0;
	uint32_t count = 0;
	int pbits = 0;
	size_t n = 0;
	size_t pos = 0;
	uint32_t wi = 0;
	size_t prefixLeft = 0;
	uint64_t eventsLeft = 0;
	uint64_t runLeft = 0;
	bool needMismatch = false;
	bool ready = false;
	bool ransMode = false;
	bool constMode = false;
	bool palMap = false;
	uint8_t constId = 0;
	uint8_t pal[64] = {};
	NoteSoaOrder1RansDecoder rans;

	bool initConst(uint8_t id, size_t total) {
		ready = false;
		ransMode = false;
		constMode = false;
		palMap = false;
		rans.clear();
		n = total;
		pos = 0;
		constId = id;
		constMode = true;
		ready = true;
		return true;
	}

	bool init(const uint8_t* data, size_t bytes, size_t total) {
		ready = false;
		ransMode = false;
		constMode = false;
		palMap = false;
		rans.clear();
		if (!data || bytes < 2) return false;
		if (data[0] == kPlaneRansMode) {
			const uint8_t* payload = nullptr;
			uint32_t cnt = 0;
			if (!parseRansImplicitHeader(data, bytes, payload, cnt)) return false;
			if (total > 0xFFFFFFFFu) return false;
			const uint8_t* p = payload;
			const uint8_t* const end = data + bytes;
			if (!rans.begin(p, end, cnt, (uint32_t)total) || p != end) return false;
			n = total;
			count = cnt;
			pos = 0;
			ransMode = true;
			ready = true;
			return true;
		}
		if (data[0] != kPlaneLzpMode) return false;
		const uint8_t* p = data + 1;
		const uint8_t* const end = data + bytes;
		const uint8_t meta = *p++;
		const uint32_t palMode = (uint32_t)(meta >> 6);
		const uint32_t cnt = (uint32_t)(meta & 0x3Fu) + 1u;
		if (palMode > 1 || cnt < 2 || cnt > 64) return false;
		if (palMode == 0) {
			for (uint32_t i = 0; i < cnt; ++i) pal[i] = (uint8_t)i;
		} else {
			uint64_t v = 0;
			if (!getVar(p, end, v) || v > 255u) return false;
			pal[0] = (uint8_t)v;
			for (uint32_t i = 1; i < cnt; ++i) {
				uint64_t d = 0;
				if (!getVar(p, end, d) || d == 0
						|| (uint64_t)pal[i - 1] + d > 255u) return false;
				pal[i] = (uint8_t)((uint64_t)pal[i - 1] + d);
			}
			palMap = true;
		}
		uint64_t lagv = 0, misv = 0;
		if (!getVar(p, end, lagv) || !getVar(p, end, misv)) return false;
		if (lagv < 1 || lagv > 64 || lagv > (uint64_t)total) return false;
		if (misv > (uint64_t)total - lagv) return false;
		n = total;
		lag = (uint32_t)lagv;
		count = cnt;
		pbits = ceilLog2(cnt);
		eventsLeft = misv;
		bitBytes = (size_t)(end - p);
		r = BitReader(p, bitBytes);
		std::memset(window, 0, sizeof(window));
		for (uint32_t i = 0; i < lag; ++i) {
			const uint32_t id = r.get(pbits);
			if (!r.ok || id >= count) return false;
			window[i] = (uint8_t)id;
		}
		pos = 0;
		wi = 0;
		prefixLeft = lag;
		runLeft = 0;
		needMismatch = false;
		ready = true;
		return true;
	}

	void writeCycle(uint8_t* out, size_t need) {
		if (need == 0) return;
		if (lag == 1) {
			std::memset(out, window[0], need);
			return;
		}
		size_t done = 0;
		const size_t first = std::min<size_t>((size_t)(lag - wi), need);
		std::memcpy(out, window + wi, first);
		done = first;
		if (done < need) {
			const size_t second = std::min<size_t>((size_t)wi, need - done);
			std::memcpy(out + done, window, second);
			done += second;
		}
		while (done < need) {
			const size_t take = std::min<size_t>(done, need - done);
			std::memcpy(out + done, out, take);
			done += take;
		}
		wi = (uint32_t)((wi + (uint32_t)(need % lag)) % lag);
	}

	bool readRawBlock(uint8_t* out, size_t need) {
		if (!ready || need > n - pos) return false;
		if (constMode) {
			if (!out && need != 0) return false;
			if (need) std::memset(out, constId, need);
			pos += need;
			return true;
		}
		if (ransMode) {
			if (!out && need != 0) return false;
			for (size_t i = 0; i < need; ++i) {
				uint32_t id = 0;
				if (!rans.next(id) || id >= count) return false;
				out[i] = (uint8_t)id;
			}
			pos += need;
			return true;
		}
		while (need > 0) {
			if (prefixLeft > 0) {
				const size_t take = std::min(need, prefixLeft);
				writeCycle(out, take);
				out += take;
				need -= take;
				prefixLeft -= take;
				pos += take;
				continue;
			}
			if (eventsLeft > 0) {
				if (needMismatch) {
					const uint32_t id = r.get(pbits);
					if (!r.ok || id >= count) return false;
					window[wi] = (uint8_t)id;
					*out++ = (uint8_t)id;
					if (++wi == lag) wi = 0;
					++pos;
					--need;
					--eventsLeft;
					needMismatch = false;
					continue;
				}
				if (runLeft > 0) {
					const size_t take = std::min<uint64_t>(runLeft, (uint64_t)need);
					writeCycle(out, take);
					out += take;
					need -= take;
					pos += take;
					runLeft -= take;
					if (runLeft == 0) needMismatch = true;
					continue;
				}
				const uint64_t run = r.getU();
				if (!r.ok || pos >= n || run >= (uint64_t)(n - pos)) return false;
				if (run > 0) { runLeft = run; continue; }
				needMismatch = true;
				continue;
			}
			writeCycle(out, need);
			out += need;
			pos += need;
			need = 0;
		}
		return true;
	}

	bool readBlock(uint8_t* out, size_t need) {
		if (!readRawBlock(out, need)) return false;
		if (palMap && !constMode && !ransMode) {
			for (size_t i = 0; i < need; ++i) out[i] = pal[out[i]];
		}
		return true;
	}

	bool advanceTo(size_t target) {
		if (!ready || target < pos || target > n) return false;
		size_t want = target - pos;
		if (want == 0) return true;
		if (constMode) {
			pos = target;
			return true;
		}
		if (ransMode) {
			while (want > 0) {
				uint32_t id = 0;
				if (!rans.next(id) || id >= count) return false;
				++pos;
				--want;
			}
			return true;
		}
		if (prefixLeft > 0) {
			const size_t take = std::min(want, prefixLeft);
			prefixLeft -= take;
			pos += take;
			wi = (uint32_t)((wi + (uint32_t)(take % lag)) % lag);
			want -= take;
			if (want == 0) return true;
		}
		while (want > 0) {
			if (eventsLeft > 0) {
				if (needMismatch) {
					const uint32_t id = r.get(pbits);
					if (!r.ok || id >= count) return false;
					window[wi] = (uint8_t)id;
					if (++wi == lag) wi = 0;
					++pos;
					--eventsLeft;
					needMismatch = false;
					--want;
					continue;
				}
				if (runLeft > 0) {
					const uint64_t take = std::min<uint64_t>(runLeft, (uint64_t)want);
					runLeft -= take;
					pos += (size_t)take;
					want -= (size_t)take;
					wi = (uint32_t)((wi + (uint32_t)(take % lag)) % lag);
					if (runLeft == 0) needMismatch = true;
					continue;
				}
				const uint64_t run = r.getU();
				if (!r.ok || pos >= n || run >= (uint64_t)(n - pos)) return false;
				if (run > 0) { runLeft = run; continue; }
				needMismatch = true;
				continue;
			}
			pos += want;
			wi = (uint32_t)((wi + (uint32_t)(want % lag)) % lag);
			want = 0;
			return true;
		}
		return true;
	}

	bool finish() const {
		if (constMode) return ready && pos == n;
		if (ransMode) return ready && pos == n && rans.done();
		if (!ready || pos != n || prefixLeft != 0 || eventsLeft != 0
				|| runLeft != 0 || needMismatch) return false;
		return r.ok && (r.bit + 7u) / 8u == (uint64_t)bitBytes;
	}
};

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






struct FusedShardDecoder {
	DecodeScratch ownedScratch;
	InlineLzpCursor idxInline;
	InlineLzpCursor laneInline;
	bool inlineIds = false;
	bool idxConst = false;
	bool laneConst = false;
	uint32_t constIdx = 0;
	uint8_t constLane = 0;
	const uint8_t* idxIds = nullptr;
	const uint8_t* laneIds = nullptr;
	const uint8_t* dp = nullptr;
	const uint8_t* dend = nullptr;
	uint64_t dictBits[63] = {};
	uint8_t syntheticDur[12] = {};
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
	bool rowMode = false;
	bool constRowCount = true;
	uint64_t rowCount = 1;
	size_t rowTotal = 0;
	struct RunCheckpoint {
		size_t at = 0;
		const uint8_t* dp = nullptr;
		uint64_t runsRead = 0;
	};
	static constexpr uint64_t kRunCheckpointStride = 4096u;
	std::vector<RunCheckpoint> runCkpts;
	std::vector<int64_t> rowTicks;
	std::vector<uint32_t> rowStarts;
	size_t rangeRow = 0;
	uint32_t rangeRowOff = 0;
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
		size_t row = 0;
		uint32_t rowOff = 0;
		InlineLzpCursor idxCur;
		InlineLzpCursor laneCur;
	};

	inline uint32_t idxAt(size_t i) const {
		return idxConst ? constIdx : (uint32_t)idxIds[i];
	}

	inline uint8_t laneAt(size_t i) const {
		return laneConst ? constLane : laneIds[i];
	}

	inline uint64_t rowLen(size_t row) const {
		if (constRowCount) return rowCount;
		return (uint64_t)(rowStarts[row + 1u] - rowStarts[row]);
	}

	inline size_t rowOfNote(size_t noteAt) const {
		if (noteAt >= n) return rowTotal;
		if (constRowCount) return (size_t)((uint64_t)noteAt / rowCount);
		size_t lo = 0, hi = rowTotal;
		while (lo + 1u < hi) {
			const size_t mid = lo + (hi - lo) / 2u;
			if ((size_t)rowStarts[mid] <= noteAt) lo = mid; else hi = mid;
		}
		return lo;
	}

	inline double rowPosition(size_t row) const {
		return posOfTick(rowTicks[row]);
	}

	inline uint64_t rowPosBits(size_t row) const {
		return bitsOf(posOfTick(rowTicks[row]));
	}



	static bool decodeIdPlanes(const uint8_t* is, size_t idxBytes, const uint8_t* ls,
			size_t laneBytes, size_t count, DecodeScratch* sc, int maxThreads = 0,
			bool idxConst = false, uint8_t idxValue = 0,
			bool laneConst = false, uint8_t laneValue = 0) {
		auto decodeOne = [&](const uint8_t* d, size_t b, uint8_t* out,
				bool isConst, uint8_t constValue) -> bool {
			(void)constValue;
			if (isConst) return true;
			if (d && b >= 1 && d[0] == kPlaneMatchMode)
				return decodeMatchImplicitIds(d, b, count, out);
			if (d && b >= 1 && d[0] == kPlaneRansMode)
				return decodeRansImplicitIds(d, b, count, out);
			return decodeLzpImplicitIds(d, b, count, out);
		};
		const bool parallel = !idxConst && !laneConst && decodeThreadsForNotes(count, maxThreads) > 1;
		if (!parallel) {
			return decodeOne(is, idxBytes, sc->idxIds.get(), idxConst, idxValue)
				&& decodeOne(ls, laneBytes, sc->laneIds.get(), laneConst, laneValue);
		}
		bool laneOk = false;
		std::thread worker;
		bool spawned = false;
		try {
			worker = std::thread([&]() {
				laneOk = decodeOne(ls, laneBytes, sc->laneIds.get(), false, laneValue);
			});
			spawned = true;
		} catch (...) {
			spawned = false;
		}
		const bool idxOk = decodeOne(is, idxBytes, sc->idxIds.get(), false, idxValue);
		if (spawned) worker.join();
		else laneOk = decodeOne(ls, laneBytes, sc->laneIds.get(), false, laneValue);
		return idxOk && laneOk;
	}

	bool positionsInBounds(double first, double last) const {
		return first >= basePos && last >= basePos && first < endPos && last < endPos;
	}

	int initProfile(const uint8_t* ps, size_t posBytes, const uint8_t* ds, size_t durBytes,
			const uint8_t* is, size_t idxBytes, const uint8_t* ls, size_t laneBytes,
			size_t count, uint32_t cType, double base, DecodeScratch* scratch = nullptr,
			double end = 0.0, int maxThreads = 0, bool inlineIdsMode = false,
			uint8_t constMask = 0x02u, uint32_t constIdx = 0, uint32_t constLane = 0,
			uint64_t constDurBits = 0) {
		ok = false;
		inlineIds = false;
		this->idxConst = false;
		this->laneConst = false;
		this->constIdx = 0;
		this->constLane = 0;
		this->idxIds = nullptr;
		this->laneIds = nullptr;
		rowMode = false;
		constRowCount = true;
		rowCount = 1;
		rowTotal = 0;
		runCkpts.clear();
		rowTicks.clear();
		rowStarts.clear();
		rangeRow = 0;
		rangeRowOff = 0;
		if (count < 2) return 0;
		if ((constMask & 0x02u) == 0 || (constMask & ~0x0Fu) != 0) return 0;
		const bool idxConst = (constMask & 1u) != 0;
		const bool laneConst = (constMask & 4u) != 0;
		const bool durConst = (constMask & 8u) != 0;
		if (idxConst ? (constIdx > 0xFFu || idxBytes != 0) : idxBytes == 0) return 0;
		if (laneConst ? (constLane > 0xFFu || laneBytes != 0) : laneBytes == 0) return 0;
		if (durConst ? durBytes != 0 : durBytes == 0) return 0;
		int64_t firstDelta = 0;
		uint64_t gapValue = 0;
		const bool singleTickRows = parseConstTickSingleRows(ps, posBytes, count, firstDelta, gapValue);
		static thread_local FusedRowTicks rowInfo;
		int64_t baseTick = 0;
		if (!tickOfPos(base, baseTick)) return -1;
		if (!singleTickRows) {
			rowInfo.ticks.clear();
			rowInfo.starts.clear();
			rowInfo.ticks.swap(rowTicks);
			rowInfo.starts.swap(rowStarts);
			const bool parsedRows = parseBwtRowTicks(ps, posBytes, count, baseTick, rowInfo);
			rowTicks.swap(rowInfo.ticks);
			rowStarts.swap(rowInfo.starts);
			if (!parsedRows) return 0;
		}
		uint32_t dcount = 0;
		uint64_t rcount = 0;
		const uint8_t* durp = nullptr;
		const uint8_t* durend = nullptr;
		if (durConst) {
			const double d = doubleOf(constDurBits);
			if (!std::isfinite(d) || d < 0.0) return 0;
			dictBits[0] = constDurBits;
			dcount = 1;
			rcount = 1;
			size_t vlen = 0;
			uint64_t v = (uint64_t)count;
			while (v >= 0x80u) {
				syntheticDur[vlen++] = (uint8_t)((v & 0x7Fu) | 0x80u);
				v >>= 7u;
			}
			syntheticDur[vlen++] = (uint8_t)v;
			syntheticDur[vlen++] = 0u;
			durp = syntheticDur;
			durend = syntheticDur + vlen;
		} else {
			if (!ds || durBytes < 2 || ds[0] != 0x60u) return 0;
			dcount = ds[1];
			if (dcount == 0 || dcount > 63) return 0;
			durp = ds + 2;
			durend = ds + durBytes;
			if ((size_t)(durend - durp) < (size_t)dcount * 8u) return 0;
			for (uint32_t k = 0; k < dcount; ++k) {
				uint64_t b = 0;
				for (int q = 0; q < 8; ++q)
					b |= (uint64_t)durp[(size_t)k * 8u + (size_t)q] << (8 * q);
				dictBits[k] = b;
			}
			durp += (size_t)dcount * 8u;
			if (!getVar(durp, durend, rcount) || rcount == 0 || rcount > (uint64_t)count) return 0;
		}
		if (!idxConst && !isImplicitIdPlane(is, idxBytes)) return 0;
		if (!laneConst && !isImplicitIdPlane(ls, laneBytes)) return 0;
		DecodeScratch* sc = nullptr;
		if (inlineIdsMode) {
			if (idxConst) {
				if (!idxInline.initConst((uint8_t)constIdx, count)) return 0;
			} else if (!idxInline.init(is, idxBytes, count)) return 0;
			if (laneConst) {
				if (!laneInline.initConst((uint8_t)constLane, count)) return 0;
			} else if (!laneInline.init(ls, laneBytes, count)) return 0;
			inlineIds = true;
		} else {
			sc = scratch ? scratch : &ownedScratch;
			if (!sc->ensure(count, !idxConst, !laneConst)) return -1;
			if (!decodeIdPlanes(is, idxBytes, ls, laneBytes, count, sc, maxThreads,
					idxConst, (uint8_t)constIdx, laneConst, (uint8_t)constLane)) return 0;
		}

		if (singleTickRows
				&& ((firstDelta > 0 && baseTick > INT64_MAX - firstDelta)
				|| (firstDelta < 0 && baseTick < INT64_MIN - firstDelta))) return -1;
		this->idxConst = idxConst;
		this->laneConst = laneConst;
		this->constIdx = (uint32_t)constIdx;
		this->constLane = (uint8_t)constLane;
		idxIds = (sc && !idxConst) ? sc->idxIds.get() : nullptr;
		laneIds = (sc && !laneConst) ? sc->laneIds.get() : nullptr;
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
		if (singleTickRows) {
			if (gapValue == 0 || gapValue > (uint64_t)INT64_MAX) return -1;
			gap = (int64_t)gapValue;
			tick = baseTick + firstDelta;
			if (count > 1) {
				const uint64_t steps = (uint64_t)(count - 1);
				if (gapValue > (uint64_t)INT64_MAX / steps) return -1;
				const int64_t lastDelta = (int64_t)(gapValue * steps);
				if (tick > INT64_MAX - lastDelta) return -1;
			}
		} else {
			rowMode = true;
			constRowCount = rowInfo.constCount;
			rowCount = rowInfo.rowCount;
			rowTotal = rowTicks.size();
			if (rowTotal == 0) return -1;
			if (constRowCount) {
				if (rowCount == 0 || rowTotal > count / (size_t)rowCount
						|| (uint64_t)rowTotal * rowCount != (uint64_t)count) return -1;
			} else {
				if (rowStarts.size() != rowTotal + 1u
						|| rowStarts[rowTotal] != (uint32_t)count) return -1;
			}
			gap = 0;
			tick = rowTicks[0];
		}
		if (runCount > kRunCheckpointStride) {
			try {
				runCkpts.reserve((size_t)(runCount / kRunCheckpointStride) + 1u);
			} catch (...) {
				runCkpts.clear();
			}
			if (!runCkpts.capacity()) {
				// Keep decoding even if checkpoint memory cannot be reserved.
			} else {
				const uint8_t* p = dp;
				size_t runAt = 0;
				bool ckOk = true;
				for (uint64_t ri = 0; ri < runCount; ++ri) {
					if ((ri & (kRunCheckpointStride - 1u)) == 0)
						runCkpts.push_back(RunCheckpoint{ runAt, p, ri });
					uint64_t len = 0;
					if (!getVar(p, dend, len) || len == 0
							|| len > (uint64_t)(n - runAt) || p >= dend) { ckOk = false; break; }
					const uint8_t id = *p++;
					if (id >= dc) { ckOk = false; break; }
					runAt += (size_t)len;
				}
				if (!ckOk || runAt != n || p != dend) runCkpts.clear();
			}
		}
		basePos = base;
		endPos = (std::isfinite(end) && end > base) ? end
			: base + (double)kShardUnitsPerSecond * kShardUnitSeconds;
		firstPos = 0.0;
		lastPos = 0.0;
		ok = true;
		return 1;
	}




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





	template <class Target>
	bool decodeTargetSequential(Target& out) {
		if (!ok || at != 0) return false;
		if (rowMode) {
			DecodeCursor c = initialCursor();
			if (!decodeChordTargetRange(out, c, n)) { ok = false; return false; }
			return finishCursor(c);
		}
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
			uint64_t k = 0;
			for (; k + 1 < len; k += 2) {
				double p0 = 0.0, p1 = 0.0;
				posOfTickPair(tick, tick + gap, p0, p1);
				const size_t a0 = at, a1 = at + 1;
				out.setPos(a0, p0);
				out.setDur(a0, d);
				out.setIdx(a0, idxAt(a0));
				out.setLane(a0, (uint32_t)laneAt(a0));
				out.setPos(a1, p1);
				out.setDur(a1, d);
				out.setIdx(a1, idxAt(a1));
				out.setLane(a1, (uint32_t)laneAt(a1));
				at += 2;
				if (at < n) { tick += gap; tick += gap; }
			}
			for (; k < len; ++k) {
				const double p = posOfTick(tick);
				out.setPos(at, p);
				out.setDur(at, d);
				out.setIdx(at, idxAt(at));
				out.setLane(at, (uint32_t)laneAt(at));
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
	bool decodeChordTargetRange(Target& out, DecodeCursor& cur, size_t end) const {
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
			while (k < stop) {
				if (cur.row >= rowTotal) return false;
				const double p = rowPosition(cur.row);
				const uint64_t room = rowLen(cur.row) - cur.rowOff;
				const size_t seg = (size_t)std::min<uint64_t>(room, (uint64_t)(stop - k));
				for (size_t j = 0; j < seg; ++j) {
					const size_t q = k + j;
					out.setPos(q, p);
					out.setDur(q, d);
					out.setIdx(q, idxAt(q));
					out.setLane(q, (uint32_t)laneAt(q));
				}
				k += seg;
				cur.rowOff += (uint32_t)seg;
				if ((uint64_t)cur.rowOff == rowLen(cur.row)) {
					cur.rowOff = 0;
					++cur.row;
				}
			}
			cur.at = stop;
			cur.runLeft -= take;
		}
		return true;
	}

	template <class Target>
	bool decodeTargetRange(Target& out, DecodeCursor& cur, size_t end) const {
		if (rowMode) return decodeChordTargetRange(out, cur, end);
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
				out.setIdx(k, idxAt(k));
				out.setLane(k, (uint32_t)laneAt(k));
				out.setPos(k + 1, p1);
				out.setDur(k + 1, d);
				out.setIdx(k + 1, idxAt(k + 1));
				out.setLane(k + 1, (uint32_t)laneAt(k + 1));
				if (k + 2 < n) { cur.tick += gap; cur.tick += gap; }
			}
			for (; k < stop; ++k) {
				out.setPos(k, posOfTick(cur.tick));
				out.setDur(k, d);
				out.setIdx(k, idxAt(k));
				out.setLane(k, (uint32_t)laneAt(k));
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
		if (rowMode) {
			firstPos = rowPosition(0);
			lastPos = rowPosition(rowTotal - 1u);
			this->tick = rowTicks.back();
		} else {
			const uint64_t lastOff = (uint64_t)(n - 1) * (uint64_t)gap;
			firstPos = posOfTick(tick);
			lastPos = posOfTick(tick + (int64_t)lastOff);
			this->tick = tick + (int64_t)lastOff;
		}
		if (!positionsInBounds(firstPos, lastPos)) {
			ok = false;
			return false;
		}
		at = n;
		runsRead = runCount;
		runLeft = 0;
		dp = dend;
		const bool finished = finish();
		reportTargetWorkers(out, 1 + spawned);
		return finished;
	}

	template <class Target>
	bool decodeTargetInline(Target& out) {
		if (!ok || at != 0 || !inlineIds) return false;
		DecodeCursor cur = initialCursor();
		constexpr size_t kBlock = 1024;
		uint8_t idxBlock[kBlock];
		uint8_t laneBlock[kBlock];
		while (cur.at < n) {
			if (cur.runLeft == 0) {
				if (cur.runsRead >= runCount) { ok = false; return false; }
				uint64_t len = 0;
				if (!getVar(cur.dp, dend, len) || len == 0
						|| len > (uint64_t)(n - cur.at) || cur.dp >= dend) { ok = false; return false; }
				const uint8_t id = *cur.dp++;
				if (id >= dc) { ok = false; return false; }
				const double d = doubleOf(dictBits[id]);
				if (!std::isfinite(d) || d < 0.0) { ok = false; return false; }
				cur.runDur = d;
				cur.runLeft = len;
				++cur.runsRead;
			}
			uint64_t take = (uint64_t)(n - cur.at);
			if (take > cur.runLeft) take = cur.runLeft;
			const size_t stop = cur.at + (size_t)take;
			const double d = cur.runDur;
			size_t k = cur.at;
			if (rowMode) {
				while (k < stop) {
					const size_t block = std::min<size_t>(kBlock, stop - k);
					if (!cur.idxCur.readBlock(idxBlock, block)
							|| !cur.laneCur.readBlock(laneBlock, block)) { ok = false; return false; }
					size_t j = 0;
					while (j < block) {
						if (cur.row >= rowTotal) { ok = false; return false; }
						const double p = rowPosition(cur.row);
						const uint64_t room = rowLen(cur.row) - cur.rowOff;
						const size_t seg = (size_t)std::min<uint64_t>(room, (uint64_t)(block - j));
						for (size_t q = 0; q < seg; ++q) {
							const size_t ni = k + j + q;
							out.setPos(ni, p);
							out.setDur(ni, d);
							out.setIdx(ni, idxBlock[j + q]);
							out.setLane(ni, laneBlock[j + q]);
						}
						j += seg;
						cur.rowOff += (uint32_t)seg;
						if ((uint64_t)cur.rowOff == rowLen(cur.row)) {
							cur.rowOff = 0;
							++cur.row;
						}
					}
					k += block;
				}
			} else {
				while (k < stop) {
					const size_t block = std::min<size_t>(kBlock, stop - k);
					if (!cur.idxCur.readBlock(idxBlock, block)
							|| !cur.laneCur.readBlock(laneBlock, block)) { ok = false; return false; }
					for (size_t j = 0; j < block; ++j) {
						const size_t ni = k + j;
						out.setPos(ni, posOfTick(cur.tick));
						out.setDur(ni, d);
						out.setIdx(ni, idxBlock[j]);
						out.setLane(ni, laneBlock[j]);
						if (ni + 1 < n) cur.tick += gap;
					}
					k += block;
				}
			}
			cur.at = stop;
			cur.runLeft -= take;
		}
		if (!finishCursor(cur)) { ok = false; return false; }
		return finish();
	}

	template <class Target>
	bool decodeTarget(Target& out) {
		if (!ok || at != 0) return false;
		if (inlineIds) {
			const bool r = decodeTargetInline(out);
			reportTargetWorkers(out, 1);
			return r;
		}
		int cap = 1;
		if constexpr (Fvc6HasTargetThreadCap<Target>::value) cap = out.decodeThreadCap();
		const int T = decodeThreadsForNotes(n, cap);
		if (T > 1) return decodeTargetParallel(out, T);
		const bool r = decodeTargetSequential(out);
		reportTargetWorkers(out, 1);
		return r;
	}




	template <bool Stream>
	size_t decodeChordRangeImpl(double* posOut, double* durOut, uint32_t* idxOut, uint8_t* laneOut,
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
			while (k < (size_t)take) {
				if (rangeRow >= rowTotal) { ok = false; return out; }
				const double p = rowPosition(rangeRow);
				const uint64_t room = rowLen(rangeRow) - rangeRowOff;
				const size_t seg = (size_t)std::min<uint64_t>(room, take - k);
				if (!haveP) { firstP = p; haveP = true; }
				lastP = p;
				const uint64_t pbits = bitsOf(p);
				for (size_t j = 0; j < seg; ++j) {
					const size_t ni = at + k + j;
					const uint32_t iv = idxAt(ni);
					const uint8_t lv = laneAt(ni);
#if defined(FVC6_HAVE_SSE2)
					if constexpr (Stream) {
						_mm_stream_si64(reinterpret_cast<long long*>(posOut + out + k + j), (long long)pbits);
						_mm_stream_si64(reinterpret_cast<long long*>(durOut + out + k + j), (long long)dBits);
						_mm_stream_si32(reinterpret_cast<int*>(idxOut + out + k + j), (int)iv);
					} else
#endif
					{
						posOut[out + k + j] = p;
						durOut[out + k + j] = d;
						idxOut[out + k + j] = iv;
					}
					laneOut[out + k + j] = lv;
				}
				k += seg;
				rangeRowOff += (uint32_t)seg;
				if ((uint64_t)rangeRowOff == rowLen(rangeRow)) {
					rangeRowOff = 0;
					++rangeRow;
				}
			}
			out += (size_t)take;
			at += (size_t)take;
			runLeft -= take;
		}
		if (out > 0) {
			if (firstChunk) firstPos = firstP;
			lastPos = lastP;
		}
		return out;
	}

	template <bool Stream>
	size_t decodeRangeImpl(double* posOut, double* durOut, uint32_t* idxOut, uint8_t* laneOut,
					 size_t maxOut) {
		if (!ok || maxOut == 0 || at >= n) return 0;
		if (rowMode) return decodeChordRangeImpl<Stream>(posOut, durOut, idxOut, laneOut, maxOut);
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
					const uint32_t i0 = idxAt(at + k);
					const uint32_t i1 = idxAt(at + k + 1);
					const uint8_t l0 = laneAt(at + k);
					const uint8_t l1 = laneAt(at + k + 1);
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
				const uint32_t iv = idxAt(at + k);
				const uint8_t lv = laneAt(at + k);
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



	size_t decodeRangeStream(double* posOut, double* durOut, uint32_t* idxOut, uint8_t* laneOut,
					 size_t maxOut) {
		return decodeRangeImpl<true>(posOut, durOut, idxOut, laneOut, maxOut);
	}

	DecodeCursor initialCursor() const {
		DecodeCursor c;
		c.dp = dp;
		c.at = 0;
		c.tick = tick;
		c.row = 0;
		c.rowOff = 0;
		if (inlineIds) {
			c.idxCur = idxInline;
			c.laneCur = laneInline;
		}
		return c;
	}




	bool advanceCursorTo(DecodeCursor& c, size_t split) const {
		if (c.at > split) return false;
		if (!runCkpts.empty() && split > c.at + kRunCheckpointStride) {
			size_t lo = 0, hi = runCkpts.size();
			while (lo + 1u < hi) {
				const size_t mid = lo + (hi - lo) / 2u;
				if (runCkpts[mid].at <= split) lo = mid; else hi = mid;
			}
			if (runCkpts[lo].at > c.at) {
				c.at = runCkpts[lo].at;
				c.dp = runCkpts[lo].dp;
				c.runsRead = runCkpts[lo].runsRead;
				c.runLeft = 0;
				c.runDur = 0.0;
			}
		}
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
		if (rowMode) {
			const size_t row = rowOfNote(split);
			c.row = row;
			if (row >= rowTotal) {
				c.rowOff = 0;
				c.tick = rowTicks.back();
			} else {
				if (constRowCount)
					c.rowOff = (uint32_t)((uint64_t)split - (uint64_t)row * rowCount);
				else
					c.rowOff = (uint32_t)((uint64_t)split - (uint64_t)rowStarts[row]);
				c.tick = rowTicks[row];
			}
		} else {
			c.tick = tick + (int64_t)((uint64_t)split * (uint64_t)gap);
		}
		if (inlineIds) {
			if (!c.idxCur.advanceTo(split) || !c.laneCur.advanceTo(split)) return false;
		}
		return true;
	}

	template <bool Stream>
	inline void emitScalar(Note& q, uint32_t idxVal, uint32_t laneVal,
			uint64_t posBits, uint64_t durBits, double d) const {
#if defined(FVC6_HAVE_SSE2)
		if constexpr (Stream) {
			const uint64_t tail = (uint64_t)idxVal
				| ((uint64_t)(typeKind | laneVal) << 32);
			_mm_stream_si64(reinterpret_cast<long long*>(&q.pos), (long long)posBits);
			_mm_stream_si64(reinterpret_cast<long long*>(&q.dur), (long long)durBits);
			_mm_stream_si64(reinterpret_cast<long long*>(&q.idx), (long long)tail);
		} else
#endif
		{
			q.pos = doubleOf(posBits);
			q.dur = d;
			q.idx = idxVal;
			q.kindLo = typeKind | laneVal;
		}
	}



	template <bool Stream, bool Inline>
	bool decodeChordChunk(Note* dst, size_t dstBase, size_t end, DecodeCursor& cur) const {
		if (!dst || cur.at < dstBase || end < cur.at || end > n) return false;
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
			size_t cachedRow = SIZE_MAX;
			uint64_t cachedBits = 0;
			auto getRowBits = [&](size_t row) -> uint64_t {
				if (row != cachedRow) {
					cachedRow = row;
					cachedBits = rowPosBits(row);
				}
				return cachedBits;
			};
			if constexpr (Inline) {
				constexpr size_t kInlineBlock = 1024;
				uint8_t idxBlock[kInlineBlock];
				uint8_t laneBlock[kInlineBlock];
				while (k < stopAt) {
					const size_t block = std::min<size_t>(kInlineBlock, stopAt - k);
					if (!cur.idxCur.readBlock(idxBlock, block)
							|| !cur.laneCur.readBlock(laneBlock, block)) return false;
					size_t j = 0;
					while (j < block) {
						if (cur.row >= rowTotal) return false;
						const uint64_t bits = getRowBits(cur.row);
						const uint64_t room = rowLen(cur.row) - cur.rowOff;
						const size_t seg = (size_t)std::min<uint64_t>(room, (uint64_t)(block - j));
						const size_t atPos = k + j;
						for (size_t q = 0; q < seg; ++q)
							emitScalar<Stream>(dst[atPos + q - dstBase], idxBlock[j + q],
								laneBlock[j + q], bits, dBits, d);
						j += seg;
						cur.rowOff += (uint32_t)seg;
						if ((uint64_t)cur.rowOff == rowLen(cur.row)) {
							cur.rowOff = 0;
							++cur.row;
						}
					}
					k += block;
				}
			} else if constexpr (Stream) {
				while (k < stopAt) {
					if (cur.row >= rowTotal) return false;
					const uint64_t bits = rowPosBits(cur.row);
					const uint64_t rl = rowLen(cur.row);
					const uint64_t room = rl - cur.rowOff;
					const size_t seg = (size_t)std::min<uint64_t>(room, (uint64_t)(stopAt - k));
					for (size_t q = 0; q < seg; ++q) {
						const size_t atPos = k + q;
						emitScalar<true>(dst[atPos - dstBase], idxAt(atPos), laneAt(atPos),
							bits, dBits, d);
					}
					k += seg;
					cur.rowOff += (uint32_t)seg;
					if ((uint64_t)cur.rowOff == rl) {
						cur.rowOff = 0;
						++cur.row;
					}
				}
			} else {
				auto emitRowSeg = [&](size_t outNote, size_t src, size_t seg, uint64_t bits) {
					Note* const qd = dst + (outNote - dstBase);
					const double p = doubleOf(bits);
					if (idxConst) {
						if (laneConst) {
							const uint32_t kind = typeKind | (uint32_t)constLane;
							const uint32_t iv = constIdx;
							for (size_t q = 0; q < seg; ++q) {
								qd[q].pos = p;
								qd[q].dur = d;
								qd[q].idx = iv;
								qd[q].kindLo = kind;
							}
						} else {
							const uint8_t* const lp = laneIds + src;
							const uint32_t iv = constIdx;
							for (size_t q = 0; q < seg; ++q) {
								qd[q].pos = p;
								qd[q].dur = d;
								qd[q].idx = iv;
								qd[q].kindLo = typeKind | (uint32_t)lp[q];
							}
						}
					} else if (laneConst) {
						const uint8_t* const ip = idxIds + src;
						const uint32_t kind = typeKind | (uint32_t)constLane;
						for (size_t q = 0; q < seg; ++q) {
							qd[q].pos = p;
							qd[q].dur = d;
							qd[q].idx = (uint32_t)ip[q];
							qd[q].kindLo = kind;
						}
					} else {
						const uint8_t* const ip = idxIds + src;
						const uint8_t* const lp = laneIds + src;
						for (size_t q = 0; q < seg; ++q) {
							qd[q].pos = p;
							qd[q].dur = d;
							qd[q].idx = (uint32_t)ip[q];
							qd[q].kindLo = typeKind | (uint32_t)lp[q];
						}
					}
				};
				while (k < stopAt) {
					if (cur.row >= rowTotal) return false;
					if (constRowCount && cur.rowOff == 0 && cur.row + 1u < rowTotal
							&& rowCount <= (uint64_t)(stopAt - k) / 2u) {
						const size_t rc = (size_t)rowCount;
						do {
							double p0 = 0.0, p1 = 0.0;
							posOfTickPair(rowTicks[cur.row], rowTicks[cur.row + 1u], p0, p1);
							emitRowSeg(k, k, rc, bitsOf(p0));
							emitRowSeg(k + rc, k + rc, rc, bitsOf(p1));
							k += rc * 2u;
							cur.row += 2u;
						} while (cur.row + 1u < rowTotal
								&& rowCount <= (uint64_t)(stopAt - k) / 2u);
						continue;
					}
					const uint64_t bits = rowPosBits(cur.row);
					const uint64_t rl = rowLen(cur.row);
					const uint64_t room = rl - cur.rowOff;
					const size_t seg = (size_t)std::min<uint64_t>(room, (uint64_t)(stopAt - k));
					emitRowSeg(k, k, seg, bits);
					k += seg;
					cur.rowOff += (uint32_t)seg;
					if ((uint64_t)cur.rowOff == rl) {
						cur.rowOff = 0;
						++cur.row;
					}
				}
			}
			cur.at = stopAt;
			cur.runLeft -= take;
		}
#if defined(FVC6_HAVE_SSE2)
		if constexpr (Stream) _mm_sfence();
#endif
		return true;
	}

	template <bool Stream, bool Inline>
	bool decodeChunk(Note* dst, size_t dstBase, size_t end, DecodeCursor& cur) const {
		if (!dst || cur.at < dstBase || end < cur.at || end > n) return false;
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
			if constexpr (Inline) {
				constexpr size_t kInlineBlock = 1024;
				uint8_t idxBlock[kInlineBlock];
				uint8_t laneBlock[kInlineBlock];
				while (k < stopAt) {
					const size_t block = std::min<size_t>(kInlineBlock, stopAt - k);
					if (!cur.idxCur.readBlock(idxBlock, block)
							|| !cur.laneCur.readBlock(laneBlock, block)) return false;
					size_t j = 0;
					for (; j + 1 < block; j += 2) {
						const size_t atPos = k + j;
						uint64_t b0 = 0, b1 = 0;
						posBitsOfTickPair(cur.tick, cur.tick + gap, b0, b1);
						emitScalar<Stream>(dst[atPos - dstBase], idxBlock[j], laneBlock[j], b0, dBits, d);
						emitScalar<Stream>(dst[atPos + 1 - dstBase], idxBlock[j + 1], laneBlock[j + 1], b1, dBits, d);
						if (atPos + 2 < n) {
							cur.tick += gap;
							cur.tick += gap;
						}
					}
					if (j < block) {
						const size_t atPos = k + j;
						emitScalar<Stream>(dst[atPos - dstBase], idxBlock[j], laneBlock[j],
							bitsOf(posOfTick(cur.tick)), dBits, d);
						if (atPos + 1 < n) cur.tick += gap;
					}
					k += block;
				}
			} else {
				for (; k + 1 < stopAt; k += 2) {
					uint64_t b0 = 0, b1 = 0;
					posBitsOfTickPair(cur.tick, cur.tick + gap, b0, b1);
					emitScalar<Stream>(dst[k - dstBase], idxAt(k), laneAt(k), b0, dBits, d);
					emitScalar<Stream>(dst[k + 1 - dstBase], idxAt(k + 1), laneAt(k + 1), b1, dBits, d);
					if (k + 2 < n) {
						cur.tick += gap;
						cur.tick += gap;
					}
				}
				for (; k < stopAt; ++k) {
					emitScalar<Stream>(dst[k - dstBase], idxAt(k), laneAt(k),
						bitsOf(posOfTick(cur.tick)), dBits, d);
					if (k + 1 < n) cur.tick += gap;
				}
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
	bool decodeChunkDyn(Note* dst, size_t dstBase, size_t end, DecodeCursor& cur) const {
		if (rowMode) {
			if (inlineIds) return decodeChordChunk<Stream, true>(dst, dstBase, end, cur);
			return decodeChordChunk<Stream, false>(dst, dstBase, end, cur);
		}
		if (inlineIds) return decodeChunk<Stream, true>(dst, dstBase, end, cur);
		return decodeChunk<Stream, false>(dst, dstBase, end, cur);
	}

	bool decodeChunkRange(Note* dst, size_t dstBase, size_t end, DecodeCursor& cur) const {
		if (!ok) return false;
		return decodeChunkDyn<false>(dst, dstBase, end, cur);
	}

	bool finishCursor(DecodeCursor& c) {
		if (!ok || c.at != n || c.runsRead != runCount || c.runLeft != 0
				|| c.dp != dend || (inlineIds && (!c.idxCur.finish() || !c.laneCur.finish()))
				|| (rowMode && (c.row != rowTotal || c.rowOff != 0))) {
			ok = false;
			return false;
		}
		if (rowMode) {
			firstPos = rowPosition(0);
			lastPos = rowPosition(rowTotal - 1u);
			this->tick = rowTicks.back();
		} else {
			const uint64_t lastOff = (uint64_t)(n - 1) * (uint64_t)gap;
			firstPos = posOfTick(tick);
			lastPos = posOfTick(tick + (int64_t)lastOff);
			this->tick = tick + (int64_t)lastOff;
		}
		if (!positionsInBounds(firstPos, lastPos)) {
			ok = false;
			return false;
		}
		at = n;
		runsRead = runCount;
		runLeft = 0;
		dp = dend;
		return true;
	}

	template <bool Stream>
	bool decodeAllImpl(Note* dst) {
		DecodeCursor c = initialCursor();
		if (!decodeChunkDyn<Stream>(dst, 0, n, c) || !finishCursor(c)) return false;
		return true;
	}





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
			if (!decodeChunkDyn<true>(dst, 0, end, c) || c.at != end) {
				okv[(size_t)t] = 0;
				return;
			}
			if (t == T - 1
					&& (c.runsRead != runCount || c.runLeft != 0 || c.dp != dend
						|| (inlineIds && (!c.idxCur.finish() || !c.laneCur.finish()))
						|| (rowMode && (c.row != rowTotal || c.rowOff != 0))))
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
		if (rowMode) {
			firstPos = rowPosition(0);
			lastPos = rowPosition(rowTotal - 1u);
			this->tick = rowTicks.back();
		} else {
			const uint64_t lastOff = (uint64_t)(n - 1) * (uint64_t)gap;
			firstPos = posOfTick(tick);
			lastPos = posOfTick(tick + (int64_t)lastOff);
			this->tick = tick + (int64_t)lastOff;
		}
		if (!positionsInBounds(firstPos, lastPos)) {
			ok = false;
			return false;
		}
		at = n;
		runsRead = runCount;
		runLeft = 0;
		dp = dend;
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



static inline int initFusedFileShard(const ParsedFileShardRecord& r, double basePos,
									 FusedShardDecoder& dec, DecodeScratch* scratch = nullptr,
									 int maxThreads = 0, bool inlineIdsMode = false) {
	const size_t n = r.noteCount;
	if (n < 2) return 0;
	const FileShardMeta& m = r.meta;
	if (m.flags != (uint8_t)(kFlagPosRow | kFlagPosTick)) return 0;
	if ((m.constMask & 0x02u) == 0 || (m.constMask & ~0x0Fu) != 0) return 0;
	if (!std::isfinite(basePos) || m.scaleExp < 0 || m.scaleExp > 62) return 0;
	const uint8_t* const body = r.body;
	const size_t bytes = r.bodyBytes;
	if (!body) return 0;
	const size_t metaBytes = constMetaBytes(m.constMask);
	if (metaBytes > bytes) return 0;
	if (m.posBytes == 0 || m.typeBytes != 0) return 0;
	const bool idxConst = (m.constMask & 1u) != 0;
	const bool laneConst = (m.constMask & 4u) != 0;
	const bool durConst = (m.constMask & 8u) != 0;
	if (idxConst ? m.idxBytes != 0 : m.idxBytes == 0) return 0;
	if (laneConst ? m.laneBytes != 0 : m.laneBytes == 0) return 0;
	if (durConst ? m.durBytes != 0 : m.durBytes == 0) return 0;
	if ((uint64_t)metaBytes + (uint64_t)m.posBytes + m.durBytes + m.idxBytes + m.laneBytes
			!= (uint64_t)bytes) return 0;
	uint32_t cIdx = 0, cType = 0, cLane = 0;
	uint64_t cDur = 0;
	size_t mo = 0;
	if (idxConst) { std::memcpy(&cIdx, body + mo, 4); mo += 4; }
	cType = (uint32_t)body[mo] | ((uint32_t)body[mo + 1] << 8)
		| ((uint32_t)body[mo + 2] << 16);
	mo += 3;
	if (laneConst) { cLane = body[mo]; mo += 1; }
	if (durConst) { std::memcpy(&cDur, body + mo, 8); mo += 8; }
	if (mo != metaBytes) return 0;
	if (idxConst && cIdx > 0xFFu) return 0;
	if (durConst) {
		const double d = doubleOf(cDur);
		if (!std::isfinite(d) || d < 0.0) return 0;
	}
	const uint8_t* ps = body + metaBytes;
	const uint8_t* ds = ps + m.posBytes;
	const uint8_t* is = ds + m.durBytes;
	const uint8_t* ls = is + m.idxBytes;
	const double endPos = (m.endPos > basePos) ? m.endPos
		: basePos + (double)(m.spanUnits >= kShardUnitsMin ? m.spanUnits : kShardUnitsPerSecond)
			* kShardUnitSeconds;
	return dec.initProfile(ps, m.posBytes, ds, m.durBytes, is, m.idxBytes,
		ls, m.laneBytes, n, cType, basePos, scratch, endPos, maxThreads, inlineIdsMode,
		m.constMask, cIdx, cLane, cDur);
}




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
	if (m.flags == (uint8_t)(kFlagPosRow | kFlagPosTick) && (m.constMask & 0x02u) != 0) {
		FusedShardDecoder fused;
		const int fs = fused.initProfile(ps, (size_t)m.posBytes, ds, (size_t)m.durBytes,
				is, (size_t)m.idxBytes, ls, (size_t)m.laneBytes, n, cType, basePos, scratch, endPos, 0,
				false, m.constMask, cIdx, cLane, cDur);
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





static inline void secondNoteRange(const Note* notes, size_t n, double secStart,
								   size_t& first, size_t& last) {
	size_t lo = 0, hi = n;
	while (lo < hi) {
		const size_t mid = lo + (hi - lo) / 2;
		if (std::floor(notes[mid].pos) < secStart) lo = mid + 1;
		else hi = mid;
	}
	first = lo;
	hi = n;
	while (lo < hi) {
		const size_t mid = lo + (hi - lo) / 2;
		if (std::floor(notes[mid].pos) <= secStart) lo = mid + 1;
		else hi = mid;
	}
	last = lo;
}

static inline bool decodeHybridShardNotes(const ParsedFileShardRecord& r, const uint64_t* globalDur,
		size_t globalDurCount, std::vector<Note>& out);

static inline bool decodeFileShard(const uint8_t* payload, size_t bytes, const DirEntry& e,
								   std::vector<Note>& out) {
	out.clear();
	if (!payload || (uint64_t)bytes != e.compressedBytes) return false;
	ParsedFileShardRecord rec;
	const bool hybrid = e.recordVersion == kFileVersion;
	if (e.recordVersion == kLegacyFileVersion) {
		if (!parseFileShardRecordV9(payload, bytes, rec)) return false;
		rec.meta.basePos = e.basePos();
		rec.meta.endPos = e.endPos();
	} else if (hybrid) {
		if (!parseHybridShardRecord(payload, bytes, rec)) return false;
	} else {
		if (e.recordVersion != kPlaneFileVersion) return false;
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
	if (hybrid) {
		if (!rec.hybrid || rec.normalCount != e.normalCount || rec.denseCount != e.denseCount
			|| rec.normalSlots != e.normalSlots || rec.denseBytes != e.denseBytes) return false;
		return decodeHybridShardNotes(rec, e.globalDurBits, (size_t)e.globalDurCount, out);
	}
	return decodeFileShardBody(rec, e.basePos(), e.globalDurBits, (size_t)e.globalDurCount, out);
}




static inline bool decodeFileShardAt(const uint8_t* data, size_t size, uint64_t offset,
								 double basePos, std::vector<Note>& out, DirEntry* info = nullptr) {
	out.clear();
	if (!data || offset >= (uint64_t)size || size < sizeof(FileHeader)) return false;
	FileHeader fh;
	std::memcpy(&fh, data, sizeof(fh));
	if (std::memcmp(fh.magic, "FVC6", 4) != 0
		|| (fh.ver != kFileVersion && fh.ver != kPlaneFileVersion && fh.ver != kLegacyFileVersion)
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
	} else if (fh.ver == kFileVersion) {
		if (!parseHybridShardRecord(data + (size_t)offset, size - (size_t)offset, rec)) return false;
		if (rec.meta.basePos != basePos) return false;
	} else {
		if (!parseFileShardRecord(data + (size_t)offset, size - (size_t)offset, rec)) return false;
		if (rec.meta.basePos != basePos) return false;
	}
	if (doubleOf(bitsOf(basePos)) != basePos) return false;
	if (rec.hybrid) {
		if (!decodeHybridShardNotes(rec, gdur.empty() ? nullptr : gdur.data(), gdur.size(), out)) return false;
	} else {
		if (!decodeFileShardBody(rec, basePos, gdur.empty() ? nullptr : gdur.data(), gdur.size(), out)) return false;
	}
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
		e.normalCount = rec.normalCount;
		e.denseCount = rec.denseCount;
		e.normalSlots = rec.normalSlots;
		e.denseBytes = rec.denseBytes;
		*info = e;
	}
	return true;
}





static inline bool findSeekOffsetForTime(const uint8_t* data, size_t size, double pos, uint64_t& outOffset) {
	outOffset = 0;
	if (!data || size < sizeof(FileHeader)) return false;
	FileHeader h;
	std::memcpy(&h, data, sizeof(h));
	if (std::memcmp(h.magic, "FVC6", 4) != 0
		|| (h.ver != kFileVersion && h.ver != kPlaneFileVersion && h.ver != kLegacyFileVersion)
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
	bool haveOutput = false;
	auto fail = [&out, &haveOutput]() { if (!haveOutput) out.clear(); return false; };
	uint64_t off = 0;
	if (!findSeekOffsetForTime(data, size, pos, off)) return fail();
	if (off == 0) { out.clear(); return true; }
	int64_t sec = 0;
	if (!secondOfPos(pos, sec)) return fail();
	FileHeader fh;
	std::memcpy(&fh, data, sizeof(fh));
	if (fh.ver != kFileVersion && fh.ver != kPlaneFileVersion && fh.ver != kLegacyFileVersion) return fail();
	const bool hybridFile = fh.ver == kFileVersion;
	std::vector<uint64_t> gdur;
	uint64_t gbytes = 0;
	if (!parseGlobalDurBlock(data, size, fh, gdur, gbytes)) return fail();
	const uint64_t* gp = gdur.empty() ? nullptr : gdur.data();
	const double secStart = (double)sec;
	const double secEnd = secStart + 1.0;
	static thread_local DecodeScratch seekScratch;
	auto appendShard = [&](const ParsedFileShardRecord& rec, double basePos) -> bool {
		if (rec.noteCount == 0 || rec.noteCount > (uint64_t)(SIZE_MAX / sizeof(Note)))
			return false;
		const size_t n = (size_t)rec.noteCount;
		const bool whole = rec.meta.basePos >= secStart && rec.meta.endPos <= secEnd;
		if (rec.hybrid) {
			std::vector<Note> merged;
			if (!decodeHybridShardNotes(rec, gp, gdur.size(), merged)) return false;
			size_t first = 0, last = merged.size();
			if (!whole) secondNoteRange(merged.data(), merged.size(), secStart, first, last);
			if (last <= first) return true;
			try {
				if (!haveOutput) {
					out.assign(merged.begin() + (ptrdiff_t)first, merged.begin() + (ptrdiff_t)last);
					haveOutput = true;
				} else {
					out.insert(out.end(), merged.begin() + (ptrdiff_t)first, merged.begin() + (ptrdiff_t)last);
				}
			} catch (...) {
				return false;
			}
			return true;
		}
		if (!haveOutput) {
			try {
				out.resize(n);
			} catch (...) {
				return false;
			}
			if (!decodeFileShardBodyTo(rec, basePos, gp, gdur.size(), out.data(), &seekScratch))
				return false;
			size_t first = 0, last = n;
			if (!whole) secondNoteRange(out.data(), n, secStart, first, last);
			const size_t count = last - first;
			if (count == 0) {
				out.clear();
				return true;
			}
			if (first != 0) std::memmove(out.data(), out.data() + first, count * sizeof(Note));
			if (count != n) out.resize(count);
			haveOutput = true;
			return true;
		}
		std::unique_ptr<Note[]> tmp;
		try {
			tmp.reset(new Note[n]);
		} catch (...) {
			return false;
		}
		if (!decodeFileShardBodyTo(rec, basePos, gp, gdur.size(), tmp.get(), &seekScratch))
			return false;
		size_t first = 0, last = n;
		if (!whole) secondNoteRange(tmp.get(), n, secStart, first, last);
		const size_t count = last - first;
		if (count == 0) return true;
		try {
			out.insert(out.end(), tmp.get() + first, tmp.get() + last);
		} catch (...) {
			return false;
		}
		return true;
	};
	if (fh.ver == kLegacyFileVersion) {
		if (off >= (uint64_t)size) return fail();
		ParsedFileShardRecord rec;
		if (!parseFileShardRecordV9(data + (size_t)off, size - (size_t)off, rec)) return fail();
		rec.meta.basePos = secStart;
		rec.meta.spanUnits = (uint8_t)kShardUnitsPerSecond;
		rec.meta.endPos = secStart + (double)rec.meta.spanUnits * kShardUnitSeconds;
		if (doubleOf(bitsOf(secStart)) != secStart) return fail();
		if (!appendShard(rec, secStart)) return fail();
		return true;
	}
	uint64_t at = off;
	while (at < (uint64_t)size) {
		ParsedFileShardRecord rec;
		if (hybridFile) {
			if (!parseHybridShardRecord(data + (size_t)at, size - (size_t)at, rec)) return fail();
		} else {
			if (!parseFileShardRecord(data + (size_t)at, size - (size_t)at, rec)) return fail();
		}
		if (rec.meta.basePos >= secEnd) break;
		if (rec.meta.endPos > secStart) {
			if (!appendShard(rec, rec.meta.basePos)) return fail();
		}
		if (rec.meta.endPos >= secEnd) break;
		if (rec.meta.recordBytes == 0 || rec.meta.recordBytes > (uint64_t)size - at) return fail();
		at += rec.meta.recordBytes;
	}
	if (!haveOutput) out.clear();
	return true;
}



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

static inline bool encodeHybridShard(const Note* normal, size_t normalCount,
		const Note* dense, size_t denseCount, double basePos,
		const uint64_t* globalDur, size_t globalDurCount,
		std::vector<uint8_t>& out, FileShardMeta& meta);
static inline bool splitHybridShardNotes(const Note* notes, size_t n, size_t begin, size_t count,
		std::vector<Note>& normal, std::vector<Note>& dense);

// v11 shards always sit on the 0.5 s grid: one cell per shard.
static inline std::vector<ShardSpan> planShards(const Note* notes, size_t n) {
	std::vector<ShardSpan> spans;
	if (!notes || n == 0) return spans;
	size_t i = 0;
	while (i < n) {
		const double unit = (double)kHybridShardUnits * kShardUnitSeconds;
		const double base = shardGridFloor(notes[i].pos, unit);
		const double end = base + unit;
		size_t endIdx = lowerBoundPos(notes, n, i, end);
		if (endIdx <= i) endIdx = i + 1;
		spans.push_back(ShardSpan{ i, endIdx - i, base, kHybridShardUnits });
		i = endIdx;
	}
	return spans;
}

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
	if (e.recordVersion == kFileVersion) {
		if (e.compressedBytes > pf.hdr.fileBytes - offset || e.compressedBytes > (uint64_t)SIZE_MAX) return false;
		if (!parseHybridShardRecord(data + (size_t)offset, (size_t)e.compressedBytes, rec)) return false;
		if (!rec.hybrid || rec.meta.recordBytes != e.compressedBytes
			|| rec.meta.basePos != e.basePos() || rec.meta.endPos != e.endPos()
			|| rec.meta.spanUnits != e.spanUnits || rec.noteCount != n
			|| rec.normalCount != e.normalCount || rec.denseCount != e.denseCount
			|| rec.normalSlots != e.normalSlots || rec.denseBytes != e.denseBytes
			|| rec.meta.payloadHash != e.payloadHash) return false;
		return true;
	}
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




static inline bool decodeFileShardTrusted(const ParsedFile& pf, const uint8_t* data, size_t size,
										 uint32_t index, std::vector<Note>& out) {
	out.clear();
	if (!pf.ok || !data || pf.hdr.fileBytes != (uint64_t)size) return false;
	if (index >= pf.hdr.shardCount || index >= pf.dirOwned.size()) return false;
	ParsedFileShardRecord rec;
	if (!fileShardRecordFromDir(pf, data, index, rec)) return false;
	const DirEntry& e = pf.dirOwned[index];
	const uint64_t* gdur = pf.globalDurBits.empty() ? nullptr : pf.globalDurBits.data();
	if (rec.hybrid) return decodeHybridShardNotes(rec, gdur, pf.globalDurBits.size(), out);
	return decodeFileShardBody(rec, e.basePos(), gdur, pf.globalDurBits.size(), out);
}

static inline void soaPutVarU64(std::vector<uint8_t>& out, uint64_t v) {
	while (v >= 0x80u) {
		out.push_back((uint8_t)((v & 0x7Fu) | 0x80u));
		v >>= 7;
	}
	out.push_back((uint8_t)v);
}

static inline void soaPutLE32(std::vector<uint8_t>& out, uint32_t v) {
	out.push_back((uint8_t)(v & 0xFFu));
	out.push_back((uint8_t)((v >> 8u) & 0xFFu));
	out.push_back((uint8_t)((v >> 16u) & 0xFFu));
	out.push_back((uint8_t)((v >> 24u) & 0xFFu));
}

static inline void soaPutLE64(std::vector<uint8_t>& out, uint64_t v) {
	for (int i = 0; i < 8; ++i) out.push_back((uint8_t)((v >> (i * 8)) & 0xFFu));
}

struct SoaRangePaletteTable {
	uint64_t keys[256];
	uint32_t tags[256];
	uint16_t ids[256];
	uint32_t gen = 0;

	void reset() {
		++gen;
		if (gen == 0u) {
			std::memset(tags, 0, sizeof(tags));
			gen = 1u;
		}
	}

	static uint32_t home(uint64_t k) {
		return (uint32_t)((k * 0x9E3779B97F4A7C15ull) >> 56u);
	}

	int find(uint64_t k) const {
		uint32_t h = home(k);
		for (uint32_t n = 0; n < 256u; ++n) {
			if (tags[h] != gen) return -1;
			if (keys[h] == k) return (int)ids[h];
			h = (h + 1u) & 255u;
		}
		return -1;
	}

	void insert(uint64_t k, uint16_t id) {
		uint32_t h = home(k);
		for (uint32_t n = 0; n < 256u; ++n) {
			if (tags[h] != gen) {
				tags[h] = gen;
				keys[h] = k;
				ids[h] = id;
				return;
			}
			if (keys[h] == k) {
				ids[h] = id;
				return;
			}
			h = (h + 1u) & 255u;
		}
	}
};

struct SoaRangeRansEncoder {
	uint32_t x = kNoteSoaRangeRansL;
	uint8_t buf[1024];
	uint8_t* ptr = buf + sizeof(buf);

	void put(uint32_t cum, uint32_t freq, uint32_t scaleBits, uint32_t rcp) {
		const uint32_t xMax = (((1u << 23u) >> scaleBits) << 8u) * freq;
		while (x >= xMax) {
			*--ptr = (uint8_t)(x & 0xFFu);
			x >>= 8u;
		}
		uint32_t q = 0, r = 0;
		if (freq == 1u) {
			q = x;
			r = 0;
		} else {
			q = (uint32_t)(((uint64_t)x * (uint64_t)rcp) >> 32u);
			r = x - q * freq;
			if (r >= freq) {
				++q;
				r -= freq;
			}
		}
		x = (q << scaleBits) + r + cum;
	}

	void finish(std::vector<uint8_t>& out) {
		const size_t used = (size_t)((buf + sizeof(buf)) - ptr);
		out.resize(used + 4u);
		out[0] = (uint8_t)(x & 0xFFu);
		out[1] = (uint8_t)((x >> 8u) & 0xFFu);
		out[2] = (uint8_t)((x >> 16u) & 0xFFu);
		out[3] = (uint8_t)((x >> 24u) & 0xFFu);
		std::memcpy(out.data() + 4u, ptr, used);
	}
};

struct SoaStreamPaletteTable {
	uint64_t keys[512];
	uint32_t tags[512];
	uint16_t ids[512];
	uint32_t gen = 0;

	void reset() {
		++gen;
		if (gen == 0u) {
			std::memset(tags, 0, sizeof(tags));
			gen = 1u;
		}
	}

	static uint32_t home(uint64_t k) {
		return (uint32_t)((k * 0x9E3779B97F4A7C15ull) >> 55u);
	}

	int find(uint64_t k) const {
		uint32_t h = home(k);
		for (uint32_t n = 0; n < 512u; ++n) {
			if (tags[h] != gen) return -1;
			if (keys[h] == k) return (int)ids[h];
			h = (h + 1u) & 511u;
		}
		return -1;
	}

	void insert(uint64_t k, uint16_t id) {
		uint32_t h = home(k);
		for (uint32_t n = 0; n < 512u; ++n) {
			if (tags[h] != gen) {
				tags[h] = gen;
				keys[h] = k;
				ids[h] = id;
				return;
			}
			if (keys[h] == k) {
				ids[h] = id;
				return;
			}
			h = (h + 1u) & 511u;
		}
	}
};

struct SoaStreamScratch {
	SoaStreamPaletteTable table;
	std::vector<uint8_t> syms;
	std::vector<uint8_t> chan;
	std::vector<uint8_t> rev;
	std::vector<uint8_t> stream;
	std::vector<uint8_t> posBuf;
	std::vector<uint64_t> codes;
	std::vector<uint32_t> u32;
	std::vector<uint8_t> lz;
	std::vector<uint8_t> alt;
	std::vector<uint8_t> alt2;
};

static inline size_t soaVarSizeU64(uint64_t v) {
	size_t n = 1u;
	while (v >= 0x80u) {
		v >>= 7u;
		++n;
	}
	return n;
}

static bool soaStreamRansEncode(SoaStreamScratch& S, uint32_t count, uint32_t K,
		const uint32_t* counts, uint32_t scaleBits) {
	uint16_t freq[256];
	uint16_t cum[256];
	if (!noteSoaBuildFreqsCounts(counts, K, count, scaleBits, freq, cum)) return false;
	uint32_t rcp[256];
	for (uint32_t s = 0; s < K; ++s)
		rcp[s] = freq[s] <= 1u ? 0u : (uint32_t)(0x100000000ull / (uint64_t)freq[s]);
	S.rev.clear();
	S.rev.reserve((size_t)count + 16u);
	uint32_t x = kNoteSoaRangeRansL;
	for (uint32_t idx = count; idx-- > 0u;) {
		const uint32_t id = S.syms[idx];
		if (id >= K) return false;
		const uint32_t f = freq[id];
		const uint32_t xMax = ((((1u << 23u) >> scaleBits) << 8u) * f);
		while (x >= xMax) {
			S.rev.push_back((uint8_t)(x & 0xFFu));
			x >>= 8u;
		}
		uint32_t q = 0, r = 0;
		if (f == 1u) {
			q = x;
		} else {
			q = (uint32_t)(((uint64_t)x * (uint64_t)rcp[id]) >> 32u);
			r = x - q * f;
			if (r >= f) {
				++q;
				r -= f;
			}
		}
		x = (q << scaleBits) + r + cum[id];
	}
	const size_t used = S.rev.size();
	S.stream.resize(4u + used);
	S.stream[0] = (uint8_t)(x & 0xFFu);
	S.stream[1] = (uint8_t)((x >> 8u) & 0xFFu);
	S.stream[2] = (uint8_t)((x >> 16u) & 0xFFu);
	S.stream[3] = (uint8_t)((x >> 24u) & 0xFFu);
	for (size_t i = 0; i < used; ++i)
		S.stream[4u + i] = S.rev[used - 1u - i];
	return true;
}

#if defined(CHART_FILE_TEST)
// Legacy adaptive order-1 arithmetic writer. New files use soaOrder1RansEncode;
// this writer stays available only so tests can build old-format streams.
[[maybe_unused]] static bool soaStreamAdaptiveEncode(const uint8_t* syms, uint32_t count, uint32_t K, std::vector<uint8_t>& out) {
	out.clear();
	if (!syms || count == 0u || K < 2u || K > 256u) return false;
	uint32_t nodeStart[8] = {};
	uint16_t nodeCount[8] = {};
	uint32_t totalNodes = 0u;
	if (!noteSoaAdaptiveNodeLayout(K, nodeStart, nodeCount, totalNodes)) return false;
	std::vector<uint16_t> probs((size_t)(K + 1u) * (size_t)totalNodes, 2048u);
	uint32_t low = 0u, high = 0xFFFFFFFFu;
	uint32_t pending = 0u;
	uint8_t cur = 0u;
	uint32_t nbits = 0u;
	out.reserve((size_t)count + 16u);
	auto putBit = [&](uint32_t b) {
		cur = (uint8_t)((cur << 1u) | (uint8_t)b);
		if (++nbits == 8u) {
			out.push_back(cur);
			cur = 0u;
			nbits = 0u;
		}
	};
	auto emit = [&](uint32_t b) {
		putBit(b);
		while (pending != 0u) {
			putBit(b ^ 1u);
			--pending;
		}
	};
	uint32_t prev1 = K;
	for (uint32_t k = 0; k < count; ++k) {
		const uint32_t sym = syms[k];
		if (sym >= K) return false;
		const uint32_t ctx = prev1 == K ? 0u : prev1 + 1u;
		uint32_t node = 1u;
		for (int b = 7; b >= 0; --b) {
			const uint32_t bit = (sym >> (uint32_t)b) & 1u;
			const uint32_t depth = (uint32_t)(7 - b);
			const uint32_t off = node - (1u << depth);
			if (off >= (uint32_t)nodeCount[depth]) return false;
			uint16_t& p0 = probs[(size_t)ctx * (size_t)totalNodes
				+ (size_t)nodeStart[depth] + (size_t)off];
			const uint64_t range = (uint64_t)high - (uint64_t)low + 1u;
			uint64_t split = (uint64_t)low + ((range * (uint64_t)p0) >> 12u) - 1u;
			if (split >= high) split = (uint64_t)high - 1u;
			if (bit == 0u) high = (uint32_t)split;
			else low = (uint32_t)(split + 1u);
			for (;;) {
				if (high < 0x80000000u) {
					emit(0u);
				} else if (low >= 0x80000000u) {
					emit(1u);
					low -= 0x80000000u;
					high -= 0x80000000u;
				} else if (low >= 0x40000000u && high < 0xC0000000u) {
					++pending;
					low -= 0x40000000u;
					high -= 0x40000000u;
				} else {
					break;
				}
				low <<= 1u;
				high = (high << 1u) | 1u;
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
			node = (node << 1u) | bit;
		}
		prev1 = sym;
	}
	++pending;
	if (low < 0x40000000u) emit(0u);
	else emit(1u);
	while (nbits != 0u) putBit(0u);
	return true;
}
#endif

static bool soaStreamAppendU32Channel(std::vector<uint8_t>& out, const uint32_t* vals, uint32_t count, SoaStreamScratch& S) {
	if (!vals || count == 0u) return false;
	const uint32_t first = vals[0];
	bool same = true;
	for (uint32_t i = 1u; i < count; ++i)
		if (vals[i] != first) {
			same = false;
			break;
		}
	if (same) {
		out.push_back(0u);
		soaPutVarU64(out, first);
		return true;
	}
	S.table.reset();
	S.syms.resize(count);
	uint32_t pal[256];
	uint32_t cnt[256];
	uint32_t K = 0;
	bool overflow = false;
	for (uint32_t i = 0; i < count; ++i) {
		const uint32_t v = vals[i];
		const int found = S.table.find(v);
		if (found < 0) {
			if (K >= kNoteSoaStreamMaxPalette) {
				overflow = true;
				break;
			}
			pal[K] = v;
			cnt[K] = 1u;
			S.table.insert(v, (uint16_t)K);
			S.syms[i] = (uint8_t)K;
			++K;
		} else {
			++cnt[found];
			S.syms[i] = (uint8_t)found;
		}
	}
	if (overflow) {
		out.push_back(2u);
		for (uint32_t i = 0; i < count; ++i) soaPutVarU64(out, vals[i]);
		return true;
	}
	uint16_t order[256];
	for (uint32_t i = 0; i < K; ++i) order[i] = (uint16_t)i;
	std::sort(order, order + K, [&](uint16_t a, uint16_t b) { return pal[a] < pal[b]; });
	uint32_t palSorted[256];
	uint32_t cntSorted[256];
	uint8_t remap[256];
	for (uint32_t s = 0; s < K; ++s) {
		const uint32_t old = order[s];
		palSorted[s] = pal[old];
		cntSorted[s] = cnt[old];
		remap[old] = (uint8_t)s;
	}
	for (uint32_t i = 0; i < count; ++i) S.syms[i] = remap[S.syms[i]];
	const uint32_t scaleBits = noteSoaFreqScaleBits(K);
	if (!soaStreamRansEncode(S, count, K, cntSorted, scaleBits)) {
		out.push_back(2u);
		for (uint32_t i = 0; i < count; ++i) soaPutVarU64(out, vals[i]);
		return true;
	}
	S.chan.clear();
	S.chan.push_back(1u);
	soaPutVarU64(S.chan, K);
	for (uint32_t s = 0; s < K; ++s) soaPutVarU64(S.chan, palSorted[s]);
	for (uint32_t s = 0; s < K; ++s) soaPutVarU64(S.chan, cntSorted[s]);
	soaPutVarU64(S.chan, S.stream.size());
	S.chan.insert(S.chan.end(), S.stream.begin(), S.stream.end());
	S.alt.clear();
	if (soaOrder1RansEncode(S.syms.data(), count, K, S.lz)) {
		S.alt.push_back(4u);
		soaPutVarU64(S.alt, K);
		soaPutVarU64(S.alt, palSorted[0]);
		for (uint32_t s = 1u; s < K; ++s)
			soaPutVarU64(S.alt, palSorted[s] - palSorted[s - 1u]);
		S.alt.insert(S.alt.end(), S.lz.begin(), S.lz.end());
	}
	const bool useAlt = !S.alt.empty() && S.alt.size() < S.chan.size();
	const std::vector<uint8_t>& best = useAlt ? S.alt : S.chan;
	size_t rawSize = 1u;
	for (uint32_t i = 0; i < count; ++i) rawSize += soaVarSizeU64(vals[i]);
	if (best.size() < rawSize) {
		out.insert(out.end(), best.begin(), best.end());
	} else {
		out.push_back(2u);
		for (uint32_t i = 0; i < count; ++i) soaPutVarU64(out, vals[i]);
	}
	return true;
}

static bool soaStreamAppendU64Channel(std::vector<uint8_t>& out, const uint64_t* vals, uint32_t count, SoaStreamScratch& S) {
	if (!vals || count == 0u) return false;
	const uint64_t first = vals[0];
	bool same = true;
	for (uint32_t i = 1u; i < count; ++i)
		if (vals[i] != first) {
			same = false;
			break;
		}
	if (same) {
		out.push_back(0u);
		soaPutVarU64(out, first);
		return true;
	}
	S.table.reset();
	S.syms.resize(count);
	uint64_t pal[256];
	uint32_t cnt[256];
	uint32_t K = 0;
	bool overflow = false;
	for (uint32_t i = 0; i < count; ++i) {
		const uint64_t v = vals[i];
		const int found = S.table.find(v);
		if (found < 0) {
			if (K >= kNoteSoaStreamMaxPalette) {
				overflow = true;
				break;
			}
			pal[K] = v;
			cnt[K] = 1u;
			S.table.insert(v, (uint16_t)K);
			S.syms[i] = (uint8_t)K;
			++K;
		} else {
			++cnt[found];
			S.syms[i] = (uint8_t)found;
		}
	}
	if (overflow) {
		out.push_back(2u);
		for (uint32_t i = 0; i < count; ++i) soaPutVarU64(out, vals[i]);
		return true;
	}
	uint16_t order[256];
	for (uint32_t i = 0; i < K; ++i) order[i] = (uint16_t)i;
	std::sort(order, order + K, [&](uint16_t a, uint16_t b) { return pal[a] < pal[b]; });
	uint64_t palSorted[256];
	uint32_t cntSorted[256];
	uint8_t remap[256];
	for (uint32_t s = 0; s < K; ++s) {
		const uint32_t old = order[s];
		palSorted[s] = pal[old];
		cntSorted[s] = cnt[old];
		remap[old] = (uint8_t)s;
	}
	for (uint32_t i = 0; i < count; ++i) S.syms[i] = remap[S.syms[i]];
	const uint32_t scaleBits = noteSoaFreqScaleBits(K);
	if (!soaStreamRansEncode(S, count, K, cntSorted, scaleBits)) {
		out.push_back(2u);
		for (uint32_t i = 0; i < count; ++i) soaPutVarU64(out, vals[i]);
		return true;
	}
		size_t plainExtra = soaVarSizeU64(S.stream.size()) + S.stream.size();
	for (uint32_t s = 0; s < K; ++s) plainExtra += soaVarSizeU64(cntSorted[s]);
	bool useOrder1 = false;
	if (soaOrder1RansEncode(S.syms.data(), count, K, S.lz))
		useOrder1 = S.lz.size() < plainExtra;
	S.chan.clear();
	S.chan.push_back(useOrder1 ? 4u : 1u);
	soaPutVarU64(S.chan, K);
	soaPutVarU64(S.chan, palSorted[0]);
	for (uint32_t s = 1u; s < K; ++s)
		soaPutVarU64(S.chan, palSorted[s] - palSorted[s - 1u]);
	if (useOrder1) {
		S.chan.insert(S.chan.end(), S.lz.begin(), S.lz.end());
	} else {
		for (uint32_t s = 0; s < K; ++s) soaPutVarU64(S.chan, cntSorted[s]);
		soaPutVarU64(S.chan, S.stream.size());
		S.chan.insert(S.chan.end(), S.stream.begin(), S.stream.end());
	}
	size_t rawSize = 1u;
	for (uint32_t i = 0; i < count; ++i) rawSize += soaVarSizeU64(vals[i]);
	if (S.chan.size() < rawSize) {
		out.insert(out.end(), S.chan.begin(), S.chan.end());
	} else {
		out.push_back(2u);
		for (uint32_t i = 0; i < count; ++i) soaPutVarU64(out, vals[i]);
	}
	return true;
}

static bool soaStreamAppendPosPalette(std::vector<uint8_t>& out, const uint64_t* codes,
		uint32_t count, bool sortedNonneg, SoaStreamScratch& S) {
	if (!codes || count == 0u) return false;
	S.table.reset();
	S.syms.resize(count);
	uint64_t pal[256];
	uint32_t cnt[256];
	uint32_t K = 0;
	for (uint32_t i = 0; i < count; ++i) {
		const uint64_t v = codes[i];
		const int found = S.table.find(v);
		if (found < 0) {
			if (K >= kNoteSoaStreamMaxPalette) return false;
			pal[K] = v;
			cnt[K] = 1u;
			S.table.insert(v, (uint16_t)K);
			S.syms[i] = (uint8_t)K;
			++K;
		} else {
			++cnt[found];
			S.syms[i] = (uint8_t)found;
		}
	}
	uint16_t order[256];
	for (uint32_t i = 0; i < K; ++i) order[i] = (uint16_t)i;
	std::sort(order, order + K, [&](uint16_t a, uint16_t b) { return pal[a] < pal[b]; });
	uint64_t palSorted[256];
	uint32_t cntSorted[256];
	uint8_t remap[256];
	for (uint32_t s = 0; s < K; ++s) {
		const uint32_t old = order[s];
		palSorted[s] = pal[old];
		cntSorted[s] = cnt[old];
		remap[old] = (uint8_t)s;
	}
	for (uint32_t i = 0; i < count; ++i) S.syms[i] = remap[S.syms[i]];
	if (K > 1u) {
		const uint32_t scaleBits = noteSoaFreqScaleBits(K);
		if (!soaStreamRansEncode(S, count, K, cntSorted, scaleBits)) return false;
	}
	S.alt.clear();
	if (sortedNonneg) {
		if (K == 1u) {
			soaPutVarU64(S.alt, palSorted[0]);
		} else {
			uint64_t unit = 0;
			for (uint32_t s = 0; s < K; ++s) {
				uint64_t a = unit, b = palSorted[s];
				while (b != 0u) {
					const uint64_t t = a % b;
					a = b;
					b = t;
				}
				unit = a;
			}
			if (unit == 0u) unit = 1u;
			soaPutVarU64(S.alt, unit);
			soaPutVarU64(S.alt, palSorted[0] / unit);
			for (uint32_t s = 1u; s < K; ++s)
				soaPutVarU64(S.alt, (palSorted[s] - palSorted[s - 1u]) / unit);
		}
	} else {
		soaPutVarU64(S.alt, palSorted[0]);
		for (uint32_t s = 1u; s < K; ++s)
			soaPutVarU64(S.alt, palSorted[s] - palSorted[s - 1u]);
	}
	S.chan.clear();
	if (K > 1u) {
		size_t plainExtra = soaVarSizeU64(S.stream.size()) + S.stream.size();
		for (uint32_t s = 0; s < K; ++s) plainExtra += soaVarSizeU64(cntSorted[s]);
		bool useOrder1 = false;
		if (soaOrder1RansEncode(S.syms.data(), count, K, S.lz)) {
			const size_t markerCost = soaVarSizeU64(256u + K) - soaVarSizeU64(K);
			useOrder1 = S.lz.size() + markerCost < plainExtra;
		}
		if (useOrder1) {
			soaPutVarU64(S.chan, 256u + K);
			S.chan.insert(S.chan.end(), S.alt.begin(), S.alt.end());
			S.chan.insert(S.chan.end(), S.lz.begin(), S.lz.end());
		} else {
			soaPutVarU64(S.chan, K);
			S.chan.insert(S.chan.end(), S.alt.begin(), S.alt.end());
			for (uint32_t s = 0; s < K; ++s) soaPutVarU64(S.chan, cntSorted[s]);
			soaPutVarU64(S.chan, S.stream.size());
			S.chan.insert(S.chan.end(), S.stream.begin(), S.stream.end());
		}
	} else {
		soaPutVarU64(S.chan, K);
		S.chan.insert(S.chan.end(), S.alt.begin(), S.alt.end());
	}
	out.insert(out.end(), S.chan.begin(), S.chan.end());
	return true;
}

static bool soaStreamAppendDurValues(std::vector<uint8_t>& out, const uint64_t* bitsArr, uint32_t count, SoaStreamScratch& S) {
	if (!bitsArr || count == 0u) return false;
	const uint64_t first = bitsArr[0];
	bool same = true;
	for (uint32_t i = 1u; i < count; ++i)
		if (bitsArr[i] != first) {
			same = false;
			break;
		}
	if (same) {
		int64_t tick = 0;
		const double d = noteSoaDouble(first);
		if (noteSoaTickOfPos(d, tick) && tick > 0) {
			out.push_back(1u);
			soaPutVarU64(out, (uint64_t)tick);
		} else {
			out.push_back(0u);
			soaPutLE64(out, first);
		}
		return true;
	}
	S.table.reset();
	S.syms.resize(count);
	uint64_t palBits[256];
	uint64_t palTicks[256];
	uint32_t cnt[256];
	uint32_t K = 0;
	bool allTick = true;
	bool overflow = false;
	for (uint32_t i = 0; i < count; ++i) {
		const uint64_t bits = bitsArr[i];
		const int found = S.table.find(bits);
		if (found < 0) {
			if (K >= kNoteSoaStreamMaxPalette) {
				overflow = true;
				break;
			}
			palBits[K] = bits;
			int64_t tick = 0;
			if (allTick) {
				if (!noteSoaTickOfPos(noteSoaDouble(bits), tick) || tick <= 0) allTick = false;
				else palTicks[K] = (uint64_t)tick;
			}
			cnt[K] = 1u;
			S.table.insert(bits, (uint16_t)K);
			S.syms[i] = (uint8_t)K;
			++K;
		} else {
			++cnt[found];
			S.syms[i] = (uint8_t)found;
		}
	}
	if (overflow) {
		out.push_back(4u);
		for (uint32_t i = 0; i < count; ++i) soaPutLE64(out, bitsArr[i]);
		return true;
	}
	uint16_t order[256];
	for (uint32_t i = 0; i < K; ++i) order[i] = (uint16_t)i;
	if (allTick) {
		std::sort(order, order + K, [&](uint16_t a, uint16_t b) { return palTicks[a] < palTicks[b]; });
	} else {
		std::sort(order, order + K, [&](uint16_t a, uint16_t b) { return palBits[a] < palBits[b]; });
	}
	uint64_t palSorted[256];
	uint64_t tickSorted[256];
	uint32_t cntSorted[256];
	uint8_t remap[256];
	for (uint32_t s = 0; s < K; ++s) {
		const uint32_t old = order[s];
		palSorted[s] = palBits[old];
		if (allTick) tickSorted[s] = palTicks[old];
		cntSorted[s] = cnt[old];
		remap[old] = (uint8_t)s;
	}
	for (uint32_t i = 0; i < count; ++i) S.syms[i] = remap[S.syms[i]];
	const uint32_t scaleBits = noteSoaFreqScaleBits(K);
	if (!soaStreamRansEncode(S, count, K, cntSorted, scaleBits)) return false;
	S.chan.clear();
	if (allTick) {
		uint64_t unit = 0;
		for (uint32_t s = 0; s < K; ++s) {
			uint64_t a = unit, b = tickSorted[s];
			while (b != 0u) {
				const uint64_t t = a % b;
				a = b;
				b = t;
			}
			unit = a;
		}
		if (unit == 0u) unit = 1u;
		S.chan.push_back(3u);
		soaPutVarU64(S.chan, K);
		soaPutVarU64(S.chan, unit);
		soaPutVarU64(S.chan, tickSorted[0] / unit);
		for (uint32_t s = 1u; s < K; ++s)
			soaPutVarU64(S.chan, (tickSorted[s] - tickSorted[s - 1u]) / unit);
	} else {
		S.chan.push_back(2u);
		soaPutVarU64(S.chan, K);
		for (uint32_t s = 0; s < K; ++s) soaPutLE64(S.chan, palSorted[s]);
	}
	for (uint32_t s = 0; s < K; ++s) soaPutVarU64(S.chan, cntSorted[s]);
	soaPutVarU64(S.chan, S.stream.size());
	S.chan.insert(S.chan.end(), S.stream.begin(), S.stream.end());
	size_t raw64Size = 1u + (size_t)count * 8u;
	size_t rawTickSize = 1u;
	if (allTick) {
		for (uint32_t i = 0; i < count; ++i) rawTickSize += soaVarSizeU64(tickSorted[S.syms[i]]);
	}
	const bool useRawTick = allTick && rawTickSize <= raw64Size;
	const size_t bestRaw = useRawTick ? rawTickSize : raw64Size;
	if (S.chan.size() < bestRaw) {
		out.insert(out.end(), S.chan.begin(), S.chan.end());
	} else if (useRawTick) {
		out.push_back(5u);
		for (uint32_t i = 0; i < count; ++i) soaPutVarU64(out, tickSorted[S.syms[i]]);
	} else {
		out.push_back(4u);
		for (uint32_t i = 0; i < count; ++i) soaPutLE64(out, bitsArr[i]);
	}
	return true;
}

static bool soaEncodeStreamChunk(const double* pos, const double* dur, const uint64_t* keys,
		uint32_t count, bool includeDuration, std::vector<uint8_t>& bytes) {
	if (!pos || !dur || !keys || count == 0u || count > kNoteSoaStreamMaxNotes) return false;
	bytes.clear();
	bytes.reserve((size_t)count + 64u);
	bytes.push_back(0u);
	soaPutVarU64(bytes, count);
	uint8_t flags = 0u;
	static thread_local SoaStreamScratch S;
	S.codes.resize(count);
	bool tickPossible = true;
	bool anyResidual = false;
	int64_t firstTick = 0;
	for (uint32_t k = 0; k < count; ++k) {
		const double p = pos[k];
		if (!std::isfinite(p)) {
			tickPossible = false;
			break;
		}
		const double scaled = p * 1e13;
		if (!(scaled >= -9.0e18 && scaled <= 9.0e18)) {
			tickPossible = false;
			break;
		}
		const int64_t t = (int64_t)std::llround(scaled);
		const double base = noteSoaPosOfTick(t);
		if (!std::isfinite(base)) {
			tickPossible = false;
			break;
		}
		if (k == 0u) firstTick = t;
		S.codes[k] = (uint64_t)t;
		const uint64_t exKey = noteSoaKeyFromBits(noteSoaBits(p));
		const uint64_t baseKey = noteSoaKeyFromBits(noteSoaBits(base));
		int64_t dk = 0;
		if (exKey >= baseKey) {
			const uint64_t d = exKey - baseKey;
			if (d > (uint64_t)INT64_MAX) {
				tickPossible = false;
				break;
			}
			dk = (int64_t)d;
		} else {
			const uint64_t d = baseKey - exKey;
			if (d > (uint64_t)INT64_MAX) {
				tickPossible = false;
				break;
			}
			dk = -(int64_t)d;
		}
		if (dk != 0) anyResidual = true;
	}
	bool nonneg = true;
	bool overflow = false;
	if (tickPossible) {
		for (uint32_t k = 1u; k < count; ++k) {
			const int64_t a = (int64_t)S.codes[k - 1u];
			const int64_t b = (int64_t)S.codes[k];
			if (b < a) nonneg = false;
		}
		int64_t prev = (int64_t)S.codes[0];
		for (uint32_t k = 1u; k < count; ++k) {
			const int64_t a = prev;
			const int64_t b = (int64_t)S.codes[k];
			prev = b;
			if (b >= a) {
				const uint64_t d = (uint64_t)b - (uint64_t)a;
				if (d > (uint64_t)INT64_MAX) {
					overflow = true;
					break;
				}
				S.codes[k - 1u] = nonneg ? d : noteSoaZigZag((int64_t)d);
			} else {
				const uint64_t d = (uint64_t)a - (uint64_t)b;
				if (d > (uint64_t)INT64_MAX) {
					overflow = true;
					break;
				}
				S.codes[k - 1u] = noteSoaZigZag(-(int64_t)d);
			}
		}
	}
	bool posDone = false;
	if (tickPossible && !overflow) {
		S.posBuf.clear();
		soaPutVarU64(S.posBuf, noteSoaZigZag(firstTick));
		bool ok = true;
		if (count >= 2u)
			ok = soaStreamAppendPosPalette(S.posBuf, S.codes.data(), count - 1u, nonneg, S);
		if (ok && anyResidual) {
			S.codes.resize(count);
			for (uint32_t k = 0; k < count; ++k) {
				const double p = pos[k];
				const int64_t t = (int64_t)std::llround(p * 1e13);
				const uint64_t exKey = noteSoaKeyFromBits(noteSoaBits(p));
				const uint64_t baseKey = noteSoaKeyFromBits(noteSoaBits(noteSoaPosOfTick(t)));
				const int64_t dk = exKey >= baseKey
					? (int64_t)(exKey - baseKey)
					: -(int64_t)(baseKey - exKey);
				S.codes[k] = noteSoaZigZag(dk);
			}
			ok = soaStreamAppendU64Channel(S.posBuf, S.codes.data(), count, S);
		}
		if (ok && S.posBuf.size() < (size_t)count * 8u) {
			flags |= (uint8_t)(1u | (nonneg ? 8u : 0u) | (anyResidual ? 16u : 0u));
			bytes.insert(bytes.end(), S.posBuf.begin(), S.posBuf.end());
			posDone = true;
		}
	}
	if (!posDone) {
		S.posBuf.clear();
		uint64_t keyPrev = noteSoaKeyFromBits(noteSoaBits(pos[0]));
		const uint64_t firstKey = keyPrev;
		if (count >= 2u) S.codes.resize(count - 1u);
		for (uint32_t k = 1u; k < count; ++k) {
			const uint64_t key = noteSoaKeyFromBits(noteSoaBits(pos[k]));
			S.codes[k - 1u] = key - keyPrev;
			keyPrev = key;
		}
		soaPutLE64(S.posBuf, firstKey);
		bool ok = true;
		if (count >= 2u) ok = soaStreamAppendPosPalette(S.posBuf, S.codes.data(), count - 1u, false, S);
		if (ok && S.posBuf.size() < (size_t)count * 8u) {
			bytes.insert(bytes.end(), S.posBuf.begin(), S.posBuf.end());
			posDone = true;
		}
	}
	if (!posDone) {
		flags |= 4u;
		for (uint32_t k = 0; k < count; ++k) soaPutLE64(bytes, noteSoaBits(pos[k]));
	}
	S.alt2.clear();
	S.u32.resize(count);
	for (uint32_t k = 0; k < count; ++k) S.u32[k] = (uint32_t)(keys[k] & 0xFFu);
	if (!soaStreamAppendU32Channel(S.alt2, S.u32.data(), count, S)) return false;
	for (uint32_t k = 0; k < count; ++k) S.u32[k] = (uint32_t)((keys[k] >> 8u) & 0xFFFFFFu);
	if (!soaStreamAppendU32Channel(S.alt2, S.u32.data(), count, S)) return false;
	for (uint32_t k = 0; k < count; ++k) S.u32[k] = (uint32_t)(keys[k] >> 32u);
	if (!soaStreamAppendU32Channel(S.alt2, S.u32.data(), count, S)) return false;
	S.alt.clear();
	if (!soaStreamAppendU64Channel(S.alt, keys, count, S)) return false;
	if (S.alt.size() <= S.alt2.size()) {
		flags |= 64u;
		bytes.insert(bytes.end(), S.alt.begin(), S.alt.end());
	} else {
		bytes.insert(bytes.end(), S.alt2.begin(), S.alt2.end());
	}
	bool hasDur = false;
	if (includeDuration) {
		for (uint32_t k = 0; k < count; ++k)
			if (dur[k] > 0.0) {
				hasDur = true;
				break;
			}
	}
	if (hasDur) {
		flags |= 2u;
		S.u32.resize(count);
		S.codes.clear();
		for (uint32_t k = 0; k < count; ++k) {
			if (dur[k] > 0.0) {
				S.u32[k] = 1u;
				S.codes.push_back(noteSoaBits(dur[k]));
			} else {
				S.u32[k] = 0u;
			}
		}
		if (!soaStreamAppendU32Channel(bytes, S.u32.data(), count, S)) return false;
		if (!soaStreamAppendDurValues(bytes, S.codes.data(), (uint32_t)S.codes.size(), S)) return false;
	}
	bytes[0] = flags;
	const size_t slots = (bytes.size() + 7u) / 8u;
	if (slots == 0u || slots > 0xFFFFFFFFu) return false;
	bytes.resize(slots * 8u, 0u);
	return true;
}

static bool soaEncodeRangeChunkMode(const double* pc, const double* dc, uint32_t L,
		bool tickMode, std::vector<double>& out) {
	if (!pc || !dc || L == 0u || L > kNoteSoaRangeMaxNotes) return false;
	uint64_t keys[kNoteSoaRangeMaxNotes];
	int64_t ticks[kNoteSoaRangeMaxNotes];
	uint64_t deltas[kNoteSoaRangeMaxNotes - 1u];
	bool allSame = true;
	if (tickMode) {
		bool ticksReady = false;
		if (L >= 2u) {
			int64_t t0 = 0, t1 = 0;
			if (noteSoaTickOfPos(pc[0], t0) && noteSoaTickOfPos(pc[1], t1) && t1 >= t0) {
				const uint64_t gap = (uint64_t)t1 - (uint64_t)t0;
				int64_t tickVals[kNoteSoaRangeMaxNotes];
				tickVals[0] = t0;
				tickVals[1] = t1;
				bool uniform = true;
				for (uint32_t i = 2u; i < L; ++i) {
					const int64_t prev = tickVals[i - 1u];
					if (gap > (uint64_t)INT64_MAX - (uint64_t)prev) {
						uniform = false;
						break;
					}
					tickVals[i] = (int64_t)((uint64_t)prev + gap);
				}
				if (uniform) {
					for (uint32_t i = 0; i < L; i += 2u) {
						if (i + 1u < L) {
							double p0 = 0.0, p1 = 0.0;
							noteSoaPosOfTickPair(tickVals[i], tickVals[i + 1u], p0, p1);
							if (bitsOf(p0) != bitsOf(pc[i]) || bitsOf(p1) != bitsOf(pc[i + 1u])) {
								uniform = false;
								break;
							}
						} else if (bitsOf(noteSoaPosOfTick(tickVals[i])) != bitsOf(pc[i])) {
							uniform = false;
							break;
						}
					}
				}
				if (uniform) {
					for (uint32_t i = 0; i < L; ++i) ticks[i] = tickVals[i];
					ticksReady = true;
				}
			}
		}
		if (!ticksReady) {
			for (uint32_t i = 0; i < L; ++i) {
				if (!noteSoaTickOfPos(pc[i], ticks[i])
						|| (i > 0u && ticks[i] < ticks[i - 1u])) return false;
			}
		}
		for (uint32_t i = 1u; i < L; ++i) {
			const uint64_t d = (uint64_t)ticks[i] - (uint64_t)ticks[i - 1u];
			deltas[i - 1u] = d;
			if (i > 1u && d != deltas[0]) allSame = false;
		}
	} else {
		for (uint32_t i = 0; i < L; ++i) keys[i] = noteSoaKeyFromBits(bitsOf(pc[i]));
		for (uint32_t i = 1u; i < L; ++i) {
			const uint64_t d = keys[i] - keys[i - 1u];
			deltas[i - 1u] = d;
			if (i > 1u && d != deltas[0]) allSame = false;
		}
	}
	uint64_t palVal[128];
	uint8_t palCount[128];
	uint32_t K = 0;
	static thread_local SoaRangePaletteTable table;
	if (L >= 2u) {
		if (allSame) {
			palVal[0] = deltas[0];
			palCount[0] = (uint8_t)(L - 1u);
			K = 1u;
		} else {
			table.reset();
			for (uint32_t j = 0; j < L - 1u; ++j) {
				const uint64_t d = deltas[j];
				const int found = table.find(d);
				if (found < 0) {
					palVal[K] = d;
					palCount[K] = 1u;
					table.insert(d, (uint16_t)K);
					++K;
				} else {
					++palCount[found];
				}
			}
			for (uint32_t i = 1u; i < K; ++i) {
				const uint64_t v = palVal[i];
				const uint8_t c = palCount[i];
				uint32_t j = i;
				while (j > 0u && (palCount[j - 1u] < c
						|| (palCount[j - 1u] == c && palVal[j - 1u] > v))) {
					palVal[j] = palVal[j - 1u];
					palCount[j] = palCount[j - 1u];
					--j;
				}
				palVal[j] = v;
				palCount[j] = c;
			}
			table.reset();
			for (uint32_t s = 0; s < K; ++s) table.insert(palVal[s], (uint16_t)s);
		}
	}
	uint8_t flags = tickMode ? 2u : 0u;
	std::vector<uint8_t> bytes;
	bytes.reserve(256);
	bool hasDur = false;
	for (uint32_t i = 0; i < L; ++i) {
		if (bitsOf(dc[i]) != 0u) {
			hasDur = true;
			break;
		}
	}
	if (hasDur) {
		flags |= 1u;
		const uint32_t bmBytes = (L + 7u) / 8u;
		uint8_t bm[(kNoteSoaRangeMaxNotes + 7u) / 8u] = {};
		for (uint32_t i = 0; i < L; ++i) {
			if (bitsOf(dc[i]) != 0u) bm[i >> 3u] |= (uint8_t)(1u << (i & 7u));
		}
		bytes.insert(bytes.end(), bm, bm + bmBytes);
		for (uint32_t i = 0; i < L; ++i) {
			const uint64_t db = bitsOf(dc[i]);
			if (db != 0u) soaPutLE64(bytes, db);
		}
	}
	if (tickMode) soaPutVarU64(bytes, noteSoaZigZag(ticks[0]));
	else soaPutLE64(bytes, keys[0]);
	if (L >= 2u) {
		bytes.push_back((uint8_t)K);
		for (uint32_t s = 0; s < K; ++s) soaPutVarU64(bytes, palVal[s]);
		if (K > 1u) {
			for (uint32_t s = 0; s < K; ++s) bytes.push_back(palCount[s]);
			const uint32_t scaleBits = noteSoaRangeScaleBits(K);
			uint16_t freq[128];
			uint16_t cum[128];
			uint8_t counts[128];
			for (uint32_t s = 0; s < K; ++s) counts[s] = palCount[s];
			if (!noteSoaBuildFreqs(counts, K, L - 1u, scaleBits, freq, cum)) return false;
			uint32_t rcp[128];
			for (uint32_t s = 0; s < K; ++s)
				rcp[s] = freq[s] <= 1u ? 0u : (uint32_t)(0x100000000ull / (uint64_t)freq[s]);
			SoaRangeRansEncoder enc;
			for (uint32_t j = L - 1u; j-- > 0u;) {
				const int id = table.find(deltas[j]);
				if (id < 0) return false;
				enc.put(cum[id], freq[id], scaleBits, rcp[id]);
			}
			std::vector<uint8_t> stream;
			enc.finish(stream);
			bytes.insert(bytes.end(), stream.begin(), stream.end());
		}
	}
	const size_t slots = (bytes.size() + 7u) / 8u;
	if (slots == 0u || slots > 255u) return false;
	bytes.resize(slots * 8u, 0u);
	out.push_back(noteSoaDouble(noteSoaIncBits(kNoteSoaTagRange,
		(int32_t)noteSoaRangeMeta(L, (uint32_t)slots, (uint32_t)flags))));
	for (size_t s = 0; s < slots; ++s)
		out.push_back(noteSoaDouble(noteSoaReadLE64(bytes.data() + s * 8u)));
	return true;
}

static bool soaEncodeRangeChunk(const double* pc, const double* dc, uint32_t L,
		std::vector<double>& out) {
	std::vector<double> tickOut;
	if (soaEncodeRangeChunkMode(pc, dc, L, true, tickOut)) {
		out.insert(out.end(), tickOut.begin(), tickOut.end());
		return true;
	}
	return soaEncodeRangeChunkMode(pc, dc, L, false, out);
}

template <class GetIndex>
static bool soaEncodeRangeValues(const std::vector<double>& pos, const std::vector<double>& dur,
		size_t count, GetIndex&& getIndex, std::vector<double>& out) {
	out.clear();
	for (size_t at = 0; at < count;) {
		const size_t take = std::min<size_t>((size_t)kNoteSoaRangeChunkNotes, count - at);
		double pc[kNoteSoaRangeChunkNotes];
		double dc[kNoteSoaRangeChunkNotes];
		for (size_t j = 0; j < take; ++j) {
			const uint32_t ni = getIndex(at + j);
			pc[j] = pos[ni];
			dc[j] = dur[ni];
		}
		if (!soaEncodeRangeChunk(pc, dc, (uint32_t)take, out)) return false;
		at += take;
	}
	return true;
}

static inline size_t soaRawSlabElems(const std::vector<double>& dur, const std::vector<uint32_t>& noteOrder,
		const std::vector<uint32_t>& noteSlab, size_t noteStart, size_t noteCount, bool ordered,
		size_t slabOffset, uint32_t fieldChanges) {
	size_t elems = fieldChanges;
	uint32_t mu = fieldChanges > 0u ? 0u : 16u;
	bool mv = fieldChanges > 0u;
	for (size_t k = 0; k < noteCount; ++k) {
		const uint32_t ni = ordered ? noteOrder[slabOffset + k] : noteSlab[noteStart + k];
		const bool hd = dur[ni] > 0.0;
		if (hd && (!mv || mu >= 16u)) {
			++elems;
			mv = true;
			mu = 0;
		}
		++elems;
		if (hd) ++elems;
		if (mu < 16u) ++mu;
	}
	return elems;
}

static bool soaBuildStreamBlock(const std::vector<double>& pos, const std::vector<double>& dur,
		const std::vector<uint64_t>& keys, size_t n, bool includeDuration,
		std::vector<double>& data) {
	data.clear();
	static thread_local std::vector<uint8_t> bytes;
	for (size_t at = 0; at < n;) {
		const size_t take = std::min<size_t>((size_t)kNoteSoaStreamMaxNotes, n - at);
		if (!soaEncodeStreamChunk(pos.data() + at, dur.data() + at, keys.data() + at,
				(uint32_t)take, includeDuration, bytes))
			return false;
		const size_t slots = bytes.size() / 8u;
		if (slots == 0u || slots > 0xFFFFFFFFu) return false;
		data.push_back(noteSoaDouble(kNoteSoaTagStream | (uint64_t)(uint32_t)slots));
		for (size_t s = 0; s < slots; ++s)
			data.push_back(noteSoaDouble(noteSoaReadLE64(bytes.data() + s * 8u)));
		at += take;
	}
	return !data.empty();
}

struct SoaBlock {
	std::vector<double> data;
	uint64_t startNote = 0;
	uint64_t noteCount = 0;

	template <class GetNote>
	bool build(size_t n, uint64_t start, bool includeDuration, GetNote&& get) {
		data.clear();
		startNote = 0;
		noteCount = 0;
		if (n == 0) {
			startNote = start;
			noteCount = 0;
			return true;
		}
		if (n > 0xFFFFFFFFu) return false;
		const uint64_t maxElems = (uint64_t)(SIZE_MAX / sizeof(double));
		try {
			struct SlabBuild {
				uint32_t lane = 0;
				uint32_t type = 0;
				uint32_t idx = 0;
				size_t count = 0;
				size_t offset = 0;
				size_t cursor = 0;
			};
			std::vector<double> pos(n);
			std::vector<double> dur(n);
			std::vector<uint64_t> keys(n);
			uint64_t sampleKeys[9];
			uint32_t sampleCount = 0;
			for (size_t i = 0; i < n; ++i) {
				double p = 0.0, d = 0.0;
				uint32_t idx = 0, ty = 0, la = 0;
				if (!get(i, p, d, idx, ty, la)) return false;
				if (!std::isfinite(p) || !std::isfinite(d) || la > 0xFFu || ty > 0xFFFFFFu) return false;
				pos[i] = p;
				dur[i] = (includeDuration && d > 0.0) ? d : 0.0;
				const uint64_t key = ((uint64_t)idx << 32u) | ((uint64_t)ty << 8u) | (uint64_t)la;
				keys[i] = key;
				if (sampleCount < 9u) {
					bool sampled = false;
					for (uint32_t sk = 0; sk < sampleCount; ++sk)
						if (sampleKeys[sk] == key) {
							sampled = true;
							break;
						}
					if (!sampled) sampleKeys[sampleCount++] = key;
				}
			}
			if ((n >= 64u && sampleCount > 8u) || n > 512u) {
				if (soaBuildStreamBlock(pos, dur, keys, n, includeDuration, data)) {
					startNote = start;
					noteCount = (uint64_t)n;
					return true;
				}
			}
			std::vector<SlabBuild> slabs;
			std::vector<uint32_t> noteSlab(n);
			std::unordered_map<uint64_t, uint32_t> keyToSlab;
			keyToSlab.reserve(n < 1024u ? n : 1024u);
			for (size_t i = 0; i < n; ++i) {
				const uint64_t key = keys[i];
				const uint32_t la = (uint32_t)(key & 0xFFu);
				const uint32_t ty = (uint32_t)((key >> 8u) & 0xFFFFFFu);
				const uint32_t idx = (uint32_t)(key >> 32u);
				auto it = keyToSlab.find(key);
				uint32_t sid = 0;
				if (it == keyToSlab.end()) {
					if (slabs.size() >= 0xFFFFFFFFu) return false;
					sid = (uint32_t)slabs.size();
					keyToSlab.emplace(key, sid);
					SlabBuild sb;
					sb.lane = la;
					sb.type = ty;
					sb.idx = idx;
					slabs.push_back(sb);
				} else {
					sid = it->second;
				}
				noteSlab[i] = sid;
				slabs[sid].count++;
			}
			bool inlineHasRepeatedRun = false;
			{
				std::vector<uint8_t> seen(slabs.size(), 0);
				uint32_t last = 0xFFFFFFFFu;
				for (size_t i = 0; i < n; ++i) {
					const uint32_t s = noteSlab[i];
					if (s != last) {
						if (seen[s]) {
							inlineHasRepeatedRun = true;
							break;
						}
						seen[s] = 1;
						last = s;
					}
				}
			}
			size_t offset = 0;
			for (size_t si = 0; si < slabs.size(); ++si) {
				slabs[si].offset = offset;
				slabs[si].cursor = 0;
				offset += slabs[si].count;
			}
			std::vector<uint32_t> noteOrder(n);
			for (size_t i = 0; i < n; ++i) {
				const uint32_t s = noteSlab[i];
				noteOrder[slabs[s].offset + slabs[s].cursor++] = (uint32_t)i;
			}
			auto verifyOrder = [&](const std::vector<uint32_t>& order) -> bool {
				std::vector<uint32_t> rank(slabs.size(), 0);
				for (size_t oi = 0; oi < order.size(); ++oi) rank[order[oi]] = (uint32_t)oi;
				struct HeapN {
					double pos = 0.0;
					uint32_t slab = 0;
					uint32_t at = 0;
				};
				auto cmp = [&rank](const HeapN& a, const HeapN& b) {
					if (a.pos > b.pos) return true;
					if (a.pos < b.pos) return false;
					return rank[a.slab] > rank[b.slab];
				};
				std::priority_queue<HeapN, std::vector<HeapN>, decltype(cmp)> pq(cmp);
				for (size_t oi = 0; oi < order.size(); ++oi) {
					const uint32_t si = order[oi];
					if (slabs[si].count == 0) continue;
					const uint32_t firstAt = (uint32_t)slabs[si].offset;
					const uint32_t ni = noteOrder[firstAt];
					HeapN h;
					h.pos = pos[ni];
					h.slab = si;
					h.at = firstAt;
					pq.push(h);
				}
				for (size_t want = 0; want < n; ++want) {
					if (pq.empty()) return false;
					const HeapN top = pq.top();
					pq.pop();
					if ((size_t)noteOrder[top.at] != want) return false;
					const SlabBuild& s = slabs[top.slab];
					const size_t nextAt = (size_t)top.at + 1u;
					if (nextAt < s.offset + s.count) {
						const uint32_t ni = noteOrder[nextAt];
						HeapN h;
						h.pos = pos[ni];
						h.slab = top.slab;
						h.at = (uint32_t)nextAt;
						pq.push(h);
					}
				}
				return true;
			};
			std::vector<uint32_t> slabOrder(slabs.size());
			for (size_t si = 0; si < slabs.size(); ++si) slabOrder[si] = (uint32_t)si;
			bool mergeOk = verifyOrder(slabOrder);
			if (!mergeOk && slabs.size() > 1) {
				std::sort(slabOrder.begin(), slabOrder.end(), [&](uint32_t a, uint32_t b) {
					if (slabs[a].lane != slabs[b].lane) return slabs[a].lane < slabs[b].lane;
					if (slabs[a].type != slabs[b].type) return slabs[a].type < slabs[b].type;
					return slabs[a].idx < slabs[b].idx;
				});
				mergeOk = verifyOrder(slabOrder);
			}
			if (!mergeOk && n >= 64u) {
				if (soaBuildStreamBlock(pos, dur, keys, n, includeDuration, data)) {
					startNote = start;
					noteCount = (uint64_t)n;
					return true;
				}
			}
			std::vector<uint64_t>().swap(keys);
			uint64_t total = 0;
			auto addCount = [&](uint64_t add) -> bool {
				if (add > maxElems - total) return false;
				total += add;
				return true;
			};
			if (mergeOk) {
				uint32_t cl = 0, ct = 0, ci = 0;
				for (size_t oi = 0; oi < slabOrder.size(); ++oi) {
					const SlabBuild& s = slabs[slabOrder[oi]];
					bool anyCmd = false;
					if (cl != s.lane) { if (!addCount(1)) return false; cl = s.lane; anyCmd = true; }
					if (ct != s.type) { if (!addCount(1)) return false; ct = s.type; anyCmd = true; }
					if (ci != s.idx) { if (!addCount(1)) return false; ci = s.idx; anyCmd = true; }
					uint32_t maskUsed = anyCmd ? 0u : 16u;
					bool maskValid = anyCmd;
					for (size_t k = 0; k < s.count; ++k) {
						const uint32_t ni = noteOrder[s.offset + k];
						const bool hd = dur[ni] > 0.0;
						if (hd && (!maskValid || maskUsed >= 16u)) {
							if (!addCount(1)) return false;
							maskValid = true;
							maskUsed = 0;
						}
						if (!addCount(1)) return false;
						if (hd) { if (!addCount(1)) return false; }
						if (maskUsed < 16u) ++maskUsed;
					}
				}
				data.clear();
				data.reserve((size_t)std::min<uint64_t>(total, maxElems));
				cl = 0;
				ct = 0;
				ci = 0;
				uint32_t maskUsed = 16;
				size_t maskSlot = (size_t)-1;
				auto putInc = [&](uint64_t tag, uint32_t target, uint32_t& cur) -> bool {
					if (cur == target) return false;
					data.push_back(noteSoaDouble(noteSoaIncBits(tag, noteSoaDelta32(target, cur))));
					cur = target;
					return true;
				};
				std::vector<double> rangeOut;
				for (size_t oi = 0; oi < slabOrder.size(); ++oi) {
					const SlabBuild& s = slabs[slabOrder[oi]];
					const uint32_t fieldChanges = (uint32_t)((cl != s.lane) + (ct != s.type) + (ci != s.idx));
					const size_t rawElems = soaRawSlabElems(dur, noteOrder, noteSlab, 0,
						s.count, true, s.offset, fieldChanges);
					bool useRange = false;
					if (s.count >= (size_t)kNoteSoaRangeMinNotes) {
						auto idx = [&](size_t k) -> uint32_t { return noteOrder[s.offset + k]; };
						if (soaEncodeRangeValues(pos, dur, s.count, idx, rangeOut)
								&& (size_t)fieldChanges + rangeOut.size() < rawElems) useRange = true;
						else rangeOut.clear();
					}
					if (useRange) {
						putInc(kNoteSoaTagLaneInc, s.lane, cl);
						putInc(kNoteSoaTagTypeInc, s.type, ct);
						putInc(kNoteSoaTagIndexInc, s.idx, ci);
						data.insert(data.end(), rangeOut.begin(), rangeOut.end());
						maskSlot = (size_t)-1;
						maskUsed = 16;
						continue;
					}
					bool anyCmd = false;
					if (putInc(kNoteSoaTagLaneInc, s.lane, cl)) anyCmd = true;
					if (putInc(kNoteSoaTagTypeInc, s.type, ct)) anyCmd = true;
					if (putInc(kNoteSoaTagIndexInc, s.idx, ci)) anyCmd = true;
					if (anyCmd) {
						maskSlot = data.size() - 1u;
						maskUsed = 0;
					} else {
						maskSlot = (size_t)-1;
						maskUsed = 16;
					}
					for (size_t k = 0; k < s.count; ++k) {
						const uint32_t ni = noteOrder[s.offset + k];
						const double p = pos[ni];
						const double d = dur[ni];
						if (d > 0.0 && (maskSlot == (size_t)-1 || maskUsed >= 16u)) {
							data.push_back(noteSoaDouble(noteSoaIncBits(kNoteSoaTagDurMask, 0)));
							maskSlot = data.size() - 1u;
							maskUsed = 0;
						}
						if (d > 0.0) {
							const uint64_t mb = (uint64_t)1u << (32u + maskUsed);
							data[maskSlot] = noteSoaDouble(noteSoaBits(data[maskSlot]) | mb);
						}
						data.push_back(noteSoaDouble(bitsOf(p)));
						if (d > 0.0) data.push_back(noteSoaDouble(bitsOf(d)));
						if (maskUsed < 16u) ++maskUsed;
					}
				}
				startNote = start;
				noteCount = (uint64_t)n;
				return true;
			}
			const bool marker = !inlineHasRepeatedRun;
			total = marker ? 1u : 0u;
			uint32_t cl = 0, ct = 0, ci = 0;
			uint32_t maskUsed = 16;
			for (size_t i = 0; i < n; ++i) {
				const SlabBuild& s = slabs[noteSlab[i]];
				bool changed = false;
				if (cl != s.lane) { if (!addCount(1)) return false; cl = s.lane; changed = true; }
				if (ct != s.type) { if (!addCount(1)) return false; ct = s.type; changed = true; }
				if (ci != s.idx) { if (!addCount(1)) return false; ci = s.idx; changed = true; }
				if (changed) maskUsed = 0;
				if (!addCount(1)) return false;
				if (dur[i] > 0.0) {
					if (!addCount(1)) return false;
					if (maskUsed >= 16u) {
						if (!addCount(1)) return false;
						maskUsed = 0;
					}
				}
				if (maskUsed < 16u) ++maskUsed;
			}
			data.clear();
			data.reserve((size_t)std::min<uint64_t>(total, maxElems));
			if (marker) data.push_back(noteSoaDouble(noteSoaIncBits(kNoteSoaTagOrder, 0)));
			cl = 0;
			ct = 0;
			ci = 0;
			maskUsed = 16;
			size_t maskSlot = (size_t)-1;
			auto putInc = [&](uint64_t tag, uint32_t target, uint32_t& cur) -> bool {
				if (cur == target) return false;
				data.push_back(noteSoaDouble(noteSoaIncBits(tag, noteSoaDelta32(target, cur))));
				cur = target;
				return true;
			};
			std::vector<double> rangeOut;
			for (size_t runStart = 0; runStart < n;) {
				const uint32_t sid = noteSlab[runStart];
				size_t runEnd = runStart + 1u;
				while (runEnd < n && noteSlab[runEnd] == sid) ++runEnd;
				const size_t runCount = runEnd - runStart;
				const SlabBuild& s = slabs[sid];
				const uint32_t fieldChanges = (uint32_t)((cl != s.lane) + (ct != s.type) + (ci != s.idx));
				const size_t rawElems = soaRawSlabElems(dur, noteOrder, noteSlab, runStart,
					runCount, false, 0, fieldChanges);
				bool useRange = false;
				if (runCount >= (size_t)kNoteSoaRangeMinNotes) {
					auto idx = [&](size_t k) -> uint32_t { return (uint32_t)(runStart + k); };
					if (soaEncodeRangeValues(pos, dur, runCount, idx, rangeOut)
							&& (size_t)fieldChanges + rangeOut.size() < rawElems) useRange = true;
					else rangeOut.clear();
				}
				if (useRange) {
					putInc(kNoteSoaTagLaneInc, s.lane, cl);
					putInc(kNoteSoaTagTypeInc, s.type, ct);
					putInc(kNoteSoaTagIndexInc, s.idx, ci);
					data.insert(data.end(), rangeOut.begin(), rangeOut.end());
					maskSlot = (size_t)-1;
					maskUsed = 16;
					runStart = runEnd;
					continue;
				}
				bool anyCmd = false;
				if (putInc(kNoteSoaTagLaneInc, s.lane, cl)) anyCmd = true;
				if (putInc(kNoteSoaTagTypeInc, s.type, ct)) anyCmd = true;
				if (putInc(kNoteSoaTagIndexInc, s.idx, ci)) anyCmd = true;
				if (anyCmd) {
					maskSlot = data.size() - 1u;
					maskUsed = 0;
				} else {
					maskSlot = (size_t)-1;
					maskUsed = 16;
				}
				for (size_t k = 0; k < runCount; ++k) {
					const size_t i = runStart + k;
					const double p = pos[i];
					const double d = dur[i];
					if (d > 0.0 && (maskSlot == (size_t)-1 || maskUsed >= 16u)) {
						data.push_back(noteSoaDouble(noteSoaIncBits(kNoteSoaTagDurMask, 0)));
						maskSlot = data.size() - 1u;
						maskUsed = 0;
					}
					if (d > 0.0) {
						const uint64_t mb = (uint64_t)1u << (32u + maskUsed);
						data[maskSlot] = noteSoaDouble(noteSoaBits(data[maskSlot]) | mb);
					}
					data.push_back(noteSoaDouble(bitsOf(p)));
					if (d > 0.0) data.push_back(noteSoaDouble(bitsOf(d)));
					if (maskUsed < 16u) ++maskUsed;
				}
				runStart = runEnd;
			}
			startNote = start;
			noteCount = (uint64_t)n;
			return true;
		} catch (...) {
			data.clear();
			startNote = 0;
			noteCount = 0;
			return false;
		}
	}

	bool buildFromNotes(const Note* notes, size_t n, uint64_t start, bool includeDuration) {
		if (n != 0 && !notes) return false;
		auto get = [notes](size_t i, double& pos, double& dur, uint32_t& idx, uint32_t& ty, uint32_t& la) -> bool {
			const Note& q = notes[i];
			pos = q.pos;
			dur = q.dur;
			idx = q.idx;
			ty = (uint32_t)(q.kindLo >> 8) & 0xFFFFFFu;
			la = (uint32_t)(q.kindLo & 0xFFu);
			return true;
		};
		return build(n, start, includeDuration, get);
	}

	double* flatDoubles() { return data.empty() ? nullptr : data.data(); }
	const double* flatDoubles() const { return data.empty() ? nullptr : data.data(); }
	uint64_t elemCount() const { return (uint64_t)data.size(); }
	uint64_t blockBytes() const { return (uint64_t)data.size() * sizeof(double); }
};

// ---------------------------------------------------------------------------
// v11 hybrid shard helpers
// ---------------------------------------------------------------------------

// A chord (equal-position run) stays in one part. Any duration sends it to part
// 1. A run with no duration goes to part 1 only when the gap to the next
// distinct position is over 32 ms (the last run uses the gap to the previous
// one). Dense tap runs with gaps of 32 ms or less go to part 2.
static inline bool hybridGroupIsNormal(const Note* group, size_t groupCount,
		bool hasNext, double nextPos, bool hasPrev, double prevPos) {
	for (size_t i = 0; i < groupCount; ++i)
		if (group[i].dur > 0.0) return true;
	if (hasNext) return nextPos - group[0].pos > kHybridGapSeconds;
	if (hasPrev) return group[0].pos - prevPos > kHybridGapSeconds;
	return true;
}

// Splits one shard slice (sorted notes [begin, begin + count)) into the two
// hybrid parts. Uses notes outside the slice only to see the next gap after the
// last chord of the slice.
static inline bool splitHybridShardNotes(const Note* notes, size_t n, size_t begin, size_t count,
		std::vector<Note>& normal, std::vector<Note>& dense) {
	normal.clear();
	dense.clear();
	if (!notes || count == 0 || begin > n || count > n - begin) return false;
	try {
		const size_t end = begin + count;
		size_t i = begin;
		while (i < end) {
			const double pos = notes[i].pos;
			size_t j = i + 1;
			while (j < end && notes[j].pos == pos) ++j;
			// The next distinct position can be in a later slice. Equal positions
			// always share one grid cell, so a chord never straddles the slice.
			size_t nj = j;
			while (nj < n && notes[nj].pos == pos) ++nj;
			const bool hasNext = nj < n;
			const double nextPos = hasNext ? notes[nj].pos : 0.0;
			const bool hasPrev = i > 0;
			const double prevPos = hasPrev ? notes[i - 1].pos : 0.0;
			std::vector<Note>& dst = hybridGroupIsNormal(notes + i, j - i, hasNext, nextPos,
				hasPrev, prevPos) ? normal : dense;
			dst.insert(dst.end(), notes + i, notes + j);
			i = j;
		}
	} catch (...) {
		return false;
	}
	return true;
}

// Encodes one 0.5 s hybrid shard record. Part 1 is stored as flat SOA command
// slots (part 2 is a v10 plane record). The record is written directly into
// out. When normalCount is zero, normal may be null; the same holds for dense.
static inline bool encodeHybridShard(const Note* normal, size_t normalCount,
		const Note* dense, size_t denseCount, double basePos,
		const uint64_t* globalDur, size_t globalDurCount,
		std::vector<uint8_t>& out, FileShardMeta& meta) {
	out.clear();
	meta = FileShardMeta();
	const double endPos = basePos + (double)kHybridShardUnits * kShardUnitSeconds;
	if (!std::isfinite(basePos) || !std::isfinite(endPos) || !(endPos > basePos)) return false;
	if (normalCount > kMaxNoteCount || denseCount > kMaxNoteCount) return false;
	if (normalCount == 0 && denseCount == 0) return false;
	if (normalCount > kMaxNoteCount - denseCount) return false;
	if ((normalCount && !normal) || (denseCount && !dense)) return false;
	auto checkPart = [&](const Note* p, size_t cnt, bool densePart) -> bool {
		for (size_t i = 0; i < cnt; ++i) {
			const Note& q = p[i];
			if (!std::isfinite(q.pos) || !std::isfinite(q.dur) || !(q.dur >= 0.0)) return false;
			if (!(q.pos >= basePos && q.pos < endPos)) return false;
			if (i && q.pos < p[i - 1].pos) return false;
			if (densePart && q.dur > 0.0) return false;
		}
		return true;
	};
	if (!checkPart(normal, normalCount, false) || !checkPart(dense, denseCount, true)) return false;
	// Equal positions must stay in one part so the merge cannot reorder notes.
	if (normalCount && denseCount) {
		size_t a = 0, b = 0;
		while (a < denseCount && b < normalCount) {
			if (dense[a].pos < normal[b].pos) ++a;
			else if (normal[b].pos < dense[a].pos) ++b;
			else return false;
		}
	}
	SoaBlock soa;
	if (normalCount > 0) {
		if (!soa.buildFromNotes(normal, normalCount, 0, true)) return false;
		if (soa.elemCount() == 0 || soa.elemCount() > kMaxNoteCount / 8u) return false;
	}
	const uint64_t normalSlots = soa.elemCount();
	std::vector<uint8_t> denseBlob;
	FileShardMeta denseMeta;
	if (denseCount > 0) {
		if (!encodeFileShard(dense, denseCount, basePos, globalDur, globalDurCount,
				denseBlob, denseMeta, endPos, kHybridShardUnits, 1)) return false;
		if ((uint64_t)denseBlob.size() > kMaxNoteCount / 2u) return false;
	}
	const uint64_t denseBytes = (uint64_t)denseBlob.size();
	try {
		out.reserve(32u + (size_t)(normalSlots * 8u) + denseBlob.size());
	} catch (...) {
		out.clear();
		return false;
	}
	out.push_back(kHybridRecordMagic);
	out.push_back(kHybridRecordVersion);
	out.push_back(kHybridShardUnits);
	out.push_back(0);
	appendLE64(out, bitsOf(basePos));
	putVar(out, (uint64_t)normalCount);
	putVar(out, (uint64_t)denseCount);
	putVar(out, normalSlots);
	putVar(out, denseBytes);
	// CRC16 over the header prefix and the whole body, in body byte order.
	uint16_t crc = crc16Update(0xFFFFu, out.data(), out.size());
	if (normalSlots > 0) {
		const double* nd = soa.flatDoubles();
		for (size_t k = 0; k < (size_t)normalSlots; ++k) {
			const uint64_t b = bitsOf(nd[k]);
			uint8_t le[8];
			for (int j = 0; j < 8; ++j) le[j] = (uint8_t)((b >> (8 * j)) & 0xFFu);
			crc = crc16Update(crc, le, 8u);
		}
	}
	if (denseBytes > 0) crc = crc16Update(crc, denseBlob.data(), denseBlob.size());
	appendLE16(out, crc);
	if (normalSlots > 0) {
		const size_t at = out.size();
		out.resize(at + (size_t)(normalSlots * 8u));
		const double* nd = soa.flatDoubles();
		for (size_t k = 0; k < (size_t)normalSlots; ++k) {
			const uint64_t b = bitsOf(nd[k]);
			for (int j = 0; j < 8; ++j) out[at + k * 8u + (size_t)j] = (uint8_t)((b >> (8 * j)) & 0xFFu);
		}
	}
	if (denseBytes > 0) out.insert(out.end(), denseBlob.begin(), denseBlob.end());
	if ((uint64_t)out.size() > kMaxNoteCount) {
		out.clear();
		return false;
	}
	meta.basePos = basePos;
	meta.endPos = endPos;
	meta.spanUnits = kHybridShardUnits;
	meta.payloadHash = crc;
	meta.recordBytes = out.size();
	meta.normalCount = normalCount;
	meta.denseCount = denseCount;
	meta.normalSlots = normalSlots;
	meta.denseBytes = denseBytes;
	if (denseCount > 0) {
		meta.flags = denseMeta.flags;
		meta.constMask = denseMeta.constMask;
		meta.scaleExp = denseMeta.scaleExp;
		meta.posBytes = denseMeta.posBytes;
		meta.durBytes = denseMeta.durBytes;
		meta.idxBytes = denseMeta.idxBytes;
		meta.laneBytes = denseMeta.laneBytes;
		meta.typeBytes = denseMeta.typeBytes;
	}
	return true;
}

// Caller-supplied random-access byte sink. writeAt must write exactly bytes at
// offset; readAt must read exactly bytes. Offsets are absolute file offsets.
struct ChartStreamSink {
	void* user = nullptr;
	bool (*writeAt)(void* user, uint64_t offset, const uint8_t* data, size_t bytes) = nullptr;
	bool (*readAt)(void* user, uint64_t offset, uint8_t* data, size_t bytes) = nullptr;
};

// Streaming in-place v11 chart writer. The header and seek table sit before the
// data, so the writer lays out the fixed regions first, emits one 0.5 s
// hybrid shard record at a time straight to the sink, then patches the seek
// table and header. Memory holds one pending chord, one cell of normal/dense
// notes and one shard record buffer, so the caller can encode huge charts.
class HybridChartWriter {
public:
	bool begin(const ChartStreamSink& sink, const uint64_t* globalDurBits, size_t globalDurCount,
			double firstPos, double lastPos, uint64_t expectedNotes) {
		started_ = false;
		finished_ = false;
		failed_ = false;
		acceptedNotes_ = 0;
		shardCount_ = 0;
		cursor_ = 0;
		haveCell_ = false;
		havePending_ = false;
		havePrevGroup_ = false;
		normalPart_.clear();
		densePart_.clear();
		pendingNotes_.clear();
		seekOffsets_.clear();
		globalDur_.clear();
		if (!sink.writeAt || !sink.readAt || expectedNotes == 0 || expectedNotes > kMaxNoteCount)
			return false;
		if (globalDurCount > 0 && !globalDurBits) return false;
		if (globalDurCount > kMaxNoteCount) return false;
		try {
			globalDur_.assign(globalDurBits, globalDurBits + globalDurCount);
		} catch (...) {
			return false;
		}
		for (uint64_t b : globalDur_) {
			const double d = doubleOf(b);
			if (!std::isfinite(d) || !(d > 0.0)) return false;
		}
		std::sort(globalDur_.begin(), globalDur_.end());
		globalDur_.erase(std::unique(globalDur_.begin(), globalDur_.end()), globalDur_.end());
		if (!secondOfPos(firstPos, baseSecond_) || !secondOfPos(lastPos, lastSecond_)
				|| lastSecond_ < baseSecond_) return false;
			const uint64_t seekCount = (uint64_t)(lastSecond_ - baseSecond_) + 1u;
		if (seekCount > (kMaxNoteCount - sizeof(FileHeader)) / 8ull
				|| seekCount > (uint64_t)(SIZE_MAX / sizeof(uint64_t))) return false;
		seekCount_ = seekCount;
		dataOffset_ = (uint64_t)sizeof(FileHeader) + seekCount_ * 8ull;
		if (dataOffset_ > kMaxNoteCount) return false;
		std::vector<uint8_t> globalBlock;
		try {
			globalBlock.reserve(32u + globalDur_.size() * 8u);
		} catch (...) {
			return false;
		}
		globalBlock.insert(globalBlock.end(), { 'F', 'G', 'D', '1' });
		putVar(globalBlock, (uint64_t)globalDur_.size());
		for (uint64_t b : globalDur_) appendLE64(globalBlock, b);
		appendLE16(globalBlock, crc16ccitt(globalBlock.data(), globalBlock.size()));
		if ((uint64_t)globalBlock.size() > kMaxNoteCount - dataOffset_) return false;
		shardStartOffset_ = dataOffset_ + (uint64_t)globalBlock.size();
		if (!sink.writeAt(sink.user, dataOffset_, globalBlock.data(), globalBlock.size()))
			return false;
		try {
			seekOffsets_.assign((size_t)seekCount_, 0);
		} catch (...) {
			return false;
		}
		sink_ = sink;
		shardBlob_.clear();
		cursor_ = shardStartOffset_;
		expectedNotes_ = expectedNotes;
		started_ = true;
		return true;
	}

	// Adds notes at one position. Notes at the same position merge into one
	// pending chord, so a chord can never split across parts. Each note keeps
	// its fields; its position is set to pos.
	bool addGroup(double pos, const Note* notes, size_t count, uint64_t copies = 1) {
		if (!started_ || finished_ || failed_) return false;
		if (!std::isfinite(pos) || !notes || count == 0 || copies == 0) return fail();
		if ((uint64_t)count > kMaxNoteCount / copies) return fail();
		const uint64_t add = (uint64_t)count * copies;
		if (acceptedNotes_ > expectedNotes_ || add > expectedNotes_ - acceptedNotes_)
			return fail();
		for (size_t i = 0; i < count; ++i) {
			const Note& q = notes[i];
			if (!std::isfinite(q.dur) || !(q.dur >= 0.0)) return fail();
		}
		try {
			if (havePending_ && pos < pendingPos_) return fail();
			if (havePending_ && pos > pendingPos_) {
				if (!finalizePending(true, pos)) return false;
			}
			if (!havePending_) {
				pendingPos_ = pos;
				havePending_ = true;
				pendingNotes_.clear();
			}
			const size_t old = pendingNotes_.size();
			pendingNotes_.resize(old + (size_t)add);
			for (uint64_t c = 0; c < copies; ++c) {
				for (size_t i = 0; i < count; ++i) {
					Note q = notes[i];
					q.pos = pos;
					pendingNotes_[old + (size_t)(c * (uint64_t)count + i)] = q;
				}
			}
		} catch (...) {
			return fail();
		}
		acceptedNotes_ += add;
		return true;
	}

	bool finish() {
		if (!started_ || finished_ || failed_) return false;
		finished_ = true;
		if (havePending_) {
			if (!finalizePending(false, 0.0)) return false;
		}
		if (!flushCell()) return false;
		if (acceptedNotes_ != expectedNotes_ || shardCount_ == 0 || shardCount_ > 0xFFFFFFFFull)
			return fail();
		if (seekOffsets_.empty() || seekOffsets_.front() == 0 || seekOffsets_.back() == 0)
			return fail();
		if (cursor_ < (uint64_t)sizeof(FileHeader) || cursor_ > kMaxNoteCount) return fail();
		std::vector<uint8_t> seekBytes;
		try {
			seekBytes.resize((size_t)seekCount_ * 8u);
		} catch (...) {
			return fail();
		}
		for (size_t b = 0; b < (size_t)seekCount_; ++b) {
			const uint64_t v = seekOffsets_[b];
			uint8_t* q = seekBytes.data() + b * 8u;
			for (int k = 0; k < 8; ++k) q[k] = (uint8_t)((v >> (8 * k)) & 0xFFu);
		}
		if (!seekBytes.empty() && !sink_.writeAt(sink_.user, sizeof(FileHeader),
				seekBytes.data(), seekBytes.size())) return fail();
		uint64_t bodyHash = 0xcbf29ce484222325ull;
		{
			uint8_t buf[1u << 16];
			uint64_t at = sizeof(FileHeader);
			const uint64_t end = cursor_;
			while (at < end) {
				const size_t want = (size_t)std::min<uint64_t>(end - at, sizeof(buf));
				if (!sink_.readAt(sink_.user, at, buf, want)) return fail();
				bodyHash = fnv1a(buf, want, bodyHash);
				at += want;
			}
		}
		FileHeader fh{};
		std::memcpy(fh.magic, "FVC6", 4);
		fh.ver = kFileVersion;
		fh.headerBytes = sizeof(FileHeader);
		fh.shardCount = (uint32_t)shardCount_;
		fh.flags = 0;
		fh.noteCount = expectedNotes_;
		fh.dirOffset = sizeof(FileHeader);
		fh.dataOffset = dataOffset_;
		fh.fileBytes = cursor_;
		fh.bodyHash = bodyHash;
		std::memcpy(&fh.reserved, &baseSecond_, 8);
		uint8_t headerBytes[sizeof(FileHeader)];
		std::memcpy(headerBytes, &fh, sizeof(fh));
		if (!sink_.writeAt(sink_.user, 0, headerBytes, sizeof(headerBytes))) return fail();
		return true;
	}

	bool ok() const { return started_ && finished_ && !failed_; }
	uint64_t noteCount() const { return acceptedNotes_; }
	uint32_t shardCount() const { return (uint32_t)shardCount_; }
	uint64_t fileBytes() const { return cursor_; }

private:
	bool fail() { failed_ = true; return false; }

	bool finalizePending(bool hasNext, double nextPos) {
		const bool normal = hybridGroupIsNormal(pendingNotes_.data(), pendingNotes_.size(),
			hasNext, nextPos, havePrevGroup_, prevGroupPos_);
		const double unit = (double)kHybridShardUnits * kShardUnitSeconds;
		const double base = std::floor(pendingPos_ / unit) * unit;
		if (!std::isfinite(base)) return fail();
		if (haveCell_ && base != curBase_) {
			if (base < curBase_) return fail();
			if (!flushCell()) return false;
		}
		if (!haveCell_) {
			curBase_ = base;
			haveCell_ = true;
		}
		if (!(pendingPos_ >= curBase_ && pendingPos_ < curBase_ + unit)) return fail();
		try {
			std::vector<Note>& dst = normal ? normalPart_ : densePart_;
			dst.insert(dst.end(), pendingNotes_.begin(), pendingNotes_.end());
		} catch (...) {
			return fail();
		}
		prevGroupPos_ = pendingPos_;
		havePrevGroup_ = true;
		havePending_ = false;
		pendingNotes_.clear();
		return true;
	}

	bool flushCell() {
		if (!haveCell_) return true;
		if (normalPart_.empty() && densePart_.empty()) return fail();
		const uint64_t* gdur = globalDur_.empty() ? nullptr : globalDur_.data();
		FileShardMeta meta;
		if (!encodeHybridShard(
				normalPart_.empty() ? nullptr : normalPart_.data(), normalPart_.size(),
				densePart_.empty() ? nullptr : densePart_.data(), densePart_.size(),
				curBase_, gdur, globalDur_.size(), shardBlob_, meta)) return fail();
		if (shardBlob_.empty() || (uint64_t)shardBlob_.size() > kMaxNoteCount
				|| cursor_ > kMaxNoteCount
				|| (uint64_t)shardBlob_.size() > kMaxNoteCount - cursor_) return fail();
		const double endPos = curBase_ + (double)kHybridShardUnits * kShardUnitSeconds;
		int64_t sec = 0;
		if (!secondOfPos(curBase_, sec)) return fail();
		int guard = 0;
		for (; guard < 16 && (double)sec < endPos; ++sec, ++guard) {
			if (sec < baseSecond_) continue;
			if (sec > lastSecond_) break;
			const uint64_t bucket = (uint64_t)(sec - baseSecond_);
			if (bucket >= seekCount_) return fail();
			if (seekOffsets_[(size_t)bucket] == 0) seekOffsets_[(size_t)bucket] = cursor_;
		}
		if (!sink_.writeAt(sink_.user, cursor_, shardBlob_.data(), shardBlob_.size()))
			return fail();
		cursor_ += shardBlob_.size();
		++shardCount_;
		normalPart_.clear();
		densePart_.clear();
		haveCell_ = false;
		return true;
	}

	ChartStreamSink sink_{};
	std::vector<uint64_t> globalDur_;
	std::vector<uint64_t> seekOffsets_;
	std::vector<Note> pendingNotes_;
	std::vector<Note> normalPart_;
	std::vector<Note> densePart_;
	std::vector<uint8_t> shardBlob_;
	int64_t baseSecond_ = 0;
	int64_t lastSecond_ = 0;
	uint64_t seekCount_ = 0;
	uint64_t dataOffset_ = 0;
	uint64_t shardStartOffset_ = 0;
	uint64_t expectedNotes_ = 0;
	uint64_t acceptedNotes_ = 0;
	uint64_t shardCount_ = 0;
	uint64_t cursor_ = 0;
	double pendingPos_ = 0.0;
	double prevGroupPos_ = 0.0;
	double curBase_ = 0.0;
	bool started_ = false;
	bool finished_ = false;
	bool failed_ = false;
	bool haveCell_ = false;
	bool havePending_ = false;
	bool havePrevGroup_ = false;
};

static inline bool chartVectorSinkWriteAt(void* user, uint64_t offset, const uint8_t* data, size_t bytes) {
	if (!user || (!data && bytes != 0)) return false;
	std::vector<uint8_t>* out = (std::vector<uint8_t>*)user;
	if (offset > (uint64_t)SIZE_MAX || (size_t)offset > SIZE_MAX - bytes) return false;
	const size_t end = (size_t)offset + bytes;
	try {
		if (end > out->size()) out->resize(end);
	} catch (...) {
		return false;
	}
	if (bytes) std::memcpy(out->data() + (size_t)offset, data, bytes);
	return true;
}

static inline bool chartVectorSinkReadAt(void* user, uint64_t offset, uint8_t* data, size_t bytes) {
	if (!user || (!data && bytes != 0)) return false;
	const std::vector<uint8_t>* out = (const std::vector<uint8_t>*)user;
	if (offset > (uint64_t)out->size() || bytes > out->size() - (size_t)offset) return false;
	if (bytes) std::memcpy(data, out->data() + (size_t)offset, bytes);
	return true;
}

// Encodes a v11 hybrid chart into out through the streaming writer. The output
// is built directly at its final offsets; one shard of split notes and one
// shard record buffer exist at a time.
static inline bool encodeFile(const Note* notes, size_t n, std::vector<uint8_t>& out, int threads = 0) {
	(void)threads;
	out.clear();
	if (n == 0) {
		FileHeader fh{};
		std::memcpy(fh.magic, "FVC6", 4);
		fh.ver = kFileVersion;
		fh.headerBytes = sizeof(FileHeader);
		fh.shardCount = 0;
		fh.flags = 0;
		fh.noteCount = 0;
		fh.dirOffset = sizeof(FileHeader);
		fh.dataOffset = sizeof(FileHeader);
		fh.fileBytes = sizeof(FileHeader);
		fh.bodyHash = 0xcbf29ce484222325ull;
		int64_t baseSecond = 0;
		std::memcpy(&fh.reserved, &baseSecond, 8);
		try {
			out.resize(sizeof(FileHeader));
		} catch (...) {
			out.clear();
			return false;
		}
		std::memcpy(out.data(), &fh, sizeof(fh));
		return true;
	}
	if (!notes || (uint64_t)n > kMaxNoteCount) return false;
	std::vector<uint64_t> globalDur;
	try {
		globalDur.reserve(std::min<size_t>(n, 1024));
		for (size_t i = 0; i < n; ++i) {
			const uint64_t pb = bitsOf(notes[i].pos);
			const uint64_t db = bitsOf(notes[i].dur);
			if ((pb & 0x7FF0000000000000ull) == 0x7FF0000000000000ull) return false;
			if ((db & 0x7FF0000000000000ull) == 0x7FF0000000000000ull) return false;
			if (!(notes[i].dur >= 0.0)) return false;
			if (notes[i].dur > 0.0) globalDur.push_back(db);
		}
	} catch (...) {
		return false;
	}
	ChartStreamSink sink;
	sink.user = &out;
	sink.writeAt = &chartVectorSinkWriteAt;
	sink.readAt = &chartVectorSinkReadAt;
	HybridChartWriter writer;
	if (!writer.begin(sink, globalDur.data(), globalDur.size(),
			notes[0].pos, notes[n - 1].pos, (uint64_t)n)) {
		out.clear();
		return false;
	}
	for (size_t i = 0; i < n;) {
		size_t j = i + 1;
		while (j < n && notes[j].pos == notes[i].pos) ++j;
		if (!writer.addGroup(notes[i].pos, notes + i, j - i)) {
			out.clear();
			return false;
		}
		i = j;
	}
	if (!writer.finish()) {
		out.clear();
		return false;
	}
	return true;
}

// Streaming merge reader for one hybrid shard: normal notes come lazily from
// the stored SOA slots, dense notes come from the inner plane record. Both
// parts are already sorted, so a two-way merge keeps exact order.
struct HybridShardCursor {
	const ParsedFileShardRecord* hrec = nullptr;
	std::vector<double> normalElems;
	NoteSoaReader normalRd;
	uint64_t normalLeft = 0;
	bool haveNormalPending = false;
	Note normalPending{};
	std::vector<Note> denseNotes;
	uint64_t denseAt = 0;
	bool denseFused = false;
	FusedShardDecoder denseDec;
	FusedShardDecoder::DecodeCursor denseCur;
	std::unique_ptr<Note[]> denseChunk;
	size_t denseChunkCap = 0;
	size_t denseChunkCount = 0;
	size_t denseChunkPos = 0;
	uint64_t denseTotal = 0;
	uint64_t denseFetched = 0;
	uint64_t denseUsed = 0;
	double basePos = 0.0;
	double endPos = 0.0;
	double lastPos = 0.0;
	bool haveLast = false;
	uint64_t total = 0;
	uint64_t produced = 0;

	bool init(const ParsedFileShardRecord& r, const uint64_t* globalDur, size_t globalDurCount,
			size_t denseChunkNotes = 65536u) {
		hrec = nullptr;
		normalLeft = 0;
		haveNormalPending = false;
		denseAt = 0;
		denseFused = false;
		denseChunk.reset();
		denseChunkCap = 0;
		denseChunkCount = 0;
		denseChunkPos = 0;
		denseTotal = 0;
		denseFetched = 0;
		denseUsed = 0;
		haveLast = false;
		produced = 0;
		total = 0;
		denseNotes.clear();
		if (!r.hybrid || r.noteCount == 0 || r.noteCount > (uint64_t)(SIZE_MAX / sizeof(Note))) return false;
		basePos = r.meta.basePos;
		endPos = r.meta.endPos;
		if (!std::isfinite(basePos) || !std::isfinite(endPos) || !(endPos > basePos)) return false;
		hrec = &r;
		total = r.noteCount;
		if (r.normalCount > 0) {
			if (!r.normalBody || r.normalSlots == 0 || r.normalBodyBytes != r.normalSlots * 8u) return false;
			if (r.normalSlots > (uint64_t)(SIZE_MAX / sizeof(double))) return false;
			try {
				normalElems.resize((size_t)r.normalSlots);
			} catch (...) {
				return false;
			}
			for (size_t k = 0; k < (size_t)r.normalSlots; ++k)
				normalElems[k] = doubleOf(readLE64(r.normalBody + k * 8u));
			normalRd.reset(normalElems.data(), (uint64_t)normalElems.size());
			if (!normalRd.ok) return false;
			normalLeft = r.normalCount;
		}
		if (r.denseCount > 0) {
			if (!r.denseBody || r.denseBytes == 0) return false;
			ParsedFileShardRecord drec;
			if (!parseFileShardRecord(r.denseBody, (size_t)r.denseBytes, drec)) return false;
			if (drec.hybrid || drec.noteCount != r.denseCount) return false;
			if (drec.meta.basePos != basePos || drec.meta.endPos != endPos
				|| drec.meta.spanUnits != r.meta.spanUnits) return false;
			if (r.denseCount > (uint64_t)(SIZE_MAX / sizeof(Note))) return false;
			denseTotal = r.denseCount;
			const int fs = initFusedFileShard(drec, basePos, denseDec, nullptr, 0, true);
			if (fs < 0) return false;
			if (fs > 0) {
				denseFused = true;
				denseCur = denseDec.initialCursor();
				const size_t want = denseChunkNotes == 0 ? 65536u : denseChunkNotes;
				denseChunkCap = (size_t)std::min<uint64_t>(r.denseCount,
					(uint64_t)std::max<size_t>(1u, want));
				try {
					denseChunk.reset(new Note[denseChunkCap]);
				} catch (...) {
					return false;
				}
			} else {
				try {
					denseNotes.resize((size_t)r.denseCount);
				} catch (...) {
					return false;
				}
				static thread_local DecodeScratch decodeScratch;
				if (!decodeFileShardBodyTo(drec, basePos, globalDur, globalDurCount,
						denseNotes.data(), &decodeScratch)) {
					denseNotes.clear();
					return false;
				}
			}
		}
		return true;
	}

	bool fillDenseChunk() {
		if (!denseFused || denseFetched >= denseTotal) return false;
		const size_t base = (size_t)denseFetched;
		const size_t take = (size_t)std::min<uint64_t>(denseTotal - denseFetched,
			(uint64_t)denseChunkCap);
		if (!denseDec.decodeChunkRange(denseChunk.get(), base, base + take, denseCur)) return false;
		if (denseCur.at != base + take) return false;
		denseChunkCount = take;
		denseChunkPos = 0;
		denseFetched += take;
		return true;
	}

	bool nextNormal(Note& out) {
		NoteSoaNote q;
		if (!normalRd.next(q)) return false;
		if (!std::isfinite(q.pos) || !std::isfinite(q.dur) || !(q.dur >= 0.0)) return false;
		if (q.type > 0xFFFFFFu || q.lane > 0xFFu) return false;
		out = makeNote(q.pos, q.dur, q.idx, q.type, q.lane);
		return true;
	}

	bool next(Note& out) {
		if (produced >= total) return false;
		if (!haveNormalPending && normalLeft > 0) {
			if (!nextNormal(normalPending)) return false;
			haveNormalPending = true;
		}
		Note d{};
		const bool hasN = haveNormalPending;
		bool hasD = false;
		if (denseFused) {
			if (denseChunkPos >= denseChunkCount && denseUsed < denseTotal) {
				if (!fillDenseChunk()) return false;
			}
			if (denseChunkPos < denseChunkCount) {
				const Note& cand = denseChunk[denseChunkPos];
				if (!std::isfinite(cand.pos) || !std::isfinite(cand.dur) || !(cand.dur >= 0.0)) return false;
				if (cand.dur > 0.0) return false;
				d = cand;
				hasD = true;
			}
		} else if (denseAt < denseNotes.size()) {
			const Note& cand = denseNotes[(size_t)denseAt];
			if (!std::isfinite(cand.pos) || !std::isfinite(cand.dur) || !(cand.dur >= 0.0)) return false;
			if (cand.dur > 0.0) return false;
			d = cand;
			hasD = true;
		}
		if (!hasN && !hasD) return false;
		if (!hasD || (hasN && normalPending.pos <= d.pos)) {
			out = normalPending;
			haveNormalPending = false;
			--normalLeft;
		} else {
			out = d;
			if (denseFused) {
				++denseChunkPos;
				++denseUsed;
			} else {
				++denseAt;
			}
		}
		if (!(out.pos >= basePos && out.pos < endPos)) return false;
		if (haveLast && out.pos < lastPos) return false;
		lastPos = out.pos;
		haveLast = true;
		++produced;
		return true;
	}

	bool finish() {
		if (produced != total) return false;
		if (denseFused) {
			if (denseUsed != denseTotal || denseFetched != denseTotal) return false;
			if (!denseDec.finishCursor(denseCur)) return false;
		} else if (denseAt != denseNotes.size()) {
			return false;
		}
		if (normalLeft != 0 || haveNormalPending) return false;
		return true;
	}
};

static inline bool decodeHybridShardNotes(const ParsedFileShardRecord& r, const uint64_t* globalDur,
		size_t globalDurCount, std::vector<Note>& out) {
	out.clear();
	if (!r.hybrid || r.noteCount == 0 || r.noteCount > (uint64_t)(SIZE_MAX / sizeof(Note))) return false;
	HybridShardCursor cur;
	if (!cur.init(r, globalDur, globalDurCount)) return false;
	const size_t n = (size_t)r.noteCount;
	try {
		out.resize(n);
	} catch (...) {
		out.clear();
		return false;
	}
	for (size_t i = 0; i < n; ++i) {
		if (!cur.next(out[i])) {
			out.clear();
			return false;
		}
	}
	if (!cur.finish()) {
		out.clear();
		return false;
	}
	return true;
}

template <class Target>
static inline bool decodeHybridShardIntoTarget(const ParsedFileShardRecord& r, const uint64_t* globalDur,
		size_t globalDurCount, Target& out) {
	if (!r.hybrid || r.noteCount == 0 || r.noteCount > (uint64_t)(SIZE_MAX / sizeof(Note))) return false;
	HybridShardCursor cur;
	if (!cur.init(r, globalDur, globalDurCount)) return false;
	const size_t n = (size_t)r.noteCount;
	if (!out.configure(n, 0, 0, 0, 0, 0.0)) return false;
	if constexpr (Fvc6HasTargetWorkerReport<Target>::value) out.decodeTargetWorkers(1);
	for (size_t i = 0; i < n; ++i) {
		Note q{};
		if (!cur.next(q)) return false;
		out.setPos(i, q.pos);
		out.setDur(i, q.dur);
		out.setIdx(i, q.idx);
		out.setLane(i, laneOf(q));
		out.setType(i, typeOf(q));
	}
	return cur.finish();
}

struct ChunkDecodeBarrier {
	std::atomic<unsigned> entered{ 0 };
	std::atomic<unsigned> generation{ 0 };
	unsigned total = 1;

	explicit ChunkDecodeBarrier(unsigned n) : total(n ? n : 1u) {}
	void wait() {
		const unsigned g = generation.load(std::memory_order_acquire);
		if (entered.fetch_add(1u, std::memory_order_acq_rel) + 1u == total) {
			entered.store(0u, std::memory_order_relaxed);
			generation.store(g + 1u, std::memory_order_release);
			return;
		}
		unsigned spin = 0;
		while (generation.load(std::memory_order_acquire) == g) {
			if (++spin > 8192u) {
				std::this_thread::yield();
				spin = 0;
			}
		}
	}
};

struct DenseDecodePool {
	struct Job {
		FusedShardDecoder* dec = nullptr;
		Note* chunk = nullptr;
		uint64_t total = 0;
		uint64_t batchNotes = 0;
		int active = 1;
		unsigned tid = 0;
		std::atomic<bool>* failed = nullptr;
		ChunkDecodeBarrier* bar = nullptr;
	};
	std::mutex mu;
	std::condition_variable cvStart;
	std::condition_variable cvDone;
	Job cur;
	uint64_t gen = 0;
	bool stopping = false;
	int pending = 0;
	std::vector<std::thread> threads;

	~DenseDecodePool() {
		{
			std::lock_guard<std::mutex> lk(mu);
			stopping = true;
			++gen;
		}
		cvStart.notify_all();
		for (std::thread& th : threads)
			if (th.joinable()) th.join();
	}

	int ensureWorkers(int want, int cap) {
		if (want <= 0 || cap <= 0) return 0;
		std::lock_guard<std::mutex> lk(mu);
		while ((int)threads.size() < want && (int)threads.size() < cap) {
			const unsigned tid = (unsigned)threads.size() + 1u;
			try {
				threads.emplace_back([this, tid]() { workerMain(tid); });
			} catch (...) {
				break;
			}
		}
		return (int)threads.size();
	}

	void start(const Job& j) {
		{
			std::lock_guard<std::mutex> lk(mu);
			cur = j;
			pending = j.active > 1 ? j.active - 1 : 0;
			++gen;
		}
		cvStart.notify_all();
	}

	void finish() {
		std::unique_lock<std::mutex> lk(mu);
		cvDone.wait(lk, [&]() { return pending == 0; });
	}

	static void runWorker(const Job& j) {
		for (uint64_t off = 0; off < j.total; off += j.batchNotes) {
			const size_t take = (size_t)std::min<uint64_t>(j.total - off, j.batchNotes);
			const size_t segStart = (size_t)off
				+ (size_t)((uint64_t)take * (uint64_t)j.tid / (uint64_t)j.active);
			const size_t segEnd = (size_t)off
				+ (size_t)((uint64_t)take * (uint64_t)(j.tid + 1u) / (uint64_t)j.active);
			if (!j.failed->load(std::memory_order_relaxed) && segStart < segEnd) {
				FusedShardDecoder::DecodeCursor c = j.dec->initialCursor();
				if (!j.dec->advanceCursorTo(c, segStart) || c.at != segStart
						|| !j.dec->decodeChunkRange(j.chunk + (segStart - (size_t)off),
							segStart, segEnd, c) || c.at != segEnd)
					j.failed->store(true, std::memory_order_relaxed);
			}
			j.bar->wait();
			j.bar->wait();
			if (j.failed->load(std::memory_order_relaxed)) break;
		}
	}

	void workerMain(unsigned tid) {
		uint64_t seen = 0;
		for (;;) {
			Job j;
			{
				std::unique_lock<std::mutex> lk(mu);
				cvStart.wait(lk, [&]() { return stopping || gen != seen; });
				if (stopping) return;
				seen = gen;
				if (cur.dec && (int)tid < cur.active) {
					j = cur;
					j.tid = tid;
				}
			}
			if (!j.dec) continue;
			if (!j.failed->load(std::memory_order_relaxed)) runWorker(j);
			{
				std::lock_guard<std::mutex> lk(mu);
				if (--pending == 0) cvDone.notify_all();
			}
		}
	}
};

// Holds the per-shard fused decoder for the dense part of a hybrid shard.
// A background thread can initialize the next shard's BWT row table while
// the current shard decodes.
struct DensePrefetchSlot {
	ParsedFileShardRecord drec;
	FusedShardDecoder dec;
	DecodeScratch scratch;
	int fs = 0;
	bool usable = false;
};

static inline void prepareDensePrefetchSlot(const ParsedFileShardRecord& r, DensePrefetchSlot& slot) {
	slot.usable = false;
	slot.fs = 0;
	const uint64_t total = r.noteCount;
	if (!r.hybrid || total == 0 || total > (uint64_t)(SIZE_MAX / sizeof(Note))) return;
	const bool mixedFast = r.normalCount > 0 && r.denseCount > 0
		&& r.normalCount == total - r.denseCount
		&& r.normalBody && r.normalSlots > 0
		&& r.normalSlots <= (uint64_t)(SIZE_MAX / sizeof(double))
		&& r.normalSlots <= UINT64_MAX / 8u
		&& r.normalBodyBytes == r.normalSlots * 8u;
	const uint64_t denseTotal = mixedFast ? r.denseCount : total;
	if (!((r.normalCount == 0 && r.denseCount == total) || mixedFast)
			|| !r.denseBody || r.denseBytes == 0) return;
	if (denseTotal == 0 || denseTotal > (uint64_t)(SIZE_MAX / sizeof(Note))) return;
	ParsedFileShardRecord drec;
	if (!parseFileShardRecord(r.denseBody, (size_t)r.denseBytes, drec)) return;
	if (drec.hybrid || drec.noteCount != denseTotal
			|| drec.meta.basePos != r.meta.basePos || drec.meta.endPos != r.meta.endPos
			|| drec.meta.spanUnits != r.meta.spanUnits) return;
	slot.drec = drec;
	const int fs = initFusedFileShard(slot.drec, r.meta.basePos, slot.dec, &slot.scratch, 0, false);
	if (fs <= 0) return;
	slot.fs = fs;
	slot.usable = true;
}

// Merges a hybrid shard chunk by chunk. Each chunk has at most chunkNotes notes
// and its own rolling buffer, so dense and normal parts never need a full-shard
// note array. Dense-only shards decode their fused rows in parallel chunks.
template <class Emit>
static inline bool emitHybridShardChunks(const ParsedFileShardRecord& r, const uint64_t* globalDur,
		size_t globalDurCount, size_t chunkNotes, uint32_t shardIndex, uint64_t fileNoteBase,
		Emit& emit, DenseDecodePool* pool = nullptr, DensePrefetchSlot* pre = nullptr) {
	if (chunkNotes == 0) return false;
	const uint64_t total = r.noteCount;
	if (total == 0 || total > (uint64_t)(SIZE_MAX / sizeof(Note))) return false;
	const bool mixedFast = r.normalCount > 0 && r.denseCount > 0
		&& r.normalCount == total - r.denseCount
		&& r.normalBody && r.normalSlots > 0
		&& r.normalSlots <= (uint64_t)(SIZE_MAX / sizeof(double))
		&& r.normalSlots <= UINT64_MAX / 8u
		&& r.normalBodyBytes == r.normalSlots * 8u;
	if (((r.normalCount == 0 && r.denseCount == total) || mixedFast)
			&& r.denseBody && r.denseBytes > 0) {
		ParsedFileShardRecord drecLocal;
		FusedShardDecoder* decPtr = nullptr;
		DecodeScratch* scratchPtr = nullptr;
		int fs = -1;
		bool canFused = false;
		if (pre && pre->usable) {
			drecLocal = pre->drec;
			decPtr = &pre->dec;
			scratchPtr = &pre->scratch;
			fs = pre->fs;
			canFused = true;
		} else {
			const bool preOk = parseFileShardRecord(r.denseBody, (size_t)r.denseBytes, drecLocal);
			if (!preOk) return false;
			if (!drecLocal.hybrid && drecLocal.noteCount == (mixedFast ? r.denseCount : total)
					&& drecLocal.meta.basePos == r.meta.basePos && drecLocal.meta.endPos == r.meta.endPos
					&& drecLocal.meta.spanUnits == r.meta.spanUnits) {
				static thread_local FusedShardDecoder decCached;
				static thread_local DecodeScratch scratch;
				decPtr = &decCached;
				scratchPtr = &scratch;
				fs = initFusedFileShard(drecLocal, r.meta.basePos, *decPtr, scratchPtr, 0, false);
				canFused = true;
			}
		}
		if (canFused) {
			if (fs < 0) return false;
			if (fs > 0) {
				FusedShardDecoder& dec = *decPtr;
				const bool mixed = mixedFast;
				const uint64_t denseTotal = mixed ? r.denseCount : total;
				if (denseTotal == 0) return false;
				std::vector<double> normalElems;
				NoteSoaReader normalRd;
				if (mixed) {
					try {
						normalElems.resize((size_t)r.normalSlots);
					} catch (...) {
						return false;
					}
					for (size_t k = 0; k < (size_t)r.normalSlots; ++k)
						normalElems[k] = doubleOf(readLE64(r.normalBody + k * 8u));
					normalRd.reset(normalElems.data(), (uint64_t)normalElems.size());
					if (!normalRd.ok) return false;
				}
				uint64_t normalLeft = mixed ? r.normalCount : 0;
				bool haveNP = false;
				Note nPending{};
				uint64_t produced = 0;
				auto fetchNormal = [&](Note& out) -> bool {
					NoteSoaNote q;
					if (!normalRd.next(q)) return false;
					if (!std::isfinite(q.pos) || !std::isfinite(q.dur) || !(q.dur >= 0.0)) return false;
					if (q.type > 0xFFFFFFu || q.lane > 0xFFu) return false;
					out = makeNote(q.pos, q.dur, q.idx, q.type, q.lane);
					return true;
				};
				auto emitMerged = [&](const Note* dnotes, size_t take) -> bool {
					size_t j = 0;
					while (j < take) {
						if (!haveNP && normalLeft > 0) {
							if (!fetchNormal(nPending)) return false;
							haveNP = true;
						}
						if (haveNP && !(nPending.pos > dnotes[j].pos)) {
							if (!emit(&nPending, 1, shardIndex, produced, fileNoteBase + produced))
								return false;
							++produced;
							--normalLeft;
							haveNP = false;
							continue;
						}
						const size_t start = j;
						if (normalLeft == 0) {
							j = take;
						} else {
							++j;
							while (j < take && nPending.pos > dnotes[j].pos) ++j;
						}
						const size_t cnt = j - start;
						if (cnt) {
							if (!emit(dnotes + start, cnt, shardIndex, produced, fileNoteBase + produced))
								return false;
							produced += cnt;
						}
					}
					return true;
				};
				const size_t cap = (size_t)std::min<uint64_t>(denseTotal, (uint64_t)chunkNotes);
				if (cap == 0 || cap > (size_t)(SIZE_MAX / sizeof(Note))) return false;
				try {
					static thread_local std::vector<Note> chunkBuf;
					if (chunkBuf.size() < cap) chunkBuf.resize(cap);
					std::vector<Note>& chunk = chunkBuf;
					auto flushNormals = [&]() -> bool {
						if (!mixed) return true;
						size_t used = 0;
						while (normalLeft > 0) {
							if (!haveNP) {
								if (!fetchNormal(nPending)) return false;
								haveNP = true;
							}
							if (used == chunk.size()) {
								if (!emit(chunk.data(), used, shardIndex, produced, fileNoteBase + produced))
									return false;
								produced += used;
								used = 0;
							}
							chunk[used++] = nPending;
							haveNP = false;
							--normalLeft;
						}
						if (used > 0) {
							if (!emit(chunk.data(), used, shardIndex, produced, fileNoteBase + produced))
								return false;
							produced += used;
						}
						return produced == total;
					};
					int T = decodeThreadsForNotes((size_t)denseTotal);
					if (pre && pre->usable && T > 1) --T;
					if (T <= 1) {
						FusedShardDecoder::DecodeCursor cur = dec.initialCursor();
						uint64_t off = 0;
						while (off < denseTotal) {
							const size_t take = (size_t)std::min<uint64_t>(denseTotal - off, (uint64_t)chunkNotes);
							if (!dec.decodeChunkRange(chunk.data(), (size_t)off,
									(size_t)(off + take), cur)) return false;
							if (mixed) {
								if (!emitMerged(chunk.data(), take)) return false;
							} else if (!emit(chunk.data(), take, shardIndex, off, fileNoteBase + off)) {
								return false;
							}
							off += take;
						}
						if (!flushNormals()) return false;
						return dec.finishCursor(cur);
					}
					std::atomic<bool> failed{ false };
					struct StartBox {
						std::mutex mu;
						std::condition_variable cv;
						bool go = false;
						ChunkDecodeBarrier* bar = nullptr;
						int active = 1;
					} box;
					auto team = [&](int tid) {
						{
							std::unique_lock<std::mutex> lk(box.mu);
							box.cv.wait(lk, [&]() { return box.go; });
						}
						ChunkDecodeBarrier* bar = box.bar;
						const int active = box.active;
						for (uint64_t off = 0; off < denseTotal; off += (uint64_t)chunkNotes) {
							const size_t take = (size_t)std::min<uint64_t>(denseTotal - off, (uint64_t)chunkNotes);
							const size_t segStart = (size_t)off
								+ (size_t)((uint64_t)take * (uint64_t)tid / (uint64_t)active);
							const size_t segEnd = (size_t)off
								+ (size_t)((uint64_t)take * (uint64_t)(tid + 1) / (uint64_t)active);
							if (!failed.load() && segStart < segEnd) {
								FusedShardDecoder::DecodeCursor c = dec.initialCursor();
								if (!dec.advanceCursorTo(c, segStart) || c.at != segStart
										|| !dec.decodeChunkRange(chunk.data() + (segStart - (size_t)off),
											segStart, segEnd, c) || c.at != segEnd)
									failed.store(true);
							}
							bar->wait();
							if (tid == 0 && !failed.load()) {
								try {
									if (mixed) {
										if (!emitMerged(chunk.data(), take)) failed.store(true);
									} else if (!emit(chunk.data(), take, shardIndex, off, fileNoteBase + off)) {
										failed.store(true);
									}
								} catch (...) {
									failed.store(true);
								}
							}
							bar->wait();
							if (failed.load()) break;
						}
					};
					std::vector<std::thread> workers;
					int active = 1;
					bool usePool = false;
					if (pool) {
						const int wc = pool->ensureWorkers(T - 1, decodeThreads() - 1);
						active = 1 + std::min(T - 1, wc);
						usePool = active > 1;
					}
					if (!usePool) {
						for (int t = 1; t < T; ++t) {
							try {
								workers.emplace_back([&, t]() { team(t); });
							} catch (...) {
								break;
							}
						}
						active = 1 + (int)workers.size();
					}
					ChunkDecodeBarrier bar((unsigned)active);
					{
						std::lock_guard<std::mutex> lk(box.mu);
						box.bar = &bar;
						box.active = active;
						box.go = true;
					}
					if (usePool) {
						DenseDecodePool::Job job;
						job.dec = &dec;
						job.chunk = chunk.data();
						job.total = denseTotal;
						job.batchNotes = (uint64_t)chunkNotes;
						job.active = active;
						job.failed = &failed;
						job.bar = &bar;
						pool->start(job);
						team(0);
						pool->finish();
					} else {
						box.cv.notify_all();
						team(0);
						for (std::thread& th : workers) th.join();
					}
					if (failed.load()) return false;
					if (!flushNormals()) return false;
					FusedShardDecoder::DecodeCursor check = dec.initialCursor();
					if (!dec.advanceCursorTo(check, (size_t)denseTotal)) return false;
					const bool postOk = dec.finishCursor(check);
					return postOk;
				} catch (...) {
					return false;
				}
			}
		}
	}
	HybridShardCursor cur;
	if (!cur.init(r, globalDur, globalDurCount,
			std::min<size_t>(chunkNotes, 65536u))) return false;
	const size_t cap = (size_t)std::min<uint64_t>(total, (uint64_t)chunkNotes);
	try {
		std::vector<Note> chunk(cap);
		uint64_t off = 0;
		while (off < total) {
			const size_t take = (size_t)std::min<uint64_t>(total - off, (uint64_t)cap);
			for (size_t k = 0; k < take; ++k)
				if (!cur.next(chunk[k])) return false;
			if (!emit(chunk.data(), take, shardIndex, off, fileNoteBase + off)) return false;
			off += take;
		}
	} catch (...) {
		return false;
	}
	return cur.finish();
}

// Appends notes as one or more STREAM blocks straight into caller-owned flat
// SOA slots. No intermediate SOA block is built.
static inline bool soaInPlaceAppendNotes(const Note* notes, size_t count, bool includeDuration,
		double* outElems, uint64_t outCapacity, uint64_t& used, uint64_t& blocks) {
	if (count == 0) return true;
	if (!notes || !outElems) return false;
	static thread_local std::vector<double> posBuf, durBuf;
	static thread_local std::vector<uint64_t> keyBuf;
	static thread_local std::vector<uint8_t> bytes;
	for (size_t at = 0; at < count;) {
		const size_t take = std::min<size_t>(count - at, (size_t)kNoteSoaStreamMaxNotes);
		try {
			posBuf.resize(take);
			durBuf.resize(take);
			keyBuf.resize(take);
		} catch (...) {
			return false;
		}
		for (size_t i = 0; i < take; ++i) {
			const Note& q = notes[at + i];
			if (!std::isfinite(q.pos) || !std::isfinite(q.dur) || !(q.dur >= 0.0)) return false;
			posBuf[i] = q.pos;
			durBuf[i] = (includeDuration && q.dur > 0.0) ? q.dur : 0.0;
			keyBuf[i] = ((uint64_t)q.idx << 32u)
				| ((uint64_t)typeOf(q) << 8u) | (uint64_t)laneOf(q);
		}
		if (!soaEncodeStreamChunk(posBuf.data(), durBuf.data(), keyBuf.data(),
				(uint32_t)take, includeDuration, bytes)) return false;
		const size_t slots = bytes.size() / 8u;
		if (slots == 0 || slots > 0xFFFFFFFFu) return false;
		if (used >= outCapacity || (uint64_t)slots + 1u > outCapacity - used) return false;
		outElems[used++] = noteSoaDouble(kNoteSoaTagStream | (uint64_t)(uint32_t)slots);
		for (size_t s = 0; s < slots; ++s)
			outElems[used++] = noteSoaDouble(noteSoaReadLE64(bytes.data() + s * 8u));
		++blocks;
		at += take;
	}
	return true;
}

// In-place SOA decode for hybrid charts (legacy records are accepted too).
// The caller owns outElems with outCapacity double slots. Normal notes read
// from the stored SOA slots, dense notes decode through one rolling chunk, and
// merged runs write STREAM blocks straight into outElems. Peak note memory is
// one chunk plus the current shard's dense part; the result is a valid flat SOA
// array that NoteSoaReader reads in order.
static inline bool decodeFileStreamSoaInPlace(const ParsedFile& pf, const uint8_t* data, size_t size,
		double* outElems, uint64_t outCapacity, uint64_t& outElemCount,
		size_t chunkNotes = 262144, bool includeDuration = true,
		uint64_t* outNoteCount = nullptr, uint32_t* outShardCount = nullptr,
		uint64_t* outBlockCount = nullptr) {
	outElemCount = 0;
	if (!pf.ok || pf.dirOwned.size() != pf.hdr.shardCount
		|| pf.offsets.size() != pf.hdr.shardCount) return false;
	if (pf.hdr.fileBytes > (uint64_t)size) return false;
	if (chunkNotes == 0) return false;
	if (!outElems && outCapacity > 0) return false;
	if (pf.hdr.shardCount == 0) {
		if (pf.hdr.noteCount != 0) return false;
		if (outNoteCount) *outNoteCount = 0;
		if (outShardCount) *outShardCount = 0;
		if (outBlockCount) *outBlockCount = 0;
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
	uint64_t used = 0, done = 0, blocks = 0;
	auto emit = [&](const Note* notes, size_t count, uint32_t, uint64_t, uint64_t) -> bool {
		return soaInPlaceAppendNotes(notes, count, includeDuration, outElems, outCapacity, used, blocks);
	};
	for (uint32_t i = 0; i < pf.hdr.shardCount; ++i) {
		const uint64_t n = pf.dirOwned[i].noteCount;
		ParsedFileShardRecord rec;
		if (!fileShardRecordFromDir(pf, data, i, rec)) { outElemCount = 0; return false; }
		if (rec.hybrid) {
			if (!emitHybridShardChunks(rec, gdur, pf.globalDurBits.size(), chunkNotes, i, done, emit)) {
				outElemCount = 0;
				return false;
			}
		} else {
			std::vector<Note> notes;
			if (!decodeFileShardBody(rec, rec.meta.basePos, gdur, pf.globalDurBits.size(), notes)
					|| notes.size() != n) {
				outElemCount = 0;
				return false;
			}
			for (uint64_t off = 0; off < n;) {
				const size_t take = (size_t)std::min<uint64_t>(n - off, (uint64_t)chunkNotes);
				if (!emit(notes.data() + (size_t)off, take, i, off, done + off)) {
					outElemCount = 0;
					return false;
				}
				off += take;
			}
		}
		done += n;
	}
	if (done != total) { outElemCount = 0; return false; }
	outElemCount = used;
	if (outNoteCount) *outNoteCount = done;
	if (outShardCount) *outShardCount = pf.hdr.shardCount;
	if (outBlockCount) *outBlockCount = blocks;
	return true;
}

static inline bool decodeFileStreamSoaInPlace(const uint8_t* data, size_t size,
		double* outElems, uint64_t outCapacity, uint64_t& outElemCount,
		size_t chunkNotes = 262144, bool includeDuration = true,
		uint64_t* outNoteCount = nullptr, uint32_t* outShardCount = nullptr,
		uint64_t* outBlockCount = nullptr) {
	ParsedFile pf;
	if (!parseFile(data, size, pf)) { outElemCount = 0; return false; }
	return decodeFileStreamSoaInPlace(pf, data, size, outElems, outCapacity, outElemCount,
		chunkNotes, includeDuration, outNoteCount, outShardCount, outBlockCount);
}

using FileNoteVisitor = bool (*)(const Note* notes, size_t count, uint32_t shardIndex, void* user);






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
			if (rec.hybrid) {
				if (!decodeHybridShardIntoTarget(rec, gdur, pf.globalDurBits.size(), sink)) return false;
			} else if (!decodeFileShardBodyIntoTarget(rec, e.basePos(), gdur,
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
	const uint64_t* gdur = pf.globalDurBits.empty() ? nullptr : pf.globalDurBits.data();
	uint64_t done = 0;
	for (uint32_t i = 0; i < pf.hdr.shardCount; ++i) {
		const DirEntry& e = pf.dirOwned[i];
		ParsedFileShardRecord rec;
		if (!fileShardRecordFromDir(pf, data, i, rec)) return false;
		if (rec.hybrid) {
			const size_t n = (size_t)e.noteCount;
			bool decodedDense = false;
			if (rec.normalCount == 0 && rec.denseCount == e.noteCount
					&& rec.denseBody && rec.denseBytes > 0) {
				ParsedFileShardRecord drec;
				if (!parseFileShardRecord(rec.denseBody, (size_t)rec.denseBytes, drec)) return false;
				if (!drec.hybrid && drec.noteCount == e.noteCount
						&& drec.meta.basePos == rec.meta.basePos
						&& drec.meta.endPos == rec.meta.endPos
						&& drec.meta.spanUnits == rec.meta.spanUnits) {
					if (!decodeFileShardBodyTo(drec, e.basePos(), gdur,
							pf.globalDurBits.size(), buffer.get(), &scratch)) return false;
					decodedDense = true;
				}
			}
			if (!decodedDense) {
				HybridShardCursor cur;
				if (!cur.init(rec, gdur, pf.globalDurBits.size(), 65536u)) return false;
				for (size_t k = 0; k < n; ++k)
					if (!cur.next(buffer[k])) return false;
				if (!cur.finish()) return false;
			}
			if (!visit(buffer.get(), n, i, user)) return false;
			done += e.noteCount;
			continue;
		}
		FusedShardDecoder fused;
		const int fs = initFusedFileShard(rec, e.basePos(), fused, nullptr, 0, true);
		if (fs < 0) return false;
		if (fs > 0) {
			if (!fused.decodeAll(buffer.get())) return false;
		} else {
			if (!scratch.ensure((size_t)e.noteCount)) return false;
			if (!decodeFileShardBodyTo(rec, e.basePos(), gdur,
					pf.globalDurBits.size(), buffer.get(), &scratch)) return false;
		}
		if (!visit(buffer.get(), e.noteCount, i, user)) return false;
		done += e.noteCount;
	}
	if (done != total) return false;
	if (outNoteCount) *outNoteCount = done;
	if (outShardCount) *outShardCount = pf.hdr.shardCount;
	return true;
}

using FileChunkVisitor = bool (*)(const Note* notes, size_t count, uint32_t shardIndex,
		uint64_t shardNoteOffset, uint64_t fileNoteOffset, void* user);
using FileSoaChunkVisitor = bool (*)(const double* elems, uint64_t elemCount,
		uint64_t startNote, uint64_t noteCount, void* user);

template <class EmitChunk>
static inline bool decodeFileStreamChunkedImpl(const ParsedFile& pf, const uint8_t* data, size_t size,
		size_t chunkNotes, uint64_t* outNoteCount, uint32_t* outShardCount, EmitChunk& emit) {
	if (!pf.ok || pf.dirOwned.size() != pf.hdr.shardCount
			|| pf.offsets.size() != pf.hdr.shardCount) return false;
	if (pf.hdr.fileBytes > (uint64_t)size) return false;
	if (chunkNotes == 0) return false;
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
	const uint64_t cap64 = std::min<uint64_t>(maxNotes, (uint64_t)chunkNotes);
	if (cap64 == 0 || cap64 > (uint64_t)(SIZE_MAX / sizeof(Note))) return false;
	std::unique_ptr<Note[]> buffer;
	auto ensureBuffer = [&]() -> bool {
		if (buffer) return true;
		try {
			buffer.reset(new Note[(size_t)cap64]);
		} catch (...) {
			return false;
		}
		return true;
	};
	DecodeScratch scratch;
	DenseDecodePool decodePool;
	const uint64_t* gdur = pf.globalDurBits.empty() ? nullptr : pf.globalDurBits.data();
	static constexpr size_t kPrefetchSlots = 2;
	DensePrefetchSlot prefetchSlots[kPrefetchSlots];
	std::mutex prefetchMu;
	std::condition_variable prefetchCvWorker;
	std::condition_variable prefetchCvMain;
	uint32_t prefetchPrepared = 0;
	uint32_t prefetchDone = 0;
	bool prefetchStop = false;
	bool usePrefetch = decodeThreads() > 1;
	auto prepareSlotFromDir = [&](uint32_t idx, DensePrefetchSlot& slot) {
		slot.usable = false;
		if (idx >= pf.hdr.shardCount) return;
		if (pf.dirOwned[idx].recordVersion != kFileVersion) return;
		ParsedFileShardRecord rec;
		if (!fileShardRecordFromDir(pf, data, idx, rec)) return;
		if (!rec.hybrid) return;
		prepareDensePrefetchSlot(rec, slot);
	};
	std::thread prefetchWorker;
	if (usePrefetch) {
		try {
			prefetchWorker = std::thread([&]() {
				for (;;) {
					uint32_t idx = 0;
					{
						std::unique_lock<std::mutex> lk(prefetchMu);
						prefetchCvWorker.wait(lk, [&]() {
							return prefetchStop || (prefetchPrepared < pf.hdr.shardCount
								&& prefetchPrepared < prefetchDone + (uint32_t)kPrefetchSlots);
						});
						if (prefetchStop) break;
						idx = prefetchPrepared;
						prefetchSlots[idx % kPrefetchSlots].usable = false;
					}
					try {
						prepareSlotFromDir(idx, prefetchSlots[idx % kPrefetchSlots]);
					} catch (...) {
						prefetchSlots[idx % kPrefetchSlots].usable = false;
					}
					{
						std::lock_guard<std::mutex> lk(prefetchMu);
						++prefetchPrepared;
					}
					prefetchCvMain.notify_all();
				}
			});
		} catch (...) {
			prefetchWorker = std::thread();
			usePrefetch = false;
		}
	}
	struct PrefetchWorkerJoin {
		std::thread& t;
		std::mutex& mu;
		std::condition_variable& cv;
		bool& stop;
		~PrefetchWorkerJoin() {
			{
				std::lock_guard<std::mutex> lk(mu);
				stop = true;
			}
			cv.notify_all();
			if (t.joinable()) t.join();
		}
	} prefetchJoin{ prefetchWorker, prefetchMu, prefetchCvWorker, prefetchStop };
	auto releasePrefetchSlot = [&]() {
		if (!usePrefetch) return;
		{
			std::lock_guard<std::mutex> lk(prefetchMu);
			++prefetchDone;
		}
		prefetchCvWorker.notify_all();
	};
	uint64_t done = 0;
	for (uint32_t i = 0; i < pf.hdr.shardCount; ++i) {
		const DirEntry& e = pf.dirOwned[i];
		const uint64_t n = e.noteCount;
		ParsedFileShardRecord rec;
		if (!fileShardRecordFromDir(pf, data, i, rec)) return false;
		DensePrefetchSlot* pre = nullptr;
		if (usePrefetch) {
			{
				std::unique_lock<std::mutex> lk(prefetchMu);
				prefetchCvMain.wait(lk, [&]() { return prefetchPrepared > i; });
			}
			pre = &prefetchSlots[i % kPrefetchSlots];
		}
		if (rec.hybrid) {
			if (e.recordVersion != kFileVersion) return false;
			if (!emitHybridShardChunks(rec, gdur, pf.globalDurBits.size(), chunkNotes, i, done, emit, &decodePool, pre)) return false;
			done += n;
			releasePrefetchSlot();
			continue;
		}
		FusedShardDecoder fused;
		const int fs = initFusedFileShard(rec, e.basePos(), fused, nullptr, 0, true);
		if (fs < 0) return false;
		if (fs > 0) {
			if (!ensureBuffer()) return false;
			FusedShardDecoder::DecodeCursor cur = fused.initialCursor();
			uint64_t off = 0;
			while (off < n) {
				const size_t take = (size_t)std::min<uint64_t>(n - off, (uint64_t)chunkNotes);
				if (!fused.decodeChunkRange(buffer.get(), (size_t)off, (size_t)(off + take), cur)) return false;
				if (!emit(buffer.get(), take, i, off, done + off)) return false;
				off += take;
			}
			if (!fused.finishCursor(cur)) return false;
		} else {
			if (!scratch.ensure((size_t)n)) return false;
			if (n <= cap64) {
				if (!ensureBuffer()) return false;
				if (!decodeFileShardBodyTo(rec, e.basePos(), gdur,
						pf.globalDurBits.size(), buffer.get(), &scratch)) return false;
				for (uint64_t off = 0; off < n;) {
					const size_t take = (size_t)std::min<uint64_t>(n - off, (uint64_t)chunkNotes);
					if (!emit(buffer.get() + (size_t)off, take, i, off, done + off)) return false;
					off += take;
				}
			} else {
				buffer.reset();
				std::unique_ptr<Note[]> full;
				try {
					full.reset(new Note[(size_t)n]);
				} catch (...) {
					return false;
				}
				if (!decodeFileShardBodyTo(rec, e.basePos(), gdur,
						pf.globalDurBits.size(), full.get(), &scratch)) return false;
				for (uint64_t off = 0; off < n;) {
					const size_t take = (size_t)std::min<uint64_t>(n - off, (uint64_t)chunkNotes);
					if (!emit(full.get() + (size_t)off, take, i, off, done + off)) return false;
					off += take;
				}
			}
		}
		done += n;
		releasePrefetchSlot();
	}
	if (done != total) return false;
	if (outNoteCount) *outNoteCount = done;
	if (outShardCount) *outShardCount = pf.hdr.shardCount;
	return true;
}

static inline bool decodeFileStreamChunked(const ParsedFile& pf, const uint8_t* data, size_t size,
		FileChunkVisitor visit, void* user, size_t chunkNotes = 262144,
		uint64_t* outNoteCount = nullptr, uint32_t* outShardCount = nullptr) {
	if (!visit) return false;
	auto emit = [&](const Note* notes, size_t count, uint32_t shardIndex,
			uint64_t shardNoteOffset, uint64_t fileNoteOffset) -> bool {
		return visit(notes, count, shardIndex, shardNoteOffset, fileNoteOffset, user);
	};
	try {
		return decodeFileStreamChunkedImpl(pf, data, size, chunkNotes, outNoteCount, outShardCount, emit);
	} catch (...) {
		return false;
	}
}

static inline bool decodeFileStreamChunked(const uint8_t* data, size_t size,
		FileChunkVisitor visit, void* user, size_t chunkNotes = 262144,
		uint64_t* outNoteCount = nullptr, uint32_t* outShardCount = nullptr) {
	if (!visit) return false;
	ParsedFile pf;
	if (!parseFile(data, size, pf)) return false;
	return decodeFileStreamChunked(pf, data, size, visit, user, chunkNotes, outNoteCount, outShardCount);
}

static inline bool decodeFileStreamSoaChunked(const ParsedFile& pf, const uint8_t* data, size_t size,
		FileSoaChunkVisitor visit, void* user, size_t chunkNotes = 262144,
		bool includeDuration = true, uint64_t* outNoteCount = nullptr,
		uint32_t* outShardCount = nullptr) {
	if (!visit) return false;
	SoaBlock soa;
	auto emit = [&](const Note* notes, size_t count, uint32_t shardIndex,
			uint64_t shardNoteOffset, uint64_t fileNoteOffset) -> bool {
		(void)shardIndex;
		(void)shardNoteOffset;
		if (!soa.buildFromNotes(notes, count, fileNoteOffset, includeDuration)) return false;
		return visit(soa.flatDoubles(), soa.elemCount(), fileNoteOffset, (uint64_t)count, user);
	};
	try {
		return decodeFileStreamChunkedImpl(pf, data, size, chunkNotes, outNoteCount, outShardCount, emit);
	} catch (...) {
		return false;
	}
}

static inline bool decodeFileStreamSoaChunked(const uint8_t* data, size_t size,
		FileSoaChunkVisitor visit, void* user, size_t chunkNotes = 262144,
		bool includeDuration = true, uint64_t* outNoteCount = nullptr,
		uint32_t* outShardCount = nullptr) {
	if (!visit) return false;
	ParsedFile pf;
	if (!parseFile(data, size, pf)) return false;
	return decodeFileStreamSoaChunked(pf, data, size, visit, user, chunkNotes, includeDuration,
			outNoteCount, outShardCount);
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
		if (rec.hybrid) {
			FlatNoteTarget target{ out.data() + at };
			if (!decodeHybridShardIntoTarget(rec, gdur, pf.globalDurBits.size(), target)) return fail();
		} else if (!decodeFileShardBodyTo(rec, e.basePos(), gdur,
				pf.globalDurBits.size(), out.data() + at, &scratch)) return fail();
		at += n;
	}
	if (at != totalNotes) return fail();
	return true;
}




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

}



class BitArray {
	std::vector<uint8_t> data;
	size_t count = 0;
	size_t ones = 0;
public:
	void init(size_t n) {
		count = n;
		ones = 0;
		data.assign((n + 7) / 8, 0);
	}
	bool get(size_t i) const {
		if (i >= count) return false;
		return (data[i >> 3] >> (i & 7)) & 1;
	}
	void set(size_t i, bool val) {
		if (i >= count) return;
		const uint8_t mask = (uint8_t)(1u << (i & 7));
		const bool was = (data[i >> 3] & mask) != 0;
		if (was == val) return;
		if (val) { data[i >> 3] |= mask; ++ones; }
		else { data[i >> 3] &= (uint8_t)~mask; --ones; }
	}
	void insert(size_t i, bool val) {
		if (i > count) i = count;
		const size_t newCount = count + 1;
		const size_t newBytes = (newCount + 7) / 8;
		if (data.size() < newBytes) data.push_back(0);
		if (ones == 0) {
			count = newCount;
			if (val) { data[i >> 3] |= (uint8_t)(1u << (i & 7)); ++ones; }
			return;
		}
		const size_t startByte = i >> 3;
		const size_t endByte = (count >> 3) + 1;
		for (size_t b = endByte; b-- > startByte + 1;) {
			data[b] = (uint8_t)((data[b] << 1) | ((data[b - 1] >> 7) & 1u));
		}
		const uint8_t shift = (uint8_t)(i & 7);
		const uint8_t lo = data[startByte] & (uint8_t)((1u << shift) - 1);
		const uint8_t hi = (uint8_t)(data[startByte] >> shift);
		data[startByte] = (uint8_t)(lo
			| ((uint8_t)(val ? 1u : 0u) << shift)
			| (uint8_t)(hi << 1));
		if (val) ++ones;
		count = newCount;
	}




	void insertRun(size_t i, size_t n) {
		if (n == 0) return;
		if (i > count) i = count;
		const size_t newCount = count + n;
		const size_t newBytes = (newCount + 7) / 8;
		if (data.size() < newBytes) data.resize(newBytes, 0);
		if (ones != 0) {
			for (size_t b = count; b-- > i;) {
				const bool was = (data[b >> 3] >> (b & 7)) & 1;
				const size_t d = b + n;
				const uint8_t mask = (uint8_t)(1u << (d & 7));
				if (was) data[d >> 3] |= mask;
				else data[d >> 3] &= (uint8_t)~mask;
			}


			for (size_t b = i; b < i + n; ++b)
				data[b >> 3] &= (uint8_t)~(1u << (b & 7));
		}
		count = newCount;
	}
	void erase(size_t i) {
		if (i >= count) return;
		if (ones == 0) {
			--count;
			if (count % 8 == 0 && !data.empty()) data.pop_back();
			return;
		}
		const bool removed = get(i);
		const size_t startByte = i >> 3;
		const size_t endByte = (count + 7) >> 3;
		const uint8_t shift = (uint8_t)(i & 7);
		const uint8_t nextBit0 = (startByte + 1 < endByte)
			? (uint8_t)(data[startByte + 1] << 7) : 0;
		for (size_t b = startByte + 1; b < endByte; ++b) {
			const uint8_t carry = (b + 1 < endByte) ? (uint8_t)(data[b + 1] << 7) : 0;
			data[b] = (uint8_t)((data[b] >> 1) | carry);
		}
		const uint8_t lo = data[startByte] & (uint8_t)((1u << shift) - 1);
		const uint8_t hi = (uint8_t)(data[startByte] >> (shift + 1));
		data[startByte] = (uint8_t)(lo | (uint8_t)(hi << shift) | nextBit0);
		--count;
		if (removed) --ones;
		if (count % 8 != 0) {
			set(count, false);
		}
		else if (!data.empty()) {
			data.pop_back();
		}
	}

	void zero() {
		std::fill(data.begin(), data.end(), 0);
		ones = 0;
	}
	size_t size() const { return count; }
	bool anySet() const { return ones != 0; }
};













using ChartNote = fvc6::Note;
static_assert(sizeof(ChartNote) == 24, "ChartNote is three 64-bit lanes (pos|dur|kind)");
static_assert(sizeof(ChartNote) % 8 == 0, "ChartNote stays 8-byte aligned for SIMD loads");

static inline uint64_t chart_kindOf(const ChartNote& n) {
	return ((uint64_t)n.idx << 32) | (uint64_t)n.kindLo;
}
static inline uint32_t chart_typeOf(const ChartNote& n) { return fvc6::typeOf(n); }
static inline uint32_t chart_laneOf(const ChartNote& n) { return fvc6::laneOf(n); }
static inline ChartNote packNote(double position, double duration, uint32_t index,
	uint32_t type, uint32_t lane) {
	return fvc6::makeNote(position, duration, index, type, lane);
}


static inline uint32_t chart_effective_lane(uint32_t lane, int32_t strumlineCount) {
	if (strumlineCount <= 0) return lane;
	if (strumlineCount <= 1) return 0;
	if ((int32_t)lane >= strumlineCount) lane = (uint32_t)(strumlineCount - 1);
	return lane;
}









static int    CHART_E = 49;
static int64_t CHART_GRID_R = 0;
static uint64_t CHART_GRID_G = 1;





static inline int64_t chart_scaledKey(double p) {
	const double scaled = p * std::ldexp(1.0, CHART_E);
	if (!(scaled > 0.0)) return 0;
	if (scaled >= 9223372036854775807.0) return INT64_MAX;
	return (int64_t)std::llround(scaled);
}
static inline uint64_t chart_keyOfPos(double pos) {
	const double p = pos > 0.0 ? pos : 0.0;
	int64_t k = chart_scaledKey(p) - CHART_GRID_R;
	if (k < 0) k = 0;
	return (uint64_t)(k / (int64_t)CHART_GRID_G);
}
static inline uint64_t chart_keyOf(const ChartNote& n) {
	return chart_keyOfPos(n.pos);
}

static inline void chart_router_reset() {
	CHART_E = 49;
	CHART_GRID_R = 0;
	CHART_GRID_G = 1;
}
static inline uint64_t chart_shardSpan() {


	const double scaled = fvc6::kShardSeconds * std::ldexp(1.0, CHART_E);
	uint64_t s = scaled >= 9223372036854775807.0
		? (uint64_t)INT64_MAX
		: (uint64_t)std::llround(scaled);
	s /= CHART_GRID_G;
	return s ? s : 1;
}



static void radix_sort_notes_inplace(ChartNote* notes, size_t n) {
	if (n <= 1) return;
	uint64_t maxVal = 0, prev = 0;
	bool sorted = true;
	for (size_t i = 0; i < n; ++i) {
		const uint64_t pos = chart_keyOf(notes[i]);
		if (pos < prev) sorted = false;
		prev = pos;
		if (pos > maxVal) maxVal = pos;
	}
	if (sorted || maxVal == 0) return;
	std::vector<ChartNote> buffer(n);
	ChartNote* src = notes;
	ChartNote* dst = buffer.data();
	int passes = 0;
	while (maxVal > 0) { passes++; maxVal >>= 8; }
	if (passes > 8) passes = 8;

	for (int shift = 0; shift < passes * 8; shift += 8) {
		uint32_t counts[256] = { 0 };
		for (size_t i = 0; i < n; ++i) counts[(chart_keyOf(src[i]) >> shift) & 0xFF]++;
		for (int j = 1; j < 256; ++j) counts[j] += counts[j - 1];
		for (int64_t j = (int64_t)n - 1; j >= 0; --j) {
			const uint8_t idx = (uint8_t)((chart_keyOf(src[j]) >> shift) & 0xFF);
			dst[--counts[idx]] = src[j];
		}
		std::swap(src, dst);
	}
	if (src != notes) std::memcpy(notes, src, n * sizeof(ChartNote));
}















#pragma pack(push, 1)
struct Fvc5Header {
	char     magic[4];
	uint16_t ver;

	uint16_t pad;



	uint32_t noteCount;
	uint32_t segCount;
	int32_t  scaleExp;
	uint32_t dictBytes;
	uint32_t stateBytes;
	uint32_t dirBytes;
};
#pragma pack(pop)
static_assert(sizeof(Fvc5Header) == 32, "Fvc5Header must be exactly 32 bytes!");




#pragma pack(push, 1)
struct Fvc5Header5 {
	char     magic[4];
	uint16_t ver;
	uint16_t pad;
	uint64_t noteCount;
	uint32_t segCount;
	int32_t  scaleExp;
	uint32_t dictBytes;
	uint32_t stateBytes;
	uint32_t dirBytes;
};
#pragma pack(pop)
static_assert(sizeof(Fvc5Header5) == 36, "Fvc5Header5 must be exactly 36 bytes!");


static inline void fvc5_putu(std::vector<uint8_t>& o, uint64_t v) {
    while (v >= 0x80) { o.push_back((uint8_t)(v | 0x80)); v >>= 7; }
    o.push_back((uint8_t)v);
}
static inline const uint8_t* fvc5_getu(const uint8_t* p, const uint8_t* end, uint64_t& v) {
    v = 0; int shift = 0;
    while (p < end) {
        const uint64_t b = (uint64_t)(*p++);
        v |= (b & 0x7F) << shift;
        if ((b & 0x80) == 0) return p;
        shift += 7;
        if (shift > 63) return nullptr;
    }
    return nullptr;
}
static inline void fvc5_puti(std::vector<uint8_t>& o, int64_t v) {
    fvc5_putu(o, (uint64_t)((v << 1) ^ (v >> 63)));
}
static inline const uint8_t* fvc5_geti(const uint8_t* p, const uint8_t* end, int64_t& v) {
    uint64_t u;
    p = fvc5_getu(p, end, u);
    if (!p) return nullptr;
    v = (int64_t)((u >> 1) ^ (~(u & 1) + 1));
    return p;
}






static inline int fvc5_scale_exp(const std::vector<ChartNote>& notes, double maxAbsPos) {
    int need = 0;
    for (const ChartNote& n : notes) {
        const double d = n.pos;
        if (d == 0.0) continue;
        int e;
        std::frexp(d, &e);
        const int exactNeed = 52 - e;
        if (exactNeed > need) need = exactNeed;
    }
    double m = maxAbsPos > 0 ? maxAbsPos : 1.0;
    int cap = 0;
    std::frexp(m, &cap);
    const int safe = 62 - cap;
    if (need > safe) need = safe;
    if (need < 0) need = 0;
    return need;
}
static inline int64_t fvc5_pos_to_k(double pos, int E) {
    return (int64_t)std::llround(pos * std::ldexp(1.0, E));
}
static inline double fvc5_k_to_pos(int64_t k, int E) {
    return (double)k * std::ldexp(1.0, -E);
}


static inline int64_t fvc5_kof(double pos, double scale) {
    return (int64_t)std::llround(pos * scale);
}
static inline double fvc5_posOf(int64_t k, double invScale) {
    return (double)k * invScale;
}

static thread_local std::vector<uint32_t> fvc5_kidScratch;
static inline bool fvc5_scale_exact(const std::vector<ChartNote>& notes, int E) {
    for (const ChartNote& n : notes)
        if (fvc5_k_to_pos(fvc5_pos_to_k(n.pos, E), E) != n.pos) return false;
    return true;
}
static inline int fvc5_pick_scale(const std::vector<ChartNote>& notes, double maxAbsPos) {
    int E = fvc5_scale_exp(notes, maxAbsPos);
    int cap = E;
    {
        double m = maxAbsPos > 0 ? maxAbsPos : 1.0;
        int c = 0;
        std::frexp(m, &c);
        cap = 62 - c;
        if (cap < E) cap = E;
    }
    for (; E <= cap; ++E)
        if (fvc5_scale_exact(notes, E)) return E;
    return E;
}

static inline int chart_threads() {
    if (const char* e = std::getenv("FVC5_THREADS")) {
        const int v = std::atoi(e);
        if (v > 0 && v <= 64) return v;
    }
#if defined(__ANDROID__) || defined(__EMSCRIPTEN__)
    return 2;
#elif defined(__APPLE__)
#include <TargetConditionals.h>
#if TARGET_OS_IPHONE
    return 2;
#else
    return 4;
#endif
#else
    return 4;
#endif
}



template<class F>
static void fvc5_parallel_for(size_t n, int T, F&& f) {
    if (n == 0) return;
    if (T <= 1 || n == 1) { for (size_t i = 0; i < n; ++i) f(i); return; }
    std::atomic<size_t> next{ 0 };
    auto worker = [&]() {
        for (;;) {
            const size_t i = next.fetch_add(1);
            if (i >= n) break;
            f(i);
        }
    };
    const int spawn = (int)std::min<size_t>((size_t)T - 1, n - 1);
    std::vector<std::thread> ts;
    ts.reserve((size_t)spawn);
    for (int t = 0; t < spawn; ++t) {
        try { ts.emplace_back(worker); } catch (...) { break; }
    }
    worker();
    for (auto& th : ts) th.join();
}


static const uint32_t FVC5_DUR_ESC = 0xFFFFFFFFu;
static const size_t FVC5_DICT_MAX = 65535;

static inline uint64_t fvc5_dbits(double d) { uint64_t b; std::memcpy(&b, &d, 8); return b; }
static inline double fvc5_dbits(uint64_t b) { double d; std::memcpy(&d, &b, 8); return d; }

#include <cstdio>
#include <cstdlib>
#include <unordered_map>














#ifdef FVC5_BITLOG
#include <vector>
static std::vector<int> fvc5_bitLogEnc, fvc5_bitLogDec;
#endif
struct Fvc5Ac {

	std::vector<uint8_t>* out = nullptr;
	const uint8_t* in = nullptr; const uint8_t* inEnd = nullptr;
	uint64_t low = 0;
	uint32_t range = 0xFFFFFFFFu;
	uint8_t cache = 0;
	uint64_t cacheSize = 1;
	uint32_t code = 0;
	bool decBad = false;
	bool encodeMode = false;

	void encInit(std::vector<uint8_t>& o) { out = &o; low = 0; range = 0xFFFFFFFFu; cache = 0; cacheSize = 1; encodeMode = true; }
	void decInit(const uint8_t* p, const uint8_t* end) {
		in = p; inEnd = end; low = 0; range = 0xFFFFFFFFu; code = 0; decBad = false; encodeMode = false;
		for (int i = 0; i < 5 && p < end; ++i) code = (code << 8) | (*p++);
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
	uint8_t nextByte() { if (in >= inEnd) { decBad = true; return 0; } return (*in++); }
	void bit(uint16_t& p, uint32_t b) {
#ifdef FVC5_BITLOG
		if (encodeMode) fvc5_bitLogEnc.push_back(b ? 1 : 0);
#endif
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
#ifdef FVC5_BITLOG
		fvc5_bitLogDec.push_back((int)b);
#endif
		return b;
	}
	bool bad() const { return decBad; }
};


static const int FVC5_VG = 10;
static void fvc5_acPutU(Fvc5Ac& rc, uint16_t* probs, uint64_t v) {
	int gi = 0;
	for (;;) {
		const uint32_t g = (uint32_t)(v & 0x7F);
		v >>= 7;
		const uint32_t cont = v != 0 ? 1u : 0u;
		for (int b = 0; b < 7; ++b) rc.bit(probs[gi * 8 + b], (g >> b) & 1u);
		rc.bit(probs[gi * 8 + 7], cont);
		if (!cont) break;
		if (++gi >= FVC5_VG) break;
	}
}
static uint64_t fvc5_acGetU(Fvc5Ac& rc, uint16_t* probs) {
	uint64_t v = 0; int shift = 0;
	for (int gi = 0; gi < FVC5_VG; ++gi) {
		uint32_t g = 0;
		for (int b = 0; b < 7; ++b) g |= rc.decBit(probs[gi * 8 + b]) << b;
		v |= (uint64_t)g << shift;
		if (!rc.decBit(probs[gi * 8 + 7])) break;
		shift += 7;
	}
	return v;
}




static inline void fvc5_putPlane64(Fvc5Ac& rc, uint16_t* planeZero, uint16_t (*planeTree)[256], uint64_t v) {
	for (int j = 0; j < 8; ++j) {
		const uint32_t b = (uint32_t)((v >> (8 * j)) & 0xFF);
		if (b == 0) rc.bit(planeZero[j], 0);
		else {
			rc.bit(planeZero[j], 1);
			uint32_t m = 1;
			for (int bit = 7; bit >= 0; --bit) {
				const uint32_t bv = (b >> bit) & 1;
				rc.bit(planeTree[j][m], bv);
				m = (m << 1) | bv;
			}
		}
	}
}
static inline uint64_t fvc5_getPlane64(Fvc5Ac& rc, uint16_t* planeZero, uint16_t (*planeTree)[256]) {
	uint64_t v = 0;
	for (int j = 0; j < 8; ++j) {
		if (!rc.decBit(planeZero[j])) continue;
		uint32_t m = 1;
		for (int bit = 0; bit < 8; ++bit) m = (m << 1) | rc.decBit(planeTree[j][m]);
		v |= (uint64_t)(m - 256u) << (8 * j);
	}
	return v;
}


struct Fvc5Models {
	static const int GCTX = 12;
	uint16_t gapSame[GCTX], gapIs1[GCTX], gapIs0[GCTX];

	uint16_t planeZero[8];
	uint16_t planeTree[8][256];
	uint16_t cntSame[4], cntIs1[4], cntIs2[4], cntIs3[4];
	uint16_t cntVar[FVC5_VG * 8];
	std::vector<uint16_t> kind;
	uint64_t kindCount = 1;
	int kindBits = 1;
	bool kindCtx = false;
	uint16_t flag[8];

	uint32_t dictCount = 0;
	int dictBits = 0;
	bool dictTree = false;
	uint16_t durSame;
	uint16_t durInDict;
	std::vector<uint16_t> durTree;
	uint16_t durVar[FVC5_VG * 8];
	uint16_t durPlaneZero[8];
	uint16_t durPlaneTree[8][256];
	uint16_t tableVar[FVC5_VG * 8];
	uint16_t matchBit[8];


	uint16_t corrIs0[8];
	uint16_t corrSign[8];
	uint16_t corrMag[8][8];
	uint16_t corrVar[FVC5_VG * 8];

	void init(uint64_t kindCount_, uint32_t dictCount_) {
		for (int i = 0; i < GCTX; ++i)
			gapSame[i] = gapIs0[i] = gapIs1[i] = 1024;
		for (auto& x : planeZero) x = 1024;
		for (auto& t : planeTree) for (auto& x : t) x = 1024;
		for (int i = 0; i < 4; ++i)
			cntSame[i] = cntIs1[i] = cntIs2[i] = cntIs3[i] = 1024;
		for (auto& x : cntVar) x = 1024;
		kindCount = kindCount_ ? kindCount_ : 1;
		kindBits = 1;
		while ((1ULL << kindBits) < kindCount) ++kindBits;
		kindCtx = kindCount > 1 && kindCount <= 64;
		const size_t trees = kindCtx ? (size_t)kindCount : 1;
		kind.assign(trees * ((size_t)1 << kindBits), 1024);
		for (auto& x : flag) x = 1024;

		dictCount = dictCount_;
		dictTree = dictCount > 1 && dictCount <= 256;
		dictBits = 0;
		while ((1u << dictBits) < (dictCount ? dictCount : 1)) ++dictBits;
		durTree.assign(dictTree ? ((size_t)1 << (dictBits + 1)) : 0, 1024);
		durSame = 1024;
		durInDict = 1024;
		for (auto& x : durVar) x = 1024;
		for (auto& x : durPlaneZero) x = 1024;
		for (auto& t : durPlaneTree) for (auto& x : t) x = 1024;
		for (auto& x : tableVar) x = 1024;
		for (auto& x : matchBit) x = 1024;
		for (int i = 0; i < 8; ++i) corrIs0[i] = corrSign[i] = 1024;
		for (auto& t : corrMag) for (auto& x : t) x = 1024;
		for (auto& x : corrVar) x = 1024;
	}

#pragma pack(push, 1)
	struct Snap {
		uint32_t stateVer;
		uint32_t kindCount;
		uint16_t kindCtx, kindBits;
		uint32_t kindSlots;
		uint32_t dictCount;
		uint32_t dictTree;
		uint32_t durSlots;
		uint32_t pad;

	};
#pragma pack(pop)
	size_t stateBytes() const {
		return sizeof(Snap) + (kind.size() + durTree.size()) * 2
			+ (GCTX * 3 + 8 + 8 * 256
			+ 8 * 4 + 4 * 4 + FVC5_VG * 8
			+ 8 + 8 + 8
			+ FVC5_VG * 8
			+ 8 + 8 * 256
			+ FVC5_VG * 8
			+ 8 + 8 * 8 + FVC5_VG * 8
			+ 8 + 1) * 2;
	}
	void store(std::vector<uint8_t>& o) const {
		Snap s{};
		s.stateVer = 3;
		s.kindCount = (uint32_t)kindCount;
		s.kindCtx = kindCtx ? 1 : 0;
		s.kindBits = (uint16_t)kindBits;
		s.kindSlots = (uint32_t)kind.size();
		s.dictCount = dictCount;
		s.dictTree = dictTree ? 1 : 0;
		s.durSlots = (uint32_t)durTree.size();
		s.pad = 0;
		o.insert(o.end(), (const uint8_t*)&s, (const uint8_t*)&s + sizeof(s));
		auto putArr = [&](const uint16_t* a, size_t n) {
			for (size_t i = 0; i < n; ++i) {
				o.push_back((uint8_t)(a[i] & 0xFF));
				o.push_back((uint8_t)(a[i] >> 8));
			}
		};
		putArr(kind.data(), kind.size());
		putArr(durTree.data(), durTree.size());
		putArr(gapSame, GCTX); putArr(gapIs0, GCTX); putArr(gapIs1, GCTX);
		for (int j = 0; j < 8; ++j) putArr(planeZero + j, 1);
		for (int j = 0; j < 8; ++j) putArr(planeTree[j], 256);
		putArr(cntSame, 4); putArr(cntIs1, 4); putArr(cntIs2, 4); putArr(cntIs3, 4);
		putArr(cntVar, FVC5_VG * 8);
		putArr(flag, 8);
		putArr(&durSame, 1); putArr(&durInDict, 1);
		putArr(durVar, FVC5_VG * 8);
		for (int j = 0; j < 8; ++j) putArr(durPlaneZero + j, 1);
		for (int j = 0; j < 8; ++j) putArr(durPlaneTree[j], 256);
		putArr(tableVar, FVC5_VG * 8);
		putArr(matchBit, 8);
		putArr(corrIs0, 8); putArr(corrSign, 8);
		for (int j = 0; j < 8; ++j) putArr(corrMag[j], 8);
		putArr(corrVar, FVC5_VG * 8);
	}
	bool restore(const uint8_t*& p, const uint8_t* end, uint64_t kindCountHint, uint32_t dictCountHint) {
		if ((size_t)(end - p) < sizeof(Snap)) return false;
		Snap s;
		std::memcpy(&s, p, sizeof(s)); p += sizeof(Snap);
		if (s.stateVer != 3) return false;
		init(s.kindCount ? s.kindCount : 1, s.dictCount);
		if (kindCountHint && s.kindCount != kindCountHint) return false;
		if (dictCountHint && s.dictCount != dictCountHint) return false;
		auto getArr = [&](uint16_t* a, size_t n) -> bool {
			if ((size_t)(end - p) < n * 2) return false;
			for (size_t i = 0; i < n; ++i) {
				a[i] = (uint16_t)(p[0] | (p[1] << 8)); p += 2;
			}
			return true;
		};
		if (s.kindSlots != kind.size()) return false;
		if (s.durSlots != durTree.size()) return false;
		if (!getArr(kind.data(), kind.size())) return false;
		if (!getArr(durTree.data(), durTree.size())) return false;
		if (!getArr(gapSame, GCTX) || !getArr(gapIs0, GCTX) || !getArr(gapIs1, GCTX)
			|| !getArr(planeZero, 8)
			|| !( [&]{ for (int j = 0; j < 8; ++j) if (!getArr(planeTree[j], 256)) return false; return true; }() )
			|| !getArr(cntSame, 4) || !getArr(cntIs1, 4) || !getArr(cntIs2, 4) || !getArr(cntIs3, 4)
			|| !getArr(cntVar, FVC5_VG * 8)
			|| !getArr(flag, 8)
			|| !getArr(&durSame, 1) || !getArr(&durInDict, 1)
			|| !getArr(durVar, FVC5_VG * 8)
			|| !getArr(durPlaneZero, 8)
			|| !( [&]{ for (int j = 0; j < 8; ++j) if (!getArr(durPlaneTree[j], 256)) return false; return true; }() )
			|| !getArr(tableVar, FVC5_VG * 8)
			|| !getArr(matchBit, 8)
			|| !getArr(corrIs0, 8) || !getArr(corrSign, 8)
			|| !( [&]{ for (int j = 0; j < 8; ++j) if (!getArr(corrMag[j], 8)) return false; return true; }() )
			|| !getArr(corrVar, FVC5_VG * 8)) return false;
		return true;
	}
};






struct Fvc5RowCoder {
	Fvc5Ac rc;
	Fvc5Models M;

	std::vector<uint64_t> kinds;
	std::vector<double> durDict;
	std::unordered_map<uint64_t, uint32_t> durId;

	static const size_t MATCH_ROWS = 4096;
	std::vector<uint64_t> rowGap, rowCnt, rowOff;
	std::vector<uint64_t> rowKinds;
	std::vector<uint64_t> rowDurs;
	std::vector<int32_t> matchTable;

	uint64_t prevGap = 0, prevCount = 1, pos = 0;
	uint32_t prevKind = 0, prevKind2 = 0;
	int sinceSustain = 7;
	uint32_t prevDurId = 0;
	uint64_t prevDurBits = 0;
	int32_t prevSrc = -1;
	bool prevWasHit = false;
	uint64_t taken = 0, noteCount = 0;
	uint64_t runningHash = 0xcbf29ce484222325ull;
	bool ok = true;
	int corrCtx = 7;


	uint32_t durIdOfBits(uint64_t db) const {
		const auto it = durId.find(db);
		return it != durId.end() ? it->second : FVC5_DUR_ESC;
	}

	void beginEncode(const std::vector<uint64_t>& kinds_, const std::vector<double>& durDict_) {
		kinds = kinds_;
		durDict = durDict_;
		durId.clear();
		for (uint32_t i = 0; i < durDict.size(); ++i)
			durId.emplace(fvc5_dbits(durDict[i]), i);
		M.init(kinds.size(), (uint32_t)durDict.size());
		rowGap.clear(); rowCnt.clear(); rowOff.clear(); rowKinds.clear(); rowDurs.clear();
		rowOff.push_back(0);
		matchTable.assign(MATCH_ROWS, -1);
		prevGap = 0; prevCount = 1; pos = 0; corrCtx = 7;
		prevKind = prevKind2 = 0;
		sinceSustain = 7; prevDurId = 0; prevDurBits = 0; prevSrc = -1; prevWasHit = false;
		taken = 0; noteCount = 0;
		runningHash = 0xcbf29ce484222325ull;
		ok = true;
	}


	void putDur(double d) {
		const uint64_t db = fvc5_dbits(d);
		prevDurBits = db;
		const auto it = durId.find(db);
		if (it != durId.end()) {
			rc.bit(M.durInDict, 0);
			const uint32_t id = it->second;
			if (M.dictCount > 1) {
				if (id == prevDurId) rc.bit(M.durSame, 0);
				else {
					rc.bit(M.durSame, 1);
					if (M.dictTree) {
						uint32_t m = 1;
						for (int b = M.dictBits - 1; b >= 0; --b) {
							const uint32_t v = (id >> b) & 1u;
							rc.bit(M.durTree[m], v);
							m = (m << 1) | v;
						}
					}
					else fvc5_acPutU(rc, M.durVar, id);
				}
			}
			prevDurId = id;
		}
		else {
			rc.bit(M.durInDict, 1);
			fvc5_putPlane64(rc, M.durPlaneZero, M.durPlaneTree, db);
			prevDurId = FVC5_DUR_ESC;
		}
	}
	double getDur() {
		uint32_t id = 0;
		if (!rc.decBit(M.durInDict)) {
			if (M.dictCount > 1) {
				if (!rc.decBit(M.durSame)) id = prevDurId;
				else {
					if (M.dictTree) {
						uint32_t m = 1;
						for (int b = 0; b < M.dictBits; ++b) m = (m << 1) | rc.decBit(M.durTree[m]);
						id = m - (1u << M.dictBits);
					}
					else id = (uint32_t)fvc5_acGetU(rc, M.durVar);
				}
			}
			if (id >= durDict.size()) { ok = false; return 0.0; }
			prevDurId = id;
			prevDurBits = fvc5_dbits(durDict[id]);
			return durDict[id];
		}
		const uint64_t db = fvc5_getPlane64(rc, M.durPlaneZero, M.durPlaneTree);
		prevDurId = FVC5_DUR_ESC;
		prevDurBits = db;
		return fvc5_dbits(db);
	}


	static int corrCtxOf(int64_t c) {
		if (c == 0) return 0;
		const int64_t a = c < 0 ? -c : c;
		const int s = c > 0 ? 1 : 2;
		if (a == 1) return s;
		if (a <= 3) return 2 + s;
		if (a <= 15) return 4 + s;
		return 7;
	}
	int putCorr(int64_t c, int ctx) {
		if (c == 0) { rc.bit(M.corrIs0[ctx], 0); return 0; }
		rc.bit(M.corrIs0[ctx], 1);
		rc.bit(M.corrSign[ctx], c > 0 ? 0 : 1);
		uint64_t a = (uint64_t)(c < 0 ? -c : c);
		uint32_t cls;
		if (a == 1) cls = 0; else if (a == 2) cls = 1; else if (a == 3) cls = 2;
		else if (a <= 7) cls = 3; else if (a <= 15) cls = 4; else if (a <= 31) cls = 5;
		else if (a <= 63) cls = 6; else cls = 7;
		uint32_t m = 1;
		for (int b = 2; b >= 0; --b) {
			const uint32_t v = (cls >> b) & 1;
			rc.bit(M.corrMag[ctx][m], v);
			m = (m << 1) | v;
		}
		if (cls == 7) fvc5_acPutU(rc, M.corrVar, a);
		else if (cls >= 3) {
			const uint64_t base = cls == 3 ? 4 : cls == 4 ? 8 : cls == 5 ? 16 : 32;
			fvc5_acPutU(rc, M.corrVar, a - base);
		}
		return corrCtxOf(c);
	}
	int64_t getCorr(int& ctx) {
		if (!rc.decBit(M.corrIs0[ctx])) { ctx = 0; return 0; }
		const int neg = rc.decBit(M.corrSign[ctx]);
		uint32_t m = 1;
		for (int b = 0; b < 3; ++b) m = (m << 1) | rc.decBit(M.corrMag[ctx][m]);
		const uint32_t cls = m - 8;
		uint64_t a;
		switch (cls) {
		case 0: a = 1; break;
		case 1: a = 2; break;
		case 2: a = 3; break;
		case 3: case 4: case 5: case 6: {
			const uint64_t base = cls == 3 ? 4 : cls == 4 ? 8 : cls == 5 ? 16 : 32;
			a = base + fvc5_acGetU(rc, M.corrVar);
			break;
		}
		default: a = fvc5_acGetU(rc, M.corrVar); break;
		}
		const int64_t c = neg ? -(int64_t)a : (int64_t)a;
		ctx = corrCtxOf(c);
		return c;
	}
};





static inline void fvc5_putPlanes(Fvc5Ac& rc, Fvc5Models& M, int64_t dg) {
	const uint64_t zz = (uint64_t)((dg << 1) ^ (dg >> 63));
	for (int j = 0; j < 8; ++j) {
		const uint32_t b = (uint32_t)((zz >> (8 * j)) & 0xFF);
		if (b == 0) rc.bit(M.planeZero[j], 0);
		else {
			rc.bit(M.planeZero[j], 1);
			uint32_t m = 1;
			for (int bit = 7; bit >= 0; --bit) {
				const uint32_t v = (b >> bit) & 1;
				rc.bit(M.planeTree[j][m], v);
				m = (m << 1) | v;
			}
		}
	}
}
static inline uint64_t fvc5_getPlanes(Fvc5Ac& rc, Fvc5Models& M) {
	uint64_t zz = 0;
	for (int j = 0; j < 8; ++j) {
		if (!rc.decBit(M.planeZero[j])) continue;
		uint32_t m = 1;
		for (int bit = 0; bit < 8; ++bit) m = (m << 1) | rc.decBit(M.planeTree[j][m]);
		zz |= (uint64_t)(m - 256u) << (8 * j);
	}
	return zz;
}


static inline void fvc5_cloneModels(Fvc5Models& dst, const Fvc5Models& src) {
	dst.init(src.kindCount, src.dictCount);
	dst.kind = src.kind;
	dst.durTree = src.durTree;
	std::memcpy(dst.gapSame, src.gapSame, sizeof(dst.gapSame));
	std::memcpy(dst.gapIs0, src.gapIs0, sizeof(dst.gapIs0));
	std::memcpy(dst.gapIs1, src.gapIs1, sizeof(dst.gapIs1));
	std::memcpy(dst.planeZero, src.planeZero, sizeof(dst.planeZero));
	std::memcpy(dst.planeTree, src.planeTree, sizeof(dst.planeTree));
	std::memcpy(dst.cntSame, src.cntSame, sizeof(dst.cntSame));
	std::memcpy(dst.cntIs1, src.cntIs1, sizeof(dst.cntIs1));
	std::memcpy(dst.cntIs2, src.cntIs2, sizeof(dst.cntIs2));
	std::memcpy(dst.cntIs3, src.cntIs3, sizeof(dst.cntIs3));
	std::memcpy(dst.cntVar, src.cntVar, sizeof(dst.cntVar));
	std::memcpy(dst.flag, src.flag, sizeof(dst.flag));
	dst.durSame = src.durSame;
	dst.durInDict = src.durInDict;
	std::memcpy(dst.durVar, src.durVar, sizeof(dst.durVar));
	std::memcpy(dst.durPlaneZero, src.durPlaneZero, sizeof(dst.durPlaneZero));
	std::memcpy(dst.durPlaneTree, src.durPlaneTree, sizeof(dst.durPlaneTree));
	std::memcpy(dst.tableVar, src.tableVar, sizeof(dst.tableVar));
	std::memcpy(dst.matchBit, src.matchBit, sizeof(dst.matchBit));
	std::memcpy(dst.corrIs0, src.corrIs0, sizeof(dst.corrIs0));
	std::memcpy(dst.corrSign, src.corrSign, sizeof(dst.corrSign));
	std::memcpy(dst.corrMag, src.corrMag, sizeof(dst.corrMag));
	std::memcpy(dst.corrVar, src.corrVar, sizeof(dst.corrVar));
}






static void fvc5_encodeRow(Fvc5RowCoder& c, int64_t gap, uint32_t count,
	const ChartNote* notes, size_t i, size_t j,
	const std::vector<uint32_t>& kid) {
	const uint32_t h = (uint32_t)((c.prevGap * 0x9E3779B97F4A7C15ull
		+ c.prevCount * 0xC2B2AE3D27D4EB4Full
		+ (uint64_t)c.prevKind * 0x165667B19E3779F9ull
		+ (uint64_t)c.prevKind2 * 0x27D4EB2F165667C5ull
		+ (uint64_t)(c.sinceSustain < 7 ? c.sinceSustain : 7)) & (Fvc5RowCoder::MATCH_ROWS - 1));
	int32_t predRow = -1;
	if (c.prevSrc >= 0 && c.prevSrc + 1 < (int32_t)c.rowGap.size())
		predRow = c.prevSrc + 1;
	if (predRow < 0) predRow = c.matchTable[h];
	bool hit = false;
	int64_t corr = 0;
	size_t prLen = 0;
	if (predRow >= 0) {
		const size_t prBeg = (size_t)c.rowOff[(size_t)predRow];
		prLen = (size_t)c.rowCnt[(size_t)predRow];
		const int64_t prGap = (int64_t)c.rowGap[(size_t)predRow];
		corr = gap - prGap;
		if (corr >= -64 && corr <= 64 && prLen == count) {
			hit = true;
			for (size_t m = i; m < j; ++m) {
				if (m - i >= prLen
					|| c.rowKinds[prBeg + (m - i)] != kid[m]
					|| c.rowDurs[prBeg + (m - i)] != fvc5_dbits(notes[m].dur)) {
					hit = false; break;
				}
			}
		}
	}
	if (predRow >= 0)
		c.rc.bit(c.M.matchBit[prLen < 8 ? (uint32_t)prLen : 7], hit ? 0 : 1);
	if (hit) {
		c.corrCtx = c.putCorr(corr, c.corrCtx);
		for (size_t m = i; m < j; ++m) {
			c.rowKinds.push_back(kid[m]);
			c.rowDurs.push_back(fvc5_dbits(notes[m].dur));
		}
		c.rowGap.push_back((uint64_t)gap); c.rowCnt.push_back(count);
		c.rowOff.push_back(c.rowKinds.size());
		c.matchTable[h] = (int32_t)c.rowGap.size() - 1;
		c.prevSrc = predRow;
		c.prevWasHit = true;
		c.prevGap = (uint64_t)gap; c.prevCount = count;
		for (size_t m = i; m < j; ++m) {
			if (c.M.kindCount > 1) { c.prevKind2 = c.prevKind; c.prevKind = kid[m]; }
			if (notes[m].dur > 0.0) {
				c.sinceSustain = 0;
				c.prevDurId = c.durIdOfBits(fvc5_dbits(notes[m].dur));
				c.prevDurBits = fvc5_dbits(notes[m].dur);
			}
			else ++c.sinceSustain;
		}
		return;
	}


	{
		const uint32_t gctx = (uint32_t)((c.prevGap == 0 ? 0u : c.prevGap <= 4 ? (uint32_t)c.prevGap : 5u)
			+ (c.prevWasHit ? 6u : 0u));
		const int64_t dg = gap - (int64_t)c.prevGap;
		if (dg == 0) c.rc.bit(c.M.gapSame[gctx], 0);
		else {
			c.rc.bit(c.M.gapSame[gctx], 1);
			if (dg == 1) c.rc.bit(c.M.gapIs1[gctx], 0);
			else {
				c.rc.bit(c.M.gapIs1[gctx], 1);
				if (dg == -1) c.rc.bit(c.M.gapIs0[gctx], 0);
				else {
					c.rc.bit(c.M.gapIs0[gctx], 1);
					fvc5_putPlanes(c.rc, c.M, dg);
				}
			}
		}
	}

	{
		const uint64_t cnt = (uint64_t)count;
		const uint32_t cctx = c.prevCount <= 3 ? (uint32_t)(c.prevCount - 1) : 3u;
		if (cnt == c.prevCount) c.rc.bit(c.M.cntSame[cctx], 0);
		else {
			c.rc.bit(c.M.cntSame[cctx], 1);
			if (cnt == 1) c.rc.bit(c.M.cntIs1[cctx], 0);
			else {
				c.rc.bit(c.M.cntIs1[cctx], 1);
				if (cnt == 2) c.rc.bit(c.M.cntIs2[cctx], 0);
				else {
					c.rc.bit(c.M.cntIs2[cctx], 1);
					if (cnt == 3) c.rc.bit(c.M.cntIs3[cctx], 0);
					else { c.rc.bit(c.M.cntIs3[cctx], 1); fvc5_acPutU(c.rc, c.M.cntVar, cnt - 1); }
				}
			}
		}
	}

	for (size_t m = i; m < j; ++m) {
		if (c.M.kindCount > 1) {
			uint16_t* tree = c.M.kindCtx ? &c.M.kind[(size_t)c.prevKind << c.M.kindBits] : &c.M.kind[0];
			const uint32_t sym = kid[m];
			uint32_t mm = 1;
			for (int b = c.M.kindBits - 1; b >= 0; --b) {
				c.rc.bit(tree[mm], (sym >> b) & 1u);
				mm = (mm << 1) | ((sym >> b) & 1u);
			}
			c.prevKind2 = c.prevKind; c.prevKind = kid[m];
		}
		if (notes[m].dur > 0.0) {
			c.rc.bit(c.M.flag[c.sinceSustain < 7 ? c.sinceSustain : 7], 1);
			c.sinceSustain = 0;
			c.putDur(notes[m].dur);
		}
		else {
			c.rc.bit(c.M.flag[c.sinceSustain < 7 ? c.sinceSustain : 7], 0);
			++c.sinceSustain;
		}
	}

	for (size_t m = i; m < j; ++m) {
		c.rowKinds.push_back(kid[m]);
		c.rowDurs.push_back(fvc5_dbits(notes[m].dur));
	}
	c.rowGap.push_back((uint64_t)gap); c.rowCnt.push_back(count);
	c.rowOff.push_back(c.rowKinds.size());
	c.matchTable[h] = (int32_t)c.rowGap.size() - 1;
	c.prevSrc = (int32_t)c.rowGap.size() - 1;
	c.prevWasHit = false;
	c.corrCtx = 7;
	c.prevGap = (uint64_t)gap; c.prevCount = count;
}





















struct Fvc5File {

	struct SegIn { int64_t startK; std::vector<ChartNote> notes; };





	static void buildDurDict(const std::vector<SegIn>& segs, std::vector<double>& dict) {
		std::unordered_map<uint64_t, uint32_t> freq;
		for (const SegIn& s : segs) for (const ChartNote& n : s.notes) {
			if (!(n.dur > 0.0)) continue;
			const uint64_t db = fvc5_dbits(n.dur);
			++freq[db];
		}
		std::vector<std::pair<uint32_t, uint64_t>> v;
		v.reserve(freq.size());
		for (auto& kv : freq) v.emplace_back(kv.second, kv.first);
		std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) {
			if (a.first != b.first) return a.first > b.first;
			return a.second < b.second;
		});
		dict.clear();
		dict.reserve(v.size() < FVC5_DICT_MAX ? v.size() : FVC5_DICT_MAX);
		for (size_t i = 0; i < v.size() && i < FVC5_DICT_MAX; ++i)
			dict.push_back(fvc5_dbits(v[i].second));
	}


	static uint8_t segConstMask(const std::vector<ChartNote>& notes,
		uint32_t& cIdx, uint32_t& cType, uint32_t& cLane, double& cDur) {
		if (notes.empty()) return 0;
		return segConstMask(notes.data(), notes.size(), cIdx, cType, cLane, cDur);
	}

	static uint8_t segConstMask(const ChartNote* notes, size_t n,
		uint32_t& cIdx, uint32_t& cType, uint32_t& cLane, double& cDur) {
		if (n == 0) return 0;
		uint8_t mask = 0x0F;
		const ChartNote& f = notes[0];
		cIdx = f.idx; cType = chart_typeOf(f); cLane = chart_laneOf(f); cDur = f.dur;
		const uint64_t fDur = fvc5_dbits(f.dur);
		for (size_t i = 1; i < n && mask; ++i) {
			if (notes[i].idx != cIdx) mask &= (uint8_t)~1u;
			if (chart_typeOf(notes[i]) != cType) mask &= (uint8_t)~2u;
			if (chart_laneOf(notes[i]) != cLane) mask &= (uint8_t)~4u;
			if (fvc5_dbits(notes[i].dur) != fDur) mask &= (uint8_t)~8u;
		}
		return mask;
	}

	static std::vector<uint8_t> encode(const std::vector<SegIn>& segs,
		int scaleExp, uint64_t& outNoteCount) {
		const double scale = std::ldexp(1.0, scaleExp);

		std::vector<uint64_t> kinds;
		std::unordered_map<uint64_t, uint32_t> kid;
		{
			for (const SegIn& s : segs) for (const ChartNote& n : s.notes) {
				const uint64_t k = chart_kindOf(n);
				if (kid.emplace(k, (uint32_t)kinds.size()).second) kinds.push_back(k);
			}
		}
		std::sort(kinds.begin(), kinds.end());
		for (size_t i = 0; i < kinds.size(); ++i) kid[kinds[i]] = (uint32_t)i;


		std::vector<double> durDict;
		buildDurDict(segs, durDict);




		uint64_t gridG = 0;
		int64_t gridR = 0;
		{
			auto gcd = [](uint64_t a, uint64_t b) { while (b) { const uint64_t t = a % b; a = b; b = t; } return a; };
			int64_t prevK = 0;
			bool first = true;
			for (const SegIn& s : segs) for (const ChartNote& n : s.notes) {
				const int64_t k = fvc5_kof(n.pos, scale);
				if (first) { prevK = k; first = false; continue; }
				const uint64_t d = (uint64_t)(k > prevK ? k - prevK : prevK - k);
				if (d) gridG = gridG ? gcd(gridG, d) : d;
				prevK = k;
			}
			if (gridG == 0) gridG = 1;

			gridR = 0;
			for (const SegIn& s : segs) {
				if (!s.notes.empty()) {
					gridR = fvc5_kof(s.notes.front().pos, scale) % (int64_t)gridG;
					break;
				}
			}
		}





		std::vector<std::vector<uint8_t>> images(segs.size());
		const int T = chart_threads();
		fvc5_parallel_for(segs.size(), T, [&](size_t si) {
			Fvc5RowCoder c;
			c.beginEncode(kinds, durDict);
			std::vector<uint8_t>& img = images[si];
			img.reserve(4096);
			c.rc.encInit(img);

			const int64_t firstK = segs[si].notes.empty() ? segs[si].startK
				: fvc5_kof(segs[si].notes.front().pos, scale);
			fvc5_puti(img, (firstK - gridR) / (int64_t)gridG);
			int64_t pos = (firstK - gridR) / (int64_t)gridG;
			encodeSegRows(c, segs[si].notes, scale, pos, gridG, gridR);
			c.rc.encFlush();
		});

		std::vector<uint8_t> state;
		std::vector<uint8_t> dir;
		fvc5_putu(dir, (uint64_t)segs.size());
		{
			int64_t prevStart = 0;
			uint64_t total = 0;
			for (size_t si = 0; si < segs.size(); ++si) {
				const SegIn& s = segs[si];
				fvc5_puti(dir, s.startK - prevStart);
				prevStart = s.startK;
				fvc5_putu(dir, s.notes.size());
				total += (uint64_t)s.notes.size();
				fvc5_putu(dir, images[si].size());


				uint32_t cIdx = 0, cType = 0, cLane = 0;
				double cDur = 0.0;
				const uint8_t cmask = segConstMask(s.notes, cIdx, cType, cLane, cDur);
				fvc5_putu(dir, cmask);
				if (cmask & 1u) fvc5_putu(dir, cIdx);
				if (cmask & 2u) fvc5_putu(dir, cType);
				if (cmask & 4u) fvc5_putu(dir, cLane);
				if (cmask & 8u) {
					const uint64_t b = fvc5_dbits(cDur);
					for (int q = 0; q < 8; ++q) dir.push_back((uint8_t)(b >> (8 * q)));
				}
			}
			outNoteCount = total;
		}
		std::vector<uint8_t> kindsBlob;
		fvc5_putu(kindsBlob, kinds.size());
		{
			uint64_t prev = 0;
			for (uint64_t k : kinds) { fvc5_putu(kindsBlob, k - prev); prev = k; }
		}
		std::vector<uint8_t> dictBlob;
		fvc5_putu(dictBlob, durDict.size());
		for (double d : durDict) {
			const uint64_t b = fvc5_dbits(d);
			for (int i = 0; i < 8; ++i) dictBlob.push_back((uint8_t)(b >> (8 * i)));
		}

		std::vector<uint8_t> gridBlob;
		fvc5_putu(gridBlob, gridG);
		fvc5_puti(gridBlob, gridR);

		Fvc5Header5 h{};
		std::memcpy(h.magic, "FVC5", 4);
		h.ver = 6;
		h.noteCount = outNoteCount;
		h.segCount = (uint32_t)segs.size();
		h.scaleExp = scaleExp;
		h.dictBytes = (uint32_t)dictBlob.size();
		h.stateBytes = (uint32_t)state.size();
		h.dirBytes = (uint32_t)dir.size();
		std::vector<uint8_t> out;
		out.reserve(sizeof(h) + kindsBlob.size() + dictBlob.size() + gridBlob.size()
			+ state.size() + dir.size() + images.size() * 64);
		auto app = [&](const std::vector<uint8_t>& b) { out.insert(out.end(), b.begin(), b.end()); };
		out.insert(out.end(), (const uint8_t*)&h, (const uint8_t*)&h + sizeof(h));
		app(kindsBlob); app(dictBlob); app(gridBlob); app(state); app(dir);
		for (auto& im : images) app(im);
		return out;
	}



	static void encodeSegRows(Fvc5RowCoder& c, const std::vector<ChartNote>& notes,
		double scale, int64_t& pos, uint64_t gridG, int64_t gridR) {
		if (notes.empty()) return;
		encodeSegRows(c, notes.data(), notes.size(), scale, pos, gridG, gridR);
	}

	static void encodeSegRows(Fvc5RowCoder& c, const ChartNote* notes, size_t n,
		double scale, int64_t& pos, uint64_t gridG, int64_t gridR) {
		if (n == 0) return;



		std::vector<uint32_t>& kid = fvc5_kidScratch;
		kid.resize(n);
		{
			const std::vector<uint64_t>& ks = c.kinds;
			uint64_t lastKw = ~0ull;
			uint32_t lastId = 0;
			for (size_t q = 0; q < n; ++q) {
				const uint64_t kw = chart_kindOf(notes[q]);
				if (kw != lastKw) {
					lastKw = kw;
					lastId = (uint32_t)(std::lower_bound(ks.begin(), ks.end(), kw) - ks.begin());
				}
				kid[q] = lastId;
			}
		}
		const int64_t g = (int64_t)gridG;
		size_t i = 0;
		while (i < n) {


			const int64_t kRaw = fvc5_kof(notes[i].pos, scale);
			const int64_t k = (kRaw - gridR) / g;
			size_t j = i + 1;
			while (j < n && (j - i) < 255 && fvc5_kof(notes[j].pos, scale) == kRaw) ++j;
			const int64_t gap = k - pos;
			pos = k;

			fvc5_encodeRow(c, gap, (uint32_t)(j - i), notes, i, j, kid);
			i = j;
		}
	}





	struct StreamEncoder {
		std::vector<uint64_t> kinds;
		std::unordered_map<uint64_t, uint32_t> kindId;
		std::vector<double> durDict;
		int scaleExp = 0;
		uint64_t gridG = 1;
		int64_t gridR = 0;





		struct Entry { int64_t startK; uint64_t notes; uint32_t bytes;
			uint8_t constMask; uint32_t constIdx, constType, constLane; double constDur;
			std::vector<uint8_t> image; };
		std::vector<Entry> dir;
		uint64_t noteCount = 0;

		void init(std::vector<uint64_t>&& kinds_, std::vector<double>&& durDict_,
			int scaleExp_, uint64_t gridG_, int64_t gridR_) {
			kinds = std::move(kinds_);
			durDict = std::move(durDict_);
			scaleExp = scaleExp_;
			gridG = gridG_ ? gridG_ : 1;
			gridR = gridR_;
			kindId.clear();
			for (uint32_t i = 0; i < kinds.size(); ++i) kindId.emplace(kinds[i], i);
			dir.clear();
			noteCount = 0;
		}


		bool encodeSegment(const ChartNote* notes, size_t n, int64_t startK) {
			if (n == 0) return true;
			const double scale = std::ldexp(1.0, scaleExp);
			Fvc5RowCoder c;
			c.beginEncode(kinds, durDict);
			std::vector<uint8_t> img;
			img.reserve(64 + n / 8);
			c.rc.encInit(img);
			fvc5_puti(img, (startK - gridR) / (int64_t)gridG);
			int64_t pos = (startK - gridR) / (int64_t)gridG;
			encodeSegRows(c, notes, n, scale, pos, gridG, gridR);
			c.rc.encFlush();

			uint32_t cIdx = 0, cType = 0, cLane = 0;
			double cDur = 0.0;
			const uint8_t cmask = Fvc5File::segConstMask(notes, n, cIdx, cType, cLane, cDur);
			Entry e;
			e.startK = startK; e.notes = (uint64_t)n; e.bytes = (uint32_t)img.size();
			e.constMask = cmask; e.constIdx = cIdx; e.constType = cType;
			e.constLane = cLane; e.constDur = cDur;
			e.image = std::move(img);
			dir.push_back(std::move(e));
			noteCount += (uint64_t)n;
			return true;
		}



		std::vector<uint8_t> finish() {
			std::sort(dir.begin(), dir.end(), [](const Entry& a, const Entry& b) {
				return a.startK < b.startK;
			});
			std::vector<uint8_t> dirBlob;
			fvc5_putu(dirBlob, (uint64_t)dir.size());
			int64_t prevStart = 0;
			for (const Entry& e : dir) {
				fvc5_puti(dirBlob, e.startK - prevStart);
				prevStart = e.startK;
				fvc5_putu(dirBlob, e.notes);
				fvc5_putu(dirBlob, e.bytes);
				fvc5_putu(dirBlob, e.constMask);
				if (e.constMask & 1u) fvc5_putu(dirBlob, e.constIdx);
				if (e.constMask & 2u) fvc5_putu(dirBlob, e.constType);
				if (e.constMask & 4u) fvc5_putu(dirBlob, e.constLane);
				if (e.constMask & 8u) {
					const uint64_t b = fvc5_dbits(e.constDur);
					for (int q = 0; q < 8; ++q) dirBlob.push_back((uint8_t)(b >> (8 * q)));
				}
			}
			std::vector<uint8_t> kindsBlob;
			fvc5_putu(kindsBlob, kinds.size());
			{
				uint64_t prev = 0;
				for (uint64_t k : kinds) { fvc5_putu(kindsBlob, k - prev); prev = k; }
			}
			std::vector<uint8_t> dictBlob;
			fvc5_putu(dictBlob, durDict.size());
			for (double d : durDict) {
				const uint64_t b = fvc5_dbits(d);
				for (int i = 0; i < 8; ++i) dictBlob.push_back((uint8_t)(b >> (8 * i)));
			}
			std::vector<uint8_t> gridBlob;
			fvc5_putu(gridBlob, gridG);
			fvc5_puti(gridBlob, gridR);
			Fvc5Header5 h{};
			std::memcpy(h.magic, "FVC5", 4);
			h.ver = 6;
			h.noteCount = noteCount;
			h.segCount = (uint32_t)dir.size();
			h.scaleExp = scaleExp;
			h.dictBytes = (uint32_t)dictBlob.size();
			h.stateBytes = 0;
			h.dirBytes = (uint32_t)dirBlob.size();
			std::vector<uint8_t> out;
			{
				size_t imgTotal = 0;
				for (const Entry& e : dir) imgTotal += e.image.size();
				out.reserve(sizeof(h) + kindsBlob.size() + dictBlob.size()
					+ gridBlob.size() + dirBlob.size() + imgTotal);
			}
			auto app = [&](const std::vector<uint8_t>& b) { out.insert(out.end(), b.begin(), b.end()); };
			out.insert(out.end(), (const uint8_t*)&h, (const uint8_t*)&h + sizeof(h));
			app(kindsBlob); app(dictBlob); app(gridBlob); app(dirBlob);
			for (const Entry& e : dir) app(e.image);
			return out;
		}
	};


	static uint64_t fvc5_noteHash(const ChartNote& n, double scale) {
		uint64_t h = 0xcbf29ce484222325ull;
		const int64_t k = fvc5_kof(n.pos, scale);
		const uint64_t db = fvc5_dbits(n.dur);
		const uint64_t kw = chart_kindOf(n);
		uint8_t b[24];
		std::memcpy(b, &k, 8);
		std::memcpy(b + 8, &db, 8);
		std::memcpy(b + 16, &kw, 8);
		for (int q = 0; q < 24; ++q) { h ^= b[q]; h *= 0x100000001b3ull; }
		return h;
	}
};




static inline int fvc5_pick_scale_collected(const std::vector<Fvc5File::SegIn>& segs, double maxAbsPos) {
	int need = 0;
	for (const Fvc5File::SegIn& s : segs) for (const ChartNote& n : s.notes) {
		const double d = n.pos;
		if (d == 0.0) continue;
		int e;
		std::frexp(d, &e);
		const int exactNeed = 52 - e;
		if (exactNeed > need) need = exactNeed;
	}
	double m = maxAbsPos > 0 ? maxAbsPos : 1.0;
	int cap = 0;
	std::frexp(m, &cap);
	const int safe = 62 - cap;
	if (need > safe) need = safe;
	if (need < 0) need = 0;
	int E = need;
	int capMax = 62 - cap;
	if (capMax < E) capMax = E;
	for (; E <= capMax; ++E) {
		const double sc = std::ldexp(1.0, E), inv = std::ldexp(1.0, -E);
		bool exact = true;
		for (const Fvc5File::SegIn& s : segs) {
			for (const ChartNote& n : s.notes) {
				if (fvc5_posOf(fvc5_kof(n.pos, sc), inv) != n.pos) { exact = false; break; }
			}
			if (!exact) break;
		}
		if (exact) return E;
	}
	return E;
}




struct Fvc5Decoder {
	Fvc5RowCoder c;
	std::vector<uint64_t> kinds;
	std::vector<double> durDict;
	int scaleExp = 0;
	double scale = 1.0, invScale = 1.0;
	uint64_t noteCount = 0, taken = 0;
	bool ok = false;
	std::vector<ChartNote> pend;
	size_t pendHead = 0;
	int64_t pos = 0;
	uint64_t gridG = 1;
	int64_t gridR = 0;


	bool trailerBytes = 8;
	bool initImage(const uint8_t* p, const uint8_t* end, int scaleExp_,
		const std::vector<uint64_t>& kinds_, const std::vector<double>& durDict_,
		uint64_t noteCount_, uint64_t gridG_, int64_t gridR_, uint32_t trailer_ = 8) {
		gridG = gridG_; gridR = gridR_;
		trailerBytes = trailer_;
		scaleExp = scaleExp_;
		scale = std::ldexp(1.0, scaleExp_);
		invScale = std::ldexp(1.0, -scaleExp_);
		kinds = kinds_;
		durDict = durDict_;
		noteCount = noteCount_;
		taken = 0;
		pend.clear(); pendHead = 0;
		c.beginEncode(kinds_, durDict_);
		int64_t firstK = 0;
		p = fvc5_geti(p, end, firstK);
		if (!p) return false;
		pos = firstK;



		if (trailerBytes) end -= trailerBytes;
		if (p >= end) return false;
		c.rc.decInit(p, end);
		ok = true;
		return true;
	}


	bool restoreState(const uint8_t*& p, const uint8_t* end) {
		return c.M.restore(p, end, kinds.size(), (uint32_t)durDict.size());
	}


	bool pull(ChartNote& out) {
		if (!ok) return false;
		if (pendHead < pend.size()) { out = pend[pendHead++]; ++taken; return true; }
		if (taken >= noteCount) return false;


		const uint32_t h = (uint32_t)((c.prevGap * 0x9E3779B97F4A7C15ull
			+ c.prevCount * 0xC2B2AE3D27D4EB4Full
			+ (uint64_t)c.prevKind * 0x165667B19E3779F9ull
			+ (uint64_t)c.prevKind2 * 0x27D4EB2F165667C5ull
			+ (uint64_t)(c.sinceSustain < 7 ? c.sinceSustain : 7)) & (Fvc5RowCoder::MATCH_ROWS - 1));
		int32_t predRow = -1;
		if (c.prevSrc >= 0 && c.prevSrc + 1 < (int32_t)c.rowGap.size())
			predRow = c.prevSrc + 1;
		if (predRow < 0) predRow = c.matchTable[h];
		uint32_t prLen = 0;
		if (predRow >= 0) {
			prLen = (uint32_t)c.rowCnt[(size_t)predRow];
			if (!c.rc.decBit(c.M.matchBit[prLen < 8 ? prLen : 7])) {

				const int64_t prGap = (int64_t)c.rowGap[(size_t)predRow];
				const int64_t corr = c.getCorr(c.corrCtx);
				if (corr < -64 || corr > 64) { ok = false; return false; }
				const int64_t gap = prGap + corr;
				pos += gap;
				if (prLen < 1 || prLen > 255 || taken + prLen > noteCount) { ok = false; return false; }
				const size_t prBeg = (size_t)c.rowOff[(size_t)predRow];
				pend.clear(); pendHead = 0;
				for (uint32_t m = 0; m < prLen; ++m) {
					const uint32_t id = (uint32_t)c.rowKinds[prBeg + m];
					if (id >= kinds.size()) { ok = false; return false; }
					const uint64_t du = c.rowDurs[prBeg + m];
					ChartNote nn;
					nn.pos = fvc5_posOf((int64_t)pos * (int64_t)gridG + gridR, invScale);
					nn.dur = fvc5_dbits(du);
					const uint64_t kw = kinds[id];
					nn.idx = (uint32_t)(kw >> 32);
					nn.kindLo = (uint32_t)(kw & 0xFFFFFFFFull);
					pend.push_back(nn);

					if (c.M.kindCount > 1) { c.prevKind2 = c.prevKind; c.prevKind = id; }
					if (du != 0) {
						c.sinceSustain = 0;
						c.prevDurId = c.durIdOfBits(du);
						c.prevDurBits = du;
					}
					else ++c.sinceSustain;
					c.rowKinds.push_back(id);
					c.rowDurs.push_back(du);
				}
				c.rowGap.push_back((uint64_t)(prGap + corr)); c.rowCnt.push_back(prLen);
				c.rowOff.push_back(c.rowKinds.size());
				c.matchTable[h] = (int32_t)c.rowGap.size() - 1;
				c.prevGap = (uint64_t)(prGap + corr); c.prevCount = prLen;
				c.prevSrc = predRow;
				c.prevWasHit = true;
				out = pend[pendHead++]; ++taken;
				return true;
			}
		}

		int64_t gap = 0;
		{
			const uint32_t gctx = (uint32_t)((c.prevGap == 0 ? 0u : c.prevGap <= 4 ? (uint32_t)c.prevGap : 5u)
				+ (c.prevWasHit ? 6u : 0u));
			if (!c.rc.decBit(c.M.gapSame[gctx])) gap = (int64_t)c.prevGap;
			else {
				if (!c.rc.decBit(c.M.gapIs1[gctx])) gap = (int64_t)c.prevGap + 1;
				else if (!c.rc.decBit(c.M.gapIs0[gctx])) gap = (int64_t)c.prevGap - 1;
				else {
					const uint64_t zz = fvc5_getPlanes(c.rc, c.M);
					const int64_t dv = (int64_t)((zz >> 1) ^ -(int64_t)(zz & 1));
					gap = (int64_t)c.prevGap + dv;
				}
			}
		}
		pos += gap;
		uint32_t count = 0;
		{
			const uint32_t cctx = c.prevCount <= 3 ? (uint32_t)(c.prevCount - 1) : 3u;
			uint64_t cnt;
			if (!c.rc.decBit(c.M.cntSame[cctx])) cnt = c.prevCount;
			else {
				if (!c.rc.decBit(c.M.cntIs1[cctx])) cnt = 1;
				else if (!c.rc.decBit(c.M.cntIs2[cctx])) cnt = 2;
				else if (!c.rc.decBit(c.M.cntIs3[cctx])) cnt = 3;
				else {
					cnt = fvc5_acGetU(c.rc, c.M.cntVar) + 1;
					if (cnt < 4) { ok = false; return false; }
				}
			}
			if (cnt < 1 || cnt > 255) { ok = false; return false; }
			if (taken + cnt > noteCount) { ok = false; return false; }
			count = (uint32_t)cnt;
		}
		pend.clear(); pendHead = 0;
		std::vector<uint32_t> decIds(count);
		std::vector<uint64_t> decDurBits(count);
		for (uint32_t m = 0; m < count; ++m) {
			uint32_t id = 0;
			if (c.M.kindCount > 1) {
				uint16_t* tree = c.M.kindCtx ? &c.M.kind[(size_t)c.prevKind << c.M.kindBits] : &c.M.kind[0];
				uint32_t mm = 1;
				for (int b = c.M.kindBits - 1; b >= 0; --b) {
					const uint32_t bitv = c.rc.decBit(tree[mm]);
					mm = (mm << 1) | bitv;
				}
				id = mm - (1u << c.M.kindBits);
				if (id >= kinds.size()) { ok = false; return false; }
				c.prevKind2 = c.prevKind; c.prevKind = id;
			}
			double dur = 0.0;
			if (c.rc.decBit(c.M.flag[c.sinceSustain < 7 ? c.sinceSustain : 7])) {
				c.sinceSustain = 0;
				dur = c.getDur();
				if (!c.ok) { ok = false; return false; }
			}
			else ++c.sinceSustain;
			decIds[m] = id;
			decDurBits[m] = fvc5_dbits(dur);
		}
		for (uint32_t m = 0; m < count; ++m) {
			ChartNote nn;
			nn.pos = fvc5_posOf((int64_t)pos * (int64_t)gridG + gridR, invScale);
			nn.dur = fvc5_dbits(decDurBits[m]);
			const uint64_t kw = kinds[decIds[m]];
			nn.idx = (uint32_t)(kw >> 32);
			nn.kindLo = (uint32_t)(kw & 0xFFFFFFFFull);
			pend.push_back(nn);
		}
		for (uint32_t m = 0; m < count; ++m) {
			c.rowKinds.push_back(decIds[m]);
			c.rowDurs.push_back(decDurBits[m]);
		}
		c.rowGap.push_back((uint64_t)gap); c.rowCnt.push_back(count);
		c.rowOff.push_back(c.rowKinds.size());
		c.matchTable[h] = (int32_t)c.rowGap.size() - 1;
		c.prevSrc = (int32_t)c.rowGap.size() - 1;
		c.prevWasHit = false;
		c.corrCtx = 7;
		c.prevGap = (uint64_t)gap; c.prevCount = count;
		out = pend[pendHead++];
		++taken;
		return true;
	}
	bool consumedAll() { return ok && taken == noteCount; }
};


struct Fvc5Parsed {
	Fvc5Header hdr;
	uint64_t noteCount = 0;
	uint16_t ver = 0;
	std::vector<uint64_t> kinds;
	std::vector<double> durDict;
	uint64_t gridG = 1;
	int64_t gridR = 0;
	std::vector<uint8_t> state;
	struct Dir {
		int64_t startK; uint64_t notes; uint32_t bytes;

		uint8_t constMask = 0;
		uint32_t constIdx = 0;
		uint32_t constType = 0;
		uint32_t constLane = 0;
		double constDur = 0.0;
	};
	std::vector<Dir> dir;
	const uint8_t* images = nullptr;
	const uint8_t* imagesEnd = nullptr;
	std::vector<uint64_t> imgOff;
	bool ok = false;
};

static bool fvc5_parse(const uint8_t* data, size_t size, Fvc5Parsed& P) {
	if (size < sizeof(Fvc5Header)) return false;
	std::memcpy(&P.hdr, data, sizeof(P.hdr));
	if (std::memcmp(P.hdr.magic, "FVC5", 4) != 0) return false;
	if (P.hdr.ver < 3 || P.hdr.ver > 6) return false;
	P.ver = P.hdr.ver;
	const uint8_t* p = nullptr;
	if (P.hdr.ver >= 5) {

		if (size < sizeof(Fvc5Header5)) return false;
		Fvc5Header5 h5;
		std::memcpy(&h5, data, sizeof(h5));
		P.hdr.segCount = h5.segCount;
		P.hdr.scaleExp = h5.scaleExp;
		P.hdr.dictBytes = h5.dictBytes;
		P.hdr.stateBytes = h5.stateBytes;
		P.hdr.dirBytes = h5.dirBytes;
		P.noteCount = h5.noteCount;
		P.hdr.noteCount = (uint32_t)h5.noteCount;
		p = data + sizeof(Fvc5Header5);
	}
	else {
		P.noteCount = P.hdr.noteCount;
		p = data + sizeof(Fvc5Header);
	}
	const uint8_t* end = data + size;
	uint64_t kc = 0;
	p = fvc5_getu(p, end, kc);
	if (!p || kc == 0 || kc > 65536 || kc > P.noteCount) return false;
	P.kinds.resize((size_t)kc);
	{
		uint64_t prev = 0;
		for (uint64_t i = 0; i < kc; ++i) {
			uint64_t d = 0;
			p = fvc5_getu(p, end, d);
			if (!p) return false;
			const uint64_t k = prev + d;
			P.kinds[(size_t)i] = k;
			prev = k;
		}
	}

	if ((size_t)(end - p) < P.hdr.dictBytes) return false;
	{
		const uint8_t* dp = p;
		const uint8_t* dend = p + P.hdr.dictBytes;
		uint64_t dc = 0;
		dp = fvc5_getu(dp, dend, dc);
		if (!dp || dc > FVC5_DICT_MAX) return false;
		P.durDict.resize((size_t)dc);
		for (uint64_t i = 0; i < dc; ++i) {
			if ((size_t)(dend - dp) < 8) return false;
			uint64_t b = 0;
			for (int q = 0; q < 8; ++q) b |= (uint64_t)(*dp++) << (8 * q);
			P.durDict[(size_t)i] = fvc5_dbits(b);
		}
		if (dp != dend) return false;
		p = dend;
	}
	uint64_t gG = 0;
	int64_t gR = 0;
	p = fvc5_getu(p, end, gG);
	p = fvc5_geti(p, end, gR);
	if (!p || gG == 0) return false;
	P.gridG = gG;
	P.gridR = gR;

	if ((size_t)(end - p) < P.hdr.stateBytes) return false;
	if (P.hdr.stateBytes) P.state.assign(p, p + P.hdr.stateBytes);
	p += P.hdr.stateBytes;

	if ((size_t)(end - p) < P.hdr.dirBytes) return false;
	{
		const uint8_t* dp = p;
		const uint8_t* dend = p + P.hdr.dirBytes;
		uint64_t nseg = 0;
		dp = fvc5_getu(dp, dend, nseg);
		if (!dp || nseg != P.hdr.segCount) return false;
		P.dir.reserve((size_t)nseg);
		int64_t prevStart = 0;
		for (uint64_t i = 0; i < nseg; ++i) {
			int64_t dStart = 0;
			uint64_t notes = 0, bytes = 0;
			dp = fvc5_geti(dp, dend, dStart);
			dp = fvc5_getu(dp, dend, notes);
			dp = fvc5_getu(dp, dend, bytes);
			if (!dp) return false;
			Fvc5Parsed::Dir d;
			d.startK = prevStart + dStart;
			prevStart = d.startK;
			d.notes = notes;
			d.bytes = (uint32_t)bytes;
			if (P.ver >= 4) {
				if (dp >= dend) return false;
				d.constMask = *dp++;
				if (d.constMask & 1u) {
					uint64_t v = 0;
					dp = fvc5_getu(dp, dend, v);
					if (!dp) return false;
					d.constIdx = (uint32_t)v;
				}
				if (d.constMask & 2u) {
					uint64_t v = 0;
					dp = fvc5_getu(dp, dend, v);
					if (!dp) return false;
					d.constType = (uint32_t)v;
				}
				if (d.constMask & 4u) {
					uint64_t v = 0;
					dp = fvc5_getu(dp, dend, v);
					if (!dp) return false;
					d.constLane = (uint32_t)v;
				}
				if (d.constMask & 8u) {
					if ((size_t)(dend - dp) < 8) return false;
					uint64_t b = 0;
					for (int q = 0; q < 8; ++q) b |= (uint64_t)(*dp++) << (8 * q);
					d.constDur = fvc5_dbits(b);
				}
			}
			P.dir.push_back(d);
		}
	}
	p += P.hdr.dirBytes;
	P.images = p;
	P.imagesEnd = end;
	P.imgOff.resize(P.dir.size() + 1);
	P.imgOff[0] = 0;
	for (size_t i = 0; i < P.dir.size(); ++i) P.imgOff[i + 1] = P.imgOff[i] + P.dir[i].bytes;
	uint64_t sum = 0;
	for (auto& d : P.dir) sum += d.notes;
	P.ok = (sum == P.noteCount);
	return P.ok;
}


static bool fvc5_segDecoder(const Fvc5Parsed& P, size_t si, Fvc5Decoder& dec) {
	if (si >= P.dir.size()) return false;
	const auto& d = P.dir[si];
	const uint8_t* ip = P.images;
	const uint64_t off = P.imgOff[si];
	if ((size_t)(P.imagesEnd - ip) < off + d.bytes) return false;
	ip += off;

	const uint32_t trailer = (P.ver >= 6) ? 0u : 8u;
	if (!dec.initImage(ip, ip + d.bytes, P.hdr.scaleExp, P.kinds, P.durDict, d.notes, P.gridG, P.gridR, trailer))
		return false;


	if (P.state.empty()) return true;
	const uint8_t* sp = P.state.data();
	return dec.restoreState(sp, P.state.data() + P.state.size());
}


static inline bool fvc5_pullConst(const Fvc5Parsed::Dir& d, Fvc5Decoder& dec, ChartNote& nn) {
	if (!dec.pull(nn)) return false;
	if (d.constMask & 1u) nn.idx = d.constIdx;
	if (d.constMask & 2u) nn.kindLo = (nn.kindLo & ~0xFFFFFF00u) | ((d.constType & 0xFFFFFFu) << 8);
	if (d.constMask & 4u) nn.kindLo = (nn.kindLo & ~0xFFu) | (d.constLane & 0xFFu);
	if (d.constMask & 8u) nn.dur = d.constDur;
	return true;
}


static bool fvc5_decodeSeg(const Fvc5Parsed& P, size_t si, std::vector<ChartNote>& out) {
	Fvc5Decoder dec;
	if (!fvc5_segDecoder(P, si, dec)) return false;
	const Fvc5Parsed::Dir& d = P.dir[si];
	out.clear();
	out.reserve(d.notes);
	ChartNote nn;
	while (fvc5_pullConst(d, dec, nn)) out.push_back(nn);
	return dec.consumedAll() && out.size() == d.notes;
}







static bool fvc5_firstNote(const Fvc5Parsed& P, size_t si, ChartNote& out) {
	Fvc5Decoder dec;
	if (!fvc5_segDecoder(P, si, dec)) return false;
	const Fvc5Parsed::Dir& d = P.dir[si];
	return fvc5_pullConst(d, dec, out) ? true : false;
}


static bool fvc5_decodeAll(const uint8_t* data, size_t size, std::vector<ChartNote>& out) {
	Fvc5Parsed P;
	if (!fvc5_parse(data, size, P)) return false;
	out.clear();
	out.reserve(P.noteCount);
	if (P.dir.size() == 0) return P.noteCount == 0;
	std::vector<std::vector<ChartNote>> outs(P.dir.size());
	bool allOk = true;
	const int T = chart_threads();
	fvc5_parallel_for(P.dir.size(), T, [&](size_t si) {
		if (!fvc5_decodeSeg(P, si, outs[si])) allOk = false;
	});
	if (!allOk) return false;
	for (auto& v : outs) out.insert(out.end(), v.begin(), v.end());
	return out.size() == P.noteCount;
}

struct ChartSegShard { uint64_t startKey; uint64_t noteCount; bool modified; };
struct ChartSegRange {
	size_t firstShard = 0, lastShard = 0;
	uint64_t startKey = 0;
	uint64_t noteCount = 0;
	bool dirty = false;
};

static std::vector<ChartSegRange> chart_plan_segments(const std::vector<ChartSegShard>& sh,
	uint64_t shardTicks, size_t minShards, size_t maxShards, uint32_t noteBudget) {
	std::vector<ChartSegRange> plan;
	for (size_t si = 0; si < sh.size(); ++si) {
		bool startNew = plan.empty();
		if (!startNew) {
			const ChartSegRange& b = plan.back();
			const size_t cnt = b.lastShard - b.firstShard + 1;
			const uint64_t gapTicks = sh[si].startKey - sh[si - 1].startKey;
			const bool gapped = gapTicks > shardTicks * (uint64_t)maxShards;
			startNew = (cnt >= maxShards)
				|| (cnt >= minShards && b.noteCount >= noteBudget)
				|| gapped;
			if (startNew && !gapped && si + 1 == sh.size() && cnt < maxShards)
				startNew = false;
		}
		if (startNew) {
			ChartSegRange r;
			r.firstShard = si;
			r.lastShard = si;
			r.startKey = sh[si].startKey;
			plan.push_back(r);
		}
		else {
			plan.back().lastShard = si;
		}
		plan.back().noteCount += sh[si].noteCount;
		if (sh[si].modified) plan.back().dirty = true;
	}
	return plan;
}





#pragma pack(push, 1)
struct ChartShardImageHeader {
	char     magic[4];
	uint64_t noteCount;
	uint64_t hash;
};
#pragma pack(pop)
static_assert(sizeof(ChartShardImageHeader) == 20, "shard image header is 20 bytes (64-bit count)");




static inline uint64_t chart_records_hash(const ChartNote* n, size_t count) {
	uint64_t h = 0xcbf29ce484222325ull;
	for (size_t i = 0; i < count; ++i) {
		uint64_t w[3];
		std::memcpy(w, &n[i], sizeof(w));
		for (int k = 0; k < 3; ++k) { h ^= w[k]; h *= 0x100000001b3ull; }
	}
	return h;
}

static std::vector<uint8_t> chart_encode_shard_image(const std::vector<ChartNote>& notes) {
	std::vector<uint8_t> out;
	if (notes.size() <= fvc6::kMaxShardNotes) {
		fvc6::encodeShard(notes.data(), notes.size(), out);
	}
	else {
		fvc6::encodeFile(notes.data(), notes.size(), out, fvc6::encodeThreads());
	}
	return out;
}





static bool chart_decode_shard_image(const uint8_t* data, size_t size, std::vector<ChartNote>& out) {
	if (!data || size < 4) return false;
	if (std::memcmp(data, "FVC6", 4) == 0) {
		struct CollectCtx { std::vector<ChartNote>* out; };
		auto visit = [](const fvc6::Note* notes, size_t count, uint32_t, void* user) -> bool {
			CollectCtx* c = (CollectCtx*)user;
			c->out->insert(c->out->end(), notes, notes + count);
			return true;
		};
		fvc6::ParsedFile pf;
		if (!fvc6::parseFile(data, size, pf)) {
			out.clear();
			return false;
		}
		out.clear();
		if (pf.hdr.noteCount > (uint64_t)(SIZE_MAX / sizeof(ChartNote))) return false;
		out.reserve((size_t)pf.hdr.noteCount);
		CollectCtx ctx{ &out };
		if (fvc6::decodeFileStream(pf, data, size, visit, &ctx)) return true;
		out.clear();
		return false;
	}
	if (std::memcmp(data, "F6S6", 4) == 0 || std::memcmp(data, "F6S5", 4) == 0
			|| std::memcmp(data, "F6S4", 4) == 0 || std::memcmp(data, "F6S3", 4) == 0)
		return fvc6::decodeShard(data, size, out);
	if (std::memcmp(data, "CU24", 4) == 0) {
		if (size < sizeof(ChartShardImageHeader)) return false;
		ChartShardImageHeader h;
		std::memcpy(&h, data, sizeof(h));
		if ((size - sizeof(h)) % sizeof(ChartNote) != 0) return false;
		const size_t n = (size - sizeof(h)) / sizeof(ChartNote);
		if ((uint64_t)n != h.noteCount) return false;
		const uint8_t* raw = data + sizeof(h);
		if (chart_records_hash(reinterpret_cast<const ChartNote*>(raw), n) != h.hash) return false;
		out.resize(n);
		if (n) std::memcpy(out.data(), raw, n * sizeof(ChartNote));
		return true;
	}
	return false;
}





template <typename UnitT>
static bool fvc5_decodeSegLeaf(const Fvc5Parsed& P, size_t si, UnitT& u);





template <class T>
struct ChartNoInitAlloc {
	using value_type = T;
	using propagate_on_container_move_assignment = std::true_type;
	using is_always_equal = std::true_type;
	template <class U> struct rebind { using other = ChartNoInitAlloc<U>; };
	ChartNoInitAlloc() noexcept = default;
	template <class U> ChartNoInitAlloc(const ChartNoInitAlloc<U>&) noexcept {}
	T* allocate(size_t n) {
		if (n > (size_t)-1 / sizeof(T)) throw std::bad_alloc();
		return static_cast<T*>(::operator new(n * sizeof(T)));
	}
	void deallocate(T* p, size_t) noexcept { ::operator delete(p); }
	template <class U, class... Args>
	void construct(U* p, Args&&... args) {
		if constexpr (sizeof...(Args) == 0) ::new((void*)p) U;
		else ::new((void*)p) U(std::forward<Args>(args)...);
	}
	template <class U> void destroy(U* p) noexcept { p->~U(); }
	template <class U> bool operator==(const ChartNoInitAlloc<U>&) const noexcept { return true; }
	template <class U> bool operator!=(const ChartNoInitAlloc<U>&) const noexcept { return false; }
};
template <class T> using ChartRawVec = std::vector<T, ChartNoInitAlloc<T>>;

class ShardedNoteStore {
public:

	static constexpr double SHARD_SPAN_SECONDS = fvc6::kShardSeconds;
	static inline uint64_t SHARD_TICKS() { return chart_shardSpan(); }
	static constexpr size_t OPEN_SHARD_BUDGET = 256;
















	static constexpr size_t OPEN_NOTE_BUDGET = 512 * 1024;
	// Dense shards can be far larger than the note budget on their own
	// (the 1.8B chart has 4-14M-note units). Evicting the hot large unit
	// just to make room for a tiny neighbour made alternating reads
	// re-decode the large unit on every crossing. Keep up to two oversize
	// units resident and apply the note budget to the remaining units.
	static constexpr size_t WARM_LARGE_UNITS = 1;




	static constexpr size_t EDITOR_WARM_NOTE_BUDGET = 2 * 1024 * 1024;
	static constexpr int64_t STREAM_SNAPSHOT_MIN_NOTES = 8ll * 1024ll * 1024ll;
	static constexpr int64_t STREAM_SNAPSHOT_FALLBACK_MAX_NOTES = 32ll * 1024ll * 1024ll;
	static constexpr uint8_t STREAM_SAVE_SPAN_UNITS = fvc6::kHybridShardUnits; // 0.5 s hybrid shards
	static constexpr size_t   SEGMENT_MIN_SHARDS = 2;
	static constexpr size_t   SEGMENT_MAX_SHARDS = 32;
	static constexpr uint32_t SEGMENT_NOTE_BUDGET = 4096;





	friend struct ChartPipelineBench;

	struct Segment {
		uint64_t startKey = 0;
		uint64_t noteCount = 0;
		bool imageIsFvc5 = false;
		bool fromFile = false;
		uint32_t segIndex = 0;
		std::vector<uint8_t> image;
	};

private:
private:



































	struct Unit {
		uint64_t startKey = 0;
		int64_t  baseId = 0;
		uint64_t noteCount = 0;
		bool open = false;
		bool dirty = false;
		bool warm = false;
#ifdef CHART_FILE_TEST
		int debugDecodeThreads = 0;
#endif




		bool judgeReady = false;
		bool imageIsFvc5 = false;
		bool fromFile = false;
		uint32_t segIndex = 0;
		std::vector<uint8_t> image;








		static constexpr uint32_t QUAD_LEAF_CAP = 16384;









		static constexpr uint32_t HLQT_LEAF_CAP = 16384;

























		struct Leaf {
			ChartRawVec<double> pos;
			ChartRawVec<double> dur;
			ChartRawVec<uint32_t> idx;
			ChartRawVec<uint32_t> type;
			ChartRawVec<uint8_t> lane;
			size_t lazyCount = 0;
			double lazyFirstPos = 0.0;
			double lazyLastPos = 0.0;
		};
		struct LazyRun { uint64_t start; uint64_t len; double dur; };
		bool lazyFused = false;
		size_t lazyN = 0;
		int64_t lazyTick0 = 0;
		int64_t lazyGap = 0;
		uint32_t lazyTypeKind = 0;
		double lazyBasePos = 0.0;
		double lazyEndPos = 0.0;
		std::unique_ptr<uint8_t[]> lazyIdx;
		std::unique_ptr<uint8_t[]> lazyLane;
		std::vector<LazyRun> lazyRuns;
		// Runtime hybrid shards keep one self-describing flat double array.
		// Header: 9 elems (3 NaNs+INF lane block, 2 NaNs+INF type block,
		// 1 NaN+INF index block), then 5 elems (4 meta NaNs+INF) with total
		// notes, slab count/flags, format version and directory offset.
		// Directory: 2 tagged NaNs per slab (start offset; count<<1|hasDur).
		// Slab: field command blocks then payload. A no-duration note is one raw
		// position double; a duration note is two doubles: sign-flipped position
		// and raw duration. No side layout metadata is kept in Unit.
		ChartRawVec<double> flat;
		bool flatHybrid = false;
		uint64_t flatStamp = 0;
		std::vector<Leaf> leaves;
		mutable std::vector<size_t> prefix;
		mutable bool prefixDirty = true;
		size_t liveCount = 0;

		static constexpr size_t kFlatHeaderElems = 14;
		static constexpr uint64_t kFlatPayloadMask = (1ull << 48) - 1ull;
		static constexpr uint32_t kFlatFlagAnyDur = 1u;
		static constexpr uint32_t kFlatFlagRunOrder = 2u;
		static constexpr uint32_t kFlatFormatVersion = 1u;
		static double flatFillerNaN() { return noteSoaDouble(0x7FF8000000000000ull); }
		static double flatDirEntry(uint64_t payload) {
			return noteSoaDouble(kNoteSoaTagFlatDir | (payload & kFlatPayloadMask));
		}
		static double flatMetaEntry(uint64_t payload) {
			return noteSoaDouble(kNoteSoaTagFlatMeta | (payload & kFlatPayloadMask));
		}
		static double flatFlipSign(double v) {
			return noteSoaDouble(noteSoaBits(v) ^ 0x8000000000000000ull);
		}
		static double flatUnflipPos(double v) { return flatFlipSign(v); }
		static void fillFlatHeader(double* h, uint64_t totalNotes, uint64_t slabCount,
				uint32_t flags, uint64_t dirStart) {
			const double inf = std::numeric_limits<double>::infinity();
			h[0] = noteSoaDouble(kNoteSoaTagLaneInc);
			h[1] = flatFillerNaN();
			h[2] = flatFillerNaN();
			h[3] = inf;
			h[4] = noteSoaDouble(kNoteSoaTagTypeInc);
			h[5] = flatFillerNaN();
			h[6] = inf;
			h[7] = noteSoaDouble(kNoteSoaTagIndexInc);
			h[8] = inf;
			h[9] = flatMetaEntry(totalNotes);
			h[10] = flatMetaEntry((slabCount << 2) | (uint64_t)(flags & 3u));
			h[11] = flatMetaEntry(kFlatFormatVersion);
			h[12] = flatMetaEntry(dirStart);
			h[13] = inf;
		}
		struct FlatHeaderInfo {
			size_t totalNotes = 0;
			size_t slabCount = 0;
			size_t dirStart = 0;
			uint32_t flags = 0;
		};
		struct FlatSlab {
			uint32_t lane = 0, type = 0, idx = 0;
			bool hasDur = false;
			size_t start = 0, payload = 0, count = 0;
			double firstPos = 0.0, lastPos = 0.0;
		};
		struct FlatLayoutBuilder {
			struct Slab {
				uint32_t lane = 0, type = 0, idx = 0;
				bool hasDur = false;
				size_t count = 0, start = 0, payload = 0, cursor = 0;
				std::vector<double> raw;
			};
			struct KeyPair { size_t noDur = SIZE_MAX, dur = SIZE_MAX; };
			struct FastKeySlot { uint64_t key = UINT64_MAX; size_t slot[2] = { SIZE_MAX, SIZE_MAX }; };
			FastKeySlot fast[256];
			std::unordered_map<uint64_t, KeyPair> map;
			std::vector<Slab> slabs;
			std::vector<std::pair<uint32_t, uint32_t>> edges;
			std::unordered_set<uint64_t> edgeSet;
			bool edgeOverflow = false;
			ChartRawVec<double> out;
			bool runMode = false, orderOk = true, hasAnyDur = false, haveWrite = false;
			bool havePrev = false;
			double prevPos = 0.0;
			size_t prevSlab = 0, writeRun = 0, total = 0, written = 0;
			static uint64_t kindKey(uint32_t idx, uint32_t type, uint32_t lane) {
				return ((uint64_t)idx << 32u) | ((uint64_t)(type & 0xFFFFFFu) << 8u)
					| (uint64_t)(lane & 0xFFu);
			}
			static bool durPresent(double d) { return d > 0.0; }
			void beginCount(bool run) {
				for (FastKeySlot& f : fast) { f.key = UINT64_MAX; f.slot[0] = f.slot[1] = SIZE_MAX; }
				map.clear();
				slabs.clear();
				edges.clear();
				edgeSet.clear();
				edgeOverflow = false;
				out.clear();
				runMode = run;
				orderOk = true;
				hasAnyDur = false;
				havePrev = haveWrite = false;
				prevPos = 0.0;
				prevSlab = writeRun = total = written = 0;
			}
			void addTieEdge(size_t from, size_t to) {
				if (from == to || edgeOverflow) return;
				if (from > 0xFFFFFFFFu || to > 0xFFFFFFFFu) { edgeOverflow = true; return; }
				const uint64_t key = ((uint64_t)from << 32u) | (uint64_t)to;
				if (!edgeSet.insert(key).second) return;
				if (edges.size() >= 4096u) { edgeOverflow = true; return; }
				edges.emplace_back((uint32_t)from, (uint32_t)to);
			}
			bool orderSlabsTopologically() {
				if (edgeOverflow) return false;
				const size_t S = slabs.size();
				if (S > 0xFFFFFFFFu) return false;
				try {
					std::vector<std::vector<uint32_t>> adj(S);
					std::vector<uint32_t> indeg(S, 0u);
					for (const auto& e : edges) {
						if (e.first >= S || e.second >= S) return false;
						adj[e.first].push_back(e.second);
						++indeg[e.second];
					}
					std::vector<uint32_t> order;
					order.reserve(S);
					std::vector<uint32_t> ready;
					ready.reserve(S);
					for (size_t s = 0; s < S; ++s)
						if (indeg[s] == 0u) ready.push_back((uint32_t)s);
					while (!ready.empty()) {
						const uint32_t pick = ready.back();
						ready.pop_back();
						order.push_back(pick);
						for (uint32_t v : adj[pick]) {
							if (--indeg[v] == 0u) ready.push_back(v);
						}
					}
					if (order.size() != S) return false;
					std::vector<Slab> sorted;
					sorted.reserve(S);
					for (uint32_t s : order) sorted.push_back(slabs[s]);
					slabs.swap(sorted);
					map.clear();
					for (size_t k = 0; k < slabs.size(); ++k) {
						auto it = map.find(kindKey(slabs[k].idx, slabs[k].type, slabs[k].lane));
						if (it == map.end()) it = map.emplace(kindKey(slabs[k].idx, slabs[k].type, slabs[k].lane), KeyPair{}).first;
						if (slabs[k].hasDur) it->second.dur = k;
						else it->second.noDur = k;
					}
					return true;
				} catch (...) { return false; }
			}
			bool addCount(double pos, double dur, uint32_t idx, uint32_t type, uint32_t lane) {
				if (!std::isfinite(pos) || !std::isfinite(dur) || dur < 0.0
						|| type > 0xFFFFFFu || lane > 0xFFu) return false;
				if (havePrev && pos < prevPos) return false;
				const bool hasDur = durPresent(dur);
				if (hasDur) hasAnyDur = true;
				size_t si = SIZE_MAX;
				if (runMode) {
					if (slabs.empty() || slabs.back().lane != lane || slabs.back().type != type
							|| slabs.back().idx != idx || slabs.back().hasDur != hasDur) {
						Slab s;
						s.lane = lane; s.type = type; s.idx = idx; s.hasDur = hasDur;
						slabs.push_back(s);
					}
					si = slabs.size() - 1u;
				} else {
					const uint64_t key = kindKey(idx, type, lane);
					auto it = map.find(key);
					if (it == map.end()) {
						KeyPair kp;
						it = map.emplace(key, kp).first;
					}
					size_t& slot = hasDur ? it->second.dur : it->second.noDur;
					if (slot == SIZE_MAX) {
						Slab s;
						s.lane = lane; s.type = type; s.idx = idx; s.hasDur = hasDur;
						slabs.push_back(s);
						slot = slabs.size() - 1u;
					}
					si = slot;
					if (havePrev && pos == prevPos) {
						if (si < prevSlab) orderOk = false;
						addTieEdge(prevSlab, si);
					}
				}
				++slabs[si].count;
				++total;
				prevPos = pos;
				prevSlab = si;
				havePrev = true;
				return true;
			}
			void beginCapture() {
				beginCount(false);
			}
			bool addCapture(double pos, double dur, uint32_t idx, uint32_t type, uint32_t lane) {
				if (havePrev && pos < prevPos) return false;
				const bool hasDur = durPresent(dur);
				if (hasDur) hasAnyDur = true;
				const uint64_t key = kindKey(idx, type, lane);
				const size_t di = hasDur ? 1u : 0u;
				FastKeySlot& fk = fast[(size_t)((key * 0x9E3779B97F4A7C15ull) >> 56u) & 255u];
				size_t si = fk.key == key ? fk.slot[di] : SIZE_MAX;
				if (si == SIZE_MAX) {
					auto it = map.find(key);
					if (it == map.end()) it = map.emplace(key, KeyPair{}).first;
					size_t& slot = hasDur ? it->second.dur : it->second.noDur;
					if (slot == SIZE_MAX) {
						Slab s;
						s.lane = lane; s.type = type; s.idx = idx; s.hasDur = hasDur;
						slabs.push_back(std::move(s));
						slot = slabs.size() - 1u;
					}
					si = slot;
					fk.key = key;
					fk.slot[0] = it->second.noDur;
					fk.slot[1] = it->second.dur;
				}
				if (havePrev && pos == prevPos) {
					if (si < prevSlab) orderOk = false;
					addTieEdge(prevSlab, si);
				}
				Slab& s = slabs[si];
				if (hasDur) {
					s.raw.push_back(flatFlipSign(pos));
					s.raw.push_back(dur);
				} else {
					s.raw.push_back(pos);
				}
				++s.count;
				++total;
				prevPos = pos;
				prevSlab = si;
				havePrev = true;
				return true;
			}
			bool finishCapture() {
				if (!orderOk && !orderSlabsTopologically()) return false;
				if (!layout()) return false;
				for (const Slab& s : slabs) {
					const size_t stride = s.hasDur ? 2u : 1u;
					if (s.raw.size() != s.count * stride) return false;
					if (!s.raw.empty())
						std::memcpy(out.data() + s.payload, s.raw.data(),
							s.raw.size() * sizeof(double));
				}
				return true;
			}
			bool layout() {
				if (total > kFlatPayloadMask) return false;
				const size_t S = slabs.size();
				if ((uint64_t)S > (kFlatPayloadMask >> 2)) return false;
				if (S > (SIZE_MAX - kFlatHeaderElems) / 2u) return false;
				size_t scan = kFlatHeaderElems + S * 2u;
				size_t sum = 0;
				for (Slab& s : slabs) {
					if (s.count > SIZE_MAX - sum) return false;
					sum += s.count;
					const size_t stride = s.hasDur ? 2u : 1u;
					const size_t cmd = (s.lane ? 4u : 0u) + (s.type ? 3u : 0u)
						+ (s.idx ? 2u : 0u);
					if (scan > SIZE_MAX - cmd) return false;
					s.start = scan;
					s.payload = scan + cmd;
					if (s.count > (SIZE_MAX - s.payload) / stride) return false;
					scan = s.payload + s.count * stride;
				}
				if (sum != total || scan > kFlatPayloadMask
						|| scan > SIZE_MAX / sizeof(double)) return false;
				try { out.resize(scan); } catch (...) { return false; }
				const uint32_t flags = (hasAnyDur ? kFlatFlagAnyDur : 0u)
					| (runMode ? kFlatFlagRunOrder : 0u);
				fillFlatHeader(out.data(), total, (uint64_t)S, flags, kFlatHeaderElems);
				const double inf = std::numeric_limits<double>::infinity();
				for (size_t k = 0; k < S; ++k) {
					Slab& s = slabs[k];
					size_t p = s.start;
					if (s.lane) {
						out[p] = noteSoaDouble(kNoteSoaTagLaneInc | (uint64_t)s.lane);
						out[p + 1] = flatFillerNaN();
						out[p + 2] = flatFillerNaN();
						out[p + 3] = inf;
						p += 4;
					}
					if (s.type) {
						out[p] = noteSoaDouble(kNoteSoaTagTypeInc | (uint64_t)s.type);
						out[p + 1] = flatFillerNaN();
						out[p + 2] = inf;
						p += 3;
					}
					if (s.idx) {
						out[p] = noteSoaDouble(kNoteSoaTagIndexInc | (uint64_t)s.idx);
						out[p + 1] = inf;
						p += 2;
					}
					if (p != s.payload) return false;
					out[kFlatHeaderElems + 2u * k] = flatDirEntry((uint64_t)s.start);
					out[kFlatHeaderElems + 2u * k + 1u] =
						flatDirEntry(((uint64_t)s.count << 1) | (s.hasDur ? 1ull : 0ull));
					s.cursor = 0;
				}
				return true;
			}
			bool beginWrite() {
				for (Slab& s : slabs) s.cursor = 0;
				writeRun = 0;
				written = 0;
				haveWrite = false;
				return true;
			}
			bool addWrite(double pos, double dur, uint32_t idx, uint32_t type, uint32_t lane) {
				if (!std::isfinite(pos) || !std::isfinite(dur) || dur < 0.0
						|| type > 0xFFFFFFu || lane > 0xFFu) return false;
				if (slabs.empty()) return false;
				const bool hasDur = durPresent(dur);
				size_t si = SIZE_MAX;
				if (runMode) {
					if (!haveWrite) {
						haveWrite = true;
						writeRun = 0;
					} else if (slabs[writeRun].lane != lane || slabs[writeRun].type != type
							|| slabs[writeRun].idx != idx || slabs[writeRun].hasDur != hasDur) {
						++writeRun;
					}
					if (writeRun >= slabs.size()) return false;
					const Slab& s = slabs[writeRun];
					if (s.lane != lane || s.type != type || s.idx != idx || s.hasDur != hasDur)
						return false;
					si = writeRun;
				} else {
					auto it = map.find(kindKey(idx, type, lane));
					if (it == map.end()) return false;
					si = hasDur ? it->second.dur : it->second.noDur;
					if (si == SIZE_MAX || si >= slabs.size()) return false;
					const Slab& s = slabs[si];
					if (s.lane != lane || s.type != type || s.idx != idx || s.hasDur != hasDur)
						return false;
				}
				Slab& s = slabs[si];
				if (s.cursor >= s.count) return false;
				const size_t j = s.cursor++;
				if (s.hasDur) {
					out[s.payload + 2u * j] = flatFlipSign(pos);
					out[s.payload + 2u * j + 1u] = dur;
				} else {
					out[s.payload + j] = pos;
				}
				++written;
				return true;
			}
			bool finishWrite() const {
				if (written != total) return false;
				for (const Slab& s : slabs)
					if (s.cursor != s.count) return false;
				return true;
			}
		};
		struct FlatCand { double v; size_t w; };
		struct FlatScanCand { size_t si = 0, i = 0; };
		struct FlatScratch {
			std::vector<FlatSlab> slabs;
			std::vector<size_t> lo, hi, less, eq, cur, scanCur;
			std::vector<FlatCand> cand;
			std::vector<FlatScanCand> flatScanSlabs;
			FlatHeaderInfo parsedHeader{};
			bool parsedValid = false;
			const void* cacheOwner = nullptr;
			const double* cacheData = nullptr;
			uint64_t cacheStamp = 0;
			size_t cacheElems = 0, cacheLive = 0, cacheRank = 0;
			ChartNote cacheNote{};
			bool cacheValid = false;
			bool lbValid[4] = { false, false, false, false };
			bool ubValid[4] = { false, false, false, false };
			double lbTarget[4] = {};
			double ubTarget[4] = {};
			size_t lbRank[4] = {};
			size_t ubRank[4] = {};
			uint8_t lbNext = 0, ubNext = 0;
			std::vector<size_t> mcCur;
			size_t mcCount = 0;
			bool mcValid = false;
		};
		static FlatScratch& flatScratch() {
			static thread_local FlatScratch scratch;
			return scratch;
		}
		bool flatParseHeader(const double* a, size_t elems, FlatHeaderInfo& h) const {
			if (!a || elems < kFlatHeaderElems) return false;
			const double inf = std::numeric_limits<double>::infinity();
			if ((noteSoaBits(a[0]) & kNoteSoaTagMask) != kNoteSoaTagLaneInc) return false;
			if (!std::isnan(a[1]) || !std::isnan(a[2]) || a[3] != inf) return false;
			if ((noteSoaBits(a[4]) & kNoteSoaTagMask) != kNoteSoaTagTypeInc) return false;
			if (!std::isnan(a[5]) || a[6] != inf) return false;
			if ((noteSoaBits(a[7]) & kNoteSoaTagMask) != kNoteSoaTagIndexInc) return false;
			if (a[8] != inf) return false;
			for (size_t i = 9; i < 13; ++i) {
				if ((noteSoaBits(a[i]) & kNoteSoaTagMask) != kNoteSoaTagFlatMeta
						|| !std::isnan(a[i])) return false;
			}
			if (a[13] != inf) return false;
			const uint64_t total = noteSoaBits(a[9]) & kFlatPayloadMask;
			const uint64_t sf = noteSoaBits(a[10]) & kFlatPayloadMask;
			const uint64_t ver = noteSoaBits(a[11]) & kFlatPayloadMask;
			const uint64_t dir = noteSoaBits(a[12]) & kFlatPayloadMask;
			if (ver != kFlatFormatVersion || dir != kFlatHeaderElems) return false;
			if (total > (uint64_t)SIZE_MAX) return false;
			const uint64_t slabCount = sf >> 2u;
			if (slabCount > (uint64_t)SIZE_MAX) return false;
			if ((uint64_t)dir > elems) return false;
			if (slabCount > ((uint64_t)elems - dir) / 2ull) return false;
			h.totalNotes = (size_t)total;
			h.slabCount = (size_t)slabCount;
			h.dirStart = (size_t)dir;
			h.flags = (uint32_t)(sf & 3u);
			return true;
		}
		bool flatReadSlab(const FlatHeaderInfo& h, size_t k, size_t elems, FlatSlab& s) const {
			if (k >= h.slabCount) return false;
			const size_t d = h.dirStart + 2u * k;
			if (d + 1u >= elems || d + 1u < d) return false;
			const uint64_t d0 = noteSoaBits(flat[d]);
			const uint64_t d1 = noteSoaBits(flat[d + 1u]);
			if ((d0 & kNoteSoaTagMask) != kNoteSoaTagFlatDir
					|| (d1 & kNoteSoaTagMask) != kNoteSoaTagFlatDir) return false;
			const uint64_t start = d0 & kFlatPayloadMask;
			const uint64_t cd = d1 & kFlatPayloadMask;
			if (start > elems) return false;
			s.start = (size_t)start;
			s.hasDur = (cd & 1u) != 0u;
			s.count = (size_t)(cd >> 1u);
			if ((uint64_t)s.count != (cd >> 1u)) return false;
			const double inf = std::numeric_limits<double>::infinity();
			size_t pos = s.start;
			uint32_t lane = 0, type = 0, idx = 0;
			while (pos < elems) {
				const uint64_t b = noteSoaBits(flat[pos]);
				const uint64_t tag = b & kNoteSoaTagMask;
				if (tag == kNoteSoaTagLaneInc) {
					if (pos > elems - 4u) return false;
					if (!std::isnan(flat[pos + 1u]) || !std::isnan(flat[pos + 2u])
							|| flat[pos + 3u] != inf) return false;
					lane = (uint32_t)b & 0xFFFFFFFFu;
					pos += 4u;
					continue;
				}
				if (tag == kNoteSoaTagTypeInc) {
					if (pos > elems - 3u) return false;
					if (!std::isnan(flat[pos + 1u]) || flat[pos + 2u] != inf) return false;
					type = (uint32_t)b & 0xFFFFFFu;
					pos += 3u;
					continue;
				}
				if (tag == kNoteSoaTagIndexInc) {
					if (pos > elems - 2u) return false;
					if (flat[pos + 1u] != inf) return false;
					idx = (uint32_t)b;
					pos += 2u;
					continue;
				}
				break;
			}
			if (lane > 0xFFu) return false;
			const size_t stride = s.hasDur ? 2u : 1u;
			if (s.count > (elems - pos) / stride) return false;
							s.payload = pos;
				s.lane = lane;
				s.type = type;
				s.idx = idx;
				if (s.count > 0) {
					const double p0 = s.hasDur ? flatUnflipPos(flat[pos]) : flat[pos];
					const size_t last = s.payload + (s.count - 1u) * stride;
					const double p1 = s.hasDur ? flatUnflipPos(flat[last]) : flat[last];
					if (!std::isfinite(p0) || !std::isfinite(p1) || p0 > p1) return false;
					s.firstPos = p0;
					s.lastPos = p1;
				}
				return true;
		}
		bool flatFillScratch(FlatScratch& w, FlatHeaderInfo& h) const {
			if (w.parsedValid && w.cacheOwner == (const void*)this
					&& w.cacheStamp == flatStamp && w.cacheData == flat.data()
					&& w.cacheElems == flat.size()) {
				h = w.parsedHeader;
				return true;
			}
			if (!flatParseHeader(flat.data(), flat.size(), h)) return false;
			try { w.slabs.resize(h.slabCount); } catch (...) { return false; }
			size_t sum = 0;
			for (size_t k = 0; k < h.slabCount; ++k) {
				if (!flatReadSlab(h, k, flat.size(), w.slabs[k])) return false;
				if (w.slabs[k].count > SIZE_MAX - sum) return false;
				sum += w.slabs[k].count;
			}
			if (sum != h.totalNotes) return false;
			w.parsedHeader = h;
			w.parsedValid = true;
			w.cacheValid = false;
			w.mcValid = false;
			for (int q = 0; q < 4; ++q) { w.lbValid[q] = false; w.ubValid[q] = false; }
			w.cacheOwner = (const void*)this;
			w.cacheStamp = flatStamp;
			w.cacheData = flat.data();
			w.cacheElems = flat.size();
			return true;
		}
		double flatSlabPos(const FlatSlab& s, size_t i) const {
			if (s.hasDur) return flatUnflipPos(flat[s.payload + 2u * i]);
			return flat[s.payload + i];
		}
		ChartNote flatSlabNote(const FlatSlab& s, size_t i) const {
			ChartNote n;
			n.pos = flatSlabPos(s, i);
			n.dur = s.hasDur ? flat[s.payload + 2u * i + 1u] : 0.0;
			n.idx = s.idx;
			n.kindLo = ((s.type & 0xFFFFFFu) << 8) | (s.lane & 0xFFu);
			return n;
		}
		size_t flatBoundSlab(const FlatSlab& s, size_t lo, size_t hi,
				double target, bool upper) const {
			while (lo < hi) {
				const size_t mid = lo + (hi - lo) / 2u;
				const double p = flatSlabPos(s, mid);
				if (upper ? (p <= target) : (p < target)) lo = mid + 1u;
				else hi = mid;
			}
			return lo;
		}
		size_t flatSlabLowerPos(const FlatSlab& s, double p) const {
			if (s.count == 0) return 0;
			if (p <= s.firstPos) return 0;
			if (p > s.lastPos) return s.count;
			return flatBoundSlab(s, 0, s.count, p, false);
		}
		size_t flatSlabUpperPos(const FlatSlab& s, double p) const {
			if (s.count == 0) return 0;
			if (p < s.firstPos) return 0;
			if (p >= s.lastPos) return s.count;
			return flatBoundSlab(s, 0, s.count, p, true);
		}
		size_t flatRankOfNote(FlatScratch& w, size_t si, size_t idx) const {
			const FlatSlab& s = w.slabs[si];
			const double p = flatSlabPos(s, idx);
			size_t rank = idx;
			const size_t S = w.slabs.size();
			for (size_t t = 0; t < si; ++t)
				rank += flatSlabUpperPos(w.slabs[t], p);
			for (size_t t = si + 1u; t < S; ++t)
				rank += flatSlabLowerPos(w.slabs[t], p);
			return rank;
		}
		size_t flatBound(double target, bool upper) const {
			FlatScratch& w = flatScratch();
			FlatHeaderInfo h;
			if (!flatFillScratch(w, h)) return upper ? liveCount : 0;
			const bool keyOk = w.cacheOwner == (const void*)this && w.cacheStamp == flatStamp
				&& w.cacheData == flat.data() && w.cacheElems == flat.size();
			if (keyOk) {
				if (!upper) {
					for (int q = 0; q < 4; ++q)
						if (w.lbValid[q] && w.lbTarget[q] == target) return w.lbRank[q];
				} else {
					for (int q = 0; q < 4; ++q)
						if (w.ubValid[q] && w.ubTarget[q] == target) return w.ubRank[q];
				}
			}
			size_t total = 0;
			for (size_t k = 0; k < h.slabCount; ++k) {
				const FlatSlab& s = w.slabs[k];
				if (s.count == 0) continue;
				size_t b = 0;
				if (!upper) {
					if (target <= s.firstPos) b = 0;
					else if (target > s.lastPos) b = s.count;
					else b = flatBoundSlab(s, 0, s.count, target, false);
				} else {
					if (target < s.firstPos) b = 0;
					else if (target >= s.lastPos) b = s.count;
					else b = flatBoundSlab(s, 0, s.count, target, true);
				}
				if (b > SIZE_MAX - total) return upper ? liveCount : 0;
				total += b;
			}
			if (keyOk) {
				if (!upper) {
					const uint8_t q = w.lbNext;
					w.lbNext = (uint8_t)((q + 1u) & 3u);
					w.lbValid[q] = true; w.lbTarget[q] = target; w.lbRank[q] = total;
				} else {
					const uint8_t q = w.ubNext;
					w.ubNext = (uint8_t)((q + 1u) & 3u);
					w.ubValid[q] = true; w.ubTarget[q] = target; w.ubRank[q] = total;
				}
			}
			return total;
		}
		size_t flatLowerBound(double target) const { return flatBound(target, false); }
		size_t flatUpperBound(double target) const { return flatBound(target, true); }
		bool flatSelectWork(FlatScratch& w, size_t r, size_t& slabOut, size_t& idxOut,
				double& posOut) const {
			const size_t S = w.slabs.size();
			size_t total = 0;
			for (const FlatSlab& s : w.slabs) {
				if (s.count > SIZE_MAX - total) return false;
				total += s.count;
			}
			if (r >= total) return false;
			if (S == 1) {
				if (w.slabs[0].count == 0) return false;
				slabOut = 0;
				idxOut = r;
				posOut = flatSlabPos(w.slabs[0], r);
				return true;
			}
			try {
				w.lo.assign(S, 0);
				w.hi.resize(S);
				w.less.resize(S);
				w.eq.resize(S);
			} catch (...) { return false; }
			for (size_t s = 0; s < S; ++s) w.hi[s] = w.slabs[s].count;
			size_t k = r;
			for (int guard = 0; guard < 256; ++guard) {
				size_t active = 0, only = 0;
				for (size_t s = 0; s < S; ++s) {
					if (w.hi[s] > w.lo[s]) { ++active; only = s; }
				}
				if (active == 0) return false;
				if (active == 1) {
					const size_t idx = w.lo[only] + k;
					if (idx >= w.hi[only]) return false;
					slabOut = only;
					idxOut = idx;
					posOut = flatSlabPos(w.slabs[only], idx);
					return true;
				}
				w.cand.clear();
				uint64_t totalW = 0;
				for (size_t s = 0; s < S; ++s) {
					const size_t len = w.hi[s] - w.lo[s];
					if (!len) continue;
					const double v = flatSlabPos(w.slabs[s], w.lo[s] + len / 2u);
					size_t at = w.cand.size();
					w.cand.push_back(FlatCand{ v, len });
					while (at > 0 && w.cand[at - 1u].v > v) {
						w.cand[at] = w.cand[at - 1u];
						--at;
					}
					w.cand[at] = FlatCand{ v, len };
					totalW += (uint64_t)len;
				}
				double pivot = w.cand.back().v;
				uint64_t acc = 0;
				for (const FlatCand& c : w.cand) {
					acc += c.w;
					if (acc * 2ull >= totalW) { pivot = c.v; break; }
				}
				size_t totalLess = 0, totalLeq = 0;
				for (size_t s = 0; s < S; ++s) {
					const size_t a = flatBoundSlab(w.slabs[s], w.lo[s], w.hi[s], pivot, false);
					const size_t b = flatBoundSlab(w.slabs[s], w.lo[s], w.hi[s], pivot, true);
					w.less[s] = a - w.lo[s];
					w.eq[s] = b - a;
					totalLess += w.less[s];
					totalLeq += b - w.lo[s];
				}
				if (k < totalLess) {
					for (size_t s = 0; s < S; ++s) w.hi[s] = w.lo[s] + w.less[s];
				} else if (k >= totalLeq) {
					k -= totalLeq;
					for (size_t s = 0; s < S; ++s) w.lo[s] += w.less[s] + w.eq[s];
				} else {
					size_t off = k - totalLess;
					for (size_t s = 0; s < S; ++s) {
						if (off < w.eq[s]) {
							const size_t idx = w.lo[s] + w.less[s] + off;
							slabOut = s;
							idxOut = idx;
							posOut = flatSlabPos(w.slabs[s], idx);
							return true;
						}
						off -= w.eq[s];
					}
					return false;
				}
			}
			return false;
		}
		bool flatMakeCursorRaw(FlatScratch& w, size_t count) const {
			const size_t S = w.slabs.size();
			size_t total = 0;
			for (const FlatSlab& s : w.slabs) {
				if (s.count > SIZE_MAX - total) return false;
				total += s.count;
			}
			w.cur.assign(S, 0);
			if (count == 0) return true;
			if (count > total) return false;
			if (count == total) {
				for (size_t s = 0; s < S; ++s) w.cur[s] = w.slabs[s].count;
				return true;
			}
			if (S == 1) { w.cur[0] = count; return true; }
			size_t si = 0, idx = 0;
			double p = 0.0;
			if (!flatSelectWork(w, count, si, idx, p)) return false;
			size_t totalLess = 0;
			for (size_t s = 0; s < S; ++s) {
				const size_t a = flatBoundSlab(w.slabs[s], 0, w.slabs[s].count, p, false);
				const size_t b = flatBoundSlab(w.slabs[s], 0, w.slabs[s].count, p, true);
				w.less[s] = a;
				w.eq[s] = b - a;
				totalLess += a;
			}
			if (count < totalLess) return false;
			size_t rem = count - totalLess;
			for (size_t s = 0; s < S; ++s) {
				const size_t take = std::min(w.eq[s], rem);
				w.cur[s] = w.less[s] + take;
				rem -= take;
			}
			return rem == 0;
		}
		bool flatCursorNextCur(FlatScratch& w, std::vector<size_t>& cur,
				size_t& slabOut, size_t& idxOut) const {
			size_t best = SIZE_MAX;
			double bestPos = 0.0;
			for (size_t s = 0; s < w.slabs.size(); ++s) {
				if (cur[s] >= w.slabs[s].count) continue;
				const double p = flatSlabPos(w.slabs[s], cur[s]);
				if (best == SIZE_MAX || p < bestPos) { best = s; bestPos = p; }
			}
			if (best == SIZE_MAX) return false;
			slabOut = best;
			idxOut = cur[best]++;
			return true;
		}
		bool flatCursorPrevCur(FlatScratch& w, std::vector<size_t>& cur,
				size_t& slabOut, size_t& idxOut) const {
			size_t best = SIZE_MAX;
			double bestPos = 0.0;
			for (size_t s = 0; s < w.slabs.size(); ++s) {
				if (cur[s] == 0) continue;
				const size_t idx = cur[s] - 1u;
				const double p = flatSlabPos(w.slabs[s], idx);
				if (best == SIZE_MAX || p > bestPos || (p == bestPos && s > best)) {
					best = s;
					bestPos = p;
				}
			}
			if (best == SIZE_MAX) return false;
			--cur[best];
			slabOut = best;
			idxOut = cur[best];
			return true;
		}
		bool flatCursorNext(FlatScratch& w, size_t& slabOut, size_t& idxOut) const {
			return flatCursorNextCur(w, w.cur, slabOut, idxOut);
		}
		bool flatCursorPrev(FlatScratch& w, size_t& slabOut, size_t& idxOut) const {
			return flatCursorPrevCur(w, w.cur, slabOut, idxOut);
		}
		bool flatGetPrefixCur(FlatScratch& w, size_t count, std::vector<size_t>& into) const {
			if (w.mcValid && w.cacheOwner == (const void*)this
					&& w.cacheStamp == flatStamp && w.cacheData == flat.data()
					&& w.cacheElems == flat.size() && w.mcCount == count) {
				try { into = w.mcCur; } catch (...) { return false; }
				return true;
			}
			w.cacheValid = false;
			if (!flatMakeCursorRaw(w, count)) return false;
			try {
				w.mcCur = w.cur;
				w.mcCount = count;
				w.mcValid = true;
				into = w.cur;
			} catch (...) { w.mcValid = false; return false; }
			return true;
		}
		bool flatMakeCursor(FlatScratch& w, size_t count) const {
			w.cacheValid = false;
			return flatGetPrefixCur(w, count, w.cur);
		}
		bool flatMakeScanCursor(FlatScratch& w, size_t count) const {
			return flatGetPrefixCur(w, count, w.scanCur);
		}
		bool flatScanCursorNext(FlatScratch& w, size_t& slabOut, size_t& idxOut) const {
			return flatCursorNextCur(w, w.scanCur, slabOut, idxOut);
		}
		bool flatScanCursorPrev(FlatScratch& w, size_t& slabOut, size_t& idxOut) const {
			return flatCursorPrevCur(w, w.scanCur, slabOut, idxOut);
		}
		bool flatFillPacked(size_t rankStart, size_t count, bool includeDuration,
				double* dst) const {
			if (count == 0) return true;
			if (rankStart > liveCount || count > liveCount - rankStart) return false;
			FlatScratch& w = flatScratch();
			FlatHeaderInfo h;
			if (!flatFillScratch(w, h)) return false;
			if (!flatMakeCursor(w, rankStart)) return false;
			if (w.slabs.size() == 1u) {
				const FlatSlab& s = w.slabs[0];
				const uint64_t kind = ((uint64_t)s.idx << 32)
					| ((uint64_t)(s.type & 0xFFFFFFu) << 8)
					| (uint64_t)(s.lane & 0xFFu);
				double kd = 0.0;
				std::memcpy(&kd, &kind, 8);
				const double* src = flat.data() + s.payload;
				for (size_t k = 0; k < count; ++k) {
					const size_t idx = rankStart + k;
					const size_t off = k * 3u;
					if (s.hasDur) {
						dst[off] = flatUnflipPos(src[2u * idx]);
						dst[off + 1u] = includeDuration ? src[2u * idx + 1u] : 0.0;
					} else {
						dst[off] = src[idx];
						dst[off + 1u] = 0.0;
					}
					dst[off + 2u] = kd;
				}
				return true;
			}
			for (size_t k = 0; k < count; ++k) {
				size_t si = 0, idx = 0;
				if (!flatCursorNext(w, si, idx)) return false;
				const FlatSlab& s = w.slabs[si];
				const size_t off = k * 3u;
				dst[off] = flatSlabPos(s, idx);
				dst[off + 1u] = (includeDuration && s.hasDur)
					? flat[s.payload + 2u * idx + 1u] : 0.0;
				const uint64_t kind = ((uint64_t)s.idx << 32)
					| ((uint64_t)(s.type & 0xFFFFFFu) << 8)
					| (uint64_t)(s.lane & 0xFFu);
				double kd = 0.0;
				std::memcpy(&kd, &kind, 8);
				dst[off + 2u] = kd;
			}
			return true;
		}
		ChartNote flatNoteAtRank(size_t r) const {
			FlatScratch& w = flatScratch();
			if (w.parsedValid && w.cacheOwner == (const void*)this
					&& w.cacheStamp == flatStamp && w.cacheData == flat.data()
					&& w.cacheElems == flat.size() && w.cacheValid
					&& w.cacheLive == liveCount && r < liveCount
					&& r < w.parsedHeader.totalNotes) {
				if (r == w.cacheRank) return w.cacheNote;
				if (r == w.cacheRank + 1u) {
					size_t si = 0, idx = 0;
					if (!flatCursorNext(w, si, idx)) return ChartNote{ 0, 0, 0, 0 };
					w.cacheRank = r;
					w.cacheNote = flatSlabNote(w.slabs[si], idx);
					return w.cacheNote;
				}
				if (r + 1u == w.cacheRank) {
					size_t si = 0, idx = 0, si2 = 0, idx2 = 0;
					if (!flatCursorPrev(w, si, idx)) return ChartNote{ 0, 0, 0, 0 };
					if (!flatCursorNext(w, si2, idx2)) return ChartNote{ 0, 0, 0, 0 };
					w.cacheRank = r;
					w.cacheNote = flatSlabNote(w.slabs[si2], idx2);
					return w.cacheNote;
				}
			}
			FlatHeaderInfo h;
			if (!flatFillScratch(w, h) || r >= h.totalNotes || r >= liveCount)
				return ChartNote{ 0, 0, 0, 0 };
			const bool cached = w.cacheValid && w.cacheOwner == (const void*)this
				&& w.cacheStamp == flatStamp && w.cacheData == flat.data()
				&& w.cacheElems == flat.size() && w.cacheLive == liveCount;
			if (cached && r == w.cacheRank) return w.cacheNote;
			if (cached && r == w.cacheRank + 1u) {
				size_t si = 0, idx = 0;
				if (!flatCursorNext(w, si, idx)) return ChartNote{ 0, 0, 0, 0 };
				w.cacheRank = r;
				w.cacheNote = flatSlabNote(w.slabs[si], idx);
				return w.cacheNote;
			}
			if (cached && r + 1u == w.cacheRank) {
				size_t si = 0, idx = 0, si2 = 0, idx2 = 0;
				if (!flatCursorPrev(w, si, idx)) return ChartNote{ 0, 0, 0, 0 };
				if (!flatCursorNext(w, si2, idx2)) return ChartNote{ 0, 0, 0, 0 };
				w.cacheRank = r;
				w.cacheNote = flatSlabNote(w.slabs[si2], idx2);
				return w.cacheNote;
			}
			size_t si = 0, idx = 0;
			double p = 0.0;
			if (!flatSelectWork(w, r, si, idx, p)) return ChartNote{ 0, 0, 0, 0 };
			const ChartNote out = flatSlabNote(w.slabs[si], idx);
			const size_t S = w.slabs.size();
			try {
				w.cur.resize(S);
				w.less.resize(S);
				w.eq.resize(S);
			} catch (...) { return out; }
			size_t totalLess = 0;
			for (size_t s = 0; s < S; ++s) {
				const size_t a = flatBoundSlab(w.slabs[s], 0, w.slabs[s].count, out.pos, false);
				const size_t b = flatBoundSlab(w.slabs[s], 0, w.slabs[s].count, out.pos, true);
				w.less[s] = a;
				w.eq[s] = b - a;
				totalLess += a;
			}
			if (r < totalLess) return out;
			size_t rem = (r + 1u) - totalLess;
			for (size_t s = 0; s < S; ++s) {
				const size_t take = std::min(w.eq[s], rem);
				w.cur[s] = w.less[s] + take;
				rem -= take;
			}
			if (rem != 0) return out;
			w.cacheValid = true;
			w.cacheOwner = (const void*)this;
			w.cacheData = flat.data();
			w.cacheStamp = flatStamp;
			w.cacheElems = flat.size();
			w.cacheLive = liveCount;
			w.cacheRank = r;
			w.cacheNote = out;
			return out;
		}
		template <class Emit>
		bool flatEmitEdited(size_t insAt, const ChartNote* ins, size_t m,
				bool doErase, size_t eraseRank, bool doReplace, size_t replaceAt,
				const ChartNote& replaceNote, Emit&& emit) const {
			FlatScratch& w = flatScratch();
			FlatHeaderInfo h;
			if (!flatFillScratch(w, h) || h.totalNotes != liveCount) return false;
			if (!flatMakeCursor(w, 0)) return false;
			auto next = [&](ChartNote& out) -> bool {
				size_t si = 0, idx = 0;
				if (!flatCursorNext(w, si, idx)) return false;
				out = flatSlabNote(w.slabs[si], idx);
				return true;
			};
			if (ins && m > 0) {
				const size_t at = std::min(insAt, liveCount);
				ChartNote x;
				for (size_t rank = 0; rank < at; ++rank)
					if (!next(x) || !emit(x)) return false;
				for (size_t k = 0; k < m; ++k)
					if (!emit(ins[k])) return false;
				while (next(x))
					if (!emit(x)) return false;
				return true;
			}
			for (size_t rank = 0; rank < liveCount; ++rank) {
				ChartNote x;
				if (!next(x)) return false;
				if (doErase && rank == eraseRank) continue;
				if (doReplace && rank == replaceAt) x = replaceNote;
				if (!emit(x)) return false;
			}
			return true;
		}
		template <class Feed>
		static bool flatBuildFromFeed(FlatLayoutBuilder& b, Feed&& feed) {
			b.beginCount(false);
			if (!feed(b, false, false)) return false;
			if (!b.orderOk && !b.orderSlabsTopologically()) {
				b.beginCount(true);
				if (!feed(b, false, true)) return false;
			}
			if (!b.layout()) return false;
			if (!b.beginWrite()) return false;
			if (!feed(b, true, b.runMode)) return false;
			return b.finishWrite();
		}
		bool rebuildFlatEdited(size_t insAt, const ChartNote* ins, size_t m,
				bool doErase, size_t eraseRank, bool doReplace, size_t replaceAt,
				const ChartNote& replaceNote) {
			if (!flatHybrid) return false;
			if (doErase && eraseRank >= liveCount) return false;
			if (doReplace && replaceAt >= liveCount) return false;
			const size_t add = (ins && m > 0) ? m : 0u;
			if (add > SIZE_MAX - liveCount) return false;
			const size_t newCount = liveCount + add - (doErase ? 1u : 0u);
			if ((uint64_t)newCount > kFlatPayloadMask) return false;
			try {
				FlatLayoutBuilder builder;
				auto feed = [&](FlatLayoutBuilder& b, bool write, bool run) -> bool {
					(void)run;
					return flatEmitEdited(insAt, ins, m, doErase, eraseRank,
						doReplace, replaceAt, replaceNote,
						[&](const ChartNote& cn) -> bool {
							const uint32_t lane = chart_laneOf(cn) & 0xFFu;
							const uint32_t type = chart_typeOf(cn) & 0xFFFFFFu;
							return write
								? b.addWrite(cn.pos, cn.dur, cn.idx, type, lane)
								: b.addCount(cn.pos, cn.dur, cn.idx, type, lane);
						});
				};
				if (!flatBuildFromFeed(builder, feed)) return false;
				flat.swap(builder.out);
				liveCount = newCount;
				flatHybrid = true;
				++flatStamp;
				prefixDirty = true;
				return true;
			} catch (...) {
				return false;
			}
		}
		size_t flatByteCount() const { return flat.capacity() * sizeof(double); }

		Leaf qbLeaf;
		size_t qbTotal = 0;
		size_t qbTaken = 0;


		uint8_t constMask = 0;
		uint32_t constIdx = 0;
		uint32_t constType = 0;
		uint32_t constLane = 0;
		double constDur = 0.0;

		bool idxConst() const { return (constMask & 1u) != 0; }
		bool typeConst() const { return (constMask & 2u) != 0; }
		bool laneConst() const { return (constMask & 4u) != 0; }
		bool durConst() const { return (constMask & 8u) != 0; }

		size_t leafCount(const Leaf& lf) const { return lf.lazyCount ? lf.lazyCount : lf.pos.size(); }
		double leafPos(const Leaf& lf, size_t i) const { return (i == 0 && lf.lazyCount) ? lf.lazyFirstPos : lf.pos[i]; }
		double leafLastPos(const Leaf& lf) const { return lf.lazyCount ? lf.lazyLastPos : lf.pos[lf.pos.size() - 1]; }
		int64_t lazyTickAt(size_t at) const {
			return lazyTick0 + (int64_t)((uint64_t)at * (uint64_t)lazyGap);
		}
		double lazyPosAt(size_t li, size_t i) const {
			return fvc6::posOfTick(lazyTickAt(li * HLQT_LEAF_CAP + i));
		}
		double leafPosAt(size_t li, size_t i) const {
			const Leaf& lf = leaves[li];
			return lf.lazyCount ? lazyPosAt(li, i) : lf.pos[i];
		}
		size_t lazyRunIndex(size_t at) const {
			size_t lo = 0, hi = lazyRuns.size();
			while (lo < hi) {
				const size_t mid = lo + (hi - lo) / 2;
				const LazyRun& r = lazyRuns[mid];
				if (r.start + r.len <= at) lo = mid + 1;
				else hi = mid;
			}
			return lo;
		}
		double lazyDurAt(size_t at) const {
			const size_t ri = lazyRunIndex(at);
			return ri < lazyRuns.size() ? lazyRuns[ri].dur : 0.0;
		}
		ChartNote lazyNoteAt(size_t li, size_t i) const {
			const size_t at = li * HLQT_LEAF_CAP + i;
			ChartNote n;
			n.pos = fvc6::posOfTick(lazyTickAt(at));
			n.dur = lazyDurAt(at);
			n.idx = idxConst() ? constIdx : (uint32_t)lazyIdx[at];
			const uint32_t la = laneConst() ? constLane : (uint32_t)lazyLane[at];
			n.kindLo = lazyTypeKind | (la & 0xFFu);
			return n;
		}


		struct LeafPlanes {
			const uint8_t* lanes = nullptr;
			const uint32_t* idx32 = nullptr;
			const uint8_t* idx8 = nullptr;
			size_t base = 0;
			uint32_t idxAt(size_t i) const {
				return idx32 ? idx32[i] : (uint32_t)idx8[i];
			}
		};
		void leafPlanes(size_t li, LeafPlanes& p) const {
			const Leaf& lf = leaves[li];
			if (lf.lazyCount) {
				p.base = li * HLQT_LEAF_CAP;
				p.lanes = laneConst() ? nullptr : lazyLane.get() + p.base;
				p.idx32 = nullptr;
				p.idx8 = idxConst() ? nullptr : lazyIdx.get() + p.base;
			} else {
				p.base = 0;
				p.lanes = laneConst() ? nullptr : lf.lane.data();
				p.idx32 = idxConst() ? nullptr : lf.idx.data();
				p.idx8 = nullptr;
			}
		}





		static constexpr uint32_t PLANE_LANE_EQ = 0;
		static constexpr uint32_t PLANE_LANE_GE = 1;
		template <typename IdxT, class Emit>
		static bool scanPlaneForward(const uint8_t* lanes, const IdxT* idxs,
				size_t a, size_t b, size_t rankBase, uint32_t laneMode, uint8_t laneVal,
				uint32_t idxVal, Emit& emit) {
			if (!lanes && !idxs) {
				for (size_t i = a; i < b; ++i)
					if (!emit(rankBase + i)) return false;
				return true;
			}
			if (!lanes) {
				for (size_t i = a; i < b; ++i) {
					if constexpr (sizeof(IdxT) == 1) {
						if ((uint32_t)idxs[i] != idxVal) continue;
					} else {
						if (idxs[i] != idxVal) continue;
					}
					if (!emit(rankBase + i)) return false;
				}
				return true;
			}
			if (!idxs) {
				for (size_t i = a; i < b; ++i) {
					const uint8_t ln = lanes[i];
					if (laneMode == PLANE_LANE_EQ ? ln != laneVal : ln < laneVal) continue;
					if (!emit(rankBase + i)) return false;
				}
				return true;
			}
			size_t i = a;
#if defined(FVC6_HAVE_SSE2)
			if (b - a >= 16) {
				const __m128i laneVec = _mm_set1_epi8((char)laneVal);
				if constexpr (sizeof(IdxT) == 1) {
					const __m128i idxVec = _mm_set1_epi8((char)(uint8_t)idxVal);
					for (; i + 16 <= b; i += 16) {
						const __m128i lv = _mm_loadu_si128(
							reinterpret_cast<const __m128i*>(lanes + i));
						__m128i lm;
						if (laneMode == PLANE_LANE_EQ) lm = _mm_cmpeq_epi8(lv, laneVec);
						else lm = _mm_cmpeq_epi8(_mm_max_epu8(lv, laneVec), lv);
						const __m128i iv = _mm_loadu_si128(
							reinterpret_cast<const __m128i*>(idxs + i));
						const __m128i both = _mm_and_si128(lm, _mm_cmpeq_epi8(iv, idxVec));
						uint32_t mask = (uint32_t)(uint16_t)_mm_movemask_epi8(both);
						while (mask) {
							unsigned bit = 0;
#if defined(_MSC_VER)
							unsigned long bf = 0;
							_BitScanForward(&bf, (unsigned long)mask);
							bit = (unsigned)bf;
#else
							bit = (unsigned)__builtin_ctz(mask);
#endif
							if (!emit(rankBase + i + bit)) return false;
							mask &= mask - 1u;
						}
					}
				} else {
					const __m128i idxVec = _mm_set1_epi32((int)idxVal);
					for (; i + 16 <= b; i += 16) {
						const __m128i lv = _mm_loadu_si128(
							reinterpret_cast<const __m128i*>(lanes + i));
						__m128i lm;
						if (laneMode == PLANE_LANE_EQ) lm = _mm_cmpeq_epi8(lv, laneVec);
						else lm = _mm_cmpeq_epi8(_mm_max_epu8(lv, laneVec), lv);
						const uint32_t laneMask =
							(uint32_t)(uint16_t)_mm_movemask_epi8(lm);
						const uint8_t* ip = reinterpret_cast<const uint8_t*>(idxs + i);
						const __m128i c0 = _mm_cmpeq_epi32(
							_mm_loadu_si128(reinterpret_cast<const __m128i*>(ip)), idxVec);
						const __m128i c1 = _mm_cmpeq_epi32(
							_mm_loadu_si128(reinterpret_cast<const __m128i*>(ip + 16)), idxVec);
						const __m128i c2 = _mm_cmpeq_epi32(
							_mm_loadu_si128(reinterpret_cast<const __m128i*>(ip + 32)), idxVec);
						const __m128i c3 = _mm_cmpeq_epi32(
							_mm_loadu_si128(reinterpret_cast<const __m128i*>(ip + 48)), idxVec);
						uint32_t idxMask =
							(uint32_t)_mm_movemask_ps(_mm_castsi128_ps(c0))
							| ((uint32_t)_mm_movemask_ps(_mm_castsi128_ps(c1)) << 4)
							| ((uint32_t)_mm_movemask_ps(_mm_castsi128_ps(c2)) << 8)
							| ((uint32_t)_mm_movemask_ps(_mm_castsi128_ps(c3)) << 12);
						uint32_t mask = laneMask & idxMask;
						while (mask) {
							unsigned bit = 0;
#if defined(_MSC_VER)
							unsigned long bf = 0;
							_BitScanForward(&bf, (unsigned long)mask);
							bit = (unsigned)bf;
#else
							bit = (unsigned)__builtin_ctz(mask);
#endif
							if (!emit(rankBase + i + bit)) return false;
							mask &= mask - 1u;
						}
					}
				}
			}
#endif
			for (; i < b; ++i) {
				if constexpr (sizeof(IdxT) == 1) {
					if ((uint32_t)idxs[i] != idxVal) continue;
				} else {
					if (idxs[i] != idxVal) continue;
				}
				const uint8_t ln = lanes[i];
				if (laneMode == PLANE_LANE_EQ ? ln != laneVal : ln < laneVal) continue;
				if (!emit(rankBase + i)) return false;
			}
			return true;
		}
		template <typename IdxT, class Emit>
		static bool scanPlaneReverse(const uint8_t* lanes, const IdxT* idxs,
				size_t a, size_t b, size_t rankBase, uint32_t laneMode, uint8_t laneVal,
				uint32_t idxVal, Emit& emit) {
			for (size_t i = b; i-- > a; ) {
				if (idxs) {
					if constexpr (sizeof(IdxT) == 1) {
						if ((uint32_t)idxs[i] != idxVal) continue;
					} else {
						if (idxs[i] != idxVal) continue;
					}
				}
				if (lanes) {
					const uint8_t ln = lanes[i];
					if (laneMode == PLANE_LANE_EQ ? ln != laneVal : ln < laneVal) continue;
				}
				if (!emit(rankBase + i)) return false;
			}
			return true;
		}



		template <bool Reverse, class Emit>
		bool scanPlaneMatches(size_t loRank, size_t hiRank, int32_t strumlineCount,
				int32_t lane, int32_t index, Emit&& emit) const {
			if (flatHybrid) {
				if (loRank > hiRank || liveCount == 0 || lane < 0 || index < 0) return true;
				if (hiRank >= liveCount) hiRank = liveCount - 1;
				if (loRank >= liveCount) return true;
				FlatScratch& w = flatScratch();
				FlatHeaderInfo h;
				if (!flatFillScratch(w, h) || h.totalNotes != liveCount) return false;
				auto slabMatch = [&](size_t si) -> bool {
					const FlatSlab& s = w.slabs[si];
					return s.idx == (uint32_t)index
						&& (int32_t)chart_effective_lane(s.lane, strumlineCount) == lane;
				};
				const size_t span = hiRank - loRank + 1u;
				if (span > 512u) {
					if constexpr (Reverse) {
						if (!flatMakeScanCursor(w, hiRank + 1)) return false;
						for (size_t r = hiRank + 1; r-- > loRank; ) {
							size_t si = 0, idx = 0;
							if (!flatScanCursorPrev(w, si, idx)) break;
							if (slabMatch(si) && !emit(r)) return false;
						}
					} else {
						if (!flatMakeScanCursor(w, loRank)) return false;
						for (size_t r = loRank; r <= hiRank; ++r) {
							size_t si = 0, idx = 0;
							if (!flatScanCursorNext(w, si, idx)) break;
							if (slabMatch(si) && !emit(r)) return false;
						}
					}
					return true;
				}
				try {
					w.flatScanSlabs.clear();
					if constexpr (Reverse) {
						if (!flatMakeScanCursor(w, hiRank + 1)) return false;
						size_t peekSi = 0, peekIdx = 0;
						if (!flatScanCursorPrev(w, peekSi, peekIdx)) return true;
						const double pHi = flatSlabPos(w.slabs[peekSi], peekIdx);
						for (size_t si = 0; si < w.slabs.size(); ++si) {
							const FlatSlab& s = w.slabs[si];
							if (s.count == 0 || s.idx != (uint32_t)index) continue;
							if ((int32_t)chart_effective_lane(s.lane, strumlineCount) != lane) continue;
							const size_t b = flatSlabUpperPos(s, pHi);
							if (b == 0) continue;
							w.flatScanSlabs.push_back(FlatScanCand{ si, b });
						}
						for (;;) {
							size_t bestK = SIZE_MAX, bestSi = 0;
							double bestPos = 0.0;
							for (size_t k = 0; k < w.flatScanSlabs.size(); ++k) {
								const FlatScanCand& c = w.flatScanSlabs[k];
								if (c.i == 0) continue;
								const double p = flatSlabPos(w.slabs[c.si], c.i - 1u);
								if (bestK == SIZE_MAX || p > bestPos
										|| (p == bestPos && c.si > bestSi)) {
									bestK = k; bestPos = p; bestSi = c.si;
								}
							}
							if (bestK == SIZE_MAX) break;
							FlatScanCand& c = w.flatScanSlabs[bestK];
							--c.i;
							const size_t rank = flatRankOfNote(w, c.si, c.i);
							if (rank < loRank) break;
							if (rank <= hiRank && !emit(rank)) return false;
						}
					} else {
						if (!flatMakeScanCursor(w, loRank)) return false;
						size_t peekSi = 0, peekIdx = 0;
						if (!flatScanCursorNext(w, peekSi, peekIdx)) return true;
						const double pLo = flatSlabPos(w.slabs[peekSi], peekIdx);
						for (size_t si = 0; si < w.slabs.size(); ++si) {
							const FlatSlab& s = w.slabs[si];
							if (s.count == 0 || s.idx != (uint32_t)index) continue;
							if ((int32_t)chart_effective_lane(s.lane, strumlineCount) != lane) continue;
							const size_t a = flatSlabLowerPos(s, pLo);
							if (a >= s.count) continue;
							w.flatScanSlabs.push_back(FlatScanCand{ si, a });
						}
						for (;;) {
							size_t bestK = SIZE_MAX, bestSi = 0;
							double bestPos = 0.0;
							for (size_t k = 0; k < w.flatScanSlabs.size(); ++k) {
								const FlatScanCand& c = w.flatScanSlabs[k];
								if (c.i >= w.slabs[c.si].count) continue;
								const double p = flatSlabPos(w.slabs[c.si], c.i);
								if (bestK == SIZE_MAX || p < bestPos
										|| (p == bestPos && c.si < bestSi)) {
									bestK = k; bestPos = p; bestSi = c.si;
								}
							}
							if (bestK == SIZE_MAX) break;
							FlatScanCand& c = w.flatScanSlabs[bestK];
							const size_t idx = c.i++;
							const size_t rank = flatRankOfNote(w, c.si, idx);
							if (rank > hiRank) break;
							if (rank >= loRank && !emit(rank)) return false;
						}
					}
				} catch (...) {
					return false;
				}
				return true;
			}
			if (loRank > hiRank || leaves.empty()) return true;
			if (prefixDirty) hlqtRebuildPrefix();
			if (hiRank >= liveCount) hiRank = liveCount - 1;
			if (lazyFused && !idxConst() && (index < 0 || index > 255)) return true;
			bool laneAll = false, idxAll = false;
			uint32_t laneMode = PLANE_LANE_EQ;
			uint8_t laneVal = 0;
			if (laneConst()) {
				if ((int32_t)chart_effective_lane(constLane, strumlineCount) != lane)
					return true;
				laneAll = true;
			} else if (strumlineCount == 1) {
				if (lane != 0) return true;
				laneAll = true;
			} else if (strumlineCount <= 0) {
				if (lane < 0 || lane > 255) return true;
				laneVal = (uint8_t)lane;
			} else {
				if (lane < 0 || lane >= strumlineCount) return true;
				if (lane == strumlineCount - 1) {
					if (lane > 255) return true;
					laneMode = PLANE_LANE_GE;
					laneVal = (uint8_t)lane;
				} else {
					if (lane > 255) return true;
					laneVal = (uint8_t)lane;
				}
			}
			const uint32_t idxTarget = (uint32_t)index;
			if (idxConst()) {
				if ((int32_t)constIdx != index) return true;
				idxAll = true;
			}
			const bool lazyIdxOk = index >= 0 && index <= 255;
			auto scanLeaf = [&](size_t li, size_t a, size_t b, size_t start) -> bool {
				const Leaf& lf = leaves[li];
				if (lf.lazyCount) {
					if (!idxAll && !lazyIdxOk) return true;
					const size_t base = li * HLQT_LEAF_CAP;
					const uint8_t* lanes = laneAll ? nullptr : lazyLane.get() + base;
					const uint8_t* idx8 = idxAll ? nullptr : lazyIdx.get() + base;
					if constexpr (Reverse)
						return scanPlaneReverse<uint8_t>(lanes, idx8, a, b, start,
							laneMode, laneVal, idxTarget, emit);
					else
						return scanPlaneForward<uint8_t>(lanes, idx8, a, b, start,
							laneMode, laneVal, idxTarget, emit);
				}
				const uint8_t* lanes = laneAll ? nullptr : lf.lane.data();
				const uint32_t* idx32 = idxAll ? nullptr : lf.idx.data();
				if constexpr (Reverse)
					return scanPlaneReverse<uint32_t>(lanes, idx32, a, b, start,
						laneMode, laneVal, idxTarget, emit);
				else
					return scanPlaneForward<uint32_t>(lanes, idx32, a, b, start,
						laneMode, laneVal, idxTarget, emit);
			};
			if (!Reverse) {
				size_t lo = 0, hi = leaves.size();
				while (lo < hi) {
					const size_t mid = lo + (hi - lo) / 2;
					if (prefix[mid + 1] <= loRank) lo = mid + 1;
					else hi = mid;
				}
				for (size_t li = lo; li < leaves.size(); ++li) {
					const size_t start = prefix[li];
					if (start > hiRank) break;
					const size_t end = prefix[li + 1];
					if (end <= loRank) continue;
					const size_t a = loRank > start ? loRank - start : 0;
					const size_t b = (hiRank + 1 < end ? hiRank + 1 : end) - start;
					if (a >= b) continue;
					if (!scanLeaf(li, a, b, start)) return false;
				}
			} else {
				size_t lo = 0, hi = leaves.size();
				while (lo < hi) {
					const size_t mid = lo + (hi - lo) / 2;
					if (prefix[mid] <= hiRank) lo = mid + 1;
					else hi = mid;
				}
				for (size_t k = lo; k-- > 0; ) {
					const size_t li = k;
					const size_t start = prefix[li];
					const size_t end = prefix[li + 1];
					if (end <= loRank) break;
					if (start > hiRank) continue;
					const size_t a = loRank > start ? loRank - start : 0;
					const size_t b = (hiRank + 1 < end ? hiRank + 1 : end) - start;
					if (a >= b) continue;
					if (!scanLeaf(li, a, b, start)) return false;
				}
			}
			return true;
		}
		double positionAtRank(size_t r) const {
			if (flatHybrid) return r < liveCount ? flatNoteAtRank(r).pos : 0.0;
			size_t li = 0, off = 0;
			hlqtLocate(r, li, off);
			return leafPosAt(li, off);
		}
		double lastPos() const {
			if (flatHybrid) return liveCount ? flatNoteAtRank(liveCount - 1).pos : 0.0;
			return leaves.empty() ? 0.0 : leafLastPos(leaves.back());
		}
		int64_t findNoteAt(uint32_t index, uint32_t lane, double position,
				int32_t strumlineCount) const {
			if (flatHybrid) {
				if (liveCount == 0) return -1;
				const size_t start = flatLowerBound(position);
				if (start >= liveCount) return -1;
				FlatScratch& w = flatScratch();
				FlatHeaderInfo h;
				if (!flatFillScratch(w, h) || h.totalNotes != liveCount) return -1;
				if (!flatMakeCursor(w, start)) return -1;
				for (size_t r = start; r < liveCount; ++r) {
					size_t si = 0, idx = 0;
					if (!flatCursorNext(w, si, idx)) break;
					const ChartNote n = flatSlabNote(w.slabs[si], idx);
					if (n.pos != position) break;
					if (chart_effective_lane(chart_laneOf(n), strumlineCount) != lane) continue;
					if (n.idx != index) continue;
					return (int64_t)r;
				}
				return -1;
			}
			if (liveCount == 0 || leaves.empty()) return -1;
			size_t li = 0, off = 0;
			const size_t slot = lowerBoundInUnit(position, li, off);
			if (slot >= liveCount || li >= leaves.size()) return -1;
			const bool idxC = idxConst();
			const uint32_t cIdx = constIdx;
			const bool laneC = laneConst();
			const uint32_t cLane = constLane;
			size_t id = slot;
			LeafPlanes p;
			for (; li < leaves.size(); ++li, off = 0) {
				const Leaf& lf = leaves[li];
				if (lf.lazyCount) {
					const size_t cnt = lf.lazyCount;
					leafPlanes(li, p);
					for (size_t i = off; i < cnt; ++i, ++id) {
						if (lazyPosAt(li, i) != position) return -1;
						const uint32_t ln = laneC ? cLane : (uint32_t)p.lanes[i];
						if (chart_effective_lane(ln, strumlineCount) != lane) continue;
						const uint32_t idx = idxC ? cIdx : p.idxAt(i);
						if (idx != index) continue;
						return (int64_t)id;
					}
					continue;
				}
				const size_t cnt = lf.pos.size();
				leafPlanes(li, p);
				for (size_t i = off; i < cnt; ++i, ++id) {
					if (lf.pos[i] != position) return -1;
					const uint32_t ln = laneC ? cLane : (uint32_t)p.lanes[i];
					if (chart_effective_lane(ln, strumlineCount) != lane) continue;
					const uint32_t idx = idxC ? cIdx : p.idxAt(i);
					if (idx != index) continue;
					return (int64_t)id;
				}
			}
			return -1;
		}
		ChartNote leafNote(const Leaf& lf, size_t i) const {
			ChartNote n;
			n.pos = lf.pos[i];
			n.dur = durConst() ? constDur : lf.dur[i];
			n.idx = idxConst() ? constIdx : lf.idx[i];
			const uint32_t ty = typeConst() ? constType : lf.type[i];
			const uint32_t la = laneConst() ? constLane : (uint32_t)lf.lane[i];
			n.kindLo = ((ty & 0xFFFFFFu) << 8) | (la & 0xFFu);
			return n;
		}
		void leafSet(Leaf& lf, size_t i, const ChartNote& n) {
			lf.pos[i] = n.pos;
			if (!durConst()) lf.dur[i] = n.dur;
			if (!idxConst()) lf.idx[i] = n.idx;
			if (!typeConst()) lf.type[i] = chart_typeOf(n);
			if (!laneConst()) lf.lane[i] = (uint8_t)chart_laneOf(n);
		}
		void leafPush(Leaf& lf, const ChartNote& n) {
			lf.pos.push_back(n.pos);
			if (!durConst()) lf.dur.push_back(n.dur);
			if (!idxConst()) lf.idx.push_back(n.idx);
			if (!typeConst()) lf.type.push_back(chart_typeOf(n));
			if (!laneConst()) lf.lane.push_back((uint8_t)chart_laneOf(n));
		}
		void leafReserve(Leaf& lf, size_t n) {
			lf.pos.reserve(n);
			if (!durConst()) lf.dur.reserve(n);
			if (!idxConst()) lf.idx.reserve(n);
			if (!typeConst()) lf.type.reserve(n);
			if (!laneConst()) lf.lane.reserve(n);
		}
		void leafResize(Leaf& lf, size_t n) {
			lf.pos.resize(n);
			if (!durConst()) lf.dur.resize(n);
			if (!idxConst()) lf.idx.resize(n);
			if (!typeConst()) lf.type.resize(n);
			if (!laneConst()) lf.lane.resize(n);
		}
		void leafShrink(Leaf& lf) {
			lf.pos.shrink_to_fit();
			lf.dur.shrink_to_fit();
			lf.idx.shrink_to_fit();
			lf.type.shrink_to_fit();
			lf.lane.shrink_to_fit();
		}
		void leafInsert(Leaf& lf, size_t off, const ChartNote* cns, size_t m) {
			if (m == 0) return;
			const long o = (long)off;
			if (m == 1) {

				leafPush(lf, cns[0]);
				std::rotate(lf.pos.begin() + o, lf.pos.end() - 1, lf.pos.end());
				if (!durConst()) std::rotate(lf.dur.begin() + o, lf.dur.end() - 1, lf.dur.end());
				if (!idxConst()) std::rotate(lf.idx.begin() + o, lf.idx.end() - 1, lf.idx.end());
				if (!typeConst()) std::rotate(lf.type.begin() + o, lf.type.end() - 1, lf.type.end());
				if (!laneConst()) std::rotate(lf.lane.begin() + o, lf.lane.end() - 1, lf.lane.end());
				return;
			}
			std::vector<double> p;
			p.reserve(m);
			for (size_t i = 0; i < m; ++i) p.push_back(cns[i].pos);
			lf.pos.insert(lf.pos.begin() + o, p.begin(), p.end());
			if (!durConst()) {
				std::vector<double> v;
				v.reserve(m);
				for (size_t i = 0; i < m; ++i) v.push_back(cns[i].dur);
				lf.dur.insert(lf.dur.begin() + o, v.begin(), v.end());
			}
			if (!idxConst()) {
				std::vector<uint32_t> v;
				v.reserve(m);
				for (size_t i = 0; i < m; ++i) v.push_back(cns[i].idx);
				lf.idx.insert(lf.idx.begin() + o, v.begin(), v.end());
			}
			if (!typeConst()) {
				std::vector<uint32_t> v;
				v.reserve(m);
				for (size_t i = 0; i < m; ++i) v.push_back(chart_typeOf(cns[i]));
				lf.type.insert(lf.type.begin() + o, v.begin(), v.end());
			}
			if (!laneConst()) {
				std::vector<uint8_t> v;
				v.reserve(m);
				for (size_t i = 0; i < m; ++i) v.push_back((uint8_t)chart_laneOf(cns[i]));
				lf.lane.insert(lf.lane.begin() + o, v.begin(), v.end());
			}
		}
		void leafErase(Leaf& lf, size_t off) {
			const long o = (long)off;
			lf.pos.erase(lf.pos.begin() + o);
			if (!durConst()) lf.dur.erase(lf.dur.begin() + o);
			if (!idxConst()) lf.idx.erase(lf.idx.begin() + o);
			if (!typeConst()) lf.type.erase(lf.type.begin() + o);
			if (!laneConst()) lf.lane.erase(lf.lane.begin() + o);
		}
		void leafClear(Leaf& lf) {
			ChartRawVec<double>().swap(lf.pos);
			ChartRawVec<double>().swap(lf.dur);
			ChartRawVec<uint32_t>().swap(lf.idx);
			ChartRawVec<uint32_t>().swap(lf.type);
			ChartRawVec<uint8_t>().swap(lf.lane);
		}


		void computeConstants(const ChartNote* data, size_t n) {
			constMask = 0;
			if (n == 0) return;
			uint8_t mask = 0x0F;
			const ChartNote& f = data[0];
			const uint32_t fType = chart_typeOf(f);
			const uint32_t fLane = chart_laneOf(f);
			const uint64_t fDur = fvc5_dbits(f.dur);
			for (size_t i = 1; i < n && mask; ++i) {
				if (data[i].idx != f.idx) mask &= (uint8_t)~1u;
				if (chart_typeOf(data[i]) != fType) mask &= (uint8_t)~2u;
				if (chart_laneOf(data[i]) != fLane) mask &= (uint8_t)~4u;
				if (fvc5_dbits(data[i].dur) != fDur) mask &= (uint8_t)~8u;
			}
			if (mask == 0) return;
			constMask = mask;
			constIdx = f.idx;
			constType = fType;
			constLane = fLane;
			constDur = f.dur;
		}





		void materializeField(uint8_t bit) {
			if (!(constMask & bit)) return;
			constMask &= (uint8_t)~bit;
			for (Leaf& lf : leaves) {
				const size_t n = lf.pos.size();
				if (bit == 1u) lf.idx.assign(n, constIdx);
				else if (bit == 2u) lf.type.assign(n, constType);
				else if (bit == 4u) lf.lane.assign(n, (uint8_t)constLane);
				else if (bit == 8u) lf.dur.assign(n, constDur);
			}
		}

		void breakConstants(const ChartNote& n) {
			uint8_t broken = 0;
			if (idxConst() && n.idx != constIdx) broken |= 1u;
			if (typeConst() && chart_typeOf(n) != constType) broken |= 2u;
			if (laneConst() && chart_laneOf(n) != constLane) broken |= 4u;
			if (durConst() && fvc5_dbits(n.dur) != fvc5_dbits(constDur)) broken |= 8u;
			while (broken) {
				const uint8_t bit = (uint8_t)(broken & (uint8_t)(~broken + 1u));
				materializeField(bit);
				broken &= (uint8_t)~bit;
			}
		}






		size_t hlqtSlotFor(double pos) const {
			if (leaves.empty()) return SIZE_MAX;
			size_t lo = 0, hi = leaves.size();
			while (lo < hi) {
				const size_t mid = (lo + hi) / 2;
				if (leafCount(leaves[mid]) > 0 && leafPos(leaves[mid], 0) <= pos) lo = mid + 1;
				else hi = mid;
			}
			return lo == 0 ? 0 : lo - 1;
		}

		void hlqtRebuildPrefix() const {
			prefix.resize(leaves.size() + 1);
			prefix[0] = 0;
			for (size_t i = 0; i < leaves.size(); ++i)
				prefix[i + 1] = prefix[i] + leafCount(leaves[i]);
			prefixDirty = false;
		}

		void hlqtInit() {
			leaves.clear();
			prefix.clear();
			prefixDirty = true;
			liveCount = 0;
			constMask = 0;
			leafClear(qbLeaf);
			qbLeaf = Leaf();
			qbTotal = 0;
			qbTaken = 0;
		}

		size_t live() const { return liveCount; }
		size_t size() const { return open ? live() : (size_t)noteCount; }


		void hlqtLocate(size_t r, size_t& leafOut, size_t& offOut) const {
			if (prefixDirty) hlqtRebuildPrefix();
			size_t lo = 0, hi = leaves.size();
			while (lo + 1 < hi) {
				const size_t mid = (lo + hi) / 2;
				if (r < prefix[mid]) hi = mid; else lo = mid;
			}
			leafOut = lo;
			offOut = r - prefix[lo];
		}

		template <bool Upper>
		size_t leafBoundInLeaf(size_t li, double target) const {
			size_t a = 0, b = leafCount(leaves[li]);
			while (a < b) {
				const size_t mid = a + (b - a) / 2;
				const double p = leafPosAt(li, mid);
				if (Upper ? (p <= target) : (p < target)) a = mid + 1;
				else b = mid;
			}
			return a;
		}



		size_t lowerBoundInUnit(double target, size_t& liOut, size_t& offOut) const {
			if (flatHybrid) {
				liOut = 0;
				offOut = flatLowerBound(target);
				return offOut;
			}
			if (liveCount == 0 || leaves.empty()) {
				liOut = leaves.size();
				offOut = 0;
				return 0;
			}
			if (prefixDirty) hlqtRebuildPrefix();




			size_t lo = 0, hi = leaves.size();
			while (lo < hi) {
				const size_t mid = lo + (hi - lo) / 2;
				if (leafLastPos(leaves[mid]) < target) lo = mid + 1;
				else hi = mid;
			}
			if (lo >= leaves.size()) {
				liOut = leaves.size();
				offOut = 0;
				return liveCount;
			}
			const size_t a = leafBoundInLeaf<false>(lo, target);
			liOut = lo;
			offOut = a;
			return prefix[lo] + a;
		}
		size_t lowerBoundInUnit(double target) const {
			size_t li = 0, off = 0;
			return lowerBoundInUnit(target, li, off);
		}
		size_t upperBoundInUnit(double target) const {
			if (flatHybrid) return flatUpperBound(target);
			if (liveCount == 0 || leaves.empty()) return 0;
			if (prefixDirty) hlqtRebuildPrefix();
			const size_t li = hlqtSlotFor(target);
			if (li == SIZE_MAX) return 0;
			return prefix[li] + leafBoundInLeaf<true>(li, target);
		}
		size_t quadUpperBound(double pos) const {
			if (flatHybrid) return flatUpperBound(pos);
			if (liveCount == 0) return 0;
			if (prefixDirty) hlqtRebuildPrefix();
			const size_t s = hlqtSlotFor(pos);
			const Leaf& lf = leaves[s];
			size_t lo = 0, hi = leafCount(lf);
			while (lo < hi) {
				const size_t mid = (lo + hi) / 2;
				if (leafPos(lf, mid) <= pos) lo = mid + 1;
				else hi = mid;
			}
			return prefix[s] + lo;
		}



		ChartNote note(size_t r) {
			if (liveCount == 0) return ChartNote{ 0, 0, 0, 0 };
			if (flatHybrid) {
				if (r >= liveCount) return ChartNote{ 0, 0, 0, 0 };
				return flatNoteAtRank(r);
			}
			size_t li, off;
			hlqtLocate(r, li, off);
			if (leaves[li].lazyCount && !ensureLeaf(li)) return ChartNote{ 0, 0, 0, 0 };
			return leafNote(leaves[li], off);
		}
		ChartNote noteNoExpand(size_t r) const {
			if (liveCount == 0) return ChartNote{ 0, 0, 0, 0 };
			if (flatHybrid) {
				if (r >= liveCount) return ChartNote{ 0, 0, 0, 0 };
				return flatNoteAtRank(r);
			}
			size_t li, off;
			hlqtLocate(r, li, off);
			if (leaves[li].lazyCount) return lazyNoteAt(li, off);
			return leafNote(leaves[li], off);
		}
		void setNote(size_t r, const ChartNote& cn) {
			if (liveCount == 0) return;
			if (flatHybrid) {
				if (r >= liveCount) return;
				if (rebuildFlatEdited(0, nullptr, 0, false, 0, true, r, cn)) return;
				std::vector<ChartNote> all;
				if (!flatEmitEdited(0, nullptr, 0, false, 0, true, r, cn,
						[&](const ChartNote& n) { all.push_back(n); return true; })) return;
				freeBlock();
				if (!all.empty()) quadLoadSorted(all.data(), all.size());
				return;
			}
			size_t li, off;
			hlqtLocate(r, li, off);
			breakConstants(cn);
			leafSet(leaves[li], off, cn);
		}



		void quadLoadSorted(const ChartNote* data, size_t n) {
			hlqtInit();
			computeConstants(data, n);
			if (n == 0) return;
			liveCount = n;
			for (size_t beg = 0; beg < n; ) {
				const size_t take = std::min<size_t>(HLQT_LEAF_CAP, n - beg);
				Leaf lf;
				leafReserve(lf, take);
				for (size_t k = 0; k < take; ++k)
					leafPush(lf, data[beg + k]);
				leaves.push_back(std::move(lf));
				beg += take;
			}
			hlqtRebuildPrefix();
		}







		void quadLoadStart(size_t n) {
			hlqtInit();
			qbTotal = n;
			qbTaken = 0;
			if (n > 0) liveCount = n;
		}

		bool quadLoadPush(const ChartNote& cn) {
			if (qbTaken >= qbTotal) return false;
			if (qbTaken == 0) {


				constMask = 0x0F;
				constIdx = cn.idx;
				constType = chart_typeOf(cn);
				constLane = chart_laneOf(cn);
				constDur = cn.dur;
				leafReserve(qbLeaf, std::min<size_t>(HLQT_LEAF_CAP, qbTotal));
				leafPush(qbLeaf, cn);
				++qbTaken;
				return true;
			}
			uint8_t broken = 0;
			if (idxConst() && cn.idx != constIdx) broken |= 1u;
			if (typeConst() && chart_typeOf(cn) != constType) broken |= 2u;
			if (laneConst() && chart_laneOf(cn) != constLane) broken |= 4u;
			if (durConst() && fvc5_dbits(cn.dur) != fvc5_dbits(constDur)) broken |= 8u;
			while (broken) {
				const uint8_t bit = (uint8_t)(broken & (uint8_t)(~broken + 1u));
				if (leafCount(qbLeaf) > 0) {
					leaves.push_back(std::move(qbLeaf));
					qbLeaf = Leaf();
				}
				materializeField(bit);
				broken &= (uint8_t)~bit;
			}
			if (leafCount(qbLeaf) == 0)
				leafReserve(qbLeaf, std::min<size_t>(HLQT_LEAF_CAP, qbTotal - qbTaken));
			leafPush(qbLeaf, cn);
			++qbTaken;
			if (leafCount(qbLeaf) >= HLQT_LEAF_CAP && qbTaken < qbTotal) {
				leaves.push_back(std::move(qbLeaf));
				qbLeaf = Leaf();
			}
			return true;
		}

		bool quadLoadFinish() {
			if (qbTaken != qbTotal) return false;
			if (leafCount(qbLeaf) > 0) leaves.push_back(std::move(qbLeaf));
			qbLeaf = Leaf();
			qbTotal = 0;
			qbTaken = 0;
			hlqtRebuildPrefix();
			return true;
		}

		void quadLoadAbort() {
			leafClear(qbLeaf);
			qbLeaf = Leaf();
			qbTotal = 0;
			qbTaken = 0;
			liveCount = 0;
		}

		template <typename PullFn>
		bool quadLoadPull(size_t n, PullFn&& pull) {
			quadLoadStart(n);
			if (n == 0) return true;
			for (size_t taken = 0; taken < n; ++taken) {
				ChartNote cn;
				if (!pull(cn) || !quadLoadPush(cn)) {
					quadLoadAbort();
					return false;
				}
			}
			return quadLoadFinish();
		}







		bool prepareLeaves(size_t n, uint8_t mask, uint32_t cIdx, uint32_t cType,
				uint32_t cLane, double cDur) {
			hlqtInit();
			constMask = (uint8_t)(mask & 0x0Fu);
			constIdx = cIdx;
			constType = cType & 0xFFFFFFu;
			constLane = cLane & 0xFFu;
			constDur = cDur;
			if (n == 0) return true;
			liveCount = n;
			try {
				leaves.reserve((n + HLQT_LEAF_CAP - 1) / HLQT_LEAF_CAP);
				for (size_t beg = 0; beg < n; ) {
					const size_t take = std::min<size_t>(HLQT_LEAF_CAP, n - beg);
					Leaf lf;
					lf.pos.resize(take);
					if (!durConst()) lf.dur.resize(take);
					if (!idxConst()) lf.idx.resize(take);
					if (!typeConst()) lf.type.resize(take);
					if (!laneConst()) lf.lane.resize(take);
					leaves.push_back(std::move(lf));
					beg += take;
				}
			} catch (...) {
				return false;
			}
			hlqtRebuildPrefix();
			return true;
		}




		struct LeafTarget {
			Unit* u = nullptr;
			size_t targetNotes = 0;
			bool configure(size_t n, uint8_t mask, uint32_t cIdx, uint32_t cType,
					uint32_t cLane, double cDur) {
				targetNotes = n;
				return u && u->prepareLeaves(n, mask, cIdx, cType, cLane, cDur);
			}
			int decodeThreadCap() const {
				return fvc6::decodeThreadsForNotes(targetNotes);
			}
			void decodeTargetWorkers(int workers) {
#ifdef CHART_FILE_TEST
				if (u) u->debugDecodeThreads = workers;
#else
				(void)workers;
#endif
			}
			fvc6::Note* flatNotePtr() { return nullptr; }
			size_t leafIndex(size_t i) const { return i / HLQT_LEAF_CAP; }
			size_t leafOffset(size_t i) const { return i % HLQT_LEAF_CAP; }
			void setPos(size_t i, double v) { u->leaves[leafIndex(i)].pos[leafOffset(i)] = v; }
			double getPos(size_t i) const { return u->leaves[leafIndex(i)].pos[leafOffset(i)]; }
			void setDur(size_t i, double v) {
				if (!u->durConst()) u->leaves[leafIndex(i)].dur[leafOffset(i)] = v;
			}
			void setIdx(size_t i, uint32_t v) {
				if (!u->idxConst()) u->leaves[leafIndex(i)].idx[leafOffset(i)] = v;
			}
			void setLane(size_t i, uint32_t v) {
				if (!u->laneConst()) u->leaves[leafIndex(i)].lane[leafOffset(i)] = (uint8_t)v;
			}
			void setType(size_t i, uint32_t v) {
				if (!u->typeConst()) u->leaves[leafIndex(i)].type[leafOffset(i)] = v & 0xFFFFFFu;
			}
			void fillConstDur(size_t, double) {}
			void fillConstIdx(size_t, uint32_t) {}
			void fillConstLane(size_t, uint32_t) {}
			void fillConstType(size_t, uint32_t) {}
		};




		bool quadLoadFused(fvc6::FusedShardDecoder& dec) {
			if (!dec.ok || dec.n < 2) return false;
			const size_t n = (size_t)dec.n;
			if (!prepareLeaves(n, 0x02u, 0, dec.typeKind >> 8, 0, 0.0)) return false;
			if (fvc6::decodeThreadsForNotes(n) <= 1) {
				const size_t streamMin = (4u * 1024u * 1024u)
					/ (sizeof(double) * 2u + sizeof(uint32_t) + sizeof(uint8_t));
				const bool stream = n >= streamMin;
				for (size_t li = 0; li < leaves.size(); ++li) {
					Leaf& lf = leaves[li];
					const size_t take = lf.pos.size();
					const size_t got = stream
						? dec.decodeRangeStream(lf.pos.data(), lf.dur.data(),
							lf.idx.data(), lf.lane.data(), take)
						: dec.decodeRange(lf.pos.data(), lf.dur.data(),
							lf.idx.data(), lf.lane.data(), take);
					if (got != take) return false;
				}
#if defined(FVC6_HAVE_SSE2)
				if (stream) _mm_sfence();
#endif
				return dec.finish();
			}
			LeafTarget target;
			target.u = this;
			target.targetNotes = n;
			return dec.decodeTarget(target);
		}



		bool ensureLeaf(size_t li) {
			if (li >= leaves.size()) return false;
			Leaf& lf = leaves[li];
			if (lf.lazyCount == 0) return true;
			if (!lazyFused) return false;
			const size_t take = lf.lazyCount;
			const size_t start = li * HLQT_LEAF_CAP;
			if (start + take > lazyN) return false;
			try {
				lf.pos.resize(take);
				lf.dur.resize(take);
				lf.idx.resize(take);
				lf.lane.resize(take);
			} catch (...) {
				leafClear(lf);
				return false;
			}
			int64_t tick = lazyTickAt(start);
			size_t k = 0;
			if (start + take < lazyN) {
				for (; k + 1 < take; k += 2) {
					double p0 = 0.0, p1 = 0.0;
					fvc6::posOfTickPair(tick, tick + lazyGap, p0, p1);
					lf.pos[k] = p0;
					lf.pos[k + 1] = p1;
					tick += lazyGap;
					tick += lazyGap;
				}
			}
			for (; k < take; ++k) {
				lf.pos[k] = fvc6::posOfTick(tick);
				if (start + k + 1 < lazyN) tick += lazyGap;
			}
			size_t lo = lazyRunIndex(start);
			size_t done = 0;
			for (size_t ri = lo; ri < lazyRuns.size() && done < take; ++ri) {
				const LazyRun& r = lazyRuns[ri];
				const uint64_t rEnd = r.start + r.len;
				if (r.start >= start + take) break;
				if (rEnd <= start) continue;
				const size_t a = (size_t)((r.start > start ? r.start : start) - start);
				const size_t b = (size_t)((rEnd < start + take ? rEnd : start + take) - start);
				if (b > a) {
					std::fill(lf.dur.begin() + (ptrdiff_t)a, lf.dur.begin() + (ptrdiff_t)b, r.dur);
					done = b;
				}
			}
			if (done < take) return false;
			const uint8_t* srcIdx = lazyIdx.get() + start;
			for (size_t i = 0; i < take; ++i) lf.idx[i] = srcIdx[i];
			std::memcpy(lf.lane.data(), lazyLane.get() + start, take);
			lf.lazyCount = 0;
			lf.lazyFirstPos = 0.0;
			return true;
		}

		bool materializeAllLeaves() {
			const size_t leafN = leaves.size();
			const int T = fvc6::decodeThreadsForNotes(lazyN);
			int actualWorkers = 1;
			bool ok = true;
			if (T > 1 && leafN > 1) {
				const size_t maxNotes = fvc6::decodeMaxNotesPerThread(lazyN, T);
				size_t maxLeaves = (maxNotes + HLQT_LEAF_CAP - 1u) / HLQT_LEAF_CAP;
				if (maxLeaves == 0) maxLeaves = 1;
				const size_t chunks = (leafN + maxLeaves - 1u) / maxLeaves;
				const int active = (int)std::min<size_t>((size_t)T, chunks);
				if (active > 1) {
					std::atomic<int> nextChunk{ 0 };
					std::atomic<bool> failed{ false };
					auto work = [&]() {
						for (;;) {
							const int k = nextChunk.fetch_add(1);
							if (k >= active) break;
							const size_t begin = (size_t)k * maxLeaves;
							const size_t end = std::min(leafN, begin + maxLeaves);
							for (size_t li = begin; li < end; ++li) {
								if (leaves[li].lazyCount && !ensureLeaf(li)) {
									failed.store(true);
									break;
								}
							}
							if (failed.load()) break;
						}
					};
					std::vector<std::thread> ts;
					int spawned = 0;
					try { ts.reserve((size_t)(active - 1)); } catch (...) {}
					for (int t = 1; t < active; ++t) {
						try { ts.emplace_back(work); ++spawned; } catch (...) { break; }
					}
					work();
					for (std::thread& th : ts) th.join();
					ok = !failed.load();
					actualWorkers = 1 + spawned;
				}
			}
			if (ok && actualWorkers <= 1) {
				for (size_t li = 0; li < leafN; ++li) {
					if (leaves[li].lazyCount && !ensureLeaf(li)) { ok = false; break; }
				}
			}
#ifdef CHART_FILE_TEST
			debugDecodeThreads = ok ? actualWorkers : 0;
#endif
			if (!ok) return false;
			lazyFused = false;
			lazyIdx.reset();
			lazyLane.reset();
			std::vector<LazyRun>().swap(lazyRuns);
			return true;
		}


		void quadExport(std::vector<ChartNote>& out) {
			out.clear();
			out.reserve(liveCount);
			if (flatHybrid) {
				flatEmitEdited(0, nullptr, 0, false, 0, false, 0, ChartNote{},
					[&](const ChartNote& n) { out.push_back(n); return true; });
				return;
			}
			for (size_t li = 0; li < leaves.size(); ++li) {
				if (leaves[li].lazyCount && !ensureLeaf(li)) {


					const size_t take = leaves[li].lazyCount;
					for (size_t i = 0; i < take; ++i) out.push_back(lazyNoteAt(li, i));
					continue;
				}
				const Leaf& lf = leaves[li];
				const size_t n = leafCount(lf);
				for (size_t i = 0; i < n; ++i) out.push_back(leafNote(lf, i));
			}
		}



		size_t quadInsert(const ChartNote& cn) {
			if (flatHybrid) {
				const size_t rank = liveCount == 0 ? 0
					: std::min(flatUpperBound(cn.pos), liveCount);
				if (!rebuildFlatEdited(rank, &cn, 1, false, 0, false, 0, cn))
					return SIZE_MAX;
				judge.insert(rank, false);
				hit.insert(rank, false);
				return rank;
			}
			if (liveCount == 0) {
				leaves.clear();


				constMask = 0x0F;
				constIdx = cn.idx;
				constType = chart_typeOf(cn);
				constLane = chart_laneOf(cn);
				constDur = cn.dur;
				Leaf lf;
				leafPush(lf, cn);
				leaves.push_back(std::move(lf));
				liveCount = 1;
				judge.insert(0, false);
				hit.insert(0, false);
				hlqtRebuildPrefix();
				return 0;
			}
			breakConstants(cn);
			size_t li = hlqtSlotFor(cn.pos);
			if (li == SIZE_MAX) li = 0;
			Leaf& lf = leaves[li];
			if (cn.pos < leafPos(lf, 0)) {

				Leaf nl;
				leafPush(nl, cn);
				leaves.insert(leaves.begin(), std::move(nl));
				++liveCount;
				prefixDirty = true;
				judge.insert(0, false);
				hit.insert(0, false);
				return 0;
			}
			size_t lo = 0, hi = leafCount(lf);
			while (lo < hi) {
				const size_t mid = (lo + hi) / 2;
				if (leafPos(lf, mid) <= cn.pos) lo = mid + 1;
				else hi = mid;
			}
			if (prefixDirty) hlqtRebuildPrefix();
			const size_t rank = prefix[li] + lo;
			judge.insert(rank, false);
			hit.insert(rank, false);
			leafInsert(lf, lo, &cn, 1);
			++liveCount;
			prefixDirty = true;
			if (leafCount(lf) > HLQT_LEAF_CAP) {

				const size_t n = leafCount(lf);
				const size_t mid = n / 2;
				Leaf rn;
				for (size_t i = mid; i < n; ++i) leafPush(rn, leafNote(lf, i));
				leafResize(lf, mid);
				leafShrink(lf);
				leaves.insert(leaves.begin() + (long)li + 1, std::move(rn));
			}
			return rank;
		}


		void quadInsertRun(size_t slot, const ChartNote* cns, size_t m) {
			if (m == 0) return;
			if (flatHybrid) {
				const ChartNote dummy{};
				if (rebuildFlatEdited(slot, cns, m, false, 0, false, 0, dummy)) return;
				// An out-of-order insert cannot stay in sorted slabs. Keep the
				// exact rank order in leaves; save sorts it before encoding.
				std::vector<ChartNote> all;
				if (!flatEmitEdited(slot, cns, m, false, 0, false, 0, dummy,
						[&](const ChartNote& n) { all.push_back(n); return true; })) return;
				freeBlock();
				if (!all.empty()) quadLoadSorted(all.data(), all.size());
				return;
			}
			if (liveCount == 0) {
				computeConstants(cns, m);
				leaves.clear();
				Leaf lf;
				leafReserve(lf, m);
				for (size_t i = 0; i < m; ++i) leafPush(lf, cns[i]);
				leaves.push_back(std::move(lf));
				liveCount = m;
				hlqtRebuildPrefix();
				return;
			}
			for (size_t i = 0; i < m; ++i) breakConstants(cns[i]);
			size_t li, off;
			hlqtLocate(slot, li, off);
			Leaf& lf = leaves[li];
			leafInsert(lf, off, cns, m);
			liveCount += m;
			prefixDirty = true;
			if (leafCount(lf) > HLQT_LEAF_CAP) {
				const size_t n = leafCount(lf);
				const size_t mid = n / 2;
				Leaf rn;
				for (size_t i = mid; i < n; ++i) leafPush(rn, leafNote(lf, i));
				leafResize(lf, mid);
				leafShrink(lf);
				leaves.insert(leaves.begin() + (long)li + 1, std::move(rn));
			}
		}


		void quadErase(size_t r) {
			if (liveCount == 0) return;
			if (flatHybrid) {
				if (r >= liveCount) return;
				const ChartNote dummy{};
				if (!rebuildFlatEdited(0, nullptr, 0, true, r, false, 0, dummy))
					return;
				judge.erase(r);
				hit.erase(r);
				return;
			}
			size_t li, off;
			hlqtLocate(r, li, off);
			leafErase(leaves[li], off);
			--liveCount;
			judge.erase(r);
			hit.erase(r);
			prefixDirty = true;
			if (leafCount(leaves[li]) == 0 && leaves.size() > 1) {
				leaves.erase(leaves.begin() + (long)li);
			}
		}



		void collectLaneIndex(int32_t strumlineCount, int32_t lane, int32_t index,
				size_t loRank, size_t hiRank, int64_t idBase,
				std::vector<int64_t>& out) const {
			scanPlaneMatches<false>(loRank, hiRank, strumlineCount, lane, index,
				[&](size_t rank) {
					out.push_back(idBase + (int64_t)rank);
					return true;
				});
		}

		void freeBlock() {
			for (Leaf& lf : leaves) leafClear(lf);
			std::vector<Leaf>().swap(leaves);
			std::vector<size_t>().swap(prefix);
			ChartRawVec<double>().swap(flat);
			flatHybrid = false;
			++flatStamp;
			lazyFused = false;
			lazyN = 0;
			lazyTick0 = 0;
			lazyGap = 0;
			lazyTypeKind = 0;
			lazyBasePos = 0.0;
			lazyEndPos = 0.0;
			lazyIdx.reset();
			lazyLane.reset();
			std::vector<LazyRun>().swap(lazyRuns);
			liveCount = 0;
			prefixDirty = true;
			hlqtInit();
		}

		BitArray judge;
		BitArray hit;




		void freeWarm() {
			freeBlock();
			warm = false;
		}




		void ensureBits() {
			if (judgeReady) return;
			const size_t n = size();
			judge.init(n);
			hit.init(n);
			judgeReady = true;
		}

		void freeBits() {
			judge = std::move(BitArray());
			hit = std::move(BitArray());
			judgeReady = false;
		}
	};


	std::vector<Unit> units;
	int64_t totalNotes = 0;
	mutable size_t lastUnit = 0;
	size_t openCount = 0;
	std::vector<size_t> lru;
	BitArray modifiedBits;





	bool haveFile = false;
	std::vector<uint8_t> fileBytes;
	Fvc5Parsed fileParsed;
	bool haveFile6 = false;
	fvc6::ParsedFile fileParsed6;


	bool fileSeekValid = false;
	fvc6::DecodeScratch decodeScratch;
	size_t warmCount = 0;
	std::vector<size_t> warmLru;



	bool editorBudget = false;
	size_t warmBudgetNotes() const {
		return editorBudget ? EDITOR_WARM_NOTE_BUDGET : OPEN_NOTE_BUDGET;
	}

	void warmTouch(size_t ui) {
		if (!warmLru.empty() && warmLru.front() == ui) return;
		for (size_t k = 0; k < warmLru.size(); ++k) {
			if (warmLru[k] == ui) {
				if (k != 0)
					std::rotate(warmLru.begin(), warmLru.begin() + (long)k, warmLru.begin() + (long)k + 1);
				return;
			}
		}
		warmLru.insert(warmLru.begin(), ui);
		warmTrim(ui);
	}

	void warmTrim(size_t keepUi) {
		const size_t budget = warmBudgetNotes();
		for (;;) {
			if (warmLru.size() > OPEN_SHARD_BUDGET) {
				bool evicted = false;
				for (size_t pos = warmLru.size(); pos-- > 0;) {
					const size_t k = warmLru[pos];
					if (k == keepUi || units[k].open) continue;
					units[k].freeWarm();
					units[k].freeBits();
					--warmCount;
					warmLru.erase(warmLru.begin() + (long)pos);
					evicted = true;
					break;
				}
				if (evicted) continue;
			}
			size_t largeCount = 0;
			size_t smallNotes = 0;
			for (size_t k : warmLru) {
				const size_t n = units[k].live();
				if (n > budget) ++largeCount;
				else smallNotes += n;
			}
			if (largeCount <= WARM_LARGE_UNITS && smallNotes <= budget) break;
			bool evicted = false;
			for (size_t pos = warmLru.size(); pos-- > 0;) {
				const size_t k = warmLru[pos];
				if (k == keepUi) continue;
				Unit& u = units[k];
				if (u.open) continue;
				const size_t n = u.live();
				const bool isLarge = n > budget;
				if ((largeCount > WARM_LARGE_UNITS && isLarge)
						|| (smallNotes > budget && !isLarge)) {
					u.freeWarm();
					u.freeBits();
					--warmCount;
					warmLru.erase(warmLru.begin() + (long)pos);
					evicted = true;
					break;
				}
			}
			if (!evicted) break;
		}
	}

	size_t warmNoteCount() const {
		size_t n = 0;
		for (const Unit& u : units)
			if (u.warm) n += u.live();
		return n;
	}




	void warmForget(size_t ui) {
		for (size_t k = 0; k < warmLru.size(); ++k) {
			if (warmLru[k] == ui) {
				warmLru.erase(warmLru.begin() + (long)k);
				return;
			}
		}
	}





	bool decodeUnitImage(size_t ui, std::vector<ChartNote>& notes) {
		Unit& u = units[ui];
		if (u.fromFile && haveFile6) {
			if (u.segIndex >= fileParsed6.hdr.shardCount) return false;
			return fvc6::decodeFileShardTrusted(fileParsed6, fileBytes.data(), fileBytes.size(),
				u.segIndex, notes)
				&& notes.size() == u.noteCount;
		}
		if (u.image.empty()) return false;
		return chart_decode_shard_image(u.image.data(), u.image.size(), notes)
			&& notes.size() == u.noteCount;
	}



	struct StoreLeafSink : Unit::LeafTarget {
		ShardedNoteStore* store = nullptr;
		bool beginShard(uint32_t idx, size_t count) {
			if (!store || idx >= store->units.size()) return false;
			Unit& x = store->units[idx];
			if (!x.fromFile || x.segIndex != idx || x.noteCount != (uint64_t)count
					|| x.warm) return false;
			u = &x;
			return true;
		}
		bool endShard(uint32_t) {
			if (u) u->warm = true;
			return true;
		}
	};




	bool streamHybridIntoUnitFlat(Unit& u, const fvc6::ParsedFileShardRecord& rec,
			double basePos, const uint64_t* gdur, size_t gcount) {
		if (!rec.hybrid || rec.noteCount == 0 || rec.noteCount > (uint64_t)SIZE_MAX) return false;
		const size_t nc = (size_t)rec.normalCount;
		const size_t nd = (size_t)rec.denseCount;
		if (nc > SIZE_MAX / sizeof(fvc6::Note)) return false;
		try {
			std::vector<fvc6::Note> normal;
			normal.reserve(nc);
			if (nc > 0) {
				if (!rec.normalBody || rec.normalSlots == 0
						|| rec.normalBodyBytes != rec.normalSlots * 8u) return false;
				NoteSoaReader rd;
				rd.reset(reinterpret_cast<const double*>(rec.normalBody), rec.normalSlots);
				if (!rd.ok) return false;
				for (size_t j = 0; j < nc; ++j) {
					NoteSoaNote q;
					if (!rd.next(q)) return false;
					if (!std::isfinite(q.pos) || !std::isfinite(q.dur) || !(q.dur >= 0.0)
							|| q.type > 0xFFFFFFu || q.lane > 0xFFu) return false;
					normal.push_back(fvc6::makeNote(q.pos, q.dur, q.idx,
						q.type & 0xFFFFFFu, q.lane & 0xFFu));
				}
				if (!rd.ok) return false;
			}
			struct CaptureTarget {
				Unit::FlatLayoutBuilder* builder = nullptr;
				const std::vector<fvc6::Note>* normal = nullptr;
				bool ok = true, haveCur = false;
				size_t expectedI = 0, expectedCount = 0, normalAt = 0;
				double curPos = 0.0, curDur = 0.0;
				uint32_t curIdx = 0, curType = 0, curLane = 0, constType = 0;
				bool addOne(double pos, double dur, uint32_t idx, uint32_t type, uint32_t lane) {
					if (!ok || !builder) { ok = false; return false; }
					if (!builder->addCapture(pos, dur, idx, type, lane)) { ok = false; return false; }
					return true;
				}
				bool addNote(const fvc6::Note& n) {
					return addOne(n.pos, n.dur, n.idx, fvc6::typeOf(n), fvc6::laneOf(n));
				}
				void flushNormalUpTo(double p) {
					while (normalAt < normal->size() && (*normal)[normalAt].pos <= p) {
						if (!addNote((*normal)[normalAt])) return;
						++normalAt;
					}
				}
				void finalizeCurrent() {
					if (!haveCur) return;
					haveCur = false;
					if (normalAt < normal->size()) flushNormalUpTo(curPos);
					if (ok) addOne(curPos, curDur, curIdx, curType, curLane);
				}
				bool finish() {
					finalizeCurrent();
					if (!ok || haveCur || expectedI != expectedCount) return false;
					while (normalAt < normal->size()) {
						if (!addNote((*normal)[normalAt])) return false;
						++normalAt;
					}
					return ok;
				}
				int decodeThreadCap() const { return 1; }
				void decodeTargetWorkers(int) {}
				fvc6::Note* flatNotePtr() { return nullptr; }
				void configure(size_t n, uint8_t, uint32_t, uint32_t t, uint32_t, double) {
					constType = t & 0xFFFFFFu;
					expectedCount = n;
				}
				void setPos(size_t, double v) {
					finalizeCurrent();
					++expectedI;
					haveCur = true;
					curPos = v; curDur = 0.0; curIdx = 0; curLane = 0; curType = constType;
				}
				double getPos(size_t) const { return curPos; }
				void setDur(size_t, double v) { curDur = v; }
				void setIdx(size_t, uint32_t v) { curIdx = v; }
				void setLane(size_t, uint32_t v) { curLane = v; }
				void setType(size_t, uint32_t v) { curType = v & 0xFFFFFFu; }
				void fillConstDur(size_t, double) {}
				void fillConstIdx(size_t, uint32_t) {}
				void fillConstLane(size_t, uint32_t) {}
				void fillConstType(size_t, uint32_t) {}
			};
			fvc6::ParsedFileShardRecord drec{};
			std::vector<fvc6::Note> dense;
			bool usedCapture = false;
			u.freeBlock();
			Unit::FlatLayoutBuilder builder;
			if (nd == 0) {
				builder.beginCapture();
				bool ok = true;
				for (const fvc6::Note& n : normal) {
					if (!builder.addCapture(n.pos, n.dur, n.idx,
							fvc6::typeOf(n), fvc6::laneOf(n))) { ok = false; break; }
				}
				if (ok && builder.finishCapture() && builder.total == (size_t)rec.noteCount)
					usedCapture = true;
			} else {
				if (!rec.denseBody || rec.denseBytes == 0) return false;
				if (!fvc6::parseFileShardRecord(rec.denseBody, (size_t)rec.denseBytes, drec)) return false;
				if (drec.hybrid || drec.noteCount != rec.denseCount
						|| drec.meta.basePos != rec.meta.basePos || drec.meta.endPos != rec.meta.endPos
						|| drec.meta.spanUnits != rec.meta.spanUnits) return false;
				fvc6::FusedShardDecoder dec;
				const int fs = fvc6::initFusedFileShard(drec, basePos, dec, nullptr, 0, true);
				if (fs < 0) return false;
				if (fs > 0) {
					builder.beginCapture();
					CaptureTarget target;
					target.builder = &builder;
					target.normal = &normal;
					target.expectedCount = nd;
					target.constType = (dec.typeKind >> 8u) & 0xFFFFFFu;
					if (dec.decodeTarget(target) && target.finish()
							&& builder.finishCapture() && builder.total == (size_t)rec.noteCount)
						usedCapture = true;
				}
				if (!usedCapture) {
					if (!fvc6::decodeFileShardBody(drec, basePos, gdur, gcount, dense)) return false;
					if (dense.size() != nd) return false;
					for (const fvc6::Note& q : dense) {
						if (!std::isfinite(q.pos) || !std::isfinite(q.dur) || !(q.dur >= 0.0))
							return false;
					}
				}
			}
			if (!usedCapture && nd > 0) {
				builder = Unit::FlatLayoutBuilder();
				builder.beginCapture();
				bool capOk = true;
				size_t nj = 0;
				auto addOne = [&](const fvc6::Note& n) -> bool {
					return builder.addCapture(n.pos, n.dur, n.idx,
						fvc6::typeOf(n), fvc6::laneOf(n));
				};
				for (const fvc6::Note& dn : dense) {
					while (capOk && nj < normal.size() && normal[nj].pos <= dn.pos) {
						if (!addOne(normal[nj])) { capOk = false; break; }
						++nj;
					}
					if (!capOk || !addOne(dn)) break;
				}
				while (capOk && nj < normal.size()) {
					if (!addOne(normal[nj])) { capOk = false; break; }
					++nj;
				}
				if (capOk && builder.finishCapture() && builder.total == (size_t)rec.noteCount)
					usedCapture = true;
			}
			if (!usedCapture) {
				auto feed = [&](Unit::FlatLayoutBuilder& b, bool write, bool run) -> bool {
					(void)run;
					if (write) { if (!b.beginWrite()) return false; }
					size_t nj = 0;
					auto addOne = [&](const fvc6::Note& n) -> bool {
						const uint32_t ty = fvc6::typeOf(n);
						const uint32_t la = fvc6::laneOf(n);
						return write
							? b.addWrite(n.pos, n.dur, n.idx, ty, la)
							: b.addCount(n.pos, n.dur, n.idx, ty, la);
					};
					if (nd > 0) {
						for (const fvc6::Note& dn : dense) {
							while (nj < normal.size() && normal[nj].pos <= dn.pos) {
								if (!addOne(normal[nj])) return false;
								++nj;
							}
							if (!addOne(dn)) return false;
						}
					}
					while (nj < normal.size()) {
						if (!addOne(normal[nj])) return false;
						++nj;
					}
					return true;
				};
				builder = Unit::FlatLayoutBuilder();
				if (!Unit::flatBuildFromFeed(builder, feed)) { u.freeBlock(); return false; }
				if (builder.total != (size_t)rec.noteCount) { u.freeBlock(); return false; }
			}
			u.flat.swap(builder.out);
			u.flatHybrid = true;
			++u.flatStamp;
			u.liveCount = (size_t)rec.noteCount;
			u.noteCount = rec.noteCount;
			u.lazyFused = false;
			u.constMask = 0;
			u.constIdx = u.constType = u.constLane = 0;
			u.constDur = 0.0;
			u.prefixDirty = true;
#ifdef CHART_FILE_TEST
			u.debugDecodeThreads = 1;
#endif
			return u.liveCount == u.noteCount;
		} catch (...) {
			u.freeBlock();
			return false;
		}
	}

	bool initLazyFused(Unit& u, fvc6::FusedShardDecoder& dec) {
		if (!dec.ok || dec.n < 2 || dec.rowMode) return false;
		if (dec.idxConst || dec.laneConst) return false;
		const size_t n = dec.n;
		if (!dec.ownedScratch.idxIds || !dec.ownedScratch.laneIds
				|| dec.ownedScratch.capacity < n) return false;
		try {
			u.lazyFused = true;
			u.lazyN = n;
			u.lazyTick0 = dec.tick;
			u.lazyGap = dec.gap;
			u.lazyTypeKind = dec.typeKind;
			u.lazyBasePos = dec.basePos;
			u.lazyEndPos = dec.endPos;
			u.lazyIdx = std::move(dec.ownedScratch.idxIds);
			u.lazyLane = std::move(dec.ownedScratch.laneIds);
			u.lazyRuns.clear();
			u.lazyRuns.reserve((size_t)dec.runCount);
			if (!dec.forEachRun([&](uint64_t start, uint64_t len, double d) {
					u.lazyRuns.push_back(Unit::LazyRun{ start, len, d });
					return true;
				})) return false;
			if (!dec.positionsInBounds(fvc6::posOfTick(u.lazyTickAt(0)),
					fvc6::posOfTick(u.lazyTickAt(n - 1)))) return false;
			u.hlqtInit();
			u.constMask = 0x02u;
			u.constIdx = 0;
			u.constType = dec.typeKind >> 8;
			u.constLane = 0;
			u.constDur = 0.0;
			u.liveCount = n;
			const size_t cap = Unit::HLQT_LEAF_CAP;
			u.leaves.reserve((n + cap - 1) / cap);
			for (size_t beg = 0; beg < n; ) {
				const size_t take = std::min<size_t>(cap, n - beg);
				Unit::Leaf lf;
				lf.lazyCount = take;
				lf.lazyFirstPos = fvc6::posOfTick(u.lazyTickAt(beg));
				lf.lazyLastPos = fvc6::posOfTick(u.lazyTickAt(beg + take - 1));
				u.leaves.push_back(std::move(lf));
				beg += take;
			}
			u.hlqtRebuildPrefix();
			return true;
		} catch (...) {
			return false;
		}
	}




	bool streamShardIntoUnit(Unit& u, const fvc6::ParsedFileShardRecord& rec,
			double basePos, const uint64_t* gdur, size_t gcount, bool allowLazy = true) {
		if (rec.hybrid) {
			if (!streamHybridIntoUnitFlat(u, rec, basePos, gdur, gcount)) {
				u.freeBlock();
				return false;
			}
			return u.liveCount == u.noteCount;
		}
		fvc6::FusedShardDecoder fused;
		const bool lazyCandidate = allowLazy && u.noteCount >= 32768u
			&& (rec.meta.constMask & 0x05u) == 0;
		const int fs = fvc6::initFusedFileShard(rec, basePos, fused,
				lazyCandidate ? nullptr : &decodeScratch);
		if (fs < 0) { u.freeBlock(); return false; }
		if (fs > 0) {
			if (lazyCandidate) {
				if (!initLazyFused(u, fused)) { u.freeBlock(); return false; }
				return true;
			}
			if (!u.quadLoadFused(fused)) { u.freeBlock(); return false; }
			return true;
		}
		Unit::LeafTarget target;
		target.u = &u;
		try {
			if (!fvc6::decodeFileShardBodyIntoTarget(rec, basePos, gdur, gcount,
					target, &decodeScratch)) {
				u.freeBlock();
				return false;
			}
		} catch (...) {
			u.freeBlock();
			return false;
		}
		return true;
	}





	bool decodeUnitLeaves(size_t ui, bool allowLazy = true) {
		Unit& u = units[ui];
		if (u.fromFile && haveFile6) {
			if (u.segIndex >= fileParsed6.hdr.shardCount
					|| u.segIndex >= fileParsed6.dirOwned.size()) return false;
			const fvc6::DirEntry& d = fileParsed6.dir[u.segIndex];
			if (d.noteCount == 0 || (uint64_t)d.noteCount != u.noteCount) return false;
			fvc6::ParsedFileShardRecord rec;
			if (!fvc6::fileShardRecordFromDir(fileParsed6, fileBytes.data(), u.segIndex, rec))
				return false;
			const uint64_t* gdur = fileParsed6.globalDurBits.empty()
				? nullptr : fileParsed6.globalDurBits.data();
			return streamShardIntoUnit(u, rec, d.basePos(), gdur,
				fileParsed6.globalDurBits.size(), allowLazy);
		}
		if (!u.fromFile && !u.image.empty() && u.image.size() >= 4
				&& std::memcmp(u.image.data(), "FVC6", 4) == 0) {
			if (u.noteCount > (uint64_t)SIZE_MAX) return false;
			fvc6::ParsedFile ipf;
			if (!fvc6::parseFile(u.image.data(), u.image.size(), ipf)) {
				u.freeBlock();
				return false;
			}



			if (ipf.hdr.shardCount == 1 && ipf.dirOwned.size() == 1
					&& ipf.hdr.noteCount == u.noteCount) {
				fvc6::ParsedFileShardRecord rec;
				if (!fvc6::fileShardRecordFromDir(ipf, u.image.data(), 0, rec)) {
					u.freeBlock();
					return false;
				}
				const uint64_t* gdur = ipf.globalDurBits.empty()
					? nullptr : ipf.globalDurBits.data();
				return streamShardIntoUnit(u, rec,
					ipf.dirOwned[0].basePos(), gdur,
					ipf.globalDurBits.size(), allowLazy);
			}


			struct StreamCtx { Unit* unit; uint64_t expected; uint64_t got; bool ok; };
			StreamCtx ctx{ &u, u.noteCount, 0, true };
			auto visit = [](const fvc6::Note* notes, size_t count, uint32_t, void* user) -> bool {
				StreamCtx* c = (StreamCtx*)user;
				if (!c->ok || c->got > c->expected || count > c->expected - c->got) {
					c->ok = false;
					return false;
				}
				for (size_t i = 0; i < count; ++i) {
					if (!c->unit->quadLoadPush(notes[i])) { c->ok = false; return false; }
				}
				c->got += count;
				return true;
			};
			u.quadLoadStart((size_t)u.noteCount);
			const bool ok = fvc6::decodeFileStream(ipf, u.image.data(), u.image.size(), visit, &ctx);
			if (!ok || !ctx.ok || ctx.got != u.noteCount || !u.quadLoadFinish()) {
				u.freeBlock();
				return false;
			}
			return true;
		}
		std::vector<ChartNote> notes;
		if (!decodeUnitImage(ui, notes)) return false;
		if (notes.size() != u.noteCount) return false;
		u.quadLoadSorted(notes.data(), notes.size());
		return true;
	}







	void prewarmLoadedFvc6() {
		if (!haveFile6 || totalNotes <= 0
				|| totalNotes > (int64_t)OPEN_NOTE_BUDGET
				|| units.size() > OPEN_SHARD_BUDGET
				|| units.size() != fileParsed6.hdr.shardCount) return;
		for (const Unit& u : units) if (u.warm) return;
		auto cleanup = [this]() {
			for (Unit& u : units) { u.freeBlock(); u.warm = false; }
			warmCount = 0;
			warmLru.clear();
		};
		bool anyHybrid = false;
		for (uint32_t i = 0; i < fileParsed6.hdr.shardCount; ++i)
			if (fileParsed6.dir[i].spanUnits == fvc6::kHybridShardUnits) { anyHybrid = true; break; }
		if (anyHybrid) {
			for (size_t ui = 0; ui < units.size(); ++ui) {
				Unit& u = units[ui];
				if (!u.fromFile || u.warm) { cleanup(); return; }
				if (!decodeUnitLeaves(ui, false)) { cleanup(); return; }
				u.warm = true;
			}
			warmCount = 0;
			warmLru.clear();
			warmLru.reserve(units.size());
			for (size_t ui = units.size(); ui-- > 0;) {
				warmLru.push_back(ui);
				++warmCount;
			}
			return;
		}
		StoreLeafSink sink;
		sink.store = this;
		uint64_t noteCount = 0;
		uint32_t shardCount = 0;
		const bool ok = fvc6::decodeFileStream(fileParsed6, fileBytes.data(), fileBytes.size(),
			sink, &noteCount, &shardCount, &decodeScratch);
		if (!ok || noteCount != (uint64_t)totalNotes || shardCount != units.size()
				|| units.empty()) { cleanup(); return; }
		warmCount = 0;
		warmLru.clear();
		warmLru.reserve(units.size());
		for (size_t ui = units.size(); ui-- > 0;) {
			if (!units[ui].warm) { cleanup(); return; }
			warmLru.push_back(ui);
			++warmCount;
		}
	}








	bool ensureWarm(size_t ui) {
		Unit& u = units[ui];
		if (u.warm) {
			warmTouch(ui);
			return true;
		}
		if (u.imageIsFvc5) {


			if (!fvc5_decodeSegLeaf(fileParsed, u.segIndex, u)) {
				u.freeBlock();
				return false;
			}
			u.warm = true;
			++warmCount;
			warmTouch(ui);
			return true;
		}


		if (!decodeUnitLeaves(ui)) { u.freeBlock(); return false; }
		u.warm = true;
		++warmCount;
		warmTouch(ui);
		return true;
	}

	void touch(size_t ui) {




		if (!lru.empty() && lru.front() == ui)
			return;
		for (size_t k = 0; k < lru.size(); ++k) {
			if (lru[k] == ui) {
				if (k != 0)
					std::rotate(lru.begin(), lru.begin() + (long)k, lru.begin() + (long)k + 1);
				return;
			}
		}
		lru.insert(lru.begin(), ui);






		while (lru.size() > OPEN_SHARD_BUDGET || openNoteCount() > OPEN_NOTE_BUDGET) {


			if (lru.back() == ui) break;
			closeUnit(units[lru.back()]);
			lru.pop_back();
		}
	}




	size_t openNoteCount() const {
		size_t n = 0;
		for (const Unit& u : units)
			if (u.open) n += u.live();
		return n;
	}

public:
#ifdef CHART_FILE_TEST


	size_t debugLeafBytes() const {
		size_t b = 0;
		for (const Unit& u : units) {
			if (!u.open) continue;
			if (u.flatHybrid) { b += u.flatByteCount(); continue; }
			for (const Unit::Leaf& lf : u.leaves) {
				b += lf.pos.capacity() * sizeof(double);
				b += lf.dur.capacity() * sizeof(double);
				b += lf.idx.capacity() * sizeof(uint32_t);
				b += lf.type.capacity() * sizeof(uint32_t);
				b += lf.lane.capacity() * sizeof(uint8_t);
			}
		}
		return b;
	}

	size_t debugFlatBytes() const {
		size_t b = 0;
		for (const Unit& u : units)
			if (u.flatHybrid) b += u.flatByteCount();
		return b;
	}
	size_t debugFlatPayloadBytes() const {
		size_t b = 0;
		for (const Unit& u : units) {
			if (!u.flatHybrid) continue;
			Unit::FlatHeaderInfo h;
			if (!u.flatParseHeader(u.flat.data(), u.flat.size(), h)) return 0;
			Unit::FlatSlab s;
			for (size_t k = 0; k < h.slabCount; ++k) {
				if (!u.flatReadSlab(h, k, u.flat.size(), s)) return 0;
				b += s.count * (s.hasDur ? 16u : 8u);
			}
		}
		return b;
	}
	size_t debugFlatArrayCount() const {
		size_t n = 0;
		for (const Unit& u : units)
			if (u.flatHybrid && !u.flat.empty()) ++n;
		return n;
	}
	bool debugFlatHeaderValid() const {
		for (const Unit& u : units) {
			if (!u.flatHybrid) continue;
			Unit::FlatHeaderInfo h;
			if (!u.flatParseHeader(u.flat.data(), u.flat.size(), h)) return false;
			if (h.totalNotes != u.liveCount) return false;
			size_t expect = h.dirStart + 2u * h.slabCount;
			size_t sum = 0;
			Unit::FlatSlab s;
			for (size_t k = 0; k < h.slabCount; ++k) {
				if (!u.flatReadSlab(h, k, u.flat.size(), s)) return false;
				if (s.start != expect) return false;
				if (s.count > SIZE_MAX - sum) return false;
				sum += s.count;
				expect = s.payload + s.count * (s.hasDur ? 2u : 1u);
			}
			if (sum != h.totalNotes || expect != u.flat.size()) return false;
		}
		return true;
	}
	uint8_t debugConstMask() const {
		for (const Unit& u : units)
			if (u.open) return u.constMask;
		return 0;
	}
	int debugUnitDecodeThreads(size_t ui) const {
		return ui < units.size() ? units[ui].debugDecodeThreads : 0;
	}
	bool debugEnsureOpen(size_t ui) {
		if (ui >= units.size()) return false;
		ensureOpen(ui);
		return units[ui].open;
	}
	bool debugUnitWarm(size_t ui) const {
		return ui < units.size() && units[ui].warm;
	}
	void debugForgetWarm(size_t ui) {
		if (ui >= units.size() || !units[ui].warm) return;
		Unit& u = units[ui];
		u.freeWarm();
		u.freeBits();
		--warmCount;
		warmForget(ui);
	}
	bool debugFlatNegZeroDuration() {
		Unit::FlatLayoutBuilder b;
		b.beginCapture();
		if (!b.addCapture(0.5, -0.0, 3u, 2u, 1u)) return false;
		if (!b.finishCapture() || b.total != 1u) return false;
		Unit u;
		u.flat.swap(b.out);
		u.flatHybrid = true;
		u.liveCount = 1u;
		u.noteCount = 1u;
		if (u.flat.size() != 26u) return false;
		Unit::FlatHeaderInfo h;
		if (!u.flatParseHeader(u.flat.data(), u.flat.size(), h)) return false;
		if (h.slabCount != 1u || h.flags != 0u || h.totalNotes != 1u) return false;
		Unit::FlatSlab s;
		if (!u.flatReadSlab(h, 0u, u.flat.size(), s)) return false;
		if (s.hasDur || s.count != 1u) return false;
		const ChartNote n = u.flatSlabNote(s, 0u);
		return fvc6::bitsOf(n.pos) == fvc6::bitsOf(0.5)
			&& fvc6::bitsOf(n.dur) == 0ull
			&& n.idx == 3u && chart_typeOf(n) == 2u && chart_laneOf(n) == 1u;
	}
	bool debugDecodeUnitLeavesNoLazy(size_t ui) {
		if (ui >= units.size()) return false;
		units[ui].freeWarm();
		if (!decodeUnitLeaves(ui, false)) return false;
		units[ui].warm = true;
		return true;
	}
	bool debugStreamShardRecord(const fvc6::ParsedFileShardRecord& rec, double basePos,
			std::vector<fvc6::Note>& out) {
		out.clear();
		Unit u;
		u.noteCount = rec.noteCount;
		if (!streamShardIntoUnit(u, rec, basePos, nullptr, 0, true)) return false;
		if (u.lazyFused && !u.materializeAllLeaves()) return false;
		std::vector<ChartNote> flat;
		u.quadExport(flat);
		if (flat.size() != rec.noteCount) return false;
		out.reserve(flat.size());
		for (const ChartNote& cn : flat)
			out.push_back(fvc6::makeNote(cn.pos, cn.dur, cn.idx,
				chart_typeOf(cn), chart_laneOf(cn)));
		return true;
	}
#endif
private:

	void ensureOpen(size_t ui) {
		Unit& u = units[ui];
		if (u.open) {



			if (lru.empty() || lru.front() != ui)
				touch(ui);
			return;
		}
		if (u.warm) {


			if (u.lazyFused && !u.materializeAllLeaves()) {


				u.freeBlock();
				if (!decodeUnitLeaves(ui, false) || u.live() != u.noteCount) {
					u.freeBlock();
					u.noteCount = 0;
					rebuildTotals();
				}
			}
			u.open = true;
			u.dirty = false;
			u.warm = false;
			--warmCount;
			warmForget(ui);
			if (!u.fromFile && !u.imageIsFvc5 && !u.image.empty()) {


				std::vector<uint8_t>().swap(u.image);
				u.dirty = true;
			}
			if (!u.judgeReady || u.judge.size() != u.live()) {
				u.judge.init(u.live());
				u.hit.init(u.live());
				u.judgeReady = true;
			}
			++openCount;
			touch(ui);
			return;
		}
		{
			u.hlqtInit();







			bool ok = false;
			if (u.imageIsFvc5 && haveFile) {
				ok = fvc5_decodeSegLeaf(fileParsed, u.segIndex, u)
					&& u.live() == u.noteCount;
			}
			else {


				ok = decodeUnitLeaves(ui, false);
			}
			if (!ok) {
				u.freeBlock();
				std::vector<uint8_t>().swap(u.image);
				u.noteCount = 0;
				u.open = true;
				u.dirty = false;
				u.judge.init(0);
				u.hit.init(0);
				u.judgeReady = true;
				++openCount;
				rebuildTotals();
				touch(ui);
				return;
			}
			u.open = true;
			u.dirty = false;
			if (!u.fromFile && !u.imageIsFvc5 && !u.image.empty()) {


				std::vector<uint8_t>().swap(u.image);
				u.dirty = true;
			}
			if (!u.judgeReady || u.judge.size() != u.live()) {
				u.judge.init(u.live());
				u.hit.init(u.live());
				u.judgeReady = true;
			}
			++openCount;
		}
		touch(ui);
	}

	void closeUnit(Unit& u) {
		if (!u.open) return;
		if (u.dirty) {


			std::vector<ChartNote> flat;
			u.quadExport(flat);
			u.image = chart_encode_shard_image(flat);
			u.imageIsFvc5 = false;
			u.fromFile = false;
			u.segIndex = 0;
			u.noteCount = (uint64_t)u.live();
			if (!flat.empty()) u.startKey = chart_keyOf(flat.front());
		}
		else if (u.warm && u.imageIsFvc5) {



		}
		if (u.warm) { u.freeWarm(); --warmCount; }
		u.freeBlock();




		u.judge = std::move(BitArray());
		u.hit = std::move(BitArray());
		u.judgeReady = false;
		u.open = false;
		u.dirty = false;
		--openCount;
	}

	void closeAll() {
		for (Unit& u : units) {
			if (u.open) closeUnit(u);
			else {


				if (u.warm) { u.freeWarm(); --warmCount; }
				u.freeBits();
			}
		}
		lru.clear();
		warmLru.clear();
	}

	void rebuildTotals() {
		int64_t base = 0;
		for (Unit& u : units) { u.baseId = base; base += (int64_t)u.size(); }
		totalNotes = base;
	}

	size_t findUnitByPos(uint64_t pos) const {
		size_t lo = 0, hi = units.size();
		while (lo < hi) {
			const size_t mid = lo + (hi - lo) / 2;
			if (units[mid].startKey <= pos) lo = mid + 1;
			else hi = mid;
		}
		return lo == 0 ? units.size() : lo - 1;
	}



	size_t findUnitByDoublePos(double pos, bool forInsert) const {
		if (!fileSeekValid || !haveFile6 || units.empty()
			|| units.size() != fileParsed6.hdr.shardCount
			|| fileParsed6.seekOffsets.empty()) return SIZE_MAX;
		const uint64_t key = chart_keyOfPos(pos);
		if (key < units[0].startKey) return forInsert ? units.size() : 0;
		const uint32_t s = fileParsed6.shardForPosition(pos);
		if (s >= units.size()) return forInsert ? units.size() : 0;
		return (size_t)s;
	}

	size_t unitById(int64_t id) const {
		if (lastUnit < units.size()) {
			const Unit& c = units[lastUnit];
			if (id >= c.baseId && id < c.baseId + (int64_t)c.size()) return lastUnit;
		}
		size_t lo = 0, hi = units.size();
		while (lo < hi) {
			const size_t mid = lo + (hi - lo) / 2;
			if (units[mid].baseId <= id) lo = mid + 1;
			else hi = mid;
		}
		lastUnit = lo - 1;
		return lastUnit;
	}




	static inline bool corruptKindMatches(uint64_t k, uint32_t index, uint32_t lane,
			int32_t strumlineCount) {
		return (uint32_t)(k >> 32) == index
			&& chart_effective_lane((uint32_t)(k & 0xFFu), strumlineCount) == lane;
	}
	template <bool Reverse>
	int64_t findRangeMatchFallback(int64_t fromId, int64_t toId, uint32_t index,
			uint32_t lane, int32_t strumlineCount) {
		if (!Reverse) {
			for (int64_t i = fromId; i <= toId; ++i)
				if (corruptKindMatches(getNote_kind(i), index, lane, strumlineCount)) return i;
		} else {
			for (int64_t i = toId + 1; i-- > fromId; )
				if (corruptKindMatches(getNote_kind(i), index, lane, strumlineCount)) return i;
		}
		return -1;
	}
	void appendLaneIndexFallback(int64_t fromId, int64_t toId, int32_t strumlineCount,
			int32_t lane, int32_t index, std::vector<int64_t>& out) {
		for (int64_t i = fromId; i <= toId; ++i)
			if (corruptKindMatches(getNote_kind(i), (uint32_t)index, (uint32_t)lane,
				strumlineCount)) out.push_back(i);
	}



	// Cold file units whose whole shard has constant fields can be rejected
	// before decoding or warming the unit when lane/index cannot match.
	bool unitConstCannotMatch(const Unit& u, int32_t strumlineCount, int32_t lane,
			int32_t index) const {
		if (lane < 0 || index < 0) return false;
		if (u.open || u.warm || u.dirty || !u.image.empty()) return false;
		if (!u.fromFile || !haveFile6 || u.imageIsFvc5) return false;
		if (u.segIndex >= fileParsed6.hdr.shardCount
				|| u.segIndex >= fileParsed6.dirOwned.size()) return false;
		const fvc6::DirEntry& e = fileParsed6.dir[u.segIndex];
		if (e.noteCount != u.noteCount || e.noteCount == 0) return false;
		if (e.recordVersion != fvc6::kFileVersion && e.recordVersion != fvc6::kPlaneFileVersion) return false;
		if (e.recordVersion == fvc6::kFileVersion && e.normalCount != 0) return false;
		fvc6::ParsedFileShardRecord rec;
		if (!fvc6::fileShardRecordFromDir(fileParsed6, fileBytes.data(), u.segIndex, rec)) return false;
		uint8_t mask = 0;
		const uint8_t* meta = nullptr;
		if (rec.hybrid) {
			if (rec.normalCount != 0 || rec.denseCount == 0 || rec.denseBytes == 0
					|| rec.denseBytes > (uint64_t)SIZE_MAX || !rec.denseBody) return false;
			fvc6::ParsedFileShardRecord drec;
			if (!fvc6::parseFileShardRecord(rec.denseBody, (size_t)rec.denseBytes, drec)) return false;
			if (drec.meta.flags & fvc6::kFlagShardRaw) return false;
			mask = drec.meta.constMask;
			meta = drec.body;
		} else {
			if (rec.meta.flags & fvc6::kFlagShardRaw) return false;
			mask = rec.meta.constMask;
			meta = rec.body;
		}
		if (!meta || mask == 0) return false;
		const uint8_t* p = meta;
		if (mask & 1u) {
			const uint32_t cIdx = fvc6::readLE32(p);
			p += 4;
			if (cIdx != (uint32_t)index) return true;
		}
		if (mask & 2u) p += 3;
		if (mask & 4u) {
			const uint32_t cLane = *p;
			if ((int32_t)chart_effective_lane(cLane, strumlineCount) != lane) return true;
		}
		return false;
	}

	template <bool Reverse>
	int64_t findUnitRangeMatch(size_t ui, int64_t fromId, int64_t toId,
			uint32_t index, uint32_t lane, int32_t strumlineCount) {
		Unit& u = units[ui];
		const int64_t base = u.baseId;
		const int64_t end = base + (int64_t)u.size();
		if (end <= fromId || base > toId || end <= base) return -1;
		const int64_t loId = std::max(fromId, base);
		const int64_t hiId = std::min(toId, end - 1);
		if (loId > hiId) return -1;
		if (!u.open && !u.warm) {
			if (unitConstCannotMatch(u, strumlineCount, (int32_t)lane, (int32_t)index))
				return -1;
			if (!ensureWarm(ui))
				return findRangeMatchFallback<Reverse>(loId, hiId, index, lane, strumlineCount);
		}
		const size_t lo = (size_t)(loId - base);
		const size_t hi = (size_t)(hiId - base);
		int64_t found = -1;
		u.scanPlaneMatches<Reverse>(lo, hi, strumlineCount, (int32_t)lane, (int32_t)index,
			[&](size_t rank) { found = base + (int64_t)rank; return false; });
		return found;
	}

	void appendUnitLaneIndexMatches(size_t ui, int64_t fromId, int64_t toId,
			int32_t strumlineCount, int32_t lane, int32_t index,
			std::vector<int64_t>& out, bool corruptFallback) {
		Unit& u = units[ui];
		const int64_t base = u.baseId;
		const int64_t end = base + (int64_t)u.size();
		if (end <= fromId || base > toId || end <= base) return;
		const int64_t lo = std::max(fromId, base);
		const int64_t hi = std::min(toId, end - 1);
		if (lo > hi) return;
		if (!u.open && !u.warm) {
			if (unitConstCannotMatch(u, strumlineCount, lane, index)) return;
			if (!ensureWarm(ui)) {
				if (corruptFallback)
					appendLaneIndexFallback(lo, hi, strumlineCount, lane, index, out);
				return;
			}
		}
		u.collectLaneIndex(strumlineCount, lane, index,
			(size_t)(lo - base), (size_t)(hi - base), base, out);
	}



	template <bool Reverse>
	int64_t findRangeMatch(int64_t fromId, int64_t toId, uint32_t index, uint32_t lane,
			int32_t strumlineCount) {
		const int64_t len = (int64_t)size();
		if (fromId < 0) fromId = 0;
		if (toId >= len) toId = len - 1;
		if (fromId > toId) return -1;
		if (!Reverse) {
			size_t ui = unitById(fromId);
			for (; ui < units.size(); ++ui) {
				Unit& u = units[ui];
				const int64_t base = u.baseId;
				const int64_t end = base + (int64_t)u.size();
				if (end <= fromId) continue;
				if (base > toId) break;
				if (end <= base) continue;
				const int64_t found = findUnitRangeMatch<false>(ui, fromId, toId, index, lane,
					strumlineCount);
				if (found >= 0) return found;
			}
			return -1;
		}
		size_t ui = unitById(toId);
		for (;;) {
			Unit& u = units[ui];
			const int64_t base = u.baseId;
			const int64_t end = base + (int64_t)u.size();
			if (end > fromId && base <= toId && end > base) {
				const int64_t found = findUnitRangeMatch<true>(ui, fromId, toId, index, lane,
					strumlineCount);
				if (found >= 0) return found;
			}
			if (ui == 0 || base <= fromId) break;
			--ui;
		}
		return -1;
	}

	double positionAtId(int64_t id) {
		const size_t ui = unitById(id);
		Unit& u = units[ui];
		if (!u.open && !u.warm) {
			if (!ensureWarm(ui)) return 0.0;
		}
		return u.positionAtRank((size_t)(id - u.baseId));
	}

	void appendLaneIndexMatches(int64_t fromId, int64_t toId, int32_t strumlineCount,
			int32_t lane, int32_t index, std::vector<int64_t>& out,
			bool corruptFallback = true) {
		if (fromId < 0) fromId = 0;
		if (toId >= totalNotes) toId = totalNotes - 1;
		if (fromId > toId) return;
		size_t ui = unitById(fromId);
		for (; ui < units.size(); ++ui) {
			Unit& u = units[ui];
			const int64_t base = u.baseId;
			const int64_t end = base + (int64_t)u.size();
			if (end <= fromId) continue;
			if (base > toId) break;
			if (end <= base) continue;
			appendUnitLaneIndexMatches(ui, fromId, toId, strumlineCount, lane, index, out,
				corruptFallback);
		}
	}

public:
	ShardedNoteStore() = default;
	~ShardedNoteStore() = default;
	ShardedNoteStore(const ShardedNoteStore&) = delete;
	ShardedNoteStore& operator=(const ShardedNoteStore&) = delete;



	size_t unitIdOf(int64_t id) const {
		if (id < 0 || units.empty()) return SIZE_MAX;
		const size_t ui = unitById(id);
		if (ui >= units.size()) return SIZE_MAX;
		if (id < units[ui].baseId || id >= units[ui].baseId + (int64_t)units[ui].size())
			return SIZE_MAX;
		return ui;
	}

















	void postRemoveOpenShards() {


	}

	int64_t size() const { return totalNotes; }
	bool empty() const { return totalNotes == 0; }
	size_t shardCount() const { return units.size(); }
	size_t openShardCount() const { return openCount; }


	void setEditorBudget(bool on) { editorBudget = on; }













	size_t unitForPos(double pos) const {
		if (units.empty()) return SIZE_MAX;
		const size_t fast = findUnitByDoublePos(pos, false);
		if (fast != SIZE_MAX) return fast;
		const uint64_t key = chart_keyOfPos(pos);
		size_t ui = findUnitByPos(key);
		if (ui >= units.size()) ui = 0;
		return ui;
	}


	int64_t lowerBoundPos(double target) {
		const int64_t len = (int64_t)size();
		if (len <= 0) return 0;
		const uint64_t targetKey = chart_keyOfPos(target);
		size_t ui = unitForPos(target);
		if (ui == SIZE_MAX) return 0;
		for (; ui < units.size(); ++ui) {
			Unit& u = units[ui];
			const int64_t base = u.baseId;



			if (targetKey < u.startKey) return base;
			if (!u.open && !u.warm) {
				if (!ensureWarm(ui)) {

					if (0.0 < target) continue;
					return base;
				}
			}
			const size_t slot = u.lowerBoundInUnit(target);
			if (slot < u.size()) return base + (int64_t)slot;


		}
		return len;
	}


	int64_t upperBoundPos(double target) {
		const int64_t len = (int64_t)size();
		if (len <= 0) return 0;
		const uint64_t targetKey = chart_keyOfPos(target);
		size_t ui = unitForPos(target);
		if (ui == SIZE_MAX) return 0;
		for (; ui < units.size(); ++ui) {
			Unit& u = units[ui];
			const int64_t base = u.baseId;


			if (targetKey < u.startKey) return base;
			if (!u.open && !u.warm) {
				if (!ensureWarm(ui)) {
					if (0.0 <= target) continue;
					return base;
				}
			}
			const size_t slot = u.upperBoundInUnit(target);
			if (slot < u.size()) return base + (int64_t)slot;
		}
		return len;
	}

	struct NearWindow {
		int64_t firstId = 0;
		int64_t midId = 0;
		int64_t endId = 0;
		size_t ui = SIZE_MAX;
		int64_t base = 0;
		bool singleUnit() const { return ui != SIZE_MAX; }
	};




	bool nearWindow(double loPos, double position, double hiPos,
			bool needMid, NearWindow& w) {
		const int64_t len = (int64_t)size();
		if (len <= 0) return false;
		w = NearWindow();
		w.firstId = lowerBoundPos(loPos);
		if (w.firstId >= len) return false;
		w.midId = w.firstId;
		w.endId = w.firstId;
		const size_t firstUi = unitById(w.firstId);
		if (firstUi < units.size()) {
			const Unit& u = units[firstUi];
			const int64_t base = u.baseId;
			if ((u.open || u.warm) && w.firstId >= base
					&& w.firstId < base + (int64_t)u.size()) {
				const uint64_t hiKey = chart_keyOfPos(hiPos);
				if (firstUi + 1 >= units.size() || hiKey < units[firstUi + 1].startKey) {
					const int64_t endId = base + (int64_t)u.upperBoundInUnit(hiPos);
					if (endId <= w.firstId) return false;
					w.endId = endId;
					if (needMid) {
						int64_t midId = base + (int64_t)u.lowerBoundInUnit(position);
						if (midId < w.firstId) midId = w.firstId;
						if (midId > endId) midId = endId;
						w.midId = midId;
					}
					w.ui = firstUi;
					w.base = base;
					return true;
				}
			}
		}
		w.endId = upperBoundPos(hiPos);
		if (w.endId <= w.firstId) return false;
		if (needMid) {
			w.midId = lowerBoundPos(position);
			if (w.midId < w.firstId) w.midId = w.firstId;
			if (w.midId > w.endId) w.midId = w.endId;
		}
		return true;
	}



	int64_t findNoteAt(uint32_t index, uint32_t lane, double position, int32_t strumlineCount) {
		const int64_t len = (int64_t)size();
		if (len <= 0) return -1;
		const uint64_t targetKey = chart_keyOfPos(position);
		size_t ui = unitForPos(position);
		if (ui == SIZE_MAX) return -1;
		for (; ui < units.size(); ++ui) {
			Unit& u = units[ui];
			const int64_t base = u.baseId;
			if (targetKey < u.startKey) return -1;
			if (u.size() == 0) continue;
			if (!u.open && !u.warm) {
				if (!ensureWarm(ui)) {
					if (position > 0.0) continue;
					for (int64_t i = base; i < len; ++i) {
						const double p = getNote_pos(i);
						if (p != position) break;
						const uint64_t k = getNote_kind(i);
						if ((uint32_t)(k >> 32) != index) continue;
						if (chart_effective_lane((uint32_t)(k & 0xFFu), strumlineCount) != lane)
							continue;
						return i;
					}
					return -1;
				}
			}
			const int64_t r = u.findNoteAt(index, lane, position, strumlineCount);
			if (r >= 0) return base + r;
			if (u.lastPos() > position) return -1;
		}
		return -1;
	}

	int64_t findNoteNear(int32_t index, int32_t lane, double position, double tolerance,
			int32_t strumlineCount) {
		const int64_t len = (int64_t)size();
		if (len <= 0) return -1;
		const double loPos = position - tolerance;
		const double hiPos = position + tolerance;
		NearWindow w;
		if (!nearWindow(loPos, position, hiPos, true, w)) return -1;
		int64_t right = -1;
		int64_t left = -1;
		if (w.singleUnit()) {
			if (w.midId < w.endId)
				right = findUnitRangeMatch<false>(w.ui, w.midId, w.endId - 1,
					(uint32_t)index, (uint32_t)lane, strumlineCount);
			if (right >= 0 && positionAtId(right) == position) return right;
			if (w.midId > w.firstId)
				left = findUnitRangeMatch<true>(w.ui, w.firstId, w.midId - 1,
					(uint32_t)index, (uint32_t)lane, strumlineCount);
		} else {
			if (w.midId < w.endId)
				right = findRangeMatch<false>(w.midId, w.endId - 1, (uint32_t)index,
					(uint32_t)lane, strumlineCount);
			if (right >= 0 && positionAtId(right) == position) return right;
			if (w.midId > w.firstId)
				left = findRangeMatch<true>(w.firstId, w.midId - 1, (uint32_t)index,
					(uint32_t)lane, strumlineCount);
		}



		if (left >= 0 && left > w.firstId) {
			const double pLeft = positionAtId(left);
			if (positionAtId(left - 1) == pLeft) {
				const int64_t runStart = lowerBoundPos(pLeft);
				const int64_t earliest = findRangeMatch<false>(
					std::max(runStart, w.firstId), left, (uint32_t)index, (uint32_t)lane,
					strumlineCount);
				if (earliest >= 0) left = earliest;
			}
		}
		int64_t best = -1;
		double bestDist = 0.0;
		if (left >= 0) {
			const double p = positionAtId(left);
			best = left;
			bestDist = p > position ? p - position : position - p;
		}
		if (right >= 0) {
			const double p = positionAtId(right);
			const double d = p > position ? p - position : position - p;
			if (best < 0 || d < bestDist) {
				best = right;
				bestDist = d;
			}
		}
		return best;
	}

	int64_t findNotesNear(int32_t index, int32_t lane, double position, double tolerance,
			int32_t strumlineCount, std::vector<int64_t>& out) {
		out.clear();
		const int64_t len = (int64_t)size();
		if (len <= 0) return 0;
		const double loPos = position - tolerance;
		const double hiPos = position + tolerance;
		NearWindow w;
		if (!nearWindow(loPos, position, hiPos, false, w)) return 0;
		if (w.singleUnit()) {
			appendUnitLaneIndexMatches(w.ui, w.firstId, w.endId - 1, strumlineCount, lane, index,
				out, true);
			return (int64_t)out.size();
		}
		appendLaneIndexMatches(w.firstId, w.endId - 1, strumlineCount, lane, index, out, true);
		return (int64_t)out.size();
	}





	void clearJudged() {
		for (size_t ui = 0; ui < units.size(); ++ui) {
			Unit& u = units[ui];
			if (u.judgeReady)
				u.judge.zero();
		}
	}

	void clear() {
		units.clear();
		units.shrink_to_fit();
		totalNotes = 0;
		lastUnit = 0;
		openCount = 0;
		lru.clear();
		warmCount = 0;
		warmLru.clear();
		haveFile = false;
		haveFile6 = false;
		fileSeekValid = false;
		std::vector<uint8_t>().swap(fileBytes);
		fileParsed = Fvc5Parsed();
		fileParsed6 = fvc6::ParsedFile();
		decodeScratch = fvc6::DecodeScratch();
		modifiedBits = BitArray();
	}




	double getNote_pos(int64_t id) {
		const size_t ui = unitById(id);
		Unit& u = units[ui];
		const size_t slot = (size_t)(id - u.baseId);
		if (u.open || u.warm) return u.note(slot).pos;
		if (!ensureWarm(ui)) return 0.0;
		return u.note(slot).pos;
	}
	double getNote_dur(int64_t id) {
		const size_t ui = unitById(id);
		Unit& u = units[ui];
		const size_t slot = (size_t)(id - u.baseId);
		if (u.open || u.warm) return u.note(slot).dur;
		if (!ensureWarm(ui)) return 0.0;
		return u.note(slot).dur;
	}
	uint64_t getNote_kind(int64_t id) {
		const size_t ui = unitById(id);
		Unit& u = units[ui];
		const size_t slot = (size_t)(id - u.baseId);
		if (u.open || u.warm) return chart_kindOf(u.note(slot));
		if (!ensureWarm(ui)) return 0;
		return chart_kindOf(u.note(slot));
	}



	bool getNoteFields(int64_t id, double& pos, double& dur, uint64_t& kind) {
		const size_t ui = unitById(id);
		Unit& u = units[ui];
		const size_t slot = (size_t)(id - u.baseId);
		if (u.open || u.warm) {
			const ChartNote n = u.note(slot);
			pos = n.pos;
			dur = n.dur;
			kind = chart_kindOf(n);
			return true;
		}
		if (!ensureWarm(ui)) { pos = 0.0; dur = 0.0; kind = 0; return false; }
		const ChartNote n = u.note(slot);
		pos = n.pos;
		dur = n.dur;
		kind = chart_kindOf(n);
		return true;
	}

	bool getNoteFieldsNoExpand(int64_t id, double& pos, double& dur, uint64_t& kind) {
		const size_t ui = unitById(id);
		Unit& u = units[ui];
		const size_t slot = (size_t)(id - u.baseId);
		if (!u.open && !u.warm) {
			if (!ensureWarm(ui)) { pos = 0.0; dur = 0.0; kind = 0; return false; }
		}
		const ChartNote n = u.noteNoExpand(slot);
		pos = n.pos;
		dur = n.dur;
		kind = chart_kindOf(n);
		return true;
	}





	void collectRangeMatches(int32_t strumlineCount, int32_t lane, int32_t index,
			int64_t fromId, int64_t toId, std::vector<int64_t>& out, int64_t& outLen) {
		out.clear();
		outLen = 0;
		if (totalNotes <= 0 || lane < 0 || index < 0) return;
		if (fromId < 0) fromId = 0;
		if (toId >= totalNotes) toId = totalNotes - 1;
		if (fromId > toId) return;
		appendLaneIndexMatches(fromId, toId, strumlineCount, lane, index, out, false);
		outLen = (int64_t)out.size();
	}



	bool getJudge(int64_t id) {
		const size_t ui = unitById(id);

		Unit& u = units[ui];
		u.ensureBits();
		return u.judge.get((size_t)(id - u.baseId));
	}

	void setJudge(int64_t id, bool value) {
		const size_t ui = unitById(id);

		Unit& u = units[ui];
		u.ensureBits();
		u.judge.set((size_t)(id - u.baseId), value);
	}

	void setHit(int64_t id, bool value) {
		const size_t ui = unitById(id);

		Unit& u = units[ui];
		u.ensureBits();
		u.hit.set((size_t)(id - u.baseId), value);
	}

	bool getHit(int64_t id) {
		const size_t ui = unitById(id);

		Unit& u = units[ui];
		u.ensureBits();
		return u.hit.get((size_t)(id - u.baseId));
	}

	int getJudgeState(int64_t id) {
		const size_t ui = unitById(id);
		Unit& u = units[ui];
		u.ensureBits();
		const size_t slot = (size_t)(id - u.baseId);
		return (u.judge.get(slot) ? 1 : 0) | (u.hit.get(slot) ? 2 : 0);
	}

	bool fillSoaPacked(int64_t start, int64_t count, bool includeDuration, double* dst) {
		if (count <= 0) return true;
		if (count > totalNotes || start < 0 || start > totalNotes - count) return false;
		size_t ui = unitById(start);
		int64_t id = start;
		int64_t done = 0;
		while (done < count) {
			if (ui >= units.size()) return false;
			Unit& u = units[ui];
			const int64_t base = u.baseId;
			const int64_t end = base + (int64_t)u.size();
			if (end <= id) { ++ui; continue; }
			if (id < base) return false;
			if (!u.open && !u.warm) {
				if (!ensureWarm(ui)) return false;
			}
			const size_t lo = (size_t)(id - base);
			int64_t avail = end - id;
			if (avail > count - done) avail = count - done;
			const size_t take = (size_t)avail;
			double* out = dst + (size_t)done * 3u;
			if (!(u.flatHybrid && u.flatFillPacked(lo, take, includeDuration, out))) {
				for (size_t j = 0; j < take; ++j) {
					const ChartNote cn = u.note(lo + j);
					const size_t off = j * 3u;
					out[off] = cn.pos;
					out[off + 1u] = includeDuration ? cn.dur : 0.0;
					uint64_t kind = chart_kindOf(cn);
					double kd = 0.0;
					std::memcpy(&kd, &kind, 8);
					out[off + 2u] = kd;
				}
			}
			id += (int64_t)take;
			done += (int64_t)take;
		}
		return true;
	}







	size_t routeOf(double pos) const {
		const size_t fast = findUnitByDoublePos(pos, true);
		if (fast != SIZE_MAX) return fast;
		return findUnitByPos(chart_keyOfPos(pos));
	}





	size_t shardLowerBound(size_t ui, double pos) {
		ensureOpen(ui);
		return units[ui].quadUpperBound(pos);
	}









	void insertPlanned(size_t ui, size_t slot, const ChartNote* cns, size_t m) {
		ensureOpen(ui);
		fileSeekValid = false;
		Unit& u = units[ui];



		u.judge.insertRun(slot, m);
		u.hit.insertRun(slot, m);
		u.quadInsertRun(slot, cns, m);
		u.dirty = true;
		modifiedBits.set(ui, true);
	}




	void rebuildAccounting(const std::vector<size_t>& touchedShards) {
		rebuildTotals();
		for (size_t ui : touchedShards)
			if (units[ui].open) touch(ui);
	}


	int64_t shardBaseId(size_t ui) const { return units[ui].baseId; }

	int64_t add(const ChartNote& cn) {
		const uint64_t pos = chart_keyOf(cn);
		size_t ui = findUnitByDoublePos(cn.pos, true);
		if (ui == SIZE_MAX) ui = findUnitByPos(pos);
		fileSeekValid = false;
		if (ui == units.size()) {
			Unit u;
			u.startKey = pos - (pos % SHARD_TICKS());
			u.open = true;
			u.dirty = true;
			u.noteCount = 0;
			u.judge.init(0);
			u.hit.init(0);
			units.insert(units.begin(), std::move(u));
			for (size_t& idx : lru) ++idx;
			for (size_t& idx : warmLru) ++idx;
			modifiedBits.insert(0, true);
			++openCount;
			rebuildTotals();
			lastUnit = 0;
			ui = 0;
			touch(0);
		}
		else {
			ensureOpen(ui);
			if (ui + 1 == units.size() && units[ui].live() != 0) {
				const uint64_t maxPos = chart_keyOf(units[ui].note(units[ui].live() - 1));
				if (pos > maxPos && pos - units[ui].startKey >= SHARD_TICKS()) {
					Unit nu;
					nu.startKey = pos - (pos % SHARD_TICKS());
					nu.baseId = units[ui].baseId + (int64_t)units[ui].size();
					nu.open = true;
					nu.dirty = true;
					nu.noteCount = 0;
					nu.judge.init(0);
					nu.hit.init(0);
					units.push_back(std::move(nu));
					modifiedBits.insert(units.size() - 1, true);
					++openCount;
					ui = units.size() - 1;
					lastUnit = ui;
					touch(ui);
				}
			}
		}
		ensureOpen(ui);
		Unit& u = units[ui];




		const size_t slot = u.quadInsert(cn);
		if (u.warm) u.freeWarm();
		u.dirty = true;
		modifiedBits.set(ui, true);
		++totalNotes;
		for (size_t k = ui + 1; k < units.size(); ++k) ++units[k].baseId;
		lastUnit = ui;
		return u.baseId + (int64_t)slot;
	}






	int64_t insertAtId(int64_t id, const ChartNote& cn) {
		if (id < 0 || id >= totalNotes) return add(cn);
		fileSeekValid = false;
		size_t ui = unitById(id);
		ensureOpen(ui);
		Unit& u = units[ui];
		const size_t slot = (size_t)(id - u.baseId);







		if (u.judgeReady) {
			if (u.judge.size() == u.live() && u.hit.size() == u.live()) {
				u.judge.insertRun(slot, 1);
				u.hit.insertRun(slot, 1);
			} else {
				u.judge.init(u.live());
				u.hit.init(u.live());
			}
		}
		u.quadInsertRun(slot, &cn, 1);
		if (u.warm) u.freeWarm();
		u.dirty = true;
		modifiedBits.set(ui, true);
		++totalNotes;
		for (size_t k = ui + 1; k < units.size(); ++k) ++units[k].baseId;
		lastUnit = ui;
		return id;
	}






	void mirrorIndex(int64_t id, int32_t sum) {
		fileSeekValid = false;
		const size_t ui = unitById(id);
		ensureOpen(ui);
		Unit& u = units[ui];
		const size_t slot = (size_t)(id - u.baseId);
		ChartNote n = u.note(slot);
		n.idx = (uint32_t)sum - n.idx;
		u.setNote(slot, n);

		u.dirty = true;
		modifiedBits.set(ui, true);
	}






	void shiftNote(int64_t id, int32_t dIndex, int32_t dLane, int32_t mania,
	    int32_t strumlineCount) {
		fileSeekValid = false;
		const size_t ui = unitById(id);
		ensureOpen(ui);
		Unit& u = units[ui];
		const size_t slot = (size_t)(id - u.baseId);
		ChartNote n = u.note(slot);


		auto wrapMod = [](int64_t v, int64_t m) -> int64_t {
			const int64_t r = v % m;
			return r < 0 ? r + m : r;
		};
		n.idx = (uint32_t)wrapMod((int64_t)n.idx + dIndex, mania);
		const uint32_t lane = n.kindLo & 0xFFu;
		const uint32_t newLane = (uint32_t)wrapMod((int64_t)lane + dLane, strumlineCount);
		n.kindLo = (n.kindLo & ~0xFFu) | newLane;
		u.setNote(slot, n);

		u.dirty = true;
		modifiedBits.set(ui, true);
	}

	void remove(int64_t id) {
		fileSeekValid = false;
		const size_t ui = unitById(id);
		ensureOpen(ui);
		Unit& u = units[ui];
		const size_t slot = (size_t)(id - u.baseId);
		u.quadErase(slot);
		if (u.warm) u.freeWarm();
		u.dirty = true;
		modifiedBits.set(ui, true);
		--totalNotes;
		const bool gone = (u.live() == 0);
		if (gone) {
			for (size_t k = 0; k < lru.size(); ) {
				if (lru[k] == ui) { lru.erase(lru.begin() + (long)k); continue; }
				if (lru[k] > ui) --lru[k];
				++k;
			}
			for (size_t k = 0; k < warmLru.size(); ) {
				if (warmLru[k] == ui) { warmLru.erase(warmLru.begin() + (long)k); continue; }
				if (warmLru[k] > ui) --warmLru[k];
				++k;
			}
			if (u.warm) { u.freeWarm(); --warmCount; }
			u.freeBlock();

			u.judge = std::move(BitArray());
			u.hit = std::move(BitArray());
			if (u.open) { u.open = false; --openCount; }
			u.dirty = false;
			units.erase(units.begin() + ui);
			modifiedBits.erase(ui);
		}
		for (size_t k = (gone ? ui : ui + 1); k < units.size(); ++k) --units[k].baseId;
		lastUnit = 0;
	}

	void adoptSegments(std::vector<Segment>&& segs) {
		clear();
		units.reserve(segs.size());
		int64_t base = 0;
		for (Segment& s : segs) {
			Unit u;
			u.startKey = s.startKey;
			u.noteCount = s.noteCount;
			u.baseId = base;
			base += (int64_t)s.noteCount;
			u.image = std::move(s.image);
			u.imageIsFvc5 = s.imageIsFvc5;
			u.fromFile = s.fromFile;
			u.segIndex = s.segIndex;
			units.push_back(std::move(u));
		}
		totalNotes = base;
		modifiedBits.init(units.size());
	}




	void adoptCold(std::vector<uint8_t>&& bytes, Fvc5Parsed& P, std::vector<Segment>&& segs) {
		adoptSegments(std::move(segs));
		fileBytes = std::move(bytes);
		Fvc5Parsed fresh;
		if (!fvc5_parse(fileBytes.data(), fileBytes.size(), fresh)) {
			haveFile = false;
			return;
		}
		fileParsed = std::move(fresh);
		haveFile = true;







		for (size_t ui = 0; ui < units.size(); ++ui) {
			Unit& u = units[ui];
			if (!u.imageIsFvc5 || !haveFile) continue;
			ChartNote first;
			if (fvc5_firstNote(fileParsed, u.segIndex, first))
				u.startKey = chart_keyOfPos(first.pos);
		}
	}




	void adoptColdFvc6(std::vector<uint8_t>&& bytes, fvc6::ParsedFile& P, std::vector<Segment>&& segs) {
		adoptSegments(std::move(segs));
		fileBytes = std::move(bytes);



		fileParsed6 = std::move(P);
		fileParsed6.dir = fileParsed6.dirOwned.empty() ? nullptr : fileParsed6.dirOwned.data();
		if (!fileParsed6.ok || fileParsed6.dirOwned.size() != fileParsed6.hdr.shardCount
				|| fileParsed6.offsets.size() != fileParsed6.hdr.shardCount) {
			haveFile6 = false;
			fileParsed6 = fvc6::ParsedFile();
			return;
		}
		haveFile6 = true;
		fileSeekValid = !fileParsed6.seekOffsets.empty()
			&& fileParsed6.hdr.shardCount == units.size();
		for (size_t ui = 0; ui < units.size(); ++ui) {
			Unit& u = units[ui];
			if (!u.fromFile || u.segIndex >= fileParsed6.hdr.shardCount) continue;
			u.startKey = chart_keyOfPos(fileParsed6.dir[u.segIndex].basePos());
		}
		prewarmLoadedFvc6();
	}

	bool writeTo(const char* path) {
		std::vector<uint8_t> out;
		if (!snapshotTo(out)) return false;
		std::ofstream fout(path, std::ios::binary | std::ios::trunc);
		if (!fout) return false;
		fout.write(reinterpret_cast<const char*>(out.data()),
			(std::streamsize)out.size());
		return fout.good();
	}








	int64_t streamSnapshotMinNotes() const {
#ifdef CHART_FILE_TEST
		if (const char* s = std::getenv("FVC6_STREAM_SNAPSHOT_MIN")) {
			char* end = nullptr;
			const long long v = std::strtoll(s, &end, 10);
			if (end && end != s && *end == '\0' && v > 0) return (int64_t)v;
		}
#endif
		return STREAM_SNAPSHOT_MIN_NOTES;
	}

private:
	template <class Emit>
	bool visitUnitNotes(size_t ui, Emit&& emit) {
		Unit& u = units[ui];
		if (!u.open && !u.warm) {
			if (!ensureWarm(ui)) return false;
		}
		size_t emitted = 0;
		if (u.flatHybrid) {
			if (!u.flatEmitEdited(0, nullptr, 0, false, 0, false, 0, ChartNote{},
					[&](const ChartNote& n) {
						if (!emit(n.pos, n.dur, n.idx, n.kindLo)) return false;
						++emitted;
						return true;
					})) return false;
		}
		else if (u.lazyFused) {
			const uint64_t n = u.lazyN;
			size_t ri = 0;
			uint64_t runEnd = u.lazyRuns.empty() ? 0u
				: u.lazyRuns[0].start + u.lazyRuns[0].len;
			for (uint64_t at = 0; at < n; ++at) {
				while (ri < u.lazyRuns.size() && at >= runEnd) {
					++ri;
					if (ri < u.lazyRuns.size())
						runEnd = u.lazyRuns[ri].start + u.lazyRuns[ri].len;
				}
				const double dur = ri < u.lazyRuns.size() ? u.lazyRuns[ri].dur : 0.0;
				const int64_t tick = u.lazyTick0
					+ (int64_t)((uint64_t)at * (uint64_t)u.lazyGap);
				const double pos = fvc6::posOfTick(tick);
				const uint32_t idx = u.idxConst() ? u.constIdx : (uint32_t)u.lazyIdx[at];
				const uint32_t la = u.laneConst() ? u.constLane : (uint32_t)u.lazyLane[at];
				if (!emit(pos, dur, idx, u.lazyTypeKind | (la & 0xFFu))) return false;
				++emitted;
			}
		}
		else {
			for (size_t li = 0; li < u.leaves.size(); ++li) {
				const Unit::Leaf& lf = u.leaves[li];
				if (lf.lazyCount != 0) return false;
				const size_t n = lf.pos.size();
				for (size_t i = 0; i < n; ++i) {
					const double dur = u.durConst() ? u.constDur : lf.dur[i];
					const uint32_t idx = u.idxConst() ? u.constIdx : lf.idx[i];
					const uint32_t ty = u.typeConst() ? u.constType : lf.type[i];
					const uint32_t la = u.laneConst() ? u.constLane : (uint32_t)lf.lane[i];
					if (!emit(lf.pos[i], dur, idx, ((ty & 0xFFFFFFu) << 8) | (la & 0xFFu)))
						return false;
					++emitted;
				}
			}
		}
		return emitted == u.size();
	}

	bool snapshotStreamingTo(std::vector<uint8_t>& out) {
		out.clear();
		std::vector<uint64_t> globalDur;
		if (haveFile6) globalDur = fileParsed6.globalDurBits;
		std::sort(globalDur.begin(), globalDur.end());
		globalDur.erase(std::unique(globalDur.begin(), globalDur.end()), globalDur.end());
		std::unordered_set<uint64_t> durSet;
		bool durSetMode = false;
		const size_t kMaxLinearDur = 64;
		if (globalDur.size() > kMaxLinearDur) {
			durSet.insert(globalDur.begin(), globalDur.end());
			durSetMode = true;
		}
		auto addDur = [&](uint64_t db) {
			if (!durSetMode) {
				auto it = std::lower_bound(globalDur.begin(), globalDur.end(), db);
				if (it == globalDur.end() || *it != db) {
					globalDur.insert(it, db);
					if (globalDur.size() > kMaxLinearDur) {
						durSet.insert(globalDur.begin(), globalDur.end());
						durSetMode = true;
					}
				}
			}
			else {
				durSet.insert(db);
			}
		};
		bool valid = true, havePrev = false, first = true;
		double prevPos = 0.0;
		uint64_t count = 0;
		int64_t baseSecond = 0, lastSecond = 0;
		for (size_t ui = 0; ui < units.size() && valid; ++ui) {
			const bool ok = visitUnitNotes(ui,
				[&](double pos, double dur, uint32_t, uint32_t) -> bool {
					if (!std::isfinite(pos) || !std::isfinite(dur) || !(dur >= 0.0)) {
						valid = false;
						return false;
					}
					if (havePrev && pos < prevPos) {
						valid = false;
						return false;
					}
					if (first) {
						if (!fvc6::secondOfPos(pos, baseSecond)) { valid = false; return false; }
						first = false;
					}
					prevPos = pos;
					havePrev = true;
					++count;
					if (dur > 0.0) addDur(fvc6::bitsOf(dur));
					return true;
				});
			if (!ok) return false;
		}
		if (!valid || count == 0 || count != (uint64_t)totalNotes) return false;
		if (durSetMode) {
			globalDur.assign(durSet.begin(), durSet.end());
			std::sort(globalDur.begin(), globalDur.end());
		}
		if (!fvc6::secondOfPos(prevPos, lastSecond) || lastSecond < baseSecond) return false;
		const uint64_t seekCount = (uint64_t)(lastSecond - baseSecond) + 1;
		if (seekCount > (fvc6::kMaxNoteCount - sizeof(fvc6::FileHeader)) / 8ull) return false;
		if (seekCount > (uint64_t)(SIZE_MAX / sizeof(uint64_t))) return false;
		const uint64_t seekTableBytes = seekCount * 8ull;
		const uint64_t dataOffset = (uint64_t)sizeof(fvc6::FileHeader) + seekTableBytes;
		if (dataOffset > fvc6::kMaxNoteCount) return false;
		if (globalDur.size() > fvc6::kMaxNoteCount) return false;
		std::vector<uint8_t> globalBlock;
		globalBlock.insert(globalBlock.end(), { 'F', 'G', 'D', '1' });
		fvc6::putVar(globalBlock, globalDur.size());
		for (uint64_t b : globalDur) fvc6::appendLE64(globalBlock, b);
		fvc6::appendLE16(globalBlock, fvc6::crc16ccitt(globalBlock.data(), globalBlock.size()));
		if ((uint64_t)globalBlock.size() > fvc6::kMaxNoteCount - dataOffset) return false;
		const uint64_t* gdur = globalDur.empty() ? nullptr : globalDur.data();
		const double unit = fvc6::kShardUnitSeconds;
		const double shardUnit = (double)STREAM_SAVE_SPAN_UNITS * unit;
		std::vector<uint64_t> seekOffsets((size_t)seekCount, 0);
		try {
			out.resize((size_t)(dataOffset + globalBlock.size()), 0);
		} catch (...) {
			out.clear();
			return false;
		}
		if (!globalBlock.empty())
			std::memcpy(out.data() + (size_t)dataOffset, globalBlock.data(), globalBlock.size());
		std::vector<fvc6::Note> bucket, normalPart, densePart;
		std::vector<uint8_t> shardBlob;
		fvc6::FileShardMeta shardMeta;
		uint64_t cursor = (uint64_t)out.size();
		double curBase = 0.0, curEnd = 0.0, prevEnd = 0.0;
		bool haveShard = false;
		uint32_t shardCount = 0;
		bool havePrevGroup = false;
		double prevGroupPos = 0.0;
		auto flushShard = [&](bool hasNext, double nextPos) -> bool {
			if (bucket.empty()) return true;
			normalPart.clear();
			densePart.clear();
			const size_t nb = bucket.size();
			size_t i = 0;
			while (i < nb) {
				const double p = bucket[i].pos;
				size_t j = i + 1;
				while (j < nb && bucket[j].pos == p) ++j;
				bool hasN = hasNext;
				double nPos = nextPos;
				if (j < nb) {
					hasN = true;
					nPos = bucket[j].pos;
				}
				const bool hasP = (i > 0) || havePrevGroup;
				const double pPos = i > 0 ? bucket[i - 1].pos : prevGroupPos;
				std::vector<fvc6::Note>& dst = fvc6::hybridGroupIsNormal(bucket.data() + i, j - i,
						hasN, nPos, hasP, pPos) ? normalPart : densePart;
				dst.insert(dst.end(), bucket.begin() + (ptrdiff_t)i, bucket.begin() + (ptrdiff_t)j);
				i = j;
			}
			if (!fvc6::encodeHybridShard(
					normalPart.empty() ? nullptr : normalPart.data(), normalPart.size(),
					densePart.empty() ? nullptr : densePart.data(), densePart.size(),
					curBase, gdur, globalDur.size(), shardBlob, shardMeta)) return false;
			if (shardBlob.empty() || (uint64_t)shardBlob.size() > fvc6::kMaxNoteCount) return false;
			if (haveShard && curBase < prevEnd) return false;
			if (shardCount == 0xFFFFFFFFu) return false;
			const uint64_t off = cursor;
			if (off > fvc6::kMaxNoteCount - (uint64_t)shardBlob.size()) return false;
			const double endPos = curBase + shardUnit;
			int64_t sec = 0;
			if (!fvc6::secondOfPos(curBase, sec)) return false;
			int guard = 0;
			for (; guard < 16 && (double)sec < endPos; ++sec, ++guard) {
				if (sec < baseSecond) continue;
				if (sec > lastSecond) break;
				const uint64_t b = (uint64_t)(sec - baseSecond);
				if (b >= seekCount) return false;
				if (seekOffsets[(size_t)b] == 0) seekOffsets[(size_t)b] = off;
			}
			try {
				out.insert(out.end(), shardBlob.begin(), shardBlob.end());
			} catch (...) {
				return false;
			}
			cursor = (uint64_t)out.size();
			prevEnd = endPos;
			haveShard = true;
			++shardCount;
			havePrevGroup = true;
			prevGroupPos = bucket.back().pos;
			bucket.clear();
			return true;
		};
		bool emitOk = true;
		uint64_t emitted = 0;
		std::vector<std::pair<size_t, uint64_t>> startUpdates;
		for (size_t ui = 0; ui < units.size() && emitOk; ++ui) {
			bool unitFirst = true;
			const bool ok = visitUnitNotes(ui,
				[&](double pos, double dur, uint32_t idx, uint32_t kindLo) -> bool {
					if (!bucket.empty() && pos >= curEnd) {
						if (!flushShard(true, pos)) { emitOk = false; return false; }
					}
					if (bucket.empty()) {
						double base = std::floor(pos / shardUnit) * shardUnit;
						if (haveShard && base < prevEnd) base = prevEnd;
						if (base > pos) base = pos;
						curBase = base;
						curEnd = base + shardUnit;
					}
					if (unitFirst) {
						startUpdates.push_back({ ui, chart_keyOfPos(pos) });
						unitFirst = false;
					}
					fvc6::Note cn;
					cn.pos = pos; cn.dur = dur; cn.idx = idx; cn.kindLo = kindLo;
					bucket.push_back(cn);
					++emitted;
					return true;
				});
			if (!ok) return false;
		}
		if (!emitOk || !flushShard(false, 0.0)) return false;
		if (emitted != count || shardCount == 0) return false;
		if (cursor > (uint64_t)SIZE_MAX || out.size() != (size_t)cursor) return false;
		fvc6::FileHeader fh{};
		std::memcpy(fh.magic, "FVC6", 4);
		fh.ver = fvc6::kFileVersion;
		fh.headerBytes = sizeof(fvc6::FileHeader);
		fh.shardCount = shardCount;
		fh.flags = 0;
		fh.noteCount = count;
		fh.dirOffset = sizeof(fvc6::FileHeader);
		fh.dataOffset = dataOffset;
		fh.fileBytes = cursor;
		fh.bodyHash = 0;
		std::memcpy(&fh.reserved, &baseSecond, 8);
		for (size_t b = 0; b < (size_t)seekCount; ++b) {
			uint8_t* q = out.data() + sizeof(fvc6::FileHeader) + b * 8u;
			const uint64_t v = seekOffsets[b];
			for (int k = 0; k < 8; ++k) q[k] = (uint8_t)((v >> (8 * k)) & 0xFFu);
		}
		fh.bodyHash = fvc6::fnv1a(out.data() + sizeof(fvc6::FileHeader),
			(size_t)(cursor - sizeof(fvc6::FileHeader)));
		std::memcpy(out.data(), &fh, sizeof(fh));
		for (const auto& su : startUpdates) units[su.first].startKey = su.second;
		chart_router_reset();
		lastUnit = 0;
		return true;
	}

public:
	bool snapshotTo(std::vector<uint8_t>& out) {
		if ((int64_t)totalNotes > streamSnapshotMinNotes()) {
			if (snapshotStreamingTo(out)) return true;
			if ((int64_t)totalNotes > STREAM_SNAPSHOT_FALLBACK_MAX_NOTES) return false;
			out.clear();
		}




		std::vector<ChartNote> exportBuf;
		std::vector<ChartNote> all;


		std::vector<size_t> unitFirst(units.size(), SIZE_MAX);
		{
			for (size_t ui = 0; ui < units.size(); ++ui) {
				Unit& u = units[ui];
				const size_t before = all.size();
				if (u.open && u.live() > 0) {

					u.quadExport(exportBuf);
					all.insert(all.end(), exportBuf.begin(), exportBuf.end());
				}
				else if (u.warm) {
					u.quadExport(exportBuf);
					all.insert(all.end(), exportBuf.begin(), exportBuf.end());
				}
				else if (u.imageIsFvc5 && haveFile) {

					std::vector<ChartNote> notes;
					if (!fvc5_decodeSeg(fileParsed, u.segIndex, notes)
						|| notes.size() != u.noteCount) return false;
					all.insert(all.end(), notes.begin(), notes.end());
				}
				else if (u.noteCount > 0) {


					std::vector<ChartNote> notes;
					if (!decodeUnitImage(ui, notes)) return false;
					all.insert(all.end(), notes.begin(), notes.end());
				}
				if (all.size() != before) unitFirst[ui] = before;
			}
		}



		chart_router_reset();
		for (size_t ui = 0; ui < units.size(); ++ui) {
			if (unitFirst[ui] == SIZE_MAX) continue;
			units[ui].startKey = chart_keyOf(all[unitFirst[ui]]);
		}
		lastUnit = 0;
		if (!std::is_sorted(all.begin(), all.end(),
			[](const ChartNote& a, const ChartNote& b) { return a.pos < b.pos; })) {
			std::stable_sort(all.begin(), all.end(),
				[](const ChartNote& a, const ChartNote& b) { return a.pos < b.pos; });
		}
		return fvc6::encodeFile(all.data(), all.size(), out, fvc6::encodeThreads());
	}

	bool isSorted() {
		uint64_t prev = 0;
		for (Unit& u : units) {
			if (!u.open) continue;
			const size_t n = u.live();
			for (size_t i = 0; i < n; ++i) {
				const uint64_t p = chart_keyOf(u.note(i));
				if (p < prev) return false;
				prev = p;
			}
		}
		return true;
	}

	bool shardIsOpen(size_t si) const { return units.at(si).open; }
	size_t blobBytes(size_t si) const {
		const Unit& u = units.at(si);
		if (u.fromFile && haveFile6 && u.segIndex < fileParsed6.hdr.shardCount)
			return fileParsed6.dir[u.segIndex].compressedBytes;
		return u.dirty ? 0 : u.image.size();
	}
	uint64_t blobNoteCount(size_t si) const {
		const Unit& u = units.at(si);
		if (u.fromFile && haveFile6) return u.noteCount;
		return (u.dirty || u.image.empty()) ? 0 : u.noteCount;
	}
	void forceCloseShard(size_t si) { closeUnit(units.at(si)); }
	void forceCloseAll() { closeAll(); }
	size_t openShardCountPublic() const { return openCount; }
	bool modifiedBit(size_t si) const { return modifiedBits.get(si); }
	size_t segmentCount() const { return units.size(); }
	void testMarkModified(size_t si) {
		ensureOpen(si);
		fileSeekValid = false;
		units[si].dirty = true;
		modifiedBits.set(si, true);
	}


	struct WarmInfo { bool haveFile; size_t units, warm, open; size_t u0Count; bool u0Warm, u0IsFvc5; size_t u0ImageBytes; };

	bool testProbeTree(size_t ui, size_t& live, double& buildMs,
		double& exportMs, double& insMs, double& eraMs) {
		Unit& u = units[ui];
		auto t0 = std::chrono::steady_clock::now();

		if (!u.open) ensureOpen(ui);
		auto t1 = std::chrono::steady_clock::now();
		std::vector<ChartNote> out;
		u.quadExport(out);
		auto t2 = std::chrono::steady_clock::now();
		ChartNote probe = out.size() > 2 ? out[out.size() / 2] : out[0];
		probe.pos += 1e-9;
		const int64_t before = (int64_t)u.live();
		const size_t r = u.quadInsert(probe);
		auto t3 = std::chrono::steady_clock::now();
		u.quadErase(r);
		auto t4 = std::chrono::steady_clock::now();
		live = u.live();
		buildMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
		exportMs = std::chrono::duration<double, std::milli>(t2 - t1).count();
		insMs = std::chrono::duration<double, std::milli>(t3 - t2).count();
		eraMs = std::chrono::duration<double, std::milli>(t4 - t3).count();
		return (int64_t)live == before;
	}

	WarmInfo testWarmInfo() const {
		WarmInfo w{};
		w.haveFile = haveFile;
		w.units = units.size();
		w.warm = warmCount;
		w.open = openCount;
		if (!units.empty()) {
			w.u0Count = units[0].noteCount;
			w.u0Warm = units[0].warm;
			w.u0IsFvc5 = units[0].imageIsFvc5;
			w.u0ImageBytes = units[0].image.size();
		}
		return w;
	}






	bool testRouterKeysOk() {
		uint64_t prev = 0;
		bool havePrev = false;
		for (size_t ui = 0; ui < units.size(); ++ui) {
			Unit& u = units[ui];
			if (u.size() == 0) continue;
			double p = 0.0;
			if (u.open) p = u.note(0).pos;
			else if (u.fromFile && haveFile6 && u.segIndex < fileParsed6.hdr.shardCount) {
				p = fileParsed6.dir[u.segIndex].basePos();
			}
			else if (u.imageIsFvc5 && haveFile) {


				ChartNote first;
				if (!fvc5_firstNote(fileParsed, u.segIndex, first)) return false;
				p = first.pos;
			}
			else {
				if (!ensureWarm(ui)) return false;
				p = u.note(0).pos;
			}
			const uint64_t k = chart_keyOfPos(p);
			if (k != u.startKey) return false;
			if (havePrev && k < prev) return false;
			prev = k;
			havePrev = true;
		}
		return true;
	}
};



template <typename UnitT>
static bool fvc5_decodeSegLeaf(const Fvc5Parsed& P, size_t si, UnitT& u) {
	Fvc5Decoder dec;
	if (!fvc5_segDecoder(P, si, dec)) return false;
	const Fvc5Parsed::Dir& d = P.dir[si];
	const bool ok = u.quadLoadPull((size_t)d.notes, [&](ChartNote& nn) -> bool {
		return fvc5_pullConst(d, dec, nn);
	});
	return ok && dec.consumedAll() && u.live() == d.notes;
}

static bool ends_with_fvc(const std::string& str) {
	static const std::string suffix = ".fvc";
	if (suffix.size() > str.size()) return false;
	return str.compare(str.size() - suffix.size(), suffix.size(), suffix) == 0;
}









class ChartSaver {
public:
	struct Job {
		std::string path;
		std::vector<uint8_t> bytes;
	};
	static void queue(std::string path, std::vector<uint8_t>&& bytes) {
		instance().enqueue(Job{ std::move(path), std::move(bytes) });
	}
	static void drain() { instance().flush(); }
	static bool lastWriteOk() { return instance().lastWriteSucceeded.load(); }
	static void shutdown() { instance().stop(); }

private:
	ChartSaver() : stopFlag(false) {
		writer = std::thread([this] { run(); });
	}
	~ChartSaver() { stop(); }

	static ChartSaver& instance() {
		static ChartSaver s;
		return s;
	}

	void enqueue(Job&& j) {
		{
			std::lock_guard<std::mutex> lk(qMutex);
			for (Job& p : pending)
				if (p.path == j.path) { p.bytes = std::move(j.bytes); notify(); return; }
			pending.push_back(std::move(j));
		}
		notify();
	}
	void notify() { cv.notify_all(); }
	void flush() {
		std::unique_lock<std::mutex> lk(qMutex);
		done.wait(lk, [this] { return pending.empty() && !writing; });
	}
	void stop() {
		{
			std::lock_guard<std::mutex> lk(qMutex);
			stopFlag = true;
		}
		cv.notify_all();
		if (writer.joinable()) writer.join();
	}
	void run() {
		for (;;) {
			Job j;
			{
				std::unique_lock<std::mutex> lk(qMutex);
				cv.wait(lk, [this] { return stopFlag || !pending.empty(); });
				if (stopFlag && pending.empty()) return;
				if (pending.empty()) continue;
				j = std::move(pending.front());
				pending.erase(pending.begin());
				writing = true;
			}
			writeJob(j);
			{
				std::lock_guard<std::mutex> lk(qMutex);
				writing = false;
				done.notify_all();
			}
		}
	}
	static void writeJob(const Job& j) {
		const std::string tmp = j.path + ".tmp";
		bool ok = false;
		{
			std::ofstream fout(tmp, std::ios::binary | std::ios::trunc);
			if (fout) {
				fout.write(reinterpret_cast<const char*>(j.bytes.data()),
					(std::streamsize)j.bytes.size());
				ok = fout.good();
				fout.close();
			}
		}
		if (ok) {
#ifdef _WIN32


			ok = MoveFileExA(tmp.c_str(), j.path.c_str(),
				MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
			ok = std::rename(tmp.c_str(), j.path.c_str()) == 0;
#endif
		}
		if (!ok) std::remove(tmp.c_str());
		instance().lastWriteSucceeded.store(ok);
	}
	std::mutex qMutex;
	std::condition_variable cv;
	std::condition_variable done;
	std::vector<Job> pending;
	std::thread writer;
	bool writing = false;
	bool stopFlag = false;
	std::atomic<bool> lastWriteSucceeded{ true };
};

class ChartFileReader {
private:
	std::string filename;
	ShardedNoteStore store;
	fvc6::SoaBlock soaBlock;
	int64_t soaStart = 0, soaCount = 0;
	bool soaIncludeDuration = true;
	bool soaBlockValid = false;
	std::vector<double> soaPacked;
	bool soaPackedValid = false;
	int64_t soaViewAt = 0, soaViewEnd = 0;
	bool soaViewHave = false;
	NoteSoaNote soaViewNote{};
	bool loadedFromDisk = false;
	bool dirty = false;
	bool editorMode = false;
	bool applyingNotes = false;
	mutable std::shared_mutex dataMutex;


#ifndef CHART_FILE_NO_TRANSPILER
	void writeHeaderFile(const std::string& songDir, const rapidjson::Document& doc, int totalColumns) {
		std::string headerPath = songDir + "/header.txt";
		std::ifstream test(headerPath);
		if (test.good()) {
			test.close();
			return;
		}
		test.close();

		std::string title = "N/A";
		std::string artist = "N/A";
		std::string genre = "N/A";
		double speed = 1.0;
		double bpm = 100.0;
		std::string stage = "stage";
		std::string player1 = "dad";
		std::string player2 = "bf";
		std::string gf = "gf";

		if (doc.HasMember("song") && doc["song"].IsObject()) {
			const auto& song = doc["song"];
			if (song.HasMember("song") && song["song"].IsString()) title = song["song"].GetString();
			if (song.HasMember("bpm") && song["bpm"].IsNumber()) bpm = song["bpm"].GetDouble();
			if (song.HasMember("speed") && song["speed"].IsNumber()) speed = song["speed"].GetDouble();
			if (song.HasMember("player1") && song["player1"].IsString()) player1 = song["player1"].GetString();
			if (song.HasMember("player2") && song["player2"].IsString()) player2 = song["player2"].GetString();
			if (song.HasMember("gfVersion") && song["gfVersion"].IsString()) gf = song["gfVersion"].GetString();
			if (song.HasMember("stage") && song["stage"].IsString()) stage = song["stage"].GetString();
		}

		speed *= 0.45;

		std::ofstream out(headerPath);
		if (!out) return;
		out << "Title: " << title << "\n";
		out << "Artist: " << artist << "\n";
		out << "Genre: " << genre << "\n";
		out << "Speed: " << speed << "\n";
		out << "BPM: " << bpm << "\n";
		out << "Time Signature: 4/4\n";
		out << "Stage: " << stage << "\n";
		out << "Instrumental: " << songDir << "/Inst.ogg\n";
		std::ifstream voicesPlayer(songDir + "/Voices-Player.ogg");
		std::ifstream voicesOpponent(songDir + "/Voices-Opponent.ogg");
		bool useTwoVoiceFiles = false;
		if (voicesPlayer.good()) { voicesPlayer.close(); useTwoVoiceFiles = true; }
		if (voicesOpponent.good()) { voicesOpponent.close(); useTwoVoiceFiles = true; }
		if (useTwoVoiceFiles) {
			out << "Voices: " << songDir << "/Voices-Player.ogg, " << songDir << "/Voices-Opponent.ogg\n";
		}
		else {
			out << "Voices: " << songDir << "/Voices.ogg\n";
		}
		out << "Mania: " << totalColumns << "\n";
		out << "Difficulty: #8\n";
		out << "Game Over:\n";
		out << "Theme: vanilla\n";
		out << "BPM: " << bpm << "\n";
		out << "Characters:\n";
		out << player1 << ", enemy\n";
		out << "pos -700 300\n";
		out << "cam 0 45\n";
		out << gf << ", other\n";
		out << "pos -100 300\n";
		out << "cam 0 45\n";
		out << player2 << ", player\n";
		out << "pos 200 300\n";
		out << "cam 0 45";
		out.close();
	}

	void generateEventJson(const std::string& songDir, const rapidjson::Document& doc) {
		std::string eventsPath = songDir + "/eventList.json";
		std::ifstream test(eventsPath);
		if (test.good()) {
			test.close();
			return;
		}
		test.close();

		rapidjson::Document outDoc;
		outDoc.SetObject();
		rapidjson::Document::AllocatorType& allocator = outDoc.GetAllocator();
		rapidjson::Value eventsArray(rapidjson::kArrayType);

		if (doc.IsObject() && doc.HasMember("song") && doc["song"].IsObject()) {
			const auto& song = doc["song"];
			if (song.HasMember("events") && song["events"].IsArray()) {
				const auto& psychEvents = song["events"];
				for (auto& eventGroup : psychEvents.GetArray()) {
					if (!eventGroup.IsArray() || eventGroup.Size() < 2) continue;
					double time_ms = 0.0;
					if (eventGroup[0].IsNumber()) time_ms = eventGroup[0].GetDouble();
					if (!eventGroup[1].IsArray()) continue;
					for (auto& subEvent : eventGroup[1].GetArray()) {
						if (!subEvent.IsArray() || subEvent.Size() < 1) continue;
						std::string evName = subEvent[0].IsString() ? subEvent[0].GetString() : "";
						std::string val1 = "";
						std::string val2 = "";
						if (subEvent.Size() > 1 && subEvent[1].IsString()) val1 = subEvent[1].GetString();
						else if (subEvent.Size() > 1 && subEvent[1].IsNumber()) {
							val1 = subEvent[1].IsInt() ? std::to_string(subEvent[1].GetInt()) : std::to_string(subEvent[1].GetDouble());
						}
						if (subEvent.Size() > 2 && subEvent[2].IsString()) val2 = subEvent[2].GetString();
						else if (subEvent.Size() > 2 && subEvent[2].IsNumber()) {
							val2 = subEvent[2].IsInt() ? std::to_string(subEvent[2].GetInt()) : std::to_string(subEvent[2].GetDouble());
						}
						rapidjson::Value newEventObj(rapidjson::kObjectType);
						newEventObj.AddMember("evName", rapidjson::Value(evName.c_str(), allocator).Move(), allocator);
						newEventObj.AddMember("value1", rapidjson::Value(val1.c_str(), allocator).Move(), allocator);
						newEventObj.AddMember("value2", rapidjson::Value(val2.c_str(), allocator).Move(), allocator);
						newEventObj.AddMember("evTime", time_ms, allocator);
						eventsArray.PushBack(newEventObj, allocator);
					}
				}
			}

			if (song.HasMember("notes") && song["notes"].IsArray()) {
				for (auto& section : song["notes"].GetArray()) {
					if (!section.IsObject() || !section.HasMember("sectionNotes") || !section["sectionNotes"].IsArray()) continue;
					for (auto& note : section["sectionNotes"].GetArray()) {
						if (!note.IsArray() || note.Size() < 3) continue;
						if (note[1].IsNumber() && note[1].GetDouble() == -1.0) {
							double time_ms = note[0].IsNumber() ? note[0].GetDouble() : 0.0;
							std::string evName = note[2].IsString() ? note[2].GetString() : "";
							std::string val1 = (note.Size() > 3 && note[3].IsString()) ? note[3].GetString() : "";
							std::string val2 = (note.Size() > 4 && note[4].IsString()) ? note[4].GetString() : "";
							rapidjson::Value newEventObj(rapidjson::kObjectType);
							newEventObj.AddMember("evName", rapidjson::Value(evName.c_str(), allocator).Move(), allocator);
							newEventObj.AddMember("value1", rapidjson::Value(val1.c_str(), allocator).Move(), allocator);
							newEventObj.AddMember("value2", rapidjson::Value(val2.c_str(), allocator).Move(), allocator);
							newEventObj.AddMember("evTime", time_ms, allocator);
							eventsArray.PushBack(newEventObj, allocator);
						}
					}
				}
			}
		}

		size_t eventCount = eventsArray.Size();
		outDoc.AddMember("events", eventsArray, allocator);
		std::ofstream ofs(eventsPath);
		if (!ofs) return;
		rapidjson::OStreamWrapper osw(ofs);
		rapidjson::PrettyWriter<rapidjson::OStreamWrapper> writer(osw);
		outDoc.Accept(writer);
		ofs.close();
	}




public:
	inline bool writeNote(ChartNote& outNote, double time_ms, int lane, double sustain_ms, bool mustHitSection, bool isPsychV1, bool isVSlice, int totalColumns, int noteType = 0) {
		if (lane < 0) return false;
		int strumline;
		if (isVSlice) {
			strumline = (lane >= totalColumns) ? 1 : 0;
		}
		else if (isPsychV1) {
			strumline = (lane < totalColumns) ? 1 : 0;
		}
		else {
			bool gottaHitNote = (lane < totalColumns) ? mustHitSection : !mustHitSection;
			strumline = gottaHitNote ? 1 : 0;
		}
		const int index = lane % totalColumns;

		if (!(time_ms >= 0.0) || !(sustain_ms >= 0.0)) return false;
		const int type = (noteType >= 0 && noteType <= 0xFFFFFF) ? noteType : 0;
		const double pos = time_ms / 1000.0;
		const double dur = sustain_ms > 0.0 ? sustain_ms / 1000.0 : 0.0;
		outNote = packNote(pos, dur, (uint32_t)index, (uint32_t)type, (uint32_t)strumline);
		return true;
	}







	struct JsonNoteWalk {
		using NoteFn = void(*)(void* ud, double t, int lane, double sus, int type, bool mustHit);
		void* ud = nullptr;
		NoteFn noteFn = nullptr;
		bool psychSemantics = false;
		bool psychV1 = false;

		enum class FrameType { Obj, Arr };
		struct Frame {
			FrameType type = FrameType::Obj;
			bool inChartNotes = false;
			bool inChartNotesObj = false;
			bool inNoteObj = false;
			bool inSongNotes = false;
			bool inSectNotes = false;
			bool inNoteElems = false;
			bool inSectObj = false;
			bool keyIsT = false, keyIsD = false, keyIsL = false;
			bool keyIsMustHit = false;
			int noteElem = 0;
		};
		std::vector<Frame> st;
		bool pendSectNotes = false, pendSongNotes = false, pendChartNotes = false;
		double t = 0.0, l = 0.0;
		int d = 0;
		bool haveT = false, haveD = false;
		double p_t = 0.0, p_sus = 0.0;
		int p_lane = 0;
		int p_type = 0;
		struct PendingPsych { double t; int lane; double sus; int type; };
		std::vector<PendingPsych> pending;
		bool mustHit = true;
		bool anyNote = false;

		void fire() {
			if (!noteFn) return;

			if (!psychSemantics && haveT && haveD) { noteFn(ud, t, d, l, 0, true); anyNote = true; }
		}
		void queuePsychNote() {
			if (p_lane < 0) return;
			pending.push_back(PendingPsych{ p_t, p_lane, p_sus, p_type });
		}


		void flushSection() {
			if (noteFn) {
				for (const PendingPsych& p : pending) {
					noteFn(ud, p.t, p.lane, p.sus, p.type, mustHit);
					anyNote = true;
				}
			}
			pending.clear();
		}
	};

	struct JsonSaxHandler {
		typedef rapidjson::SizeType SizeType;
		JsonNoteWalk* W = nullptr;
		bool Null() { return true; }
		bool Bool(bool v) {
			if (!W->st.empty() && W->st.back().keyIsMustHit) W->mustHit = v;
			return true;
		}
		bool Int(int v) { return num((double)v); }
		bool Uint(unsigned v) { return num((double)v); }
		bool Int64(int64_t v) { return num((double)v); }
		bool Uint64(uint64_t v) { return num((double)v); }
		bool Double(double v) { return num(v); }
		bool RawNumber(const char*, SizeType, bool) { return true; }
		bool String(const char*, SizeType, bool) { return true; }
		bool StartObject() {
			JsonNoteWalk::Frame f;
			f.type = JsonNoteWalk::FrameType::Obj;
			if (!W->psychSemantics && inDiffArr()) f.inNoteObj = true;
			if (W->psychSemantics && inSongNotesArr()) f.inSectObj = true;



			if (W->pendChartNotes && !W->psychSemantics) {
				f.inChartNotesObj = true;
				W->pendChartNotes = false;
			}
			W->st.push_back(f);
			if (f.inNoteObj) { W->haveT = W->haveD = false; W->t = W->l = 0.0; W->d = 0; }
			return true;
		}
		bool Key(const char* s, SizeType len, bool) {
			if (W->st.empty()) return true;
			JsonNoteWalk::Frame& f = W->st.back();
			f.keyIsT = len == 1 && s[0] == 't';
			f.keyIsD = len == 1 && s[0] == 'd';
			f.keyIsL = len == 1 && s[0] == 'l';
			f.keyIsMustHit = len == 14 && std::memcmp(s, "mustHitSection", 14) == 0;
			if (len == 12 && std::memcmp(s, "sectionNotes", 12) == 0) W->pendSectNotes = true;
			if (len == 5 && std::memcmp(s, "notes", 5) == 0) {
				if (W->psychSemantics) W->pendSongNotes = true;
				else W->pendChartNotes = true;
			}
			return true;
		}
		bool EndObject(SizeType) {
			if (!W->st.empty()) {
				if (W->st.back().inNoteObj) W->fire();
				if (W->st.back().inSectObj) {
					W->flushSection();
					W->mustHit = true;
				}
				W->st.pop_back();
			}
			return true;
		}
		bool StartArray() {
			JsonNoteWalk::Frame f;
			f.type = JsonNoteWalk::FrameType::Arr;
			if (W->pendSectNotes) { f.inSectNotes = true; W->pendSectNotes = false; }
			if (W->pendSongNotes) { f.inSongNotes = true; W->pendSongNotes = false; }
			if (W->pendChartNotes) { f.inChartNotes = true; W->pendChartNotes = false; }

			if (!W->st.empty() && W->st.back().inChartNotesObj) f.inChartNotes = true;
			if (W->psychSemantics) {
				bool insideSect = false;
				for (const JsonNoteWalk::Frame& e : W->st)
					if (e.type == JsonNoteWalk::FrameType::Arr && e.inSectNotes) { insideSect = true; break; }
				if (insideSect) {
					f.inNoteElems = true;
					f.noteElem = 0;
					W->p_t = W->p_sus = 0.0;
					W->p_lane = 0;
					W->p_type = 0;
				}
			}
			W->st.push_back(f);
			return true;
		}
		bool EndArray(SizeType) {
			if (!W->st.empty()) {
				if (W->st.back().inNoteElems && W->st.back().noteElem >= 2)
					W->queuePsychNote();
				W->st.pop_back();
			}
			return true;
		}
	private:
		bool inDiffArr() const {
			for (const JsonNoteWalk::Frame& e : W->st)
				if (e.type == JsonNoteWalk::FrameType::Arr && e.inChartNotes) return true;
			return false;
		}
		bool inSongNotesArr() const {
			for (const JsonNoteWalk::Frame& e : W->st)
				if (e.type == JsonNoteWalk::FrameType::Arr && e.inSongNotes) return true;
			return false;
		}
		bool num(double v) {
			if (W->st.empty()) return true;
			JsonNoteWalk::Frame& f = W->st.back();
			if (f.type == JsonNoteWalk::FrameType::Obj && f.inNoteObj) {
				if (f.keyIsT) { W->t = v; W->haveT = true; }
				else if (f.keyIsD) { W->d = (int)v; W->haveD = true; }
				else if (f.keyIsL) W->l = v;
			}
			else if (f.type == JsonNoteWalk::FrameType::Arr && f.inNoteElems) {
				switch (f.noteElem) {
				case 0: W->p_t = v; break;
				case 1: W->p_lane = (int)v; break;
				case 2: W->p_sus = v; break;
				case 3: W->p_type = (v >= 0.0 && v <= 16777215.0) ? (int)v : 0; break;
				}
				++f.noteElem;
			}
			return true;
		}
	};

	void transpileJsonToFvc(const char* jsonPath) {


		std::ifstream ifs(jsonPath, std::ios::binary);
		if (!ifs) {
			return;
		}
		std::string jsonData((std::istreambuf_iterator<char>(ifs)),
			std::istreambuf_iterator<char>());
		ifs.close();
		if (jsonData.empty()) {
			return;
		}
		rapidjson::Document doc;
		{
			rapidjson::MemoryStream ms(jsonData.data(), jsonData.size());
			doc.ParseStream(ms);
		}
		if (doc.HasParseError()) {
			return;
		}

		std::string jsonStr(jsonPath);
		size_t lastSlash = jsonStr.find_last_of("/\\");
		std::string songDir = (lastSlash == std::string::npos) ? "." : jsonStr.substr(0, lastSlash);

		bool isVSlice = doc.HasMember("chart");
		bool isPsych = doc.HasMember("song");
		bool isPsychV1 = false;
		if (isPsych) {
			const auto& song = doc["song"];
			if (song.HasMember("format") && song["format"].IsString()) {
				std::string fmt = song["format"].GetString();
				if (fmt.find("psych_v1") != std::string::npos) isPsychV1 = true;
			}
		}

		int ammo[] = { 4, 6, 7, 9 };
		int totalColumns = 4;
		if (isPsych) {
			const auto& song = doc["song"];
			if (song.HasMember("mania") && song["mania"].IsInt()) totalColumns = song["mania"].GetInt();
		}
		else if (isVSlice) {
			if (doc.HasMember("mania") && doc["mania"].IsInt()) totalColumns = doc["mania"].GetInt();
		}
		if (totalColumns < 4) totalColumns = ammo[totalColumns];

		std::string fvcPath = std::string(jsonPath);
		size_t dot = fvcPath.find_last_of('.');
		if (dot != std::string::npos) fvcPath = fvcPath.substr(0, dot);
		fvcPath += ".fvc";

		std::ofstream out(fvcPath, std::ios::binary | std::ios::trunc);
		if (!out) {
			return;
		}




		struct Collector {
			ChartFileReader* self = nullptr;
			int totalColumns = 4;
			bool isVSlice = false, isPsychV1 = false;
			std::vector<ChartNote>* notes = nullptr;
			static void note(void* ud, double t, int lane, double sus, int type, bool mustHit) {
				Collector* c = (Collector*)ud;
				ChartNote cn;
				if (!c->self->writeNote(cn, t, lane, sus, mustHit, c->isPsychV1, c->isVSlice,
					c->totalColumns, type)) return;
				c->notes->push_back(cn);
			}
		};
		std::vector<ChartNote> collected;
		{
			Collector col;
			col.self = this;
			col.totalColumns = totalColumns;
			col.isVSlice = isVSlice;
			col.isPsychV1 = isPsychV1;
			col.notes = &collected;
			JsonNoteWalk walk;
			walk.ud = &col;
			walk.noteFn = &Collector::note;
			walk.psychSemantics = isPsych;
			walk.psychV1 = isPsychV1;
			JsonSaxHandler h;
			h.W = &walk;
			rapidjson::MemoryStream ms(jsonData.data(), jsonData.size());
			rapidjson::Reader reader;
			reader.Parse(ms, h);
		}
		if (collected.empty()) {
			out.close();
			std::remove(fvcPath.c_str());
			return;
		}
		std::stable_sort(collected.begin(), collected.end(),
			[](const ChartNote& a, const ChartNote& b) { return a.pos < b.pos; });
		chart_router_reset();
		std::vector<uint8_t> file;
		if (!fvc6::encodeFile(collected.data(), collected.size(), file, fvc6::encodeThreads())) {
			out.close();
			std::remove(fvcPath.c_str());
			return;
		}
		out.write(reinterpret_cast<const char*>(file.data()), (std::streamsize)file.size());
		out.close();

		writeHeaderFile(songDir, doc, totalColumns);

		std::string evtPath = songDir + "/events.json";
		std::ifstream ifs_(evtPath);
		if (!ifs_) {
			generateEventJson(songDir, doc);
		}
		else {
			rapidjson::IStreamWrapper jsw(ifs_);
			rapidjson::Document evtDoc;
			evtDoc.ParseStream(jsw);
			ifs_.close();
			if (evtDoc.HasParseError()) {
				return;
			}
			generateEventJson(songDir, evtDoc);
		}
		filename = fvcPath;
	}
#endif


	bool loadFromFvc(const char* path) {
		std::ifstream in(path, std::ios::binary | std::ios::ate);
		if (!in) {
			return false;
		}
		const std::streamsize fileSize = in.tellg();
		if (fileSize < 0) return false;
		in.seekg(0, std::ios::beg);

		char magic[4] = { 0, 0, 0, 0 };
		if (fileSize >= 4) {
			in.read(reinterpret_cast<char*>(&magic), 4);
			in.seekg(0, std::ios::beg);
		}


		if (std::memcmp(magic, "FVC6", 4) == 0) {
			std::vector<uint8_t> fileBytes((size_t)fileSize);
			in.read(reinterpret_cast<char*>(fileBytes.data()), fileSize);
			if (in.gcount() != fileSize) return false;
			in.close();
			fvc6::ParsedFile P;
			if (!fvc6::parseFile(fileBytes.data(), fileBytes.size(), P)) return false;
			chart_router_reset();
			std::vector<ShardedNoteStore::Segment> loadedSegments;
			loadedSegments.reserve(P.hdr.shardCount);
			for (uint32_t i = 0; i < P.hdr.shardCount; ++i) {
				ShardedNoteStore::Segment seg;
				seg.startKey = chart_keyOfPos(P.dir[i].basePos());
				seg.noteCount = P.dir[i].noteCount;
				seg.fromFile = true;
				seg.segIndex = i;
				loadedSegments.push_back(std::move(seg));
			}
			std::unique_lock<std::shared_mutex> lk(dataMutex);
			store.adoptColdFvc6(std::move(fileBytes), P, std::move(loadedSegments));
			return true;
		}


		if (std::memcmp(magic, "FVC5", 4) == 0) {
			std::vector<uint8_t> fileBytes((size_t)fileSize);
			in.read(reinterpret_cast<char*>(fileBytes.data()), fileSize);
			if (in.gcount() != fileSize) return false;
			in.close();
			Fvc5Parsed P;
			if (!fvc5_parse(fileBytes.data(), fileBytes.size(), P)) {
				return false;
			}

			CHART_E = P.hdr.scaleExp;
			CHART_GRID_G = P.gridG;
			CHART_GRID_R = P.gridR;




			std::vector<ShardedNoteStore::Segment> loadedSegments;
			loadedSegments.reserve(P.dir.size());
			{
				const uint8_t* ip = P.images;
				for (const auto& d : P.dir) {
					ShardedNoteStore::Segment seg;
					seg.startKey = (uint64_t)(d.startK * (int64_t)P.gridG + P.gridR);
					seg.noteCount = d.notes;
					seg.image.assign(ip, ip + d.bytes);
					seg.imageIsFvc5 = true;
					seg.segIndex = (uint32_t)(&d - P.dir.data());
					loadedSegments.push_back(std::move(seg));
					ip += d.bytes;
				}
			}
			std::unique_lock<std::shared_mutex> lk(dataMutex);
			store.adoptCold(std::move(fileBytes), P, std::move(loadedSegments));
			return true;
		}


		return false;
	}

#ifndef CHART_FILE_NO_TRANSPILER
	void generateHeaderOnly(const char* jsonPath, const std::string& songDir) {
		std::ifstream ifs(jsonPath);
		if (!ifs) {
			return;
		}
		rapidjson::IStreamWrapper isw(ifs);
		rapidjson::Document doc;
		doc.ParseStream(isw);
		ifs.close();
		if (doc.HasParseError()) {
			return;
		}
		bool isPsych = doc.HasMember("song");
		bool isVSlice = doc.HasMember("chart");
		int ammo[] = { 4, 6, 7, 9 };
		int totalColumns = 4;
		if (isPsych) {
			const auto& song = doc["song"];
			if (song.HasMember("mania") && song["mania"].IsInt()) totalColumns = song["mania"].GetInt();
		}
		else if (isVSlice) {
			if (doc.HasMember("mania") && doc["mania"].IsInt()) totalColumns = doc["mania"].GetInt();
		}
		if (totalColumns < 4) totalColumns = ammo[0];
		writeHeaderFile(songDir, doc, totalColumns);
		generateEventJson(songDir, doc);
	}

	bool ends_with(const std::string& str, const std::string& suffix) {
		if (suffix.size() > str.size()) return false;
		return str.compare(str.size() - suffix.size(), suffix.size(), suffix) == 0;
	}
#endif

public:
	bool open(const char* path) {
		std::string pathStr(path);
		size_t lastSlash = pathStr.find_last_of("/\\");
		std::string songDir = (lastSlash == std::string::npos) ? "." : pathStr.substr(0, lastSlash);

#ifdef CHART_FILE_NO_TRANSPILER
		if (!ends_with_fvc(pathStr)) {
			return false;
		}
		filename = pathStr;
#else
		std::string headerPath = songDir + "/header.txt";
		std::ifstream headerTest(headerPath);
		bool headerExists = headerTest.good();
		headerTest.close();

		if (ends_with(pathStr, ".fvc")) {
			bool fvcCurrent = true;
			{
				std::ifstream fvcHead(pathStr, std::ios::binary);
				char head[6] = { 0, 0, 0, 0, 0, 0 };
				if (!fvcHead.read(head, 6) || fvcHead.gcount() != 6) {
					fvcCurrent = false;
				}
				else if (std::memcmp(head, "FVC5", 4) == 0) {


					fvcCurrent = false;
				}
				else if (std::memcmp(head, "FVC6", 4) == 0) {
					const uint16_t ver = (uint16_t)((uint8_t)head[4]
						| ((uint16_t)(uint8_t)head[5] << 8));
					fvcCurrent = (ver == fvc6::kFileVersion);
				}
				else fvcCurrent = false;
				fvcHead.close();
			}
			if (!fvcCurrent) {
				const std::string jsonPath = pathStr.substr(0, pathStr.length() - 4) + ".json";
				std::ifstream jsonTest(jsonPath);
				const bool jsonExists = jsonTest.good();
				jsonTest.close();
				if (jsonExists) transpileJsonToFvc(jsonPath.c_str());
			}
			filename = pathStr;
			if (!headerExists) {
				std::string jsonPath = pathStr.substr(0, pathStr.length() - 4) + ".json";
				std::ifstream jsonTest(jsonPath);
				bool jsonExists = jsonTest.good();
				jsonTest.close();
				if (jsonExists) {
					generateHeaderOnly(jsonPath.c_str(), songDir);
				}
				else {
				}
			}
		}
		else {
			std::string fvcPath = pathStr.substr(0, pathStr.length() - 5) + ".fvc";
			std::ifstream fvcTest(fvcPath);
			bool fvcExists = fvcTest.good();
			fvcTest.close();
			if (fvcExists) {
				bool fvcIsCurrent = false;
				{
					std::ifstream fvcHead(fvcPath, std::ios::binary);
					char head[6] = { 0, 0, 0, 0, 0, 0 };
					if (fvcHead.read(head, 6) && fvcHead.gcount() == 6) {
						if (std::memcmp(head, "FVC5", 4) == 0) {


							fvcIsCurrent = false;
						}
						else if (std::memcmp(head, "FVC6", 4) == 0) {
							const uint16_t ver = (uint16_t)((uint8_t)head[4]
								| ((uint16_t)(uint8_t)head[5] << 8));
							fvcIsCurrent = (ver == fvc6::kFileVersion);
						}
					}
					fvcHead.close();
				}
				if (fvcIsCurrent) {
					filename = fvcPath;
				}
				else {
					transpileJsonToFvc(pathStr.c_str());
				}
				if (!headerExists) generateHeaderOnly(pathStr.c_str(), songDir);
			}
			else {
				transpileJsonToFvc(pathStr.c_str());
			}
		}
#endif

		if (!loadFromFvc(filename.c_str())) return false;
		loadedFromDisk = true;
		return true;
	}

public:
	ChartFileReader() = default;
	~ChartFileReader() {




		if (dirty && loadedFromDisk && !filename.empty()) {
			std::unique_lock<std::shared_mutex> lk(dataMutex);
			std::vector<uint8_t> bytes;
			if (store.snapshotTo(bytes)) {
				dirty = false;
				ChartSaver::queue(filename, std::move(bytes));
			}
		}
	}

	void setEditorMode(bool enabled) {
		editorMode = enabled;


		store.setEditorBudget(enabled);
	}
	void setApplyingNotes(bool enabled) { applyingNotes = enabled; }

	ShardedNoteStore* testStore() { return &store; }

	int64_t getLength() const { return store.size(); }

	double getNote_pos(int64_t index) {
		if (index < 0 || index >= store.size()) return 0.0;
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		return store.getNote_pos(index);
	}

	double getNote_dur(int64_t index) {
		if (index < 0 || index >= store.size()) return 0.0;
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		return store.getNote_dur(index);
	}

	uint64_t getNote_kind(int64_t index) {
		if (index < 0 || index >= store.size()) return 0;
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		return store.getNote_kind(index);
	}




	bool getNoteFields(int64_t index, double& pos, double& dur, uint64_t& kind) {
		if (index < 0 || index >= store.size()) {
			pos = 0.0; dur = 0.0; kind = 0;
			return false;
		}
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		return store.getNoteFields(index, pos, dur, kind);
	}

	int64_t soaLoad(int64_t start, int64_t count, bool includeDuration) {
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		const int64_t len = store.size();
		soaBlockValid = false;
		soaPackedValid = false;
		soaStart = soaCount = 0;
		soaIncludeDuration = includeDuration;
		if (start < 0 || count <= 0 || start >= len) return 0;
		if (count > len - start) count = len - start;
		soaStart = start;
		soaCount = count;
		return count;
	}

	bool ensureSoaBlock() {
		if (soaBlockValid) return true;
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		const int64_t len = store.size();
		if (soaStart < 0 || soaCount <= 0 || soaStart >= len) return false;
		if (soaCount > len - soaStart) return false;
		auto get = [this](size_t i, double& p, double& d,
				uint32_t& idx, uint32_t& ty, uint32_t& la) -> bool {
			uint64_t kind = 0;
			if (!store.getNoteFieldsNoExpand(soaStart + (int64_t)i, p, d, kind)) return false;
			idx = (uint32_t)(kind >> 32);
			ty = (uint32_t)((kind >> 8) & 0xFFFFFFu);
			la = (uint32_t)(kind & 0xFFu);
			return true;
		};
		if (!soaBlock.build((size_t)soaCount, (uint64_t)soaStart, soaIncludeDuration, get))
			return false;
		soaBlockValid = true;
		return true;
	}

	double* soaFlat() { return ensureSoaBlock() ? soaBlock.flatDoubles() : nullptr; }
	uint64_t soaElemCount() { return ensureSoaBlock() ? soaBlock.elemCount() : 0u; }
	uint64_t soaBlockBytes() { return ensureSoaBlock() ? soaBlock.blockBytes() : 0u; }

	bool soaViewBegin() {
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		soaViewHave = false;
		const int64_t len = store.size();
		if (soaStart < 0 || soaCount <= 0 || soaStart >= len) return false;
		int64_t end = soaStart + soaCount;
		if (end < soaStart || end > len) end = len;
		soaViewAt = soaStart;
		soaViewEnd = end;
		return soaViewAt < soaViewEnd;
	}

	bool soaViewNext() {
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		if (soaViewAt >= soaViewEnd) return false;
		double p = 0.0, d = 0.0;
		uint64_t kind = 0;
		if (!store.getNoteFieldsNoExpand(soaViewAt, p, d, kind)) return false;
		++soaViewAt;
		soaViewNote.pos = p;
		soaViewNote.dur = soaIncludeDuration ? d : 0.0;
		soaViewNote.idx = (uint32_t)(kind >> 32);
		soaViewNote.type = (uint32_t)((kind >> 8) & 0xFFFFFFu);
		soaViewNote.lane = (uint32_t)(kind & 0xFFu);
		soaViewHave = true;
		return true;
	}

	double soaViewPos() const { return soaViewHave ? soaViewNote.pos : 0.0; }
	double soaViewDur() const { return soaViewHave ? soaViewNote.dur : 0.0; }
	int64_t soaViewKind() const {
		if (!soaViewHave) return 0;
		return (int64_t)(((uint64_t)soaViewNote.idx << 32)
			| ((uint64_t)(soaViewNote.type & 0xFFFFFFu) << 8)
			| (uint64_t)(soaViewNote.lane & 0xFFu));
	}
	int64_t soaViewCount() const { return soaCount; }

	// One native packed block per prepared range: [pos, dur, kindBits] x count.
	// Built in one pass over the store flat layout under one lock, so the Haxe
	// spawner reads notes through a pointer instead of crossing FFI per note.
	double* soaPack() {
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		if (soaPackedValid)
			return soaPacked.empty() ? nullptr : soaPacked.data();
		soaPackedValid = false;
		const int64_t len = store.size();
		if (soaStart < 0 || soaCount <= 0 || soaStart >= len) return nullptr;
		int64_t n = soaCount;
		if (n > len - soaStart) n = len - soaStart;
		if (n <= 0 || (uint64_t)n > (uint64_t)(SIZE_MAX / 3u)) return nullptr;
		try {
			soaPacked.resize((size_t)n * 3u);
		} catch (...) {
			soaPacked.clear();
			return nullptr;
		}
		if (!store.fillSoaPacked(soaStart, n, soaIncludeDuration, soaPacked.data())) {
			soaPacked.clear();
			return nullptr;
		}
		const int64_t count = n;
		if (soaCount != count) soaCount = count;
		soaPackedValid = true;
		return soaPacked.empty() ? nullptr : soaPacked.data();
	}

	int64_t soaPackedCount() const { return soaPackedValid ? soaCount : 0; }



	int64_t addNote(double position, double duration, uint32_t index, uint32_t type, uint32_t lane) {
		const ChartNote cn = packNote(position, duration, index, type, lane);
		std::unique_lock<std::shared_mutex> lk(dataMutex);
		const int64_t id = store.add(cn);
		dirty = true;
		return id;
	}




	int64_t insertNoteAtId(int64_t id, double position, double duration,
		uint32_t index, uint32_t type, uint32_t lane) {
		const ChartNote cn = packNote(position, duration, index, type, lane);
		std::unique_lock<std::shared_mutex> lk(dataMutex);
		const int64_t got = store.insertAtId(id, cn);
		dirty = true;
		return got;
	}

	void insertNote(double pos, double dur, uint32_t idx, uint32_t type) {
		addNote(pos, dur, idx, type, type == 0 ? 0 : 1);
	}

	void removeNote(int64_t id) {
		if (id < 0 || id >= store.size()) return;
		std::unique_lock<std::shared_mutex> lk(dataMutex);
		store.remove(id);
		dirty = true;
	}

	bool getJudgement(int64_t index) {
		if (index < 0 || index >= store.size()) return false;
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		return store.getJudge(index);
	}

	void setJudgement(int64_t index, bool value) {
		if (index < 0 || index >= store.size()) return;
		std::unique_lock<std::shared_mutex> lk(dataMutex);
		store.setJudge(index, value);
	}

	bool getHitFlag(int64_t index) {
		if (index < 0 || index >= store.size()) return false;
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		return store.getHit(index);
	}

	int getJudgeState(int64_t index) {
		if (index < 0 || index >= store.size()) return 0;
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		return store.getJudgeState(index);
	}

	void setHitFlag(int64_t index, bool value) {
		if (index < 0 || index >= store.size()) return;
		std::unique_lock<std::shared_mutex> lk(dataMutex);
		store.setHit(index, value);
	}

















	void clearJudgements() {
		std::unique_lock<std::shared_mutex> lk(dataMutex);
		store.clearJudged();
	}





	std::vector<int64_t> rangeBlock;
	int64_t rangeBlockLength = 0;








	int64_t getNotesFromRange(int32_t strumlineCount, int32_t lane, int32_t index,
		int64_t fromIndex, int64_t toIndex) {
		rangeBlockLength = 0;
		const int64_t len = (int64_t)store.size();
		if (len <= 0 || lane < 0 || index < 0) return 0;
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		store.collectRangeMatches(strumlineCount, lane, index, fromIndex, toIndex,
			rangeBlock, rangeBlockLength);
		return rangeBlockLength;
	}



	int64_t findNoteAtLocked(uint32_t index, uint32_t lane, double position,
	    int32_t strumlineCount = 0) {
		return store.findNoteAt(index, lane, position, strumlineCount);
	}



	int64_t getRangeNoteAt(int32_t at) {
		if (at < 0 || at >= rangeBlockLength) return -1;
		return rangeBlock[(size_t)at];
	}



















	struct StagedNote {
		double position;
		double duration;
		uint32_t index, type, lane;
	};
	std::vector<StagedNote> stagedNotes;
	struct StagedRange { int64_t lo, hi; };
	std::vector<StagedRange> stagedRanges;





	std::vector<int64_t> addedRanges;
	int32_t addedRangeCount = 0;

	void stageNote(double position, double duration, uint32_t index,
	    uint32_t type, uint32_t lane) {
		StagedNote sn;
		sn.position = position;
		sn.duration = duration;
		sn.index = index;
		sn.type = type;
		sn.lane = lane;
		stagedNotes.push_back(sn);
	}

	void stageRemovalRange(int64_t lo, int64_t hi) {
		if (lo > hi) return;
		StagedRange sr;
		sr.lo = lo;
		sr.hi = hi;
		stagedRanges.push_back(sr);
	}






	std::vector<StagedRange> stagedMirrorRanges;

	void clearStaged() {
		stagedNotes.clear();
		stagedRanges.clear();
		stagedMirrorRanges.clear();
		stagedShiftRanges.clear();
		stagedClipRanges.clear();
	}


	void stageMirrorRange(int64_t lo, int64_t hi) {
		if (lo > hi) return;
		StagedRange sr;
		sr.lo = lo;
		sr.hi = hi;
		stagedMirrorRanges.push_back(sr);
	}





	std::vector<StagedRange> stagedShiftRanges;


	void stageShiftRange(int64_t lo, int64_t hi) {
		if (lo > hi) return;
		StagedRange sr;
		sr.lo = lo;
		sr.hi = hi;
		stagedShiftRanges.push_back(sr);
	}




	void pushAddedRange(int64_t lo, int64_t hi) {
		if (lo > hi) return;
		if (addedRangeCount > 0) {
			const int64_t lastHi = addedRanges[(size_t)(2 * (addedRangeCount - 1) + 1)];
			if (lo <= lastHi + 1) {
				if (hi > lastHi)
					addedRanges[(size_t)(2 * (addedRangeCount - 1) + 1)] = hi;
				return;
			}
		}
		addedRanges.push_back(lo);
		addedRanges.push_back(hi);
		++addedRangeCount;
	}







































	int64_t addNotes() {
		addedRangeCount = 0;
		addedRanges.clear();
		if (stagedNotes.empty()) {
			return 0;
		}
		std::stable_sort(stagedNotes.begin(), stagedNotes.end(),
		    [](const StagedNote& a, const StagedNote& b) { return a.position < b.position; });
		std::unique_lock<std::shared_mutex> lk(dataMutex);
		dirty = true;
		struct Group { size_t begin, count; double position; };
		std::vector<Group> groups;
		{
			size_t i = 0;
			while (i < stagedNotes.size()) {
				size_t j = i + 1;
				while (j < stagedNotes.size()
				    && stagedNotes[j].position == stagedNotes[i].position) ++j;
				Group g;
				g.begin = i; g.count = j - i; g.position = stagedNotes[i].position;
				groups.push_back(g);
				i = j;
			}
		}

		struct Plan { size_t groupIndex, shard, slot; };
		std::vector<Plan> plan;
		plan.reserve(groups.size());
		std::vector<size_t> pendingInShard;
		bool fallback = false;
		for (size_t gi = 0; gi < groups.size() && !fallback; ++gi) {
			const Group& g = groups[gi];
			const size_t ui = store.routeOf(g.position);
			if (ui == store.shardCount()) { fallback = true; break; }
			store.shardLowerBound(ui, g.position);
			if (pendingInShard.size() <= ui) pendingInShard.resize(ui + 1, 0);



			const size_t r = store.shardLowerBound(ui, g.position) + pendingInShard[ui];
			Plan p;
			p.groupIndex = gi;
			p.shard = ui;
			p.slot = r;
			plan.push_back(p);
			pendingInShard[ui] += g.count;
		}
		if (fallback) {


			size_t i = 0;
			int64_t added = 0;
			while (i < stagedNotes.size()) {
				size_t j = i + 1;
				while (j < stagedNotes.size()
				    && stagedNotes[j].position == stagedNotes[i].position) ++j;
				const size_t m = j - i;
				int64_t firstId = -1;
				for (size_t k = i; k < j; ++k) {
					const StagedNote& sn = stagedNotes[k];
					const int64_t id = store.add(packNote(sn.position, sn.duration,
					    sn.index, sn.type, sn.lane));
					if (k == i) firstId = id;
					++added;
				}
				if (firstId >= 0)
					pushAddedRange(firstId, firstId + (int64_t)m - 1);
				i = j;
			}
			stagedNotes.clear();
			return (int64_t)addedRangesTotal();
		}




		for (size_t pi = 0; pi < plan.size(); ++pi) {
			const Plan& p = plan[pi];
			const Group& g = groups[p.groupIndex];
			std::vector<ChartNote> cns;
			cns.reserve(g.count);
			for (size_t k = g.begin; k < g.begin + g.count; ++k) {
				const StagedNote& sn = stagedNotes[k];
				cns.push_back(packNote(sn.position, sn.duration, sn.index, sn.type, sn.lane));
			}
			store.insertPlanned(p.shard, p.slot, cns.data(), g.count);
		}


		std::vector<size_t> writtenShards;
		for (const Plan& p : plan)
			writtenShards.push_back(p.shard);
		std::sort(writtenShards.begin(), writtenShards.end());
		writtenShards.erase(std::unique(writtenShards.begin(), writtenShards.end()), writtenShards.end());
		store.rebuildAccounting(writtenShards);
		for (const Plan& p : plan) {
			const Group& g = groups[p.groupIndex];
			const int64_t firstId = store.shardBaseId(p.shard) + (int64_t)p.slot;
			pushAddedRange(firstId, firstId + (int64_t)g.count - 1);
		}
		stagedNotes.clear();
		return (int64_t)addedRangesTotal();
	}


	int64_t addedRangesTotal() const {
		int64_t n = 0;
		for (int32_t k = 0; k < addedRangeCount; ++k)
			n += addedRanges[(size_t)(2 * k + 1)] - addedRanges[(size_t)(2 * k)] + 1;
		return n;
	}













	int64_t removeNotesFromRangeArray() {
		if (stagedRanges.empty()) return 0;

		std::sort(stagedRanges.begin(), stagedRanges.end(),
		    [](const StagedRange& a, const StagedRange& b) { return a.lo < b.lo; });
		std::vector<StagedRange> merged;
		for (const StagedRange& sr : stagedRanges) {
			if (!merged.empty() && sr.lo <= merged.back().hi + 1) {
				if (sr.hi > merged.back().hi) merged.back().hi = sr.hi;
			}
			else {
				merged.push_back(sr);
			}
		}
		stagedRanges.clear();
		std::unique_lock<std::shared_mutex> lk(dataMutex);
		int64_t removed = 0;








		for (auto it = merged.rbegin(); it != merged.rend(); ++it) {
			int64_t hi = it->hi;
			int64_t lo = it->lo;




			if (hi >= (int64_t)store.size()) hi = (int64_t)store.size() - 1;
			if (lo < 0) lo = 0;
			for (int64_t id = hi; id >= lo; --id) {
				if (id >= (int64_t)store.size() || id < 0) continue;
				store.remove(id);
				++removed;
			}
			if (store.size() <= 0) break;
		}
		if (removed > 0) {
			dirty = true;
			store.postRemoveOpenShards();
		}
		return (int64_t)removed;
	}













	int64_t mirrorNotes(int32_t indexLo, int32_t indexHi) {
		if (stagedMirrorRanges.empty()) return 0;
		if (indexLo < 0) indexLo = 0;
		if (indexHi < indexLo) { const int32_t t = indexLo; indexLo = indexHi; indexHi = t; }
		if (indexHi < 0) indexHi = 0;
		std::vector<StagedRange> ranges;
		ranges.swap(stagedMirrorRanges);
		std::unique_lock<std::shared_mutex> lk(dataMutex);
		int64_t flipped = 0;
		const int32_t sum = indexLo + indexHi;
		for (const StagedRange& sr : ranges) {
			int64_t lo = sr.lo < 0 ? 0 : sr.lo;
			int64_t hi = sr.hi;
			if (hi >= store.size()) hi = (int64_t)store.size() - 1;
			for (int64_t id = lo; id <= hi; ++id) {
				if (id >= (int64_t)store.size() || id < 0) continue;
				store.mirrorIndex(id, sum);
				++flipped;
			}
		}
		if (flipped > 0) dirty = true;
		return (int64_t)flipped;
	}













	int64_t shiftNotes(int32_t dIndex, int32_t dLane, int32_t mania,
	    int32_t strumlineCount) {
		if (stagedShiftRanges.empty()) return 0;
		if (mania < 1) mania = 1;
		if (strumlineCount < 1) strumlineCount = 1;
		std::vector<StagedRange> ranges;
		ranges.swap(stagedShiftRanges);
		std::unique_lock<std::shared_mutex> lk(dataMutex);
		int64_t shifted = 0;
		for (const StagedRange& sr : ranges) {
			int64_t lo = sr.lo < 0 ? 0 : sr.lo;
			int64_t hi = sr.hi;
			if (hi >= store.size()) hi = (int64_t)store.size() - 1;
			for (int64_t id = lo; id <= hi; ++id) {
				if (id >= (int64_t)store.size() || id < 0) continue;
				store.shiftNote(id, dIndex, dLane, mania, strumlineCount);
				++shifted;
			}
		}
		if (shifted > 0) dirty = true;
		return (int64_t)shifted;
	}













	struct ClipNote {
		double position;
		double duration;
		uint32_t index, type, lane;
	};
	std::vector<ClipNote> clipboard;
	std::vector<StagedRange> stagedClipRanges;


	void stageClipboardRange(int64_t lo, int64_t hi) {
		if (lo > hi) return;
		StagedRange sr;
		sr.lo = lo;
		sr.hi = hi;
		stagedClipRanges.push_back(sr);
	}




	int64_t clipboardCopy() {
		clipboard.clear();
		if (stagedClipRanges.empty()) return 0;
		std::sort(stagedClipRanges.begin(), stagedClipRanges.end(),
		    [](const StagedRange& a, const StagedRange& b) { return a.lo < b.lo; });
		std::vector<StagedRange> merged;
		for (const StagedRange& sr : stagedClipRanges) {
			if (!merged.empty() && sr.lo <= merged.back().hi + 1) {
				if (sr.hi > merged.back().hi) merged.back().hi = sr.hi;
			} else {
				merged.push_back(sr);
			}
		}
		stagedClipRanges.clear();
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		const int64_t len = (int64_t)store.size();
		double base = 0.0;
		bool haveBase = false;
		for (const StagedRange& r : merged) {
			int64_t lo = r.lo < 0 ? 0 : r.lo;
			int64_t hi = r.hi >= len ? len - 1 : r.hi;
			for (int64_t i = lo; i <= hi; ++i) {
				double p = 0.0, d = 0.0;
				uint64_t k = 0;
				if (!store.getNoteFields(i, p, d, k)) continue;
				if (!haveBase || p < base) { base = p; haveBase = true; }
				ClipNote cn;
				cn.position = p;
				cn.duration = d;
				cn.index = (uint32_t)(k >> 32);
				cn.type = (uint32_t)((k >> 8) & 0xFFFFFFu);
				cn.lane = (uint32_t)(k & 0xFFu);
				clipboard.push_back(cn);
			}
		}
		if (!haveBase) return 0;
		for (ClipNote& cn : clipboard) cn.position -= base;
		return (int64_t)clipboard.size();
	}

	int64_t clipboardCount() const { return (int64_t)clipboard.size(); }
	bool clipboardHas() const { return !clipboard.empty(); }
	void clipboardClear() { clipboard.clear(); }










	struct UndoNote {
		int64_t id;
		double position;
		double duration;
		uint64_t kind;
	};
	std::unordered_map<int32_t, std::vector<UndoNote>> removalSnapshots;
	int32_t nextRemovalSnapshotId = 1;





	int32_t captureRemovalSnapshot() {
		if (stagedRanges.empty()) return -1;
		std::sort(stagedRanges.begin(), stagedRanges.end(),
		    [](const StagedRange& a, const StagedRange& b) { return a.lo < b.lo; });
		std::vector<StagedRange> merged;
		for (const StagedRange& sr : stagedRanges) {
			if (!merged.empty() && sr.lo <= merged.back().hi + 1) {
				if (sr.hi > merged.back().hi) merged.back().hi = sr.hi;
			} else {
				merged.push_back(sr);
			}
		}
		std::vector<UndoNote> snap;
		{
			std::shared_lock<std::shared_mutex> lk(dataMutex);
			const int64_t len = (int64_t)store.size();
			for (const StagedRange& r : merged) {
				int64_t lo = r.lo < 0 ? 0 : r.lo;
				int64_t hi = r.hi >= len ? len - 1 : r.hi;
				for (int64_t i = lo; i <= hi; ++i) {
					double p = 0.0, d = 0.0;
					uint64_t k = 0;
					if (!store.getNoteFields(i, p, d, k)) continue;
					UndoNote un;
					un.id = i;
					un.position = p;
					un.duration = d;
					un.kind = k;
					snap.push_back(un);
				}
			}
		}
		if (snap.empty()) return -1;
		const int32_t id = nextRemovalSnapshotId++;
		removalSnapshots[id] = std::move(snap);
		return id;
	}

	void dropRemovalSnapshot(int32_t id) {
		removalSnapshots.erase(id);
	}







	int64_t replayRemovalSnapshot(int32_t id) {
		auto it = removalSnapshots.find(id);
		if (it == removalSnapshots.end() || it->second.empty()) return 0;
		const std::vector<UndoNote>& snap = it->second;
		addedRangeCount = 0;
		addedRanges.clear();
		std::unique_lock<std::shared_mutex> lk(dataMutex);
		int64_t reAdded = 0;
		for (const UndoNote& un : snap) {
			const ChartNote cn = packNote(un.position, un.duration,
				(uint32_t)(un.kind >> 32), (uint32_t)((un.kind >> 8) & 0xFFFFFFu),
				(uint32_t)(un.kind & 0xFFu));
			const int64_t at = store.insertAtId(un.id, cn);
			pushAddedRange(at, at);
			++reAdded;
		}
		if (reAdded > 0) dirty = true;
		return reAdded;
	}






	int64_t clipboardPaste(double anchorPos, int32_t originIndex, int32_t originLane,
	    int32_t mania, int32_t strumlineCount) {
		if (clipboard.empty()) return 0;
		if (mania < 1) mania = 1;
		if (strumlineCount < 1) strumlineCount = 1;
		const ClipNote& anchor = clipboard[0];
		auto wrapMod = [](int64_t v, int64_t m) -> int64_t {
			const int64_t r = v % m;
			return r < 0 ? r + m : r;
		};
		std::vector<StagedNote> toAdd;
		toAdd.reserve(clipboard.size());
		{
			std::shared_lock<std::shared_mutex> lk(dataMutex);
			for (const ClipNote& cn : clipboard) {
				const double abs = anchorPos + cn.position;
				const uint32_t landIndex = (uint32_t)wrapMod((int64_t)originIndex + ((int64_t)cn.index - (int64_t)anchor.index), mania);
				const uint32_t landLane = (uint32_t)wrapMod((int64_t)originLane + ((int64_t)cn.lane - (int64_t)anchor.lane), strumlineCount);
				if (findNoteAtLocked(landIndex, landLane, abs) >= 0) continue;
				StagedNote sn;
				sn.position = abs;
				sn.duration = cn.duration;
				sn.index = landIndex;
				sn.type = cn.type;
				sn.lane = landLane;
				toAdd.push_back(sn);
			}
		}
		if (toAdd.empty()) return 0;
		stagedNotes = std::move(toAdd);
		return addNotes();
	}



	int64_t findNoteAt(int32_t index, int32_t lane, double position, int32_t strumlineCount) {
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		return findNoteAtLocked((uint32_t)index, (uint32_t)lane, position,
		    strumlineCount);
	}



	int64_t findNoteAtSlot(int32_t index, int32_t lane, double position) {
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		return findNoteAtLocked((uint32_t)index, (uint32_t)lane, position, 0);
	}


	int64_t findNoteNear(int32_t index, int32_t lane, double position, double tolerance, int32_t strumlineCount) {
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		return store.findNoteNear(index, lane, position, tolerance, strumlineCount);
	}



	int64_t findNotesNear(int32_t index, int32_t lane, double position, double tolerance, int32_t strumlineCount) {
		rangeBlockLength = 0;
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		rangeBlockLength = store.findNotesNear(index, lane, position, tolerance,
			strumlineCount, rangeBlock);
		return rangeBlockLength;
	}




	int64_t lowerBoundPos(double position) {
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		return store.lowerBoundPos(position);
	}

	int64_t upperBoundPos(double position) {
		std::shared_lock<std::shared_mutex> lk(dataMutex);
		return store.upperBoundPos(position);
	}

	int32_t getAddedRangeCount() const { return addedRangeCount; }
	int64_t getAddedRangeLo(int32_t at) const {
		if (at < 0 || at >= addedRangeCount) return -1;
		return addedRanges[(size_t)(2 * at)];
	}
	int64_t getAddedRangeHi(int32_t at) const {
		if (at < 0 || at >= addedRangeCount) return -1;
		return addedRanges[(size_t)(2 * at + 1)];
	}

	bool save() {










		std::vector<uint8_t> bytes;
		{
			std::unique_lock<std::shared_mutex> lk(dataMutex);
			if (filename.empty()) return false;
			if (!store.snapshotTo(bytes)) return false;


			dirty = false;
			ChartSaver::queue(filename, std::move(bytes));
		}
		ChartSaver::drain();
		if (!ChartSaver::lastWriteOk()) {


			std::unique_lock<std::shared_mutex> lk(dataMutex);
			dirty = true;
			return false;
		}
		return true;
	}

	bool saveAs(const char* path) {
		std::vector<uint8_t> bytes;
		{
			std::unique_lock<std::shared_mutex> lk(dataMutex);
			if (!store.snapshotTo(bytes)) return false;
			dirty = false;
			ChartSaver::queue(path, std::move(bytes));
		}
		ChartSaver::drain();
		if (!ChartSaver::lastWriteOk()) {
			std::unique_lock<std::shared_mutex> lk(dataMutex);
			dirty = true;
			return false;
		}
		{
			std::unique_lock<std::shared_mutex> lk(dataMutex);
			filename = path;
			loadedFromDisk = true;
		}
		return true;
	}

	void createNew(const char* path, int64_t initialCapacity = 4096) {
		(void)initialCapacity;
		std::unique_lock<std::shared_mutex> lk(dataMutex);
		store.clear();
		filename = path;
		dirty = false;
		loadedFromDisk = true;
		std::ofstream file(path, std::ios::binary | std::ios::trunc);
	}
};

static ChartFileReader* gReader = nullptr;

void core_loadChart(const char* path) {
	if (gReader) { delete gReader; gReader = nullptr; }
	ChartSaver::drain();
	gReader = new ChartFileReader();
	gReader->open(path);
}

void core_createChart(const char* path) {
	if (gReader) { delete gReader; gReader = nullptr; }
	ChartSaver::drain();
	gReader = new ChartFileReader();
	gReader->createNew(path);
}

void core_destroyChart() {
	if (gReader) { delete gReader; gReader = nullptr; }
	ChartSaver::drain();
}

bool core_saveChart() { if (!gReader) return false; return gReader->save(); }
void core_setEditorMode(bool enabled) { if (gReader) gReader->setEditorMode(enabled); }
void core_setApplyingNotes(bool enabled) { if (gReader) gReader->setApplyingNotes(enabled); }
double core_getNote_pos(int64_t index) { if (!gReader) return 0.0; return gReader->getNote_pos(index); }
double core_getNote_dur(int64_t index) { if (!gReader) return 0.0; return gReader->getNote_dur(index); }
uint64_t core_getNote_kind(int64_t index) { if (!gReader) return 0; return gReader->getNote_kind(index); }
bool core_getNoteFields(int64_t index, double& pos, double& dur, uint64_t& kind) {
	if (!gReader) { pos = 0.0; dur = 0.0; kind = 0; return false; }
	return gReader->getNoteFields(index, pos, dur, kind);
}



static double gNoteScratchPos = 0.0;
static double gNoteScratchDur = 0.0;
static uint64_t gNoteScratchKind = 0;
int64_t core_getNoteFields3(int64_t index) {
	double p_ = 0.0, d_ = 0.0;
	uint64_t k_ = 0;
	if (!gReader) { gNoteScratchPos = 0.0; gNoteScratchDur = 0.0; gNoteScratchKind = 0; return 0; }
	gReader->getNoteFields(index, p_, d_, k_);
	gNoteScratchPos = p_;
	gNoteScratchDur = d_;
	gNoteScratchKind = k_;
	return (int64_t)k_;
}
double core_getNoteFieldsPos() { return gNoteScratchPos; }
double core_getNoteFieldsDur() { return gNoteScratchDur; }
int64_t core_soaPrepare(int64_t start, int64_t count, bool includeDuration) {
	if (!gReader) return 0;
	return gReader->soaLoad(start, count, includeDuration);
}
double* core_soaFlat() { return gReader ? gReader->soaFlat() : nullptr; }
uint64_t core_soaElemCount() { return gReader ? gReader->soaElemCount() : 0u; }
uint64_t core_soaBlockBytes() { return gReader ? gReader->soaBlockBytes() : 0u; }

bool core_soaViewBegin() { return gReader ? gReader->soaViewBegin() : false; }
bool core_soaViewNext() { return gReader ? gReader->soaViewNext() : false; }
double core_soaViewPos() { return gReader ? gReader->soaViewPos() : 0.0; }
double core_soaViewDur() { return gReader ? gReader->soaViewDur() : 0.0; }
int64_t core_soaViewKind() { return gReader ? gReader->soaViewKind() : 0; }
int64_t core_soaViewCount() { return gReader ? gReader->soaViewCount() : 0; }
double* core_soaPack() { return gReader ? gReader->soaPack() : nullptr; }
int64_t core_soaPackedCount() { return gReader ? gReader->soaPackedCount() : 0; }

int64_t core_addNote(double position, double duration, int index, int type, int lane) {
	if (!gReader) {
		return -1;
	}
	return gReader->addNote(position, duration,
		static_cast<uint32_t>(index), static_cast<uint32_t>(type),
		static_cast<uint32_t>(lane));
}

int64_t core_insertNoteAtId(int64_t id, double position, double duration,
	int index, int type, int lane) {
	if (!gReader) return -1;
	return gReader->insertNoteAtId(id, position, duration,
		static_cast<uint32_t>(index), static_cast<uint32_t>(type),
		static_cast<uint32_t>(lane));
}

void core_insertNote(double globalPosition, double duration, int index, int type) {
	if (!gReader) return;
	gReader->insertNote(globalPosition, duration,
		static_cast<uint32_t>(index), static_cast<uint32_t>(type));
}

void core_removeNote(int64_t globalIndex) {
	if (!gReader) {
		return;
	}
	gReader->removeNote(globalIndex);
}
int64_t core_getLength() { if (!gReader) return 0; return gReader->getLength(); }

bool core_getJudgement(int64_t globalIndex) {
	if (!gReader) return false;
	return gReader->getJudgement(globalIndex);
}

void core_setJudgement(int64_t globalIndex, bool value) {
	if (!gReader) return;
	gReader->setJudgement(globalIndex, value);
}

bool core_getHitFlag(int64_t globalIndex) {
	if (!gReader) return false;
	return gReader->getHitFlag(globalIndex);
}

int core_getJudgeState(int64_t globalIndex) {
	if (!gReader) return 0;
	return gReader->getJudgeState(globalIndex);
}

ShardedNoteStore* core_testStore() { return gReader ? gReader->testStore() : nullptr; }

void core_setHitFlag(int64_t globalIndex, bool value) {
	if (!gReader) return;
	gReader->setHitFlag(globalIndex, value);
}



void core_clearJudgements() {
	if (!gReader) return;
	gReader->clearJudgements();
}



int64_t core_getNotesFromRange(int32_t strumlineCount, int32_t lane, int32_t index,
	int64_t fromIndex, int64_t toIndex) {
	if (!gReader) return 0;
	return gReader->getNotesFromRange(strumlineCount, lane, index, fromIndex, toIndex);
}

int64_t core_getRangeNoteAt(int32_t at) {
	if (!gReader) return -1;
	return gReader->getRangeNoteAt(at);
}



void core_stageNote(double position, double duration, int32_t index, int32_t type, int32_t lane) {
	if (!gReader) return;
	gReader->stageNote(position, duration,
		static_cast<uint32_t>(index), static_cast<uint32_t>(type), static_cast<uint32_t>(lane));
}

int64_t core_addNotes() {
	if (!gReader) {
		return 0;
	}
	return gReader->addNotes();
}

void core_stageRemovalRange(int64_t lo, int64_t hi) {
	if (!gReader) return;
	gReader->stageRemovalRange(lo, hi);
}

int64_t core_removeNotesFromRangeArray() {
	if (!gReader) {
		return 0;
	}
	return gReader->removeNotesFromRangeArray();
}

void core_clearStaged() {
	if (!gReader) return;
	gReader->clearStaged();
}



void core_stageMirrorRange(int64_t lo, int64_t hi) {
	if (!gReader) return;
	gReader->stageMirrorRange(lo, hi);
}

int64_t core_mirrorNotesFromSelectionRanges(int32_t indexLo, int32_t indexHi) {
	if (!gReader) return 0;
	return gReader->mirrorNotes(indexLo, indexHi);
}



void core_stageShiftRange(int64_t lo, int64_t hi) {
	if (!gReader) return;
	gReader->stageShiftRange(lo, hi);
}

int64_t core_shiftNotesFromSelectionRanges(int32_t dIndex, int32_t dLane,
    int32_t mania, int32_t strumlineCount) {
	if (!gReader) return 0;
	return gReader->shiftNotes(dIndex, dLane, mania, strumlineCount);
}

int32_t core_getAddedRangeCount() {
	if (!gReader) return 0;
	return gReader->getAddedRangeCount();
}

int64_t core_getAddedRangeLo(int32_t at) {
	if (!gReader) return -1;
	return gReader->getAddedRangeLo(at);
}

int64_t core_getAddedRangeHi(int32_t at) {
	if (!gReader) return -1;
	return gReader->getAddedRangeHi(at);
}



void core_stageClipboardRange(int64_t lo, int64_t hi) {
	if (!gReader) return;
	gReader->stageClipboardRange(lo, hi);
}

int64_t core_clipboardCopy() {
	if (!gReader) return 0;
	return gReader->clipboardCopy();
}

int64_t core_clipboardPaste(double anchorPos, int32_t originIndex, int32_t originLane,
    int32_t mania, int32_t strumlineCount) {
	if (!gReader) return 0;
	return gReader->clipboardPaste(anchorPos, originIndex, originLane, mania, strumlineCount);
}

int64_t core_clipboardCount() {
	if (!gReader) return 0;
	return gReader->clipboardCount();
}

bool core_clipboardHas() {
	if (!gReader) return false;
	return gReader->clipboardHas();
}

void core_clipboardClear() {
	if (!gReader) return;
	gReader->clipboardClear();
}



int32_t core_captureRemovalSnapshot() {
	if (!gReader) return -1;
	return gReader->captureRemovalSnapshot();
}

int64_t core_replayRemovalSnapshot(int32_t id) {
	if (!gReader) return 0;
	return gReader->replayRemovalSnapshot(id);
}

void core_dropRemovalSnapshot(int32_t id) {
	if (!gReader) return;
	gReader->dropRemovalSnapshot(id);
}



int64_t core_findNoteAt(int32_t index, int32_t lane, double position, int32_t strumlineCount) {
	if (!gReader) return -1;
	return gReader->findNoteAt(index, lane, position, strumlineCount);
}

int64_t core_findNoteAtSlot(int32_t index, int32_t lane, double position) {
	if (!gReader) return -1;
	return gReader->findNoteAtSlot(index, lane, position);
}

int64_t core_findNoteNear(int32_t index, int32_t lane, double position, double tolerance, int32_t strumlineCount) {
	if (!gReader) return -1;
	return gReader->findNoteNear(index, lane, position, tolerance, strumlineCount);
}

int64_t core_findNotesNear(int32_t index, int32_t lane, double position, double tolerance, int32_t strumlineCount) {
	if (!gReader) return 0;
	return gReader->findNotesNear(index, lane, position, tolerance, strumlineCount);
}



int64_t core_lowerBoundPos(double position) {
	if (!gReader) return 0;
	return gReader->lowerBoundPos(position);
}

int64_t core_upperBoundPos(double position) {
	if (!gReader) return 0;
	return gReader->upperBoundPos(position);
}