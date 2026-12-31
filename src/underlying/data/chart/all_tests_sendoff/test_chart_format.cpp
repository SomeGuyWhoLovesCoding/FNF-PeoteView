#define _CRT_SECURE_NO_WARNINGS
#include "../include/chart_format.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <vector>

static int gChecks = 0;
static int gFailures = 0;
#define CHECK(cond) do { ++gChecks; if (!(cond)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++gFailures; } } while (0)

static fvc8::Note mk(double pos, double dur, uint32_t idx, uint32_t type, uint32_t lane) {
	fvc8::Note n;
	n.pos = pos; n.dur = dur; n.idx = idx; n.setKind(type, lane);
	return n;
}
static bool noteEq(const fvc8::Note& a, const fvc8::Note& b) {
	return fvc8::dblBits(a.pos) == fvc8::dblBits(b.pos)
		&& fvc8::dblBits(a.dur) == fvc8::dblBits(b.dur)
		&& a.idx == b.idx && a.kindLo == b.kindLo;
}
static std::vector<fvc8::Note> sortedNotes(std::vector<fvc8::Note> v) {
	std::stable_sort(v.begin(), v.end(), [](const fvc8::Note& a, const fvc8::Note& b) {
		return a.pos < b.pos;
	});
	return v;
}
static bool notesEq(const std::vector<fvc8::Note>& a, const std::vector<fvc8::Note>& b) {
	if (a.size() != b.size()) return false;
	for (size_t i = 0; i < a.size(); ++i)
		if (!noteEq(a[i], b[i])) return false;
	return true;
}
static void writeU64Bytes(std::vector<uint8_t>& b, size_t at, uint64_t v) {
	std::memcpy(b.data() + at, &v, 8);
}
static void writeU32Bytes(std::vector<uint8_t>& b, size_t at, uint32_t v) {
	std::memcpy(b.data() + at, &v, 4);
}
static void writeF64Bytes(std::vector<uint8_t>& b, size_t at, double d) {
	const uint64_t v = fvc8::dblBits(d);
	std::memcpy(b.data() + at, &v, 8);
}

static uint64_t findIndexEntryRaw(const std::vector<uint8_t>& d, uint32_t lane, uint32_t type, uint32_t idx) {
	if (d.size() < fvc8::kHeaderBytes) return 0;
	const uint64_t lr = fvc8::getU64(d.data() + fvc8::kHeaderLaneRootOffset);
	if (lr == 0 || lr > d.size() - 8) return 0;
	const uint64_t lc = fvc8::getU64(d.data() + lr);
	for (uint64_t li = 0; li < lc; ++li) {
		const uint64_t le = lr + fvc8::kTableHeaderBytes + li * fvc8::kLaneEntryBytes;
		if (le + fvc8::kLaneEntryBytes > d.size()) return 0;
		if (fvc8::getU32(d.data() + le) != lane) continue;
		const uint64_t to = fvc8::getU64(d.data() + le + 8);
		if (to > d.size() - 8) return 0;
		const uint64_t tc = fvc8::getU64(d.data() + to);
		for (uint64_t ti = 0; ti < tc; ++ti) {
			const uint64_t te = to + fvc8::kTableHeaderBytes + ti * fvc8::kTypeEntryBytes;
			if (te + fvc8::kTypeEntryBytes > d.size()) return 0;
			if (fvc8::getU32(d.data() + te) != type) continue;
			const uint64_t io = fvc8::getU64(d.data() + te + 8);
			if (io > d.size() - 8) return 0;
			const uint64_t ic = fvc8::getU64(d.data() + io);
			for (uint64_t ii = 0; ii < ic; ++ii) {
				const uint64_t ie = io + fvc8::kTableHeaderBytes + ii * fvc8::kIndexEntryBytes;
				if (ie + fvc8::kIndexEntryBytes > d.size()) return 0;
				if (fvc8::getU32(d.data() + ie) == idx) return ie;
			}
		}
	}
	return 0;
}
static uint32_t leafIdOfRaw(const std::vector<uint8_t>& d, uint32_t lane, uint32_t type, uint32_t idx) {
	const uint64_t ie = findIndexEntryRaw(d, lane, type, idx);
	if (ie == 0) return 0xFFFFFFFFu;
	return fvc8::getU32(d.data() + ie + 4);
}
static bool shardAtRaw(const std::vector<uint8_t>& d, uint32_t nth, uint64_t& off, uint64_t& bytes) {
	if (d.size() < fvc8::kHeaderBytes) return false;
	const uint64_t table = fvc8::getU64(d.data() + fvc8::kHeaderShardTableOffset);
	if (table == 0) return false;
	const uint64_t count = fvc8::getU64(d.data() + fvc8::kHeaderShardCountOffset);
	if (nth >= count) return false;
	if (table + (uint64_t)(nth + 1) * fvc8::kShardEntryBytes > d.size()) return false;
	const uint64_t at = table + (uint64_t)nth * fvc8::kShardEntryBytes;
	off = fvc8::getU64(d.data() + at);
	bytes = fvc8::getU64(d.data() + at + 8);
	return off <= d.size() && bytes <= d.size() - off;
}
static double posMsAt(const std::vector<uint8_t>& d, uint64_t shardOff, uint64_t noteCount,
		uint32_t leafBytes, uint64_t noteIndex) {
	const uint64_t posStart = shardOff + fvc8::kShardHeaderBytes + noteCount * leafBytes;
	return fvc8::getF64(d.data() + posStart + noteIndex * 8);
}

