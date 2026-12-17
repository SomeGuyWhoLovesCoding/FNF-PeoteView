from pathlib import Path
p=Path('fvc-tests/test_fvc6_codec.cpp')
s=p.read_bytes().decode('utf-8').replace('\r\n','\n')
def rep(old,new,cnt=1):
    global s
    assert old in s, ('missing',old[:100])
    s=s.replace(old,new,cnt)

# sparse single-note-per-second now uses long adaptive shards after the
# short-gap rollback; verify span bounds and exact round-trip.
rep('''\t// Sparse notes with 1 s gaps use short shards (0.125-0.5 s).
\t{
\t\tstd::vector<fvc6::Note> notes = makeChart(40, 1.0, false);
\t\tstd::vector<uint8_t> bytes;
\t\tCHECK(fvc6::encodeFile(notes.data(), notes.size(), bytes));
\t\tfvc6::ParsedFile pf;
\t\tCHECK(fvc6::parseFile(bytes.data(), bytes.size(), pf));
\t\tCHECK(pf.hdr.shardCount == 40);
\t\tfor (uint32_t i = 0; i < pf.hdr.shardCount; ++i) {
\t\t\tconst fvc6::DirEntry& e = pf.dir[i];
\t\t\tCHECK(e.spanUnits >= fvc6::kShardUnitsMin
\t\t\t\t&& e.spanUnits <= fvc6::kShardUnitsShortMax);
\t\t\tCHECK(e.basePos() == (double)i);
\t\t\tCHECK(e.noteCount == 1);
\t\t}
\t\tstd::vector<fvc6::Note> decoded;
\t\tCHECK(fvc6::decodeFile(bytes.data(), bytes.size(), decoded));
\t\tCHECK(sameNotes(notes, decoded));
\t}''','''\t// Sparse notes with 1 s gaps: the short-gap rule was measured harmful
\t// (2-8x larger files), so adaptive shards keep multi-second spans.
\t{
\t\tstd::vector<fvc6::Note> notes = makeChart(40, 1.0, false);
\t\tstd::vector<uint8_t> bytes;
\t\tCHECK(fvc6::encodeFile(notes.data(), notes.size(), bytes));
\t\tfvc6::ParsedFile pf;
\t\tCHECK(fvc6::parseFile(bytes.data(), bytes.size(), pf));
\t\tCHECK(pf.hdr.shardCount > 0 && pf.hdr.shardCount < 40);
\t\tuint64_t total = 0;
\t\tfor (uint32_t i = 0; i < pf.hdr.shardCount; ++i) {
\t\t\tconst fvc6::DirEntry& e = pf.dir[i];
\t\t\tCHECK(e.spanUnits >= fvc6::kShardUnitsMin
\t\t\t\t&& e.spanUnits <= fvc6::kShardUnitsLongMax);
\t\t\tconst double grid = e.basePos() * 8.0;
\t\t\tCHECK(grid == std::floor(grid));
\t\t\tCHECK(e.noteCount > 0);
\t\t\ttotal += e.noteCount;
\t\t}
\t\tCHECK(total == notes.size());
\t\tstd::vector<fvc6::Note> decoded;
\t\tCHECK(fvc6::decodeFile(bytes.data(), bytes.size(), decoded));
\t\tCHECK(sameNotes(notes, decoded));
\t}''')
rep('''\t\tCHECK(pf.hdr.shardCount >= 2 && pf.hdr.shardCount <= notes.size());''',
    '''\t\tCHECK(pf.hdr.shardCount >= 1 && pf.hdr.shardCount <= notes.size());''')
rep('''\t\tCHECK(gpf.hdr.shardCount == 2);
\t\tCHECK(gpf.seekBaseSecond == 0);
\t\tCHECK(gpf.seekOffsets.size() == 4);
\t\tCHECK(gpf.seekOffsets[0] == gpf.offsets[0]);
\t\tCHECK(gpf.seekOffsets[1] == 0 && gpf.seekOffsets[2] == 0);
\t\tCHECK(gpf.seekOffsets[3] == gpf.offsets[1]);''','''\t\t// One adaptive 4 s shard covers both notes and all buckets it spans.
\t\tCHECK(gpf.hdr.shardCount == 1);
\t\tCHECK(gpf.seekBaseSecond == 0);
\t\tCHECK(gpf.seekOffsets.size() == 4);
\t\tfor (size_t b = 0; b < gpf.seekOffsets.size(); ++b)
\t\t\tCHECK(gpf.seekOffsets[b] == gpf.offsets[0]);''')
# streaming malformed-record parser starts after 11-byte v10 record header.
rep('''\t\tconst uint8_t* rp = bytes.data() + recOff + 2;
\t\tconst uint8_t* rend = bytes.data() + bytes.size();''','''\t\tconst uint8_t* rp = bytes.data() + recOff + 11;
\t\tconst uint8_t* rend = bytes.data() + bytes.size();''')
# deterministic size placeholder; exact hash filled after measurement.
rep('''\tCHECK(one == four);
\tCHECK(one.size() < 50000);''','''\tCHECK(one == four);
\tCHECK(one.size() == 23841);''')
p.write_bytes(s.replace('\n','\r\n').encode('utf-8'))

h=Path('src/underlying/data/chart/fvc6/fvc6.h')
t=h.read_bytes().decode('utf-8').replace('\r\n','\n')
t=t.replace('static constexpr uint64_t kMaxShardNotes = 50000;','static constexpr uint64_t kPlanMaxShardNotes = 50000;')
t=t.replace('cnt <= kMaxShardNotes','cnt <= kPlanMaxShardNotes')
h.write_bytes(t.replace('\n','\r\n').encode('utf-8'))
print('patched tests/planner')
