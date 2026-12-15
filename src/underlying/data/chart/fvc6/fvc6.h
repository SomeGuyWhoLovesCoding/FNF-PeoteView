// FVC6 — the time-sharded, structure-of-arrays chart format.
//
// One shard is one independently compressed time slice. A shard spans
// between 1/16 s (0.0625 s) and 2 s; the encoder picks the longest span
// that keeps the shard at or below kTargetShardNotes, so a sparse chart
// gets 2 s shards and a dense chart gets shorter ones. There is no
// segment layer: the shard IS the compression unit.
//
// Every shard stores the note fields in SEPARATE planes:
//   position | duration | index | type | lane
// The index plane keeps the full 32-bit column value, so splitting it
// out does not change the meaning of the index (ambient note occlusion
// can compare the index plane directly). Constant fields are folded into
// the shard header, and each plane picks palette / fixed-width / verbatim
// encoding independently. A whole-shard raw fallback keeps the format
// from ever being larger than 24 bytes per note.
//
// File layout (little-endian):
//   [FileHeader 64][DirEntry...][file seek table][shard blobs...]
// The file seek table is one uint32 shard index per 1 s bucket. A v4
// shard payload is [seek table][meta][pos][dur][idx][lane][type]; the
// per-shard seek table has one checkpoint every kSeekStride notes so a
// reader can decode any note range without decoding the whole shard.
// The directory carries first/last positions for O(log S) routing without
// touching a shard payload.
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
#include <cstring>
#include <limits>
#include <memory>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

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
static constexpr uint32_t kMaxShardNotes = 65535;      // uint16 header count
static constexpr uint32_t kTargetShardNotes = 4096;    // adaptive target
static constexpr uint32_t kShardUnitsMin = 1;          // 1/16 s
static constexpr uint32_t kShardUnitsMax = 32;         // 32/16 s = 2 s
static constexpr double   kShardUnitSeconds = 0.0625;  // one 1/16 s unit
static constexpr uint32_t kSeekStride = 64;            // notes per shard checkpoint
static constexpr double   kSeekIntervalSeconds = 1.0;  // file seek bucket width
static constexpr uint16_t kFileVersion = 4;            // v4: seek tables
static constexpr uint16_t kLegacyFileVersion = 3;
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

