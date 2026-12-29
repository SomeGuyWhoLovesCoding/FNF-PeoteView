#define _CRT_SECURE_NO_WARNINGS
#include "../include/chart_format.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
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
	return a.pos == b.pos && a.dur == b.dur && a.idx == b.idx && a.kindLo == b.kindLo;
}
static bool notesEq(const std::vector<fvc8::Note>& a, const std::vector<fvc8::Note>& b) {
	if (a.size() != b.size()) return false;
	for (size_t i = 0; i < a.size(); ++i)
		if (!noteEq(a[i], b[i])) return false;
	return true;
}
static std::vector<fvc8::Note> sortedByPos(std::vector<fvc8::Note> notes) {
	std::stable_sort(notes.begin(), notes.end(), [](const fvc8::Note& a, const fvc8::Note& b) { return a.pos < b.pos; });
	return notes;
}
static std::vector<fvc8::Note> normalized(std::vector<fvc8::Note> notes) {
	for (fvc8::Note& n : notes) {
		n.pos = fvc8::normPos(n.pos);
		n.dur = fvc8::normDur(n.dur);
	}
	return notes;
}
static uint64_t rawElem(const std::vector<uint8_t>& payload, size_t i) {
	return fvc8::getU64(payload.data() + i * 8u);
}
static bool payloadShape(const std::vector<uint8_t>& payload, uint32_t count) {
	if (payload.size() != (size_t)fvc8::kShardPrefixBytes + (size_t)count * fvc8::kNoteBytes) return false;
	if (fvc8::getU32(payload.data() + 0) != count) return false;
	if (fvc8::getU32(payload.data() + 4) != 0u) return false;
	return rawElem(payload, 3) == fvc8::kShardMarker;
}
static std::vector<uint8_t> assembleFile(const std::vector<std::vector<uint8_t>>& payloads,
		const std::vector<fvc8::ShardStats>& stats, const std::vector<int64_t>& secs) {
	const size_t sc = payloads.size();
	const uint64_t dataOffset = fvc8::kHeaderBytes + (uint64_t)sc * fvc8::kDirEntryBytes;
	uint64_t totalBytes = dataOffset;
	uint64_t totalNotes = 0;
	for (size_t i = 0; i < sc; ++i) {
		totalBytes += payloads[i].size();
		totalNotes += stats[i].noteCount;
	}
	std::vector<uint8_t> file;
	for (int i = 0; i < 4; ++i) file.push_back((uint8_t)fvc8::kMagic[i]);
	file.push_back((uint8_t)(fvc8::kVersion & 0xFFu));
	file.push_back((uint8_t)((fvc8::kVersion >> 8u) & 0xFFu));
	file.push_back((uint8_t)(fvc8::kHeaderBytes & 0xFFu));
	file.push_back((uint8_t)((fvc8::kHeaderBytes >> 8u) & 0xFFu));
	fvc8::putU32(file, 0u);
	fvc8::putU32(file, (uint32_t)sc);
	fvc8::putU32(file, fvc8::kDirEntryBytes);
	fvc8::putU32(file, 0u);
	fvc8::putU64(file, totalNotes);
	fvc8::putU64(file, dataOffset);
	fvc8::putU64(file, totalBytes);
	uint64_t off = dataOffset;
	for (size_t i = 0; i < sc; ++i) {
		fvc8::putU64(file, (uint64_t)secs[i]);
		fvc8::putU64(file, stats[i].noteCount);
		fvc8::putU64(file, off);
		fvc8::putU64(file, payloads[i].size());
		fvc8::putF64(file, stats[i].firstPos);
		fvc8::putF64(file, stats[i].lastPos);
		off += payloads[i].size();
	}
	for (size_t i = 0; i < sc; ++i) file.insert(file.end(), payloads[i].begin(), payloads[i].end());
	return file;
}

static void testFormatConstants() {
	CHECK(std::memcmp(fvc8::kMagic, "FVC8", 4) == 0);
	CHECK(fvc8::kHeaderBytes == 48);
	CHECK(fvc8::kDirEntryBytes == 48);
	CHECK(fvc8::kShardHeaderBytes == 24);
	CHECK(fvc8::kShardMarkerBytes == 8);
	CHECK(fvc8::kNoteBytes == 24);
	CHECK(fvc8::kShardPrefixBytes == 32);
	CHECK(fvc8::kShardNoteBudget == 4096);
	CHECK(fvc8::kMaxLane == 0xFFu);
	CHECK(fvc8::kMaxType == 0xFFFFFFu);
	CHECK(sizeof(fvc8::Note) == 24);
	CHECK(offsetof(fvc8::Note, pos) == 0);
	CHECK(offsetof(fvc8::Note, dur) == 8);
	CHECK(offsetof(fvc8::Note, idx) == 16);
	CHECK(offsetof(fvc8::Note, kindLo) == 20);
	CHECK(fvc8::kShardMarker == 0x7FF0000000000001ull);
	CHECK((fvc8::kShardMarker >> 32) == 0x7FF00000ull);
	CHECK((fvc8::kShardMarker & 0xFFFFFFFFull) == 1u);
	CHECK((fvc8::kShardMarker & 0x8000000000000000ull) == 0ull);
	CHECK(!std::isfinite(fvc8::bitsDbl(fvc8::kShardMarker)));
	CHECK(std::isnan(fvc8::bitsDbl(fvc8::kShardMarker)));
	CHECK(fvc8::kInfBits == 0x7FF0000000000000ull);
	CHECK(fvc8::shardPayloadBytes(0) == 32ull);
	CHECK(fvc8::shardPayloadBytes(1) == 56ull);
	CHECK(fvc8::shardPayloadBytes(4096) == 98336ull);
	CHECK(fvc8::dblBits(1.5) == 0x3FF8000000000000ull);
	CHECK(fvc8::bitsDbl(fvc8::dblBits(-12.25)) == -12.25);
	CHECK(fvc8::normPos(-1.0) == 0.0);
	CHECK(fvc8::normPos(std::numeric_limits<double>::quiet_NaN()) == 0.0);
	CHECK(fvc8::normPos(std::numeric_limits<double>::infinity()) == 0.0);
	CHECK(fvc8::normPos(0.25) == 0.25);
	CHECK(fvc8::normDur(-1.0) == 0.0);
	CHECK(fvc8::normDur(std::numeric_limits<double>::infinity()) == 0.0);
	CHECK(fvc8::normDur(0.5) == 0.5);
	CHECK(fvc8::secondOf(1.75) == 1);
	CHECK(fvc8::secondOf(-4.0) == 0);
}

