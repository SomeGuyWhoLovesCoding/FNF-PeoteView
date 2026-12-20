#define CHART_FILE_TEST
#define CHART_FILE_NO_TRANSPILER
#include "../src/underlying/data/chart/chart_file_core.cpp"
#include <cstdio>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <algorithm>

static void analyze(const char* path, int64_t limit) {
	core_loadChart(path);
	const int64_t total = core_getLength();
	const size_t n = (size_t)(limit > 0 && limit < total ? limit : total);
	std::vector<fvc6::Note> v(n);
	for (size_t i = 0; i < n; ++i) {
		double p = 0.0, d = 0.0;
		uint64_t k = 0;
		if (!core_getNoteFields((int64_t)i, p, d, k)) { std::printf("note fail %s at %zu\n", path, i); return; }
		v[i] = fvc6::makeNote(p, d, (uint32_t)(k >> 32), (uint32_t)((k >> 8) & 0xFFFFFFu), (uint32_t)(k & 0xFFu));
	}
	core_destroyChart();
	uint64_t ticks = 0; uint64_t unsorted = 0;
	std::map<uint64_t, int> gaps;
	std::unordered_set<uint64_t> durSet;
	uint64_t nzDur = 0;
	std::unordered_set<uint64_t> laneSet, typeSet, idxSet;
	std::unordered_map<uint64_t, int> slabCounts;
	uint64_t firstTick = 0; int64_t prevTick = 0;
	for (size_t i = 0; i < n; ++i) {
		const fvc6::Note& q = v[i];
		int64_t t = 0;
		const bool ok = noteSoaTickOfPos(q.pos, t);
		if (ok) {
			++ticks;
			if (i == 0) firstTick = (uint64_t)t;
			else {
				if (t < prevTick) ++unsorted;
				gaps[(uint64_t)t - (uint64_t)prevTick]++;
			}
			prevTick = t;
		}
		if (q.dur > 0.0) { ++nzDur; durSet.insert(fvc6::bitsOf(q.dur)); }
		const uint32_t idx = q.idx, ty = (q.kindLo >> 8) & 0xFFFFFFu, la = q.kindLo & 0xFFu;
		laneSet.insert(la); typeSet.insert(ty); idxSet.insert(idx);
		slabCounts[((uint64_t)idx << 32) | ((uint64_t)ty << 8) | la]++;
	}
	std::map<uint64_t, int> approxGaps;
	std::map<int64_t, int> resids;
	uint64_t approxUnsorted = 0;
	int64_t prevApprox = 0;
	for (size_t i = 0; i < n; ++i) {
		const fvc6::Note& q = v[i];
		const double scaled = q.pos * 1e13;
		const int64_t t = (int64_t)std::llround(scaled);
		const double base = noteSoaPosOfTick(t);
		const uint64_t ek = noteSoaKeyFromBits(fvc6::bitsOf(q.pos));
		const uint64_t bk = noteSoaKeyFromBits(fvc6::bitsOf(base));
		int64_t dk = ek >= bk ? (int64_t)(ek - bk) : -(int64_t)(bk - ek);
		resids[dk]++;
		if (i == 0) approxGaps[0]++;
		else {
			if (t < prevApprox) ++approxUnsorted;
			approxGaps[(uint64_t)t - (uint64_t)prevApprox]++;
		}
		prevApprox = t;
	}
	std::printf("approxGapsK=%zu approxUnsorted=%llu resK=%zu\n", approxGaps.size(), (unsigned long long)approxUnsorted, resids.size());
	{
		auto entropy = [](const std::map<uint64_t, int>& m) {
			double tot = 0.0;
			for (auto& kv : m) tot += kv.second;
			double h = 0.0;
			for (auto& kv : m) { double p = kv.second / tot; if (p > 0.0) h -= p * std::log2(p); }
			return h;
		};
		std::map<uint64_t, int> slabFreq, gapFreq;
		std::map<uint64_t, std::map<uint64_t, int>> slabTrans, gapTrans;
		uint64_t ps = 0, pg = 0;
		int64_t prevA = 0;
		bool first = true;
		for (size_t i = 0; i < n; ++i) {
			const fvc6::Note& q = v[i];
			const uint64_t sk = ((uint64_t)q.idx << 32) | ((uint64_t)((q.kindLo >> 8) & 0xFFFFFFu) << 8) | (q.kindLo & 0xFFu);
			slabFreq[sk]++;
			if (!first) slabTrans[ps][sk]++;
			ps = sk;
			const int64_t t = (int64_t)std::llround(q.pos * 1e13);
			if (!first) {
				const uint64_t g = (uint64_t)t - (uint64_t)prevA;
				gapFreq[g]++;
				gapTrans[pg][g]++;
				pg = g;
			}
			prevA = t;
			first = false;
		}
		auto condEntropy = [](const auto& tr) {
			double total = 0.0, h = 0.0;
			for (auto& a : tr) {
				double tot = 0.0;
				for (auto& b : a.second) tot += b.second;
				for (auto& b : a.second) { double p = b.second / tot; if (p > 0.0) h -= b.second * std::log2(p); }
				total += tot;
			}
			return total > 0.0 ? h / total : 0.0;
		};
		std::printf("slabH=%.3f slabTransH=%.3f gapH=%.3f gapTransH=%.3f\n",
			entropy(slabFreq), condEntropy(slabTrans), entropy(gapFreq), condEntropy(gapTrans));
		auto predTokenEntropy = [&](const std::map<uint64_t, std::map<uint64_t, int>>& tr) {
			std::map<uint64_t, uint64_t> pred;
			for (auto& a : tr) {
				int best = -1; uint64_t bs = 0;
				for (auto& b : a.second) if (b.second > best) { best = b.second; bs = b.first; }
				pred[a.first] = bs;
			}
			std::map<uint64_t, int> toks;
			double total = 0.0;
			for (auto& a : tr) {
				const uint64_t p = pred[a.first];
				for (auto& b : a.second) {
					const bool hit = b.first == p;
					const uint64_t tok = hit ? 0 : b.first + 1;
					toks[tok] += b.second;
					total += b.second;
				}
			}
			return total > 0.0 ? entropy(toks) : 0.0;
		};
		std::printf("slabPredTokH=%.3f gapPredTokH=%.3f\n", predTokenEntropy(slabTrans), predTokenEntropy(gapTrans));
		{
			std::vector<uint64_t> gaps, slabs;
			int64_t prevA = 0; bool first = true;
			for (size_t i = 0; i < n; ++i) {
				const fvc6::Note& q = v[i];
				slabs.push_back(((uint64_t)q.idx << 32) | ((uint64_t)((q.kindLo >> 8) & 0xFFFFFFu) << 8) | (q.kindLo & 0xFFu));
				const int64_t t = (int64_t)std::llround(q.pos * 1e13);
				if (!first) gaps.push_back((uint64_t)t - (uint64_t)prevA);
				prevA = t; first = false;
			}
			auto orderH = [&](const std::vector<uint64_t>& seq, int ord) {
				std::map<std::vector<uint64_t>, std::map<uint64_t,int>> ctx;
				for (size_t i = (size_t)ord; i < seq.size(); ++i) {
					std::vector<uint64_t> c(seq.begin() + (i - ord), seq.begin() + i);
					ctx[c][seq[i]]++;
				}
				return condEntropy(ctx);
			};
			std::printf("gapOrd2=%.3f gapOrd3=%.3f slabOrd2=%.3f slabOrd3=%.3f\n",
				orderH(gaps,2), orderH(gaps,3), orderH(slabs,2), orderH(slabs,3));
			auto crossH = [&](const std::vector<uint64_t>& a, const std::vector<uint64_t>& b) {
				std::map<uint64_t, std::map<uint64_t,int>> tr;
				size_t m = a.size() < b.size() ? a.size() : b.size();
				for (size_t i = 1; i < m; ++i) tr[a[i-1]][b[i]]++;
				return condEntropy(tr);
			};
			std::printf("gap|slab=%.3f slab|gap=%.3f\n", crossH(slabs,gaps), crossH(gaps,slabs));
		}
		int gfShow = 0;
		std::vector<std::pair<int,uint64_t>> gf;
		for (auto& kv : gapFreq) gf.push_back({kv.second, kv.first});
		std::sort(gf.begin(), gf.end(), [](auto& a, auto& b){ return a.first > b.first; });
		for (auto& p : gf) { if (gfShow++ >= 20) break; std::printf("  gfreq %llu x%d\n", (unsigned long long)p.second, p.first); }
	}
	int ashow = 0; for (auto& kv : approxGaps) { if (ashow++ >= 12) break; std::printf("  agap %llu x%d\n", (unsigned long long)kv.first, kv.second); }
	int rshow = 0; for (auto& kv : resids) { if (rshow++ >= 12) break; std::printf("  resid %lld x%d\n", (long long)kv.first, kv.second); }
	std::vector<int> sc; for (auto& kv : slabCounts) sc.push_back(kv.second);
	std::sort(sc.begin(), sc.end());
	std::printf("%s n=%zu ticks=%llu/%zu unsorted=%llu gapsK=%zu slabs=%zu slabMin=%d slabMed=%d slabMax=%d nzDur=%llu durK=%zu laneK=%zu typeK=%zu idxK=%zu\n",
		path, n, (unsigned long long)ticks, n, (unsigned long long)unsorted,
		gaps.size(), slabCounts.size(), sc.empty()?0:sc.front(), sc.empty()?0:sc[sc.size()/2], sc.empty()?0:sc.back(),
		(unsigned long long)nzDur, durSet.size(), laneSet.size(), typeSet.size(), idxSet.size());
	int shown = 0;
	for (auto& kv : gaps) {
		if (shown++ >= 8) break;
		std::printf("  gap %llu x%d\n", (unsigned long long)kv.first, kv.second);
	}
	shown = 0;
	for (auto& kv : slabCounts) {
		if (shown++ >= 6) break;
		std::printf("  slab lane=%llu type=%llu idx=%llu count=%d\n",
			(unsigned long long)(kv.first & 0xFF), (unsigned long long)((kv.first >> 8) & 0xFFFFFF),
			(unsigned long long)(kv.first >> 32), kv.second);
	}
}

int main(int argc, char** argv) {
	const char* paths[] = {
		"bin/windows/bin/assets/songs/god-eater/chart.fvc",
		"bin/windows/bin/assets/songs/unpredictable-6/chart.fvc",
		"bin/windows/bin/assets/songs/ao-test/chart.fvc",
		"bin/windows/bin/assets/songs/a-random-bambi-fantrack/chart.fvc",
		"bin/windows/bin/assets/songs/a-random-bambi-fantrack/old/chart-normal.fvc",
		"bin/windows/bin/assets/songs/a-random-bambi-fantrack/chart-monster.fvc"
	};
	int pi = argc > 1 ? std::atoi(argv[1]) : 0;
	int64_t lim = argc > 2 ? std::atoll(argv[2]) : 0;
	if (pi >= 0 && pi < 6) analyze(paths[pi], lim);
	return 0;
}
