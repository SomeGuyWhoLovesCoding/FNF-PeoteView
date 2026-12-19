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
	using clk = std::chrono::steady_clock;
	auto secs = [](clk::time_point a) { return std::chrono::duration<double>(clk::now() - a).count(); };
	for (uint32_t si : {90u, 180u, 2u}) {
		ParsedFileShardRecord rec;
		fileShardRecordFromDir(pf, data, si, rec);
		ParsedFileShardRecord drec;
		if (!parseFileShardRecord(rec.denseBody, (size_t)rec.denseBytes, drec)) {
			std::printf("shard %u dense parse fail\n", si);
			continue;
		}
		const uint8_t* body = drec.body;
		const size_t metaBytes = constMetaBytes(drec.meta.constMask);
		const uint8_t* ps = body + metaBytes;
		const uint8_t* end = ps + drec.meta.posBytes;
		const uint8_t* p = ps;
		int64_t fd = 0;
		uint64_t rows = 0;
		getSVar(p, end, fd);
		getVar(p, end, rows);
		uint8_t mode = *p++;
		uint64_t cnt = 0, K = 0;
		getVar(p, end, cnt);
		getVar(p, end, K);
		std::vector<uint64_t> pal((size_t)K);
		uint64_t prev = 0;
		for (size_t i = 0; i < (size_t)K; ++i) {
			uint64_t dv = 0;
			getVar(p, end, dv);
			uint64_t v = i ? prev + dv : dv;
			pal[i] = v;
			prev = v;
		}
		uint64_t primary = 0;
		if (K > 1) getVar(p, end, primary);
		const size_t gapLen = (size_t)rows - 1;
		std::vector<uint8_t> syms(gapLen, 0);
		const auto t0 = clk::now();
		ArithCoder ac;
		ac.decInit(p, end);
		bool ok = bwtReadGapRanks(ac, gapLen, (uint32_t)K, primary, syms);
		const double bwtSec = secs(t0);
		uint64_t hist[8] = {};
		for (size_t i = 0; i < gapLen && i < 2000000; ++i) if (syms[i] < 8) ++hist[syms[i]];
		std::printf("shard %u denseN=%llu rows=%llu cnt=%llu K=%llu mode=0x%02x bwtOk=%d bwtSec=%.4f gapBytes=%zu syms0..5=%u,%u,%u,%u,%u,%u hist0=%llu hist1=%llu\n",
			si, (unsigned long long)rec.denseCount, (unsigned long long)rows,
			(unsigned long long)cnt, (unsigned long long)K, (unsigned)mode, (int)ok, bwtSec,
			gapLen, syms[0], syms[1], syms[2], syms[3], syms[4], syms[5],
			(unsigned long long)hist[0], (unsigned long long)hist[1]);
		const auto t1 = clk::now();
		std::vector<int64_t> ticks((size_t)rows);
		int64_t tick = 0;
		for (size_t i = 0; i < (size_t)rows; ++i) {
			ticks[i] = tick;
			if (i < gapLen) tick += (int64_t)pal[syms[i]];
		}
		std::printf("  prefixSec=%.4f\n", secs(t1));
		const auto t2 = clk::now();
		std::vector<double> out((size_t)rows);
		for (size_t i = 0; i < (size_t)rows; ++i) out[i] = posOfTick(ticks[i]);
		std::printf("  posSec=%.4f\n", secs(t2));
	}
	return 0;
}
