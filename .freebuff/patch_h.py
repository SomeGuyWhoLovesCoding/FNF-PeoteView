from pathlib import Path
p=Path('src/underlying/data/chart/fvc6/fvc6.h')
s=p.read_bytes().decode('utf-8').replace('\r\n','\n')
start=s.index('static inline uint8_t repeatedSectionUnits(const Note* notes, size_t n, size_t i, double base) {')
end=s.index('// ============================================================\n// Whole-file encode:', start)
new=r'''static inline uint8_t repeatedSectionUnits(const Note* notes, size_t n, size_t i, double base) {
	// Look at up to 4 s of rows, measure how long a gap pattern repeats,
	// and return a 1-4 s span covering the repeated section. Sections with
	// no repeated gap pattern keep the 4 s maximum (longer shards measure
	// smaller on ordinary charts; encodeFile caps note density separately).
	const double unit = kShardUnitSeconds;
	const double end4 = base + (double)kShardUnitsLongMax * unit;
	const size_t lim = lowerBoundPos(notes, n, i, end4);
	if (lim <= i + 2) return (uint8_t)kShardUnitsLongMax;
	std::vector<int64_t> rows;
	rows.reserve(lim - i);
	for (size_t k = i; k < lim;) {
		int64_t t = 0;
		if (!tickOfPos(notes[k].pos, t)) return (uint8_t)kShardUnitsLongMax;
		if (rows.empty() || rows.back() != t) rows.push_back(t);
		const size_t k0 = k++;
		while (k < lim && bitsOf(notes[k].pos) == bitsOf(notes[k0].pos)) ++k;
	}
	if (rows.size() < 3) return (uint8_t)kShardUnitsLongMax;
	std::vector<int64_t> gaps(rows.size() - 1);
	for (size_t k = 1; k < rows.size(); ++k) gaps[k - 1] = rows[k] - rows[k - 1];
	uint8_t bestUnits = (uint8_t)kShardUnitsLongMax;
	uint64_t bestTicks = 0;
	const size_t maxLag = std::min<size_t>(gaps.size() / 2, 128);
	for (size_t lag = 1; lag <= maxLag; ++lag) {
		size_t k = lag;
		while (k < gaps.size() && gaps[k] == gaps[k - lag]) ++k;
		if (k < lag + 1) continue;
		const int64_t spanTicks = rows[k] - rows[0];
		if (spanTicks <= 0 || (uint64_t)spanTicks <= bestTicks) continue;
		bestTicks = (uint64_t)spanTicks;
		const double sec = (double)spanTicks * 1e-13;
		int units = (int)std::ceil(sec / unit);
		if (units < (int)kShardUnitsLongMin) units = (int)kShardUnitsLongMin;
		if (units > (int)kShardUnitsLongMax) units = (int)kShardUnitsLongMax;
		bestUnits = (uint8_t)units;
	}
	return bestUnits;
}

static inline std::vector<ShardSpan> planShards(const Note* notes, size_t n) {
	// Maximum notes in one shard before splitting finer. Dense charts cut
	// entropy when a shard gets very large (200k notes over 2 s measured
	// smaller at 0.5 s than at 2 s); ordinary charts stay far below this.
	static constexpr uint64_t kMaxShardNotes = 50000;
	std::vector<ShardSpan> spans;
	size_t i = 0;
	while (i < n) {
		const double unit = kShardUnitSeconds;
		const double base = shardGridFloor(notes[i].pos, unit);
		uint8_t units = repeatedSectionUnits(notes, n, i, base);
		// Shrink the span if the section is too dense. A note count cap is
		// also the safe rollback for the short-gap heuristic: sections with
		// gaps over 10 ms measured 2-8x larger at 0.125-0.5 s, so short
		// shards are only used where density actually pays for them.
		{
			const size_t probe = lowerBoundPos(notes, n, i, base + unit);
			double maxGap = 0.0;
			for (size_t k = i + 1; k < probe && k < i + 256; ++k) {
				const double g = notes[k].pos - notes[k - 1].pos;
				if (g > maxGap) maxGap = g;
			}
			if (probe > i && probe < n) {
				const double g = notes[probe].pos - notes[probe - 1].pos;
				if (g > maxGap) maxGap = g;
			}
			if (maxGap > kShortGapSeconds) {
				// Gappy section: keep a long span unless note density is high.
				units = (uint8_t)kShardUnitsLongMax;
			}
			uint8_t lo = 1, hi = units, best = 1;
			while (lo <= hi) {
				const uint8_t mid = (uint8_t)(lo + (hi - lo) / 2);
				const double end = base + (double)mid * unit;
				const uint64_t cnt = (uint64_t)(lowerBoundPos(notes, n, i, end) - i);
				if (cnt <= kMaxShardNotes) { best = mid; lo = (uint8_t)(mid + 1); }
				else { if (mid == 0) break; hi = (uint8_t)(mid - 1); }
			}
			units = best;
		}
		const double end = base + (double)units * unit;
		size_t endIdx = lowerBoundPos(notes, n, i, end);
		if (endIdx <= i) endIdx = i + 1;
		spans.push_back(ShardSpan{ i, endIdx - i, base, units });
		i = endIdx;
	}
	return spans;
}

'''
s=s[:start]+new+s[end:]
p.write_bytes(s.replace('\n','\r\n').encode('utf-8'))
print('patched hybrid planner')
