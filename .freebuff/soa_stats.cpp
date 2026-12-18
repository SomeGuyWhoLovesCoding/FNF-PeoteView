#define CHART_FILE_TEST
#define CHART_FILE_NO_TRANSPILER
#include "../src/underlying/data/chart/chart_file_core.cpp"
#include <cstdio>
#include <vector>
#include <algorithm>
int main(int argc, char** argv) {
	const char* path = argc > 1 ? argv[1] : "bin/windows/bin/assets/songs/a-random-bambi-fantrack/chart.fvc";
	fvc6::MappedFile mp;
	if (!mp.open(path)) return 2;
	std::vector<fvc6::Note> v;
	if (!fvc6::decodeFile(mp.data(), mp.size(), v)) return 3;
	printf("notes=%zu\n", v.size());
	uint64_t durs = 0, neg = 0, sameLane = 0, sameType = 0, sameIdx = 0;
	uint64_t idxDelta1 = 0, idxDeltaOther = 0, laneChanges = 0, typeChanges = 0, idxChanges = 0;
	uint64_t runs1 = 0, runs2 = 0, runs3 = 0, runs4to8 = 0, runs9plus = 0;
	uint64_t run = 1;
	uint64_t idxCounts[8] = {0};
	uint64_t maxIdxRun = 0;
	uint64_t transitions[8][8] = {{0}};
	for (size_t i = 0; i < v.size(); ++i) {
		if (v[i].idx < 8) ++idxCounts[v[i].idx];
		if (v[i].dur > 0.0) ++durs;
		if (fvc6::bitsOf(v[i].pos) >> 63) ++neg;
		if (i) {
			const fvc6::Note& a = v[i-1];
			const fvc6::Note& b = v[i];
			if (a.kindLo == b.kindLo && a.idx == b.idx) {
				++run;
			} else {
				if (run > maxIdxRun) maxIdxRun = run;
				if (run == 1) ++runs1; else if (run == 2) ++runs2; else if (run == 3) ++runs3; else if (run <= 8) ++runs4to8; else ++runs9plus;
				run = 1;
			}
			if ((a.kindLo & 0xFF) == (b.kindLo & 0xFF)) ++sameLane; else ++laneChanges;
			if (((a.kindLo >> 8) & 0xFFFFFF) == ((b.kindLo >> 8) & 0xFFFFFF)) ++sameType; else ++typeChanges;
			if (a.idx == b.idx) ++sameIdx; else {
				++idxChanges;
				if ((int64_t)b.idx - (int64_t)a.idx == 1) ++idxDelta1; else ++idxDeltaOther;
				if (a.idx < 8 && b.idx < 8) ++transitions[a.idx][b.idx];
			}
		}
	}
	if (run > maxIdxRun) maxIdxRun = run;
	if (run == 1) ++runs1; else if (run == 2) ++runs2; else if (run == 3) ++runs3; else if (run <= 8) ++runs4to8; else ++runs9plus;
	printf("idxCounts: %llu %llu %llu %llu %llu %llu %llu %llu maxRun=%llu\n",
		(unsigned long long)idxCounts[0], (unsigned long long)idxCounts[1],
		(unsigned long long)idxCounts[2], (unsigned long long)idxCounts[3],
		(unsigned long long)idxCounts[4], (unsigned long long)idxCounts[5],
		(unsigned long long)idxCounts[6], (unsigned long long)idxCounts[7],
		(unsigned long long)maxIdxRun);
	for (int a = 0; a < 4; ++a) {
		for (int b = 0; b < 4; ++b)
			if (transitions[a][b]) printf("idx %d->%d: %llu\n", a, b, (unsigned long long)transitions[a][b]);
	}
	for (size_t i = 0; i < 80 && i < v.size(); ++i)
		printf("seq[%zu] idx=%u pos=%.17g dur=%.17g\n", i, v[i].idx, v[i].pos, v[i].dur);
	printf("durs=%llu neg=%llu sameLane=%llu laneChanges=%llu typeChanges=%llu idxChanges=%llu idxDelta1=%llu idxDeltaOther=%llu\n",
		(unsigned long long)durs, (unsigned long long)neg,
		(unsigned long long)sameLane, (unsigned long long)laneChanges,
		(unsigned long long)typeChanges, (unsigned long long)idxChanges,
		(unsigned long long)idxDelta1, (unsigned long long)idxDeltaOther);
	printf("runs: 1=%llu 2=%llu 3=%llu 4..8=%llu 9+=%llu\n",
		(unsigned long long)runs1, (unsigned long long)runs2, (unsigned long long)runs3,
		(unsigned long long)runs4to8, (unsigned long long)runs9plus);
	for (size_t i = 0; i < 24 && i < v.size(); ++i)
		printf("n[%zu] pos=%.17g dur=%.17g lane=%u type=%u idx=%u\n", i, v[i].pos, v[i].dur,
			(unsigned)(v[i].kindLo & 0xFF), (unsigned)((v[i].kindLo >> 8) & 0xFFFFFF), v[i].idx);
	return 0;
}
