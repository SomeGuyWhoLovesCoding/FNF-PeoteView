// Temporary whole-chart verification for the v4 chart core: load the
// 2.35M-note spam chart, read every note forward then backward, report
// warm/open note counts and process working set. Not part of the build.
#include "src/underlying/data/chart/chart_file_core.cpp"
#include <cstdio>
#include <windows.h>
#include <psapi.h>
#pragma comment(lib, "psapi.lib")

static double wsMB() {
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    if (!GetProcessMemoryInfo(GetCurrentProcess(),
            (PROCESS_MEMORY_COUNTERS*)&pmc, sizeof(pmc))) return -1.0;
    return (double)pmc.WorkingSetSize / 1048576.0;
}
static double privMB() {
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    if (!GetProcessMemoryInfo(GetCurrentProcess(),
            (PROCESS_MEMORY_COUNTERS*)&pmc, sizeof(pmc))) return -1.0;
    return (double)pmc.PrivateUsage / 1048576.0;
}

int main() {
    const char* path = "bin/windows/bin/assets/songs/a-random-bambi-fantrack/chart.fvc";
    core_destroyChart();
    const double wsBase = wsMB();
    core_loadChart(path);
    const int64_t n = core_getLength();
    ShardedNoteStore* st = core_testStore();
    std::printf("loaded notes=%lld segments=%zu wsBase=%.1fMB ws=%.1fMB priv=%.1fMB\n",
        (long long)n, st ? st->segmentCount() : (size_t)0, wsBase, wsMB(), privMB());

    uint64_t acc = 0;
    int64_t bad = 0;
    for (int64_t i = 0; i < n; ++i) {
        double p = 0, d = 0; uint64_t k = 0;
        if (!core_getNoteFields(i, p, d, k)) {
            ++bad;
            if (bad <= 4) std::printf("read fail at %lld\n", (long long)i);
            continue;
        }
        acc += (uint64_t)(p * 1000000.0) ^ k;
    }
    std::printf("forward all: acc=%llu bad=%lld warm=%lld open=%lld ws=%.1fMB priv=%.1fMB\n",
        (unsigned long long)acc, (long long)bad,
        (long long)core_getWarmNoteCount(), (long long)core_getOpenNoteCount(), wsMB(), privMB());

    for (int64_t i = n; i-- > 0; ) {
        double p = 0, d = 0; uint64_t k = 0;
        if (!core_getNoteFields(i, p, d, k)) ++bad;
        acc ^= (uint64_t)(p * 1000000.0) ^ k;
    }
    std::printf("backward all: acc=%llu bad=%lld warm=%lld open=%lld ws=%.1fMB priv=%.1fMB\n",
        (unsigned long long)acc, (long long)bad,
        (long long)core_getWarmNoteCount(), (long long)core_getOpenNoteCount(), wsMB(), privMB());

    if (st) st->forceCloseAll();
    std::printf("closed all: warm=%lld open=%lld ws=%.1fMB priv=%.1fMB\n",
        (long long)core_getWarmNoteCount(), (long long)core_getOpenNoteCount(), wsMB(), privMB());

    core_destroyChart();
    std::printf(bad == 0 ? "FULL READ TEST: all notes read\n" : "FULL READ TEST: %lld failures\n", (long long)bad);
    return bad ? 1 : 0;
}
