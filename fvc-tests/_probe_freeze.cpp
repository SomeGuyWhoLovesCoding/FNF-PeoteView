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
	const double gap = 0.00005;
	core_setEditorMode(false);
	core_loadChart(path);
	std::printf("length=%lld\n", (long long)core_getLength());
	double tAll = msNow();
	int64_t heads = 0;
	int64_t notes = 0;
	int slowCount = 0;
	int rc = core_judgePrepare(0.0, gap);
	std::printf("judgePrepare=%d %.2f ms\n", rc, msNow() - tAll);
	while (core_judgeNext()) {
		const int64_t id = core_judgeId();
		const double pos = core_judgePos();
		double a = msNow();
		core_setJudgeState(id, 1);
		double b = msNow();
		const int64_t f = core_judgeResolveFollowers(id, gap, 1);
		double c = msNow();
		notes += f + 1;
		++heads;
		if (b - a > 0.5 || c - b > 0.5) {
			if (slowCount < 60) {
				std::printf("slow head=%lld pos=%.6f id=%lld followers=%lld set=%.2fms res=%.2fms\n",
					(long long)heads, pos, (long long)id, (long long)f, b - a, c - b);
				std::fflush(stdout);
			}
			++slowCount;
		}
	}
	double now = msNow();
	std::printf("done heads=%lld notes=%lld total=%.1fms slow=%d\n",
		(long long)heads, (long long)notes, now - tAll, slowCount);
	return 0;
}
