#define _CRT_SECURE_NO_WARNINGS
#include "../formats/funkin-view-vibe/chart_format.h"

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
	n.pos = pos;
	n.dur = dur;
	n.idx = idx;
	n.setKind(type, lane);
	return n;
}
static bool noteEq(const fvc8::Note& a, const fvc8::Note& b) {
	return fvc8::dblBits(a.pos) == fvc8::dblBits(b.pos)
		&& fvc8::dblBits(a.dur) == fvc8::dblBits(b.dur)
		&& a.idx == b.idx && a.kindLo == b.kindLo;
}
static bool notesEq(const std::vector<fvc8::Note>& a, const std::vector<fvc8::Note>& b) {
	if (a.size() != b.size()) return false;
	for (size_t i = 0; i < a.size(); ++i)
		if (!noteEq(a[i], b[i])) return false;
	return true;
}
static std::vector<fvc8::Note> sortedByPos(std::vector<fvc8::Note> notes) {
	std::stable_sort(notes.begin(), notes.end(),
		[](const fvc8::Note& a, const fvc8::Note& b) { return a.pos < b.pos; });
	return notes;
}
static std::vector<fvc8::Note> normalized(std::vector<fvc8::Note> notes) {
	for (fvc8::Note& n : notes) {
		n.pos = fvc8::normPos(n.pos);
		n.dur = fvc8::normDur(n.dur);
	}
	return notes;
}
static void sortCanonical(std::vector<fvc8::Note>& v) {
	std::sort(v.begin(), v.end(), [](const fvc8::Note& a, const fvc8::Note& b) {
		if (a.pos != b.pos) return a.pos < b.pos;
		if (a.dur != b.dur) return a.dur < b.dur;
		if (a.idx != b.idx) return a.idx < b.idx;
		return a.kindLo < b.kindLo;
	});
}
static bool sameTrackBits(const fvc8::SpamTrack& a, const fvc8::SpamTrack& b) {
	return fvc8::dblBits(a.basePos) == fvc8::dblBits(b.basePos)
		&& fvc8::dblBits(a.step) == fvc8::dblBits(b.step)
		&& fvc8::dblBits(a.dur) == fvc8::dblBits(b.dur)
		&& a.count == b.count && a.idx == b.idx && a.kindLo == b.kindLo;
}

static uint64_t u64At(const std::vector<uint8_t>& v, size_t off) {
	return fvc8::getU64(v.data() + off);
}
static uint32_t u32At(const std::vector<uint8_t>& v, size_t off) {
	return fvc8::getU32(v.data() + off);
}
static uint16_t u16At(const std::vector<uint8_t>& v, size_t off) {
	uint16_t value = 0;
	std::memcpy(&value, v.data() + off, 2);
	return value;
}
static void setU16(std::vector<uint8_t>& v, size_t off, uint16_t value) {
	std::memcpy(v.data() + off, &value, 2);
}
static void setU32(std::vector<uint8_t>& v, size_t off, uint32_t value) {
	std::memcpy(v.data() + off, &value, 4);
}
static void setU64(std::vector<uint8_t>& v, size_t off, uint64_t value) {
	std::memcpy(v.data() + off, &value, 8);
}
static void setF64(std::vector<uint8_t>& v, size_t off, double value) {
	setU64(v, off, fvc8::dblBits(value));
}

static size_t shardPayloadOffset(const std::vector<uint8_t>& f, uint64_t containerOff, uint32_t shardIdx) {
	const size_t dir = (size_t)containerOff + fvc8::kContainerHeaderBytes
		+ (size_t)shardIdx * fvc8::kShardDirEntryBytes;
	return (size_t)u64At(f, dir + fvc8::kShardDirOffPayloadOffset);
}
static size_t planePayloadOffset(const std::vector<uint8_t>& f, size_t headerFieldOff, uint32_t shardIdx) {
	return shardPayloadOffset(f, u64At(f, headerFieldOff), shardIdx);
}

static void rejectFile(const std::vector<uint8_t>& b) {
	uint32_t sc = 0;
	fvc8::U128 tn;
	std::vector<fvc8::Note> notes, full;
	std::vector<fvc8::SpamTrack> tracks;
	CHECK(!fvc8::parseFile(b.data(), b.size(), sc, tn));
	CHECK(!fvc8::decodeFileCompact(b.data(), b.size(), notes, tracks));
	CHECK(!fvc8::decodeFile(b.data(), b.size(), full));
}

static void testConstantsAndHelpers() {
	CHECK(fvc8::kMagicBytes == 16);
	CHECK(fvc8::kHeaderBytes == 144);
	CHECK(fvc8::kVersion == 12);
	CHECK(fvc8::kContainerHeaderBytes == 32);
	CHECK(fvc8::kShardDirEntryBytes == 32);
	CHECK(fvc8::kShardHeaderBytes == 64);
	CHECK(fvc8::kSpamHeaderBytes == 16);
	CHECK(fvc8::kSpamTrackBytes == 40);
	CHECK(fvc8::kShardDurationSec == 1.0);
	CHECK(fvc8::kOffMagic == 0 && fvc8::kOffVersion == 16 && fvc8::kOffHeaderBytes == 18);
	CHECK(fvc8::kOffLaneRange == 24 && fvc8::kOffLaneOffset == 32);
	CHECK(fvc8::kOffTypeRange == 40 && fvc8::kOffTypeOffset == 48);
	CHECK(fvc8::kOffIndexRange == 56 && fvc8::kOffIndexOffset == 64);
	CHECK(fvc8::kOffPositionsOffset == 72 && fvc8::kOffRegularNoteCount == 80);
	CHECK(fvc8::kOffTotalNotesLo == 88 && fvc8::kOffTotalNotesHi == 96);
	CHECK(fvc8::kOffSpamOffset == 104 && fvc8::kOffSpamBytes == 112);
	CHECK(fvc8::kOffSpamTrackCount == 120 && fvc8::kOffTotalBytes == 128);
	CHECK(fvc8::kOffDataOffset == 136);

	// 16-byte printable magic.
	for (size_t i = 0; i < 16; ++i) {
		const unsigned char c = (unsigned char)fvc8::kMagic[i];
		CHECK(c >= 0x20 && c < 0x7F);
	}
	CHECK(std::memcmp(fvc8::kMagic, "FVC8-SOA-1S-SH12", 16) == 0);
	CHECK(std::strlen(fvc8::kMagic) == 16 || fvc8::kMagic[15] != '\0');

	static_assert(sizeof(fvc8::Note) == 24, "Note size");
	static_assert(sizeof(fvc8::SpamTrack) == 40, "SpamTrack size");
	CHECK(sizeof(fvc8::Note) == 24);
	CHECK(sizeof(fvc8::SpamTrack) == 40);

	// U128 arithmetic and compare.
	fvc8::U128 a(0xFFFFFFFFFFFFFFFFull, 0ull);
	fvc8::U128 b(1ull, 0ull);
	fvc8::U128 c = a + b;
	CHECK(c.lo == 0ull && c.hi == 1ull);
	CHECK(c > a && a < c && c != a);
	fvc8::U128 d = c - b;
	CHECK(d == a);
	fvc8::U128 e(5ull, 2ull);
	CHECK(e + fvc8::U128(1ull) == fvc8::U128(6ull, 2ull));
	CHECK(fvc8::U128(1ull, 0ull) < fvc8::U128(0ull, 1ull));

	// Position/duration normalization and second bucketing.
	CHECK(fvc8::dblBits(fvc8::normPos(-1.0)) == fvc8::dblBits(0.0));
	CHECK(fvc8::dblBits(fvc8::normPos(std::nan(""))) == fvc8::dblBits(0.0));
	CHECK(fvc8::dblBits(fvc8::normPos(std::numeric_limits<double>::infinity())) == fvc8::dblBits(0.0));
	CHECK(fvc8::dblBits(fvc8::normPos(-0.0)) == fvc8::dblBits(0.0));
	CHECK(fvc8::normPos(1.25) == 1.25);
	CHECK(fvc8::normDur(-0.5) == 0.0);
	CHECK(fvc8::normDur(std::nan("")) == 0.0);
	CHECK(fvc8::normDur(std::numeric_limits<double>::infinity()) == 0.0);
	CHECK(fvc8::normDur(0.125) == 0.125);
	CHECK(fvc8::secondOf(0.0) == 0);
	CHECK(fvc8::secondOf(0.999999) == 0);
	CHECK(fvc8::secondOf(1.0) == 1);
	CHECK(fvc8::secondOf(4294967296.25) == 4294967296LL);
	CHECK(fvc8::secondOf(1e300) == 9000000000000000LL);

	// Sign bit helpers.
	fvc8::Note n = mk(3.5, 0.75, 7, 2, 5);
	CHECK((fvc8::dblBits(n.pos) & fvc8::kSignBit) == 0ull);
	CHECK(fvc8::bitsDbl(fvc8::dblBits(n.pos) | fvc8::kSignBit) != n.pos);
	CHECK(fvc8::bitsDbl((fvc8::dblBits(n.pos) | fvc8::kSignBit) & ~fvc8::kSignBit) == n.pos);
	CHECK(n.lane() == 5 && n.type() == 2);
	n.setKind(0x123456, 0xAB);
	CHECK(n.type() == 0x123456 && n.lane() == 0xAB);
}

