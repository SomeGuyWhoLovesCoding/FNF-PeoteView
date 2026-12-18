// Benchmark decode paths for a billion-note FVC6 spam monster.
//
// Usage:
//   benchmark_billion_monster [chart-monster.fvc] [--meta|--stream|--stream-chunk N|--soa-chunk N|--decodefile|--profile|--verify|--seek N|--store|--encode|--all]
//
// --meta        print parsed file and shard-plane metadata
// --stream      streaming full-file decode with decodeFileStream()
// --stream-chunk chunked streaming decode with a rolling Note buffer
// --soa-chunk   chunked streaming decode converted to a flat SoA block and
//               consumed with the contiguous idx/type/lane predictor loop
// --decodefile  decode all notes into one vector with decodeFile()
// --profile     time each plane stage and the fused full-shard decode on one shard
// --verify      compare decodeFileStream() output bit-for-bit against an
//               independent reference built from the low-level decoders
// --seek        run N random one-second seeks with decodeFileShardAtTime; the first
//               call is a fresh-process cold seek and all calls are reported
// --store       time chart-store load, reads, queries, range, editor open, destroy
// --encode      time encode stages and encodeFileShard on the middle shard
// --all         run every path in one process with decodeFile() last
// Run --decodefile and --stream in separate processes to measure their memory.

#define CHART_FILE_TEST
#define CHART_FILE_NO_TRANSPILER
#include "../../src/underlying/data/chart/chart_file_core.cpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <new>
#include <random>
#include <string>
#include <vector>

#ifdef _WIN32
#include <psapi.h>
#include <windows.h>
#endif

namespace {

using fvc6::Note;

struct Mem {
	uint64_t working = 0;
	uint64_t peakWorking = 0;
	uint64_t commit = 0;
	uint64_t peakCommit = 0;
};

static Mem readMem() {
	Mem m;
#ifdef _WIN32
	PROCESS_MEMORY_COUNTERS_EX pmc{};
	if (GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*)&pmc, sizeof(pmc))) {
		m.working = (uint64_t)pmc.WorkingSetSize;
		m.peakWorking = (uint64_t)pmc.PeakWorkingSetSize;
		m.commit = (uint64_t)pmc.PagefileUsage;
		m.peakCommit = (uint64_t)pmc.PeakPagefileUsage;
	}
#endif
	return m;
}

static double mb(uint64_t bytes) { return (double)bytes / (1024.0 * 1024.0); }
static double gb(uint64_t bytes) { return (double)bytes / (1000.0 * 1000.0 * 1000.0); }

static double secondsNow() {
	using clock = std::chrono::steady_clock;
	static const clock::time_point start = clock::now();
	return std::chrono::duration<double>(clock::now() - start).count();
}

static double cpuSeconds() {
#ifdef _WIN32
	FILETIME c, e, k, u;
	if (GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u)) {
		auto toSec = [](const FILETIME& ft) {
			uint64_t v = ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
			return (double)v * 1e-7;
		};
		return toSec(k) + toSec(u);
	}
#endif
	return 0.0;
}

static bool buildRecordFromDir(const fvc6::ParsedFile& pf, const uint8_t* data, uint32_t i,
							   fvc6::ParsedFileShardRecord& rec) {
	return fvc6::fileShardRecordFromDir(pf, data, i, rec);
}

static void printMeta(const fvc6::ParsedFile& pf) {
	const fvc6::FileHeader& h = pf.hdr;
	std::printf("fileBytes=%llu noteCount=%llu shards=%u seeks=%zu baseSecond=%lld\n",
		(unsigned long long)h.fileBytes, (unsigned long long)h.noteCount, h.shardCount,
		pf.seekOffsets.size(), (long long)pf.seekBaseSecond);
	std::printf("globalDurCount=%zu\n", pf.globalDurBits.size());
	struct Sig {
		uint8_t flags, constMask;
		int16_t scale;
		size_t shards;
		uint64_t notes, pos, dur, idx, lane, type, rec;
		uint64_t minNotes, maxNotes;
	};
	std::map<uint64_t, Sig> sigs;
	for (uint32_t i = 0; i < h.shardCount; ++i) {
		const fvc6::DirEntry& e = pf.dir[i];
		const uint64_t key = ((uint64_t)e.flags << 24) | ((uint64_t)e.constMask << 16)
			| (uint16_t)e.scaleExp;
		auto it = sigs.find(key);
		if (it == sigs.end()) {
			Sig s{};
			s.flags = e.flags;
			s.constMask = e.constMask;
			s.scale = e.scaleExp;
			s.shards = 0;
			s.notes = s.pos = s.dur = s.idx = s.lane = s.type = s.rec = 0;
			s.minNotes = e.noteCount;
			s.maxNotes = e.noteCount;
			it = sigs.emplace(key, s).first;
		}
		Sig& s = it->second;
		++s.shards;
		s.notes += e.noteCount;
		s.pos += e.posBytes;
		s.dur += e.durBytes;
		s.idx += e.idxBytes;
		s.lane += e.laneBytes;
		s.type += e.typeBytes;
		s.rec += e.compressedBytes;
		s.minNotes = std::min(s.minNotes, e.noteCount);
		s.maxNotes = std::max(s.maxNotes, e.noteCount);
	}
	int si = 0;
	for (const auto& kv : sigs) {
		const Sig& s = kv.second;
		std::printf("sig%d: shards=%zu notes=%llu range=%llu..%llu flags=0x%02X constMask=0x%02X scale=%d "
			"bytes(pos=%llu dur=%llu idx=%llu lane=%llu type=%llu rec=%llu)\n",
			si++, s.shards, (unsigned long long)s.notes,
			(unsigned long long)s.minNotes, (unsigned long long)s.maxNotes,
			s.flags, s.constMask, s.scale,
			(unsigned long long)s.pos, (unsigned long long)s.dur, (unsigned long long)s.idx,
			(unsigned long long)s.lane, (unsigned long long)s.type, (unsigned long long)s.rec);
	}
	for (uint32_t i = 0; i < h.shardCount; ++i) {
		const fvc6::DirEntry& e = pf.dir[i];
		if (i == 0 || i == h.shardCount / 2 || i + 1 == h.shardCount) {
			std::printf("shard[%u]: offset=%llu bytes=%llu notes=%llu flags=0x%02X const=0x%02X scale=%d "
				"planeBytes=%llu/%llu/%llu/%llu/%llu\n",
				i, (unsigned long long)e.dataOffset, (unsigned long long)e.compressedBytes,
				(unsigned long long)e.noteCount,
				e.flags, e.constMask, e.scaleExp,
				(unsigned long long)e.posBytes, (unsigned long long)e.durBytes,
				(unsigned long long)e.idxBytes, (unsigned long long)e.laneBytes,
				(unsigned long long)e.typeBytes);
		}
	}
}

static int runDecodeFile(const uint8_t* data, size_t size) {
	Mem base = readMem();
	const double wallStart = secondsNow();
	const double cpuStart = cpuSeconds();
	bool ok = false;
	const char* fail = "none";
	uint64_t bytes = 0;
	uint64_t notes = 0;
	try {
		std::vector<Note> all;
		ok = fvc6::decodeFile(data, size, all);
		bytes = (uint64_t)all.capacity() * sizeof(Note);
		notes = (uint64_t)all.size();
		fail = ok ? "none" : "decode returned false";
	} catch (const std::bad_alloc&) {
		fail = "std::bad_alloc";
	} catch (...) {
		fail = "exception";
	}
	const double wallSec = secondsNow() - wallStart;
	const double cpuSec = cpuSeconds() - cpuStart;
	Mem end = readMem();
	std::printf("decodeFile: ok=%s fail=%s notes=%llu wall=%.6f s cpu=%.6f s notes/s=%.0f "
		"vectorBytes=%llu (%.2f GB)\n",
		ok ? "yes" : "no", fail, (unsigned long long)notes, wallSec, cpuSec,
		wallSec > 0 ? (double)notes / wallSec : 0.0,
		(unsigned long long)bytes, gb(bytes));
	std::printf("memory: baselineWorking=%.1f MiB peakWorking=%.1f MiB baselineCommit=%.1f MiB "
		"peakCommit=%.1f MiB endWorking=%.1f MiB\n",
		mb(base.working), mb(std::max(end.peakWorking, base.working)),
		mb(base.commit), mb(std::max(end.peakCommit, base.commit)), mb(end.working));
	return ok ? 0 : 1;
}

struct StreamCtx {
	uint64_t totalNotes = 0;
	uint64_t maxShardNotes = 0;
	uint64_t check = 0;
	uint32_t nextShard = 0;
	bool ok = true;
};

static bool streamVisit(const Note* notes, size_t count, uint32_t shardIndex, void* user) {
	StreamCtx& c = *(StreamCtx*)user;
	if (shardIndex != c.nextShard || count == 0) {
		c.ok = false;
		return false;
	}
	++c.nextShard;
	c.totalNotes += count;
	c.maxShardNotes = std::max<uint64_t>(c.maxShardNotes, count);
	c.check ^= fvc6::bitsOf(notes[0].pos) ^ fvc6::bitsOf(notes[count - 1].pos)
		^ (uint64_t)notes[count / 2].idx;
	return true;
}

