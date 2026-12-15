// FVC6 codec tests: SOA planes, constant 1-second shards, literal file
// position seek tables, direct-from-offset reads, exact round-trip,
// corruption rejection, Store API.
#include "../src/underlying/data/chart/fvc6/fvc6.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

static int gFailures = 0;
static int gChecks = 0;

#define CHECK(cond) do { \
	++gChecks; \
	if (!(cond)) { \
		std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
		++gFailures; \
	} \
} while (0)

static std::vector<fvc6::Note> makeChart(size_t n, double step, bool sustains) {
	std::vector<fvc6::Note> notes;
	notes.reserve(n);
	for (size_t i = 0; i < n; ++i) {
		const double pos = (double)i * step;
		const uint32_t idx = (uint32_t)(i % 4);
		const uint32_t lane = (uint32_t)((i / 4) % 2);
		const uint32_t type = lane;
		const double dur = (sustains && (i % 8) == 0) ? step * 3.0 : 0.0;
		notes.push_back(fvc6::makeNote(pos, dur, idx, type, lane));
	}
	return notes;
}

static bool sameNotes(const std::vector<fvc6::Note>& a, const std::vector<fvc6::Note>& b) {
	if (a.size() != b.size()) return false;
	for (size_t i = 0; i < a.size(); ++i) {
		if (fvc6::bitsOf(a[i].pos) != fvc6::bitsOf(b[i].pos)) return false;
		if (fvc6::bitsOf(a[i].dur) != fvc6::bitsOf(b[i].dur)) return false;
		if (a[i].idx != b[i].idx) return false;
		if (a[i].kindLo != b[i].kindLo) return false;
	}
	return true;
}

static void testRoundTrip() {
	std::vector<fvc6::Note> notes;
	// Non-dyadic positions, full-width index/type/lane, mixed durations.
	const double pos[] = { -1.0, -0.25, 0.0, 0.001, 1.0 / 3.0, 0.5, 0.5000000000000001, 10.0 / 7.0, 2.25 };
	const double dur[] = { 0.0, 0.0, 0.0, 0.0, 0.125, 0.0, 1.0 / 9.0, 0.0, 3.5 };
	for (size_t i = 0; i < 9; ++i) {
		fvc6::Note n = fvc6::makeNote(pos[i], dur[i],
			(uint32_t)(0xDEADBEEFu - (uint32_t)i * 7919u),
			(uint32_t)(0xABCDEFu - (uint32_t)i * 131u),
			(uint32_t)(255u - i));
		notes.push_back(n);
	}
	std::vector<uint8_t> bytes;
	CHECK(fvc6::encodeFile(notes.data(), notes.size(), bytes, 2));
	fvc6::ParsedFile pf;
	CHECK(fvc6::parseFile(bytes.data(), bytes.size(), pf));
	CHECK(pf.hdr.noteCount == notes.size());
	std::vector<fvc6::Note> decoded;
	CHECK(fvc6::decodeFile(bytes.data(), bytes.size(), decoded));
	CHECK(sameNotes(notes, decoded));
	// Every shard is independently decodable.
	size_t total = 0;
	for (uint32_t i = 0; i < pf.hdr.shardCount; ++i) {
		std::vector<fvc6::Note> one;
		CHECK(fvc6::decodeFileShard(bytes.data() + pf.offsets[i],
			pf.dir[i].compressedBytes, pf.dir[i], one));
		CHECK(one.size() == pf.dir[i].noteCount);
		total += one.size();
	}
	CHECK(total == notes.size());
}

