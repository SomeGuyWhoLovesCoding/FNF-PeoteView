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
	// Sparse notes with 1 s gaps: the short-gap rule was measured harmful
	// (2-8x larger files), so adaptive shards keep multi-second spans.
	{
		std::vector<fvc6::Note> notes = makeChart(40, 1.0, false);
		std::vector<uint8_t> bytes;
		CHECK(fvc6::encodeFile(notes.data(), notes.size(), bytes));
		fvc6::ParsedFile pf;
		CHECK(fvc6::parseFile(bytes.data(), bytes.size(), pf));
		CHECK(pf.hdr.shardCount > 0 && pf.hdr.shardCount < 40);
		uint64_t total = 0;
		for (uint32_t i = 0; i < pf.hdr.shardCount; ++i) {
			const fvc6::DirEntry& e = pf.dir[i];
			CHECK(e.spanUnits >= fvc6::kShardUnitsMin
				&& e.spanUnits <= fvc6::kShardUnitsLongMax);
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
		CHECK(pf.hdr.shardCount >= 1 && pf.hdr.shardCount <= notes.size());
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
		// One adaptive 4 s shard covers both notes and all buckets it spans.
		CHECK(gpf.hdr.shardCount == 1);
		CHECK(gpf.seekBaseSecond == 0);
		CHECK(gpf.seekOffsets.size() == 4);
		for (size_t b = 0; b < gpf.seekOffsets.size(); ++b)
			CHECK(gpf.seekOffsets[b] == gpf.offsets[0]);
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
	CHECK(pf.hdr.shardCount >= 1 && pf.hdr.shardCount <= 2);
	for (uint32_t i = 0; i < pf.hdr.shardCount; ++i) {
		CHECK((pf.dir[i].flags & fvc6::kFlagPosTick) != 0);
		CHECK((pf.dir[i].flags & fvc6::kFlagPosRow) != 0);
	}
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
	// A tick record with a valid recomputed CRC that decodes outside its
	// adaptive shard span must still be rejected.
	{
		std::vector<uint8_t> bad = bytes;
		const uint8_t* rec = bad.data() + pf.offsets[0];
		const uint8_t* rp = rec + 11;
		const uint8_t* recEnd = rec + pf.dir[0].compressedBytes;
		uint64_t nc = 0, posBytes = 0;
		CHECK(fvc6::getVar(rp, recEnd, nc));
		CHECK(fvc6::getVar(rp, recEnd, posBytes));
		const uint8_t constBits[5] = { 0, 8, 1, 4, 2 };
		for (int k = 1; k < 5; ++k) {
			if (!(pf.dir[0].constMask & constBits[k])) {
				uint64_t sz = 0;
				CHECK(fvc6::getVar(rp, recEnd, sz));
			}
		}
		const size_t crcOff = (size_t)(rp - rec);
		uint8_t* body = bad.data() + (size_t)pf.offsets[0] + crcOff + 2;
		const size_t bodyBytes = pf.dir[0].compressedBytes - crcOff - 2;
		uint8_t* posAt = body + fvc6::constMetaBytes(pf.dir[0].constMask);
		std::vector<uint8_t> oldV, newV;
		fvc6::putSVar(oldV, 500000000000LL);
		fvc6::putSVar(newV, -500000000000LL);
		CHECK(oldV.size() == newV.size());
		std::memcpy(posAt, newV.data(), newV.size());
		uint16_t crc = fvc6::crc16Update(0xFFFFu, rec, crcOff);
		crc = fvc6::crc16Update(crc, body, bodyBytes);
		bad[(size_t)pf.offsets[0] + crcOff] = (uint8_t)(crc & 0xFFu);
		bad[(size_t)pf.offsets[0] + crcOff + 1] = (uint8_t)(crc >> 8);
		fvc6::FileHeader fh;
		std::memcpy(&fh, bad.data(), sizeof(fh));
		fh.bodyHash = fvc6::fnv1a(bad.data() + sizeof(fvc6::FileHeader), bad.size() - sizeof(fvc6::FileHeader));
		std::memcpy(bad.data(), &fh, sizeof(fh));
		fvc6::ParsedFile bp;
		CHECK(fvc6::parseFile(bad.data(), bad.size(), bp));
		std::vector<fvc6::Note> badOut;
		CHECK(!fvc6::decodeFileShard(bad.data() + pf.offsets[0], bp.dir[0].compressedBytes,
			bp.dir[0], badOut));
		badOut.assign(3, fvc6::makeNote(0.0, 0.0, 0, 0, 0));
		CHECK(!fvc6::decodeFile(bad.data(), bad.size(), badOut));
		CHECK(badOut.empty());
	}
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

static void testDeterministicOutput() {
	std::vector<fvc6::Note> notes = makeChart(12000, 0.075, true);
	std::vector<uint8_t> one, four, all;
	CHECK(fvc6::encodeFile(notes.data(), notes.size(), one, 1));
	CHECK(fvc6::encodeFile(notes.data(), notes.size(), four, 4));
	CHECK(fvc6::encodeFile(notes.data(), notes.size(), all));
	CHECK(one == four);
	CHECK(one == all);
	CHECK(one.size() == 23841);
	CHECK(fvc6::fnv1a(one.data(), one.size()) == 0x700407c8d7a1f224ull);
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
			std::vector<fvc6::Note> buf(pf.dir[i].noteCount);
			std::memset(buf.data(), 0xA5, buf.size() * sizeof(fvc6::Note));
			CHECK(fvc6::decodeFileShardBodyTo(rec, pf.dir[i].basePos(),
				gdur, pf.globalDurBits.size(), buf.data()));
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

	// Dense-chart fused profile: unique constant-gap ticks, 0x60 duration
	// RLE, implicit LZP index/lane planes, constant type.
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
		const fvc6::DirEntry& e = pf.dir[0];
		CHECK(e.flags == (uint8_t)(fvc6::kFlagPosRow | fvc6::kFlagPosTick));
		CHECK(e.constMask == 0x02u);
		CHECK(e.noteCount == notes.size());
		fvc6::ParsedFileShardRecord rec;
		CHECK(fvc6::fileShardRecordFromDir(pf, bytes.data(), 0, rec));
		const size_t metaBytes = fvc6::constMetaBytes(e.constMask);
		const uint8_t* ps = rec.body + metaBytes;
		const uint8_t* ds = ps + e.posBytes;
		const uint8_t* is = ds + e.durBytes;
		const uint8_t* ls = is + e.idxBytes;
		int64_t firstDelta = 0;
		uint64_t gap = 0;
		CHECK(fvc6::parseConstTickSingleRows(ps, e.posBytes, notes.size(), firstDelta, gap));
		CHECK(ds[0] == 0x60u);
		CHECK(fvc6::isImplicitLzpPlane(is, e.idxBytes));
		CHECK(fvc6::isImplicitLzpPlane(ls, e.laneBytes));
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

		// Malformed fused-profile records with valid checksums must fail in
		// both whole-file and streaming decode.
		const size_t recOff = (size_t)pf.offsets[0];
		const uint8_t* rp = bytes.data() + recOff + 11;
		const uint8_t* rend = bytes.data() + bytes.size();
		uint64_t tmp = 0;
		CHECK(fvc6::getVar(rp, rend, tmp)); // noteCount
		CHECK(fvc6::getVar(rp, rend, tmp)); // posBytes
		const uint8_t constBits[5] = { 0, 8, 1, 4, 2 };
		for (int k = 1; k < 5; ++k) {
			if (!(e.constMask & constBits[k])) CHECK(fvc6::getVar(rp, rend, tmp));
		}
		const size_t crcOff = (size_t)(rp - bytes.data());
		const size_t bodyOff = crcOff + 2;
		CHECK(bodyOff == (size_t)(rec.body - bytes.data()));
		auto refresh = [&](std::vector<uint8_t>& f) {
			const size_t crcRel = crcOff - recOff;
			uint16_t crc = fvc6::crc16Update(0xFFFFu, f.data() + recOff, crcRel);
			crc = fvc6::crc16Update(crc, f.data() + bodyOff,
				e.compressedBytes - crcRel - 2);
			f[recOff + crcRel] = (uint8_t)(crc & 0xFFu);
			f[recOff + crcRel + 1] = (uint8_t)(crc >> 8);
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
			const uint8_t* end = ps + e.posBytes;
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
			// Duration RLE run id outside the palette.
			const uint8_t* p = ds + 2 + (size_t)ds[1] * 8u;
			const uint8_t* end = ds + e.durBytes;
			uint64_t runs = 0, runLen = 0;
			CHECK(fvc6::getVar(p, end, runs));
			CHECK(fvc6::getVar(p, end, runLen));
			CHECK(p < end);
			std::vector<uint8_t> bad = bytes;
			bad[(size_t)(p - bytes.data())] = ds[1];
			expectRejected(bad);
		}
		{
			// Implicit LZP index mismatch count overruns the bitstream.
			const uint8_t* p = is + 2;
			const uint8_t* end = is + e.idxBytes;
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
			const uint8_t* end = ls + e.laneBytes;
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
	// All-zero field values use width 0 and keep only the position stream.
	{
		std::vector<fvc6::Note> notes;
		for (int i = 0; i < 64; ++i)
			notes.push_back(fvc6::makeNote((double)i * 0.5, 0.0, 0u, 0u, 0u));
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
	// A slice below 1024 notes keeps 128-note chunks; at 1024 notes it uses 256-note chunks.
	{
		std::vector<fvc6::Note> belowSlice;
		for (int i = 0; i < 1023; ++i)
			belowSlice.push_back(fvc6::makeNote((double)i * 0.25, 0.0, 0u, 0u, 0u));
		fvc6::SoaBlock sb;
		CHECK(sb.buildFromNotes(belowSlice.data(), belowSlice.size(), 0, true));
		const double* d = sb.flatDoubles();
		CHECK(d != nullptr);
		if (!d) return;
		CHECK(noteSoaCmdKind(d[0]) == kNoteSoaCmdRange);
		CHECK(noteSoaRangeCountBits(noteSoaBits(d[0])) == 128u);
		NoteSoaReader rd;
		rd.reset(d, sb.elemCount());
		for (const fvc6::Note& want : belowSlice) {
			NoteSoaNote q;
			CHECK(rd.next(q));
			CHECK(fvc6::bitsOf(q.pos) == fvc6::bitsOf(want.pos));
		}
		CHECK(rd.ok && rd.at == sb.elemCount() && rd.ranges == 8u);
	}
	{
		std::vector<fvc6::Note> large;
		for (int i = 0; i < 1024; ++i)
			large.push_back(fvc6::makeNote((double)i * 0.25, 0.0, 0u, 0u, 0u));
		fvc6::SoaBlock sb;
		CHECK(sb.buildFromNotes(large.data(), large.size(), 0, true));
		CHECK(sb.elemCount() < large.size());
		const double* d = sb.flatDoubles();
		CHECK(d != nullptr);
		if (!d) return;
		CHECK(noteSoaCmdKind(d[0]) == kNoteSoaCmdRange);
		CHECK(noteSoaRangeCountBits(noteSoaBits(d[0])) == 256u);
		NoteSoaReader rd;
		rd.reset(d, sb.elemCount());
		for (const fvc6::Note& want : large) {
			NoteSoaNote q;
			CHECK(rd.next(q));
			CHECK(fvc6::bitsOf(q.pos) == fvc6::bitsOf(want.pos));
		}
		CHECK(rd.ok && rd.at == sb.elemCount() && rd.ranges == 4u);
	}
	// 1025 notes use four 256-note chunks plus a count-1 tail.
	{
		std::vector<fvc6::Note> notes;
		for (int i = 0; i < 1025; ++i)
			notes.push_back(fvc6::makeNote((double)i * 0.25, 0.0, 0u, 0u, 0u));
		fvc6::SoaBlock sb;
		CHECK(sb.buildFromNotes(notes.data(), notes.size(), 0, true));
		NoteSoaReader rd;
		rd.reset(sb.flatDoubles(), sb.elemCount());
		for (const fvc6::Note& want : notes) {
			NoteSoaNote q;
			CHECK(rd.next(q));
			CHECK(fvc6::bitsOf(q.pos) == fvc6::bitsOf(want.pos));
		}
		CHECK(rd.ok && rd.at == sb.elemCount() && rd.ranges == 5u);
	}
	// The 1024-note threshold uses the whole slice, not one slab.
	{
		std::vector<fvc6::Note> notes;
		for (int i = 0; i < 512; ++i) {
			notes.push_back(fvc6::makeNote((double)i * 0.5, 0.0, 0u, 0u, 0u));
			notes.push_back(fvc6::makeNote((double)i * 0.5 + 0.25, 0.0, 1u, 0u, 0u));
		}
		fvc6::SoaBlock sb;
		CHECK(sb.buildFromNotes(notes.data(), notes.size(), 0, true));
		const double* d = sb.flatDoubles();
		CHECK(d != nullptr);
		if (!d) return;
		CHECK(noteSoaCmdKind(d[0]) == kNoteSoaCmdRange);
		CHECK(noteSoaRangeCountBits(noteSoaBits(d[0])) == 256u);
		NoteSoaReader rd;
		rd.reset(d, sb.elemCount());
		for (const fvc6::Note& want : notes) {
			NoteSoaNote q;
			CHECK(rd.next(q));
			CHECK(fvc6::bitsOf(q.pos) == fvc6::bitsOf(want.pos));
			CHECK(q.idx == want.idx);
		}
		CHECK(rd.ok && rd.at == sb.elemCount() && rd.ranges == 4u);
	}
	// A sustain-heavy 256-note chunk uses the high slot byte and stays one 256-note block.
	{
		std::vector<fvc6::Note> notes;
		for (int i = 0; i < 1024; ++i)
			notes.push_back(fvc6::makeNote((double)i * 0.25, 0.5, 0u, 0u, 0u));
		fvc6::SoaBlock sb;
		CHECK(sb.buildFromNotes(notes.data(), notes.size(), 0, true));
		CHECK(sb.elemCount() < notes.size() * 2u);
		const double* d = sb.flatDoubles();
		CHECK(d != nullptr);
		if (!d) return;
		CHECK(noteSoaCmdKind(d[0]) == kNoteSoaCmdRange);
		CHECK(noteSoaRangeCountBits(noteSoaBits(d[0])) == 256u);
		CHECK(noteSoaRangeSlotsBits(noteSoaBits(d[0])) > 255u);
		NoteSoaReader rd;
		rd.reset(d, sb.elemCount());
		for (const fvc6::Note& want : notes) {
			NoteSoaNote q;
			CHECK(rd.next(q));
			CHECK(fvc6::bitsOf(q.pos) == fvc6::bitsOf(want.pos));
			CHECK(fvc6::bitsOf(q.dur) == fvc6::bitsOf(want.dur));
		}
		CHECK(rd.ok && rd.at == sb.elemCount() && rd.ranges == 4u);
	}
	// A 256-note chunk can carry a full 255-symbol palette with exact positions.
	{
		std::vector<fvc6::Note> notes;
		int64_t tick = 0;
		for (int c = 0; c < 4; ++c) {
			for (int j = 0; j < 256; ++j) {
				if (!(c == 0 && j == 0)) tick += (j == 0) ? 1 : (int64_t)j;
				notes.push_back(fvc6::makeNote(fvc6::posOfTick(tick), 0.0, 0u, 0u, 0u));
			}
		}
		fvc6::SoaBlock sb;
		CHECK(sb.buildFromNotes(notes.data(), notes.size(), 0, true));
		const double* d = sb.flatDoubles();
		CHECK(d != nullptr);
		if (!d) return;
		CHECK(noteSoaCmdKind(d[0]) == kNoteSoaCmdRange);
		CHECK(noteSoaRangeCountBits(noteSoaBits(d[0])) == 256u);
		NoteSoaReader rd;
		rd.reset(d, sb.elemCount());
		for (const fvc6::Note& want : notes) {
			NoteSoaNote q;
			CHECK(rd.next(q));
			CHECK(fvc6::bitsOf(q.pos) == fvc6::bitsOf(want.pos));
			CHECK(q.dur == 0.0);
		}
		CHECK(rd.ok && rd.at == sb.elemCount() && rd.ranges == 4u);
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
		CHECK(noteSoaRangeSlotsBits(noteSoaRangeMeta(256u, 300u, 1u)) == 300u);
		bad.assign(1u, hdr(256u, 0u, 0u));
		rd.reset(bad.data(), bad.size());
		CHECK(!rd.ok);
		bad.assign(1u, hdr(256u, 65535u, 0u));
		rd.reset(bad.data(), bad.size());
		CHECK(!rd.ok);
		bad.assign(1u, hdr(256u, 1u, 2u));
		std::memset(p, 0, sizeof(p));
		setSlot(bad, 0u, p);
		rd.reset(bad.data(), bad.size());
		CHECK(!rd.ok);
		bad.assign(2u, hdr(256u, 256u, 0u));
		std::memset(p, 0, sizeof(p));
		setSlot(bad, 0u, p);
		setSlot(bad, 1u, p);
		rd.reset(bad.data(), bad.size());
		CHECK(!rd.ok);
		CHECK(rd.entries_.empty());
	}
}

static void testAdaptiveAnd63Bit() {
	// Adaptive spans: a 2 s repetitive run gets a ~2 s shard, while a later
	// irregular section gets the 4 s fallback; all spans stay on the grid.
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
			CHECK(pf.dir[i].noteCount == 50000);
			if (i + 1 < pf.hdr.shardCount) CHECK(pf.dir[i].spanUnits == 4); // 0.5 s
			else CHECK(pf.dir[i].spanUnits >= fvc6::kShardUnitsMin
				&& pf.dir[i].spanUnits <= fvc6::kShardUnitsLongMax);
		}
		CHECK(bytes.size() <= 47200);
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
	// One 4 s shard with notes before, inside, and after the requested second:
	// the seek path must compact only the middle range and keep exact bits.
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
		CHECK(pf.hdr.shardCount == 1);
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

int main() {
	std::setvbuf(stdout, nullptr, _IONBF, 0);
	testRoundTrip();
	testAdaptiveAnd63Bit();
	testConstantShards();
	testSoaPlanes();
	testSoaRangeCoder();
	testIndexPlaneLzp();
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
	if (gFailures) {
		std::printf("%d/%d checks failed\n", gFailures, gChecks);
		return 1;
	}
	std::printf("all %d checks passed\n", gChecks);
	return 0;
}
