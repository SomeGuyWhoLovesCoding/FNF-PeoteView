#define CHART_FILE_TEST
#define CHART_FILE_NO_TRANSPILER
#include "../src/underlying/data/chart/chart_file_core.cpp"
#include <cstdio>
#include <vector>

using namespace fvc6;

static bool sameNote(const Note& a, const Note& b) {
	return bitsOf(a.pos) == bitsOf(b.pos) && bitsOf(a.dur) == bitsOf(b.dur)
		&& a.idx == b.idx && a.kindLo == b.kindLo;
}

static bool decodeDenseGeneric(const ParsedFileShardRecord& drec, const uint64_t* gdur, size_t gcount,
		std::vector<Note>& out) {
	const size_t n = (size_t)drec.noteCount;
	out.assign(n, Note{});
	const FileShardMeta& m = drec.meta;
	if (m.flags & kFlagShardRaw) {
		if ((size_t)drec.bodyBytes != n * sizeof(Note)) return false;
		std::memcpy(out.data(), drec.body, drec.bodyBytes);
		return true;
	}
	const size_t metaBytes = constMetaBytes(m.constMask);
	const uint8_t* body = drec.body;
	uint32_t cIdx = 0, cType = 0, cLane = 0;
	uint64_t cDur = 0;
	{
		size_t mo = 0;
		if (m.constMask & 1u) { std::memcpy(&cIdx, body + mo, 4); mo += 4; }
		if (m.constMask & 2u) {
			cType = (uint32_t)body[mo] | ((uint32_t)body[mo + 1] << 8)
				| ((uint32_t)body[mo + 2] << 16);
			mo += 3;
		}
		if (m.constMask & 4u) { cLane = body[mo]; mo += 1; }
		if (m.constMask & 8u) { std::memcpy(&cDur, body + mo, 8); mo += 8; }
	}
	const uint8_t* ps = body + metaBytes;
	const uint8_t* ds = ps + m.posBytes;
	const uint8_t* is = ds + m.durBytes;
	const uint8_t* ls = is + m.idxBytes;
	const uint8_t* ts = ls + m.laneBytes;
	if (!decodePosInto(ps, (size_t)m.posBytes, n, m.scaleExp, m.flags, drec.meta.basePos, out.data()))
		return false;
	if (m.constMask & 8u) {
		const double d = doubleOf(cDur);
		for (size_t i = 0; i < n; ++i) out[i].dur = d;
	} else if (!decodeDurInto(ds, (size_t)m.durBytes, n, cDur, false,
			(m.flags & kFlagDurRaw) != 0, gdur, gcount, out.data())) return false;
	if (m.constMask & 1u) {
		for (size_t i = 0; i < n; ++i) out[i].idx = cIdx;
	} else if (!decodePlaneInto(is, (size_t)m.idxBytes, n, (char*)out.data(),
			offsetof(Note, idx), sizeof(Note), 0, 0xFFFFFFFFu, 4)) return false;
	const bool laneC = (m.constMask & 4u) != 0;
	const bool typeC = (m.constMask & 2u) != 0;
	if (laneC && typeC) {
		const uint32_t kind = ((cType & 0xFFFFFFu) << 8) | (cLane & 0xFFu);
		for (size_t i = 0; i < n; ++i) out[i].kindLo = kind;
	} else if (laneC) {
		for (size_t i = 0; i < n; ++i) out[i].kindLo |= cLane & 0xFFu;
		if (!decodePlaneInto(ts, (size_t)m.typeBytes, n, (char*)out.data(),
				offsetof(Note, kindLo), sizeof(Note), 8, 0xFFFFFF00u, 3)) return false;
	} else if (typeC) {
		if (!decodePlaneInto(ls, (size_t)m.laneBytes, n, (char*)out.data(),
				offsetof(Note, kindLo), sizeof(Note), 0, 0xFFu, 1)) return false;
		const uint32_t tb = (cType & 0xFFFFFFu) << 8;
		for (size_t i = 0; i < n; ++i) out[i].kindLo |= tb;
	} else {
		if (!decodePlaneInto(ls, (size_t)m.laneBytes, n, (char*)out.data(),
				offsetof(Note, kindLo), sizeof(Note), 0, 0xFFu, 1)) return false;
		if (!decodePlaneInto(ts, (size_t)m.typeBytes, n, (char*)out.data(),
				offsetof(Note, kindLo), sizeof(Note), 8, 0xFFFFFF00u, 3)) return false;
	}
	return true;
}

