// Standalone benchmark for the chart core: single-note edit cost, bulk
// add/remove cost, and process memory on a real chart.
#include "../src/underlying/data/chart/chart_file_core.cpp"

#include <chrono>
#include <windows.h>
#include <psapi.h>

static double nowMs() {
    using clk = std::chrono::steady_clock;
    static const auto start = clk::now();
    return std::chrono::duration<double, std::milli>(clk::now() - start).count();
}

static double memMB() {
    PROCESS_MEMORY_COUNTERS pmc;
    if (!GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc))) return 0.0;
    return (double)pmc.WorkingSetSize / (1024.0 * 1024.0);
}

int main(int argc, char** argv) {
    if (argc < 2) {
        printf("usage: bench_core <chart.fvc> [all|selectall]\n");
        return 1;
    }
    const bool doAll = argc > 2 && std::string(argv[2]) == "all";
    const bool selectAllOnly = argc > 2 && std::string(argv[2]) == "selectall";

    double t0 = nowMs();
    core_loadChart(argv[1]);
    double loadMs = nowMs() - t0;
    int64_t len = core_getLength();
    if (len <= 0) {
        printf("load FAILED or empty: %s\n", argv[1]);
        return 1;
    }
    double last = core_getNote_pos(len - 1);
    printf("load: %.1f ms, len %lld, last %.3f s, mem %.1f MB\n",
        loadMs, (long long)len, last, memMB());

    // Density probe: how many notes share the worst half-snap window?
    // 522 BPM 16th = 28.7 ms, half = 14.35 ms (the findNoteNear tolerance).
    if (!selectAllOnly) {
        int64_t maxCluster = 0;
        double maxClusterPos = 0;
        int64_t j = 0;
        for (int64_t i = 0; i < len; ++i) {
            if (j < i) j = i;
            double p0 = core_getNote_pos(i);
            while (j < len && core_getNote_pos(j) - p0 <= 0.01435) ++j;
            if (j - i > maxCluster) { maxCluster = j - i; maxClusterPos = p0; }
        }
        printf("max half-snap cluster: %lld notes at %.3f s\n",
            (long long)maxCluster, maxClusterPos);
    }

    if (!selectAllOnly) {
        // Sequential read of the whole chart (the gameplay read path).
        t0 = nowMs();
        volatile double sink = 0;
        for (int64_t i = 0; i < len; ++i) sink += core_getNote_pos(i);
        printf("read all: %.1f ms, mem %.1f MB\n", nowMs() - t0, memMB());

        // Ten single inserts at spread positions. Each lands in a shard
        // that the load did not open, so this includes the shard decode.
        double pos[10];
        for (int k = 0; k < 10; ++k) pos[k] = last * (0.05 + 0.09 * k);
        int64_t ids[10];
        t0 = nowMs();
        for (int k = 0; k < 10; ++k)
            ids[k] = core_addNote(pos[k], 0.2, k % 4, 1, 0);
        printf("10 cold single inserts: %.1f ms (%.2f ms each), mem %.1f MB\n",
            nowMs() - t0, (nowMs() - t0) / 10.0, memMB());

        // Remove them, highest id first (ids stay valid that way).
        for (int k = 0; k < 9; ++k)
            for (int j = k + 1; j < 10; ++j)
                if (ids[j] < ids[k]) { int64_t t = ids[k]; ids[k] = ids[j]; ids[j] = t; }
        t0 = nowMs();
        for (int k = 9; k >= 0; --k) core_removeNote(ids[k]);
        printf("10 single removes: %.1f ms (%.2f ms each), len %lld, mem %.1f MB\n",
            nowMs() - t0, (nowMs() - t0) / 10.0, (long long)core_getLength(), memMB());

        // 200 single inserts into ONE shard (warm tree), then remove them.
        double warmPos = last * 0.5;
        int64_t warmIds[200];
        t0 = nowMs();
        for (int k = 0; k < 200; ++k)
            warmIds[k] = core_addNote(warmPos + 0.0001 * k, 0.2, k % 4, 1, 0);
        printf("200 warm single inserts: %.1f ms (%.3f ms each)\n",
            nowMs() - t0, (nowMs() - t0) / 200.0);
        t0 = nowMs();
        for (int k = 199; k >= 0; --k) core_removeNote(warmIds[k]);
        printf("200 warm single removes: %.1f ms (%.3f ms each), len %lld\n",
            nowMs() - t0, (nowMs() - t0) / 200.0, (long long)core_getLength());

        // Bulk add: 10000 notes at 100 spread positions (100 notes each).
        t0 = nowMs();
        core_clearStaged();
        for (int g = 0; g < 100; ++g) {
            double p = last * (0.01 + 0.0098 * g);
            for (int k = 0; k < 100; ++k)
                core_stageNote(p + 0.00001 * k, 0.2, k % 4, 1, 0);
        }
        int32_t added = core_addNotes();
        printf("bulk add 10k: %.1f ms, added %d, len %lld, mem %.1f MB\n",
            nowMs() - t0, added, (long long)core_getLength(), memMB());

        // Bulk remove the exact added ranges.
        t0 = nowMs();
        core_clearStaged();
        int32_t rc = core_getAddedRangeCount();
        for (int32_t r = 0; r < rc; ++r)
            core_stageRemovalRange(core_getAddedRangeLo(r), core_getAddedRangeHi(r));
        int32_t removed = core_removeNotesFromRangeArray();
        printf("bulk remove 10k: %.1f ms, removed %d, len %lld, mem %.1f MB\n",
            nowMs() - t0, removed, (long long)core_getLength(), memMB());

        if (!doAll) {
            printf("done (pass 'all' for the select-all delete)\n");
            return 0;
        }
    }

    // Select-all delete: one range covering the whole chart.
    printf("select-all delete starting at len %lld, mem %.1f MB\n",
        (long long)core_getLength(), memMB());
    t0 = nowMs();
    core_clearStaged();
    core_stageRemovalRange(0, core_getLength() - 1);
    int32_t removed = core_removeNotesFromRangeArray();
    printf("select-all delete: %.1f ms, removed %d, len %lld, mem %.1f MB\n",
        nowMs() - t0, removed, (long long)core_getLength(), memMB());
    return 0;
}