static void testConstantShards() {
	// Sparse: one note per second -> literally one shard per 1-second bucket.
	{
		std::vector<fvc6::Note> notes = makeChart(40, 1.0, false);
		std::vector<uint8_t> bytes;
		CHECK(fvc6::encodeFile(notes.data(), notes.size(), bytes));
		fvc6::ParsedFile pf;
		CHECK(fvc6::parseFile(bytes.data(), bytes.size(), pf));
		CHECK(pf.hdr.shardCount == 40);
		for (uint32_t i = 0; i < pf.hdr.shardCount; ++i) {
			const double base = fvc6::doubleOf(pf.dir[i].firstPosBits);
			CHECK(base == std::floor(base)); // literal whole-second bucket base
			CHECK(base == (double)i);
		}
	}
	// Dense: 25k notes inside one second -> one 1-second shard (no adaptive split).
	{
		std::vector<fvc6::Note> notes = makeChart(25000, 0.00004, false);
		std::vector<uint8_t> bytes;
		CHECK(fvc6::encodeFile(notes.data(), notes.size(), bytes, 2));
		fvc6::ParsedFile pf;
		CHECK(fvc6::parseFile(bytes.data(), bytes.size(), pf));
		CHECK(pf.hdr.shardCount == 1);
		CHECK(pf.dir[0].noteCount == 25000);
		CHECK(fvc6::doubleOf(pf.dir[0].firstPosBits) == 0.0);
		std::vector<fvc6::Note> one;
		CHECK(fvc6::decodeFileShard(bytes.data() + pf.offsets[0],
			pf.dir[0].compressedBytes, pf.dir[0], one));
		CHECK(one.size() == notes.size());
		CHECK(sameNotes(notes, one));
	}
	// Buckets are aligned to floor(pos), including negative positions.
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
		CHECK(pf.hdr.shardCount == 4); // seconds -2, -1, 0, 1
		CHECK(pf.seekBaseSecond == -2);
		CHECK(pf.seekOffsets.size() == 4);
		for (uint32_t i = 0; i < 4; ++i) CHECK(pf.seekOffsets[i] != 0);
		CHECK(fvc6::doubleOf(pf.dir[0].firstPosBits) == -2.0);
		CHECK(fvc6::doubleOf(pf.dir[1].firstPosBits) == -1.0);
		CHECK(pf.dir[0].noteCount == 1 && pf.dir[1].noteCount == 1);
		CHECK(pf.dir[2].noteCount == 2 && pf.dir[3].noteCount == 1);
		std::vector<fvc6::Note> dec;
		CHECK(fvc6::decodeFile(bytes.data(), bytes.size(), dec));
		CHECK(sameNotes(notes, dec));
	}
}

static void testSoaPlanes() {
	// Constant fields fold into the header; the remaining planes are separate.
	std::vector<fvc6::Note> notes;
	for (int i = 0; i < 64; ++i)
		notes.push_back(fvc6::makeNote((double)i * 0.01, 0.0, 3, 1, 0));
	std::vector<uint8_t> bytes;
	CHECK(fvc6::encodeFile(notes.data(), notes.size(), bytes));
	fvc6::ParsedFile pf;
	CHECK(fvc6::parseFile(bytes.data(), bytes.size(), pf));
	CHECK(pf.hdr.shardCount > 0);
	const fvc6::DirEntry& sh = pf.dir[0];
	CHECK(sh.constMask == 0x0F);
	CHECK(sh.idxBytes == 0 && sh.laneBytes == 0 && sh.typeBytes == 0 && sh.durBytes == 0);
	CHECK(sh.posBytes > 0);

	// Non-constant index/type/lane each get their own plane.
	std::vector<fvc6::Note> mixed = makeChart(300, 0.01, true);
	std::vector<uint8_t> mixedBytes;
	CHECK(fvc6::encodeFile(mixed.data(), mixed.size(), mixedBytes));
	fvc6::ParsedFile mpf;
	CHECK(fvc6::parseFile(mixedBytes.data(), mixedBytes.size(), mpf));
	CHECK(mpf.hdr.shardCount > 0);
	const fvc6::DirEntry& mh = mpf.dir[0];
	CHECK(mh.constMask == 0);
	CHECK(mh.posBytes > 0 && mh.durBytes > 0);
	CHECK(mh.idxBytes > 0 && mh.laneBytes > 0 && mh.typeBytes > 0);
	const size_t recordBytes = mpf.dir[0].compressedBytes;
	CHECK(recordBytes > (size_t)mh.posBytes + mh.durBytes + mh.idxBytes + mh.laneBytes
		+ mh.typeBytes); // embedded record header, no checkpoint bloat

	// Changing only the index plane must not change the other planes.
	std::vector<fvc6::Note> changed = mixed;
	for (fvc6::Note& n : changed) n.idx = (n.idx + 1u) & 3u;
	std::vector<uint8_t> changedBytes;
	CHECK(fvc6::encodeFile(changed.data(), changed.size(), changedBytes));
	fvc6::ParsedFile cpf;
	CHECK(fvc6::parseFile(changedBytes.data(), changedBytes.size(), cpf));
	const fvc6::DirEntry& ch = cpf.dir[0];
	CHECK(ch.posBytes == mh.posBytes);
	CHECK(ch.durBytes == mh.durBytes);
	CHECK(ch.laneBytes == mh.laneBytes);
	CHECK(ch.typeBytes == mh.typeBytes);
}