static int runStream(const uint8_t* data, size_t size) {
	Mem base = readMem();
	StreamCtx ctx;
	uint64_t outNotes = 0;
	uint32_t outShards = 0;
	const double wallStart = secondsNow();
	const double cpuStart = cpuSeconds();
	bool streamOk = false;
	try {
		streamOk = fvc6::decodeFileStream(data, size, streamVisit, &ctx, &outNotes, &outShards);
	} catch (const std::bad_alloc&) {
		streamOk = false;
	} catch (...) {
		streamOk = false;
	}
	const double wallSec = secondsNow() - wallStart;
	const double cpuSec = cpuSeconds() - cpuStart;
	Mem end = readMem();
	if (streamOk && (!ctx.ok || outNotes != ctx.totalNotes)) streamOk = false;
	const uint64_t notes = ctx.totalNotes;
	std::printf("streamFull: ok=%s api=decodeFileStream shards=%u notes=%llu outNotes=%llu "
		"maxShardNotes=%llu wall=%.6f s cpu=%.6f s notes/s=%.0f outGB/s=%.2f check=0x%016llX\n",
		streamOk ? "yes" : "no", outShards, (unsigned long long)notes,
		(unsigned long long)outNotes, (unsigned long long)ctx.maxShardNotes, wallSec, cpuSec,
		wallSec > 0 ? (double)notes / wallSec : 0.0,
		wallSec > 0 ? gb(notes * sizeof(Note)) / wallSec : 0.0,
		(unsigned long long)ctx.check);
	std::printf("memory: baselineWorking=%.1f MiB peakWorking=%.1f MiB baselineCommit=%.1f MiB "
		"peakCommit=%.1f MiB endWorking=%.1f MiB\n",
		mb(base.working), mb(std::max(end.peakWorking, base.working)),
		mb(base.commit), mb(std::max(end.peakCommit, base.commit)), mb(end.working));
	return streamOk ? 0 : 1;
}

struct ChunkStreamCtx {
	const fvc6::ParsedFile* pf = nullptr;
	uint32_t nextShard = 0;
	uint64_t shardSeen = 0;
	uint64_t firstPosBits = 0;
	uint64_t lastPosBits = 0;
	uint64_t midIdx = 0;
	bool hasMid = false;
	uint64_t totalNotes = 0;
	uint64_t chunks = 0;
	uint64_t maxChunkNotes = 0;
	uint64_t check = 0;
	bool ok = true;
};

static bool chunkVisit(const Note* notes, size_t count, uint32_t shardIndex,
		uint64_t shardNoteOffset, uint64_t fileNoteOffset, void* user) {
	ChunkStreamCtx& c = *(ChunkStreamCtx*)user;
	if (!c.pf || !notes || count == 0 || shardIndex != c.nextShard
			|| shardIndex >= c.pf->dirOwned.size()
			|| shardNoteOffset != c.shardSeen
			|| fileNoteOffset != c.totalNotes) {
		c.ok = false;
		return false;
	}
	const uint64_t shardNotes = c.pf->dirOwned[shardIndex].noteCount;
	if (shardNoteOffset > shardNotes || count > shardNotes - shardNoteOffset) {
		c.ok = false;
		return false;
	}
	if (shardNoteOffset == 0) c.firstPosBits = fvc6::bitsOf(notes[0].pos);
	const uint64_t mid = shardNotes / 2;
	if (!c.hasMid && mid >= shardNoteOffset && mid < shardNoteOffset + count) {
		c.midIdx = (uint64_t)notes[mid - shardNoteOffset].idx;
		c.hasMid = true;
	}
	if (shardNoteOffset + count == shardNotes) {
		c.lastPosBits = fvc6::bitsOf(notes[count - 1].pos);
		if (!c.hasMid) {
			c.ok = false;
			return false;
		}
		c.check ^= c.firstPosBits ^ c.lastPosBits ^ c.midIdx;
		c.hasMid = false;
		c.shardSeen = 0;
		++c.nextShard;
	} else {
		c.shardSeen += count;
	}
	c.totalNotes += count;
	++c.chunks;
	if (count > c.maxChunkNotes) c.maxChunkNotes = count;
	return true;
}

static int runStreamChunk(const uint8_t* data, size_t size, size_t chunkNotes) {
	fvc6::ParsedFile pf;
	if (!fvc6::parseFile(data, size, pf)) {
		std::printf("streamChunk: parseFile failed\n");
		return 1;
	}
	Mem base = readMem();
	ChunkStreamCtx ctx;
	ctx.pf = &pf;
	uint64_t outNotes = 0;
	uint32_t outShards = 0;
	const double wallStart = secondsNow();
	const double cpuStart = cpuSeconds();
	bool ok = false;
	try {
		ok = fvc6::decodeFileStreamChunked(data, size, chunkVisit, &ctx, chunkNotes, &outNotes, &outShards);
	} catch (...) {
		ok = false;
	}
	const double wallSec = secondsNow() - wallStart;
	const double cpuSec = cpuSeconds() - cpuStart;
	Mem end = readMem();
	if (ok && (!ctx.ok || outNotes != ctx.totalNotes || outNotes != pf.hdr.noteCount
			|| outShards != pf.hdr.shardCount || ctx.nextShard != pf.hdr.shardCount)) ok = false;
	const uint64_t notes = ctx.totalNotes;
	std::printf("streamChunk: ok=%s api=decodeFileStreamChunked chunkNotes=%llu chunks=%llu "
		"shards=%u notes=%llu maxChunkNotes=%llu wall=%.6f s cpu=%.6f s notes/s=%.0f "
		"outGB/s=%.2f check=0x%016llX\n",
		ok ? "yes" : "no", (unsigned long long)chunkNotes,
		(unsigned long long)ctx.chunks, outShards, (unsigned long long)notes,
		(unsigned long long)ctx.maxChunkNotes, wallSec, cpuSec,
		wallSec > 0 ? (double)notes / wallSec : 0.0,
		wallSec > 0 ? gb(notes * sizeof(Note)) / wallSec : 0.0,
		(unsigned long long)ctx.check);
	std::printf("memory: baselineWorking=%.1f MiB peakWorking=%.1f MiB baselineCommit=%.1f MiB "
		"peakCommit=%.1f MiB endWorking=%.1f MiB\n",
		mb(base.working), mb(std::max(end.peakWorking, base.working)),
		mb(base.commit), mb(std::max(end.peakCommit, base.commit)), mb(end.working));
	return ok ? 0 : 1;
}

struct SoaStreamCtx {
	const fvc6::ParsedFile* pf = nullptr;
	bool includeDuration = true;
	uint32_t nextShard = 0;
	uint64_t shardSeen = 0;
	uint64_t firstPosBits = 0;
	uint64_t lastPosBits = 0;
	uint64_t midIdx = 0;
	bool hasMid = false;
	uint64_t totalNotes = 0;
	uint64_t chunks = 0;
	uint64_t maxChunkNotes = 0;
	uint64_t totalBlockBytes = 0;
	uint64_t maxBlockBytes = 0;
	uint64_t check = 0;
	uint64_t hits = 0;
	uint64_t misses = 0;
	uint64_t loopHash = 0;
	bool seeded = false;
	int predIdx = 0;
	int predType = 0;
	int predLane = 0;
	int64_t predKind = 0;
	int pIdx0 = 0, pIdx1 = 0, pIdx2 = 0, pIdx3 = 0;
	int pType0 = 0, pType1 = 0, pType2 = 0, pType3 = 0;
	int pLane0 = 0, pLane1 = 0, pLane2 = 0, pLane3 = 0;
	int64_t pKind0 = 0, pKind1 = 0, pKind2 = 0, pKind3 = 0;
	int ri = 0;
	int ringIdx[4] = { 0, 0, 0, 0 };
	int ringType[4] = { 0, 0, 0, 0 };
	int ringLane[4] = { 0, 0, 0, 0 };
	int64_t ringKind[4] = { 0, 0, 0, 0 };
	bool ok = true;
	double validateSec = 0.0;
	uint64_t validateCalls = 0;
};

static int64_t packSoaKind(int64_t idx, int64_t type, int64_t lane) {
	return (idx << 32) | ((type & 0xFFFFFF) << 8) | (lane & 0xFF);
}

