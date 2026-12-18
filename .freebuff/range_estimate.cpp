#define CHART_FILE_TEST
#define CHART_FILE_NO_TRANSPILER
#include "../src/underlying/data/chart/chart_file_core.cpp"
#include <cstdio>
#include <vector>
#include <unordered_map>
#include <algorithm>
#include <cmath>

static uint64_t sortableKey(double v) {
    uint64_t b = fvc6::bitsOf(v);
    return (b >> 63) ? ~b : (b ^ 0x8000000000000000ull);
}
static size_t varintLen(uint64_t v) {
    size_t n = 1;
    while (v >= 0x80) { v >>= 7; ++n; }
    return n;
}
struct Est { double pal = 0, bytes = 0, elems = 0; double rawRatio = 0; };
static Est estimate(const std::vector<uint64_t>& vals, size_t bs, bool baseDelta) {
    Est r{};
    size_t n = vals.size(), windows = 0;
    uint64_t prevBase = 0;
    for (size_t s = 0; s < n; s += bs) {
        size_t e = std::min(n, s + bs);
        size_t m = e - s;
        ++windows;
        std::unordered_map<uint64_t, uint32_t> freq;
        uint64_t prev = vals[s];
        if (m > 1) {
            for (size_t i = s + 1; i < e; ++i) {
                uint64_t d = vals[i] - prev;
                ++freq[d];
                prev = vals[i];
            }
        }
        r.pal += freq.size();
        size_t payload = 0;
        if (!baseDelta) payload += 8; else payload += varintLen((vals[s] - prevBase) & 0x7FFFFFFFFFFFFFFFull) + 1;
        prevBase = vals[e - 1];
        std::vector<std::pair<uint32_t, uint64_t>> items;
        for (auto& kv : freq) items.push_back({kv.second, kv.first});
        std::sort(items.begin(), items.end(), [](auto& a, auto& b) { return a.first > b.first || (a.first == b.first && a.second < b.second); });
        size_t K = items.size();
        payload += varintLen(K);
        for (auto& it : items) payload += varintLen(it.second);
        if (K > 1) {
            payload += K;
            double bits = 0;
            for (auto& it : items) {
                double p = (double)it.first / (double)(m - 1);
                bits += -(double)it.first * std::log2(p);
            }
            payload += (size_t)std::ceil(bits / 8.0) + 4;
        }
        size_t slots = (payload + 7) / 8;
        size_t elems = 1 + slots;
        r.bytes += (double)payload;
        r.elems += elems;
        r.rawRatio += (double)elems / (double)m;
    }
    r.pal /= windows; r.bytes /= windows; r.elems /= windows; r.rawRatio /= windows;
    return r;
}

static void analyze(const char* label, const std::vector<fvc6::Note>& v, size_t limit) {
    std::vector<uint64_t> bits, ticks;
    size_t n = std::min(v.size(), limit);
    for (size_t i = 0; i < n; ++i) {
        bits.push_back(sortableKey(v[i].pos));
        int64_t t = 0;
        if (fvc6::tickOfPos(v[i].pos, t)) ticks.push_back((uint64_t)t); else ticks.push_back(0);
    }
    std::printf("%s\n", label);
    for (size_t bs : {8, 16, 32, 64, 128}) {
        auto b = estimate(bits, bs, false);
        auto t = estimate(ticks, bs, false);
        std::printf("  bs=%3zu bits: pal=%.2f bytes=%.1f elems=%.2f B/note=%.3f | tick: pal=%.2f bytes=%.1f elems=%.2f B/note=%.3f\n",
            bs, b.pal, b.bytes, b.elems, b.rawRatio * 8.0,
            t.pal, t.bytes, t.elems, t.rawRatio * 8.0);
    }
}
int main() {
    {
        fvc6::MappedFile mp;
        if (mp.open("bin/windows/bin/assets/songs/a-random-bambi-fantrack/chart.fvc")) {
            std::vector<fvc6::Note> v;
            if (fvc6::decodeFile(mp.data(), mp.size(), v)) analyze("chart.fvc", v, 1000000);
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
                    analyze("monster.shard0", v, 1000000);
                }
            }
        }
    }
}
