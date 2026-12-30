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
	CHECK(std::memcmp(fvc8::kMagic, "FVC8", 4) == 0);
	CHECK(fvc8::kVersion == 13);
	CHECK(fvc8::kHeaderBytes == 96);
	CHECK(fvc8::kShardHeaderBytes == 32);
	CHECK(fvc8::kSpamTrackStructBytes == 40);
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
		mk(2.5, 0.0, 0, 0, 0),       // lane0 type0 idx0
		mk(0.25, 0.0, 1, 0, 0),      // lane0 type0 idx1, sec0
		mk(0.50, 0.125, 1, 0, 0),
		mk(0.75, 0.5, 1, 0, 0),
		mk(1.00, 0.25, 1, 0, 0),     // lane0 type0 idx1, sec1
		mk(1.25, 0.0, 1, 0, 0),
		mk(0.25, 0.0, 2, 0, 0),      // lane0 type0 idx2, same timestamp
		mk(0.5, 0.0, 0, 1, 0),       // lane0 type1 idx0, same timestamp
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
	CHECK(fvc8::getU64(d.data() + fvc8::kHeaderShardCountOffset) == 3ull);
	CHECK(fvc8::getU64(d.data() + fvc8::kHeaderSpamOffset) == 0ull);
	CHECK(fvc8::getU64(d.data() + fvc8::kHeaderSpamCountOffset) == 0ull);
	CHECK(fvc8::getU64(d.data() + fvc8::kHeaderLaneRootOffset) == (uint64_t)fvc8::kHeaderBytes);

	// Global lane -> type -> index hierarchy dictionary.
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

	// One shard per occupied second (sec 0, 1, 2).
	uint64_t off = 0, bytes = 0;
	CHECK(shardAtRaw(d, 0, off, bytes));
	CHECK(bytes == 32 + 6 * 1 + 6 * 8 + 3 * 8 + 1);
	CHECK(fvc8::getU64(d.data() + off + 0) == 0ull);
	CHECK(fvc8::getU64(d.data() + off + 8) == 6ull);
	CHECK(fvc8::getU64(d.data() + off + 16) == 1ull); // 8-byte hasDurations boolean
	CHECK(fvc8::getU64(d.data() + off + 24) == 1ull); // 8-byte leafIdBytes
	const uint64_t sec0Off = off, sec0Bytes = bytes;
	CHECK(d[(size_t)(off + 32)] == 4u); // lane1/type0/idx1
	CHECK(d[(size_t)(off + 33)] == 1u); // .25 lane0/type0/idx1 (same timestamp, first)
	CHECK(d[(size_t)(off + 34)] == 2u); // .25 lane0/type0/idx2 (same timestamp, second)
	CHECK(d[(size_t)(off + 35)] == 1u); // .50 lane0/type0/idx1
	CHECK(d[(size_t)(off + 36)] == 3u); // .50 lane0/type1/idx0
	CHECK(d[(size_t)(off + 37)] == 1u); // .75 lane0/type0/idx1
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
	CHECK(d[(size_t)(off + bytes - 1)] == 0x29u); // notes 0, 3 and 5 have durations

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
	CHECK(fvc8::getU64(d.data() + off + 16) == 0ull); // 8-byte boolean says no durations
	CHECK(fvc8::getU64(d.data() + off + 24) == 1ull);
	CHECK(d[(size_t)(off + 32)] == 0u);
	CHECK(posMsAt(d, off, 1, 1, 0) == 2500.0);

	// API metadata: global shards, not per-group shards.
	uint32_t shardCount = 0;
	fvc8::U128 total;
	CHECK(fvc8::parseFile(d.data(), d.size(), shardCount, total));
	CHECK(shardCount == 3u && total == (uint64_t)notes.size());
	fvc8::DirEntry e;
	CHECK(fvc8::dirEntryAt(d.data(), d.size(), 0, e));
	CHECK(e.sec == 0 && e.noteCount == 6ull && e.lane == 0u && e.type == 0u && e.index == 0u);
	CHECK(e.firstPosMs == 125.0 && e.lastPosMs == 750.0);
	CHECK(e.payloadOffset == sec0Off && e.payloadBytes == sec0Bytes);
	fvc8::ShardStats st;
	CHECK(fvc8::parseShardHeader(d.data() + e.payloadOffset, (size_t)e.payloadBytes, st));
	CHECK(st.sec == 0 && st.noteCount == 6ull && st.hasDurations && st.durationCount == 3ull);
	CHECK(st.leafIdBytes == 1u);
	CHECK(e.payloadBytes == fvc8::shardPayloadBytes(st.noteCount, st.durationCount, st.hasDurations, st.leafIdBytes));
	CHECK(fvc8::dirEntryAt(d.data(), d.size(), 1, e));
	CHECK(e.sec == 1 && e.noteCount == 2ull && e.firstPosMs == 1000.0 && e.lastPosMs == 1250.0);
	CHECK(fvc8::dirEntryAt(d.data(), d.size(), 2, e));
	CHECK(e.sec == 2 && e.noteCount == 1ull);
	CHECK(!fvc8::dirEntryAt(d.data(), d.size(), 3, e));
	CHECK(!fvc8::parseShardHeader(d.data() + sec0Off, 12, st));

	// Decode keeps the exact stable time order, including equal timestamps
	// across different lane/type/index groups.
	const std::vector<fvc8::Note> want = sortedNotes(notes);
	std::vector<fvc8::Note> out;
	CHECK(fvc8::decodeFile(d.data(), d.size(), out));
	CHECK(notesEq(out, want));
	std::vector<fvc8::Note> compact;
	std::vector<fvc8::SpamTrack> tracks;
	CHECK(fvc8::decodeFileCompact(d.data(), d.size(), compact, tracks));
	CHECK(tracks.empty());
	CHECK(notesEq(compact, want));
	CHECK(want[1].pos == 0.25 && want[1].idx == 1 && want[2].pos == 0.25 && want[2].idx == 2);
	CHECK(want[3].pos == 0.5 && want[3].idx == 1 && want[4].pos == 0.5 && want[4].type() == 1);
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
	fvc8::U128 total;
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

