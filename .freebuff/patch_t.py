from pathlib import Path
p=Path('fvc-tests/test_fvc6_codec.cpp')
s=p.read_bytes().decode('utf-8').replace('\r\n','\n')
def rep(old,new,cnt=1):
    global s
    assert old in s, ('missing',old[:100])
    s=s.replace(old,new,cnt)

# Replace testConstantShards with adaptive-span assertions.
a=s.index('static void testConstantShards() {')
b=s.index('static void testSoaPlanes() {')
new=r'''static void testConstantShards() {
	// Sparse notes with 1 s gaps use short shards (0.125-0.5 s).
	{
		std::vector<fvc6::Note> notes = makeChart(40, 1.0, false);
		std::vector<uint8_t> bytes;
		CHECK(fvc6::encodeFile(notes.data(), notes.size(), bytes));
		fvc6::ParsedFile pf;
		CHECK(fvc6::parseFile(bytes.data(), bytes.size(), pf));
		CHECK(pf.hdr.shardCount == 40);
		for (uint32_t i = 0; i < pf.hdr.shardCount; ++i) {
			const fvc6::DirEntry& e = pf.dir[i];
			CHECK(e.spanUnits >= fvc6::kShardUnitsMin
				&& e.spanUnits <= fvc6::kShardUnitsShortMax);
			CHECK(e.basePos() == (double)i);
			CHECK(e.noteCount == 1);
		}
		std::vector<fvc6::Note> decoded;
		CHECK(fvc6::decodeFile(bytes.data(), bytes.size(), decoded));
		CHECK(sameNotes(notes, decoded));
	}
	// Dense: 25k notes inside one second -> one shard, at most 4 s.
	{
		std::vector<fvc6::Note> notes = makeChart(25000, 0.00004, false);
		std::vector<uint8_t> bytes;
		CHECK(fvc6::encodeFile(notes.data(), notes.size(), bytes, 2));
		fvc6::ParsedFile pf;
		CHECK(fvc6::parseFile(bytes.data(), bytes.size(), pf));
		CHECK(pf.hdr.shardCount == 1);
		CHECK(pf.dir[0].noteCount == 25000);
		CHECK(fvc6::doubleOf(pf.dir[0].firstPosBits) == 0.0);
		CHECK(pf.dir[0].spanUnits >= fvc6::kShardUnitsMin
			&& pf.dir[0].spanUnits <= fvc6::kShardUnitsLongMax);
		std::vector<fvc6::Note> one;
		CHECK(fvc6::decodeFileShard(bytes.data() + pf.offsets[0],
			pf.dir[0].compressedBytes, pf.dir[0], one));
		CHECK(one.size() == notes.size());
		CHECK(sameNotes(notes, one));
	}
	// Shard starts are aligned to the 1/8 s grid, including negatives.
	{
		std::vector<fvc6::Note> notes;
		notes.push_back(fvc6::makeNote(-1.75, 0.0, 0, 0, 0));
		notes.push_back(fvc6::makeNote(-0.25, 0.0, 1, 0, 1));
		notes.push_back(fvc6::makeNote(0.0, 0.0, 2, 0, 0));
		notes.push_back(fvc6::makeNote(0.99, 0.0, 3, 0, 1));
		notes.push_back(fvc6::makeNote(1.0, 0.0, 0, 0, 0));
		std::vector<uint8_t> bytes;
		CHECK(fvc6::encodeFile(notes.data(), notes.size(), bytes));
		fvc6::ParsedFile pf;
		CHECK(fvc6::parseFile(bytes.data(), bytes.size(), pf));
		CHECK(pf.hdr.shardCount >= 2 && pf.hdr.shardCount <= notes.size());
		CHECK(pf.seekBaseSecond == -2);
		CHECK(pf.seekOffsets.size() == 4);
		for (uint32_t i = 0; i < pf.hdr.shardCount; ++i) {
			const fvc6::DirEntry& e = pf.dir[i];
			CHECK(e.spanUnits >= fvc6::kShardUnitsMin
				&& e.spanUnits <= fvc6::kShardUnitsLongMax);
			const double grid = e.basePos() * 8.0;
			CHECK(grid == std::floor(grid));
			if (i) CHECK(pf.dir[i - 1].endPos() <= e.basePos());
		}
		std::vector<fvc6::Note> dec;
		CHECK(fvc6::decodeFile(bytes.data(), bytes.size(), dec));
		CHECK(sameNotes(notes, dec));
	}
}

'''
s=s[:a]+new+s[b:]