static bool soaChunkVisit(const NoteSoaHeader* h, const uint8_t* block, void* user) {
	SoaStreamCtx& c = *(SoaStreamCtx*)user;
	const double tv0 = secondsNow();
	++c.validateCalls;
	if (!c.pf || !h || !block || h->noteCount == 0 || c.nextShard >= c.pf->dirOwned.size()) {
		c.ok = false;
		return false;
	}
	const uint64_t n = h->noteCount;
	const uint64_t shardNotes = c.pf->dirOwned[c.nextShard].noteCount;
	if (std::memcmp(h->magic, kNoteSoaMagic, sizeof(h->magic)) != 0
			|| h->reserved != 0 || h->startNote != c.totalNotes
			|| h->dirStart != sizeof(NoteSoaHeader)
			|| (h->orderStart & 7u) != 0 || (h->dataStart & 7u) != 0
			|| h->dataStart > h->blockBytes || c.shardSeen + n > shardNotes) {
		c.ok = false;
		return false;
	}
	const uint64_t idxCount = h->packedCounts >> 32;
	const uint64_t typeCount = (h->packedCounts >> 8) & 0xFFFFFFu;
	const uint64_t laneCount = h->packedCounts & 0xFFu;
	const uint64_t pairBytes = (idxCount + typeCount + laneCount) * 16u;
	const uint64_t orderBytes = h->orderBits ? (n * h->orderBits + 7u) / 8u : 0u;
	if (idxCount == 0 || typeCount == 0 || laneCount == 0 || idxCount > n
			|| h->orderBits > 32u || h->orderStart < h->dirStart + pairBytes
			|| h->dataStart < h->orderStart + orderBytes) {
		c.ok = false;
		return false;
	}
	const uint64_t* dir = reinterpret_cast<const uint64_t*>(block + h->dirStart);
	const uint64_t* elems = reinterpret_cast<const uint64_t*>(block);
	const uint8_t* ob = reinterpret_cast<const uint8_t*>(block + h->orderStart);
	const double* const bd = reinterpret_cast<const double*>(block);
	const uint64_t totalElems = h->blockBytes / 8u;
	struct LeafCur {
		const double* p;
		const double* limit;
		double pos;
		double dur;
		uint32_t rel;
		uint32_t idx;
		int64_t kind;
		uint64_t orderBase;
		uint64_t done;
		uint64_t remain;
		uint64_t nextStart;
	};
	const bool hasOrder = h->orderBits != 0;
	const uint32_t orderBits = h->orderBits;
	const bool includeDuration = c.includeDuration;
	std::vector<LeafCur> cur((size_t)idxCount);
	auto readNote = [&](LeafCur& lc) -> bool {
		if (lc.p >= lc.limit) return false;
		const double raw = *lc.p++;
		const bool hasDur = (fvc6::bitsOf(raw) >> 63) != 0;
		double pos = hasDur ? -raw : raw;
		double dur = 0.0;
		if (hasDur) {
			if (lc.p >= lc.limit) return false;
			const double rd = *lc.p++;
			if ((fvc6::bitsOf(rd) >> 63) != 0) { pos = -pos; dur = -rd; }
			else dur = rd;
		}
		if (!includeDuration && dur != 0.0) return false;
		lc.pos = pos;
		lc.dur = dur;
		return true;
	};
	uint64_t elemCursor = h->dataStart / 8u;
	uint64_t orderBase = 0;
	for (uint64_t j = 0; j < idxCount; ++j) {
		const uint64_t se = dir[j * 2];
		const uint64_t len = dir[j * 2 + 1];
		if (se != elemCursor || len == 0) { c.ok = false; return false; }
		LeafCur& lc = cur[(size_t)j];
		const uint64_t kw = noteSoaElemU64(block, se);
		lc.p = bd + se + 1u;
		lc.remain = len;
		lc.done = 0;
		lc.orderBase = orderBase;
		lc.idx = (uint32_t)(kw >> 32);
		lc.kind = packSoaKind((int64_t)lc.idx, (int64_t)((kw >> 8) & 0xFFFFFFu), (int64_t)(kw & 0xFFu));
		lc.nextStart = (j + 1u < idxCount) ? dir[(j + 1u) * 2] : totalElems;
		if (lc.nextStart < se + 1u + len || lc.nextStart > totalElems) { c.ok = false; return false; }
		lc.limit = bd + lc.nextStart;
		elemCursor = lc.nextStart;
		orderBase += len;
	}
	if (elemCursor != totalElems || orderBase != n) { c.ok = false; return false; }
	uint64_t leaf = 0;
	for (uint64_t t = 0; t < typeCount; ++t) {
		const uint64_t se = dir[(idxCount + t) * 2];
		const uint64_t len = dir[(idxCount + t) * 2 + 1];
		if (leaf >= idxCount) { c.ok = false; return false; }
		const uint64_t kw = noteSoaElemU64(block, dir[leaf * 2]);
		const uint32_t ty = (uint32_t)((kw >> 8) & 0xFFFFFFu);
		const uint32_t la = (uint32_t)(kw & 0xFFu);
		if (se != dir[leaf * 2]) { c.ok = false; return false; }
		uint64_t sum = 0;
		while (leaf < idxCount) {
			const uint64_t kw2 = noteSoaElemU64(block, dir[leaf * 2]);
			if ((uint32_t)((kw2 >> 8) & 0xFFFFFFu) != ty || (uint32_t)(kw2 & 0xFFu) != la) break;
			sum += dir[leaf * 2 + 1];
			++leaf;
		}
		if (sum != len) { c.ok = false; return false; }
	}
	if (leaf != idxCount) { c.ok = false; return false; }
	leaf = 0;
	for (uint64_t l = 0; l < laneCount; ++l) {
		const uint64_t se = dir[(idxCount + typeCount + l) * 2];
		const uint64_t len = dir[(idxCount + typeCount + l) * 2 + 1];
		if (leaf >= idxCount) { c.ok = false; return false; }
		const uint64_t kw = noteSoaElemU64(block, dir[leaf * 2]);
		const uint32_t la = (uint32_t)(kw & 0xFFu);
		if (se != dir[leaf * 2]) { c.ok = false; return false; }
		uint64_t sum = 0;
		while (leaf < idxCount) {
			const uint64_t kw2 = noteSoaElemU64(block, dir[leaf * 2]);
			if ((uint32_t)(kw2 & 0xFFu) != la) break;
			sum += dir[leaf * 2 + 1];
			++leaf;
		}
		if (sum != len) { c.ok = false; return false; }
	}
	if (leaf != idxCount) { c.ok = false; return false; }
	(void)elems;
	int P = 1;
	while ((uint64_t)P < idxCount) P <<= 1;
	std::vector<int> tree((size_t)(2 * P), -1);
	for (uint64_t j = 0; j < idxCount; ++j) tree[(size_t)(P + (int)j)] = (int)j;
	const size_t B = (size_t)std::max(4, std::min(2048, 16384 / (int)std::max<uint64_t>(1, idxCount)));
	struct BufItem { double pos, dur; uint32_t rel; };
	std::vector<BufItem> bufs((size_t)idxCount * B);
	std::vector<size_t> bHead((size_t)idxCount, 0), bCount((size_t)idxCount, 0);
	std::vector<double> curPos((size_t)idxCount, 0.0), curDur((size_t)idxCount, 0.0);
	std::vector<uint32_t> curRel((size_t)idxCount, 0);
	auto refill = [&](uint64_t j) -> bool {
		LeafCur& lc = cur[(size_t)j];
		size_t cnt = 0;
		BufItem* dst = bufs.data() + (size_t)j * B;
		while (cnt < B && lc.remain > 0) {
			if (!readNote(lc)) return false;
			const uint32_t rel = hasOrder ? noteSoaReadBits(ob, lc.orderBase + lc.done, orderBits) : 0u;
			dst[cnt].pos = lc.pos;
			dst[cnt].dur = lc.dur;
			dst[cnt].rel = rel;
			++cnt;
			++lc.done;
			--lc.remain;
		}
		bHead[(size_t)j] = 0;
		bCount[(size_t)j] = cnt;
		if (cnt == 0) return true;
		curPos[(size_t)j] = dst[0].pos;
		curDur[(size_t)j] = dst[0].dur;
		curRel[(size_t)j] = dst[0].rel;
		return true;
	};
	for (uint64_t j = 0; j < idxCount; ++j) {
		if (!refill(j) || bCount[(size_t)j] == 0) { c.ok = false; return false; }
	}
	auto better = [&](int a, int b) -> int {
		if (a < 0) return b;
		if (b < 0) return a;
		const double pa = curPos[(size_t)a], pb = curPos[(size_t)b];
		if (pa < pb) return a;
		if (pb < pa) return b;
		if (hasOrder) return curRel[(size_t)a] < curRel[(size_t)b] ? a : b;
		return a;
	};
	for (int node = P - 1; node >= 1; --node)
		tree[(size_t)node] = better(tree[(size_t)(node * 2)], tree[(size_t)(node * 2 + 1)]);
	const uint64_t shardSeenStart = c.shardSeen;
	const uint64_t mid = shardNotes / 2u;
	const int64_t midLocal = (!c.hasMid && mid >= shardSeenStart && mid < shardSeenStart + n)
		? (int64_t)(mid - shardSeenStart) : -1;
	uint32_t midIdx = 0;
	if (tree[1] < 0) { c.ok = false; return false; }
	double firstPos = curPos[(size_t)tree[1]], lastPos = 0.0;
	int ri = c.ri;
	int64_t predKind = c.predKind;
	int64_t rKind[4];
	for (int r = 0; r < 4; ++r) rKind[r] = c.ringKind[r];
	bool seeded = c.seeded;
	uint64_t loopHash = c.loopHash, hits = c.hits, misses = c.misses;
	for (uint64_t k = 0; k < n; ++k) {
		const int best = tree[1];
		if (best < 0) { c.ok = false; return false; }
		LeafCur& lc = cur[(size_t)best];
		const double pos = curPos[(size_t)best];
		const double dur = curDur[(size_t)best];
		const int64_t kind = lc.kind;
		if (kind == predKind) ++hits;
		else ++misses;
		loopHash = (loopHash ^ fvc6::bitsOf(pos) ^ fvc6::bitsOf(dur) ^ (uint64_t)kind) * 1099511628211ull;
		lastPos = pos;
		if (!seeded) {
			predKind = kind;
			for (int r = 0; r < 4; ++r) rKind[r] = kind;
			seeded = true;
		}
		rKind[ri] = kind;
		ri = (ri + 1) & 3;
		predKind = rKind[ri];
		if (midLocal >= 0 && k == (uint64_t)midLocal) midIdx = lc.idx;
		size_t hi = ++bHead[(size_t)best];
		if (hi < bCount[(size_t)best]) {
			const BufItem& it = bufs[(size_t)best * B + hi];
			curPos[(size_t)best] = it.pos;
			curDur[(size_t)best] = it.dur;
			curRel[(size_t)best] = it.rel;
			tree[(size_t)(P + best)] = best;
		} else if (lc.remain > 0) {
			if (!refill((uint64_t)best)) { c.ok = false; return false; }
			tree[(size_t)(P + best)] = bCount[(size_t)best] > 0 ? best : -1;
		} else {
			tree[(size_t)(P + best)] = -1;
		}
		for (int node = (P + best) >> 1; node >= 1; node >>= 1)
			tree[(size_t)node] = better(tree[(size_t)(node * 2)], tree[(size_t)(node * 2 + 1)]);
	}
	c.ri = ri;
	c.predKind = predKind;
	for (int r = 0; r < 4; ++r) c.ringKind[r] = rKind[r];
	c.seeded = seeded;
	c.loopHash = loopHash; c.hits = hits; c.misses = misses;
	for (uint64_t j = 0; j < idxCount; ++j) {
		if (cur[(size_t)j].remain != 0 || cur[(size_t)j].p != cur[(size_t)j].limit) { c.ok = false; return false; }
	}
	if (shardSeenStart == 0) c.firstPosBits = fvc6::bitsOf(firstPos);
	if (midLocal >= 0) {
		c.midIdx = midIdx;
		c.hasMid = true;
	}
	if (shardSeenStart + n == shardNotes) {
		c.lastPosBits = fvc6::bitsOf(lastPos);
		if (!c.hasMid) { c.ok = false; return false; }
		c.check ^= c.firstPosBits ^ c.lastPosBits ^ c.midIdx;
		c.hasMid = false;
		c.shardSeen = 0;
		++c.nextShard;
	} else {
		c.shardSeen = shardSeenStart + n;
	}
	c.totalNotes += n;
	c.totalBlockBytes += h->blockBytes;
	if (h->blockBytes > c.maxBlockBytes) c.maxBlockBytes = h->blockBytes;
	++c.chunks;
	if (n > c.maxChunkNotes) c.maxChunkNotes = n;
	c.validateSec += secondsNow() - tv0;
	return c.ok;
}