static void testEmptyAndSpamOnly() {
	std::vector<uint8_t> d;
	CHECK(fvc8::encodeFile(std::vector<fvc8::Note>(), d));
	CHECK(d.size() == fvc8::kHeaderBytes);
	uint32_t sc = 123;
	fvc8::U128 total(9, 9);
	CHECK(fvc8::parseFile(d.data(), d.size(), sc, total));
	CHECK(sc == 0u && total == 0ull);
	CHECK(fvc8::getU64(d.data() + fvc8::kHeaderLaneRootOffset) == 0ull);
	CHECK(fvc8::getU64(d.data() + fvc8::kHeaderShardTableOffset) == 0ull);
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
	CHECK(fvc8::getU64(f.data() + fvc8::kHeaderShardTableOffset) == 0ull);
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
	CHECK(sc == 2u); // second 0 (one regular note) and second 6 (one regular note)
	std::vector<fvc8::SpamTrack> tracks;
	CHECK(fvc8::parseFileSpamTracks(f.data(), f.size(), tracks));
	CHECK(tracks.size() == 1u && tracks[0].count == M);
	std::vector<fvc8::Note> compact, full;
	CHECK(fvc8::decodeFileCompact(f.data(), f.size(), compact, tracks));
	CHECK(compact.size() == 2u && tracks.size() == 1u && tracks[0].count == M);
	CHECK(compact[0].pos == 0.25 && compact[1].pos == 6.0);
	CHECK(fvc8::decodeFile(f.data(), f.size(), full));
	CHECK(notesEq(full, sortedNotes(all)));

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
	CHECK(fvc8::parseFile(mf.data(), mf.size(), sc, total));
	CHECK(sc == 3u); // seconds 1, 2, 5 only
	std::vector<fvc8::Note> mcompact, mfull;
	std::vector<fvc8::SpamTrack> mtracks;
	CHECK(fvc8::decodeFileCompact(mf.data(), mf.size(), mcompact, mtracks));
	CHECK(mcompact.size() == mixed.size() && mtracks.size() == 1u && mtracks[0].count == 100u);
	for (size_t i = 1; i < mcompact.size(); ++i)
		CHECK(mcompact[i - 1].pos <= mcompact[i].pos);
	CHECK(fvc8::decodeFile(mf.data(), mf.size(), mfull));
	std::vector<fvc8::Note> want = mixed;
	for (uint64_t i = 0; i < tr.count; ++i)
		want.push_back(mk(fvc8::spamTrackPos(tr.basePos, tr.step, i), tr.dur, tr.idx, tr.type(), tr.lane()));
	CHECK(notesEq(mfull, sortedNotes(want)));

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
	// Mutate the only index leaf entry from index 3 to index 4 on lane 1/type 2.
	const uint64_t idxEntry = findIndexEntryRaw(d, 1, 2, 3);
	CHECK(idxEntry != 0 && fvc8::getU32(d.data() + idxEntry) == 3u);
	writeU32Bytes(d, (size_t)idxEntry, 4u);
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
	writeU32Bytes(d2, (size_t)e2, 4u);
	CHECK(!fvc8::decodeFile(d2.data(), d2.size(), out));
	CHECK(!fvc8::decodeFileCompact(d2.data(), d2.size(), compact, tracks));
}