# Replace testSeekTables with adaptive shard routing/seek checks.
a=s.index('static void testSeekTables() {')
b=s.index('static void testLegacyShardHeaders() {')
new=r'''static void testSeekTables() {
	std::vector<fvc6::Note> notes = makeChart(5000, 0.005, true);
	std::vector<uint8_t> bytes;
	CHECK(fvc6::encodeFile(notes.data(), notes.size(), bytes, 2));
	fvc6::ParsedFile pf;
	CHECK(fvc6::parseFile(bytes.data(), bytes.size(), pf));
	CHECK(pf.hdr.ver == fvc6::kFileVersion);
	CHECK(pf.hdr.shardCount > 0 && pf.hdr.shardCount <= 25);
	CHECK(pf.seekBaseSecond == 0);
	CHECK(pf.seekOffsets.size() == 25);
	CHECK(pf.hdr.dataOffset == sizeof(fvc6::FileHeader) + pf.seekOffsets.size() * 8u);
	// The seek table has a literal 64-bit offset for every 1 s bucket:
	// the first shard that overlaps that second, or 0 for an empty second.
	for (size_t b = 0; b < pf.seekOffsets.size(); ++b) {
		uint64_t expect = 0;
		for (uint32_t i = 0; i < pf.hdr.shardCount; ++i) {
			const fvc6::DirEntry& e = pf.dir[i];
			if (e.basePos() < (double)(b + 1) && e.endPos() > (double)b) {
				expect = pf.offsets[i];
				break;
			}
		}
		CHECK(pf.seekOffsets[b] == expect);
		if (expect != 0) {
			CHECK(pf.seekOffsets[b] >= pf.hdr.dataOffset);
			CHECK(pf.seekOffsets[b] < bytes.size());
		}
		// The bytes in the binary match the literal offset values.
		const uint8_t* row = bytes.data() + sizeof(fvc6::FileHeader) + b * 8u;
		uint64_t stored = 0;
		for (int k = 0; k < 8; ++k) stored |= (uint64_t)row[k] << (8 * k);
		CHECK(stored == pf.seekOffsets[b]);
	}
	for (uint32_t i = 0; i < pf.hdr.shardCount; ++i) {
		const fvc6::DirEntry& e = pf.dir[i];
		CHECK(e.spanUnits >= fvc6::kShardUnitsMin
			&& e.spanUnits <= fvc6::kShardUnitsLongMax);
		CHECK(e.endPos() - e.basePos() == (double)e.spanUnits * fvc6::kShardUnitSeconds);
		// Position form is carried by bit 7 (row) and bit 6 (tick) of the
		// record scale byte, not a payload marker byte.
		const uint8_t scaleByte = bytes[(size_t)pf.offsets[i] + 1];
		const bool recordRow = (scaleByte & 0x80u) != 0;
		const bool recordTick = (scaleByte & 0x40u) != 0;
		const bool dirRow = (e.flags & fvc6::kFlagPosRow) != 0;
		const bool dirTick = (e.flags & fvc6::kFlagPosTick) != 0;
		CHECK((recordRow || recordTick) == dirRow);
		CHECK(recordTick == dirTick);
		CHECK(!(recordRow && recordTick));
		CHECK((scaleByte & 0x3Fu) == (uint8_t)e.scaleExp);
	}
	// Routing probes (including gaps/out of range fallback).
	const double probes[] = { -0.5, 0.0, 0.5, 1.0, 1.999, 2.0, 7.25, 12.5, 24.99, 100.0 };
	for (double p : probes) {
		uint32_t expect = 0;
		for (uint32_t i = 0; i < pf.hdr.shardCount; ++i)
			if (pf.dir[i].basePos() <= p) expect = i;
		CHECK(pf.shardForPosition(p) == expect);
	}
	// Full-file decode defines the expected per-second note sets and per-shard
	// note lists without relying on one shard per second.
	std::vector<fvc6::Note> all;
	CHECK(fvc6::decodeFile(bytes.data(), bytes.size(), all));
	CHECK(sameNotes(notes, all));
	std::vector<fvc6::Note> fullShard;
	size_t at = 0;
	uint64_t rangeChecks = 0;
	for (uint32_t i = 0; i < pf.hdr.shardCount; ++i) {
		const fvc6::DirEntry& e = pf.dir[i];
		const uint8_t* payload = bytes.data() + (size_t)pf.offsets[i];
		std::vector<fvc6::Note> full;
		CHECK(fvc6::decodeFileShard(payload, (size_t)e.compressedBytes, e, full));
		CHECK(full.size() == e.noteCount);
		CHECK(at + full.size() <= all.size());
		for (size_t k = 0; k < full.size(); ++k)
			CHECK(fvc6::bitsOf(full[k].pos) == fvc6::bitsOf(all[at + k].pos));
		at += full.size();
		auto checkRange = [&](uint64_t first, uint64_t count) {
			std::vector<fvc6::Note> part;
			CHECK(fvc6::decodeFileShardRange(payload, (size_t)e.compressedBytes, e, first, count, part));
			bool same = part.size() == count;
			for (uint64_t k = 0; same && k < count; ++k) {
				same = fvc6::bitsOf(part[(size_t)k].pos) == fvc6::bitsOf(full[(size_t)(first + k)].pos)
					&& fvc6::bitsOf(part[(size_t)k].dur) == fvc6::bitsOf(full[(size_t)(first + k)].dur)
					&& part[(size_t)k].idx == full[(size_t)(first + k)].idx
					&& part[(size_t)k].kindLo == full[(size_t)(first + k)].kindLo;
			}
			CHECK(same);
			++rangeChecks;
		};
		const uint64_t n = e.noteCount;
		checkRange(0, 1);
		checkRange(n - 1, 1);
		checkRange(n / 3, n - n / 3);
		for (uint64_t q = 1; q <= 4; ++q) {
			const uint64_t first = n * q / 5u;
			const uint64_t count = std::min<uint64_t>(n - first, q * 7u + 1u);
			if (count) checkRange(first, count);
		}
	}
	CHECK(at == all.size());
	CHECK(rangeChecks > 20);
	// Fast read: literal table entry -> direct record decode, no directory.
	uint64_t off = 0;
	CHECK(fvc6::findSeekOffsetForTime(bytes.data(), bytes.size(), 7.25, off));
	CHECK(off == pf.seekOffsets[7]);
	CHECK(!fvc6::findSeekOffsetForTime(bytes.data(), bytes.size(), -0.5, off));
	CHECK(!fvc6::findSeekOffsetForTime(bytes.data(), bytes.size(), 25.0, off));
	std::vector<fvc6::Note> direct;
	CHECK(fvc6::decodeFileShardAtTime(bytes.data(), bytes.size(), 7.25, direct));
	std::vector<fvc6::Note> expectSecond;
	for (const fvc6::Note& n : all) if (std::floor(n.pos) == 7.0) expectSecond.push_back(n);
	CHECK(sameNotes(direct, expectSecond));
	for (const fvc6::Note& n : direct) CHECK(std::floor(n.pos) == 7.0);
	// decodeFileShardAt takes the record's own base (adaptive shard start).
	{
		const uint32_t si = pf.shardForPosition(7.25);
		const fvc6::DirEntry& se = pf.dir[si];
		std::vector<fvc6::Note> byOffset;
		CHECK(fvc6::decodeFileShardAt(bytes.data(), bytes.size(), pf.seekOffsets[7],
			se.basePos(), byOffset));
		CHECK(byOffset.size() == se.noteCount);
	}

	// Sparse seconds leave literal 0 entries; fast read returns an empty result.
	{
		std::vector<fvc6::Note> gapNotes;
		gapNotes.push_back(fvc6::makeNote(0.5, 0.0, 0, 0, 0));
		gapNotes.push_back(fvc6::makeNote(3.5, 0.0, 1, 0, 1));
		std::vector<uint8_t> gapBytes;
		CHECK(fvc6::encodeFile(gapNotes.data(), gapNotes.size(), gapBytes));
		fvc6::ParsedFile gpf;
		CHECK(fvc6::parseFile(gapBytes.data(), gapBytes.size(), gpf));
		CHECK(gpf.hdr.shardCount == 2);
		CHECK(gpf.seekBaseSecond == 0);
		CHECK(gpf.seekOffsets.size() == 4);
		CHECK(gpf.seekOffsets[0] == gpf.offsets[0]);
		CHECK(gpf.seekOffsets[1] == 0 && gpf.seekOffsets[2] == 0);
		CHECK(gpf.seekOffsets[3] == gpf.offsets[1]);
		std::vector<fvc6::Note> empty;
		CHECK(fvc6::decodeFileShardAtTime(gapBytes.data(), gapBytes.size(), 1.2, empty));
		CHECK(empty.empty());
		std::vector<fvc6::Note> last;
		CHECK(fvc6::decodeFileShardAtTime(gapBytes.data(), gapBytes.size(), 3.9, last));
		CHECK(last.size() == 1 && last[0].idx == 1);
	}
}

'''
s=s[:a]+new+s[b:]

# fileShardRecordFromDir callers use shard base.
rep('''\t\t\tCHECK(fvc6::decodeFileShardBodyTo(rec, fvc6::doubleOf(pf.dir[i].firstPosBits),
\t\t\t\tgdur, pf.globalDurBits.size(), buf.data()));''','''\t\t\tCHECK(fvc6::decodeFileShardBodyTo(rec, pf.dir[i].basePos(),
\t\t\t\tgdur, pf.globalDurBits.size(), buf.data()));''')

p.write_bytes(s.replace('\n','\r\n').encode('utf-8'))
print('patched codec tests')