static void testConstants() {
	CHECK(sizeof(fvc8::kMagic) == 16);
	CHECK(std::memcmp(fvc8::kMagic, "FVC8-SOA-SHARD13", 16) == 0);
	CHECK(fvc8::kVersion == 13);
	CHECK(fvc8::kHeaderBytes == 96);
	CHECK(fvc8::kShardHeaderBytes == 32);
	CHECK(fvc8::leafIdBytesForCount(0) == 1u);
	CHECK(fvc8::leafIdBytesForCount(256) == 1u);
	CHECK(fvc8::leafIdBytesForCount(257) == 2u);
	CHECK(fvc8::leafIdBytesForCount(65536) == 2u);
	CHECK(fvc8::leafIdBytesForCount(65537) == 4u);
	CHECK(fvc8::shardPayloadBytes(4, 0, false, 1) == 32 + 4 + 32);
	CHECK(fvc8::shardPayloadBytes(4, 2, true, 1) == 32 + 4 + 32 + 16 + 1);
	CHECK(fvc8::shardPayloadBytes(4, 0, false, 2) == 32 + 8 + 32);
	CHECK(fvc8::shardPayloadBytes(9, 9, true, 2) == 32 + 18 + 72 + 72 + 2);
}

static std::vector<fvc8::Note> layoutNotes() {
	return {
		mk(2.5, 0.0, 0, 0, 0),
		mk(0.25, 0.0, 1, 0, 0),
		mk(0.50, 0.125, 1, 0, 0),
		mk(0.75, 0.5, 1, 0, 0),
		mk(1.00, 0.25, 1, 0, 0),
		mk(1.25, 0.0, 1, 0, 0),
		mk(0.25, 0.0, 2, 0, 0),
		mk(0.5, 0.0, 0, 1, 0),
		mk(0.125, 0.0625, 1, 0, 1)
	};
}