static void testHeaderLayoutAndOffsets() {
	std::vector<fvc8::Note> notes = {
		mk(0.0, 0.0, 0, 0, 0),
		mk(0.25, 0.5, 1, 1, 1),
		mk(1.25, 0.0, 2, 2, 2)
	};
	std::vector<uint8_t> file;
	CHECK(fvc8::encodeFileWithTracks(notes, {}, file));
	CHECK(file.size() > fvc8::kHeaderBytes);
	CHECK(std::memcmp(file.data(), fvc8::kMagic, 16) == 0);
	CHECK(u16At(file, 16) == fvc8::kVersion);
	CHECK(u16At(file, 18) == fvc8::kHeaderBytes);
	CHECK(u32At(file, 20) == 0);
	fvc8::FileHeaderInfo h;
	CHECK(fvc8::parseFileHeader(file.data(), file.size(), h));
	CHECK(h.version == 12 && h.headerBytes == 144 && h.flags == 0);
	CHECK(h.laneRange == 3 && h.typeRange == 3 && h.indexRange == 3);
	CHECK(h.laneOffset == u64At(file, fvc8::kOffLaneOffset));
	CHECK(h.typeOffset == u64At(file, fvc8::kOffTypeOffset));
	CHECK(h.indexOffset == u64At(file, fvc8::kOffIndexOffset));
	CHECK(h.positionsOffset == fvc8::kHeaderBytes);
	CHECK(h.positionsOffset == 144);
	CHECK(h.laneOffset > h.positionsOffset && h.typeOffset > h.laneOffset
		&& h.indexOffset > h.typeOffset && h.spamOffset > h.indexOffset);
	CHECK(h.totalBytes == file.size());
	CHECK(h.dataOffset == 144);
	CHECK(h.regularNoteCount == 3);
	CHECK(h.totalNotes == fvc8::U128(3));
	CHECK(h.spamTrackCount == 0 && h.spamBytes == 16);
	CHECK(h.spamOffset + h.spamBytes == file.size());

	// Each plane container appears at its 64-bit header offset.
	const uint64_t planeOffsets[4] = { h.positionsOffset, h.laneOffset, h.typeOffset, h.indexOffset };
	const uint64_t planeEnds[4] = { h.laneOffset, h.typeOffset, h.indexOffset, h.spamOffset };
	for (int p = 0; p < 4; ++p) {
		CHECK(u64At(file, (size_t)planeOffsets[p] + fvc8::kContainerOffShardCount) == 2ull);
		CHECK(u64At(file, (size_t)planeOffsets[p] + fvc8::kContainerOffBytes) == planeEnds[p] - planeOffsets[p]);
		CHECK(u64At(file, (size_t)planeOffsets[p] + fvc8::kContainerOffBytes) >= 32ull);
		CHECK(u64At(file, (size_t)planeOffsets[p] + fvc8::kContainerOffReserved0) == 0ull);
		CHECK(u64At(file, (size_t)planeOffsets[p] + fvc8::kContainerOffReserved1) == 0ull);
	}

	// 64-bit file position fields: a high-bit offset must be rejected, not
	// truncated to its low 32 bits.
	const fvc8::FileHeaderInfo orig = h;
	{
		std::vector<uint8_t> b = file;
		setU64(b, fvc8::kOffLaneOffset, orig.laneOffset | (1ull << 32));
		fvc8::FileHeaderInfo bad;
		CHECK(!fvc8::parseFileHeader(b.data(), b.size(), bad));
		rejectFile(b);
	}
	{
		std::vector<uint8_t> b = file;
		setU64(b, fvc8::kOffPositionsOffset, orig.positionsOffset | (1ull << 32));
		fvc8::FileHeaderInfo bad;
		CHECK(!fvc8::parseFileHeader(b.data(), b.size(), bad));
		rejectFile(b);
	}
	{
		std::vector<uint8_t> b = file;
		const size_t payload = shardPayloadOffset(file, planeOffsets[0], 0);
		const uint64_t dirEntryOff = planeOffsets[0] + fvc8::kContainerHeaderBytes;
		setU64(b, (size_t)dirEntryOff + fvc8::kShardDirOffPayloadOffset,
			payload | (1ull << 32));
		rejectFile(b);
	}
	// Header rejects short files and bad header sizes.
	fvc8::FileHeaderInfo bad;
	CHECK(!fvc8::parseFileHeader(file.data(), fvc8::kHeaderBytes - 1, bad));
	CHECK(!fvc8::parseFileHeader(nullptr, file.size(), bad));
	{
		std::vector<uint8_t> b = file;
		setU16(b, fvc8::kOffVersion, 13);
		CHECK(!fvc8::parseFileHeader(b.data(), b.size(), bad));
	}
	{
		std::vector<uint8_t> b = file;
		setU16(b, fvc8::kOffHeaderBytes, 140);
		CHECK(!fvc8::parseFileHeader(b.data(), b.size(), bad));
	}
}

static void testOneSecondShardsAndSoA() {
	std::vector<fvc8::Note> notes = {
		mk(0.0, 0.0, 0, 1, 2),
		mk(0.125, 0.5, 1, 0, 0),
		mk(0.75, 0.0, 2, 2, 1),
		mk(0.999, 0.0, 3, 1, 2),
		mk(1.0, 0.25, 4, 3, 1),
		mk(1.5, 0.0, 5, 0, 0),
		mk(3.25, 0.0, 6, 0, 3)
	};
	std::vector<uint8_t> file;
	CHECK(fvc8::encodeFileWithTracks(notes, {}, file));
	uint32_t sc = 0;
	fvc8::U128 tn;
	CHECK(fvc8::parseFile(file.data(), file.size(), sc, tn));
	CHECK(sc == 3u); // one mini shard per occupied second: 0, 1, 3
	CHECK(tn == fvc8::U128(7));
	fvc8::FileHeaderInfo h;
	CHECK(fvc8::parseFileHeader(file.data(), file.size(), h));
	CHECK(h.laneRange == 4 && h.typeRange == 4 && h.indexRange == 7);
	CHECK(h.regularNoteCount == 7 && h.spamTrackCount == 0);

	const int64_t expSec[3] = { 0, 1, 3 };
	const uint64_t expCount[3] = { 4, 2, 1 };
	const double expFirst[3] = { 0.0, 1.0, 3.25 };
	const double expLast[3] = { 0.999, 1.5, 3.25 };
	const uint64_t expHold[3] = { 1, 1, 0 };
	const uint64_t expPosWords[3] = { 5, 3, 1 };
	const uint8_t expLane[3][4] = { { 2, 0, 1, 2 }, { 1, 0, 0, 0 }, { 3, 0, 0, 0 } };
	const uint32_t expType[3][4] = { { 1, 0, 2, 1 }, { 3, 0, 0, 0 }, { 0, 0, 0, 0 } };
	const uint32_t expIdx[3][4] = { { 0, 1, 2, 3 }, { 4, 5, 0, 0 }, { 6, 0, 0, 0 } };

	for (uint32_t s = 0; s < sc; ++s) {
		fvc8::DirEntry e;
		fvc8::ShardStats st;
		CHECK(fvc8::dirEntryAt(file.data(), file.size(), s, e));
		const size_t payload = (size_t)e.payloadOffset;
		CHECK(fvc8::parseShardHeader(file.data() + payload, (size_t)e.payloadBytes, st));
		CHECK(e.sec == expSec[s]);
		CHECK(e.noteCount == fvc8::U128(expCount[s]));
		CHECK(st.sec == expSec[s]);
		CHECK(fvc8::dblBits(st.startSec) == fvc8::dblBits((double)expSec[s]));
		CHECK(fvc8::dblBits(st.spanSec) == fvc8::dblBits(fvc8::kShardDurationSec));
		CHECK(st.spanSec == 1.0);
		CHECK(st.noteCount == expCount[s]);
		CHECK(st.holdCount == expHold[s]);
		CHECK(st.dataBytes == e.payloadBytes - fvc8::kShardHeaderBytes);
		CHECK(fvc8::dblBits(st.firstPos) == fvc8::dblBits(expFirst[s]));
		CHECK(fvc8::dblBits(st.lastPos) == fvc8::dblBits(expLast[s]));
		CHECK(e.firstPos == expFirst[s] && e.lastPos == expLast[s]);
		CHECK(fvc8::dblBits(fvc8::getF64(file.data() + payload + fvc8::kShardOffStartSec))
			== fvc8::dblBits((double)expSec[s]));
		CHECK(fvc8::getF64(file.data() + payload + fvc8::kShardOffSpanSec) == 1.0);
		CHECK(fvc8::getU64(file.data() + payload + fvc8::kShardOffNoteCount) == expCount[s]);
		CHECK(fvc8::getU64(file.data() + payload + fvc8::kShardOffDataBytes)
			== e.payloadBytes - fvc8::kShardHeaderBytes);
		for (uint32_t r = 0; r < 4; ++r)
			CHECK(fvc8::getU64(file.data() + payload + fvc8::kShardOffReserved0 + r * 8u) == 0ull);

		// Each plane has one 1-second container per mini shard.
		const size_t posPayload = planePayloadOffset(file, fvc8::kOffPositionsOffset, s);
		const size_t lanePayload = planePayloadOffset(file, fvc8::kOffLaneOffset, s);
		const size_t typePayload = planePayloadOffset(file, fvc8::kOffTypeOffset, s);
		const size_t indexPayload = planePayloadOffset(file, fvc8::kOffIndexOffset, s);
		const size_t posBody = posPayload + fvc8::kShardHeaderBytes;
		const size_t laneBody = lanePayload + fvc8::kShardHeaderBytes;
		const size_t typeBody = typePayload + fvc8::kShardHeaderBytes;
		const size_t indexBody = indexPayload + fvc8::kShardHeaderBytes;
		CHECK(fvc8::getU64(file.data() + posPayload + fvc8::kShardOffDataBytes)
			== expPosWords[s] * 8ull);
		CHECK(fvc8::getU64(file.data() + lanePayload + fvc8::kShardOffDataBytes) == expCount[s]);
		CHECK(fvc8::getU64(file.data() + typePayload + fvc8::kShardOffDataBytes) == expCount[s] * 4ull);
		CHECK(fvc8::getU64(file.data() + indexPayload + fvc8::kShardOffDataBytes) == expCount[s] * 4ull);

		// Position stream: hold positions have sign bit 1 and an inline float64
		// duration word, followed by the next position.
		if (s == 0u) {
			CHECK(u64At(file, posBody + 0) == fvc8::dblBits(0.0));
			CHECK(u64At(file, posBody + 8) == (fvc8::dblBits(0.125) | fvc8::kSignBit));
			CHECK(u64At(file, posBody + 16) == fvc8::dblBits(0.5));
			CHECK(u64At(file, posBody + 24) == fvc8::dblBits(0.75));
			CHECK(u64At(file, posBody + 32) == fvc8::dblBits(0.999));
		} else if (s == 1u) {
			CHECK(u64At(file, posBody + 0) == (fvc8::dblBits(1.0) | fvc8::kSignBit));
			CHECK(u64At(file, posBody + 8) == fvc8::dblBits(0.25));
			CHECK(u64At(file, posBody + 16) == fvc8::dblBits(1.5));
		} else {
			CHECK(u64At(file, posBody + 0) == fvc8::dblBits(3.25));
		}
		for (uint64_t k = 0; k < expCount[s]; ++k) {
			const uint8_t lane = file[laneBody + (size_t)k];
			const uint32_t type = u32At(file, typeBody + (size_t)k * 4u);
			const uint32_t idx = u32At(file, indexBody + (size_t)k * 4u);
			CHECK(lane == expLane[s][k]);
			CHECK(type == expType[s][k]);
			CHECK(idx == expIdx[s][k]);
		}
	}

	std::vector<fvc8::Note> decoded, compact;
	std::vector<fvc8::SpamTrack> tracks;
	CHECK(fvc8::decodeFile(file.data(), file.size(), decoded));
	CHECK(notesEq(decoded, notes));
	CHECK(fvc8::decodeFileCompact(file.data(), file.size(), compact, tracks));
	CHECK(tracks.empty());
	CHECK(notesEq(compact, notes));
	{
		fvc8::DirEntry tmpEntry;
		CHECK(!fvc8::dirEntryAt(file.data(), file.size(), 3, tmpEntry));
	}
}

