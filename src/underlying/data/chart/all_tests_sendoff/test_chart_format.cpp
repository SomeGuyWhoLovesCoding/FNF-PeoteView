#define _CRT_SECURE_NO_WARNINGS
#include "../include/chart_format.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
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
static bool posOrdered(const std::vector<fvc8::Note>& notes) {
	for (size_t i = 1; i < notes.size(); ++i)
		if (notes[i].pos < notes[i - 1].pos) return false;
	return true;
}
static uint64_t elemAt(const std::vector<uint8_t>& payload, size_t i) {
	return fvc8::getU64(payload.data() + fvc8::kShardHeaderBytes + i * 8u);
}
static std::vector<uint8_t> assembleContainer(const std::vector<std::vector<uint8_t>>& payloads,
		const std::vector<fvc8::ShardStats>& stats, const std::vector<int64_t>& secs) {
	const size_t sc = payloads.size();
	const uint64_t dataOffset = fvc8::kHeaderBytes + (uint64_t)sc * fvc8::kDirEntryBytes;
	uint64_t totalBytes = dataOffset;
	uint64_t totalNotes = 0;
	for (size_t g = 0; g < sc; ++g) {
		totalBytes += payloads[g].size();
		totalNotes += stats[g].noteCount;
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
	for (size_t g = 0; g < sc; ++g) {
		fvc8::putU64(file, (uint64_t)secs[g]);
		fvc8::putU64(file, stats[g].noteCount);
		fvc8::putU64(file, off);
		fvc8::putU64(file, payloads[g].size());
		fvc8::putF64(file, stats[g].firstPos);
		fvc8::putF64(file, stats[g].lastPos);
		off += payloads[g].size();
	}
	for (size_t g = 0; g < sc; ++g) file.insert(file.end(), payloads[g].begin(), payloads[g].end());
	return file;
}
struct MarkerTally { uint32_t lane = 0, type = 0, index = 0, notes = 0, holds = 0; };
static MarkerTally tallyMarkers(const std::vector<uint8_t>& payload) {
	fvc8::ShardStats st;
	MarkerTally t;
	if (!fvc8::parseShardHeader(payload.data(), payload.size(), st)) return t;
	if (st.elemCount < fvc8::kFixedMarkerElems) return t;
	if (elemAt(payload, 0) != fvc8::kNotePosMarker || elemAt(payload, 1) != 0ull) return t;
	const uint32_t durStart = fvc8::partStartElem(st, fvc8::kDurationPart);
	if (durStart < fvc8::kFixedMarkerElems || durStart > st.elemCount) return t;
	for (uint32_t i = fvc8::kMarkerSlotElems; i < durStart; ) {
		const uint64_t b = elemAt(payload, i);
		if (b == fvc8::kLaneIncrementMarker) { ++t.lane; i += fvc8::kMarkerSlotElems; continue; }
		if (b == fvc8::kTypeIncrementMarker) { ++t.type; i += fvc8::kMarkerSlotElems; continue; }
		if (b == fvc8::kIndexIncrementMarker) { ++t.index; i += fvc8::kMarkerSlotElems; continue; }
		++t.notes;
		++i;
	}
	for (uint32_t i = durStart; i < st.elemCount; ++i) {
		if (fvc8::bitsDbl(elemAt(payload, i)) > 0.0) ++t.holds;
	}
	return t;
}
static uint32_t posMarkerCount(const std::vector<uint8_t>& payload) {
	fvc8::ShardStats st;
	if (!fvc8::parseShardHeader(payload.data(), payload.size(), st)) return 0;
	uint32_t count = 0;
	for (uint32_t i = 0; i < st.elemCount; ++i)
		if (elemAt(payload, i) == fvc8::kNotePosMarker) ++count;
	return count;
}

static void testFormatConstants() {
	CHECK(std::memcmp(fvc8::kMagic, "FVC8", 4) == 0);
	CHECK(fvc8::kVersion == 10);
	CHECK(fvc8::kShardNoteBudget == 4096);
	CHECK(fvc8::kHeaderBytes == 48);
	CHECK(fvc8::kDirEntryBytes == 48);
	CHECK(fvc8::kShardHeaderBytes == 40);
	CHECK(fvc8::kMarkerPadElems == 1u);
	CHECK(fvc8::kMarkerSlotElems == 2u);
	CHECK(fvc8::kFixedMarkerElems == fvc8::kMarkerSlotElems);
	CHECK(fvc8::kFixedMarkerElems == 2u);
	CHECK(sizeof(fvc8::Note) == 24);
	CHECK(offsetof(fvc8::Note, pos) == 0);
	CHECK(offsetof(fvc8::Note, dur) == 8);
	CHECK(offsetof(fvc8::Note, idx) == 16);
	CHECK(offsetof(fvc8::Note, kindLo) == 20);
	CHECK(fvc8::kNotePosMarker == 0x7FF0000000000001ull);
	CHECK(fvc8::kNotePosMarker != fvc8::kLaneIncrementMarker);
	CHECK(fvc8::kNotePosMarker != fvc8::kTypeIncrementMarker);
	CHECK(fvc8::kNotePosMarker != fvc8::kIndexIncrementMarker);
	CHECK(fvc8::kLaneIncrementMarker == 0x7FF000007FF00000ull);
	CHECK(fvc8::kTypeIncrementMarker == 0x7FF0000000000000ull);
	CHECK(fvc8::kIndexIncrementMarker == 0x000000007FF00000ull);
	CHECK(fvc8::kLaneIncrementMarker != fvc8::kTypeIncrementMarker);
	CHECK(fvc8::kLaneIncrementMarker != fvc8::kIndexIncrementMarker);
	CHECK(fvc8::kTypeIncrementMarker != fvc8::kIndexIncrementMarker);
	CHECK((fvc8::kNotePosMarker & fvc8::kSignBit) == 0ull);
	CHECK((fvc8::kLaneIncrementMarker & fvc8::kSignBit) == 0ull);
	CHECK((fvc8::kTypeIncrementMarker & fvc8::kSignBit) == 0ull);
	CHECK((fvc8::kIndexIncrementMarker & fvc8::kSignBit) == 0ull);
	CHECK(!std::isfinite(fvc8::bitsDbl(fvc8::kNotePosMarker)));
	CHECK(std::isnan(fvc8::bitsDbl(fvc8::kNotePosMarker)));
	CHECK(!std::isfinite(fvc8::bitsDbl(fvc8::kLaneIncrementMarker)));
	CHECK(!std::isfinite(fvc8::bitsDbl(fvc8::kTypeIncrementMarker)));
	CHECK(fvc8::bitsDbl(fvc8::kIndexIncrementMarker) > 0.0);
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
	fvc8::ShardStats s;
	s.noteCount = 0;
	CHECK(fvc8::noteElemCount(s) == 0u);
	s.noteCount = 3;
	CHECK(fvc8::noteElemCount(s) == 6u);
	CHECK(fvc8::shardElemCount(0, 0) == 2ull);
	CHECK(fvc8::shardElemCount(0, 1) == 4ull);
	CHECK(fvc8::shardElemCount(0, 3) == 8ull);
	CHECK(fvc8::shardElemCount(1, 3) == 10ull);
	CHECK(fvc8::shardElemCount(3, 2) == 12ull);
	fvc8::ShardStats p;
	p.noteCount = 3; p.incrementCount = 1; p.elemCount = 10;
	CHECK(fvc8::partElemCount(p, fvc8::kPositionPart) == 7u);
	CHECK(fvc8::partElemCount(p, fvc8::kDurationPart) == 3u);
	CHECK(fvc8::partStartElem(p, fvc8::kPositionPart) == 0u);
	CHECK(fvc8::partStartElem(p, fvc8::kDurationPart) == 7u);
	CHECK(fvc8::partStartElem(p, fvc8::kDurationPart) + fvc8::partElemCount(p, fvc8::kDurationPart) == p.elemCount);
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

static void testLiteralShardShape() {
	const std::vector<fvc8::Note> notes = {
		mk(1.0, 0.5, 0, 0, 0),
		mk(1.5, 0.0, 1, 1, 1)
	};
	std::vector<uint8_t> payload;
	fvc8::ShardStats st;
	CHECK(fvc8::encodeShard(notes.data(), notes.size(), payload, &st));
	CHECK(payload.size() == 136);
	CHECK(st.noteCount == 2 && st.elemCount == 12 && st.incrementCount == 3);
	CHECK(st.laneRange == 2 && st.typeRange == 2 && st.indexRange == 2);
	CHECK(st.firstPos == 1.0 && st.lastPos == 1.5);
	CHECK(posMarkerCount(payload) == 1u);
	CHECK(elemAt(payload, 0) == fvc8::kNotePosMarker);
	CHECK(elemAt(payload, 1) == 0ull);
	CHECK(elemAt(payload, 2) == fvc8::dblBits(1.0));
	CHECK(elemAt(payload, 3) == fvc8::kLaneIncrementMarker);
	CHECK(elemAt(payload, 4) == 0ull);
	CHECK(elemAt(payload, 5) == fvc8::kTypeIncrementMarker);
	CHECK(elemAt(payload, 6) == 0ull);
	CHECK(elemAt(payload, 7) == fvc8::kIndexIncrementMarker);
	CHECK(elemAt(payload, 8) == 0ull);
	CHECK(elemAt(payload, 9) == fvc8::dblBits(1.5));
	CHECK(elemAt(payload, 10) == fvc8::dblBits(0.5));
	CHECK(elemAt(payload, 11) == fvc8::dblBits(0.0));
	CHECK(fvc8::partStartElem(st, fvc8::kPositionPart) == 0u);
	CHECK(fvc8::partStartElem(st, fvc8::kDurationPart) == 10u);
	CHECK(fvc8::partElemCount(st, fvc8::kPositionPart) == 10u);
	CHECK(fvc8::partElemCount(st, fvc8::kDurationPart) == 2u);
	CHECK(fvc8::partData(payload.data(), st, fvc8::kPositionPart) == payload.data() + fvc8::kShardHeaderBytes);
	CHECK(fvc8::partData(payload.data(), st, fvc8::kDurationPart) == payload.data() + fvc8::kShardHeaderBytes + 80u);
	const MarkerTally t = tallyMarkers(payload);
	CHECK(t.lane == 1 && t.type == 1 && t.index == 1 && t.notes == 2 && t.holds == 1);
	fvc8::ShardStats parsed;
	CHECK(fvc8::parseShardHeader(payload.data(), payload.size(), parsed));
	CHECK(parsed.noteCount == 2 && parsed.elemCount == 12 && parsed.incrementCount == 3);
	std::vector<fvc8::Note> out;
	fvc8::ShardStats dst;
	CHECK(fvc8::decodeShard(payload.data(), payload.size(), out, &dst));
	CHECK(notesEq(out, notes));
	CHECK(dst.elemCount == 12 && dst.firstPos == 1.0 && dst.lastPos == 1.5);

	std::vector<uint8_t> emptyPayload;
	fvc8::ShardStats es;
	CHECK(fvc8::encodeShard(nullptr, 0, emptyPayload, &es));
	CHECK(emptyPayload.size() == 56);
	CHECK(es.noteCount == 0 && es.elemCount == fvc8::kFixedMarkerElems);
	CHECK(es.incrementCount == 0 && es.laneRange == 1 && es.typeRange == 1 && es.indexRange == 1);
	CHECK(es.firstPos == 0.0 && es.lastPos == 0.0);
	CHECK(posMarkerCount(emptyPayload) == 1u);
	CHECK(elemAt(emptyPayload, 0) == fvc8::kNotePosMarker);
	CHECK(elemAt(emptyPayload, 1) == 0ull);
	CHECK(fvc8::partStartElem(es, fvc8::kDurationPart) == fvc8::kFixedMarkerElems);
	CHECK(fvc8::partElemCount(es, fvc8::kDurationPart) == 0u);
	out.push_back(mk(9.0, 0.0, 0, 0, 0));
	CHECK(fvc8::decodeShard(emptyPayload.data(), emptyPayload.size(), out, &dst));
	CHECK(out.empty());
	CHECK(dst.noteCount == 0 && dst.elemCount == fvc8::kFixedMarkerElems);

	const fvc8::Note one = mk(0.25, 0.125, 0, 0, 0);
	std::vector<uint8_t> onePayload;
	CHECK(fvc8::encodeShard(&one, 1, onePayload));
	CHECK(onePayload.size() == 72);
	CHECK(posMarkerCount(onePayload) == 1u);
	CHECK(elemAt(onePayload, 0) == fvc8::kNotePosMarker);
	CHECK(elemAt(onePayload, 1) == 0ull);
	CHECK(elemAt(onePayload, 2) == fvc8::dblBits(0.25));
	CHECK(elemAt(onePayload, 3) == fvc8::dblBits(0.125));
	const MarkerTally t1 = tallyMarkers(onePayload);
	CHECK(t1.lane == 0 && t1.type == 0 && t1.index == 0 && t1.notes == 1 && t1.holds == 1);
	CHECK(fvc8::decodeShard(onePayload.data(), onePayload.size(), out));
	CHECK(out.size() == 1 && noteEq(out[0], one));

	std::vector<uint8_t> badOut;
	CHECK(!fvc8::encodeShard(nullptr, 1, badOut));
	CHECK(!fvc8::decodeShard(nullptr, 0, out));
	CHECK(!fvc8::decodeShard(onePayload.data(), onePayload.size() - 1, out));
	CHECK(!fvc8::decodeShard(onePayload.data(), 16, out));
}

static void testMarkerSweepAndRanges() {
	std::vector<fvc8::Note> idxNotes;
	for (int i = 0; i < 9; ++i)
		idxNotes.push_back(mk(0.1 * (double)(i + 1), 0.0, (uint32_t)i, 0, 0));
	std::vector<uint8_t> p;
	fvc8::ShardStats st;
	CHECK(fvc8::encodeShard(idxNotes.data(), idxNotes.size(), p, &st));
	CHECK(st.laneRange == 1 && st.typeRange == 1 && st.indexRange == 9);
	CHECK(st.incrementCount == 8 && st.elemCount == 36);
	CHECK(posMarkerCount(p) == 1u);
	CHECK(elemAt(p, 0) == fvc8::kNotePosMarker);
	CHECK(elemAt(p, 2) == fvc8::dblBits(0.1));
	CHECK(elemAt(p, 3) == fvc8::kIndexIncrementMarker);
	CHECK(elemAt(p, 4) == 0ull);
	CHECK(elemAt(p, 5) == fvc8::dblBits(0.2));
	CHECK(elemAt(p, 26) == fvc8::dblBits(0.9));
	CHECK(fvc8::partStartElem(st, fvc8::kDurationPart) == 27u);
	CHECK(elemAt(p, 27) == fvc8::dblBits(0.0));
	CHECK(elemAt(p, 35) == fvc8::dblBits(0.0));
	const MarkerTally tIdx = tallyMarkers(p);
	CHECK(tIdx.lane == 0 && tIdx.type == 0 && tIdx.index == 8 && tIdx.notes == 9 && tIdx.holds == 0);
	std::vector<fvc8::Note> out;
	CHECK(fvc8::decodeShard(p.data(), p.size(), out));
	CHECK(notesEq(out, idxNotes));

	const std::vector<fvc8::Note> wrapIdx = {
		mk(0.1, 0.0, 0, 0, 0),
		mk(0.2, 0.0, 1, 0, 0),
		mk(0.3, 0.0, 2, 0, 0),
		mk(0.4, 0.0, 0, 0, 0)
	};
	std::vector<uint8_t> pw;
	fvc8::ShardStats sw;
	CHECK(fvc8::encodeShard(wrapIdx.data(), wrapIdx.size(), pw, &sw));
	CHECK(sw.indexRange == 3 && sw.incrementCount == 3);
	CHECK(posMarkerCount(pw) == 1u);
	CHECK(fvc8::decodeShard(pw.data(), pw.size(), out));
	CHECK(notesEq(out, wrapIdx));
	CHECK(out.size() == 4 && out[3].idx == 0u);

	const std::vector<fvc8::Note> wrapLane = {
		mk(0.1, 0.0, 0, 0, 1),
		mk(0.2, 0.0, 0, 0, 2),
		mk(0.3, 0.0, 0, 0, 3),
		mk(0.4, 0.0, 0, 0, 0)
	};
	std::vector<uint8_t> pl;
	fvc8::ShardStats sl;
	CHECK(fvc8::encodeShard(wrapLane.data(), wrapLane.size(), pl, &sl));
	CHECK(sl.laneRange == 4 && sl.typeRange == 1 && sl.indexRange == 1);
	CHECK(sl.incrementCount == 4);
	CHECK(posMarkerCount(pl) == 1u);
	const MarkerTally tLane = tallyMarkers(pl);
	CHECK(tLane.lane == 4 && tLane.type == 0 && tLane.index == 0 && tLane.notes == 4);
	CHECK(fvc8::decodeShard(pl.data(), pl.size(), out));
	CHECK(notesEq(out, wrapLane));

	const std::vector<fvc8::Note> typeNotes = {
		mk(0.1, 0.0, 5, 2, 0),
		mk(0.2, 0.0, 2, 0, 0)
	};
	std::vector<uint8_t> pt;
	fvc8::ShardStats stt;
	CHECK(fvc8::encodeShard(typeNotes.data(), typeNotes.size(), pt, &stt));
	CHECK(stt.indexRange == 6 && stt.typeRange == 3);
	CHECK(stt.incrementCount == 11);
	const MarkerTally tType = tallyMarkers(pt);
	CHECK(tType.index == 8 && tType.type == 3);
	CHECK(fvc8::decodeShard(pt.data(), pt.size(), out));
	CHECK(notesEq(out, typeNotes));
}

static void testPositionOrder() {
	const std::vector<fvc8::Note> unsorted = {
		mk(0.3, 0.0, 1, 1, 1),
		mk(0.1, 0.0, 1, 1, 1),
		mk(0.2, 0.0, 0, 0, 0),
		mk(0.1, 0.25, 0, 0, 0)
	};
	const std::vector<fvc8::Note> expect = sortedByPos(unsorted);
	std::vector<uint8_t> payload;
	fvc8::ShardStats st;
	CHECK(fvc8::encodeShard(unsorted.data(), unsorted.size(), payload, &st));
	CHECK(st.firstPos == 0.1 && st.lastPos == 0.3);
	CHECK(posMarkerCount(payload) == 1u);
	std::vector<fvc8::Note> out;
	CHECK(fvc8::decodeShard(payload.data(), payload.size(), out));
	CHECK(posOrdered(out));
	CHECK(notesEq(out, expect));
	CHECK(out.size() == 4 && out[0].idx == 1u && out[1].idx == 0u && out[2].idx == 0u);
	CHECK(out[0].pos == 0.1 && out[1].pos == 0.1 && out[2].pos == 0.2 && out[3].pos == 0.3);

	const std::vector<fvc8::Note> swaps = {
		mk(0.1, 0.0, 1, 1, 1),
		mk(0.2, 0.0, 0, 0, 0),
		mk(0.3, 0.0, 1, 1, 1)
	};
	std::vector<uint8_t> sp;
	CHECK(fvc8::encodeShard(swaps.data(), swaps.size(), sp));
	CHECK(fvc8::decodeShard(sp.data(), sp.size(), out));
	CHECK(notesEq(out, swaps));
	CHECK(posOrdered(out));
	const MarkerTally ts = tallyMarkers(sp);
	CHECK(ts.lane + ts.type + ts.index == 9);
	CHECK(ts.notes == 3);

	const std::vector<fvc8::Note> two = {
		mk(0.25, 0.0, 0, 0, 0),
		mk(0.75, 0.0, 0, 0, 0)
	};
	std::vector<uint8_t> twoPayload;
	CHECK(fvc8::encodeShard(two.data(), two.size(), twoPayload));
	CHECK(elemAt(twoPayload, 2) == fvc8::dblBits(0.25));
	CHECK(elemAt(twoPayload, 3) == fvc8::dblBits(0.75));
	{
		std::vector<uint8_t> bad = twoPayload;
		uint64_t a = fvc8::getU64(bad.data() + fvc8::kShardHeaderBytes + 2u * 8u);
		uint64_t b = fvc8::getU64(bad.data() + fvc8::kShardHeaderBytes + 3u * 8u);
		std::memcpy(bad.data() + fvc8::kShardHeaderBytes + 2u * 8u, &b, 8);
		std::memcpy(bad.data() + fvc8::kShardHeaderBytes + 3u * 8u, &a, 8);
		CHECK(!fvc8::decodeShard(bad.data(), bad.size(), out));
		CHECK(out.empty());
	}
	{
		std::vector<uint8_t> bad = twoPayload;
		uint64_t a = fvc8::getU64(bad.data() + 24);
		uint64_t b = fvc8::getU64(bad.data() + 32);
		std::memcpy(bad.data() + 24, &b, 8);
		std::memcpy(bad.data() + 32, &a, 8);
		CHECK(!fvc8::decodeShard(bad.data(), bad.size(), out));
	}

	std::vector<fvc8::Note> many;
	for (int i = 0; i < 5000; ++i) {
		const uint32_t idx = (uint32_t)(i % 7);
		const uint32_t type = (uint32_t)((i / 2) % 3);
		const uint32_t lane = (uint32_t)((i / 3) % 4);
		many.push_back(mk(0.001 * (double)(i + 1), (i % 11 == 0) ? 0.125 : 0.0, idx, type, lane));
	}
	std::vector<fvc8::Note> shuffled;
	for (size_t i = 0; i < many.size(); ++i) shuffled.push_back(many[(i * 733u) % many.size()]);
	std::vector<uint8_t> file;
	CHECK(fvc8::encodeFile(shuffled, file));
	std::vector<fvc8::Note> decoded;
	CHECK(fvc8::decodeFile(file.data(), file.size(), decoded));
	CHECK(posOrdered(decoded));
	CHECK(notesEq(decoded, sortedByPos(shuffled)));
	uint32_t sc = 0;
	uint64_t tn = 0;
	CHECK(fvc8::parseFile(file.data(), file.size(), sc, tn));
	CHECK(sc >= 1 && tn == shuffled.size());
	for (uint32_t s = 0; s < sc; ++s) {
		fvc8::DirEntry e;
		CHECK(fvc8::dirEntryAt(file.data(), file.size(), s, e));
		std::vector<uint8_t> shard(file.begin() + (size_t)e.payloadOffset,
			file.begin() + (size_t)(e.payloadOffset + e.payloadBytes));
		CHECK(posMarkerCount(shard) == 1u);
		std::vector<fvc8::Note> sn;
		CHECK(fvc8::decodeShard(shard.data(), shard.size(), sn));
		CHECK(posOrdered(sn));
	}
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
	CHECK(posOrdered(out));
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

	const fvc8::Note markerPos = mk(fvc8::bitsDbl(fvc8::kIndexIncrementMarker), 0.0, 0, 0, 0);
	std::vector<uint8_t> badOut;
	CHECK(!fvc8::encodeShard(&markerPos, 1, badOut));
	CHECK(badOut.empty());
	const fvc8::Note maxIdx = mk(0.5, 0.0, 0xFFFFFFFFu, 0, 0);
	CHECK(!fvc8::encodeShard(&maxIdx, 1, badOut));
	std::vector<uint8_t> badFile;
	CHECK(!fvc8::encodeFile(std::vector<fvc8::Note>{ markerPos }, badFile));
	CHECK(badFile.empty());
	CHECK(!fvc8::encodeFile(std::vector<fvc8::Note>{ maxIdx }, badFile));
}

static void testCorruptionRejected() {
	const uint64_t L = fvc8::kLaneIncrementMarker;
	const uint64_t T = fvc8::kTypeIncrementMarker;
	const uint64_t I = fvc8::kIndexIncrementMarker;
	const uint64_t P = fvc8::kNotePosMarker;
	const std::vector<fvc8::Note> notes = {
		mk(1.0, 0.5, 0, 0, 0),
		mk(1.5, 0.0, 1, 1, 1)
	};
	std::vector<uint8_t> p;
	CHECK(fvc8::encodeShard(notes.data(), notes.size(), p));
	fvc8::ShardStats good;
	CHECK(fvc8::parseShardHeader(p.data(), p.size(), good));
	CHECK(good.elemCount == 12 && good.noteCount == 2 && good.incrementCount == 3);
	std::vector<fvc8::Note> out;
	fvc8::ShardStats st;
	CHECK(!fvc8::decodeShard(p.data(), p.size() - 1, out));
	CHECK(!fvc8::decodeShard(p.data(), p.size() - 8, out));
	CHECK(!fvc8::decodeShard(p.data(), 16, out));
	{
		std::vector<uint8_t> b = p;
		b.insert(b.end(), 8, 0u);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
		CHECK(!fvc8::parseShardHeader(b.data(), b.size(), st));
	}
	{
		std::vector<uint8_t> b = p;
		fvc8::writeU32At(b, 0, good.elemCount + 1u);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
		CHECK(!fvc8::parseShardHeader(b.data(), b.size(), st));
	}
	auto corruptU32 = [&](size_t at, uint32_t value) {
		std::vector<uint8_t> b = p;
		fvc8::writeU32At(b, at, value);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	};
	corruptU32(0, good.elemCount - 1u);
	corruptU32(0, good.elemCount + 1u);
	corruptU32(4, good.noteCount + 1u);
	corruptU32(4, good.noteCount - 1u);
	corruptU32(8, 0u);
	corruptU32(12, 0u);
	corruptU32(16, 0u);
	corruptU32(8, 257u);
	corruptU32(12, 0x1000001u);
	corruptU32(20, 2u);
	corruptU32(20, 4u);
	{
		std::vector<uint8_t> b = p;
		const double wrong = 9.0;
		std::memcpy(b.data() + 24, &wrong, 8);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	{
		std::vector<uint8_t> b = p;
		const double wrong = 0.5;
		std::memcpy(b.data() + 32, &wrong, 8);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	auto corruptElem = [&](uint32_t at, uint64_t value) {
		std::vector<uint8_t> b = p;
		std::memcpy(b.data() + fvc8::kShardHeaderBytes + (size_t)at * 8u, &value, 8);
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	};
	for (uint64_t v : { 0ull, L, T, I, fvc8::dblBits(1.0), fvc8::dblBits(0.0) }) {
		std::vector<uint8_t> b = p;
		std::memcpy(b.data() + fvc8::kShardHeaderBytes, &v, 8);
		CHECK(!fvc8::parseShardHeader(b.data(), b.size(), st));
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	{
		std::vector<uint8_t> b = p;
		const uint64_t one = 1ull;
		std::memcpy(b.data() + fvc8::kShardHeaderBytes + 8u, &one, 8);
		CHECK(!fvc8::parseShardHeader(b.data(), b.size(), st));
		CHECK(!fvc8::decodeShard(b.data(), b.size(), out));
	}
	corruptElem(2, fvc8::dblBits(2.0));
	corruptElem(2, fvc8::dblBits(-1.0));
	corruptElem(2, fvc8::dblBits(std::numeric_limits<double>::quiet_NaN()));
	corruptElem(2, fvc8::dblBits(std::numeric_limits<double>::infinity()));
	corruptElem(2, P);
	corruptElem(2, L);
	corruptElem(2, I);
	corruptElem(3, 0ull);
	corruptElem(3, P);
	corruptElem(4, 1ull);
	corruptElem(4, fvc8::kSignBit);
	corruptElem(5, 0ull);
	corruptElem(6, 1ull);
	corruptElem(7, 0ull);
	corruptElem(8, 1ull);
	corruptElem(9, fvc8::dblBits(1.2));
	corruptElem(9, fvc8::dblBits(0.5));
	corruptElem(9, fvc8::dblBits(-1.0));
	corruptElem(9, fvc8::dblBits(std::numeric_limits<double>::quiet_NaN()));
	corruptElem(9, fvc8::dblBits(std::numeric_limits<double>::infinity()));
	corruptElem(9, P);
	corruptElem(9, L);
	corruptElem(10, fvc8::dblBits(-0.5));
	corruptElem(10, fvc8::dblBits(std::numeric_limits<double>::quiet_NaN()));
	corruptElem(10, fvc8::dblBits(std::numeric_limits<double>::infinity()));
	corruptElem(10, P);
	corruptElem(10, L);
	corruptElem(11, fvc8::dblBits(-0.25));
	corruptElem(11, fvc8::dblBits(std::numeric_limits<double>::quiet_NaN()));
	corruptElem(11, fvc8::kSignBit);
	corruptElem(11, fvc8::dblBits(std::numeric_limits<double>::infinity()));
	corruptElem(11, P);
	CHECK(!fvc8::decodeShard(p.data(), 0, out));
	CHECK(!fvc8::parseShardHeader(nullptr, 0, st));
	CHECK(!fvc8::parseShardHeader(p.data(), 16, st));
	CHECK(!fvc8::parseShardHeader(p.data(), p.size() - 1, st));
	CHECK(fvc8::parseShardHeader(p.data(), p.size(), st));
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
	uint32_t shardCount = 0;
	uint64_t totalNotes = 0;
	CHECK(fvc8::parseFile(file.data(), file.size(), shardCount, totalNotes));
	CHECK(shardCount == 1 && totalNotes == 5);
	fvc8::DirEntry e0;
	CHECK(fvc8::dirEntryAt(file.data(), file.size(), 0, e0));
	CHECK(e0.sec == 0 && e0.noteCount == 5 && e0.firstPos == 0.125 && e0.lastPos == 2.25);
	CHECK(e0.payloadOffset == fvc8::kHeaderBytes + fvc8::kDirEntryBytes);
	fvc8::ShardStats st;
	CHECK(fvc8::parseShardHeader(file.data() + e0.payloadOffset, (size_t)e0.payloadBytes, st));
	CHECK(st.noteCount == 5);
	CHECK(st.elemCount == fvc8::shardElemCount(st.incrementCount, st.noteCount));
	CHECK(e0.payloadBytes == fvc8::kShardHeaderBytes + (uint64_t)st.elemCount * 8ull);
	CHECK(e0.payloadOffset + e0.payloadBytes == file.size());
	CHECK(file.size() == fvc8::kHeaderBytes + fvc8::kDirEntryBytes + e0.payloadBytes);
	CHECK(std::memcmp(file.data(), "FVC8", 4) == 0);
	const uint8_t zstdMagic[4] = { 0x28, 0xB5, 0x2F, 0xFD };
	CHECK(std::search(file.begin(), file.end(), zstdMagic, zstdMagic + 4) == file.end());
	CHECK((uint16_t)(file[4] | ((uint16_t)file[5] << 8)) == fvc8::kVersion);
	CHECK(fvc8::kVersion == 3);
	for (uint16_t badVersion : { (uint16_t)0, (uint16_t)1, (uint16_t)2, (uint16_t)4, (uint16_t)6, (uint16_t)7, (uint16_t)8, (uint16_t)9 }) {
		std::vector<uint8_t> bad = file;
		bad[4] = (uint8_t)(badVersion & 0xFFu);
		bad[5] = (uint8_t)(badVersion >> 8);
		std::vector<fvc8::Note> badOut;
		CHECK(!fvc8::decodeFile(bad.data(), bad.size(), badOut));
	}
	std::vector<fvc8::Note> decoded;
	CHECK(fvc8::decodeFile(file.data(), file.size(), decoded));
	CHECK(posOrdered(decoded));
	CHECK(notesEq(decoded, sortedByPos(notes)));
	{
		const uint8_t* payload = file.data() + e0.payloadOffset;
		std::vector<uint8_t> shard(payload, payload + e0.payloadBytes);
		CHECK(posMarkerCount(shard) == 1u);
		CHECK(fvc8::partData(payload, st, fvc8::kPositionPart) == payload + fvc8::kShardHeaderBytes);
		CHECK(fvc8::partData(payload, st, fvc8::kDurationPart)
			== payload + fvc8::kShardHeaderBytes + (size_t)fvc8::partStartElem(st, fvc8::kDurationPart) * 8u);
		CHECK(fvc8::partStartElem(st, fvc8::kDurationPart) == st.elemCount - st.noteCount);
		CHECK(fvc8::partElemCount(st, fvc8::kDurationPart) == st.noteCount);
		std::vector<fvc8::Note> sn;
		CHECK(fvc8::decodeShard(payload, (size_t)e0.payloadBytes, sn));
		CHECK(notesEq(sn, decoded));
		CHECK(fvc8::partStartElem(st, fvc8::kPositionPart) == 0u);
		const MarkerTally t = tallyMarkers(shard);
		CHECK(t.notes == 5 && t.holds == 1);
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
	{
		std::vector<fvc8::Note> none;
		std::vector<uint8_t> emptyFile;
		CHECK(fvc8::encodeFile(none, emptyFile));
		CHECK(emptyFile.size() == fvc8::kHeaderBytes);
		CHECK(fvc8::parseFile(emptyFile.data(), emptyFile.size(), shardCount, totalNotes));
		CHECK(shardCount == 0 && totalNotes == 0);
		std::vector<fvc8::Note> noneOut;
		CHECK(fvc8::decodeFile(emptyFile.data(), emptyFile.size(), noneOut));
		CHECK(noneOut.empty());
		std::vector<uint8_t> trailingEmpty = emptyFile;
		trailingEmpty.push_back(0);
		const uint64_t newTotal = trailingEmpty.size();
		std::memcpy(trailingEmpty.data() + 40, &newTotal, 8);
		CHECK(!fvc8::decodeFile(trailingEmpty.data(), trailingEmpty.size(), noneOut));
	}
	{
		std::vector<uint8_t> trailing = file;
		trailing.push_back(0);
		const uint64_t newTotal = trailing.size();
		std::memcpy(trailing.data() + 40, &newTotal, 8);
		std::vector<fvc8::Note> badOut;
		CHECK(!fvc8::decodeFile(trailing.data(), trailing.size(), badOut));
		CHECK(badOut.empty());
	}
	{
		std::vector<uint8_t> bad = file;
		bad[0] = 'X';
		CHECK(!fvc8::decodeFile(bad.data(), bad.size(), decoded));
		bad = file;
		bad[8] = 1;
		CHECK(!fvc8::decodeFile(bad.data(), bad.size(), decoded));
		bad = file;
		bad[20] = 1;
		CHECK(!fvc8::decodeFile(bad.data(), bad.size(), decoded));
		bad = file;
		fvc8::writeU32At(bad, 16, 40u);
		CHECK(!fvc8::decodeFile(bad.data(), bad.size(), decoded));
		bad = file;
		const uint64_t huge = 0xFFFFFFFFFFFFFFFFull;
		std::memcpy(bad.data() + 48 + 16, &huge, 8);
		CHECK(!fvc8::decodeFile(bad.data(), bad.size(), decoded));
		bad = file;
		const uint64_t wrongBytes = fvc8::getU64(bad.data() + 48 + 24) - 8;
		std::memcpy(bad.data() + 48 + 24, &wrongBytes, 8);
		CHECK(!fvc8::decodeFile(bad.data(), bad.size(), decoded));
		bad = file;
		const uint64_t wrongOff = fvc8::getU64(bad.data() + 48 + 16) + 8;
		std::memcpy(bad.data() + 48 + 16, &wrongOff, 8);
		CHECK(!fvc8::decodeFile(bad.data(), bad.size(), decoded));
		bad = file;
		const uint64_t wrongSec = 1;
		std::memcpy(bad.data() + 48, &wrongSec, 8);
		CHECK(!fvc8::decodeFile(bad.data(), bad.size(), decoded));
		bad = file;
		const uint64_t wrongCount = 4;
		std::memcpy(bad.data() + 48 + 8, &wrongCount, 8);
		CHECK(!fvc8::decodeFile(bad.data(), bad.size(), decoded));
		bad = file;
		const double wrongFirst = 0.2;
		std::memcpy(bad.data() + 48 + 32, &wrongFirst, 8);
		CHECK(!fvc8::decodeFile(bad.data(), bad.size(), decoded));
		bad = file;
		const double wrongLast = 2.0;
		std::memcpy(bad.data() + 48 + 40, &wrongLast, 8);
		CHECK(!fvc8::decodeFile(bad.data(), bad.size(), decoded));
		fvc8::DirEntry de;
		CHECK(!fvc8::dirEntryAt(file.data(), file.size(), 1, de));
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
		CHECK(payloads[g].size() == fvc8::kShardHeaderBytes + (size_t)stats[g].elemCount * 8u);
		CHECK(stats[g].elemCount == fvc8::shardElemCount(stats[g].incrementCount, stats[g].noteCount));
		CHECK(posMarkerCount(payloads[g]) == 1u);
		CHECK(elemAt(payloads[g], 0) == fvc8::kNotePosMarker);
		CHECK(elemAt(payloads[g], 1) == 0ull);
		CHECK(fvc8::partStartElem(stats[g], fvc8::kDurationPart)
			== stats[g].elemCount - stats[g].noteCount);
	}
	const uint64_t dataOffset = fvc8::kHeaderBytes + 3ull * fvc8::kDirEntryBytes;
	std::vector<uint8_t> file = assembleContainer(payloads, stats, secs);
	std::vector<fvc8::Note> expected = s0;
	expected.insert(expected.end(), s1.begin(), s1.end());
	expected.insert(expected.end(), s2.begin(), s2.end());
	{
		std::vector<fvc8::Note> out;
		CHECK(fvc8::decodeFile(file.data(), file.size(), out));
		CHECK(notesEq(out, expected));
		CHECK(posOrdered(out));
	}
	for (uint16_t oldVer : { (uint16_t)1, (uint16_t)2, (uint16_t)7, (uint16_t)8, (uint16_t)9 }) {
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
		std::vector<uint8_t> trailing = file;
		trailing.push_back(0);
		const uint64_t newTotal = trailing.size();
		std::memcpy(trailing.data() + 40, &newTotal, 8);
		std::vector<fvc8::Note> out;
		CHECK(!fvc8::decodeFile(trailing.data(), trailing.size(), out));
		CHECK(out.empty());
	}
	{
		std::vector<std::vector<uint8_t>> op = { payloads[1], payloads[0] };
		std::vector<fvc8::ShardStats> os = { stats[1], stats[0] };
		std::vector<int64_t> osec = { 1, 0 };
		std::vector<uint8_t> swapped = assembleContainer(op, os, osec);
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
	{
		std::vector<fvc8::Note> one = { mk(0.5, 0.0, 0, 0, 0) };
		std::vector<uint8_t> op;
		fvc8::ShardStats ost;
		CHECK(fvc8::encodeShard(one.data(), one.size(), op, &ost));
		std::vector<std::vector<uint8_t>> ap = { op, op };
		std::vector<fvc8::ShardStats> as = { ost, ost };
		std::vector<int64_t> asec = { 0, 0 };
		std::vector<uint8_t> alias = assembleContainer(ap, as, asec);
		const uint64_t aliasOffset = fvc8::kHeaderBytes + 2ull * fvc8::kDirEntryBytes;
		std::memcpy(alias.data() + fvc8::kHeaderBytes + fvc8::kDirEntryBytes + 16, &aliasOffset, 8);
		std::vector<fvc8::Note> out = { mk(9.0, 0.0, 0, 0, 0) };
		CHECK(!fvc8::decodeFile(alias.data(), alias.size(), out));
		CHECK(out.empty());
	}
	{
		std::vector<uint8_t> ep;
		fvc8::ShardStats es;
		CHECK(fvc8::encodeShard(nullptr, 0, ep, &es));
		std::vector<std::vector<uint8_t>> epv = { ep };
		std::vector<fvc8::ShardStats> esv = { es };
		std::vector<int64_t> esec = { 0 };
		std::vector<uint8_t> ef = assembleContainer(epv, esv, esec);
		CHECK(ef.size() == fvc8::kHeaderBytes + fvc8::kDirEntryBytes + fvc8::kShardHeaderBytes + fvc8::kFixedMarkerElems * 8u);
		std::vector<fvc8::Note> out = { mk(9.0, 0.0, 0, 0, 0) };
		CHECK(fvc8::decodeFile(ef.data(), ef.size(), out));
		CHECK(out.empty());
		std::vector<int64_t> badSec = { 4 };
		std::vector<uint8_t> ebad = assembleContainer(epv, esv, badSec);
		CHECK(!fvc8::decodeFile(ebad.data(), ebad.size(), out));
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
	CHECK(tn == notes.size() && sc == 3);
	uint64_t payloadSum = 0, sumNotes = 0;
	for (uint32_t s = 0; s < sc; ++s) {
		fvc8::DirEntry e;
		fvc8::ShardStats st;
		CHECK(fvc8::dirEntryAt(file.data(), file.size(), s, e));
		const uint8_t* payload = file.data() + e.payloadOffset;
		CHECK(fvc8::parseShardHeader(payload, (size_t)e.payloadBytes, st));
		CHECK(st.noteCount > 0 && st.noteCount <= fvc8::kShardNoteBudget);
		CHECK(e.noteCount == st.noteCount);
		CHECK(e.payloadBytes == fvc8::kShardHeaderBytes + (uint64_t)st.elemCount * 8ull);
		CHECK(st.elemCount == fvc8::shardElemCount(st.incrementCount, st.noteCount));
		CHECK(e.firstPos == st.firstPos && e.lastPos == st.lastPos);
		CHECK(e.sec == fvc8::secondOf(st.firstPos));
		std::vector<uint8_t> shard(payload, payload + e.payloadBytes);
		CHECK(posMarkerCount(shard) == 1u);
		CHECK(elemAt(shard, 0) == fvc8::kNotePosMarker);
		std::vector<fvc8::Note> sn;
		CHECK(fvc8::decodeShard(payload, (size_t)e.payloadBytes, sn, &st));
		CHECK(sn.size() == e.noteCount && posOrdered(sn));
		CHECK(payloadSum <= file.size());
		payloadSum += e.payloadBytes;
		sumNotes += st.noteCount;
	}
	CHECK(sumNotes == notes.size());
	CHECK(file.size() == (uint64_t)fvc8::kHeaderBytes + (uint64_t)sc * fvc8::kDirEntryBytes + payloadSum);
	std::vector<fvc8::Note> decoded;
	CHECK(fvc8::decodeFile(file.data(), file.size(), decoded));
	CHECK(notesEq(decoded, notes));
	CHECK(posOrdered(decoded));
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
		std::vector<fvc8::Note> cout;
		CHECK(fvc8::decodeFile(cf.data(), cf.size(), cout));
		CHECK(notesEq(cout, sortedByPos(chordNotes)));
		CHECK(posOrdered(cout));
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
		fvc8::DirEntry se;
		CHECK(fvc8::dirEntryAt(sf.data(), sf.size(), 0, se));
		fvc8::ShardStats sst;
		CHECK(fvc8::parseShardHeader(sf.data() + se.payloadOffset, (size_t)se.payloadBytes, sst));
		CHECK(sst.noteCount == samePos.size() && sst.incrementCount > 0);
		CHECK(se.payloadBytes == fvc8::kShardHeaderBytes + (uint64_t)sst.elemCount * 8ull);
		CHECK(sst.elemCount == fvc8::shardElemCount(sst.incrementCount, sst.noteCount));
		std::vector<uint8_t> shard(sf.begin() + (size_t)se.payloadOffset, sf.end());
		CHECK(posMarkerCount(shard) == 1u);
		std::vector<fvc8::Note> sout;
		CHECK(fvc8::decodeFile(sf.data(), sf.size(), sout));
		CHECK(notesEq(sout, sortedByPos(samePos)));
		CHECK(posOrdered(sout));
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
			const uint32_t idx = nextRng() % 16u;
			const uint32_t type = nextRng() % 4u;
			const uint32_t lane = nextRng() % 4u;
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
		if (!fvc8::decodeFile(file.data(), file.size(), decoded) || !notesEq(decoded, expect) || !posOrdered(decoded)) {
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
			if (posMarkerCount(sp) != 1u) { CHECK(!"fuzz shard marker count mismatch"); allOk = false; break; }
			std::vector<fvc8::Note> sn;
			fvc8::ShardStats st;
			if (!fvc8::decodeShard(sp.data(), sp.size(), sn, &st)) { CHECK(!"fuzz decodeShard failed"); allOk = false; break; }
			if (st.noteCount != e.noteCount || sn.size() != e.noteCount) { CHECK(!"fuzz shard count mismatch"); allOk = false; break; }
			if (e.payloadBytes != fvc8::kShardHeaderBytes + (uint64_t)st.elemCount * 8ull) { CHECK(!"fuzz payload bytes mismatch"); allOk = false; break; }
			if (st.elemCount != fvc8::shardElemCount(st.incrementCount, st.noteCount)) { CHECK(!"fuzz elem count mismatch"); allOk = false; break; }
			if (!posOrdered(sn)) { CHECK(!"fuzz shard order mismatch"); allOk = false; break; }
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
	uint32_t sc = 0;
	uint64_t tn = 0;
	CHECK(fvc8::parseFile(file.data(), file.size(), sc, tn));
	CHECK(sc == 1 && tn == notes.size());
	fvc8::DirEntry e;
	CHECK(fvc8::dirEntryAt(file.data(), file.size(), 0, e));
	{
		fvc8::ShardStats st;
		CHECK(fvc8::parseShardHeader(file.data() + e.payloadOffset, (size_t)e.payloadBytes, st));
		CHECK(e.payloadBytes == fvc8::kShardHeaderBytes + (uint64_t)st.elemCount * 8ull);
		CHECK(st.elemCount == fvc8::shardElemCount(st.incrementCount, st.noteCount));
		CHECK(fvc8::partStartElem(st, fvc8::kDurationPart) == st.elemCount - st.noteCount);
		std::vector<uint8_t> shard(file.begin() + (size_t)e.payloadOffset, file.end());
		CHECK(posMarkerCount(shard) == 1u);
		std::printf("  [size] 2000-note 4K chart: %llu bytes (%.3f bytes/note), %u elems/shard, %u increments, 1 marker\n",
			(unsigned long long)file.size(), (double)file.size() / (double)notes.size(),
			st.elemCount, st.incrementCount);
	}
	std::vector<fvc8::Note> decoded;
	CHECK(fvc8::decodeFile(file.data(), file.size(), decoded));
	CHECK(notesEq(decoded, notes));
	CHECK(posOrdered(decoded));

	std::vector<fvc8::Note> nine;
	for (int i = 0; i < 4000; ++i) {
		const double pos = 0.25 * (i / 36) + 0.001 * (i % 36) + 0.0001;
		const uint32_t idx = (uint32_t)(i % 9);
		const double dur = (i % 20 == 0) ? 0.0625 : 0.0;
		nine.push_back(mk(pos, dur, idx, 0, idx));
	}
	std::vector<uint8_t> nineFile;
	CHECK(fvc8::encodeFile(nine, nineFile));
	CHECK(fvc8::parseFile(nineFile.data(), nineFile.size(), sc, tn));
	CHECK(sc == 1 && tn == nine.size());
	CHECK(fvc8::dirEntryAt(nineFile.data(), nineFile.size(), 0, e));
	{
		fvc8::ShardStats st;
		CHECK(fvc8::parseShardHeader(nineFile.data() + e.payloadOffset, (size_t)e.payloadBytes, st));
		CHECK(e.payloadBytes == fvc8::kShardHeaderBytes + (uint64_t)st.elemCount * 8ull);
		CHECK(st.elemCount == fvc8::shardElemCount(st.incrementCount, st.noteCount));
		std::vector<uint8_t> shard(nineFile.begin() + (size_t)e.payloadOffset, nineFile.end());
		CHECK(posMarkerCount(shard) == 1u);
		std::printf("  [size] 4000-note 9-key chart: %llu bytes (%.3f bytes/note), %u elems/shard, %u increments, 1 marker\n",
			(unsigned long long)nineFile.size(), (double)nineFile.size() / (double)nine.size(),
			st.elemCount, st.incrementCount);
	}
	std::vector<fvc8::Note> nineDecoded;
	CHECK(fvc8::decodeFile(nineFile.data(), nineFile.size(), nineDecoded));
	CHECK(notesEq(nineDecoded, nine));
	CHECK(posOrdered(nineDecoded));
}

int main() {
	testFormatConstants();
	testNotePacking();
	testLiteralShardShape();
	testMarkerSweepAndRanges();
	testPositionOrder();
	testNormalization();
	testCorruptionRejected();
	testFileContainer();
	testMultiShardContainer();
	testShardBudgetChunking();
	testFuzzRoundTrip();
	testSizeReasonable();
	std::printf("test_chart_format: %d checks, %d failures\n", gChecks, gFailures);
	return gFailures == 0 ? 0 : 1;
}
