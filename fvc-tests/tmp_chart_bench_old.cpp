#include "../fvc-tests/_oldchart/src/underlying/data/chart/chart_file_core.cpp"
#include <chrono>
#include <cstdio>
#include <psapi.h>

static double now() {
	return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
static double mb(size_t bytes) { return (double)bytes / (1024.0 * 1024.0); }
static void mem(const char* label) {
	PROCESS_MEMORY_COUNTERS pmc{};
	GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc));
	std::printf("%s working=%.1f MiB peak=%.1f MiB\n", label,
		mb(pmc.WorkingSetSize), mb(pmc.PeakWorkingSetSize));
}

int main() {
	const char* path = "../bin/windows/bin/assets/songs/a-random-bambi-fantrack/chart-monster.fvc";
	mem("baseline");
	double t0 = now();
	core_loadChart(path);
	double t1 = now();
	double p = 0, d = 0; uint64_t k = 0;
	const int64_t n = core_getLength();
	std::printf("load: notes=%lld wall=%.4f s\n", (long long)n, t1 - t0);
	mem("after load");
	t0 = now();
	const bool ok0 = core_getNoteFields(0, p, d, k);
	double t2 = now();
	std::printf("first read: ok=%d pos=%.12f dur=%.12f kind=0x%llX wall=%.4f s\n",
		ok0 ? 1 : 0, p, d, (unsigned long long)k, t2 - t0);
	mem("after first read");
	t0 = now();
	const bool okLast = core_getNoteFields(n - 1, p, d, k);
	double t3 = now();
	std::printf("last read: ok=%d pos=%.12f dur=%.12f kind=0x%llX wall=%.4f s\n",
		okLast ? 1 : 0, p, d, (unsigned long long)k, t3 - t0);
	mem("after last read");
	core_destroyChart();
	return 0;
}