static void testHoldSignBitStream() {
	std::vector<fvc8::Note> notes = {
		mk(0.0, 0.0, 0, 0, 0),
		mk(0.125, 1.5, 1, 1, 1),
		mk(0.25, 0.0, 2, 2, 2),
		mk(0.5, 0.25, 3, 3, 3),
		mk(0.75, 0.0, 4, 0, 0)
	};
	std::vector<uint8_t> file;
	CHECK(fvc8::encodeFileWithTracks(notes, {}, file));
	fvc8::FileHeaderInfo h;
	CHECK(fvc8::parseFileHeader(file.data(), file.size(), h));
	CHECK(h.regularNoteCount == 5 && h.totalNotes == fvc8::U128(5));
	const size_t payload = planePayloadOffset(file, fvc8::kOffPositionsOffset, 0);
	const size_t body = payload + fvc8::kShardHeaderBytes;
	CHECK(fvc8::getU64(file.data() + payload + fvc8::kShardOffDataBytes) == 7ull * 8ull);
	const uint64_t w0 = u64At(file, body + 0);
	const uint64_t w1 = u64At(file, body + 8);
	const uint64_t w2 = u64At(file, body + 16);
	const uint64_t w3 = u64At(file, body + 24);
	const uint64_t w4 = u64At(file, body + 32);
	const uint64_t w5 = u64At(file, body + 40);
	const uint64_t w6 = u64At(file, body + 48);
	CHECK(w0 == fvc8::dblBits(0.0) && (w0 & fvc8::kSignBit) == 0ull);
	CHECK(w1 == (fvc8::dblBits(0.125) | fvc8::kSignBit));
	CHECK(w2 == fvc8::dblBits(1.5));
	CHECK(w3 == fvc8::dblBits(0.25) && (w3 & fvc8::kSignBit) == 0ull);
	CHECK(w4 == (fvc8::dblBits(0.5) | fvc8::kSignBit));
	CHECK(w5 == fvc8::dblBits(0.25));
	CHECK(w6 == fvc8::dblBits(0.75) && (w6 & fvc8::kSignBit) == 0ull);

	// Hold position at zero still uses the sign bit.
	std::vector<fvc8::Note> zeroHold = { mk(0.0, 0.5, 0, 0, 0) };
	std::vector<uint8_t> zf;
	CHECK(fvc8::encodeFile(zeroHold, zf));
	CHECK(fvc8::parseFileHeader(zf.data(), zf.size(), h));
	const size_t zp = planePayloadOffset(zf, fvc8::kOffPositionsOffset, 0);
	CHECK(u64At(zf, zp + fvc8::kShardHeaderBytes) == fvc8::kSignBit);
	CHECK(u64At(zf, zp + fvc8::kShardHeaderBytes + 8) == fvc8::dblBits(0.5));

	// Positions above 32 bits of seconds remain exact 64-bit shard times.
	std::vector<fvc8::Note> big = {
		mk(4294967296.25, 0.0, 1, 1, 1),
		mk(4294967296.75, 0.5, 2, 2, 2),
		mk(8589934592.5, 0.0, 3, 3, 3)
	};
	std::vector<uint8_t> bigFile;
	CHECK(fvc8::encodeFileWithTracks(big, {}, bigFile));
	uint32_t sc = 0;
	fvc8::U128 tn;
	CHECK(fvc8::parseFile(bigFile.data(), bigFile.size(), sc, tn));
	CHECK(sc == 2u && tn == fvc8::U128(3));
	fvc8::DirEntry e;
	CHECK(fvc8::dirEntryAt(bigFile.data(), bigFile.size(), 0, e));
	CHECK(e.sec == 4294967296LL);
	CHECK(e.noteCount == fvc8::U128(2));
	CHECK(fvc8::dirEntryAt(bigFile.data(), bigFile.size(), 1, e));
	CHECK(e.sec == 8589934592LL);
	std::vector<fvc8::Note> decoded;
	CHECK(fvc8::decodeFile(bigFile.data(), bigFile.size(), decoded));
	CHECK(notesEq(decoded, big));
}

static void testRoundTrip() {
	std::vector<fvc8::Note> notes = {
		mk(0.0, 0.0, 0, 0, 0),
		mk(0.25, 1.75, 1, 1, 1),
		mk(0.25, 0.0, 2, 2, 2), // same-position chord partner
		mk(0.25, 0.0, 3, 3, 3),
		mk(1.5, 0.125, 0xFFFFFFFEu, 0xFFFFFFu, 0xFFu),
		mk(2.0, 0.5, 4, 0, 0),
		mk(2.0, 0.0, 5, 1, 1),
		mk(4.75, 2.5, 6, 2, 2)
	};
	std::vector<uint8_t> file;
	CHECK(fvc8::encodeFileWithTracks(notes, {}, file));
	std::vector<fvc8::Note> full, compact;
	std::vector<fvc8::SpamTrack> tracks;
	CHECK(fvc8::decodeFile(file.data(), file.size(), full));
	CHECK(notesEq(full, notes));
	CHECK(fvc8::decodeFileCompact(file.data(), file.size(), compact, tracks));
	CHECK(tracks.empty());
	CHECK(notesEq(compact, notes));
	fvc8::FileHeaderInfo h;
	CHECK(fvc8::parseFileHeader(file.data(), file.size(), h));
	CHECK(h.laneRange == 256 && h.typeRange == 0x1000000ull && h.indexRange == 0xFFFFFFFFull);
	CHECK(h.regularNoteCount == notes.size() && h.totalNotes == fvc8::U128(notes.size()));

	// In-place sorted order is preserved exactly (including equal positions).
	std::vector<uint8_t> file2;
	CHECK(fvc8::encodeFileWithTracks(notes, {}, file2));
	CHECK(file == file2); // deterministic

	// Unsorted and unnormalized input normalizes and sorts stably.
	std::vector<fvc8::Note> messy = notes;
	std::reverse(messy.begin(), messy.end());
	messy.push_back(mk(-5.0, -2.0, 9, 0, 0));       // -> 0.0 tap
	messy.push_back(mk(std::nan(""), std::nan(""), 10, 1, 1)); // -> 0.0 tap
	messy.push_back(mk(1.5, std::numeric_limits<double>::infinity(), 11, 1, 1));
	std::vector<uint8_t> messyFile;
	CHECK(fvc8::encodeFile(messy, messyFile));
	std::vector<fvc8::Note> want = sortedByPos(normalized(messy));
	std::vector<fvc8::Note> got;
	CHECK(fvc8::decodeFile(messyFile.data(), messyFile.size(), got));
	CHECK(notesEq(got, want));

	// Invalid index sentinel is rejected by both encoders.
	std::vector<fvc8::Note> bad = { mk(0.5, 0.0, 0xFFFFFFFFu, 0, 0) };
	std::vector<uint8_t> badOut;
	CHECK(!fvc8::encodeFileWithTracks(bad, {}, badOut));
	CHECK(!fvc8::encodeFile(bad, badOut));
}

static void testEmptyFile() {
	std::vector<uint8_t> file;
	CHECK(fvc8::encodeFile({}, file));
	CHECK(file.size() == 288u); // 144 + 4 * 32 + 16
	uint32_t sc = 99;
	fvc8::U128 tn(99);
	CHECK(fvc8::parseFile(file.data(), file.size(), sc, tn));
	CHECK(sc == 0u && tn == fvc8::U128(0));
	fvc8::FileHeaderInfo h;
	CHECK(fvc8::parseFileHeader(file.data(), file.size(), h));
	CHECK(h.positionsOffset == 144 && h.laneOffset == 176 && h.typeOffset == 208
		&& h.indexOffset == 240 && h.spamOffset == 272);
	CHECK(h.positionsOffset + 32 == h.laneOffset && h.laneOffset + 32 == h.typeOffset
		&& h.typeOffset + 32 == h.indexOffset && h.indexOffset + 32 == h.spamOffset);
	CHECK(h.spamBytes == 16 && h.spamTrackCount == 0);
	CHECK(h.totalBytes == 288 && h.regularNoteCount == 0 && h.totalNotes == fvc8::U128(0));
	CHECK(h.laneRange == 1 && h.typeRange == 1 && h.indexRange == 1);
	for (uint64_t off : { h.positionsOffset, h.laneOffset, h.typeOffset, h.indexOffset }) {
		CHECK(u64At(file, (size_t)off) == 0ull);
		CHECK(u64At(file, (size_t)off + 8) == 32ull);
		CHECK(u64At(file, (size_t)off + 16) == 0ull);
		CHECK(u64At(file, (size_t)off + 24) == 0ull);
	}
	CHECK(u64At(file, (size_t)h.spamOffset) == 0ull);
	CHECK(u64At(file, (size_t)h.spamOffset + 8) == 0ull);
	std::vector<fvc8::Note> notes, full;
	std::vector<fvc8::SpamTrack> tracks;
	CHECK(fvc8::decodeFileCompact(file.data(), file.size(), notes, tracks));
	CHECK(notes.empty() && tracks.empty());
	CHECK(fvc8::decodeFile(file.data(), file.size(), full));
	CHECK(full.empty());
	{
		fvc8::DirEntry tmpEntry;
		CHECK(!fvc8::dirEntryAt(file.data(), file.size(), 0, tmpEntry));
	}
}