static void testNotePacking() {
	fvc8::Note n = mk(1.25, 0.5, 0x11223344u, 0xABCDEFu, 0x5Au);
	CHECK(n.lane() == 0x5Au);
	CHECK(n.type() == 0xABCDEFu);
	CHECK(n.kindLo == ((0xABCDEFu << 8) | 0x5Au));
	const fvc8::Note maxKind = mk(0.0, 0.0, 0u, 0xFFFFFFFFu, 0xFFFFFFFFu);
	CHECK(maxKind.type() == 0xFFFFFFu);
	CHECK(maxKind.lane() == 0xFFu);
	CHECK(maxKind.kindLo == 0xFFFFFFFFu);
	fvc8::Note q;
	q.setKind(0, 0);
	CHECK(q.kindLo == 0u && q.type() == 0u && q.lane() == 0u);
	q.setKind(fvc8::kMaxType, fvc8::kMaxLane);
	CHECK(q.type() == fvc8::kMaxType && q.lane() == fvc8::kMaxLane);
	q.kindLo = 0x12345678u;
	CHECK(q.type() == 0x123456u && q.lane() == 0x78u);
}

static void testShardShape() {
	const std::vector<fvc8::Note> notes = {
		mk(0.5, 0.25, 7, 2, 1),
		mk(0.125, 0.0, 3, 0, 0),
		mk(0.5, 0.0, 1, 1, 2)
	};
	std::vector<uint8_t> payload;
	fvc8::ShardStats st;
	CHECK(fvc8::encodeShard(notes.data(), notes.size(), payload, &st));
	CHECK(payload.size() == 104);
	CHECK(payloadShape(payload, 3));
	CHECK(fvc8::getF64(payload.data() + 8) == 0.125);
	CHECK(fvc8::getF64(payload.data() + 16) == 0.5);
	CHECK(rawElem(payload, 3) == fvc8::kShardMarker);
	CHECK(fvc8::getF64(payload.data() + 32) == 0.125);
	CHECK(fvc8::getF64(payload.data() + 40) == 0.0);
	CHECK(fvc8::getU32(payload.data() + 48) == 3u);
	CHECK(fvc8::getU32(payload.data() + 52) == 0u);
	CHECK(fvc8::getF64(payload.data() + 56) == 0.5);
	CHECK(fvc8::getF64(payload.data() + 64) == 0.25);
	CHECK(fvc8::getU32(payload.data() + 72) == 7u);
	CHECK(fvc8::getU32(payload.data() + 76) == 0x201u);
	CHECK(fvc8::getF64(payload.data() + 80) == 0.5);
	CHECK(fvc8::getF64(payload.data() + 88) == 0.0);
	CHECK(fvc8::getU32(payload.data() + 96) == 1u);
	CHECK(fvc8::getU32(payload.data() + 100) == 0x102u);
	const std::vector<fvc8::Note> expect = sortedByPos(notes);
	std::vector<fvc8::Note> out;
	fvc8::ShardStats dst;
	CHECK(fvc8::decodeShard(payload.data(), payload.size(), out, &dst));
	CHECK(notesEq(out, expect));
	CHECK(dst.noteCount == 3 && dst.firstPos == 0.125 && dst.lastPos == 0.5);
	CHECK(st.noteCount == 3 && st.firstPos == 0.125 && st.lastPos == 0.5);
	fvc8::ShardStats parsed;
	CHECK(fvc8::parseShardHeader(payload.data(), payload.size(), parsed));
	CHECK(parsed.noteCount == 3 && parsed.firstPos == 0.125 && parsed.lastPos == 0.5);

	std::vector<uint8_t> emptyPayload;
	fvc8::ShardStats emptyStats;
	CHECK(fvc8::encodeShard(nullptr, 0, emptyPayload, &emptyStats));
	CHECK(emptyPayload.size() == 32);
	CHECK(payloadShape(emptyPayload, 0));
	CHECK(fvc8::getF64(emptyPayload.data() + 8) == 0.0);
	CHECK(fvc8::getF64(emptyPayload.data() + 16) == 0.0);
	CHECK(emptyStats.noteCount == 0 && emptyStats.firstPos == 0.0 && emptyStats.lastPos == 0.0);
	out.push_back(mk(9.0, 0.0, 0, 0, 0));
	CHECK(fvc8::decodeShard(emptyPayload.data(), emptyPayload.size(), out, &dst));
	CHECK(out.empty());
	CHECK(dst.noteCount == 0 && dst.firstPos == 0.0 && dst.lastPos == 0.0);

	const fvc8::Note one = mk(3.0, 1.0, 0xFFFFFFFFu, 0xFFFFFFu, 0xFFu);
	std::vector<uint8_t> onePayload;
	CHECK(fvc8::encodeShard(&one, 1, onePayload));
	CHECK(onePayload.size() == 56);
	CHECK(payloadShape(onePayload, 1));
	CHECK(fvc8::decodeShard(onePayload.data(), onePayload.size(), out));
	CHECK(out.size() == 1 && noteEq(out[0], one));

	std::vector<uint8_t> badOut;
	CHECK(!fvc8::encodeShard(nullptr, 1, badOut));
	CHECK(!fvc8::decodeShard(nullptr, 0, out));
	CHECK(!fvc8::decodeShard(onePayload.data(), onePayload.size() - 1, out));
	CHECK(!fvc8::decodeShard(onePayload.data(), 16, out));
}

static void testRoundTrip() {
	const double nan = std::numeric_limits<double>::quiet_NaN();
	const std::vector<fvc8::Note> notes = {
		mk(2.0, 0.5, 9, 3, 2),
		mk(0.25, 0.0, 1, 0, 0),
		mk(2.0, 0.0, 2, 1, 3),
		mk(0.25, 0.125, 4, 0x123456u, 7),
		mk(nan, 0.0, 5, 0, 1),
		mk(5.0, nan, 6, 0, 0),
		mk(1.0, -4.0, 7, 0, 2)
	};
	std::vector<uint8_t> payload;
	CHECK(fvc8::encodeShard(notes.data(), notes.size(), payload));
	std::vector<fvc8::Note> out;
	CHECK(fvc8::decodeShard(payload.data(), payload.size(), out));
	std::vector<fvc8::Note> expect = sortedByPos(normalized(notes));
	CHECK(notesEq(out, expect));
	std::vector<uint8_t> payloadAgain;
	CHECK(fvc8::encodeShard(notes.data(), notes.size(), payloadAgain));
	CHECK(payloadAgain == payload);
	std::vector<uint8_t> file;
	CHECK(fvc8::encodeFile(notes, file));
	std::vector<fvc8::Note> fileOut;
	CHECK(fvc8::decodeFile(file.data(), file.size(), fileOut));
	CHECK(notesEq(fileOut, expect));

	const std::vector<fvc8::Note> distinct = {
		mk(0.25, 0.0, 1, 0, 0),
		mk(0.5, 0.25, 2, 1, 1),
		mk(0.75, 0.0, 3, 2, 2),
		mk(1.0, 0.5, 4, 3, 3)
	};
	std::vector<uint8_t> fa, fb;
	CHECK(fvc8::encodeShard(distinct.data(), distinct.size(), fa));
	const fvc8::Note reordered[4] = { distinct[2], distinct[0], distinct[3], distinct[1] };
	CHECK(fvc8::encodeShard(reordered, 4, fb));
	CHECK(fa == fb);

	const fvc8::Note maxNote = mk(12.5, 3.25, 0xFFFFFFFFu, 0xFFFFFFu, 0xFFu);
	std::vector<uint8_t> maxFile;
	CHECK(fvc8::encodeFile(std::vector<fvc8::Note>{ maxNote }, maxFile));
	std::vector<fvc8::Note> maxOut;
	CHECK(fvc8::decodeFile(maxFile.data(), maxFile.size(), maxOut));
	CHECK(maxOut.size() == 1 && noteEq(maxOut[0], maxNote));
}