static inline uint64_t fnv1a(const uint8_t* p, size_t n, uint64_t h = 0xcbf29ce484222325ull) {
	for (size_t i = 0; i < n; ++i) { h ^= p[i]; h *= 0x100000001b3ull; }
	return h;
}
static inline uint32_t fnv1a32(const uint8_t* p, size_t n) {
	const uint64_t h = fnv1a(p, n);
	return (uint32_t)(h ^ (h >> 32));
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
// Header records
// ============================================================
#pragma pack(push, 1)
struct FileHeader {
	char     magic[4];        // "FVC6"
	uint16_t ver;             // 3 legacy / 4 with seek tables
	uint16_t headerBytes;     // 64
	uint32_t shardCount;
	uint32_t flags;
	uint64_t noteCount;
	uint64_t dirOffset;       // 64
	uint64_t dataOffset;
	uint64_t fileBytes;
	uint64_t bodyHash;
	uint64_t reserved;
};
static_assert(sizeof(FileHeader) == 64, "FVC6 file header is 64 bytes");

// In-memory directory entry. The on-disk directory is varint-packed; this
// struct is the parsed form used by the core and by tests.
struct DirEntry {
	uint64_t firstPosBits;    // f64 bits, routing key AND position base
	uint64_t dataOffset;      // absolute payload offset
	uint32_t compressedBytes; // payload bytes (no per-shard header)
	uint32_t noteCount;
	int16_t  scaleExp;
	uint8_t  shardUnits;      // 1..32, each unit is 1/16 s
	uint8_t  constMask;       // bit0 idx, bit1 type, bit2 lane, bit3 dur
	uint8_t  flags;           // kFlag*
	uint32_t seekBytes;       // v4: checkpoint table prefix of the payload
	uint32_t posBytes;
	uint32_t durBytes;
	uint32_t idxBytes;
	uint32_t laneBytes;
	uint32_t typeBytes;
	uint32_t payloadHash;
};

struct ShardHeader {
	char     magic[4];        // "F6S2"
	uint16_t ver;             // 2
	uint16_t flags;           // see kFlag*
	uint16_t noteCount;
	int16_t  scaleExp;
	uint8_t  shardUnits;      // 1..32, each unit is 1/16 s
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
};

static inline double shardSecondsOf(const DirEntry& e) {
	return (double)e.shardUnits * kShardUnitSeconds;
}
static inline double shardSecondsOf(const ShardHeader& h) {
	return (double)h.shardUnits * kShardUnitSeconds;
}

// ============================================================
// Whole-file validation
// ============================================================
struct ParsedFile {
	FileHeader hdr{};
	std::vector<DirEntry> dirOwned;
	const DirEntry* dir = nullptr;
	std::vector<uint64_t> offsets;   // absolute shard offsets, same order as dir
	std::vector<uint32_t> seekShards; // file seek table: shard per 1 s bucket
	bool ok = false;
	uint64_t shardOffset(uint32_t i) const { return offsets[i]; }
	// First shard whose position range can contain `pos` (or the last shard
	// when `pos` is beyond the chart). Uses the file seek table when present:
	// O(1) bucket lookup plus at most a couple of refinement steps.
	uint32_t shardForPosition(double pos) const {
		if (hdr.shardCount == 0) return 0;
		uint32_t s = 0;
		if (!seekShards.empty()) {
			uint64_t b = 0;
			if (pos > 0.0) b = (uint64_t)std::floor(pos / kSeekIntervalSeconds);
			if (b >= seekShards.size()) b = (uint64_t)seekShards.size() - 1;
			s = seekShards[(size_t)b];
			if (s >= hdr.shardCount) s = hdr.shardCount - 1;
			while (s + 1 < hdr.shardCount && doubleOf(dir[s + 1].firstPosBits) <= pos) ++s;
			return s;
		}
		uint32_t lo = 0, hi = hdr.shardCount;
		while (lo < hi) {
			const uint32_t mid = lo + (hi - lo) / 2;
			if (doubleOf(dir[mid].firstPosBits) <= pos) lo = mid + 1;
			else hi = mid;
		}
		return lo == 0 ? 0 : lo - 1;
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

static inline size_t constMetaBytes(uint8_t mask) {
	return (mask & 1u ? 4u : 0u) + (mask & 2u ? 3u : 0u)
		+ (mask & 4u ? 1u : 0u) + (mask & 8u ? 8u : 0u);
}

static inline bool parseFile(const uint8_t* data, size_t size, ParsedFile& out) {
	out = ParsedFile();
	if (!data || size < sizeof(FileHeader)) return false;
	FileHeader h;
	std::memcpy(&h, data, sizeof(h));
	if (std::memcmp(h.magic, "FVC6", 4) != 0) return false;
	if ((h.ver != kLegacyFileVersion && h.ver != kFileVersion)
		|| h.headerBytes != sizeof(FileHeader)) return false;
	if (h.flags != 0) return false;
	if (h.dirOffset != sizeof(FileHeader)) return false;
	if (h.dataOffset < sizeof(FileHeader) || h.dataOffset > h.fileBytes || h.fileBytes != size) return false;
	if (h.shardCount > (uint64_t)(h.dataOffset - sizeof(FileHeader))) return false;
	if (h.noteCount > (uint64_t)h.shardCount * kMaxShardNotes) return false;
	if (h.shardCount == 0 && h.noteCount != 0) return false;
	out.dirOwned.reserve(h.shardCount);
	out.offsets.reserve(h.shardCount);
	const uint8_t* p = data + h.dirOffset;
	const uint8_t* const dirEnd = data + h.dataOffset;
	uint64_t sum = 0;
	double prevFirst = 0.0;
	bool havePrev = false;
	for (uint32_t i = 0; i < h.shardCount; ++i) {
		if (p + 8 > dirEnd) return false;
		DirEntry e{};
		std::memcpy(&e.firstPosBits, p, 8);
		p += 8;
		uint64_t cb = 0, nc = 0;
		if (!getVar(p, dirEnd, cb) || !getVar(p, dirEnd, nc)) return false;
		if (p + 4 > dirEnd) return false;
		e.shardUnits = *p++;
		e.scaleExp = (int8_t)*p++;
		e.constMask = *p++;
		e.flags = *p++;
		uint64_t sizes[5] = { 0, 0, 0, 0, 0 };
		for (int k = 0; k < 5; ++k)
			if (!getVar(p, dirEnd, sizes[k])) return false;
		uint64_t seekBytes = 0;
		if (h.ver >= kFileVersion) {
			if (!getVar(p, dirEnd, seekBytes)) return false;
			if (seekBytes > 0xFFFFFFFFull || seekBytes > cb) return false;
		}
		if (p + 4 > dirEnd) return false;
		std::memcpy(&e.payloadHash, p, 4);
		p += 4;
		if (cb == 0 || cb > 0xFFFFFFFFull) return false;
		if (nc == 0 || nc > kMaxShardNotes) return false;
		if (e.shardUnits < kShardUnitsMin || e.shardUnits > kShardUnitsMax) return false;
		if (e.scaleExp < 0 || e.scaleExp > 62) return false;
		if (e.constMask & ~(uint8_t)0x0F) return false;
		if (e.flags & ~(uint8_t)(kFlagPosEscapes | kFlagPosRaw | kFlagDurRaw | kFlagShardRaw)) return false;
		const double first = doubleOf(e.firstPosBits);
		if (!std::isfinite(first)) return false;
		if (havePrev && first < prevFirst) return false;
		prevFirst = first;
		havePrev = true;
		e.compressedBytes = (uint32_t)cb;
		e.noteCount = (uint32_t)nc;
		e.seekBytes = (uint32_t)seekBytes;
		e.posBytes = (uint32_t)sizes[0];
		e.durBytes = (uint32_t)sizes[1];
		e.idxBytes = (uint32_t)sizes[2];
		e.laneBytes = (uint32_t)sizes[3];
		e.typeBytes = (uint32_t)sizes[4];
		for (int k = 0; k < 5; ++k)
			if (sizes[k] > 0xFFFFFFFFull) return false;
		const uint64_t meta = constMetaBytes(e.constMask);
		if (e.flags & kFlagShardRaw) {
			if (e.constMask != 0 || e.seekBytes != 0 || sizes[0] || sizes[1] || sizes[2] || sizes[3] || sizes[4]) return false;
			if ((uint64_t)e.compressedBytes != (uint64_t)e.noteCount * sizeof(Note)) return false;
		}
		else {
			uint64_t planeSum = 0;
			for (int k = 0; k < 5; ++k) planeSum += sizes[k];
			if (meta + planeSum + e.seekBytes != e.compressedBytes) return false;
			const uint8_t constBits[5] = { 0, 8, 1, 4, 2 };
			for (int k = 0; k < 5; ++k) {
				if (constBits[k] && (e.constMask & constBits[k])) {
					if (sizes[k] != 0) return false;
				}
				else if (sizes[k] == 0) return false;
			}
		}
		out.dirOwned.push_back(e);
		sum += e.noteCount;
	}
	if (h.ver >= kFileVersion) {
		const size_t seekRem = (size_t)(dirEnd - p);
		if (seekRem % 4 != 0) return false;
		const size_t seekCount = seekRem / 4;
		if (h.shardCount == 0 && seekCount != 0) return false;
		out.seekShards.resize(seekCount);
		uint32_t prevShard = 0;
		for (size_t k = 0; k < seekCount; ++k) {
			uint32_t s = 0;
			std::memcpy(&s, p + k * 4, 4);
			if (s >= h.shardCount) return false;
			if (k && s < prevShard) return false;
			out.seekShards[k] = s;
			prevShard = s;
		}
		p = dirEnd;
	}
	if (p != dirEnd) return false;
	if (sum != h.noteCount) return false;
	uint64_t off = h.dataOffset;
	for (uint32_t i = 0; i < h.shardCount; ++i) {
		DirEntry& e = out.dirOwned[i];
		e.dataOffset = off;
		out.offsets.push_back(off);
		if ((uint64_t)e.compressedBytes > h.fileBytes - off) return false;
		off += e.compressedBytes;
	}
	if (off != h.fileBytes) return false;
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

static void chooseScale(const Note* notes, size_t n, int& E, bool& anyEscape, PosPlan& plan) {
	// Positions are coded RELATIVE to the shard's first note. A shard is
	// at most 2 s long, so a high dyadic scale (which makes common ms
	// positions exact) still fits int64 even when the absolute chart time
	// is large. This is what keeps 0.075 s / 0.125 s grids from escaping
	// every note to a raw double.
	const double base = n ? notes[0].pos : 0.0;
	double maxOffset = 0.0;
	int need = 0;
	for (size_t i = 0; i < n; ++i) {
		const double d = notes[i].pos - base;
		if (d > maxOffset) maxOffset = d;
		if (d == 0.0) continue;
		int e = 0;
		std::frexp(d, &e);
		const int want = 53 - e;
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

struct PosSeekSample {
	size_t note = 0;
	uint64_t bit = 0;
	uint64_t qPrev = 0;
	uint64_t prevGap = 0;
};
struct DurSeekSample {
	size_t note = 0;
	uint64_t bit = 0;
	uint64_t prevBits = 0;
};
struct SeekPoint {
	uint32_t note = 0;
	uint64_t posBit = 0;
	uint64_t durBit = 0;
	uint64_t qPrev = 0;
	uint64_t prevGap = 0;
	uint64_t durPrev = 0;
};

static bool encodePos(const Note* notes, size_t n, int& E, PosPlan& plan,
					  std::vector<uint8_t>& out, bool& anyEscape,
					  std::vector<PosSeekSample>* seekOut = nullptr) {
	if (seekOut) seekOut->clear();
	chooseScale(notes, n, E, anyEscape, plan);
	buildGapDict(plan, plan.gapDict);

	BitWriter w;
	w.putU(plan.q.empty() ? 0 : plan.q[0]);
	w.putU(plan.gridG);
	w.putU(plan.gridR);
	w.put((uint32_t)plan.gapDict.size(), 4);
	for (uint64_t g : plan.gapDict) w.putU(g);
	const int gapBits = ceilLog2((uint32_t)plan.gapDict.size());
	if (n > 1) w.putU(plan.q[1] - plan.q[0]);
	uint64_t prev = n > 1 ? plan.q[1] - plan.q[0] : 0;
	for (size_t i = 2; i < n; ++i) {
		if (seekOut && i >= kSeekStride && (i % kSeekStride) == 0) {
			PosSeekSample s;
			s.note = i;
			s.bit = (uint64_t)w.out.size() * 8u + (uint64_t)w.bits;
			s.qPrev = plan.q[i - 1];
			s.prevGap = plan.q[i - 1] - plan.q[i - 2];
			seekOut->push_back(s);
		}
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

	const size_t rawBytes = n * 8;
	if (w.out.size() <= rawBytes) {
		out = std::move(w.out);
		return true;
	}
	BitWriter r;
	for (size_t i = 0; i < n; ++i) r.put64(bitsOf(notes[i].pos));
	r.flush();
	out = std::move(r.out);
	return false;
}

static bool decodePosInto(const uint8_t* data, size_t bytes, size_t n, int E,
						  uint16_t flags, double basePos, Note* out) {
	if (flags & kFlagPosRaw) {
		BitReader r(data, bytes);
		for (size_t i = 0; i < n; ++i) out[i].pos = doubleOf(r.get64());
		if (!r.ok || !r.done()) return false;
	} else {
		if (E < 0 || E > 62) return false;
		BitReader r(data, bytes);
		const uint64_t q0 = r.getU();
		const uint64_t G = r.getU();
		const uint64_t R = r.getU();
		const uint32_t dictCount = r.get(4);
		if (dictCount > 8 || G == 0) return false;
		uint64_t dict[8];
		for (uint32_t i = 0; i < dictCount; ++i) dict[i] = r.getU();

		auto writeAt = [&](size_t i, uint64_t q) -> bool {
			if (q > (UINT64_MAX - R) / G) return false;
			const uint64_t uk = q * G + R;
			if (uk > (uint64_t)INT64_MAX) return false;
			out[i].pos = basePos + posOfK((int64_t)uk, E);
			return true;
		};
		if (!writeAt(0, q0)) return false;
		if (n > 1) {
			const uint64_t dq = r.getU();
			if (q0 > UINT64_MAX - dq) return false;
			uint64_t q = q0 + dq;
			uint64_t prevGap = dq;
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
				if (esc[i]) out[i].pos = doubleOf(r.get64());
		}
		if (!r.ok || !r.done()) return false;
	}
	for (size_t i = 0; i < n; ++i)
		if (!std::isfinite(out[i].pos)) return false;
	for (size_t i = 1; i < n; ++i)
		if (out[i].pos < out[i - 1].pos) return false;
	return true;
}

// ============================================================
// Duration codec
// tap run        -> 1 bit ("same as previous")
// same sustain   -> 1 bit
// known sustain  -> 2 + id bits
// new sustain    -> 2 + 64 raw bits (rare)
// A raw duration plane is selected when the packed form is not smaller.
// ============================================================
static void buildDurDict(const Note* notes, size_t n, std::vector<uint64_t>& dict) {
	std::unordered_map<uint64_t, uint32_t> freq;
	for (size_t i = 0; i < n; ++i) {
		if (!(notes[i].dur > 0.0)) continue;
		++freq[bitsOf(notes[i].dur)];
	}
	std::vector<std::pair<uint32_t, uint64_t>> v;
	v.reserve(freq.size());
	for (auto& kv : freq) v.emplace_back(kv.second, kv.first);
	std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) {
		if (a.first != b.first) return a.first > b.first;
		return a.second < b.second;
	});
	dict.clear();
	for (size_t i = 0; i < v.size() && i < 63; ++i) dict.push_back(v[i].second);
}

static void encodeDur(const Note* notes, size_t n, std::vector<uint8_t>& out, bool& raw, uint64_t& constBits,
		std::vector<DurSeekSample>* seekOut = nullptr) {
	if (seekOut) seekOut->clear();
	constBits = n ? bitsOf(notes[0].dur) : 0;
	bool allSame = true;
	for (size_t i = 1; i < n; ++i)
		if (bitsOf(notes[i].dur) != constBits) { allSame = false; break; }
	if (allSame && n) { out.clear(); raw = false; return; }

	std::vector<uint64_t> dict;
	buildDurDict(notes, n, dict);
	BitWriter w;
	w.put((uint32_t)dict.size(), 8);
	for (uint64_t d : dict) w.put64(d);
	const int idBits = ceilLog2((uint32_t)dict.size());
	uint64_t prev = bitsOf(0.0);
	for (size_t i = 0; i < n; ++i) {
		if (seekOut && i >= kSeekStride && (i % kSeekStride) == 0) {
			DurSeekSample s;
			s.note = i;
			s.bit = (uint64_t)w.out.size() * 8u + (uint64_t)w.bits;
			s.prevBits = prev;
			seekOut->push_back(s);
		}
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
			size_t di = 0;
			for (; di < dict.size(); ++di) if (dict[di] == b) break;
			if (di < dict.size()) {
				w.put(1, 1);
				w.put((uint32_t)di, idBits);
			} else {
				w.put(0, 1);
				w.put64(b);
			}
		}
		prev = b;
	}
	w.flush();

	if (w.out.size() < n * 8) {
		out = std::move(w.out);
		raw = false;
		return;
	}
	BitWriter r;
	for (size_t i = 0; i < n; ++i) r.put64(bitsOf(notes[i].dur));
	r.flush();
	out = std::move(r.out);
	raw = true;
}

static bool decodeDurInto(const uint8_t* data, size_t bytes, size_t n, uint64_t constBits,
						  bool isConst, bool raw, Note* out) {
	if (isConst) {
		const double d = doubleOf(constBits);
		if (!std::isfinite(d) || d < 0.0) return false;
		for (size_t i = 0; i < n; ++i) out[i].dur = d;
		return true;
	}
	BitReader r(data, bytes);
	if (raw) {
		for (size_t i = 0; i < n; ++i) out[i].dur = doubleOf(r.get64());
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
			out[i].dur = d;
			prev = b;
		}
	}
	return r.ok && r.done();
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

static void encodePlane(const uint32_t* v, size_t n, int field, std::vector<uint8_t>& out) {
	std::vector<uint32_t> distinct(v, v + n);
	std::sort(distinct.begin(), distinct.end());
	distinct.erase(std::unique(distinct.begin(), distinct.end()), distinct.end());
	uint32_t maxV = 0;
	for (size_t i = 0; i < n; ++i) if (v[i] > maxV) maxV = v[i];
	const int rawBits = bitsFor(maxV);
	const int fb = fieldBytes(field);

	auto bitSize = [&](int bits) { return (size_t)((n * (uint64_t)bits + 7) / 8); };
	const size_t paletteBytes = 2 + distinct.size() * 4 + bitSize(ceilLog2((uint32_t)distinct.size()));
	const size_t fixedBytes = 1 + bitSize(rawBits);
	const size_t rawBytes = 1 + n * (size_t)fb;

	uint8_t mode;
	if (distinct.size() > 1 && distinct.size() <= 64 && paletteBytes <= fixedBytes && paletteBytes <= rawBytes)
		mode = 0;
	else if (fixedBytes <= rawBytes)
		mode = 1;
	else
		mode = 2;

	BitWriter w;
	w.put(mode, 8);
	if (mode == 0) {
		w.put((uint32_t)distinct.size(), 8);
		for (uint32_t d : distinct) w.put(d, 32);
		const int bits = ceilLog2((uint32_t)distinct.size());
		for (size_t i = 0; i < n; ++i) {
			const uint32_t id = (uint32_t)(std::lower_bound(distinct.begin(), distinct.end(), v[i]) - distinct.begin());
			w.put(id, bits);
		}
	} else if (mode == 1) {
		w.put((uint32_t)rawBits, 8);
		for (size_t i = 0; i < n; ++i) w.put(v[i], rawBits);
	} else {
		w.put((uint32_t)fb, 8);
		for (size_t i = 0; i < n; ++i)
			for (int b = 0; b < fb; ++b) w.put((v[i] >> (8 * b)) & 0xFFu, 8);
	}
	w.flush();
	out = std::move(w.out);
}

static bool decodePlaneInto(const uint8_t* data, size_t bytes, size_t n, char* base,
							size_t offset, size_t stride, int shift, uint32_t mask,
							int expectedFb) {
	BitReader r(data, bytes);
	const uint32_t mode = r.get(8);
	uint32_t pal[64];
	auto set = [&](size_t i, uint32_t v) -> bool {
		if ((((uint64_t)v << shift) & 0xFFFFFFFFull & ~(uint64_t)mask) != 0) return false;
		char* p = base + i * stride + offset;
		uint32_t cur;
		std::memcpy(&cur, p, 4);
		cur = (cur & ~mask) | ((v << shift) & mask);
		std::memcpy(p, &cur, 4);
		return true;
	};
	if (mode == 0) {
		const uint32_t count = r.get(8);
		if (count == 0 || count > 64) return false;
		for (uint32_t i = 0; i < count; ++i) pal[i] = r.get(32);
		const int bits = ceilLog2(count);
		for (size_t i = 0; i < n; ++i) {
			const uint32_t id = r.get(bits);
			if (id >= count) return false;
			if (!set(i, pal[id])) return false;
		}
	} else if (mode == 1) {
		const uint32_t bits = r.get(8);
		if (bits == 0 || bits > (uint32_t)expectedFb * 8u) return false;
		for (size_t i = 0; i < n; ++i)
			if (!set(i, r.get((int)bits))) return false;
	} else if (mode == 2) {
		const uint32_t fb = r.get(8);
		if ((int)fb != expectedFb) return false;
		for (size_t i = 0; i < n; ++i) {
			uint32_t v = 0;
			for (uint32_t b = 0; b < fb; ++b) v |= (uint32_t)r.get(8) << (8 * b);
			if (!set(i, v)) return false;
		}
	} else return false;
	return r.ok && r.done();
}

// ============================================================
// Shard encode / decode
// ============================================================
static inline bool allSameU32(const Note* notes, size_t n, uint32_t (*get)(const Note&), uint32_t& out) {
	if (n == 0) { out = 0; return true; }
	out = get(notes[0]);
	for (size_t i = 1; i < n; ++i) if (get(notes[i]) != out) return false;
	return true;
}

static inline void appendLE32(std::vector<uint8_t>& v, uint32_t x) {
	for (int i = 0; i < 4; ++i) v.push_back((uint8_t)(x >> (8 * i)));
}
static inline void appendLE24(std::vector<uint8_t>& v, uint32_t x) {
	for (int i = 0; i < 3; ++i) v.push_back((uint8_t)(x >> (8 * i)));
}
static inline void appendLE64(std::vector<uint8_t>& v, uint64_t x) {
	for (int i = 0; i < 8; ++i) v.push_back((uint8_t)(x >> (8 * i)));
}

static inline bool encodeShard(const Note* notes, size_t n, uint32_t shardUnits,
							   std::vector<uint8_t>& out) {
	out.clear();
	if (n > kMaxShardNotes) return false;
	if (!validSortedNotes(notes, n)) return false;
	if (shardUnits < kShardUnitsMin) shardUnits = kShardUnitsMin;
	if (shardUnits > kShardUnitsMax) shardUnits = kShardUnitsMax;

	ShardHeader h{};
	std::memcpy(h.magic, "F6S2", 4);
	h.ver = 2;
	h.noteCount = (uint16_t)n;
	h.shardUnits = (uint8_t)shardUnits;
	h.scaleExp = 0;

	if (n == 0) {
		h.payloadHash = fnv1a32(nullptr, 0);
		out.resize(sizeof(ShardHeader));
		std::memcpy(out.data(), &h, sizeof(h));
		return true;
	}

	uint32_t cIdx = 0, cType = 0, cLane = 0;
	const bool idxConst = allSameU32(notes, n, [](const Note& x) { return x.idx; }, cIdx);
	const bool typeConst = allSameU32(notes, n, [](const Note& x) { return typeOf(x); }, cType);
	const bool laneConst = allSameU32(notes, n, [](const Note& x) { return laneOf(x); }, cLane);

	uint64_t constDur = bitsOf(notes[0].dur);
	bool durConst = true;
	for (size_t i = 1; i < n; ++i)
		if (bitsOf(notes[i].dur) != constDur) { durConst = false; break; }

	std::vector<uint8_t> durStream;
	bool durRaw = false;
	if (!durConst) encodeDur(notes, n, durStream, durRaw, constDur);

	PosPlan plan;
	int E = 0;
	bool posEscapes = false;
	std::vector<uint8_t> posStream;
	const bool posPacked = encodePos(notes, n, E, plan, posStream, posEscapes);
	h.scaleExp = (int16_t)E;
	h.flags = (uint16_t)((posPacked ? 0 : kFlagPosRaw)
		| (posEscapes ? kFlagPosEscapes : 0)
		| (durRaw ? kFlagDurRaw : 0));

	std::vector<uint8_t> idxStream, laneStream, typeStream;
	if (!idxConst) {
		std::vector<uint32_t> v(n);
		for (size_t i = 0; i < n; ++i) v[i] = notes[i].idx;
		encodePlane(v.data(), n, 0, idxStream);
	}
	if (!laneConst) {
		std::vector<uint32_t> v(n);
		for (size_t i = 0; i < n; ++i) v[i] = laneOf(notes[i]);
		encodePlane(v.data(), n, 2, laneStream);
	}
	if (!typeConst) {
		std::vector<uint32_t> v(n);
		for (size_t i = 0; i < n; ++i) v[i] = typeOf(notes[i]);
		encodePlane(v.data(), n, 1, typeStream);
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
		h.flags |= kFlagShardRaw;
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

static inline std::vector<uint8_t> encodeShard(const Note* notes, size_t n, uint32_t shardUnits = kShardUnitsMax) {
	std::vector<uint8_t> out;
	encodeShard(notes, n, shardUnits, out);
	return out;
}

static inline bool decodeShard(const uint8_t* blob, size_t bytes, uint32_t expectCount,
							   std::vector<Note>& out) {
	out.clear();
	if (!blob || bytes < sizeof(ShardHeader)) return false;
	ShardHeader h;
	std::memcpy(&h, blob, sizeof(h));
	if (std::memcmp(h.magic, "F6S2", 4) != 0 || h.ver != 2) return false;
	if (h.noteCount != expectCount || h.noteCount > kMaxShardNotes) return false;
	if (h.shardUnits < kShardUnitsMin || h.shardUnits > kShardUnitsMax) return false;
	if (h.flags & ~(uint16_t)(kFlagPosEscapes | kFlagPosRaw | kFlagDurRaw | kFlagShardRaw)) return false;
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
					   (h.flags & kFlagDurRaw) != 0, out.data())) return false;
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
	for (size_t i = 0; i < n; ++i)
		if (!validNote(out[i])) return false;
	for (size_t i = 1; i < n; ++i)
		if (out[i].pos < out[i - 1].pos) return false;
	return true;
}

static inline bool decodeShard(const uint8_t* blob, size_t bytes, std::vector<Note>& out) {
	if (!blob || bytes < sizeof(ShardHeader)) return false;
	ShardHeader h;
	std::memcpy(&h, blob, sizeof(h));
	return decodeShard(blob, bytes, h.noteCount, out);
}

// ============================================================
// Compact file shard: the directory carries the metadata, so the file
// payload has no 40-byte header. Unit images still use encodeShard()
// above (a standalone shard with its own header).
// ============================================================
struct FileShardMeta {
	uint32_t posBytes = 0, durBytes = 0, idxBytes = 0, laneBytes = 0, typeBytes = 0;
	uint32_t seekBytes = 0;
	uint32_t payloadHash = 0;
	int16_t scaleExp = 0;
	uint8_t flags = 0;
	uint8_t constMask = 0;
};

static inline void buildSeekTable(size_t n, bool posPacked, bool posEscapes,
		bool durConst, bool durRaw,
		const std::vector<PosSeekSample>& posSamples,
		const std::vector<DurSeekSample>& durSamples,
		std::vector<uint8_t>& out) {
	out.clear();
	if (posEscapes || n <= kSeekStride) return;
	const bool usePos = posPacked;
	const bool useDur = !durConst && !durRaw;
	if (!usePos && !useDur) return;
	const size_t count = (n - 1) / kSeekStride;
	if ((usePos && posSamples.size() != count) || (useDur && durSamples.size() != count)) return;
	uint64_t prevPosBit = 0, prevDurBit = 0;
	for (size_t k = 0; k < count; ++k) {
		const uint64_t posBit = usePos ? posSamples[k].bit : 0;
		const uint64_t durBit = useDur ? durSamples[k].bit : 0;
		if (posBit < prevPosBit || durBit < prevDurBit) { out.clear(); return; }
		putVar(out, posBit - prevPosBit);
		putVar(out, durBit - prevDurBit);
		putVar(out, usePos ? posSamples[k].qPrev : 0);
		putVar(out, usePos ? posSamples[k].prevGap : 0);
		appendLE64(out, useDur ? durSamples[k].prevBits : 0);
		prevPosBit = posBit;
		prevDurBit = durBit;
	}
}

static inline bool parseSeekTable(const uint8_t* data, size_t bytes, size_t n,
		std::vector<SeekPoint>& out) {
	out.clear();
	const size_t count = n > kSeekStride ? (n - 1) / kSeekStride : 0;
	if (count == 0) return bytes == 0;
	if (!data || bytes == 0) return false;
	const uint8_t* p = data;
	const uint8_t* const end = data + bytes;
	out.reserve(count);
	uint64_t posBit = 0, durBit = 0;
	for (size_t k = 0; k < count; ++k) {
		SeekPoint s{};
		s.note = (uint32_t)((k + 1) * kSeekStride);
		uint64_t d = 0;
		if (!getVar(p, end, d)) return false;
		if (d > UINT64_MAX - posBit) return false;
		posBit += d;
		s.posBit = posBit;
		if (!getVar(p, end, d)) return false;
		if (d > UINT64_MAX - durBit) return false;
		durBit += d;
		s.durBit = durBit;
		if (!getVar(p, end, s.qPrev) || !getVar(p, end, s.prevGap)) return false;
		if (p + 8 > end) return false;
		std::memcpy(&s.durPrev, p, 8);
		p += 8;
		out.push_back(s);
	}
	return p == end;
}

static inline bool encodeFileShard(const Note* notes, size_t n, uint32_t shardUnits,
								   std::vector<uint8_t>& out, FileShardMeta& meta) {
	out.clear();
	meta = FileShardMeta();
	if (n == 0 || n > kMaxShardNotes) return false;
	if (!validSortedNotes(notes, n)) return false;
	if (shardUnits < kShardUnitsMin) shardUnits = kShardUnitsMin;
	if (shardUnits > kShardUnitsMax) shardUnits = kShardUnitsMax;

	uint32_t cIdx = 0, cType = 0, cLane = 0;
	const bool idxConst = allSameU32(notes, n, [](const Note& x) { return x.idx; }, cIdx);
	const bool typeConst = allSameU32(notes, n, [](const Note& x) { return typeOf(x); }, cType);
	const bool laneConst = allSameU32(notes, n, [](const Note& x) { return laneOf(x); }, cLane);

	uint64_t constDur = bitsOf(notes[0].dur);
	bool durConst = true;
	for (size_t i = 1; i < n; ++i)
		if (bitsOf(notes[i].dur) != constDur) { durConst = false; break; }

	std::vector<uint8_t> durStream;
	std::vector<DurSeekSample> durSeek;
	bool durRaw = false;
	if (!durConst) encodeDur(notes, n, durStream, durRaw, constDur, &durSeek);

	PosPlan plan;
	int E = 0;
	bool posEscapes = false;
	std::vector<PosSeekSample> posSeek;
	std::vector<uint8_t> posStream;
	const bool posPacked = encodePos(notes, n, E, plan, posStream, posEscapes, &posSeek);
	meta.scaleExp = (int16_t)E;
	meta.flags = (uint8_t)((posPacked ? 0 : kFlagPosRaw)
		| (posEscapes ? kFlagPosEscapes : 0)
		| (durRaw ? kFlagDurRaw : 0));

	std::vector<uint8_t> idxStream, laneStream, typeStream;
	if (!idxConst) {
		std::vector<uint32_t> v(n);
		for (size_t i = 0; i < n; ++i) v[i] = notes[i].idx;
		encodePlane(v.data(), n, 0, idxStream);
	}
	if (!laneConst) {
		std::vector<uint32_t> v(n);
		for (size_t i = 0; i < n; ++i) v[i] = laneOf(notes[i]);
		encodePlane(v.data(), n, 2, laneStream);
	}
	if (!typeConst) {
		std::vector<uint32_t> v(n);
		for (size_t i = 0; i < n; ++i) v[i] = typeOf(notes[i]);
		encodePlane(v.data(), n, 1, typeStream);
	}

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

	std::vector<uint8_t> seekTable;
	buildSeekTable(n, posPacked, posEscapes, durConst, durRaw, posSeek, durSeek, seekTable);

	std::vector<uint8_t> payload;
	payload.reserve(seekTable.size() + metaBytes.size() + posStream.size() + durStream.size()
		+ idxStream.size() + laneStream.size() + typeStream.size());
	payload.insert(payload.end(), seekTable.begin(), seekTable.end());
	payload.insert(payload.end(), metaBytes.begin(), metaBytes.end());
	payload.insert(payload.end(), posStream.begin(), posStream.end());
	payload.insert(payload.end(), durStream.begin(), durStream.end());
	payload.insert(payload.end(), idxStream.begin(), idxStream.end());
	payload.insert(payload.end(), laneStream.begin(), laneStream.end());
	payload.insert(payload.end(), typeStream.begin(), typeStream.end());

	if (payload.size() >= n * sizeof(Note)) {
		payload.resize(n * sizeof(Note));
		std::memcpy(payload.data(), notes, payload.size());
		meta.flags |= kFlagShardRaw;
		meta.constMask = 0;
		meta.scaleExp = 0;
		meta.seekBytes = 0;
		meta.posBytes = meta.durBytes = meta.idxBytes = meta.laneBytes = meta.typeBytes = 0;
	}
	else {
		meta.seekBytes = (uint32_t)seekTable.size();
		meta.posBytes = (uint32_t)posStream.size();
		meta.durBytes = (uint32_t)durStream.size();
		meta.idxBytes = (uint32_t)idxStream.size();
		meta.laneBytes = (uint32_t)laneStream.size();
		meta.typeBytes = (uint32_t)typeStream.size();
	}
	meta.payloadHash = fnv1a32(payload.data(), payload.size());
	out = std::move(payload);
	return true;
}

static inline bool decodeFileShard(const uint8_t* payload, size_t bytes, const DirEntry& e,
								   std::vector<Note>& out) {
	out.clear();
	const size_t n = e.noteCount;
	if (!payload || n == 0 || n > kMaxShardNotes) return false;
	if (bytes != e.compressedBytes) return false;
	if (e.flags & ~(uint8_t)(kFlagPosEscapes | kFlagPosRaw | kFlagDurRaw | kFlagShardRaw)) return false;
	if (e.constMask & ~(uint8_t)0x0F) return false;
	if (fnv1a32(payload, bytes) != e.payloadHash) return false;
	if (e.flags & kFlagShardRaw) {
		if (bytes != n * sizeof(Note) || e.seekBytes != 0) return false;
		out.resize(n);
		std::memcpy(out.data(), payload, bytes);
		for (size_t i = 0; i < n; ++i)
			if (!validNote(out[i])) return false;
		for (size_t i = 1; i < n; ++i)
			if (out[i].pos < out[i - 1].pos) return false;
		return true;
	}
	if (e.scaleExp < 0 || e.scaleExp > 62) return false;
	const double basePos = doubleOf(e.firstPosBits);
	if (!std::isfinite(basePos)) return false;
	const size_t seekBytes = e.seekBytes;
	if (seekBytes > bytes) return false;
	if (seekBytes > 0) {
		std::vector<SeekPoint> seek;
		if (!parseSeekTable(payload, seekBytes, n, seek)) return false;
	}
	const uint8_t* const body = payload + seekBytes;
	const size_t metaBytes = constMetaBytes(e.constMask);
	if (metaBytes > bytes - seekBytes) return false;
	uint32_t cIdx = 0, cType = 0, cLane = 0;
	uint64_t cDur = 0;
	{
		size_t mo = 0;
		if (e.constMask & 1u) { std::memcpy(&cIdx, body + mo, 4); mo += 4; }
		if (e.constMask & 2u) {
			cType = (uint32_t)body[mo] | ((uint32_t)body[mo + 1] << 8) | ((uint32_t)body[mo + 2] << 16);
			mo += 3;
		}
		if (e.constMask & 4u) { cLane = body[mo]; mo += 1; }
		if (e.constMask & 8u) { std::memcpy(&cDur, body + mo, 8); mo += 8; }
	}
	const uint32_t sizes[5] = { e.posBytes, e.durBytes, e.idxBytes, e.laneBytes, e.typeBytes };
	const uint8_t constBits[5] = { 0, 8, 1, 4, 2 };
	uint64_t planeSum = 0;
	for (int i = 0; i < 5; ++i) {
		if (constBits[i] && (e.constMask & constBits[i])) {
			if (sizes[i] != 0) return false;
		}
		else if (sizes[i] == 0) return false;
		planeSum += sizes[i];
	}
	if (planeSum != bytes - seekBytes - metaBytes) return false;
	const uint8_t* ps = body + metaBytes;
	const uint8_t* ds = ps + e.posBytes;
	const uint8_t* is = ds + e.durBytes;
	const uint8_t* ls = is + e.idxBytes;
	const uint8_t* ts = ls + e.laneBytes;
	out.resize(n);
	std::memset(out.data(), 0, n * sizeof(Note));
	if (!decodePosInto(ps, e.posBytes, n, e.scaleExp, e.flags, basePos, out.data())) return false;
	if (!decodeDurInto(ds, e.durBytes, n, cDur, (e.constMask & 8u) != 0,
					   (e.flags & kFlagDurRaw) != 0, out.data())) return false;
	if (e.constMask & 1u) {
		for (size_t i = 0; i < n; ++i) out[i].idx = cIdx;
	} else if (!decodePlaneInto(is, e.idxBytes, n, (char*)out.data(), offsetof(Note, idx),
							   sizeof(Note), 0, 0xFFFFFFFFu, 4)) return false;
	if (e.constMask & 4u) {
		for (size_t i = 0; i < n; ++i) out[i].kindLo |= cLane & 0xFFu;
	} else if (!decodePlaneInto(ls, e.laneBytes, n, (char*)out.data(), offsetof(Note, kindLo),
							   sizeof(Note), 0, 0xFFu, 1)) return false;
	if (e.constMask & 2u) {
		for (size_t i = 0; i < n; ++i) out[i].kindLo |= (cType & 0xFFFFFFu) << 8;
	} else if (!decodePlaneInto(ts, e.typeBytes, n, (char*)out.data(), offsetof(Note, kindLo),
							   sizeof(Note), 8, 0xFFFFFF00u, 3)) return false;
	for (size_t i = 0; i < n; ++i)
		if (!validNote(out[i])) return false;
	for (size_t i = 1; i < n; ++i)
		if (out[i].pos < out[i - 1].pos) return false;
	return true;
}

// ============================================================
// Partial shard decode using the per-shard seek table
// ============================================================
static inline bool decodePosRangeInto(const uint8_t* data, size_t bytes, size_t n, int E,
		uint16_t flags, double basePos, const std::vector<SeekPoint>& seek,
		size_t start, size_t count, Note* out) {
	if (flags & kFlagPosRaw) {
		if (!data || start > UINT64_MAX / 64u) return false;
		BitReader r(data, bytes);
		r.bit = (uint64_t)start * 64u;
		for (size_t j = 0; j < count; ++j) out[j].pos = doubleOf(r.get64());
		if (!r.ok) return false;
	}
	else {
		if (E < 0 || E > 62) return false;
		if (count > 0 && (!data || bytes == 0)) return false;
		BitReader r(data, bytes);
		const uint64_t q0 = r.getU();
		const uint64_t G = r.getU();
		const uint64_t R = r.getU();
		const uint32_t dictCount = r.get(4);
		if (dictCount > 8 || G == 0) return false;
		uint64_t dict[8];
		for (uint32_t i = 0; i < dictCount; ++i) dict[i] = r.getU();
		auto writeAt = [&](size_t j, uint64_t q) -> bool {
			if (q > (UINT64_MAX - R) / G) return false;
			const uint64_t uk = q * G + R;
			if (uk > (uint64_t)INT64_MAX) return false;
			out[j].pos = basePos + posOfK((int64_t)uk, E);
			return true;
		};
		const size_t end = start + count;
		const size_t boundary = start >= kSeekStride ? (start / kSeekStride) * kSeekStride : 0;
		if (boundary > 0 && !seek.empty()) {
			const size_t ci = boundary / kSeekStride - 1;
			if (ci >= seek.size() || seek[ci].note != boundary) return false;
			if (seek[ci].posBit > (uint64_t)bytes * 8u) return false;
			r.bit = seek[ci].posBit;
			uint64_t q = seek[ci].qPrev;
			uint64_t prevGap = seek[ci].prevGap;
			const int gapBits = ceilLog2(dictCount);
			for (size_t i = boundary; i < end; ++i) {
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
				if (!r.ok) return false;
				if (q > UINT64_MAX - g) return false;
				q += g;
				if (i >= start && !writeAt(i - start, q)) return false;
				prevGap = g;
			}
		}
		else {
			if (start == 0 && !writeAt(0, q0)) return false;
			if (n > 1) {
				const uint64_t dq = r.getU();
				if (!r.ok) return false;
				if (q0 > UINT64_MAX - dq) return false;
				uint64_t q = q0 + dq;
				uint64_t prevGap = dq;
				if (start <= 1 && 1 < end && !writeAt(1 - start, q)) return false;
				const int gapBits = ceilLog2(dictCount);
				for (size_t i = 2; i < end; ++i) {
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
					if (!r.ok) return false;
					if (q > UINT64_MAX - g) return false;
					q += g;
					if (i >= start && !writeAt(i - start, q)) return false;
					prevGap = g;
				}
			}
		}
		if (!r.ok) return false;
	}
	for (size_t j = 0; j < count; ++j) {
		if (!std::isfinite(out[j].pos)) return false;
		if (j && out[j].pos < out[j - 1].pos) return false;
	}
	return true;
}

static inline bool decodeDurRangeInto(const uint8_t* data, size_t bytes,
		uint64_t constBits, bool isConst, bool raw, const std::vector<SeekPoint>& seek,
		size_t start, size_t count, Note* out) {
	if (isConst) {
		const double d = doubleOf(constBits);
		if (!std::isfinite(d) || d < 0.0) return false;
		for (size_t j = 0; j < count; ++j) out[j].dur = d;
		return true;
	}
	if (!data || bytes == 0) return false;
	const size_t end = start + count;
	if (raw) {
		if (start > UINT64_MAX / 64u) return false;
		BitReader r(data, bytes);
		r.bit = (uint64_t)start * 64u;
		for (size_t j = 0; j < count; ++j) {
			const double d = doubleOf(r.get64());
			if (!std::isfinite(d) || d < 0.0) return false;
			out[j].dur = d;
		}
		return r.ok;
	}
	BitReader r(data, bytes);
	const uint32_t dictCount = r.get(8);
	if (dictCount > 63) return false;
	uint64_t dict[63];
	for (uint32_t i = 0; i < dictCount; ++i) dict[i] = r.get64();
	if (!r.ok) return false;
	const int idBits = ceilLog2(dictCount);
	uint64_t prev = bitsOf(0.0);
	size_t i = 0;
	const size_t boundary = start >= kSeekStride ? (start / kSeekStride) * kSeekStride : 0;
	if (boundary > 0 && !seek.empty()) {
		const size_t ci = boundary / kSeekStride - 1;
		if (ci >= seek.size() || seek[ci].note != boundary) return false;
		if (seek[ci].durBit > (uint64_t)bytes * 8u) return false;
		r.bit = seek[ci].durBit;
		prev = seek[ci].durPrev;
		i = boundary;
	}
	for (; i < end; ++i) {
		uint64_t b;
		if (r.get(1)) b = prev;
		else if (r.get(1)) b = bitsOf(0.0);
		else if (r.get(1)) {
			const uint32_t id = r.get(idBits);
			if (id >= dictCount) return false;
			b = dict[id];
		} else b = r.get64();
		if (!r.ok) return false;
		const double d = doubleOf(b);
		if (!std::isfinite(d) || d < 0.0) return false;
		if (i >= start) out[i - start].dur = d;
		prev = b;
	}
	return r.ok;
}

static inline bool decodePlaneRangeInto(const uint8_t* data, size_t bytes,
		int field, size_t start, size_t count, Note* out) {
	if (!data || bytes == 0) return false;
	BitReader r(data, bytes);
	const uint32_t mode = r.get(8);
	auto set = [&](size_t j, uint32_t v) -> bool {
		if (field == 0) {
			out[j].idx = v;
			return true;
		}
		if (field == 2) {
			if (v > 0xFFu) return false;
			out[j].kindLo = (out[j].kindLo & ~0xFFu) | v;
			return true;
		}
		if (v > 0xFFFFFFu) return false;
		out[j].kindLo = (out[j].kindLo & 0xFFu) | (v << 8);
		return true;
	};
	if (mode == 0) {
		const uint32_t palCount = r.get(8);
		if (palCount == 0 || palCount > 64) return false;
		uint32_t pal[64];
		for (uint32_t i = 0; i < palCount; ++i) pal[i] = r.get(32);
		if (!r.ok) return false;
		const uint32_t bits = ceilLog2(palCount);
		const uint64_t headerBit = r.bit;
		if (bits && start > (UINT64_MAX - headerBit) / bits) return false;
		r.bit = headerBit + (uint64_t)start * bits;
		if (r.bit > (uint64_t)bytes * 8u) return false;
		for (size_t j = 0; j < count; ++j) {
			const uint32_t id = r.get((int)bits);
			if (!r.ok || id >= palCount) return false;
			if (!set(j, pal[id])) return false;
		}
	}
	else if (mode == 1) {
		const uint32_t bits = r.get(8);
		const uint32_t maxBits = (uint32_t)fieldBytes(field) * 8u;
		if (bits == 0 || bits > maxBits) return false;
		const uint64_t headerBit = r.bit;
		if (start > (UINT64_MAX - headerBit) / bits) return false;
		r.bit = headerBit + (uint64_t)start * bits;
		if (r.bit > (uint64_t)bytes * 8u) return false;
		for (size_t j = 0; j < count; ++j) {
			if (!set(j, r.get((int)bits))) return false;
			if (!r.ok) return false;
		}
	}
	else if (mode == 2) {
		const uint32_t fb = r.get(8);
		if ((int)fb != fieldBytes(field)) return false;
		const uint64_t headerBit = r.bit;
		if (start > (UINT64_MAX - headerBit) / ((uint64_t)fb * 8u)) return false;
		r.bit = headerBit + (uint64_t)start * fb * 8u;
		if (r.bit > (uint64_t)bytes * 8u) return false;
		for (size_t j = 0; j < count; ++j) {
			uint32_t v = 0;
			for (uint32_t b = 0; b < fb; ++b) v |= (uint32_t)r.get(8) << (8 * b);
			if (!r.ok || !set(j, v)) return false;
		}
	}
	else return false;
	return r.ok;
}

static inline bool decodeFileShardRange(const uint8_t* payload, size_t bytes, const DirEntry& e,
		uint32_t firstNote, uint32_t count, std::vector<Note>& out) {
	out.clear();
	const size_t n = e.noteCount;
	if (!payload || n == 0 || n > kMaxShardNotes) return false;
	if (bytes != e.compressedBytes) return false;
	if (firstNote > n || count > n - firstNote) return false;
	if (e.flags & ~(uint8_t)(kFlagPosEscapes | kFlagPosRaw | kFlagDurRaw | kFlagShardRaw)) return false;
	if (e.constMask & ~(uint8_t)0x0F) return false;
	if (fnv1a32(payload, bytes) != e.payloadHash) return false;
	if (count == 0) return true;
	const size_t start = firstNote;
	if (e.flags & kFlagShardRaw) {
		if (bytes != n * sizeof(Note) || e.seekBytes != 0) return false;
		out.resize(count);
		std::memcpy(out.data(), payload + start * sizeof(Note), count * sizeof(Note));
		for (size_t i = 0; i < count; ++i) {
			if (!validNote(out[i])) return false;
			if (i && out[i].pos < out[i - 1].pos) return false;
		}
		return true;
	}
	if (e.scaleExp < 0 || e.scaleExp > 62) return false;
	const double basePos = doubleOf(e.firstPosBits);
	if (!std::isfinite(basePos)) return false;
	if (e.flags & kFlagPosEscapes) {
		std::vector<Note> all;
		if (!decodeFileShard(payload, bytes, e, all)) return false;
		out.assign(all.begin() + (ptrdiff_t)start, all.begin() + (ptrdiff_t)(start + count));
		return true;
	}
	const size_t seekBytes = e.seekBytes;
	if (seekBytes > bytes) return false;
	const size_t metaBytes = constMetaBytes(e.constMask);
	if (metaBytes > bytes - seekBytes) return false;
	const uint8_t* const body = payload + seekBytes;
	uint32_t cIdx = 0, cType = 0, cLane = 0;
	uint64_t cDur = 0;
	{
		size_t mo = 0;
		if (e.constMask & 1u) { std::memcpy(&cIdx, body + mo, 4); mo += 4; }
		if (e.constMask & 2u) {
			cType = (uint32_t)body[mo] | ((uint32_t)body[mo + 1] << 8) | ((uint32_t)body[mo + 2] << 16);
			mo += 3;
		}
		if (e.constMask & 4u) { cLane = body[mo]; mo += 1; }
		if (e.constMask & 8u) { std::memcpy(&cDur, body + mo, 8); mo += 8; }
	}
	const uint32_t sizes[5] = { e.posBytes, e.durBytes, e.idxBytes, e.laneBytes, e.typeBytes };
	const uint8_t constBits[5] = { 0, 8, 1, 4, 2 };
	uint64_t planeSum = 0;
	for (int i = 0; i < 5; ++i) {
		if (constBits[i] && (e.constMask & constBits[i])) {
			if (sizes[i] != 0) return false;
		}
		else if (sizes[i] == 0) return false;
		planeSum += sizes[i];
	}
	if (planeSum != bytes - seekBytes - metaBytes) return false;
	std::vector<SeekPoint> seek;
	if (seekBytes > 0) {
		if (!parseSeekTable(payload, seekBytes, n, seek)) return false;
	}
	const uint8_t* ps = body + metaBytes;
	const uint8_t* ds = ps + e.posBytes;
	const uint8_t* is = ds + e.durBytes;
	const uint8_t* ls = is + e.idxBytes;
	const uint8_t* ts = ls + e.laneBytes;
	out.resize(count);
	std::memset(out.data(), 0, count * sizeof(Note));
	if (!decodePosRangeInto(ps, e.posBytes, n, e.scaleExp, e.flags, basePos, seek, start, count, out.data()))
		return false;
	if (!decodeDurRangeInto(ds, e.durBytes, cDur, (e.constMask & 8u) != 0,
			(e.flags & kFlagDurRaw) != 0, seek, start, count, out.data())) return false;
	if (e.constMask & 1u) {
		for (size_t j = 0; j < count; ++j) out[j].idx = cIdx;
	}
	else if (!decodePlaneRangeInto(is, e.idxBytes, 0, start, count, out.data())) return false;
	if (e.constMask & 4u) {
		for (size_t j = 0; j < count; ++j) out[j].kindLo |= cLane & 0xFFu;
	}
	else if (!decodePlaneRangeInto(ls, e.laneBytes, 2, start, count, out.data())) return false;
	if (e.constMask & 2u) {
		for (size_t j = 0; j < count; ++j) out[j].kindLo |= (cType & 0xFFFFFFu) << 8;
	}
	else if (!decodePlaneRangeInto(ts, e.typeBytes, 1, start, count, out.data())) return false;
	for (size_t j = 0; j < count; ++j) {
		if (!validNote(out[j])) return false;
		if (j && out[j].pos < out[j - 1].pos) return false;
	}
	return true;
}

// ============================================================
// Adaptive shard planning
//
// The longest span (2 s) is tried first. If the shard would exceed
// kTargetShardNotes, the span halves until 0.0625 s; a shard that is
// still too dense is capped at kMaxShardNotes. This keeps sparse charts
// at 2 s shards and dense charts at shorter shards, with no segment
// layer above the shard.
// ============================================================
struct ShardSpan {
	size_t begin;
	size_t count;
	uint32_t units;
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

static inline std::vector<ShardSpan> planShards(const Note* notes, size_t n) {
	std::vector<ShardSpan> spans;
	size_t i = 0;
	while (i < n) {
		const double p0 = notes[i].pos;
		uint32_t units = kShardUnitsMin;
		size_t end = i + 1;
		for (uint32_t u = kShardUnitsMax; u >= kShardUnitsMin; u >>= 1) {
			const double limit = p0 + (double)u * kShardUnitSeconds;
			const size_t e = lowerBoundPos(notes, n, i, limit);
			if (e - i <= kTargetShardNotes) {
				units = u;
				end = e;
				break;
			}
			if (u == kShardUnitsMin) {
				units = u;
				end = std::min(e, i + (size_t)kMaxShardNotes);
			}
		}
		if (end <= i) end = i + 1;
		if (end - i > kMaxShardNotes) end = i + (size_t)kMaxShardNotes;
		spans.push_back(ShardSpan{ i, end - i, units });
		i = end;
	}
	return spans;
}

static inline uint32_t shardUnitsForSpan(double first, double last) {
	const double span = last > first ? last - first : 0.0;
	for (uint32_t u = kShardUnitsMin; u <= kShardUnitsMax; u <<= 1)
		if (span < (double)u * kShardUnitSeconds) return u;
	return kShardUnitsMax;
}

// ============================================================
// Whole-file encode: sorted notes -> complete FVC6 file image.
// Every shard is independent, so shard blobs encode in parallel.
// ============================================================
static inline bool encodeFile(const Note* notes, size_t n, std::vector<uint8_t>& out, int threads = 1) {
	out.clear();
	if (!validSortedNotes(notes, n)) return false;
	const std::vector<ShardSpan> spans = planShards(notes, n);
	if (spans.size() > 0xFFFFFFFFull) return false;
	std::vector<std::vector<uint8_t>> blobs(spans.size());
	std::vector<FileShardMeta> metas(spans.size());
	std::atomic<size_t> next{ 0 };
	std::atomic<bool> failed{ false };
	auto work = [&]() {
		for (;;) {
			const size_t s = next.fetch_add(1);
			if (s >= spans.size()) break;
			if (!encodeFileShard(notes + spans[s].begin, spans[s].count, spans[s].units,
				blobs[s], metas[s])) {
				failed.store(true);
				break;
			}
		}
	};
	const int T = threads > 1 ? threads : 1;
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

	if (spans.size() > SIZE_MAX / 24) return false;
	std::vector<uint8_t> dir;
	dir.reserve(spans.size() * 24);
	uint64_t bodyHash = 0xcbf29ce484222325ull;
	uint64_t payloadBytes = 0;
	for (size_t s = 0; s < spans.size(); ++s) {
		if (blobs[s].empty() || blobs[s].size() > 0xFFFFFFFFull) return false;
		const ShardSpan& sp = spans[s];
		const FileShardMeta& m = metas[s];
		appendLE64(dir, bitsOf(notes[sp.begin].pos));
		putVar(dir, blobs[s].size());
		putVar(dir, sp.count);
		dir.push_back((uint8_t)sp.units);
		dir.push_back((uint8_t)m.scaleExp);
		dir.push_back(m.constMask);
		dir.push_back(m.flags);
		putVar(dir, m.posBytes);
		putVar(dir, m.durBytes);
		putVar(dir, m.idxBytes);
		putVar(dir, m.laneBytes);
		putVar(dir, m.typeBytes);
		putVar(dir, m.seekBytes);
		appendLE32(dir, m.payloadHash);
		if (payloadBytes > UINT64_MAX - blobs[s].size()) return false;
		payloadBytes += blobs[s].size();
		bodyHash = fnv1a(blobs[s].data(), blobs[s].size(), bodyHash);
	}

	// File-level seek table: one uint32 shard index per 1 s bucket. Bucket 0
	// starts at shard 0 so negative positions still route correctly.
	std::vector<uint8_t> fileSeek;
	if (!spans.empty()) {
		const double lastPos = notes[n - 1].pos;
		uint64_t bucketCount = lastPos > 0.0
			? (uint64_t)std::floor(lastPos / kSeekIntervalSeconds) + 1 : 1;
		if (bucketCount <= (1ull << 20)) {
			const size_t count = (size_t)bucketCount;
			fileSeek.reserve(count * 4);
			size_t s = 0;
			for (size_t b = 0; b < count; ++b) {
				if (b > 0) {
					const double bucketStart = (double)b * kSeekIntervalSeconds;
					while (s + 1 < spans.size() && notes[spans[s + 1].begin].pos <= bucketStart) ++s;
				}
				appendLE32(fileSeek, (uint32_t)s);
			}
		}
	}
	const uint64_t dataOffset = sizeof(FileHeader) + dir.size() + fileSeek.size();
	if (payloadBytes > (uint64_t)SIZE_MAX - dataOffset) return false;
	const uint64_t total = dataOffset + payloadBytes;
	FileHeader fh{};
	std::memcpy(fh.magic, "FVC6", 4);
	fh.ver = kFileVersion;
	fh.headerBytes = sizeof(FileHeader);
	fh.shardCount = (uint32_t)spans.size();
	fh.flags = 0;
	fh.noteCount = n;
	fh.dirOffset = sizeof(FileHeader);
	fh.dataOffset = dataOffset;
	fh.fileBytes = total;
	fh.bodyHash = bodyHash;
	fh.reserved = 0;

	out.resize((size_t)total);
	std::memcpy(out.data(), &fh, sizeof(fh));
	if (!dir.empty()) std::memcpy(out.data() + fh.dirOffset, dir.data(), dir.size());
	if (!fileSeek.empty())
		std::memcpy(out.data() + fh.dirOffset + dir.size(), fileSeek.data(), fileSeek.size());
	size_t at = (size_t)fh.dataOffset;
	for (size_t s = 0; s < spans.size(); ++s) {
		std::memcpy(out.data() + at, blobs[s].data(), blobs[s].size());
		at += blobs[s].size();
	}
	return true;
}

static inline bool decodeFile(const uint8_t* data, size_t size, std::vector<Note>& out) {
	out.clear();
	ParsedFile pf;
	if (!parseFile(data, size, pf)) return false;
	if (pf.hdr.noteCount > (uint64_t)SIZE_MAX / sizeof(Note)) return false;
	out.reserve((size_t)pf.hdr.noteCount);
	for (uint32_t i = 0; i < pf.hdr.shardCount; ++i) {
		const DirEntry& e = pf.dir[i];
		std::vector<Note> tmp;
		if (!decodeFileShard(data + pf.offsets[i], e.compressedBytes, e, tmp)) return false;
		out.insert(out.end(), tmp.begin(), tmp.end());
	}
	return out.size() == pf.hdr.noteCount;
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
		if (!encodeFile(notes_.data(), notes_.size(), bytes, 1)) return false;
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
