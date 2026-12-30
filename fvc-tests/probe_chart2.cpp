#define _CRT_SECURE_NO_WARNINGS
#define CHART_FILE_TEST
#define CHART_FILE_NO_TRANSPILER
#include "../src/underlying/data/chart/chart_file_core.cpp"

#include <chrono>
#include <cstdio>
#include <string>

static double msNow() {
	using namespace std::chrono;
	return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}

static void runGame(const char* path) {
	std::printf("== game ==\n");
	double t0 = msNow();
	core_setEditorMode(false);
	core_loadChart(path);
	std::printf("load %.2f ms length=%lld spam=%d\n", msNow() - t0,
		(long long)core_getLength(), core_editorSpamCount());
	t0 = msNow();
	int64_t prep = core_timePrepare(0.0, 10.0, 0.00005);
	std::printf("timePrepare(0,10) %.2f ms -> %lld\n", msNow() - t0, (long long)prep);
	t0 = msNow();
	int emitted = 0;
	while (core_timeNext()) {
		++emitted;
		if (emitted <= 10)
			std::printf("  note %d id=%lld pos=%.9f skip=[%lld,%lld]\n", emitted,
				(long long)core_timeId(), core_timePos(),
				(long long)core_timeSkipLo(), (long long)core_timeSkipHi());
		if (emitted > 2000000) { std::printf("  ABORT too many emitted\n"); break; }
	}
	std::printf("timeNext x%d %.2f ms\n", emitted, msNow() - t0);
	for (double base : {1.7, 2.1, 2.5, 2.8, 3.1}) {
		t0 = msNow();
		prep = core_timePrepare(base, base + 0.5, 0.00005);
		int n = 0;
		while (core_timeNext() && n < 100000) ++n;
		std::printf("window [%.2f,%.2f): prep=%lld emitted=%d skippedBytes=%zu %.2f ms\n",
			base, base + 0.5, (long long)prep, n,
			core_testStore() ? core_testStore()->debugSkipBitBytes() : 0, msNow() - t0);
	}
}

int main(int argc, char** argv) {
	const char* path = argc > 1 ? argv[1] : "probe_chart.fvc";
	std::printf("argc=%d\n", argc);
	std::printf("load editor\n");
	double t0 = msNow();
	core_setEditorMode(true);
	core_loadChart(path);
	std::printf("load %.2f ms length=%lld spamCount=%d\n", msNow() - t0,
		(long long)core_getLength(), core_editorSpamCount());
	for (int i = 0; i < core_editorSpamCount(); ++i) {
		std::printf(" marker %d: id=%lld base=%.17g step=%.17g dur=%.17g count=%.17g idx=%d type=%d lane=%d\n",
			i, (long long)core_editorSpamIdAt(i), core_editorSpamBasePosAt(i),
			core_editorSpamStepAt(i), core_editorSpamDurAt(i), core_editorSpamCountAt(i),
			core_editorSpamIndexAt(i), core_editorSpamTypeAt(i), core_editorSpamLaneAt(i));
	}
	runGame(path);
	return 0;
}