static void testNormalization() {
	const double nan = std::numeric_limits<double>::quiet_NaN();
	const double inf = std::numeric_limits<double>::infinity();
	const std::vector<fvc8::Note> raw = {
		mk(-5.0, -2.0, 1, 0, 0),
		mk(nan, inf, 2, 1, 1),
		mk(1.0, nan, 3, 2, 2),
		mk(inf, 5.0, 4, 3, 3),
		mk(-inf, -inf, 5, 4, 4),
		mk(0.5, 9.0, 6, 5, 5)
	};
	std::vector<uint8_t> payload;
	CHECK(fvc8::encodeShard(raw.data(), raw.size(), payload));
	std::vector<fvc8::Note> out;
	CHECK(fvc8::decodeShard(payload.data(), payload.size(), out));
	CHECK(notesEq(out, sortedByPos(normalized(raw))));
	for (const fvc8::Note& n : out) {
		CHECK(n.pos >= 0.0 && std::isfinite(n.pos));
		CHECK(n.dur >= 0.0 && std::isfinite(n.dur));
	}
	std::vector<uint8_t> file;
	CHECK(fvc8::encodeFile(raw, file));
	std::vector<fvc8::Note> fileOut;
	CHECK(fvc8::decodeFile(file.data(), file.size(), fileOut));
	CHECK(notesEq(fileOut, sortedByPos(normalized(raw))));
}

static void testMarkerPerShard() {
	std::vector<uint8_t> payload;
	CHECK(fvc8::encodeShard(nullptr, 0, payload));
	CHECK(payloadShape(payload, 0));
	std::vector<fvc8::Note> out;
	CHECK(fvc8::decodeShard(payload.data(), payload.size(), out));
	CHECK(out.empty());

	for (uint32_t n : { 1u, 2u, 5u, 100u, 4097u }) {
		std::vector<fvc8::Note> notes;
		notes.reserve(n);
		for (uint32_t i = 0; i < n; ++i)
			notes.push_back(mk(0.001 * (i + 1), (i % 7u == 0u) ? 0.25 : 0.0, i % 5u, i % 2u, i % 4u));
		std::vector<uint8_t> p;
		fvc8::ShardStats st;
		CHECK(fvc8::encodeShard(notes.data(), notes.size(), p, &st));
		CHECK(payloadShape(p, n));
		CHECK(st.noteCount == n);
		CHECK(fvc8::decodeShard(p.data(), p.size(), out));
		CHECK(notesEq(out, sortedByPos(notes)));
	}

	std::vector<fvc8::Note> many;
	for (int i = 0; i < 9000; ++i)
		many.push_back(mk(0.0005 * (double)(i + 1), 0.0, (uint32_t)(i % 9), (uint32_t)(i % 2), (uint32_t)(i % 4)));
	std::vector<uint8_t> file;
	CHECK(fvc8::encodeFile(many, file));
	uint32_t sc = 0;
	uint64_t tn = 0;
	CHECK(fvc8::parseFile(file.data(), file.size(), sc, tn));
	CHECK(sc == 3 && tn == many.size());
	uint64_t payloadSum = 0;
	for (uint32_t s = 0; s < sc; ++s) {
		fvc8::DirEntry e;
		CHECK(fvc8::dirEntryAt(file.data(), file.size(), s, e));
		CHECK(e.payloadBytes == fvc8::shardPayloadBytes(e.noteCount));
		CHECK(payloadSum <= file.size());
		std::vector<uint8_t> sp(file.begin() + (size_t)e.payloadOffset,
			file.begin() + (size_t)(e.payloadOffset + e.payloadBytes));
		CHECK(payloadShape(sp, (uint32_t)e.noteCount));
		CHECK(fvc8::decodeShard(sp.data(), sp.size(), out));
		CHECK(out.size() == e.noteCount);
		payloadSum += e.payloadBytes;
	}
	CHECK(file.size() == (uint64_t)fvc8::kHeaderBytes + (uint64_t)sc * fvc8::kDirEntryBytes + payloadSum);
	{
		std::vector<uint8_t> ep;
		fvc8::ShardStats es;
		CHECK(fvc8::encodeShard(nullptr, 0, ep, &es));
		std::vector<std::vector<uint8_t>> epv = { ep };
		std::vector<fvc8::ShardStats> esv = { es };
		std::vector<int64_t> esec = { 0 };
		std::vector<uint8_t> ef = assembleFile(epv, esv, esec);
		std::vector<fvc8::Note> eout = { mk(1.0, 0.0, 0, 0, 0) };
		CHECK(fvc8::decodeFile(ef.data(), ef.size(), eout));
		CHECK(eout.empty());
		CHECK(ef.size() == (uint64_t)fvc8::kHeaderBytes + fvc8::kDirEntryBytes + fvc8::kShardPrefixBytes);
		std::vector<int64_t> badSec = { 4 };
		std::vector<uint8_t> ebad = assembleFile(epv, esv, badSec);
		CHECK(!fvc8::decodeFile(ebad.data(), ebad.size(), eout));
		CHECK(eout.empty());
	}
}

