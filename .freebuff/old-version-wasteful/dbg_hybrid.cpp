#define CHART_FILE_TEST
#define CHART_FILE_NO_TRANSPILER
#include "../src/underlying/data/chart/chart_file_core.cpp"
#include <cstdio>
#include <vector>

int main() {
	std::vector<fvc6::Note> notes;
	const double pos[] = { -1.0, -0.25, 0.0, 0.001, 1.0 / 3.0, 0.5, 0.5000000000000001, 10.0 / 7.0, 2.25 };
	const double dur[] = { 0.0, 0.0, 0.0, 0.0, 0.125, 0.0, 1.0 / 9.0, 0.0, 3.5 };
	for (size_t i = 0; i < 9; ++i)
		notes.push_back(fvc6::makeNote(pos[i], dur[i], (uint32_t)(0xDEADBEEFu - (uint32_t)i * 7919u),
			(uint32_t)(0xABCDEFu - (uint32_t)i * 131u), (uint32_t)(255u - i)));
	std::vector<uint8_t> bytes;
	printf("encode=%d\n", (int)fvc6::encodeFile(notes.data(), notes.size(), bytes, 2));
	fvc6::ParsedFile pf;
	printf("parse=%d bytes=%zu shards=%u\n", (int)fvc6::parseFile(bytes.data(), bytes.size(), pf), bytes.size(), pf.hdr.shardCount);
	for (uint32_t i = 0; i < pf.hdr.shardCount; ++i) {
		const fvc6::DirEntry& e = pf.dir[i];
		printf("shard %u base=%.4f span=%u notes=%llu norm=%llu dense=%llu slots=%llu dbytes=%llu\n", i, e.basePos(), e.spanUnits,
			(unsigned long long)e.noteCount, (unsigned long long)e.normalCount, (unsigned long long)e.denseCount,
			(unsigned long long)e.normalSlots, (unsigned long long)e.denseBytes);
		fvc6::ParsedFileShardRecord rec;
		printf("  parseHybrid=%d\n", (int)fvc6::parseHybridShardRecord(bytes.data() + pf.offsets[i], (size_t)e.compressedBytes, rec));
		if (rec.normalCount > 0) {
			std::vector<double> elems((size_t)rec.normalSlots);
			for (size_t k = 0; k < elems.size(); ++k) elems[k] = fvc6::doubleOf(fvc6::readLE64(rec.normalBody + k * 8u));
			NoteSoaReader rd;
			rd.reset(elems.data(), (uint64_t)elems.size());
			printf("  soa ok=%d at=%llu elemCount=%llu streamNotes=%llu\n", (int)rd.ok, (unsigned long long)rd.at, (unsigned long long)rd.elemCount, (unsigned long long)rd.streamNotes_);
			NoteSoaNote q;
			int cnt = 0;
			while (rd.next(q)) { printf("   n pos=%.6f dur=%.6f idx=%u ty=%u la=%u\n", q.pos, q.dur, q.idx, q.type, q.lane); if (++cnt > 10) break; }
			printf("  rd ok=%d at=%llu read=%d\n", (int)rd.ok, (unsigned long long)rd.at, cnt);
		}
		if (rec.denseCount > 0) {
			fvc6::ParsedFileShardRecord drec;
			printf("  parseDense=%d\n", (int)fvc6::parseFileShardRecord(rec.denseBody, (size_t)rec.denseBytes, drec));
			std::vector<fvc6::Note> dn((size_t)rec.denseCount);
			fvc6::DecodeScratch sc;
			const uint64_t* gd = pf.globalDurBits.empty() ? nullptr : pf.globalDurBits.data();
			printf("  decodeDense=%d\n", (int)fvc6::decodeFileShardBodyTo(drec, rec.meta.basePos, gd, pf.globalDurBits.size(), dn.data(), &sc));
			for (auto& q : dn) printf("   d pos=%.6f dur=%.6f idx=%u kind=%u\n", q.pos, q.dur, q.idx, q.kindLo);
		}
		std::vector<fvc6::Note> out;
		printf("  decodeHybrid=%d\n", (int)fvc6::decodeHybridShardNotes(rec, pf.globalDurBits.empty() ? nullptr : pf.globalDurBits.data(), pf.globalDurBits.size(), out));
	}
	std::vector<fvc6::Note> dec;
	printf("decodeFile=%d\n", (int)fvc6::decodeFile(bytes.data(), bytes.size(), dec));
	return 0;
}
