from pathlib import Path
p=Path('src/underlying/data/chart/fvc6/fvc6.h')
s=p.read_bytes().decode('utf-8').replace('\r\n','\n')
def rep(old,new,cnt=1):
    global s
    assert old in s, ('missing',old[:100])
    s=s.replace(old,new,cnt)
# repeatedSectionUnits returns 0 when no repeated gap pattern is found.
rep('''\tif (lim <= i + 2) return (uint8_t)kShardUnitsLongMax;''',
    '''\tif (lim <= i + 2) return 0;''')
rep('''\t\tif (!tickOfPos(notes[k].pos, t)) return (uint8_t)kShardUnitsLongMax;''',
    '''\t\tif (!tickOfPos(notes[k].pos, t)) return 0;''')
rep('''\tif (rows.size() < 3) return (uint8_t)kShardUnitsLongMax;''',
    '''\tif (rows.size() < 3) return 0;''')
rep('''\tuint8_t bestUnits = (uint8_t)kShardUnitsLongMax;''',
    '''\tuint8_t bestUnits = 0;''')
# planShards: use repetition units; fallback 4 s when no repeat; keep density cap.
old='''\t\tuint8_t units = repeatedSectionUnits(notes, n, i, base);
\t\t// Shrink the span if the section is too dense. A note count cap is
\t\t// also the safe rollback for the short-gap heuristic: sections with
\t\t// gaps over 10 ms measured 2-8x larger at 0.125-0.5 s, so short
\t\t// shards are only used where density actually pays for them.
\t\t{
\t\t\tconst size_t probe = lowerBoundPos(notes, n, i, base + unit);
\t\t\tdouble maxGap = 0.0;
\t\t\tfor (size_t k = i + 1; k < probe && k < i + 256; ++k) {
\t\t\t\tconst double g = notes[k].pos - notes[k - 1].pos;
\t\t\t\tif (g > maxGap) maxGap = g;
\t\t\t}
\t\t\tif (probe > i && probe < n) {
\t\t\t\tconst double g = notes[probe].pos - notes[probe - 1].pos;
\t\t\t\tif (g > maxGap) maxGap = g;
\t\t\t}
\t\t\tif (maxGap > kShortGapSeconds) {
\t\t\t\t// Gappy section: keep a long span unless note density is high.
\t\t\t\tunits = (uint8_t)kShardUnitsLongMax;
\t\t\t}
\t\t\tuint8_t lo = 1, hi = units, best = 1;
\t\t\twhile (lo <= hi) {
\t\t\t\tconst uint8_t mid = (uint8_t)(lo + (hi - lo) / 2);
\t\t\t\tconst double end = base + (double)mid * unit;
\t\t\t\tconst uint64_t cnt = (uint64_t)(lowerBoundPos(notes, n, i, end) - i);
\t\t\t\tif (cnt <= kPlanMaxShardNotes) { best = mid; lo = (uint8_t)(mid + 1); }
\t\t\t\telse { if (mid == 0) break; hi = (uint8_t)(mid - 1); }
\t\t\t}
\t\t\tunits = best;
\t\t}'''
new='''\t\tuint8_t units = repeatedSectionUnits(notes, n, i, base);
\t\t// No repeated gap pattern: keep the 4 s maximum (longer shards
\t\t// measured smaller on ordinary and irregular charts). The short-gap
\t\t// rule was measured harmful: sections with gaps over 10 ms were
\t\t// 2-8x larger at 0.125-0.5 s, so it was rolled back. Short shards
\t\t// remain in use only where the density cap below proves they pay.
\t\tif (units == 0) units = (uint8_t)kShardUnitsLongMax;
\t\t// Shrink the span if the section is too dense. Dense charts cut
\t\t// entropy when a shard gets very large (200k notes over 2 s measured
\t\t// smaller at 0.5 s than at 2 s).
\t\t{
\t\t\tuint8_t lo = 1, hi = units, best = 1;
\t\t\twhile (lo <= hi) {
\t\t\t\tconst uint8_t mid = (uint8_t)(lo + (hi - lo) / 2);
\t\t\t\tconst double end = base + (double)mid * unit;
\t\t\t\tconst uint64_t cnt = (uint64_t)(lowerBoundPos(notes, n, i, end) - i);
\t\t\t\tif (cnt <= kPlanMaxShardNotes) { best = mid; lo = (uint8_t)(mid + 1); }
\t\t\t\telse { if (mid == 0) break; hi = (uint8_t)(mid - 1); }
\t\t\t}
\t\t\tunits = best;
\t\t}'''
rep(old,new)
p.write_bytes(s.replace('\n','\r\n').encode('utf-8'))
print('patched repetition priority')