static void testRangesFromActualValues() {
	std::vector<fvc8::Note> notes = {
		mk(0.1, 0.0, 4, 3, 2),
		mk(1.2, 0.0, 2, 1, 0)
	};
	std::vector<uint8_t> file;
	CHECK(fvc8::encodeFileWithTracks(notes, {}, file));
	fvc8::FileHeaderInfo h;
	CHECK(fvc8::parseFileHeader(file.data(), file.size(), h));
	CHECK(h.laneRange == 3 && h.typeRange == 4 && h.indexRange == 5);
	CHECK(u64At(file, fvc8::kOffLaneRange) == 3);
	CHECK(u64At(file, fvc8::kOffTypeRange) == 4);
	CHECK(u64At(file, fvc8::kOffIndexRange) == 5);
	std::vector<fvc8::Note> out;
	CHECK(fvc8::decodeFile(file.data(), file.size(), out));
	CHECK(notesEq(out, notes));

	// Max legal values.
	std::vector<fvc8::Note> maxNotes = {
		mk(0.0, 0.0, 0xFFFFFFFEu, 0xFFFFFFu, 0xFFu)
	};
	std::vector<uint8_t> maxFile;
	CHECK(fvc8::encodeFileWithTracks(maxNotes, {}, maxFile));
	CHECK(fvc8::parseFileHeader(maxFile.data(), maxFile.size(), h));
	CHECK(h.laneRange == 256 && h.typeRange == 0x1000000ull && h.indexRange == 0xFFFFFFFFull);
	std::vector<fvc8::Note> maxOut;
	CHECK(fvc8::decodeFile(maxFile.data(), maxFile.size(), maxOut));
	CHECK(notesEq(maxOut, maxNotes));
}

static void testParseShardHeaderAndDir() {
	std::vector<fvc8::Note> notes = {
		mk(0.125, 0.5, 0, 0, 0),
		mk(0.5, 0.0, 1, 1, 1),
		mk(1.25, 0.0, 2, 2, 2),
		mk(1.75, 0.75, 3, 3, 3)
	};
	std::vector<uint8_t> file;
	CHECK(fvc8::encodeFileWithTracks(notes, {}, file));
	uint32_t sc = 0;
	fvc8::U128 tn;
	CHECK(fvc8::parseFile(file.data(), file.size(), sc, tn));
	CHECK(sc == 2u && tn == fvc8::U128(4));
	fvc8::ShardStats badSt;
	CHECK(!fvc8::parseShardHeader(nullptr, 0, badSt));
	CHECK(!fvc8::parseShardHeader(file.data(), 63, badSt));
	for (uint32_t s = 0; s < sc; ++s) {
		fvc8::DirEntry e;
		CHECK(fvc8::dirEntryAt(file.data(), file.size(), s, e));
		fvc8::ShardStats st;
		CHECK(fvc8::parseShardHeader(file.data() + e.payloadOffset, (size_t)e.payloadBytes, st));
		CHECK(st.sec == e.sec);
		CHECK(st.spanSec == 1.0);
		CHECK(st.startSec == (double)e.sec);
		CHECK(st.noteCount == e.noteCount.lo);
		CHECK(st.dataBytes == e.payloadBytes - fvc8::kShardHeaderBytes);
		CHECK(fvc8::dblBits(st.firstPos) == fvc8::dblBits(e.firstPos));
		CHECK(fvc8::dblBits(st.lastPos) == fvc8::dblBits(e.lastPos));
		CHECK(st.holdCount == 1ull);
		// Standalone shard payload rejects trailing or missing bytes.
		std::vector<uint8_t> payload(file.begin() + (long)e.payloadOffset,
			file.begin() + (long)(e.payloadOffset + e.payloadBytes));
		std::vector<uint8_t> more = payload;
		more.insert(more.end(), 8, 0u);
		CHECK(!fvc8::parseShardHeader(more.data(), more.size(), st));
		std::vector<uint8_t> less = payload;
		less.pop_back();
		CHECK(!fvc8::parseShardHeader(less.data(), less.size(), st));
	}
	fvc8::DirEntry tmp;
	CHECK(!fvc8::dirEntryAt(file.data(), file.size(), sc, tmp));
	CHECK(!fvc8::dirEntryAt(file.data(), file.size() - 1, 0, tmp));
}

static void testCorruptionRejected() {
	std::vector<fvc8::Note> notes = {
		mk(0.0, 0.0, 0, 0, 0),
		mk(0.25, 0.5, 1, 1, 1),
		mk(0.75, 0.0, 2, 0, 0),
		mk(1.25, 0.0, 0, 2, 2),
		mk(1.5, 0.25, 3, 1, 1)
	};
	std::vector<uint8_t> file;
	CHECK(fvc8::encodeFileWithTracks(notes, {}, file));
	uint32_t sc = 99;
	fvc8::U128 tn;
	CHECK(fvc8::parseFile(file.data(), file.size(), sc, tn));
	CHECK(sc == 2u && tn == fvc8::U128(5));
	std::vector<fvc8::Note> checkNotes;
	CHECK(fvc8::decodeFile(file.data(), file.size(), checkNotes));
	CHECK(notesEq(checkNotes, notes));
	fvc8::FileHeaderInfo h;
	CHECK(fvc8::parseFileHeader(file.data(), file.size(), h));
	const size_t pos0 = planePayloadOffset(file, fvc8::kOffPositionsOffset, 0);
	const size_t pos1 = planePayloadOffset(file, fvc8::kOffPositionsOffset, 1);
	const size_t lane0 = planePayloadOffset(file, fvc8::kOffLaneOffset, 0);
	const size_t lane1 = planePayloadOffset(file, fvc8::kOffLaneOffset, 1);
	const size_t type0 = planePayloadOffset(file, fvc8::kOffTypeOffset, 0);
	const size_t type1 = planePayloadOffset(file, fvc8::kOffTypeOffset, 1);
	const size_t index0 = planePayloadOffset(file, fvc8::kOffIndexOffset, 0);
	const size_t index1 = planePayloadOffset(file, fvc8::kOffIndexOffset, 1);
	const size_t posBody0 = pos0 + fvc8::kShardHeaderBytes;
	const size_t posBody1 = pos1 + fvc8::kShardHeaderBytes;
	const size_t laneBody0 = lane0 + fvc8::kShardHeaderBytes;
	const size_t laneBody1 = lane1 + fvc8::kShardHeaderBytes;
	const size_t typeBody0 = type0 + fvc8::kShardHeaderBytes;
	const size_t typeBody1 = type1 + fvc8::kShardHeaderBytes;
	const size_t indexBody0 = index0 + fvc8::kShardHeaderBytes;
	const size_t indexBody1 = index1 + fvc8::kShardHeaderBytes;
	const size_t posDir0 = (size_t)h.positionsOffset + fvc8::kContainerHeaderBytes;
	const size_t posDir1 = posDir0 + fvc8::kShardDirEntryBytes;
	const size_t laneDir0 = (size_t)h.laneOffset + fvc8::kContainerHeaderBytes;

	// Magic byte flips (all 16 bytes).
	for (size_t i = 0; i < 16; ++i) {
		std::vector<uint8_t> b = file;
		b[i] = (uint8_t)(b[i] ^ 0x01u);
		fvc8::FileHeaderInfo bad;
		CHECK(!fvc8::parseFileHeader(b.data(), b.size(), bad));
		rejectFile(b);
	}

	auto mutate = [&](auto fn) {
		std::vector<uint8_t> b = file;
		fn(b);
		rejectFile(b);
	};

	// Header fields.
	mutate([&](std::vector<uint8_t>& b) { setU16(b, fvc8::kOffVersion, 11); });
	mutate([&](std::vector<uint8_t>& b) { setU16(b, fvc8::kOffVersion, 13); });
	mutate([&](std::vector<uint8_t>& b) { setU16(b, fvc8::kOffHeaderBytes, 140); });
	mutate([&](std::vector<uint8_t>& b) { setU16(b, fvc8::kOffHeaderBytes, 148); });
	mutate([&](std::vector<uint8_t>& b) { setU32(b, fvc8::kOffFlags, 1); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, fvc8::kOffDataOffset, 140); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, fvc8::kOffDataOffset, 148); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, fvc8::kOffTotalBytes, b.size() - 1); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, fvc8::kOffTotalBytes, b.size() + 1); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, fvc8::kOffTotalBytes, (1ull << 63) | b.size()); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, fvc8::kOffPositionsOffset, fvc8::kHeaderBytes + 8); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, fvc8::kOffPositionsOffset, 144ull | (1ull << 32)); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, fvc8::kOffLaneOffset, b.size()); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, fvc8::kOffLaneOffset, fvc8::kHeaderBytes); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, fvc8::kOffLaneOffset, h.laneOffset | (1ull << 32)); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, fvc8::kOffTypeOffset, h.laneOffset); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, fvc8::kOffTypeOffset, h.typeOffset + 8); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, fvc8::kOffIndexOffset, h.typeOffset); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, fvc8::kOffIndexOffset, h.indexOffset | (1ull << 32)); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, fvc8::kOffSpamOffset, h.spamOffset - 1); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, fvc8::kOffSpamOffset, b.size()); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, fvc8::kOffSpamOffset, h.indexOffset); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, fvc8::kOffSpamBytes, h.spamBytes - 1); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, fvc8::kOffSpamBytes, h.spamBytes + 8); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, fvc8::kOffSpamTrackCount, 1); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, fvc8::kOffRegularNoteCount, 4); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, fvc8::kOffRegularNoteCount, 6); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, fvc8::kOffTotalNotesLo, 4); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, fvc8::kOffTotalNotesLo, 6); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, fvc8::kOffTotalNotesHi, 1); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, fvc8::kOffLaneRange, 0); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, fvc8::kOffLaneRange, 4); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, fvc8::kOffLaneRange, 257); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, fvc8::kOffTypeRange, 0); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, fvc8::kOffTypeRange, 4); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, fvc8::kOffTypeRange, 0x1000001ull); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, fvc8::kOffIndexRange, 0); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, fvc8::kOffIndexRange, 5); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, fvc8::kOffIndexRange, 0x100000000ull); });

	// Container headers.
	for (uint64_t off : { h.positionsOffset, h.laneOffset, h.typeOffset, h.indexOffset }) {
		mutate([&](std::vector<uint8_t>& b) { setU64(b, (size_t)off + 0, 3); });
		mutate([&](std::vector<uint8_t>& b) { setU64(b, (size_t)off + 8, u64At(b, (size_t)off + 8) - 1); });
		mutate([&](std::vector<uint8_t>& b) { setU64(b, (size_t)off + 8, u64At(b, (size_t)off + 8) + 1); });
		mutate([&](std::vector<uint8_t>& b) { setU64(b, (size_t)off + fvc8::kContainerOffReserved0, 1); });
		mutate([&](std::vector<uint8_t>& b) { setU64(b, (size_t)off + fvc8::kContainerOffReserved1, 1); });
	}
	mutate([&](std::vector<uint8_t>& b) { setU64(b, (size_t)h.positionsOffset, 0); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, (size_t)h.laneOffset, 1); });

	// Directory entries.
	mutate([&](std::vector<uint8_t>& b) { setU64(b, posDir0 + fvc8::kShardDirOffSec, 1); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, posDir0 + fvc8::kShardDirOffSec, ~0ull); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, posDir0 + fvc8::kShardDirOffSec, 7); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, posDir0 + fvc8::kShardDirOffPayloadOffset, pos0 + 1); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, posDir0 + fvc8::kShardDirOffPayloadBytes, 100); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, posDir0 + fvc8::kShardDirOffValueCount, 4); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, posDir0 + fvc8::kShardDirOffValueCount, 5); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, posDir1 + fvc8::kShardDirOffSec, 0); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, posDir1 + fvc8::kShardDirOffSec, 9); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, posDir1 + fvc8::kShardDirOffPayloadOffset, pos0); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, posDir1 + fvc8::kShardDirOffValueCount, 1); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, posDir1 + fvc8::kShardDirOffValueCount, 3); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, laneDir0 + fvc8::kShardDirOffPayloadOffset, lane0 + 1); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, laneDir0 + fvc8::kShardDirOffSec, 1); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, laneDir0 + fvc8::kShardDirOffValueCount, 4); });

	// Shard headers for the positions plane and the other planes.
	mutate([&](std::vector<uint8_t>& b) { setF64(b, pos0 + fvc8::kShardOffStartSec, 1.0); });
	mutate([&](std::vector<uint8_t>& b) { setF64(b, pos0 + fvc8::kShardOffStartSec, 0.5); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, pos0 + fvc8::kShardOffStartSec, fvc8::dblBits(-0.0)); });
	mutate([&](std::vector<uint8_t>& b) { setF64(b, pos0 + fvc8::kShardOffStartSec, 1e16); });
	mutate([&](std::vector<uint8_t>& b) { setF64(b, pos0 + fvc8::kShardOffSpanSec, 0.5); });
	mutate([&](std::vector<uint8_t>& b) { setF64(b, pos0 + fvc8::kShardOffSpanSec, 2.0); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, pos0 + fvc8::kShardOffSpanSec, 0x7FF8000000000000ull); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, pos0 + fvc8::kShardOffNoteCount, 4); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, pos0 + fvc8::kShardOffNoteCount, 0); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, pos0 + fvc8::kShardOffNoteCount, 2); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, pos0 + fvc8::kShardOffDataBytes, 24); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, pos0 + fvc8::kShardOffDataBytes, 40); });
	for (uint32_t r = 0; r < 4; ++r)
		mutate([&](std::vector<uint8_t>& b) {
			setU64(b, pos0 + fvc8::kShardOffReserved0 + r * 8u, 1);
		});
	mutate([&](std::vector<uint8_t>& b) { setF64(b, lane0 + fvc8::kShardOffStartSec, 1.0); });
	mutate([&](std::vector<uint8_t>& b) { setF64(b, lane0 + fvc8::kShardOffSpanSec, 0.5); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, lane0 + fvc8::kShardOffNoteCount, 0); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, lane0 + fvc8::kShardOffDataBytes, 2); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, lane0 + fvc8::kShardOffReserved1, 1); });
	mutate([&](std::vector<uint8_t>& b) { setF64(b, type0 + fvc8::kShardOffStartSec, 3.0); });
	mutate([&](std::vector<uint8_t>& b) { setF64(b, type0 + fvc8::kShardOffSpanSec, 1.0 + 0x1p-52); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, type0 + fvc8::kShardOffNoteCount, 1); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, type0 + fvc8::kShardOffDataBytes, 8); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, type0 + fvc8::kShardOffReserved2, 1); });
	mutate([&](std::vector<uint8_t>& b) { setF64(b, index0 + fvc8::kShardOffStartSec, 2.0); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, index0 + fvc8::kShardOffDataBytes, 7); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, index0 + fvc8::kShardOffNoteCount, 1); });

	// Position stream: sign-bit hold handling, duration validation, bounds,
	// ordering, and stream truncation/extension.
	mutate([&](std::vector<uint8_t>& b) { setU64(b, posBody0 + 0, fvc8::dblBits(0.0) | fvc8::kSignBit); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, posBody0 + 24, fvc8::dblBits(0.75) | fvc8::kSignBit); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, posBody0 + 8, fvc8::dblBits(0.25)); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, posBody0 + 16, fvc8::dblBits(0.5) | fvc8::kSignBit); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, posBody0 + 16, 0ull); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, posBody0 + 16, 0x7FF8000000000000ull); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, posBody0 + 16, 0x7FF0000000000000ull); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, posBody0 + 16, fvc8::dblBits(-0.5)); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, posBody0 + 0, 0x7FF8000000000000ull); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, posBody0 + 0, 0x7FF0000000000000ull); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, posBody0 + 0, ~0ull); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, posBody0 + 0, fvc8::dblBits(1.0)); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, posBody0 + 0, fvc8::dblBits(-1.0)); });
	{
		std::vector<uint8_t> b = file;
		const uint64_t w0 = u64At(b, posBody0 + 0);
		const uint64_t w3 = u64At(b, posBody0 + 24);
		setU64(b, posBody0 + 0, w3);
		setU64(b, posBody0 + 24, w0);
		rejectFile(b);
	}
	mutate([&](std::vector<uint8_t>& b) { setU64(b, posBody1 + 0, fvc8::dblBits(3.0)); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, posBody1 + 16, fvc8::dblBits(0.25) | fvc8::kSignBit); });
	mutate([&](std::vector<uint8_t>& b) { setU64(b, posBody1 + 8, fvc8::dblBits(1.5)); });

	// Lane, type and index values must stay within the header ranges.
	mutate([&](std::vector<uint8_t>& b) { b[laneBody0 + 0] = 3; });
	mutate([&](std::vector<uint8_t>& b) { b[laneBody0 + 1] = 255; });
	mutate([&](std::vector<uint8_t>& b) { b[laneBody1 + 0] = 3; });
	mutate([&](std::vector<uint8_t>& b) { setU32(b, typeBody0 + 0, 3); });
	mutate([&](std::vector<uint8_t>& b) { setU32(b, typeBody0 + 0, 0xFFFFFFFFu); });
	mutate([&](std::vector<uint8_t>& b) { setU32(b, typeBody1 + 0, 3); });
	mutate([&](std::vector<uint8_t>& b) { setU32(b, indexBody0 + 0, 4); });
	mutate([&](std::vector<uint8_t>& b) { setU32(b, indexBody0 + 0, 0xFFFFFFFFu); });
	mutate([&](std::vector<uint8_t>& b) { setU32(b, indexBody0 + 4, 0xFFFFFFFEu); });
	mutate([&](std::vector<uint8_t>& b) { setU32(b, indexBody1 + 0, 4); });

	// Whole-file trailing and missing bytes.
	{
		std::vector<uint8_t> b = file;
		b.push_back(0);
		rejectFile(b);
	}
	{
		std::vector<uint8_t> b = file;
		b.pop_back();
		rejectFile(b);
	}
}

