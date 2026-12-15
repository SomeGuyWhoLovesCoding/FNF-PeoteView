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
// verbatim encoding independently. A whole-shard raw fallback keeps the
// format from ever being larger than 24 bytes per note.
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
static constexpr uint32_t kMaxShardNotes = 65535;      // standalone uint16 count
static constexpr uint32_t kMaxFileShardNotes = 1u << 24; // 1 s file shard limit
static constexpr uint32_t kShardUnits = 16;            // literally 1 s per shard
static constexpr uint32_t kShardUnitsMin = kShardUnits;
static constexpr uint32_t kShardUnitsMax = kShardUnits;
static constexpr double   kShardUnitSeconds = 0.0625;  // one 1/16 s unit
static constexpr double   kShardSeconds = 1.0;         // constant shard width
static constexpr double   kSeekIntervalSeconds = 1.0;  // seek bucket width
static constexpr uint16_t kFileVersion = 5;            // v5: literal offsets, 1 s shards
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

static inline uint64_t fnv1a(const uint8_t* p, size_t n, uint64_t h = 0xcbf29ce484222325ull) {
	for (size_t i = 0; i < n; ++i) { h ^= p[i]; h *= 0x100000001b3ull; }
	return h;
}
static inline uint32_t fnv1a32(const uint8_t* p, size_t n) {
	const uint64_t h = fnv1a(p, n);
	return (uint32_t)(h ^ (h >> 32));
}