static void testCorruptionRejected() {
	const std::vector<fvc8::Note> notes = {
		mk(0.25, 0.0, 1, 0, 0),
		mk(0.5, 0.5, 2, 1, 1),
		mk(0.75, 0.0, 3, 0, 2)
	};
	std::vector<uint8_t> file;
	CHECK(fvc8::encodeFile(notes, file));
	uint32_t sc = 0;
	uint64_t tn = 0;
	CHECK(fvc8::parseFile(file.data(), file.size(), sc, tn));
	CHECK(sc == 1 && tn == 3);
	fvc8::DirEntry e;
	CHECK(fvc8::dirEntryAt(file.data(), file.size(), 0, e));
	const size_t P = (size_t)e.payloadOffset;
	const size_t D = (size_t)fvc8::kHeaderBytes;
	std::vector<fvc8::Note> out;
	CHECK(!fvc8::decodeFile(nullptr, 0, out));
	CHECK(!fvc8::decodeFile(file.data(), fvc8::kHeaderBytes - 1, out));
	auto expectBadFile = [&](const std::vector<uint8_t>& bad) {
		std::vector<fvc8::Note> badOut;
		CHECK(!fvc8::decodeFile(bad.data(), bad.size(), badOut));
	};
	auto setU32 = [](std::vector<uint8_t>& b, size_t at, uint32_t v) { std::memcpy(b.data() + at, &v, 4); };
	auto setU64 = [](std::vector<uint8_t>& b, size_t at, uint64_t v) { std::memcpy(b.data() + at, &v, 8); };
	auto setF64 = [](std::vector<uint8_t>& b, size_t at, double v) { std::memcpy(b.data() + at, &v, 8); };

	{ std::vector<uint8_t> b = file; b[0] = 'X'; expectBadFile(b); }
	for (uint16_t v : { (uint16_t)0, (uint16_t)1, (uint16_t)2, (uint16_t)7, (uint16_t)8, (uint16_t)10 }) {
		std::vector<uint8_t> b = file;
		b[4] = (uint8_t)(v & 0xFFu);
		b[5] = (uint8_t)(v >> 8);
		expectBadFile(b);
	}
	{ std::vector<uint8_t> b = file; b[6] = 49; expectBadFile(b); }
	{ std::vector<uint8_t> b = file; b[8] = 1; expectBadFile(b); }
	{ std::vector<uint8_t> b = file; setU32(b, 12, 2); expectBadFile(b); }
	{ std::vector<uint8_t> b = file; setU32(b, 16, 40); expectBadFile(b); }
	{ std::vector<uint8_t> b = file; b[20] = 1; expectBadFile(b); }
	{ std::vector<uint8_t> b = file; setU64(b, 24, 2); expectBadFile(b); }
	{ std::vector<uint8_t> b = file; setU64(b, 32, (uint64_t)P + 8); expectBadFile(b); }
	{ std::vector<uint8_t> b = file; setU64(b, 40, (uint64_t)b.size() - 1); expectBadFile(b); }
	{ std::vector<uint8_t> b = file; b.pop_back(); expectBadFile(b); }
	{ std::vector<uint8_t> b = file; b.push_back(0); expectBadFile(b); }

	{ std::vector<uint8_t> b = file; setU64(b, D + 0, 1); expectBadFile(b); }
	{ std::vector<uint8_t> b = file; setU64(b, D + 8, 2); expectBadFile(b); }
	{ std::vector<uint8_t> b = file; setU64(b, D + 8, 0xFFFFFFFFFFFFFFFFull); expectBadFile(b); }
	{ std::vector<uint8_t> b = file; setU64(b, D + 16, (uint64_t)P + 1); expectBadFile(b); }
	{ std::vector<uint8_t> b = file; setU64(b, D + 16, 0xFFFFFFFFFFFFFFFFull); expectBadFile(b); }
	{ std::vector<uint8_t> b = file; setU64(b, D + 24, e.payloadBytes - 8); expectBadFile(b); }
	{ std::vector<uint8_t> b = file; setU64(b, D + 24, e.payloadBytes + 8); expectBadFile(b); }
	{ std::vector<uint8_t> b = file; setF64(b, D + 32, 0.3); expectBadFile(b); }
	{ std::vector<uint8_t> b = file; setF64(b, D + 40, 0.6); expectBadFile(b); }

	{ std::vector<uint8_t> b = file; setU32(b, P + 4, 1); expectBadFile(b); }
	{ std::vector<uint8_t> b = file; setU32(b, P + 0, 2); expectBadFile(b); }
	{ std::vector<uint8_t> b = file; setF64(b, P + 8, 0.3); expectBadFile(b); }
	{ std::vector<uint8_t> b = file; setF64(b, P + 16, 0.6); expectBadFile(b); }
	{ std::vector<uint8_t> b = file; setU64(b, P + fvc8::kShardHeaderBytes, 0); expectBadFile(b); }
	{ std::vector<uint8_t> b = file; setU64(b, P + 32, fvc8::getU64(b.data() + P + 32) | 0x8000000000000000ull); expectBadFile(b); }
	{ std::vector<uint8_t> b = file; setU64(b, P + 32, fvc8::kInfBits); expectBadFile(b); }
	{ std::vector<uint8_t> b = file; setU64(b, P + 32, 0x7FF8000000000000ull); expectBadFile(b); }
	{ std::vector<uint8_t> b = file; setU64(b, P + 32 + 8, fvc8::getU64(b.data() + P + 32 + 8) | 0x8000000000000000ull); expectBadFile(b); }
	{ std::vector<uint8_t> b = file; setU64(b, P + 32 + 8, fvc8::kInfBits); expectBadFile(b); }
	{ std::vector<uint8_t> b = file; setU64(b, P + 32 + 8, 0x7FF8000000000000ull); expectBadFile(b); }
	{
		std::vector<uint8_t> b = file;
		uint8_t tmp[24];
		std::memcpy(tmp, b.data() + P + 32 + 24, 24);
		std::memcpy(b.data() + P + 32 + 24, b.data() + P + 32 + 48, 24);
		std::memcpy(b.data() + P + 32 + 48, tmp, 24);
		expectBadFile(b);
	}

	std::vector<uint8_t> shardPayload(file.begin() + (size_t)P, file.end());
	std::vector<fvc8::Note> sout;
	CHECK(fvc8::decodeShard(shardPayload.data(), shardPayload.size(), sout));
	{
		std::vector<uint8_t> b = shardPayload;
		b.pop_back();
		CHECK(!fvc8::decodeShard(b.data(), b.size(), sout));
	}
	{
		std::vector<uint8_t> b = shardPayload;
		b.push_back(0);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), sout));
	}
	{
		std::vector<uint8_t> b = shardPayload;
		b[fvc8::kShardHeaderBytes] ^= 1u;
		CHECK(!fvc8::decodeShard(b.data(), b.size(), sout));
		fvc8::ShardStats bst;
		CHECK(!fvc8::parseShardHeader(b.data(), b.size(), bst));
	}
	{
		std::vector<uint8_t> b = shardPayload;
		setU32(b, 4, 1);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), sout));
	}
	fvc8::ShardStats st;
	CHECK(!fvc8::parseShardHeader(nullptr, 0, st));
	CHECK(!fvc8::parseShardHeader(shardPayload.data(), fvc8::kShardPrefixBytes - 1, st));
	CHECK(!fvc8::parseShardHeader(shardPayload.data(), shardPayload.size() - 1, st));
	CHECK(fvc8::parseShardHeader(shardPayload.data(), shardPayload.size(), st));

	{
		const fvc8::Note dn = mk(0.5, 0.0, 1, 0, 0);
		std::vector<uint8_t> dp;
		fvc8::ShardStats ds;
		CHECK(fvc8::encodeShard(&dn, 1, dp, &ds));
		std::vector<std::vector<uint8_t>> dps = { dp, dp };
		std::vector<fvc8::ShardStats> dss = { ds, ds };
		std::vector<int64_t> dsecs = { 0, 0 };
		std::vector<uint8_t> alias = assembleFile(dps, dss, dsecs);
		const uint64_t dataOffset = fvc8::kHeaderBytes + 2ull * fvc8::kDirEntryBytes;
		std::memcpy(alias.data() + fvc8::kHeaderBytes + fvc8::kDirEntryBytes + 16, &dataOffset, 8);
		std::vector<fvc8::Note> ao;
		CHECK(!fvc8::decodeFile(alias.data(), alias.size(), ao));
		CHECK(ao.empty());
	}

	const fvc8::Note extreme = mk(0.125, 0.25, 0xFFFFFFFFu, 0xFFFFFFu, 0xFFu);
	std::vector<uint8_t> extremePayload;
	CHECK(fvc8::encodeShard(&extreme, 1, extremePayload));
	CHECK(fvc8::decodeShard(extremePayload.data(), extremePayload.size(), sout));
	CHECK(sout.size() == 1 && noteEq(sout[0], extreme));
}