static void testLayoutAndShardContents() {
	const std::vector<fvc8::Note> notes = layoutNotes();
	std::vector<uint8_t> d;
	CHECK(fvc8::encodeFile(notes, d));
	CHECK(d.size() >= fvc8::kHeaderBytes);
	CHECK(std::memcmp(d.data(), fvc8::kMagic, 16) == 0);
	uint16_t ver = 0, hb = 0;
	std::memcpy(&ver, d.data() + fvc8::kHeaderVersionOffset, 2);
	std::memcpy(&hb, d.data() + fvc8::kHeaderHeaderBytesOffset, 2);
	CHECK(ver == fvc8::kVersion && hb == fvc8::kHeaderBytes);
	CHECK(fvc8::getU32(d.data() + fvc8::kHeaderFlagsOffset) == 0u);
	CHECK(fvc8::getU64(d.data() + fvc8::kHeaderTotalBytesOffset) == (uint64_t)d.size());
	CHECK(fvc8::getU64(d.data() + fvc8::kHeaderTotalNotesLoOffset) == notes.size());
	CHECK(fvc8::getU64(d.data() + fvc8::kHeaderTotalNotesHiOffset) == 0ull);
	CHECK(fvc8::getU64(d.data() + fvc8::kHeaderRegularNotesOffset) == notes.size());
	CHECK(fvc8::getU64(d.data() + fvc8::kHeaderShardCountOffset) == 3ull);
	CHECK(fvc8::getU64(d.data() + fvc8::kHeaderSpamOffset) == 0ull);
	CHECK(fvc8::getU64(d.data() + fvc8::kHeaderSpamCountOffset) == 0ull);
	CHECK(fvc8::getU64(d.data() + fvc8::kHeaderLaneRootOffset) == (uint64_t)fvc8::kHeaderBytes);

	const uint64_t laneRoot = fvc8::getU64(d.data() + fvc8::kHeaderLaneRootOffset);
	const uint64_t shardTable = fvc8::getU64(d.data() + fvc8::kHeaderShardTableOffset);
	CHECK(shardTable != 0ull);
	CHECK(fvc8::getU64(d.data() + laneRoot) == 2ull);
	const uint64_t lane0Entry = laneRoot + fvc8::kTableHeaderBytes;
	const uint64_t lane1Entry = lane0Entry + fvc8::kLaneEntryBytes;
	CHECK(fvc8::getU32(d.data() + lane0Entry) == 0u);
	CHECK(fvc8::getU32(d.data() + lane0Entry + 4) == 0u);
	CHECK(fvc8::getU32(d.data() + lane1Entry) == 1u);
	const uint64_t typeTable0 = fvc8::getU64(d.data() + lane0Entry + 8);
	const uint64_t typeTable1 = fvc8::getU64(d.data() + lane1Entry + 8);
	CHECK(typeTable0 != 0 && typeTable1 != 0 && typeTable0 != typeTable1);
	CHECK(fvc8::getU64(d.data() + typeTable0) == 2ull);
	CHECK(fvc8::getU32(d.data() + typeTable0 + fvc8::kTableHeaderBytes) == 0u);
	CHECK(fvc8::getU32(d.data() + typeTable0 + fvc8::kTableHeaderBytes + fvc8::kTypeEntryBytes) == 1u);
	CHECK(fvc8::getU64(d.data() + typeTable1) == 1ull);
	CHECK(leafIdOfRaw(d, 0, 0, 0) == 0u);
	CHECK(leafIdOfRaw(d, 0, 0, 1) == 1u);
	CHECK(leafIdOfRaw(d, 0, 0, 2) == 2u);
	CHECK(leafIdOfRaw(d, 0, 1, 0) == 3u);
	CHECK(leafIdOfRaw(d, 1, 0, 1) == 4u);
	CHECK(findIndexEntryRaw(d, 0, 0, 3) == 0);
	const uint64_t i0 = findIndexEntryRaw(d, 0, 0, 0);
	const uint64_t i1 = findIndexEntryRaw(d, 0, 0, 1);
	CHECK(i0 != 0 && i1 != 0 && fvc8::getU32(d.data() + i1) == 1u);

	uint64_t off = 0, bytes = 0;
	CHECK(shardAtRaw(d, 0, off, bytes));
	CHECK(bytes == 32 + 6 * 1 + 6 * 8 + 3 * 8 + 1);
	CHECK(fvc8::getU64(d.data() + off + 0) == 0ull);
	CHECK(fvc8::getU64(d.data() + off + 8) == 6ull);
	CHECK(fvc8::getU64(d.data() + off + 16) == 1ull);
	CHECK(fvc8::getU64(d.data() + off + 24) == 1ull);
	const uint64_t sec0Off = off;
	CHECK(d[(size_t)(off + 32)] == 4u);
	CHECK(d[(size_t)(off + 33)] == 1u);
	CHECK(d[(size_t)(off + 34)] == 2u);
	CHECK(d[(size_t)(off + 35)] == 1u);
	CHECK(d[(size_t)(off + 36)] == 3u);
	CHECK(d[(size_t)(off + 37)] == 1u);
	CHECK(posMsAt(d, off, 6, 1, 0) == 125.0);
	CHECK(posMsAt(d, off, 6, 1, 1) == 250.0);
	CHECK(posMsAt(d, off, 6, 1, 2) == 250.0);
	CHECK(posMsAt(d, off, 6, 1, 3) == 500.0);
	CHECK(posMsAt(d, off, 6, 1, 4) == 500.0);
	CHECK(posMsAt(d, off, 6, 1, 5) == 750.0);
	const uint64_t sec0Dur = off + 32 + 6 + 6 * 8;
	CHECK(fvc8::getF64(d.data() + sec0Dur) == 0.0625);
	CHECK(fvc8::getF64(d.data() + sec0Dur + 8) == 0.125);
	CHECK(fvc8::getF64(d.data() + sec0Dur + 16) == 0.5);
	CHECK(d[(size_t)(off + bytes - 1)] == 0x29u);

	CHECK(shardAtRaw(d, 1, off, bytes));
	CHECK(bytes == 32 + 2 * 1 + 2 * 8 + 1 * 8 + 1);
	CHECK(fvc8::getU64(d.data() + off + 0) == 1ull);
	CHECK(fvc8::getU64(d.data() + off + 8) == 2ull);
	CHECK(fvc8::getU64(d.data() + off + 16) == 1ull);
	CHECK(fvc8::getU64(d.data() + off + 24) == 1ull);
	CHECK(d[(size_t)(off + 32)] == 1u && d[(size_t)(off + 33)] == 1u);
	CHECK(posMsAt(d, off, 2, 1, 0) == 1000.0);
	CHECK(posMsAt(d, off, 2, 1, 1) == 1250.0);
	CHECK(fvc8::getF64(d.data() + off + 32 + 2 + 2 * 8) == 0.25);
	CHECK(d[(size_t)(off + bytes - 1)] == 0x01u);

	CHECK(shardAtRaw(d, 2, off, bytes));
	CHECK(bytes == 32 + 1 * 1 + 1 * 8);
	CHECK(fvc8::getU64(d.data() + off + 0) == 2ull);
	CHECK(fvc8::getU64(d.data() + off + 8) == 1ull);
	CHECK(fvc8::getU64(d.data() + off + 16) == 0ull);
	CHECK(fvc8::getU64(d.data() + off + 24) == 1ull);
	CHECK(d[(size_t)(off + 32)] == 0u);
	CHECK(posMsAt(d, off, 1, 1, 0) == 2500.0);

	uint32_t shardCount = 0;
	uint64_t total = 0;
	CHECK(fvc8::parseFile(d.data(), d.size(), shardCount, total));
	CHECK(shardCount == 3u && total == (uint64_t)notes.size());

	const std::vector<fvc8::Note> want = sortedNotes(notes);
	std::vector<fvc8::Note> out;
	CHECK(fvc8::decodeFile(d.data(), d.size(), out));
	CHECK(notesEq(out, want));
	CHECK(want[1].pos == 0.25 && want[1].idx == 1 && want[2].pos == 0.25 && want[2].idx == 2);
	CHECK(want[3].pos == 0.5 && want[3].idx == 1 && want[4].pos == 0.5 && want[4].type() == 1);
	CHECK(!fvc8::parseFile(d.data(), (size_t)sec0Off, shardCount, total));
}

