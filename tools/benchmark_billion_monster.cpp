// Benchmark decode paths for a billion-note FVC6 spam monster.
//
// Usage:
//   benchmark_billion_monster [chart-monster.fvc] [--meta|--stream|--decodefile|--profile|--seek N]
//
// --meta        print parsed file and shard-plane metadata
// --stream      decode every shard one at a time (one reusable buffer)
// --decodefile  decode all notes into one vector with decodeFile()
// --profile     time each plane stage and single-pass output fills on one shard
// --seek        run N random one-second seeks with decodeFileShardAtTime; the first
//               call is a fresh-process cold seek and all calls are reported
// Run --decodefile and --stream in separate processes to measure their memory.

#include "fvc6/fvc6.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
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

struct TickConstHeader {
	int64_t firstDelta = 0;
	uint64_t rows = 0;
	uint64_t gap = 0;
};

static bool parseConstTickHeader(const uint8_t* ps, size_t bytes, double basePos, size_t expectNotes,
								 TickConstHeader& out) {
	const uint8_t* p = ps;
	const uint8_t* const end = ps + bytes;
	int64_t firstDelta = 0;
	uint64_t rows = 0, constCount = 0, gapPalette = 0, gap = 0;
	if (!fvc6::getSVar(p, end, firstDelta) || !fvc6::getVar(p, end, rows)
			|| p >= end || *p++ != 0x83u
			|| !fvc6::getVar(p, end, constCount) || constCount != 1
			|| !fvc6::getVar(p, end, gapPalette) || gapPalette != 1
			|| !fvc6::getVar(p, end, gap) || gap == 0
			|| rows != expectNotes) return false;
	int64_t baseTick = 0;
	if (!fvc6::tickOfPos(basePos, baseTick)) return false;
	out.firstDelta = firstDelta;
	out.rows = rows;
	out.gap = gap;
	return true;
}