static void testFileContainer() {
	std::vector<fvc8::Note> notes = {
		mk(2.25, 0.0, 0, 0, 0),
		mk(0.125, 0.0, 0, 0, 0),
		mk(1.5, 0.5, 2, 1, 1),
		mk(0.75, 0.0, 1, 0, 0),
		mk(0.5, 0.0, 3, 0, 0)
	};
	std::vector<uint8_t> file;
	CHECK(fvc8::encodeFile(notes, file));
	CHECK(file.size() == 248);
	CHECK(std::memcmp(file.data(), "FVC8", 4) == 0);
	const uint8_t zstdMagic[4] = { 0x28, 0xB5, 0x2F, 0xFD };
	CHECK(std::search(file.begin(), file.end(), zstdMagic, zstdMagic + 4) == file.end());
	CHECK((uint16_t)(file[4] | ((uint16_t)file[5] << 8)) == fvc8::kVersion);
	CHECK(fvc8::kVersion == 3);
	for (uint16_t badVersion : { (uint16_t)0, (uint16_t)1, (uint16_t)2, (uint16_t)4, (uint16_t)6, (uint16_t)7, (uint16_t)8, (uint16_t)10 }) {
		std::vector<uint8_t> bad = file;
		bad[4] = (uint8_t)(badVersion & 0xFFu);
		bad[5] = (uint8_t)(badVersion >> 8);
		std::vector<fvc8::Note> badOut;
		CHECK(!fvc8::decodeFile(bad.data(), bad.size(), badOut));
	}

	uint32_t shardCount = 0;
	uint64_t totalNotes = 0;
	CHECK(fvc8::parseFile(file.data(), file.size(), shardCount, totalNotes));
	CHECK(shardCount == 1);
	CHECK(totalNotes == 5);
	CHECK(fvc8::getU64(file.data() + 32) == fvc8::kHeaderBytes + shardCount * fvc8::kDirEntryBytes);

	fvc8::DirEntry e0;
	CHECK(fvc8::dirEntryAt(file.data(), file.size(), 0, e0));
	CHECK(e0.sec == 0 && e0.noteCount == 5 && e0.firstPos == 0.125 && e0.lastPos == 2.25);
	CHECK(e0.payloadOffset == fvc8::kHeaderBytes + fvc8::kDirEntryBytes);
	CHECK(e0.payloadBytes == 152);
	CHECK(e0.payloadOffset + e0.payloadBytes == file.size());

	std::vector<fvc8::Note> decoded;
	CHECK(fvc8::decodeFile(file.data(), file.size(), decoded));
	CHECK(notesEq(decoded, sortedByPos(notes)));
	CHECK(decoded.size() == 5);
	{
		const uint8_t* payload = file.data() + e0.payloadOffset;
		fvc8::ShardStats st;
		CHECK(fvc8::parseShardHeader(payload, (size_t)e0.payloadBytes, st));
		CHECK(fvc8::getU64(payload + fvc8::kShardHeaderBytes) == fvc8::kShardMarker);
		CHECK(fvc8::getU32(payload + 4) == 0u);
		CHECK(fvc8::getF64(payload + 8) == 0.125 && fvc8::getF64(payload + 16) == 2.25);
		CHECK(fvc8::getF64(payload + fvc8::kShardPrefixBytes) == 0.125);
		CHECK(fvc8::getU32(payload + fvc8::kShardPrefixBytes + 16) == 0u);
		CHECK(fvc8::getU32(payload + fvc8::kShardPrefixBytes + 20) == 0u);
		CHECK(fvc8::getF64(payload + fvc8::kShardPrefixBytes + 3 * 24) == 1.5);
		CHECK(fvc8::getF64(payload + fvc8::kShardPrefixBytes + 3 * 24 + 8) == 0.5);
		CHECK(fvc8::getU32(payload + fvc8::kShardPrefixBytes + 3 * 24 + 16) == 2u);
		CHECK(fvc8::getU32(payload + fvc8::kShardPrefixBytes + 3 * 24 + 20) == 0x101u);
		std::vector<fvc8::Note> sn;
		CHECK(fvc8::decodeShard(payload, (size_t)e0.payloadBytes, sn));
		CHECK(notesEq(sn, decoded));
	}
	{
		std::vector<fvc8::Note> shuffled = { notes[1], notes[4], notes[3], notes[2], notes[0] };
		std::vector<uint8_t> file2;
		CHECK(fvc8::encodeFile(shuffled, file2));
		CHECK(file2 == file);
	}
	{
		std::vector<fvc8::Note> a = { mk(0.5, 0.0, 3, 1, 0), mk(0.5, 0.0, 0, 0, 1), mk(0.25, 0.0, 1, 0, 0) };
		std::vector<fvc8::Note> b = { mk(0.5, 0.0, 0, 0, 1), mk(0.5, 0.0, 3, 1, 0), mk(0.25, 0.0, 1, 0, 0) };
		std::vector<uint8_t> fa, fb;
		CHECK(fvc8::encodeFile(a, fa));
		CHECK(fvc8::encodeFile(b, fb));
		CHECK(fa != fb);
		std::vector<fvc8::Note> oa, ob;
		CHECK(fvc8::decodeFile(fa.data(), fa.size(), oa));
		CHECK(fvc8::decodeFile(fb.data(), fb.size(), ob));
		CHECK(notesEq(oa, sortedByPos(a)));
		CHECK(notesEq(ob, sortedByPos(b)));
		CHECK(!notesEq(oa, ob));
	}

	std::vector<fvc8::Note> none;
	std::vector<uint8_t> emptyFile;
	CHECK(fvc8::encodeFile(none, emptyFile));
	CHECK(emptyFile.size() == fvc8::kHeaderBytes);
	CHECK(fvc8::parseFile(emptyFile.data(), emptyFile.size(), shardCount, totalNotes));
	CHECK(shardCount == 0 && totalNotes == 0);
	std::vector<fvc8::Note> noneOut;
	CHECK(fvc8::decodeFile(emptyFile.data(), emptyFile.size(), noneOut));
	CHECK(noneOut.empty());
	{
		std::vector<uint8_t> trailingEmpty = emptyFile;
		trailingEmpty.push_back(0);
		const uint64_t newTotal = trailingEmpty.size();
		std::memcpy(trailingEmpty.data() + 40, &newTotal, 8);
		std::vector<fvc8::Note> badOut;
		CHECK(!fvc8::decodeFile(trailingEmpty.data(), trailingEmpty.size(), badOut));
	}
	{
		std::vector<uint8_t> trailing = file;
		trailing.push_back(0);
		const uint64_t newTotal = trailing.size();
		std::memcpy(trailing.data() + 40, &newTotal, 8);
		std::vector<fvc8::Note> badOut;
		CHECK(!fvc8::decodeFile(trailing.data(), trailing.size(), badOut));
	}
}

