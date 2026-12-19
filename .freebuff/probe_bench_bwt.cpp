#define CHART_FILE_TEST
#define CHART_FILE_NO_TRANSPILER
#include "../src/underlying/data/chart/chart_file_core.cpp"
#include <chrono>
#include <cstdio>
#include <vector>

using namespace fvc6;
using clk = std::chrono::steady_clock;
static double secs(clk::time_point a) { return std::chrono::duration<double>(clk::now() - a).count(); }

struct Stats {
	double decTime = 0, walkTime = 0, stdTime = 0;
	size_t runs = 0, fastIters = 0;
	bool fast = false;
	size_t m = 0;
};

static bool bwtProbe(ArithCoder& ac, size_t gapLen, uint32_t K, uint64_t primary,
		std::vector<uint8_t>& syms, Stats& st) {
	if (K < 2 || K > 64) return false;
	const size_t m = gapLen + 1u;
	if (primary >= (uint64_t)m || m < 2) return false;
	st.m = m;
	uint16_t pUnary[64], pRem[64];
	for (int i = 0; i < 64; ++i) { pUnary[i] = 32768u; pRem[i] = 32768u; }
	Tree16 nz;
	nz.init(1, K);
	static thread_local std::vector<uint8_t> Lbuf;
	Lbuf.resize(m);
	uint8_t mtf[66];
	for (uint32_t i = 0; i <= K; ++i) mtf[i] = (uint8_t)i;
	struct LRun { size_t start; size_t len; uint8_t v; };
	std::vector<LRun> runs;
	runs.reserve(64);
	auto addRun = [&](size_t start, size_t len, uint8_t v) {
		if (len == 0) return;
		if (!runs.empty() && runs.back().v == v && runs.back().start + runs.back().len == start)
			runs.back().len += len;
		else runs.push_back(LRun{ start, len, v });
	};
	const auto t0 = clk::now();
	size_t at = 0;
	while (at < m) {
		uint64_t run = 0;
		if (!bwtGetGamma(ac, pUnary, pRem, run)) return false;
		if (run > (uint64_t)(m - at)) return false;
		if (run) {
			std::memset(Lbuf.data() + at, mtf[0], (size_t)run);
			addRun(at, (size_t)run, mtf[0]);
			at += (size_t)run;
		}
		if (at == m) break;
		uint32_t nzSym = 0;
		if (!nz.get(ac, 0, nzSym) || nzSym >= K) return false;
		const uint32_t j = nzSym + 1u;
		if (j > K) return false;
		const uint8_t v = mtf[j];
		for (uint32_t q = j; q > 0; --q) mtf[q] = mtf[q - 1];
		mtf[0] = v;
		Lbuf[at] = v;
		addRun(at, 1, v);
		++at;
	}
	st.decTime = secs(t0);
	st.runs = runs.size();
	if (ac.bad()) return false;
	const auto t1 = clk::now();
	uint64_t count[68] = {};
	for (const LRun& r : runs) {
		if (r.v > K) return false;
		if (r.len > m - count[r.v]) return false;
		count[r.v] += r.len;
	}
	uint64_t sum = 0;
	for (uint32_t c = 0; c <= K; ++c) {
		const uint64_t t = count[c];
		count[c] = sum;
		sum += t;
	}
	if (sum != (uint64_t)m) return false;
	syms.resize(gapLen);
	std::vector<uint8_t> symsStd(gapLen);
	{
		const auto ts = clk::now();
		static thread_local std::vector<uint32_t> nextBuf32;
		nextBuf32.resize(m);
		uint64_t cnt2[68];
		std::memcpy(cnt2, count, sizeof(cnt2));
		for (size_t i = 0; i < m; ++i) nextBuf32[i] = (uint32_t)cnt2[Lbuf[i]]++;
		uint32_t row32 = (uint32_t)primary;
		for (size_t k = m; k-- > 0;) {
			const uint8_t v = Lbuf[row32];
			if (k == m - 1) { if (v != 0) return false; }
			else { if (v == 0 || v > K) return false; symsStd[k] = (uint8_t)(v - 1u); }
			row32 = nextBuf32[row32];
		}
		st.stdTime = secs(ts);
	}
	if (runs.size() <= 4096u && m > 4096u) {
		st.fast = true;
		std::vector<int64_t> delta(runs.size());
		uint64_t occ[68] = {};
		for (size_t i = 0; i < runs.size(); ++i) {
			const LRun& r = runs[i];
			delta[i] = (int64_t)count[r.v] + (int64_t)occ[r.v] - (int64_t)r.start;
			occ[r.v] += r.len;
		}
		auto findRun = [&](size_t pos) -> size_t {
			size_t lo = 0, hi = runs.size();
			while (lo + 1u < hi) {
				const size_t mid = lo + (hi - lo) / 2u;
				if (runs[mid].start <= pos) lo = mid; else hi = mid;
			}
			return (runs[lo].start <= pos && pos - runs[lo].start < runs[lo].len) ? lo : SIZE_MAX;
		};
		const size_t startRun = findRun((size_t)primary);
		if (startRun == SIZE_MAX || runs[startRun].v != 0) return false;
		const int64_t firstNext = (int64_t)primary + delta[startRun];
		if (firstNext < 0 || (uint64_t)firstNext >= (uint64_t)m) return false;
		uint64_t row = (uint64_t)firstNext;
		size_t left = gapLen;
		while (left > 0) {
			++st.fastIters;
			if (row >= (uint64_t)m) return false;
			const size_t ri = findRun((size_t)row);
			if (ri == SIZE_MAX) return false;
			const LRun& r = runs[ri];
			const uint8_t v = r.v;
			if (v == 0 || v > K) return false;
			const int64_t d = delta[ri];
			size_t take = left;
			if (d > 0) {
				const size_t last = r.start + r.len - 1u;
				if (row > last) return false;
				const uint64_t span = (uint64_t)(last - (size_t)row) / (uint64_t)d + 1u;
				if (span < (uint64_t)take) take = (size_t)span;
			} else if (d < 0) {
				if (row < r.start) return false;
				const uint64_t span = ((size_t)row - r.start) / (uint64_t)(-d) + 1u;
				if (span < (uint64_t)take) take = (size_t)span;
			}
			std::memset(syms.data() + (left - take), (int)(v - 1u), take);
			left -= take;
			if (left == 0) break;
			const int64_t nextRow = (int64_t)row + (int64_t)take * d;
			if (nextRow < 0 || (uint64_t)nextRow >= (uint64_t)m) return false;
			row = (uint64_t)nextRow;
		}
		st.walkTime = secs(t1);
		if (!syms.empty() && std::memcmp(syms.data(), symsStd.data(), syms.size()) != 0) { std::printf("MISMATCH\n"); return false; }
		return true;
	}
	static thread_local std::vector<uint64_t> nextBuf;
	nextBuf.resize(m);
	for (size_t i = 0; i < m; ++i) nextBuf[i] = count[Lbuf[i]]++;
	uint64_t row = primary;
	for (size_t k = m; k-- > 0;) {
		if (row >= (uint64_t)m) return false;
		const uint8_t v = Lbuf[(size_t)row];
		if (k == m - 1) { if (v != 0) return false; }
		else { if (v == 0 || v > K) return false; syms[k] = (uint8_t)(v - 1u); }
		row = nextBuf[(size_t)row];
	}
	st.walkTime = secs(t1);
	return true;
}

