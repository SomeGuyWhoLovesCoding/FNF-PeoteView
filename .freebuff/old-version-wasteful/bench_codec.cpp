// Standalone benchmark for the FVC5 chart codec: encode, parse, per-segment
// decode, cold-load first-note probes, and the in-RAM unit image round trip.
// Synthetic chart only — no assets needed.
#include "../src/underlying/data/chart/chart_file_core.cpp"

#include <chrono>
#include <random>

static double nowMs() {
    using clk = std::chrono::steady_clock;
    static const auto start = clk::now();
    return std::chrono::duration<double, std::milli>(clk::now() - start).count();
}

int main(int argc, char** argv) {
    const size_t N = argc > 1 ? (size_t)atoll(argv[1]) : 1000000ull;
    const size_t SEG = 8192;

    std::vector<ChartNote> flat;
    flat.reserve(N);
    std::mt19937 rng(7);
    const double step = 1.0 / 16.0;   // dyadic, so the round trip can be checked bit-exact
    int64_t beat = 0;
    while (flat.size() < N) {
        const double p = (double)beat * step;
        const int lanes = 1 + (int)(rng() % 4);
        const uint32_t idx = (uint32_t)(rng() % 4);
        for (int l = 0; l < lanes; ++l) {
            const double d = (rng() & 1) ? step * (double)(1 + (int)(rng() % 3)) : 0.0;
            flat.push_back(packNote(p, d, idx, l == 0 ? 1 : 2, (uint32_t)l));
            if (flat.size() >= N) break;
        }
        ++beat;
    }

    std::vector<Fvc5File::SegIn> segs;
    for (size_t i = 0; i < flat.size(); i += SEG) {
        Fvc5File::SegIn s;
        const size_t e = i + SEG < flat.size() ? i + SEG : flat.size();
        s.notes.assign(flat.begin() + (long)i, flat.begin() + (long)e);
        s.startK = (int64_t)chart_keyOf(s.notes.front());
        segs.push_back(std::move(s));
    }
    const int E = fvc5_pick_scale(flat, flat.back().pos);

    uint64_t count = 0;
    double t0 = nowMs();
    std::vector<uint8_t> file = Fvc5File::encode(segs, E, count);
    const double encMs = nowMs() - t0;
    printf("encode  %8zu notes  %5zu segs : %8.1f ms   %7.2f MB   %.3f B/note\n",
        flat.size(), segs.size(), encMs, (double)file.size() / 1048576.0,
        (double)file.size() / (double)flat.size());
    if (file.empty() || count != flat.size()) { printf("ENCODE FAILED\n"); return 1; }

    t0 = nowMs();
    Fvc5Parsed P;
    const bool pok = fvc5_parse(file.data(), file.size(), P);
    const double parseMs = nowMs() - t0;
    printf("parse   %8zu notes  %5zu segs : %8.1f ms   ok=%d\n", flat.size(), P.dir.size(), parseMs, (int)pok);
    if (!pok) return 1;

    t0 = nowMs();
    size_t got = 0;
    for (size_t si = 0; si < P.dir.size(); ++si) {
        std::vector<ChartNote> out;
        if (!fvc5_decodeSeg(P, si, out)) { printf("DECODE FAILED seg %zu\n", si); return 1; }
        got += out.size();
    }
    const double decMs = nowMs() - t0;
    printf("decode  %8zu notes  %5zu segs : %8.1f ms   (%.2f M notes/s)\n",
        got, P.dir.size(), decMs, (double)got / decMs / 1000.0);
    if (got != flat.size()) return 1;

    t0 = nowMs();
    for (size_t si = 0; si < P.dir.size(); ++si) {
        ChartNote nn;
        if (!fvc5_firstNote(P, si, nn)) { printf("firstNote FAILED %zu\n", si); return 1; }
    }
    printf("first   %8zu probes          : %8.1f ms\n", P.dir.size(), nowMs() - t0);

    const auto& chunk = segs[0].notes;
    t0 = nowMs();
    for (int r = 0; r < 10; ++r) {
        std::vector<uint8_t> img = chart_encode_unit_image(chunk);
        std::vector<ChartNote> back;
        if (!chart_decode_unit_image(img.data(), img.size(), back)) { printf("UNIT FAILED\n"); return 1; }
    }
    printf("unit    %8zu notes  x10     : %8.1f ms\n", chunk.size(), nowMs() - t0);

    // whole-store save path: scale detection (the old form copied every note)
    t0 = nowMs();
    std::vector<ChartNote> flatCopy;
    flatCopy.reserve(flat.size());
    for (const auto& s : segs) flatCopy.insert(flatCopy.end(), s.notes.begin(), s.notes.end());
    const double copyMs = nowMs() - t0;
    t0 = nowMs();
    const int E2 = fvc5_pick_scale_collected(segs, flat.back().pos);
    printf("scale   %8zu notes  %5zu segs : %8.2f ms   (old note copy alone %.2f ms)  E=%d\n",
        flat.size(), segs.size(), nowMs() - t0, copyMs, E2);

    // exactness check
    size_t bad = 0;
    for (size_t si = 0; si < P.dir.size(); ++si) {
        std::vector<ChartNote> out;
        if (!fvc5_decodeSeg(P, si, out)) return 1;
        if (out.size() != segs[si].notes.size()) { ++bad; continue; }
        for (size_t k = 0; k < out.size(); ++k) {
            const ChartNote& a = segs[si].notes[k];
            const ChartNote& b = out[k];
            if (a.pos != b.pos || a.dur != b.dur || a.idx != b.idx || a.kindLo != b.kindLo) { ++bad; break; }
        }
    }
    printf("exact   %8zu notes          : %s\n", flat.size(), bad == 0 ? "ok" : "MISMATCH");
    return bad == 0 ? 0 : 1;
}