static void testSeekTables() {
	std::vector<fvc6::Note> notes = makeChart(5000, 0.005, true);
	std::vector<uint8_t> bytes;
	CHECK(fvc6::encodeFile(notes.data(), notes.size(), bytes, 2));
	fvc6::ParsedFile pf;
	CHECK(fvc6::parseFile(bytes.data(), bytes.size(), pf));
	CHECK(pf.hdr.ver == fvc6::kFileVersion);
	CHECK(pf.hdr.shardCount == 25);
	CHECK(pf.seekBaseSecond == 0);
	CHECK(pf.seekOffsets.size() == 25);
	CHECK(pf.hdr.dataOffset == sizeof(fvc6::FileHeader) + pf.seekOffsets.size() * 4u);
	for (size_t i = 0; i < pf.seekOffsets.size(); ++i) {
		// The table stores literal absolute file byte offsets of the shards.
		CHECK(pf.seekOffsets[i] == (uint32_t)pf.offsets[i]);
		CHECK(pf.seekOffsets[i] >= pf.hdr.dataOffset);
		CHECK((size_t)pf.seekOffsets[i] < bytes.size());
		if (i) CHECK(pf.seekOffsets[i] > pf.seekOffsets[i - 1]);
		{
			const double base = fvc6::doubleOf(pf.dir[i].firstPosBits);
			CHECK(base == std::floor(base));
		}
		// The bytes in the binary match the literal offset values.
		const uint8_t* row = bytes.data() + sizeof(fvc6::FileHeader) + i * 4u;
		const uint32_t stored = (uint32_t)row[0] | ((uint32_t)row[1] << 8)
			| ((uint32_t)row[2] << 16) | ((uint32_t)row[3] << 24);
		CHECK(stored == pf.seekOffsets[i]);
		// Row-coded position form is carried by bit 7 of the record scale
		// byte, not a payload marker byte.
		const uint8_t scaleByte = bytes[(size_t)pf.offsets[i] + 1];
		const bool recordRow = (scaleByte & 0x80u) != 0;
		const bool dirRow = (pf.dir[i].flags & fvc6::kFlagPosRow) != 0;
		CHECK(recordRow == dirRow);
		CHECK((scaleByte & 0x7Fu) == (uint8_t)pf.dir[i].scaleExp);
	}
	// Routing probes (including gaps/out of range fallback).
	const double probes[] = { -0.5, 0.0, 0.5, 1.0, 1.999, 2.0, 7.25, 12.5, 24.99, 100.0 };
	for (double p : probes) {
		uint32_t expect = 0;
		for (uint32_t i = 0; i < pf.hdr.shardCount; ++i)
			if (fvc6::doubleOf(pf.dir[i].firstPosBits) <= p) expect = i;
		CHECK(pf.shardForPosition(p) == expect);
	}
	// Fast read: literal table entry -> direct record decode, no directory.
	uint32_t off = 0;
	CHECK(fvc6::findSeekOffsetForTime(bytes.data(), bytes.size(), 7.25, off));
	CHECK(off == pf.seekOffsets[7]);
	CHECK(!fvc6::findSeekOffsetForTime(bytes.data(), bytes.size(), -0.5, off));
	CHECK(!fvc6::findSeekOffsetForTime(bytes.data(), bytes.size(), 25.0, off));
	std::vector<fvc6::Note> direct;
	CHECK(fvc6::decodeFileShardAtTime(bytes.data(), bytes.size(), 7.25, direct));
	std::vector<fvc6::Note> byOffset;
	CHECK(fvc6::decodeFileShardAt(bytes.data(), bytes.size(), pf.seekOffsets[7], 7.0, byOffset));
	CHECK(direct.size() == pf.dir[7].noteCount);
	CHECK(direct.size() == byOffset.size() && sameNotes(direct, byOffset));
	for (const fvc6::Note& n : direct) CHECK(std::floor(n.pos) == 7.0);

	// Literal seek entries for every shard decode the same notes as the
	// parsed directory path, and range decode remains compatible.
	size_t rangeChecks = 0;
	for (uint32_t s = 0; s < pf.hdr.shardCount; ++s) {
		const fvc6::DirEntry& e = pf.dir[s];
		const uint8_t* payload = bytes.data() + pf.offsets[s];
		std::vector<fvc6::Note> full;
		CHECK(fvc6::decodeFileShard(payload, e.compressedBytes, e, full));
		CHECK(full.size() == e.noteCount);
		std::vector<fvc6::Note> atTime;
		CHECK(fvc6::decodeFileShardAtTime(bytes.data(), bytes.size(),
			(double)s + 0.5, atTime));
		CHECK(atTime.size() == full.size() && sameNotes(full, atTime));
		auto checkRange = [&](uint32_t first, uint32_t count) {
			std::vector<fvc6::Note> part;
			CHECK(fvc6::decodeFileShardRange(payload, e.compressedBytes, e, first, count, part));
			bool same = part.size() == count;
			for (uint32_t k = 0; same && k < count; ++k) {
				same = fvc6::bitsOf(part[k].pos) == fvc6::bitsOf(full[first + k].pos)
					&& fvc6::bitsOf(part[k].dur) == fvc6::bitsOf(full[first + k].dur)
					&& part[k].idx == full[first + k].idx
					&& part[k].kindLo == full[first + k].kindLo;
			}
			CHECK(same);
			++rangeChecks;
		};
		const uint32_t n = e.noteCount;
		checkRange(0, 1);
		checkRange(n - 1, 1);
		checkRange(n / 3, n - n / 3);
		for (uint32_t q = 1; q <= 4; ++q) {
			const uint32_t first = (uint32_t)((uint64_t)n * q / 5u);
			const uint32_t count = std::min<uint32_t>(n - first, q * 7u + 1u);
			if (count) checkRange(first, count);
		}
	}
	CHECK(rangeChecks > 100);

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
		CHECK(gpf.seekOffsets[0] == (uint32_t)gpf.offsets[0]);
		CHECK(gpf.seekOffsets[1] == 0 && gpf.seekOffsets[2] == 0);
		CHECK(gpf.seekOffsets[3] == (uint32_t)gpf.offsets[1]);
		CHECK(gpf.shardForPosition(1.2) == 0);
		std::vector<fvc6::Note> empty;
		CHECK(fvc6::decodeFileShardAtTime(gapBytes.data(), gapBytes.size(), 1.2, empty));
		CHECK(empty.empty());
		std::vector<fvc6::Note> last;
		CHECK(fvc6::decodeFileShardAtTime(gapBytes.data(), gapBytes.size(), 3.9, last));
		CHECK(last.size() == 1 && last[0].idx == 1);
	}

	const fvc6::DirEntry& e0 = pf.dir[0];
	std::vector<fvc6::Note> part;
	CHECK(!fvc6::decodeFileShardRange(bytes.data() + pf.offsets[0], e0.compressedBytes, e0,
		e0.noteCount, 1, part));
	std::vector<uint8_t> bad = bytes;
	bad[(size_t)pf.offsets[0]] ^= 0x40;
	CHECK(!fvc6::decodeFileShardRange(bad.data() + pf.offsets[0], e0.compressedBytes, e0,
		0, 1, part));

	// Non-dyadic positions (escape or raw fallback) still decode by range.
	std::vector<fvc6::Note> esc;
	for (int i = 0; i < 200; ++i)
		esc.push_back(fvc6::makeNote((double)i * 0.005 + (double)(i % 7) * 1e-12, 0.0,
			(uint32_t)(i % 4), 0, (uint32_t)(i % 2)));
	std::vector<uint8_t> escBytes;
	CHECK(fvc6::encodeFile(esc.data(), esc.size(), escBytes));
	fvc6::ParsedFile epf;
	CHECK(fvc6::parseFile(escBytes.data(), escBytes.size(), epf));
	CHECK(epf.hdr.shardCount == 1);
	const fvc6::DirEntry& ee = epf.dir[0];
	CHECK(ee.noteCount == 200);
	std::vector<fvc6::Note> efull, epart;
	CHECK(fvc6::decodeFileShard(escBytes.data() + epf.offsets[0], ee.compressedBytes, ee, efull));
	CHECK(fvc6::decodeFileShardRange(escBytes.data() + epf.offsets[0], ee.compressedBytes, ee,
		17, 90, epart));
	bool esame = epart.size() == 90;
	for (size_t k = 0; esame && k < epart.size(); ++k)
		esame = fvc6::bitsOf(epart[k].pos) == fvc6::bitsOf(efull[17 + k].pos)
			&& epart[k].idx == efull[17 + k].idx
			&& epart[k].kindLo == efull[17 + k].kindLo;
	CHECK(esame);
}