static int runSoaChunk(const uint8_t* data, size_t size, size_t chunkNotes) {
	fvc6::ParsedFile pf;
	if (!fvc6::parseFile(data, size, pf)) {
		std::printf("streamSoaChunk: parseFile failed\n");
		return 1;
	}
	Mem base = readMem();
	SoaStreamCtx ctx;
	ctx.pf = &pf;
	ctx.includeDuration = true;
	uint64_t outNotes = 0;
	uint32_t outShards = 0;
	const double wallStart = secondsNow();
	const double cpuStart = cpuSeconds();
	bool ok = false;
	try {
		ok = fvc6::decodeFileStreamSoaChunked(data, size, soaChunkVisit, &ctx, chunkNotes,
			ctx.includeDuration, &outNotes, &outShards);
	} catch (...) {
		ok = false;
	}
	const double wallSec = secondsNow() - wallStart;
	const double cpuSec = cpuSeconds() - cpuStart;
	Mem end = readMem();
	if (ok && (!ctx.ok || outNotes != ctx.totalNotes || outNotes != pf.hdr.noteCount
			|| outShards != pf.hdr.shardCount || ctx.nextShard != pf.hdr.shardCount)) ok = false;
	const uint64_t notes = ctx.totalNotes;
	const uint64_t predTotal = ctx.hits + ctx.misses;
	std::printf("streamSoaChunk: ok=%s api=decodeFileStreamSoaChunked chunkNotes=%llu chunks=%llu "
		"shards=%u notes=%llu maxChunkNotes=%llu wall=%.6f s cpu=%.6f s notes/s=%.0f "
		"predHits=%llu predMisses=%llu predHitRate=%.4f loopHash=0x%016llX check=0x%016llX "
		"blockBytesTotal=%llu maxBlockBytes=%llu avgBlockBytesPerNote=%.3f\n",
		ok ? "yes" : "no", (unsigned long long)chunkNotes, (unsigned long long)ctx.chunks,
		outShards, (unsigned long long)notes, (unsigned long long)ctx.maxChunkNotes,
		wallSec, cpuSec, wallSec > 0 ? (double)notes / wallSec : 0.0,
		(unsigned long long)ctx.hits, (unsigned long long)ctx.misses,
		predTotal ? (double)ctx.hits / (double)predTotal : 0.0,
		(unsigned long long)ctx.loopHash, (unsigned long long)ctx.check,
		(unsigned long long)ctx.totalBlockBytes, (unsigned long long)ctx.maxBlockBytes,
		notes > 0 ? (double)ctx.totalBlockBytes / (double)notes : 0.0);
	std::printf("phase: validate=%.3f s buildPlusDecode=%.3f s calls=%llu\n", ctx.validateSec, wallSec - ctx.validateSec, (unsigned long long)ctx.validateCalls);
	std::printf("memory: baselineWorking=%.1f MiB peakWorking=%.1f MiB baselineCommit=%.1f MiB "
		"peakCommit=%.1f MiB endWorking=%.1f MiB\n",
		mb(base.working), mb(std::max(end.peakWorking, base.working)),
		mb(base.commit), mb(std::max(end.peakCommit, base.commit)), mb(end.working));
	return ok ? 0 : 1;
}

static double medianOf(std::vector<double> v) {
	std::sort(v.begin(), v.end());
	return v[v.size() / 2];
}

static int runProfile(const uint8_t* data, size_t size) {
	fvc6::ParsedFile pf;
	if (!fvc6::parseFile(data, size, pf) || pf.hdr.shardCount == 0) return 1;
	const uint32_t si = pf.hdr.shardCount / 2;
	const fvc6::DirEntry& e = pf.dir[si];
	fvc6::ParsedFileShardRecord rec;
	if (!buildRecordFromDir(pf, data, si, rec)) return 1;
	if (e.noteCount > (uint64_t)(SIZE_MAX / sizeof(Note))) return 1;
	const size_t n = (size_t)e.noteCount;
	const size_t metaBytes = fvc6::constMetaBytes(e.constMask);
	const uint8_t* body = rec.body;
	const uint8_t* ps = body + metaBytes;
	const uint8_t* ds = ps + e.posBytes;
	const uint8_t* is = ds + e.durBytes;
	const uint8_t* ls = is + e.idxBytes;
	const uint64_t* gdur = pf.globalDurBits.empty() ? nullptr : pf.globalDurBits.data();
	const double basePos = fvc6::doubleOf(e.firstPosBits);
	const bool fusedProfile = e.flags == (uint8_t)(fvc6::kFlagPosRow | fvc6::kFlagPosTick)
		&& e.constMask == 0x02u;
	std::printf("profile shard=%u notes=%zu flags=0x%02X constMask=0x%02X scale=%d fusedProfile=%s\n",
		si, n, e.flags, e.constMask, e.scaleExp, fusedProfile ? "yes" : "no");
	std::printf("plane modes: pos=0x%02X dur=0x%02X idx=0x%02X lane=0x%02X typeBytes=%llu\n",
		ps[0], ds[0], is[0], ls[0], (unsigned long long)e.typeBytes);
	int64_t tickFirstDelta = 0;
	uint64_t tickGap = 0;
	const bool tickConst = fvc6::parseConstTickSingleRows(ps, e.posBytes, n,
		tickFirstDelta, tickGap);
	if (tickConst) {
		std::printf("pos header: firstDelta=%lld rows=%zu gap=%llu mode=0x83 constCount=1 gapPalette=1\n",
			(long long)tickFirstDelta, n, (unsigned long long)tickGap);
	} else {
		std::printf("pos header: not constant-row single-gap tick mode\n");
	}
	auto dumpRle = [](const char* name, const uint8_t* p, size_t bytes) {
		if (bytes >= 2 && p[0] == 0x60u) {
			const uint8_t* q = p + 2 + (size_t)p[1] * 8u;
			const uint8_t* end = p + bytes;
			uint64_t runs = 0;
			if (fvc6::getVar(q, end, runs))
				std::printf("%s RLE: dict=%u runs=%llu\n",
					name, (unsigned)p[1], (unsigned long long)runs);
		}
	};
	dumpRle("dur", ds, e.durBytes);
	auto dumpLzp = [](const char* name, const uint8_t* p, size_t bytes) {
		if (bytes >= 2 && p[0] == 0x10u) {
			const uint8_t* q = p + 1;
			const uint8_t* end = p + bytes;
			const uint8_t meta = *q++;
			const uint32_t palMode = meta >> 6;
			const uint32_t count = (meta & 0x3Fu) + 1u;
			uint64_t lag = 0, mis = 0;
			if (palMode == 1) {
				for (uint32_t i = 0; i < count; ++i) {
					uint64_t v = 0;
					fvc6::getVar(q, end, v);
				}
			}
			fvc6::getVar(q, end, lag);
			fvc6::getVar(q, end, mis);
			std::printf("%s LZP: palMode=%u count=%u lag=%llu mismatches=%llu\n",
				name, palMode, count, (unsigned long long)lag, (unsigned long long)mis);
		}
	};
	dumpLzp("idx", is, e.idxBytes);
	dumpLzp("lane", ls, e.laneBytes);
	uint32_t cType = 0;
	if (e.constMask & 2u)
		cType = (uint32_t)body[0] | ((uint32_t)body[1] << 8) | ((uint32_t)body[2] << 16);
	std::printf("const type=%u\n", cType);

	const int reps = 3;
	std::vector<Note> dst(n);
	std::vector<double> tFull, tMemset, tFused, tPos, tDur, tIdx, tLane, tPosOnly, tDurOnly,
		tIdxOnly, tFastTick;
	uint64_t tickMismatch = 0;
	volatile uint64_t sink = 0;
	for (int r = 0; r < reps; ++r) {
		{
			const double t0 = secondsNow();
			std::memset(dst.data(), 0, n * sizeof(Note));
			tMemset.push_back(secondsNow() - t0);
		}
		{
			const double t0 = secondsNow();
			for (size_t i = 0; i < n; ++i) {
				Note& q = dst[i];
				q.pos = basePos + (double)i;
				q.dur = 0.0;
				q.idx = (uint32_t)i;
				q.kindLo = 0;
			}
			tFused.push_back(secondsNow() - t0);
			sink ^= fvc6::bitsOf(dst[n / 2].pos);
		}
		{
			std::memset(dst.data(), 0, n * sizeof(Note));
			const double t0 = secondsNow();
			for (size_t i = 0; i < n; ++i) dst[i].pos = basePos + (double)i;
			tPosOnly.push_back(secondsNow() - t0);
		}
		if (tickConst) {
			int64_t baseTick = 0;
			if (!fvc6::tickOfPos(basePos, baseTick)) return 1;
			const double t0 = secondsNow();
			int64_t tick = baseTick + tickFirstDelta;
			for (size_t i = 0; i < n; ++i) {
				dst[i].pos = fvc6::posOfTick(tick);
				tick += (int64_t)tickGap;
			}
			tFastTick.push_back(secondsNow() - t0);
		}
		{
			const double t0 = secondsNow();
			for (size_t i = 0; i < n; ++i) dst[i].dur = 0.0;
			tDurOnly.push_back(secondsNow() - t0);
		}
		{
			const double t0 = secondsNow();
			for (size_t i = 0; i < n; ++i) dst[i].idx = (uint32_t)i;
			tIdxOnly.push_back(secondsNow() - t0);
		}
		std::fill(dst.begin(), dst.end(), Note{});
		{
			const double t0 = secondsNow();
			if (!fvc6::decodePosInto(ps, e.posBytes, n, e.scaleExp, e.flags, basePos, dst.data())) return 1;
			tPos.push_back(secondsNow() - t0);
			if (tickConst) {
				int64_t baseTick = 0;
				if (!fvc6::tickOfPos(basePos, baseTick)) return 1;
				int64_t tick = baseTick + tickFirstDelta;
				for (size_t i = 0; i < n; ++i) {
					if (fvc6::bitsOf(fvc6::posOfTick(tick)) != fvc6::bitsOf(dst[i].pos)) ++tickMismatch;
					tick += (int64_t)tickGap;
				}
			}
		}
		{
			const double t0 = secondsNow();
			if (!fvc6::decodeDurInto(ds, e.durBytes, n, 0, false, false, gdur,
					pf.globalDurBits.size(), dst.data())) return 1;
			tDur.push_back(secondsNow() - t0);
		}
		{
			const double t0 = secondsNow();
			if (!fvc6::decodePlaneInto(is, e.idxBytes, n, (char*)dst.data(), offsetof(Note, idx),
					sizeof(Note), 0, 0xFFFFFFFFu, 4)) return 1;
			tIdx.push_back(secondsNow() - t0);
		}
		{
			const double t0 = secondsNow();
			if (!fvc6::decodePlaneInto(ls, e.laneBytes, n, (char*)dst.data(), offsetof(Note, kindLo),
					sizeof(Note), 0, 0xFFu, 1)) return 1;
			tLane.push_back(secondsNow() - t0);
		}
		{
			std::fill(dst.begin(), dst.end(), Note{});
			const double t0 = secondsNow();
			if (!fvc6::decodeFileShardBodyTo(rec, basePos, gdur, pf.globalDurBits.size(), dst.data())) return 1;
			tFull.push_back(secondsNow() - t0);
			sink ^= fvc6::bitsOf(dst[n / 2].pos) ^ dst[n / 2].idx;
		}
	}
	auto med = [&](const std::vector<double>& v) { return medianOf(v); };
	const double bytesNote = (double)n * sizeof(Note);
	std::printf("stage medians (s, share of full):\n");
	const double full = med(tFull);
	auto show = [&](const char* name, const std::vector<double>& v) {
		if (v.empty()) return;
		std::printf("  %-12s %8.4f s  %5.1f%%  (%.2f GB/s out)\n", name, med(v),
			full > 0 ? 100.0 * med(v) / full : 0.0, med(v) > 0 ? gb((uint64_t)bytesNote) / med(v) : 0.0);
	};
	show("full body", tFull);
	show("memset 402M", tMemset);
	show("fused write", tFused);
	show("pos decode", tPos);
	show("dur decode", tDur);
	show("idx decode", tIdx);
	show("lane decode", tLane);
	show("pos loop", tPosOnly);
	show("dur loop", tDurOnly);
	show("idx loop", tIdxOnly);
	show("fast tick", tFastTick);
	std::printf("fastTickMismatch=%llu\n", (unsigned long long)tickMismatch);
	std::printf("sink=0x%016llX\n", (unsigned long long)sink);
	return 0;
}