static void testSpamTrackCompaction() {
	const uint64_t N = 10000000ull;
	const double step = std::ldexp(1.0, -16);
	const double basePos = 4.0;
	const double lastPos = fvc8::spamTrackPos(basePos, step, N - 1);
	std::vector<fvc8::Note> regular = {
		mk(0.25, 0.0, 0, 0, 0),
		mk(0.75, 0.5, 1, 1, 2),
		mk(1.25, 0.0, 2, 0, 1),
		mk(1.75, 0.25, 0, 2, 0),
		mk(lastPos + 0.5, 0.0, 1, 0, 0),
		mk(lastPos + 1.0, 0.5, 2, 1, 2),
		mk(lastPos + 1.5, 0.0, 0, 2, 1),
		mk(lastPos + 2.0, 0.25, 1, 0, 2)
	};
	fvc8::SpamTrack track;
	track.basePos = basePos;
	track.step = step;
	track.dur = 0.25;
	track.count = N;
	track.idx = 3;
	track.setKind(2, 1);
	CHECK(fvc8::spamTrackValid(track, true));
	CHECK(fvc8::spamTrackLastPos(track) == lastPos);
	std::vector<uint8_t> file;
	CHECK(fvc8::encodeFileWithTracks(regular, { track }, file));
	CHECK(file.size() < 2048u);
	uint32_t sc = 0;
	fvc8::U128 tn;
	CHECK(fvc8::parseFile(file.data(), file.size(), sc, tn));
	CHECK(sc == 4u);
	CHECK(tn == fvc8::U128(N + regular.size()));
	fvc8::FileHeaderInfo h;
	CHECK(fvc8::parseFileHeader(file.data(), file.size(), h));
	CHECK(h.regularNoteCount == regular.size());
	CHECK(h.spamTrackCount == 1 && h.spamBytes == 56);
	CHECK(h.totalNotes.lo == N + regular.size() && h.totalNotes.hi == 0);
	CHECK(h.spamOffset + h.spamBytes == file.size());
	std::vector<fvc8::Note> cnotes, full;
	std::vector<fvc8::SpamTrack> ctracks;
	CHECK(fvc8::decodeFileCompact(file.data(), file.size(), cnotes, ctracks));
	CHECK(cnotes.size() == regular.size());
	CHECK(notesEq(cnotes, regular));
	CHECK(ctracks.size() == 1u && sameTrackBits(ctracks[0], track));
	const size_t spamOff = (size_t)h.spamOffset;
	CHECK(u64At(file, spamOff) == 1ull);
	CHECK(u64At(file, spamOff + 8) == 0ull);
	CHECK(u64At(file, spamOff + 16) == fvc8::dblBits(basePos));
	CHECK(u64At(file, spamOff + 24) == fvc8::dblBits(step));
	CHECK(u64At(file, spamOff + 32) == fvc8::dblBits(0.25));
	CHECK(u64At(file, spamOff + 40) == N);
	CHECK(u64At(file, spamOff + 48) == fvc8::spamTrackKindWord(track));

	// Auto-detect on a 200,000-note run and full decode exactness.
	{
		const uint64_t M = 200000ull;
		std::vector<fvc8::Note> all = regular;
		for (uint64_t i = 0; i < M; ++i)
			all.push_back(mk(fvc8::spamTrackPos(basePos, step, i), 0.25, 3, 2, 1));
		std::vector<uint8_t> f;
		CHECK(fvc8::encodeFile(all, f));
		CHECK(f.size() < 2048u);
		uint32_t scc = 0;
		fvc8::U128 tnn;
		CHECK(fvc8::parseFile(f.data(), f.size(), scc, tnn));
		CHECK(scc == 4u && tnn == fvc8::U128(all.size()));
		fvc8::FileHeaderInfo fh;
		CHECK(fvc8::parseFileHeader(f.data(), f.size(), fh));
		CHECK(fh.regularNoteCount == regular.size() && fh.spamTrackCount == 1);
		std::vector<fvc8::Note> autoRegular, autoFull;
		std::vector<fvc8::SpamTrack> autoTracks;
		CHECK(fvc8::decodeFileCompact(f.data(), f.size(), autoRegular, autoTracks));
		CHECK(notesEq(autoRegular, regular));
		CHECK(autoTracks.size() == 1u && autoTracks[0].count == M);
		CHECK(fvc8::dblBits(autoTracks[0].basePos) == fvc8::dblBits(basePos));
		CHECK(fvc8::dblBits(autoTracks[0].step) == fvc8::dblBits(step));
		CHECK(autoTracks[0].idx == 3 && autoTracks[0].type() == 2 && autoTracks[0].lane() == 1);
		CHECK(fvc8::decodeFile(f.data(), f.size(), autoFull));
		CHECK(autoFull.size() == all.size());
		std::vector<fvc8::Note> g = autoFull, w = all;
		sortCanonical(g);
		sortCanonical(w);
		CHECK(notesEq(g, w));
	}

	// Two huge tracks: compact decode works above 2^32 total notes; full
	// expansion refuses counts that do not fit its 32-bit API.
	{
		fvc8::SpamTrack a;
		a.basePos = 2.0; a.step = 1e-9; a.dur = 0.0; a.count = 2200000000ull;
		a.idx = 0; a.setKind(0, 0);
		fvc8::SpamTrack b = a;
		b.count = 2300000000ull; b.idx = 1; b.setKind(1, 1);
		CHECK(fvc8::spamTrackValid(a, true) && fvc8::spamTrackValid(b, true));
		std::vector<uint8_t> f;
		CHECK(fvc8::encodeFileWithTracks({}, { a, b }, f));
		CHECK(f.size() < 512u);
		uint32_t scc = 0;
		fvc8::U128 tnn;
		CHECK(fvc8::parseFile(f.data(), f.size(), scc, tnn));
		CHECK(scc == 0u);
		CHECK(tnn == fvc8::U128(4500000000ull));
		std::vector<fvc8::Note> rn, full;
		std::vector<fvc8::SpamTrack> tr;
		CHECK(fvc8::decodeFileCompact(f.data(), f.size(), rn, tr));
		CHECK(rn.empty() && tr.size() == 2u);
		CHECK(tr.size() == 2u && tr[0].count == a.count && tr[1].count == b.count);
		CHECK(!fvc8::decodeFile(f.data(), f.size(), full));
	}
}