static void testDurationRle() {
	// Non-dyadic durations in long constant runs force the 0x60 duration
	// PLANE mode, and exact double bits must survive the round trip.
	std::vector<fvc6::Note> notes;
	notes.reserve(400);
	for (int i = 0; i < 400; ++i) {
		const double dur = (i < 200) ? 0.0 : 1.0 / 3.0;
		notes.push_back(fvc6::makeNote((double)i * 0.001, dur, 0, 0, 0));
	}
	std::vector<uint8_t> blob;
	CHECK(fvc6::encodeShard(notes.data(), notes.size(), blob));
	fvc6::ShardHeader h{};
	CHECK(blob.size() > sizeof(h));
	std::memcpy(&h, blob.data(), sizeof(h));
	CHECK((h.constMask & 8u) == 0);
	CHECK((h.flags & fvc6::kFlagShardRaw) == 0);
	CHECK(h.durBytes > 0);
	const size_t metaBytes = 8 + fvc6::constMetaBytes(h.constMask); // base position + constants
	const uint8_t* dur = blob.data() + sizeof(h) + metaBytes + h.posBytes;
	CHECK(dur < blob.data() + blob.size());
	CHECK(dur[0] == 0x60u);
	std::vector<fvc6::Note> out;
	CHECK(fvc6::decodeShard(blob.data(), blob.size(), (uint32_t)notes.size(), out));
	CHECK(sameNotes(notes, out));
}