struct VerifyCtx {
	const fvc6::ParsedFile* pf = nullptr;
	const uint8_t* data = nullptr;
	std::vector<Note> ref;
	uint32_t nextShard = 0;
	uint64_t shards = 0;
	uint64_t totalNotes = 0;
	uint64_t mismatches = 0;
	uint64_t bucketMismatches = 0;
	uint64_t countMismatches = 0;
	uint64_t refFailures = 0;
	uint64_t firstBadShard = 0;
	uint64_t firstBadNote = 0;
	bool ok = true;
};

// Independent reference: decode the shard with the low-level position,
// duration and plane decoders on a zero-initialized note buffer.
static bool decodeReferenceShard(const fvc6::ParsedFile& pf, const uint8_t* data, uint32_t i,
								 std::vector<Note>& ref) {
	fvc6::ParsedFileShardRecord rec;
	if (!fvc6::fileShardRecordFromDir(pf, data, i, rec)) return false;
	const fvc6::DirEntry& e = pf.dir[i];
	if (e.noteCount == 0 || e.noteCount > (uint64_t)(SIZE_MAX / sizeof(Note))) return false;
	const size_t n = (size_t)e.noteCount;
	ref.assign(n, Note{});
	if (e.flags & fvc6::kFlagShardRaw) {
		if (rec.bodyBytes != n * sizeof(Note)) return false;
		std::memcpy(ref.data(), rec.body, rec.bodyBytes);
		for (size_t k = 0; k < n; ++k) if (!fvc6::validNote(ref[k])) return false;
		for (size_t k = 1; k < n; ++k) if (ref[k].pos < ref[k - 1].pos) return false;
		return true;
	}
	const size_t metaBytes = fvc6::constMetaBytes(e.constMask);
	if (metaBytes > rec.bodyBytes) return false;
	const size_t planeSum = (size_t)e.posBytes + e.durBytes + e.idxBytes + e.laneBytes + e.typeBytes;
	if (metaBytes + planeSum != rec.bodyBytes) return false;
	const uint8_t* body = rec.body;
	uint32_t cIdx = 0, cType = 0, cLane = 0;
	uint64_t cDur = 0;
	{
		size_t mo = 0;
		if (e.constMask & 1u) { std::memcpy(&cIdx, body + mo, 4); mo += 4; }
		if (e.constMask & 2u) {
			cType = (uint32_t)body[mo] | ((uint32_t)body[mo + 1] << 8)
				| ((uint32_t)body[mo + 2] << 16);
			mo += 3;
		}
		if (e.constMask & 4u) { cLane = body[mo]; mo += 1; }
		if (e.constMask & 8u) { std::memcpy(&cDur, body + mo, 8); mo += 8; }
	}
	const uint8_t* ps = body + metaBytes;
	const uint8_t* ds = ps + e.posBytes;
	const uint8_t* is = ds + e.durBytes;
	const uint8_t* ls = is + e.idxBytes;
	const uint8_t* ts = ls + e.laneBytes;
	const double basePos = fvc6::doubleOf(e.firstPosBits);
	const uint64_t* gdur = pf.globalDurBits.empty() ? nullptr : pf.globalDurBits.data();
	if (!fvc6::decodePosInto(ps, e.posBytes, n, e.scaleExp, e.flags, basePos, ref.data()))
		return false;
	if (ref[0].pos < basePos || ref[n - 1].pos >= e.endPos()) return false;
	const bool durC = (e.constMask & 8u) != 0;
	const bool laneC = (e.constMask & 4u) != 0;
	const bool typeC = (e.constMask & 2u) != 0;
	if (durC) {
		const double d = fvc6::doubleOf(cDur);
		if (!std::isfinite(d) || d < 0.0) return false;
		for (size_t k = 0; k < n; ++k) ref[k].dur = d;
	} else if (!fvc6::decodeDurInto(ds, e.durBytes, n, cDur, false,
			(e.flags & fvc6::kFlagDurRaw) != 0, gdur, pf.globalDurBits.size(), ref.data()))
		return false;
	if (e.constMask & 1u) {
		for (size_t k = 0; k < n; ++k) ref[k].idx = cIdx;
	} else if (!fvc6::decodePlaneInto(is, e.idxBytes, n, (char*)ref.data(), offsetof(Note, idx),
			sizeof(Note), 0, 0xFFFFFFFFu, 4)) return false;
	if (laneC && typeC) {
		const uint32_t kind = ((cType & 0xFFFFFFu) << 8) | (cLane & 0xFFu);
		for (size_t k = 0; k < n; ++k) ref[k].kindLo = kind;
	} else if (laneC) {
		for (size_t k = 0; k < n; ++k) ref[k].kindLo |= cLane & 0xFFu;
		if (!fvc6::decodePlaneInto(ts, e.typeBytes, n, (char*)ref.data(), offsetof(Note, kindLo),
				sizeof(Note), 8, 0xFFFFFF00u, 3)) return false;
	} else if (typeC) {
		if (!fvc6::decodePlaneInto(ls, e.laneBytes, n, (char*)ref.data(), offsetof(Note, kindLo),
				sizeof(Note), 0, 0xFFu, 1)) return false;
		const uint32_t tb = (cType & 0xFFFFFFu) << 8;
		for (size_t k = 0; k < n; ++k) ref[k].kindLo |= tb;
	} else {
		if (!fvc6::decodePlaneInto(ls, e.laneBytes, n, (char*)ref.data(), offsetof(Note, kindLo),
				sizeof(Note), 0, 0xFFu, 1)) return false;
		if (!fvc6::decodePlaneInto(ts, e.typeBytes, n, (char*)ref.data(), offsetof(Note, kindLo),
				sizeof(Note), 8, 0xFFFFFF00u, 3)) return false;
	}
	return true;
}