static void testOneSecondBoundaries() {
	std::vector<fvc8::Note> notes = {
		mk(0.5, 0.0, 4, 2, 3),
		mk(0.999, 0.0, 4, 2, 3),
		mk(1.0, 0.5, 4, 2, 3),
		mk(1.5, 0.0, 4, 2, 3),
		mk(1.999, 0.25, 4, 2, 3),
		mk(2.0, 0.0, 4, 2, 3)
	};
	std::vector<uint8_t> d;
	CHECK(fvc8::encodeFile(notes, d));
	uint32_t sc = 0;
	uint64_t total = 0;
	CHECK(fvc8::parseFile(d.data(), d.size(), sc, total));
	CHECK(sc == 3u && total == 6ull);
	uint64_t off = 0, bytes = 0;
	CHECK(shardAtRaw(d, 0, off, bytes));
	CHECK(fvc8::getU64(d.data() + off) == 0ull && fvc8::getU64(d.data() + off + 8) == 2ull);
	CHECK(fvc8::getU64(d.data() + off + 16) == 0ull);
	CHECK(fvc8::getU64(d.data() + off + 24) == 1ull);
	CHECK(bytes == 32 + 2 + 16);
	CHECK(posMsAt(d, off, 2, 1, 0) == 500.0);
	CHECK(posMsAt(d, off, 2, 1, 1) == 999.0);
	CHECK(shardAtRaw(d, 1, off, bytes));
	CHECK(fvc8::getU64(d.data() + off) == 1ull && fvc8::getU64(d.data() + off + 8) == 3ull);
	CHECK(fvc8::getU64(d.data() + off + 16) == 1ull);
	CHECK(bytes == 32 + 3 + 24 + 16 + 1);
	CHECK(posMsAt(d, off, 3, 1, 0) == 1000.0);
	CHECK(posMsAt(d, off, 3, 1, 1) == 1500.0);
	CHECK(posMsAt(d, off, 3, 1, 2) == 1999.0);
	CHECK(fvc8::getF64(d.data() + off + 32 + 3 + 3 * 8) == 0.5);
	CHECK(fvc8::getF64(d.data() + off + 32 + 3 + 3 * 8 + 8) == 0.25);
	CHECK(d[(size_t)(off + bytes - 1)] == 0x05u);
	CHECK(shardAtRaw(d, 2, off, bytes));
	CHECK(fvc8::getU64(d.data() + off) == 2ull && fvc8::getU64(d.data() + off + 8) == 1ull);
	CHECK(fvc8::getU64(d.data() + off + 16) == 0ull && bytes == 32 + 1 + 8);
	CHECK(posMsAt(d, off, 1, 1, 0) == 2000.0);
	std::vector<fvc8::Note> out;
	CHECK(fvc8::decodeFile(d.data(), d.size(), out));
	CHECK(notesEq(out, sortedNotes(notes)));
}