static void testMultiShardContainer() {
	std::vector<fvc8::Note> s0 = { mk(0.125, 0.0, 0, 0, 0), mk(0.5, 0.25, 1, 1, 1) };
	std::vector<fvc8::Note> s1 = { mk(1.25, 0.0, 2, 0, 0), mk(1.75, 0.0, 0, 1, 1), mk(1.75, 0.0, 2, 0, 0) };
	std::vector<fvc8::Note> s2 = { mk(2.5, 0.5, 3, 2, 1) };
	std::vector<std::vector<fvc8::Note>> groups = { s0, s1, s2 };
	std::vector<int64_t> secs = { 0, 1, 2 };
	std::vector<std::vector<uint8_t>> payloads(3);
	std::vector<fvc8::ShardStats> stats(3);
	for (size_t g = 0; g < groups.size(); ++g) {
		CHECK(fvc8::encodeShard(groups[g].data(), groups[g].size(), payloads[g], &stats[g]));
		CHECK(payloads[g].size() == fvc8::shardPayloadBytes(stats[g].noteCount));
		CHECK(payloadShape(payloads[g], (uint32_t)stats[g].noteCount));
		CHECK(stats[g].noteCount == groups[g].size());
		CHECK(stats[g].firstPos == groups[g].front().pos);
		CHECK(stats[g].lastPos == groups[g].back().pos);
	}
	const uint64_t dataOffset = fvc8::kHeaderBytes + 3ull * fvc8::kDirEntryBytes;
	std::vector<uint8_t> file = assembleFile(payloads, stats, secs);
	std::vector<fvc8::Note> expected = s0;
	expected.insert(expected.end(), s1.begin(), s1.end());
	expected.insert(expected.end(), s2.begin(), s2.end());
	{
		std::vector<fvc8::Note> out;
		CHECK(fvc8::decodeFile(file.data(), file.size(), out));
		CHECK(notesEq(out, expected));
	}
	for (uint16_t oldVer : { (uint16_t)1, (uint16_t)2, (uint16_t)7, (uint16_t)8 }) {
		std::vector<uint8_t> old = file;
		old[4] = (uint8_t)(oldVer & 0xFFu);
		old[5] = 0;
		std::vector<fvc8::Note> out;
		CHECK(!fvc8::decodeFile(old.data(), old.size(), out));
	}
	{
		std::vector<uint8_t> bad = file;
		const uint64_t wrongSec = 9;
		std::memcpy(bad.data() + fvc8::kHeaderBytes + fvc8::kDirEntryBytes, &wrongSec, 8);
		std::vector<fvc8::Note> out;
		CHECK(!fvc8::decodeFile(bad.data(), bad.size(), out));
	}
	{
		std::vector<uint8_t> bad = file;
		const uint64_t sharedOff = fvc8::kHeaderBytes + 3ull * fvc8::kDirEntryBytes;
		std::memcpy(bad.data() + fvc8::kHeaderBytes + fvc8::kDirEntryBytes + 16, &sharedOff, 8);
		std::vector<fvc8::Note> out;
		CHECK(!fvc8::decodeFile(bad.data(), bad.size(), out));
	}
	{
		std::vector<std::vector<uint8_t>> op = { payloads[1], payloads[0] };
		std::vector<fvc8::ShardStats> os = { stats[1], stats[0] };
		std::vector<int64_t> osec = { 1, 0 };
		std::vector<uint8_t> swapped = assembleFile(op, os, osec);
		std::vector<fvc8::Note> out = { mk(9.0, 0.0, 0, 0, 0) };
		CHECK(!fvc8::decodeFile(swapped.data(), swapped.size(), out));
		CHECK(out.empty());
	}
	{
		std::vector<uint8_t> bad = file;
		const size_t thirdOff = (size_t)(dataOffset + payloads[0].size() + payloads[1].size());
		bad[thirdOff + fvc8::kShardHeaderBytes] ^= 1u;
		std::vector<fvc8::Note> out = { mk(9.0, 0.0, 0, 0, 0) };
		CHECK(!fvc8::decodeFile(bad.data(), bad.size(), out));
		CHECK(out.empty());
	}
}

