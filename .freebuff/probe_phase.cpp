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
	double bwtTime = 0, idTime = 0, ensureTime = 0, totalInit = 0;
	DecodeScratch scratch;
	static FusedRowTicks rowInfo;
	FusedShardDecoder dec;
	for (uint32_t si = 0; si < pf.hdr.shardCount; ++si) {
		ParsedFileShardRecord rec;
		if (!fileShardRecordFromDir(pf, data, si, rec)) return 3;
		if (rec.denseCount == 0) continue;
		ParsedFileShardRecord drec;
		if (!parseFileShardRecord(rec.denseBody, (size_t)rec.denseBytes, drec)) return 4;
		const FileShardMeta& m = drec.meta;
		const size_t metaBytes = constMetaBytes(m.constMask);
		const uint8_t* body = drec.body;
		uint32_t cIdx = 0, cType = 0, cLane = 0;
		{
			size_t mo = 0;
			if (m.constMask & 1u) { std::memcpy(&cIdx, body + mo, 4); mo += 4; }
			if (m.constMask & 2u) {
				cType = (uint32_t)body[mo] | ((uint32_t)body[mo + 1] << 8) | ((uint32_t)body[mo + 2] << 16);
				mo += 3;
			}
			if (m.constMask & 4u) { cLane = body[mo]; mo += 1; }
		}
		const uint8_t* ps = body + metaBytes;
		const uint8_t* ds = ps + m.posBytes;
		const uint8_t* is = ds + m.durBytes;
		const uint8_t* ls = is + m.idxBytes;
		const size_t n = (size_t)drec.noteCount;
		const bool idxConst = (m.constMask & 1u) != 0;
		const bool laneConst = (m.constMask & 4u) != 0;
		{
			int64_t firstDelta = 0; uint64_t gapValue = 0;
			int64_t baseTick = 0;
			tickOfPos(rec.meta.basePos, baseTick);
			const auto t0 = clk::now();
			const bool single = parseConstTickSingleRows(ps, (size_t)m.posBytes, n, firstDelta, gapValue);
			if (!single) {
				rowInfo.ticks.clear(); rowInfo.starts.clear();
				// mimic cache reuse but without dec swap
				const bool ok = parseBwtRowTicks(ps, (size_t)m.posBytes, n, baseTick, rowInfo);
				if (!ok) { std::printf("parse fail %u\n", si); return 5; }
			}
			bwtTime += secs(t0);
		}
		{
			const auto t0 = clk::now();
			if (!scratch.ensure(n)) return 6;
			ensureTime += secs(t0);
			const auto t1 = clk::now();
			if (!FusedShardDecoder::decodeIdPlanes(is, (size_t)m.idxBytes, ls, (size_t)m.laneBytes,
					n, &scratch, 0, idxConst, (uint8_t)cIdx, laneConst, (uint8_t)cLane)) {
				std::printf("decodeId fail %u\n", si); return 7;
			}
			idTime += secs(t1);
		}
		{
			const auto t0 = clk::now();
			if (initFusedFileShard(drec, rec.meta.basePos, dec, &scratch, 0, false) != 1) {
				std::printf("init fail %u\n", si); return 8;
			}
			totalInit += secs(t0);
		}
	}
	std::printf("bwtParse=%.3f ensure=%.3f idDecode=%.3f totalInit=%.3f scratchCap=%zu\n",
		bwtTime, ensureTime, idTime, totalInit, scratch.capacity);
	return 0;
}
