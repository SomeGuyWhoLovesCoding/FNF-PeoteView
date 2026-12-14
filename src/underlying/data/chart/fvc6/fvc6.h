// FVC6 — the count-sharded chart format.
//
// FVC6 shards by NOTE COUNT, not by time: every shard holds at most
// 32768 notes (24-byte records). A shard is independently decodable and
// carries only the codecs that win on that shard. There is no shared
// arithmetic-coder state, no global dictionary and no training pass, so
// opening one shard never needs another shard.
//
// File layout (all little-endian):
//   [FileHeader 96][DirEntry * shardCount][shard blobs...]
// Every shard blob starts with a 64-byte ShardHeader. A 24-byte note is
// the game's internal record:
//   double pos | double dur | uint32 idx | uint32 (type:24 | lane:8)
//
// The reference store below implements:
//   * a cache-line directory entry per shard (first/last position for
//     O(log S) position routing, no payload touch);
//   * a block directory (256 shards/block) with a Fenwick tree per block
//     and over block totals: id <-> (shard, local) is O(log S);
//   * split at 32769 notes, merge below 8192 notes;
//   * one flat allocation per open shard, freed on close;
//   * dirty-shard-only re-encoding on save;
//   * a 0.03 ms same-lane/type/duration run reader for the note loop,
//     which finds both the window end and the run end by binary search.
//
// The game chart core (chart_file_core.cpp) uses this header for every
// chart file it writes and for closed-shard RAM images. FVC5 files are
// still accepted on load for backward compatibility.
//
// SPDX-License-Identifier: MIT
#ifndef FVC6_H
#define FVC6_H

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cmath>
#include <memory>
#include <string>
#include <thread>
#include <unordered_map>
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
static constexpr uint32_t kShardNotes = 32768;
static constexpr uint32_t kShardMinNotes = 8192;      // merge below this
static constexpr uint32_t kBlockShards = 256;         // shards per directory block
static constexpr double   kSkipSeconds = 0.00003;     // 0.03 ms note skip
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
// Clamp a stored lane the way the game does (`laneCount == 0` = raw lane).
static inline uint32_t clampLaneOf(uint32_t lane, uint32_t laneCount) {
	if (laneCount == 0) return lane;
	return lane >= laneCount ? laneCount - 1 : lane;
}

static inline uint64_t fnv1a(const uint8_t* p, size_t n, uint64_t h = 0xcbf29ce484222325ull) {
	for (size_t i = 0; i < n; ++i) { h ^= p[i]; h *= 0x100000001b3ull; }
	return h;
}
static inline uint32_t fnv1a32(const uint8_t* p, size_t n) {
	uint64_t h = fnv1a(p, n);
	return (uint32_t)(h ^ (h >> 32));
}

// ============================================================
// Bit stream — LSB-first. Only load/store and 7-bit varints.
// No entropy coder: the point is a branch-light, allocation-free decode.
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
	// Bit-level varint: 7 data bits + a continuation bit, written through
	// the same accumulator as every other field. Mixing raw push_back bytes
	// with pending bits silently reordered the stream.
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
	uint16_t ver;             // 1
	uint16_t headerBytes;     // 96
	uint32_t shardNotes;      // 32768
	uint32_t shardCount;
	uint64_t noteCount;
	uint64_t dirOffset;       // 96
	uint64_t dataOffset;
	uint64_t fileBytes;
	uint64_t bodyHash;
	uint32_t flags;
	uint32_t reserved;
	uint64_t reserved2[4];
};
static_assert(sizeof(FileHeader) == 96, "FVC6 file header is 96 bytes");

struct DirEntry {
	uint64_t firstPosBits;    // f64 bits, for routing
	uint64_t lastPosBits;     // f64 bits, for lower/upper bound
	uint64_t dataOffset;      // absolute
	uint32_t compressedBytes; // includes the 64-byte shard header
	uint32_t noteCount;
	uint32_t checksum;        // shard payload hash (duplicate for fast validation)
	uint32_t reserved;
};
static_assert(sizeof(DirEntry) == 40, "FVC6 directory entry is 40 bytes");

struct ShardHeader {
	char     magic[4];        // "F6S1"
	uint16_t ver;             // 1
	uint16_t flags;           // see kFlag*
	uint32_t noteCount;
	int16_t  scaleExp;
	uint16_t constMask;       // bit0 idx, bit1 type, bit2 lane, bit3 dur
	uint32_t posBytes;
	uint32_t durBytes;
	uint32_t idxBytes;
	uint32_t laneBytes;
	uint32_t typeBytes;
	uint32_t constIdx;
	uint32_t constType;
	uint32_t constLane;
	uint32_t payloadHash;
	uint64_t constDurBits;
	uint32_t totalBytes;
};
static_assert(sizeof(ShardHeader) == 64, "FVC6 shard header is 64 bytes");
#pragma pack(pop)

enum : uint16_t {
	kFlagPosEscapes = 1u << 0,
	kFlagPosRaw     = 1u << 1,
	kFlagDurRaw     = 1u << 2,
	kFlagShardRaw   = 1u << 3,
};

// field-specific raw byte widths (the "no gain" fallback)
static inline int fieldBytes(int field) {
	// 0 idx, 1 type, 2 lane
	return field == 2 ? 1 : (field == 1 ? 3 : 4);
}

static inline int ceilLog2(uint32_t v) {
	int b = 0;
	while ((1ull << b) < (uint64_t)v) ++b;
	return b;
}
// Bits needed to hold v (1..32). Handles 0xFFFFFFFF without the v+1 wrap
// that made the index plane ask for a zero-bit field.
static inline int bitsFor(uint32_t v) {
	int b = 0;
	while (v) { ++b; v >>= 1; }
	return b ? b : 1;
}

// ============================================================
// Whole-file validation
//
// Validates a complete FVC6 image and exposes its directory. The
// directory pointer refers into `data`; the caller keeps the buffer
// alive. `Store::load`, the game chart core, and the unit-image reader
// all use this one check.
// ============================================================
struct ParsedFile {
	FileHeader hdr{};
	const DirEntry* dir = nullptr;
	bool ok = false;
};

static inline bool parseFile(const uint8_t* data, size_t size, ParsedFile& out) {
	out = ParsedFile();
	if (!data || size < sizeof(FileHeader)) return false;
	FileHeader h;
	std::memcpy(&h, data, sizeof(h));
	if (std::memcmp(h.magic, "FVC6", 4) != 0 || h.ver != 1 || h.headerBytes != sizeof(FileHeader)) return false;
	if (h.shardNotes != kShardNotes) return false;
	if (h.dirOffset != sizeof(FileHeader)) return false;
	const uint64_t dirBytes = (uint64_t)h.shardCount * sizeof(DirEntry);
	if (h.dirOffset + dirBytes > size || h.dataOffset != h.dirOffset + dirBytes) return false;
	if (h.dataOffset > h.fileBytes || h.fileBytes != size) return false;
	const DirEntry* dir = reinterpret_cast<const DirEntry*>(data + h.dirOffset);
	uint64_t sum = 0;
	uint64_t prevFirst = 0;
	for (uint32_t i = 0; i < h.shardCount; ++i) {
		if (dir[i].noteCount == 0 || dir[i].noteCount > kShardNotes) return false;
		if (dir[i].compressedBytes < sizeof(ShardHeader)) return false;
		if (dir[i].dataOffset < h.dataOffset || dir[i].dataOffset + dir[i].compressedBytes > h.fileBytes) return false;
		if (i > 0 && dir[i].firstPosBits < prevFirst) return false;
		prevFirst = dir[i].firstPosBits;
		sum += dir[i].noteCount;
	}
	if (sum != h.noteCount) return false;
	out.hdr = h;
	out.dir = dir;
	out.ok = true;
	return true;
}