static void testCompressionBudget() {
	// Normal 4-column charts at several note densities. The 0.075 s case
	// is the 200 BPM 16th-note reference; the others show the overhead
	// trend without making the test depend on one BPM.
	const double steps[] = { 0.125, 0.1, 0.075, 0.05 };
	// Previous FVC6 (2 s adaptive) B/note ceilings: the constant 1-second
	// literal-seek format must not grow files past these numbers.
	const double previousPerNote[] = { 4.57, 4.52, 3.64, 2.69 };
	for (size_t i = 0; i < 4; ++i) {
		const double step = steps[i];
		std::vector<fvc6::Note> notes = makeChart(12000, step, true);
		std::vector<uint8_t> bytes;
		CHECK(fvc6::encodeFile(notes.data(), notes.size(), bytes, 2));
		const double perNote = (double)bytes.size() / (double)notes.size();
		std::printf("step %.3f: %zu notes, %zu bytes, %.2f B/note, %zu shards\n",
			step, notes.size(), bytes.size(), perNote,
			fvc6::planShards(notes.data(), notes.size()).size());
		CHECK(perNote >= 1.0);
		CHECK(perNote <= previousPerNote[i]);
	}
}

static void testCorruption() {
	std::vector<fvc6::Note> notes = makeChart(500, 0.01, true);
	std::vector<uint8_t> bytes;
	CHECK(fvc6::encodeFile(notes.data(), notes.size(), bytes));
	fvc6::ParsedFile pf;
	CHECK(fvc6::parseFile(bytes.data(), bytes.size(), pf));
	CHECK(pf.hdr.shardCount > 0);

	std::vector<uint8_t> bad = bytes;
	bad[0] = 'X';
	fvc6::ParsedFile p2;
	CHECK(!fvc6::parseFile(bad.data(), bad.size(), p2));

	bad = bytes;
	bad[4] = 99; // version
	CHECK(!fvc6::parseFile(bad.data(), bad.size(), p2));

	bad = bytes;
	bad.resize(bytes.size() - 1);
	CHECK(!fvc6::parseFile(bad.data(), bad.size(), p2));

	bad = bytes;
	const size_t off = (size_t)pf.offsets[0] + 1;
	bad[off] ^= 0x40;
	std::vector<fvc6::Note> out;
	CHECK(!fvc6::decodeFileShard(bad.data() + pf.offsets[0],
		pf.dir[0].compressedBytes, pf.dir[0], out));

	bad = bytes;
	bad[(size_t)pf.offsets[0]] = 'X';
	CHECK(!fvc6::decodeFileShard(bad.data() + pf.offsets[0],
		pf.dir[0].compressedBytes, pf.dir[0], out));

	// Flipping a byte deep in the record body must be caught by the
	// per-record CRC (and by the whole-file body hash on parse).
	bad = bytes;
	const size_t bodyByte = (size_t)pf.offsets[0] + pf.dir[0].compressedBytes - 1;
	bad[bodyByte] ^= 0x01;
	CHECK(!fvc6::decodeFileShard(bad.data() + pf.offsets[0],
		pf.dir[0].compressedBytes, pf.dir[0], out));
	fvc6::ParsedFile pbad;
	CHECK(!fvc6::parseFile(bad.data(), bad.size(), pbad));

	// The literal-offset fast path validates record CRC and bucket identity,
	// and the global duration block has its own CRC.
	bad = bytes;
	bad[(size_t)pf.offsets[0] + 2] ^= 0x01; // noteCount/size header byte
	CHECK(!fvc6::decodeFileShardAtTime(bad.data(), bad.size(), 0.0, out));
	bad = bytes;
	const size_t gblock = (size_t)pf.hdr.dataOffset;
	bad[gblock + 5] ^= 0x01; // first global duration bit pattern
	CHECK(!fvc6::parseFile(bad.data(), bad.size(), pbad));
	CHECK(!fvc6::decodeFileShardAtTime(bad.data(), bad.size(), 0.0, out));
}