static bool verifyVisit(const Note* notes, size_t count, uint32_t shardIndex, void* user) {
	VerifyCtx& c = *(VerifyCtx*)user;
	if (shardIndex != c.nextShard || !c.pf) {
		c.ok = false;
		return false;
	}
	++c.nextShard;
	++c.shards;
	const fvc6::DirEntry& e = c.pf->dir[shardIndex];
	if (count != (size_t)e.noteCount) {
		++c.countMismatches;
		c.ok = false;
		return false;
	}
	c.totalNotes += count;
	if (!decodeReferenceShard(*c.pf, c.data, shardIndex, c.ref)) {
		++c.refFailures;
		c.ok = false;
		return false;
	}
	const double basePos = fvc6::doubleOf(e.firstPosBits);
	if (notes[0].pos < basePos || notes[count - 1].pos >= e.endPos()) {
		++c.bucketMismatches;
		c.ok = false;
	}
	for (size_t k = 0; k < count; ++k) {
		if (fvc6::bitsOf(notes[k].pos) != fvc6::bitsOf(c.ref[k].pos)
				|| fvc6::bitsOf(notes[k].dur) != fvc6::bitsOf(c.ref[k].dur)
				|| notes[k].idx != c.ref[k].idx
				|| notes[k].kindLo != c.ref[k].kindLo) {
			if (c.mismatches == 0) {
				c.firstBadShard = shardIndex;
				c.firstBadNote = k;
			}
			++c.mismatches;
			c.ok = false;
		}
	}
	return true;
}

static int runVerify(const uint8_t* data, size_t size) {
	fvc6::ParsedFile pf;
	if (!fvc6::parseFile(data, size, pf)) {
		std::printf("verify: parseFile failed\n");
		return 1;
	}
	VerifyCtx ctx;
	ctx.pf = &pf;
	ctx.data = data;
	uint64_t outNotes = 0;
	uint32_t outShards = 0;
	const double t0 = secondsNow();
	const bool streamOk = fvc6::decodeFileStream(data, size, verifyVisit, &ctx,
		&outNotes, &outShards);
	const double sec = secondsNow() - t0;
	const bool ok = streamOk && ctx.ok && ctx.mismatches == 0 && ctx.bucketMismatches == 0
		&& ctx.countMismatches == 0 && ctx.refFailures == 0
		&& ctx.nextShard == pf.hdr.shardCount && outShards == pf.hdr.shardCount
		&& outNotes == pf.hdr.noteCount && ctx.totalNotes == pf.hdr.noteCount;
	std::printf("verify: ok=%s streamOk=%s shards=%llu/%u notes=%llu/%llu mismatches=%llu "
		"bucketMismatches=%llu countMismatches=%llu refFailures=%llu wall=%.6f s\n",
		ok ? "yes" : "no", streamOk ? "yes" : "no",
		(unsigned long long)ctx.shards, pf.hdr.shardCount,
		(unsigned long long)outNotes, (unsigned long long)pf.hdr.noteCount,
		(unsigned long long)ctx.mismatches, (unsigned long long)ctx.bucketMismatches,
		(unsigned long long)ctx.countMismatches, (unsigned long long)ctx.refFailures, sec);
	if (!ok && ctx.mismatches > 0) {
		std::printf("verify: first mismatch shard=%llu note=%llu\n",
			(unsigned long long)ctx.firstBadShard, (unsigned long long)ctx.firstBadNote);
	}
	return ok ? 0 : 1;
}

static int runSeek(const uint8_t* data, size_t size, int count) {
	Mem base = readMem();
	fvc6::FileHeader h;
	std::memcpy(&h, data, sizeof(h));
	int64_t baseSec = 0;
	std::memcpy(&baseSec, &h.reserved, 8);
	const uint64_t seekCount = (h.dataOffset - sizeof(fvc6::FileHeader)) / 8u;
	if (seekCount == 0) { std::printf("seek table empty\n"); return 1; }

	// Time a pure literal table lookup.
	double lookupStart = secondsNow();
	volatile uint64_t sink = 0;
	for (int i = 0; i < 100000; ++i) {
		uint64_t off = 0;
		fvc6::findSeekOffsetForTime(data, size, (double)(baseSec + (i % (int)seekCount)) + 0.5, off);
		sink ^= off;
	}
	const double lookupNs = (secondsNow() - lookupStart) * 1e9 / 100000.0;
	(void)sink;

	std::random_device rd;
	std::mt19937_64 rng(((uint64_t)rd() << 32) ^ rd() ^ (uint64_t)secondsNow());
	// Size the reusable caller buffer to the largest shard once, so shard
	// size changes during repeated seeks do not reallocate.
	fvc6::ParsedFile pf;
	if (!fvc6::parseFile(data, size, pf)) { std::printf("seek parseFile failed\n"); return 1; }
	uint64_t maxShardNotes = 0;
	for (uint32_t i = 0; i < pf.hdr.shardCount; ++i)
		maxShardNotes = std::max<uint64_t>(maxShardNotes, pf.dir[i].noteCount);
	std::uniform_int_distribution<int64_t> dist(0, (int64_t)seekCount - 1);
	std::vector<Note> out;
	out.reserve((size_t)maxShardNotes);
	std::vector<double> times;
	std::vector<uint64_t> notes;
	double firstWall = 0.0;
	bool allOk = true;
	for (int i = 0; i < count; ++i) {
		const int64_t sec = baseSec + dist(rng);
		const double pos = (double)sec + 0.5;
		const double t0 = secondsNow();
		const bool ok = fvc6::decodeFileShardAtTime(data, size, pos, out);
		const double dt = secondsNow() - t0;
		const bool good = ok && !out.empty()
			&& std::floor(out.front().pos) == (double)sec
			&& std::floor(out.back().pos) == (double)sec;
		if (!good) allOk = false;
		notes.push_back((uint64_t)out.size());
		times.push_back(dt);
		if (i == 0) firstWall = dt;
		if (i == 0 || i + 1 == count) {
			std::printf("seek[%d]: second=%lld notes=%llu wall=%.6f s ok=%s\n",
				i, (long long)sec, (unsigned long long)out.size(), dt, good ? "yes" : "no");
		}
	}
	std::vector<double> sorted = times;
	std::sort(sorted.begin(), sorted.end());
	const double median = sorted[sorted.size() / 2];
	double sum = 0.0;
	for (double t : times) sum += t;
	const double mean = sum / (double)times.size();
	const double p95 = sorted[std::min(sorted.size() - 1, (size_t)(sorted.size() * 0.95))];
	Mem end = readMem();
	std::printf("seekSummary: runs=%d ok=%s firstWall=%.6f s mean=%.6f s median=%.6f s "
		"p95=%.6f s min=%.6f s max=%.6f s lookup=%.1f ns notes=%llu..%llu\n",
		count, allOk ? "yes" : "no", firstWall, mean, median, p95,
		sorted.front(), sorted.back(), lookupNs,
		(unsigned long long)*std::min_element(notes.begin(), notes.end()),
		(unsigned long long)*std::max_element(notes.begin(), notes.end()));
	std::printf("memory: baselineWorking=%.1f MiB peakWorking=%.1f MiB baselineCommit=%.1f MiB "
		"peakCommit=%.1f MiB endWorking=%.1f MiB\n",
		mb(base.working), mb(std::max(end.peakWorking, base.working)),
		mb(base.commit), mb(std::max(end.peakCommit, base.commit)), mb(end.working));
	return allOk ? 0 : 1;
}

static bool validateSoaRange(const double* flat, int64_t seqBase, int64_t seqCount, bool includeDuration) {
	if (!flat) return false;
	const NoteSoaHeader* h = reinterpret_cast<const NoteSoaHeader*>(flat);
	if (std::memcmp(h->magic, kNoteSoaMagic, sizeof(h->magic)) != 0 || h->reserved != 0
			|| h->startNote != (uint64_t)seqBase || h->noteCount != (uint64_t)seqCount
			|| h->dirStart != sizeof(NoteSoaHeader)) return false;
	const uint64_t idxCount = h->packedCounts >> 32;
	const uint64_t typeCount = (h->packedCounts >> 8) & 0xFFFFFFu;
	const uint64_t laneCount = h->packedCounts & 0xFFu;
	const uint64_t pairBytes = (idxCount + typeCount + laneCount) * 16u;
	const uint64_t orderBytes = h->orderBits ? ((uint64_t)seqCount * h->orderBits + 7u) / 8u : 0u;
	if (idxCount == 0 || typeCount == 0 || laneCount == 0 || idxCount > (uint64_t)seqCount
			|| (h->orderStart & 7u) != 0 || (h->dataStart & 7u) != 0
			|| h->orderStart < h->dirStart + pairBytes
			|| h->dataStart < h->orderStart + orderBytes) return false;
	const uint64_t* dir = reinterpret_cast<const uint64_t*>(reinterpret_cast<const uint8_t*>(flat) + h->dirStart);
	struct Row { double pos, dur; uint32_t idx, type, lane; };
	std::vector<Row> rows;
	rows.reserve((size_t)seqCount);
	const uint8_t* ob = reinterpret_cast<const uint8_t*>(flat) + h->orderStart;
	uint64_t orderIndex = 0;
	uint64_t elemCursor = h->dataStart / 8u;
	for (uint64_t j = 0; j < idxCount; ++j) {
		const uint64_t se = dir[j * 2];
		const uint64_t len = dir[j * 2 + 1];
		if (se != elemCursor || len == 0) return false;
		const uint64_t kw = noteSoaElemU64(flat, se);
		const uint32_t idx = (uint32_t)(kw >> 32);
		const uint32_t type = (uint32_t)((kw >> 8) & 0xFFFFFFu);
		const uint32_t lane = (uint32_t)(kw & 0xFFu);
		uint64_t elem = se + 1u;
		for (uint64_t k = 0; k < len; ++k) {
			const double raw = noteSoaElemDouble(flat, elem++);
			const bool hasDur = (fvc6::bitsOf(raw) >> 63) != 0;
			double pos = hasDur ? -raw : raw;
			double dur = 0.0;
			if (hasDur) {
				const double rawDur = noteSoaElemDouble(flat, elem++);
				if ((fvc6::bitsOf(rawDur) >> 63) != 0) { pos = -pos; dur = -rawDur; }
				else dur = rawDur;
			}
			if (!includeDuration && dur != 0.0) return false;
			rows.push_back({ pos, dur, idx, type, lane });
		}
		orderIndex += len;
		elemCursor = elem;
	}
	if (orderIndex != (uint64_t)seqCount || elemCursor * 8u != h->blockBytes) return false;
	if (h->orderBits) {
		std::vector<Row> ordered((size_t)seqCount);
		std::vector<uint8_t> seen((size_t)seqCount, 0);
		uint64_t oi = 0;
		for (uint64_t j = 0; j < idxCount; ++j) {
			const uint64_t len = dir[j * 2 + 1];
			for (uint64_t k = 0; k < len; ++k) {
				const uint64_t rel = noteSoaReadBits(ob, oi++, h->orderBits);
				if (rel >= (uint64_t)seqCount || seen[(size_t)rel]) return false;
				seen[(size_t)rel] = 1;
				ordered[(size_t)rel] = rows[(size_t)(oi - 1u)];
			}
		}
		rows.swap(ordered);
	} else {
		std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.pos < b.pos; });
	}
	for (int64_t k = 0; k < seqCount; ++k) {
		double rp = 0.0, rd = 0.0;
		uint64_t rk = 0;
		if (!core_getNoteFields(seqBase + k, rp, rd, rk)) return false;
		const Row& q = rows[(size_t)k];
		if (fvc6::bitsOf(q.pos) != fvc6::bitsOf(rp)
				|| fvc6::bitsOf(q.dur) != fvc6::bitsOf(includeDuration ? rd : 0.0)
				|| q.idx != (uint32_t)(rk >> 32)
				|| q.type != (uint32_t)((rk >> 8) & 0xFFFFFFu)
				|| q.lane != (uint32_t)(rk & 0xFFu)) return false;
	}
	return true;
}