static void testLeafWidths() {
	std::vector<fvc8::Note> notes;
	for (uint32_t i = 0; i < 257; ++i)
		notes.push_back(mk((double)i / 1024.0, (i % 7u == 0u) ? 0.125 : 0.0, i, 0, 0));
	std::vector<uint8_t> d;
	CHECK(fvc8::encodeFile(notes, d));
	std::vector<fvc8::Note> compact;
	std::vector<fvc8::SpamTrack> tracks;
	CHECK(fvc8::decodeFileCompact(d.data(), d.size(), compact, tracks));
	CHECK(notesEq(compact, sortedNotes(notes)));
	uint64_t off = 0, bytes = 0;
	CHECK(shardAtRaw(d, 0, off, bytes));
	CHECK(fvc8::getU64(d.data() + off + 24) == 2ull); // two-byte leaf ids
	CHECK(bytes == fvc8::shardPayloadBytes(257, 37, true, 2));
	fvc8::ShardStats st;
	CHECK(fvc8::parseShardHeader(d.data() + off, (size_t)bytes, st));
	CHECK(st.leafIdBytes == 2u && st.noteCount == 257ull && st.durationCount == 37ull);
	std::vector<uint8_t> bad = d;
	// Invalid leaf width value.
	writeU64Bytes(bad, (size_t)(off + 24), 3ull);
	CHECK(!fvc8::decodeFile(bad.data(), bad.size(), compact));
	// Reject a leaf id past the hierarchy.
	bad = d;
	const uint16_t badId = 999u;
	std::memcpy(bad.data() + off + fvc8::kShardHeaderBytes, &badId, 2);
	CHECK(!fvc8::decodeFile(bad.data(), bad.size(), compact));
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
		std::vector<uint8_t> b = good; b[fvc8::kHeaderVersionOffset] = 12;
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good; b[fvc8::kHeaderFlagsOffset] = 1;
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		const uint64_t v = fvc8::getU64(b.data() + fvc8::kHeaderTotalBytesOffset) - 1;
		writeU64Bytes(b, fvc8::kHeaderTotalBytesOffset, v);
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		const uint64_t v = fvc8::getU64(b.data() + fvc8::kHeaderTotalNotesLoOffset) + 1;
		writeU64Bytes(b, fvc8::kHeaderTotalNotesLoOffset, v);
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
	// Locate the duration shard (sec 0, 6 notes, 3 durations).
	uint64_t off = 0, bytes = 0;
	CHECK(shardAtRaw(good, 0, off, bytes));
	const uint64_t pos0 = off + fvc8::kShardHeaderBytes + 6;
	const uint64_t dur0 = pos0 + 6 * 8;
	{
		std::vector<uint8_t> b = good;
		writeU64Bytes(b, (size_t)(off + 8), 7ull); // claims 7 notes in a 6-note payload
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		writeU64Bytes(b, (size_t)(off + 16), 0ull); // claims no durations but trailing bytes exist
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		writeU64Bytes(b, (size_t)(off + 16), 2ull); // out-of-range boolean
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		writeU64Bytes(b, (size_t)(off + 24), 3ull); // invalid leaf id width
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		b[(size_t)(off + 32)] = 5u; // leaf id past the 5-leaf hierarchy
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		b[(size_t)(off + bytes - 1)] |= 0x10u; // popcount mismatch
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		writeF64Bytes(b, (size_t)pos0, 1000.0); // position moved to the next second
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		writeF64Bytes(b, (size_t)pos0, 600.0); // first position > second position
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		writeF64Bytes(b, (size_t)pos0, std::numeric_limits<double>::quiet_NaN());
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		writeU64Bytes(b, (size_t)dur0, 0ull); // zero duration value invalid
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		writeU64Bytes(b, (size_t)dur0, 0x7FF0000000000000ull); // infinity duration
		CHECK(rejects(b));
	}
	// No-duration shard: changing boolean to 1 must fail (no bit-array room).
	uint64_t off2 = 0, bytes2 = 0;
	CHECK(shardAtRaw(good, 2, off2, bytes2));
	{
		std::vector<uint8_t> b = good;
		writeU64Bytes(b, (size_t)(off2 + 16), 1ull);
		CHECK(rejects(b));
	}
	// 9-bit note count requires a 2-byte bit-array with unused high bits zero.
	std::vector<fvc8::Note> nine;
	for (int i = 0; i < 9; ++i)
		nine.push_back(mk(0.0625 * (i + 1), (i % 2 == 0) ? 0.25 : 0.0, 0, 0, 0));
	std::vector<uint8_t> nineBytes;
	CHECK(fvc8::encodeFile(nine, nineBytes));
	uint64_t noff = 0, nbytes = 0;
	CHECK(shardAtRaw(nineBytes, 0, noff, nbytes));
	CHECK(nbytes == 32 + 9 * 1 + 9 * 8 + 5 * 8 + 2);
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
	const uint64_t shardTable = fvc8::getU64(good.data() + fvc8::kHeaderShardTableOffset);
	CHECK(shardTable != 0);

	// Lane table: zero count, huge count, nonzero reserved, bad lane, order.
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
		writeU32Bytes(b, (size_t)lane1, 0u); // duplicate/unsorted lane
		CHECK(rejects(b));
	}
	// Type table: zero count, reserved, bad type, order.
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
		writeU32Bytes(b, (size_t)type1, 0u); // duplicate/unsorted type
		CHECK(rejects(b));
	}
	// Index table: duplicate index, invalid index, bad leaf ids, reserved, offsets.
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
		writeU32Bytes(b, (size_t)(idx1 + 4), 0u); // duplicate leaf id
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		writeU32Bytes(b, (size_t)(idx1 + 4), 7u); // leaf id gap
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		writeU64Bytes(b, (size_t)(idx1 + 8), 1ull); // nonzero reserved
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		writeU64Bytes(b, (size_t)(type1 + 8), (uint64_t)b.size() + 16);
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = good;
		writeU64Bytes(b, (size_t)(type1 + 8), 0ull); // overlaps header
		CHECK(rejects(b));
	}
	// Shard table: zero table offset, out-of-bounds shard offset, small bytes, duplicate.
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
			fvc8::getU64(b.data() + shardTable)); // duplicate shard payload offset
		CHECK(rejects(b));
	}
	// Alias a lane's type-table pointer onto the other lane's type table.
	{
		std::vector<uint8_t> b = good;
		writeU64Bytes(b, (size_t)(lane1 + 8), typeTable0);
		CHECK(rejects(b));
	}
	// Alias the type-table pointer onto its own index table.
	{
		std::vector<uint8_t> b = good;
		writeU64Bytes(b, (size_t)(lane1 + 8), typeTable1);
		writeU64Bytes(b, (size_t)typeTable1, shardTable);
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
		writeU64Bytes(b, (size_t)at, sameIdxWord);
		CHECK(rejects(b));
	}
	{
		std::vector<uint8_t> b = sf;
		const size_t at = (size_t)spamOff + fvc8::kSpamTrackStructBytes;
		const double badBase = 1.0; // out-of-order second track base position
		writeF64Bytes(b, at, badBase);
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
		const std::vector<fvc8::Note> want = sortedNotes(notes);
		std::vector<fvc8::Note> full, compact;
		std::vector<fvc8::SpamTrack> tracks;
		CHECK(fvc8::decodeFile(d.data(), d.size(), full));
		CHECK(notesEq(full, want));
		CHECK(fvc8::decodeFileCompact(d.data(), d.size(), compact, tracks));
		CHECK(tracks.empty());
		CHECK(notesEq(compact, want));
		uint32_t sc = 0; fvc8::U128 total;
		CHECK(fvc8::parseFile(d.data(), d.size(), sc, total));
		CHECK(total == (uint64_t)notes.size());
		// At most one shard per distinct occupied second.
		std::vector<int64_t> secs;
		for (const fvc8::Note& note : notes) secs.push_back((int64_t)std::floor(fvc8::normPos(note.pos)));
		std::sort(secs.begin(), secs.end());
		secs.erase(std::unique(secs.begin(), secs.end()), secs.end());
		CHECK(sc == (uint32_t)secs.size());
	}
}

