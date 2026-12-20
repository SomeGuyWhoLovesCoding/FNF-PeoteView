// FVC6 codec tests: SOA planes, constant 1-second shards, literal file
// position seek tables, direct-from-offset reads, exact round-trip,
// corruption rejection, Store API.
#define CHART_FILE_TEST
#define CHART_FILE_NO_TRANSPILER
#include "../src/underlying/data/chart/chart_file_core.cpp"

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
		std::vector<fvc6::Note> trusted;
		CHECK(fvc6::decodeFileShardTrusted(pf, bytes.data(), bytes.size(), i, trusted));
		CHECK(sameNotes(one, trusted));
		total += one.size();
	}
	CHECK(total == notes.size());
}

static void testConstantShards() {
	// Sparse notes with 1 s gaps: v11 hybrid keeps one 0.5 s cell per shard
	// and sends every note to part 1 because the gaps exceed 32 ms.
	{
		std::vector<fvc6::Note> notes = makeChart(40, 1.0, false);
		std::vector<uint8_t> bytes;
		CHECK(fvc6::encodeFile(notes.data(), notes.size(), bytes));
		fvc6::ParsedFile pf;
		CHECK(fvc6::parseFile(bytes.data(), bytes.size(), pf));
		CHECK(pf.hdr.shardCount == 40);
		uint64_t total = 0;
		for (uint32_t i = 0; i < pf.hdr.shardCount; ++i) {
			const fvc6::DirEntry& e = pf.dir[i];
			CHECK(e.spanUnits == fvc6::kHybridShardUnits);
			CHECK(e.normalCount == e.noteCount && e.denseCount == 0);
			const double grid = e.basePos() * 8.0;
			CHECK(grid == std::floor(grid));
			CHECK(e.noteCount > 0);
			total += e.noteCount;
		}
		CHECK(total == notes.size());
		std::vector<fvc6::Note> decoded;
		CHECK(fvc6::decodeFile(bytes.data(), bytes.size(), decoded));
		CHECK(sameNotes(notes, decoded));
	}
	// Dense: 25k notes at 40 us over 1 s fill two 0.5 s hybrid shards.
	{
		std::vector<fvc6::Note> notes = makeChart(25000, 0.00004, false);
		std::vector<uint8_t> bytes;
		CHECK(fvc6::encodeFile(notes.data(), notes.size(), bytes, 2));
		fvc6::ParsedFile pf;
		CHECK(fvc6::parseFile(bytes.data(), bytes.size(), pf));
		CHECK(pf.hdr.shardCount == 2);
		CHECK(pf.hdr.shardCount == fvc6::planShards(notes.data(), notes.size()).size());
		CHECK(fvc6::doubleOf(pf.dir[0].firstPosBits) == 0.0);
		for (uint32_t i = 0; i < pf.hdr.shardCount; ++i) {
			CHECK(pf.dir[i].spanUnits == fvc6::kHybridShardUnits);
			CHECK(pf.dir[i].normalCount == 0 && pf.dir[i].denseCount == pf.dir[i].noteCount);
			std::vector<fvc6::Note> one;
			CHECK(fvc6::decodeFileShard(bytes.data() + pf.offsets[i],
				pf.dir[i].compressedBytes, pf.dir[i], one));
			CHECK(one.size() == pf.dir[i].noteCount);
		}
		std::vector<fvc6::Note> all;
		CHECK(fvc6::decodeFile(bytes.data(), bytes.size(), all));
		CHECK(sameNotes(notes, all));
	}
	// Shard starts are aligned to the 0.5 s grid, including negatives.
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
		CHECK(pf.hdr.shardCount == 5);
		CHECK(pf.seekBaseSecond == -2);
		CHECK(pf.seekOffsets.size() == 4);
		for (uint32_t i = 0; i < pf.hdr.shardCount; ++i) {
			const fvc6::DirEntry& e = pf.dir[i];
			CHECK(e.spanUnits == fvc6::kHybridShardUnits);
			const double grid = e.basePos() * 2.0;
			CHECK(grid == std::floor(grid));
			if (i) CHECK(pf.dir[i - 1].endPos() <= e.basePos());
		}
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
	// Dense part stores taps only: duration is constant zero, other planes vary.
	CHECK(mh.constMask == 0x08);
	CHECK(mh.posBytes > 0 && mh.durBytes == 0);
	CHECK(mh.idxBytes > 0 && mh.laneBytes > 0 && mh.typeBytes > 0);
	CHECK(mh.normalCount > 0 && mh.denseCount > 0);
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
	CHECK(pf.hdr.shardCount > 0 && pf.hdr.shardCount <= 25 * 8);
	CHECK(pf.hdr.shardCount == fvc6::planShards(notes.data(), notes.size()).size());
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
		CHECK(e.spanUnits == fvc6::kHybridShardUnits);
		// Hybrid record header: magic 'H', version 2, 0.5 s span, basePos bits.
		const uint8_t* rec = bytes.data() + (size_t)pf.offsets[i];
		CHECK(rec[0] == fvc6::kHybridRecordMagic);
		CHECK(rec[1] == fvc6::kHybridRecordVersion);
		CHECK(rec[2] == fvc6::kHybridShardUnits);
		CHECK(fvc6::readLE64(rec + 4) == fvc6::bitsOf(e.basePos()));
		CHECK(e.normalCount + e.denseCount == e.noteCount);
		CHECK(e.normalCount == 0 || e.normalSlots > 0);
		CHECK(e.denseCount == 0 || e.denseBytes > 0);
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
		CHECK(fvc6::decodeFileShardAt(bytes.data(), bytes.size(), pf.offsets[si],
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
		// Two 0.5 s hybrid shards; seconds 1 and 2 have no shard (seek 0).
		CHECK(gpf.hdr.shardCount == 2);
		CHECK(gpf.seekBaseSecond == 0);
		CHECK(gpf.seekOffsets.size() == 4);
		CHECK(gpf.seekOffsets[0] == gpf.offsets[0]);
		CHECK(gpf.seekOffsets[1] == 0);
		CHECK(gpf.seekOffsets[2] == 0);
		CHECK(gpf.seekOffsets[3] == gpf.offsets[1]);
		std::vector<fvc6::Note> empty;
		CHECK(fvc6::decodeFileShardAtTime(gapBytes.data(), gapBytes.size(), 1.2, empty));
		CHECK(empty.empty());
		std::vector<fvc6::Note> last;
		CHECK(fvc6::decodeFileShardAtTime(gapBytes.data(), gapBytes.size(), 3.9, last));
		CHECK(last.size() == 1 && last[0].idx == 1);
	}
}

static bool decodeIndexPlane(const std::vector<uint8_t>& plane, size_t n,
		std::vector<uint32_t>& out) {
	std::vector<fvc6::Note> notes(n);
	std::memset(notes.data(), 0, n * sizeof(fvc6::Note));
	if (!fvc6::decodePlaneInto(plane.data(), plane.size(), n,
			(char*)notes.data(), offsetof(fvc6::Note, idx), sizeof(fvc6::Note),
			0, 0xFFFFFFFFu, 4)) return false;
	out.resize(n);
	for (size_t i = 0; i < n; ++i) out[i] = notes[i].idx;
	return true;
}

static void testIndexPlaneLzp() {
	// Implicit 0..3 palette, repeated cycle with mismatches (including a
	// trailing mismatch and consecutive mismatches).
	{
		std::vector<uint32_t> vals(128);
		for (size_t i = 0; i < vals.size(); ++i) vals[i] = (uint32_t)(i % 4);
		vals[17] = 2;
		vals[50] = 1;
		vals[51] = 0;
		vals[127] = 1;
		std::vector<uint8_t> plane;
		fvc6::encodePlane(vals.data(), vals.size(), 0, plane);
		CHECK(plane.size() > 2);
		CHECK(plane[0] == fvc6::kPlaneLzpMode);
		CHECK((plane[1] >> 6) == 0);
		CHECK((plane[1] & 0x3Fu) + 1u == 4u);
		CHECK(plane[2] == 4); // lag
		std::vector<uint32_t> out;
		CHECK(decodeIndexPlane(plane, vals.size(), out));
		CHECK(out == vals);

		// Truncated/extra payload bytes, bad meta, lag and mismatch count.
		std::vector<uint8_t> bad = plane;
		bad.push_back(0);
		CHECK(!decodeIndexPlane(bad, vals.size(), out));
		bad = plane;
		bad.pop_back();
		CHECK(!decodeIndexPlane(bad, vals.size(), out));
		bad = plane;
		bad[1] = (uint8_t)((2u << 6) | (plane[1] & 0x3Fu));
		CHECK(!decodeIndexPlane(bad, vals.size(), out));
		bad = plane;
		bad[1] = 0; // count = 1
		CHECK(!decodeIndexPlane(bad, vals.size(), out));
		bad = plane;
		bad[2] = 0; // lag = 0
		CHECK(!decodeIndexPlane(bad, vals.size(), out));
		bad = plane;
		bad[2] = 65; // lag > 64
		CHECK(!decodeIndexPlane(bad, vals.size(), out));
		bad = plane;
		bad[3] = 127; // mismatchCount > n - lag
		CHECK(!decodeIndexPlane(bad, vals.size(), out));

		// Out-of-range palette id and an overlong match run.
		{
			std::vector<uint8_t> craft = { 0x10u, 0x02u }; // K = 3 implicit
			fvc6::putVar(craft, 1);
			fvc6::putVar(craft, 0);
			fvc6::BitWriter w;
			w.put(3, 2); // id 3 >= K
			w.flush();
			craft.insert(craft.end(), w.out.begin(), w.out.end());
			CHECK(!decodeIndexPlane(craft, 3, out));
		}
		{
			std::vector<uint8_t> craft = { 0x10u, 0x03u }; // K = 4 implicit
			fvc6::putVar(craft, 1);
			fvc6::putVar(craft, 1);
			fvc6::BitWriter w;
			w.put(0, 2); // prefix id 0
			w.putU(10); // run longer than the notes that remain
			w.put(1, 2);
			w.flush();
			craft.insert(craft.end(), w.out.begin(), w.out.end());
			CHECK(!decodeIndexPlane(craft, 4, out));
		}
		// Bad non-implicit palette headers: zero delta and uint32 overflow.
		{
			std::vector<uint8_t> craft = { 0x10u, (uint8_t)((1u << 6) | 1u) };
			fvc6::putVar(craft, 5);
			fvc6::putVar(craft, 0);
			fvc6::putVar(craft, 1);
			fvc6::putVar(craft, 0);
			craft.push_back(0);
			CHECK(!decodeIndexPlane(craft, 1, out));
			craft = { 0x10u, (uint8_t)((1u << 6) | 1u) };
			fvc6::putVar(craft, 0xFFFFFFFFull);
			fvc6::putVar(craft, 1);
			fvc6::putVar(craft, 1);
			fvc6::putVar(craft, 0);
			craft.push_back(0);
			CHECK(!decodeIndexPlane(craft, 1, out));
		}
		{
			std::vector<uint8_t> craft = { 0x10u, 0x03u };
			CHECK(!decodeIndexPlane(craft, 4, out));
		}
	}
	// Full-width non-implicit palette, checked against the lane field mask.
	{
		const uint32_t pat[4] = { 0x7FFFFFFFu, 5u, 0xFFFFFFFFu, 0x80000000u };
		std::vector<uint32_t> vals(64);
		for (size_t i = 0; i < vals.size(); ++i) vals[i] = pat[i % 4];
		vals[33] = 0x12345678u;
		std::vector<uint8_t> plane;
		fvc6::encodePlane(vals.data(), vals.size(), 0, plane);
		CHECK(plane.size() > 2 && plane[0] == fvc6::kPlaneLzpMode);
		CHECK((plane[1] >> 6) == 1);
		CHECK((plane[1] & 0x3Fu) + 1u == 5u);
		std::vector<uint32_t> out;
		CHECK(decodeIndexPlane(plane, vals.size(), out));
		CHECK(out == vals);
		std::vector<fvc6::Note> laneOut(vals.size());
		std::memset(laneOut.data(), 0, laneOut.size() * sizeof(fvc6::Note));
		CHECK(!fvc6::decodePlaneInto(plane.data(), plane.size(), vals.size(),
			(char*)laneOut.data(), offsetof(fvc6::Note, kindLo), sizeof(fvc6::Note),
			0, 0xFFu, 1));
	}
	// Full 64-entry implicit palette (6-bit ids, lag 64 window wrap).
	{
		std::vector<uint32_t> vals(256);
		for (size_t i = 0; i < vals.size(); ++i) vals[i] = (uint32_t)(i % 64);
		vals[130] = 0;
		std::vector<uint8_t> plane;
		fvc6::encodePlane(vals.data(), vals.size(), 0, plane);
		CHECK(plane.size() > 2 && plane[0] == fvc6::kPlaneLzpMode);
		CHECK((plane[1] >> 6) == 0);
		CHECK((plane[1] & 0x3Fu) + 1u == 64u);
		std::vector<uint32_t> out;
		CHECK(decodeIndexPlane(plane, vals.size(), out));
		CHECK(out == vals);
	}
	// More than 64 distinct values uses the existing fixed/raw fallback.
	{
		std::vector<uint32_t> vals(200);
		for (size_t i = 0; i < vals.size(); ++i) vals[i] = (uint32_t)(i * 700001u);
		std::vector<uint8_t> plane;
		fvc6::encodePlane(vals.data(), vals.size(), 0, plane);
		CHECK(!plane.empty() && plane[0] != fvc6::kPlaneLzpMode);
		std::vector<uint32_t> out;
		CHECK(decodeIndexPlane(plane, vals.size(), out));
		CHECK(out == vals);
	}
}

static void testPlaneMatchesAndLagSearch() {
	// Match mode: copies of earlier chunks at different offsets. One fixed lag
	// cannot follow this, so the hash-based match coder must win.
	std::vector<uint32_t> vals;
	uint32_t seed = 12345u;
	auto rnd = [&]() {
		seed = seed * 1103515245u + 12345u;
		return (seed >> 16) & 7u;
	};
	for (int i = 0; i < 300; ++i) vals.push_back(rnd());
	const int copies[5][2] = { { 0, 120 }, { 40, 80 }, { 10, 140 }, { 100, 90 }, { 20, 100 } };
	for (const auto& c : copies)
		for (int k = 0; k < c[1]; ++k) {
			const uint32_t v = vals[(size_t)c[0] + (size_t)k];
			vals.push_back(v);
		}
	std::vector<uint8_t> plane;
	fvc6::encodePlane(vals.data(), vals.size(), 0, plane);
	CHECK(plane.size() > 2);
	CHECK(plane[0] == fvc6::kPlaneMatchMode);
	CHECK((plane[1] >> 6) == 0);
	std::vector<uint32_t> out;
	CHECK(decodeIndexPlane(plane, vals.size(), out));
	CHECK(out == vals);
	// Truncated or extra payload bytes, bad meta, and bad token count.
	{
		std::vector<uint8_t> bad = plane;
		bad.push_back(0);
		CHECK(!decodeIndexPlane(bad, vals.size(), out));
		bad = plane;
		bad.pop_back();
		CHECK(!decodeIndexPlane(bad, vals.size(), out));
		bad = plane;
		bad[1] = (uint8_t)((2u << 6) | (bad[1] & 0x3Fu));
		CHECK(!decodeIndexPlane(bad, vals.size(), out));
		bad = plane;
		bad[1] = 0; // count = 1
		CHECK(!decodeIndexPlane(bad, vals.size(), out));
	}
	// Non-implicit palette through encodePlaneMatches directly.
	{
		const uint32_t palVals[4] = { 5u, 100u, 0x80000000u, 0xFFFFFFFFu };
		std::vector<uint8_t> ids;
		std::vector<uint32_t> distinct(palVals, palVals + 4);
		for (int i = 0; i < 600; ++i) ids.push_back((uint8_t)((i * 7 + (i >> 3)) % 4));
		std::vector<uint8_t> mp;
		CHECK(fvc6::encodePlaneMatches(ids, distinct, mp));
		CHECK(mp.size() > 2 && mp[0] == fvc6::kPlaneMatchMode);
		CHECK((mp[1] >> 6) == 1 && (mp[1] & 0x3Fu) + 1u == 4u);
		std::vector<uint32_t> expect, got;
		for (uint8_t id : ids) expect.push_back(palVals[id]);
		CHECK(decodeIndexPlane(mp, ids.size(), got));
		CHECK(got == expect);
	}
	// K = 64 boundary works; K = 65 is rejected by the match encoder.
	{
		std::vector<uint8_t> ids;
		uint32_t s = 777u;
		for (int i = 0; i < 200; ++i) {
			s = s * 1103515245u + 12345u;
			ids.push_back((uint8_t)((s >> 16) % 64u));
		}
		for (int k = 0; k < 200; ++k) ids.push_back(ids[(size_t)k]);
		std::vector<uint32_t> distinct64(64), distinct65(65);
		for (uint32_t i = 0; i < 64; ++i) distinct64[i] = i;
		for (uint32_t i = 0; i < 65; ++i) distinct65[i] = i;
		std::vector<uint8_t> mp;
		CHECK(fvc6::encodePlaneMatches(ids, distinct64, mp));
		CHECK(mp.size() > 2 && mp[0] == fvc6::kPlaneMatchMode && mp[1] == 63u);
		const std::vector<uint32_t> expect(ids.begin(), ids.end());
		std::vector<uint32_t> got;
		CHECK(decodeIndexPlane(mp, ids.size(), got));
		CHECK(got == expect);
		std::vector<uint8_t> bad65;
		CHECK(!fvc6::encodePlaneMatches(ids, distinct65, bad65));
	}
	// Malformed match palette headers: zero delta and uint32 overflow.
	{
		std::vector<uint8_t> bad = { fvc6::kPlaneMatchMode, (uint8_t)((1u << 6) | 1u) };
		fvc6::putVar(bad, 5u);
		fvc6::putVar(bad, 0u);
		fvc6::putVar(bad, 1u);
		CHECK(!decodeIndexPlane(bad, 4, out));
		bad = { fvc6::kPlaneMatchMode, (uint8_t)((1u << 6) | 1u) };
		fvc6::putVar(bad, 0xFFFFFFFFu);
		fvc6::putVar(bad, 1u);
		fvc6::putVar(bad, 1u);
		CHECK(!decodeIndexPlane(bad, 4, out));
	}
	auto makeMatch = [](uint32_t meta, uint64_t tokens, const std::vector<uint8_t>& payload) {
		std::vector<uint8_t> v;
		v.push_back(fvc6::kPlaneMatchMode);
		v.push_back((uint8_t)meta);
		fvc6::putVar(v, tokens);
		v.insert(v.end(), payload.begin(), payload.end());
		return v;
	};
	// Offset 0.
	{
		fvc6::BitWriter w;
		w.put(1u, 1); w.put(0u, 12); w.put(0u, 8); w.flush();
		CHECK(!decodeIndexPlane(makeMatch(3u, 1, w.out), 4, out));
	}
	// Offset past the decoded output.
	{
		fvc6::BitWriter w;
		w.put(1u, 1); w.put(1u, 12); w.put(0u, 8); w.flush();
		CHECK(!decodeIndexPlane(makeMatch(3u, 1, w.out), 4, out));
	}
	// Match length overruns the note count.
	{
		fvc6::BitWriter w;
		w.put(0u, 1); w.put(1u, 2);
		w.put(1u, 1); w.put(1u, 12); w.put(0u, 8);
		w.flush();
		CHECK(!decodeIndexPlane(makeMatch(3u, 2, w.out), 3, out));
	}
	// Literal id out of range (K = 3).
	{
		fvc6::BitWriter w;
		w.put(0u, 1); w.put(3u, 2); w.flush();
		CHECK(!decodeIndexPlane(makeMatch(2u, 1, w.out), 1, out));
	}
	// Token count over n, zero token count.
	{
		fvc6::BitWriter w;
		w.put(0u, 1); w.put(0u, 2); w.flush();
		CHECK(!decodeIndexPlane(makeMatch(3u, 5, w.out), 2, out));
		CHECK(!decodeIndexPlane(makeMatch(3u, 0, std::vector<uint8_t>()), 2, out));
	}
	// Overlapping copy: 0, 1, then a length-4 match at offset 2.
	{
		fvc6::BitWriter w;
		w.put(0u, 1); w.put(0u, 2);
		w.put(0u, 1); w.put(1u, 2);
		w.put(1u, 1); w.put(2u, 12); w.put(1u, 8);
		w.flush();
		std::vector<uint32_t> ov;
		CHECK(decodeIndexPlane(makeMatch(3u, 3, w.out), 6, ov));
		const std::vector<uint32_t> expect = { 0, 1, 0, 1, 0, 1 };
		CHECK(ov == expect);
	}

	auto bruteLag = [](const std::vector<uint8_t>& s, uint32_t K, size_t maxLag, size_t minLen,
			size_t* outMis) -> size_t {
		const size_t len = s.size();
		if (outMis) *outMis = 0;
		if (len < minLen || K < 2) return 0;
		const size_t lim = std::min(maxLag, len / 2);
		if (lim == 0) return 0;
		const double logK = std::log2((double)K);
		double bestEst = 1e300;
		size_t bestLag = 0, bestMis = 0;
		for (size_t lag = 1; lag <= lim; ++lag) {
			const size_t tot = len - lag;
			size_t same = 0;
			for (size_t i = 0; i < tot; ++i) same += (s[i] == s[i + lag]) ? 1u : 0u;
			const size_t mis = tot - same;
			const double est = fvc6::lagEstimate(mis, tot, (double)lag * logK * 0.4);
			if (est < bestEst) { bestEst = est; bestLag = lag; bestMis = mis; }
		}
		if (outMis) *outMis = bestMis;
		return bestLag;
	};
	// Small input keeps exact scanning.
	{
		std::vector<uint8_t> s(200);
		for (size_t i = 0; i < s.size(); ++i) s[i] = (uint8_t)(i % 5);
		size_t mis = 7;
		CHECK(fvc6::findBestLag(s, 5, 64, 2, &mis) == 5);
		CHECK(mis == 0);
	}
	// Large periodic input uses the sampled prefilter and still finds the
	// exact best lag (multiples of 37 pay more lag cost).
	{
		std::vector<uint8_t> s(70000);
		for (size_t i = 0; i < s.size(); ++i) s[i] = (uint8_t)(i % 37);
		for (size_t i = 1234; i < s.size(); i += 9973) s[i] = (uint8_t)((s[i] + 1) % 37);
		size_t mis = 0, bMis = 0;
		const size_t lag = fvc6::findBestLag(s, 37, 256, 8, &mis);
		const size_t bLag = bruteLag(s, 37, 256, 8, &bMis);
		CHECK(lag == bLag);
		CHECK(mis == bMis);
		CHECK(lag == 37);
	}
	// Large random input: the returned lag is in range, its mismatch count
	// matches a full scan, and its exact score stays near the brute-force best.
	{
		std::vector<uint8_t> s(50000);
		uint32_t x = 0xC0FFEEu;
		for (size_t i = 0; i < s.size(); ++i) {
			x = x * 1664525u + 1013904223u;
			s[i] = (uint8_t)((x >> 24) % 16);
		}
		size_t mis = 0, bMis = 0;
		const size_t bLag = bruteLag(s, 16, 512, 8, &bMis);
		const size_t lag = fvc6::findBestLag(s, 16, 512, 8, &mis);
		CHECK(lag >= 1 && lag <= 512);
		size_t fullSame = 0;
		for (size_t i = 0; i + lag < s.size(); ++i) fullSame += (s[i] == s[i + lag]) ? 1u : 0u;
		CHECK(mis == (s.size() - lag) - fullSame);
		const double bestEst = fvc6::lagEstimate(bMis, s.size() - bLag, (double)bLag * 4.0 * 0.4);
		const double gotEst = fvc6::lagEstimate(mis, s.size() - lag, (double)lag * 4.0 * 0.4);
		CHECK(gotEst <= bestEst * 1.05 + 1.0);
	}
	// Legacy v11 record (version 1, 0.125 s span) still decodes; the encoder
	// writes only version 2. A version 1 record with span 4 is rejected.
	{
		const fvc6::Note ns[3] = {
			fvc6::makeNote(0.0, 0.0, 0, 0, 0),
			fvc6::makeNote(0.05, 0.0, 1, 0, 1),
			fvc6::makeNote(0.1, 0.0, 2, 0, 2),
		};
		std::vector<uint8_t> rec;
		fvc6::FileShardMeta meta;
		CHECK(fvc6::encodeHybridShard(ns, 3, nullptr, 0, 0.0, nullptr, 0, rec, meta));
		CHECK(rec.size() > 15 && rec[0] == fvc6::kHybridRecordMagic);
		CHECK(rec[1] == fvc6::kHybridRecordVersion && rec[2] == fvc6::kHybridShardUnits);
		fvc6::ParsedFileShardRecord parsed;
		CHECK(fvc6::parseHybridShardRecord(rec.data(), rec.size(), parsed));
		const size_t prefixLen = (size_t)(parsed.normalBody - rec.data()) - 2u;
		const size_t bodyLen = (size_t)parsed.bodyBytes;
		std::vector<uint8_t> legacy = rec;
		legacy[1] = fvc6::kHybridRecordVersionLegacy;
		legacy[2] = 1;
		uint16_t crc = fvc6::crc16Update(0xFFFFu, legacy.data(), prefixLen);
		crc = fvc6::crc16Update(crc, parsed.body, bodyLen);
		legacy[prefixLen] = (uint8_t)(crc & 0xFFu);
		legacy[prefixLen + 1] = (uint8_t)(crc >> 8);
		fvc6::ParsedFileShardRecord lrec;
		CHECK(fvc6::parseHybridShardRecord(legacy.data(), legacy.size(), lrec));
		CHECK(lrec.hybrid && lrec.meta.spanUnits == 1);
		CHECK(lrec.meta.basePos == 0.0 && lrec.meta.endPos == 0.125);
		std::vector<fvc6::Note> back;
		CHECK(fvc6::decodeHybridShardNotes(lrec, nullptr, 0, back));
		CHECK(back.size() == 3 && back[1].pos == 0.05 && back[2].pos == 0.1);
		std::vector<uint8_t> bad = legacy;
		bad[2] = fvc6::kHybridShardUnits;
		fvc6::ParsedFileShardRecord brec;
		CHECK(!fvc6::parseHybridShardRecord(bad.data(), bad.size(), brec));
		bad = legacy;
		bad[1] = 3;
		CHECK(!fvc6::parseHybridShardRecord(bad.data(), bad.size(), brec));
		// Legacy version 1 with a dense part: the inner plane record must also
		// use the 0.125 s span.
		const fvc6::Note ds[2] = {
			fvc6::makeNote(0.0, 0.0, 0u, 1u, 2u),
			fvc6::makeNote(0.05, 0.0, 3u, 1u, 0u),
		};
		std::vector<uint8_t> denseBlob;
		fvc6::FileShardMeta denseMeta;
		CHECK(fvc6::encodeFileShard(ds, 2, 0.0, nullptr, 0, denseBlob, denseMeta,
			0.125, 1, 1));
		CHECK(denseMeta.spanUnits == 1);
		std::vector<uint8_t> legacyDense;
		legacyDense.push_back(fvc6::kHybridRecordMagic);
		legacyDense.push_back(fvc6::kHybridRecordVersionLegacy);
		legacyDense.push_back(1);
		legacyDense.push_back(0);
		fvc6::appendLE64(legacyDense, fvc6::bitsOf(0.0));
		fvc6::putVar(legacyDense, 0u);
		fvc6::putVar(legacyDense, 2u);
		fvc6::putVar(legacyDense, 0u);
		fvc6::putVar(legacyDense, (uint64_t)denseBlob.size());
		uint16_t dcrc = fvc6::crc16Update(0xFFFFu, legacyDense.data(), legacyDense.size());
		dcrc = fvc6::crc16Update(dcrc, denseBlob.data(), denseBlob.size());
		fvc6::appendLE16(legacyDense, dcrc);
		legacyDense.insert(legacyDense.end(), denseBlob.begin(), denseBlob.end());
		fvc6::ParsedFileShardRecord ldrec;
		CHECK(fvc6::parseHybridShardRecord(legacyDense.data(), legacyDense.size(), ldrec));
		CHECK(ldrec.hybrid && ldrec.meta.spanUnits == 1 && ldrec.denseCount == 2);
		CHECK(ldrec.meta.endPos == 0.125);
		std::vector<fvc6::Note> dback;
		CHECK(fvc6::decodeHybridShardNotes(ldrec, nullptr, 0, dback));
		CHECK(dback.size() == 2);
		CHECK(fvc6::bitsOf(dback[0].pos) == fvc6::bitsOf(ds[0].pos)
			&& fvc6::bitsOf(dback[1].pos) == fvc6::bitsOf(ds[1].pos));
	}
}

static void testMatchModeFileRoundTrip() {
	// Chunk-copied idx/lane streams at different offsets: the match coder must
	// beat LZP and the file/profile decoders must reproduce every note.
	auto appendCopies = [](std::vector<uint8_t>& seq, uint32_t seed) {
		// All 64 ids appear, so the match palette stays implicit.
		for (int i = 0; i < 64; ++i) seq.push_back((uint8_t)i);
		for (int i = 64; i < 300; ++i) {
			seed = seed * 1103515245u + 12345u;
			seq.push_back((uint8_t)((seed >> 16) & 63u));
		}
		const int copies[10][2] = { { 0, 120 }, { 40, 80 }, { 10, 140 }, { 100, 90 },
			{ 20, 100 }, { 0, 120 }, { 40, 80 }, { 10, 140 }, { 100, 90 }, { 20, 100 } };
		for (const auto& c : copies)
			for (int k = 0; k < c[1]; ++k) {
				const uint8_t v = seq[(size_t)c[0] + (size_t)k];
				seq.push_back(v);
			}
	};
	std::vector<uint8_t> idxs, lanes;
	appendCopies(idxs, 0x1234u);
	appendCopies(lanes, 0x9876u);
	const size_t n = idxs.size();
	CHECK(n == 1360 && lanes.size() == n);
	// Standalone tick-form shard with constant type and varying duration:
	// exercises the fused profile decoder with match-mode idx/lane planes.
	{
		std::vector<fvc6::Note> notes;
		notes.reserve(n);
		for (size_t i = 0; i < n; ++i) {
			const double pos = fvc6::posOfTick(500000000000LL + (int64_t)i * 1000000000LL);
			const double dur = ((i / 32) % 2) ? (1.0 / 3.0) : 0.0;
			notes.push_back(fvc6::makeNote(pos, dur, idxs[i], 7u, lanes[i]));
		}
		std::vector<uint8_t> blob;
		fvc6::FileShardMeta meta;
		CHECK(fvc6::encodeFileShard(notes.data(), notes.size(), 0.0, nullptr, 0,
			blob, meta, 0.5, fvc6::kHybridShardUnits, 1));
		CHECK(meta.flags == (uint8_t)(fvc6::kFlagPosRow | fvc6::kFlagPosTick));
		CHECK(meta.constMask == 0x02u);
		fvc6::ParsedFileShardRecord rec;
		CHECK(fvc6::parseFileShardRecord(blob.data(), blob.size(), rec));
		const size_t metaBytes = fvc6::constMetaBytes(rec.meta.constMask);
		const uint8_t* is = rec.body + metaBytes + rec.meta.posBytes + rec.meta.durBytes;
		const uint8_t* ls = is + rec.meta.idxBytes;
		CHECK(is[0] == fvc6::kPlaneMatchMode && ls[0] == fvc6::kPlaneMatchMode);
		fvc6::FusedShardDecoder fused, fusedInline;
		CHECK(fvc6::initFusedFileShard(rec, 0.0, fused, nullptr, 0, false) == 1);
		CHECK(fvc6::initFusedFileShard(rec, 0.0, fusedInline, nullptr, 0, true) == 0);
		std::vector<fvc6::Note> out(notes.size());
		CHECK(fused.decodeAll(out.data()));
		CHECK(sameNotes(notes, out));
		CHECK(fvc6::decodeFileShardBodyTo(rec, 0.0, nullptr, 0, out.data()));
		CHECK(sameNotes(notes, out));
	}
	// Hybrid file round trip: one dense 0.5 s shard whose idx/lane planes use
	// the match coder.
	{
		std::vector<fvc6::Note> notes;
		notes.reserve(n);
		for (size_t i = 0; i < n; ++i) {
			const double pos = fvc6::posOfTick(500000000000LL + (int64_t)i * 2244971264LL);
			notes.push_back(fvc6::makeNote(pos, 0.0, idxs[i], 0u, lanes[i]));
		}
		std::vector<uint8_t> bytes;
		CHECK(fvc6::encodeFile(notes.data(), notes.size(), bytes));
		fvc6::ParsedFile pf;
		CHECK(fvc6::parseFile(bytes.data(), bytes.size(), pf));
		CHECK(pf.hdr.shardCount == 1 && pf.dir[0].denseCount == notes.size());
		fvc6::ParsedFileShardRecord rec, drec;
		CHECK(fvc6::parseHybridShardRecord(bytes.data() + (size_t)pf.offsets[0],
			(size_t)pf.dir[0].compressedBytes, rec));
		CHECK(rec.hybrid && rec.denseCount == notes.size());
		CHECK(fvc6::parseFileShardRecord(rec.denseBody, (size_t)rec.denseBytes, drec));
		const size_t metaBytes = fvc6::constMetaBytes(drec.meta.constMask);
		const uint8_t* is = drec.body + metaBytes + drec.meta.posBytes + drec.meta.durBytes;
		const uint8_t* ls = is + drec.meta.idxBytes;
		CHECK(is[0] == fvc6::kPlaneMatchMode && ls[0] == fvc6::kPlaneMatchMode);
		std::vector<fvc6::Note> got;
		CHECK(fvc6::decodeFile(bytes.data(), bytes.size(), got));
		CHECK(sameNotes(notes, got));
		std::vector<fvc6::Note> gotShard;
		CHECK(fvc6::decodeFileShard(bytes.data() + pf.offsets[0], pf.dir[0].compressedBytes,
			pf.dir[0], gotShard));
		CHECK(sameNotes(notes, gotShard));
	}
}

static std::vector<uint8_t> markovSyms(size_t n);

static void testRansModeFusedRoundTrip() {
	// Dense tick-form shard with Markov idx/lane planes: both select 0x68, and
	// the fused profile decoder keeps its fast path for buffered and inline ids.
	const size_t n = 2400;
	const std::vector<uint8_t> idxs = markovSyms(n);
	std::vector<uint8_t> lanes(n);
	for (size_t i = 0; i < n; ++i)
		lanes[i] = (uint8_t)((idxs[(i + 997u) % n] + 1u) & 3u);
	std::vector<fvc6::Note> notes;
	notes.reserve(n);
	for (size_t i = 0; i < n; ++i) {
		const double pos = fvc6::posOfTick(500000000000LL + (int64_t)i * 100000000LL);
		const double dur = ((i / 32) % 2) ? (1.0 / 3.0) : 0.0;
		notes.push_back(fvc6::makeNote(pos, dur, idxs[i], 7u, lanes[i]));
	}
	std::vector<uint8_t> blob;
	fvc6::FileShardMeta meta;
	CHECK(fvc6::encodeFileShard(notes.data(), notes.size(), 0.0, nullptr, 0,
		blob, meta, 0.5, fvc6::kHybridShardUnits, 1));
	CHECK(meta.flags == (uint8_t)(fvc6::kFlagPosRow | fvc6::kFlagPosTick));
	CHECK(meta.constMask == 0x02u);
	fvc6::ParsedFileShardRecord rec;
	CHECK(fvc6::parseFileShardRecord(blob.data(), blob.size(), rec));
	const size_t metaBytes = fvc6::constMetaBytes(rec.meta.constMask);
	const uint8_t* is = rec.body + metaBytes + rec.meta.posBytes + rec.meta.durBytes;
	const uint8_t* ls = is + rec.meta.idxBytes;
	CHECK(is[0] == fvc6::kPlaneRansMode && ls[0] == fvc6::kPlaneRansMode);
	CHECK(fvc6::isImplicitIdPlane(is, rec.meta.idxBytes));
	CHECK(fvc6::isImplicitIdPlane(ls, rec.meta.laneBytes));

	fvc6::FusedShardDecoder fused, fusedInline;
	CHECK(fvc6::initFusedFileShard(rec, 0.0, fused, nullptr, 0, false) == 1);
	CHECK(fvc6::initFusedFileShard(rec, 0.0, fusedInline, nullptr, 0, true) == 1);
	std::vector<fvc6::Note> out(notes.size());
	CHECK(fused.decodeAll(out.data()));
	CHECK(sameNotes(notes, out));
	out.assign(notes.size(), fvc6::makeNote(0.0, 0.0, 0u, 0u, 0u));
	CHECK(fusedInline.decodeAll(out.data()));
	CHECK(sameNotes(notes, out));
	// Inline cursor splitting advances the rANS state without output.
	{
		fvc6::FusedShardDecoder splitter;
		CHECK(fvc6::initFusedFileShard(rec, 0.0, splitter, nullptr, 0, true) == 1);
		std::vector<fvc6::Note> splitOut(notes.size());
		fvc6::FusedShardDecoder::DecodeCursor c0 = splitter.initialCursor();
		fvc6::FusedShardDecoder::DecodeCursor c1 = c0;
		CHECK(splitter.advanceCursorTo(c1, 701));
		CHECK(c0.at == 0 && c1.at == 701);
		CHECK(splitter.decodeChunkRange(splitOut.data(), 0, 701, c0));
		CHECK(splitter.decodeChunkRange(splitOut.data(), 0, notes.size(), c1));
		CHECK(splitter.finishCursor(c1));
		CHECK(sameNotes(notes, splitOut));
	}
	out.assign(notes.size(), fvc6::makeNote(0.0, 0.0, 0u, 0u, 0u));
	CHECK(fvc6::decodeFileShardBodyTo(rec, 0.0, nullptr, 0, out.data()));
	CHECK(sameNotes(notes, out));
	// A non-implicit 0x68 palette must fall back to the generic plane decoder.
	{
		std::vector<fvc6::Note> mapped;
		mapped.reserve(n);
		for (size_t i = 0; i < n; ++i) {
			const double pos = fvc6::posOfTick(500000000000LL + (int64_t)i * 100000000LL);
			const double dur = ((i / 32) % 2) ? (1.0 / 3.0) : 0.0;
			mapped.push_back(fvc6::makeNote(pos, dur, 10u + idxs[i], 7u, 20u + lanes[i]));
		}
		std::vector<uint8_t> mappedBlob;
		fvc6::FileShardMeta mappedMeta;
		CHECK(fvc6::encodeFileShard(mapped.data(), mapped.size(), 0.0, nullptr, 0,
			mappedBlob, mappedMeta, 0.5, fvc6::kHybridShardUnits, 1));
		fvc6::ParsedFileShardRecord mappedRec;
		CHECK(fvc6::parseFileShardRecord(mappedBlob.data(), mappedBlob.size(), mappedRec));
		const size_t mmeta = fvc6::constMetaBytes(mappedRec.meta.constMask);
		const uint8_t* mis = mappedRec.body + mmeta + mappedRec.meta.posBytes
			+ mappedRec.meta.durBytes;
		CHECK(mis[0] == fvc6::kPlaneRansMode);
		CHECK(!fvc6::isImplicitIdPlane(mis, mappedRec.meta.idxBytes));
		fvc6::FusedShardDecoder decline;
		CHECK(fvc6::initFusedFileShard(mappedRec, 0.0, decline, nullptr, 0, false) == 0);
		std::vector<fvc6::Note> mappedOut(mapped.size());
		CHECK(fvc6::decodeFileShardBodyTo(mappedRec, 0.0, nullptr, 0, mappedOut.data()));
		CHECK(sameNotes(mapped, mappedOut));
	}
	// Constant index with a 0x68 lane plane also stays on the fused path.
	{
		std::vector<fvc6::Note> cidx;
		cidx.reserve(n);
		for (size_t i = 0; i < n; ++i) {
			const double pos = fvc6::posOfTick(500000000000LL + (int64_t)i * 100000000LL);
			const double dur = ((i / 32) % 2) ? (1.0 / 3.0) : 0.0;
			cidx.push_back(fvc6::makeNote(pos, dur, 3u, 7u, lanes[i]));
		}
		std::vector<uint8_t> cidxBlob;
		fvc6::FileShardMeta cidxMeta;
		CHECK(fvc6::encodeFileShard(cidx.data(), cidx.size(), 0.0, nullptr, 0,
			cidxBlob, cidxMeta, 0.5, fvc6::kHybridShardUnits, 1));
		CHECK((cidxMeta.constMask & 1u) != 0 && cidxMeta.idxBytes == 0);
		fvc6::ParsedFileShardRecord cidxRec;
		CHECK(fvc6::parseFileShardRecord(cidxBlob.data(), cidxBlob.size(), cidxRec));
		const size_t cmeta = fvc6::constMetaBytes(cidxRec.meta.constMask);
		const uint8_t* cls = cidxRec.body + cmeta + cidxRec.meta.posBytes
			+ cidxRec.meta.durBytes;
		CHECK(cidxRec.meta.idxBytes == 0 && cls[0] == fvc6::kPlaneRansMode);
		fvc6::FusedShardDecoder cfused, cfusedInline;
		CHECK(fvc6::initFusedFileShard(cidxRec, 0.0, cfused, nullptr, 0, false) == 1);
		CHECK(fvc6::initFusedFileShard(cidxRec, 0.0, cfusedInline, nullptr, 0, true) == 1);
		std::vector<fvc6::Note> cout(cidx.size());
		CHECK(cfused.decodeAll(cout.data()));
		CHECK(sameNotes(cidx, cout));
		cout.assign(cidx.size(), fvc6::makeNote(0.0, 0.0, 0u, 0u, 0u));
		CHECK(cfusedInline.decodeAll(cout.data()));
		CHECK(sameNotes(cidx, cout));
	}
	// 200k notes cross the thread threshold: exercise parallel plane decode
	// and parallel inline cursor splits with 0x68 planes.
	{
		const size_t pn = 200000;
		const std::vector<uint8_t> psyms = markovSyms(pn);
		std::vector<fvc6::Note> pnotes;
		pnotes.reserve(pn);
		for (size_t i = 0; i < pn; ++i) {
			const double pos = fvc6::posOfTick(500000000000LL + (int64_t)i * 20000000LL);
			const uint32_t lane = (uint32_t)((psyms[(i + 997u) % pn] + 1u) & 3u);
			pnotes.push_back(fvc6::makeNote(pos, 0.0, psyms[i], 7u, lane));
		}
		std::vector<uint8_t> pblob;
		fvc6::FileShardMeta pmeta;
		CHECK(fvc6::encodeFileShard(pnotes.data(), pnotes.size(), 0.0, nullptr, 0,
			pblob, pmeta, 0.5, fvc6::kHybridShardUnits, 1));
		CHECK(pmeta.constMask == 0x0Au);
		fvc6::ParsedFileShardRecord prec;
		CHECK(fvc6::parseFileShardRecord(pblob.data(), pblob.size(), prec));
		const size_t pmetaBytes = fvc6::constMetaBytes(prec.meta.constMask);
		const uint8_t* pis = prec.body + pmetaBytes + prec.meta.posBytes;
		const uint8_t* pls = pis + prec.meta.idxBytes;
		CHECK(pis[0] == fvc6::kPlaneRansMode && pls[0] == fvc6::kPlaneRansMode);
		fvc6::FusedShardDecoder pfused, pfusedInline;
		fvc6::DecodeScratch pscratch;
		CHECK(fvc6::initFusedFileShard(prec, 0.0, pfused, &pscratch, 4, false) == 1);
		CHECK(fvc6::initFusedFileShard(prec, 0.0, pfusedInline, nullptr, 4, true) == 1);
		std::vector<fvc6::Note> pout(pn);
		CHECK(pfused.decodeAllParallel(pout.data(), 4));
		CHECK(sameNotes(pnotes, pout));
		pout.assign(pn, fvc6::makeNote(0.0, 0.0, 0u, 0u, 0u));
		CHECK(pfusedInline.decodeAllParallel(pout.data(), 4));
		CHECK(sameNotes(pnotes, pout));
	}
}

static void testLegacyShardHeaders() {
	// New shards use F6S6/6, while old F6S5/5, F6S4/4 and F6S3/3 standalone
	// shards remain decodable. Non-tick positions avoid the newer tick/LZP paths.
	std::vector<fvc6::Note> notes;
	for (int i = 0; i < 24; ++i)
		notes.push_back(fvc6::makeNote((double)i / 3.0, 0.0, 0, 0, 0));
	std::vector<uint8_t> blob;
	CHECK(fvc6::encodeShard(notes.data(), notes.size(), blob));
	CHECK(std::memcmp(blob.data(), "F6S6", 4) == 0);
	CHECK(blob[4] == 6 && blob[5] == 0);
	auto checkLegacy = [&](const char* magic, uint8_t ver) {
		std::vector<uint8_t> old = blob;
		std::memcpy(old.data(), magic, 4);
		old[4] = ver;
		old[5] = 0;
		std::vector<fvc6::Note> out;
		CHECK(fvc6::decodeShard(old.data(), old.size(), (uint32_t)notes.size(), out));
		CHECK(sameNotes(notes, out));
	};
	checkLegacy("F6S5", 5);
	checkLegacy("F6S4", 4);
	checkLegacy("F6S3", 3);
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

static std::vector<fvc6::Note> tickRowNotes(const std::vector<int64_t>& ticks,
		const std::vector<uint32_t>& counts) {
	std::vector<fvc6::Note> notes;
	for (size_t i = 0; i < ticks.size(); ++i) {
		const double pos = fvc6::posOfTick(ticks[i]);
		for (uint32_t k = 0; k < counts[i]; ++k)
			notes.push_back(fvc6::makeNote(pos, 0.0, 0, 0, 0));
	}
	return notes;
}

static void checkTickPlanePath(const std::vector<fvc6::Note>& notes, uint8_t wantMode, int wantLag) {
	std::vector<uint8_t> plane;
	CHECK(fvc6::encodePosTick(notes.data(), notes.size(), plane));
	const uint8_t* p = plane.data();
	const uint8_t* const end = plane.data() + plane.size();
	int64_t first = 0;
	uint64_t r = 0;
	CHECK(fvc6::getSVar(p, end, first));
	CHECK(fvc6::getVar(p, end, r));
	CHECK(r > 0);
	CHECK(p < end);
	const uint8_t mode = *p++;
	CHECK(mode == wantMode);
	if (mode == 3) {
		uint64_t c = 0;
		CHECK(fvc6::getVar(p, end, c));
	} else if (mode == 0 || mode == 2) {
		uint64_t pc = 0;
		CHECK(fvc6::getVar(p, end, pc));
		for (uint64_t i = 0; i < pc; ++i) {
			uint64_t c = 0;
			CHECK(fvc6::getVar(p, end, c));
		}
		if (mode == 2) {
			uint64_t runs = 0;
			CHECK(fvc6::getVar(p, end, runs));
			for (uint64_t i = 0; i < runs; ++i) {
				uint64_t len = 0, id = 0;
				CHECK(fvc6::getVar(p, end, len));
				CHECK(fvc6::getVar(p, end, id));
			}
		}
	}
	uint64_t K = 0;
	CHECK(fvc6::getVar(p, end, K));
	for (uint64_t i = 0; i < K; ++i) {
		uint64_t dv = 0;
		CHECK(fvc6::getVar(p, end, dv));
	}
	uint64_t lag = 0;
	CHECK(fvc6::getVar(p, end, lag));
	if (wantLag == 0) CHECK(lag == 0);
	else if (wantLag == 1) CHECK(lag > 0);
	std::vector<fvc6::Note> out(notes.size());
	CHECK(fvc6::decodePosInto(plane.data(), plane.size(), notes.size(), 0,
		(uint16_t)(fvc6::kFlagPosRow | fvc6::kFlagPosTick), 0.0, out.data()));
	bool same = out.size() == notes.size();
	for (size_t i = 0; same && i < notes.size(); ++i)
		same = fvc6::bitsOf(out[i].pos) == fvc6::bitsOf(notes[i].pos);
	CHECK(same);
}

static void testTickEdgePaths() {
	// Single-row tick shard (constant count, no gap stream, lag = 0).
	{
		std::vector<fvc6::Note> one = tickRowNotes({ 500000000000LL }, { 3 });
		checkTickPlanePath(one, 3, 0);
		std::vector<uint8_t> plane;
		CHECK(fvc6::encodePosTick(one.data(), one.size(), plane));
		const uint16_t flags = (uint16_t)(fvc6::kFlagPosRow | fvc6::kFlagPosTick);
		auto dec = [&](const std::vector<uint8_t>& v) {
			std::vector<fvc6::Note> o(3);
			return fvc6::decodePosInto(v.data(), v.size(), 3, 0, flags, 0.0, o.data());
		};
		CHECK(dec(plane));
		std::vector<uint8_t> bad = plane;
		bad.resize(bad.size() - 1);
		CHECK(!dec(bad));
		bad = plane;
		bad.push_back(0);
		CHECK(!dec(bad));
		const uint8_t* p = plane.data();
		const uint8_t* end = plane.data() + plane.size();
		int64_t first = 0;
		uint64_t r = 0;
		CHECK(fvc6::getSVar(p, end, first));
		CHECK(fvc6::getVar(p, end, r));
		const size_t modeOff = (size_t)(p - plane.data());
		bad = plane;
		bad[modeOff] = 9;
		CHECK(!dec(bad));
		const uint8_t* q = p + 1;
		uint64_t count = 0;
		CHECK(fvc6::getVar(q, end, count));
		bad = plane;
		bad[modeOff + 1] = 2;
		CHECK(!dec(bad));
	}
	// Negative first tick with periodic gaps.
	{
		const int64_t pat[8] = { 2244971264LL, 2244971265LL, 2244971264LL, 2244971265LL,
			2244971264LL, 2244971264LL, 2244971265LL, 2244971264LL };
		std::vector<int64_t> ticks;
		std::vector<uint32_t> counts;
		int64_t t = -5000000000000LL;
		for (int row = 0; row < 41; ++row) {
			if (row) t += pat[(row - 1) & 7];
			ticks.push_back(t);
			counts.push_back(1u);
		}
		checkTickPlanePath(tickRowNotes(ticks, counts), 3, -1);
	}
	// Arithmetic count stream (mode 0) with rapidly alternating row counts.
	{
		const int64_t pat[4] = { 2244971264LL, 2244971265LL, 2244971264LL, 2244971264LL };
		std::vector<int64_t> ticks;
		std::vector<uint32_t> counts;
		int64_t t = 500000000000LL;
		for (int row = 0; row < 400; ++row) {
			if (row) t += pat[(row - 1) & 3];
			ticks.push_back(t);
			counts.push_back((row & 1) ? 2u : 1u);
		}
		checkTickPlanePath(tickRowNotes(ticks, counts), 0, 1);
	}
	// Raw count stream (mode 1) with more than 64 distinct row counts.
	{
		const int64_t pat[4] = { 2244971264LL, 2244971265LL, 2244971264LL, 2244971264LL };
		std::vector<int64_t> ticks;
		std::vector<uint32_t> counts;
		int64_t t = 500000000000LL;
		for (int row = 0; row < 66; ++row) {
			if (row) t += pat[(row - 1) & 3];
			ticks.push_back(t);
			counts.push_back((uint32_t)(row + 1));
		}
		checkTickPlanePath(tickRowNotes(ticks, counts), 1, 1);
	}
	// Short gap sequence falls back to the order-1 gap model (lag = 0).
	{
		const int64_t gaps[4] = { 2244971264LL, 2244971265LL, 2244971256LL, 2244971267LL };
		std::vector<int64_t> ticks;
		std::vector<uint32_t> counts;
		int64_t t = 500000000000LL;
		for (int row = 0; row < 5; ++row) {
			if (row) t += gaps[row - 1];
			ticks.push_back(t);
			counts.push_back(1u);
		}
		checkTickPlanePath(tickRowNotes(ticks, counts), 3, 0);
	}
}

static void testTickPositions() {
	// Tick-exact decimal positions with a periodic gap pattern, mixed row
	// counts, and a second constant-gap section. The tick/LZP position form
	// must be selected and round-trip bit-exactly in file and shard modes.
	std::vector<fvc6::Note> notes;
	const int64_t pat[8] = { 2244971264LL, 2244971265LL, 2244971264LL, 2244971265LL,
		2244971264LL, 2244971264LL, 2244971265LL, 2244971264LL };
	int64_t tick = 500000000000LL;
	for (int row = 0; row < 600; ++row) {
		if (row) tick += pat[(row - 1) & 7];
		const double pos = fvc6::posOfTick(tick);
		const uint32_t cnt = row < 300 ? 1u : (row < 450 ? 4u : 2u);
		for (uint32_t k = 0; k < cnt; ++k)
			notes.push_back(fvc6::makeNote(pos, 0.0, 0, 0, 0));
	}
	int64_t tick2 = 10000000000000LL + 500000000000LL;
	for (int row = 0; row < 200; ++row) {
		if (row) tick2 += 10000000000LL;
		const double pos = fvc6::posOfTick(tick2);
		for (uint32_t k = 0; k < 4; ++k)
			notes.push_back(fvc6::makeNote(pos, 0.0, 0, 0, 0));
	}
	std::vector<uint8_t> bytes;
	CHECK(fvc6::encodeFile(notes.data(), notes.size(), bytes, 2));
	fvc6::ParsedFile pf;
	CHECK(fvc6::parseFile(bytes.data(), bytes.size(), pf));
	// v11 hybrid: one 0.5 s shard per occupied cell. In-cell gaps stay below
	// 32 ms, so each dense plane keeps tick form. The last chord of the first
	// section sees the long gap into the second section and goes to part 1.
	CHECK(pf.hdr.shardCount == fvc6::planShards(notes.data(), notes.size()).size());
	CHECK(pf.hdr.shardCount >= 2);
	for (uint32_t i = 0; i < pf.hdr.shardCount; ++i) {
		CHECK(pf.dir[i].spanUnits == fvc6::kHybridShardUnits);
		CHECK(pf.dir[i].normalCount + pf.dir[i].denseCount == pf.dir[i].noteCount);
		CHECK((pf.dir[i].flags & fvc6::kFlagPosTick) != 0);
		CHECK((pf.dir[i].flags & fvc6::kFlagPosRow) != 0);
	}
	CHECK(pf.dir[0].normalCount == 2 && pf.dir[0].denseCount == pf.dir[0].noteCount - 2);
	std::vector<fvc6::Note> decoded;
	CHECK(fvc6::decodeFile(bytes.data(), bytes.size(), decoded));
	CHECK(sameNotes(notes, decoded));
	std::vector<fvc6::Note> atTime;
	CHECK(fvc6::decodeFileShardAtTime(bytes.data(), bytes.size(), 0.25, atTime));
	CHECK(atTime.size() == 1200);
	std::vector<fvc6::Note> part;
	CHECK(fvc6::decodeFileShardRange(bytes.data() + pf.offsets[0], pf.dir[0].compressedBytes,
		pf.dir[0], 317, 23, part));
	bool samePart = part.size() == 23;
	for (size_t i = 0; samePart && i < part.size(); ++i)
		samePart = fvc6::bitsOf(part[i].pos) == fvc6::bitsOf(notes[317 + i].pos);
	CHECK(samePart);
	// Standalone shard image uses the same tick form.
	std::vector<uint8_t> blob;
	CHECK(fvc6::encodeShard(notes.data(), 1200, blob));
	fvc6::ShardHeader sh{};
	std::memcpy(&sh, blob.data(), sizeof(sh));
	CHECK((sh.flags & fvc6::kFlagPosTick) != 0);
	std::vector<fvc6::Note> one;
	CHECK(fvc6::decodeShard(blob.data(), blob.size(), 1200, one));
	CHECK(one.size() == 1200);
	bool sameOne = true;
	for (size_t i = 0; i < one.size(); ++i)
		sameOne = sameOne && fvc6::bitsOf(one[i].pos) == fvc6::bitsOf(notes[i].pos);
	CHECK(sameOne);
		// A hybrid shard whose inner dense record is mutated to decode outside the
	// shard span (with both CRCs and the file hash recomputed) must still fail
	// decode and leave the output empty.
	{
		std::vector<uint8_t> bad = bytes;
		const uint64_t recOff = pf.offsets[0];
		const uint8_t* rec = bad.data() + (size_t)recOff;
		fvc6::ParsedFileShardRecord hrec;
		CHECK(fvc6::parseHybridShardRecord(rec, (size_t)pf.dir[0].compressedBytes, hrec));
		CHECK(hrec.hybrid && hrec.denseCount > 0 && hrec.denseBytes > 0 && hrec.normalBody);
		const size_t denseRel = (size_t)(hrec.denseBody - rec);
		fvc6::ParsedFileShardRecord drec;
		CHECK(fvc6::parseFileShardRecord(rec + denseRel, (size_t)hrec.denseBytes, drec));
		const size_t denseHeaderLen = (size_t)(drec.body - (rec + denseRel));
		CHECK(denseHeaderLen >= 2);
		const size_t denseCrcOff = denseRel + denseHeaderLen - 2;
		uint8_t* denseBody = bad.data() + (size_t)recOff + denseRel + denseHeaderLen;
		uint8_t* posAt = denseBody + fvc6::constMetaBytes(pf.dir[0].constMask);
		std::vector<uint8_t> oldV, newV;
		fvc6::putSVar(oldV, 500000000000LL);
		fvc6::putSVar(newV, -500000000000LL);
		CHECK(oldV.size() == newV.size());
		std::memcpy(posAt, newV.data(), newV.size());
		uint16_t dcrc = fvc6::crc16Update(0xFFFFu, bad.data() + (size_t)recOff + denseRel, denseHeaderLen - 2);
		dcrc = fvc6::crc16Update(dcrc, denseBody, (size_t)drec.bodyBytes);
		bad[(size_t)recOff + denseCrcOff] = (uint8_t)(dcrc & 0xFFu);
		bad[(size_t)recOff + denseCrcOff + 1] = (uint8_t)(dcrc >> 8);
		const size_t hybridPrefixLen = (size_t)(hrec.normalBody - rec) - 2u;
		uint16_t hcrc = fvc6::crc16Update(0xFFFFu, rec, hybridPrefixLen);
		hcrc = fvc6::crc16Update(hcrc, hrec.normalBody, (size_t)hrec.bodyBytes);
		bad[(size_t)recOff + hybridPrefixLen] = (uint8_t)(hcrc & 0xFFu);
		bad[(size_t)recOff + hybridPrefixLen + 1] = (uint8_t)(hcrc >> 8);
		fvc6::FileHeader fh;
		std::memcpy(&fh, bad.data(), sizeof(fh));
		fh.bodyHash = fvc6::fnv1a(bad.data() + sizeof(fvc6::FileHeader), bad.size() - sizeof(fvc6::FileHeader));
		std::memcpy(bad.data(), &fh, sizeof(fh));
		fvc6::ParsedFile bp;
		CHECK(fvc6::parseFile(bad.data(), bad.size(), bp));
		std::vector<fvc6::Note> badOut;
		CHECK(!fvc6::decodeFileShard(bad.data() + recOff, bp.dir[0].compressedBytes,
			bp.dir[0], badOut));
		badOut.assign(3, fvc6::makeNote(0.0, 0.0, 0, 0, 0));
		CHECK(!fvc6::decodeFile(bad.data(), bad.size(), badOut));
		CHECK(badOut.empty());
	}
}

static void testCompressionBudget() {
	// v11 hybrid parts: dense taps (gaps <= 32 ms) go to part 2 (plane
	// compression) and must stay compact; gappy/sustained notes go to part 1
	// (light SOA) and pay the 0.5 s shard header per occupied cell.
	const double denseSteps[] = { 0.002, 0.001, 0.0005 };
	for (double step : denseSteps) {
		std::vector<fvc6::Note> notes = makeChart(12000, step, false);
		std::vector<uint8_t> bytes;
		CHECK(fvc6::encodeFile(notes.data(), notes.size(), bytes, 2));
		fvc6::ParsedFile pf;
		CHECK(fvc6::parseFile(bytes.data(), bytes.size(), pf));
		CHECK(pf.hdr.shardCount == fvc6::planShards(notes.data(), notes.size()).size());
		for (uint32_t i = 0; i < pf.hdr.shardCount; ++i) {
			CHECK(pf.dir[i].spanUnits == fvc6::kHybridShardUnits);
			CHECK(pf.dir[i].normalCount == 0 && pf.dir[i].denseCount == pf.dir[i].noteCount);
		}
		const double perNote = (double)bytes.size() / (double)notes.size();
		std::printf("dense step %.4f: %zu notes, %zu bytes, %.2f B/note, %zu shards\n",
			step, notes.size(), bytes.size(), perNote, pf.hdr.shardCount);
		CHECK(perNote >= 0.10);
		CHECK(perNote <= 2.0);
	}
	const double normalSteps[] = { 0.125, 0.075 };
	for (double step : normalSteps) {
		std::vector<fvc6::Note> notes = makeChart(12000, step, true);
		std::vector<uint8_t> bytes;
		CHECK(fvc6::encodeFile(notes.data(), notes.size(), bytes, 2));
		fvc6::ParsedFile pf;
		CHECK(fvc6::parseFile(bytes.data(), bytes.size(), pf));
		CHECK(pf.hdr.shardCount == fvc6::planShards(notes.data(), notes.size()).size());
		size_t normalTotal = 0, denseTotal = 0;
		for (uint32_t i = 0; i < pf.hdr.shardCount; ++i) {
			CHECK(pf.dir[i].spanUnits == fvc6::kHybridShardUnits);
			normalTotal += (size_t)pf.dir[i].normalCount;
			denseTotal += (size_t)pf.dir[i].denseCount;
		}
		// Gaps over 32 ms send every note to part 1, including taps.
		CHECK(normalTotal == notes.size() && denseTotal == 0);
		const double perNote = (double)bytes.size() / (double)notes.size();
		std::printf("normal step %.3f: %zu notes, %zu bytes, %.2f B/note, %zu shards\n",
			step, notes.size(), bytes.size(), perNote, pf.hdr.shardCount);
		CHECK(perNote >= 1.0 && perNote <= 50.0);
	}
	// Mixed dense chart: every 8th note has a duration and goes to part 1;
	// the other dense taps stay in part 2.
	{
		std::vector<fvc6::Note> notes = makeChart(12000, 0.01, true);
		std::vector<uint8_t> bytes;
		CHECK(fvc6::encodeFile(notes.data(), notes.size(), bytes, 2));
		fvc6::ParsedFile pf;
		CHECK(fvc6::parseFile(bytes.data(), bytes.size(), pf));
		CHECK(pf.hdr.shardCount == fvc6::planShards(notes.data(), notes.size()).size());
		size_t normalTotal = 0, denseTotal = 0;
		for (uint32_t i = 0; i < pf.hdr.shardCount; ++i) {
			CHECK(pf.dir[i].spanUnits == fvc6::kHybridShardUnits);
			normalTotal += (size_t)pf.dir[i].normalCount;
			denseTotal += (size_t)pf.dir[i].denseCount;
		}
		CHECK(normalTotal == notes.size() / 8 && denseTotal == notes.size() - normalTotal);
		const double perNote = (double)bytes.size() / (double)notes.size();
		CHECK(perNote >= 1.0 && perNote <= 12.0);
	}
}

static void testDeterministicOutput() {
	std::vector<fvc6::Note> notes = makeChart(12000, 0.075, true);
	std::vector<uint8_t> one, four, all;
	CHECK(fvc6::encodeFile(notes.data(), notes.size(), one, 1));
	CHECK(fvc6::encodeFile(notes.data(), notes.size(), four, 4));
	CHECK(fvc6::encodeFile(notes.data(), notes.size(), all));
	CHECK(one == four);
	CHECK(one == all);
	CHECK(one.size() == 294079);
	CHECK(fvc6::fnv1a(one.data(), one.size()) == 0x147df04db5e94a59ull);
	std::vector<fvc6::Note> decoded;
	CHECK(fvc6::decodeFile(one.data(), one.size(), decoded));
	CHECK(sameNotes(notes, decoded));
}

static void testAdaptiveDecodeThreads() {
	// Power-saving policy: a shard under 100,000 notes never adds a worker.
	// Larger shards get one thread per full 100,000-note intensity level.
	CHECK(fvc6::decodeThreadsForNotes(0, 6) == 1);
	CHECK(fvc6::decodeThreadsForNotes(99999, 6) == 1);
	CHECK(fvc6::decodeThreadsForNotes(100000, 6) == 1);
	CHECK(fvc6::decodeThreadsForNotes(199999, 6) == 1);
	CHECK(fvc6::decodeThreadsForNotes(200000, 6) == 2);
	CHECK(fvc6::decodeThreadsForNotes(599999, 6) == 5);
	CHECK(fvc6::decodeThreadsForNotes(600000, 6) == 6);
	CHECK(fvc6::decodeThreadsForNotes(600001, 6) == 6);
	CHECK(fvc6::decodeThreadsForNotes(600000, 4) == 4);
	CHECK(fvc6::decodeThreadsForNotes(600000, 1) == 1);
	CHECK(fvc6::decodeMaxNotesPerThread(600000, 6) == 100000);
	CHECK(fvc6::decodeMaxNotesPerThread(600001, 6) == 100001);
	CHECK(fvc6::decodeMaxNotesPerThread(250001, 2) == 125001);
	CHECK(fvc6::decodeThreads() >= 1 && fvc6::decodeThreads() <= 64);
	CHECK(fvc6::encodeThreads() >= 1 && fvc6::encodeThreads() <= 64);

	// Chained cursor splitting scans runs once across odd and inside-run
	// boundaries, including a run per note.
	{
		uint8_t runPerNote[] = { 1, 0, 1, 1, 1, 0, 1, 1, 1, 0 };
		fvc6::FusedShardDecoder dec;
		dec.dp = runPerNote;
		dec.dend = runPerNote + sizeof(runPerNote);
		dec.dictBits[0] = fvc6::bitsOf(0.0);
		dec.dictBits[1] = fvc6::bitsOf(1.0 / 3.0);
		dec.dc = 2;
		dec.n = 5;
		dec.gap = 1;
		dec.tick = 0;
		dec.runCount = 5;
		fvc6::FusedShardDecoder::DecodeCursor cur = dec.initialCursor();
		CHECK(dec.advanceCursorTo(cur, 2));
		CHECK(cur.at == 2 && cur.runsRead == 2 && cur.runLeft == 0 && cur.dp == runPerNote + 4);
		CHECK(dec.advanceCursorTo(cur, 3));
		CHECK(cur.at == 3 && cur.runsRead == 3 && cur.runLeft == 0 && cur.dp == runPerNote + 6);
		uint8_t runs[] = { 3, 0, 2, 1 };
		dec.dp = runs;
		dec.dend = runs + sizeof(runs);
		dec.n = 5;
		dec.runCount = 2;
		cur = dec.initialCursor();
		CHECK(dec.advanceCursorTo(cur, 1));
		CHECK(cur.at == 1 && cur.runLeft == 2 && cur.runDur == 0.0 && cur.dp == runs + 2);
		CHECK(dec.advanceCursorTo(cur, 4));
		CHECK(cur.at == 4 && cur.runsRead == 2 && cur.runLeft == 1 && cur.dp == runs + 4);
		CHECK(cur.runDur == fvc6::doubleOf(fvc6::bitsOf(1.0 / 3.0)));
		CHECK(dec.advanceCursorTo(cur, 5));
		CHECK(cur.at == 5 && cur.runsRead == 2 && cur.runLeft == 0);
	}

	// One dense 600,001-note shard with non-divisible slices: serial and
	// six-thread decodes must produce identical Note bytes at every boundary.
	std::vector<fvc6::Note> notes;
	const size_t count = 600001;
	notes.reserve(count);
	for (size_t i = 0; i < count; ++i) {
		const double pos = fvc6::posOfTick((int64_t)i * 1600000LL);
		const double dur = ((i / 32) % 2) ? (1.0 / 3.0) : 0.0;
		notes.push_back(fvc6::makeNote(pos, dur, (uint32_t)(i % 4), 7u, (uint32_t)(i % 2)));
	}
	std::vector<uint8_t> blob;
	fvc6::FileShardMeta meta;
	CHECK(fvc6::encodeFileShard(notes.data(), notes.size(), 0.0, nullptr, 0,
		blob, meta, 0.125, 1));
	fvc6::ParsedFileShardRecord rec;
	CHECK(fvc6::parseFileShardRecord(blob.data(), blob.size(), rec));
	auto decodeWith = [&](int threads, std::vector<fvc6::Note>& out) -> bool {
		fvc6::FusedShardDecoder dec;
		fvc6::DecodeScratch scratch;
		if (fvc6::initFusedFileShard(rec, 0.0, dec, &scratch, threads) != 1) return false;
		out.resize(notes.size());
		std::memset(out.data(), 0xA5, out.size() * sizeof(fvc6::Note));
		return dec.decodeAllParallel(out.data(), threads);
	};
	std::vector<fvc6::Note> serial, parallel;
	CHECK(decodeWith(1, serial));
	CHECK(decodeWith(6, parallel));
	CHECK(sameNotes(notes, serial));
	CHECK(sameNotes(notes, parallel));
	CHECK(sameNotes(serial, parallel));

	// The whole-file streaming path must hit the same dense shard and use
	// the same adaptive thread policy. Parallel single-shard encode stages
	// must be byte-identical to the serial path.
	std::vector<uint8_t> fileBytes, fileSerial;
	CHECK(fvc6::encodeFile(notes.data(), notes.size(), fileBytes));
	CHECK(fvc6::encodeFile(notes.data(), notes.size(), fileSerial, 1));
	CHECK(fileBytes == fileSerial);
	fvc6::ParsedFile pf;
	CHECK(fvc6::parseFile(fileBytes.data(), fileBytes.size(), pf));
	CHECK(pf.hdr.shardCount == 1);
	std::vector<fvc6::Note> streamed;
	auto visitor = [](const fvc6::Note* in, size_t inCount, uint32_t, void* user) -> bool {
		std::vector<fvc6::Note>* out = (std::vector<fvc6::Note>*)user;
		out->insert(out->end(), in, in + inCount);
		return true;
	};
	CHECK(fvc6::decodeFileStream(fileBytes.data(), fileBytes.size(), visitor, &streamed));
	CHECK(sameNotes(notes, streamed));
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

struct StreamCollect {
	std::vector<fvc6::Note>* out = nullptr;
	uint32_t nextShard = 0;
	size_t calls = 0;
};

static bool collectVisit(const fvc6::Note* notes, size_t count, uint32_t shardIndex, void* user) {
	StreamCollect* c = (StreamCollect*)user;
	if (shardIndex != c->nextShard) return false;
	++c->nextShard;
	++c->calls;
	c->out->insert(c->out->end(), notes, notes + count);
	return true;
}

static bool stopVisit(const fvc6::Note*, size_t, uint32_t, void*) { return false; }

struct ChunkCollect {
	const fvc6::ParsedFile* pf = nullptr;
	std::vector<fvc6::Note>* out = nullptr;
	uint32_t nextShard = 0;
	uint64_t shardSeen = 0;
	uint64_t fileSeen = 0;
	uint64_t chunks = 0;
	uint64_t maxChunk = 0;
};

static bool chunkCollectVisit(const fvc6::Note* notes, size_t count, uint32_t shardIndex,
		uint64_t shardNoteOffset, uint64_t fileNoteOffset, void* user) {
	ChunkCollect* c = (ChunkCollect*)user;
	if (!c->pf || !notes || count == 0 || shardIndex != c->nextShard
			|| shardIndex >= c->pf->dirOwned.size()
			|| shardNoteOffset != c->shardSeen || fileNoteOffset != c->fileSeen) return false;
	const uint64_t n = c->pf->dirOwned[shardIndex].noteCount;
	if (shardNoteOffset > n || count > n - shardNoteOffset) return false;
	c->out->insert(c->out->end(), notes, notes + count);
	c->shardSeen += count;
	c->fileSeen += count;
	if (c->shardSeen == n) {
		c->shardSeen = 0;
		++c->nextShard;
	}
	++c->chunks;
	if (count > c->maxChunk) c->maxChunk = count;
	return true;
}

static bool stopChunkVisit(const fvc6::Note*, size_t, uint32_t, uint64_t, uint64_t, void*) {
	return false;
}

struct SoaChunkCollect {
	std::vector<fvc6::Note>* out = nullptr;
	bool includeDuration = true;
	uint64_t fileSeen = 0;
	uint64_t chunks = 0;
	uint64_t maxChunk = 0;
	uint64_t totalBytes = 0;
	uint64_t totalElems = 0;
	uint64_t totalCommands = 0;
	uint64_t lastBlockBytes = 0;
	uint64_t lastElemCount = 0;
	uint64_t lastStartNote = 0;
	uint64_t lastNoteCount = 0;
	uint64_t lastCommands = 0;
	bool sawNeg = false;
	bool sawWideIdx = false;
	bool sawWideType = false;
	bool sawWideLane = false;
	bool sawLane255 = false;
};

static bool soaChunkCollectVisit(const double* elems, uint64_t elemCount,
		uint64_t startNote, uint64_t noteCount, void* user) {
	SoaChunkCollect* c = (SoaChunkCollect*)user;
	if (!c || !elems || elemCount == 0 || noteCount == 0 || startNote != c->fileSeen) return false;
	NoteSoaReader rd;
	rd.reset(elems, elemCount);
	for (uint64_t k = 0; k < noteCount; ++k) {
		NoteSoaNote q;
		if (!rd.next(q)) return false;
		if (!std::isfinite(q.pos) || !std::isfinite(q.dur) || q.dur < 0.0) return false;
		if (!c->includeDuration && q.dur != 0.0) return false;
		if (q.pos < 0.0 || noteSoaIsNeg(q.pos)) c->sawNeg = true;
		if (q.idx >= 0x80000000u || q.idx == 0xDEADBEEFu) c->sawWideIdx = true;
		if (q.type >= 0x100000u) c->sawWideType = true;
		if (q.lane >= 200u) c->sawWideLane = true;
		if (q.lane == 255u) c->sawLane255 = true;
		c->out->push_back(fvc6::makeNote(q.pos, q.dur, q.idx, q.type, q.lane));
	}
	if (!rd.ok || rd.at != elemCount) return false;
	c->fileSeen += noteCount;
	c->totalBytes += elemCount * 8u;
	c->totalElems += elemCount;
	c->totalCommands += rd.commands;
	c->lastBlockBytes = elemCount * 8u;
	c->lastElemCount = elemCount;
	c->lastStartNote = startNote;
	c->lastNoteCount = noteCount;
	c->lastCommands = rd.commands;
	++c->chunks;
	if (noteCount > c->maxChunk) c->maxChunk = noteCount;
	return true;
}

static void testStreamingDecode() {
	// Empty file: no shards, the callback is never called.
	{
		std::vector<uint8_t> bytes;
		CHECK(fvc6::encodeFile(nullptr, 0, bytes));
		std::vector<fvc6::Note> got;
		StreamCollect col;
		col.out = &got;
		uint64_t notes = 1;
		uint32_t shards = 1;
		CHECK(fvc6::decodeFileStream(bytes.data(), bytes.size(), collectVisit, &col, &notes, &shards));
		CHECK(col.calls == 0 && got.empty() && notes == 0 && shards == 0);
	}
	auto checkPoison = [&](const std::vector<fvc6::Note>& notes, const std::vector<uint8_t>& bytes) {
		fvc6::ParsedFile pf;
		CHECK(fvc6::parseFile(bytes.data(), bytes.size(), pf));
		const uint64_t* gdur = pf.globalDurBits.empty() ? nullptr : pf.globalDurBits.data();
		size_t at = 0;
		for (uint32_t i = 0; i < pf.hdr.shardCount; ++i) {
			fvc6::ParsedFileShardRecord rec;
			CHECK(fvc6::fileShardRecordFromDir(pf, bytes.data(), i, rec));
			CHECK(rec.hybrid);
			std::vector<fvc6::Note> buf(pf.dir[i].noteCount);
			std::memset(buf.data(), 0xA5, buf.size() * sizeof(fvc6::Note));
			fvc6::FlatNoteTarget target;
			target.out = buf.data();
			CHECK(fvc6::decodeHybridShardIntoTarget(rec, gdur,
				pf.globalDurBits.size(), target));
			bool same = at + buf.size() <= notes.size();
			CHECK(same);
			for (size_t k = 0; same && k < buf.size(); ++k) {
				const fvc6::Note& a = notes[at + k];
				const fvc6::Note& b = buf[k];
				same = fvc6::bitsOf(a.pos) == fvc6::bitsOf(b.pos)
					&& fvc6::bitsOf(a.dur) == fvc6::bitsOf(b.dur)
					&& a.idx == b.idx && a.kindLo == b.kindLo;
			}
			CHECK(same);
			at += buf.size();
		}
		CHECK(at == notes.size());
	};

	// Mixed chart: all four fields vary, so the general decoder runs into
	// the uninitialized streaming buffer.
	{
		std::vector<fvc6::Note> notes = makeChart(3000, 0.0007, true);
		std::vector<uint8_t> bytes;
		CHECK(fvc6::encodeFile(notes.data(), notes.size(), bytes, 2));
		fvc6::ParsedFile pf;
		CHECK(fvc6::parseFile(bytes.data(), bytes.size(), pf));
		std::vector<fvc6::Note> got;
		StreamCollect col;
		col.out = &got;
		uint64_t outNotes = 0;
		uint32_t outShards = 0;
		CHECK(fvc6::decodeFileStream(bytes.data(), bytes.size(), collectVisit, &col,
			&outNotes, &outShards));
		CHECK(sameNotes(notes, got));
		CHECK(outNotes == notes.size() && outShards == pf.hdr.shardCount);
		CHECK(col.calls == pf.hdr.shardCount);
		checkPoison(notes, bytes);
	}

	// Dense-chart fused profile: unique constant-gap ticks, zero duration,
	// constant type, implicit LZP index/lane planes. All notes are dense taps,
	// so one 0.5 s cell shard holds them all in part 2.
	{
		std::vector<fvc6::Note> notes;
		notes.reserve(8000);
		for (int i = 0; i < 8000; ++i) {
			const int64_t tick = 250000000000LL + (int64_t)i * 100000000LL;
			notes.push_back(fvc6::makeNote(fvc6::posOfTick(tick), 0.0,
				(uint32_t)(i % 4), 7u, (uint32_t)(i % 2)));
		}
		std::vector<uint8_t> bytes;
		CHECK(fvc6::encodeFile(notes.data(), notes.size(), bytes));
		fvc6::ParsedFile pf;
		CHECK(fvc6::parseFile(bytes.data(), bytes.size(), pf));
		CHECK(pf.hdr.shardCount == 1);
		const fvc6::DirEntry& e = pf.dir[0];
		CHECK(e.spanUnits == fvc6::kHybridShardUnits);
		CHECK(e.normalCount == 0 && e.denseCount == notes.size());
		CHECK(e.flags == (uint8_t)(fvc6::kFlagPosRow | fvc6::kFlagPosTick));
		CHECK(e.constMask == 0x0Au);
		CHECK(e.noteCount == notes.size());
		const size_t recOff = (size_t)pf.offsets[0];
		fvc6::ParsedFileShardRecord rec;
		CHECK(fvc6::fileShardRecordFromDir(pf, bytes.data(), 0, rec));
		CHECK(rec.hybrid && rec.denseCount == notes.size());
		const size_t denseRel = (size_t)(rec.denseBody - bytes.data()) - recOff;
		fvc6::ParsedFileShardRecord drec;
		CHECK(fvc6::parseFileShardRecord(rec.denseBody, (size_t)rec.denseBytes, drec));
		CHECK(drec.meta.constMask == 0x0Au);
		const uint8_t* denseBodyAt = drec.body;
		const size_t denseHeaderLen = (size_t)(drec.body - rec.denseBody);
		const size_t hybridPrefixLen = (size_t)(rec.normalBody - bytes.data()) - recOff - 2u;
		const size_t hybridBodyRel = (size_t)(rec.body - bytes.data());
		const size_t hybridBodyBytes = (size_t)rec.bodyBytes;
		const uint8_t* ps = denseBodyAt + fvc6::constMetaBytes(drec.meta.constMask);
		const uint8_t* is = ps + drec.meta.posBytes + drec.meta.durBytes;
		const uint8_t* ls = is + drec.meta.idxBytes;
		int64_t firstDelta = 0;
		uint64_t gap = 0;
		CHECK(drec.meta.durBytes == 0);
		CHECK(fvc6::parseConstTickSingleRows(ps, drec.meta.posBytes, notes.size(), firstDelta, gap));
		CHECK(fvc6::isImplicitIdPlane(is, drec.meta.idxBytes));
		CHECK(fvc6::isImplicitIdPlane(ls, drec.meta.laneBytes));
		std::vector<fvc6::Note> got;
		StreamCollect col;
		col.out = &got;
		uint64_t outNotes = 0;
		uint32_t outShards = 0;
		CHECK(fvc6::decodeFileStream(bytes.data(), bytes.size(), collectVisit, &col,
			&outNotes, &outShards));
		CHECK(sameNotes(notes, got));
		CHECK(outNotes == notes.size() && outShards == 1);
		checkPoison(notes, bytes);
		CHECK(!fvc6::decodeFileStream(bytes.data(), bytes.size(), stopVisit, nullptr));

		// Malformed inner dense records with valid inner and outer checksums
		// must fail in both whole-file and streaming decode.
		auto refresh = [&](std::vector<uint8_t>& f) {
			uint8_t* drecAt = f.data() + recOff + denseRel;
			uint16_t inner = fvc6::crc16Update(0xFFFFu, drecAt, denseHeaderLen - 2u);
			inner = fvc6::crc16Update(inner, drecAt + denseHeaderLen, (size_t)drec.bodyBytes);
			drecAt[denseHeaderLen - 2u] = (uint8_t)(inner & 0xFFu);
			drecAt[denseHeaderLen - 1u] = (uint8_t)(inner >> 8);
			uint8_t* hrecAt = f.data() + recOff;
			uint16_t outer = fvc6::crc16Update(0xFFFFu, hrecAt, hybridPrefixLen);
			outer = fvc6::crc16Update(outer, f.data() + hybridBodyRel, hybridBodyBytes);
			hrecAt[hybridPrefixLen] = (uint8_t)(outer & 0xFFu);
			hrecAt[hybridPrefixLen + 1u] = (uint8_t)(outer >> 8);
			fvc6::FileHeader fh;
			std::memcpy(&fh, f.data(), sizeof(fh));
			fh.bodyHash = fvc6::fnv1a(f.data() + sizeof(fvc6::FileHeader),
				f.size() - sizeof(fvc6::FileHeader));
			std::memcpy(f.data(), &fh, sizeof(fh));
		};
		auto expectRejected = [&](std::vector<uint8_t> badBytes) {
			refresh(badBytes);
			fvc6::ParsedFile bp;
			CHECK(fvc6::parseFile(badBytes.data(), badBytes.size(), bp));
			std::vector<fvc6::Note> out;
			CHECK(!fvc6::decodeFile(badBytes.data(), badBytes.size(), out));
			std::vector<fvc6::Note> streamed;
			StreamCollect sc;
			sc.out = &streamed;
			CHECK(!fvc6::decodeFileStream(badBytes.data(), badBytes.size(), collectVisit, &sc));
		};
		{
			// Tick header row count becomes 2 (2 * rows > noteCount).
			const uint8_t* p = ps;
			const uint8_t* end = ps + drec.meta.posBytes;
			int64_t fd = 0;
			uint64_t rows = 0;
			CHECK(fvc6::getSVar(p, end, fd));
			CHECK(fvc6::getVar(p, end, rows));
			CHECK(p + 1 < end && p[0] == 0x83u);
			std::vector<uint8_t> bad = bytes;
			bad[(size_t)(p - bytes.data()) + 1] = 2;
			expectRejected(bad);
		}
		{
			// Implicit LZP index mismatch count overruns the bitstream.
			const uint8_t* p = is + 2;
			const uint8_t* end = is + drec.meta.idxBytes;
			uint64_t lag = 0, mis = 0;
			CHECK(fvc6::getVar(p, end, lag));
			const uint8_t* misAt = p;
			CHECK(fvc6::getVar(p, end, mis));
			std::vector<uint8_t> bad = bytes;
			bad[(size_t)(misAt - bytes.data())] = 0x7Fu;
			expectRejected(bad);
		}
		{
			// Implicit LZP lane mismatch count overruns the bitstream.
			const uint8_t* p = ls + 2;
			const uint8_t* end = ls + drec.meta.laneBytes;
			uint64_t lag = 0, mis = 0;
			CHECK(fvc6::getVar(p, end, lag));
			const uint8_t* misAt = p;
			CHECK(fvc6::getVar(p, end, mis));
			std::vector<uint8_t> bad = bytes;
			bad[(size_t)(misAt - bytes.data())] = 0x7Fu;
			expectRejected(bad);
		}
	}

	// General-decoder constant-field branches with a poisoned buffer:
	// constant lane with varying type, and constant type with two-note rows.
	{
		std::vector<fvc6::Note> notes;
		for (int i = 0; i < 600; ++i) {
			const double dur = (i < 300) ? 0.0 : 1.0 / 3.0;
			notes.push_back(fvc6::makeNote((double)i * 0.0007, dur,
				(uint32_t)(i % 4), (uint32_t)(i % 3), 0u));
		}
		std::vector<uint8_t> bytes;
		CHECK(fvc6::encodeFile(notes.data(), notes.size(), bytes));
		checkPoison(notes, bytes);
	}
	{
		std::vector<fvc6::Note> notes;
		for (int row = 0; row < 300; ++row) {
			const double pos = fvc6::posOfTick(100000000000LL + (int64_t)row * 1000000000LL);
			for (int k = 0; k < 2; ++k) {
				const int i = row * 2 + k;
				const double dur = (i < 200) ? 0.0 : 1.0 / 3.0;
				notes.push_back(fvc6::makeNote(pos, dur,
					(uint32_t)(i % 4), 9u, (uint32_t)(i % 2)));
			}
		}
		std::vector<uint8_t> bytes;
		CHECK(fvc6::encodeFile(notes.data(), notes.size(), bytes));
		checkPoison(notes, bytes);
	}

	// Chunked streaming: rolling Note buffer and flat SoA blocks.
	{
		std::vector<fvc6::Note> notes = makeChart(3000, 0.0007, true);
		std::vector<uint8_t> bytes;
		CHECK(fvc6::encodeFile(notes.data(), notes.size(), bytes, 2));
		fvc6::ParsedFile pf;
		CHECK(fvc6::parseFile(bytes.data(), bytes.size(), pf));
		const size_t chunk = 37;
		std::vector<fvc6::Note> got;
		ChunkCollect cc;
		cc.pf = &pf;
		cc.out = &got;
		uint64_t outNotes = 0;
		uint32_t outShards = 0;
		CHECK(fvc6::decodeFileStreamChunked(bytes.data(), bytes.size(), chunkCollectVisit, &cc,
			chunk, &outNotes, &outShards));
		CHECK(sameNotes(notes, got));
		CHECK(outNotes == notes.size() && outShards == pf.hdr.shardCount);
		CHECK(cc.nextShard == pf.hdr.shardCount && cc.chunks > pf.hdr.shardCount);
		CHECK(cc.maxChunk <= chunk && cc.fileSeen == notes.size());
		CHECK(!fvc6::decodeFileStreamChunked(bytes.data(), bytes.size(), chunkCollectVisit, &cc,
			0, nullptr, nullptr));
		CHECK(!fvc6::decodeFileStreamChunked(bytes.data(), bytes.size(), stopChunkVisit, nullptr,
			chunk, nullptr, nullptr));

		std::vector<fvc6::Note> soaGot;
		SoaChunkCollect sc;
		sc.out = &soaGot;
		uint64_t soaNotes = 0;
		uint32_t soaShards = 0;
		CHECK(fvc6::decodeFileStreamSoaChunked(bytes.data(), bytes.size(), soaChunkCollectVisit, &sc,
			chunk, true, &soaNotes, &soaShards));
		CHECK(sameNotes(notes, soaGot));
		CHECK(soaNotes == notes.size() && soaShards == pf.hdr.shardCount);
		CHECK(sc.fileSeen == notes.size() && sc.chunks > pf.hdr.shardCount && sc.maxChunk <= chunk);
		CHECK(sc.lastBlockBytes == sc.lastElemCount * 8u);
		CHECK(sc.totalBytes == sc.totalElems * 8u);
		CHECK(sc.lastElemCount >= sc.lastNoteCount && sc.lastNoteCount > 0);
		CHECK(sc.lastStartNote + sc.lastNoteCount <= notes.size());
		CHECK(sc.totalCommands > 0);
		CHECK(!sc.sawNeg);

		std::vector<fvc6::Note> noDurGot;
		SoaChunkCollect scNoDur;
		scNoDur.out = &noDurGot;
		scNoDur.includeDuration = false;
		CHECK(fvc6::decodeFileStreamSoaChunked(bytes.data(), bytes.size(), soaChunkCollectVisit, &scNoDur,
			chunk, false, nullptr, nullptr));
		CHECK(noDurGot.size() == notes.size());
		bool noDurOk = noDurGot.size() == notes.size();
		for (size_t k = 0; noDurOk && k < notes.size(); ++k) {
			if (fvc6::bitsOf(noDurGot[k].pos) != fvc6::bitsOf(notes[k].pos)
					|| noDurGot[k].dur != 0.0 || noDurGot[k].idx != notes[k].idx
					|| noDurGot[k].kindLo != notes[k].kindLo) noDurOk = false;
		}
		CHECK(noDurOk);

		std::vector<uint8_t> empty;
		CHECK(fvc6::encodeFile(nullptr, 0, empty));
		ChunkCollect ec;
		ec.pf = &pf;
		uint64_t eNotes = 1;
		uint32_t eShards = 1;
		CHECK(fvc6::decodeFileStreamChunked(empty.data(), empty.size(), chunkCollectVisit, &ec,
			chunk, &eNotes, &eShards));
		CHECK(eNotes == 0 && eShards == 0 && ec.chunks == 0);
		SoaChunkCollect esc;
		eNotes = 1;
		eShards = 1;
		CHECK(fvc6::decodeFileStreamSoaChunked(empty.data(), empty.size(), soaChunkCollectVisit, &esc,
			chunk, true, &eNotes, &eShards));
		CHECK(eNotes == 0 && eShards == 0 && esc.chunks == 0);
	}
	// Dense fused shard through the chunked range cursor.
	{
		std::vector<fvc6::Note> notes;
		notes.reserve(8000);
		for (int i = 0; i < 8000; ++i) {
			const int64_t tick = 250000000000LL + (int64_t)i * 100000000LL;
			const double dur = (i >= 3000 && i < 6000) ? 1.0 / 3.0 : 0.0;
			notes.push_back(fvc6::makeNote(fvc6::posOfTick(tick), dur,
				(uint32_t)(i % 4), 7u, (uint32_t)(i % 2)));
		}
		std::vector<uint8_t> bytes;
		CHECK(fvc6::encodeFile(notes.data(), notes.size(), bytes));
		fvc6::ParsedFile pf;
		CHECK(fvc6::parseFile(bytes.data(), bytes.size(), pf));
		CHECK(pf.hdr.shardCount == 1);
		std::vector<fvc6::Note> got;
		ChunkCollect cc;
		cc.pf = &pf;
		cc.out = &got;
		uint64_t outNotes = 0;
		uint32_t outShards = 0;
		CHECK(fvc6::decodeFileStreamChunked(bytes.data(), bytes.size(), chunkCollectVisit, &cc,
			127, &outNotes, &outShards));
		CHECK(sameNotes(notes, got));
		CHECK(cc.chunks > 1 && cc.maxChunk <= 127 && cc.fileSeen == notes.size());
		CHECK(outNotes == notes.size() && outShards == 1);
		std::vector<fvc6::Note> soaGot;
		SoaChunkCollect sc;
		sc.out = &soaGot;
		CHECK(fvc6::decodeFileStreamSoaChunked(bytes.data(), bytes.size(), soaChunkCollectVisit, &sc,
			127, true, nullptr, nullptr));
		CHECK(sameNotes(notes, soaGot));
	}
	// Variable-width fields, per-note duration flag, and negative positions.
	{
		std::vector<fvc6::Note> notes;
		notes.reserve(96);
		const uint32_t idxs[] = { 0u, 3u, 255u, 256u, 0xFFFFu, 0x10000u, 0xABCDEFu, 0xDEADBEEFu };
		const uint32_t types[] = { 0u, 1u, 255u, 256u, 65535u, 0xABCDEFu };
		for (int i = 0; i < 96; ++i) {
			const double pos = (double)(i - 20) * 0.125;
			const double dur = (i % 4 == 0) ? (1.0 / (double)(i + 3)) : 0.0;
			const uint32_t lane = (i % 7 == 0) ? 0u : (i == 95 ? 255u : (uint32_t)(i % 4));
			notes.push_back(fvc6::makeNote(pos, dur, idxs[i % 8], types[i % 6], lane));
		}
		std::vector<uint8_t> bytes;
		CHECK(fvc6::encodeFile(notes.data(), notes.size(), bytes));
		std::vector<fvc6::Note> got;
		SoaChunkCollect sc;
		sc.out = &got;
		CHECK(fvc6::decodeFileStreamSoaChunked(bytes.data(), bytes.size(), soaChunkCollectVisit, &sc,
			7, true, nullptr, nullptr));
		CHECK(sameNotes(notes, got));
		CHECK(sc.fileSeen == notes.size() && sc.chunks > 1);
		CHECK(sc.sawWideIdx && sc.sawWideType && sc.sawWideLane && sc.sawLane255);
		CHECK(sc.sawNeg);
	}
	// All-zero field values keep only the position stream; dense taps in one
	// 0.5 s shard use a range-encoded position block with no commands.
	{
		std::vector<fvc6::Note> notes;
		for (int i = 0; i < 64; ++i)
			notes.push_back(fvc6::makeNote((double)i * 0.0005, 0.0, 0u, 0u, 0u));
		std::vector<uint8_t> bytes;
		CHECK(fvc6::encodeFile(notes.data(), notes.size(), bytes));
		std::vector<fvc6::Note> got;
		SoaChunkCollect sc;
		sc.out = &got;
		CHECK(fvc6::decodeFileStreamSoaChunked(bytes.data(), bytes.size(), soaChunkCollectVisit, &sc,
			64, true, nullptr, nullptr));
		CHECK(sameNotes(notes, got));
		CHECK(sc.lastCommands == 0u);
		CHECK(sc.lastElemCount < sc.lastNoteCount);
		CHECK(sc.lastBlockBytes == sc.lastElemCount * 8u);
	}
	// One flat array, no header, exact slab layout:
	// LANEINC TYPEINC INDXINC POS POS DURATION POS POS INDXINC POS DURATION POS
	// TYPEINC POS. Positions and durations are raw; command mask bits mark
	// which following notes own a duration slot.
	{
		std::vector<fvc6::Note> notes;
		notes.push_back(fvc6::makeNote(0.0, 0.0, 1u, 1u, 1u));
		notes.push_back(fvc6::makeNote(1.0, 0.5, 1u, 1u, 1u));
		notes.push_back(fvc6::makeNote(2.0, 0.0, 1u, 1u, 1u));
		notes.push_back(fvc6::makeNote(3.0, 0.0, 1u, 1u, 1u));
		notes.push_back(fvc6::makeNote(4.0, 0.25, 2u, 1u, 1u));
		notes.push_back(fvc6::makeNote(5.0, 0.0, 2u, 1u, 1u));
		notes.push_back(fvc6::makeNote(6.0, 0.0, 2u, 2u, 1u));
		fvc6::SoaBlock sb;
		CHECK(sb.buildFromNotes(notes.data(), notes.size(), 123, true));
		CHECK(sb.startNote == 123u && sb.noteCount == notes.size());
		CHECK(sb.elemCount() == 14u && sb.blockBytes() == 112u);
		const double* d = sb.flatDoubles();
		CHECK(d != nullptr);
		if (!d) return;
		CHECK(noteSoaCmdKind(d[0]) == kNoteSoaCmdLaneInc);
		CHECK(noteSoaSigned32((uint32_t)noteSoaBits(d[0])) == 1);
		CHECK(noteSoaCmdMask(d[0]) == 0u);
		CHECK(noteSoaCmdKind(d[1]) == kNoteSoaCmdTypeInc);
		CHECK(noteSoaSigned32((uint32_t)noteSoaBits(d[1])) == 1);
		CHECK(noteSoaCmdMask(d[1]) == 0u);
		CHECK(noteSoaCmdKind(d[2]) == kNoteSoaCmdIndexInc);
		CHECK(noteSoaSigned32((uint32_t)noteSoaBits(d[2])) == 1);
		CHECK(noteSoaCmdMask(d[2]) == 2u);
		CHECK(fvc6::bitsOf(d[3]) == fvc6::bitsOf(0.0));
		CHECK(fvc6::bitsOf(d[4]) == fvc6::bitsOf(1.0));
		CHECK(fvc6::bitsOf(d[5]) == fvc6::bitsOf(0.5));
		CHECK(fvc6::bitsOf(d[6]) == fvc6::bitsOf(2.0));
		CHECK(fvc6::bitsOf(d[7]) == fvc6::bitsOf(3.0));
		CHECK(noteSoaCmdKind(d[8]) == kNoteSoaCmdIndexInc);
		CHECK(noteSoaSigned32((uint32_t)noteSoaBits(d[8])) == 1);
		CHECK(noteSoaCmdMask(d[8]) == 1u);
		CHECK(fvc6::bitsOf(d[9]) == fvc6::bitsOf(4.0));
		CHECK(fvc6::bitsOf(d[10]) == fvc6::bitsOf(0.25));
		CHECK(fvc6::bitsOf(d[11]) == fvc6::bitsOf(5.0));
		CHECK(noteSoaCmdKind(d[12]) == kNoteSoaCmdTypeInc);
		CHECK(noteSoaSigned32((uint32_t)noteSoaBits(d[12])) == 1);
		CHECK(noteSoaCmdMask(d[12]) == 0u);
		CHECK(fvc6::bitsOf(d[13]) == fvc6::bitsOf(6.0));
		NoteSoaReader rd;
		rd.reset(d, sb.elemCount());
		for (size_t k = 0; k < notes.size(); ++k) {
			NoteSoaNote q;
			CHECK(rd.next(q));
			CHECK(fvc6::bitsOf(q.pos) == fvc6::bitsOf(notes[k].pos));
			CHECK(fvc6::bitsOf(q.dur) == fvc6::bitsOf(notes[k].dur));
			CHECK(q.idx == notes[k].idx && q.type == ((uint32_t)(notes[k].kindLo >> 8) & 0xFFFFFFu)
				&& q.lane == (notes[k].kindLo & 0xFFu));
		}
		CHECK(rd.ok && rd.at == sb.elemCount() && rd.commands == 5u && rd.masks == 0u);
	}
	// Negative positions and -0.0 keep their exact bits as raw positions.
	{
		std::vector<fvc6::Note> notes;
		notes.push_back(fvc6::makeNote(-0.0, 0.0, 3u, 2u, 1u));
		notes.push_back(fvc6::makeNote(-0.0, 0.5, 7u, 0u, 0u));
		fvc6::SoaBlock sb;
		CHECK(sb.buildFromNotes(notes.data(), notes.size(), 123, true));
		CHECK(sb.startNote == 123u && sb.noteCount == 2u);
		CHECK(sb.elemCount() == 9u && sb.blockBytes() == 72u);
		const double* d = sb.flatDoubles();
		CHECK(d != nullptr);
		if (!d) return;
		CHECK(noteSoaCmdKind(d[0]) == kNoteSoaCmdLaneInc);
		CHECK(noteSoaSigned32((uint32_t)noteSoaBits(d[0])) == 1);
		CHECK(noteSoaCmdKind(d[1]) == kNoteSoaCmdTypeInc);
		CHECK(noteSoaSigned32((uint32_t)noteSoaBits(d[1])) == 2);
		CHECK(noteSoaCmdKind(d[2]) == kNoteSoaCmdIndexInc);
		CHECK(noteSoaSigned32((uint32_t)noteSoaBits(d[2])) == 3);
		CHECK(noteSoaCmdMask(d[2]) == 0u);
		CHECK(fvc6::bitsOf(d[3]) == fvc6::bitsOf(-0.0));
		CHECK(noteSoaCmdKind(d[4]) == kNoteSoaCmdLaneInc);
		CHECK(noteSoaSigned32((uint32_t)noteSoaBits(d[4])) == -1);
		CHECK(noteSoaCmdKind(d[5]) == kNoteSoaCmdTypeInc);
		CHECK(noteSoaSigned32((uint32_t)noteSoaBits(d[5])) == -2);
		CHECK(noteSoaCmdKind(d[6]) == kNoteSoaCmdIndexInc);
		CHECK(noteSoaSigned32((uint32_t)noteSoaBits(d[6])) == 4);
		CHECK(noteSoaCmdMask(d[6]) == 1u);
		CHECK(fvc6::bitsOf(d[7]) == fvc6::bitsOf(-0.0));
		CHECK(fvc6::bitsOf(d[8]) == fvc6::bitsOf(0.5));
		NoteSoaReader rd;
		rd.reset(d, sb.elemCount());
		NoteSoaNote q;
		CHECK(rd.next(q));
		CHECK(fvc6::bitsOf(q.pos) == fvc6::bitsOf(notes[0].pos));
		CHECK(fvc6::bitsOf(q.dur) == fvc6::bitsOf(notes[0].dur));
		CHECK(q.idx == 3u && q.type == 2u && q.lane == 1u);
		CHECK(rd.next(q));
		CHECK(fvc6::bitsOf(q.pos) == fvc6::bitsOf(notes[1].pos));
		CHECK(fvc6::bitsOf(q.dur) == fvc6::bitsOf(notes[1].dur));
		CHECK(q.idx == 7u && q.type == 0u && q.lane == 0u);
		CHECK(rd.ok && rd.at == sb.elemCount() && rd.commands == 6u && rd.masks == 0u);
	}
	// Long unchanged field runs use a RANGE block for positions and durations.
	{
		std::vector<fvc6::Note> notes;
		for (int i = 0; i < 40; ++i) {
			const double dur = (i == 20 || i == 37) ? 0.25 : 0.0;
			notes.push_back(fvc6::makeNote((double)i * 0.5, dur, 0u, 0u, 0u));
		}
		fvc6::SoaBlock sb;
		CHECK(sb.buildFromNotes(notes.data(), notes.size(), 0, true));
		CHECK(sb.elemCount() < notes.size() && sb.elemCount() < 44u);
		const double* d = sb.flatDoubles();
		CHECK(d != nullptr);
		if (!d) return;
		CHECK(noteSoaCmdKind(d[0]) == kNoteSoaCmdRange);
		CHECK(noteSoaRangeCountBits(noteSoaBits(d[0])) == 40u);
		CHECK(noteSoaRangeSlotsBits(noteSoaBits(d[0])) >= 1u);
		CHECK((noteSoaRangeFlagsBits(noteSoaBits(d[0])) & 1u) != 0u);
		CHECK((noteSoaRangeFlagsBits(noteSoaBits(d[0])) & 2u) != 0u);
		NoteSoaReader rd;
		rd.reset(d, sb.elemCount());
		for (size_t k = 0; k < notes.size(); ++k) {
			NoteSoaNote q;
			CHECK(rd.next(q));
			CHECK(fvc6::bitsOf(q.pos) == fvc6::bitsOf(notes[k].pos));
			CHECK(fvc6::bitsOf(q.dur) == fvc6::bitsOf(notes[k].dur));
		}
		CHECK(rd.ok && rd.at == sb.elemCount() && rd.commands == 0u && rd.masks == 0u);
		CHECK(rd.ranges == 1u);
		CHECK(sb.buildFromNotes(notes.data(), notes.size(), 0, false));
		CHECK(sb.elemCount() < 40u);
		d = sb.flatDoubles();
		CHECK(d != nullptr);
		if (!d) return;
		CHECK(noteSoaCmdKind(d[0]) == kNoteSoaCmdRange);
		CHECK((noteSoaRangeFlagsBits(noteSoaBits(d[0])) & 1u) == 0u);
		rd.reset(d, sb.elemCount());
		for (size_t k = 0; k < notes.size(); ++k) {
			NoteSoaNote q;
			CHECK(rd.next(q));
			CHECK(fvc6::bitsOf(q.pos) == fvc6::bitsOf(notes[k].pos));
			CHECK(q.dur == 0.0);
		}
		CHECK(rd.ok && rd.at == sb.elemCount() && rd.commands == 0u && rd.masks == 0u);
		CHECK(rd.ranges == 1u);
	}
	// Incompressible values still use the raw layout and refresh DURMASK.
	{
		std::vector<fvc6::Note> notes;
		uint64_t x = 0x243F6A8885A308D3ull;
		for (int i = 0; i < 40; ++i) {
			x = x * 6364136223846793005ull + 1442695040888963407ull;
			uint64_t b = 0x3FF0000000000000ull | (x >> 12u);
			double p = 0.0;
			std::memcpy(&p, &b, 8);
			const double dur = (i == 20 || i == 37) ? 0.25 : 0.0;
			notes.push_back(fvc6::makeNote(p, dur, 0u, 0u, 0u));
		}
		fvc6::SoaBlock sb;
		CHECK(sb.buildFromNotes(notes.data(), notes.size(), 0, true));
		CHECK(sb.elemCount() == 44u && sb.blockBytes() == 352u);
		const double* d = sb.flatDoubles();
		CHECK(d != nullptr);
		if (!d) return;
		CHECK(noteSoaCmdKind(d[20]) == kNoteSoaCmdDurMask);
		CHECK(noteSoaCmdMask(d[20]) == 1u);
		CHECK(noteSoaCmdKind(d[39]) == kNoteSoaCmdDurMask);
		CHECK(noteSoaCmdMask(d[39]) == 1u);
		NoteSoaReader rd;
		rd.reset(d, sb.elemCount());
		for (size_t k = 0; k < notes.size(); ++k) {
			NoteSoaNote q;
			CHECK(rd.next(q));
			CHECK(fvc6::bitsOf(q.pos) == fvc6::bitsOf(notes[k].pos));
			CHECK(fvc6::bitsOf(q.dur) == fvc6::bitsOf(notes[k].dur));
		}
		CHECK(rd.ok && rd.at == sb.elemCount() && rd.commands == 0u && rd.masks == 2u);
		CHECK(rd.ranges == 0u);
	}
	// Non-contiguous fields group into whole slabs: both positions for index 0
	// come together, then both positions for index 1, and the reader merges
	// them back into chart order.
	{
		std::vector<fvc6::Note> notes;
		notes.push_back(fvc6::makeNote(0.0, 0.0, 0u, 0u, 0u));
		notes.push_back(fvc6::makeNote(1.0, 0.0, 1u, 0u, 0u));
		notes.push_back(fvc6::makeNote(2.0, 0.0, 0u, 0u, 0u));
		notes.push_back(fvc6::makeNote(3.0, 0.0, 1u, 0u, 0u));
		fvc6::SoaBlock sb;
		CHECK(sb.buildFromNotes(notes.data(), notes.size(), 0, true));
		CHECK(sb.elemCount() == 5u);
		const double* d = sb.flatDoubles();
		CHECK(d != nullptr);
		if (!d) return;
		CHECK(fvc6::bitsOf(d[0]) == fvc6::bitsOf(0.0));
		CHECK(fvc6::bitsOf(d[1]) == fvc6::bitsOf(2.0));
		CHECK(noteSoaCmdKind(d[2]) == kNoteSoaCmdIndexInc);
		CHECK(noteSoaSigned32((uint32_t)noteSoaBits(d[2])) == 1);
		CHECK(noteSoaCmdMask(d[2]) == 0u);
		CHECK(fvc6::bitsOf(d[3]) == fvc6::bitsOf(1.0));
		CHECK(fvc6::bitsOf(d[4]) == fvc6::bitsOf(3.0));
		NoteSoaReader rd;
		rd.reset(d, sb.elemCount());
		for (size_t k = 0; k < notes.size(); ++k) {
			NoteSoaNote q;
			CHECK(rd.next(q));
			CHECK(fvc6::bitsOf(q.pos) == fvc6::bitsOf(notes[k].pos));
			CHECK(q.idx == notes[k].idx);
		}
		CHECK(rd.ok && rd.at == sb.elemCount() && rd.commands == 1u && rd.masks == 0u);
	}
	// Typical column-ordered ties work even when the first slab seen is not
	// the lowest index: the sorted (lane,type,index) slab order reproduces
	// chart order at equal positions.
	{
		std::vector<fvc6::Note> notes;
		notes.push_back(fvc6::makeNote(0.0, 0.0, 2u, 0u, 0u));
		notes.push_back(fvc6::makeNote(1.0, 0.0, 1u, 0u, 0u));
		notes.push_back(fvc6::makeNote(2.0, 0.0, 1u, 0u, 0u));
		notes.push_back(fvc6::makeNote(2.0, 0.0, 2u, 0u, 0u));
		fvc6::SoaBlock sb;
		CHECK(sb.buildFromNotes(notes.data(), notes.size(), 0, true));
		CHECK(sb.elemCount() == 6u);
		const double* d = sb.flatDoubles();
		CHECK(d != nullptr);
		if (!d) return;
		CHECK(noteSoaCmdKind(d[0]) == kNoteSoaCmdIndexInc);
		CHECK(noteSoaSigned32((uint32_t)noteSoaBits(d[0])) == 1);
		CHECK(fvc6::bitsOf(d[1]) == fvc6::bitsOf(1.0));
		CHECK(fvc6::bitsOf(d[2]) == fvc6::bitsOf(2.0));
		CHECK(noteSoaCmdKind(d[3]) == kNoteSoaCmdIndexInc);
		CHECK(noteSoaSigned32((uint32_t)noteSoaBits(d[3])) == 1);
		CHECK(fvc6::bitsOf(d[4]) == fvc6::bitsOf(0.0));
		CHECK(fvc6::bitsOf(d[5]) == fvc6::bitsOf(2.0));
		NoteSoaReader rd;
		rd.reset(d, sb.elemCount());
		for (size_t k = 0; k < notes.size(); ++k) {
			NoteSoaNote q;
			CHECK(rd.next(q));
			CHECK(fvc6::bitsOf(q.pos) == fvc6::bitsOf(notes[k].pos));
			CHECK(q.idx == notes[k].idx);
		}
		CHECK(rd.ok && rd.at == sb.elemCount() && rd.commands == 2u && rd.masks == 0u);
	}
	// Unsorted unique-key input cannot merge into chart order; it falls back
	// to the inline stream with an ORDER marker and keeps exact input order.
	{
		std::vector<fvc6::Note> notes;
		notes.push_back(fvc6::makeNote(1.0, 0.0, 1u, 0u, 0u));
		notes.push_back(fvc6::makeNote(0.0, 0.0, 2u, 0u, 0u));
		fvc6::SoaBlock sb;
		CHECK(sb.buildFromNotes(notes.data(), notes.size(), 0, true));
		CHECK(sb.elemCount() == 5u);
		const double* d = sb.flatDoubles();
		CHECK(d != nullptr);
		if (!d) return;
		CHECK(noteSoaCmdKind(d[0]) == kNoteSoaCmdOrder);
		CHECK(noteSoaCmdKind(d[1]) == kNoteSoaCmdIndexInc);
		CHECK(fvc6::bitsOf(d[2]) == fvc6::bitsOf(1.0));
		CHECK(noteSoaCmdKind(d[3]) == kNoteSoaCmdIndexInc);
		CHECK(fvc6::bitsOf(d[4]) == fvc6::bitsOf(0.0));
		NoteSoaReader rd;
		rd.reset(d, sb.elemCount());
		for (size_t k = 0; k < notes.size(); ++k) {
			NoteSoaNote q;
			CHECK(rd.next(q));
			CHECK(fvc6::bitsOf(q.pos) == fvc6::bitsOf(notes[k].pos));
			CHECK(q.idx == notes[k].idx);
		}
		CHECK(rd.ok && rd.at == sb.elemCount() && rd.commands == 2u && rd.masks == 0u);
	}
}

static std::vector<uint8_t> markovSyms(size_t n) {
	std::vector<uint8_t> s;
	s.reserve(n);
	uint32_t seed = 0x1234567u;
	uint8_t x = 0;
	for (size_t i = 0; i < n; ++i) {
		s.push_back(x);
		seed = seed * 1664525u + 1013904223u;
		const uint32_t r = (seed >> 24) % 10u;
		switch (x) {
		case 0: x = (r < 8u) ? 1u : 2u; break;
		case 1: x = (r < 7u) ? 3u : 0u; break;
		case 2: x = (r < 6u) ? 0u : 3u; break;
		default: x = (r < 5u) ? 2u : 1u; break;
		}
	}
	return s;
}

static std::vector<double> streamElemsFromChunk(const std::vector<uint8_t>& chunk) {
	std::vector<double> elems;
	if (chunk.empty() || (chunk.size() % 8u) != 0u) return elems;
	const uint64_t slots = chunk.size() / 8u;
	std::vector<uint64_t> raw(1u + (size_t)slots, 0u);
	raw[0] = kNoteSoaTagStream | slots;
	std::memcpy(raw.data() + 1u, chunk.data(), chunk.size());
	elems.resize(raw.size());
	for (size_t i = 0; i < raw.size(); ++i) elems[i] = noteSoaDouble(raw[i]);
	return elems;
}

static void testOrder1RansAndStreamCompat() {
	const std::vector<uint8_t> syms = markovSyms(2400);
	const uint32_t n = (uint32_t)syms.size();

	// Direct static order-1 payload round trip.
	std::vector<uint8_t> payload;
	CHECK(fvc6::soaOrder1RansEncode(syms.data(), n, 4u, payload));
	CHECK(!payload.empty());
	{
		NoteSoaOrder1RansDecoder dec;
		const uint8_t* p = payload.data();
		const uint8_t* const end = p + payload.size();
		CHECK(dec.begin(p, end, 4u, n));
		CHECK(p == end);
		for (uint32_t i = 0; i < n; ++i) {
			uint32_t sym = 0;
			CHECK(dec.next(sym));
			CHECK(sym == syms[i]);
		}
		CHECK(dec.done());
	}
	// Malformed headers: out-of-range first symbol, bad frequency sum, zero
	// delta, short stream and bad initial state.
	{
		NoteSoaOrder1RansDecoder dec;
		const uint8_t badFirst[] = { 4u };
		const uint8_t* p = badFirst;
		CHECK(!dec.begin(p, badFirst + 1, 4u, 2u));
		const uint8_t badSum[] = { 0u, 1u, 1u, 63u };
		p = badSum;
		CHECK(!dec.begin(p, badSum + sizeof(badSum), 4u, 2u));
		const uint8_t badDelta[] = { 0u, 2u, 1u, 32u, 0u, 32u };
		p = badDelta;
		CHECK(!dec.begin(p, badDelta + sizeof(badDelta), 4u, 2u));
		const uint8_t badLen[] = { 0u, 1u, 1u, 64u, 0u, 0u, 0u, 3u, 0u, 0u, 0u };
		p = badLen;
		CHECK(!dec.begin(p, badLen + sizeof(badLen), 4u, 2u));
		const uint8_t badState[] = { 0u, 1u, 1u, 64u, 0u, 0u, 0u, 4u, 0u, 0u, 0u, 0u };
		p = badState;
		CHECK(!dec.begin(p, badState + sizeof(badState), 4u, 2u));
		std::vector<uint8_t> extra = payload;
		extra.push_back(0u);
		const uint8_t* q = extra.data();
		const uint8_t* const qe = q + extra.size();
		CHECK(dec.begin(q, qe, 4u, n));
		for (uint32_t i = 0; i < n; ++i) {
			uint32_t sym = 0;
			CHECK(dec.next(sym));
		}
		CHECK(q + 1 == qe);
		std::vector<uint8_t> trunc = payload;
		trunc.pop_back();
		const uint8_t* t = trunc.data();
		const uint8_t* const te = t + trunc.size();
		bool ok = dec.begin(t, te, 4u, n);
		if (ok) {
			for (uint32_t i = 0; i < n; ++i) {
				uint32_t sym = 0;
				if (!dec.next(sym)) { ok = false; break; }
			}
		}
		CHECK(!ok);
	}

	// U32 channel picks order-1 mode 4 and both decoders restore the values.
	{
		std::vector<uint32_t> vals(n);
		for (uint32_t i = 0; i < n; ++i) vals[i] = 100u * (uint32_t)(syms[i] + 1u);
		fvc6::SoaStreamScratch S;
		std::vector<uint8_t> chan;
		CHECK(fvc6::soaStreamAppendU32Channel(chan, vals.data(), n, S));
		CHECK(chan.size() > 2u && chan[0] == 4u);
		std::vector<uint32_t> got(n, 0u);
		const uint8_t* p = chan.data();
		const uint8_t* const end = p + chan.size();
		CHECK(noteSoaDecodeU32Channel(p, end, n, got.data()));
		CHECK(got == vals);
		NoteSoaStreamU32Decoder lazy;
		p = chan.data();
		CHECK(lazy.init(p, end, n));
		for (uint32_t i = 0; i < n; ++i) {
			uint32_t v = 0u;
			CHECK(lazy.next(v));
			CHECK(v == vals[i]);
		}
		CHECK(!lazy.bad);
		std::vector<uint8_t> bad = chan;
		bad.pop_back();
		p = bad.data();
		CHECK(!noteSoaDecodeU32Channel(p, bad.data() + bad.size(), n, got.data()));
	}

	// U64 channel also uses mode 4.
	{
		std::vector<uint64_t> vals(n);
		for (uint32_t i = 0; i < n; ++i)
			vals[i] = ((uint64_t)(syms[i] + 1u) * 0x100000001ull);
		fvc6::SoaStreamScratch S;
		std::vector<uint8_t> chan;
		CHECK(fvc6::soaStreamAppendU64Channel(chan, vals.data(), n, S));
		CHECK(chan.size() > 2u && chan[0] == 4u);
		std::vector<uint64_t> got(n, 0u);
		const uint8_t* p = chan.data();
		const uint8_t* const end = p + chan.size();
		CHECK(noteSoaDecodeU64Channel(p, end, n, got.data()));
		CHECK(got == vals);
		NoteSoaStreamU64Decoder lazy;
		p = chan.data();
		CHECK(lazy.init(p, end, n));
		for (uint32_t i = 0; i < n; ++i) {
			uint64_t v = 0u;
			CHECK(lazy.next(v));
			CHECK(v == vals[i]);
		}
		CHECK(!lazy.bad);
	}

	// Position stream uses the K + 256 order-1 marker, flags bit 5 stays clear,
	// and the lazy stream reader restores every note.
	{
		const double durZero = 0.0;
		std::vector<double> pos(n, 0.0), dur(n, durZero);
		std::vector<uint64_t> keys(n, 0ull);
		int64_t tick = 1000000;
		pos[0] = noteSoaPosOfTick(tick);
		for (uint32_t i = 1; i < n; ++i) {
			tick += (int64_t)syms[i - 1u] + 1;
			pos[i] = noteSoaPosOfTick(tick);
		}
		std::vector<uint8_t> chunk;
		CHECK(fvc6::soaEncodeStreamChunk(pos.data(), dur.data(), keys.data(), n, false, chunk));
		CHECK(!chunk.empty() && (chunk.size() % 8u) == 0u);
		CHECK((chunk[0] & 1u) != 0u);
		CHECK((chunk[0] & 32u) == 0u);
		const uint8_t* p = chunk.data() + 1u;
		const uint8_t* const end = chunk.data() + chunk.size();
		uint64_t cntv = 0;
		CHECK(fvc6::getVar(p, end, cntv) && cntv == n);
		int64_t firstTick = 0;
		CHECK(fvc6::getSVar(p, end, firstTick));
		const uint8_t* kvAt = p;
		uint64_t kv = 0;
		CHECK(fvc6::getVar(p, end, kv));
		CHECK(kv == 256u + 4u);
		const size_t markerOff = (size_t)(kvAt - chunk.data());
		if ((chunk[0] & 8u) != 0u) {
			uint64_t unit = 0;
			CHECK(fvc6::getVar(p, end, unit) && unit > 0u);
		}
		for (uint32_t s = 0; s < 4u; ++s) {
			uint64_t palv = 0;
			CHECK(fvc6::getVar(p, end, palv));
		}
		const size_t payloadOff = (size_t)(p - chunk.data());
		const std::vector<double> elems = streamElemsFromChunk(chunk);
		CHECK(elems.size() > 1u);
		NoteSoaReader rd;
		rd.reset(elems.data(), elems.size());
		for (uint32_t i = 0; i < n; ++i) {
			NoteSoaNote q{};
			CHECK(rd.next(q));
			CHECK(fvc6::bitsOf(q.pos) == fvc6::bitsOf(pos[i]));
			CHECK(q.dur == 0.0 && q.idx == 0u && q.type == 0u && q.lane == 0u);
		}
		CHECK(rd.ok && rd.at == elems.size());

		// Eager decodeStream order-1 marker path (leading ORDER slot skips the
		// lazy stream fast path).
		{
			const uint64_t slots = (uint64_t)(chunk.size() / 8u);
			std::vector<uint64_t> raw(2u + (size_t)slots, 0u);
			raw[0] = kNoteSoaTagOrder;
			raw[1] = kNoteSoaTagStream | slots;
			std::memcpy(raw.data() + 2u, chunk.data(), chunk.size());
			std::vector<double> eager(raw.size());
			for (size_t i = 0; i < raw.size(); ++i) eager[i] = noteSoaDouble(raw[i]);
			NoteSoaReader erd;
			erd.reset(eager.data(), eager.size());
			CHECK(erd.ok);
			for (uint32_t i = 0; i < n; ++i) {
				NoteSoaNote q{};
				CHECK(erd.next(q));
				CHECK(fvc6::bitsOf(q.pos) == fvc6::bitsOf(pos[i]));
			}
			CHECK(erd.ok && erd.at == eager.size());
		}

		// Malformed K + 256 marker and malformed order-1 payload must fail.
		{
			std::vector<uint8_t> badChunk = chunk;
			badChunk[markerOff] = 0x81u;
			badChunk[markerOff + 1u] = 0x02u;
			std::vector<double> be = streamElemsFromChunk(badChunk);
			NoteSoaReader brd;
			brd.reset(be.data(), be.size());
			bool ok = brd.ok;
			for (uint32_t i = 0; ok && i < n; ++i) {
				NoteSoaNote q{};
				if (!brd.next(q)) ok = false;
			}
			CHECK(!ok);
			badChunk = chunk;
			badChunk[payloadOff] = 4u;
			be = streamElemsFromChunk(badChunk);
			brd.reset(be.data(), be.size());
			ok = brd.ok;
			for (uint32_t i = 0; ok && i < n; ++i) {
				NoteSoaNote q{};
				if (!brd.next(q)) ok = false;
			}
			CHECK(!ok);
		}
	}

	// Legacy adaptive order-1 arithmetic channel (mode 3) still decodes.
	{
		const uint32_t patN = 1200u;
		const std::vector<uint8_t> pat = markovSyms(patN);
		std::vector<uint8_t> lz;
		CHECK(fvc6::soaStreamAdaptiveEncode(pat.data(), patN, 4u, lz));
		std::vector<uint8_t> oldChan;
		oldChan.push_back(3u);
		fvc6::putVar(oldChan, 4u);
		fvc6::putVar(oldChan, 10u);
		for (int i = 0; i < 3; ++i) fvc6::putVar(oldChan, 10u);
		fvc6::putVar(oldChan, (uint64_t)lz.size());
		oldChan.insert(oldChan.end(), lz.begin(), lz.end());
		std::vector<uint32_t> expect(patN), got(patN, 0u);
		for (uint32_t i = 0; i < patN; ++i) expect[i] = 10u * (uint32_t)(pat[i] + 1u);
		const uint8_t* p = oldChan.data();
		const uint8_t* const end = p + oldChan.size();
		CHECK(noteSoaDecodeU32Channel(p, end, patN, got.data()));
		CHECK(p == end && got == expect);
		NoteSoaStreamU32Decoder lazy;
		p = oldChan.data();
		CHECK(lazy.init(p, end, patN));
		for (uint32_t i = 0; i < patN; ++i) {
			uint32_t v = 0u;
			CHECK(lazy.next(v));
			CHECK(v == expect[i]);
		}
		CHECK(!lazy.bad);
		// The same legacy mode 3 layout also decodes as a U64 channel.
		std::vector<uint64_t> expect64(patN), got64(patN, 0ull);
		for (uint32_t i = 0; i < patN; ++i) expect64[i] = 10ull * (uint64_t)(pat[i] + 1u);
		p = oldChan.data();
		const uint8_t* const end64 = p + oldChan.size();
		CHECK(noteSoaDecodeU64Channel(p, end64, patN, got64.data()));
		CHECK(p == end64 && got64 == expect64);
		NoteSoaStreamU64Decoder lazy64;
		p = oldChan.data();
		CHECK(lazy64.init(p, end64, patN));
		for (uint32_t i = 0; i < patN; ++i) {
			uint64_t v = 0ull;
			CHECK(lazy64.next(v));
			CHECK(v == expect64[i]);
		}
		CHECK(!lazy64.bad);
	}

	// Legacy adaptive position stream (flag bit 5) still decodes.
	{
		const uint32_t patN = 1200u;
		const std::vector<uint8_t> pat = markovSyms(patN);
		std::vector<uint8_t> lz;
		CHECK(fvc6::soaStreamAdaptiveEncode(pat.data(), patN, 4u, lz));
		std::vector<uint8_t> chunk;
		chunk.push_back((uint8_t)(1u | 8u | 32u));
		fvc6::putVar(chunk, patN);
		fvc6::putSVar(chunk, 1000000);
		fvc6::putVar(chunk, 4u);
		fvc6::putVar(chunk, 1u);
		fvc6::putVar(chunk, 1u);
		for (int i = 0; i < 3; ++i) fvc6::putVar(chunk, 1u);
		fvc6::putVar(chunk, (uint64_t)lz.size());
		chunk.insert(chunk.end(), lz.begin(), lz.end());
		for (int i = 0; i < 3; ++i) { chunk.push_back(0u); chunk.push_back(0u); }
		while ((chunk.size() % 8u) != 0u) chunk.push_back(0u);
		const std::vector<double> elems = streamElemsFromChunk(chunk);
		CHECK(elems.size() > 1u);
		NoteSoaReader rd;
		rd.reset(elems.data(), elems.size());
		int64_t tick = 1000000;
		for (uint32_t i = 0; i < patN; ++i) {
			if (i > 0u) tick += (int64_t)pat[i - 1u] + 1;
			NoteSoaNote q{};
			CHECK(rd.next(q));
			CHECK(fvc6::bitsOf(q.pos) == fvc6::bitsOf(noteSoaPosOfTick(tick)));
		}
		CHECK(rd.ok && rd.at == elems.size());
	}

	// Palette plane picks order-1 rANS (0x68) for Markov data and round-trips.
	{
		std::vector<uint32_t> vals(n);
		for (uint32_t i = 0; i < n; ++i) vals[i] = (uint32_t)syms[i];
		std::vector<uint8_t> plane;
		fvc6::encodePlane(vals.data(), vals.size(), 0, plane);
		CHECK(plane.size() > 2u && plane[0] == fvc6::kPlaneRansMode);
		std::vector<uint32_t> out;
		CHECK(decodeIndexPlane(plane, vals.size(), out));
		CHECK(out == vals);
		CHECK(fvc6::isImplicitIdPlane(plane.data(), plane.size()));
		std::vector<uint8_t> ids(n, 0xFFu);
		CHECK(fvc6::decodeRansImplicitIds(plane.data(), plane.size(), n, ids.data()));
		CHECK(ids == syms);
		// Malformed 0x68 planes are rejected by both fused decoders.
		{
			std::vector<uint8_t> bad = plane;
			bad.push_back(0u);
			std::vector<uint8_t> badIds(n, 0xFFu);
			CHECK(!fvc6::decodeRansImplicitIds(bad.data(), bad.size(), n, badIds.data()));
			fvc6::InlineLzpCursor cur;
			CHECK(!cur.init(bad.data(), bad.size(), n));
			bad = plane;
			bad.pop_back();
			CHECK(!fvc6::decodeRansImplicitIds(bad.data(), bad.size(), n, badIds.data()));
			CHECK(!cur.init(bad.data(), bad.size(), n));
			bad = plane;
			bad[5] = 4u; // identity palette changed at entry 3
			CHECK(!fvc6::isImplicitIdPlane(bad.data(), bad.size()));
			CHECK(!fvc6::decodeRansImplicitIds(bad.data(), bad.size(), n, badIds.data()));
			CHECK(!cur.init(bad.data(), bad.size(), n));
			bad = plane;
			bad.back() ^= 0xFFu; // corrupt final rANS stream byte
			CHECK(!fvc6::decodeRansImplicitIds(bad.data(), bad.size(), n, badIds.data()));
			fvc6::InlineLzpCursor badCur;
			bool badFinish = !badCur.init(bad.data(), bad.size(), n);
			if (!badFinish) {
				std::vector<uint8_t> badOut(n, 0u);
				badFinish = !badCur.readBlock(badOut.data(), n) || !badCur.finish();
			}
			CHECK(badFinish);
		}
		// A non-implicit palette is generic-only: the fused helper rejects it.
		std::vector<uint8_t> mappedPlane;
		mappedPlane.push_back(fvc6::kPlaneRansMode);
		fvc6::putVar(mappedPlane, 4u);
		for (uint32_t d = 10u; d < 14u; ++d) fvc6::putVar(mappedPlane, d);
		mappedPlane.insert(mappedPlane.end(), payload.begin(), payload.end());
		CHECK(!fvc6::isImplicitIdPlane(mappedPlane.data(), mappedPlane.size()));
		std::vector<uint8_t> mappedIds(n, 0xFFu);
		CHECK(!fvc6::decodeRansImplicitIds(mappedPlane.data(), mappedPlane.size(), n,
			mappedIds.data()));
		std::vector<uint32_t> mappedOut;
		CHECK(decodeIndexPlane(mappedPlane, vals.size(), mappedOut));
		CHECK(mappedOut.size() == vals.size());
		for (size_t i = 0; i < vals.size(); ++i) CHECK(mappedOut[i] == vals[i] + 10u);
		std::vector<uint8_t> bad = plane;
		bad.push_back(0u);
		CHECK(!decodeIndexPlane(bad, vals.size(), out));
		bad = plane;
		bad.pop_back();
		CHECK(!decodeIndexPlane(bad, vals.size(), out));
		bad = plane;
		bad[1] = 65u;
		CHECK(!decodeIndexPlane(bad, vals.size(), out));
		const uint8_t* q = plane.data() + 1u;
		const uint8_t* const qe = plane.data() + plane.size();
		uint64_t kc = 0;
		CHECK(fvc6::getVar(q, qe, kc));
		for (uint64_t i = 0; i < kc; ++i) {
			uint64_t v = 0;
			CHECK(fvc6::getVar(q, qe, v));
		}
		const size_t payloadOff = (size_t)(q - plane.data());
		bad = plane;
		bad[payloadOff] = (uint8_t)kc;
		CHECK(!decodeIndexPlane(bad, vals.size(), out));
	}

	// Legacy plane range-coded mode 0x60 (adaptive order-1 arithmetic) still decodes.
	{
		const uint32_t pal[3] = { 5u, 9u, 100u };
		const size_t pn = 180u;
		std::vector<uint8_t> ids(pn);
		std::vector<uint32_t> expect(pn);
		for (size_t i = 0; i < pn; ++i) {
			ids[i] = (uint8_t)((i * 7u + i / 5u) % 3u);
			expect[i] = pal[ids[i]];
		}
		std::vector<uint8_t> oldPlane;
		oldPlane.push_back(0x60u);
		fvc6::putVar(oldPlane, 3u);
		for (uint32_t d : pal) fvc6::putVar(oldPlane, d);
		std::vector<uint8_t> stream;
		fvc6::ArithCoder ac;
		ac.encInit(stream);
		fvc6::Order1Tree tree;
		tree.init(3u);
		uint32_t prev = 0u;
		for (uint8_t id : ids) tree.put(ac, prev, id);
		ac.encFlush();
		oldPlane.insert(oldPlane.end(), stream.begin(), stream.end());
		std::vector<uint32_t> got;
		CHECK(decodeIndexPlane(oldPlane, pn, got));
		CHECK(got == expect);
	}

	// New non-tick row position form (countMode 3) uses static rANS and
	// round-trips through both direct decode and full shard decode.
	{
		std::vector<fvc6::Note> rowNotes;
		for (int i = 0; i < 250; ++i)
			rowNotes.push_back(fvc6::makeNote((double)i * 0.002, 0.0, 0u, 0u, 0u));
		std::vector<uint8_t> blob;
		fvc6::FileShardMeta meta;
		CHECK(fvc6::encodeFileShard(rowNotes.data(), rowNotes.size(), 0.0, nullptr, 0,
			blob, meta, 0.5, fvc6::kHybridShardUnits, 1));
		CHECK((meta.flags & fvc6::kFlagPosRow) != 0);
		CHECK((meta.flags & fvc6::kFlagPosTick) == 0);
		fvc6::ParsedFileShardRecord rec;
		CHECK(fvc6::parseFileShardRecord(blob.data(), blob.size(), rec));
		const uint8_t* posAt = rec.body + fvc6::constMetaBytes(rec.meta.constMask);
		const uint8_t* p = posAt;
		const uint8_t* const pe = posAt + rec.meta.posBytes;
		uint64_t v = 0;
		CHECK(fvc6::getVar(p, pe, v));
		CHECK(fvc6::getVar(p, pe, v));
		CHECK(fvc6::getVar(p, pe, v));
		CHECK(fvc6::getVar(p, pe, v));
		CHECK(p < pe && *p == 3u);
		std::vector<fvc6::Note> out(rowNotes.size());
		CHECK(fvc6::decodeFileShardBodyTo(rec, 0.0, nullptr, 0, out.data()));
		CHECK(sameNotes(rowNotes, out));
		std::vector<uint8_t> cut(posAt, pe - 1);
		out.assign(rowNotes.size(), fvc6::makeNote(0.0, 0.0, 0u, 0u, 0u));
		CHECK(!fvc6::decodePosInto(cut.data(), cut.size(), rowNotes.size(), rec.meta.scaleExp,
			rec.meta.flags, 0.0, out.data()));
		std::vector<uint8_t> badMode(posAt, pe);
		badMode[(size_t)(p - posAt)] = 4u;
		CHECK(!fvc6::decodePosInto(badMode.data(), badMode.size(), rowNotes.size(), rec.meta.scaleExp,
			rec.meta.flags, 0.0, out.data()));
	}

	// Full hybrid file with a Markov idx plane: the plane selects 0x68 and
	// whole-file decode succeeds.
	{
		const std::vector<uint8_t> msyms = markovSyms(2400);
		std::vector<fvc6::Note> notes;
		notes.reserve(msyms.size());
		for (size_t i = 0; i < msyms.size(); ++i) {
			const double pos = fvc6::posOfTick(500000000000LL + (int64_t)i * 100000000LL);
			notes.push_back(fvc6::makeNote(pos, 0.0, (uint32_t)msyms[i], 0u, 0u));
		}
		std::vector<uint8_t> file;
		CHECK(fvc6::encodeFile(notes.data(), notes.size(), file));
		fvc6::ParsedFile pf;
		CHECK(fvc6::parseFile(file.data(), file.size(), pf));
		CHECK(pf.hdr.shardCount == 1);
		CHECK(pf.dir[0].denseCount == notes.size());
		fvc6::ParsedFileShardRecord rec, drec;
		CHECK(fvc6::parseHybridShardRecord(file.data() + (size_t)pf.offsets[0],
			(size_t)pf.dir[0].compressedBytes, rec));
		CHECK(rec.hybrid && rec.denseCount == notes.size());
		CHECK(fvc6::parseFileShardRecord(rec.denseBody, (size_t)rec.denseBytes, drec));
		const size_t metaBytes = fvc6::constMetaBytes(drec.meta.constMask);
		const uint8_t* is = drec.body + metaBytes + drec.meta.posBytes + drec.meta.durBytes;
		CHECK(drec.meta.idxBytes > 0 && is[0] == fvc6::kPlaneRansMode);
		CHECK((drec.meta.constMask & 0x02u) != 0);
		fvc6::FusedShardDecoder fused, fusedInline;
		CHECK(fvc6::initFusedFileShard(drec, drec.meta.basePos, fused, nullptr, 0, false) == 1);
		CHECK(fvc6::initFusedFileShard(drec, drec.meta.basePos, fusedInline, nullptr, 0, true) == 1);
		std::vector<fvc6::Note> fusedOut(notes.size());
		CHECK(fused.decodeAll(fusedOut.data()));
		CHECK(sameNotes(notes, fusedOut));
		fusedOut.assign(notes.size(), fvc6::makeNote(0.0, 0.0, 0u, 0u, 0u));
		CHECK(fusedInline.decodeAll(fusedOut.data()));
		CHECK(sameNotes(notes, fusedOut));
		std::vector<fvc6::Note> got;
		CHECK(fvc6::decodeFile(file.data(), file.size(), got));
		CHECK(sameNotes(notes, got));
	}
}

static void testSoaRangeCoder() {
	// Block-size ladder 8, 16, 32, 64, 128: each fits one RANGE block.
	for (int sz : { 8, 16, 32, 64, 128 }) {
		std::vector<fvc6::Note> notes;
		for (int i = 0; i < sz; ++i)
			notes.push_back(fvc6::makeNote(10.0 + (double)i * 0.25, 0.0, 0u, 0u, 0u));
		fvc6::SoaBlock sb;
		CHECK(sb.buildFromNotes(notes.data(), notes.size(), 0, true));
		CHECK(sb.elemCount() < (uint64_t)sz);
		const double* d = sb.flatDoubles();
		CHECK(d != nullptr);
		if (!d) return;
		CHECK(noteSoaCmdKind(d[0]) == kNoteSoaCmdRange);
		CHECK(noteSoaRangeCountBits(noteSoaBits(d[0])) == (uint32_t)sz);
		CHECK((noteSoaRangeFlagsBits(noteSoaBits(d[0])) & ~3u) == 0u);
		NoteSoaReader rd;
		rd.reset(d, sb.elemCount());
		for (int i = 0; i < sz; ++i) {
			NoteSoaNote q;
			CHECK(rd.next(q));
			CHECK(fvc6::bitsOf(q.pos) == fvc6::bitsOf(notes[(size_t)i].pos));
			CHECK(q.dur == 0.0);
		}
		CHECK(rd.ok && rd.at == sb.elemCount() && rd.ranges == 1u && rd.commands == 0u && rd.masks == 0u);
	}
	// Repeating one position gives the same tiny payload across the ladder,
	// so bytes per note falls from 8 to 16, 32, 64, then 128 notes.
	double prevBpn = 0.0;
	for (int sz : { 8, 16, 32, 64, 128 }) {
		std::vector<fvc6::Note> notes;
		for (int i = 0; i < sz; ++i)
			notes.push_back(fvc6::makeNote(2.5, 0.0, 0u, 0u, 0u));
		fvc6::SoaBlock sb;
		CHECK(sb.buildFromNotes(notes.data(), notes.size(), 0, true));
		const double* d = sb.flatDoubles();
		CHECK(d != nullptr && noteSoaCmdKind(d[0]) == kNoteSoaCmdRange);
		NoteSoaReader rd;
		rd.reset(d, sb.elemCount());
		for (int i = 0; i < sz; ++i) {
			NoteSoaNote q;
			CHECK(rd.next(q));
			CHECK(fvc6::bitsOf(q.pos) == fvc6::bitsOf(2.5));
		}
		CHECK(rd.ok && rd.at == sb.elemCount() && rd.ranges == 1u);
		const double bpn = (double)sb.elemCount() * 8.0 / (double)sz;
		if (sz > 8) CHECK(bpn < prevBpn);
		prevBpn = bpn;
	}
	// More than 128 notes splits into 128-note RANGE chunks with a tail chunk.
	{
		std::vector<fvc6::Note> notes;
		for (int i = 0; i < 300; ++i) {
			const double dur = (i == 7 || i == 130 || i == 299) ? 0.75 : 0.0;
			notes.push_back(fvc6::makeNote(5.0 + (double)i * 0.5, dur, 0u, 0u, 0u));
		}
		fvc6::SoaBlock sb;
		CHECK(sb.buildFromNotes(notes.data(), notes.size(), 0, true));
		CHECK(sb.elemCount() < notes.size());
		const double* d = sb.flatDoubles();
		CHECK(d != nullptr);
		if (!d) return;
		CHECK(noteSoaCmdKind(d[0]) == kNoteSoaCmdRange);
		CHECK(noteSoaRangeCountBits(noteSoaBits(d[0])) == 128u);
		NoteSoaReader rd;
		rd.reset(d, sb.elemCount());
		for (const fvc6::Note& want : notes) {
			NoteSoaNote q;
			CHECK(rd.next(q));
			CHECK(fvc6::bitsOf(q.pos) == fvc6::bitsOf(want.pos));
			CHECK(fvc6::bitsOf(q.dur) == fvc6::bitsOf(want.dur));
		}
		CHECK(rd.ok && rd.at == sb.elemCount() && rd.ranges == 3u && rd.commands == 0u && rd.masks == 0u);
	}
	// A 129-note slab splits into 128 plus a count-1 tail, with negative
	// tick positions and non-zero durations staying bit-exact.
	{
		std::vector<fvc6::Note> notes;
		for (int i = 0; i < 129; ++i) {
			const double dur = (i == 0 || i == 127 || i == 128) ? 0.375 : 0.0;
			notes.push_back(fvc6::makeNote(-1.0 + (double)i * 0.125, dur, 0u, 0u, 0u));
		}
		fvc6::SoaBlock sb;
		CHECK(sb.buildFromNotes(notes.data(), notes.size(), 0, true));
		CHECK(sb.elemCount() < notes.size());
		const double* d = sb.flatDoubles();
		CHECK(d != nullptr);
		if (!d) return;
		CHECK(noteSoaCmdKind(d[0]) == kNoteSoaCmdRange);
		CHECK(noteSoaRangeCountBits(noteSoaBits(d[0])) == 128u);
		NoteSoaReader rd;
		rd.reset(d, sb.elemCount());
		for (const fvc6::Note& want : notes) {
			NoteSoaNote q;
			CHECK(rd.next(q));
			CHECK(fvc6::bitsOf(q.pos) == fvc6::bitsOf(want.pos));
			CHECK(fvc6::bitsOf(q.dur) == fvc6::bitsOf(want.dur));
		}
		CHECK(rd.ok && rd.at == sb.elemCount() && rd.ranges == 2u && rd.commands == 0u && rd.masks == 0u);
	}
	// Override commands in front of a slab do not change its RANGE payload.
	{
		auto buildFlat = [](uint32_t lane, uint32_t type, uint32_t idx, std::vector<double>& out) {
			const double pat[] = { -0.0, 2.5, -3.5, 1e-300, -3.5, 7.25, -0.0, 1.0000000000000002 };
			std::vector<fvc6::Note> notes;
			for (int i = 0; i < 40; ++i)
				notes.push_back(fvc6::makeNote(pat[i % 8], (i % 7 == 0) ? 0.125 : 0.0, idx, type, lane));
			fvc6::SoaBlock sb;
			CHECK(sb.buildFromNotes(notes.data(), notes.size(), 0, true));
			const double* d = sb.flatDoubles();
			CHECK(d != nullptr);
			if (!d) return;
			out.assign(d, d + sb.elemCount());
		};
		std::vector<double> plain, overridden;
		buildFlat(0u, 0u, 0u, plain);
		buildFlat(5u, 777u, 123456u, overridden);
		size_t ai = 0, bi = 0;
		while (ai < plain.size() && noteSoaCmdKind(plain[ai]) != kNoteSoaCmdRange) ++ai;
		while (bi < overridden.size() && noteSoaCmdKind(overridden[bi]) != kNoteSoaCmdRange) ++bi;
		CHECK(ai < plain.size() && bi < overridden.size());
		CHECK(plain.size() - ai == overridden.size() - bi);
		if (ai < plain.size() && bi < overridden.size() && plain.size() - ai == overridden.size() - bi) {
			for (size_t k = 0; k < plain.size() - ai; ++k)
				CHECK(fvc6::bitsOf(plain[ai + k]) == fvc6::bitsOf(overridden[bi + k]));
		}
		NoteSoaReader rd;
		rd.reset(overridden.data(), overridden.size());
		for (int i = 0; i < 40; ++i) {
			NoteSoaNote q;
			CHECK(rd.next(q));
			CHECK(q.lane == 5u && q.type == 777u && q.idx == 123456u);
		}
		CHECK(rd.ok && rd.at == overridden.size() && rd.ranges == 1u);
	}
	// Range coding is independent of lane/type/index overrides: each long
	// field slab is coded by itself and the reader merges them back.
	{
		std::vector<fvc6::Note> notes;
		for (int i = 0; i < 100; ++i) {
			const double durA = (i % 13 == 0) ? 0.125 : 0.0;
			notes.push_back(fvc6::makeNote((double)i, durA, 3u, 2u, 1u));
			const double durB = (i % 17 == 0) ? 0.5 : 0.0;
			notes.push_back(fvc6::makeNote((double)i + 0.5, durB, 6u, 5u, 4u));
		}
		fvc6::SoaBlock sb;
		CHECK(sb.buildFromNotes(notes.data(), notes.size(), 0, true));
		CHECK(sb.elemCount() < notes.size());
		const double* d = sb.flatDoubles();
		CHECK(d != nullptr);
		if (!d) return;
		NoteSoaReader rd;
		rd.reset(d, sb.elemCount());
		for (const fvc6::Note& want : notes) {
			NoteSoaNote q;
			CHECK(rd.next(q));
			CHECK(fvc6::bitsOf(q.pos) == fvc6::bitsOf(want.pos));
			CHECK(fvc6::bitsOf(q.dur) == fvc6::bitsOf(want.dur));
			CHECK(q.idx == want.idx && q.type == ((want.kindLo >> 8) & 0xFFFFFFu)
				&& q.lane == (want.kindLo & 0xFFu));
		}
		CHECK(rd.ok && rd.at == sb.elemCount() && rd.ranges == 2u && rd.commands == 6u && rd.masks == 0u);
	}
	// Non-tick doubles use the exact key-delta mode, including -0.0.
	{
		std::vector<fvc6::Note> notes;
		for (int i = 0; i < 64; ++i)
			notes.push_back(fvc6::makeNote(-0.0, (i % 9 == 0) ? 0.125 : 0.0, 0u, 0u, 0u));
		fvc6::SoaBlock sb;
		CHECK(sb.buildFromNotes(notes.data(), notes.size(), 0, true));
		const double* d = sb.flatDoubles();
		CHECK(d != nullptr && sb.elemCount() < notes.size());
		if (!d) return;
		CHECK(noteSoaCmdKind(d[0]) == kNoteSoaCmdRange);
		CHECK((noteSoaRangeFlagsBits(noteSoaBits(d[0])) & 3u) == 1u);
		NoteSoaReader rd;
		rd.reset(d, sb.elemCount());
		for (const fvc6::Note& want : notes) {
			NoteSoaNote q;
			CHECK(rd.next(q));
			CHECK(fvc6::bitsOf(q.pos) == fvc6::bitsOf(want.pos));
			CHECK(fvc6::bitsOf(q.dur) == fvc6::bitsOf(want.dur));
		}
		CHECK(rd.ok && rd.at == sb.elemCount() && rd.ranges == 1u);
	}
	// Mixed arbitrary finite bit patterns also round-trip exactly.
	{
		const double pat[] = { -3.141592653589793, 1e-300, -0.0, 0.0,
			2.718281828459045, -1e300, 12345.678901234567, 1.0000000000000002 };
		std::vector<fvc6::Note> notes;
		for (int i = 0; i < 64; ++i)
			notes.push_back(fvc6::makeNote(pat[i % 8], (i % 11 == 0) ? 1e-300 : 0.0, 0u, 0u, 0u));
		fvc6::SoaBlock sb;
		CHECK(sb.buildFromNotes(notes.data(), notes.size(), 0, true));
		NoteSoaReader rd;
		rd.reset(sb.flatDoubles(), sb.elemCount());
		for (const fvc6::Note& want : notes) {
			NoteSoaNote q;
			CHECK(rd.next(q));
			CHECK(fvc6::bitsOf(q.pos) == fvc6::bitsOf(want.pos));
			CHECK(fvc6::bitsOf(q.dur) == fvc6::bitsOf(want.dur));
		}
		CHECK(rd.ok && rd.at == sb.elemCount());
	}
	// Inline-ordered fallback with repeated field keys still range-codes its
	// long same-field runs.
	{
		std::vector<fvc6::Note> notes;
		for (int pass = 0; pass < 8; ++pass)
			notes.push_back(fvc6::makeNote(0.0, (pass == 1) ? 0.25 : 0.0, 1u, 1u, 1u));
		for (int pass = 0; pass < 8; ++pass)
			notes.push_back(fvc6::makeNote(0.0, 0.0, 2u, 2u, 2u));
		for (int pass = 0; pass < 8; ++pass)
			notes.push_back(fvc6::makeNote(1.0, 0.0, 2u, 2u, 2u));
		for (int pass = 0; pass < 8; ++pass)
			notes.push_back(fvc6::makeNote(1.0, (pass == 4) ? 0.5 : 0.0, 1u, 1u, 1u));
		fvc6::SoaBlock sb;
		CHECK(sb.buildFromNotes(notes.data(), notes.size(), 0, true));
		CHECK(sb.elemCount() < notes.size());
		const double* d = sb.flatDoubles();
		CHECK(d != nullptr);
		if (!d) return;
		NoteSoaReader rd;
		rd.reset(d, sb.elemCount());
		for (const fvc6::Note& want : notes) {
			NoteSoaNote q;
			CHECK(rd.next(q));
			CHECK(fvc6::bitsOf(q.pos) == fvc6::bitsOf(want.pos));
			CHECK(fvc6::bitsOf(q.dur) == fvc6::bitsOf(want.dur));
			CHECK(q.idx == want.idx && q.type == ((want.kindLo >> 8) & 0xFFFFFFu)
				&& q.lane == (want.kindLo & 0xFFu));
		}
		CHECK(rd.ok && rd.at == sb.elemCount() && rd.ranges == 3u);
	}
	// Malformed RANGE commands fail safely.
	{
		auto hdr = [](uint32_t count, uint32_t slots, uint32_t flags) {
			return noteSoaDouble(noteSoaIncBits(kNoteSoaTagRange, noteSoaRangeMeta(count, slots, flags)));
		};
		auto setSlot = [](std::vector<double>& v, size_t slot, const uint8_t* b) {
			if (v.size() <= slot + 1u) v.resize(slot + 2u, 0.0);
			v[slot + 1u] = noteSoaDouble(noteSoaReadLE64(b));
		};
		NoteSoaReader rd;
		std::vector<double> bad;
		uint8_t p[16];
		bad.push_back(hdr(8u, 2u, 0u));
		bad.push_back(0.0);
		rd.reset(bad.data(), bad.size());
		CHECK(!rd.ok);
		bad.assign(1u, hdr(8u, 0u, 0u));
		rd.reset(bad.data(), bad.size());
		CHECK(!rd.ok);
		bad.assign(1u, hdr(8u, 1u, 4u));
		std::memset(p, 0, sizeof(p));
		setSlot(bad, 0u, p);
		rd.reset(bad.data(), bad.size());
		CHECK(!rd.ok);
		bad.assign(1u, hdr(2u, 2u, 2u));
		std::memset(p, 0, sizeof(p));
		setSlot(bad, 0u, p);
		setSlot(bad, 1u, p + 8u);
		rd.reset(bad.data(), bad.size());
		CHECK(!rd.ok);
		bad.assign(1u, hdr(2u, 1u, 2u));
		std::memset(p, 0, sizeof(p));
		p[1] = 2u;
		setSlot(bad, 0u, p);
		rd.reset(bad.data(), bad.size());
		CHECK(!rd.ok);
		bad.assign(1u, hdr(3u, 1u, 2u));
		std::memset(p, 0, sizeof(p));
		p[1] = 2u;
		p[4] = 1u;
		p[5] = 1u;
		setSlot(bad, 0u, p);
		rd.reset(bad.data(), bad.size());
		CHECK(!rd.ok);
		bad.assign(1u, hdr(2u, 2u, 2u));
		std::memset(p, 0, sizeof(p));
		p[0] = 1u;
		p[1] = 1u;
		for (int k = 0; k < 9; ++k) p[2 + k] = 0xFFu;
		p[11] = 1u;
		setSlot(bad, 0u, p);
		setSlot(bad, 1u, p + 8u);
		rd.reset(bad.data(), bad.size());
		CHECK(!rd.ok);
		bad.assign(1u, hdr(2u, 1u, 3u));
		std::memset(p, 0, sizeof(p));
		p[0] = 1u;
		setSlot(bad, 0u, p);
		rd.reset(bad.data(), bad.size());
		CHECK(!rd.ok);
		bad.assign(1u, hdr(1u, 1u, 0u));
		std::memset(p, 0, sizeof(p));
		const uint64_t nanKey = noteSoaKeyFromBits(fvc6::bitsOf(std::numeric_limits<double>::quiet_NaN()));
		for (int k = 0; k < 8; ++k) p[k] = (uint8_t)(nanKey >> (8 * k));
		setSlot(bad, 0u, p);
		rd.reset(bad.data(), bad.size());
		CHECK(!rd.ok);
	}
}

static void testAdaptiveAnd63Bit() {
	// v11 hybrid grid: every note goes to a fixed 0.5 s cell shard; gaps
	// over 32 ms keep notes in part 1 (the normal SOA part).
	{
		std::vector<fvc6::Note> notes;
		for (int i = 0; i < 32; ++i)
			notes.push_back(fvc6::makeNote((double)i * 0.0625, 0.0, (uint32_t)(i % 4), 0, 0));
		const double irregular[] = { 10.0, 10.3, 10.7, 11.2, 12.0, 13.1, 14.5 };
		for (double pos : irregular)
			notes.push_back(fvc6::makeNote(pos, 0.0, 1, 0, 1));
		std::vector<uint8_t> bytes;
		CHECK(fvc6::encodeFile(notes.data(), notes.size(), bytes, 2));
		fvc6::ParsedFile pf;
		CHECK(fvc6::parseFile(bytes.data(), bytes.size(), pf));
		CHECK(pf.hdr.shardCount >= 2);
		CHECK(pf.hdr.shardCount == fvc6::planShards(notes.data(), notes.size()).size());
		for (uint32_t i = 0; i < pf.hdr.shardCount; ++i) {
			const fvc6::DirEntry& e = pf.dir[i];
			CHECK(e.spanUnits == fvc6::kHybridShardUnits);
			CHECK(e.normalCount + e.denseCount == e.noteCount);
			CHECK(e.normalCount == e.noteCount && e.denseCount == 0);
		}
		std::vector<fvc6::Note> decoded;
		CHECK(fvc6::decodeFile(bytes.data(), bytes.size(), decoded));
		CHECK(sameNotes(notes, decoded));
	}
	// Dense taps: 200k notes at 10 us over 2 s fill four 0.5 s shards,
	// all in part 2 (gaps are 10 us, below the 32 ms threshold).
	{
		std::vector<fvc6::Note> notes = makeChart(200000, 0.00001, false);
		std::vector<uint8_t> bytes;
		CHECK(fvc6::encodeFile(notes.data(), notes.size(), bytes, 2));
		fvc6::ParsedFile pf;
		CHECK(fvc6::parseFile(bytes.data(), bytes.size(), pf));
		CHECK(pf.hdr.shardCount == 4);
		CHECK(pf.hdr.shardCount == fvc6::planShards(notes.data(), notes.size()).size());
		for (uint32_t i = 0; i < pf.hdr.shardCount; ++i) {
			CHECK(pf.dir[i].spanUnits == fvc6::kHybridShardUnits);
			CHECK(pf.dir[i].normalCount == 0 && pf.dir[i].denseCount == pf.dir[i].noteCount);
		}
		CHECK(bytes.size() <= 60000);
		std::vector<fvc6::Note> decoded;
		CHECK(fvc6::decodeFile(bytes.data(), bytes.size(), decoded));
		CHECK(sameNotes(notes, decoded));
		// One second holds two adaptive shards; the lazy 1 s read must return
		// notes from every overlapping shard, not just the first.
		std::vector<fvc6::Note> secNotes;
		CHECK(fvc6::decodeFileShardAtTime(bytes.data(), bytes.size(), 0.75, secNotes));
		CHECK(secNotes.size() == 100000);
		for (const fvc6::Note& q : secNotes) CHECK(std::floor(q.pos) == 0.0);
		CHECK(fvc6::decodeFileShardAtTime(bytes.data(), bytes.size(), 1.75, secNotes));
		CHECK(secNotes.size() == 100000);
		for (const fvc6::Note& q : secNotes) CHECK(std::floor(q.pos) == 1.0);
	}
	// Legacy v9 fast-read APIs: build a small v9 file from a v10 record body
	// and check seek, direct shard decode, and 1 s decode.
	{
		std::vector<fvc6::Note> vn;
		vn.push_back(fvc6::makeNote(0.25, 0.0, 1, 0, 1));
		vn.push_back(fvc6::makeNote(0.5, 0.0, 2, 0, 1));
		std::vector<uint8_t> v10blob;
		fvc6::FileShardMeta vm{};
		CHECK(fvc6::encodeFileShard(vn.data(), vn.size(), 0.0, nullptr, 0,
			v10blob, vm, 1.0, 8));
		fvc6::ParsedFileShardRecord v10rec;
		CHECK(fvc6::parseFileShardRecord(v10blob.data(), v10blob.size(), v10rec));
		std::vector<uint8_t> v9rec;
		v9rec.push_back(v10blob[0]);
		v9rec.push_back(v10blob[1]);
		fvc6::putVar(v9rec, v10rec.noteCount);
		const uint8_t constBits[5] = { 0, 8, 1, 4, 2 };
		const uint64_t sizes[5] = { v10rec.meta.posBytes, v10rec.meta.durBytes,
			v10rec.meta.idxBytes, v10rec.meta.laneBytes, v10rec.meta.typeBytes };
		for (int k = 0; k < 5; ++k) {
			if (constBits[k] && (v10rec.meta.constMask & constBits[k])) continue;
			fvc6::putVar(v9rec, sizes[k]);
		}
		std::vector<uint8_t> body(v10rec.body, v10rec.body + v10rec.bodyBytes);
		uint16_t vcrc = fvc6::crc16Update(0xFFFFu, v9rec.data(), v9rec.size());
		vcrc = fvc6::crc16Update(vcrc, body.data(), body.size());
		fvc6::appendLE16(v9rec, vcrc);
		v9rec.insert(v9rec.end(), body.begin(), body.end());
		std::vector<uint8_t> gb;
		gb.insert(gb.end(), { 'F', 'G', 'D', '1' });
		fvc6::putVar(gb, 0);
		fvc6::appendLE16(gb, fvc6::crc16ccitt(gb.data(), gb.size()));
		const uint64_t dataOffset = sizeof(fvc6::FileHeader) + 4u;
		const uint64_t recOff = dataOffset + gb.size();
		const uint64_t fileBytes = recOff + v9rec.size();
		std::vector<uint8_t> file((size_t)fileBytes, 0);
		file[sizeof(fvc6::FileHeader)] = (uint8_t)(recOff & 0xFFu);
		file[sizeof(fvc6::FileHeader) + 1] = (uint8_t)((recOff >> 8) & 0xFFu);
		file[sizeof(fvc6::FileHeader) + 2] = (uint8_t)((recOff >> 16) & 0xFFu);
		file[sizeof(fvc6::FileHeader) + 3] = (uint8_t)((recOff >> 24) & 0xFFu);
		std::memcpy(file.data() + dataOffset, gb.data(), gb.size());
		std::memcpy(file.data() + recOff, v9rec.data(), v9rec.size());
		fvc6::FileHeader fh{};
		std::memcpy(fh.magic, "FVC6", 4);
		fh.ver = fvc6::kLegacyFileVersion;
		fh.headerBytes = sizeof(fvc6::FileHeader);
		fh.shardCount = 1;
		fh.noteCount = vn.size();
		fh.dirOffset = sizeof(fvc6::FileHeader);
		fh.dataOffset = dataOffset;
		fh.fileBytes = fileBytes;
		fh.bodyHash = fvc6::fnv1a(file.data() + sizeof(fvc6::FileHeader),
			file.size() - sizeof(fvc6::FileHeader));
		std::memcpy(file.data(), &fh, sizeof(fh));
		fvc6::ParsedFile pf;
		CHECK(fvc6::parseFile(file.data(), file.size(), pf));
		CHECK(pf.hdr.ver == fvc6::kLegacyFileVersion && pf.hdr.shardCount == 1);
		CHECK(pf.dir[0].recordVersion == fvc6::kLegacyFileVersion);
		uint64_t off = 0;
		CHECK(fvc6::findSeekOffsetForTime(file.data(), file.size(), 0.25, off));
		CHECK(off == recOff);
		std::vector<fvc6::Note> got;
		CHECK(fvc6::decodeFileShardAt(file.data(), file.size(), recOff, 0.0, got));
		CHECK(sameNotes(vn, got));
		CHECK(fvc6::decodeFileShardAtTime(file.data(), file.size(), 0.25, got));
		CHECK(sameNotes(vn, got));
		CHECK(fvc6::decodeFile(file.data(), file.size(), got));
		CHECK(sameNotes(vn, got));
		CHECK(fvc6::decodeFileShardTrusted(pf, file.data(), file.size(), 0, got));
		CHECK(sameNotes(vn, got));
		// A corrupt v9 record is rejected through the direct seek path too.
		std::vector<uint8_t> badV9 = file;
		badV9[(size_t)recOff + v9rec.size() - 1] ^= 0x01;
		CHECK(!fvc6::decodeFileShardAtTime(badV9.data(), badV9.size(), 0.25, got));
		CHECK(got.empty());
	}
	// Gappy chart: 1 s gaps exceed 32 ms, so all notes go to part 1. Each
	// occupied 0.5 s cell still gets its own small hybrid shard.
	{
		std::vector<fvc6::Note> notes = makeChart(40, 1.0, false);
		std::vector<uint8_t> bytes;
		CHECK(fvc6::encodeFile(notes.data(), notes.size(), bytes));
		CHECK(bytes.size() < 4000);
		fvc6::ParsedFile pf;
		CHECK(fvc6::parseFile(bytes.data(), bytes.size(), pf));
		CHECK(pf.hdr.shardCount == 40);
		for (uint32_t i = 0; i < pf.hdr.shardCount; ++i) {
			CHECK(pf.dir[i].spanUnits == fvc6::kHybridShardUnits);
			CHECK(pf.dir[i].normalCount == pf.dir[i].noteCount && pf.dir[i].denseCount == 0);
		}
	}
	// Notes before, inside, and after the requested second; the seek path
	// returns only the notes whose floor(pos) equals the requested second.
	{
		std::vector<fvc6::Note> notes;
		notes.push_back(fvc6::makeNote(0.25, 0.0, 0, 0, 0));
		notes.push_back(fvc6::makeNote(1.25, 0.25, 1, 0, 1));
		notes.push_back(fvc6::makeNote(1.75, 0.0, 2, 1, 0));
		notes.push_back(fvc6::makeNote(3.25, 0.5, 3, 0, 1));
		std::vector<uint8_t> bytes;
		CHECK(fvc6::encodeFile(notes.data(), notes.size(), bytes));
		fvc6::ParsedFile pf;
		CHECK(fvc6::parseFile(bytes.data(), bytes.size(), pf));
		CHECK(pf.hdr.shardCount == 4);
		std::vector<fvc6::Note> middle;
		CHECK(fvc6::decodeFileShardAtTime(bytes.data(), bytes.size(), 1.5, middle));
		std::vector<fvc6::Note> expect;
		expect.push_back(notes[1]);
		expect.push_back(notes[2]);
		CHECK(sameNotes(middle, expect));
		CHECK(fvc6::decodeFileShardAtTime(bytes.data(), bytes.size(), 2.5, middle));
		CHECK(middle.empty());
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
		fh.ver = fvc6::kPlaneFileVersion;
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

static void testHybridPartsAndInPlace() {
	// Hybrid split rules: a chord with any duration goes as a whole to part 1;
	// taps go to part 1 only when their gap to the next distinct position is
	// over 32 ms (the global last group uses its previous gap). A gap of
	// exactly 32 ms stays dense, and a tap can be normal because of a gap
	// that reaches into the next 0.5 s shard.
	std::vector<fvc6::Note> notes;
	notes.push_back(fvc6::makeNote(0.0, 0.25, 1, 0, 0));
	notes.push_back(fvc6::makeNote(0.0, 0.0, 2, 0, 1));
	for (int i = 1; i <= 59; ++i)
		notes.push_back(fvc6::makeNote(i * 0.001, 0.0, (uint32_t)(i % 4), 0, (uint32_t)(i % 2)));
	notes.push_back(fvc6::makeNote(0.060, 0.0, 0, 0, 0));
	notes.push_back(fvc6::makeNote(0.100, 0.0, 1, 0, 0));
	notes.push_back(fvc6::makeNote(0.100, 0.0, 2, 0, 1));
	notes.push_back(fvc6::makeNote(0.120, 0.0, 3, 0, 0));
	notes.push_back(fvc6::makeNote(0.200, 0.0, 0, 0, 0));
	notes.push_back(fvc6::makeNote(0.210, 0.5, 1, 0, 0));
	notes.push_back(fvc6::makeNote(0.240, 0.0, 2, 0, 1));
	notes.push_back(fvc6::makeNote(0.250, 0.0, 3, 0, 0));
	notes.push_back(fvc6::makeNote(0.300, 0.0, 0, 0, 0));
	notes.push_back(fvc6::makeNote(0.400, 0.0, 1, 0, 0));
	notes.push_back(fvc6::makeNote(0.432, 0.0, 2, 0, 1));
	std::vector<uint8_t> bytes;
	CHECK(fvc6::encodeFile(notes.data(), notes.size(), bytes));
	fvc6::ParsedFile pf;
	CHECK(fvc6::parseFile(bytes.data(), bytes.size(), pf));
	CHECK(pf.hdr.shardCount == 1);
	CHECK(pf.hdr.noteCount == notes.size());
	const uint64_t expectNormal[1] = { 7 };
	const uint64_t expectDense[1] = { 65 };
	const uint64_t expectNotes[1] = { 72 };
	std::vector<fvc6::Note> all;
	CHECK(fvc6::decodeFile(bytes.data(), bytes.size(), all));
	CHECK(sameNotes(notes, all));
	size_t noteBase = 0;
	for (uint32_t i = 0; i < pf.hdr.shardCount; ++i) {
		const fvc6::DirEntry& e = pf.dir[i];
		CHECK(e.spanUnits == fvc6::kHybridShardUnits);
		CHECK(e.normalCount == expectNormal[i] && e.denseCount == expectDense[i]);
		CHECK(e.noteCount == expectNotes[i]);
		CHECK(e.normalCount + e.denseCount == e.noteCount);
		std::vector<fvc6::Note> one;
		CHECK(fvc6::decodeFileShard(bytes.data() + pf.offsets[i], e.compressedBytes, e, one));
		bool same = one.size() == expectNotes[i] && noteBase + one.size() <= notes.size();
		CHECK(same);
		for (size_t k = 0; same && k < one.size(); ++k)
			same = fvc6::bitsOf(one[k].pos) == fvc6::bitsOf(notes[noteBase + k].pos)
				&& fvc6::bitsOf(one[k].dur) == fvc6::bitsOf(notes[noteBase + k].dur)
				&& one[k].idx == notes[noteBase + k].idx
				&& one[k].kindLo == notes[noteBase + k].kindLo;
		CHECK(same);
		// Every sustained note must be in part 1 (normalCount covers it).
		uint64_t sustained = 0;
		for (size_t k = 0; k < one.size(); ++k) if (one[k].dur > 0.0) ++sustained;
		CHECK(sustained <= e.normalCount);
		noteBase += one.size();
	}
	CHECK(noteBase == notes.size());

	// Chunked stream across both parts: chunks stay inside shards and keep order.
	std::vector<fvc6::Note> chunked;
	ChunkCollect cc;
	cc.pf = &pf;
	cc.out = &chunked;
	uint64_t chunkNotes = 0;
	uint32_t chunkShards = 0;
	CHECK(fvc6::decodeFileStreamChunked(bytes.data(), bytes.size(), chunkCollectVisit, &cc,
		3, &chunkNotes, &chunkShards));
	CHECK(sameNotes(notes, chunked));
	CHECK(chunkNotes == notes.size() && chunkShards == pf.hdr.shardCount);
	CHECK(cc.nextShard == pf.hdr.shardCount && cc.chunks > pf.hdr.shardCount && cc.maxChunk <= 3);

	// In-place hybrid SOA decode: writes STREAM blocks into the caller buffer,
	// keeps memory past the capacity untouched, and NoteSoaReader reads it back.
	const uint64_t cap = 4096;
	std::vector<double> flat((size_t)cap + 4, 12345.0);
	uint64_t elemCount = 0, outNotes = 0, blockCount = 0;
	uint32_t outShards = 0;
	CHECK(fvc6::decodeFileStreamSoaInPlace(bytes.data(), bytes.size(), flat.data(), cap,
		elemCount, 2, true, &outNotes, &outShards, &blockCount));
	CHECK(elemCount > 0 && elemCount <= cap);
	CHECK(outNotes == notes.size() && outShards == pf.hdr.shardCount);
	CHECK(blockCount > 0);
	for (int k = 0; k < 4; ++k) CHECK(flat[(size_t)cap + (size_t)k] == 12345.0);
	std::vector<fvc6::Note> soaGot;
	{
		NoteSoaReader rd;
		rd.reset(flat.data(), elemCount);
		for (uint64_t k = 0; k < outNotes; ++k) {
			NoteSoaNote q{};
			CHECK(rd.next(q));
			soaGot.push_back(fvc6::makeNote(q.pos, q.dur, q.idx, q.type, q.lane));
		}
		CHECK(rd.ok && rd.at == elemCount);
	}
	CHECK(sameNotes(notes, soaGot));
	// Duration-free mode zeroes every duration and keeps the other fields.
	uint64_t noDurElems = 0, noDurNotes = 0;
	CHECK(fvc6::decodeFileStreamSoaInPlace(bytes.data(), bytes.size(), flat.data(), cap,
		noDurElems, 5, false, &noDurNotes, nullptr, nullptr));
	CHECK(noDurNotes == notes.size() && noDurElems > 0 && noDurElems <= cap);
	{
		NoteSoaReader rd;
		rd.reset(flat.data(), noDurElems);
		bool same = true;
		for (uint64_t k = 0; k < noDurNotes && same; ++k) {
			NoteSoaNote q{};
			if (!rd.next(q) || q.dur != 0.0
					|| fvc6::bitsOf(q.pos) != fvc6::bitsOf(notes[(size_t)k].pos)
					|| q.idx != notes[(size_t)k].idx
					|| q.type != (notes[(size_t)k].kindLo >> 8)
					|| q.lane != (notes[(size_t)k].kindLo & 0xFFu)) same = false;
		}
		if (!rd.ok || rd.at != noDurElems) same = false;
		CHECK(same);
	}
	// Too-small capacity fails and reports zero elements written.
	uint64_t smallElems = 99;
	CHECK(!fvc6::decodeFileStreamSoaInPlace(bytes.data(), bytes.size(), flat.data(), 1,
		smallElems, 2, true));
	CHECK(smallElems == 0);
	// Parsed-file overload matches the data overload on the same chart.
	uint64_t elemCount2 = 0, outNotes2 = 0;
	CHECK(fvc6::decodeFileStreamSoaInPlace(pf, bytes.data(), bytes.size(), flat.data(), cap,
		elemCount2, 7, true, &outNotes2, nullptr, nullptr));
	CHECK(outNotes2 == notes.size() && elemCount2 > 0 && elemCount2 <= cap);
	// Empty chart succeeds with zero counts and needs no buffer.
	{
		std::vector<uint8_t> empty;
		CHECK(fvc6::encodeFile(nullptr, 0, empty));
		fvc6::ParsedFile epf;
		CHECK(fvc6::parseFile(empty.data(), empty.size(), epf));
		uint64_t ec = 9, nc = 9, bc = 9;
		uint32_t sc = 9;
		CHECK(fvc6::decodeFileStreamSoaInPlace(epf, empty.data(), empty.size(), nullptr, 0,
			ec, 4, true, &nc, &sc, &bc));
		CHECK(ec == 0 && nc == 0 && sc == 0 && bc == 0);
	}

	// Core streaming writer with a caller sink produces identical bytes to
	// encodeFile, and merges equal positions into one chord.
	{
		std::vector<uint64_t> gdur;
		for (const fvc6::Note& q : notes) if (q.dur > 0.0) gdur.push_back(fvc6::bitsOf(q.dur));
		std::sort(gdur.begin(), gdur.end());
		gdur.erase(std::unique(gdur.begin(), gdur.end()), gdur.end());
		std::vector<uint8_t> streamed;
		fvc6::ChartStreamSink sink;
		sink.user = &streamed;
		sink.writeAt = &fvc6::chartVectorSinkWriteAt;
		sink.readAt = &fvc6::chartVectorSinkReadAt;
		fvc6::HybridChartWriter writer;
		CHECK(writer.begin(sink, gdur.data(), gdur.size(), notes.front().pos, notes.back().pos,
			notes.size()));
		for (size_t i = 0; i < notes.size();) {
			size_t j = i + 1;
			while (j < notes.size() && notes[j].pos == notes[i].pos) ++j;
			CHECK(writer.addGroup(notes[i].pos, notes.data() + i, j - i));
			i = j;
		}
		CHECK(writer.finish() && writer.ok());
		CHECK(writer.noteCount() == notes.size() && writer.shardCount() == pf.hdr.shardCount);
		CHECK(writer.fileBytes() == bytes.size());
		CHECK(streamed == bytes);
	}

	// Large normal part: 3000 sustained notes on one chord in one cell. The
	// stored SOA slots use stream blocks; chunked stream and in-place SOA
	// decode must reproduce every note bit-exactly.
	{
		std::vector<fvc6::Note> big;
		big.reserve(3000);
		for (int i = 0; i < 3000; ++i)
			big.push_back(fvc6::makeNote(0.01, 1.0 + (double)(i % 7) * 0.125,
				(uint32_t)i, (uint32_t)(i % 13), (uint32_t)(i % 4)));
		std::vector<uint8_t> bigBytes;
		CHECK(fvc6::encodeFile(big.data(), big.size(), bigBytes));
		fvc6::ParsedFile bpf;
		CHECK(fvc6::parseFile(bigBytes.data(), bigBytes.size(), bpf));
		CHECK(bpf.hdr.shardCount == 1 && bpf.hdr.noteCount == big.size());
		const fvc6::DirEntry& be = bpf.dir[0];
		CHECK(be.spanUnits == fvc6::kHybridShardUnits);
		CHECK(be.normalCount == big.size() && be.denseCount == 0);
		CHECK(be.normalSlots > 0 && be.denseBytes == 0);
		std::vector<fvc6::Note> chunkedBig;
		ChunkCollect bcc;
		bcc.pf = &bpf;
		bcc.out = &chunkedBig;
		uint64_t bcn = 0;
		uint32_t bcs = 0;
		CHECK(fvc6::decodeFileStreamChunked(bigBytes.data(), bigBytes.size(),
			chunkCollectVisit, &bcc, 127, &bcn, &bcs));
		CHECK(sameNotes(big, chunkedBig));
		CHECK(bcn == big.size() && bcs == 1 && bcc.chunks > 1 && bcc.maxChunk <= 127);
		std::vector<double> bflat(1u << 16, 777.0);
		uint64_t bElems = 0, bNotes = 0, bBlocks = 0;
		uint32_t bShards = 0;
		CHECK(fvc6::decodeFileStreamSoaInPlace(bpf, bigBytes.data(), bigBytes.size(),
			bflat.data(), (uint64_t)bflat.size(), bElems, 127, true, &bNotes, &bShards, &bBlocks));
		CHECK(bNotes == big.size() && bShards == 1 && bBlocks > 1);
		CHECK(bElems > 0 && bElems <= (uint64_t)bflat.size());
		{
			NoteSoaReader rd;
			rd.reset(bflat.data(), bElems);
			std::vector<fvc6::Note> back;
			bool ok = true;
			for (uint64_t k = 0; k < bNotes && ok; ++k) {
				NoteSoaNote q{};
				if (!rd.next(q)) { ok = false; break; }
				back.push_back(fvc6::makeNote(q.pos, q.dur, q.idx, q.type, q.lane));
			}
			if (!rd.ok || rd.at != bElems) ok = false;
			if (ok) ok = sameNotes(big, back);
			CHECK(ok);
		}
		// Malformed normal SOA slots with a valid outer CRC and file hash
		// must fail decode paths cleanly.
		{
			std::vector<uint8_t> bad = bigBytes;
			const size_t off = (size_t)bpf.offsets[0];
			fvc6::ParsedFileShardRecord hrec;
			CHECK(fvc6::parseHybridShardRecord(bad.data() + off,
				(size_t)be.compressedBytes, hrec));
			CHECK(hrec.hybrid && hrec.normalBody && hrec.normalBodyBytes >= 8);
			// First normal slot claims a STREAM block with more slots than the
			// stored normal area holds.
			const uint64_t badBits = fvc6::bitsOf(noteSoaDouble(kNoteSoaTagStream | 1000000ull));
			const size_t bodyRel = (size_t)(hrec.normalBody - bad.data());
			for (int k = 0; k < 8; ++k)
				bad[bodyRel + (size_t)k] = (uint8_t)((badBits >> (8 * k)) & 0xFFu);
			const size_t prefixLen = (size_t)(hrec.normalBody - (bad.data() + off)) - 2u;
			uint16_t crc = fvc6::crc16Update(0xFFFFu, bad.data() + off, prefixLen);
			crc = fvc6::crc16Update(crc, hrec.normalBody, (size_t)hrec.bodyBytes);
			bad[off + prefixLen] = (uint8_t)(crc & 0xFFu);
			bad[off + prefixLen + 1] = (uint8_t)(crc >> 8);
			fvc6::FileHeader fh;
			std::memcpy(&fh, bad.data(), sizeof(fh));
			fh.bodyHash = fvc6::fnv1a(bad.data() + sizeof(fvc6::FileHeader),
				bad.size() - sizeof(fvc6::FileHeader));
			std::memcpy(bad.data(), &fh, sizeof(fh));
			fvc6::ParsedFile bpfBad;
			CHECK(fvc6::parseFile(bad.data(), bad.size(), bpfBad));
			std::vector<fvc6::Note> out;
			CHECK(!fvc6::decodeFileShard(bad.data() + off, (size_t)be.compressedBytes,
				bpfBad.dir[0], out));
			out.assign(2, fvc6::makeNote(0.0, 0.0, 0, 0, 0));
			CHECK(!fvc6::decodeFile(bad.data(), bad.size(), out));
			CHECK(out.empty());
			uint64_t ecBad = 5;
			CHECK(!fvc6::decodeFileStreamSoaInPlace(bad.data(), bad.size(), bflat.data(),
				(uint64_t)bflat.size(), ecBad, 64, true));
			CHECK(ecBad == 0);
		}
	}

	// Mixed shard where the dense part is smaller than the chunk limit and the
	// normal part is larger: flushNormals must never write past the dense cap.
	{
		std::vector<fvc6::Note> mixed;
		mixed.reserve(428);
		for (int i = 0; i < 128; ++i)
			mixed.push_back(fvc6::makeNote(i * 0.001, 0.0, 0, 0, 0));
		for (int i = 0; i < 300; ++i)
			mixed.push_back(fvc6::makeNote(0.25 + i * 0.0005, 0.01,
				(uint32_t)(i % 4), 0, (uint32_t)(i % 2)));
		std::vector<uint8_t> mixedBytes;
		CHECK(fvc6::encodeFile(mixed.data(), mixed.size(), mixedBytes));
		fvc6::ParsedFile mpf;
		CHECK(fvc6::parseFile(mixedBytes.data(), mixedBytes.size(), mpf));
		CHECK(mpf.hdr.shardCount == 1 && mpf.hdr.noteCount == mixed.size());
		const fvc6::DirEntry& me = mpf.dir[0];
		CHECK(me.normalCount > me.denseCount && me.denseCount > 0 && me.denseCount < 200);
		std::vector<fvc6::Note> got;
		ChunkCollect mcc;
		mcc.pf = &mpf;
		mcc.out = &got;
		uint64_t mn = 0;
		uint32_t ms = 0;
		CHECK(fvc6::decodeFileStreamChunked(mixedBytes.data(), mixedBytes.size(),
			chunkCollectVisit, &mcc, 200, &mn, &ms));
		CHECK(sameNotes(mixed, got));
		CHECK(mn == mixed.size() && ms == 1 && mcc.maxChunk <= 200);
	}
}

static void testBwtChordRowsFusedAndStreaming() {
	// Constant-count chord rows with BWT gap positions: dense-only hybrid
	// shard. Exercises mode 0x83 row parsing, fused buffered/inline decode,
	// parallel chunk emit, split cursors, and the rolling chunk stream.
	const size_t chord = 4;
	const size_t rows = 50000;
	const size_t n = rows * chord;
	const int64_t gaps[3] = { 1000000LL, 3000000LL, 5000000LL };
	std::vector<fvc6::Note> notes;
	notes.reserve(n);
	int64_t tick = 100000000000LL;
	uint32_t seed = 0x12345678u;
	for (size_t r = 0; r < rows; ++r) {
		tick += gaps[r % 3];
		const double pos = fvc6::posOfTick(tick);
		for (size_t k = 0; k < chord; ++k) {
			seed = seed * 1664525u + 1013904223u;
			const uint32_t idx = (seed >> 24) % 3u;
			notes.push_back(fvc6::makeNote(pos, 0.0, idx, 0u, 1u));
		}
	}
	std::vector<uint8_t> bytes;
	CHECK(fvc6::encodeFile(notes.data(), notes.size(), bytes));
	fvc6::ParsedFile pf;
	CHECK(fvc6::parseFile(bytes.data(), bytes.size(), pf));
	CHECK(pf.hdr.shardCount == 1 && pf.hdr.noteCount == n);
	CHECK(pf.dir[0].normalCount == 0 && pf.dir[0].denseCount == n);
	fvc6::ParsedFileShardRecord rec, drec;
	CHECK(fvc6::parseHybridShardRecord(bytes.data() + (size_t)pf.offsets[0],
		(size_t)pf.dir[0].compressedBytes, rec));
	CHECK(rec.hybrid && rec.denseCount == n && rec.denseBody != nullptr);
	CHECK(fvc6::parseFileShardRecord(rec.denseBody, (size_t)rec.denseBodyBytes, drec));
	CHECK(drec.meta.flags == (uint8_t)(fvc6::kFlagPosRow | fvc6::kFlagPosTick));
	CHECK(drec.meta.idxBytes > 0 && drec.meta.laneBytes == 0
		&& drec.meta.durBytes == 0 && drec.meta.typeBytes == 0);
	const size_t metaBytes = fvc6::constMetaBytes(drec.meta.constMask);
	const uint8_t* ps = drec.body + metaBytes;
	const uint8_t* pend = ps + (size_t)drec.meta.posBytes;
	{
		const uint8_t* p = ps;
		int64_t pfd = 0;
		uint64_t pr = 0;
		uint8_t mode = 0;
		CHECK(fvc6::getSVar(p, pend, pfd) && fvc6::getVar(p, pend, pr));
		CHECK(pr == rows && p < pend);
		if (p < pend) mode = *p;
		CHECK(mode == 0x83u);
	}
	int64_t baseTick = 0;
	CHECK(fvc6::tickOfPos(drec.meta.basePos, baseTick));
	fvc6::FusedRowTicks ri;
	CHECK(fvc6::parseBwtRowTicks(ps, (size_t)drec.meta.posBytes, n, baseTick, ri));
	CHECK(ri.constCount && ri.rowCount == chord && ri.ticks.size() == rows
		&& ri.starts.empty());

	std::vector<fvc6::Note> out(n);
	fvc6::FusedShardDecoder fused;
	CHECK(fvc6::initFusedFileShard(drec, drec.meta.basePos, fused, nullptr, 0, false) == 1);
	CHECK(fused.decodeAll(out.data()));
	CHECK(sameNotes(notes, out));
	fvc6::FusedShardDecoder fusedInline;
	CHECK(fvc6::initFusedFileShard(drec, drec.meta.basePos, fusedInline, nullptr, 0, true) == 1);
	out.assign(n, fvc6::makeNote(0.0, 0.0, 0u, 0u, 0u));
	CHECK(fusedInline.decodeAll(out.data()));
	CHECK(sameNotes(notes, out));
	fvc6::FusedShardDecoder par;
	CHECK(fvc6::initFusedFileShard(drec, drec.meta.basePos, par, nullptr, 0, false) == 1);
	out.assign(n, fvc6::makeNote(0.0, 0.0, 0u, 0u, 0u));
	CHECK(par.decodeAllParallel(out.data(), 2));
	CHECK(sameNotes(notes, out));
	out.assign(n, fvc6::makeNote(0.0, 0.0, 0u, 0u, 0u));
	CHECK(fvc6::decodeFileShardBodyTo(drec, drec.meta.basePos, nullptr, 0, out.data()));
	CHECK(sameNotes(notes, out));
	std::vector<fvc6::Note> full;
	CHECK(fvc6::decodeFile(bytes.data(), bytes.size(), full));
	CHECK(sameNotes(notes, full));

	// Inline split cursor with bounds inside a row of four notes.
	{
		fvc6::FusedShardDecoder split;
		CHECK(fvc6::initFusedFileShard(drec, drec.meta.basePos, split, nullptr, 0, true) == 1);
		fvc6::FusedShardDecoder::DecodeCursor c = split.initialCursor();
		CHECK(split.advanceCursorTo(c, 10001) && c.at == 10001);
		std::vector<fvc6::Note> slice(n - 10001);
		CHECK(split.decodeChunkRange(slice.data(), 10001, 150001, c));
		CHECK(c.at == 150001);
		CHECK(split.decodeChunkRange(slice.data(), 10001, n, c));
		CHECK(split.finishCursor(c) && c.at == n);
		bool same = true;
		for (size_t i = 10001; i < n && same; ++i) {
			const fvc6::Note& a = slice[i - 10001];
			const fvc6::Note& b = notes[i];
			same = fvc6::bitsOf(a.pos) == fvc6::bitsOf(b.pos)
				&& fvc6::bitsOf(a.dur) == fvc6::bitsOf(b.dur)
				&& a.idx == b.idx && a.kindLo == b.kindLo;
		}
		CHECK(same);
	}

	// Chunk stream with small chunks (rolling dense cursor) and one chunk
	// large enough to use the parallel dense-only emit path.
	{
		std::vector<fvc6::Note> got;
		ChunkCollect cc;
		cc.pf = &pf;
		cc.out = &got;
		uint64_t cn = 0;
		uint32_t cs = 0;
		CHECK(fvc6::decodeFileStreamChunked(bytes.data(), bytes.size(), chunkCollectVisit, &cc,
			65536, &cn, &cs));
		CHECK(sameNotes(notes, got));
		CHECK(cn == n && cs == 1 && cc.chunks == 4 && cc.maxChunk == 65536);
		got.clear();
		ChunkCollect pc;
		pc.pf = &pf;
		pc.out = &got;
		CHECK(fvc6::decodeFileStreamChunked(bytes.data(), bytes.size(), chunkCollectVisit, &pc,
			(1u << 20), &cn, &cs));
		CHECK(sameNotes(notes, got));
		CHECK(pc.chunks == 1 && pc.maxChunk == n);
	}

	// All-constant fields on a BWT chord row shard: checks constant index and
	// lane values are kept (they are stored only once in the shard header).
	{
		const size_t smallRows = 512;
		const size_t smallN = smallRows * chord;
		std::vector<fvc6::Note> cnotes;
		cnotes.reserve(smallN);
		int64_t ctick = 200000000000LL;
		for (size_t r = 0; r < smallRows; ++r) {
			ctick += (r & 1u) ? 2000000LL : 1000000LL;
			const double pos = fvc6::posOfTick(ctick);
			for (size_t k = 0; k < chord; ++k)
				cnotes.push_back(fvc6::makeNote(pos, 0.0, 2u, 5u, 3u));
		}
		std::vector<uint8_t> cbytes;
		CHECK(fvc6::encodeFile(cnotes.data(), cnotes.size(), cbytes));
		fvc6::ParsedFile cpf;
		CHECK(fvc6::parseFile(cbytes.data(), cbytes.size(), cpf));
		CHECK(cpf.hdr.shardCount == 1 && cpf.dir[0].denseCount == smallN);
		fvc6::ParsedFileShardRecord crec, cdrec;
		CHECK(fvc6::parseHybridShardRecord(cbytes.data() + (size_t)cpf.offsets[0],
			(size_t)cpf.dir[0].compressedBytes, crec));
		CHECK(fvc6::parseFileShardRecord(crec.denseBody, (size_t)crec.denseBodyBytes, cdrec));
		CHECK(cdrec.meta.constMask == 0x0Fu);
		CHECK(cdrec.meta.idxBytes == 0 && cdrec.meta.laneBytes == 0
			&& cdrec.meta.durBytes == 0 && cdrec.meta.typeBytes == 0);
		fvc6::FusedShardDecoder cf;
		CHECK(fvc6::initFusedFileShard(cdrec, cdrec.meta.basePos, cf, nullptr, 0, false) == 1);
		std::vector<fvc6::Note> cout(smallN);
		CHECK(cf.decodeAll(cout.data()));
		CHECK(sameNotes(cnotes, cout));
		fvc6::FusedShardDecoder cfi;
		CHECK(fvc6::initFusedFileShard(cdrec, cdrec.meta.basePos, cfi, nullptr, 0, true) == 1);
		cout.assign(smallN, fvc6::makeNote(0.0, 0.0, 0u, 0u, 0u));
		CHECK(cfi.decodeAll(cout.data()));
		CHECK(sameNotes(cnotes, cout));
		std::vector<fvc6::Note> cgot;
		CHECK(fvc6::decodeFile(cbytes.data(), cbytes.size(), cgot));
		CHECK(sameNotes(cnotes, cgot));
	}
}

static void testMalformedBwtAndPaletteHeaders() {
	// A wrapped gap-palette delta must not turn into a smaller second gap.
	{
		std::vector<uint8_t> pos;
		fvc6::putSVar(pos, 0);
		fvc6::putVar(pos, 300u);
		pos.push_back(0x83u);
		fvc6::putVar(pos, 1u);
		fvc6::putVar(pos, 2u);
		fvc6::putVar(pos, 2u);
		fvc6::putVar(pos, ~0ull);
		fvc6::putVar(pos, 0u);
		std::vector<uint8_t> stream;
		fvc6::ArithCoder ac;
		ac.encInit(stream);
		std::vector<uint8_t> ranks(299, 1u);
		fvc6::bwtWriteGapRanks(ac, ranks, 2);
		ac.encFlush();
		pos.insert(pos.end(), stream.begin(), stream.end());
		fvc6::FusedRowTicks ri;
		CHECK(!fvc6::parseBwtRowTicks(pos.data(), pos.size(), 300, 0, ri));
	}
	// Explicit LZP palette deltas wider than one byte must be rejected.
	{
		std::vector<uint8_t> lzp;
		lzp.push_back(fvc6::kPlaneLzpMode);
		lzp.push_back((uint8_t)(0x40u | 1u));
		fvc6::putVar(lzp, 1u);
		fvc6::putVar(lzp, ~0ull);
		fvc6::putVar(lzp, 1u);
		fvc6::putVar(lzp, 0u);
		lzp.push_back(0u);
		std::vector<uint8_t> ids(2, 0xFFu);
		CHECK(!fvc6::decodeLzpImplicitIds(lzp.data(), lzp.size(), 2, ids.data()));
	}
}

int main() {
	std::setvbuf(stdout, nullptr, _IONBF, 0);
	testRoundTrip();
	testAdaptiveAnd63Bit();
	testConstantShards();
	testSoaPlanes();
	testSoaRangeCoder();
	testIndexPlaneLzp();
	testPlaneMatchesAndLagSearch();
	testOrder1RansAndStreamCompat();
	testMatchModeFileRoundTrip();
	testRansModeFusedRoundTrip();
	testSeekTables();
	testLegacyShardHeaders();
	testDurationRle();
	testTickPositions();
	testTickEdgePaths();
	testDeterministicOutput();
	testAdaptiveDecodeThreads();
	testCompressionBudget();
	testCorruption();
	testEmpty();
	testStore();
	testStreamingDecode();
	testHybridPartsAndInPlace();
	testBwtChordRowsFusedAndStreaming();
	testMalformedBwtAndPaletteHeaders();
	if (gFailures) {
		std::printf("%d/%d checks failed\n", gFailures, gChecks);
		return 1;
	}
	std::printf("all %d checks passed\n", gChecks);
	return 0;
}