static void testShardBudgetChunking() {
	std::vector<fvc8::Note> notes;
	for (int i = 0; i < 9000; ++i) {
		const double pos = 0.0005 * (double)i;
		const double dur = (i % 10 == 0) ? 0.0625 : 0.0;
		notes.push_back(mk(pos, dur, (uint32_t)(i % 9), (uint32_t)((i / 2) % 2), (uint32_t)(i % 2)));
	}
	std::vector<uint8_t> file;
	CHECK(fvc8::encodeFile(notes, file));
	uint32_t sc = 0;
	uint64_t tn = 0;
	CHECK(fvc8::parseFile(file.data(), file.size(), sc, tn));
	CHECK(tn == notes.size());
	CHECK(sc == 3);
	uint64_t payloadSum = 0, sumNotes = 0;
	for (uint32_t s = 0; s < sc; ++s) {
		fvc8::DirEntry e;
		fvc8::ShardStats st;
		CHECK(fvc8::dirEntryAt(file.data(), file.size(), s, e));
		CHECK(fvc8::parseShardHeader(file.data() + e.payloadOffset, (size_t)e.payloadBytes, st));
		CHECK(st.noteCount > 0 && st.noteCount <= fvc8::kShardNoteBudget);
		CHECK(e.noteCount == st.noteCount);
		CHECK(e.payloadBytes == fvc8::shardPayloadBytes(st.noteCount));
		CHECK(e.firstPos == st.firstPos && e.lastPos == st.lastPos);
		CHECK(e.sec == fvc8::secondOf(st.firstPos));
		CHECK(fvc8::getU64(file.data() + e.payloadOffset + fvc8::kShardHeaderBytes) == fvc8::kShardMarker);
		CHECK(fvc8::getU32(file.data() + e.payloadOffset + 4) == 0u);
		std::vector<fvc8::Note> sn;
		CHECK(fvc8::decodeShard(file.data() + e.payloadOffset, (size_t)e.payloadBytes, sn, &st));
		CHECK(sn.size() == e.noteCount);
		CHECK(payloadSum <= file.size());
		payloadSum += e.payloadBytes;
		sumNotes += st.noteCount;
	}
	CHECK(sumNotes == notes.size());
	CHECK(file.size() == (uint64_t)fvc8::kHeaderBytes + (uint64_t)sc * fvc8::kDirEntryBytes + payloadSum);
	std::vector<fvc8::Note> decoded;
	CHECK(fvc8::decodeFile(file.data(), file.size(), decoded));
	CHECK(notesEq(decoded, notes));
	std::printf("  [shards] 9000-note multi-shard: %u shard(s), %llu notes, %llu bytes (%.3f bytes/note), %llu payload bytes\n",
		sc, (unsigned long long)tn, (unsigned long long)file.size(),
		(double)file.size() / (double)notes.size(), (unsigned long long)payloadSum);

	{
		std::vector<fvc8::Note> chordNotes;
		for (int i = 0; i < 8192; ++i) chordNotes.push_back(mk(0.001 * (i + 1), 0.0, (uint32_t)(i % 4), 0, 0));
		chordNotes[4096].pos = chordNotes[4095].pos;
		std::vector<uint8_t> cf;
		CHECK(fvc8::encodeFile(chordNotes, cf));
		uint32_t csc = 0;
		uint64_t ctn = 0;
		CHECK(fvc8::parseFile(cf.data(), cf.size(), csc, ctn));
		CHECK(csc == 2 && ctn == chordNotes.size());
		fvc8::DirEntry c0, c1;
		CHECK(fvc8::dirEntryAt(cf.data(), cf.size(), 0, c0));
		CHECK(fvc8::dirEntryAt(cf.data(), cf.size(), 1, c1));
		CHECK(c0.noteCount == 4097 && c1.noteCount == 4095);
		CHECK(c0.payloadBytes == fvc8::shardPayloadBytes(4097));
		CHECK(c1.payloadBytes == fvc8::shardPayloadBytes(4095));
		std::vector<fvc8::Note> cout;
		CHECK(fvc8::decodeFile(cf.data(), cf.size(), cout));
		CHECK(notesEq(cout, sortedByPos(chordNotes)));
	}
	{
		std::vector<fvc8::Note> samePos;
		for (size_t i = 0; i <= fvc8::kShardNoteBudget; ++i)
			samePos.push_back(mk(1.5, 0.0, (uint32_t)(i % 4), 0, (uint32_t)(i % 2)));
		std::vector<uint8_t> sf;
		CHECK(fvc8::encodeFile(samePos, sf));
		uint32_t ssc = 0;
		uint64_t stn = 0;
		CHECK(fvc8::parseFile(sf.data(), sf.size(), ssc, stn));
		CHECK(ssc == 1 && stn == samePos.size());
		CHECK(sf.size() == fvc8::kHeaderBytes + fvc8::kDirEntryBytes + fvc8::shardPayloadBytes(samePos.size()));
		std::vector<fvc8::Note> sout;
		CHECK(fvc8::decodeFile(sf.data(), sf.size(), sout));
		CHECK(notesEq(sout, sortedByPos(samePos)));
	}
}