static void testSpamTrackAutoDetect() {
	const double step = std::ldexp(1.0, -16);
	auto makeRun = [&](uint64_t count, double base, double st, double dur, uint32_t idx, uint32_t type, uint32_t lane) {
		std::vector<fvc8::Note> v;
		for (uint64_t i = 0; i < count; ++i)
			v.push_back(mk(fvc8::spamTrackPos(base, st, i), dur, idx, type, lane));
		return v;
	};
	// 7 exact dense notes stay literal; 8 become one track.
	{
		std::vector<fvc8::Note> n7 = makeRun(7, 1.0, step, 0.0, 0, 0, 0);
		std::vector<uint8_t> f;
		CHECK(fvc8::encodeFile(n7, f));
		std::vector<fvc8::Note> rn;
		std::vector<fvc8::SpamTrack> tr;
		CHECK(fvc8::decodeFileCompact(f.data(), f.size(), rn, tr));
		CHECK(rn.size() == 7u && tr.empty());
		fvc8::FileHeaderInfo h;
		CHECK(fvc8::parseFileHeader(f.data(), f.size(), h));
		CHECK(h.spamTrackCount == 0 && h.regularNoteCount == 7);

		std::vector<fvc8::Note> n8 = makeRun(8, 1.0, step, 0.0, 0, 0, 0);
		CHECK(fvc8::encodeFile(n8, f));
		CHECK(fvc8::decodeFileCompact(f.data(), f.size(), rn, tr));
		CHECK(rn.empty() && tr.size() == 1u && tr[0].count == 8u);
		CHECK(fvc8::parseFileHeader(f.data(), f.size(), h));
		CHECK(h.spamTrackCount == 1 && h.regularNoteCount == 0);
	}
	// Step at the auto-detect bound stays literal (strictly denser required).
	{
		const double boundStep = fvc8::kSpamAutoDetectMaxStep;
		std::vector<fvc8::Note> v = makeRun(8, 1.0, boundStep, 0.0, 0, 0, 0);
		std::vector<uint8_t> f;
		std::vector<fvc8::Note> rn;
		std::vector<fvc8::SpamTrack> tr;
		CHECK(fvc8::encodeFile(v, f));
		CHECK(fvc8::decodeFileCompact(f.data(), f.size(), rn, tr));
		CHECK(tr.empty() && rn.size() == 8u);
	}
	// Non-exact last position breaks the track.
	{
		std::vector<fvc8::Note> v = makeRun(8, 1.0, step, 0.0, 0, 0, 0);
		v[7].pos = std::nextafter(v[7].pos, std::numeric_limits<double>::infinity());
		std::vector<uint8_t> f;
		std::vector<fvc8::Note> rn;
		std::vector<fvc8::SpamTrack> tr;
		CHECK(fvc8::encodeFile(v, f));
		CHECK(fvc8::decodeFileCompact(f.data(), f.size(), rn, tr));
		CHECK(tr.empty() && rn.size() == 8u);
		std::vector<fvc8::Note> out;
		CHECK(fvc8::decodeFile(f.data(), f.size(), out));
		CHECK(notesEq(out, v));
	}
	// Different duration breaks the track.
	{
		std::vector<fvc8::Note> v = makeRun(8, 1.0, step, 0.0, 0, 0, 0);
		v[4].dur = 0.25;
		std::vector<uint8_t> f;
		std::vector<fvc8::Note> rn;
		std::vector<fvc8::SpamTrack> tr;
		CHECK(fvc8::encodeFile(v, f));
		CHECK(fvc8::decodeFileCompact(f.data(), f.size(), rn, tr));
		CHECK(tr.empty() && rn.size() == 8u);
	}
	// Huge base position with a tiny step: exact notes stay literal because
	// the track descriptor cannot prove strict increase at that magnitude.
	{
		const double hugeBase = 1e11;
		const double hugeStep = std::ldexp(1.0, -16);
		std::vector<fvc8::Note> v = makeRun(8, hugeBase, hugeStep, 0.0, 0, 0, 0);
		fvc8::SpamTrack probe;
		probe.basePos = hugeBase; probe.step = hugeStep; probe.dur = 0.0; probe.count = 8;
		CHECK(!fvc8::spamTrackValid(probe, true));
		std::vector<uint8_t> f;
		std::vector<fvc8::Note> rn, full;
		std::vector<fvc8::SpamTrack> tr;
		CHECK(fvc8::encodeFile(v, f));
		CHECK(fvc8::decodeFileCompact(f.data(), f.size(), rn, tr));
		CHECK(tr.empty() && rn.size() == 8u);
		CHECK(fvc8::decodeFile(f.data(), f.size(), full));
		CHECK(notesEq(sortedByPos(full), v));
	}
}

