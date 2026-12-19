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
	ParsedFile pf;
	if (!parseFile(map.data(), map.size(), pf)) return 2;
	ParsedFileShardRecord rec, drec;
	fileShardRecordFromDir(pf, map.data(), 90, rec);
	parseFileShardRecord(rec.denseBody, (size_t)rec.denseBytes, drec);
	const size_t metaBytes = constMetaBytes(drec.meta.constMask);
	const uint8_t* ps = drec.body + metaBytes;
	const uint8_t* end = ps + drec.meta.posBytes;
	const uint8_t* p = ps;
	int64_t fd = 0; uint64_t rows = 0, cnt = 0, K = 0, primary = 0;
	getSVar(p, end, fd); getVar(p, end, rows); ++p;
	getVar(p, end, cnt); getVar(p, end, K);
	uint64_t prev = 0, gapPal[64] = {};
	for (size_t i = 0; i < (size_t)K; ++i) {
		uint64_t dv = 0; getVar(p, end, dv);
		gapPal[i] = i ? prev + dv : dv; prev = gapPal[i];
	}
	getVar(p, end, primary);
	const size_t gapLen = (size_t)rows - 1;
	const size_t m = gapLen + 1;
	using clk = std::chrono::steady_clock;
	auto secs = [](clk::time_point a) { return std::chrono::duration<double>(clk::now() - a).count(); };
	const auto t0 = clk::now();
	ArithCoder ac;
	ac.decInit(p, end);
	uint16_t pUnary[64], pRem[64];
	for (int i = 0; i < 64; ++i) { pUnary[i] = 32768u; pRem[i] = 32768u; }
	Tree16 nz;
	nz.init(1, (uint32_t)K);
	std::vector<uint8_t> Lbuf(m);
	uint8_t mtf[66];
	for (uint32_t i = 0; i <= (uint32_t)K; ++i) mtf[i] = (uint8_t)i;
	size_t at = 0;
	uint64_t runs = 0, nzCount = 0, unaryBits = 0, remBits = 0;
	while (at < m) {
		uint64_t run = 0;
		if (!bwtGetGamma(ac, pUnary, pRem, run)) return 3;
		++runs;
		if (run > (uint64_t)(m - at)) return 4;
		if (run) { std::memset(Lbuf.data() + at, mtf[0], (size_t)run); at += (size_t)run; }
		if (at == m) break;
		uint32_t nzSym = 0;
		if (!nz.get(ac, 0, nzSym) || nzSym >= (uint32_t)K) return 5;
		++nzCount;
		const uint32_t j = nzSym + 1u;
		const uint8_t v = mtf[j];
		for (uint32_t q = j; q > 0; --q) mtf[q] = mtf[q - 1];
		mtf[0] = v;
		Lbuf[at++] = v;
	}
	const double decodeSec = secs(t0);
	const auto t1 = clk::now();
	uint64_t count[68] = {};
	for (size_t i = 0; i < m; ++i) ++count[Lbuf[i]];
	uint64_t sum = 0;
	for (uint32_t c = 0; c <= (uint32_t)K; ++c) { const uint64_t t = count[c]; count[c] = sum; sum += t; }
	std::vector<uint64_t> nextBuf(m);
	for (size_t i = 0; i < m; ++i) nextBuf[i] = count[Lbuf[i]]++;
	const double buildSec = secs(t1);
	const auto t2 = clk::now();
	std::vector<uint8_t> syms(gapLen);
	uint64_t row = primary;
	uint64_t check = 0;
	for (size_t k = m; k-- > 0;) {
		if (row >= (uint64_t)m) return 6;
		const uint8_t v = Lbuf[(size_t)row];
		if (k != m - 1) { syms[k] = (uint8_t)(v - 1u); check += syms[k]; }
		row = nextBuf[(size_t)row];
	}
	const double inverseSec = secs(t2);
	std::printf("gapLen=%zu runs=%llu nzCount=%llu decodeLbuf=%.4f buildNext=%.4f inverse=%.4f total=%.4f check=%llu acBad=%d\n",
		gapLen, (unsigned long long)runs, (unsigned long long)nzCount, decodeSec, buildSec, inverseSec,
		decodeSec + buildSec + inverseSec, (unsigned long long)check, (int)ac.bad());
	return 0;
}