static void testFuzzRoundTrip() {
	uint32_t rng = 0xC0FFEE01u;
	auto nextRng = [&]() { rng = rng * 1664525u + 1013904223u; return rng; };
	uint64_t totalNotes = 0, totalShards = 0, totalBytes = 0;
	bool allOk = true;
	const uint8_t zstdMagic[4] = { 0x28, 0xB5, 0x2F, 0xFD };
	for (int iter = 0; iter < 30 && allOk; ++iter) {
		const uint32_t n = (iter == 0) ? 0u : 1u + (nextRng() % 120u);
		const uint32_t secs = 1u + (nextRng() % 4u);
		std::vector<fvc8::Note> notes;
		notes.reserve(n);
		double prevPos = -1.0;
		for (uint32_t i = 0; i < n; ++i) {
			const uint32_t r = nextRng();
			double pos;
			if (prevPos >= 0.0 && (r % 9u) == 0u) pos = prevPos;
			else pos = (double)(r % secs) + (double)(nextRng() % 1000u) / 1000.0;
			prevPos = pos;
			const double dur = ((nextRng() % 5u) == 0u) ? 0.01 * (double)(1u + (nextRng() % 50u)) : 0.0;
			const uint32_t idx = ((nextRng() % 97u) == 0u) ? 0xFFFFFFFFu : nextRng() % 500u;
			const uint32_t type = nextRng() & 0xFFFFFFu;
			const uint32_t lane = nextRng() & 0xFFu;
			notes.push_back(mk(pos, dur, idx, type, lane));
		}
		const std::vector<fvc8::Note> expect = sortedByPos(normalized(notes));
		std::vector<uint8_t> file;
		if (!fvc8::encodeFile(notes, file)) { CHECK(!"fuzz encodeFile failed"); allOk = false; break; }
		std::vector<uint8_t> fileAgain;
		if (!fvc8::encodeFile(notes, fileAgain) || fileAgain != file) { CHECK(!"fuzz encode not deterministic"); allOk = false; break; }
		if (iter == 0 && std::search(file.begin(), file.end(), zstdMagic, zstdMagic + 4) != file.end()) {
			CHECK(!"fuzz contains zstd magic");
			allOk = false;
			break;
		}
		std::vector<fvc8::Note> decoded;
		if (!fvc8::decodeFile(file.data(), file.size(), decoded) || !notesEq(decoded, expect)) {
			CHECK(!"fuzz decodeFile mismatch");
			allOk = false;
			break;
		}
		std::vector<uint8_t> file2;
		std::vector<fvc8::Note> decoded2;
		if (!fvc8::encodeFile(decoded, file2) || !fvc8::decodeFile(file2.data(), file2.size(), decoded2)
				|| !notesEq(decoded2, expect)) {
			CHECK(!"fuzz re-encode mismatch");
			allOk = false;
			break;
		}
		uint32_t shardCount = 0;
		uint64_t total = 0;
		if (!fvc8::parseFile(file.data(), file.size(), shardCount, total) || total != expect.size()) {
			CHECK(!"fuzz parseFile mismatch");
			allOk = false;
			break;
		}
		std::vector<fvc8::Note> concat;
		uint64_t payloadSum = 0;
		for (uint32_t s = 0; s < shardCount && allOk; ++s) {
			fvc8::DirEntry e;
			if (!fvc8::dirEntryAt(file.data(), file.size(), s, e)) { CHECK(!"fuzz dirEntryAt failed"); allOk = false; break; }
			const std::vector<uint8_t> sp(file.begin() + (size_t)e.payloadOffset,
				file.begin() + (size_t)(e.payloadOffset + e.payloadBytes));
			if (!payloadShape(sp, (uint32_t)e.noteCount)) { CHECK(!"fuzz shard marker/shape mismatch"); allOk = false; break; }
			std::vector<fvc8::Note> sn;
			fvc8::ShardStats st;
			if (!fvc8::decodeShard(sp.data(), sp.size(), sn, &st)) { CHECK(!"fuzz decodeShard failed"); allOk = false; break; }
			if (st.noteCount != e.noteCount || sn.size() != e.noteCount) { CHECK(!"fuzz shard count mismatch"); allOk = false; break; }
			if (e.payloadBytes != fvc8::shardPayloadBytes(e.noteCount)) { CHECK(!"fuzz payload bytes mismatch"); allOk = false; break; }
			if (e.noteCount > 0) {
				if (e.firstPos != sn.front().pos || e.lastPos != sn.back().pos
						|| e.sec != fvc8::secondOf(e.firstPos)) {
					CHECK(!"fuzz shard dir mismatch");
					allOk = false;
					break;
				}
			}
			for (const fvc8::Note& x : sn) concat.push_back(x);
			payloadSum += e.payloadBytes;
		}
		if (!allOk) break;
		if (!notesEq(concat, expect)) { CHECK(!"fuzz concatenated shards mismatch"); allOk = false; break; }
		if (file.size() != (uint64_t)fvc8::kHeaderBytes + (uint64_t)shardCount * fvc8::kDirEntryBytes + payloadSum) {
			CHECK(!"fuzz file size mismatch");
			allOk = false;
			break;
		}
		totalNotes += total;
		totalShards += shardCount;
		totalBytes += file.size();
	}
	CHECK(allOk);
	CHECK(totalNotes > 1000);
	std::printf("  [fuzz] 30 random charts: %llu notes, %llu shards, %llu bytes (%.3f bytes/note)\n",
		(unsigned long long)totalNotes, (unsigned long long)totalShards, (unsigned long long)totalBytes,
		totalNotes ? (double)totalBytes / (double)totalNotes : 0.0);
}

static void testSizeReasonable() {
	std::vector<fvc8::Note> notes;
	for (int i = 0; i < 2000; ++i) {
		const uint32_t idx = (uint32_t)(i % 4);
		const uint32_t lane = (uint32_t)(idx & 1);
		const double pos = 0.25 * (i / 4) + 0.001 * (i % 4);
		const double dur = (i % 16 == 0) ? 0.125 : 0.0;
		notes.push_back(mk(pos, dur, idx, 0, lane));
	}
	std::vector<uint8_t> file;
	CHECK(fvc8::encodeFile(notes, file));
	const uint64_t expected4k = fvc8::kHeaderBytes + fvc8::kDirEntryBytes + fvc8::shardPayloadBytes(notes.size());
	CHECK(file.size() == expected4k);
	std::printf("  [size] 2000-note 4K chart: %llu bytes (%.3f bytes/note), payload %u B (24.000/note + 1 marker)\n",
		(unsigned long long)file.size(), (double)file.size() / (double)notes.size(), fvc8::kShardPrefixBytes);
	std::vector<fvc8::Note> decoded;
	CHECK(fvc8::decodeFile(file.data(), file.size(), decoded));
	CHECK(notesEq(decoded, notes));

	std::vector<fvc8::Note> nine;
	for (int i = 0; i < 4000; ++i) {
		const double pos = 0.25 * (i / 36) + 0.001 * (i % 36) + 0.0001;
		const uint32_t idx = (uint32_t)(i % 9);
		const double dur = (i % 20 == 0) ? 0.0625 : 0.0;
		nine.push_back(mk(pos, dur, idx, 0, idx));
	}
	std::vector<uint8_t> nineFile;
	CHECK(fvc8::encodeFile(nine, nineFile));
	const uint64_t expected9k = fvc8::kHeaderBytes + fvc8::kDirEntryBytes + fvc8::shardPayloadBytes(nine.size());
	CHECK(nineFile.size() == expected9k);
	std::printf("  [size] 4000-note 9-key chart: %llu bytes (%.3f bytes/note), payload %u B (24.000/note + 1 marker)\n",
		(unsigned long long)nineFile.size(), (double)nineFile.size() / (double)nine.size(), fvc8::kShardPrefixBytes);
	std::vector<fvc8::Note> nineDecoded;
	CHECK(fvc8::decodeFile(nineFile.data(), nineFile.size(), nineDecoded));
	CHECK(notesEq(nineDecoded, nine));
}

int main() {
	testFormatConstants();
	testNotePacking();
	testShardShape();
	testRoundTrip();
	testNormalization();
	testMarkerPerShard();
	testCorruptionRejected();
	testFileContainer();
	testMultiShardContainer();
	testShardBudgetChunking();
	testFuzzRoundTrip();
	testSizeReasonable();
	std::printf("test_chart_format: %d checks, %d failures\n", gChecks, gFailures);
	return gFailures == 0 ? 0 : 1;
}