static bool checkDenseDecode(const ParsedFileShardRecord& rec, const ParsedFileShardRecord& drec,
		const uint64_t* gdur, size_t gcount, std::vector<Note>& ref, std::vector<Note>& got) {
	const size_t n = (size_t)drec.noteCount;
	const double basePos = rec.meta.basePos;
	// Buffered full decode.
	{
		FusedShardDecoder dec;
		DecodeScratch sc;
		if (initFusedFileShard(drec, basePos, dec, &sc, 0, false) != 1) {
			std::printf("  init buffered failed\n"); return false;
		}
		if (!dec.rowMode) { std::printf("  fused not rowMode\n"); return false; }
		got.assign(n, Note{});
		if (!dec.decodeAll(got.data())) { std::printf("  decodeAll failed\n"); return false; }
		for (size_t i = 0; i < n; ++i) if (!sameNote(ref[(size_t)i], got[i])) {
			std::printf("  buffered mismatch at %zu ref(pos=%llx dur=%llx idx=%u kind=%llx) got(pos=%llx dur=%llx idx=%u kind=%llx)\n",
				i, (unsigned long long)bitsOf(ref[(size_t)i].pos), (unsigned long long)bitsOf(ref[(size_t)i].dur),
				ref[(size_t)i].idx, (unsigned long long)ref[(size_t)i].kindLo,
				(unsigned long long)bitsOf(got[i].pos), (unsigned long long)bitsOf(got[i].dur),
				got[i].idx, (unsigned long long)got[i].kindLo);
			return false;
		}
	}
	// Buffered parallel split.
	{
		FusedShardDecoder dec;
		DecodeScratch sc;
		if (initFusedFileShard(drec, basePos, dec, &sc, 0, false) != 1) return false;
		got.assign(n, Note{});
		if (!dec.decodeAllParallel(got.data(), 4)) { std::printf("  decodeAllParallel failed\n"); return false; }
		for (size_t i = 0; i < n; ++i) if (!sameNote(ref[i], got[i])) {
			std::printf("  parallel mismatch at %zu\n", i); return false;
		}
	}
	// Inline ids, chunked cursor.
	{
		FusedShardDecoder dec;
		if (initFusedFileShard(drec, basePos, dec, nullptr, 0, true) != 1) return false;
		FusedShardDecoder::DecodeCursor cur = dec.initialCursor();
		got.assign(n, Note{});
		for (size_t off = 0; off < n;) {
			const size_t want = (off % 3 == 0) ? 37u : 4099u;
			const size_t take = std::min(want, n - off);
			if (!dec.decodeChunkRange(got.data() + off, off, off + take, cur)) {
				std::printf("  chunk decode failed at %zu\n", off); return false;
			}
			off += take;
		}
		if (!dec.finishCursor(cur)) { std::printf("  finishCursor failed\n"); return false; }
		for (size_t i = 0; i < n; ++i) if (!sameNote(ref[i], got[i])) {
			std::printf("  inline chunk mismatch at %zu\n", i); return false;
		}
	}
	return true;
}