// ============================================================
// Position codec (per shard)
//
// pos = k * 2^-E, exact for every double on a dyadic grid. A per-shard
// GCD (G) folds the musical grid out of the gap values: a 1/16 grid at
// any BPM becomes gap' = 1. Gaps then use:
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
	int need = 0;
	for (size_t i = 0; i < n; ++i) {
		const double p = notes[i].pos;
		if (p == 0.0) continue;
		int e = 0;
		std::frexp(p, &e);
		const int want = 52 - e;
		if (want > need) need = want;
	}
	if (need < 0) need = 0;
	if (need > 62) need = 62;
	E = need;

	plan.k.resize(n);
	plan.q.resize(n);
	plan.scaleExp = E;
	anyEscape = false;
	for (size_t i = 0; i < n; ++i) {
		const int64_t k = kOfPos(notes[i].pos, E);
		plan.k[i] = k;
		if (posOfK(k, E) != notes[i].pos) anyEscape = true;
	}
	// GCD of all k gaps, then divide. G = 0 (all gaps zero) -> 1.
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
	plan.gridR = (uint64_t)(plan.k[0] % (int64_t)G);
	for (size_t i = 0; i < n; ++i)
		plan.q[i] = ((uint64_t)plan.k[i] - plan.gridR) / G;
}

