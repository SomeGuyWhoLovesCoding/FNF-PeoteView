from pathlib import Path
p=Path('fvc-tests/test_core_fvc6.cpp')
s=p.read_bytes().decode('utf-8').replace('\r\n','\n')
def rep(old,new,cnt=1):
    global s
    assert old in s, ('missing',old[:120])
    s=s.replace(old,new,cnt)
rep('''\tCHECK(!pf.seekOffsets.empty());
\tCHECK(pf.seekOffsets.size() == pf.hdr.shardCount);
\tfor (uint32_t i = 0; i < pf.hdr.shardCount; ++i) {
\t\tconst double base = fvc6::doubleOf(pf.dir[i].firstPosBits);
\t\tCHECK(base == std::floor(base));
\t\tCHECK(pf.seekOffsets[i] == (uint32_t)pf.offsets[i]);
\t\tstd::vector<fvc6::Note> one;
\t\tCHECK(fvc6::decodeFileShard(bytes.data() + pf.offsets[i],
\t\t\tpf.dir[i].compressedBytes, pf.dir[i], one));
\t\tCHECK(!one.empty());
\t\tCHECK(one.back().pos - one.front().pos <= 1.0 + 1e-12);
\t\tCHECK(std::floor(one.front().pos) == fvc6::doubleOf(pf.dir[i].firstPosBits));
\t\tfor (const fvc6::Note& note : one)
\t\t\tCHECK(std::floor(note.pos) == fvc6::doubleOf(pf.dir[i].firstPosBits));
\t}''','''\tCHECK(!pf.seekOffsets.empty());
\tCHECK(pf.hdr.dataOffset == sizeof(fvc6::FileHeader) + pf.seekOffsets.size() * 8u);
\t// Adaptive shards may span several seconds; the seek table has one
\t// 64-bit offset per 1 s bucket pointing at the first overlapping shard.
\tfor (size_t b = 0; b < pf.seekOffsets.size(); ++b) {
\t\tuint64_t expect = 0;
\t\tfor (uint32_t i = 0; i < pf.hdr.shardCount; ++i) {
\t\t\tconst fvc6::DirEntry& e = pf.dir[i];
\t\t\tif (e.basePos() < (double)(b + 1) && e.endPos() > (double)b) {
\t\t\t\texpect = pf.offsets[i];
\t\t\t\tbreak;
\t\t\t}
\t\t}
\t\tCHECK(pf.seekOffsets[b] == expect);
\t}
\tfor (uint32_t i = 0; i < pf.hdr.shardCount; ++i) {
\t\tconst fvc6::DirEntry& e = pf.dir[i];
\t\tCHECK(e.spanUnits >= fvc6::kShardUnitsMin
\t\t\t&& e.spanUnits <= fvc6::kShardUnitsLongMax);
\t\tconst double grid = e.basePos() * 8.0;
\t\tCHECK(grid == std::floor(grid));
\t\tstd::vector<fvc6::Note> one;
\t\tCHECK(fvc6::decodeFileShard(bytes.data() + pf.offsets[i],
\t\t\te.compressedBytes, e, one));
\t\tCHECK(!one.empty());
\t\tCHECK(one.size() == e.noteCount);
\t\tCHECK(one.back().pos >= e.basePos() && one.back().pos < e.endPos());
\t\tCHECK(one.front().pos >= e.basePos() && one.front().pos < e.endPos());
\t\tfor (const fvc6::Note& note : one)
\t\t\tCHECK(note.pos >= e.basePos() && note.pos < e.endPos());
\t}''')
# v10 record header for hand-crafted 16M+ note count test.
rep('''\tstd::vector<uint8_t> rec;
\trec.push_back(0x0F);            // constMask 0x0F (all non-position fields)
\trec.push_back(0x40);            // tick position mode, scale 0
\tfvc6::putVar(rec, n);''','''\tstd::vector<uint8_t> rec;
\trec.push_back(0x0F);            // constMask 0x0F (all non-position fields)
\trec.push_back(0x40);            // tick position mode, scale 0
\tfvc6::appendLE64(rec, fvc6::bitsOf(0.0)); // v10 shard base
\trec.push_back((uint8_t)fvc6::kShardUnitsPerSecond); // 1 s span
\tfvc6::putVar(rec, n);''')
p.write_bytes(s.replace('\n','\r\n').encode('utf-8'))
print('patched core tests')
