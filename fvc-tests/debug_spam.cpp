#define _CRT_SECURE_NO_WARNINGS
#include "chart_format.h"
#include <cstdio>
#include <cmath>
#include <vector>
using namespace fvc8;
static Note mk(double pos, double dur, uint32_t idx, uint32_t type, uint32_t lane) {
	Note n; n.pos = pos; n.dur = dur; n.idx = idx; n.setKind(type, lane); return n;
}
static size_t trackCount(const std::vector<Note>& notes) {
	std::vector<uint8_t> f;
	if (!encodeFile(notes, f)) { std::printf("encode fail\n"); return 999; }
	std::vector<Note> rn; std::vector<SpamTrack> tr;
	if (!decodeFileCompact(f.data(), f.size(), rn, tr)) { std::printf("decode fail\n"); return 888; }
	return tr.size();
}
int main() {
	const double step = std::ldexp(1.0, -16);
	auto dense = [&](int count, double dur, uint32_t idx, uint32_t type, uint32_t lane) {
		std::vector<Note> n;
		for (int i = 0; i < count; ++i) n.push_back(mk(spamTrackPos(4.0, step, (uint64_t)i), dur, idx, type, lane));
		return n;
	};
	{
		std::vector<Note> n;
		for (int i = 0; i < 16; ++i) n.push_back(mk(60.0 + (double)i * 1e-5, 0.0, 0, 0, 0));
		std::printf("naive tracks=%zu\n", trackCount(n));
	}
	{
		std::vector<Note> n;
		const double slow = std::ldexp(1.0, -13);
		for (int i = 0; i < 16; ++i) n.push_back(mk(spamTrackPos(4.0, slow, (uint64_t)i), 0.0, 0, 0, 0));
		std::printf("slow tracks=%zu\n", trackCount(n));
		std::vector<Note> e;
		const double above = std::nextafter(kSpamTrackMaxStep, 1.0);
		for (int i = 0; i < 16; ++i) e.push_back(mk(spamTrackPos(4.0, above, (uint64_t)i), 0.0, 0, 0, 0));
		std::printf("edge tracks=%zu\n", trackCount(e));
	}
	std::printf("seven tracks=%zu\n", trackCount(dense(7, 0, 0, 0, 0)));
	std::printf("eight tracks=%zu\n", trackCount(dense(8, 0, 0, 0, 0)));
	{
		auto n = dense(12, 0, 0, 0, 0); for (int i = 5; i < 12; ++i) n[(size_t)i].idx = 1;
		std::printf("mid idx tracks=%zu\n", trackCount(n));
	}
	{
		auto n = dense(16, 0, 0, 0, 0); for (int i = 8; i < 16; ++i) n[(size_t)i].setKind(0, 1);
		std::printf("kind half tracks=%zu\n", trackCount(n));
	}
	{
		auto n = dense(8, 0, 0, 0, 0); n[7].pos = std::nextafter(n[7].pos, 5.0);
		std::printf("nextafter tracks=%zu\n", trackCount(n));
	}
	{
		std::vector<Note> n; for (int i = 0; i < 10; ++i) n.push_back(mk(5.0, 0.0, 0, 0, 0));
		std::printf("equal tracks=%zu\n", trackCount(n));
	}
	{
		auto n = dense(16, 0, 0, 0, 0); n[3].dur = 0.25; n[11].dur = 0.25;
		std::printf("dur16 tracks=%zu\n", trackCount(n));
	}
	{
		auto n = dense(12, 0, 0, 0, 0); n[5].dur = 0.25;
		std::printf("dur12 tracks=%zu\n", trackCount(n));
	}
	{
		const size_t N = 200000;
		std::vector<Note> notes;
		for (int i = 0; i < 40; ++i)
			notes.push_back(mk(3.0 + 0.02 * (double)i, (i % 5 == 0) ? 0.5 : 0.0,
				(uint32_t)(i % 4), (uint32_t)(i % 2), (uint32_t)(i % 3)));
		for (size_t i = 0; i < N; ++i)
			notes.push_back(mk(spamTrackPos(4.0, step, (uint64_t)i), 0.25, 2, 1, 0));
		for (int i = 0; i < 42; ++i)
			notes.push_back(mk(9.0 + 0.02 * (double)i, 0.0, (uint32_t)(i % 4), 0, 1));
		std::vector<uint8_t> f;
		bool enc = encodeFile(notes, f);
		std::vector<Note> full;
		bool dec = decodeFile(f.data(), f.size(), full);
		std::printf("mixed enc=%d dec=%d full=%zu notes=%zu\n", (int)enc, (int)dec, full.size(), notes.size());
		if (full.size() == notes.size()) {
			size_t bad = 0;
			for (size_t i = 0; i < full.size(); ++i) {
				bool eq = full[i].pos == notes[i].pos && full[i].dur == notes[i].dur && full[i].idx == notes[i].idx && full[i].kindLo == notes[i].kindLo;
				if (!eq) {
					if (bad < 10) std::printf("mismatch %zu: full(%.17g,%.17g,%u,%u) want(%.17g,%.17g,%u,%u)\n",
						i, full[i].pos, full[i].dur, full[i].idx, full[i].kindLo,
						notes[i].pos, notes[i].dur, notes[i].idx, notes[i].kindLo);
					++bad;
				}
			}
			std::printf("mixed mismatches=%zu\n", bad);
		}
	}
	return 0;
}
