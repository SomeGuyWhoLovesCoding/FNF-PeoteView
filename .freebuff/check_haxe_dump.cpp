#include "../src/underlying/data/chart/include/note_soa.h"
#include <cstdio>
#include <vector>
#include <cstring>

static bool sameBits(double a, double b) { return noteSoaBits(a) == noteSoaBits(b); }

int main() {
    FILE* f = std::fopen("haxe_dump.bin", "rb");
    if (!f) { std::printf("open fail\n"); return 1; }
    for (int caseIdx = 0; caseIdx < 4; ++caseIdx) {
        unsigned char h[4];
        if (std::fread(h, 1, 4, f) != 4) { std::printf("hdr fail\n"); return 1; }
        uint32_t n = (uint32_t)h[0] | ((uint32_t)h[1] << 8) | ((uint32_t)h[2] << 16) | ((uint32_t)h[3] << 24);
        std::vector<double> arr(n);
        for (uint32_t i = 0; i < n; ++i) {
            uint64_t b = 0;
            unsigned char buf[8];
            if (std::fread(buf, 1, 8, f) != 8) { std::printf("data fail\n"); return 1; }
            for (int k = 0; k < 8; ++k) b |= (uint64_t)buf[k] << (8 * k);
            arr[i] = noteSoaDouble(b);
        }
        NoteSoaReader rd;
        rd.reset(arr.data(), arr.size());
        int wantN = caseIdx == 0 ? 40 : (caseIdx == 1 ? 300 : (caseIdx == 2 ? 32 : 64));
        std::vector<NoteSoaNote> got;
        NoteSoaNote q;
        for (int i = 0; i < wantN; ++i) {
            if (!rd.next(q)) break;
            got.push_back(q);
        }
        bool ok = rd.ok && rd.at == arr.size();
        if ((int)got.size() != wantN) ok = false;
        if (caseIdx == 0 || caseIdx == 1) {
            int total = wantN;
            for (int i = 0; ok && i < total; ++i) {
                int durIdx = caseIdx == 0 ? (i == 20 || i == 37) : (i == 7 || i == 130 || i == 299);
                double wantDur = durIdx ? (caseIdx == 0 ? 0.25 : 0.75) : 0.0;
                double wantPos = caseIdx == 0 ? (double)i * 0.5 : 5.0 + (double)i * 0.5;
                if (!sameBits(got[i].pos, wantPos) || !sameBits(got[i].dur, wantDur)) ok = false;
                if (got[i].idx != 0 || got[i].type != 0 || got[i].lane != 0) ok = false;
            }
        } else if (caseIdx == 2) {
            // inline expected order: A0.. with dur at1, B0.., B1.., A1.. with dur at4
            for (int i = 0; ok && i < 32; ++i) {
                double wantPos = i < 16 ? 0.0 : 1.0;
                double wantDur = (i == 1 || i == 28) ? (i == 1 ? 0.25 : 0.5) : 0.0;
                uint32_t wantIdx = (i < 8 || i >= 24) ? 1u : 2u;
                uint32_t wantLane = (i < 8 || i >= 24) ? 1u : 2u;
                if (!sameBits(got[i].pos, wantPos) || !sameBits(got[i].dur, wantDur)
                    || got[i].idx != wantIdx || got[i].lane != wantLane || got[i].type != wantLane) ok = false;
            }
        } else {
            const double pat[] = { -3.141592653589793, 1e-300, -0.0, 0.0, 2.718281828459045, -1e300, 12345.678901234567, 1.0000000000000002 };
            for (int i = 0; ok && i < 64 && i < (int)got.size(); ++i) {
                double wantDur = (i % 11 == 0) ? 1e-300 : 0.0;
                if (!sameBits(got[i].pos, pat[i % 8]) || !sameBits(got[i].dur, wantDur)) ok = false;
            }
        }
        std::printf("case%d elems=%u ranges=%llu cmds=%llu masks=%llu notes=%zu rdok=%d rdAt=%llu ok=%d\n",
            caseIdx, n, (unsigned long long)rd.ranges, (unsigned long long)rd.commands,
            (unsigned long long)rd.masks, got.size(), rd.ok ? 1 : 0, (unsigned long long)rd.at, ok ? 1 : 0);
        if (!ok) {
            uint64_t hb = noteSoaElemU64(arr.data(), 0);
            std::printf("  hdr kind=%u count=%u slots=%u flags=%u\n", noteSoaCmdKindBits(hb), noteSoaRangeCountBits(hb), noteSoaRangeSlotsBits(hb), noteSoaRangeFlagsBits(hb));
            for (int i = 0; i < (int)got.size(); ++i) {
                bool bad = false;
                if (caseIdx == 0) {
                    double wd = (i == 20 || i == 37) ? 0.25 : 0.0;
                    bad = !sameBits(got[i].dur, wd) || !sameBits(got[i].pos, (double)i * 0.5);
                }
                if (bad) std::printf("  bad i=%d pos=%.17g dur=%.17g\n", i, got[i].pos, got[i].dur);
            }
            return 1;
        }
    }
    std::fclose(f);
    std::printf("HAXE_DUMP_DECODE_OK\n");
    return 0;
}