static bool checkHybridStream(const ParsedFileShardRecord& rec, const ParsedFileShardRecord& drec,
		const uint64_t* gdur, size_t gcount, const std::vector<Note>& denseRef) {
	const size_t normalCount = (size_t)rec.normalCount;
	const size_t denseCount = (size_t)rec.denseCount;
	const size_t total = normalCount + denseCount;
	std::vector<Note> normals;
	if (normalCount > 0) {
		std::vector<double> elems((size_t)rec.normalSlots);
		for (size_t k = 0; k < elems.size(); ++k) elems[k] = doubleOf(readLE64(rec.normalBody + k * 8u));
		NoteSoaReader rd;
		rd.reset(elems.data(), (uint64_t)elems.size());
		if (!rd.ok) return false;
		for (size_t k = 0; k < normalCount; ++k) {
			NoteSoaNote q;
			if (!rd.next(q)) return false;
			normals.push_back(makeNote(q.pos, q.dur, q.idx, q.type, q.lane));
		}
	}
	// Expected merge of the generic dense reference and the normal SOA notes.
	std::vector<Note> merged;
	merged.reserve(total);
	size_t ni = 0, di = 0;
	while (ni < normalCount || di < denseCount) {
		if (di >= denseCount || (ni < normalCount && normals[ni].pos <= denseRef[di].pos))
			merged.push_back(normals[ni++]);
		else
			merged.push_back(denseRef[di++]);
	}
	std::vector<Note> got;
	if (!decodeHybridShardNotes(rec, gdur, gcount, got)) { std::printf("  decodeHybridShardNotes failed\n"); return false; }
	if (got.size() != total) { std::printf("  hybrid count mismatch\n"); return false; }
	for (size_t i = 0; i < total; ++i) if (!sameNote(merged[i], got[i])) {
		std::printf("  hybrid mismatch at %zu\n", i); return false;
	}
	// Chunked emitter (hits the parallel dense-only path when normalCount == 0).
	{
		size_t seen = 0;
		bool ok = true;
		auto emit = [&](const Note* notes, size_t count, uint32_t, uint64_t shardOff, uint64_t) -> bool {
			if (shardOff != seen || seen + count > total) return false;
			for (size_t k = 0; k < count; ++k) {
				if (!sameNote(merged[seen + k], notes[k])) {
					std::printf("  emit mismatch at %llu\n", (unsigned long long)(seen + k));
					ok = false;
					return false;
				}
			}
			seen += count;
			return true;
		};
		const size_t chunk = (total < 100) ? 7u : (normalCount == 0 ? 65537u : 4099u);
		if (!emitHybridShardChunks(rec, gdur, gcount, chunk, 0, 0, emit)) {
			std::printf("  emitHybridShardChunks failed\n"); return false;
		}
		if (!ok || seen != total) { std::printf("  emit incomplete %llu/%zu\n", (unsigned long long)seen, total); return false; }
	}
	return true;
}

int main() {
	MappedFile map;
	if (!map.open("bin/windows/bin/assets/songs/a-random-bambi-fantrack/chart-spam-768.fvc")) return 1;
	const uint8_t* data = map.data();
	const size_t size = map.size();
	ParsedFile pf;
	if (!parseFile(data, size, pf)) return 2;
	const uint64_t* gdur = pf.globalDurBits.empty() ? nullptr : pf.globalDurBits.data();
	const size_t gcount = pf.globalDurBits.size();
	const uint32_t shards[] = { 0, 1, 2, 3, 4, 20, 27, 31, 90, 110, 117, 180 };
	for (uint32_t si : shards) {
		ParsedFileShardRecord rec;
		if (!fileShardRecordFromDir(pf, data, si, rec)) { std::printf("shard %u rec fail\n", si); return 3; }
		std::printf("shard %u notes=%llu normal=%llu dense=%llu\n", si,
			(unsigned long long)rec.noteCount, (unsigned long long)rec.normalCount,
			(unsigned long long)rec.denseCount);
		std::vector<Note> denseRef;
		if (rec.denseCount > 0) {
			ParsedFileShardRecord drec;
			if (!parseFileShardRecord(rec.denseBody, (size_t)rec.denseBytes, drec)) return 4;
			if (!decodeDenseGeneric(drec, gdur, gcount, denseRef)) {
				std::printf("  generic dense decode failed\n"); return 5;
			}
			std::vector<Note> got;
			if (!checkDenseDecode(rec, drec, gdur, gcount, denseRef, got)) return 6;
		}
		if (!checkHybridStream(rec, ParsedFileShardRecord(), gdur, gcount, denseRef)) return 7;
		std::vector<Note>().swap(denseRef);
		std::printf("  ok\n");
	}
	std::printf("all row checks passed\n");
	return 0;
}