static void testSpamTrackMixed() {
	fvc8::SpamTrack tr;
	tr.basePos = 20.0;
	tr.step = 0.0001;
	tr.dur = 0.125;
	tr.count = 64;
	tr.idx = 1;
	tr.setKind(2, 3);
	CHECK(fvc8::spamTrackValid(tr, true));
	const double last = fvc8::spamTrackLastPos(tr);
	fvc8::Note before = mk(19.5, 0.0, 0, 0, 0);
	fvc8::Note rBase = mk(20.0, 0.0, 5, 0, 0);
	fvc8::Note rTie = mk(fvc8::spamTrackPos(20.0, tr.step, 5), 0.0, 0, 0, 0);
	fvc8::Note rMid = mk(fvc8::spamTrackPos(20.0, tr.step, 10), 0.25, 9, 1, 2);
	fvc8::Note rLast = mk(last, 0.0, 6, 0, 0);
	fvc8::Note after = mk(last + 0.5, 0.0, 0, 0, 0);
	std::vector<fvc8::Note> regular = { before, rBase, rTie, rMid, rLast, after };
	std::vector<uint8_t> file;
	CHECK(fvc8::encodeFileWithTracks(regular, { tr }, file));
	uint32_t sc = 0;
	fvc8::U128 tn;
	CHECK(fvc8::parseFile(file.data(), file.size(), sc, tn));
	CHECK(sc == 2u); // seconds 19 and 20
	CHECK(tn == fvc8::U128(64 + regular.size()));
	fvc8::FileHeaderInfo h;
	CHECK(fvc8::parseFileHeader(file.data(), file.size(), h));
	CHECK(h.regularNoteCount == regular.size());
	CHECK(h.spamTrackCount == 1);
	CHECK(h.laneRange == 3 && h.typeRange == 2 && h.indexRange == 10);

	std::vector<fvc8::Note> rn, full;
	std::vector<fvc8::SpamTrack> tracks;
	CHECK(fvc8::decodeFileCompact(file.data(), file.size(), rn, tracks));
	CHECK(notesEq(rn, regular));
	CHECK(tracks.size() == 1u && sameTrackBits(tracks[0], tr));
	CHECK(fvc8::decodeFile(file.data(), file.size(), full));
	CHECK(full.size() == 64 + regular.size());
	// Boundary ties: regular before spam at the track base; spam before
	// regular at the track last position. Strict-interior tie: spam before
	// regular in full decode (core mixed units keep regular before spam).
	CHECK(noteEq(full[0], before));
	CHECK(noteEq(full[1], rBase));
	CHECK(full[2].pos == 20.0 && full[2].idx == tr.idx && full[2].lane() == tr.lane());
	size_t spamBaseIdx = 2, rTieIdx = 0, spamTieIdx = 0, spamLastIdx = 0, rLastIdx = 0;
	for (size_t i = 0; i < full.size(); ++i) {
		if (fvc8::dblBits(full[i].pos) == fvc8::dblBits(rTie.pos) && full[i].idx == 0 && full[i].lane() == 0)
			rTieIdx = i;
		if (fvc8::dblBits(full[i].pos) == fvc8::dblBits(rTie.pos) && full[i].idx == tr.idx && full[i].lane() == tr.lane())
			spamTieIdx = i;
		if (fvc8::dblBits(full[i].pos) == fvc8::dblBits(last) && full[i].idx == tr.idx && full[i].lane() == tr.lane())
			spamLastIdx = i;
		if (fvc8::dblBits(full[i].pos) == fvc8::dblBits(last) && full[i].idx == 6 && full[i].lane() == 0)
			rLastIdx = i;
	}
	CHECK(spamBaseIdx < rTieIdx);
	CHECK(spamTieIdx + 1 == rTieIdx);
	CHECK(spamLastIdx + 1 == rLastIdx);
	CHECK(noteEq(full.back(), after));
	CHECK(full.size() == (size_t)(rLastIdx + 2));

	// Encoder rejects same-column interior notes, allows other columns, and
	// allows same-column notes at the exact endpoints.
	{
		std::vector<uint8_t> out;
		fvc8::Note sameInterior = mk(fvc8::spamTrackPos(20.0, tr.step, 10), 0.0, tr.idx, tr.type(), tr.lane());
		CHECK(!fvc8::encodeFileWithTracks({ sameInterior }, { tr }, out));
		CHECK(fvc8::encodeFileWithTracks({ mk(fvc8::spamTrackPos(20.0, tr.step, 10), 0.0, 0, 0, 0) }, { tr }, out));
		CHECK(fvc8::encodeFileWithTracks({ mk(fvc8::spamTrackPos(20.0, tr.step, 10), 0.0, tr.idx, tr.type(), 0) }, { tr }, out));
		CHECK(fvc8::encodeFileWithTracks({ mk(20.0, 0.0, tr.idx, tr.type(), tr.lane()) }, { tr }, out));
		CHECK(fvc8::encodeFileWithTracks({ mk(last, 0.0, tr.idx, tr.type(), tr.lane()) }, { tr }, out));
	}

	// Handcrafted same-column interior regular note is rejected by both
	// decoders after fixing the header ranges to match.
	{
		fvc8::Note other = mk(fvc8::spamTrackPos(20.0, tr.step, 10), 0.0, 0, 0, 0);
		std::vector<uint8_t> b;
		CHECK(fvc8::encodeFileWithTracks({ other }, { tr }, b));
		fvc8::FileHeaderInfo bh;
		CHECK(fvc8::parseFileHeader(b.data(), b.size(), bh));
		const size_t laneBody = planePayloadOffset(b, fvc8::kOffLaneOffset, 0) + fvc8::kShardHeaderBytes;
		const size_t typeBody = planePayloadOffset(b, fvc8::kOffTypeOffset, 0) + fvc8::kShardHeaderBytes;
		const size_t indexBody = planePayloadOffset(b, fvc8::kOffIndexOffset, 0) + fvc8::kShardHeaderBytes;
		b[laneBody] = (uint8_t)tr.lane();
		setU32(b, typeBody, tr.type());
		setU32(b, indexBody, tr.idx);
		setU64(b, fvc8::kOffLaneRange, (uint64_t)tr.lane() + 1ull);
		setU64(b, fvc8::kOffTypeRange, (uint64_t)tr.type() + 1ull);
		setU64(b, fvc8::kOffIndexRange, (uint64_t)tr.idx + 1ull);
		rejectFile(b);
	}

	// Aligned overlapping chord tracks on different columns are allowed.
	{
		fvc8::SpamTrack a, b;
		a.basePos = 2.0; a.step = 0.01; a.dur = 0.0; a.count = 8; a.idx = 0; a.setKind(0, 0);
		b.basePos = 2.0; b.step = 0.01; b.dur = 0.0; b.count = 8; b.idx = 1; b.setKind(1, 1);
		std::vector<uint8_t> f;
		CHECK(fvc8::encodeFileWithTracks({}, { a, b }, f));
		std::vector<fvc8::Note> rn2, full2;
		std::vector<fvc8::SpamTrack> tracks2;
		CHECK(fvc8::decodeFileCompact(f.data(), f.size(), rn2, tracks2));
		CHECK(rn2.empty() && tracks2.size() == 2u);
		CHECK(fvc8::decodeFile(f.data(), f.size(), full2));
		CHECK(full2.size() == 16u);
		for (uint64_t i = 0; i < 8; ++i) {
			const double p = fvc8::spamTrackPos(2.0, 0.01, i);
			CHECK(fvc8::dblBits(full2[(size_t)(2 * i)].pos) == fvc8::dblBits(p));
			CHECK(fvc8::dblBits(full2[(size_t)(2 * i + 1)].pos) == fvc8::dblBits(p));
			CHECK(full2[(size_t)(2 * i)].kindLo == a.kindLo);
			CHECK(full2[(size_t)(2 * i + 1)].kindLo == b.kindLo);
		}
	}

	// Non-aligned overlapping markers on distinct columns are allowed.
	{
		fvc8::SpamTrack a, b;
		a.basePos = 2.0; a.step = 0.01; a.dur = 0.0; a.count = 8; a.idx = 0; a.setKind(0, 0);
		b.basePos = 2.03; b.step = 0.01; b.dur = 0.25; b.count = 8; b.idx = 1; b.setKind(1, 1);
		std::vector<uint8_t> f;
		CHECK(fvc8::encodeFileWithTracks({}, { a, b }, f));
		std::vector<fvc8::Note> rn2, full2;
		std::vector<fvc8::SpamTrack> tracks2;
		CHECK(fvc8::decodeFileCompact(f.data(), f.size(), rn2, tracks2));
		CHECK(rn2.empty() && tracks2.size() == 2u);
		CHECK(fvc8::decodeFile(f.data(), f.size(), full2));
		CHECK(full2.size() == 16u);
		bool sorted = true;
		for (size_t i = 1; i < full2.size(); ++i)
			if (full2[i].pos < full2[i - 1].pos) sorted = false;
		CHECK(sorted);

		// Overlapping same-column tracks are rejected by the encoder.
		std::vector<uint8_t> out;
		fvc8::SpamTrack same = b;
		same.idx = a.idx;
		same.setKind(a.type(), a.lane());
		CHECK(!fvc8::encodeFileWithTracks({}, { a, same }, out));
		std::vector<uint8_t> f2;
		CHECK(fvc8::encodeFileWithTracks({}, { a, b }, f2));
	}
}

static void testSpamTrackCorruption() {
	fvc8::SpamTrack a, b;
	a.basePos = 2.0; a.step = 0.125; a.dur = 0.0; a.count = 8; a.idx = 0; a.setKind(0, 0);
	b.basePos = 4.0; b.step = 0.125; b.dur = 0.25; b.count = 8; b.idx = 1; b.setKind(1, 1);
	std::vector<fvc8::Note> regular = { mk(10.0, 0.0, 0, 0, 0) };
	std::vector<uint8_t> file;
	CHECK(fvc8::encodeFileWithTracks(regular, { a, b }, file));
	fvc8::FileHeaderInfo h;
	CHECK(fvc8::parseFileHeader(file.data(), file.size(), h));
	CHECK(h.regularNoteCount == 1 && h.spamTrackCount == 2);
	CHECK(h.spamBytes == 16 + 2 * 40);
	CHECK(h.totalNotes == fvc8::U128(17));
	const size_t spamOff = (size_t)h.spamOffset;
	const size_t recA = spamOff + 16;
	const size_t recB = spamOff + 16 + 40;
	std::vector<fvc8::Note> rn, full;
	std::vector<fvc8::SpamTrack> tr;
	CHECK(fvc8::decodeFileCompact(file.data(), file.size(), rn, tr));
	CHECK(rn.size() == 1u && tr.size() == 2u);
	CHECK(fvc8::decodeFile(file.data(), file.size(), full));
	CHECK(full.size() == 17u);

	auto mutate = [&](auto fn) {
		std::vector<uint8_t> x = file;
		fn(x);
		rejectFile(x);
	};
	mutate([&](std::vector<uint8_t>& x) { setU64(x, spamOff, 1); });
	mutate([&](std::vector<uint8_t>& x) { setU64(x, spamOff, 3); });
	mutate([&](std::vector<uint8_t>& x) { setU64(x, spamOff + 8, 1); });
	mutate([&](std::vector<uint8_t>& x) { setU64(x, fvc8::kOffSpamTrackCount, 1); });
	mutate([&](std::vector<uint8_t>& x) { setU64(x, fvc8::kOffSpamBytes, h.spamBytes - 40); });
	mutate([&](std::vector<uint8_t>& x) { setU64(x, fvc8::kOffSpamBytes, h.spamBytes + 40); });
	mutate([&](std::vector<uint8_t>& x) { setU64(x, fvc8::kOffTotalNotesLo, 16); });
	mutate([&](std::vector<uint8_t>& x) { setU64(x, fvc8::kOffTotalNotesLo, 18); });
	mutate([&](std::vector<uint8_t>& x) { setU64(x, fvc8::kOffTotalNotesHi, 1); });

	// Record fields.
	mutate([&](std::vector<uint8_t>& x) { setF64(x, recA + 0, std::nan("")); });
	mutate([&](std::vector<uint8_t>& x) { setF64(x, recA + 0, -1.0); });
	mutate([&](std::vector<uint8_t>& x) { setF64(x, recA + 0, -0.0); });
	mutate([&](std::vector<uint8_t>& x) { setF64(x, recA + 0, std::numeric_limits<double>::infinity()); });
	mutate([&](std::vector<uint8_t>& x) { setU64(x, recA + 0, fvc8::dblBits(std::numeric_limits<double>::max())); });
	mutate([&](std::vector<uint8_t>& x) { setF64(x, recA + 8, 0.0); });
	mutate([&](std::vector<uint8_t>& x) { setF64(x, recA + 8, -0.125); });
	mutate([&](std::vector<uint8_t>& x) { setF64(x, recA + 8, 0.25 + 0x1p-52); });
	mutate([&](std::vector<uint8_t>& x) { setF64(x, recA + 8, 1.0); });
	mutate([&](std::vector<uint8_t>& x) { setF64(x, recA + 8, std::nan("")); });
	mutate([&](std::vector<uint8_t>& x) { setF64(x, recA + 16, -0.25); });
	mutate([&](std::vector<uint8_t>& x) { setF64(x, recA + 16, std::nan("")); });
	mutate([&](std::vector<uint8_t>& x) { setF64(x, recA + 16, std::numeric_limits<double>::infinity()); });
	mutate([&](std::vector<uint8_t>& x) { setU64(x, recA + 16, fvc8::dblBits(-0.0)); });
	mutate([&](std::vector<uint8_t>& x) { setU64(x, recA + 24, 0); });
	mutate([&](std::vector<uint8_t>& x) { setU64(x, recA + 24, 1); });
	mutate([&](std::vector<uint8_t>& x) { setU64(x, recA + 24, 7); });
	mutate([&](std::vector<uint8_t>& x) { setU64(x, recA + 24, 0x100000000ull); });
	mutate([&](std::vector<uint8_t>& x) { setU64(x, recA + 32, ((uint64_t)0xFFFFFFFFu << 32) | a.kindLo); });
	mutate([&](std::vector<uint8_t>& x) { setU64(x, recB + 0, 1.5); });
	mutate([&](std::vector<uint8_t>& x) { setU64(x, recB + 0, 2.5); setU64(x, recB + 32, fvc8::spamTrackKindWord(a)); });
	mutate([&](std::vector<uint8_t>& x) {
		setU64(x, recB + 0, fvc8::dblBits(fvc8::spamTrackLastPos(a)));
		setU64(x, recB + 32, fvc8::spamTrackKindWord(a));
	});
	// Swapped record order breaks basePos sorting.
	{
		std::vector<uint8_t> x = file;
		uint8_t tmp[40];
		std::memcpy(tmp, x.data() + recA, 40);
		std::memcpy(x.data() + recA, x.data() + recB, 40);
		std::memcpy(x.data() + recB, tmp, 40);
		rejectFile(x);
	}
	// Trailing and truncated file.
	{
		std::vector<uint8_t> x = file;
		x.push_back(0);
		rejectFile(x);
	}
	{
		std::vector<uint8_t> x = file;
		x.pop_back();
		rejectFile(x);
	}
}