static void buildGapDict(const PosPlan& plan, std::vector<uint64_t>& dict) {
	dict.clear();
	if (plan.q.size() < 2) return;
	struct Ent { uint64_t v; uint32_t c; };
	Ent top[8];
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

static bool encodePos(const Note* notes, size_t n, int& E, PosPlan& plan,
					  std::vector<uint8_t>& out, bool& anyEscape) {
	chooseScale(notes, n, E, anyEscape, plan);
	buildGapDict(plan, plan.gapDict);

	// Packed candidate.
	BitWriter w;
	w.putU(plan.q.empty() ? 0 : plan.q[0]);
	w.putU(plan.gridG);
	w.putU(plan.gridR);
	w.put(plan.gapDict.size() > 8 ? 8 : (uint32_t)plan.gapDict.size(), 4);
	for (uint64_t g : plan.gapDict) w.putU(g);
	const int gapBits = ceilLog2((uint32_t)plan.gapDict.size());
	if (n > 1) w.putU(plan.q[1] - plan.q[0]);
	uint64_t prev = n > 1 ? plan.q[1] - plan.q[0] : 0;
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
	// Raw is smaller: the position codec did not pay for itself here.
	BitWriter r;
	for (size_t i = 0; i < n; ++i) r.put64(bitsOf(notes[i].pos));
	r.flush();
	out = std::move(r.out);
	return false; // caller sets kFlagPosRaw
}

static bool decodePos(const uint8_t* data, size_t bytes, size_t n, int E,
					  uint16_t flags, std::vector<double>& out) {
	out.resize(n);
	if (flags & kFlagPosRaw) {
		BitReader r(data, bytes);
		for (size_t i = 0; i < n; ++i) out[i] = doubleOf(r.get64());
		return r.ok && r.done();
	}
	BitReader r(data, bytes);
	const uint64_t q0 = r.getU();
	const uint64_t G = r.getU();
	const uint64_t R = r.getU();
	const uint32_t dictCount = r.get(4);
	if (dictCount > 8) return false;
	std::vector<uint64_t> dict(dictCount);
	for (uint32_t i = 0; i < dictCount; ++i) dict[i] = r.getU();
	if (n == 0) return r.ok;

	std::vector<uint64_t> q(n);
	q[0] = q0;
	if (n > 1) {
		q[1] = q[0] + r.getU();
		uint64_t prevGap = q[1] - q[0];
		const int gapBits = ceilLog2(dictCount);
		for (size_t i = 2; i < n; ++i) {
			uint64_t g;
			if (r.get(1)) {
				g = prevGap;
			} else if (r.get(1)) {
				const uint32_t id = r.get(gapBits);
				if (id >= dictCount) return false;
				g = dict[id];
			} else {
				const int64_t d = r.getI();
				g = (uint64_t)((int64_t)prevGap + d);
			}
			q[i] = q[i - 1] + g;
			prevGap = g;
		}
	}
	std::vector<uint8_t> escape;
	if (flags & kFlagPosEscapes) {
		escape.resize(n);
		for (size_t i = 0; i < n; ++i) escape[i] = (uint8_t)r.get(1);
	}
	for (size_t i = 0; i < n; ++i) {
		const uint64_t uq = q[i];
		if (G != 0 && uq > (UINT64_MAX - R) / G) return false;
		const uint64_t uk = uq * G + R;
		if (uk > (uint64_t)INT64_MAX) return false;
		out[i] = posOfK((int64_t)uk, E);
	}
	if (flags & kFlagPosEscapes) {
		for (size_t i = 0; i < n; ++i)
			if (escape[i]) out[i] = doubleOf(r.get64());
	}
	if (!r.ok || !r.done()) return false;
	for (size_t i = 0; i < n; ++i)
		if (!std::isfinite(out[i]) || out[i] < 0.0) return false;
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

static void encodeDur(const Note* notes, size_t n, std::vector<uint8_t>& out, bool& raw, uint64_t& constBits) {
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
		const uint64_t b = bitsOf(notes[i].dur);
		if (b == prev) {
			w.put(1, 1);
			continue;
		}
		w.put(0, 1);
		if (notes[i].dur <= 0.0) {
			w.put(1, 1);          // zero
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

static bool decodeDur(const uint8_t* data, size_t bytes, size_t n, uint64_t constBits,
					  bool isConst, bool raw, std::vector<double>& out) {
	out.resize(n);
	if (isConst) {
		const double d = doubleOf(constBits);
		for (size_t i = 0; i < n; ++i) out[i] = d;
		return true;
	}
	BitReader r(data, bytes);
	if (raw) {
		for (size_t i = 0; i < n; ++i) out[i] = doubleOf(r.get64());
		return r.ok && r.done();
	}
	const uint32_t dictCount = r.get(8);
	if (dictCount > 63) return false;
	std::vector<uint64_t> dict(dictCount);
	for (uint32_t i = 0; i < dictCount; ++i) dict[i] = r.get64();
	const int idBits = ceilLog2(dictCount);
	uint64_t prev = bitsOf(0.0);
	for (size_t i = 0; i < n; ++i) {
		uint64_t b;
		if (r.get(1)) {
			b = prev;
		} else if (r.get(1)) {
			b = bitsOf(0.0);
		} else if (r.get(1)) {
			const uint32_t id = r.get(idBits);
			if (id >= dictCount) return false;
			b = dict[id];
		} else {
			b = r.get64();
		}
		out[i] = doubleOf(b);
		prev = b;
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

static bool decodePlane(const uint8_t* data, size_t bytes, size_t n, std::vector<uint32_t>& out) {
	BitReader r(data, bytes);
	const uint32_t mode = r.get(8);
	out.resize(n);
	if (mode == 0) {
		const uint32_t count = r.get(8);
		if (count == 0 || count > 64) return false;
		std::vector<uint32_t> pal(count);
		for (uint32_t i = 0; i < count; ++i) pal[i] = r.get(32);
		const int bits = ceilLog2(count);
		for (size_t i = 0; i < n; ++i) {
			const uint32_t id = r.get(bits);
			if (id >= count) return false;
			out[i] = pal[id];
		}
	} else if (mode == 1) {
		const uint32_t bits = r.get(8);
		if (bits == 0 || bits > 32) return false;
		for (size_t i = 0; i < n; ++i) out[i] = r.get((int)bits);
	} else if (mode == 2) {
		const uint32_t fb = r.get(8);
		if (fb != 1 && fb != 3 && fb != 4) return false;
		for (size_t i = 0; i < n; ++i) {
			uint32_t v = 0;
			for (uint32_t b = 0; b < fb; ++b) v |= (uint32_t)r.get(8) << (8 * b);
			out[i] = v;
		}
	} else {
		return false;
	}
	return r.ok && r.done();
}

// ============================================================
// Direct decoders: write the 24-byte block in ONE pass.
// The first version decoded five separate planes and then interleaved
// them, which cost a temporary vector per field and five extra passes
// over the shard. These write each field straight into its lane.
// ============================================================
static bool decodePosInto(const uint8_t* data, size_t bytes, size_t n, int E,
						  uint16_t flags, Note* out) {
	if (flags & kFlagPosRaw) {
		BitReader r(data, bytes);
		for (size_t i = 0; i < n; ++i) out[i].pos = doubleOf(r.get64());
		if (!r.ok || !r.done()) return false;
	} else {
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
			out[i].pos = posOfK((int64_t)uk, E);
			return true;
		};
		if (!writeAt(0, q0)) return false;
		if (n > 1) {
			uint64_t q = q0 + r.getU();
			uint64_t prevGap = q - q0;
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
		if (!std::isfinite(out[i].pos) || out[i].pos < 0.0) return false;
	for (size_t i = 1; i < n; ++i)
		if (out[i].pos < out[i - 1].pos) return false;
	return true;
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

// Writes a plane straight into one 32-bit field of every 24-byte note.
static bool decodePlaneInto(const uint8_t* data, size_t bytes, size_t n, char* base,
							size_t offset, size_t stride, int shift, uint32_t mask) {
	BitReader r(data, bytes);
	const uint32_t mode = r.get(8);
	uint32_t pal[64];
	auto set = [&](size_t i, uint32_t v) {
		char* p = base + i * stride + offset;
		uint32_t cur;
		std::memcpy(&cur, p, 4);
		cur = (cur & ~mask) | ((v << shift) & mask);
		std::memcpy(p, &cur, 4);
	};
	if (mode == 0) {
		const uint32_t count = r.get(8);
		if (count == 0 || count > 64) return false;
		for (uint32_t i = 0; i < count; ++i) pal[i] = r.get(32);
		const int bits = ceilLog2(count);
		for (size_t i = 0; i < n; ++i) {
			const uint32_t id = r.get(bits);
			if (id >= count) return false;
			set(i, pal[id]);
		}
	} else if (mode == 1) {
		const uint32_t bits = r.get(8);
		if (bits == 0 || bits > 32) return false;
		for (size_t i = 0; i < n; ++i) set(i, r.get((int)bits));
	} else if (mode == 2) {
		const uint32_t fb = r.get(8);
		if (fb != 1 && fb != 3 && fb != 4) return false;
		for (size_t i = 0; i < n; ++i) {
			uint32_t v = 0;
			for (uint32_t b = 0; b < fb; ++b) v |= (uint32_t)r.get(8) << (8 * b);
			set(i, v);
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

static inline std::vector<uint8_t> encodeShard(const Note* notes, size_t n) {
	std::vector<uint8_t> blob;
	if (n > kShardNotes) return blob;

	ShardHeader h{};
	std::memcpy(h.magic, "F6S1", 4);
	h.ver = 1;
	h.noteCount = (uint32_t)n;
	h.scaleExp = 0;

	if (n == 0) {
		h.totalBytes = sizeof(ShardHeader);
		h.payloadHash = fnv1a32(nullptr, 0);
		blob.resize(sizeof(ShardHeader));
		std::memcpy(blob.data(), &h, sizeof(h));
		return blob;
	}

	// raw whole-shard candidate: if no packed form wins, store 24 B/note
	bool rawShard = false;
	std::vector<uint8_t> payload;

	uint32_t cIdx = 0, cType = 0, cLane = 0;
	const bool idxConst = n > 0 && allSameU32(notes, n, [](const Note& x) { return x.idx; }, cIdx);
	const bool typeConst = n > 0 && allSameU32(notes, n, [](const Note& x) { return typeOf(x); }, cType);
	const bool laneConst = n > 0 && allSameU32(notes, n, [](const Note& x) { return laneOf(x); }, cLane);

	// duration
	std::vector<uint8_t> durStream;
	bool durRaw = false;
	uint64_t constDur = n ? bitsOf(notes[0].dur) : 0;
	bool durConst = n > 0;
	for (size_t i = 1; i < n; ++i)
		if (bitsOf(notes[i].dur) != constDur) { durConst = false; break; }
	if (!durConst) encodeDur(notes, n, durStream, durRaw, constDur);

	// positions
	PosPlan plan;
	int E = 0;
	bool posEscapes = false;
	std::vector<uint8_t> posStream;
	const bool posPacked = encodePos(notes, n, E, plan, posStream, posEscapes);
	h.scaleExp = (int16_t)E;
	h.flags = (uint16_t)((posPacked ? 0 : kFlagPosRaw) | (posEscapes ? kFlagPosEscapes : 0)
						 | (durRaw ? kFlagDurRaw : 0));
	if (durConst) h.flags &= (uint16_t)~kFlagDurRaw;

	// planes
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
	h.constIdx = cIdx;
	h.constType = cType;
	h.constLane = cLane;
	h.constDurBits = constDur;

	// Assemble; if packed is not smaller than raw, write the raw shard.
	size_t total = 64 + posStream.size() + durStream.size() + idxStream.size() + laneStream.size() + typeStream.size();
	const size_t rawTotal = 64 + n * sizeof(Note);
	if (n && total >= rawTotal) {
		rawShard = true;
		payload.resize(n * sizeof(Note));
		std::memcpy(payload.data(), notes, payload.size());
		h.flags |= kFlagShardRaw;
		h.posBytes = h.durBytes = h.idxBytes = h.laneBytes = h.typeBytes = 0;
		total = rawTotal;
	} else {
		payload.reserve(total - 64);
		auto append = [&](const std::vector<uint8_t>& s) {
			payload.insert(payload.end(), s.begin(), s.end());
		};
		append(posStream);
		h.posBytes = (uint32_t)posStream.size();
		append(durStream);
		h.durBytes = (uint32_t)durStream.size();
		append(idxStream);
		h.idxBytes = (uint32_t)idxStream.size();
		append(laneStream);
		h.laneBytes = (uint32_t)laneStream.size();
		append(typeStream);
		h.typeBytes = (uint32_t)typeStream.size();
	}
	h.payloadHash = fnv1a32(payload.data(), payload.size());
	h.totalBytes = (uint32_t)total;

	blob.resize(total);
	std::memcpy(blob.data(), &h, sizeof(h));
	if (!payload.empty()) std::memcpy(blob.data() + sizeof(h), payload.data(), payload.size());
	return blob;
}

static inline bool decodeShard(const uint8_t* blob, size_t bytes, uint32_t expectCount,
							   std::vector<Note>& out) {
	if (bytes < sizeof(ShardHeader)) return false;
	ShardHeader h;
	std::memcpy(&h, blob, sizeof(h));
	if (std::memcmp(h.magic, "F6S1", 4) != 0 || h.ver != 1) return false;
	if (h.totalBytes != bytes || h.noteCount != expectCount) return false;
	if (h.noteCount > kShardNotes) return false;
	const uint8_t* p = blob + sizeof(h);
	const size_t payloadBytes = bytes - sizeof(h);
	if (fnv1a32(p, payloadBytes) != h.payloadHash) return false;
	out.resize(h.noteCount);
	const size_t n = h.noteCount;
	if (n == 0) return payloadBytes == 0 || (h.flags & kFlagShardRaw);
	if (h.flags & kFlagShardRaw) {
		if (payloadBytes != n * sizeof(Note)) return false;
		std::memcpy(out.data(), p, payloadBytes);
		for (size_t i = 0; i < n; ++i)
			if (!std::isfinite(out[i].pos) || !std::isfinite(out[i].dur) || out[i].dur < 0.0) return false;
		for (size_t i = 1; i < n; ++i)
			if (out[i].pos < out[i - 1].pos) return false;
		return true;
	}

	size_t off = 0;
	auto take = [&](uint32_t len) -> const uint8_t* {
		if (off + len > payloadBytes) return nullptr;
		const uint8_t* q = p + off;
		off += len;
		return q;
	};
	const uint8_t* ps = take(h.posBytes);
	const uint8_t* ds = take(h.durBytes);
	const uint8_t* is = take(h.idxBytes);
	const uint8_t* ls = take(h.laneBytes);
	const uint8_t* ts = take(h.typeBytes);
	if (!ps || !ds || !is || !ls || !ts) return false;
	if (off != payloadBytes) return false;

	// Zero the block once; planes then patch their own 8/24 bits.
	std::memset(out.data(), 0, n * sizeof(Note));
	if (!decodePosInto(ps, h.posBytes, n, h.scaleExp, h.flags, out.data())) return false;
	if (!decodeDurInto(ds, h.durBytes, n, h.constDurBits, (h.constMask & 8u) != 0,
					   (h.flags & kFlagDurRaw) != 0, out.data())) return false;
	if (h.constMask & 1u) {
		for (size_t i = 0; i < n; ++i) out[i].idx = h.constIdx;
	} else if (!decodePlaneInto(is, h.idxBytes, n, (char*)out.data(), offsetof(Note, idx),
							   sizeof(Note), 0, 0xFFFFFFFFu)) return false;
	if (h.constMask & 4u) {
		for (size_t i = 0; i < n; ++i) out[i].kindLo |= h.constLane & 0xFFu;
	} else if (!decodePlaneInto(ls, h.laneBytes, n, (char*)out.data(), offsetof(Note, kindLo),
							   sizeof(Note), 0, 0xFFu)) return false;
	if (h.constMask & 2u) {
		for (size_t i = 0; i < n; ++i) out[i].kindLo |= (h.constType & 0xFFFFFFu) << 8;
	} else if (!decodePlaneInto(ts, h.typeBytes, n, (char*)out.data(), offsetof(Note, kindLo),
							   sizeof(Note), 8, 0xFFFFFF00u)) return false;
			return true;
	}

// ============================================================
// Whole-file encode: sorted notes -> complete FVC6 file image.
// Every kShardNotes notes is one independent shard, so the shard blobs
// encode in parallel when threads > 1 (shard 0 never needs shard 1).
// ============================================================
static inline bool encodeFile(const Note* notes, size_t n, std::vector<uint8_t>& out, int threads = 1) {
	for (size_t i = 1; i < n; ++i)
		if (notes[i].pos < notes[i - 1].pos) return false;
	const size_t shardCount = n == 0 ? 0 : (n + kShardNotes - 1) / kShardNotes;
	const uint64_t dirBytes = (uint64_t)shardCount * sizeof(DirEntry);
	std::vector<std::vector<uint8_t>> blobs(shardCount);
	std::atomic<size_t> next{ 0 };
	auto work = [&]() {
		for (;;) {
			const size_t s = next.fetch_add(1);
			if (s >= shardCount) break;
			const size_t beg = s * (size_t)kShardNotes;
			const size_t take = std::min<size_t>(kShardNotes, n - beg);
			blobs[s] = encodeShard(notes + beg, take);
		}
	};
	const int T = threads > 1 ? threads : 1;
	if (T <= 1 || shardCount <= 1) {
		work();
	} else {
		std::vector<std::thread> ts;
		const int spawn = (int)std::min<size_t>((size_t)T - 1, shardCount - 1);
		try { ts.reserve((size_t)spawn); } catch (...) {}
		for (int t = 0; t < spawn; ++t) {
			try { ts.emplace_back(work); } catch (...) { break; }
		}
		work();
		for (std::thread& th : ts) th.join();
	}
	std::vector<DirEntry> dir(shardCount);
	uint64_t off = sizeof(FileHeader) + dirBytes;
	uint64_t bodyHash = 0xcbf29ce484222325ull;
	for (size_t s = 0; s < shardCount; ++s) {
		if (blobs[s].empty() || blobs[s].size() > 0xFFFFFFFFull) return false;
		const size_t beg = s * (size_t)kShardNotes;
		const size_t take = std::min<size_t>(kShardNotes, n - beg);
		DirEntry e{};
		e.firstPosBits = bitsOf(notes[beg].pos);
		e.lastPosBits = bitsOf(notes[beg + take - 1].pos);
		e.dataOffset = off;
		e.compressedBytes = (uint32_t)blobs[s].size();
		e.noteCount = (uint32_t)take;
		ShardHeader h{};
		std::memcpy(&h, blobs[s].data(), sizeof(h));
		e.checksum = h.payloadHash;
		off += blobs[s].size();
		bodyHash = fnv1a(blobs[s].data(), blobs[s].size(), bodyHash);
		dir[s] = e;
	}
	FileHeader fh{};
	std::memcpy(fh.magic, "FVC6", 4);
	fh.ver = 1;
	fh.headerBytes = sizeof(FileHeader);
	fh.shardNotes = kShardNotes;
	fh.shardCount = (uint32_t)shardCount;
	fh.noteCount = n;
	fh.dirOffset = sizeof(FileHeader);
	fh.dataOffset = sizeof(FileHeader) + dirBytes;
	fh.fileBytes = off;
	fh.bodyHash = bodyHash;
	out.resize((size_t)off);
	std::memcpy(out.data(), &fh, sizeof(fh));
	if (dirBytes) std::memcpy(out.data() + fh.dirOffset, dir.data(), (size_t)dirBytes);
	size_t at = (size_t)fh.dataOffset;
	for (size_t s = 0; s < shardCount; ++s) {
		std::memcpy(out.data() + at, blobs[s].data(), blobs[s].size());
		at += blobs[s].size();
	}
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

// ============================================================
// Fenwick helpers (uint64 counts)
// ============================================================
static inline void fwBuild(std::vector<uint64_t>& f, const std::vector<uint64_t>& vals) {
	f.assign(vals.size() + 1, 0);
	for (size_t i = 0; i < vals.size(); ++i) f[i + 1] = vals[i];
	for (size_t i = 1; i < f.size(); ++i) {
		const size_t j = i + (i & (~i + 1));
		if (j < f.size()) f[j] += f[i];
	}
}
static inline void fwAdd(std::vector<uint64_t>& f, size_t i, int64_t delta) {
	for (size_t k = i + 1; k < f.size(); k += k & (~k + 1)) {
		if (delta >= 0) f[k] += (uint64_t)delta;
		else f[k] -= (uint64_t)(-delta);
	}
}
static inline uint64_t fwPrefix(const std::vector<uint64_t>& f, size_t i) {
	uint64_t s = 0;
	for (size_t k = i; k > 0; k -= k & (~k + 1)) s += f[k];
	return s;
}
// smallest index i with prefix(i+1) > k; caller guarantees k < total
static inline size_t fwFind(const std::vector<uint64_t>& f, uint64_t k) {
	size_t idx = 0;
	uint64_t sum = 0;
	size_t bit = 1;
	while ((bit << 1) < f.size()) bit <<= 1;
	for (; bit; bit >>= 1) {
		const size_t next = idx + bit;
		if (next < f.size() && sum + f[next] <= k) {
			idx = next;
			sum += f[next];
		}
	}
	return idx; // 0-based position of the item containing k
}

// ============================================================
// The store
// ============================================================
class Store {
public:
	Store() = default;
	~Store() { closeAll(); }

	void setOpenBudget(size_t bytes) { openBudget_ = bytes; }

	bool load(const std::string& path) {
		clear();
		path_ = path;
		if (!map_.open(path)) return false;
		ParsedFile pf;
		if (!parseFile(map_.data(), map_.size(), pf)) { map_.close(); return false; }
		FileHeader h = pf.hdr;
		notes_ = h.noteCount;

		const DirEntry* dir = pf.dir;
		blocks_.clear();
		blockFw_.clear();
		for (uint32_t i = 0; i < h.shardCount; ++i) {
			if (blocks_.empty() || blocks_.back().shards.size() == kBlockShards)
				blocks_.emplace_back();
			Block& b = blocks_.back();
			Shard s;
			s.firstPosBits = dir[i].firstPosBits;
			s.lastPosBits = dir[i].lastPosBits;
			s.count = dir[i].noteCount;
			s.fileOffset = dir[i].dataOffset;
			s.blobBytes = dir[i].compressedBytes;
			s.owned = false;
			b.shards.push_back(std::move(s));
		}
		for (Block& b : blocks_) b.rebuild();
		rebuildBlockFw();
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
		path_ = path;
		// The input must be sorted; refuse a bad stream instead of writing
		// an unloadable file.
		for (size_t i = 1; i < n; ++i)
			if (notes[i].pos < notes[i - 1].pos) return false;
		size_t i = 0;
		while (i < n) {
			const size_t take = std::min<size_t>(kShardNotes, n - i);
			std::vector<uint8_t> blob = encodeShard(notes + i, take);
			if (blob.empty()) return false;
			Note first = notes[i];
			Note last = notes[i + take - 1];
			if (blocks_.empty() || blocks_.back().shards.size() == kBlockShards)
				blocks_.emplace_back();
			Shard s;
			s.firstPosBits = bitsOf(first.pos);
			s.lastPosBits = bitsOf(last.pos);
			s.count = (uint32_t)take;
			s.owned = true;
			s.blob = std::move(blob);
			s.blobBytes = (uint32_t)s.blob.size();
			blocks_.back().shards.push_back(std::move(s));
			i += take;
		}
		for (Block& b : blocks_) b.rebuild();
		rebuildBlockFw();
		notes_ = n;
		return true;
	}

	bool save() {
		return saveAs(path_);
	}

	bool saveAs(const std::string& path) {
		if (path.empty()) return false;
		// Re-encode every OPEN dirty shard once; a closed dirty shard was
		// already re-encoded at close time, so this is proportional to the
		// live edit window, never to the chart.
		for (size_t bi = 0; bi < blocks_.size(); ++bi)
			for (size_t si = 0; si < blocks_[bi].shards.size(); ++si)
				if (blocks_[bi].shards[si].open && blocks_[bi].shards[si].dirty)
					encodeOpen(bi, si);

		const uint64_t shardCount = countShards();
		const uint64_t dirBytes = shardCount * sizeof(DirEntry);
		std::vector<DirEntry> dir;
		dir.reserve((size_t)shardCount);
		uint64_t off = sizeof(FileHeader) + dirBytes;
		uint64_t bodyHash = 0xcbf29ce484222325ull;
		for (size_t bi = 0; bi < blocks_.size(); ++bi) {
			for (size_t si = 0; si < blocks_[bi].shards.size(); ++si) {
				Shard& s = blocks_[bi].shards[si];
				const uint8_t* blob = blobOf(s);
				DirEntry e{};
				e.firstPosBits = s.firstPosBits;
				e.lastPosBits = s.lastPosBits;
				e.dataOffset = off;
				e.compressedBytes = s.blobBytes;
				e.noteCount = s.count;
				ShardHeader h{};
				if (s.blobBytes >= sizeof(ShardHeader)) {
					std::memcpy(&h, blob, sizeof(h));
					e.checksum = h.payloadHash;
				}
				off += s.blobBytes;
				bodyHash = fnv1a(blob, s.blobBytes, bodyHash);
				dir.push_back(e);
			}
		}

		FileHeader fh{};
		std::memcpy(fh.magic, "FVC6", 4);
		fh.ver = 1;
		fh.headerBytes = sizeof(FileHeader);
		fh.shardNotes = kShardNotes;
		fh.shardCount = (uint32_t)shardCount;
		fh.noteCount = notes_;
		fh.dirOffset = sizeof(FileHeader);
		fh.dataOffset = sizeof(FileHeader) + dirBytes;
		fh.fileBytes = off;
		fh.bodyHash = bodyHash;

		const std::string tmp = path + ".tmp";
		FILE* f = std::fopen(tmp.c_str(), "wb");
		if (!f) return false;
		bool ok = std::fwrite(&fh, sizeof(fh), 1, f) == 1;
		if (ok && dirBytes) ok = std::fwrite(dir.data(), 1, (size_t)dirBytes, f) == (size_t)dirBytes;
		for (size_t bi = 0; ok && bi < blocks_.size(); ++bi) {
			for (size_t si = 0; si < blocks_[bi].shards.size(); ++si) {
				Shard& s = blocks_[bi].shards[si];
				if (s.blobBytes && std::fwrite(blobOf(s), 1, s.blobBytes, f) != s.blobBytes) { ok = false; break; }
			}
		}
		if (std::fflush(f) != 0) ok = false;
		std::fclose(f);
		if (!ok) { std::remove(tmp.c_str()); return false; }

		map_.close();
#ifdef _WIN32
		if (!MoveFileExA(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) { std::remove(tmp.c_str()); return false; }
#else
		if (std::rename(tmp.c_str(), path.c_str()) != 0) { std::remove(tmp.c_str()); return false; }
#endif
		if (!map_.open(path)) return false;
		// Re-point every shard at the new mapping and free the owned copies.
		const DirEntry* d = reinterpret_cast<const DirEntry*>(map_.data() + fh.dirOffset);
		size_t k = 0;
		for (Block& b : blocks_) {
			for (Shard& s : b.shards) {
				s.fileOffset = d[k].dataOffset;
				s.blobBytes = d[k].compressedBytes;
				if (s.owned) {
					std::vector<uint8_t>().swap(s.blob);
					s.owned = false;
				}
				s.dirty = false;
				++k;
			}
		}
		path_ = path;
		return true;
	}

	void clear() {
		closeAll();
		blocks_.clear();
		blockFw_.clear();
		notes_ = 0;
		map_.close();
		path_.clear();
	}

	int64_t length() const { return (int64_t)notes_; }
	size_t shardCount() const { return (size_t)countShards(); }
	size_t openShardCount() const { return openShards_; }
	size_t openBytes() const { return openBytes_; }
	size_t openBudget() const { return openBudget_; }
	const std::string& path() const { return path_; }

	bool getNote(int64_t id, Note& out) {
		size_t bi, si, local;
		if (!locateId(id, bi, si, local)) return false;
		if (!ensureOpen(bi, si)) return false;
		out = blocks_[bi].shards[si].notes[local];
		touch(blocks_[bi].shards[si]);
		evict(bi, si);
		return true;
	}

	int64_t addNote(const Note& n) {
		if (notes_ == 0) {
			blocks_.clear();
			blockFw_.clear();
			blocks_.emplace_back();
			Shard s;
			s.count = 1;
			s.open = true;
			s.dirty = true;
			s.owned = false;
			s.firstPosBits = bitsOf(n.pos);
			s.lastPosBits = bitsOf(n.pos);
			s.notes.reserve(kShardNotes);
			s.notes.push_back(n);
			blocks_[0].shards.push_back(std::move(s));
			blocks_[0].rebuild();
			rebuildBlockFw();
			notes_ = 1;
			openShards_ = 1;
			openBytes_ = blocks_[0].shards[0].notes.capacity() * sizeof(Note);
			touch(blocks_[0].shards[0]);
			return 0;
		}
		size_t bi, si;
		if (!locatePos(n.pos, bi, si)) { bi = 0; si = 0; }
		if (!ensureOpen(bi, si)) return -1;
		Shard& s = blocks_[bi].shards[si];
		const uint32_t oldCount = s.count;
		uint32_t lo = 0, hi = oldCount;
		while (lo < hi) {
			const uint32_t mid = lo + (hi - lo) / 2;
			if (s.notes[mid].pos <= n.pos) lo = mid + 1;
			else hi = mid;
		}
		const int64_t id = globalId(bi, si, lo);
		const size_t oldCap = s.notes.capacity();
		s.notes.insert(s.notes.begin() + (long)lo, n);
		openBytes_ += (s.notes.capacity() - oldCap) * sizeof(Note);
		if (lo == 0) s.firstPosBits = bitsOf(n.pos);
		if (lo == oldCount) s.lastPosBits = bitsOf(n.pos);
		s.count = oldCount + 1;
		s.runFieldsValid = false;
		s.dirty = true;
		addCount(bi, si, +1);
		touch(s);
		if (s.count > kShardNotes) split(bi, si);
		evict(bi, si);
		return id;
	}

	bool removeNote(int64_t id) {
		size_t bi, si, local;
		if (!locateId(id, bi, si, local)) return false;
		if (!ensureOpen(bi, si)) return false;
		Shard& s = blocks_[bi].shards[si];
		s.notes.erase(s.notes.begin() + (long)local);
		--s.count;
		s.runFieldsValid = false;
		s.dirty = true;
		addCount(bi, si, -1);
		if (s.count == 0) {
			removeShard(bi, si);
			return true;
		}
		s.firstPosBits = bitsOf(s.notes[0].pos);
		s.lastPosBits = bitsOf(s.notes[s.count - 1].pos);
		if (s.count < kShardMinNotes) rebalance(bi, si);
		evict(bi, si);
		return true;
	}

	int64_t lowerBoundPos(double pos) {
		if (notes_ == 0) return 0;
		size_t bi = 0, si = 0;
		if (!locateShardEndingAtOrAfter(pos, bi, si)) return notes_;
		if (!ensureOpen(bi, si)) return notes_;
		Shard& s = blocks_[bi].shards[si];
		uint32_t lo = 0, hi = s.count;
		while (lo < hi) {
			const uint32_t mid = lo + (hi - lo) / 2;
			if (s.notes[mid].pos < pos) lo = mid + 1;
			else hi = mid;
		}
		int64_t base = (int64_t)fwPrefix(blockFw_, bi) + (int64_t)fwPrefix(blocks_[bi].fw, si);
		if (lo < s.count) return base + lo;
		// The candidate shard ended below pos: continue after it.
		for (++si; ;) {
			if (si >= blocks_[bi].shards.size()) {
				++bi;
				if (bi >= blocks_.size()) return notes_;
				si = 0;
			}
			base = (int64_t)fwPrefix(blockFw_, bi) + (int64_t)fwPrefix(blocks_[bi].fw, si);
			return base;
		}
	}

	int64_t upperBoundPos(double pos) {
		if (notes_ == 0) return 0;
		size_t bi = 0, si = 0;
		if (!locateShardEndingAfter(pos, bi, si)) return notes_;
		if (!ensureOpen(bi, si)) return notes_;
		Shard& s = blocks_[bi].shards[si];
		uint32_t lo = 0, hi = s.count;
		while (lo < hi) {
			const uint32_t mid = lo + (hi - lo) / 2;
			if (s.notes[mid].pos <= pos) lo = mid + 1;
			else hi = mid;
		}
		int64_t base = (int64_t)fwPrefix(blockFw_, bi) + (int64_t)fwPrefix(blocks_[bi].fw, si);
		if (lo < s.count) return base + lo;
		++si;
		if (si >= blocks_[bi].shards.size()) {
			++bi;
			if (bi >= blocks_.size()) return notes_;
			si = 0;
		}
		return (int64_t)fwPrefix(blockFw_, bi) + (int64_t)fwPrefix(blocks_[bi].fw, si);
	}

	// The 0.03 ms note skip: returns how many notes starting at `id`
	// (inclusive) belong to the same lane/type/duration run and are within
	// `window` seconds of the head. The caller advances its loop index by
	// the returned count. Only the shard holding `id` is decoded.
	//
	// BINARY SEARCH, not a walk:
	//   1. Binary search the shard's sorted positions for the last note
	//      within `head.pos + window` (the window end).
	//   2. Binary search the same-field predicate inside that range for
	//      the run end.
	// The field predicate is monotone only while equal-time notes keep the
	// head's fields; a tight verification pass over the candidate prefix
	// keeps the answer exact when lanes interleave at equal positions, so
	// no note is ever folded into another lane's run. On a uniform shard
	// (the spam case the skip exists for) the binary search alone answers.
	size_t readRun(int64_t id, double window, Note& head, uint32_t laneCount = 0) {
		size_t bi, si, local;
		if (!locateId(id, bi, si, local)) return 0;
		if (!ensureOpen(bi, si)) return 0;
		Shard& s = blocks_[bi].shards[si];
		const Note* notes = s.notes.data();
		const size_t count = s.count;
		head = notes[local];
		const double headPos = head.pos;
		const uint32_t headLane = clampLaneOf(laneOf(head), laneCount);
		const uint32_t headType = typeOf(head);
		const uint64_t headDur = bitsOf(head.dur);
		// 1) window end: first index with pos - head.pos > window.
		//    Positions are sorted, so this predicate is monotone.
		size_t lo = local, hi = count;
		while (lo < hi) {
			const size_t mid = lo + (hi - lo) / 2;
			if (notes[mid].pos - headPos > window) hi = mid;
			else lo = mid + 1;
		}
		const size_t winEnd = lo;
		auto matches = [&](size_t i) {
			const Note& m = notes[i];
			return bitsOf(m.dur) == headDur && typeOf(m) == headType
				&& clampLaneOf(laneOf(m), laneCount) == headLane;
		};
		size_t run = 1;
		if (!s.runFieldsValid) cacheRunFields(s);
		const bool allMatch = s.runUniform
			&& clampLaneOf(s.runLane, laneCount) == headLane && s.runType == headType && s.runDur == headDur;
		if (allMatch) {
			// Every note in the shard has the head's fields: the window
			// end IS the run end (two binary searches, no scan).
			run = winEnd - local;
		} else if (!s.runUniform && winEnd > local + 1) {
			// 2) field boundary: binary search [local+1, winEnd) for the
			//    first note that differs (a = last matching probe, b = the
			//    exclusive candidate end).
			size_t a = local, b = winEnd;
			while (a + 1 < b) {
				const size_t mid = a + (b - a) / 2;
				if (matches(mid)) a = mid;
				else b = mid;
			}
			// Exact check of the candidate prefix (monotone or not).
			size_t k = local + 1;
			while (k < b && matches(k)) ++k;
			run = k - local;
		}
		touch(s);
		evict(bi, si);
		return run;
	}
	// Overload matching the game's default skip window.
	size_t readRun(int64_t id, Note& head) { return readRun(id, kSkipSeconds, head, 0); }

	bool flushDirty() {
		for (size_t bi = 0; bi < blocks_.size(); ++bi)
			for (size_t si = 0; si < blocks_[bi].shards.size(); ++si)
				if (blocks_[bi].shards[si].open && blocks_[bi].shards[si].dirty)
					if (!encodeOpen(bi, si)) return false;
		return true;
	}

	void closeAll() {
		for (size_t bi = 0; bi < blocks_.size(); ++bi)
			for (size_t si = 0; si < blocks_[bi].shards.size(); ++si)
				if (blocks_[bi].shards[si].open) closeShard(bi, si);
		openBytes_ = 0;
		openShards_ = 0;
	}

	// Applies `fn(Note&, globalId)` to every note, one shard at a time.
	// Memory stays inside the normal open budget; every touched shard is
	// re-encoded on close. Use for a global transform (BPM scale, lane
	// remap) without materializing the whole chart.
	template <class Fn>
	bool transformAll(Fn&& fn) {
		uint64_t base = 0;
		for (size_t bi = 0; bi < blocks_.size(); ++bi) {
			for (size_t si = 0; si < blocks_[bi].shards.size(); ++si) {
				if (!ensureOpen(bi, si)) return false;
				Shard& s = blocks_[bi].shards[si];
				for (uint32_t i = 0; i < s.count; ++i) fn(s.notes[i], base + i);
				s.dirty = true;
				s.firstPosBits = bitsOf(s.notes[0].pos);
				s.lastPosBits = bitsOf(s.notes[s.count - 1].pos);
				closeShard(bi, si);
				base += s.count;
			}
		}
		return true;
	}

	// Test/debug: all shard counts and allocated note bytes.
	size_t debugShardCount(size_t i) const {
		const Shard* s = shardAt(i);
		return s ? s->count : 0;
	}
	size_t debugNoteBytes() const { return openBytes_; }
	bool debugShardEncodedRaw(size_t i) const {
		const Shard* s = shardAt(i);
		if (!s || s->blobBytes < sizeof(ShardHeader)) return false;
		ShardHeader h{};
		std::memcpy(&h, blobOf(*s), sizeof(h));
		return (h.flags & kFlagShardRaw) != 0;
	}
	uint64_t debugChecksum(size_t i) const {
		const Shard* s = shardAt(i);
		if (!s || s->blobBytes < sizeof(ShardHeader)) return 0;
		ShardHeader h{};
		std::memcpy(&h, blobOf(*s), sizeof(h));
		return h.payloadHash;
	}
	uint16_t debugShardFlags(size_t i) const {
		const Shard* s = shardAt(i);
		if (!s || s->blobBytes < sizeof(ShardHeader)) return 0;
		ShardHeader h{};
		std::memcpy(&h, blobOf(*s), sizeof(h));
		return h.flags;
	}

private:
	struct Shard {
		uint64_t firstPosBits = 0;
		uint64_t lastPosBits = 0;
		uint32_t count = 0;
		uint64_t fileOffset = 0;
		uint32_t blobBytes = 0;
		bool owned = false;
		bool open = false;
		bool dirty = false;
		uint64_t lastUse = 0;
		// Cached 0.03 ms run fields: true when every note of the shard
		// has the same lane, type and duration. Computed lazily by
		// readRun (invalidated by addNote/removeNote), it lets a uniform
		// shard answer the skip with the position binary search alone.
		bool runFieldsValid = false;
		bool runUniform = false;
		uint32_t runLane = 0;
		uint32_t runType = 0;
		uint64_t runDur = 0;
		std::vector<uint8_t> blob;
		// One contiguous 24-byte note block. reserve() is called when the
		// shard opens, so an edit never reallocates until the 32769th note
		// (which splits). The whole vector is freed on close.
		std::vector<Note> notes;
	};

	struct Block {
		std::vector<Shard> shards;
		std::vector<uint64_t> fw;
		uint64_t total = 0;
		void rebuild() {
			std::vector<uint64_t> vals;
			vals.reserve(shards.size());
			total = 0;
			for (const Shard& s : shards) { vals.push_back(s.count); total += s.count; }
			fwBuild(fw, vals);
		}
	};

	const Shard* shardAt(size_t i) const {
		for (const Block& b : blocks_) {
			if (i < b.shards.size()) return &b.shards[i];
			i -= b.shards.size();
		}
		return nullptr;
	}
	const uint8_t* blobOf(const Shard& s) const {
		if (s.owned) return s.blob.data();
		if (s.fileOffset + s.blobBytes > map_.size()) return nullptr;
		return map_.data() + s.fileOffset;
	}
	uint64_t countShards() const {
		uint64_t n = 0;
		for (const Block& b : blocks_) n += b.shards.size();
		return n;
	}
	void rebuildBlockFw() {
		std::vector<uint64_t> totals;
		totals.reserve(blocks_.size());
		for (const Block& b : blocks_) totals.push_back(b.total);
		fwBuild(blockFw_, totals);
	}
	int64_t globalId(size_t bi, size_t si, size_t local) const {
		return (int64_t)fwPrefix(blockFw_, bi) + (int64_t)fwPrefix(blocks_[bi].fw, si) + (int64_t)local;
	}
	void addCount(size_t bi, size_t si, int64_t delta) {
		fwAdd(blocks_[bi].fw, si, delta);
		fwAdd(blockFw_, bi, delta);
		blocks_[bi].total = (uint64_t)((int64_t)blocks_[bi].total + delta);
		notes_ = (uint64_t)((int64_t)notes_ + delta);
	}
	bool locateId(int64_t id, size_t& bi, size_t& si, size_t& local) const {
		if (id < 0 || (uint64_t)id >= notes_ || blocks_.empty()) return false;
		bi = fwFind(blockFw_, (uint64_t)id);
		if (bi >= blocks_.size()) return false;
		uint64_t rem = (uint64_t)id - fwPrefix(blockFw_, bi);
		si = fwFind(blocks_[bi].fw, rem);
		if (si >= blocks_[bi].shards.size()) return false;
		rem -= fwPrefix(blocks_[bi].fw, si);
		if (rem >= blocks_[bi].shards[si].count) return false;
		local = (size_t)rem;
		return true;
	}
	bool locatePos(double pos, size_t& bi, size_t& si) const {
		if (blocks_.empty()) return false;
		// last block whose first shard's first position <= pos
		size_t lo = 0, hi = blocks_.size();
		while (lo < hi) {
			const size_t mid = (lo + hi) / 2;
			const Shard& s = blocks_[mid].shards.front();
			if (doubleOf(s.firstPosBits) <= pos) lo = mid + 1;
			else hi = mid;
		}
		bi = lo == 0 ? 0 : lo - 1;
		const Block& b = blocks_[bi];
		lo = 0; hi = b.shards.size();
		while (lo < hi) {
			const size_t mid = (lo + hi) / 2;
			if (doubleOf(b.shards[mid].firstPosBits) <= pos) lo = mid + 1;
			else hi = mid;
		}
		si = lo == 0 ? 0 : lo - 1;
		return true;
	}
	bool locateShardEndingAtOrAfter(double pos, size_t& bi, size_t& si) const {
		size_t lo = 0, hi = blocks_.size();
		while (lo < hi) {
			const size_t mid = (lo + hi) / 2;
			if (doubleOf(blocks_[mid].shards.back().lastPosBits) < pos) lo = mid + 1;
			else hi = mid;
		}
		if (lo >= blocks_.size()) return false;
		bi = lo;
		const Block& b = blocks_[bi];
		lo = 0; hi = b.shards.size();
		while (lo < hi) {
			const size_t mid = (lo + hi) / 2;
			if (doubleOf(b.shards[mid].lastPosBits) < pos) lo = mid + 1;
			else hi = mid;
		}
		if (lo >= b.shards.size()) return false;
		si = lo;
		return true;
	}
	bool locateShardEndingAfter(double pos, size_t& bi, size_t& si) const {
		size_t lo = 0, hi = blocks_.size();
		while (lo < hi) {
			const size_t mid = (lo + hi) / 2;
			if (doubleOf(blocks_[mid].shards.back().lastPosBits) <= pos) lo = mid + 1;
			else hi = mid;
		}
		if (lo >= blocks_.size()) return false;
		bi = lo;
		const Block& b = blocks_[bi];
		lo = 0; hi = b.shards.size();
		while (lo < hi) {
			const size_t mid = (lo + hi) / 2;
			if (doubleOf(b.shards[mid].lastPosBits) <= pos) lo = mid + 1;
			else hi = mid;
		}
		if (lo >= b.shards.size()) return false;
		si = lo;
		return true;
	}

	void touch(Shard& s) { s.lastUse = ++clock_; }

	// One lazily cached pass over the decoded shard; stops at the first
	// note whose lane, type or duration differs.
	static void cacheRunFields(Shard& s) {
		s.runFieldsValid = true;
		s.runUniform = true;
		if (s.count == 0) return;
		const Note& f = s.notes[0];
		s.runLane = laneOf(f);
		s.runType = typeOf(f);
		s.runDur = bitsOf(f.dur);
		for (size_t i = 1; i < s.count; ++i) {
			const Note& n = s.notes[i];
			if (laneOf(n) != s.runLane || typeOf(n) != s.runType || bitsOf(n.dur) != s.runDur) {
				s.runUniform = false;
				return;
			}
		}
	}

	void evict(size_t keepBi, size_t keepSi) {
		while (openBytes_ > openBudget_ || openShards_ > 512) {
			size_t bestBi = SIZE_MAX, bestSi = SIZE_MAX;
			uint64_t bestUse = UINT64_MAX;
			for (size_t bi = 0; bi < blocks_.size(); ++bi) {
				for (size_t si = 0; si < blocks_[bi].shards.size(); ++si) {
					Shard& s = blocks_[bi].shards[si];
					if (!s.open) continue;
					if (bi == keepBi && si == keepSi) continue;
					if (s.lastUse < bestUse) { bestUse = s.lastUse; bestBi = bi; bestSi = si; }
				}
			}
			if (bestBi == SIZE_MAX) break;
			closeShard(bestBi, bestSi);
		}
	}

	bool ensureOpen(size_t bi, size_t si) {
		Shard& s = blocks_[bi].shards[si];
		if (s.open) return true;
		const uint8_t* blob = blobOf(s);
		if (!blob || s.blobBytes < sizeof(ShardHeader)) return false;
		// Decode straight into the shard's one persistent block: the
		// codec resizes it, the reserved capacity makes that allocation
		// free, and no second 786 KiB copy is made.
		s.notes.clear();
		s.notes.reserve(kShardNotes);
		if (!decodeShard(blob, s.blobBytes, s.count, s.notes) || s.notes.size() != s.count) {
			std::vector<Note>().swap(s.notes);
			return false;
		}
		s.open = true;
		s.dirty = false;
		openShards_++;
		openBytes_ += s.notes.capacity() * sizeof(Note);
		s.lastUse = ++clock_;
		return true;
	}

	bool encodeOpen(size_t bi, size_t si) {
		Shard& s = blocks_[bi].shards[si];
		if (!s.open) return true;
		std::vector<uint8_t> blob = encodeShard(s.notes.data(), s.count);
		if (blob.empty()) return false;
		s.blob = std::move(blob);
		s.owned = true;
		s.blobBytes = (uint32_t)s.blob.size();
		s.dirty = false;
		return true;
	}

	void closeShard(size_t bi, size_t si) {
		Shard& s = blocks_[bi].shards[si];
		if (!s.open) return;
		if (s.dirty) encodeOpen(bi, si);
		openBytes_ -= s.notes.capacity() * sizeof(Note);
		std::vector<Note>().swap(s.notes);   // the decompressed block is gone
		s.open = false;
		openShards_--;
	}

	void split(size_t bi, size_t si) {
		Block& b = blocks_[bi];
		Shard& s = b.shards[si];
		const uint32_t n = s.count;
		const uint32_t left = n / 2;          // 16384
		const uint32_t right = n - left;
		const size_t oldCap = s.notes.capacity();
		std::vector<Note> a, c;
		a.reserve(kShardNotes);
		c.reserve(kShardNotes);
		a.assign(s.notes.begin(), s.notes.begin() + (long)left);
		c.assign(s.notes.begin() + (long)left, s.notes.end());
		Shard ns;
		ns.count = right;
		ns.open = true;
		ns.dirty = true;
		ns.owned = false;
		ns.notes = std::move(c);
		ns.firstPosBits = bitsOf(ns.notes[0].pos);
		ns.lastPosBits = bitsOf(ns.notes[right - 1].pos);
		s.notes = std::move(a);
		s.count = left;
		s.open = true;
		s.dirty = true;
		s.firstPosBits = bitsOf(s.notes[0].pos);
		s.lastPosBits = bitsOf(s.notes[left - 1].pos);
		openBytes_ += (s.notes.capacity() + ns.notes.capacity() - oldCap) * sizeof(Note);
		b.shards.insert(b.shards.begin() + (long)si + 1, std::move(ns));
		openShards_++;
		b.rebuild();
		rebuildBlockFw();
		if (b.shards.size() > kBlockShards) splitBlock(bi);
	}

	void splitBlock(size_t bi) {
		Block& b = blocks_[bi];
		Block nb;
		nb.shards.assign(std::make_move_iterator(b.shards.begin() + (long)(b.shards.size() / 2)),
						 std::make_move_iterator(b.shards.end()));
		b.shards.erase(b.shards.begin() + (long)(b.shards.size() / 2), b.shards.end());
		b.rebuild();
		nb.rebuild();
		blocks_.insert(blocks_.begin() + (long)bi + 1, std::move(nb));
		rebuildBlockFw();
	}

	void removeShard(size_t bi, size_t si) {
		Shard& s = blocks_[bi].shards[si];
		if (s.open) {
			if (s.dirty) encodeOpen(bi, si);
			openBytes_ -= s.notes.capacity() * sizeof(Note);
			std::vector<Note>().swap(s.notes);
			s.open = false;
			openShards_--;
		}
		notes_ -= s.count;
		blocks_[bi].shards.erase(blocks_[bi].shards.begin() + (long)si);
		if (blocks_[bi].shards.empty()) {
			blocks_.erase(blocks_.begin() + (long)bi);
			rebuildBlockFw();
		} else {
			blocks_[bi].rebuild();
			rebuildBlockFw();
		}
	}

	void rebalance(size_t bi, size_t si) {
		Block& b = blocks_[bi];
		if (b.shards.size() < 2) return;
		// Prefer merging with the next shard, then the previous.
		if (si + 1 < b.shards.size()) {
			Shard& a = b.shards[si];
			Shard& c = b.shards[si + 1];
			if ((uint64_t)a.count + c.count <= kShardNotes) {
				if (!ensureOpen(bi, si + 1)) return;
				const uint32_t n = a.count + c.count;
				const size_t aCap = a.notes.capacity();
				const size_t cCap = c.notes.capacity();
				std::vector<Note> m;
				m.reserve(kShardNotes);
				m.insert(m.end(), a.notes.begin(), a.notes.end());
				m.insert(m.end(), c.notes.begin(), c.notes.end());
				a.notes = std::move(m);
				openBytes_ += (a.notes.capacity() - aCap) * sizeof(Note);
				a.count = n;
				a.lastPosBits = bitsOf(a.notes[n - 1].pos);
				a.dirty = true;
				// remove the tail shard without touching notes_ (the merge
				// does not change the total).
				if (c.open) {
					openBytes_ -= cCap * sizeof(Note);
					std::vector<Note>().swap(c.notes);
					c.open = false;
					openShards_--;
				}
				b.shards.erase(b.shards.begin() + (long)si + 1);
				b.rebuild();
				rebuildBlockFw();
				return;
			}
		}
		if (si > 0) {
			Shard& a = b.shards[si - 1];
			Shard& c = b.shards[si];
			if ((uint64_t)a.count + c.count <= kShardNotes) {
				if (!ensureOpen(bi, si - 1)) return;
				const uint32_t n = a.count + c.count;
				const size_t aCap = a.notes.capacity();
				const size_t cCap = c.notes.capacity();
				std::vector<Note> m;
				m.reserve(kShardNotes);
				m.insert(m.end(), a.notes.begin(), a.notes.end());
				m.insert(m.end(), c.notes.begin(), c.notes.end());
				a.notes = std::move(m);
				openBytes_ += (a.notes.capacity() - aCap) * sizeof(Note);
				a.count = n;
				a.lastPosBits = bitsOf(a.notes[n - 1].pos);
				a.dirty = true;
				if (c.open) {
					openBytes_ -= cCap * sizeof(Note);
					std::vector<Note>().swap(c.notes);
					c.open = false;
					openShards_--;
				}
				b.shards.erase(b.shards.begin() + (long)si);
				b.rebuild();
				rebuildBlockFw();
			}
		}
	}

	std::string path_;
	MappedFile map_;
	std::vector<Block> blocks_;
	std::vector<uint64_t> blockFw_;
	uint64_t notes_ = 0;
	uint64_t clock_ = 0;
	size_t openBytes_ = 0;
	size_t openShards_ = 0;
	size_t openBudget_ = kDefaultOpenBytes;
};

} // namespace fvc6

#endif // FVC6_H
