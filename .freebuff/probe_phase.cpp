#define CHART_FILE_TEST
#define CHART_FILE_NO_TRANSPILER
#include "../src/underlying/data/chart/chart_file_core.cpp"
#include <chrono>
#include <cstdio>
#include <vector>

using namespace fvc6;
using clk = std::chrono::steady_clock;
static double secs(clk::time_point a) { return std::chrono::duration<double>(clk::now() - a).count(); }

int main() {
	MappedFile map;
	if (!map.open("bin/windows/bin/assets/songs/a-random-bambi-fantrack/chart-spam-768.fvc")) return 1;
	const uint8_t* data = map.data();
	const size_t size = map.size();
	ParsedFile pf;
	if (!parseFile(data, size, pf)) return 2;
	double inlineTime = 0, bufferedTime = 0, bwtTime = 0;
	int inlineOk = 0, bufferedOk = 0, fails = 0;
	for (uint32_t si = 0; si < pf.hdr.shardCount; ++si) {
		ParsedFileShardRecord rec;
		if (!fileShardRecordFromDir(pf, data, si, rec)) return 3;
		if (rec.denseCount == 0) continue;
		ParsedFileShardRecord drec;
		if (!parseFileShardRecord(rec.denseBody, (size_t)rec.denseBytes, drec)) return 4;
		const size_t metaBytes = constMetaBytes(drec.meta.constMask);
		const uint8_t* ps = drec.body + metaBytes;
		{
			FusedRowTicks ri;
			int64_t bt = 0;
			tickOfPos(rec.meta.basePos, bt);
			int64_t fdl = 0;
			uint64_t gv = 0;
			const auto t = clk::now();
			const bool ok = parseConstTickSingleRows(ps, (size_t)drec.meta.posBytes,
					(size_t)drec.noteCount, fdl, gv)
				|| parseBwtRowTicks(ps, (size_t)drec.meta.posBytes, (size_t)drec.noteCount, bt, ri);
			bwtTime += secs(t);
			if (!ok) ++fails;
		}
		{
			FusedShardDecoder dec;
			const auto t = clk::now();
			const int fs = initFusedFileShard(drec, rec.meta.basePos, dec, nullptr, 0, true);
			inlineTime += secs(t);
			if (fs == 1) ++inlineOk;
		}
		{
			FusedShardDecoder dec;
			DecodeScratch sc;
			const auto t = clk::now();
			const int fs = initFusedFileShard(drec, rec.meta.basePos, dec, &sc, 0, false);
			bufferedTime += secs(t);
			if (fs == 1) ++bufferedOk;
			else if (fails++ < 8) {
				const uint8_t* is = drec.body + constMetaBytes(drec.meta.constMask) + drec.meta.posBytes + drec.meta.durBytes;
				std::printf("fail shard=%u cm=%02x idxBytes=%llu idx=", si, drec.meta.constMask, (unsigned long long)drec.meta.idxBytes);
				for (size_t q = 0; q < drec.meta.idxBytes && q < 20; ++q) std::printf("%02x", is[q]);
				if (drec.meta.idxBytes >= 2 && is[0] == kPlaneLzpMode) {
					const uint8_t meta = is[1];
					const uint32_t pc = (meta >> 6), cnt = (meta & 0x3Fu) + 1u;
					std::printf(" lzpPalMode=%u cnt=%u", pc, cnt);
					if (pc == 1) {
						const uint8_t* p = is + 2; const uint8_t* e2 = is + drec.meta.idxBytes;
						uint64_t v = 0;
						std::printf(" pal=");
						if (getVar(p, e2, v)) {
							std::printf("%llu", (unsigned long long)v);
							for (uint32_t k = 1; k < cnt; ++k) {
								uint64_t d = 0; getVar(p, e2, d); v += d;
								std::printf(",%llu", (unsigned long long)v);
							}
						}
					}
				}
				std::printf("\n");
			}
		}
	}
	std::printf("bwt=%.3f s inline=%.3f s(%d) buffered=%.3f s(%d) fails=%d\n",
		bwtTime, inlineTime, inlineOk, bufferedTime, bufferedOk, fails);
	return 0;
}