// CRC-16/CCITT-FALSE: detects every single-byte corruption burst (<=16 bits).
static inline uint16_t crc16Update(uint16_t crc, const uint8_t* p, size_t n) {
	for (size_t i = 0; i < n; ++i) {
		crc ^= (uint16_t)p[i] << 8;
		for (int b = 0; b < 8; ++b)
			crc = (crc & 0x8000u) ? (uint16_t)((crc << 1) ^ 0x1021u) : (uint16_t)(crc << 1);
	}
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
	uint16_t ver;             // 5: literal seek offsets + constant 1 s shards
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
// by the core and by tests. firstPosBits is the 1-second bucket base (the
// position decoder's base) — not necessarily the first note's position.
struct DirEntry {
	uint64_t firstPosBits;    // f64 bits of the 1 s bucket base
	uint64_t dataOffset;      // absolute file offset of the shard record
	uint32_t compressedBytes; // total record bytes (header + body)
	uint32_t noteCount;
	int16_t  scaleExp;
	uint8_t  shardUnits;      // always kShardUnits (16 units = 1 s)
	uint8_t  constMask;       // bit0 idx, bit1 type, bit2 lane, bit3 dur
	uint8_t  flags;           // kFlag*
	uint32_t posBytes;
	uint32_t durBytes;
	uint32_t idxBytes;
	uint32_t laneBytes;
	uint32_t typeBytes;
	uint32_t payloadHash;
	// RAM-only view of the file-level duration dictionary (positive double bits).
	const uint64_t* globalDurBits = nullptr;
	uint32_t globalDurCount = 0;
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
	std::vector<uint64_t> offsets;    // absolute shard record offsets, same order as dir
	std::vector<uint32_t> seekOffsets; // literal absolute file offset per 1 s bucket (0 = empty)
	std::vector<uint64_t> globalDurBits; // file-level positive-duration dictionary
	int64_t seekBaseSecond = 0;       // bucket of seekOffsets[0]
	bool ok = false;
	uint64_t shardOffset(uint32_t i) const { return offsets[i]; }

	// Literal file byte offset of the shard record for pos's 1-second bucket.
	uint32_t seekOffsetForPosition(double pos) const {
		if (seekOffsets.empty()) return 0;
		int64_t sec = 0;
		if (!secondOfPos(pos, sec)) return 0;
		if (sec < seekBaseSecond) return 0;
		const uint64_t b = (uint64_t)(sec - seekBaseSecond);
		if (b >= seekOffsets.size()) return 0;
		return seekOffsets[(size_t)b];
	}

	// Shard index for routing. A non-empty 1 s bucket is resolved through
	// the literal seek offset (then matched against the parsed offsets);
	// empty gaps and out-of-range positions fall back to binary search.
	uint32_t shardForPosition(double pos) const {
		if (hdr.shardCount == 0) return 0;
		const uint32_t literal = seekOffsetForPosition(pos);
		if (literal != 0) {
			auto it = std::lower_bound(offsets.begin(), offsets.end(), (uint64_t)literal);
			if (it != offsets.end() && *it == literal)
				return (uint32_t)(it - offsets.begin());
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

static inline uint32_t readLE32(const uint8_t* p) {
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline uint16_t readLE16(const uint8_t* p) {
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

struct FileShardMeta {
	uint32_t posBytes = 0, durBytes = 0, idxBytes = 0, laneBytes = 0, typeBytes = 0;
	uint32_t recordBytes = 0;
	uint32_t payloadHash = 0;
	int16_t scaleExp = 0;
	uint8_t flags = 0;
	uint8_t constMask = 0;
};

struct ParsedFileShardRecord {
	FileShardMeta meta;
	uint32_t noteCount = 0;
	const uint8_t* body = nullptr;
	uint32_t bodyBytes = 0;
};

// Self-contained shard record layout (file v5):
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
	if (!getVar(p, end, count) || count > 0xFFFFFFFFull) return false;
	if (count > (uint64_t)(end - p) / sizeof(uint64_t)) return false;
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

static inline bool parseFileShardRecord(const uint8_t* rec, size_t avail, ParsedFileShardRecord& out) {
	out = ParsedFileShardRecord();
	if (!rec || avail < 2) return false;
	const uint8_t* p = rec;
	const uint8_t* const end = rec + avail;
	const uint8_t kind = *p++;
	const uint8_t scale = *p++;
	out.meta.constMask = (uint8_t)(kind & 0x0Fu);
	out.meta.flags = (uint8_t)((kind >> 4) & 0x0Fu);
	if (out.meta.flags & ~(uint8_t)(kFlagPosEscapes | kFlagPosRaw | kFlagDurRaw | kFlagShardRaw)) return false;
	uint64_t nc = 0;
	if (!getVar(p, end, nc) || nc == 0 || nc > kMaxFileShardNotes) return false;
	out.noteCount = (uint32_t)nc;
	uint64_t sizes[5] = { 0, 0, 0, 0, 0 };
	const bool raw = (out.meta.flags & kFlagShardRaw) != 0;
	if (raw) {
		if (out.meta.constMask != 0 || out.meta.flags != kFlagShardRaw || scale != 0) return false;
	}
	else {
		if (scale > 62) return false;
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
		bodyBytes = (uint64_t)out.noteCount * sizeof(Note);
	}
	else {
		uint64_t planeSum = 0;
		for (int k = 0; k < 5; ++k) planeSum += sizes[k];
		if (planeSum > UINT32_MAX) return false;
		bodyBytes = constMetaBytes(out.meta.constMask) + planeSum;
	}
	if (bodyBytes > 0xFFFFFFFFull || headerLen > 0xFFFFFFFFull) return false;
	if (headerLen > UINT64_MAX - bodyBytes) return false;
	if (headerLen + bodyBytes > avail) return false;
	out.meta.recordBytes = (uint32_t)(headerLen + bodyBytes);
	out.meta.posBytes = (uint32_t)sizes[0];
	out.meta.durBytes = (uint32_t)sizes[1];
	out.meta.idxBytes = (uint32_t)sizes[2];
	out.meta.laneBytes = (uint32_t)sizes[3];
	out.meta.typeBytes = (uint32_t)sizes[4];
	out.body = rec + (size_t)headerLen;
	out.bodyBytes = (uint32_t)bodyBytes;
	uint16_t crc = crc16Update(0xFFFFu, rec, prefixLen);
	crc = crc16Update(crc, out.body, out.bodyBytes);
	if (crc != (uint16_t)out.meta.payloadHash) return false;
	return true;
}

static inline bool parseFile(const uint8_t* data, size_t size, ParsedFile& out) {
	out = ParsedFile();
	if (!data || size < sizeof(FileHeader)) return false;
	FileHeader h;
	std::memcpy(&h, data, sizeof(h));
	if (std::memcmp(h.magic, "FVC6", 4) != 0) return false;
	if (h.ver != kFileVersion || h.headerBytes != sizeof(FileHeader)) return false;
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
	if (h.noteCount > (uint64_t)h.shardCount * kMaxFileShardNotes) return false;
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
		const uint32_t off = out.seekOffsets[b];
		if (off == 0) continue;
		if ((uint64_t)off != cursor || off < h.dataOffset || off >= size) return false;
		const uint8_t* rec = data + off;
		ParsedFileShardRecord parsed;
		if (!parseFileShardRecord(rec, size - (size_t)off, parsed)) return false;
		DirEntry e{};
		const int64_t sec = baseSecond + (int64_t)b;
		e.firstPosBits = bitsOf((double)sec);
		e.dataOffset = off;
		e.compressedBytes = parsed.meta.recordBytes;
		e.noteCount = parsed.noteCount;
		e.scaleExp = parsed.meta.scaleExp;
		e.shardUnits = (uint8_t)kShardUnits;
		e.constMask = parsed.meta.constMask;
		e.flags = parsed.meta.flags;
		e.posBytes = parsed.meta.posBytes;
		e.durBytes = parsed.meta.durBytes;
		e.idxBytes = parsed.meta.idxBytes;
		e.laneBytes = parsed.meta.laneBytes;
		e.typeBytes = parsed.meta.typeBytes;
		e.payloadHash = parsed.meta.payloadHash;
		if (!out.globalDurBits.empty()) {
			e.globalDurBits = out.globalDurBits.data();
			e.globalDurCount = (uint32_t)out.globalDurBits.size();
		}
		out.dirOwned.push_back(e);
		out.offsets.push_back(off);
		cursor += parsed.meta.recordBytes;
		if (cursor > size) return false;
		sum += parsed.noteCount;
		++count;
	}
	if (count != h.shardCount || sum != h.noteCount || cursor != h.fileBytes) return false;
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

static bool encodePos(const Note* notes, size_t n, double basePos, int& E, PosPlan& plan,
					  std::vector<uint8_t>& out, bool& anyEscape) {
	chooseScale(notes, n, basePos, E, anyEscape, plan);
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
			out[i].pos = basePos + posOfK((int64_t)uk, E);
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

static inline bool decodePlaneInto(const uint8_t* data, size_t bytes, size_t n, char* base,
							size_t offset, size_t stride, int shift, uint32_t mask,
							int expectedFb);
static void encodePlane(const uint32_t* v, size_t n, int field, std::vector<uint8_t>& out);

// Compact dyadic duration plane: marker 0x80|E, varint G, then a 32-bit
// plane of q = dur / (G * 2^-E). Eligible only when every duration maps
// back exactly to a 32-bit integer grid; otherwise the dictionary path
// below is used. Common musical durations (0.125, 0.25, 0.375, 0.5...) fit.
static bool tryEncodeDurDyadic(const Note* notes, size_t n, std::vector<uint8_t>& out) {
	int bestE = -1;
	for (int E = 0; E <= 62; ++E) {
		const double scale = std::ldexp(1.0, E);
		bool ok = true;
		for (size_t i = 0; i < n; ++i) {
			const double d = notes[i].dur;
			if (d == 0.0) continue;
			const double scaled = d * scale;
			if (!(scaled > 0.0) || scaled > 4294967295.0 || !std::isfinite(scaled)) { ok = false; break; }
			const int64_t k = std::llround(scaled);
			if (k <= 0 || k > (int64_t)UINT32_MAX || posOfK(k, E) != d) { ok = false; break; }
		}
		if (ok) { bestE = E; break; }
	}
	if (bestE < 0) return false;
	std::vector<uint32_t> k(n, 0);
	uint32_t G = 0;
	for (size_t i = 0; i < n; ++i) {
		if (notes[i].dur == 0.0) continue;
		const uint32_t v = (uint32_t)std::llround(notes[i].dur * std::ldexp(1.0, bestE));
		k[i] = v;
		uint32_t g = G, x = v;
		while (x) { const uint32_t t = g % x; g = x; x = t; }
		G = g;
	}
	if (G == 0) return false;
	std::vector<uint32_t> q(n);
	for (size_t i = 0; i < n; ++i) q[i] = k[i] / G;
	std::vector<uint8_t> plane;
	encodePlane(q.data(), n, 0, plane);
	out.clear();
	out.push_back((uint8_t)(0x80u | (uint32_t)bestE));
	putVar(out, G);
	out.insert(out.end(), plane.begin(), plane.end());
	return true;
}

static void encodeDur(const Note* notes, size_t n, std::vector<uint8_t>& out, bool& raw, uint64_t& constBits,
		const uint64_t* globalDur, size_t globalDurCount) {
	constBits = n ? bitsOf(notes[0].dur) : 0;
	bool allSame = true;
	for (size_t i = 1; i < n; ++i)
		if (bitsOf(notes[i].dur) != constBits) { allSame = false; break; }
	if (allSame && n) { out.clear(); raw = false; return; }

	std::vector<uint8_t> dyadic;
	const bool haveDyadic = tryEncodeDurDyadic(notes, n, dyadic);
	std::vector<uint8_t> globalStream;
	bool haveGlobal = false;
	if (globalDur && globalDurCount > 0 && globalDurCount <= 0xFFFFFFFFull) {
		const uint32_t gcount = (uint32_t)globalDurCount;
		const int gidBits = ceilLog2(gcount);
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
					gw.put((uint32_t)(it - globalDur), gidBits);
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
	buildDurDict(notes, n, dict);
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

	std::vector<uint8_t> best;
	if (haveDyadic) best = std::move(dyadic);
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

static bool decodeDurInto(const uint8_t* data, size_t bytes, size_t n, uint64_t constBits,
						  bool isConst, bool raw, const uint64_t* globalDur, size_t globalDurCount,
						  Note* out) {
	if (isConst) {
		const double d = doubleOf(constBits);
		if (!std::isfinite(d) || d < 0.0) return false;
		for (size_t i = 0; i < n; ++i) out[i].dur = d;
		return true;
	}
	if (!raw && data && bytes > 0 && data[0] == 0x40u) {
		if (!globalDur || globalDurCount == 0 || globalDurCount > 0xFFFFFFFFull) return false;
		BitReader r(data, bytes);
		if (r.get(8) != 0x40u) return false;
		const uint32_t gcount = (uint32_t)globalDurCount;
		const int idBits = ceilLog2(gcount);
		uint64_t prev = bitsOf(0.0);
		for (size_t i = 0; i < n; ++i) {
			uint64_t b;
			if (r.get(1)) b = prev;
			else if (r.get(1)) b = bitsOf(0.0);
			else if (r.get(1)) {
				const uint32_t id = r.get(idBits);
				if (!r.ok || id >= gcount) return false;
				b = globalDur[id];
			} else b = r.get64();
			const double d = doubleOf(b);
			if (!std::isfinite(d) || d < 0.0) return false;
			out[i].dur = d;
			prev = b;
		}
		return r.ok && r.done();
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
		std::vector<Note> tmp(n);
		std::memset(tmp.data(), 0, n * sizeof(Note));
		if (!decodePlaneInto(p, planeBytes, n, (char*)tmp.data(), offsetof(Note, idx),
							 sizeof(Note), 0, 0xFFFFFFFFu, 4)) return false;
		for (size_t i = 0; i < n; ++i) {
			const uint64_t q = tmp[i].idx;
			if (q > (uint64_t)INT64_MAX / G) return false;
			const uint64_t k = q * G;
			const double d = posOfK((int64_t)k, E);
			if (!std::isfinite(d) || d < 0.0) return false;
			out[i].dur = d;
		}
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

	// One-byte plane header:
	//   0x80..0xBF: palette, count = (b & 0x3F) + 1, then 32-bit entries + ids
	//   0x40..0x5F: fixed width, bits = (b & 0x3F) + 1, then values
	//   0x20      : verbatim, expected field width bytes (implied by field)
	auto bitSize = [&](int bits) { return (size_t)((n * (uint64_t)bits + 7) / 8); };
	const size_t paletteBytes = 1 + distinct.size() * 4 + bitSize(ceilLog2((uint32_t)distinct.size()));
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
	if (mode == 0) {
		w.put((uint32_t)(0x80u | (distinct.size() - 1)), 8);
		for (uint32_t d : distinct) w.put(d, 32);
		const int bits = ceilLog2((uint32_t)distinct.size());
		for (size_t i = 0; i < n; ++i) {
			const uint32_t id = (uint32_t)(std::lower_bound(distinct.begin(), distinct.end(), v[i]) - distinct.begin());
			w.put(id, bits);
		}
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

static inline bool encodeShard(const Note* notes, size_t n, uint32_t shardUnits,
							   std::vector<uint8_t>& out) {
	out.clear();
	if (n > kMaxShardNotes) return false;
	if (!validSortedNotes(notes, n)) return false;
	(void)shardUnits;
	shardUnits = kShardUnits;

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
	if (!durConst) encodeDur(notes, n, durStream, durRaw, constDur, nullptr, 0);

	PosPlan plan;
	int E = 0;
	bool posEscapes = false;
	std::vector<uint8_t> posStream;
	const bool posPacked = encodePos(notes, n, notes[0].pos, E, plan, posStream, posEscapes);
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
	if (h.shardUnits == 0 || h.shardUnits > 32) return false;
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
// Self-contained file shard records (v5). The record carries its own
// metadata; the seek table carries the literal file position and the
// 1-second bucket base is implicit in the seek-table index. Unit images
// still use encodeShard() above (standalone F6S2 with its own header).
// ============================================================

static inline bool encodeFileShard(const Note* notes, size_t n, double basePos,
								   const uint64_t* globalDur, size_t globalDurCount,
								   std::vector<uint8_t>& out, FileShardMeta& meta) {
	out.clear();
	meta = FileShardMeta();
	if (n == 0 || n > kMaxFileShardNotes) return false;
	if (!validSortedNotes(notes, n)) return false;
	if (!std::isfinite(basePos)) return false;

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
	if (!durConst) encodeDur(notes, n, durStream, durRaw, constDur, globalDur, globalDurCount);

	PosPlan plan;
	int E = 0;
	bool posEscapes = false;
	std::vector<uint8_t> posStream;
	const bool posPacked = encodePos(notes, n, basePos, E, plan, posStream, posEscapes);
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

	std::vector<uint8_t> body;
	body.reserve(metaBytes.size() + posStream.size() + durStream.size()
		+ idxStream.size() + laneStream.size() + typeStream.size());
	body.insert(body.end(), metaBytes.begin(), metaBytes.end());
	body.insert(body.end(), posStream.begin(), posStream.end());
	body.insert(body.end(), durStream.begin(), durStream.end());
	body.insert(body.end(), idxStream.begin(), idxStream.end());
	body.insert(body.end(), laneStream.begin(), laneStream.end());
	body.insert(body.end(), typeStream.begin(), typeStream.end());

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
		meta.posBytes = (uint32_t)posStream.size();
		meta.durBytes = (uint32_t)durStream.size();
		meta.idxBytes = (uint32_t)idxStream.size();
		meta.laneBytes = (uint32_t)laneStream.size();
		meta.typeBytes = (uint32_t)typeStream.size();
	}
	out.reserve(18 + body.size());
	out.push_back((uint8_t)((meta.constMask & 0x0Fu) | ((meta.flags & 0x0Fu) << 4)));
	out.push_back((uint8_t)(meta.scaleExp & 0xFF));
	putVar(out, n);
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
	out.insert(out.end(), body.begin(), body.end());
	meta.recordBytes = (uint32_t)out.size();
	return true;
}

static inline bool decodeFileShardBody(const ParsedFileShardRecord& r, double basePos,
								   const uint64_t* globalDur, size_t globalDurCount,
								   std::vector<Note>& out) {
	out.clear();
	const size_t n = r.noteCount;
	if (n == 0 || n > kMaxFileShardNotes) return false;
	const FileShardMeta& m = r.meta;
	if (m.flags & ~(uint8_t)(kFlagPosEscapes | kFlagPosRaw | kFlagDurRaw | kFlagShardRaw)) return false;
	if (m.constMask & ~(uint8_t)0x0F) return false;
	if (m.flags & kFlagShardRaw) {
		if (m.constMask != 0 || r.bodyBytes != n * sizeof(Note)) return false;
		out.resize(n);
		std::memcpy(out.data(), r.body, r.bodyBytes);
		for (size_t i = 0; i < n; ++i)
			if (!validNote(out[i])) return false;
		for (size_t i = 1; i < n; ++i)
			if (out[i].pos < out[i - 1].pos) return false;
		return true;
	}
	if (!std::isfinite(basePos) || m.scaleExp < 0 || m.scaleExp > 62) return false;
	const uint8_t* const body = r.body;
	const size_t bytes = r.bodyBytes;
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
	const uint32_t sizes[5] = { m.posBytes, m.durBytes, m.idxBytes, m.laneBytes, m.typeBytes };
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
	out.resize(n);
	std::memset(out.data(), 0, n * sizeof(Note));
	if (!decodePosInto(ps, m.posBytes, n, m.scaleExp, m.flags, basePos, out.data())) return false;
	if (!decodeDurInto(ds, m.durBytes, n, cDur, (m.constMask & 8u) != 0,
					   (m.flags & kFlagDurRaw) != 0, globalDur, globalDurCount, out.data())) return false;
	if (m.constMask & 1u) {
		for (size_t i = 0; i < n; ++i) out[i].idx = cIdx;
	} else if (!decodePlaneInto(is, m.idxBytes, n, (char*)out.data(), offsetof(Note, idx),
							   sizeof(Note), 0, 0xFFFFFFFFu, 4)) return false;
	if (m.constMask & 4u) {
		for (size_t i = 0; i < n; ++i) out[i].kindLo |= cLane & 0xFFu;
	} else if (!decodePlaneInto(ls, m.laneBytes, n, (char*)out.data(), offsetof(Note, kindLo),
							   sizeof(Note), 0, 0xFFu, 1)) return false;
	if (m.constMask & 2u) {
		for (size_t i = 0; i < n; ++i) out[i].kindLo |= (cType & 0xFFFFFFu) << 8;
	} else if (!decodePlaneInto(ts, m.typeBytes, n, (char*)out.data(), offsetof(Note, kindLo),
							   sizeof(Note), 8, 0xFFFFFF00u, 3)) return false;
	for (size_t i = 0; i < n; ++i)
		if (!validNote(out[i])) return false;
	for (size_t i = 1; i < n; ++i)
		if (out[i].pos < out[i - 1].pos) return false;
	return true;
}

static inline bool decodeFileShard(const uint8_t* payload, size_t bytes, const DirEntry& e,
								   std::vector<Note>& out) {
	out.clear();
	if (!payload || bytes != e.compressedBytes) return false;
	ParsedFileShardRecord rec;
	if (!parseFileShardRecord(payload, bytes, rec)) return false;
	if (rec.meta.recordBytes != bytes) return false;
	if (rec.noteCount != e.noteCount || rec.meta.flags != e.flags
		|| rec.meta.constMask != e.constMask || rec.meta.scaleExp != e.scaleExp
		|| rec.meta.posBytes != e.posBytes || rec.meta.durBytes != e.durBytes
		|| rec.meta.idxBytes != e.idxBytes || rec.meta.laneBytes != e.laneBytes
		|| rec.meta.typeBytes != e.typeBytes || rec.meta.payloadHash != e.payloadHash) return false;
	return decodeFileShardBody(rec, doubleOf(e.firstPosBits), e.globalDurBits, e.globalDurCount, out);
}

// Decode a shard record directly at its literal absolute file offset. The
// caller supplies the 1-second bucket base (the record does not repeat it).
// The small global duration block is read from the header's dataOffset.
static inline bool decodeFileShardAt(const uint8_t* data, size_t size, uint32_t offset,
								 double basePos, std::vector<Note>& out, DirEntry* info = nullptr) {
	out.clear();
	if (!data || offset >= size || size < sizeof(FileHeader)) return false;
	FileHeader fh;
	std::memcpy(&fh, data, sizeof(fh));
	if (std::memcmp(fh.magic, "FVC6", 4) != 0 || fh.ver != kFileVersion
		|| fh.headerBytes != sizeof(FileHeader) || fh.flags != 0
		|| fh.dirOffset != sizeof(FileHeader) || fh.dataOffset < sizeof(FileHeader)
		|| fh.dataOffset > fh.fileBytes || fh.fileBytes != size) return false;
	std::vector<uint64_t> gdur;
	uint64_t gbytes = 0;
	if (!parseGlobalDurBlock(data, size, fh, gdur, gbytes)) return false;
	ParsedFileShardRecord rec;
	if (!parseFileShardRecord(data + offset, size - (size_t)offset, rec)) return false;
	if (!decodeFileShardBody(rec, basePos, gdur.empty() ? nullptr : gdur.data(), gdur.size(), out)) return false;
	if (info) {
		DirEntry e{};
		e.firstPosBits = bitsOf(basePos);
		e.dataOffset = offset;
		e.compressedBytes = rec.meta.recordBytes;
		e.noteCount = rec.noteCount;
		e.scaleExp = rec.meta.scaleExp;
		e.shardUnits = (uint8_t)kShardUnits;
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
static inline bool findSeekOffsetForTime(const uint8_t* data, size_t size, double pos, uint32_t& outOffset) {
	outOffset = 0;
	if (!data || size < sizeof(FileHeader)) return false;
	FileHeader h;
	std::memcpy(&h, data, sizeof(h));
	if (std::memcmp(h.magic, "FVC6", 4) != 0 || h.ver != kFileVersion
		|| h.headerBytes != sizeof(FileHeader) || h.flags != 0
		|| h.dirOffset != sizeof(FileHeader)) return false;
	if (h.dataOffset < sizeof(FileHeader) || h.dataOffset > h.fileBytes
		|| h.fileBytes != size || h.fileBytes > 0xFFFFFFFFull) return false;
	if (((h.dataOffset - sizeof(FileHeader)) % 4u) != 0) return false;
	const uint64_t seekCount = (h.dataOffset - sizeof(FileHeader)) / 4u;
	if (seekCount == 0) return false;
	int64_t baseSecond = 0;
	std::memcpy(&baseSecond, &h.reserved, 8);
	int64_t sec = 0;
	if (!secondOfPos(pos, sec) || sec < baseSecond) return false;
	const uint64_t b = (uint64_t)(sec - baseSecond);
	if (b >= seekCount) return false;
	const uint32_t off = readLE32(data + sizeof(FileHeader) + (size_t)b * 4u);
	if (off != 0 && (off < h.dataOffset || off >= size)) return false;
	outOffset = off;
	return true;
}

static inline bool decodeFileShardAtTime(const uint8_t* data, size_t size, double pos,
									std::vector<Note>& out) {
	out.clear();
	uint32_t off = 0;
	if (!findSeekOffsetForTime(data, size, pos, off)) return false;
	if (off == 0) return true;
	int64_t sec = 0;
	if (!secondOfPos(pos, sec)) return false;
	if (!decodeFileShardAt(data, size, off, (double)sec, out)) return false;
	for (const Note& n : out)
		if (std::floor(n.pos) != (double)sec) return false;
	return true;
}

// ============================================================
// Range decode compatibility (no per-shard checkpoint tables on disk)
// ============================================================
static inline bool decodeFileShardRange(const uint8_t* payload, size_t bytes, const DirEntry& e,
		uint32_t firstNote, uint32_t count, std::vector<Note>& out) {
	out.clear();
	std::vector<Note> all;
	if (!decodeFileShard(payload, bytes, e, all)) return false;
	const size_t n = all.size();
	if (firstNote > n || count > n - firstNote) return false;
	if (count == 0) return true;
	out.assign(all.begin() + (ptrdiff_t)firstNote, all.begin() + (ptrdiff_t)(firstNote + count));
	return true;
}

// ============================================================
// Literal constant 1-second shard planning
//
// Shard b is exactly the bucket floor(pos) == b. A bucket is one shard;
// kMaxFileShardNotes is only a defensive ceiling far above real charts.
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
		const double base = std::floor(notes[i].pos);
		const double limit = base + kShardSeconds;
		size_t end = lowerBoundPos(notes, n, i, limit);
		if (end <= i) end = i + 1;
		if (end - i > kMaxFileShardNotes) end = i + (size_t)kMaxFileShardNotes;
		spans.push_back(ShardSpan{ i, end - i, kShardUnits });
		i = end;
	}
	return spans;
}

static inline uint32_t shardUnitsForSpan(double first, double last) {
	(void)first;
	(void)last;
	return kShardUnits;
}

// ============================================================
// Whole-file encode: sorted notes -> complete FVC6 file image.
// Shard records encode in parallel; the literal seek table is patched with
// each record's final absolute file offset once sizes are known.
// ============================================================
static inline bool encodeFile(const Note* notes, size_t n, std::vector<uint8_t>& out, int threads = 1) {
	out.clear();
	if (!validSortedNotes(notes, n)) return false;
	int64_t baseSecond = 0, lastSecond = 0;
	uint64_t seekCount = 0;
	if (n > 0) {
		if (!secondOfPos(notes[0].pos, baseSecond) || !secondOfPos(notes[n - 1].pos, lastSecond)) return false;
		if (lastSecond < baseSecond) return false;
		seekCount = (uint64_t)(lastSecond - baseSecond) + 1;
	}
	if (seekCount > (0xFFFFFFFFull - sizeof(FileHeader)) / 4ull) return false;
	const uint64_t seekTableBytes = seekCount * 4ull;
	const uint64_t dataOffset = sizeof(FileHeader) + seekTableBytes;
	if (dataOffset > 0xFFFFFFFFull) return false;

	const std::vector<ShardSpan> spans = planShards(notes, n);
	if (spans.size() > 0xFFFFFFFFull) return false;
	std::vector<uint64_t> globalDur;
	if (n > 0) {
		globalDur.reserve(std::min<size_t>(n, 1024));
		for (size_t i = 0; i < n; ++i)
			if (notes[i].dur > 0.0) globalDur.push_back(bitsOf(notes[i].dur));
		std::sort(globalDur.begin(), globalDur.end());
		globalDur.erase(std::unique(globalDur.begin(), globalDur.end()), globalDur.end());
	}
	if (globalDur.size() > 0xFFFFFFFFull) return false;
	std::vector<uint8_t> globalBlock;
	if (n > 0) {
		globalBlock.insert(globalBlock.end(), { 'F', 'G', 'D', '1' });
		putVar(globalBlock, globalDur.size());
		for (uint64_t b : globalDur) appendLE64(globalBlock, b);
		appendLE16(globalBlock, crc16ccitt(globalBlock.data(), globalBlock.size()));
	}
	if (dataOffset > 0xFFFFFFFFull - globalBlock.size()) return false;
	std::vector<std::vector<uint8_t>> blobs(spans.size());
	std::vector<FileShardMeta> metas(spans.size());
	std::atomic<size_t> next{ 0 };
	std::atomic<bool> failed{ false };
	auto work = [&]() {
		for (;;) {
			const size_t s = next.fetch_add(1);
			if (s >= spans.size()) break;
			const double basePos = std::floor(notes[spans[s].begin].pos);
			if (!encodeFileShard(notes + spans[s].begin, spans[s].count, basePos,
				globalDur.empty() ? nullptr : globalDur.data(), globalDur.size(),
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

	// Literal file-position seek table: one uint32 absolute record offset per
	// 1-second bucket; 0 marks an empty second.
	std::vector<uint32_t> seekOffsets((size_t)seekCount, 0);
	uint64_t cursor = dataOffset + globalBlock.size();
	for (size_t s = 0; s < spans.size(); ++s) {
		if (blobs[s].empty() || blobs[s].size() > 0xFFFFFFFFull) return false;
		int64_t sec = 0;
		if (!secondOfPos(notes[spans[s].begin].pos, sec) || sec < baseSecond) return false;
		const uint64_t bucket = (uint64_t)(sec - baseSecond);
		if (bucket >= seekCount) return false;
		if (seekOffsets[(size_t)bucket] != 0) return false;
		if (cursor > 0xFFFFFFFFull) return false;
		seekOffsets[(size_t)bucket] = (uint32_t)cursor;
		if ((uint64_t)blobs[s].size() > 0xFFFFFFFFull - cursor) return false;
		cursor += blobs[s].size();
	}
	if (cursor > 0xFFFFFFFFull) return false;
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

	out.resize((size_t)cursor);
	for (size_t b = 0; b < (size_t)seekCount; ++b) {
		uint8_t* q = out.data() + sizeof(FileHeader) + b * 4u;
		const uint32_t v = seekOffsets[b];
		q[0] = (uint8_t)(v & 0xFFu);
		q[1] = (uint8_t)((v >> 8) & 0xFFu);
		q[2] = (uint8_t)((v >> 16) & 0xFFu);
		q[3] = (uint8_t)((v >> 24) & 0xFFu);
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