static void testEmptyAndNormalize() {
	std::vector<uint8_t> d;
	CHECK(fvc8::encodeFile(std::vector<fvc8::Note>(), d));
	CHECK(d.size() == fvc8::kHeaderBytes);
	uint32_t sc = 123;
	uint64_t total = 99;
	CHECK(fvc8::parseFile(d.data(), d.size(), sc, total));
	CHECK(sc == 0u && total == 0ull);
	CHECK(fvc8::getU64(d.data() + fvc8::kHeaderLaneRootOffset) == 0ull);
	CHECK(fvc8::getU64(d.data() + fvc8::kHeaderShardTableOffset) == 0ull);
	CHECK(fvc8::getU64(d.data() + fvc8::kHeaderSpamOffset) == 0ull);
	CHECK(fvc8::getU64(d.data() + fvc8::kHeaderSpamCountOffset) == 0ull);
	std::vector<fvc8::Note> notes;
	CHECK(fvc8::decodeFile(d.data(), d.size(), notes) && notes.empty());

	std::vector<fvc8::Note> mixed = {
		mk(-1.0, -2.0, 1, 0, 0),
		mk(std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity(), 2, 0, 0),
		mk(1.0, std::numeric_limits<double>::quiet_NaN(), 3, 0, 0)
	};
	std::vector<uint8_t> norm;
	CHECK(fvc8::encodeFile(mixed, norm));
	std::vector<fvc8::Note> out;
	CHECK(fvc8::decodeFile(norm.data(), norm.size(), out));
	CHECK(out.size() == 3u);
	for (const fvc8::Note& n : out) {
		CHECK(n.dur == 0.0);
		if (n.idx == 3u) CHECK(n.pos == 1.0);
		else CHECK(n.pos == 0.0 && (n.idx == 1u || n.idx == 2u));
	}

	std::vector<fvc8::Note> badIdx = { mk(0.5, 0.0, 0xFFFFFFFFu, 0, 0) };
	CHECK(!fvc8::encodeFile(badIdx, d));
}

static bool rejects(const std::vector<uint8_t>& b) {
	std::vector<fvc8::Note> out;
	uint32_t sc = 0;
	uint64_t total = 0;
	if (fvc8::parseFile(b.data(), b.size(), sc, total)) return false;
	if (fvc8::decodeFile(b.data(), b.size(), out)) return false;
	return true;
}