// Minimal legacy v12 file: 2 regular notes with one duration plus one spam track.
static std::vector<uint8_t> makeLegacy12Fixture() {
	std::vector<uint8_t> b(273, 0);
	std::memcpy(b.data(), "FVC8-SOA-SHARD12", 16);
	b[16] = 12; b[17] = 0;
	b[18] = 96; b[19] = 0;
	const uint64_t totalBytes = (uint64_t)b.size();
	const uint64_t totalNotes = 6ull; // 2 regular + 4 spam notes
	const uint64_t regularNotes = 2ull;
	const uint64_t shardCount = 1ull;
	const uint64_t laneRoot = 96ull;
	const uint64_t spamOff = 233ull;
	const uint64_t spamCount = 1ull;
	writeU64Bytes(b, fvc8::kHeaderTotalBytesOffset, totalBytes);
	writeU64Bytes(b, fvc8::kHeaderTotalNotesLoOffset, totalNotes);
	writeU64Bytes(b, fvc8::kHeaderTotalNotesHiOffset, 0ull);
	writeU64Bytes(b, fvc8::kHeaderRegularNotesOffset, regularNotes);
	writeU64Bytes(b, fvc8::kHeaderShardCountOffset, shardCount);
	writeU64Bytes(b, fvc8::kHeaderLaneRootOffset, laneRoot);
	writeU64Bytes(b, fvc8::kHeaderSpamOffset, spamOff);
	writeU64Bytes(b, fvc8::kHeaderSpamCountOffset, spamCount);
	// Header offset 88 was reserved in v12.
	writeU64Bytes(b, 88, 0ull);
	// Lane table @96 -> type table @120.
	writeU64Bytes(b, 96, 1ull);
	writeU32Bytes(b, 104, 0u);
	writeU32Bytes(b, 108, 0u);
	writeU64Bytes(b, 112, 120ull);
	// Type table @120 -> index table @144.
	writeU64Bytes(b, 120, 1ull);
	writeU32Bytes(b, 128, 0u);
	writeU32Bytes(b, 132, 0u);
	writeU64Bytes(b, 136, 144ull);
	// Index table @144 -> shard table @168.
	writeU64Bytes(b, 144, 1ull);
	writeU32Bytes(b, 152, 0u);      // index 0
	writeU32Bytes(b, 156, 1u);      // shard count
	writeU64Bytes(b, 160, 168ull);  // shard table offset
	// Shard table @168 -> shard payload @184 (49 bytes).
	writeU64Bytes(b, 168, 184ull);
	writeU64Bytes(b, 176, 49ull);
	// v12 shard payload @184: header 24, positions, duration, bit array.
	writeU64Bytes(b, 184, 0ull);          // second 0
	writeU64Bytes(b, 192, 2ull);          // note count
	writeU64Bytes(b, 200, 1ull);          // has durations
	writeF64Bytes(b, 208, 250.0);         // positions
	writeF64Bytes(b, 216, 750.0);
	writeF64Bytes(b, 224, 0.125);         // duration for note 1
	b[232] = 0x02;                        // bit 1 set, at end of shard
	// v12 spam descriptor @233.
	const uint64_t trackKind = ((uint64_t)3u << 32) | ((uint64_t)((2u << 8) | 1u));
	writeF64Bytes(b, 233, 2.0);
	writeF64Bytes(b, 241, 0.01);
	writeF64Bytes(b, 249, 0.25);
	writeU64Bytes(b, 257, 4ull);
	writeU64Bytes(b, 265, trackKind);
	return b;
}

