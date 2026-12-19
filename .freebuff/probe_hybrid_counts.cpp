#define CHART_FILE_TEST
#define CHART_FILE_NO_TRANSPILER
#include "../src/underlying/data/chart/chart_file_core.cpp"
#include <chrono>
#include <cstdio>
#include <vector>

int main() {
	using namespace fvc6;
	MappedFile map;
	if (!map.open("bin/windows/bin/assets/songs/a-random-bambi-fantrack/chart-spam-768.fvc")) return 1;
	const uint8_t* data = map.data();
	const size_t size = map.size();
	ParsedFile pf;
	if (!parseFile(data, size, pf)) return 2;
	uint64_t sumNormal = 0, sumDense = 0, zeroNormal = 0, zeroDense = 0;
	uint64_t maxNormal = 0, maxDense = 0;
	std::printf("shards=%u notes=%llu\n", pf.hdr.shardCount, (unsigned long long)pf.hdr.noteCount);
	for (uint32_t i = 0; i < pf.hdr.shardCount; ++i) {
		ParsedFileShardRecord rec;
		if (!fileShardRecordFromDir(pf, data, i, rec)) { std::printf("rec fail %u\n", i); return 3; }
		sumNormal += rec.normalCount;
		sumDense += rec.denseCount;
		if (rec.normalCount == 0) ++zeroNormal;
		if (rec.denseCount == 0) ++zeroDense;
		if (rec.normalCount > maxNormal) maxNormal = rec.normalCount;
		if (rec.denseCount > maxDense) maxDense = rec.denseCount;
		if (i < 8 || i == 90 || i == 180)
			std::printf("shard %u hybrid=%d normal=%llu dense=%llu\n", i, rec.hybrid ? 1 : 0,
				(unsigned long long)rec.normalCount, (unsigned long long)rec.denseCount);
	}
	std::printf("sumNormal=%llu sumDense=%llu zeroNormal=%llu zeroDense=%llu maxNormal=%llu maxDense=%llu\n",
		(unsigned long long)sumNormal, (unsigned long long)sumDense,
		(unsigned long long)zeroNormal, (unsigned long long)zeroDense,
		(unsigned long long)maxNormal, (unsigned long long)maxDense);

	// Time BWT position decode and individual stages on shard 90 and 0/180.
	using clk = std::chrono::steady_clock;
	auto secs = [](clk::time_point a) { return std::chrono::duration<double>(clk::now() - a).count(); };
	for (uint32_t si : {90u, 180u, 1u}) {
		const DirEntry& e = pf.dir[si];
		ParsedFileShardRecord rec;
		fileShardRecordFromDir(pf, data, si, rec);
		ParsedFileShardRecord drec;
		if (!parseFileShardRecord(rec.denseBody, (size_t)rec.denseBytes, drec)) { std::printf("drec fail\n"); continue; }
		const uint8_t* body = drec.body;
		const size_t metaBytes = constMetaBytes(drec.meta.constMask);
		const uint8_t* ps = body + metaBytes;
		const uint8_t* is = ps + drec.meta.posBytes + drec.meta.durBytes;
		const uint8_t* ls = is + drec.meta.idxBytes;
		const size_t n = (size_t)drec.noteCount;
		std::vector<uint8_t> posDummy(n * 24);
		const auto t0 = clk::now();
		std::vector<Note> dst(n);
		auto t1 = clk::now();
		std::printf("shard %u n=%zu denseN=%zu posBytes=%llu idxBytes=%llu laneBytes=%llu alloc=%.4f\n",
			si, n, (size_t)rec.denseCount, (unsigned long long)drec.meta.posBytes,
			(unsigned long long)drec.meta.idxBytes, (unsigned long long)drec.meta.laneBytes, secs(t0));
		const auto tp = clk::now();
		bool okp = decodePosInto(ps, (size_t)drec.meta.posBytes, n, drec.meta.scaleExp,
			drec.meta.flags, rec.meta.basePos, dst.data());
		std::printf("  posDecode=%d %.4f s\n", (int)okp, secs(tp));
		const auto td = clk::now();
		bool okd = decodeDurInto(ps + drec.meta.posBytes, (size_t)drec.meta.durBytes, n, 0, false, false,
			pf.globalDurBits.empty() ? nullptr : pf.globalDurBits.data(), pf.globalDurBits.size(), dst.data());
		std::printf("  durDecode=%d %.4f s\n", (int)okd, secs(td));
		const auto ti = clk::now();
		bool oki = decodePlaneInto(is, (size_t)drec.meta.idxBytes, n, (char*)dst.data(),
			offsetof(Note, idx), sizeof(Note), 0, 0xFFFFFFFFu, 4);
		std::printf("  idxDecode=%d %.4f s\n", (int)oki, secs(ti));
		const auto tl = clk::now();
		bool okl = decodePlaneInto(ls, (size_t)drec.meta.laneBytes, n, (char*)dst.data(),
			offsetof(Note, kindLo), sizeof(Note), 0, 0xFFu, 1);
		std::printf("  laneDecode=%d %.4f s\n", (int)okl, secs(tl));
		std::printf("  totalProbe=%.4f s\n", secs(t1));
		(void)posDummy;
	}
	return 0;
}
