// FVC6 codec tests: SOA planes, adaptive 1/16..2 s shards, seek tables,
// single-level shard compression, exact round-trip, corruption rejection,
// Store API.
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

static void testAdaptiveShards() {
	// Sparse: one note per second -> the longest 2 s shard.
	{
		std::vector<fvc6::Note> notes = makeChart(40, 1.0, false);
		std::vector<uint8_t> bytes;
		CHECK(fvc6::encodeFile(notes.data(), notes.size(), bytes));
		fvc6::ParsedFile pf;
		CHECK(fvc6::parseFile(bytes.data(), bytes.size(), pf));
		CHECK(pf.hdr.shardCount > 0);
		for (uint32_t i = 0; i < pf.hdr.shardCount; ++i) {
			CHECK(pf.dir[i].shardUnits == fvc6::kShardUnitsMax);
			CHECK(fvc6::shardSecondsOf(pf.dir[i]) >= 0.0625);
			CHECK(fvc6::shardSecondsOf(pf.dir[i]) <= 2.0);
		}
	}
	// Dense: 25k notes/s -> shorter than the 2 s maximum, never below 1/16 s.
	{
		std::vector<fvc6::Note> notes = makeChart(25000, 0.00004, false);
		std::vector<uint8_t> bytes;
		CHECK(fvc6::encodeFile(notes.data(), notes.size(), bytes, 2));
		fvc6::ParsedFile pf;
		CHECK(fvc6::parseFile(bytes.data(), bytes.size(), pf));
		CHECK(pf.hdr.shardCount > 0);
		bool sawShort = false;
		for (uint32_t i = 0; i < pf.hdr.shardCount; ++i) {
			CHECK(pf.dir[i].shardUnits >= fvc6::kShardUnitsMin);
			CHECK(pf.dir[i].shardUnits <= fvc6::kShardUnitsMax);
			if (pf.dir[i].shardUnits < fvc6::kShardUnitsMax) sawShort = true;
			std::vector<fvc6::Note> one;
			CHECK(fvc6::decodeFileShard(bytes.data() + pf.offsets[i],
				pf.dir[i].compressedBytes, pf.dir[i], one));
			CHECK(!one.empty());
			CHECK(fvc6::bitsOf(one.front().pos) == pf.dir[i].firstPosBits);
			CHECK(one.back().pos - one.front().pos <= fvc6::shardSecondsOf(pf.dir[i]) + 1e-12);
		}
		CHECK(sawShort);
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
	const size_t payload = mpf.dir[0].compressedBytes;
	CHECK(mh.seekBytes > 0);
	CHECK((size_t)mh.seekBytes + mh.posBytes + mh.durBytes + mh.idxBytes + mh.laneBytes
		+ mh.typeBytes == payload);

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
	CHECK(ch.seekBytes == mh.seekBytes);
}

static void testSeekTables() {
	std::vector<fvc6::Note> notes = makeChart(5000, 0.005, true);
	std::vector<uint8_t> bytes;
	CHECK(fvc6::encodeFile(notes.data(), notes.size(), bytes, 2));
	fvc6::ParsedFile pf;
	CHECK(fvc6::parseFile(bytes.data(), bytes.size(), pf));
	CHECK(pf.hdr.ver == fvc6::kFileVersion);
	CHECK(pf.hdr.shardCount > 0);
	CHECK(!pf.seekShards.empty());
	for (size_t i = 0; i < pf.seekShards.size(); ++i) {
		CHECK(pf.seekShards[i] < pf.hdr.shardCount);
		if (i) CHECK(pf.seekShards[i] >= pf.seekShards[i - 1]);
	}
	const double probes[] = { -0.5, 0.0, 0.5, 1.0, 1.999, 2.0, 7.25, 12.5, 24.99, 100.0 };
	for (double p : probes) {
		uint32_t expect = 0;
		for (uint32_t i = 0; i < pf.hdr.shardCount; ++i)
			if (fvc6::doubleOf(pf.dir[i].firstPosBits) <= p) expect = i;
		CHECK(pf.shardForPosition(p) == expect);
	}

	bool sawSeek = false;
	size_t rangeChecks = 0;
	for (uint32_t s = 0; s < pf.hdr.shardCount; ++s) {
		const fvc6::DirEntry& e = pf.dir[s];
		const uint8_t* payload = bytes.data() + pf.offsets[s];
		std::vector<fvc6::Note> full;
		CHECK(fvc6::decodeFileShard(payload, e.compressedBytes, e, full));
		CHECK(full.size() == e.noteCount);
		if (e.noteCount > fvc6::kSeekStride) {
			CHECK(e.seekBytes > 0);
			sawSeek = true;
		}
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
		if (n > fvc6::kSeekStride) {
			checkRange(fvc6::kSeekStride - 1, 3);
			checkRange(fvc6::kSeekStride, 1);
			if (n > 2 * fvc6::kSeekStride)
				checkRange(2 * fvc6::kSeekStride, 4);
		}
		checkRange(n / 3, n - n / 3);
		for (uint32_t q = 1; q <= 4; ++q) {
			const uint32_t first = (uint32_t)((uint64_t)n * q / 5u);
			const uint32_t count = std::min<uint32_t>(n - first, q * 7u + 1u);
			if (count) checkRange(first, count);
		}
	}
	CHECK(sawSeek);
	CHECK(rangeChecks > 20);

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

static void testCompressionBudget() {
	// Normal 4-column charts at several note densities. The 0.075 s case
	// is the 200 BPM 16th-note reference; the others show the overhead
	// trend without making the test depend on one BPM.
	const double steps[] = { 0.125, 0.1, 0.075, 0.05 };
	for (double step : steps) {
		std::vector<fvc6::Note> notes = makeChart(12000, step, true);
		std::vector<uint8_t> bytes;
		CHECK(fvc6::encodeFile(notes.data(), notes.size(), bytes, 2));
		const double perNote = (double)bytes.size() / (double)notes.size();
		std::printf("step %.3f: %zu notes, %zu bytes, %.2f B/note, %zu shards\n",
			step, notes.size(), bytes.size(), perNote,
			fvc6::planShards(notes.data(), notes.size()).size());
		CHECK(perNote >= 1.0);
		CHECK(perNote <= 16.0);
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
	testAdaptiveShards();
	testSoaPlanes();
	testSeekTables();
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
