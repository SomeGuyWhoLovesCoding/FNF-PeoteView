// Throwaway read-path bench for chart_file_core (not part of the game build).
#define CHART_FILE_TEST
#include "chart_file_core.cpp"
#include <chrono>
#include <cstdio>
#include <random>

static double msSince(std::chrono::steady_clock::time_point t0) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const bool noPrefetch = (argc > 1 && std::strcmp(argv[1], "noprefetch") == 0);
    const char* path = "noteao_bench.fvc";
    const size_t N = 400000;
    const double SPAN = 40.0;
    std::remove(path);
    core_createChart(path);

    auto t0 = std::chrono::steady_clock::now();
    const size_t CHUNK = 8192;
    for (size_t i = 0; i < N; ++i) {
        const double pos = SPAN * (double)i / (double)N;
        core_stageNote(pos, 0.0, (int)(i % 4), (int)(i % 3), (int)(i & 1));
        if ((i % CHUNK) == CHUNK - 1) core_addNotes();
    }
    core_addNotes();
    const int64_t len = core_getLength();
    std::printf("add      %lld notes in %.0f ms\n", (long long)len, msSince(t0));

    t0 = std::chrono::steady_clock::now();
    core_saveChart();
    core_destroyChart();
    std::printf("save     %.0f ms\n", msSince(t0));

    t0 = std::chrono::steady_clock::now();
    core_loadChart(path);
    std::printf("load     %.1f ms (cold, no decode)\n", msSince(t0));

    // 0. warm-ahead: the worker decodes the shards in range on its thread.
    //    The probe below then finds them warm instead of decoding.
    t0 = std::chrono::steady_clock::now();
    if (!noPrefetch) {
        for (int i = 0; i < 400; ++i) {
            core_prefetchChart(SPAN * 0.5, SPAN);
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }
    std::printf("prefetch whole chart in %.1f ms (game-thread cost)\n", msSince(t0));

    volatile double sink = 0;
    // 1. first touch of every shard: one read per shard-ish step. This is
    //    what the render window pays when it crosses into a new segment.
    t0 = std::chrono::steady_clock::now();
    for (int64_t i = 0; i < len; i += 4096) {
        sink += (double)core_getNoteFields3(i);
        sink += core_getNoteFieldsPos();
    }
    std::printf("probe    %lld first-touch reads in %.1f ms (%.1f ms/read)\n",
        (long long)((len + 4095) / 4096), msSince(t0), msSince(t0) * 4096.0 / (double)len);

    // 2. sequential sweep (cold segments decode here, warm ones read).
    t0 = std::chrono::steady_clock::now();
    for (int64_t i = 0; i < len; ++i) {
        sink += (double)core_getNoteFields3(i);
        if ((i & 15) == 0) sink += core_getNoteFieldsPos();
    }
    const double sweep1 = msSince(t0);
    std::printf("sweep1   %.1f ms  (%.1f ns/read)\n", sweep1, sweep1 * 1e6 / (double)len);

    // 3. same sweep again (all warm), with a checksum over every field so
    //    the prefetched layout can be compared with the sync-decoded one.
    uint64_t sum = 1469598103934665603ull;
    t0 = std::chrono::steady_clock::now();
    for (int64_t i = 0; i < len; ++i) {
        const uint64_t k = (uint64_t)core_getNoteFields3(i);
        const double pp = core_getNoteFieldsPos();
        const double dd = core_getNoteFieldsDur();
        uint64_t b = 0;
        std::memcpy(&b, &pp, 8);
        sum = (sum ^ b) * 1099511628211ull;
        std::memcpy(&b, &dd, 8);
        sum = (sum ^ b) * 1099511628211ull;
        sum = (sum ^ k) * 1099511628211ull;
    }
    const double sweep2 = msSince(t0);
    std::printf("sweep2   %.1f ms  (%.1f ns/read) checksum=%llx\n", sweep2, sweep2 * 1e6 / (double)len,
        (unsigned long long)sum);

    // 4. render windows: 60 frames of 1.6 s, sliding forward.
    const int64_t win = (int64_t)(len * (1.6 / SPAN));
    t0 = std::chrono::steady_clock::now();
    int64_t reads = 0;
    for (int f = 0; f < 60; ++f) {
        const int64_t base = (int64_t)((double)f * (double)(len - win) / 60.0);
        for (int64_t i = base; i < base + win; ++i) { sink += (double)core_getNoteFields3(i); ++reads; }
    }
    std::printf("windows  60 frames in %.0f ms (window %lld notes)\n", msSince(t0), (long long)win);

    // 5. random single reads (hover / AO probes).
    std::mt19937_64 r(99);
    const int R = 20000;
    t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < R; ++i) sink += (double)core_getNoteFields3((int64_t)(r() % (uint64_t)len));
    std::printf("random   %d in %.0f ms (%.0f ns/read)\n", R, msSince(t0), msSince(t0) * 1e6 / R);

    // 6. open a cold shard for edit (editor add): the ensureOpen cost.
    t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < 8; ++i) {
        const double pos = SPAN * (0.05 + 0.12 * i);
        core_addNote(pos, 0.0, 0, 0, 0);
    }
    std::printf("edits    8 adds over the chart in %.1f ms\n", msSince(t0));

    // 7. raw segment decode cost (what a cold shard open pays).
    {
        FILE* f = std::fopen(path, "rb");
        std::fseek(f, 0, SEEK_END);
        const long sz = std::ftell(f);
        std::fseek(f, 0, SEEK_SET);
        std::vector<uint8_t> bytes((size_t)sz);
        if (std::fread(bytes.data(), 1, bytes.size(), f) != bytes.size()) std::printf("short read\n");
        std::fclose(f);
        Fvc5Parsed P;
        std::printf("parse    %s segments=%zu notes=%llu kinds=%zu durDict=%zu\n",
            fvc5_parse(bytes.data(), bytes.size(), P) ? "ok" : "FAIL", P.dir.size(),
            (unsigned long long)P.noteCount, P.kinds.size(), P.durDict.size());
        const size_t si = P.dir.size() / 2;
        std::vector<ChartNote> out;
        const int iters = 200;
        t0 = std::chrono::steady_clock::now();
        for (int i = 0; i < iters; ++i)
            if (!fvc5_decodeSeg(P, si, out)) std::printf("decode FAIL\n");
        const double decMs = msSince(t0) / iters;
        std::printf("decode   segment %zu (%llu notes) %.3f ms  (%.1f ns/note)\n", si,
            (unsigned long long)P.dir[si].notes, decMs, decMs * 1e6 / (double)P.dir[si].notes);
        sink += (double)out.size();
    }

    std::printf("sink %.3f\n", (double)sink);
    core_destroyChart();
    std::remove(path);
    return 0;
}
