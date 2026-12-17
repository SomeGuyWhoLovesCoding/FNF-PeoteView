#define CHART_FILE_TEST
#define CHART_FILE_NO_TRANSPILER
#include "../../src/underlying/data/chart/chart_file_core.cpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>

static double nowSec() {
	using clock = std::chrono::steady_clock;
	static const clock::time_point start = clock::now();
	return std::chrono::duration<double>(clock::now() - start).count();
}

static double timeIt(int iters, const std::function<void(int)>& fn) {
	fn(0);
	const double t0 = nowSec();
	for (int i = 0; i < iters; ++i) fn(i);
	return (nowSec() - t0) * 1e6 / (double)iters;
}

int main(int argc, char** argv) {
	if (argc < 2) { std::printf("usage: find_bench <chart.fvc> [tol] [iters]\n"); return 2; }
	const char* path = argv[1];
	const double tol = argc > 2 ? std::atof(argv[2]) : 0.005;
	const int iters = argc > 3 ? std::atoi(argv[3]) : 50;
	const double tLoad = nowSec();
	core_loadChart(path);
	const double loadMs = (nowSec() - tLoad) * 1000.0;
	const int64_t len = core_getLength();
	if (len <= 0) { std::printf("load failed: %s\n", path); return 1; }
	core_setEditorMode(true);
	const int64_t target = len * 47 / 100;
	double p0 = 0, d0 = 0;
	uint64_t k0 = 0;
	core_getNoteFields(target, p0, d0, k0);
	const uint32_t idx0 = (uint32_t)(k0 >> 32);
	const uint32_t laneRaw = (uint32_t)(k0 & 0xFFu);
	const uint32_t type0 = (uint32_t)((k0 >> 8) & 0xFFFFFFu);
	const int strum = 4;
	std::printf("file=%s len=%lld load=%.2f ms target=%lld pos=%.9f idx=%u lane=%u type=%u tol=%.6f\n",
		path, (long long)len, loadMs, (long long)target, p0, idx0, laneRaw, type0, tol);

	// Warm shard already via getNoteFields. Extra sample note inside same shard.
	const int64_t target2 = target + 1234 < len ? target + 1234 : target - 1234;
	double p2 = 0, d2 = 0;
	uint64_t k2 = 0;
	core_getNoteFields(target2, p2, d2, k2);
	const uint32_t idx2 = (uint32_t)(k2 >> 32);
	const uint32_t lane2Raw = (uint32_t)(k2 & 0xFFu);
	const uint32_t lane2 = lane2Raw < (uint32_t)strum ? lane2Raw : (uint32_t)(strum - 1);

	volatile int64_t sink = 0;
	const double atUs = timeIt(iters, [&](int) {
		sink += core_findNoteAt((int32_t)idx0, (int32_t)(laneRaw < (uint32_t)strum ? laneRaw : (uint32_t)(strum - 1)),
			p0, strum);
	});
	const double slotUs = timeIt(iters, [&](int) {
		sink += core_findNoteAtSlot((int32_t)idx0, (int32_t)laneRaw, p0);
	});
	const double atMissUs = timeIt(iters, [&](int) {
		sink += core_findNoteAt((int32_t)(idx0 + 1000000u), (int32_t)laneRaw, p0, strum);
	});
	const double nearExactUs = timeIt(iters, [&](int) {
		sink += core_findNoteNear((int32_t)idx2, (int32_t)lane2, p2, tol, strum);
	});
	const double nearMissUs = timeIt(std::max(5, iters / 5), [&](int) {
		sink += core_findNoteNear((int32_t)(idx2 + 1000000u), (int32_t)lane2, p2, tol, strum);
	});
	int64_t nearCount = 0;
	const double notesNearUs = timeIt(std::max(5, iters / 5), [&](int) {
		nearCount = core_findNotesNear((int32_t)idx2, (int32_t)lane2, p2, tol, strum);
		sink += nearCount;
	});
	std::printf("warm us/call: findAt=%.3f slot=%.3f atMiss=%.3f nearExact=%.3f nearMiss=%.3f notesNear=%.3f (lastCount=%lld) sink=%lld\n",
		atUs, slotUs, atMissUs, nearExactUs, nearMissUs, notesNearUs, (long long)nearCount, (long long)sink);
	core_destroyChart();
	return 0;
}