static int runChartStore(const std::string& path, uint64_t expectedNotes) {
	Mem base = readMem();
	bool ok = true;
	double t0 = secondsNow();
	core_loadChart(path.c_str());
	const double loadSec = secondsNow() - t0;
	const int64_t len = core_getLength();
	bool lenOk = (uint64_t)len == expectedNotes && len > 0;
	if (!lenOk) ok = false;
	ShardedNoteStore* st = core_testStore();
	if (!st) ok = false;
	double p0 = 0.0, d0 = 0.0;
	uint64_t k0 = 0;
	t0 = secondsNow();
	const bool firstOk = core_getNoteFields(0, p0, d0, k0);
	const double coldFirstSec = secondsNow() - t0;
	if (!firstOk) ok = false;

	volatile double sinkD = 0.0;
	volatile uint64_t sinkK = 0;
	const int64_t seqBase = 1024;
	const int seqCount = 200000;
	t0 = secondsNow();
	bool seqOk = true;
	{
		double sumP = 0.0, sumD = 0.0;
		uint64_t xorK = 0;
		for (int i = 0; i < seqCount; ++i) {
			double pp = 0.0, dd = 0.0;
			uint64_t kk = 0;
			if (!core_getNoteFields(seqBase + i, pp, dd, kk)) { seqOk = false; break; }
			sumP += pp;
			sumD += dd;
			xorK ^= kk;
		}
		sinkD = sumP + sumD;
		sinkK = xorK;
	}
	const double seqSec = secondsNow() - t0;
	if (!seqOk) ok = false;

	const int64_t mid = len / 2;
	double pMid = 0.0, dMid = 0.0;
	uint64_t kMid = 0;
	t0 = secondsNow();
	const bool midOk = core_getNoteFields(mid, pMid, dMid, kMid);
	const double coldMidSec = secondsNow() - t0;
	if (!midOk) ok = false;
	const uint32_t idxMid = (uint32_t)(kMid >> 32);
	const uint32_t laneMid = (uint32_t)(kMid & 0xFFu);

	t0 = secondsNow();
	const int64_t soaCount = core_soaPrepare(seqBase, seqCount, true);
	const double soaPrepareSec = secondsNow() - t0;
	bool soaOk = soaCount == seqCount;
	if (soaOk) soaOk = validateSoaRange(core_soaFlat(), seqBase, seqCount, true);
	const int64_t soaNoDurCount = core_soaPrepare(seqBase, 1024, false);
	bool soaNoDurOk = soaNoDurCount == 1024;
	if (soaNoDurOk) soaNoDurOk = validateSoaRange(core_soaFlat(), seqBase, 1024, false);
	if (!soaOk || !soaNoDurOk) ok = false;

	auto perCall = [](int iters, const std::function<void(int)>& fn) {
		fn(0);
		const double a = secondsNow();
		for (int i = 0; i < iters; ++i) fn(i);
		return (secondsNow() - a) / (double)iters;
	};
	const int qIters = 2000;
	volatile int64_t sinkI = 0;
	const double warmReadSec = perCall(200000, [&](int i) {
		double pp = 0.0, dd = 0.0;
		uint64_t kk = 0;
		core_getNoteFields(mid + (i & 1023), pp, dd, kk);
		sinkD = pp + dd;
		sinkK = kk;
	});
	const double lowerSec = perCall(qIters, [&](int) {
		sinkI = core_lowerBoundPos(pMid);
	});
	const double upperSec = perCall(qIters, [&](int) {
		sinkI = core_upperBoundPos(pMid);
	});
	const double slotSec = perCall(qIters, [&](int) {
		sinkI = core_findNoteAtSlot((int32_t)idxMid, (int32_t)laneMid, pMid);
	});
	const double noteAtSec = perCall(qIters, [&](int) {
		sinkI = core_findNoteAt((int32_t)idxMid, (int32_t)laneMid, pMid, 4);
	});
	const double noteNearSec = perCall(qIters, [&](int) {
		sinkI = core_findNoteNear((int32_t)idxMid, (int32_t)laneMid, pMid, 1e-6, 4);
	});
	const double notesNearSec = perCall(qIters, [&](int) {
		sinkI = core_findNotesNear((int32_t)idxMid, (int32_t)laneMid, pMid, 1e-6, 4);
	});
	const bool lowerOk = core_lowerBoundPos(pMid) == mid;
	const bool upperOk = core_upperBoundPos(pMid) == mid + 1;
	const bool slotOk = core_findNoteAtSlot((int32_t)idxMid, (int32_t)laneMid, pMid) == mid;
	const bool nearOk = core_findNoteNear((int32_t)idxMid, (int32_t)laneMid, pMid, 1e-6, 4) == mid;
	const bool notesNearOk = core_findNotesNear((int32_t)idxMid, (int32_t)laneMid, pMid, 1e-6, 4) == 1;
	if (!lowerOk || !upperOk || !slotOk || !nearOk || !notesNearOk) ok = false;

	const int64_t rLo = mid > 8192 ? mid - 8192 : 0;
	const int64_t rHi = mid + 8191 < len ? mid + 8191 : len - 1;
	t0 = secondsNow();
	const int64_t rangeCount = core_getNotesFromRange(4, (int32_t)laneMid, (int32_t)idxMid, rLo, rHi);
	const double rangeSec = secondsNow() - t0;
	const int64_t rangeFirst = rangeCount > 0 ? core_getRangeNoteAt(0) : -1;
	if (rangeCount <= 0 || rangeFirst < rLo || rangeFirst > rHi) ok = false;

	const double fracs[] = { 0.25, 0.75, 0.9 };
	std::vector<double> coldShardSecs;
	for (double f : fracs) {
		const int64_t at = (int64_t)((double)len * f);
		double pp = 0.0, dd = 0.0;
		uint64_t kk = 0;
		t0 = secondsNow();
		const bool r = core_getNoteFields(at, pp, dd, kk);
		coldShardSecs.push_back(secondsNow() - t0);
		if (!r) ok = false;
	}

	double lazyOpenSec = -1.0, coldOpenSec = -1.0;
	int lazyOpenWorkers = 0, coldOpenWorkers = 0;
	bool lazyOpenOk = false, coldOpenOk = false;
	if (st) {
		const size_t uiOpen = st->unitIdOf(mid);
		core_setEditorMode(true);
		if (uiOpen != SIZE_MAX) {
			double pp = 0.0, dd = 0.0;
			uint64_t kk = 0;
			core_getNoteFields(mid, pp, dd, kk);
			t0 = secondsNow();
			lazyOpenOk = st->debugEnsureOpen(uiOpen);
			lazyOpenSec = secondsNow() - t0;
			lazyOpenWorkers = st->debugUnitDecodeThreads(uiOpen);
			if (lazyOpenOk) {
				if (!core_getNoteFields(mid, pp, dd, kk)
						|| fvc6::bitsOf(pp) != fvc6::bitsOf(pMid)
						|| fvc6::bitsOf(dd) != fvc6::bitsOf(dMid) || kk != kMid) lazyOpenOk = false;
			}
			st->forceCloseAll();
			t0 = secondsNow();
			coldOpenOk = st->debugEnsureOpen(uiOpen);
			coldOpenSec = secondsNow() - t0;
			coldOpenWorkers = st->debugUnitDecodeThreads(uiOpen);
			if (coldOpenOk) {
				if (!core_getNoteFields(mid, pp, dd, kk)
						|| fvc6::bitsOf(pp) != fvc6::bitsOf(pMid)
						|| fvc6::bitsOf(dd) != fvc6::bitsOf(dMid) || kk != kMid) coldOpenOk = false;
			}
		}
		if (!lazyOpenOk || !coldOpenOk) ok = false;
		core_setEditorMode(false);
	}

	Mem end = readMem();
	t0 = secondsNow();
	core_destroyChart();
	const double destroySec = secondsNow() - t0;

	std::printf("chartStore: ok=%s load=%.6f s notes=%lld coldFirstRead=%.6f s "
		"coldMidRead=%.6f s\n",
		ok ? "yes" : "no", loadSec, (long long)len, coldFirstSec, coldMidSec);
	std::printf("chartStore reads: seq200k=%.1f ns/call warmRead=%.1f ns/call coldShard "
		"min=%.6f s median=%.6f s max=%.6f s\n",
		seqSec * 1e9 / (double)seqCount, warmReadSec * 1e9,
		*std::min_element(coldShardSecs.begin(), coldShardSecs.end()),
		medianOf(coldShardSecs),
		*std::max_element(coldShardSecs.begin(), coldShardSecs.end()));
	std::printf("chartStore queries: lower=%.1f ns upper=%.1f ns slot=%.1f ns at=%.1f ns "
		"near=%.1f ns notesNear=%.1f ns range=%.6f s (%lld matches)\n",
		lowerSec * 1e9, upperSec * 1e9, slotSec * 1e9, noteAtSec * 1e9,
		noteNearSec * 1e9, notesNearSec * 1e9, rangeSec, (long long)rangeCount);
	std::printf("chartStore editorOpen: lazy=%.6f s (workers=%d ok=%s) cold=%.6f s "
		"(workers=%d ok=%s) destroy=%.6f s\n",
		lazyOpenSec, lazyOpenWorkers, lazyOpenOk ? "yes" : "no",
		coldOpenSec, coldOpenWorkers, coldOpenOk ? "yes" : "no", destroySec);
	std::printf("chartStore soa: prepare200k=%.6f s ok=%s noDurOk=%s\n",
		soaPrepareSec, soaOk ? "yes" : "no", soaNoDurOk ? "yes" : "no");
	std::printf("memory: baselineWorking=%.1f MiB peakWorking=%.1f MiB baselineCommit=%.1f MiB "
		"peakCommit=%.1f MiB endWorking=%.1f MiB\n",
		mb(base.working), mb(std::max(end.peakWorking, base.working)),
		mb(base.commit), mb(std::max(end.peakCommit, base.commit)), mb(readMem().working));
	(void)sinkI;
	return ok ? 0 : 1;
}