static void testLeafWidths() {
	std::vector<fvc8::Note> notes;
	for (uint32_t i = 0; i < 257; ++i)
		notes.push_back(mk((double)i / 1024.0, (i % 7u == 0u) ? 0.125 : 0.0, i, 0, 0));
	std::vector<uint8_t> d;
	CHECK(fvc8::encodeFile(notes, d));
	std::vector<fvc8::Note> out;
	CHECK(fvc8::decodeFile(d.data(), d.size(), out));
	CHECK(notesEq(out, sortedNotes(notes)));
	uint64_t off = 0, bytes = 0;
	CHECK(shardAtRaw(d, 0, off, bytes));
	CHECK(fvc8::getU64(d.data() + off + 24) == 2ull);
	CHECK(bytes == fvc8::shardPayloadBytes(257, 37, true, 2));
	std::vector<uint8_t> bad = d;
	writeU64Bytes(bad, (size_t)(off + 24), 3ull);
	CHECK(!fvc8::decodeFile(bad.data(), bad.size(), out));
	bad = d;
	const uint16_t badId = 999u;
	std::memcpy(bad.data() + off + fvc8::kShardHeaderBytes, &badId, 2);
	CHECK(!fvc8::decodeFile(bad.data(), bad.size(), out));
}

static void testCorruptionRejected() {
	const std::vector<fvc8::Note> notes = layoutNotes();
	std::vector<uint8_t> good;
	CHECK(fvc8::encodeFile(notes, good));
	{
		std::vector<uint8_t> b = good;
		b.resize(b.size() + 8u, 0u);
		writeU64Bytes(b, fvc8::kHeaderTotalBytesOffset, (uint64_t)b.size());
		CHECK(rejects(b));
	}
	CHECK(rejects(std::vector<uint8_t>()));
	CHECK(rejects(std::vector<uint8_t>(good.begin(), good.begin() + 10)));
	CHECK(rejects(std::vector<uint8_t>(good.begin(), good.begin() + (long)(good.size() / 2))));
	{
		std::vector<uint8_t> b = good; b.pop_back();
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good; b.push_back(0);
		CHECK(rejects(b));
	}
	for (size_t i = 0; i < 16; i += 5) {
		std::vector<uint8_t> b = good; b[i] ^= 0x1u;
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good; b[fvc8::kHeaderVersionOffset] = 12;
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good; b[fvc8::kHeaderFlagsOffset] = 1;
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		writeU64Bytes(b, fvc8::kHeaderTotalBytesOffset, fvc8::getU64(b.data() + fvc8::kHeaderTotalBytesOffset) - 1);
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		writeU64Bytes(b, fvc8::kHeaderTotalNotesLoOffset, fvc8::getU64(b.data() + fvc8::kHeaderTotalNotesLoOffset) + 1);
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		writeU64Bytes(b, fvc8::kHeaderTotalNotesHiOffset, 1ull);
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		writeU64Bytes(b, fvc8::kHeaderSpamOffset, fvc8::kHeaderBytes);
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		writeU64Bytes(b, fvc8::kHeaderSpamCountOffset, 1ull);
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		writeU64Bytes(b, fvc8::kHeaderRegularNotesOffset, notes.size() - 1);
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		writeU64Bytes(b, fvc8::kHeaderLaneRootOffset, 1ull);
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		writeU64Bytes(b, fvc8::kHeaderShardTableOffset, 1ull);
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> empty;
		CHECK(fvc8::encodeFile({}, empty));
		std::vector<uint8_t> b = empty;
		writeU64Bytes(b, fvc8::kHeaderShardCountOffset, 1ull);
		CHECK(rejects(b));
		b = empty;
		writeU64Bytes(b, fvc8::kHeaderLaneRootOffset, fvc8::kHeaderBytes);
		CHECK(rejects(b));
		b = empty;
		writeU64Bytes(b, fvc8::kHeaderShardTableOffset, fvc8::kHeaderBytes);
		CHECK(rejects(b));
	}

	uint64_t off = 0, bytes = 0;
	CHECK(shardAtRaw(good, 0, off, bytes));
	const uint64_t pos0 = off + fvc8::kShardHeaderBytes + 6;
	const uint64_t dur0 = pos0 + 6 * 8;
	{
		std::vector<uint8_t> b = good;
		writeU64Bytes(b, (size_t)(off + 8), 7ull);
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		writeU64Bytes(b, (size_t)(off + 16), 0ull);
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		writeU64Bytes(b, (size_t)(off + 16), 2ull);
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		writeU64Bytes(b, (size_t)(off + 24), 3ull);
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		b[(size_t)(off + 32)] = 5u;
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		b[(size_t)(off + bytes - 1)] |= 0x10u;
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		writeF64Bytes(b, (size_t)pos0, 1000.0);
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		writeF64Bytes(b, (size_t)pos0, 600.0);
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		writeF64Bytes(b, (size_t)pos0, std::numeric_limits<double>::quiet_NaN());
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		writeU64Bytes(b, (size_t)dur0, 0ull);
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		writeU64Bytes(b, (size_t)dur0, 0x7FF0000000000000ull);
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		writeU64Bytes(b, (size_t)(off + 0), 5ull);
		CHECK(rejects(b));
	}
	uint64_t off2 = 0, bytes2 = 0;
	CHECK(shardAtRaw(good, 2, off2, bytes2));
	{
		std::vector<uint8_t> b = good;
		writeU64Bytes(b, (size_t)(off2 + 16), 1ull);
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		writeU64Bytes(b, (size_t)(off2 + 8), bytes2 - 1);
		CHECK(rejects(b));
	}

	std::vector<fvc8::Note> nine;
	for (int i = 0; i < 9; ++i)
		nine.push_back(mk(0.0625 * (i + 1), (i % 2 == 0) ? 0.25 : 0.0, 0, 0, 0));
	std::vector<uint8_t> nineBytes;
	CHECK(fvc8::encodeFile(nine, nineBytes));
	uint64_t noff = 0, nbytes = 0;
	CHECK(shardAtRaw(nineBytes, 0, noff, nbytes));
	CHECK(nbytes == 32 + 9 * 1 + 9 * 8 + 5 * 8 + 2);
	CHECK(nineBytes[(size_t)(noff + nbytes - 1)] == 0x01u);
	{
		std::vector<uint8_t> b = nineBytes;
		b[(size_t)(noff + nbytes - 1)] |= 0x04u;
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		b[(size_t)(off + bytes - 1)] |= 0x80u;
		CHECK(rejects(b));
	}
}