int main() {
	MappedFile map;
	if (!map.open("bin/windows/bin/assets/songs/a-random-bambi-fantrack/chart-spam-768.fvc")) return 1;
	const uint8_t* data = map.data();
	const size_t size = map.size();
	ParsedFile pf;
	if (!parseFile(data, size, pf)) return 2;
	double decSum = 0, walkSum = 0, total = 0, stdSum = 0;
	size_t fastCount = 0, slowCount = 0, maxRuns = 0;
	uint64_t fastItersSum = 0;
	struct Slow { double sec; uint32_t si; uint64_t rows; size_t runs; size_t m; bool fast; uint64_t iters; double dec; double walk; };
	std::vector<Slow> slows;
	for (uint32_t si = 0; si < pf.hdr.shardCount; ++si) {
		ParsedFileShardRecord rec;
		if (!fileShardRecordFromDir(pf, data, si, rec)) return 3;
		if (rec.denseCount == 0) continue;
		ParsedFileShardRecord drec;
		if (!parseFileShardRecord(rec.denseBody, (size_t)rec.denseBytes, drec)) return 4;
		const uint8_t* ps = drec.body + constMetaBytes(drec.meta.constMask);
		const uint8_t* end = ps + drec.meta.posBytes;
		FusedRowTicks ri;
		int64_t bt = 0; tickOfPos(rec.meta.basePos, bt);
		// Parse with the real parser to get exact BWT params indirectly is hard;
		// instead copy parseBwtRowTicks header steps here.
		const uint8_t* p = ps;
		int64_t fd = 0; uint64_t rv = 0;
		getSVar(p, end, fd); getVar(p, end, rv);
		const size_t r = (size_t)rv;
		const uint8_t modeByte = *p++;
		const uint8_t countMode = (uint8_t)(modeByte & 0x7Fu);
		const bool constCountMode = (countMode == 3);
		if (constCountMode) { uint64_t cc = 0; getVar(p, end, cc); }
		else if (countMode == 0 || countMode == 2) {
			uint64_t pc = 0; getVar(p, end, pc);
			for (uint64_t i = 0; i < pc; ++i) { uint64_t c = 0; getVar(p, end, c); }
			if (countMode == 2) {
				uint64_t rc = 0; getVar(p, end, rc);
				for (uint64_t i = 0; i < rc; ++i) { uint64_t a = 0, b = 0; getVar(p, end, a); getVar(p, end, b); }
			}
		}
		uint64_t kv = 0; getVar(p, end, kv);
		const size_t K = (size_t)kv;
		for (size_t i = 0; i < K; ++i) { uint64_t dv = 0; getVar(p, end, dv); }
		const size_t gapLen = r > 1 ? r - 1 : 0;
		const bool gapBwt = gapLen > 0 && K > 1;
		uint64_t primary = 0;
		if (gapBwt) getVar(p, end, primary);
		if (!gapBwt) continue;
		ArithCoder ac;
		ac.decInit(p, end);
		if (countMode == 0 || countMode == 1 || countMode == 4) {
			// Skip count decode to reach the BWT stream; not exact for timing, so skip these.
			continue;
		}
		std::vector<uint8_t> syms;
		Stats st;
		const auto t0 = clk::now();
		const bool ok = bwtProbe(ac, gapLen, (uint32_t)K, primary, syms, st);
		const double tot = secs(t0);
		if (!ok) { std::printf("bwt fail shard %u\n", si); return 5; }
		decSum += st.decTime; walkSum += st.walkTime; total += tot; stdSum += st.stdTime;
		fastItersSum += st.fastIters;
		if (st.fast) ++fastCount; else ++slowCount;
		if (st.runs > maxRuns) maxRuns = st.runs;
		slows.push_back(Slow{ tot, si, (uint64_t)r, st.runs, st.m, st.fast, st.fastIters, st.decTime, st.walkTime });
	}
	std::printf("bwtTotal=%.3f decSum=%.3f walkSum=%.3f stdSum=%.3f fast=%zu slow=%zu maxRuns=%zu fastIters=%llu\n",
		total, decSum, walkSum, stdSum, fastCount, slowCount, maxRuns, (unsigned long long)fastItersSum);
	for (size_t i = 0; i < slows.size(); ++i) if (slows[i].sec > 0.08) {
		std::printf("slow shard=%u total=%.4f dec=%.4f walk=%.4f rows=%llu runs=%zu m=%zu fast=%d iters=%llu\n",
			slows[i].si, slows[i].sec, slows[i].dec, slows[i].walk,
			(unsigned long long)slows[i].rows, slows[i].runs, slows[i].m,
			slows[i].fast ? 1 : 0, (unsigned long long)slows[i].iters);
	}
	return 0;
}
