from pathlib import Path
p=Path('fvc-tests/test_fvc6_codec.cpp')
s=p.read_bytes().decode('utf-8').replace('\r\n','\n')
assert 'static void testAdaptiveAnd63Bit()' not in s
fn=r'''static void testAdaptiveAnd63Bit() {
	// Adaptive spans: a 2 s repetitive run gets a ~2 s shard, while a later
	// irregular section gets the 4 s fallback; all spans stay on the grid.
	{
		std::vector<fvc6::Note> notes;
		for (int i = 0; i < 40; ++i)
			notes.push_back(fvc6::makeNote((double)i * 0.05, 0.0, (uint32_t)(i % 4), 0, 0));
		const double irregular[] = { 10.0, 10.3, 10.7, 11.2, 12.0, 13.1, 14.5 };
		for (double pos : irregular)
			notes.push_back(fvc6::makeNote(pos, 0.0, 1, 0, 1));
		std::vector<uint8_t> bytes;
		CHECK(fvc6::encodeFile(notes.data(), notes.size(), bytes, 2));
		fvc6::ParsedFile pf;
		CHECK(fvc6::parseFile(bytes.data(), bytes.size(), pf));
		CHECK(pf.hdr.shardCount >= 2);
		CHECK(pf.dir[0].spanUnits == 16); // 2 s repeated run
		bool sawLong = false;
		for (uint32_t i = 0; i < pf.hdr.shardCount; ++i) {
			const fvc6::DirEntry& e = pf.dir[i];
			CHECK(e.spanUnits >= fvc6::kShardUnitsMin
				&& e.spanUnits <= fvc6::kShardUnitsLongMax);
			if (e.spanUnits == fvc6::kShardUnitsLongMax) sawLong = true;
		}
		CHECK(sawLong);
		std::vector<fvc6::Note> decoded;
		CHECK(fvc6::decodeFile(bytes.data(), bytes.size(), decoded));
		CHECK(sameNotes(notes, decoded));
	}
	// Dense rollback: 200k notes over 2 s measured smaller at 0.5 s than at
	// 2 s, so the planner caps shard density and uses 0.5 s shards.
	{
		std::vector<fvc6::Note> notes = makeChart(200000, 0.00001, false);
		std::vector<uint8_t> bytes;
		CHECK(fvc6::encodeFile(notes.data(), notes.size(), bytes, 2));
		fvc6::ParsedFile pf;
		CHECK(fvc6::parseFile(bytes.data(), bytes.size(), pf));
		CHECK(pf.hdr.shardCount == 4);
		for (uint32_t i = 0; i < pf.hdr.shardCount; ++i) {
			CHECK(pf.dir[i].spanUnits == 4); // 0.5 s
			CHECK(pf.dir[i].noteCount == 50000);
		}
		CHECK(bytes.size() <= 47200);
		std::vector<fvc6::Note> decoded;
		CHECK(fvc6::decodeFile(bytes.data(), bytes.size(), decoded));
		CHECK(sameNotes(notes, decoded));
	}
	// Gappy rollback: 1 s gaps measured much larger with short shards, so
	// the planner keeps multi-second spans and the file stays small.
	{
		std::vector<fvc6::Note> notes = makeChart(40, 1.0, false);
		std::vector<uint8_t> bytes;
		CHECK(fvc6::encodeFile(notes.data(), notes.size(), bytes));
		CHECK(bytes.size() < 1000);
		fvc6::ParsedFile pf;
		CHECK(fvc6::parseFile(bytes.data(), bytes.size(), pf));
		CHECK(pf.hdr.shardCount < 40);
		for (uint32_t i = 0; i < pf.hdr.shardCount; ++i)
			CHECK(pf.dir[i].spanUnits >= fvc6::kShardUnitsLongMin);
	}
	// 63-bit varints and gamma lengths.
	{
		std::vector<uint8_t> v;
		fvc6::putVar(v, fvc6::kMaxNoteCount);
		const uint8_t* p = v.data();
		const uint8_t* end = v.data() + v.size();
		uint64_t got = 0;
		CHECK(fvc6::getVar(p, end, got));
		CHECK(got == fvc6::kMaxNoteCount && p == end);
		uint16_t pU[64], pR[64];
		for (int i = 0; i < 64; ++i) { pU[i] = 32768u; pR[i] = 32768u; }
		std::vector<uint8_t> g;
		fvc6::ArithCoder ac;
		ac.encInit(g);
		fvc6::bwtPutGamma(ac, pU, pR, 5000000000ull);
		ac.encFlush();
		for (int i = 0; i < 64; ++i) { pU[i] = 32768u; pR[i] = 32768u; }
		fvc6::ArithCoder dc;
		dc.decInit(g.data(), g.data() + g.size());
		uint64_t z = 0;
		CHECK(fvc6::bwtGetGamma(dc, pU, pR, z));
		CHECK(z == 5000000000ull);
	}
	// 63-bit single-shard note count: a v10 record with 3,000,000,001
	// notes parses with 64-bit count/size fields (no 31-bit cap).
	{
		const uint64_t n = 3000000001ull;
		std::vector<uint8_t> pos;
		fvc6::putSVar(pos, 0);
		fvc6::putVar(pos, 1);
		pos.push_back(3);
		fvc6::putVar(pos, n);
		fvc6::putVar(pos, 0);
		fvc6::putVar(pos, 0);
		std::vector<uint8_t> body;
		fvc6::appendLE32(body, 7);
		fvc6::appendLE24(body, 9);
		body.push_back(1);
		fvc6::appendLE64(body, fvc6::bitsOf(0.25));
		body.insert(body.end(), pos.begin(), pos.end());
		std::vector<uint8_t> rec;
		rec.push_back(0x0F);
		rec.push_back(0x40);
		fvc6::appendLE64(rec, fvc6::bitsOf(0.0));
		rec.push_back((uint8_t)fvc6::kShardUnitsPerSecond);
		fvc6::putVar(rec, n);
		fvc6::putVar(rec, pos.size());
		uint16_t crc = fvc6::crc16Update(0xFFFFu, rec.data(), rec.size());
		crc = fvc6::crc16Update(crc, body.data(), body.size());
		fvc6::appendLE16(rec, crc);
		rec.insert(rec.end(), body.begin(), body.end());
		fvc6::ParsedFileShardRecord parsed;
		CHECK(fvc6::parseFileShardRecord(rec.data(), rec.size(), parsed));
		CHECK(parsed.noteCount == n);
		CHECK(parsed.meta.recordBytes == rec.size());
		CHECK(parsed.meta.posBytes == pos.size());
		CHECK(parsed.meta.spanUnits == fvc6::kShardUnitsPerSecond);
		// Same 63-bit count in a complete v10 file header.
		std::vector<uint8_t> gb;
		gb.insert(gb.end(), { 'F', 'G', 'D', '1' });
		fvc6::putVar(gb, 0);
		fvc6::appendLE16(gb, fvc6::crc16ccitt(gb.data(), gb.size()));
		const uint64_t dataOffset = sizeof(fvc6::FileHeader) + 8u;
		const uint64_t recOff = dataOffset + gb.size();
		const uint64_t fileBytes = recOff + rec.size();
		std::vector<uint8_t> file((size_t)fileBytes, 0);
		for (int k = 0; k < 8; ++k) file[sizeof(fvc6::FileHeader) + k] = (uint8_t)((recOff >> (8 * k)) & 0xFFu);
		std::memcpy(file.data() + dataOffset, gb.data(), gb.size());
		std::memcpy(file.data() + recOff, rec.data(), rec.size());
		fvc6::FileHeader fh{};
		std::memcpy(fh.magic, "FVC6", 4);
		fh.ver = fvc6::kFileVersion;
		fh.headerBytes = sizeof(fvc6::FileHeader);
		fh.shardCount = 1;
		fh.noteCount = n;
		fh.dirOffset = sizeof(fvc6::FileHeader);
		fh.dataOffset = dataOffset;
		fh.fileBytes = fileBytes;
		fh.bodyHash = fvc6::fnv1a(file.data() + sizeof(fvc6::FileHeader), file.size() - sizeof(fvc6::FileHeader));
		std::memcpy(file.data(), &fh, sizeof(fh));
		fvc6::ParsedFile pf;
		CHECK(fvc6::parseFile(file.data(), file.size(), pf));
		CHECK(pf.hdr.noteCount == n);
		CHECK(pf.dir[0].noteCount == n);
		CHECK(pf.dir[0].compressedBytes == rec.size());
		CHECK(pf.seekOffsets.size() == 1 && pf.seekOffsets[0] == recOff);
	}
	// Raw 63-bit row-count modes decode correctly (tick mode 4, row mode 2).
	{
		std::vector<uint8_t> plane;
		fvc6::putSVar(plane, 0);
		fvc6::putVar(plane, 1);
		plane.push_back(4);
		fvc6::putVar(plane, 0);
		fvc6::putVar(plane, 0);
		fvc6::ArithCoder ac;
		ac.encInit(plane);
		fvc6::arithRawPut(ac, 3, 63);
		ac.encFlush();
		std::vector<fvc6::Note> out(3);
		const uint16_t flags = (uint16_t)(fvc6::kFlagPosRow | fvc6::kFlagPosTick);
		CHECK(fvc6::decodePosInto(plane.data(), plane.size(), 3, 0, flags, 0.0, out.data()));
		for (const fvc6::Note& q : out) CHECK(q.pos == 0.0);
	}
	{
		std::vector<uint8_t> plane;
		fvc6::putVar(plane, 0);
		fvc6::putVar(plane, 1);
		fvc6::putVar(plane, 0);
		fvc6::putVar(plane, 1);
		plane.push_back(2);
		fvc6::putVar(plane, 0);
		fvc6::ArithCoder ac;
		ac.encInit(plane);
		fvc6::arithRawPut(ac, 3, 63);
		ac.encFlush();
		std::vector<fvc6::Note> out(3);
		CHECK(fvc6::decodePosInto(plane.data(), plane.size(), 3, 0, fvc6::kFlagPosRow, 0.0, out.data()));
		for (const fvc6::Note& q : out) CHECK(q.pos == 0.0);
	}
}

'''
i=s.index('int main() {')
s=s[:i]+fn+s[i:]
s=s.replace('\ttestRoundTrip();\n','\ttestRoundTrip();\n\ttestAdaptiveAnd63Bit();\n',1)
p.write_bytes(s.replace('\n','\r\n').encode('utf-8'))
print('added adaptive/63-bit tests')
