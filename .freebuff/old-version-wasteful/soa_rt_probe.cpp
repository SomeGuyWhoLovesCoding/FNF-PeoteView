#define CHART_FILE_TEST
#define CHART_FILE_NO_TRANSPILER
#include "../src/underlying/data/chart/chart_file_core.cpp"
#include <cstdio>
#include <ctime>
#include <vector>

static double cpuSec() { return (double)std::clock() / (double)CLOCKS_PER_SEC; }

int main(int argc, char** argv) {
	const char* path = argc > 1 ? argv[1] : "bin/windows/bin/assets/songs/a-random-bambi-fantrack/chart.fvc";
	core_loadChart(path);
	const int64_t n = core_getLength();
	std::printf("chart=%s notes=%lld\n", path, (long long)n);
	if (n <= 0) return 2;
	const int64_t sizes[] = { 64, 256, 1024, 4096, 65536, 262144 };
	for (int si = 0; si < 6; ++si) {
		int64_t count = sizes[si];
		if (count > n) count = n;
		const int64_t start = n > count * 2 ? n / 2 : 0;
		double t0 = cpuSec();
		const int64_t got = core_soaPrepare(start, count, true);
		const double enc = cpuSec() - t0;
		if (got != count) { std::printf("count %lld got %lld\n", (long long)count, (long long)got); return 3; }
		const double* flat = core_soaFlat();
		const uint64_t elems = core_soaElemCount();
		double t1 = cpuSec();
		NoteSoaReader rd;
		rd.reset(flat, elems);
		if (!rd.ok) { std::printf("reset failed\n"); return 4; }
		double sink = 0.0;
		NoteSoaNote q;
		for (int64_t k = 0; k < count; ++k) {
			if (!rd.next(q)) { std::printf("next failed at %lld\n", (long long)k); return 5; }
			sink += q.pos + q.dur;
		}
		const double dec = cpuSec() - t1;
		std::printf("count=%lld bytesPerNote=%.3f bytes=%llu ranges=%llu commands=%llu encode=%.3f ms decode=%.3f ms sink=%.3f\n",
			(long long)count, (double)elems * 8.0 / (double)count,
			(unsigned long long)(elems * 8u), (unsigned long long)rd.ranges,
			(unsigned long long)rd.commands, enc * 1e3, dec * 1e3, sink);
	}
	core_destroyChart();
	return 0;
}
