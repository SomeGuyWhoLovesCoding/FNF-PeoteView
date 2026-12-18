#define CHART_FILE_TEST
#define CHART_FILE_NO_TRANSPILER
#include "../src/underlying/data/chart/chart_file_core.cpp"
#include <cstdio>
#include <vector>
#include <unordered_map>
#include <algorithm>
#include <chrono>

static void info(const char* label, const std::vector<fvc6::Note>& v, size_t lim) {
    size_t n = std::min(v.size(), lim);
    std::unordered_map<uint64_t, size_t> freq;
    for (size_t i = 0; i < n; ++i) {
        uint64_t key = ((uint64_t)v[i].idx << 32) | ((uint64_t)fvc6::typeOf(v[i]) << 8) | fvc6::laneOf(v[i]);
        ++freq[key];
    }
    std::vector<size_t> cnt;
    for (auto& kv : freq) cnt.push_back(kv.second);
    std::sort(cnt.begin(), cnt.end(), std::greater<size_t>());
    size_t big = 0, slabNotes = 0;
    for (size_t c : cnt) { slabNotes += c; if (c >= 8) big += c; }
    std::printf("%s n=%zu distinctFields=%zu top:", label, n, freq.size());
    for (size_t i = 0; i < std::min<size_t>(cnt.size(), 8); ++i) std::printf(" %zu", cnt[i]);
    std::printf(" notesInSlabs>=8=%zu/%zu\n", big, slabNotes);
}
int main() {
    fvc6::MappedFile mp;
    if (mp.open("bin/windows/bin/assets/songs/a-random-bambi-fantrack/chart.fvc")) {
        std::vector<fvc6::Note> v;
        if (fvc6::decodeFile(mp.data(), mp.size(), v)) info("chart", v, 300000);
    }
    fvc6::MappedFile mp2;
    if (mp2.open("bin/windows/bin/assets/songs/a-random-bambi-fantrack/chart-monster.fvc")) {
        fvc6::ParsedFile pf;
        if (fvc6::parseFile(mp2.data(), mp2.size(), pf)) {
            fvc6::ParsedFileShardRecord rec;
            std::vector<fvc6::Note> v;
            if (fvc6::fileShardRecordFromDir(pf, mp2.data(), 0, rec) &&
                fvc6::decodeFileShardBody(rec, pf.dir[0].basePos(), pf.globalDurBits.empty()?nullptr:pf.globalDurBits.data(), pf.globalDurBits.size(), v)) {
                info("monster.shard0", v, 300000);
                fvc6::SoaBlock sb;
                size_t lim = std::min<size_t>(v.size(), 262144);
                sb.buildFromNotes(v.data(), lim, 0, true);
                double sec = 0;
                auto t0 = std::chrono::high_resolution_clock::now();
                NoteSoaReader rd; rd.reset(sb.flatDoubles(), sb.elemCount());
                size_t ok = 0; NoteSoaNote q;
                while (rd.next(q)) ++ok;
                sec = std::chrono::duration<double>(std::chrono::high_resolution_clock::now() - t0).count();
                std::printf("monster262k elems=%llu B/note=%.3f ranges=%llu cmds=%llu ok=%d dec=%.4fs\n",
                    (unsigned long long)sb.elemCount(), (double)sb.elemCount()*8.0/lim,
                    (unsigned long long)rd.ranges, (unsigned long long)rd.commands, (int)(ok==lim), sec);
            }
        }
    }
    return 0;
}