static void testHierarchyTableCorruption() {
	const std::vector<fvc8::Note> notes = layoutNotes();
	std::vector<uint8_t> good;
	CHECK(fvc8::encodeFile(notes, good));
	const uint64_t lr = fvc8::getU64(good.data() + fvc8::kHeaderLaneRootOffset);
	const uint64_t lane0 = lr + fvc8::kTableHeaderBytes;
	const uint64_t lane1 = lane0 + fvc8::kLaneEntryBytes;
	const uint64_t typeTable0 = fvc8::getU64(good.data() + lane0 + 8);
	const uint64_t typeTable1 = fvc8::getU64(good.data() + lane1 + 8);
	const uint64_t type0 = typeTable0 + fvc8::kTableHeaderBytes;
	const uint64_t type1 = type0 + fvc8::kTypeEntryBytes;
	const uint64_t indexTable0 = fvc8::getU64(good.data() + type0 + 8);
	const uint64_t idx0 = indexTable0 + fvc8::kTableHeaderBytes;
	const uint64_t idx1 = idx0 + fvc8::kIndexEntryBytes;
	const uint64_t idx2 = idx1 + fvc8::kIndexEntryBytes;
	const uint64_t shardTable = fvc8::getU64(good.data() + fvc8::kHeaderShardTableOffset);
	CHECK(shardTable != 0);

	{
		std::vector<uint8_t> b = good;
		const uint64_t i0 = findIndexEntryRaw(b, 0, 0, 0);
		CHECK(i0 != 0);
		writeU32Bytes(b, (size_t)i0, 3u);
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		writeU64Bytes(b, (size_t)lr, 0ull);
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		writeU64Bytes(b, (size_t)lr, 1000000ull);
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		writeU32Bytes(b, (size_t)(lane0 + 4), 1u);
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		writeU32Bytes(b, (size_t)lane0, 256u);
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		writeU32Bytes(b, (size_t)lane1, 0u);
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		writeU64Bytes(b, (size_t)typeTable0, 0ull);
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		writeU32Bytes(b, (size_t)(type0 + 4), 1u);
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		writeU32Bytes(b, (size_t)type0, fvc8::kMaxType + 1u);
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		writeU32Bytes(b, (size_t)type1, 0u);
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		writeU32Bytes(b, (size_t)idx1, 0u);
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		writeU32Bytes(b, (size_t)idx2, 0xFFFFFFFFu);
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		writeU32Bytes(b, (size_t)(idx1 + 4), 0u);
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		writeU32Bytes(b, (size_t)(idx1 + 4), 7u);
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		writeU64Bytes(b, (size_t)(idx1 + 8), 1ull);
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		writeU64Bytes(b, (size_t)(type1 + 8), (uint64_t)b.size() + 16);
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		writeU64Bytes(b, (size_t)(type1 + 8), 0ull);
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		writeU64Bytes(b, fvc8::kHeaderShardTableOffset, 0ull);
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		writeU64Bytes(b, (size_t)shardTable, (uint64_t)b.size() + 8);
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		writeU64Bytes(b, (size_t)(shardTable + 8), 12ull);
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		std::memcpy(b.data() + shardTable + fvc8::kShardEntryBytes,
			b.data() + shardTable, fvc8::kShardEntryBytes);
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		writeU64Bytes(b, (size_t)(shardTable + 2 * fvc8::kShardEntryBytes),
			fvc8::getU64(b.data() + shardTable));
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		writeU64Bytes(b, (size_t)(lane1 + 8), typeTable0);
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		writeU64Bytes(b, (size_t)(lane1 + 8), typeTable1);
		writeU64Bytes(b, (size_t)typeTable1, shardTable);
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		writeU64Bytes(b, (size_t)(shardTable + 2 * fvc8::kShardEntryBytes + 8), 0ull);
		CHECK(rejects(b));
	}
	{
		const std::vector<uint8_t> j = {'F', 'V', 'C', '8'};
		CHECK(rejects(j));
	}
}

