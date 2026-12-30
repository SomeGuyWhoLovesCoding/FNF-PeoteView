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
	std::sort(v.begin(), v.end(), [](const fvc8::Note& a, const fvc8::Note& b) {
		if (fvc8::dblBits(a.pos) != fvc8::dblBits(b.pos)) return a.pos < b.pos;
		if (a.kindLo != b.kindLo) return a.kindLo < b.kindLo;
		if (a.idx != b.idx) return a.idx < b.idx;
		return fvc8::dblBits(a.dur) < fvc8::dblBits(b.dur);
	});
	return v;
}
static bool notesEq(const std::vector<fvc8::Note>& a, const std::vector<fvc8::Note>& b) {
	if (a.size() != b.size()) return false;
	for (size_t i = 0; i < a.size(); ++i)
		if (!noteEq(a[i], b[i])) return false;
	return true;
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
static bool findIndexRaw(const std::vector<uint8_t>& d, uint32_t lane, uint32_t type, uint32_t idx,
		uint32_t& shardCount, uint64_t& shardTableOff) {
	const uint64_t ie = findIndexEntryRaw(d, lane, type, idx);
	if (ie == 0) return false;
	shardCount = fvc8::getU32(d.data() + ie + 4);
	shardTableOff = fvc8::getU64(d.data() + ie + 8);
	return true;
}
static bool shardAtRaw(const std::vector<uint8_t>& d, uint32_t lane, uint32_t type, uint32_t idx,
		uint32_t nth, uint64_t& off, uint64_t& bytes) {
	uint32_t sc = 0;
	uint64_t table = 0;
	if (!findIndexRaw(d, lane, type, idx, sc, table)) return false;
	if (nth >= sc) return false;
	if (table + (uint64_t)(nth + 1) * fvc8::kShardEntryBytes > d.size()) return false;
	const uint64_t at = table + (uint64_t)nth * fvc8::kShardEntryBytes;
	off = fvc8::getU64(d.data() + at);
	bytes = fvc8::getU64(d.data() + at + 8);
	return off <= d.size() && bytes <= d.size() - off;
}

static void testConstants() {
	CHECK(sizeof(fvc8::kMagic) == 16);
	CHECK(std::memcmp(fvc8::kMagic, "FVC8", 4) == 0);
	CHECK(fvc8::kVersion == 12);
	CHECK(fvc8::kHeaderBytes == 96);
	CHECK(fvc8::kShardHeaderBytes == 24);
	CHECK(fvc8::kSpamTrackStructBytes == 40);
	CHECK(fvc8::shardPayloadBytes(4, 0, false) == 24 + 32);
	CHECK(fvc8::shardPayloadBytes(4, 2, true) == 24 + 32 + 16 + 1);
	CHECK(fvc8::shardPayloadBytes(9, 9, true) == 24 + 72 + 72 + 2);
}

static std::vector<fvc8::Note> layoutNotes() {
	return {
		mk(2.5, 0.0, 0, 0, 0),       // lane0 type0 idx0, no durations
		mk(0.25, 0.0, 1, 0, 0),      // lane0 type0 idx1, sec0
		mk(0.50, 0.125, 1, 0, 0),
		mk(0.75, 0.5, 1, 0, 0),
		mk(1.00, 0.25, 1, 0, 0),     // lane0 type0 idx1, sec1
		mk(1.25, 0.0, 1, 0, 0),
		mk(0.25, 0.0, 2, 0, 0),      // lane0 type0 idx2
		mk(0.5, 0.0, 0, 1, 0),       // lane0 type1 idx0
		mk(0.125, 0.0625, 1, 0, 1)   // lane1 type0 idx1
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
	CHECK(fvc8::getU64(d.data() + fvc8::kHeaderShardCountOffset) == 6ull);
	CHECK(fvc8::getU64(d.data() + fvc8::kHeaderSpamOffset) == 0ull);
	CHECK(fvc8::getU64(d.data() + fvc8::kHeaderSpamCountOffset) == 0ull);
	CHECK(fvc8::getU64(d.data() + fvc8::kHeaderReservedOffset) == 0ull);
	const uint64_t laneRoot = fvc8::getU64(d.data() + fvc8::kHeaderLaneRootOffset);
	CHECK(laneRoot == fvc8::kHeaderBytes);
	CHECK(fvc8::getU64(d.data() + laneRoot) == 2ull); // lanes 0 and 1
	const uint64_t lane0Entry = laneRoot + fvc8::kTableHeaderBytes;
	CHECK(fvc8::getU32(d.data() + lane0Entry) == 0u);
	CHECK(fvc8::getU32(d.data() + lane0Entry + 4) == 0u);
	const uint64_t lane1Entry = lane0Entry + fvc8::kLaneEntryBytes;
	CHECK(fvc8::getU32(d.data() + lane1Entry) == 1u);
	const uint64_t typeTable0 = fvc8::getU64(d.data() + lane0Entry + 8);
	const uint64_t typeTable1 = fvc8::getU64(d.data() + lane1Entry + 8);
	CHECK(typeTable0 != 0 && typeTable1 != 0 && typeTable0 != typeTable1);
	CHECK(fvc8::getU64(d.data() + typeTable0) == 2ull); // lane0 types 0,1
	CHECK(fvc8::getU32(d.data() + typeTable0 + fvc8::kTableHeaderBytes) == 0u);
	CHECK(fvc8::getU32(d.data() + typeTable0 + fvc8::kTableHeaderBytes + fvc8::kTypeEntryBytes) == 1u);
	CHECK(fvc8::getU64(d.data() + typeTable1) == 1ull); // lane1 type0

	uint32_t sc = 0;
	uint64_t table = 0;
	CHECK(findIndexRaw(d, 0, 0, 0, sc, table) && sc == 1u);
	CHECK(findIndexRaw(d, 0, 0, 1, sc, table) && sc == 2u);
	CHECK(findIndexRaw(d, 0, 0, 2, sc, table) && sc == 1u);
	CHECK(findIndexRaw(d, 0, 1, 0, sc, table) && sc == 1u);
	CHECK(findIndexRaw(d, 1, 0, 1, sc, table) && sc == 1u);
	CHECK(!findIndexRaw(d, 0, 0, 3, sc, table));

	// Group lane0/type0/idx1, second 0: three positions, two durations.
	uint64_t off = 0, bytes = 0;
	CHECK(shardAtRaw(d, 0, 0, 1, 0, off, bytes));
	CHECK(bytes == 24 + 3 * 8 + 2 * 8 + 1);
	CHECK(fvc8::getU64(d.data() + off) == 0ull);
	CHECK(fvc8::getU64(d.data() + off + 8) == 3ull);
	CHECK(fvc8::getU64(d.data() + off + 16) == 1ull); // 8-byte hasDurations boolean
	CHECK(fvc8::getF64(d.data() + off + 24) == 250.0);
	CHECK(fvc8::getF64(d.data() + off + 32) == 500.0);
	CHECK(fvc8::getF64(d.data() + off + 40) == 750.0);
	CHECK(fvc8::getF64(d.data() + off + 48) == 0.125);
	CHECK(fvc8::getF64(d.data() + off + 56) == 0.5);
	CHECK(d[(size_t)(off + bytes - 1)] == 0x06u); // bits 1 and 2 set; bit-array at end
	CHECK(fvc8::getF64(d.data() + off + 24 + 3 * 8) == 0.125); // duration area starts after positions

	// Second 1 shard.
	CHECK(shardAtRaw(d, 0, 0, 1, 1, off, bytes));
	CHECK(bytes == 24 + 2 * 8 + 1 * 8 + 1);
	CHECK(fvc8::getU64(d.data() + off) == 1ull);
	CHECK(fvc8::getU64(d.data() + off + 8) == 2ull);
	CHECK(fvc8::getU64(d.data() + off + 16) == 1ull);
	CHECK(fvc8::getF64(d.data() + off + 24) == 1000.0);
	CHECK(fvc8::getF64(d.data() + off + 32) == 1250.0);
	CHECK(fvc8::getF64(d.data() + off + 40) == 0.25); // duration value stored as-is
	CHECK(d[(size_t)(off + bytes - 1)] == 0x01u); // bit 0 set

	// Shard with no durations: no bit-array, shard ends after positions.
	CHECK(shardAtRaw(d, 0, 0, 0, 0, off, bytes));
	CHECK(bytes == 24 + 8);
	CHECK(fvc8::getU64(d.data() + off) == 2ull);
	CHECK(fvc8::getU64(d.data() + off + 8) == 1ull);
	CHECK(fvc8::getU64(d.data() + off + 16) == 0ull); // 8-byte boolean says no durations
	CHECK(fvc8::getF64(d.data() + off + 24) == 2500.0);
	CHECK(shardAtRaw(d, 0, 0, 2, 0, off, bytes) && bytes == 24 + 8);
	CHECK(shardAtRaw(d, 0, 1, 0, 0, off, bytes) && bytes == 24 + 8);
	CHECK(shardAtRaw(d, 1, 0, 1, 0, off, bytes));
	CHECK(bytes == 24 + 8 + 8 + 1);
	CHECK(fvc8::getU64(d.data() + off + 16) == 1ull);
	CHECK(fvc8::getF64(d.data() + off + 24) == 125.0);
	CHECK(fvc8::getF64(d.data() + off + 32) == 0.0625);
	CHECK(d[(size_t)(off + bytes - 1)] == 0x01u);

	// API metadata.
	uint32_t shardCount = 0;
	fvc8::U128 total;
	CHECK(fvc8::parseFile(d.data(), d.size(), shardCount, total));
	CHECK(shardCount == 6u && total == (uint64_t)notes.size());
	fvc8::DirEntry e;
	CHECK(fvc8::dirEntryAt(d.data(), d.size(), 0, e));
	CHECK(e.lane == 0u && e.type == 0u && e.index == 0u && e.sec == 2 && e.noteCount == 1ull);
	CHECK(e.firstPosMs == 2500.0 && e.lastPosMs == 2500.0);
	fvc8::ShardStats st;
	CHECK(fvc8::parseShardHeader(d.data() + e.payloadOffset, (size_t)e.payloadBytes, st));
	CHECK(st.sec == 2 && st.noteCount == 1ull && !st.hasDurations && st.durationCount == 0ull);
	CHECK(e.payloadBytes == fvc8::shardPayloadBytes(st.noteCount, st.durationCount, st.hasDurations));
	CHECK(fvc8::dirEntryAt(d.data(), d.size(), 1, e));
	CHECK(e.lane == 0u && e.type == 0u && e.index == 1u && e.sec == 0 && e.noteCount == 3ull);
	CHECK(!fvc8::dirEntryAt(d.data(), d.size(), 6, e));
	CHECK(!fvc8::parseShardHeader(d.data() + e.payloadOffset, 12, st));

	std::vector<fvc8::Note> out;
	CHECK(fvc8::decodeFile(d.data(), d.size(), out));
	CHECK(notesEq(sortedNotes(out), sortedNotes(notes)));
	std::vector<fvc8::Note> compact;
	std::vector<fvc8::SpamTrack> tracks;
	CHECK(fvc8::decodeFileCompact(d.data(), d.size(), compact, tracks));
	CHECK(tracks.empty());
	CHECK(notesEq(sortedNotes(compact), sortedNotes(notes)));
	std::vector<fvc8::SpamTrack> spam;
	CHECK(fvc8::parseFileSpamTracks(d.data(), d.size(), spam) && spam.empty());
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
	uint64_t table = 0;
	CHECK(findIndexRaw(d, 3, 2, 4, sc, table) && sc == 3u);
	uint64_t off = 0, bytes = 0;
	CHECK(shardAtRaw(d, 3, 2, 4, 0, off, bytes));
	CHECK(fvc8::getU64(d.data() + off) == 0ull && fvc8::getU64(d.data() + off + 8) == 2ull);
	CHECK(fvc8::getU64(d.data() + off + 16) == 0ull);
	CHECK(bytes == 24 + 16);
	CHECK(fvc8::getF64(d.data() + off + 24) == 500.0);
	CHECK(fvc8::getF64(d.data() + off + 32) == 999.0);
	CHECK(shardAtRaw(d, 3, 2, 4, 1, off, bytes));
	CHECK(fvc8::getU64(d.data() + off) == 1ull && fvc8::getU64(d.data() + off + 8) == 3ull);
	CHECK(fvc8::getU64(d.data() + off + 16) == 1ull);
	CHECK(bytes == 24 + 24 + 16 + 1); // positions, two durations, one bit byte
	CHECK(fvc8::getF64(d.data() + off + 24) == 1000.0);
	CHECK(fvc8::getF64(d.data() + off + 32) == 1500.0);
	CHECK(fvc8::getF64(d.data() + off + 40) == 1999.0);
	CHECK(fvc8::getF64(d.data() + off + 48) == 0.5);
	CHECK(fvc8::getF64(d.data() + off + 56) == 0.25);
	CHECK(d[(size_t)(off + bytes - 1)] == 0x05u);
	CHECK(shardAtRaw(d, 3, 2, 4, 2, off, bytes));
	CHECK(fvc8::getU64(d.data() + off) == 2ull && fvc8::getU64(d.data() + off + 8) == 1ull);
	CHECK(fvc8::getU64(d.data() + off + 16) == 0ull && bytes == 24 + 8);
	CHECK(fvc8::getF64(d.data() + off + 24) == 2000.0);
	std::vector<fvc8::Note> out;
	CHECK(fvc8::decodeFile(d.data(), d.size(), out));
	CHECK(notesEq(sortedNotes(out), sortedNotes(notes)));
}

static void testEmptyAndSpamOnly() {
	std::vector<uint8_t> d;
	CHECK(fvc8::encodeFile(std::vector<fvc8::Note>(), d));
	CHECK(d.size() == fvc8::kHeaderBytes);
	uint32_t sc = 123;
	fvc8::U128 total(9, 9);
	CHECK(fvc8::parseFile(d.data(), d.size(), sc, total));
	CHECK(sc == 0u && total == 0ull);
	CHECK(fvc8::getU64(d.data() + fvc8::kHeaderLaneRootOffset) == 0ull);
	CHECK(fvc8::getU64(d.data() + fvc8::kHeaderSpamOffset) == 0ull);
	std::vector<fvc8::Note> notes;
	std::vector<fvc8::SpamTrack> tracks;
	CHECK(fvc8::decodeFile(d.data(), d.size(), notes) && notes.empty());
	CHECK(fvc8::decodeFileCompact(d.data(), d.size(), notes, tracks) && notes.empty() && tracks.empty());
	CHECK(fvc8::parseFileSpamTracks(d.data(), d.size(), tracks) && tracks.empty());

	fvc8::SpamTrack t;
	t.basePos = 2.0; t.step = 0.00001; t.dur = 0.125; t.count = 32; t.idx = 5; t.setKind(3, 1);
	std::vector<uint8_t> f;
	CHECK(fvc8::encodeFileWithTracks({}, std::vector<fvc8::SpamTrack>{ t }, f));
	CHECK(f.size() == fvc8::kHeaderBytes + fvc8::kSpamTrackStructBytes);
	CHECK(fvc8::parseFile(f.data(), f.size(), sc, total));
	CHECK(sc == 0u && total == 32ull);
	CHECK(fvc8::getU64(f.data() + fvc8::kHeaderLaneRootOffset) == 0ull);
	CHECK(fvc8::getU64(f.data() + fvc8::kHeaderSpamOffset) == fvc8::kHeaderBytes);
	CHECK(fvc8::getU64(f.data() + fvc8::kHeaderSpamCountOffset) == 1ull);
	CHECK(fvc8::parseFileSpamTracks(f.data(), f.size(), tracks));
	CHECK(tracks.size() == 1u && tracks[0].count == 32u && tracks[0].idx == 5u
		&& tracks[0].type() == 3u && tracks[0].lane() == 1u);
	CHECK(fvc8::decodeFileCompact(f.data(), f.size(), notes, tracks));
	CHECK(notes.empty() && tracks.size() == 1u && tracks[0].count == 32u);
	std::vector<fvc8::Note> full;
	CHECK(fvc8::decodeFile(f.data(), f.size(), full));
	CHECK(full.size() == 32u);
	for (size_t i = 0; i < full.size(); ++i) {
		CHECK(fvc8::dblBits(full[i].pos) == fvc8::dblBits(fvc8::spamTrackPos(2.0, 0.00001, i)));
		CHECK(full[i].dur == 0.125 && full[i].idx == 5u && full[i].type() == 3u && full[i].lane() == 1u);
	}
}

static void testSpamAutoDetectAndExplicit() {
	const uint64_t M = 20000ull;
	const double step = std::ldexp(1.0, -16);
	std::vector<fvc8::Note> all;
	all.push_back(mk(0.25, 0.0, 0, 0, 0));
	for (uint64_t i = 0; i < M; ++i)
		all.push_back(mk(fvc8::spamTrackPos(4.0, step, i), 0.25, 2, 1, 1));
	all.push_back(mk(6.0, 0.5, 3, 0, 2));
	std::vector<uint8_t> f;
	CHECK(fvc8::encodeFile(all, f));
	CHECK(f.size() < 2048u);
	uint32_t sc = 0;
	fvc8::U128 total;
	CHECK(fvc8::parseFile(f.data(), f.size(), sc, total));
	CHECK(total == (uint64_t)all.size());
	std::vector<fvc8::SpamTrack> tracks;
	CHECK(fvc8::parseFileSpamTracks(f.data(), f.size(), tracks));
	CHECK(tracks.size() == 1u && tracks[0].count == M);
	std::vector<fvc8::Note> compact, full;
	CHECK(fvc8::decodeFileCompact(f.data(), f.size(), compact, tracks));
	CHECK(compact.size() == 2u && tracks.size() == 1u && tracks[0].count == M);
	CHECK(fvc8::decodeFile(f.data(), f.size(), full));
	CHECK(notesEq(sortedNotes(full), sortedNotes(all)));

	// Explicit mixed overlap: other columns and exact endpoints allowed.
	fvc8::SpamTrack tr;
	tr.basePos = 2.0; tr.step = 0.0001; tr.dur = 0.25; tr.count = 100; tr.idx = 4; tr.setKind(2, 1);
	std::vector<fvc8::Note> mixed = {
		mk(1.0, 0.0, 1, 0, 0),
		mk(2.0, 0.0, 4, 2, 1),                 // endpoint same column, allowed
		mk(2.0 + 50.0 * tr.step, 0.0, 3, 2, 1), // interior other column, allowed
		mk(fvc8::spamTrackLastPos(tr), 0.0, 4, 2, 1), // endpoint same column, allowed
		mk(5.0, 0.5, 2, 1, 0)
	};
	std::vector<uint8_t> mf;
	CHECK(fvc8::encodeFileWithTracks(mixed, std::vector<fvc8::SpamTrack>{ tr }, mf));
	std::vector<fvc8::Note> mcompact, mfull;
	std::vector<fvc8::SpamTrack> mtracks;
	CHECK(fvc8::decodeFileCompact(mf.data(), mf.size(), mcompact, mtracks));
	CHECK(mcompact.size() == mixed.size() && mtracks.size() == 1u && mtracks[0].count == 100u);
	CHECK(fvc8::decodeFile(mf.data(), mf.size(), mfull));
	std::vector<fvc8::Note> want = mixed;
	for (uint64_t i = 0; i < tr.count; ++i)
		want.push_back(mk(fvc8::spamTrackPos(tr.basePos, tr.step, i), tr.dur, tr.idx, tr.type(), tr.lane()));
	CHECK(notesEq(sortedNotes(mfull), sortedNotes(want)));

	// Same-column strict interior is rejected by the encoder.
	std::vector<fvc8::Note> badSame = {
		mk(2.0 + 50.0 * tr.step, 0.0, 4, 2, 1)
	};
	std::vector<uint8_t> bad;
	CHECK(!fvc8::encodeFileWithTracks(badSame, std::vector<fvc8::SpamTrack>{ tr }, bad));
	// Same-column overlapping tracks are rejected; other-column overlap allowed.
	fvc8::SpamTrack sameCol = tr;
	sameCol.idx = 4; sameCol.basePos = 2.0 + 10.0 * tr.step; sameCol.count = 20;
	CHECK(!fvc8::encodeFileWithTracks({}, std::vector<fvc8::SpamTrack>{ tr, sameCol }, bad));
	fvc8::SpamTrack otherCol = tr;
	otherCol.idx = 5; otherCol.basePos = 2.0 + 10.0 * tr.step; otherCol.count = 20;
	CHECK(fvc8::encodeFileWithTracks({}, std::vector<fvc8::SpamTrack>{ tr, otherCol }, bad));
	std::vector<fvc8::SpamTrack> two;
	CHECK(fvc8::parseFileSpamTracks(bad.data(), bad.size(), two) && two.size() == 2u);
}

static void testMixedDecodeRejectsInterior() {
	fvc8::SpamTrack tr;
	tr.basePos = 2.0; tr.step = 0.001; tr.dur = 0.25; tr.count = 20; tr.idx = 4; tr.setKind(2, 1);
	std::vector<fvc8::Note> notes = {
		mk(2.0 + 10.0 * tr.step, 0.0, 3, 2, 1) // other column inside span
	};
	std::vector<uint8_t> d;
	CHECK(fvc8::encodeFileWithTracks(notes, std::vector<fvc8::SpamTrack>{ tr }, d));
	std::vector<fvc8::Note> out;
	CHECK(fvc8::decodeFile(d.data(), d.size(), out));
	std::vector<fvc8::Note> compact;
	std::vector<fvc8::SpamTrack> tracks;
	CHECK(fvc8::decodeFileCompact(d.data(), d.size(), compact, tracks));
	// Mutate the only index table entry from index 3 to index 4 on lane 1/type 2.
	const uint64_t idxEntry = findIndexEntryRaw(d, 1, 2, 3);
	CHECK(idxEntry != 0 && fvc8::getU32(d.data() + idxEntry) == 3u);
	const uint32_t newIdx = 4u;
	std::memcpy(d.data() + idxEntry, &newIdx, 4);
	CHECK(!fvc8::decodeFile(d.data(), d.size(), out));
	CHECK(!fvc8::decodeFileCompact(d.data(), d.size(), compact, tracks));

	// Same mutation with a second, sorted index entry still present.
	std::vector<fvc8::Note> twoIdx = {
		mk(2.0 + 10.0 * tr.step, 0.0, 3, 2, 1),
		mk(2.0 + 4.0 * tr.step, 0.5, 5, 2, 1)
	};
	std::vector<uint8_t> d2;
	CHECK(fvc8::encodeFileWithTracks(twoIdx, std::vector<fvc8::SpamTrack>{ tr }, d2));
	CHECK(fvc8::decodeFile(d2.data(), d2.size(), out));
	const uint64_t e2 = findIndexEntryRaw(d2, 1, 2, 3);
	CHECK(e2 != 0 && fvc8::getU32(d2.data() + e2) == 3u);
	std::memcpy(d2.data() + e2, &newIdx, 4);
	CHECK(!fvc8::decodeFile(d2.data(), d2.size(), out));
	CHECK(!fvc8::decodeFileCompact(d2.data(), d2.size(), compact, tracks));
}

static void testCorruptionRejected() {
	const std::vector<fvc8::Note> notes = layoutNotes();
	std::vector<uint8_t> good;
	CHECK(fvc8::encodeFile(notes, good));
	auto rejects = [](const std::vector<uint8_t>& b) -> bool {
		std::vector<fvc8::Note> out;
		std::vector<fvc8::SpamTrack> tr;
		std::vector<fvc8::Note> compact;
		uint32_t sc = 0; fvc8::U128 total;
		if (fvc8::parseFile(b.data(), b.size(), sc, total)) return false;
		if (fvc8::decodeFile(b.data(), b.size(), out)) return false;
		if (fvc8::decodeFileCompact(b.data(), b.size(), compact, tr)) return false;
		return true;
	};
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
		std::vector<uint8_t> b = good; b[fvc8::kHeaderVersionOffset] = 11;
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good; b[fvc8::kHeaderFlagsOffset] = 1;
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		const uint64_t v = fvc8::getU64(b.data() + fvc8::kHeaderTotalBytesOffset) - 1;
		std::memcpy(b.data() + fvc8::kHeaderTotalBytesOffset, &v, 8);
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		const uint64_t v = fvc8::getU64(b.data() + fvc8::kHeaderTotalNotesLoOffset) + 1;
		std::memcpy(b.data() + fvc8::kHeaderTotalNotesLoOffset, &v, 8);
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		const uint64_t v = 1;
		std::memcpy(b.data() + fvc8::kHeaderLaneRootOffset, &v, 8);
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		const uint64_t v = 1;
		std::memcpy(b.data() + fvc8::kHeaderReservedOffset, &v, 8);
		CHECK(rejects(b));
	}
	// Locate a duration shard for targeted mutations.
	uint64_t off = 0, bytes = 0;
	CHECK(shardAtRaw(good, 0, 0, 1, 0, off, bytes));
	{
		std::vector<uint8_t> b = good;
		const uint64_t v = 4; // claims 4 notes in a 3-note payload
		std::memcpy(b.data() + off + 8, &v, 8);
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		const uint64_t v = 0; // claims no durations but trailing bytes exist
		std::memcpy(b.data() + off + 16, &v, 8);
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		const uint64_t v = 2; // out-of-range boolean
		std::memcpy(b.data() + off + 16, &v, 8);
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		b[(size_t)(off + bytes - 1)] |= 0x08u; // popcount mismatch
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		const double v = 1000.0; // position moved to the next second
		std::memcpy(b.data() + off + 24, &v, 8);
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		const double v = 750.0; // first position > second position -> unsorted
		std::memcpy(b.data() + off + 24, &v, 8);
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		const double v = std::numeric_limits<double>::quiet_NaN();
		std::memcpy(b.data() + off + 24, &v, 8);
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		const uint64_t v = 0; // zero duration value invalid
		std::memcpy(b.data() + off + 24 + 3 * 8, &v, 8);
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		const uint64_t v = 0x7FF0000000000000ull; // infinity duration
		std::memcpy(b.data() + off + 24 + 3 * 8, &v, 8);
		CHECK(rejects(b));
	}
	// No-duration shard: changing boolean to 1 must fail (no bit-array room).
	uint64_t off2 = 0, bytes2 = 0;
	CHECK(shardAtRaw(good, 0, 0, 2, 0, off2, bytes2));
	{
		std::vector<uint8_t> b = good;
		const uint64_t v = 1;
		std::memcpy(b.data() + off2 + 16, &v, 8);
		CHECK(rejects(b));
	}
	// 9-bit note count requires a 2-byte bit-array with unused high bits zero.
	std::vector<fvc8::Note> nine;
	for (int i = 0; i < 9; ++i)
		nine.push_back(mk(0.0625 * (i + 1), (i % 2 == 0) ? 0.25 : 0.0, 0, 0, 0));
	std::vector<uint8_t> nineBytes;
	CHECK(fvc8::encodeFile(nine, nineBytes));
	uint64_t noff = 0, nbytes = 0;
	CHECK(shardAtRaw(nineBytes, 0, 0, 0, 0, noff, nbytes));
	CHECK(nbytes == 24 + 9 * 8 + 5 * 8 + 2);
	CHECK(nineBytes[(size_t)(noff + nbytes - 1)] == 0x01u); // bit 8 set, high bits zero
	{
		std::vector<uint8_t> b = nineBytes;
		b[(size_t)(noff + nbytes - 1)] |= 0x04u; // unused bit 10 set
		CHECK(rejects(b));
	}
	// Unused bits in the tail of a single-byte bit-array.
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
	auto rejects = [](const std::vector<uint8_t>& b) -> bool {
		std::vector<fvc8::Note> out, compact;
		std::vector<fvc8::SpamTrack> tr;
		uint32_t sc = 0; fvc8::U128 total;
		if (fvc8::parseFile(b.data(), b.size(), sc, total)) return false;
		if (fvc8::decodeFile(b.data(), b.size(), out)) return false;
		if (fvc8::decodeFileCompact(b.data(), b.size(), compact, tr)) return false;
		return true;
	};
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
	const uint64_t shardTableIdx1 = fvc8::getU64(good.data() + idx1 + 8);

	// Lane table: zero count, huge count, nonzero reserved, bad lane, order.
	{
		std::vector<uint8_t> b = good; const uint64_t v = 0;
		std::memcpy(b.data() + lr, &v, 8); CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good; const uint64_t v = 1000000;
		std::memcpy(b.data() + lr, &v, 8); CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good; const uint32_t v = 1;
		std::memcpy(b.data() + lane0 + 4, &v, 4); CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good; const uint32_t v = 256;
		std::memcpy(b.data() + lane0, &v, 4); CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good; const uint32_t v = 0; // duplicate/unsorted lane
		std::memcpy(b.data() + lane1, &v, 4); CHECK(rejects(b));
	}
	// Type table: zero count, reserved, bad type, order.
	{
		std::vector<uint8_t> b = good; const uint64_t v = 0;
		std::memcpy(b.data() + typeTable0, &v, 8); CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good; const uint32_t v = 1;
		std::memcpy(b.data() + type0 + 4, &v, 4); CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good; const uint32_t v = fvc8::kMaxType + 1u;
		std::memcpy(b.data() + type0, &v, 4); CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good; const uint32_t v = 0; // duplicate/unsorted type
		std::memcpy(b.data() + type1, &v, 4); CHECK(rejects(b));
	}
	// Index table: duplicate/unsorted index, zero shard count, bad table offsets.
	{
		std::vector<uint8_t> b = good; const uint32_t v = 0;
		std::memcpy(b.data() + idx1, &v, 4); CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good; const uint32_t v = 0xFFFFFFFFu;
		std::memcpy(b.data() + idx2, &v, 4); CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good; const uint32_t v = 0;
		std::memcpy(b.data() + idx1 + 4, &v, 4); CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good; const uint64_t v = (uint64_t)b.size() + 16;
		std::memcpy(b.data() + idx1 + 8, &v, 8); CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good; const uint64_t v = 0; // overlaps header
		std::memcpy(b.data() + idx1 + 8, &v, 8); CHECK(rejects(b));
	}
	// Shard table: out-of-bounds shard offset, too-small bytes, duplicate shard.
	{
		std::vector<uint8_t> b = good; const uint64_t v = (uint64_t)b.size() + 8;
		std::memcpy(b.data() + shardTableIdx1, &v, 8); CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good; const uint64_t v = 12;
		std::memcpy(b.data() + shardTableIdx1 + 8, &v, 8); CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		std::memcpy(b.data() + shardTableIdx1 + fvc8::kShardEntryBytes,
			b.data() + shardTableIdx1, fvc8::kShardEntryBytes);
		CHECK(rejects(b));
	}
	// Alias a lane's type-table pointer onto the other lane's type table.
	{
		std::vector<uint8_t> b = good;
		std::memcpy(b.data() + lane1 + 8, &typeTable0, 8);
		CHECK(rejects(b));
	}
	// Alias the type-table pointer onto its own index table.
	{
		std::vector<uint8_t> b = good;
		std::memcpy(b.data() + lane1 + 8, &typeTable1, 8);
		const uint64_t badOff = shardTableIdx1;
		std::memcpy(b.data() + typeTable1, &badOff, 8);
		CHECK(rejects(b));
	}

	// Mutating an overlapping-spam descriptor to share the same column is rejected.
	fvc8::SpamTrack tr;
	tr.basePos = 2.0; tr.step = 0.0001; tr.dur = 0.25; tr.count = 100; tr.idx = 4; tr.setKind(2, 1);
	fvc8::SpamTrack other = tr;
	other.idx = 5; other.basePos = 2.0 + 10.0 * tr.step; other.count = 20;
	std::vector<uint8_t> sf;
	CHECK(fvc8::encodeFileWithTracks({}, std::vector<fvc8::SpamTrack>{ tr, other }, sf));
	const uint64_t spamOff = fvc8::getU64(sf.data() + fvc8::kHeaderSpamOffset);
	CHECK(spamOff != 0 && fvc8::getU64(sf.data() + fvc8::kHeaderSpamCountOffset) == 2ull);
	{
		std::vector<uint8_t> b = sf;
		const uint64_t at = (size_t)spamOff + fvc8::kSpamTrackStructBytes + 32;
		const uint64_t word = fvc8::getU64(b.data() + at);
		const uint64_t sameIdxWord = ((uint64_t)4u << 32) | (word & 0xFFFFFFFFull);
		std::memcpy(b.data() + at, &sameIdxWord, 8);
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = sf;
		const size_t at = (size_t)spamOff + fvc8::kSpamTrackStructBytes;
		const double badBase = 1.0; // out-of-order second track base position
		std::memcpy(b.data() + at, &badBase, 8);
		CHECK(rejects(b));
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
		std::vector<fvc8::Note> full, compact;
		std::vector<fvc8::SpamTrack> tracks;
		CHECK(fvc8::decodeFile(d.data(), d.size(), full));
		CHECK(notesEq(sortedNotes(full), sortedNotes(notes)));
		CHECK(fvc8::decodeFileCompact(d.data(), d.size(), compact, tracks));
		CHECK(tracks.empty());
		CHECK(notesEq(sortedNotes(compact), sortedNotes(notes)));
		uint32_t sc = 0; fvc8::U128 total;
		CHECK(fvc8::parseFile(d.data(), d.size(), sc, total));
		CHECK(total == (uint64_t)notes.size());
		CHECK(sc >= 1u);
	}
}

int main() {
	testConstants();
	testLayoutAndShardContents();
	testOneSecondBoundaries();
	testEmptyAndSpamOnly();
	testSpamAutoDetectAndExplicit();
	testMixedDecodeRejectsInterior();
	testCorruptionRejected();
	testHierarchyTableCorruption();
	testFuzzRoundTrip();
	std::printf("test_chart_format: %d checks, %d failures\n", gChecks, gFailures);
	return gFailures == 0 ? 0 : 1;
}
