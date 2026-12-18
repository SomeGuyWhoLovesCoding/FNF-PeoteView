#define CHART_FILE_TEST
#define CHART_FILE_NO_TRANSPILER
#include "../src/underlying/data/chart/chart_file_core.cpp"
#include <cstdio>
#include <vector>
#include <unordered_set>
#include <unordered_map>
#include <algorithm>

static uint64_t sortableKey(double v) {
    uint64_t b = fvc6::bitsOf(v);
    return (b >> 63) ? ~b : (b ^ 0x8000000000000000ull);
}

static void analyze(const char* label, const std::vector<fvc6::Note>& v, size_t limit) {
    size_t n = std::min(v.size(), limit);
    size_t tickOk = 0, tickRun = 0, maxTickRun = 0;
    std::vector<int64_t> ticks(n);
    std::vector<uint8_t> isTick(n, 0);
    uint64_t durs = 0;
    for (size_t i = 0; i < n; ++i) {
        if (v[i].dur > 0.0) ++durs;
        int64_t t = 0;
        if (fvc6::tickOfPos(v[i].pos, t)) { isTick[i] = 1; ticks[i] = t; ++tickOk; ++tickRun; if (tickRun > maxTickRun) maxTickRun = tickRun; }
        else tickRun = 0;
    }
    std::printf("%s n=%zu tickOk=%zu maxTickRun=%zu durs=%llu\n", label, n, tickOk, maxTickRun, (unsigned long long)durs);
    // palette sizes over 128-note windows for tick deltas and bit-key delta2
    for (size_t bs : {8, 16, 32, 64, 128}) {
        uint64_t totalPal = 0, totalPal2 = 0, windows = 0, delta2Zero = 0, delta2Small = 0;
        uint64_t bitDeltaZero = 0, bitD2Zero = 0;
        for (size_t s = 0; s < n; s += bs) {
            size_t e = std::min(n, s + bs);
            ++windows;
            std::unordered_set<uint64_t> pal, pal2;
            uint64_t prevKey = 0, prevDelta = 0;
            for (size_t i = s; i < e; ++i) {
                if (i > s && isTick[i] && isTick[i-1]) {
                    int64_t d = ticks[i] - ticks[i-1];
                    pal.insert((uint64_t)d);
                    if (i > s + 1 && isTick[i-2]) {
                        int64_t d2 = d - (ticks[i-1] - ticks[i-2]);
                        pal2.insert((uint64_t)d2);
                        if (d2 == 0) ++delta2Zero;
                        if (d2 >= -4 && d2 <= 4) ++delta2Small;
                    }
                }
                uint64_t k = sortableKey(v[i].pos);
                if (i > s) {
                    uint64_t d = k - prevKey;
                    if (d == 0) ++bitDeltaZero;
                    if (i > s + 1) {
                        uint64_t d2 = (d - prevDelta) & 0xFFFFFFFFFFFFFFFFull;
                        if (d2 == 0) ++bitD2Zero;
                    }
                    prevDelta = d;
                }
                prevKey = k;
            }
            totalPal += pal.size();
            totalPal2 += pal2.size();
        }
        std::printf("  bs=%3zu avgTickPal=%.2f avgTickD2Pal=%.2f d2zero=%llu d2small=%llu bitDeltaZero=%llu bitD2Zero=%llu windows=%llu\n",
            bs, (double)totalPal / windows, (double)totalPal2 / windows,
            (unsigned long long)delta2Zero, (unsigned long long)delta2Small,
            (unsigned long long)bitDeltaZero, (unsigned long long)bitD2Zero,
            (unsigned long long)windows);
    }
    // print first 12 tick deltas and bit keys
    int64_t pt = 0; uint64_t pk = 0;
    for (size_t i = 0; i < std::min<size_t>(n, 12); ++i) {
        std::printf("  i=%zu pos=%.17g tick=%lld bitKey=%016llX", i, v[i].pos,
            (long long)ticks[i], (unsigned long long)sortableKey(v[i].pos));
        if (i && isTick[i] && isTick[i-1]) std::printf(" dt=%lld", (long long)(ticks[i]-ticks[i-1]));
        if (i && i > 0) std::printf(" db=%016llX", (unsigned long long)(sortableKey(v[i].pos)-pk));
        std::printf("\n");
        pt = ticks[i]; pk = sortableKey(v[i].pos);
    }
    (void)pt;
}

int main() {
    {
        fvc6::MappedFile mp;
        if (mp.open("bin/windows/bin/assets/songs/a-random-bambi-fantrack/chart.fvc")) {
            std::vector<fvc6::Note> v;
            if (fvc6::decodeFile(mp.data(), mp.size(), v)) analyze("chart.fvc", v, 300000);
            else std::printf("chart decode failed\n");
        }
    }
    {
        fvc6::MappedFile mp;
        if (mp.open("bin/windows/bin/assets/songs/a-random-bambi-fantrack/chart-monster.fvc")) {
            fvc6::ParsedFile pf;
            if (fvc6::parseFile(mp.data(), mp.size(), pf)) {
                fvc6::ParsedFileShardRecord rec;
                std::vector<fvc6::Note> v;
                if (fvc6::fileShardRecordFromDir(pf, mp.data(), 0, rec) &&
                    fvc6::decodeFileShardBody(rec, pf.dir[0].basePos(), pf.globalDurBits.empty()?nullptr:pf.globalDurBits.data(), pf.globalDurBits.size(), v)) {
                    analyze("monster.shard0", v, 300000);
                } else std::printf("monster shard decode failed\n");
            }
        }
    }
    return 0;
}
