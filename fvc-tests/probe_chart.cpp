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

int main(int argc, char** argv) {
	const char* path = argc > 1 ? argv[1] : "probe_chart.fvc";
	std::printf("load start\n");
	double t0 = msNow();
	core_setEditorMode(true);
	core_loadChart(path);
	std::printf("load done in %.1f ms\n", msNow() - t0);
	std::printf("length=%lld spamCount=%d\n", (long long)core_getLength(), core_editorSpamCount());
	for (int i = 0; i < core_editorSpamCount(); ++i) {
		std::printf(" marker %d: id=%lld base=%.17g step=%.17g dur=%.17g count=%.17g idx=%d type=%d lane=%d\n",
			i, (long long)core_editorSpamIdAt(i), core_editorSpamBasePosAt(i),
			core_editorSpamStepAt(i), core_editorSpamDurAt(i), core_editorSpamCountAt(i),
			core_editorSpamIndexAt(i), core_editorSpamTypeAt(i), core_editorSpamLaneAt(i));
	}
	t0 = msNow();
	for (int i = 0; i < core_editorSpamCount(); ++i) {
		volatile double s = core_editorSpamStepAt(i);
		volatile double c = core_editorSpamCountAt(i);
		(void)s; (void)c;
	}
	std::printf("field reads in %.3f ms\n", msNow() - t0);
	t0 = msNow();
	core_editorSelectAll();
	std::printf("selectAll in %.1f ms size=%lld\n", msNow() - t0, (long long)core_editorSelectionSize());
	t0 = msNow();
	int64_t prep = core_timePrepare(0.0, 10.0, 0.00005);
	std::printf("timePrepare in %.1f ms -> %lld\n", msNow() - t0, (long long)prep);
	t0 = msNow();
	int emitted = 0;
	while (core_timeNext() && emitted < 20) {
		++emitted;
		std::printf("  note %d id=%lld pos=%.9f skip=[%lld,%lld]\n", emitted,
			(long long)core_timeId(), core_timePos(), (long long)core_timeSkipLo(), (long long)core_timeSkipHi());
	}
	std::printf("timeNext x%d in %.1f ms\n", emitted, msNow() - t0);
	return 0;
}
