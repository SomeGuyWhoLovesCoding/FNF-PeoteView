#define CHART_FILE_TEST
#define CHART_FILE_NO_TRANSPILER
#include "../src/underlying/data/chart/chart_file_core.cpp"
#include <cstdio>
#include <vector>

static void show(const char* label, const std::vector<fvc6::Note>& v, bool includeDur) {
    fvc6::SoaBlock sb;
    if (!sb.buildFromNotes(v.data(), v.size(), 0, includeDur)) { std::printf("%s build fail\n", label); return; }
    const double* d = sb.flatDoubles();
    uint32_t ranges = 0, cmds = 0, masks = 0;
    NoteSoaReader rd;
    rd.reset(d, sb.elemCount());
    bool ok = rd.ok;
    for (size_t i = 0; i < v.size(); ++i) {
        NoteSoaNote q;
        if (!rd.next(q) || fvc6::bitsOf(q.pos) != fvc6::bitsOf(v[i].pos) || fvc6::bitsOf(q.dur) != fvc6::bitsOf(includeDur ? (v[i].dur > 0.0 ? v[i].dur : 0.0) : 0.0)) { ok = false; break; }
    }
    ranges = rd.ranges; cmds = rd.commands; masks = rd.masks;
    std::printf("%s n=%zu elems=%llu B/note=%.3f firstKind=%d ranges=%u cmds=%u masks=%u ok=%d\n",
        label, v.size(), (unsigned long long)sb.elemCount(),
        (double)sb.elemCount() * 8.0 / (double)v.size(),
        d && sb.elemCount() ? (int)noteSoaCmdKind(d[0]) : -1, ranges, cmds, masks, ok ? 1 : 0);
}

int main() {
    {
        std::vector<fvc6::Note> v;
        for (int i = 0; i < 40; ++i)
            v.push_back(fvc6::makeNote((double)i * 0.5, (i == 20 || i == 37) ? 0.25 : 0.0, 0, 0, 0));
        show("long40dur", v, true);
        show("long40rawflag", v, false);
    }
    for (int n : {8, 16, 32, 64, 128, 129, 300}) {
        std::vector<fvc6::Note> v;
        for (int i = 0; i < n; ++i)
            v.push_back(fvc6::makeNote((double)i * 0.5, 0.0, 0, 0, 0));
        char label[64];
        std::snprintf(label, sizeof(label), "uniform%d", n);
        show(label, v, true);
    }
    {
        std::vector<fvc6::Note> v;
        const double ps[] = { -0.0, 0.0, 1e-300, -1e-300, 3.5, -3.5, 1.0, 2.0 };
        for (int i = 0; i < 64; ++i) v.push_back(fvc6::makeNote(ps[i % 8], (i % 7 == 0) ? 0.75 : 0.0, 0, 0, 0));
        show("weird64", v, true);
    }
    {
        fvc6::MappedFile mp;
        if (mp.open("bin/windows/bin/assets/songs/a-random-bambi-fantrack/chart.fvc")) {
            std::vector<fvc6::Note> v;
            if (fvc6::decodeFile(mp.data(), mp.size(), v)) {
                std::vector<fvc6::Note> sub(v.begin(), v.begin() + std::min<size_t>(v.size(), 262144));
                show("chart262k", sub, true);
            }
        }
    }
    return 0;
}