static void testEmpty() {
	std::vector<uint8_t> bytes;
	CHECK(fvc6::encodeFile(nullptr, 0, bytes));
	fvc6::ParsedFile pf;
	CHECK(fvc6::parseFile(bytes.data(), bytes.size(), pf));
	CHECK(pf.hdr.shardCount == 0 && pf.hdr.noteCount == 0);
	std::vector<fvc6::Note> out;
	CHECK(fvc6::decodeFile(bytes.data(), bytes.size(), out));
	CHECK(out.empty());
}

static void testStore() {
	std::vector<fvc6::Note> notes = makeChart(2000, 0.02, true);
	const std::string path = "fvc6_store_test.fvc";
	std::remove(path.c_str());
	fvc6::Store store;
	CHECK(store.createFromSorted(notes.data(), notes.size(), path));
	CHECK(store.length() == (int64_t)notes.size());
	CHECK(store.shardCount() > 0);
	fvc6::Note n;
	CHECK(store.getNote(123, n));
	CHECK(fvc6::bitsOf(n.pos) == fvc6::bitsOf(notes[123].pos));
	CHECK(store.lowerBoundPos(notes[500].pos) == 500);
	CHECK(store.upperBoundPos(notes[500].pos) == 501);
	fvc6::Note head;
	CHECK(store.readRun(0, head) >= 1);
	CHECK(store.addNote(fvc6::makeNote(0.005, 0.0, 1, 0, 1)) == 1);
	CHECK(store.removeNote(1));
	CHECK(store.saveAs(path));
	fvc6::Store loaded;
	CHECK(loaded.load(path));
	CHECK(loaded.length() == (int64_t)notes.size());
	CHECK(loaded.getNote(1999, n));
	CHECK(fvc6::bitsOf(n.pos) == fvc6::bitsOf(notes[1999].pos));
	std::remove(path.c_str());
}

int main() {
	testRoundTrip();
	testConstantShards();
	testSoaPlanes();
	testSeekTables();
	testDurationRle();
	testCompressionBudget();
	testCorruption();
	testEmpty();
	testStore();
	if (gFailures) {
		std::printf("%d/%d checks failed\n", gFailures, gChecks);
		return 1;
	}
	std::printf("all %d checks passed\n", gChecks);
	return 0;
}