static int runEncode(const uint8_t* data, size_t size) {
	fvc6::ParsedFile pf;
	if (!fvc6::parseFile(data, size, pf) || pf.hdr.shardCount == 0) return 1;
	const uint32_t si = pf.hdr.shardCount / 2;
	const fvc6::DirEntry& e = pf.dir[si];
	std::vector<Note> notes;
	if (!fvc6::decodeFileShard(data + pf.offsets[si], (size_t)e.compressedBytes, e, notes)) {
		std::printf("encode: shard decode failed\n");
		return 1;
	}
	const size_t n = notes.size();
	const double basePos = fvc6::doubleOf(e.firstPosBits);
	const double endPos = e.endPos();
	const uint64_t* gdur = pf.globalDurBits.empty() ? nullptr : pf.globalDurBits.data();
	const size_t gcount = pf.globalDurBits.size();
	std::vector<uint8_t> out;
	int E = 0;
	fvc6::PosPlan plan;
	bool anyEscape = false;
	double t0 = secondsNow();
	const bool posOk = fvc6::encodePos(notes.data(), n, basePos, E, plan, out, anyEscape);
	const double posSec = secondsNow() - t0;
	const size_t posBytes = out.size();
	bool durRaw = false;
	uint64_t constDur = 0;
	t0 = secondsNow();
	fvc6::encodeDur(notes.data(), n, out, durRaw, constDur, gdur, gcount);
	const double durSec = secondsNow() - t0;
	const size_t durBytes = out.size();
	const double idxT0 = secondsNow();
	std::vector<uint32_t> plane(n);
	const double idxAlloc = secondsNow() - idxT0;
	for (size_t i = 0; i < n; ++i) plane[i] = notes[i].idx;
	const double idxFill = secondsNow() - idxT0 - idxAlloc;
	const double idxP0 = secondsNow();
	fvc6::encodePlane(plane.data(), n, 0, out);
	const double idxPlane = secondsNow() - idxP0;
	const double idxSec = secondsNow() - idxT0;
	const size_t idxBytes = out.size();
	const double laneT0 = secondsNow();
	for (size_t i = 0; i < n; ++i) plane[i] = (uint32_t)(notes[i].kindLo & 0xFFu);
	const double laneFill = secondsNow() - laneT0;
	const double laneP0 = secondsNow();
	fvc6::encodePlane(plane.data(), n, 2, out);
	const double lanePlane = secondsNow() - laneP0;
	const double laneSec = secondsNow() - laneT0;
	const size_t laneBytes = out.size();
	fvc6::FileShardMeta meta;
	std::vector<uint8_t> blob;
	t0 = secondsNow();
	const bool encOk = fvc6::encodeFileShard(notes.data(), n, basePos, gdur, gcount, blob,
		meta, endPos, (uint8_t)fvc6::kShardUnitsPerSecond, 0);
	const double shardSec = secondsNow() - t0;
	const bool sizeOk = encOk && blob.size() == e.compressedBytes
		&& std::memcmp(blob.data(), data + pf.offsets[si], blob.size()) == 0;
	std::printf("encode: shard=%u notes=%zu ok=%s posBytes=%zu durBytes=%zu idxBytes=%zu "
		"laneBytes=%zu blobBytes=%zu expectedBytes=%llu\n",
		si, n, (posOk && encOk && e.constMask == 0x02u) ? "yes" : (encOk ? "ok" : "no"),
		posBytes, durBytes, idxBytes, laneBytes, blob.size(),
		(unsigned long long)e.compressedBytes);
	std::printf("encode stages: pos=%.6f s dur=%.6f s idx=%.6f s lane=%.6f s shard=%.6f s "
		"notes/s=%.0f blobMatch=%s\n",
		posSec, durSec, idxSec, laneSec, shardSec,
		shardSec > 0 ? (double)n / shardSec : 0.0, sizeOk ? "yes" : "no");
	std::printf("encode detail: idxAlloc=%.6f idxFill=%.6f idxPlane=%.6f "
		"laneFill=%.6f lanePlane=%.6f\n",
		idxAlloc, idxFill, idxPlane, laneFill, lanePlane);
	return (encOk && sizeOk) ? 0 : 1;
}

static int runAll(const std::string& path, const uint8_t* data, size_t size) {
	int rc = 0;
	const double t0 = secondsNow();
	fvc6::ParsedFile pf;
	const bool parseOk = fvc6::parseFile(data, size, pf);
	const double parseSec = secondsNow() - t0;
	std::printf("parse: ok=%s shards=%u notes=%llu wall=%.6f s\n",
		parseOk ? "yes" : "no", parseOk ? pf.hdr.shardCount : 0u,
		parseOk ? (unsigned long long)pf.hdr.noteCount : 0ull, parseSec);
	if (!parseOk) return 1;
	std::printf("threads: hardware=%u decode=%d encode=%d\n",
		std::thread::hardware_concurrency(), fvc6::decodeThreads(), fvc6::encodeThreads());
	rc |= runProfile(data, size);
	rc |= runEncode(data, size);
	rc |= runStream(data, size);
	rc |= runStreamChunk(data, size, 262144);
	rc |= runSoaChunk(data, size, 262144);
	rc |= runSeek(data, size, 15);
	rc |= runChartStore(path, pf.hdr.noteCount);
	rc |= runDecodeFile(data, size);
	std::printf("all paths done: rc=%d\n", rc);
	return rc;
}

} // namespace

int main(int argc, char** argv) {
	std::string path = "bin/windows/bin/assets/songs/a-random-bambi-fantrack/chart-monster.fvc";
	std::string mode = "--meta";
	int seekCount = 15;
	size_t chunkNotes = 262144;
	int positional = 0;
	for (int i = 1; i < argc; ++i) {
		const std::string arg = argv[i];
		if (arg == "--meta" || arg == "--stream" || arg == "--decodefile" || arg == "--profile"
				|| arg == "--verify" || arg == "--all" || arg == "--store" || arg == "--encode") {
			mode = arg;
		} else if (arg == "--seek") {
			mode = "--seek";
			if (i + 1 < argc) {
				seekCount = std::atoi(argv[++i]);
				if (seekCount < 1) seekCount = 1;
			}
		} else if (arg == "--stream-chunk" || arg == "--soa-chunk") {
			mode = arg;
			if (i + 1 < argc && argv[i + 1][0] != '-') {
				const long long v = std::atoll(argv[++i]);
				if (v > 0) chunkNotes = (size_t)v;
			}
		} else if (positional == 0) {
			path = arg;
			++positional;
		} else {
			std::fprintf(stderr, "Unexpected argument: %s\n", arg.c_str());
			return 2;
		}
	}

	fvc6::MappedFile map;
	if (!map.open(path)) {
		std::fprintf(stderr, "Cannot map file: %s\n", path.c_str());
		return 1;
	}
	const uint8_t* data = map.data();
	const size_t size = map.size();
	if (mode == "--meta") {
		fvc6::ParsedFile pf;
		if (!fvc6::parseFile(data, size, pf)) {
			std::fprintf(stderr, "parseFile failed\n");
			return 1;
		}
		printMeta(pf);
		return 0;
	}
	if (mode == "--all") return runAll(path, data, size);
	if (mode == "--store") {
		fvc6::ParsedFile pf;
		if (!fvc6::parseFile(data, size, pf)) return 1;
		return runChartStore(path, pf.hdr.noteCount);
	}
	if (mode == "--decodefile") return runDecodeFile(data, size);
	if (mode == "--encode") return runEncode(data, size);
	if (mode == "--stream") return runStream(data, size);
	if (mode == "--stream-chunk") return runStreamChunk(data, size, chunkNotes);
	if (mode == "--soa-chunk") return runSoaChunk(data, size, chunkNotes);
	if (mode == "--profile") return runProfile(data, size);
	if (mode == "--verify") return runVerify(data, size);
	return runSeek(data, size, seekCount);
}