static bool buildRecordFromDir(const fvc6::ParsedFile& pf, const uint8_t* data, uint32_t i,
							   fvc6::ParsedFileShardRecord& rec) {
	const fvc6::DirEntry& e = pf.dir[i];
	const size_t n = e.noteCount;
	rec = fvc6::ParsedFileShardRecord{};
	rec.noteCount = e.noteCount;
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
	const uint64_t bodyBytes = (e.flags & fvc6::kFlagShardRaw)
		? (uint64_t)n * sizeof(Note)
		: (uint64_t)fvc6::constMetaBytes(e.constMask) + (uint64_t)e.posBytes + e.durBytes
			+ e.idxBytes + e.laneBytes + e.typeBytes;
	if (bodyBytes > e.compressedBytes || bodyBytes > 0xFFFFFFFFull) return false;
	rec.bodyBytes = (uint32_t)bodyBytes;
	rec.body = data + pf.offsets[i] + (size_t)(e.compressedBytes - bodyBytes);
	return true;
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
		uint32_t minNotes, maxNotes;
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
		std::printf("sig%d: shards=%zu notes=%llu range=%u..%u flags=0x%02X constMask=0x%02X scale=%d "
			"bytes(pos=%llu dur=%llu idx=%llu lane=%llu type=%llu rec=%llu)\n",
			si++, s.shards, (unsigned long long)s.notes, s.minNotes, s.maxNotes,
			s.flags, s.constMask, s.scale,
			(unsigned long long)s.pos, (unsigned long long)s.dur, (unsigned long long)s.idx,
			(unsigned long long)s.lane, (unsigned long long)s.type, (unsigned long long)s.rec);
	}
	for (uint32_t i = 0; i < h.shardCount; ++i) {
		const fvc6::DirEntry& e = pf.dir[i];
		if (i == 0 || i == h.shardCount / 2 || i + 1 == h.shardCount) {
			std::printf("shard[%u]: offset=%llu bytes=%u notes=%u flags=0x%02X const=0x%02X scale=%d "
				"planeBytes=%u/%u/%u/%u/%u\n",
				i, (unsigned long long)e.dataOffset, e.compressedBytes, e.noteCount,
				e.flags, e.constMask, e.scaleExp, e.posBytes, e.durBytes, e.idxBytes,
				e.laneBytes, e.typeBytes);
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

static int runStream(const uint8_t* data, size_t size) {
	Mem base = readMem();
	const double wallStart = secondsNow();
	const double cpuStart = cpuSeconds();

	fvc6::ParsedFile pf;
	const double parseStart = secondsNow();
	const bool parsed = fvc6::parseFile(data, size, pf);
	const double parseSec = secondsNow() - parseStart;
	std::printf("parseFile: ok=%s wall=%.6f s\n", parsed ? "yes" : "no", parseSec);
	if (!parsed) return 1;

	std::vector<Note> shard;
	uint64_t totalNotes = 0;
	uint64_t maxShardNotes = 0;
	uint64_t check = 0;
	const uint64_t* gdur = pf.globalDurBits.empty() ? nullptr : pf.globalDurBits.data();
	bool streamOk = true;
	std::string streamFail = "none";
	double decodeStart = secondsNow();
	try {
		for (uint32_t i = 0; i < pf.hdr.shardCount; ++i) {
			const fvc6::DirEntry& e = pf.dir[i];
			fvc6::ParsedFileShardRecord rec;
			if (!buildRecordFromDir(pf, data, i, rec)) { streamOk = false; streamFail = "record"; break; }
			shard.clear();
			shard.resize(e.noteCount);
			if (!fvc6::decodeFileShardBodyTo(rec, fvc6::doubleOf(e.firstPosBits), gdur,
					pf.globalDurBits.size(), shard.data())) {
				streamOk = false; streamFail = "decode"; break;
			}
			totalNotes += shard.size();
			maxShardNotes = std::max<uint64_t>(maxShardNotes, shard.size());
			check ^= fvc6::bitsOf(shard.front().pos) ^ fvc6::bitsOf(shard.back().pos)
				^ (uint64_t)shard[shard.size() / 2].idx;
		}
	} catch (const std::bad_alloc&) {
		streamOk = false; streamFail = "std::bad_alloc";
	}
	const double decodeSec = secondsNow() - decodeStart;
	const double wallSec = secondsNow() - wallStart;
	const double cpuSec = cpuSeconds() - cpuStart;
	Mem end = readMem();
	std::printf("streamFull: ok=%s fail=%s notes=%llu maxShardNotes=%llu decodeWall=%.6f s "
		"totalWall=%.6f s cpu=%.6f s notes/s=%.0f outGB/s=%.2f check=0x%016llX\n",
		streamOk ? "yes" : "no", streamFail.c_str(), (unsigned long long)totalNotes,
		(unsigned long long)maxShardNotes, decodeSec, wallSec, cpuSec,
		decodeSec > 0 ? (double)totalNotes / decodeSec : 0.0,
		decodeSec > 0 ? gb(totalNotes * sizeof(Note)) / decodeSec : 0.0,
		(unsigned long long)check);
	std::printf("memory: baselineWorking=%.1f MiB peakWorking=%.1f MiB baselineCommit=%.1f MiB "
		"peakCommit=%.1f MiB endWorking=%.1f MiB\n",
		mb(base.working), mb(std::max(end.peakWorking, base.working)),
		mb(base.commit), mb(std::max(end.peakCommit, base.commit)), mb(end.working));
	return streamOk ? 0 : 1;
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
	const uint8_t* body = rec.body;
	const size_t n = e.noteCount;
	const uint8_t* ps = body + fvc6::constMetaBytes(e.constMask);
	const uint8_t* ds = ps + e.posBytes;
			const uint8_t* is = ds + e.durBytes;
		const uint8_t* ls = is + e.idxBytes;
		const uint64_t* gdur = pf.globalDurBits.empty() ? nullptr : pf.globalDurBits.data();
		const double basePos = fvc6::doubleOf(e.firstPosBits);
		std::printf("profile shard=%u notes=%zu flags=0x%02X constMask=0x%02X scale=%d\n",
			si, n, e.flags, e.constMask, e.scaleExp);
		std::printf("plane modes: pos=0x%02X dur=0x%02X idx=0x%02X lane=0x%02X typeBytes=%u\n",
			ps[0], ds[0], is[0], ls[0], e.typeBytes);
		// Parse the constant-row/constant-gap tick header (monster fast path).
		TickConstHeader tickHeader;
		const bool tickConst = parseConstTickHeader(ps, e.posBytes, basePos, n, tickHeader);
		if (tickConst) {
			std::printf("pos header: firstDelta=%lld rows=%llu gap=%llu mode=0x83 constCount=1 gapPalette=1\n",
				(long long)tickHeader.firstDelta, (unsigned long long)tickHeader.rows,
				(unsigned long long)tickHeader.gap);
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
		auto implicitLzpHeader = [](const uint8_t* p, size_t bytes) {
			if (bytes < 2 || p[0] != 0x10u) return false;
			const uint8_t meta = p[1];
			const uint32_t palMode = meta >> 6;
			const uint32_t count = (meta & 0x3Fu) + 1u;
			return palMode == 0 && count >= 2 && count <= 64;
		};
		const bool protoEligible = tickConst && ds[0] == 0x60u && ds[1] >= 1 && ds[1] <= 63
			&& e.typeBytes == 0 && (e.constMask & 2u) != 0
			&& implicitLzpHeader(is, e.idxBytes) && implicitLzpHeader(ls, e.laneBytes);
		if (!protoEligible)
			std::printf("prototype skipped: shard is not in the supported constant-tick/RLE/IMPLICIT-LZP profile\n");
	uint32_t cType = 0;
	if (e.constMask & 2u) {
		cType = (uint32_t)body[0] | ((uint32_t)body[1] << 8) | ((uint32_t)body[2] << 16);
	}
	std::printf("const type=%u\n", cType);

	const int reps = 3;
	std::vector<Note> dst(n);
	std::vector<double> tFull, tMemset, tFused, tPos, tDur, tIdx, tLane, tPosOnly, tDurOnly, tIdxOnly, tKindOnly, tOrZero, tFastTick, tCompact, tAssemble;
	uint64_t tickMismatch = 0;
	uint64_t protoMismatch = 0;
	std::vector<uint8_t> idxIds(protoEligible ? n : 0), laneIds(protoEligible ? n : 0);
	std::vector<Note> protoRef(protoEligible ? n : 0);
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
		// Direct constant-row/single-gap tick fill (no 67 MB row arrays).
		if (tickConst) {
			int64_t baseTick = 0;
			if (!fvc6::tickOfPos(basePos, baseTick)) return 1;
			const double t0 = secondsNow();
			int64_t tick = baseTick + tickHeader.firstDelta;
			for (size_t i = 0; i < n; ++i) {
				dst[i].pos = fvc6::posOfTick(tick);
				tick += (int64_t)tickHeader.gap;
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
		{
			const double t0 = secondsNow();
			for (size_t i = 0; i < n; ++i) dst[i].kindLo = (uint32_t)i;
			tKindOnly.push_back(secondsNow() - t0);
		}
		{
			std::memset(dst.data(), 0, n * sizeof(Note));
			const double t0 = secondsNow();
			for (size_t i = 0; i < n; ++i) dst[i].kindLo |= (cType << 8);
			tOrZero.push_back(secondsNow() - t0);
		}

		std::fill(dst.begin(), dst.end(), Note{});
		{
			const double t0 = secondsNow();
			if (!fvc6::decodePosInto(ps, e.posBytes, n, e.scaleExp, e.flags, basePos, dst.data())) return 1;
			tPos.push_back(secondsNow() - t0);
			// Verify the constant-row/single-gap direct tick loop is bit-exact.
			if (tickConst) {
				int64_t baseTick = 0;
				if (!fvc6::tickOfPos(basePos, baseTick)) return 1;
				int64_t tick = baseTick + tickHeader.firstDelta;
				for (size_t i = 0; i < n; ++i) {
					if (fvc6::bitsOf(fvc6::posOfTick(tick)) != fvc6::bitsOf(dst[i].pos)) ++tickMismatch;
					tick += (int64_t)tickHeader.gap;
				}
			}
		}
		{
			const double t0 = secondsNow();
			if (!fvc6::decodeDurInto(ds, e.durBytes, n, 0, false, false, gdur, pf.globalDurBits.size(), dst.data())) return 1;
			tDur.push_back(secondsNow() - t0);
		}
		{
			const double t0 = secondsNow();
			if (!fvc6::decodePlaneInto(is, e.idxBytes, n, (char*)dst.data(), offsetof(Note, idx), sizeof(Note), 0, 0xFFFFFFFFu, 4)) return 1;
			tIdx.push_back(secondsNow() - t0);
		}
		{
			const double t0 = secondsNow();
			if (!fvc6::decodePlaneInto(ls, e.laneBytes, n, (char*)dst.data(), offsetof(Note, kindLo), sizeof(Note), 0, 0xFFu, 1)) return 1;
			tLane.push_back(secondsNow() - t0);
		}
		// Measurement-only prototype for the next pass: decode compact planes,
		// then write each 24-byte Note once with tick positions and RLE durations.
		if (protoEligible) {
			auto decodeLzpIds = [&](const uint8_t* p, size_t bytes, uint8_t* outIds) -> bool {
				if (bytes < 2 || p[0] != 0x10u) return false;
				const uint8_t* q = p + 1;
				const uint8_t* const pend = p + bytes;
				const uint8_t meta = *q++;
				const uint32_t palMode = meta >> 6;
				const uint32_t count = (meta & 0x3Fu) + 1u;
				if (palMode != 0 || count < 2 || count > 64) return false;
				uint64_t lagv = 0, misv = 0;
				if (!fvc6::getVar(q, pend, lagv) || !fvc6::getVar(q, pend, misv)) return false;
				if (lagv < 1 || lagv > 64 || lagv > (uint64_t)n) return false;
				if (misv > (uint64_t)n - lagv) return false;
				const size_t lag = (size_t)lagv;
				const size_t mis = (size_t)misv;
				const int pbits = fvc6::ceilLog2(count);
				fvc6::BitReader r(q, (size_t)(pend - q));
				uint8_t window[64] = {};
				for (size_t i = 0; i < lag; ++i) {
					const uint32_t id = r.get(pbits);
					if (!r.ok || id >= count) return false;
					window[i] = (uint8_t)id;
					outIds[i] = (uint8_t)id;
				}
				size_t pos = lag;
				size_t wi = 0;
				for (size_t e = 0; e < mis; ++e) {
					const uint64_t run = r.getU();
					if (!r.ok || pos >= n || run >= (uint64_t)(n - pos)) return false;
					for (uint64_t k = 0; k < run; ++k) {
						outIds[pos++] = window[wi];
						if (++wi == lag) wi = 0;
					}
					const uint32_t id = r.get(pbits);
					if (!r.ok || id >= count || pos >= n) return false;
					outIds[pos++] = (uint8_t)id;
					window[wi] = (uint8_t)id;
					if (++wi == lag) wi = 0;
				}
				while (pos < n) {
					outIds[pos++] = window[wi];
					if (++wi == lag) wi = 0;
				}
				return r.ok && (r.bit + 7u) / 8u == (uint64_t)(pend - q);
			};
			{
				const double t0 = secondsNow();
				if (!decodeLzpIds(is, e.idxBytes, idxIds.data())) return 1;
				if (!decodeLzpIds(ls, e.laneBytes, laneIds.data())) return 1;
				tCompact.push_back(secondsNow() - t0);
			}
			{
				uint64_t runCount = 0;
				uint64_t dict[63] = {};
				const uint8_t* dp = ds + 2;
				const uint8_t* dend = ds + e.durBytes;
				const uint32_t dc = ds[1];
				if ((size_t)(dend - dp) < (size_t)dc * 8u) return 1;
				for (uint32_t k = 0; k < dc; ++k)
					dict[k] = fvc6::readLE32(dp + k * 8) | ((uint64_t)fvc6::readLE32(dp + k * 8 + 4) << 32);
				dp += (size_t)dc * 8u;
				if (!fvc6::getVar(dp, dend, runCount) || runCount == 0) return 1;
				std::vector<uint32_t> runLen;
				std::vector<double> runDur;
				uint64_t total = 0;
				for (uint64_t k = 0; k < runCount; ++k) {
					uint64_t len = 0;
					if (!fvc6::getVar(dp, dend, len) || dp >= dend) return 1;
					const uint8_t id = *dp++;
					if (id >= dc) return 1;
					runLen.push_back((uint32_t)len);
					runDur.push_back(fvc6::doubleOf(dict[id]));
					total += len;
				}
				int64_t baseTick = 0;
				if (total != n || !fvc6::tickOfPos(basePos, baseTick)) return 1;
				const double t0 = secondsNow();
				int64_t tick = baseTick + tickHeader.firstDelta;
				const uint32_t typeKind = cType << 8;
				size_t runIdx = 0, runAt = 0;
				double dur = runDur[0];
				for (size_t i = 0; i < n; ++i) {
					Note& q = dst[i];
					q.pos = fvc6::posOfTick(tick);
					q.dur = dur;
					q.idx = idxIds[i];
					q.kindLo = typeKind | laneIds[i];
					tick += (int64_t)tickHeader.gap;
					if (++runAt == runLen[runIdx] && runIdx + 1 < runLen.size()) {
						++runIdx;
						runAt = 0;
						dur = runDur[runIdx];
					}
				}
				tAssemble.push_back(secondsNow() - t0);
				sink ^= fvc6::bitsOf(dst[n / 2].pos);
			}
			if (!fvc6::decodeFileShardBodyTo(rec, basePos, gdur, pf.globalDurBits.size(), protoRef.data())) return 1;
			for (size_t i = 0; i < n; ++i) {
				if (fvc6::bitsOf(protoRef[i].pos) != fvc6::bitsOf(dst[i].pos)
						|| fvc6::bitsOf(protoRef[i].dur) != fvc6::bitsOf(dst[i].dur)
						|| protoRef[i].idx != dst[i].idx || protoRef[i].kindLo != dst[i].kindLo) ++protoMismatch;
			}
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
	show("kind loop", tKindOnly);
	show("or-zero loop", tOrZero);
	show("fast tick", tFastTick);
			if (protoEligible) {
			show("compact IDs", tCompact);
			show("assemble", tAssemble);
			const double compact = med(tCompact), assemble = med(tAssemble);
			std::printf("proto next pass: %.4f s (%.2f GB/s out, %.2fx faster than full body)\n",
				compact + assemble, (compact + assemble) > 0 ? gb((uint64_t)bytesNote) / (compact + assemble) : 0.0,
				(compact + assemble) > 0 ? full / (compact + assemble) : 0.0);
		}
	std::printf("fastTickMismatch=%llu protoMismatch=%llu\n",
		(unsigned long long)tickMismatch, (unsigned long long)protoMismatch);
	std::printf("sink=0x%016llX\n", (unsigned long long)sink);
	return 0;
}

static int runSeek(const uint8_t* data, size_t size, int count) {
	Mem base = readMem();
	fvc6::FileHeader h;
	std::memcpy(&h, data, sizeof(h));
	int64_t baseSec = 0;
	std::memcpy(&baseSec, &h.reserved, 8);
	const uint64_t seekCount = (h.dataOffset - sizeof(fvc6::FileHeader)) / 4u;
	if (seekCount == 0) { std::printf("seek table empty\n"); return 1; }

	// Time a pure literal table lookup.
	double lookupStart = secondsNow();
	volatile uint32_t sink = 0;
	for (int i = 0; i < 100000; ++i) {
		uint32_t off = 0;
		fvc6::findSeekOffsetForTime(data, size, (double)(baseSec + (i % (int)seekCount)) + 0.5, off);
		sink ^= off;
	}
	const double lookupNs = (secondsNow() - lookupStart) * 1e9 / 100000.0;
	(void)sink;

	std::random_device rd;
	std::mt19937_64 rng(((uint64_t)rd() << 32) ^ rd() ^ (uint64_t)secondsNow());
	std::uniform_int_distribution<int64_t> dist(0, (int64_t)seekCount - 1);
	std::vector<Note> out;
	std::vector<double> times;
	std::vector<uint32_t> notes;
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
		notes.push_back((uint32_t)out.size());
		times.push_back(dt);
		if (i == 0) firstWall = dt;
		if (i == 0 || i + 1 == count) {
			std::printf("seek[%d]: second=%lld notes=%u wall=%.6f s ok=%s\n",
				i, (long long)sec, (unsigned)out.size(), dt, good ? "yes" : "no");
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
		"p95=%.6f s min=%.6f s max=%.6f s lookup=%.1f ns notes=%u..%u\n",
		count, allOk ? "yes" : "no", firstWall, mean, median, p95,
		sorted.front(), sorted.back(), lookupNs,
		*std::min_element(notes.begin(), notes.end()),
		*std::max_element(notes.begin(), notes.end()));
	std::printf("memory: baselineWorking=%.1f MiB peakWorking=%.1f MiB baselineCommit=%.1f MiB "
		"peakCommit=%.1f MiB endWorking=%.1f MiB\n",
		mb(base.working), mb(std::max(end.peakWorking, base.working)),
		mb(base.commit), mb(std::max(end.peakCommit, base.commit)), mb(end.working));
	return allOk ? 0 : 1;
}

} // namespace

int main(int argc, char** argv) {
	std::string path = "bin/windows/bin/assets/songs/a-random-bambi-fantrack/chart-monster.fvc";
	std::string mode = "--meta";
	int seekCount = 15;
	int positional = 0;
	for (int i = 1; i < argc; ++i) {
		const std::string arg = argv[i];
		if (arg == "--meta" || arg == "--stream" || arg == "--decodefile" || arg == "--profile") {
			mode = arg;
		} else if (arg == "--seek") {
			mode = "--seek";
			if (i + 1 < argc) {
				seekCount = std::atoi(argv[++i]);
				if (seekCount < 1) seekCount = 1;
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
	if (mode == "--decodefile") return runDecodeFile(data, size);
	if (mode == "--stream") return runStream(data, size);
	if (mode == "--profile") return runProfile(data, size);
	return runSeek(data, size, seekCount);
}
