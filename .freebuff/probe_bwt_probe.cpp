#define CHART_FILE_TEST
#define CHART_FILE_NO_TRANSPILER
#define FVC6_BWT_PROBE
#include "../src/underlying/data/chart/chart_file_core.cpp"
#include <chrono>
#include <cstdio>
#include <fstream>
#include <vector>

static bool noopVisit(const fvc6::Note*, size_t, uint32_t, uint64_t, uint64_t, void*) {
	return true;
}

int main() {
	const char* path = "bin/windows/bin/assets/songs/a-random-bambi-fantrack/chart.fvc";
	std::ifstream in(path, std::ios::binary | std::ios::ate);
	if (!in) { std::printf("open failed\n"); return 1; }
	const std::streamsize sz = in.tellg();
	in.seekg(0);
	std::vector<uint8_t> data((size_t)sz);
	if (sz > 0) in.read((char*)data.data(), sz);
	fvc6::ParsedFile pf;
	if (!fvc6::parseFile(data.data(), data.size(), pf)) { std::printf("parse failed\n"); return 1; }
	for (uint32_t i = 0; i < pf.hdr.shardCount; ++i) {
		fvc6::ParsedFileShardRecord rec;
		if (!fvc6::fileShardRecordFromDir(pf, data.data(), i, rec)) { std::printf("shard %u parse fail\n", i); continue; }
		if (i < 12 || rec.normalCount > 0 || (i >= 163 && i <= 167)) {
			std::printf("S%u n=%llu norm=%llu dense=%llu hyb=%d flags=%u cm=%u sb=%zu db=%llu\n", i,
				(unsigned long long)rec.noteCount, (unsigned long long)rec.normalCount,
				(unsigned long long)rec.denseCount, rec.hybrid ? 1 : 0,
				(unsigned)rec.meta.flags, (unsigned)rec.meta.constMask,
				(size_t)rec.denseBody ? 1u : 0u, (unsigned long long)rec.denseBytes);
		}
	}
	const auto t0 = std::chrono::steady_clock::now();
	uint64_t notes = 0;
	uint32_t shards = 0;
	const bool ok = fvc6::decodeFileStreamChunked(data.data(), data.size(), noopVisit, nullptr,
		262144, &notes, &shards);
	const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
	std::printf("ok=%d notes=%llu shards=%u wall=%.6f\n", ok ? 1 : 0,
		(unsigned long long)notes, shards, wall);
	std::printf("parseRow=%.6f bwtTotal=%.6f bwtWalk=%.6f bwtTicks=%.6f initFused=%.6f hybridTotal=%.6f idInit=%.6f decodeEmit=%.6f chunkDecode=%.6f chunkEmit=%.6f chunks=%llu\n",
		fvc6::gProbeParseRow, fvc6::gProbeBwtTotal, fvc6::gProbeBwtWalk,
		fvc6::gProbeBwtTicks, fvc6::gProbeInitFused,
		fvc6::gProbeHybridTotal, fvc6::gProbeInitFused - fvc6::gProbeParseRow,
		fvc6::gProbeHybridTotal - fvc6::gProbeInitFused,
		fvc6::gProbeChunkDecode, fvc6::gProbeChunkEmit, (unsigned long long)fvc6::gProbeChunks);
	std::printf("pre=%.6f team=%.6f post=%.6f\n", fvc6::gProbePre, fvc6::gProbeTeam, fvc6::gProbePost);
	std::printf("runs=%llu steps=%llu single=%llu batch=%llu batchBytes=%llu fallback=%llu\n",
		(unsigned long long)fvc6::gProbeBwtRuns, (unsigned long long)fvc6::gProbeBwtSteps,
		(unsigned long long)fvc6::gProbeBwtSingle, (unsigned long long)fvc6::gProbeBwtBatch,
		(unsigned long long)fvc6::gProbeBwtBatchBytes, (unsigned long long)fvc6::gProbeBwtFallback);
	return ok ? 0 : 1;
}