static void testFuzzRoundTrip() {
	uint64_t rng = 0x123456789ABCDEF0ull;
	auto next = [&]() -> uint64_t {
		rng ^= rng << 13;
		rng ^= rng >> 7;
		rng ^= rng << 17;
		return rng;
	};

	for (int iter = 0; iter < 30; ++iter) {
		const int count = (int)(next() % 130ull);
		std::vector<fvc8::Note> notes;
		notes.reserve((size_t)count);
		for (int i = 0; i < count; ++i) {
			const double pos = (double)(next() % 8000ull) / 1000.0;
			const double dur = (next() % 4ull == 0ull) ? (double)(1ull + next() % 3000ull) / 1000.0 : 0.0;
			const uint32_t idx = (uint32_t)(next() % 6ull);
			const uint32_t type = (uint32_t)(next() % 5ull);
			const uint32_t lane = (uint32_t)(next() % 4ull);
			notes.push_back(mk(pos, dur, idx, type, lane));
		}
		std::vector<fvc8::Note> want = sortedByPos(notes);
		std::vector<uint8_t> bytes;
		CHECK(fvc8::encodeFile(notes, bytes));
		fvc8::FileHeaderInfo h;
		CHECK(fvc8::parseFileHeader(bytes.data(), bytes.size(), h));
		CHECK(h.regularNoteCount == want.size());
		CHECK(h.totalNotes == fvc8::U128((uint64_t)want.size()));
		uint32_t sc = 0;
		fvc8::U128 tn;
		CHECK(fvc8::parseFile(bytes.data(), bytes.size(), sc, tn));
		uint32_t expectedShards = 0;
		for (size_t i = 0; i < want.size(); ++i)
			if (i == 0 || fvc8::secondOf(want[i].pos) != fvc8::secondOf(want[i - 1].pos)) ++expectedShards;
		CHECK(sc == expectedShards);
		std::vector<fvc8::Note> full, compact;
		std::vector<fvc8::SpamTrack> tracks;
		CHECK(fvc8::decodeFile(bytes.data(), bytes.size(), full));
		CHECK(notesEq(full, want));
		CHECK(fvc8::decodeFileCompact(bytes.data(), bytes.size(), compact, tracks));
		CHECK(tracks.empty() && notesEq(compact, want));
		std::vector<uint8_t> again;
		CHECK(fvc8::encodeFile(notes, again));
		CHECK(bytes == again);
	}

	// Fuzz with explicit tracks on separate columns (idx 4..6) so regular
	// notes on other columns may overlap any span.
	for (int iter = 0; iter < 20; ++iter) {
		std::vector<fvc8::SpamTrack> tracks;
		const int nt = 1 + (int)(next() % 3ull);
		for (int t = 0; t < nt; ++t) {
			const double steps[3] = { 1.0 / 64.0, 1.0 / 128.0, 1.0 /256.0 };
			fvc8::SpamTrack tr;
			tr.basePos = (double)(next() % 5000ull) / 1000.0;
			tr.step = steps[next() % 3ull];
			tr.dur = (next() % 2ull == 0ull) ? 0.125 : 0.0;
			tr.count = 8ull + next() % 20ull;
			tr.idx = 4u + (uint32_t)t; // distinct column index per track
			tr.setKind((uint32_t)(next() % 4ull), (uint32_t)(next() % 4ull));
			CHECK(fvc8::spamTrackValid(tr, true));
			tracks.push_back(tr);
		}
		const int rcount = (int)(next() % 40ull);
		std::vector<fvc8::Note> regular;
		regular.reserve((size_t)rcount);
		for (int i = 0; i < rcount; ++i) {
			const double pos = (double)(next() % 7000ull) / 1000.0;
			const double dur = (next() % 5ull == 0ull) ? 0.25 : 0.0;
			regular.push_back(mk(pos, dur, (uint32_t)(next() % 4ull),
				(uint32_t)(next() % 4ull), (uint32_t)(next() % 4ull)));
		}
		std::vector<uint8_t> bytes;
		CHECK(fvc8::encodeFileWithTracks(regular, tracks, bytes));
		fvc8::FileHeaderInfo h;
		CHECK(fvc8::parseFileHeader(bytes.data(), bytes.size(), h));
		uint64_t expRegular = regular.size();
		uint64_t expTrackNotes = 0;
		for (const auto& t : tracks) expTrackNotes += t.count;
		CHECK(h.regularNoteCount == expRegular);
		CHECK(h.spamTrackCount == tracks.size());
		CHECK(h.totalNotes == fvc8::U128(expRegular + expTrackNotes));
		std::vector<fvc8::Note> rn, full;
		std::vector<fvc8::SpamTrack> rtracks;
		CHECK(fvc8::decodeFileCompact(bytes.data(), bytes.size(), rn, rtracks));
		CHECK(notesEq(rn, sortedByPos(regular)));
		CHECK(rtracks.size() == tracks.size());
		std::vector<fvc8::SpamTrack> wantTracks = tracks;
		std::stable_sort(wantTracks.begin(), wantTracks.end(),
			[](const fvc8::SpamTrack& x, const fvc8::SpamTrack& y) { return x.basePos < y.basePos; });
		for (size_t i = 0; i < rtracks.size() && i < wantTracks.size(); ++i)
			CHECK(sameTrackBits(rtracks[i], wantTracks[i]));
		CHECK(fvc8::decodeFile(bytes.data(), bytes.size(), full));
		std::vector<fvc8::Note> expected = sortedByPos(regular);
		for (const auto& tr : tracks) {
			for (uint64_t k = 0; k < tr.count; ++k) {
				fvc8::Note n;
				n.pos = fvc8::spamTrackPos(tr.basePos, tr.step, k);
				n.dur = tr.dur;
				n.idx = tr.idx;
				n.kindLo = tr.kindLo;
				expected.push_back(n);
			}
		}
		sortCanonical(full);
		sortCanonical(expected);
		CHECK(notesEq(full, expected));
	}
}

static void testSameSecondManyNotes() {
	std::vector<fvc8::Note> notes;
	uint32_t holes = 0;
	for (uint32_t i = 0; i < 5000u; ++i) {
		const double dur = (i % 3u == 0u) ? 0.25 : 0.0;
		if (dur > 0.0) ++holes;
		notes.push_back(mk(2.0 + (double)i * 0.0001, dur, i % 5u, i % 7u, i % 4u));
	}
	std::vector<uint8_t> bytes;
	CHECK(fvc8::encodeFile(notes, bytes));
	uint32_t sc = 0;
	fvc8::U128 tn;
	CHECK(fvc8::parseFile(bytes.data(), bytes.size(), sc, tn));
	CHECK(sc == 1u && tn == fvc8::U128(5000));
	fvc8::FileHeaderInfo h;
	CHECK(fvc8::parseFileHeader(bytes.data(), bytes.size(), h));
	CHECK(h.regularNoteCount == 5000);
	const size_t posPayload = planePayloadOffset(bytes, fvc8::kOffPositionsOffset, 0);
	CHECK(fvc8::getU64(bytes.data() + posPayload + fvc8::kShardOffDataBytes)
		== (uint64_t)(5000u + holes) * 8ull);
	CHECK(fvc8::getU64(bytes.data() + posPayload + fvc8::kShardOffNoteCount) == 5000ull);
	CHECK(bytes.size() < 130000u);
	std::vector<fvc8::Note> full;
	CHECK(fvc8::decodeFile(bytes.data(), bytes.size(), full));
	CHECK(notesEq(full, notes));

	// 9000 notes across 9 seconds use 9 mini shards.
	std::vector<fvc8::Note> many;
	for (uint32_t i = 0; i < 9000u; ++i)
		many.push_back(mk((double)i / 1000.0, 0.0, i % 3u, 0, i % 4u));
	std::vector<uint8_t> mbytes;
	CHECK(fvc8::encodeFile(many, mbytes));
	CHECK(fvc8::parseFile(mbytes.data(), mbytes.size(), sc, tn));
	CHECK(sc == 9u && tn == fvc8::U128(9000));
	std::vector<fvc8::Note> mfull;
	CHECK(fvc8::decodeFile(mbytes.data(), mbytes.size(), mfull));
	CHECK(notesEq(mfull, many));
}

int main() {
	testConstantsAndHelpers();
	testHeaderLayoutAndOffsets();
	testOneSecondShardsAndSoA();
	testHoldSignBitStream();
	testRoundTrip();
	testEmptyFile();
	testRangesFromActualValues();
	testParseShardHeaderAndDir();
	testCorruptionRejected();
	testSpamTrackCompaction();
	testSpamTrackAutoDetect();
	testSpamTrackMixed();
	testSpamTrackCorruption();
	testFuzzRoundTrip();
	testSameSecondManyNotes();
	std::printf("test_chart_format: %d checks, %d failures\n", gChecks, gFailures);
	return gFailures == 0 ? 0 : 1;
}