// Real legacy v11 image: 3 regular notes plus one 8-note spam track.
static const uint8_t kV11Fixture[] = {
	0x46,0x56,0x43,0x38,0x0b,0x00,0x38,0x00,0x00,0x00,0x00,0x00,0x02,0x00,0x00,0x00,
	0x38,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x0b,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
	0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xa8,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
	0xd8,0x01,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
	0x03,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
	0xa8,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xb8,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
	0x00,0x00,0x00,0x00,0x00,0x00,0xd0,0x3f,0x00,0x00,0x00,0x00,0x00,0x00,0xf4,0x3f,
	0x02,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x08,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
	0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x60,0x01,0x00,0x00,0x00,0x00,0x00,0x00,
	0x78,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x40,
	0x8f,0xc2,0xf5,0x28,0x5c,0x8f,0x00,0x40,0x12,0x00,0x00,0x00,0x03,0x00,0x00,0x00,
	0x02,0x00,0x00,0x00,0x02,0x00,0x00,0x00,0x03,0x00,0x00,0x00,0x04,0x00,0x00,0x00,
	0x00,0x00,0x00,0x00,0x00,0x00,0xd0,0x3f,0x00,0x00,0x00,0x00,0x00,0x00,0xf4,0x3f,
	0x01,0x00,0x00,0x00,0x00,0x00,0xf0,0x7f,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
	0x00,0x00,0x00,0x00,0x00,0x00,0xf4,0x3f,0x00,0x00,0xf0,0x7f,0x00,0x00,0x00,0x00,
	0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xd0,0x3f,
	0x00,0x00,0xf0,0x7f,0x00,0x00,0xf0,0x7f,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
	0x00,0x00,0x00,0x00,0x00,0x00,0xf0,0x7f,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
	0x00,0x00,0xf0,0x7f,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
	0x00,0x00,0x00,0x00,0x00,0x00,0xe8,0x3f,0x00,0x00,0x00,0x00,0x00,0x00,0xf0,0xff,
	0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
	0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xe0,0x3f,
	0x0a,0x00,0x00,0x00,0x08,0x00,0x00,0x00,0x02,0x00,0x00,0x00,0x03,0x00,0x00,0x00,
	0x04,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x40,
	0x8f,0xc2,0xf5,0x28,0x5c,0x8f,0x00,0x40,0x01,0x00,0x00,0x00,0x00,0x00,0xf0,0x7f,
	0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x02,0x00,0x00,0x00,0x00,0x00,0xf0,0x7f,
	0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x01,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
	0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x40,0x7b,0x14,0xae,0x47,0xe1,0x7a,0x84,0x3f,
	0x00,0x00,0x00,0x00,0x00,0x00,0xd0,0x3f,0x08,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
	0x01,0x02,0x00,0x00,0x03,0x00,0x00,0x00,
};

