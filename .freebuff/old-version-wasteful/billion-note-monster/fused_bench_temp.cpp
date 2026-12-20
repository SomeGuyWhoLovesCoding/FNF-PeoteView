#include "fvc6/fvc6.h"
#include <chrono>
#include <cstdio>
#include <functional>
#include <memory>
#include <vector>

using fvc6::Note;

static double nowSec() {
	using clock = std::chrono::steady_clock;
	static const clock::time_point start = clock::now();
	return std::chrono::duration<double>(clock::now() - start).count();
}

int main() {
	fvc6::MappedFile map;
	if (!map.open("bin/windows/bin/assets/songs/a-random-bambi-fantrack/chart-monster.fvc")) {
		std::printf("map failed\n");
		return 1;
	}
	fvc6::ParsedFile pf;
	if (!fvc6::parseFile(map.data(), map.size(), pf)) { std::printf("parse failed\n"); return 1; }
	const uint32_t si = pf.hdr.shardCount / 2;
	fvc6::ParsedFileShardRecord rec;
	if (!fvc6::fileShardRecordFromDir(pf, map.data(), si, rec)) return 1;
	const fvc6::DirEntry& e = pf.dir[si];
	const double basePos = e.basePos();
	const size_t n = (size_t)e.noteCount;
	const uint64_t* gdur = pf.globalDurBits.empty() ? nullptr : pf.globalDurBits.data();
	const size_t gcount = pf.globalDurBits.size();
	std::printf("shard=%u n=%zu\n", si, n);

	// Time current full decode into a raw uninitialized array (stream path style).
	std::unique_ptr<Note[]> raw(new Note[n]);
	fvc6::DecodeScratch scratch;
	auto run = [&](const char* name, const std::function<void()>& fn, int reps = 3) {
		fn();
		double best = 1e9;
		for (int r = 0; r < reps; ++r) {
			double t0 = nowSec();
			fn();
			double dt = nowSec() - t0;
			if (dt < best) best = dt;
		}
		std::printf("%-30s %.4f s  %.2f ns/note\n", name, best, best * 1e9 / (double)n);
	};
	run("decodeFileShardBodyTo raw", [&]() {
		if (!fvc6::decodeFileShardBodyTo(rec, basePos, gdur, gcount, raw.get(), &scratch)) std::abort();
	});
	run("initProfile only reused", [&]() {
		fvc6::FusedShardDecoder dec;
		const int fs = fvc6::initFusedFileShard(rec, basePos, dec, &scratch);
		if (fs != 1) std::abort();
	});
	run("initProfile only fresh", [&]() {
		fvc6::FusedShardDecoder dec;
		const int fs = fvc6::initFusedFileShard(rec, basePos, dec, nullptr);
		if (fs != 1) std::abort();
	});
	// Time vector seek path at this shard's base second.
	std::vector<Note> out;
	out.reserve(n);
	printf("basePos=%.3f\n", basePos);
	run("decodeFileShardAtTime vec", [&]() {
		if (!fvc6::decodeFileShardAtTime(map.data(), map.size(), basePos + 0.25, out)) std::abort();
		if (out.empty()) std::abort();
	}, 2);
	return 0;
}