static void testFuzzRoundTrip() {
	uint64_t rng = 0x123456789ABCDEF0ull;
	auto next = [&]() -> uint64_t {
		rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
		return rng;
	};
	for (int round = 0; round < 24; ++round) {
		std::vector<fvc8::Note> notes;
		const size_t n = 1 + (size_t)(next() % 180u);
		for (size_t i = 0; i < n; ++i) {
			const double pos = 0.125 * (double)(next() % 160u);
			const double dur = (next() % 4u == 0u) ? 0.0625 * (double)(1u + next() % 32u) : 0.0;
			const uint32_t idx = (uint32_t)(next() % 12u == 0u ? (next() & 0xFFFFFFFEu) : next() % 9u);
			const uint32_t type = (uint32_t)(next() % 5u);
			const uint32_t lane = (uint32_t)(next() % 4u);
			notes.push_back(mk(pos, dur, idx, type, lane));
		}
		std::vector<uint8_t> d;
		CHECK(fvc8::encodeFile(notes, d));
		const std::vector<fvc8::Note> want = sortedNotes(notes);
		std::vector<fvc8::Note> out;
		CHECK(fvc8::decodeFile(d.data(), d.size(), out));
		CHECK(notesEq(out, want));
		uint32_t sc = 0;
		uint64_t total = 0;
		CHECK(fvc8::parseFile(d.data(), d.size(), sc, total));
		CHECK(total == (uint64_t)notes.size());

		std::vector<int64_t> secs;
		for (const fvc8::Note& note : notes) secs.push_back((int64_t)std::floor(fvc8::normPos(note.pos)));
		std::sort(secs.begin(), secs.end());
		secs.erase(std::unique(secs.begin(), secs.end()), secs.end());
		CHECK(sc == (uint32_t)secs.size());
	}
}

int main() {
	testConstants();
	testLayoutAndShardContents();
	testOneSecondBoundaries();
	testEmptyAndNormalize();
	testLeafWidths();
	testCorruptionRejected();
	testHierarchyTableCorruption();
	testFuzzRoundTrip();
	std::printf("test_chart_format: %d checks, %d failures\n", gChecks, gFailures);
	return gFailures == 0 ? 0 : 1;
}