static void testLegacyCompatibility() {
	// Legacy v12 chart (notes + durations + spam marker).
	{
		const std::vector<uint8_t> v = makeLegacy12Fixture();
		uint32_t sc = 0;
		fvc8::U128 total;
		CHECK(fvc8::parseFile(v.data(), v.size(), sc, total));
		CHECK(sc == 1u && total == 6ull);
		fvc8::DirEntry e;
		CHECK(fvc8::dirEntryAt(v.data(), v.size(), 0, e));
		CHECK(e.sec == 0 && e.noteCount == 2ull && e.lane == 0u && e.type == 0u && e.index == 0u);
		fvc8::ShardStats st;
		CHECK(fvc8::parseShardHeader(v.data() + e.payloadOffset, (size_t)e.payloadBytes, st));
		CHECK(st.sec == 0 && st.noteCount == 2ull && st.hasDurations && st.durationCount == 1ull);
		std::vector<fvc8::SpamTrack> tracks;
		CHECK(fvc8::parseFileSpamTracks(v.data(), v.size(), tracks));
		CHECK(tracks.size() == 1u && tracks[0].count == 4ull && tracks[0].idx == 3u
			&& tracks[0].type() == 2u && tracks[0].lane() == 1u);
		std::vector<fvc8::Note> compact;
		std::vector<fvc8::SpamTrack> ctracks;
		CHECK(fvc8::decodeFileCompact(v.data(), v.size(), compact, ctracks));
		CHECK(compact.size() == 2u && ctracks.size() == 1u && ctracks[0].count == 4ull);
		CHECK(noteEq(compact[0], mk(0.25, 0.0, 0, 0, 0)));
		CHECK(noteEq(compact[1], mk(0.75, 0.125, 0, 0, 0)));
		std::vector<fvc8::Note> full;
		CHECK(fvc8::decodeFile(v.data(), v.size(), full));
		std::vector<fvc8::Note> want = { mk(0.25, 0.0, 0, 0, 0), mk(0.75, 0.125, 0, 0, 0) };
		for (uint64_t i = 0; i < 4; ++i)
			want.push_back(mk(fvc8::spamTrackPos(2.0, 0.01, i), 0.25, 3, 2, 1));
		CHECK(notesEq(full, sortedNotes(want)));
	}
	// Legacy v11 chart (notes + durations + spam marker).
	{
		const std::vector<uint8_t> v(kV11Fixture, kV11Fixture + sizeof(kV11Fixture));
		uint32_t sc = 0;
		fvc8::U128 total;
		CHECK(fvc8::parseFile(v.data(), v.size(), sc, total));
		CHECK(sc == 2u && total == 11ull);
		std::vector<fvc8::SpamTrack> tracks;
		CHECK(fvc8::parseFileSpamTracks(v.data(), v.size(), tracks));
		CHECK(tracks.size() == 1u && tracks[0].count == 8ull && tracks[0].idx == 3u
			&& tracks[0].type() == 2u && tracks[0].lane() == 1u);
		std::vector<fvc8::Note> compact;
		std::vector<fvc8::SpamTrack> ctracks;
		CHECK(fvc8::decodeFileCompact(v.data(), v.size(), compact, ctracks));
		CHECK(compact.size() == 3u && ctracks.size() == 1u && ctracks[0].count == 8ull);
		std::vector<fvc8::Note> wantCompact = {
			mk(0.25, 0.0, 1, 0, 0),
			mk(0.75, 0.5, 2, 1, 1),
			mk(1.25, 0.0, 0, 0, 0)
		};
		CHECK(notesEq(sortedNotes(compact), sortedNotes(wantCompact)));
		std::vector<fvc8::Note> full;
		CHECK(fvc8::decodeFile(v.data(), v.size(), full));
		std::vector<fvc8::Note> want = wantCompact;
		for (uint64_t i = 0; i < 8; ++i)
			want.push_back(mk(fvc8::spamTrackPos(2.0, 0.01, i), 0.25, 3, 2, 1));
		CHECK(notesEq(full, sortedNotes(want)));
	}
	// A random/truncated blob is still rejected.
	std::vector<uint8_t> bad(64, 0);
	std::vector<fvc8::Note> badOut;
	CHECK(!fvc8::decodeFile(bad.data(), bad.size(), badOut));
}

int main() {
	testConstants();
	testLayoutAndShardContents();
	testOneSecondBoundaries();
	testEmptyAndSpamOnly();
	testSpamAutoDetectAndExplicit();
	testMixedDecodeRejectsInterior();
	testLeafWidths();
	testCorruptionRejected();
	testHierarchyTableCorruption();
	testFuzzRoundTrip();
	testLegacyCompatibility();
	std::printf("test_chart_format: %d checks, %d failures\n", gChecks, gFailures);
	return gFailures == 0 ? 0 : 1;
}
